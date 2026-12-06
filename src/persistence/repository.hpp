#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "common/result.hpp"

struct sqlite3;

namespace cpdm {

struct SegmentRecord {
    uint64_t index = 0;
    uint64_t begin = 0;
    uint64_t end = 0;
    uint64_t durable_next = 0;
    uint32_t attempts = 0;
};

struct TaskRecord {
    uint64_t id = 0;
    std::string url;
    std::string final_path;
    std::string part_path;
    std::string state;
    std::string protocol = "http";
    std::string torrent_path;
    std::optional<uint64_t> total_size;
    std::string etag;
    std::string last_modified;
    int generation = 0;
    int priority = 0;
    uint64_t speed_limit = 0;
    std::string expected_sha256;
    std::string error_code;
    int64_t created_at = 0;
    int64_t updated_at = 0;
    std::vector<SegmentRecord> segments;
};

/* SQLite-backed repository. All calls are expected to come from the engine
 * reactor thread; the connection uses WAL with synchronous=FULL so that a
 * committed checkpoint has hit stable storage first. */
class Repository {
public:
    static Result<std::unique_ptr<Repository>> open(const std::filesystem::path &db_path);
    ~Repository();

    Repository(const Repository &) = delete;
    Repository &operator=(const Repository &) = delete;

    Result<uint64_t> insert(TaskRecord record);
    Result<void> save(const TaskRecord &record);
    Result<std::vector<TaskRecord>> load_recoverable();
    Result<void> erase(uint64_t id);

private:
    explicit Repository(sqlite3 *db) : db_(db) {}
    sqlite3 *db_ = nullptr;
};

} // namespace cpdm
