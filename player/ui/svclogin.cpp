#include "svclogin.h"

#include <algorithm>

#include "../core/gesture.h"
#include "accent.h"
#include "pairpage.h"
#include "size.h"

namespace fd {

namespace {

int to64(fx u) { return (to_px(u) + 512) >> 10; }
const char* kPendingHint = "scan the code or open the address on your phone";
const char* kPhoneHint = "finish signing in on your phone";
constexpr size_t kHintsKept = 4;

std::string ascii_lower(const std::string& s)
{
    std::string out = s;
    for (char& c : out)
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
    return out;
}

TextStyle mixed(const Role& r)
{
    TextStyle st = r.style();
    st.tcase = Case::Mixed;
    return st;
}

}

SvcLoginShown svc_login_shown(const SvcLogin& l, int64_t now)
{
    switch (l.status) {
    case SvcLoginStatus::None:
    case SvcLoginStatus::Starting:
        return SvcLoginShown::Starting;
    case SvcLoginStatus::Pending:
        return now >= l.expires_at ? SvcLoginShown::Expired : SvcLoginShown::Pending;
    case SvcLoginStatus::Done:
        return SvcLoginShown::Done;
    case SvcLoginStatus::Failed:
        return l.reason == "expired"     ? SvcLoginShown::Expired
               : l.reason == "signed in" ? SvcLoginShown::Done
                                         : SvcLoginShown::Failed;
    case SvcLoginStatus::SignedOut:
        return SvcLoginShown::Failed;
    case SvcLoginStatus::Cancelled:
        return SvcLoginShown::Cancelled;
    }
    return SvcLoginShown::Starting;
}

int svc_login_left(const SvcLogin& l, int64_t now)
{
    if (svc_login_shown(l, now) != SvcLoginShown::Pending)
        return 0;
    return (int)((l.expires_at - now + 999) / 1000);
}

std::string svc_login_count(const SvcLogin& l, int64_t now, bool minutes)
{
    int left = svc_login_left(l, now);
    switch (svc_login_shown(l, now)) {
    case SvcLoginShown::Starting:
        return "starting";
    case SvcLoginShown::Pending:
        if (minutes && left >= kSvcLoginMinutesFrom)
            return "signing in " + std::to_string(left / 60) + " min";
        return "signing in " + std::to_string(left);
    case SvcLoginShown::Expired:
        return "expired";
    case SvcLoginShown::Done:
        return "signed in";
    case SvcLoginShown::Failed:
        return "failed";
    case SvcLoginShown::Cancelled:
        return "cancelled";
    }
    return "";
}

std::string svc_login_hint(const SvcLogin& l, const std::string& name, int64_t now, bool phone, bool online)
{
    switch (svc_login_shown(l, now)) {
    case SvcLoginShown::Starting:
        return phone ? "opening the sign in on your phone" : "getting a sign in code";
    case SvcLoginShown::Pending:
        return phone ? kPhoneHint : kPendingHint;
    case SvcLoginShown::Expired:
        return phone ? "the sign in expired, tap to try again" : "the code expired, tap to get a new one";
    case SvcLoginShown::Done:
        return "tap to open " + ascii_lower(name);
    case SvcLoginShown::Failed:
        if (l.reason == "no network" || (l.reason == "timeout" && !online))
            return "no network, tap to try again";
        if (l.reason == "retry later" || l.reason == "busy" || l.reason == "memory")
            return "busy, tap to try again";
        if (l.reason == "keys refused")
            return "keys refused, tap to try again";
        return "sign in failed, tap to try again";
    case SvcLoginShown::Cancelled:
        return phone ? "tap to try again" : "tap to get a new code";
    }
    return "";
}

std::string svc_login_address(const std::string& uri)
{
    const std::string scheme = "https://";
    return uri.compare(0, scheme.size(), scheme) == 0 ? uri.substr(scheme.size()) : uri;
}

void SvcLoginPage::start() { list_.attach(&empty_, sz().rowHeight, tok::page_contentTop, content_bottom()); }

std::string SvcLoginPage::hint(int64_t now) const
{
    SvcLoginShown st = shown(now);
    if (st == SvcLoginShown::Pending && !phone_ && !pending_hint_.empty())
        return pending_hint_;
    if (st == SvcLoginShown::Done && own_done_)
        return done_hint_;
    return svc_login_hint(login_, name_, now, phone_, online_);
}

void SvcLoginPage::set_hints(const std::string& pending, const std::string& done)
{
    if (own_done_ && pending == pending_hint_ && done == done_hint_)
        return;
    pending_hint_ = pending;
    done_hint_ = done;
    own_done_ = true;
    text_changed();
}

int SvcLoginPage::count_left(int64_t now) const
{
    int left = svc_login_left(login_, now);
    return minutes_ && left >= kSvcLoginMinutesFrom ? left / 60 : left;
}

int SvcLoginPage::seconds_left(int64_t now) const
{
    int left = svc_login_left(login_, now);
    return minutes_ && left >= kSvcLoginMinutesFrom ? left - left % 60 : left;
}

TextStyle SvcLoginPage::hint_style(int64_t now) const
{
    return shown(now) == SvcLoginShown::Done && own_done_ ? mixed(role::listCount) : role::listCount.style();
}

Rect SvcLoginPage::secret_rect() const
{
    if (phone_)
        return {};
    Rect b = qr_box();
    int top = login_.code.empty() && b.y1 > b.y0 ? b.y0 : px(tok::page_contentTop);
    return {0, top, kPortraitW, px(content_bottom())};
}

void SvcLoginPage::open(const SvcView& v, int64_t now, bool phone, bool start)
{
    pending_hint_.clear();
    done_hint_.clear();
    own_done_ = minutes_ = false;
    id_ = v.id;
    phone_ = phone;
    name_ = v.name.empty() ? v.id : v.name;
    header_ = name_;
    chrome_.measure(fonts_, header_.c_str(), {});
    login_ = SvcLogin();
    login_.status = SvcLoginStatus::Starting;
    qr_ = QrGrid();
    qr_for_.clear();
    touch_down_ = false;
    if (start)
        ask_login();
    set_login(login_, v.online, now);
    text_changed();
}

void SvcLoginPage::ask_login()
{
    if (send_ && phone_)
        send_->login_phone(id_);
    else if (send_)
        send_->login_start(id_);
}

void SvcLoginPage::set_login(const SvcLogin& l, bool online, int64_t now)
{
    (void)now;
    if (l.status == SvcLoginStatus::None)
        return;
    if (l != login_)
        text_changed();
    if (l.status == SvcLoginStatus::Failed && login_.status != SvcLoginStatus::Failed)
        online_ = online;
    login_ = l;
    if (login_.uri != qr_for_) {
        qr_for_ = login_.uri;
        if (qr_for_.empty() || !qr_encode(qr_for_, qr_))
            qr_ = QrGrid();
    }
    int limit = to64(canvas_w() - 2 * tok::hubEdge);
    code_fits_ = fonts_.width64(mixed(role::npArtist), login_.code.c_str()) <= limit;
    code_lines_ = code_fits_ ? std::vector<std::string>{login_.code}
                             : wrap_lines(fonts_, mixed(role::listPrimary), login_.code, limit, kCodeLines);
}

int SvcLoginPage::code_pitch() const
{
    int p = role::listPrimary.style().px;
    return code_fits_ ? 0 : fonts_.ascent(p) + fonts_.descent(p);
}

bool SvcLoginPage::qr_shown() const
{
    Rect b = qr_box();
    return qr_.size > 0 && qr_module_px(qr_, b.x1 - b.x0) >= kQrFloorPx;
}

void SvcLoginPage::leave()
{
    bool open = login_.status == SvcLoginStatus::Starting || login_.status == SvcLoginStatus::Pending;
    qr_ = QrGrid();
    qr_for_.clear();
    login_.uri.clear();
    login_.code.clear();
    login_.authorize.clear();
    code_lines_.clear();
    if (id_.empty() || !open)
        return;
    if (send_)
        send_->login_cancel(id_);
    login_ = SvcLogin();
    login_.status = SvcLoginStatus::Cancelled;
    text_changed();
}

void SvcLoginPage::tick(int64_t now)
{
    if (id_.empty())
        return;
    if (shown(now) != drawn_shown_ || count_left(now) != drawn_left_)
        dirty_ = true;
}

int64_t SvcLoginPage::wake_at(int64_t now) const
{
    if (shown(now) != SvcLoginShown::Pending)
        return -1;
    int64_t left = login_.expires_at - now;
    return now + (left % 1000 == 0 ? 1000 : left % 1000);
}

void SvcLoginPage::set_library(std::shared_ptr<const Snapshot> s, int64_t now)
{
    (void)now;
    snap_ = std::move(s);
}

bool SvcLoginPage::selection(std::vector<uint32_t>& tracks, uint32_t& start) const
{
    tracks.clear();
    start = 0;
    return false;
}

Rect SvcLoginPage::content_rect() const { return {0, px(tok::page_contentTop), kPortraitW, px(content_bottom())}; }

std::vector<std::string> SvcLoginPage::hint_lines(const std::string& h, const TextStyle& st) const
{
    int w = to64(canvas_w() - 2 * tok::hubEdge);
    if (st.px != hints_px_ || w != hints_w_) {
        hints_.clear();
        hints_px_ = st.px;
        hints_w_ = w;
    }
    for (const HintLines& e : hints_)
        if (e.tcase == st.tcase && e.text == h)
            return e.lines;
    bool whole = true;
    std::vector<std::string> lines = pair_hint_lines(fonts_, st, h, &whole);
    if (!whole)
        return lines;
    if (hints_.size() >= kHintsKept)
        hints_.clear();
    hints_.push_back({h, st.tcase, lines});
    return lines;
}

fx SvcLoginPage::url_base(size_t hints) const
{
    return content_bottom() - tok::qpHintDrop - (fx)hints * tok::qpHintPitch;
}

Rect SvcLoginPage::qr_box() const
{
    int lines = std::max<int>(1, (int)code_lines_.size());
    int top = px(kPairNameBase + tok::qpHintDrop) + (lines - 1) * code_pitch();
    size_t hints = hint_lines(pending_hint_.empty() ? kPendingHint : pending_hint_, role::listCount.style()).size();
    int bottom = px(url_base(hints) - tok::qpHintDrop);
    int side = std::min(px(canvas_w() - 2 * tok::hubEdge), bottom - top);
    if (side <= 0)
        return {};
    int x0 = px(canvas_w() / 2) - side / 2;
    return {x0, top, x0 + side, top + side};
}

void SvcLoginPage::draw_content(Canvas& c, int64_t now, bool hide_focus, bool)
{
    (void)hide_focus;
    Rect clip{px(tok::hubEdge), px(tok::page_contentTop), px(canvas_w() - tok::hubEdge), px(content_bottom())};
    auto text = [&](const TextStyle& st, const std::string& s, int x64, int base, int a) {
        Rect keep = c.clip();
        c.set_clip(clip.intersect(keep));
        bool ok = c.clip().empty() || fonts_.draw(c, st, s.c_str(), x64, base, kWhite, a);
        c.set_clip(keep);
        if (!ok)
            retry_ = true;
    };
    TextStyle hs = hint_style(now);
    int center64 = to64(canvas_w() / 2), limit = to64(canvas_w() - 2 * tok::hubEdge);
    std::vector<std::string> hints = hint_lines(hint(now), hs);
    fx first = url_base(hints.size()) + tok::qpHintPitch;
    PageInk lines(c, InkRole::Sub, kPgStatus);
    for (size_t i = 0; i < hints.size(); i++) {
        int w = fonts_.width64(hs, hints[i].c_str());
        text(hs, hints[i], std::max(to64(tok::hubEdge), center64 - w / 2), px(first + (fx)i * tok::qpHintPitch),
             alpha256(role::listCount.alpha));
    }
    if (shown(now) != SvcLoginShown::Pending || phone_)
        return;
    PageInk code(c, InkRole::Plane, kPgTitle);
    const Role& cr = code_fits_ ? role::npArtist : role::listPrimary;
    for (size_t i = 0; i < code_lines_.size(); i++)
        text(mixed(cr), code_lines_[i], to64(tok::hubEdge), px(kPairNameBase) + (int)i * code_pitch(), alpha256(cr.alpha));
    if (qr_shown())
        qr_draw(c, qr_, qr_box(), palette(ui_scheme()).bg, kWhite);
    PageInk address(c, InkRole::Sub, kPgSub);
    TextStyle us = mixed(role::listCount);
    std::string a = svc_login_address(login_.uri);
    if (fonts_.width64(us, a.c_str()) > limit) {
        size_t slash = a.find('/');
        a = slash == std::string::npos ? std::string() : a.substr(0, slash);
    }
    if (!a.empty() && fonts_.width64(us, a.c_str()) <= limit) {
        int w = fonts_.width64(us, a.c_str());
        text(us, a, center64 - w / 2, px(url_base(hints.size())), alpha256(role::listCount.alpha));
    }
}

void SvcLoginPage::render(Canvas& c, int64_t now, bool bare, bool hide_focus, bool covered)
{
    retry_ = false;
    c.set_clip(kScreen);
    page_ground(c, kScreen, ui_scheme());
    if (!bare && !chrome_.draw(c, fonts_, now))
        retry_ = true;
    std::string count = svc_login_count(login_, now, minutes_);
    PageInk ink(c, InkRole::Sub, kPgNumber);
    if (!fonts_.draw(c, role::listCount.style(), count.c_str(), to64(tok::hubEdge), px(tok::page_countBaseline), kWhite,
                     alpha256(role::listCount.alpha)))
        retry_ = true;
    c.set_clip(content_rect());
    draw_content(c, now, hide_focus, covered);
    c.set_clip(kScreen);
    drawn_left_ = count_left(now);
    drawn_shown_ = shown(now);
    drawn_at_ = now;
    dirty_ = retry_ || chrome_.repaints(now);
}

DetailPage::Act SvcLoginPage::act(int64_t now)
{
    SvcLoginShown st = shown(now);
    if (st == SvcLoginShown::Done)
        return own_done_ ? Act::None : Act::Open;
    if (st != SvcLoginShown::Expired && st != SvcLoginShown::Failed && st != SvcLoginShown::Cancelled)
        return Act::None;
    if (phone_ && !phone_ok_) {
        phone_ = false;
        text_changed();
    }
    if (send_ && phone_)
        send_->login_phone(id_);
    else if (send_)
        send_->login_start(id_);
    SvcLogin l;
    l.status = SvcLoginStatus::Starting;
    set_login(l, online_, now);
    return Act::None;
}

DetailPage::Act SvcLoginPage::event(const Event& e, int64_t now)
{
    switch (e.kind) {
    case Ev::KnobSelect:
        return act(now);
    case Ev::TouchDown:
        touch_down_ = true;
        touch_x_ = e.x;
        touch_y_ = e.y;
        return Act::None;
    case Ev::TouchUp:
        if (!touch_down_)
            return Act::None;
        touch_down_ = false;
        if (!touch_tap(touch_x_, touch_y_, e.x, e.y))
            return Act::None;
        if (chrome_.header_hit(touch_x_, touch_y_))
            return Act::Back;
        return touch_y_ >= tok::page_contentTop ? act(now) : Act::None;
    default:
        return Act::None;
    }
}

}
