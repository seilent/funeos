// SPDX-License-Identifier: GPL-2.0
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "cs43198_trim.h"

static int cases, failed, mutants, red;
static struct cs43198_rec rec;
static struct cs43198_trim_in in;
static unsigned int sets;
static const unsigned char *order = cs43198_trim_order;
static unsigned char swapped[CS43198_STEPS];
static unsigned char wrote[CS43198_STEPS];
static unsigned int nwrote, speed_wrote;
static int fail_at = -1, step_at, step_err;
static const int at[CS43198_STEPS] = {
	[CS43198_STEP_CLK] = 0, [CS43198_STEP_DEFAULT] = 0, [CS43198_STEP_POWER] = 1, [CS43198_STEP_TAIL] = 2,
	[CS43198_STEP_PAGE] = 3, [CS43198_STEP_DRE] = 4, [CS43198_STEP_PATH] = 5, [CS43198_STEP_SPEED] = 6,
};

static void expect(const char *name, int got, int want)
{
	if (want)
		cases++;
	else
		mutants++;
	if (got != want) {
		failed++;
		printf("trim_test: FAIL %s %s\n", want ? "case" : "mutant passes:", name);
		return;
	}
	if (!want)
		red++;
	printf("trim_test: %s %s\n", want ? "ok" : "mutant red", name);
}

static void base(unsigned int rate)
{
	memset(&in, 0, sizeof(in));
	in.on = 1;
	in.card_rail = 1;
	in.rail = 1;
	in.clocked = 1;
	in.pwr[0] = in.pwr[1] = CS43198_PWR_LIVE;
	in.vol[0] = in.vol[1] = CS43198_VOL_MUTE;
	in.fs = 0x31;
	in.filter = 0x02;
	in.dre = 1;
	in.rate = rate;
	in.now = 600000;
	in.cap = (s64)CS43198_TRIM_AGE * 60000;
}

static void cold(unsigned int rate)
{
	memset(&rec, 0, sizeof(rec));
	base(rate);
}

static void filled(unsigned int rate)
{
	cold(rate);
	cs43198_trim_fill(&rec, &in, 0, in.now);
}

static int pick(void)
{
	return cs43198_trim_pick(&rec, &in, &sets);
}

static int picks(int why, unsigned int want)
{
	int got = pick();

	if (got == why && sets == want)
		return 1;
	printf("trim_test: picked %s sets %#x, want %s sets %#x\n", cs43198_whys[got], sets, cs43198_whys[why], want);
	return 0;
}

static int step(int id, unsigned int rate)
{
	int err = id == fail_at ? -EIO : 0;

	if (nwrote < CS43198_STEPS)
		wrote[nwrote++] = id;
	if (id == CS43198_STEP_SPEED)
		speed_wrote = cs43198_pcm_speed(rate);
	cs43198_trim_write(&rec, err);
	return err;
}

static int load(void)
{
	int why = pick();

	nwrote = 0;
	speed_wrote = 99;
	step_at = -1;
	step_err = 0;
	if (why != CS43198_WHY_TRIM)
		return why;
	cs43198_trim_enter(&rec);
	why = cs43198_trim_load(&rec, &in, sets, order, step, &step_at, &step_err);
	cs43198_trim_leave(&rec);
	return why;
}

static int wrote_is(const unsigned char *want, unsigned int n)
{
	unsigned int i;

	if (nwrote != n)
		return 0;
	for (i = 0; i < n; i++)
		if (wrote[i] != want[i])
			return 0;
	return 1;
}

static int in_order(void)
{
	unsigned int i;

	for (i = 1; i < nwrote; i++)
		if (at[wrote[i]] <= at[wrote[i - 1]])
			return 0;
	return 1;
}

static int cold_start(void)
{
	cold(96000);
	return picks(CS43198_WHY_NOCACHE, 0);
}

static int dropped(void)
{
	filled(96000);
	cs43198_trim_drop(&rec);
	return picks(CS43198_WHY_NOCACHE, 0);
}

static int same_rate(void)
{
	filled(96000);
	return picks(CS43198_WHY_TRIM, 0);
}

static int in_family(void)
{
	filled(96000);
	in.rate = 48000;
	return picks(CS43198_WHY_TRIM, CS43198_SET_DRE | CS43198_SET_SPEED);
}

static int across(void)
{
	filled(96000);
	in.rate = 44100;
	return picks(CS43198_WHY_TRIM, CS43198_SET_CLK | CS43198_SET_DRE | CS43198_SET_SPEED);
}

static int turn_back(unsigned int rate, unsigned int want)
{
	filled(96000);
	in.rate = rate;
	if (!picks(CS43198_WHY_TRIM, want) || load() != CS43198_WHY_TRIM)
		return 0;
	if (!picks(CS43198_WHY_TRIM, 0))
		return 0;
	in.rate = 96000;
	return picks(CS43198_WHY_TRIM, want) && rec.speed == cs43198_pcm_speed(rate) && rec.fam == cs43198_fam(rate);
}

static int back_in_family(void)
{
	return turn_back(48000, CS43198_SET_DRE | CS43198_SET_SPEED);
}

static int back_across(void)
{
	return turn_back(44100, CS43198_SET_CLK | CS43198_SET_DRE | CS43198_SET_SPEED);
}

static int rate_order(void)
{
	static const unsigned char want[] = { CS43198_STEP_DRE, CS43198_STEP_SPEED };

	filled(96000);
	in.rate = 48000;
	return load() == CS43198_WHY_TRIM && wrote_is(want, sizeof(want)) && speed_wrote == 2;
}

static int family_order(void)
{
	static const unsigned char want[] = { CS43198_STEP_CLK, CS43198_STEP_DRE, CS43198_STEP_SPEED };

	filled(96000);
	in.rate = 44100;
	return load() == CS43198_WHY_TRIM && wrote_is(want, sizeof(want)) && speed_wrote == 1;
}

static int full_order(void)
{
	static const unsigned char want[] = { CS43198_STEP_DEFAULT, CS43198_STEP_POWER, CS43198_STEP_TAIL,
					      CS43198_STEP_PAGE, CS43198_STEP_DRE, CS43198_STEP_PATH,
					      CS43198_STEP_SPEED };

	filled(96000);
	in.floor = 0x1f;
	return load() == CS43198_WHY_TRIM && wrote_is(want, sizeof(want)) && speed_wrote == 4;
}

static int order_sweep(void)
{
	static const unsigned int rates[] = { 96000, 48000, 44100 };
	unsigned int f, i;

	for (f = 0; f < 32; f++)
		for (i = 0; i < sizeof(rates) / sizeof(rates[0]); i++) {
			filled(96000);
			in.floor = f;
			in.rate = rates[i];
			if (load() != CS43198_WHY_TRIM || !in_order())
				return 0;
			if ((sets & CS43198_SET_SPEED) && speed_wrote != cs43198_pcm_speed(rates[i]))
				return 0;
		}
	return 1;
}

static int fall_through(void)
{
	static const unsigned char want[] = { CS43198_STEP_DRE };
	int why;

	filled(96000);
	in.rate = 48000;
	fail_at = CS43198_STEP_DRE;
	why = load();
	fail_at = -1;
	return why == CS43198_WHY_WRITE && step_at == CS43198_STEP_DRE && step_err == -EIO &&
	       !strcmp(cs43198_step_names[step_at], "dre") && wrote_is(want, sizeof(want)) && !cs43198_prep_full(why) &&
	       cs43198_prep_end(&rec, &in, why, step_err, in.now) == -EIO && !rec.valid;
}

static int write_then_full(void)
{
	filled(96000);
	in.rate = 48000;
	fail_at = CS43198_STEP_DRE;
	load();
	fail_at = -1;
	return picks(CS43198_WHY_NOCACHE, 0) && cs43198_prep_full(CS43198_WHY_NOCACHE);
}

static int with_swap(int a, int b, int (*fn)(void))
{
	unsigned int i;
	int ok;

	for (i = 0; i < CS43198_STEPS; i++)
		swapped[i] = cs43198_trim_order[i] == a ? b : cs43198_trim_order[i] == b ? a : cs43198_trim_order[i];
	order = swapped;
	ok = fn();
	order = cs43198_trim_order;
	return ok;
}

static int swap_dre_speed(void)
{
	return with_swap(CS43198_STEP_DRE, CS43198_STEP_SPEED, rate_order);
}

static int swap_clk_dre(void)
{
	return with_swap(CS43198_STEP_CLK, CS43198_STEP_DRE, family_order);
}

static int swap_path_speed(void)
{
	return with_swap(CS43198_STEP_PATH, CS43198_STEP_SPEED, full_order);
}

static int floor_bit(unsigned int bit, unsigned int want)
{
	filled(96000);
	in.floor = bit;
	return picks(CS43198_WHY_TRIM, want);
}

static int floor0(void)
{
	return floor_bit(0x01, CS43198_SET_CLK | CS43198_SET_SPEED);
}

static int floor1(void)
{
	return floor_bit(0x02, CS43198_SET_POWER);
}

static int floor2(void)
{
	return floor_bit(0x04, CS43198_SET_DRE | CS43198_SET_PATH);
}

static int floor3(void)
{
	return floor_bit(0x08, CS43198_SET_DEFAULT | CS43198_SET_TAIL | CS43198_SET_SPEED);
}

static int floor4(void)
{
	return floor_bit(0x10, CS43198_SET_PAGE);
}

static int floor_all(void)
{
	return floor_bit(0x1f, CS43198_SET_DEFAULT | CS43198_SET_POWER | CS43198_SET_TAIL | CS43198_SET_PAGE |
				       CS43198_SET_DRE | CS43198_SET_PATH | CS43198_SET_SPEED);
}

static int speeds(void)
{
	static const unsigned int rate[] = { 32000, 44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000, 64000,
					     705600, 768000 };
	static const unsigned int want[] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 1, 1, 1 };
	unsigned int i;

	for (i = 0; i < sizeof(rate) / sizeof(rate[0]); i++)
		if (cs43198_pcm_speed(rate[i]) != want[i])
			return 0;
	return 1;
}

static int floor_sweep(void)
{
	static const unsigned int rates[] = { 96000, 48000, 44100 };
	unsigned int f, i;

	for (f = 0; f < 32; f++)
		for (i = 0; i < sizeof(rates) / sizeof(rates[0]); i++) {
			filled(96000);
			in.floor = f;
			in.rate = rates[i];
			if (pick() != CS43198_WHY_TRIM)
				return 0;
			if ((sets & (CS43198_SET_CLK | CS43198_SET_DEFAULT)) && !(sets & CS43198_SET_SPEED))
				return 0;
			if ((sets & CS43198_SET_CLK) && (sets & CS43198_SET_DEFAULT))
				return 0;
		}
	return 1;
}

static int put(int *field, int v, int err)
{
	if (cs43198_trim_enter(&rec))
		return 0;
	if (cs43198_trim_skip(&rec, 1, *field == v, in.now, in.cap))
		return 0;
	cs43198_trim_write(&rec, err);
	cs43198_trim_put(field, v, err);
	cs43198_trim_leave(&rec);
	return rec.keep == 0;
}

static int put_filter(int err)
{
	filled(96000);
	if (!put(&rec.filter, 0x42, err))
		return 0;
	in.filter = 0x42;
	if (err)
		return !rec.valid && picks(CS43198_WHY_NOCACHE, 0);
	return rec.valid && rec.filter == 0x42 && picks(CS43198_WHY_TRIM, 0);
}

static int put_filter_ok(void)
{
	return put_filter(0);
}

static int put_filter_fail(void)
{
	return put_filter(-EIO);
}

static int put_dre(int err)
{
	filled(96000);
	if (!put(&rec.dre, 0, err))
		return 0;
	in.dre = 0;
	if (err)
		return !rec.valid && picks(CS43198_WHY_NOCACHE, 0);
	return rec.valid && rec.dre == 0 && picks(CS43198_WHY_TRIM, 0);
}

static int put_dre_ok(void)
{
	return put_dre(0);
}

static int put_dre_fail(void)
{
	return put_dre(-EIO);
}

static int other_filter(void)
{
	filled(96000);
	in.filter = 0x42;
	return picks(CS43198_WHY_NOCACHE, 0);
}

static int other_dre(void)
{
	filled(96000);
	in.dre = 0;
	return picks(CS43198_WHY_NOCACHE, 0);
}

static int pin(void)
{
	filled(96000);
	in.gpio = 1;
	return picks(CS43198_WHY_GPIO, 0);
}

static int pin_fill(void)
{
	cold(96000);
	in.gpio = 1;
	cs43198_trim_fill(&rec, &in, 0, in.now);
	return !rec.valid;
}

static int dop(void)
{
	filled(96000);
	in.dsd = 1;
	if (!picks(CS43198_WHY_DSD, 0))
		return 0;
	cs43198_trim_start(&rec);
	cs43198_trim_fill(&rec, &in, 0, in.now);
	in.dsd = 0;
	return !rec.valid && picks(CS43198_WHY_NOCACHE, 0);
}

static int power_reads(void)
{
	int i;

	for (i = 0; i < 2; i++) {
		filled(96000);
		in.err[i] = -EIO;
		if (!picks(CS43198_WHY_POWER, 0))
			return 0;
	}
	return 1;
}

static int power_values(void)
{
	static const u8 bad[] = { 0xfe, 0xbe, 0xce, 0xaf };
	unsigned int i, c;

	for (c = 0; c < 2; c++)
		for (i = 0; i < sizeof(bad); i++) {
			filled(96000);
			in.pwr[c] = bad[i];
			if (!picks(CS43198_WHY_POWER, 0))
				return 0;
		}
	return 1;
}

static int fs_change(void)
{
	filled(96000);
	in.fs = 0x10;
	return picks(CS43198_WHY_FS, 0);
}

static int levels(void)
{
	int i;

	for (i = 0; i < 2; i++) {
		filled(96000);
		in.vol[i] = 0x80;
		if (!picks(CS43198_WHY_LEVEL, 0))
			return 0;
	}
	return 1;
}

static int aged(void)
{
	filled(96000);
	in.now += in.cap;
	if (!picks(CS43198_WHY_TRIM, 0))
		return 0;
	in.now++;
	return picks(CS43198_WHY_AGE, 0);
}

static void old_change(s64 gap)
{
	filled(96000);
	in.now += in.cap + 1;
	cs43198_trim_stop(&rec, 1, in.now - gap);
}

static int aged_change(void)
{
	old_change(5);
	if (!picks(CS43198_WHY_TRIM, 0))
		return 0;
	in.rate = 48000;
	return picks(CS43198_WHY_TRIM, CS43198_SET_DRE | CS43198_SET_SPEED);
}

static int aged_open(void)
{
	old_change(5);
	cs43198_trim_open(&rec);
	return picks(CS43198_WHY_AGE, 0);
}

static int opened_once(void)
{
	filled(96000);
	cs43198_trim_open(&rec);
	if (cs43198_prep_end(&rec, &in, pick(), 0, in.now))
		return 0;
	in.now += in.cap + 1;
	cs43198_trim_stop(&rec, 1, in.now - 5);
	return picks(CS43198_WHY_TRIM, 0);
}

static int aged_gap(void)
{
	old_change(CS43198_CHANGE_MS);
	if (!picks(CS43198_WHY_TRIM, 0))
		return 0;
	in.now++;
	return picks(CS43198_WHY_AGE, 0);
}

static int stopped_twice(void)
{
	old_change(CS43198_CHANGE_MS + 1);
	cs43198_trim_stop(&rec, 0, in.now - 5);
	return picks(CS43198_WHY_AGE, 0);
}

static int put_aged(void)
{
	filled(96000);
	return cs43198_trim_skip(&rec, 1, 1, in.now + in.cap, in.cap) &&
	       !cs43198_trim_skip(&rec, 1, 1, in.now + in.cap + 1, in.cap);
}

static int put_dropped(void)
{
	filled(96000);
	cs43198_trim_drop(&rec);
	return !cs43198_trim_skip(&rec, 1, 1, in.now, in.cap);
}

static int put_off(void)
{
	filled(96000);
	return !cs43198_trim_skip(&rec, 0, 1, in.now, in.cap);
}

static int put_new(void)
{
	filled(96000);
	return !cs43198_trim_skip(&rec, 1, 0, in.now, in.cap);
}

static int put_same(void)
{
	filled(96000);
	return cs43198_trim_skip(&rec, 1, 1, in.now, in.cap);
}

static int unclocked(void)
{
	cold(96000);
	in.clocked = 0;
	cs43198_trim_fill(&rec, &in, 0, in.now);
	return !rec.valid && picks(CS43198_WHY_NOCACHE, 0);
}

static int held_stopped(void)
{
	filled(96000);
	in.pwr[0] = in.pwr[1] = 0xfe;
	in.clocked = 0;
	if (!picks(CS43198_WHY_POWER, 0))
		return 0;
	cs43198_trim_start(&rec);
	cs43198_trim_fill(&rec, &in, 0, in.now);
	return !rec.valid;
}

static int fill_failed(void)
{
	filled(96000);
	in.fs = 0x30;
	if (!picks(CS43198_WHY_FS, 0))
		return 0;
	cs43198_trim_start(&rec);
	return cs43198_prep_end(&rec, &in, CS43198_WHY_FS, -EIO, in.now) == -EIO && !rec.valid &&
	       picks(CS43198_WHY_NOCACHE, 0);
}

static int full_ok(void)
{
	cold(96000);
	if (!picks(CS43198_WHY_NOCACHE, 0))
		return 0;
	cs43198_trim_start(&rec);
	return cs43198_prep_end(&rec, &in, CS43198_WHY_NOCACHE, 0, in.now) == 0 && rec.valid &&
	       picks(CS43198_WHY_TRIM, 0);
}

static int clocks_stopped(void)
{
	base(96000);
	in.clocked = 0;
	if (cs43198_clocks_ok(&in, 1, 0) || cs43198_clocks_ok(&in, 0, 1) || !cs43198_clocks_ok(&in, 0, 0))
		return 0;
	in.clocked = 1;
	return cs43198_clocks_ok(&in, 1, 0) && cs43198_clocks_ok(&in, 0, 1);
}

static int fill_norail(void)
{
	cold(96000);
	in.card_rail = 0;
	cs43198_trim_fill(&rec, &in, 0, in.now);
	if (rec.valid)
		return 0;
	cold(96000);
	in.rail = 0;
	cs43198_trim_fill(&rec, &in, 0, in.now);
	return !rec.valid;
}

static int fill_fields(void)
{
	filled(44100);
	return rec.valid && rec.speed == 1 && rec.fam == 2 && rec.filter == 0x02 && rec.fs == 0x31 && rec.dre == 1 &&
	       rec.born == in.now;
}

static int rail_edge(void)
{
	filled(96000);
	return cs43198_trim_drop(&rec) == 1 && !rec.valid && cs43198_trim_drop(&rec) == 0;
}

static int raw_write(void)
{
	filled(96000);
	return (cs43198_trim_drop(&rec) + cs43198_trim_write(&rec, 0)) == 1 && !rec.valid &&
	       picks(CS43198_WHY_NOCACHE, 0);
}

static int failed_write(void)
{
	filled(96000);
	rec.keep = 1;
	if (cs43198_trim_write(&rec, 0) || !rec.valid)
		return 0;
	return cs43198_trim_write(&rec, -EIO) == 1 && !rec.valid;
}

static int keep0_write(void)
{
	filled(96000);
	return cs43198_trim_write(&rec, 0) == 1 && !rec.valid && picks(CS43198_WHY_NOCACHE, 0);
}

static int load_start(void)
{
	filled(96000);
	rec.keep = 1;
	cs43198_trim_start(&rec);
	return !rec.valid && cs43198_trim_write(&rec, 0) == 0 && cs43198_trim_drop(&rec) == 0;
}

static int leak(void)
{
	filled(96000);
	rec.keep = 2;
	return cs43198_trim_enter(&rec) == 1 && rec.keep == 1 && !rec.valid && picks(CS43198_WHY_NOCACHE, 0);
}

static int no_leak(void)
{
	filled(96000);
	if (cs43198_trim_enter(&rec) || rec.keep != 1 || !rec.valid)
		return 0;
	cs43198_trim_leave(&rec);
	return rec.keep == 0 && rec.valid;
}

static int off(void)
{
	filled(96000);
	in.on = 0;
	return picks(CS43198_WHY_OFF, 0);
}

static int off_fills(void)
{
	cold(96000);
	in.on = 0;
	if (!picks(CS43198_WHY_OFF, 0))
		return 0;
	cs43198_trim_start(&rec);
	cs43198_trim_fill(&rec, &in, 0, in.now);
	in.on = 1;
	return picks(CS43198_WHY_TRIM, 0);
}

static int down_norail(void)
{
	return !cs43198_bracket(1, 0, 1, 0);
}

static int down_unloaded(void)
{
	return !cs43198_bracket(1, 1, 0, 0);
}

static int down_clocked(void)
{
	return !cs43198_bracket(1, 1, 1, 1);
}

static int down_unclocked(void)
{
	return cs43198_bracket(1, 1, 1, 0);
}

static int down_suspend(void)
{
	return !cs43198_bracket(0, 1, 1, 0);
}

static unsigned int pair_reg[8], unsent;
static int pair_err[8], npair, nsent, dirty;
static s64 pair_start[8], clock_us, pair_wall, side_end;
static u8 shadow;

static void fakes(void)
{
	memset(pair_reg, 0, sizeof(pair_reg));
	memset(pair_err, 0, sizeof(pair_err));
	memset(pair_start, 0, sizeof(pair_start));
	unsent = 0;
	npair = nsent = 0;
	pair_wall = 940;
	side_end = -1;
}

static int fake_pair(void *p, unsigned int reg, s64 at, int *sent)
{
	int i = npair++, err = -ENODEV;

	(void)p;
	if (i < 8)
		pair_reg[i] = reg;
	if (i < 8 && !(unsent & 1u << i)) {
		*sent = 1;
		nsent++;
		if (clock_us < at)
			clock_us = at;
		pair_start[i] = clock_us;
		clock_us += pair_wall;
		err = pair_err[i];
	}
	cs43198_trim_write(&rec, err);
	return err;
}

static s64 fake_now(void *p)
{
	(void)p;
	return clock_us;
}

static int side(int pcm_at, int dsd_at)
{
	clock_us = 0;
	return cs43198_side_write(NULL, fake_pair, fake_now, pcm_at, dsd_at, &side_end);
}

static int fake_side(void *p, u8 v)
{
	(void)p;
	(void)v;
	return side(CS43198_PCM_AT_US, CS43198_DSD_AT_US);
}

static int pair_msg(void)
{
	static const u8 pcm[] = { 0x09, 0x00, 0x01, 0x01, 0x27, 0x27 };
	static const u8 dsd[] = { 0x07, 0x00, 0x00, 0x01, 0x84, 0x84 };
	static const u8 one[] = { 0x09, 0x00, 0x03, 0x00, 0xa0 };
	u8 buf[8];

	return cs43198_msg(buf, 0x090001, 0x27, 2) == 6 && !memcmp(buf, pcm, sizeof(pcm)) &&
	       cs43198_msg(buf, 0x070000, 0x84, 2) == 6 && !memcmp(buf, dsd, sizeof(dsd)) &&
	       cs43198_msg(buf, 0x090003, 0xa0, 1) == 5 && !memcmp(buf, one, sizeof(one));
}

static int side_pairs(void)
{
	fakes();
	return !side(370, 370) && npair == 2 && nsent == 2 && pair_reg[0] == 0x090001 && pair_reg[1] == 0x070000;
}

static int side_fail(void)
{
	filled(96000);
	rec.keep = 1;
	fakes();
	pair_err[0] = -EIO;
	if (side(370, 370) != -EIO || nsent != 2 || pair_reg[1] != 0x070000 || rec.valid)
		return 0;
	fakes();
	pair_err[0] = -EIO;
	pair_err[1] = -ENXIO;
	return side(370, 370) == -EIO && nsent == 2;
}

static int slots_at(s64 pcm, s64 dsd, s64 end)
{
	return npair == 2 && nsent == 2 && pair_start[0] == pcm && pair_start[1] == dsd && side_end == end;
}

static int slots_both(void)
{
	fakes();
	return !side(370, 370) && slots_at(370, 2036, 3332);
}

static int slots_apart(void)
{
	fakes();
	if (side(0, 700) || !slots_at(0, 2366, 3332))
		return 0;
	fakes();
	return !side(700, 0) && slots_at(700, 1666, 3332);
}

static int slots_clamp(void)
{
	fakes();
	if (side(800, 701) || !slots_at(700, 2366, 3332))
		return 0;
	fakes();
	return !side(-5, -1) && slots_at(0, 1666, 3332);
}

static int slots_unsent(void)
{
	fakes();
	unsent = 1;
	return side(370, 370) == -ENODEV && npair == 2 && nsent == 1 && pair_reg[1] == 0x070000 &&
	       pair_start[1] == 370 && side_end == 1666;
}

static int slots_none(void)
{
	fakes();
	unsent = 3;
	return side(370, 370) == -ENODEV && npair == 2 && nsent == 0 && side_end == 0 && clock_us == 0;
}

static int slots_late(void)
{
	fakes();
	pair_wall = 2000;
	return !side(370, 370) && slots_at(370, 2370, 3332);
}

static int vol_new(void)
{
	fakes();
	shadow = 0xff;
	dirty = 0;
	cs43198_vol_put(&shadow, &dirty, 0x27, fake_side, NULL);
	if (nsent != 2 || shadow != 0x27 || dirty)
		return 0;
	cs43198_vol_put(&shadow, &dirty, 0x27, fake_side, NULL);
	return nsent == 2;
}

static int vol_retry(void)
{
	fakes();
	shadow = 0xff;
	dirty = 0;
	pair_err[0] = -EIO;
	cs43198_vol_put(&shadow, &dirty, 0x27, fake_side, NULL);
	if (nsent != 2 || shadow != 0x27 || !dirty)
		return 0;
	cs43198_vol_put(&shadow, &dirty, 0x27, fake_side, NULL);
	if (nsent != 4 || pair_reg[2] != 0x090001 || pair_reg[3] != 0x070000 || dirty)
		return 0;
	cs43198_vol_put(&shadow, &dirty, 0x27, fake_side, NULL);
	return nsent == 4;
}

static const struct {
	const char *name;
	int (*fn)(void);
} all[] = {
	{ "a cold start is full nocache", cold_start },
	{ "a dropped record is full nocache", dropped },
	{ "the same rate is trimmed with no set", same_rate },
	{ "a rate change in a family picks the DRE and 0x01000B sets", in_family },
	{ "a family change picks the 0x010006, DRE and 0x01000B sets", across },
	{ "a trimmed rate change records its rate: the same rate again picks no set, the turn back the DRE and 0x01000B sets", back_in_family },
	{ "a trimmed family change records its family: the same rate again picks no set, the turn back the 0x010006, DRE and 0x01000B sets", back_across },
	{ "the speed table: 32, 44.1, 48, 88.2, 96, 176.4, 192, 352.8 and 384 kHz give 0 to 8, 64, 705.6 and 768 kHz give 1", speeds },
	{ "trim_floor bit 0 adds the 0x010006 and 0x01000B sets", floor0 },
	{ "trim_floor bit 1 adds the 0x020000 set", floor1 },
	{ "trim_floor bit 2 adds the DRE set and the 0x090004 and 0x070004 set", floor2 },
	{ "trim_floor bit 3 adds the default array, tail and 0x01000B sets", floor3 },
	{ "trim_floor bit 4 adds the 0x18 page set", floor4 },
	{ "trim_floor 0x1f picks the array, 0x020000, tail, 0x18 page, DRE, 0x090004 and 0x070004, and 0x01000B sets, no lone 0x010006", floor_all },
	{ "every mask at every rate turn holds the 0x01000B set with 0x010006 or the array, and never both of those", floor_sweep },
	{ "a rate change in a family writes DRE, then 0x01000B at 48 kHz's speed", rate_order },
	{ "a family change writes 0x010006, then DRE, then 0x01000B at 44.1 kHz's speed", family_order },
	{ "trim_floor 0x1f writes the full load's order, 0x01000B last at 96 kHz's speed", full_order },
	{ "every mask at every rate turn writes in the full load's order, 0x01000B last at the stream's speed", order_sweep },
	{ "a failed write in the trimmed load fails the prepare: why write, the step's error and name handed back, nothing after it, no full load, the record dropped", fall_through },
	{ "the prepare after a failed trimmed write picks a full load (nocache)", write_then_full },
	{ "a filter put that writes keeps the record with the new value", put_filter_ok },
	{ "a filter put that fails drops the record", put_filter_fail },
	{ "a DRE put that writes keeps the record with the new value", put_dre_ok },
	{ "a DRE put that fails drops the record", put_dre_fail },
	{ "a record whose filter disagrees is full nocache", other_filter },
	{ "a record whose DRE disagrees is full nocache", other_dre },
	{ "a valid pin is full gpio", pin },
	{ "a load with a valid pin fills nothing", pin_fill },
	{ "DoP is full dsd and the PCM prepare after it full nocache", dop },
	{ "a 0x020000 read error on either chip is full power", power_reads },
	{ "0x020000 at 0xfe, 0xbe, 0xce or 0xaf on either chip is full power", power_values },
	{ "a full scale change is full fs", fs_change },
	{ "a side not muted is full level", levels },
	{ "a record older than the cap is full age, at the cap trimmed", aged },
	{ "a song change on an aged record trims, at another rate with its sets", aged_change },
	{ "an open on an aged record is full age", aged_open },
	{ "the change after an open's prepare trims on an aged record", opened_once },
	{ "clocks stopped over 2 s on an aged record are full age, at 2 s trimmed", aged_gap },
	{ "a second stop of stopped clocks keeps the first one's time", stopped_twice },
	{ "a put on an aged record writes", put_aged },
	{ "a put on a dropped record writes", put_dropped },
	{ "a put with the trim off writes", put_off },
	{ "a put of a new value writes", put_new },
	{ "a put of the recorded value on a valid record writes nothing", put_same },
	{ "a complete load with the clocks stopped fills nothing", unclocked },
	{ "a held load with the clocks stopped fills nothing", held_stopped },
	{ "a held load or a full scale change with the clocks stopped fails; with the clocks running both pass", clocks_stopped },
	{ "a failed full load returns its error, the record stays invalid, and the next pick is a full load", fill_failed },
	{ "a full load that succeeds returns 0 and fills the record", full_ok },
	{ "a load with no card rail or the rail down fills nothing", fill_norail },
	{ "a complete clocked PCM load records its speed, family, filter, fs, DRE and time", fill_fields },
	{ "a rail edge drops a valid record and counts it once", rail_edge },
	{ "a raw write drops the record", raw_write },
	{ "a failed write drops the record, a good one at a raised keep keeps it", failed_write },
	{ "a write at keep 0 drops the record", keep0_write },
	{ "a full load's own start drop is not counted", load_start },
	{ "a raised keep found on taking the mutex is reset, counted and drops the record", leak },
	{ "keep raised and lowered with no leak keeps the record", no_leak },
	{ "the flag off is full off", off },
	{ "a full off load fills, so a 0 to 1 flip trims at once", off_fills },
	{ "at shutdown with the rail down nothing is bracketed", down_norail },
	{ "at shutdown with the chips not loaded nothing is bracketed", down_unloaded },
	{ "at shutdown with the clocks running nothing is bracketed", down_clocked },
	{ "at shutdown a loaded chip on the rail with the clocks stopped is bracketed", down_unclocked },
	{ "at suspend nothing is bracketed", down_suspend },
	{ "a pair message is 6 bytes from the B register, control 0x01 (INCR) and the value twice; a single register message keeps 5 bytes and control 0", pair_msg },
	{ "a side write sends the PCM pair from 0x090001, then the DSD pair from 0x070000", side_pairs },
	{ "a failed PCM message: the DSD message still goes, the PCM error returns, the record drops", side_fail },
	{ "slots: the PCM message at its placement, the DSD message at 2 x 833 us plus its placement, the return at 4 x 833 us", slots_both },
	{ "slots: the placements apart, 0 and 700 us, 700 and 0 us", slots_apart },
	{ "slots: a placement over 700 us goes at 700, one under 0 at 0", slots_clamp },
	{ "slots: with the PCM message not sent the DSD message takes the first slot pair, the return at 2 x 833 us", slots_unsent },
	{ "slots: with neither message sent nothing waits", slots_none },
	{ "slots: a message past its point waits for nothing, the return stays at 4 x 833 us", slots_late },
	{ "a volume put of a new value writes two messages, of the shadow's value on a clean side none", vol_new },
	{ "a failed volume put marks the side dirty, the next put of the same value writes both pairs and a good one clears it", vol_retry },
};

static const struct {
	int rule;
	const char *name;
	int (*fn)(void);
} muts[] = {
	{ CS43198_R_OFF, "no flag check: the flag off trims", off },
	{ CS43198_R_GPIO, "no pin check: a valid pin trims", pin },
	{ CS43198_R_VALID, "no valid check: a dropped record trims", dropped },
	{ CS43198_R_VALID, "no valid check: a put on a dropped record writes nothing", put_dropped },
	{ CS43198_R_FILTER, "no filter check: a disagreeing filter trims", other_filter },
	{ CS43198_R_DRE, "no DRE check: a disagreeing DRE trims", other_dre },
	{ CS43198_R_DSD, "no dsd check: DoP trims", dop },
	{ CS43198_R_READ, "no read check: a read error trims", power_reads },
	{ CS43198_R_POWER, "no power check: a reset chip trims", power_values },
	{ CS43198_R_FS, "no fs check: a full scale change trims", fs_change },
	{ CS43198_R_LEVEL, "no level check: a playing volume trims", levels },
	{ CS43198_R_AGE, "no age check: an aged record trims", aged },
	{ CS43198_R_AGE, "no age check: a put on an aged record writes nothing", put_aged },
	{ CS43198_R_CHANGE, "no rule for a change: a song change on an aged record is full age", aged_change },
	{ CS43198_R_OPENED, "no open check: an open on an aged record trims", aged_open },
	{ CS43198_R_SEEN, "an open never taken off: the change after it is full age", opened_once },
	{ CS43198_R_GAP, "no gap check: clocks stopped for long on an aged record trim", aged_gap },
	{ CS43198_R_HELD, "a second stop takes the time: clocks stopped for long trim", stopped_twice },
	{ CS43198_R_FAM, "no family check: a family change drops the 0x010006 set", across },
	{ CS43198_R_RATE, "no rate check: a rate change picks no set", in_family },
	{ CS43198_R_SPEED, "no 0x01000B set with the array: trim_floor bit 3 picks the arrays alone", floor3 },
	{ CS43198_R_STRIP, "no 0x010006 strip under the array: trim_floor 0x1f picks 0x010006 alone too", floor_all },
	{ CS43198_R_STEP, "no stop at a failed step: the trimmed load goes on and trims", fall_through },
	{ CS43198_R_NONE, "0x01000B and DRE swapped in the table: a rate change writes 0x01000B first", swap_dre_speed },
	{ CS43198_R_NONE, "0x010006 and DRE swapped in the table: a family change writes DRE first", swap_clk_dre },
	{ CS43198_R_NONE, "0x01000B and the 0x090004 and 0x070004 step swapped: trim_floor 0x1f ends on the path writes", swap_path_speed },
	{ CS43198_R_DONE, "no record of a trimmed rate change: the same rate again picks the DRE and 0x01000B sets", back_in_family },
	{ CS43198_R_DONE, "no record of a trimmed family change: the same rate again picks the family sets", back_across },
	{ CS43198_R_RET, "no write check: a failed load fills", fill_failed },
	{ CS43198_R_CLOCKED, "no clock check: a load with the clocks stopped fills", unclocked },
	{ CS43198_R_CLOCKED, "no clock check: a held load with the clocks stopped fills", held_stopped },
	{ CS43198_R_RAIL, "no rail check: a load with no card rail fills", fill_norail },
	{ CS43198_R_PIN, "no pin check at the fill: a load with a valid pin fills", pin_fill },
	{ CS43198_R_PCM, "no PCM check at the fill: the DoP load fills", dop },
	{ CS43198_R_KEEP, "no keep check: a write at keep 0 keeps the record", keep0_write },
	{ CS43198_R_FAIL, "no failure check: a failed write keeps the record", failed_write },
	{ CS43198_R_LEAK, "no leak reset: a raised keep stays and the record kept", leak },
	{ CS43198_R_PUTOFF, "no flag check in a put: a put with the trim off writes nothing", put_off },
	{ CS43198_R_SAME, "no value check in a put: a new value writes nothing", put_new },
	{ CS43198_R_PUT, "no record update in a put: a filter put leaves the record behind", put_filter_ok },
	{ CS43198_R_PUT, "no record update in a put: a DRE put leaves the record behind", put_dre_ok },
	{ CS43198_R_BRACKET, "no bracket: a chip up with the clocks stopped drops live", down_unclocked },
	{ CS43198_R_RUNNING, "no clock check: the clocks running are bracketed again", down_clocked },
	{ CS43198_R_HPRAIL, "no rail check: a chip with the rail down is bracketed", down_norail },
	{ CS43198_R_INCR, "no INCR: a pair message carries control byte 0", pair_msg },
	{ CS43198_R_BYTES, "three data bytes: a pair message writes the register after the pair", pair_msg },
	{ CS43198_R_PAIR, "no DSD pair: a side write sends the PCM pair alone", side_pairs },
	{ CS43198_R_ORDER, "order swapped: a side write sends the DSD pair first", side_pairs },
	{ CS43198_R_TRY, "stop at the first failure: a failed PCM message holds the DSD message back", side_fail },
	{ CS43198_R_FIRST, "the last error: a side write returns the DSD message's error", side_fail },
	{ CS43198_R_WAIT, "no waits: the messages go at once and the side write returns at once", slots_both },
	{ CS43198_R_BASE, "counted from the message's end: the DSD message and the return come late", slots_both },
	{ CS43198_R_BASE, "counted from the message's end: a late PCM message pushes the DSD message back", slots_late },
	{ CS43198_R_UNSENT, "a message not sent keeps its slots: the DSD message waits for the second slot pair", slots_unsent },
	{ CS43198_R_UNSENT, "a message not sent keeps its slots: with neither sent the side write waits", slots_none },
	{ CS43198_R_PLACE, "one placement: the DSD message takes the PCM placement", slots_apart },
	{ CS43198_R_CLAMP, "no clamp: a placement over 700 us ends past its slot pair", slots_clamp },
	{ CS43198_R_NEW, "no value check in a volume put: a new value writes nothing", vol_new },
	{ CS43198_R_DIRTY, "no dirty mark: the retry of a failed volume put writes nothing", vol_retry },
	{ CS43198_R_CLEAN, "no clear: a same value volume put after a good retry writes again", vol_retry },
	{ CS43198_R_FALL, "a full load after a failed trimmed write: the prepare loads in full", fall_through },
	{ CS43198_R_RET0, "0 after a failed load: a failed full load returns 0", fill_failed },
	{ CS43198_R_START, "the start keeps the record: the old record survives a failed full load", fill_failed },
	{ CS43198_R_CLK, "no clock check: a held load with the clocks stopped passes", clocks_stopped },
};

int main(void)
{
	unsigned int i;

	for (i = 0; i < sizeof(all) / sizeof(all[0]); i++)
		expect(all[i].name, all[i].fn(), 1);
	for (i = 0; i < sizeof(muts) / sizeof(muts[0]); i++) {
		cs43198_mut = muts[i].rule;
		expect(muts[i].name, muts[i].fn(), 0);
		cs43198_mut = CS43198_R_NONE;
	}
	printf("trim_test: %d cases, %d of %d mutants red, %d failed\n", cases, red, mutants, failed);
	return failed ? 1 : 0;
}
