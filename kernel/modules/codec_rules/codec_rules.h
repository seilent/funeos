/* SPDX-License-Identifier: GPL-2.0 */
#ifndef CODEC_RULES_H
#define CODEC_RULES_H

#ifdef __KERNEL__
#include <linux/hrtimer.h>
#include <linux/sched.h>
#include <linux/types.h>
#else
#include <stdint.h>
typedef int64_t s64;
#endif

#define CODEC_REC_AGE		30
#define CODEC_XFER_US		833
#define CODEC_SLACK_US		50

enum {
	CODEC_ON_SPEED = 1u << 0,
	CODEC_ON_FAM = 1u << 1,
	CODEC_ON_MODE = 1u << 2,
	CODEC_ON_DSD_RATE = 1u << 3,
};

struct codec_rec {
	int valid;
	s64 born;
};

struct codec_step {
	unsigned int on;
	unsigned int xfers;
	unsigned int adds;
	unsigned int drops;
};

struct codec_set_in {
	int valid;
	unsigned int changed;
	unsigned int dirty;
	unsigned int floor;
};

static inline int codec_rec_young(const struct codec_rec *r, s64 now, s64 cap)
{
	return r->valid && now - r->born <= cap;
}

static inline int codec_put_skip(const struct codec_rec *r, int same, s64 now, s64 cap)
{
	return same && codec_rec_young(r, now, cap);
}

static inline void codec_rec_wrote(struct codec_rec *r, int err, s64 now)
{
	r->valid = !err;
	if (!err)
		r->born = now;
}

#ifdef __KERNEL__
static inline void codec_wait_until(ktime_t at)
{
	ktime_t soft = ktime_sub_us(at, CODEC_SLACK_US);

	while (ktime_before(ktime_get(), at)) {
		set_current_state(TASK_UNINTERRUPTIBLE);
		schedule_hrtimeout_range(&soft, CODEC_SLACK_US * NSEC_PER_USEC, HRTIMER_MODE_ABS);
	}
}
#endif

static inline s64 codec_hold_us(int slots)
{
	return slots > 0 ? (s64)slots * CODEC_XFER_US : 0;
}

static inline unsigned int codec_changed(unsigned int speed, int fam, int dsd, unsigned int to_speed, int to_fam,
					 int to_dsd)
{
	unsigned int c = 0;

	if (speed != to_speed)
		c |= CODEC_ON_SPEED;
	if (fam != to_fam)
		c |= CODEC_ON_FAM;
	if (dsd != to_dsd)
		c |= CODEC_ON_MODE;
	else if (dsd && speed != to_speed)
		c |= CODEC_ON_DSD_RATE;
	return c;
}

static inline unsigned int codec_set_pick(const struct codec_step *t, unsigned int n, const struct codec_set_in *in)
{
	unsigned int i, m = 0;

	for (i = 0; i < n; i++)
		if (!in->valid || (t[i].on & in->changed) || ((in->dirty | in->floor) & (1u << i)))
			m |= 1u << i;
	for (i = 0; i < n; i++)
		if (m & (1u << i))
			m |= t[i].adds;
	for (i = 0; i < n; i++)
		if (m & (1u << i))
			m &= ~t[i].drops;
	return m;
}

static inline int codec_set_slots(const struct codec_step *t, const unsigned char *order, unsigned int n,
				  int from, unsigned int full, unsigned int m)
{
	unsigned int i;
	int k = 0, after = 0;

	for (i = 0; i < n; i++) {
		if (after && (full & ~m & (1u << order[i])))
			k += t[order[i]].xfers;
		if (order[i] == from)
			after = 1;
	}
	return k;
}

#endif
