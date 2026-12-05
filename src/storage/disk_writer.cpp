#include "storage/disk_writer.hpp"

#include "common/sha256.hpp"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <system_error>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>

#if defined(__linux__)
#include <sys/stat.h>
#endif

#include <sys/types.h>
#endif

namespace cpdm {
namespace {

#ifdef _WIN32
std::string win_error(DWORD code) {
    char *buffer = nullptr;
    DWORD len = FormatMessageA(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, code, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        reinterpret_cast<LPSTR>(&buffer), 0, nullptr);
    std::string message;
    if (len != 0 && buffer != nullptr) {
        message.assign(buffer, len);
    }
    if (buffer != nullptr) {
        LocalFree(buffer);
    }
    while (!message.empty() && (message.back() == '\r' || message.back() == '\n')) {
        message.pop_back();
    }
    if (message.empty()) {
        message = "windows error " + std::to_string(code);
    }
    return message;
}
#else
std::string posix_error(int code) {
    return std::string(std::strerror(code));
}
#endif

Result<void> make_parent_dirs(const std::filesystem::path &path) {
    std::error_code ec;
    auto parent = path.parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
        if (ec) {
            return make_error(ErrorCode::Io,
                              "cannot create directory " + parent.string() + ": " + ec.message());
        }
    }
    return Result<void>();
}

} // namespace

DiskWriter::DiskWriter(std::filesystem::path part_path)
    : part_path_(std::move(part_path)) {}

DiskWriter::~DiskWriter() { close(); }

bool DiskWriter::is_open() const {
#ifdef _WIN32
    return handle_ != nullptr;
#else
    return fd_ >= 0;
#endif
}

void DiskWriter::close() {
#ifdef _WIN32
    if (handle_ != nullptr) {
        FlushFileBuffers(static_cast<HANDLE>(handle_));
        CloseHandle(static_cast<HANDLE>(handle_));
        handle_ = nullptr;
    }
#else
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
#endif
}

Result<void> DiskWriter::allocate(uint64_t size) {
    close();
    auto dirs = make_parent_dirs(part_path_);
    if (!dirs) {
        return dirs.error();
    }
#ifdef _WIN32
    HANDLE handle = CreateFileW(part_path_.wstring().c_str(),
                                GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                                CREATE_ALWAYS,
                                FILE_ATTRIBUTE_NORMAL | FILE_FLAG_RANDOM_ACCESS, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        return make_error(ErrorCode::Io,
                          "cannot open " + part_path_.string() + ": " +
                              win_error(GetLastError()));
    }
    handle_ = handle;
    if (size > 0) {
        LARGE_INTEGER position{};
        position.QuadPart = static_cast<LONGLONG>(size);
        if (!SetFilePointerEx(handle, position, nullptr, FILE_BEGIN) ||
            !SetEndOfFile(handle)) {
            DWORD code = GetLastError();
            close();
            return make_error(ErrorCode::Io,
                              "cannot allocate " + part_path_.string() + ": " +
                                  win_error(code));
        }
    }
    size_ = size;
    return Result<void>();
#else
    int flags = O_RDWR | O_CREAT | O_TRUNC;
#ifdef O_CLOEXEC
    flags |= O_CLOEXEC;
#endif
    int fd = ::open(part_path_.string().c_str(), flags, 0644);
    if (fd < 0) {
        return make_error(ErrorCode::Io,
                          "cannot open " + part_path_.string() + ": " +
                              posix_error(errno));
    }
    fd_ = fd;
    if (size > 0) {
        bool allocated = false;
#if defined(__linux__)
        int rc = ::posix_fallocate(fd_, 0, static_cast<off_t>(size));
        if (rc == 0) {
            allocated = true;
        } else if (rc != EOPNOTSUPP && rc != ENOSYS && rc != EINVAL) {
            close();
            return make_error(ErrorCode::Io,
                              "cannot allocate " + part_path_.string() + ": " +
                                  posix_error(rc));
        }
#endif
        if (!allocated) {
            if (::ftruncate(fd_, static_cast<off_t>(size)) != 0) {
                int err = errno;
                close();
                return make_error(ErrorCode::Io,
                                  "cannot resize " + part_path_.string() + ": " +
                                      posix_error(err));
            }
        } else if (::ftruncate(fd_, static_cast<off_t>(size)) != 0) {
            int err = errno;
            close();
            return make_error(ErrorCode::Io,
                              "cannot resize " + part_path_.string() + ": " +
                                  posix_error(err));
        }
    }
    size_ = size;
    return Result<void>();
#endif
}

Result<void> DiskWriter::open_existing(uint64_t size) {
    close();
    auto dirs = make_parent_dirs(part_path_);
    if (!dirs) {
        return dirs.error();
    }
#ifdef _WIN32
    HANDLE handle = CreateFileW(part_path_.wstring().c_str(),
                                GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                                OPEN_EXISTING,
                                FILE_ATTRIBUTE_NORMAL | FILE_FLAG_RANDOM_ACCESS, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        return make_error(ErrorCode::Io,
                          "cannot open " + part_path_.string() + ": " +
                              win_error(GetLastError()));
    }
    handle_ = handle;
#else
    int flags = O_RDWR;
#ifdef O_CLOEXEC
    flags |= O_CLOEXEC;
#endif
    int fd = ::open(part_path_.string().c_str(), flags, 0644);
    if (fd < 0) {
        return make_error(ErrorCode::Io,
                          "cannot open " + part_path_.string() + ": " +
                              posix_error(errno));
    }
    fd_ = fd;
#endif
    size_ = size;
    return Result<void>();
}

Result<void> DiskWriter::write_at(uint64_t offset, const void *data, size_t len) {
    if (!is_open()) {
        return make_error(ErrorCode::Io, "disk writer is not open");
    }
    const auto *bytes = static_cast<const char *>(data);
    size_t written = 0;
#ifdef _WIN32
    HANDLE handle = static_cast<HANDLE>(handle_);
    while (written < len) {
        OVERLAPPED overlapped{};
        uint64_t position = offset + written;
        overlapped.Offset = static_cast<DWORD>(position & 0xffffffffu);
        overlapped.OffsetHigh = static_cast<DWORD>(position >> 32);
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(len - written, 1u << 20));
        DWORD done = 0;
        if (!WriteFile(handle, bytes + written, chunk, &done, &overlapped)) {
            DWORD code = GetLastError();
            if (code == ERROR_IO_PENDING) {
                if (!GetOverlappedResult(handle, &overlapped, &done, TRUE)) {
                    return make_error(ErrorCode::Io,
                                      "write at " + std::to_string(position) +
                                          " failed: " + win_error(GetLastError()));
                }
            } else {
                return make_error(ErrorCode::Io,
                                  "write at " + std::to_string(position) +
                                      " failed: " + win_error(code));
            }
        }
        if (done == 0) {
            return make_error(ErrorCode::Io, "short write at " + std::to_string(position));
        }
        written += done;
    }
#else
    while (written < len) {
        uint64_t position = offset + written;
        ssize_t n = ::pwrite(fd_, bytes + written, std::min<size_t>(len - written, 1u << 20),
                             static_cast<off_t>(position));
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return make_error(ErrorCode::Io,
                              "write at " + std::to_string(position) +
                                  " failed: " + posix_error(errno));
        }
        if (n == 0) {
            return make_error(ErrorCode::Io, "short write at " + std::to_string(position));
        }
        written += static_cast<size_t>(n);
    }
#endif
    if (offset + len > size_) {
        size_ = offset + len;
    }
    return Result<void>();
}

Result<void> DiskWriter::sync() {
    if (!is_open()) {
        return make_error(ErrorCode::Io, "disk writer is not open");
    }
#ifdef _WIN32
    if (!FlushFileBuffers(static_cast<HANDLE>(handle_))) {
        return make_error(ErrorCode::Io,
                          "flush failed: " + win_error(GetLastError()));
    }
#else
    if (::fsync(fd_) != 0) {
        return make_error(ErrorCode::Io, "fsync failed: " + posix_error(errno));
    }
#endif
    return Result<void>();
}

Result<std::string> DiskWriter::sha256() {
    if (!is_open()) {
        return make_error(ErrorCode::Io, "disk writer is not open");
    }
    Sha256 hash;
    char buffer[64 * 1024];
    uint64_t offset = 0;
    while (offset < size_) {
        size_t want = static_cast<size_t>(std::min<uint64_t>(sizeof(buffer), size_ - offset));
#ifdef _WIN32
        OVERLAPPED overlapped{};
        overlapped.Offset = static_cast<DWORD>(offset & 0xffffffffu);
        overlapped.OffsetHigh = static_cast<DWORD>(offset >> 32);
        DWORD read = 0;
        if (!ReadFile(static_cast<HANDLE>(handle_), buffer, static_cast<DWORD>(want), &read,
                      &overlapped)) {
            DWORD code = GetLastError();
            if (code == ERROR_IO_PENDING) {
                if (!GetOverlappedResult(static_cast<HANDLE>(handle_), &overlapped, &read,
                                         TRUE)) {
                    return make_error(ErrorCode::Io,
                                      "read failed: " + win_error(GetLastError()));
                }
            } else {
                return make_error(ErrorCode::Io, "read failed: " + win_error(code));
            }
        }
        if (read == 0) {
            break;
        }
        hash.update(buffer, read);
        offset += read;
#else
        ssize_t n = ::pread(fd_, buffer, want, static_cast<off_t>(offset));
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return make_error(ErrorCode::Io, "read failed: " + posix_error(errno));
        }
        if (n == 0) {
            break;
        }
        hash.update(buffer, static_cast<size_t>(n));
        offset += static_cast<uint64_t>(n);
#endif
    }
    return Sha256::hex(hash.finish());
}

Result<void> DiskWriter::publish(const std::filesystem::path &final_path, bool overwrite) {
    std::error_code ec;
    if (!overwrite && std::filesystem::exists(final_path, ec)) {
        return make_error(ErrorCode::Conflict,
                          "target file already exists: " + final_path.string());
    }
    auto dirs = make_parent_dirs(final_path);
    if (!dirs) {
        return dirs.error();
    }
#ifdef _WIN32
    if (is_open()) {
        if (!FlushFileBuffers(static_cast<HANDLE>(handle_))) {
            return make_error(ErrorCode::Io,
                              "flush failed: " + win_error(GetLastError()));
        }
        CloseHandle(static_cast<HANDLE>(handle_));
        handle_ = nullptr;
    }
    DWORD flags = MOVEFILE_WRITE_THROUGH;
    if (overwrite) {
        flags |= MOVEFILE_REPLACE_EXISTING;
    }
    if (!MoveFileExW(part_path_.wstring().c_str(), final_path.wstring().c_str(), flags)) {
        return make_error(ErrorCode::Io,
                          "publish failed: " + win_error(GetLastError()));
    }
#else
    if (is_open()) {
        if (::fsync(fd_) != 0) {
            return make_error(ErrorCode::Io, "fsync failed: " + posix_error(errno));
        }
        ::close(fd_);
        fd_ = -1;
    }
    if (::rename(part_path_.string().c_str(), final_path.string().c_str()) != 0) {
        return make_error(ErrorCode::Io,
                          "publish failed: " + posix_error(errno));
    }
    auto parent = final_path.parent_path();
#ifdef O_DIRECTORY
    int dir_fd = ::open(parent.string().c_str(), O_RDONLY | O_DIRECTORY);
#else
    int dir_fd = -1;
#endif
    if (dir_fd >= 0) {
        ::fsync(dir_fd);
        ::close(dir_fd);
    }
#endif
    return Result<void>();
}

} // namespace cpdm
