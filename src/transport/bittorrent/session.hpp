#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "transport/bittorrent/torrent_meta.hpp"

namespace cpdm::bt {

struct TorrentCallbacks {
    std::function<void()> started;
    std::function<void(uint64_t downloaded)> progress;
    std::function<void(std::vector<uint32_t> verified, uint64_t downloaded)> durable;
    std::function<void()> completed;
    std::function<void(std::string code, std::string message)> failed;
    std::function<void(bool paused)> stopped;
};

/* One thread per torrent. The thread owns tracker announcements, peer sockets
 * and the part-file storage. Progress is reported through callbacks; callers
 * must marshal them onto their own event loop. */
class TorrentSession {
public:
    TorrentSession(TorrentMeta meta, std::filesystem::path output_dir,
                   bool overwrite, std::vector<bool> verified,
                   TorrentCallbacks callbacks);
    ~TorrentSession();

    TorrentSession(const TorrentSession &) = delete;
    TorrentSession &operator=(const TorrentSession &) = delete;

    void start();
    void request_stop(bool pause);
    void wait();

private:
    void run();
    bool stop_requested() const;
    bool paused() const;
    void sleep_interruptible(int milliseconds);
    void checkpoint(class TorrentStorage &storage, bool force);
    void fail(const std::string &code, const std::string &message);
    bool all_verified() const;
    uint64_t verified_bytes() const;

    TorrentMeta meta_;
    std::filesystem::path output_dir_;
    bool overwrite_ = false;
    std::vector<bool> verified_;
    std::vector<uint32_t> piece_attempts_;
    uint64_t downloaded_ = 0;
    TorrentCallbacks callbacks_;
    std::array<uint8_t, 20> peer_id_{};
    std::atomic<int> stop_mode_{0}; // 0 = run, 1 = pause, 2 = cancel
    std::thread thread_;
    std::chrono::steady_clock::time_point last_checkpoint_{};
};

} // namespace cpdm::bt
