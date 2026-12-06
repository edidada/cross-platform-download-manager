#include "transport/bittorrent/bencode.hpp"
#include "test_framework.hpp"

using namespace cpdm;
using namespace cpdm::bencode;

TEST(bencode_parses_integers_strings_lists_dicts) {
    auto document = parse("d3:bar4:spam5:emptyde4:listl1:a1:be3:fooi42ee");
    CHECK(document.ok());
    const Value &root = document.value().root;
    CHECK(root.is_dict());
    CHECK_EQ(root.find("foo")->int_or(0), int64_t(42));
    CHECK_EQ(root.find("bar")->string_or(""), std::string("spam"));
    CHECK_EQ(root.find("list")->list.size(), size_t(2));
    CHECK(root.find("list")->list[0].is_string());
    CHECK(root.find("empty")->is_dict());
    CHECK(root.find("empty")->dict.empty());
}

TEST(bencode_round_trip) {
    auto document = parse("d1:ai1e1:bl1:x1:yee");
    CHECK(document.ok());
    CHECK_EQ(encode(document.value().root),
             std::string("d1:ai1e1:bl1:x1:yee"));
}

TEST(bencode_records_info_span) {
    std::string encoded = "d4:infod4:name4:teste6:pieces0:e";
    auto document = parse(encoded);
    CHECK(document.ok());
    const Value *info = document.value().root.find("info");
    CHECK(info != nullptr);
    CHECK(info->end > info->begin);
    std::string raw = document.value().data.substr(info->begin, info->end - info->begin);
    CHECK_EQ(raw, std::string("d4:name4:teste"));
}

TEST(bencode_rejects_malformed_input) {
    CHECK(!parse("").ok());
    CHECK(!parse("i12").ok());
    CHECK(!parse("3:ab").ok());
    CHECK(!parse("d1:ai1e").ok());
    CHECK(!parse("i1ee").ok());
    CHECK(!parse("l").ok());
}
