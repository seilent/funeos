#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <elf.h>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#include "../svc/builtin.h"
#include "../svc/proto.h"

using namespace fd;

namespace {

namespace sp = svcproto;

int usage()
{
    fprintf(stderr, "usage: funeos-svcimage manifest FILE\n"
                    "       funeos-svcimage check ROOT BOARD release|test [OWNER]\n");
    return 2;
}

const char* board_name(uint8_t v)
{
    for (const proto::EnumValue& e : sp::kEnums)
        if (!strcmp(e.kind, "BOARD") && e.value == v)
            return e.name;
    return "?";
}

int board_value(const char* name)
{
    for (const proto::EnumValue& e : sp::kEnums)
        if (!strcmp(e.kind, "BOARD") && !strcmp(e.name, name))
            return e.value;
    return -1;
}

std::string machine(const std::string& path)
{
    unsigned char h[20];
    int fd = open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    bool ok = fd >= 0 && read(fd, h, sizeof h) == (ssize_t)sizeof h;
    if (fd >= 0)
        close(fd);
    if (!ok || memcmp(h, ELFMAG, SELFMAG) != 0)
        return "none";
    unsigned m = h[EI_DATA] == ELFDATA2MSB ? (unsigned)h[18] << 8 | h[19] : (unsigned)h[19] << 8 | h[18];
    if (m == EM_MIPS && h[EI_CLASS] == ELFCLASS32 && h[EI_DATA] == ELFDATA2LSB)
        return "mips32el";
    if (m == EM_ARM && h[EI_CLASS] == ELFCLASS32 && h[EI_DATA] == ELFDATA2LSB)
        return "arm";
    if (m == EM_X86_64)
        return "x86_64";
    if (m == EM_AARCH64)
        return "aarch64";
    return "em" + std::to_string(m);
}

int manifest(const char* path)
{
    std::vector<uint8_t> b(sp::manifestMax + 1);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    ssize_t n = fd < 0 ? -1 : read(fd, b.data(), b.size());
    if (fd >= 0)
        close(fd);
    if (n < 0) {
        fprintf(stderr, "funeos-svcimage: cannot read %s\n", path);
        return 1;
    }
    SvcManifest m;
    SvcManifestError e = svc_manifest_parse(b.data(), (size_t)n, m);
    if (e != SvcManifestError::None) {
        fprintf(stderr, "funeos-svcimage: %s: manifest %s\n", path, svc_manifest_error_name(e));
        return 1;
    }
    printf("id %s\nversion %u\nboards", m.id.c_str(), m.version);
    for (uint8_t v : m.boards)
        printf(" %s", board_name(v));
    printf("\ndev %d\nstoreFormat %u\nband %u %u\n", m.dev ? 1 : 0, m.store_format, m.min_image, m.max_image);
    return 0;
}

int check(int n, char** a)
{
    int board = board_value(a[1]);
    std::string kind = a[2];
    if (board < 0 || (kind != "release" && kind != "test"))
        return usage();
    SvcImageDirs d;
    d.image = std::string(a[0]) + "/usr/libexec/funeos-svc";
    d.board = (uint8_t)board;
    d.test_image = kind == "test";
    if (n == 4) {
        char* end = nullptr;
        unsigned long o = strtoul(a[3], &end, 10);
        if (!*a[3] || *end)
            return usage();
        d.owner = (uid_t)o;
    }
    SvcBuiltin b(d);
    int bad = 0;
    for (const SvcListed& l : b.list()) {
        if (!l.why.empty()) {
            printf("%s refused %s\n", l.id.c_str(), l.why.c_str());
            bad++;
            continue;
        }
        std::string exe = d.image + "/" + l.id + "/funeos-" + l.id;
        struct stat st {};
        std::string size = stat(exe.c_str(), &st) == 0 ? std::to_string((long long)st.st_size) : "?";
        printf("%s ok %s %s %s\n", l.id.c_str(), size.c_str(), l.manifest.dev ? "dev" : "release", machine(exe).c_str());
    }
    return bad ? 1 : 0;
}

}

int main(int argc, char** argv)
{
    if (argc == 3 && !strcmp(argv[1], "manifest"))
        return manifest(argv[2]);
    if ((argc == 5 || argc == 6) && !strcmp(argv[1], "check"))
        return check(argc - 2, argv + 2);
    return usage();
}
