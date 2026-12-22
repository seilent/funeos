#include "sinks.h"

#include <cerrno>
#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../lib/util.h"
#include "ipc.h"
#include "manifest.h"

namespace fd {

namespace {

bool hex_lower(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }

bool art_name_ok(const std::string& n, const char* dir)
{
    size_t end = n.size() >= 4 ? n.size() - 4 : 0;
    if (n.size() < 22 || n.size() > 25 || n[16] != '-' || n.compare(end, 4, ".jpg") != 0 || n[17] == '0')
        return false;
    for (size_t i = 0; i < 16; i++)
        if (!hex_lower(n[i]))
            return false;
    for (size_t i = 17; i < end; i++)
        if (n[i] < '0' || n[i] > '9')
            return false;
    return n.compare(14, 2, dir) == 0;
}

}

std::string svc_sink_dir(const std::string& card_dir, const std::string& id) { return card_dir + "/svcsink/" + id; }

std::string svc_lyrics_path(const std::string& card_dir, const std::string& id, uint64_t key)
{
    return lrc_store_path(svc_sink_dir(card_dir, id), svc_track_path(id, key));
}

LrcCode svc_lyrics_put(const std::string& card_dir, const std::string& id, uint64_t key, const std::string& text,
                       int64_t now_s)
{
    if (card_dir.empty() || !svc_id_ok(id))
        return LrcCode::BadValue;
    return lrc_store_put(svc_sink_dir(card_dir, id), svc_track_path(id, key), text, kSvcLyricsCap, now_s);
}

std::string svc_art_name(const std::string& ref, int px)
{
    char b[40];
    snprintf(b, sizeof b, "%016" PRIx64 "-%d.jpg", hash64(ref), px);
    return b;
}

std::string svc_art_path(const std::string& card_dir, const std::string& id, const std::string& name)
{
    return svc_sink_dir(card_dir, id) + "/art/" + name.substr(14, 2) + "/" + name;
}

bool svc_art_put(const std::string& path, const std::vector<uint8_t>& b, int64_t now_s, int64_t& mtime)
{
    if (!mkdirs(dir_of(path)))
        return false;
    std::string part = path + ".part";
    int fd = ::open(part.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (fd < 0)
        return false;
    bool ok = true;
    for (size_t at = 0; ok && at < b.size();) {
        ssize_t w = write(fd, b.data() + at, b.size() - at);
        if (w < 0 && errno == EINTR)
            continue;
        ok = w > 0;
        at += ok ? (size_t)w : 0;
    }
    int64_t t = now_s & ~(int64_t)1;
    struct timespec ts[2] = {{(time_t)t, 0}, {(time_t)t, 0}};
    ok = ok && fsync(fd) == 0 && futimens(fd, ts) == 0;
    ok = ::close(fd) == 0 && ok;
    if (!ok || rename_sync(part.c_str(), path.c_str()) != 0) {
        unlink(part.c_str());
        return false;
    }
    mtime = t;
    return true;
}

std::vector<SvcArtListed> svc_art_list(const std::string& card_dir, const std::string& id)
{
    std::vector<SvcArtListed> out;
    std::string root = svc_sink_dir(card_dir, id) + "/art/";
    for (int i = 0; i < 256; i++) {
        char sub[3];
        snprintf(sub, sizeof sub, "%02x", i);
        DIR* d = opendir((root + sub).c_str());
        if (!d)
            continue;
        std::vector<std::string> gone;
        while (dirent* e = readdir(d)) {
            std::string n = e->d_name;
            struct stat st;
            if (n == "." || n == ".." || fstatat(dirfd(d), e->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0 ||
                !S_ISREG(st.st_mode))
                continue;
            if (!art_name_ok(n, sub))
                gone.push_back(n);
            else
                out.push_back({n, (uint64_t)st.st_size, (int64_t)st.st_mtime});
        }
        for (const std::string& n : gone)
            unlinkat(dirfd(d), n.c_str(), 0);
        closedir(d);
    }
    return out;
}

}
