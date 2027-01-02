#include "alsa.h"
#include "engine.h"
#include "thread.h"
#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <pthread.h>
#include <sound/asound.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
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

struct Fall {
    std::atomic<int> wake{-1};
    int ctl = -1;
    snd_ctl_elem_value mute{}, level{};
} fall_;

void fall_elem(snd_ctl_elem_value& e, const char* name, long value)
{
    e.id.iface = SNDRV_CTL_ELEM_IFACE_MIXER;
    snprintf(reinterpret_cast<char*>(e.id.name), sizeof e.id.name, "%s", name);
    e.value.integer.value[0] = value;
}

void* fall_main(void*)
{
    uint64_t n = 0;
    ssize_t r;
    while ((r = read(fall_.wake.load(), &n, sizeof n)) < 0 && errno == EINTR)
        ;
    if (r != sizeof n)
        return nullptr;
    ioctl(fall_.ctl, SNDRV_CTL_IOCTL_ELEM_WRITE, &fall_.mute);
    ioctl(fall_.ctl, SNDRV_CTL_IOCTL_ELEM_WRITE, &fall_.level);
    return nullptr;
}

void fall_ready(unsigned card)
{
    if (fall_.wake.load() >= 0)
        return;
    fall_elem(fall_.mute, fd::board::kCtlMute, 1);
    fall_elem(fall_.level, fd::board::kCtlLeft, 0);
    fall_.ctl = ::open(("/dev/snd/controlC" + std::to_string(card)).c_str(), O_RDWR | O_CLOEXEC);
    int wake = fall_.ctl < 0 ? -1 : eventfd(0, EFD_CLOEXEC);
    fall_.wake.store(wake);
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&a, 65536);
    pthread_t th;
    int e = wake < 0 ? errno : pthread_create(&th, &a, fall_main, nullptr);
    pthread_attr_destroy(&a);
    if (!e) {
        fd::plat::name_thread(th, "fd-fall");
        return;
    }
    fprintf(stderr, "funeos: no mute at a crash: %s\n", strerror(e));
    fall_.wake.store(-1);
    if (wake >= 0)
        ::close(wake);
    if (fall_.ctl >= 0)
        ::close(fall_.ctl);
}

bool tables_written = false;
TableRoom room;

constexpr const fd::board::LevelLayout& kLevels = fd::board::kCodecLevels;
constexpr bool kBigTable = fd::board::kCodecTables[0].bytes > 32768;

constexpr bool is_levels(const fd::board::CodecTable& t)
{
    return kCodecHalves && t.bytes == level_bytes(kLevels);
}

static_assert(kCodecHalves == is_levels(fd::board::kCodecTables[0]), "our level rows go into the first codec table");

std::string table_mark(const std::string& root, const fd::board::CodecTable& t)
{
    const char* name = strrchr(t.port, '/');
    return root + "/run/funeos-table-" + (name ? name + 1 : t.port);
}

TableLoad load_table(const std::string& root, const fd::board::CodecTable& t, TableAs as)
{
    return load_codec_table((root + t.file).c_str(), (root + t.port).c_str(), t.bytes, *fd::board::kCodecKernel != '\0',
                            table_mark(root, t), as, kLevels, room, root);
}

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
    half_l_ = *fd::board::kCtlHalfL ? find_ctl(mixer_, fd::board::kCtlHalfL, 0) : nullptr;
    half_r_ = *fd::board::kCtlHalfR ? find_ctl(mixer_, fd::board::kCtlHalfR, 0) : nullptr;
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
          (half_l_ || !*fd::board::kCtlHalfL) && (half_r_ || !*fd::board::kCtlHalfR))) {
        fprintf(stderr, "funeos: mixer controls missing on %s\n", fd::board::kName);
        mixer_close(mixer_);
        mixer_ = nullptr;
    } else if (fd::board::kVolumeLaw == fd::board::VolumeLaw::Index && !kCodecHalves && left_) {
        set_once(left_, 0, index_set_[0]);
        if (*fd::board::kCtlRight && right_)
            set_once(right_, 0, index_set_[1]);
    }
    if constexpr (kCodecHalves) {
        if (mixer_ && !(set_mute(true) && write_index(0) && write_half(0))) {
            fprintf(stderr, "funeos: codec not muted for its table, codec left closed\n");
            closed_ = true;
        } else if (mixer_ && !load_tables()) {
            closed_ = true;
        }
        if (mixer_ && closed_) {
            room.release();
            mixer_close(mixer_);
            mixer_ = nullptr;
        }
        if (mixer_)
            fall_ready(card_);
    }
    return mixer_ != nullptr;
}

bool AlsaMixer::absent() const
{
    if (mixer_ || closed_ || !fd::board::kPcmCleared)
        return false;
    int c = *fd::board::kInternalCardId ? find_card(kSoundDir, fd::board::kInternalCardId) : int(card_);
    return c < 0 || access((std::string(kSoundDev) + "/controlC" + std::to_string(c)).c_str(), F_OK) != 0;
}

bool AlsaMixer::load_tables()
{
    for (const fd::board::CodecTable& t : fd::board::kCodecTables) {
        if (tables_written || !*t.file)
            continue;
        std::string mark = table_mark(table_root_, t);
        TableLoad l = load_table(table_root_, t, is_levels(t) ? TableAs::Levels : TableAs::File);
        if (l == TableLoad::Failed || l == TableLoad::Unfit || l == TableLoad::Refused) {
            refused_ = l == TableLoad::Refused;
            fprintf(stderr, "funeos: codec table %s%s %s, codec left closed\n", table_root_.c_str(), t.file,
                    l == TableLoad::Unfit ? "fails its checks" : "not loaded");
            room.release();
            return false;
        }
        if (l == TableLoad::Kept)
            fprintf(stderr, "funeos: codec table %s%s kept from this boot\n", table_root_.c_str(), t.file);
        else if (l == TableLoad::Unmarked)
            fprintf(stderr, "funeos: codec table %s%s written, its mark %s not written\n", table_root_.c_str(), t.file,
                    mark.c_str());
    }
    room.release();
    tables_written = true;
    return true;
}

void AlsaMixer::hold_room(const std::string& root)
{
    if constexpr (kBigTable) {
        std::string mark = table_mark(root, fd::board::kCodecTables[0]);
        level_mark_carry(mark, root);
        if (!level_mark_stands(mark) && !room.take() && TableRoom::clear(root) && !room.take())
            fprintf(stderr, "funeos: no large memory block for the codec table at the start\n");
    }
}

void AlsaMixer::fall()
{
    int fd = fall_.wake.load();
    uint64_t one = 1;
    if (fd >= 0 && write(fd, &one, sizeof one) < 0)
        return;
}

bool AlsaMixer::hand_back()
{
    if constexpr (kCodecHalves) {
        if (!mixer_ || !tables_written)
            return true;
        const fd::board::CodecTable& t = fd::board::kCodecTables[0];
        TableLoad l = TableLoad::Failed;
        if (set_mute(true) && write_index(0) && write_half(0))
            l = load_table(table_root_, t, TableAs::Back);
        tables_written = false;
        if (l == TableLoad::Failed || l == TableLoad::Refused) {
            fprintf(stderr, "funeos: codec table %s%s not given back for the older version\n", table_root_.c_str(),
                    t.file);
            return false;
        }
        fprintf(stderr, "funeos: codec table %s%s given back for the older version%s\n", table_root_.c_str(), t.file,
                l == TableLoad::Unmarked ? ", its mark not written, it loads again" : "");
    }
    return true;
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
        int i = volume_index_up(value);
        int db2 = fd::board::kVolumeIndexDb2[i] + kMaxVolume - std::clamp(value, 0, kMaxVolume);
        if constexpr (kCodecHalves) {
            if (!i || db2 > 1)
                return write_index(0);
            if (i > index_set_[0])
                return write_half(db2) && write_index(i);
            return write_index(i) && write_half(db2);
        } else {
            if (i > index_set_[0]) {
                bool more = db2 > fine_set_;
                if (!write_fine(db2))
                    return false;
                if (more)
                    sleep_us(kFineRiseUs);
                return write_index(i);
            }
            bool c = write_index(i);
            return write_fine(db2) && c;
        }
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

bool AlsaMixer::write_half(int steps)
{
    return half_l_ && half_r_ && set_once(half_l_, steps, half_set_[0]) && set_once(half_r_, steps, half_set_[1]);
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
