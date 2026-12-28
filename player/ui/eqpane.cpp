#include "eqpane.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "../lib/util.h"
#include "accent.h"
#include "size.h"

namespace fd {

namespace {

int to64(fx u) { return (to_px(u) + 512) >> 10; }
constexpr int ms_of(fx t) { return t >> kFxBits; }

const char* kFieldTitles[4] = {"type", "frequency", "gain", "q"};

bool on_row(const EqPane::ERow& r)
{
    return r.kind == EqPane::ERow::On || r.kind == EqPane::ERow::EarStage || r.kind == EqPane::ERow::UserStage;
}

uint64_t row_key(const EqPane::ERow& r)
{
    return (uint64_t)r.kind * 1000 + (uint64_t)(r.band + 1) * 10 + (uint64_t)r.field + 1;
}

fx title_alpha(fx mix, fx dim)
{
    return fx_lerp(fx_lerp(tok::type_settingsItem_alphaDim, tok::type_settingsItem_alpha, mix),
                   fx_lerp(tok::alpha_low, tok::alpha_high, mix), dim);
}

fx value_alpha(fx mix, fx dim)
{
    return fx_lerp(fx_lerp(tok::settingsValueDim, tok::settingsValueFocused, mix), tok::settingsValueDim, dim);
}

fx change_ease(int e)
{
    int d = ms_of(tok::motion_listChange);
    return e <= 0 ? 0 : e >= d ? kOne : curve(Curve::EaseOut, (fx)((int64_t)e * kOne / d));
}

int slid(int off, int e) { return fx_round(fx_mul(fx_int(off), kOne - change_ease(e))); }

std::string field_text(const EqBandI& b, EqField f)
{
    switch (f) {
    case EqField::Type:
        return eq_type_text(b.type, false);
    case EqField::Freq:
        return eq_freq_text(b.milli_hz, b.grid);
    case EqField::Gain:
        return eq_gain_text(b.gain10, true);
    case EqField::Q:
        return eq_q_text(b.q100);
    }
    return "";
}

}

uint64_t EqPane::Rows::key(int row, int) const { return row_key(v[(size_t)row]); }

bool EqPane::Rows::find(uint64_t k, int& row, int& col) const
{
    for (int r = 0; r < count(); r++)
        if (key(r, 0) == k) {
            row = r;
            col = 0;
            return true;
        }
    return false;
}

void EqPane::start()
{
    list_.set_fonts(&fonts_, [this](Fonts& f, int row, const Row&, RowLines& l) {
        const std::string& v = rows_.v[(size_t)row].value;
        size_t n = 1 + (size_t)std::count(v.begin(), v.end(), '\n');
        l.add[0] = (int16_t)(settings_rows_h(f, n) - px(sz().settingsPitch));
    });
    list_.attach(&rows_, sz().settingsPitch, tok::page_contentTop, content_bottom());
}

void EqPane::open(EqStore* store, int output, int64_t now)
{
    if (store_ && output != output_)
        end_field(now);
    store_ = store;
    output_ = output;
    end_change();
    enter_held_ = editing_ = field_on_ = pick_on_ = false;
    stage_at_ = -1;
    rows_.v.clear();
    build(now);
    list_.set_focus(stages_ && output < kEqOutputs ? 2 : 0, 0, now, false);
    list_.scroll().set(0);
    cancel_touch();
    dirty_ = true;
}

void EqPane::sync(int64_t now, bool frame)
{
    if (stale() && !(served_ && enter_at_ >= 0))
        build(now);
    plain_ = plain_ && !frame;
}

bool EqPane::enter_build(int64_t now, bool held, bool land)
{
    Was was = was_rows(now);
    build(now, 0, held);
    if (land) {
        list_.ensure_visible(now);
        list_.scroll().land();
    }
    bool in = enter_new(was, now);
    enter_ready_ = enter_ready_ && !(held && in);
    enter_held_ = (held && in) || enter_held_;
    return in;
}

void EqPane::close(int64_t now)
{
    editing_ = field_on_ = pick_on_ = false;
    stage_at_ = -1;
    set_parts(false);
    build(now);
}

void EqPane::reset(int64_t now)
{
    build(now);
    list_.set_focus(0, 0, now, false);
    list_.scroll().set(0);
}

void EqPane::restamp(int i, bool part, const ERow& was)
{
    uint64_t s = row_stamp(i);
    if (s == std::exchange(stamps_[(size_t)i], s))
        return;
    auto owe = [&](std::vector<RowDirt>& v) {
        if (std::none_of(v.begin(), v.end(), [&](const RowDirt& d) { return d.row == i; }))
            v.push_back({i, was});
    };
    if (part)
        owe(row_dirt_);
    if (!under_whole_)
        owe(under_dirt_);
}

const EqPane::ERow& EqPane::rest_row(int i) const
{
    for (const RowDirt& d : row_dirt_)
        if (rest_ && d.row == i)
            return d.was;
    return rows_.v[(size_t)i];
}

Rect EqPane::value_part(const ERow& was, const ERow& r) const
{
    Geo a, b;
    geo(was, 0, 0, false, a);
    geo(r, 0, 0, false, b);
    const Rect row{0, 0, kPortraitW, std::max(a.h, b.h)};
    if (editing_ || was.title != r.title || was.value == r.value || was.value.empty() || r.value.empty() ||
        a.tl != b.tl || a.h != b.h)
        return row;
    auto wide = [&](const std::string& s) { return fonts_.width64(b.vs, s.c_str()); };
    auto inside = [](const std::string& s, size_t k) { return k < s.size() && ((unsigned char)s[k] & 0xC0) == 0x80; };
    const int pad = px(tok::focus_border) + 1;
    Rect out;
    for (int l = 0; l < Geo::kLines; l++) {
        const std::string &s = a.lines[l], &t = b.lines[l];
        if (s == t)
            continue;
        if (a.bases[l] != b.bases[l])
            return row;
        size_t n = std::min(s.size(), t.size()), head = 0, tail = 0;
        while (tail < n && s[s.size() - 1 - tail] == t[t.size() - 1 - tail])
            tail++;
        while (tail > 0 && inside(t, t.size() - tail))
            tail--;
        bool even = wide(s) == wide(t);
        while (even && head < n - tail && s[head] == t[head])
            head++;
        while (head > 0 && (inside(s, head) || inside(t, head)))
            head--;
        for (const std::string* v : {&s, &t}) {
            std::string mid = v->substr(head, v->size() - tail - head);
            int x64 = b.right64 - wide(v->substr(head));
            if (!mid.empty())
                out = out.unite(line_ink_box(fonts_, b.vs, mid, x64, b.bases[l]).grow(pad));
        }
    }
    return out.empty() ? row : out.intersect(row);
}

void EqPane::dirt_rects(const std::vector<RowDirt>& dirt, HeldRows& out) const
{
    out.clear();
    for (const RowDirt& d : dirt) {
        Rect at = value_part(d.was, rows_.v[(size_t)d.row]);
        int y = list_.row_px(d.row);
        out.push_back(Rect{at.x0, y + at.y0, at.x1, y + at.y1});
    }
}

uint64_t EqPane::set_sig() const
{
    if (!store_)
        return 0;
    return stamp_mix({(uint64_t)output_, (uint64_t)store_->graphic(output_), (uint64_t)store_->listed_once(),
                      hash64(store_->key(output_)), hash64(store_->preset(output_)), hash64(store_->origin(output_)),
                      (uint64_t)store_->cap(output_ % kEqOutputs)});
}

bool EqPane::same_store() const
{
    return store_ && rev_ == store_->rev() && set_sig() == set_sig_ && !changing();
}

bool EqPane::calm(int64_t now) const
{
    return settled() && !list_.focus_moving(now) && !glow_live(now) && lit_row(now) < 0;
}

void EqPane::under_done()
{
    under_whole_ = false;
    under_dirt_.clear();
    under_gen_ = list_.gen();
    under_focus_ = list_.focus_row();
    under_edit_ = editing_;
}

bool EqPane::under_dirt(uint32_t gens, HeldRows& out) const
{
    if (under_whole_ || gens != list_.gen() - under_gen_ || under_focus_ != list_.focus_row() ||
        under_edit_ != editing_)
        return false;
    dirt_rects(under_dirt_, out);
    return true;
}

void EqPane::build(int64_t now, uint64_t focus, bool held)
{
    std::vector<ERow> out;
    int p = output_, base = p % kEqOutputs, c = eq_correction_slot(base);
    bool graphic = store_ && store_->graphic(p);
    if (stages_) {
        out.push_back({ERow::Output, -1, EqField::Type, "output", base ? "bluetooth" : "jack"});
        out.push_back({ERow::EarStage, -1, EqField::Type, "correction eq", !store_ || store_->on(c) ? "on" : "off"});
        out.push_back({ERow::UserStage, -1, EqField::Type, "eq", !store_ || store_->on(base) ? "on" : "off"});
    } else {
        out.push_back({ERow::On, -1, EqField::Type, p >= kEqOutputs ? "correction eq" : "eq",
                       !store_ || store_->on(p) ? "on" : "off"});
    }
    out.push_back({ERow::Mode, -1, EqField::Type, "mode", graphic ? "graphic" : "parametric"});
    ERow head{ERow::Headroom, -1, EqField::Type, "total", ""}, peak{ERow::Peak, -1, EqField::Type, "peak gain", ""};
    peak_line_.clear();
    EqPaneRows rows = store_ ? eq_pane_rows(*store_, p) : EqPaneRows();
    bool headed = rows.total, peaked = rows.peak;
    head.value = rows.has_total ? eq_gain_text(rows.total10, false) : rows.total_off;
    if (rows.has_peak)
        peak.value = eq_gain_text(rows.peak10, true);
    if (peaked)
        peak_line_ = rows.corrects        ? "correction eq only"
                     : rows.capped        ? head.value
                     : peak.value.empty() ? ""
                                          : peak.title + " " + peak.value;
    if (!graphic)
        out.push_back({ERow::Profile, -1, EqField::Type, "profile", store_ ? store_->profile_text(p) : "off"});
    if (graphic)
        out.push_back({ERow::Preset, -1, EqField::Type, "preset", store_->preset_text(p)});
    for (EqAct a : rows.acts) {
        if (a == EqAct::Save)
            out.push_back({ERow::SavePreset, -1, EqField::Type, "save preset", ""});
        else if (a == EqAct::Update)
            out.push_back({ERow::UpdatePreset, -1, EqField::Type, "update preset", store_->preset_name(rows.origin)});
        else if (a == EqAct::Reset)
            out.push_back({ERow::ResetCustom, -1, EqField::Type, "reset custom", ""});
        else if (a == EqAct::Delete)
            out.push_back({ERow::DeletePreset, -1, EqField::Type, "delete preset", ""});
        else if (a == EqAct::Rename)
            out.push_back({ERow::RenamePreset, -1, EqField::Type, "rename preset", ""});
        else
            out.push_back({ERow::ExportPreset, -1, EqField::Type, "export preset", ""});
    }
    if (!board::kHosted && store_ && store_->importable(graphic))
        out.push_back({ERow::Import, -1, EqField::Type, "import", ""});
    if (graphic) {
        if (store_->preset(p) != "off" && !store_->preset_missing(p)) {
            const EqProfileI& g = store_->graphic_profile(p);
            out.push_back({ERow::Auto, -1, EqField::Type, "preamp", eq_gain_text(g.preamp10, false)});
            if (headed)
                out.push_back(head);
            for (int i = 0; i < fa::kEqStageBands; i++)
                out.push_back({ERow::Gain, i, EqField::Gain, eq_freq_text(g.bands[i].milli_hz, g.bands[i].grid),
                               eq_gain_text(store_->gain(p, i), true)});
        }
    } else if (store_ && store_->listed(p)) {
        const EqProfileI& pr = store_->shown(p);
        out.push_back({ERow::Preamp, -1, EqField::Type, "preamp", eq_gain_text(pr.preamp10, false)});
        if (headed)
            out.push_back(head);
        if (peaked)
            out.push_back(peak);
        for (int i = 0; i < pr.count; i++)
            out.push_back({ERow::Band, i, EqField::Type, std::to_string(i + 1), eq_band_text(pr.bands[i])});
        if (pr.count < fa::kEqStageBands)
            out.push_back({ERow::AddBand, -1, EqField::Type, "add band", ""});
        if (pr.count > 1)
            out.push_back({ERow::RemoveBand, -1, EqField::Type, "remove band", std::to_string(pr.count)});
    }
    if (headed && std::none_of(out.begin(), out.end(), [](const ERow& r) { return r.kind == ERow::Headroom; }))
        out.push_back(head);
    for (ERow& r : out)
        if (r.kind != ERow::Band && r.value.find('\n') == std::string::npos) {
            std::vector<std::string> l =
                settings_value_lines(fonts_, role::pageRowTitle, r.title, r.value, true, false, Geo::kLines);
            for (size_t k = 1; k < l.size(); k++)
                l[0] += "\n" + l[k];
            if (l.size() > 1)
                r.value = l[0];
        }
    uint64_t key = focus ? focus : list_.focus_key();
    int was = rows_.count();
    bool same = out.size() == rows_.v.size() &&
                std::equal(out.begin(), out.end(), rows_.v.begin(),
                           [](const ERow& a, const ERow& b) { return row_key(a) == row_key(b); });
    if (same && held && served_ && enter_at_ >= 0) {
        seen_rev_ = store_ ? store_->rev() : 0;
        seen_levels_ = store_ ? store_->levels_rev() : 0;
        return;
    }
    uint64_t lit = lit_.row >= 0 && lit_.row < was ? row_key(rows_.v[(size_t)lit_.row]) : 0;
    auto lines = [](const ERow& r) { return std::count(r.value.begin(), r.value.end(), '\n'); };
    const bool level = same && key == list_.focus_key() &&
                       std::equal(out.begin(), out.end(), rows_.v.begin(),
                                  [&](const ERow& a, const ERow& b) { return lines(a) == lines(b); }),
               kept = same_store(), levels = kept && parts_ && levels_rev_ != store_->levels_rev();
    bool part = level && levels && !dirty_ && calm(now);
    const int view = list_.view_px();
    rows_.v.swap(out);
    if (!same) {
        plain_ = true;
        end_change();
        int row = 0, col = 0;
        lit_.row = lit && rows_.find(lit, row, col) ? row : -1;
    }
    shape_ = rows_.v.size();
    for (const ERow& r : rows_.v)
        shape_ = stamp_mix({shape_, row_key(r)});
    stamps_.resize(rows_.v.size());
    under_whole_ = under_whole_ || !level || !kept;
    for (int i = 0; i < (int)rows_.v.size(); i++)
        restamp(i, part, same ? out[(size_t)i] : rows_.v[(size_t)i]);
    if (!list_.keep_motion(&rows_, was, key))
        list_.reset_model(&rows_, now, key);
    part = part && view == list_.view_px();
    if (!part)
        row_dirt_.clear();
    if (editing_ && list_.focus_key() != edit_key_)
        editing_ = false;
    rev_ = store_ ? store_->rev() : 0;
    levels_rev_ = store_ ? store_->levels_rev() : 0;
    set_sig_ = set_sig();
    dirty_ = dirty_ || !part;
}

void EqPane::begin_edit()
{
    const ERow& r = rows()[(size_t)list_.focus_row()];
    if (!store_ || r.kind == ERow::Band || r.kind == ERow::Auto || r.kind == ERow::AddBand || r.kind == ERow::RemoveBand ||
        r.kind == ERow::SavePreset || r.kind == ERow::DeletePreset || r.kind == ERow::RenamePreset ||
        r.kind == ERow::Import || r.kind == ERow::ExportPreset || r.kind == ERow::UpdatePreset ||
        r.kind == ERow::ResetCustom)
        return;
    edit_key_ = row_key(r);
    edit_ = store_->snapshot(output_);
    editing_ = true;
    dirty_ = true;
}

void EqPane::confirm()
{
    editing_ = false;
    dirty_ = true;
}

bool EqPane::cancel(int64_t now)
{
    if (!editing_)
        return false;
    revert(now);
    return true;
}

void EqPane::revert(int64_t now)
{
    if (!editing_)
        return;
    editing_ = false;
    store_->restore(output_, edit_, now);
    build(now);
}

bool EqPane::step_value(int delta, bool coarse, int64_t now)
{
    if (!editing_ || !store_)
        return false;
    const ERow r = rows()[(size_t)list_.focus_row()];
    int p = output_;
    bool ok = false;
    if (r.kind == ERow::Gain)
        ok = store_->step_gain(p, r.band, delta, coarse, now);
    else if (r.kind == ERow::Preamp)
        ok = store_->step_preamp(p, delta, coarse, now);
    if (!ok)
        return false;
    enter_build(now);
    return true;
}

bool EqPane::value_row(ERow& r) const
{
    int i = list_.focus_row();
    if (editing_ || !store_ || i < 0 || i >= (int)rows().size())
        return false;
    const ERow& f = rows()[(size_t)i];
    if (f.kind != ERow::Preamp && f.kind != ERow::Gain)
        return false;
    r = f;
    return true;
}

bool EqPane::value_of(const ERow& r, int& value) const
{
    uint64_t k = row_key(r);
    bool listed = r.kind == ERow::Sub ? has_band(r.band) && r.field != EqField::Type
                                      : std::any_of(rows().begin(), rows().end(), [&](const ERow& w) { return row_key(w) == k; });
    if (!store_ || !listed || (r.kind != ERow::Preamp && r.kind != ERow::Gain && r.kind != ERow::Sub))
        return false;
    const EqProfileI& p = store_->shown(output_);
    if (r.kind == ERow::Preamp)
        value = p.preamp10;
    else if (r.kind == ERow::Gain)
        value = store_->gain(output_, r.band);
    else
        value = r.field == EqField::Freq ? p.bands[r.band].milli_hz
                : r.field == EqField::Gain ? p.bands[r.band].gain10
                                           : p.bands[r.band].q100;
    return true;
}

bool EqPane::apply(const ERow& r, int value, int64_t now)
{
    int cur = 0;
    sync(now, false);
    if (!value_of(r, cur))
        return false;
    bool ok = r.kind == ERow::Preamp ? store_->set_preamp(output_, value, now)
              : r.kind == ERow::Gain ? store_->set_gain(output_, r.band, value, now)
                                     : store_->set_band(output_, r.band, r.field, value, now);
    if (!ok)
        return false;
    Was was = was_rows(now);
    build(now, row_key(r));
    if (enter_new(was, now)) {
        enter_held_ = true;
        enter_ready_ = false;
    }
    return true;
}

std::vector<EqPane::ERow> EqPane::band_items(int band) const
{
    std::vector<ERow> out;
    if (!has_band(band))
        return out;
    const EqBandI& b = store_->shown(output_).bands[band];
    for (int f = 0; f < 4; f++)
        out.push_back({ERow::Sub, band, (EqField)f, kFieldTitles[f], field_text(b, (EqField)f)});
    return out;
}

bool EqPane::has_band(int band) const
{
    return store_ && !store_->graphic(output_) && store_->listed(output_) && band >= 0 &&
           band < store_->shown(output_).count;
}

int EqPane::type_of(int band) const
{
    if (!has_band(band))
        return -1;
    fa::BandType t = store_->shown(output_).bands[band].type;
    const fa::BandType kTypes[] = {fa::BandType::Off, fa::BandType::Peak, fa::BandType::LowShelf, fa::BandType::HighShelf};
    for (int i = 0; i < 4; i++)
        if (kTypes[i] == t)
            return i;
    return -1;
}

int EqPane::focus_band() const
{
    int i = list_.focus_row();
    return i >= 0 && i < (int)rows().size() && rows()[(size_t)i].kind == ERow::Band ? rows()[(size_t)i].band : -1;
}

bool EqPane::begin_field(const ERow& r)
{
    if (!has_band(r.band))
        return false;
    field_snap_ = store_->snapshot(output_);
    field_row_ = r;
    field_on_ = true;
    return true;
}

bool EqPane::field_step(int delta, bool coarse, int64_t now)
{
    if (!field_on_ || !has_band(field_row_.band) ||
        !store_->step_band(output_, field_row_.band, field_row_.field, delta, coarse, now))
        return false;
    build(now);
    return true;
}

bool EqPane::field_set(int value, int64_t now)
{
    if (!field_on_ || !has_band(field_row_.band) || !store_->set_band(output_, field_row_.band, field_row_.field, value, now))
        return false;
    build(now);
    return true;
}

bool EqPane::end_field(int64_t now)
{
    if (!field_on_)
        return false;
    field_on_ = false;
    store_->restore(output_, field_snap_, now);
    build(now);
    return true;
}

bool EqPane::lifts(int i) const
{
    if (!store_ || i < 0 || i >= (int)rows().size())
        return false;
    const ERow& r = rows()[(size_t)i];
    return (r.kind == ERow::Mode || r.kind == ERow::Profile || r.kind == ERow::Preset || on_row(r)) && !other_stage(r);
}

bool EqPane::lift_ahead(int i) const
{
    if (lifts(i))
        return true;
    if (editing_ || !store_ || i < 0 || i >= (int)rows().size())
        return false;
    ERow::Kind k = rows()[(size_t)i].kind;
    return k == ERow::Preamp || k == ERow::Gain;
}

bool EqPane::pick_short() const { return pick_on_ && (pick_row_.kind == ERow::Mode || on_row(pick_row_)); }

bool EqPane::flip(int64_t now)
{
    int i = list_.focus_row();
    if (!lifts(i) || !on_row(rows()[(size_t)i]) || !store_->set_on(output_, !store_->on(output_), now))
        return false;
    enter_build(now, true);
    return true;
}

bool EqPane::begin_pick()
{
    int i = list_.focus_row();
    if (!lifts(i))
        return false;
    const ERow& r = rows()[(size_t)i];
    field_snap_ = store_->snapshot(output_);
    pick_row_ = r;
    pick_on_ = true;
    pick_moved_ = false;
    if (r.kind == ERow::Mode)
        pick_choices_ = {{"parametric", "parametric"}, {"graphic", "graphic"}};
    else if (on_row(r))
        pick_choices_ = {{"on", "on"}, {"off", "off"}};
    else
        pick_choices_ = r.kind == ERow::Profile ? store_->profile_choices(output_) : store_->preset_choices(output_);
    return true;
}

std::vector<std::string> EqPane::pick_words(int& current, std::vector<bool>& mixed) const
{
    std::vector<std::string> out;
    current = -1;
    mixed.clear();
    if (!store_)
        return out;
    std::string cur = pick_row_.kind == ERow::Mode      ? (store_->graphic(output_) ? "graphic" : "parametric")
                      : on_row(pick_row_)               ? (store_->on(output_) ? "on" : "off")
                      : store_->following(output_)      ? "default"
                      : pick_row_.kind == ERow::Profile ? store_->key(output_)
                                                        : store_->preset(output_);
    for (const auto& c : pick_choices_) {
        if (c.first == cur)
            current = (int)out.size();
        out.push_back(c.second);
        mixed.push_back(c.first.find('/') != std::string::npos);
    }
    return out;
}

bool EqPane::pick_set(int i, int64_t now)
{
    if (!pick_on_ || !store_ || i < 0 || i >= (int)pick_choices_.size())
        return false;
    const std::string& key = pick_choices_[(size_t)i].first;
    bool ok = pick_row_.kind == ERow::Mode      ? store_->set_mode(output_, key == "graphic", now)
              : on_row(pick_row_)               ? store_->set_on(output_, key == "on", now)
              : pick_row_.kind == ERow::Profile ? store_->set_profile(output_, key, now)
                                                : store_->set_preset(output_, key, now);
    if (!ok)
        return false;
    pick_moved_ = true;
    enter_build(now, true);
    return true;
}

bool EqPane::end_pick(int64_t now)
{
    if (!pick_on_)
        return false;
    pick_on_ = false;
    if (!pick_moved_)
        return false;
    store_->restore(output_, field_snap_, now);
    build(now);
    enter_held_ = false;
    end_change();
    return true;
}

std::string EqPane::pick_title() const
{
    bool named = store_ && output_ == kEqSlots - 1 && !store_->headset_name().empty() &&
                 (pick_row_.kind == ERow::Profile || pick_row_.kind == ERow::Preset);
    return named ? pick_row_.title + " " + store_->headset_name() : pick_row_.title;
}

bool EqPane::resize(bool add, int64_t now)
{
    int n = store_->shown(output_).count;
    if (!(add ? store_->add_band(output_, now) : store_->remove_band(output_, now)))
        return false;
    Was was = was_rows(now);
    ERow to{add ? ERow::Band : n - 1 > 1 ? ERow::RemoveBand : ERow::AddBand, add ? n : -1, EqField::Type, "", ""};
    build(now, row_key(to));
    if (add)
        list_.ensure_visible(now);
    if (enter_new(was, now) && add) {
        enter_held_ = true;
        enter_ready_ = false;
        lit_.reset();
        int row = list_.focus_row();
        list_.set_focus(row > 0 ? row - 1 : row + 1, 0, now, false);
        list_.set_focus(row, 0, now, false);
    }
    return true;
}

EqPane::Was EqPane::was_rows(int64_t now) const
{
    Was w;
    w.focus = list_.focus_key();
    w.thumb = thumb(now);
    w.view = enter_held_ ? start_view() : list_.view_px();
    bool chain = enter_held_ && rows_fit();
    int e = change_ms(now);
    for (int i = 0; i < (int)rows_.v.size(); i++) {
        uint64_t k = row_key(rows_.v[(size_t)i]);
        w.keys.push_back(k);
        Look look = look_of(i, now);
        if (look.in == 0)
            continue;
        const Step* s = step_of(i);
        int top = list_.row_px(i);
        fx mix = mix_of(i, now);
        w.rows.push_back({rows_.v[(size_t)i], top + drift(i, now), list_.row_px(i + 1) - top, mix,
                          lit_.on(i, now) ? kOne : mix, look, s ? Step{k, s->at - e, s->from} : Step{},
                          chain && old_[(size_t)i].had ? old_[(size_t)i].stamp : lift_stamp(i),
                          chain ? old_[(size_t)i].rest : i == list_.rest_row()});
    }
    for (const Drawn& d : leave_) {
        Look look = left_of(d, now);
        if (look.in > 0)
            w.rows.push_back({d.row, d.top + list_.view_px(), d.h, d.mix, d.title, look, {row_key(d.row), 0, look},
                              d.stamp, d.rest});
    }
    return w;
}

void EqPane::take_scroll(Was& was)
{
    Scroll& s = list_.scroll();
    if (s.flinging())
        s.freeze();
    else if (!list_.dragging())
        s.land();
    int far = list_.view_px() - was.view, most = px(list_.bottom() - list_.top());
    int cut = far - std::clamp(far, -most, most);
    for (Drawn& d : was.rows)
        d.top += cut;
    was.view += cut;
}

bool EqPane::enter_new(Was& was, int64_t now)
{
    plain_ = false;
    int n = (int)rows_.v.size();
    bool same = (int)was.keys.size() == n, moves = false;
    for (int i = 0; same && i < n; i++)
        same = was.keys[(size_t)i] == row_key(rows_.v[(size_t)i]);
    if (same && enter_at_ >= 0)
        return false;
    if (!same)
        take_scroll(was);
    std::vector<Step> enter;
    std::vector<int> fresh, off((size_t)n, 0);
    std::vector<Old> old((size_t)n);
    for (int i = 0; i < n; i++) {
        uint64_t k = row_key(rows_.v[(size_t)i]);
        auto w = std::find_if(was.rows.begin(), was.rows.end(), [k](const Drawn& d) { return row_key(d.row) == k; });
        if (w == was.rows.end()) {
            fresh.push_back(i);
            continue;
        }
        if (w->look.in < kOne)
            enter.push_back(w->step);
        old[(size_t)i] = {true, w->rest, w->lit(), w->stamp};
        off[(size_t)i] = w->top - list_.row_px(i);
        moves = moves || off[(size_t)i] != 0;
    }
    std::vector<Drawn> leave;
    int row = 0, col = 0, out = 0, run = ms_of(tok::motion_listChange);
    for (const Drawn& d : was.rows)
        if (!rows_.find(row_key(d.row), row, col)) {
            leave.push_back(d);
            leave.back().top -= list_.view_px();
            out = std::max(out, (int)(((int64_t)d.look.in * ms_of(tok::motion_pivotOut) + kOne - 1) / kOne));
        }
    bool slides = moves || was.thumb != thumb_of(list_);
    if (fresh.empty() && enter.empty() && leave.empty() && !slides) {
        end_change();
        return false;
    }
    int end = slides ? out + run : out;
    for (int i : fresh) {
        int y0 = list_.row_px(i), y1 = list_.row_px(i + 1), wait = 0;
        for (int r = 0; moves && r < n; r++) {
            int o = off[(size_t)r], gap = o < 0 ? list_.row_px(r) - y1 : y0 - list_.row_px(r + 1);
            while (o && gap >= 0 && std::abs(slid(o, wait)) > gap)
                wait++;
        }
        enter.push_back({row_key(rows_.v[(size_t)i]), out + wait, {0, tok::motion_listChangeShift}});
    }
    uint64_t focus = list_.focus_key();
    int in = 0;
    for (const Step& s : enter) {
        end = std::max(end, s.at + run);
        if (s.key == focus)
            in = std::max(0, s.at);
    }
    std::vector<Fade> fade;
    for (const Drawn& d : was.rows) {
        uint64_t k = row_key(d.row);
        fx from = k == focus ? d.mix : d.title;
        if (!rows_.find(k, row, col) || from == (k == focus ? list_.row_alpha(row, now, kOne, 0) : 0))
            continue;
        Fade::How how = k == focus ? Fade::Rise : k == was.focus ? Fade::Hold : Fade::Fall;
        int at = how == Fade::Hold ? in : 0;
        fade.push_back({how, k, from, now, at});
        end = std::max(end, at + ms_of(tok::motion_focusAlpha));
    }
    enter_ = std::move(enter);
    leave_ = std::move(leave);
    fade_ = std::move(fade);
    move_ = moves ? std::move(off) : std::vector<int>();
    old_ = std::move(old);
    start_view_ = was.view;
    start_dv_ = list_.view_px() - was.view;
    change_seq_++;
    landed_ = false;
    was_thumb_ = was.thumb;
    out_ = out;
    end_ = end;
    enter_at_ = now;
    return true;
}

int EqPane::change_ms(int64_t now) const
{
    return enter_at_ < 0 || enter_held_ ? 0 : (int)std::clamp<int64_t>(now - enter_at_, 0, end_);
}

const EqPane::Step* EqPane::step_of(int row) const
{
    if (enter_at_ < 0 || row < 0 || row >= (int)rows_.v.size())
        return nullptr;
    uint64_t k = row_key(rows_.v[(size_t)row]);
    auto s = std::find_if(enter_.begin(), enter_.end(), [k](const Step& w) { return w.key == k; });
    return s == enter_.end() ? nullptr : &*s;
}

EqPane::Look EqPane::look_of(int row, int64_t now) const
{
    const Step* s = step_of(row);
    if (!s)
        return {};
    fx p = change_ease(change_ms(now) - s->at);
    return {fx_lerp(s->from.in, kOne, p), fx_mul(s->from.x, kOne - p)};
}

EqPane::Look EqPane::left_of(const Drawn& d, int64_t now) const
{
    int64_t e = change_ms(now);
    return {(fx)std::max<int64_t>(0, d.look.in - e * kOne / ms_of(tok::motion_pivotOut)),
            d.look.x - (fx)(tok::motion_pivotPaneSpeed * e / 1000)};
}

int EqPane::drift(int row, int64_t now) const
{
    if (enter_at_ < 0 || row < 0 || row >= (int)move_.size())
        return 0;
    return slid(move_[(size_t)row], change_ms(now) - out_);
}

fx EqPane::mix_of(int row, int64_t now) const
{
    fx mix = list_.row_alpha(row, now, kOne, 0);
    if (enter_at_ < 0 || fade_.empty())
        return mix;
    uint64_t k = row_key(rows_.v[(size_t)row]);
    int e = change_ms(now), d = ms_of(tok::motion_focusAlpha);
    for (const Fade& f : fade_) {
        if (f.key != k)
            continue;
        fx by = rest_ && enter_held_ ? kOne : (fx)(std::clamp<int64_t>(now - f.since, 0, d) * kOne / d);
        fx up = std::min(kOne, f.from + by), down = (fx)((int64_t)std::clamp(e - f.at, 0, d) * kOne / d);
        mix = f.how == Fade::Rise   ? up
              : f.how == Fade::Drop ? std::min(mix, std::max(0, f.from - by))
              : f.how == Fade::Hold ? std::max(mix, up - down)
                                    : std::max(mix, f.from - by);
    }
    return mix;
}

Thumb EqPane::thumb(int64_t now) const
{
    Thumb t = thumb_of(list_);
    if (enter_at_ < 0)
        return t;
    int e = change_ms(now) - out_;
    if (!t.on() || !was_thumb_.on())
        return e > 0 ? t : was_thumb_;
    t.r.y0 += slid(was_thumb_.r.y0 - t.r.y0, e);
    t.r.y1 += slid(was_thumb_.r.y1 - t.r.y1, e);
    return t;
}

int EqPane::drawn_row(fx y, int64_t now) const
{
    int at = px(y);
    for (int i = 0; y < list_.bottom() && i < (int)rows_.v.size(); i++) {
        int off = drift(i, now);
        if (at >= list_.row_px(i) + off && at < list_.row_px(i + 1) + off && look_of(i, now).in > 0)
            return i;
    }
    return -1;
}

void EqPane::end_change()
{
    enter_at_ = -1;
    enter_.clear();
    leave_.clear();
    fade_.clear();
    move_.clear();
    old_.clear();
    start_dv_ = 0;
    landed_ = false;
}

void EqPane::land_change(int64_t now)
{
    if (!served_) {
        end_change();
        return;
    }
    fade_.clear();
    enter_at_ = now - end_;
    landed_ = true;
}

void EqPane::start_rows(int64_t now)
{
    if (enter_at_ < 0 || enter_held_ || landed_)
        return;
    late_rows(now - enter_at_);
}

void EqPane::late_rows(int64_t ms)
{
    if (enter_at_ < 0 || enter_held_ || landed_)
        return;
    enter_at_ += ms;
    for (Fade& f : fade_)
        f.since += ms;
}

void EqPane::rows_drop()
{
    served_ = false;
    dirty_ = true;
}

uint64_t EqPane::rows_sig() const
{
    uint64_t h = stamp_mix({(uint64_t)(int64_t)list_.focus_row(), (uint64_t)(int64_t)list_.view_px()});
    for (int i = 0; i < (int)rows_.v.size(); i++)
        h = stamp_mix({h, lift_stamp(i)});
    return h;
}

bool EqPane::row_glows(int row, int64_t now, int& dy) const
{
    if (row < 0 || row >= (int)rows_.v.size() || look_of(row, now).in < kOne)
        return false;
    dy = drift(row, now);
    return true;
}

int EqPane::old_y(int i) const
{
    return list_.row_px(i) - list_.view_px() + (move_.empty() ? 0 : move_[(size_t)i]) + start_dv_;
}

EqPane::RowShot::From EqPane::row_from(int i, Rect area, int64_t now, bool& bright) const
{
    const Old& o = old_[(size_t)i];
    int at = old_y(i) + start_view(), h = list_.row_px(i + 1) - list_.row_px(i);
    bool seen = o.had && at < area.y1 && at + h > area.y0;
    bool focus = i == list_.focus_row(), glows = !focus && (mix_of(i, now) > 0 || lit_.on(i, now));
    bool gone = list_.row_px(i + 1) <= area.y0 || list_.row_px(i) >= area.y1;
    if (seen && (gone || (o.stamp == lift_stamp(i) && (!(focus || glows) || o.bright())))) {
        bright = o.bright();
        return RowShot::From::Old;
    }
    bool in = list_.row_px(i) >= area.y0 && list_.row_px(i + 1) <= area.y1;
    bright = focus;
    if (!glows && (!o.had || (in && (focus || !o.lit))))
        return RowShot::From::New;
    bright = focus || glows || o.lit;
    return RowShot::From::Own;
}

void EqPane::row_shots(std::vector<RowShot>& out, Rect area, int64_t now) const
{
    out.clear();
    if (enter_at_ < 0 || old_.size() != rows_.v.size())
        return;
    int view = list_.view_px();
    auto put = [&](const ERow& r, RowShot s, fx mix, fx title, bool lit, Look look, bool edit) {
        if (look.in <= 0 || s.y >= area.y1 || s.y + s.h <= area.y0)
            return;
        Geo g;
        geo(r, 0, 0, edit, g);
        fx dim = dim_of(r, now), held = dim_end(r), pic = s.bright ? kOne : 0;
        auto part = [&](fx to, fx from) {
            return from <= 0 ? 0 : alpha256(std::min(kOne, fx_mul(fx_div(to, from), look.in)));
        };
        s.dx = fx_round(to_px(look.x));
        s.split = r.value.empty() ? kPortraitW : g.slot_x;
        s.ta = part(lit ? tok::alpha_full : title_alpha(title, dim), title_alpha(pic, held));
        s.va = edit ? part(kOne, kOne) : part(value_alpha(mix, dim), value_alpha(pic, held));
        out.push_back(s);
    };
    for (const Drawn& d : leave_) {
        RowShot s;
        s.y0 = d.top + start_dv_;
        s.y = d.top + view;
        s.h = d.h;
        s.bright = d.rest || d.lit();
        put(d.row, s, d.mix, d.title, false, left_of(d, now), false);
    }
    for (int i = 0; i < (int)rows_.v.size(); i++) {
        RowShot s;
        int top = list_.row_px(i);
        s.row = i;
        s.from = row_from(i, area, now, s.bright);
        s.h = list_.row_px(i + 1) - top;
        s.y = top + drift(i, now);
        s.y0 = s.from == RowShot::From::Old ? old_y(i) : s.from == RowShot::From::New ? top : top - start_view();
        fx mix = mix_of(i, now);
        put(rows_.v[(size_t)i], s, mix, mix, lit_.on(i, now), look_of(i, now),
            editing_ && i == list_.focus_row());
    }
}

void EqPane::row_olds(std::vector<Rect>& out, Rect area, int64_t now) const
{
    out.clear();
    if (enter_at_ < 0 || !rows_fit())
        return;
    auto put = [&](int y, int h) {
        if (y + start_view() < area.y1 && y + start_view() + h > area.y0)
            out.push_back(Rect{0, y, kPortraitW, y + h});
    };
    for (const Drawn& d : leave_)
        put(d.top + start_dv_, d.h);
    bool bright;
    for (int i = 0; i < (int)rows_.v.size(); i++)
        if (row_from(i, area, now, bright) == RowShot::From::Old)
            put(old_y(i), list_.row_px(i + 1) - list_.row_px(i));
}

void EqPane::row_news(std::vector<Rect>& out, Rect area, int64_t now) const
{
    out.clear();
    if (enter_at_ < 0 || !rows_fit())
        return;
    bool bright;
    for (int i = 0; i < (int)rows_.v.size(); i++)
        if (row_from(i, area, now, bright) == RowShot::From::New)
            if (Rect r = Rect{0, list_.row_px(i), kPortraitW, list_.row_px(i + 1)}.intersect(area); !r.empty())
                out.push_back(r);
}

uint64_t EqPane::row_fresh(std::vector<Rect>& out) const
{
    uint64_t h = 0;
    if (enter_at_ < 0 || !rows_fit())
        return h;
    for (int i = 0; i < (int)old_.size(); i++) {
        const Old& o = old_[(size_t)i];
        uint64_t s = lift_stamp(i);
        h = stamp_mix({h, s});
        if (o.had && o.stamp != s)
            out.push_back(Rect{0, old_y(i), kPortraitW, old_y(i) + list_.row_px(i + 1) - list_.row_px(i)});
    }
    return h;
}

void EqPane::start_bright(std::vector<Rect>& out) const
{
    out.clear();
    if (enter_at_ < 0 || !rows_fit())
        return;
    for (const Drawn& d : leave_)
        if (!d.rest && d.lit())
            out.push_back(Rect{0, d.top + start_dv_, kPortraitW, d.top + start_dv_ + d.h});
    for (int i = 0; i < (int)old_.size(); i++)
        if (const Old& o = old_[(size_t)i]; o.had && !o.rest && o.lit) {
            int y = old_y(i);
            out.push_back(Rect{0, y, kPortraitW, y + list_.row_px(i + 1) - list_.row_px(i)});
        }
}

bool EqPane::draw_start(Canvas& c) const
{
    Rect clip = c.clip();
    bool ok = true;
    auto put = [&](const ERow& r, int top, int h, bool bright, bool edit) {
        if (top >= clip.y1 || top + h <= clip.y0)
            return;
        Geo g;
        geo(r, top, 0, edit, g);
        fx dim = dim_end(r), mix = bright ? kOne : 0;
        ok = draw_text(c, r, g, top, title_alpha(mix, dim), edit ? kOne : value_alpha(mix, dim), edit) && ok;
    };
    int view = list_.view_px();
    for (const Drawn& d : leave_)
        put(d.row, d.top + start_dv_ + view, d.h, d.rest || d.lit(), false);
    for (int i = 0; i < (int)old_.size() && i < (int)rows_.v.size(); i++)
        if (const Old& o = old_[(size_t)i]; o.had)
            put(rows_.v[(size_t)i], old_y(i) + view, list_.row_px(i + 1) - list_.row_px(i), o.bright(),
                editing_ && i == list_.focus_row());
    return ok;
}

EqPane::Act EqPane::activate(int64_t now)
{
    const ERow& r = rows()[(size_t)list_.focus_row()];
    if (r.kind == ERow::AddBand || r.kind == ERow::RemoveBand) {
        bool add = r.kind == ERow::AddBand;
        if (!store_ || !resize(add, now))
            return Act::None;
        return add ? Act::BandAdded : Act::Changed;
    }
    if (r.kind == ERow::DeletePreset)
        return Act::Delete;
    if (r.kind == ERow::RenamePreset)
        return Act::Rename;
    if (r.kind == ERow::UpdatePreset)
        return Act::Update;
    if (r.kind == ERow::ResetCustom)
        return Act::Reset;
    if (r.kind == ERow::ExportPreset)
        return Act::Export;
    if (r.kind == ERow::SavePreset) {
        if (!store_ || !store_->save_preset(output_, now))
            return Act::None;
        enter_build(now, false, true);
        return Act::Changed;
    }
    if (r.kind == ERow::Import)
        return Act::Import;
    if (r.kind == ERow::Band)
        return Act::Band;
    if (other_stage(r)) {
        uint64_t key = row_key(r);
        output_ = r.kind == ERow::EarStage ? eq_correction_slot(output_ % kEqOutputs) : output_ % kEqOutputs;
        stage_at_ = now;
        stage_stood_ = -1;
        build(now, key);
        return Act::None;
    }
    if (r.kind == ERow::Mode || r.kind == ERow::Profile || r.kind == ERow::Preset || on_row(r))
        return Act::Pick;
    if (r.kind == ERow::Headroom || r.kind == ERow::Peak || r.kind == ERow::Output)
        return Act::None;
    begin_edit();
    return Act::None;
}

void EqPane::key_down(int64_t now)
{
    int r = list_.focus_row();
    if (r < 0)
        return;
    lit_.down(r, now);
    glow_.down(r, now);
    key_glow_ = true;
    press_dirty_ = true;
}

void EqPane::key_up()
{
    key_glow_ = false;
    lit_.up();
    press_dirty_ = glow_.off() || press_dirty_;
}

void EqPane::cancel_touch()
{
    drop_touch();
    list_.cancel();
    lit_.up();
    press_dirty_ = glow_.off() || press_dirty_;
    press_dirty_ = back_glow_.off() || press_dirty_;
    key_glow_ = false;
}

fx EqPane::dim_of(const ERow& r, int64_t now) const
{
    if (r.kind != ERow::EarStage && r.kind != ERow::UserStage)
        return 0;
    int d = ms_of(tok::motion_focusAlpha);
    fx t = stage_at_ < 0 || now - stage_at_ >= d ? kOne : (fx)(std::max<int64_t>(0, now - stage_at_) * kOne / d);
    return other_stage(r) ? t : kOne - t;
}

fx EqPane::row_dim(int i, int64_t now) const { return dim_of(rows_.v[(size_t)i], now); }

fx EqPane::dim_end(const ERow& r) const { return other_stage(r) ? kOne : 0; }

fx EqPane::row_dim_end(int i) const { return dim_end(rows_.v[(size_t)i]); }

bool EqPane::stage_row(int i) const
{
    ERow::Kind k = rows_.v[(size_t)i].kind;
    return k == ERow::EarStage || k == ERow::UserStage;
}

void EqPane::stage_stood(int64_t now) { stage_stood_ = now; }

void EqPane::stage_go(int64_t now)
{
    int64_t from = std::exchange(stage_stood_, -1);
    if (from >= 0 && stage_at_ >= 0)
        stage_at_ += now - from;
}

void EqPane::geo(const ERow& r, int top, int shift, bool edit, Geo& g) const
{
    const std::string& v = r.value;
    size_t n = 1 + (size_t)std::count(v.begin(), v.end(), '\n');
    g.h = settings_rows_h(fonts_, n);
    g.ts = role::pageRowTitle.style();
    int asc = fonts_.ascent(g.ts.px);
    g.base = top + (g.h - asc - fonts_.descent(g.ts.px)) / 2 + asc;
    g.x64 = to64(tok::hubEdge) + shift;
    g.vs = sz().settingsValue.style();
    if (edit)
        accent_bold(g.vs);
    g.right64 = to64(canvas_w() - tok::hubEdge) + shift;
    g.tl = {r.title};
    if (!v.empty() && v.find('\n') == std::string::npos &&
        ((g.x64 + fonts_.width64(g.ts, r.title.c_str())) >> 6) + px(tok::eqValueGap) >
            (g.right64 - fonts_.width64(g.vs, v.c_str())) >> 6) {
        g.tl = settings_title_lines(fonts_, role::pageRowTitle, r.title, {v});
        if (settings_under(g.tl))
            g.tl = settings_title_split(fonts_, role::pageRowTitle, r.title);
        int wide64 = fonts_.width64(g.ts, settings_wide_line(fonts_, role::pageRowTitle, g.tl).c_str());
        if (((g.x64 + wide64) >> 6) + px(tok::eqValueGap) > (g.right64 - fonts_.width64(g.vs, v.c_str())) >> 6)
            g.tl = {r.title};
    }
    g.gc = settings_title_at(fonts_, role::pageRowTitle, g.tl.size(), top, kPortraitW, g.h, g.tbase, g.tpitch);
    if (v.empty())
        return;
    const std::string& wide = settings_wide_line(fonts_, role::pageRowTitle, g.tl);
    g.slot_x = ((g.x64 + fonts_.width64(g.ts, wide.c_str())) >> 6) + px(tok::eqValueGap);
    int pitch = px(tok::saverAlbumPitch), vasc = fonts_.ascent(g.vs.px), span = (int)(n - 1) * pitch;
    size_t from = 0;
    for (int l = 0; l < Geo::kLines; l++) {
        size_t nl = from > v.size() ? std::string::npos : v.find('\n', from);
        g.lines[l] = from > v.size() ? std::string() : v.substr(from, nl - from);
        from = nl == std::string::npos ? v.size() + 1 : nl + 1;
        g.bases[l] = n < 2 ? g.base : top + (g.h - vasc - span - fonts_.descent(g.vs.px)) / 2 + vasc + l * pitch;
    }
}

bool EqPane::draw_row(Canvas& c, int i, int top, int64_t now, bool focused)
{
    if (rest_ && i == hide_whole_)
        return true;
    const ERow& r = rest_row(i);
    bool end = pose_ == Pose::End;
    Look look = end ? Look{} : look_of(i, now);
    fx mix = end ? list_.row_alpha(i, now, kOne, 0) : mix_of(i, now),
       dim = !rest_ ? dim_of(r, now) : i == step_row_ && step_full_ ? 0 : dim_end(r);
    bool lit = rest_ ? i == step_row_ && step_lit_ : lift_ ? lit_.up_on(i, now) : lit_.on(i, now);
    fx ta = lit ? tok::alpha_full : title_alpha(mix, dim);
    bool edit = editing_ && focused;
    Geo g;
    geo(r, top, to64(look.x), edit, g);
    Rect gc = g.gc;
    bool ok = true;
    bool bare = rest_ || lift_;
    if (!bare && glow_.key() == i && !lit && !glow_.live(now))
        glow_.clear();
    if (!bare && key_glow_ && glow_.key() == i && look.in < kOne)
        glow_.down(i, now);
    if (!bare && back_glow_.key() == i && !back_glow_.live(now))
        back_glow_.clear();
    if (PressGlow* p = bare || look.in < kOne     ? nullptr
                       : glow_.key() == i      ? &glow_
                       : back_glow_.key() == i ? &back_glow_
                                               : nullptr) {
        std::vector<GlowText> gt;
        settings_glow_text(fonts_, role::pageRowTitle, g.tl, top, kPortraitW, g.h, g.x64, gt, gc);
        PageInk ink(c, InkRole::Plane, kPgTitle, top);
        ok = p->draw(c, fonts_, gt, gt.size(), gc, {}, now);
    }
    fx va = edit ? kOne : value_alpha(mix, dim);
    return draw_text(c, r, g, top, fx_mul(ta, look.in), fx_mul(va, look.in), edit) && ok;
}

bool EqPane::draw_text(Canvas& c, const ERow& r, const Geo& g, int top, fx ta, fx va, bool edit) const
{
    bool ok = true;
    PageInk title(c, InkRole::Plane, kPgTitle, top);
    for (size_t l = 0; l < g.tl.size(); l++)
        ok = fonts_.draw(c, g.ts, g.tl[l].c_str(), g.x64, g.tbase + (int)l * g.tpitch, kWhite, alpha256(ta)) && ok;
    if (r.value.empty())
        return ok;
    PageInk value(c, InkRole::Sub, kPgTrail, top);
    Rect keep = c.clip();
    c.set_clip(Rect{g.slot_x, top, kPortraitW, top + g.h}.intersect(keep));
    for (int l = 0; l < Geo::kLines && !c.clip().empty(); l++)
        if (!g.lines[l].empty())
            ok = fonts_.draw(c, g.vs, g.lines[l].c_str(), g.right64 - fonts_.width64(g.vs, g.lines[l].c_str()),
                             g.bases[l], edit ? accent(ui_scheme()) : kWhite, alpha256(va)) &&
                 ok;
    c.set_clip(keep);
    return ok;
}

bool EqPane::draw_leave(Canvas& c, const Drawn& d, int64_t now) const
{
    int top = d.top + list_.view_px();
    Rect clip = c.clip();
    Look look = left_of(d, now);
    if (look.in == 0 || top >= clip.y1 || top + d.h <= clip.y0)
        return true;
    Geo g;
    geo(d.row, top, to64(look.x), false, g);
    fx dim = dim_of(d.row, now);
    return draw_text(c, d.row, g, top, fx_mul(title_alpha(d.title, dim), look.in),
                     fx_mul(value_alpha(d.mix, dim), look.in), false);
}

void EqPane::row_parts(int i, int top, SettingsParts& p, const LineBox& box) const
{
    const ERow& r = rows_.v[(size_t)i];
    Geo g;
    geo(r, top, 0, false, g);
    p = SettingsParts{};
    p.band = Rect{0, top, kPortraitW, list_.row_px(i + 1)};
    settings_glow_text(fonts_, role::pageRowTitle, g.tl, top, kPortraitW, g.h, g.x64, p.glow, p.glow_clip);
    p.title = settings_text_box(fonts_, p.glow, p.glow_clip, box);
    if (r.value.empty())
        return;
    std::vector<GlowText> vt;
    for (int l = 0; l < Geo::kLines; l++)
        if (!g.lines[l].empty())
            vt.push_back({g.vs, g.lines[l], g.right64 - fonts_.width64(g.vs, g.lines[l].c_str()), g.bases[l]});
    p.value = settings_text_box(fonts_, vt, Rect{g.slot_x, top, kPortraitW, top + g.h}, box);
}

uint64_t EqPane::row_stamp(int i) const
{
    const ERow& r = rows_.v[(size_t)i];
    return stamp_mix({hash64(r.title), hash64(r.value), (uint64_t)r.kind, (uint64_t)other_stage(r)});
}

uint64_t EqPane::lift_stamp(int i) const
{
    return stamp_mix({stamps_[(size_t)i], (uint64_t)(editing_ && i == list_.focus_row())});
}

Rect EqPane::body() const { return Rect{0, px(tok::page_contentTop), kPortraitW, px(content_bottom())}; }

void EqPane::touch_rows(HeldRows& out, int64_t now) const
{
    int pad = std::max(glow_.reach(), back_glow_.reach());
    for (int r : {list_.focus_row(), list_.focus_moving(now) ? list_.prev_row() : -1, list_.pressed_row(),
                  glow_.key(), back_glow_.key(), lit_.on(lit_.row, now) ? lit_.row : -1})
        held_add(out, list_.row_rect(r, pad));
}

void EqPane::mark(int64_t now)
{
    lit_drawn_ = lit_.on(lit_.row, now);
    stage_drawn_ = stage_at_ >= 0 && now - stage_at_ < ms_of(tok::motion_focusAlpha);
    rows_drawn_.clear();
    touch_rows(rows_drawn_, now);
    row_dirt_.clear();
}

void EqPane::rows_rest(int64_t now)
{
    press_dirty_ = false;
    if (glow_.key() >= 0 && !lit_.on(glow_.key(), now) && !glow_.live(now))
        glow_.clear();
    if (back_glow_.key() >= 0 && !back_glow_.live(now))
        back_glow_.clear();
    glow_.mark_end(now);
    back_glow_.mark_end(now);
    lit_drawn_ = lit_.on(lit_.row, now);
    rows_drawn_.clear();
    touch_rows(rows_drawn_, now);
}

void EqPane::press_rows(int64_t now, HeldRows& out) const
{
    HeldRows drawn;
    touch_rows(drawn, now);
    held_owe(rows_drawn_, drawn, body(), out);
}

void EqPane::timed_rows(HeldRows& out, int64_t now) const
{
    list_.timed_rows(out, now);
    for (const PressGlow* g : {&glow_, &back_glow_})
        if (g->live(now))
            held_add(out, list_.row_rect(g->key(), g->reach()));
    if (lit_.on(lit_.row, now))
        held_add(out, list_.row_rect(lit_.row, 0));
}

bool EqPane::draw_content(Canvas& c, int64_t now, bool hide_focus)
{
    (void)hide_focus;
    if (!rest_ && !served_ && enter_at_ >= 0 && !enter_held_ && change_ms(now) >= end_)
        end_change();
    int n = list_.model()->count();
    if (n == 0)
        return true;
    bool ok = true;
    list_.settle_view();
    if (pose_ == Pose::Start && enter_at_ >= 0)
        return draw_start(c);
    bool end = pose_ == Pose::End;
    for (const Drawn& d : leave_)
        ok = (end || draw_leave(c, d, now)) && ok;
    bool moving = enter_at_ >= 0 && !move_.empty() && !end;
    Rect clip = c.clip();
    for (int r = moving ? 0 : list_.first_visible(); r <= (moving ? n - 1 : list_.last_visible()); r++) {
        if (r >= list_.first_visible() && r <= list_.last_visible())
            list_.slot(r);
        int off = end ? 0 : drift(r, now), top = list_.row_px(r) + off;
        if (moving && (top >= clip.y1 || list_.row_px(r + 1) + off <= clip.y0))
            continue;
        if (!draw_row(c, r, top, now, r == list_.focus_row()))
            ok = false;
    }
    return ok;
}

bool EqPane::animating(int64_t now, int64_t drawn_at) const
{
    return dirty_ || press_dirty_ || parts_owed() || (enter_held_ && enter_ready_) || in_motion(now, drawn_at);
}

bool EqPane::staging(int64_t at) const { return stage_at_ >= 0 && at - stage_at_ < ms_of(tok::motion_focusAlpha); }

bool EqPane::rest_busy(int64_t now, int64_t drawn_at) const
{
    (void)now;
    return list_.moving() || (enter_at_ >= 0 && !enter_held_ && !served_) || staging(drawn_at);
}

bool EqPane::stage_fading(int64_t now) const
{
    return stage_at_ >= 0 && now - stage_at_ < ms_of(tok::motion_focusAlpha);
}

bool EqPane::in_motion(int64_t now, int64_t drawn_at) const
{
    return list_.animating(now) || list_.animating(drawn_at) || list_.dragging() || (enter_at_ >= 0 && !enter_held_) ||
           staging(drawn_at) || glow_.moving(now) ||
           back_glow_.moving(now);
}

bool EqPane::held(int64_t now, int64_t drawn_at, HeldRows& out) const
{
    if (dirty_ || press_dirty_ || parts_owed() || list_.moving() || list_.pressed() || list_.press_stale(now) ||
        list_.press_stale(drawn_at) || (enter_at_ >= 0 && !enter_held_) || staging(drawn_at))
        return false;
    list_.held_rows(out, now);
    for (const PressGlow* g : {&glow_, &back_glow_}) {
        Rect r = g->live(now) ? list_.row_rect(g->key(), g->reach()) : Rect{};
        if (!r.empty())
            out.push_back(r);
    }
    Rect lit = lit_.row >= 0 && lit_.until > now ? list_.row_rect(lit_.row, 0) : Rect{};
    if (!lit.empty())
        out.push_back(lit);
    return true;
}

void EqPane::land_rows()
{
    if (!enter_held_)
        end_change();
}

void EqPane::run_rows(int64_t now)
{
    if (!enter_held_ || !enter_ready_)
        return;
    start_view_ = start_view();
    enter_held_ = enter_ready_ = false;
    if (enter_at_ < 0)
        return;
    enter_at_ = now;
    dirty_ = true;
}

EqPane::Act EqPane::event(const Event& e, int64_t now)
{
    dirty_ = dirty_ || stage_drawn_;
    stage_at_ = -1;
    switch (e.kind) {
    case Ev::KnobCw:
    case Ev::KnobCcw: {
        uint64_t off = list_.focus_key();
        fx mix = fade_.empty() ? 0 : mix_of(list_.focus_row(), now);
        if (list_.move(e.kind == Ev::KnobCw ? 1 : -1, now))
            for (Fade& f : fade_) {
                f.at = std::min(f.at, change_ms(now));
                if (f.how == Fade::Rise && f.key == off) {
                    f = {Fade::Drop, off, mix, now, f.at};
                    end_ = std::max(end_, change_ms(now) + ms_of(tok::motion_focusAlpha));
                } else if (f.how == Fade::Drop && f.key == list_.focus_key()) {
                    f = {Fade::Fall, f.key, 0, now, f.at};
                }
            }
        if (key_glow_ && glow_.key() >= 0 && glow_.key() != list_.focus_row()) {
            std::swap(glow_, back_glow_);
            back_glow_.fade(now);
            glow_.down(list_.focus_row(), now);
            lit_.down(list_.focus_row(), now);
            press_dirty_ = true;
        }
        return Act::None;
    }
    case Ev::KnobSelect:
        return activate(now);
    case Ev::TouchDown: {
        int row = ListView::kByPlace;
        bool mid = enter_at_ >= 0;
        if (mid) {
            row = drawn_row(e.y, now);
            start_view_ = start_view();
            enter_held_ = enter_ready_ = false;
            land_change(now);
            dirty_ = true;
        }
        touch_down_ = true;
        touch_x_ = e.x;
        touch_y_ = e.y;
        touch_list_ = e.y >= tok::page_contentTop;
        lit_.up();
        press_dirty_ = glow_.off() || press_dirty_;
        if (touch_list_) {
            list_.press(e.x, e.y, e.ms, now, row);
            if (list_.pressed_row() >= 0) {
                if (mid) {
                    list_.ensure_visible(now);
                    list_.scroll().land();
                }
                lit_.down(list_.pressed_row(), list_.focus_end());
                glow_.down(list_.pressed_row(), now);
            }
        }
        return Act::None;
    }
    case Ev::TouchMove:
        if (!touch_tap(touch_x_, touch_y_, e.x, e.y)) {
            lit_.up();
            press_dirty_ = glow_.off() || press_dirty_;
        }
        if (touch_list_)
            list_.move_touch(e.x, e.y, e.ms, now);
        return Act::None;
    case Ev::TouchUp: {
        if (!touch_down_)
            return Act::None;
        touch_down_ = false;
        lit_.up();
        if (touch_tap(touch_x_, touch_y_, e.x, e.y))
            glow_.idle_up(now);
        else
            press_dirty_ = glow_.off() || press_dirty_;
        if (touch_list_) {
            touch_list_ = false;
            int row = -1, col = 0;
            if (!list_.release(e.x, e.y, e.ms, now, row, col) || row < 0)
                return Act::None;
            Act a = activate(now);
            if (a == Act::Changed || a == Act::BandAdded || a == Act::Export)
                dirty_ = glow_.off() || dirty_;
            return a;
        }
        return touch_tap(touch_x_, touch_y_, e.x, e.y) ? Act::Tap : Act::None;
    }
    default:
        return Act::None;
    }
}

}
