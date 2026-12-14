#include "NavigationHttpClient.h"

#include "httplib.h"

#include <chrono>
#include <iostream>
#include <mutex>
#include <thread>

namespace {

int failures = 0;
std::vector<json> received_tasks;
std::vector<std::string> received_task_auth;
bool destinations_request_had_auth = false;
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
    server.Get("/destinations", [](const httplib::Request& request, httplib::Response& response) {
        {
            std::lock_guard<std::mutex> lock(received_task_mutex);
            destinations_request_had_auth = request.has_header("Authorization");
        }
        response.set_content(
            R"({"success":true,"map":"room3_clean","destinations":["home","table1","door"]})",
            "application/json");
    });
    server.Post("/tasks", [](const httplib::Request& request, httplib::Response& response) {
        const json task = json::parse(request.body);
        if (task.value("target", std::string()) == "table1") {
            response.set_content(
                R"({"success":false,"message":"simulated rejection"})",
                "application/json");
            return;
        }
        std::string task_id;
        {
            std::lock_guard<std::mutex> lock(received_task_mutex);
            received_tasks.push_back(task);
            received_task_auth.push_back(request.get_header_value("Authorization"));
            task_id = "test-task-" + std::to_string(received_tasks.size());
        }
        const json reply = {
            {"success", true},
            {"status", "test_only"},
            {"executed", false},
            {"task_id", task_id}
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

    NavigationHttpClient client("127.0.0.1", port, "test-token");
    std::vector<NavigationDestination> destinations;
    std::string revision;
    std::string error;
    check(client.fetch_destinations(destinations, revision, error),
          "fetches the string destination catalog");
    check(revision == "room3_clean", "retains the map name");
    bool get_had_auth = false;
    {
        std::lock_guard<std::mutex> lock(received_task_mutex);
        get_had_auth = destinations_request_had_auth;
    }
    check(!get_had_auth,
          "does not send a token to the public destinations endpoint");
    check(destinations.size() == 3 && destinations[0].id == "home" &&
              destinations[0].name == "home",
          "converts destination IDs into validated catalog entries");
    std::string destination_id;
    check(NavigationHttpClient::find_destination_id(
              destinations, "door", destination_id, error) &&
              destination_id == "door",
          "resolves an exact destination ID");
    check(NavigationHttpClient::find_destination_id(
              destinations, "home", destination_id, error) &&
              destination_id == "home",
          "resolves another exact destination ID");
    check(!NavigationHttpClient::find_destination_id(
              destinations, "不存在", destination_id, error),
          "rejects a destination outside the catalog");

    json reply;
    check(client.submit_navigation({"door", "home"}, reply, error),
          "submits each destination as an individual task");
    std::vector<json> captured_tasks;
    std::vector<std::string> captured_auth;
    {
        std::lock_guard<std::mutex> lock(received_task_mutex);
        captured_tasks = received_tasks;
        captured_auth = received_task_auth;
    }
    check(captured_tasks.size() == 2 &&
              captured_tasks[0] ==
                  json({{"command", "goto"}, {"target", "door"}}) &&
              captured_tasks[1] ==
                  json({{"command", "goto"}, {"target", "home"}}),
          "posts only the confirmed destination IDs in order");
    check(captured_auth.size() >= 2 &&
              captured_auth[0] == "Bearer test-token" &&
              captured_auth[1] == "Bearer test-token",
          "sends the Bearer token with task submissions");
    check(reply["status"] == "test_only" && !reply["executed"].get<bool>() &&
              reply["tasks"].size() == 2,
          "preserves test-only status across sequential submissions");

    check(!client.submit_navigation({"door", "table1"}, reply, error),
          "stops a sequence when a later destination is rejected");
    check(reply["submitted_count"] == 1 &&
              reply["tasks"].size() == 1 &&
              error.find("前 1 個目的地任務已提交") != std::string::npos,
          "reports successful earlier submissions when a later one fails");

    check(!client.submit_navigation({}, reply, error),
          "rejects an empty navigation task");
    check(!client.submit_navigation({"door", ""}, reply, error),
          "rejects an empty ID before submitting any part of a sequence");

    check(client.submit_stop(reply, error), "submits a stop command");
    {
        std::lock_guard<std::mutex> lock(received_task_mutex);
        check(received_tasks.size() == 4 &&
                  received_tasks.back() == json({{"command", "stop"}}),
              "posts stop without a movement target");
    }

    NavigationHttpClient client_without_token("127.0.0.1", port, "");
    const auto received_task_count = [] {
        std::lock_guard<std::mutex> lock(received_task_mutex);
        return received_tasks.size();
    };
    const std::size_t tasks_before_missing_token = received_task_count();
    check(!client_without_token.submit_stop(reply, error) &&
              error.find("ROBOT_TOKEN") != std::string::npos &&
              received_task_count() == tasks_before_missing_token,
          "rejects a task locally when the token is missing");

    server.stop();
    server_thread.join();
    return failures == 0 ? 0 : 1;
}
