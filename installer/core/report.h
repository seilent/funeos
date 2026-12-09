#pragma once
#include <deque>
#include <string>
#include <vector>

#include "journal.h"

namespace fd::inst {

struct ReportIn {
    std::string version, serial, folder, chosen, data, outcome, release;
    const Journal* journal = nullptr;
    std::deque<std::string> log;
    std::vector<std::string> reads;
    int64_t at = 0;
};

constexpr const char* kReleaseLog = "release folder ";
constexpr const char* kSetLog = "set folder ";

std::string os_text();
std::string tool_banner(const std::string& version);
std::string log_text(const ReportIn& in);
std::string write_log(const ReportIn& in, const std::string& dir, std::string& why);
std::string saved_line(const ReportIn& in, const std::string& path, const std::string& why);
ReportIn newest_log(const std::string& data, const std::string& version, size_t max_lines, Journal& j);
std::deque<std::string> unit_log(const std::string& data, const std::string& serial, size_t max_lines);

}
