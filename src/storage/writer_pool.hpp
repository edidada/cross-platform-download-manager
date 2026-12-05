#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "storage/disk_writer.hpp"

namespace cpdm {

struct WriterJob {
    enum class Kind { Allocate, OpenExisting, Write, Sync, Verify, Publish, Close };

    Kind kind = Kind::Write;
    std::shared_ptr<DiskWriter> writer;
    uint64_t task_id = 0;
    int generation = 0;
    uint64_t segment_index = 0;
    uint64_t offset = 0;
    std::vector<char> data;
    uint64_t size = 0;
    std::filesystem::path final_path;
    bool overwrite = false;
    bool remove_part = false;

    size_t bytes() const { return data.size(); }
};

struct WriterResult {
    WriterJob::Kind kind = WriterJob::Kind::Write;
    uint64_t task_id = 0;
    int generation = 0;
    uint64_t segment_index = 0;
    uint64_t offset = 0;
    uint64_t length = 0;
    bool ok = false;
    std::string error;
    std::string sha256;
};

/* Single I/O thread with a bounded byte budget. Serializing jobs preserves the
 * data -> fsync -> checkpoint ordering required by the design document. A job
 * submit is rejected while the budget is full; the caller then applies network
 * backpressure. */
class DiskWriterPool {
public:
    using Callback = std::function<void(WriterResult)>;

    DiskWriterPool(uint64_t buffer_budget_bytes, Callback callback);
    ~DiskWriterPool();

    DiskWriterPool(const DiskWriterPool &) = delete;
    DiskWriterPool &operator=(const DiskWriterPool &) = delete;

    bool can_submit(size_t bytes) const;
    bool submit(WriterJob job);
    void stop();

private:
    void worker_main();

    Callback callback_;
    uint64_t buffer_budget_ = 0;
    mutable std::mutex mutex_;
    std::condition_variable condition_;
    std::deque<WriterJob> queue_;
    std::atomic<uint64_t> queued_bytes_{0};
    std::atomic<bool> stopping_{false};
    std::thread worker_;
};

} // namespace cpdm
