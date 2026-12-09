#ifndef ROBOT_AI_H
#define ROBOT_AI_H

#define CPPHTTPLIB_OPENSSL_SUPPORT
#include "httplib.h"
#include "json.hpp"
#include "RobotTypes.h"

// AI 介面宣告
std::string groq_stt_whisper(httplib::SSLClient& cli, const std::string& api_key, const std::string& wav_path);
json groq_llm_decide(httplib::SSLClient& cli, const std::string& api_key, const json& conversation_history);
void speak_voai(const std::string& text, const std::string& voai_api_key);

json load_conversation_history(const std::string& filename, const std::string& known_places);
void save_conversation_history(const std::string& filename, const json& history);
void speak(const std::string& text, const std::string& voice_name = "zh-TW-HsiaoYuNeural");

#endif