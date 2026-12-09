#ifndef ROBOT_NAV_H
#define ROBOT_NAV_H

#include "RobotTypes.h"

RobotConfig load_robot_config(const std::string& filename);
bool safe_move_simulate(RobotPose& pose, const std::string& action, const RobotConfig& config);
bool execute_robot_action(const std::string& action, RobotPose& pose, const RobotConfig& config);
bool navigate_to_target(double target_x, double target_y, RobotPose& pose, const RobotConfig& config, const std::string& target_name);

#endif