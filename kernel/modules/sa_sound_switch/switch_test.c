// SPDX-License-Identifier: GPL-2.0
#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

#define __init
#define __exit
#define KERN_ERR "E "
#define KERN_INFO "I "
#define GFP_KERNEL 0
#define container_of(p, t, m) ((t *)((char *)(p) - offsetof(t, m)))
#define module_param(n, t, p) struct st_none
#define module_param_cb(n, o, a, p) struct st_none
#define EXPORT_SYMBOL(s) struct st_none
#define module_init(f) struct st_none
#define module_exit(f) struct st_none
#define MODULE_DESCRIPTION(s) struct st_none
#define MODULE_AUTHOR(s) struct st_none
#define MODULE_LICENSE(s) struct st_none

struct kernel_param_ops {
	int none;
};

struct kobject {
	int none;
};

struct device {
	void *platform_data;
	void *driver_data;
	void (*release)(struct device *dev);
	struct kobject kobj;
};

struct platform_device {
	const char *name;
	int id;
	struct device dev;
};

struct dev_pm_ops {
	int (*suspend)(struct device *dev);
	int (*resume)(struct device *dev);
};

struct platform_driver {
	int (*probe)(struct platform_device *pdev);
	int (*remove)(struct platform_device *pdev);
	void (*shutdown)(struct platform_device *pdev);
	struct {
		const char *name;
		const struct dev_pm_ops *pm;
	} driver;
};

#define SIMPLE_DEV_PM_OPS(n, s, r) const struct dev_pm_ops n = { .suspend = s, .resume = r }

struct attribute {
	const char *name;
};

struct attribute_group {
	struct attribute **attrs;
};

struct device_attribute {
	struct attribute attr;
	ssize_t (*show)(struct device *dev, struct device_attribute *attr, char *buf);
	ssize_t (*store)(struct device *dev, struct device_attribute *attr, const char *buf, size_t count);
};

#define DEVICE_ATTR(n, m, s, w) struct device_attribute dev_attr_##n = { { #n }, s, w }

struct switch_dev {
	const char *name;
	ssize_t (*print_name)(struct switch_dev *sdev, char *buf);
	int state;
};

struct work_struct {
	void (*func)(struct work_struct *work);
};

struct delayed_work {
	struct work_struct work;
	int queued;
	unsigned long delay;
};

#define INIT_DELAYED_WORK(w, f) ((w)->work.func = (f), (w)->queued = 0)
#define to_delayed_work(w) container_of(w, struct delayed_work, work)

static int st_wq;
static void *system_wq = &st_wq;

static char kmsg[16384];
static size_t kmsg_n;
static int allocs, gpios, adcs, switches, groups, devices, sets, set_state;
static int fail_gpio, fail_switch, fail_group, fail_adc;
static int gpio_level[512];
static int adc_mv[4];
static struct platform_device *registered, *bound_dev;
static struct platform_driver *bound_drv;

static int printk(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

static int printk(const char *fmt, ...)
{
	va_list ap;
	int n;

	va_start(ap, fmt);
	n = vsnprintf(kmsg + kmsg_n, sizeof(kmsg) - kmsg_n, fmt, ap);
	va_end(ap);
	if (n > 0)
		kmsg_n += (size_t)n < sizeof(kmsg) - kmsg_n ? (size_t)n : sizeof(kmsg) - kmsg_n - 1;
	return n;
}

static int overruns;

static void *kzalloc(size_t n, int flags)
{
	size_t *h = calloc(1, sizeof(size_t) + n + 32);

	if (!h)
		return NULL;
	allocs++;
	*h = n;
	memset((char *)(h + 1) + n, 0xa5, 32);
	return h + 1;
}

static void kfree(void *p)
{
	size_t *h = (size_t *)p - 1;
	const unsigned char *c;
	int i;

	if (!p)
		return;
	allocs--;
	c = (const unsigned char *)p + *h;
	for (i = 0; i < 32; i++)
		if (c[i] != 0xa5)
			overruns++;
	free(h);
}

static unsigned long msecs_to_jiffies(int ms)
{
	return (unsigned long)ms;
}

static int gpio_request(int gpio, const char *label)
{
	if (fail_gpio == gpio + 1)
		return -EBUSY;
	gpios++;
	return 0;
}

static void gpio_free(int gpio)
{
	gpios--;
}

static int gpio_direction_input(int gpio)
{
	return 0;
}

static int gpio_get_value(int gpio)
{
	return gpio_level[gpio];
}

static int switch_dev_register(struct switch_dev *sdev)
{
	if (fail_switch && !strcmp(sdev->name, "headset"))
		return -EEXIST;
	switches++;
	return 0;
}

static void switch_dev_unregister(struct switch_dev *sdev)
{
	switches--;
}

static void switch_set_state(struct switch_dev *sdev, int state)
{
	sdev->state = state;
	set_state = state;
	sets++;
}

static int sysfs_create_group(struct kobject *kobj, const struct attribute_group *grp)
{
	if (fail_group)
		return -ENOMEM;
	groups++;
	return 0;
}

static void sysfs_remove_group(struct kobject *kobj, const struct attribute_group *grp)
{
	groups--;
}

static bool queue_delayed_work(void *wq, struct delayed_work *w, unsigned long delay)
{
	w->queued = 1;
	w->delay = delay;
	return true;
}

static bool cancel_delayed_work_sync(struct delayed_work *w)
{
	w->queued = 0;
	return true;
}

static void *dev_get_platdata(const struct device *dev)
{
	return dev->platform_data;
}

static void *dev_get_drvdata(const struct device *dev)
{
	return dev->driver_data;
}

static void platform_set_drvdata(struct platform_device *pdev, void *data)
{
	pdev->dev.driver_data = data;
}

static void *platform_get_drvdata(const struct platform_device *pdev)
{
	return pdev->dev.driver_data;
}

static int platform_device_register(struct platform_device *pdev)
{
	registered = pdev;
	devices++;
	return 0;
}

static void platform_device_unregister(struct platform_device *pdev)
{
	if (bound_dev == pdev) {
		bound_drv->remove(pdev);
		bound_dev = NULL;
		bound_drv = NULL;
	}
	registered = NULL;
	devices--;
}

static int platform_driver_probe(struct platform_driver *drv, int (*probe)(struct platform_device *pdev))
{
	if (!registered || probe(registered))
		return -ENODEV;
	bound_dev = registered;
	bound_drv = drv;
	return 0;
}

static void platform_driver_unregister(struct platform_driver *drv)
{
}

#include "sa_sound_switch.c"

const struct kernel_param_ops param_gpio_ops;

int gpio_set_func(int gpio, int func)
{
	return 0;
}

int adc_enable(void)
{
	if (fail_adc)
		return -EIO;
	adcs++;
	return 0;
}

int adc_disable(void)
{
	adcs--;
	return 0;
}

int adc_read_channel_voltage(int channel)
{
	return adc_mv[channel];
}

static int checks, failed;

#define CHECK(c, ...) do { \
	checks++; \
	if (!(c)) { \
		failed++; \
		printf("FAIL %s:%d: ", __FILE__, __LINE__); \
		printf(__VA_ARGS__); \
		printf("\n"); \
	} \
} while (0)

static int lines(const char *s)
{
	const char *p = kmsg;
	int n = 0;

	while ((p = strstr(p, s))) {
		n++;
		p += strlen(s);
	}
	return n;
}

static void reset(int min)
{
	memset(kmsg, 0, sizeof(kmsg));
	kmsg_n = 0;
	allocs = gpios = adcs = switches = groups = devices = sets = overruns = 0;
	set_state = -1;
	fail_gpio = fail_switch = fail_group = fail_adc = 0;
	memset(gpio_level, 0, sizeof(gpio_level));
	memset(adc_mv, 0, sizeof(adc_mv));
	sass_debounce_time = 200;
	sass_headset_det_gpio = sass_balance_det_gpio = sass_lineout_det_gpio = sass_balancelo_det_gpio = -1;
	sass_headset_en_level = 1;
	sass_headset_adc_channel = 1;
	sass_headset_adc_min = min;
	sass_headset_adc_max = 3300;
	sass_headset_adc_range_state = 1;
	sass_balance_adc_channel = sass_lineout_adc_channel = sass_balancelo_adc_channel = -1;
}

static void poll(int mv, int n)
{
	adc_mv[1] = mv;
	while (n--)
		switch_work_schedule(&gp_switch->work.work);
}

static void released(const char *what)
{
	CHECK(!allocs && !gpios && !adcs && !switches && !groups && !devices,
	      "%s: allocs %d gpios %d adcs %d switches %d groups %d devices %d", what, allocs, gpios, adcs,
	      switches, groups, devices);
	CHECK(!bound_dev && !gp_switch, "%s: still bound", what);
	CHECK(!overruns, "%s: %d bytes written past an allocation", what, overruns);
	CHECK(get_switch_status("headset") < 0, "%s: headset reads %d after the load failed", what,
	      get_switch_status("headset"));
}

static void load_r1(void)
{
	reset(2800);
	CHECK(sass_init() == 0, "r1 load");
	CHECK(switches == 1 && adcs == 1 && groups == 1 && devices == 1, "r1 load: switches %d adcs %d groups %d",
	      switches, adcs, groups);
	CHECK(gp_switch->work.queued && gp_switch->work.delay == 200, "r1 load: poll queued %d delay %lu",
	      gp_switch->work.queued, gp_switch->work.delay);
	CHECK(lines("I sa_sound_switch: headset on adc channel 1\n") == 1, "r1 load line: %s", kmsg);
	poll(3290, 2);
	CHECK(!sets, "plugged twice: %d reports", sets);
	poll(3290, 1);
	CHECK(sets == 1 && set_state == 1, "plugged three times: %d reports, state %d", sets, set_state);
	CHECK(get_switch_status("headset") == 1, "headset reads %d", get_switch_status("headset"));
	poll(3290, 1);
	poll(1200, 2);
	poll(3290, 1);
	CHECK(sets == 1, "two low reads report %d", sets);
	poll(-EBUSY, 5);
	CHECK(sets == 1 && get_switch_status("headset") == 1, "failed reads: %d reports, headset %d", sets,
	      get_switch_status("headset"));
	CHECK(lines("E sa_sound_switch: headset read failed -16\n") == 1, "failed read lines: %s", kmsg);
	poll(3290, 1);
	poll(-EBUSY, 1);
	CHECK(lines("E sa_sound_switch: headset read failed -16\n") == 2, "a new run of failed reads logs again");
	poll(0, 3);
	CHECK(sets == 2 && set_state == 0 && get_switch_status("headset") == 0, "unplugged: %d reports, state %d",
	      sets, set_state);
	CHECK(get_switch_status("lineout") == -ENOENT, "lineout reads %d", get_switch_status("lineout"));
	CHECK(get_switch_status("headsetx") == -ENOENT, "headsetx reads %d", get_switch_status("headsetx"));
	CHECK(get_switch_status(NULL) < 0, "no name reads %d", get_switch_status(NULL));
	switch_drv.driver.pm->suspend(&switch_dev.dev);
	CHECK(!adcs && !gp_switch->work.queued, "suspend: adcs %d queued %d", adcs, gp_switch->work.queued);
	switch_drv.driver.pm->resume(&switch_dev.dev);
	CHECK(adcs == 1 && gp_switch->work.queued, "resume: adcs %d queued %d", adcs, gp_switch->work.queued);
	sass_exit();
	released("r1 unload");
}

static void load_v1(void)
{
	reset(0);
	CHECK(sass_init() == 0, "v1 load");
	poll(0, 3);
	CHECK(sets == 1 && set_state == 1, "v1: 0 mV reads plugged, %d reports, state %d", sets, set_state);
	poll(3300, 3);
	CHECK(sets == 2 && set_state == 0, "v1: 3300 mV reads unplugged, %d reports, state %d", sets, set_state);
	sass_exit();
	released("v1 unload");
}

static void load_pin(void)
{
	reset(0);
	sass_headset_det_gpio = 40;
	sass_headset_adc_channel = -1;
	CHECK(sass_init() == 0, "pin load");
	CHECK(gpios == 1 && !adcs, "pin load: gpios %d adcs %d", gpios, adcs);
	gpio_level[40] = 1;
	switch_work_schedule(&gp_switch->work.work);
	switch_work_schedule(&gp_switch->work.work);
	switch_work_schedule(&gp_switch->work.work);
	CHECK(sets == 1 && set_state == 1, "pin high: %d reports, state %d", sets, set_state);
	gpio_level[40] = -EIO;
	switch_work_schedule(&gp_switch->work.work);
	switch_work_schedule(&gp_switch->work.work);
	switch_work_schedule(&gp_switch->work.work);
	CHECK(sets == 1 && get_switch_status("headset") == 1, "pin read failed: %d reports, headset %d", sets,
	      get_switch_status("headset"));
	CHECK(lines("E sa_sound_switch: headset read failed -5\n") == 1, "pin failed read line: %s", kmsg);
	sass_exit();
	released("pin unload");
}

static void fail_cases(void)
{
	reset(2800);
	fail_switch = 1;
	CHECK(sass_init() < 0, "a switch that does not register fails the load");
	CHECK(lines("E sa_sound_switch: headset switch register failed -17\n") == 1, "switch line: %s", kmsg);
	CHECK(lines("E sa_sound_switch: load failed -19\n") == 1, "load line: %s", kmsg);
	released("switch register failed");

	reset(2800);
	sass_headset_det_gpio = 40;
	fail_gpio = 41;
	CHECK(sass_init() < 0, "a pin that cannot be taken fails the load");
	CHECK(lines("E sa_sound_switch: headphone pin 40 request failed -16\n") == 1, "pin line: %s", kmsg);
	released("pin request failed");

	reset(2800);
	sass_lineout_det_gpio = 41;
	sass_lineout_en_level = 1;
	fail_gpio = 42;
	CHECK(sass_init() < 0, "the second output's pin fails the load");
	released("second pin failed");

	reset(2800);
	sass_lineout_det_gpio = 41;
	sass_lineout_en_level = 1;
	fail_switch = 1;
	CHECK(sass_init() < 0, "the first output's switch fails the load with the second unset");
	released("first switch failed");

	reset(2800);
	fail_adc = 1;
	CHECK(sass_init() < 0, "an adc that does not enable fails the load");
	CHECK(lines("E sa_sound_switch: headphone adc enable failed -5\n") == 1, "adc line: %s", kmsg);
	released("adc enable failed");

	reset(2800);
	fail_group = 1;
	CHECK(sass_init() < 0, "sysfs files that cannot be made fail the load");
	CHECK(lines("E sa_sound_switch: sysfs files failed -12\n") == 1, "sysfs line: %s", kmsg);
	released("sysfs failed");

	reset(2800);
	sass_headset_adc_channel = -1;
	CHECK(sass_init() == -EINVAL, "no output set fails the load");
	CHECK(lines("E sa_sound_switch: no output has a pin or a channel\n") == 1, "no output line: %s", kmsg);
	released("no output");
}

int main(void)
{
	load_r1();
	load_v1();
	load_pin();
	fail_cases();
	printf("switch_test: %d checks, %d failed\n", checks, failed);
	return failed ? 1 : 0;
}
