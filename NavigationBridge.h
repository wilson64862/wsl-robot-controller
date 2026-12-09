#ifndef NAVIGATION_BRIDGE_H
#define NAVIGATION_BRIDGE_H

#include "RobotTypes.h"

#include <string>

enum class NavigationResult {
    Succeeded,
    Rejected,
    Blocked,
    Cancelled
};

class NavigationBridge {
public:
    NavigationResult navigate_to(double x, double y, const std::string& frame,
                                 const std::string& target_name, RobotPose& pose,
                                 const RobotConfig& config);
    bool cancel_navigation();

private:
    bool goal_active_ = false;
};

#endif
