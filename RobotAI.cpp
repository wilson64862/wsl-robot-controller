#include "RobotAI.h"
#include <fstream>
#include <cstdlib>
#include <string>
#include <sstream>

static std::string extract_json_object(const std::string& raw) {
    const std::string start_marker = "{";
    const std::string end_marker = "}";

    std::size_t start_pos = raw.find(start_marker);
    if (start_pos == std::string::npos) {
        return "";
    }

    std::size_t end_pos = raw.rfind(end_marker);
    if (end_pos == std::string::npos || end_pos < start_pos) {
        return "";
    }

    return raw.substr(start_pos, end_pos - start_pos + 1);
}

std::string read_binary_file(const std::string& filepath) {
    std::ifstream file(filepath, std::ios::binary);
    if (!file.is_open()) {
        // 這裡假設 log_error 已在別處定義或實作
        return "";
    }
    return std::string((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
}

json load_conversation_history(const std::string& filename, const std::string& known_places) {
    std::string latest_system_prompt =
        "你是家庭室內服務機器人的語音助理，使用簡潔、自然的台灣繁體中文。\n"
        "你的任務是把使用者的語音內容轉成程式可執行的動作，不控制或宣稱控制真實馬達。\n"
        "每次只輸出一個 JSON 物件，必須包含 reply、intent、actions。intent 只能是 command 或 chat；actions 必須是陣列。\n"
        "reply 一律使用一個簡短、完整的句子，最多 20 個 Unicode 字元（含標點）。不可從句中截斷，不要寒暄、重複確認或長篇解釋。\n"
        "可用動作：goto_landmark（欄位 name）、goto_coord（欄位 x、y、frame）、move_forward、move_backward、turn_left、turn_right、cancel_navigation、stop、info、sing。\n"
        "可前往的地標只有： " + known_places + "。地標必須照名單原樣輸出，不得自行創造或猜測別名。\n"
        "目前位置以本輪 system 訊息中的 Current actual robot location 為準；不得用舊對話推測位置。\n"
        "使用者要求前往地點時，依照指令順序將每個地點放入 actions，例如："
        "{\"action\":\"goto_landmark\",\"name\":\"廚房\"}。只有使用者明確提供座標時才能用 goto_coord，frame 設為 map。\n"
        "使用者要求前進、後退或轉向時，只輸出對應動作；要求停止目前動作時輸出 cancel_navigation。\n"
        "一般聊天、詢問位置或笑話都必須 intent=chat，actions 使用 [{\"action\":\"stop\"}]，不得附帶移動動作。\n"
        "若地點不在清單或需求無法執行，輸出 intent=command、actions=[{\"action\":\"stop\"}]、"
        "status=\"ERROR\"、message=\"找不到指定地點或動作\"，並在 reply 簡短說明；不得猜測目的地。\n"
        "成功的回覆只可簡短確認，例如「好，前往廚房。」；不可宣稱已抵達，抵達狀態由程式依模擬結果回報。\n"
        "只輸出 JSON，不要 Markdown 或額外文字。格式範例：\n"
        "{\"reply\":\"好，前往廚房。\",\"intent\":\"command\","
        "\"actions\":[{\"action\":\"goto_landmark\",\"name\":\"廚房\"}]}";
    std::ifstream file(filename);
    if (file.is_open()) {
        try {
            json history;
            file >> history;
            file.close();

            if (!history.empty() && history[0]["role"] == "system") {
                history[0]["content"] = latest_system_prompt;
            } else {
                history.insert(history.begin(), {{"role", "system"}, {"content", latest_system_prompt}});
            }
            return history;
        } catch (...) {}
    }

    return json::array({
        {
            {"role", "system"},
            {"content", latest_system_prompt}
        }
    });
}

void save_conversation_history(const std::string& filename, const json& history) {
    std::ofstream file(filename, std::ios::out | std::ios::trunc);
    if (file.is_open()) {
        file << history.dump(2);
        file.close();
    }
}

std::string groq_stt_whisper(httplib::SSLClient& cli, const std::string& api_key, const std::string& wav_path) {
    std::string audio_data = read_binary_file(wav_path);
    if (audio_data.empty()) {
        log_error("GROQ", "Whisper 請求音檔不存在或為空。");
        return "";
    }

    httplib::Headers headers = {{"Authorization", "Bearer " + api_key}};
    httplib::UploadFormDataItems items = {
        {"file", audio_data, "user.wav", "audio/wav"},
        {"model", "whisper-large-v3-turbo", "", ""},
        {"language", "zh", "", ""},
        {"response_format", "json", "", ""}
    };

    auto res = cli.Post("/openai/v1/audio/transcriptions", headers, items);
    if (!res) {
        log_error("GROQ", "Whisper 請求連線失敗: " +
                              httplib::to_string(res.error()));
        return "";
    }
    if (res->status != 200) {
        log_error("GROQ", "Whisper API HTTP " + std::to_string(res->status));
        return "";
    }
    try {
        const auto res_json = json::parse(res->body);
        const std::string text = res_json.value("text", "");
        if (text.empty()) {
            log_error("GROQ", "Whisper API 未回傳辨識文字。");
        }
        return text;
    } catch (const std::exception& exception) {
        log_error("GROQ", "解析 Whisper 回應失敗: " +
                              std::string(exception.what()));
        return "";
    }
}

json groq_llm_decide(httplib::SSLClient& cli, const std::string& api_key, const json& conversation_history) {
    json recent_messages = json::array();
    if (conversation_history.is_array() && !conversation_history.empty()) {
        std::size_t first_recent = conversation_history.size() > 5
            ? conversation_history.size() - 4
            : 1;
        if (conversation_history[0].value("role", std::string()) == "system") {
            recent_messages.push_back(conversation_history[0]);
        } else {
            first_recent = conversation_history.size() > 4
                ? conversation_history.size() - 4
                : 0;
        }
        for (std::size_t i = first_recent; i < conversation_history.size(); ++i) {
            recent_messages.push_back(conversation_history[i]);
        }
    }

    json payload = {
        {"model", "qwen/qwen3.8-27b"},
        {"max_tokens", 300},
        {"temperature", 0.2},
        {"messages", recent_messages}
    };

    httplib::Headers headers = {{"Authorization", "Bearer " + api_key}};
    auto res = cli.Post("/openai/v1/chat/completions", headers, payload.dump(), "application/json");

    if (!res) {
        log_error("GROQ", "聊天請求連線失敗: " + httplib::to_string(res.error()));
        return json{
            {"reply", "決策服務連線失敗。"},
            {"intent", "chat"},
            {"actions", json::array({{{"action", "stop"}}})},
            {"error", true}
        };
    }

    if (res->status != 200) {
        log_error("GROQ", "聊天 API HTTP " + std::to_string(res->status) + ": " + res->body);
        std::string reply = "決策服務暫時無法使用。";
        try {
            const json error_body = json::parse(res->body);
            const std::string error_code = error_body["error"].value("code", "");
            if (res->status == 429 || error_code == "rate_limit_exceeded") {
                reply = "模型忙碌，請稍後再說。";
            }
        } catch (const std::exception&) {
            if (res->status == 429) {
                reply = "模型忙碌，請稍後再說。";
            }
        }
        return json{
            {"reply", reply},
            {"intent", "chat"},
            {"actions", json::array({{{"action", "stop"}}})},
            {"error", true}
        };
    }

    try {
        auto res_json = json::parse(res->body);
        std::string raw_content = res_json["choices"][0]["message"]["content"];
        std::string json_text = extract_json_object(raw_content);
        if (json_text.empty()) {
            log_error("GROQ", "模型回應未包含 JSON 物件。");
            return json{{"reply", "指令格式錯誤，請重試。"}, {"intent", "chat"},
                        {"actions", json::array({{{"action", "stop"}}})}, {"error", true}};
        }
        return json::parse(json_text);
    } catch (const std::exception& error) {
        log_error("GROQ", "解析聊天 API 回應失敗: " + std::string(error.what()));
        return json{{"reply", "無法解析模型回應。"}, {"intent", "chat"},
                    {"actions", json::array({{{"action", "stop"}}})}, {"error", true}};
    }
}

/*void speak_voai(const std::string& text, const std::string& voai_api_key) {
    if (text.empty()) return;

    json payload = {
        {"version", "Sota+"},
        {"text", text},
        {"speaker", "文彬"},
        {"style", "預設"},
        {"speed", 1.0},
        {"pitch_shift", 0},
        {"style_weight", 0.5},
        {"breath_pause", 0}
    };

    std::ofstream payload_file("voai_payload.json", std::ios::out | std::ios::trunc);
    if (payload_file.is_open()) {
        payload_file << payload.dump();
        payload_file.close();
    }

    std::string curl_cmd = "curl -s --location 'https://connect.voai.ai/TTS/Speech' " \
                           "--header 'x-api-key: " + voai_api_key + "' " \
                           "--header 'x-output-format: wav' " \
                           "--header 'Content-Type: application/json' " \
                           "--data @voai_payload.json " \
                           "--output voai_output.wav";

    int ret = std::system(curl_cmd.c_str());
    if (ret == 0) {
        std::ifstream check_file("voai_output.wav", std::ios::binary);
        std::string header_tag(4, '\0');
        if (check_file.is_open()) {
            check_file.read(&header_tag[0], 4);
            check_file.close();
        }

        if (header_tag == "RIFF") {
            std::string play_cmd = "powershell.exe -c \"(New-Object Media.SoundPlayer 'voai_output.wav').PlaySync();\"";
            std::system(play_cmd.c_str());
        }
    }
}*/

static bool file_exists(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    return file.good();
}

static void play_audio_file(const std::string& audio_path) {
    if (!file_exists(audio_path)) {
        return;
    }

    int play_ret = std::system(
        "if command -v aplay >/dev/null 2>&1; then "
        "if [ -n \"$ROBOT_OUTPUT_DEVICE\" ]; then "
        "aplay -q -D \"$ROBOT_OUTPUT_DEVICE\" speech.wav; "
        "else aplay -q speech.wav; fi && exit 0; fi; "
        "if command -v ffplay >/dev/null 2>&1; then "
        "ffplay -v error -nodisp -autoexit speech.wav; "
        "else exit 127; fi");
    if (play_ret != 0) {
        const char* output_device = std::getenv("ROBOT_OUTPUT_DEVICE");
        std::cerr << "❌ [TTS] aplay/ffplay 播放失敗。請用 `aplay -l`/`aplay -L` "
                  << "確認輸出裝置，必要時在 robot.env 設定 ROBOT_OUTPUT_DEVICE"
                  << (output_device && output_device[0] != '\0'
                          ? "（目前已設定）"
                          : "（目前使用系統預設）")
                  << "。" << std::endl;
    }
}

// 中文機器人聲效：優先用 espeak-ng 中文語音，若特定 voice 不存在再回退到預設中文聲音
void speak(const std::string& text, const std::string& voice_name) {
    if (text.empty()) {
        return;
    }

    {
        std::ofstream text_file("speech.txt", std::ios::binary | std::ios::trunc);
        if (!text_file) {
            std::cerr << "❌ [TTS] 無法建立 speech.txt。" << std::endl;
            return;
        }
        text_file << text;
        if (!text_file) {
            std::cerr << "❌ [TTS] 寫入語音文字失敗。" << std::endl;
            return;
        }
    }

    const std::string voice = "cmn";
    const int speed = 150;
    const int pitch = 50;
    const int volume = 110;

    std::string tts_cmd =
        "if command -v espeak-ng >/dev/null 2>&1; then espeak-ng -v " + voice +
        " -s " + std::to_string(speed) + " -p " + std::to_string(pitch) +
        " -a " + std::to_string(volume) +
        " -f speech.txt -w speech.wav; elif command -v espeak >/dev/null 2>&1; then espeak -v " +
        voice + " -s " + std::to_string(speed) + " -p " + std::to_string(pitch) +
        " -a " + std::to_string(volume) +
        " -f speech.txt -w speech.wav; else exit 127; fi";

    int ret = std::system(tts_cmd.c_str());
    if (ret == 0 && file_exists("speech.wav")) {
        play_audio_file("speech.wav");
        return;
    }

    std::cerr << "❌ [TTS] 語音合成失敗，請安裝 espeak-ng 並確認 cmn 中文語音可用。" << std::endl;
}