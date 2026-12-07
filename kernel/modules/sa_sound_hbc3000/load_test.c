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
typedef uint32_t u32;
typedef long long s64;
typedef s64 ktime_t;

#define __init
#define __exit
#define __iomem
#define KERN_ERR "E "
#define KERN_INFO "I "
#define GFP_KERNEL 0
#define THIS_MODULE NULL
#define NSEC_PER_MSEC 1000000LL
#define BIT(n) (1u << (n))
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define module_param(n, t, p) struct st_none
#define module_param_cb(n, o, a, p) struct st_none
#define EXPORT_SYMBOL_GPL(s) struct st_none
#define module_init(f) struct st_none
#define module_exit(f) struct st_none
#define MODULE_DESCRIPTION(s) struct st_none
#define MODULE_AUTHOR(s) struct st_none
#define MODULE_LICENSE(s) struct st_none

struct kernel_param_ops {
	int none;
};

struct device {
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
	int (*poweroff)(struct device *dev);
};

struct device_driver {
	const char *name;
	void *owner;
	const struct dev_pm_ops *pm;
};

struct platform_driver {
	int (*probe)(struct platform_device *pdev);
	int (*remove)(struct platform_device *pdev);
	struct device_driver driver;
};

struct firmware {
	size_t size;
	const u8 *data;
};

struct mutex {
	int held;
};

static char kmsg[1 << 16];
static size_t kmsg_n;
static char events[1 << 14];
static size_t events_n;
static int checks, failed;

#define CHECK(c, ...)                                                                                            \
	do {                                                                                                     \
		checks++;                                                                                        \
		if (!(c)) {                                                                                      \
			failed++;                                                                                \
			printf("load_test: FAIL %s:%d: ", __FILE__, __LINE__);                                  \
			printf(__VA_ARGS__);                                                                     \
			printf("\n");                                                                            \
		}                                                                                                \
	} while (0)

static int printk(const char *fmt, ...)
{
	va_list ap;
	int n;

	va_start(ap, fmt);
	n = vsnprintf(kmsg + kmsg_n, sizeof(kmsg) - kmsg_n, fmt, ap);
	va_end(ap);
	if (n > 0 && kmsg_n + n < sizeof(kmsg))
		kmsg_n += n;
	return n;
}

#define dev_err(d, fmt, ...) printk(KERN_ERR fmt, ##__VA_ARGS__)
#define dev_warn(d, fmt, ...) printk(KERN_INFO fmt, ##__VA_ARGS__)

static void event(const char *fmt, ...)
{
	va_list ap;
	int n;

	va_start(ap, fmt);
	n = vsnprintf(events + events_n, sizeof(events) - events_n, fmt, ap);
	va_end(ap);
	if (n > 0 && events_n + n + 1 < sizeof(events)) {
		events_n += n;
		events[events_n++] = '\n';
		events[events_n] = 0;
	}
}

static s64 mono_ns, boot_ns;

static void advance(s64 ns)
{
	mono_ns += ns;
	boot_ns += ns;
}

static ktime_t ktime_get(void)
{
	return mono_ns;
}

static ktime_t ktime_get_boottime(void)
{
	return boot_ns;
}

static ktime_t ktime_sub(ktime_t a, ktime_t b)
{
	return a - b;
}

static s64 ktime_to_ns(ktime_t t)
{
	return t;
}

static s64 ktime_ms_delta(ktime_t later, ktime_t earlier)
{
	return (later - earlier) / 1000000;
}

static s64 div_s64(s64 dividend, int divisor)
{
	return dividend / divisor;
}

static void udelay(unsigned long us)
{
	advance((s64)us * 1000);
}

static int msleeps;

static void msleep(unsigned int ms)
{
	msleeps++;
	event("msleep %u", ms);
	advance((s64)ms * 1000000);
}

static int rt_caller;

static unsigned int cpufreq_quick_get(unsigned int cpu)
{
	return 1104000;
}

static int task;
#define current (&task)
#define rt_task(p) ((void)(p), rt_caller)

static void usleep_range(unsigned long min, unsigned long max);
static void writel(u32 v, void *addr);
static u32 readl(void *addr);

static void mutex_init(struct mutex *m)
{
	m->held = 0;
}

static int mutex_bad;

static void mutex_lock(struct mutex *m)
{
	if (m->held)
		mutex_bad++;
	m->held = 1;
}

static void mutex_unlock(struct mutex *m)
{
	if (!m->held)
		mutex_bad++;
	m->held = 0;
}

static int gpio_fail = -1;
static int requested[256];

static void pin(int n, int v);
static int pin_get(int n);

static int gpio_request(unsigned int gpio, const char *label)
{
	if ((int)gpio == gpio_fail)
		return -EBUSY;
	requested[gpio] = 1;
	return 0;
}

static void gpio_free(unsigned int gpio)
{
	requested[gpio] = 0;
	event("free %u", gpio);
}

static int gpio_direction_input(unsigned int gpio)
{
	return 0;
}

static int gpio_direction_output(unsigned int gpio, int v)
{
	pin(gpio, v);
	return 0;
}

static void gpio_set_value(unsigned int gpio, int v)
{
	pin(gpio, v);
}

static int gpio_get_value(unsigned int gpio)
{
	return pin_get(gpio);
}

static void *devm_kzalloc(struct device *dev, size_t size, int gfp)
{
	return calloc(1, size);
}

static void *devm_kmemdup(struct device *dev, const void *p, size_t n, int gfp)
{
	void *d = malloc(n);

	if (d)
		memcpy(d, p, n);
	return d;
}

static u8 regs[0x100];
static unsigned long ioremap_phys;

static void *devm_ioremap(struct device *dev, unsigned long phys, unsigned long size)
{
	ioremap_phys = phys;
	return regs;
}

static u8 fw_data[20 * 256];
static struct firmware fw_file = { sizeof(fw_data), fw_data };

static int request_firmware(const struct firmware **fw, const char *name, struct device *dev)
{
	*fw = &fw_file;
	return 0;
}

static void release_firmware(const struct firmware *fw)
{
}

static void platform_set_drvdata(struct platform_device *pdev, void *d)
{
	pdev->dev.driver_data = d;
}

static void *platform_get_drvdata(struct platform_device *pdev)
{
	return pdev->dev.driver_data;
}

static struct platform_device *registered;
static struct platform_driver *bound;

static int platform_device_register(struct platform_device *pdev)
{
	registered = pdev;
	return 0;
}

static void platform_device_unregister(struct platform_device *pdev)
{
	if (pdev->dev.release)
		pdev->dev.release(&pdev->dev);
	registered = NULL;
}

static int platform_driver_register(struct platform_driver *drv)
{
	bound = drv;
	if (registered)
		drv->probe(registered);
	return 0;
}

static void platform_driver_unregister(struct platform_driver *drv)
{
	if (registered && bound == drv)
		drv->remove(registered);
	bound = NULL;
}

#include "sa_sound_hbc3000.c"

const struct kernel_param_ops param_gpio_ops;

enum { TLR, RTI, SELDR, CAPDR, SHDR, EX1DR, PAUSEDR, EX2DR, UPDR, SELIR, CAPIR, SHIR, EX1IR, PAUSEIR, EX2IR, UPIR };

static const u8 next_state[16][2] = {
	[TLR] = { RTI, TLR },	    [RTI] = { RTI, SELDR },	  [SELDR] = { CAPDR, SELIR },
	[CAPDR] = { SHDR, EX1DR },   [SHDR] = { SHDR, EX1DR },	  [EX1DR] = { PAUSEDR, UPDR },
	[PAUSEDR] = { PAUSEDR, EX2DR }, [EX2DR] = { SHDR, UPDR },	  [UPDR] = { RTI, SELDR },
	[SELIR] = { CAPIR, TLR },    [CAPIR] = { SHIR, EX1IR },	  [SHIR] = { SHIR, EX1IR },
	[EX1IR] = { PAUSEIR, UPIR }, [PAUSEIR] = { PAUSEIR, EX2IR }, [EX2IR] = { SHIR, UPIR },
	[UPIR] = { RTI, SELDR },
};

enum { P_TMS = 28, P_TDO = 29, P_TDI = 30, P_TCK = 31, P_POWER = 14 };

static int level[256];
static int powered, loaded, running, state, tdo;
static int flip_once, flip_all;
static s64 off_at = -1000000000000LL, survive_ns = 200000000;
static u32 dr, ir, ir_shift;
static u8 bits[sizeof(fw_data) * 8 + 64];
static size_t nbits;
static int sessions, idcodes;
static u16 spi_word, last_misc;
static int spi_n, spi_unlocked;
static int writes, order_bad, mask_bad, pending;
static s64 edge_ns;
static int slow_page = -1;
static s64 slow_ns;
static int sleeps, sleep_tck_high, sleep_range_bad, burst_bad, sleep_after_slow, in_write, other_sleeps;
static s64 mark_ns;
static int mark_fresh;
static size_t mark_bits;

static bool bits_match(void)
{
	size_t i;

	if (nbits < sizeof(fw_data) * 8)
		return false;
	for (i = 0; i < sizeof(fw_data) * 8; i++)
		if (bits[i] != ((fw_data[i / 8] >> (7 - i % 8)) & 1))
			return false;
	return true;
}

static void execute(u32 inst)
{
	if (inst == JTAG_ERASE_SRAM) {
		loaded = 0;
		nbits = 0;
	} else if (inst == JTAG_WRITE_SRAM) {
		sessions++;
		nbits = 0;
		mark_fresh = 1;
		mark_bits = 0;
		in_write = 1;
	} else if (inst == JTAG_CONFIG_DISABLE) {
		in_write = 0;
		if (bits_match()) {
			loaded = 1;
			running = 1;
		}
	}
}

static void spi_rise(void)
{
	if (level[P_TMS])
		return;
	spi_word = spi_word << 1 | level[P_TDI];
	spi_n++;
}

static void spi_cs(int v)
{
	if (!v) {
		spi_word = 0;
		spi_n = 0;
		return;
	}
	if (spi_n != 12)
		return;
	if (!g_hbc3000 || !g_hbc3000->spi_mutex.held)
		spi_unlocked++;
	if ((spi_word & 0xc00) == REG_MISC)
		last_misc = spi_word & 0xfff;
}

static void tap_rise(void)
{
	int tms = level[P_TMS];

	if (!powered)
		return;
	if (running) {
		spi_rise();
		return;
	}
	if (state == CAPDR && ir == JTAG_STATUS)
		dr = bits_match() ? 0x0001f0e0 : 0x000150a1;
	else if (state == CAPDR)
		dr = ir == JTAG_IDCODE ? (idcodes++, IDCODE_GW1N_1) : 0;
	else if (state == SHDR) {
		if (ir == JTAG_WRITE_SRAM && nbits < sizeof(bits)) {
			bits[nbits] = level[P_TDI] ^ (nbits == 100 && (flip_once || flip_all));
			if (nbits++ == 100)
				flip_once = 0;
		}
		dr = dr >> 1 | (u32)level[P_TDI] << 31;
	} else if (state == SHIR)
		ir_shift = ir_shift >> 1 | (u32)level[P_TDI] << 7;
	else if (state == UPIR) {
		ir = ir_shift & 0xff;
		execute(ir);
	}
	state = next_state[state][tms];
}

static void tap_fall(void)
{
	if (powered && !running && state == SHDR)
		tdo = dr & 1;
}

static void power(int v)
{
	event("power %d", v);
	if (!v) {
		powered = 0;
		off_at = boot_ns;
		return;
	}
	if (boot_ns - off_at >= survive_ns) {
		loaded = 0;
		running = 0;
	}
	powered = 1;
	state = TLR;
}

static void pin(int n, int v)
{
	int old = level[n];

	v = !!v;
	level[n] = v;
	if (n == P_POWER && old != v)
		power(v);
	else if (n == P_TCK && !old && v)
		tap_rise();
	else if (n == P_TCK && old && !v)
		tap_fall();
	else if (n == P_TMS && old != v && powered && running)
		spi_cs(v);
}

static int pin_get(int n)
{
	if (n != P_TDO)
		return level[n];
	if (!powered || running)
		return 1;
	return tdo;
}

static void writel(u32 v, void *addr)
{
	size_t off = (u8 *)addr - regs;
	int i;

	writes++;
	if (pending)
		order_bad++;
	pending = 1;
	if ((v != BIT(P_TCK) && v != BIT(P_TDI)) || (off != PXPAT0S && off != PXPAT0C))
		mask_bad++;
	for (i = 0; i < 32; i++)
		if (v & BIT(i))
			pin(i, off == PXPAT0S);
}

static u32 readl(void *addr)
{
	size_t off = (u8 *)addr - regs;
	u32 v = 0;
	int i;

	if (off == PXPIN)
		pending = 0;
	if (mark_fresh) {
		mark_ns = mono_ns;
		mark_fresh = 0;
	}
	advance((int)(nbits / 2048) == slow_page ? slow_ns : edge_ns);
	for (i = 0; i < 32; i++)
		v |= (u32)level[i] << i;
	return v;
}

static void usleep_range(unsigned long min, unsigned long max)
{
	size_t pages = (nbits - mark_bits) / 2048;
	bool slow = slow_page >= 0 && mark_bits < (size_t)(slow_page + 1) * 2048 && nbits > (size_t)slow_page * 2048;

	if (!in_write) {
		other_sleeps++;
		event("usleep %lu %lu", min, max);
		advance((s64)min * 1000);
		return;
	}
	sleeps++;
	if (min != 5000 || max != 5500)
		sleep_range_bad++;
	if (level[P_TCK])
		sleep_tck_high++;
	if (!slow && pages >= 2 && mono_ns - mark_ns > HBC3000_BURST_NS)
		burst_bad++;
	if (slow_page >= 0 && nbits == (size_t)(slow_page + 1) * 2048)
		sleep_after_slow++;
	advance((s64)min * 1000);
	mark_fresh = 1;
	mark_bits = nbits;
}

static int lines(const char *s)
{
	int n = 0;
	const char *p = kmsg;

	while ((p = strstr(p, s))) {
		n++;
		p += strlen(s);
	}
	return n;
}

static void make_fw(void)
{
	u32 x = 0x2545f491;
	size_t i, n = sizeof(fw_data);

	for (i = 0; i < n; i++) {
		x ^= x << 13;
		x ^= x >> 17;
		x ^= x << 5;
		fw_data[i] = x;
		if (fw_data[i] == 0x0a)
			fw_data[i] = 0x0b;
	}
	memset(fw_data + n - 16, 0xff, 16);
	memcpy(fw_data + n - 16, "\x0a\x00\x00\x00\x00\x00\x23\xc0", 8);
}

static void reset(void)
{
	kmsg_n = 0;
	kmsg[0] = 0;
	events_n = 0;
	events[0] = 0;
	memset(level, 0, sizeof(level));
	memset(requested, 0, sizeof(requested));
	powered = loaded = running = 0;
	state = TLR;
	off_at = boot_ns - 1000000000000LL;
	sessions = idcodes = 0;
	writes = order_bad = mask_bad = pending = 0;
	sleeps = sleep_tck_high = sleep_range_bad = burst_bad = sleep_after_slow = 0;
	msleeps = 0;
	in_write = other_sleeps = 0;
	spi_unlocked = 0;
	mutex_bad = 0;
	edge_ns = 0;
	slow_page = -1;
	rt_caller = 0;
	gpio_fail = -1;
	flip_once = flip_all = 0;
	g_hbc3000 = NULL;
	hbc3000_enabled = false;
	hbc3000_jtag_tck_gpio = P_TCK;
	hbc3000_jtag_tms_gpio = P_TMS;
	hbc3000_jtag_tdo_gpio = P_TDO;
	hbc3000_jtag_tdi_gpio = P_TDI;
	hbc3000_power_gpio = P_POWER;
	hbc3000_xtal_delay_power_down = 1;
	hbc3000_share_spi_cs1 = -1;
	hbc3000_jtag_tdo_as_reset = 1;
	hbc3000_jtag_tdo_as_share_spi_select = 0;
	hbc3000_share_spi = 0;
	hbc3000_jtag_select = -1;
	hbc3000_jtag_io_as_spi_io = 1;
}

static int held_pins(void)
{
	int i, n = 0;

	for (i = 0; i < 256; i++)
		n += requested[i];
	return n;
}

static void init_and_exit(void)
{
	reset();
	CHECK(hbc3000_driver_init() == 0, "init");
	CHECK(g_hbc3000 != NULL, "the probe binds the device");
	CHECK(sessions == 1, "the probe loads once: %d", sessions);
	CHECK(bits_match(), "the bitstream on TDI is the file, MSB first, %zu bits", nbits);
	CHECK(lines("hbc3000: load try 0, cpu0 1104000 kHz\n") == 1 && lines("hbc3000: load try 1, ") == 0,
	      "one try, the clock in the load line: %s", kmsg);
	CHECK(strstr(events, "power 1\nusleep 50000 50500\n") != NULL,
	      "the power on settles in usleep_range(50000, 50500): %s", events);
	CHECK(strstr(events, "usleep 1000 1200\n") != NULL, "the start pulse is usleep_range(1000, 1200): %s", events);
	CHECK(lines("waiting") == 0, "no off wait at the first probe");
	CHECK(level[P_POWER] && hbc3000_enabled, "the probe keeps the FPGA on");
	CHECK(ioremap_phys == HBC3000_GPIO_BASE, "port A mapped: %#lx", ioremap_phys);
	CHECK(writes > 0 && order_bad == 0 && mask_bad == 0, "edges through PXPAT0S and PXPAT0C, each read back: %d writes, %d unordered, %d bad",
	      writes, order_bad, mask_bad);
	CHECK(mutex_bad == 0 && spi_unlocked == 0, "every SPI word inside spi_mutex: %d, %d", mutex_bad, spi_unlocked);
	events_n = 0;
	events[0] = 0;
	hbc3000_driver_exit();
	CHECK(held_pins() == 0, "exit frees every pin");
	CHECK(strstr(events, "msleep 1000\nfree ") != NULL, "remove holds the power low 1000 ms before the first free: %s", events);
}

static void no_reload(void)
{
	int before;

	reset();
	CHECK(hbc3000_probe(&sa_sound_hbc3000_dev) == 0, "probe");
	hbc3000_disable();
	advance(2000000000LL);
	CHECK(hbc3000_enable() >= 0, "enable from off");
	CHECK(sessions == 2 && running && hbc3000_enabled, "a load from off: %d sessions", sessions);
	before = idcodes;
	CHECK(hbc3000_enable() >= 0, "enable while on");
	CHECK(idcodes == before && sessions == 2, "no JTAG load into a running part: %d idcodes, %d sessions", idcodes - before, sessions);
	CHECK(hbc3000_enabled && running, "still on");
	CHECK(last_misc == (REG_MISC | hbc3000_misc_cfg) && (last_misc & MISC_LOADED), "the misc word %#x is misc_cfg %#x",
	      last_misc, REG_MISC | hbc3000_misc_cfg);
	CHECK(mutex_bad == 0 && spi_unlocked == 0, "SPI words inside spi_mutex");
	hbc3000_remove(&sa_sound_hbc3000_dev);
}

static void nostart(void)
{
	int before;

	reset();
	CHECK(hbc3000_probe(&sa_sound_hbc3000_dev) == 0, "probe");
	hbc3000_disable();
	advance(2000000000LL);
	flip_once = 1;
	CHECK(hbc3000_enable() >= 0, "enable with one bit flipped in the first write");
	CHECK(lines("hbc3000: load try 0: status 150a1\n") == 1, "the flipped load fails on its status: %s", kmsg);
	CHECK(lines("hbc3000: load try 1, ") == 1 && sessions == 3 && running && hbc3000_enabled,
	      "a load that does not start is not taken, try 1 loads: %d sessions: %s", sessions, kmsg);
	hbc3000_remove(&sa_sound_hbc3000_dev);

	reset();
	CHECK(hbc3000_probe(&sa_sound_hbc3000_dev) == 0, "probe");
	hbc3000_disable();
	advance(2000000000LL);
	flip_all = 1;
	CHECK(hbc3000_enable() < 0, "enable with every write flipped");
	CHECK(lines("hbc3000: load failed\n") == 1 && !hbc3000_enabled && !running && !level[P_POWER],
	      "three loads that do not start: load failed, off, not on: %s", kmsg);
	flip_all = 0;
	before = sessions;
	CHECK(hbc3000_enable() >= 0, "the next enable");
	CHECK(sessions == before + 1 && running && hbc3000_enabled, "the next enable loads again, no skip: %d sessions",
	      sessions - before);
	hbc3000_remove(&sa_sound_hbc3000_dev);
}

static void survive_model(void)
{
	reset();
	CHECK(hbc3000_probe(&sa_sound_hbc3000_dev) == 0, "probe");
	advance(2000000000LL);
	CHECK(hbc3000_enable() >= 0 && running, "loaded");
	hbc3000_power_enable(g_hbc3000, false);
	advance(30000000);
	hbc3000_power_enable(g_hbc3000, true);
	CHECK(hbc3000_jtag_program_ram(g_hbc3000) == -1, "a part off 30 ms keeps its configuration, the ID reads all ones");
	CHECK(lines("hbc3000: idcode 0xffffffff\n") == 1, "the all ones ID line: %s", kmsg);
	hbc3000_remove(&sa_sound_hbc3000_dev);
}

static void off_wait(void)
{
	reset();
	CHECK(hbc3000_probe(&sa_sound_hbc3000_dev) == 0, "probe");
	hbc3000_disable();
	advance(300000000);
	CHECK(hbc3000_enable() >= 0, "enable 300 ms after a power off");
	CHECK(strstr(events, "msleep 700\npower 1\nusleep 50000 50500\n") != NULL,
	      "waits the 700 ms left of 1000, then powers on: %s", events);
	CHECK(lines("hbc3000: off 300 ms, waiting 700 ms\n") == 1, "the wait line: %s", kmsg);
	CHECK(sessions == 2 && lines("hbc3000: load try 1, ") == 0, "loads on try 0");
	hbc3000_suspend(&sa_sound_hbc3000_dev.dev);
	boot_ns += 3600000000000LL;
	CHECK(hbc3000_enable() >= 0, "enable after an hour asleep");
	CHECK(lines("waiting") == 1, "the boot clock counts the sleep, no second wait: %s", kmsg);
	CHECK(sessions == 3 && lines("hbc3000: load try 1, ") == 0, "loads on try 0 after the sleep");
	hbc3000_remove(&sa_sound_hbc3000_dev);
}

static void rmmod_on(void)
{
	reset();
	CHECK(hbc3000_probe(&sa_sound_hbc3000_dev) == 0, "probe");
	advance(2000000000LL);
	CHECK(hbc3000_enable() >= 0 && running, "on");
	hbc3000_remove(&sa_sound_hbc3000_dev);
	CHECK(held_pins() == 0 && !level[P_POWER], "remove: pins freed, FPGA off");
	advance(30000000);
	kmsg_n = 0;
	kmsg[0] = 0;
	CHECK(hbc3000_probe(&sa_sound_hbc3000_dev) == 0, "probe 30 ms after the rmmod");
	CHECK(lines("hbc3000: load try 0, ") == 1 && lines("hbc3000: load try 1, ") == 0, "loads on try 0: %s", kmsg);
	hbc3000_remove(&sa_sound_hbc3000_dev);
}

static void bursts(void)
{
	reset();
	CHECK(hbc3000_probe(&sa_sound_hbc3000_dev) == 0, "probe");
	hbc3000_disable();
	advance(2000000000LL);
	rt_caller = 1;
	edge_ns = 500;
	slow_page = 3;
	slow_ns = 2500;
	CHECK(hbc3000_enable() >= 0, "enable from an RT caller");
	CHECK(bits_match() && running, "the write completes, a page over 8 ms included");
	CHECK(sleeps > 0, "sleeps between bursts: %d", sleeps);
	CHECK(burst_bad == 0, "bursts of two or more regular pages stay within 8 ms");
	CHECK(sleep_tck_high == 0, "TCK parked low at every sleep");
	CHECK(sleep_range_bad == 0, "usleep_range(5000, 5500)");
	CHECK(sleep_after_slow == 1, "the page over 8 ms ends its burst");
	CHECK(order_bad == 0 && mask_bad == 0, "edges ordered");
	hbc3000_remove(&sa_sound_hbc3000_dev);

	reset();
	CHECK(hbc3000_probe(&sa_sound_hbc3000_dev) == 0, "probe");
	hbc3000_disable();
	advance(2000000000LL);
	edge_ns = 500;
	CHECK(hbc3000_enable() >= 0 && running, "enable from a CFS caller");
	CHECK(sleeps == 0, "no sleeps for a CFS caller: %d", sleeps);
	hbc3000_remove(&sa_sound_hbc3000_dev);
}

static void port_check(void)
{
	reset();
	hbc3000_jtag_tdi_gpio = 40;
	CHECK(hbc3000_probe(&sa_sound_hbc3000_dev) == -EINVAL, "tck and tdi on two ports fail the probe");
	CHECK(lines("E tck 31 and tdi 40 are not held pins of one port\n") == 1, "the port line: %s", kmsg);
	CHECK(held_pins() == 0 && !g_hbc3000, "every pin freed, no device");

	reset();
	gpio_fail = P_TCK;
	CHECK(hbc3000_probe(&sa_sound_hbc3000_dev) == -EINVAL, "a tck that cannot be held fails the probe");
	CHECK(held_pins() == 0 && !g_hbc3000, "every pin freed, no device");
}

int main(void)
{
	make_fw();
	boot_ns = mono_ns = 5000000000LL;
	init_and_exit();
	no_reload();
	nostart();
	survive_model();
	off_wait();
	rmmod_on();
	bursts();
	port_check();
	printf("load_test: %d checks, %d failed\n", checks, failed);
	return failed ? 1 : 0;
}
