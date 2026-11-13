#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

#include "../board/board.h"
#include "../sig/sig.h"

using namespace fd::sig;

namespace {

enum Exit { kOk = 0, kUnsigned = 1, kSignature = 2, kKey = 3, kBoard = 4, kSize = 5, kOlder = 6, kImage = 7, kUsage = 64 };

int done(int rc, const char* why)
{
    printf("%s\n", why);
    return rc;
}

int open_regular(const char* path, struct stat* st)
{
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return -1;
    if (fstat(fd, st) != 0 || !S_ISREG(st->st_mode)) {
        close(fd);
        return -1;
    }
    return fd;
}

int exit_for(FwCheck c)
{
    switch (c) {
    case FwCheck::Ok:
        return kOk;
    case FwCheck::Layout:
    case FwCheck::Signature:
        return kSignature;
    case FwCheck::Key:
        return kKey;
    case FwCheck::Board:
        return kBoard;
    case FwCheck::Size:
        return kSize;
    case FwCheck::Older:
        return kOlder;
    }
    return kSignature;
}

}

int main(int argc, char** argv)
{
    bool statement = argc > 1 && strcmp(argv[1], "--statement") == 0;
    if (statement) {
        argv++;
        argc--;
    }
    if (argc < 3 || argc > 4) {
        fprintf(stderr, "usage: funeos-fwsig [--statement] IMAGE SIG [SEQ]\n");
        return kUsage;
    }
    uint32_t floor = 0;
    if (argc == 4) {
        const char* a = argv[3];
        size_t len = strlen(a);
        char* end = nullptr;
        errno = 0;
        unsigned long long v = len >= 1 && len <= 10 && strspn(a, "0123456789") == len ? strtoull(a, &end, 10) : 0;
        if (!end || *end || errno || v > 0xffffffffull) {
            fprintf(stderr, "funeos-fwsig: SEQ %s, want 0 to 4294967295\n", argv[3]);
            return kUsage;
        }
        floor = (uint32_t)v;
    }
    struct stat ist, sst;
    int sfd = open_regular(argv[2], &sst);
    if (sfd < 0)
        return done(kUnsigned, "unsigned");
    uint8_t buf[kFwStatementMax + 1];
    size_t n = 0;
    while (n < sizeof buf) {
        ssize_t r = read(sfd, buf + n, sizeof buf - n);
        if (r < 0 && errno == EINTR)
            continue;
        if (r < 0) {
            close(sfd);
            return done(kUnsigned, "unsigned");
        }
        if (r == 0)
            break;
        n += (size_t)r;
    }
    close(sfd);
    FwStatement st;
    if (!parse_fw(buf, n, st))
        return done(kSignature, "signature");
    int ifd = open_regular(argv[1], &ist);
    if (ifd < 0)
        return done(kImage, "image");
    FwCheck c = check_fw(st, fd::board::kName, (uint64_t)ist.st_size);
    if (c == FwCheck::Ok)
        c = verify_fw(st);
    if (c != FwCheck::Ok) {
        close(ifd);
        return done(exit_for(c), fw_reason(c));
    }
    const char* test = test_key(Purpose::Firmware, st.id) ? " test" : "";
    if (statement) {
        close(ifd);
        bool older = check_seq(st, floor) != FwCheck::Ok;
        printf("%s %s%s\n", older ? "older" : "signed", st.version.c_str(), test);
        return older ? kOlder : kOk;
    }
    Sha256 h;
    static uint8_t chunk[1 << 16];
    uint64_t total = 0;
    for (;;) {
        ssize_t r = read(ifd, chunk, sizeof chunk);
        if (r < 0 && errno == EINTR)
            continue;
        if (r < 0) {
            close(ifd);
            return done(kImage, "image");
        }
        if (r == 0)
            break;
        h.add(chunk, (size_t)r);
        total += (uint64_t)r;
    }
    close(ifd);
    uint8_t sum[kShaLen];
    h.end(sum);
    if (total != st.size || memcmp(sum, st.sha, kShaLen) != 0)
        return done(kSignature, "signature");
    if (check_seq(st, floor) != FwCheck::Ok)
        return done(kOlder, "older");
    printf("signed %s%s\n", st.version.c_str(), test);
    return kOk;
}
