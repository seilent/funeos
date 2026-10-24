#define _GNU_SOURCE
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

struct list {
    DIR *dir;
    struct dirent64 **ents;
    size_t n, at;
    int err;
    struct list *next;
};

static struct list *lists;

static void *real(const char *name);

static int cmp(const void *a, const void *b)
{
    return strcmp((*(struct dirent64 *const *)a)->d_name, (*(struct dirent64 *const *)b)->d_name);
}

static struct list *load(DIR *dir)
{
    static struct dirent64 *(*next)(DIR *);
    struct list *l;
    struct dirent64 *e;
    int saved = errno;

    for (l = lists; l; l = l->next)
        if (l->dir == dir)
            return l;
    if (!next)
        next = (struct dirent64 *(*)(DIR *))real("readdir64");
    if (!(l = calloc(1, sizeof(*l))))
        abort();
    l->dir = dir;
    for (;;) {
        errno = 0;
        if (!(e = next(dir))) {
            l->err = errno;
            break;
        }
        size_t len = offsetof(struct dirent64, d_name) + strlen(e->d_name) + 1;
        struct dirent64 *c = calloc(1, sizeof(*c) > len ? sizeof(*c) : len);
        if (!c || !(l->ents = realloc(l->ents, (l->n + 1) * sizeof(*l->ents))))
            abort();
        memcpy(c, e, len);
        l->ents[l->n++] = c;
    }
    qsort(l->ents, l->n, sizeof(*l->ents), cmp);
    l->next = lists;
    lists = l;
    errno = saved;
    return l;
}

struct dirent64 *readdir64(DIR *dir)
{
    struct list *l = load(dir);

    if (l->at < l->n)
        return l->ents[l->at++];
    if (l->err)
        errno = l->err;
    return NULL;
}

struct dirent *readdir(DIR *dir)
{
    return (struct dirent *)readdir64(dir);
}

static void *real(const char *name)
{
    void *f = dlsym(RTLD_NEXT, name);

    if (!f)
        abort();
    return f;
}

static void drop(DIR *dir)
{
    struct list **p, *l;

    for (p = &lists; (l = *p); p = &l->next)
        if (l->dir == dir) {
            *p = l->next;
            while (l->n)
                free(l->ents[--l->n]);
            free(l->ents);
            free(l);
            return;
        }
}

DIR *opendir(const char *name)
{
    static DIR *(*f)(const char *);
    DIR *dir;

    if (!f)
        f = (DIR *(*)(const char *))real("opendir");
    if ((dir = f(name)))
        drop(dir);
    return dir;
}

DIR *fdopendir(int fd)
{
    static DIR *(*f)(int);
    DIR *dir;

    if (!f)
        f = (DIR *(*)(int))real("fdopendir");
    if ((dir = f(fd)))
        drop(dir);
    return dir;
}

void rewinddir(DIR *dir)
{
    static void (*f)(DIR *);

    if (!f)
        f = (void (*)(DIR *))real("rewinddir");
    drop(dir);
    f(dir);
}

int closedir(DIR *dir)
{
    static int (*f)(DIR *);

    if (!f)
        f = (int (*)(DIR *))real("closedir");
    drop(dir);
    return f(dir);
}

long telldir(DIR *dir)
{
    (void)dir;
    abort();
}

void seekdir(DIR *dir, long pos)
{
    (void)dir;
    (void)pos;
    abort();
}

int readdir_r(DIR *dir, struct dirent *e, struct dirent **r)
{
    (void)dir;
    (void)e;
    (void)r;
    abort();
}

int readdir64_r(DIR *dir, struct dirent64 *e, struct dirent64 **r)
{
    (void)dir;
    (void)e;
    (void)r;
    abort();
}
