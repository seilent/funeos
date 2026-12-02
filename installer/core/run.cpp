#include "run.h"

#include "clock.h"
#include "gates.h"
#include "os.h"

namespace fd::inst {

namespace {

std::string sony_head(const std::string& dir, const UptBoard& b, A30Release& out, bool& on, Log& log)
{
    bool upg = file_exists(path_join(dir, b.file));
    std::string head = upg ? release_head(dir, b, out) : "";
    on = upg && head.empty();
    if (!head.empty())
        log.line(head + "; the " + b.label + " series is off for this run");
    return head;
}

}

std::string release_line(const Release& r) { return "funeOS " + r.version + ", seq " + std::to_string(r.seq); }

std::string run_start(const std::string& data, const std::string& release_dir, bool install, RunEnv& env, Log& log)
{
    std::string why;
    env.stock = &stock_builtin(&why);
    if (!why.empty())
        return why;
    if (install) {
        std::string a30 = sony_head(release_dir, kA30Board, env.release_a30, env.a30, log);
        std::string a50 = sony_head(release_dir, kA50Board, env.release_a50, env.a50, log);
        bool upt = file_exists(path_join(release_dir, kDX160Board.file));
        std::string dx160 = upt ? release_head(release_dir, env.release_dx160) : "";
        env.dx160 = upt && dx160.empty();
        if (!dx160.empty())
            log.line(dx160 + "; the DX160 is off for this run");
        std::string checked = release_check(release_dir, release_policy(), env.release_a105);
        bool missing = !file_exists(env.release_a105.upt);
        env.a105 = checked.empty();
        env.a105_why = env.a105 || !missing ? checked : checked + ". " + kExtractFirst;
        std::string heads = a30.empty() || a50.empty() ? a30 + a50 : a30 + "; " + a50;
        heads = heads.empty() || dx160.empty() ? heads + dx160 : heads + "; " + dx160;
        if (!env.a105 && !env.a30 && !env.a50 && !env.dx160)
            return env.a105_why + (heads.empty() ? "" : (missing ? " " : "; ") + heads);
    }
    if (!env.key.load_or_make(path_join(data, "adbkey"), why))
        return why;
    env.usb = usb_transport(why);
    if (!env.usb)
        return why;
    std::string awake;
    if (!env.awake.start(awake))
        env.warnings.push_back(awake);
    if (pc_battery_low(pc_power()))
        env.warnings.push_back(fill(kPcBattery, {std::to_string(kPcBatteryLow)}));
    return "";
}

ReportIn run_report(const Flow& f, const Log& log, const std::string& data, const std::string& version,
                    const std::string& outcome)
{
    ReportIn in;
    in.version = version;
    in.serial = f.key();
    in.folder = f.folder();
    in.data = data;
    in.outcome = outcome;
    in.journal = &f.journal();
    in.log = f.key().empty() ? log.tail() : unit_log(data, f.key(), kRunReportLines);
    in.reads = f.reads();
    in.at = system_clock().unix_s();
    return in;
}

}
