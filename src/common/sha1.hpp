#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace cpdm {

/* FIPS 180-1 SHA-1. Used by the BitTorrent module for info-hash and piece
 * verification. */
class Sha1 {
public:
    Sha1();

    void reset();
    void update(const void *data, size_t len);
    std::array<uint8_t, 20> finish();

    static std::string hex(const std::array<uint8_t, 20> &digest);

private:
    void transform(const uint8_t *block);

    uint32_t state_[5]{};
    uint8_t buffer_[64]{};
    size_t buffer_len_ = 0;
    uint64_t total_len_ = 0;
};

std::array<uint8_t, 20> sha1_bytes(const void *data, size_t len);
std::string sha1_hex(std::string_view data);

} // namespace cpdm
