#include "state.h"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <map>
#include <sstream>
#include <sys/stat.h>
#include <sys/sysmacros.h>

namespace fd::rec {

namespace {

std::string trimmed(const std::string& s)
{
    size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

std::vector<std::string> lines_of(const std::string& s)
{
    std::vector<std::string> out;
    std::istringstream in(s);
    std::string l;
    while (std::getline(in, l))
        out.push_back(l);
    return out;
}

bool reason_char(char c, bool foreign)
{
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' ||
           (foreign && (c == '.' || c == ':' || c == '-'));
}

bool slot_of(const std::string& l, char want, Slot& s)
{
    char name = 0, word[16] = "";
    if (sscanf(l.c_str(), "slot %c priority %d tries %d successful %d verity_corrupted %d %15s", &name, &s.priority,
               &s.tries, &s.successful, &s.verity, word) != 6 ||
        name != want)
        return false;
    if (!strcmp(word, "bootable"))
        s.bootable = true;
    else if (strcmp(word, "unbootable"))
        return false;
    return true;
}

std::string sys_dir(const std::string& dev, const Probe& p)
{
    struct stat st;
    if (stat(dev.c_str(), &st))
        return "";
    return p.sys + "/dev/block/" + std::to_string(major(st.st_rdev)) + ":" + std::to_string(minor(st.st_rdev));
}

void note(Env& e, const std::string& name, const std::string& value)
{
    e.log.push_back("env " + name + "=" + printable(value, 96));
}

}

std::string slurp(const std::string& path, size_t cap)
{
    FILE* f = fopen(path.c_str(), "re");
    if (!f)
        return "";
    std::string s;
    char b[512];
    size_t n;
    while (s.size() < cap && (n = fread(b, 1, sizeof b, f)) > 0)
        s.append(b, n);
    fclose(f);
    return s.substr(0, cap);
}

std::string printable(const std::string& s, size_t cap)
{
    std::string out;
    for (char c : s)
        if (c >= 0x20 && c <= 0x7e && out.size() < cap)
            out += c;
    return out;
}

bool exec_ok(const std::string& path, uid_t owner, std::string& why)
{
    struct stat st;
    if (path.empty() || path[0] != '/')
        why = "not an absolute path";
    else if (stat(path.c_str(), &st))
        why = strerror(errno);
    else if (!S_ISREG(st.st_mode))
        why = "not a regular file";
    else if (st.st_uid != owner)
        why = "not owned by uid " + std::to_string(owner);
    else if (st.st_mode & (S_IWGRP | S_IWOTH))
        why = "group or world writable";
    else
        return true;
    return false;
}

bool block_ok(const std::string& path, bool want_block, std::string& why)
{
    struct stat st;
    if (path.empty() || path[0] != '/')
        why = "not an absolute path";
    else if (stat(path.c_str(), &st))
        why = strerror(errno);
    else if (!S_ISBLK(st.st_mode) && (want_block || !S_ISREG(st.st_mode)))
        why = "not a block device";
    else
        return true;
    return false;
}

Env read_env(const Getenv& get, const Probe& p)
{
    Env e;
    auto s = [&](const char* k) {
        const char* v = get(k);
        std::string out = v ? v : "";
        note(e, k, out);
        return out;
    };
    std::string mode = s("BLOCKIE_REC_MODE");
    e.line = s("BLOCKIE_REC_LINE");
    e.abctl = s("BLOCKIE_REC_ABCTL");
    e.misc = s("BLOCKIE_REC_MISC");
    e.userdata = s("BLOCKIE_REC_USERDATA");
    e.card = s("BLOCKIE_REC_CARD");
    e.super = s("BLOCKIE_REC_SUPER");
    e.entry = s("BLOCKIE_REC_ENTRY");
    e.run = s("BLOCKIE_REC_RUN");
    e.fonts = s("BLOCKIE_REC_FONTS");
    e.fastboot = s("BLOCKIE_REC_FASTBOOT");
    e.pick = s("BLOCKIE_REC_PICK");
    e.dir = s("FUNEOS_RUN_DIR");
    if (e.dir.empty())
        e.dir = "/run/rec";
    e.park = mode != "menu";
    if (mode != "menu" && mode != "park")
        e.log.push_back("BLOCKIE_REC_MODE is not menu or park, parked");
    if (e.park && e.line != "misc stuck" && e.line != "no bootable slot" && e.line != "misc unreachable") {
        e.log.push_back(
            "BLOCKIE_REC_LINE is not misc stuck, no bootable slot or misc unreachable, shown as misc unreachable");
        e.line = "misc unreachable";
    }
    if (e.entry != "1" && e.entry != "2" && e.entry != "empty" && e.entry != "bound" && e.entry != "-")
        e.log.push_back("BLOCKIE_REC_ENTRY is not 1, 2, empty, bound or -");
    if (e.run != "1" && e.run != "2" && e.run != "3")
        e.log.push_back("BLOCKIE_REC_RUN is not 1, 2 or 3");
    if (e.park)
        return e;
    std::string why;
    e.abctl_ok = exec_ok(e.abctl, p.owner, why);
    if (!e.abctl_ok)
        e.log.push_back("BLOCKIE_REC_ABCTL " + why + ", no write rows");
    e.bb_ok = exec_ok(p.bb, p.owner, why);
    if (!e.bb_ok)
        e.log.push_back(p.bb + " " + why + ", no wipe row");
    e.misc_ok = block_ok(e.misc, p.want_block, why);
    if (!e.misc_ok)
        e.log.push_back("BLOCKIE_REC_MISC " + why + ", no write rows");
    if (e.userdata.empty()) {
        e.log.push_back("BLOCKIE_REC_USERDATA empty, no wipe row");
    } else {
        e.userdata_ok = block_ok(e.userdata, p.want_block, why);
        if (!e.userdata_ok)
            e.log.push_back("BLOCKIE_REC_USERDATA " + why + ", no wipe row");
    }
    return e;
}

char boot_slot(const std::string& bootconfig)
{
    for (const std::string& raw : lines_of(bootconfig)) {
        size_t eq = raw.find('=');
        if (eq == std::string::npos || trimmed(raw.substr(0, eq)) != "androidboot.slot_suffix")
            continue;
        std::string v = trimmed(raw.substr(eq + 1));
        if (v.size() >= 2 && v.front() == '"' && v.back() == '"')
            v = v.substr(1, v.size() - 2);
        if (v == "_a")
            return 'a';
        if (v == "_b")
            return 'b';
        return 0;
    }
    return 0;
}

Table parse_show(const std::string& out, int rc, bool timed_out)
{
    Table t;
    if (timed_out || rc != 0)
        return t;
    static const char* const known[] = {"bproof", "suffix", "magic", "version", "nb_slot", "recovery_tries",
                                        "merge_status", "crc32", "slot a", "slot b", "class", "message"};
    std::map<std::string, std::string> first;
    size_t unknown = 0;
    std::vector<std::string> ls = lines_of(out);
    for (const std::string& l : ls) {
        std::string key = l.substr(0, l.find(' '));
        if (key == "slot")
            key = l.substr(0, l.find(' ', 5));
        if (std::find(std::begin(known), std::end(known), key) != std::end(known))
            first.emplace(key, l);
        else if (unknown++ < kShowLogMax)
            t.log.push_back("show line '" + printable(l, 64) + "' has an unknown key, ignored");
    }
    if (unknown > kShowLogMax)
        t.log.push_back("show had " + std::to_string(unknown - kShowLogMax) +
                        " more lines with an unknown key, ignored");
    auto at = [&](const char* k) {
        auto it = first.find(k);
        return it == first.end() ? std::string() : it->second;
    };
    Slot a, b;
    int merge = -1;
    char cls[16] = "";
    if (sscanf(at("merge_status").c_str(), "merge_status %d", &merge) != 1 || merge < 0 ||
        !slot_of(at("slot a"), 'a', a) || !slot_of(at("slot b"), 'b', b) ||
        sscanf(at("class").c_str(), "class %15s", cls) != 1)
        return t;
    std::string c = cls;
    if (at("class") != "class " + c || (c != "ours" && c != "reset"))
        return t;
    t.valid = true;
    t.a = a;
    t.b = b;
    t.merge = merge;
    t.cls = c;
    t.bproof = !ls.empty() && ls.back() == "bproof 1";
    static const char msg[] = "message refresh ";
    if (!t.bproof || ls.size() < 2 || ls[ls.size() - 2].compare(0, sizeof msg - 1, msg))
        return t;
    const char* d = ls[ls.size() - 2].c_str() + sizeof msg - 1;
    char* end = nullptr;
    errno = 0;
    long n = strtol(d, &end, 10);
    if (!errno && end != d && !*end && n >= 0 && n <= INT_MAX && std::to_string(n) == d)
        t.refresh = (int)n;
    return t;
}

Bcb parse_bcb(const uint8_t* blk, size_t n)
{
    Bcb b;
    if (!blk || n < kMiscRead)
        return b;
    if (!blk[0]) {
        b.kind = BcbKind::Zero;
        return b;
    }
    b.kind = BcbKind::Foreign;
    if (memcmp(blk, "boot-recovery", 14))
        return b;
    const char* r = (const char*)blk + 64;
    static const char ours[] = "recovery\n--blockie=";
    size_t ol = sizeof ours - 1, k = 0;
    if (!memcmp(r, ours, ol)) {
        while (k <= 32 && reason_char(r[ol + k], false))
            k++;
        if (k >= 1 && k <= 32 && !r[ol + k]) {
            b.kind = BcbKind::Ours;
            b.reason.assign(r + ol, k);
            return b;
        }
    }
    std::string f(r, strnlen(r, 768));
    for (char c : f)
        if (c != '\n' && (c < 0x20 || c > 0x7e))
            return b;
    std::vector<std::string> l = lines_of(f);
    if (l.empty() || l[0] != "recovery")
        return b;
    Ask other = Ask::None;
    bool wipe = false;
    std::string reason;
    for (size_t i = 1; i < l.size(); i++) {
        const std::string& x = l[i];
        if (x == "--wipe_data" || x == "--prompt_and_wipe_data")
            wipe = true;
        else if (other == Ask::None && x == "--fastboot")
            other = Ask::Fastboot;
        else if (other == Ask::None && x == "--sideload")
            other = Ask::Sideload;
        else if (other == Ask::None && !x.compare(0, 17, "--update_package="))
            other = Ask::Update;
        else if (!x.compare(0, 9, "--reason="))
            reason = x.substr(9);
    }
    b.ask = wipe ? Ask::Wipe : other;
    bool ok = !reason.empty() && reason.size() <= 32;
    for (char c : reason)
        ok = ok && reason_char(c, true);
    if (ok)
        b.reason = reason;
    return b;
}

std::string slot_line(const View& v)
{
    if (v.park)
        return v.park_line;
    if (v.table_known && !v.table.valid)
        return "slot table unreadable";
    if (v.bcb.kind == BcbKind::Foreign && v.bcb.ask != Ask::None) {
        const char* what = v.bcb.ask == Ask::Wipe       ? "wipe data"
                           : v.bcb.ask == Ask::Fastboot ? "fastboot"
                           : v.bcb.ask == Ask::Sideload ? "sideload"
                                                        : "update";
        std::string l = std::string("android asked: ") + what;
        if (!v.bcb.reason.empty())
            l += " (" + v.bcb.reason + ")";
        return l;
    }
    if (v.bcb.kind == BcbKind::Ours && v.bcb.reason == "fallback")
        return "blockie failed 3 boots";
    if (v.slot == 'a') {
        if (v.table_known && !v.table.a.successful)
            return "slot a blockie, " + std::to_string(v.table.a.tries) + " boot tries left";
        return "slot a blockie";
    }
    if (v.slot == 'b')
        return "slot b android";
    return "no slot in bootconfig";
}

bool wipe_disk_ok(const std::string& userdata, const Probe& p, std::string& why)
{
    std::string d = sys_dir(userdata, p);
    if (d.empty()) {
        why = "no sysfs dir";
        return false;
    }
    bool named = false;
    for (const std::string& l : lines_of(slurp(d + "/uevent", 4096)))
        named = named || l == "PARTNAME=userdata";
    if (!named) {
        why = "no PARTNAME=userdata in " + d + "/uevent";
        return false;
    }
    char real[PATH_MAX];
    if (!realpath(d.c_str(), real) || !strstr(real, "/11230000.mmc/")) {
        why = d + " is not on 11230000.mmc";
        return false;
    }
    return true;
}

bool holders_empty(const std::string& userdata, const Probe& p)
{
    std::string d = sys_dir(userdata, p);
    DIR* dir = d.empty() ? nullptr : opendir((d + "/holders").c_str());
    if (!dir)
        return false;
    bool empty = true;
    while (dirent* e = readdir(dir))
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, ".."))
            empty = false;
    closedir(dir);
    return empty;
}

bool hold_b(const Table& t) { return t.valid && t.a.bootable && t.a.tries > 0; }

bool tries_refresh(const View& v)
{
    const Table& t = v.table;
    return v.slot == 'a' && v.bcb.kind == BcbKind::Ours && t.valid && t.bproof && t.cls == "ours" &&
           (t.b.priority == 12 || t.b.priority == 13) && t.a.tries < 3;
}

const char* row_id(Row r)
{
    switch (r) {
    case Row::Blockie:
        return "boot-blockie";
    case Row::Android:
        return "boot-android";
    case Row::Wipe:
        return "wipe-android-data";
    case Row::PowerOff:
        return "power-off";
    }
    return "";
}

const char* row_title(Row r)
{
    switch (r) {
    case Row::Blockie:
        return "boot blockie";
    case Row::Android:
        return "boot android";
    case Row::Wipe:
        return "wipe android data";
    case Row::PowerOff:
        return "power off";
    }
    return "";
}

RecoveryPage::Act row_act(Row r)
{
    switch (r) {
    case Row::Blockie:
        return RecoveryPage::Act::Blockie;
    case Row::Android:
        return RecoveryPage::Act::Android;
    case Row::Wipe:
        return RecoveryPage::Act::Wipe;
    case Row::PowerOff:
        return RecoveryPage::Act::PowerOff;
    }
    return RecoveryPage::Act::None;
}

bool row_of(RecoveryPage::Act a, Row& r)
{
    for (Row x : {Row::Blockie, Row::Android, Row::Wipe, Row::PowerOff})
        if (row_act(x) == a) {
            r = x;
            return true;
        }
    return false;
}

bool row_named(const std::string& id, Row& r)
{
    for (Row x : {Row::Blockie, Row::Android, Row::Wipe, Row::PowerOff})
        if (id == row_id(x)) {
            r = x;
            return true;
        }
    return false;
}

bool wipe_shown(const View& v)
{
    return !v.park && v.abctl && v.misc && v.wipe && !(v.table_known && !v.table.valid) && v.table.merge != 2 &&
           v.table.merge != 3;
}

Rows make_rows(const View& v)
{
    Rows r;
    if (v.park)
        return r;
    const Table& t = v.table;
    auto add = [&](Row id, std::vector<std::string> asks) {
        r.ids.push_back(id);
        r.page.push_back({row_id(id), row_title(id), row_act(id), std::move(asks)});
    };
    std::vector<std::string> android;
    if (t.a.priority > t.b.priority)
        android.push_back("android becomes default");
    if (v.abctl && v.misc && !(v.table_known && !t.valid)) {
        std::vector<std::string> blockie;
        if (t.b.priority > t.a.priority)
            blockie.push_back("blockie becomes default");
        add(Row::Blockie, blockie);
        add(Row::Android, android);
        if (wipe_shown(v)) {
            std::vector<std::string> wipe{"erases android data"};
            wipe.insert(wipe.end(), android.begin(), android.end());
            if (v.bcb.kind == BcbKind::Foreign && v.bcb.ask == Ask::Wipe)
                r.focus = (int)r.ids.size();
            add(Row::Wipe, wipe);
        }
    }
    add(Row::PowerOff, {});
    return r;
}

}
