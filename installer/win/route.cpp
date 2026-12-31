#include "route.h"

#include "resource.h"

namespace fd::inst {

namespace {

bool restoring(const std::string& want) { return want == "r1" || want == "r2" || want == "r3" || want == "ra"; }

bool flashed(const Journal& j) { return j.get("flash_F").rfind("done ", 0) == 0; }

bool copying(const Journal& j) { return j.get("choices").rfind("on ", 0) == 0 && !j.has("internal"); }

bool a30_run(const Journal& j, const std::string& want)
{
    return want == "a30-restore" || j.flow().rfind(kA30Prefix, 0) == 0;
}

bool a30_bound(const Journal& j) { return !j.kept("unit").empty(); }

Page a30_page(const Journal& j, const std::string& want)
{
    if (want == "a30-restore" || j.flow() == "a30-restore")
        return Page::Restoring;
    return a30_bound(j) ? Page::Writing : Page::Checks;
}

bool dx160_run(const Journal& j, const std::string& want)
{
    return want == "dx160-restore" || j.flow().rfind(kDX160Prefix, 0) == 0;
}

Page dx160_page(const Journal& j, const std::string& want)
{
    if (want == "dx160-restore" || j.flow() == "dx160-restore")
        return Page::Restoring;
    return copying(j) ? Page::Files : j.has("to_loader") ? Page::Writing : Page::Checks;
}

bool m500_run(const Journal& j, const std::string& want)
{
    return want == "m500-restore" || j.flow().rfind(kM500Prefix, 0) == 0;
}

Page m500_page(const Journal& j, const std::string& want)
{
    if (want == "m500-restore" || j.flow() == "m500-restore")
        return Page::Restoring;
    if (copying(j))
        return Page::Files;
    return j.has("to_fastboot") ? Page::Writing : Page::Checks;
}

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
        return "Confirm the erase";
    case Page::Files:
        return "Backing up files";
    case Page::Unlock:
        return "Write funeOS";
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
    case Page::Download:
        return "Download mode";
    case Page::Writing:
        return "Backing up and writing";
    case Page::Player:
    case Page::Unit:
        return "Which player?";
    case Page::Version:
        return "Version";
    case Page::Stop:
    case Page::Count:
        break;
    }
    return "Stopped";
}

Page phase_page(const Journal& j, const std::string& want)
{
    if (restoring(want))
        return Page::Restoring;
    if (want == "logs")
        return Page::Connect;
    if (a30_run(j, want))
        return a30_page(j, want);
    if (dx160_run(j, want))
        return dx160_page(j, want);
    if (m500_run(j, want))
        return m500_page(j, want);
    if (j.has("handed"))
        return Page::Handoff;
    if (j.flow_open() && j.flow() == "update")
        return j.later("arm", "arm_refused") ? Page::Unlock : Page::Checks;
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
    bool entry =
        g == Gate::A30Entry || g == Gate::Driver || g == Gate::Udev || g == Gate::Busy || g == Gate::OtherBoard;
    if (want == "logs")
        return entry ? Page::Download : g == Gate::Allow ? Page::Prepare : Page::Connect;
    if (a30_run(j, want))
        return entry && !a30_bound(j) ? Page::Download : a30_page(j, want);
    if (dx160_run(j, want))
        return g == Gate::Allow ? Page::Prepare : dx160_page(j, want);
    if (m500_run(j, want))
        return g == Gate::Allow ? Page::Prepare : m500_page(j, want);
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
    case Ask::EraseFirst:
        return Page::Erase;
    case Ask::Restore:
    case Ask::Relock:
        return Page::Confirm;
    case Ask::Battery:
    case Ask::Finish:
    case Ask::Unit:
    case Ask::LastUnit:
    case Ask::OwnSet:
    case Ask::Again:
        return Page::Checks;
    case Ask::NoInternal:
    case Ask::NoParts:
    case Ask::Unreadable:
        break;
    }
    return Page::Choices;
}

Page answer_page(Ask a, const Journal& j, const std::string& want)
{
    if (a == Ask::EraseFirst)
        return a30_bound(j) ? Page::Writing : Page::Download;
    if (a == Ask::Erase)
        return dx160_run(j, want) || m500_run(j, want) ? Page::Writing : Page::Unlock;
    return a == Ask::Restore || a == Ask::Relock ? Page::Restoring : Page::Count;
}

bool ask_on_page(Ask a)
{
    return a == Ask::Erase || a == Ask::EraseFirst || a == Ask::Restore || a == Ask::Relock;
}

const char* ask_words(Ask a)
{
    switch (a) {
    case Ask::Erase:
        return "Select Next to erase and go on, or Cancel to stop.";
    case Ask::EraseFirst:
        return "Select Next to go on, or Cancel to stop.";
    case Ask::NoInternal:
        return "Select OK to go on, or Cancel to choose again.";
    case Ask::NoParts:
        return "Select OK to go on without it, or Cancel to choose again.";
    case Ask::Unreadable:
        return "Select OK to go on, or Cancel to stop.";
    case Ask::Battery:
        return "Select OK if it is, or Cancel to stop.";
    case Ask::Finish:
        return "Select OK to finish it, or Cancel to connect another player.";
    case Ask::Unit:
        return "Select OK if it is, or Cancel for the next one.";
    case Ask::LastUnit:
        return "Select OK if it is, or Cancel if it is none of them.";
    case Ask::Again:
        return "Select OK to install it again, or Cancel to stop.";
    case Ask::OwnSet:
    case Ask::Restore:
    case Ask::Relock:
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
    case Page::Download:
    case Page::Writing:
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
    case Gate::ToRecovery:
        return big ? IDB_G_TO_RECOVERY_192 : IDB_G_TO_RECOVERY;
    case Gate::UsbDebug:
        return big ? IDB_G_USB_DEBUG_192 : IDB_G_USB_DEBUG;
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
