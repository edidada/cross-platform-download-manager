#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace cpdm::http {

/* Response metadata gathered while libcurl delivers headers. */
struct ResponseMeta {
    int status = 0;
    bool has_content_range = false;
    bool content_range_valid = false;
    uint64_t range_begin = 0;
    uint64_t range_end = 0; // inclusive
    bool total_known = false;
    uint64_t total = 0;
    bool has_content_length = false;
    uint64_t content_length = 0;
    std::string etag;
    std::string last_modified;

    void reset();
};

bool parse_status_line(std::string_view line, int &status);
void parse_header_line(std::string_view line, ResponseMeta &meta);

/* True when a 206 response covers exactly the requested closed range. */
bool content_range_matches(const ResponseMeta &meta, uint64_t begin,
                           uint64_t end_exclusive);

std::string make_range_header(uint64_t begin, uint64_t end_exclusive);

/* ETags starting with W/ are weak and must not be used with If-Range. */
bool is_strong_etag(std::string_view etag);

} // namespace cpdm::http
