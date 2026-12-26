#include <sys/stat.h>

#include "../board/board.h"
#include "../lib/art.h"
#include "../lib/bootlogo.h"
#include "app.h"
#include "switchwords.h"

namespace fd {

namespace {

constexpr bool kPictureList = board::kBootLogo || board::kStyleListed;

}

void App::boot_post(BootJob::Kind k, const std::string& path)
{
    if (!(k == BootJob::List ? kPictureList : board::kBootLogo) || !bd_src_)
        return;
    BootJob j;
    j.kind = k;
    j.path = path;
    j.w = board::kScreenW;
    j.h = board::kScreenH;
    if (k == BootJob::List)
        boot_listing_ = true;
    if (k == BootJob::Convert)
        boot_converting_ = true;
    bd_src_->boot_logo(std::move(j));
}

void App::apply_boot_logo(int was, int word)
{
    if (was == word)
        return;
    if (word == kBootFune)
        boot_post(BootJob::Clear);
    if (own_write_ && persist_ && prefs_ && prefs_->flush())
        persist_->call(own_write_);
}

bool App::own_logo_there() const
{
    struct stat st;
    return !own_logo_.empty() && ::stat(own_logo_.c_str(), &st) == 0 && S_ISREG(st.st_mode) && st.st_size == kOwnLogoBytes;
}

void App::boot_poll(int64_t now)
{
    if (!kPictureList || !bd_src_)
        return;
    if (board::kBootLogo && !boot_started_) {
        boot_started_ = true;
        boot_post(BootJob::State);
    }
    BootDone d;
    bool any = false;
    auto fune = [&] {
        Prefs p = prefs();
        p.boot_logo = kBootFune;
        apply_prefs(p, now);
        settings_.set_prefs(p, now);
    };
    while (bd_src_->take_boot(d)) {
        any = true;
        if (d.kind != BootJob::List && d.kind != BootJob::Convert)
            boot_valid_ = d.st.valid;
        switch (d.kind) {
        case BootJob::List:
            boot_listing_ = false;
            if (d.busy) {
                toast_.show(now, kCardUnavailable, "");
                card_pick_ = false;
                break;
            }
            boot_names_ = std::move(d.names);
            boot_pick_ = true;
            break;
        case BootJob::Convert:
            boot_converting_ = false;
            if (d.busy) {
                toast_.show(now, kCardUnavailable, "");
            } else if (d.room) {
                toast_.show(now, "boot logo", "try again in a minute");
            } else if (d.code == CoverCode::TooSmall) {
                toast_.show(now, bootlogo_reason(d.code),
                            "at least " + std::to_string(board::kScreenW) + "x" + std::to_string(board::kScreenH));
            } else if (d.code != CoverCode::Ok) {
                if (d.code != CoverCode::Stopped)
                    toast_.show(now, bootlogo_reason(d.code), d.path);
            } else {
                boot_ready_ = std::move(d.img);
                boot_ready_ver_ = ++boot_seq_;
            }
            break;
        case BootJob::Keep:
            if (d.ok && d.st.valid) {
                Prefs p = prefs();
                p.boot_logo = kBootPicture;
                apply_prefs(p, now);
                settings_.set_prefs(p, now);
            } else {
                toast_.show(now, "boot logo", "not saved");
            }
            break;
        case BootJob::State: {
            BootLogoFix f = bootlogo_reconcile(prefs().boot_logo, d.st);
            if (f.word != prefs().boot_logo)
                fune();
            else if (f.clear)
                boot_post(BootJob::Clear);
            if (f.toast)
                toast_.show(now, "boot logo reset to fune", "");
            break;
        }
        default:
            break;
        }
    }
    if (boot_pick_ && card_pick_) {
        if (!card_sheet() || !over_moving_)
            boot_pick_ = card_pick_ = false;
        if (card_sheet() && !card_pick_)
            open_card_pictures(now);
    }
    if (boot_pick_ && !card_pick_ && over_ == Over::None && page_settled()) {
        boot_pick_ = false;
        open_picture_sheet(now);
    }
    if (boot_ready_.w && over_ == Over::None && page_settled() && !storage_ && !off_ && boot_warm() &&
        !style_rail_out(now)) {
        boot_preview_ = std::move(boot_ready_);
        boot_ready_ = Image{};
        boot_ver_ = boot_ready_ver_;
        boot_slot_ ^= 1;
        backend_.warm_layers(WarmBy::BootLogo, fd::Warm::Rest, &sys_src_, nullptr, 0);
        full_redraw("boot_poll");
    }
    if (any)
        settings_.set_info(settings_info(), now);
}

bool App::boot_warm()
{
    uint16_t id = boot_id(true);
    backend_.warm_layers(WarmBy::BootLogo, fd::Warm::Rest, &sys_src_, &id, 1);
    return backend_.layer_whole(id, boot_ready_ver_) || !backend_.warm_owed(WarmBy::BootLogo);
}

void App::open_picture_sheet(int64_t now)
{
    if (top() != PageId::Settings)
        return;
    sheet_ = SheetTarget{};
    sheet_.pictures = true;
    sheet_.title = "picture";
    begin_rows({}, now);
}

void App::boot_logo_pictures(std::vector<std::string> names, int64_t now)
{
    boot_names_ = std::move(names);
    boot_pick_ = true;
    boot_poll(now);
}

void App::boot_logo_preview(Image img, bool confirm, int64_t now)
{
    boot_preview_ = std::move(img);
    boot_ver_ = ++boot_seq_;
    full_redraw("boot_logo_preview");
    if (confirm)
        open_dialog(DialogKind::BootLogo, "use as boot logo?", {kYes, kNo}, 1, now);
}

bool App::boot_event(const Event& e, int64_t now)
{
    if (!boot_logo_shown() || over_ != Over::None) {
        boot_down_ = false;
        return false;
    }
    switch (e.kind) {
    case Ev::TouchDown:
        boot_down_ = true;
        break;
    case Ev::TouchUp:
        if (std::exchange(boot_down_, false))
            open_dialog(DialogKind::BootLogo, "use as boot logo?", {kYes, kNo}, 1, now);
        break;
    case Ev::Play:
    case Ev::KnobSelect:
        open_dialog(DialogKind::BootLogo, "use as boot logo?", {kYes, kNo}, 1, now);
        break;
    case Ev::PowerDouble:
    case Ev::PlayDouble:
    case Ev::KnobDouble:
        boot_end(false, now);
        break;
    case Ev::PowerTap:
        boot_end(false, now);
        screen_off(now);
        break;
    default:
        break;
    }
    return true;
}

void App::boot_end(bool keep, int64_t now)
{
    if (!boot_logo_shown() && !boot_ready_.w)
        return;
    boot_preview_ = boot_ready_ = Image{};
    backend_.warm_layers(WarmBy::BootLogo, fd::Warm::Rest, &sys_src_, nullptr, 0);
    boot_post(keep ? BootJob::Keep : BootJob::Drop);
    settings_.set_info(settings_info(), now);
    full_redraw("boot_end");
}

}
