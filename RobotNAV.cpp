#include "RobotNAV.h"
#include <algorithm>
#include <iostream>
#include <fstream>
#include <cmath>
#include <thread>
#include <chrono>

RobotConfig load_robot_config(const std::string& filename) {
    RobotConfig config;
    std::ifstream file(filename);
    
    if (!file.is_open()) {
        config.landmarks["原點"] = {0.0, 0.0, "dock"};
        config.landmarks["廚房"] = {-4.0, 5.0, "kitchen"};
        return config;
    }

    try {
        json j;
        file >> j;
        file.close();

        if (j.contains("kinematics")) {
            config.step_distance = j["kinematics"].value("step_distance_m", 0.5);
            config.turn_angle_deg = j["kinematics"].value("turn_angle_deg", 90.0);
        }

        if (j.contains("initial_pose")) {
            config.init_pose.x = j["initial_pose"].value("x", 0.0);
            config.init_pose.y = j["initial_pose"].value("y", 0.0);
            config.init_pose.theta = j["initial_pose"].value("theta", 0.0);
        }

        if (j.contains("forbidden_zones")) {
            for (const auto& fz : j["forbidden_zones"]) {
                ForbiddenZone zone;
                zone.name = fz.value("name", "未命名禁區");
                zone.min_x = fz.value("min_x", 0.0);
                zone.max_x = fz.value("max_x", 0.0);
                zone.min_y = fz.value("min_y", 0.0);
                zone.max_y = fz.value("max_y", 0.0);
                config.forbidden_zones.push_back(zone);
            }
        }

            if (j.contains("virtual_walls")) {
                for (const auto& wall : j["virtual_walls"]) {
                    ForbiddenZone zone;
                    zone.name = wall.value("name", "未命名牆面");

                    const double start_x = wall.value("start_x", 0.0);
                    const double start_y = wall.value("start_y", 0.0);
                    const double end_x = wall.value("end_x", 0.0);
                    const double end_y = wall.value("end_y", 0.0);

                    zone.min_x = std::min(start_x, end_x);
                    zone.max_x = std::max(start_x, end_x);
                    zone.min_y = std::min(start_y, end_y);
                    zone.max_y = std::max(start_y, end_y);

                    config.forbidden_zones.push_back(zone);
                }
            }

            if (j.contains("landmarks")) {
            for (auto& [name, lm] : j["landmarks"].items()) {
                Landmark landmark;
                landmark.x = lm.value("x", 0.0);
                landmark.y = lm.value("y", 0.0);
                landmark.type = lm.value("type", "general");
                config.landmarks[name] = landmark;
            }
        }
    } catch (...) {}

    return config;
}

bool safe_move_simulate(RobotPose& pose, const std::string& action, const RobotConfig& config) {
    double next_x = pose.x;
    double next_y = pose.y;
    double next_theta = pose.theta;

    if (action == "move_forward") {
        next_x += config.step_distance * cos(pose.theta);
        next_y += config.step_distance * sin(pose.theta);
    } else if (action == "move_backward") {
        next_x -= config.step_distance * cos(pose.theta);
        next_y -= config.step_distance * sin(pose.theta);
    } else if (action == "turn_left") {
        next_theta += config.turn_angle_deg * (M_PI / 180.0);
    } else if (action == "turn_right") {
        next_theta -= config.turn_angle_deg * (M_PI / 180.0);
    } else if (action == "stop") {
        return true;
    }

    for (const auto& zone : config.forbidden_zones) {
        if (zone.is_inside(next_x, next_y)) {
            return false;
        }
    }

    pose.x = next_x;
    pose.y = next_y;
    pose.theta = next_theta;
    return true;
}

bool execute_robot_action(const std::string& action, RobotPose& pose, const RobotConfig& config) {
    if (!safe_move_simulate(pose, action, config)) {
        log_error("NAV", "動作 " + action + " 被障礙區阻擋。");
        return false;
    }

    std::lock_guard<std::mutex> lock(g_cout_mutex);
    std::cout << "🤖 [模擬底盤] 執行: " << action 
              << " | X: " << std::round(pose.x * 100.0) / 100.0 
              << ", Y: " << std::round(pose.y * 100.0) / 100.0 
              << ", 朝向: " << std::round(pose.theta * 180.0 / M_PI) << "°" << std::endl;
    return true;
}

bool navigate_to_target(double target_x, double target_y, RobotPose& pose, const RobotConfig& config, const std::string& target_name) {
    if (!std::isfinite(target_x) || !std::isfinite(target_y) ||
        !std::isfinite(config.step_distance) || config.step_distance <= 0.0 ||
        !std::isfinite(config.turn_angle_deg) || config.turn_angle_deg <= 0.0) {
        log_error("NAV", "無效的導航座標或移動參數。");
        return false;
    }

    const double turn_radians = config.turn_angle_deg * (M_PI / 180.0);
    const double tolerance = std::max(0.1, config.step_distance * 0.75);

    auto normalize_angle = [](double angle) {
        while (angle > M_PI) angle -= 2.0 * M_PI;
        while (angle < -M_PI) angle += 2.0 * M_PI;
        return angle;
    };

    auto turn_to = [&](double desired_heading) {
        double angle_diff = normalize_angle(desired_heading - pose.theta);
        int turn_count = static_cast<int>(std::round(std::abs(angle_diff) / turn_radians));
        const std::string turn_action = angle_diff >= 0.0 ? "turn_left" : "turn_right";

        for (int i = 0; i < turn_count; ++i) {
            if (!execute_robot_action(turn_action, pose, config)) {
                return false;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }

        if (std::abs(normalize_angle(desired_heading - pose.theta)) > 5.0 * M_PI / 180.0) {
            log_error("NAV", "目前轉向角度無法對準導航路徑。");
            return false;
        }
        return true;
    };

    auto move_axis = [&](double delta, double heading) {
        if (std::abs(delta) < tolerance * 0.5) {
            return true;
        }
        if (!turn_to(heading)) {
            return false;
        }

        const int steps = static_cast<int>(std::round(std::abs(delta) / config.step_distance));
        for (int i = 0; i < steps; ++i) {
            if (!execute_robot_action("move_forward", pose, config)) {
                return false;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }
        return true;
    };

    if (!move_axis(target_x - pose.x, target_x >= pose.x ? 0.0 : M_PI) ||
        !move_axis(target_y - pose.y, target_y >= pose.y ? M_PI / 2.0 : -M_PI / 2.0)) {
        log_error("NAV", "模擬導航未能抵達 " + target_name + "，目前位置 X=" +
                  std::to_string(pose.x) + ", Y=" + std::to_string(pose.y));
        return false;
    }

    const double remaining = std::hypot(target_x - pose.x, target_y - pose.y);
    if (remaining > tolerance) {
        log_error("NAV", "模擬導航停止於目標附近以外的位置，未回報抵達 " + target_name + "。");
        return false;
    }

    log_info("NAV", "模擬導航抵達 " + target_name + " 附近 | X=" +
             std::to_string(pose.x) + ", Y=" + std::to_string(pose.y));
    return true;
}