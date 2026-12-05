#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace cpdm {

/* Minimal streaming SHA-256 implementation (FIPS 180-4). */
class Sha256 {
public:
    Sha256();

    void reset();
    void update(const void *data, size_t len);
    std::array<uint8_t, 32> finish();

    static std::string hex(const std::array<uint8_t, 32> &digest);
    static std::string hex_from_bytes(const void *data, size_t len);

private:
    void transform(const uint8_t *block);

    uint32_t state_[8]{};
    uint8_t buffer_[64]{};
    size_t buffer_len_ = 0;
    uint64_t total_len_ = 0;
};

std::string sha256_hex(std::string_view data);

} // namespace cpdm
