#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "../gfx/fblogo.h"

namespace {

int sys_ioctl(int fd, unsigned long req, void* arg) { return ioctl(fd, req, arg); }

bool funeos_runs()
{
    DIR* d = opendir("/proc");
    if (!d)
        return false;
    bool found = false;
    while (dirent* e = readdir(d)) {
        if (e->d_name[0] < '1' || e->d_name[0] > '9')
            continue;
        char path[300], comm[32] = {};
        snprintf(path, sizeof path, "/proc/%s/comm", e->d_name);
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0)
            continue;
        ssize_t n = read(fd, comm, sizeof comm - 1);
        close(fd);
        if (n == 7 && memcmp(comm, "funeos\n", 7) == 0) {
            found = true;
            break;
        }
    }
    closedir(d);
    return found;
}

bool busy() { return access("/tmp/funeos/funeos.booted", F_OK) == 0 || funeos_runs(); }

}

int main(int argc, char** argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: funeos-fblogo JPEG\n");
        return 1;
    }
    int fb = open("/dev/fb0", O_RDWR | O_CLOEXEC);
    if (fb < 0) {
        fprintf(stderr, "fblogo: /dev/fb0: %s\n", strerror(errno));
        return 1;
    }
    int kmsg = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    int rc = fd::fblogo_run(argv[1], {fb, sys_ioctl, nullptr, busy}, kmsg);
    if (kmsg >= 0)
        close(kmsg);
    close(fb);
    return rc;
}
