#pragma once
#include <string>

#include "../ui/streammodel.h"
#include "manager.h"

namespace fd {

std::string svc_run_word(const SvcInfo& i, bool needs_card);
StreamModel svc_stream(const SvcManager& svc);

struct SvcStream : StreamSend {
    SvcManager* m = nullptr;
    uint32_t rev = 0;
    bool sync(bool streaming, StreamModel& out, int64_t now);
    void clear(const std::string& id) override;
};

}
