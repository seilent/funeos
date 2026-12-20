#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace fd::inst {

using ExtRead = bool (*)(void* arg, uint64_t off, uint64_t n, std::vector<uint8_t>& out);

struct Ext4 {
    ExtRead read;
    void* arg;
    uint64_t span, blocks = 0, nodes = 0, mapped = 0, piece = 0;
    uint32_t bs = 0, ipg = 0, inodes = 0, isz = 0, dsz = 32, first = 0, incompat = 0, cut_seq = 0;
    const char* why = nullptr;
    bool sb = false, cut = false;
    std::map<uint64_t, std::vector<uint8_t>> log;
};

std::string ext4_uuid(const uint8_t* sb);
bool ext_open(Ext4& x, bool replay = true);
std::string ext_cut(const Ext4& x);
bool ext_inode(Ext4& x, uint32_t ino, std::vector<uint8_t>& out);
bool ext_file(Ext4& x, const std::vector<uint8_t>& ino, uint64_t max, std::string& out);
bool ext_kind(Ext4& x, const std::vector<uint8_t>& ino, uint32_t kind, const char* why);
bool ext_find(Ext4& x, uint32_t dir, const std::string& name, uint32_t& found);

}
