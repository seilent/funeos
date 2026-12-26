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
#define KBUILD_MODNAME "keyboard_adc_multifunc"
#define GFP_KERNEL 0
#define PAGE_SIZE 4096
#define KEY_MAX 0x2ff
#define EV_SYN 0x00
#define EV_KEY 0x01
#define BUS_HOST 0x19
#define BIT_MASK(n) (1UL << ((n) % (8 * sizeof(long))))
#define container_of(p, t, m) ((t *)((char *)(p) - offsetof(t, m)))
#define module_param(n, t, p) struct st_none
#define module_param_named(n, v, t, p) struct st_none
#define module_param_cb(n, o, a, p) struct st_none
#define module_init(f) struct st_none
#define module_exit(f) struct st_none
#define MODULE_DESCRIPTION(s) struct st_none
#define MODULE_AUTHOR(s) struct st_none
#define MODULE_LICENSE(s) struct st_none

struct kernel_param {
	void *arg;
};

struct kernel_param_ops {
	int (*set)(const char *val, const struct kernel_param *kp);
	int (*get)(char *buffer, const struct kernel_param *kp);
};

static int param_get_int(char *buffer, const struct kernel_param *kp)
{
	return sprintf(buffer, "%d", *(int *)kp->arg);
}

static int kstrtoint(const char *s, unsigned int base, int *res)
{
	char *end;
	long v = strtol(s, &end, (int)base);

	if (end == s || (*end && strcmp(end, "\n")))
		return -EINVAL;
	*res = (int)v;
	return 0;
}

struct device {
	void *platform_data;
	void *driver_data;
	void (*release)(struct device *dev);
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
	struct {
		const char *name;
		const struct dev_pm_ops *pm;
	} driver;
};

#define SIMPLE_DEV_PM_OPS(n, s, r) const struct dev_pm_ops n = { .suspend = s, .resume = r }

struct attribute {
	const char *name;
};

struct device_attribute {
	struct attribute attr;
	ssize_t (*show)(struct device *dev, struct device_attribute *attr, char *buf);
	ssize_t (*store)(struct device *dev, struct device_attribute *attr, const char *buf, size_t count);
};

#define DEVICE_ATTR(n, m, s, w) struct device_attribute dev_attr_##n = { { #n }, s, w }

struct input_id {
	unsigned short bustype, vendor, product, version;
};

struct input_dev {
	const char *name;
	struct input_id id;
	int (*open)(struct input_dev *dev);
	void (*close)(struct input_dev *dev);
	unsigned long evbit[1];
	unsigned long keybit[KEY_MAX / (8 * sizeof(long)) + 1];
	void *drvdata;
	bool opened;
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

static struct delayed_work *to_delayed_work(struct work_struct *w)
{
	return container_of(w, struct delayed_work, work);
}

struct mutex {
	int held;
};

static int st_wq;
static void *system_wq = &st_wq;
static unsigned long jiffies;

#define time_after_eq(a, b) ((long)((a) - (b)) >= 0)
#define time_before(a, b) ((long)((a) - (b)) < 0)
#define max(a, b) ((a) > (b) ? (a) : (b))
#define FB_EVENT_BLANK 0x09
#define FB_BLANK_UNBLANK 0
#define FB_BLANK_POWERDOWN 4

struct notifier_block {
	int (*notifier_call)(struct notifier_block *nb, unsigned long event, void *data);
};

struct fb_event {
	void *info;
	void *data;
};

static char kmsg[16384];
static size_t kmsg_n;
static char events[4096];
static size_t events_n;
static int allocs, inputs, files, devices, adcs, overruns, clients;
static int fail_alloc, fail_input, fail_file, fail_adc;
static int adc_mv;
static struct platform_device *registered, *bound_dev;
static struct platform_driver *bound_drv;
static struct input_dev *input_reg;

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

static int scnprintf(char *buf, size_t size, const char *fmt, ...) __attribute__((format(printf, 3, 4)));

static int scnprintf(char *buf, size_t size, const char *fmt, ...)
{
	va_list ap;
	int n;

	va_start(ap, fmt);
	n = vsnprintf(buf, size, fmt, ap);
	va_end(ap);
	return n < (int)size ? n : (int)size - 1;
}

static void *kzalloc(size_t n, int flags)
{
	size_t *h;

	if (fail_alloc == 1)
		return NULL;
	h = calloc(1, sizeof(size_t) + n + 32);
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

static unsigned long msecs_to_jiffies(unsigned int ms)
{
	return ms;
}

static void mutex_init(struct mutex *m)
{
	m->held = 0;
}

static void mutex_lock(struct mutex *m)
{
	m->held++;
}

static void mutex_unlock(struct mutex *m)
{
	m->held--;
}

static bool queue_delayed_work(void *wq, struct delayed_work *w, unsigned long delay)
{
	w->queued = 1;
	w->delay = delay;
	return true;
}

static bool mod_delayed_work(void *wq, struct delayed_work *w, unsigned long delay)
{
	return queue_delayed_work(wq, w, delay);
}

static int fb_register_client(struct notifier_block *nb)
{
	clients++;
	return 0;
}

static int fb_unregister_client(struct notifier_block *nb)
{
	clients--;
	return 0;
}

static bool cancel_delayed_work_sync(struct delayed_work *w)
{
	w->queued = 0;
	return true;
}

static void __set_bit(int nr, unsigned long *addr)
{
	addr[nr / (8 * sizeof(long))] |= 1UL << (nr % (8 * sizeof(long)));
}

static bool key_bit(int nr)
{
	return input_reg->keybit[nr / (8 * sizeof(long))] & (1UL << (nr % (8 * sizeof(long))));
}

static struct input_dev *input_allocate_device(void)
{
	struct input_dev *dev;

	if (fail_alloc == 2)
		return NULL;
	dev = calloc(1, sizeof(*dev));
	if (dev)
		inputs++;
	return dev;
}

static void input_free_device(struct input_dev *dev)
{
	if (!dev)
		return;
	inputs--;
	free(dev);
}

static int input_register_device(struct input_dev *dev)
{
	if (fail_input)
		return -EINVAL;
	input_reg = dev;
	return 0;
}

static void input_unregister_device(struct input_dev *dev)
{
	if (dev->opened)
		dev->close(dev);
	input_reg = NULL;
	input_free_device(dev);
}

static void input_set_drvdata(struct input_dev *dev, void *data)
{
	dev->drvdata = data;
}

static void *input_get_drvdata(struct input_dev *dev)
{
	return dev->drvdata;
}

static void input_report_key(struct input_dev *dev, unsigned int code, int value)
{
	int n = snprintf(events + events_n, sizeof(events) - events_n, "%c%u ", value ? 'P' : 'R', code);

	if (n > 0)
		events_n += (size_t)n;
}

static void input_sync(struct input_dev *dev)
{
}

static int device_create_file(struct device *dev, const struct device_attribute *attr)
{
	if (fail_file)
		return -ENOMEM;
	files++;
	return 0;
}

static void device_remove_file(struct device *dev, const struct device_attribute *attr)
{
	files--;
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
	int ret;

	if (!registered)
		return -ENODEV;
	ret = probe(registered);
	if (ret) {
		registered->dev.driver_data = NULL;
		return -ENODEV;
	}
	bound_dev = registered;
	bound_drv = drv;
	return 0;
}

static void platform_driver_unregister(struct platform_driver *drv)
{
}

#ifdef KEYS_PLAIN
#undef KBUILD_MODNAME
#define KBUILD_MODNAME "keyboard_adc"
#include "keyboard_adc.c"
#else
#include "keyboard_adc_multifunc.c"
#endif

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
	return adc_mv;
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

static void set_key(int n, int code, int reuse, int multi, int value)
{
	adc_key_info[n - 1].code = code;
	adc_key_info[n - 1].reuse_code = reuse;
	adc_key_info[n - 1].multifunc_enable = multi;
	adc_key_info[n - 1].value = value;
}

static void reset(void)
{
	int n;

	memset(kmsg, 0, sizeof(kmsg));
	kmsg_n = 0;
	memset(events, 0, sizeof(events));
	events_n = 0;
	allocs = inputs = files = devices = adcs = overruns = clients = 0;
	fail_alloc = fail_input = fail_file = fail_adc = 0;
	adc_mv = 3300;
	jiffies = 1000;
	input_reg = NULL;
	debug = 0;
	data.adc_init_value = 3300;
	data.adc_deviation = 100;
	data.adc_key_detectime = 100;
	data.key_count = 0;
	data.swapped = 0;
	adc_keys_dev.id = 0;
	for (n = 1; n <= ADC_KEY_MAX; n++)
		set_key(n, -1, -1, -1, -1);
}

#ifndef KEYS_PLAIN
static void load_r1_table(void)
{
	reset();
	data.adc_key_detectime = 20;
	set_key(1, 164, 165, 0, 0);
	set_key(2, 114, 115, 0, 1000);
	set_key(3, 115, 114, 0, 1650);
}
#endif

static void load_v1_table(void)
{
	reset();
	data.adc_key_detectime = 20;
	set_key(1, 164, -1, 0, 0);
	set_key(2, 163, -1, 0, 2200);
	set_key(3, 115, -1, 0, 1750);
	set_key(4, 114, -1, 0, 1115);
}

static struct adc_keys *kb(void)
{
	return adc_keys_dev.dev.driver_data;
}

static void sample(int mv, int n)
{
	adc_mv = mv;
	while (n--) {
		kb()->work.work.func(&kb()->work.work);
		jiffies += kb()->work.delay;
	}
}

static bool seen(const char *want)
{
	bool ok = !strcmp(events, want);

	memset(events, 0, sizeof(events));
	events_n = 0;
	return ok;
}

static void open_input(void)
{
	CHECK(input_reg->open(input_reg) == 0, "open");
	input_reg->opened = true;
}

static void released(const char *what)
{
	CHECK(!allocs && !inputs && !files && !devices && !adcs, "%s: allocs %d inputs %d files %d devices %d adcs %d",
	      what, allocs, inputs, files, devices, adcs);
	CHECK(!bound_dev && !input_reg && !clients, "%s: still bound", what);
	CHECK(!overruns, "%s: %d bytes written past an allocation", what, overruns);
}

static void interval(void)
{
	struct kernel_param kp = { &data.adc_key_detectime };
	char buf[16];

	CHECK(adc_key_detectime_ops.set("20\n", &kp) == 0 && data.adc_key_detectime == 20, "detectime 20: %d",
	      data.adc_key_detectime);
	CHECK(adc_key_detectime_ops.set("0", &kp) == -EINVAL && data.adc_key_detectime == 20,
	      "detectime 0 refused, kept %d", data.adc_key_detectime);
	CHECK(adc_key_detectime_ops.set("-5", &kp) == -EINVAL, "detectime -5 refused");
	CHECK(adc_key_detectime_ops.set("x", &kp) == -EINVAL, "detectime x refused");
	CHECK(adc_key_detectime_ops.get(buf, &kp) == 2 && !strcmp(buf, "20"), "detectime reads %s", buf);
}

static void plain_keys(int first, int second, int second_mv)
{
	char want[64];

	CHECK(!adcs, "no adc before open: %d", adcs);
	open_input();
	CHECK(adcs == 1 && kb()->work.queued && !kb()->work.delay, "open: adcs %d queued %d delay %lu", adcs,
	      kb()->work.queued, kb()->work.delay);
	sample(3300, 3);
	CHECK(seen(""), "no key: %s", events);
	sample(40, 3);
	snprintf(want, sizeof(want), "P%d ", first);
	CHECK(seen(want), "first key: %s", events);
	sample(3300, 1);
	snprintf(want, sizeof(want), "R%d ", first);
	CHECK(seen(want), "first key let go: %s", events);
	sample(second_mv + 30, 1);
	sample(40, 1);
	snprintf(want, sizeof(want), "P%d R%d P%d ", second, second, first);
	CHECK(seen(want), "one key to the next: %s", events);
	sample(-EBUSY, 4);
	CHECK(seen(""), "failed reads report nothing: %s", events);
	CHECK(lines(KBUILD_MODNAME ": read failed -16\n") == 1, "one line for a run of failed reads: %s", kmsg);
	CHECK(kb()->work.queued, "failed reads keep polling");
	sample(40, 1);
	CHECK(seen(""), "held through failed reads: %s", events);
	sample(-EIO, 1);
	CHECK(lines(KBUILD_MODNAME ": read failed -5\n") == 1, "a new run of failed reads logs again: %s", kmsg);
	data.adc_key_detectime = 40;
	sample(40, 1);
	CHECK(kb()->work.delay == 40, "a new interval at the next poll: %lu", kb()->work.delay);
	data.adc_key_detectime = 20;
	sample(40, 1);
	snprintf(want, sizeof(want), "R%d ", first);
	input_reg->close(input_reg);
	input_reg->opened = false;
	CHECK(seen(want), "close lets go of the held key: %s", events);
	CHECK(!adcs && !kb()->work.queued, "close: adcs %d queued %d", adcs, kb()->work.queued);
	adc_keys_drv.driver.pm->suspend(&adc_keys_dev.dev);
	adc_keys_drv.driver.pm->resume(&adc_keys_dev.dev);
	CHECK(!adcs && !kb()->work.queued, "resume with the input closed: adcs %d queued %d", adcs,
	      kb()->work.queued);
	open_input();
	sample(40, 1);
	snprintf(want, sizeof(want), "P%d ", first);
	CHECK(seen(want), "a press after a reopen: %s", events);
	adc_keys_drv.driver.pm->suspend(&adc_keys_dev.dev);
	CHECK(!adcs && !kb()->work.queued, "suspend: adcs %d queued %d", adcs, kb()->work.queued);
	adc_keys_drv.driver.pm->resume(&adc_keys_dev.dev);
	CHECK(adcs == 1 && kb()->work.queued, "resume: adcs %d queued %d", adcs, kb()->work.queued);
	sample(3300, 1);
	snprintf(want, sizeof(want), "R%d ", first);
	CHECK(seen(want), "let go while asleep: %s", events);
	debug = 1;
	sample(3290, 1);
	CHECK(lines(KBUILD_MODNAME ": 3290 mV\n") == 1, "debug line: %s", kmsg);
	debug = 0;
}

#ifdef KEYS_PLAIN
static void load_v1(void)
{
	load_v1_table();
	CHECK(adc_keys_init() == 0, "v1 load");
	CHECK(lines("I keyboard_adc: 4 keys on adc channel 0\n") == 1, "v1 load line: %s", kmsg);
	CHECK(!strcmp(input_reg->name, "jz adc keyboard") && input_reg->id.bustype == BUS_HOST &&
	      input_reg->id.vendor == 5 && input_reg->id.product == 1 && input_reg->id.version == 0x100,
	      "input name and id");
	CHECK(key_bit(164) && key_bit(163) && key_bit(115) && key_bit(114) && !key_bit(165), "v1 key bits");
	CHECK(!files, "no key_config: %d", files);
	plain_keys(164, 115, 1750);
	sample(1115, 1);
	CHECK(seen("P114 "), "v1 key 4: %s", events);
	sample(2200, 1);
	CHECK(seen("R114 P163 "), "v1 key 2: %s", events);
	adc_keys_exit();
	released("v1 unload");
}
#else
static void load_r1(void)
{
	char buf[PAGE_SIZE];

	load_r1_table();
	CHECK(adc_keys_init() == 0, "r1 load");
	CHECK(lines("I keyboard_adc_multifunc: 3 keys on adc channel 0\n") == 1, "r1 load line: %s", kmsg);
	CHECK(!strcmp(input_reg->name, "jz adc keyboard") && input_reg->id.bustype == BUS_HOST &&
	      input_reg->id.vendor == 5 && input_reg->id.product == 1 && input_reg->id.version == 0x100,
	      "input name and id");
	CHECK(key_bit(164) && key_bit(165) && key_bit(114) && key_bit(115) && !key_bit(163), "r1 key bits");
	CHECK(files == 1, "key_config: %d", files);
	plain_keys(164, 115, 1650);
	sample(1000, 1);
	CHECK(seen("P114 "), "r1 key 2: %s", events);
	sample(3300, 1);
	CHECK(seen("R114 "), "r1 key 2 let go: %s", events);

	dev_attr_key_config.show(&adc_keys_dev.dev, &dev_attr_key_config, buf);
	CHECK(!strcmp(buf, "key 0: enable=0 code=164 reuse_code=165\nkey 1: enable=0 code=114 reuse_code=115\n"
			   "key 2: enable=0 code=115 reuse_code=114\n"), "key_config reads %s", buf);
	CHECK(dev_attr_key_config.store(&adc_keys_dev.dev, &dev_attr_key_config, "0 1 0\n", 6) == 6, "multi on");
	CHECK(dev_attr_key_config.store(&adc_keys_dev.dev, &dev_attr_key_config, "3 1 0", 5) == -EINVAL,
	      "key 3 refused");
	CHECK(dev_attr_key_config.store(&adc_keys_dev.dev, &dev_attr_key_config, "0 2 0", 5) == -EINVAL,
	      "enable 2 refused");
	CHECK(dev_attr_key_config.store(&adc_keys_dev.dev, &dev_attr_key_config, "0 1", 3) == -EINVAL,
	      "two words refused");

	sample(40, 2);
	sample(3300, 2);
	CHECK(seen(""), "a first press reports nothing: %s", events);
	sample(40, 1);
	CHECK(seen("P165 R165 "), "a second press within the window: %s", events);
	sample(40, 4);
	sample(3300, 12);
	CHECK(seen(""), "a held second press: no single click after it: %s", events);
	sample(40, 1);
	sample(3300, 8);
	CHECK(seen(""), "inside the window: %s", events);
	sample(3300, 2);
	CHECK(seen("P164 R164 "), "the window ends: one click: %s", events);
	sample(40, 1);
	sample(1000, 1);
	CHECK(seen("P114 "), "a plain key while a click is open: %s", events);
	sample(3300, 10);
	CHECK(seen("R114 P164 R164 "), "the click after the plain key: %s", events);
	sample(40, 1);
	CHECK(dev_attr_key_config.store(&adc_keys_dev.dev, &dev_attr_key_config, "0 0 0", 5) == 5, "multi off");
	sample(3300, 12);
	CHECK(seen(""), "multi off drops the open click: %s", events);

	CHECK(dev_attr_key_config.store(&adc_keys_dev.dev, &dev_attr_key_config, "1 0 1", 5) == 5, "swap");
	sample(1000, 1);
	CHECK(seen("P115 "), "swapped key 2: %s", events);
	CHECK(dev_attr_key_config.store(&adc_keys_dev.dev, &dev_attr_key_config, "1 0 0", 5) == 5, "swap back");
	sample(3300, 1);
	CHECK(seen("R115 "), "the swap releases the code it pressed: %s", events);
	sample(1000, 1);
	CHECK(seen("P114 "), "key 2 swapped back: %s", events);
	sample(3300, 1);
	CHECK(seen("R114 "), "key 2 let go: %s", events);

	CHECK(dev_attr_key_config.store(&adc_keys_dev.dev, &dev_attr_key_config, "0 1 0", 5) == 5, "multi on");
	sample(40, 1);
	input_reg->close(input_reg);
	input_reg->opened = false;
	CHECK(seen(""), "close with a click open: %s", events);
	open_input();
	sample(3300, 12);
	CHECK(seen(""), "no click after a reopen: %s", events);
	adc_keys_exit();
	released("r1 unload");
}
#endif

static void fail_cases(void)
{
	load_v1_table();
	set_key(1, -1, -1, 0, 0);
	CHECK(adc_keys_init() == -ENODEV, "no keys fails the load");
	CHECK(lines(KBUILD_MODNAME ": no keys\n") == 1, "no keys line: %s", kmsg);
	CHECK(lines(KBUILD_MODNAME ": load failed -19\n") == 1, "load line: %s", kmsg);
	released("no keys");

	load_v1_table();
	set_key(2, 0x300, -1, 0, 2200);
	CHECK(adc_keys_init() < 0, "a code past KEY_MAX fails the load");
	CHECK(lines(KBUILD_MODNAME ": key2 code 768 reuse_code -1 out of range\n") == 1, "range line: %s", kmsg);
	released("code out of range");

	load_v1_table();
	set_key(3, 0, -1, 0, 1750);
	CHECK(adc_keys_init() < 0, "code 0 fails the load");
	released("code 0");

	load_v1_table();
	set_key(1, 164, 0x300, 0, 0);
	CHECK(adc_keys_init() < 0, "a reuse code past KEY_MAX fails the load");
	released("reuse code out of range");

	load_v1_table();
	set_key(8, 116, -1, 0, 3000);
	CHECK(adc_keys_init() == 0, "a gap ends the table");
	CHECK(data.key_count == 4 && !key_bit(116), "keys %d", data.key_count);
	adc_keys_exit();
	released("gap");

	load_v1_table();
	fail_alloc = 1;
	CHECK(adc_keys_init() < 0, "no memory fails the load");
	released("no memory");

	load_v1_table();
	fail_alloc = 2;
	CHECK(adc_keys_init() < 0, "no input device fails the load");
	CHECK(lines(KBUILD_MODNAME ": no memory\n") == 1, "no memory line: %s", kmsg);
	released("no input device");

	load_v1_table();
	fail_input = 1;
	CHECK(adc_keys_init() < 0, "an input device that does not register fails the load");
	CHECK(lines(KBUILD_MODNAME ": input register failed -22\n") == 1, "input line: %s", kmsg);
	released("input register failed");

	load_v1_table();
	fail_file = 1;
	if (ADC_KEY_CONFIG) {
		CHECK(adc_keys_init() < 0, "a key_config that cannot be made fails the load");
		CHECK(lines(KBUILD_MODNAME ": key_config failed -12\n") == 1, "key_config line: %s", kmsg);
	} else {
		CHECK(adc_keys_init() == 0, "no key_config to make");
		adc_keys_exit();
	}
	released("key_config failed");

	load_v1_table();
	CHECK(adc_keys_init() == 0, "load");
	fail_adc = 1;
	CHECK(input_reg->open(input_reg) == -EIO, "an adc that does not enable fails the open");
	CHECK(lines(KBUILD_MODNAME ": adc enable failed -5\n") == 1, "adc line: %s", kmsg);
	CHECK(!kb()->work.queued, "no polling after a failed open");
	adc_keys_exit();
	released("adc enable failed");
}

int main(void)
{
	interval();
#ifdef KEYS_PLAIN
	load_v1();
#else
	load_r1();
#endif
	fail_cases();
#ifdef KEYS_PLAIN
	printf("keys_plain_test: %d checks, %d failed\n", checks, failed);
#else
	printf("keys_test: %d checks, %d failed\n", checks, failed);
#endif
	return failed ? 1 : 0;
}
