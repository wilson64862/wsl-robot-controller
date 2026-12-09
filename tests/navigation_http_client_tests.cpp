#include "NavigationHttpClient.h"

#include "httplib.h"

#include <chrono>
#include <iostream>
#include <mutex>
#include <thread>

namespace {

int failures = 0;
json received_task;
std::mutex received_task_mutex;

void check(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << std::endl;
        ++failures;
    }
}

}

int main() {
    httplib::Server server;
    server.Get("/destinations", [](const httplib::Request&, httplib::Response& response) {
        response.set_content(
            R"({"catalog_version":1,"revision":"test-map","destinations":[{"id":"living_room","name":"客廳","aliases":["起居室"]},{"id":"kitchen","name":"廚房","aliases":[]}]})",
            "application/json");
    });
    server.Post("/tasks", [](const httplib::Request& request, httplib::Response& response) {
        json task = json::parse(request.body);
        {
            std::lock_guard<std::mutex> lock(received_task_mutex);
            received_task = task;
        }
        const json reply = {
            {"protocol_version", 1},
            {"message_type", "reply"},
            {"task_id", task["task_id"]},
            {"sequence", 0},
            {"status", "accepted"},
            {"terminal", false}
        };
        response.set_content(reply.dump(), "application/json");
    });

    const int port = server.bind_to_any_port("127.0.0.1");
    check(port > 0, "test server binds to an ephemeral port");
    if (port <= 0) {
        return 1;
    }
    std::thread server_thread([&server] {
        server.listen_after_bind();
    });

    bool ready = false;
    for (int attempt = 0; attempt < 50 && !ready; ++attempt) {
        httplib::Client probe("127.0.0.1", port);
        auto response = probe.Get("/destinations");
        ready = response && response->status == 200;
        if (!ready) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    }
    check(ready, "test server starts listening");
    if (!ready) {
        server.stop();
        server_thread.join();
        return 1;
    }

    NavigationHttpClient client("127.0.0.1", port);
    std::vector<NavigationDestination> destinations;
    std::string revision;
    std::string error;
    check(client.fetch_destinations(destinations, revision, error),
          "fetches the destination catalog");
    check(revision == "test-map", "retains catalog revision");
    std::string destination_id;
    check(NavigationHttpClient::find_destination_id(
              destinations, "起居室", destination_id, error) &&
              destination_id == "living_room",
          "resolves an exact destination alias");
    check(!NavigationHttpClient::find_destination_id(
              destinations, "不存在", destination_id, error),
          "rejects a destination outside the catalog");

    json reply;
    check(client.submit_navigation({"living_room", "kitchen"}, reply, error),
          "submits a navigation task");
    json captured_task;
    {
        std::lock_guard<std::mutex> lock(received_task_mutex);
        captured_task = received_task;
    }
    check(captured_task["task"]["steps"].size() == 2,
          "submits every requested destination in order");
    check(captured_task["task"]["steps"][0]["sequence"] == 0 &&
              captured_task["task"]["steps"][1]["sequence"] == 1 &&
              captured_task["task"]["steps"][0]["destination_id"] == "living_room",
          "uses the versioned task sequence and destination IDs");
    check(!client.submit_navigation({}, reply, error),
          "rejects an empty navigation task");

    server.stop();
    server_thread.join();
    return failures == 0 ? 0 : 1;
}
