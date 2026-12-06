#include "evidence.h"

#include <charconv>
#include <system_error>
#include <vector>

namespace fd::inst {

FState read_f_state(Fastboot& fb, const Orientation& o)
{
    FState f;
    SlotVars v = slot_vars(fb, o.f());
    FbReply c = fb.getvar("current-slot");
    f.current = c.ok() ? c.text : "";
    f.successful = v.successful;
    f.unbootable = v.unbootable;
    f.tries = v.tries;
    f.why = !v.why.empty() || c.ok() ? v.why : "current-slot: " + fb_reply_text(c);
    f.ok = v.ok && c.ok();
    return f;
}

std::string f_state_text(const FState& f)
{
    return f.successful + " " + std::to_string(f.tries) + " " + f.unbootable + " " + f.current;
}

std::string f_state_words(const FState& f, const Orientation& o)
{
    return "slot " + o.f_slot() + ": successful " + journal_shown(f.successful) + ", " + std::to_string(f.tries) +
           " tries, unbootable " + journal_shown(f.unbootable);
}

bool f_state_parse(const std::string& text, FState& f)
{
    std::vector<std::string> w;
    size_t at = 0;
    while (at < text.size()) {
        size_t sp = text.find(' ', at);
        w.push_back(text.substr(at, sp == std::string::npos ? std::string::npos : sp - at));
        if (sp == std::string::npos)
            break;
        at = sp + 1;
    }
    if (w.size() != 4 || w[1].size() > 3)
        return false;
    int tries = 0;
    auto r = std::from_chars(w[1].data(), w[1].data() + w[1].size(), tries);
    if (r.ec != std::errc() || r.ptr != w[1].data() + w[1].size() || tries < 0)
        return false;
    f = FState();
    f.successful = w[0];
    f.tries = tries;
    f.unbootable = w[2];
    f.current = w[3];
    f.ok = true;
    return true;
}

bool f_state_before_unlock(const Journal& j, FState& f)
{
    size_t fi = 0, ui = 0, i = 0;
    std::string text;
    for (const auto& l : j.lines()) {
        i++;
        if (l.first == "f_state") {
            fi = i;
            text = l.second;
        } else if (l.first == "unlock_start") {
            ui = i;
        }
    }
    return fi && ui > fi && f_state_parse(text, f);
}

bool f_never_used(const FState& f, const Orientation& o)
{
    return f.ok && f.tries == kFactoryTries && f.successful == "no" && f.unbootable == "no" &&
           slot_index(f.current) == o.s();
}

bool kept_record(const Journal& j)
{
    std::string k = j.kept("kept");
    return k.rfind("done ", 0) == 0 || k.rfind("full_stock_restored ", 0) == 0 || k.rfind("handed ", 0) == 0;
}

std::string stock_fallback(const SlotVars& s, bool stock_seen, bool stock_verified)
{
    if (!s.ok)
        return "the stock copy's A/B state did not read";
    if (s.unbootable != "no")
        return "the stock copy reads unbootable";
    if (s.successful == "yes")
        return "";
    if (s.tries < kStockTriesMin)
        return "the stock copy has " + std::to_string(s.tries) + " boot tries left";
    if (!stock_seen && !stock_verified)
        return "the stock copy was not seen running";
    return "";
}

StockCheck check_stock_slot(Adb& a, const StockModel& m, const Orientation& o, bool with_system)
{
    StockCheck c;
    std::string v, m4, vwhy, mwhy;
    bool vr = unit_md5(a, o.s_part("vendor"), kVendorBytes, v, kMd5BigMs, &vwhy);
    bool mr = unit_md5(a, o.s_part("m4_os"), kM4osBytes, m4, kAdbMsgMs, &mwhy);
    c.read_ok = vr && mr;
    if (vr)
        c.reads.push_back(o.s_part("vendor") + " " + v + ", row " + m.vendor.md5);
    if (mr)
        c.reads.push_back(o.s_part("m4_os") + " " + m4 + ", row " + m.m4_os.md5);
    if (!vr)
        c.why = o.s_part("vendor") + ": " + vwhy;
    else if (!mr)
        c.why = o.s_part("m4_os") + ": " + mwhy;
    bool vendor_ok = v == m.vendor.md5;
    if (c.read_ok && !vendor_ok && !with_system) {
        std::string out, want = "avb model " + m.id + " slot " + o.s_slot();
        int rc = -1, models = 0;
        bool ran = sh(a, "funeos-abrefill avbcheck 2>&1", out, rc, kMd5BigMs), said = false, named = false,
             passed = false;
        if (!ran) {
            c.read_ok = false;
            c.why = "funeos-abrefill avbcheck: " + a.error();
        }
        for (const std::string& l : lines_of(out)) {
            if (l.rfind("avb ", 0) != 0)
                continue;
            c.reads.push_back(l);
            said = true;
            if (l.rfind("avb model ", 0) == 0)
                models++;
            named = named || l == want;
            passed = passed || l == "avb vendor ok";
        }
        named = named && models == 1;
        if (!said || !ran || rc != 0)
            c.reads.push_back("avbcheck " + (ran ? "exit " + std::to_string(rc) : a.error()));
        else if (passed && !named)
            c.reads.push_back("avbcheck names no " + want);
        vendor_ok = ran && rc == 0 && named && passed;
    }
    c.source_ok = c.read_ok && vendor_ok && m4 == m.m4_os.md5;
    for (const StockRelock& r : m.relock) {
        if (r.name == "system" && !with_system)
            continue;
        std::string got, why;
        bool ok = r.name == "vendor" ? vr : unit_md5(a, o.s_part(r.name), r.bytes, got, kMd5BigMs, &why);
        if (r.name == "vendor")
            got = v;
        else if (ok)
            c.reads.push_back(o.s_part(r.name) + " " + got + ", row " + r.md5);
        if (!ok) {
            c.read_ok = false;
            if (c.why.empty())
                c.why = o.s_part(r.name) + ": " + (r.name == "vendor" ? vwhy : why);
        }
        if (!ok || got != r.md5) {
            c.mismatch = r.name;
            break;
        }
    }
    if (m.relock.empty())
        c.mismatch = "relock rows";
    return c;
}

}
