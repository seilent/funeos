#include "bgal.h"

#include <cerrno>
#include <climits>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <clocale>
#include <strings.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

extern "C" {
int _setjmp(void*);
void _longjmp(void*, int) __attribute__((noreturn));
int compress2(unsigned char*, unsigned long*, const unsigned char*, unsigned long, int);
unsigned long compressBound(unsigned long);
int uncompress(unsigned char*, unsigned long*, const unsigned char*, unsigned long);
}

namespace bgal {

namespace {

int sh_vsnprintf(char* d, size_t n, const char* fmt, va_list ap)
{
    if (n > SSIZE_MAX)
        abort();
    return vsnprintf(d, n, fmt, ap);
}

int sh_snprintf(char* d, size_t n, const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = sh_vsnprintf(d, n, fmt, ap);
    va_end(ap);
    return r;
}

int sh_snprintf_chk(char* d, size_t n, int, size_t dn, const char* fmt, ...)
{
    if (dn != (size_t)-1 && n > dn)
        abort();
    va_list ap;
    va_start(ap, fmt);
    int r = sh_vsnprintf(d, n, fmt, ap);
    va_end(ap);
    return r;
}

int sh_sprintf_chk(char* d, int, size_t dn, const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = dn == (size_t)-1 ? vsprintf(d, fmt, ap) : vsnprintf(d, dn, fmt, ap);
    va_end(ap);
    if (dn != (size_t)-1 && r >= 0 && (size_t)r >= dn)
        abort();
    return r;
}

char* sh_strcpy_chk(char* d, const char* s, size_t dn)
{
    if (dn != (size_t)-1 && strlen(s) + 1 > dn)
        abort();
    return strcpy(d, s);
}

char* sh_strrchr_chk(const char* s, int c, size_t sn)
{
    for (const char* save = nullptr;; s++, sn--) {
        if (sn == 0)
            abort();
        if (*s == (char)c)
            save = s;
        if (!*s)
            return (char*)save;
    }
}

ssize_t sh_write_chk(int fd, const void* b, size_t n, size_t bn)
{
    if (n > SSIZE_MAX || (bn != (size_t)-1 && n > bn))
        abort();
    return write(fd, b, n);
}

int sh_property_get(const char*, char* value)
{
    if (value)
        value[0] = 0;
    return 0;
}

int sh_system_property_set(const char*, const char*) { return 0; }

int sh_property_set(const char*, const char*) { return 0; }

long sh_sysconf(int name)
{
    switch (name) {
    case 39:
        return (long)sysconf(_SC_PAGESIZE);
    case 96:
        return (long)sysconf(_SC_NPROCESSORS_CONF);
    case 97:
        return (long)sysconf(_SC_NPROCESSORS_ONLN);
    default:
        errno = EINVAL;
        return -1;
    }
}

int sh_system(const char*) { return -1; }

size_t sh_strlcpy(char* d, const char* s, size_t n)
{
    size_t sl = strlen(s);
    if (n) {
        size_t c = sl < n - 1 ? sl : n - 1;
        memcpy(d, s, c);
        d[c] = 0;
    }
    return sl;
}

void* sh_memchr(const void* s, int c, size_t n) { return const_cast<void*>(memchr(s, c, n)); }

int sh_open(const char* path, int flags, ...)
{
    mode_t m = 0;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        m = (mode_t)va_arg(ap, int);
        va_end(ap);
    }
    return open(path, flags, m);
}

int sh_fcntl(int fd, int cmd, ...)
{
    va_list ap;
    va_start(ap, cmd);
    void* arg = va_arg(ap, void*);
    va_end(ap);
    return fcntl(fd, cmd, arg);
}

int sh_getc(FILE* f) { return fgetc(f); }

struct NativeHandle {
    int version;
    int num_fds;
    int num_ints;
    int data[0];
};

NativeHandle* sh_native_handle_create(int num_fds, int num_ints)
{
    if (num_fds < 0 || num_ints < 0)
        return nullptr;
    size_t sz = sizeof(NativeHandle) + sizeof(int) * ((size_t)num_fds + (size_t)num_ints);
    NativeHandle* h = (NativeHandle*)malloc(sz);
    if (!h)
        return nullptr;
    h->version = (int)sizeof(NativeHandle);
    h->num_fds = num_fds;
    h->num_ints = num_ints;
    return h;
}

int sh_native_handle_delete(NativeHandle* h)
{
    free(h);
    return 0;
}

int sh_native_handle_close(const NativeHandle* h)
{
    if (!h)
        return 0;
    for (int i = 0; i < h->num_fds; i++)
        if (h->data[i] >= 0)
            close(h->data[i]);
    return 0;
}

constexpr unsigned long kAshmemSetName = 0x41007701;
constexpr unsigned long kAshmemSetSize = 0x40087703;

int sh_ashmem_create_region(const char* name, size_t size)
{
    int fd = sh_open("/dev/ashmem", O_RDWR | O_CLOEXEC);
    if (fd < 0)
        return -1;
    if (name) {
        char buf[256];
        snprintf(buf, sizeof buf, "%s", name);
        ioctl(fd, kAshmemSetName, buf);
    }
    if (ioctl(fd, kAshmemSetSize, size) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

constexpr unsigned long kDrmDropMaster = 0x641f;
constexpr unsigned long kDrmSetVersion = 0xc0106407;

struct DrmSetVersion {
    int di_major;
    int di_minor;
    int dd_major;
    int dd_minor;
};

int sh_drm_open_render(int minor)
{
    char path[64];
    snprintf(path, sizeof path, "/dev/dri/renderD%d", 128 + minor);
    return sh_open(path, O_RDWR | O_CLOEXEC);
}

int sh_drm_close(int fd) { return close(fd); }
int sh_drm_drop_master(int fd) { return ioctl(fd, kDrmDropMaster, 0); }
int sh_drm_set_interface_version(int fd, DrmSetVersion* v) { return ioctl(fd, kDrmSetVersion, v); }

constexpr unsigned long kSyncMerge = 0xc0283e01;
constexpr unsigned long kSwSyncCreateFence = 0xc0285700;
constexpr unsigned long kSwSyncInc = 0x40045701;

struct SyncMergeData {
    int32_t fd2;
    char name[32];
    int32_t fence;
};

int sh_sync_merge(const char* name, int fd1, int fd2)
{
    SyncMergeData data{};
    data.fd2 = fd2;
    sh_strlcpy(data.name, name ? name : "", sizeof data.name);
    data.fence = -1;
    int r;
    do
        r = ioctl(fd1, kSyncMerge, &data);
    while (r == -1 && (errno == EINTR || errno == EAGAIN));
    if (r < 0)
        return -1;
    return data.fence;
}

struct SyncFenceInfoData {
    uint32_t len;
    char name[32];
    int32_t status;
    uint8_t pt_info[0];
};

struct SyncPtInfo {
    uint32_t len;
    char obj_name[32];
    char driver_name[32];
    int32_t status;
    uint64_t timestamp_ns;
    uint8_t driver_data[0];
};

constexpr unsigned long kSyncFenceInfo = 0xc0283e02;
constexpr uint32_t kSyncInfoBytes = 4096;
static_assert(sizeof(SyncFenceInfoData) == 40 && sizeof(SyncPtInfo) == 80);
static_assert(kSyncFenceInfo == _IOWR('>', 2, SyncFenceInfoData));

void* sh_sync_fence_info(int fd)
{
    SyncFenceInfoData* info = (SyncFenceInfoData*)malloc(kSyncInfoBytes);
    if (!info)
        return nullptr;
    info->len = kSyncInfoBytes;
    if (ioctl(fd, kSyncFenceInfo, info) < 0) {
        int e = errno;
        free(info);
        errno = e;
        return nullptr;
    }
    return info;
}

void* sh_sync_pt_info(void* data, void* prev)
{
    SyncFenceInfoData* info = (SyncFenceInfoData*)data;
    SyncPtInfo* last = (SyncPtInfo*)prev;
    uint8_t* at = last ? (uint8_t*)last + last->len : info->pt_info;
    if ((size_t)(at - (uint8_t*)info) >= info->len)
        return nullptr;
    return at;
}

struct SwSyncCreateFenceData {
    uint32_t value;
    char name[32];
    int32_t fence;
};

int sh_sw_sync_fence_create(int fd, const char* name, unsigned value)
{
    SwSyncCreateFenceData data{};
    data.value = value;
    sh_strlcpy(data.name, name ? name : "", sizeof data.name);
    data.fence = -1;
    if (ioctl(fd, kSwSyncCreateFence, &data) < 0)
        return -1;
    return data.fence;
}

int sh_sw_sync_timeline_inc(int fd, unsigned inc) { return ioctl(fd, kSwSyncInc, &inc); }

int sh_hw_get_module(const char* id, const void** module)
{
    if (module)
        *module = nullptr;
    if (!id || strcmp(id, "gralloc") != 0 || !module)
        return -ENOENT;
    void* hmi = sym("HMI");
    if (!hmi)
        return -ENOENT;
    *module = hmi;
    return 0;
}

struct Entry {
    const char* name;
    void* fn;
};

const Entry kTable[] = {
    {"hw_get_module", (void*)sh_hw_get_module},
    {"__snprintf_chk", (void*)sh_snprintf_chk},
    {"__sprintf_chk", (void*)sh_sprintf_chk},
    {"__strcpy_chk", (void*)sh_strcpy_chk},
    {"__strrchr_chk", (void*)sh_strrchr_chk},
    {"__write_chk", (void*)sh_write_chk},
    {"__stack_chk_guard", (void*)&stack_guard},
    {"__system_property_get", (void*)sh_property_get},
    {"__system_property_set", (void*)sh_system_property_set},
    {"property_set", (void*)sh_property_set},
    {"abort", (void*)(void (*)())abort},
    {"system", (void*)sh_system},
    {"sysconf", (void*)sh_sysconf},
    {"open", (void*)sh_open},
    {"fcntl", (void*)sh_fcntl},
    {"write", (void*)(ssize_t(*)(int, const void*, size_t))write},
    {"readlink", (void*)readlink},
    {"sched_setaffinity", (void*)sched_setaffinity},
    {"setlocale", (void*)setlocale},
    {"getenv", (void*)getenv},
    {"nanosleep", (void*)nanosleep},
    {"clock_nanosleep", (void*)clock_nanosleep},
    {"mmap", (void*)mmap},
    {"munmap", (void*)munmap},
    {"qsort", (void*)qsort},
    {"memchr", (void*)sh_memchr},
    {"stpcpy", (void*)stpcpy},
    {"strcasecmp", (void*)strcasecmp},
    {"strcspn", (void*)strcspn},
    {"strdup", (void*)strdup},
    {"strlcpy", (void*)sh_strlcpy},
    {"strnlen", (void*)strnlen},
    {"strtod", (void*)strtod},
    {"strtol", (void*)strtol},
    {"strtoul", (void*)strtoul},
    {"printf", (void*)printf},
    {"vfprintf", (void*)vfprintf},
    {"vsnprintf", (void*)sh_vsnprintf},
    {"snprintf", (void*)sh_snprintf},
    {"sprintf", (void*)sprintf},
    {"fgets", (void*)fgets},
    {"getc", (void*)sh_getc},
    {"feof", (void*)feof},
    {"ferror", (void*)ferror},
    {"perror", (void*)perror},
    {"puts", (void*)puts},
    {"setjmp", (void*)_setjmp},
    {"longjmp", (void*)_longjmp},
    {"pthread_cond_broadcast", (void*)pthread_cond_broadcast},
    {"pthread_cond_destroy", (void*)pthread_cond_destroy},
    {"pthread_cond_init", (void*)pthread_cond_init},
    {"pthread_cond_timedwait", (void*)pthread_cond_timedwait},
    {"pthread_cond_wait", (void*)pthread_cond_wait},
    {"acos", (void*)(double (*)(double))acos},
    {"asin", (void*)(double (*)(double))asin},
    {"atan", (void*)(double (*)(double))atan},
    {"atan2", (void*)(double (*)(double, double))atan2},
    {"cos", (void*)(double (*)(double))cos},
    {"cosh", (void*)(double (*)(double))cosh},
    {"log", (void*)(double (*)(double))log},
    {"pow", (void*)(double (*)(double, double))pow},
    {"sin", (void*)(double (*)(double))sin},
    {"sinh", (void*)(double (*)(double))sinh},
    {"sqrt", (void*)(double (*)(double))sqrt},
    {"tan", (void*)(double (*)(double))tan},
    {"tanh", (void*)(double (*)(double))tanh},
    {"compress2", (void*)compress2},
    {"compressBound", (void*)compressBound},
    {"uncompress", (void*)uncompress},
    {"ashmem_create_region", (void*)sh_ashmem_create_region},
    {"native_handle_create", (void*)sh_native_handle_create},
    {"native_handle_delete", (void*)sh_native_handle_delete},
    {"native_handle_close", (void*)sh_native_handle_close},
    {"drmOpenRender", (void*)sh_drm_open_render},
    {"drmClose", (void*)sh_drm_close},
    {"drmDropMaster", (void*)sh_drm_drop_master},
    {"drmSetInterfaceVersion", (void*)sh_drm_set_interface_version},
    {"sync_merge", (void*)sh_sync_merge},
    {"sync_fence_info", (void*)sh_sync_fence_info},
    {"sync_pt_info", (void*)sh_sync_pt_info},
    {"sw_sync_fence_create", (void*)sh_sw_sync_fence_create},
    {"sw_sync_timeline_inc", (void*)sh_sw_sync_timeline_inc},
};

}

void* bionic_shim_lookup(const char* name)
{
    for (const Entry& e : kTable)
        if (strcmp(e.name, name) == 0)
            return e.fn;
    return nullptr;
}

}
