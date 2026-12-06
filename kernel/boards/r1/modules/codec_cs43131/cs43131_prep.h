#ifndef CS43131_PREP_H
#define CS43131_PREP_H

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

#endif
