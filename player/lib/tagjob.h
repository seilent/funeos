#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "tagsave.h"

namespace fd {

class Persist;

struct TagPlan {
    std::string root;
    bool area = false;
    std::vector<TagAsk> songs;
    std::function<bool()> card;
    std::function<void()> wake;
    std::function<void(const std::string& path, bool on)> shut;
    std::function<void(const std::string& rel, uint32_t crc)> saved;
};

struct TagView {
    bool on = false, cut = false, stopped = false;
    uint32_t at = 0, of = 0;
    uint32_t saved = 0, same = 0, playing = 0, low = 0, no_place = 0, changed = 0, full = 0, unfinished = 0, failed = 0;
    uint64_t done = 0, total = 0;
    std::string writing;
    bool waits = false;
};

class TagLook {
public:
    ~TagLook() { stop(); }
    bool start(Persist& p, const std::string& root, bool area, std::vector<std::string> rels,
               std::function<void()> wake);
    void stop();
    bool on() const { return r_ != nullptr; }
    bool take(std::vector<TagForm>& out, bool& cut);

private:
    struct Run;
    static void turn(const std::shared_ptr<Run>& r);
    static void call(const std::shared_ptr<Run>& r);
    std::shared_ptr<Run> r_;
};

class TagJob {
public:
    ~TagJob();
    bool start(Persist& p, TagPlan plan, std::vector<std::string> open, bool low);
    void facts(std::vector<std::string> open, bool low);
    void stop();
    void again(bool now = false);
    bool on() const;
    TagView view() const;
    std::vector<std::string> take_paths();

    struct Run;

private:
    std::shared_ptr<Run> r_;
};

}
