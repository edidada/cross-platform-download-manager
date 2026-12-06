#pragma once

#include <cstddef>
#include <istream>
#include <ostream>
#include <string>
#include <string_view>

#include "common/result.hpp"

namespace cpdm {

/* Chrome/Firefox native messaging frames: a 32-bit little-endian length
 * followed by that many bytes of UTF-8 JSON. */
Result<std::string> read_native_message(std::istream &input,
                                        size_t max_bytes = 1024 * 1024);
Result<void> write_native_message(std::ostream &output, std::string_view message);

} // namespace cpdm
