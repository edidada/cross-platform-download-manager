#include "bandwidth/token_bucket.hpp"
#include "test_framework.hpp"

#include <chrono>

using namespace cpdm;
using namespace std::chrono;

TEST(token_bucket_initial_burst_and_refill) {
    auto now = SteadyClock::now();
    TokenBucket bucket(100000.0, 1.0, now);
    constexpr uint64_t burst = 128 * 1024; // minimum burst floor
    CHECK(bucket.can_acquire(burst, now));
    bucket.consume(burst, now);
    CHECK(!bucket.can_acquire(1, now));
    auto later = now + seconds(1);
    CHECK(bucket.can_acquire(100000, later));
    CHECK(!bucket.can_acquire(200000, later));
}

TEST(token_bucket_unlimited_rate) {
    auto now = SteadyClock::now();
    TokenBucket bucket(0.0, 1.0, now);
    CHECK(bucket.can_acquire(1ull << 40, now));
    bucket.consume(1ull << 40, now);
    CHECK(bucket.can_acquire(1ull << 40, now));
}

TEST(bandwidth_global_layer) {
    auto now = SteadyClock::now();
    BandwidthController controller(1000);
    CHECK(controller.has_global_limit());
    CHECK(controller.try_acquire(1, 128 * 1024, now));
    CHECK(!controller.try_acquire(1, 1, now));
    auto wake = controller.next_wakeup(now);
    CHECK(wake > now);
    CHECK(wake <= now + seconds(2));
}

TEST(bandwidth_task_layer) {
    auto now = SteadyClock::now();
    BandwidthController controller(0);
    controller.set_task_limit(7, 1000);
    CHECK(controller.try_acquire(7, 128 * 1024, now));
    CHECK(!controller.can_acquire(7, 1000, now));
    CHECK(controller.can_acquire(8, 1000, now)); // other tasks are unlimited
    controller.remove_task(7);
    CHECK(controller.can_acquire(7, 1ull << 30, now));
}
