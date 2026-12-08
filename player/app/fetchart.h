#pragma once
#include <memory>
#include <string>
#include <vector>

#include "fetch.h"

namespace fd {

std::vector<std::unique_ptr<FetchSource>> fetch_art(const std::string& version);

}
