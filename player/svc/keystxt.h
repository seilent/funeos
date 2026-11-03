#pragma once
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace fd {

constexpr size_t kSvcKeysTxtMax = 4096;

bool svc_keys_txt(std::string& text, const std::vector<std::string>& fields,
                  std::vector<std::pair<std::string, std::string>>& kv, int& line);

}
