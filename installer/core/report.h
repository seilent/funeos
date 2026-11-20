#pragma once
#include <deque>
#include <string>
#include <vector>

#include "journal.h"

namespace fd::inst {

struct ReportIn {
    std::string version, serial, folder, data, outcome;
    const Journal* journal = nullptr;
    std::deque<std::string> log;
    std::vector<std::string> reads;
    int64_t at = 0;
};

std::string os_text();
std::string tool_banner(const std::string& version);
std::string report_text(const ReportIn& in);
std::string write_report(const ReportIn& in, std::string& why);
std::string newest_unit(const std::string& data, std::vector<std::string>* damaged = nullptr);
std::deque<std::string> unit_log(const std::string& data, const std::string& serial, size_t max_lines);

}
