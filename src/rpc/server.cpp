#include "rpc/server.hpp"

#include "common/log.hpp"
#include "engine/engine.hpp"
#include "rpc/json_rpc.hpp"

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cctype>
#include <map>
#include <string>
#include <string_view>

namespace cpdm {
namespace {

constexpr size_t kMaxHeaderBytes = 64u * 1024u;
constexpr size_t kMaxBodyBytes = 1u * 1024u * 1024u;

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
    while (end > begin &&
           (text[end - 1] == ' ' || text[end - 1] == '\t' || text[end - 1] == '\r')) {
        --end;
    }
    return std::string(text.substr(begin, end - begin));
}

void send_response(cpdm_socket_t client, int status, const std::string &reason,
                   const std::string &body) {
    std::string head = "HTTP/1.1 " + std::to_string(status) + " " + reason + "\r\n";
    head += "Content-Type: application/json\r\n";
    head += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    head += "Connection: close\r\n\r\n";
    net::send_all(client, head.data(), head.size());
    if (!body.empty()) {
        net::send_all(client, body.data(), body.size());
    }
}

} // namespace

RpcServer::RpcServer(Engine &engine, std::string bind_address, uint16_t port,
                     std::string token)
    : engine_(engine),
      bind_address_(std::move(bind_address)),
      requested_port_(port),
      token_(std::move(token)) {}

RpcServer::~RpcServer() { stop(); }

Result<uint16_t> RpcServer::start() {
    auto listening = listener_.listen(bind_address_, requested_port_);
    if (!listening) {
        return listening.error();
    }
    port_ = listener_.port();
    thread_ = std::thread([this] { run(); });
    spdlog::info("RPC listening on {}:{}", bind_address_, port_);
    return port_;
}

void RpcServer::stop() {
    if (!thread_.joinable()) {
        listener_.close();
        return;
    }
    stopping_.store(true);
    thread_.join();
    listener_.close();
}

void RpcServer::run() {
    while (!stopping_.load()) {
        auto accepted = listener_.accept(200);
        if (!accepted) {
            continue;
        }
        cpdm_socket_t client = accepted.value();
        if (!net::valid_socket(client)) {
            continue;
        }
        handle_client(client);
        net::close_socket(client);
    }
}

void RpcServer::handle_client(cpdm_socket_t client) {
    std::string buffer;
    char chunk[8192];
    size_t header_end = std::string::npos;
    while ((header_end = buffer.find("\r\n\r\n")) == std::string::npos) {
        if (buffer.size() > kMaxHeaderBytes) {
            send_response(client, 431, "Request Header Fields Too Large", "{}");
            return;
        }
        auto received = net::recv_some(client, chunk, sizeof(chunk));
        if (!received) {
            return;
        }
        if (received.value() == 0) {
            return;
        }
        buffer.append(chunk, received.value());
    }
    if (header_end > kMaxHeaderBytes) {
        send_response(client, 431, "Request Header Fields Too Large", "{}");
        return;
    }

    std::string_view head(buffer.data(), header_end);
    auto line_end = head.find("\r\n");
    std::string request_line(head.substr(0, line_end));
    auto first_space = request_line.find(' ');
    auto second_space =
        first_space == std::string::npos ? std::string::npos
                                         : request_line.find(' ', first_space + 1);
    std::string method =
        first_space == std::string::npos ? std::string() : request_line.substr(0, first_space);
    std::string target =
        first_space == std::string::npos
            ? std::string()
            : request_line.substr(first_space + 1, second_space - first_space - 1);
    if (method != "POST") {
        send_response(client, 405, "Method Not Allowed", "{}");
        return;
    }
    if (target != "/jsonrpc" && target != "/") {
        send_response(client, 404, "Not Found", "{}");
        return;
    }

    std::map<std::string, std::string> headers;
    size_t cursor = line_end == std::string_view::npos ? head.size() : line_end + 2;
    while (cursor < head.size()) {
        auto next = head.find("\r\n", cursor);
        std::string_view line =
            next == std::string_view::npos ? head.substr(cursor) : head.substr(cursor, next - cursor);
        auto colon = line.find(':');
        if (colon != std::string_view::npos) {
            headers[lower(trim(line.substr(0, colon)))] = trim(line.substr(colon + 1));
        }
        if (next == std::string_view::npos) {
            break;
        }
        cursor = next + 2;
    }

    size_t content_length = 0;
    auto length_it = headers.find("content-length");
    if (length_it != headers.end()) {
        try {
            content_length = static_cast<size_t>(std::stoull(length_it->second));
        } catch (...) {
            send_response(client, 400, "Bad Request", "{}");
            return;
        }
    }
    if (content_length > kMaxBodyBytes) {
        send_response(client, 413, "Payload Too Large", "{}");
        return;
    }
    std::string body = buffer.substr(header_end + 4);
    while (body.size() < content_length) {
        auto received = net::recv_some(client, chunk, sizeof(chunk));
        if (!received || received.value() == 0) {
            return;
        }
        body.append(chunk, received.value());
    }
    if (body.size() > content_length) {
        body.resize(content_length);
    }

    RpcDispatcher dispatcher(engine_, token_);
    auto authorization = headers.find("authorization");
    if (!dispatcher.authorized(authorization == headers.end() ? std::string()
                                                              : authorization->second)) {
        send_response(client, 401, "Unauthorized",
                      R"({"jsonrpc":"2.0","id":null,"error":{"code":-32000,"message":"authentication required"}})");
        return;
    }

    nlohmann::json request = nlohmann::json::parse(body, nullptr, false);
    if (request.is_discarded()) {
        send_response(
            client, 400, "Bad Request",
            R"({"jsonrpc":"2.0","id":null,"error":{"code":-32700,"message":"parse error"}})");
        return;
    }
    auto response = dispatcher.handle(request);
    if (!response.has_value()) {
        send_response(client, 204, "No Content", "");
        return;
    }
    send_response(client, 200, "OK", response->dump());
}

} // namespace cpdm
