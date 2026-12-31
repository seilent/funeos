#include "evidence.h"

#include <charconv>
#include <cstring>
#include <system_error>
#include <vector>

#include "../../player/lib/instwords.h"

namespace fd::inst {

namespace {

struct RelockLines {
    int lines = 0, kernels = 0, zeros = 0;
    bool verdict = false;
    std::string word, kernel;
};

bool tree_part(const std::string& p) { return p == "system" || p == "vendor"; }

bool verdict_word(const std::string& w) { return w != "ok" && w.rfind("unread ", 0) != 0; }

bool relock_line(const std::string& l, const std::string& p, RelockLines& g)
{
    std::string own = instwords::kAvb + p + " ", kernel = instwords::kAvbKernel + p + " ";
    if (l.rfind(own, 0) == 0) {
        g.lines++;
        g.word = l.substr(own.size());
        g.verdict = g.verdict || verdict_word(g.word);
        return true;
    }
    if (tree_part(p) && l.rfind(kernel, 0) == 0) {
        g.kernels++;
        g.kernel = l.substr(kernel.size());
        g.verdict = g.verdict || (g.kernel != "none" && verdict_word(g.kernel));
        return true;
    }
    if (tree_part(p) && l.rfind(instwords::kAvbZero + p + " ", 0) == 0) {
        g.zeros++;
        return true;
    }
    return false;
}

std::string part_why(const RelockLines& g, const std::string& p)
{
    if (g.lines != 1)
        return std::to_string(g.lines) + " avb " + p + " lines";
    if (g.word != "ok")
        return g.word;
    if (tree_part(p) && g.kernels != 1)
        return std::to_string(g.kernels) + " avb kernel " + p + " lines";
    if (tree_part(p) && g.kernel != "ok")
        return "kernel " + g.kernel;
    if (tree_part(p) && g.zeros > 1)
        return std::to_string(g.zeros) + " avb zero " + p + " lines";
    return "";
}

void relock_form(Adb& a, const StockModel& m, const Orientation& o, const std::vector<std::string>& parts,
                 StockCheck& c, const Stop& stop)
{
    std::string cmd = "funeos-abrefill avbcheck relock", out;
    for (const std::string& p : parts)
        cmd += " " + p;
    int rc = -1;
    bool ran = a.run(cmd + " 2>&1", out, rc, kMd5BigMs, kAdbTextMax, 0, stop);
    std::vector<std::string> avb;
    for (const std::string& l : lines_of(out))
        if (l.rfind(instwords::kAvb, 0) == 0) {
            avb.push_back(l);
            c.reads.push_back(l);
        }
    std::string first = avb.empty() ? "" : avb[0], form = std::string(instwords::kAvbForm) + "1";
    bool any_form = false;
    for (const std::string& l : avb)
        any_form = any_form || l.rfind("avb form", 0) == 0;
    if (ran && ((rc == 64 && avb.empty()) || (rc == 1 && first == instwords::kAvbNoAnchor && !any_form))) {
        c.reads.push_back("avbcheck relock: no form, exit " + std::to_string(rc));
        c.old_form = true;
        c.mismatch = parts[0];
        return;
    }
    if (first.rfind(instwords::kAvbForm, 0) == 0 && first != form) {
        c.reads.push_back("avbcheck relock: form " + first.substr(strlen(instwords::kAvbForm)) + " not taken");
        c.mismatch = parts[0];
        return;
    }
    const StockRelock* vb = m.relock_row("vbmeta");
    std::string model = instwords::avb_model(m.id, o.s_slot());
    std::string vbmeta = instwords::kAvbVbmeta + (vb ? vb->md5 : std::string());
    std::vector<RelockLines> got(parts.size());
    int models = 0, vbmetas = 0;
    bool model_ok = false, vbmeta_ok = false;
    std::string extra;
    for (size_t i = 1; i < avb.size(); i++) {
        const std::string& l = avb[i];
        if (l.rfind(instwords::kAvbModel, 0) == 0) {
            models++;
            model_ok = l == model;
            continue;
        }
        if (l.rfind(instwords::kAvbVbmeta, 0) == 0) {
            vbmetas++;
            vbmeta_ok = l == vbmeta;
            continue;
        }
        size_t k = 0;
        while (k < parts.size() && !relock_line(l, parts[k], got[k]))
            k++;
        if (k == parts.size() && extra.empty())
            extra = l;
    }
    model_ok = model_ok && models == 1;
    vbmeta_ok = vb && vbmeta_ok && vbmetas == 1;
    std::string run;
    if (!ran)
        run = a.error();
    else if (first != form)
        run = first.empty() ? "no avb line" : "first line " + first;
    else if (!model_ok)
        run = "names no " + model;
    else if (!vbmeta_ok)
        run = "names no " + vbmeta;
    else if (!extra.empty())
        run = "extra line " + extra;
    size_t bad = 0;
    while (bad < parts.size() && part_why(got[bad], parts[bad]).empty())
        bad++;
    if (ran && run.empty() && bad == parts.size() && rc == 0)
        return;
    bool named = ran && first == form && model_ok && vbmeta_ok;
    for (size_t k = 0; named && rc == 1 && k < parts.size(); k++)
        if (got[k].verdict) {
            c.mismatch = parts[k];
            return;
        }
    if (run.empty() && bad == parts.size())
        run = "exit " + std::to_string(rc);
    c.unread = parts[bad == parts.size() ? 0 : bad];
    c.reads.push_back("relock unread " + c.unread + ": " + (run.empty() ? part_why(got[bad], parts[bad]) : run));
}

}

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

StockCheck check_stock_slot(Adb& a, const StockModel& m, const Orientation& o, bool with_system, const Stop& stop)
{
    StockCheck c;
    std::string v, m4, vwhy, mwhy;
    bool vr = unit_md5(a, o.s_part("vendor"), kVendorBytes, v, kMd5BigMs, stop, &vwhy);
    bool mr = unit_md5(a, o.s_part("m4_os"), kM4osBytes, m4, kAdbMsgMs, stop, &mwhy);
    c.read_ok = vr && mr;
    if (vr)
        c.reads.push_back(o.s_part("vendor") + " " + v + ", row " + m.vendor.md5);
    if (mr)
        c.reads.push_back(o.s_part("m4_os") + " " + m4 + ", row " + m.m4_os.md5);
    if (!vr)
        c.why = o.s_part("vendor") + ": " + vwhy;
    else if (!mr)
        c.why = o.s_part("m4_os") + ": " + mwhy;
    const StockSet* also = nullptr;
    for (const StockSet& s : m.also)
        if (c.read_ok && v == s.vendor && m4 == s.m4_os)
            also = &s;
    if (also)
        c.reads.push_back("vendor and m4_os are Sony " + also->version + "'s");
    bool vendor_ok = v == m.vendor.md5 || also;
    if (c.read_ok && !vendor_ok && !with_system) {
        std::string out, want = instwords::avb_model(m.id, o.s_slot());
        int rc = -1, models = 0;
        bool ran = a.run("funeos-abrefill avbcheck 2>&1", out, rc, kMd5BigMs, kAdbTextMax, 0, stop), said = false,
             named = false, passed = false;
        if (!ran) {
            c.read_ok = false;
            c.why = "funeos-abrefill avbcheck: " + a.error();
        }
        for (const std::string& l : lines_of(out)) {
            if (l.rfind(instwords::kAvb, 0) != 0)
                continue;
            c.reads.push_back(l);
            said = true;
            if (l.rfind(instwords::kAvbModel, 0) == 0)
                models++;
            named = named || l == want;
            passed = passed || l == std::string(instwords::kAvbVendor) + instwords::kAvbOk;
        }
        named = named && models == 1;
        if (!said || !ran || rc != 0)
            c.reads.push_back("avbcheck " + (ran ? "exit " + std::to_string(rc) : a.error()));
        else if (passed && !named)
            c.reads.push_back("avbcheck names no " + want);
        vendor_ok = ran && rc == 0 && named && passed;
    }
    c.source_ok = c.read_ok && vendor_ok && (m4 == m.m4_os.md5 || also);
    std::vector<std::string> differ;
    bool by_vbmeta = true;
    for (const StockRelock& r : m.relock) {
        if (r.name == "system" && !with_system)
            continue;
        std::string got, why;
        bool ok = r.name == "vendor" ? vr : unit_md5(a, o.s_part(r.name), r.bytes, got, kMd5BigMs, stop, &why);
        if (r.name == "vendor")
            got = v;
        else if (ok)
            c.reads.push_back(o.s_part(r.name) + " " + got + ", row " +
                              (also && r.name == "vbmeta" ? also->vbmeta : r.md5));
        if (!ok) {
            c.read_ok = false;
            if (c.why.empty())
                c.why = o.s_part(r.name) + ": " + (r.name == "vendor" ? vwhy : why);
        }
        if (!ok || (r.name == "vbmeta" && got != r.md5)) {
            c.mismatch = r.name;
            break;
        }
        if (got != r.md5) {
            differ.push_back(r.name);
            by_vbmeta = by_vbmeta && (r.name == "boot" || r.name == "dtbo" || tree_part(r.name));
        }
    }
    if (c.read_ok && c.mismatch.empty() && !differ.empty()) {
        if (by_vbmeta)
            relock_form(a, m, o, differ, c, stop);
        else
            c.mismatch = differ[0];
    }
    if (c.read_ok && c.mismatch.empty() && c.unread.empty() && m4 != m.m4_os.md5)
        c.mismatch = "m4_os";
    if (m.relock.empty())
        c.mismatch = "relock rows";
    return c;
}

}
