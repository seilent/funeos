#include "playing.h"

#include <algorithm>

#include "../lib/library.h"
#include "../lib/section.h"
#include "player.h"

namespace fd {

bool Playing::update(const Player* p, const std::shared_ptr<const Snapshot>& s, const std::shared_ptr<const Folders>& f,
                     const AlbumArtistList* artists)
{
    std::shared_ptr<const Snapshot> from = p ? p->library() : nullptr;
    uint32_t key = p ? p->key() : 0;
    uint32_t snap = s ? s->gen() : 0, gen = from ? from->gen() : 0;
    uint64_t stamp = f ? f->stamp() : 0;
    if (done_ && key == key_ && snap == snap_ && gen == from_ && (bool)f == folders_ && stamp == stamp_ &&
        artists == list_)
        return false;
    done_ = true;
    list_ = artists;
    key_ = key;
    snap_ = snap;
    from_ = gen;
    folders_ = (bool)f;
    stamp_ = stamp;
    updates_++;
    track_ = album_ = kNone;
    genre_ = 0;
    artists_.clear();
    folders_in_.clear();
    uint32_t t = p && !p->empty() && from ? p->track() : kNone;
    if (!s || !from || t >= from->tracks())
        return true;
    if (from != s) {
        const LibTrack& want = from->track(t);
        t = kNone;
        for (uint32_t i = 0; i < s->tracks() && t == kNone; i++) {
            const LibTrack& x = s->track(i);
            if (x.id == want.id && track_sub(x) == track_sub(want) && x.begin_ms == want.begin_ms)
                t = i;
        }
        if (t == kNone)
            return true;
    }
    const LibTrack& tr = s->track(t);
    track_ = t;
    album_ = tr.album;
    genre_ = tr.genre ? artist_key(s->str(tr.genre)) : 0;
    if (artists) {
        artists_ = album_heads(*artists, tr.album);
        for (uint32_t k = tr.artist_first; k < s->track_artists_end(t); k++)
            if (!artists->has(s->track_artist(k)))
                artists_.push_back(s->track_artist(k));
    } else {
        for (uint32_t k = tr.artist_first; k < s->track_artists_end(t); k++)
            artists_.push_back(s->track_artist(k));
    }
    std::string aa =
        artist_rows_ && !artists && tr.album < s->albums() ? fold_lower(trim(s->str(s->album(tr.album).artist))) : "";
    if (artist_rows_ && !artists && aa != kVariousArtists && aa != kUnknownArtist) {
        if (rows_gen_ != s->gen()) {
            rows_.clear();
            for (uint32_t a = 0; a < s->artists(); a++)
                rows_.emplace(artist_key(s->str(s->artist(a).name)), a);
            rows_gen_ = s->gen();
        }
        auto it = rows_.find(hash64(aa));
        bool holds = false;
        if (it != rows_.end()) {
            const LibArtist& row = s->artist(it->second);
            for (uint32_t k = row.first; k < row.first + row.count && !holds; k++)
                holds = s->artist_track(k) == t;
        }
        if (holds && std::find(artists_.begin(), artists_.end(), it->second) == artists_.end())
            artists_.push_back(it->second);
    }
    PathRec rec;
    if (!f || f->stamp() != s->head().paths_stamp)
        return true;
    reads_++;
    if (!s->path(t, rec))
        return true;
    size_t slash = rec.path.rfind('/');
    for (uint32_t d = f->find(slash == std::string::npos ? "" : rec.path.substr(0, slash)); d != kNone && d < f->count();
         d = f->dir(d).parent) {
        folders_in_.push_back(d);
        if (!d)
            break;
    }
    return true;
}

bool Playing::artist(uint32_t a) const
{
    return std::find(artists_.begin(), artists_.end(), a) != artists_.end();
}

bool Playing::genre(std::string_view name) const { return track_ != kNone && genre_ && artist_key(name) == genre_; }

bool Playing::folder(uint32_t d) const
{
    return std::find(folders_in_.begin(), folders_in_.end(), d) != folders_in_.end();
}

}
