/* SPDX-License-Identifier: GPL-2.0 */
#ifndef AIC_CODEC_OPS_H
#define AIC_CODEC_OPS_H

#include <linux/types.h>

struct aic_codec_ops {
	void (*clock_on)(void);
	void (*mute)(void);
	void (*unmute)(void);
	void (*wake)(void);
	void (*quiet)(void);
	bool (*linger_ok)(void);
};

void aic_codec_ops_set(const struct aic_codec_ops *ops);
void aic_mclk_hold(void);
int aic_mclk_park(bool trylock);
int aic_mclk_state(void);

#endif
