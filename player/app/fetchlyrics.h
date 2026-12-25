#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "fetch.h"

namespace fd {

struct FindHit {
    std::string title, artist, text;
    int64_t id = 0, ms = 0;
};

class FindReader : public FetchReader {
public:
    std::vector<FindHit> hits;
};

struct FindAsk {
    FetchAsk ask;
    std::shared_ptr<FindReader> reader;
};

std::unique_ptr<FetchSource> fetch_lrclib(const std::string& version);
std::unique_ptr<FetchSource> fetch_netease(const std::string& version);
FindAsk find_lrclib(const std::string& version, const std::string& title, const std::string& artist);
FindAsk find_netease(const std::string& version, const std::string& title, const std::string& artist);
FindAsk find_netease_text(const std::string& version, int64_t id);
void fetch_names(FetchItem& it);

}
