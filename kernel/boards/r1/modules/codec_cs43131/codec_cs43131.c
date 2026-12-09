// SPDX-License-Identifier: GPL-2.0
// Changed for funeOS by seilent, 2026
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/gpio.h>
#include <linux/i2c.h>
#include <linux/kernel.h>
#include <linux/kthread.h>
#include <linux/ktime.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/mutex.h>
#include <linux/workqueue.h>
#include <linux/of_gpio.h>
#include <linux/reboot.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <sound/pcm_params.h>
#include <sound/soc.h>
#include "aic_codec_ops.h"
#include "codec_rules.h"
#include "cs43131_prep.h"

extern const struct kernel_param_ops param_gpio_ops;
extern struct i2c_client *i2c_register_device(struct i2c_board_info *info, int busnum);

#define CS43131_DEVID_AB	0x010000
#define CS43131_CLK_CTL		0x010006
#define CS43131_PUP_KEY		0x010010
#define CS43131_ASP_RATE	0x01000b
#define CS43131_ASP_SIZE	0x01000c
#define CS43131_POWER		0x020000
#define CS43131_DSD_VOL_B	0x070000
#define CS43131_DSD_VOL_A	0x070001
#define CS43131_DSD_PATH_1	0x070002
#define CS43131_DSD_PATH_2	0x070004
#define CS43131_PUP_HOLD		0x080032
#define CS43131_PCM_FILTER	0x090000
#define CS43131_HP_CTL		0x080000
#define CS43131_CLASS_H		0x0b0000
#define CS43131_DRE_EN		0x0c0001
#define CS43131_DRE_CFG		0x0c0056
#define CS43131_PCM_VOL_B	0x090001
#define CS43131_PCM_VOL_A	0x090002
#define CS43131_PCM_PATH_1	0x090003
#define CS43131_HP_DETECT	0x0d0000
#define CS43131_HP_STATUS	0x0d0001
#define CS43131_INT_STATUS_1	0x0f0000
#define CS43131_INT_STATUS_2	0x0f0001
#define CS43131_INT_STATUS_5	0x0f0004

#define CS43131_PDN_HP		0x10
#define CS43131_PDN_IFACE	0xe0
#define CS43131_PDN_DONE	0x01
#define CS43131_PDN_MS		72
#define CS43131_FS_GAP_MS	100
#define CS43131_IFACE_DOWN	0xbe
#define CS43131_IFACE_UP	0xae
#define CS43131_PATH_MUTE	0x03
#define CS43131_DSD_PATH	0xa0
#define CS43131_DOP_TAIL	0x50
#define CS43131_DOP_BITSIZE	0x05
#define CS43131_HPDETECT_ON	0xc0
#define CS43131_PCM_MUTE_MS	20
#define CS43131_RAMP_MUTE_MS	130
#define CS43131_DSD_MUTE_MS	150
#define CS43131_NOS_MUTE_MS	150
#define CS43131_ASP_BITS	0xf8
#define CS43131_DROP_GAP_MS	20
#define CS43131_REBOOT_MS	300

#define CS43131_REG_END		0xffffff
#define CS43131_ADDR		0x30

struct cs43131_reg {
	unsigned int reg;
	unsigned int val;
};

struct cs43131_pdata {
	int reset_gpio;
	int power_gpio;
};

struct cs43131_rec {
	struct codec_rec core;
	u8 val;
};

struct cs43131_priv {
	struct cs43131_pdata *pdata;
	struct mutex reg_mutex;
	struct snd_pcm_hw_params params;
	int dop_req;
	int dsd_en;
	int dsd_live;
	int powered;
	int open;
	int clocked;
	int amp_on;
	int mute_held;
	int port_on;
	int lingering;
	int nos_busy;
	int szc;
	int on_rco;
	int clk_val;
	int set_valid;
	unsigned int set_rate;
	int set_dsd;
	int set_fam44;
	int held;
	int up_due;
	int asp_due;
	int mute_ok;
	int stream_recovered;
	int shut;
	int fs_set;
	int fs_try;
	int rate_wrote;
	int slots;
	struct codec_rec dre;
	struct cs43131_rec pcm_path;
	struct cs43131_rec dsd_path;
	struct cs43131_rec filter;
	u32 paths_settled;
	ktime_t quiet_at;
	ktime_t dropped_at;
};

static int cs43131_i2c_bus_num = -1;
static int cs43131_pwr_gpio = -1;
static int cs43131_pwr_en_level = 1;
static int cs43131_rst_gpio = -1;
static int cs43131_rst_en_level = 1;
static int cs43131_mute_gpio = -1;
static int cs43131_mute_en_level = 1;
static int cs43131_po_sel_gpio = -1;
static int cs43131_po_sel_en_level;
static int codec_trace;
static int hpdetect_probe;
static int pcm_szc = 1;
static int idle_ms;
static int asp_check;
static int up_after_start;
static int dop_cycle;
static int asp_bits;

module_param(cs43131_i2c_bus_num, int, 0644);
module_param_cb(cs43131_pwr_gpio, &param_gpio_ops, &cs43131_pwr_gpio, 0644);
module_param(cs43131_pwr_en_level, int, 0644);
module_param_cb(cs43131_rst_gpio, &param_gpio_ops, &cs43131_rst_gpio, 0644);
module_param(cs43131_rst_en_level, int, 0644);
module_param_cb(cs43131_mute_gpio, &param_gpio_ops, &cs43131_mute_gpio, 0644);
module_param(cs43131_mute_en_level, int, 0644);
module_param_cb(cs43131_po_sel_gpio, &param_gpio_ops, &cs43131_po_sel_gpio, 0644);
module_param(cs43131_po_sel_en_level, int, 0644);
module_param(codec_trace, int, 0644);
module_param(hpdetect_probe, int, 0644);
module_param(pcm_szc, int, 0644);
module_param(idle_ms, int, 0644);
module_param(asp_check, int, 0644);
module_param(up_after_start, int, 0644);
module_param(dop_cycle, int, 0644);
module_param(asp_bits, int, 0644);
#ifdef CS43131_DEV
static int warm_trim = 1;
static int trim_age = CODEC_REC_AGE;
module_param(warm_trim, int, 0644);
module_param(trim_age, int, 0644);
#define cs43131_warm_trim() READ_ONCE(warm_trim)
#define cs43131_cap() ((s64)READ_ONCE(trim_age) * 60000)
#else
#define cs43131_warm_trim() 1
#define cs43131_cap() ((s64)CODEC_REC_AGE * 60000)
#endif

static int opens;
static int clean_closes;
static int recovers;
static int live_off;
static int fails;
static int bad;
static int gain_timeouts;
static int fs_want = 3;
static int fs_latched = 3;
static int dre_want = 1;

static int cs43131_count_set(const char *val, const struct kernel_param *kp)
{
	return -EPERM;
}

static const struct kernel_param_ops cs43131_count_ops = {
	.set = cs43131_count_set,
	.get = param_get_int,
};
module_param_cb(opens, &cs43131_count_ops, &opens, 0444);
module_param_cb(clean_closes, &cs43131_count_ops, &clean_closes, 0444);
module_param_cb(recovers, &cs43131_count_ops, &recovers, 0444);
module_param_cb(live_off, &cs43131_count_ops, &live_off, 0444);
module_param_cb(failed, &cs43131_count_ops, &fails, 0444);
module_param_cb(bad, &cs43131_count_ops, &bad, 0444);
module_param_cb(gain_timeouts, &cs43131_count_ops, &gain_timeouts, 0444);

#ifdef CS43131_DEV
#define cs43131_tr_on()	(READ_ONCE(codec_trace) & 1)
#else
#define cs43131_tr_on()	READ_ONCE(codec_trace)
#endif

#define cs43131_tr(fmt, ...) \
	do { if (cs43131_tr_on()) pr_info("cs43131: " fmt "\n", ##__VA_ARGS__); } while (0)

static struct cs43131_pdata cs43131_data = {
	.reset_gpio = -1,
	.power_gpio = -1,
};

static struct i2c_board_info cs43131_board_info = {
	I2C_BOARD_INFO("cs43131", CS43131_ADDR),
	.platform_data = &cs43131_data,
};

static struct i2c_client *cs43131_i2c_dev;
static struct i2c_client *this_i2c;
static struct cs43131_priv *g_cs43131;
static struct workqueue_struct *cs43131_wq;
static struct work_struct cs43131_up_work;
static struct work_struct cs43131_paths_work;
static struct delayed_work cs43131_idle_work;
static DEFINE_MUTEX(cs43131_drop_mutex);
static DEFINE_MUTEX(cs43131_hpd_lock);
static struct task_struct *cs43131_hpd;

static u8 user_volume_left = 0xff;
static u8 user_volume_right = 0xff;
static int vol_dirty_left;
static int vol_dirty_right;
static u8 filter_value = 0x02;
static int nos_enable;
static int soft_mute;

static struct cs43131_reg cs43131_default_regs[] = {
	{ 0x020052, 0x06 }, { 0x01000b, 0x01 }, { 0x01000c, 0x00 },
	{ 0x05000a, 0x07 }, { 0x05000b, 0x0f }, { 0x06000a, 0x07 },
	{ 0x06000b, 0x0f }, { 0x070000, 0xff }, { 0x070001, 0xff },
	{ 0x070004, 0x02 }, { 0x070006, 0xc0 }, { 0x090000, 0x02 },
	{ 0x090001, 0xff }, { 0x090002, 0xff }, { 0x090003, 0x93 },
	{ 0x090004, 0x00 }, { 0x0b0000, 0x06 }, { 0x080000, 0x31 },
	{ 0x070002, 0xa3 }, { 0x09000a, 0xf0 }, { 0x09000b, 0x0c },
	{ CS43131_REG_END, 0x00 },
};

static bool cs43131_live(struct cs43131_priv *c)
{
	return c->powered;
}

#ifdef CS43131_DEV
static int prep_on, prep_n;
static u32 prep_wall, prep_max;

static int cs43131_xfer(struct i2c_adapter *a, struct i2c_msg *m, int n)
{
	u64 w0;
	u32 w;
	int ret;

	if (!prep_on)
		return i2c_transfer(a, m, n);
	w0 = ktime_get_ns();
	ret = i2c_transfer(a, m, n);
	w = (u32)(ktime_get_ns() - w0) / 1000;
	prep_n++;
	prep_wall += w;
	if (w > prep_max)
		prep_max = w;
	return ret;
}

static void cs43131_prep_begin(void)
{
	prep_on = cs43131_tr_on();
	prep_n = 0;
	prep_wall = prep_max = 0;
}

static void cs43131_prep_end(void)
{
	if (prep_on)
		pr_info("cs43131: prepare %d xfers, wall %u us, max %u us, tid %d\n", prep_n, prep_wall, prep_max,
			task_pid_nr(current));
	prep_on = 0;
}

static unsigned int fail_reg;
static int fail_n;

static int cs43131_fail_set(const char *val, const struct kernel_param *kp)
{
	struct cs43131_priv *c = g_cs43131;
	unsigned int reg;
	int n;

	if (sscanf(val, "%x %d", &reg, &n) != 2 || n < 0)
		return -EINVAL;
	if (c)
		mutex_lock(&c->reg_mutex);
	fail_reg = reg;
	fail_n = n;
	if (c)
		mutex_unlock(&c->reg_mutex);
	return 0;
}

static const struct kernel_param_ops cs43131_fail_ops = {
	.set = cs43131_fail_set,
};
module_param_cb(fail_next, &cs43131_fail_ops, NULL, 0200);

static int cs43131_fail(unsigned int reg)
{
	if (fail_n <= 0 || (fail_reg && fail_reg != reg))
		return 0;
	fail_n--;
	return 1;
}
#else
#define cs43131_xfer i2c_transfer
#define cs43131_prep_begin() do { } while (0)
#define cs43131_prep_end() do { } while (0)
#define cs43131_fail(reg) 0
#endif

static ktime_t cs43131_xfer_end;

static s64 cs43131_now(void)
{
	return ktime_to_ms(ktime_get());
}

static int cs43131_raw_write(unsigned int reg, u8 val)
{
	struct i2c_client *client = this_i2c;
	u8 buf[5] = { reg >> 16, reg >> 8, reg, 0, val };
	int ret;

	if (!client || !g_cs43131 || !cs43131_live(g_cs43131))
		return -ENODEV;
	{
		struct i2c_msg msg = { .addr = client->addr, .flags = 0, .len = sizeof(buf), .buf = buf };

		ret = cs43131_fail(reg) ? -EIO : cs43131_xfer(client->adapter, &msg, 1);
		cs43131_xfer_end = ktime_get();
	}
	if (ret == 1)
		return 0;
	ret = ret < 0 ? ret : -EIO;
	printk(KERN_ERR "[CS43131] write %#x = %#x failed: %d\n", reg, val, ret);
	return ret;
}

static struct cs43131_rec *__cs43131_rec(struct cs43131_priv *c, unsigned int reg)
{
	switch (reg) {
	case CS43131_PCM_PATH_1:
		return &c->pcm_path;
	case CS43131_DSD_PATH_1:
		return &c->dsd_path;
	case CS43131_PCM_FILTER:
		return &c->filter;
	}
	return NULL;
}

static int cs43131_i2c_write(unsigned int reg, u8 val)
{
	struct cs43131_rec *r = g_cs43131 ? __cs43131_rec(g_cs43131, reg) : NULL;
	int ret = cs43131_raw_write(reg, val);

	if (r) {
		codec_rec_wrote(&r->core, ret, cs43131_now());
		r->val = val;
	}
	return ret;
}

static void __cs43131_unknown(struct cs43131_priv *c)
{
	c->pcm_path.core.valid = 0;
	c->dsd_path.core.valid = 0;
	c->filter.core.valid = 0;
	c->dre.valid = 0;
}

static int cs43131_xfer_read(struct i2c_client *client, unsigned int reg, u8 *val)
{
	u8 buf[3];
	struct i2c_msg msgs[2] = {
		{ .addr = client->addr, .flags = 0, .len = sizeof(buf), .buf = buf },
		{ .addr = client->addr, .flags = I2C_M_RD, .len = 1, .buf = val },
	};
	int ret;

	buf[0] = reg >> 16;
	buf[1] = reg >> 8;
	buf[2] = reg;
	ret = cs43131_fail(reg) ? -EIO : cs43131_xfer(client->adapter, msgs, 2);
	cs43131_xfer_end = ktime_get();
	if (ret == 2)
		return 0;
	ret = ret < 0 ? ret : -EIO;
	return ret;
}

static int __cs43131_read_reg(unsigned int reg, u8 *val)
{
	int ret;

	if (!this_i2c || !g_cs43131 || !cs43131_live(g_cs43131))
		return -ENODEV;
	ret = cs43131_xfer_read(this_i2c, reg, val);
	if (ret)
		printk(KERN_ERR "[CS43131] read %#x failed: %d\n", reg, ret);
	return ret;
}

#ifdef CS43131_DEV
static int cs43131_poke_set(const char *val, const struct kernel_param *kp)
{
	struct cs43131_priv *c = g_cs43131;
	unsigned int reg;
	u8 v;
	int ret;

	if (sscanf(val, "%x %hhx", &reg, &v) != 2)
		return -EINVAL;
	if (!c)
		return -ENODEV;
	mutex_lock(&c->reg_mutex);
	ret = cs43131_raw_write(reg, v);
	mutex_unlock(&c->reg_mutex);
	return ret;
}

static const struct kernel_param_ops cs43131_poke_ops = {
	.set = cs43131_poke_set,
};
module_param_cb(poke, &cs43131_poke_ops, NULL, 0200);

static void cs43131_skip_back(unsigned int reg, u8 want)
{
	u8 v;

	if ((READ_ONCE(codec_trace) & 4) && !__cs43131_read_reg(reg, &v))
		pr_info("cs43131: skip %#x want %#x chip %#x\n", reg, want, v);
}

static void cs43131_skip_dre(int en)
{
	if (!(READ_ONCE(codec_trace) & 4) || cs43131_i2c_write(CS43131_PUP_KEY, 0x99))
		return;
	cs43131_skip_back(CS43131_DRE_EN, en);
	if (en)
		cs43131_skip_back(CS43131_DRE_CFG, 0x0f);
	cs43131_i2c_write(CS43131_PUP_KEY, 0x00);
}
#else
#define cs43131_skip_back(reg, want) do { } while (0)
#define cs43131_skip_dre(en) do { } while (0)
#endif

static int __cs43131_write_array(const struct cs43131_reg *r)
{
	int ret = 0;

	for (; r->reg != CS43131_REG_END && !ret; r++)
		ret = cs43131_i2c_write(r->reg, r->val);
	return ret;
}

static void __cs43131_set_reg(unsigned int reg, u8 val)
{
	int i;

	for (i = 0; cs43131_default_regs[i].reg != CS43131_REG_END; i++)
		if (cs43131_default_regs[i].reg == reg)
			cs43131_default_regs[i].val = val;
}

static void __cs43131_set_pcm_filter(u8 val)
{
	struct cs43131_rec *r = &g_cs43131->filter;

	__cs43131_set_reg(CS43131_PCM_FILTER, val);
	if (codec_put_skip(&r->core, r->val == val, cs43131_now(), cs43131_cap()))
		cs43131_skip_back(CS43131_PCM_FILTER, val);
	else
		cs43131_i2c_write(CS43131_PCM_FILTER, val);
}

static u8 cs43131_fs_byte(int v)
{
	return (v << 4) | (v == 3);
}

static u8 cs43131_class_h(int v)
{
	return v == 3 ? 0x06 : 0x04;
}

static void __cs43131_latch_fs(struct cs43131_priv *c)
{
	int want = READ_ONCE(fs_want);

	if (want != fs_latched)
		c->fs_try = 0;
	fs_latched = want;
	__cs43131_set_reg(CS43131_HP_CTL, cs43131_fs_byte(fs_latched));
	__cs43131_set_reg(CS43131_CLASS_H, cs43131_class_h(fs_latched));
}

static int __cs43131_dre(struct cs43131_priv *c, int en)
{
	int ret, restore;

	ret = cs43131_i2c_write(CS43131_PUP_KEY, 0x99);
	if (en) {
		ret = ret ?: cs43131_i2c_write(CS43131_DRE_EN, 1);
		ret = ret ?: cs43131_i2c_write(CS43131_PUP_KEY, 0x00);
		ret = ret ?: cs43131_i2c_write(CS43131_PUP_KEY, 0x99);
		ret = ret ?: cs43131_i2c_write(CS43131_DRE_CFG, 0x0f);
	} else {
		ret = ret ?: cs43131_i2c_write(CS43131_DRE_EN, 0);
	}
	restore = cs43131_i2c_write(CS43131_PUP_KEY, 0x00);
	ret = ret ?: restore;
	codec_rec_wrote(&c->dre, ret, cs43131_now());
	return ret;
}

static u8 cs43131_pcm_path(int mute)
{
	u8 v = 0x80 | (g_cs43131 && g_cs43131->szc == 2 ? 2 : 1) << 4;

	return mute ? v | CS43131_PATH_MUTE : v;
}

static int __cs43131_path_put(unsigned int reg, u8 val)
{
	struct cs43131_rec *r = __cs43131_rec(g_cs43131, reg);

	if (cs43131_path_skip(r->core.valid, r->val, val)) {
		cs43131_skip_back(reg, val);
		return 0;
	}
	return cs43131_i2c_write(reg, val);
}

static int __cs43131_mute_paths(int mute)
{
	int ret = __cs43131_path_put(CS43131_PCM_PATH_1, cs43131_pcm_path(mute));
	int dsd = __cs43131_path_put(CS43131_DSD_PATH_1, mute ? CS43131_DSD_PATH | CS43131_PATH_MUTE :
				     CS43131_DSD_PATH);

	return ret ?: dsd;
}

static void __cs43131_fail_mute(struct cs43131_priv *c)
{
	c->pcm_path.core.valid = 0;
	c->dsd_path.core.valid = 0;
	__cs43131_mute_paths(1);
}

static int __cs43131_write_vol(int left, u8 vol)
{
	int ret = cs43131_i2c_write(left ? CS43131_PCM_VOL_A : CS43131_PCM_VOL_B, vol);
	int dsd = cs43131_i2c_write(left ? CS43131_DSD_VOL_A : CS43131_DSD_VOL_B, vol);

	return ret ?: dsd;
}

static void cs43131_pin(int gpio, int level, int on)
{
	if (gpio_is_valid(gpio))
		gpio_set_value(gpio, on ? !!level : !level);
}

#ifdef CS43131_DEV
static int reset_pulse;
static int pulse_after;
module_param(pulse_after, int, 0644);

static void __cs43131_pulse(struct cs43131_priv *c)
{
	cs43131_pin(c->pdata->reset_gpio, cs43131_rst_en_level, 0);
	usleep_range(2000, 2500);
	cs43131_pin(c->pdata->reset_gpio, cs43131_rst_en_level, 1);
	usleep_range(1500, 2000);
}

static int cs43131_pulse_set(const char *val, const struct kernel_param *kp)
{
	struct cs43131_priv *c = g_cs43131;
	int ret = param_set_int(val, kp);

	if (ret || !c || !reset_pulse)
		return ret;
	mutex_lock(&c->reg_mutex);
	__cs43131_pulse(c);
	reset_pulse = 0;
	mutex_unlock(&c->reg_mutex);
	pr_info("cs43131: reset pulse\n");
	return 0;
}

static void __cs43131_pulse_after(struct cs43131_priv *c)
{
	if (!pulse_after)
		return;
	pulse_after = 0;
	__cs43131_pulse(c);
	pr_info("cs43131: reset pulse after the set\n");
}

static const struct kernel_param_ops cs43131_pulse_ops = {
	.set = cs43131_pulse_set,
	.get = param_get_int,
};
module_param_cb(reset_pulse, &cs43131_pulse_ops, &reset_pulse, 0644);

static const char *const cs43131_loads[] = { "trim", "gain", "fresh", "narrow", "skip" };
static ktime_t rate_at;
static s64 rate_us = -1;
static int rate_kind, asp_win, asp_late;

static void cs43131_asp_trace(const char *at)
{
	u8 s1, s2, s5;

	if (!__cs43131_read_reg(CS43131_INT_STATUS_1, &s1) && !__cs43131_read_reg(CS43131_INT_STATUS_2, &s2) &&
	    !__cs43131_read_reg(CS43131_INT_STATUS_5, &s5))
		pr_info("cs43131: asp %s %#x %#x %#x\n", at, s1, s2, s5);
}

static void cs43131_dev_begin(void)
{
	u8 st;

	rate_at = ktime_set(0, 0);
	rate_kind = CS43131_LOAD_TRIM;
	asp_win = READ_ONCE(codec_trace) & 2;
	if (!asp_win)
		return;
	__cs43131_read_reg(CS43131_INT_STATUS_1, &st);
	__cs43131_read_reg(CS43131_INT_STATUS_2, &st);
	__cs43131_read_reg(CS43131_INT_STATUS_5, &st);
}

static void cs43131_rate_mark(int ret)
{
	if (!ret)
		rate_at = ktime_get();
}

static void cs43131_rate_stop(void)
{
	rate_us = ktime_to_ns(rate_at) ? ktime_us_delta(ktime_get(), rate_at) : -1;
}

static void cs43131_rate_line(void)
{
	if (rate_us >= 0)
		pr_info("cs43131: rate to return %lld us %s\n", rate_us, cs43131_loads[rate_kind]);
	rate_us = -1;
}

static void cs43131_asp_unmute(void)
{
	if (!(READ_ONCE(codec_trace) & 2))
		return;
	cs43131_asp_trace("unmute");
	asp_late = 1;
}

static void cs43131_asp_late(struct cs43131_priv *c)
{
	if (!asp_late)
		return;
	asp_late = 0;
	msleep(20);
	mutex_lock(&c->reg_mutex);
	cs43131_asp_trace("+20");
	mutex_unlock(&c->reg_mutex);
}

#define cs43131_rate_kind(l)	(rate_kind = (l))
#define cs43131_status_due()	(!asp_win && READ_ONCE(asp_check))
#else
#define cs43131_dev_begin()	do { } while (0)
#define cs43131_rate_mark(ret)	do { } while (0)
#define cs43131_rate_stop()	do { } while (0)
#define cs43131_rate_line()	do { } while (0)
#define cs43131_asp_unmute()	do { } while (0)
#define cs43131_asp_late(c)	do { } while (0)
#define cs43131_rate_kind(l)	do { } while (0)
#define cs43131_status_due()	(READ_ONCE(asp_check) || cs43131_tr_on())
#define __cs43131_pulse_after(c)	do { } while (0)
#endif

static void __cs43131_rate_set(struct cs43131_priv *c, int ret)
{
	if (!ret)
		c->rate_wrote = 1;
	cs43131_rate_mark(ret);
}

static void __cs43131_hold(struct cs43131_priv *c)
{
	if (c->rate_wrote)
		codec_wait_until(ktime_add_us(cs43131_xfer_end, codec_hold_us(c->slots)));
}

static unsigned int cs43131_pcm_speed(unsigned int rate)
{
	switch (rate) {
	case 32000:
		return 0;
	case 48000:
		return 2;
	case 88200:
		return 3;
	case 96000:
		return 4;
	case 176400:
		return 5;
	case 192000:
		return 6;
	case 352800:
		return 7;
	case 384000:
		return 8;
	default:
		return 1;
	}
}

static int cs43131_fam44(unsigned int rate)
{
	return rate % 11025 == 0;
}

static int cs43131_nak(int ret)
{
	return ret == -ENXIO || ret == -EREMOTEIO;
}

static void cs43131_bad_update(void)
{
	bad = live_off || fails;
}

static void cs43131_chip_on(struct cs43131_priv *c)
{
	s64 gap = ktime_us_delta(ktime_get(), c->dropped_at);

	if (gap < CS43131_DROP_GAP_MS * 1000)
		usleep_range(CS43131_DROP_GAP_MS * 1000 - gap, CS43131_DROP_GAP_MS * 1000 - gap + 500);
	cs43131_pin(c->pdata->reset_gpio, cs43131_rst_en_level, 0);
	cs43131_pin(c->pdata->power_gpio, cs43131_pwr_en_level, 1);
	msleep(10);
	cs43131_pin(c->pdata->reset_gpio, cs43131_rst_en_level, 1);
	msleep(10);
	c->powered = 1;
	c->amp_on = 0;
	c->on_rco = 1;
	c->clk_val = -1;
	c->set_valid = 0;
	c->fs_set = -1;
	c->up_due = 0;
	c->mute_ok = 1;
	__cs43131_unknown(c);
	cs43131_tr("chip on");
}

static void cs43131_is5(const char *where)
{
	u8 st;

	if (!__cs43131_read_reg(CS43131_INT_STATUS_5, &st))
		cs43131_tr("is5 %#x%s", st, where);
}

static int __cs43131_set_clk(struct cs43131_priv *c, int rco)
{
	int v = (rco ? 0x02 : 0x00) | 0x04;
	int ret;

	if (c->clk_val == v)
		return 0;
	ret = cs43131_i2c_write(CS43131_CLK_CTL, v);
	if (ret)
		return ret;
	if (rco != c->on_rco || c->clk_val < 0)
		usleep_range(150, 200);
	c->clk_val = v;
	c->on_rco = rco;
	cs43131_tr("clk %#x", v);
	if (!rco && !c->held) {
		printk(KERN_ERR "[CS43131] invariant: direct MCLK without the hold\n");
		cs43131_tr("invariant direct without hold");
	}
	return 0;
}

static int __cs43131_hp_up(void)
{
	int ret, restore;

	ret = cs43131_i2c_write(CS43131_PUP_KEY, 0x99);
	ret = ret ?: cs43131_i2c_write(CS43131_PUP_HOLD, 0x20);
	cs43131_tr("PWDN_CTL write %#x by %pS", CS43131_IFACE_DOWN, __builtin_return_address(0));
	ret = ret ?: cs43131_i2c_write(CS43131_POWER, CS43131_IFACE_DOWN);
	cs43131_tr("PWDN_CTL write %#x by %pS", CS43131_IFACE_UP, __builtin_return_address(0));
	ret = ret ?: cs43131_i2c_write(CS43131_POWER, CS43131_IFACE_UP);
	usleep_range(12000, 13000);
	restore = cs43131_i2c_write(CS43131_PUP_HOLD, 0x00);
	restore = cs43131_i2c_write(CS43131_PUP_KEY, 0x00) ?: restore;
	if (ret || restore)
		printk(KERN_ERR "[CS43131] power up failed: %d\n", ret ?: restore);
	return ret ?: restore;
}

static int __cs43131_pdn_hp(s64 *us)
{
	u8 st;
	int done = 0;
	ktime_t t0;

	__cs43131_read_reg(CS43131_INT_STATUS_1, &st);
	cs43131_tr("PWDN_CTL write %#x by %pS", CS43131_IFACE_DOWN, __builtin_return_address(0));
	if (cs43131_i2c_write(CS43131_POWER, CS43131_IFACE_DOWN))
		return -EIO;
	t0 = ktime_get();
	for (;;) {
		if (!__cs43131_read_reg(CS43131_INT_STATUS_1, &st) && st & CS43131_PDN_DONE) {
			done = 1;
			break;
		}
		if (ktime_us_delta(ktime_get(), t0) > CS43131_PDN_MS * 1000)
			break;
		usleep_range(1000, 2000);
	}
	*us = ktime_us_delta(ktime_get(), t0);
	return done;
}

static int __cs43131_hp_down(struct cs43131_priv *c)
{
	s64 us = 0;
	int done;

	if (!c->amp_on)
		return 0;
	__cs43131_mute_paths(1);
	done = __cs43131_pdn_hp(&us);
	if (done < 0)
		return done;
	if (done)
		cs43131_i2c_write(CS43131_POWER, CS43131_IFACE_DOWN | CS43131_PDN_IFACE);
	else
		printk(KERN_ERR "[CS43131] power down timed out\n");
	c->amp_on = 0;
	cs43131_tr("hp down %lld us, done %d", us, done);
	return done;
}

static u8 cs43131_size_val(struct cs43131_priv *c)
{
	return c->dsd_en ? CS43131_DOP_BITSIZE : 0x00;
}

static u8 cs43131_path2_val(struct cs43131_priv *c, unsigned int rate)
{
	return c->dsd_en ? CS43131_DOP_TAIL | (rate == 352800 ? 1 : 0) << 2 : 0x02;
}

static int __cs43131_step(struct cs43131_priv *c, int id, unsigned int rate)
{
	int ret;

	switch (id) {
	case CS43131_STEP_RATE:
		ret = cs43131_i2c_write(CS43131_ASP_RATE, cs43131_pcm_speed(rate));
		__cs43131_rate_set(c, ret);
		return ret;
	case CS43131_STEP_SIZE:
		return cs43131_i2c_write(CS43131_ASP_SIZE, cs43131_size_val(c));
	case CS43131_STEP_PATH:
		return cs43131_i2c_write(CS43131_DSD_PATH_2, cs43131_path2_val(c, rate));
	case CS43131_STEP_DRE:
		return __cs43131_dre(c, dre_want);
	case CS43131_STEP_VOL_A:
		return __cs43131_write_vol(1, user_volume_left);
	case CS43131_STEP_VOL_B:
		return __cs43131_write_vol(0, user_volume_right);
	}
	return 0;
}

static int __cs43131_format_regs(struct cs43131_priv *c, unsigned int rate, unsigned int set)
{
	const unsigned char *order = cs43131_order(c->dsd_en);
	unsigned int i;
	int id, ret = 0;

	for (i = 0; i < CS43131_STEPS; i++) {
		id = order[i];
		if (id == CS43131_STEP_MUTE || !(set & (1u << id)))
			continue;
		ret = ret ?: __cs43131_step(c, id, rate);
		if (id == CS43131_STEP_VOL_A)
			vol_dirty_left = !!ret;
		else if (id == CS43131_STEP_VOL_B)
			vol_dirty_right = !!ret;
	}
	c->dsd_live = c->dsd_en;
	return ret;
}

static void __cs43131_set_record(struct cs43131_priv *c, unsigned int rate)
{
	c->set_valid = 1;
	c->set_rate = rate;
	c->set_dsd = c->dsd_en;
	c->set_fam44 = cs43131_fam44(rate);
}

static int __cs43131_take_hold(struct cs43131_priv *c)
{
	if (c->held)
		return 0;
	mutex_unlock(&c->reg_mutex);
	aic_mclk_hold();
	if (!(aic_mclk_state() & 1))
		printk(KERN_ERR "[CS43131] invariant: hold not taken\n");
	mutex_lock(&c->reg_mutex);
	c->held = 1;
	return c->powered && !c->shut ? 0 : -ENODEV;
}

static int __cs43131_fresh(struct cs43131_priv *c, unsigned int rate)
{
	int ret;

	__cs43131_set_reg(CS43131_PCM_PATH_1, cs43131_pcm_path(1));
	ret = __cs43131_set_clk(c, 1);
	ret = ret ?: __cs43131_write_array(cs43131_default_regs);
	ret = ret ?: __cs43131_format_regs(c, rate, CS43131_SET_FORMAT);
	ret = ret ?: __cs43131_take_hold(c);
	ret = ret ?: __cs43131_set_clk(c, 0);
	if (ret) {
		c->set_valid = 0;
		c->fs_set = -1;
		return ret;
	}
	__cs43131_set_record(c, rate);
	c->fs_set = fs_latched;
	if (READ_ONCE(up_after_start)) {
		ret = cs43131_i2c_write(CS43131_POWER, CS43131_IFACE_DOWN);
		c->up_due = !ret;
		return ret;
	}
	ret = cs43131_i2c_write(CS43131_POWER, CS43131_IFACE_DOWN);
	ret = ret ?: __cs43131_hp_up();
	if (!ret) {
		c->amp_on = 1;
		cs43131_tr("amp up");
	}
	return ret;
}

#ifdef CS43131_DEV
static void __cs43131_skip_set(struct cs43131_priv *c, unsigned int rate, unsigned int skip)
{
	if (!(READ_ONCE(codec_trace) & 4))
		return;
	if (skip & (1u << CS43131_STEP_MUTE)) {
		cs43131_skip_back(CS43131_PCM_PATH_1, cs43131_pcm_path(1));
		cs43131_skip_back(CS43131_DSD_PATH_1, CS43131_DSD_PATH | CS43131_PATH_MUTE);
	}
	if (skip & (1u << CS43131_STEP_SIZE))
		cs43131_skip_back(CS43131_ASP_SIZE, cs43131_size_val(c));
	if (skip & (1u << CS43131_STEP_PATH))
		cs43131_skip_back(CS43131_DSD_PATH_2, cs43131_path2_val(c, rate));
	if (skip & (1u << CS43131_STEP_DRE))
		cs43131_skip_dre(dre_want);
	if (skip & (1u << CS43131_STEP_VOL_A)) {
		cs43131_skip_back(CS43131_PCM_VOL_A, user_volume_left);
		cs43131_skip_back(CS43131_DSD_VOL_A, user_volume_left);
	}
	if (skip & (1u << CS43131_STEP_VOL_B)) {
		cs43131_skip_back(CS43131_PCM_VOL_B, user_volume_right);
		cs43131_skip_back(CS43131_DSD_VOL_B, user_volume_right);
	}
}
#else
#define __cs43131_skip_set(c, rate, skip) do { } while (0)
#endif

static void __cs43131_set_trace(struct cs43131_priv *c, unsigned int rate, unsigned int set)
{
	const unsigned char *order = cs43131_order(c->dsd_en);
	char s[48] = "";
	unsigned int i;
	int n = 0;

	if (!cs43131_tr_on())
		return;
	for (i = 0; i < CS43131_STEPS; i++)
		if (set & (1u << order[i]))
			n += scnprintf(s + n, sizeof(s) - n, " %s", cs43131_step_names[order[i]]);
	pr_info("cs43131: table live %u to %u:%s\n", c->set_rate, rate, s);
}

static int __cs43131_narrow(struct cs43131_priv *c, unsigned int rate, unsigned int set)
{
	int ret = set & (1u << CS43131_STEP_MUTE) ? __cs43131_mute_paths(1) : 0;

	ret = ret ?: __cs43131_format_regs(c, rate, set);
	if (ret)
		return ret;
	if (c->rate_wrote)
		c->slots += cs43131_set_slots(c->dsd_en, set);
	__cs43131_skip_set(c, rate, CS43131_SET_ALL & ~set);
	__cs43131_set_trace(c, rate, set);
	__cs43131_set_record(c, rate);
	return 0;
}

static unsigned int __cs43131_pick(struct cs43131_priv *c, unsigned int rate)
{
	unsigned int changed = codec_changed(cs43131_pcm_speed(c->set_rate), c->set_fam44, c->set_dsd,
					     cs43131_pcm_speed(rate), cs43131_fam44(rate), c->dsd_en);
	int muted = cs43131_path_skip(c->pcm_path.core.valid, c->pcm_path.val, cs43131_pcm_path(1)) &&
		    cs43131_path_skip(c->dsd_path.core.valid, c->dsd_path.val, CS43131_DSD_PATH | CS43131_PATH_MUTE);

	return cs43131_set_pick(c->set_valid, changed, muted, codec_rec_young(&c->dre, cs43131_now(), cs43131_cap()),
				vol_dirty_left, vol_dirty_right);
}

static int __cs43131_devid(void)
{
	u8 id[3];
	int i, ret = -ENODEV, try;

	if (!this_i2c)
		return -ENODEV;
	for (try = 0; try < 2; try++) {
		for (i = 0, ret = 0; i < 3 && !ret; i++)
			ret = cs43131_xfer_read(this_i2c, CS43131_DEVID_AB + i, &id[i]);
		if (!ret)
			return id[0] == 0x43 && id[1] == 0x13 && (id[2] & 0xf0) == 0x10 ? 0 : -ENODEV;
		if (cs43131_nak(ret))
			return ret;
	}
	return ret;
}

static void __cs43131_forget(struct cs43131_priv *c)
{
	c->amp_on = 0;
	c->on_rco = 1;
	c->clk_val = -1;
	c->set_valid = 0;
	c->fs_set = -1;
	c->up_due = 0;
	__cs43131_unknown(c);
}

static int __cs43131_recover(struct cs43131_priv *c, const char *why, unsigned int rate)
{
	int ret;

	__cs43131_unknown(c);
	recovers++;
	c->stream_recovered = 1;
	printk(KERN_ERR "[CS43131] recover %s\n", why);
	cs43131_tr("recover %s", why);
	if (!cs43131_nak(__cs43131_devid()))
		__cs43131_hp_down(c);
	cs43131_pin(c->pdata->reset_gpio, cs43131_rst_en_level, 0);
	usleep_range(2000, 2500);
	cs43131_pin(c->pdata->reset_gpio, cs43131_rst_en_level, 1);
	usleep_range(1500, 2000);
	__cs43131_forget(c);
	if (recovers >= 3 && !live_off) {
		live_off = 1;
		cs43131_tr("live reload off");
	}
	ret = __cs43131_devid();
	if (ret) {
		fails++;
		printk(KERN_ERR "[CS43131] chip failed after reset: %d\n", ret);
	}
	cs43131_bad_update();
	return ret ?: __cs43131_fresh(c, rate);
}

static int __cs43131_drop_chip(struct cs43131_priv *c, int forced, const char *why)
{
	if (!c->powered || (!forced && c->open))
		return 0;
	__cs43131_hp_down(c);
	cs43131_pin(c->pdata->reset_gpio, cs43131_rst_en_level, 0);
	c->powered = 0;
	__cs43131_unknown(c);
	c->amp_on = 0;
	c->set_valid = 0;
	c->fs_set = -1;
	c->up_due = 0;
	c->held = 0;
	cs43131_tr("drop %s", why);
	return 1;
}

static void cs43131_drop_pins(struct cs43131_priv *c, int trylock)
{
	if (aic_mclk_park(trylock)) {
		printk(KERN_ERR "[CS43131] mclk busy, PB02 kept\n");
		cs43131_tr("mclk busy, pb02 kept");
		return;
	}
	if (!(aic_mclk_state() & 2)) {
		printk(KERN_ERR "[CS43131] invariant: PB02 0 with MCLK not parked\n");
		cs43131_tr("invariant pb02 0 not parked");
	}
	cs43131_pin(c->pdata->power_gpio, cs43131_pwr_en_level, 0);
	c->dropped_at = ktime_get();
}

static void cs43131_drop(struct cs43131_priv *c, int forced, const char *why)
{
	int dropped;

	mutex_lock(&c->reg_mutex);
	dropped = __cs43131_drop_chip(c, forced, why);
	mutex_unlock(&c->reg_mutex);
	if (dropped)
		cs43131_drop_pins(c, 0);
}

static void cs43131_idle_fn(struct work_struct *work)
{
	struct cs43131_priv *c = g_cs43131;

	if (!c)
		return;
	mutex_lock(&cs43131_drop_mutex);
	cs43131_drop(c, 0, "idle");
	mutex_unlock(&cs43131_drop_mutex);
}

static void cs43131_idle_arm(struct cs43131_priv *c)
{
	int ms = READ_ONCE(idle_ms);

	if (ms > 0 && c->powered && !c->open)
		mod_delayed_work(cs43131_wq, &cs43131_idle_work, msecs_to_jiffies(ms));
}

static int cs43131_hpd_fn(void *data)
{
	struct cs43131_priv *c = data;
	u8 st, last = 0xff;
	int ret;

	do {
		mutex_lock(&c->reg_mutex);
		ret = __cs43131_read_reg(CS43131_HP_STATUS, &st);
		mutex_unlock(&c->reg_mutex);
		if (!ret && st != last) {
			cs43131_tr("hp status %#x at %llu ns", st, ktime_get_ns());
			last = st;
		}
		usleep_range(2000, 2100);
	} while (!kthread_should_stop());
	return 0;
}

static void cs43131_hpd_start(struct cs43131_priv *c)
{
	struct task_struct *t;
	int ret;

	if (!READ_ONCE(hpdetect_probe))
		return;
	mutex_lock(&cs43131_hpd_lock);
	if (!cs43131_hpd) {
		mutex_lock(&c->reg_mutex);
		ret = cs43131_i2c_write(CS43131_HP_DETECT, CS43131_HPDETECT_ON);
		mutex_unlock(&c->reg_mutex);
		t = ret ? NULL : kthread_run(cs43131_hpd_fn, c, "cs43131-hpd");
		if (t && !IS_ERR(t))
			cs43131_hpd = t;
	}
	mutex_unlock(&cs43131_hpd_lock);
}

static void cs43131_hpd_stop(void)
{
	mutex_lock(&cs43131_hpd_lock);
	if (cs43131_hpd) {
		kthread_stop(cs43131_hpd);
		cs43131_hpd = NULL;
	}
	mutex_unlock(&cs43131_hpd_lock);
}

static void cs43131_op_clock_on(void)
{
	struct cs43131_priv *c = g_cs43131;

	if (!c)
		return;
	mutex_lock(&c->reg_mutex);
	c->clocked = 1;
	mutex_unlock(&c->reg_mutex);
	cs43131_hpd_start(c);
}

static void cs43131_op_mute(void)
{
	struct cs43131_priv *c = g_cs43131;

	if (!c)
		return;
	cancel_work_sync(&cs43131_paths_work);
	mutex_lock(&c->reg_mutex);
	if (c->powered)
		__cs43131_mute_paths(1);
	c->lingering = 1;
	cs43131_tr("linger start");
	mutex_unlock(&c->reg_mutex);
}

static void cs43131_amp_up_work(struct work_struct *work)
{
	struct cs43131_priv *c = g_cs43131;

	if (!c)
		return;
	mutex_lock(&c->reg_mutex);
	if (c->up_due && c->powered && c->clocked && !c->amp_on && !__cs43131_hp_up()) {
		c->amp_on = 1;
		c->up_due = 0;
		cs43131_tr("amp up after start");
	}
	mutex_unlock(&c->reg_mutex);
}

static void cs43131_op_wake(void)
{
	queue_work(cs43131_wq, &cs43131_up_work);
}

static int __cs43131_asp_read(struct cs43131_priv *c, u8 *st)
{
	int ret;

	mutex_unlock(&c->reg_mutex);
	msleep(*st ? 10 : 20);
	mutex_lock(&c->reg_mutex);
	ret = __cs43131_read_reg(CS43131_INT_STATUS_2, st);
	return ret ? 0 : *st & READ_ONCE(asp_bits) & CS43131_ASP_BITS;
}

static void cs43131_open_paths_work(struct work_struct *work)
{
	struct cs43131_priv *c = g_cs43131;
	u8 a = 0, b;
	int check, rec = 0;

	if (!c)
		return;
	mutex_lock(&c->reg_mutex);
	check = c->asp_due;
	c->asp_due = 0;
	if (check && READ_ONCE(asp_check)) {
		check = 0;
		if (__cs43131_asp_read(c, &a)) {
			b = a;
			rec = __cs43131_asp_read(c, &b) & a;
		}
	}
	if (!rec && c->powered && c->clocked && c->amp_on && !c->mute_held && !c->nos_busy) {
		cs43131_is5(" at unmute");
		__cs43131_mute_paths(0);
		cs43131_asp_unmute();
		cs43131_tr("%s", c->lingering ? "resume, unmute" : "unmute");
	} else if (c->mute_held) {
		cs43131_tr("mute held");
	}
	if (check && !__cs43131_read_reg(CS43131_INT_STATUS_2, &a))
		cs43131_tr("asp %#x", a);
	c->lingering = 0;
	if (!rec)
		WRITE_ONCE(c->paths_settled, c->paths_settled + 1);
	mutex_unlock(&c->reg_mutex);
	cs43131_asp_late(c);
	if (!rec)
		return;
	mutex_lock(&cs43131_drop_mutex);
	mutex_lock(&c->reg_mutex);
	if (c->open && c->powered)
		__cs43131_recover(c, "asp", params_rate(&c->params));
	WRITE_ONCE(c->paths_settled, c->paths_settled + 1);
	mutex_unlock(&c->reg_mutex);
	mutex_unlock(&cs43131_drop_mutex);
	queue_work(cs43131_wq, &cs43131_up_work);
	queue_work(cs43131_wq, &cs43131_paths_work);
}

static void cs43131_op_unmute(void)
{
	queue_work(cs43131_wq, &cs43131_paths_work);
}

static void __cs43131_quiet(struct cs43131_priv *c)
{
	c->clocked = 0;
	if (c->powered && c->amp_on) {
		c->mute_ok = !__cs43131_mute_paths(1);
		msleep(c->dsd_live ? CS43131_DSD_MUTE_MS :
		       c->szc == 2 ? CS43131_RAMP_MUTE_MS : CS43131_PCM_MUTE_MS);
		if (live_off)
			__cs43131_hp_down(c);
		else
			cs43131_tr("quiet, hp live");
		c->quiet_at = ktime_get();
	}
	if (c->lingering)
		cs43131_tr("end");
	c->lingering = 0;
}

static void cs43131_op_quiet(void)
{
	struct cs43131_priv *c = g_cs43131;

	if (!c)
		return;
	cs43131_hpd_stop();
	cancel_work_sync(&cs43131_up_work);
	cancel_work_sync(&cs43131_paths_work);
	mutex_lock(&c->reg_mutex);
	__cs43131_quiet(c);
	mutex_unlock(&c->reg_mutex);
}

static bool cs43131_op_linger_ok(void)
{
	struct cs43131_priv *c = g_cs43131;
	bool ok;

	if (!c)
		return false;
	mutex_lock(&c->reg_mutex);
	ok = !c->dsd_live;
	cs43131_tr("linger_ok %d", ok);
	mutex_unlock(&c->reg_mutex);
	return ok;
}

static const struct aic_codec_ops cs43131_ops = {
	.clock_on = cs43131_op_clock_on,
	.mute = cs43131_op_mute,
	.unmute = cs43131_op_unmute,
	.wake = cs43131_op_wake,
	.quiet = cs43131_op_quiet,
	.linger_ok = cs43131_op_linger_ok,
};

int cs43131_port_power(int on)
{
	struct cs43131_priv *c = g_cs43131;
	int drop = 0;

	if (!c)
		return 0;
	mutex_lock(&cs43131_drop_mutex);
	mutex_lock(&c->reg_mutex);
	c->port_on = on;
	if (on && !c->powered && !c->shut) {
		cs43131_chip_on(c);
		cs43131_idle_arm(c);
	} else if (!on && c->powered && !c->open) {
		drop = 1;
	}
	mutex_unlock(&c->reg_mutex);
	if (drop)
		cs43131_drop(c, 0, "port");
	mutex_unlock(&cs43131_drop_mutex);
	return 0;
}
EXPORT_SYMBOL(cs43131_port_power);

static int cs43131_vol_left_get(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	ucontrol->value.integer.value[0] = user_volume_left;
	return 0;
}

static int cs43131_vol_right_get(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	ucontrol->value.integer.value[0] = user_volume_right;
	return 0;
}

static int cs43131_vol_left_put(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	struct cs43131_priv *c = g_cs43131;
	long v = ucontrol->value.integer.value[0];
	int ret = 0, changed;

	if (v < 0 || v > 255)
		return -EINVAL;
	mutex_lock(&c->reg_mutex);
	if (v != user_volume_left || vol_dirty_left) {
		changed = v != user_volume_left;
		user_volume_left = v;
		ret = __cs43131_write_vol(1, v);
		vol_dirty_left = !!ret;
		if (ret && c->powered)
			__cs43131_fail_mute(c);
		else
			ret = changed;
	}
	mutex_unlock(&c->reg_mutex);
	return ret;
}

static int cs43131_vol_right_put(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	struct cs43131_priv *c = g_cs43131;
	long v = ucontrol->value.integer.value[0];
	int ret = 0, changed;

	if (v < 0 || v > 255)
		return -EINVAL;
	mutex_lock(&c->reg_mutex);
	if (v != user_volume_right || vol_dirty_right) {
		changed = v != user_volume_right;
		user_volume_right = v;
		ret = __cs43131_write_vol(0, v);
		vol_dirty_right = !!ret;
		if (ret && c->powered)
			__cs43131_fail_mute(c);
		else
			ret = changed;
	}
	mutex_unlock(&c->reg_mutex);
	return ret;
}

static int cs43131_settled_info(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_info *uinfo)
{
	uinfo->type = SNDRV_CTL_ELEM_TYPE_INTEGER;
	uinfo->count = 1;
	uinfo->value.integer.min = 0;
	uinfo->value.integer.max = 0x7fffffff;
	return 0;
}

static int cs43131_settled_get(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	struct cs43131_priv *c = g_cs43131;

	ucontrol->value.integer.value[0] = c ? READ_ONCE(c->paths_settled) & 0x7fffffff : 0;
	return 0;
}

static int cs43131_mute_get(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	ucontrol->value.integer.value[0] = g_cs43131->mute_held;
	return 0;
}

static int cs43131_mute_put(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	struct cs43131_priv *c = g_cs43131;
	int on = !!ucontrol->value.integer.value[0];

	mutex_lock(&c->reg_mutex);
	c->mute_held = on;
	if (on && c->powered) {
		__cs43131_mute_paths(1);
		cs43131_tr("mute held");
	} else if (!on && c->amp_on && c->clocked && !c->lingering && !c->nos_busy) {
		__cs43131_mute_paths(0);
	}
	mutex_unlock(&c->reg_mutex);
	return 0;
}

static int cs43131_digital_filter_get(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	ucontrol->value.integer.value[0] = filter_value >> 6;
	return 0;
}

static int cs43131_digital_filter_put(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	unsigned long v = ucontrol->value.integer.value[0];

	if (v >= 4)
		v = 0;
	mutex_lock(&g_cs43131->reg_mutex);
	filter_value = (v << 6) | 0x02;
	if (!nos_enable)
		__cs43131_set_pcm_filter(filter_value);
	mutex_unlock(&g_cs43131->reg_mutex);
	return 0;
}

static int cs43131_soft_mute_get(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	ucontrol->value.integer.value[0] = soft_mute;
	return 0;
}

static int cs43131_soft_mute_put(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	int v = !!ucontrol->value.integer.value[0];

	if (v == soft_mute)
		return 0;
	soft_mute = v;
	return 1;
}

static int cs43131_nos_en_get(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	ucontrol->value.integer.value[0] = nos_enable;
	return 0;
}

static int cs43131_nos_en_put(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	struct cs43131_priv *c = g_cs43131;
	unsigned long v = ucontrol->value.integer.value[0];
	int live;

	if (v >= 2)
		v = 0;
	mutex_lock(&c->reg_mutex);
	live = c->powered && c->amp_on && c->clocked && !c->mute_held && !c->lingering;
	if (live) {
		c->nos_busy = 1;
		__cs43131_mute_paths(1);
	}
	mutex_unlock(&c->reg_mutex);
	if (live)
		msleep(CS43131_NOS_MUTE_MS);
	mutex_lock(&c->reg_mutex);
	__cs43131_set_pcm_filter(v ? 0x22 : filter_value);
	nos_enable = v;
	if (live) {
		c->nos_busy = 0;
		if (c->amp_on && c->clocked && !c->mute_held && !c->lingering)
			__cs43131_mute_paths(0);
	}
	mutex_unlock(&c->reg_mutex);
	return 0;
}

static int cs43131_dop_req_get(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	ucontrol->value.integer.value[0] = READ_ONCE(g_cs43131->dop_req);
	return 0;
}

static int cs43131_dop_req_put(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	int v = !!ucontrol->value.integer.value[0];

	if (v == READ_ONCE(g_cs43131->dop_req))
		return 0;
	WRITE_ONCE(g_cs43131->dop_req, v);
	return 1;
}

static int cs43131_fs_get(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	ucontrol->value.integer.value[0] = READ_ONCE(fs_want);
	return 0;
}

static int cs43131_fs_put(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	long v = ucontrol->value.integer.value[0];

	if (v < 0 || v > 3 || v == 2)
		return -EINVAL;
	WRITE_ONCE(fs_want, v);
	return 0;
}

static int cs43131_dre_get(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	ucontrol->value.integer.value[0] = dre_want;
	return 0;
}

static int cs43131_dre_put(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	struct cs43131_priv *c = g_cs43131;
	int v = !!ucontrol->value.integer.value[0], same;

	mutex_lock(&c->reg_mutex);
	same = v == dre_want;
	dre_want = v;
	if (!c->powered || c->shut)
		c->dre.valid = 0;
	else if (codec_put_skip(&c->dre, same, cs43131_now(), cs43131_cap()))
		cs43131_skip_dre(v);
	else if (__cs43131_dre(c, v))
		printk(KERN_ERR "[CS43131] dre write failed\n");
	mutex_unlock(&c->reg_mutex);
	return 0;
}

static const struct snd_kcontrol_new cs43131_snd_controls[] = {
	SOC_SINGLE_EXT("Left Playback Volume", 0, 0, 255, 0, cs43131_vol_left_get, cs43131_vol_left_put),
	SOC_SINGLE_EXT("Right Playback Volume", 0, 0, 255, 0, cs43131_vol_right_get, cs43131_vol_right_put),
	SOC_SINGLE_EXT("Mute Output", 0, 0, 1, 0, cs43131_mute_get, cs43131_mute_put),
	SOC_SINGLE_EXT("Digital Filter", 0, 0, 4, 0, cs43131_digital_filter_get, cs43131_digital_filter_put),
	SOC_SINGLE_EXT("NOS_EN", 0, 0, 1, 0, cs43131_nos_en_get, cs43131_nos_en_put),
	SOC_SINGLE_EXT("Soft Mute", 0, 0, 1, 0, cs43131_soft_mute_get, cs43131_soft_mute_put),
	SOC_SINGLE_EXT("DOP_EN", 0, 0, 1, 0, cs43131_dop_req_get, cs43131_dop_req_put),
	SOC_SINGLE_EXT("DRE_EN", 0, 0, 1, 0, cs43131_dre_get, cs43131_dre_put),
	SOC_SINGLE_EXT("Output Full Scale", 0, 0, 3, 0, cs43131_fs_get, cs43131_fs_put),
	{
		.iface = SNDRV_CTL_ELEM_IFACE_MIXER,
		.name = "PATHS_SETTLED",
		.access = SNDRV_CTL_ELEM_ACCESS_READ | SNDRV_CTL_ELEM_ACCESS_VOLATILE,
		.info = cs43131_settled_info,
		.get = cs43131_settled_get,
	},
};

static int cs43131_dai_hw_params(struct snd_pcm_substream *substream, struct snd_pcm_hw_params *params,
				 struct snd_soc_dai *dai)
{
	struct cs43131_priv *c = g_cs43131;
	unsigned int rate = params_rate(params);
	int fam44 = cs43131_fam44(rate), famchg, dop = READ_ONCE(c->dop_req);

	mutex_lock(&c->reg_mutex);
	if (dop && rate > 352800) {
		mutex_unlock(&c->reg_mutex);
		return -EINVAL;
	}
	memcpy(&c->params, params, sizeof(*params));
	c->dsd_en = dop && (rate == 176400 || rate == 352800);
	cs43131_tr("dsd_en %d at %u", c->dsd_en, rate);
	famchg = c->amp_on && c->set_valid && fam44 != c->set_fam44;
	if (c->amp_on && c->set_valid && READ_ONCE(dop_cycle) && c->dsd_en != c->set_dsd)
		__cs43131_hp_down(c);
	if (famchg) {
		__cs43131_mute_paths(1);
		cs43131_tr("family front");
	}
	mutex_unlock(&c->reg_mutex);
	return 0;
}

static int cs43131_dai_startup(struct snd_pcm_substream *substream, struct snd_soc_dai *dai)
{
	struct cs43131_priv *c = snd_soc_codec_get_drvdata(dai->codec);
	int ret = 0;

	cancel_delayed_work_sync(&cs43131_idle_work);
	mutex_lock(&cs43131_drop_mutex);
	mutex_lock(&c->reg_mutex);
	if (c->shut) {
		ret = -ENODEV;
	} else {
		if (!c->powered)
			cs43131_chip_on(c);
		c->open = 1;
		c->stream_recovered = 0;
		__cs43131_latch_fs(c);
		opens++;
	}
	mutex_unlock(&c->reg_mutex);
	mutex_unlock(&cs43131_drop_mutex);
	return ret;
}

static void cs43131_dai_shutdown(struct snd_pcm_substream *substream, struct snd_soc_dai *dai)
{
	struct cs43131_priv *c = snd_soc_codec_get_drvdata(dai->codec);
	int drop = 0;

	cs43131_hpd_stop();
	cancel_work_sync(&cs43131_up_work);
	cancel_work_sync(&cs43131_paths_work);
	mutex_lock(&cs43131_drop_mutex);
	mutex_lock(&c->reg_mutex);
	c->open = 0;
	c->clocked = 0;
	c->up_due = 0;
	c->asp_due = 0;
	if (c->powered && c->mute_ok && !c->stream_recovered)
		clean_closes++;
	c->stream_recovered = 0;
	drop = !c->port_on;
	mutex_unlock(&c->reg_mutex);
	if (drop)
		cs43131_drop(c, 0, "port");
	else
		cs43131_idle_arm(c);
	mutex_unlock(&cs43131_drop_mutex);
}

static int __cs43131_gain(struct cs43131_priv *c, unsigned int rate)
{
	s64 gap = ktime_ms_delta(ktime_get(), c->quiet_at), us = 0;
	u8 hp, ch, pw;
	int done, ret;

	__cs43131_mute_paths(1);
	if (gap < CS43131_FS_GAP_MS) {
		mutex_unlock(&c->reg_mutex);
		msleep(CS43131_FS_GAP_MS - gap);
		mutex_lock(&c->reg_mutex);
		if (c->shut)
			return 1;
		if (!c->powered || !c->amp_on)
			return 2;
		gap = ktime_ms_delta(ktime_get(), c->quiet_at);
	}
	cs43131_tr("gain gap %lld ms", gap);
	done = __cs43131_pdn_hp(&us);
	if (done < 0)
		return done;
	cs43131_tr("gain pdn %lld us, done %d", us, done);
	if (!done) {
		gain_timeouts++;
		printk(KERN_ERR "[CS43131] gain step: PDN_DONE timed out\n");
	}
	ret = cs43131_i2c_write(CS43131_CLASS_H, cs43131_class_h(fs_latched));
	ret = ret ?: cs43131_i2c_write(CS43131_HP_CTL, cs43131_fs_byte(fs_latched));
	if (!ret && (!c->set_valid || c->set_rate != rate || c->set_dsd != c->dsd_en)) {
		ret = __cs43131_narrow(c, rate, CS43131_SET_ALL);
	} else if (!ret) {
		ret = __cs43131_dre(c, dre_want);
		c->dsd_live = c->dsd_en;
	}
	ret = ret ?: __cs43131_hp_up();
	if (ret)
		return ret;
	if (__cs43131_read_reg(CS43131_HP_CTL, &hp) || __cs43131_read_reg(CS43131_CLASS_H, &ch) ||
	    __cs43131_read_reg(CS43131_POWER, &pw))
		return -EIO;
	cs43131_tr("gain fs %d: %#x %#x power %#x", fs_latched, hp, ch, pw);
	if (hp == cs43131_fs_byte(fs_latched) && ch == cs43131_class_h(fs_latched) && pw == CS43131_IFACE_UP) {
		c->fs_set = fs_latched;
	} else if (++c->fs_try < 2) {
		printk(KERN_ERR "[CS43131] gain readback %#x %#x %#x\n", hp, ch, pw);
	} else {
		printk(KERN_ERR "[CS43131] gain stuck at %d\n", fs_latched);
		c->fs_set = fs_latched;
	}
	return 0;
}

static void cs43131_prep_read(struct cs43131_prep *p, struct cs43131_priv *c, unsigned int rate)
{
	p->shut = c->shut;
	p->warm = cs43131_warm_trim();
	p->valid = c->set_valid;
	p->same = c->set_rate == rate && c->set_dsd == c->dsd_en;
	p->amp_on = c->amp_on;
	p->fs_ok = c->fs_set == fs_latched;
	p->up_due = c->up_due;
}

static int __cs43131_power_ok(struct cs43131_priv *c)
{
	u8 st;
	int ret = __cs43131_read_reg(CS43131_POWER, &st);

	if (!ret && st != (c->amp_on ? CS43131_IFACE_UP : CS43131_IFACE_DOWN))
		ret = -EIO;
	return ret;
}

static int cs43131_dai_prepare(struct snd_pcm_substream *substream, struct snd_soc_dai *dai)
{
	struct cs43131_priv *c = g_cs43131;
	struct cs43131_prep p = { 0 };
	const char *why = "devid";
	unsigned int rate;
	u8 st;
	int ret, load, reload = 0;

	cancel_work_sync(&cs43131_up_work);
	cancel_work_sync(&cs43131_paths_work);
	mutex_lock(&cs43131_drop_mutex);
	mutex_lock(&c->reg_mutex);
	cs43131_prep_begin();
	cs43131_dev_begin();
	c->szc = READ_ONCE(pcm_szc) == 2 ? 2 : 1;
	rate = params_rate(&c->params);
	c->asp_due = 0;
	c->rate_wrote = 0;
	c->slots = 0;
	p.shut = c->shut;
	if (p.shut)
		goto out;
	if (c->open && !c->powered)
		cs43131_chip_on(c);
	cs43131_prep_read(&p, c, rate);
	load = cs43131_prep_pick(&p);
	cs43131_rate_kind(load);
	if (load == CS43131_LOAD_TRIM) {
		why = "power";
		ret = __cs43131_power_ok(c);
		if (ret)
			goto fail;
		why = "write";
		ret = __cs43131_mute_paths(1);
		if (!ret && !c->dre.valid)
			ret = __cs43131_dre(c, dre_want);
		if (ret)
			goto fail;
		c->dsd_live = c->dsd_en;
		cs43131_tr("table trimmed");
		goto clear;
	}
	if (cs43131_prep_devid(load)) {
		ret = __cs43131_devid();
		if (ret)
			goto fail;
	}
	if (load == CS43131_LOAD_GAIN) {
		why = "gain";
		ret = __cs43131_gain(c, rate);
		if (ret == 1) {
			p.shut = c->shut;
			goto out;
		}
		if (ret < 0)
			goto fail;
		if (!ret) {
			reload = 1;
			goto power;
		}
		cs43131_prep_read(&p, c, rate);
		load = cs43131_prep_load(&p);
		cs43131_rate_kind(load);
	}
	why = "write";
	if (load == CS43131_LOAD_FRESH) {
		ret = __cs43131_fresh(c, rate);
		reload = 1;
	} else if (load == CS43131_LOAD_NARROW) {
		ret = __cs43131_narrow(c, rate, __cs43131_pick(c, rate));
		if (!ret)
			__cs43131_pulse_after(c);
		reload = 1;
	} else {
		ret = __cs43131_mute_paths(1);
		ret = ret ?: __cs43131_dre(c, dre_want);
		c->dsd_live = c->dsd_en;
		cs43131_tr("table skipped");
	}
	if (ret)
		goto fail;
power:
	why = "power";
	ret = __cs43131_power_ok(c);
	if (ret)
		goto fail;
	c->asp_due = reload;
	goto clear;
fail:
	__cs43131_unknown(c);
	p.answers = !cs43131_nak(__cs43131_devid());
	if (cs43131_prep_drop(&p, why, ret))
		__cs43131_hp_down(c);
	if (!p.valid)
		__cs43131_forget(c);
clear:
	if (cs43131_status_due()) {
		__cs43131_read_reg(CS43131_INT_STATUS_1, &st);
		__cs43131_read_reg(CS43131_INT_STATUS_2, &st);
		__cs43131_read_reg(CS43131_INT_STATUS_5, &st);
	} else if (c->rate_wrote) {
		c->slots += 3;
	}
out:
	__cs43131_hold(c);
	cs43131_rate_stop();
	ret = cs43131_prep_ret(&p);
	if (ret)
		printk(KERN_ERR "[CS43131] prepare failed at %s: %d\n", p.why, ret);
	cs43131_prep_end();
	mutex_unlock(&c->reg_mutex);
	mutex_unlock(&cs43131_drop_mutex);
	cs43131_rate_line();
	return ret;
}

static int cs43131_dai_set_sysclk(struct snd_soc_dai *dai, int clk_id, unsigned int freq, int dir)
{
	return 0;
}

static int cs43131_dai_set_fmt(struct snd_soc_dai *dai, unsigned int fmt)
{
	return 0;
}

static int cs43131_dai_digital_mute(struct snd_soc_dai *dai, int mute)
{
	return 0;
}

static int cs43131_dai_trigger(struct snd_pcm_substream *substream, int cmd, struct snd_soc_dai *dai)
{
	return 0;
}

static const struct snd_soc_dai_ops cs43131_dai_drv_ops = {
	.set_sysclk = cs43131_dai_set_sysclk,
	.set_fmt = cs43131_dai_set_fmt,
	.digital_mute = cs43131_dai_digital_mute,
	.startup = cs43131_dai_startup,
	.shutdown = cs43131_dai_shutdown,
	.hw_params = cs43131_dai_hw_params,
	.prepare = cs43131_dai_prepare,
	.trigger = cs43131_dai_trigger,
};

#define CS43131_RATES	(SNDRV_PCM_RATE_44100 | SNDRV_PCM_RATE_48000 | SNDRV_PCM_RATE_88200 | \
			 SNDRV_PCM_RATE_96000 | SNDRV_PCM_RATE_176400 | SNDRV_PCM_RATE_192000 | \
			 SNDRV_PCM_RATE_352800 | SNDRV_PCM_RATE_384000)

static struct snd_soc_dai_driver cs43131_dai_drv = {
	.name = "cs43131-hifi",
	.ops = &cs43131_dai_drv_ops,
	.playback = {
		.stream_name = "Playback",
		.formats = SNDRV_PCM_FMTBIT_S16_LE | SNDRV_PCM_FMTBIT_S24_LE | SNDRV_PCM_FMTBIT_S32_LE,
		.rates = CS43131_RATES,
		.channels_min = 1,
		.channels_max = 2,
	},
};

static int cs43131_codec_probe(struct snd_soc_codec *codec)
{
	return 0;
}

static int cs43131_codec_remove(struct snd_soc_codec *codec)
{
	return 0;
}

static int cs43131_codec_suspend(struct snd_soc_codec *codec)
{
	struct cs43131_priv *c = g_cs43131;

	if (!c)
		return 0;
	cancel_delayed_work_sync(&cs43131_idle_work);
	mutex_lock(&cs43131_drop_mutex);
	cs43131_drop(c, 1, "suspend");
	mutex_unlock(&cs43131_drop_mutex);
	cs43131_tr("codec suspend drop");
	return 0;
}

static int cs43131_codec_resume(struct snd_soc_codec *codec)
{
	return 0;
}

static int cs43131_codec_set_bias_level(struct snd_soc_codec *codec, enum snd_soc_bias_level level)
{
	return 0;
}

static struct snd_soc_codec_driver cs43131_codec_drv = {
	.probe = cs43131_codec_probe,
	.remove = cs43131_codec_remove,
	.suspend = cs43131_codec_suspend,
	.resume = cs43131_codec_resume,
	.set_bias_level = cs43131_codec_set_bias_level,
	.component_driver = {
		.controls = cs43131_snd_controls,
		.num_controls = ARRAY_SIZE(cs43131_snd_controls),
	},
};

static int cs43131_reboot(struct notifier_block *nb, unsigned long action, void *data)
{
	struct cs43131_priv *c = g_cs43131;
	int i, got = 0, dropped = 0;

	if (!c)
		return NOTIFY_DONE;
	for (i = 0; i < CS43131_REBOOT_MS / 10; i++) {
		if (!got)
			got = mutex_trylock(&cs43131_drop_mutex);
		if (got && mutex_trylock(&c->reg_mutex)) {
			c->shut = 1;
			dropped = __cs43131_drop_chip(c, 1, "reboot");
			mutex_unlock(&c->reg_mutex);
			if (dropped)
				cs43131_drop_pins(c, 1);
			mutex_unlock(&cs43131_drop_mutex);
			return NOTIFY_DONE;
		}
		msleep(10);
	}
	if (got)
		mutex_unlock(&cs43131_drop_mutex);
	WRITE_ONCE(c->shut, 1);
	cs43131_pin(c->pdata->reset_gpio, cs43131_rst_en_level, 0);
	if (!aic_mclk_park(true))
		cs43131_pin(c->pdata->power_gpio, cs43131_pwr_en_level, 0);
	pr_info("cs43131: reboot drop forced\n");
	return NOTIFY_DONE;
}

static struct notifier_block cs43131_reboot_nb = {
	.notifier_call = cs43131_reboot,
};

static ssize_t sys_set_reg_val(struct device *dev, struct device_attribute *attr,
			       const char *buf, size_t count)
{
	struct cs43131_priv *c = g_cs43131;
	struct cs43131_rec *r;
	char cmd[12];
	unsigned int reg, n, i;
	u8 data;
	int ret = 0;

	if (sscanf(buf, "%11s %x %x\n", cmd, &reg, &n) != 3)
		return -EINVAL;

	mutex_lock(&c->reg_mutex);
	if (!strncmp(cmd, "r", 1)) {
		for (i = 0; i < min(n, 64u) && c->powered; i++, reg++)
			if (!__cs43131_read_reg(reg, &data))
				printk(KERN_INFO "[CS43131] reg %#x = %#x\n", reg, data);
	} else if (!strncmp(cmd, "w", 1) && n > 0xff) {
		ret = -EINVAL;
	} else if (!strncmp(cmd, "w", 1)) {
		ret = cs43131_i2c_write(reg, n);
		r = __cs43131_rec(c, reg);
		if (r)
			r->core.valid = 0;
		if (reg == CS43131_DRE_EN || reg == CS43131_DRE_CFG)
			c->dre.valid = 0;
		if (reg == CS43131_ASP_RATE || reg == CS43131_ASP_SIZE || reg == CS43131_DSD_PATH_2)
			c->set_valid = 0;
		if (reg == CS43131_PCM_VOL_A || reg == CS43131_DSD_VOL_A)
			vol_dirty_left = 1;
		if (reg == CS43131_PCM_VOL_B || reg == CS43131_DSD_VOL_B)
			vol_dirty_right = 1;
	}
	mutex_unlock(&c->reg_mutex);
	return ret ?: count;
}

static DEVICE_ATTR(reg_val, 0200, NULL, sys_set_reg_val);

static struct attribute *sys_codec_attributes[] = {
	&dev_attr_reg_val.attr,
	NULL,
};

static const struct attribute_group sys_codec_group = {
	.attrs = sys_codec_attributes,
};

static void cs43131_free_gpios(struct cs43131_pdata *pdata)
{
	if (gpio_is_valid(pdata->reset_gpio))
		gpio_free(pdata->reset_gpio);
	if (gpio_is_valid(pdata->power_gpio))
		gpio_free(pdata->power_gpio);
}

static int cs43131_platform_init(struct cs43131_pdata *pdata)
{
	int ret;

	if (gpio_is_valid(pdata->power_gpio)) {
		ret = gpio_request(pdata->power_gpio, "cs43131 power");
		if (ret < 0) {
			printk("cs43131: power pin %d request failed\n", pdata->power_gpio);
			goto err;
		}
		gpio_direction_output(pdata->power_gpio, !cs43131_pwr_en_level);
	}

	if (gpio_is_valid(pdata->reset_gpio)) {
		ret = gpio_request(pdata->reset_gpio, "cs43131 reset");
		if (ret < 0) {
			printk("cs43131: reset pin %d request failed\n", pdata->reset_gpio);
			if (gpio_is_valid(pdata->power_gpio))
				gpio_free(pdata->power_gpio);
			goto err;
		}
		gpio_direction_output(pdata->reset_gpio, !cs43131_rst_en_level);
	}
	return 0;

err:
	printk("cs43131: pins failed %d\n", ret);
	return ret;
}

static struct cs43131_pdata *cs43131_dt_pdata(struct device *dev)
{
	struct device_node *np = dev->of_node;
	struct cs43131_pdata *pdata;
	enum of_gpio_flags flags;

	pdata = devm_kzalloc(dev, sizeof(*pdata), GFP_KERNEL);
	if (!pdata)
		return NULL;
	pdata->power_gpio = of_get_named_gpio_flags(np, "cs43131,power-gpio", 0, &flags);
	pdata->reset_gpio = of_get_named_gpio_flags(np, "cs43131,reset-gpio", 0, &flags);
	return pdata;
}

static int cs43131_identity(struct i2c_client *client, struct cs43131_pdata *pdata)
{
	u8 id[3] = { 0, 0, 0 };
	int i, ret = 0;

	cs43131_pin(pdata->reset_gpio, cs43131_rst_en_level, 0);
	cs43131_pin(pdata->power_gpio, cs43131_pwr_en_level, 1);
	usleep_range(10000, 10500);
	cs43131_pin(pdata->reset_gpio, cs43131_rst_en_level, 1);
	usleep_range(1500, 2000);
	for (i = 0; i < 3 && !ret; i++)
		ret = cs43131_xfer_read(client, CS43131_DEVID_AB + i, &id[i]);
	cs43131_pin(pdata->reset_gpio, cs43131_rst_en_level, 0);
	cs43131_pin(pdata->power_gpio, cs43131_pwr_en_level, 0);
	if (ret || id[0] != 0x43 || id[1] != 0x13 || (id[2] & 0xf0) != 0x10) {
		printk(KERN_ERR "[CS43131] no CS43131 at %#x: id %02x %02x %02x, %d\n", client->addr, id[0], id[1],
		       id[2], ret);
		return -ENODEV;
	}
	return 0;
}

static int cs43131_i2c_probe(struct i2c_client *client, const struct i2c_device_id *id)
{
	struct device *dev = &client->dev;
	struct cs43131_priv *cs43131;
	struct cs43131_pdata *pdata;
	int ret;

	cs43131 = devm_kzalloc(dev, sizeof(*cs43131), GFP_KERNEL);
	if (!cs43131) {
		ret = -ENOMEM;
		goto err;
	}

	if (dev->of_node) {
		pdata = cs43131_dt_pdata(dev);
		if (!pdata) {
			ret = -ENOMEM;
			goto err;
		}
	} else {
		pdata = dev->platform_data;
	}
	cs43131->pdata = pdata;
	i2c_set_clientdata(client, cs43131);

	ret = cs43131_platform_init(pdata);
	if (ret < 0)
		goto err_free;
	ret = cs43131_identity(client, pdata);
	if (ret < 0) {
		cs43131_free_gpios(pdata);
		goto err_free;
	}
	cs43131->dropped_at = ktime_get();

	mutex_init(&cs43131->reg_mutex);
	cs43131->szc = 1;
	cs43131->port_on = 1;
	cs43131->clk_val = -1;
	cs43131->fs_set = -1;
	g_cs43131 = cs43131;
	if (sysfs_create_group(&dev->kobj, &sys_codec_group)) {
		printk("[CS43131] sysfs group failed.\n");
		cs43131_free_gpios(pdata);
		ret = -ENOMEM;
		goto err_free;
	}
	this_i2c = client;

	ret = snd_soc_register_codec(dev, &cs43131_codec_drv, &cs43131_dai_drv, 1);
	if (ret < 0) {
		printk("cs43131: codec register failed %d\n", ret);
		sysfs_remove_group(&dev->kobj, &sys_codec_group);
		cs43131_free_gpios(pdata);
		goto err_free;
	}

	aic_codec_ops_set(&cs43131_ops);
	register_reboot_notifier(&cs43131_reboot_nb);
	return 0;

err_free:
	g_cs43131 = NULL;
	this_i2c = NULL;
	i2c_set_clientdata(client, NULL);
	devm_kfree(dev, cs43131);
err:
	printk("cs43131: probe failed %d\n", ret);
	return ret;
}

static int cs43131_i2c_remove(struct i2c_client *client)
{
	struct cs43131_priv *cs43131 = i2c_get_clientdata(client);

	unregister_reboot_notifier(&cs43131_reboot_nb);
	aic_codec_ops_set(NULL);
	cancel_delayed_work_sync(&cs43131_idle_work);
	cancel_work_sync(&cs43131_up_work);
	cancel_work_sync(&cs43131_paths_work);
	cs43131_hpd_stop();
	mutex_lock(&cs43131_drop_mutex);
	cs43131_drop(cs43131, 1, "remove");
	mutex_unlock(&cs43131_drop_mutex);
	snd_soc_unregister_codec(&client->dev);
	sysfs_remove_group(&client->dev.kobj, &sys_codec_group);
	cs43131_free_gpios(cs43131->pdata);
	g_cs43131 = NULL;
	devm_kfree(&client->dev, cs43131);
	i2c_set_clientdata(client, NULL);
	this_i2c = NULL;
	return 0;
}

static const struct i2c_device_id cs43131_i2c_id[] = {
	{ "cs43131", 0 },
	{ }
};
MODULE_DEVICE_TABLE(i2c, cs43131_i2c_id);

static struct i2c_driver cs43131_i2c_driver = {
	.driver = {
		.name = "cs43131",
		.owner = THIS_MODULE,
	},
	.probe = cs43131_i2c_probe,
	.remove = cs43131_i2c_remove,
	.id_table = cs43131_i2c_id,
};

static int __init cs43131_init(void)
{
	int ret;

	cs43131_data.reset_gpio = cs43131_rst_gpio;
	cs43131_data.power_gpio = cs43131_pwr_gpio;
	INIT_WORK(&cs43131_up_work, cs43131_amp_up_work);
	INIT_WORK(&cs43131_paths_work, cs43131_open_paths_work);
	INIT_DELAYED_WORK(&cs43131_idle_work, cs43131_idle_fn);
	cs43131_wq = alloc_ordered_workqueue("cs43131", WQ_FREEZABLE);
	if (!cs43131_wq)
		return -ENOMEM;

	ret = i2c_add_driver(&cs43131_i2c_driver);
	if (ret) {
		printk(KERN_ERR "cs43131: i2c driver register failed %d\n", ret);
		destroy_workqueue(cs43131_wq);
		return ret;
	}

	cs43131_i2c_dev = i2c_register_device(&cs43131_board_info, cs43131_i2c_bus_num);
	if (!cs43131_i2c_dev) {
		printk(KERN_ERR "cs43131: i2c device register failed\n");
		i2c_del_driver(&cs43131_i2c_driver);
		destroy_workqueue(cs43131_wq);
		return -EINVAL;
	}
	return 0;
}
module_init(cs43131_init);

static void __exit cs43131_exit(void)
{
	i2c_unregister_device(cs43131_i2c_dev);
	i2c_del_driver(&cs43131_i2c_driver);
	destroy_workqueue(cs43131_wq);
}
module_exit(cs43131_exit);

MODULE_DESCRIPTION("CS43131 DAC of the HiBy R1");
MODULE_AUTHOR("Mattia D'Oronzo <doronzomattia26@icloud.com>");
MODULE_LICENSE("GPL");
