#include "marks.h"

#include <algorithm>
#include <cstring>

#include "../lib/persist.h"
#include "../lib/util.h"
#include "tokens.h"

namespace fd {

namespace {

constexpr char kHistMagic[8] = {'F', 'D', 'H', 'I', 'S', 'T', '1', 0};
constexpr char kPinMagic[8] = {'F', 'D', 'P', 'I', 'N', 'S', '1', 0};
constexpr size_t kHistCap = (size_t)(tok::history_tableCap >> 16);

template <class T> void put(std::vector<uint8_t>& out, const T& v)
{
    const uint8_t* p = (const uint8_t*)&v;
    out.insert(out.end(), p, p + sizeof v);
}

std::vector<uint8_t> frame(const char* magic, uint32_t n, const std::vector<uint8_t>& body)
{
    std::vector<uint8_t> out(magic, magic + 8);
    put(out, n);
    out.insert(out.end(), body.begin(), body.end());
    put(out, crc32(out.data(), out.size()));
    return out;
}

bool unframe(const std::vector<uint8_t>& in, const char* magic, size_t rec, uint32_t& n, const uint8_t*& body)
{
    if (in.size() < 16 || memcmp(in.data(), magic, 8) != 0)
        return false;
    memcpy(&n, in.data() + 8, 4);
    if (n > (in.size() - 16) / rec || in.size() != 16 + (size_t)n * rec)
        return false;
    uint32_t crc;
    memcpy(&crc, in.data() + in.size() - 4, 4);
    if (crc != crc32(in.data(), in.size() - 4))
        return false;
    body = in.data() + 12;
    return true;
}

}

uint64_t artist_key(const Snapshot& s, uint32_t artist) { return hash64(s.str(s.artist(artist).name)); }

uint64_t mark_key(const Snapshot& s, Kind k, uint32_t index)
{
    switch (k) {
    case Kind::Song:
        return s.track(index).id;
    case Kind::Album:
        return album_key(s, index);
    case Kind::Artist:
        return artist_key(s, index);
    }
    return 0;
}

void Marks::attach(Persist* p, const std::string& dir)
{
    persist_ = p;
    dir_ = dir;
}

void Marks::attach_card(const std::string& dir)
{
    dir_ = dir;
    load();
}

void Marks::load()
{
    std::vector<uint8_t> in;
    uint32_t n;
    const uint8_t* body;
    history_.clear();
    pins_.clear();
    if (!dir_.empty() && read_file(dir_ + "/history.bin", in, 16 + kHistCap * 8) &&
        unframe(in, kHistMagic, 8, n, body)) {
        history_.resize(n);
        memcpy(history_.data(), body, (size_t)n * 8);
    }
    if (!dir_.empty() && read_file(dir_ + "/pins.bin", in, 1u << 20) && unframe(in, kPinMagic, 9, n, body)) {
        for (uint32_t i = 0; i < n; i++) {
            Pin p;
            p.kind = (Kind)body[i * 9];
            memcpy(&p.key, body + i * 9 + 1, 8);
            if (p.kind <= Kind::Artist)
                pins_.push_back(p);
        }
    }
    rev_++;
}

void Marks::played(uint64_t id)
{
    if (!history_.empty() && history_[0] == id)
        return;
    auto it = std::find(history_.begin(), history_.end(), id);
    if (it != history_.end())
        history_.erase(it);
    history_.insert(history_.begin(), id);
    if (history_.size() > kHistCap)
        history_.resize(kHistCap);
    rev_++;
    save_history();
}

bool Marks::pinned(Kind k, uint64_t key) const { return std::find(pins_.begin(), pins_.end(), Pin{k, key}) != pins_.end(); }

void Marks::pin(Kind k, uint64_t key, bool on)
{
    auto it = std::find(pins_.begin(), pins_.end(), Pin{k, key});
    if (on == (it != pins_.end()))
        return;
    if (on)
        pins_.push_back({k, key});
    else
        pins_.erase(it);
    rev_++;
    save_pins();
}

void Marks::move_albums(const AlbumMoves& moves)
{
    bool moved = false;
    for (const auto& m : moves)
        for (Pin& p : pins_)
            if (p.kind == Kind::Album && p.key == m.first) {
                p.key = m.second;
                moved = true;
            }
    if (!moved)
        return;
    std::vector<Pin> kept;
    for (const Pin& p : pins_)
        if (std::find(kept.begin(), kept.end(), p) == kept.end())
            kept.push_back(p);
    pins_.swap(kept);
    rev_++;
    save_pins();
}

void Marks::clear()
{
    history_.clear();
    pins_.clear();
    rev_++;
    save_history();
    save_pins();
}

void Marks::save_history()
{
    if (!persist_ || dir_.empty())
        return;
    std::vector<uint8_t> body(history_.size() * 8);
    memcpy(body.data(), history_.data(), body.size());
    persist_->write(dir_ + "/history.bin", frame(kHistMagic, (uint32_t)history_.size(), body));
}

void Marks::save_pins()
{
    if (!persist_ || dir_.empty())
        return;
    std::vector<uint8_t> body;
    for (const Pin& p : pins_) {
        body.push_back((uint8_t)p.kind);
        put(body, p.key);
    }
    persist_->write(dir_ + "/pins.bin", frame(kPinMagic, (uint32_t)pins_.size(), body));
}

}
