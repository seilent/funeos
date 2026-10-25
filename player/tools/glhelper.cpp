#include "glcommon.h"

#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

using namespace glc;

namespace {

enum : uint32_t { kHello = 1, kImport, kImported, kFrame, kDone, kQuit };

struct Msg {
    uint32_t type = 0;
    uint32_t seq = 0;
    uint32_t buf = 0;
    uint32_t pitch = 0;
    uint32_t color = 0;
    int32_t ok = 0;
};

const int kBufs = 2;

bool send_msg(int s, const Msg& m, const int* fds = nullptr, int nfd = 0)
{
    if (nfd > kBufs)
        return false;
    iovec io{(void*)&m, sizeof m};
    msghdr h{};
    h.msg_iov = &io;
    h.msg_iovlen = 1;
    alignas(cmsghdr) char ctl[CMSG_SPACE(sizeof(int) * kBufs)];
    if (nfd > 0) {
        memset(ctl, 0, sizeof ctl);
        h.msg_control = ctl;
        h.msg_controllen = CMSG_SPACE(sizeof(int) * nfd);
        cmsghdr* c = CMSG_FIRSTHDR(&h);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(sizeof(int) * nfd);
        memcpy(CMSG_DATA(c), fds, sizeof(int) * nfd);
    }
    ssize_t r;
    do
        r = sendmsg(s, &h, MSG_NOSIGNAL);
    while (r < 0 && errno == EINTR);
    return r == (ssize_t)sizeof m;
}

int recv_msg(int s, Msg& m, int* fds, int maxfd, int timeout_ms)
{
    pollfd p = {s, POLLIN, 0};
    int pr;
    do
        pr = poll(&p, 1, timeout_ms);
    while (pr < 0 && errno == EINTR);
    if (pr <= 0)
        return -2;
    iovec io{&m, sizeof m};
    msghdr h{};
    h.msg_iov = &io;
    h.msg_iovlen = 1;
    alignas(cmsghdr) char ctl[CMSG_SPACE(sizeof(int) * kBufs)];
    h.msg_control = ctl;
    h.msg_controllen = sizeof ctl;
    ssize_t n;
    do
        n = recvmsg(s, &h, MSG_CMSG_CLOEXEC);
    while (n < 0 && errno == EINTR);
    if (n < 0)
        return -1;
    int got = 0;
    for (cmsghdr* c = CMSG_FIRSTHDR(&h); c; c = CMSG_NXTHDR(&h, c)) {
        if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS)
            continue;
        int k = (int)((c->cmsg_len - CMSG_LEN(0)) / sizeof(int));
        for (int i = 0; i < k; i++) {
            int fd;
            memcpy(&fd, CMSG_DATA(c) + i * sizeof(int), sizeof fd);
            if (got < maxfd)
                fds[got++] = fd;
            else
                close(fd);
        }
    }
    if (n != (ssize_t)sizeof m || (h.msg_flags & (MSG_CTRUNC | MSG_TRUNC))) {
        for (int i = 0; i < got; i++)
            close(fds[i]);
        return -1;
    }
    return got;
}

int fd_count(const char* dir, const char* match)
{
    DIR* d = opendir(dir);
    if (!d)
        return -1;
    int n = 0;
    while (dirent* e = readdir(d)) {
        if (e->d_name[0] == '.')
            continue;
        if (!match) {
            n++;
            continue;
        }
        char path[320], link[256] = {};
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        if (readlink(path, link, sizeof link - 1) > 0 && strstr(link, match))
            n++;
    }
    closedir(d);
    return n;
}

void cloexec_all()
{
    DIR* d = opendir("/proc/self/fd");
    if (!d)
        return;
    int self = dirfd(d);
    while (dirent* e = readdir(d)) {
        if (e->d_name[0] == '.')
            continue;
        int fd = atoi(e->d_name);
        if (fd > 2 && fd != self)
            fcntl(fd, F_SETFD, fcntl(fd, F_GETFD) | FD_CLOEXEC);
    }
    closedir(d);
}

int child(int s, pid_t ppid, const char* dir)
{
    prctl(PR_SET_PDEATHSIG, SIGKILL);
    if (getppid() != ppid) {
        printf("RESULT h child parent gone ppid %d\n", (int)getppid());
        return 1;
    }
    if (!load_libs(dir))
        return 1;
    Egl egl{};
    Gl gl{};
    if (!bind_api(egl, gl))
        return 1;
    EGLDisplay dpy = nullptr;
    EGLConfig cfg = nullptr;
    if (!egl_init(egl, &dpy, &cfg))
        return 1;
    const EGLint ctx_attr[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
    EGLContext ctx = egl.CreateContext(dpy, cfg, nullptr, ctx_attr);
    if (!ctx || !egl.MakeCurrent(dpy, nullptr, nullptr, ctx)) {
        printf("RESULT h child surfaceless context fail ctx %p err 0x%x\n", ctx, egl.GetError());
        return 1;
    }
    auto uniform4f = (void (*)(GLint, float, float, float, float))bgal::sym("glUniform4f");
    bool fence = egl.CreateSyncKHR && egl.DestroySyncKHR && egl.DupNativeFenceFDANDROID && gl.Flush;
    GLuint pcol = 0;
    GLint um = -1;
    if (!uniform4f || !program(gl, &um, kFsCol, &pcol)) {
        printf("RESULT h child program fail\n");
        return 1;
    }
    float mi[16];
    identity(mi);
    gl.UniformMatrix4fv(um, 1, 0, mi);
    GLint ucol = gl.GetUniformLocation(pcol, "col");
    Ctx c{egl, gl, dpy, um};
    c.cfg = cfg;
    c.ctx = ctx;
    Msg hello;
    hello.type = kHello;
    hello.seq = (uint32_t)getpid();
    hello.ok = fence;
    if (!send_msg(s, hello))
        return 1;
    void* img[kBufs] = {};
    GLuint tex[kBufs] = {}, fbo[kBufs] = {};
    for (;;) {
        Msg m;
        int fds[kBufs];
        int n = recv_msg(s, m, fds, kBufs, -1);
        if (n < 0)
            return 1;
        if (m.type == kQuit) {
            for (int i = 0; i < n; i++)
                close(fds[i]);
            _exit(0);
        }
        Msg r;
        r.seq = m.seq;
        if (m.type == kImport) {
            r.type = kImported;
            r.ok = n == kBufs;
            for (int i = 0; i < n && i < kBufs; i++) {
                tex[i] = image_texture(c, fds[i], (int)m.pitch, &img[i]);
                fbo[i] = tex[i] ? attach(c, tex[i]) : 0;
                r.ok &= fbo[i] != 0;
                close(fds[i]);
            }
            gl.Viewport(0, 0, kW, kH);
            if (!send_msg(s, r))
                return 1;
            continue;
        }
        for (int i = 0; i < n; i++)
            close(fds[i]);
        if (m.type != kFrame || m.buf >= kBufs || !fbo[m.buf])
            return 1;
        r.type = kDone;
        gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
        gl.BindFramebuffer(GL_FRAMEBUFFER, fbo[m.buf]);
        uint32_t v = m.color;
        uniform4f(ucol, (v >> 16 & 0xFF) / 255.0f, (v >> 8 & 0xFF) / 255.0f, (v & 0xFF) / 255.0f, 1);
        gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        int ffd = -1;
        if (fence) {
            const EGLint attr[] = {EGL_SYNC_NATIVE_FENCE_FD_ANDROID, EGL_NO_NATIVE_FENCE_FD_ANDROID, EGL_NONE};
            void* sync = egl.CreateSyncKHR(dpy, EGL_SYNC_NATIVE_FENCE_ANDROID, attr);
            gl.Flush();
            if (sync) {
                ffd = egl.DupNativeFenceFDANDROID(dpy, sync);
                egl.DestroySyncKHR(dpy, sync);
            }
        } else {
            gl.Finish();
        }
        r.ok = ffd >= 0;
        bool sent = send_msg(s, r, &ffd, ffd >= 0 ? 1 : 0);
        if (ffd >= 0)
            close(ffd);
        if (!sent)
            return 1;
    }
}

int parent(const char* self, const char* dir, int frames)
{
    int dfd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    if (dfd < 0) {
        printf("RESULT h dumb open fail %s\n", strerror(errno));
        return 1;
    }
    Dumb d[kBufs];
    for (Dumb& b : d)
        if (!dumb_make(dfd, b))
            return 1;
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv)) {
        printf("RESULT h socketpair fail %s\n", strerror(errno));
        return 1;
    }
    cloexec_all();
    char fdarg[16], pidarg[16];
    snprintf(fdarg, sizeof fdarg, "%d", sv[1]);
    snprintf(pidarg, sizeof pidarg, "%d", (int)getpid());
    fflush(stdout);
    int64_t t0 = now_ns();
    pid_t pid = fork();
    if (pid < 0) {
        printf("RESULT h fork fail %s\n", strerror(errno));
        return 1;
    }
    if (pid == 0) {
        fcntl(sv[1], F_SETFD, 0);
        char* args[] = {(char*)self, (char*)"child", fdarg, pidarg, (char*)dir, nullptr};
        execv("/proc/self/exe", args);
        _exit(127);
    }
    close(sv[1]);
    int s = sv[0];
    int bad = 1;
    Msg m;
    int fds[kBufs];
    int n = recv_msg(s, m, fds, kBufs, 10000);
    int64_t hello_ns = now_ns() - t0;
    if (n != 0 || m.type != kHello) {
        for (int i = 0; i < n; i++)
            close(fds[i]);
        printf("RESULT h no hello rc %d type %u after %.3f ms\n", n, m.type, hello_ns / 1e6);
    } else {
        printf("RESULT h spawn to hello %.3f ms child pid %u fence %d\n", hello_ns / 1e6, m.seq, m.ok);
        Msg im;
        im.type = kImport;
        im.pitch = d[0].pitch;
        int out[kBufs] = {d[0].fd, d[1].fd};
        int64_t i0 = now_ns();
        bool ok = send_msg(s, im, out, kBufs);
        int ni = ok ? recv_msg(s, m, fds, kBufs, 2000) : -1;
        for (int i = 0; i < ni; i++)
            close(fds[i]);
        ok = ok && ni == 0 && m.type == kImported && m.ok;
        printf("RESULT h import %s %.3f ms\n", ok ? "ok" : "fail", (now_ns() - i0) / 1e6);
        std::vector<int64_t> tdone, tsig, ttot;
        int landed = 0, timeouts = 0, nofd = 0;
        for (int i = 0; ok && i < frames; i++) {
            Msg f;
            f.type = kFrame;
            f.seq = (uint32_t)i;
            f.buf = (uint32_t)(i & 1);
            f.color = kCols[i % 6];
            int64_t a = now_ns();
            if (!send_msg(s, f)) {
                printf("RESULT h frame %d send fail\n", i);
                break;
            }
            int got = recv_msg(s, m, fds, kBufs, 1000);
            int64_t b = now_ns();
            if (got < 0 || m.type != kDone || m.seq != f.seq) {
                printf("RESULT h frame %d done fail rc %d type %u seq %u\n", i, got, m.type, m.seq);
                break;
            }
            int64_t c2 = b;
            if (got >= 1) {
                pollfd p = {fds[0], POLLIN, 0};
                int pr = poll(&p, 1, 1000);
                c2 = now_ns();
                timeouts += pr != 1;
                for (int k = 0; k < got; k++)
                    close(fds[k]);
            } else {
                nofd++;
            }
            tdone.push_back(b - a);
            tsig.push_back(c2 - b);
            ttot.push_back(c2 - a);
            landed += seen((const uint32_t*)d[f.buf].map, f.color) == 'L';
        }
        dist("h", "send to done", tdone);
        dist("h", "done to signal", tsig);
        dist("h", "total", ttot);
        printf("RESULT h landed %d of %d timeouts %d no_fence_fd %d\n", landed, frames, timeouts, nofd);
        char dir2[64];
        snprintf(dir2, sizeof dir2, "/proc/%d/fd", (int)pid);
        printf("RESULT h child fds %d\n", fd_count(dir2, nullptr));
        printf("RESULT h parent galcore fds %d\n", fd_count("/proc/self/fd", "galcore"));
        bad = !ok || landed != frames || timeouts || nofd;
    }
    Msg q;
    q.type = kQuit;
    send_msg(s, q);
    int64_t r0 = now_ns();
    int st = 0;
    pid_t w = 0;
    while ((w = waitpid(pid, &st, WNOHANG)) == 0 && now_ns() - r0 < 2000000000ll)
        usleep(5000);
    if (w == pid) {
        printf("RESULT h reap %.3f ms exited %d code %d signal %d\n", (now_ns() - r0) / 1e6, WIFEXITED(st),
               WIFEXITED(st) ? WEXITSTATUS(st) : -1, WIFSIGNALED(st) ? WTERMSIG(st) : 0);
    } else {
        printf("RESULT h reap timeout after %.3f ms\n", (now_ns() - r0) / 1e6);
        kill(pid, SIGKILL);
        int64_t k0 = now_ns();
        while (waitpid(pid, &st, WNOHANG) == 0 && now_ns() - k0 < 2000000000ll)
            usleep(5000);
        bad = 1;
    }
    close(s);
    for (Dumb& b : d)
        dumb_free(dfd, b);
    close(dfd);
    printf("RESULT h %s\n", bad ? "fail" : "pass");
    return bad ? 2 : 0;
}

}

int main(int argc, char** argv)
{
    setvbuf(stdout, nullptr, _IOLBF, 0);
    if (argc > 3 && strcmp(argv[1], "child") == 0)
        return child(atoi(argv[2]), (pid_t)atoi(argv[3]), argc > 4 ? argv[4] : "/vendor/lib64");
    if (argc > 1 && strcmp(argv[1], "parent") == 0) {
        const char* dir = argc > 2 ? argv[2] : "/vendor/lib64";
        int frames = argc > 3 ? atoi(argv[3]) : 300;
        return parent(argv[0], dir, frames > 0 ? frames : 300);
    }
    fprintf(stderr, "usage: %s parent [libdir] [frames]\n", argv[0]);
    return 2;
}
