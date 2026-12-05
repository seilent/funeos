#pragma once
#include <memory>
#include <string>
#include <vector>

#include "adbkey.h"
#include "awake.h"
#include "fetch.h"
#include "flow.h"
#include "release.h"
#include "report.h"
#include "stock.h"
#include "usb.h"

namespace fd::inst {

constexpr size_t kRunReportLines = 5000;

struct RunEnv {
    const StockTable* stock = nullptr;
    A105Set a105;
    A30Release release_a30, release_a50;
    DX160Release release_dx160;
    SonyFeed feed;
    AdbKey key;
    std::unique_ptr<Transport> usb;
    Awake awake;
    std::vector<std::string> warnings;
    std::string a105_why, a30_why, a50_why, awake_why;
    bool a30 = false, a50 = false, dx160 = false;
};

std::string run_start(const std::string& data, const ReleaseIn& in, bool install, RunEnv& env, Log& log);
void sony_sources(const std::string& data, const ReleaseIn& in, RunEnv& env, Log& log, FlowIo& io);
ReportIn run_report(const Flow& f, const Log& log, const std::string& data, const std::string& version,
                    const std::string& outcome);

}
