#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace fd {

struct StreamRow {
    std::string id, name, state;
    int signed_in = -1;
    bool can_login = true;
    bool operator==(const StreamRow& o) const
    {
        return id == o.id && name == o.name && state == o.state && signed_in == o.signed_in && can_login == o.can_login;
    }
    bool operator!=(const StreamRow& o) const { return !(*this == o); }
};

struct StreamKeys {
    std::string id, name;
    std::vector<std::string> fields;
    uint32_t session = 0;
    bool operator==(const StreamKeys& o) const
    {
        return id == o.id && name == o.name && fields == o.fields && session == o.session;
    }
    bool operator!=(const StreamKeys& o) const { return !(*this == o); }
};

struct StreamModel {
    std::vector<StreamRow> rows;
    StreamKeys keys;
    bool operator==(const StreamModel& o) const { return rows == o.rows && keys == o.keys; }
    bool operator!=(const StreamModel& o) const { return !(*this == o); }
};

class StreamSend {
public:
    virtual ~StreamSend() {}
    virtual void clear(const std::string& id) = 0;
    virtual void reset_prefs(const std::string& id) = 0;
    virtual void keys_shown(const std::string& id) = 0;
    virtual void keys_confirm(const std::string& id, bool yes) = 0;
};

std::string stream_home_sub(const std::vector<StreamRow>& rows, int max64,
                            const std::function<int(const std::string&)>& width64);

}
