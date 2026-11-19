#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <time.h>
#include <unistd.h>
#include <vector>

#include "../lib/art.h"
#include "../lib/jpegio.h"
#include "../lib/render.h"
#include "../lib/util.h"

using namespace fd;

namespace {

int64_t now_ns()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

double ms(int64_t ns) { return ns / 1e6; }

long status_kb(const char* key)
{
    FILE* f = fopen("/proc/self/status", "r");
    if (!f)
        return -1;
    char line[256];
    long kb = -1;
    size_t n = strlen(key);
    while (fgets(line, sizeof line, f))
        if (strncmp(line, key, n) == 0 && line[n] == ':') {
            kb = strtol(line + n + 1, nullptr, 10);
            break;
        }
    fclose(f);
    return kb;
}

const char* name(Render r)
{
    switch (r) {
    case Render::Ok:
        return "ok";
    case Render::Cut:
        return "cut";
    case Render::Refused:
        return "refused";
    case Render::Capped:
        return "capped";
    case Render::Io:
        return "io";
    default:
        return "failed";
    }
}

int64_t show_ns(const std::vector<uint8_t>& data, Arena& arena)
{
    if (data.empty())
        return 0;
    int64_t t0 = now_ns();
    arena.reset();
    arena.bind();
    jpeg_decompress_struct c;
    JErr err;
    JMem m;
    memset(&c, 0, sizeof c);
    c.err = jpeg_std_error(&err.pub);
    j_errors(err);
    volatile bool created = false;
    if (setjmp(err.jump)) {
        if (created)
            jpeg_destroy_decompress(&c);
        Arena::unbind();
        arena.reset();
        return -1;
    }
    jpeg_create_decompress(&c);
    created = true;
    m_attach(c, m, data.data(), data.size());
    jpeg_read_header(&c, TRUE);
    c.out_color_space = JCS_EXT_BGRX;
    jpeg_start_decompress(&c);
    std::vector<uint32_t> img((size_t)c.output_width * c.output_height);
    while (c.output_scanline < c.output_height) {
        JSAMPROW r[1] = {(JSAMPROW)(img.data() + (size_t)c.output_scanline * c.output_width)};
        jpeg_read_scanlines(&c, r, 1);
    }
    jpeg_finish_decompress(&c);
    jpeg_destroy_decompress(&c);
    Arena::unbind();
    arena.reset();
    return now_ns() - t0;
}

int usage()
{
    fprintf(stderr, "usage: funeos-render render SRC W H FOCUSX FOCUSY OUT [--idle] [--repeat N]\n"
                    "       funeos-render check SRC W H [--idle]\n"
                    "FOCUSX and FOCUSY per mille, none for the centre; OUT - for no file\n");
    return 2;
}

bool flags(int argc, char** argv, int from, int& repeat)
{
    for (int i = from; i < argc; i++) {
        if (strcmp(argv[i], "--idle") == 0)
            lower_priority(10, true);
        else if (strcmp(argv[i], "--repeat") == 0 && i + 1 < argc)
            repeat = std::max(1, atoi(argv[++i]));
        else
            return false;
    }
    return true;
}

uint16_t focus(const char* s) { return strcmp(s, "none") == 0 ? kNoFocus : (uint16_t)std::min(1000, std::max(0, atoi(s))); }

int render_cmd(int argc, char** argv)
{
    if (argc < 8)
        return usage();
    int w = atoi(argv[3]), h = atoi(argv[4]), repeat = 1;
    uint16_t fx = focus(argv[5]), fy = focus(argv[6]);
    const char* dst = argv[7];
    if (!flags(argc, argv, 8, repeat))
        return usage();
    Arena arena, hdr;
    if (!arena.init(kArtArena) || !hdr.init(kHdrArena)) {
        fprintf(stderr, "funeos-render: arena: %s\n", strerror(errno));
        return 1;
    }
    long data0 = status_kb("VmData"), rss0 = status_kb("VmRSS");
    std::vector<uint8_t> out;
    RenderPoll poll;
    int rc = 0;
    for (int i = 0; i < repeat; i++) {
        int fd = open(argv[2], O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            fprintf(stderr, "funeos-render: %s: %s\n", argv[2], strerror(errno));
            return 1;
        }
        JpegInfo info;
        int64_t t = now_ns();
        bool ok = jpeg_check(fd, 0, 0, hdr, info);
        int64_t check = now_ns() - t;
        RenderStats st;
        std::string why;
        Render r = ok ? render_backdrop(fd, w, h, fx, fy, arena, poll, out, &st, &why) : Render::Refused;
        close(fd);
        long data1 = status_kb("VmData"), rss1 = status_kb("VmRSS");
        int64_t show = r == Render::Ok ? show_ns(out, arena) : 0;
        if (!ok)
            why = info.why;
        printf("render %s src %dx%d %llu bytes crc %08x to %dx%d scale %d/8 cols %d rows %d check_ms %.1f decode_ms %.1f "
               "scale_ms %.1f encode_ms %.1f render_ms %.1f show_decode_ms %.1f first_show_ms %.1f arena_peak %zu hdr_peak %zu "
               "out %zu data_kb %ld rss_kb %ld hwm_kb %ld%s%s\n",
               name(r), info.w, info.h, (unsigned long long)info.size, info.crc, w, h, st.scale_num, st.cols, st.rows,
               ms(check), ms(st.decode_ns), ms(st.scale_ns), ms(st.encode_ns), ms(st.total_ns), ms(show),
               ms(check + st.total_ns + show), st.peak, info.peak, out.size(), data1 - data0, rss1 - rss0,
               status_kb("VmHWM"),
               why.empty() ? "" : " why ", why.c_str());
        if (r != Render::Ok)
            rc = 1;
    }
    if (rc == 0 && strcmp(dst, "-") != 0 && !write_atomic(dst, out.data(), out.size())) {
        fprintf(stderr, "funeos-render: %s: write failed\n", dst);
        return 1;
    }
    return rc;
}

int check_cmd(int argc, char** argv)
{
    if (argc < 5)
        return usage();
    int w = atoi(argv[3]), h = atoi(argv[4]), repeat = 1;
    if (!flags(argc, argv, 5, repeat))
        return usage();
    Arena hdr;
    if (!hdr.init(kHdrArena))
        return 1;
    std::string src = argv[2], moved = src + ".chk", dir = dir_of(src);
    int64_t t0 = now_ns();
    int fd = open(src.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        fprintf(stderr, "funeos-render: %s: %s\n", src.c_str(), strerror(errno));
        return 1;
    }
    JpegInfo info;
    bool ok = jpeg_check(fd, w, h, hdr, info);
    int64_t t1 = now_ns();
    int r = rename(src.c_str(), moved.c_str());
    int64_t t2 = now_ns();
    fsync(fd);
    close(fd);
    int dfd = open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dfd >= 0) {
        fsync(dfd);
        close(dfd);
    }
    int64_t t3 = now_ns();
    if (r == 0)
        rename(moved.c_str(), src.c_str());
    printf("check %s %llu bytes crc %08x %dx%d read_check_ms %.1f rename_ms %.1f fsync_ms %.1f total_ms %.1f hdr_peak %zu%s%s\n",
           ok ? "ok" : "refused", (unsigned long long)info.size, info.crc, info.w, info.h, ms(t1 - t0), ms(t2 - t1),
           ms(t3 - t2), ms(t3 - t0), info.peak, info.why.empty() ? "" : " why ", info.why.c_str());
    return ok && r == 0 ? 0 : 1;
}

}

int main(int argc, char** argv)
{
    if (argc < 2)
        return usage();
    if (strcmp(argv[1], "render") == 0)
        return render_cmd(argc, argv);
    if (strcmp(argv[1], "check") == 0)
        return check_cmd(argc, argv);
    return usage();
}
