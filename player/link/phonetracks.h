#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../audio/src/source.h"
#include "../lib/remote.h"
#include "../lib/tags.h"
#include "phonelist.h"

namespace fd {

class Persist;

constexpr const char* kPhoneTracksFile = "phonetracks.bin";
constexpr size_t kPhoneTracksCap = 512u << 10;
constexpr size_t kPhoneTracksHistory = 384u << 10;
constexpr int kPhoneTagSides = 3;
constexpr int kPhoneTagNice = 10;

struct PhoneTrack {
    PhoneItem item;
    std::string address;
    std::vector<std::string> cards, mbids;
    uint64_t used = 0;
    bool tagged = false;
    int32_t track_gain = kNoViewGain, album_gain = kNoViewGain;
    uint32_t track_peak = 0, album_peak = 0;
};

Format phone_format(const std::string& mime);

class PhoneTracks {
public:
    void attach(Persist* p, const std::string& data_dir);
    void load();
    bool fits(const std::string& address, const std::vector<PhoneItem>& items, const std::string& card,
              bool replace) const;
    std::vector<TrackView> views(const std::string& address, const std::vector<PhoneItem>& items) const;
    void put(const std::string& address, const std::vector<PhoneItem>& items, const std::string& card, bool replace);
    std::vector<uint64_t> revs(const std::vector<std::string>& paths) const;
    const PhoneTrack* find(const std::string& path) const;
    bool view(const std::string& path, TrackView& out) const;
    std::string path_of(uint64_t history_id) const;
    std::map<std::string, PhoneItem> items(const std::vector<std::string>& paths) const;
    void name(const std::string& card, const std::vector<std::string>& paths);
    void played(const std::string& path);
    void card_gone(const std::string& card);
    void tagged(const std::string& path, const Tags* t);
    void save();
    size_t bytes() const { return bytes_; }
    size_t count() const { return tracks_.size(); }
    uint64_t rev() const { return rev_; }

private:
    struct Entry {
        PhoneTrack t;
        size_t bytes = 0, ram = 0;
    };
    static std::vector<uint8_t> record(const PhoneTrack& t);
    static size_t ram_of(const std::string& path, const Entry& e);
    static void view_of(const std::string& path, const PhoneTrack& t, TrackView& out);
    PhoneTrack staged(const std::string& address, const PhoneItem& it, const std::string* card) const;
    void set(const std::string& path, Entry e);
    void drop_gone();
    void erase(std::map<std::string, Entry>::iterator it);
    void trim();

    Persist* persist_ = nullptr;
    std::string data_, path_;
    std::map<std::string, Entry> tracks_;
    std::map<uint64_t, std::string> ids_;
    size_t bytes_ = 0, ram_ = 0, hist_bytes_ = 0, hist_ram_ = 0;
    uint64_t stamp_ = 0, rev_ = 0;
    bool dirty_ = false, trim_owed_ = false;
    std::mutex gone_mu_;
    std::vector<std::string> gone_;
};

struct PhoneTagDone {
    std::string path;
    bool read = false;
    Tags tags;
};

class PhoneTagJob {
public:
    PhoneTagJob();
    ~PhoneTagJob();
    PhoneTagJob(const PhoneTagJob&) = delete;
    PhoneTagJob& operator=(const PhoneTagJob&) = delete;

    int fd() const { return efd_; }
    void ask(std::shared_ptr<fa::StreamSource> src, const std::string& path, Format f, bool first);
    bool asked(const std::string& path) const;
    void keep(const std::vector<std::string>& paths);
    bool take(PhoneTagDone& out);

private:
    struct Ask {
        std::shared_ptr<fa::StreamSource> src;
        std::string path;
        Format format = Format::None;
    };
    void run();

    int efd_ = -1;
    mutable std::mutex mu_;
    std::condition_variable cv_;
    std::deque<Ask> asks_;
    std::deque<PhoneTagDone> done_;
    std::string running_;
    std::atomic<bool> stop_{false};
    bool quit_ = false, bumped_ = false;
    std::thread th_;
};

}
