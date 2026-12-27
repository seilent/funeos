#include "alsa.h"
#include "engine.h"
#include "thread.h"
#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <tinyalsa/asoundlib.h>
#include <unistd.h>
#include "codectab.h"

namespace fa {

namespace {

constexpr long kFineRiseUs = 50000;

struct mixer_ctl* find_ctl(struct mixer* m, const char* name, unsigned numid)
{
    struct mixer_ctl* c = mixer_get_ctl_by_name(m, name);
    if (!c && numid) {
        c = mixer_get_ctl(m, numid - 1);
        if (c && mixer_ctl_get_id(c) != numid - 1)
            c = nullptr;
    }
    return c;
}

bool set_once(struct mixer_ctl* c, int value, int& last)
{
    if (value == last)
        return true;
    if (mixer_ctl_set_value(c, 0, value) != 0)
        return false;
    last = value;
    return true;
}

bool tables_written = false;

#if defined(FD_BOARD_A30) || defined(FD_BOARD_A40) || defined(FD_BOARD_A50)
constexpr bool kRouteKept = true;
#else
constexpr bool kRouteKept = false;
#endif

}

AlsaMixer::AlsaMixer(unsigned card, const std::string& table_root) : card_(card), table_root_(table_root) { open(); }

bool AlsaMixer::open()
{
    if (mixer_ || closed_ || !fd::board::kPcmCleared)
        return mixer_ != nullptr;
    if (!AlsaSink::codec_loader_found()) {
        fprintf(stderr, "funeos: codec loader %s missing, codec left closed\n", fd::board::kCodecLoader);
        closed_ = true;
        return false;
    }
    bool pinned = *fd::board::kCodecKernel != '\0';
    if (pinned) {
        std::string k = first_line((table_root_ + "/proc/version").c_str());
        if (k != fd::board::kCodecKernel) {
            fprintf(stderr, "funeos: kernel \"%s\" is not the codec tables' kernel \"%s\", codec left closed\n",
                    k.c_str(), fd::board::kCodecKernel);
            closed_ = true;
            return false;
        }
    }
    for (const fd::board::CodecTable& t : fd::board::kCodecTables) {
        if (tables_written || !*t.file)
            continue;
        const char* name = strrchr(t.port, '/');
        std::string mark = table_root_ + "/run/funeos-table-" + (name ? name + 1 : t.port);
        TableLoad l = load_codec_table((table_root_ + t.file).c_str(), (table_root_ + t.port).c_str(), t.bytes, pinned,
                                       mark.c_str());
        if (l == TableLoad::Failed) {
            fprintf(stderr, "funeos: codec table %s%s not loaded, codec left closed\n", table_root_.c_str(), t.file);
            closed_ = true;
            return false;
        }
        if (l == TableLoad::Kept)
            fprintf(stderr, "funeos: codec table %s%s kept from this boot\n", table_root_.c_str(), t.file);
        else if (l == TableLoad::Unmarked)
            fprintf(stderr, "funeos: codec table %s%s written, its mark %s not written\n", table_root_.c_str(), t.file,
                    mark.c_str());
    }
    tables_written = true;
    if (*fd::board::kInternalCardId) {
        int c = find_card(kSoundDir, fd::board::kInternalCardId);
        if (c < 0)
            return false;
        card_ = unsigned(c);
    }
    mixer_ = mixer_open(card_);
    if (!mixer_)
        return false;
    left_ = find_ctl(mixer_, fd::board::kCtlLeft, 0);
    right_ = find_ctl(mixer_, fd::board::kCtlRight, 0);
    bal_l_ = *fd::board::kCtlBalanceL ? find_ctl(mixer_, fd::board::kCtlBalanceL, 0) : nullptr;
    bal_r_ = *fd::board::kCtlBalanceR ? find_ctl(mixer_, fd::board::kCtlBalanceR, 0) : nullptr;
    mute_ = *fd::board::kCtlMute ? find_ctl(mixer_, fd::board::kCtlMute, fd::board::kNumidMute) : nullptr;
    port_ = find_ctl(mixer_, fd::board::kCtlPort, fd::board::kNumidPort);
    filter_ = find_ctl(mixer_, fd::board::kCtlFilter, fd::board::kNumidFilter);
    dop_ = *fd::board::kCtlDop ? find_ctl(mixer_, fd::board::kCtlDop, 0) : nullptr;
    dre_ = fd::board::kHasDre ? find_ctl(mixer_, fd::board::kCtlDre, 0) : nullptr;
    settled_ = find_ctl(mixer_, "PATHS_SETTLED", 0);
    nos_ = *fd::board::kCtlNos ? find_ctl(mixer_, fd::board::kCtlNos, 0) : nullptr;
    fs_ = fd::board::kHasFullScale ? find_ctl(mixer_, fd::board::kCtlFullScale, 0) : nullptr;
    hard_mute_ = fd::board::kMuteByVolume && mute_;
    struct mixer_ctl* kept = *fd::board::kCtlRouteKept ? find_ctl(mixer_, fd::board::kCtlRouteKept, 0) : nullptr;
    route_kept_ = kRouteKept || (kept && mixer_ctl_get_value(kept, 0) == 1);
    if (fd::board::kMixerStrict &&
        !(left_ && (right_ || !*fd::board::kCtlRight) && (mute_ || !*fd::board::kCtlMute) && port_ &&
          (filter_ || !*fd::board::kCtlFilter) && (dop_ || !*fd::board::kCtlDop) && (dre_ || !fd::board::kHasDre) &&
          (nos_ || !*fd::board::kCtlNos) && (fs_ || !fd::board::kHasFullScale) &&
          (bal_l_ || !*fd::board::kCtlBalanceL) && (bal_r_ || !*fd::board::kCtlBalanceR))) {
        fprintf(stderr, "funeos: mixer controls missing on %s\n", fd::board::kName);
        mixer_close(mixer_);
        mixer_ = nullptr;
    } else if (fd::board::kVolumeLaw == fd::board::VolumeLaw::Index && left_) {
        set_once(left_, 0, index_set_[0]);
        if (*fd::board::kCtlRight && right_)
            set_once(right_, 0, index_set_[1]);
    }
    return mixer_ != nullptr;
}

AlsaMixer::~AlsaMixer()
{
    if (mixer_)
        mixer_close(mixer_);
}

bool AlsaMixer::get_volume(int& left, int& right)
{
    if (!fd::board::kMixerReadback || !left_ || !right_)
        return false;
    int l = mixer_ctl_get_value(left_, 0);
    int r = mixer_ctl_get_value(right_, 0);
    if (l < 0 || r < 0)
        return false;
    left = kMaxVolume - l;
    right = kMaxVolume - r;
    return true;
}

bool AlsaMixer::set_volume(int value)
{
    if (!fd::board::kPcmCleared || !left_ || (!right_ && *fd::board::kCtlRight))
        return false;
    volume_ = value;
    if (fd::board::kMuteByVolume && muted_)
        return true;
    return write_volume(value);
}

bool AlsaMixer::write_volume(int value)
{
    if (fd::board::kVolumeLaw == fd::board::VolumeLaw::Index) {
        int l = 0, r = 0;
        balance_raw(0, balance_, l, r);
        bool a = !bal_l_ || set_once(bal_l_, std::min(l, mixer_ctl_get_range_max(bal_l_)), bal_set_[0]);
        bool b = !bal_r_ || set_once(bal_r_, std::min(r, mixer_ctl_get_range_max(bal_r_)), bal_set_[1]);
        if constexpr (kDspFineGain) {
            int i = volume_index_up(value);
            int db2 = fd::board::kVolumeIndexDb2[i] + kMaxVolume - std::clamp(value, 0, kMaxVolume);
            if (i > index_set_[0]) {
                bool more = db2 > fine_set_;
                if (!write_fine(db2))
                    return false;
                if (more)
                    sleep_us(kFineRiseUs);
                return write_index(i) && a && b;
            }
            bool c = write_index(i);
            return write_fine(db2) && c && a && b;
        }
        return write_index(volume_index(value)) && a && b;
    }
    int raw = kMaxVolume - std::clamp(value, 0, kMaxVolume);
    int l = 0, r = 0;
    balance_raw(raw, balance_, l, r);
    bool a = mixer_ctl_set_value(left_, 0, l) == 0;
    bool b = mixer_ctl_set_value(right_, 0, r) == 0;
    return a && b;
}

bool AlsaMixer::write_index(int i)
{
    bool c = set_once(left_, i, index_set_[0]);
    bool d = !*fd::board::kCtlRight || set_once(right_, i, index_set_[1]);
    return c && d;
}

bool AlsaMixer::write_fine(int db2)
{
    if (db2 == fine_set_)
        return true;
    if (!fine_ || !fine_->set_fine_gain(uint32_t(std::lround(8192.0 * std::pow(10.0, -db2 / 40.0)))))
        return false;
    fine_set_ = db2;
    return true;
}

bool AlsaMixer::paths_settled(uint32_t& v)
{
    if (!mixer_ || !settled_)
        return false;
    int n = mixer_ctl_get_value(settled_, 0);
    if (n < 0)
        return false;
    v = uint32_t(n);
    return true;
}

bool AlsaMixer::get_mute(bool& on)
{
    if (!fd::board::kMixerReadback || !mute_)
        return false;
    int v = mixer_ctl_get_value(mute_, 0);
    on = v > 0;
    return v >= 0;
}

bool AlsaMixer::set_mute(bool on)
{
    if (!fd::board::kPcmCleared)
        return false;
    if (fd::board::kMuteByVolume) {
        if (!left_ || !right_)
            return false;
        bool hard = !hard_mute_ || mixer_ctl_set_value(mute_, 0, on ? 1 : 0) == 0;
        muted_ = on;
        return write_volume(on ? 0 : volume_) && hard;
    }
    return mute_ && mixer_ctl_set_value(mute_, 0, on ? 1 : 0) == 0;
}

bool AlsaMixer::set_port(int value)
{
    if (!fd::board::kPcmCleared)
        return false;
    if constexpr (fd::board::kPortLevelMs > 0) {
        if (left_ && (right_ || !*fd::board::kCtlRight)) {
            int held = std::max(0, index_set_[0]);
            bool a = write_index(0);
            bool b = port_ && mixer_ctl_set_value(port_, 0, value) == 0;
            index_set_[0] = index_set_[1] = -1;
            bool c = write_index(held);
            if (!a || !b || !c)
                fprintf(stderr, "funeos: output port %d: %s write failed\n", value, b ? "level" : "port");
            return a && b && c;
        }
    }
    return port_ && mixer_ctl_set_value(port_, 0, value) == 0;
}

bool AlsaMixer::rest() { return fd::board::kOutputRestPort >= 0 && set_port(fd::board::kOutputRestPort); }

bool AlsaMixer::set_filter(int value)
{
    if (!fd::board::kPcmCleared)
        return false;
    if constexpr (*fd::board::kFilterFile != '\0') {
        if (value < 0 || size_t(value) >= fd::board::kFilterWords.size())
            return false;
        const char* word = fd::board::kFilterWords[size_t(value)];
        int f = ::open((table_root_ + fd::board::kFilterFile).c_str(), O_WRONLY | O_CLOEXEC);
        ssize_t n = f < 0 ? -1 : ::write(f, word, strlen(word));
        int e = n < 0 ? errno : n == ssize_t(strlen(word)) ? 0 : EIO;
        if (f >= 0)
            ::close(f);
        if (e)
            fprintf(stderr, "funeos: digital filter %s not written: %s\n", word, strerror(e));
        return !e;
    }
    return filter_ && mixer_ctl_set_value(filter_, 0, value) == 0;
}

bool AlsaMixer::set_dop(bool on)
{
    if (!fd::board::kPcmCleared)
        return false;
    if (!*fd::board::kCtlDop)
        return true;
    return dop_ && mixer_ctl_set_value(dop_, 0, on ? 1 : 0) == 0;
}

bool AlsaMixer::set_dre(bool on)
{
    if (!fd::board::kPcmCleared)
        return false;
    return dre_ && mixer_ctl_set_value(dre_, 0, on ? 1 : 0) == 0;
}

bool AlsaMixer::set_nos(bool on)
{
    if (!fd::board::kPcmCleared)
        return false;
    return nos_ && mixer_ctl_set_value(nos_, 0, on ? 1 : 0) == 0;
}

bool AlsaMixer::set_full_scale(int value)
{
    if (!fd::board::kPcmCleared)
        return false;
    return fs_ && mixer_ctl_set_value(fs_, 0, value) == 0;
}

}
