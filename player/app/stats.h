#pragma once
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <unistd.h>
#include <utility>
#include <vector>

#include "../core/log.h"
#include "../core/prof.h"
#include "../gfx/present.h"
#ifdef FD_BOARD_A105
#include "../ui/glroles.h"
#endif

namespace fd {

struct ProfStats {
    std::vector<int> sec_us[2][prof::kSecs];
    uint32_t calls[2][prof::kSecs] = {};
    std::vector<int> src_us[prof::kSrcs + 1];
    std::vector<int> ev_us, cpu_us, csw;
};

struct PhaseStats {
    std::vector<int> work_us;
    std::vector<int> gap_us;
    std::vector<int> wait_us;
    std::vector<int> write_us;
    std::vector<int> pan_us;
#ifdef FD_BOARD_A105
    std::vector<int> gpu_us, ready_us, begin_us, flip_us;
    int skips = 0, gpuf = 0, cpuf = 0, cap = 0, paint = 0, slot = 0, lostf = 0, path = 0, hold = 0, stale = 0, mixed = 0;
    int64_t upload = 0;
    bool lost = false;
#endif
    int64_t span_ns = 0;
    int64_t panel_ns = 0;
    long panel_pans = 0, panel_lcdc = 0;
    std::vector<int> sync_us, wake_us;
    long paced = 0, late = 0, unlocked = 0, missed = 0, heavy = 0, deferred = 0, risky = 0, gates = 0, dropped = 0;
    int64_t gate_ns = 0;
    ProfStats pr;
};

struct Stats {
    static constexpr int64_t kGapNs = 100000000, kLateNs = 20833000;

    bool on = false;
    std::vector<std::pair<std::string, PhaseStats>> ph;
    int64_t last_end = -1, log_from = -1, pan_end = -1;
    std::string last, pan_last;
    std::pair<uint32_t, std::string> labels[8];
    size_t label_at = 0;
    int irq_fd = -1;
    std::string seg;
    int64_t seg_t0 = 0, seg_last = 0;
    int seg_frames = 0;
    long seg_lcdc = 0;
    uint32_t seg_pans = 0;

    ~Stats()
    {
        if (irq_fd >= 0)
            close(irq_fd);
    }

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

    bool lcdc(long& n)
    {
        if (irq_fd < 0)
            irq_fd = open("/proc/interrupts", O_RDONLY | O_CLOEXEC);
        char buf[4096];
        ssize_t r = irq_fd < 0 ? -1 : pread(irq_fd, buf, sizeof buf - 1, 0);
        if (r <= 0)
            return false;
        buf[r] = 0;
        const char* p = strstr(buf, "lcdc-1");
        if (!p)
            return false;
        while (p > buf && p[-1] != '\n')
            p--;
        p = strchr(p, ':');
        if (!p)
            return false;
        n = strtol(p + 1, nullptr, 10);
        return true;
    }

    void close_seg(long l, uint32_t pans)
    {
        if (!seg.empty() && seg_frames > 1) {
            PhaseStats& s = at(seg);
            s.panel_ns += (seg_last - seg_t0) * seg_frames / (seg_frames - 1);
            s.panel_pans += (long)(pans - seg_pans);
            s.panel_lcdc += l - seg_lcdc;
        }
        seg.clear();
    }

    void panel(const std::string& k, int64_t t, uint32_t pans)
    {
        if (!on)
            return;
        if (!seg.empty() && k == seg && t - seg_last < kGapNs) {
            seg_last = t;
            seg_frames++;
            return;
        }
        long l;
        if (!lcdc(l))
            return;
        close_seg(l, pans);
        seg = k;
        seg_t0 = seg_last = t;
        seg_frames = 1;
        seg_lcdc = l;
        seg_pans = pans;
    }

    void pace(const std::string& k, const PaceFrame& f)
    {
        if (!on)
            return;
        PhaseStats& s = at(k);
        if (f.spin_ns >= 0)
            s.sync_us.push_back((int)(f.spin_ns / 1000));
        if (f.wake_ns >= 0)
            s.wake_us.push_back((int)(f.wake_ns / 1000));
        s.paced++;
        s.late += f.late;
        s.unlocked += f.unlocked;
        s.missed += f.missed;
        s.heavy += f.heavy;
        s.deferred += f.deferred;
        s.risky += f.risky;
        s.dropped += f.dropped;
        s.gates += f.gates;
        s.gate_ns += f.gate_ns;
    }

    void panel_end(uint32_t pans)
    {
        long l;
        if (on && !seg.empty() && lcdc(l))
            close_seg(l, pans);
    }

    static std::string panel_line(const PhaseStats& s)
    {
        long lost = std::max(0L, s.panel_pans - s.panel_lcdc);
        long r100 = s.panel_lcdc * 100000000000LL / s.panel_ns;
        long p10 = s.panel_pans ? lost * 1000 / s.panel_pans : 0;
        return std::to_string(r100 / 100) + "." + std::to_string(r100 / 10 % 10) + std::to_string(r100 % 10) +
               "/s, lcdc " + std::to_string(s.panel_lcdc) + " of pans " + std::to_string(s.panel_pans) + ", lost " +
               std::to_string(lost) + " (" + std::to_string(p10 / 10) + "." + std::to_string(p10 % 10) + " %)";
    }

    void add(const std::string& k, int64_t t0, int64_t t1, int64_t wait_ns)
    {
        if (!active())
            return;
        if (log_from < 0)
            log_from = t0;
        PhaseStats& s = at(k);
        s.work_us.push_back((int)((t1 - t0) / 1000));
        if (wait_ns >= 0)
            s.wait_us.push_back((int)(wait_ns / 1000));
        else
            gap(s, k, t1, last_end, last);
    }

#ifdef FD_BOARD_A105
    int run_n = 0;
    int64_t begin_ms = -1, begin_seen = -1;
    std::string begin_label;

    void skip(const std::string& k)
    {
        if (active())
            at(k).skips++;
    }
    void motion_begun(const char* label, int64_t ms)
    {
        begin_label = label;
        begin_ms = ms;
    }

    GpuStats gl_last;
    GpuPaths paths_last;
    int fails_last = -1;

    void gpu(const std::string& k, const GpuStats& g, int fails, bool cpu, const GpuPaths& a)
    {
        if (active()) {
            PhaseStats& s = at(k);
            if (fails_last >= 0) {
                s.cap += (int)(g.caps - gl_last.caps) + (int)(a.cap - paths_last.cap);
                s.paint += (int)(a.paint - paths_last.paint);
                s.slot += (int)(a.slot - paths_last.slot);
                s.lostf += (int)(a.lost - paths_last.lost);
                s.path += (int)(a.path - paths_last.path);
                s.hold += (int)(a.hold - paths_last.hold);
                s.stale += (int)(a.stale - paths_last.stale);
                s.mixed += (int)(g.mixed - gl_last.mixed);
                s.upload += (int64_t)(g.upload - gl_last.upload);
                s.lost = s.lost || (g.gone && !gl_last.gone) || g.exits != gl_last.exits || g.hung != gl_last.hung ||
                         g.retries != gl_last.retries || fails != fails_last;
            }
            s.cpuf += cpu;
        }
        gl_last = g;
        paths_last = a;
        fails_last = fails;
    }

    void flip(const std::string& k, int64_t ns)
    {
        if (active())
            at(k).flip_us.push_back((int)(ns / 1000));
    }

    static std::string gpu_counts(const PhaseStats& s)
    {
        return "gpuf " + std::to_string(s.gpuf) + ", cpuf " + std::to_string(s.cpuf) + " (cap " + std::to_string(s.cap) +
               ", paint " + std::to_string(s.paint) + ", slot " + std::to_string(s.slot) + ", lost " +
               std::to_string(s.lostf) + ", path " + std::to_string(s.path) + "), hold " + std::to_string(s.hold) +
               ", stale " + std::to_string(s.stale) + ", mixed " + std::to_string(s.mixed) + ", upload " +
               std::to_string((s.upload + 512) / 1024) + " kB" + (s.lost ? ", lost" : "");
    }
#endif

    void prof(const std::string& k, const prof::Frame& f)
    {
        if (!active())
            return;
        ProfStats& p = at(k).pr;
        const prof::Acc* a[2] = {&f.work, &f.ev};
        for (int ph = 0; ph < 2; ph++)
            for (int s = 0; s < prof::kSecs; s++)
                if (a[ph]->n[s]) {
                    p.sec_us[ph][s].push_back((int)(a[ph]->ns[s] / 1000));
                    p.calls[ph][s] += a[ph]->n[s];
                }
        int64_t other = f.ev_ns;
        for (int s = 0; s < prof::kSrcs; s++) {
            other -= f.ev.src[s];
            if (f.ev.src[s])
                p.src_us[s].push_back((int)(f.ev.src[s] / 1000));
        }
        if (other > 0)
            p.src_us[prof::kSrcs].push_back((int)(other / 1000));
        p.ev_us.push_back((int)(f.ev_ns / 1000));
        if (f.cpu_ns >= 0)
            p.cpu_us.push_back((int)(f.cpu_ns / 1000));
        if (f.nivcsw >= 0)
            p.csw.push_back((int)f.nivcsw);
    }

    static std::string ms2(long long us)
    {
        char b[32];
        snprintf(b, sizeof b, "%lld.%02lld", us / 1000, us % 1000 / 10);
        return b;
    }

    static std::string spread(std::vector<int> v)
    {
        std::sort(v.begin(), v.end());
        return ms2(v[v.size() / 2]) + "/" + ms2(v[v.size() * 95 / 100]) + "/" + ms2(v.back());
    }

    static std::string prof_line(const ProfStats& p, bool csw)
    {
        std::string l = "events " + (p.ev_us.empty() ? std::string("-") : spread(p.ev_us));
        for (int s = 0; s <= prof::kSrcs; s++)
            if (!p.src_us[s].empty())
                l += std::string(" ") + (s < prof::kSrcs ? prof::kSrcName[s] : "other") + " " +
                     std::to_string(p.src_us[s].size()) + "x " + spread(p.src_us[s]);
        if (!p.cpu_us.empty())
            l += ", cpu " + spread(p.cpu_us);
        if (csw && !p.csw.empty()) {
            long sum = 0;
            for (int x : p.csw)
                sum += x;
            l += ", nivcsw " + std::to_string(sum) + " max " +
                 std::to_string(*std::max_element(p.csw.begin(), p.csw.end()));
        }
        for (int ph = 0; ph < 2; ph++)
            for (int s = 0; s < prof::kSecs; s++)
                if (!p.sec_us[ph][s].empty())
                    l += std::string(", ") + (ph ? "ev." : "") + prof::kSecName[s] + " " +
                         std::to_string(p.sec_us[ph][s].size()) + "x" + std::to_string(p.calls[ph][s]) + " " +
                         spread(p.sec_us[ph][s]);
        return l;
    }

    static std::string prof_frame(const prof::Frame& f, bool csw)
    {
        std::string l = "work " + ms2(f.work_ns / 1000) + " events " + ms2(f.ev_ns / 1000);
        if (f.cpu_ns >= 0)
            l += " cpu " + ms2(f.cpu_ns / 1000);
        if (csw && f.nivcsw >= 0)
            l += " nivcsw " + std::to_string(f.nivcsw);
        int64_t other = f.ev_ns;
        for (int s = 0; s < prof::kSrcs; s++) {
            other -= f.ev.src[s];
            if (f.ev.src[s])
                l += std::string(" ") + prof::kSrcName[s] + " " + ms2(f.ev.src[s] / 1000);
        }
        if (other > 0)
            l += " other " + ms2(other / 1000);
        const prof::Acc* a[2] = {&f.work, &f.ev};
        for (int ph = 0; ph < 2; ph++)
            for (int s = 0; s < prof::kSecs; s++)
                if (a[ph]->n[s])
                    l += std::string(" ") + (ph ? "ev." : "") + prof::kSecName[s] + " " + ms2(a[ph]->ns[s] / 1000);
        return l;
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
#ifdef FD_BOARD_A105
        bool cont = pan_end >= 0 && pan_last == k && d.end_ns - pan_end < kGapNs;
        run_n = cont ? run_n + 1 : 0;
        if (!cont && k == begin_label && begin_ms >= 0 && begin_ms != begin_seen) {
            s.begin_us.push_back((int)(d.end_ns / 1000 - begin_ms * 1000));
            begin_seen = begin_ms;
        }
        if (d.gpu_ns >= 0) {
            s.gpuf++;
            s.gpu_us.push_back((int)(d.gpu_ns / 1000));
            s.ready_us.push_back((int)(d.ready_ns / 1000));
            if (run_n < 4 || (cont && d.end_ns - pan_end > kLateNs))
                log_info("funeos: %s frame %d: interval %.1f ms, vblank to post %.1f, gpu %.1f, ready %.1f, flip %.1f\n",
                         k.c_str(), run_n, cont ? (d.end_ns - pan_end) / 1e6 : -1.0,
                         cont ? (d.post_ns - pan_end) / 1e6 : -1.0, d.gpu_ns / 1e6, d.ready_ns / 1e6, d.pan_ns / 1e6);
        }
#endif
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
            if (g > kLateNs / 1000)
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
            part("write", e.second.write_us, "");
            part("pan", e.second.pan_us, e.second.pan_us.empty() ? "" : pan_extra(e.second.pan_us));
#ifdef FD_BOARD_A105
            part("begin", e.second.begin_us, "");
            part("gpu", e.second.gpu_us, "");
            part("ready", e.second.ready_us, e.second.skips ? "skips " + std::to_string(e.second.skips) : "");
            part("flip", e.second.flip_us, "");
#endif
            part("frame", e.second.gap_us, "");
#ifdef FD_BOARD_A105
            l += ", " + gpu_counts(e.second);
#endif
            log_info("%s\n", l.c_str());
            if (!e.second.pr.ev_us.empty())
                log_info("funeos: prof %s: %s\n", e.first.c_str(), prof_line(e.second.pr, prof::coarse()).c_str());
        }
        ph.clear();
        log_from = -1;
    }

    void print(const Presenter& p, long rss, long anon)
    {
        if (!on)
            return;
        printf("RESULT present %s rss %ld kB anon %ld kB", p.describe().c_str(), rss, anon);
        if (!board::kFbRotated)
            printf(" pans %u", p.pans());
        printf("\n");
        for (auto& e : ph) {
            PhaseStats& s = e.second;
            printf("RESULT %s: %s\n", e.first.c_str(), head(s).c_str());
            line("work", s.work_us);
            line("wait", s.wait_us, waits(s.wait_us));
            line("write", s.write_us);
            line("pan", s.pan_us, s.pan_us.empty() ? "" : pan_extra(s.pan_us));
#ifdef FD_BOARD_A105
            line("begin", s.begin_us);
            line("gpu", s.gpu_us);
            line("ready", s.ready_us, s.skips ? "skips " + std::to_string(s.skips) : "");
            line("flip", s.flip_us);
            printf("  gl     %s\n", gpu_counts(s).c_str());
#endif
            line("frame", s.gap_us);
            line("sync", s.sync_us);
            line("wake", s.wake_us);
            if (s.paced)
                printf("  pace   %ld frames, late %ld, unlocked %ld, no sample %ld, heavy %ld, deferred %ld, risky %ld, "
                       "gate waits %ld %lld us, dropped samples %ld\n",
                       s.paced, s.late, s.unlocked, s.missed, s.heavy, s.deferred, s.risky, s.gates,
                       (long long)(s.gate_ns / 1000), s.dropped);
            if (s.panel_ns > 0)
                printf("  panel  %s\n", panel_line(s).c_str());
            if (!s.pr.ev_us.empty())
                printf("RESULT prof %s: %s\n", e.first.c_str(), prof_line(s.pr, prof::coarse()).c_str());
        }
    }
};

}
