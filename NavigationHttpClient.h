#ifndef NAVIGATION_HTTP_CLIENT_H
#define NAVIGATION_HTTP_CLIENT_H

#include "RobotTypes.h"

#include <string>
#include <vector>

struct NavigationDestination {
    std::string id;
    std::string name;
    std::vector<std::string> aliases;
};

class NavigationHttpClient {
public:
    NavigationHttpClient(std::string host, int port, std::string token);

    bool fetch_destinations(std::vector<NavigationDestination>& destinations,
                            std::string& revision, std::string& error) const;
    static bool find_destination_id(
        const std::vector<NavigationDestination>& destinations,
        const std::string& name, std::string& id, std::string& error);
    bool submit_navigation(const std::vector<std::string>& destination_ids,
                           json& reply, std::string& error) const;
    bool submit_stop(json& reply, std::string& error) const;

private:
    bool submit_task(const json& command, json& reply, std::string& error) const;

    std::string host_;
    int port_;
    std::string token_;
};

#endif
