#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <sys/types.h>
#include <vector>

#include "../board/board.h"
#include "../core/input.h"
#include "../core/markers.h"
#include "../gfx/font.h"
#include "../sys/fwlist.h"
#include "../ui/recoverypage.h"
#include "../ui/rescuerows.h"
#include "../ui/rescueset.h"
#include "rescuerun.h"

namespace fd {

constexpr int kRescueStart = 0, kRescueSafe = 10, kRescueReboot = 11, kRescuePowerOff = 12, kRescueFlash = 13,
              kRescueCard = 14, kRescueStorage = 15, kRescueDownload = 16;
constexpr int64_t kCardPollMs = 2000, kChordMs = 2000;
constexpr const char* kDataRepair = "data being repaired, reboot to finish";
constexpr const char* kDataRepairOff = "data being repaired, power off to finish";
constexpr const char* kDataRepairBoot = "data being repaired, boot funeos to finish";
constexpr const char* kDataKeptTwo = "a restore or reset did not finish. use the older copy to undo it";
constexpr const char* kSettingsLine = "changes apply at the next start\nmax volume can only go down here";
constexpr const char* kCardUnknown = "card state unknown";
constexpr const char* kSeqUnread = "running version unreadable";
constexpr const char* kBuildUnread = "running version unreadable";

using RescueClock = int64_t (*)();
using RescueIoctl = int (*)(int fd, unsigned long req, void* arg);

struct RescueEnv {
    std::string root;
    std::string run = "/tmp/funeos";
    std::string data = "/data/funeos";
    std::string card = board::kMount;
    std::string data_mount = "/usr/data";
};

struct RescueArgs {
    std::string entry, why;
    bool ums = false, logo = false, quiet = false, back = false, pages = false;
    std::string cls, version, seq, size, mtime, build, image, known, need, player;
};

struct RescueCard {
    std::string state, why;
};

struct RescueLeft {
    int code = kRescueStart;
    std::string line, sub;
};

struct DataState {
    bool mounted = false, held = false, kept_two = false, start = true;
    std::string why;
};

std::string rescue_line(const RescueArgs& a);
bool rescue_play_picks();
std::string rescue_key_hint();
const char* rescue_repair_line();
const char* rescue_start_name();
bool rescue_asks_reboot(const RescueArgs& a, bool start, bool held);
const char* rescue_focus(const RescueArgs& a, bool start, bool held);
std::string rescue_top_line(const RescueArgs& a, bool start, bool held, const std::string& state);
std::string backup_name(const std::string& file);
int rescue_sheet(const SetSpec& s, int cur, std::vector<std::string>& items, std::vector<int>& vals);
bool rescue_toast(const std::string& id, const std::string& title, const VerbDone& d, std::string& line,
                  std::string& sub);
std::string verb_line(const std::string& out);
std::string usb_debug_value(const std::string& settings, bool marker);
RescueCard read_card(const RescueEnv& e);
std::string card_line(const RescueCard& c);
DataState read_data(const RescueEnv& e, pid_t own_group);
std::vector<std::string> list_backups(const std::string& card, const char* board);
std::pair<std::string, std::string> image_body(const FwImage& m, const std::string& k, bool record);
std::vector<RecoveryPage::Row> image_rows(const FwList& L, const RescueView& v, const FwImage* asking,
                                          bool k_bad, std::vector<std::string>& paths);
void unread_rows(FwList& L);
bool rescue_hand(const RescueArgs& a, std::string& why);

struct HeldEnv {
    std::string root;
    int key = board::kRescueKey;
    bool logo = false;
    int open_ms = 2000, window_ms = 300, after_ms = 3000, cap_ms = 15000, step_ms = 20;
    RescueClock now = nullptr;
    void (*sleep_ms)(int) = nullptr;
    RescueIoctl io = nullptr;
};

struct HeldRead {
    bool held = false, opened = false, logo_seen = false;
    int64_t at = -1, end = -1;
};

HeldRead held_read(const HeldEnv& e);
int run_held(const HeldEnv& e);

class Rescue {
public:
    Rescue(Fonts& f, RescueEnv env, RescueArgs a, RescueClock clock);
    void open(int64_t now);
    void open_at(RescuePage p, int64_t now);
    void event(const Event& e, int64_t now);
    void keys(bool play, bool vol_down, int64_t now);
    void tick(int64_t now);
    int64_t wake_at(int64_t now) const;
    bool done() const { return exit_ >= 0; }
    int exit_code() const { return exit_; }
    RescueLeft left() const { return {exit_, left_line_, left_sub_}; }
    bool dark() const { return dark_; }
    RecoveryPage& page() { return page_; }
    RescuePage at() const { return at_; }
    int not_listed() const { return fw_.not_listed; }
    const FwList& images() const { return fw_; }
    RescueRun& runner() { return run_; }
    const std::string& toasted() const { return toasted_; }
    const std::string& toast_sub() const { return toast_sub_; }
    int64_t toast_at() const { return toast_at_; }
    int64_t worked_at() const { return shown_at_; }
    std::string state_line() const;
    bool dump(const Surface& shown) const;
    void quit();

private:
    enum class Job : uint8_t {
        None,
        Resolve,
        Check,
        List,
        Verify,
        Chain,
        FlashK,
        KeepRoot,
        Flash,
        KeepK,
        MoveUpdate,
        Write,
        RestoreK,
        Read,
        Set,
        Battery,
        Install
    };

    bool adopted(int64_t now);
    bool kept_top() const;
    void refresh();
    void show(RescuePage p, int focus = 0);
    std::string line_for(RescuePage p) const;
    void pick(const std::string& id, int64_t now);
    bool verb(Job j, const RescueRow* r, const std::vector<std::string>& more, const std::string& title, int64_t now);
    void working(int64_t now);
    void done_verb(const VerbDone& d, int64_t now);
    void firmware(int64_t now);
    void power_hold(int64_t now);
    void show_row(RescuePage p, const std::function<bool(const RecoveryPage::Row&)>& want);
    void show_row(RescuePage p, const std::string& id);
    void firmware_shown(int64_t now);
    void list_start(int64_t now);
    void list_read(const VerbDone& d);
    void list_done(int64_t now);
    void check_read(const VerbDone& d);
    void image_pick(const FwImage& m, int64_t now);
    void image_checked(int64_t now);
    void image_go(int64_t now);
    void hand_go(int64_t now);
    void refuse(const std::string& line, const std::string& sub, int64_t now);
    const FwImage* image_at(const std::string& path) const;
    void toast(const std::string& line, const std::string& sub, int64_t now);
    std::string path(const std::string& p) const { return env_.root + p; }
    bool charger() const;
    bool chord_key(const Event& e) const;

    Fonts& fonts_;
    RescueEnv env_;
    RescueArgs args_;
    RescueClock clock_;
    RecoveryPage page_;
    RescueRun run_;
    Markers marks_;
    RescueView view_;
    RescueCard card_;
    DataState data_;
    RescuePage at_ = RescuePage::Top;
    Job job_ = Job::None;
    std::string title_, k_twin_, k_name_, k_line_, then_, then_title_, seq_, build_, image_why_, version_, pend_line_,
        pend_sub_, toasted_, toast_sub_, k_why_, left_line_, left_sub_;
    std::string verb_id_, sheet_key_, set_key_, set_value_, slot_was_;
    std::vector<int> sheet_vals_;
    std::vector<std::pair<std::string, SetRead>> sets_;
    bool power_open_ = false;
    FwList fw_;
    FwRecord krec_;
    FwImage pick_;
    std::vector<FwImage> cand_;
    std::vector<std::string> backups_, paths_;
    bool dark_ = false, card_was_ = false, card_new_ = false, k_bad_ = false, upt_bad_ = false, hand_ = false,
         asking_ = false;
    int exit_ = -1, list_at_ = 0, verb_focus_ = 0, pages_ = 1;
    int64_t beat_at_ = -1, input_at_ = 0, poll_at_ = 0, shown_at_ = -1, toast_at_ = -1, list_t0_ = 0, chord_at_ = -1,
            pv_at_ = -1;
};

bool rescue_frame(Rescue& r, Presenter& p, int64_t now);
int rescue_drain(Presenter& p);

}
