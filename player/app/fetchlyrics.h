#pragma once
#include <memory>
#include <string>

#include "fetch.h"

namespace fd {

std::unique_ptr<FetchSource> fetch_lrclib(const std::string& version);
std::unique_ptr<FetchSource> fetch_netease(const std::string& version);
void fetch_names(FetchItem& it);

}
