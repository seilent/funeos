#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/file.h>

int main(int argc, char** argv)
{
    bool nb = argc == 3 && strcmp(argv[1], "-n") == 0;
    const char* a = argc == 2 + nb ? argv[1 + nb] : "";
    char* end = nullptr;
    long fd = strtol(a, &end, 10);
    if (*a < '0' || *a > '9' || *end != '\0' || fd > 65535) {
        fprintf(stderr, "usage: funeos-flock [-n] FD\n");
        return 2;
    }
    int rc;
    do
        rc = flock((int)fd, LOCK_EX | (nb ? LOCK_NB : 0));
    while (rc != 0 && errno == EINTR && !nb);
    if (rc == 0)
        return 0;
    if (nb && errno == EWOULDBLOCK)
        return 1;
    fprintf(stderr, "funeos-flock: %s: %s\n", a, strerror(errno));
    return 2;
}
