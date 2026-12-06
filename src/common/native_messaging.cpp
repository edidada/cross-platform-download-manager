#include "common/native_messaging.hpp"

#include <array>
#include <cstdint>

namespace cpdm {

Result<std::string> read_native_message(std::istream &input, size_t max_bytes) {
    std::array<unsigned char, 4> header{};
    input.read(reinterpret_cast<char *>(header.data()), 4);
    if (input.gcount() == 0) {
        return make_error(ErrorCode::Conflict, "end of native messaging stream");
    }
    if (input.gcount() != 4) {
        return make_error(ErrorCode::InvalidArgument,
                          "truncated native messaging header");
    }
    uint32_t length = static_cast<uint32_t>(header[0]) |
                      (static_cast<uint32_t>(header[1]) << 8) |
                      (static_cast<uint32_t>(header[2]) << 16) |
                      (static_cast<uint32_t>(header[3]) << 24);
    if (length > max_bytes) {
        return make_error(ErrorCode::InvalidArgument,
                          "native messaging payload exceeds the size limit");
    }
    std::string message(length, '\0');
    if (length > 0) {
        input.read(message.data(), static_cast<std::streamsize>(length));
        if (static_cast<size_t>(input.gcount()) != length) {
            return make_error(ErrorCode::InvalidArgument,
                              "truncated native messaging payload");
        }
    }
    return message;
}

Result<void> write_native_message(std::ostream &output, std::string_view message) {
    if (message.size() > 0x7fffffffu) {
        return make_error(ErrorCode::InvalidArgument,
                          "native messaging payload exceeds the size limit");
    }
    uint32_t length = static_cast<uint32_t>(message.size());
    std::array<unsigned char, 4> header{
        static_cast<unsigned char>(length & 0xff),
        static_cast<unsigned char>((length >> 8) & 0xff),
        static_cast<unsigned char>((length >> 16) & 0xff),
        static_cast<unsigned char>((length >> 24) & 0xff)};
    output.write(reinterpret_cast<const char *>(header.data()), 4);
    if (!message.empty()) {
        output.write(message.data(), static_cast<std::streamsize>(message.size()));
    }
    output.flush();
    if (!output) {
        return make_error(ErrorCode::Io, "cannot write native messaging frame");
    }
    return Result<void>();
}

} // namespace cpdm
