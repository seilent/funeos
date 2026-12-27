/* SPDX-License-Identifier: GPL-2.0 */
#ifndef AIC_PERIOD_H
#define AIC_PERIOD_H

#ifdef __KERNEL__
#include <linux/math64.h>
#define AIC_DIV64(n, d)		div_u64(n, d)
#else
#define AIC_DIV64(n, d)		((n) / (d))
#endif

#define AIC_MIN_PERIOD_NS	1000000
#define AIC_MAX_PERIOD_NS	0xffffffffULL
#define AIC_LONG_PERIOD_NS	20000000

static inline unsigned long long aic_period_raw_ns(unsigned int period_frames, unsigned int rate,
						    unsigned int frame_bytes)
{
	return AIC_DIV64((unsigned long long)period_frames * 1000000000ULL, rate * frame_bytes);
}

static inline unsigned long long aic_period_interval_ns(unsigned int period_frames, unsigned int rate,
							 unsigned int frame_bytes)
{
	unsigned long long ns = aic_period_raw_ns(period_frames, rate, frame_bytes);

	if (ns > AIC_MAX_PERIOD_NS)
		return 0;
	return ns < AIC_MIN_PERIOD_NS ? AIC_MIN_PERIOD_NS : ns;
}

static inline unsigned long long aic_play_interval_ns(unsigned int period_frames, unsigned int rate,
						      unsigned int frame_bytes)
{
	unsigned long long ns = aic_period_interval_ns(period_frames, rate, frame_bytes);
	unsigned long long whole = aic_period_raw_ns(period_frames, rate, 1);

	if (!ns || whole < AIC_LONG_PERIOD_NS || ns >= whole / 4)
		return ns;
	return AIC_DIV64(whole, 4);
}

#endif
