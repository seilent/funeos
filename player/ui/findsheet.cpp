#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <utility>

#include "../board/board.h"
#include "../core/log.h"
#include "../lib/index.h"
#include "../lib/playlog.h"
#include "app.h"

namespace fd {

namespace {

constexpr size_t kFindText = 64;
constexpr const char *kFindTitle = "\ntitle", *kFindArtist = "\nartist", *kFindGo = "\nsearch";

std::string find_cut(std::string s)
{
    size_t n = std::min(s.size(), kFindText);
    while (n > 0 && n < s.size() && ((unsigned char)s[n] & 0xC0) == 0x80)
        n--;
    s.resize(n);
    return s;
}

}

bool App::np_front() const
{
    if constexpr (board::kStyleUi)
        if (style_on())
            return own_np();
    return phase_ == Phase::Np;
}

std::string App::find_word(const RowItem& it) { return it.sub.empty() ? it.title : it.title + ", " + it.sub; }

bool App::find_can() const
{
    if (!board::kHasWifi || !find_view_.can || !np_front() || np_.variant() || (phone_.active && !mixed()) ||
        web_track() || mini_ || storage_ || saver_behind() || !lyrics_read() || lyrics_.unread || lyrics_.timed ||
        !lyrics_.plain.empty() || player_->book())
        return false;
    std::shared_ptr<const Snapshot> lib = player_->library();
    uint32_t t = player_->track();
    return lib && t < lib->tracks() && !lib->track(t).kind;
}

void App::set_find_view(const FindView& v, int64_t now)
{
    if (v.seq == find_view_.seq)
        return;
    bool came = v.state == FindState::Found && find_view_.state != FindState::Found;
    find_view_ = v;
    if (!sheet_.find || over_ != Over::Sheet || over_closing_)
        return;
    if (v.state == FindState::Saved || (v.state == FindState::Off && sheet_.results)) {
        if constexpr (board::kStyleUi)
            if (v.state == FindState::Saved && style_on())
                style_.lyrics_come(now);
        close_row_sheet(false, now);
        return;
    }
    if (!sheet_.results)
        return;
    if (came)
        find_menu(now);
    else
        row_tick(now);
}

void App::find_tick(int64_t now)
{
    if (over_ == Over::Volume && vol_.set_find(find_can()))
        over_dirty_ = true;
    if (over_ == Over::Dialog && dialog_ == DialogKind::LyricsNone && !over_closing_ && !find_can())
        dialog_dismiss(now);
    if (!find_due_ || over_ == Over::Volume)
        return;
    if (over_ == Over::None && !page_settled() && np_front())
        return;
    find_due_ = false;
    if (over_ != Over::None || !find_can())
        return;
    std::shared_ptr<const Snapshot> lib = player_->library();
    const LibTrack& t = lib->track(player_->track());
    std::string artist = lib->str(t.artist);
    find_id_ = t.id;
    find_title_ = find_cut(play_text(lib->str(t.title)));
    find_artist_ = artist == kUnknownArtist ? std::string() : find_cut(play_text(artist));
    open_find_sheet(now);
}

void App::open_find_sheet(int64_t now)
{
    if (!np_front() || over_ != Over::None || storage_ || off_)
        return;
    if (var_at_ >= 0)
        land_np_fade();
    sheet_ = SheetTarget{};
    sheet_.find = true;
    sheet_.title = "search lyrics";
    np_.cancel_touch();
    np_.clear_title_focus();
    begin_rows({}, now);
}

void App::find_menu(int64_t now) { menu_turn({}, now); }

void App::menu_turn(const RowItem& focus, int64_t now)
{
    row_items_ = row_group();
    row_menu(focus, now);
    over_closing_ = false;
    over_dirty_ = true;
    if (style_draws())
        return;
    over_moving_ = true;
    over_start_ = now;
    motion_begin(now);
}

std::vector<App::RowItem> App::find_rows() const
{
    std::vector<RowItem> out;
    auto item = [&out](const char* title, const std::string& value, const char* path) {
        out.push_back({SettingsPage::Key::None, EqField::Type, title, value, path});
    };
    if (!sheet_.results) {
        item("title", find_title_, kFindTitle);
        item("artist", find_artist_, kFindArtist);
        item("search", "", kFindGo);
        return out;
    }
    const char* line = nullptr;
    switch (find_view_.state) {
    case FindState::Off:
    case FindState::Loading:
        line = "loading";
        break;
    case FindState::Nothing:
        line = "nothing found";
        break;
    case FindState::CardFull:
        line = "card full";
        break;
    case FindState::AreaFull:
        line = "internal storage full";
        break;
    case FindState::Failed:
        line = "unavailable";
        break;
    case FindState::NoNetwork:
        item("no network", "", kFindGo);
        break;
    case FindState::Found:
    case FindState::Saving:
    case FindState::Saved:
        break;
    }
    if (line)
        out.push_back({SettingsPage::Key::None, EqField::Type, line, "", "", true});
    for (size_t i = 0; i < find_view_.rows.size(); i++) {
        const FindRow& r = find_view_.rows[i];
        char d[32] = "";
        if (r.ms > 0)
            snprintf(d, sizeof d, "%lld:%02lld", (long long)(r.ms / 60000), (long long)(r.ms / 1000 % 60));
        out.push_back({SettingsPage::Key::None, EqField::Type, r.title, d, std::to_string(i), false, true, r.artist});
    }
    return out;
}

void App::find_search(int64_t now)
{
    if (find_title_.empty() || !find_calls_.search || !find_stays())
        return;
    np_.touched(now);
    find_view_.state = FindState::Loading;
    find_view_.rows.clear();
    find_calls_.search(player_->track(), find_title_, find_artist_);
    bool again = std::exchange(sheet_.results, true);
    sheet_.title = "results";
    if (again)
        row_tick(now);
    else
        find_menu(now);
}

void App::find_back(int64_t now)
{
    if (find_calls_.stop)
        find_calls_.stop();
    find_view_.state = FindState::Off;
    find_view_.rows.clear();
    sheet_.results = false;
    sheet_.title = "search lyrics";
    find_menu(now);
}

void App::find_accept(const RowItem& it, int64_t now)
{
    if (it.path == kFindGo) {
        find_search(now);
        return;
    }
    if (it.path == kFindTitle || it.path == kFindArtist) {
        KbRequest r;
        bool title = it.path == kFindTitle;
        r.target = title ? KbTarget::FindTitle : KbTarget::FindArtist;
        r.title = title ? "title" : "artist";
        r.initial = title ? find_title_ : find_artist_;
        r.min = title ? 1 : 0;
        r.max = kFindText;
        close_row_sheet(true, now);
        row_return_ = {4};
        open_keyboard(std::move(r), now);
        return;
    }
    if (find_view_.state == FindState::Loading || find_view_.state == FindState::Saving || !find_calls_.pick)
        return;
    np_.touched(now);
    menu_.mark(menu_.focus());
    over_dirty_ = true;
    find_calls_.pick((size_t)strtoul(it.path.c_str(), nullptr, 10));
}

bool App::find_stays() const
{
    return np_front() && (!phone_.active || mixed()) && player_ && player_->track() != kNone &&
           offset_id(player_->track()) == find_id_;
}

}
