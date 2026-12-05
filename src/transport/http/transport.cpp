#include "transport/http/transport.hpp"

#include <algorithm>
#include <charconv>
#include <cctype>

namespace cpdm::http {
namespace {

std::string lower(std::string_view text) {
    std::string out(text);
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return out;
}

std::string trim(std::string_view text) {
    size_t begin = 0;
    size_t end = text.size();
    while (begin < end && (text[begin] == ' ' || text[begin] == '\t')) {
        ++begin;
    }
    while (end > begin &&
           (text[end - 1] == ' ' || text[end - 1] == '\t' || text[end - 1] == '\r' ||
            text[end - 1] == '\n')) {
        --end;
    }
    return std::string(text.substr(begin, end - begin));
}

bool parse_u64(std::string_view text, uint64_t &value) {
    if (text.empty()) {
        return false;
    }
    auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    return result.ec == std::errc() && result.ptr == text.data() + text.size();
}

} // namespace

void ResponseMeta::reset() { *this = ResponseMeta{}; }

bool parse_status_line(std::string_view line, int &status) {
    if (line.rfind("HTTP/", 0) != 0) {
        return false;
    }
    auto space = line.find(' ');
    if (space == std::string_view::npos) {
        return false;
    }
    auto next = line.find(' ', space + 1);
    std::string_view code = next == std::string_view::npos
                                ? line.substr(space + 1)
                                : line.substr(space + 1, next - space - 1);
    int value = 0;
    auto result = std::from_chars(code.data(), code.data() + code.size(), value);
    if (result.ec != std::errc() || result.ptr != code.data() + code.size()) {
        return false;
    }
    status = value;
    return true;
}

void parse_header_line(std::string_view line, ResponseMeta &meta) {
    auto colon = line.find(':');
    if (colon == std::string_view::npos) {
        return;
    }
    std::string name = lower(trim(line.substr(0, colon)));
    std::string value = trim(line.substr(colon + 1));
    if (name == "content-range") {
        meta.has_content_range = true;
        meta.content_range_valid = false;
        meta.total_known = false;
        /* Accept the ranged form and the unsatisfied form with a star span. */
        auto range_start = value.find("bytes");
        if (range_start == std::string::npos) {
            return;
        }
        std::string_view spec(value);
        spec.remove_prefix(range_start + 5);
        while (!spec.empty() && spec.front() == ' ') {
            spec.remove_prefix(1);
        }
        auto slash = spec.find('/');
        if (slash == std::string_view::npos) {
            return;
        }
        std::string_view span = spec.substr(0, slash);
        std::string_view total_text = spec.substr(slash + 1);
        if (!total_text.empty() && total_text != "*") {
            uint64_t total = 0;
            if (parse_u64(total_text, total)) {
                meta.total_known = true;
                meta.total = total;
            }
        }
        if (span == "*") {
            return;
        }
        auto dash = span.find('-');
        if (dash == std::string_view::npos) {
            return;
        }
        uint64_t begin = 0;
        uint64_t end = 0;
        if (!parse_u64(span.substr(0, dash), begin) ||
            !parse_u64(span.substr(dash + 1), end)) {
            return;
        }
        if (end < begin) {
            return;
        }
        meta.range_begin = begin;
        meta.range_end = end;
        meta.content_range_valid = true;
    } else if (name == "content-length") {
        uint64_t length = 0;
        if (parse_u64(value, length)) {
            meta.has_content_length = true;
            meta.content_length = length;
        }
    } else if (name == "etag") {
        meta.etag = value;
    } else if (name == "last-modified") {
        meta.last_modified = value;
    }
}

bool content_range_matches(const ResponseMeta &meta, uint64_t begin,
                           uint64_t end_exclusive) {
    if (!meta.content_range_valid || end_exclusive == 0) {
        return false;
    }
    return meta.range_begin == begin && meta.range_end == end_exclusive - 1;
}

std::string make_range_header(uint64_t begin, uint64_t end_exclusive) {
    if (end_exclusive <= begin) {
        return {};
    }
    return std::to_string(begin) + "-" + std::to_string(end_exclusive - 1);
}

bool is_strong_etag(std::string_view etag) {
    if (etag.empty()) {
        return false;
    }
    if (etag.size() >= 2 && etag[0] == 'W' && etag[1] == '/') {
        return false;
    }
    return true;
}

} // namespace cpdm::http
