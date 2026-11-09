#include "recoveryrun.h"

#include <cstdio>

#include "../lib/util.h"

namespace fd {

void RecoveryRun::act(RecoveryPage::Act a, int64_t now)
{
    if (done_ || a == RecoveryPage::Act::None || a == RecoveryPage::Act::Blockie || a == RecoveryPage::Act::Wipe)
        return;
    if (a == RecoveryPage::Act::PowerOff) {
        done_ = "funeos.poweroff";
        return;
    }
    BootTarget t = a == RecoveryPage::Act::Funeos    ? BootTarget::Funeos
                   : a == RecoveryPage::Act::Android ? BootTarget::Android
                                                     : BootTarget::Fastboot;
    std::string why = write_(t);
    if (why.empty()) {
        page_.working("restarting");
        done_ = "funeos.reboot";
    } else {
        page_.toast(std::string(boot_target_name(t)) + " failed", why, now);
    }
}

bool RecoveryRun::finish(int64_t now)
{
    if (!done_ || page_.animating(now))
        return false;
    if (!write_atomic(run_ + "/" + done_, "", 0))
        fprintf(stderr, "funeos: recovery %s/%s not written\n", run_.c_str(), done_);
    return true;
}

}
