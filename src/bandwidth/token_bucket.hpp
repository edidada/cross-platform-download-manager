#pragma once

#include <chrono>
#include <cstdint>
#include <map>
#include <optional>

namespace cpdm {

using SteadyClock = std::chrono::steady_clock;

/* Classic token bucket refilled from a monotonic clock. */
class TokenBucket {
public:
    TokenBucket() = default;
    TokenBucket(double rate_bytes_per_sec, double burst_seconds,
                SteadyClock::time_point now);

    void configure(double rate_bytes_per_sec, SteadyClock::time_point now);
    bool can_acquire(uint64_t bytes, SteadyClock::time_point now) const;
    void consume(uint64_t bytes, SteadyClock::time_point now);
    SteadyClock::time_point next_available(uint64_t bytes,
                                           SteadyClock::time_point now) const;
    double rate() const { return rate_; }

private:
    double current_tokens(SteadyClock::time_point now) const;

    double rate_ = 0.0;
    double capacity_ = 0.0;
    double tokens_ = 0.0;
    double burst_seconds_ = 0.2;
    SteadyClock::time_point last_{};
};

/* Layered limiter: a global bucket shared by every task plus an optional bucket
 * per task. A chunk is accepted only when both layers have tokens. */
class BandwidthController {
public:
    BandwidthController() = default;
    explicit BandwidthController(uint64_t global_limit_bytes_per_sec,
                                 uint32_t burst_ms = 200);

    void set_global_limit(uint64_t bytes_per_sec);
    void set_task_limit(uint64_t task_id, uint64_t bytes_per_sec);
    void remove_task(uint64_t task_id);

    bool try_acquire(uint64_t task_id, uint64_t bytes,
                     SteadyClock::time_point now);
    /* Non-consuming probe used to decide when a paused transfer may resume. */
    bool can_acquire(uint64_t task_id, uint64_t bytes,
                     SteadyClock::time_point now) const;
    bool has_global_limit() const { return global_.has_value(); }
    uint64_t global_limit() const { return global_limit_; }
    SteadyClock::time_point next_wakeup(SteadyClock::time_point now) const;

private:
    uint64_t global_limit_ = 0;
    double burst_seconds_ = 0.2;
    std::optional<TokenBucket> global_;
    std::map<uint64_t, TokenBucket> per_task_;
};

} // namespace cpdm
