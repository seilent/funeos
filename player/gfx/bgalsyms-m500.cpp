#include "bgal.h"

#include <cerrno>
#include <cmath>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <locale.h>
#include <malloc.h>
#include <new>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <string>
#include <sys/auxv.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>
#include <wchar.h>
#include <wctype.h>

extern "C" {
int compress(unsigned char*, unsigned long*, const unsigned char*, unsigned long);
}

namespace bgal {

namespace {

struct DmaHeapAlloc {
    uint64_t len;
    uint32_t fd;
    uint32_t fd_flags;
    uint64_t heap_flags;
};
static_assert(sizeof(DmaHeapAlloc) == 24);
constexpr unsigned long kDmaHeapAlloc = _IOWR('H', 0x0, DmaHeapAlloc);

char g_allocator;

void* sh_dmabuf_create() { return &g_allocator; }
void sh_dmabuf_free(void*) {}
int sh_dmabuf_map_ion(void*, const char*, const char*, unsigned, unsigned, unsigned) { return 0; }

int sh_dmabuf_alloc(void*, const char* heap, size_t len, unsigned heap_flags, size_t)
{
    if (!heap || !*heap || strchr(heap, '/'))
        return -EINVAL;
    std::string path = std::string("/dev/dma_heap/") + heap;
    int h = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (h < 0) {
        int e = errno;
        fprintf(stderr, "bgal: dma heap %s: %s\n", path.c_str(), strerror(e));
        return -e;
    }
    DmaHeapAlloc a{};
    a.len = len;
    a.fd_flags = O_RDWR | O_CLOEXEC;
    a.heap_flags = heap_flags;
    int r = ioctl(h, kDmaHeapAlloc, &a);
    int e = errno;
    close(h);
    if (r < 0) {
        fprintf(stderr, "bgal: dma heap %s alloc %zu: %s\n", heap, len, strerror(e));
        return -e;
    }
    return (int)a.fd;
}

struct UnwindException {
    uint64_t exception_class;
    void (*exception_cleanup)(int, UnwindException*);
};

int sh_unwind_raise(UnwindException*)
{
    fprintf(stderr, "bgal: vendor C++ throw: vendor images have no registered unwind tables\n");
    abort();
}
void sh_unwind_resume(UnwindException*) { abort(); }
void sh_unwind_delete(UnwindException* e)
{
    if (e && e->exception_cleanup)
        e->exception_cleanup(1, e);
}
uintptr_t sh_unwind_zero(void*) { return 0; }
void sh_unwind_set(void*, int, uintptr_t) {}
void sh_unwind_set_ip(void*, uintptr_t) {}

struct TlsDtor {
    void (*fn)(void*);
    void* obj;
    TlsDtor* next;
};
pthread_key_t g_dtor_key;
pthread_once_t g_dtor_once = PTHREAD_ONCE_INIT;

void run_dtors(void* p)
{
    for (TlsDtor* d = (TlsDtor*)p; d;) {
        TlsDtor* n = d->next;
        d->fn(d->obj);
        free(d);
        d = n;
    }
}

void dtor_key() { pthread_key_create(&g_dtor_key, run_dtors); }

int sh_cxa_thread_atexit_impl(void (*fn)(void*), void* obj, void*)
{
    pthread_once(&g_dtor_once, dtor_key);
    TlsDtor* d = (TlsDtor*)malloc(sizeof *d);
    if (!d)
        return -1;
    *d = {fn, obj, (TlsDtor*)pthread_getspecific(g_dtor_key)};
    if (pthread_setspecific(g_dtor_key, d)) {
        free(d);
        return -1;
    }
    return 0;
}

size_t sh_fwrite_chk(const void* p, size_t size, size_t n, FILE* f, size_t bn)
{
    if (size && n > SIZE_MAX / size)
        abort();
    if (bn != (size_t)-1 && size * n > bn)
        abort();
    return fwrite(p, size, n, f);
}

char* sh_gnu_strerror_r(int e, char* buf, size_t n)
{
    if (n && strerror_r(e, buf, n) != 0)
        snprintf(buf, n, "Unknown error %d", e);
    return buf;
}

size_t sh_strlcpy_chk(char* d, const char* s, size_t n, size_t dn)
{
    if (dn != (size_t)-1 && n > dn)
        abort();
    return strlcpy(d, s, n);
}

size_t sh_strlcat_chk(char* d, const char* s, size_t n, size_t dn)
{
    if (dn != (size_t)-1 && n > dn)
        abort();
    return strlcat(d, s, n);
}

void sh_abort_message(const char* m) { fprintf(stderr, "bgal: vendor abort message: %s\n", m ? m : ""); }

void sh_openlog(const char*, int, int) {}
void sh_closelog() {}
void sh_syslog(int pri, const char* fmt, ...)
{
    fprintf(stderr, "bgal: syslog %d: ", pri);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

void sh_atrace_name(const char*) {}
void sh_atrace_end() {}
void sh_atrace_async(const char*, int32_t) {}
uint64_t sh_atrace_tags() { return 0; }
int8_t sh_property_get_bool(const char*, int8_t dflt) { return dflt; }

char g_path[4096];

char* sh_basename(const char* p)
{
    if (!p || !*p)
        return (char*)".";
    size_t n = strlen(p);
    while (n > 1 && p[n - 1] == '/')
        n--;
    size_t s = n;
    while (s > 0 && p[s - 1] != '/')
        s--;
    if (n - s >= sizeof g_path) {
        errno = ENAMETOOLONG;
        return nullptr;
    }
    memcpy(g_path, p + s, n - s);
    g_path[n - s] = 0;
    return g_path;
}

char* sh_dirname(const char* p)
{
    if (!p || !*p)
        return (char*)".";
    size_t n = strlen(p);
    while (n > 1 && p[n - 1] == '/')
        n--;
    while (n > 0 && p[n - 1] != '/')
        n--;
    if (!n)
        return (char*)".";
    while (n > 1 && p[n - 1] == '/')
        n--;
    if (n >= sizeof g_path) {
        errno = ENAMETOOLONG;
        return nullptr;
    }
    memcpy(g_path, p, n);
    g_path[n] = 0;
    return g_path;
}

struct BionicSem {
    sem_t* s;
    uint64_t pad;
};
static_assert(sizeof(BionicSem) == 16);

int sh_sem_init(BionicSem* b, int pshared, unsigned v)
{
    sem_t* s = (sem_t*)malloc(sizeof(sem_t));
    if (!s) {
        errno = ENOMEM;
        return -1;
    }
    if (sem_init(s, pshared, v) != 0) {
        int e = errno;
        free(s);
        errno = e;
        return -1;
    }
    b->s = s;
    return 0;
}

int sh_sem_destroy(BionicSem* b)
{
    int r = sem_destroy(b->s);
    free(b->s);
    b->s = nullptr;
    return r;
}

int sh_sem_post(BionicSem* b) { return sem_post(b->s); }
int sh_sem_wait(BionicSem* b) { return sem_wait(b->s); }
int sh_sem_timedwait(BionicSem* b, const timespec* t) { return sem_timedwait(b->s, t); }

int sh_sem_timedwait_monotonic(BionicSem* b, const timespec* t)
{
    timespec mono, real;
    clock_gettime(CLOCK_MONOTONIC, &mono);
    clock_gettime(CLOCK_REALTIME, &real);
    int64_t left = (int64_t)(t->tv_sec - mono.tv_sec) * 1000000000 + (t->tv_nsec - mono.tv_nsec);
    if (left < 0)
        left = 0;
    int64_t at = (int64_t)real.tv_nsec + left;
    timespec until{real.tv_sec + (time_t)(at / 1000000000), (long)(at % 1000000000)};
    return sem_timedwait(b->s, &until);
}

double sh_strtod_l(const char* s, char** e, locale_t) { return strtod(s, e); }
float sh_strtof_l(const char* s, char** e, locale_t) { return strtof(s, e); }
long double sh_strtold_l(const char* s, char** e, locale_t) { return strtold(s, e); }
long long sh_strtoll_l(const char* s, char** e, int b, locale_t) { return strtoll(s, e, b); }
unsigned long long sh_strtoull_l(const char* s, char** e, int b, locale_t) { return strtoull(s, e, b); }
wchar_t* sh_wmemchr(const wchar_t* s, wchar_t c, size_t n) { return const_cast<wchar_t*>(wmemchr(s, c, n)); }

struct CtypeTable {
    uint8_t v[257];

    constexpr CtypeTable() : v{}
    {
        for (int c = 0; c < 128; c++) {
            bool up = c >= 'A' && c <= 'Z', low = c >= 'a' && c <= 'z', digit = c >= '0' && c <= '9';
            bool hex = (c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f');
            int f = c < ' ' || c == 0x7F ? 0x20 : up ? 0x01 : low ? 0x02 : digit ? 0x04 : c == ' ' ? 0x88 : 0x10;
            v[c + 1] = (uint8_t)(f | (hex ? 0x40 : 0) | (c >= '\t' && c <= '\r' ? 0x08 : 0));
        }
    }
};
constexpr CtypeTable kCtype;
const uint8_t* g_ctype = kCtype.v;

struct MallInfo {
    size_t v[10];
};
MallInfo sh_mallinfo() { return {}; }

mode_t sh_umask_chk(mode_t m)
{
    if (m > 0777)
        abort();
    return umask(m);
}

struct Entry {
    const char* name;
    void* fn;
};

const Entry kTable[] = {
    {"CreateDmabufHeapBufferAllocator", (void*)sh_dmabuf_create},
    {"FreeDmabufHeapBufferAllocator", (void*)sh_dmabuf_free},
    {"DmabufHeapAlloc", (void*)sh_dmabuf_alloc},
    {"MapDmabufHeapNameToIonHeap", (void*)sh_dmabuf_map_ion},
    {"_Unwind_RaiseException", (void*)sh_unwind_raise},
    {"_Unwind_Resume", (void*)sh_unwind_resume},
    {"_Unwind_DeleteException", (void*)sh_unwind_delete},
    {"_Unwind_GetIP", (void*)sh_unwind_zero},
    {"_Unwind_GetLanguageSpecificData", (void*)sh_unwind_zero},
    {"_Unwind_GetRegionStart", (void*)sh_unwind_zero},
    {"_Unwind_SetGR", (void*)sh_unwind_set},
    {"_Unwind_SetIP", (void*)sh_unwind_set_ip},
    {"__cxa_thread_atexit_impl", (void*)sh_cxa_thread_atexit_impl},
    {"__ctype_get_mb_cur_max", (void*)__ctype_get_mb_cur_max},
    {"__fwrite_chk", (void*)sh_fwrite_chk},
    {"__gnu_strerror_r", (void*)sh_gnu_strerror_r},
    {"__progname", (void*)&program_invocation_short_name},
    {"__strlcat_chk", (void*)sh_strlcat_chk},
    {"__strlcpy_chk", (void*)sh_strlcpy_chk},
    {"__umask_chk", (void*)sh_umask_chk},
    {"_ctype_", (void*)&g_ctype},
    {"atan2f", (void*)(float (*)(float, float))atan2f},
    {"chmod", (void*)chmod},
    {"coshf", (void*)(float (*)(float))coshf},
    {"fmod", (void*)(double (*)(double, double))fmod},
    {"log10", (void*)(double (*)(double))log10},
    {"mallinfo", (void*)sh_mallinfo},
    {"mkstemp", (void*)mkstemp},
    {"modf", (void*)(double (*)(double, double*))modf},
    {"pthread_rwlock_rdlock", (void*)pthread_rwlock_rdlock},
    {"pthread_rwlock_unlock", (void*)pthread_rwlock_unlock},
    {"pthread_rwlock_wrlock", (void*)pthread_rwlock_wrlock},
    {"sinhf", (void*)(float (*)(float))sinhf},
    {"tanhf", (void*)(float (*)(float))tanhf},
    {"android_set_abort_message", (void*)sh_abort_message},
    {"atrace_begin_body", (void*)sh_atrace_name},
    {"atrace_end_body", (void*)sh_atrace_end},
    {"atrace_async_begin_body", (void*)sh_atrace_async},
    {"atrace_async_end_body", (void*)sh_atrace_async},
    {"atrace_int_body", (void*)sh_atrace_async},
    {"atrace_get_enabled_tags", (void*)sh_atrace_tags},
    {"property_get_bool", (void*)sh_property_get_bool},
    {"openlog", (void*)sh_openlog},
    {"closelog", (void*)sh_closelog},
    {"syslog", (void*)sh_syslog},
    {"basename", (void*)sh_basename},
    {"dirname", (void*)sh_dirname},
    {"sem_init", (void*)sh_sem_init},
    {"sem_destroy", (void*)sh_sem_destroy},
    {"sem_post", (void*)sh_sem_post},
    {"sem_wait", (void*)sh_sem_wait},
    {"sem_timedwait", (void*)sh_sem_timedwait},
    {"sem_timedwait_monotonic_np", (void*)sh_sem_timedwait_monotonic},
    {"strtod_l", (void*)sh_strtod_l},
    {"strtof_l", (void*)sh_strtof_l},
    {"strtold_l", (void*)sh_strtold_l},
    {"strtoll_l", (void*)sh_strtoll_l},
    {"strtoull_l", (void*)sh_strtoull_l},
    {"compress", (void*)compress},
    {"access", (void*)access},
    {"btowc", (void*)btowc},
    {"difftime", (void*)difftime},
    {"flockfile", (void*)flockfile},
    {"funlockfile", (void*)funlockfile},
    {"fmodf", (void*)(float (*)(float, float))fmodf},
    {"fputc", (void*)fputc},
    {"freelocale", (void*)freelocale},
    {"newlocale", (void*)newlocale},
    {"uselocale", (void*)uselocale},
    {"localeconv", (void*)localeconv},
    {"fseeko", (void*)fseeko},
    {"fseeko64", (void*)fseeko},
    {"ftello", (void*)ftello},
    {"ftello64", (void*)ftello},
    {"fstat", (void*)(int (*)(int, struct stat*))fstat},
    {"getauxval", (void*)getauxval},
    {"isatty", (void*)isatty},
    {"iswalpha", (void*)iswalpha},
    {"iswblank", (void*)iswblank},
    {"iswcntrl", (void*)iswcntrl},
    {"iswdigit", (void*)iswdigit},
    {"iswlower", (void*)iswlower},
    {"iswprint", (void*)iswprint},
    {"iswpunct", (void*)iswpunct},
    {"iswspace", (void*)iswspace},
    {"iswupper", (void*)iswupper},
    {"iswxdigit", (void*)iswxdigit},
    {"towlower", (void*)towlower},
    {"towupper", (void*)towupper},
    {"localtime_r", (void*)localtime_r},
    {"mktime", (void*)mktime},
    {"strftime", (void*)strftime},
    {"mbrlen", (void*)mbrlen},
    {"mbrtowc", (void*)mbrtowc},
    {"mbsnrtowcs", (void*)mbsnrtowcs},
    {"mbsrtowcs", (void*)mbsrtowcs},
    {"mbtowc", (void*)mbtowc},
    {"wcrtomb", (void*)wcrtomb},
    {"wcsnrtombs", (void*)wcsnrtombs},
    {"wctob", (void*)wctob},
    {"memalign", (void*)memalign},
    {"posix_memalign", (void*)posix_memalign},
    {"mkdir", (void*)mkdir},
    {"rmdir", (void*)rmdir},
    {"unlink", (void*)unlink},
    {"mmap64", (void*)mmap},
    {"msync", (void*)msync},
    {"open_memstream", (void*)open_memstream},
    {"poll", (void*)poll},
    {"prctl", (void*)prctl},
    {"pthread_atfork", (void*)pthread_atfork},
    {"pthread_cond_signal", (void*)pthread_cond_signal},
    {"pthread_detach", (void*)pthread_detach},
    {"pthread_equal", (void*)pthread_equal},
    {"pthread_exit", (void*)pthread_exit},
    {"pthread_mutexattr_setpshared", (void*)pthread_mutexattr_setpshared},
    {"pthread_rwlock_init", (void*)pthread_rwlock_init},
    {"pthread_rwlock_destroy", (void*)pthread_rwlock_destroy},
    {"pthread_setname_np", (void*)pthread_setname_np},
    {"rand", (void*)rand},
    {"srand", (void*)srand},
    {"sched_yield", (void*)sched_yield},
    {"strcoll", (void*)strcoll},
    {"strxfrm", (void*)strxfrm},
    {"strlcat", (void*)strlcat},
    {"strtof", (void*)strtof},
    {"strtold", (void*)strtold},
    {"strtoll", (void*)strtoll},
    {"strtoull", (void*)strtoull},
    {"swprintf", (void*)swprintf},
    {"uname", (void*)uname},
    {"ungetc", (void*)ungetc},
    {"vasprintf", (void*)vasprintf},
    {"vsscanf", (void*)vsscanf},
    {"wcscoll", (void*)wcscoll},
    {"wcsxfrm", (void*)wcsxfrm},
    {"wcslen", (void*)wcslen},
    {"wcstod", (void*)wcstod},
    {"wcstof", (void*)wcstof},
    {"wcstold", (void*)wcstold},
    {"wcstol", (void*)wcstol},
    {"wcstoll", (void*)wcstoll},
    {"wcstoul", (void*)wcstoul},
    {"wcstoull", (void*)wcstoull},
    {"wmemchr", (void*)sh_wmemchr},
    {"wmemcmp", (void*)wmemcmp},
    {"wmemcpy", (void*)wmemcpy},
    {"wmemmove", (void*)wmemmove},
    {"wmemset", (void*)wmemset},
};

constexpr int32_t kEglSuccess = 0x3000, kEglBadAlloc = 0x3003, kEglNone = 0x3038, kAny = -1;
constexpr int32_t kNativeRenderable = 0x302D, kNativeVisualId = 0x302E, kNativeVisualType = 0x302F,
                  kSurfaceType = 0x3033, kMatchNativePixmap = 0x3041, kRecordable = 0x3142, kFbTarget = 0x3147;

struct EglSub {
    void* const* vt;
    int32_t index;
};
static_assert(sizeof(EglSub) == 16 && offsetof(EglSub, index) == 8);

struct EglNative {
    void* const* vt;
};

struct EglNativeConfig {
    void* const* vt;
    int32_t renderable, visual_type, pixmap, recordable, fb_target;
};

enum class EglObj { Sub, Display, Config };

template <EglObj O, int Off>
[[noreturn]] void egl_off_path()
{
    const char* n = O == EglObj::Sub ? "subdriver" : O == EglObj::Display ? "native display" : "native config";
    fprintf(stderr, "bgal: egl %s slot 0x%x is not implemented\n", n, Off);
    abort();
}

int32_t cfg_get(const EglNativeConfig* c, int32_t attr, int32_t* out)
{
    switch (attr) {
    case kNativeRenderable: *out = c->renderable; return 1;
    case kNativeVisualId:
    case kSurfaceType: *out = 0; return 1;
    case kNativeVisualType: *out = c->visual_type; return 1;
    case kMatchNativePixmap: *out = c->pixmap; return 1;
    case kRecordable: *out = c->recordable; return 1;
    case kFbTarget: *out = c->fb_target; return 1;
    }
    return 0;
}

int32_t cfg_set(EglNativeConfig* c, int32_t attr, int32_t v)
{
    bool flag = v >= kAny && v <= 1;
    switch (attr) {
    case kNativeRenderable: c->renderable = flag ? v : c->renderable; return flag;
    case kNativeVisualType: c->visual_type = v; return 1;
    case kMatchNativePixmap: c->pixmap = v != kAny ? v : c->pixmap; return v != kAny;
    case kRecordable: c->recordable = flag ? v : c->recordable; return flag;
    case kFbTarget: c->fb_target = flag ? v : c->fb_target; return flag;
    }
    return 0;
}

int32_t cfg_match(const EglNativeConfig* want, const EglNativeConfig* c)
{
    auto eq = [](int32_t w, int32_t v) { return w == kAny || w == v; };
    return eq(want->renderable, c->renderable) && eq(want->visual_type, c->visual_type) &&
        eq(want->pixmap, c->pixmap) && eq(want->recordable, c->recordable) && eq(want->fb_target, c->fb_target);
}

int32_t cfg_destroy(EglNativeConfig* c)
{
    delete c;
    return 1;
}

void* const kConfigVt[] = {
    (void*)cfg_get,
    (void*)cfg_set,
    (void*)cfg_match,
    (void*)cfg_destroy,
    (void*)egl_off_path<EglObj::Config, 0x20>,
    (void*)egl_off_path<EglObj::Config, 0x28>,
};
static_assert(sizeof kConfigVt == 0x30);

int32_t display_ok(EglNative*) { return 1; }

void* const kDisplayVt[] = {
    (void*)display_ok,
    (void*)display_ok,
    (void*)display_ok,
    (void*)egl_off_path<EglObj::Display, 0x18>,
    (void*)egl_off_path<EglObj::Display, 0x20>,
    (void*)egl_off_path<EglObj::Display, 0x28>,
    (void*)egl_off_path<EglObj::Display, 0x30>,
    (void*)egl_off_path<EglObj::Display, 0x38>,
    (void*)egl_off_path<EglObj::Display, 0x40>,
};
static_assert(sizeof kDisplayVt == 0x48);

EglNative g_egl_display{kDisplayVt};

int32_t sub_display(EglSub*, void*, EglNative** out)
{
    *out = &g_egl_display;
    return kEglSuccess;
}

int32_t sub_config(EglSub*, EglNative*, int32_t fmt, int32_t, EglNativeConfig** out)
{
    *out = fmt ? new (std::nothrow) EglNativeConfig{kConfigVt, 0, kEglNone, kEglNone, 0, 0}
               : new (std::nothrow) EglNativeConfig{kConfigVt, kAny, kAny, kEglNone, kAny, kAny};
    return *out ? kEglSuccess : kEglBadAlloc;
}

const char* sub_extensions(EglSub*) { return nullptr; }
char* sub_more_extensions(EglSub*) { return nullptr; }
int32_t sub_destroy(EglSub*) { return kEglSuccess; }

void* const kSubVt[] = {
    (void*)sub_display,
    (void*)egl_off_path<EglObj::Sub, 0x08>,
    (void*)egl_off_path<EglObj::Sub, 0x10>,
    (void*)egl_off_path<EglObj::Sub, 0x18>,
    (void*)egl_off_path<EglObj::Sub, 0x20>,
    (void*)sub_config,
    (void*)egl_off_path<EglObj::Sub, 0x30>,
    (void*)egl_off_path<EglObj::Sub, 0x38>,
    (void*)egl_off_path<EglObj::Sub, 0x40>,
    (void*)egl_off_path<EglObj::Sub, 0x48>,
    (void*)egl_off_path<EglObj::Sub, 0x50>,
    (void*)sub_extensions,
    (void*)sub_more_extensions,
    (void*)sub_destroy,
    (void*)egl_off_path<EglObj::Sub, 0x70>,
    (void*)egl_off_path<EglObj::Sub, 0x78>,
    (void*)egl_off_path<EglObj::Sub, 0x80>,
    (void*)egl_off_path<EglObj::Sub, 0x88>,
};
static_assert(sizeof kSubVt == 0x90);

EglSub g_egl_sub{kSubVt, kAny};

void sub_version(uint32_t v[2])
{
    v[0] = 1;
    v[1] = 0;
}

EglSub* sub_create() { return &g_egl_sub; }

void* sub_sym(const char* name)
{
    if (strcmp(name, "GetSubDriverVersion") == 0)
        return (void*)sub_version;
    if (strcmp(name, "CreateSubDriver") == 0)
        return (void*)sub_create;
    return nullptr;
}

constexpr BoardLib kEglSubLib{"eglSubDriverAndroid.so", sub_sym};

}

const BoardLib* board_lib() { return &kEglSubLib; }

void* board_shim_lookup(const char* name)
{
    for (const Entry& e : kTable)
        if (strcmp(e.name, name) == 0)
            return e.fn;
    return bionic_shim_lookup(name);
}

}
