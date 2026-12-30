// SPDX-License-Identifier: GPL-2.0
// Changed for funeOS by seilent, 2026
//
// codec_cs43198_dual -- the two Cirrus Logic CS43198 DACs of the HiBy R3 Pro
// II as one ASoC codec, "cs43198-hifi" on cs43198.3-0030.
//
// A drop-in replacement for the vendor module of the same name, with the same
// parameters (the stock codec_cs43198_dual.sh passes them):
//
//   cs43198_i2c_bus_num   I2C bus of the two DACs
//   cs43198_rst_gpio      reset of both DACs, active low (-1: none)
//   cs43198_pwr_gpio      power of both DACs, active high (-1: none)
//   cs43198_*_en_level, cs43198_mute_gpio, cs43198_po_sel_gpio   not read
//
// Write-only sysfs files on the I2C device:
//   write_reg_val    "REG VAL" in hex: write VAL to REG on both DACs
//   reg_val          "w REG VAL": the same; "r REG N": read N registers of
//                    the right DAC, the values are not reported
//   write_lr_flag    "right" or anything else; not read
//
// Loaded after utils.ko, which provides i2c_register_device() and the pin
// parameters.

#include <linux/delay.h>
#include <linux/device.h>
#include <linux/gpio.h>
#include <linux/hrtimer.h>
#include <linux/i2c.h>
#include <linux/kernel.h>
#include <linux/ktime.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/mutex.h>
#include <linux/of_gpio.h>
#include <linux/sched.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <sound/pcm_params.h>
#include <sound/soc.h>
#include "cs43198_trim.h"

// Exported by utils.ko.
extern const struct kernel_param_ops param_gpio_ops;
extern struct i2c_client *i2c_register_device(struct i2c_board_info *info, int busnum);

#define CS43198_ADDR_RIGHT	0x30
#define CS43198_ADDR_LEFT	0x33

#define CS43198_CLK_CTL		0x010006
#define CS43198_ASP_RATE	0x01000b
#define CS43198_POWER		0x020000
#define CS43198_DSD_PATH_2	0x070004
#define CS43198_DSD_PATH_3	0x070006
#define CS43198_PCM_PATH_2	0x090004
#define CS43198_DSD_VOL_B	0x070000
#define CS43198_DSD_VOL_A	0x070001
#define CS43198_PCM_FILTER	0x090000
#define CS43198_PCM_VOL_B	0x090001
#define CS43198_PCM_VOL_A	0x090002
#define CS43198_HP_CTL		0x080000
#define CS43198_INT_STATUS	0x0f0000
#define CS43198_ASP_STATUS	0x0f0001
#define CS43198_DSD_STATUS	0x0f0004

#define CS43198_PDN_HP		0x10
#define CS43198_PDN_IFACE	0xe0
#define CS43198_PDN_DONE	0x01
#define CS43198_PDN_MS		72
#define CS43198_SLACK_US	50

#define CS43198_REG_END		0xffffff

struct cs43198_reg {
	unsigned int reg;
	unsigned int val;
};

struct cs43198_pdata {
	int reset_gpio;
	int power_gpio;
};

struct cs43198_priv {
	struct cs43198_pdata *pdata;
	struct mutex reg_mutex;
	struct snd_pcm_hw_params params;
	int dsd_en;
	int powered;
	int card_rail;
	int rail;
	int loaded;
	int clocked;
	struct cs43198_rec rec;
};

struct cs43198_slot {
	ktime_t t0;
	ktime_t at;
	u16 addr;
	u8 vol;
	int sent;
};

static int cs43198_i2c_bus_num = -1;
static int cs43198_pwr_gpio = -1;
static int cs43198_pwr_en_level = 1;
static int cs43198_rst_gpio = -1;
static int cs43198_rst_en_level;
static int cs43198_mute_gpio = -1;
static int cs43198_mute_en_level = 1;
static int cs43198_po_sel_gpio = -1;
static int cs43198_po_sel_en_level;
static int antipop_trace;

module_param(cs43198_i2c_bus_num, int, 0644);
module_param_cb(cs43198_pwr_gpio, &param_gpio_ops, &cs43198_pwr_gpio, 0644);
module_param(cs43198_pwr_en_level, int, 0644);
module_param_cb(cs43198_rst_gpio, &param_gpio_ops, &cs43198_rst_gpio, 0644);
module_param(cs43198_rst_en_level, int, 0644);
module_param_cb(cs43198_mute_gpio, &param_gpio_ops, &cs43198_mute_gpio, 0644);
module_param(cs43198_mute_en_level, int, 0644);
module_param_cb(cs43198_po_sel_gpio, &param_gpio_ops, &cs43198_po_sel_gpio, 0644);
module_param(cs43198_po_sel_en_level, int, 0644);
module_param(antipop_trace, int, 0644);

static struct cs43198_pdata cs43198_data = {
	.reset_gpio = -1,
	.power_gpio = -1,
};

static struct i2c_board_info cs43198_board_info = {
	I2C_BOARD_INFO("cs43198", CS43198_ADDR_RIGHT),
	.platform_data = &cs43198_data,
};

static struct i2c_client *cs43198_i2c_dev;
static struct i2c_client *this_i2c;
static struct cs43198_priv *g_cs43198;

static const u16 cs43198_addrs[] = { CS43198_ADDR_RIGHT, CS43198_ADDR_LEFT };

static int lr_flag;
static int nos_enable;
static int dre_enable = 1;
static int mute_output;
static int soft_mute;
static u8 filter_value = 0x02;
static u8 user_volume_left = 0xff;
static u8 user_volume_right = 0xff;
static int vol_dirty_left;
static int vol_dirty_right;
static int fs_set = 3;
static int fs_latched = 3;
static int warm_trim = 1;
static int trims;
static int loads;
static int drops;

module_param(warm_trim, int, 0644);

static int cs43198_count_set(const char *val, const struct kernel_param *kp)
{
	return -EPERM;
}

static const struct kernel_param_ops cs43198_count_ops = {
	.set = cs43198_count_set,
	.get = param_get_int,
};
module_param_cb(trims, &cs43198_count_ops, &trims, 0444);
module_param_cb(loads, &cs43198_count_ops, &loads, 0444);
module_param_cb(drops, &cs43198_count_ops, &drops, 0444);

#ifdef CS43198_DEV
static DEFINE_MUTEX(cs43198_dev_mutex);
#define cs43198_dev_lock()	mutex_lock(&cs43198_dev_mutex)
#define cs43198_dev_unlock()	mutex_unlock(&cs43198_dev_mutex)
static int trim_floor;
static int trim_age = CS43198_TRIM_AGE;
static int codec_trace;
static int trim_verify;
static int fail_next;
static int pcm_at_us = CS43198_PCM_AT_US;
static int dsd_at_us = CS43198_DSD_AT_US;
static int prep_on, prep_n, prep_k;
static u32 prep_wall, prep_max, prep_span;
static u32 prep_at[4][2];
static ktime_t prep_t0;

static int cs43198_dev_set(const char *val, const struct kernel_param *kp)
{
	struct cs43198_priv *c;
	int ret;

	cs43198_dev_lock();
	c = g_cs43198;
	if (c)
		mutex_lock(&c->reg_mutex);
	ret = param_set_int(val, kp);
	if (c)
		mutex_unlock(&c->reg_mutex);
	cs43198_dev_unlock();
	return ret;
}

static const struct kernel_param_ops cs43198_dev_ops = {
	.set = cs43198_dev_set,
	.get = param_get_int,
};
module_param_cb(trim_floor, &cs43198_dev_ops, &trim_floor, 0644);
module_param_cb(trim_age, &cs43198_dev_ops, &trim_age, 0644);
module_param_cb(codec_trace, &cs43198_dev_ops, &codec_trace, 0644);
module_param_cb(trim_verify, &cs43198_dev_ops, &trim_verify, 0644);
module_param_cb(fail_next, &cs43198_dev_ops, &fail_next, 0644);
module_param_cb(pcm_at_us, &cs43198_dev_ops, &pcm_at_us, 0644);
module_param_cb(dsd_at_us, &cs43198_dev_ops, &dsd_at_us, 0644);
#define cs43198_trim_floor()	READ_ONCE(trim_floor)
#define cs43198_trim_age()	READ_ONCE(trim_age)
#define cs43198_pcm_at()	READ_ONCE(pcm_at_us)
#define cs43198_dsd_at()	READ_ONCE(dsd_at_us)

static int cs43198_xfer(struct i2c_adapter *a, struct i2c_msg *m, int n)
{
	ktime_t t0;
	u32 w;
	int ret;

	if (!prep_on)
		return i2c_transfer(a, m, n);
	t0 = ktime_get();
	ret = i2c_transfer(a, m, n);
	w = ktime_us_delta(ktime_get(), t0);
	prep_n++;
	prep_wall += w;
	if (w > prep_max)
		prep_max = w;
	if (prep_k >= 0 && prep_k < ARRAY_SIZE(prep_at)) {
		prep_at[prep_k][0] = ktime_us_delta(t0, prep_t0);
		prep_at[prep_k++][1] = w;
	}
	return ret;
}

static int cs43198_fail(void)
{
	if (fail_next <= 0)
		return 0;
	fail_next--;
	return 1;
}

static void cs43198_trace_begin(void)
{
	prep_on = READ_ONCE(codec_trace);
	prep_n = 0;
	prep_k = -1;
	prep_wall = prep_max = 0;
}

static void cs43198_trace_side(ktime_t t0)
{
	prep_t0 = t0;
	prep_k = 0;
}

static void cs43198_trace_span(void)
{
	if (prep_on)
		prep_span = ktime_us_delta(ktime_get(), prep_t0);
}

static void cs43198_trace_put(const char *name)
{
	char s[128] = "";
	int i, n = 0;

	if (prep_on && name) {
		for (i = 0; i < prep_k; i++)
			n += scnprintf(s + n, sizeof(s) - n, ", at %u %u", prep_at[i][0], prep_at[i][1]);
		if (prep_k >= 0)
			scnprintf(s + n, sizeof(s) - n, ", span %u us", prep_span);
		pr_info("cs43198: put %s, %d xfers, wall %u us%s\n", name, prep_n, prep_wall, s);
	}
	prep_on = 0;
}

static void cs43198_trace_prepare(int why)
{
	if (prep_on)
		pr_info("cs43198: prepare %s%s, %d xfers, wall %u us, max %u us\n", why ? "full " : "",
			cs43198_whys[why], prep_n, prep_wall, prep_max);
	prep_on = 0;
}
#else
#define cs43198_dev_lock()		do { } while (0)
#define cs43198_dev_unlock()		do { } while (0)
#define cs43198_trim_floor()		0
#define cs43198_trim_age()		CS43198_TRIM_AGE
#define cs43198_pcm_at()		CS43198_PCM_AT_US
#define cs43198_dsd_at()		CS43198_DSD_AT_US
#define cs43198_xfer			i2c_transfer
#define cs43198_fail()			0
#define cs43198_trace_begin()		do { } while (0)
#define cs43198_trace_side(t0)		do { } while (0)
#define cs43198_trace_span()		do { } while (0)
#define cs43198_trace_put(name)		do { } while (0)
#define cs43198_trace_prepare(why)	do { } while (0)
#endif

static struct cs43198_reg cs43198_default_regs[] = {
	{ 0x010006, 0x04 }, { 0x020052, 0x06 }, { 0x01000b, 0x01 },
	{ 0x01000c, 0x00 }, { 0x05000a, 0x07 }, { 0x05000b, 0x0f },
	{ 0x06000a, 0x07 }, { 0x06000b, 0x0f }, { 0x070000, 0xff },
	{ 0x070001, 0xff }, { 0x070004, 0x02 }, { 0x070006, 0x40 },
	{ 0x090000, 0x02 }, { 0x090001, 0xff }, { 0x090002, 0xff },
	{ 0x090003, 0xa0 }, { 0x090004, 0x00 }, { 0x0b0000, 0x06 },
	{ 0x080000, 0x31 }, { 0x070002, 0xa0 },
	{ CS43198_REG_END, 0x00 },
};

static const struct cs43198_reg cs43198_default_tail_regs[] = {
	{ 0x09000a, 0xf0 }, { 0x09000b, 0x0c },
	{ CS43198_REG_END, 0x00 },
};

static const struct cs43198_reg cs43198_dsd_regs[] = {
	{ 0x180009, 0xd1 }, { 0x18000a, 0x4b }, { 0x18000b, 0xda },
	{ 0x18000c, 0x7f }, { 0x18000f, 0xf7 }, { 0x180010, 0x04 },
	{ 0x180019, 0xd1 }, { 0x18001a, 0x4b }, { 0x18001b, 0xda },
	{ 0x18001c, 0x7f }, { 0x18001f, 0x6d }, { 0x180020, 0x02 },
	{ 0x180029, 0xd1 }, { 0x18002a, 0x4b }, { 0x18002b, 0xda },
	{ 0x18002c, 0x7f }, { 0x18002f, 0x84 }, { 0x180030, 0x02 },
	{ 0x180039, 0xd1 }, { 0x18003a, 0x4b }, { 0x18003b, 0xda },
	{ 0x18003c, 0x7f }, { 0x18003f, 0xbf }, { 0x180040, 0x01 },
	{ CS43198_REG_END, 0xff },
};

static const struct cs43198_reg cs43198_pcm_regs[] = {
	{ 0x180009, 0x2f }, { 0x18000a, 0xb4 }, { 0x18000b, 0x25 },
	{ 0x18000c, 0x80 }, { 0x18000f, 0x09 }, { 0x180010, 0xfb },
	{ 0x180019, 0x2f }, { 0x18001a, 0xb4 }, { 0x18001b, 0x25 },
	{ 0x18001c, 0x80 }, { 0x18001f, 0x93 }, { 0x180020, 0xfd },
	{ 0x180029, 0x2f }, { 0x18002a, 0xb4 }, { 0x18002b, 0x25 },
	{ 0x18002c, 0x80 }, { 0x18002f, 0x7c }, { 0x180030, 0xfd },
	{ 0x180039, 0x2f }, { 0x18003a, 0xb4 }, { 0x18003b, 0x25 },
	{ 0x18003c, 0x80 }, { 0x18003f, 0x41 }, { 0x180040, 0xfe },
	{ CS43198_REG_END, 0xff },
};

static int cs43198_live(struct cs43198_priv *c)
{
	return c->card_rail ? c->rail : c->powered;
}

static s64 cs43198_now(void)
{
	return ktime_to_ms(ktime_get());
}

static s64 cs43198_cap(void)
{
	return (s64)cs43198_trim_age() * 60000;
}

static u8 cs43198_default_val(unsigned int reg)
{
	const struct cs43198_reg *r;

	for (r = cs43198_default_regs; r->reg != CS43198_REG_END; r++)
		if (r->reg == reg)
			break;
	return r->val;
}

static void cs43198_take(struct cs43198_priv *c)
{
	if (cs43198_trim_enter(&c->rec)) {
		drops++;
		WARN_ONCE(1, "[CS43198_DUAL] record keep found raised, reset and the record dropped\n");
	}
	cs43198_trace_begin();
}

static void cs43198_give(struct cs43198_priv *c, const char *put)
{
	cs43198_trace_put(put);
	cs43198_trim_leave(&c->rec);
}

static void cs43198_wait_until(ktime_t at)
{
	ktime_t soft = ktime_sub_us(at, CS43198_SLACK_US);

	while (ktime_before(ktime_get(), at)) {
		set_current_state(TASK_UNINTERRUPTIBLE);
		schedule_hrtimeout_range(&soft, CS43198_SLACK_US * NSEC_PER_USEC, HRTIMER_MODE_ABS);
	}
}

static int cs43198_send(struct i2c_adapter *a, struct i2c_msg *m, struct cs43198_slot *s)
{
	if (s) {
		s->sent = 1;
		cs43198_wait_until(s->at);
	}
	return cs43198_xfer(a, m, 1);
}

static int cs43198_i2c_write_reg(u16 addr, unsigned int reg, u8 val, int n, struct cs43198_slot *s)
{
	struct i2c_client *client = this_i2c;
	struct cs43198_priv *c = g_cs43198;
	u8 buf[6];
	struct i2c_msg msg = {
		.addr = addr,
		.flags = 0,
		.buf = buf,
	};
	int ret;

	if (!c)
		return -ENODEV;
	if (!client || !cs43198_live(c)) {
		drops += cs43198_trim_write(&c->rec, -ENODEV);
		return -ENODEV;
	}

	msg.len = cs43198_msg(buf, reg, val, n);
	ret = cs43198_fail() ? -EIO : cs43198_send(client->adapter, &msg, s);
	ret = ret == 1 ? 0 : ret < 0 ? ret : -EIO;
	drops += cs43198_trim_write(&c->rec, ret);
	if (ret)
		printk(KERN_ERR "[CS43198_DUAL] write %#x = %#x at %#x failed: %d\n", reg, val, addr, ret);
	return ret;
}

static int __cs43198_read_reg(u16 addr, unsigned int reg, u8 *val)
{
	struct i2c_client *client = this_i2c;
	u8 buf[3];
	struct i2c_msg msgs[2] = {
		{ .addr = addr, .flags = 0, .len = sizeof(buf), .buf = buf },
		{ .addr = addr, .flags = I2C_M_RD, .len = 1, .buf = val },
	};
	int ret;

	if (!client || !g_cs43198 || !cs43198_live(g_cs43198))
		return -ENODEV;

	buf[0] = reg >> 16;
	buf[1] = reg >> 8;
	buf[2] = reg;
	ret = cs43198_xfer(client->adapter, msgs, 2);
	if (ret == 2)
		return 0;
	ret = ret < 0 ? ret : -EIO;
	printk(KERN_ERR "[CS43198_DUAL] read %#x at %#x failed: %d\n", reg, addr, ret);
	return ret;
}

static int __cs43198_write_both(unsigned int reg, u8 val)
{
	int ret = cs43198_i2c_write_reg(CS43198_ADDR_LEFT, reg, val, 1, NULL);
	int right = cs43198_i2c_write_reg(CS43198_ADDR_RIGHT, reg, val, 1, NULL);

	return ret ? ret : right;
}

static int cs43198_write_reg_both(unsigned int reg, u8 val)
{
	int ret;

	mutex_lock(&g_cs43198->reg_mutex);
	drops += cs43198_trim_drop(&g_cs43198->rec);
	ret = __cs43198_write_both(reg, val);
	mutex_unlock(&g_cs43198->reg_mutex);
	return ret;
}

static int __cs43198_write_array(const struct cs43198_reg *r)
{
	int ret = 0;

	for (; r->reg != CS43198_REG_END && !ret; r++)
		ret = __cs43198_write_both(r->reg, r->val);
	return ret;
}

static int __cs43198_set_pcm_filter(u8 val)
{
	struct cs43198_rec *rec = &g_cs43198->rec;
	struct cs43198_reg *r;
	int ret;

	for (r = cs43198_default_regs; r->reg != CS43198_REG_END; r++)
		if (r->reg == CS43198_PCM_FILTER)
			r->val = val;
	if (cs43198_trim_skip(rec, READ_ONCE(warm_trim), rec->filter == val, cs43198_now(), cs43198_cap()))
		return 0;
	ret = __cs43198_write_both(CS43198_PCM_FILTER, val);
	cs43198_trim_put(&rec->filter, val, ret);
	return ret;
}

static u8 cs43198_fs_byte(int v)
{
	return (v << 4) | (v == 3);
}

static void __cs43198_latch_fs(void)
{
	struct cs43198_reg *r;

	fs_latched = READ_ONCE(fs_set);
	for (r = cs43198_default_regs; r->reg != CS43198_REG_END; r++)
		if (r->reg == CS43198_HP_CTL)
			r->val = cs43198_fs_byte(fs_latched);
}

static int cs43198_slot_pair(void *p, unsigned int reg, s64 at, int *sent)
{
	struct cs43198_slot *s = p;
	int ret;

	s->at = ktime_add_us(s->t0, at);
	s->sent = 0;
	ret = cs43198_i2c_write_reg(s->addr, reg, s->vol, 2, s);
	*sent = s->sent;
	return ret;
}

static s64 cs43198_slot_now(void *p)
{
	const struct cs43198_slot *s = p;

	return ktime_us_delta(ktime_get(), s->t0);
}

static int __cs43198_write_vol(u16 addr, u8 vol)
{
	struct cs43198_slot s = { .t0 = ktime_get(), .addr = addr, .vol = vol };
	s64 end;
	int ret;

	cs43198_trace_side(s.t0);
	ret = cs43198_side_write(&s, cs43198_slot_pair, cs43198_slot_now, cs43198_pcm_at(), cs43198_dsd_at(), &end);
	cs43198_wait_until(ktime_add_us(s.t0, end));
	cs43198_trace_span();
	return ret;
}

static int cs43198_vol_write(void *p, u8 v)
{
	return __cs43198_write_vol(*(const u16 *)p, v);
}

static int __cs43198_dre_enable(int en)
{
	int ret = __cs43198_write_both(0x010010, 0x99);

	if (en) {
		ret = ret ?: __cs43198_write_both(0x0c0001, 1);
		ret = ret ?: __cs43198_write_both(0x010010, 0);
		ret = ret ?: __cs43198_write_both(0x010010, 0x99);
		ret = ret ?: __cs43198_write_both(0x0c0056, 0x0f);
	} else {
		ret = ret ?: __cs43198_write_both(0x0c0001, 0);
	}
	return ret ?: __cs43198_write_both(0x010010, 0);
}

static int __cs43198_hp_up(int dsd)
{
	u8 iface = dsd ? 0xde : 0xbe, v[6];
	int i, ret, restore;

	ret = __cs43198_write_both(0x010010, 0x99);
	ret = ret ?: __cs43198_write_both(0x080032, 0x20);
	ret = ret ?: __cs43198_write_both(CS43198_POWER, iface);
	ret = ret ?: __cs43198_write_both(CS43198_POWER, iface & ~CS43198_PDN_HP);
	usleep_range(12000, 13000);
	restore = __cs43198_write_both(0x080032, 0x00);
	restore = __cs43198_write_both(0x010010, 0x00) ?: restore;
	if (ret || restore)
		printk(KERN_ERR "[CS43198_DUAL] power up failed: %d\n", ret ?: restore);
	if (antipop_trace)
		for (i = 0; i < ARRAY_SIZE(cs43198_addrs); i++)
			if (!__cs43198_read_reg(cs43198_addrs[i], CS43198_POWER, &v[0]) &&
			    !__cs43198_read_reg(cs43198_addrs[i], 0x080032, &v[1]) &&
			    !__cs43198_read_reg(cs43198_addrs[i], 0x010010, &v[2]) &&
			    !__cs43198_read_reg(cs43198_addrs[i], CS43198_PCM_VOL_B, &v[3]) &&
			    !__cs43198_read_reg(cs43198_addrs[i], CS43198_PCM_VOL_A, &v[4]) &&
			    !__cs43198_read_reg(cs43198_addrs[i], dsd ? CS43198_DSD_STATUS : CS43198_ASP_STATUS, &v[5]))
				printk(KERN_INFO "[CS43198_DUAL] up %#x in prepare: power %#x 80032 %#x 10010 %#x vol %#x %#x, %s status %#x\n",
				       cs43198_addrs[i], v[0], v[1], v[2], v[3], v[4], dsd ? "dsd" : "asp", v[5]);
	return ret ?: restore;
}

void cs43198_clk_start(void)
{
	struct cs43198_priv *c = g_cs43198;

	if (!c)
		return;
	mutex_lock(&c->reg_mutex);
	c->clocked = 1;
	if (antipop_trace)
		printk(KERN_INFO "[CS43198_DUAL] clk start\n");
	mutex_unlock(&c->reg_mutex);
}
EXPORT_SYMBOL(cs43198_clk_start);

void cs43198_clk_stop(void)
{
	struct cs43198_priv *c = g_cs43198;

	if (!c)
		return;
	mutex_lock(&c->reg_mutex);
	cs43198_trim_stop(&c->rec, c->clocked, cs43198_now());
	c->clocked = 0;
	if (antipop_trace)
		printk(KERN_INFO "[CS43198_DUAL] clk stop\n");
	mutex_unlock(&c->reg_mutex);
}
EXPORT_SYMBOL(cs43198_clk_stop);

static int __cs43198_hp_off(const u8 *pwr, int set, int *failed, s64 *us)
{
	u8 st;
	int i, done = 0;
	ktime_t t0;

	for (i = 0; i < ARRAY_SIZE(cs43198_addrs); i++)
		if (set & 1 << i && __cs43198_read_reg(cs43198_addrs[i], CS43198_INT_STATUS, &st))
			*failed |= 1 << i;
	set &= ~*failed;
	for (i = 0; i < ARRAY_SIZE(cs43198_addrs); i++)
		if (set & 1 << i &&
		    cs43198_i2c_write_reg(cs43198_addrs[i], CS43198_POWER, pwr[i] | CS43198_PDN_HP, 1, NULL))
			*failed |= 1 << i;
	set &= ~*failed;
	t0 = ktime_get();
	while (set & ~done & ~*failed) {
		for (i = 0; i < ARRAY_SIZE(cs43198_addrs); i++) {
			if (!(set & ~done & ~*failed & 1 << i))
				continue;
			if (__cs43198_read_reg(cs43198_addrs[i], CS43198_INT_STATUS, &st))
				*failed |= 1 << i;
			else if (st & CS43198_PDN_DONE) {
				done |= 1 << i;
				us[i] = ktime_us_delta(ktime_get(), t0);
			}
		}
		if (!(set & ~done & ~*failed) || ktime_us_delta(ktime_get(), t0) > CS43198_PDN_MS * 1000)
			break;
		usleep_range(1000, 2000);
	}
	for (i = 0; i < ARRAY_SIZE(cs43198_addrs); i++)
		if (set & 1 << i && !(*failed & 1 << i) && !(done & 1 << i)) {
			printk(KERN_ERR "[CS43198_DUAL] power down of %#x timed out\n", cs43198_addrs[i]);
			*failed |= 1 << i;
		}
	return done;
}

void cs43198_hp_down(void)
{
	struct cs43198_priv *c = g_cs43198;
	u8 pwr[ARRAY_SIZE(cs43198_addrs)];
	s64 us[ARRAY_SIZE(cs43198_addrs)] = { -1, -1 };
	int i, set = 0, done, failed = 0;

	if (!c)
		return;
	mutex_lock(&c->reg_mutex);
	if (!c->rail || !c->loaded || !c->clocked)
		goto out;
	for (i = 0; i < ARRAY_SIZE(cs43198_addrs); i++) {
		if (__cs43198_read_reg(cs43198_addrs[i], CS43198_POWER, &pwr[i]))
			failed |= 1 << i;
		else if (!(pwr[i] & CS43198_PDN_HP))
			set |= 1 << i;
	}
	done = __cs43198_hp_off(pwr, set, &failed, us);
	for (i = 0; i < ARRAY_SIZE(cs43198_addrs); i++)
		if (done & 1 << i &&
		    cs43198_i2c_write_reg(cs43198_addrs[i], CS43198_POWER,
					  pwr[i] | CS43198_PDN_HP | CS43198_PDN_IFACE, 1, NULL))
			failed |= 1 << i;
	if (antipop_trace && (set || failed))
		printk(KERN_INFO "[CS43198_DUAL] down by %pS: %#x %lld us, %#x %lld us, failed %#x\n",
		       __builtin_return_address(0), cs43198_addrs[0], us[0], cs43198_addrs[1], us[1], failed);
out:
	mutex_unlock(&c->reg_mutex);
}
EXPORT_SYMBOL(cs43198_hp_down);

int cs43198_hp_bracket(int shutdown)
{
	struct cs43198_priv *c = g_cs43198;
	u8 v[ARRAY_SIZE(cs43198_addrs)][4];
	int i, on;

	if (!c)
		return 0;
	mutex_lock(&c->reg_mutex);
	on = cs43198_bracket(shutdown, c->rail, c->loaded, c->clocked);
	if (antipop_trace && on)
		for (i = 0; i < ARRAY_SIZE(cs43198_addrs); i++)
			if (!__cs43198_read_reg(cs43198_addrs[i], CS43198_PCM_VOL_A, &v[i][0]) &&
			    !__cs43198_read_reg(cs43198_addrs[i], CS43198_PCM_VOL_B, &v[i][1]) &&
			    !__cs43198_read_reg(cs43198_addrs[i], CS43198_DSD_VOL_A, &v[i][2]) &&
			    !__cs43198_read_reg(cs43198_addrs[i], CS43198_DSD_VOL_B, &v[i][3]))
				printk(KERN_INFO "[CS43198_DUAL] bracket %#x: vol %#x %#x, dsd vol %#x %#x\n",
				       cs43198_addrs[i], v[i][0], v[i][1], v[i][2], v[i][3]);
	mutex_unlock(&c->reg_mutex);
	return on;
}
EXPORT_SYMBOL(cs43198_hp_bracket);

void cs43198_rail_on(void)
{
	struct cs43198_priv *c = g_cs43198;

	if (!c)
		return;
	mutex_lock(&c->reg_mutex);
	drops += cs43198_trim_drop(&c->rec);
	c->card_rail = 1;
	c->rail = 1;
	mutex_unlock(&c->reg_mutex);
}
EXPORT_SYMBOL(cs43198_rail_on);

void cs43198_rail_off(void)
{
	struct cs43198_priv *c = g_cs43198;

	if (!c)
		return;
	mutex_lock(&c->reg_mutex);
	drops += cs43198_trim_drop(&c->rec);
	c->card_rail = 1;
	c->loaded = 0;
	c->rail = 0;
	mutex_unlock(&c->reg_mutex);
}
EXPORT_SYMBOL(cs43198_rail_off);

static int cs43198_vol_left_get(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	ucontrol->value.integer.value[0] = user_volume_left;
	return 0;
}

static int cs43198_vol_left_put(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	long v = ucontrol->value.integer.value[0];
	u16 addr = CS43198_ADDR_LEFT;
	int ret;

	mutex_lock(&g_cs43198->reg_mutex);
	cs43198_take(g_cs43198);
	ret = cs43198_vol_put(&user_volume_left, &vol_dirty_left, v, cs43198_vol_write, &addr);
	cs43198_give(g_cs43198, "left");
	mutex_unlock(&g_cs43198->reg_mutex);
	return ret;
}

static int cs43198_vol_right_get(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	ucontrol->value.integer.value[0] = user_volume_right;
	return 0;
}

static int cs43198_vol_right_put(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	long v = ucontrol->value.integer.value[0];
	u16 addr = CS43198_ADDR_RIGHT;
	int ret;

	mutex_lock(&g_cs43198->reg_mutex);
	cs43198_take(g_cs43198);
	ret = cs43198_vol_put(&user_volume_right, &vol_dirty_right, v, cs43198_vol_write, &addr);
	cs43198_give(g_cs43198, "right");
	mutex_unlock(&g_cs43198->reg_mutex);
	return ret;
}

static int cs43198_mute_get(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	ucontrol->value.integer.value[0] = mute_output;
	return 0;
}

static int cs43198_mute_put(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	unsigned long v = ucontrol->value.integer.value[0];

	if (v >= 2)
		v = 0;
	if (mute_output == v)
		return 0;
	mute_output = v;
	return 1;
}

static int cs43198_digital_filter_get(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	ucontrol->value.integer.value[0] = filter_value >> 6;
	return 0;
}

static int cs43198_digital_filter_put(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	unsigned long v = ucontrol->value.integer.value[0];

	if (v >= 4)
		v = 0;
	mutex_lock(&g_cs43198->reg_mutex);
	cs43198_take(g_cs43198);
	filter_value = (v << 6) | 0x02;
	if (!nos_enable)
		__cs43198_set_pcm_filter(filter_value);
	cs43198_give(g_cs43198, "filter");
	mutex_unlock(&g_cs43198->reg_mutex);
	return 0;
}

static int cs43198_soft_mute_get(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	ucontrol->value.integer.value[0] = soft_mute;
	return 0;
}

static int cs43198_soft_mute_put(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	unsigned long v = ucontrol->value.integer.value[0];

	if (v >= 2)
		v = 0;
	if (soft_mute == v)
		return 0;
	soft_mute = v;
	return 1;
}

static int cs43198_nos_en_get(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	ucontrol->value.integer.value[0] = nos_enable;
	return 0;
}

static int cs43198_nos_en_put(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	unsigned long v = ucontrol->value.integer.value[0];

	if (v >= 2)
		v = 0;
	mutex_lock(&g_cs43198->reg_mutex);
	cs43198_take(g_cs43198);
	__cs43198_set_pcm_filter(v ? 0x22 : filter_value);
	nos_enable = v;
	cs43198_give(g_cs43198, "nos");
	mutex_unlock(&g_cs43198->reg_mutex);
	return 0;
}

static int cs43198_dre_en_get(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	ucontrol->value.integer.value[0] = dre_enable;
	return 0;
}

static int cs43198_dre_en_put(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	unsigned long v = ucontrol->value.integer.value[0];
	struct cs43198_rec *rec = &g_cs43198->rec;
	int ret;

	if (v >= 2)
		v = 0;
	mutex_lock(&g_cs43198->reg_mutex);
	cs43198_take(g_cs43198);
	if (!cs43198_trim_skip(rec, READ_ONCE(warm_trim), rec->dre == v, cs43198_now(), cs43198_cap())) {
		ret = __cs43198_dre_enable(v);
		cs43198_trim_put(&rec->dre, v, ret);
	}
	dre_enable = v;
	cs43198_give(g_cs43198, "dre");
	mutex_unlock(&g_cs43198->reg_mutex);
	return 0;
}

static int cs43198_fs_get(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	ucontrol->value.integer.value[0] = READ_ONCE(fs_set);
	return 0;
}

static int cs43198_fs_put(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	long v = ucontrol->value.integer.value[0];

	if (v < 0 || v > 3 || v == 2)
		return -EINVAL;
	WRITE_ONCE(fs_set, v);
	return 0;
}

static const struct snd_kcontrol_new cs43198_snd_controls[] = {
	SOC_SINGLE_EXT("Left Playback Volume", 0, 0, 255, 0, cs43198_vol_left_get, cs43198_vol_left_put),
	SOC_SINGLE_EXT("Right Playback Volume", 0, 0, 255, 0, cs43198_vol_right_get, cs43198_vol_right_put),
	SOC_SINGLE_EXT("Mute Output", 0, 0, 1, 0, cs43198_mute_get, cs43198_mute_put),
	SOC_SINGLE_EXT("Digital Filter", 0, 0, 4, 0, cs43198_digital_filter_get, cs43198_digital_filter_put),
	SOC_SINGLE_EXT("Soft Mute", 0, 0, 1, 0, cs43198_soft_mute_get, cs43198_soft_mute_put),
	SOC_SINGLE_EXT("NOS_EN", 0, 0, 1, 0, cs43198_nos_en_get, cs43198_nos_en_put),
	SOC_SINGLE_EXT("DRE_EN", 0, 0, 1, 0, cs43198_dre_en_get, cs43198_dre_en_put),
	SOC_SINGLE_EXT("Output Full Scale", 0, 0, 3, 0, cs43198_fs_get, cs43198_fs_put),
};

// --- DAI --------------------------------------------------------------------

// Called by x1600_hiby_r3proii_sound_card.ko before a stream: 1 for DSD.
void cs43198_set_dsd_en(int en)
{
	if (g_cs43198)
		g_cs43198->dsd_en = en;
}
EXPORT_SYMBOL(cs43198_set_dsd_en);

static int cs43198_dai_startup(struct snd_pcm_substream *substream, struct snd_soc_dai *dai)
{
	struct cs43198_priv *cs43198 = snd_soc_codec_get_drvdata(dai->codec);
	struct cs43198_pdata *pdata = cs43198->pdata;

	if (gpio_is_valid(pdata->reset_gpio))
		gpio_set_value(pdata->reset_gpio, 0);
	if (gpio_is_valid(pdata->power_gpio)) {
		gpio_set_value(pdata->power_gpio, 1);
		mdelay(100);
	}
	if (gpio_is_valid(pdata->reset_gpio)) {
		gpio_set_value(pdata->reset_gpio, 1);
		mdelay(20);
	}
	mutex_lock(&cs43198->reg_mutex);
	if (gpio_is_valid(pdata->reset_gpio) || gpio_is_valid(pdata->power_gpio))
		drops += cs43198_trim_drop(&cs43198->rec);
	cs43198_trim_open(&cs43198->rec);
	__cs43198_latch_fs();
	cs43198->powered = 1;
	mutex_unlock(&cs43198->reg_mutex);
	return 0;
}

static void cs43198_dai_shutdown(struct snd_pcm_substream *substream, struct snd_soc_dai *dai)
{
	struct cs43198_priv *cs43198 = snd_soc_codec_get_drvdata(dai->codec);
	struct cs43198_pdata *pdata = cs43198->pdata;

	mutex_lock(&cs43198->reg_mutex);
	cs43198->powered = 0;
	mutex_unlock(&cs43198->reg_mutex);
	if (gpio_is_valid(pdata->power_gpio))
		gpio_set_value(pdata->power_gpio, 0);
	if (gpio_is_valid(pdata->reset_gpio))
		gpio_set_value(pdata->reset_gpio, 0);
}

static int cs43198_dai_hw_params(struct snd_pcm_substream *substream, struct snd_pcm_hw_params *params,
				 struct snd_soc_dai *dai)
{
	memcpy(&g_cs43198->params, params, sizeof(*params));
	return 0;
}

static int __cs43198_write_path(void)
{
	int ret = __cs43198_write_both(CS43198_PCM_PATH_2, 0);

	return ret ?: __cs43198_write_both(CS43198_DSD_PATH_2, 0x02);
}

static int __cs43198_trim_step(int id, unsigned int rate)
{
	switch (id) {
	case CS43198_STEP_CLK:
		return __cs43198_write_both(CS43198_CLK_CTL, cs43198_default_val(CS43198_CLK_CTL));
	case CS43198_STEP_DEFAULT:
		return __cs43198_write_array(cs43198_default_regs);
	case CS43198_STEP_POWER:
		return __cs43198_write_both(CS43198_POWER, CS43198_PWR_LIVE);
	case CS43198_STEP_TAIL:
		return __cs43198_write_array(cs43198_default_tail_regs);
	case CS43198_STEP_PAGE:
		return __cs43198_write_array(cs43198_pcm_regs);
	case CS43198_STEP_DRE:
		return __cs43198_dre_enable(dre_enable);
	case CS43198_STEP_PATH:
		return __cs43198_write_path();
	case CS43198_STEP_SPEED:
		return __cs43198_write_both(CS43198_ASP_RATE, cs43198_pcm_speed(rate));
	}
	return -EINVAL;
}

#ifdef CS43198_DEV
#define CS43198_VREGS	51

static const unsigned int cs43198_vol_regs[] = {
	CS43198_PCM_VOL_A, CS43198_PCM_VOL_B, CS43198_DSD_VOL_A, CS43198_DSD_VOL_B,
};
static unsigned int cs43198_vreg[CS43198_VREGS];
static int cs43198_vwant[ARRAY_SIZE(cs43198_addrs)][CS43198_VREGS];
static int cs43198_vpre[ARRAY_SIZE(cs43198_addrs)][CS43198_VREGS];
static int cs43198_vpost[ARRAY_SIZE(cs43198_addrs)][CS43198_VREGS];
static char cs43198_vline[3][2 * CS43198_VREGS + 1];
static int cs43198_vn;

static int cs43198_is_vol(unsigned int reg)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(cs43198_vol_regs); i++)
		if (cs43198_vol_regs[i] == reg)
			return 1;
	return 0;
}

static void cs43198_vadd(unsigned int reg, int right, int left)
{
	if (cs43198_vn >= CS43198_VREGS)
		return;
	cs43198_vreg[cs43198_vn] = reg;
	cs43198_vwant[0][cs43198_vn] = right;
	cs43198_vwant[1][cs43198_vn++] = left;
}

static void cs43198_vlist(unsigned int rate)
{
	const struct cs43198_reg *r;
	int v;

	BUILD_BUG_ON(ARRAY_SIZE(cs43198_default_regs) - 1 + 1 + ARRAY_SIZE(cs43198_default_tail_regs) - 1 +
		     ARRAY_SIZE(cs43198_pcm_regs) - 1 + 4 != CS43198_VREGS);
	cs43198_vn = 0;
	for (r = cs43198_default_regs; r->reg != CS43198_REG_END; r++) {
		v = r->reg == CS43198_ASP_RATE ? cs43198_pcm_speed(rate) : r->val;
		if (cs43198_is_vol(r->reg))
			cs43198_vadd(r->reg, user_volume_right, user_volume_left);
		else
			cs43198_vadd(r->reg, v, v);
	}
	cs43198_vadd(CS43198_POWER, CS43198_PWR_LIVE, CS43198_PWR_LIVE);
	for (r = cs43198_default_tail_regs; r->reg != CS43198_REG_END; r++)
		cs43198_vadd(r->reg, r->val, r->val);
	for (r = cs43198_pcm_regs; r->reg != CS43198_REG_END; r++)
		cs43198_vadd(r->reg, r->val, r->val);
	cs43198_vadd(0x0c0001, dre_enable, dre_enable);
	v = dre_enable ? 0x0f : -1;
	cs43198_vadd(0x0c0056, v, v);
	cs43198_vadd(0x010010, 0, 0);
	cs43198_vadd(0x080032, 0, 0);
}

static void cs43198_vread(int (*v)[CS43198_VREGS])
{
	int i, j, on = prep_on;
	u8 b;

	prep_on = 0;
	for (i = 0; i < ARRAY_SIZE(cs43198_addrs); i++)
		for (j = 0; j < cs43198_vn; j++)
			v[i][j] = __cs43198_read_reg(cs43198_addrs[i], cs43198_vreg[j], &b) ? -1 : b;
	prep_on = on;
}

static char *cs43198_vhex(char *p, const int *v)
{
	char *s = p;
	int j;

	for (j = 0; j < cs43198_vn; j++, p += 2) {
		if (v[j] < 0)
			memcpy(p, "--", 2);
		else
			sprintf(p, "%02x", v[j]);
	}
	*p = 0;
	return s;
}

static void cs43198_verify(const struct cs43198_trim_in *in, int post)
{
	int i;

	if (!READ_ONCE(trim_verify) || in->dsd)
		return;
	if (!post) {
		cs43198_vlist(in->rate);
		cs43198_vread(cs43198_vpre);
		return;
	}
	cs43198_vread(cs43198_vpost);
	for (i = 0; i < ARRAY_SIZE(cs43198_addrs); i++)
		pr_info("cs43198: verify %#x want %s pre %s post %s\n", cs43198_addrs[i],
			cs43198_vhex(cs43198_vline[0], cs43198_vwant[i]), cs43198_vhex(cs43198_vline[1], cs43198_vpre[i]),
			cs43198_vhex(cs43198_vline[2], cs43198_vpost[i]));
}

static int cs43198_status_set(const char *val, const struct kernel_param *kp)
{
	static const unsigned int regs[] = {
		CS43198_INT_STATUS, CS43198_ASP_STATUS, CS43198_DSD_STATUS,
		CS43198_PCM_VOL_A, CS43198_PCM_VOL_B, CS43198_DSD_VOL_A, CS43198_DSD_VOL_B,
	};
	struct cs43198_priv *c;
	u8 v[ARRAY_SIZE(cs43198_addrs)][ARRAY_SIZE(regs)];
	int i, j, ret = 0;

	cs43198_dev_lock();
	c = g_cs43198;
	if (!c) {
		cs43198_dev_unlock();
		return -ENODEV;
	}
	mutex_lock(&c->reg_mutex);
	for (i = 0; i < ARRAY_SIZE(cs43198_addrs) && !ret; i++)
		for (j = 0; j < ARRAY_SIZE(regs) && !ret; j++)
			ret = __cs43198_read_reg(cs43198_addrs[i], regs[j], &v[i][j]);
	mutex_unlock(&c->reg_mutex);
	cs43198_dev_unlock();
	if (ret)
		return ret;
	pr_info("cs43198: status %#x %02x %02x %02x vol %02x %02x dsd vol %02x %02x, %#x %02x %02x %02x vol %02x %02x dsd vol %02x %02x\n",
		cs43198_addrs[0], v[0][0], v[0][1], v[0][2], v[0][3], v[0][4], v[0][5], v[0][6], cs43198_addrs[1], v[1][0],
		v[1][1], v[1][2], v[1][3], v[1][4], v[1][5], v[1][6]);
	return 0;
}

static const struct kernel_param_ops cs43198_status_ops = {
	.set = cs43198_status_set,
};
module_param_cb(status_read, &cs43198_status_ops, NULL, 0200);

static int cs43198_poke_set(const char *val, const struct kernel_param *kp)
{
	struct cs43198_priv *c;
	unsigned int reg;
	u8 v;
	int ret;

	if (sscanf(val, "%x %hhx", &reg, &v) != 2)
		return -EINVAL;
	cs43198_dev_lock();
	c = g_cs43198;
	if (!c) {
		cs43198_dev_unlock();
		return -ENODEV;
	}
	mutex_lock(&c->reg_mutex);
	cs43198_take(c);
	ret = __cs43198_write_both(reg, v);
	cs43198_give(c, NULL);
	mutex_unlock(&c->reg_mutex);
	cs43198_dev_unlock();
	return ret;
}

static const struct kernel_param_ops cs43198_poke_ops = {
	.set = cs43198_poke_set,
};
module_param_cb(poke, &cs43198_poke_ops, NULL, 0200);
#else
#define cs43198_verify(in, post)	do { } while (0)
#endif

static int cs43198_dai_prepare(struct snd_pcm_substream *substream, struct snd_soc_dai *dai)
{
	struct cs43198_priv *cs43198 = g_cs43198;
	struct cs43198_pdata *pdata = cs43198->pdata;
	struct cs43198_trim_in in = { .err = { -ENODEV, -ENODEV } };
	unsigned int rate = params_rate(&cs43198->params);
	unsigned int speed, sets;
	u8 fs, held = 0xfe;
	s64 us[ARRAY_SIZE(cs43198_addrs)] = { -1, -1 };
	const char *grp = "default";
	int i, ret = 0, why, at = 0, hold = 0, change = 0, failed = 0;

	if (gpio_is_valid(pdata->reset_gpio)) {
		gpio_set_value(pdata->reset_gpio, 0);
		udelay(5000);
		gpio_set_value(pdata->reset_gpio, 1);
		mdelay(20);
	}

	mutex_lock(&cs43198->reg_mutex);
	cs43198_take(cs43198);
	if (gpio_is_valid(pdata->reset_gpio))
		drops += cs43198_trim_drop(&cs43198->rec);
	cs43198->loaded = 0;
	if (cs43198->card_rail && !cs43198->rail)
		goto out;
	in.on = READ_ONCE(warm_trim);
	in.gpio = gpio_is_valid(pdata->reset_gpio) || gpio_is_valid(pdata->power_gpio);
	in.dsd = cs43198->dsd_en;
	in.card_rail = cs43198->card_rail;
	in.rail = cs43198->rail;
	in.clocked = cs43198->clocked;
	in.vol[0] = user_volume_left;
	in.vol[1] = user_volume_right;
	in.fs = cs43198_fs_byte(fs_latched);
	in.filter = cs43198_default_val(CS43198_PCM_FILTER);
	in.dre = dre_enable;
	in.rate = rate;
	in.floor = cs43198_trim_floor();
	in.now = cs43198_now();
	in.cap = cs43198_cap();
	cs43198_verify(&in, 0);
	if (cs43198->card_rail)
		for (i = 0; i < ARRAY_SIZE(cs43198_addrs); i++)
			in.err[i] = __cs43198_read_reg(cs43198_addrs[i], CS43198_POWER, &in.pwr[i]);
	why = cs43198_trim_pick(&cs43198->rec, &in, &sets);
	if (why == CS43198_WHY_TRIM)
		why = cs43198_trim_load(&cs43198->rec, &in, sets, cs43198_trim_order, __cs43198_trim_step, &at, &ret);
	if (why == CS43198_WHY_TRIM) {
		printk("cs43198_dai_prepare pcm trimmed\n");
		trims++;
		cs43198->loaded = 1;
		goto done;
	}
	if (!cs43198_prep_full(why)) {
		printk(KERN_ERR "[CS43198_DUAL] prepare failed at %s: %d\n", cs43198_step_names[at], ret);
		goto done;
	}

	if (cs43198->card_rail) {
		hold = 1;
		for (i = 0; i < ARRAY_SIZE(cs43198_addrs); i++) {
			if (in.err[i]) {
				failed = 1;
				hold = 0;
			} else if (!(in.pwr[i] & CS43198_PDN_HP)) {
				hold = 0;
				if (__cs43198_read_reg(cs43198_addrs[i], CS43198_HP_CTL, &fs) || fs != in.fs)
					change |= 1 << i;
			}
		}
		if (!hold && change && !failed && !cs43198_clocks_ok(&in, 0, change)) {
			printk(KERN_ERR "[CS43198_DUAL] full scale change with the clocks stopped\n");
			ret = -EIO;
			goto done;
		} else if (!hold && change && !failed) {
			for (i = 0, change = 0; i < ARRAY_SIZE(cs43198_addrs); i++)
				if (!(in.pwr[i] & CS43198_PDN_HP))
					change |= 1 << i;
			__cs43198_hp_off(in.pwr, change, &failed, us);
			if (antipop_trace)
				printk(KERN_INFO "[CS43198_DUAL] full scale %#x in prepare: %#x %lld us, %#x %lld us, failed %#x\n",
				       in.fs, cs43198_addrs[0], us[0], cs43198_addrs[1], us[1], failed);
			hold = 1;
			held = in.dsd ? 0xde : 0xbe;
		}
	}

	cs43198_trim_start(&cs43198->rec);
	loads++;
	ret = __cs43198_write_array(cs43198_default_regs);
	grp = ret ? grp : "power";
	ret = ret ?: __cs43198_write_both(CS43198_POWER, hold ? held : 0xae);
	grp = ret ? grp : "tail";
	ret = ret ?: __cs43198_write_array(cs43198_default_tail_regs);

	if (in.dsd) {
		printk("cs43198_dai_prepare dsd load\n");
		grp = ret ? grp : "dsd";
		ret = ret ?: __cs43198_write_array(cs43198_dsd_regs);
		grp = ret ? grp : "dre";
		ret = ret ?: __cs43198_dre_enable(dre_enable);
		grp = ret ? grp : "dsd";
		ret = ret ?: __cs43198_write_both(CS43198_DSD_PATH_3, 0x89);
		if (rate == 352800)
			speed = 1;
		else if (rate == 705600)
			speed = 2;
		else
			speed = 0;
		ret = ret ?: __cs43198_write_both(CS43198_CLK_CTL, 0x04);
		grp = ret ? grp : "rate";
		ret = ret ?: __cs43198_write_both(CS43198_DSD_PATH_2, (speed << 2) | 0x12);
		grp = ret ? grp : "power";
		if (!hold)
			ret = ret ?: __cs43198_write_both(CS43198_POWER, 0xce);
	} else {
		printk("cs43198_dai_prepare pcm %s\n", cs43198_whys[why]);
		grp = ret ? grp : "pcm";
		ret = ret ?: __cs43198_write_array(cs43198_pcm_regs);
		grp = ret ? grp : "dre";
		ret = ret ?: __cs43198_dre_enable(dre_enable);
		grp = ret ? grp : "path";
		ret = ret ?: __cs43198_write_path();
		grp = ret ? grp : "rate";
		ret = ret ?: __cs43198_write_both(CS43198_ASP_RATE, cs43198_pcm_speed(rate));
	}

	grp = ret ? grp : "vol";
	if (!ret)
		ret = __cs43198_write_vol(CS43198_ADDR_LEFT, user_volume_left);
	vol_dirty_left = !!ret;
	if (!ret)
		ret = __cs43198_write_vol(CS43198_ADDR_RIGHT, user_volume_right);
	vol_dirty_right = !!ret;
	if (hold && !ret && !cs43198_clocks_ok(&in, hold, 0)) {
		printk(KERN_ERR "[CS43198_DUAL] held load with the clocks stopped\n");
		ret = -EIO;
	} else {
		grp = ret ? grp : "hp up";
		if (hold && !ret)
			ret = __cs43198_hp_up(in.dsd);
		if (ret)
			printk(KERN_ERR "[CS43198_DUAL] prepare failed at %s: %d\n", grp, ret);
	}
	cs43198->loaded = !ret;
done:
	ret = cs43198_prep_end(&cs43198->rec, &in, why, ret, cs43198_now());
	cs43198_verify(&in, 1);
	cs43198_trace_prepare(why);
out:
	cs43198_give(cs43198, NULL);
	mutex_unlock(&cs43198->reg_mutex);
	return ret;
}

// Format, clock, mute and trigger are fixed by the sound card; these accept
// any setting.
static int cs43198_dai_set_sysclk(struct snd_soc_dai *dai, int clk_id, unsigned int freq, int dir)
{
	return 0;
}

static int cs43198_dai_set_fmt(struct snd_soc_dai *dai, unsigned int fmt)
{
	return 0;
}

static int cs43198_dai_digital_mute(struct snd_soc_dai *dai, int mute)
{
	return 0;
}

static int cs43198_dai_trigger(struct snd_pcm_substream *substream, int cmd, struct snd_soc_dai *dai)
{
	return 0;
}

static const struct snd_soc_dai_ops cs43198_dai_drv_ops = {
	.set_sysclk = cs43198_dai_set_sysclk,
	.set_fmt = cs43198_dai_set_fmt,
	.digital_mute = cs43198_dai_digital_mute,
	.startup = cs43198_dai_startup,
	.shutdown = cs43198_dai_shutdown,
	.hw_params = cs43198_dai_hw_params,
	.prepare = cs43198_dai_prepare,
	.trigger = cs43198_dai_trigger,
};

// 705600 Hz is DSD256 over DoP.
#define CS43198_RATES	(SNDRV_PCM_RATE_8000 | SNDRV_PCM_RATE_16000 | SNDRV_PCM_RATE_32000 | \
			 SNDRV_PCM_RATE_44100 | SNDRV_PCM_RATE_48000 | SNDRV_PCM_RATE_88200 | \
			 SNDRV_PCM_RATE_96000 | SNDRV_PCM_RATE_176400 | SNDRV_PCM_RATE_192000 | \
			 SNDRV_PCM_RATE_352800 | SNDRV_PCM_RATE_384000 | SNDRV_PCM_RATE_705600 | \
			 SNDRV_PCM_RATE_768000)

static struct snd_soc_dai_driver cs43198_dai_drv = {
	.name = "cs43198-hifi",
	.ops = &cs43198_dai_drv_ops,
	.playback = {
		.stream_name = "Playback",
		.formats = SNDRV_PCM_FMTBIT_S16_LE | SNDRV_PCM_FMTBIT_S24_LE | SNDRV_PCM_FMTBIT_S32_LE,
		.rates = CS43198_RATES,
		.channels_min = 1,
		.channels_max = 2,
	},
};

// --- codec ------------------------------------------------------------------

static int cs43198_codec_probe(struct snd_soc_codec *codec)
{
	return 0;
}

static int cs43198_codec_remove(struct snd_soc_codec *codec)
{
	return 0;
}

static int cs43198_codec_suspend(struct snd_soc_codec *codec)
{
	return 0;
}

static int cs43198_codec_resume(struct snd_soc_codec *codec)
{
	return 0;
}

static int cs43198_codec_set_bias_level(struct snd_soc_codec *codec, enum snd_soc_bias_level level)
{
	return 0;
}

static struct snd_soc_codec_driver cs43198_codec_drv = {
	.probe = cs43198_codec_probe,
	.remove = cs43198_codec_remove,
	.suspend = cs43198_codec_suspend,
	.resume = cs43198_codec_resume,
	.set_bias_level = cs43198_codec_set_bias_level,
	.component_driver = {
		.controls = cs43198_snd_controls,
		.num_controls = ARRAY_SIZE(cs43198_snd_controls),
	},
};

// --- sysfs ------------------------------------------------------------------

static ssize_t cs43198_write_lr_flag(struct device *dev, struct device_attribute *attr,
				     const char *buf, size_t count)
{
	lr_flag = !strcmp(buf, "right");
	return count;
}

static ssize_t cs43198_write_reg(struct device *dev, struct device_attribute *attr,
				 const char *buf, size_t count)
{
	unsigned int reg;
	u8 val;

	if (sscanf(buf, "%x %hhx", &reg, &val) != 2)
		return -EINVAL;
	cs43198_write_reg_both(reg, val);
	return count;
}

static ssize_t sys_set_reg_val(struct device *dev, struct device_attribute *attr,
			       const char *buf, size_t count)
{
	char cmd[12];
	unsigned int reg, n, i;
	u8 addr[4];
	u8 data = 0;
	struct i2c_msg msgs[2];

	if (sscanf(buf, "%11s %x %x\n", cmd, &reg, &n) != 3)
		return -EINVAL;

	if (!strncmp(cmd, "r", 1)) {
		for (i = 0; i < n; i++, reg++) {
			if (!this_i2c)
				continue;
			addr[0] = reg >> 16;
			addr[1] = reg >> 8;
			addr[2] = reg;
			addr[3] = 0;
			msgs[0].addr = this_i2c->addr;
			msgs[0].flags = 0;
			msgs[0].len = sizeof(addr);
			msgs[0].buf = addr;
			msgs[1].addr = this_i2c->addr;
			msgs[1].flags = I2C_M_RD;
			msgs[1].len = 1;
			msgs[1].buf = &data;
			i2c_transfer(this_i2c->adapter, msgs, 2);
		}
	} else if (!strncmp(cmd, "w", 1)) {
		cs43198_write_reg_both(reg, n);
	}
	return count;
}

static DEVICE_ATTR(write_lr_flag, 0200, NULL, cs43198_write_lr_flag);
static DEVICE_ATTR(write_reg_val, 0200, NULL, cs43198_write_reg);
static DEVICE_ATTR(reg_val, 0200, NULL, sys_set_reg_val);

static struct attribute *sys_codec_attributes[] = {
	&dev_attr_reg_val.attr,
	&dev_attr_write_lr_flag.attr,
	&dev_attr_write_reg_val.attr,
	NULL,
};

static const struct attribute_group sys_codec_group = {
	.attrs = sys_codec_attributes,
};

// --- I2C device -------------------------------------------------------------

static void cs43198_free_gpios(struct cs43198_pdata *pdata)
{
	if (gpio_is_valid(pdata->reset_gpio))
		gpio_free(pdata->reset_gpio);
	if (gpio_is_valid(pdata->power_gpio))
		gpio_free(pdata->power_gpio);
}

// Takes the power and reset pins, both low: the DACs stay off until a stream
// starts.
static int cs43198_platform_init(struct cs43198_pdata *pdata)
{
	int ret;

	if (gpio_is_valid(pdata->power_gpio)) {
		ret = gpio_request(pdata->power_gpio, "cs43198 power");
		if (ret < 0) {
			printk("cs43198: power pin %d request failed\n", pdata->power_gpio);
			goto err;
		}
		gpio_direction_output(pdata->power_gpio, 0);
		printk("cs43198: power pin %d low\n", pdata->power_gpio);
	}

	if (gpio_is_valid(pdata->reset_gpio)) {
		ret = gpio_request(pdata->reset_gpio, "cs43198 reset");
		if (ret < 0) {
			printk("cs43198: reset pin %d request failed\n", pdata->reset_gpio);
			if (gpio_is_valid(pdata->power_gpio))
				gpio_free(pdata->power_gpio);
			goto err;
		}
		gpio_direction_output(pdata->reset_gpio, 0);
		printk("cs43198: reset pin %d low\n", pdata->reset_gpio);
	}
	return 0;

err:
	printk("cs43198: pins failed %d\n", ret);
	return ret;
}

// The pins come from the device tree node when there is one, else from the
// module parameters.
static struct cs43198_pdata *cs43198_dt_pdata(struct device *dev)
{
	struct device_node *np = dev->of_node;
	struct cs43198_pdata *pdata;
	enum of_gpio_flags flags;

	pdata = devm_kzalloc(dev, sizeof(*pdata), GFP_KERNEL);
	if (!pdata) {
		printk("cs43198: no memory for the pins\n");
		return NULL;
	}

	pdata->power_gpio = of_get_named_gpio_flags(np, "cs43198,power-gpio", 0, &flags);
	if (!gpio_is_valid(pdata->power_gpio))
		printk("cs43198: no power pin in the device tree\n");
	else
		printk("cs43198: power pin %d from the device tree\n", pdata->power_gpio);

	pdata->reset_gpio = of_get_named_gpio_flags(np, "cs43198,reset-gpio", 0, &flags);
	if (!gpio_is_valid(pdata->reset_gpio))
		printk("cs43198: no reset pin in the device tree\n");
	else
		printk("cs43198: reset pin %d from the device tree\n", pdata->reset_gpio);

	return pdata;
}

static int cs43198_i2c_probe(struct i2c_client *client, const struct i2c_device_id *id)
{
	struct device *dev = &client->dev;
	struct cs43198_priv *cs43198;
	struct cs43198_pdata *pdata;
	int ret;

	cs43198 = devm_kzalloc(dev, sizeof(*cs43198), GFP_KERNEL);
	if (!cs43198) {
		ret = -ENOMEM;
		goto err;
	}

	if (dev->of_node) {
		pdata = cs43198_dt_pdata(dev);
		if (!pdata) {
			ret = -ENOMEM;
			goto err;
		}
	} else {
		pdata = dev->platform_data;
	}
	cs43198->pdata = pdata;
	i2c_set_clientdata(client, cs43198);
	this_i2c = client;

	ret = cs43198_platform_init(pdata);
	if (ret < 0) {
		printk("cs43198: pin setup failed\n");
		goto err_free;
	}

	mutex_init(&cs43198->reg_mutex);
	sysfs_create_group(&dev->kobj, &sys_codec_group);

	ret = snd_soc_register_codec(dev, &cs43198_codec_drv, &cs43198_dai_drv, 1);
	if (ret < 0) {
		printk("cs43198: codec register failed %d\n", ret);
		sysfs_remove_group(&dev->kobj, &sys_codec_group);
		cs43198_free_gpios(pdata);
		goto err_free;
	}

	g_cs43198 = cs43198;
	return 0;

err_free:
	this_i2c = NULL;
	i2c_set_clientdata(client, NULL);
	devm_kfree(dev, cs43198);
err:
	printk("cs43198: probe failed %d\n", ret);
	return ret;
}

static int cs43198_i2c_remove(struct i2c_client *client)
{
	struct cs43198_priv *cs43198 = i2c_get_clientdata(client);

	snd_soc_unregister_codec(&client->dev);
	sysfs_remove_group(&client->dev.kobj, &sys_codec_group);
	cs43198_free_gpios(cs43198->pdata);
	cs43198_dev_lock();
	g_cs43198 = NULL;
	cs43198_dev_unlock();
	devm_kfree(&client->dev, cs43198);
	i2c_set_clientdata(client, NULL);
	this_i2c = NULL;
	return 0;
}

static const struct i2c_device_id cs43198_i2c_id[] = {
	{ "cs43198", 0 },
	{ }
};
MODULE_DEVICE_TABLE(i2c, cs43198_i2c_id);

static struct i2c_driver cs43198_i2c_driver = {
	.driver = {
		.name = "cs43198",
		.owner = THIS_MODULE,
	},
	.probe = cs43198_i2c_probe,
	.remove = cs43198_i2c_remove,
	.id_table = cs43198_i2c_id,
};

static int __init cs43198_init(void)
{
	int ret;

	cs43198_data.reset_gpio = cs43198_rst_gpio;
	cs43198_data.power_gpio = cs43198_pwr_gpio;

	ret = i2c_add_driver(&cs43198_i2c_driver);
	if (ret) {
		printk(KERN_ERR "cs43198: i2c driver register failed %d\n", ret);
		return ret;
	}

	cs43198_i2c_dev = i2c_register_device(&cs43198_board_info, cs43198_i2c_bus_num);
	if (!cs43198_i2c_dev) {
		printk(KERN_ERR "cs43198: i2c device register failed\n");
		i2c_del_driver(&cs43198_i2c_driver);
		return -EINVAL;
	}
	return 0;
}
module_init(cs43198_init);

static void __exit cs43198_exit(void)
{
	i2c_unregister_device(cs43198_i2c_dev);
	i2c_del_driver(&cs43198_i2c_driver);
}
module_exit(cs43198_exit);

MODULE_DESCRIPTION("Two CS43131 DACs of the TempoTec V1");
MODULE_AUTHOR("Mattia D'Oronzo <doronzomattia26@icloud.com>");
MODULE_LICENSE("GPL");
