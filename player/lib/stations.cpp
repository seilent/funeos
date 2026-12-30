#include "stations.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <map>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_set>
#include <utility>

#include "m3u.h"
#include "persist.h"
#include "util.h"

namespace fd {

namespace {

constexpr const char* kInf = "#extinf";

bool ends(const std::string& s, const char* ext)
{
    size_t n = strlen(ext);
    return s.size() > n && strcasecmp(s.c_str() + s.size() - n, ext) == 0;
}

std::string file_text(const std::vector<uint8_t>& raw)
{
    size_t skip = raw.size() >= 3 && raw[0] == 0xEF && raw[1] == 0xBB && raw[2] == 0xBF ? 3 : 0;
    const char* p = (const char*)raw.data() + skip;
    size_t n = raw.size() - skip;
    return utf8_valid(p, n) ? std::string(p, n) : latin1_to_utf8(p, n);
}

std::vector<std::string> lines_of(const std::string& text)
{
    std::vector<std::string> out;
    for (size_t a = 0; a < text.size();) {
        size_t b = text.find('\n', a);
        b = b == std::string::npos ? text.size() : b + 1;
        out.push_back(text.substr(a, b - a));
        a = b;
    }
    return out;
}

bool hls_text(const std::vector<std::string>& lines)
{
    return std::any_of(lines.begin(), lines.end(),
                       [](const std::string& l) { return trim(l).compare(0, 7, "#EXT-X-") == 0; });
}

bool inf_line(const std::string& line) { return m3u_fold(line.substr(0, 7)) == kInf; }

size_t inf_comma(const std::string& line)
{
    bool quoted = false;
    for (size_t i = 7; i < line.size(); i++) {
        if (line[i] == '"')
            quoted = !quoted;
        else if (line[i] == ',' && !quoted)
            return i;
    }
    return std::string::npos;
}

std::string inf_name(const std::string& line)
{
    size_t c = inf_comma(line);
    return c == std::string::npos ? "" : station_name(line.substr(c + 1));
}

bool pls_key(const std::string& line, const char* key, uint32_t& n, std::string& value)
{
    size_t k = strlen(key), i = k;
    if (strncasecmp(line.c_str(), key, k) != 0)
        return false;
    n = 0;
    for (; i < line.size() && i < k + 6 && line[i] >= '0' && line[i] <= '9'; i++)
        n = n * 10 + (uint32_t)(line[i] - '0');
    if (i == k || i >= line.size() || line[i] != '=')
        return false;
    value = trim(std::string_view(line).substr(i + 1));
    return true;
}

std::string radio_dir(const std::string& root)
{
    std::string found = kRadioDir;
    DIR* d = opendir(root.c_str());
    if (!d)
        return root + "/" + found;
    while (dirent* e = readdir(d)) {
        if (strcasecmp(e->d_name, kRadioDir) != 0)
            continue;
        found = e->d_name;
        if (found == kRadioDir)
            break;
    }
    closedir(d);
    return root + "/" + found;
}

int read_list(const std::string& path, std::vector<uint8_t>& raw)
{
    struct stat st;
    raw.clear();
    if (lstat(path.c_str(), &st) != 0)
        return errno == ENOENT || errno == ENOTDIR ? 0 : -errno;
    if (!S_ISREG(st.st_mode))
        return -EINVAL;
    if (st.st_size < 0 || (size_t)st.st_size > kStationFileMax)
        return -EFBIG;
    errno = 0;
    if (!read_file(path, raw, kStationFileMax, O_NOFOLLOW | O_NONBLOCK))
        return -(errno ? errno : EIO);
    return 1;
}

int read_own(const std::string& path, std::vector<uint8_t>& raw)
{
    int st = read_list(path, raw);
    if (st)
        return st;
    st = read_list(path + ".tmp", raw);
    return st > 0 ? 2 : st;
}

}

int StationSet::find(const std::string& url) const
{
    for (size_t i = 0; i < rows.size(); i++)
        if (rows[i].url == url)
            return (int)i;
    return -1;
}

std::string station_name(const std::string& s)
{
    std::string out;
    size_t n = 0;
    for (size_t i = 0; i < s.size(); i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20 || c == 0x7f)
            continue;
        bool tail = (c & 0xc0) == 0x80;
        if (!tail && n++ == kStationNameMax)
            break;
        out += (char)c;
    }
    return trim(out);
}

bool station_name_fits(const std::string& s)
{
    return (size_t)std::count_if(s.begin(), s.end(), [](char c) { return ((unsigned char)c & 0xc0) != 0x80; }) <=
           kStationNameMax;
}

uint64_t station_id(const std::string& url) { return hash64(url); }

bool station_file(const std::string& name)
{
    return !name.empty() && name[0] != '.' && (ends(name, ".m3u") || ends(name, ".m3u8") || ends(name, ".pls"));
}

std::vector<StationRow> parse_stations(const std::vector<uint8_t>& raw, bool pls, const StationClean& clean)
{
    std::vector<StationRow> out;
    std::string text = file_text(raw), name, value, url, host;
    const std::vector<std::string> lines = lines_of(text);
    if (!clean || hls_text(lines))
        return out;
    auto put = [&](const std::string& at, const std::string& named) {
        if (m3u_web_line(at) && at.size() <= kStationUrlMax && clean(at, url, host))
            out.push_back({named.empty() ? host : named, url, false});
    };
    if (!pls) {
        for (const std::string& l : lines) {
            std::string line = trim(l);
            if (line.empty())
                continue;
            if (line[0] == '#') {
                if (inf_line(line))
                    name = inf_name(line);
                continue;
            }
            put(line, std::exchange(name, std::string()));
        }
        return out;
    }
    std::map<uint32_t, std::pair<std::string, std::string>> all;
    for (const std::string& l : lines) {
        std::string line = trim(l);
        uint32_t n = 0;
        if (pls_key(line, "File", n, value))
            all[n].first = value;
        else if (pls_key(line, "Title", n, value))
            all[n].second = station_name(value);
    }
    for (const auto& e : all)
        put(e.second.first, e.second.second);
    return out;
}

StationSet read_stations(const std::string& root, const StationClean& clean)
{
    StationSet s;
    std::string dir = radio_dir(root);
    DIR* d = root.empty() ? nullptr : opendir(dir.c_str());
    if (!d)
        return s;
    std::vector<std::string> names;
    std::string own, kept;
    while (dirent* e = readdir(d)) {
        std::string n = e->d_name;
        if (strcasecmp(n.c_str(), kStationsFile) == 0) {
            if (own != kStationsFile)
                own = n;
        } else if (strcasecmp(n.c_str(), (std::string(kStationsFile) + ".tmp").c_str()) == 0) {
            kept = n.substr(0, n.size() - 4);
        } else if (station_file(n)) {
            names.push_back(std::move(n));
        }
    }
    closedir(d);
    std::sort(names.begin(), names.end(), [](const std::string& a, const std::string& b) {
        int c = strcasecmp(a.c_str(), b.c_str());
        return c ? c < 0 : a < b;
    });
    if (names.size() > kStationFilesMax) {
        fprintf(stderr, "funeos: radio: %zu lists in the folder, %zu read\n", names.size(), kStationFilesMax);
        names.resize(kStationFilesMax);
    }
    if (own.empty())
        own = kept;
    if (!own.empty())
        names.insert(names.begin(), own);
    std::unordered_set<std::string> seen;
    size_t left = 0;
    for (size_t i = 0; i < names.size(); i++) {
        const std::string& n = names[i];
        bool mine = !own.empty() && i == 0;
        std::vector<uint8_t> raw;
        int st = mine ? read_own(dir + "/" + n, raw) : read_list(dir + "/" + n, raw);
        if (st < 0) {
            fprintf(stderr, "funeos: radio: list %s not read: %s\n", n.c_str(), strerror(-st));
            s.unread = s.unread || mine;
            continue;
        }
        for (StationRow& r : parse_stations(raw, ends(n, ".pls"), clean)) {
            if (s.rows.size() >= kStationsMax) {
                left++;
                continue;
            }
            if (!seen.insert(r.url).second)
                continue;
            r.own = mine;
            s.rows.push_back(std::move(r));
        }
    }
    if (left)
        fprintf(stderr, "funeos: radio: %zu stations past %zu left out\n", left, kStationsMax);
    return s;
}

StationEdit edit_stations(const std::string& root, StationOp op, const std::string& url, const std::string& name,
                          const StationClean& clean, const std::string& to)
{
    std::string dir = radio_dir(root), file = dir + "/" + kStationsFile;
    if (DIR* d = opendir(dir.c_str())) {
        while (dirent* e = readdir(d))
            if (strcasecmp(e->d_name, kStationsFile) == 0) {
                file = dir + "/" + e->d_name;
                if (strcmp(e->d_name, kStationsFile) == 0)
                    break;
            }
        closedir(d);
    }
    std::vector<uint8_t> raw;
    int st = read_own(file, raw);
    if (st < 0)
        return StationEdit::Unreadable;
    std::string at, host, shown = station_name(name);
    std::vector<std::string> lines = lines_of(file_text(raw));
    if (hls_text(lines))
        return StationEdit::Unreadable;
    bool crlf = !lines.empty() && lines[0].size() > 1 && lines[0].compare(lines[0].size() - 2, 2, "\r\n") == 0;
    const std::string eol = crlf ? "\r\n" : "\n";
    size_t hit = SIZE_MAX, head = SIZE_MAX, inf = SIZE_MAX, rows = 0, named = SIZE_MAX;
    bool taken = false;
    std::vector<std::pair<size_t, size_t>> more;
    for (size_t i = 0; i < lines.size(); i++) {
        std::string line = trim(lines[i]);
        if (line.empty())
            continue;
        if (line[0] == '#') {
            if (inf_line(line))
                named = i;
            continue;
        }
        if (m3u_web_line(line) && line.size() <= kStationUrlMax && clean(line, at, host)) {
            rows++;
            taken = taken || at == to;
            if (at == url && hit == SIZE_MAX) {
                hit = i;
                inf = named;
                head = named != SIZE_MAX ? named : i;
            } else if (at == url) {
                more.push_back({named != SIZE_MAX ? named : i, i});
            }
        }
        named = SIZE_MAX;
    }
    if (op == StationOp::Change && to != url && taken)
        return StationEdit::Same;
    if (op == StationOp::Remove || op == StationOp::Change)
        for (auto it = more.rbegin(); it != more.rend(); ++it)
            lines.erase(lines.begin() + (long)it->first, lines.begin() + (long)it->second + 1);
    if (op == StationOp::Add) {
        if (hit != SIZE_MAX)
            return StationEdit::Same;
        if (rows >= kStationsMax)
            return StationEdit::Full;
        if (lines.empty())
            lines.push_back("#EXTM3U" + eol);
        else if (lines.back().back() != '\n')
            lines.back() += eol;
        lines.push_back("#EXTINF:-1," + shown + eol);
        lines.push_back(url + eol);
    } else if (hit == SIZE_MAX) {
        return StationEdit::Failed;
    } else if (op != StationOp::Remove) {
        if (op == StationOp::Change && to != url)
            lines[hit] = to + eol;
        if (inf == SIZE_MAX) {
            lines.insert(lines.begin() + (long)hit, "#EXTINF:-1," + shown + eol);
        } else {
            size_t c = inf_comma(lines[inf]);
            lines[inf] = (c == std::string::npos ? std::string("#EXTINF:-1") : lines[inf].substr(0, c)) + "," + shown +
                         eol;
        }
    } else {
        lines.erase(lines.begin() + (long)head, lines.begin() + (long)hit + 1);
    }
    std::string out;
    for (const std::string& l : lines)
        out += l;
    if (out.size() > kStationFileMax)
        return StationEdit::Full;
    const bool lone = st == 2;
    if (!mkdirs(dir) ||
        !write_atomic(file, out.data(), out.size(), lone ? file + ".new" : "", 0644, WriteForm::Synced)) {
        fprintf(stderr, "funeos: radio: %s not written: %s\n", kStationsFile, strerror(errno));
        return StationEdit::Failed;
    }
    if (lone && unlink((file + ".tmp").c_str()) != 0 && errno != ENOENT)
        fprintf(stderr, "funeos: radio: %s.tmp not removed: %s\n", kStationsFile, strerror(errno));
    return StationEdit::Ok;
}

StationStore::StationStore(Persist& persist, StationClean clean, std::function<void()> wake, bool card)
    : persist_(persist), clean_(std::move(clean)), card_(card)
{
    out_->wake = std::move(wake);
}

void StationStore::land(const std::shared_ptr<Out>& out, uint32_t gen, const std::string& root,
                        const StationClean& clean, bool card)
{
    StationSet read = read_stations(root, clean);
    for (StationRow& r : read.rows)
        r.card = card;
    std::shared_ptr<const StationSet> s = std::make_shared<const StationSet>(std::move(read));
    std::function<void()> wake;
    {
        std::lock_guard<std::mutex> g(out->mu);
        if (gen != out->gen)
            return;
        out->set = std::move(s);
        wake = out->wake;
    }
    if (wake)
        wake();
}

void StationStore::told(const std::shared_ptr<Out>& out, StationDone d)
{
    std::function<void()> wake;
    {
        std::lock_guard<std::mutex> g(out->mu);
        out->done.push_back(std::move(d));
        wake = out->wake;
    }
    if (wake)
        wake();
}

void StationStore::set_root(const std::string& root)
{
    if (root == root_)
        return;
    root_ = root;
    {
        std::lock_guard<std::mutex> g(out_->mu);
        out_->gen++;
        out_->set.reset();
    }
    loaded_ = false;
    if (!set_->rows.empty()) {
        set_ = std::make_shared<const StationSet>();
        rev_++;
    }
    refresh();
}

void StationStore::refresh()
{
    if (root_.empty())
        return;
    uint32_t gen;
    {
        std::lock_guard<std::mutex> g(out_->mu);
        gen = out_->gen;
    }
    persist_.call(root_ + "/" + kRadioDir, [out = out_, gen, root = root_, clean = clean_, card = card_] {
        land(out, gen, root, clean, card);
    }, nullptr, false);
}

bool StationStore::edit(StationOp op, const std::string& url, const std::string& name, uint32_t id,
                        const std::string& to)
{
    if (root_.empty())
        return false;
    uint32_t gen;
    {
        std::lock_guard<std::mutex> g(out_->mu);
        gen = out_->gen;
    }
    StationDone d{op, StationEdit::Failed, name, id};
    persist_.call(root_ + "/" + kRadioDir + "/" + kStationsFile,
                  [out = out_, gen, root = root_, clean = clean_, card = card_, op, url, name, to, d]() mutable {
                      d.result = edit_stations(root, op, url, name, clean, to);
                      told(out, d);
                      land(out, gen, root, clean, card);
                  },
                  [out = out_, d] { told(out, d); });
    return true;
}

bool StationStore::take()
{
    std::shared_ptr<const StationSet> s;
    {
        std::lock_guard<std::mutex> g(out_->mu);
        s = std::move(out_->set);
        out_->set.reset();
        for (StationDone& d : out_->done)
            done_.push_back(std::move(d));
        out_->done.clear();
    }
    if (!s)
        return false;
    loaded_ = true;
    if (*s == *set_)
        return false;
    set_ = std::move(s);
    rev_++;
    return true;
}

StationPlaces::StationPlaces(Persist& persist, const StationClean& clean, const std::function<void()>& wake)
    : card_(persist, clean, wake, true), inside_(persist, clean, wake, false)
{
}

void StationPlaces::set_roots(const std::string& card, const std::string& inside)
{
    card_.set_root(card);
    inside_.set_root(inside == card ? std::string() : inside);
    join();
}

void StationPlaces::refresh()
{
    card_.refresh();
    inside_.refresh();
}

bool StationPlaces::loaded() const
{
    return stored() && (card_.root().empty() || card_.loaded()) && (inside_.root().empty() || inside_.loaded());
}

bool StationPlaces::edit(StationOp op, const std::string& url, const std::string& name, uint32_t id,
                         const std::string& to)
{
    int i = op == StationOp::Add ? -1 : set_->find(url);
    const bool card = i < 0 ? on_card() : set_->rows[(size_t)i].card;
    if (!card && on_card() && !card_.loaded())
        return false;
    const uint32_t key = ++key_;
    const int in = card ? inside_.set()->find(url) : -1;
    const bool twin = in >= 0 && inside_.set()->rows[(size_t)in].own;
    Asked a{key, 1, {op, StationEdit::Ok, name, id}, {}};
    if (twin && op == StationOp::Remove && inside_.edit(op, url, name, key, to))
        a.left++;
    if (twin && op == StationOp::Change && to != url)
        a.twin = url;
    if (!(card ? card_ : inside_).edit(op, url, name, key, to))
        return false;
    asked_.push_back(std::move(a));
    return true;
}

void StationPlaces::ended(StationStore& s)
{
    for (const StationDone& d : s.take_done()) {
        auto a = std::find_if(asked_.begin(), asked_.end(), [&](const Asked& x) { return x.key == d.id; });
        if (a == asked_.end())
            continue;
        a->done.result = std::max(a->done.result, d.result);
        if (d.result == StationEdit::Ok && !a->twin.empty() &&
            inside_.edit(StationOp::Remove, std::exchange(a->twin, std::string()), d.name, a->key, std::string()))
            continue;
        if (--a->left > 0)
            continue;
        done_.push_back(std::move(a->done));
        asked_.erase(a);
    }
}

bool StationPlaces::take()
{
    card_.take();
    inside_.take();
    ended(card_);
    ended(inside_);
    return join();
}

bool StationPlaces::join()
{
    if (card_.rev() == card_rev_ && inside_.rev() == inside_rev_)
        return false;
    card_rev_ = card_.rev();
    inside_rev_ = inside_.rev();
    const std::shared_ptr<const StationSet>& c = card_.set(), &in = inside_.set();
    if (in->rows.empty() || c->rows.empty()) {
        set_ = in->rows.empty() ? c : in;
    } else {
        StationSet all = *c;
        std::unordered_set<std::string> seen;
        for (const StationRow& r : c->rows)
            seen.insert(r.url);
        for (const StationRow& r : in->rows)
            if (all.rows.size() < kStationsMax && !seen.count(r.url))
                all.rows.push_back(r);
        all.unread = c->unread || in->unread;
        set_ = std::make_shared<const StationSet>(std::move(all));
    }
    rev_++;
    return true;
}

}
