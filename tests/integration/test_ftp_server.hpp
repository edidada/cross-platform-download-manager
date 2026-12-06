#pragma once

#include "common/net.hpp"
#include "common/result.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace cpdm::test {

/* Minimal FTP server used by integration tests: USER/PASS, SIZE, MDTM,
 * PASV/EPSV, REST and RETR. */
class TestFtpServer {
public:
    struct Config {
        std::vector<char> payload;
        int delay_ms = 0;
    };

    explicit TestFtpServer(Config config) : config_(std::move(config)) {}
    ~TestFtpServer() { stop(); }

    TestFtpServer(const TestFtpServer &) = delete;
    TestFtpServer &operator=(const TestFtpServer &) = delete;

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
        return "ftp://127.0.0.1:" + std::to_string(port_) + path;
    }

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

    void reply(cpdm_socket_t client, const std::string &line) {
        std::string text = line + "\r\n";
        net::send_all(client, text.data(), text.size());
    }

    bool read_line(cpdm_socket_t client, std::string &buffer, std::string &line) {
        while (true) {
            auto position = buffer.find("\r\n");
            if (position != std::string::npos) {
                line = buffer.substr(0, position);
                buffer.erase(0, position + 2);
                return true;
            }
            char chunk[1024];
            auto received = net::recv_some(client, chunk, sizeof(chunk));
            if (!received || received.value() == 0) {
                return false;
            }
            buffer.append(chunk, received.value());
            if (buffer.size() > 64 * 1024) {
                return false;
            }
        }
    }

    void handle(cpdm_socket_t client) {
        std::string buffer;
        uint64_t restart_offset = 0;
        std::unique_ptr<net::TcpListener> passive;
        reply(client, "220 CPDM test FTP ready");
        std::string line;
        while (read_line(client, buffer, line)) {
            std::istringstream stream(line);
            std::string command;
            stream >> command;
            std::transform(command.begin(), command.end(), command.begin(),
                           [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
            if (command == "USER") {
                reply(client, "331 Password required");
            } else if (command == "PASS") {
                reply(client, "230 Logged in");
            } else if (command == "SYST") {
                reply(client, "215 UNIX Type: L8");
            } else if (command == "FEAT") {
                std::string features =
                    "211-Features:\r\n SIZE\r\n MDTM\r\n REST STREAM\r\n EPSV\r\n211 End\r\n";
                net::send_all(client, features.data(), features.size());
            } else if (command == "OPTS" || command == "TYPE" || command == "MODE" ||
                       command == "STRU" || command == "NOOP" || command == "ABOR") {
                reply(client, "200 OK");
            } else if (command == "PWD") {
                reply(client, "257 \"/\"");
            } else if (command == "CWD") {
                reply(client, "250 OK");
            } else if (command == "SIZE") {
                reply(client, "213 " + std::to_string(config_.payload.size()));
            } else if (command == "MDTM") {
                reply(client, "213 20240101000000");
            } else if (command == "REST") {
                uint64_t value = 0;
                stream >> value;
                restart_offset = value;
                reply(client, "350 Restarting at " + std::to_string(value));
            } else if (command == "PASV" || command == "EPSV") {
                passive = std::make_unique<net::TcpListener>();
                auto opened = passive->listen("127.0.0.1", 0);
                if (!opened) {
                    reply(client, "425 Cannot open passive connection");
                    passive.reset();
                    continue;
                }
                uint16_t port = passive->port();
                if (command == "EPSV") {
                    reply(client, "229 Entering Extended Passive Mode (|||" +
                                      std::to_string(port) + "|)");
                } else {
                    reply(client, "227 Entering Passive Mode (127,0,0,1," +
                                      std::to_string(port / 256) + "," +
                                      std::to_string(port % 256) + ")");
                }
            } else if (command == "RETR") {
                if (!passive) {
                    reply(client, "425 Use PASV or EPSV first");
                    continue;
                }
                reply(client, "150 Opening binary mode data connection");
                auto accepted = passive->accept(5000);
                passive.reset();
                if (!accepted || !net::valid_socket(accepted.value())) {
                    reply(client, "425 Data connection failed");
                    continue;
                }
                cpdm_socket_t data = accepted.value();
                uint64_t offset = std::min<uint64_t>(restart_offset, config_.payload.size());
                restart_offset = 0;
                bool ok = true;
                while (offset < config_.payload.size()) {
                    size_t take = static_cast<size_t>(std::min<uint64_t>(
                        32 * 1024, config_.payload.size() - offset));
                    auto sent = net::send_all(data, config_.payload.data() + offset, take);
                    if (!sent) {
                        ok = false;
                        break;
                    }
                    offset += take;
                    if (config_.delay_ms > 0) {
                        std::this_thread::sleep_for(
                            std::chrono::milliseconds(config_.delay_ms));
                    }
                }
                net::close_socket(data);
                reply(client, ok ? "226 Transfer complete" : "426 Transfer aborted");
            } else if (command == "QUIT") {
                reply(client, "221 Bye");
                break;
            } else {
                reply(client, "502 Command not implemented");
            }
        }
    }

    Config config_;
    net::TcpListener listener_;
    std::thread accept_thread_;
    std::vector<std::thread> clients_;
    std::mutex clients_mutex_;
    std::atomic<bool> stopping_{false};
    uint16_t port_ = 0;
};

} // namespace cpdm::test
