#include <algorithm>

#include "adb.h"
#include "evidence.h"
#include "fastboot.h"
#include "flow.h"
#include "gpt.h"
#include "ops.h"
#include "os.h"

#include "../../player/lib/instwords.h"
#include "../../player/lib/md5.h"

namespace fd::inst {

namespace {

std::string file_md5(const std::string& data)
{
    Md5 m;
    m.update(data.data(), data.size());
    return m.hex();
}

constexpr int64_t kLockWaitS = (int64_t)(kFbUnlockMs / 1000) + 300;
constexpr uint64_t kRebootGoneMs = 15000, kStartScreenMs = 60000;

}

Flow::Step Flow::restore_dispatch(const Seen& s)
{
    if (kind_ == "r1")
        return r1_step(s);
    if (kind_ == "r2")
        return r2_step(s);
    return r3_step(s);
}

Flow::Step Flow::r1_step(const Seen& s)
{
    if (s.kind == UnitKind::StockMtp || s.kind == UnitKind::StockAdb) {
        if (!j_.has("restore_asked"))
            return stop("not_funeos", "Android runs on the player. If funeOS is on it too, start the player into "
                                      "funeOS, then " + rerun_word() + ".");
        Orientation o = recorded();
        j_.add("done", unix_text());
        if (o.valid())
            j_.add("kept", "done " + o.text() + " " + unix_text());
        return done("done");
    }
    if (s.kind == UnitKind::StockRecovery) {
        show(Gate::Wipe);
        return again();
    }
    if (s.kind == UnitKind::Fastboot) {
        Fastboot fb(usb_, io_.clock, io_.log);
        UsbError e = fb.open(s.dev, false, serial_);
        if (e != UsbError::Ok)
            return open_failed(e, s.dev, fb.open_step());
        opened();
        Step w = again();
        if (!fb_ours(fb, s, w))
            return w;
        std::string loader = "The player went back to its bootloader. " + upper_first(io_.ui.install_funeos()) +
                             " to finish the install, then " + rerun_word() + ".";
        bool cut = j_.has("from_install");
        if (cut && j_.has("r1_reboot"))
            return stop("in_loader", loader);
        if (cut && !j_.add("r1_reboot", unix_text()))
            return journal_failed();
        fb.reboot();
        fb.close();
        if (cut && !gone(s.dev.id, kRebootGoneMs))
            return stop("in_loader", loader);
        return w;
    }
    Adb a(usb_, io_.clock, io_.log);
    Step w;
    if (!adb_up(s, a, w, false))
        return w;
    std::string cmdline;
    sh_cat(a, "/proc/cmdline", cmdline);
    if (cmdline_value(cmdline, "androidboot.mode") == "charger") {
        show(Gate::Charger);
        return again();
    }
    Orientation f = Orientation::funeos_on(cmdline_value(cmdline, "androidboot.slot_suffix"));
    if (!recorded().valid() && f.valid())
        j_.add("orientation", f.text());
    if (!cmdline_has(cmdline, "skip_initramfs")) {
        RecView v = rec_view(a);
        if (!v.read)
            return fail(misc_words(v));
        if (v.record && v.kind == instwords::kInstall)
            return stop("not_installed", kStopNotYet);
        show(Gate::RecMenu);
        return again();
    }
    std::string mode = trimmed(sh_text(a, "cat " + run_file("funeos.mode")));
    if (mode != "normal")
        return mode_hold(a, mode);
    mode_seen(mode);
    if (!j_.has("restore_asked")) {
        if (!io_.ui.ask(Ask::Restore, "Restore Android with its original storage. funeOS's data on the internal "
                                      "storage is erased, music included. Go on?"))
            return cancelled();
        if (!unit_lock(a, w))
            return w;
        sh_ok(a, "rm -f " + run_file("funeos.restore.end"));
        unit_unlock(a);
        if (!j_.add("restore_asked", unix_text()))
            return journal_failed();
    }
    none_line(std::string(kWipePrompt) + " " + kDarkScreen);
    show(Gate::RestoreUnit);
    return again();
}

std::string Flow::gpt_source(std::string& data)
{
    std::vector<std::string> paths = {path_join(path_join(unit_dir(io_.data, key_), "gpt"), "gpt-primary-34.img"),
                                      path_join(path_join(folder_, "gpt"), "gpt-primary-34.img")};
    if (other_set_)
        paths.push_back(path_join(path_join(io_.folder, "gpt"), "gpt-primary-34.img"));
    if (!io_.gpt_file.empty())
        paths.insert(paths.begin(), io_.gpt_file);
    for (const std::string& p : paths)
        if (read_file(p, data, kReadMax, p == io_.gpt_file ? Link::Follow : Link::Refuse))
            return p;
    return "";
}

Flow::Step Flow::r2_step(const Seen& s)
{
    if (s.kind == UnitKind::StockMtp || s.kind == UnitKind::StockAdb) {
        if (!j_.has("gpt_written"))
            return stop("android_runs", "Android runs on the player. If funeOS is on it too, start the player into "
                                        "funeOS or its recovery menu, then " + rerun_word() + ".");
        Orientation o = recorded();
        j_.add("done", unix_text());
        if (o.valid())
            j_.add("kept", "done " + o.text() + " " + unix_text());
        return done("done");
    }
    if (s.kind == UnitKind::StockRecovery) {
        show(Gate::Wipe);
        return again();
    }
    if (s.kind == UnitKind::Funeos) {
        Adb a(usb_, io_.clock, io_.log);
        Step w;
        if (!adb_up(s, a, w, false))
            return w;
        std::string cmdline, conf;
        sh_cat(a, "/proc/cmdline", cmdline);
        if (cmdline_value(cmdline, "androidboot.mode") == "charger") {
            show(Gate::Charger);
            return again();
        }
        std::string slot = cmdline_value(cmdline, "androidboot.slot_suffix");
        Orientation f = Orientation::funeos_on(slot);
        if (!cmdline_has(cmdline, "skip_initramfs") && sh_cat(a, "/etc/funeos/ab.conf", conf) &&
            conf.find("own=stock") != std::string::npos)
            f = Orientation::stock_on(slot);
        if (!f.valid())
            return fail("funeOS reports no active system.");
        if (recorded() != f)
            j_.add("orientation", f.text());
        Step mw;
        if (cmdline_has(cmdline, "skip_initramfs") && !model_check(a, mw))
            return mw;
        drop(Gate::ToFastboot);
        RecView v = rec_view(a);
        if (!v.read)
            return fail(misc_words(v));
        if (v.record && v.kind == instwords::kInstall)
            return stop("not_installed", kStopNotYet);
        if (!screen_asked_) {
            std::string out;
            int rc = -1;
            bool ran = false;
            wait_line("Restoring Sony's boot logo.");
            for (int i = 0; i < 2 && (!ran || rc > 2) && rc != 64; i++)
                ran = sh(a, "funeos-abrefill bootscreen stock", out, rc, kStartScreenMs);
            for (const std::string& l : lines_of(out))
                io_.log.line("start screen: " + l);
            if (lost())
                return reconnect();
            if (!j_.add("start_screen", ran ? std::to_string(rc) : "unread"))
                return journal_failed();
            screen_asked_ = true;
        }
        if (!j_.has("r2_seen"))
            j_.add("r2_seen", unix_text());
        return to_fastboot(a);
    }
    Orientation o = recorded();
    if (!o.valid())
        o = Orientation::parse(j_.kept("orientation"));
    Fastboot fb(usb_, io_.clock, io_.log);
    UsbError e = fb.open(s.dev, false, serial_);
    if (e != UsbError::Ok)
        return open_failed(e, s.dev, fb.open_step());
    opened();
    screen_asked_ = false;
    Step w;
    if (!fb_ours(fb, s, w))
        return w;
    if (fb_blocked())
        return leave_blocked(fb);
    drop(Gate::PowerOff);
    if (!o.valid()) {
        if (r2_kicked_) {
            fb.close();
            return stop("loader_again",
                        "The player went back to its bootloader after a restart, and no funeOS system is on record. "
                        "Start the player into funeOS or its recovery menu, then " + rerun_word() + ".");
        }
        io_.log.line("r2: no orientation on record in the bootloader, fastboot reboot");
        if (!leave_loader(fb))
            return power_off();
        r2_kicked_ = true;
        none_line("The player is restarting.");
        return again();
    }
    if (!recorded().valid())
        j_.add("orientation", o.text());
    if (handed_last() && !j_.has("r2_seen") && !j_.has("r2_reboot") && !j_.has("gpt_written")) {
        j_.add("r2_reboot", unix_text());
        none_line(kAfterWrites);
        fb.reboot();
        fb.close();
        return again();
    }
    return r2_fastboot(fb, o);
}

Flow::Step Flow::r2_fastboot(Fastboot& fb, const Orientation& o)
{
    bool ok = false;
    if (j_.has("gpt_written")) {
        if (!j_.has("r2_active")) {
            FbReply r = fb.set_active(o.s_slot());
            if (r.status == FbStatus::Bad && r.text == "avb IO error")
                return fail("The player's bootloader could not make Android active (set_active, avb IO error).");
            if (r.status == FbStatus::Bad || r.status == FbStatus::Data)
                return desync(fb, "set_active:" + o.s_slot() + ": " + fb_reply_text(r), false);
            if (r.status == FbStatus::Fail)
                return fail("The player's bootloader refused to make Android active (" + journal_shown(r.text) +
                            ").");
            if (!r.ok())
                return fb_fault(fb);
            FbReply c = fb.getvar("current-slot");
            if (!c.ok() || slot_index(c.text) != o.s())
                return fb.tainted() ? fb_fault(fb)
                                    : fail("Android is not active after the switch (" + o.s_slot() +
                                           ": the bootloader reads " + journal_shown(fb_reply_text(c)) + ").");
            j_.add("r2_active");
        }
        none_line(std::string(kWipePrompt) + " " + kDarkScreen);
        fb.reboot();
        fb.close();
        return again();
    }
    std::string data, src = gpt_source(data);
    bool other = other_set_ && src == path_join(path_join(io_.folder, "gpt"), "gpt-primary-34.img");
    if (src.empty())
        return stop("no_gpt", "This computer has no backup of the player's original partition table. Copy "
                              ".funeos/a105-gpt/gpt-primary-34.img from the player's microSD card, then start the "
                              "installer with --gpt and that file.");
    GptTable t;
    std::string why = gpt_parse(data, t);
    const StockModel* m = rows();
    if (model().empty()) {
        io_.log.line("rows: no model on record, the table is checked against every model's part rows");
        if (!j_.has("r2_model_note") && j_.add("r2_model_note", "yes"))
            note("This computer has no record of the player's model, so the partition table is checked against the "
                 "one all NW-A105 models share.");
        for (const StockModel& s : io_.stock.models)
            if (why.empty())
                why = gpt_stock_check(t, s);
        if (io_.stock.models.empty())
            why = "there is no data for this NW-A105 model";
    } else {
        if (why.empty() && m)
            why = gpt_stock_check(t, *m);
        if (!m)
            why = "there is no data for this NW-A105 model";
    }
    if (!why.empty() && other)
        return stop("gpt", "The partition table in " + src + " is from another player's backup. The table is not an "
                                                             "original table for this player's model (" + why + ").");
    if (!why.empty())
        return stop("gpt", "The partition table in " + src + " is not the player's original one (" + why + ").");
    if (fb_var(fb, "unlocked", ok) != "yes")
        return fb.tainted() ? fb_fault(fb)
                            : stop("locked", "The player's bootloader is locked. This restore needs it unlocked.");
    const GptEntry* ud = t.find("userdata");
    uint64_t all = 0, have = 0, kept = 0;
    if (!ud || !part_bytes(fb, "all", all))
        return fb.tainted() ? fb_fault(fb) : fail("The player's bootloader did not report the disk size.");
    if (ud->last > all / kSector - 34)
        return stop("gpt", "The partition table in " + src + " is larger than this player's disk.");
    uint64_t ud_bytes = (ud->last - ud->first + 1) * kSector;
    bool same = !part_bytes(fb, "funeos", kept);
    if (fb.tainted())
        return fb_fault(fb);
    for (const GptEntry& e : t.parts) {
        if (e.name == "userdata")
            continue;
        if (!part_bytes(fb, e.name, have) || have != (e.last - e.first + 1) * kSector)
            return fb.tainted() ? fb_fault(fb)
                                : stop("gpt", "The player's " + e.name + " partition differs from the table in " +
                                                  src + ".");
    }
    if (!part_bytes(fb, "userdata", have) || (same ? have != ud_bytes : have > ud_bytes))
        return fb.tainted() ? fb_fault(fb)
                            : stop("gpt", "The player's data partition differs from the table in " + src + ".");
    std::string text = other ? "The backup in " + io_.folder + " is from another player. You put its partition "
                                                               "table on this player."
                             : std::string("Put back the player's original partition table.");
    if (!io_.ui.ask(Ask::Restore, text + " funeOS's data and Android's storage are erased, music included. " +
                                      kKeepConnected + " Go on?")) {
        std::string logo = j_.get("start_screen");
        j_.add("start_screen", "stopped");
        Step s = cancelled();
        if (logo == "0" || logo == "4")
            s.res.state = kStartScreenSony;
        s.res.state = !gone(fb.id(), 0) && leave_loader(fb)
                          ? "The player is restarting. " + s.res.state
                          : s.res.state + " If the player does not restart, hold the power key until it does.";
        return s;
    }
    wait_line(kKeepConnected);
    Step w;
    if (j_.get("start_screen") != "0" && !(j_.has("sony_parts") && !j_.later("start_screen", "sony_parts"))) {
        std::string left;
        if (!put_sony_logo(fb, left, w))
            return w;
        if (!left.empty())
            note(left);
        if (!j_.add("sony_parts", left.empty() ? "logo" : "no logo"))
            return journal_failed();
    }
    if (!same) {
        std::string head(kUserdataHead, '\0');
        if (!write(fb, "userdata", head, w))
            return w;
    }
    if (!write(fb, "gpt", data, w))
        return w;
    if (part_bytes(fb, "funeos", kept) || !part_bytes(fb, "userdata", have) || have != ud_bytes)
        return fb.tainted() ? fb_fault(fb) : fail("The partition table did not read back after the write.");
    j_.add("gpt_written", file_md5(data));
    j_.copy();
    return now();
}

Flow::Step Flow::r3_step(const Seen& s)
{
    if (s.kind == UnitKind::StockMtp || s.kind == UnitKind::StockAdb) {
        if (j_.has("locked")) {
            Orientation o = recorded();
            j_.add("full_stock_restored", unix_text());
            if (o.valid())
                j_.add("kept", "full_stock_restored " + o.text() + " " + unix_text());
            return done("full_stock_restored");
        }
        if (!j_.has("end_written"))
            return stop("not_funeos",
                        "Android already runs on the player. Relocking the bootloader starts from funeOS.");
        if (s.kind == UnitKind::StockMtp) {
            show(Gate::AndroidSetup);
            return again();
        }
        Adb a(usb_, io_.clock, io_.log);
        Step w;
        if (!adb_up(s, a, w, true))
            return w;
        none_line(kToLoader);
        a.reboot_bootloader();
        return again();
    }
    if (s.kind == UnitKind::StockRecovery) {
        show(Gate::Wipe);
        return again();
    }
    if (s.kind == UnitKind::Fastboot) {
        Orientation o = recorded();
        bool busy = journal_lock_running(j_);
        Fastboot fb(usb_, io_.clock, io_.log);
        UsbError e = fb.open(s.dev, busy, serial_);
        if (e != UsbError::Ok)
            return open_failed(e, s.dev, fb.open_step());
        opened();
        if (busy)
            return lock_wait(fb, s);
        Step w;
        if (!fb_ours(fb, s, w))
            return w;
        if (fb_blocked())
            return leave_blocked(fb);
        drop(Gate::PowerOff);
        if (!o.valid()) {
            fb.reboot();
            fb.close();
            return again();
        }
        return r3_fastboot(fb, o);
    }
    Adb a(usb_, io_.clock, io_.log);
    Step w;
    if (!adb_up(s, a, w, false))
        return w;
    std::string cmdline;
    sh_cat(a, "/proc/cmdline", cmdline);
    if (cmdline_value(cmdline, "androidboot.mode") == "charger") {
        show(Gate::Charger);
        return again();
    }
    std::string slot = cmdline_value(cmdline, "androidboot.slot_suffix"), conf;
    Orientation f = Orientation::funeos_on(slot);
    if (!cmdline_has(cmdline, "skip_initramfs") && sh_cat(a, "/etc/funeos/ab.conf", conf) &&
        conf.find("own=stock") != std::string::npos)
        f = Orientation::stock_on(slot);
    if (!f.valid())
        return fail("funeOS reports no active system.");
    if (!recorded().valid())
        j_.add("orientation", f.text());
    else if (recorded() != f)
        return fail("funeOS runs from the partitions this computer recorded as Android's.");
    if (!cmdline_has(cmdline, "skip_initramfs")) {
        RecView v = rec_view(a);
        if (!v.read)
            return fail(misc_words(v));
        if (v.record && v.kind == instwords::kInstall)
            return stop("not_installed", kStopNotYet);
        show(Gate::RecMenu);
        return again();
    }
    Step mw;
    if (!model_check(a, mw))
        return mw;
    return r3_funeos(a, f);
}

Flow::Step Flow::r3_funeos(Adb& a, const Orientation& o)
{
    std::string mode = trimmed(sh_text(a, "cat " + run_file("funeos.mode")));
    if (mode != "normal")
        return mode_hold(a, mode);
    mode_seen(mode);
    if (!io_.dev_boot_stock.empty() && !release_build() && !j_.has("dev_boot"))
        return to_fastboot(a);
    const StockModel* m = rows();
    if (!m || m->relock.empty())
        return stop("rows", "The bootloader of this NW-A105 model cannot be relocked.");
    if (!relock_checked_) {
        wait_line("Checking Android on the player. This takes a few minutes.");
        std::string boot = sh_text(a, "cat /proc/sys/kernel/random/boot_id");
        StockCheck c = check_stock_slot(a, *m, o, true, [&] { return io_.ui.cancelled(); });
        for (const std::string& l : c.reads)
            io_.log.line("stock read " + l);
        if (io_.ui.cancelled())
            return cancelled();
        if (!c.read_ok)
            io_.log.line("stock read failed " + c.why);
        if (boot.empty())
            io_.log.line("stock read failed boot_id");
        if (!c.unread.empty())
            j_.add("relock_rows", "unread " + c.unread);
        if (!c.read_ok || boot.empty() || !c.unread.empty())
            return fail(fill(kAndroidUnread, {io_.ui.retry(want_ == "install")}));
        if (c.old_form && !c.mismatch.empty())
            return stop("relock_old",
                        fill(kStopRelockOld, {upper_first(io_.ui.install_funeos()), io_.ui.restore_locked()}));
        if (!c.mismatch.empty()) {
            io_.log.line("relock_rows differ " + c.mismatch);
            j_.add("relock_rows", "differ " + c.mismatch);
            return stop("relock_row", fill(kStopRelockPart, {io_.ui.restore_android()}));
        }
        relock_checked_ = true;
        relock_boot_ = boot;
        j_.add("relock_rows", "ok");
    }
    if (!j_.has("relock_asked")) {
        if (!io_.ui.ask(Ask::Relock, "This erases funeOS's data and Android's storage, music included, then relocks "
                                     "the player's bootloader with Sony's Android. Go on?"))
            return cancelled();
        if (!j_.add("relock_asked", unix_text()))
            return journal_failed();
    }
    Step w;
    if (!unit_lock(a, w))
        return w;
    std::string boot = sh_text(a, "cat /proc/sys/kernel/random/boot_id"), t = sh_text(a, "date +%s");
    if (!boot.empty() && boot != relock_boot_) {
        unit_unlock(a);
        io_.log.line("boot_id " + boot + " differs from the relock check's " + relock_boot_ + ", checking again");
        relock_checked_ = false;
        return again();
    }
    bool set = !boot.empty() && !t.empty() && put_text(a, run_file("funeos.restore.end"), {"fastboot " + boot + " " + t});
    unit_unlock(a);
    if (!set)
        return fail("The player did not get ready to restart into its bootloader.");
    if (!j_.has("end_written"))
        j_.add("end_written", unix_text());
    none_line(kToLoader);
    show(Gate::RestoreUnit);
    return again();
}

Flow::Step Flow::r3_fastboot(Fastboot& fb, const Orientation& o)
{
    bool ok = false;
    Step w;
    if (!io_.dev_boot_stock.empty() && !release_build() && !j_.has("dev_boot")) {
        std::string data;
        const StockModel* m = rows();
        const StockRelock* b = m ? m->relock_row("boot") : nullptr;
        if (!b || !read_file(io_.dev_boot_stock, data, b->bytes, Link::Follow) || data.size() != b->bytes ||
            file_md5(data) != b->md5)
            return stop("dev_boot", "The file is not this model's stock boot image.");
        FbReply c = fb.getvar("current-slot");
        FbReply u = c.ok() && slot_index(c.text) == o.f() ? fb.getvar("slot-unbootable:" + o.f_slot()) : FbReply();
        if (fb.tainted())
            return fb_fault(fb);
        if (!c.ok())
            return slot_state("current-slot: " + fb_reply_text(c));
        if (slot_index(c.text) == o.f() && !u.ok())
            return slot_state("slot-unbootable:" + o.f_slot() + ": " + fb_reply_text(u));
        if (slot_index(c.text) != o.f() || u.text != "no")
            return fail("The funeOS copy is not the active one.");
        if (!write(fb, o.s_part("boot"), data, w))
            return w;
        j_.add("dev_boot", unix_text());
        fb.reboot();
        fb.close();
        return again();
    }
    if (j_.has("locked")) {
        fb.reboot();
        fb.close();
        return again();
    }
    if (!j_.has("end_written")) {
        fb.reboot();
        fb.close();
        return again();
    }
    uint64_t kept = 0;
    bool split = part_bytes(fb, "funeos", kept);
    if (fb.tainted())
        return fb_fault(fb);
    if (split) {
        fb.reboot();
        fb.close();
        return again();
    }
    r3_back_ = true;
    if (j_.has("lock_start") && fb_var(fb, "unlocked", ok) == "no") {
        j_.add("lock_done", unix_text());
        j_.add("locked", unix_text());
        none_line(std::string(kWipePrompt) + " " + kDarkScreen);
        fb.reboot();
        fb.close();
        return again();
    }
    if (fb.tainted())
        return fb_fault(fb);
    if (!relock_checked_)
        return stop("relock_run", "The relock checks run in funeOS, and the installer was restarted after the player "
                                  "left funeOS. " + upper_first(io_.ui.install_funeos()) + " again, then " +
                                      io_.ui.restore_locked() + ".");
    if (fb_var(fb, "unlocked", ok) != "yes")
        return fb.tainted() ? fb_fault(fb) : fail("The player's bootloader is already locked.");
    if (fb_ability(fb.unlock_ability()) != 1)
        return fb.tainted() ? fb_fault(fb)
                            : stop("ability", "The player's bootloader does not allow locking or unlocking now.");
    SlotVars s = slot_vars(fb, o.s());
    if (fb.tainted())
        return fb_fault(fb);
    reads_.push_back("stock slot successful " + s.successful + " tries " + std::to_string(s.tries) + " unbootable " +
                     s.unbootable);
    if (!s.ok && !s.why.empty())
        return slot_state(s.why);
    if (!s.ok || s.unbootable != "no")
        return stop("fallback", "Android is marked as not bootable, so the bootloader was not locked.");
    uint64_t vbs = 0;
    if (!part_bytes(fb, o.f_part("vbmeta"), vbs))
        return fb.tainted() ? fb_fault(fb)
                            : fail("The player's bootloader did not report the size of " + o.f_part("vbmeta") + ".");
    std::string zero(std::min<uint64_t>(kVbmetaZero, vbs), '\0');
    if (!write(fb, o.f_part("vbmeta"), zero, w))
        return w;
    j_.add("vbmeta_zero", unix_text());
    wait_line(kLocking);
    if (!j_.add("lock_start", unix_text()))
        return journal_failed();
    FbReply r = fb.flashing_lock();
    if (r.status == FbStatus::Fail) {
        j_.add("lock_done", "no " + unix_text());
        return stop("lock", "The player refused the relock (" + journal_shown(r.text) + ").");
    }
    if (r.status == FbStatus::Timeout)
        return again();
    if (r.status == FbStatus::OutTimeout) {
        j_.add("lock_done", "no " + unix_text());
        return fb_fault(fb);
    }
    if (r.status == FbStatus::Usb)
        return fb_fault(fb);
    if (!r.ok())
        return fail("The player's bootloader gave an unexpected answer to the relock (" +
                    journal_shown(r.status == FbStatus::Data ? "DATA" + r.text : r.text) +
                    "). The bootloader may still be locking. Leave it on and connected, then " + rerun_word() + ".");
    bool locked = fb_var(fb, "unlocked", ok) == "no";
    j_.add("lock_done", (locked ? std::string() : std::string("no ")) + unix_text());
    if (fb.tainted())
        return fb_fault(fb);
    if (!locked)
        return fail("The relock did not take effect (the bootloader reads unlocked).");
    j_.add("locked", unix_text());
    none_line(std::string(kWipePrompt) + " " + kDarkScreen);
    fb.reboot();
    fb.close();
    return again();
}

Flow::Step Flow::lock_wait(Fastboot& fb, const Seen& s)
{
    fb.drain();
    bool ok = false;
    std::string v = fb_var(fb, "unlocked", ok);
    if (ok && v.empty()) {
        fb.drain();
        v = fb_var(fb, "unlocked", ok);
    }
    if (!ok) {
        if (io_.clock.unix_s() - journal_time(j_.get("lock_start")) < kLockWaitS) {
            wait_line(kLocking);
            return again();
        }
        j_.add("lock_done", "lost " + unix_text());
        return power_off();
    }
    Step w;
    if (!fb_ours(fb, s, w))
        return w;
    j_.add("lock_done", (v == "no" ? std::string() : std::string("no ")) + unix_text());
    if (v != "no")
        return fail("The relock did not take effect (the bootloader reads unlocked).");
    j_.add("locked", unix_text());
    none_line(std::string(kWipePrompt) + " " + kDarkScreen);
    fb.reboot();
    fb.close();
    return again();
}

}
