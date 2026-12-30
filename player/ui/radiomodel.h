#pragma once
#include <cstdint>
#include <string>

#include "../lib/stations.h"

namespace fd {

constexpr int kStationKey = 1, kStationAddKey = 2;

struct RadioModel {
    enum class St : uint8_t { Off, Connecting, Buffering, Playing, Waiting, Failed } st = St::Off;
    std::string url, name, title, artist, why;
    int64_t since = 0, again = 0;
    uint32_t percent = 0;
    bool operator==(const RadioModel& o) const
    {
        return st == o.st && url == o.url && name == o.name && title == o.title && artist == o.artist &&
               why == o.why && since == o.since && again == o.again && percent == o.percent;
    }
};

class RadioSend {
public:
    virtual ~RadioSend() = default;
    virtual const StationSet& stations() const = 0;
    virtual uint32_t rev() const = 0;
    virtual const RadioModel& now() const = 0;
    virtual uint32_t now_rev() const = 0;
    virtual uint32_t row(const std::string& url) = 0;
    virtual bool clean(const std::string& typed, std::string& url, std::string& host) const = 0;
    virtual bool edit(StationOp op, const std::string& url, const std::string& name, uint32_t id = 0,
                      const std::string& to = std::string()) = 0;
    virtual std::vector<StationDone> take_done() = 0;
    virtual void refresh() = 0;
    virtual bool on_card() const = 0;
    virtual bool stored() const = 0;
    virtual bool loaded() const = 0;
};

std::string radio_why(const std::string& why);
std::string radio_word(const RadioModel& m, int64_t now);
int64_t radio_word_due(const RadioModel& m, int64_t now);

}
