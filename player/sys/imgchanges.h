#pragma once
#include <string>

#include "update.h"

namespace fd {

std::string image_changes(const std::string& path, const UptStamp& want, bool& unread);

}
