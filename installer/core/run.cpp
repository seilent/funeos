#include "run.h"

#include "clock.h"
#include "gates.h"
#include "os.h"

namespace fd::inst {

std::string release_line(const Release& r) { return "funeOS " + r.version + ", seq " + std::to_string(r.seq); }

std::string run_start(const std::string& data, const std::string& release_dir, bool install, RunEnv& env)
{
    std::string why;
    env.stock = &stock_builtin(&why);
    if (!why.empty())
        return why;
    if (install) {
        why = release_check(release_dir, release_policy(), env.release);
        if (!why.empty())
            return file_exists(env.release.upt) ? why : why + ". " + kExtractFirst;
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
    in.serial = f.serial();
    in.folder = f.folder();
    in.data = data;
    in.outcome = outcome;
    in.journal = &f.journal();
    in.log = f.serial().empty() ? log.tail() : unit_log(data, f.serial(), kRunReportLines);
    in.reads = f.reads();
    in.at = system_clock().unix_s();
    return in;
}

}
