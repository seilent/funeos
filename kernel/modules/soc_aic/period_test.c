#include <stdint.h>
#include <stdio.h>
#include "aic_period.h"

static int rows, failed;

static void row(uint32_t period, uint32_t rate, uint32_t fb)
{
	uint64_t exact = (uint64_t)period * 1000000000ull / ((uint64_t)rate * fb);
	uint64_t want = exact > UINT32_MAX ? 0 : exact < 1000000 ? 1000000 : exact;
	uint64_t got = aic_period_interval_ns(period, rate, fb);
	const char *today = exact < 1000000 || exact > UINT32_MAX ? "refused" : "same";

	rows++;
	if (got != want || aic_period_raw_ns(period, rate, fb) != exact) {
		failed++;
		printf("period_test: FAIL period %u rate %u bytes %u: %llu ns, want %llu ns (exact %llu, today %s)\n",
		       period, rate, fb, (unsigned long long)got, (unsigned long long)want, (unsigned long long)exact,
		       today);
		return;
	}
	printf("period_test: period %5u rate %6u bytes %u: exact %10llu ns, interval %10llu ns, today %s\n", period,
	       rate, fb, (unsigned long long)exact, (unsigned long long)got, today);
}

int main(void)
{
	static const uint32_t rates[] = {44100, 48000, 88200, 96000, 176400, 192000};
	static const uint32_t periods[] = {256, 384, 512, 1024, 4096};
	unsigned r, p, f;

	for (f = 4; f <= 8; f += 4)
		for (r = 0; r < sizeof(rates) / sizeof(rates[0]); r++)
			for (p = 0; p < sizeof(periods) / sizeof(periods[0]); p++)
				row(periods[p], rates[r], f);
	row(2097152, 8000, 2);
	row(2097152, 8000, 4);
	row(2097152, 8000, 8);
	row(262144, 8000, 8);
	if (aic_period_interval_ns(256, 44100, 8) != 1000000) {
		failed++;
		printf("period_test: FAIL 256 frames S24 stereo at 44.1 kHz is not clamped to 1 ms\n");
	}
	if (aic_period_interval_ns(512, 44100, 8) != 1451247) {
		failed++;
		printf("period_test: FAIL 512 frames S24 stereo at 44.1 kHz is not 1451247 ns\n");
	}
	rows += 2;
	printf("period_test: %d rows, %d failed\n", rows, failed);
	return failed ? 1 : 0;
}
