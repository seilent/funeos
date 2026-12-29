#pragma once
#include <memory>
#include <string>
#include <sys/types.h>
#include <thread>
#include <utility>

#include "../board/board.h"

namespace fd {

class ChargeOps {
public:
    virtual ~ChargeOps() {}
    virtual bool exists() = 0;
    virtual int select_read(int reg) = 0;
    virtual bool put(const char* s) = 0;
    virtual int param() = 0;
    virtual int cell_mv() = 0;
    virtual bool mark_read(std::string* side) = 0;
    virtual bool mark_write(const char* side) = 0;
    virtual bool mark_clear() = 0;
};

using WriteFn = ssize_t (*)(int, const void*, size_t);

class AxpOps : public ChargeOps {
public:
    AxpOps(const std::string& reg, const std::string& param, const std::string& mark, const std::string& cell,
           WriteFn w = nullptr);
    bool exists() override;
    int select_read(int reg) override;
    bool put(const char* s) override;
    int param() override;
    int cell_mv() override;
    bool mark_read(std::string* side) override;
    bool mark_write(const char* side) override;
    bool mark_clear() override;

private:
    std::string reg_, param_, mark_, cell_;
    WriteFn write_;
};

const char* charge_string(const char* s);
const char* charge_code_string(int code);
int charge_param_code(int mv);
bool axp_parse(const std::string& line, int reg, int* v);
bool axp192_parse(const std::string& line, int reg, int* v);
int axp192_read(const std::string& path, int reg);
bool axp192_limit(const std::string& path, bool on);
bool charge_mark_read(const std::string& path, std::string* side);
bool charge_mark_write(const std::string& path, const char* side);
bool charge_mark_clear(const std::string& path);

class Charge {
public:
    enum class Side { none, held, restart };

    explicit Charge(ChargeOps& ops) : ops_(ops) {}
    void probe();
    void start(bool cable);
    void set(bool on, bool cable);
    void cable(bool cable);
    void poll(bool cable);
    bool rest();
    void leave(bool pmu_on);
    bool available() const { return avail_; }
    bool active() const { return avail_ && on_; }
    bool done() const { return avail_ && on_ && (done_ || side_ == Side::held); }
    bool stopped() const { return stopped_; }
    bool marked() const { return side_ != Side::none || clear_ || owed_; }

private:
    void find();
    void check(bool cable, bool start);
    void enforce(int code, int state, bool start);
    void follow(bool cable);
    void held();
    void watch();
    void decide();
    bool hold(int t);
    bool stop18();
    void giveup();
    void release();
    void restart(int code);
    void resume(int r, bool cable);
    void off(int r);
    bool close();
    void unmark();
    bool mark(const char* side);
    void restore();
    int read_target();
    int sel(int reg);
    int cell();
    int r18();
    int w18(bool on);
    bool write(int code);
    void failed(const char* s, const char* why);
    void reset();
    void begin();
    void logcheck();

    ChargeOps& ops_;
    Side side_ = Side::none;
    int stock_ = 0, target_ = 0, last_ = -1, fails_ = 0, wait_ = 0, cell_ = -1, said18_ = -2, said01_ = -2;
    int seen64_ = -1, seen01_ = -1, seen18_ = -1, seencell_ = -1, blind_ = 0;
    bool started_ = false, avail_ = false, on_ = false, done_ = false, stopped_ = false, found_ = false, clear_ = false;
    bool owed_ = false;
    bool bad_logged_ = false, zero_logged_ = false, said_cell_ = false, said_mark_ = false;
};

class SpeedOps {
public:
    virtual ~SpeedOps() {}
    virtual bool exists() = 0;
    virtual int read() = 0;
    virtual bool put(const char* s) = 0;
};

class FileSpeedOps : public SpeedOps {
public:
    explicit FileSpeedOps(const std::string& path, WriteFn w = nullptr);
    bool exists() override;
    int read() override;
    bool put(const char* s) override;

private:
    std::string path_;
    WriteFn write_;
};

class BoardSpeedOps : public FileSpeedOps {
public:
    BoardSpeedOps(const std::string& path, const std::string& reg) : FileSpeedOps(path), reg_(reg) {}
    int read() override;

private:
    std::string reg_;
};

std::string speed_string(int ma);
int speed_parse(const std::string& s);

constexpr int64_t kChargeRestMs = 8000;

class ChargeSpeed {
public:
    explicit ChargeSpeed(SpeedOps& ops) : ops_(ops) {}
    void probe();
    void start();
    void set(int ma);
    bool due();
    void leave();
    void poll();
    bool available() const { return avail_; }

private:
    static constexpr int64_t kAgainMs = 10000;
    void write(int ma);
    void apply();

    SpeedOps& ops_;
    int64_t again_ = 0, rest_ = 0;
    int pref_ = board::kChargeFastMa;
    bool started_ = false, avail_ = false;
};

class ChargeCare {
public:
    ChargeCare(const std::string& path, const std::string& status, const std::string& cell)
        : path_(path), status_(status), cell_(cell)
    {
    }
    void start();
    void set(bool on);
    void poll(bool cable);
    void follow(int64_t now, bool full, int mv);
    bool available() const { return avail_; }
    bool full() const { return full_; }

private:
    static constexpr int64_t kLowMs = 60000, kAgainMs = 600000;
    bool put(bool on, std::string& got);
    void apply();
    std::string word();

    std::string path_, status_, cell_;
    int64_t low_at_ = 0, again_at_ = 0;
    int low_mv_ = 0;
    bool owed_ = false;
    bool started_ = false, avail_ = false, on_ = false, full_ = false;
};

class ChargeStop {
public:
    ChargeStop(const std::string& path, const std::string& status, const std::string& mark)
        : path_(path), status_(status), mark_(mark)
    {
    }
    void open();
    void start(bool cable, int mv);
    void set(bool on, bool cable, int mv);
    void poll(bool cable, int mv);
    bool due() const;
    void leave();
    bool available() const { return avail_; }
    bool held() const { return full_ && stopped_; }

private:
    static constexpr int64_t kHoldMs = 600000, kFollowMs = 8000;
    static constexpr int kHighReads = 2;
    void hold(bool full);
    void put(bool on, int mv);
    void follow(int64_t now, bool cable, int mv);

    std::string path_, status_, mark_;
    int64_t held_at_ = -kHoldMs, follow_at_ = 0, rest_ = 0;
    int blind_ = 0, high_ = 0, put_mv_ = 0;
    bool started_ = false, avail_ = false, on_ = false, full_ = false, stopped_ = false, owed_ = false, again_ = false,
         said_ = false, said_mark_ = false;
};

enum class BridgeCharge : uint8_t { Off, Going, Ready, NoHost, Failed };

bool bridge_reads(const std::string& path, const char* mode);

class ChargeRegs {
public:
    struct Paths {
        std::string regs, status, now, kmsg, limit_mark, slow_mark, off_mark, bridge_mark, bridge_mode, verdict;
    };
    explicit ChargeRegs(Paths p) : p_(std::move(p)) {}
    ~ChargeRegs();
    void start(bool cable);
    void limit(bool on);
    void speed(int ma);
    bool bridge(bool on);
    void bridge_off();
    BridgeCharge bridge_state() const;
    bool back_due() const;
    void tick(bool cable, bool poll);
    bool available() const { return s_ != nullptr; }
    bool full() const;

private:
    struct Ask {
        bool on = false, slow = false, bridge = false, cable = false, out = false, poll = false, mode_off = false;
    };
    struct Shared;
    class Work;
    void post();
    static void run(std::shared_ptr<Shared> s);

    Paths p_;
    Ask ask_;
    std::shared_ptr<Shared> s_;
    std::thread th_;
};

class UsbHold {
public:
    struct Paths {
        std::string online, verdict, connect, udc, kmsg;
    };
    explicit UsbHold(Paths p) : p_(std::move(p)) {}
    ~UsbHold() { stop(); }
    void start();
    void stir();
    void stop();

private:
    struct Shared;
    static bool hold(Shared& s);
    static void run(std::shared_ptr<Shared> s);

    Paths p_;
    std::shared_ptr<Shared> s_;
    std::thread th_;
};

}
