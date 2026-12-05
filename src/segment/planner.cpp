#include "segment/planner.hpp"

#include <algorithm>

namespace cpdm {

Result<std::vector<SegmentRange>> plan_segments(uint64_t total_size,
                                                uint32_t max_segments,
                                                uint64_t min_segment) {
    if (min_segment == 0) {
        return fail<std::vector<SegmentRange>>(ErrorCode::InvalidArgument,
                                               "minimum segment size must be positive");
    }
    std::vector<SegmentRange> segments;
    if (total_size == 0) {
        return segments;
    }
    uint32_t desired = std::clamp<uint32_t>(max_segments, 1, 1024);
    uint64_t possible = total_size / min_segment;
    uint64_t count = std::min<uint64_t>(desired, std::max<uint64_t>(possible, 1));
    if (count == 0) {
        count = 1;
    }
    uint64_t base = total_size / count;
    uint64_t remainder = total_size % count;
    uint64_t offset = 0;
    segments.reserve(static_cast<size_t>(count));
    for (uint64_t i = 0; i < count; ++i) {
        uint64_t length = base + (i < remainder ? 1 : 0);
        SegmentRange segment;
        segment.index = i;
        segment.begin = offset;
        segment.end = offset + length;
        offset = segment.end;
        segments.push_back(segment);
    }
    return segments;
}

Result<std::pair<SegmentRange, SegmentRange>> split_segment(
    const SegmentRange &range, uint64_t at, uint64_t min_segment) {
    if (range.end < range.begin) {
        return fail<std::pair<SegmentRange, SegmentRange>>(
            ErrorCode::InvalidArgument, "segment end precedes begin");
    }
    if (at <= range.begin || at >= range.end) {
        return fail<std::pair<SegmentRange, SegmentRange>>(
            ErrorCode::InvalidArgument, "split point outside segment");
    }
    if (at - range.begin < min_segment || range.end - at < min_segment) {
        return fail<std::pair<SegmentRange, SegmentRange>>(
            ErrorCode::Conflict, "split would create a segment below the minimum");
    }
    SegmentRange first;
    first.index = range.index;
    first.begin = range.begin;
    first.end = at;
    SegmentRange second;
    second.index = range.index;
    second.begin = at;
    second.end = range.end;
    return std::make_pair(first, second);
}

} // namespace cpdm
