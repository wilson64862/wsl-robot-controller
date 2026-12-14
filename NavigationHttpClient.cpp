#include "NavigationHttpClient.h"

#include "httplib.h"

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

bool valid_token(const std::string& token, std::string& error) {
    if (token.empty()) {
        error = "未設定 ROBOT_TOKEN，無法傳送導航任務。";
        return false;
    }
    for (unsigned char character : token) {
        if (character <= 0x20 || character >= 0x7f) {
            error = "ROBOT_TOKEN 含有空白或控制字元，無法建立 Authorization 標頭。";
            return false;
        }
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

bool valid_reply(const json& reply, std::string& error) {
    if (!reply.is_object() || !reply.contains("success") ||
        !reply["success"].is_boolean()) {
        error = "導航端回覆缺少有效的 success 欄位。";
        return false;
    }
    if (!reply["success"].get<bool>()) {
        error = "導航端拒絕任務。";
        if (reply.contains("message") && reply["message"].is_string() &&
            !reply["message"].get<std::string>().empty()) {
            error += " " + reply["message"].get<std::string>();
        }
        return false;
    }

    if (!reply.contains("task_id") || !reply["task_id"].is_string() ||
        reply["task_id"].get<std::string>().empty() ||
        !reply.contains("status") || !reply["status"].is_string() ||
        reply["status"].get<std::string>().empty() ||
        !reply.contains("executed") || !reply["executed"].is_boolean()) {
        error = "導航端回覆缺少有效的 task_id、status 或 executed 欄位。";
        return false;
    }
    return true;
}

}

NavigationHttpClient::NavigationHttpClient(
    std::string host, int port, std::string token)
    : host_(std::move(host)), port_(port), token_(std::move(token)) {}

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
    if (!catalog.is_object() || !catalog.contains("destinations") ||
        !catalog["destinations"].is_array()) {
        error = "導航端目的地清單格式不符合通訊協定。";
        return false;
    }

    const bool simple_catalog = !catalog.contains("catalog_version");
    std::string parsed_revision;
    if (simple_catalog) {
        if (!catalog.contains("success") || !catalog["success"].is_boolean() ||
            !catalog["success"].get<bool>() ||
            !catalog.contains("map") || !catalog["map"].is_string() ||
            catalog["map"].get<std::string>().empty()) {
            error = "導航端目的地回覆缺少有效的 success 或 map 欄位。";
            return false;
        }
        parsed_revision = catalog["map"].get<std::string>();
    } else {
        if (!catalog["catalog_version"].is_number_integer() ||
            catalog["catalog_version"].get<int>() != 1 ||
            !catalog.contains("revision") || !catalog["revision"].is_string() ||
            catalog["revision"].get<std::string>().empty()) {
            error = "導航端目的地清單格式不符合通訊協定。";
            return false;
        }
        parsed_revision = catalog["revision"].get<std::string>();
    }

    std::vector<NavigationDestination> parsed;
    std::set<std::string> ids;
    for (const auto& entry : catalog["destinations"]) {
        NavigationDestination destination;
        if (simple_catalog && entry.is_string() &&
            !entry.get<std::string>().empty()) {
            destination.id = entry.get<std::string>();
            destination.name = destination.id;
        } else if (!simple_catalog && entry.is_object() &&
                   entry.contains("id") && entry["id"].is_string() &&
                   !entry["id"].get<std::string>().empty() &&
                   entry.contains("name") && entry["name"].is_string() &&
                   !entry["name"].get<std::string>().empty() &&
                   entry.contains("aliases") && entry["aliases"].is_array()) {
            destination.id = entry["id"].get<std::string>();
            destination.name = entry["name"].get<std::string>();
            for (const auto& alias : entry["aliases"]) {
                if (!alias.is_string() || alias.get<std::string>().empty()) {
                    error = "導航端目的地包含無效的別名。";
                    return false;
                }
                destination.aliases.push_back(alias.get<std::string>());
            }
        } else {
            error = "導航端目的地包含無效的 ID、名稱或別名。";
            return false;
        }

        if (!ids.insert(destination.id).second) {
            error = "導航端目的地清單包含重複的 id: " + destination.id;
            return false;
        }
        parsed.push_back(std::move(destination));
    }
    if (parsed.empty()) {
        error = "導航端目的地清單是空的。";
        return false;
    }

    destinations = std::move(parsed);
    revision = std::move(parsed_revision);
    return true;
}

bool NavigationHttpClient::find_destination_id(
    const std::vector<NavigationDestination>& destinations,
    const std::string& name, std::string& id, std::string& error) {
    std::string match;
    for (const auto& destination : destinations) {
        if (destination.id == name || destination.name == name) {
            if (!match.empty() && match != destination.id) {
                error = "目的地名稱或 ID 不明確: " + name;
                return false;
            }
            match = destination.id;
        }
        for (const auto& alias : destination.aliases) {
            if (alias == name) {
                if (!match.empty() && match != destination.id) {
                    error = "目的地名稱或 ID 不明確: " + name;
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
    for (const auto& destination_id : destination_ids) {
        if (destination_id.empty()) {
            error = "導航目的地 ID 不可為空。";
            return false;
        }
    }

    json replies = json::array();
    bool all_executed = true;
    bool all_test_only = true;
    for (std::size_t index = 0; index < destination_ids.size(); ++index) {
        json task_reply;
        std::string task_error;
        if (!submit_task(
                {{"command", "goto"}, {"target", destination_ids[index]}},
                task_reply, task_error)) {
            if (index == 0) {
                error = std::move(task_error);
            } else {
                reply = {
                    {"success", false},
                    {"status", "partial_submission"},
                    {"executed", false},
                    {"submitted_count", index},
                    {"tasks", std::move(replies)}
                };
                error = "前 " + std::to_string(index) +
                    " 個目的地任務已提交；後續任務提交失敗: " + task_error;
            }
            return false;
        }
        all_executed = all_executed &&
            task_reply["executed"].get<bool>();
        all_test_only = all_test_only &&
            task_reply["status"].get<std::string>() == "test_only";
        replies.push_back(std::move(task_reply));
    }

    if (replies.size() == 1) {
        reply = std::move(replies[0]);
    } else {
        reply = {
            {"success", true},
            {"status", all_test_only ? "test_only" : "multiple_submitted"},
            {"executed", all_executed},
            {"task_id", replies.back()["task_id"]},
            {"tasks", std::move(replies)}
        };
    }
    return true;
}

bool NavigationHttpClient::submit_stop(json& reply, std::string& error) const {
    return submit_task({{"command", "stop"}}, reply, error);
}

bool NavigationHttpClient::submit_task(const json& command, json& reply,
                                       std::string& error) const {
    if (!valid_client_config(host_, port_, error) ||
        !valid_token(token_, error)) {
        return false;
    }

    httplib::Client client(host_, port_);
    client.set_connection_timeout(3, 0);
    client.set_read_timeout(10, 0);
    const httplib::Headers headers = {
        {"Authorization", "Bearer " + token_}
    };
    const auto response = client.Post(
        "/tasks", headers, command.dump(), "application/json");
    if (!parse_http_json(response, reply, "傳送導航任務", error)) {
        return false;
    }
    return valid_reply(reply, error);
}
