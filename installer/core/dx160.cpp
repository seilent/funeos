#include <algorithm>
#include <charconv>
#include <cstring>
#include <memory>
#include <system_error>

#include "../../player/sig/sig.h"
#include "../../player/sys/ext4.h"
#include "adb.h"
#include "fetch.h"
#include "flow.h"
#include "ops.h"
#include "os.h"
#include "report.h"
#include "rkusb.h"
#include "rsce.h"

namespace fd::inst {

struct DxSource {
    std::string sha;
    std::vector<std::pair<uint64_t, uint64_t>> spans;
    const std::vector<uint8_t>* mem = nullptr;
    std::string path;
    std::vector<std::string> shas;
};

struct DxStage {
    std::string dir, list;
    std::vector<std::pair<std::string, std::string>> saved;
    std::vector<uint8_t> system, boot, patch, save, writer, recovery;
    Rsce rsce;
    bool held = false, whole = false;
};

enum class DxPut { Ok, Cut, Failed, Tries, Journal };

namespace {

constexpr uint64_t kPollMs = 2000, kTickMs = 2000, kMb = 1000000, kBootBoundMs = 640000;
constexpr uint64_t kBindMs = 30000, kBlank = 4ull << 20, kPropMax = 64ull << 10;
constexpr int kTries = 2;
constexpr const char* kUserdata = "userdata";
constexpr const char* kResource = "resource";
const char* const kStockParts[] = {"parameter", "boot", "recovery", "resource", "backup", "misc"};
const char* const kBeforeParts[] = {"boot", "recovery", "resource", "backup", "misc"};
const char* const kSmallParts[] = {"parameter", "boot", "recovery", "backup", "misc"};
const char* const kWrites[] = {"backup", "boot", "recovery", "resource"};
const char* const kSetFiles[] = {"parameter.img", "boot.img",      "recovery.img", "resource.img",
                                 "backup.img",    "misc.img",      "userdata.img", "userdata.windows",
                                 "stock.sha256",  "before.sha256"};
const RkPart kParameter = {"parameter", 0, kRkParm, false};

using Sums = std::vector<std::pair<std::string, std::string>>;

template <size_t N> std::vector<std::string> names(const char* const (&l)[N]) { return {l, l + N}; }

const RkPart& part_of(const char* name) { return strcmp(name, kParameter.name) == 0 ? kParameter : *rk_part(name); }

uint64_t part_len(const std::string& name, uint64_t emmc)
{
    const RkPart& p = part_of(name.c_str());
    if (!p.grow)
        return (uint64_t)p.size * kSector;
    return emmc > (uint64_t)kRkBase + p.start ? (emmc - kRkBase - p.start) * kSector : 0;
}

std::string sha_of(const uint8_t* p, size_t n)
{
    uint8_t h[32];
    sig::sha256(p, n, h);
    return hex(h, sizeof h);
}

std::string sum_of(const Sums& s, const std::string& k)
{
    for (const auto& x : s)
        if (x.first == k)
            return x.second;
    return "";
}

template <class F> RkError rk_each(Rkusb& rk, uint64_t lba, uint64_t n, F& f)
{
    return rk.read(lba, n, [](void* a, const uint8_t* p, size_t k) { return (*(F*)a)(p, k); }, &f);
}

bool od_read(Adb& a, const std::string& dd, size_t n, std::vector<uint8_t>& out, const Stop& stop)
{
    std::string text;
    int rc = -1;
    out.clear();
    if (!a.run(dd + " 2>/dev/null | od -An -v -tx1", text, rc, kDumpIdleMs, n * 8 + 64,
               adb_rate_ms(kDumpIdleMs, n * 8 + 64), stop) ||
        rc != 0)
        return false;
    int hi = -1;
    for (char c : text) {
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (d < 0 && hi >= 0)
            return false;
        if (d < 0)
            continue;
        if (hi < 0) {
            hi = d;
            continue;
        }
        out.push_back((uint8_t)(hi << 4 | d));
        hi = -1;
    }
    return out.size() == n;
}

bool ext4_at(const uint8_t* sb) { return sb[0x38] == 0x53 && sb[0x39] == 0xef; }

std::string sb_key(const uint8_t* sb)
{
    std::string u = ext4_uuid(sb);
    return u.empty() ? "" : kDX160Prefix + u;
}

bool zeros(const std::vector<uint8_t>& b)
{
    return std::all_of(b.begin(), b.end(), [](uint8_t c) { return c == 0; });
}

bool held_boot(const std::vector<uint8_t>& b)
{
    return b.size() >= kSector && std::all_of(b.begin(), b.begin() + kSector, [](uint8_t c) { return c == 0; });
}

std::string zero_sha(uint64_t n)
{
    std::vector<uint8_t> z((size_t)n, 0);
    return sha_of(z.data(), z.size());
}

void pad(std::vector<uint8_t>& b) { b.resize((b.size() + kSector - 1) / kSector * kSector, 0); }

std::string file_sha(const std::string& path, uint64_t n)
{
    FILE* f = open_file(path, "rb");
    if (!f)
        return "";
    sig::Sha256 h;
    std::vector<uint8_t> b(1 << 20);
    uint64_t left = n;
    while (left) {
        size_t k = fread(b.data(), 1, (size_t)std::min<uint64_t>(left, b.size()), f);
        if (!k)
            break;
        h.add(b.data(), k);
        left -= k;
    }
    fclose(f);
    uint8_t d[32];
    h.end(d);
    return left ? "" : hex(d, sizeof d);
}

bool file_bytes(const std::string& path, uint64_t off, uint64_t n, const std::string& sha, std::vector<uint8_t>& out)
{
    out.assign((size_t)n, 0);
    FILE* f = open_file(path, "rb");
    bool ok = f && seek_file(f, off) && fread(out.data(), 1, out.size(), f) == out.size();
    if (f)
        fclose(f);
    return ok && sha_of(out.data(), out.size()) == sha;
}

std::string list_sha(const std::string& list, const std::string& name, uint64_t& bytes)
{
    std::string sha, row = "bytes " + name + " ";
    bytes = 0;
    for (const std::string& l : lines_of(list)) {
        if (l.size() == 65 + name.size() && l[64] == ' ' && l.compare(65, std::string::npos, name) == 0)
            sha = l.substr(0, 64);
        uint64_t n = 0;
        auto r = std::from_chars(l.data() + std::min(l.size(), row.size()), l.data() + l.size(), n);
        if (l.rfind(row, 0) == 0 && r.ec == std::errc() && r.ptr == l.data() + l.size())
            bytes = n;
    }
    return sha.find_first_not_of("0123456789abcdef") == std::string::npos ? sha : "";
}

bool sub_form(const std::string& s)
{
    return (s.rfind("stock-", 0) == 0 && stamp_form(s.substr(6))) ||
           (s.rfind("before-", 0) == 0 && stamp_form(s.substr(7)));
}

bool set_parse(const std::string& v, std::string& dir)
{
    std::string word = head_word(v), rest = v.substr(std::min(v.size(), word.size() + 1)), sub = head_word(rest);
    std::string folder = rest.substr(std::min(rest.size(), sub.size() + 1));
    if ((word != "saved" && word != "kept") || !sub_form(sub) || folder.empty())
        return false;
    dir = path_join(folder, sub);
    return true;
}

template <class F> void since_flow(const Journal& j, F f)
{
    size_t at = 0;
    for (size_t i = 0; i < j.lines().size(); i++)
        if (j.lines()[i].first == "flow")
            at = i;
    for (size_t i = at; i < j.lines().size(); i++)
        f(j.lines()[i].first, j.lines()[i].second);
}

bool asked_now(const Journal& j, const std::string& what)
{
    bool got = false;
    since_flow(j, [&](const std::string& k, const std::string& v) { got = got || (k == "asked" && v == what); });
    return got;
}

int tries_of(const Journal& j, const std::string& part, const std::string& step)
{
    int n = 0;
    std::string tail = " " + step, ran;
    since_flow(j, [&](const std::string& k, const std::string& v) {
        if (k == "run" && head_word(v) != ran) {
            ran = head_word(v);
            n = 0;
        }
        n += k == "try" && head_word(v) == part && v.size() > tail.size() &&
             v.compare(v.size() - tail.size(), tail.size(), tail) == 0;
    });
    return n;
}

std::string last_of(const Journal& j, const std::string& part)
{
    std::string last;
    since_flow(j, [&](const std::string& k, const std::string& v) {
        if ((k == "write" || k == "rollback") && head_word(v) == part)
            last = k + " " + v;
    });
    return last;
}

std::string full_dir(const std::string& dir)
{
    std::string full = absolute_path(dir);
    return full.empty() ? dir : full;
}

std::string source_of(const Journal& j)
{
    std::string dir;
    since_flow(j, [&](const std::string& k, const std::string& v) { dir = k == "source" ? v : dir; });
    return dir;
}

bool put_from(const Journal& j, const std::string& dir, const std::string& part)
{
    std::string last, src;
    since_flow(j, [&](const std::string& k, const std::string& v) {
        if (k == "source") {
            src = v;
            last.clear();
        }
        if (k == "write" && head_word(v) == part)
            last = v;
    });
    return !src.empty() && src == full_dir(dir) && last == part + " ok";
}

std::string begin_sha(const Journal& j, const std::string& part)
{
    std::string sha;
    since_flow(j, [&](const std::string& k, const std::string& v) {
        if (k == "write" && v.rfind(part + " begin ", 0) == 0)
            sha = v.substr(part.size() + 7);
    });
    return sha;
}

const DX160Head* writer_row(const std::vector<uint8_t>& rec, const std::vector<DX160Head>& heads)
{
    std::vector<const DX160Head*> rows;
    for (const DX160Head& h : heads)
        if (h.kind == "writer" && h.len <= rec.size())
            rows.push_back(&h);
    std::sort(rows.begin(), rows.end(), [](const DX160Head* a, const DX160Head* b) { return a->len < b->len; });
    sig::Sha256 sum;
    uint64_t at = 0;
    for (const DX160Head* h : rows) {
        uint8_t d[32];
        sum.add(rec.data() + at, (size_t)(h->len - at));
        at = h->len;
        sum.peek(d);
        if (hex(d, sizeof d) == h->sha)
            return h;
    }
    return nullptr;
}

bool recovery_ours(const Journal& j, const DxStage& st, const std::vector<DX160Head>& heads)
{
    bool wrote = false, ours = st.held ||
                               (st.recovery.size() >= st.writer.size() &&
                                memcmp(st.recovery.data(), st.writer.data(), st.writer.size()) == 0) ||
                               writer_row(st.recovery, heads);
    since_flow(j, [&](const std::string& k, const std::string& v) {
        wrote = wrote || (k == "write" && head_word(v) == "recovery");
        ours = ours || (!wrote && k == "equal" && v == "recovery") ||
               (k == "left" && v == "recovery" && !st.recovery.empty());
    });
    return ours;
}

std::string unit_line(const std::string& folder, const std::string& key)
{
    std::string text, v;
    if (read_file(path_join(folder, "unit.txt"), text))
        for (const std::string& l : lines_of(text))
            if (head_word(l) == key && l.size() > key.size() + 1)
                v = l.substr(key.size() + 1);
    return v;
}

bool drop_set(const std::string& dir)
{
    std::vector<std::string> files;
    if (is_link(dir) || !list_dir(dir, files))
        return false;
    for (const std::string& f : files) {
        std::string name = f.size() > 5 && f.compare(f.size() - 5, 5, ".part") == 0 ? f.substr(0, f.size() - 5) : f;
        if (std::find(std::begin(kSetFiles), std::end(kSetFiles), name) != std::end(kSetFiles))
            remove_file(path_join(dir, f));
    }
    return remove_dir(dir);
}

uint32_t le32(const uint8_t* p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

bool second_of(const std::vector<uint8_t>& b, std::vector<uint8_t>& out)
{
    if (b.size() < 2048 || memcmp(b.data(), "ANDROID!", 8) != 0 || le32(&b[36]) != 2048)
        return false;
    auto pg = [](uint64_t n) { return (n + 2047) / 2048 * 2048; };
    uint64_t at = 2048 + pg(le32(&b[8])) + pg(le32(&b[16])), n = le32(&b[24]);
    if (at > b.size() || n > b.size() - at)
        return false;
    out.assign(b.begin() + at, b.begin() + at + n);
    return true;
}

struct RkDisk {
    Rkusb& rk;
    uint64_t base;
    RkError err;
};

bool rk_disk(void* arg, uint64_t off, uint64_t n, std::vector<uint8_t>& out)
{
    RkDisk& d = *(RkDisk*)arg;
    uint64_t first = off / kSector, last = (off + n + kSector - 1) / kSector;
    std::vector<uint8_t> b;
    auto sink = [&](const uint8_t* p, size_t k) {
        b.insert(b.end(), p, p + k);
        return true;
    };
    d.err = rk_each(d.rk, d.base + first, last - first, sink);
    if (!d.err.ok())
        return false;
    out.assign(b.begin() + (off - first * kSector), b.begin() + (off - first * kSector + n));
    return true;
}

bool mem_disk(void* arg, uint64_t off, uint64_t n, std::vector<uint8_t>& out)
{
    const std::vector<uint8_t>& b = *(const std::vector<uint8_t>*)arg;
    out.assign(b.begin() + off, b.begin() + (off + n));
    return true;
}

struct AdbDisk {
    Adb& a;
    std::string dev;
    const Stop& stop;
};

bool adb_disk(void* arg, uint64_t off, uint64_t n, std::vector<uint8_t>& out)
{
    AdbDisk& d = *(AdbDisk*)arg;
    return off % kSector == 0 && n % kSector == 0 &&
           od_read(d.a, "dd if=" + d.dev + " bs=512 skip=" + std::to_string(off / kSector) + " count=" +
                            std::to_string(n / kSector), (size_t)n, out, d.stop);
}

std::string system_fw(ExtRead read, void* arg, std::string& why)
{
    const std::string key = "ro.product.firmware=";
    Ext4 x{read, arg, part_len("system", 0)};
    std::string text, fw;
    if (!ext_open(x, false) || !ext_path(x, "/build.prop", kPropMax, text)) {
        why = x.why ? x.why : "build.prop did not read";
        return "";
    }
    for (const std::string& l : lines_of(text))
        if (fw.empty() && l.rfind(key, 0) == 0)
            fw = trimmed(l.substr(key.size()));
    if (fw_form(fw))
        return fw;
    why = "build.prop names no firmware";
    return "";
}

std::string stock_fw(const std::string& dir)
{
    for (const DX160Head& h : dx160_stock())
        if (!dir.empty() && file_sha(path_join(dir, "boot.img"), h.len) == h.sha)
            return h.fw;
    return "";
}

std::string set_name(const std::string& dir) { return dir.substr(dir.find_last_of("\\/") + 1); }

std::string set_day(const std::string& dir)
{
    std::string s = set_name(dir);
    s = s.substr(s.find('-') + 1);
    return stamp_form(s) ? s.substr(0, 4) + "-" + s.substr(4, 2) + "-" + s.substr(6, 2) : s;
}

std::string versions(const std::vector<DX160Head>& rows)
{
    std::vector<std::string> v;
    for (const DX160Head& h : rows)
        if (h.kind == "ibasso")
            v.push_back(h.fw);
    std::string s;
    for (size_t i = 0; i < v.size(); i++)
        s += (i == 0 ? "" : i + 1 == v.size() ? " and " : ", ") + v[i];
    return s;
}

}

std::vector<DX160Known> dx160_known(const std::string& data)
{
    std::vector<std::string> units;
    std::vector<DX160Known> out;
    if (!kDX160Ships || !unit_serials(data, units, nullptr))
        return out;
    std::sort(units.begin(), units.end());
    for (const std::string& n : units) {
        std::string path = path_join(unit_dir(data, n), kJournalFile);
        if (n.rfind(kDX160Prefix, 0) != 0 || !unit_key_ok(n) || !file_exists(path))
            continue;
        DX160Known k;
        Journal j;
        k.key = n;
        if (is_link(path)) {
            k.bad = "it is a link";
        } else if (j.open(path, k.bad, false)) {
            k.open = j.flow_open();
            k.cut = journal_broken(j) || (k.open && j.has("write"));
            k.serial = j.kept("serial");
            k.release = j.get("release");
            std::string f = j.flow();
            std::string run = f == "dx160-restore" ? "a restore of iBasso's firmware"
                              : f == "dx160-update" ? "an update"
                              : f.empty()           ? ""
                                                    : "an install";
            k.label = "iBasso DX160, storage ID ending " + n.substr(n.size() - 4) +
                      (run.empty() ? ", nothing done yet" : ", last used for " + run) +
                      (k.cut ? ", interrupted" : k.open ? ", unfinished" : "");
        } else if (k.bad.empty()) {
            k.bad = "it did not open";
        }
        out.push_back(k);
    }
    return out;
}

std::string dx160_cut(const std::string& data)
{
    for (const DX160Known& k : dx160_known(data))
        if (k.cut && sony_kept(data, head_word(k.release), kDX160Board))
            return k.release;
    return "";
}

void dx160_records(const std::string& data, UnitStatus& st)
{
    bool dx = st.state.rfind(kDX160Prefix, 0) == 0;
    for (const DX160Known& k : dx160_known(data)) {
        bool tie = !st.usb_serial.empty() && k.serial == st.usb_serial;
        if (dx && k.cut && (tie || st.state == "dx160-loader"))
            st.state = "dx160-broken";
        st.notes.push_back(k.key + ": " +
                           (k.bad.empty() ? k.label : "the installer's record did not read (" + k.bad + ")"));
    }
}

Flow::Step Flow::dx160_step(const Seen& s)
{
    dx_.on = true;
    dx_.bare_at = 0;
    if (dx_.boot_at)
        return dx_boot(s);
    bool loader = s.kind == UnitKind::DX160Loader;
    if (dx_.left_at && dx_.depart == "loader" && !loader) {
        if (dx_.gone || io_.clock.now_ms() + 1 - dx_.left_at >= kDX160WindowMs) {
            dx_.left_at = 0;
            return told(Outcome::Failed, "to_loader", flow_wrote() ? kDX160NotLoaderCut : kDX160NotLoader,
                        state_name());
        }
        wait_line(kDX160ToLoader);
        return again(kPollMs);
    }
    if (loader)
        dx_.left_at = 0;
    Step w;
    if (want_ == "install" && !dx_release(w))
        return w;
    if (s.kind == UnitKind::DX160Maskrom)
        return told(Outcome::Stopped, "maskrom", kDX160Maskrom, state_name());
    if (s.kind == UnitKind::DX160Android)
        return dx_android(s);
    if (s.kind == UnitKind::DX160Funeos && s.dev.iface(0xff, 0x42, 0x01))
        return dx_funeos(s);
    if (loader)
        return dx_loader(s);
    if (want_ == "install" && s.kind == UnitKind::DX160Funeos)
        own_unread(kUpNoDebug);
    show(Gate::DX160Loader, {kDX160PlayHold, s.kind == UnitKind::DX160Mtp ? kDX160AndroidAdb : kNoAdbNote});
    return again();
}

Flow::Step Flow::dx_none(const Seen& s)
{
    if (dx_.boot_at)
        return dx_boot(s);
    if (gate_ == Gate::Reconnect)
        return again(kPollMs);
    if (dx_.left_at) {
        dx_.gone = true;
        bool loader = dx_.depart == "loader";
        if (io_.clock.now_ms() + 1 - dx_.left_at < kDX160WindowMs) {
            wait_line(loader ? kDX160ToLoader : kDX160Restarts);
            return again(kPollMs);
        }
        dx_.left_at = 0;
        const char* text = !loader ? kDX160Lost : flow_wrote() ? kDX160NotLoaderCut : kDX160NotLoader;
        return told(Outcome::Failed, loader ? "to_loader" : "lost", text, state_name());
    }
    if (dx_.on && !bound_) {
        dx_.on = false;
        if (run_board() != Board::DX160)
            return again();
    }
    Step w;
    if (want_ == "install" && !dx_release(w))
        return w;
    if (io_.rk_bare && io_.rk_bare()) {
        DriverRun run = io_.ui.driver_run();
        if (dx_.staged && gate_ == Gate::Driver && run != DriverRun::None)
            return again(kPollMs);
        if (!dx_driver(w))
            return w;
        uint64_t t = io_.clock.now_ms() + 1;
        dx_.bare_at = dx_.bare_at && run != DriverRun::Runs ? dx_.bare_at : t;
        if (t - dx_.bare_at < kBindMs) {
            wait_line(kM500LoaderBack);
            return again(kPollMs);
        }
        return told(Outcome::Stopped, "driver", kDX160Replug, state_name());
    }
    dx_.bare_at = 0;
    dx_offer();
    show(s.others ? Gate::OtherBoard : Gate::DX160Loader, {kDX160PlayHold, kDX160EitherAdb});
    return again();
}

bool Flow::dx_offer()
{
    if (dx_.offered || bound_ || !kind_.empty())
        return false;
    dx_.offered = true;
    std::vector<DX160Known> known;
    for (const DX160Known& k : dx160_known(io_.data))
        if (k.bad.empty() && (want_ != "install" || k.open || k.cut))
            known.push_back(k);
    for (size_t i = 0; i < known.size(); i++)
        if (io_.ui.ask(i + 1 == known.size() ? Ask::LastUnit : Ask::Unit, fill(kDX160PickUnit, {known[i].label}))) {
            dx_.expect = known[i].key;
            io_.log.line("dx160 the run expects " + dx_.expect);
            return true;
        }
    return false;
}

bool Flow::dx_release(Step& w)
{
    if (dx_.checked)
        return true;
    const DX160Release* head = io_.release_dx160;
    if (!head && !io_.fetch_dx160) {
        w = told(Outcome::Failed, "release", fill(kA30NoRelease, {kDX160Board.file, io_.ui.release_folder()}),
                 state_name());
        return false;
    }
    std::string text = std::string("Checking ") + kDX160Board.file + ".";
    if (io_.release_say)
        io_.release_say(text);
    else
        wait_line(text);
    if (!head && !dx_.looked)
        dx_.cut = dx160_cut(io_.data);
    dx_.looked = true;
    auto take = [&] {
        std::string why = head ? release_check(head->dir, release_policy(), dx_.rel)
                               : io_.fetch_dx160(head_word(dx_.cut), dx_.rel);
        for (const DX160Head& h : dx_.rel.heads) {
            std::vector<uint8_t> img;
            std::string b = why.empty() && h.kind == "boot" ? dx160_boot(dx_.rel, h, img) : "";
            if (!b.empty())
                why = "the boot image for firmware " + h.fw + ": " + b;
        }
        if (why.empty())
            why = entry_read(dx_.rel, *dx_.rel.entry("logo"), dx_.logo);
        return why.empty() && dx_.logo.size() < kBmpHead ? "entry logo is under 54 bytes" : why;
    };
    std::string why = take();
    if (!why.empty() && !bound_ && !dx_.cut.empty() && !io_.ui.cancelled()) {
        io_.log.line(why);
        dx_.cut.clear();
        why = take();
    }
    if (!why.empty()) {
        io_.log.line(why);
        bool gone = !head && why == kNotListed;
        text = head                    ? fill(kA30ReleaseBad, {head->upt, why, rerun_word()})
               : !gone                 ? fill(kNotDownloaded, {why, io_.ui.retry(true)})
               : !io_.a105_why.empty() ? io_.a105_why
                                       : fill(kA30NoRelease, {kDX160Board.file, io_.ui.release_folder()});
        w = dx_exit(io_.ui.cancelled()         ? cancelled()
                    : gone && !dx_.cut.empty() ? dx_cut_stop(dx_.cut)
                                               : told(Outcome::Failed, "release", text, state_name()));
        return false;
    }
    dx_.checked = true;
    version_line(dx_.rel.version);
    return true;
}

bool Flow::dx_fw_ok(const std::string& fw, Step& w)
{
    std::string newest, known = versions(dx_.rel.heads);
    bool older = fw_form(fw);
    for (const DX160Head& h : dx_.rel.heads) {
        if (h.kind != "ibasso")
            continue;
        if (h.fw == fw)
            return true;
        older = older && fw_cmp(fw, h.fw) < 0;
        if (newest.empty() || fw_cmp(h.fw, newest) > 0)
            newest = h.fw;
    }
    io_.log.line("dx160 iBasso firmware " + journal_shown(fw) + " is in no ibasso row");
    if (!bound_ && !dx_.cut.empty() && dx_swap("", w))
        return false;
    w = told(Outcome::Stopped, "firmware",
             older ? fill(kDX160FwOld, {fw, newest}) : fill(kDX160FwUnknown, {journal_shown(fw), known}),
             state_name());
    return false;
}

bool Flow::dx_props(Adb& a, const Seen& s, Step& w)
{
    std::vector<std::string> l;
    if (!dx160_props(a, l)) {
        w = a.restarted() ? session_lost(s) : fail("Android on the player did not answer (" + a.error() + ").");
        return false;
    }
    reads_.push_back("dx160 android " + l[0] + " " + l[1] + " " + l[2] + " firmware " + l[3] + " build " + l[4] +
                     " debuggable " + l[5]);
    if (!dx160_model(l)) {
        show(Gate::NotDX160);
        w = again(kPollMs);
        return false;
    }
    dx_.fw = l[3];
    dx_.debuggable = l[5];
    dx_.serial = l[6];
    if (!l[6].empty())
        serial_ = l[6];
    if (want_ == "install" && !dx_fw_ok(l[3], w))
        return false;
    dx_.props = true;
    return true;
}

std::string Flow::dx_head(Adb& a, bool& refused)
{
    refused = false;
    std::string name = sh_text(a, "for u in /sys/class/block/mmcblk1p*/uevent; do grep -qx PARTNAME=resource \"$u\" "
                                  "&& sed -n 's/^DEVNAME=//p' \"$u\"; done");
    if (name.size() < 9 || name.rfind("mmcblk1p", 0) != 0 ||
        name.find_first_not_of("0123456789", 8) != std::string::npos)
        return "no one resource partition";
    std::string dev = (dx_.android ? "/dev/block/" : "/dev/") + name;
    uint64_t span = part_len(kResource, 0), head = 0;
    std::vector<uint8_t> b;
    Stop quit = [&] { return io_.ui.cancelled(); };
    if (!od_read(a, "dd if=" + dev + " bs=512 count=1", kSector, b, quit))
        return "its first block did not read";
    Rsce r;
    std::string why = rsce_head(b.data(), b.size(), span, head);
    if (why.empty() && !od_read(a, "dd if=" + dev + " bs=512 count=" + std::to_string(head / kSector), head, b, quit))
        return "its entry table did not read";
    if (why.empty())
        why = rsce_read(b.data(), b.size(), span, r);
    if (why.empty())
        why = rsce_logos(r);
    std::vector<uint8_t> at[2];
    for (size_t i = 0; i < 2 && why.empty(); i++) {
        const RsceEntry& e = r.entries[i ? r.kernel : r.logo];
        if (!od_read(a, "dd if=" + dev + " bs=512 skip=" + std::to_string(e.at / kSector) + " count=1", kSector, at[i],
                     quit))
            return e.name + " did not read";
    }
    if (why.empty())
        why = rsce_fit(r, at[0].data(), at[1].data(), dx_.logo.data(), dx_.logo.size(), dx_.logo.data(),
                       dx_.logo.size());
    refused = !why.empty();
    return why;
}

bool Flow::dx_reads(Adb& a, Step& w)
{
    std::string find = "for u in /sys/class/block/mmcblk1p*/uevent; do grep -qx PARTNAME=";
    auto dev = [&](const char* part) {
        if (dx_.android)
            return std::string("/dev/block/by-name/") + part;
        std::string n = sh_text(a, find + part + " \"$u\" && sed -n 's/^DEVNAME=//p' \"$u\"; done");
        return n.rfind("mmcblk1p", 0) == 0 && n.find_first_not_of("0123456789", 8) == std::string::npos ? "/dev/" + n
                                                                                                       : "";
    };
    std::vector<uint8_t> b;
    Stop quit = [&] { return io_.ui.cancelled(); };
    std::string meta = dev("metadata"), cache = dev("cache");
    dx_.key =
        !meta.empty() && od_read(a, "dd if=" + meta + " bs=1024 skip=1 count=1", 1024, b, quit) ? sb_key(b.data()) : "";
    if (!cache.empty() && od_read(a, "dd if=" + cache + " bs=1 skip=1128 count=16", 16, b, quit))
        dx_.cache = hex(b.data(), b.size());
    uint64_t n = 0;
    if (fb_number(sh_text(a, "cat /sys/block/mmcblk1/size"), n))
        dx_.emmc = n;
    std::string sys = want_ == "dx160-restore" ? dev("system") : "";
    if (!sys.empty()) {
        AdbDisk disk{a, sys, quit};
        std::string why, fw = system_fw(adb_disk, &disk, why);
        dx_sys(fw, why);
    }
    dx_.cid = sh_text(a, "cat /sys/block/mmcblk1/device/cid");
    if (dx_.cid.size() != 32 || dx_.cid.find_first_not_of("0123456789abcdef") != std::string::npos)
        dx_.cid.clear();
    if (lost()) {
        w = reconnect();
        return false;
    }
    dx_.why = dx_.key.empty() ? kDX160NoKey : "";
    bool refused = false;
    std::string why = dx_.why.empty() && want_ == "install" ? dx_head(a, refused) : "";
    if (refused)
        dx_.why = kDX160Logo;
    if (io_.ui.cancelled()) {
        w = cancelled();
        return false;
    }
    if (!why.empty())
        io_.log.line("dx160 resource " + why + (refused ? "" : "; the loader session reads it"));
    reads_.push_back("dx160 key " + (dx_.key.empty() ? std::string("unread") : dx_.key) + " emmc " +
                     std::to_string(dx_.emmc) + " cid " + dx_.cid);
    return true;
}

Flow::Step Flow::dx_android(const Seen& s)
{
    Adb a(usb_, io_.clock, io_.log);
    Step w;
    dx_.android = true;
    bool window = dx_.left_at && io_.clock.now_ms() + 1 - dx_.left_at < kDX160WindowMs;
    if (!adb_up(s, a, w, true))
        return window && w.kind == 2 && w.res.outcome == Outcome::Failed ? again(kPollMs) : w;
    if (sh_ok(a, "test -e /sbin/recovery")) {
        if (bound_ && flow_wrote())
            return dx_enter(a, true);
        wait_line(kDX160Recovery);
        return again(kPollMs);
    }
    if (!dx_.props && !dx_props(a, s, w))
        return w;
    std::string uid = sh_text(a, "id -u");
    if (!uid.empty()) {
        unread_ = 0;
        unanswered_ = 0;
    }
    uint64_t t = io_.clock.now_ms() + 1;
    if (!dx_.keyed && uid != "0") {
        if (dx_.root && window) {
            wait_line(kDX160Restarts);
            return again(kPollMs);
        }
        dx_.left_at = 0;
        if (dx_.root || dx_.debuggable != "1") {
            if (dx_.root)
                a.unroot();
            return told(Outcome::Stopped, "root", kDX160RootStop, state_name());
        }
        std::string r = a.root();
        if (!r.empty() && r.find("restarting") == std::string::npos)
            return told(Outcome::Stopped, "root", kDX160RootStop, state_name());
        a.close();
        dx_.root = true;
        dx_.left_at = t;
        gate_ = Gate::None;
        dx_.depart = "root";
        wait_line(kDX160Restarts);
        return again(kPollMs);
    }
    if (!dx_.keyed) {
        dx_.left_at = 0;
        if (!dx_reads(a, w))
            return w;
        dx_.keyed = true;
        dx_.head = "ibasso";
    }
    if (!dx_.bound && uid != "2000") {
        if (dx_.unroot && window) {
            wait_line(kDX160Restarts);
            return again(kPollMs);
        }
        dx_.left_at = 0;
        std::string r = a.unroot();
        bool plain = r.find("not running as root") != std::string::npos;
        if (!plain && (dx_.unroot || (!r.empty() && r.find("restarting") == std::string::npos)))
            return told(Outcome::Stopped, "root", kDX160KeptRoot, state_name());
        if (!plain) {
            a.close();
            dx_.unroot = true;
            dx_.left_at = t;
            gate_ = Gate::None;
            dx_.depart = "unroot";
            wait_line(kDX160Restarts);
            return again(kPollMs);
        }
    }
    if (!dx_.bound) {
        dx_.left_at = 0;
        if (!dx_.why.empty())
            return told(Outcome::Stopped, dx_.why == kDX160Logo ? "logo" : "storage_id", dx_.why, state_name());
        if (!dx_bind(s, w))
            return w;
    }
    if (!dx_asks(&a, w))
        return w;
    return dx_enter(a, true);
}

Flow::Step Flow::dx_funeos(const Seen& s)
{
    Adb a(usb_, io_.clock, io_.log);
    Step w;
    dx_.android = false;
    if (!adb_up(s, a, w, false))
        return w;
    std::string seq = sh_text(a, "cat /etc/funeos/seq");
    if (!seq.empty()) {
        unread_ = 0;
        unanswered_ = 0;
    }
    if (!dx_.keyed) {
        std::string board = dx160_board(a);
        if (!board.empty()) {
            unread_ = 0;
            unanswered_ = 0;
        }
        reads_.push_back("dx160 funeos board " + board + " seq " + seq);
        if (board != "dx160") {
            show(Gate::NotDX160);
            return again(kPollMs);
        }
        if (!dx_reads(a, w))
            return w;
        std::vector<DX160Known> known = dx160_known(io_.data);
        bool cut = std::any_of(known.begin(), known.end(),
                               [&](const DX160Known& k) { return k.cut && k.key == dx_.key; });
        if (want_ == "install" && !cut && (dx_.expect.empty() || dx_.key == dx_.expect)) {
            if (!dx_.cut.empty() && dx_swap("", w))
                return w;
            FuneosRead f = funeos_read(a);
            bool back = funeos_against(f, dx_.rel.seq) == Against::Newer && may_go_older(f.runs(), dx_.rel);
            Own own = back ? Own::No : own_ready(a, s, dx_.rel, kDX160Board);
            if (own != Own::No)
                return own_ask(a, s, own);
        }
        if (!dx_.why.empty())
            return told(Outcome::Stopped, dx_.why == kDX160Logo ? "logo" : "storage_id", dx_.why, state_name());
        dx_.keyed = true;
        dx_.head = "funeos";
    }
    if (!dx_.bound && !dx_bind(s, w))
        return w;
    if (want_ == "install" && !own_read_ && !own_version(funeos_read(a), dx_.rel, "", false, w))
        return w;
    if (!dx_asks(&a, w))
        return w;
    return dx_enter(a, false);
}

bool Flow::dx_bind(const Seen& s, Step& w)
{
    if (bound_ && dx_.key != key_) {
        io_.log.line("dx160 key " + dx_.key + " read, not this run's " + key_);
        w = told(Outcome::Stopped, "other_unit", kDX160OtherUnit, state_name());
        return false;
    }
    if (!dx_.expect.empty() && dx_.key != dx_.expect) {
        io_.log.line("dx160 key " + dx_.key + " read, the run expects " + dx_.expect);
        w = told(Outcome::Stopped, "other_unit", kDX160OtherChosen, state_name());
        return false;
    }
    std::string k = want_ == "dx160-restore" && !io_.folder.empty() ? unit_line(io_.folder, "key") : "";
    if (!other_set_ && unit_key_ok(k) && k != dx_.key) {
        other_set_ = true;
        io_.log.line(kSetLog + io_.folder, true);
    }
    if (!bound_ && !bind(dx_.key, w))
        return false;
    std::string base = base_folder();
    std::string bad;
    if (!base.empty() && holds_other(base, key_, &bad)) {
        const char* held = flow_wrote() ? kFolderOther : kA30OtherFolder;
        w = told(Outcome::Stopped, "folder", refusal(base, held, "dx160 ", bad), state_name());
        return false;
    }
    if (!begin(s, "", w))
        return false;
    if (!j_.add("run", run_id_ + " " + unix_text())) {
        w = journal_failed();
        return false;
    }
    if (dx_.root)
        j_.add("root", "sent");
    if (dx_.unroot)
        j_.add("unroot", "sent");
    dx_label("serial", dx_.serial);
    dx_label("cid", dx_.cid);
    dx_label("cache", dx_.cache);
    dx_label("emmc", dx_.emmc ? std::to_string(dx_.emmc) : "");
    dx_label("layout", dx_.layout);
    if (j_.broken()) {
        w = journal_failed();
        return false;
    }
    if (!dx_unit(w))
        return false;
    dx_.bound = true;
    return true;
}

void Flow::dx_label(const std::string& key, const std::string& value)
{
    if (!value.empty() && j_.kept(key) != value)
        j_.add(key, value);
}

bool Flow::dx_mode(Step& w)
{
    std::string open = j_.flow_open() ? j_.flow() : "", last = j_.flow(), line = j_.get("release");
    bool wrote = journal_broken(j_) || (!open.empty() && j_.has("write"));
    if (want_ == "dx160-restore") {
        if (open == "dx160-restore")
            kind_ = open;
        else
            start_flow("dx160-restore");
        return true;
    }
    if (wrote && last == "dx160-restore") {
        w = told(Outcome::Stopped, "restore_cut", fill(kDX160RestoreCut, {io_.ui.restore_ibasso(false)}),
                 state_name());
        return false;
    }
    if (wrote) {
        if (head_word(line) != dx_.rel.sha_hex) {
            if (line.empty() || !dx_swap(line, w))
                w = dx_cut_stop(line);
            return false;
        }
        if (!dx_.cut.empty())
            note(fill(kPinKept, {dx_.rel.version}));
        kind_ = "dx160-resume";
        return true;
    }
    if (!dx_.cut.empty() && dx_swap("", w))
        return false;
    if (dx_.head == "unknown") {
        w = told(Outcome::Stopped, "unknown_head", fill(kDX160StockUnknown, {versions(dx_.rel.heads)}),
                 state_name());
        return false;
    }
    std::string mode = dx_.head == "funeos" ? "dx160-update" : "dx160-install";
    std::string want = dx_.rel.sha_hex + " " + dx_.rel.version + " " + std::to_string(dx_.rel.seq);
    if (open == mode && line == want) {
        kind_ = open;
        return true;
    }
    if (!open.empty())
        j_.add("stop", "stale");
    start_flow(mode);
    return true;
}

bool Flow::dx_swap(const std::string& line, Step& w)
{
    if (io_.release_dx160)
        return false;
    usb_.close();
    dx_.cut = line;
    dx_.checked = dx_.props = dx_.reset = false;
    w = now();
    return true;
}

Flow::Step Flow::dx_cut_stop(const std::string& line)
{
    std::string v = line.substr(std::min(line.size(), head_word(line).size() + 1));
    return told(Outcome::Stopped, "other_release",
                fill(kDX160CutRelease,
                     {journal_shown(head_word(v)), io_.ui.release_folder(), io_.ui.restore_ibasso(false)}),
                state_name());
}

bool Flow::dx_battery(Adb* a, Step& w)
{
    if (!a) {
        if (dx_.battery || asked_now(j_, "battery"))
            return true;
        if (!io_.ui.ask(Ask::Battery, fill(kDX160BatteryAsk, {std::to_string(kBatteryMin)}))) {
            w = dx_exit(dx_stop("battery", kA30Charge));
            return false;
        }
        if (!j_.add("asked", "battery")) {
            w = journal_failed();
            return false;
        }
        return true;
    }
    if (dx_.battery)
        return true;
    std::string out, level;
    int rc = -1;
    std::string cmd = dx_.android ? "dumpsys battery" : "cat /sys/class/power_supply/rk-bat/capacity";
    bool ran = sh(*a, cmd, out, rc) && rc == 0;
    for (const std::string& l : lines_of(out)) {
        std::string t = trimmed(l);
        if (!dx_.android && level.empty())
            level = t;
        if (dx_.android && t.rfind("level:", 0) == 0)
            level = trimmed(t.substr(6));
    }
    if (!battery_ok(ran ? battery_level(level) : -1, cmd + ": " + (ran ? level : "exit " + std::to_string(rc)), w))
        return false;
    dx_.battery = true;
    return true;
}

bool Flow::dx_asks(Adb* a, Step& w)
{
    bool install = kind_ == "dx160-install", update = kind_ == "dx160-update", android = a && dx_.android;
    if (!dx_battery(a, w))
        return false;
    if (kind_ == "dx160-restore")
        return dx_restore_asks(w);
    std::string ch = j_.get("choices");
    if (install && ch.empty()) {
        Choices c;
        c.folder = folder_;
        uint64_t emmc = 0;
        c.dx160 = true;
        for (const char* p : kStockParts)
            c.dx160_small += part_len(p, 0);
        if (fb_number(j_.kept("emmc"), emmc) && emmc)
            c.dx160_all = part_len(kUserdata, emmc) + c.dx160_small;
        std::vector<std::string> notes;
        if (!android)
            notes.push_back(kDX160NoFiles);
        if (!io_.ui.choose(c, notes)) {
            w = dx_exit(cancelled());
            return false;
        }
        std::string chosen = c.folder.empty() ? "" : absolute_path(c.folder);
        io_.log.add_folder(chosen.empty() ? c.folder : chosen);
        if (!c.folder.empty() && chosen.empty()) {
            w = dx_exit(stop("folder", fill(kFolderNoPath, {c.folder, upper_first(io_.ui.other_folder(true))})));
            return false;
        }
        std::string bad;
        if (!chosen.empty() && holds_other(chosen, key_, &bad)) {
            w = dx_exit(stop("folder", refusal(chosen, kA30OtherFolder, "dx160 ", bad)));
            return false;
        }
        if (!chosen.empty() && chosen != absolute_path(folder_)) {
            folder_ = chosen;
            j_.set_folder(folder_);
        }
        if (file_exists(path_join(folder_, "internal.txt"))) {
            std::string sub = utc_stamp(io_.clock.unix_s());
            j_.add("backup_sub", sub);
            folder_ = path_join(folder_, sub);
        }
        j_.add("choices", std::string(c.internal && android ? "on" : "off") + " " + part_set_name(c.parts));
        w = j_.broken() ? journal_failed() : now();
        return false;
    }
    bool internal = ch.rfind("on ", 0) == 0;
    if (install && internal && !android && !j_.has("internal")) {
        note(kDX160NoFiles);
        j_.add("choices", "off " + ch.substr(3));
        internal = false;
    }
    if ((install || update) && !j_.has("space")) {
        std::string why;
        if (install && internal && !walked_) {
            wait_line("Reading the player's internal storage.");
            if (!walk_internal(*a, w))
                return false;
        }
        uint64_t need = kSpaceSpare + (internal ? total_bytes(walk_) : 0), emmc = 0;
        fb_number(j_.kept("emmc"), emmc);
        for (const std::string& p : update ? names(kBeforeParts) : names(kStockParts))
            need += part_len(p, 0);
        std::string stock = update ? dx_set_dir("stock") : "", list, listed;
        uint64_t had = 0;
        if (!stock.empty() && !is_link(stock) && read_file(path_join(stock, "stock.sha256"), list))
            listed = list_sha(list, "recovery.img", had);
        if (!stock.empty() && (listed.empty() || had != part_len("recovery", 0) ||
                               sha256_file(path_join(stock, "recovery.img")) != listed))
            need += part_len("recovery", 0);
        if (install && ch.size() > 4 && ch.compare(ch.size() - 4, 4, " all") == 0)
            need += part_len(kUserdata, emmc);
        bool read = false;
        if (!space_gate(need, read, why)) {
            std::string other = upper_first(io_.ui.other_folder(true));
            w = read ? again(kSpaceMs) : dx_exit(stop("folder", fill(kA30RoomFirst, {folder_, why, other})));
            return false;
        }
        j_.add("space", "ok");
    }
    if (install && internal && !j_.has("internal")) {
        Step c = copy_internal(*a);
        if (c.kind != 1) {
            w = c;
            return false;
        }
    }
    if (install && !j_.has("internal"))
        j_.add("internal", "skip");
    if (install && !asked_now(j_, "erase")) {
        if (!io_.ui.ask(Ask::Erase, internal ? kDX160EraseAsk : kDX160EraseNoFiles)) {
            w = dx_exit(cancelled());
            return false;
        }
        j_.add("asked", "erase");
    }
    if (j_.broken()) {
        w = journal_failed();
        return false;
    }
    return true;
}

bool Flow::dx_restore_asks(Step& w)
{
    if (dx_.dir.empty()) {
        bool chosen = !io_.folder.empty();
        std::string fw = !dx_.sys.empty() ? dx_.sys : dx_.fw.empty() ? j_.kept("fw") : dx_.fw;
        std::string k = chosen ? unit_line(io_.folder, "key") : "";
        std::string sub = chosen ? unit_line(io_.folder, "set") : "", row, lacks, unfit;
        std::string named = unit_key_ok(k) && sub_form(sub) ? path_join(io_.folder, sub) : "";
        std::vector<std::string> dirs = {dx_set_dir("stock")};
        if (!named.empty())
            dirs.push_back(named);
        size_t old = dirs.size();
        for (auto it = j_.lines().rbegin(); it != j_.lines().rend() && !dx_.sys.empty(); ++it) {
            std::string d;
            if (it->first == "stock" && set_parse(it->second, d) &&
                std::find(dirs.begin(), dirs.end(), d) == dirs.end())
                dirs.push_back(d);
        }
        for (size_t i = 0; i < dirs.size() && dx_.dir.empty(); i++) {
            bool other = i == 1 && i < old && k != key_;
            DxStage st;
            st.dir = dirs[i];
            st.list = "stock.sha256";
            row = stock_fw(st.dir);
            std::string why = "no backup is named";
            if (!dx_.sys.empty() && !row.empty() && row != dx_.sys) {
                why = "it holds firmware " + row + ", the player's system partition " + dx_.sys;
                unfit = unfit.empty() ? fill(kDX160SetOtherFw, {st.dir, row, dx_.sys}) : unfit;
            } else if (!st.dir.empty()) {
                why = dx_rehash(st, other ? names(kSmallParts) : names(kStockParts));
            }
            if (why.empty() && (row.empty() || (other && row != fw)))
                why = row.empty() ? "its boot is no known iBasso firmware" : "it is another firmware";
            std::string from, sha;
            std::vector<uint8_t> rec;
            if (why.empty() && sum_of(st.saved, "recovery").empty() &&
                !put_from(j_, st.dir, "recovery") && !dx_recovery(from, rec, sha)) {
                why = "it holds no recovery.img";
                lacks = dx_lacks(st.dir, from);
            }
            io_.log.line("dx160 restore set " + (st.dir.empty() ? std::string("none") : st.dir) + ": " +
                         (why.empty() ? "checks, iBasso firmware " + row : why));
            if (!why.empty())
                continue;
            dx_.dir = st.dir;
            dx_.set_fw = row;
            dx_.other = other;
            dx_.older = i >= old;
            dx_.newest = dirs[0];
        }
        if (dx_.dir.empty()) {
            w = dx_exit(dx_stop("no_set", !lacks.empty() ? lacks : !unfit.empty() ? unfit : kDX160NoSet));
            return false;
        }
        if (dx_.other && !asked_now(j_, "other_set")) {
            if (!io_.ui.ask(Ask::Restore, fill(kDX160OtherSet, {k.substr(k.size() - 4)}))) {
                w = dx_exit(cancelled());
                return false;
            }
            j_.add("asked", "other_set");
        }
        if (dx_.other)
            dx_label("fw", row);
    }
    std::string yes = "restore " + set_name(dx_.dir);
    if (!asked_now(j_, yes)) {
        bool image = !dx_.other && file_exists(path_join(dx_.dir, "userdata.img"));
        std::string text = kDX160RestoreAsk, top, sub, copy;
        for (const auto& l : j_.lines()) {
            if (l.first == "flow")
                sub.clear();
            if (l.first == "folder")
                top = l.second;
            if (l.first == "backup_sub")
                sub = l.second;
            if (l.first == "internal" && l.second.rfind("done", 0) == 0)
                copy = path_join(sub.empty() ? top : path_join(top, sub), "internal");
        }
        if (!image && !copy.empty())
            text += " " + fill(kDX160CopyBack, {copy});
        if (dx_.older)
            text += " " + fill(kDX160OlderSet, {dx_.newest, set_day(dx_.dir), dx_.dir});
        if (dx_.older && image)
            text += std::string(" ") + kDX160OlderStorage;
        if (!io_.ui.ask(Ask::Restore, text)) {
            w = dx_exit(cancelled());
            return false;
        }
        j_.add("asked", yes);
    }
    if (j_.broken()) {
        w = journal_failed();
        return false;
    }
    return true;
}

bool Flow::dx_driver(Step& w)
{
    if (!io_.rk_inf || !dx_.inf.empty())
        return true;
    dx_.inf = io_.rk_inf();
    if (!dx_.inf.empty()) {
        drop(Gate::Driver);
        return true;
    }
    dx_.staged = true;
    UsbDevice d;
    d.vid = kRockVid;
    d.pid = kRockLoaderPid;
    d.bcd_usb = 0x0201;
    d.ifaces.push_back({0, 0xff, 0x06, 0x05});
    no_driver(d);
    w = again(kPollMs);
    return false;
}

FlowResult Flow::dx_end(FlowResult r)
{
    if (dx_.staged && dx_.inf.empty())
        dx_.inf = io_.rk_inf();
    if (!dx_.inf.empty())
        io_.log.line("driver: the loader mode package is " + dx_.inf + "; it serves every Rockchip device in loader "
                     "mode (2207:330a) on this computer, its certificate stays in the Root and TrustedPublisher "
                     "stores, and it goes by Device Manager, or by pnputil /delete-driver " + dx_.inf +
                     " /uninstall from an administrator's prompt");
    if (dx_.staged && !dx_.inf.empty())
        r.state += "\n" + fill(kDX160Package, {dx_.inf});
    return r;
}

Flow::Step Flow::dx_enter(Adb& a, bool android)
{
    Step w;
    if (!dx_driver(w))
        return w;
    if (!j_.has("to_loader") && !j_.add("to_loader"))
        return journal_failed();
    if (!android) {
        if (!unit_lock(a, w))
            return w;
        std::string got = loader_word(a);
        io_.log.line("dx160 loader word: " + got);
        if (got != "sent") {
            unit_unlock(a);
            if (got == "nodir") {
                present(Gate::DX160Loader, kDX160PlayHold);
                return again(kPollMs);
            }
            return dx_stop("to_loader", flow_wrote() ? kDX160NotLoaderCut : kDX160NotLoader);
        }
        lock_owner_.clear();
        a.close();
    } else {
        a.reboot_loader();
    }
    dx_.left_at = io_.clock.now_ms() + 1;
    gate_ = Gate::None;
    dx_.depart = "loader";
    dx_.gone = false;
    wait_line(kDX160ToLoader);
    return again();
}

Flow::Step Flow::dx_loader(const Seen& s)
{
    Step w;
    dx_.loader = true;
    if (!dx_.bound)
        return dx_head_session(s);
    if (kind_ == "dx160-restore" && !dx_.sys_read) {
        Rkusb rk(usb_, io_.clock, io_.log);
        if (!dx_open(rk, s, w) || !dx_sys_loader(rk, w))
            return dx_close(rk, w);
        rk.close();
        return now();
    }
    if (!dx_asks(nullptr, w))
        return w;
    if (!j_.has("to_loader") && !j_.add("to_loader"))
        return journal_failed();
    return dx_session(s);
}

void Flow::dx_sys(const std::string& fw, const std::string& why)
{
    io_.log.line("dx160 the player's system partition: " +
                 (fw.empty() ? why + ", so its firmware does not count" : "iBasso firmware " + fw));
    if (fw.empty())
        return;
    dx_.sys = fw;
    if (dx_.set_fw != fw)
        dx_.dir.clear();
}

bool Flow::dx_sys_loader(Rkusb& rk, Step& w)
{
    RkDisk disk{rk, part_of("system").start, RkError()};
    std::string why, fw = system_fw(rk_disk, &disk, why);
    if (!disk.err.ok() && (rk.cut() || lost())) {
        w = dx_rk_fail(rk, disk.err, "system");
        return false;
    }
    dx_sys(fw, disk.err.ok() ? why : rk_error_text(disk.err));
    dx_.sys_read = true;
    return true;
}

Flow::Step Flow::dx_head_session(const Seen& s)
{
    Rkusb rk(usb_, io_.clock, io_.log);
    Step w;
    if (!dx_open(rk, s, w))
        return dx_close(rk, w);
    dx_.head = "unknown";
    if (want_ == "install") {
        std::vector<uint8_t> boot;
        RkError e = dx_read(rk, part_of("boot").start, part_of("boot").size, boot);
        if (!e.ok())
            return dx_close(rk, dx_rk_fail(rk, e, "boot"));
        if (const DX160Head* h = dx160_head_of(boot.data(), boot.size(), dx_.rel.heads)) {
            dx_.head = h->kind;
            dx_.fw = h->fw;
        }
        io_.log.line("dx160 head session: boot reads as " + dx_.head + (dx_.head == "unknown" ? "" : " " + dx_.fw));
        if (dx_.head == "unknown" && held_boot(boot)) {
            std::vector<uint8_t> rec;
            e = dx_read(rk, part_of("recovery").start, kRkRecoveryMax / kSector, rec);
            if (!e.ok())
                return dx_close(rk, dx_rk_fail(rk, e, "recovery"));
            const DX160Head* h = writer_row(rec, dx_.rel.heads);
            io_.log.line("dx160 head session: boot's first sector is zero, recovery holds " +
                         (h ? "the writer of firmware " + h->fw + ", so the head is funeOS's"
                            : std::string("no writer a row lists")));
            if (h) {
                dx_.head = "funeos";
                dx_.fw = h->fw;
            }
        }
    }
    if (want_ == "dx160-restore" && !dx_sys_loader(rk, w))
        return dx_close(rk, w);
    dx_.keyed = true;
    if (!bound_ && !bind(dx_.key, w))
        return dx_close(rk, w);
    std::string last = j_.flow();
    if (want_ == "install" && !j_.flow_open() && (last == "dx160-install" || last == "dx160-update") &&
        j_.has("done") && !j_.has("seen") && head_word(j_.get("release")) == dx_.rel.sha_hex) {
        if (j_.has("reboot")) {
            j_.add("seen", "loader");
            rk.close();
            return told(Outcome::Failed, "not_started",
                        fill(kDX160BackInLoader, {rerun_word(), io_.ui.restore_ibasso(false)}), state_name());
        }
        RkError r = rk.reset();
        lost_at_ = usb_.lost;
        rk.close();
        if (r.ok())
            j_.add("reboot");
        dx_.boot_at = io_.clock.now_ms() + 1;
        dx_.wait = kDX160Starts;
        wait_line(kDX160Starts);
        return again();
    }
    if (want_ == "install" && dx_.head == "unknown" && !j_.flow_open() &&
        (last == "dx160-install" || last == "dx160-update") && j_.has("done")) {
        io_.log.line("dx160 head session: this player's journal last finished a write of funeOS, so its boot is "
                     "taken as funeOS's");
        dx_.head = "funeos";
    }
    if (!dx_bind(s, w))
        return dx_close(rk, w);
    rk.close();
    return now();
}

bool Flow::dx_open(Rkusb& rk, const Seen& s, Step& w)
{
    dx_.reset = false;
    dx_.words = "";
    RkError e = rk.open(s.dev);
    if (e.ok() && dx_.staged && dx_.inf.empty()) {
        dx_.inf = io_.rk_inf();
        drop(Gate::Driver);
    }
    if (!e.ok() && e.status == RkStatus::Usb && !rk.cut()) {
        w = open_failed(e.usb, s.dev, e.step);
        return false;
    }
    if (e.status == RkStatus::Interface) {
        w = told(Outcome::Stopped, "layout", kDX160Layout, state_name());
        return false;
    }
    std::vector<uint8_t> parm, sb;
    if (e.ok())
        e = rk.layout(parm);
    if (e.status == RkStatus::Layout) {
        dx_.reset = rk.parm();
        std::string text = std::string(kDX160Layout) + (rk.parm() ? "" : std::string(" ") + kDX160Replug);
        w = told(Outcome::Stopped, "layout", text, state_name());
        return false;
    }
    if (e.ok())
        e = dx_read(rk, part_of("metadata").start + 2, 2, sb);
    if (!e.ok()) {
        w = dx_rk_fail(rk, e, "storage");
        return false;
    }
    dx_.reset = true;
    std::string key = sb_key(sb.data()), want = bound_ ? key_ : dx_.expect;
    if (key.empty()) {
        w = told(Outcome::Stopped, "storage_id", kDX160NoKey, state_name());
        return false;
    }
    if (!want.empty() && key != want) {
        dx_.reset = false;
        io_.log.line("dx160 key " + key + " read in loader mode, not " + want);
        w = told(Outcome::Stopped, "other_unit", bound_ ? kDX160OtherUnit : kDX160OtherChosen, state_name());
        return false;
    }
    dx_.key = key;
    dx_.emmc = rk.emmc();
    dx_.layout = sha_of(parm.data(), parm.size());
    if (bound_) {
        dx_label("emmc", std::to_string(dx_.emmc));
        dx_label("layout", dx_.layout);
    }
    return true;
}

Flow::Step Flow::dx_rk_fail(Rkusb& rk, const RkError& e, const std::string& what)
{
    if (lost())
        return reconnect();
    if (e.status == RkStatus::Stopped)
        return cancelled();
    if (rk.cut())
        return told(Outcome::Failed, "lost", fill(kDX160Framing, {rk_error_text(e)}), state_name());
    io_.log.line("dx160 the player's " + what + " did not read: " + rk_error_text(e));
    return told(Outcome::Stopped, "read", fill(flow_wrote() ? kDX160ReadCut : kDX160ReadFailed, {rk_error_text(e)}),
                state_name());
}

Flow::Step Flow::dx_close(Rkusb& rk, Step w)
{
    bool sound = !rk.cut() && !lost(), done = w.kind == 2 && w.res.outcome == Outcome::Done && j_.has("done");
    bool reset = sound && dx_.reset && (done || !journal_broken(j_));
    if (reset) {
        RkError r = rk.reset();
        lost_at_ = usb_.lost;
        reset = r.ok();
        if (reset && bound_)
            j_.add("reboot");
    }
    rk.close();
    if (!done || !reset)
        return w;
    bool restore = j_.flow() == "dx160-restore";
    dx_.boot_at = io_.clock.now_ms() + 1;
    dx_.note = w.res.text;
    dx_.wait = fill(kDX160Restarting, {restore ? "Android" : "funeOS"});
    wait_line(dx_.wait);
    return again();
}

Flow::Step Flow::dx_exit(Step w)
{
    if (dx_.loader)
        dx_leave();
    return w;
}

Flow::Step Flow::dx_stop(const std::string& code, const std::string& text)
{
    return flow_wrote() ? told(Outcome::Stopped, code, text, state_name()) : stop(code, text);
}

void Flow::dx_leave()
{
    if (!dx_.loader || dx_.boot_at)
        return;
    for (const UsbDevice& d : usb_.list()) {
        if (unit_kind(d) != UnitKind::DX160Loader)
            continue;
        Rkusb rk(usb_, io_.clock, io_.log);
        Seen s;
        s.dev = d;
        Step w;
        if (dx_open(rk, s, w) && !journal_broken(j_) && rk.reset().ok() && bound_)
            j_.add("reboot");
        lost_at_ = usb_.lost;
        rk.close();
        return;
    }
}

Flow::Step Flow::dx_session(const Seen& s)
{
    Rkusb rk(usb_, io_.clock, io_.log);
    Step w;
    if (dx_open(rk, s, w)) {
        dx_.loader = false;
        w = kind_ == "dx160-restore" ? dx_restore(rk) : kind_ == "dx160-resume" ? dx_resume(rk) : dx_work(rk);
    }
    return dx_close(rk, w);
}

RkError Flow::dx_read(Rkusb& rk, uint64_t lba, uint64_t n, std::vector<uint8_t>& out)
{
    out.clear();
    out.reserve((size_t)(n * kSector));
    bool can = !j_.has("write") && !journal_broken(j_);
    auto sink = [&](const uint8_t* p, size_t k) {
        if (can && io_.ui.cancelled())
            return false;
        out.insert(out.end(), p, p + k);
        dx_tick(k);
        return true;
    };
    return rk_each(rk, lba, n, sink);
}

RkError Flow::dx_sums(Rkusb& rk, const std::string& part, std::vector<uint64_t> at, Sums& out)
{
    std::sort(at.begin(), at.end());
    at.erase(std::unique(at.begin(), at.end()), at.end());
    std::vector<std::unique_ptr<sig::Sha256>> h;
    for (size_t i = 0; i < at.size(); i++)
        h.push_back(std::make_unique<sig::Sha256>());
    uint64_t n = 0;
    bool can = !j_.has("write") && !journal_broken(j_);
    auto sink = [&](const uint8_t* p, size_t k) {
        if (can && io_.ui.cancelled())
            return false;
        for (size_t i = 0; i < at.size(); i++)
            if (n < at[i])
                h[i]->add(p, (size_t)std::min<uint64_t>(k, at[i] - n));
        n += k;
        dx_tick(k);
        return true;
    };
    const RkPart& r = part_of(part.c_str());
    RkError e = rk_each(rk, r.start, (at.back() + kSector - 1) / kSector, sink);
    for (size_t i = 0; e.ok() && i < at.size(); i++) {
        uint8_t d[32];
        h[i]->end(d);
        out.push_back({part + " " + std::to_string(at[i]), hex(d, sizeof d)});
    }
    return e;
}

void Flow::dx_tick(uint64_t n)
{
    io_.ui.tick();
    dx_.done += n;
    uint64_t t = io_.clock.now_ms() + 1;
    if (!*dx_.words || (dx_.said && t - dx_.said < kTickMs))
        return;
    dx_.said = t;
    wait_line(fill(dx_.words, {std::to_string(dx_.done / kMb), std::to_string(std::max(dx_.done, dx_.total) / kMb)}));
}

bool Flow::dx_unit(Step& w)
{
    const char* const keys[] = {"serial", "cid", "cache", "layout", "set"};
    std::string text = "key " + key_ + "\n", dir = dx_set_dir("stock"), base = j_.folder(), old;
    std::string path = path_join(base, "unit.txt");
    std::vector<std::string> v;
    for (size_t i = 0; i + 1 < std::size(keys); i++)
        v.push_back(j_.kept(keys[i]));
    bool here = !dir.empty() && !base.empty() && absolute_path(dir_of(dir)) == absolute_path(base);
    v.push_back(here ? dir.substr(dir_of(dir).size() + 1) : "");
    if (read_file(path, old)) {
        std::string had;
        for (const std::string& l : lines_of(old))
            if (head_word(l) == "key")
                had = l.size() > 4 ? l.substr(4) : "";
        if (had != key_) {
            io_.log.line("dx160 " + path + " names " + (had.empty() ? "no player" : "another player") +
                         "; it stays as it is");
            return true;
        }
        for (const std::string& l : lines_of(old)) {
            std::string k = head_word(l), val = l.size() > k.size() ? l.substr(k.size() + 1) : "";
            for (size_t i = 0; i < v.size(); i++)
                if (k == keys[i] && v[i].empty())
                    v[i] = val;
        }
    }
    for (size_t i = 0; i < v.size(); i++)
        if (!v[i].empty())
            text += std::string(keys[i]) + " " + v[i] + "\n";
    bool refused = false;
    if (!base.empty() && make_dirs(base, true, base == default_folder(key_) ? Found::Own : Found::Keep, &refused) &&
        write_file(path, text, true))
        return true;
    io_.log.line("dx160 cannot write " + path + (refused ? " (owner only refused)" : ""));
    if (kind_ == "dx160-restore")
        return true;
    std::string other = io_.ui.other_folder(true);
    bool wrote = flow_wrote();
    w = told(Outcome::Stopped, "folder",
             refused ? fill(wrote ? kFolderSaveDenied : kA30SaveDenied, {path, upper_first(other)})
                     : fill(wrote ? kFolderSaveFailed : kA30SaveFailed, {path, other}),
             state_name());
    return false;
}

std::string Flow::dx_set_dir(const std::string& key) const
{
    std::string dir, d;
    for (const auto& l : j_.lines())
        if (l.first == key && set_parse(l.second, d))
            dir = d;
    return dir;
}

std::string Flow::dx_known() const { return versions(dx_.rel.heads); }

void Flow::dx_cleanup()
{
    std::vector<std::string> items;
    std::string base = j_.folder();
    if (base.empty() || !list_dir(base, items))
        return;
    SetDrop d = dx_sets();
    for (const std::string& n : items) {
        std::string dir = path_join(base, n), full = absolute_path(dir);
        bool made = false, named = false, before = false;
        for (const auto& l : j_.lines()) {
            made = made || (l.first == "sub" && !full.empty() && absolute_path(l.second) == full);
            named = named || ((l.first == "stock" || l.first == "keep" || l.first == "recovery") &&
                              d.name(l.second) == n);
            before = before || (l.first == "before" && d.name(l.second) == n);
        }
        if (!sub_form(n) || named || (before && before_mine(d, n)) || is_link(dir))
            continue;
        if (!made)
            io_.log.line("dx160 the set " + dir + " stays: this player's journal did not make it");
        else if (before)
            drop_before(d, n);
        else
            io_.log.line(drop_set(dir) ? "dx160 removed the unsaved set " + dir
                                       : "dx160 the unsaved set " + dir + " stays: it holds other files");
    }
}

SetDrop Flow::dx_sets() const
{
    SetDrop d;
    std::vector<std::string> units;
    d.folder = j_.folder();
    d.tag = "dx160 ";
    d.form = sub_form;
    d.name = [](const std::string& v) {
        std::string dir;
        return set_parse(v, dir) ? dir.substr(dir.find_last_of("\\/") + 1) : std::string();
    };
    d.drop = drop_set;
    if (unit_serials(io_.data, units, nullptr))
        for (const std::string& n : units)
            if (n.rfind(kDX160Prefix, 0) == 0 && unit_key_ok(n))
                d.others.push_back(n);
    return d;
}

std::string Flow::dx_rehash(DxStage& st, const std::vector<std::string>& parts) const
{
    std::string text;
    st.saved.clear();
    if (is_link(st.dir) || !read_file(path_join(st.dir, st.list), text))
        return "the " + st.list + " in that folder did not read";
    for (const std::string& p : parts) {
        uint64_t n = 0;
        std::string sha = list_sha(text, p + ".img", n), read;
        since_flow(j_, [&](const std::string& k, const std::string& v) {
            if (k == "read" && head_word(v) == p)
                read = v;
            if (k == "left" && v == p)
                read.clear();
        });
        if (p == "recovery" && sha.empty() && !n && read.empty())
            continue;
        if (sha.empty() || n != part_len(p, 0))
            return "the " + st.list + " in that folder has no complete entry for " + p + ".img";
        if (sha256_file(path_join(st.dir, p + ".img")) != sha)
            return "the " + p + ".img in that folder does not match " + st.list;
        if (!read.empty() && read != p + " " + std::to_string(n) + " " + sha)
            return "the " + p + ".img in that folder differs from what the installer read from the player";
        st.saved.push_back({p, sha});
    }
    return "";
}

bool Flow::dx_save(Rkusb& rk, const std::string& dir, const std::vector<std::string>& parts, const std::string& list,
                   Sums& sums, Step& w)
{
    uint64_t emmc = rk.emmc();
    std::string text;
    dx_.words = kA30Copying;
    dx_.done = dx_.said = dx_.total = 0;
    for (const std::string& p : parts)
        dx_.total += 2 * part_len(p, emmc);
    auto failed = [&](const std::string& path) {
        drop_set(dir);
        w = told(Outcome::Stopped, "folder", fill(kA30SaveFailed, {path, io_.ui.other_folder(true)}), state_name());
        return false;
    };
    if (!make_dirs(dir, true, Found::Fresh)) {
        w = told(Outcome::Stopped, "folder", fill(kA30SaveFailed, {dir, io_.ui.other_folder(true)}), state_name());
        return false;
    }
    if (!j_.add("sub", dir)) {
        drop_set(dir);
        w = journal_failed();
        return false;
    }
    for (const std::string& p : parts) {
        if (io_.ui.cancelled()) {
            drop_set(dir);
            w = cancelled();
            return false;
        }
        uint64_t n = part_len(p, emmc), lba = part_of(p.c_str()).start;
        std::string img = path_join(dir, p + ".img"), tmp = img + ".part", rows;
        FILE* f = open_owner(tmp);
        if (!f)
            return failed(img);
        sig::Sha256 whole;
        std::vector<uint8_t> a, b;
        bool ok = true;
        for (uint64_t at = 0, i = 0; at < n; at += kPartChunk, i++) {
            uint64_t len = std::min<uint64_t>(kPartChunk, n - at);
            RkError e = dx_read(rk, lba + at / kSector, len / kSector, a);
            if (e.ok())
                e = dx_read(rk, lba + at / kSector, len / kSector, b);
            if (!e.ok() || a != b) {
                fclose(f);
                drop_set(dir);
                if (e.ok())
                    io_.log.line("dx160 " + p + " read differently twice at byte " + std::to_string(at));
                w = e.ok() ? told(Outcome::Stopped, "read_twice", kDX160ReadTwice, state_name())
                           : dx_rk_fail(rk, e, p);
                return false;
            }
            whole.add(a.data(), a.size());
            ok = ok && fwrite(a.data(), 1, a.size(), f) == a.size();
            if (p == kUserdata)
                rows += std::to_string(i) + " " + std::to_string(at) + " " + std::to_string(len) + " " +
                        sha_of(a.data(), a.size()) + "\n";
        }
        ok = flush_file(f) && ok;
        fclose(f);
        uint64_t have = 0;
        if (!ok || !file_size(tmp, have) || have != n || !rename_file(tmp, img))
            return failed(img);
        uint8_t d[32];
        whole.end(d);
        std::string sha = hex(d, sizeof d);
        if (!j_.add("read", p + " " + std::to_string(n) + " " + sha)) {
            w = journal_failed();
            return false;
        }
        sums.push_back({p, sha});
        text += sha + " " + p + ".img\nbytes " + p + ".img " + std::to_string(n) + "\n";
        if (p != kUserdata)
            continue;
        if (!write_file(path_join(dir, "userdata.windows"), rows, true))
            return failed(path_join(dir, "userdata.windows"));
        text += sha_of((const uint8_t*)rows.data(), rows.size()) + " userdata.windows\nbytes userdata.windows " +
                std::to_string(rows.size()) + "\n";
    }
    return write_file(path_join(dir, list), text, true) || failed(path_join(dir, list));
}

std::string Flow::dx_kept(const Sums& sums) const
{
    for (auto it = j_.lines().rbegin(); it != j_.lines().rend(); ++it) {
        std::string dir, list;
        if (it->first != "stock" || !set_parse(it->second, dir) || !read_file(path_join(dir, "stock.sha256"), list))
            continue;
        bool same = true;
        for (const auto& x : sums) {
            uint64_t n = 0;
            same = same && list_sha(list, x.first + ".img", n) == x.second &&
                   sha256_file(path_join(dir, x.first + ".img")) == x.second;
        }
        if (same)
            return dir.substr(dir_of(dir).size() + 1) + " " + dir_of(dir);
    }
    return "";
}

bool Flow::dx_recovery(std::string& dir, std::vector<uint8_t>& out, std::string& sha) const
{
    std::vector<std::string> seen;
    uint64_t n = part_len("recovery", 0);
    dir.clear();
    for (auto it = j_.lines().rbegin(); it != j_.lines().rend(); ++it) {
        bool stock = it->first == "stock";
        std::string d, text, name = it->first == "keep" ? "before.sha256" : "stock.sha256";
        if ((!stock && it->first != "recovery" && it->first != "keep") || !set_parse(it->second, d) ||
            std::find(seen.begin(), seen.end(), d) != seen.end())
            continue;
        seen.push_back(d);
        std::string mine = dx_.sys.empty() ? dx_.fw : dx_.sys, has = mine.empty() ? "" : stock_fw(d);
        if (!has.empty() && has != mine) {
            io_.log.line("dx160 the saved copy " + d + " holds firmware " + has + ", so its recovery is not used");
            continue;
        }
        std::string img = path_join(d, "recovery.img");
        uint64_t listed = 0, have = 0;
        sha = !is_link(d) && read_file(path_join(d, name), text) ? list_sha(text, "recovery.img", listed) : "";
        bool ok = !sha.empty() && listed == n && file_size(img, have) && have == n && file_bytes(img, 0, n, sha, out);
        if (stock && sha.empty())
            continue;
        io_.log.line("dx160 the recovery in the saved copy " + d +
                     (ok ? " matches its " + name : " is missing or does not match its " + name));
        if (ok || dir.empty())
            dir = d;
        if (ok)
            return true;
    }
    sha.clear();
    return false;
}

std::string Flow::dx_lacks(const std::string& set, const std::string& dir) const
{
    return dir.empty() ? fill(kDX160SetNoRecovery, {set})
                       : fill(kDX160RecoveryUnread, {dir, io_.ui.restore_ibasso(true)});
}

Flow::Step Flow::dx_work(Rkusb& rk)
{
    bool update = kind_ == "dx160-update";
    std::string ch = j_.get("choices"), base = j_.folder();
    bool all = !update && ch.size() > 4 && ch.compare(ch.size() - 4, 4, " all") == 0;
    dx_cleanup();
    std::vector<std::string> parts = update ? names(kBeforeParts) : names(kStockParts);
    if (all)
        parts.push_back(kUserdata);
    std::string sub = std::string(update ? "before-" : "stock-") + utc_stamp(io_.clock.unix_s());
    std::string dir = path_join(base, sub);
    if (file_exists(dir))
        return told(Outcome::Stopped, "folder", fill(kA30SaveFailed, {dir, io_.ui.other_folder(true)}), state_name());
    Sums sums, seen;
    Step w;
    if (!update) {
        std::vector<uint8_t> rec;
        std::string from, sha;
        RkError e = dx_read(rk, part_of("recovery").start, kRkRecoveryMax / kSector, rec);
        if (!e.ok())
            return dx_rk_fail(rk, e, "recovery");
        const DX160Head* h = writer_row(rec, dx_.rel.heads);
        if (h && !dx_recovery(from, rec, sha)) {
            io_.log.line("dx160 recovery holds the writer of firmware " + h->fw +
                         " and no saved copy holds iBasso's, so a backup would have no recovery.img");
            return stop("recovery", fill(kDX160NoRecoverySave, {io_.ui.restore_ibasso(false)}));
        }
    }
    if (!dx_save(rk, dir, parts, update ? "before.sha256" : "stock.sha256", sums, w))
        return w;
    auto prefix = [&](const std::string& part, uint64_t n) {
        for (const auto& x : seen)
            if (x.first == part + " " + std::to_string(n))
                return x.second;
        seen.push_back({part + " " + std::to_string(n), file_sha(path_join(dir, part + ".img"), n)});
        return seen.back().second;
    };
    const DX160Head *ib = nullptr, *fu = nullptr;
    for (const DX160Head& h : dx_.rel.heads) {
        if (!ib && h.kind == "ibasso" && prefix("boot", h.len) == h.sha)
            ib = &h;
        if (!fu && h.kind == "funeos" && prefix("boot", h.len) == h.sha &&
            prefix("backup", h.system_len) == h.system_sha)
            fu = &h;
    }
    std::string row = ib ? "ibasso " + ib->fw : fu ? "funeos " + std::to_string(fu->seq) + " " + fu->fw : "unknown";
    io_.log.line("dx160 the head reads as " + row);
    if (!j_.add("heads", row))
        return journal_failed();
    std::string fw = update && fu ? fu->fw : !update && ib ? ib->fw : "";
    if (update && !ib && !fu) {
        std::vector<uint8_t> b;
        bool read = file_bytes(path_join(dir, "boot.img"), 0, part_len("boot", 0), sum_of(sums, "boot"), b);
        bool held = read && held_boot(b);
        if (held)
            read = file_bytes(path_join(dir, "recovery.img"), 0, part_len("recovery", 0), sum_of(sums, "recovery"), b);
        if (read)
            fw = dx160_kernel_fw(dx_.rel, b.data(), b.size());
        io_.log.line(std::string(held ? "dx160 boot's first sector is zero; the recovery's" : "dx160 the boot's") +
                     " kernel matches " + (fw.empty() ? std::string("no boot row") : "firmware " + fw));
    }
    if (fw.empty()) {
        if (!drop_set(dir))
            io_.log.line("dx160 the unsaved set " + dir + " stays");
        if (!ib && !fu)
            return update ? stop("firmware", fill(kDX160FuneosFw, {dx_known()}))
                          : stop("unknown_head", fill(kDX160StockUnknown, {dx_known()}));
        return stop("other_kind", fill(kDX160Holds, {ib ? "iBasso's firmware" : "funeOS"}));
    }
    if (update && fu && fu->seq > dx_.rel.seq && !may_go_older(fu->seq, dx_.rel)) {
        if (!drop_set(dir))
            io_.log.line("dx160 the unused set " + dir + " stays");
        return stop("older", fill(kUpOlderPlain, {seq_words(fu->seq), dx_.rel.version}));
    }
    std::string kept = update ? "" : dx_kept(sums);
    if (!kept.empty() && !drop_set(dir))
        io_.log.line("dx160 the new set " + dir + " stays beside the kept " + kept);
    std::string set = kept.empty() ? "saved " + sub + " " + base : "kept " + kept;
    if (!j_.add(update ? "before" : "stock", set) || !j_.add("fw", fw))
        return journal_failed();
    uint64_t seq = dx_.rel.seq;
    std::string over = !update ? "" : !fu ? "unlisted" : fu->seq == seq ? "same" : "";
    if (!over.empty()) {
        io_.log.line(!fu ? "dx160 " + dx_.rel.version + " over a funeOS no row lists, on firmware " + fw
                         : "dx160 reinstall of " + dx_.rel.version + " over " + row);
        if (!j_.add("over", over))
            return journal_failed();
    }
    DxStage st;
    if (!dx_stage(st, w))
        return w;
    if (!update && st.patch == st.save && !j_.add("stock", "resource fune"))
        return journal_failed();
    if (!dx_unit(w))
        return w;
    std::vector<std::string> todo(std::begin(kWrites), std::end(kWrites));
    if (st.patch == st.save)
        todo.pop_back();
    if (st.recovery.size() >= st.writer.size() &&
        memcmp(st.recovery.data(), st.writer.data(), st.writer.size()) == 0) {
        io_.log.line("dx160 recovery already holds the writer");
        todo.erase(std::find(todo.begin(), todo.end(), "recovery"));
        if (!j_.add("equal", "recovery"))
            return journal_failed();
    }
    if (!dx_keep_recovery(rk, st, w))
        return w;
    return dx_forward(rk, st, todo, sum_of(sums, "misc") != zero_sha(part_len("misc", 0)), !update);
}

bool Flow::dx_stage(DxStage& st, Step& w)
{
    bool update = j_.flow() == "dx160-update";
    st.dir = dx_set_dir(update ? "before" : "stock");
    st.list = update ? "before.sha256" : "stock.sha256";
    if (st.dir.empty()) {
        std::string held;
        for (const auto& l : j_.lines())
            if (l.first == (update ? "before" : "stock"))
                held += " '" + journal_shown(l.second) + "'";
        io_.log.line("dx160 the installer's record names no backup:" + (held.empty() ? std::string(" no line") : held));
        w = told(Outcome::Stopped, "rehash",
                 fill(kDX160NoRecordCut, {io_.ui.restore_ibasso(false), io_.ui.install_funeos()}), state_name());
        return false;
    }
    wait_line(fill(kA30Checking, {st.dir}));
    std::string why = dx_rehash(st, update ? names(kBeforeParts) : names(kStockParts));
    if (!why.empty()) {
        io_.log.line("dx160 the saved copy " + st.dir + ": " + why);
        w = told(Outcome::Stopped, "rehash", fill(flow_wrote() ? kDX160SetBadCut : kA30SetBad, {st.dir, why}),
                 state_name());
        return false;
    }
    if (!j_.add("rehash", "ok")) {
        w = journal_failed();
        return false;
    }
    std::string fw = j_.get("fw");
    const DX160Head* b = dx_.rel.row("boot", fw);
    why = b ? dx160_boot(dx_.rel, *b, st.boot) : "no boot row";
    if (!why.empty()) {
        io_.log.line("dx160 boot image for " + fw + ": " + why);
        const char* bad = update ? (flow_wrote() ? kDX160BootBadOverCut : kDX160BootBadOver)
                                 : (flow_wrote() ? kDX160BootBadCut : kDX160BootBad);
        w = dx_stop("boot_image", fill(bad, {fw}));
        return false;
    }
    why = entry_read(dx_.rel, *dx_.rel.entry("system"), st.system);
    std::string rows, ramdisk, fault;
    Ext4 x{mem_disk, &st.system, st.system.size()};
    bool other = why.empty() && !(ext_open(x, false) && ext_path(x, kWriterSum, 4096, rows) &&
                                  ext_path(x, kRkWriterRamdisk, kRecoveryMax, ramdisk));
    if (other)
        io_.log.line(std::string("dx160 the writer files did not read: ") + (x.why ? x.why : "not found"));
    bool files = other && x.why;
    other = other && !x.why;
    if (why.empty() && !other && !files && !dx160_writer(st.boot, ramdisk, rows, st.writer, fault)) {
        other = fault.empty();
        files = !other;
        io_.log.line(other ? std::string("dx160 the composed writer is no row of ") + kWriterSum
                           : "dx160 the writer for firmware " + fw + " did not compose: " + fault);
    }
    if (other || files || !why.empty()) {
        bool wrote = flow_wrote(), outdated = why.empty() && !wrote && !io_.release_dx160;
        std::string then = wrote ? fill(kDX160BackFirst, {io_.ui.restore_ibasso(false), io_.ui.install_funeos()})
                                 : fill(kDX160SameRelease, {io_.ui.release_folder()});
        w = told(Outcome::Failed, "release",
                 outdated ? fill(kInstallerOutdated, {kDownloadUrl})
                 : other  ? fill(kDX160ReleaseOther, {dx_.rel.upt, dx_.rel.version, then})
                 : files  ? fill(kDX160ReleaseFiles, {dx_.rel.upt, then})
                          : fill(kA30ReleaseBad, {dx_.rel.upt, why, rerun_word()}),
                 state_name());
        return false;
    }
    io_.log.line("dx160 writer for firmware " + fw + ": " + std::to_string(st.writer.size()) + " bytes, sha256 " +
                 sha_of(st.writer.data(), st.writer.size()));
    pad(st.boot);
    pad(st.system);
    const std::pair<std::string, std::vector<uint8_t>*> loads[] = {
        {kResource, &st.save}, {"recovery", sum_of(st.saved, "recovery").empty() ? nullptr : &st.recovery}};
    for (const auto& [p, out] : loads) {
        if (!out || file_bytes(path_join(st.dir, p + ".img"), 0, part_len(p, 0), sum_of(st.saved, p), *out))
            continue;
        why = "the " + p + ".img in that folder changed since it was checked";
        w = told(Outcome::Stopped, "rehash", fill(flow_wrote() ? kDX160SetBadCut : kA30SetBad, {st.dir, why}),
                 state_name());
        return false;
    }
    st.whole = !sum_of(st.saved, "recovery").empty();
    std::vector<uint8_t> head(kSector);
    FILE* f = update ? open_file(path_join(st.dir, "boot.img"), "rb") : nullptr;
    st.held = f && fread(head.data(), 1, head.size(), f) == head.size() && held_boot(head);
    if (f)
        fclose(f);
    if (st.held)
        io_.log.line("dx160 the saved boot's first sector is zero: a write that fails leaves the flow for the resume");
    why = rsce_read(st.save.data(), st.save.size(), st.save.size(), st.rsce);
    if (why.empty())
        why = rsce_logos(st.rsce);
    if (why.empty())
        why = rsce_swap(st.save, st.rsce, dx_.logo.data(), dx_.logo.size(), dx_.logo.data(), dx_.logo.size(), st.patch);
    if (!why.empty()) {
        io_.log.line("dx160 resource: " + why);
        w = dx_stop("logo", flow_wrote() ? kDX160LogoCut : kDX160Logo);
        return false;
    }
    std::string begun = begin_sha(j_, kResource), sha = sha_of(st.patch.data(), st.patch.size());
    io_.log.line("dx160 resource patch " + sha);
    if (!begun.empty() && begun != sha) {
        io_.log.line("dx160 the resource patch begun is " + begun);
        w = told(Outcome::Stopped, "other_logo",
                 fill(kDX160LogoOther, {io_.ui.restore_ibasso(false), io_.ui.install_funeos()}), state_name());
        return false;
    }
    return true;
}

bool Flow::dx_keep_recovery(Rkusb& rk, DxStage& st, Step& w)
{
    std::string dir = dx_set_dir("stock"), list, sha = sum_of(st.saved, "recovery"), made;
    uint64_t n = part_len("recovery", 0), had = 0;
    bool ours = recovery_ours(j_, st, dx_.rel.heads), other = !dir.empty() && dir != st.dir;
    bool gone = other && !is_link(dir) && path_missing(dir);
    bool read = other && !gone && !is_link(dir) && read_file(path_join(dir, "stock.sha256"), list);
    std::string listed = list_sha(list, "recovery.img", had);
    bool present = !listed.empty() || had;
    bool whole = !listed.empty() && had == n && sha256_file(path_join(dir, "recovery.img")) == listed;
    bool broken = other && !gone && (!read || (present && !whole));
    if (broken)
        io_.log.line("dx160 the saved copy " + dir + ": " +
                     (read ? "its recovery.img does not match its stock.sha256" : "its stock.sha256 did not read"));
    if (broken && !ours && !flow_wrote()) {
        w = told(Outcome::Stopped, "rehash", fill(kDX160StockGone, {dir}), state_name());
        return false;
    }
    since_flow(j_, [&](const std::string& k, const std::string& v) {
        if (k == "recovery")
            set_parse(v, made);
    });
    auto add = [&](const std::string& d, const std::string& name) {
        std::string img = path_join(d, "recovery.img"), tmp = img + ".part", path = path_join(d, name), text;
        uint64_t have = 0;
        FILE* f = !is_link(d) && read_file(path, text) ? open_owner(tmp) : nullptr;
        if (!text.empty() && text.back() != '\n')
            text += "\n";
        bool ok = f && fwrite(st.recovery.data(), 1, st.recovery.size(), f) == st.recovery.size();
        ok = f && flush_file(f) && ok;
        if (f)
            fclose(f);
        if (ok && file_size(tmp, have) && have == n && rename_file(tmp, img) &&
            write_file(path, text + sha + " recovery.img\nbytes recovery.img " + std::to_string(n) + "\n", true)) {
            io_.log.line("dx160 the recovery " + sha + " is added to the saved copy " + d);
            return true;
        }
        remove_file(tmp);
        io_.log.line("dx160 cannot add the recovery to the saved copy " + d);
        w = told(Outcome::Stopped, "folder",
                 fill(flow_wrote() ? kFolderSaveFailed : kA30SaveFailed, {img, io_.ui.other_folder(true)}),
                 state_name());
        return false;
    };
    if (!sha.empty() && ours && j_.flow() != "dx160-update") {
        std::string path = path_join(st.dir, st.list), text, rest;
        bool got = read_file(path, text);
        for (const std::string& l : lines_of(text))
            if ((l.size() < 13 || l.compare(l.size() - 13, 13, " recovery.img") != 0) &&
                l.rfind("bytes recovery.img ", 0) != 0)
                rest += l + "\n";
        if (!j_.add("left", "recovery")) {
            w = journal_failed();
            return false;
        }
        if (!got || !write_file(path, rest, true)) {
            io_.log.line("dx160 cannot take the recovery out of the saved copy " + st.dir);
            w = told(Outcome::Stopped, "folder",
                     fill(flow_wrote() ? kFolderSaveFailed : kA30SaveFailed, {path, io_.ui.other_folder(true)}),
                     state_name());
            return false;
        }
        if (!remove_file(path_join(st.dir, "recovery.img")))
            io_.log.line("dx160 cannot remove recovery.img from the saved copy " + st.dir);
        io_.log.line("dx160 recovery holds a funeOS writer, so it is taken out of the saved copy " + st.dir);
        auto rec = [](const std::pair<std::string, std::string>& x) { return x.first == "recovery"; };
        st.saved.erase(std::remove_if(st.saved.begin(), st.saved.end(), rec), st.saved.end());
        sha.clear();
    }
    if (sha.empty() && !ours) {
        std::vector<uint8_t> b;
        dx_.words = kA30Copying;
        dx_.done = dx_.said = 0;
        dx_.total = 2 * n;
        RkError e = dx_read(rk, part_of("recovery").start, n / kSector, st.recovery);
        if (e.ok())
            e = dx_read(rk, part_of("recovery").start, n / kSector, b);
        if (!e.ok()) {
            w = dx_rk_fail(rk, e, "recovery");
            return false;
        }
        if (st.recovery != b) {
            io_.log.line("dx160 recovery read differently twice");
            w = told(Outcome::Stopped, "read_twice", kDX160ReadTwice, state_name());
            return false;
        }
        st.whole = begin_sha(j_, "recovery").empty();
        ours = recovery_ours(j_, st, dx_.rel.heads);
        if (ours)
            io_.log.line("dx160 recovery holds a funeOS writer, so it is not added to the saved copy " + st.dir);
        else if (!st.whole)
            io_.log.line("dx160 recovery was being written when this flow stopped, so it is not added to the saved "
                         "copy " + st.dir);
        else {
            sha = sha_of(b.data(), b.size());
            if (!add(st.dir, st.list))
                return false;
            if (!j_.add("read", "recovery " + std::to_string(n) + " " + sha)) {
                w = journal_failed();
                return false;
            }
            st.saved.push_back({"recovery", sha});
        }
    }
    bool skip = ours || !st.whole;
    if (!other || (!broken && !gone && (present || skip)))
        return true;
    bool unlisted = j_.get("over") == "unlisted";
    if (unlisted && !ours)
        io_.log.line("dx160 the funeOS on the player is one no row lists, so its writer may be in the player's "
                     "recovery, and that recovery is not saved as iBasso's");
    if (!broken && !gone && !unlisted && !skip)
        return add(dir, "stock.sha256");
    if (made.empty() && !skip && !unlisted) {
        std::string base = j_.folder(), sub = "stock-" + utc_stamp(io_.clock.unix_s());
        made = path_join(base, sub);
        bool fresh = !file_exists(made) && make_dirs(made, true, Found::Fresh);
        if (fresh && !j_.add("sub", made)) {
            w = journal_failed();
            return false;
        }
        if (!fresh || !write_file(path_join(made, "stock.sha256"), "", true)) {
            io_.log.line("dx160 cannot make the saved copy " + made);
            w = told(Outcome::Stopped, "folder",
                     fill(flow_wrote() ? kFolderSaveFailed : kA30SaveFailed, {made, io_.ui.other_folder(true)}),
                     state_name());
            return false;
        }
        if (!add(made, "stock.sha256"))
            return false;
        if (!j_.add("recovery", "saved " + sub + " " + base)) {
            w = journal_failed();
            return false;
        }
    }
    std::string said = !broken && !gone ? fill(kDX160StockNoRecovery, {dir})
                       : made.empty()   ? fill(kDX160StockMissing, {dir})
                                        : fill(kDX160StockSaved, {dir, made});
    io_.log.line("dx160 the saved copy " + dir +
                 (gone ? " is missing" : broken ? " is not whole" : " lists no recovery.img") +
                 (ours ? ", and the player's recovery is funeOS's writer" : ""));
    note(said);
    if (dx_.note.find(said) == std::string::npos)
        dx_.note += std::string(dx_.note.empty() ? "" : " ") + said;
    return true;
}

DxPut Flow::dx_put(Rkusb& rk, const std::string& step, const std::string& part, const DxSource& src, std::string& why)
{
    int tries = tries_of(j_, part, step);
    if (tries >= kTries) {
        why = "writing part of the player's storage failed " + std::to_string(kTries) + " times";
        return DxPut::Tries;
    }
    if (!j_.add("try", part + " " + std::to_string(tries + 1) + " " + step))
        return DxPut::Journal;
    const RkPart& p = part_of(part.c_str());
    std::vector<uint8_t> buf, back;
    for (size_t k = 0; k < src.spans.size(); k++) {
        uint64_t off = src.spans[k].first, len = src.spans[k].second;
        if (!src.mem && !file_bytes(src.path, off, len, src.shas[k], buf)) {
            why = "part of the backup changed since it was checked";
            return DxPut::Failed;
        }
        const uint8_t* d = src.mem ? src.mem->data() + off : buf.data();
        if (!k && !j_.add(step, part + " begin " + src.sha))
            return DxPut::Journal;
        RkError e = rk.write(part.c_str(), off / kSector, d, (size_t)len);
        if (e.ok()) {
            dx_tick(len);
            e = dx_read(rk, p.start + off / kSector, len / kSector, back);
        }
        if (e.ok() && memcmp(back.data(), d, (size_t)len) == 0)
            continue;
        why = e.ok() ? "part of the player's storage read back differently" : rk_error_text(e);
        if (!e.ok() && (rk.cut() || lost())) {
            io_.log.line("dx160 " + step + " " + part + ": " + why);
            return DxPut::Cut;
        }
        if (step == "rollback" && !j_.add("rollback", part + " differ"))
            return DxPut::Journal;
        return DxPut::Failed;
    }
    io_.log.line("dx160 " + step + " " + part + " written and read back");
    return j_.add(step, part + " ok") ? DxPut::Ok : DxPut::Journal;
}

Flow::Step Flow::dx_forward(Rkusb& rk, DxStage& st, const std::vector<std::string>& todo, bool misc, bool blank)
{
    if (io_.ui.cancelled() && !flow_wrote())
        return cancelled();
    std::vector<uint8_t> zero(blank || misc ? std::max<uint64_t>(kBlank, part_len("misc", 0)) : 0, 0);
    dx_.words = kA30Writing;
    dx_.done = dx_.said = dx_.total = 0;
    std::vector<DxSource> src(todo.size());
    for (size_t i = 0; i < todo.size(); i++) {
        DxSource& s = src[i];
        s.mem = todo[i] == "backup"     ? &st.system
                : todo[i] == "boot"     ? &st.boot
                : todo[i] == "recovery" ? &st.writer
                                        : &st.patch;
        s.sha = sha_of(s.mem->data(), s.mem->size());
        if (todo[i] != kResource)
            s.spans = {{0, s.mem->size()}};
        for (size_t k : {st.rsce.logo, st.rsce.kernel}) {
            RsceSpan x = rsce_span(st.rsce.entries[k]);
            if (todo[i] == kResource)
                s.spans.push_back({x.sector * kSector, x.count * kSector});
        }
        for (const auto& x : s.spans)
            dx_.total += 2 * x.second;
    }
    dx_.total += (blank ? 2 * kBlank : 0) + (misc ? 2 * part_len("misc", 0) : 0);
    std::string why;
    auto zeroed = [&](const std::string& p, uint64_t n, Step& w) {
        DxSource s;
        s.mem = &zero;
        s.spans = {{0, n}};
        s.sha = sha_of(zero.data(), (size_t)n);
        DxPut r = dx_put(rk, "write", p, s, why);
        if (r == DxPut::Cut)
            w = reconnect();
        else if (r == DxPut::Journal)
            w = journal_failed();
        else if (r != DxPut::Ok)
            w = told(Outcome::Failed, "write", fill(kDX160WriteStopped, {why, io_.ui.restore_ibasso(false)}),
                     state_name());
        return r == DxPut::Ok;
    };
    Step w;
    if (misc && !zeroed("misc", part_len("misc", 0), w))
        return w;
    for (size_t i = 0; i < todo.size(); i++) {
        const std::string& p = todo[i];
        DxPut r = dx_put(rk, "write", p, src[i], why);
        if (r == DxPut::Ok)
            continue;
        if (r == DxPut::Cut)
            return reconnect();
        if (r == DxPut::Journal)
            return journal_failed();
        io_.log.line("dx160 write " + p + ": " + why);
        std::vector<std::string> back = journal_begun(j_);
        back.erase(std::remove(back.begin(), back.end(), std::string(kUserdata)), back.end());
        back.erase(std::remove(back.begin(), back.end(), std::string("misc")), back.end());
        auto rec = std::find(back.begin(), back.end(), "recovery");
        if (rec != back.end() && !st.whole) {
            io_.log.line("dx160 the saved copy " + st.dir + " holds no recovery.img, so recovery is not written back");
            back.erase(rec);
        }
        if (st.held) {
            io_.log.line("dx160 the saved boot is the writer's held one, so nothing is written back");
            back.clear();
        }
        if (r == DxPut::Tries && back.empty())
            return told(Outcome::Stopped, "tries", fill(kDX160TriesOut, {io_.ui.restore_ibasso(false)}), state_name());
        if (back.empty())
            return told(Outcome::Failed, "write",
                        st.held ? fill(kDX160WriteStopped, {why, io_.ui.restore_ibasso(false)})
                                : fill(kA30WriteNone, {why}),
                        state_name());
        std::reverse(back.begin(), back.end());
        return dx_back(rk, st, back, why);
    }
    if (blank && !zeroed(kUserdata, kBlank, w))
        return w;
    bool saved = j_.flow() == "dx160-update" && head_word(j_.get("before")) == "saved";
    std::string before = dx_set_dir("before"), kept = dx_set_dir("keep");
    bool keep = saved && (kept == before ||
                          (kept.empty() && j_.get("over") != "unlisted" && !recovery_ours(j_, st, dx_.rel.heads) &&
                           dx_set_dir("stock").empty()));
    if (keep) {
        io_.log.line("dx160 the update's before set " + before + " stays: the installer's record names no backup of "
                     "iBasso's firmware, and this set holds the recovery the player had before");
        if (kept.empty() && !j_.add("keep", j_.get("before")))
            return journal_failed();
        dx_.note += std::string(dx_.note.empty() ? "" : " ") + fill(kDX160BeforeKept, {before});
    }
    if (!j_.add("done", unix_text()))
        return journal_failed();
    if (saved && !keep) {
        SetDrop d = dx_sets();
        drop_before(d, d.name(j_.get("before")));
    }
    return done("done", dx_.note);
}

Flow::Step Flow::dx_back(Rkusb& rk, DxStage& st, const std::vector<std::string>& todo, const std::string& cause)
{
    std::string why;
    dx_.words = kA30WritingBack;
    dx_.done = dx_.said = dx_.total = 0;
    for (const std::string& p : todo) {
        DxSource s;
        s.sha = sum_of(st.saved, p);
        if (p == kResource) {
            s.mem = &st.save;
            for (size_t k : {st.rsce.logo, st.rsce.kernel}) {
                RsceSpan x = rsce_span(st.rsce.entries[k]);
                s.spans.push_back({x.sector * kSector, x.count * kSector});
            }
        } else if (p == "recovery") {
            uint64_t n = std::min<uint64_t>(st.recovery.size(), kRkRecoveryMax);
            s.mem = &st.recovery;
            s.sha = sha_of(st.recovery.data(), (size_t)n);
            s.spans = {{0, n}};
        } else {
            s.path = path_join(st.dir, p + ".img");
            s.spans = {{0, part_len(p, 0)}};
            s.shas = {s.sha};
        }
        for (const auto& x : s.spans)
            dx_.total += 2 * x.second;
        DxPut r = dx_put(rk, "rollback", p, s, why);
        if (r == DxPut::Ok)
            continue;
        if (r == DxPut::Cut)
            return reconnect();
        if (r == DxPut::Journal)
            return journal_failed();
        io_.log.line("dx160 rollback " + p + ": " + why);
        return told(Outcome::Failed, "rollback",
                    fill(kA30BackFailed, {cause.empty() ? why : cause, upper_first(io_.ui.restore_ibasso(false))}),
                    state_name());
    }
    return stop("rolled_back", cause.empty() ? std::string(kA30BackFinished) : fill(kA30RolledBack, {cause}));
}

bool Flow::dx_formatted(Rkusb& rk, bool& formatted, Step& w)
{
    const RkPart& u = part_of(kUserdata);
    RkDisk disk{rk, u.start, RkError()};
    Ext4 x{rk_disk, &disk, part_len(kUserdata, rk.emmc())};
    std::vector<uint8_t> sb, node;
    std::string uuid = dx160_data_uuid(), text;
    uuid.erase(std::remove(uuid.begin(), uuid.end(), '-'), uuid.end());
    formatted = false;
    if (!rk_disk(&disk, 1024, 1024, sb)) {
        w = dx_rk_fail(rk, disk.err, kUserdata);
        return false;
    }
    if (ext4_uuid(sb.data()) != uuid)
        return true;
    uint32_t ino = 0;
    bool open = ext_open(x);
    if (x.cut)
        io_.log.line("dx160 userdata: " + ext_cut(x));
    if (!open && x.sb && disk.err.ok()) {
        io_.log.line(std::string("dx160 userdata holds the pending UUID, its journal unread: ") + x.why);
        w = told(Outcome::Stopped, "data_journal",
                 std::string("The journal of the player's internal storage did not read (") + x.why +
                     "). Start the player once, then run install again.",
                 state_name());
        return false;
    }
    bool ok = open && ext_find(x, 2, ".funeos-data", ino) && ino && ext_inode(x, ino, node) &&
              ext_kind(x, node, 0x8000, "a mark that is no regular file") && ext_file(x, node, 4096, text);
    if (!ok && !disk.err.ok()) {
        w = dx_rk_fail(rk, disk.err, kUserdata);
        return false;
    }
    if (!ok && x.why)
        io_.log.line(std::string("dx160 userdata holds the pending UUID, its mark unread: ") + x.why);
    formatted = ok && text.substr(0, text.find('\n')) == "dx160";
    return true;
}

Flow::Step Flow::dx_resume(Rkusb& rk)
{
    bool update = j_.flow() == "dx160-update";
    DxStage st;
    Step w;
    if (!dx_stage(st, w))
        return w;
    Sums reads;
    dx_.words = kA30Reading;
    dx_.done = dx_.said = dx_.total = 0;
    for (const char* p : kBeforeParts)
        dx_.total += part_len(p, 0);
    const DX160Head& boot = *dx_.rel.row("boot", j_.get("fw"));
    const UptEntry& system = *dx_.rel.entry("system");
    auto rel_len = [&](const std::string& p) {
        return p == "backup" ? system.full : p == "boot" ? boot.len : p == "recovery" ? (uint64_t)st.writer.size() : 0;
    };
    for (const char* p : kBeforeParts) {
        std::vector<uint64_t> at = {part_len(p, 0)};
        if (rel_len(p))
            at.push_back(rel_len(p));
        RkError e = dx_sums(rk, p, at, reads);
        if (!e.ok())
            return dx_rk_fail(rk, e, p);
    }
    std::vector<std::string> fore, behind;
    for (const char* p : kWrites) {
        bool res = p == std::string(kResource);
        std::string whole = sum_of(reads, std::string(p) + " " + std::to_string(part_len(p, 0)));
        std::string want = res                             ? sha_of(st.patch.data(), st.patch.size())
                           : p == std::string("boot")     ? boot.sha
                           : p == std::string("recovery") ? sha_of(st.writer.data(), st.writer.size())
                                                          : hex(system.full_sha, sizeof system.full_sha);
        std::string got = res ? whole : sum_of(reads, std::string(p) + " " + std::to_string(rel_len(p)));
        std::string saved = sum_of(st.saved, p);
        if (got != want)
            fore.push_back(p);
        if (!saved.empty() && whole != saved)
            behind.insert(behind.begin(), p);
    }
    std::string seen = sum_of(reads, "misc " + std::to_string(part_len("misc", 0)));
    bool misc = seen != zero_sha(part_len("misc", 0)), moved = seen != sum_of(st.saved, "misc");
    io_.log.line("dx160 resume: " + std::to_string(fore.size()) + " parts differ from the release, " +
                 std::to_string(behind.size()) + " from the saved copy, misc " + (moved ? "differs" : "as saved") +
                 (misc ? " and not zero" : " and zero"));
    if (journal_rolling(j_)) {
        std::string rb = last_of(j_, "recovery");
        if (sum_of(st.saved, "recovery").empty() && rb.rfind("rollback recovery ", 0) == 0 &&
            rb != "rollback recovery ok") {
            io_.log.line("dx160 resume: recovery was being written back from memory when this flow stopped, so this "
                         "release's writer is written into it");
            st.recovery = st.writer;
            behind.insert(behind.begin(), "recovery");
        }
        return dx_back(rk, st, behind, "");
    }
    if (!update && behind.empty() && !moved)
        return stop("rolled_back", kDX160AsItWas);
    bool formatted = false;
    if (!update && !dx_formatted(rk, formatted, w))
        return w;
    io_.log.line(std::string("dx160 resume: userdata ") + (formatted ? "formatted" : "not formatted"));
    if (formatted && !j_.add("formatted", kUserdata))
        return journal_failed();
    bool equal = std::find(fore.begin(), fore.end(), "recovery") == fore.end();
    if (equal && !j_.has("equal") && !j_.add("equal", "recovery"))
        return journal_failed();
    if (!dx_keep_recovery(rk, st, w))
        return w;
    return dx_forward(rk, st, fore, misc, !update && !formatted);
}

Flow::Step Flow::dx_restore(Rkusb& rk)
{
    DxStage st;
    st.dir = dx_.dir;
    st.list = "stock.sha256";
    wait_line(fill(kA30Checking, {st.dir}));
    std::string why = dx_rehash(st, dx_.other ? names(kSmallParts) : names(kStockParts)), rows, list;
    bool rec = !sum_of(st.saved, "recovery").empty();
    if (why.empty() && !read_file(path_join(st.dir, st.list), list))
        why = "the " + st.list + " in that folder did not read";
    if (why.empty() && rec && !file_bytes(path_join(st.dir, "recovery.img"), 0, part_len("recovery", 0),
                                          sum_of(st.saved, "recovery"), st.recovery))
        why = "the recovery.img in that folder changed since it was checked";
    if (!why.empty()) {
        io_.log.line("dx160 the saved copy " + st.dir + ": " + why);
        return told(Outcome::Stopped, "rehash", fill(flow_wrote() ? kDX160SetBadCut : kA30SetBad, {st.dir, why}),
                    state_name());
    }
    std::string rdir, came;
    if (!rec) {
        std::string sha;
        rec = dx_recovery(rdir, st.recovery, sha);
        if (rec) {
            st.saved.push_back({"recovery", sha});
            came = rdir;
        } else if (!put_from(j_, st.dir, "recovery")) {
            io_.log.line("dx160 the saved copy " + st.dir + " holds no recovery.img, so nothing is written");
            return dx_stop("no_set", dx_lacks(st.dir, rdir));
        }
    }
    uint64_t image = 0, room = part_len(kUserdata, rk.emmc());
    std::string image_sha = dx_.other ? "" : list_sha(list, "userdata.img", image);
    std::vector<std::pair<uint64_t, uint64_t>> windows;
    std::vector<std::string> wsha;
    if (!image_sha.empty()) {
        uint64_t n = 0;
        std::string wins = list_sha(list, "userdata.windows", n);
        bool ok = read_file(path_join(st.dir, "userdata.windows"), rows) && rows.size() == n &&
                  sha_of((const uint8_t*)rows.data(), rows.size()) == wins;
        uint64_t at = 0;
        for (const std::string& l : lines_of(rows)) {
            std::vector<std::string> w;
            size_t from = 0;
            for (size_t sp; (sp = l.find(' ', from)) != std::string::npos; from = sp + 1)
                w.push_back(l.substr(from, sp - from));
            w.push_back(l.substr(from));
            uint64_t i = 0, off = 0, len = 0;
            ok = ok && w.size() == 4 && fb_number(w[0], i) && fb_number(w[1], off) && fb_number(w[2], len) &&
                 i == windows.size() && off == at && at < image && len == std::min<uint64_t>(kPartChunk, image - at) &&
                 w[3].size() == 64;
            windows.push_back({off, len});
            wsha.push_back(w.size() == 4 ? w[3] : "");
            at += len;
        }
        if (!ok || at != image || !image || image % kSector) {
            io_.log.line("dx160 the saved userdata image's window list does not read");
            why = "the userdata.windows in that folder does not match the rest of the backup";
            return told(Outcome::Stopped, "rehash", fill(kA30SetBad, {st.dir, why}), state_name());
        }
        if (image > room)
            return dx_stop("no_set", kDX160SetTooBig);
    }
    if (!j_.add("rehash", "ok"))
        return journal_failed();
    Sums reads;
    std::vector<uint8_t> cur, head;
    dx_.words = kA30Reading;
    dx_.done = dx_.said = 0;
    dx_.total = part_len(kResource, 0) + part_len("boot", 0) + part_len("backup", 0) + part_len("misc", 0) + kBlank;
    dx_.total += image + (rec ? part_len("recovery", 0) : 0);
    for (const char* p : {"boot", "recovery", "backup", "misc"}) {
        if (!rec && p == std::string("recovery"))
            continue;
        RkError e = dx_sums(rk, p, {part_len(p, 0)}, reads);
        if (!e.ok())
            return dx_rk_fail(rk, e, p);
    }
    RkError e = dx_read(rk, part_of(kResource).start, part_len(kResource, 0) / kSector, cur);
    if (e.ok())
        e = dx_read(rk, part_of(kUserdata).start, kBlank / kSector, head);
    if (!e.ok())
        return dx_rk_fail(rk, e, kResource);
    std::vector<std::pair<uint64_t, uint64_t>> differ;
    std::vector<std::string> dsha;
    for (size_t i = 0; i < windows.size(); i++) {
        std::vector<uint8_t> b;
        e = dx_read(rk, part_of(kUserdata).start + windows[i].first / kSector, windows[i].second / kSector, b);
        if (!e.ok())
            return dx_rk_fail(rk, e, kUserdata);
        if (sha_of(b.data(), b.size()) != wsha[i]) {
            differ.push_back(windows[i]);
            dsha.push_back(wsha[i]);
        }
    }
    bool later = false, fune = false, stocked = false, mine = false;
    for (const auto& l : j_.lines()) {
        std::string d;
        if (l.first == "stock" && set_parse(l.second, d)) {
            stocked = true;
            later = false;
            mine = d == st.dir;
            if (mine)
                fune = false;
        }
        later = later || (l.first == "write" && head_word(l.second) == kUserdata);
        fune = fune || (mine && l.first == "stock" && l.second == "resource fune");
    }
    later = later || !stocked;
    bool keep = !later && !ext4_at(head.data() + 1024);
    std::vector<uint8_t> image_res, saved;
    std::string res_why;
    Rsce rc;
    std::string cur_why = rsce_read(cur.data(), cur.size(), cur.size(), rc);
    if (cur_why.empty())
        cur_why = rsce_logos(rc);
    if (cur_why.empty() && !dx_.other && !fune &&
        file_bytes(path_join(st.dir, "resource.img"), 0, cur.size(), sum_of(st.saved, kResource), saved)) {
        Rsce rs;
        res_why = rsce_read(saved.data(), saved.size(), saved.size(), rs);
        if (res_why.empty())
            res_why = rsce_logos(rs);
        if (res_why.empty() && rsce_outside(saved, cur, rc))
            image_res = saved;
    }
    std::vector<uint8_t> boot, second;
    if (cur_why.empty() && image_res.empty() &&
        file_bytes(path_join(st.dir, "boot.img"), 0, part_len("boot", 0), sum_of(st.saved, "boot"), boot) &&
        second_of(boot, second)) {
        Rsce rs;
        res_why = rsce_read(second.data(), second.size(), second.size(), rs);
        if (res_why.empty())
            res_why = rsce_logos(rs);
        if (res_why.empty()) {
            const RsceEntry& l = rs.entries[rs.logo];
            const RsceEntry& k = rs.entries[rs.kernel];
            res_why = rsce_swap(cur, rc, second.data() + l.at, l.size, second.data() + k.at, k.size, image_res);
        }
    }
    if (image_res.empty()) {
        io_.log.line("dx160 no iBasso logos fit the player's resource: " + (cur_why.empty() ? res_why : cur_why));
        dx_.note = kDX160NoLogoBack;
    }
    if (!came.empty()) {
        std::string said = fill(kDX160RecoveryFrom, {came});
        if (dx_.note.find(said) == std::string::npos)
            dx_.note += std::string(dx_.note.empty() ? "" : " ") + said;
    }
    dx_.words = kDX160Restoring;
    dx_.done = dx_.said = dx_.total = 0;
    std::vector<uint8_t> zero(std::max<uint64_t>(kBlank, part_len("misc", 0)), 0), m;
    std::vector<std::string> todo;
    std::vector<DxSource> src;
    const char* order[] = {"backup", "userdata", "misc", "resource", "recovery", "boot"};
    for (const char* p : order) {
        if (put_from(j_, st.dir, p) || (!rec && p == std::string("recovery")))
            continue;
        DxSource s;
        std::string part = p;
        if (part == kUserdata && keep)
            continue;
        if (part == kUserdata && !image_sha.empty()) {
            if (differ.empty())
                continue;
            s.sha = image_sha;
            s.path = path_join(st.dir, "userdata.img");
            s.spans = differ;
            s.shas = dsha;
        } else if (part == kUserdata || part == "misc") {
            uint64_t n = part == kUserdata ? kBlank : part_len("misc", 0);
            if (part == "misc" && sum_of(reads, "misc " + std::to_string(n)) == sum_of(st.saved, "misc"))
                continue;
            std::string misc = path_join(st.dir, "misc.img");
            bool read = part == "misc" && file_bytes(misc, 0, n, sum_of(st.saved, "misc"), m);
            if (part == "misc" && (!read || !zeros(m))) {
                const char* kept = read ? kDX160MiscKept : kDX160MiscUnread;
                if (dx_.note.find(kept) == std::string::npos) {
                    note(kept);
                    dx_.note += std::string(dx_.note.empty() ? "" : " ") + kept;
                }
                continue;
            }
            if (part == kUserdata && zeros(head))
                continue;
            s.mem = &zero;
            s.sha = sha_of(zero.data(), (size_t)n);
            s.spans = {{0, n}};
        } else if (part == kResource) {
            if (image_res.empty() || image_res == cur)
                continue;
            st.patch = image_res;
            s.mem = &st.patch;
            s.sha = sha_of(image_res.data(), image_res.size());
            for (size_t k : {rc.logo, rc.kernel}) {
                RsceSpan x = rsce_span(rc.entries[k]);
                s.spans.push_back({x.sector * kSector, x.count * kSector});
            }
        } else {
            if (sum_of(reads, part + " " + std::to_string(part_len(part, 0))) == sum_of(st.saved, part))
                continue;
            if (part == "recovery") {
                s.mem = &st.recovery;
                s.sha = sha_of(st.recovery.data(), kRkRecoveryMax);
                s.spans = {{0, kRkRecoveryMax}};
            } else {
                s.sha = sum_of(st.saved, part);
                s.path = path_join(st.dir, part + ".img");
                s.spans = {{0, part_len(part, 0)}};
                s.shas = {s.sha};
            }
        }
        for (const auto& x : s.spans)
            dx_.total += 2 * x.second;
        todo.push_back(part);
        src.push_back(s);
    }
    if (source_of(j_) != full_dir(st.dir) && !j_.add("source", full_dir(st.dir)))
        return journal_failed();
    for (size_t i = 0; i < todo.size(); i++) {
        DxPut r = dx_put(rk, "write", todo[i], src[i], why);
        if (r == DxPut::Ok)
            continue;
        if (r == DxPut::Cut)
            return reconnect();
        if (r == DxPut::Journal)
            return journal_failed();
        io_.log.line("dx160 restore " + todo[i] + ": " + why);
        return told(Outcome::Failed, r == DxPut::Tries ? "tries" : "write",
                    r == DxPut::Tries ? fill(kDX160RestoreTries, {upper_first(io_.ui.restore_ibasso(true))})
                                      : fill(kDX160RestoreStopped, {why, upper_first(io_.ui.restore_ibasso(true))}),
                    state_name());
    }
    if (!j_.add("done", unix_text()))
        return journal_failed();
    return done("done", dx_.note);
}

Flow::Step Flow::dx_boot(const Seen& s)
{
    bool restore = j_.flow() == "dx160-restore";
    std::string seen = s.kind == UnitKind::DX160Funeos   ? "funeos"
                       : s.kind == UnitKind::DX160Loader ? "loader"
                       : s.kind == UnitKind::DX160Android || s.kind == UnitKind::DX160Mtp ? "android"
                                                                                           : "";
    if (seen.empty() && io_.clock.now_ms() + 1 - dx_.boot_at < kBootBoundMs) {
        wait_line(dx_.wait);
        return again();
    }
    dx_.boot_at = 0;
    if (seen.empty())
        seen = "none";
    if (!j_.add("seen", seen))
        return journal_failed();
    std::string note = dx_.note.empty() ? "" : " " + dx_.note, back = upper_first(io_.ui.restore_ibasso(restore));
    if (restore && (seen == "android" || seen == "none"))
        return done("done", fill(kDX160Restored, {dx_.dir}) +
                                (seen == "none" ? std::string(" ") + kDX160AndroidStarts : std::string()) + note);
    if (restore)
        return told(Outcome::Failed, "not_started", fill(kDX160RestoreNotStarted, {back}) + note, state_name());
    if (seen == "funeos" && j_.has("over"))
        return done("done", fill(kA30StartedVersion, {dx_.rel.version}) + note);
    bool ours = false;
    since_flow(j_, [&](const std::string& k, const std::string& v) {
        ours = ours || (k == "write" && v == "recovery ok") || (k == "equal" && v == "recovery");
    });
    if (seen == "funeos" || seen == "none")
        return done("done", std::string(seen == "funeos" ? kA30StartedFuneos
                                         : ours           ? kDX160FirstWriter
                                                          : kDX160FirstStart) +
                                note);
    std::string text = seen == "loader" ? fill(kDX160BackInLoader, {rerun_word(), io_.ui.restore_ibasso(false)})
                                        : fill(ours ? kDX160InAndroid : kDX160InRecovery, {back});
    return told(Outcome::Failed, "not_started", text + note, state_name());
}

std::string Flow::dx_state() const
{
    if (j_.has("done"))
        return j_.flow() == "dx160-restore" ? kDX160StateIbasso : kA30StateFuneos;
    if (head_word(j_.get("stop")) == "rolled_back")
        return kA30StateBack;
    if (journal_broken(j_) || j_.has("write") || j_.has("rollback"))
        return kA30StateCut;
    return "Nothing on the player was changed.";
}

}
