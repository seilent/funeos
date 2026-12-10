#include "backup.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "../../player/lib/md5.h"
#include "../../player/sig/sig.h"
#include "journal.h"
#include "ops.h"
#include "os.h"
#include "release.h"

namespace fd::inst {

namespace {

constexpr const char* kBad = ":*?\"<>|\\%";
constexpr uint64_t kFindIdleMs = 900000;
constexpr size_t kNameMax = 240;
const char* const kReserved[] = {"CON", "PRN", "AUX", "NUL"};

}

size_t utf8_at(const std::string& s, size_t i, uint32_t& cp)
{
    unsigned char c = (unsigned char)s[i];
    if (c < 0x80) {
        cp = c;
        return 1;
    }
    size_t n = c >= 0xc2 && c <= 0xdf ? 2 : c >= 0xe0 && c <= 0xef ? 3 : c >= 0xf0 && c <= 0xf4 ? 4 : 0;
    if (!n || i + n > s.size())
        return 0;
    cp = c & (n == 2 ? 0x1f : n == 3 ? 0x0f : 0x07);
    for (size_t k = 1; k < n; k++) {
        unsigned char d = (unsigned char)s[i + k];
        if ((d & 0xc0) != 0x80)
            return 0;
        cp = cp << 6 | (d & 0x3f);
    }
    if ((n == 3 && (cp < 0x800 || (cp >= 0xd800 && cp <= 0xdfff))) || (n == 4 && (cp < 0x10000 || cp > 0x10ffff)))
        return 0;
    return n;
}

namespace {

void put_utf8(std::string& out, uint32_t cp)
{
    if (cp < 0x80) {
        out += (char)cp;
    } else if (cp < 0x800) {
        out += (char)(0xc0 | cp >> 6);
        out += (char)(0x80 | (cp & 0x3f));
    } else if (cp < 0x10000) {
        out += (char)(0xe0 | cp >> 12);
        out += (char)(0x80 | (cp >> 6 & 0x3f));
        out += (char)(0x80 | (cp & 0x3f));
    } else {
        out += (char)(0xf0 | cp >> 18);
        out += (char)(0x80 | (cp >> 12 & 0x3f));
        out += (char)(0x80 | (cp >> 6 & 0x3f));
        out += (char)(0x80 | (cp & 0x3f));
    }
}

uint32_t fold_cp(uint32_t c)
{
    if ((c >= 'A' && c <= 'Z') || (c >= 0xc0 && c <= 0xde && c != 0xd7) || (c >= 0x391 && c <= 0x3ab && c != 0x3a2) ||
        (c >= 0x410 && c <= 0x42f))
        return c + 0x20;
    if (c >= 0x400 && c <= 0x40f)
        return c + 0x50;
    if ((c >= 0x100 && c <= 0x137) || (c >= 0x14a && c <= 0x177) || (c >= 0x460 && c <= 0x4bf))
        return c | 1;
    if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17e))
        return c + (c & 1);
    return c;
}

std::string fold(const std::string& s)
{
    std::string out;
    for (size_t i = 0; i < s.size();) {
        uint32_t cp = 0;
        size_t n = utf8_at(s, i, cp);
        if (!n) {
            out += s[i++];
            continue;
        }
        put_utf8(out, fold_cp(cp));
        i += n;
    }
    return out;
}

std::string escape(unsigned char c)
{
    static const char* x = "0123456789ABCDEF";
    return std::string("%") + x[c >> 4] + x[c & 15];
}

bool reserved(const std::string& name)
{
    std::string base = name.substr(0, name.find('.'));
    for (char& c : base)
        if (c >= 'a' && c <= 'z')
            c = (char)(c - 'a' + 'A');
    for (const char* r : kReserved)
        if (base == r)
            return true;
    return base.size() == 4 && (base.compare(0, 3, "COM") == 0 || base.compare(0, 3, "LPT") == 0) && base[3] >= '1' &&
           base[3] <= '9';
}

std::string with_suffix(const std::string& name, int n)
{
    size_t dot = name.rfind('.');
    std::string tag = "~" + std::to_string(n);
    return dot == std::string::npos || dot == 0 ? name + tag : name.substr(0, dot) + tag + name.substr(dot);
}

std::string tab_join(const std::vector<std::string>& f)
{
    std::string s;
    for (size_t i = 0; i < f.size(); i++)
        s += (i ? "\t" : "") + f[i];
    return s;
}

std::vector<std::string> tab_split(const std::string& line)
{
    std::vector<std::string> f;
    size_t at = 0;
    for (;;) {
        size_t t = line.find('\t', at);
        f.push_back(line.substr(at, t == std::string::npos ? std::string::npos : t - at));
        if (t == std::string::npos)
            return f;
        at = t + 1;
    }
}

struct Copy {
    FILE* f = nullptr;
    Md5 whole, part;
    uint64_t n = 0;
    bool ok = true;

    bool add(const uint8_t* p, size_t len)
    {
        if (fwrite(p, 1, len, f) != len)
            ok = false;
        whole.update(p, len);
        part.update(p, len);
        n += len;
        return ok;
    }
};

bool fresh_file(const std::string& path, uint64_t bytes)
{
    uint64_t have = 0;
    return file_size(path, have) && have == bytes;
}

std::string one_slash(std::string p)
{
    for (size_t at; (at = p.find("//")) != std::string::npos;)
        p.erase(at, 1);
    return p;
}

}

std::string safe_name(const std::string& name)
{
    std::string out;
    for (size_t i = 0; i < name.size();) {
        uint32_t cp = 0;
        size_t n = utf8_at(name, i, cp);
        unsigned char c = (unsigned char)name[i];
        if (!n || (n == 1 && (c < 0x20 || c == 0x7f || strchr(kBad, (char)c))))
            out += escape(c);
        else
            out.append(name, i, n);
        i += n ? n : 1;
    }
    if (!out.empty() && (out.back() == '.' || out.back() == ' ')) {
        unsigned char c = (unsigned char)out.back();
        out.pop_back();
        out += escape(c);
    }
    if (reserved(out))
        out = escape((unsigned char)out[0]) + out.substr(1);
    if (out.size() > kNameMax) {
        Md5 m;
        m.update(name.data(), name.size());
        std::string tag = "~" + m.hex().substr(0, 8);
        size_t dot = out.rfind('.');
        std::string ext = dot != std::string::npos && dot > 0 && out.size() - dot <= 16 ? out.substr(dot) : "";
        size_t keep = kNameMax - tag.size() - ext.size();
        while (keep > 0 && ((unsigned char)out[keep] & 0xc0) == 0x80)
            keep--;
        out = out.substr(0, keep) + tag + ext;
    }
    return out.empty() ? "%00" : out;
}

std::string LocalNames::local(const std::string& rel)
{
    std::string dir, out;
    size_t at = 0;
    while (at <= rel.size()) {
        size_t slash = rel.find('/', at);
        std::string comp = rel.substr(at, slash == std::string::npos ? std::string::npos : slash - at);
        auto& given = given_[dir];
        auto it = given.find(comp);
        std::string name;
        if (it != given.end()) {
            name = it->second;
        } else {
            std::string base = safe_name(comp);
            name = base;
            for (int n = 2; taken_[dir].count(fold(name)); n++)
                name = with_suffix(base, n);
            given[comp] = name;
            taken_[dir].insert(fold(name));
        }
        out += (out.empty() ? "" : "/") + name;
        dir = out;
        if (slash == std::string::npos)
            break;
        at = slash + 1;
    }
    return out;
}

bool walk_tree(Adb& a, const std::string& root, std::vector<DeviceFile>& out, std::string& why, bool& full,
               const Stop& stop)
{
    out.clear();
    full = false;
    if (!a.sync_start()) {
        why = a.error();
        return false;
    }
    std::vector<std::string> dirs = {root};
    uint64_t sums = 0;
    while (!dirs.empty()) {
        std::string d = dirs.back();
        dirs.pop_back();
        std::vector<SyncEnt> ents;
        if (stop && stop()) {
            why = "cancelled";
            return false;
        }
        if (!a.list(d, ents, &full, stop)) {
            why = a.error();
            return false;
        }
        for (const SyncEnt& e : ents) {
            uint32_t kind = e.mode & 0170000;
            sums += 37 + d.size() + e.name.size();
            if (sums > kSumsMax) {
                full = true;
                why = "its list is over " + std::to_string(kSumsMax) + " bytes";
                return false;
            }
            std::string path = d + "/" + e.name;
            if (kind == 0040000)
                dirs.push_back(path);
            else if (kind == 0100000)
                out.push_back({path, e.size});
        }
    }
    a.sync_end();
    std::sort(out.begin(), out.end(), [](const DeviceFile& x, const DeviceFile& y) { return x.path < y.path; });
    std::string big;
    int rc = -1;
    if (!a.run("find " + root + "/ -type f -size +8388607 -exec stat -c '%s %n' {} + 2>/dev/null", big, rc, kFindIdleMs,
               kSumsMax, 0, stop)) {
        why = a.error();
        return false;
    }
    if (rc != 0)
        why = "the search for files of 4 GiB or more ended with exit " + std::to_string(rc);
    if (rc >= 2 && big.empty()) {
        why += " and no output";
        return false;
    }
    std::map<std::string, size_t> at;
    for (size_t i = 0; i < out.size(); i++)
        at[out[i].path] = i;
    for (const std::string& l : lines_of(big)) {
        size_t sp = l.find(' ');
        uint64_t n = 0;
        auto it = sp == std::string::npos ? at.end() : at.find(one_slash(l.substr(sp + 1)));
        if (it == at.end() || sp == 0 || l.find_first_not_of("0123456789") != sp || !fb_number(l.substr(0, sp), n) ||
            n >= kFileMax || (n & 0xffffffffull) != out[it->second].size) {
            why = "the size of a large file does not read ('" + journal_shown(l) + "')";
            return false;
        }
        out[it->second].size = n;
    }
    return true;
}

uint64_t total_bytes(const std::vector<DeviceFile>& files)
{
    uint64_t n = 0;
    for (const DeviceFile& f : files)
        n = f.size > UINT64_MAX - n ? UINT64_MAX : n + f.size;
    return n;
}

std::string sha256_file(const std::string& path)
{
    FILE* f = open_file(path, "rb");
    if (!f)
        return "";
    sig::Sha256 h;
    std::vector<uint8_t> buf(1 << 20);
    size_t n;
    while ((n = fread(buf.data(), 1, buf.size(), f)) > 0)
        h.add(buf.data(), n);
    bool bad = ferror(f);
    fclose(f);
    uint8_t out[32];
    h.end(out);
    return bad ? "" : hex(out, sizeof out);
}

InternalResult backup_internal(BackupIo& io, const std::vector<DeviceFile>& files)
{
    InternalResult r;
    std::string dir = path_join(io.folder, "internal"), progress = path_join(io.folder, "internal.txt.part");
    if (!make_dirs(dir, true, Found::Own)) {
        r.why = "cannot make " + dir;
        return r;
    }
    std::map<std::string, std::vector<std::string>> done;
    std::string text;
    if (read_file(progress, text, 3 * kSumsMax))
        for (const std::string& l : lines_of(text)) {
            std::vector<std::string> f = tab_split(l);
            if (f.size() == 4)
                done[f[3]] = f;
        }
    LocalNames names;
    std::vector<std::string> local;
    for (const DeviceFile& f : files)
        local.push_back(names.local(f.path.size() > strlen(kSdcard) + 1 ? f.path.substr(strlen(kSdcard) + 1) : f.path));
    uint64_t total = total_bytes(files), copied = 0;
    if (!io.adb.sync_start()) {
        r.why = io.adb.error();
        return r;
    }
    for (size_t i = 0; i < files.size(); i++) {
        const DeviceFile& f = files[i];
        std::string full = path_join(dir, local[i]);
        auto d = done.find(f.path);
        uint64_t kept = 0;
        if (d != done.end() && fb_number(d->second[1], kept) && kept == f.size && fresh_file(full, kept)) {
            copied += kept;
            continue;
        }
        if (io.stop()) {
            r.stopped = true;
            io.adb.sync_end();
            return r;
        }
        make_dirs(dir_of(full), true, Found::Own);
        Copy s;
        s.f = open_owner(full + ".part");
        if (!s.f) {
            r.why = "cannot write " + full;
            io.adb.sync_end();
            return r;
        }
        bool ok = io.adb.recv(
            f.path, [&](const uint8_t* p, size_t n) { return n <= f.size - s.n && s.add(p, n); },
            adb_rate_ms(kAdbMsgMs, f.size), io.stop);
        bool flushed = flush_file(s.f) && s.ok;
        fclose(s.f);
        if (!ok || !flushed || s.n != f.size) {
            remove_file(full + ".part");
            if (!flushed) {
                r.why = "cannot write " + full;
                return r;
            }
            if (!ok && io.stop()) {
                r.stopped = true;
                io.adb.sync_end();
                return r;
            }
            if (!ok && !io.adb.sync_start()) {
                r.why = io.adb.error();
                return r;
            }
            r.unverified.push_back("not copied: " + f.path);
            continue;
        }
        if (!rename_file(full + ".part", full)) {
            r.why = "cannot rename " + full;
            return r;
        }
        std::vector<std::string> row = {s.whole.hex(), std::to_string(s.n), local[i], f.path};
        if (!append_sync(progress, tab_join(row) + "\n")) {
            r.why = "cannot write " + progress;
            return r;
        }
        done[f.path] = row;
        copied += s.n;
        if (io.progress)
            io.progress(copied, total);
    }
    io.adb.sync_end();
    std::string sums, out;
    int rc = -1;
    if (!io.adb.run(std::string("find ") + kSdcard + "/ -type f -exec md5sum {} + 2>/dev/null", sums, rc, kFindIdleMs,
                    kSumsMax, 0, io.stop)) {
        r.stopped = io.stop();
        r.why = io.adb.error();
        return r;
    }
    std::map<std::string, std::string> unit;
    for (const std::string& l : lines_of(sums))
        if (l.size() > 34 && l[32] == ' ' && l[33] == ' ')
            unit[one_slash(l.substr(34))] = l.substr(0, 32);
    std::string manifest;
    for (const DeviceFile& f : files) {
        auto d = done.find(f.path);
        if (d == done.end())
            continue;
        auto u = unit.find(f.path);
        if (u == unit.end())
            r.unverified.push_back("copied, not checked: " + f.path);
        else if (u->second != d->second[0])
            r.unverified.push_back("copied, does not match the player: " + f.path);
        manifest += tab_join(d->second) + "\n";
        uint64_t n = 0;
        fb_number(d->second[1], n);
        r.files++;
        r.bytes += n;
    }
    std::string path = path_join(io.folder, "internal.txt");
    if (!write_file(path, manifest, true)) {
        r.why = "cannot write " + path;
        return r;
    }
    r.manifest_sha = sha256_file(path);
    remove_file(progress);
    r.ok = !r.manifest_sha.empty();
    return r;
}

std::vector<PartItem> part_items(const GptTable& t, uint64_t disk_sectors, uint64_t boot0, uint64_t boot1,
                                 const Orientation& o, PartSet set, bool with_gpt, std::vector<std::string>* missing)
{
    std::vector<PartItem> v;
    if (set == PartSet::None)
        return v;
    bool all = set == PartSet::All;
    const GptEntry* ud = t.find("userdata");
    if (with_gpt) {
        v.push_back({"gpt", "", true, 0, kGptPrimarySectors * kSector});
        v.push_back({"gpt-backup", "", true, (disk_sectors - kGptBackupSectors) * kSector, kGptBackupSectors * kSector});
        if (all && ud && ud->last + 1 < disk_sectors)
            v.push_back({"disk-tail", "", true, (ud->last + 1) * kSector, (disk_sectors - ud->last - 1) * kSector});
    }
    v.push_back({"mmcblk2boot0", "mmcblk2boot0", false, 0, boot0});
    v.push_back({"mmcblk2boot1", "mmcblk2boot1", false, 0, boot1});
    std::vector<std::string> names = {slot_part("bootloader", 0), slot_part("bootloader", 1), "metadata", "presistdata",
                                      "fbmisc", "nvp", "var"};
    if (all)
        for (const char* p : {"opt1", "opt2", "opt3"})
            names.push_back(p);
    for (const char* p : {"boot_logo", "idd", "rca", "rsv_boot"})
        names.push_back(p);
    std::vector<const char*> stock = {"vbmeta", "dtbo", "boot"};
    if (all)
        stock = {"vbmeta", "dtbo", "m4_os", "boot", "vendor", "system"};
    for (const char* p : stock)
        names.push_back(o.s_part(p));
    for (const std::string& n : names) {
        const GptEntry* e = t.find(n);
        if (e)
            v.push_back({n, n, false, e->first * kSector, (e->last - e->first + 1) * kSector});
        else if (missing)
            missing->push_back(n);
    }
    return v;
}

uint64_t part_estimate(const StockModel& m, PartSet set)
{
    if (set == PartSet::None)
        return 0;
    bool all = set == PartSet::All;
    const std::set<std::string> small = {"bootloader", "metadata", "presistdata", "fbmisc", "nvp", "var", "boot_logo",
                                         "idd", "rca", "rsv_boot", "vbmeta", "dtbo", "boot"};
    uint64_t n = (8ull << 20) + (all ? 128ull << 20 : 0);
    for (const StockPart& p : m.parts) {
        bool slot = p.name.size() > 2 && slot_index(p.name.substr(p.name.size() - 2)) >= 0;
        std::string base = slot ? p.name.substr(0, p.name.size() - 2) : p.name;
        if (p.name == "userdata" || p.name == "misc" || (!all && !small.count(base)))
            continue;
        if (slot && base != "bootloader")
            n += p.size * kSector / 2;
        else
            n += p.size * kSector;
    }
    return n;
}

PartsResult backup_parts(BackupIo& io, const std::vector<PartItem>& items, const PartsInfo& info,
                         const std::function<bool()>& skipped)
{
    PartsResult r;
    std::string dir = path_join(io.folder, "parts"), progress = path_join(io.folder, "parts.txt.part");
    if (!make_dirs(dir, true, Found::Own)) {
        r.why = "cannot make " + dir;
        return r;
    }
    std::map<std::string, std::string> done;
    std::string text;
    if (read_file(progress, text, 3 * kSumsMax))
        for (const std::string& l : lines_of(text)) {
            std::vector<std::string> f;
            size_t at = 0;
            while (at < l.size()) {
                size_t sp = l.find(' ', at);
                f.push_back(l.substr(at, sp == std::string::npos ? std::string::npos : sp - at));
                if (sp == std::string::npos)
                    break;
                at = sp + 1;
            }
            if (f.size() == 6 && f[0] == "item")
                done[f[1]] = l;
        }
    uint64_t total = 0, finished = 0;
    for (const PartItem& it : items)
        total += it.bytes;
    for (const PartItem& it : items) {
        std::string img = path_join(dir, it.item + ".img");
        if (done.count(it.item) && fresh_file(img, it.bytes)) {
            finished += it.bytes;
            continue;
        }
        Copy s;
        s.f = open_owner(img + ".part");
        if (!s.f) {
            r.why = "cannot write " + img;
            return r;
        }
        bool chunked = it.disk || it.bytes > kPartChunk;
        for (uint64_t at = 0; r.why.empty() && at < it.bytes;) {
            if (io.stop() || skipped()) {
                fclose(s.f);
                remove_file(img + ".part");
                r.end = io.stop() ? PartsEnd::Stopped : PartsEnd::Skipped;
                return r;
            }
            uint64_t len = chunked ? std::min(kPartChunk, it.bytes - at) : it.bytes;
            std::string cmd = chunked ? dump_disk_cmd(it.offset + at, len) : dump_cmd(it.name);
            s.part = Md5();
            uint64_t before = s.n;
            bool ran = io.adb.exec(
                cmd, [&](const uint8_t* p, size_t n) { return s.n - before + n <= len && s.add(p, n); }, kDumpIdleMs,
                "", adb_rate_ms(kDumpIdleMs, len), io.stop);
            if (!ran && io.stop()) {
                fclose(s.f);
                remove_file(img + ".part");
                r.end = PartsEnd::Stopped;
                return r;
            }
            std::string err = ran ? "" : io.adb.error(), got_md5, sum = sh_text(io.adb, std::string("cat ") + kDumpMd5);
            uint64_t unit_bytes = 0, here = s.n - before;
            bool parsed = parse_sum(sum, got_md5, unit_bytes);
            std::string stopped =
                "The partition backup to this computer stopped at " + it.item + ", byte " + std::to_string(at);
            if (!ran)
                r.why = stopped + " (" + err + ").";
            else if (!s.ok)
                r.why = "cannot write " + img;
            else if (!parsed)
                r.why = stopped + ": the player's checksum reads '" + journal_shown(sum) + "'.";
            else if (unit_bytes != len || here != len || got_md5 != s.part.hex())
                r.why = stopped + ": the player sent " + got_md5 + " for " + std::to_string(unit_bytes) +
                        " bytes, this computer got " + s.part.hex() + " for " + std::to_string(here) +
                        " bytes.";
            r.chunk = !r.why.empty() && (!ran || s.ok);
            if (!r.why.empty())
                io.log.say("backup %s at %llu: unit '%s', %llu bytes here", it.item.c_str(), (unsigned long long)at,
                           sum.c_str(), (unsigned long long)here);
            at += len;
            if (io.progress)
                io.progress(finished + s.n, total);
        }
        bool flushed = flush_file(s.f);
        fclose(s.f);
        if (!r.why.empty() || !flushed || s.n != it.bytes || !rename_file(img + ".part", img)) {
            remove_file(img + ".part");
            if (r.why.empty())
                r.why = "cannot write " + img;
            return r;
        }
        std::string md5 = s.whole.hex();
        std::string line = "item " + it.item + " " + (it.disk ? "disk" : it.name) + " " + std::to_string(it.offset) +
                           " " + std::to_string(it.bytes) + " " + md5;
        if (!append_sync(progress, line + "\n")) {
            r.why = "cannot write " + progress;
            return r;
        }
        done[it.item] = line;
        finished += it.bytes;
    }
    std::string m = "disk " + std::to_string(info.disk_sectors) + " " + info.disk_guid + "\nmodel " + info.model +
                    "\nserial " + info.serial + "\norientation " + info.orientation + "\ntool " + info.tool + "\ndate " +
                    info.date + "\n";
    for (const PartItem& it : items)
        m += done[it.item] + "\n";
    std::string path = path_join(io.folder, "parts.txt");
    if (!write_file(path, m, true)) {
        r.why = "cannot write " + path;
        return r;
    }
    r.manifest_sha = sha256_file(path);
    remove_file(progress);
    r.end = r.manifest_sha.empty() ? PartsEnd::Failed : PartsEnd::Done;
    return r;
}

}
