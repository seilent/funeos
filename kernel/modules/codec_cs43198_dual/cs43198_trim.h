/* SPDX-License-Identifier: GPL-2.0 */
#ifndef CS43198_TRIM_H
#define CS43198_TRIM_H

#ifdef __KERNEL__
#include <linux/errno.h>
#include <linux/types.h>
#define CS43198_RULE(r)		1
#else
#include <stdint.h>
typedef uint8_t u8;
typedef int64_t s64;

enum {
	CS43198_R_NONE,
	CS43198_R_OFF,
	CS43198_R_GPIO,
	CS43198_R_VALID,
	CS43198_R_FILTER,
	CS43198_R_DRE,
	CS43198_R_DSD,
	CS43198_R_READ,
	CS43198_R_POWER,
	CS43198_R_FS,
	CS43198_R_LEVEL,
	CS43198_R_AGE,
	CS43198_R_FAM,
	CS43198_R_RATE,
	CS43198_R_SPEED,
	CS43198_R_STRIP,
	CS43198_R_STEP,
	CS43198_R_DONE,
	CS43198_R_RET,
	CS43198_R_CLOCKED,
	CS43198_R_RAIL,
	CS43198_R_PIN,
	CS43198_R_PCM,
	CS43198_R_KEEP,
	CS43198_R_FAIL,
	CS43198_R_LEAK,
	CS43198_R_PUTOFF,
	CS43198_R_SAME,
	CS43198_R_PUT,
	CS43198_R_BRACKET,
	CS43198_R_RUNNING,
	CS43198_R_HPRAIL,
	CS43198_R_INCR,
	CS43198_R_BYTES,
	CS43198_R_PAIR,
	CS43198_R_ORDER,
	CS43198_R_TRY,
	CS43198_R_FIRST,
	CS43198_R_WAIT,
	CS43198_R_BASE,
	CS43198_R_UNSENT,
	CS43198_R_PLACE,
	CS43198_R_CLAMP,
	CS43198_R_NEW,
	CS43198_R_DIRTY,
	CS43198_R_CLEAN,
	CS43198_R_FALL,
	CS43198_R_RET0,
	CS43198_R_START,
	CS43198_R_CLK,
	CS43198_R_CHANGE,
	CS43198_R_OPENED,
	CS43198_R_SEEN,
	CS43198_R_GAP,
	CS43198_R_HELD,
};

static int cs43198_mut;
#define CS43198_RULE(r)		(cs43198_mut != CS43198_R_##r)
#endif

#define CS43198_PWR_LIVE	0xae
#define CS43198_VOL_MUTE	0xff
#define CS43198_TRIM_AGE	30
#define CS43198_CHANGE_MS	2000

enum {
	CS43198_STEP_CLK,
	CS43198_STEP_DEFAULT,
	CS43198_STEP_POWER,
	CS43198_STEP_TAIL,
	CS43198_STEP_PAGE,
	CS43198_STEP_DRE,
	CS43198_STEP_PATH,
	CS43198_STEP_SPEED,
	CS43198_STEPS,
};

#define CS43198_SET_CLK		(1u << CS43198_STEP_CLK)
#define CS43198_SET_DEFAULT	(1u << CS43198_STEP_DEFAULT)
#define CS43198_SET_POWER	(1u << CS43198_STEP_POWER)
#define CS43198_SET_TAIL	(1u << CS43198_STEP_TAIL)
#define CS43198_SET_PAGE	(1u << CS43198_STEP_PAGE)
#define CS43198_SET_DRE		(1u << CS43198_STEP_DRE)
#define CS43198_SET_PATH	(1u << CS43198_STEP_PATH)
#define CS43198_SET_SPEED	(1u << CS43198_STEP_SPEED)

static const unsigned char cs43198_trim_order[CS43198_STEPS] = {
	CS43198_STEP_CLK, CS43198_STEP_DEFAULT, CS43198_STEP_POWER, CS43198_STEP_TAIL,
	CS43198_STEP_PAGE, CS43198_STEP_DRE, CS43198_STEP_PATH, CS43198_STEP_SPEED,
};

static const char *const cs43198_step_names[CS43198_STEPS] = {
	"clk", "default", "power", "tail", "page", "dre", "path", "rate",
};

enum {
	CS43198_WHY_TRIM,
	CS43198_WHY_OFF,
	CS43198_WHY_GPIO,
	CS43198_WHY_NOCACHE,
	CS43198_WHY_DSD,
	CS43198_WHY_POWER,
	CS43198_WHY_FS,
	CS43198_WHY_LEVEL,
	CS43198_WHY_AGE,
	CS43198_WHY_WRITE,
};

static const char *const cs43198_whys[] = {
	"trimmed", "off", "gpio", "nocache", "dsd", "power", "fs", "level", "age", "write",
};

static const unsigned int cs43198_floor_sets[] = {
	CS43198_SET_CLK | CS43198_SET_SPEED,
	CS43198_SET_POWER,
	CS43198_SET_DRE | CS43198_SET_PATH,
	CS43198_SET_DEFAULT | CS43198_SET_TAIL,
	CS43198_SET_PAGE,
};

struct cs43198_rec {
	int valid;
	int keep;
	unsigned int speed;
	int fam;
	int filter;
	int fs;
	int dre;
	int opened;
	s64 born;
	s64 stopped;
};

struct cs43198_trim_in {
	int on;
	int gpio;
	int dsd;
	int card_rail;
	int rail;
	int clocked;
	int err[2];
	u8 pwr[2];
	u8 vol[2];
	int fs;
	int filter;
	int dre;
	unsigned int rate;
	unsigned int floor;
	s64 now;
	s64 cap;
};

static inline unsigned int cs43198_pcm_speed(unsigned int rate)
{
	switch (rate) {
	case 32000:
		return 0;
	case 48000:
		return 2;
	case 88200:
		return 3;
	case 96000:
		return 4;
	case 176400:
		return 5;
	case 192000:
		return 6;
	case 352800:
		return 7;
	case 384000:
		return 8;
	default:
		return 1;
	}
}

static inline int cs43198_fam(unsigned int rate)
{
	return rate % 44100 ? 1 : 2;
}

static inline int cs43198_trim_valid(const struct cs43198_rec *r, s64 now, s64 cap)
{
	if (CS43198_RULE(VALID) && !r->valid)
		return CS43198_WHY_NOCACHE;
	if (CS43198_RULE(AGE) && now - r->born > cap)
		return CS43198_WHY_AGE;
	return CS43198_WHY_TRIM;
}

static inline void cs43198_trim_open(struct cs43198_rec *r)
{
	r->opened = 1;
}

static inline void cs43198_trim_stop(struct cs43198_rec *r, int clocked, s64 now)
{
	if (clocked || !CS43198_RULE(HELD))
		r->stopped = now;
}

static inline int cs43198_trim_change(const struct cs43198_rec *r, s64 now)
{
	if (!CS43198_RULE(CHANGE) || (CS43198_RULE(OPENED) && r->opened))
		return 0;
	return !CS43198_RULE(GAP) || now - r->stopped <= CS43198_CHANGE_MS;
}

static inline int cs43198_trim_pick(const struct cs43198_rec *r, const struct cs43198_trim_in *in,
				    unsigned int *sets)
{
	int v = cs43198_trim_valid(r, in->now, in->cap);
	unsigned int i, s = 0;

	*sets = 0;
	if (CS43198_RULE(OFF) && !in->on)
		return CS43198_WHY_OFF;
	if (CS43198_RULE(GPIO) && in->gpio)
		return CS43198_WHY_GPIO;
	if (v == CS43198_WHY_NOCACHE || (CS43198_RULE(FILTER) && r->filter != in->filter) ||
	    (CS43198_RULE(DRE) && r->dre != in->dre))
		return CS43198_WHY_NOCACHE;
	if (CS43198_RULE(DSD) && in->dsd)
		return CS43198_WHY_DSD;
	for (i = 0; i < 2; i++)
		if ((CS43198_RULE(READ) && in->err[i]) || (CS43198_RULE(POWER) && in->pwr[i] != CS43198_PWR_LIVE))
			return CS43198_WHY_POWER;
	if (CS43198_RULE(FS) && r->fs != in->fs)
		return CS43198_WHY_FS;
	if (CS43198_RULE(LEVEL) && (in->vol[0] != CS43198_VOL_MUTE || in->vol[1] != CS43198_VOL_MUTE))
		return CS43198_WHY_LEVEL;
	if (v == CS43198_WHY_AGE && !cs43198_trim_change(r, in->now))
		return CS43198_WHY_AGE;
	if (CS43198_RULE(FAM) && cs43198_fam(in->rate) != r->fam)
		s = CS43198_SET_CLK | CS43198_SET_DRE | CS43198_SET_SPEED;
	else if (CS43198_RULE(RATE) && cs43198_pcm_speed(in->rate) != r->speed)
		s = CS43198_SET_DRE | CS43198_SET_SPEED;
	for (i = 0; i < sizeof(cs43198_floor_sets) / sizeof(cs43198_floor_sets[0]); i++)
		if (in->floor & (1u << i))
			s |= cs43198_floor_sets[i];
	if (CS43198_RULE(SPEED) && (s & CS43198_SET_DEFAULT))
		s |= CS43198_SET_SPEED;
	if (CS43198_RULE(STRIP) && (s & CS43198_SET_DEFAULT))
		s &= ~CS43198_SET_CLK;
	*sets = s;
	return CS43198_WHY_TRIM;
}

static inline void cs43198_trim_done(struct cs43198_rec *r, const struct cs43198_trim_in *in)
{
	if (!CS43198_RULE(DONE))
		return;
	r->speed = cs43198_pcm_speed(in->rate);
	r->fam = cs43198_fam(in->rate);
}

static inline int cs43198_trim_load(struct cs43198_rec *r, const struct cs43198_trim_in *in, unsigned int sets,
				    const unsigned char *order, int (*step)(int id, unsigned int rate), int *at,
				    int *err)
{
	unsigned int i;
	int e;

	for (i = 0; i < CS43198_STEPS; i++) {
		if (!(sets & (1u << order[i])))
			continue;
		e = step(order[i], in->rate);
		if (e && CS43198_RULE(STEP)) {
			*at = order[i];
			*err = e;
			return CS43198_WHY_WRITE;
		}
	}
	cs43198_trim_done(r, in);
	return CS43198_WHY_TRIM;
}

static inline int cs43198_trim_drop(struct cs43198_rec *r)
{
	int was = r->valid;

	r->valid = 0;
	return was;
}

static inline void cs43198_trim_start(struct cs43198_rec *r)
{
	if (CS43198_RULE(START))
		r->valid = 0;
}

static inline int cs43198_trim_write(struct cs43198_rec *r, int err)
{
	if ((CS43198_RULE(KEEP) && !r->keep) || (CS43198_RULE(FAIL) && err))
		return cs43198_trim_drop(r);
	return 0;
}

static inline int cs43198_trim_enter(struct cs43198_rec *r)
{
	int leak = 0;

	if (CS43198_RULE(LEAK) && r->keep) {
		r->keep = 0;
		cs43198_trim_drop(r);
		leak = 1;
	}
	r->keep++;
	return leak;
}

static inline void cs43198_trim_leave(struct cs43198_rec *r)
{
	r->keep--;
}

static inline void cs43198_trim_fill(struct cs43198_rec *r, const struct cs43198_trim_in *in, int ret, s64 now)
{
	if ((CS43198_RULE(RET) && ret) || (CS43198_RULE(CLOCKED) && !in->clocked) ||
	    (CS43198_RULE(RAIL) && (!in->card_rail || !in->rail)) || (CS43198_RULE(PIN) && in->gpio) ||
	    (CS43198_RULE(PCM) && in->dsd))
		return;
	r->valid = 1;
	r->speed = cs43198_pcm_speed(in->rate);
	r->fam = cs43198_fam(in->rate);
	r->filter = in->filter;
	r->fs = in->fs;
	r->dre = in->dre;
	r->born = now;
}

static inline int cs43198_prep_full(int why)
{
	if (why == CS43198_WHY_TRIM)
		return 0;
	return why != CS43198_WHY_WRITE || !CS43198_RULE(FALL);
}

static inline int cs43198_clocks_ok(const struct cs43198_trim_in *in, int held, int change)
{
	return in->clocked || (!held && !change) || !CS43198_RULE(CLK);
}

static inline int cs43198_prep_end(struct cs43198_rec *r, const struct cs43198_trim_in *in, int why, int err, s64 now)
{
	if (CS43198_RULE(SEEN))
		r->opened = 0;
	if (why == CS43198_WHY_TRIM)
		return 0;
	if (cs43198_prep_full(why))
		cs43198_trim_fill(r, in, err, now);
	return CS43198_RULE(RET0) ? err : 0;
}

static inline int cs43198_trim_skip(const struct cs43198_rec *r, int on, int same, s64 now, s64 cap)
{
	if (CS43198_RULE(PUTOFF) && !on)
		return 0;
	if (CS43198_RULE(SAME) && !same)
		return 0;
	return cs43198_trim_valid(r, now, cap) == CS43198_WHY_TRIM;
}

static inline void cs43198_trim_put(int *field, int v, int err)
{
	if (CS43198_RULE(PUT) && !err)
		*field = v;
}

#define CS43198_XFER_US		833
#define CS43198_PCM_AT_US	370
#define CS43198_DSD_AT_US	370
#define CS43198_AT_MAX_US	700

static const unsigned int cs43198_pair_regs[] = { 0x090001, 0x070000 };

static inline int cs43198_msg(u8 *buf, unsigned int reg, u8 val, int n)
{
	int i, len = 4 + (CS43198_RULE(BYTES) ? n : n + 1);

	buf[0] = reg >> 16;
	buf[1] = reg >> 8;
	buf[2] = reg;
	buf[3] = n > 1 && CS43198_RULE(INCR);
	for (i = 4; i < len; i++)
		buf[i] = val;
	return len;
}

static inline int cs43198_place(int at)
{
	if (CS43198_RULE(CLAMP) && at < 0)
		return 0;
	return CS43198_RULE(CLAMP) && at > CS43198_AT_MAX_US ? CS43198_AT_MAX_US : at;
}

static inline int cs43198_side_write(void *p, int (*pair)(void *p, unsigned int reg, s64 at, int *sent),
				     s64 (*now)(void *p), int pcm_at, int dsd_at, s64 *end)
{
	int at[2], i, j, err, sent, k = 0, ret = 0;
	s64 base = 0;

	at[0] = cs43198_place(pcm_at);
	at[1] = cs43198_place(CS43198_RULE(PLACE) ? dsd_at : pcm_at);
	for (i = 0; i < 2; i++) {
		j = CS43198_RULE(ORDER) ? i : 1 - i;
		if ((!CS43198_RULE(PAIR) && j) || (!CS43198_RULE(TRY) && ret))
			continue;
		if (!CS43198_RULE(BASE))
			base = now(p);
		sent = 0;
		err = pair(p, cs43198_pair_regs[j], CS43198_RULE(WAIT) ? base + (s64)k * 2 * CS43198_XFER_US + at[j] : 0,
			   &sent);
		ret = CS43198_RULE(FIRST) ? (ret ? ret : err) : (err ? err : ret);
		k += sent || !CS43198_RULE(UNSENT);
	}
	if (!CS43198_RULE(BASE))
		base = now(p);
	*end = CS43198_RULE(WAIT) ? base + (s64)k * 2 * CS43198_XFER_US : 0;
	return ret;
}

static inline int cs43198_vol_put(u8 *shadow, int *dirty, long v, int (*side)(void *p, u8 v), void *p)
{
	int err, changed;

	if (v < 0 || v > 0xff)
		return -EINVAL;
	if ((!CS43198_RULE(NEW) || v == *shadow) && !*dirty)
		return 0;
	changed = v != *shadow;
	*shadow = v;
	err = side(p, v);
	if (err ? CS43198_RULE(DIRTY) : CS43198_RULE(CLEAN))
		*dirty = !!err;
	return changed;
}

static inline int cs43198_bracket(int shutdown, int rail, int loaded, int clocked)
{
	if (!shutdown || !loaded)
		return 0;
	if (CS43198_RULE(HPRAIL) && !rail)
		return 0;
	if (CS43198_RULE(RUNNING) && clocked)
		return 0;
	return CS43198_RULE(BRACKET);
}

#endif
