#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace fd {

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
    enum Type { Str, Path, VarBool, VarBytes, VarStr, VarI16, EmptyDict } type = Str;
    std::string s;
    bool b = false;
    int32_t i = 0;
    std::vector<uint8_t> bytes;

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
};

struct BtCall {
    std::string dest, path, iface, method;
    std::vector<BtArg> args;
};

struct BtTrack {
    std::string status = "Stopped", title, artist, album;
    uint64_t length_us = 0, position_us = 0;
};

struct BtReply {
    bool ok = false;
    std::string error;
    BtValue value;
    std::vector<int> fds;
};

}
