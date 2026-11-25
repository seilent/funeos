#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>

namespace {

struct EfuseRead {
    const char* name;
    uint32_t len;
    uint32_t offset;
    uint8_t* buf;
};

static_assert(sizeof(void*) != 4 || (sizeof(EfuseRead) == 16 && offsetof(EfuseRead, len) == 4 &&
                                     offsetof(EfuseRead, offset) == 8 && offsetof(EfuseRead, buf) == 12),
              "soc_efuse.ko reads {name, len, offset, buf} as four 32 bit words");

constexpr char kDev[] = "/dev/efuse-string-version";
constexpr unsigned long kRead = 0xc0046cc8;

}

int main(int argc, char**)
{
    if (argc != 1) {
        fprintf(stderr, "usage: funeos-socid\n");
        return 2;
    }
    int fd = open(kDev, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        fprintf(stderr, "funeos-socid: %s: %s\n", kDev, strerror(errno));
        return 1;
    }
    uint8_t buf[2] = {};
    EfuseRead r = {"SOC_INFO", sizeof buf, 0, buf};
    if (ioctl(fd, kRead, &r) != 0) {
        fprintf(stderr, "funeos-socid: SOC_INFO read: %s\n", strerror(errno));
        close(fd);
        return 1;
    }
    close(fd);
    printf("0x%04x\n", (unsigned)(buf[0] | buf[1] << 8));
    return 0;
}
