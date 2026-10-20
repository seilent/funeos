#pragma once
#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "folders.h"
#include "artstore.h"
#include "index.h"
#include "persist.h"
#include "playlists.h"
#include "scan.h"
#include "search.h"

namespace fd {

uint64_t album_key(const Snapshot& s, uint32_t album);
std::vector<uint32_t> newest_albums(const Snapshot& s, const std::string& dir, size_t n);
std::vector<std::string> old_track_artists(const Snapshot& s, uint32_t track);
ArtistKeys artist_keys(const Snapshot& s);

struct Genre {
    uint32_t name, count;
    uint8_t section;
};

std::vector<Genre> genres(const Snapshot& s);
std::vector<uint32_t> genre_tracks(const Snapshot& s, uint32_t name);
std::vector<std::string> track_info(const Snapshot& s, uint32_t track, std::string& path);

class Library {
public:
    ~Library();
    bool start(const ScanOptions& o, Persist* persist, bool scan_now);
    void stop();
    void rescan();
    void hold(bool on);
    bool held() const { return holding_.load() && ack_.load() == gen_.load(); }
    pid_t tid() const { return tid_.load(); }
    int event_fd() const { return efd_; }
    std::shared_ptr<const Snapshot> take(std::vector<uint32_t>* newest = nullptr,
                                         std::shared_ptr<const Folders>* folders = nullptr,
                                         AlbumMoves* moves = nullptr,
                                         std::shared_ptr<const SearchIndex>* search = nullptr);
    std::shared_ptr<const PlaylistSet> take_playlists();
    bool take_done(ArtistKeys& out);
    bool scanning() const { return scanning_.load(); }
    int found() const { return found_.load(); }
    ScanStats last() const;

private:
    void run();
    void publish_lists(PlaylistSet set);
    void publish_index(const std::shared_ptr<const Snapshot>& s);

    ScanOptions o_;
    Persist* persist_ = nullptr;
    std::thread th_;
    mutable std::mutex mu_;
    std::condition_variable cv_;
    std::shared_ptr<const Snapshot> ready_;
    std::vector<uint32_t> newest_;
    std::shared_ptr<const Folders> folders_;
    std::shared_ptr<const SearchIndex> search_;
    AlbumMoves moves_;
    std::shared_ptr<const PlaylistSet> lists_;
    ScanStats last_;
    ArtistKeys done_;
    bool done_ready_ = false;
    bool quit_ = false, want_ = false, held_ = false;
    std::atomic<bool> cancel_{false};
    std::atomic<bool> scanning_{false};
    std::atomic<int> found_{0};
    std::atomic<bool> holding_{false};
    std::atomic<uint32_t> gen_{0}, ack_{0};
    std::atomic<pid_t> tid_{0};
    int efd_ = -1;
};

}
