#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>

#include "common/result.hpp"

namespace cpdm {

/* Positional file writer used by the dedicated I/O thread. Every method must
 * be called from that thread (or while no other thread can touch the object)
 * because it owns the underlying OS handle. */
class DiskWriter {
public:
    explicit DiskWriter(std::filesystem::path part_path);
    ~DiskWriter();

    DiskWriter(const DiskWriter &) = delete;
    DiskWriter &operator=(const DiskWriter &) = delete;

    Result<void> allocate(uint64_t size);
    /* Opens an existing part file without truncating it (resume path). */
    Result<void> open_existing(uint64_t size);
    Result<void> write_at(uint64_t offset, const void *data, size_t len);
    Result<void> sync();
    Result<std::string> sha256();
    Result<void> publish(const std::filesystem::path &final_path, bool overwrite);

    void close();
    bool is_open() const;
    const std::filesystem::path &part_path() const { return part_path_; }

private:
#ifdef _WIN32
    void *handle_ = nullptr;
#else
    int fd_ = -1;
#endif
    std::filesystem::path part_path_;
    uint64_t size_ = 0;
};

} // namespace cpdm
