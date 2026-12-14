#define CPPHTTPLIB_OPENSSL_SUPPORT
#include "httplib.h"
#include "json.hpp"
#include "RobotTypes.h"
#include "RobotAI.h"
#include "RobotNAV.h"
#include "NavigationBridge.h"
#include "NavigationHttpClient.h"

#include <cstdlib>
#include <cctype>
#include <filesystem>
#include <iostream>
#include <memory>
#include <thread>
#include <chrono>
#include <cmath>
#include <limits>
#include <iomanip>
#include <sstream>

std::mutex g_cout_mutex;

void log_info(const std::string& prefix, const std::string& msg) {
    std::lock_guard<std::mutex> lock(g_cout_mutex);
    std::cout << "[" << prefix << "] " << msg << std::endl;
}

void log_error(const std::string& prefix, const std::string& msg) {
    std::lock_guard<std::mutex> lock(g_cout_mutex);
    std::cerr << "❌ [" << prefix << "] " << msg << std::endl;
}

std::string get_env_or_default(const char* key, const std::string& fallback) {
    const char* value = std::getenv(key);
    return value && value[0] != '\0' ? std::string(value) : fallback;
}

std::string trim_ascii_whitespace(std::string value) {
    const auto is_space = [](unsigned char character) {
        return std::isspace(character) != 0;
    };
    while (!value.empty() && is_space(static_cast<unsigned char>(value.front()))) {
        value.erase(value.begin());
    }
    while (!value.empty() && is_space(static_cast<unsigned char>(value.back()))) {
        value.pop_back();
    }
    return value;
}

bool has_valid_groq_api_key_characters(const std::string& api_key) {
    for (unsigned char character : api_key) {
        if (character <= 0x20 || character >= 0x7f) {
            return false;
        }
    }
    return true;
}

std::string current_location_context(const RobotPose& pose, const RobotConfig& config) {
    std::string context = "Current actual robot location: x=" +
        std::to_string(pose.x) + ", y=" + std::to_string(pose.y) + " in map frame.";

    std::string nearest_name;
    double nearest_distance = std::numeric_limits<double>::max();
    for (const auto& [name, landmark] : config.landmarks) {
        const double distance = std::hypot(landmark.x - pose.x, landmark.y - pose.y);
        if (distance < nearest_distance) {
            nearest_distance = distance;
            nearest_name = name;
        }
    }

    if (!nearest_name.empty() && nearest_distance <= 0.5) {
        context += " The robot is at " + nearest_name + ".";
    }
    return context;
}

bool asks_current_location(const std::string& text) {
    const std::vector<std::string> phrases = {
        "你現在在哪", "你目前在哪", "你在哪裡", "你在哪",
        "目前位置", "現在位置", "現在在哪", "目前在哪",
        "你在什麼地方", "你的位置"
    };
    for (const auto& phrase : phrases) {
        if (text.find(phrase) != std::string::npos) {
            return true;
        }
    }
    return false;
}

std::string describe_current_location(const RobotPose& pose, const RobotConfig& config) {
    std::string nearest_name;
    double nearest_distance = std::numeric_limits<double>::max();
    for (const auto& [name, landmark] : config.landmarks) {
        const double distance = std::hypot(landmark.x - pose.x, landmark.y - pose.y);
        if (distance < nearest_distance) {
            nearest_distance = distance;
            nearest_name = name;
        }
    }

    const double landmark_tolerance = std::max(0.25, config.step_distance * 0.75);
    if (!nearest_name.empty() && nearest_distance <= landmark_tolerance) {
        return "我在" + nearest_name + "。";
    }

    std::ostringstream location;
    location << std::fixed << std::setprecision(1)
             << "我在座標（" << pose.x << "，" << pose.y << "）。";
    return location.str();
}

int main(int argc, char* argv[]) {
    const bool text_mode = argc > 1 && std::string(argv[1]) == "--text";
    const bool once_mode = argc > 1 && std::string(argv[1]) == "--once";
    if (text_mode && once_mode) {
        log_error("MAIN", "--text 與 --once 不能同時使用。");
        return 2;
    }

    const std::string groq_api_key = trim_ascii_whitespace(
        get_env_or_default("GROQ_API_KEY", ""));
    const std::string voai_api_key = get_env_or_default("VOAI_API_KEY", "");

    if (groq_api_key.empty()) {
        log_error("MAIN", "未設定 GROQ_API_KEY，請在環境變數中提供 API 金鑰。");
        return 1;
    }
    if (!has_valid_groq_api_key_characters(groq_api_key)) {
        log_error(
            "MAIN",
            "GROQ_API_KEY 含有空白或控制字元，無法建立 HTTP Authorization 標頭。"
            "請在 robot.env 重新輸入單行 API 金鑰；不要將金鑰貼到日誌或命令列。");
        return 1;
    }

    const std::string nav_host = trim_ascii_whitespace(
        get_env_or_default("NAV_HOST", ""));
    const std::string robot_token = trim_ascii_whitespace(
        get_env_or_default("ROBOT_TOKEN", ""));
    int nav_port = 8080;
    if (!nav_host.empty()) {
        const std::string nav_port_value = trim_ascii_whitespace(
            get_env_or_default("NAV_PORT", "8080"));
        char* end = nullptr;
        const long parsed_port = std::strtol(nav_port_value.c_str(), &end, 10);
        if (end == nav_port_value.c_str() || *end != '\0' ||
            parsed_port < 1 || parsed_port > 65535) {
            log_error("MAIN", "NAV_PORT 必須是 1 到 65535 之間的埠號。");
            return 1;
        }
        nav_port = static_cast<int>(parsed_port);
    }

    const std::string config_file = "robot_config.json";
    const std::string memory_file = "robot_memory.json";
    const std::string wav_file = "test.wav";

    log_info("STARTUP", "開始載入本機設定。");
    RobotConfig robot_config = load_robot_config(config_file);
    RobotPose robot_pose = robot_config.init_pose;
    NavigationBridge navigation;
    std::unique_ptr<NavigationHttpClient> remote_navigation;
    std::vector<NavigationDestination> remote_destinations;
    std::string catalog_revision;
    if (!nav_host.empty()) {
        remote_navigation.reset(
            new NavigationHttpClient(nav_host, nav_port, robot_token));
        std::string navigation_error;
        log_info("NAV", "讀取目的地目標: " + nav_host + ":" +
                            std::to_string(nav_port));
        log_info("NAV", "開始讀取導航端目的地清單。");
        if (!remote_navigation->fetch_destinations(
                remote_destinations, catalog_revision, navigation_error)) {
            log_error("NAV", navigation_error);
            return 1;
        }
        log_info("NAV", "已連接導航端，目的地清單版本: " + catalog_revision);
    }

    log_info("STARTUP", "本機設定與導航初始化完成。");
    httplib::SSLClient groq_cli("api.groq.com");
    groq_cli.set_connection_timeout(5, 0);
    groq_cli.set_read_timeout(60, 0);
    groq_cli.set_write_timeout(30, 0);
    groq_cli.set_keep_alive(true);

    std::string known_places = "";
    if (remote_navigation) {
        for (const auto& destination : remote_destinations) {
            known_places += destination.name + " " + destination.id + " ";
            for (const auto& alias : destination.aliases) {
                known_places += alias + " ";
            }
        }
    } else {
        for (const auto& [name, lm] : robot_config.landmarks) {
            known_places += name + " ";
        }
    }

    log_info("STARTUP", "開始載入對話歷史。");
    json conversation_history = load_conversation_history(memory_file, known_places);
    log_info("STARTUP", "對話歷史載入完成。");
    if (remote_navigation) {
        conversation_history[0]["content"] =
            conversation_history[0]["content"].get<std::string>() +
            "\n目前是遠端導航模式，地點清單由導航端提供。只有前往清單地點時才輸出 "
            "goto_landmark，name 必須是清單中的 ID、名稱或別名；停止導航時只輸出 "
            "cancel_navigation。不得輸出座標、移動、轉向、sing 或其他動作。"
            "不知道地點或無法確認時不要送出導航動作。導航端尚未回報抵達前，不得宣稱已抵達。"
            "你無法讀取導航端的實際位置，若被問及位置，請簡短說明目前無法取得。";
    }
    const std::string base_system_prompt = conversation_history[0].value("content", "");

    log_info("SYSTEM", text_mode
        ? "文字測試模式已啟動。輸入中文指令，輸入 exit 離開。"
        : once_mode
            ? "單次語音處理模式。"
            : "程式保持運行；等待 test.wav。按 Ctrl+C 結束。");
    if (remote_navigation) {
        log_info("SYSTEM", "遠端導航模式已啟用: " + nav_host + ":" +
                               std::to_string(nav_port));
    }
    if (once_mode && !std::filesystem::exists(wav_file)) {
        log_error("MAIN", "單次語音處理需要 test.wav。");
        return 1;
    }

    while (true) {
        std::error_code file_error;
        std::string processing_file;
        std::string user_text;

        if (text_mode) {
            std::cout << "\n你> " << std::flush;
            if (!std::getline(std::cin, user_text)) {
                break;
            }
            if (user_text.empty()) {
                continue;
            }
            if (user_text == "exit" || user_text == "quit" || user_text == "離開") {
                break;
            }
        } else {
            if (!std::filesystem::exists(wav_file)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(300));
                continue;
            }

            std::uintmax_t previous_size = std::filesystem::file_size(wav_file, file_error);
            if (file_error) {
                log_error("MAIN", "無法讀取 test.wav 檔案資訊: " + file_error.message());
                if (once_mode) {
                    return 1;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(300));
                continue;
            }

            int stable_checks = 0;
            while (stable_checks < 2) {
                std::this_thread::sleep_for(std::chrono::milliseconds(300));
                const std::uintmax_t current_size = std::filesystem::file_size(wav_file, file_error);
                if (file_error) {
                    if (once_mode) {
                        log_error("MAIN", "無法讀取 test.wav 檔案資訊: " + file_error.message());
                        return 1;
                    }
                    stable_checks = 0;
                    file_error.clear();
                    continue;
                }
                if (current_size == previous_size && current_size > 0) {
                    ++stable_checks;
                } else {
                    previous_size = current_size;
                    stable_checks = 0;
                }
            }

            log_info("SYSTEM", "偵測到錄音檔，開始處理...");
            processing_file = "processing.wav";
            std::filesystem::rename(wav_file, processing_file, file_error);
            if (file_error) {
                log_error("MAIN", "無法接收錄音檔: " + file_error.message());
                if (once_mode) {
                    return 1;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(300));
                continue;
            }

            log_info("GROQ", "開始送出錄音至 Whisper 語音辨識。");
            user_text = groq_stt_whisper(groq_cli, groq_api_key, processing_file);
            if (user_text.empty()) {
                log_error("MAIN", "無法辨識語音音訊檔，略過這次錄音。");
                std::filesystem::remove(processing_file, file_error);
                if (file_error) {
                    log_error("MAIN", "無法移除已處理音檔: " + file_error.message());
                }
                if (once_mode) {
                    return 1;
                }
                continue;
            }
        }
        log_info(text_mode ? "INPUT" : "USER",
            std::string(text_mode ? "文字指令: \"" : "語音辨識文本: \"") + user_text + "\"");

        conversation_history[0]["content"] = base_system_prompt + "\n" +
            (remote_navigation
                 ? "Navigation server owns the map and current robot pose; the local pose is not authoritative."
                 : current_location_context(robot_pose, robot_config));
        conversation_history.push_back({{"role", "user"}, {"content", user_text}});
        const bool location_question = asks_current_location(user_text);
        json llm_result;
        if (remote_navigation && location_question) {
            llm_result = {
                {"reply", "目前無法取得導航端的即時位置。"},
                {"intent", "chat"},
                {"actions", json::array({{{"action", "stop"}}})}
            };
        } else if (location_question) {
            llm_result = {
                {"reply", describe_current_location(robot_pose, robot_config)},
                {"intent", "chat"},
                {"actions", json::array({{{"action", "stop"}}})}
            };
        } else {
            log_info("GROQ", "開始送出對話決策請求。");
            llm_result = groq_llm_decide(groq_cli, groq_api_key, conversation_history);
        }

        if (llm_result.value("error", false)) {
            speak(llm_result.value("reply", std::string("決策服務暫時無法使用。")));
            if (!text_mode) {
                std::filesystem::remove(processing_file, file_error);
                if (file_error) {
                    log_error("MAIN", "無法移除已處理音檔: " + file_error.message());
                }
            }
            log_info("SYSTEM", text_mode ? "本次指令未執行，請重新輸入。" : "本次指令未執行；等待下一個音檔...");
            if (once_mode) {
                return 1;
            }
            continue;
        }

        json actions = json::array();
        if (llm_result.contains("actions") && llm_result["actions"].is_array()) {
            actions = llm_result["actions"];
        } else if (llm_result.contains("action")) {
            actions.push_back(llm_result);
        }

        bool is_command = llm_result.value("intent", std::string()) == "command";
        for (const auto& item : actions) {
            const std::string action = item.value("action", "stop");
            if (action != "stop" && action != "info") {
                is_command = true;
                break;
            }
        }

        std::string reply = "收到指令，正在執行。";
        if (llm_result.contains("reply")) {
            reply = llm_result["reply"];
        } else if (llm_result.contains("response")) {
            reply = llm_result["response"];
        } else if (llm_result.contains("message")) {
            reply = llm_result["message"];
        }
        if (text_mode) {
            std::cout << "機器人> " << reply << std::endl;
        } else {
            log_info("ROBOT", "回復內容: " + reply);
        }

        conversation_history.push_back({{"role", "assistant"}, {"content", llm_result.dump()}});
        while (conversation_history.size() > 5) {
            conversation_history.erase(conversation_history.begin() + 1);
        }
        save_conversation_history(memory_file, conversation_history);

        if (remote_navigation) {
            bool request_ok = true;
            bool stop_requested = false;
            std::vector<std::string> destination_ids;
            std::string dispatch_error;

            const bool model_declined =
                llm_result.contains("status") &&
                llm_result["status"].is_string() &&
                llm_result["status"].get<std::string>() == "ERROR";
            if (is_command && !model_declined) {
                for (const auto& item : actions) {
                    if (!item.is_object() || !item.contains("action") ||
                        !item["action"].is_string()) {
                        dispatch_error = "語音指令格式無效，沒有送出導航任務。";
                        request_ok = false;
                        break;
                    }

                    const std::string action = item["action"].get<std::string>();
                    if (action == "goto_landmark") {
                        if (stop_requested) {
                            dispatch_error =
                                "停止導航不能和其他動作混在同一個指令中。";
                            request_ok = false;
                            break;
                        }
                        std::string name;
                        if (item.contains("name") && item["name"].is_string()) {
                            name = item["name"].get<std::string>();
                        } else if (item.contains("target") &&
                                   item["target"].is_string()) {
                            name = item["target"].get<std::string>();
                        }
                        std::string destination_id;
                        if (name.empty() ||
                            !NavigationHttpClient::find_destination_id(
                                remote_destinations, name, destination_id,
                                dispatch_error)) {
                            request_ok = false;
                            if (dispatch_error.empty()) {
                                dispatch_error = "目的地名稱無效，沒有送出導航任務。";
                            }
                            break;
                        }
                        destination_ids.push_back(destination_id);
                    } else if (action == "cancel_navigation" || action == "stop") {
                        if (stop_requested || !destination_ids.empty() ||
                            actions.size() != 1) {
                            dispatch_error = "停止導航不能和其他動作混在同一個指令中。";
                            request_ok = false;
                            break;
                        }
                        stop_requested = true;
                    } else {
                        dispatch_error =
                            "遠端導航目前只支援前往導航清單中的地點或停止導航。";
                        request_ok = false;
                        break;
                    }
                }
                if (request_ok && !stop_requested && destination_ids.empty()) {
                    dispatch_error = "沒有可送出的導航目的地。";
                    request_ok = false;
                }
            }

            if (model_declined) {
                speak(reply);
            } else if (!request_ok) {
                log_error("NAV", dispatch_error);
                speak(dispatch_error);
            } else if (!is_command) {
                speak(reply);
            } else {
                json navigation_reply;
                const bool sent = stop_requested
                    ? remote_navigation->submit_stop(navigation_reply, dispatch_error)
                    : remote_navigation->submit_navigation(
                          destination_ids, navigation_reply, dispatch_error);
                if (!sent) {
                    log_error("NAV", dispatch_error);
                    if (navigation_reply.contains("submitted_count") &&
                        navigation_reply["submitted_count"].is_number_unsigned() &&
                        navigation_reply["submitted_count"].get<std::size_t>() > 0) {
                        speak("部分導航任務已送出，其餘提交失敗。");
                    } else {
                        speak("連線導航端失敗，請檢查導航服務與網路。");
                    }
                    request_ok = false;
                } else {
                    const std::string status =
                        navigation_reply["status"].get<std::string>();
                    const bool executed =
                        navigation_reply["executed"].get<bool>();
                    log_info("NAV", "導航端回覆: " + status +
                        (executed ? "（已執行）" : "（尚未執行）"));
                    if (!executed && status == "test_only") {
                        speak("測試模式已接收指令，尚未執行。");
                    } else if (!executed) {
                        speak("導航端已接收，尚未回報執行。");
                    } else if (stop_requested) {
                        speak("導航端回報已處理停止指令。");
                    } else {
                        speak("導航端回報已處理導航指令。");
                    }
                }
            }

            if (!text_mode) {
                std::filesystem::remove(processing_file, file_error);
                if (file_error) {
                    log_error("MAIN", "處理完成但無法移除音檔: " +
                                          file_error.message());
                }
            }
            if (once_mode) {
                return request_ok ? 0 : 1;
            }
            continue;
        }

        log_info("TTS", "等待機器人語音播報完畢...");
        speak(reply);

        log_info("SYSTEM", "語音播報完成，開始執行導航動作...");

        int step_count = 1;
        int total_actions = actions.size();

        for (int i = 0; i < total_actions; ++i) {
            const auto& item = actions[i];
            std::string act = item.value("action", "stop");
            log_info("SEQUENCE", "--- 執行第 " + std::to_string(step_count++) + "/" + std::to_string(total_actions) + " 個動作 ---");

            if (act == "goto_landmark") {
                std::string lm_name = "";
                if (item.contains("name")) lm_name = item["name"];
                else if (item.contains("target")) lm_name = item["target"];

                if (!lm_name.empty() && robot_config.landmarks.count(lm_name)) {
                    auto target_lm = robot_config.landmarks.at(lm_name);
                    NavigationResult result = navigation.navigate_to(
                        target_lm.x, target_lm.y, "map", lm_name, robot_pose, robot_config);

                    if (result != NavigationResult::Succeeded) {
                        log_error("NAV", "導航目標未成功完成: " + lm_name);
                        continue;
                    }

                    std::string mid_msg = "已抵達" + lm_name + "。";

                    // 檢查是否還有下一個動作，如果有則順便預告下個目的地
                    if (i + 1 < total_actions) {
                        const auto& next_item = actions[i + 1];
                        std::string next_act = next_item.value("action", "");
                        std::string next_target = "";

                        if (next_act == "goto_landmark") {
                            if (next_item.contains("name")) next_target = next_item["name"];
                            else if (next_item.contains("target")) next_target = next_item["target"];
                        }

                        if (!next_target.empty()) {
                            mid_msg += "現在前往" + next_target + "。";
                        }
                    } else {
                        mid_msg += "所有導航行程已完成。";
                    }

                    log_info("TTS", "中途播報: " + mid_msg);
                    speak(mid_msg);
                } else {
                    log_error("NAV", "未知地標或未指定目標: " + lm_name);
                }
            }
            else if (act == "goto_coord") {
                double tx = item.value("x", 0.0);
                double ty = item.value("y", 0.0);
                NavigationResult result = navigation.navigate_to(
                    tx, ty, item.value("frame", "map"), "自訂坐標", robot_pose, robot_config);
                if (result != NavigationResult::Succeeded) {
                    log_error("NAV", "自訂座標導航未成功。");
                }
            }
            else if (act == "cancel_navigation" || (act == "stop" && is_command)) {
                navigation.cancel_navigation();
            }
            else if (act != "info" && act != "stop") {
                execute_robot_action(act, robot_pose, robot_config);
            }

            std::this_thread::sleep_for(std::chrono::milliseconds(500));
        }
        log_info("SYSTEM", "本次語音指令處理完成。");

        if (!text_mode) {
            std::filesystem::remove(processing_file, file_error);
            if (file_error) {
                log_error("MAIN", "處理完成但無法移除 test.wav: " + file_error.message());
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
            }
        }
        if (!text_mode) {
            log_info("SYSTEM", "等待下一個音檔中...");
        }
        if (once_mode) {
            return 0;
        }
    }

    log_info("SYSTEM", "文字測試結束。");
    return 0;
}