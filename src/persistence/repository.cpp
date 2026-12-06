#include "persistence/repository.hpp"

#include <sqlite3.h>

#include <string>
#include <utility>

namespace cpdm {
namespace {

std::string utf8_path(const std::filesystem::path &path) {
    auto text = path.u8string();
    std::string out;
    out.reserve(text.size());
    for (char8_t character : text) {
        out.push_back(static_cast<char>(character));
    }
    return out;
}

class Statement {
public:
    Statement(sqlite3 *db, const char *sql) {
        int rc = sqlite3_prepare_v2(db, sql, -1, &stmt_, nullptr);
        if (rc != SQLITE_OK) {
            error_ = sqlite3_errmsg(db);
        }
    }

    ~Statement() {
        if (stmt_ != nullptr) {
            sqlite3_finalize(stmt_);
        }
    }

    Statement(const Statement &) = delete;
    Statement &operator=(const Statement &) = delete;

    bool ok() const { return stmt_ != nullptr; }
    const std::string &error() const { return error_; }

    void bind_text(int index, const std::string &value) {
        sqlite3_bind_text(stmt_, index, value.c_str(), -1, SQLITE_TRANSIENT);
    }
    void bind_int64(int index, int64_t value) { sqlite3_bind_int64(stmt_, index, value); }
    void bind_null(int index) { sqlite3_bind_null(stmt_, index); }
    void reset() {
        sqlite3_reset(stmt_);
        sqlite3_clear_bindings(stmt_);
    }

    int step() { return sqlite3_step(stmt_); }
    int64_t column_int64(int index) const { return sqlite3_column_int64(stmt_, index); }
    int column_type(int index) const { return sqlite3_column_type(stmt_, index); }
    std::string column_text(int index) const {
        const unsigned char *text = sqlite3_column_text(stmt_, index);
        return text == nullptr ? std::string()
                               : std::string(reinterpret_cast<const char *>(text));
    }

private:
    sqlite3_stmt *stmt_ = nullptr;
    std::string error_;
};

Result<void> exec(sqlite3 *db, const char *sql) {
    char *error = nullptr;
    int rc = sqlite3_exec(db, sql, nullptr, nullptr, &error);
    if (rc != SQLITE_OK) {
        std::string message = error != nullptr ? error : sqlite3_errmsg(db);
        if (error != nullptr) {
            sqlite3_free(error);
        }
        return make_error(ErrorCode::Io, "sqlite: " + message);
    }
    return Result<void>();
}

class Transaction {
public:
    explicit Transaction(sqlite3 *db) : db_(db) {}
    ~Transaction() {
        if (active_) {
            sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
        }
    }
    Result<void> begin() {
        auto res = exec(db_, "BEGIN IMMEDIATE");
        if (res) {
            active_ = true;
        }
        return res;
    }
    Result<void> commit() {
        auto res = exec(db_, "COMMIT");
        if (res) {
            active_ = false;
        }
        return res;
    }

private:
    sqlite3 *db_;
    bool active_ = false;
};

void bind_task_fields(Statement &stmt, const TaskRecord &record, bool bind_id) {
    int index = 1;
    if (bind_id) {
        stmt.bind_int64(index++, static_cast<int64_t>(record.id));
    }
    stmt.bind_text(index++, record.url);
    stmt.bind_text(index++, record.final_path);
    stmt.bind_text(index++, record.part_path);
    stmt.bind_text(index++, record.state);
    stmt.bind_text(index++, record.protocol);
    stmt.bind_text(index++, record.torrent_path);
    if (record.total_size.has_value()) {
        stmt.bind_int64(index++, static_cast<int64_t>(*record.total_size));
    } else {
        stmt.bind_null(index++);
    }
    stmt.bind_text(index++, record.etag);
    stmt.bind_text(index++, record.last_modified);
    stmt.bind_int64(index++, record.generation);
    stmt.bind_int64(index++, record.priority);
    stmt.bind_int64(index++, static_cast<int64_t>(record.speed_limit));
    stmt.bind_text(index++, record.expected_sha256);
    stmt.bind_text(index++, record.error_code);
    stmt.bind_int64(index++, record.created_at);
    stmt.bind_int64(index++, record.updated_at);
}

Result<void> save_segments(sqlite3 *db, const TaskRecord &record) {
    Statement del(db, "DELETE FROM segments WHERE task_id = ?");
    if (!del.ok()) {
        return make_error(ErrorCode::Io, "sqlite: " + del.error());
    }
    del.bind_int64(1, static_cast<int64_t>(record.id));
    if (del.step() != SQLITE_DONE) {
        return make_error(ErrorCode::Io,
                          "cannot clear segments: " + std::string(sqlite3_errmsg(db)));
    }
    if (record.segments.empty()) {
        return Result<void>();
    }
    Statement ins(db,
                  "INSERT INTO segments (task_id, generation, segment_id, begin_offset, "
                  "end_offset, durable_next, attempts) VALUES (?,?,?,?,?,?,?)");
    if (!ins.ok()) {
        return make_error(ErrorCode::Io, "sqlite: " + ins.error());
    }
    for (const auto &segment : record.segments) {
        ins.bind_int64(1, static_cast<int64_t>(record.id));
        ins.bind_int64(2, record.generation);
        ins.bind_int64(3, static_cast<int64_t>(segment.index));
        ins.bind_int64(4, static_cast<int64_t>(segment.begin));
        ins.bind_int64(5, static_cast<int64_t>(segment.end));
        ins.bind_int64(6, static_cast<int64_t>(segment.durable_next));
        ins.bind_int64(7, segment.attempts);
        if (ins.step() != SQLITE_DONE) {
            return make_error(ErrorCode::Io,
                              "cannot save segment: " + std::string(sqlite3_errmsg(db)));
        }
        ins.reset();
    }
    return Result<void>();
}

} // namespace

Result<std::unique_ptr<Repository>> Repository::open(const std::filesystem::path &db_path) {
    std::error_code ec;
    if (!db_path.parent_path().empty()) {
        std::filesystem::create_directories(db_path.parent_path(), ec);
        if (ec) {
            return fail<std::unique_ptr<Repository>>(
                ErrorCode::Io, "cannot create data directory: " + ec.message());
        }
    }
    sqlite3 *db = nullptr;
    int rc = sqlite3_open_v2(utf8_path(db_path).c_str(), &db,
                             SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE |
                                 SQLITE_OPEN_FULLMUTEX,
                             nullptr);
    if (rc != SQLITE_OK) {
        std::string message = db != nullptr ? sqlite3_errmsg(db) : "unknown error";
        if (db != nullptr) {
            sqlite3_close(db);
        }
        return fail<std::unique_ptr<Repository>>(ErrorCode::Io,
                                                 "cannot open database: " + message);
    }
    std::unique_ptr<Repository> repository(new Repository(db));
    for (const char *pragma : {"PRAGMA foreign_keys = ON;",
                               "PRAGMA journal_mode = WAL;",
                               "PRAGMA synchronous = FULL;",
                               "PRAGMA busy_timeout = 5000;"}) {
        auto res = exec(db, pragma);
        if (!res) {
            return fail<std::unique_ptr<Repository>>(ErrorCode::Io, res.error().message);
        }
    }

    Statement version(db, "PRAGMA user_version;");
    if (!version.ok() || version.step() != SQLITE_ROW) {
        return fail<std::unique_ptr<Repository>>(ErrorCode::Io,
                                                 "cannot read schema version");
    }
    int user_version = static_cast<int>(version.column_int64(0));
    if (user_version == 0) {
        const char *migration = R"sql(
CREATE TABLE tasks (
 id INTEGER PRIMARY KEY,
 url TEXT NOT NULL,
 final_path TEXT NOT NULL,
 part_path TEXT NOT NULL UNIQUE,
 state TEXT NOT NULL,
 protocol TEXT NOT NULL DEFAULT 'http',
 torrent_path TEXT,
 total_size INTEGER CHECK(total_size IS NULL OR total_size >= 0),
 etag TEXT,
 last_modified TEXT,
 generation INTEGER NOT NULL DEFAULT 0,
 priority INTEGER NOT NULL DEFAULT 0,
 speed_limit INTEGER NOT NULL DEFAULT 0,
 expected_sha256 TEXT,
 error_code TEXT,
 created_at INTEGER NOT NULL,
 updated_at INTEGER NOT NULL
);
CREATE TABLE segments (
 task_id INTEGER NOT NULL REFERENCES tasks(id) ON DELETE CASCADE,
 generation INTEGER NOT NULL,
 segment_id INTEGER NOT NULL,
 begin_offset INTEGER NOT NULL,
 end_offset INTEGER NOT NULL,
 durable_next INTEGER NOT NULL,
 attempts INTEGER NOT NULL DEFAULT 0,
 PRIMARY KEY(task_id,generation,segment_id),
 CHECK(begin_offset >= 0 AND begin_offset <= durable_next
       AND durable_next <= end_offset)
);
CREATE TABLE settings (key TEXT PRIMARY KEY, value TEXT NOT NULL);
CREATE INDEX idx_tasks_state_priority ON tasks(state,priority,created_at);
PRAGMA user_version = 2;
)sql";
        auto created = exec(db, migration);
        if (!created) {
            return fail<std::unique_ptr<Repository>>(ErrorCode::Io, created.error().message);
        }
    } else if (user_version == 1) {
        const char *upgrade = R"sql(
ALTER TABLE tasks ADD COLUMN protocol TEXT NOT NULL DEFAULT 'http';
ALTER TABLE tasks ADD COLUMN torrent_path TEXT;
PRAGMA user_version = 2;
)sql";
        auto upgraded = exec(db, upgrade);
        if (!upgraded) {
            return fail<std::unique_ptr<Repository>>(ErrorCode::Io,
                                                     upgraded.error().message);
        }
    } else if (user_version != 2) {
        return fail<std::unique_ptr<Repository>>(
            ErrorCode::Io,
            "unsupported database schema version " + std::to_string(user_version));
    }
    return repository;
}

Repository::~Repository() {
    if (db_ != nullptr) {
        sqlite3_close(db_);
        db_ = nullptr;
    }
}

Result<uint64_t> Repository::insert(TaskRecord record) {
    Transaction transaction(db_);
    auto begun = transaction.begin();
    if (!begun) {
        return begun.error();
    }
    Statement insert(db_,
                     "INSERT INTO tasks (url, final_path, part_path, state, protocol, "
                     "torrent_path, total_size, etag, last_modified, generation, priority, "
                     "speed_limit, expected_sha256, error_code, created_at, updated_at) "
                     "VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)");
    if (!insert.ok()) {
        return make_error(ErrorCode::Io, "sqlite: " + insert.error());
    }
    bind_task_fields(insert, record, false);
    if (insert.step() != SQLITE_DONE) {
        return make_error(ErrorCode::Conflict,
                          "cannot persist task: " + std::string(sqlite3_errmsg(db_)));
    }
    record.id = static_cast<uint64_t>(sqlite3_last_insert_rowid(db_));
    auto committed = transaction.commit();
    if (!committed) {
        return committed.error();
    }
    return record.id;
}

Result<void> Repository::save(const TaskRecord &record) {
    Transaction transaction(db_);
    auto begun = transaction.begin();
    if (!begun) {
        return begun.error();
    }
    Statement upsert(
        db_,
        "INSERT INTO tasks (id, url, final_path, part_path, state, protocol, torrent_path, "
        "total_size, etag, last_modified, generation, priority, speed_limit, "
        "expected_sha256, error_code, created_at, updated_at) "
        "VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?) "
        "ON CONFLICT(id) DO UPDATE SET url=excluded.url, final_path=excluded.final_path, "
        "part_path=excluded.part_path, state=excluded.state, protocol=excluded.protocol, "
        "torrent_path=excluded.torrent_path, total_size=excluded.total_size, "
        "etag=excluded.etag, last_modified=excluded.last_modified, "
        "generation=excluded.generation, priority=excluded.priority, "
        "speed_limit=excluded.speed_limit, expected_sha256=excluded.expected_sha256, "
        "error_code=excluded.error_code, updated_at=excluded.updated_at");
    if (!upsert.ok()) {
        return make_error(ErrorCode::Io, "sqlite: " + upsert.error());
    }
    bind_task_fields(upsert, record, true);
    if (upsert.step() != SQLITE_DONE) {
        return make_error(ErrorCode::Io,
                          "cannot save task: " + std::string(sqlite3_errmsg(db_)));
    }

    auto segments = save_segments(db_, record);
    if (!segments) {
        return segments.error();
    }
    return transaction.commit();
}

Result<std::vector<TaskRecord>> Repository::load_recoverable() {
    Statement stmt(
        db_,
        "SELECT id, url, final_path, part_path, state, protocol, torrent_path, total_size, "
        "etag, last_modified, generation, priority, speed_limit, expected_sha256, "
        "error_code, created_at, updated_at FROM tasks "
        "WHERE state NOT IN ('COMPLETED','CANCELED','FAILED') ORDER BY id");
    if (!stmt.ok()) {
        return make_error(ErrorCode::Io, "sqlite: " + stmt.error());
    }
    std::vector<TaskRecord> records;
    while (true) {
        int step = stmt.step();
        if (step == SQLITE_DONE) {
            break;
        }
        if (step != SQLITE_ROW) {
            return make_error(ErrorCode::Io, "sqlite: failed to read tasks");
        }
        TaskRecord record;
        record.id = static_cast<uint64_t>(stmt.column_int64(0));
        record.url = stmt.column_text(1);
        record.final_path = stmt.column_text(2);
        record.part_path = stmt.column_text(3);
        record.state = stmt.column_text(4);
        record.protocol = stmt.column_text(5);
        record.torrent_path = stmt.column_text(6);
        if (stmt.column_type(7) != SQLITE_NULL) {
            record.total_size = static_cast<uint64_t>(stmt.column_int64(7));
        }
        record.etag = stmt.column_text(8);
        record.last_modified = stmt.column_text(9);
        record.generation = static_cast<int>(stmt.column_int64(10));
        record.priority = static_cast<int>(stmt.column_int64(11));
        record.speed_limit = static_cast<uint64_t>(stmt.column_int64(12));
        record.expected_sha256 = stmt.column_text(13);
        record.error_code = stmt.column_text(14);
        record.created_at = stmt.column_int64(15);
        record.updated_at = stmt.column_int64(16);

        Statement segments(
            db_,
            "SELECT segment_id, begin_offset, end_offset, durable_next, attempts "
            "FROM segments WHERE task_id = ? AND generation = ? ORDER BY segment_id");
        if (!segments.ok()) {
            return make_error(ErrorCode::Io, "sqlite: " + segments.error());
        }
        segments.bind_int64(1, static_cast<int64_t>(record.id));
        segments.bind_int64(2, record.generation);
        while (true) {
            int segment_step = segments.step();
            if (segment_step == SQLITE_DONE) {
                break;
            }
            if (segment_step != SQLITE_ROW) {
                return make_error(ErrorCode::Io, "sqlite: failed to read segments");
            }
            SegmentRecord segment;
            segment.index = static_cast<uint64_t>(segments.column_int64(0));
            segment.begin = static_cast<uint64_t>(segments.column_int64(1));
            segment.end = static_cast<uint64_t>(segments.column_int64(2));
            segment.durable_next = static_cast<uint64_t>(segments.column_int64(3));
            segment.attempts = static_cast<uint32_t>(segments.column_int64(4));
            record.segments.push_back(segment);
        }
        records.push_back(std::move(record));
    }
    return records;
}

Result<void> Repository::erase(uint64_t id) {
    Transaction transaction(db_);
    auto begun = transaction.begin();
    if (!begun) {
        return begun.error();
    }
    Statement del(db_, "DELETE FROM tasks WHERE id = ?");
    if (!del.ok()) {
        return make_error(ErrorCode::Io, "sqlite: " + del.error());
    }
    del.bind_int64(1, static_cast<int64_t>(id));
    if (del.step() != SQLITE_DONE) {
        return make_error(ErrorCode::Io, "sqlite: cannot delete task");
    }
    return transaction.commit();
}

} // namespace cpdm
