/* SPDX-License-Identifier: GPL-2.0 */
#ifndef CODEC_RULES_H
#define CODEC_RULES_H

#include <linux/hrtimer.h>
#include <linux/sched.h>
#include <linux/types.h>

#define CODEC_REC_AGE		30
#define CODEC_XFER_US		833
#define CODEC_SLACK_US		50

struct codec_rec {
	int valid;
	s64 born;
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

#endif
