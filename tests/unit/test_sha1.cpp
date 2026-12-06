#include "common/sha1.hpp"
#include "test_framework.hpp"

#include <algorithm>
#include <string>

using namespace cpdm;

TEST(sha1_known_vectors) {
    CHECK_EQ(sha1_hex(""), std::string("da39a3ee5e6b4b0d3255bfef95601890afd80709"));
    CHECK_EQ(sha1_hex("abc"), std::string("a9993e364706816aba3e25717850c26c9cd0d89d"));
    CHECK_EQ(sha1_hex("The quick brown fox jumps over the lazy dog"),
             std::string("2fd4e1c67a2d28fced849ee1bb76e7391b93eb12"));
}

TEST(sha1_streaming_matches_one_shot) {
    std::string data(1000000, 'a');
    CHECK_EQ(sha1_hex(data), std::string("34aa973cd4c4daa4f61eeb2bdbad27316534016f"));

    Sha1 streaming;
    size_t offset = 0;
    while (offset < data.size()) {
        size_t take = std::min<size_t>(12345, data.size() - offset);
        streaming.update(data.data() + offset, take);
        offset += take;
    }
    CHECK_EQ(Sha1::hex(streaming.finish()),
             std::string("34aa973cd4c4daa4f61eeb2bdbad27316534016f"));
}
