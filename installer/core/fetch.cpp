#include "fetch.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <optional>
#include <sstream>
#include <vector>

#include "../../player/net/http.h"
#include "backup.h"
#include "clock.h"
#include "gates.h"
#include "journal.h"
#include "ops.h"
#include "os.h"
#include "unit.h"

namespace fd::inst {

namespace {

constexpr const char* kSource = "/source/funeos-a105-kernel.tar.gz";

std::string origin_of(const std::string& url, bool dev)
{
    size_t start = url.rfind("https://", 0) == 0 ? 8 : dev && url.rfind("http://", 0) == 0 ? 7 : 0;
    size_t at = start ? url.find('/', start) : std::string::npos;
    return at == std::string::npos || at == start ? "" : url.substr(0, at);
}

void source_lines(const std::string& origin, const std::vector<std::string>& versions, A105Set& out)
{
    std::vector<std::string> seen;
    for (const std::string& v : versions)
        if (!origin.empty() && std::find(seen.begin(), seen.end(), v) == seen.end()) {
            seen.push_back(v);
            out.lines.push_back("The source code of the funeOS kernel is at " + origin + "/fw/" + v + kSource + ".");
        }
}

using sig::Key;

#include "feedkeys.inc"

constexpr const char* kRecordFile = "feed.txt";
constexpr const char* kCancelled = "The download was cancelled.";
constexpr size_t kListSig = sig::kIdLen + sig::kSigLen;
constexpr uint64_t kSayMs = 2000, kMb = 1000000;
constexpr int64_t kAheadS = 86400;
constexpr uint64_t kWaitS[] = {5, 10, 20, 30}, kCountS = 5, kSilentS = 10, kTickMs = 250;
constexpr uint64_t kBusyMs = 600000, kLostMs = 180000;

struct Entry {
    std::string version, published, sha, sig_sha, sig;
    uint32_t seq = 0;
    uint64_t size = 0, sig_size = 0;
    bool image = false, a105 = false;
    FeedImage sony[kFeedCount];
    std::vector<FeedImage> rows;
};

struct Feed {
    std::string origin, key, built, min_installer;
    std::vector<Entry> release, all;
};

struct Pin {
    std::string sha, version;
    uint64_t seq = 0;
};

struct Units {
    std::vector<Pin> pins;
    std::vector<std::string> open;
    bool read = true;
};

struct Get {
    std::string sha, version, base, sig_sha, sig;
    uint64_t size = 0, sig_size = 0, seq = 0;
    bool latest = false;
};

enum class Held { Missing, Ok, Refused, Mislabeled };

struct Progress {
    const ReleaseIn& in;
    std::string version;
    uint64_t done = 0, total = 0, said = 0;

    void add(uint64_t n)
    {
        done += n;
        uint64_t t = system_clock().now_ms() + 1;
        if ((said && t - said < kSayMs && done < total) || !in.say)
            return;
        said = t;
        in.say("Downloading funeOS " + version + ": " + std::to_string((done + kMb / 2) / kMb) + " of " +
               std::to_string((total + kMb / 2) / kMb) + " MB.");
    }
};

const Key* feed_key(const uint8_t* id)
{
    for (const Key& k : kFeedKeys)
        if (memcmp(k.id, id, sig::kIdLen) == 0)
            return &k;
#ifdef FD_SIG_FWTEST
    for (const Key& k : kFeedKeysTest)
        if (memcmp(k.id, id, sig::kIdLen) == 0)
            return &k;
#endif
    return nullptr;
}

bool cancelled(const ReleaseIn& in) { return in.cancelled && in.cancelled(); }

std::vector<Entry> entries_of(const std::vector<FeedRow>& rows)
{
    std::vector<Entry> out;
    for (const FeedRow& r : rows) {
        if (out.empty() || out.back().version != r.version) {
            out.emplace_back();
            out.back().version = r.version;
            out.back().published = r.published;
            out.back().seq = r.seq;
            out.back().image = r.image;
        }
        Entry& e = out.back();
        FeedImage row{r, ""};
        e.rows.push_back(row);
        if (r.board == kA105Board.board) {
            e.a105 = true;
            e.size = r.size;
            e.sha = r.sha;
            e.sig_size = r.sig_size;
            e.sig_sha = r.sig_sha;
            e.sig = r.sig;
        }
        size_t at = feed_index(r.board);
        if (at < kFeedCount)
            e.sony[at] = row;
    }
    return out;
}

std::string agent(const ReleaseIn& in) { return "funeos-install/" + in.version; }

uint64_t asked_s(const std::string& after)
{
    int64_t at = 0;
    if (!after.empty() && after.find_first_not_of("0123456789") == std::string::npos) {
        size_t zeros = std::min(after.find_first_not_of('0'), after.size() - 1);
        return after.size() - zeros > 6 ? 1000000 : std::stoull(after.substr(zeros));
    }
    int64_t s = http_date(after, at) ? at - system_clock().unix_s() : 0;
    return s > 0 ? (uint64_t)s : 0;
}

struct Tries {
    const ReleaseIn& in;
    const std::string& url;
    Log& log;
    uint64_t since = system_clock().now_ms(), heard = since, silent = 0, mark = 0, broke = 0;
    size_t step = 0;
    bool answered = false, fell = false;

    std::function<bool()> stop()
    {
        heard = system_clock().now_ms();
        silent = 0;
        return [this] {
            uint64_t s = (system_clock().now_ms() - heard) / 1000 / kSilentS * kSilentS;
            if (in.again && in.say && s > silent)
                in.say(fill(kNoAnswer, {std::to_string(s)}));
            silent = s;
            return cancelled(in);
        };
    }

    bool again(HttpGot& g, uint64_t got)
    {
        bool busy = g.status == 429 || g.status == 503;
        answered = answered || g.status;
        if (busy)
            g.why = kServerBusy;
        if (!in.again || cancelled(in) || !(busy || (g.lost && answered)))
            return false;
        uint64_t now = system_clock().now_ms(), asked = busy ? asked_s(g.after) : 0;
        if (got < mark && !fell) {
            fell = true;
            mark = 0;
        }
        if (got >= mark + kMb) {
            since = now;
            mark = got;
            broke = step = 0;
        }
        broke = busy ? 0 : broke ? broke : now;
        uint64_t wait = asked ? std::max(asked, kWaitS[0]) : kWaitS[std::min(step, std::size(kWaitS) - 1)];
        step++;
        uint64_t end = now + wait * 1000;
        bool goes = end <= since + kBusyMs && (busy || end <= broke + kLostMs);
        log.line("download " + url + ": " + g.why + " (" + g.detail + "), " +
                 (goes ? "tried again in " + std::to_string(wait) + " s" : "not tried again"));
        return goes && waited(busy ? kBusyAgain : kLostAgain, end, wait);
    }

    bool waited(const char* text, uint64_t end, uint64_t shown)
    {
        for (uint64_t said = 0;;) {
            uint64_t now = system_clock().now_ms();
            if (cancelled(in))
                return false;
            if (now >= end) {
                if (in.say)
                    in.say(kTryingAgain);
                return true;
            }
            shown = std::min(shown, ((end - now + 999) / 1000 + kCountS - 1) / kCountS * kCountS);
            if (in.say && shown != said)
                in.say(fill(text, {std::to_string(shown)}));
            said = shown;
            system_clock().sleep_ms(std::min<uint64_t>(end - now, kTickMs));
        }
    }
};

bool fetch_text(const ReleaseIn& in, const std::string& url, uint64_t cap, const std::string& what, std::string& out,
                Log& log, std::string& why)
{
    bool over = false, ok = false;
    HttpGot g;
    Tries t{in, url, log};
    do {
        out.clear();
        ok = http_get(url, agent(in), in.stall_ms, HttpAsk(), [&](const uint8_t* p, size_t n) {
            t.heard = system_clock().now_ms();
            over = out.size() + n > cap;
            if (!over)
                out.append((const char*)p, n);
            return !over;
        }, t.stop(), g);
        if (!g.note.empty())
            log.line("download " + url + ": " + g.note);
    } while (!ok && !over && t.again(g, 0));
    why = cancelled(in) ? kCancelled : over ? what + " is over " + std::to_string(cap) + " bytes" : g.why;
    if (!ok)
        log.line("download " + url + ": " + why + (g.detail.empty() ? "" : " (" + g.detail + ")"));
    return ok;
}

bool fetch_file(const ReleaseIn& in, const std::string& url, const std::string& path, const std::string& name,
                uint64_t size, uint64_t cap, const std::string& sha, Progress& pr, Log& log, std::string& why)
{
    std::string part = path + ".part";
    FILE* f = nullptr;
    std::optional<sig::Sha256> h;
    uint64_t got = 0;
    auto start = [&] {
        bool clear = f ? empty_file(f) : remove_file(part) && (f = open_new(part)) != nullptr;
        h.emplace();
        pr.done -= got;
        got = 0;
        return clear;
    };
    if (!start()) {
        why = part + " did not open";
        log.line("download " + url + ": " + why);
        return false;
    }
    bool over = false, wrote = true, ok = false;
    HttpGot g;
    HttpAsk ask;
    Tries t{in, url, log};
    t.answered = pr.done > 0;
    for (;;) {
        bool first = true;
        ok = http_get(url, agent(in), in.stall_ms, ask, [&](const uint8_t* p, size_t n) {
            t.heard = system_clock().now_ms();
            if (first && got && !g.start)
                wrote = start();
            first = false;
            got += n;
            over = got > cap;
            wrote = wrote && !over && fwrite(p, 1, n, f) == n;
            if (wrote) {
                h->add(p, n);
                pr.add(n);
            }
            return wrote;
        }, t.stop(), g);
        if (!g.note.empty())
            log.line("download " + url + ": " + g.note);
        if (ok && !g.sized && size && got < size) {
            ok = false;
            g.lost = true;
            g.why = "the connection broke";
            g.detail = std::to_string(got) + " of " + std::to_string(size) + " bytes";
        }
        if (ok || over || !wrote)
            break;
        bool other = ask.from && (g.status == 416 || (g.status == 206 && !g.fits));
        if (!other && !t.again(g, got))
            break;
        if (g.fits && !(g.status == 206 && g.tag.empty()))
            ask.tag = g.tag;
        if (got && (other || ask.tag.empty() || (g.status == 200 && first)) && !start()) {
            wrote = false;
            break;
        }
        ask.from = got;
        log.line("download " + url + ": from byte " + std::to_string(got) + (other ? ", " + g.detail : ""));
    }
    bool flushed = f && flush_file(f);
    if (f)
        fclose(f);
    uint8_t d[32];
    h->end(d);
    if (cancelled(in))
        why = kCancelled;
    else if (over)
        why = name + " is larger than expected";
    else if (!wrote || (ok && !flushed))
        why = part + " did not write";
    else if (!ok)
        why = g.why;
    else if (size && got != size)
        why = name + " is " + std::to_string(got) + " bytes, expected " + std::to_string(size);
    else if (!sha.empty() && hex(d, sizeof d) != sha)
        why = name + " does not match its expected SHA-256";
    else if (!rename_file(part, path))
        why = path + " did not write";
    if (!why.empty())
        remove_file(part);
    log.line("download " + url + ": " + (why.empty() ? std::to_string(got) + " bytes to " + path : why) +
             (g.detail.empty() ? "" : " (" + g.detail + ")"));
    return why.empty();
}

std::string release_folder(const std::string& data, const std::string& sha)
{
    return path_join(path_join(data, "releases"), sha);
}

bool clear_pair(const std::string& dir)
{
    bool gone = true;
    auto clear = [&](const UptBoard& b) {
        for (const std::string& f : {std::string(b.file), std::string(b.sig)})
            gone = remove_file(path_join(dir, f)) && remove_file(path_join(dir, f + ".part")) && gone;
    };
    clear(kA105Board);
    for (const UptBoard* b : kSonyBoards)
        if (sony_ships(*b))
            clear(*b);
    if (kDX160Ships)
        clear(kDX160Board);
    if (kM500Ships)
        clear(kM500Board);
    return gone;
}

void stale_pair(const std::string& dir, Log& log)
{
    log.line("releases: " + dir + " does not hold the bytes its name and the list give; " +
             (clear_pair(dir) ? "removed, fetched again" : "not all removed"));
}

Held load(const std::string& data, const Get& g, A105Release& r, std::string& why, Log& log)
{
    std::string dir = release_folder(data, g.sha), upt = path_join(dir, kA105Board.file);
    std::string sig = path_join(dir, kA105Board.sig);
    why = "not on this computer";
    if (!hex_form(g.sha, 64) || !file_exists(upt) || !file_exists(sig))
        return Held::Missing;
    if (sha256_file(upt) != g.sha || (!g.sig_sha.empty() && sha256_file(sig) != g.sig_sha)) {
        stale_pair(dir, log);
        return Held::Missing;
    }
    why = release_check(dir, release_policy(), r);
    if (!why.empty())
        return Held::Refused;
    if (!g.version.empty() && (r.version != g.version || r.seq != g.seq)) {
        why = "a105.upt is signed as funeOS " + journal_shown(r.version) + " seq " + std::to_string(r.seq) + ", not " +
              journal_shown(g.version) + " seq " + std::to_string(g.seq);
        return Held::Mislabeled;
    }
    return Held::Ok;
}

std::string bounds(const Entry& e)
{
    if (e.size < kUptHead || e.size > kA105Board.total)
        return "the release list names an a105.upt of " + std::to_string(e.size) + " bytes";
    if (!e.sig_size || e.sig_size > sig::kFwStatementMax)
        return "the release list names an a105.upt.sig of " + std::to_string(e.sig_size) + " bytes";
    return "";
}

bool listed(const std::vector<std::pair<std::string, std::string>>& in, const std::string& sha)
{
    for (const auto& p : in)
        if (p.first == sha)
            return true;
    return false;
}

Units read_units(const std::string& data, Log& log)
{
    Units u;
    std::vector<std::string> serials;
    std::string why;
    if (!unit_serials(data, serials, &why)) {
        log.line("releases: " + why);
        u.read = false;
        return u;
    }
    for (const std::string& s : serials) {
        std::string path = path_join(unit_dir(data, s), kJournalFile);
        if (!unit_key_ok(s) || !file_exists(path))
            continue;
        Journal j;
        if (!j.open(path, why, false)) {
            log.line("releases: " + why);
            u.read = false;
            continue;
        }
        Pin p;
        std::istringstream line(j.get("release"));
        line >> p.sha >> p.version >> p.seq;
        if (!j.flow_open() || p.sha.empty())
            continue;
        u.open.push_back(p.sha);
        if (journal_keeps_release(j))
            u.pins.push_back(p);
    }
    return u;
}

std::vector<Pin> load_pins(const std::string& data, const Units& units, A105Set& out, Log& log)
{
    std::vector<Pin> want;
    for (const Pin& p : units.pins) {
        auto same = [&](const Pin& w) { return w.sha == p.sha; };
        if (out.find(p.sha) || listed(out.refused, p.sha) || listed(out.failed, p.sha) ||
            std::any_of(want.begin(), want.end(), same))
            continue;
        A105Release r;
        std::string why;
        Get g;
        g.sha = p.sha;
        g.version = p.version;
        g.seq = p.seq;
        Held h = load(data, g, r, why, log);
        if (h == Held::Ok)
            out.kept.push_back(r);
        else if (h == Held::Refused)
            out.refused.push_back({p.sha, why});
        else if (h == Held::Mislabeled)
            out.failed.push_back({p.sha, why});
        else
            want.push_back(p);
        log.line("pin " + journal_shown(p.sha) + " " + journal_shown(p.version) + ": " +
                 (h == Held::Ok ? std::string("on this computer") : why));
    }
    return want;
}

void sig_recheck(const std::string& data, const Feed& f, const Units& units, std::vector<Pin>& want, A105Set& out,
                 Log& log)
{
    for (const Pin& p : units.pins) {
        auto at = std::find_if(out.refused.begin(), out.refused.end(),
                               [&](const std::pair<std::string, std::string>& r) { return r.first == p.sha; });
        const Entry* e = nullptr;
        for (const Entry& x : f.all)
            if (x.image && x.a105 && x.sha == p.sha)
                e = &x;
        std::string dir = release_folder(data, p.sha);
        if (at == out.refused.end() || !e || sha256_file(path_join(dir, kA105Board.sig)) == e->sig_sha)
            continue;
        stale_pair(dir, log);
        out.refused.erase(at);
        want.push_back(p);
    }
}

std::string built_check(const std::string& data, const Feed& f, Log& log)
{
    std::string path = path_join(data, kRecordFile), text, last, out;
    if (file_exists(path) && !read_file(path, text))
        return "the feed record " + path + " did not read";
    for (const std::string& l : lines_of(text)) {
        if (l.size() != 37 || l[16] != ' ' || !hex_form(l.substr(0, 16), 16) || stamp_s(l.substr(17)) < 0)
            return "the feed record " + path + " is damaged; move it away";
        if (l.compare(0, 16, f.key) == 0)
            last = l.substr(17);
        else
            out += l + "\n";
    }
    int64_t built = stamp_s(f.built);
    if (!last.empty() && built < stamp_s(last))
        return "the release list is older than one this computer read before";
    if (built - system_clock().unix_s() > kAheadS)
        return "this computer's clock is off by more than a day";
    if (last != f.built && !write_file(path, out + f.key + " " + f.built + "\n"))
        log.line("the feed record " + path + " did not write");
    return "";
}

uint32_t tool_seq(const std::string& v) { return sig::fwseq(v[0] == 'v' ? v : "v" + v); }

std::string feed_list(const ReleaseIn& in, bool dev, Feed& f, Log& log)
{
    f.origin = origin_of(in.feed, dev);
    if (f.origin.empty())
        return "the release list address " + journal_shown(in.feed) + " is not one this build reads";
    std::string body, sig, why;
    if (!fetch_text(in, in.feed, kListMax, "the release list", body, log, why) ||
        !fetch_text(in, in.feed + ".sig", kListSig, "the release list's signature", sig, log, why))
        return why;
    if (sig.size() != kListSig)
        return "the release list's signature is " + std::to_string(sig.size()) + " bytes";
    const Key* k = feed_key((const uint8_t*)sig.data());
    if (!k)
        return "the release list is signed with an unknown key";
    if (sig::verify_point(sig::Purpose::Feed, k->point, (const uint8_t*)body.data(), body.size(),
                          (const uint8_t*)sig.data() + sig::kIdLen) != sig::Verdict::Ok)
        return "the release list's signature does not verify";
    f.key = hex(k->id, sig::kIdLen);
    FeedList list;
    why = feed_parse(body, dev, list, journal_shown);
    f.built = list.built;
    f.release = entries_of(list.release);
    f.all = entries_of(list.all);
    if (!why.empty()) {
        log.line("the release list does not read: " + why);
        return "the release list does not read";
    }
    f.min_installer = list.min_installer;
    if (list.min_listed && !tool_seq(f.min_installer)) {
        log.line("the release list's minInstaller is no version: '" + journal_shown(f.min_installer) + "'");
        f.min_installer.clear();
    }
    log.line("release list " + in.feed + ": " + std::to_string(body.size()) + " bytes, key " + f.key + ", built " +
             f.built);
    return "";
}

std::string read_feed(const std::string& data, const ReleaseIn& in, bool dev, Feed& f, Log& log)
{
    std::string why = feed_list(in, dev, f, log);
    return why.empty() ? built_check(data, f, log) : why;
}

std::string outdated(const Feed& f, const ReleaseIn& in)
{
    uint32_t own = tool_seq(in.version), min = tool_seq(f.min_installer);
    return own && own < min ? fill(kInstallerOutdated, {kDownloadUrl}) : "";
}

template <class Has> const Entry* pick(const Feed& f, const std::string& want, Has has)
{
    const Entry* best = nullptr;
    for (const Entry& e : f.release)
        if (e.image && has(e) && (want.empty() || e.version == want) &&
            (!best || e.seq > best->seq || (e.seq == best->seq && stamp_s(e.published) > stamp_s(best->published))))
            best = &e;
    return best;
}

std::string feed_base(const std::string& origin, const FeedImage& r)
{
    return origin + (r.image ? "/fw/" : "/player/") + r.version + "/";
}

std::string fetch_pair(const std::string& data, const ReleaseIn& in, const Get& g, const UptBoard& b, Log& log)
{
    std::string dir = release_folder(data, g.sha), why;
    if (!make_dirs(dir))
        return "the folder " + dir + " could not be made";
    Progress pr{in, g.version};
    uint64_t cap = g.size ? g.size : b.total, sig_cap = g.sig_size ? g.sig_size : sig::kFwStatementMax;
    pr.total = cap + (g.sig.empty() ? sig_cap : 0);
    if (!fetch_file(in, g.base + b.file, path_join(dir, b.file), b.file, g.size, cap, g.sha, pr, log, why))
        return why;
    std::string sig = path_join(dir, b.sig);
    if (g.sig.empty())
        fetch_file(in, g.base + b.sig, sig, b.sig, g.sig_size, sig_cap, g.sig_sha, pr, log, why);
    else if (!write_file(sig, g.sig))
        why = sig + " did not write";
    return why;
}

void pins_wanted(const Feed& f, const Entry* latest, bool dev, const std::vector<Pin>& want, A105Set& out,
                 std::vector<Get>& gets)
{
    for (const Pin& p : want) {
        if (latest && p.sha == latest->sha)
            continue;
        const Entry* e = nullptr;
        for (const Entry& x : f.all)
            if (x.image && x.a105 && x.sha == p.sha)
                e = &x;
        bool form = dev && !p.seq ? build_name(p.version) : p.seq && sig::fwseq(p.version) == p.seq;
        if (!hex_form(p.sha, 64) || (!e && !form)) {
            out.refused.push_back({p.sha, "funeOS " + journal_shown(p.version) + " is not a release this installer "
                                          "downloads"});
            continue;
        }
        if (e && !bounds(*e).empty()) {
            out.failed.push_back({p.sha, bounds(*e)});
            continue;
        }
        Get g;
        g.sha = p.sha;
        g.version = e ? e->version : p.version;
        g.seq = e ? e->seq : p.seq;
        g.base = f.origin + "/fw/" + g.version + "/";
        if (e) {
            g.size = e->size;
            g.sig_size = e->sig_size;
            g.sig_sha = e->sig_sha;
            g.sig = e->sig;
        }
        gets.push_back(g);
    }
}

void prune(const std::string& data, const std::vector<std::string>& keep, Log& log)
{
    std::vector<std::string> names;
    std::string root = path_join(data, "releases"), why;
    if (!list_dir(root, names, &why))
        log.line("releases: " + why);
    for (const std::string& n : names) {
        std::string dir = path_join(root, n);
        if (!hex_form(n, 64) || std::find(keep.begin(), keep.end(), n) != keep.end() || is_link(dir))
            continue;
        log.line(clear_pair(dir) && remove_dir(dir) ? "releases: removed " + n : "releases: " + n + " stays");
    }
}

}

std::string a105_folder(const std::string& data, const ReleaseIn& in, A105Set& out, Log& log)
{
    out.folder = in.dir;
    out.offered = file_exists(path_join(in.dir, kA105Board.file));
    std::string why = release_check(in.dir, release_policy(), out.latest);
    out.has_latest = why.empty();
    out.none = why;
    if (!out.has_latest)
        return why;
    load_pins(data, read_units(data, log), out, log);
    out.lines.push_back(fill(kPutsVersion, {out.latest.version}));
    source_lines(origin_of(in.feed, !release_build()), {out.latest.version}, out);
    for (const std::string& l : out.lines)
        log.line(l);
    return "";
}

std::string installer_outdated(const ReleaseIn& in, Log& log)
{
    Feed f;
    return tool_seq(in.version) && feed_list(in, !release_build(), f, log).empty() ? outdated(f, in) : "";
}

std::string feed_newest(const std::string& data, const ReleaseIn& in, const std::string& board, FeedNewest& out,
                        Log& log)
{
    Feed f;
    std::string why = read_feed(data, in, !release_build(), f, log);
    if (!why.empty())
        return why;
    for (const Entry& e : f.release)
        for (FeedImage r : e.rows) {
            if (r.board != board)
                continue;
            r.base = feed_base(f.origin, r);
            if (out.any.sha.empty() || r.seq > out.any.seq)
                out.any = r;
            if (r.image && (out.image.sha.empty() || r.seq > out.image.seq))
                out.image = r;
        }
    return out.any.sha.empty() ? kNotListed : "";
}

std::string feed_images(const std::string& data, const ReleaseIn& in, const std::string& board,
                        std::vector<FeedImage>& out, Log& log)
{
    Feed f;
    std::string why = read_feed(data, in, !release_build(), f, log);
    out.clear();
    for (const Entry& e : f.release)
        for (const FeedImage& r : e.rows)
            if (why.empty() && r.image && r.board == board && r.seq >= kOldestSeq &&
                std::none_of(out.begin(), out.end(), [&](const FeedImage& x) { return x.version == r.version; }))
                out.push_back(r);
    std::sort(out.begin(), out.end(), [](const FeedImage& a, const FeedImage& b) { return a.seq > b.seq; });
    return why;
}

std::string a105_fetch(const std::string& data, const ReleaseIn& in, bool pair, A105Set& out, SonyFeed& sony,
                       Log& log)
{
    bool dev = !release_build();
    Units units = read_units(data, log);
    std::vector<Pin> want = pair ? load_pins(data, units, out, log) : std::vector<Pin>();
    Feed feed;
    std::string why = read_feed(data, in, dev, feed, log), list = why, space;
    const Entry* e = why.empty() ? pick(feed, in.want, [](const Entry& x) { return x.a105; }) : nullptr;
    sony.outdated = why.empty() ? outdated(feed, in) : "";
    out.offered = pair && (e != nullptr || !list.empty());
    for (size_t i = 0; i < kFeedCount; i++) {
        const Entry* best =
            why.empty() ? pick(feed, in.want, [i](const Entry& x) { return !x.sony[i].sha.empty(); }) : nullptr;
        if (best)
            sony.latest[i] = best->sony[i];
    }
    for (const Entry& x : feed.all)
        for (const FeedImage& s : x.sony)
            if (x.image && !s.sha.empty())
                sony.all.push_back(s);
    for (FeedImage& s : sony.latest)
        if (!s.sha.empty())
            s.base = feed_base(feed.origin, s);
    for (FeedImage& s : sony.all)
        s.base = feed_base(feed.origin, s);
    if (list.empty() && units.read) {
        std::vector<std::string> keep = units.open;
        if (e)
            keep.push_back(e->sha);
        for (const FeedImage& s : sony.latest)
            if (!s.sha.empty())
                keep.push_back(s.sha);
        prune(data, keep, log);
    }
    if (!pair && cancelled(in)) {
        out.cancelled = true;
        return kCancelled;
    }
    if (!pair)
        return list.empty() ? "" : fill(kNotDownloaded, {list, in.retry});
    if (list.empty())
        sig_recheck(data, feed, units, want, out, log);
    if (e)
        why = bounds(*e);
    else if (why.empty())
        why = kNotListed;
    std::vector<Get> gets;
    if (e && why.empty()) {
        Get g{e->sha, e->version, feed.origin + "/fw/" + e->version + "/", e->sig_sha, e->sig, e->size,
              e->sig_size, e->seq, true};
        Held h = load(data, g, out.latest, why, log);
        out.has_latest = h == Held::Ok;
        if (h == Held::Missing) {
            why.clear();
            gets.push_back(g);
        }
    }
    if (list.empty())
        pins_wanted(feed, e, dev, want, out, gets);
    else
        for (const Pin& p : want)
            out.failed.push_back({p.sha, list});
    if (cancelled(in)) {
        out.cancelled = true;
        return kCancelled;
    }
    uint64_t need = 0, have = 0;
    for (const Get& g : gets)
        need += (g.size ? g.size : kA105Board.total) + (g.sig_size ? g.sig_size : sig::kFwStatementMax);
    std::string short_why;
    if (need && !free_space(path_join(data, "releases"), have, &short_why)) {
        short_why = "the free space on " + data + " did not read (" + short_why + ")";
    } else if (need > have) {
        short_why = data + " has " + std::to_string(have / kMb) + " MB free, " +
                    std::to_string((need + kMb - 1) / kMb) + " MB needed";
        if (std::any_of(gets.begin(), gets.end(), [](const Get& g) { return g.latest; }))
            space = "The download needs " + std::to_string((need + kMb - 1) / kMb) + " MB free on " + data + " (now " +
                    std::to_string(have / kMb) + " MB). Free space on that drive, then " + in.rerun + ".";
    }
    if (!short_why.empty()) {
        for (const Get& g : gets)
            if (g.latest)
                why = short_why;
            else
                out.failed.push_back({g.sha, short_why});
        gets.clear();
    }
    for (const Get& g : gets) {
        A105Release r;
        std::string got = fetch_pair(data, in, g, kA105Board, log), held;
        if (cancelled(in)) {
            out.cancelled = true;
            return kCancelled;
        }
        Held h = got.empty() ? load(data, g, r, held, log) : Held::Missing;
        if (got.empty() && h != Held::Refused && h != Held::Ok)
            got = held;
        if (g.latest && h == Held::Ok) {
            out.latest = r;
            out.has_latest = true;
        } else if (g.latest) {
            why = got.empty() ? held : got;
        } else if (!got.empty()) {
            out.failed.push_back({g.sha, got});
        } else if (h == Held::Refused) {
            out.refused.push_back({g.sha, held});
        } else {
            out.kept.push_back(r);
        }
    }
    for (const Pin& p : want)
        if (e && p.sha == e->sha && !out.has_latest)
            out.failed.push_back({p.sha, why});
    std::string lost = !space.empty() ? space : "funeOS did not download (" + why + ").";
    if (out.has_latest) {
        out.lines.push_back(fill(kPutsVersion, {out.latest.version}));
        for (const FeedImage& r : e->rows)
            if (r.board == kA105Board.board)
                for (const std::string& l : r.notes)
                    out.news += "\n- " + l;
        source_lines(feed.origin, {e->version}, out);
    } else {
        out.none = !space.empty() ? lost : fill(kNotDownloaded, {why, in.retry});
        if (out.kept.empty()) {
            log.line(out.none);
            return out.none;
        }
        std::vector<std::string> versions;
        std::string shown;
        for (const A105Release& k : out.kept) {
            if (std::find(versions.begin(), versions.end(), k.version) == versions.end())
                shown += (shown.empty() ? "" : ", ") + k.version;
            versions.push_back(k.version);
        }
        out.lines.push_back(lost + " You go on with the install you started earlier, using funeOS " + shown + ".");
        source_lines(origin_of(in.feed, dev), versions, out);
    }
    for (const std::string& l : out.lines)
        log.line(l);
    return "";
}

std::string sony_check(const std::string& data, const std::string& sha, const UptBoard& b, A30Release& out)
{
    std::string dir = release_folder(data, sha), why = release_check(dir, release_policy(), b, out);
    if (why.empty() && out.sha_hex != sha)
        why = std::string(b.file) + " in " + dir + " is not the file its folder names";
    return why;
}

namespace {

std::string board_fetch(const std::string& data, const ReleaseIn& in, const SonyFeed& feed, const UptBoard& b,
                        const std::string& sha, Release& out,
                        const std::function<std::string(const std::string&)>& check, Log& log)
{
    const FeedImage* e = sha.empty() ? feed.of(b) : nullptr;
    for (const FeedImage& x : feed.all)
        if (!sha.empty() && x.board == b.board && x.sha == sha)
            e = &x;
    std::string want = e ? e->sha : sha;
    if (want.empty())
        return kNotListed;
    uint64_t cap = kUptHead;
    for (size_t i = 0; i < b.entries; i++)
        cap += (b.caps[i] + kUptHead - 1) / kUptHead * kUptHead;
    if (e && (e->size < kUptHead || e->size > cap))
        return "the release list names an " + std::string(b.file) + " of " + std::to_string(e->size) + " bytes";
    if (e && (!e->sig_size || e->sig_size > sig::kFwStatementMax))
        return "the release list names an " + std::string(b.sig) + " of " + std::to_string(e->sig_size) + " bytes";
    std::string dir = release_folder(data, want), why;
    auto named = [&] {
        why = check(want);
        if (why.empty() && e && (out.version != e->version || out.seq != e->seq))
            why = std::string(b.file) + " is signed as funeOS " + journal_shown(out.version) + " seq " +
                  std::to_string(out.seq) + ", not " + journal_shown(e->version) + " seq " + std::to_string(e->seq);
        return why.empty();
    };
    std::string sig = path_join(dir, b.sig);
    if (sony_kept(data, want, b)) {
        if (named() || !e || (out.sha_hex == e->sha && sha256_file(sig) == e->sig_sha))
            return why;
        stale_pair(dir, log);
    }
    if (!e)
        return kNotListed;
    uint64_t have = 0, need = e->size + e->sig_size;
    if (!free_space(path_join(data, "releases"), have, &why))
        return "the free space on " + data + " did not read (" + why + ")";
    if (need > have)
        return data + " has " + std::to_string(have / kMb) + " MB free, " + std::to_string((need + kMb - 1) / kMb) +
               " MB needed";
    Get g;
    g.sha = e->sha;
    g.version = e->version;
    g.base = e->base;
    g.sig_sha = e->sig_sha;
    g.sig = e->sig;
    g.size = e->size;
    g.sig_size = e->sig_size;
    g.seq = e->seq;
    why = fetch_pair(data, in, g, b, log);
    if (why.empty())
        named();
    return why;
}

template <class R>
std::string own_fetch(const std::string& data, const ReleaseIn& in, const SonyFeed& feed, const UptBoard& b,
                      const std::string& sha, R& out, Log& log)
{
    return board_fetch(data, in, feed, b, sha, out,
                       [&](const std::string& want) {
                           std::string why = release_check(release_folder(data, want), release_policy(), out);
                           return why.empty() && out.sha_hex != want
                                      ? std::string(b.file) + " is not the file the release list names"
                                      : why;
                       },
                       log);
}

}

std::string sony_fetch(const std::string& data, const ReleaseIn& in, const SonyFeed& feed, const UptBoard& b,
                       const std::string& sha, A30Release& out, Log& log)
{
    return board_fetch(data, in, feed, b, sha, out,
                       [&](const std::string& want) { return sony_check(data, want, b, out); }, log);
}

std::string dx160_fetch(const std::string& data, const ReleaseIn& in, const SonyFeed& feed,
                        const std::string& sha, DX160Release& out, Log& log)
{
    std::string why = own_fetch(data, in, feed, kDX160Board, sha, out, log);
    bool named = sha.empty() || std::any_of(feed.all.begin(), feed.all.end(), [&](const FeedImage& x) {
                     return x.board == kDX160Board.board && x.sha == sha;
                 });
    if (why.empty() || named)
        return why;
    log.line(why);
    return kNotListed;
}

std::string m500_fetch(const std::string& data, const ReleaseIn& in, const SonyFeed& feed, M500Release& out, Log& log)
{
    return own_fetch(data, in, feed, kM500Board, "", out, log);
}

bool sony_kept(const std::string& data, const std::string& sha, const UptBoard& b)
{
    std::string dir = release_folder(data, sha);
    return hex_form(sha, 64) && file_exists(path_join(dir, b.file)) && file_exists(path_join(dir, b.sig));
}

}
