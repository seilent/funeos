#include <sstream>

#include "flow.h"
#include "mtk.h"
#include "ops.h"

namespace fd::inst {

namespace {

bool sha_form(const std::string& s)
{
    return s.size() == 64 && s.find_first_not_of("0123456789abcdef") == std::string::npos;
}

}

Flow::Step Flow::a30_step(const Seen& s)
{
    bool entry = s.kind == UnitKind::A30Download;
    if (kind_.empty()) {
        std::string why;
        if (!pending_start(why))
            return told(Outcome::Failed, "journal", why, state_name());
        std::string series = entry ? "" : a30_series(s.dev);
        bool funeos = s.kind == UnitKind::A30Funeos || s.kind == UnitKind::A50Funeos;
        if (want_ == "install") {
            std::string refused = a30_whole(series);
            if (!refused.empty())
                return told(Outcome::Failed, "release", refused, state_name());
        }
        start_flow(want_ != "install" ? want_ : funeos ? "a30-update" : "a30-install", series);
        if (!entry && !s.dev.serial.empty())
            j_.add("serial", s.dev.serial);
        if (!io_.folder.empty())
            j_.add("folder", io_.folder);
        if (j_.broken())
            return journal_failed();
    }
    if (!entry)
        return again();
    Mtk m(usb_, io_.clock, io_.log);
    MtkError e = m.open(s.dev);
    if (e.ok())
        e = m.load_da();
    if (!e.ok()) {
        bool opened = !m.id().empty();
        m.close();
        if (!opened)
            return open_failed(e.usb, s.dev, e.step);
        if (e.status == MtkStatus::Chip)
            return told(Outcome::Stopped, "other_device", kA30OtherDevice, state_name());
        return told(Outcome::Stopped, "no_session", fill(kA30NoSession, {mtk_error_text(e)}), state_name());
    }
    std::string why, key = a30_key(m.emmc().cid, why);
    Step w;
    bool begun = !key.empty() && bind(key, w) && begin(s, "", w);
    bool ran = begun && j_.add("run", run_id_ + " " + unix_text());
    if (ran)
        w = told(Outcome::Stopped, "not_built", kA30NotBuilt, state_name());
    bool ended = m.finish().ok();
    if (ended)
        lost_at_ = usb_.lost;
    m.close();
    if (key.empty())
        w = told(Outcome::Stopped, "cid", why, state_name());
    else if (begun && !ran)
        w = journal_failed();
    if (!ended && !lost() && w.kind == 2)
        w.res.text += std::string(" ") + kA30NoEnd;
    return w;
}

std::string Flow::a30_whole(const std::string& series)
{
    struct File {
        const A30Release* head;
        const std::string& why;
        const UptBoard& board;
        A30Release& whole;
    };
    File files[] = {{io_.release_a30, io_.a30_why, kA30Board, a30_rel_},
                    {io_.release_a50, io_.a50_why, kA50Board, a50_rel_}};
    std::string names, refused;
    bool any = false;
    for (File& f : files) {
        if (!series.empty() && series != f.board.board)
            continue;
        names += (names.empty() ? "" : " or ") + std::string(f.board.file);
        if (!f.head) {
            if (!f.why.empty() && refused.empty())
                refused = fill(kA30ReleaseBad, {f.board.file, f.why, rerun_word()});
            continue;
        }
        wait_line(std::string("Checking ") + f.board.file + ".");
        std::string why = release_check(f.head->dir, release_policy(), f.board, f.whole);
        if (why.empty()) {
            any = true;
            continue;
        }
        io_.log.line(why + "; the " + f.board.label + " series is off for this run");
        if (refused.empty())
            refused = fill(kA30ReleaseBad, {f.whole.upt, why, rerun_word()});
    }
    return any ? "" : !refused.empty() ? refused : fill(kA30NoRelease, {names});
}

const A30Release* Flow::a30_release(const std::string& series) const
{
    bool a50 = series == kA50Board.board;
    const A30Release& r = a50 ? a50_rel_ : a30_rel_;
    const UptBoard& b = a50 ? kA50Board : kA30Board;
    return (a50 || series == kA30Board.board) && r.whole && r.board == &b ? &r : nullptr;
}

bool Flow::a30_mode(bool wrote, Step& w)
{
    bool resume = kind_ != "a30-restore" && kind_ != "a30-backup" && wrote;
    std::istringstream line(j_.get("release"));
    std::string sha, version, last = j_.flow(), series = j_.get("series"), code, why;
    line >> sha >> version;
    if (kind_ == "a30-backup" && wrote) {
        bool restore = last == "a30-restore";
        code = restore ? "restore_cut" : "install_cut";
        why = restore ? fill(kA30RestoreCut, {"back it up"}) : kA30BackupCut;
    } else if (resume && last != "a30-install" && last != "a30-update") {
        code = "restore_cut";
        why = fill(kA30RestoreCut, {"install funeOS"});
    } else if (resume && !sha_form(sha)) {
        code = "release_unread";
        why = kA30CutUnread;
        io_.log.line("the cut flow's release line reads '" + journal_shown(j_.get("release")) + "'");
    } else if (resume && pending_.has("series") && head_word(pending_.get("release")) != sha) {
        code = "other_release";
        std::string file = series == kA50Board.board   ? kA50Board.file
                           : series == kA30Board.board ? kA30Board.file
                                                       : "a30.upg or a50.upg";
        why = fill(kA30CutRelease, {journal_shown(version), file});
    }
    if (!why.empty()) {
        w = told(Outcome::Stopped, code, why, state_name());
        return false;
    }
    if (resume)
        kind_ = "a30-resume";
    return true;
}

std::string Flow::a30_state() const
{
    if (j_.has("done"))
        return j_.flow() == "a30-restore" ? kA30StateSony : kA30StateFuneos;
    if (head_word(j_.get("stop")) == "rolled_back")
        return kA30StateBack;
    if (journal_broken(j_) || j_.has("write") || j_.has("rollback"))
        return kA30StateCut;
    return "Nothing on the player was changed.";
}

}
