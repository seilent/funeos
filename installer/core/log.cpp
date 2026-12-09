#include "log.h"

#include <algorithm>
#include <cstdarg>

#include "journal.h"
#include "os.h"

namespace fd::inst {

Log::~Log()
{
    if (f_)
        fclose(f_);
}

bool Log::open(const std::string& path)
{
    if (f_)
        fclose(f_);
    f_ = nullptr;
    path_.clear();
    if (!make_dirs(dir_of(path)))
        return false;
    f_ = open_append(path);
    if (!f_)
        return false;
    path_ = path;
    for (const std::string& l : lines())
        fprintf(f_, "%s\n", l.c_str());
    fflush(f_);
    return true;
}

void Log::line(const std::string& text, bool kept)
{
    std::string l = clean_text(utc_text(clock_.unix_s()) + " " + text, " ", "");
    if (kept)
        kept_.push_back(l);
    tail_.push_back(l);
    if (tail_.size() > kLogTail)
        tail_.pop_front();
    if (f_) {
        fprintf(f_, "%s\n", l.c_str());
        fflush(f_);
    }
}

std::deque<std::string> Log::lines() const
{
    std::deque<std::string> out;
    for (const std::string& l : kept_)
        if (std::find(tail_.begin(), tail_.end(), l) == tail_.end())
            out.push_back(l);
    out.insert(out.end(), tail_.begin(), tail_.end());
    return out;
}

void Log::say(const char* fmt, ...)
{
    char b[1024];
    va_list a;
    va_start(a, fmt);
    vsnprintf(b, sizeof b, fmt, a);
    va_end(a);
    line(b);
}

std::string log_path(const std::string& data, int64_t unix_s, const std::string& serial)
{
    return path_join(path_join(data, "logs"), utc_date(unix_s) + "-" + (serial.empty() ? "none" : serial) + ".log");
}

}
