#include "NavigationBridge.h"
#include "RobotNAV.h"

#include <cmath>
#include <iostream>

NavigationResult NavigationBridge::navigate_to(double x, double y, const std::string& frame,
                                                const std::string& target_name, RobotPose& pose,
                                                const RobotConfig& config) {
    if (!std::isfinite(x) || !std::isfinite(y) || frame.empty()) {
        std::cerr << "[NAV MOCK] 拒絕無效目標。" << std::endl;
        return NavigationResult::Rejected;
    }

    std::cout << "[NAV MOCK] 開始模擬導航目標: " << target_name
              << " | frame=" << frame
              << " | x=" << x << ", y=" << y << std::endl;

    if (!navigate_to_target(x, y, pose, config, target_name)) {
        std::cout << "[NAV MOCK] 導航失敗；沒有回報抵達。" << std::endl;
        return NavigationResult::Blocked;
    }

    std::cout << "[NAV MOCK] 模擬導航成功（只更新程式內位置，不會控制實體車）。"
              << std::endl;
    return NavigationResult::Succeeded;
}

bool NavigationBridge::cancel_navigation() {
    std::cout << "[NAV MOCK] 模擬導航是同步執行；目前沒有可取消的進行中目標。"
              << std::endl;
    return false;
}
