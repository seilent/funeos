#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <linux/reboot.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../board/board.h"
#include "../sys/partro.h"

namespace {
constexpr bool kRecoveryWord = fd::board::kUpdateKind == fd::board::UpdateKind::RkRec;

void say(const char* l)
{
    fputs(l, stderr);
    int k = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    if (k < 0)
        return;
    if (write(k, l, strlen(l)) < 0)
        perror("funeos-early: kmsg");
    close(k);
}

void sync_bounded()
{
    pid_t p = fork();
    if (p == 0) {
        sync();
        _exit(0);
    }
    if (p < 0) {
        char l[128];
        snprintf(l, sizeof l, "funeos-early: sync not started: %s\n", strerror(errno));
        say(l);
        return;
    }
    for (int i = 0; i < 300; i++) {
        if (waitpid(p, nullptr, WNOHANG) != 0)
            return;
        usleep(100000);
    }
    say("funeos-early: sync still running after 30 s, left running\n");
}
}

int main(int argc, char** argv)
{
    if (argc == 2 && !strcmp(argv[1], "loader")) {
        sync_bounded();
        syscall(SYS_reboot, LINUX_REBOOT_MAGIC1, LINUX_REBOOT_MAGIC2, LINUX_REBOOT_CMD_RESTART2, "loader");
        fprintf(stderr, "funeos-early: loader: %s\n", strerror(errno));
        return 1;
    }
    if constexpr (kRecoveryWord) {
        if (argc == 2 && !strcmp(argv[1], "recovery")) {
            sync_bounded();
            syscall(SYS_reboot, LINUX_REBOOT_MAGIC1, LINUX_REBOOT_MAGIC2, LINUX_REBOOT_CMD_RESTART2, "recovery");
            fprintf(stderr, "funeos-early: recovery: %s\n", strerror(errno));
            return 1;
        }
    }
    bool ro = argc == 3 && !strcmp(argv[1], "setro");
    if (!ro && (argc != 3 || strcmp(argv[1], "setrw"))) {
        if constexpr (kRecoveryWord)
            fprintf(stderr, "usage: funeos-early setro DEV | setrw DEV | loader | recovery\n");
        else
            fprintf(stderr, "usage: funeos-early setro DEV | setrw DEV | loader\n");
        return 2;
    }
    int f = open(argv[2], O_RDONLY | O_CLOEXEC);
    struct stat st;
    char p[64] = "";
    if (f >= 0 && fstat(f, &st) == 0 && S_ISBLK(st.st_mode))
        snprintf(p, sizeof p, "/sys/dev/block/%u:%u/partition", major(st.st_rdev), minor(st.st_rdev));
    if (f >= 0 && (!*p || access(p, F_OK) != 0)) {
        fprintf(stderr, "funeos-early: %s %s: not a partition\n", argv[1], argv[2]);
        return 1;
    }
    if (f < 0 || fd::part_ro(f, ro) != 0) {
        fprintf(stderr, "funeos-early: %s %s: %s\n", argv[1], argv[2], strerror(errno));
        return 1;
    }
    close(f);
    return 0;
}
