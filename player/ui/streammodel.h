#pragma once
#include <functional>
#include <string>
#include <vector>

namespace fd {

struct StreamRow {
    std::string id, name, state;
    int signed_in = -1;
    bool operator==(const StreamRow& o) const
    {
        return id == o.id && name == o.name && state == o.state && signed_in == o.signed_in;
    }
    bool operator!=(const StreamRow& o) const { return !(*this == o); }
};

struct StreamModel {
    std::vector<StreamRow> rows;
    bool operator==(const StreamModel& o) const { return rows == o.rows; }
    bool operator!=(const StreamModel& o) const { return !(*this == o); }
};

class StreamSend {
public:
    virtual ~StreamSend() {}
    virtual void clear(const std::string& id) = 0;
};

std::string stream_home_sub(const std::vector<StreamRow>& rows, int max64,
                            const std::function<int(const std::string&)>& width64);

}
