#include "common/sha256.hpp"
#include "test_framework.hpp"

#include <algorithm>
#include <string>

using namespace cpdm;

TEST(sha256_known_vectors) {
    CHECK_EQ(sha256_hex(""),
             std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    CHECK_EQ(sha256_hex("abc"),
             std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    CHECK_EQ(sha256_hex("The quick brown fox jumps over the lazy dog"),
             std::string("d7a8fbb307d7809469ca9abcb0082e4f8d5651e46d3cdb762d02d0bf37c9e592"));
}

TEST(sha256_streaming_matches_one_shot) {
    std::string million_a(1000000, 'a');
    CHECK_EQ(sha256_hex(million_a),
             std::string("cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"));

    Sha256 streaming;
    size_t offset = 0;
    size_t step = 777;
    while (offset < million_a.size()) {
        size_t take = std::min(step, million_a.size() - offset);
        streaming.update(million_a.data() + offset, take);
        offset += take;
    }
    CHECK_EQ(Sha256::hex(streaming.finish()),
             std::string("cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"));
}
