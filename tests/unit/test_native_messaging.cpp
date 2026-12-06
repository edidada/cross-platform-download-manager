#include "common/native_messaging.hpp"
#include "test_framework.hpp"

#include <sstream>
#include <string>

using namespace cpdm;

TEST(native_messaging_round_trip) {
    std::stringstream stream;
    CHECK(write_native_message(stream, R"({"method":"cpdm.ping"})").ok());
    auto message = read_native_message(stream);
    CHECK(message.ok());
    CHECK_EQ(message.value(), std::string(R"({"method":"cpdm.ping"})"));
}

TEST(native_messaging_rejects_oversized_payloads) {
    std::stringstream stream;
    CHECK(write_native_message(stream, std::string(2048, 'x')).ok());
    auto message = read_native_message(stream, 1024);
    CHECK(!message.ok());
}

TEST(native_messaging_rejects_truncated_frames) {
    std::stringstream stream;
    CHECK(write_native_message(stream, "hello").ok());
    std::string data = stream.str();
    data.resize(data.size() - 2);
    std::stringstream truncated(data);
    auto message = read_native_message(truncated);
    CHECK(!message.ok());
}
