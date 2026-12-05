#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>

#include "common/result.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
using cpdm_socket_t = SOCKET;
#else
using cpdm_socket_t = int;
#endif

namespace cpdm::net {

#ifdef _WIN32
constexpr cpdm_socket_t kInvalidSocket = INVALID_SOCKET;
#else
constexpr cpdm_socket_t kInvalidSocket = -1;
#endif

bool startup();
void cleanup();

bool valid_socket(cpdm_socket_t s);
void close_socket(cpdm_socket_t s);
int last_error();
std::string error_message(int code);

struct HttpRequest {
    std::string method = "POST";
    std::string target = "/";
    std::map<std::string, std::string> headers;
    std::string body;
};

struct HttpResponse {
    int status = 0;
    std::string reason;
    std::map<std::string, std::string> headers; // lower-case keys
    std::string body;
};

/* Small blocking HTTP/1.1 client used by the CLI and RPC tests. */
Result<HttpResponse> http_request(const std::string &url, const HttpRequest &request,
                                  int timeout_ms = 15000);

class TcpListener {
public:
    TcpListener() = default;
    ~TcpListener();
    TcpListener(const TcpListener &) = delete;
    TcpListener &operator=(const TcpListener &) = delete;

    Result<void> listen(const std::string &bind_address, uint16_t port);
    uint16_t port() const { return port_; }
    /* Returns kInvalidSocket on timeout (not an error). */
    Result<cpdm_socket_t> accept(int timeout_ms);
    void close();

private:
    cpdm_socket_t socket_ = kInvalidSocket;
    uint16_t port_ = 0;
};

Result<void> send_all(cpdm_socket_t socket, const void *data, size_t len);
Result<size_t> recv_some(cpdm_socket_t socket, void *data, size_t len);
void set_socket_timeouts(cpdm_socket_t socket, int timeout_ms);

} // namespace cpdm::net
