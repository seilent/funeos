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
    A30Release release_sony[kSonyCount];
    DX160Release release_dx160;
    M500Release release_m500;
    SonyFeed feed;
    AdbKey key;
    std::unique_ptr<Transport> usb;
    Awake awake;
    std::vector<std::string> warnings;
    std::string a105_why, sony_why[kSonyCount], awake_why;
    bool sony[kSonyCount] = {}, dx160 = false, m500 = false;
};

std::string no_release(const std::string& dir);
bool version_pick(const std::string& data, ReleaseIn& in, const std::string& pick, const std::string& asked, Ui& ui,
                  VersionPick& got, std::string& why, Log& log);
std::string run_start(const std::string& data, const ReleaseIn& in, bool install, const std::string& pick, RunEnv& env,
                      Log& log);
void sony_sources(const std::string& data, const ReleaseIn& in, RunEnv& env, Log& log, FlowIo& io);
ReportIn run_report(const Flow& f, const Log& log, const std::string& data, const std::string& version,
                    const std::string& outcome);

}
