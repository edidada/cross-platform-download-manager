#include "rpc/json_rpc.hpp"

#include "common/result.hpp"
#include "engine/engine.hpp"

#include <cstdint>
#include <exception>
#include <limits>
#include <optional>
#include <string>

namespace cpdm {
namespace {

struct RpcException {
    int code;
    std::string message;
};

RpcException map_error(const Error &error) {
    switch (static_cast<ErrorCode>(error.code)) {
    case ErrorCode::NotFound:
        return RpcException{-32001, error.message};
    case ErrorCode::Conflict:
        return RpcException{-32002, error.message};
    case ErrorCode::InvalidArgument:
    case ErrorCode::NotSupported:
        return RpcException{-32602, error.message};
    default:
        return RpcException{-32603, error.message};
    }
}

uint64_t parse_task_id(const nlohmann::json &params) {
    if (!params.is_object() || !params.contains("taskId")) {
        throw RpcException{-32602, "missing taskId"};
    }
    const auto &value = params["taskId"];
    if (value.is_string()) {
        try {
            return std::stoull(value.get<std::string>());
        } catch (...) {
            throw RpcException{-32602, "taskId must be a numeric string"};
        }
    }
    if (value.is_number_unsigned()) {
        return value.get<uint64_t>();
    }
    if (value.is_number_integer()) {
        auto signed_value = value.get<int64_t>();
        if (signed_value < 0) {
            throw RpcException{-32602, "taskId must be non-negative"};
        }
        return static_cast<uint64_t>(signed_value);
    }
    throw RpcException{-32602, "taskId must be a string or number"};
}

std::optional<uint64_t> unsigned_number(const nlohmann::json &value) {
    if (value.is_number_unsigned()) {
        return value.get<uint64_t>();
    }
    if (value.is_number_integer()) {
        auto signed_value = value.get<int64_t>();
        if (signed_value >= 0) {
            return static_cast<uint64_t>(signed_value);
        }
        return std::nullopt;
    }
    if (value.is_number_float()) {
        double number = value.get<double>();
        if (number >= 0 && number <= 9007199254740992.0) {
            return static_cast<uint64_t>(number);
        }
    }
    return std::nullopt;
}

std::optional<int> signed_number(const nlohmann::json &value) {
    if (value.is_number_integer()) {
        return static_cast<int>(value.get<int64_t>());
    }
    if (value.is_number_unsigned()) {
        auto number = value.get<uint64_t>();
        if (number <= static_cast<uint64_t>(std::numeric_limits<int>::max())) {
            return static_cast<int>(number);
        }
        return std::nullopt;
    }
    if (value.is_number_float()) {
        double number = value.get<double>();
        if (number >= static_cast<double>(std::numeric_limits<int>::min()) &&
            number <= static_cast<double>(std::numeric_limits<int>::max())) {
            return static_cast<int>(number);
        }
    }
    return std::nullopt;
}

const nlohmann::json &object_params(const nlohmann::json &params) {
    if (!params.is_object()) {
        throw RpcException{-32602, "params must be an object"};
    }
    return params;
}

} // namespace

RpcDispatcher::RpcDispatcher(Engine &engine, std::string token)
    : engine_(engine), token_(std::move(token)) {}

bool RpcDispatcher::authorized(const std::string &authorization_header) const {
    if (token_.empty()) {
        return true;
    }
    return authorization_header == "Bearer " + token_;
}

std::optional<nlohmann::json> RpcDispatcher::handle(const nlohmann::json &request) {
    bool has_id = request.is_object() && request.contains("id");
    nlohmann::json id = has_id ? request["id"] : nlohmann::json(nullptr);
    try {
        if (!request.is_object()) {
            throw RpcException{-32600, "request must be a JSON object"};
        }
        if (request.value("jsonrpc", std::string()) != "2.0") {
            throw RpcException{-32600, "jsonrpc must be \"2.0\""};
        }
        if (!request.contains("method") || !request["method"].is_string()) {
            throw RpcException{-32600, "missing method"};
        }
        std::string method = request["method"].get<std::string>();
        nlohmann::json params =
            request.contains("params") ? request["params"] : nlohmann::json::object();
        nlohmann::json result = dispatch(method, params);
        if (!has_id) {
            return std::nullopt;
        }
        return nlohmann::json{{"jsonrpc", "2.0"}, {"id", id}, {"result", result}};
    } catch (const RpcException &error) {
        if (!has_id) {
            return std::nullopt;
        }
        return nlohmann::json{{"jsonrpc", "2.0"},
                              {"id", id},
                              {"error",
                               {{"code", error.code}, {"message", error.message}}}};
    } catch (const std::exception &error) {
        if (!has_id) {
            return std::nullopt;
        }
        return nlohmann::json{{"jsonrpc", "2.0"},
                              {"id", id},
                              {"error",
                               {{"code", -32603}, {"message", error.what()}}}};
    }
}

nlohmann::json RpcDispatcher::dispatch(const std::string &method,
                                       const nlohmann::json &params) {
    if (method == "cpdm.add") {
        const auto &object = object_params(params);
        TaskSpec spec;
        if (object.contains("torrentPath") && object["torrentPath"].is_string()) {
            spec.torrent_path = object["torrentPath"].get<std::string>();
            spec.url = spec.torrent_path;
        } else if (object.contains("url") && object["url"].is_string()) {
            spec.url = object["url"].get<std::string>();
        } else {
            throw RpcException{-32602, "missing url or torrentPath"};
        }
        if (object.contains("options")) {
            if (!object["options"].is_object()) {
                throw RpcException{-32602, "options must be an object"};
            }
            const auto &options = object["options"];
            if (options.contains("outputDir") && options["outputDir"].is_string()) {
                spec.output_dir = options["outputDir"].get<std::string>();
            }
            if (options.contains("filename") && options["filename"].is_string()) {
                spec.filename = options["filename"].get<std::string>();
            }
            if (options.contains("maxSegments")) {
                if (auto number = unsigned_number(options["maxSegments"]); number.has_value()) {
                    spec.max_segments = static_cast<uint32_t>(*number);
                }
            }
            if (options.contains("speedLimitBps")) {
                if (auto number = unsigned_number(options["speedLimitBps"]);
                    number.has_value()) {
                    spec.speed_limit_bps = *number;
                }
            }
            if (options.contains("priority")) {
                if (auto number = signed_number(options["priority"]); number.has_value()) {
                    spec.priority = *number;
                }
            }
            if (options.contains("sha256") && options["sha256"].is_string()) {
                spec.expected_sha256 = options["sha256"].get<std::string>();
            }
            if (options.contains("overwrite") && options["overwrite"].is_boolean()) {
                spec.overwrite = options["overwrite"].get<bool>();
            }
        }
        auto result = engine_.add(std::move(spec));
        if (!result) {
            throw map_error(result.error());
        }
        return nlohmann::json{{"taskId", std::to_string(result.value())}};
    }
    if (method == "cpdm.pause" || method == "cpdm.resume" || method == "cpdm.cancel") {
        uint64_t id = parse_task_id(object_params(params));
        Result<void> result = method == "cpdm.pause"
                                  ? engine_.pause(id)
                                  : (method == "cpdm.resume" ? engine_.resume(id)
                                                             : engine_.cancel(id));
        if (!result) {
            throw map_error(result.error());
        }
        return nlohmann::json{{"accepted", true}};
    }
    if (method == "cpdm.remove") {
        const auto &object = object_params(params);
        uint64_t id = parse_task_id(object);
        bool delete_files = object.value("deleteFiles", false);
        auto result = engine_.remove(id, delete_files);
        if (!result) {
            throw map_error(result.error());
        }
        return nlohmann::json{{"accepted", true}};
    }
    if (method == "cpdm.getStatus") {
        uint64_t id = parse_task_id(object_params(params));
        auto result = engine_.snapshot(id);
        if (!result) {
            throw map_error(result.error());
        }
        return result.value();
    }
    if (method == "cpdm.list") {
        const auto &object = object_params(params);
        std::optional<std::string> state;
        if (object.contains("state") && object["state"].is_string()) {
            state = object["state"].get<std::string>();
        }
        size_t limit = 0;
        if (object.contains("limit")) {
            if (auto number = unsigned_number(object["limit"]); number.has_value()) {
                limit = static_cast<size_t>(*number);
            }
        }
        auto result = engine_.list(std::move(state), limit);
        if (!result) {
            throw map_error(result.error());
        }
        return result.value();
    }
    if (method == "cpdm.setOptions") {
        const auto &object = object_params(params);
        uint64_t id = parse_task_id(object);
        if (!object.contains("options") || !object["options"].is_object()) {
            throw RpcException{-32602, "missing options"};
        }
        auto result = engine_.set_task_options(id, object["options"]);
        if (!result) {
            throw map_error(result.error());
        }
        return nlohmann::json{{"accepted", true}};
    }
    if (method == "cpdm.getGlobalStats") {
        auto result = engine_.stats();
        if (!result) {
            throw map_error(result.error());
        }
        return result.value();
    }
    if (method == "cpdm.setGlobalOptions") {
        const auto &object = object_params(params);
        const nlohmann::json &options =
            object.contains("options") && object["options"].is_object() ? object["options"]
                                                                         : object;
        auto result = engine_.set_global_options(options);
        if (!result) {
            throw map_error(result.error());
        }
        return nlohmann::json{{"accepted", true}};
    }
    throw RpcException{-32601, "method not found: " + method};
}

} // namespace cpdm
