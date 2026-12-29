#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "../lib/took.h"
#include "../web/cardfs.h"
#include "desk.h"

namespace fd {

class ArtService;

class SyncArts {
public:
    SyncArts(ArtService& art, std::function<WebCards*(bool area)> store) : art_(art), store_(std::move(store)) {}

    std::shared_ptr<Took> take(const SyncPass& p, std::string& why);

private:
    bool copied(const SyncPass& p, std::string& why);

    ArtService& art_;
    std::function<WebCards*(bool area)> store_;
    std::shared_ptr<WebCardJob> copy_;
    uint32_t id_ = 0;
};

}
