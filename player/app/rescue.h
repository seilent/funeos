#pragma once
#include <cstdint>
#include <string>
#include <sys/types.h>
#include <vector>

#include "../board/board.h"
#include "../core/input.h"
#include "../core/markers.h"
#include "../gfx/font.h"
#include "../ui/recoverypage.h"
#include "../ui/rescuerows.h"
#include "../ui/rescueset.h"
#include "rescuerun.h"

namespace fd {

constexpr int kRescueStart = 0, kRescueSafe = 10, kRescueReboot = 11, kRescuePowerOff = 12, kRescueFlash = 13,
              kRescueCard = 14, kRescueStorage = 15;
constexpr int kImageEntries = 4096;
constexpr int64_t kImageBudgetMs = 5000;
constexpr int64_t kCardPollMs = 2000;
constexpr const char* kSettingsBack = "unknown settings go back to defaults";
constexpr const char* kImageTest = "installs only if it has a recovery menu";
constexpr const char* kDataRepair = "funeOS data is being repaired, reboot to finish";
constexpr const char* kSettingsLine = "applied at the next start\nmax volume only goes lower here";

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
    bool ums = false, logo = false;
};

struct RescueCard {
    std::string state, why;
};

struct DataState {
    bool mounted = false, held = false, kept_two = false, start = true;
    std::string why;
};

struct ImageList {
    std::vector<std::string> paths;
    int entries = 0;
    bool capped = false, timed = false, update = false;
};

struct ImageRow {
    std::string path, name, version;
    int rc = -1;
    bool test = false;
};

std::string rescue_line(const RescueArgs& a);
std::string rescue_key_hint();
std::string rescue_top_line(const RescueArgs& a, bool start, bool held);
std::string backup_name(const std::string& file);
int rescue_sheet(const SetSpec& s, int cur, std::vector<std::string>& items, std::vector<int>& vals);
bool rescue_toast(const std::string& id, const std::string& title, const VerbDone& d, std::string& line,
                  std::string& sub);
std::string verb_line(const std::string& out);
std::string usb_debug_value(const std::string& settings, bool marker);
RescueCard read_card(const RescueEnv& e);
std::string card_line(const RescueCard& c);
DataState read_data(const RescueEnv& e, pid_t own_group);
ImageList search_images(const std::string& card, const char* board, int max_entries, int64_t budget_ms,
                        RescueClock now);
std::vector<std::string> list_backups(const std::string& card, const char* board);
bool statement_read(const std::string& out, int rc, ImageRow& row);
std::string image_value(const ImageRow& r);
std::string image_title(const ImageRow& r);
std::string image_body(Fonts& f, const ImageRow& m, const std::string& k);
std::vector<int> keys_down(int fd, RescueIoctl io);
void ignore_held(Input& in, const std::vector<int>& codes, int64_t now);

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
    void event(const Event& e, int64_t now);
    void tick(int64_t now);
    int64_t wake_at(int64_t now) const;
    bool done() const { return exit_ >= 0; }
    int exit_code() const { return exit_; }
    bool dark() const { return dark_; }
    RecoveryPage& page() { return page_; }
    RescuePage at() const { return at_; }
    int not_listed() const { return not_listed_; }
    RescueRun& runner() { return run_; }
    const std::string& toasted() const { return toasted_; }
    int64_t toast_at() const { return toast_at_; }
    int64_t worked_at() const { return shown_at_; }
    std::string state_line() const;
    bool dump(const Surface& shown) const;
    void quit();

private:
    enum class Job : uint8_t { None, Resolve, Check, KSig, Statements, FlashK, KeepRoot, Flash, Write, RestoreK, Read, Set };

    void refresh();
    void show(RescuePage p, int focus = 0);
    std::string line_for(RescuePage p) const;
    void pick(const std::string& id, int64_t now);
    bool verb(Job j, const RescueRow* r, const std::vector<std::string>& more, const std::string& title, int64_t now);
    void working(int64_t now);
    void done_verb(const VerbDone& d, int64_t now);
    void firmware(int64_t now);
    void power_hold(int64_t now);
    int row_index(RescuePage p, const std::string& id) const;
    void firmware_shown(int64_t now);
    void next_statement(int64_t now);
    void check_read(const VerbDone& d);
    void toast(const std::string& line, const std::string& sub, int64_t now);
    std::string path(const std::string& p) const { return env_.root + p; }
    bool charger() const;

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
    std::string title_, k_twin_, k_name_, k_line_, then_, then_title_, seq_, pend_line_, pend_sub_, toasted_;
    std::string verb_id_, sheet_key_, set_key_, set_value_;
    std::vector<int> sheet_vals_;
    std::vector<std::pair<std::string, SetRead>> sets_;
    bool power_open_ = false;
    std::vector<ImageRow> imgs_;
    std::vector<std::string> cand_, backups_, paths_;
    bool capped_ = false, timed_ = false, update_upt_ = false, dark_ = false, card_was_ = false, card_new_ = false;
    int exit_ = -1, list_at_ = 0, not_listed_ = 0, next_cand_ = 0, verb_focus_ = 0;
    int64_t beat_at_ = -1, input_at_ = 0, poll_at_ = 0, shown_at_ = -1, toast_at_ = -1;
};

bool rescue_frame(Rescue& r, Presenter& p, int64_t now);
int rescue_drain(Presenter& p);

}
