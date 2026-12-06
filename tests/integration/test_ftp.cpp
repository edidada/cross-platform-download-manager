#include "engine/engine.hpp"
#include "test_framework.hpp"
#include "test_ftp_server.hpp"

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
using cpdm::test::TestFtpServer;

namespace {

struct TempDir {
    std::filesystem::path path;
    TempDir() {
        auto base = std::filesystem::temp_directory_path();
        path = base / ("cpdm-ftp-test-" + std::to_string(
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
        state = state * 1103515245u + 12345u;
        payload[i] = static_cast<char>((state >> 16) & 0xff);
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
    options.max_requests_per_host = 2;
    options.retry_max = 2;
    options.buffer_budget_bytes = 4u * 1024u * 1024u;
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
        std::this_thread::sleep_for(milliseconds(20));
    }
    return last;
}

bool wait_written(Engine &engine, uint64_t id, uint64_t threshold, int timeout_ms) {
    auto deadline = steady_clock::now() + milliseconds(timeout_ms);
    while (steady_clock::now() < deadline) {
        auto snapshot = engine.snapshot(id);
        if (snapshot) {
            if (snapshot.value().value("writtenBytes", static_cast<uint64_t>(0)) >=
                threshold) {
                return true;
            }
            const auto &state = snapshot.value()["state"].get_ref<const std::string &>();
            if (state == "COMPLETED") {
                return true;
            }
            if (state == "FAILED" || state == "CANCELED") {
                return false;
            }
        }
        std::this_thread::sleep_for(milliseconds(10));
    }
    return false;
}

} // namespace

TEST(integration_ftp_download_and_resume) {
    auto payload = make_payload(4u * 1024u * 1024u, 101);
    TestFtpServer server({payload, 1});
    auto started = server.start();
    CHECK(started.ok());

    TempDir dir;
    Engine engine(test_options(dir));
    TaskSpec spec;
    spec.url = server.url();
    spec.filename = "ftp.bin";
    spec.expected_sha256 = hash_of(payload);
    spec.overwrite = true;
    auto added = engine.add(spec);
    CHECK(added.ok());

    CHECK(wait_written(engine, added.value(), 512u * 1024u, 30000));
    CHECK(engine.pause(added.value()).ok());
    auto paused = wait_for(engine, added.value(), {"PAUSED", "COMPLETED"}, 15000);
    CHECK_EQ(paused["state"].get<std::string>(), std::string("PAUSED"));
    CHECK_EQ(paused["protocol"].get<std::string>(), std::string("ftp"));
    CHECK(paused.value("committedBytes", static_cast<uint64_t>(0)) > 0);
    CHECK_EQ(paused["segments"].size(), size_t(1));

    CHECK(engine.resume(added.value()).ok());
    auto completed = wait_for(engine, added.value(), {"COMPLETED", "FAILED"}, 60000);
    CHECK_EQ(completed["state"].get<std::string>(), std::string("COMPLETED"));
    auto output = read_file(dir.path / "downloads" / "ftp.bin");
    CHECK_EQ(hash_of(output), hash_of(payload));
}

TEST(integration_sftp_routing_failure) {
    TempDir dir;
    Engine engine(test_options(dir));
    TaskSpec spec;
    spec.url = "sftp://127.0.0.1:1/file.bin";
    spec.filename = "sftp.bin";
    spec.overwrite = true;
    auto added = engine.add(spec);
    CHECK(added.ok());
    auto failed = wait_for(engine, added.value(), {"FAILED", "COMPLETED"}, 30000);
    CHECK_EQ(failed["state"].get<std::string>(), std::string("FAILED"));
    CHECK_EQ(failed["protocol"].get<std::string>(), std::string("sftp"));
}
