#pragma once
#include <string>
#include <vector>

#include "adb.h"
#include "fastboot.h"
#include "journal.h"
#include "ops.h"
#include "slots.h"
#include "stock.h"

namespace fd::inst {

constexpr int kFactoryTries = 7, kStockTriesMin = 3;
constexpr uint64_t kMd5BigMs = 900000;

struct FState {
    bool ok = false;
    std::string successful, unbootable, current, why;
    int tries = -1;
};

FState read_f_state(Fastboot& fb, const Orientation& o);
std::string f_state_text(const FState& f);
std::string f_state_words(const FState& f, const Orientation& o);
bool f_state_parse(const std::string& text, FState& f);
bool f_state_before_unlock(const Journal& j, FState& f);
bool f_never_used(const FState& f, const Orientation& o);
bool kept_record(const Journal& j);
std::string stock_fallback(const SlotVars& s, bool stock_seen, bool stock_verified);

struct StockCheck {
    bool source_ok = false, read_ok = false, old_form = false;
    std::string mismatch, unread, why;
    std::vector<std::string> reads;
};

StockCheck check_stock_slot(Adb& a, const StockModel& m, const Orientation& o, bool with_system, const Stop& stop);

}
