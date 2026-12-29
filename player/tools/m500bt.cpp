#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <string_view>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>
#include <vector>

#include "../board/board.h"
#include "../lib/util.h"

namespace {

static_assert(std::string_view(fd::board::kName) == "m500", "funeos-m500bt powers the M500's WCN3950 only");

constexpr size_t kNvmCap = 65536;
constexpr size_t kSetHeader = 4;
constexpr size_t kTagHeader = 12;
constexpr uint8_t kTypeOuter = 4;
constexpr uint8_t kTypeTags = 2;
constexpr uint16_t kTagAddr = 2;
constexpr uint16_t kAddrBytes = 6;
constexpr unsigned long kBtPowerSet = 0xbfad;
constexpr unsigned long kUartClockVote = 0x54ed;
constexpr char kBtPower[] = "/dev/btpower";
constexpr char kUart[] = "/dev/ttyHS0";
constexpr unsigned kAttachBound = 20;

int fail(const std::string& why)
{
    fprintf(stderr, "funeos-m500bt: %s\n", why.c_str());
    return 1;
}

std::string err(const std::string& what) { return what + ": " + strerror(errno); }

uint32_t rd32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

uint16_t rd16(const uint8_t* p) { return (uint16_t)(p[0] | p[1] << 8); }

std::string num(size_t v) { return std::to_string(v); }

bool parse_addr(const char* s, uint8_t out[kAddrBytes])
{
    if (strlen(s) != 3 * kAddrBytes - 1)
        return false;
    for (size_t i = 0; i < kAddrBytes; i++) {
        int hi = fd::hex_nibble(s[3 * i]), lo = fd::hex_nibble(s[3 * i + 1]);
        if (hi < 0 || lo < 0 || (i + 1 < kAddrBytes && s[3 * i + 2] != ':'))
            return false;
        out[kAddrBytes - 1 - i] = (uint8_t)(hi << 4 | lo);
    }
    return true;
}

bool find_addr(const std::vector<uint8_t>& f, size_t& at, std::string& why)
{
    size_t off = 0;
    if (f.size() < kSetHeader) {
        why = "shorter than a set header";
        return false;
    }
    uint32_t tl = rd32(f.data());
    if ((tl & 0xff) == kTypeOuter) {
        off = kSetHeader;
        if (f.size() < off + kSetHeader) {
            why = "a type 4 header with no set after it";
            return false;
        }
        tl = rd32(f.data() + off);
    }
    if ((tl & 0xff) != kTypeTags) {
        why = "the set at offset " + num(off) + " is type " + num(tl & 0xff) + ", not 2";
        return false;
    }
    size_t len = tl >> 8, base = off + kSetHeader, idx = 0;
    if (f.size() < base + len) {
        why = "the set of " + num(len) + " bytes at offset " + num(base) + " runs past the file's " + num(f.size());
        return false;
    }
    bool found = false;
    while (idx + kTagHeader <= len) {
        const uint8_t* t = f.data() + base + idx;
        uint16_t id = rd16(t), n = rd16(t + 2);
        if (len < idx + kTagHeader + n) {
            why = "tag " + num(id) + " at offset " + num(base + idx) + " runs past the set";
            return false;
        }
        if (id == kTagAddr) {
            if (found) {
                why = "a second tag 2 at offset " + num(base + idx);
                return false;
            }
            if (n != kAddrBytes) {
                why = "tag 2 at offset " + num(base + idx) + " has " + num(n) + " bytes, not 6";
                return false;
            }
            at = base + idx + kTagHeader;
            found = true;
        }
        idx += kTagHeader + n;
    }
    if (idx != len) {
        why = "the tags end at offset " + num(base + idx) + ", the set at " + num(base + len);
        return false;
    }
    if (!found) {
        why = "no tag 2 in the set";
        return false;
    }
    return true;
}

bool load(const std::string& in, std::vector<uint8_t>& f, size_t& at, std::string& why)
{
    if (!fd::read_file(in, f, kNvmCap)) {
        why = err("read " + in);
        return false;
    }
    if (!find_addr(f, at, why)) {
        why = in + ": " + why;
        return false;
    }
    return true;
}

int addr(const std::string& in)
{
    std::vector<uint8_t> f;
    size_t at = 0;
    std::string why;
    if (!load(in, f, at, why))
        return fail(why);
    for (size_t i = 0; i < kAddrBytes; i++)
        printf(i ? ":%02x" : "%02x", f[at + kAddrBytes - 1 - i]);
    printf("\n");
    return 0;
}

int nvm(const std::string& in, const std::string& out, const char* text)
{
    uint8_t a[kAddrBytes];
    if (!parse_addr(text, a))
        return fail("the address is not six hex octets");
    std::vector<uint8_t> f;
    size_t at = 0;
    std::string why;
    if (!load(in, f, at, why))
        return fail(why);
    memcpy(f.data() + at, a, kAddrBytes);
    if (!fd::write_atomic(out, f.data(), f.size()))
        return fail(err("write " + out));
    std::vector<uint8_t> back;
    if (!fd::read_file(out, back, kNvmCap))
        return fail(err("read back " + out));
    if (back != f)
        return fail(out + " reads back other bytes");
    return 0;
}

bool raw_at(int fd, speed_t speed)
{
    termios t;
    if (tcgetattr(fd, &t) < 0)
        return false;
    t.c_iflag = 0;
    t.c_oflag = 0;
    t.c_lflag = 0;
    t.c_cflag &= ~(CRTSCTS | CSIZE | PARENB);
    t.c_cflag |= CS8 | CLOCAL | CREAD;
    return cfsetispeed(&t, speed) == 0 && cfsetospeed(&t, speed) == 0 && tcsetattr(fd, TCSANOW, &t) == 0;
}

bool pulse(int fd, speed_t speed, uint8_t v)
{
    if (!raw_at(fd, speed) || write(fd, &v, 1) != 1)
        return false;
    tcdrain(fd);
    usleep(100000);
    return true;
}

int attach(char** argv)
{
    alarm(kAttachBound);
    int bt = open(kBtPower, O_RDWR);
    if (bt < 0)
        return fail(err(std::string("open ") + kBtPower));
    if (ioctl(bt, kBtPowerSet, 1) < 0)
        return fail(err("btpower on"));
    usleep(300000);
    int uart = open(kUart, O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (uart < 0)
        return fail(err(std::string("open ") + kUart));
    if (ioctl(uart, kUartClockVote, 0) < 0)
        return fail(err("uart clock vote"));
    if (!pulse(uart, B2400, 0xc0) || !pulse(uart, B115200, 0xfc))
        return fail(err("power pulse"));
    alarm(0);
    execv(argv[0], argv);
    return fail(err(std::string("exec ") + argv[0]));
}

int off()
{
    int bt = open(kBtPower, O_RDWR);
    if (bt < 0)
        return fail(err(std::string("open ") + kBtPower));
    int rc = ioctl(bt, kBtPowerSet, 0) < 0 ? fail(err("btpower off")) : 0;
    close(bt);
    return rc;
}

int usage()
{
    fprintf(stderr, "usage: funeos-m500bt addr IN\n"
                    "       funeos-m500bt nvm IN OUT ADDR\n"
                    "       funeos-m500bt attach PROG [ARGS...]\n"
                    "       funeos-m500bt off\n"
                    "addr: the address in the tag 2 of the NVM file IN\n"
                    "nvm: IN with ADDR in its tag 2, written to OUT and read back\n"
                    "attach: the chip powered and the uart clock voted on, then PROG run with both kept open\n"
                    "off: the chip powered off\n");
    return 2;
}

}

int main(int argc, char** argv)
{
    setvbuf(stdout, nullptr, _IOLBF, 0);
    if (argc == 3 && !strcmp(argv[1], "addr"))
        return addr(argv[2]);
    if (argc == 5 && !strcmp(argv[1], "nvm"))
        return nvm(argv[2], argv[3], argv[4]);
    if (argc >= 3 && !strcmp(argv[1], "attach"))
        return attach(argv + 2);
    if (argc == 2 && !strcmp(argv[1], "off"))
        return off();
    return usage();
}
