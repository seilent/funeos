#include "lrcstore.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#include "lrc.h"
#include "util.h"

namespace fd {

std::string lrc_store_dir(const std::string& dir) { return dir + "/lyrics"; }

std::string lrc_store_path(const std::string& dir, const std::string& rel)
{
    uint64_t key = hash64(rel);
    char b[40];
    snprintf(b, sizeof b, "/%02x/%016llx.lrc", (unsigned)(key & 0xFF), (unsigned long long)key);
    return lrc_store_dir(dir) + b;
}

LrcCode lrc_store_put(const std::string& dir, const std::string& rel, const std::string& text, uint64_t cap,
                      int64_t now_s)
{
    std::vector<std::string> plain;
    bool cut = false;
    std::vector<LrcLine> lines = lrc_parse((const uint8_t*)text.data(), text.size(), &plain, &cut);
    if (cut)
        return LrcCode::TooBig;
    if (lines.empty() && plain.empty())
        return LrcCode::BadValue;
    std::string path = lrc_store_path(dir, rel);
    std::vector<uint8_t> old;
    std::vector<LrcLine> was;
    if (read_file(path, old, kLrcCap))
        was = lrc_parse(old.data(), old.size());
    if (lines.empty() && !was.empty())
        return LrcCode::Synced;
    if (!lines.empty() && lrc_level(lines) < lrc_level(was))
        return LrcCode::Syllable;
    errno = 0;
    if (!mkdirs(dir_of(path)) || !write_atomic(path, text.data(), text.size(), path + ".part")) {
        int err = errno;
        unlink((path + ".part").c_str());
        return err == EROFS ? LrcCode::ReadOnly : err == ENOSPC ? LrcCode::NoSpace : LrcCode::WriteError;
    }
    lrc_store_evict(dir, cap, path, now_s);
    return LrcCode::Ok;
}

LrcCode lrc_store_del(const std::string& dir, const std::string& rel)
{
    std::string path = lrc_store_path(dir, rel);
    if (unlink(path.c_str()) != 0)
        return errno == ENOENT ? LrcCode::Ok : errno == EROFS ? LrcCode::ReadOnly : LrcCode::WriteError;
    fsync_dir(dir_of(path));
    return LrcCode::Ok;
}

void lrc_store_evict(const std::string& dir, uint64_t cap, const std::string& keep, int64_t now_s)
{
    struct Entry {
        std::string path;
        uint64_t bytes;
        int64_t mtime;
    };
    std::vector<Entry> all;
    uint64_t total = 0;
    std::string top = lrc_store_dir(dir);
    DIR* d = opendir(top.c_str());
    if (!d)
        return;
    while (dirent* s = readdir(d)) {
        if (strlen(s->d_name) != 2)
            continue;
        std::string sub = top + "/" + s->d_name;
        DIR* sd = opendir(sub.c_str());
        if (!sd)
            continue;
        while (dirent* f = readdir(sd)) {
            std::string fn = f->d_name, p = sub + "/" + fn;
            struct stat st;
            if (fn.size() < 4 || fn.compare(fn.size() - 4, 4, ".lrc") != 0 || stat(p.c_str(), &st) != 0)
                continue;
            Entry e{p, (uint64_t)st.st_blocks * 512, std::min<int64_t>((int64_t)st.st_mtime, now_s)};
            total += e.bytes;
            all.push_back(std::move(e));
        }
        closedir(sd);
    }
    closedir(d);
    std::sort(all.begin(), all.end(), [](const Entry& a, const Entry& b) { return a.mtime < b.mtime; });
    for (const Entry& e : all) {
        if (total <= cap)
            break;
        if (e.path == keep)
            continue;
        if (unlink(e.path.c_str()) == 0)
            total -= e.bytes;
    }
}

}
