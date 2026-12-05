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

std::string run_start(const std::string& data, const ReleaseIn& in, bool install, RunEnv& env, Log& log)
{
    std::string why;
    env.stock = &stock_builtin(&why);
    if (!why.empty())
        return why;
    if (install) {
        std::string heads;
        if (!in.dir.empty()) {
            std::string a30 = sony_head(in.dir, kA30Board, env.release_a30, env.a30, log);
            std::string a50 = sony_head(in.dir, kA50Board, env.release_a50, env.a50, log);
            env.a30_why = a30;
            env.a50_why = a50;
            bool upt = file_exists(path_join(in.dir, kDX160Board.file));
            std::string dx160 = upt ? release_head(in.dir, env.release_dx160) : "";
            env.dx160 = upt && dx160.empty();
            if (!dx160.empty())
                log.line(dx160 + "; the DX160 is off for this run");
            heads = a30.empty() || a50.empty() ? a30 + a50 : a30 + "; " + a50;
            heads = heads.empty() || dx160.empty() ? heads + dx160 : heads + "; " + dx160;
        }
        env.a105_why = in.dir.empty() ? a105_fetch(data, in, env.a105, log) : a105_folder(data, in, env.a105, log);
        if (env.a105.cancelled)
            return env.a105_why;
        if (!env.a105.any() && !env.a30 && !env.a50 && !env.dx160)
            return env.a105_why + (heads.empty() ? "" : "; " + heads);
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
    in.chosen = f.chosen();
    in.data = data;
    in.outcome = outcome;
    in.journal = &f.journal();
    in.log = f.key().empty() ? log.tail() : unit_log(data, f.key(), kRunReportLines);
    in.reads = f.reads();
    in.at = system_clock().unix_s();
    return in;
}

}
