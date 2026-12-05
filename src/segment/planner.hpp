#pragma once

#include <cstdint>
#include <vector>

#include "common/result.hpp"

namespace cpdm {

/* Half-open byte range [begin, end). HTTP ranges are converted to the closed
 * form bytes=begin-(end-1) by the transport. */
struct SegmentRange {
    uint64_t index = 0;
    uint64_t begin = 0;
    uint64_t end = 0;

    uint64_t length() const { return end - begin; }
};

constexpr uint64_t kDefaultMinSegmentBytes = 1ull << 20;

/* Splits a resource of total_size bytes into contiguous, non-overlapping
 * segments. A zero-sized resource yields no segments. */
Result<std::vector<SegmentRange>> plan_segments(
    uint64_t total_size, uint32_t max_segments,
    uint64_t min_segment = kDefaultMinSegmentBytes);

/* Splits [range.begin, range.end) at absolute offset `at`. Both halves must be
 * at least min_segment bytes. */
Result<std::pair<SegmentRange, SegmentRange>> split_segment(
    const SegmentRange &range, uint64_t at,
    uint64_t min_segment = kDefaultMinSegmentBytes);

} // namespace cpdm
