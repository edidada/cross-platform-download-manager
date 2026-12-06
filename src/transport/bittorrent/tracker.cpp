#include "transport/bittorrent/tracker.hpp"

#include "transport/bittorrent/bencode.hpp"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#endif

#include <curl/curl.h>

#include <algorithm>
#include <charconv>

namespace cpdm::bt {
namespace {

size_t append_callback(char *data, size_t size, size_t nmemb, void *userdata) {
    auto *buffer = static_cast<std::string *>(userdata);
    buffer->append(data, size * nmemb);
    return size * nmemb;
}

std::string encode_u64(uint64_t value) { return std::to_string(value); }

uint16_t read_be16(const unsigned char *p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

void add_compact_peers(std::string_view compact, size_t stride,
                       std::vector<PeerEndpoint> &peers, bool ipv6) {
    for (size_t offset = 0; offset + stride <= compact.size(); offset += stride) {
        PeerEndpoint peer;
        if (ipv6) {
            const auto *bytes = reinterpret_cast<const unsigned char *>(compact.data() + offset);
            char text[64];
            if (inet_ntop(AF_INET6, bytes, text, sizeof(text)) != nullptr) {
                peer.host = text;
            }
        } else {
            const auto *bytes = reinterpret_cast<const unsigned char *>(compact.data() + offset);
            peer.host = std::to_string(bytes[0]) + "." + std::to_string(bytes[1]) + "." +
                        std::to_string(bytes[2]) + "." + std::to_string(bytes[3]);
        }
        peer.port = read_be16(reinterpret_cast<const unsigned char *>(compact.data() + offset +
                                                                     stride - 2));
        if (!peer.host.empty() && peer.port != 0) {
            peers.push_back(std::move(peer));
        }
    }
}

} // namespace

std::string url_encode_bytes(const void *data, size_t length) {
    static const char *hex = "0123456789ABCDEF";
    const auto *bytes = static_cast<const unsigned char *>(data);
    std::string out;
    out.reserve(length * 3);
    for (size_t i = 0; i < length; ++i) {
        unsigned char c = bytes[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(hex[c >> 4]);
            out.push_back(hex[c & 0x0f]);
        }
    }
    return out;
}

Result<TrackerResponse> tracker_announce(
    const TorrentMeta &meta, const std::array<uint8_t, 20> &peer_id,
    uint16_t listen_port, uint64_t downloaded, uint64_t left,
    std::string_view event, int timeout_ms) {
    if (meta.trackers.empty()) {
        return make_error(ErrorCode::NotSupported, "torrent has no tracker");
    }
    std::string info_hash = url_encode_bytes(meta.info_hash.data(), meta.info_hash.size());
    std::string peer_text = url_encode_bytes(peer_id.data(), peer_id.size());

    std::string last_error = "no usable HTTP tracker";
    for (const auto &tracker : meta.trackers) {
        if (tracker.rfind("http://", 0) != 0 && tracker.rfind("https://", 0) != 0) {
            continue;
        }
        std::string url = tracker;
        url += url.find('?') == std::string::npos ? '?' : '&';
        url += "info_hash=" + info_hash;
        url += "&peer_id=" + peer_text;
        url += "&port=" + encode_u64(listen_port);
        url += "&uploaded=0&downloaded=" + encode_u64(downloaded);
        url += "&left=" + encode_u64(left);
        url += "&compact=1&numwant=100";
        if (!event.empty()) {
            url += "&event=";
            url += event;
        }

        CURL *easy = curl_easy_init();
        if (easy == nullptr) {
            return make_error(ErrorCode::Internal, "curl_easy_init failed");
        }
        std::string body;
        curl_easy_setopt(easy, CURLOPT_URL, url.c_str());
        curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION, &append_callback);
        curl_easy_setopt(easy, CURLOPT_WRITEDATA, &body);
        curl_easy_setopt(easy, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(easy, CURLOPT_MAXREDIRS, 5L);
        curl_easy_setopt(easy, CURLOPT_TIMEOUT_MS, timeout_ms);
        curl_easy_setopt(easy, CURLOPT_CONNECTTIMEOUT_MS, std::min(timeout_ms, 5000));
        curl_easy_setopt(easy, CURLOPT_USERAGENT, "cpdm/0.1.0");
        curl_easy_setopt(easy, CURLOPT_NOSIGNAL, 1L);
#if LIBCURL_VERSION_NUM >= 0x075500
        curl_easy_setopt(easy, CURLOPT_PROTOCOLS_STR, "http,https");
#else
        curl_easy_setopt(easy, CURLOPT_PROTOCOLS,
                         static_cast<long>(CURLPROTO_HTTP | CURLPROTO_HTTPS));
#endif
        CURLcode code = curl_easy_perform(easy);
        long status = 0;
        curl_easy_getinfo(easy, CURLINFO_RESPONSE_CODE, &status);
        curl_easy_cleanup(easy);
        if (code != CURLE_OK) {
            last_error = curl_easy_strerror(code);
            continue;
        }
        if (status >= 400) {
            last_error = "tracker returned HTTP " + std::to_string(status);
            continue;
        }

        auto document = bencode::parse(body);
        if (!document) {
            last_error = document.error().message;
            continue;
        }
        const auto &root = document.value().root;
        if (!root.is_dict()) {
            last_error = "tracker response is not a dictionary";
            continue;
        }
        if (const auto *failure = root.find("failure reason");
            failure != nullptr && failure->is_string()) {
            last_error = failure->string;
            continue;
        }

        TrackerResponse response;
        if (const auto *interval = root.find("interval");
            interval != nullptr && interval->is_integer()) {
            response.interval_seconds =
                static_cast<int>(std::clamp<int64_t>(interval->integer, 30, 3600));
        }
        if (const auto *peers = root.find("peers")) {
            if (peers->is_string()) {
                add_compact_peers(peers->string, 6, response.peers, false);
            } else if (peers->is_list()) {
                for (const auto &entry : peers->list) {
                    if (!entry.is_dict()) {
                        continue;
                    }
                    const auto *ip = entry.find("ip");
                    const auto *port = entry.find("port");
                    if (ip != nullptr && ip->is_string() && port != nullptr &&
                        port->is_integer() && port->integer > 0 && port->integer < 65536) {
                        response.peers.push_back(PeerEndpoint{
                            ip->string, static_cast<uint16_t>(port->integer)});
                    }
                }
            }
        }
        if (const auto *peers6 = root.find("peers6");
            peers6 != nullptr && peers6->is_string()) {
            add_compact_peers(peers6->string, 18, response.peers, true);
        }
        return response;
    }
    return make_error(ErrorCode::Network, last_error);
}

} // namespace cpdm::bt
