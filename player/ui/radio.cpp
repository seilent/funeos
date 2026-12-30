#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <unistd.h>
#include <utility>

#include "../core/logevent.h"
#include "../lib/persist.h"
#include "../link/frame.h"
#include "../lib/util.h"
#include "app.h"
#include "radiomodel.h"
#include "steps.h"

namespace fd {

namespace {

constexpr const char* kStationsUnread = "stations unreadable";
constexpr const char* kStationsFull = "too many stations";
constexpr const char* kStationTwice = "already in radio";
constexpr const char* kStationWrong = "wrong address";
constexpr const char* kNameLong = "name too long";

std::string air_song(const RadioModel& m)
{
    return m.artist.empty() ? m.title : m.artist + " - " + m.title;
}

LinkResult air_fault(StationEdit e)
{
    switch (e) {
    case StationEdit::Ok:
        break;
    case StationEdit::Same:
        return LinkResult(proto::err::exists, kStationTwice);
    case StationEdit::Full:
        return LinkResult(proto::err::tooBig, kStationsFull);
    case StationEdit::Unreadable:
        return LinkResult(proto::err::refused, kStationsUnread);
    case StationEdit::Failed:
        return LinkResult(proto::err::unknown, "station not saved");
    }
    return LinkResult();
}

LinkResult air_fault(ListEdit w)
{
    if (w == ListEdit::Ok)
        return LinkResult();
    if (w == ListEdit::ReadOnly)
        return LinkResult(proto::err::readOnly, "card read only");
    if (w == ListEdit::AreaReadOnly)
        return LinkResult(proto::err::readOnly, "internal storage read only");
    return LinkResult(proto::err::busy, kCardUnavailable);
}

}

std::string radio_why(const std::string& why)
{
    if (why == "no network" || why == "not enough memory")
        return why;
    if (why == "timeout" || why == "failed" || why == "the station closed")
        return "no answer";
    if (why == "hls" || why == "no mp3 or aac sound" || why == "bad title spacing")
        return "format not supported";
    if (why == "no station address in the list")
        return "no station found";
    return "unavailable";
}

std::string radio_word(const RadioModel& m, int64_t now)
{
    using St = RadioModel::St;
    switch (m.st) {
    case St::Off:
    case St::Playing:
        return {};
    case St::Connecting:
        return wait_word((int)(std::max<int64_t>(0, now - m.since) / 1000));
    case St::Buffering:
        return "buffering " + std::to_string(m.percent) + "%";
    case St::Waiting:
        return "trying again in " + std::to_string(std::max<int64_t>(1, (m.again - now + 999) / 1000)) + " s";
    case St::Failed:
        return radio_why(m.why);
    }
    return {};
}

int64_t radio_word_due(const RadioModel& m, int64_t now)
{
    using St = RadioModel::St;
    if (m.st == St::Connecting)
        return m.since + (std::max<int64_t>(0, now - m.since) / 1000 + 1) * 1000;
    if (m.st == St::Waiting && m.again > now)
        return m.again - (m.again - now - 1) / 1000 * 1000;
    return -1;
}

void App::set_radio_send(RadioSend* s)
{
    air_ = s;
}

void App::air_start(int64_t now)
{
    std::vector<uint8_t> b;
    if (!board::kHasWifi || home_record_.empty() || prefs().radio == RadioShown::Off)
        return;
    if (read_file(air_record(), b, 8))
        air_seen_ = (uint32_t)std::clamp(atoi(std::string(b.begin(), b.end()).c_str()), 0, (int)kStationsMax);
    if (!prefs().radio_on(air_seen_ > 0))
        return;
    air_item_ = true;
    air_sub_ = air_seen_ ? stations_label(air_seen_) : std::string();
    home_item("radio", air_sub_.c_str(), true, now, "air_start");
}

std::string App::air_record() const { return home_record_ + ".radio"; }

void App::air_home(uint32_t n, int64_t now)
{
    std::string sub = n ? stations_label(n) : std::string();
    bool on = prefs().radio_on(n > 0);
    if (air_item_ && on && sub != air_sub_ && !home_rows_wait(now)) {
        Scope scope(Fit::Std, "home");
        air_sub_ = sub;
        if (Item* it = home_named("radio")) {
            it->sub = air_sub_.c_str();
            item_measure(*it);
        }
        if (faces_warmed_)
            warm_home();
        menu_stale_ = pan_stale_ = staled("air_sub");
        full_ = true;
    }
    if (on == air_item_ || home_rows_wait(now))
        return;
    air_item_ = on;
    air_sub_ = sub;
    home_item("radio", air_sub_.c_str(), on, now, "air_tick");
}

void App::air_tick(int64_t now)
{
    if (!air_) {
        if (air_item_ && !home_rows_wait(now)) {
            air_item_ = false;
            home_item("radio", "", false, now, "air_tick");
        }
        return;
    }
    if (air_rev_ != air_->rev() && !air_page_.pressed_item()) {
        air_rev_ = air_->rev();
        air_page_.set_rows(air_->stations().rows, now);
        if (!air_made_.empty() && air_->stations().find(air_made_) >= 0)
            air_page_.show(std::exchange(air_made_, std::string()), now);
    }
    const bool settled = air_->loaded() && (air_->on_card() || !mounted_or_changing());
    if (uint32_t n = (uint32_t)air_->stations().rows.size(); settled && n != air_seen_) {
        air_seen_ = n;
        std::string s = std::to_string(n);
        if (persist_ && !home_record_.empty())
            persist_->write(air_record(), std::vector<uint8_t>(s.begin(), s.end()), "", board::kDataMode);
    }
    const bool off = prefs().radio == RadioShown::Off;
    if (off || prefs().radio_on(air_seen_ > 0) || !in_stack(PageId::Radio))
        air_home(air_seen_, now);
    if (off)
        for (bool on_top : {false, true})
            radio_leave(PageId::Radio, on_top, now);
    for (const StationDone& d : air_->take_done()) {
        auto ask = std::find_if(air_asks_.begin(), air_asks_.end(), [&](const AirAsk& a) { return a.token == d.id; });
        if (!d.id)
            air_told(d, now);
        else if (ask != air_asks_.end())
            *ask = {d.id, true, air_fault(d.result)};
    }
    const RadioModel& m = air_->now();
    bool own = !phone_track() && !web_track();
    std::string word = own ? radio_word(m, now) : std::string();
    if (word != air_word_) {
        air_word_ = std::move(word);
        np_.mark_times();
        if (!player_ || !player_->playing())
            np_.invalidate("air_word");
    }
    air_page_.set_line(m.url, !air_word_.empty() ? air_word_ : air_song(m));
}

int64_t App::air_due() const
{
    bool seen = air_ && (air_web_ || (!off_ && (phase_ == Phase::Np || shown(PageId::Radio) || style_on())));
    return seen ? radio_word_due(air_->now(), now_) : -1;
}

void App::air_play(const std::string& url, int64_t now, bool knob)
{
    if (!player_ || !air_)
        return;
    bool same = player_->station() && player_->path() == kStationPath + url;
    if (!(same && player_->playing()) && !radio_possible()) {
        toast_.show(now, "no network", "");
        return;
    }
    uint32_t row = air_->row(url);
    if (row == kNone)
        return;
    play_open([this, row, same](int64_t at) {
        bool ok = true;
        if (same) {
            player_->start_from(-1);
            player_->resume();
        } else {
            ok = player_->play_station(row, false);
        }
        if (!ok)
            log_event("funeos: nothing to play\n");
        poll_player(at);
        return ok;
    }, now, player_->info(row), knob);
}

const StationRow* App::air_named(const std::string& url) const
{
    int i = air_ ? air_->stations().find(url) : -1;
    return i < 0 ? nullptr : &air_->stations().rows[(size_t)i];
}

ListEdit App::air_writes(const StationRow* s) const
{
    if (!air_ || !air_->stored())
        return ListEdit::Card;
    if (s ? s->card : air_->on_card())
        return card_write_check();
    errno = 0;
    return ::access(board::kUserArea, W_OK) != 0 && errno == EROFS ? ListEdit::AreaReadOnly : ListEdit::Ok;
}

void App::air_edit(StationOp op, const std::string& url, const std::string& name, int64_t now)
{
    if (!air_->edit(op, url, name))
        air_told({op, StationEdit::Failed, name, 0}, now);
}

bool App::air_can(int64_t now, const StationRow* s) { return !list_refused(air_writes(s), "", now); }

void App::air_add(int64_t now)
{
    if (!air_can(now))
        return;
    KbRequest r;
    r.target = KbTarget::StationAddress;
    r.title = "address";
    r.initial = "http://";
    r.min = 1;
    r.max = kStationUrlMax;
    r.validate = [this](const std::string& s) {
        std::string url, host;
        return air_ && air_->clean(s, url, host) ? std::string() : std::string(kStationWrong);
    };
    open_keyboard(std::move(r), now);
}

void App::air_rename(int64_t now)
{
    const StationRow* row = air_named(sheet_.source);
    if (!row || !air_can(now, row))
        return;
    air_target_ = sheet_.source;
    KbRequest r;
    r.target = KbTarget::StationName;
    r.title = "rename station";
    r.initial = row->name;
    r.min = 1;
    r.max = 4 * kStationNameMax;
    r.validate = [](const std::string& s) { return station_name_fits(s) ? std::string() : std::string(kNameLong); };
    open_keyboard(std::move(r), now);
}

void App::air_typed(KbTarget target, const std::string& text, int64_t now)
{
    if (!air_can(now, target == KbTarget::StationName ? air_named(air_target_) : nullptr))
        return;
    if (target == KbTarget::StationName) {
        std::string url = std::exchange(air_target_, std::string()), name = station_name(text);
        int i = air_->stations().find(url);
        if (i >= 0 && !name.empty() && name != air_->stations().rows[(size_t)i].name)
            air_edit(StationOp::Rename, url, name, now);
        return;
    }
    std::string url, host;
    if (!air_->clean(text, url, host))
        return;
    if (int i = air_->stations().find(url); i >= 0) {
        toast_.show(now, kStationTwice, air_->stations().rows[(size_t)i].name);
        return;
    }
    if (air_->stations().rows.size() >= kStationsMax) {
        toast_.show(now, kStationsFull, "");
        return;
    }
    air_made_ = url;
    air_edit(StationOp::Add, url, host, now);
}

void App::air_delete(int64_t now)
{
    if (air_can(now, air_named(sheet_.source)))
        air_edit(StationOp::Remove, sheet_.source, sheet_.title, now);
}

void App::air_told(const StationDone& d, int64_t now)
{
    bool named = d.result == StationEdit::Same || d.result == StationEdit::Failed;
    if (d.result != StationEdit::Ok)
        toast_.show(now, air_fault(d.result).text, named ? d.name : "");
    else if (d.op == StationOp::Add)
        toast_.show(now, "station added", d.name);
    if (d.op == StationOp::Add && d.result != StationEdit::Ok)
        air_made_.clear();
}

const StationRow* App::air_at(uint64_t id) const
{
    if (!air_)
        return nullptr;
    for (const StationRow& s : air_->stations().rows)
        if (station_id(s.url) == id)
            return &s;
    return nullptr;
}

LinkAddrView App::link_addr() const
{
    LinkAddrView v;
    if (!link_addr_ok())
        return v;
    const RadioModel& m = air_->now();
    v.rev = air_->rev();
    v.rows = (uint32_t)air_->stations().rows.size();
    v.shown = prefs().radio_on(air_seen_ > 0);
    if (!m.url.empty()) {
        v.playing = station_id(m.url);
        v.line = !air_word_.empty() ? air_word_ : air_song(m);
    }
    return v;
}

bool App::link_addr_row(uint32_t i, LinkAddrRow& r) const
{
    if (!link_addr_ok() || i >= air_->stations().rows.size())
        return false;
    const StationRow& s = air_->stations().rows[i];
    r = {station_id(s.url), s.name, s.url, !s.own};
    return true;
}

LinkResult App::link_addr_edit(uint8_t cmd, uint64_t id, const std::string* name, const std::string* address,
                               uint32_t& token)
{
    namespace ac = proto::val::ADDR_CMD;
    token = 0;
    if (!link_addr_ok())
        return LinkResult(proto::err::off);
    const bool adds = cmd == ac::add, drops = cmd == ac::remove;
    const StationRow* at = adds ? nullptr : air_at(id);
    if (!adds && !at)
        return LinkResult(proto::err::notFound);
    if (at && !at->own)
        return LinkResult(proto::err::readOnly);
    std::string url, host, shown;
    if (!drops) {
        if (!address && adds)
            return LinkResult(proto::err::badValue);
        if (!air_->clean(address ? *address : at->url, url, host))
            return LinkResult(proto::err::badValue, kStationWrong);
        if (name && !utf8_valid(name->data(), name->size()))
            return LinkResult(proto::err::badValue);
        if (name && !station_name_fits(*name))
            return LinkResult(proto::err::tooBig, kNameLong);
        shown = name ? station_name(*name) : at ? at->name : std::string();
        if (shown.empty())
            shown = host;
        const std::vector<StationRow>& rows = air_->stations().rows;
        if (int i = air_->stations().find(url); i >= 0 && &rows[(size_t)i] != at)
            return LinkResult(proto::err::exists, kStationTwice);
        if (adds && rows.size() >= kStationsMax)
            return LinkResult(proto::err::tooBig, kStationsFull);
        if (at && shown == at->name && url == at->url)
            return LinkResult();
    }
    LinkResult w = air_fault(air_writes(at));
    if (w.code)
        return w;
    if (!++air_token_)
        ++air_token_;
    if (!air_->edit(adds    ? StationOp::Add
                    : drops ? StationOp::Remove
                            : StationOp::Change,
                    adds ? url : at->url, drops ? at->name : shown, air_token_, adds || drops ? std::string() : url))
        return LinkResult(proto::err::busy, kCardUnavailable);
    token = air_token_;
    air_asks_.push_back({token, false, LinkResult()});
    return LinkResult();
}

bool App::link_addr_done(uint32_t token, LinkResult& r)
{
    for (auto it = air_asks_.begin(); it != air_asks_.end(); ++it)
        if (it->token == token && it->ended) {
            r = it->r;
            air_asks_.erase(it);
            return true;
        }
    return false;
}

void App::link_addr_drop(uint32_t token)
{
    air_asks_.erase(std::remove_if(air_asks_.begin(), air_asks_.end(),
                                   [token](const AirAsk& a) { return a.token == token; }),
                    air_asks_.end());
}

LinkResult App::link_addr_play(uint64_t id, int64_t now)
{
    now = step_time(now);
    if (!link_addr_ok())
        return LinkResult(proto::err::off);
    if (!player_)
        return LinkResult(proto::err::busy);
    if (dac_held())
        return LinkResult(proto::err::refused, kLinkUsbDac);
    const StationRow* s = air_at(id);
    if (!s)
        return LinkResult(proto::err::notFound);
    if (player_->station() && player_->playing() && player_->path() == kStationPath + s->url)
        return LinkResult();
    if (!radio_possible())
        return LinkResult(proto::err::offline, "no network");
    uint32_t row = air_->row(s->url);
    if (row == kNone)
        return LinkResult(proto::err::busy);
    idle_from_ = std::max(idle_from_, now);
    play_flush(now);
    local_play([this, row](int64_t at) {
        if (uint32_t g = player_->building())
            play_veto(g, LinkResult(proto::err::refused, kLinkNewerPlay));
        if (!player_->play_station(row, false))
            log_info("funeos: nothing to play\n");
        poll_player(at);
        queue_.sync(at);
    }, now, 0, 0, true);
    np_.invalidate("link_addr_play");
    return LinkResult();
}

bool App::air_sheet(SheetAsk& a) const
{
    const StationRow* s = air_page_.focused();
    if (!s || !air_known(s->url))
        return false;
    air_more(s->url, a);
    a.verbs.insert(a.verbs.begin(), "play");
    return true;
}

bool App::air_more(const std::string& url, SheetAsk& a) const
{
    int i = air_ ? air_->stations().find(url) : -1;
    if (i < 0)
        return false;
    const StationRow& s = air_->stations().rows[(size_t)i];
    a.t.air = true;
    a.t.named = true;
    a.t.title = s.name;
    a.t.source = s.url;
    if (s.own)
        a.verbs = {"rename station", "delete station"};
    return s.own;
}

void App::air_act(DetailPage::Act a, int64_t now, bool knob)
{
    if (a == DetailPage::Act::Back) {
        pop_page(now);
        return;
    }
    if (a != DetailPage::Act::Play)
        return;
    if (air_page_.on_add())
        air_add(now);
    else if (const StationRow* s = air_page_.focused())
        air_play(std::string(s->url), now, knob);
}

void App::style_air_rows(style::SetModel& m) const
{
    if constexpr (board::kStyleUi) {
        m.words = {"radio"};
        m.rows.resize(1);
        if (!air_)
            return;
        const std::vector<StationRow>& rows = air_->stations().rows;
        const RadioModel& now = air_->now();
        m.count = std::to_string(rows.size());
        for (const StationRow& s : rows) {
            style::SetRow r;
            r.title = s.name;
            r.svc = s.url;
            r.key = kStationKey;
            r.acts = r.folds = true;
            r.title_given = true;
            r.value_cut = true;
            r.now = s.url == now.url;
            if (s.url == now.url && !air_word_.empty()) {
                r.value = air_word_;
            } else if (s.url == now.url && now.st == RadioModel::St::Playing) {
                r.value = now.title.empty() ? "playing" : air_song(now);
                r.value_given = !now.title.empty();
            }
            m.rows[0].push_back(std::move(r));
        }
        style::SetRow add;
        add.title = "add station";
        add.svc = "add";
        add.key = kStationAddKey;
        add.acts = add.opens = true;
        m.rows[0].push_back(std::move(add));
    }
}

void App::style_air_press(const style::SetPress& p, int64_t now)
{
    if (p.key == kStationAddKey)
        air_add(now);
    else if (p.key == kStationKey)
        air_play(std::string(p.svc), now, false);
}

uint64_t App::style_air_stamp() const
{
    return air_ ? stamp_mix({(uint64_t)air_->rev(), (uint64_t)air_->now_rev(), hash64(air_word_)}) : 0;
}

}
