#pragma once
#include <memory>
#include <string>
#include <vector>

#include "fetch.h"

namespace fd {

constexpr const char* kMbBase = "https://musicbrainz.org/ws/2";
constexpr const char* kMbHost = "musicbrainz.org";

std::vector<std::unique_ptr<FetchSource>> fetch_art(const std::string& version);
std::string mb_agent(const std::string& version);
std::string lucene(const std::string& s);
std::string mbid_of(const std::string& s);

}
