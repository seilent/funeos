#ifndef CS43131_PREP_H
#define CS43131_PREP_H

#include "codec_rules.h"

#ifdef __KERNEL__
#define CS43131_RULE(r)		1
#else
enum {
	CS43131_R_NONE,
	CS43131_R_RET,
	CS43131_R_FIRST,
	CS43131_R_DROP,
};

static int cs43131_mut;
#define CS43131_RULE(r)		(cs43131_mut != CS43131_R_##r)
#endif

enum {
	CS43131_LOAD_TRIM,
	CS43131_LOAD_GAIN,
	CS43131_LOAD_FRESH,
	CS43131_LOAD_NARROW,
	CS43131_LOAD_SKIP,
};

struct cs43131_prep {
	int shut;
	int warm;
	int valid;
	int same;
	int amp_on;
	int fs_ok;
	int up_due;
	int answers;
	const char *why;
	int err;
};

enum {
	CS43131_STEP_MUTE,
	CS43131_STEP_RATE,
	CS43131_STEP_SIZE,
	CS43131_STEP_PATH,
	CS43131_STEP_DRE,
	CS43131_STEP_VOL_A,
	CS43131_STEP_VOL_B,
	CS43131_STEPS,
};

#define CS43131_SET_ALL		((1u << CS43131_STEPS) - 1)
#define CS43131_SET_FORMAT	(CS43131_SET_ALL & ~(1u << CS43131_STEP_MUTE))
#define CS43131_ON_ANY		(CODEC_ON_SPEED | CODEC_ON_FAM | CODEC_ON_MODE | CODEC_ON_DSD_RATE)

static const struct codec_step cs43131_steps[CS43131_STEPS] = {
	[CS43131_STEP_MUTE] = { .xfers = 2 },
	[CS43131_STEP_RATE] = { .on = CODEC_ON_SPEED | CODEC_ON_MODE, .xfers = 1 },
	[CS43131_STEP_SIZE] = { .on = CODEC_ON_MODE, .xfers = 1 },
	[CS43131_STEP_PATH] = { .on = CODEC_ON_MODE | CODEC_ON_DSD_RATE, .xfers = 1 },
	[CS43131_STEP_DRE] = { .on = CS43131_ON_ANY, .xfers = 6 },
	[CS43131_STEP_VOL_A] = { .xfers = 2 },
	[CS43131_STEP_VOL_B] = { .xfers = 2 },
};

static const unsigned char cs43131_pcm_order[CS43131_STEPS] = {
	CS43131_STEP_MUTE, CS43131_STEP_RATE, CS43131_STEP_SIZE, CS43131_STEP_PATH,
	CS43131_STEP_DRE, CS43131_STEP_VOL_A, CS43131_STEP_VOL_B,
};

static const unsigned char cs43131_dop_order[CS43131_STEPS] = {
	CS43131_STEP_MUTE, CS43131_STEP_PATH, CS43131_STEP_RATE, CS43131_STEP_SIZE,
	CS43131_STEP_DRE, CS43131_STEP_VOL_A, CS43131_STEP_VOL_B,
};

static const char *const cs43131_step_names[CS43131_STEPS] = {
	"mute", "rate", "size", "path", "dre", "vol_a", "vol_b",
};

static inline int cs43131_prep_load(const struct cs43131_prep *p)
{
	if (!p->amp_on)
		return CS43131_LOAD_FRESH;
	if (!p->valid || !p->same)
		return CS43131_LOAD_NARROW;
	return CS43131_LOAD_SKIP;
}

static inline int cs43131_prep_pick(const struct cs43131_prep *p)
{
	if (p->warm && p->valid && p->same && (p->amp_on ? p->fs_ok : p->up_due))
		return CS43131_LOAD_TRIM;
	if (p->amp_on && !p->fs_ok)
		return CS43131_LOAD_GAIN;
	return cs43131_prep_load(p);
}

static inline int cs43131_prep_devid(int load)
{
	return load != CS43131_LOAD_NARROW;
}

static inline int cs43131_prep_drop(struct cs43131_prep *p, const char *why, int err)
{
	if (!p->err || !CS43131_RULE(FIRST)) {
		p->why = why;
		p->err = err;
	}
	if (CS43131_RULE(DROP))
		p->valid = p->amp_on = 0;
	return p->answers;
}

static inline int cs43131_prep_ret(const struct cs43131_prep *p)
{
	if (p->shut || !CS43131_RULE(RET))
		return 0;
	return p->err;
}

static inline int cs43131_path_skip(int valid, unsigned int have, unsigned int want)
{
	return valid && have == want;
}

static inline const unsigned char *cs43131_order(int dsd)
{
	return dsd ? cs43131_dop_order : cs43131_pcm_order;
}

static inline unsigned int cs43131_set_pick(int valid, unsigned int changed, int muted, int dre_ok, int dirty_a,
					    int dirty_b)
{
	struct codec_set_in in = { valid, changed, 0, 0 };

	if (!muted)
		in.dirty |= 1u << CS43131_STEP_MUTE;
	if (!dre_ok)
		in.dirty |= 1u << CS43131_STEP_DRE;
	if (dirty_a)
		in.dirty |= 1u << CS43131_STEP_VOL_A;
	if (dirty_b)
		in.dirty |= 1u << CS43131_STEP_VOL_B;
	return codec_set_pick(cs43131_steps, CS43131_STEPS, &in);
}

static inline int cs43131_set_slots(int dsd, unsigned int set)
{
	return codec_set_slots(cs43131_steps, cs43131_order(dsd), CS43131_STEPS, CS43131_STEP_RATE, CS43131_SET_ALL,
			       set);
}

#endif
