#include <cstdio>
#include <cstring>
#include <string>

#include "../sys/abdata.h"

namespace {

int usage()
{
    fprintf(stderr, "usage: funeos-abrefill [--misc DEV] [show|reset|unbootable|recovery|bootloader|clear]\n");
    return 64;
}

int fail(const char* what, fd::AbError e)
{
    fprintf(stderr, "funeos-abrefill: %s: %s\n", what, fd::ab_error_name(e));
    return 1;
}

}

int main(int argc, char** argv)
{
    std::string misc, op = "refill";
    int i = 1;
    if (i + 1 < argc && strcmp(argv[i], "--misc") == 0) {
        misc = argv[i + 1];
        i += 2;
    }
    if (i + 1 == argc)
        op = argv[i++];
    if (i != argc)
        return usage();
    if (op != "refill" && op != "show" && op != "reset" && op != "unbootable" && op != "recovery" &&
        op != "bootloader" && op != "clear")
        return usage();
    fd::AbConfig cfg;
    bool have_cfg = fd::ab_config(fd::read_text(fd::kAbConfig), fd::read_text("/proc/cmdline"), cfg);
    if (misc.empty())
        misc = fd::misc_device();
    if (misc.empty()) {
        fprintf(stderr, "funeos-abrefill: no single misc partition on mmcblk2\n");
        return 1;
    }
    if (op == "show") {
        uint8_t raw[fd::kAbSize];
        fd::AbError e = fd::ab_read(misc, raw);
        if (e != fd::AbError::Ok)
            return fail("a/b data", e);
        for (int s = 0; s < 2; s++) {
            fd::AbSlot a = fd::ab_slot(raw, s);
            const char* role = !have_cfg                         ? "unknown"
                               : s == cfg.own                        ? "own"
                               : cfg.other == fd::SlotRole::Funeos ? "funeos"
                                                                     : "stock";
            printf("slot %c %s priority %u tries %u successful %u verified %u\n", 'a' + s, role, a.priority, a.tries,
                   a.successful, a.verified);
        }
        std::string bcb;
        e = fd::bcb_read(misc, bcb);
        if (e != fd::AbError::Ok)
            return fail("bcb", e);
        for (char& c : bcb)
            if (c < 0x20 || c > 0x7e)
                c = '.';
        printf("bcb %s\n", bcb.c_str());
        return 0;
    }
    if (op == "recovery" || op == "bootloader" || op == "clear") {
        fd::BcbCommand c = op == "recovery"     ? fd::BcbCommand::Recovery
                           : op == "bootloader" ? fd::BcbCommand::Bootloader
                                                : fd::BcbCommand::Clear;
        fd::AbError e = fd::bcb_write(misc, c);
        return e == fd::AbError::Ok ? 0 : fail("bcb", e);
    }
    fd::AbEdit edit = op == "refill"  ? fd::AbEdit::Refill
                      : op == "reset" ? fd::AbEdit::Reset
                                      : fd::AbEdit::Unbootable;
    if (!have_cfg) {
        fprintf(stderr, "funeos-abrefill: no own slot on the cmdline or no other slot role in %s\n", fd::kAbConfig);
        return 1;
    }
    fd::AbError e = fd::ab_write(misc, cfg.own, edit);
    return e == fd::AbError::Ok ? 0 : fail("a/b data", e);
}
