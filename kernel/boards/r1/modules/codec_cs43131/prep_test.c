#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "cs43131_prep.h"

static int cases, failed, mutants, red;
static struct cs43131_prep p;

static void expect(const char *name, int got, int want)
{
	if (want)
		cases++;
	else
		mutants++;
	if (got != want) {
		failed++;
		printf("prep_test: FAIL %s %s\n", want ? "case" : "mutant passes:", name);
		return;
	}
	if (!want)
		red++;
	printf("prep_test: %s %s\n", want ? "ok" : "mutant red", name);
}

static void live(void)
{
	memset(&p, 0, sizeof(p));
	p.warm = 1;
	p.valid = 1;
	p.same = 1;
	p.amp_on = 1;
	p.fs_ok = 1;
	p.answers = 1;
}

static const struct {
	int warm, valid, same, amp_on, load;
} loads[] = {
	{ 0, 0, 0, 0, CS43131_LOAD_FRESH },
	{ 0, 1, 0, 1, CS43131_LOAD_NARROW },
	{ 0, 1, 1, 1, CS43131_LOAD_SKIP },
	{ 1, 1, 1, 1, CS43131_LOAD_TRIM },
};

static int set_load(unsigned int i)
{
	live();
	p.warm = loads[i].warm;
	p.valid = loads[i].valid;
	p.same = loads[i].same;
	p.amp_on = loads[i].amp_on;
	return cs43131_prep_pick(&p) == loads[i].load;
}

static int fail_write(void)
{
	unsigned int i;

	for (i = 0; i < 3; i++) {
		if (!set_load(i))
			return 0;
		if (!cs43131_prep_drop(&p, "write", -EREMOTEIO))
			return 0;
		if (cs43131_prep_ret(&p) != -EREMOTEIO || strcmp(p.why, "write"))
			return 0;
	}
	return 1;
}

static int fail_devid(void)
{
	live();
	p.warm = 0;
	cs43131_prep_drop(&p, "devid", -ENXIO);
	return cs43131_prep_ret(&p) == -ENXIO && !strcmp(p.why, "devid");
}

static int fail_power(void)
{
	live();
	if (cs43131_prep_pick(&p) != CS43131_LOAD_TRIM)
		return 0;
	cs43131_prep_drop(&p, "power", -EIO);
	return cs43131_prep_ret(&p) == -EIO && !strcmp(p.why, "power");
}

static int fail_gain(void)
{
	live();
	p.fs_ok = 0;
	if (cs43131_prep_pick(&p) != CS43131_LOAD_GAIN)
		return 0;
	cs43131_prep_drop(&p, "gain", -EREMOTEIO);
	return cs43131_prep_ret(&p) == -EREMOTEIO && !strcmp(p.why, "gain");
}

static int first_kept(void)
{
	live();
	cs43131_prep_drop(&p, "write", -EIO);
	cs43131_prep_drop(&p, "status", -ENXIO);
	return cs43131_prep_ret(&p) == -EIO && !strcmp(p.why, "write");
}

static int fail_noanswer(void)
{
	live();
	p.warm = 0;
	p.answers = 0;
	if (cs43131_prep_drop(&p, "write", -EREMOTEIO))
		return 0;
	return !p.amp_on && cs43131_prep_ret(&p) == -EREMOTEIO;
}

static int shut_gain(void)
{
	live();
	p.fs_ok = 0;
	if (cs43131_prep_pick(&p) != CS43131_LOAD_GAIN)
		return 0;
	p.shut = 1;
	return cs43131_prep_ret(&p) == 0;
}

static int clean(void)
{
	unsigned int i;

	for (i = 0; i < sizeof(loads) / sizeof(loads[0]); i++)
		if (!set_load(i) || cs43131_prep_ret(&p) != 0 || p.why)
			return 0;
	return 1;
}

static int fail_then_full(void)
{
	unsigned int i;

	for (i = 1; i < sizeof(loads) / sizeof(loads[0]); i++) {
		if (!set_load(i))
			return 0;
		cs43131_prep_drop(&p, "write", -EIO);
		p.why = NULL;
		p.err = 0;
		if (cs43131_prep_pick(&p) != CS43131_LOAD_FRESH)
			return 0;
	}
	return 1;
}

static const struct {
	const char *name;
	int (*fn)(void);
} all[] = {
	{ "a failed write in the fresh, narrow or skipped load returns its error", fail_write },
	{ "a failed devid read returns its error", fail_devid },
	{ "a POWER readback that disagrees returns -EIO", fail_power },
	{ "a failed write in the full scale step returns its error", fail_gain },
	{ "a failure, then the clear step's status reads: the first failure's error", first_kept },
	{ "a failure with the chip not answering its ID read: no HP down, the amp off, the error returned", fail_noanswer },
	{ "the full scale step's 1 under shut returns 0", shut_gain },
	{ "a clean trimmed, fresh, narrow or skipped load returns 0", clean },
	{ "a failed narrow, skipped or trimmed load: the next prepare picks the full fresh load", fail_then_full },
};

static const struct {
	int rule;
	const char *name;
	int (*fn)(void);
} muts[] = {
	{ CS43131_R_RET, "0 after a failure: a failed write returns 0", fail_write },
	{ CS43131_R_RET, "0 after a failure: a failed devid read returns 0", fail_devid },
	{ CS43131_R_RET, "0 after a failure: a disagreeing POWER readback returns 0", fail_power },
	{ CS43131_R_RET, "0 after a failure: a failed full scale step returns 0", fail_gain },
	{ CS43131_R_FIRST, "the last failure kept: the status read's error replaces the write's", first_kept },
	{ CS43131_R_DROP, "the failure keeps the cached state: the next pick is not the fresh load", fail_then_full },
};

int main(void)
{
	unsigned int i;

	for (i = 0; i < sizeof(all) / sizeof(all[0]); i++)
		expect(all[i].name, all[i].fn(), 1);
	for (i = 0; i < sizeof(muts) / sizeof(muts[0]); i++) {
		cs43131_mut = muts[i].rule;
		expect(muts[i].name, muts[i].fn(), 0);
		cs43131_mut = CS43131_R_NONE;
	}
	printf("prep_test: %d cases, %d of %d mutants red, %d failed\n", cases, red, mutants, failed);
	return failed ? 1 : 0;
}
