#include "favorites.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "../lib/art.h"
#include "../lib/persist.h"
#include "../lib/util.h"

namespace fd {

void Favorites::attach(Persist* p, const std::string& root, const std::string& data_dir)
{
    persist_ = p;
    root_ = root;
    data_ = data_dir;
    d_.dir = dir_of(kFavoritesFile);
    d_.list.name = "favorites";
    d_.list.source = kFavoritesFile;
}

void Favorites::reload() { waiting_++; }

void Favorites::reread(ArtService* art)
{
    art_ = art;
    reload();
    if (art && art->running()) {
        art->fetch(file());
        return;
    }
    std::vector<uint8_t> raw;
    loaded(read_or_tmp(file(), raw, kListReadMax), raw, leftovers(file()));
}

void Favorites::loaded(int status, const std::vector<uint8_t>& raw, unsigned left)
{
    if (waiting_ > 0)
        waiting_--;
    if (waiting_ > 0)
        return;
    if (status < 0) {
        fprintf(stderr, "funeos: favorites %s: %s\n", file().c_str(), strerror(-status));
        ready_ = false;
        failed_ = true;
        d_.doc = M3u{};
        d_.index();
        index();
        return;
    }
    failed_ = false;
    d_.doc = status > 0 ? m3u_parse(raw, d_.dir, root_) : M3u{};
    list_logged(*logged_, m3u_rows(d_.doc));
    ready_ = true;
    adopted_ = status == 2;
    if (persist_ && status == 2)
        save(LogBy::Unit);
    if (persist_ && status > 0) {
        if (left & 1)
            persist_->remove(file() + ".tmp", file());
        if (left & 2)
            persist_->remove(file() + ".new", file());
    }
    resolve();
}

uint64_t Favorites::save(LogBy by)
{
    if (!persist_)
        return 0;
    std::vector<uint8_t> bytes = m3u_bytes(d_.doc);
    uint32_t crc = crc32(bytes.data(), bytes.size());
    uint64_t size = bytes.size();
    uint64_t seq = persist_->write(file(), std::move(bytes), adopted_ ? file() + ".new" : "", 0644, WriteForm::Synced);
    waits_.add(seq, kFavoritesFile);
    std::vector<std::string> rows = m3u_rows(d_.doc);
    log_list(persist_, log_, file(), kFavoritesFile, logged_, std::move(rows), false, by, "", crc, size);
    return seq;
}

size_t Favorites::add_bytes(const std::vector<uint32_t>& tracks) const
{
    return snap_ ? list_add_bytes(d_, *snap_, tracks, true, true) : 0;
}

void Favorites::poll(const std::string& card_id, uint32_t card_gen, bool holding, bool at_rest, bool card_ok)
{
    if (waits_.poll(persist_, card_id, card_gen, holding, card_ok && !holding && at_rest).empty())
        return;
    fprintf(stderr, "funeos: favorites write failed, reread from the card\n");
    retry();
}

void Favorites::set_library(std::shared_ptr<const Snapshot> s, std::vector<std::string> not_read)
{
    snap_ = std::move(s);
    not_read_ = std::move(not_read);
    resolve();
}

void Favorites::resolve()
{
    d_.resolve(snap_.get(), data_, not_read_);
    index();
}

void Favorites::index()
{
    sorted_ = d_.list.tracks;
    std::sort(sorted_.begin(), sorted_.end());
    rev_++;
}

bool Favorites::has(uint32_t track) const { return std::binary_search(sorted_.begin(), sorted_.end(), track); }

long Favorites::toggle(uint32_t track, bool& on, LogBy by)
{
    PathRec rec;
    if (!ready() || !snap_ || track >= snap_->tracks() || !snap_->path(track, rec))
        return -1;
    if (!has(track) && bytes() + add_bytes({track}) > kListReadMax)
        return kListFull;
    on = !has(track);
    if (on) {
        d_.doc.items[m3u_insert(d_.doc, 0, rec.path, d_.dir, track_sub(snap_->track(track)))].ref = track;
    } else {
        for (size_t i = d_.doc.items.size(); i-- > 0;)
            if (d_.doc.items[i].entry && d_.doc.items[i].ref == track) {
                size_t u = m3u_unit(d_.doc, i);
                m3u_erase(d_.doc, i);
                i = u;
            }
    }
    d_.index();
    save(by);
    index();
    return 0;
}

bool Favorites::add(const std::vector<uint32_t>& tracks, int& added, LogBy by)
{
    if (!ready() || !snap_)
        return false;
    added = d_.add(*snap_, tracks, true, true);
    if (added) {
        save(by);
        index();
    }
    return true;
}

long Favorites::remove_row(size_t row, uint32_t track, LogBy by)
{
    long r = ready() ? d_.remove_row(row, track) : -1;
    if (r < 0)
        return r;
    save(by);
    index();
    return r;
}

long Favorites::move_row(size_t row, uint32_t track, int d, LogBy by)
{
    long to = ready() ? d_.move_row(row, track, d) : -1;
    if (to < 0)
        return to;
    save(by);
    index();
    return to;
}

long Favorites::move_to(size_t row, uint32_t track, size_t to, LogBy by)
{
    long at = ready() ? d_.move_to(row, track, to) : -1;
    if (at < 0)
        return at;
    save(by);
    index();
    return at;
}

}
