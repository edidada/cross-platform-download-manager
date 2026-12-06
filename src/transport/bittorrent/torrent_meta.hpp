#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "common/result.hpp"

namespace cpdm::bt {

struct TorrentFile {
    std::string path; // relative path inside the torrent root
    uint64_t offset = 0;
    uint64_t length = 0;
};

struct TorrentMeta {
    std::string source;
    std::string name;
    std::string announce;
    std::vector<std::string> trackers;
    uint64_t piece_length = 0;
    std::vector<std::array<uint8_t, 20>> pieces;
    std::vector<TorrentFile> files;
    uint64_t total_size = 0;
    bool single_file = true;
    std::array<uint8_t, 20> info_hash{};

    size_t piece_count() const { return pieces.size(); }
    uint64_t piece_size(size_t index) const;
    std::string info_hash_hex() const;
};

Result<TorrentMeta> parse_torrent_bytes(std::string_view data,
                                        std::string source = {});
Result<TorrentMeta> parse_torrent_file(const std::filesystem::path &path);

} // namespace cpdm::bt
