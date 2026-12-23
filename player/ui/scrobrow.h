#pragma once
#include <cstdint>
#include <string>

namespace fd {

constexpr int kScrobRowSvcs = 2;
constexpr int kScrobRowLastFm = 0, kScrobRowListenBrainz = 1;

enum class ScrobRow : uint8_t { Hidden, SignedOut, SigningIn, User, Again, Paused, PhoneInUse, Waiting, PhoneUser };

struct ScrobRowView {
    ScrobRow row = ScrobRow::Hidden;
    std::string user;
    bool operator==(const ScrobRowView& o) const { return row == o.row && user == o.user; }
    bool operator!=(const ScrobRowView& o) const { return !(*this == o); }
    bool device() const
    {
        return row == ScrobRow::User || row == ScrobRow::Again || row == ScrobRow::Paused ||
               row == ScrobRow::PhoneInUse || row == ScrobRow::Waiting;
    }
};

}
