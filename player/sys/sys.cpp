#include "sys.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#include "../board/board.h"
#include "../core/ifaces.h"
#include "../core/log.h"
#include "../core/logevent.h"
#include "../lib/cards.h"
#include "../lib/instwords.h"
#include "../lib/util.h"
#include "a105update.h"
#include "a105upt.h"
#include "initupt.h"
#include "soundcard.h"

namespace fd {

namespace {

inline const UpdEnv* stage_env(const SdPaths& p)
{
    static const UpdEnv e = [&p] {
        UpdEnv x = upd_env();
        x.data_dir = p.fix_side + "/update";
        return x;
    }();
    return &e;
}

const char* note_name(SdNote n)
{
    switch (n) {
    case SdNote::Busy:
        return "storage busy";
    case SdNote::CardOut:
        return "card out";
    case SdNote::CardError:
        return "card error";
    case SdNote::CardForeign:
        return "card format not supported";
    case SdNote::EjectFirst:
        return "eject on the host first";
    case SdNote::ExportFailed:
        return "export failed";
    case SdNote::Formatted:
        return "formatted";
    case SdNote::FormatFailed:
        return "formatting failed";
    case SdNote::ReadOnly:
    case SdNote::ReadOnlyCheck:
        return "card read only";
    case SdNote::CheckErrors:
    case SdNote::ErrorsCheck:
    case SdNote::ErrorsComputer:
        return "card has errors";
    case SdNote::Checked:
        return "card checked";
    case SdNote::NotChecked:
        return "card not checked";
    case SdNote::Repaired:
        return "card repaired";
    case SdNote::RepairBattery:
        return "battery low, card checked only";
    case SdNote::MtpUnavailable:
        return "mtp unavailable";
    case SdNote::FormatUnitFull:
        return "formatting failed, unit storage full";
    case SdNote::FormatUnitReadOnly:
        return "formatting failed, unit storage read only";
    case SdNote::FormatCapped:
        return "formatting failed, too many formats not finished";
    case SdNote::FormatUnfinished:
        return "format not finished";
    case SdNote::StorageWaits:
        return "usb storage waiting, card busy";
    case SdNote::Ejected:
        return "card ejected";
    case SdNote::JoinOver:
        return "internal storage not joined, over the joined tracks bound";
    case SdNote::BatteryHot:
        return "powered off, battery was too hot";
    case SdNote::BatteryHeld:
        return "battery still reads too hot, automatic power off disabled";
    }
    return "?";
}

inline int stage_space(const std::string& dir, uint64_t& avail, uint64_t& total)
{
    int e = dir_space(dir, avail, total);
    uint64_t reserve = stage_reserve(dir_of(dir), board::kPlayerPkg);
    avail = avail > reserve ? avail - reserve : 0;
    return e;
}

}

Sys::Sys(const std::string& root, const std::string& run_dir, const std::string& dev_dir, const std::string& data_dir,
         SysOps& ops, SysReaders& r, ChargeOps* charge, SpeedOps* speed)
    : r_(r), ops_(ops), sd_(SdPaths::at(root, run_dir, data_dir), ops, *this), mtp_(MtpPaths::at(root, run_dir, data_dir), ops),
      usb_(UsbPaths::at(root, run_dir, dev_dir), sd_, ops, &mtp_), usbnet_(root, run_dir, ops),
      batt_(BatteryPaths::at(root, dev_dir)),
      axp_(root + board::kAxpReg, root + board::kAxpVoltage, data_dir + "/charge.mark", root + board::kCellVoltage),
      charge_(charge ? *charge : axp_), speed_ops_(root + board::kChargeCurrent, root + board::kAxp192Reg),
      speed_(speed ? *speed : speed_ops_),
      care_(root + board::kChargeCare, root + board::kChargerStatus, root + board::kCellVoltage),
      stop_(root + board::kChargeStop, root + board::kChargerStatus, data_dir + "/charge.mark"),
      regs_(ChargeRegs::Paths{root + board::kChargeRegs, root + board::kChargerStatus, root + board::kChargeNow,
                              root + "/dev/kmsg", run_dir + "/charge.limit", run_dir + "/charge.slow",
                              run_dir + "/charge.off", data_dir + "/charge.bridge",
                              root + board::kCodecSys + "/" + board::kBridgeNode, root + board::kUsbVerdict}),
      usb_hold_(UsbHold::Paths{root + board::kUsbOnline, root + board::kUsbVerdict, root + board::kUsbConnect,
                               root + board::kernel().gadget_path + "/UDC", root + "/dev/kmsg"}),
      upt_root_(root + board::kMount),
      hold_path_(*board::kHoldSwitch ? root + board::kHoldSwitch : "")
{
    usb_.set_hold([this] {
        return formatting() || sd_.run_busy() || (board::card_image(board::kUpdateKind) && arm_.arming());
    });
    fw_build_ = trim(read_small(root + "/etc/funeos/build"));
    if (!fw_hex32(fw_build_))
        fw_build_.clear();
    fw_version_ = trim(read_small(root + "/etc/funeos/version"));
    fw_seq_ = image_seq(root);
    if constexpr (board::kUpdateKind == board::UpdateKind::NwRec || board::kUpdateKind == board::UpdateKind::RkRec)
        writer_.start(root);
    data_ = data_dir;
    run_ = run_dir;
    card_left_ = access((run_dir + "/funeos.card.left").c_str(), F_OK) == 0;
    kfix_left_ = access((run_dir + "/funeos.swi.left").c_str(), F_OK) == 0;
    root_ = root;
    kdir_ = data_dir + "/" + kSeedDir;
    usb_.set_unit_id(usbnet_.unit_id());
    read_hold();
}

Sys::~Sys() { copy_cancel_ = true; }

bool Sys::open() { return sock_.open(); }

void Sys::start(int64_t now)
{
    if (*board::kChargeStop)
        stop_.open();
    batt_.start(now);
    usb_.set_online(batt_.usb());
    cable_ = cable();
    if (*board::kAxpReg) {
        charge_.probe();
        charge_at_ = now + kChargeWaitMs;
    }
    if (*board::kChargeCare)
        care_.start();
    if (*board::kChargeStop)
        stop_.start(cable_, batt_.cell_mv());
    if (*board::kChargeCurrent) {
        speed_.probe();
        if (!charge_at_)
            speed_.start();
    }
    if (*board::kChargeRegs)
        regs_.start(cable_);
    if (*board::kUsbConnect)
        usb_hold_.start();
    read_hold();
#ifdef FD_IMAGE_NOTICE
    read_notice_mark();
#endif
    if constexpr (board::kOutputPortUsb >= 0)
        usb_dac_scan();
    if constexpr (board::kFormatK)
        kseed_prune(kdir_, fw_build_, kSeedsMax);
    std::string rel = trim(read_small(sd_.paths().release));
    ::unlink(sd_.paths().release.c_str());
    sd_.reconcile();
    log_event("funeos: sd start %s, disk %s\n", sd_state_name(sd_.state()), sd_.disk().c_str());
    if (!rel.empty())
        died(rel.substr(0, rel.find(' ')));
    if constexpr (board::a105_card(board::kUpdateKind)) {
        std::string res = dir_of(sd_.paths().release) + "/funeos.update";
        std::string word = trim(read_small(res));
        ::unlink(res.c_str());
        upt_drop_on_ok(word, sd_.paths().fix_side + "/update");
        std::string text = upt_result_text(word);
        if (!text.empty()) {
            UptInfo info;
            info.other = text;
            info.title = upt_result_title(word);
            update_note(UpdateNote::Result, ("result " + word).c_str(), info);
        }
        if constexpr (board::kUpdateKind == board::UpdateKind::A105Ab) {
            std::string vf = dir_of(sd_.paths().release) + "/funeos.vendorfail";
            if (access(vf.c_str(), F_OK) == 0) {
                SysEvent ve{SysEvent::VendorFailed};
                ve.part = trim(read_small(vf));
                log_info("funeos: toast vendor %s\n", ve.part.empty() ? "none" : ve.part.c_str());
                push(ve);
            }
        }
    }
    if constexpr (board::kUpdateKind == board::UpdateKind::RkRec || board::kUpdateKind == board::UpdateKind::InitUpt) {
        if (exists(run_ + "/funeos.norec")) {
            set_run_note("funeos.norec", "");
            log_event("funeos: recovery did not open\n");
            UptInfo info;
            info.title = "recovery";
            info.other = "did not open";
            update_note(UpdateNote::Result, info);
        }
    }
    if constexpr (board::kUpdateKind == board::UpdateKind::InitUpt) {
        UptInfo info;
        std::string line;
        if (init_result(data_ + "/update", line, info))
            update_note(UpdateNote::Result, ("result " + line).c_str(), info);
        tree_kept_ = exists(data_ + "/hiby.kept");
    }
    if constexpr (board::kPlayerPkg) {
        std::string res = data_ + "/player.result", line = read_mark(res), keep = run_note("funeos.nokeep");
        ::unlink(res.c_str());
        set_run_note("funeos.nokeep", "");
        sig::WentLine w;
        bool back = pl_went(w) && w.word == "back";
        if (exists(data_ + "/player.allow")) {
            if (back)
                set_pl_went("");
            back = false;
            ::unlink((data_ + "/player.allow").c_str());
            log_event("funeos: the go back did not install, player.allow removed\n");
        }
        FwMark k;
        for (bool go : {true, false})
            if (back && pl_mark(go, k) && k.seq == w.seq && sig::pl_store_version(k.name, board::kName) == w.version) {
                set_pl_went("");
                back = false;
            }
        SysEvent q{SysEvent::PlEnded};
        if (!line.empty() && fw_quiet_line(line, q.quiet)) {
            log_event("funeos: quiet result %s\n", line.c_str());
            if (q.quiet.word == "ok")
                q.quiet.keep = keep;
            push(q);
        } else if (!line.empty()) {
            UptInfo info;
            FwQuiet p;
            sig::LeftLine left;
            std::pair<std::string, std::string> t =
                fw_pl_result(line, update_battery_min(), exists(data_ + "/player/allow"),
                             pl_left(left) ? left.version : "");
            info.title = t.first;
            info.other = t.second;
            if (fw_pl_line(line, p)) {
                info.version = p.version;
                info.why = p.word;
            }
            update_note(UpdateNote::Result, ("result " + line).c_str(), info);
        }
        std::string mark = run_ + "/funeos.quiet", got = read_mark(mark);
        if (!got.empty() && fw_quiet_mark(got, q.quiet)) {
            log_event("funeos: quiet mark %s %s %u\n", q.quiet.word.c_str(), q.quiet.version.c_str(), q.quiet.seq);
            push(q);
        } else if (!got.empty()) {
            log_event("funeos: quiet mark not read: %s\n", got.c_str());
        }
        ::unlink(mark.c_str());
        ::unlink((run_ + "/funeos.screen").c_str());
    }
    if (board::mtp() && *board::kUserArea)
        mtp_.make_area();
    if (board::kernel().gadget == board::Gadget::Configfs && usb_start_set_)
        usb_.preset(usb_start_);
    heat_start(now);
    tick(now);
}

void Sys::died(const std::string& then)
{
    if (sd_.state() == SdState::Exported || sd_.state() == SdState::Formatting)
        return;
    fprintf(stderr, "funeos: sd release died in the previous run (%s)\n", then.c_str());
    if (then == sd_then_name(SdThen::Export)) {
        note(SdNote::ExportFailed);
        if (usb_.answer().empty() || usb_.answer() == "storage")
            usb_.keep_playing();
    } else if (then == sd_then_name(SdThen::Format)) {
        note(SdNote::FormatFailed);
    } else if (then == sd_then_name(SdThen::Check)) {
        note(SdNote::NotChecked);
    }
}

std::vector<SdTask> Sys::unheld()
{
    std::vector<SdTask> v = r_.unheld();
    if (upt_.running())
        v.push_back({"update", 0});
    if (logs_.running())
        v.push_back({"logs", 0});
    if (!mtp_.held())
        v.push_back({"mtp", mtp_.pid()});
    return v;
}

void Sys::resume(bool left)
{
    if (sd_.state() == SdState::Mounted)
        mtp_.sweep(kCardDir);
    mtp_.resume();
    r_.resume(left);
}

void Sys::mtp_card()
{
    if (!board::mtp())
        return;
    MountLine m;
    bool mounted = sd_.state() == SdState::Mounted && !sd_.card_run() && sd_.take_mount(&m);
    bool ro = mounted && (m.opts.compare(0, 2, "ro") == 0 && (m.opts.size() == 2 || m.opts[2] == ','));
    mtp_.card(mounted, ro, mounted ? kCardDir : "");
}

void Sys::mtp_events(int64_t now)
{
    if (!board::mtp())
        return;
    std::vector<std::string> paths;
    bool all = false;
    if (mtp_.take_batch(now, paths, all)) {
        mtp_seen_++;
        r_.mtp_paths(paths, all);
    }
    if (mtp_.take_art())
        r_.mtp_art();
    if (mtp_.holding() || card_changing())
        return;
    MtpEnd e;
    while (mtp_.take_end(e)) {
        mtp_seen_++;
        r_.mtp_end(e, sd_.state() == SdState::Mounted);
    }
}

void Sys::push(const SysEvent& e)
{
    if (ev_.size() >= 32)
        ev_.pop_front();
    ev_.push_back(e);
}

void Sys::note(SdNote n)
{
    if (n == SdNote::Formatted && khold_) {
        khold_ = false;
        return;
    }
    log_event("funeos: toast %s\n", note_name(n));
    push({SysEvent::Toast, n});
}

void Sys::format_end(bool spawned, bool ok)
{
    if (kphase_ != KPhase::Format)
        return;
    if (ok && kbound_) {
        kphase_ = KPhase::Start;
        khold_ = true;
        next_ = 0;
        return;
    }
    if (ok)
        fprintf(stderr, "funeos: format K: the new volume has no seed record, K waits for the next FORMAT\n");
    if (!spawned && kfresh_)
        kseed_drop(kdir_, kcid_);
    keep_reset();
}

int Sys::format(FormatFs fs)
{
    next_ = 0;
    if constexpr (board::kFormatK) {
        if (kphase_ != KPhase::None || keep_.running())
            return EBUSY;
    }
    if constexpr (board::card_image(board::kUpdateKind)) {
        if (arm_.arming())
            return EBUSY;
    }
    if (sd_.formattable() && !battery_ok()) {
        log_event("funeos: toast battery under %d%%, charge or plug in first\n", update_battery_min());
        push({SysEvent::Toast, SdNote::RepairBattery});
        return EAGAIN;
    }
    if constexpr (board::kFormatK) {
        if (sd_.formattable() && (fs == FormatFs::Exfat || (!sd_.format_too_large() && !sd_.format_too_small())) &&
            !sd_.format_capped() && !fw_build_.empty()) {
            std::string cid = trim(read_small(sd_.paths().block + "/" + sd_.disk() + "/device/cid"));
            bool mounted = sd_.state() == SdState::Mounted;
            if (fw_hex32(cid) && (mounted || kseed_held(kdir_, cid))) {
                KJob j;
                j.prep = true;
                j.card = upt_root_;
                j.dir = kdir_;
                j.cid = cid;
                j.root = root_;
                j.run = fw_build_;
                j.data = data_;
                j.seq = fw_seq_;
                j.mounted = mounted;
                j.older = !ksafe_ && khealthy_ && khealthy_();
                if (mounted)
                    sd_.keep_begin();
                kheld_ = mounted;
                keep_.start(j);
                kphase_ = KPhase::Prep;
                kfs_ = fs;
                kcid_ = cid;
                kscreen_ = true;
                return 0;
            }
        }
    }
    return sd_.format(fs);
}

void Sys::card_made(const FatVolume& v, const std::string& cid)
{
    if (kphase_ != KPhase::Format || cid != kcid_ || !v.has_serial)
        return;
    kbound_ = kseed_bind(kdir_, cid, v.serial);
}

void Sys::keep_tick()
{
    keep_.set_power(battery_ok());
    KDone d;
    if (keep_.take(d)) {
        if (kheld_)
            sd_.keep_end(d.prep ? "prep" : "known good");
        kheld_ = false;
        if (d.prep)
            prepped(d);
        else
            kept(d);
    } else if (kheld_ && !sd_.keeping()) {
        keep_.cancel();
    }
    if (kphase_ == KPhase::Start)
        keep_start(true);
    else if (kphase_ == KPhase::None)
        keep_resume();
}

void Sys::prepped(const KDone& d)
{
    kfresh_ = d.fresh;
    if (d.end == KEnd::Seed) {
        log_event("funeos: format K: seed of %s %s\n", d.twin.c_str(), d.fresh ? "written" : "kept");
        kphase_ = KPhase::Format;
        int rc = sd_.format(kfs_);
        if (rc != 0 && kphase_ == KPhase::Format) {
            keep_quit();
            if (rc != ENOENT && rc != EDQUOT)
                note(SdNote::FormatFailed);
        }
        return;
    }
    keep_reset();
    if (d.end == KEnd::Neither) {
        if (!d.why.empty())
            fprintf(stderr, "funeos: format K: %s, no K after the format\n", d.why.c_str());
        int rc = sd_.format(kfs_);
        if (rc == EINVAL || rc == EPERM)
            note(SdNote::FormatFailed);
        return;
    }
    SdNote n = SdNote::FormatFailed;
    if (d.end == KEnd::Unwritten) {
        fprintf(stderr, "funeos: format K: %s, the format is refused\n", d.why.c_str());
        n = d.err == ENOSPC ? SdNote::FormatUnitFull : d.err == EROFS ? SdNote::FormatUnitReadOnly : n;
    }
    note(n);
}

void Sys::kept(const KDone& d)
{
    if (d.end == KEnd::Placed)
        log_event("funeos: format K: %s placed as K\n", d.twin.c_str());
    else if (d.end == KEnd::Dropped)
        fprintf(stderr, "funeos: format K: %s: %s, the seed dropped, no K\n", d.twin.c_str(), d.why.c_str());
    else if (d.end == KEnd::Kept)
        fprintf(stderr, "funeos: format K: %s: %s, the seed stays for the next mount\n", d.twin.c_str(), d.why.c_str());
    else
        log_event("funeos: format K: %s cut, the seed stays for the next mount\n", d.twin.c_str());
    bool screen = kscreen_;
    keep_reset();
    if (screen) {
        log_event("funeos: toast %s\n", note_name(SdNote::Formatted));
        push({SysEvent::Toast, SdNote::Formatted});
    }
}

void Sys::keep_start(bool screen)
{
    if (sd_.state() != SdState::Mounted || !kwritable_ || !kid_on_ || kid_cid_ != kcid_ || !battery_ok() ||
        keep_.running()) {
        fprintf(stderr, "funeos: format K: the card is not mounted rw or the battery is low, K waits for a mount\n");
        keep_reset();
        if (screen) {
            log_event("funeos: toast %s\n", note_name(SdNote::Formatted));
            push({SysEvent::Toast, SdNote::Formatted});
        }
        return;
    }
    KJob j;
    j.card = upt_root_;
    j.dir = kdir_;
    j.cid = kcid_;
    j.cidf = sd_.paths().block + "/" + sd_.disk() + "/device/cid";
    j.root = root_;
    j.data = data_;
    j.screen = screen;
    j.rec = sd_.recovery_card();
    ktried_ = sd_.mounts();
    sd_.keep_begin();
    kheld_ = true;
    keep_.start(j);
    kphase_ = KPhase::Run;
    kscreen_ = screen;
}

void Sys::keep_resume()
{
    if (sd_.mounts() == ktried_ || sd_.state() != SdState::Mounted || !kwritable_ || !kid_on_ || !kid_.has_serial ||
        sd_.card_run() || keep_.running() || usb_.mtp_up() || !battery_ok())
        return;
    if (!kseed_bound(kdir_, kid_cid_, kid_.serial)) {
        ktried_ = sd_.mounts();
        return;
    }
    kcid_ = kid_cid_;
    keep_start(false);
}

void Sys::keep_quit()
{
    if (kfresh_)
        kseed_drop(kdir_, kcid_);
    keep_reset();
}

void Sys::keep_reset()
{
    kphase_ = KPhase::None;
    kscreen_ = kfresh_ = kbound_ = false;
    kcid_.clear();
}

void Sys::drain()
{
    Uevent e;
    while (sock_.next(e))
        if (e.subsystem == "platform" && !e.hold.empty())
            read_hold();
        else if (e.subsystem != "block")
            pending_.push_back(e);
    lost();
}

void Sys::lost()
{
    if (!sock_.lost())
        return;
    log_event("funeos: kernel events lost\n");
    pending_.push_back({"change", "sound"});
}

void Sys::dispatch(const Uevent& e)
{
    if (e.subsystem == "block") {
        sd_.uevent(e);
        next_ = 0;
    } else if (e.subsystem == "power_supply") {
        batt_.changed();
        usb_hold_.stir();
    } else if (e.subsystem == "platform" && !e.hold.empty()) {
        read_hold();
    } else if (board::kOutputPortUsb >= 0 && e.subsystem == "sound") {
        usb_dac_scan();
    }
}

void Sys::read_hold()
{
    if (!hold_path_.empty())
        hold_ = trim(read_small(hold_path_)) == "1";
}

void Sys::usb_dac_scan(bool late)
{
    std::string dir = root_ + "/sys/class/sound";
    int c = usb_sound_card(dir.c_str());
    std::string pcm = "/pcmC" + std::to_string(c) + "D0p";
    struct stat st{};
    bool wait = c >= 0 && c != usb_card_ &&
                (stat((root_ + "/dev/snd" + pcm).c_str(), &st) != 0 ||
                 trim(read_small(dir + pcm + "/dev")) !=
                     std::to_string(major(st.st_rdev)) + ":" + std::to_string(minor(st.st_rdev)));
    if (wait && late)
        fprintf(stderr, "funeos: usb audio card %d has no node after %lld ms\n", c, (long long)kUsbNodeMs);
    else if (wait)
        c = -1;
    usb_node_at_ = !wait || late ? 0 : usb_node_at_ ? usb_node_at_ : -1;
    if (c == usb_card_)
        return;
    if (usb_card_ >= 0) {
        log_event("funeos: usb audio card %d out\n", usb_card_);
        push({SysEvent::UsbAudioOut});
        if (c < 0 && usb_.host())
            host_end_at_ = -1;
    }
    usb_card_ = c;
    usb_.set_dac_in(c >= 0);
    if (c >= 0) {
        log_event("funeos: usb audio card %d in\n", c);
        push({SysEvent::UsbAudioIn});
        host_end_at_ = 0;
    }
}

bool Sys::set_usb_host(bool on)
{
    next_ = 0;
    host_end_at_ = 0;
    return usb_.set_host(on);
}

void Sys::leave()
{
    usb_hold_.stop();
    usb_.set_host(false);
    if (*board::kAxpReg)
        charge_.leave(recovery_ || !poweroff_);
    if ((*board::kChargeStop && stop_.due()) || (*board::kChargeCurrent && speed_.due()))
        write_atomic(run_ + "/funeos.charged", "", 0);
    if (*board::kChargeStop)
        stop_.leave();
    if (*board::kChargeCurrent)
        speed_.leave();
}

void Sys::charge_begin()
{
    charge_at_ = 0;
    cable_ = cable();
    charge_.start(cable_);
    if (*board::kChargeCurrent)
        speed_.start();
}

int64_t Sys::charge_look_ms()
{
    if (charge_at_)
        charge_begin();
    return charge_.rest() ? kChargeLookMs : -1;
}

bool Sys::charge_cable()
{
    bool c = cable();
    if (c == cable_)
        return false;
    cable_ = c;
    charge_.cable(c);
    return true;
}

void Sys::on_uevent()
{
    if (next_ != 0)
        next_ = -1;
    Uevent e;
    while (sock_.next(e))
        dispatch(e);
    lost();
    while (!pending_.empty()) {
        e = pending_.front();
        pending_.pop_front();
        dispatch(e);
    }
}

void Sys::collect()
{
    UsbEvent u;
    while (usb_.take(u)) {
        if (u.type == UsbEvent::Note) {
            note(u.note);
            continue;
        }
        SysEvent::Type t = u.type == UsbEvent::Dialog        ? SysEvent::UsbDialog
                           : u.type == UsbEvent::DialogClose ? SysEvent::UsbDialogClose
                                                             : SysEvent::ConfirmClose;
        log_event("funeos: usb %s\n",
                 t == SysEvent::UsbDialog        ? "dialog"
                 : t == SysEvent::UsbDialogClose ? "dialog closed"
                                                 : "confirm closed");
        push({t});
    }
    BatteryEvent b;
    while (batt_.take(b)) {
        if (b.type == BatteryEvent::Low) {
            push({SysEvent::LowBattery, SdNote::CardError, b.capacity});
            continue;
        }
        power_off_now(true);
    }
}

bool Sys::battery_ok() const
{
    return update_power_ok(batt_.raw(), charging(), batt_.external());
}

void Sys::update_note(UpdateNote n, const char* why, const UptInfo& info)
{
    fprintf(stderr, "funeos: update %s\n", why);
    update_note(n, info);
}

void Sys::update_note(UpdateNote n, const UptInfo& info)
{
    SysEvent e{SysEvent::UpdateFailed};
    e.update = n;
    e.upt = info;
    push(e);
}

bool Sys::fw_list()
{
    if (card_changing() || card_run() || upt_.running())
        return false;
    return fw_.list(upt_root_, board::lists_image(board::kUpdateKind) ? fw_seq_ : upt_floor_, left_seq(), fw_build_,
                    data_ + "/update");
}

bool Sys::fw_check(const FwImage& m)
{
    bool card = !m.back || !board::kPlayerKeepData;
    if ((card && (card_changing() || card_run())) || upt_.running())
        return false;
    return fw_.check(upt_root_, m, upt_floor_, data_, cards_need(data_), kwritable_, fw_seq_, fw_build_);
}

bool Sys::pl_job(PlJob j)
{
    bool card = !card_changing() && !card_run() && sd_.state() == SdState::Mounted;
    if ((j.kind != PlJob::Prev && !card) || (j.kind == PlJob::Image && fw_.running()))
        return false;
    j.card = card ? upt_root_ : "";
    j.build = fw_build_;
    j.need = cards_need(data_);
    j.data = data_;
    j.writable = kwritable_;
    j.image = fw_seq_;
    if (j.kind == PlJob::Arm || j.kind == PlJob::Drop)
        j.record = data_ + (j.go ? "/player.go" : "/player.armed");
    if (j.kind == PlJob::Prev)
        j.record = data_ + "/player.prev";
    if (j.kind == PlJob::Image) {
        j.seq = upt_floor_;
        j.left = left_seq();
    }
    if (j.kind == PlJob::Prune) {
        j.seq = sig::running_seq();
        FwRefused r;
        sig::WentLine w;
        if (pl_refused(r) && r.seq < j.seq)
            pl_refuse("");
        if (pl_went(w) && w.seq < j.seq)
            set_pl_went("");
    }
    return pl_.start(j);
}

bool Sys::logs_copy()
{
    bool card = sd_.state() == SdState::Mounted;
    if (card_changing() || card_keeping() || card_unchecked() ||
        (!card && (sd_.state() == SdState::Exported || !logs_area())))
        return false;
    return logs_.start(&stream_, card);
}

bool Sys::exists(const std::string& p)
{
    struct stat st;
    return lstat(p.c_str(), &st) == 0;
}

bool Sys::pl_dark() const
{
    if constexpr (!board::kPlayerPkg)
        return false;
    std::string q = std::string(kHandoffQuiet) + " ", screen = read_mark(run_ + "/funeos.screen");
    if (!screen.empty())
        return screen == "dark";
    bool handed = exists(run_ + "/funeos.handed") || exists(run_ + "/funeos.go");
    return (handed && read_mark(data_ + "/player.result").compare(0, q.size(), q) == 0) ||
           exists(run_ + "/funeos.quiet");
}

bool Sys::pl_refused(FwRefused& r) const
{
    std::string line = read_mark(data_ + "/player.refused");
    if (line.empty())
        return false;
    if (!fw_refused(line, r)) {
        if (line != refused_bad_)
            log_event("funeos: player.refused not read: %s\n", line.c_str());
        refused_bad_ = line;
        return false;
    }
    return r.build == fw_build_;
}

std::string Sys::run_note(const std::string& name) const { return read_mark(run_ + "/" + name); }

bool Sys::set_run_note(const std::string& name, const std::string& text)
{
    std::string p = run_ + "/" + name;
    if (text.empty())
        return ::unlink(p.c_str()) == 0 || errno == ENOENT;
    std::string t = text + "\n";
    return write_atomic(p, t.data(), t.size(), p + ".tmp", 0600);
}

uint32_t Sys::pl_min_seq(bool refused) const
{
    uint64_t top = std::max(sig::running_seq(), left_seq());
    FwRefused r;
    if (refused && pl_refused(r))
        top = std::max<uint64_t>(top, r.seq);
    return (uint32_t)std::min<uint64_t>(top + 1, 0xffffffffull);
}

#ifdef FD_IMAGE_NOTICE
namespace {

std::string trust_class()
{
    std::string s = trim(sig::trust_mark());
    return s.substr(s.rfind(' ') + 1);
}

}

void Sys::read_notice_mark()
{
    std::string line = read_mark(data_ + "/fw.notice");
    if (line.empty())
        return;
    size_t a = line.find(' '), b = line.rfind(' ');
    if (a < b && line.substr(0, a) == trust_class() && sig::version_ok(line.substr(a + 1, b - a - 1))) {
        std::string seq = line.substr(b + 1);
        if (!seq.empty() && seq.size() <= 10 && seq.find_first_not_of("0123456789") == std::string::npos &&
            strtoull(seq.c_str(), nullptr, 10) <= 0xffffffffull) {
            notice_mark_ = (uint32_t)strtoull(seq.c_str(), nullptr, 10);
            return;
        }
    }
    log_event("funeos: fw.notice not read: %s\n", line.c_str());
}

void Sys::set_notice_mark(const std::string& version, uint32_t seq)
{
    notice_mark_ = seq;
    std::string p = data_ + "/fw.notice", t = trust_class() + " " + version + " " + std::to_string(seq) + "\n";
    if (!write_atomic(p, t.data(), t.size(), p + ".tmp", 0600))
        fprintf(stderr, "funeos: %s not written\n", p.c_str());
}
#endif

bool Sys::pl_refuse(const std::string& line)
{
    std::string p = data_ + "/player.refused";
    if (line.empty())
        return ::unlink(p.c_str()) == 0 || errno == ENOENT;
    FwRefused was, r;
    if (pl_refused(was) && fw_refused(line, r) && r.seq < was.seq && (fw_fixable(r.word) || !fw_fixable(was.word))) {
        log_event("funeos: refusal %u %s kept over %u %s\n", was.seq, was.word.c_str(), r.seq, r.word.c_str());
        return true;
    }
    std::string t = line + "\n";
    return write_atomic(p, t.data(), t.size(), p + ".tmp", 0600);
}

void Sys::tree_told()
{
    std::string p = data_ + "/hiby.kept";
    tree_kept_ = false;
    if (::rename(p.c_str(), (p + ".told").c_str()) != 0)
        log_event("funeos: %s not renamed: %s\n", p.c_str(), strerror(errno));
}

bool Sys::set_pl_went(const std::string& line)
{
    std::string p = data_ + "/player.went";
    if (line.empty())
        return ::unlink(p.c_str()) == 0 || errno == ENOENT;
    std::string t = line + "\n";
    return write_atomic(p, t.data(), t.size(), p + ".tmp", 0600);
}

bool Sys::pl_went(sig::WentLine& w) const
{
    std::string line = read_mark(data_ + "/player.went");
    if (line.empty())
        return false;
    if (!sig::went_parse(line, w)) {
        if (line != went_bad_ && fw_plain(line))
            log_event("funeos: player.went not read: %s\n", line.c_str());
        else if (line != went_bad_)
            log_event("funeos: player.went not read, %zu bytes\n", line.size());
        went_bad_ = line;
        return false;
    }
    return w.build == fw_build_;
}

bool Sys::pl_drop_marks(bool& any)
{
    bool ok = true;
    any = false;
    for (const char* n : {"/player.go", "/player.armed"}) {
        bool gone = ::unlink((data_ + n).c_str()) == 0;
        any = any || gone;
        ok = (gone || errno == ENOENT) && ok;
    }
    return ok;
}

bool Sys::pl_prev(sig::PrevLine& p) const
{
    return sig::prev_parse(read_mark(data_ + "/player.prev"), p) && p.build == fw_build_;
}

bool Sys::pl_allow(const std::string& line)
{
    std::string p = data_ + "/player.allow";
    if (line.empty())
        return ::unlink(p.c_str()) == 0 || errno == ENOENT;
    std::string t = line + "\n";
    return write_atomic(p, t.data(), t.size(), p + ".tmp", 0600);
}

bool Sys::pl_left(sig::LeftLine& l) const
{
    for (const sig::LeftLine& x : sig::left_parse(read_small(data_ + "/player.left"), nullptr))
        if (x.build == fw_build_) {
            l = x;
            return true;
        }
    return false;
}

uint32_t Sys::left_seq() const
{
    sig::LeftLine l;
    return pl_left(l) && l.seq > sig::running_seq() ? l.seq : 0;
}

uint32_t Sys::image_left_seq() const
{
    std::string t = read_mark(data_ + "/fw.left");
    uint64_t left = !t.empty() && t.size() <= 10 && t.find_first_not_of("0123456789") == std::string::npos
                        ? strtoull(t.c_str(), nullptr, 10)
                        : 0;
    return (uint32_t)std::min<uint64_t>(left, 0xfffffffeull);
}

uint32_t Sys::link_floor() const
{
    uint64_t top = std::max(sig::running_seq(), image_left_seq());
    return top ? (uint32_t)(top + 1) : 0;
}

bool Sys::image_left()
{
    return fd::image_left(data_, image_floor());
}

std::string Sys::pl_back_dir() const
{
    return fd::pl_back_dir(upt_root_, data_);
}

bool Sys::pl_mark(bool go, FwMark& k) const
{
    return fw_mark(read_mark(data_ + (go ? "/player.go" : "/player.armed")), k);
}

bool Sys::fw_hand(const FwImage& m, bool keep, std::string& line, bool quiet)
{
    UptStamp now;
    if (!battery_ok()) {
        update_note(UpdateNote::Battery, "battery low at confirm");
        return false;
    }
    bool card = !m.back || !board::kPlayerKeepData;
    if ((card && (sd_.state() == SdState::Exported || card_changing() || card_run())) || poweroff_)
        return false;
    std::string at = (m.back ? pl_back_dir() : upt_root_) + "/" + m.name;
    if (!m.known && (!upt_stamp(at, now) || now.size != m.size || now.mtime != m.mtime)) {
        if (!m.package)
            update_note(UpdateNote::Bad, "file changed since the check");
        return false;
    }
    if (!m.package && !m.known && !keep && m.older)
        image_left();
    line = m.package ? fw_pl_handoff(m, cards_need(data_), quiet) : keep ? fw_keep_handoff(m) : fw_handoff(m);
    return true;
}

void Sys::poll_update()
{
    FwList fl;
    FwImage fi;
    UptCheck fr = UptCheck::Missing;
    bool was = false;
    if (fw_.take(fl, fi, fr, was)) {
        if (fr == UptCheck::Cancelled && !was) {
            log_event("funeos: firmware list cancelled\n");
            fl = FwList{};
            fl.busy = true;
        }
        if constexpr (board::kUpdateKind == board::UpdateKind::NwRec) {
            if (!was && !card_writer().empty()) {
                fl.recovery_row = false;
                fl.image_off = true;
            }
        }
        SysEvent e{was ? SysEvent::FwChecked : SysEvent::FwReady};
        e.fw = fl;
        e.img = fi;
        e.ok = !was || fr == UptCheck::Ok;
        if (fr == UptCheck::Cancelled)
            e.upt.why = "cancelled";
        push(e);
    }
    SysEvent pe{SysEvent::PlFinished};
    if (pl_.take(pe.pl))
        push(pe);
    LogsDone ld;
    if (!want_read_ && khealthy_ && khealthy_()) {
        want_read_ = true;
        want_ = exists(data_ + "/logs.want");
    }
    if (want_ && kwritable_ && !checking() && !logs_.running() && !stream_.live() && !stream_.busy()) {
        want_run_ = exists(data_ + "/logs.want") && logs_copy();
        want_ = !want_run_ && exists(data_ + "/logs.want");
    }
    if (logs_.take(ld)) {
        ld.want = want_run_;
        want_run_ = false;
        SysEvent le{SysEvent::LogsCopied};
        le.logs = ld;
        push(le);
    }
    if constexpr (board::card_stage(board::kUpdateKind)) {
        std::string why;
        if (image_arm_take(why) && why.empty()) {
            if (!power_wait_)
                image_end();
        } else if (why == "copy cancelled" && power_wait_) {
            copy_cancelled();
        } else if (why.rfind("copy ", 0) == 0) {
            UptInfo ci;
            ci.other = upt_keep_text(why.substr(5));
            update_note(UpdateNote::Result, ("data copy, " + why.substr(5)).c_str(), ci);
        } else if (!why.empty()) {
            UptInfo ai;
            ai.other = upt_result_text("arm " + why);
            ai.title = upt_result_title("arm " + why);
            update_note(UpdateNote::Result, ("arm, " + why).c_str(), ai);
        }
    } else if constexpr (board::card_image(board::kUpdateKind)) {
        std::string why;
        if (image_arm_take(why) && why.empty()) {
            if (!power_wait_) {
                image_kept();
            } else {
                if constexpr (board::kUpdateKind == board::UpdateKind::InitUpt)
                    ::unlink((data_ + "/update/" + kInitApply).c_str());
                copy_cancelled();
            }
        } else if (why == "cancelled" && power_wait_) {
            copy_cancelled();
        } else if (!why.empty()) {
            UptInfo ki;
            ki.other = why == "record not written" ? upt_result_text("arm")
                       : why == "file not read"    ? init_result_text("file")
                                                   : upt_keep_text(why);
            update_note(UpdateNote::Result, ("data copy, " + why).c_str(), ki);
        }
    }
    UptCheck r;
    UptStamp stamp;
    UptInfo info;
    if (!upt_.take(r, stamp, info))
        return;
    if (r == UptCheck::Cancelled) {
        log_event("funeos: update check cancelled\n");
        push({SysEvent::UpdateCancelled});
        return;
    }
    if (r == UptCheck::Other) {
        update_note(UpdateNote::Other, "two recovery images", info);
        return;
    }
    if (r != UptCheck::Ok) {
        if constexpr (board::a105_card(board::kUpdateKind)) {
            if (r == UptCheck::Bad && !info.why.empty()) {
                info.title = upt_file_words() + " not checked";
                info.other = info.why;
                update_note(UpdateNote::Result, ("bad file, " + info.why).c_str(), info);
                return;
            }
        }
        if constexpr (board::kUpdateKind == board::UpdateKind::V1Ota) {
            if (r == UptCheck::Bad && !info.other.empty()) {
                info.title = info.name + " not installed";
                info.why.clear();
                info.version.clear();
                update_note(UpdateNote::Result, info.other.c_str(), info);
                return;
            }
        }
        bool gone = r == UptCheck::Missing;
        update_note(gone ? UpdateNote::Missing : UpdateNote::Bad, gone ? "no file" : "bad file");
        return;
    }
    if constexpr (board::card_image(board::kUpdateKind)) {
        if (image_same(info, image_floor())) {
            info.title = upt_same_title(info);
            info.other = upt_same_text(info);
            log_event("funeos: update same as the running firmware, %s\n", upt_sign_name(info.sign));
            update_note(UpdateNote::Result, info);
            return;
        }
    }
    if (!battery_ok()) {
        update_note(UpdateNote::Battery, "battery low");
        return;
    }
    if constexpr (board::card_image(board::kUpdateKind)) {
        std::string why = upt_confirm(info);
        if (!why.empty()) {
            info.other = upt_confirm_text(info);
            update_note(UpdateNote::Result, why.c_str(), info);
            return;
        }
    }
    log_event("funeos: update check ok, %s %s\n", info.name.c_str(), upt_sign_name(info.sign));
    upt_ok_ = true;
    upt_stamp_ = stamp;
    upt_info_ = info;
    upt_path_ = upt_want_.empty() ? upt_root_ + "/" + info.name : upt_want_;
    upt_data_ = !upt_want_.empty() && upt_want_.compare(0, upt_root_.size() + 1, upt_root_ + "/") != 0;
    SysEvent e{SysEvent::UpdateReady};
    e.upt = info;
    push(e);
}

std::string Sys::card_writer()
{
    std::string why = image_gate(fw_seq_);
    return !why.empty() ? why : writer_.present() ? "" : "no writer";
}

bool Sys::image_arm(const std::string& file, std::function<std::string()> copy)
{
    if (!card_writer().empty())
        return false;
    bool older = upt_info_.sign == UptSign::Older;
    struct stat st;
    uint64_t bytes = stat((copy ? upt_path_ : file).c_str(), &st) == 0 ? (uint64_t)st.st_size : 0;
    const UpdEnv* env = upd_env_;
    if constexpr (board::card_stage(board::kUpdateKind))
        env = stage_env(sd_.paths());
    return arm_.start(root_, file, fw_seq_, env, std::move(copy), older, upt_info_.version, bytes);
}

bool Sys::update_check(const std::string& path)
{
    upt_ok_ = false;
    if constexpr (board::card_stage(board::kUpdateKind)) {
        std::string why = card_writer();
        if (!why.empty()) {
            UptInfo info;
            info.other = upt_arm_text("no writer");
            update_note(UpdateNote::Result, why.c_str(), info);
            return true;
        }
    }
    std::string at = path;
    if (board::staged_image(board::kUpdateKind) && at.empty())
        at = data_ + "/update/" + board::kUpdateFile;
    const UpdEnv* env = upd_env_;
    if constexpr (board::card_stage(board::kUpdateKind))
        env = stage_env(sd_.paths());
    if (card_changing() || card_run() || (board::card_image(board::kUpdateKind) && arm_.arming()) ||
        !upt_.start(upt_root_, board::card_image(board::kUpdateKind) ? image_floor() : upt_floor_, env, at))
        return false;
    upt_want_ = at;
    return true;
}

std::string Sys::update_blocked() const
{
    if (sd_.state() == SdState::Exported)
        return "usb storage is on";
    if (board::card_image(board::kUpdateKind) && formatting())
        return "the card is being formatted";
    if (card_changing() || card_run())
        return "the card is being changed or checked";
    return poweroff_ ? "the player is powering off" : "";
}

void Sys::image_end()
{
    sd_.abort();
    keep_.cancel();
    recovery_ = poweroff_ = true;
}

bool Sys::image_kept()
{
    if constexpr (board::kUpdateKind == board::UpdateKind::A105Ab) {
        if (!set_run_note("funeos.older", upt_info_.sign == UptSign::Older ? "older" : "") ||
            !set_run_note("funeos.armver", upt_info_.version)) {
            UptInfo info;
            info.other = upt_result_text("arm");
            update_note(UpdateNote::Result, "arm notes not written", info);
            return false;
        }
    }
    image_end();
    return true;
}

void Sys::copy_cancelled()
{
    log_event("funeos: update copy cancelled\n");
    SysEvent e{SysEvent::UpdateCancelled};
    e.upt.why = "copy cancelled";
    push(e);
}

bool Sys::armed_poll()
{
    if constexpr (board::card_stage(board::kUpdateKind)) {
        if (::unlink((run_ + "/" + kArmAsk).c_str()) != 0)
            return false;
        std::string why = image_armed(*stage_env(sd_.paths())) ? update_blocked() : "no armed image";
        if (why.empty() && (arm_.arming() || power_wait_))
            why = instwords::kBusy;
        if (why.empty() && !battery_ok())
            why = "battery under " + std::to_string(update_battery_min()) + "%";
        log_event("funeos: armed image, %s\n", why.empty() ? "the player ends for it" : why.c_str());
        if (why.empty())
            image_end();
        else if (!set_run_note(kArmNo, why))
            fprintf(stderr, "funeos: %s/%s not written\n", run_.c_str(), kArmNo);
        return why.empty();
    }
    return false;
}

bool Sys::update_run()
{
    if (!update_blocked().empty())
        return false;
    UptStamp now;
    if constexpr (!board::card_stage(board::kUpdateKind)) {
        if (upt_ok_ && !upt_data_ && recovery_pick(upt_root_) != std::vector<std::string>{upt_info_.name}) {
            upt_ok_ = false;
            update_note(UpdateNote::Other, "recovery images changed since the check", upt_info_);
            return false;
        }
    }
    if (!upt_ok_ || !upt_stamp(upt_path_, now) || !(now == upt_stamp_)) {
        upt_ok_ = false;
        update_note(upt_stamp(upt_path_, now) ? UpdateNote::Bad : UpdateNote::Missing, "file changed since the check");
        return false;
    }
    if (!battery_ok()) {
        update_note(UpdateNote::Battery, "battery low at confirm");
        return false;
    }
    if (upt_info_.sign == UptSign::Older)
        image_left();
    if constexpr (board::card_image(board::kUpdateKind) && !board::card_stage(board::kUpdateKind)) {
        constexpr bool init = board::kUpdateKind == board::UpdateKind::InitUpt;
        if (!init && upt_data_) {
            upt_work(0);
            return image_kept();
        }
        copy_cancel_ = false;
        std::string dir = init ? data_ + "/update" : sd_.paths().fix_side + "/update";
        auto job = [this, dir, from = upt_path_, picked = upt_info_]() -> std::string {
            UptKeepIo io;
            io.cancel = &copy_cancel_;
            if constexpr (init)
                return init_arm(dir, from, picked, io);
            else
                return upt_keep(from, dir, io);
        };
        if (arm_.keep(job, upt_data_ ? 0 : (uint64_t)upt_stamp_.size))
            return true;
        UptInfo info;
        info.other = upt_result_text("arm");
        update_note(UpdateNote::Result, "arm busy", info);
        return false;
    }
    if constexpr (board::card_stage(board::kUpdateKind)) {
        std::string dir = stage_env(sd_.paths())->data_dir;
        UptInfo info;
        if (dir != kUpdDataDir) {
            info.other = upt_result_text("arm");
            update_note(UpdateNote::Result, ("data dir, " + dir + " is not the writer's " + kUpdDataDir).c_str(), info);
            return false;
        }
        std::function<std::string()> copy;
        if (!upt_data_) {
            if (image_armed(*stage_env(sd_.paths()))) {
                info.other = upt_result_text("arm");
                update_note(UpdateNote::Result, "an image is armed, its file stays", info);
                return false;
            }
            copy_cancel_ = false;
            copy = [this, from = upt_path_, dir] {
                UptKeepIo io;
                io.space = stage_space;
                io.cancel = &copy_cancel_;
                return upt_keep(from, dir, io);
            };
        }
        if (!image_arm(dir + "/" + board::kUpdateFile, std::move(copy))) {
            std::string why = card_writer();
            info.other = why.empty() ? upt_result_text("arm") : upt_arm_text("no writer");
            update_note(UpdateNote::Result, why.empty() ? "arm busy" : why.c_str(), info);
            return false;
        }
        return true;
    }
    recovery_ = poweroff_ = true;
    return true;
}

bool Sys::at_rest() const
{
    SdState s = sd_.state();
    bool still = s == SdState::Mounted || s == SdState::CardOut || (s == SdState::Unmounted && sd_.held_out());
    if (!still || sd_.pending() || sd_.clearing() || sd_.card_run())
        return false;
    if (checking() || sd_.repairing() || formatting() || power_pending() || update_checking() || update_busy())
        return false;
    return batt_.at_rest() && usb_.at_rest(batt_.usb()) && !usb_.web_up();
}

int64_t Sys::dark_check(int64_t now) const
{
    bool charge = (charge_.active() && cable_) || charge_.marked();
    int64_t step = at_rest() && !charge ? kCheckDarkMs : kCheckMs;
    int64_t at = (now / step + 1) * step;
    return at - now < kCheckMs / 2 ? at + step : at;
}

void Sys::tick(int64_t now)
{
    if (next_ == 0)
        stirred_ = now;
    if (!pending_.empty())
        on_uevent();
    poll_update();
    if (poweroff_)
        return;
    if (charge_at_ && now >= charge_at_)
        charge_begin();
    bool was = batt_.cable(), landed = batt_.land(now);
    if (*board::kChargeRegs && !lit_ && batt_.cable() != was)
        check_at_ = now;
    bool changed = landed && (charge_.active() || charge_.marked()) && charge_cable();
    r_.poll();
    if (sd_.pending())
        sd_.poll();
    if (power_wait_ && !sd_.clearing() && !(board::card_image(board::kUpdateKind) && arm_.arming())) {
        power_wait_ = false;
        if (sd_.state() != SdState::Exported) {
            sd_.abort();
            poweroff_ = true;
            return;
        }
    }
    if constexpr (board::kFormatK)
        keep_tick();
    usb_.mtp_poll();
    usb_.bridge_poll();
    batt_.drain(drained());
    int64_t wait = moving_ && now - stirred_ >= kStirMs && at_rest() ? kCheckWaitMs : 0;
    bool card = now >= check_at_ + wait, usb = now >= usb_at_ + wait || (!lit_ && card);
    if (lit_ && !moving_ && (card || usb)) {
        card = card || check_at_ - now <= kCheckMs / 50;
        usb = usb || usb_at_ - now <= kCheckMs / 50;
    }
    if (card && usb && lit_ && moving_ && now - usb_at_ - wait < kCheckMs / 20) {
        usb = false;
        usb_at_ = now - wait + kCheckMs / 2;
    }
    if (card) {
        check_at_ = lit_ ? now + kCheckMs : dark_check(now);
        sd_.check();
        read_hold();
        mtp_card();
    }
    if (usb) {
        usb_at_ = check_at_ - (lit_ && moving_ ? kCheckMs / 2 : 0);
        while (usb_at_ - now < kCheckMs / 2)
            usb_at_ += kCheckMs;
        usb_.set_online(batt_.usb());
        usb_.poll();
        usbnet_.poll(usb_.web_up() && !netoff_);
        bool poll = polls_++ % 5 == 0;
        batt_.check(poll);
        if (board::kChargeBack)
            speed_.poll();
        if (poll && *board::kChargeStop)
            stop_.poll(cable(), batt_.cell_mv());
        if (*board::kChargeRegs)
            regs_.tick(cable(), poll);
        if (poll && *board::kChargerStatus)
            care_.poll(cable());
        if (poll && board::kRechargeMv)
            care_.follow(now, batt_.full() && cable(), batt_.cell_mv());
        changed = ((charge_.active() || charge_.marked()) && charge_cable()) || changed;
        if (poll && !changed && ((charge_.active() && cable_) || charge_.marked()))
            charge_.poll(cable_);
        if (armed_poll())
            return;
    }
    if (usb_node_at_ < 0)
        usb_node_at_ = now + kUsbNodeMs;
    if (usb_node_at_)
        usb_dac_scan(now >= usb_node_at_);
    if (host_end_at_ < 0)
        host_end_at_ = now + kHostEndMs;
    if (host_end_at_ && now >= host_end_at_) {
        host_end_at_ = 0;
        usb_.set_host(false);
        push({SysEvent::UsbHostEnd});
    }
    mtp_events(now);
    collect();
    heat_tick(now);
    next_ = std::min(check_at_, usb_at_);
    for (int64_t at : {heat_out_at_ + kHeatOutMs, heat_off_at_})
        if (kHeat && at > now)
            next_ = std::min(next_, at);
    if (host_end_at_)
        next_ = std::min(next_, host_end_at_);
    if (sd_.pending() || power_wait_ || usb_.mtp_waiting() || usb_.bridge_waits() || batt_.waiting() ||
        usb_node_at_ || !pending_.empty())
        next_ = std::min(next_, now + 50);
    if (next_ <= now)
        next_ = now + 50;
    if (board::mtp())
        next_ = std::min(next_, mtp_.next_at(now));
}

void Sys::heat_start(int64_t now)
{
    if constexpr (!kHeat)
        return;
    heat_began_ = now;
    std::string p = data_ + "/heat.off", was = read_mark(p);
    if (!exists(p))
        return;
    long long boot = 0;
    int c = kNoHeat, early = 0;
    if (sscanf(was.c_str(), "%d %lld %d", &c, &boot, &early) == 3 && early >= kHeatEarly) {
        heat_held_ = true;
        batt_.heat_hold();
        log_event("funeos: battery too hot at %d starts in a row, no power off for it until it reads under %.1f C\n",
                  kHeatEarly, kHeatLimit / 10.0);
        heat_tell_ = early == kHeatEarly;
        return;
    }
    heat_early_ = early;
    if (!heat_clear())
        return;
    log_event("funeos: battery too hot at the last power off, %s\n", was.c_str());
    note(SdNote::BatteryHot);
}

bool Sys::heat_clear()
{
    std::string p = data_ + "/heat.off";
    bool ok = ::unlink(p.c_str()) == 0;
    if (!ok)
        fprintf(stderr, "funeos: %s not removed: %s\n", p.c_str(), strerror(errno));
    return ok;
}

bool Sys::heat_mark(int c, int early)
{
    std::string p = data_ + "/heat.off", boot = trim(read_small(data_ + "/bootcount"));
    std::string s = std::to_string(c) + " " + (boot.empty() ? "0" : boot) + " " + std::to_string(early) + "\n";
    bool ok = write_atomic(p, s.data(), s.size(), "", board::kDataMode);
    if (!ok)
        fprintf(stderr, "funeos: %s not written\n", p.c_str());
    return ok;
}

void Sys::heat_tick(int64_t now)
{
    if constexpr (!kHeat)
        return;
    if (heat_held_ && !batt_.heat_held()) {
        heat_held_ = false;
        if (heat_clear() && heat_tell_)
            note(SdNote::BatteryHot);
        heat_tell_ = false;
        log_event("funeos: battery %.1f C, power off for heat is on again\n", batt_.heat() / 10.0);
    } else if (heat_tell_ && batt_.heat() != kNoHeat) {
        heat_tell_ = false;
        if (heat_mark(batt_.heat(), kHeatEarly + 1))
            note(SdNote::BatteryHeld);
    }
    Heat was = heat_;
    bool warm = batt_.warm();
    if (!warm || (cable() && !batt_.onbatt()))
        heat_out_at_ = -1;
    else if (heat_out_at_ < 0)
        heat_out_at_ = now;
    if (!batt_.hot()) {
        heat_ = Heat::None;
    } else if (heat_out_at_ < 0 || now - heat_out_at_ < kHeatOutMs) {
        heat_ = Heat::Cable;
    } else if (heat_ != Heat::Off) {
        heat_ = Heat::Off;
        heat_off_at_ = now + kHeatOffMs;
    } else if (now >= heat_off_at_ && !(formatting() && now < heat_off_at_ + kHeatFormatMs)) {
        if (cable_now() && !batt_.onbatt()) {
            heat_ = Heat::Cable;
            heat_out_at_ = -1;
        } else if (!power_wait_) {
            heat_off(now);
        }
    }
    if (heat_ == was)
        return;
    double c = batt_.heat() / 10.0;
    if (heat_ == Heat::None)
        log_event("funeos: battery %.1f C, no longer too hot\n", c);
    else
        log_event("funeos: battery %.1f C over %lld s, limit %.1f, %s\n", c, (long long)(kHeatMs / 1000),
                  kHeatLimit / 10.0, heat_ == Heat::Off ? "power off in 10 s" : "cable in, waits for the unplug");
    SysEvent e{SysEvent::Heat};
    e.ok = was == Heat::None;
    push(e);
}

void Sys::heat_off(int64_t now)
{
    heat_mark(batt_.heat(), now - heat_began_ < kHeatEarlyMs ? heat_early_ + 1 : 0);
    power_off_now(true);
}

bool Sys::usb_storage(bool from_dialog)
{
    next_ = 0;
    bool ok = usb_.storage(from_dialog);
    collect();
    return ok;
}

bool Sys::usb_mtp(bool from_dialog)
{
    next_ = 0;
    bool ok = usb_.mtp(from_dialog);
    collect();
    return ok;
}

void Sys::usb_id()
{
    if (!usb_web_listed() || !usbnet_.unit_id().empty())
        return;
    std::string why = usbnet_.read_id();
    usb_.set_unit_id(usbnet_.unit_id(), why);
}

bool Sys::usb_web(bool from_dialog)
{
    next_ = 0;
    usbnet_.clear();
    usb_id();
    bool ok = usb_.web(from_dialog);
    collect();
    return ok;
}

bool Sys::set_usb_mode(UsbMode m, bool user)
{
    next_ = 0;
    if (user)
        usbnet_.clear();
    usb_id();
    bool ok = m == UsbMode::Prompt ? usb_.set_row(UsbMode::Storage, user, true) : usb_.set_row(m, user);
    collect();
    return ok;
}

bool Sys::usb_return(UsbMode m, UsbMode pick)
{
    next_ = 0;
    usbnet_.clear();
    usb_id();
    bool ok = m == UsbMode::Prompt ? usb_.set_row(UsbMode::Storage, true, true, pick, true)
                                   : usb_.set_row(m, true, false, pick, true);
    collect();
    return ok;
}

bool Sys::leave_storage(UsbLeave why)
{
    next_ = 0;
    usbnet_.clear();
    bool ok = usb_.leave(why);
    collect();
    return ok;
}

PowerOff Sys::power_off(bool confirmed)
{
    if (formatting())
        return PowerOff::Refused;
    if (sd_.state() == SdState::Exported) {
        if (!confirmed)
            return PowerOff::NeedConfirm;
        if (!usb_.leave(UsbLeave::PowerOff))
            return PowerOff::Refused;
        if (sd_.clearing()) {
            power_wait_ = true;
            next_ = 0;
            return PowerOff::Started;
        }
    }
    sd_.abort();
    keep_.cancel();
    power_go();
    return PowerOff::Started;
}

void Sys::power_off_now(bool battery)
{
    if (!battery && formatting())
        return;
    battery_off_ = battery_off_ || battery;
    if (sd_.state() == SdState::Exported)
        sd_.unexport(false, true);
    sd_.abort();
    keep_.cancel();
    power_go();
}

bool Sys::take(SysEvent& e)
{
    if (ev_.empty())
        return false;
    e = ev_.front();
    ev_.pop_front();
    return true;
}

}
