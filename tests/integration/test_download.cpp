#include "engine/engine.hpp"
#include "test_framework.hpp"
#include "test_http_server.hpp"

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
using cpdm::test::TestHttpServer;

namespace {

struct TempDir {
    std::filesystem::path path;
    TempDir() {
        auto base = std::filesystem::temp_directory_path();
        for (int attempt = 0; attempt < 100; ++attempt) {
            auto candidate = base / ("cpdm-test-" + std::to_string(
                                                     std::chrono::steady_clock::now()
                                                         .time_since_epoch()
                                                         .count()) +
                                     "-" + std::to_string(attempt));
            std::error_code ec;
            if (std::filesystem::create_directories(candidate, ec)) {
                path = candidate;
                return;
            }
        }
        path = base / "cpdm-test-fallback";
        std::filesystem::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

std::vector<char> make_payload(size_t size, unsigned seed = 7) {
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

EngineOptions test_options(const TempDir &dir) {
    EngineOptions options;
    options.data_dir = dir.path / "data";
    options.default_output_dir = dir.path / "downloads";
    options.checkpoint_interval_ms = 100;
    options.max_active_tasks = 4;
    options.max_requests_per_host = 8;
    options.retry_max = 2;
    options.buffer_budget_bytes = 4u * 1024u * 1024u;
    return options;
}

nlohmann::json wait_for_state(Engine &engine, uint64_t id,
                              const std::vector<std::string> &states, int timeout_ms) {
    auto deadline = steady_clock::now() + milliseconds(timeout_ms);
    nlohmann::json last;
    while (steady_clock::now() < deadline) {
        auto snapshot = engine.snapshot(id);
        if (!snapshot) {
            return nlohmann::json{{"state", "MISSING"}, {"error", snapshot.error().message}};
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

bool wait_until_written(Engine &engine, uint64_t id, uint64_t threshold,
                        int timeout_ms) {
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

std::vector<char> read_file(const std::filesystem::path &path) {
    std::ifstream input(path, std::ios::binary);
    return std::vector<char>(std::istreambuf_iterator<char>(input),
                             std::istreambuf_iterator<char>());
}

} // namespace

TEST(integration_multi_segment_download) {
    auto payload = make_payload(2u * 1024u * 1024u);
    TestHttpServer server({payload, true, false, true, 0, 0});
    auto started = server.start();
    CHECK(started.ok());

    TempDir dir;
    Engine engine(test_options(dir));
    TaskSpec spec;
    spec.url = server.url();
    spec.filename = "multi.bin";
    spec.max_segments = 4;
    spec.expected_sha256 = hash_of(payload);
    spec.overwrite = true;
    auto added = engine.add(spec);
    CHECK(added.ok());

    auto snapshot = wait_for_state(engine, added.value(), {"COMPLETED", "FAILED"}, 60000);
    CHECK_EQ(snapshot["state"].get<std::string>(), std::string("COMPLETED"));
    auto output = read_file(dir.path / "downloads" / "multi.bin");
    CHECK_EQ(output.size(), payload.size());
    CHECK_EQ(hash_of(output), hash_of(payload));
    CHECK_EQ(snapshot["segments"].size(), size_t(4));
    CHECK_EQ(snapshot.value("committedBytes", static_cast<uint64_t>(0)),
             static_cast<uint64_t>(payload.size()));
}

TEST(integration_pause_and_resume) {
    auto payload = make_payload(16u * 1024u * 1024u, 11);
    TestHttpServer server({payload, true, false, true, 2, 0});
    auto started = server.start();
    CHECK(started.ok());

    TempDir dir;
    Engine engine(test_options(dir));
    TaskSpec spec;
    spec.url = server.url();
    spec.filename = "pause.bin";
    spec.max_segments = 4;
    spec.expected_sha256 = hash_of(payload);
    spec.overwrite = true;
    auto added = engine.add(spec);
    CHECK(added.ok());

    CHECK(wait_until_written(engine, added.value(), 512u * 1024u, 30000));
    auto paused_result = engine.pause(added.value());
    CHECK(paused_result.ok());
    auto paused = wait_for_state(engine, added.value(), {"PAUSED", "COMPLETED"}, 15000);
    CHECK_EQ(paused["state"].get<std::string>(), std::string("PAUSED"));
    CHECK(paused.value("committedBytes", static_cast<uint64_t>(0)) > 0);

    auto resumed = engine.resume(added.value());
    CHECK(resumed.ok());
    auto completed = wait_for_state(engine, added.value(), {"COMPLETED", "FAILED"}, 60000);
    CHECK_EQ(completed["state"].get<std::string>(), std::string("COMPLETED"));
    auto output = read_file(dir.path / "downloads" / "pause.bin");
    CHECK_EQ(hash_of(output), hash_of(payload));
}

TEST(integration_session_recovery) {
    auto payload = make_payload(8u * 1024u * 1024u, 23);
    TestHttpServer server({payload, true, false, true, 2, 0});
    auto started = server.start();
    CHECK(started.ok());

    TempDir dir;
    uint64_t task_id = 0;
    {
        Engine engine(test_options(dir));
        TaskSpec spec;
        spec.url = server.url();
        spec.filename = "recover.bin";
        spec.max_segments = 4;
        spec.expected_sha256 = hash_of(payload);
        spec.overwrite = true;
        auto added = engine.add(spec);
        CHECK(added.ok());
        task_id = added.value();
        CHECK(wait_until_written(engine, task_id, 256u * 1024u, 30000));
        CHECK(engine.pause(task_id).ok());
        auto paused = wait_for_state(engine, task_id, {"PAUSED"}, 15000);
        CHECK_EQ(paused["state"].get<std::string>(), std::string("PAUSED"));
        CHECK(paused.value("committedBytes", static_cast<uint64_t>(0)) > 0);
    }

    {
        Engine engine(test_options(dir));
        auto completed = wait_for_state(engine, task_id, {"COMPLETED", "FAILED"}, 60000);
        CHECK_EQ(completed["state"].get<std::string>(), std::string("COMPLETED"));
    }
    auto output = read_file(dir.path / "downloads" / "recover.bin");
    CHECK_EQ(hash_of(output), hash_of(payload));
}

TEST(integration_server_without_range_support) {
    auto payload = make_payload(512u * 1024u, 31);
    TestHttpServer server({payload, false, false, true, 0, 0});
    auto started = server.start();
    CHECK(started.ok());

    TempDir dir;
    Engine engine(test_options(dir));
    TaskSpec spec;
    spec.url = server.url();
    spec.filename = "single.bin";
    spec.max_segments = 4;
    spec.expected_sha256 = hash_of(payload);
    spec.overwrite = true;
    auto added = engine.add(spec);
    CHECK(added.ok());
    auto completed = wait_for_state(engine, added.value(), {"COMPLETED", "FAILED"}, 60000);
    CHECK_EQ(completed["state"].get<std::string>(), std::string("COMPLETED"));
    auto output = read_file(dir.path / "downloads" / "single.bin");
    CHECK_EQ(hash_of(output), hash_of(payload));
}

TEST(integration_unknown_length_stream) {
    auto payload = make_payload(256u * 1024u, 47);
    TestHttpServer server({payload, false, true, false, 0, 0});
    auto started = server.start();
    CHECK(started.ok());

    TempDir dir;
    Engine engine(test_options(dir));
    TaskSpec spec;
    spec.url = server.url();
    spec.filename = "unknown.bin";
    spec.overwrite = true;
    auto added = engine.add(spec);
    CHECK(added.ok());
    auto completed = wait_for_state(engine, added.value(), {"COMPLETED", "FAILED"}, 60000);
    CHECK_EQ(completed["state"].get<std::string>(), std::string("COMPLETED"));
    auto output = read_file(dir.path / "downloads" / "unknown.bin");
    CHECK_EQ(hash_of(output), hash_of(payload));
}

TEST(integration_zero_byte_resource) {
    std::vector<char> payload;
    TestHttpServer server({payload, true, false, true, 0, 0});
    auto started = server.start();
    CHECK(started.ok());

    TempDir dir;
    Engine engine(test_options(dir));
    TaskSpec spec;
    spec.url = server.url();
    spec.filename = "empty.bin";
    spec.expected_sha256 =
        std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    spec.overwrite = true;
    auto added = engine.add(spec);
    CHECK(added.ok());
    auto completed = wait_for_state(engine, added.value(), {"COMPLETED", "FAILED"}, 30000);
    CHECK_EQ(completed["state"].get<std::string>(), std::string("COMPLETED"));
    auto output = read_file(dir.path / "downloads" / "empty.bin");
    CHECK_EQ(output.size(), size_t(0));
}

TEST(integration_http_error_fails_task) {
    std::vector<char> payload = make_payload(1024);
    TestHttpServer server({payload, true, false, true, 0, 404});
    auto started = server.start();
    CHECK(started.ok());

    TempDir dir;
    Engine engine(test_options(dir));
    TaskSpec spec;
    spec.url = server.url();
    spec.filename = "missing.bin";
    spec.overwrite = true;
    auto added = engine.add(spec);
    CHECK(added.ok());
    auto failed = wait_for_state(engine, added.value(), {"FAILED", "COMPLETED"}, 30000);
    CHECK_EQ(failed["state"].get<std::string>(), std::string("FAILED"));
    CHECK(failed.contains("error"));
    CHECK(failed["error"].is_object());
}
