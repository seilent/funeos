#include "bytes.h"

#include <cerrno>
#include <sys/stat.h>

#include "../core/ifaces.h"
#include "../lib/util.h"
#include "../link/frame.h"

namespace fd {

namespace {

bool own_dir(const std::string& dir)
{
    mkdirs(dir_of(dir));
    if (mkdir(dir.c_str(), 0700) != 0 && errno != EEXIST)
        return false;
    return chmod(dir.c_str(), 0700) == 0;
}

}

bool sync_file_write(const std::string& path, const char* magic, const std::string& body)
{
    std::string d;
    d.reserve(body.size() + 9);
    d.append(magic, 4);
    d.push_back((char)kSyncFileVersion);
    d += body;
    uint32_t crc = crc32(d.data(), d.size());
    for (int i = 0; i < 4; i++)
        d.push_back((char)(crc >> (8 * i)));
    bool ok = own_dir(dir_of(path)) && write_atomic(path, d.data(), d.size(), "", 0600);
    link_wipe(&d[0], d.size());
    return ok;
}

SyncGot sync_file_read(const std::string& path, const char* magic, size_t cap, std::vector<uint8_t>& body,
                       std::string& why)
{
    errno = 0;
    if (!read_file(path, body, cap)) {
        if (errno == ENOENT)
            return SyncGot::absent;
        why = errno ? strerror(errno) : "size";
        return SyncGot::bad;
    }
    if (body.size() < 9 || memcmp(body.data(), magic, 4)) {
        why = "form";
        return SyncGot::bad;
    }
    uint32_t crc = 0;
    for (int i = 4; i-- > 0;)
        crc = crc << 8 | body[body.size() - 4 + (size_t)i];
    if (crc32(body.data(), body.size() - 4) != crc) {
        why = "crc";
        return SyncGot::bad;
    }
    if (body[4] > kSyncFileVersion)
        return SyncGot::newer;
    if (body[4] != kSyncFileVersion) {
        why = "form";
        return SyncGot::bad;
    }
    body.erase(body.end() - 4, body.end());
    body.erase(body.begin(), body.begin() + 5);
    return SyncGot::ok;
}

}
