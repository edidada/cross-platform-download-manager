#pragma once

#include <cstdint>
#include <optional>

namespace cpdm {

enum class RetryAction {
    Retry,      // back off and try the same request again
    Restart,    // resource changed or range is inconsistent: restart from zero
    FatalAuth,  // credentials/authorization problem: stop blind retries
    Fatal       // permanent failure
};

struct RetryDecision {
    RetryAction action = RetryAction::Fatal;
    int delay_ms = 0;
};

/* Classifies a completed HTTP response. `attempt` counts previous retries. */
RetryDecision classify_http(int status, std::optional<int> retry_after_seconds,
                            int attempt, int max_retries);

/* Classifies a libcurl transport error code (CURLE_*). */
RetryDecision classify_curl(int curl_code, int attempt, int max_retries);

} // namespace cpdm
