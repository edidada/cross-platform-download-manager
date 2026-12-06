#include "common/sha1.hpp"

#include <algorithm>
#include <cstring>

namespace cpdm {
namespace {

inline uint32_t rol(uint32_t value, uint32_t bits) {
    return (value << bits) | (value >> (32u - bits));
}

inline uint32_t load_be32(const uint8_t *p) {
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

} // namespace

Sha1::Sha1() { reset(); }

void Sha1::reset() {
    state_[0] = 0x67452301u;
    state_[1] = 0xefcdab89u;
    state_[2] = 0x98badcfeu;
    state_[3] = 0x10325476u;
    state_[4] = 0xc3d2e1f0u;
    buffer_len_ = 0;
    total_len_ = 0;
}

void Sha1::transform(const uint8_t *block) {
    uint32_t w[80];
    for (int i = 0; i < 16; ++i) {
        w[i] = load_be32(block + i * 4);
    }
    for (int i = 16; i < 80; ++i) {
        w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    }
    uint32_t a = state_[0];
    uint32_t b = state_[1];
    uint32_t c = state_[2];
    uint32_t d = state_[3];
    uint32_t e = state_[4];
    for (int i = 0; i < 80; ++i) {
        uint32_t f = 0;
        uint32_t k = 0;
        if (i < 20) {
            f = (b & c) | ((~b) & d);
            k = 0x5a827999u;
        } else if (i < 40) {
            f = b ^ c ^ d;
            k = 0x6ed9eba1u;
        } else if (i < 60) {
            f = (b & c) | (b & d) | (c & d);
            k = 0x8f1bbcdcu;
        } else {
            f = b ^ c ^ d;
            k = 0xca62c1d6u;
        }
        uint32_t temp = rol(a, 5) + f + e + k + w[i];
        e = d;
        d = c;
        c = rol(b, 30);
        b = a;
        a = temp;
    }
    state_[0] += a;
    state_[1] += b;
    state_[2] += c;
    state_[3] += d;
    state_[4] += e;
}

void Sha1::update(const void *data, size_t len) {
    const auto *bytes = static_cast<const uint8_t *>(data);
    total_len_ += len;
    while (len > 0) {
        size_t space = 64 - buffer_len_;
        size_t take = std::min(len, space);
        std::memcpy(buffer_ + buffer_len_, bytes, take);
        buffer_len_ += take;
        bytes += take;
        len -= take;
        if (buffer_len_ == 64) {
            transform(buffer_);
            buffer_len_ = 0;
        }
    }
}

std::array<uint8_t, 20> Sha1::finish() {
    uint64_t bit_len = total_len_ * 8u;
    uint8_t one = 0x80;
    update(&one, 1);
    uint8_t zero = 0;
    while (buffer_len_ != 56) {
        update(&zero, 1);
    }
    uint8_t length_bytes[8];
    for (int i = 0; i < 8; ++i) {
        length_bytes[i] = static_cast<uint8_t>(bit_len >> (56 - i * 8));
    }
    update(length_bytes, 8);

    std::array<uint8_t, 20> digest{};
    for (int i = 0; i < 5; ++i) {
        digest[static_cast<size_t>(i) * 4 + 0] = static_cast<uint8_t>(state_[i] >> 24);
        digest[static_cast<size_t>(i) * 4 + 1] = static_cast<uint8_t>(state_[i] >> 16);
        digest[static_cast<size_t>(i) * 4 + 2] = static_cast<uint8_t>(state_[i] >> 8);
        digest[static_cast<size_t>(i) * 4 + 3] = static_cast<uint8_t>(state_[i]);
    }
    return digest;
}

std::string Sha1::hex(const std::array<uint8_t, 20> &digest) {
    static const char *digits = "0123456789abcdef";
    std::string out;
    out.resize(40);
    for (size_t i = 0; i < digest.size(); ++i) {
        out[i * 2] = digits[digest[i] >> 4];
        out[i * 2 + 1] = digits[digest[i] & 0x0f];
    }
    return out;
}

std::array<uint8_t, 20> sha1_bytes(const void *data, size_t len) {
    Sha1 hash;
    hash.update(data, len);
    return hash.finish();
}

std::string sha1_hex(std::string_view data) {
    return Sha1::hex(sha1_bytes(data.data(), data.size()));
}

} // namespace cpdm
