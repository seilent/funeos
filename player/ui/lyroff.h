#pragma once
#include <cstdint>
#include <string>

namespace fd {

constexpr int32_t kLyrOffsetMax = 60000;
constexpr int32_t kLyrOffsetStep = 100;
constexpr int32_t kLyrOffsetCoarse = 1000;

bool lyr_offset_parse(const std::string& s, int32_t& ms);

class LyricsOffsetField {
public:
    void open(uint64_t id, int32_t ms);
    void begin();
    bool editing() const { return editing_; }
    int32_t step(int d, bool coarse);
    int32_t set(int32_t ms);
    int32_t value() const { return value_; }
    int32_t start() const { return start_; }
    void commit();
    int32_t drop();
    void set_external(int32_t ms);
    uint64_t id() const { return id_; }
    std::string text() const;
    std::string entry() const;

private:
    uint64_t id_ = 0;
    int32_t value_ = 0, start_ = 0;
    bool editing_ = false;
};

}
