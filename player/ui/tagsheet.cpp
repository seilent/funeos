#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <utility>

#include "../lib/index.h"
#include "../sys/sys.h"
#include "app.h"
#include "switchwords.h"

namespace fd {

namespace {

constexpr size_t kTagText = 1024, kTagSongs = 500, kLoadDots = 3;
constexpr int64_t kLoadDotMs = 500;

struct Field {
    const char* name;
    uint16_t f;
    std::string RawTags::*m;
    bool song, album;
};

constexpr Field kFields[] = {{"title", kEditTitle, &RawTags::title, true, false},
                             {"artist", kEditArtist, &RawTags::artist, true, false},
                             {"album", kEditAlbum, &RawTags::album, true, true},
                             {"album artist", kEditAlbumArtist, &RawTags::album_artist, true, true},
                             {"track", kEditTrack, &RawTags::track, true, false},
                             {"tracks", kEditTrack, &RawTags::tracks, false, true},
                             {"disc", kEditDisc, &RawTags::disc, true, false},
                             {"discs", kEditDisc, &RawTags::discs, false, true},
                             {"year", kEditDate, &RawTags::date, true, true},
                             {"genre", kEditGenre, &RawTags::genre, true, true}};
constexpr const char *kSave = "\nsave", *kLook = "\nlook up", *kHit = "\nhit";

const Field* field_of(const std::string& name)
{
    for (const Field& f : kFields)
        if (name == f.name)
            return &f;
    return nullptr;
}

std::string RawTags::*total_of(const Field& f)
{
    return f.m == &RawTags::track ? &RawTags::tracks : f.m == &RawTags::disc ? &RawTags::discs : nullptr;
}

bool digits(const std::string& s, size_t most)
{
    return s.size() <= most && s.find_first_not_of("0123456789") == std::string::npos;
}

std::string year_of(const std::string& date)
{
    std::string y = date.substr(0, 4);
    return y.size() == 4 && digits(y, 4) ? y : date;
}

std::string field_text(const RawTags& t, const Field& f, const char* of)
{
    std::string v = t.*f.m;
    if (f.f == kEditDate)
        return year_of(v);
    if (auto m = total_of(f); m && !(t.*m).empty())
        v += of + t.*m;
    return v;
}

bool number_ok(const std::string& s)
{
    size_t at = s.find('/');
    return at == std::string::npos ? digits(s, 4) : at > 0 && digits(s.substr(0, at), 4) && digits(s.substr(at + 1), 4);
}

std::string apart(int64_t hit, int64_t own)
{
    if (hit <= 0 || own <= 0)
        return {};
    int64_t s = (std::abs(hit - own) + 500) / 1000;
    if (!s)
        return "same length";
    return std::to_string(s) + (hit > own ? " s longer" : " s shorter");
}

const char* reason(const TagView& v)
{
    return v.playing     ? "playing now"
           : v.low       ? "low battery"
           : v.full      ? "card full"
           : v.no_place  ? "not supported"
           : v.changed   ? "file changed"
           : v.cut       ? "card busy"
                         : "";
}

}

struct App::TagEdit {
    bool area = false, album = false, read = false, saving = false, finding = false, typing = false, back = false;
    TagLook look;
    std::vector<TagForm> forms;
    RawTags was, now;
    uint16_t mixed = 0, set = 0;
    std::string title, field;
    TagView view;
    TagFindView found;
    int64_t dot_at = -1;
    size_t dots = 0;
    int64_t ms = 0;
    std::array<int64_t, 4> place{};
    uint32_t left() const
    {
        return (uint32_t)std::count_if(forms.begin(), forms.end(), [](const TagForm& f) { return !f.read || !f.can; });
    }
};

App::TagEditPtr::TagEditPtr() = default;
App::TagEditPtr::~TagEditPtr() = default;

bool App::tags_can(const std::vector<uint32_t>& tracks)
{
    std::shared_ptr<const Snapshot> lib = hub_.library();
    if (!persist_ || !sys_ || !lib || tracks.empty() || tracks.size() > kTagSongs || board::kHosted)
        return false;
    for (uint32_t t : tracks)
        if (t >= lib->tracks() || lib->track(t).kind || track_sub(lib->track(t)) != 0 || deleting(t))
            return false;
    bool area = false;
    std::string rel;
    if (tag_song(tracks[0], area, rel) != DelWhy::Ok)
        return false;
    return delete_check(sys_->card_id(), lib_gen_, area) != DelWhy::ReadOnly;
}

void App::tags_open(const std::vector<uint32_t>& tracks, bool album, const std::string& title, int64_t now)
{
    if (tag_edit_.p && tag_edit_.p->saving && tags_on_) {
        open_tag_sheet(now);
        return;
    }
    auto e = std::make_unique<TagEdit>();
    e->album = album;
    e->title = title;
    std::vector<std::string> rels;
    for (uint32_t t : tracks) {
        bool area = false;
        std::string rel;
        if (tag_song(t, area, rel) != DelWhy::Ok || (!rels.empty() && area != e->area))
            continue;
        e->area = area;
        rels.push_back(std::move(rel));
    }
    DelWhy w = delete_check(sys_ ? sys_->card_id() : "", lib_gen_, e->area);
    if (w == DelWhy::Ok && (rels.size() != tracks.size() || !tag_look(e->look, e->area, std::move(rels))))
        w = DelWhy::Missing;
    if (delete_refused("tags not edited", title, w, now))
        return;
    if (std::shared_ptr<const Snapshot> lib = hub_.library(); lib && !album && tracks[0] < lib->tracks())
        e->ms = lib->track(tracks[0]).dur_ms;
    tag_edit_.p = std::move(e);
    open_tag_sheet(now);
}

void App::open_tag_sheet(int64_t now, const std::string& focus)
{
    if (!tag_edit_.p || over_ != Over::None || storage_ || off_)
        return;
    tag_edit_.p->typing = tag_edit_.p->back = false;
    sheet_ = SheetTarget{};
    sheet_.tags = true;
    sheet_.title = "edit tags";
    begin_rows({SettingsPage::Key::None, EqField::Type, "", "", focus}, now);
}

std::vector<App::RowItem> App::tag_rows() const
{
    std::vector<RowItem> out;
    if (!tag_edit_.p)
        return out;
    const TagEdit& e = *tag_edit_.p;
    auto line = [&out](const std::string& s) {
        out.push_back({SettingsPage::Key::None, EqField::Type, s, "", "", true});
    };
    if (e.saving) {
        const TagView& v = e.view;
        line(v.of > 1 ? "saving " + std::to_string(std::min(v.at + 1, v.of)) + " of " + std::to_string(v.of) : "saving");
        return out;
    }
    if (!e.read) {
        line("loading");
        return out;
    }
    if (std::none_of(e.forms.begin(), e.forms.end(), [](const TagForm& f) { return f.can; })) {
        line("not supported");
        return out;
    }
    if (e.finding)
        return tag_hits();
    if (e.album && style_on())
        line(count_label((uint32_t)e.forms.size(), "song", "songs"));
    if (uint32_t n = e.left())
        line(count_label(n, "song", "songs") + " not supported");
    for (const Field& f : kFields) {
        if (!(e.album ? f.album : f.song))
            continue;
        RowItem r{SettingsPage::Key::None, EqField::Type, f.name, field_text(e.now, f, " of "), f.name};
        r.changed = e.set & f.f;
        if (!r.changed && (e.mixed & f.f)) {
            r.value = "mixed";
            r.word = true;
        }
        out.push_back(std::move(r));
    }
    if (tag_find_calls_.search) {
        RowItem l{SettingsPage::Key::None, EqField::Type, "look up", "", kLook};
        l.off = (e.album ? e.now.album : e.now.title).empty();
        out.push_back(std::move(l));
    }
    RowItem s{SettingsPage::Key::None, EqField::Type, "save", "", kSave};
    s.off = !e.set;
    out.push_back(std::move(s));
    return out;
}

std::vector<App::RowItem> App::tag_hits() const
{
    const TagEdit& e = *tag_edit_.p;
    std::vector<RowItem> out;
    if (e.found.state == TagFound::Loading)
        out.push_back({SettingsPage::Key::None, EqField::Type, "loading" + std::string(e.dots, '.'), "", "", true});
    if (e.found.state == TagFound::Nothing)
        out.push_back({SettingsPage::Key::None, EqField::Type, "nothing found", "", "", true});
    if (e.found.state == TagFound::Failed)
        out.push_back({SettingsPage::Key::None, EqField::Type, "unavailable", "", kLook});
    if (e.found.state == TagFound::NoNetwork)
        out.push_back({SettingsPage::Key::None, EqField::Type, "no network", "", kLook});
    for (size_t i = 0; e.found.state == TagFound::Found && i < e.found.hits.size(); i++) {
        const TagHit& h = e.found.hits[i];
        std::string year = h.date.substr(0, 4), sub = e.album ? h.album_artist : h.artist;
        std::string from = e.album ? year : h.album + (h.album.empty() || year.empty() ? "" : ", ") + year;
        if (!from.empty())
            sub += (sub.empty() ? "" : "\n") + from;
        std::string value = !e.album ? apart(h.ms, e.ms) : h.songs ? count_label(h.songs, "song", "songs") : "";
        out.push_back({SettingsPage::Key::None, EqField::Type, e.album ? h.album : h.title, value,
                       kHit + std::to_string(i), false, true, sub});
        out.back().word = true;
    }
    return out;
}

void App::tag_search(int64_t now)
{
    TagEdit& e = *tag_edit_.p;
    TagQuery q;
    q.album = e.album;
    q.title = e.now.title;
    q.artist = e.album && !e.now.album_artist.empty() ? e.now.album_artist : e.now.artist;
    q.album_title = e.now.album;
    q.ms = e.ms;
    q.songs = e.album ? (uint32_t)e.forms.size() : 0;
    e.found.state = TagFound::Loading;
    e.dot_at = now;
    e.dots = 0;
    e.found.hits.clear();
    bool again = std::exchange(e.finding, true);
    tag_find_calls_.search(q);
    sheet_.results = true;
    sheet_.title = "results";
    if (again)
        row_tick(now);
    else
        menu_turn({}, now);
}

void App::tag_found_end()
{
    if (!tag_edit_.p || !tag_edit_.p->finding)
        return;
    tag_edit_.p->finding = false;
    tag_edit_.p->found = TagFindView();
    if (tag_find_calls_.stop)
        tag_find_calls_.stop();
}

void App::tag_form_back(int64_t now)
{
    tag_found_end();
    sheet_.results = false;
    sheet_.title = "edit tags";
    menu_turn({SettingsPage::Key::None, EqField::Type, "", "", kLook}, now);
}

void App::tag_pick(size_t i, int64_t now)
{
    TagEdit& e = *tag_edit_.p;
    if (i >= e.found.hits.size())
        return;
    const TagHit h = e.found.hits[i];
    auto put = [](std::string& to, const std::string& v) {
        if (!v.empty())
            to = v;
    };
    if (!e.album) {
        put(e.now.title, h.title);
        put(e.now.artist, h.artist);
        if (!h.track.empty())
            e.now.track = h.track, e.now.tracks = h.tracks;
        if (!h.disc.empty())
            e.now.disc = h.disc, e.now.discs = h.discs;
    }
    put(e.now.album, h.album);
    put(e.now.album_artist, h.album_artist);
    put(e.now.tracks, h.tracks);
    put(e.now.discs, h.discs);
    put(e.now.date, year_of(h.date) == year_of(e.was.date) ? e.was.date : h.date);
    e.set = tag_changes(e.was, e.now);
    tag_form_back(now);
}

void App::set_tag_find(const TagFindView& v, int64_t now)
{
    TagEdit* e = tag_edit_.p.get();
    if (v.seq == tag_find_seq_) {
        if (e && e->finding && e->found.state == TagFound::Loading && now - e->dot_at >= kLoadDotMs) {
            e->dot_at = now;
            e->dots = (e->dots + 1) % (kLoadDots + 1);
            row_tick(now);
        }
        return;
    }
    tag_find_seq_ = v.seq;
    if (!e || !e->finding || !sheet_.tags || over_ != Over::Sheet || over_closing_)
        return;
    if (v.state == TagFound::Off) {
        tag_form_back(now);
        return;
    }
    bool came = v.state == TagFound::Found && e->found.state != TagFound::Found;
    e->found = v;
    if (came)
        menu_turn({}, now);
    else
        row_tick(now);
}

void App::tag_accept(const RowItem& it, int64_t now)
{
    if (!tag_edit_.p || it.off)
        return;
    TagEdit& e = *tag_edit_.p;
    if (it.path == kSave) {
        tag_save(now);
        return;
    }
    if (it.path == kLook) {
        tag_search(now);
        return;
    }
    if (e.finding) {
        if (it.path.compare(0, strlen(kHit), kHit) == 0)
            tag_pick((size_t)strtoul(it.path.c_str() + strlen(kHit), nullptr, 10), now);
        return;
    }
    const Field* f = field_of(it.path);
    if (!f)
        return;
    KbRequest r;
    r.target = KbTarget::TagText;
    r.title = f->name;
    r.initial = field_text(e.now, *f, "/");
    r.max = kTagText;
    if (r.initial.size() > r.max) {
        toast_.show(now, "text too long", f->name);
        return;
    }
    if (f->f == kEditDate || f->f == kEditTrack || f->f == kEditDisc) {
        bool year = f->f == kEditDate, pair = total_of(*f);
        r.kind = KbKind::Number;
        r.extras = pair ? "/" : "";
        r.max = pair ? 9 : 4;
        if (year ? !digits(r.initial, 4) : !(pair ? number_ok(r.initial) : digits(r.initial, 4)))
            r.initial.clear();
        r.validate = [year, pair](const std::string& s) {
            bool ok = year ? s.empty() || (s.size() == 4 && digits(s, 4)) : pair ? number_ok(s) : digits(s, 4);
            return ok ? std::string() : year ? "4 digits" : pair ? "a number, or 3/11" : "a number";
        };
    }
    e.field = f->name;
    e.typing = true;
    close_row_sheet(true, now);
    open_keyboard(std::move(r), now);
}

void App::tag_typed(const std::string& text)
{
    const Field* f = tag_edit_.p ? field_of(tag_edit_.p->field) : nullptr;
    if (!f)
        return;
    TagEdit& e = *tag_edit_.p;
    std::string v = trim(text);
    if (auto m = total_of(*f)) {
        size_t at = v.find('/');
        e.now.*m = at == std::string::npos ? std::string() : v.substr(at + 1);
        e.now.*f->m = v.substr(0, at);
    } else if (f->f == kEditDate && v == year_of(e.was.date)) {
        e.now.date = e.was.date;
    } else {
        e.now.*f->m = v;
    }
    e.set = tag_changes(e.was, e.now);
}

int App::tag_bar() const
{
    if (!tag_edit_.p || !tag_edit_.p->saving)
        return -1;
    const TagView& v = tag_edit_.p->view;
    if (v.of < 2)
        return -1;
    uint64_t part = v.total ? std::min(v.done, v.total) * 1000 / v.total : 0;
    return (int)(((uint64_t)std::min(v.at, v.of) * 1000 + (v.at < v.of ? part : 0)) / v.of);
}

bool App::tag_reads() const { return tag_edit_.p && !tag_edit_.p->read; }

std::string App::tag_field() const { return tag_edit_.p ? tag_edit_.p->field : std::string(); }

bool App::tag_edited() const { return tag_edit_.p && tag_edit_.p->set && !tag_edit_.p->saving; }

void App::tag_back(int64_t now)
{
    if (tag_edit_.p && tag_edit_.p->finding) {
        tag_form_back(now);
        return;
    }
    bool ask = tag_edited();
    discard_slot_ = -1;
    close_row_sheet(ask, now);
    if (ask)
        open_dialog(DialogKind::TagLeave, "discard changes?", {kYes, kNo}, 1, now);
}

void App::tag_shut()
{
    tag_found_end();
    TagEdit* e = tag_edit_.p.get();
    if (!e || e->saving)
        return;
    e->back = e->typing || tag_edited();
    e->place = tag_place();
    if (!e->back)
        tag_edit_.p.reset();
}

void App::tag_drop()
{
    if (tag_edit_.p && !tag_edit_.p->saving)
        tag_edit_.p.reset();
}

void App::tag_moved(const AlbumMoves& moves)
{
    TagEdit* e = tag_edit_.p.get();
    if (!e || e->place[0] || (PageId)e->place[2] != PageId::Album)
        return;
    for (const AlbumMove& m : moves)
        if ((uint64_t)e->place[3] == m.first)
            e->place[3] = (int64_t)m.second;
}

std::array<int64_t, 4> App::tag_place() const
{
    if constexpr (board::kStyleUi)
        if (style_on())
            return {1, (int)style_.page(), style_.tops(style_.page_top()) ? (int)style_.page_top() : -1,
                    (int64_t)style_.page_key()};
    if ((phase_ != Phase::Page && phase_ != Phase::Np) || stack_.empty())
        return {0, (int)phase_, -1, 0};
    return {0, (int)phase_, (int)top(), (int64_t)stack_.back().key};
}

bool App::tag_lost() const
{
    const TagEdit* e = tag_edit_.p.get();
    if (!e || !e->back || off_ || storage_ || over_ != Over::None || !page_settled())
        return false;
    PageId id = (PageId)e->place[2];
    uint64_t key = (uint64_t)e->place[3];
    if constexpr (board::kStyleUi)
        if (style_on())
            return e->place[0] == 1 &&
                   !(e->place[2] < 0 ? style_.holds((style::Screen)e->place[1], key) : style_.holds(id));
    return e->place[0] == 0 && e->place[2] >= 0 &&
           std::none_of(stack_.begin(), stack_.end(), [&](const StackEntry& s) { return s.id == id && s.key == key; });
}

bool App::tag_waits() const
{
    if (!tag_edit_.p || !tag_edit_.p->back)
        return false;
    std::array<int64_t, 4> at = tag_place();
    return (at == tag_edit_.p->place || at[0] != tag_edit_.p->place[0]) && !off_ && !storage_ && !lock_shown_ && !pair_wait_ && !web_ask_wait_ &&
           !sync_ask_wait_;
}

bool App::tag_jump(int slot, int64_t now)
{
    bool asked = over_ == Over::Dialog && dialog_ == DialogKind::TagLeave;
    if (!tag_edit_.p || tag_edit_.p->saving || !(asked || tag_edit_.p->back || (over_ == Over::Sheet && sheet_.tags)))
        return false;
    if (!asked) {
        overlay_drop(now);
        if (!tag_edited()) {
            tag_edit_.p.reset();
            return false;
        }
        open_dialog(DialogKind::TagLeave, "discard changes?", {kYes, kNo}, 1, now);
    }
    discard_slot_ = slot;
    return true;
}

void App::tag_left(bool yes, int64_t now)
{
    if (yes) {
        tag_edit_.p.reset();
        return;
    }
    full_redraw("tag_left");
    open_tag_sheet(now, tag_field());
}

void App::tag_save(int64_t now)
{
    TagEdit& e = *tag_edit_.p;
    if (tag_low()) {
        toast_.show(now, "tags not saved", "low battery");
        return;
    }
    std::vector<TagAsk> l = tags_asked(e.forms, e.now, e.set);
    uint32_t of = (uint32_t)l.size();
    DelWhy w = l.empty() ? DelWhy::Missing : tag_start(std::move(l), e.area, LogBy::Unit);
    if (w == DelWhy::Running) {
        toast_.show(now, "tags not saved", "still saving another");
        return;
    }
    if (delete_refused("tags not saved", e.title, w, now))
        return;
    e.saving = true;
    e.view = TagView();
    e.view.of = of;
    row_tick(now);
}

void App::tag_done(const TagView& v, int64_t now)
{
    if (!tag_edit_.p || !tag_edit_.p->saving)
        return;
    uint32_t ok = v.saved + v.same, of = v.of + tag_edit_.p->left();
    if (!ok && !v.changed && !v.unfinished && !v.no_place && sheet_.tags && over_ == Over::Sheet && !over_closing_) {
        tag_edit_.p->saving = false;
        menu_turn({SettingsPage::Key::None, EqField::Type, "", "", kSave}, now);
        toast_.show(now, "tags not saved", reason(v));
        return;
    }
    std::unique_ptr<TagEdit> e = std::move(tag_edit_.p);
    if (sheet_.tags)
        close_row_sheet(false, now);
    if (ok == of)
        toast_.show(now, "tags saved", e->title);
    else if (ok)
        toast_.show(now, std::to_string(ok) + " of " + std::to_string(of) + " songs saved",
                    v.of == ok ? "not supported" : v.unfinished ? "finished at the next start" : reason(v));
    else
        toast_.show(now, v.unfinished ? "tags not saved yet" : "tags not saved",
                    v.unfinished ? "finished at the next start" : reason(v));
}

void App::tag_poll(int64_t now)
{
    TagEdit* e = tag_edit_.p.get();
    if (e && e->saving && tags_on_)
        e->view = tags_.view();
    if (tag_lost()) {
        bool said = tag_edited();
        std::unique_ptr<TagEdit> gone = std::move(tag_edit_.p);
        if (said)
            toast_.show(now, "tags not saved", gone->title);
        return;
    }
    if (!e || e->read)
        return;
    bool cut = false;
    if (!e->look.take(e->forms, cut))
        return;
    e->read = true;
    if (cut || std::none_of(e->forms.begin(), e->forms.end(), [](const TagForm& f) { return f.read; })) {
        std::unique_ptr<TagEdit> gone = std::move(tag_edit_.p);
        if (sheet_.tags)
            close_row_sheet(false, now);
        toast_.show(now, "tags not read", gone->title);
        return;
    }
    e->was = e->now = tags_shared(e->forms, e->mixed);
}

void App::shot_tags(const std::string& how, int64_t now)
{
    auto e = std::make_unique<TagEdit>();
    bool album = how == "album" || how == "savingalbum";
    e->album = album;
    e->title = album ? "Harbour Lights" : "Every Window on the North Side";
    e->read = how != "loading";
    for (int i = 0; i < (album ? 11 : 1); i++) {
        TagForm f;
        f.read = f.can = true;
        f.now.title = how == "empty" ? "夜明けの灯台" : "Every Window on the North Side";
        f.now.artist = how == "empty" ? "青瓦クラブ" : "The Night Ferries; Ada Winter";
        f.now.track = how == "empty" ? "7" : std::to_string(i + 3);
        if (how != "empty") {
            f.now.album = "Harbour Lights";
            f.now.album_artist = "The Night Ferries";
            f.now.tracks = "11";
            f.now.disc = f.now.discs = "1";
            f.now.date = "2019-05-03";
            f.now.genre = i % 2 ? "Rock" : "Indie";
        }
        e->forms.push_back(std::move(f));
    }
    e->was = e->now = tags_shared(e->forms, e->mixed);
    if (album)
        e->now.date = "2018";
    else if (how != "empty")
        e->now.title += " of the River";
    e->set = tag_changes(e->was, e->now);
    e->saving = how == "saving" || how == "savingalbum";
    e->view.of = album ? 11 : 1;
    e->view.at = album ? 3 : 0;
    e->ms = 252000;
    tag_edit_.p = std::move(e);
    static const std::pair<const char*, TagFound> finds[] = {{"find", TagFound::Loading},
                                                             {"results", TagFound::Found},
                                                             {"nothing", TagFound::Nothing},
                                                             {"failed", TagFound::Failed},
                                                             {"nonet", TagFound::NoNetwork}};
    if (!tag_find_calls_.search)
        tag_find_calls_ = {[](const TagQuery&) {}, [] {}};
    open_tag_sheet(now);
    for (const auto& f : finds) {
        if (how != f.first)
            continue;
        tag_search(now);
        TagFindView v;
        v.state = f.second;
        v.seq = tag_find_seq_ + 1;
        auto hit = [&v](const char* t, const char* a, const char* al, const char* y, int64_t ms) {
            TagHit h;
            h.title = t, h.artist = a, h.album = al, h.date = y, h.ms = ms;
            v.hits.push_back(std::move(h));
        };
        if (v.state == TagFound::Found) {
            hit("Every Window on the North Side of the River", "The Night Ferries; Ada Winter", "Harbour Lights", "2019", 252000);
            hit("Every Window on the North Side", "The Night Ferries", "Live at the Old Pier", "2021", 254000);
            hit("North Side of the River", "Ada Winter", "Paper Weather", "2016", 238000);
            hit("遠い窓", "青瓦クラブ", "坂の上の信号", "2018", 283000);
            hit("Every Window", "Ada Winter", "Tin Roof Hours", "2012", 204000);
        }
        set_tag_find(v, now);
    }
}

}
