#pragma once

#include "common/net.hpp"
#include "common/result.hpp"
#include "common/sha1.hpp"
#include "transport/bittorrent/bencode.hpp"
#include "transport/bittorrent/torrent_meta.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace cpdm::test {

/* A tiny HTTP tracker plus one seeding peer, used to exercise the torrent
 * session end to end. */
class TestBitTorrentSwarm {
public:
    struct FileSpec {
        std::string path;
        uint64_t length = 0;
    };

    TestBitTorrentSwarm(std::vector<char> payload, uint64_t piece_length,
                        std::string name, std::vector<FileSpec> files,
                        std::filesystem::path torrent_path, int delay_ms = 0)
        : payload_(std::move(payload)),
          piece_length_(piece_length),
          name_(std::move(name)),
          files_(std::move(files)),
          torrent_path_(std::move(torrent_path)),
          delay_ms_(delay_ms) {}

    ~TestBitTorrentSwarm() { stop(); }

    TestBitTorrentSwarm(const TestBitTorrentSwarm &) = delete;
    TestBitTorrentSwarm &operator=(const TestBitTorrentSwarm &) = delete;

    Result<void> start() {
        auto tracker = tracker_listener_.listen("127.0.0.1", 0);
        if (!tracker) {
            return tracker.error();
        }
        auto peer = peer_listener_.listen("127.0.0.1", 0);
        if (!peer) {
            return peer.error();
        }
        tracker_thread_ = std::thread([this] { tracker_loop(); });
        peer_thread_ = std::thread([this] { peer_loop(); });

        std::string announce = "http://127.0.0.1:" +
                               std::to_string(tracker_listener_.port()) + "/announce";
        auto built = build_torrent(announce, peer_listener_.port());
        if (!built) {
            return built.error();
        }
        std::filesystem::create_directories(torrent_path_.parent_path());
        std::ofstream output(torrent_path_, std::ios::binary);
        output.write(built.value().data(), static_cast<std::streamsize>(built.value().size()));
        if (!output) {
            return make_error(ErrorCode::Io, "cannot write test torrent");
        }
        auto meta = bt::parse_torrent_bytes(built.value());
        if (!meta) {
            return meta.error();
        }
        info_hash_ = meta.value().info_hash;
        piece_count_ = meta.value().piece_count();
        return Result<void>();
    }

    void stop() {
        stopping_.store(true);
        tracker_listener_.close();
        peer_listener_.close();
        if (tracker_thread_.joinable()) {
            tracker_thread_.join();
        }
        if (peer_thread_.joinable()) {
            peer_thread_.join();
        }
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

    const std::filesystem::path &torrent_path() const { return torrent_path_; }

private:
    Result<std::string> build_torrent(const std::string &announce, uint16_t peer_port) {
        bencode::Value info;
        info.type = bencode::Value::Type::Dictionary;
        info.dict["name"].type = bencode::Value::Type::String;
        info.dict["name"].string = name_;
        info.dict["piece length"].type = bencode::Value::Type::Integer;
        info.dict["piece length"].integer = static_cast<int64_t>(piece_length_);
        info.dict["pieces"].type = bencode::Value::Type::String;
        for (uint64_t offset = 0; offset < payload_.size(); offset += piece_length_) {
            const size_t length = static_cast<size_t>(
                std::min<uint64_t>(piece_length_, payload_.size() - offset));
            auto hash = sha1_bytes(payload_.data() + offset, length);
            info.dict["pieces"].string.append(reinterpret_cast<const char *>(hash.data()),
                                               hash.size());
        }
        if (files_.size() == 1 && files_[0].path == name_) {
            info.dict["length"].type = bencode::Value::Type::Integer;
            info.dict["length"].integer = static_cast<int64_t>(payload_.size());
        } else {
            bencode::Value list;
            list.type = bencode::Value::Type::List;
            for (const auto &file : files_) {
                bencode::Value entry;
                entry.type = bencode::Value::Type::Dictionary;
                entry.dict["length"].type = bencode::Value::Type::Integer;
                entry.dict["length"].integer = static_cast<int64_t>(file.length);
                bencode::Value path;
                path.type = bencode::Value::Type::List;
                size_t start = 0;
                while (true) {
                    size_t slash = file.path.find('/', start);
                    bencode::Value component;
                    component.type = bencode::Value::Type::String;
                    component.string = file.path.substr(start, slash - start);
                    path.list.push_back(component);
                    if (slash == std::string::npos) {
                        break;
                    }
                    start = slash + 1;
                }
                entry.dict["path"] = std::move(path);
                list.list.push_back(std::move(entry));
            }
            info.dict["files"] = std::move(list);
        }
        bencode::Value root;
        root.type = bencode::Value::Type::Dictionary;
        root.dict["announce"].type = bencode::Value::Type::String;
        root.dict["announce"].string = announce;
        root.dict["info"] = std::move(info);
        (void)peer_port;

        bencode::Value response;
        response.type = bencode::Value::Type::Dictionary;
        response.dict["interval"].type = bencode::Value::Type::Integer;
        response.dict["interval"].integer = 1;
        response.dict["peers"].type = bencode::Value::Type::String;
        response.dict["peers"].string.push_back(127);
        response.dict["peers"].string.push_back(0);
        response.dict["peers"].string.push_back(0);
        response.dict["peers"].string.push_back(1);
        response.dict["peers"].string.push_back(static_cast<char>(peer_port >> 8));
        response.dict["peers"].string.push_back(static_cast<char>(peer_port & 0xff));
        tracker_body_ = bencode::encode(response);
        return bencode::encode(root);
    }

    void tracker_loop() {
        while (!stopping_.load()) {
            auto accepted = tracker_listener_.accept(200);
            if (!accepted) {
                continue;
            }
            cpdm_socket_t client = accepted.value();
            if (!net::valid_socket(client)) {
                continue;
            }
            std::lock_guard<std::mutex> lock(clients_mutex_);
            clients_.emplace_back([this, client] {
                std::string buffer;
                char chunk[2048];
                while (buffer.find("\r\n\r\n") == std::string::npos) {
                    auto received = net::recv_some(client, chunk, sizeof(chunk));
                    if (!received || received.value() == 0) {
                        net::close_socket(client);
                        return;
                    }
                    buffer.append(chunk, received.value());
                }
                std::string head = "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\n";
                head += "Content-Length: " + std::to_string(tracker_body_.size()) +
                        "\r\nConnection: close\r\n\r\n";
                net::send_all(client, head.data(), head.size());
                net::send_all(client, tracker_body_.data(), tracker_body_.size());
                net::close_socket(client);
            });
        }
    }

    void peer_loop() {
        while (!stopping_.load()) {
            auto accepted = peer_listener_.accept(200);
            if (!accepted) {
                continue;
            }
            cpdm_socket_t client = accepted.value();
            if (!net::valid_socket(client)) {
                continue;
            }
            std::lock_guard<std::mutex> lock(clients_mutex_);
            clients_.emplace_back([this, client] {
                handle_peer(client);
                net::close_socket(client);
            });
        }
    }

    bool read_exact(cpdm_socket_t socket, void *data, size_t length) {
        auto *bytes = static_cast<char *>(data);
        size_t received = 0;
        while (received < length) {
            auto result = net::recv_some(socket, bytes + received, length - received);
            if (!result || result.value() == 0) {
                return false;
            }
            received += result.value();
        }
        return true;
    }

    bool send_all(cpdm_socket_t socket, const void *data, size_t length) {
        return net::send_all(socket, data, length).ok();
    }

    void handle_peer(cpdm_socket_t client) {
        char handshake[68];
        if (!read_exact(client, handshake, sizeof(handshake))) {
            return;
        }
        std::string response;
        response.push_back(19);
        response.append("BitTorrent protocol", 19);
        response.append(8, '\0');
        response.append(reinterpret_cast<const char *>(info_hash_.data()), 20);
        response.append(20, 'C');
        if (!send_all(client, response.data(), response.size())) {
            return;
        }
        const size_t bitfield_bytes = (piece_count_ + 7) / 8;
        std::vector<char> bitfield(5 + bitfield_bytes, 0);
        uint32_t bitfield_length = static_cast<uint32_t>(1 + bitfield_bytes);
        bitfield[0] = static_cast<char>((bitfield_length >> 24) & 0xff);
        bitfield[1] = static_cast<char>((bitfield_length >> 16) & 0xff);
        bitfield[2] = static_cast<char>((bitfield_length >> 8) & 0xff);
        bitfield[3] = static_cast<char>(bitfield_length & 0xff);
        bitfield[4] = 5;
        for (size_t index = 0; index < piece_count_; ++index) {
            bitfield[5 + index / 8] =
                static_cast<char>(static_cast<unsigned char>(bitfield[5 + index / 8]) |
                                  (0x80 >> (index % 8)));
        }
        if (!send_all(client, bitfield.data(), bitfield.size())) {
            return;
        }
        bool unchoked = false;
        while (!stopping_.load()) {
            char header[4];
            if (!read_exact(client, header, sizeof(header))) {
                return;
            }
            uint32_t length = (static_cast<uint32_t>(static_cast<unsigned char>(header[0])) << 24) |
                              (static_cast<uint32_t>(static_cast<unsigned char>(header[1])) << 16) |
                              (static_cast<uint32_t>(static_cast<unsigned char>(header[2])) << 8) |
                              static_cast<uint32_t>(static_cast<unsigned char>(header[3]));
            if (length == 0) {
                continue;
            }
            if (length > 1024 * 1024) {
                return;
            }
            std::vector<char> payload(length);
            if (!read_exact(client, payload.data(), payload.size())) {
                return;
            }
            const uint8_t id = static_cast<uint8_t>(payload[0]);
            if (id == 2 && !unchoked) {
                char unchoke[5] = {0, 0, 0, 1, 1};
                send_all(client, unchoke, sizeof(unchoke));
                unchoked = true;
            } else if (id == 6 && payload.size() >= 13) {
                auto read_u32 = [](const char *data) {
                    return (static_cast<uint32_t>(static_cast<unsigned char>(data[0])) << 24) |
                           (static_cast<uint32_t>(static_cast<unsigned char>(data[1])) << 16) |
                           (static_cast<uint32_t>(static_cast<unsigned char>(data[2])) << 8) |
                           static_cast<uint32_t>(static_cast<unsigned char>(data[3]));
                };
                uint32_t index = read_u32(payload.data() + 1);
                uint32_t begin = read_u32(payload.data() + 5);
                uint32_t block = read_u32(payload.data() + 9);
                uint64_t piece_offset = static_cast<uint64_t>(index) * piece_length_;
                if (piece_offset + begin + block > payload_.size()) {
                    continue;
                }
                std::vector<char> message(4 + 1 + 8 + block, 0);
                uint32_t message_length = 1 + 8 + block;
                message[0] = static_cast<char>((message_length >> 24) & 0xff);
                message[1] = static_cast<char>((message_length >> 16) & 0xff);
                message[2] = static_cast<char>((message_length >> 8) & 0xff);
                message[3] = static_cast<char>(message_length & 0xff);
                message[4] = 7;
                message[5] = static_cast<char>((index >> 24) & 0xff);
                message[6] = static_cast<char>((index >> 16) & 0xff);
                message[7] = static_cast<char>((index >> 8) & 0xff);
                message[8] = static_cast<char>(index & 0xff);
                message[9] = static_cast<char>((begin >> 24) & 0xff);
                message[10] = static_cast<char>((begin >> 16) & 0xff);
                message[11] = static_cast<char>((begin >> 8) & 0xff);
                message[12] = static_cast<char>(begin & 0xff);
                std::memcpy(message.data() + 13,
                            payload_.data() + piece_offset + begin, block);
                send_all(client, message.data(), message.size());
                if (delay_ms_ > 0) {
                    std::this_thread::sleep_for(
                        std::chrono::milliseconds(delay_ms_));
                }
            }
        }
    }

    std::vector<char> payload_;
    uint64_t piece_length_ = 0;
    std::string name_;
    std::vector<FileSpec> files_;
    std::filesystem::path torrent_path_;
    int delay_ms_ = 0;
    net::TcpListener tracker_listener_;
    net::TcpListener peer_listener_;
    std::thread tracker_thread_;
    std::thread peer_thread_;
    std::vector<std::thread> clients_;
    std::mutex clients_mutex_;
    std::atomic<bool> stopping_{false};
    std::string tracker_body_;
    std::array<uint8_t, 20> info_hash_{};
    size_t piece_count_ = 0;
};

} // namespace cpdm::test
