#pragma once

#include <string>

#include <nlohmann/json.hpp>

#include "common/result.hpp"

namespace cpdm {

/* Sends a JSON-RPC request to a running daemon. `url` normally looks like
 * http://127.0.0.1:6800/jsonrpc. */
Result<nlohmann::json> rpc_call(const std::string &url, const std::string &token,
                                const std::string &method,
                                const nlohmann::json &params);

} // namespace cpdm
