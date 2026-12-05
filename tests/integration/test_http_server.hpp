#pragma once

#include "common/net.hpp"
#include "common/result.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace cpdm::test {

/* Controllable local HTTP server used by integration tests. It supports byte
 * ranges, optional content-length omission and a per-chunk delay so that
 * pause/resume behavior can be observed reliably. */
class TestHttpServer {
public:
    struct Config {
        std::vector<char> payload;
        bool support_range = true;
        bool omit_content_length = false;
        bool send_etag = true;
        int delay_ms = 0;
        int force_status = 0;
    };

    explicit TestHttpServer(Config config) : config_(std::move(config)) {}
    ~TestHttpServer() { stop(); }

    TestHttpServer(const TestHttpServer &) = delete;
    TestHttpServer &operator=(const TestHttpServer &) = delete;

    Result<uint16_t> start() {
        auto listening = listener_.listen("127.0.0.1", 0);
        if (!listening) {
            return listening.error();
        }
        port_ = listener_.port();
        accept_thread_ = std::thread([this] { accept_loop(); });
        return port_;
    }

    void stop() {
        if (!accept_thread_.joinable()) {
            listener_.close();
            return;
        }
        stopping_.store(true);
        accept_thread_.join();
        listener_.close();
        std::vector<std::thread> clients;
        {
            std::lock_guard<std::mutex> lock(clients_mutex_);
            clients.swap(clients_);
        }
        for (auto &client : clients) {
            if (client.joinable()) {
                client.join();
            }
        }
    }

    uint16_t port() const { return port_; }

    std::string url(const std::string &path = "/file.bin") const {
        return "http://127.0.0.1:" + std::to_string(port_) + path;
    }

    int requests() const { return requests_.load(); }

private:
    void accept_loop() {
        while (!stopping_.load()) {
            auto accepted = listener_.accept(200);
            if (!accepted) {
                continue;
            }
            cpdm_socket_t client = accepted.value();
            if (!net::valid_socket(client)) {
                continue;
            }
            std::lock_guard<std::mutex> lock(clients_mutex_);
            clients_.emplace_back([this, client] {
                handle(client);
                net::close_socket(client);
            });
        }
    }

    void handle(cpdm_socket_t client) {
        requests_.fetch_add(1);
        std::string buffer;
        char chunk[4096];
        while (buffer.find("\r\n\r\n") == std::string::npos) {
            auto received = net::recv_some(client, chunk, sizeof(chunk));
            if (!received || received.value() == 0) {
                return;
            }
            buffer.append(chunk, received.value());
            if (buffer.size() > 64 * 1024) {
                return;
            }
        }
        auto header_end = buffer.find("\r\n\r\n");
        std::string_view head(buffer.data(), header_end);
        auto line_end = head.find("\r\n");
        std::string request_line(head.substr(0, line_end));

        std::map<std::string, std::string> headers;
        size_t cursor = line_end == std::string_view::npos ? head.size() : line_end + 2;
        while (cursor < head.size()) {
            auto next = head.find("\r\n", cursor);
            std::string_view line = next == std::string_view::npos
                                        ? head.substr(cursor)
                                        : head.substr(cursor, next - cursor);
            auto colon = line.find(':');
            if (colon != std::string_view::npos) {
                std::string name(line.substr(0, colon));
                std::transform(name.begin(), name.end(), name.begin(),
                               [](unsigned char c) {
                                   return static_cast<char>(std::tolower(c));
                               });
                size_t value_begin = colon + 1;
                while (value_begin < line.size() &&
                       (line[value_begin] == ' ' || line[value_begin] == '\t')) {
                    ++value_begin;
                }
                size_t value_end = line.size();
                while (value_end > value_begin &&
                       (line[value_end - 1] == '\r' || line[value_end - 1] == ' ')) {
                    --value_end;
                }
                headers[name] = std::string(line.substr(value_begin, value_end - value_begin));
            }
            if (next == std::string_view::npos) {
                break;
            }
            cursor = next + 2;
        }

        if (request_line.rfind("GET ", 0) != 0 && request_line.rfind("HEAD ", 0) != 0) {
            send_text(client, 405, "Method Not Allowed", "");
            return;
        }
        {
            auto range_debug = headers.find("range");
            std::cerr << "[test-http] " << request_line
                      << " range="
                      << (range_debug == headers.end() ? std::string("<none>")
                                                       : range_debug->second)
                      << '\n';
        }
        if (config_.force_status != 0) {
            send_text(client, config_.force_status, "Forced", "");
            return;
        }

        const auto &payload = config_.payload;
        uint64_t total = payload.size();
        bool has_range = false;
        uint64_t begin = 0;
        uint64_t end = total == 0 ? 0 : total - 1;
        auto range_it = headers.find("range");
        if (config_.support_range && range_it != headers.end() &&
            range_it->second.rfind("bytes=", 0) == 0) {
            std::string spec = range_it->second.substr(6);
            auto dash = spec.find('-');
            if (dash != std::string::npos) {
                try {
                    if (dash > 0) {
                        begin = std::stoull(spec.substr(0, dash));
                    }
                    if (dash + 1 < spec.size()) {
                        end = std::stoull(spec.substr(dash + 1));
                    }
                    has_range = true;
                } catch (...) {
                    has_range = false;
                }
            }
        }
        if (total == 0) {
            has_range = false;
        }
        if (has_range) {
            if (begin >= total) {
                send_text(client, 416, "Range Not Satisfiable", "");
                return;
            }
            if (end >= total) {
                end = total - 1;
            }
            if (end < begin) {
                send_text(client, 416, "Range Not Satisfiable", "");
                return;
            }
        }

        std::string response_head;
        uint64_t send_begin = has_range ? begin : 0;
        uint64_t send_end = has_range ? end : (total == 0 ? 0 : total - 1);
        uint64_t send_length = total == 0 ? 0 : send_end - send_begin + 1;
        if (has_range) {
            response_head = "HTTP/1.1 206 Partial Content\r\n";
            response_head += "Content-Range: bytes " + std::to_string(send_begin) + "-" +
                             std::to_string(send_end) + "/" + std::to_string(total) + "\r\n";
            response_head += "Content-Length: " + std::to_string(send_length) + "\r\n";
        } else {
            response_head = "HTTP/1.1 200 OK\r\n";
            if (!config_.omit_content_length) {
                response_head += "Content-Length: " + std::to_string(send_length) + "\r\n";
            }
        }
        response_head += "Accept-Ranges: bytes\r\n";
        response_head += "Content-Type: application/octet-stream\r\n";
        if (config_.send_etag) {
            response_head += "ETag: \"cpdm-test-etag\"\r\n";
        }
        response_head += "Connection: close\r\n\r\n";
        if (!net::send_all(client, response_head.data(), response_head.size())) {
            return;
        }
        if (request_line.rfind("HEAD ", 0) == 0) {
            return;
        }
        uint64_t offset = send_begin;
        while (offset < send_begin + send_length) {
            size_t take = static_cast<size_t>(
                std::min<uint64_t>(32 * 1024, send_begin + send_length - offset));
            if (!net::send_all(client, payload.data() + offset, take)) {
                return;
            }
            offset += take;
            if (config_.delay_ms > 0) {
                std::this_thread::sleep_for(
                    std::chrono::milliseconds(config_.delay_ms));
            }
        }
    }

    void send_text(cpdm_socket_t client, int status, const std::string &reason,
                   const std::string &body) {
        std::string head = "HTTP/1.1 " + std::to_string(status) + " " + reason + "\r\n";
        head += "Content-Length: " + std::to_string(body.size()) + "\r\n";
        head += "Connection: close\r\n\r\n";
        net::send_all(client, head.data(), head.size());
        if (!body.empty()) {
            net::send_all(client, body.data(), body.size());
        }
    }

    Config config_;
    net::TcpListener listener_;
    std::thread accept_thread_;
    std::vector<std::thread> clients_;
    std::mutex clients_mutex_;
    std::atomic<bool> stopping_{false};
    std::atomic<int> requests_{0};
    uint16_t port_ = 0;
};

} // namespace cpdm::test
