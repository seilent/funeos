#pragma once
#include <algorithm>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include "../core/log.h"
#include "../gfx/present.h"

namespace fd {

struct PhaseStats {
    std::vector<int> work_us;
    std::vector<int> gap_us;
    std::vector<int> wait_us;
    std::vector<int> convert_us;
    std::vector<int> write_us;
    std::vector<int> pan_us;
    int64_t span_ns = 0;
};

struct Stats {
    static constexpr int64_t kGapNs = 100000000;

    bool on = false;
    std::vector<std::pair<std::string, PhaseStats>> ph;
    int64_t last_end = -1, log_from = -1, pan_end = -1;
    std::string last, pan_last;
    std::pair<uint32_t, std::string> labels[8];
    size_t label_at = 0;

    bool active() const { return on || log_info_on(); }

    PhaseStats& at(const std::string& k)
    {
        for (auto& e : ph)
            if (e.first == k)
                return e.second;
        ph.push_back({k, PhaseStats{}});
        return ph.back().second;
    }

    void gap(PhaseStats& s, const std::string& k, int64_t end, int64_t& prev_end, std::string& prev)
    {
        if (prev_end >= 0 && prev == k && end - prev_end < kGapNs) {
            s.gap_us.push_back((int)((end - prev_end) / 1000));
            s.span_ns += end - prev_end;
        }
        prev_end = end;
        prev = k;
    }

    void add(const std::string& k, int64_t t0, int64_t t1, int64_t convert_ns, int64_t wait_ns)
    {
        if (!active())
            return;
        if (log_from < 0)
            log_from = t0;
        PhaseStats& s = at(k);
        s.work_us.push_back((int)((t1 - t0) / 1000));
        if (convert_ns >= 0) {
            s.convert_us.push_back((int)(convert_ns / 1000));
            s.wait_us.push_back((int)(wait_ns / 1000));
        } else
            gap(s, k, t1, last_end, last);
    }

    void label(uint32_t from, uint32_t to, const std::string& k)
    {
        if (!active())
            return;
        for (uint32_t q = from + 1; q - 1 != to; q++)
            labels[label_at++ % 8] = {q, k};
    }

    void done(const PanDone& d)
    {
        if (!active() || d.seq == 0)
            return;
        std::string k;
        bool found = false;
        for (auto& l : labels)
            if (l.first == d.seq && !l.second.empty()) {
                k = l.second;
                found = true;
            }
        if (!found)
            return;
        auto e = std::find_if(ph.begin(), ph.end(), [&](const auto& x) { return x.first == k; });
        if (e == ph.end() || e->second.work_us.empty())
            return;
        PhaseStats& s = e->second;
        if (d.write_ns >= 0)
            s.write_us.push_back((int)(d.write_ns / 1000));
        s.pan_us.push_back((int)(d.pan_ns / 1000));
        gap(s, k, d.end_ns, pan_end, pan_last);
    }

    static std::string summary(std::vector<int> v)
    {
        std::sort(v.begin(), v.end());
        long long sum = 0;
        for (int x : v)
            sum += x;
        auto ms = [](long long us) { return std::to_string(us / 1000) + "." + std::to_string(us % 1000 / 100); };
        return "avg " + ms(sum / (long long)v.size()) + " p50 " + ms(v[v.size() / 2]) + " p95 " +
               ms(v[v.size() * 95 / 100]) + " max " + ms(v.back());
    }

    static std::string pan_extra(const std::vector<int>& v)
    {
        int over = 0, busy[4] = {};
        for (int x : v) {
            over += x > 25000;
            int d = x - 16700;
            busy[d < 1000 ? 0 : d < 3000 ? 1 : d < 10000 ? 2 : 3]++;
        }
        return "pan>25 " + std::to_string(over) + ", busy 0-1 " + std::to_string(busy[0]) + " 1-3 " +
               std::to_string(busy[1]) + " 3-10 " + std::to_string(busy[2]) + " over 10 " + std::to_string(busy[3]);
    }

    static std::string waits(const std::vector<int>& v)
    {
        return "waits " + std::to_string(std::count_if(v.begin(), v.end(), [](int x) { return x > 0; }));
    }

    static void line(const char* what, const std::vector<int>& v, const std::string& extra = "")
    {
        if (!v.empty())
            printf("  %-6s %s ms%s\n", what, summary(v).c_str(), extra.empty() ? "" : (", " + extra).c_str());
    }

    static std::string head(const PhaseStats& s)
    {
        long long fps10 = s.span_ns > 0 ? (long long)s.gap_us.size() * 10000000000LL / s.span_ns : 0;
        int late = 0;
        for (int g : s.gap_us)
            if (g > 20833)
                late++;
        return std::to_string(s.work_us.size()) + " frames, " + std::to_string(fps10 / 10) + "." +
               std::to_string(fps10 % 10) + " fps, " + std::to_string(late) + " late";
    }

    void log(int64_t now)
    {
        if (on || log_from < 0 || now - log_from < 1000000000)
            return;
        for (auto& e : ph) {
            std::string l = "funeos: frames " + e.first + ": " + head(e.second);
            auto part = [&](const char* what, const std::vector<int>& v, const std::string& extra) {
                if (!v.empty())
                    l += std::string(", ") + what + " " + summary(v) + " ms" + (extra.empty() ? "" : ", " + extra);
            };
            part("work", e.second.work_us, "");
            part("wait", e.second.wait_us, waits(e.second.wait_us));
            part("convert", e.second.convert_us, "");
            part("write", e.second.write_us, "");
            part("pan", e.second.pan_us, e.second.pan_us.empty() ? "" : pan_extra(e.second.pan_us));
            part("frame", e.second.gap_us, "");
            log_info("%s\n", l.c_str());
        }
        ph.clear();
        log_from = -1;
    }

    void print(const Presenter& p, long rss, long anon)
    {
        if (!on)
            return;
        printf("RESULT present %s rss %ld kB anon %ld kB", p.describe().c_str(), rss, anon);
        if (p.converts())
            printf(" pans %u", p.pans());
        printf("\n");
        for (auto& e : ph) {
            PhaseStats& s = e.second;
            printf("RESULT %s: %s\n", e.first.c_str(), head(s).c_str());
            line("work", s.work_us);
            line("wait", s.wait_us, waits(s.wait_us));
            line("convert", s.convert_us);
            line("write", s.write_us);
            line("pan", s.pan_us, s.pan_us.empty() ? "" : pan_extra(s.pan_us));
            line("frame", s.gap_us);
        }
    }
};

}
