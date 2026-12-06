/* SPDX-License-Identifier: GPL-2.0 */
#ifndef CODEC_RULES_H
#define CODEC_RULES_H

#include <linux/types.h>

#define CODEC_REC_AGE		30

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

#endif
