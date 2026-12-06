#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace fd {

inline constexpr const char* kBtProfilePath = "/funeos/companion";
inline constexpr const char* kBtStackDown = "stack down";
inline constexpr const char* kBtStackLost = "stack lost";

struct BtValue {
    enum Type { None, Bool, Int, Str, List, Bytes } type = None;
    bool b = false;
    int64_t i = 0;
    std::string s;
    std::vector<std::string> list;
    std::vector<uint8_t> bytes;

    static BtValue of(bool v)
    {
        BtValue x;
        x.type = Bool;
        x.b = v;
        return x;
    }
    static BtValue of(int64_t v)
    {
        BtValue x;
        x.type = Int;
        x.i = v;
        return x;
    }
    static BtValue of(const std::string& v)
    {
        BtValue x;
        x.type = Str;
        x.s = v;
        return x;
    }
    static BtValue of(const std::vector<std::string>& v)
    {
        BtValue x;
        x.type = List;
        x.list = v;
        return x;
    }
    static BtValue of(const std::vector<uint8_t>& v)
    {
        BtValue x;
        x.type = Bytes;
        x.bytes = v;
        return x;
    }
};

using BtProps = std::map<std::string, BtValue>;

struct BtArg {
    enum Type { Str, Path, VarBool, VarBytes, VarStr, VarI16, VarU16, EmptyDict, StrList, Dict } type = Str;
    std::string s;
    bool b = false;
    int32_t i = 0;
    std::vector<uint8_t> bytes;
    std::vector<std::string> list;
    std::vector<BtArg> vals;

    static BtArg str(const std::string& v)
    {
        BtArg a;
        a.s = v;
        return a;
    }
    static BtArg path(const std::string& v)
    {
        BtArg a;
        a.type = Path;
        a.s = v;
        return a;
    }
    static BtArg var(bool v)
    {
        BtArg a;
        a.type = VarBool;
        a.b = v;
        return a;
    }
    static BtArg var(const std::vector<uint8_t>& v)
    {
        BtArg a;
        a.type = VarBytes;
        a.bytes = v;
        return a;
    }
    static BtArg var_i16(int16_t v)
    {
        BtArg a;
        a.type = VarI16;
        a.i = v;
        return a;
    }
    static BtArg empty_dict()
    {
        BtArg a;
        a.type = EmptyDict;
        return a;
    }
    static BtArg var_str(const std::string& v)
    {
        BtArg a;
        a.type = VarStr;
        a.s = v;
        return a;
    }
    static BtArg var_u16(uint16_t v)
    {
        BtArg a;
        a.type = VarU16;
        a.i = v;
        return a;
    }
    static BtArg strs(const std::vector<std::string>& v)
    {
        BtArg a;
        a.type = StrList;
        a.list = v;
        return a;
    }
    static BtArg dict(const std::vector<std::string>& keys, const std::vector<BtArg>& vals)
    {
        BtArg a;
        a.type = Dict;
        a.list = keys;
        a.vals = vals;
        return a;
    }
};

struct BtCall {
    std::string dest, path, iface, method;
    std::vector<BtArg> args;
};

constexpr int64_t kBtPosSlackMs = 1000;

struct BtTrack {
    std::string status = "Stopped", title, artist, album, genre, loop = "None", img;
    uint64_t length_us = 0, position_us = 0;
    uint32_t play = 0, seek = 0, track_no = 0;
    bool held = false, shuffle = false, can_play = false, can_pause = false, can_next = false, can_prev = false;
};

struct BtReply {
    bool ok = false;
    std::string error, message;
    BtValue value;
    std::vector<int> fds;
};

}
