#include "segment/planner.hpp"
#include "test_framework.hpp"

#include <cstdint>

using namespace cpdm;

TEST(planner_design_document_example) {
    constexpr uint64_t MiB = 1024ull * 1024ull;
    auto planned = plan_segments(100 * MiB, 4);
    CHECK(planned.ok());
    const auto &segments = planned.value();
    CHECK_EQ(segments.size(), size_t(4));
    CHECK_EQ(segments[0].begin, uint64_t(0));
    CHECK_EQ(segments[0].end, uint64_t(26214400));
    CHECK_EQ(segments[1].begin, uint64_t(26214400));
    CHECK_EQ(segments[1].end, uint64_t(52428800));
    CHECK_EQ(segments[2].begin, uint64_t(52428800));
    CHECK_EQ(segments[2].end, uint64_t(78643200));
    CHECK_EQ(segments[3].begin, uint64_t(78643200));
    CHECK_EQ(segments[3].end, uint64_t(104857600));
}

TEST(planner_is_contiguous_and_covers_resource) {
    for (uint64_t size : {uint64_t(1), uint64_t(1024), uint64_t(4u << 20),
                          uint64_t(100u << 20), (uint64_t(1) << 40)}) {
        auto planned = plan_segments(size, 8);
        CHECK(planned.ok());
        CHECK(!planned.value().empty());
        CHECK_EQ(planned.value().front().begin, uint64_t(0));
        CHECK_EQ(planned.value().back().end, size);
        for (size_t i = 1; i < planned.value().size(); ++i) {
            CHECK_EQ(planned.value()[i].begin, planned.value()[i - 1].end);
        }
    }
}

TEST(planner_zero_and_small_files) {
    auto empty = plan_segments(0, 8);
    CHECK(empty.ok());
    CHECK(empty.value().empty());

    auto small = plan_segments(64 * 1024, 8);
    CHECK(small.ok());
    CHECK_EQ(small.value().size(), size_t(1));
    CHECK_EQ(small.value()[0].end, uint64_t(64 * 1024));
}

TEST(planner_respects_min_segment) {
    constexpr uint64_t MiB = 1024ull * 1024ull;
    auto planned = plan_segments(5 * MiB, 8, MiB);
    CHECK(planned.ok());
    CHECK_EQ(planned.value().size(), size_t(5));
    for (const auto &segment : planned.value()) {
        CHECK(segment.length() >= MiB);
    }
}

TEST(planner_handles_maximum_size_without_overflow) {
    uint64_t total = UINT64_MAX;
    auto planned = plan_segments(total, 4);
    CHECK(planned.ok());
    CHECK_EQ(planned.value().size(), size_t(4));
    CHECK_EQ(planned.value().front().begin, uint64_t(0));
    CHECK_EQ(planned.value().back().end, total);
    for (const auto &segment : planned.value()) {
        CHECK(segment.end > segment.begin);
    }
}

TEST(planner_split_rules) {
    SegmentRange range{0, 0, 4u << 20};
    auto split = split_segment(range, 2u << 20, 1u << 20);
    CHECK(split.ok());
    CHECK_EQ(split.value().first.begin, uint64_t(0));
    CHECK_EQ(split.value().first.end, uint64_t(2u << 20));
    CHECK_EQ(split.value().second.begin, uint64_t(2u << 20));
    CHECK_EQ(split.value().second.end, uint64_t(4u << 20));

    CHECK(!split_segment(range, 128 * 1024, 1u << 20).ok());
    CHECK(!split_segment(range, 0, 1u << 20).ok());
    CHECK(!split_segment(range, range.end, 1u << 20).ok());
}
