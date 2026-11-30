#include <cstdio>
#include <cstring>

#include "../board/board.h"
#include "../core/ifaces.h"
#include "../svc/proto.h"

namespace {

void bytes(const char* name, const char* p, size_t n)
{
    printf("%s ", name);
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)p[i];
        if (c > 0x20 && c < 0x7f && c != '\\')
            putchar(c);
        else
            printf("\\x%02x", c);
    }
    putchar('\n');
}

}

int main(int argc, char**)
{
    if (argc != 1) {
        fprintf(stderr, "usage: funeos-formats\n");
        return 2;
    }
    for (const fd::IfaceRow& r : fd::kIfaces) {
        if (r.bytes)
            bytes(r.name, r.bytes, r.size);
        else
            printf("%s %llu\n", r.name, (unsigned long long)r.value);
    }
    printf("svcIpcMajor %lld\nsvcIpcMinor %lld\n", (long long)fd::svcproto::major, (long long)fd::svcproto::minor);
    bytes("kVfatData", fd::board::kVfatData, strlen(fd::board::kVfatData));
    bytes("kCardGroup", fd::board::kCardGroup, strlen(fd::board::kCardGroup));
    bytes("kCardMask", fd::board::kCardMask, strlen(fd::board::kCardMask));
    return fflush(stdout) == 0 && !ferror(stdout) ? 0 : 1;
}
