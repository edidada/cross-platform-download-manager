#pragma once

#include <chrono>
#include <cstdint>
#include <ctime>

namespace cpdm {

inline int64_t unix_time_ms() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch())
        .count();
}

inline int64_t unix_time_s() {
    return static_cast<int64_t>(std::time(nullptr));
}

} // namespace cpdm
