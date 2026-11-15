#include "library.h"

#include <algorithm>
#include <cstring>
#include <unordered_map>

#include "../lib/artstore.h"
#include "../lib/section.h"
#include "../lib/tags.h"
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

uint32_t link_artist_of(const Snapshot& s, const std::string& name)
{
    for (uint32_t a = 0; a < s.artists(); a++)
        if (name == s.str(s.artist(a).name))
            return a;
    return kNone;
}

std::vector<std::string> link_mbids(const std::string& joined, size_t artists)
{
    std::vector<std::string> ids;
    size_t a = 0;
    for (size_t b = 0; b <= joined.size(); b++)
        if (b == joined.size() || joined[b] == ';') {
            if (b > a)
                ids.push_back(joined.substr(a, b - a));
            a = b + 1;
        }
    if (ids.size() != artists)
        ids.clear();
    return ids;
}

void link_artists(const Snapshot& s, uint32_t track, std::vector<std::string>& names, std::vector<std::string>& mbids)
{
    const LibTrack& tr = s.track(track);
    names.clear();
    for (uint32_t k = tr.artist_first; k < s.track_artists_end(track); k++)
        names.push_back(s.str(s.artist(s.track_artist(k)).name));
    mbids = link_mbids(s.str(tr.mbid), names.size());
}

void link_item_artists(const Snapshot& s, uint32_t track, std::vector<std::string>& artists,
                       std::vector<std::string>& mbids)
{
    std::vector<std::string> names, ids;
    link_artists(s, track, names, ids);
    artists.clear();
    mbids.clear();
    for (size_t i = 0; i < names.size() && artists.size() < kLinkQueueArtists; i++) {
        if (names[i].size() > kLinkNameMax)
            continue;
        artists.push_back(names[i]);
        if (!ids.empty())
            mbids.push_back(ids[i]);
    }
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

uint8_t LinkView::open(const LinkLib& lib, uint8_t view, const std::string& parent)
{
    lib_ = &lib;
    s_ = lib.snap.get();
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
        total_ = s.music_artists();
        return parent.empty() ? 0 : proto::err::badValue;
    case v::albums:
        total_ = s.music_albums();
        return parent.empty() ? 0 : proto::err::badValue;
    case v::songs:
        total_ = s.music_tracks();
        return parent.empty() ? 0 : proto::err::badValue;
    case v::artistAlbums:
        item_ = link_artist_of(s, parent);
        if (item_ == kNone)
            return proto::err::staleRev;
        for (uint32_t k = 0, n = s.artist_music(item_); k < n; k++) {
            uint32_t t = s.artist_track(s.artist(item_).first + k);
            tracks_.push_back(t);
            uint32_t al = s.track(t).album;
            if (al < s.albums() && std::find(albums_.begin(), albums_.end(), al) == albums_.end())
                albums_.push_back(al);
        }
        total_ = (uint32_t)albums_.size();
        return 0;
    case v::artistSongs:
        if (parent.empty())
            return proto::err::badValue;
        item_ = link_artist_of(s, parent);
        if (item_ == kNone)
            return proto::err::staleRev;
        for (uint32_t k = 0, n = s.artist_music(item_); k < n; k++)
            tracks_.push_back(s.artist_track(s.artist(item_).first + k));
        total_ = (uint32_t)tracks_.size();
        return 0;
    case v::albumTracks: {
        uint64_t id;
        if (!link_parse_id(parent, id))
            return proto::err::staleRev;
        item_ = link_album_of(s, id);
        if (item_ == kNone)
            return proto::err::staleRev;
        for (uint32_t k = 0; k < s.album(item_).count; k++)
            tracks_.push_back(s.album_track(s.album(item_).first + k));
        total_ = (uint32_t)tracks_.size();
        return 0;
    }
    case v::playlists:
        if (lib.lists && lib.lists->stamp != s.head().paths_stamp)
            return parent.empty() ? 0 : proto::err::staleRev;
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
    case v::folders: {
        const Folders* f = lib.folders.get();
        if (!f || f->stamp() != s.head().paths_stamp || !f->count())
            return parent.empty() ? 0 : proto::err::staleRev;
        item_ = f->find(parent);
        if (item_ == kNone)
            return proto::err::staleRev;
        total_ = f->dir(item_).children + f->dir(item_).own;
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
            std::unordered_map<uint32_t, size_t> at;
            for (size_t i = 0; i < rows.size(); i++)
                at.emplace(rows[i].name, i);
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
        for (uint32_t g = 0; g < rows.size() && item_ == kNone; g++)
            if (parent == s.str(rows[g].name))
                item_ = g;
        if (item_ == kNone)
            return proto::err::staleRev;
        tracks_ = genre_tracks(s, rows[item_].name);
        total_ = (uint32_t)tracks_.size();
        return 0;
    }
    case v::favorites:
        for (uint32_t t : lib.favorites)
            if (t < s.tracks())
                tracks_.push_back(t);
        total_ = (uint32_t)tracks_.size();
        return parent.empty() ? 0 : proto::err::badValue;
    }
    return proto::err::badValue;
}

void link_track_row(const Snapshot& s, uint32_t t, LinkRow& out)
{
    const LibTrack& tr = s.track(t);
    out.name = s.str(tr.title);
    out.key = link_id(tr.id);
    out.count = 1;
    out.first = tr.id;
    out.has_first = true;
    out.track_artist = play_text(s.str(tr.artist));
    if (tr.album < s.albums()) {
        LinkRow a;
        link_album_row(s, tr.album, a);
        out.album = std::move(a.name);
        out.album_key = std::move(a.key);
        out.album_artist = std::move(a.artist);
        out.has_album = true;
    }
}

void link_album_row(const Snapshot& s, uint32_t a, LinkRow& out)
{
    const LibAlbum& al = s.album(a);
    out.name = s.str(al.title);
    out.artist = s.str(al.artist);
    out.count = al.count;
    out.has_first = al.count > 0;
    out.first = out.has_first ? s.track(s.album_track(al.first)).id : 0;
    out.key = out.has_first ? link_id(out.first) : std::string();
}

void link_artist_row(const Snapshot& s, uint32_t ai, LinkRow& out)
{
    const LibArtist& a = s.artist(ai);
    out.name = out.key = s.str(a.name);
    out.count = s.artist_music(ai);
    out.has_first = out.count > 0;
    out.first = out.has_first ? s.track(s.artist_track(a.first)).id : 0;
    if (out.has_first) {
        std::vector<std::string> names, mbids;
        link_artists(s, s.artist_track(a.first), names, mbids);
        uint64_t key = artist_key(out.name);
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
        return albums_[i];
    case v::searchAlbums:
        return hits_->albums[i];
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
    switch (view_) {
    case v::artists:
        link_artist_row(s, s.artist_order(i), out);
        return;
    case v::searchArtists:
        link_artist_row(s, hits_->artists[i], out);
        return;
    case v::searchAlbums:
        link_album_row(s, hits_->albums[i], out);
        return;
    case v::searchSongs:
        link_track_row(s, hits_->songs[i], out);
        return;
    case v::albums:
        link_album_row(s, s.album_order(i), out);
        return;
    case v::songs:
        link_track_row(s, s.song_order(i), out);
        return;
    case v::artistAlbums:
        link_album_row(s, albums_[i], out);
        return;
    case v::playlists:
        if (list_) {
            link_track_row(s, tracks_[i], out);
        } else {
            const Playlist& p = lib_->lists->lists[i];
            group_row(p.name, p.source, p.tracks, out);
        }
        return;
    case v::genres:
        if (item_ == kNone) {
            const Genre& g = genres_->rows[i];
            out.name = out.key = s.str(g.name);
            out.count = g.count;
            out.first = genre_first_[i];
            out.has_first = true;
        } else {
            link_track_row(s, tracks_[i], out);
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
            link_track_row(s, f.own_track(item_, i - d.children), out);
        }
        return;
    }
    default:
        link_track_row(s, tracks_[i], out);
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
    uint32_t n = d ? d->children : total_;
    for (uint32_t i = 0; i < n; i++) {
        int sec = 0;
        switch (view_) {
        case v::artists:
            sec = s.artist(s.artist_order(i)).section;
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
    std::vector<uint32_t> out;
    switch (view_) {
    case v::artists:
        for (uint32_t i = 0; i < s.music_artists(); i++) {
            uint32_t ai = s.artist_order(i);
            for (uint32_t k = 0, n = s.artist_music(ai); k < n; k++)
                out.push_back(s.artist_track(s.artist(ai).first + k));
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
        return item_ == kNone ? out : lib_->folders->tracks(item_);
    case v::searchArtists:
        for (uint32_t ai : hits_->artists) {
            const LibArtist& a = s.artist(ai);
            for (uint32_t k = 0, n = s.artist_music(ai); k < n; k++)
                out.push_back(s.artist_track(a.first + k));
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
