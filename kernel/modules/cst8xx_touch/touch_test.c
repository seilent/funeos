// SPDX-License-Identifier: GPL-2.0
#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t u8;
typedef uint16_t u16;

#define __init
#define __exit
#define KERN_ERR "E "
#define KERN_INFO "I "
#define GFP_KERNEL 0
#define BUS_I2C 0x18
#define EV_SYN 0x00
#define EV_KEY 0x01
#define EV_ABS 0x03
#define SYN_REPORT 0
#define SYN_MT_REPORT 2
#define BTN_TOUCH 0x14a
#define ABS_X 0x00
#define ABS_Y 0x01
#define ABS_MT_SLOT 0x2f
#define ABS_MT_TOUCH_MAJOR 0x30
#define ABS_MT_POSITION_X 0x35
#define ABS_MT_POSITION_Y 0x36
#define ABS_MT_TRACKING_ID 0x39
#define ABS_MT_PRESSURE 0x3a
#define ABS_CNT 0x40
#define KEY_CNT 0x300
#define INPUT_PROP_DIRECT 0x01
#define I2C_M_RD 0x0001
#define IRQF_TRIGGER_FALLING 0x00000002
#define IRQF_ONESHOT 0x00002000
#define IRQ_HANDLED 1
#define FB_EVENT_MODE_CHANGE 0x01
#define FB_EVENT_BLANK 0x09
#define FB_BLANK_UNBLANK 0
#define FB_BLANK_NORMAL 1
#define FB_BLANK_POWERDOWN 4
#define BITS (8 * sizeof(long))
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define clamp(v, lo, hi) ((v) < (lo) ? (lo) : (v) > (hi) ? (hi) : (v))
#define container_of(p, t, m) ((t *)((char *)(p) - offsetof(t, m)))
#define IS_ERR(p) ((unsigned long)(p) >= (unsigned long)-4095)
#define PTR_ERR(p) ((long)(p))
#define ERR_PTR(e) ((void *)(long)(e))
#define I2C_BOARD_INFO(t, a) .type = t, .addr = (a)
#define INIT_WORK(w, f) ((w)->func = (f), (w)->queued = 0)
#define module_param(n, t, p) struct st_none
#define module_param_cb(n, o, a, p) struct st_none
#define module_init(f) struct st_none
#define module_exit(f) struct st_none
#define MODULE_DESCRIPTION(s) struct st_none
#define MODULE_AUTHOR(s) struct st_none
#define MODULE_LICENSE(s) struct st_none

#ifdef CST_R1
#define T_W 480
#define T_H 800
#define T_ID 0xaa
#define T_FW 0xa6
#define T_SLEEP 0xa5
#define T_NAME "touch_r1_test"
#else
#define T_W 240
#define T_H 320
#define T_ID 0xa7
#define T_FW 0xa9
#define T_SLEEP 0xe5
#define T_NAME "touch_test"
#endif
#define T_PROJECT 0xa8
#define T_ADDR 0x15
#define T_BUS 1
#define T_RESET 17
#define T_IRQ_PIN 16
#define T_IRQ 100

typedef int irqreturn_t;
typedef irqreturn_t (*irq_handler_t)(int irq, void *data);

struct kernel_param_ops {
	int none;
};

struct device {
	struct device *parent;
};

struct i2c_adapter {
	int nr;
};

struct i2c_board_info {
	char type[20];
	unsigned short addr;
};

struct i2c_client {
	unsigned short addr;
	char name[20];
	struct i2c_adapter *adapter;
	struct device dev;
};

struct i2c_msg {
	u16 addr;
	u16 flags;
	u16 len;
	u8 *buf;
};

struct input_id {
	unsigned short bustype, vendor, product, version;
};

struct input_dev {
	const char *name;
	struct input_id id;
	struct device dev;
	unsigned long evbit[1];
	unsigned long keybit[KEY_CNT / BITS + 1];
	unsigned long propbit[1];
	int absset[ABS_CNT], absmin[ABS_CNT], absmax[ABS_CNT];
};

struct regulator {
	char name[32];
};

struct work_struct {
	void (*func)(struct work_struct *work);
	int queued;
};

struct workqueue_struct {
	int none;
};

struct notifier_block {
	int (*notifier_call)(struct notifier_block *nb, unsigned long event, void *data);
};

struct fb_event {
	void *info;
	void *data;
};

static char kmsg[16384];
static size_t kmsg_n;
static char events[8192];
static size_t events_n;
static char calls[4096];
static size_t calls_n;
static u8 regs[256];
static u8 frame[32];
static int reads[256];
static int allocs, overruns, inputs, clients, pins, irqs, wqs, notifiers, supplies, enabled, bad_writes;
static int irq_depth, sleeps_ms, writes, unbalanced;
static int fail_alloc, fail_bus, fail_client, fail_reset_pin, fail_irq_pin, fail_supply, fail_voltage, fail_enable;
static int fail_wq, fail_input_alloc, fail_input, fail_irq_map, fail_irq, fail_fb, fail_read_reg, fail_write;
static int volts_min, volts_max, voltages;
static int reset_level = -1;
static struct input_dev *input_reg;
static struct i2c_client *client_reg;
static struct notifier_block *fb_reg;
static irq_handler_t irq_thread;
static void *irq_dev;
static unsigned long irq_flags;
static const char *irq_name;
static struct workqueue_struct the_wq;
static struct regulator the_vdd;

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

static void logto(char *buf, size_t size, size_t *len, const char *fmt, ...) __attribute__((format(printf, 4, 5)));

static void logto(char *buf, size_t size, size_t *len, const char *fmt, ...)
{
	va_list ap;
	int n;

	va_start(ap, fmt);
	n = vsnprintf(buf + *len, size - *len, fmt, ap);
	va_end(ap);
	if (n > 0)
		*len += (size_t)n < size - *len ? (size_t)n : size - *len - 1;
}

#define CALL(...) logto(calls, sizeof(calls), &calls_n, __VA_ARGS__)
#define EVENT(...) logto(events, sizeof(events), &events_n, __VA_ARGS__)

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

static void msleep(unsigned int ms)
{
	sleeps_ms += (int)ms;
	CALL("sleep %u ", ms);
}

static struct i2c_adapter the_bus = { T_BUS };

static struct i2c_adapter *i2c_get_adapter(int nr)
{
	return fail_bus || nr != T_BUS ? NULL : &the_bus;
}

static void i2c_put_adapter(struct i2c_adapter *adap)
{
}

static struct i2c_client *i2c_new_device(struct i2c_adapter *adap, struct i2c_board_info const *info)
{
	struct i2c_client *c;

	if (fail_client || info->addr > 0x7f)
		return NULL;
	c = calloc(1, sizeof(*c));
	c->addr = info->addr;
	c->adapter = adap;
	snprintf(c->name, sizeof(c->name), "%s", info->type);
	clients++;
	client_reg = c;
	return c;
}

static void i2c_unregister_device(struct i2c_client *c)
{
	clients--;
	client_reg = NULL;
	free(c);
}

static bool panel_reg(u8 reg)
{
	return reg == 0x00 || reg == T_ID || reg == T_FW || reg == T_PROJECT;
}

static int i2c_transfer(struct i2c_adapter *adap, struct i2c_msg *msgs, int num)
{
	u8 reg;

	if (num != 2 || msgs[0].addr != T_ADDR || msgs[1].addr != T_ADDR || msgs[0].flags || msgs[0].len != 1 ||
	    msgs[1].flags != I2C_M_RD || !panel_reg(msgs[0].buf[0])) {
		bad_writes++;
		return -EINVAL;
	}
	reg = msgs[0].buf[0];
	reads[reg]++;
	CALL("read %02x ", reg);
	if (fail_read_reg == reg + 1)
		return -EIO;
	if (!reg)
		memcpy(msgs[1].buf, frame, msgs[1].len);
	else if (msgs[1].len == 1)
		msgs[1].buf[0] = regs[reg];
	else
		bad_writes++;
	return num;
}

static int i2c_master_send(const struct i2c_client *c, const char *buf, int count)
{
	writes++;
	CALL("write %02x=%02x ", (u8)buf[0], count > 1 ? (u8)buf[1] : 0);
	if (c->addr != T_ADDR || count != 2 || (u8)buf[0] != T_SLEEP || buf[1] != 0x03)
		bad_writes++;
	return fail_write ? -EIO : count;
}

static int gpio_request(unsigned int gpio, const char *label)
{
	if ((gpio == T_RESET && (fail_reset_pin || strcmp(label, "tp_reset"))) ||
	    (gpio == T_IRQ_PIN && (fail_irq_pin || strcmp(label, "tp_irq"))) || (gpio != T_RESET && gpio != T_IRQ_PIN))
		return -EBUSY;
	pins++;
	return 0;
}

static void gpio_free(unsigned int gpio)
{
	pins--;
}

static int gpio_direction_output(unsigned int gpio, int value)
{
	if (gpio == T_RESET) {
		reset_level = value;
		CALL("reset %d ", value);
	}
	return 0;
}

static int gpio_to_irq(unsigned int gpio)
{
	return fail_irq_map || gpio != T_IRQ_PIN ? -EINVAL : T_IRQ;
}

static int request_threaded_irq(unsigned int irq, irq_handler_t handler, irq_handler_t thread, unsigned long flags,
				const char *name, void *dev)
{
	if (fail_irq || handler || irq != T_IRQ)
		return -EBUSY;
	irq_thread = thread;
	irq_dev = dev;
	irq_flags = flags;
	irq_name = name;
	irqs++;
	CALL("request_irq ");
	return 0;
}

static void free_irq(unsigned int irq, void *dev)
{
	if (dev != irq_dev)
		unbalanced++;
	irq_thread = NULL;
	irqs--;
	CALL("free_irq ");
}

static void disable_irq(unsigned int irq)
{
	irq_depth++;
	CALL("disable_irq ");
}

static void enable_irq(unsigned int irq)
{
	if (!irq_depth)
		unbalanced++;
	irq_depth--;
	CALL("enable_irq ");
}

static struct regulator *regulator_get(struct device *dev, const char *id)
{
	if (fail_supply)
		return ERR_PTR(-ENODEV);
	snprintf(the_vdd.name, sizeof(the_vdd.name), "%s", id);
	supplies++;
	return &the_vdd;
}

static void regulator_put(struct regulator *r)
{
	supplies--;
	CALL("regulator_put ");
}

static int regulator_count_voltages(struct regulator *r)
{
	return voltages;
}

static int regulator_set_voltage(struct regulator *r, int min, int max)
{
	if (fail_voltage)
		return -EINVAL;
	volts_min = min;
	volts_max = max;
	return 0;
}

static int regulator_enable(struct regulator *r)
{
	if (fail_enable)
		return -EIO;
	enabled++;
	CALL("supply on ");
	return 0;
}

static int regulator_disable(struct regulator *r)
{
	if (!enabled)
		unbalanced++;
	enabled--;
	CALL("supply off ");
	return 0;
}

static struct workqueue_struct *create_singlethread_workqueue(const char *name)
{
	if (fail_wq || strcmp(name, "hyn_wq"))
		return NULL;
	wqs++;
	return &the_wq;
}

static void destroy_workqueue(struct workqueue_struct *wq)
{
	wqs--;
	CALL("destroy_wq ");
}

static bool queue_work(struct workqueue_struct *wq, struct work_struct *w)
{
	if (!wq)
		unbalanced++;
	w->queued = 1;
	return true;
}

static bool cancel_work_sync(struct work_struct *w)
{
	bool was = w->queued;

	w->queued = 0;
	CALL("cancel_work ");
	return was;
}

static int fb_register_client(struct notifier_block *nb)
{
	if (fail_fb)
		return -EINVAL;
	fb_reg = nb;
	notifiers++;
	return 0;
}

static int fb_unregister_client(struct notifier_block *nb)
{
	fb_reg = NULL;
	notifiers--;
	CALL("fb_unregister ");
	return 0;
}

static struct input_dev *input_allocate_device(void)
{
	struct input_dev *d;

	if (fail_input_alloc)
		return NULL;
	d = calloc(1, sizeof(*d));
	inputs++;
	return d;
}

static void input_free_device(struct input_dev *d)
{
	if (!d)
		return;
	inputs--;
	free(d);
}

static int input_register_device(struct input_dev *d)
{
	if (fail_input)
		return -EINVAL;
	input_reg = d;
	return 0;
}

static void input_unregister_device(struct input_dev *d)
{
	input_reg = NULL;
	CALL("input_unregister ");
	input_free_device(d);
}

static void __set_bit(int nr, unsigned long *addr)
{
	addr[nr / BITS] |= 1UL << (nr % BITS);
}

static bool bit(const unsigned long *addr, int nr)
{
	return addr[nr / BITS] & (1UL << (nr % BITS));
}

static void input_set_abs_params(struct input_dev *d, unsigned int axis, int min, int max, int fuzz, int flat)
{
	__set_bit(EV_ABS, d->evbit);
	d->absset[axis] = 1;
	d->absmin[axis] = min;
	d->absmax[axis] = max;
}

static void input_event(struct input_dev *d, unsigned int type, unsigned int code, int value)
{
	if (type == EV_ABS)
		EVENT("A%x=%d ", code, value);
	else if (type == EV_KEY)
		EVENT("K%x=%d ", code, value);
	else if (code == SYN_MT_REPORT)
		EVENT("M ");
	else
		EVENT("S\n");
}

static void input_report_abs(struct input_dev *d, unsigned int code, int value)
{
	input_event(d, EV_ABS, code, value);
}

static void input_report_key(struct input_dev *d, unsigned int code, int value)
{
	input_event(d, EV_KEY, code, value);
}

static void input_mt_sync(struct input_dev *d)
{
	input_event(d, EV_SYN, SYN_MT_REPORT, 0);
}

static void input_sync(struct input_dev *d)
{
	input_event(d, EV_SYN, SYN_REPORT, 0);
}

#include "cst8xx_touch.c"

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

static void clear_logs(void)
{
	memset(kmsg, 0, sizeof(kmsg));
	kmsg_n = 0;
	memset(events, 0, sizeof(events));
	events_n = 0;
	memset(calls, 0, sizeof(calls));
	calls_n = 0;
	memset(reads, 0, sizeof(reads));
	sleeps_ms = 0;
	writes = 0;
}

static void reset(void)
{
	clear_logs();
	allocs = overruns = inputs = clients = pins = irqs = wqs = notifiers = supplies = enabled = 0;
	irq_depth = unbalanced = 0;
	fail_alloc = fail_bus = fail_client = fail_reset_pin = fail_irq_pin = fail_supply = fail_voltage = 0;
	fail_enable = fail_wq = fail_input_alloc = fail_input = fail_irq_map = fail_irq = fail_fb = 0;
	fail_read_reg = fail_write = 0;
	volts_min = volts_max = 0;
	voltages = 1;
	reset_level = -1;
	input_reg = NULL;
	client_reg = NULL;
	fb_reg = NULL;
	irq_thread = NULL;
	memset(regs, 0, sizeof(regs));
	memset(frame, 0xff, sizeof(frame));
	regs[T_ID] = 0xb5;
	regs[T_FW] = 0x02;
	regs[T_PROJECT] = 0x21;
	cst_i2c_bus_num = T_BUS;
	cst_i2c_addr = T_ADDR;
	cst_x_coords_min = 0;
	cst_y_coords_min = 0;
	cst_x_coords_max = T_W;
	cst_y_coords_max = T_H;
	cst_x_coords_flip = 0;
	cst_y_coords_flip = 0;
	cst_x_y_coords_exchange = 0;
	cst_reset_gpio = T_RESET;
	cst_irq_gpio = T_IRQ_PIN;
	cst_power_en_gpio = -1;
	cst_power_en_level = 1;
	cst_max_touch_number = 1;
	cst_regulator_name = "aldo2";
}

static void released(const char *what)
{
	CHECK(!allocs && !inputs && !clients && !pins && !irqs && !wqs && !notifiers && !supplies && !enabled,
	      "%s: allocs %d inputs %d clients %d pins %d irqs %d wqs %d notifiers %d supplies %d enabled %d", what,
	      allocs, inputs, clients, pins, irqs, wqs, notifiers, supplies, enabled);
	CHECK(!input_reg && !client_reg && !fb_reg && !irq_thread && !hyn, "%s: still registered", what);
	CHECK(!overruns && !unbalanced, "%s: overruns %d unbalanced %d", what, overruns, unbalanced);
	CHECK(!bad_writes, "%s: %d transfers that are not a register read or the sleep write", what, bad_writes);
}

static void fail_load(const char *what, int want, const char *line)
{
	int ret = hyn_init();

	CHECK(ret == want, "%s: rc %d, want %d", what, ret, want);
	CHECK(lines(line) == 1, "%s: no line '%s': %s", what, line, kmsg);
	CHECK(!writes, "%s: %d writes", what, writes);
	released(what);
}

static void put(int i, int event, int x, int y, int id, int weight, int area)
{
	u8 *p = frame + HYN_POINTS_OFF + HYN_POINT_LEN * i;

	p[0] = (u8)(event << 6 | (x >> 8 & 0x0f));
	p[1] = (u8)x;
	p[2] = (u8)(id << 4 | (y >> 8 & 0x0f));
	p[3] = (u8)y;
	p[4] = (u8)weight;
	p[5] = (u8)(area << 4);
}

static const char *irq_frame(int points)
{
	frame[0] = 0;
	frame[1] = 0;
	frame[2] = (u8)points;
	memset(events, 0, sizeof(events));
	events_n = 0;
	CHECK(irq_thread(T_IRQ, irq_dev) == IRQ_HANDLED, "irq handled");
	return events;
}

static void blank(int value)
{
	struct fb_event ev = { NULL, &value };

	CHECK(fb_reg->notifier_call(fb_reg, FB_EVENT_BLANK, &ev) == 0, "fb event %d", value);
}

static void run_resume(void)
{
	if (hyn->resume_work.queued) {
		hyn->resume_work.queued = 0;
		hyn->resume_work.func(&hyn->resume_work);
	}
}

static void load_case(void)
{
	char want[256];
	struct input_dev *in;

	reset();
	CHECK(hyn_init() == 0, "load: %s", kmsg);
	snprintf(want, sizeof(want),
		 "I hyn_ts: chip 0xb5 firmware 0x02 project 0x21, x 0..%d y 0..%d, contacts 1\n", T_W - 1, T_H - 1);
	CHECK(!strcmp(kmsg, want), "load line only: %s", kmsg);
	in = input_reg;
	CHECK(in && !strcmp(in->name, "hyn_ts") && in->id.bustype == BUS_I2C && !in->id.vendor && !in->id.product &&
	      !in->id.version && in->dev.parent == &client_reg->dev,
	      "input name, id and parent");
	CHECK(!strcmp(client_reg->name, "i2c-cst8xx") && client_reg->addr == T_ADDR, "i2c device %s %x",
	      client_reg->name, client_reg->addr);
	CHECK(in->evbit[0] == (1UL << EV_SYN | 1UL << EV_KEY | 1UL << EV_ABS), "ev bits %lx", in->evbit[0]);
	CHECK(bit(in->keybit, BTN_TOUCH) && in->propbit[0] == 1UL << INPUT_PROP_DIRECT, "BTN_TOUCH and direct");
	CHECK(in->absset[ABS_MT_POSITION_X] && in->absmin[ABS_MT_POSITION_X] == 0 &&
	      in->absmax[ABS_MT_POSITION_X] == T_W - 1, "absinfo x %d..%d, want 0..%d", in->absmin[ABS_MT_POSITION_X],
	      in->absmax[ABS_MT_POSITION_X], T_W - 1);
	CHECK(in->absset[ABS_MT_POSITION_Y] && in->absmin[ABS_MT_POSITION_Y] == 0 &&
	      in->absmax[ABS_MT_POSITION_Y] == T_H - 1, "absinfo y %d..%d, want 0..%d", in->absmin[ABS_MT_POSITION_Y],
	      in->absmax[ABS_MT_POSITION_Y], T_H - 1);
	CHECK(in->absmax[ABS_MT_TRACKING_ID] == 15 && in->absmax[ABS_MT_TOUCH_MAJOR] == 255 &&
	      in->absmax[ABS_MT_PRESSURE] == 255, "tracking id, major and pressure ranges");
	CHECK(!in->absset[ABS_MT_SLOT] && !in->absset[ABS_X] && !in->absset[ABS_Y],
	      "protocol A: no slots, no single touch axes");
	CHECK(!strcmp(the_vdd.name, "aldo2") && volts_min == 2800000 && volts_max == 3300000 && enabled == 1,
	      "supply %s %d..%d enabled %d", the_vdd.name, volts_min, volts_max, enabled);
	snprintf(want, sizeof(want), "supply on reset 0 sleep 20 reset 1 sleep 200 read %02x read %02x read %02x request_irq ",
		 T_ID, T_FW, T_PROJECT);
	CHECK(!strcmp(calls, want), "load sequence: %s", calls);
	CHECK(reads[T_ID] == 1 && reads[T_FW] == 1 && reads[T_PROJECT] == 1, "each id register read once");
	CHECK(irq_flags == (IRQF_TRIGGER_FALLING | IRQF_ONESHOT) && !strcmp(irq_name, "hyn_ts") && irq_dev == hyn,
	      "threaded irq, falling, oneshot");
	CHECK(fb_reg && !writes, "fb notifier, no writes");
	hyn_exit();
	released("load");
}

static void unload_case(void)
{
	reset();
	CHECK(hyn_init() == 0, "load");
	clear_logs();
	hyn_exit();
	CHECK(!strcmp(calls, "fb_unregister cancel_work destroy_wq free_irq input_unregister supply off reset 0 "
			     "regulator_put "),
	      "unload order: %s", calls);
	released("unload");

	reset();
	CHECK(hyn_init() == 0, "load");
	blank(FB_BLANK_POWERDOWN);
	clear_logs();
	hyn_exit();
	CHECK(!strstr(calls, "supply off"), "unload while blanked: the supply was off already: %s", calls);
	released("unload blanked");
}

static void frame_case(void)
{
	static const int taps[][2] = { { 20, 26 }, { 238, 23 }, { 222, 309 }, { 28, 300 }, { 128, 168 } };
	char want[256];
	unsigned int i;

	reset();
	CHECK(hyn_init() == 0, "load");
	for (i = 0; i < ARRAY_SIZE(taps); i++) {
		int x = taps[i][0] * T_W / 240, y = taps[i][1] * T_H / 320;

		put(0, 0, x, y, 0, 0, 0);
		snprintf(want, sizeof(want), "A39=0 A3a=63 A30=9 A35=%d A36=%d M K14a=1 S\n", x, y);
		CHECK(!strcmp(irq_frame(1), want), "tap %u down: %s", i, events);
		put(0, 2, x, y, 0, 0, 0);
		CHECK(!strcmp(irq_frame(1), "K14a=1 S\n"), "tap %u held, every other frame: %s", i, events);
		CHECK(!strcmp(irq_frame(1), want), "tap %u held, reported again: %s", i, events);
		put(0, 1, x, y, 0, 0, 0);
		CHECK(!strcmp(irq_frame(0), "K14a=0 M S\n"), "tap %u up, no position: %s", i, events);
	}

	put(0, 0, T_W + 5, T_H, 0, 0x30, 5);
	snprintf(want, sizeof(want), "A39=0 A3a=48 A30=5 A35=%d A36=%d M K14a=1 S\n", T_W - 1, T_H - 1);
	CHECK(!strcmp(irq_frame(1), want), "a position past the panel is clamped to the absinfo: %s", events);
	put(0, 1, 0, 0, 0, 0, 0);
	irq_frame(0);

	put(0, 0, 10, 10, 1, 0, 0);
	CHECK(strstr(irq_frame(1), "A39=1 "), "tracking id 1: %s", events);
	put(0, 1, 0, 0, 1, 0, 0);
	irq_frame(0);

	put(0, 0, 10, 10, 0, 0, 0);
	CHECK(!strcmp(irq_frame(2), ""), "more contacts than cst_max_touch_number: the frame is dropped: %s", events);
	put(0, 0, 10, 10, 2, 0, 0);
	CHECK(!strcmp(irq_frame(1), ""), "a contact id of 2 or more: the frame is dropped: %s", events);
	put(0, 0, 11, 12, 0, 0, 0);
	CHECK(strstr(irq_frame(1), "A35=11 A36=12 "), "the next down after a dropped frame is reported: %s", events);
	put(0, 3, 11, 12, 0, 0, 0);
	CHECK(!strcmp(irq_frame(1), "K14a=1 S\n"), "a contact with event 3 is not reported: %s", events);
	put(0, 0, 11, 12, 0, 0, 0);
	CHECK(strstr(irq_frame(1), "A35=11 "), "event 3 resets the frame count: %s", events);

	clear_logs();
	fail_read_reg = HYN_REG_DATA + 1;
	CHECK(!strcmp(irq_frame(1), "") && lines("E hyn_ts: frame read failed -5\n") == 1,
	      "a frame that cannot be read is dropped with its line: %s", kmsg);
	CHECK(reads[0] == 1, "one read per interrupt");
	for (i = 0; i < 20; i++)
		irq_frame(1);
	CHECK(reads[0] == 21 && lines("E hyn_ts: frame read failed -5\n") == 1, "a run of failed reads: one line: %s",
	      kmsg);
	fail_read_reg = 0;
	irq_frame(1);
	fail_read_reg = HYN_REG_DATA + 1;
	irq_frame(1);
	CHECK(lines("E hyn_ts: frame read failed -5\n") == 2, "a good read, then a new failure: a second line: %s", kmsg);
	fail_read_reg = 0;
	hyn_exit();
	released("frames");

	reset();
	cst_max_touch_number = 2;
	CHECK(hyn_init() == 0, "two contacts: load");
	put(0, 0, 10, 20, 0, 0, 0);
	put(1, 0, 30, 40, 1, 0, 0);
	CHECK(!strcmp(irq_frame(2), "A39=0 A3a=63 A30=9 A35=10 A36=20 M A39=1 A3a=63 A30=9 A35=30 A36=40 M K14a=1 S\n"),
	      "two contacts: %s", events);
	put(1, 1, 30, 40, 1, 0, 0);
	CHECK(!strcmp(irq_frame(1), "K14a=1 S\n"), "the second lifts, the first held: %s", events);
	put(0, 0, 15, 25, 0, 0, 0);
	put(1, 0, 35, 45, 1, 0, 0);
	CHECK(!strcmp(irq_frame(1), "A39=0 A3a=63 A30=9 A35=15 A36=25 M K14a=1 S\n"),
	      "two slots down, a frame that counts one: only slot 0 goes out: %s", events);
	hyn_exit();
	released("two contacts");
}

static void blank_case(void)
{
	char want[128];

	reset();
	CHECK(hyn_init() == 0, "load");
	clear_logs();
	blank(FB_BLANK_POWERDOWN);
	snprintf(want, sizeof(want), "cancel_work disable_irq write %02x=03 supply off reset 0 ", T_SLEEP);
	CHECK(!strcmp(calls, want), "blank: %s", calls);
	CHECK(irq_depth == 1 && !enabled && !reset_level && hyn->suspended, "blank: irq off, supply off, reset held");
	clear_logs();
	blank(FB_BLANK_POWERDOWN);
	CHECK(!strcmp(calls, "cancel_work ") && irq_depth == 1, "a second blank does nothing: %s", calls);
	blank(FB_BLANK_NORMAL);
	CHECK(!hyn->resume_work.queued && irq_depth == 1, "FB_BLANK_NORMAL does nothing");
	{
		int v = FB_BLANK_UNBLANK;
		struct fb_event ev = { NULL, &v };

		fb_reg->notifier_call(fb_reg, FB_EVENT_MODE_CHANGE, &ev);
		CHECK(!hyn->resume_work.queued, "another fb event does nothing");
	}

	clear_logs();
	blank(FB_BLANK_UNBLANK);
	CHECK(hyn->resume_work.queued && !strcmp(calls, ""), "unblank queues the worker and returns");
	run_resume();
	snprintf(want, sizeof(want), "supply on reset 0 sleep 20 reset 1 sleep 200 read %02x enable_irq ", T_ID);
	CHECK(!strcmp(calls, want), "resume: %s", calls);
	CHECK(!strcmp(events, "M K14a=0 S\n"), "resume releases the contact: %s", events);
	CHECK(!irq_depth && enabled == 1 && !hyn->suspended && !strcmp(kmsg, ""), "resume: irq on, no line: %s", kmsg);
	clear_logs();
	blank(FB_BLANK_UNBLANK);
	run_resume();
	CHECK(!strcmp(calls, "") && !irq_depth, "an unblank while on does nothing: %s", calls);

	blank(FB_BLANK_POWERDOWN);
	blank(FB_BLANK_UNBLANK);
	clear_logs();
	blank(FB_BLANK_POWERDOWN);
	CHECK(!hyn->resume_work.queued && !strcmp(calls, "cancel_work ") && irq_depth == 1,
	      "a blank before the worker ran cancels it and leaves the panel off: %s", calls);

	clear_logs();
	regs[T_ID] = 0xb6;
	blank(FB_BLANK_UNBLANK);
	run_resume();
	CHECK(lines("E hyn_ts: chip id after unblank: read 0, 0xb6, want 0xb5\n") == 1 && !irq_depth,
	      "another chip id after unblank: its line: %s", kmsg);
	CHECK(reads[T_ID] == 1, "one chip id read after unblank: %d", reads[T_ID]);

	blank(FB_BLANK_POWERDOWN);
	clear_logs();
	fail_read_reg = T_ID + 1;
	blank(FB_BLANK_UNBLANK);
	run_resume();
	CHECK(lines("E hyn_ts: chip id after unblank: read -5, 0x00, want 0xb5\n") == 1 && reads[T_ID] == 1,
	      "no answer after unblank: one read, its line: %s", kmsg);
	fail_read_reg = 0;

	blank(FB_BLANK_POWERDOWN);
	clear_logs();
	fail_enable = 1;
	blank(FB_BLANK_UNBLANK);
	run_resume();
	CHECK(lines("E hyn_ts: supply aldo2 on failed -5\n") == 1 && irq_depth == 1 && hyn->suspended && !reads[T_ID],
	      "a supply that does not come on: its line, the panel stays off: %s", kmsg);
	fail_enable = 0;

	clear_logs();
	fail_write = 1;
	blank(FB_BLANK_UNBLANK);
	run_resume();
	blank(FB_BLANK_POWERDOWN);
	CHECK(lines("E hyn_ts: sleep write failed -5\n") == 1 && !enabled && irq_depth == 1,
	      "a sleep write that fails: its line, the supply still goes off: %s", kmsg);
	fail_write = 0;
	hyn_exit();
	released("blank");
}

static void hold_blank_case(void)
{
	char want[128];
	int x = 100 * T_W / 240, y = 200 * T_H / 320;

	reset();
	CHECK(hyn_init() == 0, "load");
	put(0, 0, 20, 30, 0, 0, 0);
	irq_frame(1);
	put(0, 2, 20, 30, 0, 0, 0);
	irq_frame(1);
	irq_frame(1);
	blank(FB_BLANK_POWERDOWN);
	clear_logs();
	blank(FB_BLANK_UNBLANK);
	run_resume();
	CHECK(!strcmp(events, "M K14a=0 S\n"), "the unblank releases the held contact: %s", events);
	put(0, 0, x, y, 0, 0, 0);
	snprintf(want, sizeof(want), "A39=0 A3a=63 A30=9 A35=%d A36=%d M K14a=1 S\n", x, y);
	CHECK(!strcmp(irq_frame(1), want), "a new touch after the unblank reports its first frame at its position: %s",
	      events);

	put(0, 1, x, y, 0, 0, 0);
	irq_frame(0);
	put(0, 0, 50, 60, 0, 0, 0);
	CHECK(!strcmp(irq_frame(0), "K14a=0 M S\n"), "a frame that counts no contact reports no slot: %s", events);
	put(0, 0, 70, 80, 0, 0, 0);
	CHECK(!strcmp(irq_frame(1), "A39=0 A3a=63 A30=9 A35=70 A36=80 M K14a=1 S\n"),
	      "after BTN_TOUCH 0 the next touch reports at once: %s", events);

	blank(FB_BLANK_POWERDOWN);
	blank(FB_BLANK_UNBLANK);
	run_resume();
	memset(frame, 0, sizeof(frame));
	CHECK(!strcmp(irq_frame(0), "K14a=0 M S\n"), "the first frame after an unblank, all zero: no contact: %s", events);
	put(0, 0, x, y, 0, 0, 0);
	CHECK(!strcmp(irq_frame(1), want), "then a touch reports at its position: %s", events);
	hyn_exit();
	released("hold blank");
}

static void firmware_case(void)
{
	reset();
	regs[T_ID] = 0xb5;
	regs[T_FW] = 0x00;
	regs[T_PROJECT] = 0x21;
	CHECK(hyn_init() == 0, "firmware version 0: the load goes on");
	CHECK(!writes, "firmware version 0: nothing written: %s", calls);
	CHECK(client_reg->addr == T_ADDR, "the client stays at the panel address");
	hyn_exit();
	released("firmware version 0");

	reset();
	fail_read_reg = T_ID + 1;
	fail_load("chip id read fails", -EIO, "E hyn_ts: no answer at 1-0015 register 0x");
	CHECK(reads[T_ID] == 1 && !reads[T_FW] && !reads[T_PROJECT], "no answer: one read, no retry");
	CHECK(lines("E hyn_ts: load failed -5\n") == 1, "load failed line: %s", kmsg);
	CHECK(sleeps_ms == HYN_RESET_MS + HYN_START_MS, "no retry wait: %d ms", sleeps_ms);
}

static void probe_fail_case(void)
{
	char want[96];

	reset();
	regs[T_ID] = 0xff;
	snprintf(want, sizeof(want), "E hyn_ts: no chip id at register 0x%02x: 0xff\n", T_ID);
	fail_load("chip id 0xff", -ENODEV, want);
	reset();
	regs[T_ID] = 0x00;
	snprintf(want, sizeof(want), "E hyn_ts: no chip id at register 0x%02x: 0x00\n", T_ID);
	fail_load("chip id 0x00", -ENODEV, want);
	reset();
	fail_read_reg = T_FW + 1;
	snprintf(want, sizeof(want), "E hyn_ts: no answer at 1-0015 register 0x%02x: -5\n", T_FW);
	fail_load("firmware version read fails", -EIO, want);
	reset();
	fail_read_reg = T_PROJECT + 1;
	fail_load("project id read fails", -EIO, "E hyn_ts: no answer at 1-0015 register 0xa8: -5\n");

	reset();
	fail_alloc = 1;
	fail_load("no memory", -ENOMEM, "E hyn_ts: no memory\n");
	reset();
	fail_bus = 1;
	fail_load("no bus", -ENODEV, "E hyn_ts: no i2c bus 1\n");
	reset();
	fail_client = 1;
	fail_load("no i2c device", -ENODEV, "E hyn_ts: no i2c device 1-0015\n");
	reset();
	fail_reset_pin = 1;
	fail_load("reset pin", -EBUSY, "E hyn_ts: reset pin 17: -16\n");
	reset();
	fail_irq_pin = 1;
	fail_load("interrupt pin", -EBUSY, "E hyn_ts: interrupt pin 16: -16\n");
	reset();
	fail_supply = 1;
	fail_load("no supply", -ENODEV, "E hyn_ts: no supply aldo2: -19\n");
	reset();
	fail_voltage = 1;
	fail_load("supply voltage", -EINVAL, "E hyn_ts: supply aldo2 voltage failed -22\n");
	reset();
	voltages = 0;
	CHECK(hyn_init() == 0 && !volts_max, "a supply with no voltages is not set");
	hyn_exit();
	released("no voltages");
	reset();
	fail_enable = 1;
	fail_load("supply on", -EIO, "E hyn_ts: supply aldo2 on failed -5\n");
	CHECK(!reads[T_ID], "supply on failed: no read");
	reset();
	fail_wq = 1;
	fail_load("no workqueue", -ENOMEM, "E hyn_ts: no workqueue\n");
	reset();
	fail_input_alloc = 1;
	fail_load("no input device", -ENOMEM, "E hyn_ts: no memory for the input device\n");
	reset();
	fail_input = 1;
	fail_load("input register", -EINVAL, "E hyn_ts: input register failed -22\n");
	reset();
	fail_irq_map = 1;
	fail_load("no interrupt", -EINVAL, "E hyn_ts: no interrupt for pin 16: -22\n");
	reset();
	fail_irq = 1;
	fail_load("interrupt request", -EBUSY, "E hyn_ts: interrupt 100: -16\n");
	reset();
	fail_fb = 1;
	fail_load("fb notifier", -EINVAL, "E hyn_ts: fb notifier failed -22\n");
}

static void param_case(void)
{
	reset();
	cst_max_touch_number = 0;
	fail_load("0 contacts", -EINVAL, "E hyn_ts: cst_max_touch_number 0, want 1 or 2\n");
	reset();
	cst_max_touch_number = 3;
	fail_load("3 contacts", -EINVAL, "E hyn_ts: cst_max_touch_number 3, want 1 or 2\n");
	reset();
	cst_x_coords_max = 0;
	fail_load("no width", -EINVAL, "want max above min\n");
	reset();
	cst_y_coords_min = T_H;
	fail_load("no height", -EINVAL, "want max above min\n");
	reset();
	cst_x_coords_flip = 1;
	fail_load("x flip", -EINVAL, "E hyn_ts: flip 1 0, exchange 0, power_en_gpio -1: not supported\n");
	reset();
	cst_x_y_coords_exchange = 1;
	fail_load("exchange", -EINVAL, "E hyn_ts: flip 0 0, exchange 1, power_en_gpio -1: not supported\n");
	reset();
	cst_power_en_gpio = 20;
	fail_load("power pin", -EINVAL, "E hyn_ts: flip 0 0, exchange 0, power_en_gpio 20: not supported\n");
	CHECK(!reads[T_ID] && !sleeps_ms, "a refused parameter touches nothing");
	reset();
	cst_i2c_addr = -1;
	fail_load("no address", -ENODEV, "E hyn_ts: no i2c device 1-ffffffff\n");

	reset();
	cst_x_coords_min = 10;
	cst_x_coords_max = 250;
	CHECK(hyn_init() == 0 && input_reg->absmin[ABS_MT_POSITION_X] == 10 && input_reg->absmax[ABS_MT_POSITION_X] == 249,
	      "absinfo from the minimum: %d..%d", input_reg->absmin[ABS_MT_POSITION_X], input_reg->absmax[ABS_MT_POSITION_X]);
	put(0, 0, 3, 5, 0, 0, 0);
	CHECK(strstr(irq_frame(1), "A35=10 "), "a position below the minimum is clamped: %s", events);
	cst_reset_gpio = 30;
	blank(FB_BLANK_POWERDOWN);
	CHECK(reset_level == 0, "a parameter written after the load is not read: reset still on its pin");
	hyn_exit();
	released("minimum");
}

int main(void)
{
	load_case();
	unload_case();
	frame_case();
	blank_case();
	hold_blank_case();
	firmware_case();
	probe_fail_case();
	param_case();
	printf(T_NAME ": %d checks, %d failed\n", checks, failed);
	return failed ? 1 : 0;
}
