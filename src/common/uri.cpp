#include "common/uri.hpp"

#include <algorithm>
#include <charconv>
#include <cctype>

namespace cpdm {
namespace {

bool has_control_or_space(std::string_view s) {
    for (unsigned char c : s) {
        if (c <= 0x20 || c == 0x7f) {
            return true;
        }
    }
    return false;
}

std::string to_lower_ascii(std::string_view s) {
    std::string out(s);
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return out;
}

bool parse_port(std::string_view text, uint16_t &out) {
    if (text.empty() || text.size() > 5) {
        return false;
    }
    unsigned value = 0;
    auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    if (result.ec != std::errc() || result.ptr != text.data() + text.size()) {
        return false;
    }
    if (value == 0 || value > 65535) {
        return false;
    }
    out = static_cast<uint16_t>(value);
    return true;
}

} // namespace

Result<ParsedUrl> parse_url(std::string_view url) {
    if (url.empty() || url.size() > 8192) {
        return make_error(ErrorCode::InvalidArgument, "empty or oversized URL");
    }
    if (has_control_or_space(url)) {
        return make_error(ErrorCode::InvalidArgument, "URL contains whitespace or control characters");
    }
    auto scheme_end = url.find("://");
    if (scheme_end == std::string_view::npos || scheme_end == 0) {
        return make_error(ErrorCode::InvalidArgument, "URL is missing a scheme");
    }
    ParsedUrl parsed;
    parsed.scheme = to_lower_ascii(url.substr(0, scheme_end));
    if (parsed.scheme == "http") {
        parsed.port = 80;
    } else if (parsed.scheme == "https") {
        parsed.secure = true;
        parsed.port = 443;
    } else if (parsed.scheme == "ftp") {
        parsed.port = 21;
    } else if (parsed.scheme == "ftps") {
        parsed.secure = true;
        parsed.port = 990;
    } else if (parsed.scheme == "sftp") {
        parsed.secure = true;
        parsed.port = 22;
    } else {
        return make_error(ErrorCode::NotSupported,
                          "unsupported URL scheme: " + parsed.scheme);
    }

    std::string_view rest = url.substr(scheme_end + 3);
    auto authority_end = rest.find_first_of("/?#");
    std::string_view authority = authority_end == std::string_view::npos ? rest : rest.substr(0, authority_end);
    std::string_view tail = authority_end == std::string_view::npos ? std::string_view{} : rest.substr(authority_end);

    if (authority.empty()) {
        return make_error(ErrorCode::InvalidArgument, "URL is missing a host");
    }
    auto at = authority.rfind('@');
    if (at != std::string_view::npos) {
        authority.remove_prefix(at + 1);
    }
    std::string_view host = authority;
    std::string_view port_text;
    if (!authority.empty() && authority.front() == '[') {
        auto close = authority.find(']');
        if (close == std::string_view::npos) {
            return make_error(ErrorCode::InvalidArgument, "unterminated IPv6 literal");
        }
        host = authority.substr(1, close - 1);
        std::string_view after = authority.substr(close + 1);
        if (!after.empty()) {
            if (after.front() != ':') {
                return make_error(ErrorCode::InvalidArgument, "invalid authority");
            }
            port_text = after.substr(1);
        }
    } else {
        auto colon = authority.rfind(':');
        if (colon != std::string_view::npos) {
            host = authority.substr(0, colon);
            port_text = authority.substr(colon + 1);
        }
    }
    if (host.empty()) {
        return make_error(ErrorCode::InvalidArgument, "URL is missing a host");
    }
    parsed.host = std::string(host);
    if (parsed.host.find('\\') != std::string::npos) {
        return make_error(ErrorCode::InvalidArgument, "invalid host");
    }
    if (!port_text.empty()) {
        if (!parse_port(port_text, parsed.port)) {
            return make_error(ErrorCode::InvalidArgument, "invalid port");
        }
    }

    if (tail.empty()) {
        parsed.target = "/";
    } else if (tail.front() == '#') {
        parsed.target = "/";
    } else if (tail.front() == '?') {
        parsed.target = "/" + std::string(tail);
    } else {
        parsed.target = std::string(tail);
    }
    auto fragment = parsed.target.find('#');
    if (fragment != std::string::npos) {
        parsed.target.erase(fragment);
    }
    return parsed;
}

std::string percent_decode(std::string_view input) {
    auto hex = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    std::string out;
    out.reserve(input.size());
    for (size_t i = 0; i < input.size(); ++i) {
        if (input[i] == '%' && i + 2 < input.size()) {
            int hi = hex(input[i + 1]);
            int lo = hex(input[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
                continue;
            }
        }
        out.push_back(input[i]);
    }
    return out;
}

std::string sanitize_filename(std::string_view name) {
    if (name.empty()) {
        return "download.bin";
    }
    std::string out;
    out.reserve(name.size());
    for (unsigned char c : name) {
        if (c < 0x20 || c == 0x7f) {
            continue;
        }
        switch (c) {
        case '<':
        case '>':
        case ':':
        case '"':
        case '/':
        case '\\':
        case '|':
        case '?':
        case '*':
            out.push_back('_');
            break;
        default:
            out.push_back(static_cast<char>(c));
            break;
        }
    }
    while (!out.empty() && (out.back() == '.' || out.back() == ' ')) {
        out.pop_back();
    }
    if (out.empty() || out == "." || out == "..") {
        return "download.bin";
    }
    constexpr size_t kMaxFilename = 200;
    if (out.size() > kMaxFilename) {
        out.resize(kMaxFilename);
    }
    return out;
}

std::string filename_from_url(std::string_view url) {
    auto parsed = parse_url(url);
    if (!parsed) {
        return "download.bin";
    }
    std::string_view target = parsed.value().target;
    auto query = target.find('?');
    if (query != std::string_view::npos) {
        target = target.substr(0, query);
    }
    auto slash = target.rfind('/');
    std::string_view last = slash == std::string_view::npos ? target : target.substr(slash + 1);
    return sanitize_filename(percent_decode(last));
}

bool is_loopback_host(std::string_view host) {
    std::string lowered = to_lower_ascii(host);
    return lowered == "localhost" || lowered == "127.0.0.1" || lowered == "::1" ||
           lowered.rfind("127.", 0) == 0;
}

} // namespace cpdm
