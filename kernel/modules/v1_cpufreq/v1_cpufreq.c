// SPDX-License-Identifier: GPL-2.0
#include <linux/clk.h>
#include <linux/cpufreq.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <asm/cpu-info.h>

#define V1_L2C_MAX 552000000UL
#define V1_POINTS 5

static struct clk *mux, *sclka, *cpu_x1, *cpu_x2;
static struct cpufreq_frequency_table table[V1_POINTS + 1];
static DEFINE_MUTEX(lock);
static unsigned long ref_udelay, cur_rate;
static unsigned int ref_khz;

static struct clk *divider_for(unsigned long rate)
{
	return rate > V1_L2C_MAX ? cpu_x2 : cpu_x1;
}

static void delay_for(unsigned long rate)
{
	cpu_data[0].udelay_val = cpufreq_scale(ref_udelay, ref_khz, rate / 1000);
}

static unsigned long set_once(struct clk *div, unsigned long want)
{
	clk_get_rate(div);
	clk_set_rate(div, want);
	return clk_get_rate(div);
}

static int v1_init(struct cpufreq_policy *policy)
{
	policy->clk = divider_for(clk_get_rate(cpu_x1));
	return cpufreq_generic_init(policy, table, 4000);
}

static int v1_target(struct cpufreq_policy *policy, unsigned int index)
{
	unsigned long want = table[index].frequency * 1000UL;
	struct clk *div = divider_for(want);
	unsigned long got;
	int ret = 0;

	mutex_lock(&lock);
	if (want > cur_rate)
		delay_for(want);
	got = set_once(div, want);
	if (got != want)
		got = set_once(div, want);
	if (got) {
		delay_for(got);
		cur_rate = got;
	} else if (want > cur_rate) {
		cur_rate = want;
	}
	policy->clk = divider_for(got);
	if (got != want) {
		pr_warn("v1_cpufreq: asked %lu kHz, got %lu kHz, was %u kHz\n", want / 1000, got / 1000, policy->cur);
		ret = -EIO;
	}
	mutex_unlock(&lock);
	return ret;
}

static struct cpufreq_driver v1_driver = {
	.name = "v1-cpufreq",
	.flags = CPUFREQ_STICKY | CPUFREQ_NEED_INITIAL_FREQ_CHECK,
	.init = v1_init,
	.verify = cpufreq_generic_frequency_table_verify,
	.target_index = v1_target,
	.get = cpufreq_generic_get,
	.attr = cpufreq_generic_attr,
};

static void put_clocks(void)
{
	struct clk **c[] = { &mux, &sclka, &cpu_x1, &cpu_x2 };
	int i;

	for (i = 0; i < ARRAY_SIZE(c); i++) {
		if (!IS_ERR_OR_NULL(*c[i]))
			clk_put(*c[i]);
		*c[i] = NULL;
	}
}

static int __init v1_cpufreq_init(void)
{
	unsigned long base;
	int i, ret = -ENODEV;

	mux = clk_get(NULL, "mux_cpu_l2c");
	sclka = clk_get(NULL, "sclka");
	cpu_x1 = clk_get(NULL, "div_cpu_l2c_x1");
	cpu_x2 = clk_get(NULL, "div_cpu_l2c_x2");
	if (IS_ERR(mux) || IS_ERR(sclka) || IS_ERR(cpu_x1) || IS_ERR(cpu_x2))
		goto fail;
	if (!clk_is_match(clk_get_parent(mux), sclka)) {
		pr_err("v1_cpufreq: cpu clock is not on sclka\n");
		goto fail;
	}
	base = clk_get_rate(sclka);
	for (i = 0; i < V1_POINTS; i++) {
		if (base % (1000UL * (V1_POINTS - i))) {
			pr_err("v1_cpufreq: sclka %lu Hz not divisible by %d kHz\n", base, V1_POINTS - i);
			goto fail;
		}
		table[i].frequency = base / (V1_POINTS - i) / 1000;
		table[i].driver_data = i;
		pr_info("v1_cpufreq: %u kHz\n", table[i].frequency);
	}
	table[V1_POINTS].frequency = CPUFREQ_TABLE_END;
	ref_udelay = cpu_data[0].udelay_val;
	ref_khz = clk_get_rate(divider_for(clk_get_rate(cpu_x1))) / 1000;
	if (!ref_udelay || !ref_khz) {
		pr_err("v1_cpufreq: udelay %lu at %u kHz, not scaled\n", ref_udelay, ref_khz);
		ret = -EINVAL;
		goto fail;
	}
	cur_rate = ref_khz * 1000UL;
	ret = cpufreq_register_driver(&v1_driver);
	if (!ret)
		return 0;
fail:
	put_clocks();
	return ret;
}

static void __exit v1_cpufreq_exit(void)
{
	cpufreq_unregister_driver(&v1_driver);
	put_clocks();
}

module_init(v1_cpufreq_init);
module_exit(v1_cpufreq_exit);
MODULE_LICENSE("GPL v2");
