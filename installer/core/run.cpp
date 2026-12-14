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

#ifdef _WIN32
bool sony_on(const std::string& data, const SonyFeed& feed, const UptBoard& b)
{
    if (!feed.latest[sony_index(b)].sha.empty())
        return true;
    for (const A30Known& k : a30_known(data)) {
        std::string sha = k.release.substr(0, k.release.find(' '));
        if (!k.cut || !k.bad.empty())
            continue;
        if (sony_kept(data, sha, b))
            return true;
        for (const FeedImage& x : feed.all)
            if (x.board == b.board && x.sha == sha)
                return true;
    }
    return false;
}
#endif

}

std::string no_release(const std::string& dir)
{
    std::vector<std::string> gone;
    if (!file_exists(path_join(dir, kA105Board.file)))
        gone.push_back(kA105Board.file);
    for (const UptBoard* b : kSonyBoards)
        if (sony_ships(*b) && !file_exists(path_join(dir, b->file)))
            gone.push_back(b->file);
    if (kDX160Ships && !file_exists(path_join(dir, kDX160Board.file)))
        gone.push_back(kDX160Board.file);
    std::string list;
    for (size_t i = 0; i < gone.size(); i++)
        list += (i == 0 ? "" : i + 1 == gone.size() ? " or " : ", ") + gone[i];
    return "no " + list + " in " + dir;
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
            for (size_t i = 0; i < kSonyCount; i++) {
                if (!sony_ships(*kSonyBoards[i]))
                    continue;
                env.sony_why[i] = sony_head(in.dir, *kSonyBoards[i], env.release_sony[i], env.sony[i], log);
                if (!env.sony_why[i].empty())
                    heads += heads.empty() ? env.sony_why[i] : "; " + env.sony_why[i];
            }
            bool upt = file_exists(path_join(in.dir, kDX160Board.file));
            if (upt && !kDX160Ships) {
                log.line(std::string("this installer does not offer ") + kDX160Board.file + "; the file is not used");
                upt = false;
            }
            std::string dx160 = upt ? release_head(in.dir, env.release_dx160) : "";
            env.dx160 = upt && dx160.empty();
            if (!dx160.empty())
                log.line(dx160 + "; the DX160 is off for this run");
            heads = heads.empty() || dx160.empty() ? heads + dx160 : heads + "; " + dx160;
        }
        env.a105_why =
            in.dir.empty() ? a105_fetch(data, in, env.a105, env.feed, log) : a105_folder(data, in, env.a105, log);
        if (env.a105.cancelled)
            return env.a105_why;
        bool listed = false;
#ifdef _WIN32
        if (in.dir.empty())
            for (const UptBoard* b : kSonyBoards)
                listed = listed || (sony_ships(*b) && sony_on(data, env.feed, *b));
#endif
        bool any_sony = false;
        for (bool on : env.sony)
            any_sony = any_sony || on;
        bool none = !env.a105.any() && !any_sony && !env.dx160;
        if (none && !listed && !in.dir.empty() && !env.a105.offered)
            env.a105_why = no_release(in.dir);
        if (none && !listed)
            return env.a105_why + (heads.empty() ? "" : "; " + heads);
        if (none && !env.a105_why.empty())
            env.warnings.push_back(env.a105_why);
    }
    if (!env.key.load_or_make(path_join(data, "adbkey"), why))
        return why;
    env.usb = usb_transport(why);
    if (!env.usb)
        return why;
    std::string awake;
    if (!env.awake.start(awake)) {
        env.warnings.push_back(awake);
        env.awake_why = awake;
    }
    if (pc_battery_low(pc_power()))
        env.warnings.push_back(fill(kPcBattery, {std::to_string(kPcBatteryLow)}));
    return "";
}

void sony_sources(const std::string& data, const ReleaseIn& in, RunEnv& env, Log& log, FlowIo& io)
{
#ifdef _WIN32
    if (!in.dir.empty())
        return;
    auto source = [&](const UptBoard& b) -> A30Fetch {
        if (!sony_on(data, env.feed, b))
            return nullptr;
        return [&data, &in, &env, &log](const UptBoard& board, const std::string& sha, A30Release& out) {
            return sony_fetch(data, in, env.feed, board, sha, out, log);
        };
    };
    for (size_t i = 0; i < kSonyCount; i++)
        if (sony_ships(*kSonyBoards[i]))
            io.fetch_sony[i] = source(*kSonyBoards[i]);
#else
    (void)data;
    (void)in;
    (void)env;
    (void)log;
    (void)io;
#endif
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
    in.log = f.key().empty() ? log.lines() : unit_log(data, f.key(), kRunReportLines);
    in.reads = f.reads();
    in.at = system_clock().unix_s();
    return in;
}

}
