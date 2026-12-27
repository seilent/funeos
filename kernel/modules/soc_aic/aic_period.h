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
#define AIC_TICK_MARGIN_NS	100000
#define AIC_DMA_STEP		128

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

static inline unsigned long long aic_next_tick_ns(unsigned int left, unsigned int rate, unsigned int frame_bytes)
{
	unsigned long long ns = AIC_DIV64((left + AIC_DMA_STEP) * 1000000000ULL, rate * frame_bytes) + AIC_TICK_MARGIN_NS;

	return ns < AIC_MIN_PERIOD_NS ? AIC_MIN_PERIOD_NS : ns;
}

#endif
