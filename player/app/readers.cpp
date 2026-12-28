#include "readers.h"

#include <cstdio>
#include <unistd.h>

#include "../audio/src/engine.h"
#include "../core/clock.h"
#include "../core/log.h"
#include "../core/logevent.h"
#include "../core/markers.h"
#include "../lib/art.h"
#include "../lib/chglog.h"
#include "../lib/library.h"
#include "../lib/persist.h"
#include "../lib/util.h"
#include "../net/wifi.h"
#include "../ui/eqstore.h"
#include "../ui/favorites.h"
#include "../ui/player.h"
#include "../ui/pledit.h"

namespace fd {

namespace {

enum { kEngine, kPersist, kLog, kEq, kArt, kLibrary, kWifi, kSvc, kWeb, kLoud, kReaders };

const char* const kNames[kReaders] = {"engine", "persist", "log", "eq", "art", "library", "wifi", "svc", "web", "loud"};

}

void Readers::hold(HoldKind k)
{
    if (stopped)
        return;
    if (svc)
        svc->card_hold();
    if (web)
        web->card_hold();
    if (wifi)
        wifi->card(false);
    if (player && !holding && !player->area_playing())
        player->pause();
    holding = true;
    late_ = 0;
    library->hold(true);
    for (Favorites* f : {favs, dislikes})
        if (f)
            f->park();
    art->hold(true, k);
    if (eq)
        eq->hold(true);
    persist->hold(prefix, k);
    if (tags)
        tags();
    if (chglog)
        chglog->hold(k == HoldKind::Gone);
    if (engine)
        engine->hold();
    if (loud)
        loud->card_hold();
    log_event("funeos: sd readers hold%s\n", k == HoldKind::Gone ? ", card gone" : "");
}

void Readers::hold_engine()
{
    if (holding && engine)
        engine->hold();
    if (holding && loud)
        loud->card_hold();
}

bool Readers::acked(int r) const
{
    switch (r) {
    case kEngine:
        return !engine || engine->held();
    case kPersist:
        return persist->held();
    case kLog:
        return !chglog || chglog->held();
    case kEq:
        return !eq || eq->held();
    case kArt:
        return art->held();
    case kLibrary:
        return library->held();
    case kWifi:
        return !wifi || wifi->card_idle();
    case kSvc:
        return !svc || svc->card_held();
    case kWeb:
        return !web || web->card_held();
    case kLoud:
        return !loud || loud->card_held();
    }
    return true;
}

bool Readers::held()
{
    if (stopped)
        return true;
    for (int r = 0; r < kReaders; r++)
        if (!acked(r))
            return false;
    return true;
}

std::vector<SdTask> Readers::unheld()
{
    std::vector<SdTask> v;
    if (stopped)
        return v;
    for (int r = 0; r < kReaders; r++) {
        if (acked(r))
            continue;
        pid_t tid = r == kPersist ? persist->tid()
                    : r == kLog   ? chglog->tid()
                    : r == kEq    ? eq->tid()
                    : r == kArt   ? art->tid()
                    : r == kLibrary ? library->tid()
                    : r == kWifi    ? wifi->tid()
                    : r == kSvc     ? svc->card_holder()
                    : r == kWeb     ? web->card_holder()
                    : r == kLoud    ? loud->card_holder()
                                    : 0;
        if constexpr (fd::board::kMem.prefetch > 0)
            if (r == kEngine && fa::prefetch::open_fds() > 0)
                tid = fa::prefetch::tid();
        v.push_back({kNames[r], tid});
    }
    return v;
}

void Readers::release(int r)
{
    switch (r) {
    case kEngine:
        if (engine)
            engine->reopen();
        return;
    case kPersist:
        persist->hold("");
        return;
    case kLog:
        if (chglog)
            chglog->resume();
        return;
    case kEq:
        if (eq)
            eq->hold(false);
        return;
    case kArt:
        art->hold(false, HoldKind::Release, left_, left_ && same_);
        for (Favorites* f : {favs, dislikes})
            if (f)
                f->reread(art);
        left_ = false;
        return;
    case kLibrary:
        library->hold(false);
        return;
    case kWifi:
        if (wifi)
            wifi->card(true);
        return;
    case kSvc:
        if (svc)
            svc->card_resume();
        return;
    case kWeb:
        if (web)
            web->card_resume();
        return;
    case kLoud:
        if (loud)
            loud->card_resume();
        return;
    }
}

void Readers::resume(bool left)
{
    if (!holding || stopped)
        return;
    holding = false;
    left_ = left_ || left;
    for (Favorites* f : {favs, dislikes})
        if (f && left_ && !same_)
            f->forget();
    if (edits && left_ && !same_)
        edits->leave();
    else if (edits)
        edits->reread();
    late_ = 0;
    std::string late;
    for (int r = 0; r < kReaders; r++) {
        if (acked(r)) {
            release(r);
            continue;
        }
        late_ |= 1u << r;
        late += (late.empty() ? "" : ", ") + std::string(kNames[r]);
    }
    if (late.empty())
        log_event("funeos: sd readers resumed\n");
    else
        fprintf(stderr, "funeos: sd readers resumed, %s later\n", late.c_str());
}

void Readers::poll()
{
    if (!late_ || holding || stopped)
        return;
    for (int r = 0; r < kReaders; r++) {
        if (!(late_ & (1u << r)) || !acked(r))
            continue;
        late_ &= ~(1u << r);
        release(r);
        fprintf(stderr, "funeos: sd reader %s resumed late\n", kNames[r]);
    }
}

void Readers::append(AppendKind a)
{
    if (art)
        art->set_append(a);
    if (web)
        web->card_append(a);
}

void Readers::card_writable(bool on)
{
    if (art)
        art->set_writable(on);
    if (svc)
        svc->card_writable(on);
    if (web)
        web->card_writable(on);
    if (library)
        library->card_writable(on);
}

void Readers::rescan()
{
    if (!safe && !stopped)
        library->rescan(true);
}

namespace {

CardId card_of(const FatVolume& v, const std::string& cid)
{
    CardId c;
    c.fs = v.fs;
    c.label = v.label;
    c.cid = cid;
    c.serial = v.serial;
    c.has_serial = v.has_serial;
    c.sectors = v.sectors;
    return c;
}

}

void Readers::card_ident(const FatVolume* v, const std::string& cid)
{
    CardReq r;
    if (v) {
        r.present = true;
        r.id = card_of(*v, cid);
        std::string key = card_key(r.id) + " " + r.id.cid;
        same_ = key == card_;
        left_ = left_ || (!same_ && !card_.empty());
        card_ = key;
        keyed_ = !v->fs.empty();
        if (svc)
            svc->card_key(hash64(key));
        web_key();
        art->set_card_id(key, library->store().find(r.id) + "/" + kArtSumFile);
    } else {
        keyed_ = same_ = false;
        web_key();
        if (svc)
            svc->card_unkeyed();
    }
    if (chglog && (!v || !same_))
        chglog->drop_card();
    library->card(r);
}

void Readers::set_web(CardUser* w)
{
    web = w;
    web_key();
}

void Readers::web_key()
{
    if (web && keyed_)
        web->card_key(hash64(card_));
    else if (web)
        web->card_unkeyed();
}

void Readers::card_mounted(const std::string& names) { library->mounted(names); }

void Readers::card_masked(bool on)
{
    if (!svc)
        return;
    if (!stopped)
        svc->card_dir(prefix + kCardDir);
    svc->card_masked(on);
}

void Readers::card_formatted(const FatVolume& v, const std::string& cid) { library->formatted(card_of(v, cid)); }

void Readers::card_out() { art->set_card_id(""); }

void Readers::card_formatting() { art->set_card_id(""); }

void Readers::card_error() { art->set_card_id(""); }

void Readers::mtp_paths(const std::vector<std::string>& paths, bool all)
{
    mtp_events++;
    if (safe || stopped)
        return;
    if (all)
        library->rescan_sourceless();
    else
        library->rescan_paths(paths);
}

void Readers::web_paths(const std::vector<std::string>& paths, bool all, const std::vector<LogBy>& by)
{
    if (safe || stopped)
        return;
    if (all)
        library->rescan_sourceless();
    else
        library->rescan_paths(paths, by);
}

void Readers::mtp_end(const MtpEnd& e, bool mounted)
{
    mtp_events++;
    if (stopped)
        return;
    log_event("funeos: mtp session end%s%s%s\n", e.unexpected ? ", unexpected" : "", e.eq ? ", eq relist" : "",
              e.art ? ", artist walk" : "");
    if (e.unexpected && !safe)
        library->rescan_sourceless();
    if (e.eq && eq)
        eq->relist(mounted);
    if (e.art)
        art->reindex();
}

void Readers::mtp_art()
{
    if (!stopped)
        art->unsettle();
}

void Readers::pause_at(SdStep s)
{
    if (trim(read_small(pause_file)) != sd_step_name(s))
        return;
    log_info("funeos: sd_pause at %s, 30 s\n", sd_step_name(s));
    for (int i = 0; i < 15; i++) {
        sleep(2);
        mk->heartbeat();
    }
}

}
