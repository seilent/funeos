#pragma once
#include <cstdint>
#include <string>
#include <sys/types.h>

namespace fd {

class SysOps;

class UsbNet {
public:
    UsbNet(const std::string& root, const std::string& run_dir, SysOps& ops);
    const std::string& unit_id() const { return id_; }
    std::string read_id();
    void poll(bool want);
    void stop();
    void clear()
    {
        failed_ = false;
        clears_++;
    }
    uint32_t clears() const { return clears_; }
    bool up() const { return up_; }
    bool failed() const { return failed_; }
    const std::string& ip() const { return dap_; }
    const std::string& host() const { return host_; }
    const std::string& dev() const { return if_; }

private:
    bool bring_up();
    bool sysctls();
    bool address();
    bool dhcp();
    void clean();
    std::string reset_var();
    void stale();
    uint64_t started(pid_t p) const;
    bool fail(const std::string& step, const std::string& why);

    std::string root_, dir_, chroot_, fail_, id_, dap_, host_, if_;
    SysOps& ops_;
    pid_t pid_ = 0;
    uint32_t clears_ = 0;
    uint64_t start_ = 0;
    bool up_ = false, addr_ = false, ran_ = false, failed_ = false, term_ = false, hung_ = false;
};

}
