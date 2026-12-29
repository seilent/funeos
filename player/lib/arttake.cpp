#include "arttake.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <sys/stat.h>
#include <tuple>
#include <unistd.h>

#include "../core/jpeg.h"
#include "../core/logevent.h"
#include "art.h"
#include "cards.h"
#include "library.h"
#include "lrc.h"
#include "section.h"
#include "util.h"

namespace fd {

namespace {

constexpr size_t kCopyNameMax = 120;

bool fetched(const LogEntry& e)
{
    return e.prov.by_kind == LogBy::Service && e.prov.source != fetch_src_name(FetchSrc::Hand);
}

void no(ArtIn& in, const char* why) { in.took.no.push_back({"", why}); }

void never(ArtIn& in, const char* why)
{
    no(in, why);
    in.took.unfit.push_back(in.entry.key);
}

bool copied(ArtIn& in, uint32_t crc)
{
    if (in.copied && in.copy_crc == crc)
        return true;
    in.copied = false;
    in.copy_crc = crc;
    in.took.copy = true;
    return false;
}

const char* put_why(LogPut r) { return r == LogPut::Older ? "changed" : "not entered"; }

const char* push_why(PushCode c)
{
    return c == PushCode::NoSpace ? "no room" : c == PushCode::ReadOnly ? "read only" : "not written";
}

uint16_t le16(const std::string& v, size_t at) { return (uint16_t)((uint8_t)v[at] | (uint8_t)v[at + 1] << 8); }

uint32_t le32(const std::string& v, size_t at) { return le16(v, at) | (uint32_t)le16(v, at + 2) << 16; }

bool photo_head(const LogEntry& e, bool src, ImgHead& h)
{
    const std::string& v = e.item.value;
    size_t n = v.size() < 4 ? 0 : le16(v, 2), tail = src ? 4 : 0;
    if (v.size() < 4 || v.size() != 4 + n + tail)
        return false;
    h.name = e.item.name;
    h.source = e.prov.source;
    h.credit = e.prov.credit;
    h.origin = (uint8_t)v[0] & (kOriginLibrary | kOriginPhone);
    h.wrong = v[1] != 0;
    h.mbid = v.substr(4, n);
    h.full = src;
    if (src) {
        h.fx = le16(v, 4 + n);
        h.fy = le16(v, 6 + n);
    }
    return true;
}

bool same_bytes(const std::string& path, const std::string& text)
{
    std::vector<uint8_t> b;
    return read_file(path, b, text.size() + 1) && b.size() == text.size() &&
           std::equal(b.begin(), b.end(), (const uint8_t*)text.data());
}

}

std::vector<std::string> art_store_rels(LogKind kind, uint64_t key, const std::string& name, bool area)
{
    std::string top = std::string(area ? kAreaPrefix : "") + kCardDir;
    if (kind == LogKind::Lyric)
        return {lrc_store_path(top, area ? log_view(name) : name)};
    if (kind == LogKind::Cover) {
        std::vector<std::string> v = {cover_store_path(top, hash64(area ? log_view_album(name) : name))};
        if (area && log_view_album(name) != name)
            v.push_back(cover_store_path(top, hash64(name)));
        return v;
    }
    if (kind != LogKind::Artist && kind != LogKind::Source)
        return {};
    std::string jpg = top + "/art" + ArtistStore::file_of(kind == LogKind::Source, key);
    return {jpg, jpg + ".old"};
}

std::string lyric_copy_name(const std::string& rel)
{
    size_t cut = rel.rfind('#');
    bool sub = cut != std::string::npos && cut + 1 < rel.size() &&
               rel.find_first_not_of("0123456789", cut + 1) == std::string::npos;
    std::string beside = lrc_path(sub ? rel.substr(0, cut) : rel);
    return sub ? beside.substr(0, beside.size() - 4) + rel.substr(cut) + ".lrc" : beside;
}

std::string photo_copy_name(const std::string& artist)
{
    std::string n;
    for (char c : artist)
        n += (unsigned char)c < ' ' || c == 0x7f || std::string("/\\:*?\"<>|").find(c) != std::string::npos ? '_' : c;
    if (n.size() > kCopyNameMax) {
        size_t at = kCopyNameMax;
        while (at && ((unsigned char)n[at] & 0xc0) == 0x80)
            at--;
        n.resize(at);
    }
    n = trim(n);
    while (!n.empty() && n.back() == '.')
        n.pop_back();
    if (n.empty() || n[0] == '.')
        n = "_" + n;
    return "Pictures/" + n + ".jpg";
}

bool ArtService::take_room(ArtIn& in, bool area)
{
    FetchRoom r = in.entry.kind == LogKind::Cover || fetched(in.entry) ? fetch_room(area) : FetchRoom::Room;
    if (r == FetchRoom::Full)
        no(in, "no room");
    in.took.in_use = r == FetchRoom::Unknown;
    return r == FetchRoom::Room;
}

uint64_t ArtService::take_scope(ArtIn& in, bool area) const
{
    uint64_t want = area ? in.internal : in.card;
    if (want && log_card(area) == want && !store_dir(area).empty())
        return want;
    in.took.held = true;
    return 0;
}

bool ArtService::take_judged(ArtIn& in, uint64_t scope, TakeMine& m)
{
    const LogEntry& t = in.entry;
    LogRec r;
    bool found = log_->find(scope, t.kind, t.key, r);
    m.known = found && !r.tomb && log_parse(r.entry, m.entry);
    bool gone = m.known && (m.entry.item.flags & kLogGone);
    m.live = m.known && !gone && r.here;
    m.fetched = m.known && fetched(m.entry);
    m.own = found && std::tie(r.hlc, r.origin) > std::tie(t.hlc, t.origin);
    bool same = found && r.hlc == t.hlc && r.origin == t.origin, chosen = !m.fetched && (m.live || gone);
    if (!same && (in.under || (fetched(t) ? !m.own && !chosen : !m.own || m.fetched)))
        return true;
    no(in, "changed");
    return false;
}

LogPut ArtService::take_put(uint64_t scope, LogEntry e, bool own)
{
    e.item.flags = (uint8_t)(e.item.flags & (own ? kLogGone : (uint8_t)~kLogMoved));
    e.item.moved = 0;
    return own ? log_->change(scope, e.kind, e.key, e.item, e.prov) : log_->apply(scope, log_bytes(e));
}

void ArtService::take_owe(uint64_t scope, LogEntry e, bool own, LogPut r)
{
    if (r != LogPut::NotReady && r != LogPut::Full)
        return;
    take_owed_.erase(std::remove_if(take_owed_.begin(), take_owed_.end(),
                                    [&](const auto& o) { return o->entry.kind == e.kind && o->entry.key == e.key; }),
                     take_owed_.end());
    take_owed_.push_back(std::make_shared<const TakeOwed>(TakeOwed{scope, std::move(e), own}));
    finds_owed_ = true;
}

void ArtService::take_again()
{
    if (!log_)
        return;
    std::vector<std::shared_ptr<const TakeOwed>> owed, later;
    owed.swap(take_owed_);
    for (const auto& p : owed) {
        const TakeOwed& o = *p;
        const LogItem& i = o.entry.item;
        const bool area = o.scope != log_card(false), src = o.entry.kind == LogKind::Source;
        const bool out = area && o.scope != log_card(true);
        if (out || (o.entry.kind == LogKind::Cover ? !stores(area).cover.ready() : walk_gate() != PushCode::Ok)) {
            later.push_back(p);
            continue;
        }
        bool same = false;
        if (i.flags & kLogGone) {
            same = src ? !store_.source(o.entry.key) : !art_entry(o.entry.key);
        } else if (o.entry.kind == LogKind::Cover) {
            const uint64_t keys[] = {hash64(i.name), hash64(log_view_album(i.name))};
            for (uint64_t k : keys) {
                uint32_t size = 0, mtime = 0;
                same = same || (stores(area).cover.meta_of(k, size, mtime) && size == i.size && mtime == i.mtime);
            }
        } else if (const ArtistEntry* e = src ? store_.source(o.entry.key) : art_entry(o.entry.key)) {
            same = e->crc == i.crc && e->size == i.size;
        }
        if (same)
            take_owe(o.scope, o.entry, o.own, take_put(o.scope, o.entry, o.own));
    }
    take_owed_.insert(take_owed_.end(), later.begin(), later.end());
}

const std::vector<std::pair<uint64_t, uint32_t>>& ArtService::take_at(bool artists)
{
    std::vector<std::pair<uint64_t, uint32_t>>& at = take_at_[artists];
    if (take_snap_[artists].lock() == plays_snap_)
        return at;
    const Snapshot& s = *plays_snap_;
    at.clear();
    at.reserve(artists ? s.artists() : s.albums());
    for (uint32_t i = 0; i < (artists ? s.artists() : s.albums()); i++)
        at.push_back({artists ? artist_key(s.str(s.artist(i).name)) : album_key(s, i), i});
    std::sort(at.begin(), at.end());
    take_snap_[artists] = plays_snap_;
    return at;
}

bool ArtService::take_cut(void* p)
{
    ArtService& s = *(ArtService*)p;
    if (s.opts_.on_render)
        s.opts_.on_render();
    return s.holding_.load() || s.quit_.load() || s.log_->playing();
}

void ArtService::take_mine(ArtIn& in, uint64_t scope, const LogEntry& mine)
{
    LogItem it = mine.item;
    it.flags = 0;
    LogPut r = log_->change(scope, in.entry.kind, in.entry.key, it, mine.prov);
    if (r == LogPut::Stored)
        in.took.took = 1;
    else
        no(in, put_why(r));
}

void ArtService::take_gone(ArtIn& in, uint64_t scope, bool own)
{
    LogPut r = take_put(scope, in.entry, own);
    if (in.entry.kind != LogKind::Lyric)
        take_owe(scope, in.entry, own, r);
    if (r == LogPut::Stored)
        in.took.took = 1;
    else
        no(in, put_why(r));
}

void ArtService::drop_lyric(ArtIn& in)
{
    const LogItem& i = in.entry.item;
    const std::string rel = in.area ? log_view(i.name) : i.name;
    const std::string dir = store_dir(in.area), path = lrc_store_path(dir, rel);
    const uint64_t scope = take_scope(in, in.area), key = lrc_store_key(rel);
    if (!scope)
        return;
    if (fetch_stopped(in.area))
        return no(in, "read only");
    if (!plays_snap_ || !tabs().on || !stores_ready(in.area) || tag_due(key)) {
        in.took.in_use = true;
        return;
    }
    TakeMine m;
    if (!take_judged(in, scope, m))
        return;
    std::vector<uint8_t> old;
    FetchSrc from = FetchSrc::None;
    bool had = read_file(path, old, kLrcCap), ro = false;
    if (!had && errno != ENOENT)
        return no(in, "not readable");
    bool named = had && lrc_prov(old.data(), old.size(), from, ro);
    if (had && m.live && !m.fetched && (!named || from == FetchSrc::Hand) &&
        !copied(in, crc32(old.data(), old.size()))) {
        in.copy_text.assign(old.begin(), old.end());
        lrc_prov_strip(in.copy_text);
        in.copy_to = lyric_copy_name(rel);
        return;
    }
    uint64_t was = 0;
    if (had && lrc_store_del(dir, rel, &was) != LrcCode::Ok)
        return no(in, "not written");
    take_gone(in, scope, m.own);
    if (!in.took.took) {
        if (had && !write_atomic(path, old.data(), old.size(), path + ".part"))
            fprintf(stderr, "funeos: sync: lyric of %s not put back: %s\n", i.name.c_str(), strerror(errno));
        return;
    }
    if (!had)
        return;
    phone_del(key, was, in.area);
    note_fill();
    uint32_t t = take_track(rel);
    LrcDone d;
    d.kind = LrcJob::Take;
    d.asked.push_back(t < plays_snap_->tracks() ? plays_snap_->track(t).id : key);
    std::lock_guard<std::mutex> l(mu_);
    lrc_done_.push_back(std::move(d));
}

void ArtService::take_lyric(ArtIn& in)
{
    const LogItem& i = in.entry.item;
    const std::string rel = in.area ? log_view(i.name) : i.name;
    const std::string dir = store_dir(in.area), path = lrc_store_path(dir, rel);
    const uint64_t scope = take_scope(in, in.area), key = lrc_store_key(rel);
    if (!scope)
        return;
    if (fetch_stopped(in.area))
        return no(in, "read only");
    if (!plays_snap_ || !tabs().on || !stores_ready(in.area) || tag_due(key)) {
        in.took.in_use = true;
        return;
    }
    TakeMine m;
    if (!take_judged(in, scope, m))
        return;
    StoreIndex& ix = stores(in.area).lrc;
    std::vector<uint8_t> old;
    bool had = read_file(path, old, kLrcCap), ro = false;
    FetchSrc was_from = FetchSrc::None, from = FetchSrc::None;
    bool named = had && lrc_prov(old.data(), old.size(), was_from, ro);
    if (had && !m.known) {
        in.took.in_use = finds_owed_ || finds_late();
        if (!in.took.in_use)
            no(in, "not entered");
        return;
    }
    uint64_t was = had ? old.size() : 0;
    if (!take_room(in, in.area))
        return;
    if (ix.bytes() + (i.size > was ? i.size - was : 0) > lrc_cap(in.area))
        return never(in, "no room");
    if (in.want) {
        in.took.took = 1;
        return;
    }
    const std::string& text = *in.data;
    bool landed = false, over = in.under || (!fetched(in.entry) && m.fetched);
    LrcCode c = lrc_store_fits(path, text, over);
    if (c == LrcCode::Synced || c == LrcCode::Syllable) {
        LogEntry mine = m.entry;
        struct stat st;
        mine.item.name = i.name;
        mine.item.size = old.size();
        mine.item.crc = crc32(old.data(), old.size());
        mine.item.mtime = stat(path.c_str(), &st) == 0 ? (int64_t)st.st_mtime : 0;
        return take_mine(in, scope, mine);
    }
    if (c != LrcCode::Ok)
        return never(in, "not readable");
    if (had && m.live && !m.fetched && (!named || was_from == FetchSrc::Hand) &&
        !copied(in, crc32(old.data(), old.size()))) {
        in.copy_text.assign(old.begin(), old.end());
        lrc_prov_strip(in.copy_text);
        in.copy_to = lyric_copy_name(rel);
        return;
    }
    c = lrc_store_write(dir, rel, text, &was, nullptr, &landed, true);
    if (c != LrcCode::Ok && !landed)
        return no(in, c == LrcCode::NoSpace ? "no room" : c == LrcCode::ReadOnly ? "read only" : "not written");
    uint32_t t = take_track(rel);
    ix.add(key, was, text.size(), t);
    LogEntry e = in.entry;
    struct stat st;
    LogPut r = LogPut::NotReady;
    bool there = same_bytes(path, text) && stat(path.c_str(), &st) == 0;
    if (there) {
        e.item.mtime = st.st_mtime;
        r = take_put(scope, std::move(e), m.own);
    }
    if (r != LogPut::Stored) {
        bool back = had ? write_atomic(path, old.data(), old.size(), path + ".part") : unlink(path.c_str()) == 0;
        if (!back)
            fprintf(stderr, "funeos: sync: lyric of %s not put back: %s\n", i.name.c_str(), strerror(errno));
        else if (had)
            ix.add(key, text.size(), old.size(), t);
        else
            ix.remove(key, text.size());
        return no(in, there ? put_why(r) : "not written");
    }
    uint8_t lk = (uint8_t)FetchKind::Lyrics;
    uint16_t day = (uint16_t)std::max(today_, 0);
    if (fetched(in.entry) && lrc_prov((const uint8_t*)text.data(), text.size(), from, ro) && from != FetchSrc::None)
        tabs().kept.put({key, 0, lk, (uint8_t)from, (uint8_t)(kKeptSearched | (ro ? kKeptRo : 0)), 0, day}, today_);
    else
        tabs().kept.drop(lk, key, 0);
    tabs().marks.drop(lk, key, 0);
    note_fill();
    LrcDone d;
    d.kind = LrcJob::Take;
    d.asked.push_back(t < plays_snap_->tracks() ? plays_snap_->track(t).id : key);
    in.took.took = 1;
    std::lock_guard<std::mutex> l(mu_);
    lrc_done_.push_back(std::move(d));
}

uint32_t ArtService::take_track(const std::string& rel) const
{
    const Snapshot& s = *plays_snap_;
    uint64_t id = lrc_store_key(rel);
    PathRec pr;
    for (uint32_t t = 0; t < s.tracks(); t++)
        if (s.track(t).id == id && s.path(t, pr) && track_key(pr.path, track_sub(s.track(t))) == rel)
            return t;
    return kStoreNoTrack;
}

void ArtService::take_cover(ArtIn& in)
{
    const LogItem& i = in.entry.item;
    if (!plays_snap_) {
        in.took.in_use = true;
        return;
    }
    const Snapshot& s = *plays_snap_;
    const std::vector<std::pair<uint64_t, uint32_t>>& at = take_at(false);
    uint32_t a = s.albums();
    for (uint64_t k : {hash64(i.name), hash64(log_view_album(i.name))})
        for (auto it = std::lower_bound(at.begin(), at.end(), std::make_pair(k, 0u));
             a == s.albums() && it != at.end() && it->first == k; ++it)
            a = k == hash64(i.name) || album_in_area(s, it->second) ? it->second : a;
    if (a == s.albums())
        return never(in, "album not here");
    const bool area = album_in_area(s, a);
    const uint64_t scope = take_scope(in, area), key = album_key(s, a);
    if (!scope)
        return;
    if (s.album(a).art_kind)
        return never(in, "has its own cover");
    if (fetch_stopped(area))
        return no(in, "read only");
    if (!tabs().on || !stores_ready(area) || !arena_ready()) {
        in.took.in_use = true;
        return;
    }
    TakeMine m;
    if (!take_judged(in, scope, m))
        return;
    StoreIndex& ix = stores(area).cover;
    uint32_t was_size = 0, was_time = 0;
    bool had = ix.has(key);
    (void)ix.meta_of(key, was_size, was_time);
    if (!take_room(in, area))
        return;
    if (ix.bytes() - std::min<uint64_t>(ix.bytes(), was_size) + i.size > cover_cap(area))
        return never(in, "no room");
    if (in.want) {
        in.took.took = 1;
        return;
    }
    const std::string path = cover_store_path(store_dir(area), key);
    JpegInfo info;
    if (!jpeg_check((const uint8_t*)in.data->data(), in.data->size(), arena_, info))
        return never(in, "not readable");
    uint32_t mtime = had ? was_time : 0;
    LrcCode c = cover_write(path, *in.data, info.crc, mtime);
    if (c != LrcCode::Ok)
        return no(in, c == LrcCode::NoSpace ? "no room" : c == LrcCode::ReadOnly ? "read only" : "not written");
    if (had)
        cover_forget(path, was_time, was_size, area);
    ix.add(key, was_size, i.size, a, mtime);
    uint8_t ck = (uint8_t)FetchKind::Cover;
    FetchSrc from = fetch_src_of(in.entry.prov.source);
    tabs().kept.put({key, 0, ck, (uint8_t)from, 0, 0, (uint16_t)std::max(today_, 0)}, today_);
    tabs().marks.drop(ck, key, 0);
    cover_note(key, (uint32_t)i.size, mtime, area);
    note_fill();
    LogEntry e = in.entry;
    e.item.crc = info.crc;
    e.item.mtime = mtime;
    LogPut r = take_put(scope, e, m.own);
    if (r == LogPut::Stored) {
        in.took.took = 1;
        return;
    }
    if (had)
        take_owe(scope, std::move(e), m.own, r);
    else
        (void)evict_key(ix, FetchKind::Cover, key, false);
    no(in, put_why(r));
}

void ArtService::take_photo(ArtIn& in)
{
    const LogEntry& t = in.entry;
    const bool src = t.kind == LogKind::Source;
    if (!artists_)
        return never(in, "not on this player");
    const uint64_t scope = take_scope(in, false), key = t.key;
    if (!scope)
        return;
    PushCode g = walk_gate();
    if (g != PushCode::Ok && g != PushCode::Busy)
        return no(in, push_why(g));
    const int svc = store_.svc_block(key), unit = store_.unit_block(key);
    publish_read();
    if (g == PushCode::Busy || !plays_snap_ || active_push_ || store_.pushing() || svc < 0 || unit < 0 ||
        (src && full_gate() != PushCode::Ok) || !arena_ready()) {
        in.took.in_use = true;
        return;
    }
    const std::vector<std::pair<uint64_t, uint32_t>>& at = take_at(true);
    auto here = std::lower_bound(at.begin(), at.end(), std::make_pair(key, 0u));
    if (here == at.end() || here->first != key)
        return never(in, "artist not here");
    ImgHead h;
    if (!photo_head(t, src, h))
        return never(in, "not readable");
    if (fetched(t) && (svc > 0 || unit > 0))
        return never(in, "blocked here");
    TakeMine m;
    if (!take_judged(in, scope, m))
        return;
    const ArtistEntry* had = src ? store_.source(key) : art_entry(key);
    if (!take_room(in, false))
        return;
    if (in.want) {
        in.took.took = 1;
        return;
    }
    const uint8_t* p = (const uint8_t*)in.data->data();
    size_t n = in.data->size();
    bool progressive = false;
    if (!jpeg_info(p, n, h.w, h.h, progressive))
        return never(in, "not readable");
    std::vector<uint8_t>& out = in.made;
    if (!src && (h.w != bd_w_ || h.h != bd_h_)) {
        if (fetched(t) && m.fetched && !in.under && had && m.live && (h.w < bd_w_ || h.h < bd_h_))
            return take_mine(in, scope, m.entry);
        if (!unit_fits(h.w, h.h, bd_w_, bd_h_))
            return never(in, "photo too small");
        std::string why;
        RenderPoll poll{take_cut, this};
        Render r = !out.empty()        ? Render::Ok
                   : take_cut(this)    ? Render::Cut
                                       : render_backdrop_mem(p, n, bd_w_, bd_h_, kSvcPictureMaxSide, arena_, poll, out,
                                                             nullptr, &why);
        if (r == Render::Held || r == Render::Cut) {
            out.clear();
            in.took.held = holding_.load();
            in.took.in_use = !in.took.held;
            return;
        }
        if (r != Render::Ok) {
            out.clear();
            log_event("funeos: sync: photo of %s: %s\n", h.name.c_str(), why.c_str());
            return never(in, "not readable");
        }
        p = out.data();
        n = out.size();
        h.w = bd_w_;
        h.h = bd_h_;
    }
    if (had && m.live && !m.fetched && (src || !store_.source(key)) && !copied(in, had->crc)) {
        in.copy_from = src ? store_.source_path(key) : store_.image_path(key);
        if (access(in.copy_from.c_str(), F_OK) != 0)
            in.copy_from += ".old";
        in.copy_size = had->size;
        in.copy_to = photo_copy_name(had->name);
        return;
    }
    h.total = (uint32_t)n;
    h.crc = crc32(p, n);
    const bool was = had != nullptr;
    PushCode c = photo_write(h, p, t.prov.at / 1000);
    const ArtistEntry* now = src ? store_.source(key) : art_entry(key);
    bool there = c == PushCode::Ok && now && now->crc == h.crc && now->size == h.total;
    bool moved = there || (was && !now);
    if (there) {
        LogEntry e = t;
        LogRec o;
        LogEntry other;
        e.item = photo_item(*now, src);
        e.item.flags = t.item.flags & (kLogFound | kLogSeed);
        e.prov.source = now->source;
        e.prov.credit = now->credit;
        bool pair = log_->find(scope, src ? LogKind::Artist : LogKind::Source, key, o) && !o.tomb && o.here &&
                    log_parse(o.entry, other) && !(other.item.flags & kLogGone);
        bool newer = pair && !m.own && std::tie(o.hlc, o.origin) > std::tie(t.hlc, t.origin);
        if (pair)
            store_.settle_source(key, src == newer);
        LogPut r = take_put(scope, e, m.own);
        take_owe(scope, std::move(e), m.own, r);
        if (r == LogPut::Stored)
            in.took.took = 1;
        else
            no(in, put_why(r));
    } else if (c == PushCode::Refused) {
        never(in, "blocked here");
    } else if (c == PushCode::BadValue || c == PushCode::TooBig || c == PushCode::Crc) {
        never(in, "not readable");
    } else if (c == PushCode::Busy) {
        in.took.in_use = true;
    } else {
        no(in, push_why(c));
    }
    if (!moved)
        return;
    uint64_t sk = store_.take_stored();
    if (sk && store_.shows_source(sk))
        queue_render(sk);
    art_moved();
    stat_card();
}

void ArtService::drop_photo(ArtIn& in)
{
    const bool src = in.entry.kind == LogKind::Source;
    if (!artists_)
        return never(in, "not on this player");
    const uint64_t scope = take_scope(in, false), key = in.entry.key;
    if (!scope)
        return;
    PushCode g = walk_gate();
    if (g != PushCode::Ok && g != PushCode::Busy)
        return no(in, push_why(g));
    if (g == PushCode::Busy || active_push_ || store_.pushing() || store_.svc_block(key) < 0 ||
        store_.unit_block(key) < 0 || full_gate() != PushCode::Ok) {
        in.took.in_use = true;
        return;
    }
    TakeMine m;
    if (!take_judged(in, scope, m))
        return;
    const ArtistEntry *cut = art_entry(key), *full = store_.source(key), *had = src ? full : cut;
    if (!had)
        return take_gone(in, scope, m.own);
    LogRec o;
    LogEntry other;
    const bool both = !src && full && log_->find(scope, LogKind::Source, key, o) && !o.tomb &&
                      log_parse(o.entry, other) && !(other.item.flags & kLogGone);
    const bool later = both && std::tie(o.hlc, o.origin) > std::tie(in.entry.hlc, in.entry.origin);
    if (later && !in.under && !fetched(other))
        return no(in, "changed");
    const ArtistEntry* keep = full ? full : had;
    if (((m.live && !m.fetched) || (both && !fetched(other))) && !copied(in, keep->crc)) {
        in.copy_from = full ? store_.source_path(key) : store_.image_path(key);
        if (access(in.copy_from.c_str(), F_OK) != 0)
            in.copy_from += ".old";
        in.copy_size = keep->size;
        in.copy_to = photo_copy_name(keep->name);
        return;
    }
    PushCode c = PushCode::Ok;
    if (src) {
        store_.remove_source(key);
    } else {
        bool twin = area_leave(key, unit_source(had->source));
        if (area_art_ && !twin && unit_source(had->source))
            area_gone_.push_back({key, had->name, false, true, {}});
        (void)store_.remove(std::string(had->name), &c);
    }
    if (src ? store_.source(key) != nullptr : art_entry(key) != nullptr)
        return no(in, "not written");
    if (c != PushCode::Ok)
        fprintf(stderr, "funeos: sync: block of %s not written\n", in.entry.item.name.c_str());
    take_gone(in, scope, m.own);
    if (both) {
        LogEntry e = in.entry;
        e.kind = LogKind::Source;
        e.key = o.key;
        e.item.name = other.item.name;
        e.item.value = other.item.value;
        take_owe(scope, e, later, take_put(scope, e, later));
    }
    publish_blocks();
    art_moved();
    stat_card();
}

PushCode ArtService::photo_write(const ImgHead& h, const uint8_t* p, int64_t made)
{
    uint32_t at = 0, prefix = 0;
    PushCode c = store_.begin(h, at, prefix, nullptr, 1);
    if (c != PushCode::Ok) {
        store_.close();
        return c;
    }
    if (at < h.total)
        c = store_.data(0, p, h.total);
    if (c == PushCode::Ok)
        c = store_.end(h.crc, made);
    store_.close();
    if (c != PushCode::Ok)
        store_.drop(artist_key(h.name), h.full);
    return c;
}

void ArtService::take_block(ArtIn& in)
{
    const LogEntry& t = in.entry;
    if (!artists_)
        return never(in, "not on this player");
    const uint64_t scope = take_scope(in, false);
    if (!scope)
        return;
    if (t.item.value.size() != 9)
        return never(in, "not readable");
    PushCode g = walk_gate();
    if (g == PushCode::Busy) {
        in.took.in_use = true;
        return;
    }
    if (g != PushCode::Ok)
        return no(in, push_why(g));
    TakeMine m;
    if (!take_judged(in, scope, m))
        return;
    ArtBan b;
    b.key = artist_key(t.item.name);
    b.crc = le32(t.item.value, 0);
    b.size = le32(t.item.value, 4);
    b.tier = (uint8_t)t.item.value[8];
    auto listed = [&](const std::vector<ArtBan>& v) {
        return std::any_of(v.begin(), v.end(),
                           [&](const ArtBan& x) { return x.key == b.key && x.crc == b.crc && x.size == b.size; });
    };
    std::vector<ArtBan> have = store_.bans();
    if (!listed(have)) {
        if (have.size() >= kPhoneBlocks)
            return never(in, "too many blocks");
        store_.note_bans({b});
        if (!listed(store_.bans()))
            return no(in, "not written");
    }
    LogPut r = take_put(scope, t, m.own);
    if (r == LogPut::Stored)
        in.took.took = 1;
    else
        no(in, put_why(r));
}

void ArtService::take_in(ArtIn& in)
{
    bool cut;
    {
        std::lock_guard<std::mutex> l(mu_);
        cut = held_ && !apart_;
    }
    if (in.want) {
        in.copied = false;
        in.copy_to.clear();
        in.copy_text.clear();
        in.copy_from.clear();
        in.made.clear();
    }
    if (!cut)
        take_again();
    LogKind k = in.entry.kind;
    const bool gone = in.entry.item.flags & kLogGone;
    bool photo = k == LogKind::Artist || k == LogKind::Source || k == LogKind::ArtBlock;
    if (!log_)
        no(in, "not written");
    else if (cut || (apart_ && photo))
        in.took.held = true;
    else if (gone)
        k == LogKind::Lyric ? drop_lyric(in) : photo && k != LogKind::ArtBlock ? drop_photo(in) : never(in, "not allowed");
    else if (k == LogKind::Lyric)
        take_lyric(in);
    else if (k == LogKind::Cover)
        take_cover(in);
    else if (k == LogKind::ArtBlock)
        take_block(in);
    else
        take_photo(in);
}

}
