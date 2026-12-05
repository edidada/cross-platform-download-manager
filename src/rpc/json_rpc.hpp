#pragma once

#include <optional>
#include <string>

#include <nlohmann/json.hpp>

namespace cpdm {

class Engine;

/* JSON-RPC 2.0 dispatcher implementing the cpdm.* namespace from
 * docs/high-level-design.md section 11. */
class RpcDispatcher {
public:
    RpcDispatcher(Engine &engine, std::string token);

    /* Returns std::nullopt for notifications (requests without an id). */
    std::optional<nlohmann::json> handle(const nlohmann::json &request);

    bool authorized(const std::string &authorization_header) const;
    const std::string &token() const { return token_; }

private:
    nlohmann::json dispatch(const std::string &method, const nlohmann::json &params);

    Engine &engine_;
    std::string token_;
};

} // namespace cpdm
