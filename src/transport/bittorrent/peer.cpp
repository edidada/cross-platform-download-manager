#include "transport/bittorrent/peer.hpp"

#include "common/protocol.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <thread>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace cpdm::bt {
namespace {

#ifdef _WIN32
using socket_length_t = int;
#else
using socket_length_t = socklen_t;
#endif

constexpr size_t kBlockSize = 16 * 1024;
constexpr size_t kMaxMessageSize = 2 * 1024 * 1024;
constexpr const char *kProtocol = "BitTorrent protocol";

void write_be32(char *out, uint32_t value) {
    out[0] = static_cast<char>((value >> 24) & 0xff);
    out[1] = static_cast<char>((value >> 16) & 0xff);
    out[2] = static_cast<char>((value >> 8) & 0xff);
    out[3] = static_cast<char>(value & 0xff);
}

uint32_t read_be32(const char *data) {
    const auto *bytes = reinterpret_cast<const unsigned char *>(data);
    return (static_cast<uint32_t>(bytes[0]) << 24) |
           (static_cast<uint32_t>(bytes[1]) << 16) |
           (static_cast<uint32_t>(bytes[2]) << 8) | static_cast<uint32_t>(bytes[3]);
}

bool set_nonblocking(cpdm_socket_t socket, bool enabled) {
#ifdef _WIN32
    u_long mode = enabled ? 1 : 0;
    return ioctlsocket(socket, FIONBIO, &mode) == 0;
#else
    int flags = fcntl(socket, F_GETFL, 0);
    if (flags < 0) {
        return false;
    }
    flags = enabled ? (flags | O_NONBLOCK) : (flags & ~O_NONBLOCK);
    return fcntl(socket, F_SETFL, flags) == 0;
#endif
}

} // namespace

PeerConnection::PeerConnection(std::string host, uint16_t port,
                               std::array<uint8_t, 20> info_hash,
                               std::array<uint8_t, 20> peer_id, size_t piece_count)
    : host_(std::move(host)),
      port_(port),
      info_hash_(info_hash),
      peer_id_(peer_id),
      piece_count_(piece_count),
      pieces_(piece_count, false) {}

PeerConnection::~PeerConnection() { close(); }

void PeerConnection::set_stop_predicate(std::function<bool()> predicate) {
    stop_predicate_ = std::move(predicate);
}

bool PeerConnection::stopped() const {
    return stop_predicate_ && stop_predicate_();
}

void PeerConnection::close() {
    if (net::valid_socket(socket_)) {
        net::close_socket(socket_);
        socket_ = net::kInvalidSocket;
    }
}

Result<void> PeerConnection::connect(const PeerOptions &options) {
    if (!net::startup()) {
        return make_error(ErrorCode::Network, "network stack initialization failed");
    }
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo *resolved = nullptr;
    std::string service = std::to_string(port_);
    int rc = getaddrinfo(host_.c_str(), service.c_str(), &hints, &resolved);
    if (rc != 0) {
        return make_error(ErrorCode::Network, "getaddrinfo failed for peer");
    }
    int saved_error = 0;
    for (addrinfo *it = resolved; it != nullptr; it = it->ai_next) {
        cpdm_socket_t socket = ::socket(it->ai_family, it->ai_socktype, it->ai_protocol);
        if (!net::valid_socket(socket)) {
            saved_error = net::last_error();
            continue;
        }
        if (!set_nonblocking(socket, true)) {
            saved_error = net::last_error();
            net::close_socket(socket);
            continue;
        }
        int connected = ::connect(socket, it->ai_addr, static_cast<int>(it->ai_addrlen));
        bool success = connected == 0;
        if (!success) {
            int error = net::last_error();
#ifdef _WIN32
            success = error == WSAEWOULDBLOCK || error == WSAEINPROGRESS;
#else
            success = error == EINPROGRESS || error == EWOULDBLOCK;
#endif
            if (success) {
                fd_set writefds;
                FD_ZERO(&writefds);
                FD_SET(socket, &writefds);
                timeval timeout{};
                timeout.tv_sec = options.connect_timeout_ms / 1000;
                timeout.tv_usec = (options.connect_timeout_ms % 1000) * 1000;
#ifdef _WIN32
                int ready = select(0, nullptr, &writefds, nullptr, &timeout);
#else
                int ready = select(socket + 1, nullptr, &writefds, nullptr, &timeout);
#endif
                if (ready <= 0) {
                    saved_error = net::last_error();
                    net::close_socket(socket);
                    continue;
                }
                int socket_error = 0;
                socket_length_t length = sizeof(socket_error);
                getsockopt(socket, SOL_SOCKET, SO_ERROR,
                           reinterpret_cast<char *>(&socket_error), &length);
                success = socket_error == 0;
                if (!success) {
                    saved_error = socket_error;
                }
            } else {
                saved_error = error;
            }
        }
        if (!success) {
            net::close_socket(socket);
            continue;
        }
        set_nonblocking(socket, false);
        net::set_socket_timeouts(socket, options.read_timeout_ms);
        socket_ = socket;
        break;
    }
    freeaddrinfo(resolved);
    if (!net::valid_socket(socket_)) {
        return make_error(ErrorCode::Network,
                          "cannot connect to peer " + host_ + ":" + std::to_string(port_) +
                              ": " + net::error_message(saved_error));
    }
    return Result<void>();
}

Result<void> PeerConnection::read_exact(void *data, size_t length) {
    auto *bytes = static_cast<char *>(data);
    size_t received = 0;
    while (received < length) {
        if (stopped()) {
            return make_error(ErrorCode::Conflict, "download stopped");
        }
        auto result = net::recv_some(socket_, bytes + received, length - received);
        if (!result) {
            return result.error();
        }
        if (result.value() == 0) {
            return make_error(ErrorCode::Network, "peer closed the connection");
        }
        received += result.value();
    }
    return Result<void>();
}

Result<std::vector<char>> PeerConnection::read_message(int timeout_ms) {
    (void)timeout_ms; // timeouts are applied through SO_RCVTIMEO
    char header[4];
    auto header_result = read_exact(header, sizeof(header));
    if (!header_result) {
        return header_result.error();
    }
    uint32_t length = read_be32(header);
    if (length == 0) {
        return std::vector<char>();
    }
    if (length > kMaxMessageSize) {
        return make_error(ErrorCode::Network, "peer message is too large");
    }
    std::vector<char> payload(length);
    auto payload_result = read_exact(payload.data(), payload.size());
    if (!payload_result) {
        return payload_result.error();
    }
    return payload;
}

Result<void> PeerConnection::send_message(uint8_t id, const char *payload, size_t length) {
    std::vector<char> buffer(4 + 1 + length);
    write_be32(buffer.data(), static_cast<uint32_t>(1 + length));
    buffer[4] = static_cast<char>(id);
    if (length > 0) {
        std::memcpy(buffer.data() + 5, payload, length);
    }
    return net::send_all(socket_, buffer.data(), buffer.size());
}

Result<void> PeerConnection::handshake(const PeerOptions &options) {
    (void)options;
    std::string handshake;
    handshake.reserve(68);
    handshake.push_back(19);
    handshake.append(kProtocol, 19);
    handshake.append(8, '\0');
    handshake.append(reinterpret_cast<const char *>(info_hash_.data()), 20);
    handshake.append(reinterpret_cast<const char *>(peer_id_.data()), 20);
    auto sent = net::send_all(socket_, handshake.data(), handshake.size());
    if (!sent) {
        return sent.error();
    }
    char response[68];
    auto received = read_exact(response, sizeof(response));
    if (!received) {
        return received.error();
    }
    if (static_cast<uint8_t>(response[0]) != 19 ||
        std::memcmp(response + 1, kProtocol, 19) != 0) {
        return make_error(ErrorCode::Network, "peer sent an invalid handshake");
    }
    if (std::memcmp(response + 28, info_hash_.data(), 20) != 0) {
        return make_error(ErrorCode::Network, "peer handshake info-hash mismatch");
    }
    const char interested = 2;
    return send_message(2, &interested, 0);
}

void PeerConnection::parse_bitfield(const std::vector<char> &payload) {
    if (payload.size() < 2) {
        return;
    }
    const size_t bytes = payload.size() - 1;
    for (size_t index = 0; index < piece_count_; ++index) {
        const size_t byte = index / 8;
        if (byte >= bytes) {
            break;
        }
        const unsigned char value = static_cast<unsigned char>(payload[1 + byte]);
        pieces_[index] = (value & (0x80 >> (index % 8))) != 0;
    }
    bitfield_known_ = true;
}

void PeerConnection::mark_have(uint32_t index) {
    if (index < piece_count_) {
        pieces_[index] = true;
    }
}

bool PeerConnection::has_piece(size_t index) const {
    if (!bitfield_known_) {
        return true;
    }
    return index < pieces_.size() && pieces_[index];
}

Result<void> PeerConnection::wait_until_unchoked(const PeerOptions &options) {
    auto deadline = std::chrono::steady_clock::now() +
                    std::chrono::milliseconds(options.unchoke_timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        if (stopped()) {
            return make_error(ErrorCode::Conflict, "download stopped");
        }
        auto message = read_message(options.read_timeout_ms);
        if (!message) {
            continue;
        }
        if (message.value().empty()) {
            continue;
        }
        switch (static_cast<uint8_t>(message.value()[0])) {
        case 0:
            break;
        case 1:
            return Result<void>();
        case 4:
            if (message.value().size() >= 5) {
                mark_have(read_be32(message.value().data() + 1));
            }
            break;
        case 5:
            parse_bitfield(message.value());
            break;
        default:
            break;
        }
    }
    return make_error(ErrorCode::Network, "peer did not unchoke in time");
}

Result<std::vector<char>> PeerConnection::download_piece(size_t index, size_t length,
                                                         const PeerOptions &options) {
    (void)options;
    if (length == 0) {
        return std::vector<char>();
    }
    const size_t block_count = (length + kBlockSize - 1) / kBlockSize;
    std::vector<char> buffer(length);
    std::vector<size_t> next_block(block_count, 0);
    size_t next_to_request = 0;
    size_t received_blocks = 0;

    auto request_block = [&](size_t block) -> bool {
        if (block >= block_count) {
            return true;
        }
        const size_t begin = block * kBlockSize;
        const size_t block_length = std::min(kBlockSize, length - begin);
        char payload[12];
        write_be32(payload, static_cast<uint32_t>(index));
        write_be32(payload + 4, static_cast<uint32_t>(begin));
        write_be32(payload + 8, static_cast<uint32_t>(block_length));
        return send_message(6, payload, sizeof(payload)).ok();
    };

    constexpr size_t kPipeline = 64;
    while (next_to_request < block_count && next_to_request < kPipeline) {
        if (!request_block(next_to_request)) {
            return make_error(ErrorCode::Network, "cannot send piece request");
        }
        ++next_to_request;
    }

    while (received_blocks < block_count) {
        if (stopped()) {
            return make_error(ErrorCode::Conflict, "download stopped");
        }
        auto message = read_message(5000);
        if (!message) {
            return message.error();
        }
        if (message.value().empty()) {
            continue;
        }
        const uint8_t id = static_cast<uint8_t>(message.value()[0]);
        if (id == 0) {
            return make_error(ErrorCode::Network, "peer choked the connection");
        }
        if (id == 4 && message.value().size() >= 5) {
            mark_have(read_be32(message.value().data() + 1));
            continue;
        }
        if (id == 5) {
            parse_bitfield(message.value());
            continue;
        }
        if (id != 7 || message.value().size() < 9) {
            continue;
        }
        const uint32_t piece_index = read_be32(message.value().data() + 1);
        const uint32_t begin = read_be32(message.value().data() + 5);
        const size_t data_offset = 9;
        if (piece_index != index || begin >= length ||
            message.value().size() - data_offset > length - begin) {
            return make_error(ErrorCode::Network, "peer sent an invalid piece block");
        }
        const size_t block = begin / kBlockSize;
        const size_t block_length = std::min(kBlockSize, length - block * kBlockSize);
        if (block >= block_count || begin % kBlockSize != 0 ||
            message.value().size() - data_offset != block_length ||
            next_block[block] != 0) {
            return make_error(ErrorCode::Network, "peer sent an unexpected block");
        }
        std::memcpy(buffer.data() + begin, message.value().data() + data_offset,
                    block_length);
        next_block[block] = 1;
        ++received_blocks;
        if (next_to_request < block_count) {
            if (!request_block(next_to_request)) {
                return make_error(ErrorCode::Network, "cannot send piece request");
            }
            ++next_to_request;
        }
    }
    return buffer;
}

void PeerConnection::send_have(size_t index) {
    char payload[4];
    write_be32(payload, static_cast<uint32_t>(index));
    send_message(4, payload, sizeof(payload));
}

} // namespace cpdm::bt
