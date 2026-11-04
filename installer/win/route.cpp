#include "route.h"

#include "resource.h"

namespace fd::inst {

namespace {

bool restoring(const std::string& want) { return want == "r1" || want == "r2" || want == "r3"; }

bool flashed(const Journal& j) { return j.get("flash_F").rfind("done ", 0) == 0; }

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
        return "Unlock and install";
    case Page::Start:
        return "funeOS start and partition backup";
    case Page::Setup:
        return "Setup on the player";
    case Page::Finish:
        return "Finishing";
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
    if (j.flow_open() && j.flow() == "reinstall")
        return !j.has("to_fastboot") ? Page::Checks : flashed(j) ? Page::Finish : Page::Unlock;
    if (!j.has("preflight"))
        return Page::Connect;
    if (!j.has("choices"))
        return Page::Checks;
    if (!j.has("to_fastboot"))
        return Page::Files;
    if (!flashed(j))
        return Page::Unlock;
    if (!j.has("parts"))
        return Page::Start;
    return j.has("setup") ? Page::Finish : Page::Setup;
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
    case Gate::Setup:
    case Gate::SetupBattery:
        return Page::Setup;
    case Gate::Card:
        return Page::Finish;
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
    case Ask::NoInternal:
    case Ask::NoParts:
    case Ask::Unreadable:
        break;
    }
    return Page::Choices;
}

bool ask_on_page(Ask a) { return a == Ask::Erase || a == Ask::Restore || a == Ask::Relock; }

bool page_works(Page p)
{
    switch (p) {
    case Page::Release:
    case Page::Connect:
    case Page::Prepare:
    case Page::Checks:
    case Page::Files:
    case Page::Unlock:
    case Page::Start:
    case Page::Setup:
    case Page::Finish:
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

int gate_picture(Gate g)
{
    switch (g) {
    case Gate::Setup:
        return IDB_G_SETUP;
    case Gate::SetupBattery:
        return IDB_G_SETUP_BATTERY;
    case Gate::RecMenu:
        return IDB_G_RECMENU;
    case Gate::ToFastboot:
        return IDB_G_TO_FASTBOOT;
    case Gate::Card:
        return IDB_G_CARD;
    case Gate::RestoreUnit:
        return IDB_G_RESTORE_UNIT;
    case Gate::Charger:
        return IDB_G_CHARGER;
    default:
        break;
    }
    return 0;
}

}
