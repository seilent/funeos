#pragma once
#include <cstdint>
#include <string>
#include <sys/stat.h>
#include <sys/types.h>
#include <vector>

namespace fd::con {

struct Paths {
    std::string root;
    uid_t uid = 0;

    std::string data() const { return root + "/data/funeos"; }
    std::string run() const { return root + "/tmp/funeos"; }
    std::string seq() const { return root + "/etc/funeos/seq"; }
    std::string helper() const { return root + "/usr/bin/funeos-con"; }
    std::string dev() const { return data() + "/dev"; }
    std::string flag() const { return dev() + "/funecon"; }
    std::string key() const { return dev() + "/funecon.key"; }
    std::string pair() const { return dev() + "/funecon.pair"; }
    std::string unpair() const { return dev() + "/funecon.unpair"; }
    std::string bin() const { return dev() + "/funecon.bin"; }
    std::string bonds() const { return data() + "/bt/funecon.bonds"; }
    std::string disarm() const { return data() + "/funecon.disarm"; }
    std::string last() const { return data() + "/funecon.log.last"; }
    std::string log() const { return run() + "/funecon.log"; }
    std::string nodev() const { return run() + "/funecon.nodev"; }
};

enum class Helper { None, Image, Dev };

struct Arm {
    bool build = false, seq = false, dirs = false, flag = false, unpair = false;
    Helper helper = Helper::None;
    std::vector<std::string> allow;
    std::string why;

    bool armed() const { return build && seq && dirs && flag && helper != Helper::None && !allow.empty() && !unpair; }
    bool operator==(const Arm& o) const
    {
        return build == o.build && seq == o.seq && dirs == o.dirs && flag == o.flag && unpair == o.unpair &&
               helper == o.helper && allow == o.allow;
    }
    bool operator!=(const Arm& o) const { return !(*this == o); }
};

bool trusted(const struct stat& st, uid_t uid, bool secret);
int open_trusted(const std::string& path, uid_t uid, bool secret, struct stat* st = nullptr);
bool dir_ok(const std::string& path, uid_t uid);
bool dirs_ok(const Paths& p);
bool seq_zero(const std::string& path);
bool read_key(const std::string& path, uid_t uid, uint8_t* key);
bool addr(const std::string& s, std::string& out);
std::string path_addr(const std::string& path);
bool read_list(const std::string& path, uid_t uid, bool secret, std::vector<std::string>& out, bool& ok);
int key_type(const std::string& path, uid_t uid, int& type);
bool write_list(const std::string& path, uid_t uid, const std::vector<std::string>& addrs);
int create(const std::string& path, uid_t uid, mode_t mode = 0600);
Helper helper(const Paths& p);
int open_helper(const Paths& p, bool& dev);
Arm read_arm(const Paths& p, bool build, uint32_t seq);

}
