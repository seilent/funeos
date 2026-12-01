#include "glload.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../board/board.h"
#include "../lib/md5.h"

namespace glc {

namespace {

void* lib = nullptr;
void* (*proc)(const char*) = nullptr;

bool fd_md5(int fd, std::string& out)
{
    fd::Md5 m;
    unsigned char b[65536];
    ssize_t r;
    while ((r = read(fd, b, sizeof b)) > 0 || (r < 0 && errno == EINTR))
        if (r > 0)
            m.update(b, (size_t)r);
    if (r < 0)
        return false;
    out = m.hex();
    return true;
}

}

bool gl_open(const char* path, std::string& why)
{
    if (lib) {
        why = "a second library, the form loads one file";
        return false;
    }
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        why = strerror(errno);
        return false;
    }
    struct stat st{};
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        why = "not a regular file";
        close(fd);
        return false;
    }
    std::string sum;
    if (!fd_md5(fd, sum)) {
        why = std::string("md5 read: ") + strerror(errno);
        close(fd);
        return false;
    }
    if (sum != fd::board::kGlVersion) {
        why = "md5 " + sum + ", want " + fd::board::kGlVersion;
        close(fd);
        return false;
    }
    char at[32];
    snprintf(at, sizeof at, "/proc/self/fd/%d", fd);
    lib = dlopen(at, RTLD_NOW | RTLD_GLOBAL);
    if (!lib) {
        const char* e = dlerror();
        why = e ? e : "dlopen";
        close(fd);
        return false;
    }
    close(fd);
    proc = (void* (*)(const char*))dlsym(lib, "eglGetProcAddress");
    return true;
}

void gl_ready() {}

void* gl_sym(const char* name)
{
    void* p = lib ? dlsym(lib, name) : nullptr;
    return p || !proc ? p : proc(name);
}

}
