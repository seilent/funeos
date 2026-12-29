#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "tagwrite.h"

namespace fd {

constexpr const char* kTagDir = "tags";
constexpr const char* kTagRedo = ".redo";

struct TagAsk {
    std::string rel;
    RawTags want;
    uint16_t set = 0;
    bool drop_artist_id = false;
    uint64_t size = 0;
    int64_t mtime = 0;
    uint64_t keep = 0;
};

struct TagForm {
    std::string rel;
    RawTags now;
    uint64_t size = 0;
    int64_t mtime = 0;
    bool read = false, can = false;
};

TagForm tag_form(const std::string& root, const std::string& rel);
RawTags tags_shared(const std::vector<TagForm>& songs, uint16_t& mixed);
std::vector<TagAsk> tags_asked(const std::vector<TagForm>& songs, const RawTags& want, uint16_t set);

enum class TagSaved : uint8_t { More, Done, Same, NoPlace, Changed, Full, Unfinished, Failed };

class TagSave {
public:
    TagSave();
    ~TagSave();
    TagSaved start(const std::string& root, const TagAsk& ask);
    TagSaved step();
    void leave();
    bool song_open() const;
    bool song_written() const;
    bool left() const { return left_; }
    uint32_t crc() const { return crc_; }
    bool moves() const;
    uint64_t done() const;
    uint64_t total() const;

    struct Run;

private:
    std::unique_ptr<Run> r_;
    bool left_ = false;
    uint32_t crc_ = 0;
};

int tag_finish(const std::string& root, const std::function<bool()>& stop = nullptr,
               std::vector<std::string>* songs = nullptr);

}
