#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "common/net.hpp"
#include "common/result.hpp"

namespace cpdm::bt {

struct PeerOptions {
    int connect_timeout_ms = 5000;
    int read_timeout_ms = 3000;
    int unchoke_timeout_ms = 15000;
};

struct PeerProtocolResult {
    std::vector<char> data;
};

/* One blocking peer-wire connection. The session uses a single peer at a time
 * and requests one piece (in 16 KiB blocks) before moving on. */
class PeerConnection {
public:
    PeerConnection(std::string host, uint16_t port,
                   std::array<uint8_t, 20> info_hash,
                   std::array<uint8_t, 20> peer_id, size_t piece_count);
    ~PeerConnection();

    PeerConnection(const PeerConnection &) = delete;
    PeerConnection &operator=(const PeerConnection &) = delete;

    void set_stop_predicate(std::function<bool()> predicate);

    Result<void> connect(const PeerOptions &options = PeerOptions());
    Result<void> handshake(const PeerOptions &options = PeerOptions());
    Result<void> wait_until_unchoked(const PeerOptions &options = PeerOptions());

    bool has_piece(size_t index) const;
    Result<std::vector<char>> download_piece(size_t index, size_t length,
                                             const PeerOptions &options = PeerOptions());
    void send_have(size_t index);
    void close();

private:
    Result<void> send_message(uint8_t id, const char *payload, size_t length);
    Result<std::vector<char>> read_message(int timeout_ms);
    Result<void> read_exact(void *data, size_t length);
    void parse_bitfield(const std::vector<char> &payload);
    void mark_have(uint32_t index);
    bool stopped() const;

    std::string host_;
    uint16_t port_ = 0;
    std::array<uint8_t, 20> info_hash_{};
    std::array<uint8_t, 20> peer_id_{};
    cpdm_socket_t socket_ = net::kInvalidSocket;
    size_t piece_count_ = 0;
    std::vector<bool> pieces_;
    bool bitfield_known_ = false;
    std::function<bool()> stop_predicate_;
};

} // namespace cpdm::bt
