#include "common/log.hpp"
#include "common/native_messaging.hpp"
#include "rpc/client.hpp"

#include <cpdm/version.h>

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <cstdlib>
#include <iostream>
#include <string>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

namespace {

std::string setting(const nlohmann::json &message, const char *key,
                    const char *environment) {
    if (message.contains(key) && message[key].is_string()) {
        std::string value = message[key].get<std::string>();
        if (!value.empty()) {
            return value;
        }
    }
    if (const char *env = std::getenv(environment); env != nullptr && *env != '\0') {
        return env;
    }
    return {};
}

nlohmann::json error_json(const std::string &code, const std::string &message) {
    return nlohmann::json{{"ok", false},
                          {"error", {{"code", code}, {"message", message}}}};
}

nlohmann::json handle_message(const nlohmann::json &message) {
    if (!message.is_object()) {
        return error_json("invalid_request", "message must be a JSON object");
    }
    if (!message.contains("method") || !message["method"].is_string()) {
        return error_json("invalid_request", "missing method");
    }
    std::string method = message["method"].get<std::string>();
    if (method == "cpdm.ping") {
        return nlohmann::json{{"ok", true},
                              {"result", {{"version", CPDM_VERSION_STRING},
                                          {"protocol", "native-messaging"}}}};
    }
    std::string url = setting(message, "rpcUrl", "CPDM_RPC_URL");
    if (url.empty()) {
        url = "http://127.0.0.1:6800/jsonrpc";
    }
    std::string token = setting(message, "token", "CPDM_RPC_TOKEN");
    nlohmann::json params =
        message.contains("params") ? message["params"] : nlohmann::json::object();
    auto result = cpdm::rpc_call(url, token, method, params);
    if (!result) {
        return error_json(std::to_string(result.error().code), result.error().message);
    }
    return nlohmann::json{{"ok", true}, {"result", result.value()}};
}

} // namespace

int main() {
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    cpdm::init_logging(false);
    while (true) {
        auto message = cpdm::read_native_message(std::cin);
        if (!message) {
            if (message.error().code == static_cast<int>(cpdm::ErrorCode::Conflict)) {
                return 0; // clean EOF
            }
            spdlog::error("native host read error: {}", message.error().message);
            return 1;
        }
        nlohmann::json request = nlohmann::json::parse(message.value(), nullptr, false);
        nlohmann::json response =
            request.is_discarded()
                ? error_json("parse_error", "invalid JSON request")
                : handle_message(request);
        auto written = cpdm::write_native_message(std::cout, response.dump());
        if (!written) {
            return 1;
        }
    }
}
