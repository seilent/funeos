// SPDX-License-Identifier: GPL-2.0
#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef int32_t s32;

#define __init
#define __exit
#define KERN_ERR "E "
#define KERN_INFO "I "
#define GFP_KERNEL 0
#define THIS_MODULE NULL
#define container_of(p, t, m) ((t *)((char *)(p) - offsetof(t, m)))
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define max(a, b) ((a) > (b) ? (a) : (b))
#define swap(a, b) do { __typeof__(a) t_ = (a); (a) = (b); (b) = t_; } while (0)
#define IS_ERR(p) ((unsigned long)(p) >= (unsigned long)-4095)
#define PTR_ERR(p) ((long)(p))
#define ERR_PTR(e) ((void *)(long)(e))
#define module_param(n, t, p) struct st_none
#define module_param_string(n, v, l, p) struct st_none
#define module_param_cb(n, o, a, p) void *st_param_##n = (void *)(a)
#define module_init(f) struct st_none
#define module_exit(f) struct st_none
#define MODULE_DESCRIPTION(s) struct st_none
#define MODULE_AUTHOR(s) struct st_none
#define MODULE_LICENSE(s) struct st_none
#define I2C_BOARD_INFO(t, a) .type = t, .addr = a
#define DEFINE_MUTEX(m) struct mutex m = { 0 }

#define PSY_EVENT_PROP_CHANGED 0
#define NOTIFY_OK 1
#define READ_ONCE(x) (x)
#define WRITE_ONCE(x, v) ((x) = (v))

struct notifier_block {
	int (*notifier_call)(struct notifier_block *nb, unsigned long event, void *data);
};

struct kernel_param_ops {
	int none;
};

struct mutex {
	int held;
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
};

struct i2c_client {
	unsigned short addr;
	int bus;
	char type[20];
	struct device dev;
};

struct i2c_device_id {
	char name[20];
	unsigned long driver_data;
};

struct dev_pm_ops {
	int (*suspend)(struct device *dev);
	int (*resume)(struct device *dev);
};

struct i2c_driver {
	struct {
		const char *name;
		void *owner;
		const struct dev_pm_ops *pm;
	} driver;
	int (*probe)(struct i2c_client *client, const struct i2c_device_id *id);
	int (*remove)(struct i2c_client *client);
	const struct i2c_device_id *id_table;
};

enum power_supply_property {
	POWER_SUPPLY_PROP_STATUS = 0,
	POWER_SUPPLY_PROP_HEALTH,
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_TECHNOLOGY,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT_MAX,
	POWER_SUPPLY_PROP_CAPACITY,
	POWER_SUPPLY_PROP_TIME_TO_EMPTY_NOW,
};

enum power_supply_type {
	POWER_SUPPLY_TYPE_UNKNOWN = 0,
	POWER_SUPPLY_TYPE_BATTERY,
	POWER_SUPPLY_TYPE_UPS,
	POWER_SUPPLY_TYPE_MAINS,
	POWER_SUPPLY_TYPE_USB,
};

enum {
	POWER_SUPPLY_STATUS_UNKNOWN = 0,
	POWER_SUPPLY_STATUS_CHARGING,
	POWER_SUPPLY_STATUS_DISCHARGING,
	POWER_SUPPLY_STATUS_NOT_CHARGING,
	POWER_SUPPLY_STATUS_FULL,
};

#define POWER_SUPPLY_HEALTH_GOOD 1
#define POWER_SUPPLY_TECHNOLOGY_LION 2

union power_supply_propval {
	int intval;
	const char *strval;
};

struct power_supply;

struct power_supply_desc {
	const char *name;
	enum power_supply_type type;
	enum power_supply_property *properties;
	size_t num_properties;
	int (*get_property)(struct power_supply *psy, enum power_supply_property psp,
			    union power_supply_propval *val);
};

struct power_supply_config {
	void *of_node;
	void *drv_data;
};

struct power_supply {
	const struct power_supply_desc *desc;
	void *drv_data;
	struct device dev;
	bool registered;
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

struct work_struct {
	void (*func)(struct work_struct *work);
};

struct delayed_work {
	struct work_struct work;
	int queued;
	unsigned long delay;
};

struct workqueue_struct {
	int none;
};

#define INIT_DELAYED_WORK(w, f) ((w)->work.func = (f), (w)->queued = 0)

struct class {
	int none;
};

static struct class st_class;
static struct class *power_supply_class = &st_class;

static char kmsg[32768];
static size_t kmsg_n;
static int clients, drivers, wqs, groups, psys, devm, refs, changed, notifiers;
static int fail_client, fail_driver, fail_wq, fail_group, fail_psy, bus_down, config_sticks, bad_byte;
static int profile_writes, mode_n;
static u8 mode_log[256];
static u8 reg[256];
static struct i2c_driver *added;
static struct i2c_client *client_reg;
static struct power_supply *battery;
static struct workqueue_struct st_wq;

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

static void msleep(unsigned int ms)
{
}

static unsigned long msecs_to_jiffies(unsigned int ms)
{
	return ms / 10;
}

static void mutex_lock(struct mutex *m)
{
	m->held++;
}

static void mutex_unlock(struct mutex *m)
{
	m->held--;
}

static void *devm_mem[8];

static void *devm_kzalloc(struct device *dev, size_t n, int flags)
{
	void *p = calloc(1, n);

	if (p && devm < 8)
		devm_mem[devm++] = p;
	return p;
}

static void devm_release(void)
{
	while (devm)
		free(devm_mem[--devm]);
}

static int hex_digit(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}

static int hex2bin(u8 *dst, const char *src, size_t count)
{
	while (count--) {
		int hi = hex_digit(*src++), lo;

		if (hi < 0)
			return -EINVAL;
		lo = hex_digit(*src++);
		if (lo < 0)
			return -EINVAL;
		*dst++ = (u8)((hi << 4) | lo);
	}
	return 0;
}

static s32 i2c_smbus_write_i2c_block_data(const struct i2c_client *client, u8 r, u8 len, const u8 *v)
{
	if (bus_down)
		return -ENXIO;
	if (r == 0x0a)
		mode_log[mode_n++ & 0xff] = v[0];
	if (r == 0x08 && !config_sticks) {
		reg[r] = 0;
		return 0;
	}
	if (r >= 0x10 && r < 0x50)
		profile_writes++;
	reg[r] = bad_byte && r == bad_byte ? v[0] ^ 0xff : v[0];
	return 0;
}

static s32 i2c_smbus_read_i2c_block_data(const struct i2c_client *client, u8 r, u8 len, u8 *v)
{
	if (bus_down)
		return -ENXIO;
	memcpy(v, reg + r, len);
	return len;
}

static void i2c_set_clientdata(struct i2c_client *client, void *data)
{
	client->dev.driver_data = data;
}

static void *i2c_get_clientdata(const struct i2c_client *client)
{
	return client->dev.driver_data;
}

static void *dev_get_drvdata(const struct device *dev)
{
	return dev->driver_data;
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

static struct workqueue_struct *create_singlethread_workqueue(const char *name)
{
	if (fail_wq)
		return NULL;
	wqs++;
	return &st_wq;
}

static void destroy_workqueue(struct workqueue_struct *wq)
{
	wqs--;
}

static bool queue_delayed_work(struct workqueue_struct *wq, struct delayed_work *w, unsigned long delay)
{
	w->queued = 1;
	w->delay = delay;
	return true;
}

static bool mod_delayed_work(struct workqueue_struct *wq, struct delayed_work *w, unsigned long delay)
{
	return queue_delayed_work(wq, w, delay);
}

static int power_supply_reg_notifier(struct notifier_block *nb)
{
	notifiers++;
	return 0;
}

static void power_supply_unreg_notifier(struct notifier_block *nb)
{
	notifiers--;
}

static bool cancel_delayed_work_sync(struct delayed_work *w)
{
	w->queued = 0;
	return true;
}

static struct power_supply *power_supply_register(struct device *parent, const struct power_supply_desc *desc,
						  const struct power_supply_config *cfg)
{
	struct power_supply *psy;

	if (fail_psy)
		return ERR_PTR(-ENOMEM);
	psy = calloc(1, sizeof(*psy));
	psy->desc = desc;
	psy->drv_data = cfg->drv_data;
	psy->registered = true;
	psy->dev.driver_data = psy;
	psys++;
	battery = psy;
	return psy;
}

static void power_supply_unregister(struct power_supply *psy)
{
	battery = NULL;
	free(psy);
	psys--;
}

static void power_supply_changed(struct power_supply *psy)
{
	changed++;
}

static void *power_supply_get_drvdata(struct power_supply *psy)
{
	return psy->drv_data;
}

static int power_supply_get_property(struct power_supply *psy, enum power_supply_property psp,
				     union power_supply_propval *val)
{
	if (!psy->registered)
		return -ENODEV;
	return psy->desc->get_property(psy, psp, val);
}

static int usb_online, usb_current, ac_online;

static int charger_get(struct power_supply *psy, enum power_supply_property psp, union power_supply_propval *val)
{
	if (psp == POWER_SUPPLY_PROP_ONLINE)
		val->intval = psy->desc->type == POWER_SUPPLY_TYPE_USB ? usb_online : ac_online;
	else if (psp == POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT_MAX && psy->desc->type == POWER_SUPPLY_TYPE_USB)
		val->intval = usb_current;
	else
		return -EINVAL;
	return 0;
}

static const struct power_supply_desc usb_desc = { "usb", POWER_SUPPLY_TYPE_USB, NULL, 0, charger_get };
static const struct power_supply_desc ac_desc = { "ac", POWER_SUPPLY_TYPE_MAINS, NULL, 0, charger_get };
static struct power_supply usb_psy = { &usb_desc, NULL, { NULL, &usb_psy, NULL, { 0 } }, true };
static struct power_supply ac_psy = { &ac_desc, NULL, { NULL, &ac_psy, NULL, { 0 } }, true };
static bool chargers;

static struct device *class_find_device(struct class *class, struct device *start, const void *data,
					int (*match)(struct device *dev, const void *data))
{
	struct power_supply *list[] = { &usb_psy, &ac_psy };
	size_t i;

	if (!chargers)
		return NULL;
	for (i = 0; i < ARRAY_SIZE(list); i++) {
		if (match(&list[i]->dev, data)) {
			refs++;
			return &list[i]->dev;
		}
	}
	return NULL;
}

static void put_device(struct device *dev)
{
	refs--;
}

static int i2c_add_driver(struct i2c_driver *drv)
{
	if (fail_driver)
		return -EBUSY;
	added = drv;
	drivers++;
	if (client_reg && !strcmp(client_reg->type, drv->id_table[0].name)) {
		if (drv->probe(client_reg, &drv->id_table[0]))
			devm_release();
		else
			client_reg->dev.driver = drv;
	}
	return 0;
}

static void i2c_del_driver(struct i2c_driver *drv)
{
	if (client_reg && client_reg->dev.driver) {
		drv->remove(client_reg);
		devm_release();
		client_reg->dev.driver = NULL;
	}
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

#include "cw2015.c"

const struct kernel_param_ops param_gpio_ops;

struct i2c_client *i2c_register_device(struct i2c_board_info *info, int busnum)
{
	struct i2c_client *c;

	if (fail_client)
		return NULL;
	c = calloc(1, sizeof(*c));
	clients++;
	c->addr = info->addr;
	c->bus = busnum;
	strcpy(c->type, info->type);
	c->dev.platform_data = info->platform_data;
	client_reg = c;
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

static const char profile[] =
	"18,0A,65,65,69,6A,6A,68,66,61,5F,59,53,4F,4A,46,42,3B,33,29,24,33,45,4B,27,21,0C,CD,20,40,43,4A,"
	"4F,4D,4E,4E,3C,1A,65,30,09,43,11,38,70,9A,B5,1E,44,77,97,9B,80,CD,FF,CB,2F,00,64,A5,B5,08,40,99";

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

static int mv_of(int mv)
{
	return (mv * 1024 / 312 + 1) * 312 / 1024;
}

static void set_mv(int mv)
{
	int v = mv * 1024 / 312 + 1;

	reg[0x02] = (u8)(v >> 8);
	reg[0x03] = (u8)v;
}

static void set_soc(int soc, int rem)
{
	reg[0x04] = (u8)soc;
	reg[0x05] = (u8)rem;
}

static void load_profile(void)
{
	u8 p[64];

	CHECK(!hex2bin(p, profile, 1), "profile");
	for (int i = 0; i < 64; i++)
		CHECK(!hex2bin(p + i, profile + 3 * i, 1), "profile byte %d", i);
	memcpy(reg + 0x10, p, 64);
	reg[0x08] = 0x02;
}

static void reset(void)
{
	memset(kmsg, 0, sizeof(kmsg));
	kmsg_n = 0;
	clients = drivers = wqs = groups = psys = devm = refs = changed = notifiers = 0;
	fail_client = fail_driver = fail_wq = fail_group = fail_psy = bus_down = bad_byte = 0;
	config_sticks = 1;
	profile_writes = mode_n = 0;
	memset(reg, 0, sizeof(reg));
	set_soc(55, 128);
	set_mv(3800);
	reg[0x06] = 0x01;
	reg[0x07] = 0x2c;
	usb_online = ac_online = 0;
	usb_current = 500;
	chargers = false;
	strcpy(fuel_gauge, profile);
	i2c_bus_num = 0;
	last_charger_high_soc = 96;
	mark_no_charger_full = 0;
	last_real_soc = charging_time_loop = 0;
	chrg_ac_psy = chrg_usb_psy = NULL;
	user_config_update = false;
	config_info = NULL;
	cw2015_dev = NULL;
	memset(cw_bat_config_info, 0, sizeof(cw_bat_config_info));
}

static struct cw_battery *bat(void)
{
	return i2c_get_clientdata(client_reg);
}

static void poll(int n)
{
	while (n--)
		bat()->battery_delay_work.work.func(&bat()->battery_delay_work.work);
}

static int prop(enum power_supply_property p)
{
	union power_supply_propval v = { -1 };
	int rc = battery->desc->get_property(battery, p, &v);

	return rc ? rc : v.intval;
}

static bool modes(const char *want)
{
	char have[256] = "";
	int i;

	for (i = 0; i < mode_n && i < 64; i++)
		snprintf(have + strlen(have), sizeof(have) - strlen(have), "%s%02x", i ? " " : "", mode_log[i]);
	mode_n = 0;
	return !strcmp(have, want);
}

static void released(const char *what)
{
	CHECK(!clients && !drivers && !wqs && !groups && !psys && !devm && !refs && !notifiers,
	      "%s: clients %d drivers %d wqs %d groups %d psys %d devm %d refs %d", what, clients, drivers, wqs, groups,
	      psys, devm, refs);
	CHECK(!cw_lock.held, "%s: lock held", what);
}

static void load_fresh(void)
{
	char cfg[256];
	int i, n;

	reset();
	CHECK(cw215_init() == 0, "load on a gauge with no profile");
	CHECK(client_reg && client_reg->bus == 0 && client_reg->addr == 0x62 && client_reg->dev.driver, "bound at 0x62");
	CHECK(profile_writes == 65 && reg[0x10] == 0x18 && reg[0x4e] == 0x40,
	      "the profile written, then 0x4f as a fresh level: %d", profile_writes);
	CHECK(reg[0x08] == 0x02, "the profile flag: 0x%02x", reg[0x08]);
	CHECK(modes("00 0f 00"), "wake, then restart on the profile");
	CHECK(reg[0x4f] == 96, "the profile's last byte read as a fresh level: %d", reg[0x4f]);
	CHECK(psys == 1 && !strcmp(battery->desc->name, "battery"), "power supply battery");
	CHECK(prop(POWER_SUPPLY_PROP_CAPACITY) == 55, "capacity %d", prop(POWER_SUPPLY_PROP_CAPACITY));
	CHECK(prop(POWER_SUPPLY_PROP_VOLTAGE_NOW) == mv_of(3800) * 1000, "voltage %d", prop(POWER_SUPPLY_PROP_VOLTAGE_NOW));
	CHECK(prop(POWER_SUPPLY_PROP_STATUS) == POWER_SUPPLY_STATUS_DISCHARGING, "discharging");
	CHECK(prop(POWER_SUPPLY_PROP_TIME_TO_EMPTY_NOW) == 300, "time to empty %d",
	      prop(POWER_SUPPLY_PROP_TIME_TO_EMPTY_NOW));
	CHECK(prop(POWER_SUPPLY_PROP_PRESENT) == 1, "present");
	CHECK(groups == 1 && wqs == 1 && bat()->battery_delay_work.queued && bat()->battery_delay_work.delay == 5,
	      "config_info and the first poll in 50 ms");

	set_soc(56, 128);
	poll(1);
	CHECK(prop(POWER_SUPPLY_PROP_CAPACITY) == 56 && changed == 1, "a new capacity: %d, %d changes",
	      prop(POWER_SUPPLY_PROP_CAPACITY), changed);
	CHECK(bat()->battery_delay_work.delay == 500, "polls every 5 s");
	set_soc(55, 0);
	poll(1);
	CHECK(prop(POWER_SUPPLY_PROP_CAPACITY) == 56, "a step of one away from mid percent is kept");

	bus_down = 1;
	poll(3);
	CHECK(prop(POWER_SUPPLY_PROP_CAPACITY) == -ENODATA && prop(POWER_SUPPLY_PROP_VOLTAGE_NOW) == -ENODATA &&
	          prop(POWER_SUPPLY_PROP_PRESENT) == -ENODATA && prop(POWER_SUPPLY_PROP_TIME_TO_EMPTY_NOW) == -ENODATA,
	      "failed reads give no data: %d", prop(POWER_SUPPLY_PROP_CAPACITY));
	CHECK(prop(POWER_SUPPLY_PROP_STATUS) == POWER_SUPPLY_STATUS_DISCHARGING && last_real_soc == -ENODATA,
	      "off a charger the status stays discharging, the last level dropped: %d", last_real_soc);
	CHECK(lines("E cw2015: gauge read failed -6\n") == 1, "one line for a run of failed reads: %s", kmsg);
	CHECK(bat()->battery_delay_work.queued, "polling goes on");
	bus_down = 0;
	poll(1);
	CHECK(prop(POWER_SUPPLY_PROP_CAPACITY) == 55 && prop(POWER_SUPPLY_PROP_VOLTAGE_NOW) == mv_of(3800) * 1000 &&
	          prop(POWER_SUPPLY_PROP_PRESENT) == 1 && prop(POWER_SUPPLY_PROP_TIME_TO_EMPTY_NOW) == 300,
	      "a good read gives the values, the last capacity not held: %d", prop(POWER_SUPPLY_PROP_CAPACITY));
	bus_down = 1;
	poll(1);
	CHECK(lines("E cw2015: gauge read failed -6\n") == 2, "a new run logs again");
	bus_down = 0;

	reg[0x0a] = 0xc0;
	set_soc(57, 128);
	mode_n = 0;
	poll(1);
	CHECK(modes("c0 00 00") && lines("I cw2015: gauge was asleep, restarted\n") == 1, "a sleeping gauge restarted");
	CHECK(prop(POWER_SUPPLY_PROP_CAPACITY) == 57, "capacity after the restart");

	for (i = 0, n = 0; i < 64; i++)
		n += snprintf(cfg + n, sizeof(cfg) - n, "%02x ", (unsigned int)(i + 1));
	profile_writes = 0;
	CHECK(dev_attr_config_info.store(&client_reg->dev, &dev_attr_config_info, cfg, strlen(cfg)) ==
	      (ssize_t)strlen(cfg), "config_info takes 64 fields");
	poll(1);
	CHECK(profile_writes == 64 && reg[0x10] == 1 && reg[0x4f] == 64, "the new profile at the next poll: %d",
	      profile_writes);
	cfg[strlen(cfg) - 4] = 0;
	profile_writes = 0;
	CHECK(dev_attr_config_info.store(&client_reg->dev, &dev_attr_config_info, cfg, strlen(cfg)) == -EINVAL,
	      "63 fields refused");
	CHECK(dev_attr_config_info.store(&client_reg->dev, &dev_attr_config_info, "100 2", 5) == -EINVAL,
	      "a field over 0xff refused");
	poll(1);
	CHECK(!profile_writes, "nothing loaded after a refused write");

	cw_bat_pm_ops.suspend(&client_reg->dev);
	CHECK(!bat()->battery_delay_work.queued, "suspend stops the poll");
	cw_bat_pm_ops.resume(&client_reg->dev);
	CHECK(bat()->battery_delay_work.queued && bat()->battery_delay_work.delay == 1, "resume polls at once");

	cw215_exit();
	released("unload");
}

static void as_read(void)
{
	reset();
	CHECK(cw215_init() == 0, "load");
	set_soc(0, 0);
	set_mv(3750);
	mode_n = 0;
	poll(2000);
	CHECK(modes("") && prop(POWER_SUPPLY_PROP_CAPACITY) == 0, "0 %% at 3.75 V stays 0 %%: %d",
	      prop(POWER_SUPPLY_PROP_CAPACITY));
	CHECK(kmsg_n == 0, "no line for 0 %%: %s", kmsg);

	set_soc(120, 0);
	poll(50);
	CHECK(modes("") && prop(POWER_SUPPLY_PROP_CAPACITY) == -ENODATA &&
	          prop(POWER_SUPPLY_PROP_VOLTAGE_NOW) == mv_of(3750) * 1000,
	      "over 100 gives no capacity, the voltage as read: %d", prop(POWER_SUPPLY_PROP_CAPACITY));
	CHECK(lines("E cw2015: capacity 120 is over 100\n") == 1, "one line for a run over 100: %s", kmsg);
	set_soc(130, 0);
	poll(1);
	CHECK(prop(POWER_SUPPLY_PROP_CAPACITY) == -ENODATA && lines(" is over 100\n") == 1, "the run goes on: %d",
	      prop(POWER_SUPPLY_PROP_CAPACITY));
	set_soc(60, 0);
	poll(1);
	CHECK(prop(POWER_SUPPLY_PROP_CAPACITY) == 60, "back in range: %d", prop(POWER_SUPPLY_PROP_CAPACITY));
	set_soc(120, 0);
	poll(1);
	CHECK(lines("E cw2015: capacity 120 is over 100\n") == 2, "a new run logs again");
	cw215_exit();
	released("as read");

	reset();
	chargers = true;
	usb_online = 1;
	CHECK(cw215_init() == 0, "load on a charger");
	CHECK(prop(POWER_SUPPLY_PROP_STATUS) == POWER_SUPPLY_STATUS_CHARGING && refs == 2, "charging, refs %d", refs);
	set_soc(0, 0);
	set_mv(3750);
	mode_n = 0;
	poll(2000);
	CHECK(modes("") && prop(POWER_SUPPLY_PROP_CAPACITY) == 0 && kmsg_n == 0, "on a charger 0 %% stays 0 %%: %s",
	      kmsg);
	set_soc(120, 0);
	poll(1);
	CHECK(prop(POWER_SUPPLY_PROP_STATUS) == -ENODATA && prop(POWER_SUPPLY_PROP_CAPACITY) == -ENODATA,
	      "on a charger over 100: no capacity, no status");
	set_soc(100, 0);
	poll(1);
	CHECK(prop(POWER_SUPPLY_PROP_STATUS) == POWER_SUPPLY_STATUS_FULL, "full at 100 %%");
	bus_down = 1;
	poll(1);
	bus_down = 0;
	CHECK(prop(POWER_SUPPLY_PROP_STATUS) == -ENODATA && prop(POWER_SUPPLY_PROP_CAPACITY) == -ENODATA,
	      "on a charger a failed read: no capacity, no status");
	reg[0x4f] = 0x80 | 96;
	set_soc(97, 0);
	poll(1);
	CHECK(reg[0x4f] == (0x80 | 96) && prop(POWER_SUPPLY_PROP_CAPACITY) == 97 &&
	          prop(POWER_SUPPLY_PROP_STATUS) == POWER_SUPPLY_STATUS_CHARGING,
	      "after a failed read the 100 %% before it is not taken as full: 0x%02x", reg[0x4f]);
	usb_current = 0;
	poll(1);
	CHECK(prop(POWER_SUPPLY_PROP_STATUS) == POWER_SUPPLY_STATUS_DISCHARGING, "no current: discharging");
	cw215_exit();
	released("charger");
}

static void levels(void)
{
	reset();
	load_profile();
	reg[0x4f] = 0x80 | 96;
	set_soc(48, 0);
	CHECK(cw215_init() == 0, "load on a gauge holding the profile");
	CHECK(!profile_writes && modes("00"), "the profile kept: %d writes", profile_writes);
	CHECK(prop(POWER_SUPPLY_PROP_CAPACITY) == 50, "96 %% reads as 100 %%: %d", prop(POWER_SUPPLY_PROP_CAPACITY));
	set_soc(48, 128);
	poll(1);
	CHECK(prop(POWER_SUPPLY_PROP_CAPACITY) == 50, "scaled poll: %d", prop(POWER_SUPPLY_PROP_CAPACITY));
	set_soc(97, 0);
	poll(1);
	CHECK(prop(POWER_SUPPLY_PROP_CAPACITY) == 100, "over the level reads 100 %%");
	cw215_exit();
	released("scaled");

	reset();
	load_profile();
	reg[0x4f] = 0x80;
	CHECK(cw215_init() == 0, "load with a level of 0");
	CHECK(reg[0x4f] == 96 && !mark_no_charger_full && prop(POWER_SUPPLY_PROP_CAPACITY) == 55,
	      "a level of 0 reads as a fresh level");
	cw215_exit();
	released("level 0");

	reset();
	load_profile();
	reg[0x15] ^= 1;
	CHECK(cw215_init() == 0, "load on a gauge with another profile");
	CHECK(profile_writes == 65 && modes("00 0f 00"), "the profile written again, then 0x4f as a fresh level: %d",
	      profile_writes);
	cw215_exit();
	released("other profile");

	reset();
	reg[0x08] = 0x05;
	CHECK(cw215_init() == 0, "load on a gauge with other config bits");
	CHECK(reg[0x08] == 0x07 && profile_writes == 65, "the profile flag set, the other config bits kept: 0x%02x",
	      reg[0x08]);
	cw215_exit();
	released("config bits");
}

static void restart_over_100(void)
{
	int n;

	reset();
	CHECK(cw215_init() == 0, "load");
	reg[0x0a] = 0xc0;
	set_soc(150, 0);
	mode_n = 0;
	n = lines("cw2015: ");
	poll(1);
	CHECK(modes("c0 00 00") && reg[0x0a] == 0x00, "a gauge found asleep restarted once, left running: 0x%02x",
	      reg[0x0a]);
	CHECK(lines("cw2015: ") == n + 1 && lines("E cw2015: capacity 150 after 3.6 s\n") == 1,
	      "one line for a restart whose capacity stays over 100: %s", kmsg);
	CHECK(prop(POWER_SUPPLY_PROP_CAPACITY) == -ENODATA && prop(POWER_SUPPLY_PROP_VOLTAGE_NOW) == mv_of(3800) * 1000,
	      "no capacity, the voltage as read: %d", prop(POWER_SUPPLY_PROP_CAPACITY));
	poll(50);
	CHECK(modes("") && lines("cw2015: ") == n + 1, "later polls: no restart, no line: %s", kmsg);
	CHECK(prop(POWER_SUPPLY_PROP_CAPACITY) == -ENODATA, "later polls: no capacity");
	set_soc(60, 0);
	poll(1);
	CHECK(prop(POWER_SUPPLY_PROP_CAPACITY) == 60 && modes(""), "a capacity in range is reported: %d",
	      prop(POWER_SUPPLY_PROP_CAPACITY));
	cw215_exit();
	released("restart over 100");
}

static void fail_cases(void)
{
	reset();
	fuel_gauge[190] = 0;
	CHECK(cw215_init() == -EINVAL && !clients, "a short profile fails the load");
	CHECK(lines("E cw2015: fuel_gauge is 190 characters, want 191\n") == 1, "length line: %s", kmsg);
	released("short profile");

	reset();
	fuel_gauge[4] = 'G';
	CHECK(cw215_init() == -EINVAL, "no hex fails the load");
	CHECK(lines("E cw2015: fuel_gauge byte 2 is no hex byte\n") == 1, "hex line: %s", kmsg);
	released("no hex");

	reset();
	fuel_gauge[2] = ';';
	CHECK(cw215_init() == -EINVAL, "another separator fails the load");
	CHECK(lines("E cw2015: fuel_gauge byte 1 is no hex byte\n") == 1, "separator line: %s", kmsg);
	released("separator");

	reset();
	fail_client = 1;
	CHECK(cw215_init() == -ENODEV, "no i2c device fails the load");
	CHECK(lines("E cw2015: i2c device on bus 0 failed\n") == 1, "device line: %s", kmsg);
	released("no device");

	reset();
	bus_down = 1;
	CHECK(cw215_init() == -ENODEV, "no gauge on the bus fails the load");
	CHECK(lines("E cw2015: gauge set-up failed -6\n") == 1 && lines("E cw2015: probe failed\n") == 1,
	      "no gauge lines: %s", kmsg);
	released("no gauge");

	reset();
	config_sticks = 0;
	CHECK(cw215_init() == -ENODEV, "a profile the gauge does not take fails the load");
	CHECK(lines("E cw2015: config reads 0x00 after the profile\n") == 1, "config line: %s", kmsg);
	released("config");

	reset();
	set_soc(200, 0);
	CHECK(cw215_init() == -ENODEV, "no capacity fails the load");
	CHECK(lines("E cw2015: capacity 200 after 3.6 s\n") == 1 && reg[0x0a] == 0xc0,
	      "capacity line, the gauge put to sleep: %s", kmsg);
	released("no capacity");

	reset();
	bad_byte = 0x4f;
	CHECK(cw215_init() == -ENODEV, "a profile byte that reads back wrong fails the load");
	CHECK(lines("E cw2015: profile byte 64 reads 0x66, written 0x99\n") == 1 &&
	          lines("E cw2015: gauge set-up failed -5\n") == 1,
	      "readback line: %s", kmsg);
	CHECK(!(reg[0x08] & 0x02) && modes("00"), "no profile flag, no restart: 0x%02x", reg[0x08]);
	released("profile readback");

	reset();
	chargers = true;
	fail_psy = 1;
	CHECK(cw215_init() == -ENODEV, "a power supply that does not register fails the load");
	CHECK(lines("E cw2015: power supply failed -12\n") == 1, "power supply line: %s", kmsg);
	released("power supply");

	reset();
	fail_group = 1;
	CHECK(cw215_init() == -ENODEV, "config_info that cannot be made fails the load");
	released("group");

	reset();
	fail_wq = 1;
	CHECK(cw215_init() == -ENODEV, "no workqueue fails the load");
	CHECK(lines("E cw2015: no workqueue\n") == 1, "workqueue line: %s", kmsg);
	released("workqueue");

	reset();
	fail_driver = 1;
	CHECK(cw215_init() == -EBUSY, "a driver that does not register fails the load");
	CHECK(lines("E cw2015: driver register failed -16\n") == 1, "driver line: %s", kmsg);
	released("driver");
}

int main(void)
{
	load_fresh();
	as_read();
	levels();
	restart_over_100();
	fail_cases();
	printf("gauge_test: %d checks, %d failed\n", checks, failed);
	return failed ? 1 : 0;
}
