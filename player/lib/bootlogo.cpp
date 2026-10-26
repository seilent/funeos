#include "bootlogo.h"

#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <unistd.h>
#include <vector>

#include "art.h"
#include "md5.h"
#include "util.h"

namespace fd {

namespace {

constexpr size_t kBootLogoMax = 4u << 20;

std::string jpg_of(const std::string& dir) { return dir + "/bootlogo.jpg"; }
std::string md5_of(const std::string& dir) { return dir + "/bootlogo.md5"; }
std::string tmp_of(const std::string& dir) { return dir + "/bootlogo.jpg.tmp"; }

std::string md5_hex(const std::vector<uint8_t>& b)
{
    Md5 m;
    m.update(b.data(), b.size());
    return m.hex();
}

bool write_synced(const std::string& path, const std::vector<uint8_t>& b)
{
    int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (fd < 0)
        return false;
    size_t at = 0;
    while (at < b.size()) {
        ssize_t n = write(fd, b.data() + at, b.size() - at);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        at += (size_t)n;
    }
    bool ok = at == b.size() && fsync(fd) == 0;
    return ::close(fd) == 0 && ok;
}

bool pair_in(const std::string& dir, const std::string& from)
{
    std::vector<uint8_t> b;
    if (!read_file(from, b, kBootLogoMax) || b.empty())
        return false;
    std::string sum = md5_hex(b) + "\n";
    unlink(md5_of(dir).c_str());
    fsync_dir(dir);
    if (from == tmp_of(dir)) {
        if (rename(from.c_str(), jpg_of(dir).c_str()) != 0)
            return false;
    } else if (!write_atomic(jpg_of(dir), b.data(), b.size(), dir + "/bootlogo.stock.tmp")) {
        return false;
    }
    if (!fsync_dir(dir))
        return false;
    return write_atomic(md5_of(dir), sum.data(), sum.size());
}

}

BootLogoMade bootlogo_convert(int fd, const std::string& dir, int w, int h, Arena& arena,
                              const std::atomic<bool>* stop)
{
    BootLogoMade m;
    std::vector<uint8_t> out;
    m.code = encode_cover(fd, w, h, kBootLogoQuality, arena, out, stop, &m.why);
    if (m.code != CoverCode::Ok)
        return m;
    m.written = write_synced(tmp_of(dir), out);
    if (!m.written) {
        unlink(tmp_of(dir).c_str());
        m.why = "cannot write " + tmp_of(dir);
    }
    return m;
}

bool bootlogo_keep(const std::string& dir) { return pair_in(dir, tmp_of(dir)); }

void bootlogo_drop(const std::string& dir) { unlink(tmp_of(dir).c_str()); }

bool bootlogo_stock(const std::string& dir, const std::string& src) { return pair_in(dir, src); }

void bootlogo_clear(const std::string& dir)
{
    unlink(md5_of(dir).c_str());
    fsync_dir(dir);
    unlink(jpg_of(dir).c_str());
    unlink(tmp_of(dir).c_str());
    fsync_dir(dir);
}

BootLogoState bootlogo_state(const std::string& dir)
{
    BootLogoState st;
    std::vector<uint8_t> b, sum;
    bool jpg = read_file(jpg_of(dir), b, kBootLogoMax), md5 = read_file(md5_of(dir), sum, 64);
    st.present = jpg || md5 || access(jpg_of(dir).c_str(), F_OK) == 0 || access(md5_of(dir).c_str(), F_OK) == 0;
    std::string want(sum.begin(), sum.end());
    while (!want.empty() && (want.back() == '\n' || want.back() == ' '))
        want.pop_back();
    st.valid = jpg && md5 && !b.empty() && want == md5_hex(b);
    return st;
}

BootLogoFix bootlogo_reconcile(int word, const BootLogoState& st)
{
    BootLogoFix f;
    f.word = word;
    if (word != kBootFune && !st.valid) {
        f.word = kBootFune;
        f.toast = true;
        f.clear = st.present;
    } else if (word == kBootFune && st.present) {
        f.clear = true;
    }
    return f;
}

const char* bootlogo_reason(CoverCode c)
{
    switch (c) {
    case CoverCode::Ok:
    case CoverCode::Stopped:
        return "";
    case CoverCode::NotPicture:
        return "not a jpeg or png";
    case CoverCode::TooLarge:
        return "picture too large";
    case CoverCode::TooSmall:
        return "picture too small";
    case CoverCode::Capped:
        return "progressive jpeg too large";
    case CoverCode::ColorSpace:
        return "unsupported color space";
    case CoverCode::Interlaced:
        return "interlaced png";
    case CoverCode::Memory:
        return "out of memory";
    case CoverCode::Bad:
        break;
    }
    return "picture not readable";
}

}
