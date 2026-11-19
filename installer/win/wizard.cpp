#include "wizard.h"

#include <windows.h>
#include <commctrl.h>
#include <prsht.h>
#include <shlobj.h>
#include <shobjidl.h>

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

namespace fd::inst {

namespace {

constexpr UINT kEventMsg = WM_APP + 1;
constexpr int kPages = (int)Page::Count;
const wchar_t* const kCaption = L"funeOS installer";
const char* const kIntro = "Installs funeOS on a Sony NW-A105, or puts Android back on it.";
const char* const kStopsAfter = "Stops after this step.";
const char* const kNoWorker = "The installer could not start.";
const char* const kDriverWait = "Waiting for the driver install to end.";
const char* const kFolderLine = "Backup folder: ";
const char* const kReportLine = "Report: ";

const int kTemplates[kPages] = {IDD_WELCOME, IDD_RELEASE,   IDD_CONNECT, IDD_PREPARE,  IDD_CHECKS,  IDD_CHOICES,
                                IDD_ERASE,   IDD_FILES,     IDD_UNLOCK,  IDD_RECOVERY, IDD_HANDOFF, IDD_DONE,
                                IDD_RESTORE, IDD_RESTORING, IDD_CONFIRM, IDD_STOP};

enum class Ev { Show, Note, Ask, Choose, End, Report, Driver };

struct Event {
    Ev kind = Ev::Show;
    Page page = Page::Connect;
    Gate gate = Gate::None;
    Ask ask = Ask::Erase;
    std::string text, extra;
    std::vector<std::string> notes;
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
    PageState state[kPages];
    Page shown = Page::Welcome, target = Page::Welcome;
    std::vector<Page> trail;
    bool back = false, waiting = false, answer = false, driver_busy = false, quit = false;
    std::string mode = "install", folder;
    HANDLE worker = nullptr, driver = nullptr, answered = nullptr, report_ev = nullptr;
    Choices choice;
    volatile LONG cancel = 0, report = 0;
    CRITICAL_SECTION lock;
    std::vector<std::string> driver_log;
    DriverDev driver_dev;
    Journal last_journal;
    ReportIn last;
    bool have_last = false;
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
    return mode == "android" ? "r1" : mode == "fastboot" ? "r2" : mode == "locked" ? "r3" : "install";
}

ReportIn report_in(const Flow& f, const Log& log, const std::string& outcome)
{
    return run_report(f, log, g->args.data, g->args.version, outcome);
}

class WizardUi : public Ui {
public:
    WizardUi(const std::string& want, Log& log) : want_(want), log_(log) {}

    void attach(const Flow* f) { flow_ = f; }

    void gate(Gate gt, const std::string& text) override
    {
        Event* e = new Event;
        e->gate = gt == Gate::Driver && !driver_ok_ ? Gate::Wait : gt;
        e->page = gate_page(gt, journal(), want_);
        e->text = text;
        post(e);
    }

    void say(const std::string& line) override
    {
        Event* e = new Event;
        e->kind = Ev::Note;
        e->page = phase_page(journal(), want_);
        e->text = line;
        post(e);
    }

    bool ask(Ask a, const std::string& text) override
    {
        Event* e = new Event;
        e->kind = Ev::Ask;
        e->ask = a;
        e->page = ask_page(a);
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

    bool cancelled() override
    {
        service();
        return g->cancel != 0;
    }

    void driver(const UsbDevice& d) override
    {
        DriverDev dev;
        driver_ok_ = driver_dev(d, dev);
        EnterCriticalSection(&g->lock);
        g->driver_dev = driver_ok_ ? dev : DriverDev();
        LeaveCriticalSection(&g->lock);
    }

    void tick() override { service(); }

private:
    const Journal& journal() const { return flow_ ? flow_->journal() : empty_; }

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
        if (!flow_ || !InterlockedExchange(&g->report, 0))
            return;
        Event* e = new Event;
        e->kind = Ev::Report;
        e->text = write_report(report_in(*flow_, log_, "report"), e->extra);
        post(e);
    }

    std::string want_;
    Log& log_;
    const Flow* flow_ = nullptr;
    Journal empty_;
    bool driver_ok_ = true;
};

DWORD WINAPI work(void*)
{
    Clock& clock = system_clock();
    Log log(clock);
    log.open(log_path(g->args.data, clock.unix_s(), ""));
    log.line("funeos-install " + g->args.version + " on " + os_text());
    bool install = g->mode == "install";
    WizardUi ui(want_of(g->mode), log);
    Event* end = new Event;
    end->kind = Ev::End;
    RunEnv env;
    std::string why = run_start(g->args.data, g->args.release_dir, install, env);
    if (!why.empty()) {
        log.line("error: " + why);
        end->result = {Outcome::Failed, "start", why, "Nothing on the player was changed."};
        post(end);
        return 0;
    }
    if (install) {
        Event* e = new Event;
        e->page = Page::Release;
        e->text = release_line(env.release);
        post(e);
    }
    for (const std::string& w : env.warnings)
        ui.say(w);
    FlowIo io{*env.usb, clock, log, env.key, *env.stock, ui};
    io.release = install ? &env.release : nullptr;
    io.data = g->args.data;
    io.folder = !g->folder.empty() ? g->folder : g->args.folder;
    io.gpt_file = g->args.gpt;
    io.version = g->args.version;
    Flow f(io);
    ui.attach(&f);
    FlowResult r = install ? f.install() : f.restore(g->mode);
    env.awake.stop();
    ReportIn in = report_in(f, log, std::string(outcome_name(r.outcome)) + " " + r.code);
    end->result = r;
    end->extra = f.folder();
    if (r.outcome != Outcome::Done)
        end->text = write_report(in, why);
    g->last_journal = f.journal();
    g->last = in;
    g->last.journal = &g->last_journal;
    g->have_last = true;
    post(end);
    return 0;
}

DWORD WINAPI driver_work(void*)
{
    std::string log, why;
    EnterCriticalSection(&g->lock);
    DriverDev dev = g->driver_dev;
    LeaveCriticalSection(&g->lock);
    drivers_elevate(g->sheet, g->args.data, dev, log, why);
    EnterCriticalSection(&g->lock);
    for (const std::string& l : lines_of(log))
        g->driver_log.push_back(l);
    LeaveCriticalSection(&g->lock);
    Event* e = new Event;
    e->kind = Ev::Driver;
    e->text = why;
    post(e);
    return 0;
}

void set_text(HWND h, int id, const std::string& s) { SetDlgItemTextW(h, id, wide(s).c_str()); }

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
    set_text(h, IDC_TEXT, s.text);
    set_text(h, IDC_STATUS, g->worker && g->cancel     ? kStopsAfter
                            : g->quit && g->driver_busy ? kDriverWait
                                                        : s.status.c_str());
    HWND d = GetDlgItem(h, IDC_DRIVER);
    if (d) {
        ShowWindow(d, s.gate == Gate::Driver ? SW_SHOW : SW_HIDE);
        EnableWindow(d, !g->driver_busy);
    }
    HWND pic = GetDlgItem(h, IDC_PICTURE);
    if (pic) {
        int id = gate_picture(s.gate);
        HANDLE b = id ? LoadImageW(g->inst, MAKEINTRESOURCEW(id), IMAGE_BITMAP, 0, 0, LR_CREATEDIBSECTION) : nullptr;
        HANDLE old = (HANDLE)SendMessageW(pic, STM_SETIMAGE, IMAGE_BITMAP, (LPARAM)b);
        if (old)
            DeleteObject(old);
        if (b && (HANDLE)SendMessageW(pic, STM_GETIMAGE, IMAGE_BITMAP, 0) != b)
            DeleteObject(b);
    }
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
    else if (p == Page::Restore)
        f = PSWIZB_BACK | PSWIZB_NEXT;
    else
        f = (g->target != p ? PSWIZB_NEXT : 0) | (back_to(p) != Page::Count ? PSWIZB_BACK : 0);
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
    InterlockedExchange(&g->cancel, 0);
    InterlockedExchange(&g->report, 0);
    g->waiting = false;
    g->quit = false;
    EnterCriticalSection(&g->lock);
    g->driver_dev = DriverDev();
    LeaveCriticalSection(&g->lock);
    g->worker = CreateThread(nullptr, 0, work, nullptr, 0, nullptr);
    if (g->worker)
        return;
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
    st(g->shown).status = path.empty() ? why : kReportLine + path;
    apply(g->shown);
}

void save_report()
{
    if (g->worker) {
        InterlockedExchange(&g->report, 1);
        SetEvent(g->report_ev);
        return;
    }
    ReportIn in;
    Journal j;
    std::string why;
    std::vector<std::string> damaged;
    if (g->have_last) {
        in = g->last;
    } else {
        std::string serial = newest_unit(g->args.data, &damaged);
        in.reads = damaged;
        if (!serial.empty())
            j.open(path_join(unit_dir(g->args.data, serial), kJournalFile), why);
        in.version = g->args.version;
        in.serial = serial;
        in.folder = !g->folder.empty() ? g->folder : !g->args.folder.empty() ? g->args.folder : j.folder();
        in.data = g->args.data;
        in.journal = serial.empty() ? nullptr : &j;
        in.log = unit_log(g->args.data, serial, kRunReportLines);
    }
    in.outcome = "report";
    in.at = system_clock().unix_s();
    why.clear();
    std::string path = write_report(in, why);
    reported(path, why);
    for (const std::string& d : damaged)
        st(g->shown).status += " " + d;
    if (!damaged.empty())
        apply(g->shown);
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

void handle(const Event& e)
{
    switch (e.kind) {
    case Ev::Show:
        st(e.page).text = e.text;
        st(e.page).gate = e.gate;
        apply(e.page);
        navigate(e.page);
        break;
    case Ev::Note:
        st(e.page).status = e.text;
        apply(e.page);
        navigate(e.page);
        break;
    case Ev::Ask:
        g->waiting = true;
        if (g->cancel) {
            answer(false);
            break;
        }
        if (!ask_on_page(e.ask)) {
            answer(MessageBoxW(g->sheet, wide(e.text).c_str(), kCaption, MB_OKCANCEL | MB_ICONWARNING) == IDOK);
            break;
        }
        st(e.page).text = e.text;
        apply(e.page);
        navigate(e.page);
        break;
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
    case Ev::End: {
        if (g->worker) {
            WaitForSingleObject(g->worker, INFINITE);
            CloseHandle(g->worker);
        }
        g->worker = nullptr;
        g->waiting = false;
        const FlowResult& r = e.result;
        if (r.outcome == Outcome::Done && g->mode == "install" && !r.text.empty()) {
            st(Page::Handoff).text = r.text;
            st(Page::Handoff).status = r.state + "\n" + kFolderLine + e.extra;
            apply(Page::Handoff);
            navigate(Page::Handoff);
        } else if (r.outcome == Outcome::Done) {
            st(Page::Done).text = r.state;
            st(Page::Done).status = kFolderLine + e.extra;
            apply(Page::Done);
            navigate(Page::Done);
        } else {
            st(Page::Stop).text = r.text;
            st(Page::Stop).status = r.state + (e.text.empty() ? "" : "\n" + std::string(kReportLine) + e.text);
            apply(Page::Stop);
            navigate(Page::Stop);
        }
        if (InterlockedExchange(&g->report, 0))
            save_report();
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
        g->quit = false;
        if (!e.text.empty())
            st(g->target).status = e.text;
        apply(g->target);
        buttons(g->shown);
        break;
    }
}

LRESULT CALLBACK sink_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m != kEventMsg)
        return DefWindowProcW(h, m, w, l);
    std::unique_ptr<Event> e((Event*)l);
    handle(*e);
    return 0;
}

Page next_from(HWND h, Page p)
{
    switch (p) {
    case Page::Welcome:
        if (IsDlgButtonChecked(h, IDC_RESTORE) == BST_CHECKED)
            return Page::Restore;
        g->mode = "install";
        start();
        return Page::Release;
    case Page::Restore:
        g->mode = IsDlgButtonChecked(h, IDC_R3) == BST_CHECKED   ? "locked"
                  : IsDlgButtonChecked(h, IDC_R2) == BST_CHECKED ? "fastboot"
                                                                  : "android";
        start();
        return Page::Restoring;
    case Page::Choices:
        read_choices(h);
        answer(true);
        return Page::Files;
    case Page::Erase:
        answer(true);
        return Page::Unlock;
    case Page::Confirm:
        answer(true);
        return Page::Restoring;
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
    std::string dir;
    switch (id) {
    case IDC_DRIVER:
        if (g->driver_busy)
            break;
        g->driver = CreateThread(nullptr, 0, driver_work, nullptr, 0, nullptr);
        g->driver_busy = g->driver != nullptr;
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
            st(p).status = kFolderLine + dir;
            apply(p);
        }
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
        apply(p);
        buttons(p);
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
        Page to = p == Page::Restore ? Page::Welcome : back_to(p);
        g->back = to != Page::Count;
        r = to == Page::Count ? -1 : kTemplates[(int)to];
        return true;
    }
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
        CheckRadioButton(h, IDC_INSTALL, IDC_RESTORE, IDC_INSTALL);
    } else if (p == Page::Restore) {
        CheckRadioButton(h, IDC_R1, IDC_R3, IDC_R1);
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
        save_report();
        return TRUE;
    }
    LRESULT r = 0;
    if (!notify(h, p, n->code, r))
        return FALSE;
    SetWindowLongPtrW(h, DWLP_MSGRESULT, r);
    return TRUE;
}

}

int wizard_main(const WizardArgs& args)
{
    App app;
    app.args = args;
    app.inst = GetModuleHandleW(nullptr);
    g = &app;
    InitializeCriticalSection(&app.lock);
    app.answered = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    app.report_ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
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
    h.dwFlags = PSH_WIZARD | PSH_AEROWIZARD | PSH_PROPSHEETPAGE | PSH_USECALLBACK;
    h.hInstance = app.inst;
    h.pszCaption = kCaption;
    h.nPages = kPages;
    h.ppsp = psp;
    h.pfnCallback = sheet_proc;
    INT_PTR rc = app.sink ? PropertySheetW(&h) : -1;
    for (HANDLE t : {app.worker, app.driver})
        if (t) {
            WaitForSingleObject(t, INFINITE);
            CloseHandle(t);
        }
    if (app.sink)
        DestroyWindow(app.sink);
    CloseHandle(app.answered);
    CloseHandle(app.report_ev);
    DeleteCriticalSection(&app.lock);
    if (SUCCEEDED(co))
        CoUninitialize();
    g = nullptr;
    return rc < 0 ? 1 : 0;
}

}
