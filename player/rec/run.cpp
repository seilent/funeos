#include "run.h"

#include <algorithm>
#include <cstdio>
#include <sstream>

namespace fd::rec {

namespace {

std::string summary(const std::vector<std::string>& argv)
{
    std::string s;
    for (const std::string& a : argv)
        s += (s.empty() ? "" : " ") + a;
    return printable(s, 200);
}

}

std::vector<std::string> abctl_argv(const std::string& abctl, const std::string& misc, const char* verb)
{
    return {abctl, "-d", misc, verb};
}

std::vector<Step> input_steps(const std::string& abctl, const std::string& misc, bool refresh)
{
    std::vector<Step> s;
    if (refresh) {
        s.push_back({Tool::Abctl, {abctl, "-d", misc, "bcb-refresh", "8"}});
        s.push_back({Tool::Abctl, abctl_argv(abctl, misc, "default-a")});
    }
    s.push_back({Tool::Abctl, abctl_argv(abctl, misc, "bcb-input")});
    return s;
}

std::vector<Step> row_steps(Row r, const std::string& abctl, const std::string& misc, const std::string& bb,
                            const std::string& userdata, bool hold, bool unproven)
{
    std::vector<Step> s;
    auto ab = [&](const char* verb) { s.push_back({Tool::Abctl, abctl_argv(abctl, misc, verb)}); };
    auto android = [&] {
        ab("bcb-clear");
        if (!hold)
            return;
        if (unproven)
            ab("default-a");
        ab("hold-b");
    };
    switch (r) {
    case Row::Blockie:
        ab("bcb-clear");
        ab("default-a");
        break;
    case Row::Android:
        android();
        break;
    case Row::Wipe:
        s.push_back({Tool::Dd, {bb, "dd", "if=/dev/zero", "of=" + userdata, "bs=1048576", "count=4", "conv=fsync"}});
        s.push_back({Tool::Flush, {bb, "blockdev", "--flushbufs", userdata}});
        s.push_back({Tool::Cmp, {bb, "cmp", "-n", "4194304", "/dev/zero", userdata}});
        android();
        break;
    case Row::PowerOff:
    case Row::Mount:
    case Row::UsbStorage:
    case Row::EraseCard:
        break;
    }
    return s;
}

std::string fail_reason(Tool t, const std::string& err)
{
    if (t == Tool::Dd)
        return "zero failed";
    if (t != Tool::Abctl)
        return "zero differs";
    std::istringstream in(err);
    std::string l, last;
    while (std::getline(in, l))
        if (!l.compare(0, 7, "abctl: "))
            last = l.substr(7);
    return printable(last, 96);
}

void Run::drop(JobKind k)
{
    auto from = q_.begin() + (started_ && !q_.empty() ? 1 : 0);
    q_.erase(std::remove_if(from, q_.end(), [k](const Job& j) { return j.kind == k; }), q_.end());
}

void Run::stop()
{
    if (runner_.live() && !zombie_) {
        runner_.kill();
        zombie_ = true;
    }
    started_ = false;
    q_.clear();
}

bool Run::start(Ended& e)
{
    Job& j = q_.front();
    if (j.kind == JobKind::Row && j.steps.empty() && build_)
        j.steps = build_(j.row);
    if (j.at >= j.steps.size()) {
        e = Ended{j, true, false, false, 0, "", ""};
        q_.pop_front();
        return true;
    }
    std::string why;
    const std::vector<std::string>& argv = j.steps[j.at].argv;
    if (!runner_.start(argv, why)) {
        printf("pbrec: child %s not started: %s\n", summary(argv).c_str(), why.c_str());
        e = Ended{j, false, false, true, -1, "", why};
        q_.pop_front();
        return true;
    }
    started_ = true;
    t0_ = now_();
    deadline_ = t0_ + kChildMs;
    printf("pbrec: child %s start\n", summary(argv).c_str());
    return false;
}

bool Run::step(Ended& e)
{
    runner_.reap();
    Done d;
    if (runner_.take(d)) {
        if (zombie_) {
            printf("pbrec: killed child reaped rc=%d after %lld ms\n", d.rc, (long long)(now_() - t0_));
            zombie_ = false;
        } else if (started_) {
            Job& j = q_.front();
            printf("pbrec: child %s rc=%d ms=%lld\n", summary(j.steps[j.at].argv).c_str(), d.rc,
                   (long long)(now_() - t0_));
            started_ = false;
            bool last = j.at + 1 >= j.steps.size();
            bool ok = d.rc == 0 || (j.kind == JobKind::Input && last && d.rc == 3);
            if (d.rc == 0 && !last) {
                j.at++;
                return start(e);
            }
            e = Ended{j, ok, false, false, d.rc, d.out, d.err};
            q_.pop_front();
            return true;
        }
    }
    if (runner_.live()) {
        if (started_ && !zombie_ && now_() >= deadline_) {
            Job& j = q_.front();
            printf("pbrec: child %s killed at the %lld ms deadline\n", summary(j.steps[j.at].argv).c_str(),
                   (long long)kChildMs);
            runner_.kill();
            zombie_ = true;
            started_ = false;
            e = Ended{j, false, true, false, -1, "", ""};
            q_.pop_front();
            return true;
        }
        return false;
    }
    if (q_.empty())
        return false;
    if (hold_) {
        auto it = std::find_if(q_.begin(), q_.end(), [this](const Job& j) { return !hold_(j); });
        if (it == q_.end())
            return false;
        std::rotate(q_.begin(), it, it + 1);
    }
    return start(e);
}

}
