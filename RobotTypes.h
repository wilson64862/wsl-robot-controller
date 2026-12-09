#ifndef ROBOT_TYPES_H
#define ROBOT_TYPES_H

#include <string>
#include <vector>
#include <map>
#include <mutex>
#include "json.hpp"

using json = nlohmann::json;

// 全域執行緒安全輸出鎖
extern std::mutex g_cout_mutex;

// 機器人當前姿態
struct RobotPose {
    double x = 0.0;
    double y = 0.0;
    double theta = 0.0; // 0 代表 X 軸正方向 (東)
};

// 禁行區 (虛擬牆 AABB 包圍盒)
struct ForbiddenZone {
    std::string name;
    double min_x;
    double max_x;
    double min_y;
    double max_y;

    bool is_inside(double px, double py) const {
        return (px >= min_x && px <= max_x && py >= min_y && py <= max_y);
    }
};

// 單層樓地標結構
struct Landmark {
    double x;
    double y;
    std::string type;
};

// 機器人設定參數
struct RobotConfig {
    double linear_speed = 0.8;
    double step_distance = 0.5;
    double turn_angle_deg = 90.0;
    RobotPose init_pose;
    std::vector<ForbiddenZone> forbidden_zones;
    std::map<std::string, Landmark> landmarks;
};

// 安全多執行緒日誌輸出宣告
void log_info(const std::string& prefix, const std::string& msg);
void log_error(const std::string& prefix, const std::string& msg);
std::string read_binary_file(const std::string& filepath);

#endif