#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

#include "canvastest.h"

using namespace fd;

int main(int argc, char** argv)
{
    bool kind = argc == 4 && (!strcmp(argv[3], "dev") || !strcmp(argv[3], "release"));
    if (!kind || strcmp(argv[1], "manifest") != 0) {
        fprintf(stderr, "usage: funeos-canvastest manifest OUT dev|release\n");
        return 2;
    }
    LinkWriter w = svc_manifest_write(svc_canvastest_manifest(strcmp(argv[3], "dev") == 0));
    std::string tmp = std::string(argv[2]) + ".tmp";
    int f = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    bool ok = f >= 0 && fchmod(f, 0644) == 0 && write(f, w.data().data(), w.size()) == (ssize_t)w.size();
    ok = f >= 0 && close(f) == 0 && ok;
    if (!ok || rename(tmp.c_str(), argv[2]) != 0) {
        unlink(tmp.c_str());
        fprintf(stderr, "funeos-canvastest: cannot write %s\n", argv[2]);
        return 1;
    }
    return 0;
}
