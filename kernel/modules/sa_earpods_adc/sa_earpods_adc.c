// SPDX-License-Identifier: GPL-2.0
// Changed for funeOS by seilent, 2026
#include <linux/atomic.h>
#include <linux/completion.h>
#include <linux/device.h>
#include <linux/errno.h>
#include <linux/hrtimer.h>
#include <linux/input.h>
#include <linux/kernel.h>
#include <linux/kthread.h>
#include <linux/ktime.h>
#include <linux/math64.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/mutex.h>
#include <linux/platform_device.h>
#include <linux/regulator/consumer.h>
#include <linux/sched.h>
#include <linux/seqlock.h>
#include <linux/slab.h>
#include <linux/string.h>
#include "remote_state.h"

extern int adc_enable(void);
extern int adc_disable(void);
extern int adc_read_channel_voltage(int ch);
extern int get_switch_status(const char *name);

#define FR_NAME		"earpods_adc"
#define FR_BINS		381
#define FR_FINE		200

static int sea_adc_channel = -1;
static char *sea_sdev_name;
static char *sea_pwr_name;
static int sea_play_pause_min = -1;
static int sea_play_pause_max = -1;
static int sea_volume_up_min = -1;
static int sea_volume_up_max = -1;
static int sea_volume_down_min = -1;
static int sea_volume_down_max = -1;
static int sea_poll_ms = 10;
static int sea_play_pause_press_hold_ms = 500;
static int sea_play_pause_press_hold_repeat_ms = 200;
static int sea_play_pause_release_reset_ms = 500;
static int sea_sense_channel = -1;
static int sea_sense_min = -1;
static int sea_sense_max = -1;
static int sea_remote_min = -1;
static int sea_remote_max = -1;
static int sea_band_min = -1;
static int sea_band_max = -1;
static int sea_stock_keys = -1;
static int sea_start_on = -1;

module_param(sea_adc_channel, int, 0644);
module_param(sea_sdev_name, charp, 0644);
module_param(sea_pwr_name, charp, 0644);
module_param(sea_play_pause_min, int, 0644);
module_param(sea_play_pause_max, int, 0644);
module_param(sea_volume_up_min, int, 0644);
module_param(sea_volume_up_max, int, 0644);
module_param(sea_volume_down_min, int, 0644);
module_param(sea_volume_down_max, int, 0644);
module_param(sea_poll_ms, int, 0644);
module_param(sea_play_pause_press_hold_ms, int, 0644);
module_param(sea_play_pause_press_hold_repeat_ms, int, 0644);
module_param(sea_play_pause_release_reset_ms, int, 0644);
module_param(sea_sense_channel, int, 0444);
module_param(sea_sense_min, int, 0444);
module_param(sea_sense_max, int, 0444);
module_param(sea_remote_min, int, 0444);
module_param(sea_remote_max, int, 0444);
module_param(sea_band_min, int, 0444);
module_param(sea_band_max, int, 0444);
module_param(sea_stock_keys, int, 0444);
module_param(sea_start_on, int, 0444);

static int loop_test;
static int prio;
module_param(loop_test, int, 0644);
module_param(prio, int, 0644);

struct fr_stats {
	u32 adc[FR_BINS];
	u32 sched[FR_BINS];
	u32 adc_max_us, sched_max_us;
	u32 reads, read_fails, backoffs;
	u32 probes, retries, rechecks, rail_err, plug_low;
	u64 cpu_ns, wall_ns;
};

struct fr_priv {
	struct platform_device *pdev;
	struct regulator *reg;
	struct input_dev *input;
	struct task_struct *task;
	struct mutex bias_lock;
	struct completion parked;
	struct remote m;
	struct remote_cfg cfg;
	atomic_t req;
	atomic_t rearm;
	int stopping;
	int suspending;
	int group;
	char *sdev, *pwr;
	int ch1, ch2;
	ktime_t load_kt;
	u64 cpu0;
	seqcount_t seq;
	struct fr_stats st;
};

static struct fr_priv *fr;
static struct remote_cfg fr_cfg;
static struct platform_device *fr_dev;
static int fr_state = RS_INIT;
static atomic_t fr_passes = ATOMIC_INIT(0);
static atomic_t fr_last_ms = ATOMIC_INIT(0);
static int fr_rail_at_load;
static int fr_bias_on;
static int fr_ch1_mv = -1;
static int fr_ch2_mv = -1;
static atomic_t fr_plug_low = ATOMIC_INIT(0);
static ktime_t fr_load_kt;

static const char *const fr_names[] = {
	[RS_INIT] = "init",
	[RS_UNPLUGGED] = "unplugged",
	[RS_SEATED] = "seated",
	[RS_PROBE] = "probe",
	[RS_REMOTE] = "remote",
	[RS_RECHECK] = "recheck",
	[RS_NONE] = "none",
	[RS_OFF] = "off",
};

static u32 fr_ms(void)
{
	return (u32)ktime_to_ms(ktime_sub(ktime_get(), fr_load_kt));
}

static int fr_ro_set(const char *val, const struct kernel_param *kp)
{
	return -EPERM;
}

static int fr_state_get(char *buf, const struct kernel_param *kp)
{
	int s = READ_ONCE(fr_state);

	if (s < 0 || s >= ARRAY_SIZE(fr_names))
		return sprintf(buf, "%d\n", s);
	return sprintf(buf, "%s\n", fr_names[s]);
}

static int fr_last_get(char *buf, const struct kernel_param *kp)
{
	u32 now = fr_ms();

	if (!atomic_read(&fr_passes))
		return sprintf(buf, "%u\n", now);
	return sprintf(buf, "%u\n", now - (u32)atomic_read(&fr_last_ms));
}

static int fr_atomic_get(char *buf, const struct kernel_param *kp)
{
	return sprintf(buf, "%d\n", atomic_read((atomic_t *)kp->arg));
}

static int fr_int_get(char *buf, const struct kernel_param *kp)
{
	return sprintf(buf, "%d\n", READ_ONCE(*(int *)kp->arg));
}

static const struct kernel_param_ops fr_state_ops = { .set = fr_ro_set, .get = fr_state_get };
static const struct kernel_param_ops fr_last_ops = { .set = fr_ro_set, .get = fr_last_get };
static const struct kernel_param_ops fr_atomic_ops = { .set = fr_ro_set, .get = fr_atomic_get };
static const struct kernel_param_ops fr_int_ops = { .set = fr_ro_set, .get = fr_int_get };
module_param_cb(state, &fr_state_ops, NULL, 0444);
module_param_cb(last_pass_ms, &fr_last_ops, NULL, 0444);
module_param_cb(passes, &fr_atomic_ops, &fr_passes, 0444);
module_param_cb(rail_at_load, &fr_int_ops, &fr_rail_at_load, 0444);
module_param_cb(bias_on, &fr_int_ops, &fr_bias_on, 0444);
module_param_cb(plug_low, &fr_atomic_ops, &fr_plug_low, 0444);
module_param_cb(ch1_mv, &fr_int_ops, &fr_ch1_mv, 0444);
module_param_cb(ch2_mv, &fr_int_ops, &fr_ch2_mv, 0444);

static u32 fr_us(s64 ns)
{
	if (ns <= 0)
		return 0;
	if (ns >= (s64)U32_MAX * 1000)
		return U32_MAX;
	return (u32)div_s64(ns, 1000);
}

static int fr_bin(s64 ns)
{
	u32 us = fr_us(ns);

	if (us < FR_FINE * 100)
		return us / 100;
	if (us < 200000)
		return FR_FINE + (us - FR_FINE * 100) / 1000;
	return FR_BINS - 1;
}

static int fr_bin_us(int b)
{
	return b < FR_FINE ? b * 100 : FR_FINE * 100 + (b - FR_FINE) * 1000;
}

static int fr_read(struct fr_priv *p, int ch, ktime_t want, s64 *adc_ns, s64 *sched_ns)
{
	ktime_t t0 = ktime_get();
	int v = adc_read_channel_voltage(ch);

	*adc_ns = ktime_to_ns(ktime_sub(ktime_get(), t0));
	*sched_ns = ktime_to_ns(ktime_sub(t0, want));
	return v;
}

static void fr_record(struct fr_priv *p, int n, const s64 *adc_ns, const s64 *sched_ns)
{
	struct fr_stats *s = &p->st;
	int i;
	u32 us;

	for (i = 0; i < n; i++) {
		s->adc[fr_bin(adc_ns[i])]++;
		us = fr_us(adc_ns[i]);
		if (us > s->adc_max_us)
			s->adc_max_us = us;
		if (i)
			continue;
		s->sched[fr_bin(sched_ns[i])]++;
		us = fr_us(sched_ns[i]);
		if (us > s->sched_max_us)
			s->sched_max_us = us;
	}
}

static void fr_keys(struct fr_priv *p, const struct remote_out *o)
{
	int i;

	for (i = 0; i < o->nkeys; i++) {
		input_report_key(p->input, o->keys[i].code, o->keys[i].value);
		input_sync(p->input);
	}
}

static void fr_rail(struct fr_priv *p, int want, struct remote_out *o)
{
	int ret;

	mutex_lock(&p->bias_lock);
	if (want == p->m.bias_on || (want && (READ_ONCE(p->stopping) || READ_ONCE(p->suspending)))) {
		mutex_unlock(&p->bias_lock);
		return;
	}
	ret = want ? regulator_enable(p->reg) : regulator_disable(p->reg);
	if (remote_rail(&p->m, want, ret, o))
		printk(KERN_ERR "funeos-remote: %s %s failed %d, rail_err %u\n", p->pwr,
		       want ? "enable" : "disable", ret, p->m.rail_err);
	WRITE_ONCE(fr_bias_on, p->m.bias_on);
	mutex_unlock(&p->bias_lock);
}

static void fr_prio(int *applied)
{
	struct sched_param sp = { .sched_priority = 1 };
	struct sched_param zero = { .sched_priority = 0 };
	int want = READ_ONCE(prio);

	if (want == *applied)
		return;
	if (want == 2) {
		sched_setscheduler(current, SCHED_FIFO, &sp);
	} else {
		sched_setscheduler(current, SCHED_NORMAL, &zero);
		set_user_nice(current, want == 1 ? 0 : 19);
	}
	*applied = want;
}

static void fr_park(struct fr_priv *p)
{
	struct remote_out o = { 0 };

	if (p->m.bias_on)
		fr_rail(p, 0, &o);
	rs_release(&p->m, &o);
	fr_keys(p, &o);
	complete(&p->parked);
	for (;;) {
		set_current_state(TASK_INTERRUPTIBLE);
		if (kthread_should_stop() || (!READ_ONCE(p->stopping) && !READ_ONCE(p->suspending)))
			break;
		schedule();
	}
	__set_current_state(TASK_RUNNING);
}

static u32 fr_pass(struct fr_priv *p, ktime_t want)
{
	struct remote_in in = { 0 };
	struct remote_out o = { 0 };
	s64 adc_ns[4], sched_ns[4];
	int n = 0;
	ktime_t now = ktime_get();
	u64 cpu;

	in.now = (u32)ktime_to_us(now);
	if (atomic_xchg(&p->rearm, 0) && p->m.state != RS_OFF) {
		p->m.now = in.now;
		rs_release(&p->m, &o);
		rs_enter(&p->m, RS_UNPLUGGED);
	}
	in.have = remote_due(&p->m, in.now);
	in.req = atomic_read(&p->req);
	if (in.have & REMOTE_RD_SW)
		in.sw = get_switch_status(p->sdev);
	if (in.have & REMOTE_RD_CH1) {
		in.ch1 = fr_read(p, p->ch1, want, &adc_ns[n], &sched_ns[n]);
		WRITE_ONCE(fr_ch1_mv, in.ch1);
		n++;
	}
	if (in.have & REMOTE_RD_CH2) {
		in.ch2 = fr_read(p, p->ch2, want, &adc_ns[n], &sched_ns[n]);
		WRITE_ONCE(fr_ch2_mv, in.ch2);
		n++;
	}
	if (READ_ONCE(loop_test) && !(in.have & (REMOTE_RD_CH1 | REMOTE_RD_CH2))) {
		WRITE_ONCE(fr_ch1_mv, fr_read(p, p->ch1, want, &adc_ns[n], &sched_ns[n]));
		n++;
		WRITE_ONCE(fr_ch2_mv, fr_read(p, p->ch2, want, &adc_ns[n], &sched_ns[n]));
		n++;
	}
	remote_step(&p->m, &in, &o);
	if (o.bias != p->m.bias_on)
		fr_rail(p, o.bias, &o);
	fr_keys(p, &o);
	if (o.plug_low) {
		atomic_inc(&fr_plug_low);
		printk(KERN_INFO "funeos-remote: plug sense low\n");
	}
	if (o.sw_neg)
		printk(KERN_INFO "funeos-remote: switch %s read %d, not plugged\n", p->sdev, in.sw);
	WRITE_ONCE(fr_state, p->m.state);
	atomic_set(&fr_last_ms, (int)fr_ms());
	atomic_inc(&fr_passes);
	cpu = current->se.sum_exec_runtime;
	preempt_disable();
	write_seqcount_begin(&p->seq);
	fr_record(p, n, adc_ns, sched_ns);
	p->st.reads = p->m.reads;
	p->st.read_fails = p->m.read_fails;
	p->st.backoffs = p->m.backoffs;
	p->st.probes = p->m.probes;
	p->st.retries = p->m.retries;
	p->st.rechecks = p->m.rechecks;
	p->st.rail_err = p->m.rail_err;
	p->st.plug_low = p->m.plug_low;
	p->st.cpu_ns = cpu - p->cpu0;
	p->st.wall_ns = ktime_to_ns(ktime_sub(now, p->load_kt));
	write_seqcount_end(&p->seq);
	preempt_enable();
	return o.next;
}

static int fr_thread(void *arg)
{
	struct fr_priv *p = arg;
	ktime_t want = ktime_get(), at;
	int applied = -1, d;
	u32 next;

	p->cpu0 = current->se.sum_exec_runtime;
	while (!kthread_should_stop()) {
		if (READ_ONCE(p->stopping) || READ_ONCE(p->suspending)) {
			fr_park(p);
			want = ktime_get();
			continue;
		}
		fr_prio(&applied);
		next = fr_pass(p, want);
		at = ktime_get();
		d = (int)(next - (u32)ktime_to_us(at));
		if (READ_ONCE(loop_test) && d > p->cfg.poll_ms * 1000)
			d = p->cfg.poll_ms * 1000;
		if (d < 0)
			d = 0;
		want = ktime_add_us(at, d);
		set_current_state(TASK_INTERRUPTIBLE);
		if (!kthread_should_stop() && !READ_ONCE(p->stopping) && !READ_ONCE(p->suspending) &&
		    atomic_read(&p->req) == (p->m.state != RS_OFF) && !atomic_read(&p->rearm)) {
			if (p->m.state == RS_OFF && !p->m.bias_on && !READ_ONCE(loop_test))
				schedule();
			else
				schedule_hrtimeout_range(&want, 500 * NSEC_PER_USEC, HRTIMER_MODE_ABS);
		}
		__set_current_state(TASK_RUNNING);
	}
	return 0;
}

static ssize_t earpods_adc_sw_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return sprintf(buf, "%d\n", atomic_read(&fr->req));
}

static ssize_t earpods_adc_sw_store(struct device *dev, struct device_attribute *attr, const char *buf,
				    size_t count)
{
	atomic_set(&fr->req, strncmp(buf, "on", 2) == 0);
	if (fr->task)
		wake_up_process(fr->task);
	return count;
}

static u32 fr_pct(const u32 *h, u32 part)
{
	u64 total = 0, c = 0, want;
	int b;

	for (b = 0; b < FR_BINS; b++)
		total += h[b];
	if (!total)
		return 0;
	want = div64_u64(total * part + 99999, 100000);
	for (b = 0; b < FR_BINS; b++) {
		c += h[b];
		if (c >= want)
			return fr_bin_us(b + 1);
	}
	return fr_bin_us(FR_BINS);
}

static ssize_t fr_format(const struct fr_stats *s, char *buf)
{
	u64 permille = s->wall_ns ? div64_u64(s->cpu_ns * 1000, s->wall_ns) : 0;

	return scnprintf(buf, PAGE_SIZE,
			 "reads %u\nread_fails %u\nbackoffs %u\nprobes %u\nretries %u\nrechecks %u\nrail_err %u\n"
			 "plug_low %u\ncpu_ns %llu\nwall_ns %llu\ncpu_permille %llu\n"
			 "sched_p50_us %u\nsched_p99_us %u\nsched_p999_us %u\nsched_max_us %u\n"
			 "adc_p50_us %u\nadc_p99_us %u\nadc_p999_us %u\nadc_max_us %u\n",
			 s->reads, s->read_fails, s->backoffs, s->probes, s->retries, s->rechecks, s->rail_err,
			 s->plug_low, s->cpu_ns, s->wall_ns, permille,
			 fr_pct(s->sched, 50000), fr_pct(s->sched, 99000), fr_pct(s->sched, 99900), s->sched_max_us,
			 fr_pct(s->adc, 50000), fr_pct(s->adc, 99000), fr_pct(s->adc, 99900), s->adc_max_us);
}

static ssize_t remote_stats_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	unsigned int sq;
	ssize_t n;

	do {
		sq = read_seqcount_begin(&fr->seq);
		n = fr_format(&fr->st, buf);
	} while (read_seqcount_retry(&fr->seq, sq));
	return n;
}

static DEVICE_ATTR_RW(earpods_adc_sw);
static DEVICE_ATTR_RO(remote_stats);

static struct attribute *fr_attrs[] = {
	&dev_attr_earpods_adc_sw.attr,
	&dev_attr_remote_stats.attr,
	NULL,
};

static const struct attribute_group fr_group = {
	.name = FR_NAME,
	.attrs = fr_attrs,
};

static int fr_sw(void *x)
{
	return get_switch_status(((struct fr_priv *)x)->sdev);
}

static int fr_adc_on(void *x)
{
	return adc_enable();
}

static void fr_adc_off(void *x)
{
	adc_disable();
}

static int fr_get(void *x)
{
	struct fr_priv *p = x;
	struct regulator *reg = regulator_get_exclusive(&p->pdev->dev, p->pwr);

	if (IS_ERR(reg))
		return PTR_ERR(reg);
	p->reg = reg;
	return 0;
}

static void fr_put(void *x)
{
	struct fr_priv *p = x;

	regulator_put(p->reg);
	p->reg = NULL;
}

static int fr_is_on(void *x)
{
	return regulator_is_enabled(((struct fr_priv *)x)->reg);
}

static int fr_off(void *x)
{
	return regulator_disable(((struct fr_priv *)x)->reg);
}

static int fr_input_add(void *x)
{
	static const int codes[] = { RK_NEXT, RK_PREV, RK_PLAY, RK_FF, RK_REW, RK_VOLDOWN, RK_VOLUP };
	struct fr_priv *p = x;
	struct input_dev *in = input_allocate_device();
	int i, e;

	if (!in)
		return -ENOMEM;
	in->name = FR_NAME;
	in->phys = "earpods-adc/input0";
	in->id.bustype = BUS_HOST;
	in->id.vendor = 1;
	in->id.product = 2;
	in->id.version = 0x100;
	in->dev.parent = &p->pdev->dev;
	for (i = 0; i < ARRAY_SIZE(codes); i++)
		input_set_capability(in, EV_KEY, codes[i]);
	e = input_register_device(in);
	if (e) {
		input_free_device(in);
		return e;
	}
	p->input = in;
	return 0;
}

static void fr_input_del(void *x)
{
	struct fr_priv *p = x;

	input_unregister_device(p->input);
	p->input = NULL;
}

static int fr_group_add(void *x)
{
	struct fr_priv *p = x;
	int e = sysfs_create_group(&p->pdev->dev.kobj, &fr_group);

	p->group = !e;
	return e;
}

static void fr_group_del(void *x)
{
	struct fr_priv *p = x;

	if (p->group)
		sysfs_remove_group(&p->pdev->dev.kobj, &fr_group);
	p->group = 0;
}

static int fr_start(void *x)
{
	struct fr_priv *p = x;
	struct task_struct *t = kthread_run(fr_thread, p, "fe-remote");

	if (IS_ERR(t))
		return PTR_ERR(t);
	p->task = t;
	return 0;
}

static void fr_fail(void *x, int step, int err)
{
	printk(KERN_ERR "funeos-remote: probe step %d failed %d\n", step, err);
}

static void fr_load(void *x, int on)
{
	printk(KERN_INFO "funeos-remote: %s %s at load\n", ((struct fr_priv *)x)->pwr, on ? "on" : "off");
}

static int fr_config(struct remote_cfg *c)
{
	struct remote_param p = {
		.key_min = { sea_play_pause_min, sea_volume_up_min, sea_volume_down_min },
		.key_max = { sea_play_pause_max, sea_volume_up_max, sea_volume_down_max },
		.poll_ms = sea_poll_ms,
		.hold_ms = sea_play_pause_press_hold_ms,
		.repeat_ms = sea_play_pause_press_hold_repeat_ms,
		.reset_ms = sea_play_pause_release_reset_ms,
		.sense_min = sea_sense_min,
		.sense_max = sea_sense_max,
		.remote_min = sea_remote_min,
		.remote_max = sea_remote_max,
		.band_min = sea_band_min,
		.band_max = sea_band_max,
		.stock_keys = sea_stock_keys,
		.start_on = sea_start_on,
	};

	return remote_config(c, &p);
}

static int fr_probe(struct platform_device *pdev)
{
	struct fr_priv *p;
	struct remote_ops op = {
		.sw = fr_sw,
		.adc_on = fr_adc_on,
		.adc_off = fr_adc_off,
		.get = fr_get,
		.put = fr_put,
		.is_on = fr_is_on,
		.off = fr_off,
		.input_add = fr_input_add,
		.input_del = fr_input_del,
		.group_add = fr_group_add,
		.group_del = fr_group_del,
		.thread = fr_start,
		.fail = fr_fail,
		.load = fr_load,
	};
	int e;

	p = kzalloc(sizeof(*p), GFP_KERNEL);
	if (!p) {
		fr_fail(NULL, 0, -ENOMEM);
		return -ENOMEM;
	}
	p->pdev = pdev;
	p->sdev = kstrdup(sea_sdev_name, GFP_KERNEL);
	p->pwr = kstrdup(sea_pwr_name, GFP_KERNEL);
	p->ch1 = sea_sense_channel;
	p->ch2 = sea_adc_channel;
	if (!p->sdev || !p->pwr) {
		fr_fail(NULL, 0, -ENOMEM);
		e = -ENOMEM;
		goto free;
	}
	mutex_init(&p->bias_lock);
	init_completion(&p->parked);
	seqcount_init(&p->seq);
	atomic_set(&p->req, fr_cfg.start_on);
	p->load_kt = fr_load_kt;
	p->cfg = fr_cfg;
	remote_init(&p->m, &p->cfg, (u32)ktime_to_us(ktime_get()));
	op.ctx = p;
	fr = p;
	platform_set_drvdata(pdev, p);
	e = remote_probe(&op, &fr_rail_at_load, &p->m.rail_err);
	if (!e)
		return 0;
	fr = NULL;
free:
	kfree(p->sdev);
	kfree(p->pwr);
	kfree(p);
	return e;
}

static void fr_halt(struct fr_priv *p, int *flag)
{
	reinit_completion(&p->parked);
	WRITE_ONCE(*flag, 1);
	wake_up_process(p->task);
	wait_for_completion_timeout(&p->parked, msecs_to_jiffies(500));
	if (mutex_trylock(&p->bias_lock)) {
		if (p->m.bias_on && !regulator_disable(p->reg))
			p->m.bias_on = 0;
		WRITE_ONCE(fr_bias_on, p->m.bias_on);
		mutex_unlock(&p->bias_lock);
	} else {
		printk(KERN_ERR "funeos-remote: bias lock held at stop, rail left to the thread\n");
	}
}

static int fr_remove(struct platform_device *pdev)
{
	struct fr_priv *p = platform_get_drvdata(pdev);

	reinit_completion(&p->parked);
	WRITE_ONCE(p->stopping, 1);
	wake_up_process(p->task);
	fr_group_del(p);
	wait_for_completion_timeout(&p->parked, msecs_to_jiffies(500));
	kthread_stop(p->task);
	mutex_lock(&p->bias_lock);
	if (p->m.bias_on && !regulator_disable(p->reg))
		p->m.bias_on = 0;
	WRITE_ONCE(fr_bias_on, p->m.bias_on);
	mutex_unlock(&p->bias_lock);
	fr_input_del(p);
	fr_put(p);
	adc_disable();
	fr = NULL;
	kfree(p->sdev);
	kfree(p->pwr);
	kfree(p);
	return 0;
}

static void fr_shutdown(struct platform_device *pdev)
{
	struct fr_priv *p = platform_get_drvdata(pdev);

	if (p)
		fr_halt(p, &p->stopping);
}

static int fr_suspend(struct device *dev)
{
	struct fr_priv *p = dev_get_drvdata(dev);

	fr_halt(p, &p->suspending);
	return 0;
}

static int fr_resume(struct device *dev)
{
	struct fr_priv *p = dev_get_drvdata(dev);

	atomic_set(&p->rearm, 1);
	WRITE_ONCE(p->suspending, 0);
	wake_up_process(p->task);
	return 0;
}

static SIMPLE_DEV_PM_OPS(fr_pm, fr_suspend, fr_resume);

static struct platform_driver fr_drv = {
	.remove = fr_remove,
	.shutdown = fr_shutdown,
	.driver = {
		.name = FR_NAME,
		.pm = &fr_pm,
	},
};

static int __init fr_init(void)
{
	int e;

	BUILD_BUG_ON(RK_VOLDOWN != KEY_VOLUMEDOWN || RK_VOLUP != KEY_VOLUMEUP || RK_NEXT != KEY_NEXTSONG);
	BUILD_BUG_ON(RK_PLAY != KEY_PLAYPAUSE || RK_PREV != KEY_PREVIOUSSONG || RK_REW != KEY_REWIND);
	BUILD_BUG_ON(RK_FF != KEY_FASTFORWARD);
	fr_load_kt = ktime_get();
	if (sea_adc_channel < 0 || sea_sense_channel < 0 || !sea_sdev_name || !sea_pwr_name || fr_config(&fr_cfg)) {
		printk(KERN_ERR "funeos-remote: params error\n");
		return -EINVAL;
	}
	fr_dev = platform_device_register_simple(FR_NAME, -1, NULL, 0);
	if (IS_ERR(fr_dev)) {
		e = PTR_ERR(fr_dev);
		printk(KERN_ERR "funeos-remote: device register failed %d\n", e);
		return e;
	}
	e = platform_driver_probe(&fr_drv, fr_probe);
	if (e) {
		platform_device_unregister(fr_dev);
		return e;
	}
	return 0;
}

static void __exit fr_exit(void)
{
	platform_driver_unregister(&fr_drv);
	platform_device_unregister(fr_dev);
}

module_init(fr_init);
module_exit(fr_exit);

MODULE_ALIAS("platform:" FR_NAME);
MODULE_DESCRIPTION("In line remote and mic bias of the TempoTec V1 and the HiBy R1");
MODULE_AUTHOR("seilent <github@seilent.net>");
MODULE_LICENSE("GPL");
