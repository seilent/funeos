#pragma once
#include <memory>
#include <string>
#include <vector>

#include "adbkey.h"
#include "awake.h"
#include "flow.h"
#include "release.h"
#include "report.h"
#include "stock.h"
#include "usb.h"

namespace fd::inst {

constexpr size_t kRunReportLines = 5000;

struct RunEnv {
    const StockTable* stock = nullptr;
    Release release;
    AdbKey key;
    std::unique_ptr<Transport> usb;
    Awake awake;
    std::vector<std::string> warnings;
};

std::string run_start(const std::string& data, const std::string& release_dir, bool install, RunEnv& env);
std::string release_line(const Release& r);
ReportIn run_report(const Flow& f, const Log& log, const std::string& data, const std::string& version,
                    const std::string& outcome);

}
