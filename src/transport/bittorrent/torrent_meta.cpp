#include "transport/bittorrent/torrent_meta.hpp"

#include "common/sha1.hpp"
#include "common/uri.hpp"
#include "transport/bittorrent/bencode.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>

namespace cpdm::bt {
namespace {

bool valid_path_component(const std::string &component) {
    if (component.empty() || component == "." || component == "..") {
        return false;
    }
    if (component.size() > 255) {
        return false;
    }
    for (unsigned char c : component) {
        if (c < 0x20 || c == 0x7f || c == '/' || c == '\\') {
            return false;
        }
    }
    return true;
}

Result<uint64_t> positive_integer(const bencode::Value *value, const char *what) {
    if (value == nullptr || !value->is_integer() || value->integer < 0) {
        return make_error(ErrorCode::InvalidArgument,
                          std::string("torrent is missing a valid ") + what);
    }
    return static_cast<uint64_t>(value->integer);
}

} // namespace

uint64_t TorrentMeta::piece_size(size_t index) const {
    uint64_t offset = static_cast<uint64_t>(index) * piece_length;
    if (offset >= total_size) {
        return 0;
    }
    return std::min(piece_length, total_size - offset);
}

std::string TorrentMeta::info_hash_hex() const { return Sha1::hex(info_hash); }

Result<TorrentMeta> parse_torrent_bytes(std::string_view data, std::string source) {
    auto document = bencode::parse(data);
    if (!document) {
        return document.error();
    }
    const auto &root = document.value().root;
    if (!root.is_dict()) {
        return make_error(ErrorCode::InvalidArgument, "torrent root is not a dictionary");
    }
    const auto *info = root.find("info");
    if (info == nullptr || !info->is_dict()) {
        return make_error(ErrorCode::InvalidArgument, "torrent is missing the info dictionary");
    }

    TorrentMeta meta;
    meta.source = std::move(source);
    const auto *name_value = info->find("name");
    meta.name = sanitize_filename(name_value != nullptr ? name_value->string_or("")
                                                        : std::string());
    if (meta.name.empty()) {
        return make_error(ErrorCode::InvalidArgument, "torrent has an empty name");
    }

    auto piece_length = positive_integer(info->find("piece length"), "piece length");
    if (!piece_length) {
        return piece_length.error();
    }
    if (piece_length.value() == 0 || piece_length.value() > (64ull << 20)) {
        return make_error(ErrorCode::InvalidArgument, "invalid torrent piece length");
    }
    meta.piece_length = piece_length.value();

    const auto *pieces = info->find("pieces");
    if (pieces == nullptr || !pieces->is_string() || pieces->string.size() % 20 != 0) {
        return make_error(ErrorCode::InvalidArgument, "invalid torrent piece hashes");
    }
    meta.pieces.reserve(pieces->string.size() / 20);
    for (size_t offset = 0; offset < pieces->string.size(); offset += 20) {
        std::array<uint8_t, 20> hash{};
        std::memcpy(hash.data(), pieces->string.data() + offset, 20);
        meta.pieces.push_back(hash);
    }

    const auto *length = info->find("length");
    const auto *files = info->find("files");
    if (length != nullptr) {
        auto size = positive_integer(length, "file length");
        if (!size) {
            return size.error();
        }
        meta.single_file = true;
        TorrentFile file;
        file.path = meta.name;
        file.offset = 0;
        file.length = size.value();
        meta.total_size = size.value();
        meta.files.push_back(std::move(file));
    } else if (files != nullptr && files->is_list() && !files->list.empty()) {
        meta.single_file = false;
        uint64_t offset = 0;
        for (const auto &entry : files->list) {
            if (!entry.is_dict()) {
                return make_error(ErrorCode::InvalidArgument, "invalid torrent file entry");
            }
            auto size = positive_integer(entry.find("length"), "file length");
            if (!size) {
                return size.error();
            }
            const auto *path = entry.find("path");
            if (path == nullptr || !path->is_list() || path->list.empty()) {
                return make_error(ErrorCode::InvalidArgument, "invalid torrent file path");
            }
            std::string relative;
            for (const auto &component : path->list) {
                if (!component.is_string() || !valid_path_component(component.string)) {
                    return make_error(ErrorCode::InvalidArgument,
                                      "unsafe torrent file path");
                }
                if (!relative.empty()) {
                    relative.push_back('/');
                }
                relative += component.string;
            }
            if (size.value() > std::numeric_limits<uint64_t>::max() - offset) {
                return make_error(ErrorCode::InvalidArgument, "torrent size overflow");
            }
            TorrentFile file;
            file.path = std::move(relative);
            file.offset = offset;
            file.length = size.value();
            offset += size.value();
            meta.files.push_back(std::move(file));
        }
        meta.total_size = offset;
    } else {
        return make_error(ErrorCode::InvalidArgument, "torrent has no files");
    }

    uint64_t expected_pieces =
        meta.total_size == 0 ? 0 : (meta.total_size + meta.piece_length - 1) / meta.piece_length;
    if (expected_pieces != meta.pieces.size()) {
        return make_error(ErrorCode::InvalidArgument,
                          "torrent piece hash count does not match the file size");
    }

    meta.info_hash = sha1_bytes(document.value().data.data() + info->begin,
                                info->end - info->begin);

    if (const auto *announce = root.find("announce");
        announce != nullptr && announce->is_string()) {
        meta.announce = announce->string;
        if (!meta.announce.empty()) {
            meta.trackers.push_back(meta.announce);
        }
    }
    if (const auto *list = root.find("announce-list"); list != nullptr && list->is_list()) {
        for (const auto &tier : list->list) {
            if (!tier.is_list()) {
                continue;
            }
            for (const auto &tracker : tier.list) {
                if (tracker.is_string() && !tracker.string.empty() &&
                    std::find(meta.trackers.begin(), meta.trackers.end(),
                              tracker.string) == meta.trackers.end()) {
                    meta.trackers.push_back(tracker.string);
                }
            }
        }
    }
    if (meta.trackers.empty()) {
        return make_error(ErrorCode::InvalidArgument, "torrent has no HTTP tracker");
    }
    return meta;
}

Result<TorrentMeta> parse_torrent_file(const std::filesystem::path &path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        return make_error(ErrorCode::Io,
                          "cannot open torrent file: " + path.string());
    }
    std::string data((std::istreambuf_iterator<char>(input)),
                     std::istreambuf_iterator<char>());
    if (data.empty() || data.size() > (64u << 20)) {
        return make_error(ErrorCode::InvalidArgument, "torrent file is empty or too large");
    }
    return parse_torrent_bytes(data, path.string());
}

} // namespace cpdm::bt
