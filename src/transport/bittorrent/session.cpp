#include "transport/bittorrent/session.hpp"

#include "common/sha1.hpp"
#include "transport/bittorrent/peer.hpp"
#include "transport/bittorrent/storage.hpp"
#include "transport/bittorrent/tracker.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <random>

namespace cpdm::bt {
namespace {

std::array<uint8_t, 20> make_peer_id() {
    static const char alphabet[] = "0123456789abcdefghijklmnopqrstuvwxyz";
    std::mt19937 generator(std::random_device{}());
    std::uniform_int_distribution<int> distribution(0, 35);
    std::array<uint8_t, 20> id{};
    const char *prefix = "-CP0100-";
    std::memcpy(id.data(), prefix, 8);
    for (size_t i = 8; i < id.size(); ++i) {
        id[i] = static_cast<uint8_t>(alphabet[distribution(generator)]);
    }
    return id;
}

} // namespace

TorrentSession::TorrentSession(TorrentMeta meta, std::filesystem::path output_dir,
                               bool overwrite, std::vector<bool> verified,
                               TorrentCallbacks callbacks)
    : meta_(std::move(meta)),
      output_dir_(std::move(output_dir)),
      overwrite_(overwrite),
      verified_(std::move(verified)),
      callbacks_(std::move(callbacks)),
      peer_id_(make_peer_id()) {
    verified_.resize(meta_.piece_count(), false);
    piece_attempts_.assign(meta_.piece_count(), 0);
    downloaded_ = verified_bytes();
}

TorrentSession::~TorrentSession() {
    request_stop(false);
    wait();
}

void TorrentSession::start() {
    if (thread_.joinable()) {
        return;
    }
    thread_ = std::thread([this] { run(); });
}

void TorrentSession::request_stop(bool pause) {
    int expected = 0;
    int desired = pause ? 1 : 2;
    stop_mode_.compare_exchange_strong(expected, desired);
}

void TorrentSession::wait() {
    if (thread_.joinable()) {
        thread_.join();
    }
}

bool TorrentSession::stop_requested() const { return stop_mode_.load() != 0; }

bool TorrentSession::paused() const { return stop_mode_.load() == 1; }

void TorrentSession::sleep_interruptible(int milliseconds) {
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds);
    while (!stop_requested() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
}

bool TorrentSession::all_verified() const {
    return std::all_of(verified_.begin(), verified_.end(), [](bool value) { return value; });
}

uint64_t TorrentSession::verified_bytes() const {
    uint64_t total = 0;
    for (size_t index = 0; index < verified_.size(); ++index) {
        if (verified_[index]) {
            total += meta_.piece_size(index);
        }
    }
    return total;
}

void TorrentSession::fail(const std::string &code, const std::string &message) {
    if (callbacks_.failed) {
        callbacks_.failed(code, message);
    }
}

void TorrentSession::checkpoint(TorrentStorage &storage, bool force) {
    auto now = std::chrono::steady_clock::now();
    if (!force && now - last_checkpoint_ < std::chrono::seconds(2)) {
        return;
    }
    last_checkpoint_ = now;
    auto synced = storage.sync();
    if (!synced) {
        fail("IO", synced.error().message);
        return;
    }
    std::vector<uint32_t> verified;
    for (size_t index = 0; index < verified_.size(); ++index) {
        if (verified_[index]) {
            verified.push_back(static_cast<uint32_t>(index));
        }
    }
    if (callbacks_.durable) {
        callbacks_.durable(std::move(verified), downloaded_);
    }
}

void TorrentSession::run() {
    TorrentStorage storage(meta_, output_dir_, overwrite_);
    auto prepared = storage.prepare();
    if (!prepared) {
        fail("IO", prepared.error().message);
        return;
    }
    if (storage.fresh()) {
        // Part data was recreated; discard any persisted bitmap.
        std::fill(verified_.begin(), verified_.end(), false);
        std::fill(piece_attempts_.begin(), piece_attempts_.end(), 0);
        downloaded_ = 0;
    }
    last_checkpoint_ = std::chrono::steady_clock::now();
    if (stop_requested()) {
        storage.close();
        if (callbacks_.stopped) {
            callbacks_.stopped(paused());
        }
        return;
    }
    if (callbacks_.started) {
        callbacks_.started();
    }
    if (storage.fresh()) {
        checkpoint(storage, true);
    }

    tracker_announce(meta_, peer_id_, 6881, downloaded_,
                     meta_.total_size - downloaded_, "started");

    if (all_verified()) {
        checkpoint(storage, true);
        tracker_announce(meta_, peer_id_, 6881, downloaded_, 0, "completed");
        auto published = storage.publish();
        if (!published) {
            fail("PUBLISH", published.error().message);
            return;
        }
        if (callbacks_.completed) {
            callbacks_.completed();
        }
        return;
    }

    int tracker_failures = 0;
    int empty_rounds = 0;

    while (!stop_requested() && !all_verified()) {
        auto response = tracker_announce(meta_, peer_id_, 6881, downloaded_,
                                         meta_.total_size - downloaded_, "");
        if (!response) {
            ++tracker_failures;
            if (tracker_failures > 3) {
                fail("TRACKER", response.error().message);
                return;
            }
            sleep_interruptible(2000);
            continue;
        }
        tracker_failures = 0;

        if (response.value().peers.empty()) {
            ++empty_rounds;
            if (empty_rounds > 60) {
                fail("NO_PEERS", "tracker returned no peers");
                return;
            }
            sleep_interruptible(std::min(response.value().interval_seconds, 5) * 1000);
            continue;
        }

        bool progressed = false;
        for (const auto &endpoint : response.value().peers) {
            if (stop_requested() || all_verified()) {
                break;
            }
            PeerConnection peer(endpoint.host, endpoint.port, meta_.info_hash, peer_id_,
                                meta_.piece_count());
            peer.set_stop_predicate([this] { return stop_requested(); });
            if (!peer.connect() || !peer.handshake() || !peer.wait_until_unchoked()) {
                continue;
            }
            while (!stop_requested() && !all_verified()) {
                size_t piece = meta_.piece_count();
                for (size_t index = 0; index < verified_.size(); ++index) {
                    if (!verified_[index] && peer.has_piece(index)) {
                        piece = index;
                        break;
                    }
                }
                if (piece >= meta_.piece_count()) {
                    break;
                }
                auto data = peer.download_piece(piece, meta_.piece_size(piece));
                if (!data) {
                    break;
                }
                std::array<uint8_t, 20> actual =
                    sha1_bytes(data.value().data(), data.value().size());
                if (actual != meta_.pieces[piece]) {
                    ++piece_attempts_[piece];
                    if (piece_attempts_[piece] > 10) {
                        fail("PIECE_HASH", "too many invalid pieces");
                        return;
                    }
                    break;
                }
                auto written =
                    storage.write_piece(piece, data.value().data(), data.value().size());
                if (!written) {
                    fail("IO", written.error().message);
                    return;
                }
                verified_[piece] = true;
                downloaded_ += meta_.piece_size(piece);
                progressed = true;
                peer.send_have(piece);
                if (callbacks_.progress) {
                    callbacks_.progress(downloaded_);
                }
                checkpoint(storage, false);
            }
        }

        if (all_verified()) {
            break;
        }
        if (!progressed) {
            ++empty_rounds;
            if (empty_rounds > 60) {
                fail("NO_PEERS", "no peer made progress");
                return;
            }
        } else {
            empty_rounds = 0;
        }
        sleep_interruptible(
            std::min(response.value().interval_seconds, 5) * 1000);
    }

    if (stop_requested()) {
        checkpoint(storage, true);
        tracker_announce(meta_, peer_id_, 6881, downloaded_,
                         meta_.total_size - downloaded_, "stopped", 3000);
        storage.close();
        if (callbacks_.stopped) {
            callbacks_.stopped(paused());
        }
        return;
    }

    checkpoint(storage, true);
    tracker_announce(meta_, peer_id_, 6881, downloaded_, 0, "completed", 5000);
    auto published = storage.publish();
    if (!published) {
        fail("PUBLISH", published.error().message);
        return;
    }
    if (callbacks_.completed) {
        callbacks_.completed();
    }
}

} // namespace cpdm::bt
