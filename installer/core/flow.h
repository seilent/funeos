#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "adbkey.h"
#include "backup.h"
#include "clock.h"
#include "gates.h"
#include "journal.h"
#include "log.h"
#include "release.h"
#include "slots.h"
#include "stock.h"
#include "unit.h"
#include "usb.h"

namespace fd::inst {

class Adb;
class Fastboot;

enum class Ask { Erase, NoInternal, NoParts, Unreadable, Restore, Relock };
enum class PartSet { All, NoStock, None };

const char* part_set_name(PartSet p);
bool part_set_parse(const std::string& s, PartSet& p);

struct Choices {
    bool internal = true;
    PartSet parts = PartSet::All;
    std::string folder;
};

class Ui {
public:
    virtual ~Ui() = default;
    virtual void gate(Gate g, const std::string& text) = 0;
    virtual void say(const std::string& line) = 0;
    virtual bool ask(Ask a, const std::string& text) = 0;
    virtual bool choose(Choices& c, const std::vector<std::string>& notes) = 0;
    virtual bool cancelled() = 0;
    virtual void tick() {}
    virtual void driver(const UsbDevice&) {}
};

enum class Outcome { Done, Stopped, Cancelled, Failed };

const char* outcome_name(Outcome o);

struct FlowResult {
    Outcome outcome = Outcome::Failed;
    std::string code, text, state;
};

struct FlowIo {
    Transport& usb;
    Clock& clock;
    Log& log;
    const AdbKey& key;
    const StockTable& stock;
    Ui& ui;
    const Release* release = nullptr;
    std::string data, folder, gpt_file, dev_boot_stock, version = "dev";
    std::function<uint64_t(const std::string&)> free;
};

std::string default_folder(const std::string& serial);

struct Seen {
    std::string state;
    UsbDevice dev;
    UnitKind kind = UnitKind::None;
};

class WatchedUsb : public Transport {
public:
    explicit WatchedUsb(Transport& t) : t_(t) {}
    int lost = 0;
    std::vector<UsbDevice> list() override { return t_.list(); }
    UsbError open(const std::string& id) override { return seen(t_.open(id)); }
    UsbError claim(uint8_t iface) override { return seen(t_.claim(iface)); }
    UsbError bulk_out(uint8_t ep, const void* data, size_t n, unsigned timeout_ms) override
    {
        return seen(t_.bulk_out(ep, data, n, timeout_ms));
    }
    UsbError bulk_in(uint8_t ep, void* data, size_t cap, size_t& got, unsigned timeout_ms) override
    {
        return seen(t_.bulk_in(ep, data, cap, got, timeout_ms));
    }
    void close() override { t_.close(); }

private:
    UsbError seen(UsbError e)
    {
        if (e == UsbError::NoDevice)
            lost++;
        return e;
    }

    Transport& t_;
};

class Flow {
public:
    explicit Flow(FlowIo& io) : io_(io), usb_(io.usb) {}
    FlowResult install();
    FlowResult restore(const std::string& how);
    const std::string& serial() const { return serial_; }
    const Journal& journal() const { return j_; }
    const std::vector<std::string>& reads() const { return reads_; }
    const std::string& folder() const { return folder_; }

private:
    struct Step {
        int kind = 0;
        uint64_t ms = 0;
        FlowResult res;
    };

    struct StockProps {
        std::string model, version, slot, serial, locked, oem;
    };

    FlowResult run();
    Seen look();
    Step dispatch(const Seen& s);
    Step wait_state(const Seen& s);
    bool bind(const std::string& serial, std::string& why);
    bool begin(bool funeos, const std::string& mode);
    Step unstarted(const std::string& mode);
    Step journal_failed();
    void end_cleanup();
    bool lost() const { return usb_.lost != lost_at_; }
    Step reconnect();
    bool waited(const std::string& what, uint64_t ms);

    Step again(uint64_t ms = 1000);
    Step now();
    Step stop(const std::string& code, const std::string& text);
    Step fail(const std::string& text);
    Step soft_fail(const std::string& text);
    Step done(const std::string& key);
    Step cancelled();
    void show(Gate g, const std::vector<std::string>& args = {});
    void present(Gate g, const std::string& text);
    void wait_line(const std::string& text);
    void note(const std::string& text);
    void none_line(const std::string& text);
    void nap(uint64_t ms);
    std::string state_name() const;

    bool adb_up(const Seen& s, Adb& a, Step& w, bool auth);
    bool adb_ours(Adb& a, const Seen& s);
    bool fb_ours(Fastboot& fb, const Seen& s, Step& w);
    Step power_off();
    Step desync(Fastboot& fb, const std::string& what, bool flush);
    Step leave_fastboot(Fastboot& fb);
    Step leave_blocked(Fastboot& fb);
    bool gone(const std::string& id);
    bool fb_blocked() const;
    int64_t flash_until() const;
    void seen_outside();
    Step open_failed(UsbError e, const UsbDevice& d);
    void no_driver(const UsbDevice& d);
    StockProps props(Adb& a);
    Orientation recorded() const;
    bool flash_done() const;
    bool after_wipe() const;
    std::string unix_text();
    std::string model() const;
    const StockModel* rows() const;

    Step stock_step(const Seen& s);
    Step preflight(Adb& a, const StockProps& p, const Orientation& run);
    Step fastboot_step(const Seen& s);
    Step busy_unlock(Fastboot& fb, const Seen& s);
    Step unlock(Fastboot& fb, const Orientation& o);
    Step flash_f(Fastboot& fb, const Orientation& o);
    bool write(Fastboot& fb, const std::string& part, const std::string& data, Step& w);
    bool allowed(const std::string& part) const;
    Step funeos_step(const Seen& s);
    Step noadb_step(const Seen& s);
    Step recovery_menu(Adb& a, bool fastboot_needed);
    Step setup_step(Adb& a, const Orientation& o);
    Step parts_step(Adb& a, const Orientation& o, bool live_gpt);
    Step finish(Adb& a, const Orientation& o);
    Step reinstall(Adb& a, const Orientation& o);
    bool crash_net(Adb& a, Step& w);
    Step to_fastboot(Adb& a);
    bool unit_lock(Adb& a, Step& w);
    void unit_unlock(Adb& a);
    Step parts_run(Adb& a, const Orientation& o, bool live_gpt);
    bool pull_gpt(Adb& a);
    std::string push_upt(Adb& a, Step& w);
    std::string readback(Adb& a, const Orientation& o, bool& lost);

    Step restore_dispatch(const Seen& s);
    Step r1_step(const Seen& s);
    Step r2_step(const Seen& s);
    Step r3_step(const Seen& s);
    Step r2_fastboot(Fastboot& fb, const Orientation& o);
    Step r3_funeos(Adb& a, const Orientation& o);
    Step r3_fastboot(Fastboot& fb, const Orientation& o);
    Step lock_wait(Fastboot& fb, const Seen& s);
    std::string gpt_source(std::string& data);

    FlowIo& io_;
    WatchedUsb usb_;
    int lost_at_ = 0;
    std::map<std::string, uint64_t> waits_;
    uint64_t none_since_ = 0, noadb_at_ = 0;
    bool usb_noted_ = false;
    Journal j_;
    std::string want_, kind_, serial_, folder_, run_id_, gate_text_, none_;
    Gate gate_ = Gate::None;
    bool bound_ = false, seen_ = false, oem_wait_ = false, end_cleared_ = false, relock_checked_ = false;
    std::vector<std::string> reads_;
    std::vector<DeviceFile> walk_;
    bool walked_ = false, hb_moved_ = false, props_seen_ = false;
    std::string hb_, lock_owner_, unread_id_, boot_, pid_, net_;
    uint64_t hb_at_ = 0, progress_at_ = 0, alive_at_ = 0, beat_at_ = 0, polled_at_ = 0, read_at_ = 0;
    int soft_ = 0, unread_ = 0, unanswered_ = 0, props_empty_ = 0, left_blocked_ = 0, boots_ = 0;
};

}
