#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace fd {

constexpr int64_t kWebIdleMs = 1800000;
constexpr int64_t kWebPauseHoldMs = 30000;
constexpr int64_t kWebSwapMs = 3000;
constexpr int64_t kWebCapIdleMs = 60000;
constexpr int64_t kWebTrashStillMs = 1000;
constexpr uint64_t kWebTrashArea = 1ull << 32;
constexpr int kWebLowBattery = 10;
constexpr size_t kWebSlowIps = 3;

extern const bool kWebUi;

constexpr bool web_in_root(const char* path, const char* root)
{
    if (!*root)
        return false;
    while (*root)
        if (*path++ != *root++)
            return false;
    if (*path++ != '/' || !*path || (path[0] == '.' && (!path[1] || (path[1] == '.' && !path[2]))))
        return false;
    for (; *path; path++)
        if (*path == '/')
            return false;
    return true;
}

void web_dev_spawn(const std::string& dev, std::string& exe, std::string& root);

struct WebWant {
    bool hold = false, run = false, radio = false;
    uint32_t opening = 0;
    std::string ip, dev, usb_ip, usb_dev, usb_host;
};

struct WebBrowser {
    uint32_t id = 0;
    std::string label;
    bool operator==(const WebBrowser& o) const { return id == o.id && label == o.label; }
};

struct WebPairAsk {
    uint32_t gen = 0;
    std::string label, ip, sas;
    bool reset = false;
    bool operator==(const WebPairAsk& o) const
    {
        return gen == o.gen && label == o.label && ip == o.ip && sas == o.sas && reset == o.reset;
    }
};

struct WebChange {
    std::string label, ip;
    uint32_t moved = 0, made = 0, trashed = 0;
    std::string uploading;
    uint32_t uploaded = 0;
    bool operator==(const WebChange& o) const
    {
        return label == o.label && ip == o.ip && moved == o.moved && made == o.made && trashed == o.trashed &&
               uploading == o.uploading && uploaded == o.uploaded;
    }
};

struct WebTrash {
    uint32_t entries = 0, files = 0, gone = 0;
    uint64_t bytes = 0, card = 0;
    uint32_t gen = 0;
    bool read = false, area = false;
    bool operator==(const WebTrash& o) const
    {
        return entries == o.entries && files == o.files && gone == o.gone && bytes == o.bytes && card == o.card &&
               gen == o.gen && read == o.read && area == o.area;
    }
};

struct WebNow {
    uint32_t gen = 0, play = 0, index = 0xFFFFFFFFu, dur_ms = 0, samples = 0;
    uint64_t track = 0;
    int64_t pos_ms = 0, at = 0;
    bool playing = false, shuffle = false, repeat = false, held = false;
    int volume = -1;
    std::string label;
    std::string_view in_browser_head() const { return label.empty() ? "in browser" : "in browser "; }
    std::string in_browser() const { return std::string(in_browser_head()) + label; }
    int64_t position_ms(int64_t now) const
    {
        int64_t p = std::max<int64_t>(0, pos_ms + (playing ? now - at : 0));
        return dur_ms ? std::min<int64_t>(p, dur_ms) : p;
    }
    bool operator==(const WebNow& o) const
    {
        return gen == o.gen && play == o.play && index == o.index && dur_ms == o.dur_ms && samples == o.samples &&
               track == o.track && playing == o.playing && shuffle == o.shuffle && repeat == o.repeat &&
               held == o.held && volume == o.volume && label == o.label;
    }
};

enum class WebCmd { Toggle, Play, Pause, Next, Prev, Seek, Shuffle, Repeat, Volume };

struct WebRemote {
    WebCmd cmd = WebCmd::Toggle;
    uint32_t seek_ms = 0;
    bool on = false;
    int32_t step = 0;
};

struct WebAnswer {
    bool ok = true;
    uint8_t code = 0;
    std::string text;
};

struct WebModel {
    std::string address, user, browser, usb_label;
    bool ready = false, running = false, latched = false, armed = false, slowed = false, unsaved = false,
         browsing = false, usb_made = false;
    int sessions = 0, tries = 0;
    int64_t wait = 0;
    std::vector<std::string> ips;
    std::vector<WebBrowser> browsers;
    WebPairAsk ask;
    int64_t used = -1;
    std::vector<WebChange> changes;
    WebTrash trash;
    bool data_low = false, trashed = false;
    WebNow now;
    bool operator==(const WebModel& o) const
    {
        return address == o.address && user == o.user && browser == o.browser && browsing == o.browsing &&
               usb_made == o.usb_made && usb_label == o.usb_label &&
               ready == o.ready && running == o.running && latched == o.latched && armed == o.armed &&
               slowed == o.slowed && unsaved == o.unsaved && sessions == o.sessions && tries == o.tries &&
               wait == o.wait && ips == o.ips &&
               browsers == o.browsers && ask == o.ask && used == o.used && changes == o.changes &&
               trash == o.trash && data_low == o.data_low && trashed == o.trashed && now == o.now;
    }
    bool operator!=(const WebModel& o) const { return !(*this == o); }
};

class WebSend {
public:
    virtual ~WebSend() {}
    virtual void arm() = 0;
    virtual void page(bool open) = 0;
    virtual void answer(uint32_t gen, bool ok, int64_t now) = 0;
    virtual void forget(uint32_t id, int64_t now) = 0;
    virtual void forget_all(int64_t now) = 0;
    virtual void drop_account(int64_t now) = 0;
    virtual void save() = 0;
    virtual WebAnswer empty_trash(const std::vector<uint64_t>& ids, uint64_t card) = 0;
    virtual WebAnswer restore_all() = 0;
    virtual std::vector<uint64_t> trash_ids(WebTrash& sum) = 0;
    virtual void remote(const WebRemote& r, int64_t now) = 0;
};

}
