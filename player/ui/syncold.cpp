#include "syncold.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <iterator>
#include <sys/stat.h>
#include <unistd.h>

#include "../board/board.h"
#include "../lib/persist.h"
#include "../lib/playlists.h"
#include "../lib/taken.h"
#include "../lib/util.h"
#include "marks.h"

namespace fd {

namespace {

constexpr size_t kOldFileMax = 1u << 20;
constexpr const char *kFrom = "from", *kNew = ".new";

std::string hex(uint64_t v)
{
    char b[17];
    snprintf(b, sizeof b, "%016llx", (unsigned long long)v);
    return b;
}

bool failed(const std::string& path)
{
    fprintf(stderr, "funeos: sync old state: %s: %s\n", path.c_str(), strerror(errno ? errno : EIO));
    return false;
}

bool put_file(const std::string& path, const void* data, size_t n)
{
    errno = 0;
    return write_atomic(path, data, n, "", board::kDataMode, WriteForm::Synced) || failed(path);
}

bool copy_file(const std::string& from, const std::string& to, mode_t mode)
{
    struct stat st;
    std::vector<uint8_t> b;
    errno = 0;
    if (stat(from.c_str(), &st) != 0)
        return errno == ENOENT || failed(from);
    if (!read_file(from, b, kOldFileMax))
        return failed(from);
    return write_atomic(to, b.data(), b.size(), "", mode, WriteForm::Synced) || failed(to);
}

std::vector<std::string> names_in(const std::string& dir)
{
    std::vector<std::string> v;
    if (DIR* d = opendir(dir.c_str())) {
        while (const dirent* e = readdir(d))
            if (strcmp(e->d_name, ".") != 0 && strcmp(e->d_name, "..") != 0)
                v.push_back(e->d_name);
        closedir(d);
    }
    return v;
}

bool clear_dir(const std::string& dir)
{
    for (const std::string& n : names_in(dir)) {
        std::string path = dir + "/" + n;
        if (unlink(path.c_str()) == 0 || errno == ENOENT)
            continue;
        for (const std::string& f : names_in(path))
            unlink((path + "/" + f).c_str());
        if (rmdir(path.c_str()) != 0)
            return failed(path);
    }
    return rmdir(dir.c_str()) == 0 || errno == ENOENT || failed(dir);
}

bool is_from(const std::string& dir, uint64_t under)
{
    std::vector<uint8_t> b;
    return read_file(dir + "/" + kFrom, b, 64) && std::string(b.begin(), b.end()) == hex(under) + "\n";
}

bool copy_marks(const std::string& from, const std::string& to)
{
    return (mkdirs(to, 0700) || failed(to)) &&
           std::all_of(std::begin(kMarkOldFiles), std::end(kMarkOldFiles), [&](const char* n) {
               return copy_file(from + "/" + n, to + "/" + n, board::kDataMode);
           });
}

bool swap_in(const std::string& made, const std::string& dir)
{
    errno = 0;
    return (rename(made.c_str(), dir.c_str()) == 0 || failed(dir)) && (fsync_dir(dir_of(dir)) || failed(dir));
}

bool write_set(const std::string& data, const std::string& dir, uint64_t under, const std::vector<SyncOld::From>& from)
{
    if (is_from(dir, under))
        return std::all_of(from.begin(), from.end(), [&dir](const SyncOld::From& f) {
            std::string to = dir + "/" + f.name, made = to + kNew;
            return access(to.c_str(), F_OK) == 0 || (clear_dir(made) && copy_marks(f.dir, made) && swap_in(made, to));
        });
    std::string made = dir + kNew, id = hex(under) + "\n";
    if (!clear_dir(made) || (!mkdirs(made, 0700) && !failed(made)) ||
        !copy_file(data + "/settings.ini", made + "/settings.ini", board::kDataMode))
        return false;
    for (const SyncOld::From& f : from)
        if (!copy_marks(f.dir, made + "/" + f.name))
            return false;
    if (!put_file(made + "/" + kFrom, id.data(), id.size()) || !clear_dir(dir))
        return false;
    return swap_in(made, dir);
}

bool has_marks(const std::string& dir)
{
    for (const std::string& n : names_in(dir))
        for (const char* f : kMarkOldFiles)
            if (n.find('.') == std::string::npos && access((dir + "/" + n + "/" + f).c_str(), F_OK) == 0)
                return true;
    return false;
}

}

std::string SyncOld::card_name(uint64_t card) { return hex(card); }

SyncOld::At SyncOld::run(Job& j, uint64_t of, std::function<bool()> work, const std::string& path)
{
    if (j.at && j.of == of) {
        At at = *j.at;
        if (at == At::No)
            j.at.reset();
        return at;
    }
    j.of = of;
    j.at = std::make_shared<std::atomic<At>>(At::Later);
    auto go = [at = j.at, work = std::move(work)] { *at = work() ? At::Ready : At::No; };
    if (path.empty())
        persist_->call(std::move(go));
    else
        persist_->call(path, std::move(go), [at = j.at] { *at = At::No; });
    return At::Later;
}

SyncOld::At SyncOld::keep(uint64_t under, const std::vector<From>& from)
{
    uint64_t of = under;
    for (const From& f : from)
        of = hash64(f.name, of);
    return run(set_, of, [data = data_, dir = dir(), under, from, any = any_] {
        bool ok = write_set(data, dir, under, from);
        *any = *any || has_marks(dir);
        return ok;
    });
}

SyncOld::At SyncOld::keep_list(const std::string& file, uint64_t card, uint64_t under, uint32_t run_id)
{
    std::string mark = under ? dir() + "/list." + hex(hash64(file, card)) : "";
    return run(lists_[file], hash64(card_name(card), under ? under : run_id), [file, mark, any = any_] {
        if (!mark.empty() && access(mark.c_str(), F_OK) == 0)
            return true;
        bool ok = copy_file(file, file + kListBefore, 0644) && (mark.empty() || put_file(mark, "", 0));
        *any = *any || access((file + kListBefore).c_str(), F_OK) == 0;
        return ok;
    }, file);
}

void SyncOld::look(const std::vector<std::string>& lists, bool brought)
{
    if (brought) {
        set_ = {};
        lists_.clear();
    }
    persist_->call([dir = dir(), lists, brought, any = any_] {
        bool marks = has_marks(dir), list = false;
        if (brought && !marks)
            clear_dir(dir);
        for (const std::string& f : lists)
            list = list || access((f + kListBefore).c_str(), F_OK) == 0;
        *any = marks || list;
    });
}

}
