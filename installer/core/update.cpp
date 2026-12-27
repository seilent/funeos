#include <algorithm>
#include <cstdio>
#include <sstream>

#include "adb.h"
#include "fastboot.h"
#include "flow.h"
#include "ops.h"
#include "os.h"

namespace fd::inst {

namespace {

constexpr const char *kUpDir = "/data/funeos/update", *kUpStuck = "not_updated", *kUpFailed = "up_failed";
constexpr uint32_t kUpFirstSeq = 5000000, kUpOlderSeq = 6001000;
constexpr uint64_t kUpMs = 900000, kUpLeaveMs = 60000, kUpRecordMs = 120000, kUpTickMs = 2000, kUpMb = 1000000;
constexpr uint64_t kUpReadMs = 20000;
constexpr uint64_t kUpArmIdleMs = 120000, kUpArmMs = 180000, kUpSpare = 64ull << 20, kUpPollMs = 2000;
constexpr size_t kUpChunk = 4 * kSyncDataMax;
constexpr int kUpTriesMin = 5;
constexpr const char* kUpBattery = "/sys/class/power_supply/max1704x_battery/capacity";

std::string mb_up(uint64_t n) { return std::to_string((n + kUpMb - 1) / kUpMb); }

std::string first_row(const std::string& s) { return trimmed(s.substr(0, s.find('\n'))); }

int own_tries(const std::string& shown)
{
    for (const std::string& l : lines_of(shown)) {
        std::string t = trimmed(l);
        size_t at = t.find(" tries ");
        uint64_t n = 0;
        if (t.rfind("slot ", 0) == 0 && t.find(" own ") != std::string::npos && at != std::string::npos &&
            fb_number(head_word(t.substr(at + 7)), n))
            return (int)std::min<uint64_t>(n, 100);
    }
    return -1;
}

std::string version_words(const FuneosRead& f)
{
    std::string v = f.player_seq > f.seq ? f.player : f.version;
    return v.empty() ? seq_words(f.runs()) : v;
}

std::string older_words(const FuneosRead& f, const Release& r, bool card)
{
    return fill(card && f.seq >= kUpOlderSeq ? kUpOlder : kUpOlderPlain, {version_words(f), r.version});
}

}

std::string seq_words(uint64_t seq)
{
    unsigned b = (unsigned)(seq >= 4005001 ? seq / 1000 : seq), fix = seq >= 4005001 ? (unsigned)(seq % 1000) : 0;
    char v[48];
    int n = snprintf(v, sizeof v, "v%u.%u.%u", b / 1000000, b / 1000 % 1000, b % 1000);
    if (fix)
        snprintf(v + n, sizeof v - (size_t)n, ".%u", fix);
    return v;
}

void Flow::own_unread()
{
    if (own_read_ || own_told_)
        return;
    own_told_ = true;
    note(kUpNoDebug);
}

bool Flow::own_version(const FuneosRead& f, const Release& r, const char* needs, bool card, Step& w)
{
    if (own_read_)
        return true;
    Against v = funeos_against(f, r.seq);
    if (v == Against::Unread) {
        io_.log.line("the funeOS version on the player did not read (" + f.why + ")");
        return true;
    }
    own_read_ = true;
    io_.log.line("funeOS on the player: " + version_words(f) + ", seq " + std::to_string(f.runs()) + "; this release " +
                 r.version);
    if (v == Against::Newer) {
        w = told(Outcome::Stopped, "older", older_words(f, r, card), state_name());
        return false;
    }
    if (v != Against::Same) {
        note(fill(kUpFromTo, {version_words(f), r.version}));
        return true;
    }
    if (io_.ui.ask(Ask::Again, fill(kUpAgain, {r.version, needs})))
        return true;
    w = io_.ui.cancelled() ? cancelled() : done("newest", fill(kUpNewest, {r.version}));
    return false;
}

bool Flow::up_tried() const { return j_.has("arm") && !j_.later("arm_refused", "arm"); }

bool Flow::up_armed() const { return j_.has("armed") && !j_.later("arm_refused", "armed"); }

bool Flow::up_gave_up() const
{
    std::string sha;
    for (const auto& l : j_.lines()) {
        if (l.first == "done" || l.first == "handed")
            sha.clear();
        if (l.first == kUpFailed)
            sha = l.second;
    }
    return rel_ && sha == rel_->sha_hex;
}

bool Flow::up_open() const
{
    return j_.flow_open() && j_.flow() == "update" && rel_ && head_word(j_.get("release")) == rel_->sha_hex;
}

Flow::Step Flow::up_stop(const std::string& code, const std::string& text, const std::string& state)
{
    if (code == kUpStuck && !lost() && !j_.add(kUpFailed, rel_->sha_hex))
        return journal_failed();
    Step s = stop(code, text);
    if (s.kind == 2 && !state.empty())
        s.res.state = state;
    return s;
}

bool Flow::up_choose(Step& w)
{
    std::string open = j_.flow_open() ? j_.flow() : "";
    up_kind_ = "reinstall";
    if (open == "install" || open == "reinstall" || !rel_ || (up_open() && up_tried()))
        return true;
    Against v = funeos_against(fune_, rel_->seq);
    if (v == Against::Unread && fune_.seq) {
        w = bounded_wait("version", kUpReadMs, "funeOS is starting.",
                         "The funeOS version on the player did not read (" + fune_.why + ").");
        return false;
    }
    wait_done("version");
    if (v == Against::Older && fune_.seq >= kUpFirstSeq && !up_gave_up())
        up_kind_ = "update";
    if (v == Against::Newer) {
        w = told(Outcome::Stopped, "older", older_words(fune_, *rel_, true), kA30StateFuneos);
        return false;
    }
    if (v != Against::Same || again_asked_)
        return true;
    again_asked_ = true;
    if (io_.ui.ask(Ask::Again, fill(kUpAgain, {rel_->version, kUpNeedsCard})))
        return true;
    w = io_.ui.cancelled() ? cancelled() : done("newest", fill(kUpNewest, {rel_->version}));
    if (w.kind == 2)
        w.res.state = kA30StateFuneos;
    return false;
}

Flow::Step Flow::up_step(const Seen& s)
{
    bool over = up_at_ && io_.clock.now_ms() + 1 - up_at_ >= kUpMs;
    switch (s.kind) {
    case UnitKind::StockMtp:
    case UnitKind::StockAdb:
    case UnitKind::StockRecovery:
        return up_stop("went_back", fill(kUpAndroid, {upper_first(rerun_word())}), kUpStateAndroid);
    case UnitKind::Fastboot:
        return told(Outcome::Stopped, "loader", fill(kUpLoader, {rerun_word()}), state_name());
    case UnitKind::FuneosNoAdb:
        if (over)
            return up_unseen();
        if (up_tried() && !up_at_)
            up_at_ = io_.clock.now_ms() + 1;
        if (up_at_)
            wait_line(kUpInstalling);
        else
            show(Gate::UsbDebug);
        return again(kUpPollMs);
    case UnitKind::Funeos: {
        Step r = up_funeos(s, over);
        if (r.kind != 2 || r.res.code != "error" || !up_at_ || over)
            return r;
        wait_line(kUpInstalling);
        return again(kUpPollMs);
    }
    default:
        break;
    }
    return again();
}

Flow::Step Flow::up_unseen()
{
    return told(Outcome::Stopped, "not_confirmed", fill(kUpUnseen, {rerun_word()}), state_name());
}

Flow::Step Flow::up_funeos(const Seen& s, bool over)
{
    Adb a(usb_, io_.clock, io_.log);
    Step w;
    if (!adb_up(s, a, w, false))
        return w;
    std::string cmdline;
    if (!sh_cat(a, "/proc/cmdline", cmdline))
        return lost() || a.restarted() ? session_lost(s)
                                       : fail("funeOS on the player did not answer (" + a.error() + ").");
    if (!cmdline_has(cmdline, "skip_initramfs"))
        return up_recovery(a, over);
    if (cmdline_value(cmdline, "androidboot.mode") == "charger") {
        show(Gate::Charger);
        return again();
    }
    std::string mode = first_row(sh_text(a, "cat " + run_file("funeos.mode")));
    std::string boot = sh_text(a, "cat /proc/sys/kernel/random/boot_id");
    if (boot.empty())
        return session_lost(s);
    if (up_at_ && j_.get("armed") == boot) {
        if (io_.clock.now_ms() + 1 - up_at_ < 2 * kUpLeaveMs) {
            wait_line(kUpInstalling);
            return again(kUpPollMs);
        }
        return told(Outcome::Failed, "restart", fill(kM500NoRestart, {rerun_word()}), state_name());
    }
    if (mode != "normal")
        return mode_hold(a, mode);
    mode_seen(mode);
    FuneosRead f = funeos_read(a);
    if (!f.seq)
        return lost() || a.restarted() ? session_lost(s)
                                       : fail("The funeOS version on the player did not read (" + f.why + ").");
    if (f.seq == rel_->seq) {
        if (!j_.add("done", unix_text()))
            return journal_failed();
        return done("updated", fill(kA30StartedVersion, {rel_->version}));
    }
    RecView v = rec_view(a);
    if (!v.read)
        return fail(misc_words(v));
    bool ours = v.record && v.kind == "update" && v.state == "armed" && v.sha == rel_->sha_hex;
    if (ours && (!up_armed() || j_.get("armed") == boot)) {
        io_.log.line("update: the player holds this update, armed");
        if (!unit_lock(a, w))
            return w;
        Step r = up_restart(a, s, boot, "sync && reboot");
        unit_unlock(a);
        return r;
    }
    if (up_armed() && j_.get("armed") != boot) {
        io_.log.line("update: seq " + std::to_string(f.seq) + " after the restart, record " +
                     (v.record ? v.kind + " " + v.state : std::string("none")) + ", result " +
                     (v.result.empty() ? "none" : journal_shown(v.result)));
        std::string noted = first_row(sh_text(a, "sed -n '/^funeos-abrefill: /p' " + run_file("funeos.log") +
                                                     " | tail -n 3 | tr '\\n' ' '"));
        if (!noted.empty())
            io_.log.line("update: " + journal_shown(noted));
        return up_stop(kUpStuck, fill(kUpNotDone, {rel_->version, version_words(f), upper_first(rerun_word())}), "");
    }
    if (rec_busy(v) || v.record)
        return bounded_wait("record", kUpRecordMs, kUpWriting, fill(kUpOther, {rerun_word()}));
    wait_done("record");
    if (up_tried()) {
        up_at_ = 0;
        if (!j_.add("arm_refused", "no record"))
            return journal_failed();
    }
    int tries = own_tries(v.text);
    if (tries >= 0 && tries < kUpTriesMin)
        return bounded_wait("tries", kUpMs, "funeOS is starting.",
                            "funeOS on the player did not finish starting in 15 minutes.");
    wait_done("tries");
    Against at = funeos_against(f, rel_->seq);
    if (at == Against::Unread)
        return bounded_wait("version", kUpReadMs, "funeOS is starting.",
                            "The funeOS version on the player did not read (" + f.why + ").");
    wait_done("version");
    if (at != Against::Older)
        return stop("older", older_words(f, *rel_, true));
    std::string cap;
    int rc = -1;
    bool read = sh(a, std::string("cat ") + kUpBattery, cap, rc) && rc == 0;
    int pct = read ? battery_level(first_row(cap)) : -1;
    if (!battery_ok(pct, std::string(kUpBattery) + ": " + (read ? first_row(cap) : "exit " + std::to_string(rc)), w))
        return w;
    if (!j_.has("from")) {
        if (!j_.add("from", std::to_string(f.runs()) + " " + journal_shown(version_words(f))))
            return journal_failed();
        std::string news = io_.a105 && rel_ == &io_.a105->latest ? io_.a105->news : "";
        std::string line = fill(kUpFromTo, {version_words(f), rel_->version});
        note(news.empty() ? line : line + "\n" + kUpNews + news);
    }
    if (!unit_lock(a, w))
        return w;
    Step r = up_push(a, s);
    if (r.kind == 1)
        r = up_arm(a, s, boot);
    unit_unlock(a);
    return r;
}

Flow::Step Flow::up_recovery(Adb& a, bool over)
{
    RecView v = rec_view(a);
    if (!v.read)
        return fail(misc_words(v));
    if (over)
        return up_unseen();
    if (rec_busy(v) || v.record) {
        if (!up_at_)
            up_at_ = io_.clock.now_ms() + 1;
        wait_done("recovery");
        wait_line(kUpInstalling);
        return again(kUpPollMs);
    }
    if (!up_armed() && v.result.empty()) {
        show(Gate::RecMenu);
        return again();
    }
    if (wait_name_ != "recovery" || io_.clock.now_ms() - wait_at_ < kUpLeaveMs)
        return bounded_wait("recovery", kUpLeaveMs, kUpInstalling, "");
    wait_done("recovery");
    io_.log.line("update: the recovery menu holds no record, result " +
                 (v.result.empty() ? "none" : journal_shown(v.result)));
    return up_stop(kUpStuck, fill(kUpInMenu, {rel_->version, upper_first(rerun_word())}), kUpStateMenu);
}

Flow::Step Flow::up_push(Adb& a, const Seen& s)
{
    const A105Release& r = *rel_;
    const std::string dir = kUpDir;
    const std::string names[2] = {dir + "/" + kA105Board.file, dir + "/" + kA105Board.sig};
    const std::string files[2] = {r.upt, r.sig};
    uint64_t sizes[2] = {r.size, 0};
    if (!file_size(r.sig, sizes[1]))
        return fail(r.sig + " did not read.");
    if (j_.get("pushed") == r.sha_hex) {
        bool held = a.sync_start();
        for (int i = 0; i < 2 && held; i++) {
            SyncStat st;
            held = a.stat(names[i], st) && (st.mode & 0170000) == 0100000 && st.size == (uint32_t)sizes[i];
        }
        a.sync_end();
        if (held)
            return now();
    }
    auto pulled = [&](bool failed) {
        return lost() || (failed && !io_.ui.cancelled() && gone(s.dev.id, 10000, s.kind));
    };
    std::string out, why, cmd = "mkdir -p " + quoted(dir) + " && rm -f";
    for (const std::string& n : names)
        cmd += " " + quoted(n) + " " + quoted(n + ".part");
    int rc = -1;
    bool ran = sh(a, cmd + " && df -Pk " + quoted(dir), out, rc);
    std::vector<std::string> rows = lines_of(out);
    std::istringstream last(rows.empty() ? "" : rows.back());
    std::string fs, blocks, used, avail;
    uint64_t kb = 0, all = 0;
    if (!ran || rc != 0 || !(last >> fs >> blocks >> used >> avail) || !fb_number(avail, kb) || !fb_number(blocks, all))
        return pulled(!ran) ? reconnect()
                            : fail("The free space on the player did not read (" +
                                   (!ran ? a.error() : "exit " + std::to_string(rc)) + ").");
    uint64_t total = sizes[0] + sizes[1], need = total + std::max<uint64_t>(kUpSpare, all * 1024 / 20);
    uint64_t sent = 0, said = 0;
    if (kb * 1024 < need)
        return stop("player_space", fill(kUpRoom, {mb_up(need), mb_up(kb * 1024), rerun_word()}));
    auto tick = [&](const char* words, uint64_t n) {
        sent += n;
        uint64_t t = io_.clock.now_ms() + 1;
        if (said && t - said < kUpTickMs && sent != total)
            return;
        said = t;
        wait_line(fill(words, {mb_up(sent), mb_up(total)}));
    };
    const std::string parts[2] = {names[0] + ".part", names[1] + ".part"}, shas[2] = {r.sha_hex, sha256_file(r.sig)};
    why = send_files(a, parts, files, 2, 0600, kUpChunk, [&](uint64_t n) { tick(kM500Copying, n); });
    sent = said = 0;
    if (why.empty())
        why = check_files(a, parts, sizes, shas, 2, [&](uint64_t n) { tick(kM500Checking, n); });
    if (pulled(!why.empty()))
        return reconnect();
    if (why.empty()) {
        cmd = "mv " + quoted(parts[0]) + " " + quoted(names[0]) + " && mv " + quoted(parts[1]) + " " +
              quoted(names[1]) + " && sync";
        ran = sh(a, cmd, out, rc);
        if (pulled(!ran))
            return reconnect();
        if (!ran || rc != 0)
            why = !ran ? a.error() : "exit " + std::to_string(rc);
    }
    if (!why.empty()) {
        sh_ok(a, "rm -f " + quoted(parts[0]) + " " + quoted(parts[1]));
        return io_.ui.cancelled() ? cancelled() : fail(fill(kM500NotCopied, {why, io_.ui.retry(true)}));
    }
    if (!j_.add("pushed", r.sha_hex))
        return journal_failed();
    return io_.ui.cancelled() ? cancelled() : now();
}

Flow::Step Flow::up_arm(Adb& a, const Seen& s, const std::string& boot)
{
    return up_restart(a, s, boot,
                      "echo step busy && test ! -e " + run_file("funeos.writing") +
                          " && echo step arm && funeos-abrefill arm --player-off update " +
                          quoted(std::string(kUpDir) + "/" + kA105Board.file) +
                          " 2>&1 && echo step reboot && sync && reboot");
}

Flow::Step Flow::up_restart(Adb& a, const Seen& s, const std::string& boot, const std::string& cmd)
{
    if (!j_.add("arm", rel_->sha_hex))
        return journal_failed();
    wait_line(kUpInstalling);
    std::string text, out;
    int rc = -1;
    bool ran = a.exec(adb_wrap(cmd), [&](const uint8_t* p, size_t n) {
        if (n > kAdbTextMax - text.size())
            return false;
        text.append((const char*)p, n);
        return true;
    }, kUpArmIdleMs, "", kUpArmMs);
    bool read = ran && adb_unwrap(text, out, rc);
    std::string step, why;
    const std::string mark = "funeos-abrefill: arm refused: ";
    for (const std::string& l : lines_of(read ? out : text)) {
        std::string t = trimmed(l);
        if (t.rfind("step ", 0) == 0)
            step = t.substr(5);
        else if (t.rfind(mark, 0) == 0)
            why = t.substr(mark.size());
        else if (why.empty() && step == "arm")
            why = t;
    }
    bool resent = cmd.rfind("echo", 0) != 0 && (ran || lost());
    bool sent = step == "reboot" || (read && rc == 0) || resent;
    if (sent) {
        io_.log.line("update: armed " + rel_->version + ", restart sent" +
                     (read ? " (rc " + std::to_string(rc) + ")" : ""));
        lock_owner_.clear();
        up_at_ = io_.clock.now_ms() + 1;
        if (!j_.add("armed", boot))
            return journal_failed();
        none_line(kUpInstalling);
        a.close();
        if (!gone(s.dev.id, kUpLeaveMs, s.kind))
            io_.log.line("update: the player is still on USB " + std::to_string(kUpLeaveMs / 1000) +
                         " s after the restart was sent");
        return again();
    }
    if (!read && (step == "arm" || step.empty())) {
        io_.log.line("update: the arm was cut (" + (ran ? std::string("no rc line") : a.error()) + ")");
        if (lost())
            up_at_ = io_.clock.now_ms() + 1;
        return lost() ? reconnect() : fail("funeOS on the player did not answer (" + a.error() + ").");
    }
    why = why.empty() ? "step " + (step.empty() ? std::string("none") : step) : why;
    io_.log.line("update: not armed, " + journal_shown(why));
    if (!j_.add("arm_refused", journal_shown(why)))
        return journal_failed();
    if (lost())
        return reconnect();
    if (step == "busy")
        return bounded_wait("busy", kUpRecordMs, kUpWriting, fill(kUpOther, {rerun_word()}));
    if (why == "older")
        return stop("older", older_words(fune_, *rel_, true));
    return up_stop(kUpStuck, fill(kUpRefused, {journal_shown(why), upper_first(rerun_word())}), "");
}

}
