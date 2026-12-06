#include "engine/engine.hpp"
#include "test_bittorrent_swarm.hpp"
#include "test_framework.hpp"

#include "common/sha256.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

using namespace cpdm;
using namespace std::chrono;
using cpdm::test::TestBitTorrentSwarm;

namespace {

struct TempDir {
    std::filesystem::path path;
    TempDir() {
        auto base = std::filesystem::temp_directory_path();
        path = base / ("cpdm-bt-test-" + std::to_string(
                                            steady_clock::now().time_since_epoch().count()));
        std::filesystem::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

std::vector<char> make_payload(size_t size, unsigned seed) {
    std::vector<char> payload(size);
    uint32_t state = seed;
    for (size_t i = 0; i < size; ++i) {
        state = state * 1664525u + 1013904223u;
        payload[i] = static_cast<char>((state >> 24) & 0xff);
    }
    return payload;
}

std::string hash_of(const std::vector<char> &payload) {
    return Sha256::hex_from_bytes(payload.data(), payload.size());
}

std::vector<char> read_file(const std::filesystem::path &path) {
    std::ifstream input(path, std::ios::binary);
    return std::vector<char>(std::istreambuf_iterator<char>(input),
                             std::istreambuf_iterator<char>());
}

EngineOptions test_options(const TempDir &dir) {
    EngineOptions options;
    options.data_dir = dir.path / "data";
    options.default_output_dir = dir.path / "downloads";
    options.checkpoint_interval_ms = 100;
    options.max_active_tasks = 2;
    options.retry_max = 2;
    return options;
}

nlohmann::json wait_for(Engine &engine, uint64_t id,
                        const std::vector<std::string> &states, int timeout_ms) {
    auto deadline = steady_clock::now() + milliseconds(timeout_ms);
    nlohmann::json last;
    while (steady_clock::now() < deadline) {
        auto snapshot = engine.snapshot(id);
        if (!snapshot) {
            return nlohmann::json{{"state", "MISSING"}};
        }
        last = snapshot.value();
        const auto &state = last["state"].get_ref<const std::string &>();
        for (const auto &wanted : states) {
            if (state == wanted) {
                return last;
            }
        }
        std::this_thread::sleep_for(milliseconds(30));
    }
    return last;
}

} // namespace

TEST(integration_bittorrent_single_file) {
    constexpr uint64_t piece_length = 16 * 1024;
    auto payload = make_payload(3 * piece_length + 1234, 91);
    TempDir dir;
    TestBitTorrentSwarm swarm(payload, piece_length, "bt.bin", {{"bt.bin", payload.size()}},
                              dir.path / "bt.torrent");
    auto started = swarm.start();
    CHECK(started.ok());

    Engine engine(test_options(dir));
    TaskSpec spec;
    spec.torrent_path = swarm.torrent_path().string();
    spec.url = spec.torrent_path;
    spec.overwrite = true;
    auto added = engine.add(spec);
    CHECK(added.ok());

    auto completed = wait_for(engine, added.value(), {"COMPLETED", "FAILED"}, 90000);
    CHECK_EQ(completed["state"].get<std::string>(), std::string("COMPLETED"));
    CHECK_EQ(completed["protocol"].get<std::string>(), std::string("bittorrent"));
    CHECK(completed.contains("torrent"));
    CHECK_EQ(completed["torrent"]["pieces"].get<size_t>(), size_t(4));
    CHECK_EQ(completed["torrent"]["verifiedPieces"].get<size_t>(), size_t(4));

    auto output = read_file(dir.path / "downloads" / "bt.bin");
    CHECK_EQ(output.size(), payload.size());
    CHECK_EQ(hash_of(output), hash_of(payload));
}

TEST(integration_bittorrent_pause_resume) {
    constexpr uint64_t piece_length = 16 * 1024;
    auto payload = make_payload(64 * piece_length, 211);
    TempDir dir;
    TestBitTorrentSwarm swarm(payload, piece_length, "paused.bin",
                              {{"paused.bin", payload.size()}},
                              dir.path / "paused.torrent", 10);
    auto started = swarm.start();
    CHECK(started.ok());

    Engine engine(test_options(dir));
    TaskSpec spec;
    spec.torrent_path = swarm.torrent_path().string();
    spec.url = spec.torrent_path;
    spec.overwrite = true;
    auto added = engine.add(spec);
    CHECK(added.ok());

    auto running = wait_for(engine, added.value(), {"RUNNING", "COMPLETED", "FAILED"}, 30000);
    CHECK_EQ(running["state"].get<std::string>(), std::string("RUNNING"));
    std::this_thread::sleep_for(milliseconds(120));
    CHECK(engine.pause(added.value()).ok());
    auto paused = wait_for(engine, added.value(), {"PAUSED", "COMPLETED"}, 30000);
    CHECK_EQ(paused["state"].get<std::string>(), std::string("PAUSED"));
    CHECK(paused.value("committedBytes", static_cast<uint64_t>(0)) > 0);

    CHECK(engine.resume(added.value()).ok());
    auto completed = wait_for(engine, added.value(), {"COMPLETED", "FAILED"}, 90000);
    CHECK_EQ(completed["state"].get<std::string>(), std::string("COMPLETED"));
    auto output = read_file(dir.path / "downloads" / "paused.bin");
    CHECK_EQ(hash_of(output), hash_of(payload));
}

TEST(integration_bittorrent_multi_file) {
    constexpr uint64_t piece_length = 16 * 1024;
    auto payload = make_payload(40000, 137);
    TempDir dir;
    TestBitTorrentSwarm swarm(
        payload, piece_length, "bundle",
        {{"first.bin", 20000}, {"nested/second.bin", 20000}}, dir.path / "bundle.torrent");
    auto started = swarm.start();
    CHECK(started.ok());

    Engine engine(test_options(dir));
    TaskSpec spec;
    spec.torrent_path = swarm.torrent_path().string();
    spec.url = spec.torrent_path;
    spec.overwrite = true;
    auto added = engine.add(spec);
    CHECK(added.ok());

    auto completed = wait_for(engine, added.value(), {"COMPLETED", "FAILED"}, 90000);
    CHECK_EQ(completed["state"].get<std::string>(), std::string("COMPLETED"));

    auto first = read_file(dir.path / "downloads" / "bundle" / "first.bin");
    auto second = read_file(dir.path / "downloads" / "bundle" / "nested" / "second.bin");
    CHECK_EQ(first.size(), size_t(20000));
    CHECK_EQ(second.size(), size_t(20000));
    std::vector<char> combined = first;
    combined.insert(combined.end(), second.begin(), second.end());
    CHECK_EQ(hash_of(combined), hash_of(payload));
}
