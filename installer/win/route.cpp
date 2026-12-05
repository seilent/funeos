#include "route.h"

#include "resource.h"

namespace fd::inst {

namespace {

bool restoring(const std::string& want) { return want == "r1" || want == "r2" || want == "r3"; }

bool flashed(const Journal& j) { return j.get("flash_F").rfind("done ", 0) == 0; }

bool copying(const Journal& j) { return j.get("choices").rfind("on ", 0) == 0 && !j.has("internal"); }

}

const char* page_title(Page p)
{
    switch (p) {
    case Page::Welcome:
        return "Welcome";
    case Page::Release:
        return "Release check";
    case Page::Connect:
        return "Connect";
    case Page::Prepare:
        return "Prepare the player";
    case Page::Checks:
        return "Checks";
    case Page::Choices:
        return "Backup choices";
    case Page::Erase:
        return "Erase confirm";
    case Page::Files:
        return "Backing up files";
    case Page::Unlock:
        return "Unlock and write funeOS";
    case Page::Recovery:
        return "Checking and backing up partitions";
    case Page::Handoff:
        return "Finish on the player";
    case Page::Done:
        return "Done";
    case Page::Restore:
    case Page::Restoring:
    case Page::Confirm:
        return "Restore";
    case Page::Stop:
    case Page::Count:
        break;
    }
    return "Stop";
}

Page phase_page(const Journal& j, const std::string& want)
{
    if (restoring(want))
        return Page::Restoring;
    if (j.has("handed"))
        return Page::Handoff;
    if (j.flow_open() && j.flow() == "reinstall")
        return !j.has("to_fastboot") ? Page::Checks : flashed(j) ? Page::Recovery : Page::Unlock;
    if (!j.has("preflight"))
        return Page::Connect;
    if (!j.has("choices") || !j.has("card") || j.later("card_drop", "card"))
        return Page::Checks;
    if (!j.has("to_fastboot"))
        return copying(j) ? Page::Files : Page::Erase;
    return flashed(j) ? Page::Recovery : Page::Unlock;
}

Page gate_page(Gate g, const Journal& j, const std::string& want)
{
    if (restoring(want))
        return Page::Restoring;
    switch (g) {
    case Gate::Prepare:
    case Gate::Allow:
    case Gate::OemUnlock:
    case Gate::AndroidSetup:
        return Page::Prepare;
    case Gate::Battery:
    case Gate::Space:
        return Page::Checks;
    case Gate::CardFile:
        return j.has("recovery_seen") ? phase_page(j, want) : Page::Prepare;
    default:
        break;
    }
    return phase_page(j, want);
}

Page ask_page(Ask a)
{
    switch (a) {
    case Ask::Erase:
        return Page::Erase;
    case Ask::Restore:
    case Ask::Relock:
        return Page::Confirm;
    case Ask::Battery:
        return Page::Checks;
    case Ask::NoInternal:
    case Ask::NoParts:
    case Ask::Unreadable:
        break;
    }
    return Page::Choices;
}

bool ask_on_page(Ask a) { return a == Ask::Erase || a == Ask::Restore || a == Ask::Relock; }

const char* ask_words(Ask a)
{
    switch (a) {
    case Ask::Erase:
        return "Select Next to erase and go on, or Cancel to stop.";
    case Ask::NoInternal:
        return "Select OK to go on, or Cancel to choose again.";
    case Ask::NoParts:
        return "Select OK to go on without it, or Cancel to choose again.";
    case Ask::Unreadable:
        return "Select OK to go on, or Cancel to stop.";
    case Ask::Restore:
    case Ask::Relock:
    case Ask::Battery:
        break;
    }
    return "";
}

bool page_works(Page p)
{
    switch (p) {
    case Page::Release:
    case Page::Connect:
    case Page::Prepare:
    case Page::Checks:
    case Page::Files:
    case Page::Unlock:
    case Page::Recovery:
    case Page::Restoring:
        return true;
    default:
        break;
    }
    return false;
}

bool same_phase(Page a, Page b)
{
    auto early = [](Page p) { return p == Page::Connect || p == Page::Prepare || p == Page::Checks; };
    return a == b || (early(a) && early(b));
}

int page_picture(Page p, Gate g, unsigned dpi)
{
    bool big = dpi >= 192;
    switch (g) {
    case Gate::RecMenu:
        return big ? IDB_G_RECMENU_192 : IDB_G_RECMENU;
    case Gate::ToFastboot:
        return big ? IDB_G_TO_FASTBOOT_192 : IDB_G_TO_FASTBOOT;
    case Gate::RestoreUnit:
        return big ? IDB_G_RESTORE_UNIT_192 : IDB_G_RESTORE_UNIT;
    case Gate::None:
        return p != Page::Handoff ? 0 : big ? IDB_HANDOFF_192 : IDB_HANDOFF;
    default:
        break;
    }
    return 0;
}

Gate end_gate(const FlowResult& r) { return r.code == "handed" ? Gate::None : Gate::Wait; }

bool has_picture(Page p, Gate g) { return page_picture(p, g, 96) != 0; }

}
