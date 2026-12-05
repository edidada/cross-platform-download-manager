#include "retry/retry_policy.hpp"
#include "test_framework.hpp"

#include <curl/curl.h>

using namespace cpdm;

TEST(retry_http_classification) {
    CHECK(classify_http(401, std::nullopt, 0, 5).action == RetryAction::FatalAuth);
    CHECK(classify_http(403, std::nullopt, 0, 5).action == RetryAction::FatalAuth);
    CHECK(classify_http(404, std::nullopt, 0, 5).action == RetryAction::Fatal);
    CHECK(classify_http(416, std::nullopt, 0, 5).action == RetryAction::Restart);
    CHECK(classify_http(429, std::nullopt, 0, 5).action == RetryAction::Retry);
    CHECK(classify_http(503, std::nullopt, 0, 5).action == RetryAction::Retry);
    CHECK(classify_http(500, std::nullopt, 0, 5).action == RetryAction::Retry);
    CHECK(classify_http(400, std::nullopt, 0, 5).action == RetryAction::Fatal);
}

TEST(retry_respects_retry_after) {
    auto decision = classify_http(429, 2, 0, 5);
    CHECK(decision.action == RetryAction::Retry);
    CHECK(decision.delay_ms >= 2000);
    CHECK(decision.delay_ms <= 2260);
}

TEST(retry_stops_after_max_attempts) {
    CHECK(classify_http(503, std::nullopt, 5, 5).action == RetryAction::Fatal);
    CHECK(classify_curl(CURLE_OPERATION_TIMEDOUT, 5, 5).action == RetryAction::Fatal);
    CHECK(classify_curl(CURLE_OPERATION_TIMEDOUT, 1, 5).action == RetryAction::Retry);
}

TEST(retry_curl_classification) {
    CHECK(classify_curl(CURLE_COULDNT_CONNECT, 0, 5).action == RetryAction::Retry);
    CHECK(classify_curl(CURLE_RECV_ERROR, 0, 5).action == RetryAction::Retry);
    CHECK(classify_curl(CURLE_PEER_FAILED_VERIFICATION, 0, 5).action ==
          RetryAction::Fatal);
    CHECK(classify_curl(CURLE_URL_MALFORMAT, 0, 5).action == RetryAction::Fatal);
}
