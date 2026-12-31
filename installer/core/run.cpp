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

bool sony_on(const std::string& data, const SonyFeed& feed, const UptBoard& b)
{
    if (feed.of(b))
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

bool dx160_on(const std::string& data, const SonyFeed& feed)
{
    return feed.of(kDX160Board) || !dx160_cut(data).empty();
}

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
    if (kM500Ships && !file_exists(path_join(dir, kM500Board.file)))
        gone.push_back(kM500Board.file);
    std::string list;
    for (size_t i = 0; i < gone.size(); i++)
        list += (i == 0 ? "" : i + 1 == gone.size() ? " or " : ", ") + gone[i];
    return "no " + list + " in " + dir;
}

bool version_pick(const std::string& data, ReleaseIn& in, const std::string& pick, const std::string& asked, Ui& ui,
                  VersionPick& got, std::string& why, Log& log)
{
    std::vector<FeedImage> rows;
    std::string bad = in.dir.empty() ? feed_images(data, in, pick, rows, log) : "";
    VersionPick was = got;
    got = VersionPick::None;
    in.want.clear();
    why.clear();
    if (in.cancelled && in.cancelled())
        return false;
    if (!in.dir.empty() || (!bad.empty() && was == VersionPick::Newest))
        return true;
    size_t at = 0;
    if (!asked.empty()) {
        std::string names;
        for (at = 0; at < rows.size() && rows[at].version != asked; at++)
            names += (names.empty() ? "" : ", ") + rows[at].version;
        if (at == rows.size())
            why = !bad.empty() || names.empty() ? fill(kNotDownloaded, {!bad.empty() ? bad : kNotListed, in.retry})
                                                : fill(kVersionOff, {asked, names});
        if (!why.empty())
            return false;
    } else if (rows.size() < 2) {
        return true;
    } else {
        std::vector<std::string> shown;
        for (const FeedImage& r : rows)
            shown.push_back(fill(shown.empty() ? kVersionNewest : kVersionRow, {r.version, r.published.substr(0, 10)}));
        int n = ui.version(kVersionAsk, shown);
        if (n < 0 || (size_t)n >= rows.size())
            return false;
        at = (size_t)n;
    }
    in.want = rows[at].version;
    got = at ? VersionPick::Older : VersionPick::Newest;
    log.line("version " + in.want + ", " + std::to_string(at + 1) + " of " + std::to_string(rows.size()));
    return true;
}

std::string run_start(const std::string& data, const ReleaseIn& in, bool install, const std::string& pick, RunEnv& env,
                      Log& log)
{
    std::string why;
    env.stock = &stock_builtin(&why);
    if (!why.empty())
        return why;
    if (install) {
        log.line("player " + pick);
        const UptBoard* sony = sony_board(pick);
        bool a105 = pick == "a105";
        std::string heads;
        if (!in.dir.empty() && sony) {
            size_t i = sony_index(*sony);
            env.sony_why[i] = sony_head(in.dir, *sony, env.release_sony[i], env.sony[i], log);
            heads = env.sony_why[i];
        }
        if (!in.dir.empty() && player_board(pick) == Board::DX160 && file_exists(path_join(in.dir, kDX160Board.file))) {
            heads = release_head(in.dir, env.release_dx160);
            env.dx160 = heads.empty();
            if (!heads.empty())
                log.line(heads + "; the DX160 is off for this run");
        }
        if (!in.dir.empty() && player_board(pick) == Board::M500 && file_exists(path_join(in.dir, kM500Board.file))) {
            heads = release_head(in.dir, env.release_m500);
            env.m500 = heads.empty();
            if (!heads.empty())
                log.line(heads + "; the M500 is off for this run");
        }
        if (a105)
            env.a105_why = in.dir.empty() ? a105_fetch(data, in, true, env.a105, env.feed, log)
                                          : a105_folder(data, in, env.a105, log);
        bool listed = false;
        Board own = player_board(pick);
        if ((sony || own == Board::DX160 || own == Board::M500) && in.dir.empty()) {
            env.a105_why = a105_fetch(data, in, false, env.a105, env.feed, log);
            listed = !env.a105.cancelled && ((sony && sony_on(data, env.feed, *sony)) ||
                                             (own == Board::DX160 && dx160_on(data, env.feed)));
        }
        if (env.a105.cancelled)
            return env.a105_why;
        bool any_sony = false;
        for (bool on : env.sony)
            any_sony = any_sony || on;
        bool none = !env.a105.any() && !any_sony && !env.dx160 && !env.m500;
        bool held = a105 ? env.a105.offered || !env.a105.refused.empty() || !env.a105.failed.empty()
                         : !env.a105_why.empty() || !heads.empty();
        if (none && !listed && held) {
            if (env.a105_why.empty())
                env.a105_why = heads;
            return env.a105_why;
        }
        if (none && listed && !env.a105_why.empty())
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
    if (!in.dir.empty())
        return;
    auto source = [&](const UptBoard& b) -> A30Fetch {
        if (!sony_on(data, env.feed, b))
            return nullptr;
        return [&data, &in, &env, &log](const UptBoard& board, const std::string& sha, A30Release& out) {
            return sony_fetch(data, in, env.feed, board, sha, out, log);
        };
    };
    if (player_board(io.pick) == Board::DX160 && dx160_on(data, env.feed))
        io.fetch_dx160 = [&data, &in, &env, &log](const std::string& sha, DX160Release& out) {
            return dx160_fetch(data, in, env.feed, sha, out, log);
        };
    if (player_board(io.pick) == Board::M500)
        io.fetch_m500 = [&data, &in, &env, &log](M500Release& out) {
            return m500_fetch(data, in, env.feed, out, log);
        };
    for (size_t i = 0; i < kSonyCount; i++)
        if (sony_ships(*kSonyBoards[i]) && io.pick == kSonyBoards[i]->board)
            io.fetch_sony[i] = source(*kSonyBoards[i]);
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
