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
    Recovery,
    Handoff,
    Done,
    Restore,
    Restoring,
    Confirm,
    Stop,
    Download,
    Writing,
    Player,
    Unit,
    Count,
};

const char* page_title(Page p, bool reinstall = false);
Page phase_page(const Journal& j, const std::string& want);
Page gate_page(Gate g, const Journal& j, const std::string& want);
Page ask_page(Ask a);
Page answer_page(Ask a, const Journal& j, const std::string& want);
bool ask_on_page(Ask a);
const char* ask_words(Ask a);
bool page_works(Page p);
bool same_phase(Page a, Page b);
int page_picture(Page p, Gate g, unsigned dpi);
Gate end_gate(const FlowResult& r);
bool has_picture(Page p, Gate g);

}
