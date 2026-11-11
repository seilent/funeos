#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <linux/fs.h>
#include <string>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#include "../lib/artstore.h"
#include "../sys/fat.h"
#include "../sys/fatdir.h"

int main(int argc, char** argv)
{
    const char* list_path = nullptr;
    const char* sync_dir = nullptr;
    std::vector<std::string> subs;
    bool utf8 = false, art = false, args = argc >= 2;
    for (int i = 2; args && i < argc; i++)
        if (strcmp(argv[i], "--list") == 0 && i + 1 < argc)
            list_path = argv[++i];
        else if (strcmp(argv[i], "--sync") == 0 && i + 1 < argc)
            sync_dir = argv[++i];
        else if (strcmp(argv[i], "--utf8") == 0)
            utf8 = true;
        else if (strcmp(argv[i], "--sub") == 0 && i + 1 < argc)
            for (std::string all = argv[++i];;) {
                size_t c = all.find(',');
                subs.push_back(all.substr(0, c));
                args = args && !subs.back().empty();
                if (c == std::string::npos)
                    break;
                all = all.substr(c + 1);
            }
        else if (strcmp(argv[i], "--rule") == 0 && i + 1 < argc && strcmp(argv[++i], "art") == 0)
            art = true;
        else
            args = false;
    if (!args) {
        fprintf(stderr, "usage: funeos-fatls DEVICE [--sync DIR] [--utf8] [--sub P[,P]] [--rule art] [--list FILE]\n");
        return 64;
    }
    long long sync_ms = -1;
    if (sync_dir) {
        timespec t0, t1;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        int dfd = open(sync_dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        bool synced = dfd >= 0 && syncfs(dfd) == 0;
        int err = errno;
        if (dfd >= 0)
            close(dfd);
        clock_gettime(CLOCK_MONOTONIC, &t1);
        sync_ms = (t1.tv_sec - t0.tv_sec) * 1000LL + (t1.tv_nsec - t0.tv_nsec) / 1000000;
        if (!synced) {
            fprintf(stderr, "funeos-fatls: syncfs %s: %s\n", sync_dir, strerror(err));
            return 1;
        }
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
    FILE* list = list_path ? fopen(list_path, "w") : nullptr;
    std::string at, bitmap;
    fd::FatTreeOpts o;
    o.utf8 = utf8;
    o.why_at = &at;
    o.subs = subs;
    if (art)
        o.rule = fd::art_tree_rule;
    o.on_bitmap = [&bitmap](uint64_t bytes, int64_t ms, uint64_t used) {
        bitmap = ", bitmap " + std::to_string(bytes) + " bytes in " + std::to_string(ms) + " ms, " +
                 std::to_string(used) + " set";
    };
    if (list)
        o.on_entry = [list](const std::string& path, bool dir, uint64_t bytes, uint32_t stamp) {
            if (!dir)
                fprintf(list, "f\t%s\t%llu\t%08x\n", path.c_str(), (unsigned long long)bytes, stamp);
        };
    uint8_t s[512];
    fd::FatGeom g;
    fd::ExfatGeom x;
    std::string why;
    uint64_t root = 0, cluster = 0;
    bool walked = false;
    if (pread(fd, s, sizeof s, 0) == (ssize_t)sizeof s) {
        if (!memcmp(s + 3, "EXFAT   ", 8)) {
            if (fd::exfat_geom(s, size, &x, &why)) {
                root = x.cluster_off(x.root_cluster);
                cluster = x.csize();
                walked = true;
            }
        } else if (fd::fat_geom(s, size, &g, &why) == fd::kFatClean) {
            root = g.bits == 32 ? g.cluster_off(g.root_cluster) : g.root_off();
            cluster = (uint64_t)g.spc * 512;
        }
    }
    fd::TreePass p;
    bool ok = fd::fat_tree_fd(fd, size, nullptr, p, o);
    if (list) {
        std::vector<std::string> rel(p.dirs.size());
        for (size_t i = 0; i < p.dirs.size(); i++) {
            const fd::TreeDir& d = p.dirs[i];
            rel[i] = d.parent == ~0u || rel[d.parent].empty() ? d.name : rel[d.parent] + "/" + d.name;
            fprintf(list, "d\t%s\t%016llx\t%016llx\n", rel[i].empty() ? "." : rel[i].c_str(),
                    (unsigned long long)d.digest, (unsigned long long)d.names);
        }
        fclose(list);
    }
    close(fd);
    std::string sync = sync_ms < 0 ? "" : ", sync " + std::to_string(sync_ms) + " ms";
    printf("FATLS %s dirs %zu files %llu entries %llu after a free slot %llu read %llu kB in %lld ms, root at %llu, "
           "cluster %llu%s%s%s%s%s%s\n",
           ok ? "done" : "failed", p.dirs.size(), (unsigned long long)p.files, (unsigned long long)p.entries,
           (unsigned long long)p.after_zero, (unsigned long long)(p.read_bytes >> 10), (long long)p.ms,
           (unsigned long long)root, (unsigned long long)cluster, sync.c_str(), bitmap.c_str(), ok ? "" : ", ",
           ok ? "" : p.why.c_str(), ok || !walked ? "" : " in /", ok || !walked ? "" : at.c_str());
    return ok ? 0 : 1;
}
