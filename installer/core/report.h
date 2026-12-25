#pragma once
#include <deque>
#include <string>
#include <vector>

#include "../../player/sys/ext4.h"
#include "journal.h"
#include "scrub.h"

namespace fd::inst {

struct ReportIn {
    std::string version, serial, folder, chosen, data, outcome, release;
    const Journal* journal = nullptr;
    std::deque<std::string> log;
    std::vector<std::string> reads;
    int64_t at = 0;
};

std::string os_text();
std::string tool_banner(const std::string& version);
std::string log_text(const ReportIn& in);
std::string write_log(const ReportIn& in, const std::string& dir, std::string& why);
std::string saved_line(const ReportIn& in, const std::string& path, const std::string& why);
std::string write_player_logs(const ReportIn& in, const std::vector<std::pair<std::string, std::string>>& files,
                              const std::string& dir, std::string& why);
std::string player_log_text(const ReportIn& in, const std::string& text);
bool player_logs_read(Ext4& x, std::vector<std::pair<std::string, std::string>>& files, std::string& skipped);
std::string player_logs_line(const ReportIn& in, const std::string& path, const std::string& why);
ReportIn newest_log(const std::string& data, const std::string& version, size_t max_lines, Journal& j);
std::deque<std::string> unit_log(const std::string& data, const std::string& serial, size_t max_lines);

}
