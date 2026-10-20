#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <linux/fs.h>
#include <string>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#include "../lib/util.h"
#include "../sys/fat.h"

namespace {

int usage()
{
    fprintf(stderr, "usage: funeos-fatck [--claim PATH] [--out FILE]\n"
                    "       funeos-fatck --probe PATH --record FILE\n");
    return 64;
}

int size_of(int fd, uint64_t* size, bool need_blk)
{
    struct stat st;
    if (fstat(fd, &st) != 0)
        return fd::kFatIo;
    if (S_ISREG(st.st_mode) && !need_blk) {
        *size = (uint64_t)st.st_size;
        return 0;
    }
    if (!S_ISBLK(st.st_mode))
        return fd::kFatNotChecked;
    int ss = 0;
    if (ioctl(fd, BLKSSZGET, &ss) != 0)
        return fd::kFatIo;
    if (ss != 512)
        return fd::kFatNotChecked;
    return ioctl(fd, BLKGETSIZE64, size) == 0 ? 0 : fd::kFatIo;
}

[[noreturn]] void finish(const std::string& out, const fd::FatCheck& c)
{
    std::string text = fd::fat_results(c);
    if (out.empty())
        fputs(text.c_str(), stdout);
    else
        fd::write_atomic(out, text.data(), text.size());
    fflush(stdout);
    _exit(c.exit);
}

[[noreturn]] void stop(const std::string& out, int code, const char* why)
{
    fd::FatCheck c;
    c.exit = code;
    c.why = why;
    finish(out, c);
}

int probe(const std::string& path, const std::string& record)
{
    int f = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (f < 0)
        return fd::kFatIo;
    uint64_t size = 0;
    int rc = size_of(f, &size, false);
    if (rc) {
        close(f);
        return rc == fd::kFatNotChecked ? fd::kFatClean : rc;
    }
    fd::FatFdReader r(f);
    fd::FatVolume v;
    rc = fd::fat_volume(r, size, &v);
    close(f);
    if (rc == fd::kFatIo)
        return fd::kFatIo;
    if (rc == fd::kFatNotChecked)
        return fd::kFatClean;
    if (rc != fd::kFatClean)
        return fd::kFatProbeCheck;
    std::vector<uint8_t> text;
    fd::read_file(record, text, 64 << 10);
    return fd::fat_probe(v, std::string(text.begin(), text.end()));
}

}

int main(int argc, char** argv)
{
    std::string claim, out, probe_path, record;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (i + 1 >= argc)
            return usage();
        if (a == "--claim")
            claim = argv[++i];
        else if (a == "--out")
            out = argv[++i];
        else if (a == "--probe")
            probe_path = argv[++i];
        else if (a == "--record")
            record = argv[++i];
        else
            return usage();
    }
    if (!probe_path.empty()) {
        if (record.empty() || !claim.empty() || !out.empty())
            return usage();
        return probe(probe_path, record);
    }
    if (!record.empty())
        return usage();
    int f = 3;
    if (!claim.empty()) {
        f = open(claim.c_str(), O_RDONLY | O_EXCL | O_CLOEXEC);
        if (f < 0)
            stop(out, fd::kFatIo, errno == EBUSY ? "busy" : "open");
    }
    uint64_t size = 0;
    int rc = size_of(f, &size, claim.empty());
    if (rc)
        stop(out, rc, rc == fd::kFatIo ? "io" : "device");
    uint8_t s[512];
    fd::FatFdReader r(f);
    if (r.read(0, s, sizeof s))
        stop(out, fd::kFatIo, "io");
    fd::FatGeom g;
    std::string why;
    if (fd::fat_geom(s, size, &g, &why) == fd::kFatClean && fd::fat_limit(g.need()))
        stop(out, fd::kFatIo, "limit");
    fd::FatAlloc a;
    finish(out, fd::fat_check(r, size, a));
}
