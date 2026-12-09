#include "NavigationHttpClient.h"

#include "httplib.h"

#include <atomic>
#include <chrono>
#include <set>
#include <stdexcept>
#include <utility>

namespace {

bool valid_client_config(const std::string& host, int port, std::string& error) {
    if (host.empty()) {
        error = "NAV_HOST 未設定。";
        return false;
    }
    if (port < 1 || port > 65535) {
        error = "NAV_PORT 必須是 1 到 65535 之間的埠號。";
        return false;
    }
    return true;
}

bool parse_http_json(const httplib::Result& response, json& body,
                     const std::string& operation, std::string& error) {
    if (!response) {
        error = operation + "連線失敗: " + httplib::to_string(response.error());
        return false;
    }
    if (response->status != 200) {
        error = operation + "回傳 HTTP " + std::to_string(response->status) +
            (response->body.empty() ? "" : ": " + response->body);
        return false;
    }
    try {
        body = json::parse(response->body);
    } catch (const json::exception& exception) {
        error = operation + "回傳無效 JSON: " + exception.what();
        return false;
    }
    return true;
}

bool valid_reply(const json& reply, const std::string& task_id,
                 std::string& error) {
    if (!reply.is_object() ||
        !reply.contains("protocol_version") ||
        !reply["protocol_version"].is_number_integer() ||
        reply["protocol_version"].get<int>() != 1 ||
        reply.value("message_type", std::string()) != "reply" ||
        reply.value("task_id", std::string()) != task_id ||
        !reply.contains("sequence") || !reply["sequence"].is_number_integer() ||
        reply["sequence"].get<long long>() < 0 ||
        !reply.contains("status") || !reply["status"].is_string() ||
        !reply.contains("terminal") || !reply["terminal"].is_boolean()) {
        error = "導航端回覆格式或 task_id 不符合通訊協定。";
        return false;
    }

    const std::string status = reply["status"].get<std::string>();
    const bool terminal = reply["terminal"].get<bool>();
    const bool non_terminal_status = status == "accepted" || status == "running";
    const bool terminal_status =
        status == "succeeded" || status == "failed" || status == "cancelled";
    if ((!non_terminal_status && !terminal_status) ||
        terminal != terminal_status) {
        error = "導航端回覆了不支援的狀態或錯誤的 terminal 值。";
        return false;
    }
    if (terminal &&
        (!reply.contains("result") || !reply["result"].is_object() ||
         !reply["result"].contains("code") ||
         !reply["result"]["code"].is_string() ||
         reply["result"]["code"].get<std::string>().empty() ||
         !reply["result"].contains("message") ||
         !reply["result"]["message"].is_string() ||
         reply["result"]["message"].get<std::string>().empty())) {
        error = "導航端的終止回覆缺少有效的 result。";
        return false;
    }
    return true;
}

std::string next_task_id() {
    static std::atomic<unsigned long long> counter{0};
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    return "voice-" + std::to_string(now) + "-" +
        std::to_string(counter.fetch_add(1));
}

}

NavigationHttpClient::NavigationHttpClient(std::string host, int port)
    : host_(std::move(host)), port_(port) {}

bool NavigationHttpClient::fetch_destinations(
    std::vector<NavigationDestination>& destinations, std::string& revision,
    std::string& error) const {
    if (!valid_client_config(host_, port_, error)) {
        return false;
    }

    httplib::Client client(host_, port_);
    client.set_connection_timeout(3, 0);
    client.set_read_timeout(5, 0);
    json catalog;
    if (!parse_http_json(client.Get("/destinations"), catalog,
                         "取得導航目的地清單", error)) {
        return false;
    }
    if (!catalog.is_object() ||
        !catalog.contains("catalog_version") ||
        !catalog["catalog_version"].is_number_integer() ||
        catalog["catalog_version"].get<int>() != 1 ||
        !catalog.contains("revision") || !catalog["revision"].is_string() ||
        catalog["revision"].get<std::string>().empty() ||
        !catalog.contains("destinations") ||
        !catalog["destinations"].is_array()) {
        error = "導航端目的地清單格式不符合通訊協定。";
        return false;
    }

    std::vector<NavigationDestination> parsed;
    std::set<std::string> ids;
    for (const auto& entry : catalog["destinations"]) {
        if (!entry.is_object() ||
            !entry.contains("id") || !entry["id"].is_string() ||
            entry["id"].get<std::string>().empty() ||
            !entry.contains("name") || !entry["name"].is_string() ||
            entry["name"].get<std::string>().empty() ||
            !entry.contains("aliases") || !entry["aliases"].is_array()) {
            error = "導航端目的地包含無效的 id、name 或 aliases。";
            return false;
        }

        NavigationDestination destination;
        destination.id = entry["id"].get<std::string>();
        destination.name = entry["name"].get<std::string>();
        if (!ids.insert(destination.id).second) {
            error = "導航端目的地清單包含重複的 id: " + destination.id;
            return false;
        }
        for (const auto& alias : entry["aliases"]) {
            if (!alias.is_string() || alias.get<std::string>().empty()) {
                error = "導航端目的地包含無效的別名。";
                return false;
            }
            destination.aliases.push_back(alias.get<std::string>());
        }
        parsed.push_back(std::move(destination));
    }
    if (parsed.empty()) {
        error = "導航端目的地清單是空的。";
        return false;
    }

    destinations = std::move(parsed);
    revision = catalog["revision"].get<std::string>();
    return true;
}

bool NavigationHttpClient::find_destination_id(
    const std::vector<NavigationDestination>& destinations,
    const std::string& name, std::string& id, std::string& error) {
    std::string match;
    for (const auto& destination : destinations) {
        if (destination.name == name) {
            if (!match.empty() && match != destination.id) {
                error = "目的地名稱不明確: " + name;
                return false;
            }
            match = destination.id;
        }
        for (const auto& alias : destination.aliases) {
            if (alias == name) {
                if (!match.empty() && match != destination.id) {
                    error = "目的地名稱不明確: " + name;
                    return false;
                }
                match = destination.id;
            }
        }
    }
    if (match.empty()) {
        error = "導航端目的地清單中找不到: " + name;
        return false;
    }
    id = std::move(match);
    return true;
}

bool NavigationHttpClient::submit_navigation(
    const std::vector<std::string>& destination_ids, json& reply,
    std::string& error) const {
    if (destination_ids.empty() || destination_ids.size() > 128) {
        error = "導航任務必須包含 1 到 128 個目的地。";
        return false;
    }
    json steps = json::array();
    for (std::size_t index = 0; index < destination_ids.size(); ++index) {
        if (destination_ids[index].empty()) {
            error = "導航目的地 ID 不可為空。";
            return false;
        }
        steps.push_back({
            {"sequence", index},
            {"action", "navigate_to"},
            {"destination_id", destination_ids[index]}
        });
    }
    return submit_task(steps, reply, error);
}

bool NavigationHttpClient::submit_stop(json& reply, std::string& error) const {
    return submit_task(
        json::array({{{"sequence", 0}, {"action", "stop"}}}), reply, error);
}

bool NavigationHttpClient::submit_task(const json& steps, json& reply,
                                       std::string& error) const {
    if (!valid_client_config(host_, port_, error)) {
        return false;
    }
    const std::string task_id = next_task_id();
    const json request = {
        {"protocol_version", 1},
        {"message_type", "request"},
        {"task_id", task_id},
        {"sequence", 0},
        {"task", {{"type", "sequence"}, {"steps", steps}}}
    };

    httplib::Client client(host_, port_);
    client.set_connection_timeout(3, 0);
    client.set_read_timeout(10, 0);
    const auto response = client.Post(
        "/tasks", request.dump(), "application/json");
    if (!parse_http_json(response, reply, "傳送導航任務", error)) {
        return false;
    }
    return valid_reply(reply, task_id, error);
}
