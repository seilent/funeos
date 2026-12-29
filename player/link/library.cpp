#include "library.h"

#include <algorithm>
#include <cstring>
#include <unordered_map>

#include "../board/board.h"
#include "../lib/artid.h"
#include "../lib/artstore.h"
#include "../lib/section.h"
#include "../lib/tags.h"
#include "../lib/util.h"
#include "proto.h"

namespace fd {

namespace v = proto::val::VIEW;

std::string link_id(uint64_t id) { return std::to_string(id); }

bool link_parse_id(const std::string& key, uint64_t& id)
{
    if (key.empty() || key.size() > 20)
        return false;
    uint64_t n = 0;
    for (char c : key) {
        if (c < '0' || c > '9')
            return false;
        uint64_t d = (uint64_t)(c - '0');
        if (n > (UINT64_MAX - d) / 10)
            return false;
        n = n * 10 + d;
    }
    id = n;
    return true;
}

std::vector<uint32_t> link_tracks(const Snapshot& s, const std::vector<uint64_t>& ids)
{
    std::unordered_map<uint64_t, uint32_t> at;
    at.reserve(ids.size());
    for (uint64_t id : ids)
        at.emplace(id, kNone);
    for (uint32_t i = 0; i < s.tracks(); i++) {
        auto it = at.find(s.track(i).id);
        if (it != at.end() && it->second == kNone)
            it->second = i;
    }
    std::vector<uint32_t> out;
    out.reserve(ids.size());
    for (uint64_t id : ids)
        out.push_back(at[id]);
    return out;
}

uint32_t link_album_of(const Snapshot& s, uint64_t first)
{
    for (uint32_t a = 0; a < s.albums(); a++) {
        const LibAlbum& al = s.album(a);
        if (al.count && s.track(s.album_track(al.first)).id == first)
            return a;
    }
    return kNone;
}

std::string link_album_key(const Snapshot& s, const KeyTable& keys, uint32_t a)
{
    const LibAlbum& al = s.album(a);
    if (!al.count || a >= keys.albums.size())
        return std::string();
    return std::to_string(keys.albums[a]) + ":" + link_id(s.track(s.album_track(al.first)).id);
}

uint32_t link_album_from(const Snapshot& s, const KeyTable* keys, const std::string& key, bool keyed)
{
    size_t colon = key.find(':');
    uint64_t k = 0, first = 0;
    if (colon == std::string::npos) {
        uint32_t a = link_parse_id(key, first) ? link_album_of(s, first) : kNone;
        uint32_t t = a == kNone && first ? link_tracks(s, {first})[0] : kNone;
        return t != kNone && s.track(t).kind ? s.track(t).album : a;
    }
    if (!keyed || !keys || !link_parse_id(key.substr(0, colon), k) || !link_parse_id(key.substr(colon + 1), first))
        return kNone;
    uint32_t t = keys->track(first);
    uint32_t a = t == kNone ? kNone : s.track(t).album;
    if (a >= s.albums() || a >= keys->albums.size())
        return kNone;
    const LibAlbum& al = s.album(a);
    if (al.count && s.track(s.album_track(al.first)).id == first)
        return a;
    return keys->albums[a] == k ? a : kNone;
}

namespace {

static_assert(2 * kLinkKeyMax + 4 * kPlayTextMax <= (size_t)(proto::maxPayload * proto::pageFillPct / 100));

bool link_cut_of(const char* full, uint64_t want)
{
    return strlen(full) > kPlayTextMax && artist_key(play_text(full)) == want;
}

template <class F> uint32_t link_name_of(uint32_t n, const std::string& parent, const F& name)
{
    uint64_t want = artist_key(parent);
    uint32_t cut = kNone, cuts = 0;
    for (uint32_t i = 0; i < n; i++) {
        const char* x = name(i);
        uint64_t key = artist_key(x);
        if (key == want)
            return i;
        if (link_cut_of(x, want) && (cut == kNone || artist_key(name(cut)) != key)) {
            cut = i;
            cuts++;
        }
    }
    return cuts == 1 ? cut : kNone;
}

void link_name_key(const std::string& full, LinkRow& out)
{
    out.name = play_text(full);
    out.key = full.size() <= kLinkKeyMax ? full : out.name;
}

}

uint32_t link_artist_of(const Snapshot& s, const std::string& name)
{
    return link_name_of(s.artists(), name, [&](uint32_t a) { return s.str(s.artist(a).name); });
}

uint32_t link_artist_in(const Snapshot& s, const AlbumArtistList* l, const std::string& name)
{
    if (l && l->various != kNone && artist_key(name) == artist_key(kVariousArtists))
        return kVariousRow;
    return link_artist_of(s, name);
}

void link_artists(const Snapshot& s, uint32_t track, std::vector<std::string>& names, std::vector<std::string>& mbids)
{
    const LibTrack& tr = s.track(track);
    names.clear();
    for (uint32_t k = tr.artist_first; k < s.track_artists_end(track); k++)
        names.push_back(s.str(s.artist(s.track_artist(k)).name));
    mbids = link_mbids(s.str(tr.mbid), names.size());
}

void link_item_names(const std::vector<std::string>& names, const std::vector<std::string>& ids,
                     std::vector<std::string>& artists, std::vector<std::string>& mbids)
{
    bool par = ids.size() == names.size() && std::all_of(ids.begin(), ids.end(), uuid_ok);
    artists.clear();
    mbids.clear();
    for (size_t i = 0; i < names.size() && artists.size() < kLinkQueueArtists; i++) {
        if (names[i].size() > kLinkNameMax)
            continue;
        artists.push_back(names[i]);
        if (par)
            mbids.push_back(ids[i]);
    }
}

void link_item_artists(const Snapshot& s, uint32_t track, std::vector<std::string>& artists,
                       std::vector<std::string>& mbids)
{
    std::vector<std::string> names, ids;
    link_artists(s, track, names, ids);
    link_item_names(names, ids, artists, mbids);
}

bool link_play_entry(const Snapshot& s, uint32_t track, PlayEntry& e)
{
    const LibTrack& tr = s.track(track);
    if (strcmp(s.str(tr.artist), kUnknownArtist) == 0)
        return false;
    e.track = tr.id;
    e.title = play_text(s.str(tr.title));
    e.artist = play_text(s.str(tr.artist));
    e.dur_ms = tr.dur_ms;
    e.track_no = tr.track_no;
    link_item_artists(s, track, e.artists, e.mbids);
    if (tr.album < s.albums()) {
        const LibAlbum& al = s.album(tr.album);
        if (strcmp(s.str(al.title), kUnknownAlbum) != 0)
            e.album = play_text(s.str(al.title));
        if (tr.flags & kAlbumFixed)
            e.album_artist = play_text(s.str(al.artist));
    }
    return true;
}

bool link_play_text(const TrackView& v, PlayEntry& e)
{
    if (v.artist.empty())
        return false;
    e.title = play_text(v.title);
    e.artist = play_text(v.artist);
    e.album = play_text(v.album);
    e.album_artist = play_text(v.album_artist);
    e.track_no = (uint16_t)std::min<uint32_t>(v.track_no, UINT16_MAX);
    if (v.dur_ms)
        e.dur_ms = v.dur_ms;
    e.artists.clear();
    for (const std::string& a : v.artists)
        if (a.size() <= kLinkNameMax && e.artists.size() < kLinkQueueArtists)
            e.artists.push_back(a);
    return true;
}

PlaySong link_play_song(const Snapshot& s, uint32_t track)
{
    const LibTrack& t = s.track(track);
    PlaySong o;
    o.id = t.id;
    o.from = *board::kUserArea && album_area(s, t.album) ? PlayFrom::Internal : PlayFrom::Card;
    o.year = t.year;
    o.track_no = t.track_no;
    o.disc_no = t.disc_no;
    o.dur_ms = t.dur_ms;
    o.title = s.str(t.title);
    o.genre = s.str(t.genre);
    if (strcmp(s.str(t.artist), kUnknownArtist) != 0) {
        std::vector<std::string> mbids;
        o.artist = s.str(t.artist);
        link_item_artists(s, track, o.artists, mbids);
    }
    if (t.album < s.albums()) {
        const LibAlbum& al = s.album(t.album);
        if (strcmp(s.str(al.title), kUnknownAlbum) != 0)
            o.album = s.str(al.title);
        if (t.flags & kAlbumFixed)
            o.album_artist = s.str(al.artist);
    }
    return o;
}

bool link_play_song(const TrackView& v, PlaySong& out)
{
    if (v.title.empty())
        return false;
    out = PlaySong();
    out.from = v.kind == RemoteKind::Service ? PlayFrom::Service : PlayFrom::Phone;
    out.track_no = (uint16_t)std::min<uint32_t>(v.track_no, UINT16_MAX);
    out.disc_no = (uint16_t)std::min<uint32_t>(v.disc_no, UINT16_MAX);
    out.dur_ms = v.dur_ms;
    out.title = v.title;
    out.artist = v.artist;
    out.album = v.album;
    out.album_artist = v.album_artist;
    out.artists.assign(v.artists.begin(), v.artists.begin() + (ptrdiff_t)std::min(v.artists.size(), kLinkQueueArtists));
    return true;
}

uint8_t LinkView::open(const LinkLib& lib, uint8_t view, const std::string& parent, bool keyed,
                       const std::vector<uint32_t>* order)
{
    lib_ = &lib;
    s_ = lib.snap.get();
    keyed_ = keyed;
    view_ = view;
    total_ = 0;
    item_ = kNone;
    list_ = nullptr;
    albums_.clear();
    tracks_.clear();
    hits_.reset();
    genres_.reset();
    genre_first_.clear();
    if (!s_)
        return proto::err::noLibrary;
    const Snapshot& s = *s_;
    switch (view) {
    case v::artists:
        total_ = lib.artists ? (uint32_t)lib.artists->rows.size() : s.music_artists();
        return parent.empty() ? 0 : proto::err::badValue;
    case v::albums:
        total_ = s.music_albums();
        return parent.empty() ? 0 : proto::err::badValue;
    case v::albumsAdded:
        if (!order)
            return proto::err::badValue;
        albums_ = *order;
        total_ = (uint32_t)albums_.size();
        return parent.empty() ? 0 : proto::err::badValue;
    case v::books:
        if (!parent.empty())
            return proto::err::badValue;
        for (uint32_t i = s.music_albums(); i < s.albums(); i++)
            if (s.book_album(s.album_order(i)))
                albums_.push_back(s.album_order(i));
        total_ = (uint32_t)albums_.size();
        return 0;
    case v::songs:
        total_ = s.music_tracks();
        return parent.empty() ? 0 : proto::err::badValue;
    case v::artistAlbums:
        item_ = link_artist_in(s, lib.artists.get(), parent);
        if (item_ == kNone)
            return proto::err::staleRev;
        tracks_ = artist_songs(s, lib.artists.get(), item_);
        albums_ = artist_albums(s, lib.artists.get(), item_);
        total_ = (uint32_t)albums_.size();
        return 0;
    case v::artistSongs:
        if (parent.empty())
            return proto::err::badValue;
        item_ = link_artist_in(s, lib.artists.get(), parent);
        if (item_ == kNone)
            return proto::err::staleRev;
        tracks_ = artist_songs(s, lib.artists.get(), item_);
        total_ = (uint32_t)tracks_.size();
        return 0;
    case v::albumTracks: {
        item_ = link_album_from(s, keys(), parent, keyed);
        if (item_ == kNone)
            return proto::err::staleRev;
        for (uint32_t k = 0; k < s.album(item_).count; k++)
            tracks_.push_back(s.album_track(s.album(item_).first + k));
        total_ = (uint32_t)tracks_.size();
        if (!s.book_album(item_) || !lib.book_spot || !lib.book_spot(item_, spot_, spot_ms_))
            spot_ = kNone;
        return 0;
    }
    case v::playlists:
        if (lib.lists && lib.lists->stamp != s.head().paths_stamp)
            return parent.empty() ? proto::err::busy : proto::err::staleRev;
        if (parent.empty()) {
            total_ = lib.lists ? (uint32_t)lib.lists->lists.size() : 0;
            return 0;
        }
        for (size_t i = 0; lib.lists && i < lib.lists->lists.size() && !list_; i++)
            if (lib.lists->lists[i].source == parent)
                list_ = &lib.lists->lists[i];
        if (!list_)
            return proto::err::staleRev;
        for (uint32_t t : list_->tracks)
            if (t < s.tracks())
                tracks_.push_back(t);
        total_ = (uint32_t)tracks_.size();
        return 0;
    case v::folders:
    case v::folderTracks: {
        const Folders* f = lib.folders.get();
        if (!f || f->stamp() != s.head().paths_stamp || !f->count())
            return parent.empty() ? 0 : proto::err::staleRev;
        item_ = f->find(parent);
        if (item_ == kNone)
            return proto::err::staleRev;
        total_ = view == v::folders ? f->dir(item_).children + f->dir(item_).own : f->dir(item_).total;
        return 0;
    }
    case v::searchArtists:
    case v::searchAlbums:
    case v::searchSongs:
        if (parent.size() > (size_t)proto::searchMaxBytes)
            return proto::err::badValue;
        hits_ = lib.search ? lib.search(parent) : nullptr;
        if (!hits_)
            return proto::err::busy;
        total_ = (uint32_t)(view == v::searchArtists  ? hits_->artists.size()
                            : view == v::searchAlbums ? hits_->albums.size()
                                                      : hits_->songs.size());
        return 0;
    case v::genres: {
        genres_ = lib.genres && lib.genres->snap.lock() == lib.snap ? lib.genres : genre_list(lib.snap);
        const std::vector<Genre>& rows = genres_->rows;
        if (parent.empty()) {
            const std::unordered_map<uint32_t, size_t>& at = genres_->of;
            genre_first_.assign(rows.size(), 0);
            size_t left = rows.size();
            for (uint32_t i = 0; i < s.music_tracks() && left; i++) {
                const LibTrack& tr = s.track(s.song_order(i));
                auto it = tr.genre ? at.find(tr.genre) : at.end();
                if (it != at.end() && !genre_first_[it->second]) {
                    genre_first_[it->second] = tr.id;
                    left--;
                }
            }
            total_ = (uint32_t)rows.size();
            return 0;
        }
        item_ = link_name_of((uint32_t)rows.size(), parent, [&](uint32_t g) { return s.str(rows[g].name); });
        if (item_ == kNone)
            return proto::err::staleRev;
        tracks_ = genre_tracks(s, rows[item_].name);
        total_ = (uint32_t)tracks_.size();
        return 0;
    }
    case v::genreAlbums: {
        genres_ = lib.genres && lib.genres->snap.lock() == lib.snap ? lib.genres : genre_list(lib.snap);
        const std::vector<Genre>& rows = genres_->rows;
        item_ = link_name_of((uint32_t)rows.size(), parent, [&](uint32_t g) { return s.str(rows[g].name); });
        if (item_ == kNone)
            return proto::err::staleRev;
        total_ = (uint32_t)genres_->albums[item_].size();
        return 0;
    }
    case v::favorites:
    case v::disliked:
        for (uint32_t t : view == v::disliked ? lib.dislikes : lib.favorites)
            if (t < s.tracks())
                tracks_.push_back(t);
        total_ = (uint32_t)tracks_.size();
        return parent.empty() ? 0 : proto::err::badValue;
    case v::through: {
        size_t a = parent.find('\n');
        size_t b = a == std::string::npos ? a : parent.find('\n', a + 1);
        uint64_t id = 0;
        bool held = b != std::string::npos;
        if (!lib.through || !link_parse_id(parent.substr(0, a), id) || (held && parent.substr(b + 1) != kLibraryOrigin))
            return proto::err::badValue;
        uint32_t t = link_tracks(s, {id})[0];
        if (t == kNone)
            return proto::err::staleRev;
        std::string list = a == std::string::npos ? std::string()
                           : parent.substr(a + 1, b == std::string::npos ? b : b - a - 1);
        std::vector<uint32_t> out;
        if (uint8_t e = lib.through(t, list, held, out))
            return e;
        for (uint32_t k : out)
            if (k < s.tracks())
                tracks_.push_back(k);
        total_ = (uint32_t)tracks_.size();
        return 0;
    }
    }
    return proto::err::badValue;
}

uint8_t LinkIndex::start(LinkLib lib, uint8_t view, const std::string& parent, const std::string& key)
{
    lib_ = std::move(lib);
    view_ = view;
    parent_ = parent;
    key_ = key;
    phase_ = Parent;
    i_ = total_ = pos_ = cuts_ = 0;
    item_ = target_ = offset_ = last_ = cut_ = kNone;
    hits_.reset();
    songs_.clear();
    genres_ = lib_.genres && lib_.genres->snap.lock() == lib_.snap ? lib_.genres : nullptr;
    if (!lib_.snap || !lib_.keys)
        return proto::err::noLibrary;
    const Snapshot& s = *lib_.snap;
    switch (view) {
    case v::artists:
    case v::albums:
    case v::songs:
    case v::favorites:
    case v::disliked:
        if (!parent.empty())
            return proto::err::badValue;
        phase_ = Target;
        total_ = view == v::artists   ? (lib_.artists ? (uint32_t)lib_.artists->rows.size() : s.music_artists())
                 : view == v::albums ? s.music_albums()
                 : view == v::songs  ? s.music_tracks()
                                     : 0;
        return 0;
    case v::artistAlbums:
    case v::albumTracks:
        return 0;
    case v::artistSongs:
        return parent.empty() ? proto::err::badValue : 0;
    case v::playlists:
        if (lib_.lists && lib_.lists->stamp != s.head().paths_stamp)
            return parent.empty() ? proto::err::busy : proto::err::staleRev;
        if (parent.empty()) {
            phase_ = Target;
            total_ = lib_.lists ? (uint32_t)lib_.lists->lists.size() : 0;
        }
        return 0;
    case v::folders:
    case v::folderTracks: {
        const Folders* f = lib_.folders.get();
        if (f && f->stamp() == s.head().paths_stamp && f->count())
            return 0;
        if (!parent.empty())
            return proto::err::staleRev;
        phase_ = Target;
        return 0;
    }
    case v::searchArtists:
    case v::searchAlbums:
    case v::searchSongs:
        if (parent.size() > (size_t)proto::searchMaxBytes)
            return proto::err::badValue;
        hits_ = lib_.search ? lib_.search(parent) : nullptr;
        if (!hits_)
            return proto::err::busy;
        phase_ = Target;
        total_ = (uint32_t)(view == v::searchArtists  ? hits_->artists.size()
                            : view == v::searchAlbums ? hits_->albums.size()
                                                      : hits_->songs.size());
        return 0;
    case v::genres:
        if (parent.empty())
            phase_ = Target;
        return 0;
    case v::genreAlbums:
        return 0;
    }
    return proto::err::badValue;
}

bool LinkIndex::cold() const { return (view_ == v::genres || view_ == v::genreAlbums) && !genres_; }

LinkIndex::Step LinkIndex::album_target(uint32_t& budget)
{
    const Snapshot& s = *lib_.snap;
    const std::string& key = phase_ == Parent ? parent_ : key_;
    uint32_t& out = phase_ == Parent ? item_ : target_;
    uint64_t id = 0;
    if (key.find(':') != std::string::npos) {
        budget--;
        out = link_album_from(s, lib_.keys.get(), key, true);
        return out == kNone ? Missing : Found;
    }
    if (!link_parse_id(key, id))
        return Missing;
    for (; budget > 0 && i_ < s.albums(); i_++, budget--) {
        const LibAlbum& al = s.album(i_);
        if (al.count && s.track(s.album_track(al.first)).id == id) {
            out = i_;
            return Found;
        }
    }
    return i_ < s.albums() ? Running : Missing;
}

LinkIndex::Step LinkIndex::track_target()
{
    uint64_t id = 0;
    target_ = link_parse_id(key_, id) ? lib_.keys->track(id) : kNone;
    return target_ == kNone ? Missing : Found;
}

LinkIndex::Step LinkIndex::walk(uint32_t& budget)
{
    const Snapshot& s = *lib_.snap;
    auto scan = [&](uint32_t n, const std::function<bool(uint32_t)>& hit) {
        for (; budget > 0 && i_ < n; i_++, budget--)
            if (hit(i_)) {
                offset_ = i_;
                return Found;
            }
        return i_ < n ? Running : Missing;
    };
    auto count = [&](uint32_t n, const std::function<int(uint32_t)>& at) {
        for (; budget > 0 && i_ < n; i_++, budget--) {
            int r = at(i_);
            if (r < 0)
                continue;
            if (r > 0 && offset_ == kNone)
                offset_ = pos_;
            pos_++;
        }
        if (i_ < n)
            return Running;
        total_ = pos_;
        return offset_ == kNone ? Missing : Found;
    };
    const AlbumArtistList* aa = lib_.artists.get();
    switch (view_) {
    case v::artists:
        if (aa)
            return scan((uint32_t)aa->rows.size(), [&](uint32_t i) { return aa->rows[i] == target_; });
        return scan(s.music_artists(), [&](uint32_t i) { return s.artist_order(i) == target_; });
    case v::albums:
        return scan(s.music_albums(), [&](uint32_t i) { return s.album_order(i) == target_; });
    case v::songs:
        return scan(s.music_tracks(), [&](uint32_t i) { return s.song_order(i) == target_; });
    case v::artistAlbums: {
        if (aa && aa->has(item_)) {
            uint32_t from = aa->first[aa->at(item_)], n = aa->first[aa->at(item_) + 1] - from;
            total_ = n;
            return scan(n, [&](uint32_t i) { return aa->albums[from + i] == target_; });
        }
        const LibArtist& a = s.artist(item_);
        uint32_t n = s.artist_music(item_);
        for (; budget > 0 && i_ < n; i_++, budget--) {
            uint32_t al = s.track(s.artist_track(a.first + i_)).album;
            if (al >= s.albums() || al == last_)
                continue;
            last_ = al;
            if (al == target_ && offset_ == kNone)
                offset_ = pos_;
            pos_++;
        }
        if (i_ < n)
            return Running;
        total_ = pos_;
        return offset_ == kNone ? Missing : Found;
    }
    case v::artistSongs: {
        if (aa && aa->has(item_))
            return scan((uint32_t)songs_.size(), [&](uint32_t i) { return songs_[i] == target_; });
        uint32_t first = s.artist(item_).first;
        return scan(s.artist_music(item_), [&](uint32_t i) { return s.artist_track(first + i) == target_; });
    }
    case v::albumTracks: {
        uint32_t first = s.album(item_).first;
        return scan(s.album(item_).count, [&](uint32_t i) { return s.album_track(first + i) == target_; });
    }
    case v::playlists: {
        const std::vector<uint32_t>& l = lib_.lists->lists[item_].tracks;
        return count((uint32_t)l.size(), [&](uint32_t i) { return l[i] >= s.tracks() ? -1 : l[i] == target_; });
    }
    case v::favorites:
    case v::disliked: {
        const std::vector<uint32_t>& l = view_ == v::disliked ? lib_.dislikes : lib_.favorites;
        return count((uint32_t)l.size(), [&](uint32_t i) { return l[i] >= s.tracks() ? -1 : l[i] == target_; });
    }
    case v::folders: {
        const Folders& f = *lib_.folders;
        uint32_t kids = f.dir(item_).children;
        Step r = scan(f.dir(item_).own, [&](uint32_t i) { return f.own_track(item_, i) == target_; });
        if (r == Found)
            offset_ += kids;
        return r;
    }
    case v::folderTracks: {
        const Folders& f = *lib_.folders;
        return scan(f.dir(item_).total, [&](uint32_t i) { return f.track_at(item_, i) == target_; });
    }
    case v::searchArtists:
        return scan((uint32_t)hits_->artists.size(), [&](uint32_t i) { return hits_->artists[i] == target_; });
    case v::searchAlbums:
        return scan((uint32_t)hits_->albums.size(), [&](uint32_t i) { return hits_->albums[i] == target_; });
    case v::searchSongs:
        return scan((uint32_t)hits_->songs.size(), [&](uint32_t i) { return hits_->songs[i] == target_; });
    case v::genres: {
        const std::unordered_map<uint32_t, size_t>& at = genres_->of;
        return count(s.music_tracks(), [&](uint32_t i) {
            uint32_t t = s.song_order(i);
            auto it = at.find(s.track(t).genre);
            return it == at.end() || it->second != item_ ? -1 : t == target_;
        });
    }
    case v::genreAlbums: {
        const std::vector<uint32_t>& l = genres_->albums[item_];
        return scan((uint32_t)l.size(), [&](uint32_t i) { return l[i] == target_; });
    }
    }
    return Missing;
}

LinkIndex::Step LinkIndex::step(uint32_t& budget)
{
    const Snapshot& s = *lib_.snap;
    while (budget > 0 && !cold()) {
        if (phase_ == Parent) {
            Step r = Running;
            switch (view_) {
            case v::artistAlbums:
            case v::artistSongs: {
                uint64_t want = artist_key(parent_);
                for (; budget > 0 && i_ < s.artists() && item_ == kNone; i_++, budget--) {
                    const char* x = s.str(s.artist(i_).name);
                    uint64_t key = artist_key(x);
                    if (key == want)
                        item_ = i_;
                    else if (link_cut_of(x, want) && (cut_ == kNone || artist_key(s.str(s.artist(cut_).name)) != key))
                        cut_ = cuts_++ ? kNone : i_;
                }
                if (item_ == kNone && i_ >= s.artists() && lib_.artists && lib_.artists->various != kNone &&
                    want == artist_key(kVariousArtists))
                    item_ = kVariousRow;
                if (item_ == kNone && i_ >= s.artists())
                    item_ = cut_;
                r = item_ != kNone ? Found : i_ < s.artists() ? Running : Missing;
                break;
            }
            case v::albumTracks:
                r = album_target(budget);
                break;
            case v::playlists:
                for (; budget > 0 && lib_.lists && i_ < lib_.lists->lists.size() && item_ == kNone; i_++, budget--)
                    if (lib_.lists->lists[i_].source == parent_)
                        item_ = i_;
                r = item_ != kNone ? Found : lib_.lists && i_ < lib_.lists->lists.size() ? Running : Missing;
                break;
            case v::folders:
            case v::folderTracks:
                budget--;
                item_ = lib_.folders->find(parent_);
                r = item_ == kNone ? Missing : Found;
                break;
            case v::genres:
            case v::genreAlbums: {
                uint64_t want = artist_key(parent_);
                for (; budget > 0 && i_ < genres_->rows.size() && item_ == kNone; i_++, budget--) {
                    const char* x = s.str(genres_->rows[i_].name);
                    uint64_t key = artist_key(x);
                    if (key == want)
                        item_ = i_;
                    else if (link_cut_of(x, want) &&
                             (cut_ == kNone || artist_key(s.str(genres_->rows[cut_].name)) != key))
                        cut_ = cuts_++ ? kNone : i_;
                }
                if (item_ == kNone && i_ >= genres_->rows.size())
                    item_ = cut_;
                r = item_ != kNone ? Found : i_ < genres_->rows.size() ? Running : Missing;
                break;
            }
            }
            if (r == Running)
                return Running;
            if (r == Missing)
                return Stale;
            phase_ = Target;
            i_ = 0;
            if (view_ == v::albumTracks)
                total_ = s.album(item_).count;
            else if (view_ == v::artistSongs && lib_.artists && lib_.artists->has(item_))
                total_ = (uint32_t)(songs_ = artist_songs(s, lib_.artists.get(), item_)).size();
            else if (view_ == v::artistSongs)
                total_ = s.artist_music(item_);
            else if (view_ == v::folders)
                total_ = lib_.folders->dir(item_).children + lib_.folders->dir(item_).own;
            else if (view_ == v::folderTracks)
                total_ = lib_.folders->dir(item_).total;
            else if (view_ == v::genreAlbums)
                total_ = (uint32_t)genres_->albums[item_].size();
            continue;
        }
        if (phase_ == Target) {
            Step r = Running;
            switch (view_) {
            case v::artists:
            case v::searchArtists:
                for (; budget > 0 && i_ < s.artists() && target_ == kNone; i_++, budget--)
                    if (key_ == s.str(s.artist(i_).name))
                        target_ = i_;
                if (target_ == kNone && i_ >= s.artists() && view_ == v::artists && lib_.artists &&
                    lib_.artists->various != kNone && key_ == kVariousArtists)
                    target_ = kVariousRow;
                r = target_ != kNone ? Found : i_ < s.artists() ? Running : Missing;
                break;
            case v::albums:
            case v::artistAlbums:
            case v::searchAlbums:
            case v::genreAlbums:
                r = album_target(budget);
                break;
            case v::playlists:
                if (item_ != kNone) {
                    budget--;
                    r = track_target();
                    break;
                }
                for (; budget > 0 && lib_.lists && i_ < lib_.lists->lists.size(); i_++, budget--)
                    if (lib_.lists->lists[i_].source == key_) {
                        offset_ = i_;
                        return Found;
                    }
                return lib_.lists && i_ < lib_.lists->lists.size() ? Running : Missing;
            case v::genres:
                if (item_ != kNone) {
                    budget--;
                    r = track_target();
                    break;
                }
                total_ = (uint32_t)genres_->rows.size();
                for (; budget > 0 && i_ < genres_->rows.size(); i_++, budget--)
                    if (key_ == s.str(genres_->rows[i_].name)) {
                        offset_ = i_;
                        return Found;
                    }
                return i_ < genres_->rows.size() ? Running : Missing;
            case v::folders: {
                if (item_ == kNone)
                    return Missing;
                const Folders& f = *lib_.folders;
                budget--;
                uint32_t c = f.find(key_);
                if (c != kNone && c != item_ && f.dir(c).parent == item_) {
                    offset_ = c - f.dir(item_).child;
                    return Found;
                }
                r = track_target();
                break;
            }
            case v::folderTracks:
                if (item_ == kNone)
                    return Missing;
                budget--;
                r = track_target();
                break;
            default:
                budget--;
                r = track_target();
                break;
            }
            if (r == Running)
                return Running;
            if (r == Missing)
                return Missing;
            phase_ = Walk;
            i_ = 0;
            continue;
        }
        Step r = walk(budget);
        if (r != Running)
            return r;
    }
    return Running;
}

void link_track_row(const Snapshot& s, uint32_t t, LinkRow& out, const KeyTable* keys)
{
    const LibTrack& tr = s.track(t);
    out.name = play_text(s.str(tr.title));
    out.key = link_id(tr.id);
    out.count = 1;
    out.first = tr.id;
    out.has_first = true;
    out.dur_ms = tr.dur_ms;
    out.track = t;
    out.track_artist = play_text(s.str(tr.artist));
    if (tr.album < s.albums()) {
        LinkRow a;
        link_album_row(s, tr.album, a, keys);
        out.album = std::move(a.name);
        out.album_key = std::move(a.key);
        out.album_artist = std::move(a.artist);
        out.has_album = true;
    }
}

void link_album_row(const Snapshot& s, uint32_t a, LinkRow& out, const KeyTable* keys)
{
    const LibAlbum& al = s.album(a);
    out.name = play_text(s.str(al.title));
    out.artist = play_text(s.str(al.artist));
    out.count = al.count;
    out.year = al.year;
    out.has_first = al.count > 0;
    out.first = out.has_first ? s.track(s.album_track(al.first)).id : 0;
    out.key = !out.has_first ? std::string() : keys ? link_album_key(s, *keys, a) : link_id(out.first);
    out.has_art = out.has_first && album_art_id(al, out.art);
}

void link_artist_row(const Snapshot& s, const AlbumArtistList* l, uint32_t ai, LinkRow& out)
{
    std::string full = artist_name(s, ai);
    link_name_key(full, out);
    uint32_t at = l ? l->at(ai) : kNone, first = kNone;
    out.count = 0;
    if (at != kNone) {
        for (uint32_t i = l->first[at]; i < l->first[at + 1]; i++) {
            const LibAlbum& a = s.album(l->albums[i]);
            if (first == kNone && a.count)
                first = s.album_track(a.first);
            out.count += a.count;
        }
    } else if (ai < s.artists()) {
        out.count = s.artist_music(ai);
        first = out.count ? s.artist_track(s.artist(ai).first) : kNone;
    }
    out.has_first = first != kNone;
    out.first = out.has_first ? s.track(first).id : 0;
    if (out.has_first) {
        std::vector<std::string> names, mbids;
        link_artists(s, first, names, mbids);
        uint64_t key = artist_key(full);
        for (size_t k = 0; k < mbids.size() && out.mbid.empty(); k++)
            if (artist_key(names[k]) == key)
                out.mbid = mbids[k];
    }
}

void LinkView::group_row(const std::string& name, const std::string& key, const std::vector<uint32_t>& tracks,
                         LinkRow& out) const
{
    out.name = name;
    out.key = key;
    out.count = 0;
    out.has_first = false;
    for (uint32_t t : tracks)
        if (t < s_->tracks()) {
            if (!out.has_first) {
                out.first = s_->track(t).id;
                out.has_first = true;
            }
            out.count++;
        }
}

uint32_t LinkView::book() const
{
    return view_ == v::albumTracks && s_ && item_ != kNone && s_->book_album(item_) ? item_ : kNone;
}

uint32_t LinkView::album_at(uint32_t i) const
{
    if (!s_ || i >= total_)
        return kNone;
    switch (view_) {
    case v::albums:
        return s_->album_order(i);
    case v::artistAlbums:
    case v::albumsAdded:
    case v::books:
        return albums_[i];
    case v::searchAlbums:
        return hits_->albums[i];
    case v::genreAlbums:
        return genres_->albums[item_][i];
    default:
        return kNone;
    }
}

void LinkView::row(uint32_t i, LinkRow& out) const
{
    out = LinkRow();
    if (!s_ || i >= total_)
        return;
    const Snapshot& s = *s_;
    const KeyTable* k = keys();
    const AlbumArtistList* l = lib_->artists.get();
    switch (view_) {
    case v::artists:
        link_artist_row(s, l, l ? l->rows[i] : s.artist_order(i), out);
        return;
    case v::searchArtists:
        link_artist_row(s, l, hits_->artists[i], out);
        return;
    case v::searchAlbums:
        link_album_row(s, hits_->albums[i], out, k);
        return;
    case v::searchSongs:
        link_track_row(s, hits_->songs[i], out, k);
        return;
    case v::albums:
        link_album_row(s, s.album_order(i), out, k);
        return;
    case v::songs:
        link_track_row(s, s.song_order(i), out, k);
        return;
    case v::artistAlbums:
    case v::albumsAdded:
        link_album_row(s, albums_[i], out, k);
        return;
    case v::genreAlbums:
        link_album_row(s, genres_->albums[item_][i], out, k);
        return;
    case v::books: {
        uint32_t a = albums_[i];
        link_album_row(s, a, out, k);
        uint32_t chapter = 0, at = 0;
        out.has_spot = lib_->book_spot && lib_->book_spot(a, chapter, at);
        uint64_t ms = 0, spot = at;
        for (uint32_t j = 0; j < s.album(a).count; j++) {
            uint32_t d = s.track(s.album_track(s.album(a).first + j)).dur_ms;
            ms += d;
            spot += j < chapter ? d : 0;
        }
        out.dur_ms = (uint32_t)std::min<uint64_t>(ms, UINT32_MAX);
        out.spot_ms = (uint32_t)std::min<uint64_t>(spot, UINT32_MAX);
        return;
    }
    case v::folderTracks:
        link_track_row(s, lib_->folders->track_at(item_, i), out, k);
        return;
    case v::playlists:
        if (list_) {
            link_track_row(s, tracks_[i], out, k);
        } else {
            const Playlist& p = lib_->lists->lists[i];
            group_row(p.name, p.source, p.tracks, out);
        }
        return;
    case v::genres:
        if (item_ == kNone) {
            const Genre& g = genres_->rows[i];
            link_name_key(s.str(g.name), out);
            out.count = g.count;
            out.first = genre_first_[i];
            out.has_first = true;
        } else {
            link_track_row(s, tracks_[i], out, k);
        }
        return;
    case v::folders: {
        const Folders& f = *lib_->folders;
        const FolderDir& d = f.dir(item_);
        if (i < d.children) {
            uint32_t c = d.child + i;
            out.name = f.name(c);
            out.key = f.path(c);
            out.count = f.dir(c).total;
            uint32_t leaf = c;
            while (f.dir(leaf).children)
                leaf = f.dir(leaf).child;
            out.has_first = f.dir(leaf).own > 0;
            out.first = out.has_first ? s.track(f.own_track(leaf, 0)).id : 0;
        } else {
            link_track_row(s, f.own_track(item_, i - d.children), out, k);
        }
        return;
    }
    default:
        link_track_row(s, tracks_[i], out, k);
        out.has_spot = view_ == v::albumTracks && i == spot_;
        out.spot_ms = out.has_spot ? spot_ms_ : 0;
        return;
    }
}

bool LinkView::sections(std::vector<LinkSection>& out) const
{
    out.clear();
    if (!s_)
        return true;
    const Snapshot& s = *s_;
    const FolderDir* d = view_ == v::folders && item_ != kNone ? &lib_->folders->dir(item_) : nullptr;
    const AlbumArtistList* l = lib_->artists.get();
    uint32_t n = d ? d->children : total_;
    for (uint32_t i = 0; i < n; i++) {
        int sec = 0;
        switch (view_) {
        case v::artists:
            sec = !l ? s.artist(s.artist_order(i)).section
                  : l->rows[i] == kVariousRow ? l->various_section
                                              : s.artist(l->rows[i]).section;
            break;
        case v::albums:
            sec = s.album(s.album_order(i)).section;
            break;
        case v::songs:
            sec = s.track(s.song_order(i)).section;
            break;
        case v::searchArtists:
            sec = s.artist(hits_->artists[i]).section;
            break;
        case v::searchAlbums:
            sec = s.album(hits_->albums[i]).section;
            break;
        case v::searchSongs:
            sec = s.track(hits_->songs[i]).section;
            break;
        case v::folders:
            if (!d)
                return true;
            sec = lib_->folders->dir(d->child + i).section;
            break;
        default:
            return true;
        }
        if (!out.empty() && out.back().letter == sec) {
            out.back().rows++;
            continue;
        }
        if (out.size() == (size_t)kSectionCount)
            return false;
        out.push_back({sec, 1});
    }
    return true;
}

std::vector<uint32_t> LinkView::tracks() const
{
    if (!s_)
        return {};
    const Snapshot& s = *s_;
    const AlbumArtistList* l = lib_->artists.get();
    std::vector<uint32_t> out;
    switch (view_) {
    case v::artists:
        for (uint32_t i = 0; i < total_; i++) {
            std::vector<uint32_t> t = artist_songs(s, l, l ? l->rows[i] : s.artist_order(i));
            out.insert(out.end(), t.begin(), t.end());
        }
        return out;
    case v::albums:
        for (uint32_t i = 0; i < s.music_albums(); i++) {
            const LibAlbum& a = s.album(s.album_order(i));
            for (uint32_t k = 0; k < a.count; k++)
                out.push_back(s.album_track(a.first + k));
        }
        return out;
    case v::songs:
        out.resize(s.music_tracks());
        for (uint32_t i = 0; i < s.music_tracks(); i++)
            out[i] = s.song_order(i);
        return out;
    case v::folders:
    case v::folderTracks:
        return item_ == kNone ? out : lib_->folders->tracks(item_);
    case v::genreAlbums:
        for (uint32_t al : genres_->albums[item_]) {
            const LibAlbum& a = s.album(al);
            for (uint32_t k = 0; k < a.count; k++)
                out.push_back(s.album_track(a.first + k));
        }
        return out;
    case v::searchArtists:
        for (uint32_t ai : hits_->artists) {
            std::vector<uint32_t> t = artist_songs(s, l, ai);
            out.insert(out.end(), t.begin(), t.end());
        }
        return out;
    case v::searchAlbums:
        for (uint32_t al : hits_->albums) {
            const LibAlbum& a = s.album(al);
            for (uint32_t k = 0; k < a.count; k++)
                out.push_back(s.album_track(a.first + k));
        }
        return out;
    case v::searchSongs:
        return hits_->songs;
    default:
        return tracks_;
    }
}

}
