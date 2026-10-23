#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <linux/fs.h>
#include <string>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../sys/fat.h"
#include "../sys/fatdir.h"

namespace {

uint16_t le16(const uint8_t* p) { return (uint16_t)(p[0] | p[1] << 8); }

uint32_t le32(const uint8_t* p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

}

int main(int argc, char** argv)
{
    if (argc != 2 && !(argc == 4 && strcmp(argv[2], "--list") == 0)) {
        fprintf(stderr, "usage: funeos-fatls DEVICE [--list FILE]\n");
        return 64;
    }
    int fd = open(argv[1], O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        fprintf(stderr, "funeos-fatls: %s: %s\n", argv[1], strerror(errno));
        return 1;
    }
    uint64_t size = 0;
    struct stat st;
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode))
        size = (uint64_t)st.st_size;
    else if (ioctl(fd, BLKGETSIZE64, &size) != 0)
        size = 0;
    FILE* list = argc == 4 ? fopen(argv[3], "w") : nullptr;
    fd::FatTreeOpts o;
    if (list)
        o.on_entry = [list](const std::string& path, bool dir, const uint8_t* e) {
            fprintf(list, "%s\t%s\t%u\t%04x%04x\n", dir ? "d" : "f", path.c_str(), dir ? 0 : le32(e + 28), le16(e + 24),
                    le16(e + 22));
        };
    uint8_t s[512];
    fd::FatGeom g;
    std::string why;
    uint64_t root = 0;
    if (pread(fd, s, sizeof s, 0) == (ssize_t)sizeof s && fd::fat_geom(s, size, &g, &why) == fd::kFatClean)
        root = g.bits == 32 ? g.cluster_off(g.root_cluster) : g.root_off();
    fd::TreePass p;
    bool ok = fd::fat_tree_fd(fd, size, nullptr, p, o);
    if (list)
        fclose(list);
    close(fd);
    printf("FATLS %s dirs %zu files %llu entries %llu after a free slot %llu read %llu kB in %lld ms, root at %llu"
           "%s%s\n",
           ok ? "done" : "failed", p.dirs.size(), (unsigned long long)p.files, (unsigned long long)p.entries,
           (unsigned long long)p.after_zero, (unsigned long long)(p.read_bytes >> 10), (long long)p.ms,
           (unsigned long long)root, ok ? "" : ", ", ok ? "" : p.why.c_str());
    return ok ? 0 : 1;
}
