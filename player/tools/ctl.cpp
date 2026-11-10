#include <cstdio>
#include <cstdlib>
#include <string>

#include "../app/ctl.h"

int main(int argc, char** argv)
{
    if (argc < 2) {
        fprintf(stderr,
                "usage: funeos-ctl overlay|hide|blank|wake [lit]|menu|leave TARGET REASON|switched TARGET RESULT\n");
        return 2;
    }
    std::string line;
    for (int i = 1; i < argc; i++)
        line += std::string(i > 1 ? " " : "") + argv[i];
    const char* run = getenv("FUNEOS_RUN_DIR");
    std::string sock = fd::ctl_socket(run ? run : "", getenv("XDG_RUNTIME_DIR"));
    std::string reply;
    int rc = fd::ctl_send(sock, line, reply);
    if (!reply.empty())
        printf("%s\n", reply.c_str());
    else
        fprintf(stderr, "funeos-ctl: no reply from %s\n", sock.empty() ? "(no socket path)" : sock.c_str());
    return rc;
}
