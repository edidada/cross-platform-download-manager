#include "rpc/client.hpp"

#include "common/net.hpp"

#include <string>

namespace cpdm {

Result<nlohmann::json> rpc_call(const std::string &url, const std::string &token,
                                const std::string &method,
                                const nlohmann::json &params) {
    nlohmann::json request;
    request["jsonrpc"] = "2.0";
    request["id"] = 1;
    request["method"] = method;
    request["params"] = params;

    net::HttpRequest http;
    http.method = "POST";
    http.target = "/jsonrpc";
    http.headers["Content-Type"] = "application/json";
    if (!token.empty()) {
        http.headers["Authorization"] = "Bearer " + token;
    }
    http.body = request.dump();

    auto response = net::http_request(url, http);
    if (!response) {
        return response.error();
    }
    if (response.value().status == 401) {
        return make_error(ErrorCode::Conflict, "RPC authentication failed");
    }
    auto parsed = nlohmann::json::parse(response.value().body, nullptr, false);
    if (parsed.is_discarded()) {
        return make_error(ErrorCode::Network, "invalid JSON-RPC response");
    }
    if (parsed.contains("error")) {
        const auto &error = parsed["error"];
        int code = error.value("code", -32603);
        std::string message = error.value("message", "RPC error");
        ErrorCode mapped = ErrorCode::Internal;
        if (code == -32001) {
            mapped = ErrorCode::NotFound;
        } else if (code == -32002) {
            mapped = ErrorCode::Conflict;
        } else if (code == -32602 || code == -32600) {
            mapped = ErrorCode::InvalidArgument;
        }
        return make_error(mapped, message);
    }
    if (!parsed.contains("result")) {
        return make_error(ErrorCode::Network, "JSON-RPC response has no result");
    }
    return parsed["result"];
}

} // namespace cpdm
