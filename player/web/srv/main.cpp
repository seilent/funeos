#include <csignal>
#include <cstdio>
#include <fcntl.h>
#include <string>
#include <unistd.h>
#include <vector>

#include "../../board/board.h"
#include "../../core/crash.h"
#include "../../lib/util.h"
#include "server.h"

int main()
{
    signal(SIGPIPE, SIG_IGN);
    if (fcntl(3, F_GETFD) < 0 || fcntl(4, F_GETFD) < 0) {
        fprintf(stderr, "funeos-web: no control socket on fd 3 or listen socket on fd 4\n");
        return 2;
    }
    int alias = fcntl(5, F_GETFD) >= 0 ? 5 : -1;
    fd::crash::install("funeos-web", 2, FUNEOS_VERSION);
    std::vector<uint8_t> text;
    std::vector<fd::web::File> files;
    std::string why;
    if (!fd::read_file("web/manifest", text, fd::web::kManifestMax)) {
        fprintf(stderr, "funeos-web: cannot read web/manifest\n");
        return 1;
    }
    if (!fd::web::manifest_parse(std::string(text.begin(), text.end()), files, why)) {
        fprintf(stderr, "funeos-web: web/manifest %s\n", why.c_str());
        return 1;
    }
    int root = open(".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (root < 0) {
        fprintf(stderr, "funeos-web: cannot open the web root\n");
        return 1;
    }
    fd::web::Limits lim;
    lim.conns = fd::board::kWebPeers * fd::web::kConnPerIp;
    fd::web::Server s(4, 3, root, std::move(files), lim, alias);
    return s.ok() ? s.run() : 1;
}
