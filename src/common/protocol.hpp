#pragma once

#include <string>
#include <string_view>

namespace cpdm {

enum class Protocol { Http, Ftp, Sftp, BitTorrent };

inline const char *protocol_name(Protocol protocol) {
    switch (protocol) {
    case Protocol::Http:
        return "http";
    case Protocol::Ftp:
        return "ftp";
    case Protocol::Sftp:
        return "sftp";
    case Protocol::BitTorrent:
        return "bittorrent";
    }
    return "http";
}

inline Protocol protocol_from_name(std::string_view name) {
    if (name == "ftp" || name == "ftps") {
        return Protocol::Ftp;
    }
    if (name == "sftp" || name == "scp") {
        return Protocol::Sftp;
    }
    if (name == "bittorrent" || name == "torrent" || name == "bt") {
        return Protocol::BitTorrent;
    }
    return Protocol::Http;
}

inline bool is_http_protocol(Protocol protocol) {
    return protocol == Protocol::Http;
}

inline bool has_torrent_suffix(std::string_view value) {
    constexpr std::string_view suffix = ".torrent";
    if (value.size() < suffix.size()) {
        return false;
    }
    for (size_t i = 0; i < suffix.size(); ++i) {
        char c = value[value.size() - suffix.size() + i];
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
        if (c != suffix[i]) {
            return false;
        }
    }
    return true;
}

} // namespace cpdm
