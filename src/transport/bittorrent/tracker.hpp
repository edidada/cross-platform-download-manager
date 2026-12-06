#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "common/result.hpp"
#include "transport/bittorrent/torrent_meta.hpp"

namespace cpdm::bt {

struct PeerEndpoint {
    std::string host;
    uint16_t port = 0;
};

struct TrackerResponse {
    std::vector<PeerEndpoint> peers;
    int interval_seconds = 1800;
};

/* Announces over HTTP(S). UDP trackers are skipped. */
Result<TrackerResponse> tracker_announce(
    const TorrentMeta &meta, const std::array<uint8_t, 20> &peer_id,
    uint16_t listen_port, uint64_t downloaded, uint64_t left,
    std::string_view event, int timeout_ms = 10000);

std::string url_encode_bytes(const void *data, size_t length);

} // namespace cpdm::bt
