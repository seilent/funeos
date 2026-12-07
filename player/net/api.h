#pragma once
#include <cstdint>
#include <string>

#include "http.h"

namespace fd {

std::string api_enc(const std::string& s);
std::string api_form(const std::string& s);
int64_t api_wait_s(const HttpResponse& r, bool lb);

}
