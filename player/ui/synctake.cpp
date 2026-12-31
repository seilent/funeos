#include <algorithm>
#include <cstdio>
#include <iterator>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "../core/logevent.h"
#include "../lib/chglog.h"
#include "../lib/persist.h"
#include "../lib/taken.h"
#include "../lib/util.h"
#include "../link/server.h"
#include "../sync/desk.h"
#include "app.h"
#include "player.h"
#include "prefs.h"

namespace fd {

bool App::take_eq_key(const std::string& key, const std::string& value, int64_t now, std::string& why)
{
    size_t at = key.find("Bluetooth");
    int o = at != std::string::npos;
    std::string head = key.substr(0, o ? at : key.find("Headphones"));
    bool graph = head == "eqGraphic";
    if (head == "eqOn" || head == "eqMode") {
        const char *yes = head == "eqOn" ? "on" : "graphic", *no = head == "eqOn" ? "off" : "parametric";
        if (value != yes && value != no) {
            why = "not known here";
            return false;
        }
        if (head == "eqOn")
            eqs_.set_on(o, value == yes, now);
        else
            eqs_.set_mode(o, value == yes, now);
    } else {
        std::string path = value;
        if (value.find('/') != std::string::npos) {
            path = eqs_.data_dir() + "/" + value;
            bool in = graph ? value.compare(0, 11, "eq/graphic/") == 0
                            : value.compare(0, 3, "eq/") == 0 && value.find('/', 3) == std::string::npos;
            if (!in || eqs_.preset_name(path).empty()) {
                why = "no such preset";
                return false;
            }
        } else if (value != "off" && value != "custom" && !(graph && value == "flat")) {
            why = "not known here";
            return false;
        }
        if (graph)
            eqs_.set_preset(o, path, now);
        else
            eqs_.set_profile(o, path, now);
    }
    eq_changed(now);
    return true;
}

bool App::take_setting(const std::string& key, const std::string& value, int64_t now, std::string& why)
{
    bool no_list = key == "playThrough" && value == "playlist" && !(marks_ && !marks_->through().empty());
    if (no_list || !sync_value_ok(key, value)) {
        why = "not known here";
        return false;
    }
    std::string text = key + "=" + value + "\n";
    uint8_t was = prefs().hold_set, got = parse_prefs(WireText{text}).hold_set;
    if (key == "accentHue")
        text = std::string("accentOff=") + (prefs().accent_off ? "on" : "off") + "\n" + text;
    else if (key == "holdSet")
        text = hold_lines(uint8_t((got & kLockAll) | (was & kHoldActs)));
    else if (key == "holdModes")
        text = hold_lines(uint8_t((was & kLockAll) | (got & kHoldActs)));
    else if (key == "hold" && hold_near(was) == hold_near(got))
        text = hold_lines(was);
    std::vector<std::string> kept, refused, left, extra(std::begin(kSyncExtra), std::end(kSyncExtra));
    extra.insert(extra.end(), {"led", "dseeHx", "dcPhase", "vinyl", "whenIdle", "streaming"});
    merge_prefs(text, extra, kept, refused, now, true, true, false, kPrefsApplied, &left);
    std::map<std::string, std::string> have = sync_settings(prefs_text(base_prefs()).s);
    auto it = have.find(key);
    if (it != have.end() && it->second == value)
        return true;
    why = left.empty() ? "refused" : "not on this player";
    return false;
}

bool App::put_setting(const std::string& key, const std::string& value, int64_t now, std::string& why)
{
    LogBy by = eqs_.by();
    eqs_.set_by(kPrefsApplied);
    bool ok = key.compare(0, 2, "eq") == 0 ? take_eq_key(key, value, now, why) : take_setting(key, value, now, why);
    eqs_.set_by(by);
    return ok;
}

std::string App::setting_now(const std::string& key) const
{
    std::string text = prefs_text(base_prefs()).s;
    std::map<std::string, std::string> all = ini_map(text), said = sync_settings(text);
    auto at = said.find(key);
    return sync_value(key, at != said.end() ? at->second : all[key], eqs_.data_dir());
}

void App::setting_back(const std::string& key, const std::string& from, const std::string& to)
{
    std::string why;
    if (setting_now(key) != from || from == to)
        return;
    if (!put_setting(key, to, now_, why))
        log_event("funeos: sync: %s not put back: %s\n", key.c_str(), why.c_str());
    prefs_->flush();
}

void App::settings_return(int64_t now)
{
    if (!set_owed_ || !set_owed_->given || !prefs_ || prefs_->unread() || settings_.editing())
        return;
    std::map<std::string, std::string> back, plain = sync_settings(prefs_text(Prefs{}).s);
    {
        std::lock_guard<std::mutex> l(set_owed_->mu);
        back.swap(set_owed_->back);
        set_owed_->given = false;
    }
    for (const auto& kv : back) {
        std::string why;
        auto at = plain.find(kv.first);
        bool theirs = at != plain.end() && at->second != kv.second && setting_now(kv.first) == at->second;
        bool set = theirs && put_setting(kv.first, kv.second, now, why);
        if (theirs)
            log_event("funeos: settings.ini had no %s, %s%s\n", kv.first.c_str(),
                      set ? "set again from the change log" : "not set again: ", why.c_str());
        if (theirs && !set)
            continue;
        std::lock_guard<std::mutex> l(set_owed_->mu);
        set_owed_->gone.erase(kv.first);
    }
}

#if FD_SYNC

std::shared_ptr<Took> App::sync_own(const SyncPass& p, int64_t now, std::string& why, bool& held)
{
    const LogEntry& e = p.entry;
    if (!log_ || !persist_ || !prefs_ || prefs_->unread()) {
        why = "not written";
        return nullptr;
    }
    if (settings_.editing()) {
        why = "in use";
        held = true;
        return nullptr;
    }
    const std::string& key = e.item.name;
    if (e.kind != LogKind::Setting) {
        LogBy by = eqs_.by();
        eqs_.set_by(kPrefsApplied);
        std::shared_ptr<Took> t = eqs_.take(e, p.data, now, p.own, p.seen, why, held);
        if (t)
            eq_changed(now);
        eqs_.set_by(by);
        if (t)
            t->end = [this, t = t.get(), end = std::move(t->end)] {
                LogBy was = eqs_.by();
                eqs_.set_by(kPrefsApplied);
                end();
                if (!t->took)
                    eq_changed(now_);
                eqs_.set_by(was);
            };
        return t;
    }
    std::string was = setting_now(key);
    if (!sync_setting(key)) {
        why = "not on this player";
        return nullptr;
    }
    if (key.compare(0, 2, "eq") == 0 && was.find('/') != std::string::npos && was.compare(0, 3, "eq/") != 0) {
        why = "refused";
        return nullptr;
    }
    if (!put_setting(key, e.item.value, now, why))
        return nullptr;
    if (set_owed_) {
        std::lock_guard<std::mutex> l(set_owed_->mu);
        set_owed_->back.erase(key);
        if (set_owed_->gone.erase(key))
            prefs_->touch();
    }
    prefs_->flush();
    auto t = std::make_shared<Took>();
    auto back = std::make_shared<std::string>(was);
    t->end = [this, t = t.get(), back, key, value = e.item.value] {
        if (!t->took)
            setting_back(key, value, *back);
    };
    persist_->call([t, back, log = log_, e, own = p.own, path = prefs_->path(), dir = eqs_.data_dir()] {
        const std::string& name = e.item.name;
        std::vector<uint8_t> b;
        std::map<std::string, std::string> have;
        if (read_file(path, b, 1u << 20))
            have = sync_settings(std::string(b.begin(), b.end()));
        auto it = have.find(name);
        bool there = it != have.end() && sync_value(name, it->second, dir) == e.item.value;
        LogPut r = there ? take_entry(*log, 0, e, own) : LogPut::NotReady;
        LogRec cur;
        LogEntry mine;
        t->took = r == LogPut::Stored;
        if (r == LogPut::Older && log->find(0, LogKind::Setting, e.key, cur) && log_parse(cur.entry, mine))
            *back = mine.item.value;
        if (!t->took)
            t->no.push_back({"", r == LogPut::Older ? "changed" : "not written"});
        t->done = true;
    });
    return t;
}

void App::sync_list_gone(const std::string& source)
{
    if (pled_.saving(source) || pled_.there(source) || !pled_.drop(source, LogBy::Unit, false))
        return;
    if (marks_ && m3u_fold(marks_->through()) == m3u_fold(source))
        marks_->set_through("");
    if (player_)
        player_->clear_origin(source);
}

void App::sync_own_end()
{
    prefs_->flush();
    persist_->call([log = log_, path = prefs_->path(), owed = set_owed_] {
        settings_finds(*log, path, owed.get());
    });
}

SyncOld& App::sync_old()
{
    sync_old_.attach(persist_, eqs_.data_dir());
    return sync_old_;
}

std::vector<std::string> App::sync_old_lists() const
{
    std::vector<std::string> v;
    for (const Favorites* f : {favs_, dislikes_})
        if (f)
            v.push_back(f->file());
    return v;
}

bool App::sync_kept(uint64_t under, std::string& why)
{
    if (!under)
        return true;
    if (!persist_ || !marks_ || !prefs_ || !log_) {
        why = "not written";
        return false;
    }
    prefs_->flush();
    marks_->flush();
    std::vector<SyncOld::From> from;
    if (!marks_->folder(true).empty())
        from.push_back({"unit", marks_->folder(true)});
    if (uint64_t card = log_->card(); card && !marks_->folder(false).empty())
        from.push_back({SyncOld::card_name(card), marks_->folder(false)});
    SyncOld::At at = sync_old().keep(under, from);
    if (at == SyncOld::At::No)
        why = kSyncNotKept;
    return at == SyncOld::At::Ready;
}

std::shared_ptr<Took> App::sync_take(const SyncPass& p, std::string& why, bool& held)
{
    if (!log_ || !persist_ || !marks_ || persist_->holding()) {
        why = log_ && persist_ && marks_ ? "hold" : "not written";
        return nullptr;
    }
    if (!sync_kept(p.under, why))
        return nullptr;
    if (p.marks) {
        bool books = p.marks->kind == LogKind::Book && player_;
        uint64_t loaded = books ? player_->book_loaded() : 0;
        const BookSpot* spot = loaded ? marks_->book(loaded) : nullptr;
        BookSpot was = spot ? *spot : BookSpot();
        if (!marks_->take(p.marks, kQpPinMax, why)) {
            held = why == "in use";
            return nullptr;
        }
        if (p.marks->kind == LogKind::Offset) {
            std::function<void()>& end = p.marks->took.end;
            end = [this, end = std::move(end)] {
                end();
                lyrics_offset_changed();
            };
            lyrics_offset_changed();
        }
        if (loaded) {
            Took* t = &p.marks->took;
            t->end = [this, t, loaded, was, end = std::move(t->end)] {
                end();
                const BookSpot* b = marks_->book(loaded);
                bool moved = b && (b->path != was.path || b->file_ms != was.file_ms || b->book_ms != was.book_ms);
                if (!t->failed && moved && player_->book_loaded() == loaded)
                    player_->book_moved();
            };
        }
        return {p.marks, &p.marks->took};
    }
    const std::shared_ptr<ListIn>& l = p.list;
    bool disliked = l->list == kDislikedFile, fixed = disliked || l->list == kFavoritesFile;
    Favorites* f = disliked ? dislikes_ : fixed ? favs_ : nullptr;
    if (fixed && (!favs_ || !dislikes_ || l->area)) {
        why = "no storage";
        return nullptr;
    }
    ListEdit w = list_check((l->area ? kAreaPrefix : "") + l->list, false);
    if (w != ListEdit::Ok) {
        why = w == ListEdit::Card ? "hold" : "read only";
        return nullptr;
    }
    if (f && l->losses) {
        SyncOld::At at = sync_old().keep_list(f->file(), log_->card(), p.under, p.run);
        if (at == SyncOld::At::No)
            why = persist_->holding() ? "hold" : kSyncNotKept;
        if (at != SyncOld::At::Ready)
            return nullptr;
    }
    if ((f ? f->take_rows(l, disliked ? *favs_ : *dislikes_, why) : pled_.take_rows(l, why)) != ListTook::Yes) {
        held = why == "in use";
        return nullptr;
    }
    return {l, &l->took};
}

void App::sync_marks_on()
{
    if (!sync_v_.ready || !marks_)
        return;
    marks_->set_synced(LogKind::Book, sync_v_.grouped && !sync_kind_out("kind:places"));
    marks_->set_synced(LogKind::History, sync_v_.grouped && !sync_kind_out("kind:history"));
    if (sync_v_.grouped && dislikes_ && !sync_kind_out("kind:dislikes"))
        dislikes_->enter();
}

void App::sync_look()
{
    if (persist_)
        sync_old().look(sync_old_lists(), false);
}

bool App::sync_back() const { return sync_v_.mode != SyncMode::Primary && sync_old_.any(); }

int App::sync_bring_back()
{
    if (!persist_ || persist_->holding() || !marks_ || !marks_->settled() || !log_ || !sync_back())
        return -1;
    uint32_t offsets = marks_->offsets_rev(), n = 0;
    uint64_t card = log_->card();
    marks_->flush();
    if (!marks_->folder(true).empty())
        (void)marks_->bring_back(sync_old().dir() + "/unit", true, kQpPinMax, n);
    if (card)
        (void)marks_->bring_back(sync_old().dir() + "/" + SyncOld::card_name(card), false, kQpPinMax, n);
    if (marks_->offsets_rev() != offsets)
        lyrics_offset_changed();
    if (favs_ && dislikes_ && card && list_check(favs_->list().source, false) == ListEdit::Ok) {
        n += (uint32_t)std::max(0, favs_->bring_back(*dislikes_));
        n += (uint32_t)std::max(0, dislikes_->bring_back(*favs_));
    }
    sync_old().look(sync_old_lists(), true);
    log_event("funeos: sync: %u rows, pins, offsets and places restored\n", n);
    return (int)n;
}

#endif

}
