#define JPEG_INTERNALS
#include "jinclude.h"
#include "jpeglib.h"
#include "jmemsys.h"

#include <stdint.h>
#include <string.h>

#include "arena.h"

#define FD_GROUP 8
#define FD_GROUP_COEFS (FD_GROUP * DCTSIZE2)
#define FD_GROUP_BYTES (FD_GROUP_COEFS * (long)sizeof(JCOEF))
#define FD_HEAD 6
#define FD_RECORD (FD_HEAD + FD_GROUP * (9 + DCTSIZE2 * 3))
#define FD_RESERVE ((size_t)64 << 10)
#define FD_SLACK 64
#define FD_MIN_FREE_PART 8
#define FD_DEAD 0xFFFFFFFFu

typedef struct {
  uint32_t *idx;
  uint32_t groups;
  uint32_t id;
  long row_bytes;
  uint64_t keep;
} fd_store;

static __thread struct {
  unsigned char *base;
  size_t cap, top;
  fd_store *stores[MAX_COMPONENTS];
  int count, open;
} pool;

static __thread struct {
  int on;
  unsigned from, to;
} band;

static __thread unsigned compactions;
static __thread size_t live_peak;

static fd_store *store_of(backing_store_ptr info)
{
  fd_store *s;
  memcpy(&s, info->temp_name, sizeof s);
  return s;
}

static unsigned char *put_mask(unsigned char *p, uint64_t m)
{
  const uint32_t half[2] = { (uint32_t)m, (uint32_t)(m >> 32) };
  unsigned char *at = p++;
  unsigned set = 0;
  for (int h = 0; h < 2; h++)
    for (uint32_t v = half[h], i = h * 4; v; v >>= 8, i++)
      if (v & 0xFF) {
        set |= 1u << i;
        *p++ = (unsigned char)v;
      }
  *at = (unsigned char)set;
  return p;
}

static const unsigned char *get_mask(const unsigned char *p, uint64_t *m)
{
  uint32_t half[2] = { 0, 0 };
  for (unsigned set = *p++; set; set &= set - 1) {
    int i = __builtin_ctz(set);
    half[i >> 2] |= (uint32_t)*p++ << (i & 3) * 8;
  }
  *m = (uint64_t)half[1] << 32 | half[0];
  return p;
}

static size_t put_values(const JCOEF *c, unsigned char *o, uint64_t keep)
{
  unsigned char *p = o;
  int any = 0;
  for (int b = 0; b < FD_GROUP; b++, c += DCTSIZE2) {
    unsigned char val[DCTSIZE2 * 3], *q = val;
    uint64_t m = 0;
    for (int k = 0; k < DCTSIZE2; k++) {
      int v = c[jpeg_natural_order[k]];
      if (!v)
        continue;
      m |= (uint64_t)1 << k;
      if (!(keep >> k & 1))
        continue;
      if (v >= -127 && v <= 127) {
        *q++ = (unsigned char)(signed char)v;
      } else {
        *q++ = 0x80;
        *q++ = (unsigned char)(v & 0xFF);
        *q++ = (unsigned char)((v >> 8) & 0xFF);
      }
    }
    p = put_mask(p, m);
    memcpy(p, val, (size_t)(q - val));
    p += q - val;
    any |= m != 0;
  }
  return any ? (size_t)(p - o) : 0;
}

static const unsigned char *skip_values(const unsigned char *p, uint64_t m, uint64_t keep)
{
  for (int n = __builtin_popcountll(m & keep); n; n--)
    p += *p == 0x80 ? 3 : 1;
  return p;
}

static void get_values(const unsigned char *p, JCOEF *c, uint64_t keep)
{
  memset(c, 0, FD_GROUP_BYTES);
  for (int b = 0; b < FD_GROUP; b++, c += DCTSIZE2) {
    uint64_t m;
    p = get_mask(p, &m);
    while (m) {
      int k = __builtin_ctzll(m), at = jpeg_natural_order[k];
      m &= m - 1;
      if (!(keep >> k & 1)) {
        c[at] = 1;
      } else if (*p == 0x80) {
        c[at] = (JCOEF)(p[1] | p[2] << 8);
        p += 3;
      } else {
        c[at] = (signed char)*p++;
      }
    }
  }
}

size_t fd_jstore_put(const JCOEF *c, unsigned char *o)
{
  return put_values(c, o, ~(uint64_t)0);
}

void fd_jstore_get(const unsigned char *p, JCOEF *c)
{
  get_values(p, c, ~(uint64_t)0);
}

static uint64_t used_coefs(int size)
{
  unsigned line = size == 1 ? 0x01 : size == 2 ? 0xAB : size == 4 ? 0xEF : size < DCTSIZE ? (1u << size) - 1 : 0xFF;
  uint64_t m = 0x0F0F0F0F;
  for (int y = 0; y < DCTSIZE; y++)
    if (line >> y & 1)
      m |= (uint64_t)line << (y * DCTSIZE);
  return m;
}

static uint64_t kept_coefs(j_common_ptr cinfo, long bytes)
{
  j_decompress_ptr d = (j_decompress_ptr)cinfo;
  uint64_t m = 0;
  if (!cinfo->is_decompressor || !d->comp_info)
    return ~(uint64_t)0;
  for (int i = 0; i < d->num_components; i++) {
    const jpeg_component_info *p = &d->comp_info[i];
    long w = jround_up((long)p->width_in_blocks, (long)p->h_samp_factor),
         h = jround_up((long)p->height_in_blocks, (long)p->v_samp_factor);
    if (w * h * (long)sizeof(JBLOCK) == bytes)
      m |= used_coefs(p->DCT_scaled_size);
  }
  if (!m)
    return ~(uint64_t)0;
  uint64_t z = 0;
  for (int k = 0; k < DCTSIZE2; k++)
    z |= (m >> jpeg_natural_order[k] & 1) << k;
  return z;
}

static int whole_group(const fd_store *s, uint32_t g)
{
  long at = (long)g * FD_GROUP_BYTES;
  return !band.on || (at / s->row_bytes < (long)band.to && (at + FD_GROUP_BYTES - 1) / s->row_bytes >= (long)band.from);
}

static size_t put_marks(const JCOEF *c, unsigned char *o)
{
  unsigned char *p = o;
  int any = 0;
  for (int b = 0; b < FD_GROUP; b++, c += DCTSIZE2) {
    uint64_t m = 0;
    for (int k = 0; k < DCTSIZE2; k++)
      m |= (uint64_t)(c[jpeg_natural_order[k]] != 0) << k;
    p = put_mask(p, m);
    any |= m != 0;
  }
  return any ? (size_t)(p - o) : 0;
}

static void get_marks(const unsigned char *p, JCOEF *c)
{
  memset(c, 0, FD_GROUP_BYTES);
  for (int b = 0; b < FD_GROUP; b++, c += DCTSIZE2) {
    uint64_t m;
    p = get_mask(p, &m);
    for (; m; m &= m - 1)
      c[jpeg_natural_order[__builtin_ctzll(m)]] = 1;
  }
}

static void get_group(const fd_store *s, uint32_t g, JCOEF *c)
{
  if (!s->idx[g])
    memset(c, 0, FD_GROUP_BYTES);
  else if (whole_group(s, g))
    get_values(pool.base + s->idx[g] - 1 + FD_HEAD, c, s->keep);
  else
    get_marks(pool.base + s->idx[g] - 1 + FD_HEAD, c);
}

static void compact(void)
{
  size_t r = 0, w = 0;
  while (r < pool.top) {
    uint16_t len;
    uint32_t owner;
    memcpy(&len, pool.base + r, 2);
    memcpy(&owner, pool.base + r + 2, 4);
    if (owner != FD_DEAD) {
      if (w != r)
        memmove(pool.base + w, pool.base + r, len);
      pool.stores[owner >> 24]->idx[owner & 0xFFFFFF] = (uint32_t)w + 1;
      w += len;
    }
    r += len;
  }
  pool.top = w;
  compactions++;
}

static void put_record(j_common_ptr cinfo, fd_store *s, uint32_t g, const JCOEF *c)
{
  unsigned char rec[FD_RECORD];
  size_t body = whole_group(s, g) ? put_values(c, rec + FD_HEAD, s->keep) : put_marks(c, rec + FD_HEAD);
  if (s->idx[g]) {
    uint32_t dead = FD_DEAD;
    memcpy(pool.base + s->idx[g] - 1 + 2, &dead, 4);
    s->idx[g] = 0;
  }
  if (!body)
    return;
  if (!pool.base) {
    size_t left = fd_arena_left();
    if (left <= FD_RESERVE + FD_SLACK)
      ERREXIT(cinfo, JERR_TFILE_WRITE);
    pool.cap = left - FD_RESERVE - FD_SLACK;
    pool.base = (unsigned char *)fd_arena_alloc(pool.cap);
    if (!pool.base)
      ERREXIT(cinfo, JERR_TFILE_WRITE);
  }
  uint16_t len = (uint16_t)(FD_HEAD + body);
  uint32_t owner = s->id << 24 | g;
  if (pool.cap - pool.top < len) {
    compact();
    if (pool.cap - pool.top < len || pool.cap - pool.top < pool.cap / FD_MIN_FREE_PART)
      ERREXIT(cinfo, JERR_TFILE_WRITE);
  }
  memcpy(rec, &len, 2);
  memcpy(rec + 2, &owner, 4);
  memcpy(pool.base + pool.top, rec, len);
  s->idx[g] = (uint32_t)pool.top + 1;
  pool.top += len;
  if (pool.top > live_peak)
    live_peak = pool.top;
}

static void read_store(j_common_ptr cinfo, backing_store_ptr info, void *buffer_address, long file_offset,
                       long byte_count)
{
  fd_store *s = store_of(info);
  JCOEF tmp[FD_GROUP_COEFS];
  unsigned char *dst = (unsigned char *)buffer_address;
  long pos = file_offset, end = file_offset + byte_count;
  while (pos < end) {
    uint32_t g = (uint32_t)(pos / FD_GROUP_BYTES);
    long in = pos - (long)g * FD_GROUP_BYTES, n = MIN(FD_GROUP_BYTES - in, end - pos);
    if (g >= s->groups)
      ERREXIT(cinfo, JERR_TFILE_READ);
    if (!in && n == FD_GROUP_BYTES) {
      get_group(s, g, (JCOEF *)dst);
    } else {
      get_group(s, g, tmp);
      memcpy(dst, (unsigned char *)tmp + in, n);
    }
    dst += n;
    pos += n;
  }
}

static void write_store(j_common_ptr cinfo, backing_store_ptr info, void *buffer_address, long file_offset,
                        long byte_count)
{
  fd_store *s = store_of(info);
  JCOEF tmp[FD_GROUP_COEFS];
  const unsigned char *src = (const unsigned char *)buffer_address;
  long pos = file_offset, end = file_offset + byte_count;
  while (pos < end) {
    uint32_t g = (uint32_t)(pos / FD_GROUP_BYTES);
    long in = pos - (long)g * FD_GROUP_BYTES, n = MIN(FD_GROUP_BYTES - in, end - pos);
    if (g >= s->groups)
      ERREXIT(cinfo, JERR_TFILE_WRITE);
    if (!in && n == FD_GROUP_BYTES) {
      put_record(cinfo, s, g, (const JCOEF *)src);
    } else {
      get_group(s, g, tmp);
      memcpy((unsigned char *)tmp + in, src, n);
      put_record(cinfo, s, g, tmp);
    }
    src += n;
    pos += n;
  }
}

static void close_store(j_common_ptr cinfo, backing_store_ptr info)
{
  if (--pool.open == 0)
    memset(&pool, 0, sizeof pool);
}

GLOBAL(void *)
jpeg_get_small(j_common_ptr cinfo, size_t sizeofobject)
{
  return fd_arena_alloc(sizeofobject);
}

GLOBAL(void)
jpeg_free_small(j_common_ptr cinfo, void *object, size_t sizeofobject)
{
}

GLOBAL(void *)
jpeg_get_large(j_common_ptr cinfo, size_t sizeofobject)
{
  return fd_arena_alloc(sizeofobject);
}

GLOBAL(void)
jpeg_free_large(j_common_ptr cinfo, void *object, size_t sizeofobject)
{
}

GLOBAL(size_t)
jpeg_mem_available(j_common_ptr cinfo, size_t min_bytes_needed,
                   size_t max_bytes_needed, size_t already_allocated)
{
  size_t left;
  if (max_bytes_needed > min_bytes_needed &&
      !fd_arena_admit(min_bytes_needed, max_bytes_needed - min_bytes_needed))
    ERREXIT(cinfo, JERR_OUT_OF_MEMORY);
  left = fd_arena_left();
  return max_bytes_needed <= left && left - max_bytes_needed >= FD_RESERVE ? left : min_bytes_needed;
}

GLOBAL(void)
jpeg_open_backing_store(j_common_ptr cinfo, backing_store_ptr info,
                        long total_bytes_needed)
{
  uint64_t groups = ((uint64_t)total_bytes_needed + FD_GROUP_BYTES - 1) / FD_GROUP_BYTES;
  if (!pool.open) {
    memset(&pool, 0, sizeof pool);
    compactions = 0;
    live_peak = 0;
  }
  if (pool.count >= MAX_COMPONENTS || groups >= (1u << 24))
    ERREXIT(cinfo, JERR_TFILE_CREATE);
  fd_store *s = (fd_store *)fd_arena_alloc(sizeof *s);
  uint32_t *idx = (uint32_t *)fd_arena_alloc((size_t)groups * 4);
  if (!s || !idx)
    ERREXIT(cinfo, JERR_TFILE_CREATE);
  memset(idx, 0, (size_t)groups * 4);
  s->idx = idx;
  s->groups = (uint32_t)groups;
  s->id = (uint32_t)pool.count;
  s->keep = kept_coefs(cinfo, total_bytes_needed);
  s->row_bytes = total_bytes_needed;
  if (cinfo->is_decompressor && ((j_decompress_ptr)cinfo)->total_iMCU_rows)
    s->row_bytes = total_bytes_needed / (long)((j_decompress_ptr)cinfo)->total_iMCU_rows;
  pool.stores[pool.count++] = s;
  pool.open++;
  memcpy(info->temp_name, &s, sizeof s);
  info->read_backing_store = read_store;
  info->write_backing_store = write_store;
  info->close_backing_store = close_store;
}

int fd_jstore_open(void)
{
  return pool.open > 0;
}

void fd_jstore_band(int on, unsigned from, unsigned to)
{
  band.on = on;
  band.from = from;
  band.to = to;
}

size_t fd_jstore_room(void)
{
  return pool.cap;
}

size_t fd_jstore_load(unsigned *rows, unsigned n)
{
  size_t fixed = 0;
  for (int i = 0; i < pool.count; i++) {
    const fd_store *s = pool.stores[i];
    for (uint32_t g = 0; g < s->groups; g++) {
      const unsigned char *p;
      unsigned v = 0;
      if (!s->idx[g])
        continue;
      const int whole = whole_group(s, g);
      p = pool.base + s->idx[g] - 1 + FD_HEAD;
      fixed += FD_HEAD;
      for (int b = 0; b < FD_GROUP; b++) {
        const unsigned char *q = p;
        uint64_t m;
        p = get_mask(p, &m);
        fixed += (size_t)(p - q);
        v += (unsigned)__builtin_popcountll(m & s->keep) + (m & 1) * 2;
        if (whole)
          p = skip_values(p, m, s->keep);
      }
      long r = (long)g * FD_GROUP_BYTES / s->row_bytes;
      rows[r < (long)n ? r : (long)n - 1] += v;
    }
  }
  return fixed;
}

unsigned fd_jstore_compactions(void)
{
  return compactions;
}

size_t fd_jstore_peak(void)
{
  return live_peak;
}

GLOBAL(long)
jpeg_mem_init(j_common_ptr cinfo)
{
  return 0;
}

GLOBAL(void)
jpeg_mem_term(j_common_ptr cinfo)
{
}
