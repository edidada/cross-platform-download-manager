#include "common/sha1.hpp"
#include "test_framework.hpp"
#include "transport/bittorrent/bencode.hpp"
#include "transport/bittorrent/torrent_meta.hpp"

#include <array>
#include <string>
#include <vector>

using namespace cpdm;
using namespace cpdm::bencode;

namespace {

std::string make_torrent(const std::string &name, uint64_t piece_length,
                         const std::vector<std::string> &piece_hashes,
                         const std::vector<std::pair<std::string, uint64_t>> &files) {
    Value info;
    info.type = Value::Type::Dictionary;
    info.dict["name"].type = Value::Type::String;
    info.dict["name"].string = name;
    info.dict["piece length"].type = Value::Type::Integer;
    info.dict["piece length"].integer = static_cast<int64_t>(piece_length);
    info.dict["pieces"].type = Value::Type::String;
    for (const auto &hash : piece_hashes) {
        info.dict["pieces"].string += hash;
    }
    if (files.size() == 1) {
        info.dict["length"].type = Value::Type::Integer;
        info.dict["length"].integer = static_cast<int64_t>(files[0].second);
    } else {
        Value list;
        list.type = Value::Type::List;
        for (const auto &[path, length] : files) {
            Value entry;
            entry.type = Value::Type::Dictionary;
            entry.dict["length"].type = Value::Type::Integer;
            entry.dict["length"].integer = static_cast<int64_t>(length);
            Value components;
            components.type = Value::Type::List;
            size_t start = 0;
            while (true) {
                size_t slash = path.find('/', start);
                Value component;
                component.type = Value::Type::String;
                component.string = path.substr(start, slash - start);
                components.list.push_back(component);
                if (slash == std::string::npos) {
                    break;
                }
                start = slash + 1;
            }
            entry.dict["path"] = std::move(components);
            list.list.push_back(std::move(entry));
        }
        info.dict["files"] = std::move(list);
    }

    Value root;
    root.type = Value::Type::Dictionary;
    root.dict["announce"].type = Value::Type::String;
    root.dict["announce"].string = "http://127.0.0.1:1/announce";
    root.dict["info"] = std::move(info);
    return encode(root);
}

} // namespace

TEST(torrent_meta_single_file) {
    std::array<uint8_t, 20> piece_hash{};
    for (size_t i = 0; i < 20; ++i) {
        piece_hash[i] = static_cast<uint8_t>(i);
    }
    std::string encoded = make_torrent("file.bin", 16384, {std::string(
                                                          reinterpret_cast<char *>(
                                                              piece_hash.data()),
                                                          20)},
                                       {{"file.bin", 10000}});
    auto meta = bt::parse_torrent_bytes(encoded);
    CHECK(meta.ok());
    CHECK_EQ(meta.value().name, std::string("file.bin"));
    CHECK_EQ(meta.value().total_size, uint64_t(10000));
    CHECK_EQ(meta.value().piece_length, uint64_t(16384));
    CHECK_EQ(meta.value().piece_count(), size_t(1));
    CHECK_EQ(meta.value().piece_size(0), uint64_t(10000));
    CHECK(meta.value().single_file);
    CHECK_EQ(meta.value().trackers.size(), size_t(1));

    auto info_begin = encoded.find("4:info");
    CHECK(info_begin != std::string::npos);
    std::string info_raw = encoded.substr(info_begin + 6);
    info_raw.pop_back(); // remove root dictionary terminator
    CHECK_EQ(meta.value().info_hash_hex(), sha1_hex(info_raw));
}

TEST(torrent_meta_multi_file_offsets) {
    std::vector<std::string> hashes(2, std::string(20, '\x11'));
    std::string encoded = make_torrent("collection", 16384, hashes,
                                       {{"a.bin", 10000}, {"sub/b.bin", 20000}});
    auto meta = bt::parse_torrent_bytes(encoded);
    CHECK(meta.ok());
    CHECK_EQ(meta.value().total_size, uint64_t(30000));
    CHECK_EQ(meta.value().files.size(), size_t(2));
    CHECK_EQ(meta.value().files[0].offset, uint64_t(0));
    CHECK_EQ(meta.value().files[0].length, uint64_t(10000));
    CHECK_EQ(meta.value().files[1].offset, uint64_t(10000));
    CHECK_EQ(meta.value().files[1].path, std::string("sub/b.bin"));
    CHECK(!meta.value().single_file);
}

TEST(torrent_meta_rejects_unsafe_paths) {
    std::vector<std::string> hashes(2, std::string(20, '\x22'));
    std::string encoded = make_torrent(
        "evil", 16384, hashes, {{"../escape.bin", 10000}, {"safe.bin", 10000}});
    CHECK(!bt::parse_torrent_bytes(encoded).ok());
}

TEST(torrent_meta_rejects_piece_count_mismatch) {
    std::vector<std::string> hashes(1, std::string(20, '\x33'));
    std::string encoded =
        make_torrent("file.bin", 16384, hashes, {{"file.bin", 40000}});
    CHECK(!bt::parse_torrent_bytes(encoded).ok());
}
