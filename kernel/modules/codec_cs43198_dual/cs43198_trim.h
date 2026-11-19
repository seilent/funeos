#ifndef CS43198_TRIM_H
#define CS43198_TRIM_H

#ifdef __KERNEL__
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
};

static int cs43198_mut;
#define CS43198_RULE(r)		(cs43198_mut != CS43198_R_##r)
#endif

#define CS43198_PWR_LIVE	0xae
#define CS43198_VOL_MUTE	0xff
#define CS43198_TRIM_AGE	30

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
	s64 born;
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
	if (v == CS43198_WHY_AGE)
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
				    const unsigned char *order, int (*step)(int id, unsigned int rate))
{
	unsigned int i;

	for (i = 0; i < CS43198_STEPS; i++)
		if ((sets & (1u << order[i])) && step(order[i], in->rate) && CS43198_RULE(STEP))
			return CS43198_WHY_WRITE;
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
