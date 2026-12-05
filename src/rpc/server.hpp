#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <thread>

#include "common/net.hpp"
#include "common/result.hpp"

namespace cpdm {

class Engine;

/* JSON-RPC 2.0 over HTTP. One request per connection; the default bind address
 * is loopback and the bearer token is required unless explicitly empty. */
class RpcServer {
public:
    RpcServer(Engine &engine, std::string bind_address, uint16_t port,
              std::string token);
    ~RpcServer();

    RpcServer(const RpcServer &) = delete;
    RpcServer &operator=(const RpcServer &) = delete;

    Result<uint16_t> start();
    void stop();
    uint16_t port() const { return port_; }

private:
    void run();
    void handle_client(cpdm_socket_t client);

    Engine &engine_;
    std::string bind_address_;
    uint16_t requested_port_ = 0;
    std::string token_;
    net::TcpListener listener_;
    std::thread thread_;
    std::atomic<bool> stopping_{false};
    uint16_t port_ = 0;
};

} // namespace cpdm
