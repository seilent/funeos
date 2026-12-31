#include <algorithm>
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
#include "../sys/fwid.h"
#include "../sys/uptread.h"

using namespace fd::sig;

namespace {

enum Exit {
    kOk = 0,
    kUnsigned = 1,
    kSignature = 2,
    kKey = 3,
    kBoard = 4,
    kSize = 5,
    kOlder = 6,
    kImage = 7,
    kPackage = 8,
    kUsage = 64
};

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

bool seq_arg(const char* a, uint32_t& out)
{
    size_t len = strlen(a);
    char* end = nullptr;
    errno = 0;
    unsigned long long v = len >= 1 && len <= 10 && strspn(a, "0123456789") == len ? strtoull(a, &end, 10) : 0;
    if (!end || *end || errno || v > 0xffffffffull) {
        fprintf(stderr, "funeos-fwsig: SEQ %s, want 0 to 4294967295\n", a);
        return false;
    }
    out = (uint32_t)v;
    return true;
}

int list(int argc, char** argv)
{
    uint32_t floor = 0;
    if (argc < 4 || !seq_arg(argv[2], floor))
        return kUsage;
    for (int i = 3; i < argc; i++) {
        fd::FwImage m = fd::fw_identify(argv[i], fd::board::kName, floor);
        printf("%s\n", fd::fw_list_line(m).c_str());
        fflush(stdout);
    }
    return kOk;
}

}

int main(int argc, char** argv)
{
    const char* mode = argc > 1 ? argv[1] : "";
    if (strcmp(mode, "--list") == 0)
        return list(argc, argv);
    bool statement = strcmp(mode, "--statement") == 0, sidecar = strcmp(mode, "--sidecar") == 0,
         check = strcmp(mode, "--check") == 0;
    if (statement || sidecar || check) {
        argv++;
        argc--;
    }
    if (check ? argc != 2 : argc < 3 || argc > 4) {
        fprintf(stderr, "usage: funeos-fwsig [--statement | --sidecar] IMAGE SIG [SEQ]\n"
                        "       funeos-fwsig --check IMAGE\n"
                        "       funeos-fwsig --list SEQ IMAGE...\n");
        return kUsage;
    }
    uint32_t floor = 0;
    if (argc == 4 && !seq_arg(argv[3], floor))
        return kUsage;
    struct stat ist;
    int ifd = open_regular(argv[1], &ist);
    if (ifd < 0)
        return done(kImage, "image");
    if (pl_tail(ifd, (uint64_t)ist.st_size)) {
        close(ifd);
        return done(kPackage, "package");
    }
    if (check) {
        if (fd::board::kUpdateKind != fd::board::UpdateKind::V1Ota) {
            close(ifd);
            fprintf(stderr, "funeos-fwsig: no chain check for %s\n", fd::board::kName);
            return kUsage;
        }
        fd::UptCheck r = fd::check_v1(ifd, nullptr);
        close(ifd);
        return r == fd::UptCheck::Ok ? done(kOk, "chain") : done(kSignature, "damaged");
    }
    FwStatement st;
    uint64_t body = 0;
    FwForm form;
    constexpr bool kTail = fd::board::kUpdateKind == fd::board::UpdateKind::V1Ota ||
                           fd::board::kUpdateKind == fd::board::UpdateKind::Ap80Iso;
    FwCheck c =
        fw_read(ifd, (uint64_t)ist.st_size, argv[2], fd::board::kName, st, body, form, kTail && !sidecar);
    if (form == FwForm::None || form == FwForm::Damaged) {
        close(ifd);
        return done(kUnsigned, "unsigned");
    }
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
    while (total < body) {
        ssize_t r = pread(ifd, chunk, (size_t)std::min<uint64_t>(sizeof chunk, body - total), (off_t)total);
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
