#include "retry/retry_policy.hpp"

#include <algorithm>
#include <random>

#include <curl/curl.h>

namespace cpdm {
namespace {

int jitter_ms() {
    static thread_local std::mt19937 rng(std::random_device{}());
    std::uniform_int_distribution<int> dist(0, 250);
    return dist(rng);
}

int exponential_delay_ms(int attempt) {
    int shift = std::clamp(attempt, 0, 10);
    int base = 500 * (1 << shift);
    return std::min(base, 30000) + jitter_ms();
}

RetryDecision retry_or_fail(int attempt, int max_retries, int delay_ms) {
    if (attempt >= max_retries) {
        return RetryDecision{RetryAction::Fatal, 0};
    }
    return RetryDecision{RetryAction::Retry, delay_ms};
}

} // namespace

RetryDecision classify_http(int status, std::optional<int> retry_after_seconds,
                            int attempt, int max_retries) {
    if (status == 401 || status == 403) {
        return RetryDecision{RetryAction::FatalAuth, 0};
    }
    if (status == 404 || status == 410) {
        return RetryDecision{RetryAction::Fatal, 0};
    }
    if (status == 416 || status == 206) {
        return RetryDecision{RetryAction::Restart, 0};
    }
    if (status == 408 || status == 425 || status == 429 || status == 503) {
        int delay = exponential_delay_ms(attempt);
        if (retry_after_seconds.has_value() && *retry_after_seconds >= 0) {
            delay = std::clamp(*retry_after_seconds * 1000, 0, 300000);
        }
        delay += jitter_ms();
        return retry_or_fail(attempt, max_retries, delay);
    }
    if (status >= 500) {
        return retry_or_fail(attempt, max_retries, exponential_delay_ms(attempt));
    }
    if (status >= 400) {
        return RetryDecision{RetryAction::Fatal, 0};
    }
    if (status >= 300) {
        return RetryDecision{RetryAction::Restart, 0};
    }
    return RetryDecision{RetryAction::Fatal, 0};
}

RetryDecision classify_curl(int curl_code, int attempt, int max_retries) {
    switch (curl_code) {
    case CURLE_COULDNT_RESOLVE_HOST:
    case CURLE_COULDNT_CONNECT:
    case CURLE_OPERATION_TIMEDOUT:
    case CURLE_SEND_ERROR:
    case CURLE_RECV_ERROR:
    case CURLE_GOT_NOTHING:
    case CURLE_PARTIAL_FILE:
    case CURLE_HTTP2:
    case CURLE_HTTP2_STREAM:
    case CURLE_AGAIN:
        return retry_or_fail(attempt, max_retries, exponential_delay_ms(attempt));
    case CURLE_PEER_FAILED_VERIFICATION:
    case CURLE_SSL_CACERT_BADFILE:
    case CURLE_SSL_CONNECT_ERROR:
    case CURLE_SSL_CERTPROBLEM:
        return RetryDecision{RetryAction::Fatal, 0};
    case CURLE_UNSUPPORTED_PROTOCOL:
    case CURLE_URL_MALFORMAT:
    case CURLE_TOO_MANY_REDIRECTS:
        return RetryDecision{RetryAction::Fatal, 0};
    default:
        return retry_or_fail(attempt, max_retries, exponential_delay_ms(attempt));
    }
}

} // namespace cpdm
