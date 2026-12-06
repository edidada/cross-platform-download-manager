#include "transport/bittorrent/storage.hpp"

#include <algorithm>
#include <system_error>

namespace cpdm::bt {

TorrentStorage::TorrentStorage(TorrentMeta meta, std::filesystem::path output_dir,
                               bool overwrite)
    : meta_(std::move(meta)),
      output_dir_(std::move(output_dir)),
      overwrite_(overwrite) {}

Result<void> TorrentStorage::prepare() {
    final_root_ = output_dir_ / meta_.name;
    part_root_ = final_root_;
    part_root_ += ".part";

    std::error_code ec;
    if (meta_.single_file) {
        writers_.clear();
        writers_.push_back(std::make_unique<DiskWriter>(part_root_));
        if (std::filesystem::exists(part_root_, ec)) {
            auto opened = writers_.back()->open_existing(meta_.files.front().length);
            if (!opened) {
                return opened.error();
            }
        } else {
            fresh_ = true;
            auto allocated = writers_.back()->allocate(meta_.files.front().length);
            if (!allocated) {
                return allocated.error();
            }
        }
        return Result<void>();
    }

    std::filesystem::create_directories(part_root_, ec);
    if (ec) {
        return make_error(ErrorCode::Io,
                          "cannot create torrent part directory: " + ec.message());
    }
    writers_.clear();
    for (const auto &file : meta_.files) {
        auto writer = std::make_unique<DiskWriter>(part_root_ / file.path);
        if (std::filesystem::exists(part_root_ / file.path, ec)) {
            auto opened = writer->open_existing(file.length);
            if (!opened) {
                return opened.error();
            }
        } else {
            fresh_ = true;
            auto allocated = writer->allocate(file.length);
            if (!allocated) {
                return allocated.error();
            }
        }
        writers_.push_back(std::move(writer));
    }
    return Result<void>();
}

Result<void> TorrentStorage::write_piece(size_t index, const char *data, size_t length) {
    if (index >= meta_.piece_count()) {
        return make_error(ErrorCode::InvalidArgument, "piece index out of range");
    }
    if (length != meta_.piece_size(index)) {
        return make_error(ErrorCode::InvalidArgument, "piece length mismatch");
    }
    const uint64_t piece_begin = static_cast<uint64_t>(index) * meta_.piece_length;
    const uint64_t piece_end = piece_begin + length;
    for (size_t file_index = 0; file_index < meta_.files.size(); ++file_index) {
        const auto &file = meta_.files[file_index];
        if (file.length == 0) {
            continue;
        }
        const uint64_t file_begin = file.offset;
        const uint64_t file_end = file.offset + file.length;
        const uint64_t begin = std::max(piece_begin, file_begin);
        const uint64_t end = std::min(piece_end, file_end);
        if (begin >= end) {
            continue;
        }
        const size_t source_offset = static_cast<size_t>(begin - piece_begin);
        auto written = writers_[file_index]->write_at(
            begin - file_begin, data + source_offset, static_cast<size_t>(end - begin));
        if (!written) {
            return written.error();
        }
    }
    return Result<void>();
}

Result<void> TorrentStorage::sync() {
    for (auto &writer : writers_) {
        auto result = writer->sync();
        if (!result) {
            return result.error();
        }
    }
    return Result<void>();
}

Result<void> TorrentStorage::publish() {
    if (meta_.single_file) {
        if (writers_.empty()) {
            return make_error(ErrorCode::Internal, "storage was not prepared");
        }
        return writers_.front()->publish(final_root_, overwrite_);
    }
    auto synced = sync();
    if (!synced) {
        return synced.error();
    }
    for (auto &writer : writers_) {
        writer->close();
    }
    std::error_code ec;
    if (std::filesystem::exists(final_root_, ec)) {
        if (!overwrite_) {
            return make_error(ErrorCode::Conflict,
                              "torrent target already exists: " + final_root_.string());
        }
        std::filesystem::remove_all(final_root_, ec);
        if (ec) {
            return make_error(ErrorCode::Io,
                              "cannot replace torrent target: " + ec.message());
        }
    }
    std::filesystem::create_directories(final_root_.parent_path(), ec);
    if (ec) {
        return make_error(ErrorCode::Io, "cannot create output directory: " + ec.message());
    }
    std::filesystem::rename(part_root_, final_root_, ec);
    if (ec) {
        return make_error(ErrorCode::Io, "cannot publish torrent: " + ec.message());
    }
    return Result<void>();
}

void TorrentStorage::close() {
    for (auto &writer : writers_) {
        writer->close();
    }
}

void TorrentStorage::discard() {
    close();
    std::error_code ec;
    std::filesystem::remove_all(part_root_, ec);
}

} // namespace cpdm::bt
