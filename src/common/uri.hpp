#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "common/result.hpp"

namespace cpdm {

struct ParsedUrl {
    std::string scheme; // "http" or "https" (lower case)
    std::string host;   // hostname without IPv6 brackets
    uint16_t port = 0;  // explicit or scheme default
    std::string target; // path plus query, always starts with '/'
    bool secure = false;
};

/* Parses and validates an HTTP(S) URL. Rejects other schemes, control
 * characters and malformed authorities. */
Result<ParsedUrl> parse_url(std::string_view url);

/* Derives a safe local filename from a URL path. */
std::string filename_from_url(std::string_view url);

/* Replaces characters that are not safe for a cross-platform filename. */
std::string sanitize_filename(std::string_view name);

std::string percent_decode(std::string_view input);

bool is_loopback_host(std::string_view host);

} // namespace cpdm
