#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <initializer_list>
#include <sys/ioctl.h>
#include <unistd.h>

namespace {

constexpr unsigned long kIoctl = 30000;

enum : uint32_t {
    kQueryChipIdentity = 1,
    kReadRegister = 22,
    kQueryPower = 31,
    kVersion = 41,
    kChipInfo = 42,
};

enum : uint32_t { kHw3D = 1, kHw2D = 2 };

constexpr uint32_t kPowerOn = 0;

struct Args {
    uint64_t in, in_size, out, out_size;
};

struct Identity {
    uint32_t model, revision, date, features, minor[7], streams, pixel_pipes, resolve_pipes, instructions, constants,
        varyings, cores, product, flags, eco, customer, platform;
};

struct Iface {
    uint32_t command, hw, core;
    int32_t status;
    uint64_t handle;
    uint32_t pid, engine, ignore_tls, commit_mutex;
    union {
        struct {
            int32_t major, minor, patch;
            uint32_t build;
        } version;
        struct {
            int32_t count;
            uint32_t types[10], ids[10];
        } chips;
        Identity ident;
        struct {
            uint32_t address, data;
        } reg;
        struct {
            uint32_t state, idle;
        } power;
        uint8_t raw[360];
    } u;
};

static_assert(sizeof(Args) == 32, "DRIVER_ARGS");
static_assert(offsetof(Iface, handle) == 16 && offsetof(Iface, u) == 40 && sizeof(Iface) == 400, "gcsHAL_INTERFACE");
static_assert(sizeof(Identity) == 92 && offsetof(Identity, product) == 72 && offsetof(Identity, customer) == 84,
              "gcsHAL_QUERY_CHIP_IDENTITY");

int dev = -1;

bool call(Iface& f, uint32_t command, uint32_t hw)
{
    f.command = command;
    f.hw = hw;
    f.core = 0;
    Args a = {(uint64_t)(uintptr_t)&f, sizeof f, (uint64_t)(uintptr_t)&f, sizeof f};
    if (ioctl(dev, kIoctl, &a) != 0) {
        printf("ioctl command %u hw %u: %s\n", command, hw, strerror(errno));
        return false;
    }
    return true;
}

bool identity(uint32_t hw, const char* name, Identity* out)
{
    Iface f{};
    if (!call(f, kQueryChipIdentity, hw))
        return false;
    const Identity& i = f.u.ident;
    printf("RESULT ident %s status %d model 0x%x revision 0x%x date 0x%x product 0x%x eco 0x%x customer 0x%x flags 0x%x "
           "platform 0x%x\n",
           name, f.status, i.model, i.revision, i.date, i.product, i.eco, i.customer, i.flags, i.platform);
    printf("RESULT ident %s features 0x%08x minor 0x%08x 0x%08x 0x%08x 0x%08x 0x%08x 0x%08x 0x%08x\n", name, i.features,
           i.minor[0], i.minor[1], i.minor[2], i.minor[3], i.minor[4], i.minor[5], i.minor[6]);
    printf("RESULT ident %s streams %u pixel_pipes %u resolve_pipes %u instructions %u constants %u varyings %u "
           "cores %u\n",
           name, i.streams, i.pixel_pipes, i.resolve_pipes, i.instructions, i.constants, i.varyings, i.cores);
    *out = i;
    return f.status == 0;
}

}

int main(int argc, char** argv)
{
    const char* path = argc > 1 ? argv[1] : "/dev/galcore";
    if (argc > 2) {
        fprintf(stderr, "usage: funeos-gcprobe [DEV]\n");
        return 2;
    }
    dev = open(path, O_RDWR | O_CLOEXEC);
    if (dev < 0) {
        fprintf(stderr, "funeos-gcprobe: %s: %s\n", path, strerror(errno));
        return 1;
    }
    bool pass = true;
    Iface v{};
    pass &= call(v, kVersion, kHw2D);
    printf("RESULT version status %d %d.%d.%d build %u\n", v.status, v.u.version.major, v.u.version.minor,
           v.u.version.patch, v.u.version.build);
    pass &= v.status == 0 && v.u.version.major == 6 && v.u.version.minor == 2 && v.u.version.patch == 4 &&
            v.u.version.build == 190076;
    Iface c{};
    bool has2d = false;
    if (call(c, kChipInfo, kHw2D)) {
        printf("RESULT chips status %d count %d", c.status, c.u.chips.count);
        for (int i = 0; i < c.u.chips.count && i < 10; i++) {
            printf(" type %u id %u", c.u.chips.types[i], c.u.chips.ids[i]);
            has2d |= c.u.chips.types[i] == kHw2D;
        }
        printf("\n");
    }
    if (!has2d) {
        printf("RESULT no 2D core in the chip list\n");
        close(dev);
        return 1;
    }
    Identity i3{}, i2{};
    identity(kHw3D, "3d", &i3);
    pass &= identity(kHw2D, "2d", &i2) && i2.model == 0x520 && i2.revision == 0x5341;
    Iface p{};
    bool on = call(p, kQueryPower, kHw2D) && p.status == 0 && p.u.power.state == kPowerOn;
    printf("RESULT power 2d status %d state %u idle %u\n", p.status, p.u.power.state, p.u.power.idle);
    for (uint32_t r : {0x004u, 0x018u, 0x01Cu, 0x020u, 0x024u, 0x028u, 0x02Cu, 0x030u, 0x034u, 0x0A8u, 0x0E8u}) {
        Iface f{};
        f.u.reg.address = r;
        if (call(f, kReadRegister, kHw2D))
            printf("RESULT reg 2d 0x%03x status %d value 0x%08x\n", r, f.status, f.u.reg.data);
        if (on && r == 0x020u)
            pass &= f.status == 0 && f.u.reg.data == 0x520;
        if (on && r == 0x024u)
            pass &= f.status == 0 && f.u.reg.data == 0x5341;
    }
    if (!on)
        printf("RESULT reg 2d not checked, core not powered on\n");
    close(dev);
    printf("RESULT %s\n", pass ? "pass" : "FAIL");
    return pass ? 0 : 1;
}
