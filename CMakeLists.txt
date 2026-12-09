cmake_minimum_required(VERSION 3.14)
project(ComplexRobotNavigator CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# 尋找第三方庫
find_package(OpenSSL REQUIRED)
find_package(Threads REQUIRED)

include_directories(${CMAKE_CURRENT_SOURCE_DIR})

# 將所有分割的原始碼加入執行檔定義
add_executable(robot_navigator
    main.cpp
    RobotAI.cpp
    RobotNAV.cpp
    NavigationBridge.cpp
    NavigationHttpClient.cpp
)

# 連結庫
target_link_libraries(robot_navigator
    PRIVATE
        OpenSSL::SSL
        OpenSSL::Crypto
        Threads::Threads
)

include(CTest)
if(BUILD_TESTING)
    add_executable(navigation_http_client_tests
        tests/navigation_http_client_tests.cpp
        NavigationHttpClient.cpp
    )
    target_link_libraries(navigation_http_client_tests
        PRIVATE
            Threads::Threads
    )
    add_test(NAME navigation_http_client_tests COMMAND navigation_http_client_tests)
endif()