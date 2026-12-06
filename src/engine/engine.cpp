#include "engine/engine.hpp"

#include "bandwidth/token_bucket.hpp"
#include "common/log.hpp"
#include "common/protocol.hpp"
#include "common/time.hpp"
#include "common/uri.hpp"
#include "engine/task_state.hpp"
#include "persistence/repository.hpp"
#include "retry/retry_policy.hpp"
#include "segment/planner.hpp"
#include "storage/disk_writer.hpp"
#include "storage/writer_pool.hpp"
#include "transport/bittorrent/session.hpp"
#include "transport/bittorrent/torrent_meta.hpp"
#include "transport/http/transport.hpp"

#include <curl/curl.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <exception>
#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace cpdm {
namespace {

using TaskClock = SteadyClock;
using TimePoint = TaskClock::time_point;

constexpr uint64_t kRateResumeChunk = 16u * 1024u;

struct SegmentState {
    uint64_t index = 0;
    uint64_t begin = 0;
    uint64_t end = 0;
    uint64_t durable_next = 0;
    uint64_t written_next = 0;
    uint64_t received_next = 0;
    uint32_t attempts = 0;
    bool active = false;

    bool complete() const { return written_next >= end; }
};

struct Transfer;

struct Task {
    uint64_t id = 0;
    TaskSpec spec;
    Protocol protocol = Protocol::Http;
    std::string torrent_path;
    TaskState state = TaskState::Queued;
    uint64_t total_size = 0;
    bool size_known = false;
    bool range_supported = false;
    bool unknown_length = false;
    bool has_part_file = false;
    std::string etag;
    std::string last_modified;
    int generation = 1;
    std::vector<SegmentState> segments;
    std::vector<std::unique_ptr<Transfer>> transfers;
    std::shared_ptr<bt::TorrentSession> bt_session;
    std::shared_ptr<DiskWriter> writer;
    std::filesystem::path part_path;
    std::filesystem::path final_path;
    uint64_t received = 0;
    uint64_t stream_offset = 0;
    bool stream_done = false;
    uint32_t pending_writes = 0;
    bool allocate_in_flight = false;
    bool sync_in_flight = false;
    bool verify_in_flight = false;
    bool publish_in_flight = false;
    bool close_in_flight = false;
    bool restart_in_flight = false;
    bool verify_after_sync = false;
    bool pause_flush_done = false;
    bool cancel_flush_done = false;
    bool remove_after_close = false;
    bool cancel_remove = false;
    bool cancel_delete_final = false;
    std::vector<uint64_t> sync_snapshot;
    int retry_count = 0;
    TimePoint retry_at{};
    TimePoint last_checkpoint{};
    int priority = 0;
    uint64_t speed_limit = 0;
    std::string expected_sha;
    bool overwrite = false;
    std::string error_code;
    std::string error_message;
    std::string host;
    int64_t created_at = 0;
    int64_t updated_at = 0;
    double speed_bps = 0.0;
    uint64_t speed_sample_bytes = 0;
    TimePoint speed_sample_at{};
};

struct Transfer {
    struct Engine::Impl *owner = nullptr;
    uint64_t task_id = 0;
    int generation = 0;
    int segment_index = -1; // -1 = probe, >=0 = segment, -2 = single stream
    bool probe = false;
    CURL *easy = nullptr;
    http::ResponseMeta meta;
    bool headers_complete = false;
    bool invalid = false;
    std::string invalid_reason;
    bool server_ignored_range = false;
    bool paused = false;
    bool finished = false;
    uint64_t request_start = 0;
    uint64_t request_end = 0;
    uint64_t current_offset = 0;
    bool use_resume = false;
    std::string range;
    curl_slist *headers = nullptr;
    char errbuf[CURL_ERROR_SIZE]{};
};

struct DoneTransfer {
    uint64_t task_id = 0;
    int segment_index = -1;
    bool probe = false;
    bool headers_complete = false;
    bool invalid = false;
    bool server_ignored_range = false;
    std::string invalid_reason;
    uint64_t current_offset = 0;
    uint64_t request_end = 0;
    CURLcode code = CURLE_OK;
    curl_off_t content_length = -1;
    long response_code = 0;
    std::string error;
    http::ResponseMeta meta;
};

std::string path_to_utf8(const std::filesystem::path &path) {
    auto text = path.u8string();
    std::string out;
    out.reserve(text.size());
    for (char8_t character : text) {
        out.push_back(static_cast<char>(character));
    }
    return out;
}

std::string normalize_sha256(std::string value) {
    std::string out;
    out.reserve(value.size());
    for (unsigned char c : value) {
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            continue;
        }
        if (c >= 'A' && c <= 'F') {
            out.push_back(static_cast<char>(c - 'A' + 'a'));
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    return out;
}

bool valid_sha256(const std::string &value) {
    if (value.empty()) {
        return true;
    }
    if (value.size() != 64) {
        return false;
    }
    for (unsigned char c : value) {
        bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        if (!hex) {
            return false;
        }
    }
    return true;
}

Result<void> ensure_directory(const std::filesystem::path &directory) {
    std::error_code ec;
    std::filesystem::create_directories(directory, ec);
    if (ec) {
        return make_error(ErrorCode::Io,
                          "cannot create directory " + path_to_utf8(directory) + ": " +
                              ec.message());
    }
    return Result<void>();
}

bool starts_with_ci(std::string_view text, std::string_view prefix) {
    if (text.size() < prefix.size()) {
        return false;
    }
    for (size_t i = 0; i < prefix.size(); ++i) {
        char a = text[i];
        char b = prefix[i];
        if (a >= 'A' && a <= 'Z') {
            a = static_cast<char>(a - 'A' + 'a');
        }
        if (b >= 'A' && b <= 'Z') {
            b = static_cast<char>(b - 'A' + 'a');
        }
        if (a != b) {
            return false;
        }
    }
    return true;
}

Protocol detect_protocol(const TaskSpec &spec) {
    if (!spec.torrent_path.empty()) {
        return Protocol::BitTorrent;
    }
    if (starts_with_ci(spec.url, "magnet:") ||
        starts_with_ci(spec.url, "file://") && has_torrent_suffix(spec.url) ||
        (spec.url.find("://") == std::string::npos && has_torrent_suffix(spec.url))) {
        return Protocol::BitTorrent;
    }
    if (starts_with_ci(spec.url, "ftp://") || starts_with_ci(spec.url, "ftps://")) {
        return Protocol::Ftp;
    }
    if (starts_with_ci(spec.url, "sftp://") || starts_with_ci(spec.url, "scp://")) {
        return Protocol::Sftp;
    }
    return Protocol::Http;
}

Result<std::string> resolve_torrent_path(const TaskSpec &spec) {
    if (!spec.torrent_path.empty()) {
        return spec.torrent_path;
    }
    if (starts_with_ci(spec.url, "magnet:")) {
        return make_error(ErrorCode::NotSupported,
                          "magnet links are not supported yet; provide a .torrent file");
    }
    std::string path = spec.url;
    if (starts_with_ci(path, "file://")) {
        path = percent_decode(std::string_view(path).substr(7));
#ifdef _WIN32
        if (path.size() > 2 && path[0] == '/' && path[2] == ':') {
            path.erase(0, 1);
        }
#endif
    }
    if (path.find("://") != std::string::npos) {
        return make_error(ErrorCode::InvalidArgument,
                          "torrent task requires a local .torrent file path");
    }
    return path;
}

} // namespace

std::filesystem::path default_data_directory() {
#ifdef _WIN32
    if (const char *local = std::getenv("LOCALAPPDATA"); local != nullptr && *local != '\0') {
        return std::filesystem::path(std::string(local)) / "cpdm";
    }
#else
    if (const char *xdg = std::getenv("XDG_DATA_HOME"); xdg != nullptr && *xdg != '\0') {
        return std::filesystem::path(std::string(xdg)) / "cpdm";
    }
    if (const char *home = std::getenv("HOME"); home != nullptr && *home != '\0') {
        return std::filesystem::path(std::string(home)) / ".local" / "share" / "cpdm";
    }
#endif
    return std::filesystem::current_path() / ".cpdm";
}

struct Engine::Impl {
    explicit Impl(EngineOptions opts) : options(std::move(opts)) {
        if (options.data_dir.empty()) {
            options.data_dir = default_data_directory();
        }
        if (options.default_output_dir.empty()) {
            options.default_output_dir = options.data_dir / "downloads";
        }
        if (options.max_active_tasks == 0) {
            options.max_active_tasks = 1;
        }
        if (options.max_requests_global == 0) {
            options.max_requests_global = 1;
        }
        if (options.max_requests_per_host == 0) {
            options.max_requests_per_host = 1;
        }
        if (options.max_segments_per_task == 0) {
            options.max_segments_per_task = 1;
        }
        try {
            auto dir = ensure_directory(options.data_dir);
            if (!dir) {
                throw std::runtime_error(dir.error().message);
            }
            auto out = ensure_directory(options.default_output_dir);
            if (!out) {
                throw std::runtime_error(out.error().message);
            }
            if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
                throw std::runtime_error("curl_global_init failed");
            }
            multi = curl_multi_init();
            if (multi == nullptr) {
                throw std::runtime_error("curl_multi_init failed");
            }
            auto repository_result = Repository::open(options.data_dir / "cpdm.db");
            if (!repository_result) {
                throw std::runtime_error(repository_result.error().message);
            }
            repository = std::move(repository_result.value());
            bandwidth = std::make_unique<BandwidthController>(options.global_limit_bps);
            writer_pool = std::make_unique<DiskWriterPool>(
                options.buffer_budget_bytes, [this](WriterResult result) {
                    on_writer_result(std::move(result));
                });
        } catch (...) {
            if (multi != nullptr) {
                curl_multi_cleanup(multi);
                multi = nullptr;
            }
            throw;
        }

        reactor_thread = std::thread([this] { reactor_main(); });
        std::unique_lock<std::mutex> lock(start_mutex);
        start_condition.wait(lock, [this] { return started.load(); });
        if (startup_error) {
            auto failure = startup_error;
            stop_impl();
            std::rethrow_exception(failure);
        }
    }

    ~Impl() { stop_impl(); }

    EngineOptions options;
    CURLM *multi = nullptr;
    std::thread reactor_thread;

    std::atomic<bool> stopping{false};
    std::atomic<bool> started{false};
    std::exception_ptr startup_error;

    std::mutex start_mutex;
    std::condition_variable start_condition;

    std::mutex command_mutex;
    std::deque<std::function<void()>> commands;

    std::map<uint64_t, std::shared_ptr<Task>> tasks;
    std::unique_ptr<Repository> repository;
    std::unique_ptr<DiskWriterPool> writer_pool;
    std::unique_ptr<BandwidthController> bandwidth;

    std::mutex result_mutex;
    std::vector<WriterResult> writer_results;
    std::vector<uint64_t> pending_erase;

    TimePoint last_speed_sample{};
    bool cleaned_up = false;

    template <class Fn>
    auto submit(Fn fn) -> std::invoke_result_t<Fn> {
        using R = std::invoke_result_t<Fn>;
        if (stopping.load()) {
            return R(make_error(ErrorCode::Internal, "engine is stopped"));
        }
        auto promise = std::make_shared<std::promise<R>>();
        auto future = promise->get_future();
        {
            std::lock_guard<std::mutex> lock(command_mutex);
            if (stopping.load()) {
                return R(make_error(ErrorCode::Internal, "engine is stopped"));
            }
            commands.push_back([fn = std::move(fn), promise]() mutable {
                try {
                    promise->set_value(fn());
                } catch (const std::exception &error) {
                    promise->set_value(
                        R(make_error(ErrorCode::Internal, error.what())));
                } catch (...) {
                    promise->set_value(R(make_error(ErrorCode::Internal, "unknown error")));
                }
            });
        }
        if (multi != nullptr) {
            curl_multi_wakeup(multi);
        }
        return future.get();
    }

    void stop_impl() {
        bool already = stopping.exchange(true);
        if (!already) {
            if (multi != nullptr) {
                curl_multi_wakeup(multi);
            }
            if (reactor_thread.joinable()) {
                reactor_thread.join();
            }
        } else if (reactor_thread.joinable()) {
            reactor_thread.join();
        }
        if (!cleaned_up) {
            if (repository) {
                repository.reset();
            }
            if (multi != nullptr) {
                curl_multi_cleanup(multi);
                multi = nullptr;
            }
            if (writer_pool) {
                writer_pool.reset();
            }
            curl_global_cleanup();
            cleaned_up = true;
        }
    }

    Task *find_task(uint64_t id) {
        auto it = tasks.find(id);
        return it == tasks.end() ? nullptr : it->second.get();
    }

    void post_event(std::function<void()> fn) {
        if (stopping.load()) {
            return;
        }
        {
            std::lock_guard<std::mutex> lock(command_mutex);
            if (stopping.load()) {
                return;
            }
            commands.push_back(std::move(fn));
        }
        if (multi != nullptr) {
            curl_multi_wakeup(multi);
        }
    }

    void on_writer_result(WriterResult result) {
        {
            std::lock_guard<std::mutex> lock(result_mutex);
            writer_results.push_back(std::move(result));
        }
        if (multi != nullptr) {
            curl_multi_wakeup(multi);
        }
    }

    void reactor_main() {
        try {
            load_recoverable();
        } catch (...) {
            startup_error = std::current_exception();
        }
        {
            std::lock_guard<std::mutex> lock(start_mutex);
            started.store(true);
        }
        start_condition.notify_all();
        if (startup_error) {
            return;
        }
        last_speed_sample = TaskClock::now();
        while (!stopping.load()) {
            process_commands();
            if (stopping.load()) {
                break;
            }
            int running = 0;
            curl_multi_perform(multi, &running);
            handle_messages();
            check_probes();
            drain_writer_results();
            process_pending_erases();
            resume_paused_transfers();
            pump();
            run_timers();
            process_pending_erases();
            if (stopping.load()) {
                break;
            }
            curl_multi_poll(multi, nullptr, 0, 50, nullptr);
        }
        shutdown_cleanup();
    }

    void process_commands() {
        std::deque<std::function<void()>> pending;
        {
            std::lock_guard<std::mutex> lock(command_mutex);
            pending.swap(commands);
        }
        for (auto &command : pending) {
            command();
        }
    }

    void shutdown_cleanup() {
        for (auto &[id, task] : tasks) {
            (void)id;
            if (task->bt_session) {
                task->bt_session->request_stop(true);
                task->bt_session->wait();
                task->bt_session.reset();
            }
        }
        for (auto &[id, task] : tasks) {
            (void)id;
            abort_all_transfers(*task);
        }
        if (writer_pool) {
            writer_pool->stop();
        }
        for (auto &[id, task] : tasks) {
            (void)id;
            if (task->writer) {
                task->writer->sync();
            }
            if (!is_terminal(task->state)) {
                if (task->state == TaskState::Finalizing) {
                    std::error_code ec;
                    task->state = std::filesystem::exists(task->final_path, ec)
                                      ? TaskState::Completed
                                      : TaskState::Paused;
                } else if (task->state == TaskState::Canceling) {
                    task->state = TaskState::Canceled;
                } else if (task->state != TaskState::Completed &&
                           task->state != TaskState::Canceled &&
                           task->state != TaskState::Failed) {
                    task->state = TaskState::Paused;
                }
            }
            persist(*task);
            if (task->writer) {
                task->writer->close();
                task->writer.reset();
            }
        }
    }

    void persist(Task &task) {
        if (!repository) {
            return;
        }
        TaskRecord record;
        record.id = task.id;
        record.url = task.spec.url;
        record.final_path = path_to_utf8(task.final_path);
        record.part_path = path_to_utf8(task.part_path);
        record.state = to_string(task.state);
        record.protocol = protocol_name(task.protocol);
        record.torrent_path = task.torrent_path;
        if (task.size_known) {
            record.total_size = task.total_size;
        }
        record.etag = task.etag;
        record.last_modified = task.last_modified;
        record.generation = task.generation;
        record.priority = task.priority;
        record.speed_limit = task.speed_limit;
        record.expected_sha256 = task.expected_sha;
        if (!task.error_code.empty()) {
            record.error_code = task.error_message.empty()
                                    ? task.error_code
                                    : task.error_code + ": " + task.error_message;
        }
        task.updated_at = unix_time_ms();
        record.created_at = task.created_at;
        record.updated_at = task.updated_at;
        for (const auto &segment : task.segments) {
            SegmentRecord row;
            row.index = segment.index;
            row.begin = segment.begin;
            row.end = segment.end;
            row.durable_next = segment.durable_next;
            row.attempts = segment.attempts;
            record.segments.push_back(row);
        }
        auto result = repository->save(record);
        if (!result) {
            spdlog::error("failed to persist task {}: {}", task.id, result.error().message);
        }
    }

    void load_recoverable() {
        auto loaded = repository->load_recoverable();
        if (!loaded) {
            throw std::runtime_error(loaded.error().message);
        }
        for (auto &record : loaded.value()) {
            Protocol protocol = protocol_from_name(record.protocol);
            std::optional<ParsedUrl> parsed;
            if (protocol != Protocol::BitTorrent) {
                auto parsed_result = parse_url(record.url);
                if (!parsed_result) {
                    spdlog::warn("skipping task {} with invalid URL: {}", record.id,
                                 parsed_result.error().message);
                    continue;
                }
                parsed = parsed_result.value();
            }
            auto task = std::make_shared<Task>();
            task->id = record.id;
            task->spec.url = record.url;
            task->final_path = std::filesystem::path(record.final_path);
            task->part_path = std::filesystem::path(record.part_path);
            task->spec.output_dir = task->final_path.parent_path();
            task->spec.filename = path_to_utf8(task->final_path.filename());
            task->protocol = protocol;
            task->torrent_path = record.torrent_path;
            task->spec.torrent_path = record.torrent_path;
            task->total_size = record.total_size.value_or(0);
            task->size_known = record.total_size.has_value();
            task->unknown_length = !task->size_known;
            task->etag = record.etag;
            task->last_modified = record.last_modified;
            task->generation = std::max(record.generation, 1);
            task->priority = record.priority;
            task->speed_limit = record.speed_limit;
            task->expected_sha = record.expected_sha256;
            task->created_at = record.created_at;
            task->updated_at = record.updated_at;
            task->host = task->protocol == Protocol::BitTorrent
                             ? std::string("bittorrent")
                             : parsed->host;
            task->retry_count = 0;
            task->speed_sample_at = TaskClock::now();
            task->last_checkpoint = TaskClock::now();
            for (const auto &row : record.segments) {
                SegmentState segment;
                segment.index = row.index;
                segment.begin = row.begin;
                segment.end = row.end;
                segment.durable_next = std::min(row.durable_next, row.end);
                segment.written_next = segment.durable_next;
                segment.received_next = segment.durable_next;
                segment.attempts = row.attempts;
                task->segments.push_back(segment);
            }
            task->range_supported = !task->segments.empty();
            std::error_code ec;
            task->has_part_file = std::filesystem::exists(task->part_path, ec);
            if (!task->has_part_file) {
                if (task->protocol == Protocol::BitTorrent) {
                    for (auto &segment : task->segments) {
                        segment.durable_next = segment.begin;
                        segment.written_next = segment.begin;
                        segment.received_next = segment.begin;
                    }
                } else {
                    task->segments.clear();
                    task->range_supported = false;
                }
            }
            if (record.state == "FINALIZING") {
                if (std::filesystem::exists(task->final_path, ec)) {
                    task->state = TaskState::Completed;
                    tasks[task->id] = task;
                    persist(*task);
                    continue;
                }
            }
            task->state = options.resume_on_start ? TaskState::Queued : TaskState::Paused;
            if (task->speed_limit > 0) {
                bandwidth->set_task_limit(task->id, task->speed_limit);
            }
            spdlog::info("recovered task {} ({}) in state {}", task->id, to_string(task->state),
                         record.state);
            tasks[task->id] = task;
            persist(*task);
        }
    }

    /* ---------------- command handlers ---------------- */

    Result<uint64_t> do_add(TaskSpec spec) {
        Protocol protocol = detect_protocol(spec);
        bt::TorrentMeta torrent_meta;
        std::string torrent_path;
        if (protocol == Protocol::BitTorrent) {
            auto resolved = resolve_torrent_path(spec);
            if (!resolved) {
                return resolved.error();
            }
            torrent_path = resolved.value();
            auto parsed_torrent = bt::parse_torrent_file(torrent_path);
            if (!parsed_torrent) {
                return parsed_torrent.error();
            }
            torrent_meta = std::move(parsed_torrent.value());
        }

        Result<ParsedUrl> parsed = make_error(ErrorCode::InvalidArgument, "unused");
        if (protocol != Protocol::BitTorrent) {
            parsed = parse_url(spec.url);
            if (!parsed) {
                return parsed.error();
            }
            if (!valid_sha256(normalize_sha256(spec.expected_sha256))) {
                return make_error(ErrorCode::InvalidArgument,
                                  "expected SHA-256 must be 64 hexadecimal characters");
            }
        }

        std::filesystem::path output =
            spec.output_dir.empty() ? options.default_output_dir : spec.output_dir;
        auto dir = ensure_directory(output);
        if (!dir) {
            return dir.error();
        }
        std::string name;
        if (protocol == Protocol::BitTorrent) {
            name = torrent_meta.name;
        } else {
            name = spec.filename.empty() ? filename_from_url(spec.url)
                                         : sanitize_filename(spec.filename);
            if (name.empty()) {
                name = filename_from_url(spec.url);
            }
        }
        std::filesystem::path final_path = output / name;
        std::filesystem::path part_path = final_path;
        part_path += ".part";

        std::error_code ec;
        if (!spec.overwrite && std::filesystem::exists(final_path, ec)) {
            return make_error(ErrorCode::Conflict,
                              "target file already exists: " + path_to_utf8(final_path));
        }
        if (ec) {
            return make_error(ErrorCode::Io, "cannot inspect target path: " + ec.message());
        }

        int64_t now = unix_time_ms();
        TaskRecord record;
        record.url = protocol == Protocol::BitTorrent ? torrent_path : spec.url;
        record.final_path = path_to_utf8(final_path);
        record.part_path = path_to_utf8(part_path);
        record.state = to_string(TaskState::Queued);
        record.protocol = protocol_name(protocol);
        if (protocol == Protocol::BitTorrent) {
            record.torrent_path = torrent_path;
            record.total_size = torrent_meta.total_size;
        }
        record.generation = 1;
        record.priority = spec.priority;
        record.speed_limit = spec.speed_limit_bps;
        record.expected_sha256 = normalize_sha256(spec.expected_sha256);
        record.created_at = now;
        record.updated_at = now;
        auto inserted = repository->insert(record);
        if (!inserted) {
            return make_error(inserted.error().code == static_cast<int>(ErrorCode::Conflict)
                                  ? ErrorCode::Conflict
                                  : ErrorCode::Io,
                              inserted.error().message);
        }
        auto task = std::make_shared<Task>();
        task->id = inserted.value();
        task->spec = std::move(spec);
        task->spec.filename = name;
        task->spec.output_dir = output;
        if (protocol == Protocol::BitTorrent) {
            task->spec.url = torrent_path;
            task->spec.torrent_path = torrent_path;
            task->torrent_path = torrent_path;
            task->protocol = Protocol::BitTorrent;
            task->total_size = torrent_meta.total_size;
            task->size_known = true;
            task->range_supported = true;
            task->host = "bittorrent";
            for (size_t index = 0; index < torrent_meta.piece_count(); ++index) {
                SegmentState piece;
                piece.index = index;
                piece.begin = static_cast<uint64_t>(index) * torrent_meta.piece_length;
                piece.end = piece.begin + torrent_meta.piece_size(index);
                piece.durable_next = piece.begin;
                piece.written_next = piece.begin;
                piece.received_next = piece.begin;
                task->segments.push_back(piece);
            }
        } else {
            task->protocol = protocol;
            task->host = parsed.value().host;
        }
        task->overwrite = task->spec.overwrite;
        task->expected_sha = record.expected_sha256;
        task->priority = record.priority;
        task->speed_limit = record.speed_limit;
        task->part_path = part_path;
        task->final_path = final_path;
        task->created_at = now;
        task->updated_at = now;
        task->speed_sample_at = TaskClock::now();
        task->last_checkpoint = TaskClock::now();
        if (task->speed_limit > 0) {
            bandwidth->set_task_limit(task->id, task->speed_limit);
        }
        tasks[task->id] = task;
        if (protocol == Protocol::BitTorrent) {
            persist(*task);
        }
        spdlog::info("queued {} task {} -> {}", protocol_name(protocol), task->id,
                     path_to_utf8(final_path));
        return task->id;
    }

    Result<void> do_pause(uint64_t id) {
        Task *task = find_task(id);
        if (task == nullptr) {
            return make_error(ErrorCode::NotFound, "task " + std::to_string(id) + " not found");
        }
        if (task->state == TaskState::Paused || task->state == TaskState::Pausing) {
            return Result<void>();
        }
        if (is_terminal(task->state) || task->state == TaskState::Finalizing ||
            task->state == TaskState::Verifying) {
            return make_error(ErrorCode::Conflict,
                              "task cannot be paused in state " + std::string(to_string(task->state)));
        }
        if (task->state == TaskState::Canceling) {
            return make_error(ErrorCode::Conflict, "task is being canceled");
        }
        if (task->protocol == Protocol::BitTorrent) {
            task->state = TaskState::Pausing;
            task->updated_at = unix_time_ms();
            persist(*task);
            if (task->bt_session) {
                task->bt_session->request_stop(true);
            } else {
                task->state = TaskState::Paused;
                persist(*task);
            }
            return Result<void>();
        }
        task->state = TaskState::Pausing;
        task->pause_flush_done = false;
        task->updated_at = unix_time_ms();
        abort_all_transfers(*task);
        advance_pausing(*task);
        persist(*task);
        return Result<void>();
    }

    Result<void> do_resume(uint64_t id) {
        Task *task = find_task(id);
        if (task == nullptr) {
            return make_error(ErrorCode::NotFound, "task " + std::to_string(id) + " not found");
        }
        switch (task->state) {
        case TaskState::Queued:
        case TaskState::Probing:
        case TaskState::Allocating:
        case TaskState::Running:
        case TaskState::RetryWait:
        case TaskState::Pausing:
            return Result<void>();
        case TaskState::Paused:
        case TaskState::Failed:
            task->state = TaskState::Queued;
            task->pause_flush_done = false;
            task->cancel_flush_done = false;
            task->error_code.clear();
            task->error_message.clear();
            task->retry_count = 0;
            task->updated_at = unix_time_ms();
            persist(*task);
            return Result<void>();
        default:
            return make_error(ErrorCode::Conflict,
                              "task cannot be resumed in state " +
                                  std::string(to_string(task->state)));
        }
    }

    void cancel_task(Task &task) {
        task.state = TaskState::Canceling;
        task.cancel_flush_done = false;
        task.updated_at = unix_time_ms();
        if (task.protocol == Protocol::BitTorrent) {
            persist(task);
            if (task.bt_session) {
                task.bt_session->request_stop(false);
            } else {
                task.state = TaskState::Canceled;
                persist(task);
                if (task.remove_after_close) {
                    schedule_erase(task.id);
                }
            }
            return;
        }
        abort_all_transfers(task);
        advance_canceling(task);
        persist(task);
    }

    Result<void> do_cancel(uint64_t id) {
        Task *task = find_task(id);
        if (task == nullptr) {
            return make_error(ErrorCode::NotFound, "task " + std::to_string(id) + " not found");
        }
        if (task->state == TaskState::Canceled || task->state == TaskState::Canceling) {
            return Result<void>();
        }
        if (task->state == TaskState::Completed) {
            return make_error(ErrorCode::Conflict, "task already completed");
        }
        if (task->state == TaskState::Finalizing) {
            return make_error(ErrorCode::Conflict,
                              "task is inside the publish critical section");
        }
        cancel_task(*task);
        return Result<void>();
    }

    void erase_task(const std::shared_ptr<Task> &task) {
        if (repository) {
            auto result = repository->erase(task->id);
            if (!result) {
                spdlog::error("failed to erase task {}: {}", task->id, result.error().message);
            }
        }
        if (task->cancel_delete_final) {
            std::error_code ec;
            std::filesystem::remove(task->final_path, ec);
        }
        std::error_code part_ec;
        if (task->protocol == Protocol::BitTorrent) {
            std::filesystem::remove_all(task->part_path, part_ec);
        } else {
            std::filesystem::remove(task->part_path, part_ec);
        }
        if (bandwidth) {
            bandwidth->remove_task(task->id);
        }
        tasks.erase(task->id);
    }

    Result<void> do_remove(uint64_t id, bool delete_files) {
        auto it = tasks.find(id);
        if (it == tasks.end()) {
            return make_error(ErrorCode::NotFound, "task " + std::to_string(id) + " not found");
        }
        auto task = it->second;
        task->cancel_remove = true;
        task->cancel_delete_final = delete_files;
        task->remove_after_close = true;
        if (!is_terminal(task->state)) {
            if (task->state == TaskState::Finalizing) {
                return make_error(ErrorCode::Conflict,
                                  "task is inside the publish critical section");
            }
            cancel_task(*task);
            return Result<void>();
        }
        if (task->writer) {
            if (!task->close_in_flight) {
                WriterJob job;
                job.kind = WriterJob::Kind::Close;
                job.writer = task->writer;
                job.task_id = task->id;
                job.generation = task->generation;
                job.remove_part = true;
                task->close_in_flight = true;
                if (!writer_pool->submit(std::move(job))) {
                    task->close_in_flight = false;
                    return make_error(ErrorCode::Internal,
                                      "writer queue rejected close job");
                }
            }
            return Result<void>();
        }
        erase_task(task);
        return Result<void>();
    }

    Result<nlohmann::json> do_snapshot(uint64_t id) {
        Task *task = find_task(id);
        if (task == nullptr) {
            return make_error(ErrorCode::NotFound, "task " + std::to_string(id) + " not found");
        }
        return snapshot_json(*task);
    }

    Result<nlohmann::json> do_list(std::optional<std::string> state, size_t limit) {
        std::optional<TaskState> filter;
        if (state.has_value() && !state->empty() && *state != "all") {
            filter = parse_state(*state);
            if (!filter.has_value()) {
                return make_error(ErrorCode::InvalidArgument, "unknown task state");
            }
        }
        nlohmann::json items = nlohmann::json::array();
        size_t count = 0;
        for (const auto &[task_id, task] : tasks) {
            (void)task_id;
            if (filter.has_value() && task->state != *filter) {
                continue;
            }
            if (limit != 0 && count >= limit) {
                break;
            }
            items.push_back(snapshot_json(*task));
            ++count;
        }
        nlohmann::json result;
        result["items"] = std::move(items);
        result["count"] = count;
        return result;
    }

    Result<nlohmann::json> do_stats() {
        nlohmann::json by_state = nlohmann::json::object();
        double speed = 0.0;
        size_t active = 0;
        for (const auto &[task_id, task] : tasks) {
            (void)task_id;
            const char *state = to_string(task->state);
            by_state[state] = by_state.value(state, 0) + 1;
            if (is_active(task->state)) {
                ++active;
            }
            speed += task->speed_bps;
        }
        nlohmann::json result;
        result["tasks"] = tasks.size();
        result["activeTasks"] = active;
        result["speedBps"] = speed;
        result["globalLimitBps"] = options.global_limit_bps;
        result["byState"] = std::move(by_state);
        return result;
    }

    Result<void> do_set_task_options(uint64_t id, const nlohmann::json &json) {
        Task *task = find_task(id);
        if (task == nullptr) {
            return make_error(ErrorCode::NotFound, "task " + std::to_string(id) + " not found");
        }
        if (json.contains("speedLimitBps") && json["speedLimitBps"].is_number()) {
            task->speed_limit = static_cast<uint64_t>(json["speedLimitBps"].get<double>());
            bandwidth->set_task_limit(task->id, task->speed_limit);
        }
        if (json.contains("priority") && json["priority"].is_number()) {
            task->priority = static_cast<int>(json["priority"].get<double>());
        }
        if (json.contains("maxSegments") && json["maxSegments"].is_number()) {
            task->spec.max_segments = static_cast<uint32_t>(json["maxSegments"].get<double>());
        }
        task->updated_at = unix_time_ms();
        persist(*task);
        return Result<void>();
    }

    Result<void> do_set_global_options(const nlohmann::json &json) {
        if (json.contains("globalLimitBps") && json["globalLimitBps"].is_number()) {
            options.global_limit_bps =
                static_cast<uint64_t>(json["globalLimitBps"].get<double>());
            bandwidth->set_global_limit(options.global_limit_bps);
        }
        return Result<void>();
    }

    /* ---------------- scheduling ---------------- */

    void pump() {
        int active_tasks = 0;
        int global_requests = 0;
        std::map<std::string, int> per_host;
        for (const auto &[id, task] : tasks) {
            (void)id;
            if (task->state == TaskState::Probing ||
                task->state == TaskState::Allocating ||
                task->state == TaskState::Running ||
                task->state == TaskState::Pausing) {
                ++active_tasks;
            }
            for (const auto &transfer : task->transfers) {
                if (transfer->easy != nullptr && !transfer->finished) {
                    ++global_requests;
                    ++per_host[task->host];
                }
            }
        }

        std::vector<std::shared_ptr<Task>> queued;
        for (const auto &[id, task] : tasks) {
            (void)id;
            if (task->state == TaskState::Queued && !task->restart_in_flight) {
                queued.push_back(task);
            }
        }
        std::sort(queued.begin(), queued.end(), [](const auto &a, const auto &b) {
            if (a->priority != b->priority) {
                return a->priority > b->priority;
            }
            return a->id < b->id;
        });

        for (const auto &task : queued) {
            if (active_tasks >= static_cast<int>(options.max_active_tasks) ||
                global_requests >= static_cast<int>(options.max_requests_global)) {
                break;
            }
            if (per_host[task->host] >= static_cast<int>(options.max_requests_per_host)) {
                continue;
            }
            start_task(*task);
            if (task->state == TaskState::Probing) {
                ++active_tasks;
                ++global_requests;
                ++per_host[task->host];
            }
        }

        for (const auto &[id, task] : tasks) {
            (void)id;
            if (task->state == TaskState::Running &&
                task->protocol != Protocol::BitTorrent && task->range_supported &&
                !task->segments.empty()) {
                pump_segments(*task, global_requests, per_host);
            }
        }
    }

    void pump_segments(Task &task, int &global_requests, std::map<std::string, int> &per_host) {
        for (size_t index = 0; index < task.segments.size(); ++index) {
            auto &segment = task.segments[index];
            if (segment.active || segment.complete()) {
                continue;
            }
            if (global_requests >= static_cast<int>(options.max_requests_global)) {
                return;
            }
            if (per_host[task.host] >= static_cast<int>(options.max_requests_per_host)) {
                return;
            }
            start_segment(task, index);
            ++global_requests;
            ++per_host[task.host];
        }
    }

    void start_task(Task &task) {
        if (task.state != TaskState::Queued) {
            return;
        }
        task.state = TaskState::Probing;
        task.updated_at = unix_time_ms();
        task.error_code.clear();
        task.error_message.clear();
        persist(task);
        if (task.protocol == Protocol::BitTorrent) {
            start_bittorrent(task);
            return;
        }
        start_probe(task);
    }

    void start_probe(Task &task) {
        auto transfer = std::make_unique<Transfer>();
        transfer->owner = this;
        transfer->task_id = task.id;
        transfer->generation = task.generation;
        transfer->probe = true;
        transfer->segment_index = -1;
        transfer->request_start = 0;
        transfer->request_end = 1;
        if (task.protocol == Protocol::Http) {
            transfer->range = "0-0";
        }
        Transfer *raw = transfer.get();
        task.transfers.push_back(std::move(transfer));
        if (!start_easy(task, *raw)) {
            fail_task(task, "INTERNAL", "cannot create probe request");
        }
    }

    void start_segment(Task &task, size_t index) {
        auto &segment = task.segments[index];
        uint64_t start = std::min(segment.durable_next, segment.end);
        if (start >= segment.end) {
            segment.written_next = segment.end;
            segment.received_next = segment.end;
            segment.active = false;
            return;
        }
        segment.written_next = start;
        segment.received_next = start;
        segment.active = true;
        ++segment.attempts;

        auto transfer = std::make_unique<Transfer>();
        transfer->owner = this;
        transfer->task_id = task.id;
        transfer->generation = task.generation;
        transfer->probe = false;
        transfer->segment_index = static_cast<int>(index);
        transfer->request_start = start;
        transfer->request_end = segment.end;
        transfer->current_offset = start;
        if (task.protocol == Protocol::Http) {
            transfer->range = http::make_range_header(start, segment.end);
            std::string validator =
                http::is_strong_etag(task.etag) ? task.etag : task.last_modified;
            if (!validator.empty()) {
                std::string header = "If-Range: " + validator;
                transfer->headers = curl_slist_append(transfer->headers, header.c_str());
            }
        } else {
            transfer->use_resume = start > 0;
        }

        Transfer *raw = transfer.get();
        task.transfers.push_back(std::move(transfer));
        if (!start_easy(task, *raw)) {
            fail_task(task, "INTERNAL", "cannot create segment request");
        }
    }

    void start_stream(Task &task) {
        auto transfer = std::make_unique<Transfer>();
        transfer->owner = this;
        transfer->task_id = task.id;
        transfer->generation = task.generation;
        transfer->segment_index = -2;
        transfer->request_start = 0;
        transfer->request_end = task.size_known ? task.total_size : 0;
        transfer->current_offset = task.stream_offset;
        transfer->use_resume = task.protocol != Protocol::Http && task.stream_offset > 0;
        Transfer *raw = transfer.get();
        task.transfers.push_back(std::move(transfer));
        if (!start_easy(task, *raw)) {
            fail_task(task, "INTERNAL", "cannot create streaming request");
        }
    }

    bool start_easy(Task &task, Transfer &transfer) {
        CURL *easy = curl_easy_init();
        if (easy == nullptr) {
            return false;
        }
        transfer.easy = easy;
        transfer.errbuf[0] = '\0';
        curl_easy_setopt(easy, CURLOPT_URL, task.spec.url.c_str());
        curl_easy_setopt(easy, CURLOPT_PRIVATE, &transfer);
        curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION, &Impl::write_callback);
        curl_easy_setopt(easy, CURLOPT_WRITEDATA, &transfer);
        curl_easy_setopt(easy, CURLOPT_HEADERFUNCTION, &Impl::header_callback);
        curl_easy_setopt(easy, CURLOPT_HEADERDATA, &transfer);
        curl_easy_setopt(easy, CURLOPT_ERRORBUFFER, transfer.errbuf);
        curl_easy_setopt(easy, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(easy, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(easy, CURLOPT_MAXREDIRS, 10L);
        curl_easy_setopt(easy, CURLOPT_CONNECTTIMEOUT_MS, 10000L);
        if (task.protocol == Protocol::Http) {
            curl_easy_setopt(easy, CURLOPT_ACCEPT_ENCODING, "identity");
        }
        curl_easy_setopt(easy, CURLOPT_USERAGENT, "cpdm/0.1.0");
        curl_easy_setopt(easy, CURLOPT_NOPROGRESS, 1L);
        curl_easy_setopt(easy, CURLOPT_TCP_KEEPALIVE, 1L);
#if LIBCURL_VERSION_NUM >= 0x073600
        curl_easy_setopt(easy, CURLOPT_SUPPRESS_CONNECT_HEADERS, 1L);
#endif
        const char *allowed_protocols = "http,https";
        long allowed_mask = static_cast<long>(CURLPROTO_HTTP | CURLPROTO_HTTPS);
        if (task.protocol == Protocol::Ftp) {
            allowed_protocols = "ftp,ftps";
            allowed_mask = static_cast<long>(CURLPROTO_FTP | CURLPROTO_FTPS);
        } else if (task.protocol == Protocol::Sftp) {
            allowed_protocols = "sftp";
            allowed_mask = static_cast<long>(CURLPROTO_SFTP);
        }
#if LIBCURL_VERSION_NUM >= 0x075500
        curl_easy_setopt(easy, CURLOPT_PROTOCOLS_STR, allowed_protocols);
        curl_easy_setopt(easy, CURLOPT_REDIR_PROTOCOLS_STR, allowed_protocols);
#else
        curl_easy_setopt(easy, CURLOPT_PROTOCOLS, allowed_mask);
        curl_easy_setopt(easy, CURLOPT_REDIR_PROTOCOLS, allowed_mask);
#endif
        if (task.protocol == Protocol::Http) {
            if (!transfer.range.empty()) {
                curl_easy_setopt(easy, CURLOPT_RANGE, transfer.range.c_str());
            }
        } else {
            if (transfer.probe) {
                curl_easy_setopt(easy, CURLOPT_NOBODY, 1L);
            } else if (transfer.use_resume) {
                curl_easy_setopt(easy, CURLOPT_RESUME_FROM_LARGE,
                                 static_cast<curl_off_t>(transfer.current_offset));
            }
            if (task.protocol == Protocol::Sftp && !options.ssh_known_hosts.empty()) {
                curl_easy_setopt(easy, CURLOPT_SSH_KNOWNHOSTS,
                                 options.ssh_known_hosts.c_str());
            }
        }
        if (task.speed_limit > 0) {
            curl_easy_setopt(easy, CURLOPT_MAX_RECV_SPEED_LARGE,
                             static_cast<curl_off_t>(task.speed_limit));
        }
        if (!options.proxy_url.empty()) {
            curl_easy_setopt(easy, CURLOPT_PROXY, options.proxy_url.c_str());
            if (options.proxy_type == 1) {
                curl_easy_setopt(easy, CURLOPT_PROXYTYPE, static_cast<long>(CURLPROXY_SOCKS5));
            } else if (options.proxy_type == 2) {
                curl_easy_setopt(easy, CURLOPT_PROXYTYPE,
                                 static_cast<long>(CURLPROXY_SOCKS5_HOSTNAME));
            }
            if (!options.proxy_username.empty()) {
                curl_easy_setopt(easy, CURLOPT_PROXYUSERNAME, options.proxy_username.c_str());
                curl_easy_setopt(easy, CURLOPT_PROXYPASSWORD, options.proxy_password.c_str());
            }
        }
        if (transfer.headers != nullptr) {
            curl_easy_setopt(easy, CURLOPT_HTTPHEADER, transfer.headers);
        }
        CURLMcode added = curl_multi_add_handle(multi, easy);
        if (added != CURLM_OK) {
            curl_easy_cleanup(easy);
            transfer.easy = nullptr;
            return false;
        }
        return true;
    }

    void detach_transfer(Transfer &transfer) {
        if (transfer.easy != nullptr) {
            curl_multi_remove_handle(multi, transfer.easy);
            curl_easy_cleanup(transfer.easy);
            transfer.easy = nullptr;
        }
        if (transfer.headers != nullptr) {
            curl_slist_free_all(transfer.headers);
            transfer.headers = nullptr;
        }
        transfer.finished = true;
    }

    void abort_all_transfers(Task &task) {
        for (auto &transfer : task.transfers) {
            if (!transfer->finished) {
                detach_transfer(*transfer);
            }
        }
        task.transfers.clear();
        for (auto &segment : task.segments) {
            segment.active = false;
        }
    }

    /* ---------------- libcurl callbacks ---------------- */

    static size_t write_callback(char *ptr, size_t size, size_t nmemb, void *userdata) {
        auto *transfer = static_cast<Transfer *>(userdata);
        size_t count = size * nmemb;
        if (transfer->probe) {
            return count;
        }
        if (transfer->invalid) {
            return 0;
        }
        return transfer->owner->on_body(*transfer, ptr, count);
    }

    static size_t header_callback(char *buffer, size_t size, size_t nmemb, void *userdata) {
        auto *transfer = static_cast<Transfer *>(userdata);
        size_t count = size * nmemb;
        std::string_view line(buffer, count);
        if (line.rfind("HTTP/", 0) == 0) {
            int status = 0;
            transfer->meta.reset();
            if (http::parse_status_line(line, status)) {
                transfer->meta.status = status;
            }
            transfer->headers_complete = false;
        } else if (line == "\r\n" || line == "\n") {
            transfer->headers_complete = true;
            if (!transfer->probe) {
                transfer->owner->validate_headers(*transfer);
            }
        } else {
            http::parse_header_line(line, transfer->meta);
        }
        return count;
    }

    void validate_headers(Transfer &transfer) {
        if (transfer.invalid) {
            return;
        }
        Task *transfer_task = find_task(transfer.task_id);
        if (transfer_task == nullptr || transfer_task->protocol != Protocol::Http) {
            return;
        }
        if (transfer.meta.status >= 300 && transfer.meta.status < 400) {
            return;
        }
        if (transfer.segment_index == -2) {
            if (transfer.meta.status != 200) {
                transfer.invalid = true;
                transfer.invalid_reason = "unexpected HTTP status";
            }
            return;
        }
        if (transfer.meta.status == 200) {
            transfer.invalid = true;
            transfer.server_ignored_range = true;
            transfer.invalid_reason = "server ignored byte range";
            return;
        }
        if (transfer.meta.status != 206) {
            transfer.invalid = true;
            transfer.invalid_reason = "unexpected HTTP status";
            return;
        }
        if (!http::content_range_matches(transfer.meta, transfer.request_start,
                                         transfer.request_end)) {
            transfer.invalid = true;
            transfer.invalid_reason = "Content-Range does not match request";
            return;
        }
        Task *task = find_task(transfer.task_id);
        if (task == nullptr) {
            transfer.invalid = true;
            return;
        }
        if (transfer.meta.total_known && task->size_known &&
            transfer.meta.total != task->total_size) {
            transfer.invalid = true;
            transfer.invalid_reason = "resource length changed";
            return;
        }
        if (http::is_strong_etag(task->etag) && !transfer.meta.etag.empty() &&
            transfer.meta.etag != task->etag) {
            transfer.invalid = true;
            transfer.invalid_reason = "resource validator changed";
        }
    }

    size_t on_body(Transfer &transfer, const char *data, size_t length) {
        if (length == 0) {
            return 0;
        }
        Task *task = find_task(transfer.task_id);
        if (task == nullptr || task->writer == nullptr) {
            return 0;
        }
        uint64_t offset = 0;
        if (transfer.segment_index == -2) {
            offset = task->stream_offset;
            if (task->size_known && (offset > task->total_size ||
                                     length > task->total_size - offset)) {
                transfer.invalid = true;
                transfer.invalid_reason = "stream exceeds resource length";
                return 0;
            }
        } else {
            if (transfer.segment_index < 0 ||
                static_cast<size_t>(transfer.segment_index) >= task->segments.size()) {
                return 0;
            }
            auto &segment = task->segments[static_cast<size_t>(transfer.segment_index)];
            offset = transfer.current_offset;
            if (offset > segment.end || length > segment.end - offset) {
                transfer.invalid = true;
                transfer.invalid_reason = "segment overrun";
                return 0;
            }
        }

        if (!writer_pool->can_submit(length)) {
            transfer.paused = true;
            return CURL_WRITEFUNC_PAUSE;
        }
        if (!bandwidth->try_acquire(task->id, length, TaskClock::now())) {
            transfer.paused = true;
            return CURL_WRITEFUNC_PAUSE;
        }

        WriterJob job;
        job.kind = WriterJob::Kind::Write;
        job.writer = task->writer;
        job.task_id = task->id;
        job.generation = task->generation;
        job.segment_index = transfer.segment_index >= 0
                                ? static_cast<uint64_t>(transfer.segment_index)
                                : 0;
        job.offset = offset;
        job.data.assign(data, data + length);
        if (!writer_pool->submit(std::move(job))) {
            transfer.paused = true;
            return CURL_WRITEFUNC_PAUSE;
        }

        ++task->pending_writes;
        transfer.current_offset = offset + length;
        if (transfer.segment_index == -2) {
            task->stream_offset = offset + length;
        } else {
            task->segments[static_cast<size_t>(transfer.segment_index)].received_next =
                offset + length;
        }
        task->received += length;
        if (task->retry_count > 0) {
            task->retry_count = 0;
        }
        return length;
    }

    void handle_messages() {
        std::vector<DoneTransfer> completed;
        int remaining = 0;
        CURLMsg *message = nullptr;
        while ((message = curl_multi_info_read(multi, &remaining)) != nullptr) {
            if (message->msg != CURLMSG_DONE) {
                continue;
            }
            CURL *easy = message->easy_handle;
            Transfer *transfer = nullptr;
            curl_easy_getinfo(easy, CURLINFO_PRIVATE, &transfer);
            CURLcode code = message->data.result;
            if (transfer == nullptr) {
                curl_multi_remove_handle(multi, easy);
                curl_easy_cleanup(easy);
                continue;
            }
            curl_off_t content_length = -1;
            curl_easy_getinfo(easy, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &content_length);
            long response_code = 0;
            curl_easy_getinfo(easy, CURLINFO_RESPONSE_CODE, &response_code);
            DoneTransfer done;
            done.task_id = transfer->task_id;
            done.segment_index = transfer->segment_index;
            done.content_length = content_length;
            done.response_code = response_code;
            done.probe = transfer->probe;
            done.headers_complete = transfer->headers_complete;
            done.invalid = transfer->invalid;
            done.server_ignored_range = transfer->server_ignored_range;
            done.invalid_reason = transfer->invalid_reason;
            done.current_offset = transfer->current_offset;
            done.request_end = transfer->request_end;
            done.code = code;
            done.error = transfer->errbuf[0] != '\0' ? std::string(transfer->errbuf)
                                                      : std::string("transfer failed");
            done.meta = transfer->meta;
            detach_transfer(*transfer);
            completed.push_back(std::move(done));
        }
        for (const auto &done : completed) {
            on_transfer_done(done);
        }
    }

    void check_probes() {
        std::vector<uint64_t> ready;
        for (const auto &[id, task] : tasks) {
            for (const auto &transfer : task->transfers) {
                if (transfer->probe && transfer->headers_complete && !transfer->finished &&
                    transfer->easy != nullptr) {
                    int status = transfer->meta.status;
                    if (status >= 200 && status < 300) {
                        ready.push_back(id);
                        break;
                    }
                }
            }
        }
        for (uint64_t id : ready) {
            auto it = tasks.find(id);
            if (it == tasks.end()) {
                continue;
            }
            auto task = it->second;
            for (auto &transfer : task->transfers) {
                if (transfer->probe && transfer->headers_complete && !transfer->finished) {
                    http::ResponseMeta meta = transfer->meta;
                    detach_transfer(*transfer);
                    finalize_probe(*task, meta);
                    break;
                }
            }
        }
    }

    void on_transfer_done(const DoneTransfer &transfer) {
        auto it = tasks.find(transfer.task_id);
        if (it == tasks.end()) {
            return;
        }
        auto task = it->second;

        if (transfer.probe) {
            if (task->protocol != Protocol::Http) {
                finalize_simple_probe(*task, transfer.content_length, transfer.code,
                                      transfer.error);
                return;
            }
            if (transfer.headers_complete) {
                finalize_probe(*task, transfer.meta);
            } else {
                handle_failure(*task, transfer.meta.status, std::nullopt, transfer.code,
                               transfer.error);
            }
            return;
        }

        if (task->state != TaskState::Running) {
            return;
        }

        if (transfer.invalid) {
            if (transfer.meta.status >= 400) {
                handle_failure(*task, transfer.meta.status, std::nullopt, transfer.code,
                               transfer.invalid_reason);
            } else {
                begin_restart(*task, transfer.invalid_reason);
            }
            return;
        }
        if (transfer.code != CURLE_OK) {
            if (transfer.meta.status >= 400) {
                handle_failure(*task, transfer.meta.status, std::nullopt, transfer.code,
                               transfer.error);
            } else {
                handle_failure(*task, 0, std::nullopt, transfer.code, transfer.error);
            }
            return;
        }

        if (transfer.segment_index == -2) {
            task->stream_done = true;
            if (task->size_known && task->stream_offset != task->total_size) {
                handle_failure(*task, 0, std::nullopt, CURLE_PARTIAL_FILE,
                               "stream ended before expected length");
                return;
            }
            if (!task->size_known) {
                task->total_size = task->stream_offset;
                task->size_known = true;
                task->unknown_length = false;
            }
            maybe_finish_stream(*task);
            return;
        }

        if (transfer.segment_index < 0 ||
            static_cast<size_t>(transfer.segment_index) >= task->segments.size()) {
            return;
        }
        auto &segment = task->segments[static_cast<size_t>(transfer.segment_index)];
        segment.active = false;
        if (transfer.current_offset != transfer.request_end) {
            handle_failure(*task, 0, std::nullopt, CURLE_PARTIAL_FILE,
                           "segment ended before its range was complete");
            return;
        }
        segment.received_next = segment.end;
        if (task->pending_writes == 0) {
            bool all = true;
            for (const auto &item : task->segments) {
                if (item.written_next < item.end) {
                    all = false;
                    break;
                }
            }
            if (all) {
                begin_completion(*task);
            }
        }
    }

    void finalize_probe(Task &task, const http::ResponseMeta &meta) {
        int status = meta.status;
        spdlog::debug("probe task {}: status={} content_range={} valid={} begin={} "
                      "total_known={} total={}",
                      task.id, status, meta.has_content_range,
                      meta.content_range_valid, meta.range_begin, meta.total_known,
                      meta.total);
        if (status == 206 && meta.content_range_valid && meta.total_known &&
            meta.range_begin == 0) {
            uint64_t total = meta.total;
            if (task.has_part_file) {
                std::error_code ec;
                if (!std::filesystem::exists(task.part_path, ec)) {
                    task.has_part_file = false;
                }
            }
            if (task.has_part_file) {
                bool changed = false;
                if (!task.etag.empty() && !meta.etag.empty() && meta.etag != task.etag) {
                    changed = true;
                }
                if (!changed && !task.last_modified.empty() &&
                    !meta.last_modified.empty() &&
                    meta.last_modified != task.last_modified) {
                    changed = true;
                }
                if (!changed && task.size_known && task.total_size != total) {
                    changed = true;
                }
                if (!changed && task.segments.empty()) {
                    changed = true;
                }
                if (!changed && task.etag.empty() && task.last_modified.empty() &&
                    committed_bytes(task) > 0) {
                    changed = true; // no reliable validator: conservative restart
                }
                if (changed) {
                    begin_restart(task, "remote resource changed");
                    return;
                }
                task.total_size = total;
                task.size_known = true;
                task.unknown_length = false;
                task.range_supported = true;
                if (http::is_strong_etag(meta.etag)) {
                    task.etag = meta.etag;
                } else if (!meta.etag.empty()) {
                    task.etag.clear();
                }
                if (!meta.last_modified.empty()) {
                    task.last_modified = meta.last_modified;
                }
                for (auto &segment : task.segments) {
                    segment.written_next = segment.durable_next;
                    segment.received_next = segment.durable_next;
                    segment.active = false;
                }
                task.writer = std::make_shared<DiskWriter>(task.part_path);
                task.allocate_in_flight = true;
                task.state = TaskState::Allocating;
                task.updated_at = unix_time_ms();
                persist(task);
                WriterJob job;
                job.kind = WriterJob::Kind::OpenExisting;
                job.writer = task.writer;
                job.task_id = task.id;
                job.generation = task.generation;
                job.size = total;
                if (!writer_pool->submit(std::move(job))) {
                    task.allocate_in_flight = false;
                    fail_task(task, "INTERNAL", "writer queue rejected open job");
                }
                return;
            }

            task.total_size = total;
            task.size_known = true;
            task.unknown_length = false;
            task.range_supported = true;
            task.etag = http::is_strong_etag(meta.etag) ? meta.etag : std::string();
            task.last_modified = meta.last_modified;
            uint32_t requested = task.spec.max_segments > 0 ? task.spec.max_segments
                                                            : options.max_segments_per_task;
            auto plan = plan_segments(total, requested);
            if (!plan) {
                fail_task(task, "INVALID_PLAN", plan.error().message);
                return;
            }
            task.segments.clear();
            for (const auto &range : plan.value()) {
                SegmentState segment;
                segment.index = range.index;
                segment.begin = range.begin;
                segment.end = range.end;
                segment.durable_next = range.begin;
                segment.written_next = range.begin;
                segment.received_next = range.begin;
                task.segments.push_back(segment);
            }
            if (total == 0) {
                task.segments.clear();
            }
            begin_allocate(task, true);
            return;
        }

        if (status == 200 || (status == 206 && !meta.total_known)) {
            if (task.has_part_file) {
                begin_restart(task, "server no longer supports ranges");
                return;
            }
            task.range_supported = false;
            task.etag = http::is_strong_etag(meta.etag) ? meta.etag : std::string();
            task.last_modified = meta.last_modified;
            if (meta.has_content_length) {
                task.total_size = meta.content_length;
                task.size_known = true;
                task.unknown_length = false;
            } else {
                task.total_size = 0;
                task.size_known = false;
                task.unknown_length = true;
            }
            task.segments.clear();
            begin_allocate(task, true);
            return;
        }

        handle_failure(task, status, std::nullopt, CURLE_OK,
                       "probe returned HTTP " + std::to_string(status));
    }

    void finalize_simple_probe(Task &task, curl_off_t length, CURLcode code,
                               const std::string &error) {
        if (code != CURLE_OK) {
            handle_failure(task, 0, std::nullopt, code,
                           error.empty() ? "protocol probe failed" : error);
            return;
        }
        bool known = length >= 0;
        uint64_t total = known ? static_cast<uint64_t>(length) : 0;
        if (task.has_part_file) {
            if (!known || !task.size_known || task.total_size != total) {
                begin_restart(task, "remote resource size changed");
                return;
            }
        }
        task.etag.clear();
        task.last_modified.clear();
        if (!known) {
            if (task.has_part_file) {
                begin_restart(task, "remote size is unknown");
                return;
            }
            task.range_supported = false;
            task.size_known = false;
            task.unknown_length = true;
            task.total_size = 0;
            task.segments.clear();
            begin_allocate(task, true);
            return;
        }
        task.total_size = total;
        task.size_known = true;
        task.unknown_length = false;
        task.range_supported = true;
        uint64_t durable = 0;
        if (task.has_part_file && task.segments.size() == 1 &&
            task.segments[0].end == total) {
            durable = std::min(task.segments[0].durable_next, total);
        }
        task.segments.clear();
        if (total > 0) {
            SegmentState segment;
            segment.index = 0;
            segment.begin = 0;
            segment.end = total;
            segment.durable_next = durable;
            segment.written_next = durable;
            segment.received_next = durable;
            task.segments.push_back(segment);
        }
        if (task.has_part_file && total > 0) {
            task.writer = std::make_shared<DiskWriter>(task.part_path);
            task.allocate_in_flight = true;
            task.state = TaskState::Allocating;
            task.updated_at = unix_time_ms();
            persist(task);
            WriterJob job;
            job.kind = WriterJob::Kind::OpenExisting;
            job.writer = task.writer;
            job.task_id = task.id;
            job.generation = task.generation;
            job.size = total;
            if (!writer_pool->submit(std::move(job))) {
                task.allocate_in_flight = false;
                fail_task(task, "INTERNAL", "writer queue rejected open job");
            }
            return;
        }
        begin_allocate(task, true);
    }

    uint64_t committed_bytes(const Task &task) const {
        uint64_t total = 0;
        for (const auto &segment : task.segments) {
            total += segment.durable_next - segment.begin;
        }
        return total;
    }

    void start_bittorrent(Task &task) {
        auto parsed = bt::parse_torrent_file(task.torrent_path);
        if (!parsed) {
            fail_task(task, "TORRENT", parsed.error().message);
            return;
        }
        bt::TorrentMeta meta = std::move(parsed.value());
        task.total_size = meta.total_size;
        task.size_known = true;
        task.unknown_length = false;
        if (task.segments.size() != meta.piece_count()) {
            task.segments.clear();
            for (size_t index = 0; index < meta.piece_count(); ++index) {
                SegmentState piece;
                piece.index = index;
                piece.begin = static_cast<uint64_t>(index) * meta.piece_length;
                piece.end = piece.begin + meta.piece_size(index);
                piece.durable_next = piece.begin;
                piece.written_next = piece.begin;
                piece.received_next = piece.begin;
                task.segments.push_back(piece);
            }
            persist(task);
        }
        std::vector<bool> verified(meta.piece_count(), false);
        for (size_t index = 0; index < task.segments.size(); ++index) {
            verified[index] = task.segments[index].durable_next >= task.segments[index].end;
        }

        uint64_t task_id = task.id;
        int generation = task.generation;
        bt::TorrentCallbacks callbacks;
        callbacks.started = [this, task_id, generation] {
            post_event([this, task_id, generation] {
                handle_bt_started(task_id, generation);
            });
        };
        callbacks.progress = [this, task_id, generation](uint64_t downloaded) {
            post_event([this, task_id, generation, downloaded] {
                handle_bt_progress(task_id, generation, downloaded);
            });
        };
        callbacks.durable = [this, task_id,
                             generation](std::vector<uint32_t> verified_pieces,
                                         uint64_t downloaded) {
            post_event([this, task_id, generation,
                        pieces = std::move(verified_pieces), downloaded]() mutable {
                handle_bt_durable(task_id, generation, std::move(pieces), downloaded);
            });
        };
        callbacks.completed = [this, task_id, generation] {
            post_event([this, task_id, generation] {
                handle_bt_completed(task_id, generation);
            });
        };
        callbacks.failed = [this, task_id, generation](std::string code,
                                                       std::string message) {
            post_event([this, task_id, generation, code = std::move(code),
                        message = std::move(message)]() mutable {
                handle_bt_failed(task_id, generation, std::move(code), std::move(message));
            });
        };
        callbacks.stopped = [this, task_id, generation](bool paused) {
            post_event([this, task_id, generation, paused] {
                handle_bt_stopped(task_id, generation, paused);
            });
        };

        std::error_code ec;
        task.has_part_file = std::filesystem::exists(task.part_path, ec);
        auto session = std::make_shared<bt::TorrentSession>(
            std::move(meta), task.final_path.parent_path(), task.overwrite,
            std::move(verified), std::move(callbacks));
        task.bt_session = session;
        persist(task);
        session->start();
    }

    void handle_bt_started(uint64_t id, int generation) {
        Task *task = find_task(id);
        if (task == nullptr || task->generation != generation) {
            return;
        }
        if (task->state == TaskState::Pausing || task->state == TaskState::Canceling) {
            if (task->bt_session) {
                task->bt_session->request_stop(task->state == TaskState::Pausing);
            }
            return;
        }
        task->state = TaskState::Running;
        task->updated_at = unix_time_ms();
        persist(*task);
        spdlog::info("torrent task {} started", id);
    }

    void handle_bt_progress(uint64_t id, int generation, uint64_t downloaded) {
        Task *task = find_task(id);
        if (task == nullptr || task->generation != generation) {
            return;
        }
        task->received = downloaded;
    }

    void handle_bt_durable(uint64_t id, int generation,
                           std::vector<uint32_t> verified, uint64_t downloaded) {
        Task *task = find_task(id);
        if (task == nullptr || task->generation != generation) {
            return;
        }
        std::sort(verified.begin(), verified.end());
        size_t cursor = 0;
        for (size_t index = 0; index < task->segments.size(); ++index) {
            while (cursor < verified.size() && verified[cursor] < index) {
                ++cursor;
            }
            const bool done = cursor < verified.size() && verified[cursor] == index;
            auto &segment = task->segments[index];
            segment.durable_next = done ? segment.end : segment.begin;
            segment.written_next = segment.durable_next;
            segment.received_next = segment.durable_next;
        }
        task->received = downloaded;
        task->updated_at = unix_time_ms();
        persist(*task);
    }

    void handle_bt_completed(uint64_t id, int generation) {
        Task *task = find_task(id);
        if (task == nullptr || task->generation != generation) {
            return;
        }
        task->bt_session.reset();
        for (auto &segment : task->segments) {
            segment.durable_next = segment.end;
            segment.written_next = segment.end;
            segment.received_next = segment.end;
        }
        task->has_part_file = false;
        task->state = TaskState::Verifying;
        task->state = TaskState::Finalizing;
        task->state = TaskState::Completed;
        task->updated_at = unix_time_ms();
        persist(*task);
        if (bandwidth) {
            bandwidth->remove_task(task->id);
        }
        spdlog::info("torrent task {} completed: {}", id,
                     path_to_utf8(task->final_path));
    }

    void handle_bt_failed(uint64_t id, int generation, std::string code,
                          std::string message) {
        Task *task = find_task(id);
        if (task == nullptr || task->generation != generation) {
            return;
        }
        task->bt_session.reset();
        fail_task(*task, code, message);
    }

    void handle_bt_stopped(uint64_t id, int generation, bool paused) {
        (void)paused;
        Task *task = find_task(id);
        if (task == nullptr || task->generation != generation) {
            return;
        }
        task->bt_session.reset();
        if (task->state == TaskState::Canceling) {
            task->state = TaskState::Canceled;
            task->updated_at = unix_time_ms();
            persist(*task);
            if (task->remove_after_close) {
                schedule_erase(task->id);
            }
            return;
        }
        if (!is_terminal(task->state)) {
            task->state = TaskState::Paused;
            task->updated_at = unix_time_ms();
            persist(*task);
            spdlog::info("torrent task {} paused", id);
        }
    }

    void begin_allocate(Task &task, bool truncate) {
        task.writer = std::make_shared<DiskWriter>(task.part_path);
        task.allocate_in_flight = true;
        task.state = TaskState::Allocating;
        task.updated_at = unix_time_ms();
        persist(task);
        WriterJob job;
        job.kind = truncate ? WriterJob::Kind::Allocate : WriterJob::Kind::OpenExisting;
        job.writer = task.writer;
        job.task_id = task.id;
        job.generation = task.generation;
        job.size = task.size_known ? task.total_size : 0;
        if (!writer_pool->submit(std::move(job))) {
            task.allocate_in_flight = false;
            fail_task(task, "INTERNAL", "writer queue rejected allocate job");
        }
    }

    void handle_allocate_result(Task &task, const WriterResult &result) {
        if (result.generation != task.generation) {
            task.allocate_in_flight = false;
            return;
        }
        task.allocate_in_flight = false;
        if (!result.ok) {
            fail_task(task, "IO", result.error);
            return;
        }
        task.has_part_file = true;
        if (task.state == TaskState::Pausing) {
            advance_pausing(task);
            return;
        }
        if (task.state == TaskState::Canceling) {
            advance_canceling(task);
            return;
        }
        if (task.state != TaskState::Allocating) {
            return;
        }
        task.state = TaskState::Running;
        task.updated_at = unix_time_ms();
        persist(task);
        if (task.size_known && task.total_size == 0) {
            begin_completion(task);
            return;
        }
        if (!task.range_supported || task.segments.empty()) {
            start_stream(task);
            return;
        }
        bool all = true;
        for (const auto &segment : task.segments) {
            if (segment.written_next < segment.end) {
                all = false;
                break;
            }
        }
        if (all) {
            begin_completion(task);
        }
    }

    void begin_sync(Task &task) {
        if (!task.writer || task.sync_in_flight || task.pending_writes > 0) {
            return;
        }
        task.sync_snapshot.clear();
        for (const auto &segment : task.segments) {
            task.sync_snapshot.push_back(segment.written_next);
        }
        task.sync_in_flight = true;
        WriterJob job;
        job.kind = WriterJob::Kind::Sync;
        job.writer = task.writer;
        job.task_id = task.id;
        job.generation = task.generation;
        if (!writer_pool->submit(std::move(job))) {
            task.sync_in_flight = false;
            fail_task(task, "INTERNAL", "writer queue rejected sync job");
        }
    }

    void handle_sync_result(Task &task, const WriterResult &result) {
        task.sync_in_flight = false;
        if (result.generation != task.generation) {
            return;
        }
        if (!result.ok) {
            fail_task(task, "IO", result.error);
            return;
        }
        for (size_t i = 0; i < task.segments.size() && i < task.sync_snapshot.size(); ++i) {
            uint64_t durable = std::min(task.sync_snapshot[i], task.segments[i].end);
            task.segments[i].durable_next =
                std::max(task.segments[i].durable_next, durable);
            task.segments[i].durable_next =
                std::min(task.segments[i].durable_next, task.segments[i].written_next);
        }
        task.updated_at = unix_time_ms();
        persist(task);

        if (task.state == TaskState::Pausing) {
            if (task.pending_writes == 0) {
                task.pause_flush_done = true;
            }
            advance_pausing(task);
        } else if (task.state == TaskState::Canceling) {
            if (task.pending_writes == 0) {
                task.cancel_flush_done = true;
            }
            advance_canceling(task);
        } else if (task.state == TaskState::Verifying) {
            if (task.verify_after_sync) {
                task.verify_after_sync = false;
                begin_verify(task);
            }
        }
    }

    void begin_completion(Task &task) {
        if (task.state != TaskState::Running || task.pending_writes > 0 || !task.writer) {
            return;
        }
        task.state = TaskState::Verifying;
        task.verify_after_sync = true;
        task.updated_at = unix_time_ms();
        persist(task);
        begin_sync(task);
    }

    void begin_verify(Task &task) {
        if (!task.writer) {
            fail_task(task, "INTERNAL", "missing writer during verification");
            return;
        }
        if (task.expected_sha.empty()) {
            begin_publish(task);
            return;
        }
        task.verify_in_flight = true;
        WriterJob job;
        job.kind = WriterJob::Kind::Verify;
        job.writer = task.writer;
        job.task_id = task.id;
        job.generation = task.generation;
        if (!writer_pool->submit(std::move(job))) {
            task.verify_in_flight = false;
            fail_task(task, "INTERNAL", "writer queue rejected verify job");
        }
    }

    void handle_verify_result(Task &task, const WriterResult &result) {
        task.verify_in_flight = false;
        if (result.generation != task.generation) {
            return;
        }
        if (!result.ok) {
            fail_task(task, "IO", result.error);
            return;
        }
        if (!task.expected_sha.empty() && result.sha256 != task.expected_sha) {
            task.error_code = "HASH_MISMATCH";
            task.error_message = "expected " + task.expected_sha + ", got " + result.sha256;
            fail_task(task, "HASH_MISMATCH", "file hash does not match expected SHA-256");
            return;
        }
        begin_publish(task);
    }

    void begin_publish(Task &task) {
        if (!task.writer) {
            fail_task(task, "INTERNAL", "missing writer during publish");
            return;
        }
        task.state = TaskState::Finalizing;
        task.publish_in_flight = true;
        task.updated_at = unix_time_ms();
        persist(task);
        WriterJob job;
        job.kind = WriterJob::Kind::Publish;
        job.writer = task.writer;
        job.task_id = task.id;
        job.generation = task.generation;
        job.final_path = task.final_path;
        job.overwrite = task.overwrite;
        if (!writer_pool->submit(std::move(job))) {
            task.publish_in_flight = false;
            fail_task(task, "INTERNAL", "writer queue rejected publish job");
        }
    }

    void handle_publish_result(Task &task, const WriterResult &result) {
        task.publish_in_flight = false;
        if (result.generation != task.generation) {
            return;
        }
        if (!result.ok) {
            fail_task(task, "PUBLISH", result.error);
            return;
        }
        task.writer.reset();
        task.state = TaskState::Completed;
        task.updated_at = unix_time_ms();
        task.stream_done = false;
        persist(task);
        bandwidth->remove_task(task.id);
        spdlog::info("task {} completed: {}", task.id, path_to_utf8(task.final_path));
    }

    void maybe_finish_stream(Task &task) {
        if (task.state != TaskState::Running || !task.stream_done) {
            return;
        }
        if (task.pending_writes > 0) {
            return;
        }
        begin_completion(task);
    }

    void advance_after_write(Task &task) {
        if (task.pending_writes > 0) {
            return;
        }
        if (task.state == TaskState::Pausing) {
            advance_pausing(task);
            return;
        }
        if (task.state == TaskState::Canceling) {
            advance_canceling(task);
            return;
        }
        if (task.state != TaskState::Running) {
            return;
        }
        if (task.stream_done) {
            maybe_finish_stream(task);
            return;
        }
        if (!task.segments.empty()) {
            bool all = true;
            for (const auto &segment : task.segments) {
                if (segment.written_next < segment.end) {
                    all = false;
                    break;
                }
            }
            if (all) {
                begin_completion(task);
            }
        }
    }

    void advance_pausing(Task &task) {
        if (task.state != TaskState::Pausing) {
            return;
        }
        if (task.allocate_in_flight || task.restart_in_flight || task.close_in_flight) {
            return;
        }
        if (task.pending_writes > 0) {
            return;
        }
        if (task.writer && !task.pause_flush_done) {
            if (!task.sync_in_flight) {
                begin_sync(task);
            }
            return;
        }
        if (task.sync_in_flight) {
            return;
        }
        task.state = TaskState::Paused;
        task.updated_at = unix_time_ms();
        persist(task);
        spdlog::info("task {} paused", task.id);
    }

    void advance_canceling(Task &task) {
        if (task.state != TaskState::Canceling) {
            return;
        }
        if (task.allocate_in_flight || task.pending_writes > 0 || task.close_in_flight) {
            return;
        }
        if (task.writer && !task.cancel_flush_done) {
            if (!task.sync_in_flight) {
                begin_sync(task);
            }
            return;
        }
        if (task.sync_in_flight) {
            return;
        }
        finish_cancel(task);
    }

    void finish_cancel(Task &task) {
        task.state = TaskState::Canceled;
        task.updated_at = unix_time_ms();
        persist(task);
        if (task.writer) {
            WriterJob job;
            job.kind = WriterJob::Kind::Close;
            job.writer = task.writer;
            job.task_id = task.id;
            job.generation = task.generation;
            job.remove_part = task.cancel_remove;
            task.close_in_flight = true;
            if (!writer_pool->submit(std::move(job))) {
                task.close_in_flight = false;
                task.writer.reset();
                if (task.remove_after_close) {
                    pending_erase.push_back(task.id);
                }
            }
            return;
        }
        if (task.remove_after_close) {
            pending_erase.push_back(task.id);
        }
    }

    void schedule_erase(uint64_t id) { pending_erase.push_back(id); }

    void process_pending_erases() {
        if (pending_erase.empty()) {
            return;
        }
        std::vector<uint64_t> ids;
        ids.swap(pending_erase);
        for (uint64_t id : ids) {
            auto it = tasks.find(id);
            if (it == tasks.end()) {
                continue;
            }
            auto task = it->second;
            if (task->writer) {
                if (task->close_in_flight) {
                    continue; // the close completion will schedule the erase
                }
                WriterJob job;
                job.kind = WriterJob::Kind::Close;
                job.writer = task->writer;
                job.task_id = task->id;
                job.generation = task->generation;
                job.remove_part = true;
                task->close_in_flight = true;
                if (!writer_pool->submit(std::move(job))) {
                    task->close_in_flight = false;
                    erase_task(task);
                }
                continue;
            }
            erase_task(task);
        }
    }

    void drain_writer_results() {
        std::vector<WriterResult> results;
        {
            std::lock_guard<std::mutex> lock(result_mutex);
            results.swap(writer_results);
        }
        for (auto &result : results) {
            auto it = tasks.find(result.task_id);
            if (it == tasks.end()) {
                continue;
            }
            auto task = it->second;
            switch (result.kind) {
            case WriterJob::Kind::Allocate:
            case WriterJob::Kind::OpenExisting:
                handle_allocate_result(*task, result);
                break;
            case WriterJob::Kind::Write: {
                if (task->pending_writes > 0) {
                    --task->pending_writes;
                }
                if (!result.ok) {
                    if (!is_terminal(task->state)) {
                        fail_task(*task, "IO", result.error);
                    }
                    break;
                }
                if (result.generation == task->generation &&
                    result.segment_index < task->segments.size()) {
                    auto &segment = task->segments[static_cast<size_t>(result.segment_index)];
                    uint64_t written = std::min(result.offset + result.length, segment.end);
                    if (written > segment.written_next) {
                        segment.written_next = written;
                    }
                }
                advance_after_write(*task);
                break;
            }
            case WriterJob::Kind::Sync:
                handle_sync_result(*task, result);
                break;
            case WriterJob::Kind::Verify:
                handle_verify_result(*task, result);
                break;
            case WriterJob::Kind::Publish:
                handle_publish_result(*task, result);
                break;
            case WriterJob::Kind::Close: {
                task->close_in_flight = false;
                task->writer.reset();
                if (task->restart_in_flight) {
                    task->restart_in_flight = false;
                    task->has_part_file = false;
                    task->retry_at = TaskClock::now();
                }
                if (task->remove_after_close) {
                    schedule_erase(task->id);
                }
                break;
            }
            }
        }
    }

    void begin_restart(Task &task, const std::string &reason) {
        if (task.state == TaskState::Pausing || task.state == TaskState::Canceling ||
            is_terminal(task.state)) {
            return;
        }
        if (task.retry_count >= static_cast<int>(options.retry_max)) {
            fail_task(task, "RETRY_EXHAUSTED", reason);
            return;
        }
        ++task.retry_count;
        abort_all_transfers(task);
        task.generation += 1;
        task.segments.clear();
        task.total_size = 0;
        task.size_known = false;
        task.range_supported = false;
        task.unknown_length = false;
        task.stream_offset = 0;
        task.stream_done = false;
        task.received = 0;
        task.etag.clear();
        task.last_modified.clear();
        task.has_part_file = false;
        if (!is_terminal(task.state)) {
            task.state = TaskState::RetryWait;
        }
        task.retry_at = TaskClock::now();
        task.restart_in_flight = true;
        task.updated_at = unix_time_ms();
        persist(task);
        if (task.writer) {
            WriterJob job;
            job.kind = WriterJob::Kind::Close;
            job.writer = task.writer;
            job.task_id = task.id;
            job.generation = task.generation;
            job.remove_part = true;
            task.close_in_flight = true;
            if (!writer_pool->submit(std::move(job))) {
                task.close_in_flight = false;
                task.restart_in_flight = false;
                task.writer.reset();
            }
        } else {
            task.restart_in_flight = false;
        }
        spdlog::warn("task {} restarting (generation {}): {}", task.id, task.generation,
                     reason);
    }

    void handle_failure(Task &task, int http_status,
                        std::optional<int> retry_after, CURLcode code,
                        const std::string &detail) {
        if (task.state == TaskState::Pausing || task.state == TaskState::Canceling ||
            is_terminal(task.state)) {
            return;
        }
        bool resumable = task.range_supported && !task.segments.empty();
        (void)resumable;
        abort_all_transfers(task);
        RetryDecision decision =
            http_status > 0
                ? classify_http(http_status, retry_after, task.retry_count,
                                static_cast<int>(options.retry_max))
                : classify_curl(static_cast<int>(code), task.retry_count,
                                static_cast<int>(options.retry_max));
        std::string code_text =
            http_status > 0 ? ("HTTP_" + std::to_string(http_status))
                            : (code != CURLE_OK ? ("CURL_" + std::to_string(static_cast<int>(code)))
                                                : "NETWORK");
        switch (decision.action) {
        case RetryAction::Retry: {
            ++task.retry_count;
            task.state = TaskState::RetryWait;
            task.retry_at = TaskClock::now() +
                            std::chrono::milliseconds(std::max(0, decision.delay_ms));
            task.error_code = code_text;
            task.error_message = detail;
            task.updated_at = unix_time_ms();
            persist(task);
            spdlog::warn("task {} will retry ({}) in {} ms: {}", task.id, code_text,
                         decision.delay_ms, detail);
            break;
        }
        case RetryAction::Restart:
            begin_restart(task, detail.empty() ? code_text : detail);
            break;
        case RetryAction::FatalAuth:
            fail_task(task, code_text, detail.empty() ? "authentication failed" : detail);
            break;
        case RetryAction::Fatal:
            fail_task(task, code_text, detail.empty() ? "permanent failure" : detail);
            break;
        }
    }

    void fail_task(Task &task, const std::string &code, const std::string &message) {
        abort_all_transfers(task);
        task.state = TaskState::Failed;
        task.error_code = code;
        task.error_message = message;
        task.updated_at = unix_time_ms();
        persist(task);
        spdlog::error("task {} failed ({}): {}", task.id, code, message);
        if (task.writer && !task.close_in_flight) {
            WriterJob job;
            job.kind = WriterJob::Kind::Close;
            job.writer = task.writer;
            job.task_id = task.id;
            job.generation = task.generation;
            job.remove_part = false;
            task.close_in_flight = true;
            if (!writer_pool->submit(std::move(job))) {
                task.close_in_flight = false;
                task.writer.reset();
            }
        }
    }

    void run_timers() {
        TimePoint now = TaskClock::now();
        if (now - last_speed_sample >= std::chrono::seconds(1)) {
            double seconds = std::chrono::duration<double>(now - last_speed_sample).count();
            if (seconds <= 0.0) {
                seconds = 1.0;
            }
            for (auto &[id, task] : tasks) {
                (void)id;
                uint64_t written = 0;
                for (const auto &segment : task->segments) {
                    written += segment.written_next - segment.begin;
                }
                if (task->segments.empty()) {
                    written = task->stream_offset;
                }
                uint64_t delta = written >= task->speed_sample_bytes
                                     ? written - task->speed_sample_bytes
                                     : 0;
                task->speed_bps = static_cast<double>(delta) / seconds;
                task->speed_sample_bytes = written;
                task->speed_sample_at = now;
            }
            last_speed_sample = now;
        }

        for (auto &[id, task] : tasks) {
            (void)id;
            if (task->state == TaskState::Running && task->pending_writes == 0 &&
                !task->sync_in_flight && !task->allocate_in_flight &&
                !task->close_in_flight && task->writer) {
                auto interval = std::chrono::milliseconds(options.checkpoint_interval_ms);
                if (now - task->last_checkpoint >= interval) {
                    task->last_checkpoint = now;
                    begin_sync(*task);
                }
            }
            if (task->state == TaskState::RetryWait && !task->restart_in_flight &&
                !task->allocate_in_flight && !task->sync_in_flight &&
                task->pending_writes == 0 && now >= task->retry_at) {
                task->state = TaskState::Queued;
                task->updated_at = unix_time_ms();
                persist(*task);
            }
        }
    }

    void resume_paused_transfers() {
        TimePoint now = TaskClock::now();
        for (auto &[id, task] : tasks) {
            (void)id;
            if (task->state != TaskState::Running) {
                continue;
            }
            for (auto &transfer : task->transfers) {
                if (!transfer->paused || transfer->finished || transfer->easy == nullptr) {
                    continue;
                }
                if (!writer_pool->can_submit(kRateResumeChunk)) {
                    continue;
                }
                if (!bandwidth->can_acquire(task->id, kRateResumeChunk, now)) {
                    continue;
                }
                transfer->paused = false;
                curl_easy_pause(transfer->easy, CURLPAUSE_CONT);
            }
        }
    }

    /* ---------------- snapshot ---------------- */

    nlohmann::json snapshot_json(const Task &task) const {
        nlohmann::json json;
        json["taskId"] = std::to_string(task.id);
        json["id"] = task.id;
        json["url"] = task.spec.url;
        json["state"] = to_string(task.state);
        json["protocol"] = protocol_name(task.protocol);
        json["torrentPath"] = task.torrent_path;
        uint64_t written = 0;
        uint64_t received = 0;
        uint64_t durable = 0;
        for (const auto &segment : task.segments) {
            written += segment.written_next - segment.begin;
            received += segment.received_next - segment.begin;
            durable += segment.durable_next - segment.begin;
        }
        if (task.segments.empty()) {
            written = task.stream_offset;
            received = task.stream_offset;
        }
        if (task.size_known) {
            json["totalSize"] = task.total_size;
        } else {
            json["totalSize"] = nullptr;
        }
        json["writtenBytes"] = written;
        json["receivedBytes"] = received;
        json["committedBytes"] = durable;
        json["progress"] =
            task.size_known && task.total_size > 0
                ? static_cast<double>(written) / static_cast<double>(task.total_size)
                : (task.size_known && task.total_size == 0 ? 1.0 : 0.0);
        json["speedBps"] = task.speed_bps;
        json["speedLimitBps"] = task.speed_limit;
        json["priority"] = task.priority;
        json["retryCount"] = task.retry_count;
        json["generation"] = task.generation;
        json["createdAt"] = task.created_at;
        json["updatedAt"] = task.updated_at;
        json["finalPath"] = path_to_utf8(task.final_path);
        json["partPath"] = path_to_utf8(task.part_path);
        json["etag"] = task.etag;
        json["lastModified"] = task.last_modified;
        if (task.error_code.empty() && task.error_message.empty()) {
            json["error"] = nullptr;
        } else {
            json["error"] = nlohmann::json{{"code", task.error_code},
                                           {"message", task.error_message}};
        }
        json["segments"] = nlohmann::json::array();
        size_t limit = task.protocol == Protocol::BitTorrent ? 1024 : task.segments.size();
        size_t emitted = 0;
        for (const auto &segment : task.segments) {
            if (emitted >= limit) {
                break;
            }
            json["segments"].push_back(
                nlohmann::json{{"index", segment.index},
                               {"begin", segment.begin},
                               {"end", segment.end},
                               {"durableNext", segment.durable_next},
                               {"writtenNext", segment.written_next},
                               {"receivedNext", segment.received_next},
                               {"attempts", segment.attempts}});
            ++emitted;
        }
        json["segmentsTruncated"] =
            task.protocol == Protocol::BitTorrent && task.segments.size() > limit;
        if (task.protocol == Protocol::BitTorrent) {
            size_t verified = 0;
            for (const auto &segment : task.segments) {
                if (segment.durable_next >= segment.end) {
                    ++verified;
                }
            }
            json["torrent"] = nlohmann::json{{"name", path_to_utf8(task.final_path.filename())},
                                             {"pieces", task.segments.size()},
                                             {"verifiedPieces", verified}};
        }
        return json;
    }
};

/* ---------------- Engine facade ---------------- */

Engine::Engine(EngineOptions options)
    : impl_(std::make_unique<Impl>(std::move(options))) {}

Engine::~Engine() = default;

Result<uint64_t> Engine::add(TaskSpec spec) {
    Impl *impl = impl_.get();
    return impl->submit([impl, spec = std::move(spec)]() mutable {
        return impl->do_add(std::move(spec));
    });
}

Result<void> Engine::pause(uint64_t id) {
    Impl *impl = impl_.get();
    return impl->submit([impl, id] { return impl->do_pause(id); });
}

Result<void> Engine::resume(uint64_t id) {
    Impl *impl = impl_.get();
    return impl->submit([impl, id] { return impl->do_resume(id); });
}

Result<void> Engine::cancel(uint64_t id) {
    Impl *impl = impl_.get();
    return impl->submit([impl, id] { return impl->do_cancel(id); });
}

Result<void> Engine::remove(uint64_t id, bool delete_files) {
    Impl *impl = impl_.get();
    return impl->submit([impl, id, delete_files] {
        return impl->do_remove(id, delete_files);
    });
}

Result<nlohmann::json> Engine::snapshot(uint64_t id) {
    Impl *impl = impl_.get();
    return impl->submit([impl, id] { return impl->do_snapshot(id); });
}

Result<nlohmann::json> Engine::list(std::optional<std::string> state, size_t limit) {
    Impl *impl = impl_.get();
    return impl->submit([impl, state = std::move(state), limit]() mutable {
        return impl->do_list(std::move(state), limit);
    });
}

Result<nlohmann::json> Engine::stats() {
    Impl *impl = impl_.get();
    return impl->submit([impl] { return impl->do_stats(); });
}

Result<void> Engine::set_task_options(uint64_t id, const nlohmann::json &options) {
    Impl *impl = impl_.get();
    return impl->submit([impl, id, options] {
        return impl->do_set_task_options(id, options);
    });
}

Result<void> Engine::set_global_options(const nlohmann::json &options) {
    Impl *impl = impl_.get();
    return impl->submit([impl, options] { return impl->do_set_global_options(options); });
}

std::string Engine::data_dir() const { return path_to_utf8(impl_->options.data_dir); }

void Engine::shutdown() { impl_->stop_impl(); }

} // namespace cpdm
