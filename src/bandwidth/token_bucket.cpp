#include "bandwidth/token_bucket.hpp"

#include <algorithm>
#include <cmath>

namespace cpdm {
namespace {

constexpr double kLargeTokens = 1e18;

double elapsed_seconds(SteadyClock::time_point from, SteadyClock::time_point to) {
    if (to <= from) {
        return 0.0;
    }
    return std::chrono::duration<double>(to - from).count();
}

} // namespace

TokenBucket::TokenBucket(double rate_bytes_per_sec, double burst_seconds,
                         SteadyClock::time_point now)
    : burst_seconds_(std::max(0.05, burst_seconds)), last_(now) {
    configure(rate_bytes_per_sec, now);
}

void TokenBucket::configure(double rate_bytes_per_sec,
                            SteadyClock::time_point now) {
    rate_ = rate_bytes_per_sec;
    /* Keep a minimum burst so that a single libcurl delivery (typically tens
     * of KiB) can always fit even for very low configured rates. */
    constexpr double kMinBurstBytes = 128.0 * 1024.0;
    capacity_ = rate_bytes_per_sec > 0.0
                    ? std::max(rate_bytes_per_sec * burst_seconds_, kMinBurstBytes)
                    : kLargeTokens;
    tokens_ = capacity_;
    last_ = now;
}

double TokenBucket::current_tokens(SteadyClock::time_point now) const {
    if (rate_ <= 0.0) {
        return kLargeTokens;
    }
    double refilled = tokens_ + rate_ * elapsed_seconds(last_, now);
    return std::min(refilled, capacity_);
}

bool TokenBucket::can_acquire(uint64_t bytes, SteadyClock::time_point now) const {
    if (rate_ <= 0.0) {
        return true;
    }
    return current_tokens(now) >= static_cast<double>(bytes);
}

void TokenBucket::consume(uint64_t bytes, SteadyClock::time_point now) {
    if (rate_ <= 0.0) {
        return;
    }
    tokens_ = std::max(0.0, current_tokens(now) - static_cast<double>(bytes));
    last_ = now;
}

SteadyClock::time_point TokenBucket::next_available(uint64_t bytes,
                                                    SteadyClock::time_point now) const {
    if (rate_ <= 0.0 || can_acquire(bytes, now)) {
        return now;
    }
    double missing = static_cast<double>(bytes) - current_tokens(now);
    double seconds = std::max(0.0, missing / rate_);
    return now + std::chrono::duration_cast<SteadyClock::duration>(
                     std::chrono::duration<double>(seconds));
}

BandwidthController::BandwidthController(uint64_t global_limit_bytes_per_sec,
                                         uint32_t burst_ms)
    : burst_seconds_(std::max(0.05, static_cast<double>(burst_ms) / 1000.0)) {
    if (global_limit_bytes_per_sec > 0) {
        global_.emplace(static_cast<double>(global_limit_bytes_per_sec),
                        burst_seconds_, SteadyClock::now());
        global_limit_ = global_limit_bytes_per_sec;
    }
}

void BandwidthController::set_global_limit(uint64_t bytes_per_sec) {
    global_limit_ = bytes_per_sec;
    if (bytes_per_sec == 0) {
        global_.reset();
        return;
    }
    if (global_) {
        global_->configure(static_cast<double>(bytes_per_sec), SteadyClock::now());
    } else {
        global_.emplace(static_cast<double>(bytes_per_sec), burst_seconds_,
                        SteadyClock::now());
    }
}

void BandwidthController::set_task_limit(uint64_t task_id, uint64_t bytes_per_sec) {
    if (bytes_per_sec == 0) {
        per_task_.erase(task_id);
        return;
    }
    auto it = per_task_.find(task_id);
    if (it == per_task_.end()) {
        per_task_.emplace(task_id,
                          TokenBucket(static_cast<double>(bytes_per_sec),
                                      burst_seconds_, SteadyClock::now()));
    } else {
        it->second.configure(static_cast<double>(bytes_per_sec),
                             SteadyClock::now());
    }
}

void BandwidthController::remove_task(uint64_t task_id) {
    per_task_.erase(task_id);
}

bool BandwidthController::try_acquire(uint64_t task_id, uint64_t bytes,
                                      SteadyClock::time_point now) {
    TokenBucket *task_bucket = nullptr;
    auto it = per_task_.find(task_id);
    if (it != per_task_.end()) {
        task_bucket = &it->second;
    }
    if (global_ && !global_->can_acquire(bytes, now)) {
        return false;
    }
    if (task_bucket != nullptr && !task_bucket->can_acquire(bytes, now)) {
        return false;
    }
    if (global_) {
        global_->consume(bytes, now);
    }
    if (task_bucket != nullptr) {
        task_bucket->consume(bytes, now);
    }
    return true;
}

bool BandwidthController::can_acquire(uint64_t task_id, uint64_t bytes,
                                      SteadyClock::time_point now) const {
    if (global_ && !global_->can_acquire(bytes, now)) {
        return false;
    }
    auto it = per_task_.find(task_id);
    if (it != per_task_.end() && !it->second.can_acquire(bytes, now)) {
        return false;
    }
    return true;
}

SteadyClock::time_point BandwidthController::next_wakeup(
    SteadyClock::time_point now) const {
    SteadyClock::time_point wake = now + std::chrono::milliseconds(250);
    if (global_) {
        wake = std::min(wake, global_->next_available(1, now));
    }
    for (const auto &[id, bucket] : per_task_) {
        (void)id;
        wake = std::min(wake, bucket.next_available(1, now));
    }
    return wake;
}

} // namespace cpdm
