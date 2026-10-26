#include "a105update.h"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#include "../board/board.h"
#include "../lib/util.h"
#include "../sig/sig.h"
#include "a105upt.h"

namespace fd {

namespace {

constexpr size_t kChunk = 1u << 20;

bool size_of(const std::string& path, uint64_t& out)
{
    struct stat st;
    if (stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode))
        return false;
    out = (uint64_t)st.st_size;
    return true;
}

}

UpdEnv upd_env()
{
    UpdEnv env;
    env.misc = misc_device();
    env.ab_conf = read_text(kAbConfig);
    env.cmdline = read_text("/proc/cmdline");
    env.card_root = board::kMount;
    env.own_seq = sig::running_seq();
    return env;
}

std::string slot_part(const UpdEnv& env, const char* name, int slot)
{
    return emmc_part(std::string(name) + (slot ? "_b" : "_a"), env.sys_block, env.dev_dir);
}

uint64_t part_bytes(const UpdEnv& env, const std::string& dev)
{
    std::string t = read_text(env.sys_block + "/" + base_of(dev) + "/size");
    char* end = nullptr;
    unsigned long long n = strtoull(t.c_str(), &end, 10);
    return end && end != t.c_str() && (*end == '\n' || *end == 0) ? (uint64_t)n * 512 : 0;
}

bool part_sha(const std::string& dev, uint64_t n, uint8_t* sha, const std::function<void()>& tick, const MiscIo& io)
{
    int fd = io.open(dev.c_str(), O_RDONLY | O_CLOEXEC | io.direct);
    if (fd < 0)
        return false;
    uint8_t* buf = (uint8_t*)aligned_alloc(4096, kChunk);
    sig::Sha256 h;
    bool ok = buf != nullptr;
    for (uint64_t at = 0; ok && at < n;) {
        if (tick)
            tick();
        size_t left = (size_t)std::min<uint64_t>(kChunk, n - at), want = (left + 511) / 512 * 512;
        ssize_t r = io.read(fd, buf, want, (off_t)at);
        if (r < 0 && errno == EINTR)
            continue;
        ok = r > 0;
        if (ok) {
            size_t got = std::min((size_t)r, left);
            h.add(buf, got);
            at += got;
        }
    }
    close(fd);
    free(buf);
    if (ok)
        h.end(sha);
    return ok;
}

bool rec_stale(const UpdRecord& r, const uint8_t* boot_sha)
{
    if (memcmp(boot_sha, r.boot_before, 32) == 0 || memcmp(boot_sha, r.e[kRecEntries - 1].sha, 32) == 0)
        return false;
    return r.state == RecState::Armed || r.stage < RecStage::Boot;
}

std::string upd_arm(const UpdEnv& env, RecKind kind, const std::string& file)
{
    AbConfig cfg;
    if (!ab_config(env.ab_conf, env.cmdline, cfg))
        return "no slot roles";
    int fs = funeos_slot(cfg);
    if (fs < 0 || fs != cfg.own)
        return "not on the funeos slot";
    if (env.misc.empty())
        return "no misc partition";
    uint8_t ab[kAbSize];
    AbError e = ab_read(env.misc, ab, env.io);
    if (e != AbError::Ok)
        return std::string("a/b data: ") + ab_error_name(e);
    AbSlot own = ab_slot(ab, fs);
    if (own.tries < kArmTriesMin)
        return std::to_string(own.tries) + " boot tries left, want " + std::to_string(kArmTriesMin);
    std::string name = base_of(file);
    if (name.empty() || name.size() >= kRecFile)
        return "bad file name";
    int fd = ::open(file.c_str(), O_RDONLY | O_CLOEXEC);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        if (fd >= 0)
            close(fd);
        return "no file";
    }
    UpdRecord r;
    UptHead h;
    UptError u = upt_scan(fd, (uint64_t)st.st_size, h, r.file_sha);
    close(fd);
    if (u != UptError::Ok)
        return std::string("container: ") + upt_error_name(u);
    UptSig sg;
    if (upt_sig(file + ".sig", r.file_sha, (uint64_t)st.st_size, h.seq, env.own_seq, sg) != UptError::Ok)
        return "statement seq differs from the container";
    if (sg.sign == UptSign::Unsigned)
        return "unsigned, " + sg.why;
    if (sg.sign == UptSign::Older)
        return "older";
    for (size_t i = 0; i < kRecEntries; i++) {
        std::string dev = slot_part(env, kUptNames[i], fs);
        if (dev.empty())
            return std::string("no ") + kUptNames[i] + " partition";
        if (h.e[i].size > part_bytes(env, dev))
            return std::string(kUptNames[i]) + " above its partition";
        r.e[i].name = h.e[i].name;
        r.e[i].size = h.e[i].size;
        memcpy(r.e[i].sha, h.e[i].sha, 32);
    }
    if (!part_sha(slot_part(env, "boot", fs), h.e[kRecEntries - 1].size, r.boot_before, {}, env.io))
        return "boot not read";
    uint64_t n = 0;
    if (size_of(env.data_dir + "/" + name, n) && n == (uint64_t)st.st_size)
        r.source |= kRecData;
    if (!env.card_root.empty() && size_of(env.card_root + "/" + name, n) && n == (uint64_t)st.st_size)
        r.source |= kRecCard;
    if (!r.source)
        return "file not in " + env.data_dir + " or on the card";
    r.kind = kind;
    r.target = (uint8_t)fs;
    r.file_size = (uint64_t)st.st_size;
    r.seq = h.seq;
    r.floor = env.own_seq;
    r.file = name;
    uint8_t s[kMiscSector];
    bcb_compose(s, BcbCommand::Recovery, "", &r);
    e = sector_write(env.misc, s, env.io);
    return e == AbError::Ok ? "" : std::string("misc: ") + ab_error_name(e);
}

Early upd_early(const UpdEnv& env, std::string& word, std::string& why)
{
    word.clear();
    why.clear();
    if (env.misc.empty()) {
        why = "no misc partition";
        return Early::Nothing;
    }
    uint8_t s[kMiscSector];
    AbError e = sector_read(env.misc, s, env.io);
    if (e != AbError::Ok) {
        why = std::string("misc: ") + ab_error_name(e);
        return Early::Nothing;
    }
    UpdRecord r;
    RecRead rd = rec_decode(s, r);
    AbConfig cfg;
    int fs = ab_config(env.ab_conf, env.cmdline, cfg) ? funeos_slot(cfg) : -1;
    uint8_t clear[kMiscSector];
    bcb_compose(clear, BcbCommand::Clear);
    auto cleared = [&](const std::string& w, const std::string& what) {
        word = w;
        why = what;
        AbError c = sector_write(env.misc, clear, env.io);
        if (c != AbError::Ok) {
            why += std::string(", misc: ") + ab_error_name(c);
            return Early::Nothing;
        }
        return Early::Cleared;
    };
    if (rd == RecRead::None) {
        std::string w = bcb_result(s);
        if (w.empty())
            return Early::Nothing;
        return cleared(w, "result " + w);
    }
    if (fs < 0) {
        why = "no funeos slot from ab.conf and the cmdline, record kept";
        return Early::Nothing;
    }
    if (rd == RecRead::Unknown || r.target != fs)
        return cleared("", rd == RecRead::Unknown ? "record version " + std::to_string(r.version) + " not known"
                                                  : "record for slot " + std::string(1, (char)('a' + r.target)));
    if (r.state == RecState::Armed)
        return cleared("interrupted", "armed record, interrupted");
    uint8_t boot[32];
    std::string dev = slot_part(env, "boot", fs);
    bool read = !dev.empty() && part_sha(dev, r.e[kRecEntries - 1].size, boot, {}, env.io);
    if (read && rec_stale(r, boot))
        return cleared("stale", "writing record, boot is neither image");
    why = read ? "writing record, re-armed" : "writing record, boot not read, re-armed";
    memset(s, 0, kBcbCommandSize);
    memcpy(s, bcb_text(BcbCommand::Recovery), strlen(bcb_text(BcbCommand::Recovery)));
    e = sector_write(env.misc, s, env.io);
    if (e != AbError::Ok) {
        why += std::string(", misc: ") + ab_error_name(e);
        return Early::Nothing;
    }
    return Early::Rearm;
}

}
