// SPDX-License-Identifier: GPL-2.0
#include <stdio.h>
#include "hbc3000_rates.h"

int main(void)
{
	static const unsigned int want[] = {32000, 44100, 48000, 64000, 88200, 96000,
					    176400, 192000, 352800, 384000, 705600, 768000};
	unsigned int got[HBC3000_PCM_RATES];
	int n = hbc3000_pcm_list(dsd_i2s_table_cs43198, sizeof(dsd_i2s_table_cs43198) / sizeof(dsd_i2s_table_cs43198[0]),
				 got, HBC3000_PCM_RATES);
	int i, failed = 0;

	if (n != (int)(sizeof(want) / sizeof(want[0]))) {
		printf("rates_test: FAIL %d rates, want %d\n", n, (int)(sizeof(want) / sizeof(want[0])));
		failed++;
	}
	for (i = 0; i < n && i < (int)(sizeof(want) / sizeof(want[0])); i++)
		if (got[i] != want[i]) {
			printf("rates_test: FAIL rate %d is %u, want %u\n", i, got[i], want[i]);
			failed++;
		}
	for (i = 0; i < n; i++)
		printf("rates_test: cs43198 %u\n", got[i]);
	printf("rates_test: min %u\n", n ? got[0] : 0);
	printf("rates_test: %d rates, %d failed\n", n, failed);
	return failed ? 1 : 0;
}
