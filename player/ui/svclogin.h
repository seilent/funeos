#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "detail.h"
#include "qr.h"
#include "svcmodel.h"
#include "svcpage.h"

namespace fd {

enum class SvcLoginShown : uint8_t { Starting, Pending, Expired, Done, Failed, Cancelled };

constexpr int kSvcLoginMinutesFrom = 600;

SvcLoginShown svc_login_shown(const SvcLogin& l, int64_t now);
int svc_login_left(const SvcLogin& l, int64_t now);
std::string svc_login_count(const SvcLogin& l, int64_t now, bool minutes = false);
std::string svc_login_hint(const SvcLogin& l, const std::string& name, int64_t now, bool phone = false,
                           bool online = true);
std::string svc_login_address(const std::string& uri);

class SvcLoginPage : public DetailPage {
public:
    static constexpr bool kRestFrame = true;
    const Chrome& chrome() const { return chrome_; }
    SvcLoginPage(Fonts& f, TileCache& t, GlyphCache& g) : DetailPage(f, t, g) {}
    bool header_hit(fx x, fx y) const { return chrome_.header_hit(x, y); }
    void start();
    void set_send(SvcSend* s) { send_ = s; }
    void set_phone_ok(bool on) { phone_ok_ = on; }
    void open(const SvcView& v, int64_t now, bool phone = false, bool start = true);
    void ask_login();
    void set_login(const SvcLogin& l, bool online, int64_t now);
    void leave();
    Act press(int64_t now) { return act(now); }
    const std::string& name() const { return name_; }
    std::string count(int64_t now) const { return svc_login_count(login_, now, minutes_); }
    const std::string& id() const { return id_; }
    bool phone() const { return phone_; }
    const SvcLogin& login() const { return login_; }
    SvcLoginShown shown(int64_t now) const { return svc_login_shown(login_, now); }
    std::string hint(int64_t now) const;
    void set_hints(const std::string& pending, const std::string& done);
    bool done_hint() const { return own_done_; }
    void set_minutes(bool on)
    {
        if (on != minutes_)
            text_changed();
        minutes_ = on;
    }
    Rect secret_rect() const;
    const QrGrid& qr() const { return qr_; }
    Rect qr_box() const;
    int64_t wake_at(int64_t now) const;
    bool code_fits() const { return code_fits_; }
    const std::vector<std::string>& code_lines() const { return code_lines_; }
    bool qr_shown() const;
    static constexpr int kQrFloorPx = 2;
    static constexpr size_t kCodeLines = 2;
    void set_library(std::shared_ptr<const Snapshot> s, int64_t now) override;
    void render(Canvas& c, int64_t now, bool bare, bool hide_focus, bool covered = false) override;
    Act event(const Event& e, int64_t now) override;
    bool selection(std::vector<uint32_t>& tracks, uint32_t& start) const override;
    ListView& pane() override { return list_; }
    const ListView& pane() const override { return list_; }
    bool page_moving(int64_t now) const override { return chrome_.moving(now); }
    void tick(int64_t now);
    bool idle(int64_t now) const override { return DetailPage::idle(now) && !chrome_.moving(now); }
    DrawMark draw_mark() const
    {
        DrawMark m = DetailPage::draw_mark();
        m.left = drawn_left_;
        m.shown = (int)drawn_shown_;
        return m;
    }
    void set_draw_mark(const DrawMark& m)
    {
        DetailPage::set_draw_mark(m);
        drawn_left_ = m.left;
        drawn_shown_ = (SvcLoginShown)m.shown;
    }
    int seconds_left(int64_t now) const;

protected:
    void draw_content(Canvas& c, int64_t now, bool hide_focus, bool covered) override;
    Rect content_rect() const override;

private:
    struct HintLines {
        std::string text;
        Case tcase;
        std::vector<std::string> lines;
    };

    Act act(int64_t now);
    int count_left(int64_t now) const;
    TextStyle hint_style(int64_t now) const;
    std::vector<std::string> hint_lines(const std::string& hint, const TextStyle& st) const;
    fx url_base(size_t hints) const;
    int code_pitch() const;

    SvcSend* send_ = nullptr;
    std::string id_, name_, header_, qr_for_, pending_hint_, done_hint_;
    Chrome chrome_;
    SvcLogin login_;
    QrGrid qr_;
    bool code_fits_ = true, phone_ = false, phone_ok_ = true, online_ = true, minutes_ = false, own_done_ = false;
    std::vector<std::string> code_lines_;
    mutable std::vector<HintLines> hints_;
    mutable int hints_px_ = -1, hints_w_ = -1;
    int drawn_left_ = -1;
    SvcLoginShown drawn_shown_ = SvcLoginShown::Starting;
    SvcRows empty_;
    ListView list_;
};

}
