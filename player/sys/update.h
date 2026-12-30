#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include "../board/board.h"
#include "../sig/sig.h"
#include "../ui/tokens.h"
#include "fwlist.h"
#include "uptread.h"

namespace fd {

struct UpdEnv;

enum class UptSign { Unsigned, Signed, TestSigned, Older };

struct UptStamp {
    int64_t size = -1, mtime = -1;
    uint64_t ino = 0;
    bool operator==(const UptStamp& o) const { return size == o.size && mtime == o.mtime && ino == o.ino; }
};

struct UptInfo {
    UptSign sign = UptSign::Unsigned;
    std::string name, version, other, why, title, changes, sha;
    bool running = false;
    uint32_t seq = 0;
    bool changes_unread = false;
};

inline int update_battery_min() { return tok::update_batteryMin >> 16; }
inline bool update_power_ok(int raw, bool charging, bool external)
{
    return raw >= update_battery_min() || charging || external;
}
inline bool image_same(const UptInfo& info, uint32_t floor)
{
    return info.running || (info.sign != UptSign::Unsigned && info.seq && info.seq == floor);
}
uint32_t image_seq(const std::string& root);
std::string image_gate(uint32_t seq);
bool image_left(const std::string& data, uint32_t floor);
std::string image_arm(const std::string& root, const std::string& file, uint32_t seq, const UpdEnv* env, bool older,
                      const std::string& version, int* lock = nullptr,
                      const std::function<std::string(uint32_t)>& before = {});
bool image_armed(const UpdEnv& env);
constexpr const char* kArmAsk = "funeos.armgo";
constexpr const char* kArmNo = "funeos.armno";
int image_arm_command(const std::vector<std::string>& args, const std::string& dev);
inline bool stage_dir_ok(const struct stat& st) { return st.st_uid == geteuid() && !(st.st_mode & 077); }
std::string md5_hex(const void* data, size_t n);
bool upt_stamp(const std::string& path, UptStamp& out);
std::vector<std::string> recovery_pick(const std::string& card_root);
const char* upt_sign_name(UptSign s);
bool pl_allow_drop(const std::string& data, const std::string& line);
UptCheck check_upt(const std::string& path, const std::atomic<bool>* cancel = nullptr, UptStamp* stamp = nullptr,
                   UptInfo* info = nullptr, uint32_t floor = 0, const UpdEnv* env = nullptr);

UptCheck fw_check(const std::string& path, uint32_t floor, FwImage& m, const std::atomic<bool>* cancel = nullptr);
FwList fw_list(const std::string& card, const char* board, uint32_t floor, uint32_t left, const std::string& running,
               FwClock now, const std::atomic<bool>* cancel = nullptr, const char* old_key = nullptr,
               const std::string& data = "");

class FwLister {
public:
    ~FwLister();
    bool list(const std::string& card, uint32_t floor, uint32_t left, const std::string& running,
              const std::string& data = "");
    bool check(const std::string& card, const FwImage& m, uint32_t floor, const std::string& data = "",
               uint64_t need = 0, bool writable = false, uint32_t image = 0, const std::string& build = "");
    void cancel() { cancel_ = true; }
    void stop();
    bool running() const { return th_.joinable() && !done_.load(); }
    bool busy() const { return th_.joinable(); }
    bool off_card() const { return off_card_; }
    bool take(FwList& list, FwImage& img, UptCheck& checked, bool& was_check);

private:
    bool begin();

    std::thread th_;
    std::atomic<bool> done_{false}, cancel_{false};
    bool checking_ = false, off_card_ = false;
    FwList list_;
    FwImage img_;
    UptCheck checked_ = UptCheck::Missing;
};

struct PlJob {
    enum Kind : uint8_t { Ready, Image, Quiet, Arm, Prune, Drop, Prev } kind = Ready;
    std::string card, name, sha, record, build, data;
    uint64_t need = 0;
    uint32_t seq = 0, left = 0;
    bool copy = false, go = false, writable = false;
    uint32_t image = 0;
};

struct PlDone {
    PlJob::Kind kind = PlJob::Ready;
    PlJob job;
    FwImage img;
    FwList list;
    std::string sha;
    sig::PrevLine prev;
    int removed = 0;
    bool ok = false, matched = false, cancelled = false, reach = false;
};

int pl_fit(uint64_t size, uint64_t need, const std::atomic<bool>* cancel = nullptr);
PlDone pl_job(const PlJob& j, const std::atomic<bool>* cancel = nullptr);
std::string pl_back_dir(const std::string& card, const std::string& data);

constexpr char kWriterImage[] = "/usr/libexec/funeos-writer/recovery.img";
constexpr uint64_t kWriterImageMax = 0x1000000;
bool upd_writer(const std::string& root);
int upd_writer_same(const std::string& root, uint64_t& at, uint64_t& size, uint8_t* sha, std::string* fw = nullptr);

class PlWorker {
public:
    ~PlWorker();
    bool start(const PlJob& j);
    void cancel() { cancel_ = true; }
    void stop();
    bool running() const { return th_.joinable(); }
    bool off_card() const { return off_card_; }
    bool take(PlDone& d);

private:
    std::thread th_;
    std::atomic<bool> done_{false}, cancel_{false};
    PlJob job_;
    PlDone done_job_;
    bool off_card_ = false;
};

struct LogsDone {
    int rc = -1;
    bool card = true, area = false, want = false;
    std::string line;
};

const char* logs_helper();
bool logs_form(const char* form);
bool logs_area();
bool logs_card_ro(const std::string& line);
bool logs_card_full(const std::string& line);
std::string logs_line(const std::string& out);

class LogStream;

class LogCopier {
public:
    ~LogCopier();
    bool start(LogStream* stream = nullptr, bool card = true);
    void cancel() { cancel_ = true; }
    void stop();
    bool running() const { return th_.joinable(); }
    bool take(LogsDone& d);

private:
    std::thread th_;
    std::atomic<bool> done_{false}, cancel_{false};
    LogsDone done_logs_;
};

class UptChecker {
public:
    ~UptChecker();
    bool start(const std::string& card_root, uint32_t floor, const UpdEnv* env = nullptr, const std::string& path = "");
    void cancel() { cancel_ = true; }
    void stop();
    bool running() const { return th_.joinable() && !done_.load(); }
    bool busy() const { return th_.joinable(); }
    bool take(UptCheck& out, UptStamp& stamp, UptInfo& info);

private:
    std::thread th_;
    std::atomic<bool> done_{false}, cancel_{false};
    UptCheck result_ = UptCheck::Missing;
    UptStamp stamp_;
    UptInfo info_;
};

class WriterCheck {
public:
    ~WriterCheck();
    void start(const std::string& root);
    bool present();

private:
    std::thread th_;
    bool ok_ = false;
};

constexpr bool kUptCounts = board::card_image(board::kUpdateKind);
constexpr uint32_t kUptCopyCost = 2, kUptScanCost = 2;

int upt_kept();
void upt_work(uint32_t mb);
void upt_worked(uint32_t mb = 1);

class ImageArmer {
public:
    ~ImageArmer();
    bool start(const std::string& root, const std::string& file, uint32_t image_seq, const UpdEnv* env = nullptr,
               std::function<std::string()> copy = {}, bool older = false, const std::string& version = "",
               uint64_t bytes = 0);
    bool keep(std::function<std::string()> job, uint64_t bytes);
    void stop();
    bool running() const { return th_.joinable() && !done_.load(); }
    bool arming() const { return th_.joinable(); }
    bool copying() const { return copying_.load(); }
    bool take(std::string& why);

private:
    bool ready();

    std::thread th_;
    std::atomic<bool> done_{false}, copying_{false};
    std::string why_;
    int lock_ = -1;
};

}
