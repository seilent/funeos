#pragma once
#include <string>

#include "../core/flow.h"
#include "../core/gates.h"
#include "../core/journal.h"

namespace fd::inst {

enum class Page {
    Welcome,
    Release,
    Connect,
    Prepare,
    Checks,
    Choices,
    Erase,
    Files,
    Unlock,
    Start,
    Setup,
    Finish,
    Done,
    Restore,
    Restoring,
    Confirm,
    Stop,
    Count,
};

const char* page_title(Page p);
Page phase_page(const Journal& j, const std::string& want);
Page gate_page(Gate g, const Journal& j, const std::string& want);
Page ask_page(Ask a);
bool ask_on_page(Ask a);
bool page_works(Page p);
bool same_phase(Page a, Page b);
int gate_picture(Gate g);

}
