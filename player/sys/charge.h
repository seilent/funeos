#pragma once
#include <string>
#include <sys/types.h>

namespace fd {

class ChargeOps {
public:
    virtual ~ChargeOps() {}
    virtual bool exists() = 0;
    virtual int select_read(int reg) = 0;
    virtual bool put(const char* s) = 0;
    virtual int param() = 0;
};

using WriteFn = ssize_t (*)(int, const void*, size_t);

class AxpOps : public ChargeOps {
public:
    AxpOps(const std::string& reg, const std::string& param, WriteFn w = nullptr);
    bool exists() override;
    int select_read(int reg) override;
    bool put(const char* s) override;
    int param() override;

private:
    std::string reg_, param_;
    WriteFn write_;
};

const char* charge_string(const char* s);
const char* charge_code_string(int code);
int charge_param_code(int mv);
bool axp_parse(const std::string& line, int reg, int* v);

class Charge {
public:
    explicit Charge(ChargeOps& ops) : ops_(ops) {}
    void start(bool cable);
    void set(bool on, bool cable);
    void cable(bool cable);
    void poll(bool cable);
    bool available() const { return avail_; }
    bool active() const { return avail_ && on_; }
    bool done() const { return avail_ && on_ && done_; }
    bool stopped() const { return stopped_; }

private:
    void check(bool cable);
    void enforce(int code);
    void restore();
    int read_target();
    void write(int code);
    void reset();

    ChargeOps& ops_;
    int stock_ = 0, target_ = 0, last_ = -1, fails_ = 0;
    bool started_ = false, avail_ = false, on_ = false, done_ = false, stopped_ = false;
    bool bad_logged_ = false, zero_logged_ = false;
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

const char* speed_string(int ma);
int speed_parse(const std::string& s);

class ChargeSpeed {
public:
    ChargeSpeed(SpeedOps& ops, int normal) : ops_(ops), normal_(normal) {}
    void start();
    void set(int ma);
    bool available() const { return avail_; }

private:
    void write(int ma);

    SpeedOps& ops_;
    int normal_, pref_ = 0;
    bool started_ = false, avail_ = false;
};

}
