// SPDX-License-Identifier: GPL-2.0
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

typedef unsigned char u8;

#define __init
#define __exit
#define KERN_ERR "E "
#define GFP_KERNEL 0
#define PAGE_SIZE 4096
#define container_of(p, t, m) ((t *)((char *)(p) - offsetof(t, m)))
#define module_param_cb(n, o, a, p) struct st_none
#define module_init(f) struct st_none
#define module_exit(f) struct st_none
#define MODULE_DEVICE_TABLE(t, n) struct st_none
#define MODULE_DESCRIPTION(s) struct st_none
#define MODULE_AUTHOR(s) struct st_none
#define MODULE_LICENSE(s) struct st_none
#define dev_err(d, ...) printk("E sgm31324: " __VA_ARGS__)

struct kernel_param {
	void *arg;
};

struct kernel_param_ops {
	int (*set)(const char *val, const struct kernel_param *kp);
	int (*get)(char *buffer, const struct kernel_param *kp);
};

struct kobject {
	int none;
};

struct device {
	void *platform_data;
	void *driver_data;
	void *driver;
	struct kobject kobj;
};

struct i2c_board_info {
	char type[20];
	unsigned short flags;
	unsigned short addr;
	void *platform_data;
	void *archdata;
	void *of_node;
	void *fwnode;
	int irq;
};

struct i2c_client {
	unsigned short addr;
	int bus;
	struct device dev;
};

struct i2c_device_id {
	char name[20];
	unsigned long driver_data;
};

struct of_device_id {
	char compatible[128];
};

struct dev_pm_ops {
	int (*suspend)(struct device *dev);
	int (*resume)(struct device *dev);
};

struct i2c_driver {
	int (*probe)(struct i2c_client *client, const struct i2c_device_id *id);
	int (*remove)(struct i2c_client *client);
	void (*shutdown)(struct i2c_client *client);
	const struct i2c_device_id *id_table;
	struct {
		const char *name;
		const struct of_device_id *of_match_table;
		const struct dev_pm_ops *pm;
	} driver;
};

enum led_brightness {
	LED_OFF = 0,
	LED_FULL = 255,
};

struct led_classdev {
	const char *name;
	enum led_brightness brightness;
	enum led_brightness max_brightness;
	void (*brightness_set)(struct led_classdev *cdev, enum led_brightness value);
	struct device *dev;
};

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

static char kmsg[16384];
static size_t kmsg_n;
static int allocs, devm, pins, groups, classes, clients, drivers, overruns;
static int fail_alloc, fail_pin, fail_class, fail_group, fail_driver, fail_client, fail_write, no_chip;
static int writes;
static u8 chip[10];
static int pin_level[512], pin_owned[512];
static struct i2c_driver *added;
static struct i2c_client *client_reg;
static struct device led_dev;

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

	if (!size)
		return 0;
	va_start(ap, fmt);
	n = vsnprintf(buf, size, fmt, ap);
	va_end(ap);
	return n < (int)size ? n : (int)size - 1;
}

static void *kzalloc(size_t n, int flags)
{
	size_t *h;

	if (fail_alloc)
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

static void *devm_mem;

static void *devm_kzalloc(struct device *dev, size_t n, int flags)
{
	devm_mem = calloc(1, n);
	if (devm_mem)
		devm++;
	return devm_mem;
}

static void devm_release(void)
{
	if (devm_mem) {
		free(devm_mem);
		devm_mem = NULL;
		devm--;
	}
}

static int kstrtol(const char *s, unsigned int base, long *res)
{
	char *end;
	long v = strtol(s, &end, (int)base);

	if (end == s || (*end && strcmp(end, "\n")))
		return -EINVAL;
	*res = v;
	return 0;
}

static int kstrtoul(const char *s, unsigned int base, unsigned long *res)
{
	char *end;
	unsigned long v;

	if (*s == '-')
		return -EINVAL;
	v = strtoul(s, &end, (int)base);
	if (end == s || (*end && strcmp(end, "\n")))
		return -EINVAL;
	*res = v;
	return 0;
}

static int gpio_request(int gpio, const char *label)
{
	if (fail_pin == gpio + 1 || pin_owned[gpio])
		return -EBUSY;
	pin_owned[gpio] = 1;
	pins++;
	return 0;
}

static void gpio_free(int gpio)
{
	if (!pin_owned[gpio])
		printk("E freed pin %d it did not own\n", gpio);
	pin_owned[gpio] = 0;
	pins--;
}

static int gpio_direction_output(int gpio, int level)
{
	pin_level[gpio] = level;
	return 0;
}

static void gpio_set_value(int gpio, int level)
{
	pin_level[gpio] = level;
}

static int i2c_smbus_write_byte_data(const struct i2c_client *client, u8 reg, u8 value)
{
	if (no_chip || (fail_write && writes + 1 == fail_write))
		return -ENXIO;
	writes++;
	chip[reg] = value;
	return 0;
}

static void i2c_set_clientdata(struct i2c_client *client, void *data)
{
	client->dev.driver_data = data;
}

static void *i2c_get_clientdata(const struct i2c_client *client)
{
	return client->dev.driver_data;
}

static void *dev_get_platdata(const struct device *dev)
{
	return dev->platform_data;
}

static void *dev_get_drvdata(const struct device *dev)
{
	return dev->driver_data;
}

static int led_classdev_register(struct device *parent, struct led_classdev *cdev)
{
	if (fail_class)
		return -EEXIST;
	led_dev.driver_data = cdev;
	cdev->dev = &led_dev;
	classes++;
	return 0;
}

static void led_classdev_unregister(struct led_classdev *cdev)
{
	cdev->brightness_set(cdev, LED_OFF);
	classes--;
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

static int i2c_add_driver(struct i2c_driver *drv)
{
	if (fail_driver)
		return -EBUSY;
	added = drv;
	drivers++;
	return 0;
}

static void i2c_del_driver(struct i2c_driver *drv)
{
	added = NULL;
	drivers--;
}

static void i2c_unregister_device(struct i2c_client *client)
{
	if (client->dev.driver) {
		added->remove(client);
		devm_release();
	}
	client_reg = NULL;
	free(client);
	clients--;
}

#include "leds_sgm31324_add.c"

char **str_to_words(const char *str, int *count)
{
	char **w = calloc(64, sizeof(char *));
	char *copy = strdup(str), *p = copy, *save;
	int n = 0;

	for (p = strtok_r(copy, " \t\n", &save); p && n < 63; p = strtok_r(NULL, " \t\n", &save))
		w[n++] = strdup(p);
	free(copy);
	*count = n;
	return w;
}

void str_free_words(char **words)
{
	int i;

	for (i = 0; words[i]; i++)
		free(words[i]);
	free(words);
}

int str_to_gpio(const char *str)
{
	char *end;
	long v;

	if (str[0] == 'P' && str[1] >= 'A' && str[1] <= 'F' && isdigit((unsigned char)str[2]) &&
	    isdigit((unsigned char)str[3]) && !str[4])
		return (str[1] - 'A') * 32 + atoi(str + 2);
	v = strtol(str, &end, 0);
	return end == str || *end ? -EINVAL : (int)v;
}

struct i2c_client *i2c_register_device(struct i2c_board_info *info, int busnum)
{
	struct i2c_client *c;

	if (fail_client)
		return NULL;
	c = calloc(1, sizeof(*c));
	clients++;
	c->addr = info->addr;
	c->bus = busnum;
	c->dev.platform_data = info->platform_data;
	client_reg = c;
	if (added && !strcmp(info->type, added->id_table[0].name)) {
		if (added->probe(c, &added->id_table[0]))
			devm_release();
		else
			c->dev.driver = added;
	}
	return c;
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

static const char *rows[] = {
	"00000000540001010706", "000000004500380B0000", "00000000540000060600", "00000000450040040000",
	"00000000000000000006", "001E7D0042BB2F000006", "000E7D0042663F000006", "00000000440000050006",
	"00000000540000000D06", "0000000051001C000506", "00000000540000000306", "0000000045001B050000",
	"00000000540000030300", "0000000045001F010000", "00000000000000000006", "001E7D0042BB17000006",
	"000E7D0042661F000006", "00000000440000020006", "00000000540000000606", "0000000051000D000206",
	"00000000540000000106", "0000000045000D020000", "00000000540000010100", "0000000045000F000000",
	"00000000000000000006", "001E7D0042BB0B000006", "000E7D0042660F000006", "00000000440000010006",
	"00000000540000000306", "00000000510006000106", "00000000000000000006",
};

#define WLED 65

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

static int word(const char *w)
{
	char line[64];

	snprintf(line, sizeof(line), "%s\n", w);
	return param_sgm31324_ops.set(line, NULL);
}

static int pattern(const char *id)
{
	return (int)dev_attr_led_pattern.store(&led_dev, &dev_attr_led_pattern, id, strlen(id));
}

static bool chip_is(const char *hex)
{
	char have[21];
	int i;

	for (i = 0; i < 10; i++)
		snprintf(have + 2 * i, 3, "%02X", chip[i]);
	return !strcmp(have, hex);
}

static void reset(void)
{
	memset(kmsg, 0, sizeof(kmsg));
	kmsg_n = 0;
	allocs = devm = pins = groups = classes = clients = drivers = overruns = writes = 0;
	fail_alloc = fail_pin = fail_class = fail_group = fail_driver = fail_client = fail_write = no_chip = 0;
	memset(chip, 0xee, sizeof(chip));
	memset(pin_level, 0, sizeof(pin_level));
	memset(pin_owned, 0, sizeof(pin_owned));
	g_sgm31324_total_cnt = g_sgm31324_pattern_cnt = g_sgm31324_save_cnt = 0;
	g_sgm31324_wled_active_level = g_sgm31324_enable_active_level = 0;
	g_sgm31324_wled_pattern_id = g_sgm31324_wled_gpio = g_sgm31324_enable_gpio = g_sgm31324_i2c_bus_num = -1;
	gp_sgm31324_data = NULL;
	gp_sgm31324_i2c_dev = NULL;
}

static void setup(int n)
{
	int i;

	CHECK(sgm31324_init() == 0, "load");
	CHECK(word("i2c_bus_num=0") == 0 && word("enable_gpio=-1") == 0 && word("enable_active_level=-1") == 0 &&
	      word("wled_gpio=PC01") == 0 && word("wled_active_level=1") == 0 && word("wled_pattern_id=31") == 0,
	      "the loader's words");
	CHECK(word("alloc=31") == 0, "alloc");
	for (i = 0; i < n; i++) {
		char w[32];

		snprintf(w, sizeof(w), "regs=%s", rows[i]);
		CHECK(word(w) == 0, "row %d", i + 1);
	}
}

static void released(const char *what)
{
	CHECK(!allocs && !devm && !pins && !groups && !classes && !clients && !drivers,
	      "%s: allocs %d devm %d pins %d groups %d classes %d clients %d drivers %d", what, allocs, devm, pins,
	      groups, classes, clients, drivers);
	CHECK(!overruns, "%s: %d bytes written past an allocation", what, overruns);
	CHECK(!lines("it did not own"), "%s: %s", what, kmsg);
}

static void load_v1(void)
{
	char buf[PAGE_SIZE];
	int n;

	reset();
	setup(30);
	CHECK(word("regs=00") == 0, "a short row");
	CHECK(word("regs=00") == -ERANGE, "a row past alloc");
	writes = 0;
	CHECK(word("register") == 0, "register");
	CHECK(client_reg && client_reg->bus == 0 && client_reg->addr == 0x30 && client_reg->dev.driver,
	      "an i2c device at 0x30 on bus 0, bound");
	CHECK(pins == 1 && pin_owned[WLED] && pin_level[WLED] == 0, "the white LED pin taken, off");
	CHECK(writes == 10 && chip_is("00000000000000000006"), "the probe writes the off row: %d writes", writes);
	CHECK(classes == 1 && groups == 1, "led class device and led_pattern");

	n = param_sgm31324_ops.get(buf, NULL);
	CHECK(n == 31 * 36 && !strncmp(buf, "regs=00 00 00 00 54 00 01 01 07 06 \nregs=00 00 00 00 45 ", 56),
	      "the rows read back: %d %.60s", n, buf);
	CHECK(word("regs=00000000540001010706") == -ERANGE, "no row after register");
	CHECK(word("alloc=4") == -EBUSY, "no alloc after register");
	CHECK(word("register") == -EBUSY && clients == 1, "one register");

	writes = 0;
	CHECK(pattern("1\n") == 2 && chip_is("00000000540001010706") && writes == 10, "pattern 1");
	CHECK(pattern("1") == 1 && writes == 10, "the same pattern writes nothing");
	CHECK(dev_attr_led_pattern.show(&led_dev, &dev_attr_led_pattern, buf) == 2 && !strcmp(buf, "1\n"),
	      "led_pattern reads %s", buf);
	CHECK(pattern("31") == 2 && pin_level[WLED] == 1 && chip_is("00000000000000000006"), "the white LED");
	CHECK(pattern("21") == 2 && pin_level[WLED] == 0 && chip_is("00000000540000000106"), "pattern 21");
	CHECK(pattern("32") == -EINVAL && chip_is("00000000540000000106"), "pattern 32 refused");
	CHECK(pattern("x") == -EINVAL, "no number refused");

	fail_write = writes + 4;
	CHECK(pattern("2") == -ENXIO, "a failed write returns its error");
	CHECK(lines("E sgm31324: pattern 2 register 3 write failed -6\n") == 1, "write line: %s", kmsg);
	fail_write = 0;
	dev_attr_led_pattern.show(&led_dev, &dev_attr_led_pattern, buf);
	CHECK(!strcmp(buf, "21\n"), "the pattern stays after a failed write: %s", buf);
	CHECK(pattern("2") == 1 && chip_is("000000004500380B0000"), "the same pattern written again");

	CHECK(pm_ops.suspend(&client_reg->dev) == 0 && chip_is("00000000000000000006"),
	      "suspend turns it off");
	CHECK(pm_ops.resume(&client_reg->dev) == 0 && chip_is("000000004500380B0000"), "resume restores it");
	pattern("31");
	sgm31324_i2c_driver.shutdown(client_reg);
	CHECK(pin_level[WLED] == 0 && chip_is("00000000000000000006"), "shutdown turns everything off");
	pattern("6");
	sgm31324_exit();
	CHECK(chip_is("00000000000000000006") && pin_level[WLED] == 0, "unloading turns it off");
	released("v1 unload");
}

static void fail_cases(void)
{
	reset();
	CHECK(sgm31324_init() == 0, "load");
	CHECK(word("alloc=0") == -EINVAL, "alloc 0 refused");
	CHECK(word("alloc=-1") == -EINVAL, "alloc -1 refused");
	CHECK(word("alloc=429496729") == -EINVAL && !gp_sgm31324_data, "an alloc that overflows refused");
	fail_alloc = 1;
	CHECK(word("alloc=31") == -ENOMEM, "no memory fails the alloc");
	CHECK(lines("E leds_sgm31324_add: no memory for 31 patterns\n") == 1, "memory line: %s", kmsg);
	fail_alloc = 0;
	CHECK(word("regs=00") == -ERANGE, "no row without alloc");
	CHECK(word("alloc=2") == 0, "alloc");
	CHECK(word("alloc=2") == -EINVAL, "a second alloc before register refused");
	CHECK(word("regs=GG") == -EINVAL, "no hex refused");
	CHECK(word("wled_gpio=PZ99") == -EINVAL, "no pin refused");
	CHECK(word("i2c_bus_num=x") == -EINVAL, "no bus number refused");
	CHECK(word("color=red") == -EINVAL, "an unknown word refused");
	CHECK(word("register") == -ENODEV, "register with no bus refused");
	CHECK(word("i2c_bus_num=0") == 0 && word("register") == -ENODEV, "register with no row refused");
	sgm31324_exit();
	released("parse cases");

	reset();
	setup(2);
	fail_client = 1;
	CHECK(word("register") == -ENODEV, "no i2c device fails the register");
	CHECK(lines("E leds_sgm31324_add: i2c device on bus 0 failed\n") == 1, "device line: %s", kmsg);
	CHECK(word("alloc=2") == 0 && word("regs=00") == 0, "a new alloc after a failed register");
	fail_client = 0;
	CHECK(word("register") == 0, "register after a new alloc");
	sgm31324_exit();
	released("i2c device failed");

	reset();
	setup(2);
	no_chip = 1;
	CHECK(word("register") == -ENODEV && !clients, "no chip fails the register");
	CHECK(lines("E sgm31324: pattern 0 register 0 write failed -6\n") == 1 &&
	      lines("E leds_sgm31324_add: probe failed\n") == 1, "no chip lines: %s", kmsg);
	CHECK(!pins, "no chip: the pin given back");
	sgm31324_exit();
	released("no chip");

	reset();
	setup(2);
	fail_pin = WLED + 1;
	CHECK(word("register") == -ENODEV, "a pin that cannot be taken fails the register");
	CHECK(lines("E sgm31324: sgm31324_wled pin 65 request failed -16\n") == 1, "pin line: %s", kmsg);
	sgm31324_exit();
	released("pin failed");

	reset();
	setup(2);
	CHECK(word("enable_gpio=PB10") == 0 && word("enable_active_level=1") == 0, "an enable pin");
	fail_pin = WLED + 1;
	CHECK(word("register") == -ENODEV && !pin_owned[42], "the second pin failing gives back the first");
	sgm31324_exit();
	released("second pin failed");

	reset();
	setup(2);
	fail_class = 1;
	CHECK(word("register") == -ENODEV, "a led class device that does not register fails the register");
	CHECK(lines("E sgm31324: led class device failed -17\n") == 1, "class line: %s", kmsg);
	sgm31324_exit();
	released("class failed");

	reset();
	setup(2);
	fail_group = 1;
	CHECK(word("register") == -ENODEV, "a led_pattern that cannot be made fails the register");
	sgm31324_exit();
	released("group failed");

	reset();
	fail_driver = 1;
	CHECK(sgm31324_init() == -EBUSY, "a driver that does not register fails the load");
	CHECK(lines("E leds_sgm31324_add: driver register failed -16\n") == 1, "driver line: %s", kmsg);
	released("driver failed");
}

int main(void)
{
	load_v1();
	fail_cases();
	printf("led_test: %d checks, %d failed\n", checks, failed);
	return failed ? 1 : 0;
}
