#include "wizard.h"

#include <windows.h>
#include <commctrl.h>
#include <prsht.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <algorithm>
#include <cstdio>
#include <memory>
#include <vector>

#include "../core/clock.h"
#include "../core/flow.h"
#include "../core/log.h"
#include "../core/ops.h"
#include "../core/os.h"
#include "../core/report.h"
#include "../core/run.h"
#include "drivers.h"
#include "resource.h"
#include "route.h"

#ifndef PSH_AEROWIZARD
#define PSH_AEROWIZARD 0x00004000
#endif
#ifndef PW_RENDERFULLCONTENT
#define PW_RENDERFULLCONTENT 0x00000002
#endif

namespace fd::inst {

namespace {

constexpr UINT kEventMsg = WM_APP + 1, kApplyMsg = WM_APP + 2, kShotMs = 1500, kListMs = 1000, kOutdatedMs = 5000,
               kLeaveMs = 500;
constexpr UINT_PTR kShotTimer = 1;
constexpr int kPages = (int)Page::Count;
constexpr int kRelated = 4, kUnrelated = 7;
const wchar_t* const kCaption = L"funeOS installer";
const char* const kIntro =
    kM500Ships && kDX160Ships
        ? (kA40Ships ? "Install or update funeOS on a Sony NW-A105, NW-A30 series, NW-A40 series or NW-A50 series "
                       "player, an iBasso DX160 or a HiBy M500, or restore the player's own firmware."
                     : "Install or update funeOS on a Sony NW-A105, NW-A30 series or NW-A50 series player, an iBasso "
                       "DX160 or a HiBy M500, or restore the player's own firmware.")
    : kM500Ships
        ? (kA40Ships ? "Install or update funeOS on a Sony NW-A105, NW-A30 series, NW-A40 series or NW-A50 series "
                       "player or a HiBy M500, or restore the player's own firmware."
                     : "Install or update funeOS on a Sony NW-A105, NW-A30 series or NW-A50 series player or a HiBy "
                       "M500, or restore the player's own firmware.")
    : kDX160Ships
        ? (kA40Ships ? "Install or update funeOS on a Sony NW-A105, NW-A30 series, NW-A40 series or NW-A50 series "
                       "player or an iBasso DX160, or restore the player's own firmware."
                     : "Install or update funeOS on a Sony NW-A105, NW-A30 series or NW-A50 series player or an iBasso "
                       "DX160, or restore the player's own firmware.")
        : (kA40Ships ? "Install or update funeOS on a Sony NW-A105, NW-A30 series, NW-A40 series or NW-A50 series "
                       "player, or restore the player's own firmware."
                     : "Install or update funeOS on a Sony NW-A105, NW-A30 series or NW-A50 series player, or restore "
                       "the player's own firmware.");
const char* const kRerun = "select Retry";
const char* const kStartOver = "select Cancel, then Retry";
const char* const kOtherFolder = "select Cancel, then Use another backup folder, then Retry";
const char* const kLoadFolder = "select Use another backup folder, then Retry";
const char* const kSetFolder = "select Use another backup folder, choose the folder with its backup, then Retry";
const char* const kRestoreIbasso = "choose Restore the player's own firmware, then Restore iBasso firmware (DX160)";
const char* const kRestoreHiby = "choose Restore the player's own firmware, then Restore HiBy firmware (M500)";
const char* const kRestoreSonyLabel = kA40Ships ? "Restore Sony firmware (NW-A30, NW-A40 and NW-A50 series)"
                                                : "Restore Sony firmware (NW-A30 and NW-A50 series)";
const std::string kRestoreSony = std::string("choose Restore the player's own firmware, then ") + kRestoreSonyLabel;
const char* const kInstallFuneos = "choose Install or update funeOS";
const char* const kFromFolder = "Select Use funeOS from a folder, then Retry.";
const char* const kShotFolder = "C:\\Users\\username\\funeOS backup\\0123456789abcdef";
const char* const kShotA30 = "C:\\Users\\username\\funeOS backup\\a30-0123456789abcdef0123456789abcdef";
const char* const kShotDx160 = "C:\\Users\\username\\funeOS backup\\dx160-0123456789abcdef0123456789abcdef";
const char* const kShotM500 = "C:\\Users\\username\\funeOS backup\\m500-0123456789abcdef0123456789abcdef";
const char* const kStopsAfter = "Stopping after this step.";
const char* const kNoWorker = "The installer did not start.";
const char* const kDriverWait = "Waiting for the driver install to finish.";
const char* const kDriverAgain = "Select Install driver to try again.";
const char* const kFolderLine = "Backup folder: ";
const char* const kReleaseLine = "funeOS folder: ";
const char* const kSavedLine = "The log is on the Desktop: ";

const int kTemplates[kPages] = {IDD_WELCOME, IDD_RELEASE,   IDD_CONNECT, IDD_PREPARE,  IDD_CHECKS,   IDD_CHOICES,
                                IDD_ERASE,   IDD_FILES,     IDD_UNLOCK,  IDD_RECOVERY, IDD_HANDOFF,  IDD_DONE,
                                IDD_RESTORE, IDD_RESTORING, IDD_CONFIRM, IDD_STOP,     IDD_DOWNLOAD, IDD_WRITING,
                                IDD_PLAYER,  IDD_UNIT,      IDD_VERSION};

enum class Ev { Show, Note, Ask, Choose, Pick, Unit, End, Report, Driver, Boards, Outdated };

struct Event {
    Ev kind = Ev::Show;
    Page page = Page::Connect, next = Page::Count;
    Gate gate = Gate::None;
    Ask ask = Ask::Erase;
    bool a30 = false;
    int plugged = -1;
    LONG gen = 0;
    std::string text, extra;
    std::vector<std::string> notes, players;
    std::vector<Board> boards;
    Choices choices;
    FlowResult result;
};

struct PageState {
    std::string text, status;
    Gate gate = Gate::None;
};

struct App {
    WizardArgs args;
    HINSTANCE inst = nullptr;
    HWND sheet = nullptr, sink = nullptr;
    HWND pages[kPages] = {};
    int pictures[kPages] = {};
    PageState state[kPages];
    Page shown = Page::Welcome, target = Page::Welcome, after = Page::Count;
    std::vector<Page> trail;
    Page shot = Page::Count;
    int shot_rc = 0;
    bool back = false, waiting = false, answer = false, driver_busy = false, quit = false, show_load = false;
    bool show_release = false, a30_end = false;
    std::string mode = "install", folder, release_dir, stop_state;
    HANDLE worker = nullptr, driver = nullptr, answered = nullptr, report_ev = nullptr;
    Choices choice;
    volatile LONG cancel = 0, report = 0, driver_run = 0;
    CRITICAL_SECTION lock;
    std::vector<std::string> driver_log;
    DriverDev driver_dev;
    Journal last_journal;
    ReportIn last;
    std::string last_log;
    bool have_last = false;
    HANDLE lister = nullptr, list_ev = nullptr;
    volatile LONG list_gen = 0;
    std::string list_why;
    std::vector<Board> boards;
    std::vector<std::string> offered;
    std::string pick, version;
    VersionPick version_pick = VersionPick::None;
    bool unpicked = false, own_row = false;
    int row = 0;
    std::vector<std::string> unit_rows;
    int unit_plugged = -1, unit_at = -1;
};

App* g = nullptr;

PageState& st(Page p) { return g->state[(int)p]; }

bool post(Event* e)
{
    if (PostMessageW(g->sink, kEventMsg, 0, (LPARAM)e))
        return true;
    delete e;
    return false;
}

std::string want_of(const std::string& mode)
{
    return mode == "auto"     ? "ra"
           : mode == "locked" ? "r3"
           : mode == "sony"   ? "a30-restore"
           : mode == "ibasso" ? "dx160-restore"
           : mode == "hiby"   ? "m500-restore"
           : mode == "logs"   ? "logs"
                              : "install";
}

std::string funeos_folder() { return !g->release_dir.empty() ? g->release_dir : g->args.release_dir; }

ReportIn report_in(const Flow& f, const Log& log, const std::string& outcome, const std::string& release)
{
    ReportIn in = run_report(f, log, g->args.data, g->args.version, outcome);
    in.release = release;
    return in;
}

ReportIn start_in(const Log& log, const std::string& outcome, const std::string& release)
{
    ReportIn in;
    in.version = g->args.version;
    in.folder = !g->folder.empty() ? g->folder : g->args.folder;
    in.release = release;
    in.data = g->args.data;
    in.outcome = outcome;
    in.log = log.lines();
    in.at = system_clock().unix_s();
    return in;
}

class WizardUi : public Ui {
public:
    WizardUi(const std::string& want, Log& log, const std::string& rel) : want_(want), log_(log), release_(rel) {}

    void attach(const Flow* f) { flow_ = f; }

    void gate(Gate gt, const std::string& text) override
    {
        Event* e = new Event;
        e->gate = gt == Gate::Driver && !driver_ok_ ? Gate::Wait : gt;
        e->page = installs() ? Page::Unlock : gate_page(gt, journal(), want_);
        const char* here = download_ ? kDriverDownloadHere
                           : rk_     ? kDriverRkHere
                           : loader_ ? kDriverLoaderHere
                                     : kDriverHere;
        e->text = gt == Gate::Driver && driver_ok_ && g->args.here ? here : text;
        post(e);
    }

    void say(const std::string& line) override
    {
        Event* e = new Event;
        e->kind = Ev::Note;
        e->page = installs() ? Page::Unlock : phase_page(journal(), want_);
        e->text = line;
        post(e);
    }

    void clear_note() override { say(""); }

    bool ask(Ask a, const std::string& text) override
    {
        Event* e = new Event;
        e->kind = Ev::Ask;
        e->ask = a;
        e->page = ask_page(a);
        e->next = answer_page(a, journal(), want_);
        e->text = text;
        return post(e) && wait();
    }

    bool choose(Choices& c, const std::vector<std::string>& notes) override
    {
        Event* e = new Event;
        e->kind = Ev::Choose;
        e->page = Page::Choices;
        e->choices = c;
        e->notes = notes;
        if (!post(e) || !wait())
            return false;
        c = g->choice;
        return true;
    }

    std::string pick(const std::vector<std::string>& players) override
    {
        Event* e = new Event;
        e->kind = Ev::Pick;
        e->page = Page::Player;
        e->players = players;
        return post(e) && wait() ? g->pick : "";
    }

    int version(const std::string& text, const std::vector<std::string>& rows) override
    {
        return listed(Page::Version, text, rows, 0);
    }

    int unit(const std::string& text, const std::vector<std::string>& rows, int plugged, bool) override
    {
        return listed(Page::Unit, text, rows, plugged);
    }

    int listed(Page p, const std::string& text, const std::vector<std::string>& rows, int plugged)
    {
        Event* e = new Event;
        e->kind = Ev::Unit;
        e->page = p;
        e->text = text;
        e->notes = rows;
        e->plugged = plugged;
        return post(e) && wait() ? g->unit_at : -1;
    }

    bool cancelled() override
    {
        service();
        return g->cancel != 0;
    }

    std::string rerun(bool) override { return kRerun; }

    std::string retry(bool) override { return "Select Retry to try again."; }

    std::string restore_android() override
    {
        return "Choose Restore Android, erase funeOS (NW-A105) on the Restore page";
    }

    std::string restore_locked() override
    {
        return "choose Restore Android, erase funeOS, relock bootloader (NW-A105) on the Restore page";
    }

    std::string start_over(bool) override { return kStartOver; }

    std::string other_folder(bool stopped) override
    {
        return stopped ? kLoadFolder : kOtherFolder;
    }

    std::string release_folder() override { return kFromFolder; }

    std::string install_funeos() override { return kInstallFuneos; }

    std::string restore_sony(bool again) override
    {
        return again ? kRerun : kRestoreSony;
    }

    std::string restore_ibasso(bool again) override
    {
        return again ? kRerun : kRestoreIbasso;
    }

    std::string restore_hiby(bool again) override { return again ? kRerun : kRestoreHiby; }

    std::string set_folder() override
    {
        return kSetFolder;
    }

    void driver(const UsbDevice& d) override
    {
        DriverDev dev;
        driver_ok_ = driver_dev(d, dev);
        loader_ = driver_ok_ && dev.compatible == kFastbootCompat;
        download_ = driver_ok_ && dev.vid == kMtkVid;
        rk_ = driver_ok_ && dev.compatible == kRkCompat;
        EnterCriticalSection(&g->lock);
        g->driver_dev = driver_ok_ ? dev : DriverDev();
        LeaveCriticalSection(&g->lock);
    }

    DriverRun driver_run() override { return (DriverRun)g->driver_run; }

    void tick() override { service(); }

private:
    const Journal& journal() const { return flow_ ? flow_->journal() : empty_; }

    bool installs() const { return flow_ && flow_->own_installs(); }

    bool wait()
    {
        HANDLE ev[2] = {g->answered, g->report_ev};
        while (WaitForMultipleObjects(2, ev, FALSE, INFINITE) == WAIT_OBJECT_0 + 1)
            service();
        return g->answer && !g->cancel;
    }

    void service()
    {
        std::vector<std::string> lines;
        EnterCriticalSection(&g->lock);
        lines.swap(g->driver_log);
        LeaveCriticalSection(&g->lock);
        for (const std::string& l : lines)
            log_.line("driver: " + l);
        if (!InterlockedExchange(&g->report, 0))
            return;
        Event* e = new Event;
        e->kind = Ev::Report;
        ReportIn in = flow_ ? report_in(*flow_, log_, "running", release_) : start_in(log_, "running", release_);
        e->text = write_log(in, desktop_dir(), e->extra);
        log_.line(saved_line(in, e->text, e->extra));
        post(e);
    }

    std::string want_;
    Log& log_;
    std::string release_;
    const Flow* flow_ = nullptr;
    Journal empty_;
    bool driver_ok_ = true, loader_ = false, download_ = false, rk_ = false;
};

DWORD WINAPI work(void* lister)
{
    if (lister) {
        WaitForSingleObject(lister, INFINITE);
        CloseHandle(lister);
    }
    Clock& clock = system_clock();
    Log log(clock);
    log.open(log_path(g->args.data, clock.unix_s(), ""));
    log.line(g->args.token);
    log.line(tool_banner(g->args.version));
    bool install = g->mode == "install", picked = install || g->mode == "logs";
    ReleaseIn rel;
    rel.dir = funeos_folder();
    if (!rel.dir.empty())
        log.line(kReleaseLog + rel.dir, true);
    WizardUi ui(want_of(g->mode), log, rel.dir);
    Event* end = new Event;
    end->kind = Ev::End;
    RunEnv env;
    if (!g->args.feed.empty())
        rel.feed = g->args.feed;
    rel.version = g->args.version;
    rel.rerun = ui.rerun(true);
    rel.retry = ui.retry(true);
    rel.again = true;
    rel.cancelled = [&ui] { return ui.cancelled(); };
    rel.say = [](const std::string& line) {
        Event* e = new Event;
        e->page = Page::Release;
        e->text = line;
        post(e);
    };
    std::string pick = picked ? g->pick : "", why;
    if (picked && pick.empty())
        pick = ui.pick(shipped_players());
    VersionPick version = g->version.empty() ? VersionPick::None : g->version_pick;
    bool chosen = !install || pick.empty() || version_pick(g->args.data, rel, pick, g->version, ui, version, why, log);
    if (chosen && version != VersionPick::None) {
        g->version = rel.want;
        g->version_pick = version;
    }
    if ((picked && pick.empty()) || (!chosen && why.empty())) {
        log.line("cancelled");
        end->result = {Outcome::Cancelled, "cancel", "Stopped after the last step.",
                       "Nothing on the player was changed."};
        g->last = start_in(log, std::string(outcome_name(Outcome::Cancelled)) + " cancel", rel.dir);
        g->have_last = true;
        g->last_log = log.path();
        post(end);
        return 0;
    }
    if (why.empty())
        why = run_start(g->args.data, rel, install, pick, env, log);
    else
        env.a105_why = why;
    if (!why.empty()) {
        bool stopped = env.a105.cancelled, release = !env.a105_why.empty() && why.rfind(env.a105_why, 0) == 0;
        log.line((stopped ? "cancelled: " : "error: ") + why);
        end->result = {stopped ? Outcome::Cancelled : Outcome::Failed,
                       stopped   ? "cancel"
                       : release ? "start_release"
                                 : "start",
                       why, "Nothing on the player was changed."};
        g->last = start_in(log, std::string(outcome_name(end->result.outcome)) + " " + end->result.code, rel.dir);
        g->last.reads = env.a105.lines;
        for (const auto& r : env.a105.refused)
            g->last.reads.push_back("refused " + r.first + ": " + r.second);
        for (const auto& r : env.a105.failed)
            g->last.reads.push_back("failed " + r.first + ": " + r.second);
        g->have_last = true;
        g->last_log = log.path();
        post(end);
        return 0;
    }
    if (!env.a105.lines.empty()) {
        rel.say(env.a105.lines[0]);
        Event* e = new Event;
        e->kind = Ev::Note;
        e->page = Page::Release;
        for (size_t i = 1; i < env.a105.lines.size(); i++)
            e->text += (i > 1 ? "\n" : "") + env.a105.lines[i];
        post(e);
    }
    if (!env.feed.outdated.empty())
        ui.say(env.feed.outdated);
    for (const std::string& w : env.warnings)
        ui.say(w);
    FlowIo io{*env.usb, clock, log, env.key, *env.stock, ui};
    io.a105 = install && env.a105.any() ? &env.a105 : nullptr;
    io.a105_bad =
        install && !env.a105.any() && (env.a105.offered || !env.a105.refused.empty() || !env.a105.failed.empty());
    for (size_t i = 0; i < kSonyCount; i++) {
        io.release_sony[i] = install && env.sony[i] ? &env.release_sony[i] : nullptr;
        io.sony_why[i] = env.sony_why[i];
    }
    io.release_dx160 = install && env.dx160 ? &env.release_dx160 : nullptr;
    io.release_m500 = install && env.m500 ? &env.release_m500 : nullptr;
    io.a105_why = env.a105_why;
    io.awake_why = env.awake_why;
    io.data = g->args.data;
    io.folder = !g->folder.empty() ? g->folder : g->args.folder;
    io.gpt_file = g->args.gpt;
    io.version = g->args.version;
    io.pick = pick;
    io.version_pick = version;
    io.logs_dir = desktop_dir();
    io.release_say = rel.say;
    sony_sources(g->args.data, rel, env, log, io);
    driver_hooks(io);
    Flow f(io);
    ui.attach(&f);
    FlowResult r = install ? f.install() : g->mode == "logs" ? f.logs() : f.restore(g->mode);
    if (r.code == "series")
        g->pick.clear();
    for (const char* c : {"series", "went_back", "not_updated", "not_applied", "apply"})
        if (r.code == c)
            g->version.clear();
    env.awake.stop();
    ReportIn in = report_in(f, log, std::string(outcome_name(r.outcome)) + " " + r.code, rel.dir);
    end->result = r;
    end->extra = f.folder();
    end->a30 = f.own_installs() || f.journal().flow().rfind(kA30Prefix, 0) == 0 ||
               f.journal().flow().rfind(kDX160Prefix, 0) == 0 || f.journal().flow().rfind(kM500Prefix, 0) == 0;
    g->last_journal = f.journal();
    g->last = in;
    g->last.journal = &g->last_journal;
    g->have_last = true;
    g->last_log = log.path();
    post(end);
    return 0;
}

DWORD WINAPI driver_work(void*)
{
    std::string log, why;
    EnterCriticalSection(&g->lock);
    DriverDev dev = g->driver_dev;
    LeaveCriticalSection(&g->lock);
    bool again = true;
    drivers_elevate(g->sheet, dev, g->args.here, log, why, &again);
    EnterCriticalSection(&g->lock);
    for (const std::string& l : lines_of(log))
        g->driver_log.push_back(l);
    LeaveCriticalSection(&g->lock);
    Event* e = new Event;
    e->kind = Ev::Driver;
    e->text = why == kDriverFailed && again ? why + " " + kDriverAgain : why;
    post(e);
    return 0;
}

struct Lister {
    HANDLE before = nullptr;
    LONG gen = 0;
};

DWORD WINAPI list_work(void* arg)
{
    std::unique_ptr<Lister> l((Lister*)arg);
    if (l->before) {
        WaitForSingleObject(l->before, INFINITE);
        CloseHandle(l->before);
    }
    std::unique_ptr<Transport> usb;
    std::string why;
    for (DWORD ms = 0;
         l->gen == g->list_gen && WaitForSingleObject(g->list_ev, ms) == WAIT_TIMEOUT && l->gen == g->list_gen;
         ms = kListMs) {
        if (!usb) {
            why.clear();
            usb = usb_transport(why);
        }
        Event* e = new Event;
        e->kind = Ev::Boards;
        e->gen = l->gen;
        e->text = why;
        for (const UsbDevice& d : usb ? usb->list() : std::vector<UsbDevice>())
            for (Board b : {Board::A105, Board::A30, Board::DX160, Board::M500}) {
                if (!board_ships(b))
                    continue;
                UnitSeen u = unit_seen(d, g->args.data, "", false, b, b == Board::A30);
                if (e->text.empty())
                    e->text = u.why;
                std::string player = u.sure && unit_board(u.kind) == b ? unit_player(u.kind) : "";
                if (!player.empty() && std::find(e->players.begin(), e->players.end(), player) == e->players.end())
                    e->players.push_back(player);
                if (u.sure && unit_board(u.kind) == b &&
                    std::find(e->boards.begin(), e->boards.end(), b) == e->boards.end())
                    e->boards.push_back(b);
            }
        post(e);
    }
    return 0;
}

struct Outdated {
    ReleaseIn in;
    HWND sink = nullptr;
};

DWORD WINAPI outdated_work(void* arg)
{
    std::unique_ptr<Outdated> o((Outdated*)arg);
    Log log(system_clock());
    std::string text = installer_outdated(o->in, log);
    if (text.empty())
        return 0;
    Event* e = new Event;
    e->kind = Ev::Outdated;
    e->text = text;
    if (!PostMessageW(o->sink, kEventMsg, 0, (LPARAM)e))
        delete e;
    return 0;
}

HANDLE outdated_start()
{
    if (g->shot != Page::Count || !g->args.release_dir.empty())
        return nullptr;
    Outdated* o = new Outdated;
    o->in.version = g->args.version;
    o->in.stall_ms = kOutdatedMs;
    if (!g->args.feed.empty())
        o->in.feed = g->args.feed;
    o->sink = g->sink;
    HANDLE t = CreateThread(nullptr, 0, outdated_work, o, 0, nullptr);
    if (!t)
        delete o;
    return t;
}

void list_end()
{
    if (!g->lister)
        return;
    SetEvent(g->list_ev);
    WaitForSingleObject(g->lister, INFINITE);
    CloseHandle(g->lister);
    g->lister = nullptr;
}

void set_text(HWND h, int id, const std::string& s) { SetDlgItemTextW(h, id, wide(s).c_str()); }

void set_changed(HWND c, const std::wstring& w)
{
    std::wstring t(GetWindowTextLengthW(c) + 1, L'\0');
    t.resize(GetWindowTextW(c, &t[0], (int)t.size()));
    if (t != w)
        SetWindowTextW(c, w.c_str());
}

void set_changed(HWND c, const std::string& s) { set_changed(c, wide(s)); }

RECT child_rect(HWND h, HWND c)
{
    RECT r = {};
    GetWindowRect(c, &r);
    MapWindowPoints(nullptr, h, (POINT*)&r, 2);
    return r;
}

int dlu_y(HWND h, int dlu)
{
    RECT r = {0, 0, 0, dlu};
    MapDialogRect(h, &r);
    return r.bottom;
}

int text_rows(HWND c)
{
    int n = GetWindowTextLengthW(c);
    std::wstring t(n + 1, L'\0');
    GetWindowTextW(c, &t[0], n + 1);
    RECT r = {};
    GetClientRect(c, &r);
    r.bottom = 0;
    HDC dc = GetDC(c);
    HGDIOBJ old = SelectObject(dc, (HGDIOBJ)SendMessageW(c, WM_GETFONT, 0, 0));
    TEXTMETRICW tm = {};
    GetTextMetricsW(dc, &tm);
    DrawTextW(dc, t.c_str(), n, &r, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
    SelectObject(dc, old);
    ReleaseDC(c, dc);
    LONG line = std::max<LONG>(tm.tmHeight, 1);
    return (int)std::max<LONG>((r.bottom + line - 1) / line, 1) * 8;
}

std::wstring fit_paths(HWND c, const std::string& text, bool row)
{
    RECT r = {};
    GetClientRect(c, &r);
    HDC dc = GetDC(c);
    HDC mem = CreateCompatibleDC(dc);
    HGDIOBJ old = SelectObject(mem, (HGDIOBJ)SendMessageW(c, WM_GETFONT, 0, 0));
    std::wstring out;
    for (const std::string& l : lines_of(text)) {
        std::wstring w = wide(l);
        for (size_t b = w.find(L'\\'); b != std::wstring::npos; b = w.find(L'\\', b)) {
            size_t a = w.rfind(L' ', b), k = w.find(L":\\", b);
            size_t next = k == std::wstring::npos ? k : w.rfind(L' ', k);
            size_t z = w.rfind(L'\\', next == std::wstring::npos || next < b ? std::wstring::npos : next);
            size_t e = std::min(w.find(L' ', z), w.size());
            a = a == std::wstring::npos ? 0 : a + 1;
            bool clip = row;
            for (size_t i = a, j = a; !clip && i < e; i = j + 1) {
                j = std::min(w.find(L' ', i), e);
                SIZE run = {};
                GetTextExtentPoint32W(mem, w.c_str() + i, (int)(j - i), &run);
                clip = run.cx > r.right;
            }
            b = e;
            if (!clip)
                continue;
            std::wstring path = w.substr(a, e - a), least = L"...\\" + w.substr(z + 1, e - z - 1);
            SIZE lead = {}, last = {};
            GetTextExtentPoint32W(mem, w.c_str(), (int)a, &lead);
            GetTextExtentPoint32W(mem, least.c_str(), (int)least.size(), &last);
            int n = (int)path.size();
            path.append(4, L'\0');
            RECT fit = {0, 0, lead.cx + last.cx <= r.right ? r.right - lead.cx : r.right, r.bottom};
            DrawTextW(mem, &path[0], n, &fit, DT_PATH_ELLIPSIS | DT_MODIFYSTRING | DT_SINGLELINE | DT_NOPREFIX);
            path.resize(path.find(L'\0'));
            w = w.substr(0, a) + path + w.substr(e);
            b = a + path.size();
        }
        out += w + L"\n";
    }
    if (!out.empty())
        out.pop_back();
    SelectObject(mem, old);
    DeleteDC(mem);
    ReleaseDC(c, dc);
    return out;
}

int put_row(HWND h, HWND c, int top, int height, bool size, bool& moved)
{
    RECT r = child_rect(h, c);
    int y = dlu_y(h, top), tall = dlu_y(h, height);
    if (r.top != y || (size && r.bottom - r.top != tall))
        moved = true;
    SetWindowPos(c, nullptr, r.left, y, r.right - r.left, tall,
                 SWP_NOZORDER | SWP_NOACTIVATE | (size ? 0 : SWP_NOSIZE));
    return top + height;
}

void scroll_text(HWND c, const std::string& t)
{
    if (SendMessageW(c, EM_GETMARGINS, 0, 0))
        SendMessageW(c, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, 0);
    std::wstring w;
    for (const std::string& l : lines_of(t))
        w += wide(l) + L"\r\n";
    if (!w.empty())
        w.resize(w.size() - 2);
    set_changed(c, w);
}

int put_either(HWND h, HWND plain, HWND scroll, int top, int height, int tall, bool& moved)
{
    bool on = height < tall;
    if (!on && GetFocus() == scroll)
        PostMessageW(g->sheet, WM_NEXTDLGCTL, (WPARAM)GetNextDlgTabItem(g->sheet, scroll, FALSE), TRUE);
    int y = put_row(h, on ? scroll : plain, top, on ? height : tall, true, moved);
    ShowWindow(plain, on ? SW_HIDE : SW_SHOW);
    ShowWindow(scroll, on ? SW_SHOW : SW_HIDE);
    return y;
}

void place_rows(HWND h, HWND pic)
{
    HWND text = GetDlgItem(h, IDC_TEXT), status = GetDlgItem(h, IDC_STATUS);
    HWND text_all = GetDlgItem(h, IDC_TEXT_ALL), status_all = GetDlgItem(h, IDC_STATUS_ALL);
    int cy = dlu_y(h, 8);
    if (!text || !status || !text_all || !status_all || cy <= 0)
        return;
    bool moved = false;
    struct Row {
        int ids[4], gap, height;
    } rows[] = {{{IDC_PROGRESS, 0}, kRelated, 8},
                {{IDC_DRIVER, 0}, kUnrelated, 14},
                {{IDC_AWAKE, 0}, kUnrelated, 8},
                {{IDC_RETRY, IDC_SAVE, IDC_LOAD, IDC_RELEASE}, kUnrelated, 14},
                {{IDC_TO_RESTORE, 0}, kUnrelated, 14}};
    auto shown = [&](int id) {
        HWND c = id ? GetDlgItem(h, id) : nullptr;
        return c && (GetWindowLongW(c, GWL_STYLE) & WS_VISIBLE) ? c : nullptr;
    };
    int below = 0;
    for (const Row& row : rows)
        for (int id : row.ids)
            if (shown(id)) {
                below += row.gap + row.height;
                break;
            }
    HANDLE b = pic ? (HANDLE)SendMessageW(pic, STM_GETIMAGE, IMAGE_BITMAP, 0) : nullptr;
    BITMAP bm = {};
    int art = b && GetObjectW(b, sizeof bm, &bm) ? (bm.bmHeight * 8 + cy - 1) / cy : -1;
    RECT page = {};
    GetClientRect(h, &page);
    HWND link = shown(IDC_REPORT);
    int top = MulDiv(child_rect(h, text).top, 8, cy);
    int end = MulDiv(link ? child_rect(h, link).top : page.bottom, 8, cy) - kUnrelated;
    int room = end - below - top - kUnrelated - (art < 0 ? 0 : kRelated + art);
    int lines = text_rows(text), tall = text_rows(status), least = std::min(tall, 24), tl = lines, sl = tall;
    if (lines + tall > room) {
        tl = lines + least <= room ? lines : std::max((room - least) / 8 * 8, 8);
        sl = std::max((room - tl) / 8 * 8, 8);
    }
    int y = put_either(h, text, text_all, top, tl, lines, moved);
    if (art >= 0) {
        y = put_row(h, pic, y + kRelated, art, false, moved);
        SetWindowPos(pic, nullptr, 0, 0, bm.bmWidth, bm.bmHeight, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    y = put_either(h, status, status_all, y + kUnrelated, sl, tall, moved);
    for (const Row& row : rows) {
        bool placed = false;
        for (int id : row.ids)
            if (HWND c = shown(id)) {
                put_row(h, c, y + row.gap, row.height, true, moved);
                placed = true;
            }
        if (placed)
            y += row.gap + row.height;
    }
    if (moved)
        RedrawWindow(h, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
}

bool event_page(Page p)
{
    return page_works(p) || p == Page::Erase || p == Page::Confirm || p == Page::Handoff || p == Page::Done ||
           p == Page::Stop;
}

void apply(Page p)
{
    HWND h = g->pages[(int)p];
    if (!h || !event_page(p))
        return;
    const PageState& s = st(p);
    HWND text = GetDlgItem(h, IDC_TEXT);
    if (text)
        SetWindowTextW(text, fit_paths(text, s.text, false).c_str());
    if (HWND all = GetDlgItem(h, IDC_TEXT_ALL))
        scroll_text(all, s.text);
    set_text(h, IDC_AWAKE, kKeepAwake);
    HWND d = GetDlgItem(h, IDC_DRIVER);
    if (d) {
        ShowWindow(d, s.gate == Gate::Driver ? SW_SHOW : SW_HIDE);
        EnableWindow(d, !g->driver_busy);
    }
    HWND load = GetDlgItem(h, IDC_LOAD);
    if (load)
        ShowWindow(load, g->show_load ? SW_SHOW : SW_HIDE);
    HWND from = GetDlgItem(h, IDC_RELEASE);
    if (from)
        ShowWindow(from, g->show_release ? SW_SHOW : SW_HIDE);
    HWND again = GetDlgItem(h, IDC_TO_RESTORE);
    if (again)
        ShowWindow(again, g->a30_end ? SW_HIDE : SW_SHOW);
    HWND pic = GetDlgItem(h, IDC_PICTURE);
    if (pic) {
        int id = page_picture(p, s.gate, GetDpiForWindow(h));
        if (id != g->pictures[(int)p]) {
            HANDLE b =
                id ? LoadImageW(g->inst, MAKEINTRESOURCEW(id), IMAGE_BITMAP, 0, 0, LR_CREATEDIBSECTION) : nullptr;
            HANDLE old = (HANDLE)SendMessageW(pic, STM_SETIMAGE, IMAGE_BITMAP, (LPARAM)b);
            if (old)
                DeleteObject(old);
            if (b && (HANDLE)SendMessageW(pic, STM_GETIMAGE, IMAGE_BITMAP, 0) != b)
                DeleteObject(b);
            g->pictures[(int)p] = id;
        }
        ShowWindow(pic, SendMessageW(pic, STM_GETIMAGE, IMAGE_BITMAP, 0) ? SW_SHOW : SW_HIDE);
    }
    HWND status = GetDlgItem(h, IDC_STATUS);
    if (status) {
        std::string t = g->worker && g->cancel                     ? kStopsAfter
                        : g->quit && g->driver_busy                ? kDriverWait
                        : g->driver_busy && s.gate == Gate::Driver ? kDriverRuns
                                                                   : s.status;
        bool fit = pic && SendMessageW(pic, STM_GETIMAGE, IMAGE_BITMAP, 0);
        SetWindowTextW(status, fit_paths(status, t, fit).c_str());
        scroll_text(GetDlgItem(h, IDC_STATUS_ALL), t);
    }
    place_rows(h, pic);
}

Page back_to(Page p)
{
    size_t n = g->trail.size();
    if (n < 2 || g->trail[n - 1] != p)
        return Page::Count;
    Page prev = g->trail[n - 2];
    return prev != p && page_works(prev) && same_phase(prev, p) ? prev : Page::Count;
}

void buttons(Page p)
{
    DWORD f = 0;
    if (p == Page::Handoff || p == Page::Done || p == Page::Stop)
        f = g->worker || g->driver_busy ? 0 : PSWIZB_FINISH;
    else if (p == Page::Welcome || p == Page::Choices || p == Page::Erase || p == Page::Confirm)
        f = PSWIZB_NEXT;
    else if (p == Page::Restore || p == Page::Player)
        f = PSWIZB_BACK | PSWIZB_NEXT;
    else if (p == Page::Unit || p == Page::Version)
        f = g->pages[(int)p] && SendDlgItemMessageW(g->pages[(int)p], IDC_UNITS, LB_GETCURSEL, 0, 0) != LB_ERR ? PSWIZB_NEXT : 0;
    else
        f = (g->target != p ? PSWIZB_NEXT : 0) | (back_to(p) != Page::Count ? PSWIZB_BACK : 0);
    if ((p == Page::Erase || p == Page::Player || p == Page::Unit || p == Page::Version) && !g->waiting)
        f = 0;
    PropSheet_SetWizButtons(g->sheet, f);
}

void navigate(Page p)
{
    g->target = p;
    if (g->shown == p)
        buttons(p);
    else
        PropSheet_SetCurSelByID(g->sheet, kTemplates[(int)p]);
}

void answer(bool yes)
{
    if (!g->waiting)
        return;
    g->waiting = false;
    g->answer = yes;
    SetEvent(g->answered);
}

void start()
{
    for (PageState& s : g->state)
        s = PageState();
    st(Page::Handoff).gate = Gate::Wait;
    InterlockedExchange(&g->cancel, 0);
    InterlockedExchange(&g->report, 0);
    g->waiting = false;
    g->quit = false;
    EnterCriticalSection(&g->lock);
    g->driver_dev = DriverDev();
    LeaveCriticalSection(&g->lock);
    if (g->shot != Page::Count)
        return;
    SetEvent(g->list_ev);
    g->worker = CreateThread(nullptr, 0, work, g->lister, 0, nullptr);
    if (g->worker) {
        g->lister = nullptr;
        return;
    }
    Event* e = new Event;
    e->kind = Ev::End;
    e->result = {Outcome::Failed, "start", kNoWorker, "Nothing on the player was changed."};
    post(e);
}

void reveal(const std::string& path)
{
    PIDLIST_ABSOLUTE p = ILCreateFromPathW(wide(path).c_str());
    if (!p)
        return;
    SHOpenFolderAndSelectItems(p, 0, nullptr, 0);
    ILFree(p);
}

void reported(const std::string& path, const std::string& why)
{
    if (!path.empty())
        reveal(path);
    std::string line = path.empty() ? why : kSavedLine + path.substr(path.find_last_of("\\/") + 1) + ".";
    st(g->shown).status = g->shown == Page::Stop ? g->stop_state + "\n" + line : line;
    apply(g->shown);
}

void save_log()
{
    if (g->worker) {
        InterlockedExchange(&g->report, 1);
        SetEvent(g->report_ev);
        return;
    }
    if (g->shot != Page::Count)
        return;
    Journal j;
    ReportIn in = g->have_last ? g->last : newest_log(g->args.data, g->args.version, kRunReportLines, j);
    if (!g->have_last) {
        in.folder = !g->folder.empty() ? g->folder : !g->args.folder.empty() ? g->args.folder : in.folder;
        in.release = funeos_folder();
    }
    in.at = system_clock().unix_s();
    std::string why, path = write_log(in, desktop_dir(), why);
    Log log(system_clock());
    std::string file = g->have_last ? g->last_log : log_path(g->args.data, in.at, in.serial);
    if (!file.empty())
        log.open(file);
    log.line(saved_line(in, path, why));
    if (g->have_last)
        g->last.log.push_back(log.tail().back());
    reported(path, why);
}

bool pick_folder(HWND owner, std::string& out)
{
    IFileOpenDialog* d = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_IFileOpenDialog, (void**)&d)))
        return false;
    FILEOPENDIALOGOPTIONS o = 0;
    d->GetOptions(&o);
    d->SetOptions(o | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    bool ok = false;
    IShellItem* item = nullptr;
    if (SUCCEEDED(d->Show(owner)) && SUCCEEDED(d->GetResult(&item))) {
        PWSTR s = nullptr;
        if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &s))) {
            out = narrow(s);
            CoTaskMemFree(s);
            ok = true;
        }
        item->Release();
    }
    d->Release();
    return ok;
}

void fill_choices(HWND h)
{
    bool dx = g->choice.dx160, m5 = g->choice.m500;
    char all[48] = "Everything", small[48] = "Small (about 0.23 GB)";
    if (g->choice.dx160_all)
        snprintf(all, sizeof all, "Everything (about %.1f GB)", (double)g->choice.dx160_all / 1e9);
    if (dx)
        snprintf(small, sizeof small, "Small (about %.2f GB)", (double)g->choice.dx160_small / 1e9);
    set_text(h, IDC_PARTS_SMALL, small);
    set_text(h, IDC_PARTS_ALL, dx ? all : "Everything (about 4.6 GB)");
    for (int id : {IDC_PARTS, IDC_PARTS_SMALL, IDC_PARTS_ALL})
        ShowWindow(GetDlgItem(h, id), m5 ? SW_HIDE : SW_SHOW);
    ShowWindow(GetDlgItem(h, IDC_PARTS_NONE), dx || m5 ? SW_HIDE : SW_SHOW);
    set_text(h, IDC_NOTES, st(Page::Choices).text);
    CheckDlgButton(h, IDC_INTERNAL, g->choice.internal ? BST_CHECKED : BST_UNCHECKED);
    int part = g->choice.parts == PartSet::All    ? IDC_PARTS_ALL
               : g->choice.parts == PartSet::None ? IDC_PARTS_NONE
                                                  : IDC_PARTS_SMALL;
    CheckRadioButton(h, IDC_PARTS_ALL, IDC_PARTS_NONE, part);
    set_text(h, IDC_FOLDER, kFolderLine + g->choice.folder);
}

void read_choices(HWND h)
{
    g->choice.internal = IsDlgButtonChecked(h, IDC_INTERNAL) == BST_CHECKED;
    g->choice.parts = IsDlgButtonChecked(h, IDC_PARTS_ALL) == BST_CHECKED    ? PartSet::All
                      : IsDlgButtonChecked(h, IDC_PARTS_NONE) == BST_CHECKED ? PartSet::None
                                                                              : PartSet::Small;
}

struct ShownRow {
    int id;
    bool on;
};

const struct {
    int id;
    const char* player;
} kPlayerRows[] = {{IDC_P1, "a105"}, {IDC_P2, "a30"},   {IDC_P3, "a40"},
                   {IDC_P4, "a50"},  {IDC_P5, "dx160"}, {IDC_P6, "m500"}};

void show_rows(Page p, const std::vector<ShownRow>& rows, int lo, int hi, const std::string& lead,
               const std::string& error_text)
{
    HWND h = g->pages[(int)p];
    if (!h)
        return;
    HWND text = GetDlgItem(h, IDC_TEXT), why = GetDlgItem(h, IDC_STATUS), focus = GetFocus();
    bool led = !lead.empty(), error = !error_text.empty(), lost = focus == h;
    set_changed(text, lead);
    set_changed(why, error_text);
    ShowWindow(text, led ? SW_SHOW : SW_HIDE);
    ShowWindow(why, error ? SW_SHOW : SW_HIDE);
    bool moved = false;
    int top = 7, first = 0, checked = 0;
    if (led)
        top = put_row(h, text, top, text_rows(text), true, moved) + kUnrelated;
    if (error)
        top = put_row(h, why, top, text_rows(why), true, moved) + kUnrelated;
    for (const ShownRow& row : rows) {
        HWND c = GetDlgItem(h, row.id);
        bool on = row.on;
        ShowWindow(c, on ? SW_SHOW : SW_HIDE);
        lost = lost || (!on && c == focus);
        if (!on)
            continue;
        top = put_row(h, c, top, 10, false, moved) + kRelated;
        first = first ? first : row.id;
        checked = IsDlgButtonChecked(h, row.id) == BST_CHECKED ? row.id : checked;
    }
    if (first && !checked) {
        checked = first;
        CheckRadioButton(h, lo, hi, checked);
    }
    for (const ShownRow& row : rows) {
        HWND c = GetDlgItem(h, row.id);
        LONG s = GetWindowLongW(c, GWL_STYLE);
        if (((s & WS_TABSTOP) != 0) != (row.id == checked))
            SetWindowLongW(c, GWL_STYLE, s ^ WS_TABSTOP);
    }
    if (checked && lost)
        SendMessageW(g->sheet, WM_NEXTDLGCTL, (WPARAM)GetDlgItem(h, checked), TRUE);
    if (moved)
        RedrawWindow(h, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
}

void show_boards()
{
    bool none = g->boards.empty();
    auto on = [&](Board b) {
        return board_ships(b) && (none || std::find(g->boards.begin(), g->boards.end(), b) != g->boards.end());
    };
    show_rows(Page::Restore,
              {{IDC_R1, on(Board::A105)},
               {IDC_R3, on(Board::A105)},
               {IDC_R4, on(Board::A30)},
               {IDC_R5, on(Board::DX160)},
               {IDC_R6, on(Board::M500)}},
              IDC_R1, IDC_R6, none ? gate_text(Gate::Plug) : "", none ? g->list_why : "");
}

void show_player()
{
    std::vector<ShownRow> rows;
    for (const auto& r : kPlayerRows)
        rows.push_back({r.id, player_board(r.player) != Board::Any &&
                                  std::find(g->offered.begin(), g->offered.end(), r.player) != g->offered.end()});
    show_rows(Page::Player, rows, IDC_P1, IDC_P6, "", "");
    HWND h = g->pages[(int)Page::Player];
    if (h && g->shown == Page::Player)
        for (const ShownRow& r : rows)
            if (r.on && IsDlgButtonChecked(h, r.id) == BST_CHECKED) {
                g->row = r.id;
                PostMessageW(g->sheet, WM_NEXTDLGCTL, (WPARAM)GetDlgItem(h, r.id), TRUE);
            }
}

void plugged_row(const std::vector<std::string>& players)
{
    HWND h = g->pages[(int)Page::Player];
    if (!h || g->shown != Page::Player || g->own_row || players.size() != 1 ||
        std::find(g->offered.begin(), g->offered.end(), players[0]) == g->offered.end())
        return;
    for (const auto& r : kPlayerRows)
        if (players[0] == r.player && g->row != r.id) {
            CheckRadioButton(h, IDC_P1, IDC_P6, r.id);
            show_player();
        }
}

void show_units(Page p)
{
    HWND h = g->pages[(int)p];
    if (!h)
        return;
    set_text(h, IDC_TEXT, st(p).text);
    HWND list = GetDlgItem(h, IDC_UNITS);
    SendMessageW(list, LB_RESETCONTENT, 0, 0);
    for (const std::string& r : g->unit_rows)
        SendMessageW(list, LB_ADDSTRING, 0, (LPARAM)wide(r).c_str());
    if (g->unit_plugged >= 0)
        SendMessageW(list, LB_SETCURSEL, (WPARAM)g->unit_plugged, 0);
}

void list_start()
{
    if (g->shot == Page::Count) {
        g->boards.clear();
        g->list_why.clear();
        Lister* l = new Lister;
        l->before = g->lister;
        l->gen = InterlockedIncrement(&g->list_gen);
        ResetEvent(g->list_ev);
        HANDLE t = CreateThread(nullptr, 0, list_work, l, 0, nullptr);
        if (t) {
            g->lister = t;
        } else {
            delete l;
            g->list_why = kNoWorker;
        }
    }
    show_boards();
}

void log_after_end()
{
    Log log(system_clock());
    if (g->last_log.empty() || !log.open(g->last_log))
        return;
    std::vector<std::string> lines;
    EnterCriticalSection(&g->lock);
    lines.swap(g->driver_log);
    LeaveCriticalSection(&g->lock);
    for (const std::string& l : lines)
        log.line("driver: " + l);
    for (const std::string& l : log.tail())
        g->last.log.push_back(l);
}

void handle(const Event& e)
{
    switch (e.kind) {
    case Ev::Show:
        st(e.page).text = e.text;
        st(e.page).gate = e.gate;
        if (e.page == Page::Download && !st(Page::Checks).status.empty())
            st(e.page).status = st(Page::Checks).status;
        if (has_picture(e.page, e.gate))
            st(e.page).status.clear();
        apply(e.page);
        navigate(e.page);
        break;
    case Ev::Note:
        st(e.page).status = e.text;
        apply(e.page);
        navigate(e.page);
        break;
    case Ev::Ask: {
        g->waiting = true;
        if (g->cancel) {
            answer(false);
            break;
        }
        std::string text = e.text;
        if (*ask_words(e.ask))
            text += std::string(" ") + ask_words(e.ask);
        if (!ask_on_page(e.ask)) {
            bool own = e.ask == Ask::OwnSet;
            int got = MessageBoxW(g->sheet, wide(text).c_str(), kCaption,
                                  own                    ? MB_YESNO | MB_ICONQUESTION
                                  : e.ask == Ask::Again ? MB_OKCANCEL | MB_ICONQUESTION | MB_DEFBUTTON2
                                                         : MB_OKCANCEL | MB_ICONWARNING);
            answer(got == (own ? IDYES : IDOK));
            break;
        }
        g->after = e.next;
        st(e.page).text = text;
        apply(e.page);
        navigate(e.page);
        break;
    }
    case Ev::Choose: {
        g->waiting = true;
        if (g->cancel) {
            answer(false);
            break;
        }
        g->choice = e.choices;
        std::string notes;
        for (const std::string& n : e.notes)
            notes += (notes.empty() ? "" : "\n") + n;
        st(Page::Choices).text = notes;
        if (g->pages[(int)Page::Choices])
            fill_choices(g->pages[(int)Page::Choices]);
        navigate(Page::Choices);
        break;
    }
    case Ev::Pick:
        g->waiting = true;
        if (g->cancel) {
            answer(false);
            break;
        }
        g->offered = e.players;
        g->own_row = false;
        show_player();
        navigate(Page::Player);
        break;
    case Ev::Unit:
        g->waiting = true;
        if (g->cancel) {
            answer(false);
            break;
        }
        g->unit_rows = e.notes;
        g->unit_plugged = e.plugged;
        g->unit_at = -1;
        st(e.page).text = e.text;
        show_units(e.page);
        navigate(e.page);
        break;
    case Ev::End: {
        if (g->worker) {
            WaitForSingleObject(g->worker, INFINITE);
            CloseHandle(g->worker);
        }
        g->worker = nullptr;
        g->waiting = false;
        const FlowResult& r = e.result;
        g->a30_end = e.a30;
        if (g->unpicked) {
            g->unpicked = false;
            navigate(Page::Welcome);
        } else if (r.code == "updated" || r.code == "newest") {
            st(Page::Done).text = r.text;
            st(Page::Done).status = r.code == "newest" ? r.state : "";
            apply(Page::Done);
            navigate(Page::Done);
        } else if (r.outcome == Outcome::Done && g->mode == "install" && !r.text.empty() && !e.a30) {
            st(Page::Handoff).text = r.text;
            st(Page::Handoff).gate = end_gate(r);
            st(Page::Handoff).status = r.state + "\n" + kFolderLine + e.extra;
            apply(Page::Handoff);
            navigate(Page::Handoff);
        } else if (r.outcome == Outcome::Done && g->mode == "logs") {
            st(Page::Done).text = r.text;
            st(Page::Done).status = r.state;
            apply(Page::Done);
            navigate(Page::Done);
        } else if (r.outcome == Outcome::Done) {
            st(Page::Done).text = e.a30 && !r.text.empty() ? r.text : r.state;
            st(Page::Done).status = (e.a30 ? r.state + "\n" : "") + kFolderLine + e.extra;
            apply(Page::Done);
            navigate(Page::Done);
        } else {
            g->show_load =
                r.outcome == Outcome::Cancelled || r.code == "journal" || r.code == "folder" || r.code == "no_set";
            g->show_release =
                !g->show_load && (r.code == "start_release" || r.code == "release" || r.code == "other_release");
            st(Page::Stop).text = r.text;
            st(Page::Stop).status = g->stop_state = r.state;
            apply(Page::Stop);
            navigate(Page::Stop);
        }
        if (InterlockedExchange(&g->report, 0))
            save_log();
        break;
    }
    case Ev::Report:
        reported(e.text, e.extra);
        break;
    case Ev::Driver:
        WaitForSingleObject(g->driver, INFINITE);
        CloseHandle(g->driver);
        g->driver = nullptr;
        g->driver_busy = false;
        InterlockedExchange(&g->driver_run, (LONG)(e.text.empty() ? DriverRun::None : DriverRun::Failed));
        g->quit = false;
        if (!e.text.empty() && !has_picture(g->target, st(g->target).gate)) {
            st(g->target).status = e.text;
        } else if (!e.text.empty()) {
            EnterCriticalSection(&g->lock);
            g->driver_log.push_back("result not shown under the picture: " + e.text);
            LeaveCriticalSection(&g->lock);
        }
        if (!g->worker)
            log_after_end();
        apply(g->target);
        buttons(g->shown);
        break;
    case Ev::Boards:
        if (e.gen != g->list_gen || WaitForSingleObject(g->list_ev, 0) == WAIT_OBJECT_0)
            break;
        g->boards = e.boards;
        g->list_why = e.text;
        show_boards();
        plugged_row(e.players);
        buttons(g->shown);
        break;
    case Ev::Outdated:
        st(Page::Welcome).status = e.text;
        if (HWND h = g->pages[(int)Page::Welcome])
            set_text(h, IDC_STATUS, e.text);
        break;
    }
}

void shoot()
{
    RECT r = {};
    GetWindowRect(g->sheet, &r);
    int w = r.right - r.left, h = r.bottom - r.top;
    BITMAPINFOHEADER bi = {};
    bi.biSize = sizeof bi;
    bi.biWidth = w;
    bi.biHeight = h;
    bi.biPlanes = 1;
    bi.biBitCount = 32;
    bi.biCompression = BI_RGB;
    size_t stride = (size_t)w * 4, size = stride * (size_t)h;
    bi.biSizeImage = (DWORD)size;
    HDC screen = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(screen);
    void* bits = nullptr;
    HBITMAP b = w > 0 && h > 0 ? CreateDIBSection(screen, (BITMAPINFO*)&bi, DIB_RGB_COLORS, &bits, nullptr, 0)
                               : nullptr;
    HGDIOBJ old = b ? SelectObject(mem, b) : nullptr;
    bool ok = b && PrintWindow(g->sheet, mem, PW_RENDERFULLCONTENT);
    GdiFlush();
    if (ok) {
        BITMAPFILEHEADER fh = {};
        fh.bfType = 0x4d42;
        fh.bfOffBits = sizeof fh + sizeof bi;
        fh.bfSize = (DWORD)(fh.bfOffBits + size);
        std::string file((const char*)&fh, sizeof fh);
        file.append((const char*)&bi, sizeof bi);
        file.append((const char*)bits, size);
        ok = write_file(g->args.shot, file);
    }
    if (old)
        SelectObject(mem, old);
    if (b)
        DeleteObject(b);
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);
    g->shot_rc = ok ? 0 : 1;
    PropSheet_PressButton(g->sheet, PSBTN_CANCEL);
}

LRESULT CALLBACK sink_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_TIMER && w == kShotTimer) {
        KillTimer(h, kShotTimer);
        shoot();
        return 0;
    }
    if (m != kEventMsg)
        return DefWindowProcW(h, m, w, l);
    std::unique_ptr<Event> e((Event*)l);
    handle(*e);
    return 0;
}

Page next_from(HWND h, Page p)
{
    if (g->shot != Page::Count)
        return Page::Count;
    switch (p) {
    case Page::Welcome:
        g->release_dir.clear();
        g->pick.clear();
        g->version.clear();
        if (IsDlgButtonChecked(h, IDC_RESTORE) == BST_CHECKED)
            return Page::Restore;
        g->mode = IsDlgButtonChecked(h, IDC_LOGS) == BST_CHECKED ? "logs" : "install";
        start();
        return g->mode == "logs" ? Page::Connect : Page::Release;
    case Page::Restore:
        g->mode = IsDlgButtonChecked(h, IDC_R6) == BST_CHECKED   ? "hiby"
                  : IsDlgButtonChecked(h, IDC_R5) == BST_CHECKED ? "ibasso"
                  : IsDlgButtonChecked(h, IDC_R4) == BST_CHECKED ? "sony"
                  : IsDlgButtonChecked(h, IDC_R3) == BST_CHECKED ? "locked"
                                                                  : "auto";
        start();
        return Page::Restoring;
    case Page::Choices:
        read_choices(h);
        answer(true);
        return g->choice.internal && g->choice.parts != PartSet::None ? Page::Files : Page::Count;
    case Page::Player:
        for (const auto& r : kPlayerRows)
            if (IsDlgButtonChecked(h, r.id) == BST_CHECKED)
                g->pick = r.player;
        list_end();
        answer(true);
        buttons(p);
        return Page::Count;
    case Page::Unit:
    case Page::Version: {
        LRESULT at = SendDlgItemMessageW(h, IDC_UNITS, LB_GETCURSEL, 0, 0);
        if (at == LB_ERR)
            return Page::Count;
        g->unit_at = (int)at;
        answer(true);
        buttons(p);
        return Page::Count;
    }
    case Page::Erase:
    case Page::Confirm:
        answer(true);
        return g->after;
    default:
        break;
    }
    return g->target == p ? Page::Count : g->target;
}

bool cancel(Page p)
{
    g->quit = true;
    if (g->worker) {
        InterlockedExchange(&g->cancel, 1);
        answer(false);
    }
    apply(p);
    return g->worker || g->driver_busy;
}

void command(HWND h, Page p, int id)
{
    if (g->shot != Page::Count)
        return;
    std::string dir;
    if (p == Page::Player && id >= IDC_P1 && id <= IDC_P6 && id != g->row)
        g->own_row = true;
    switch (id) {
    case IDC_DRIVER:
        if (g->driver_busy)
            break;
        InterlockedExchange(&g->driver_run, (LONG)DriverRun::Runs);
        g->driver = CreateThread(nullptr, 0, driver_work, nullptr, 0, nullptr);
        g->driver_busy = g->driver != nullptr;
        if (!g->driver_busy)
            InterlockedExchange(&g->driver_run, (LONG)DriverRun::None);
        apply(p);
        break;
    case IDC_BROWSE:
        read_choices(h);
        if (pick_folder(g->sheet, dir)) {
            g->choice.folder = dir;
            fill_choices(h);
        }
        break;
    case IDC_LOAD:
        if (pick_folder(g->sheet, dir)) {
            g->folder = dir;
            st(p).status = g->stop_state + "\n" + kFolderLine + dir;
            apply(p);
        }
        break;
    case IDC_RELEASE:
        if (pick_folder(g->sheet, dir)) {
            g->release_dir = dir;
            st(p).status = g->stop_state + "\n" + kReleaseLine + dir;
            apply(p);
        }
        break;
    case IDC_SAVE:
        save_log();
        break;
    case IDC_RETRY:
        if (!g->worker) {
            start();
            buttons(p);
        }
        break;
    case IDC_TO_RESTORE:
        navigate(Page::Restore);
        break;
    default:
        break;
    }
}

bool notify(HWND h, Page p, UINT code, LRESULT& r)
{
    switch (code) {
    case PSN_SETACTIVE:
        if (g->back) {
            if (!g->trail.empty())
                g->trail.pop_back();
            g->back = false;
        } else if (g->trail.empty() || g->trail.back() != p) {
            g->trail.push_back(p);
        }
        g->shown = p;
        if (p == Page::Choices)
            fill_choices(h);
        if (p == Page::Player)
            show_player();
        if (p == Page::Unit || p == Page::Version)
            show_units(p);
        if (p == Page::Restore || p == Page::Player)
            list_start();
        else if (g->lister)
            SetEvent(g->list_ev);
        apply(p);
        buttons(p);
        if (p == g->shot)
            SetTimer(g->sink, kShotTimer, kShotMs, nullptr);
        r = 0;
        return true;
    case PSN_WIZNEXT: {
        Page to = next_from(h, p);
        if (to != Page::Count)
            g->target = to;
        r = to == Page::Count ? -1 : kTemplates[(int)to];
        return true;
    }
    case PSN_WIZBACK: {
        if (p == Page::Player && g->worker && g->waiting) {
            g->unpicked = true;
            g->pick.clear();
            g->version.clear();
            answer(false);
            r = -1;
            return true;
        }
        Page to = p == Page::Restore ? Page::Welcome : back_to(p);
        g->back = to != Page::Count;
        r = to == Page::Count ? -1 : kTemplates[(int)to];
        return true;
    }
    case PSN_QUERYINITIALFOCUS:
        r = p == Page::Done ? (LRESULT)GetDlgItem(h, IDC_REPORT) : 0;
        return true;
    case PSN_QUERYCANCEL:
        r = cancel(p) ? TRUE : FALSE;
        return true;
    case PSN_WIZFINISH:
        r = g->worker || g->driver_busy ? TRUE : FALSE;
        return true;
    default:
        break;
    }
    return false;
}

void init_page(HWND h, Page p)
{
    set_text(h, IDC_AWAKE, kKeepAwake);
    SendDlgItemMessageW(h, IDC_PROGRESS, PBM_SETMARQUEE, TRUE, 0);
    if (p == Page::Welcome) {
        set_text(h, IDC_TEXT, kIntro);
        set_text(h, IDC_STATUS, st(p).status);
        CheckRadioButton(h, IDC_INSTALL, IDC_LOGS, IDC_INSTALL);
    } else if (p == Page::Restore) {
        set_text(h, IDC_R4, kRestoreSonyLabel);
        CheckRadioButton(h, IDC_R1, IDC_R6, IDC_R1);
    } else if (p == Page::Player) {
        for (const auto& r : kPlayerRows)
            set_text(h, r.id, player_label(r.player));
        CheckRadioButton(h, IDC_P1, IDC_P6, IDC_P1);
    }
    apply(p);
}

int CALLBACK sheet_proc(HWND h, UINT m, LPARAM)
{
    if (m == PSCB_INITIALIZED)
        g->sheet = h;
    return 0;
}

INT_PTR CALLBACK page_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_INITDIALOG) {
        Page p = (Page)((PROPSHEETPAGEW*)l)->lParam;
        SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)p);
        g->pages[(int)p] = h;
        init_page(h, p);
        return TRUE;
    }
    Page p = (Page)GetWindowLongPtrW(h, GWLP_USERDATA);
    if (m == WM_DPICHANGED_AFTERPARENT) {
        PostMessageW(h, kApplyMsg, 0, 0);
        return FALSE;
    }
    if (m == kApplyMsg) {
        apply(p);
        return TRUE;
    }
    if (m == WM_COMMAND && LOWORD(w) == IDC_UNITS && (p == Page::Unit || p == Page::Version)) {
        if (HIWORD(w) == LBN_SELCHANGE)
            buttons(p);
        else if (HIWORD(w) == LBN_DBLCLK && g->waiting && SendMessageW((HWND)l, LB_GETCURSEL, 0, 0) != LB_ERR)
            PropSheet_PressButton(g->sheet, PSBTN_NEXT);
        return TRUE;
    }
    if (m == WM_COMMAND && HIWORD(w) == BN_CLICKED) {
        command(h, p, LOWORD(w));
        return TRUE;
    }
    if (m != WM_NOTIFY)
        return FALSE;
    const NMHDR* n = (const NMHDR*)l;
    if (!g->sheet && n->code >= PSN_LAST && n->code <= PSN_FIRST)
        g->sheet = n->hwndFrom;
    if (n->idFrom == IDC_REPORT && (n->code == NM_CLICK || n->code == NM_RETURN)) {
        save_log();
        return TRUE;
    }
    LRESULT r = 0;
    if (!notify(h, p, n->code, r))
        return FALSE;
    SetWindowLongPtrW(h, DWLP_MSGRESULT, r);
    return TRUE;
}

bool shot_state(const std::string& name)
{
    std::string hand = fill(kHandOff, {"run the installer again"});
    std::string folder = std::string(kFolderLine) + kShotFolder, handed = std::string(kStateHanded) + "\n" + folder;
    std::string set = std::string(kShotDx160) + "\\stock-20261208-101500";
    std::string before = std::string(kShotDx160) + "\\before-20261219-091500";
    std::string fresh = std::string(kShotDx160) + "\\stock-20261219-091500";
    std::string a30_set = std::string(kShotA30) + "\\20261208-101500", off = std::string(" ") + kA30TurningOff;
    std::string a30_folder = std::string(kFolderLine) + kShotA30;
    std::string long_a30 = "C:\\Users\\funeos-shot-long-user-name\\funeOS backup\\a30-0123456789abcdef0123456789abcdef";
    std::string half = std::string(" ") + kA30OffCut;
    std::string copy = std::string(kShotDx160) + "\\20261208-101500\\internal";
    std::string package = "\n" + fill(kDX160Package, {"oem42.inf"}), dx_folder = std::string(kFolderLine) + kShotDx160;
    std::string profile = "C:\\Users\\funeos-shot-long-user-name\\OneDrive - funeOS shot organization";
    std::string long_dx = profile + "\\Documents\\Music players\\DX160 backups\\";
    while (long_dx.size() < 244)
        long_dx += "funeOS backup ";
    long_dx = long_dx.substr(0, 244) + "\\0123456789abcdef";
    std::string long_set = long_dx + "\\stock-20261208-101500", long_fresh = long_dx + "\\stock-20261219-091500";
    std::string long_folder = std::string(kFolderLine) + long_dx;
    std::string saved_note = " " + fill(kDX160StockSaved, {long_set, long_fresh});
    std::string back = fill(kDX160BackInLoader, {kRerun, kRestoreIbasso}) + saved_note;
    std::string lost = kA30StateFuneos + package + "\nThe log did not save (";
    std::string unsaved = "\\funeOS installer log 20261220-111500.txt did not write).";
    std::string m500_folder = std::string("\n") + kFolderLine + kShotM500;
    std::string long_m500 =
        "C:\\Users\\funeos-shot-long-user-name\\funeOS backup\\m500-0123456789abcdef0123456789abcdef";
    Choices dx, dx_all;
    dx.dx160 = dx_all.dx160 = true;
    dx.folder = dx_all.folder = kShotDx160;
    dx.dx160_small = dx_all.dx160_small = 243269632ull;
    dx_all.dx160_all = 25962217472ull;
    const std::string releases = "C:\\Users\\username\\AppData\\Local\\funeos-install\\releases\\"
                                 "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    struct Shot {
        const char* name;
        Page page;
        Gate gate;
        std::string text, status;
        bool a30 = false, release = false, load = false;
        Choices choice;
        std::vector<Board> boards;
        std::vector<std::string> players;
    } shots[] = {
        {"welcome", Page::Welcome, Gate::None, "", ""},
        {"welcome-outdated", Page::Welcome, Gate::None, "", fill(kInstallerOutdated, {kDownloadUrl})},
        {"player", Page::Player, Gate::None, "", "", false, false, false, {}, {}, shipped_players()},
        {"unit", Page::Unit, Gate::None, kA30UnitAsk, "", false, false, false, {}, {},
         {"NW-A30 series, serial ending 0123, last used 2026-12-13 for an install",
          "NW-A50 series, serial ending 4567, last used 2026-12-10 for a restore, unfinished", kA30UnitNone}},
        {"version", Page::Version, Gate::None, kVersionAsk, "", false, false, false, {}, {},
         {fill(kVersionNewest, {"v0.6.3", "2027-01-03"}), fill(kVersionRow, {"v0.6.2.2", "2026-12-31"}),
          fill(kVersionRow, {"v0.6.2.1", "2026-12-24"})}},
        {"player-dx160", Page::Player, Gate::None, "", "", false, false, false, {}, {},
         {"a105", "a30", "a40", "a50", "dx160"}},
        {"player-norelease", Page::Stop, Gate::None, fill(kA30NoRelease, {kA50Board.file, kFromFolder}),
         "Nothing on the player was changed.", false, true},
        {"player-banner", Page::Release, Gate::None, fill(kPutsVersion, {"v0.6.0"}),
         "The source code of the funeOS kernel is at https://funeos.com/fw/v0.6.0/source/funeos-a105-kernel.tar.gz."},
        {"prepare", Page::Prepare, Gate::Prepare, gate_text(Gate::Prepare), ""},
        {"allow", Page::Prepare, Gate::Allow, gate_text(Gate::Allow, {"1F:2E:3D"}), ""},
        {"android-setup", Page::Prepare, Gate::AndroidSetup, gate_text(Gate::AndroidSetup), ""},
        {"to-recovery", Page::Connect, Gate::ToRecovery, gate_text(Gate::ToRecovery), ""},
        {"usb-debug", Page::Connect, Gate::UsbDebug, gate_text(Gate::UsbDebug), ""},
        {"update-checks", Page::Checks, Gate::Wait, fill(kM500Copying, {"31", "76"}),
         fill(kUpFromTo, {"v0.6.2", "v0.6.3"}) + "\n" + kUpNews +
             "\n- Lyrics from the microSD card, line by line\n- Fixed no sound after a USB DAC was unplugged\n- Faster "
             "start"},
        {"update-write", Page::Unlock, Gate::Wait, kUpInstalling, ""},
        {"update-done", Page::Done, Gate::None, fill(kA30StartedVersion, {"v0.6.3"}), ""},
        {"update-same", Page::Done, Gate::None, fill(kUpNewest, {"v0.6.3"}), "Nothing on the player was changed."},
        {"update-older", Page::Stop, Gate::None, fill(kUpOlder, {"v0.6.3", "v0.6.2"}),
         "Nothing on the player was changed."},
        {"update-stuck", Page::Stop, Gate::None, fill(kUpNotDone, {"v0.6.3", "v0.6.2", "Select Retry"}),
         "funeOS is on the player as before."},
        {"to-fastboot", Page::Restoring, Gate::ToFastboot, gate_text(Gate::ToFastboot), ""},
        {"checks", Page::Checks, Gate::Space, gate_text(Gate::Space, {"6.0", kShotFolder, "2.1", kOtherFolder}), ""},
        {"card-file", Page::Checks, Gate::CardFile, gate_text(Gate::CardFile, {"421"}), ""},
        {"card-novolume", Page::Stop, Gate::None, fill(kCardNoVolume, {kRerun}), "Nothing on the player was changed."},
        {"card-nowrite", Page::Stop, Gate::None, fill(kCardNoWrite, {"Select Retry to try again."}),
         "Nothing on the player was changed."},
        {"card-exfat", Page::Stop, Gate::None, fill(kCardExfat, {releases, kRerun, "a105.upt and a105.upt.sig"}),
         "Nothing on the player was changed."},
        {"card-space", Page::Stop, Gate::None, fill(kCardSpace, {"421", "180", kRerun}),
         "Nothing on the player was changed."},
        {"card-small", Page::Stop, Gate::None, fill(kCardSmall, {"421", "255", kRerun}),
         "Nothing on the player was changed."},
        {"choices", Page::Choices, Gate::None, model_note("icx1293_001") + "\n" + kOneCopyReplaced, ""},
        {"erase", Page::Erase, Gate::None,
         fill(kEraseAsk, {"Unlocking the bootloader"}) + " " + ask_words(Ask::Erase), ""},
        {"files", Page::Files, Gate::Wait, fill(kFilesCopying, {"800", "2400"}), ""},
        {"unlock", Page::Unlock, Gate::Wait, kUnlocking, ""},
        {"recovery", Page::Recovery, Gate::Wait, fill(kPartsCopying, {"28"}), ""},
        {"handoff", Page::Handoff, Gate::None, hand, handed},
        {"handoff-reinstall", Page::Handoff, Gate::None,
         fill(kHandOffReinstall, {"run the installer again"}), handed},
        {"stop", Page::Stop, Gate::None, kStopNotYet,
         "Nothing on the player was changed."},
        {"restore", Page::Restore, Gate::None, "", ""},
        {"restore-a105", Page::Restore, Gate::None, "", "", false, false, false, {}, {Board::A105}},
        {"restore-a30", Page::Restore, Gate::None, "", "", false, false, false, {}, {Board::A30}},
        {"restore-dx160", Page::Restore, Gate::None, "", "", false, false, false, {}, {Board::DX160}},
        {"restore-a105-dx160", Page::Restore, Gate::None, "", "", false, false, false, {}, {Board::A105, Board::DX160}},
        {"download", Page::Download, Gate::A30Entry, gate_text(Gate::A30Entry), ""},
        {"update-download", Page::Download, Gate::A30Entry, gate_text(Gate::A30Entry), kA30NoDebug},
        {"update-download-refused", Page::Download, Gate::A30Entry, gate_text(Gate::A30Entry), kOwnDownload},
        {"download-open", Page::Writing, Gate::Wait, fill(kA30Reading, {"12", "26"}), kA30LetGo},
        {"download-driver", Page::Download, Gate::Driver, kDriverDownload, ""},
        {"writing", Page::Writing, Gate::Wait, fill(kA30Writing, {"420", "861"}), ""},
        {"a30-erase", Page::Erase, Gate::None, std::string(kA30EraseAsk) + " " + ask_words(Ask::EraseFirst), ""},
        {"a30-erase-late", Page::Erase, Gate::None, std::string(kA30EraseLate) + " " + ask_words(Ask::EraseFirst), ""},
        {"a30-update-backing", Page::Writing, Gate::Wait, fill(kA30Copying, {"420", "861"}),
         fill(kUpFromTo, {"v0.6.2", "v0.6.3"})},
        {"a30-done-newest", Page::Done, Gate::None, fill(kUpNewest, {"v0.6.3"}) + " " + kA30Off,
         "Nothing on the player was changed.", true},
        {"a30-stop-older", Page::Stop, Gate::None,
         fill(kUpOlderPlain, {"v0.6.4", "v0.6.3"}) + " " + fill(kA30NewerAgain, {"v0.6.4"}) + " " + kA30Off,
         "Nothing on the player was changed.", true},
        {"a30-restore", Page::Confirm, Gate::None, fill(kA30RestoreOther, {kShotA30}), ""},
        {"a30-stop-series", Page::Stop, Gate::None,
         fill(kA30OtherSeries, {kA50Board.label, kA30Board.label, "Select Retry"}) + off,
         "Nothing on the player was changed.", true},
        {"a30-stop-other-unit", Page::Stop, Gate::None, std::string(kA30LetGoStop) + " " + kA30OtherUnit + off,
         "Nothing on the player was changed.", true},
        {"a30-stop-nobackup", Page::Stop, Gate::None,
         std::string(kA30LetGoStop) + " " + fill(kA30NoBackupHere, {upper_first(kSetFolder)}) + off,
         "Nothing on the player was changed.", true, false, true},
        {"a30-done", Page::Done, Gate::None, fill(kA30StartedSony, {a30_set}),
         std::string(kA30StateSony) + "\n" + a30_folder, true},
        {"a30-done-funeos", Page::Done, Gate::None, kA30StartedFuneos,
         std::string(kA30StateFuneos) + "\n" + a30_folder, true},
        {"a30-done-update-unseen", Page::Done, Gate::None, fill(kA30OnPlayer, {"v0.6.3"}),
         std::string(kA30StateFuneos) + "\n" + a30_folder, true},
        {"a30-done-install-unseen", Page::Done, Gate::None, fill(kA30OnPlayerFirst, {"v0.6.3"}),
         std::string(kA30StateFuneos) + "\n" + a30_folder, true},
        {"a30-done-sony-unseen", Page::Done, Gate::None, fill(kA30SonyOnPlayer, {a30_set}) + " " + kA30UpdaterGone,
         std::string(kA30StateSony) + "\n" + a30_folder, true},
        {"a30-done-funeos-unread-cut", Page::Done, Gate::None,
         std::string(kA30StartedFuneos) + " " + fill(kA30CutUnreadNote, {"0.6.0"}),
         std::string(kA30StateFuneos) + "\n" + a30_folder, true},
        {"a30-done-long", Page::Done, Gate::None, fill(kA30StartedSony, {long_a30 + "\\20261208-101500"}),
         std::string(kA30StateSony) + "\n" + kFolderLine + long_a30, true},
        {"a30-stop", Page::Stop, Gate::None, fill(kA30NoRelease, {kA30Board.file, kFromFolder}) + off,
         "Nothing on the player was changed.", true, true},
        {"a30-installed", Page::Writing, Gate::Wait, std::string(kA30Installed) + " " + kA30CableIn, ""},
        {"a30-restored", Page::Restoring, Gate::Wait, fill(kA30Restored, {a30_set}) + " " + kA30CableIn, ""},
        {"a30-restored-updater", Page::Restoring, Gate::Wait,
         fill(kA30Restored, {a30_set}) + " " + kA30UpdaterGone + " " + kA30CableIn, ""},
        {"a30-restored-logo-updater", Page::Restoring, Gate::Wait,
         fill(kA30Restored, {long_a30 + "\\20261208-101500"}) + " " + kA30LogoStays + " " + kA30UpdaterGone + " " +
             kA30CableIn, ""},
        {"a30-stop-read", Page::Stop, Gate::None, fill(kA30ReadFailed, {"firmware", "the read: status error"}) + off,
         "Nothing on the player was changed.", true},
        {"a30-stop-read-cut", Page::Stop, Gate::None,
         fill(kA30ReadCut, {"firmware", "the read: status error"}) + half, kA30StateCut, true},
        {"a30-stop-backup-hung", Page::Stop, Gate::None,
         kA30BackupFuneos + half + " " + fill(kA30HungNext, {kInstallFuneos}), kA30StateHung, true},
        {"a30-stop-restore-read", Page::Stop, Gate::None,
         fill(kA30RestoreRead, {"firmware", "the read: status error", upper_first(kRerun)}) + off,
         "Nothing on the player was changed.", true},
        {"a30-stop-twice", Page::Stop, Gate::None, kA30ReadTwice + off, "Nothing on the player was changed.", true},
        {"a30-stop-tries", Page::Stop, Gate::None, fill(kA30TriesOut, {upper_first(kRestoreSony)}) + half,
         kA30StateCut, true},
        {"a30-stop-tries-noband", Page::Stop, Gate::None, fill(kA30TriesOutNoBand, {kInstallFuneos}) + half,
         kA30StateCut, true},
        {"a30-stop-read-cut-noband", Page::Stop, Gate::None,
         fill(kA30ReadCutNoBand, {"firmware", "the read: status error"}) + half, kA30StateCut, true},
        {"a30-stop-write-stopped", Page::Stop, Gate::None,
         fill(kA30WriteStopped, {"the write: status error"}) + half, kA30StateCut, true},
        {"a30-stop-write-stopped-noband", Page::Stop, Gate::None,
         fill(kA30WriteStoppedFinish, {"the write: status error"}) + half, kA30StateCut, true},
        {"a30-stop-back-failed", Page::Stop, Gate::None,
         fill(kA30BackFailed, {"the write: status error", upper_first(kRestoreSony)}) + half, kA30StateCut, true},
        {"a30-stop-back-failed-noband", Page::Stop, Gate::None,
         fill(kA30BackFailedNoBand, {"the write: status error", kInstallFuneos}) + half, kA30StateCut, true},
        {"a30-stop-back-cut", Page::Stop, Gate::None,
         fill(kA30BackCut, {"the write: status error", upper_first(kRestoreSony)}) + half, kA30StateCut, true},
        {"a30-stop-back-cut-noband", Page::Stop, Gate::None,
         fill(kA30BackCutNoBand, {"the write: status error", kInstallFuneos}) + half, kA30StateCut, true},
        {"a30-stop-release-cut", Page::Stop, Gate::None,
         fill(kA30ReleaseCut, {"The update file", "its size differs", kRerun, kRestoreSony}) + half, kA30StateCut,
         true},
        {"a30-stop-release-cut-noband", Page::Stop, Gate::None,
         fill(kA30ReleaseCutNoBand, {"The update file", "its size differs", kRerun}) + half, kA30StateCut, true},
        {"a30-stop-storage-wrote", Page::Stop, Gate::None, std::string(kA30NotLayoutWrote) + half, kA30StateCut,
         true},
        {"a30-stop-restore-tries", Page::Stop, Gate::None, fill(kA30RestoreTries, {upper_first(kRerun)}) + half,
         kA30StateCut, true},
        {"a30-stop-write", Page::Stop, Gate::None,
         fill(kA30WriteNone, {"there is no checked place in the player's storage for this write"}) + off,
         "Nothing on the player was changed.", true},
        {"a30-stop-layout", Page::Stop, Gate::None,
         fill(kA30WriteLayoutChanged, {"the player's storage layout no longer reads as it did at the start"}) + half,
         kA30StateCut, true},
        {"a30-stop-rolled-back", Page::Stop, Gate::None,
         fill(kA30RolledBack, {"part of the player's storage read back differently"}) + " " +
             fill(kA30Erased, {kRestoreSony}) + off,
         kA30StateBack, true},
        {"a30-stop-setbad", Page::Stop, Gate::None,
         fill(kA30SetBad, {a30_set, "the backup.sha256 in that folder has no complete entry for tee1.img"}) + off,
         "Nothing on the player was changed.", true},
        {"a30-stop-setbad-cut", Page::Stop, Gate::None,
         fill(kA30SetBadCut, {a30_set, "the tee1.img in that folder differs from what the installer read from the "
                                       "player"}) +
             half,
         kA30StateCut, true},
        {"a30-stop-norecord-cut", Page::Stop, Gate::None, fill(kA30NoRecordCut, {kRestoreSony, kInstallFuneos}) + half,
         kA30StateCut, true},
        {"a30-stop-norecord-cut-noband", Page::Stop, Gate::None, std::string(kA30NoRecordCutNoBand) + half,
         kA30StateCut, true},
        {"a30-stop-setbad-cut-noband", Page::Stop, Gate::None,
         fill(kA30SetBadCutNoBand,
              {a30_set, "the tee1.img in that folder differs from what the installer read from the player"}) +
             half,
         kA30StateCut, true},
        {"a30-stop-cut-release-noband", Page::Stop, Gate::None,
         fill(kA30CutReleaseNoBand, {"0.6.0", kA30Board.file, kFromFolder}) + half, kA30StateCut, true},
        {"a30-stop-rolled-back-noband", Page::Stop, Gate::None,
         fill(kA30RolledBack, {"part of the player's storage read back differently"}) + " " +
             fill(kA30ErasedNoBand, {kInstallFuneos}) + off,
         kA30StateBack, true},
        {"a30-stop-storage", Page::Stop, Gate::None, std::string(kA30NotLayout) + " " + kA30Off,
         "Nothing on the player was changed.", true},
        {"a30-stop-series-unknown", Page::Stop, Gate::None, std::string(kA30SeriesUnknown) + " " + kA30Off,
         "Nothing on the player was changed.", true},
        {"a30-restore-earlier", Page::Confirm, Gate::None, kA30RestoreAskEarlier, ""},
        {"a30-restore-older", Page::Confirm, Gate::None, kA30RestoreAskOlder, ""},
        {"a30-restore-updater", Page::Confirm, Gate::None,
         std::string(kA30RestoreAskOlder) + " " + kA30RestoreAskUpdater, ""},
        {"a30-stop-changed", Page::Stop, Gate::None, fill(kA30RestoreChanged, {a30_set}) + " " + kA30Off,
         "Nothing on the player was changed.", true},
        {"a30-stop-other-mod", Page::Stop, Gate::None, fill(kA30RestoreOtherMod, {kShotA30}) + " " + kA30Off,
         "Nothing on the player was changed.", true},
        {"a30-stop-restore-earlier", Page::Stop, Gate::None,
         fill(kA30RestoreStoppedEarlier,
              {"the player's storage layout no longer reads as it did at the start", upper_first(kRestoreSony)}) +
             half,
         kA30StateCut, true},
        {"a30-restored-earlier", Page::Restoring, Gate::Wait,
         fill(kA30RestoredEarlier, {a30_set}) + " " + kA30Off + " " + kA30CableIn, ""},
        {"a30-restored-earlier-off", Page::Done, Gate::None, fill(kA30RestoredEarlier, {a30_set}) + " " + kA30Off,
         std::string(kA30StateBack) + "\n" + a30_folder, true},
        {"a30-done-earlier", Page::Done, Gate::None, fill(kA30StartedEarlier, {a30_set}),
         std::string(kA30StateBack) + "\n" + a30_folder, true},
        {"a30-done-earlier-unseen", Page::Done, Gate::None, fill(kA30EarlierOnPlayer, {a30_set}),
         std::string(kA30StateBack) + "\n" + a30_folder, true},
        {"dx160-loader", Page::Connect, Gate::DX160Loader,
         gate_text(Gate::DX160Loader, {kDX160PlayHold, kDX160EitherAdb}), ""},
        {"dx160-loader-android", Page::Connect, Gate::DX160Loader,
         gate_text(Gate::DX160Loader, {kDX160PlayHold, kDX160AndroidAdb}), ""},
        {"dx160-loader-funeos", Page::Connect, Gate::DX160Loader,
         gate_text(Gate::DX160Loader, {kDX160PlayHold, kNoAdbNote}), kUpNoDebug},
        {"dx160-loader-play", Page::Writing, Gate::DX160Loader, kDX160PlayHold, ""},
        {"dx160-recovery", Page::Connect, Gate::Wait, kDX160Recovery, ""},
        {"dx160-driver", Page::Checks, Gate::Driver, kDriverRk, ""},
        {"dx160-driver-here", Page::Checks, Gate::Driver, kDriverRkHere, ""},
        {"dx160-choices", Page::Choices, Gate::None, kDX160NoFiles, "", false, false, false, dx_all},
        {"dx160-choices-nosize", Page::Choices, Gate::None, "", "", false, false, false, dx},
        {"dx160-erase", Page::Erase, Gate::None, std::string(kDX160EraseAsk) + " " + ask_words(Ask::Erase), ""},
        {"dx160-erase-nofiles", Page::Erase, Gate::None,
         std::string(kDX160EraseNoFiles) + " " + ask_words(Ask::Erase), ""},
        {"dx160-backing", Page::Writing, Gate::Wait, fill(kA30Copying, {"25962", "51924"}), ""},
        {"dx160-checking", Page::Writing, Gate::Wait, fill(kA30Checking, {set}), ""},
        {"dx160-writing-back", Page::Writing, Gate::Wait, fill(kA30WritingBack, {"167", "335"}), ""},
        {"dx160-restore", Page::Confirm, Gate::None,
         std::string(kDX160RestoreAsk) + " " + fill(kDX160CopyBack, {copy}), ""},
        {"dx160-restore-older", Page::Confirm, Gate::None,
         std::string(kDX160RestoreAsk) + " " + fill(kDX160OlderSet, {fresh, "2026-12-08", set}) + " " +
             kDX160OlderStorage, ""},
        {"dx160-restore-other", Page::Confirm, Gate::None, fill(kDX160OtherSet, {"9f3a"}), ""},
        {"dx160-restoring", Page::Restoring, Gate::Wait, fill(kDX160Restoring, {"25786", "51572"}), kDX160MiscKept},
        {"dx160-done", Page::Done, Gate::None, kDX160FirstStart, kA30StateFuneos + package + "\n" + dx_folder, true},
        {"dx160-done-writer", Page::Done, Gate::None, kDX160FirstWriter, kA30StateFuneos + package + "\n" + dx_folder,
         true},
        {"dx160-done-update", Page::Done, Gate::None, fill(kA30StartedVersion, {"v0.6.0"}),
         kA30StateFuneos + package + "\n" + dx_folder, true},
        {"dx160-done-kept", Page::Done, Gate::None,
         fill(kA30StartedVersion, {"v0.6.0"}) + " " + fill(kDX160BeforeKept, {before}),
         kA30StateFuneos + package + "\n" + dx_folder, true},
        {"dx160-done-nostock", Page::Done, Gate::None,
         fill(kA30StartedVersion, {"v0.6.0"}) + " " + fill(kDX160StockMissing, {set}),
         kA30StateFuneos + package + "\n" + dx_folder, true},
        {"dx160-done-newstock", Page::Done, Gate::None,
         fill(kA30StartedVersion, {"v0.6.0"}) + " " + fill(kDX160StockSaved, {set, fresh}),
         kA30StateFuneos + package + "\n" + dx_folder, true},
        {"dx160-done-norecovery", Page::Done, Gate::None,
         fill(kA30StartedVersion, {"v0.6.0"}) + " " + fill(kDX160StockNoRecovery, {set}),
         kA30StateFuneos + package + "\n" + dx_folder, true},
        {"dx160-restored", Page::Done, Gate::None,
         fill(kDX160Restored, {set}) + " " + kDX160AndroidStarts + " " + kDX160NoLogoBack + " " + kDX160MiscKept,
         kDX160StateIbasso + package + "\n" + dx_folder, true},
        {"dx160-restored-recoveryfrom", Page::Done, Gate::None,
         fill(kDX160Restored, {set}) + " " + kDX160AndroidStarts + " " + fill(kDX160RecoveryFrom, {fresh}),
         kDX160StateIbasso + package + "\n" + dx_folder, true},
        {"dx160-done-writer-long", Page::Done, Gate::None, kDX160FirstWriter + saved_note,
         kA30StateFuneos + package + "\n" + long_folder, true},
        {"dx160-restored-long", Page::Done, Gate::None,
         fill(kDX160Restored, {long_set}) + " " + kDX160AndroidStarts + " " + kDX160NoLogoBack + " " +
             fill(kDX160RecoveryFrom, {long_fresh}) + " " + kDX160MiscKept,
         kDX160StateIbasso + package + "\n" + long_folder, true},
        {"dx160-stop-setbad", Page::Stop, Gate::None,
         fill(kDX160SetBadCut, {set, "the resource.img in that folder differs from what the installer read from the "
                                     "player"}),
         kA30StateCut + package, true},
        {"dx160-stop-resource", Page::Stop, Gate::None, fill(kDX160LogoOther, {kRestoreIbasso, kInstallFuneos}),
         kA30StateCut, true},
        {"dx160-stop-norecord", Page::Stop, Gate::None, fill(kDX160NoRecordCut, {kRestoreIbasso, kInstallFuneos}),
         kA30StateCut, true},
        {"stop-internal-full", Page::Stop, Gate::None, fill(kInternalFull, {kRerun}),
         "Nothing on the player was changed."},
        {"stop-internal-find", Page::Stop, Gate::None,
         "The player's internal storage could not be listed (the search for files of 4 GiB or more ended with exit "
         "127 and no output).",
         "Nothing on the player was changed."},
        {"dx160-stop-save", Page::Stop, Gate::None, fill(kA30SaveFailed, {set + "\\userdata.windows", kLoadFolder}),
         "Nothing on the player was changed.", true, false, true},
        {"dx160-stop-root", Page::Stop, Gate::None, kDX160RootStop, "Nothing on the player was changed."},
        {"dx160-stop-stock", Page::Stop, Gate::None, fill(kDX160StockGone, {set}),
         "Nothing on the player was changed."},
        {"dx160-stop-writer", Page::Stop, Gate::None,
         fill(kDX160ReleaseOther, {"C:\\Users\\username\\Downloads\\dx160.upt", "v0.6.1",
                                   fill(kDX160SameRelease, {kFromFolder})}),
         "Nothing on the player was changed.", true, true},
        {"dx160-stop-writer-cut", Page::Stop, Gate::None,
         fill(kDX160ReleaseOther, {"C:\\Users\\username\\Downloads\\dx160.upt", "v0.6.1",
                                   fill(kDX160BackFirst, {kRestoreIbasso, kInstallFuneos})}),
         kA30StateCut, true, true},
        {"dx160-stop-writer-files", Page::Stop, Gate::None,
         fill(kDX160ReleaseFiles, {"C:\\Users\\username\\Downloads\\dx160.upt",
                                   fill(kDX160SameRelease, {kFromFolder})}),
         "Nothing on the player was changed.", true, true},
        {"dx160-stop-back", Page::Stop, Gate::None,
         fill(kA30BackFailed, {"part of the player's storage read back differently", upper_first(kRestoreIbasso)}),
         kA30StateCut, true},
        {"dx160-stop-loader-desktop", Page::Stop, Gate::None, back, lost + profile + "\\Desktop" + unsaved, true},
        {"dx160-stop-loader-long", Page::Stop, Gate::None, back, lost + long_dx + unsaved, true},
        {"dx160-stop-boot", Page::Stop, Gate::None, fill(kDX160BootBadCut, {"1.05.162"}), kA30StateCut, true},
        {"dx160-stop-recovery", Page::Stop, Gate::None, fill(kDX160InRecovery, {upper_first(kRestoreIbasso)}),
         kA30StateFuneos, true},
        {"dx160-stop-android", Page::Stop, Gate::None, fill(kDX160InAndroid, {upper_first(kRestoreIbasso)}),
         kA30StateFuneos, true},
        {"dx160-stop-cut", Page::Stop, Gate::None, fill(kDX160RestoreCut, {kRestoreIbasso}), kA30StateCut, true},
        {"dx160-stop-framing", Page::Stop, Gate::None, fill(kDX160Framing, {"READ_LBA: CSW status other than 0 or 1"}),
         kA30StateCut, true},
        {"dx160-stop-release", Page::Stop, Gate::None,
         fill(kDX160CutRelease, {"v0.6.0", kFromFolder, kRestoreIbasso}), kA30StateCut, true, true},
        {"dx160-stop-read", Page::Stop, Gate::None,
         fill(kDX160ReadCut, {"READ_LBA: the player answered failed"}), kA30StateCut, true},
        {"dx160-stop-maskrom", Page::Stop, Gate::None, kDX160Maskrom, "Nothing on the player was changed."},
        {"dx160-stop-holds", Page::Stop, Gate::None, fill(kDX160Holds, {"iBasso's firmware"}),
         "Nothing on the player was changed.", true},
        {"dx160-stop-logo", Page::Stop, Gate::None, kDX160Logo, "Nothing on the player was changed."},
        {"dx160-stop-chosen", Page::Stop, Gate::None, kDX160OtherChosen, "Nothing on the player was changed."},
        {"dx160-stop-boot-update", Page::Stop, Gate::None, fill(kDX160BootBadOverCut, {"1.05.162"}), kA30StateCut,
         true},
        {"dx160-stop-bigset", Page::Stop, Gate::None, kDX160SetTooBig, "Nothing on the player was changed.", true,
         false, true},
        {"dx160-stop-norecovery", Page::Stop, Gate::None, fill(kDX160SetNoRecovery, {set}),
         "Nothing on the player was changed.", true, false, true},
        {"dx160-stop-otherfw", Page::Stop, Gate::None, fill(kDX160SetOtherFw, {set, "1.05.162", "1.09.350"}),
         "Nothing on the player was changed.", true, false, true},
        {"dx160-stop-recoveryunread", Page::Stop, Gate::None, fill(kDX160RecoveryUnread, {fresh, kRerun}),
         "Nothing on the player was changed.", true, false, true},
        {"dx160-stop-nosave", Page::Stop, Gate::None, fill(kDX160NoRecoverySave, {kRestoreIbasso}),
         "Nothing on the player was changed.", true},
        {"m500-connect", Page::Connect, Gate::M500Adb, gate_text(Gate::M500Adb, {kM500EitherAdb}), ""},
        {"m500-connect-key", Page::Restoring, Gate::M500Adb,
         gate_text(Gate::M500Adb, {std::string(kM500EitherAdb) + kM500NextKey}), ""},
        {"m500-driver", Page::Checks, Gate::Driver, kDriverLoader, ""},
        {"m500-driver-connect", Page::Connect, Gate::Driver, kDriverLoader, ""},
        {"m500-driver-restore", Page::Restoring, Gate::Driver, kDriverLoader, ""},
        {"m500-erase", Page::Erase, Gate::None, std::string(kM500EraseAsk) + " " + ask_words(Ask::Erase), ""},
        {"m500-erase-other", Page::Erase, Gate::None,
         fill(kM500FwOther, {"1.41", "1.30"}) + " " + fill(kM500FwFirst, {"1.41"}) + "\n\n" + kM500EraseAsk + " " +
             ask_words(Ask::Erase),
         ""},
        {"m500-older", Page::Writing, Gate::Wait, fill(kM500Copying, {"12", "86"}),
         fill(kUpToOlder, {"v0.6.3", "v0.6.2.2"}) + "\n" + kM500MusicNote},
        {"m500-writing", Page::Writing, Gate::Wait, fill(kM500Restart2, {}), kM500Restarts},
        {"m500-setup", Page::Writing, Gate::Wait, kM500SetupShown, kM500Restarts},
        {"m500-copy", Page::Writing, Gate::Wait, fill(kM500Checking, {"12", "86"}), ""},
        {"m500-confirm", Page::Confirm, Gate::None,
         fill(kM500RestoreAsk, {"0123456789abcdef"}) + " " + fill(kDX160CopyBack, {long_m500 + "\\internal"}), ""},
        {"m500-restoring", Page::Restoring, Gate::Wait, kM500Erasing, ""},
        {"restore-m500", Page::Restore, Gate::None, "", "", false, false, false, {}, {Board::M500}},
        {"m500-done", Page::Done, Gate::None, fill(kM500Restart4, {"v0.6.0"}),
         kA30StateFuneos + m500_folder, true},
        {"m500-done-hiby", Page::Done, Gate::None, kM500Restored, kM500StateHiby + m500_folder, true},
        {"m500-stop-update", Page::Stop, Gate::None, kM500UpdateFirst, "Nothing on the player was changed.", true},
        {"m500-stop-old", Page::Stop, Gate::None, fill(kM500TooOld, {"1.20"}), "Nothing on the player was changed.",
         true},
        {"m500-stop-files", Page::Stop, Gate::None, fill(kM500Unknown, {"v0.6.0"}),
         "Nothing on the player was changed.", true},
        {"m500-stop-loader", Page::Stop, Gate::None, std::string(kM500OldLoader) + " " + kM500FallBack,
         kM500StatePart + m500_folder, true},
        {"m500-stop-loader-restore", Page::Stop, Gate::None, std::string(kM500OldRestore) + " " + kM500FallBack,
         "Nothing on the player was changed.", true},
        {"m500-stop-refused", Page::Stop, Gate::None,
         fill(kM500RefusedCut, {kM500WritingFuneos, "Flashing is not allowed", kRestoreHiby}),
         kM500StateWritten + m500_folder, true},
        {"m500-stop-usb", Page::Stop, Gate::None,
         fill(kM500UsbCut, {"the write of init_boot_a", "usb error no device", kRestoreHiby}),
         kM500StateWritten + m500_folder, true},
        {"m500-stop-apply", Page::Stop, Gate::None, fill(kM500ApplyRetry, {kM500WhyTries, kRerun, kRestoreHiby}),
         kM500StatePart + m500_folder, true},
        {"m500-stop-start", Page::Stop, Gate::None, fill(kM500NoStart, {kRestoreHiby}),
         kM500StatePart + m500_folder, true},
        {"m500-stop-back", Page::Stop, Gate::None, fill(kM500NotBack, {kRerun, kRestoreHiby}),
         kM500StateWritten + m500_folder, true},
        {"m500-stop-confirm", Page::Stop, Gate::None, fill(kM500SeqUnread, {kRerun}), kM500StateRestarted + m500_folder,
         true},
    };
    for (const Shot& s : shots) {
        if (name != s.name)
            continue;
        g->shot = g->target = s.page;
        g->waiting = true;
        st(s.page).text = s.text;
        st(s.page).gate = s.gate;
        st(s.page).status = g->stop_state = s.status;
        g->a30_end = s.a30;
        g->show_release = s.release;
        g->show_load = s.load;
        g->choice = s.choice;
        g->boards = s.boards;
        g->offered = s.players;
        if (s.page == Page::Unit || s.page == Page::Version) {
            g->unit_rows = s.players;
            g->unit_plugged = 0;
        }
        if (g->choice.folder.empty())
            g->choice.folder = kShotFolder;
        return true;
    }
    return false;
}

}

int wizard_main(const WizardArgs& args)
{
    App app;
    app.args = args;
    app.inst = GetModuleHandleW(nullptr);
    g = &app;
    if (!args.page.empty() && !shot_state(args.page)) {
        g = nullptr;
        return 2;
    }
    InitializeCriticalSection(&app.lock);
    app.answered = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    app.report_ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    app.list_ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    INITCOMMONCONTROLSEX icc = {sizeof icc, ICC_STANDARD_CLASSES | ICC_PROGRESS_CLASS | ICC_LINK_CLASS};
    InitCommonControlsEx(&icc);
    HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    WNDCLASSW wc = {};
    wc.lpfnWndProc = sink_proc;
    wc.hInstance = app.inst;
    wc.lpszClassName = L"funeos-install-sink";
    RegisterClassW(&wc);
    app.sink = CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, app.inst, nullptr);
    std::wstring titles[kPages];
    PROPSHEETPAGEW psp[kPages] = {};
    for (int i = 0; i < kPages; i++) {
        titles[i] = wide(page_title((Page)i));
        psp[i].dwSize = sizeof psp[i];
        psp[i].dwFlags = PSP_USEHEADERTITLE;
        psp[i].hInstance = app.inst;
        psp[i].pszTemplate = MAKEINTRESOURCEW(kTemplates[i]);
        psp[i].pfnDlgProc = page_proc;
        psp[i].lParam = i;
        psp[i].pszHeaderTitle = titles[i].c_str();
    }
    PROPSHEETHEADERW h = {};
    h.dwSize = sizeof h;
    h.dwFlags = PSH_WIZARD | PSH_AEROWIZARD | PSH_PROPSHEETPAGE | PSH_USECALLBACK | PSH_USEICONID;
    h.hInstance = app.inst;
    h.pszIcon = MAKEINTRESOURCEW(IDI_FUNEOS);
    h.pszCaption = kCaption;
    h.nPages = kPages;
    h.nStartPage = app.shot == Page::Count ? 0 : (UINT)app.shot;
    h.ppsp = psp;
    h.pfnCallback = sheet_proc;
    HANDLE outdated = app.sink ? outdated_start() : nullptr;
    INT_PTR rc = app.sink ? PropertySheetW(&h) : -1;
    list_end();
    for (HANDLE t : {app.worker, app.driver})
        if (t) {
            WaitForSingleObject(t, INFINITE);
            CloseHandle(t);
        }
    if (app.sink)
        DestroyWindow(app.sink);
    CloseHandle(app.answered);
    CloseHandle(app.report_ev);
    CloseHandle(app.list_ev);
    DeleteCriticalSection(&app.lock);
    if (SUCCEEDED(co))
        CoUninitialize();
    g = nullptr;
    int code = rc < 0 ? 1 : app.shot_rc;
    if (outdated && WaitForSingleObject(outdated, kLeaveMs) == WAIT_TIMEOUT)
        ExitProcess((UINT)code);
    if (outdated)
        CloseHandle(outdated);
    return code;
}

}
