#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>

#include <nlohmann/json.hpp>

#include "common/result.hpp"

namespace cpdm {

struct EngineOptions {
    std::filesystem::path data_dir;
    std::filesystem::path default_output_dir;
    uint32_t max_active_tasks = 8;
    uint32_t max_requests_global = 64;
    uint32_t max_requests_per_host = 8;
    uint32_t max_segments_per_task = 8;
    uint32_t retry_max = 5;
    uint32_t checkpoint_interval_ms = 2000;
    uint64_t global_limit_bps = 0;
    uint32_t buffer_budget_bytes = 64u * 1024u * 1024u;
    std::string proxy_url;
    std::string proxy_username;
    std::string proxy_password;
    int proxy_type = 0; // 0=HTTP, 1=SOCKS5, 2=SOCKS5h
    bool resume_on_start = true;
    std::string ssh_known_hosts;
};

struct TaskSpec {
    std::string url;
    std::filesystem::path output_dir;
    std::string filename;
    uint32_t max_segments = 0; // 0 = engine default
    uint64_t speed_limit_bps = 0;
    int priority = 0;
    std::string expected_sha256;
    bool overwrite = false;
    std::string torrent_path; // local .torrent file; implies BitTorrent
};

/* Owns the reactor thread, the libcurl multi handle, the disk I/O thread and
 * the SQLite connection. Every public method is safe to call from any thread;
 * commands are serialized on the reactor. */
class Engine {
public:
    explicit Engine(EngineOptions options);
    ~Engine();

    Engine(const Engine &) = delete;
    Engine &operator=(const Engine &) = delete;

    Result<uint64_t> add(TaskSpec spec);
    Result<void> pause(uint64_t id);
    Result<void> resume(uint64_t id);
    Result<void> cancel(uint64_t id);
    Result<void> remove(uint64_t id, bool delete_files);

    Result<nlohmann::json> snapshot(uint64_t id);
    Result<nlohmann::json> list(std::optional<std::string> state, size_t limit);
    Result<nlohmann::json> stats();

    Result<void> set_task_options(uint64_t id, const nlohmann::json &options);
    Result<void> set_global_options(const nlohmann::json &options);

    std::string data_dir() const;
    void shutdown();

    struct Impl;

private:
    std::unique_ptr<Impl> impl_;
};

std::filesystem::path default_data_directory();

} // namespace cpdm
