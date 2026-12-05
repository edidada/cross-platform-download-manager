#include "storage/writer_pool.hpp"

#include <utility>

namespace cpdm {

DiskWriterPool::DiskWriterPool(uint64_t buffer_budget_bytes, Callback callback)
    : callback_(std::move(callback)), buffer_budget_(buffer_budget_bytes) {
    if (buffer_budget_ == 0) {
        buffer_budget_ = 64u * 1024u * 1024u;
    }
    worker_ = std::thread([this] { worker_main(); });
}

DiskWriterPool::~DiskWriterPool() { stop(); }

bool DiskWriterPool::can_submit(size_t bytes) const {
    uint64_t queued = queued_bytes_.load(std::memory_order_relaxed);
    if (bytes == 0) {
        return true;
    }
    if (queued == 0) {
        return true; // always admit one chunk so a large buffer can make progress
    }
    return queued + bytes <= buffer_budget_;
}

bool DiskWriterPool::submit(WriterJob job) {
    size_t bytes = job.bytes();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_.load()) {
            return false;
        }
        if (bytes > 0) {
            uint64_t queued = queued_bytes_.load(std::memory_order_relaxed);
            if (queued > 0 && queued + bytes > buffer_budget_) {
                return false;
            }
        }
        queued_bytes_.fetch_add(bytes, std::memory_order_relaxed);
        queue_.push_back(std::move(job));
    }
    condition_.notify_one();
    return true;
}

void DiskWriterPool::stop() {
    if (!worker_.joinable()) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_.store(true);
    }
    condition_.notify_all();
    worker_.join();
}

void DiskWriterPool::worker_main() {
    while (true) {
        WriterJob job;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            condition_.wait(lock, [this] {
                return stopping_.load() || !queue_.empty();
            });
            if (queue_.empty()) {
                if (stopping_.load()) {
                    break;
                }
                continue;
            }
            job = std::move(queue_.front());
            queue_.pop_front();
            queued_bytes_.fetch_sub(job.bytes(), std::memory_order_relaxed);
        }

        WriterResult result;
        result.kind = job.kind;
        result.task_id = job.task_id;
        result.generation = job.generation;
        result.segment_index = job.segment_index;
        result.offset = job.offset;
        result.length = job.data.size();

        switch (job.kind) {
        case WriterJob::Kind::Allocate: {
            auto res = job.writer->allocate(job.size);
            result.ok = res.ok();
            if (!res) {
                result.error = res.error().message;
            }
            break;
        }
        case WriterJob::Kind::OpenExisting: {
            auto res = job.writer->open_existing(job.size);
            result.ok = res.ok();
            if (!res) {
                result.error = res.error().message;
            }
            break;
        }
        case WriterJob::Kind::Write: {
            auto res = job.writer->write_at(job.offset, job.data.data(), job.data.size());
            result.ok = res.ok();
            if (!res) {
                result.error = res.error().message;
            }
            break;
        }
        case WriterJob::Kind::Sync: {
            auto res = job.writer->sync();
            result.ok = res.ok();
            if (!res) {
                result.error = res.error().message;
            }
            break;
        }
        case WriterJob::Kind::Verify: {
            auto res = job.writer->sha256();
            result.ok = res.ok();
            if (!res) {
                result.error = res.error().message;
            } else {
                result.sha256 = res.value();
            }
            break;
        }
        case WriterJob::Kind::Publish: {
            auto res = job.writer->publish(job.final_path, job.overwrite);
            result.ok = res.ok();
            if (!res) {
                result.error = res.error().message;
            }
            break;
        }
        case WriterJob::Kind::Close: {
            job.writer->close();
            if (job.remove_part) {
                std::error_code ec;
                std::filesystem::remove(job.writer->part_path(), ec);
            }
            result.ok = true;
            break;
        }
        }

        if (callback_) {
            callback_(std::move(result));
        }
    }
}

} // namespace cpdm
