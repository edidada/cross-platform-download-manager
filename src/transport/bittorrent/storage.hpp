#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "common/result.hpp"
#include "storage/disk_writer.hpp"
#include "transport/bittorrent/torrent_meta.hpp"

namespace cpdm::bt {

/* Maps pieces onto one file or a multi-file part directory. All methods are
 * called from the torrent session thread. */
class TorrentStorage {
public:
    TorrentStorage(TorrentMeta meta, std::filesystem::path output_dir, bool overwrite);

    Result<void> prepare();
    Result<void> write_piece(size_t index, const char *data, size_t length);
    Result<void> sync();
    Result<void> publish();
    void close();
    void discard();

    const std::filesystem::path &final_root() const { return final_root_; }
    const std::filesystem::path &part_root() const { return part_root_; }
    bool multi_file() const { return !meta_.single_file; }
    /* True when at least one part file was created from scratch, meaning any
     * persisted piece bitmap is no longer trustworthy. */
    bool fresh() const { return fresh_; }

private:
    TorrentMeta meta_;
    std::filesystem::path output_dir_;
    bool overwrite_ = false;
    bool fresh_ = false;
    std::filesystem::path final_root_;
    std::filesystem::path part_root_;
    std::vector<std::unique_ptr<DiskWriter>> writers_;
};

} // namespace cpdm::bt
