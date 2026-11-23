#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace fd {

constexpr int64_t kWebIdleMs = 1800000;
constexpr int64_t kWebCapIdleMs = 60000;
constexpr int64_t kWebTrashStillMs = 1000;
constexpr int kWebLowBattery = 10;
constexpr size_t kWebSlowIps = 3;

extern const bool kWebUi;

void web_dev_spawn(const std::string& dev, std::string& exe, std::string& root);

struct WebWant {
    bool hold = false, run = false;
    uint32_t opening = 0;
    std::string ip;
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
    bool read = false;
    bool operator==(const WebTrash& o) const
    {
        return entries == o.entries && files == o.files && gone == o.gone && bytes == o.bytes && card == o.card &&
               gen == o.gen && read == o.read;
    }
};

struct WebAnswer {
    bool ok = true;
    uint8_t code = 0;
    std::string text;
};

struct WebModel {
    std::string address, user, browser;
    bool ready = false, running = false, armed = false, slowed = false, unsaved = false;
    int sessions = 0, tries = 0;
    int64_t wait = 0;
    std::vector<std::string> ips;
    std::vector<WebBrowser> browsers;
    WebPairAsk ask;
    int64_t used = -1;
    std::vector<WebChange> changes;
    WebTrash trash;
    bool data_low = false, trashed = false;
    bool operator==(const WebModel& o) const
    {
        return address == o.address && user == o.user && browser == o.browser && ready == o.ready &&
               running == o.running && armed == o.armed && slowed == o.slowed && unsaved == o.unsaved &&
               sessions == o.sessions && tries == o.tries && wait == o.wait && ips == o.ips &&
               browsers == o.browsers && ask == o.ask && used == o.used && changes == o.changes &&
               trash == o.trash && data_low == o.data_low && trashed == o.trashed;
    }
    bool operator!=(const WebModel& o) const { return !(*this == o); }
};

class WebSend {
public:
    virtual ~WebSend() {}
    virtual void arm(int64_t now) = 0;
    virtual void answer(uint32_t gen, bool ok, int64_t now) = 0;
    virtual void forget(uint32_t id, int64_t now) = 0;
    virtual void forget_all(int64_t now) = 0;
    virtual void drop_account(int64_t now) = 0;
    virtual void save() = 0;
    virtual WebAnswer empty_trash(const std::vector<uint32_t>& ids, uint64_t card) = 0;
    virtual WebAnswer restore_all() = 0;
    virtual std::vector<uint32_t> trash_ids(WebTrash& sum) = 0;
};

}
