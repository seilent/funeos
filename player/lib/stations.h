#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace fd {

class Persist;

constexpr const char* kStationsFile = "stations.m3u";
constexpr size_t kStationFileMax = 64 * 1024;
constexpr size_t kStationsMax = 512;
constexpr size_t kStationFilesMax = 64;
constexpr size_t kStationNameMax = 256;
constexpr size_t kStationUrlMax = 2048;

struct StationRow {
    std::string name, url;
    bool own = false, card = false;
    bool operator==(const StationRow& o) const
    {
        return name == o.name && url == o.url && own == o.own && card == o.card;
    }
};

struct StationSet {
    std::vector<StationRow> rows;
    bool unread = false;
    int find(const std::string& url) const;
    bool operator==(const StationSet& o) const { return rows == o.rows && unread == o.unread; }
};

enum class StationOp : uint8_t { Add, Rename, Change, Remove };
enum class StationEdit : uint8_t { Ok, Same, Full, Unreadable, Failed };

struct StationDone {
    StationOp op = StationOp::Add;
    StationEdit result = StationEdit::Failed;
    std::string name;
    uint32_t id = 0;
};

using StationClean = std::function<bool(const std::string& in, std::string& url, std::string& host)>;

std::string station_name(const std::string& s);
bool station_name_fits(const std::string& s);
uint64_t station_id(const std::string& url);
bool station_file(const std::string& name);
std::vector<StationRow> parse_stations(const std::vector<uint8_t>& raw, bool pls, const StationClean& clean);
StationSet read_stations(const std::string& root, const StationClean& clean);
StationEdit edit_stations(const std::string& root, StationOp op, const std::string& url, const std::string& name,
                          const StationClean& clean, const std::string& to = std::string());

class StationStore {
public:
    StationStore(Persist& persist, StationClean clean, std::function<void()> wake, bool card);
    void set_root(const std::string& root);
    const std::string& root() const { return root_; }
    void refresh();
    bool edit(StationOp op, const std::string& url, const std::string& name, uint32_t id, const std::string& to);
    bool take();
    std::vector<StationDone> take_done() { return std::exchange(done_, {}); }
    const std::shared_ptr<const StationSet>& set() const { return set_; }
    uint32_t rev() const { return rev_; }
    bool loaded() const { return loaded_; }

private:
    struct Out {
        std::mutex mu;
        std::shared_ptr<const StationSet> set;
        std::vector<StationDone> done;
        uint32_t gen = 0;
        std::function<void()> wake;
    };
    static void land(const std::shared_ptr<Out>& out, uint32_t gen, const std::string& root, const StationClean& clean,
                     bool card);
    static void told(const std::shared_ptr<Out>& out, StationDone d);

    Persist& persist_;
    const StationClean clean_;
    const bool card_;
    std::shared_ptr<Out> out_ = std::make_shared<Out>();
    std::shared_ptr<const StationSet> set_ = std::make_shared<const StationSet>();
    std::vector<StationDone> done_;
    std::string root_;
    uint32_t rev_ = 0;
    bool loaded_ = false;
};

class StationPlaces {
public:
    StationPlaces(Persist& persist, const StationClean& clean, const std::function<void()>& wake);
    void set_roots(const std::string& card, const std::string& inside);
    void refresh();
    bool edit(StationOp op, const std::string& url, const std::string& name, uint32_t id, const std::string& to);
    bool take();
    std::vector<StationDone> take_done() { return std::exchange(done_, {}); }
    size_t done() const { return done_.size(); }
    const StationSet& set() const { return *set_; }
    uint32_t rev() const { return rev_; }
    bool on_card() const { return !card_.root().empty(); }
    bool stored() const { return on_card() || !inside_.root().empty(); }
    bool loaded() const;

private:
    struct Asked {
        uint32_t key;
        int left;
        StationDone done;
        std::string twin;
    };
    bool join();
    void ended(StationStore& s);

    StationStore card_, inside_;
    std::shared_ptr<const StationSet> set_ = std::make_shared<const StationSet>();
    std::vector<Asked> asked_;
    std::vector<StationDone> done_;
    uint32_t rev_ = 0, key_ = 0, card_rev_ = 0, inside_rev_ = 0;
};

}
