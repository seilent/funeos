#include <algorithm>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <functional>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#include "../board/board.h"
#include "../lib/instwords.h"
#include "../lib/util.h"
#include "../sys/a105update.h"
#include "../sys/abdata.h"
#include "../sys/avb.h"
#include "../sys/bootscreen.h"

namespace {

volatile sig_atomic_t g_stop = 0;

int usage()
{
    fprintf(stderr, "usage: funeos-abrefill [--misc DEV] [show|next|reset|unbootable|recovery|bootloader|clear|result|"
                    "early|entry|install-exit]\n"
                    "       funeos-abrefill [--misc DEV] arm [--player-off] [--older] [--version V] "
                    "update|reflash FILE\n"
                    "       funeos-abrefill [--misc DEV] crash [package] [adb]\n"
                    "       funeos-abrefill md5 NAME [BYTES] | md5 disk OFFSET BYTES\n"
                    "       funeos-abrefill dump NAME MD5FILE | dump disk OFFSET BYTES MD5FILE\n"
                    "       funeos-abrefill setro NAME | stock-copy | setup-gpt NAME MD5FILE\n"
                    "       funeos-abrefill bootscreen show | bootscreen fune | bootscreen stock\n"
                    "       funeos-abrefill avbcheck | avbcheck [--model ID] [--table FILE] VBMETA VENDOR DTBO\n"
                    "       funeos-abrefill avbcheck relock PART...\n"
                    "       funeos-abrefill avbcheck relock [--model ID] [--table FILE] VBMETA PART=FILE...\n");
    return 64;
}

std::string file_text(const std::string& path)
{
    std::vector<uint8_t> b;
    return fd::read_file(path, b, 1 << 20) ? std::string(b.begin(), b.end()) : std::string();
}

bool count(const char* s, uint64_t& out)
{
    char* end = nullptr;
    if (!*s || strspn(s, "0123456789") != strlen(s))
        return false;
    out = strtoull(s, &end, 10);
    return *end == 0;
}

void catch_stop(int sig)
{
    struct sigaction sa {};
    sa.sa_handler = [](int) { g_stop = 1; };
    sigemptyset(&sa.sa_mask);
    sigaction(sig, &sa, nullptr);
}

fd::StockCopyIo stock_io()
{
    fd::StockCopyIo c;
    c.cmdline = fd::read_text("/proc/cmdline");
    c.ab_conf = fd::read_text(fd::kAbConfig);
    c.table = file_text(fd::kStockTable);
    c.build_prop = file_text("/vendor/build.prop");
    c.model = file_text(fd::kUpdModel);
    return c;
}

std::string model_rows(const std::string& model, const std::string& table, fd::StockRows& rows)
{
    if (!model.empty() && !fd::stock_rows(file_text(table), model, rows))
        return "no stock rows for " + model + " in " + table;
    if (!model.empty() && rows.vbmeta_bytes != fd::kAvbHead)
        return "no relock vbmeta row of " + std::to_string(fd::kAvbHead) + " bytes for " + model + " in " + table;
    return "";
}

int stock_copy()
{
    catch_stop(SIGTERM);
    fd::StockCopyIo c = stock_io();
    c.mounts = fd::read_text("/proc/mounts");
    c.stop = &g_stop;
    c.say = [](const std::string& line) {
        printf("%s\n", line.c_str());
        fflush(stdout);
    };
    return fd::stock_copy(c);
}

int relock(int n, char** a)
{
    catch_stop(SIGTERM);
    catch_stop(SIGHUP);
    catch_stop(SIGINT);
    catch_stop(SIGQUIT);
    signal(SIGPIPE, SIG_IGN);
    auto say = [](const std::string& line) {
        if (printf("%s\n", line.c_str()) < 0 || fflush(stdout) != 0)
            g_stop = 1;
    };
    say(std::string(fd::instwords::kAvbForm) + "1");
    std::string model, table = fd::kStockTable, vbmeta, why;
    int i = 0;
    for (; i + 1 < n; i += 2) {
        if (strcmp(a[i], "--model") == 0)
            model = a[i + 1];
        else if (strcmp(a[i], "--table") == 0)
            table = a[i + 1];
        else
            break;
    }
    bool files = false;
    for (int k = i; k < n; k++)
        files = files || strchr(a[k], '=');
    if (files && !strchr(a[i], '='))
        vbmeta = a[i++];
    else if (files)
        why = "no VBMETA before PART=FILE";
    else if (i > 0)
        why = "--model and --table need VBMETA PART=FILE";
    std::vector<std::string> parts, paths;
    for (int k = i; k < n && why.empty(); k++) {
        const char* eq = strchr(a[k], '=');
        std::string part = eq ? std::string(a[k], (size_t)(eq - a[k])) : a[k];
        if (files && !eq)
            why = part + " beside PART=FILE";
        else if (part != "boot" && part != "dtbo" && part != "vendor" && part != "system")
            why = part + " is not boot, dtbo, vendor or system";
        else if (std::find(parts.begin(), parts.end(), part) != parts.end())
            why = part + " twice";
        parts.push_back(part);
        if (eq)
            paths.push_back(eq + 1);
    }
    if (why.empty() && parts.empty())
        why = "no PART";
    if (!why.empty()) {
        say("avb usage " + why);
        return usage();
    }
    fd::AvbRelock r;
    if (!files) {
        r = fd::relock_unit(stock_io(), parts);
    } else {
        fd::StockRows rows;
        r.why = model_rows(model, table, rows);
        r.parts = parts;
        r.paths = paths;
        r.vbmeta = vbmeta;
        r.vbmeta_md5 = rows.vbmeta_md5;
        r.model = model;
        r.kernel = geteuid() == 0;
        r.io.direct = 0;
    }
    return fd::avb_relock(r, say, &g_stop);
}

int avbcheck(int n, char** a)
{
    fd::StockCopyIo c;
    fd::AvbParts p;
    if (n > 0 && strcmp(a[0], "relock") == 0)
        return relock(n - 1, a + 1);
    if (n == 0) {
        p = fd::stock_avb(stock_io());
    } else {
        std::string model, table = fd::kStockTable;
        int i = 0;
        for (; i + 3 < n; i += 2) {
            if (strcmp(a[i], "--model") == 0)
                model = a[i + 1];
            else if (strcmp(a[i], "--table") == 0)
                table = a[i + 1];
            else
                return usage();
        }
        if (i + 3 != n)
            return usage();
        fd::StockRows rows;
        std::string why = model_rows(model, table, rows);
        if (!why.empty()) {
            p.vendor = p.dtbo = why;
        } else {
            c.io.direct = 0;
            p = fd::avb_check(a[i], rows.vbmeta_md5, a[i + 1], a[i + 2], c.io);
        }
        p.model = model;
    }
    if (!p.model.empty())
        printf("%s\n", fd::instwords::avb_model(p.model, p.slot.empty() ? "none" : p.slot).c_str());
    else if (n > 0)
        printf("%s\n", fd::instwords::kAvbNoAnchor);
    printf("%s%s\navb dtbo %s\n", fd::instwords::kAvbVendor, p.vendor.c_str(), p.dtbo.c_str());
    return p.vendor == fd::instwords::kAvbOk ? 0 : 1;
}

int bootscreen(int n, char** a)
{
    int rc = n == 1 ? fd::screen_verb(a[0]) : -1;
    return rc < 0 ? usage() : rc;
}

int disk_verb(const std::string& op, int n, char** a)
{
    if (op == "bootscreen")
        return bootscreen(n, a);
    if (op == "stock-copy")
        return n == 0 ? stock_copy() : usage();
    if (op == "avbcheck")
        return avbcheck(n, a);
    bool disk = n > 0 && strcmp(a[0], "disk") == 0;
    if (op == "setro" ? n != 1 || disk
                      : op == "md5" ? (disk ? n != 3 : n != 1 && n != 2) : (disk ? n != 4 : n != 2))
        return usage();
    std::string name = disk ? "mmcblk2" : a[0];
    if (!disk && name == "mmcblk2")
        return usage();
    std::string path = fd::block_path(name);
    if (path.empty()) {
        fprintf(stderr, "funeos-abrefill: no single %s on mmcblk2\n", name.c_str());
        return 1;
    }
    if (op == "setro") {
        int f = open(path.c_str(), O_RDONLY | O_CLOEXEC);
        if (f < 0 || fd::part_ro(f, 1) != 0) {
            perror(("funeos-abrefill: setro " + path).c_str());
            if (f >= 0)
                close(f);
            return 1;
        }
        close(f);
        return 0;
    }
    uint64_t size = 0, at = 0, bytes = 0;
    if (!fd::block_size(path, size)) {
        fprintf(stderr, "funeos-abrefill: %s has no size\n", path.c_str());
        return 1;
    }
    bool given = disk || (op == "md5" && n == 2);
    if ((disk && !count(a[1], at)) || (given && !count(a[disk ? 2 : 1], bytes)))
        return usage();
    if (!given)
        bytes = size;
    if (at % 512 || at > size || bytes > size - at) {
        fprintf(stderr, "funeos-abrefill: %llu bytes at %llu, %s holds %llu\n", (unsigned long long)bytes,
                (unsigned long long)at, path.c_str(), (unsigned long long)size);
        return 1;
    }
    std::string hex;
    fd::AbError e = op == "dump" ? fd::block_dump(path, at, bytes, 1, a[n - 1]) : fd::block_md5(path, at, bytes, hex);
    if (e != fd::AbError::Ok) {
        fprintf(stderr, "funeos-abrefill: %s %s failed\n", op.c_str(), path.c_str());
        return 1;
    }
    if (op == "md5")
        printf("%s %llu\n", hex.c_str(), (unsigned long long)bytes);
    return 0;
}

std::string run_dir()
{
    const char* run = getenv("FUNEOS_RUN_DIR");
    return run && *run ? run : "/tmp/funeos";
}

int setup_gpt(const char* name, const char* sums)
{
    if (fd::upd_setup_gpt(fd::upd_env(), name, run_dir() + "/mnt-gpt", 1, sums) == fd::AbError::Ok)
        return 0;
    fprintf(stderr, "funeos-abrefill: setup-gpt %s failed\n", name);
    return 1;
}

int fail(const char* what, fd::AbError e)
{
    fprintf(stderr, "%s%s: %s\n", fd::instwords::kRefill, what, fd::ab_error_name(e));
    return 1;
}

constexpr uint32_t kForeignPinSeq = 5002000;

std::string player_off(uint32_t image, uint32_t target)
{
    return target != image && target >= kForeignPinSeq ? std::string() : fd::upd_player_off("funeos-abrefill");
}

void show_sector(const uint8_t* s)
{
    using namespace fd::instwords;
    std::string w = fd::bcb_result(s);
    printf("%s%s\n", kResult, w.empty() ? kNone : w.c_str());
    fd::UpdRecord r;
    fd::RecRead rd = fd::rec_decode(s, r);
    if (rd == fd::RecRead::None) {
        printf(fd::rec_magic(s) ? "record bad crc\n" : "record none\n");
        return;
    }
    if (rd == fd::RecRead::Unknown) {
        printf("record version %u, not known\n", r.version);
        return;
    }
    char sha[65];
    for (int i = 0; i < 32; i++)
        snprintf(sha + 2 * i, 3, "%02x", r.file_sha[i]);
    printf("%s%u %s %s stage %s count %u %s %c source%s%s%s seq %llu floor %llu file %s size %llu %s %s\n", kRecord,
           r.version,
           r.kind == fd::RecKind::Update    ? kUpdate
           : r.kind == fd::RecKind::Reflash ? kReflash
                                            : kInstall,
           r.state == fd::RecState::Armed ? kArmed : kWriting, fd::rec_stage_name(r.stage), r.count, kTarget,
           'a' + r.target,
           r.source & fd::kRecData ? " data" : "", r.source & fd::kRecCard ? " card" : "",
           r.source & fd::kRecOlder ? " older" : "", (unsigned long long)r.seq,
           (unsigned long long)r.floor, r.file.c_str(), (unsigned long long)r.file_size, kSha, sha);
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
    if (i < argc)
        op = argv[i++];
    bool update = fd::board::kUpdateKind == fd::board::UpdateKind::A105Ab;
    if (update && misc.empty() &&
        (op == "md5" || op == "dump" || op == "setro" || op == "stock-copy" || op == "avbcheck" ||
         op == "bootscreen"))
        return disk_verb(op, argc - i, argv + i);
    if (update && op == "setup-gpt")
        return i + 2 == argc ? setup_gpt(argv[i], argv[i + 1]) : usage();
    bool off = op == "arm" && i < argc && strcmp(argv[i], "--player-off") == 0;
    i += off;
    bool older = op == "arm" && i < argc && strcmp(argv[i], "--older") == 0;
    i += older;
    std::string version;
    if (op == "arm" && i + 1 < argc && strcmp(argv[i], "--version") == 0) {
        version = argv[i + 1];
        i += 2;
    }
    bool pkg = op == "crash" && i < argc && strcmp(argv[i], "package") == 0;
    bool adb = op == "crash" && i + pkg + 1 == argc && strcmp(argv[i + pkg], "adb") == 0;
    if (op == "arm" ? !update || i + 2 != argc : i + pkg + adb != argc)
        return usage();
    if (op != "refill" && op != "show" && op != "next" && op != "reset" && op != "unbootable" && op != "recovery" &&
        op != "bootloader" && op != "clear" && op != "result" &&
        !(update && (op == "arm" || op == "early" || op == "entry" || op == "install-exit" || op == "crash")))
        return usage();
    fd::AbConfig cfg;
    bool have_cfg = fd::ab_config(fd::read_text(fd::kAbConfig), fd::read_text("/proc/cmdline"), cfg);
    if (misc.empty())
        misc = fd::misc_device();
    if constexpr (fd::board::kUpdateKind == fd::board::UpdateKind::A105Ab) {
        if (op == "entry") {
            uint8_t sector[fd::kMiscSector];
            bool ok = !misc.empty() && fd::sector_read(misc, sector) == fd::AbError::Ok;
            printf("%s\n", ok ? fd::rec_entry(sector) : "unknown");
            return 0;
        }
    }
    if (misc.empty()) {
        fprintf(stderr, "funeos-abrefill: no single misc partition on mmcblk2\n");
        return 1;
    }
    if constexpr (fd::board::kUpdateKind == fd::board::UpdateKind::A105Ab) {
        if (op == "arm" || op == "early" || op == "install-exit" || op == "crash") {
            fd::UpdEnv env = fd::upd_env();
            env.misc = misc;
            if (op == "crash") {
                std::string why;
                fd::BcbCrash c = pkg ? (adb ? fd::BcbCrash::PackageAdb : fd::BcbCrash::Package)
                                     : (adb ? fd::BcbCrash::CrashAdb : fd::BcbCrash::Crash);
                fd::UpdCrash x = fd::upd_crash(env, c, why);
                if (x == fd::UpdCrash::Done) {
                    printf("funeos-abrefill: %s entry written%s\n", pkg ? "package" : "crash", adb ? ", adb" : "");
                    return 0;
                }
                fprintf(stderr, "funeos-abrefill: crash refused: %s\n", why.c_str());
                return fd::upd_crash_rc(x);
            }
            if (op == "install-exit") {
                std::string why;
                fd::UpdExit x = fd::upd_install_exit(env, why);
                if (x == fd::UpdExit::Done) {
                    printf("funeos-abrefill: install record cleared, funeos slot unbootable\n");
                    return 0;
                }
                fprintf(stderr, "funeos-abrefill: install-exit: %s\n", why.c_str());
                return fd::upd_exit_rc(x);
            }
            if (op == "arm") {
                std::string kind = argv[i];
                if ((kind != "update" && kind != "reflash") || (older && kind != "update"))
                    return usage();
                std::function<std::string(uint32_t)> before;
                if (off)
                    before = [&env](uint32_t seq) { return player_off(env.own_seq, seq); };
                env.version = version;
                std::string why = fd::upd_arm(env, kind == "update" ? fd::RecKind::Update : fd::RecKind::Reflash,
                                              argv[i + 1], before, nullptr, older);
                if (!why.empty()) {
                    fprintf(stderr, "%s%s\n", fd::instwords::refill_refused().c_str(), why.c_str());
                    return 1;
                }
                printf("funeos-abrefill: armed %s %s\n", kind.c_str(), argv[i + 1]);
                return 0;
            }
            std::string word, why;
            fd::Early e = fd::upd_early(env, word, why);
            if (!why.empty())
                printf("funeos-abrefill: early: %s\n", why.c_str());
            std::string dir = run_dir();
            if (!word.empty() && !fd::write_atomic(dir + "/funeos.update", word.data(), word.size()))
                fprintf(stderr, "funeos-abrefill: %s/funeos.update not written\n", dir.c_str());
            return fd::upd_early_rc(e);
        }
    }
    if (op == "next") {
        uint8_t raw[fd::kAbSize];
        fd::AbError e = fd::ab_read(misc, raw);
        if (e != fd::AbError::Ok)
            return fail("a/b data", e);
        bool stock = !have_cfg || fd::ab_stock_next(cfg, raw);
        printf("next %s\n", stock ? "stock" : "funeos");
        return stock ? 3 : 0;
    }
    if (op == "show" || op == "result") {
        uint8_t sector[fd::kMiscSector];
        fd::AbError e = fd::sector_read(misc, sector);
        if (e != fd::AbError::Ok)
            return fail("bcb", e);
        if (op == "result") {
            std::string w = fd::bcb_result(sector);
            if (!w.empty())
                printf("%s\n", w.c_str());
            return 0;
        }
        auto sector_lines = [&] {
            std::string bcb((const char*)sector, strnlen((const char*)sector, fd::kBcbCommandSize));
            for (char& c : bcb)
                if (c < 0x20 || c > 0x7e)
                    c = '.';
            printf("%s%s\n", fd::instwords::kBcb, bcb.c_str());
            show_sector(sector);
        };
        uint8_t raw[fd::kAbSize];
        e = fd::ab_read(misc, raw);
        if (e != fd::AbError::Ok) {
            sector_lines();
            fflush(stdout);
            return fail(fd::instwords::kAbData, e);
        }
        for (int s = 0; s < 2; s++) {
            fd::AbSlot a = fd::ab_slot(raw, s);
            const char* role = !have_cfg                         ? "unknown"
                               : s == cfg.own                        ? fd::instwords::kOwn
                               : cfg.other == fd::SlotRole::Funeos ? "funeos"
                                                                     : "stock";
            printf("%s%c %s priority %u%s%u successful %u verified %u\n", fd::instwords::kSlot, 'a' + s, role,
                   a.priority, fd::instwords::kTries, a.tries, a.successful, a.verified);
        }
        sector_lines();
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
    if (update && edit == fd::AbEdit::Unbootable) {
        uint8_t raw[fd::kAbSize];
        fd::AbError r = fd::ab_read(misc, raw);
        if (r != fd::AbError::Ok)
            return fail(fd::instwords::kAbData, r);
        if (!fd::stock_bootable(raw, 1 - cfg.own)) {
            fprintf(stderr, "funeos-abrefill: unbootable refused, the other slot is not bootable\n");
            return 1;
        }
    }
    fd::AbError e = fd::ab_write(misc, cfg.own, edit);
    return e == fd::AbError::Ok ? 0 : fail(fd::instwords::kAbData, e);
}
