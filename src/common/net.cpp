#include "common/net.hpp"

#include "common/uri.hpp"

#include <algorithm>
#include <cctype>
#include <csignal>
#include <cstring>
#include <mutex>
#include <sstream>

#ifdef _WIN32
#include <windows.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
#endif

namespace cpdm::net {
namespace {

#ifdef _WIN32
using address_length_t = int;
#else
using address_length_t = socklen_t;
#endif

std::string lower(std::string_view text) {
    std::string out(text);
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return out;
}

std::string trim(std::string_view text) {
    size_t begin = 0;
    size_t end = text.size();
    while (begin < end && (text[begin] == ' ' || text[begin] == '\t')) {
        ++begin;
    }
    while (end > begin && (text[end - 1] == ' ' || text[end - 1] == '\t' || text[end - 1] == '\r')) {
        --end;
    }
    return std::string(text.substr(begin, end - begin));
}

} // namespace

bool startup() {
#ifdef _WIN32
    static std::once_flag once;
    static bool ok = false;
    std::call_once(once, [] {
        WSADATA data{};
        ok = WSAStartup(MAKEWORD(2, 2), &data) == 0;
    });
    return ok;
#else
    static std::once_flag once;
    std::call_once(once, [] {
        // macOS has no MSG_NOSIGNAL; ignore SIGPIPE for the whole process so a
        // peer closing a socket cannot terminate the daemon or the tests.
        std::signal(SIGPIPE, SIG_IGN);
    });
    return true;
#endif
}

void cleanup() {
#ifdef _WIN32
    WSACleanup();
#endif
}

bool valid_socket(cpdm_socket_t s) { return s != kInvalidSocket; }

void close_socket(cpdm_socket_t s) {
    if (!valid_socket(s)) {
        return;
    }
#ifdef _WIN32
    closesocket(s);
#else
    ::close(s);
#endif
}

int last_error() {
#ifdef _WIN32
    return WSAGetLastError();
#else
    return errno;
#endif
}

std::string error_message(int code) {
#ifdef _WIN32
    char *buffer = nullptr;
    DWORD len = FormatMessageA(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, static_cast<DWORD>(code), MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        reinterpret_cast<LPSTR>(&buffer), 0, nullptr);
    std::string message;
    if (len != 0 && buffer != nullptr) {
        message.assign(buffer, len);
    }
    if (buffer != nullptr) {
        LocalFree(buffer);
    }
    while (!message.empty() && (message.back() == '\r' || message.back() == '\n')) {
        message.pop_back();
    }
    if (message.empty()) {
        message = "socket error " + std::to_string(code);
    }
    return message;
#else
    return std::string(std::strerror(code));
#endif
}

void set_socket_timeouts(cpdm_socket_t socket, int timeout_ms) {
#ifdef _WIN32
    DWORD value = static_cast<DWORD>(timeout_ms);
    setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char *>(&value), sizeof(value));
    setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char *>(&value), sizeof(value));
#else
    timeval tv{};
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
#endif
}

Result<void> send_all(cpdm_socket_t socket, const void *data, size_t len) {
    const auto *bytes = static_cast<const char *>(data);
    size_t sent = 0;
    while (sent < len) {
        int chunk = static_cast<int>(std::min<size_t>(len - sent, 1u << 20));
#ifdef MSG_NOSIGNAL
        int flags = MSG_NOSIGNAL;
#else
        int flags = 0;
#endif
        int n = ::send(socket, bytes + sent, chunk, flags);
        if (n <= 0) {
            return make_error(ErrorCode::Network,
                              "send failed: " + error_message(last_error()));
        }
        sent += static_cast<size_t>(n);
    }
    return Result<void>();
}

Result<size_t> recv_some(cpdm_socket_t socket, void *data, size_t len) {
    int n = ::recv(socket, static_cast<char *>(data), static_cast<int>(std::min<size_t>(len, 1u << 20)), 0);
    if (n < 0) {
        return make_error(ErrorCode::Network, "recv failed: " + error_message(last_error()));
    }
    return static_cast<size_t>(n);
}

TcpListener::~TcpListener() { close(); }

Result<void> TcpListener::listen(const std::string &bind_address, uint16_t port) {
    if (!startup()) {
        return make_error(ErrorCode::Network, "network stack initialization failed");
    }
    close();
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_PASSIVE;
    addrinfo *resolved = nullptr;
    const char *node = bind_address.empty() ? nullptr : bind_address.c_str();
    std::string service = std::to_string(port);
    int rc = getaddrinfo(node, service.c_str(), &hints, &resolved);
    if (rc != 0) {
        return make_error(ErrorCode::Network, "getaddrinfo failed: " + std::string(gai_strerror(rc)));
    }
    cpdm_socket_t created = kInvalidSocket;
    int saved_error = 0;
    for (addrinfo *it = resolved; it != nullptr; it = it->ai_next) {
        cpdm_socket_t s = ::socket(it->ai_family, it->ai_socktype, it->ai_protocol);
        if (!valid_socket(s)) {
            saved_error = last_error();
            continue;
        }
        int yes = 1;
        setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char *>(&yes), sizeof(yes));
        if (::bind(s, it->ai_addr, static_cast<int>(it->ai_addrlen)) == 0) {
            created = s;
            break;
        }
        saved_error = last_error();
        close_socket(s);
    }
    freeaddrinfo(resolved);
    if (!valid_socket(created)) {
        return make_error(ErrorCode::Network,
                          "bind failed: " + error_message(saved_error));
    }
    if (::listen(created, 16) != 0) {
        int err = last_error();
        close_socket(created);
        return make_error(ErrorCode::Network, "listen failed: " + error_message(err));
    }
    sockaddr_storage address{};
    address_length_t address_len = sizeof(address);
    if (getsockname(created, reinterpret_cast<sockaddr *>(&address), &address_len) == 0) {
        if (address.ss_family == AF_INET) {
            port_ = ntohs(reinterpret_cast<sockaddr_in *>(&address)->sin_port);
        } else if (address.ss_family == AF_INET6) {
            port_ = ntohs(reinterpret_cast<sockaddr_in6 *>(&address)->sin6_port);
        }
    } else {
        port_ = port;
    }
    socket_ = created;
    return Result<void>();
}

Result<cpdm_socket_t> TcpListener::accept(int timeout_ms) {
    if (!valid_socket(socket_)) {
        return make_error(ErrorCode::Conflict, "listener is not open");
    }
    fd_set readfds;
    FD_ZERO(&readfds);
    FD_SET(socket_, &readfds);
    timeval tv{};
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
#ifdef _WIN32
    int ready = select(0, &readfds, nullptr, nullptr, &tv);
#else
    int ready = select(socket_ + 1, &readfds, nullptr, nullptr, &tv);
#endif
    if (ready == 0) {
        return kInvalidSocket;
    }
    if (ready < 0) {
        return make_error(ErrorCode::Network, "select failed: " + error_message(last_error()));
    }
    sockaddr_storage address{};
    address_length_t address_len = sizeof(address);
    cpdm_socket_t client = ::accept(socket_, reinterpret_cast<sockaddr *>(&address), &address_len);
    if (!valid_socket(client)) {
        return make_error(ErrorCode::Network, "accept failed: " + error_message(last_error()));
    }
    set_socket_timeouts(client, 15000);
    return client;
}

void TcpListener::close() {
    if (valid_socket(socket_)) {
        close_socket(socket_);
        socket_ = kInvalidSocket;
    }
    port_ = 0;
}

Result<HttpResponse> http_request(const std::string &url, const HttpRequest &request,
                                  int timeout_ms) {
    if (!startup()) {
        return make_error(ErrorCode::Network, "network stack initialization failed");
    }
    auto parsed = parse_url(url);
    if (!parsed) {
        return parsed.error();
    }
    const ParsedUrl &target = parsed.value();
    if (target.secure) {
        return make_error(ErrorCode::NotSupported, "the built-in RPC client only supports http");
    }

    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo *resolved = nullptr;
    std::string service = std::to_string(target.port);
    int rc = getaddrinfo(target.host.c_str(), service.c_str(), &hints, &resolved);
    if (rc != 0) {
        return make_error(ErrorCode::Network, "getaddrinfo failed: " + std::string(gai_strerror(rc)));
    }
    cpdm_socket_t socket = kInvalidSocket;
    int saved_error = 0;
    for (addrinfo *it = resolved; it != nullptr; it = it->ai_next) {
        cpdm_socket_t s = ::socket(it->ai_family, it->ai_socktype, it->ai_protocol);
        if (!valid_socket(s)) {
            saved_error = last_error();
            continue;
        }
        set_socket_timeouts(s, timeout_ms);
        if (::connect(s, it->ai_addr, static_cast<int>(it->ai_addrlen)) == 0) {
            socket = s;
            break;
        }
        saved_error = last_error();
        close_socket(s);
    }
    freeaddrinfo(resolved);
    if (!valid_socket(socket)) {
        return make_error(ErrorCode::Network, "connect failed: " + error_message(saved_error));
    }

    std::ostringstream head;
    head << request.method << ' ' << target.target << " HTTP/1.1\r\n";
    head << "Host: " << target.host;
    if ((target.secure && target.port != 443) || (!target.secure && target.port != 80)) {
        head << ':' << target.port;
    }
    head << "\r\n";
    head << "Connection: close\r\n";
    head << "User-Agent: cpdm/" << "0.1.0" << "\r\n";
    bool has_content_length = false;
    for (const auto &[name, value] : request.headers) {
        head << name << ": " << value << "\r\n";
        if (lower(name) == "content-length") {
            has_content_length = true;
        }
    }
    if (!has_content_length) {
        head << "Content-Length: " << request.body.size() << "\r\n";
    }
    head << "\r\n";
    std::string head_text = head.str();

    auto sent = send_all(socket, head_text.data(), head_text.size());
    if (!sent) {
        close_socket(socket);
        return sent.error();
    }
    if (!request.body.empty()) {
        auto sent_body = send_all(socket, request.body.data(), request.body.size());
        if (!sent_body) {
            close_socket(socket);
            return sent_body.error();
        }
    }

    std::string raw;
    char buffer[16384];
    while (true) {
        auto received = recv_some(socket, buffer, sizeof(buffer));
        if (!received) {
            close_socket(socket);
            return received.error();
        }
        size_t count = received.value();
        if (count == 0) {
            break;
        }
        raw.append(buffer, count);
        if (raw.size() > 16u * 1024u * 1024u) {
            close_socket(socket);
            return make_error(ErrorCode::Network, "response too large");
        }
        auto header_end = raw.find("\r\n\r\n");
        if (header_end != std::string::npos) {
            auto content_length_it = lower(raw.substr(0, header_end)).find("content-length:");
            if (content_length_it != std::string::npos) {
                auto line_end = raw.find("\r\n", content_length_it);
                if (line_end != std::string::npos) {
                    std::string value = trim(raw.substr(content_length_it + 15, line_end - content_length_it - 15));
                    try {
                        size_t expected = static_cast<size_t>(std::stoull(value));
                        if (raw.size() >= header_end + 4 + expected) {
                            break;
                        }
                    } catch (...) {
                    }
                }
            }
        }
    }
    close_socket(socket);

    auto header_end = raw.find("\r\n\r\n");
    if (header_end == std::string::npos) {
        return make_error(ErrorCode::Network, "malformed HTTP response");
    }
    HttpResponse response;
    std::string_view head_view(raw.data(), header_end);
    auto line_end = head_view.find("\r\n");
    std::string status_line(head_view.substr(0, line_end));
    {
        auto first_space = status_line.find(' ');
        auto second_space = status_line.find(' ', first_space + 1);
        if (first_space == std::string::npos) {
            return make_error(ErrorCode::Network, "malformed status line");
        }
        std::string code_text = status_line.substr(
            first_space + 1,
            second_space == std::string::npos ? std::string::npos : second_space - first_space - 1);
        try {
            response.status = std::stoi(code_text);
        } catch (...) {
            return make_error(ErrorCode::Network, "malformed status code");
        }
        if (second_space != std::string::npos) {
            response.reason = status_line.substr(second_space + 1);
        }
    }
    size_t cursor = line_end == std::string::npos ? head_view.size() : line_end + 2;
    while (cursor < head_view.size()) {
        auto next = head_view.find("\r\n", cursor);
        std::string_view line = next == std::string_view::npos
                                    ? head_view.substr(cursor)
                                    : head_view.substr(cursor, next - cursor);
        auto colon = line.find(':');
        if (colon != std::string_view::npos) {
            response.headers[lower(trim(line.substr(0, colon)))] = trim(line.substr(colon + 1));
        }
        if (next == std::string_view::npos) {
            break;
        }
        cursor = next + 2;
    }
    response.body.assign(raw.substr(header_end + 4));
    return response;
}

} // namespace cpdm::net
