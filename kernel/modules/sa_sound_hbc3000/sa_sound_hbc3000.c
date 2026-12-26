// SPDX-License-Identifier: GPL-2.0
// Changed for funeOS by seilent, 2026
//
// sa_sound_hbc3000 -- the HBC3000 of the HiBy R3 Pro II: a Gowin GW1N FPGA
// between the I2S controller and the CS43198 DACs. It makes the audio clocks
// from its two crystals (22.5792 and 24.576 MHz), is the I2S master, unpacks
// DoP into DSD for the DACs, and drives the analogue switches of the outputs
// on its GPO pins.
//
// A drop-in replacement for the vendor module of the same name, with the same
// parameters (the stock sa_sound_hbc3000.sh passes them) and the same
// functions for the sound card:
//
//   hbc3000_enable()          powers the FPGA and loads its configuration
//   hbc3000_disable()         powers it off
//   hbc3000_start(), _stop()  the run line (TDO, used as reset)
//   hbc3000_set_samplerate()  clocks and mode for a rate: 0 PCM, 2 DoP
//   hbc3000_set_codec_type()  which DAC's clock table to use
//   hbc3000_set_spdif_mode()  the S/PDIF clock table instead
//   hbc3000_set_gpo()         one GPO pin
//   hbc3000_set_power_down()  the crystals and the module power-down bits
//
// It goes in over JTAG into
// the FPGA's SRAM, so it is lost whenever the FPGA loses power; the user code
// it sets tells whether it is already there.
//
// Once configured, the JTAG pins carry a 3-wire SPI: TDI data, TCK clock, TMS
// select, 12-bit words MSB first. Bits 11-10 pick the register:
//
//   0  clock word: bit 9 crystal (1: 24.576 MHz), bits 8-7 clock mode,
//      bits 6-3 bit clock divider, bits 2-0 mode (0 PCM, 1 S/PDIF, 2 DoP)
//   1  GPO group 0, one bit per pin
//   2  GPO group 1
//   3  misc: bit 9 module power-down, bits 8-7 crystal power-downs,
//      bit 6 set after loading, bit 5 clock output off
//
// Loaded after utils.ko, which provides the pin names such as "PA30".

#include <linux/cpufreq.h>
#include <linux/delay.h>
#include <linux/firmware.h>
#include <linux/gpio.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/ktime.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/mutex.h>
#include <linux/platform_device.h>
#include <linux/sched.h>
#include <linux/sched/rt.h>
#include <linux/slab.h>
#include "hbc3000_rates.h"

// Exported by utils.ko.
extern const struct kernel_param_ops param_gpio_ops;

#define HBC3000_FIRMWARE	"hbc3000.fw"

// JTAG IDCODEs of the FPGAs the configuration is made for.
#define IDCODE_GW1N_1		0x0900281b
#define IDCODE_GW1N_4		0x0100381b
#define IDCODE_GW1N_9C		0x1100481b	// bit 12 ignored

// Gowin JTAG instructions.
#define JTAG_IDCODE		0x11
#define JTAG_USERCODE		0x13
#define JTAG_CONFIG_ENABLE	0x15
#define JTAG_ERASE_SRAM		0x05
#define JTAG_CONFIG_DISABLE	0x3a
#define JTAG_REPROGRAM		0x3c
#define JTAG_WRITE_SRAM		0x17
#define JTAG_STATUS		0x41
#define JTAG_NOOP		0x02

// SPI registers, bits 11-10 of a word.
#define REG_GPO0		0x400
#define REG_GPO1		0x800
#define REG_MISC		0xc00

#define MISC_MODULE_PD		BIT(9)
#define MISC_XTAL1_PD		BIT(8)
#define MISC_XTAL2_PD		BIT(7)
#define MISC_LOADED		BIT(6)
#define MISC_CLK_OFF		BIT(5)

#define STATUS_CRC_ERROR	BIT(0)
#define STATUS_DONE_FINAL	BIT(13)
#define STATUS_READY		BIT(15)

#define PROGRAM_TRIES		3

#define HBC3000_OFF_MS		1000
#define HBC3000_BURST_NS	(8 * NSEC_PER_MSEC)

#define HBC3000_GPIO_BASE	0x10010000
#define HBC3000_GPIO_PORT	0x100
#define PXPIN			0x00
#define PXPAT0S			0x44
#define PXPAT0C			0x48

// The DACs the clock tables are made for (hbc3000_set_codec_type()).
enum {
	CODEC_ES9XXX = 0,
	CODEC_PCM1792 = 1,
	CODEC_AK4497 = 2,
	CODEC_CS43198 = 4,
	CODEC_AK4499 = 5,
	CODEC_BD34301 = 6,
	CODEC_AK4191 = 7,
	CODEC_ES9018K2M = 8,
	CODEC_AK4493 = 9,
};

static int hbc3000_jtag_tck_gpio = -1;
static int hbc3000_jtag_tms_gpio = -1;
static int hbc3000_jtag_tdo_gpio = -1;
static int hbc3000_jtag_tdi_gpio = -1;
static int hbc3000_power_gpio = -1;
static int hbc3000_xtal_delay_power_down;
static int hbc3000_share_spi_cs1 = -1;
static int hbc3000_jtag_tdo_as_reset;
static int hbc3000_jtag_tdo_as_share_spi_select;
static int hbc3000_share_spi = -1;
static int hbc3000_jtag_select = -1;
static int hbc3000_jtag_io_as_spi_io = -1;

module_param_cb(hbc3000_jtag_tck_gpio, &param_gpio_ops, &hbc3000_jtag_tck_gpio, 0644);
module_param_cb(hbc3000_jtag_tms_gpio, &param_gpio_ops, &hbc3000_jtag_tms_gpio, 0644);
module_param_cb(hbc3000_jtag_tdo_gpio, &param_gpio_ops, &hbc3000_jtag_tdo_gpio, 0644);
module_param_cb(hbc3000_jtag_tdi_gpio, &param_gpio_ops, &hbc3000_jtag_tdi_gpio, 0644);
module_param_cb(hbc3000_power_gpio, &param_gpio_ops, &hbc3000_power_gpio, 0644);
module_param(hbc3000_xtal_delay_power_down, int, 0644);
module_param(hbc3000_share_spi_cs1, int, 0644);
module_param(hbc3000_jtag_tdo_as_reset, int, 0644);
module_param(hbc3000_jtag_tdo_as_share_spi_select, int, 0644);
module_param(hbc3000_share_spi, int, 0644);
module_param_cb(hbc3000_jtag_select, &param_gpio_ops, &hbc3000_jtag_select, 0644);
module_param(hbc3000_jtag_io_as_spi_io, int, 0644);

struct hbc3000 {
	struct mutex spi_mutex;
	int tdi, tdo, tms, tck;		// JTAG
	int jtag_io_as_spi_io;		// SPI on the JTAG pins
	int share_spi;			// SPI shared with another device
	int tdo_as_share_spi_select;
	int tdo_as_reset;		// TDO is the run line
	int share_spi_select;
	int share_spi_cs1;
	int jtag_select;		// a mux in front of the JTAG pins
	int cs, clk, sdo;		// SPI
	int reset;			// the run line
	int power;			// the FPGA's supply
	int held[12];			// the pins requested
	int nheld;
	void __iomem *port;
	u32 tck_bit, tdi_bit;
	ktime_t off_at;
	bool off_known;
	s64 page_ns;
	unsigned int page_khz;

	const u8 *fw;			// the configuration, a multiple of 256 bytes
	size_t fw_size;
	u32 usercode;			// set by the configuration; 0: unknown
};

static struct hbc3000 *g_hbc3000;
static u16 hbc3000_misc_cfg;
static u16 hbc3000_gpo_val[2];
static bool hbc3000_spdif_enabled;
static bool hbc3000_enabled;
static int hbc3000_load_try;
static int codec_dsd_mode;

static u8 codec_type = 3;
static u8 hbc3000_osc_type = 1;		// 1: 22.5792 and 24.576 MHz crystals
static u32 hbc3000_id_code = IDCODE_GW1N_1;
static int current_samplerate = 44100;

// The JTAG lines.
static int TMS, TCK, TDI, TDO;

// The FPGA pins of the two GPO groups, for the two parts.
static const u8 hbc3000_gpo1_pins_gw1n_9c[] = { 0x29 };
static const u8 hbc3000_gpo0_pins_gw1n_9c[] = { 0x0d, 0x0e, 0x0f, 0x10, 0x11, 0x12, 0x13, 0x1b, 0x27, 0x28 };
static const u8 hbc3000_gpo1_pins_gw1n_1[] = { 0x1b, 0x1c, 0x1d, 0x1e, 0x20, 0x21, 0x22, 0x23 };
static const u8 hbc3000_gpo0_pins_gw1n_1[] = { 0x0d, 0x0e, 0x0f, 0x10, 0x11, 0x12, 0x14 };

// ---- JTAG, bit-banged ----

static void jtag_tms(int tms)
{
	gpio_set_value(TCK, 0);
	gpio_set_value(TMS, tms);
	gpio_set_value(TCK, 1);
}

static void idle_to_shift_dr(void)
{
	jtag_tms(1);
	jtag_tms(0);
	jtag_tms(0);
}

static void run_test(int clocks)
{
	int i;

	for (i = 0; i < clocks; i++) {
		gpio_set_value(TCK, 0);
		gpio_set_value(TCK, 1);
	}
}

static void exit1_to_idle(void)
{
	jtag_tms(1);
	jtag_tms(0);
	run_test(1);
}

// Test-Logic-Reset, then Run-Test/Idle.
static void jtag_reset(void)
{
	int i;

	gpio_set_value(TMS, 1);
	for (i = 0; i < 8; i++) {
		gpio_set_value(TCK, 0);
		gpio_set_value(TCK, 1);
	}
	jtag_tms(0);
}

// An 8-bit instruction, LSB first, from Run-Test/Idle back to it.
static void jtag_write_inst(u8 inst)
{
	int i;

	jtag_tms(1);
	jtag_tms(1);
	jtag_tms(0);
	jtag_tms(0);
	udelay(300);
	gpio_set_value(TMS, 0);
	for (i = 0; i < 8; i++) {
		gpio_set_value(TCK, 0);
		if (i == 7)
			gpio_set_value(TMS, 1);
		gpio_set_value(TDI, (inst >> i) & 1);
		gpio_set_value(TCK, 1);
	}
	udelay(500);
	exit1_to_idle();
	udelay(300);
	run_test(7);
}

// A 32-bit register after an instruction, LSB first.
static u32 jtag_read_code(u8 inst)
{
	u32 code = 0;
	int i;

	jtag_write_inst(inst);
	idle_to_shift_dr();
	for (i = 0; i < 32; i++) {
		gpio_set_value(TCK, 0);
		if (i == 31)
			gpio_set_value(TMS, 1);
		gpio_set_value(TCK, 1);
		if (gpio_get_value(TDO))
			code |= 1u << i;
	}
	exit1_to_idle();
	return code;
}

static bool hbc3000_id_known(u32 id)
{
	return id == IDCODE_GW1N_1 || id == IDCODE_GW1N_4 || (id & ~0x1000) == IDCODE_GW1N_9C;
}

static void hbc3000_set_id_code(u32 id)
{
	if (hbc3000_id_known(id))
		hbc3000_id_code = id;
}

static inline void hbc3000_edge(struct hbc3000 *h, u32 bit, int on)
{
	writel(bit, h->port + (on ? PXPAT0S : PXPAT0C));
	readl(h->port + PXPIN);
}

static s64 hbc3000_page_end(struct hbc3000 *h, bool rt, ktime_t *burst, ktime_t *page, s64 next)
{
	ktime_t now = ktime_get();
	s64 last = ktime_to_ns(ktime_sub(now, *page));

	*page = now;
	if (!rt || ktime_to_ns(ktime_sub(now, *burst)) + (next > last ? next : last) <= HBC3000_BURST_NS)
		return last;
	hbc3000_edge(h, h->tck_bit, 0);
	usleep_range(5000, 5500);
	*burst = *page = ktime_get();
	return last;
}

// Loads the configuration into the FPGA's SRAM, unless its user code shows it
// is there already. 0 when the FPGA is configured.
static int hbc3000_jtag_program_ram(struct hbc3000 *h)
{
	static const u8 prologue[] = {
		JTAG_REPROGRAM, JTAG_REPROGRAM, JTAG_CONFIG_ENABLE, JTAG_ERASE_SRAM,
		JTAG_ERASE_SRAM, JTAG_CONFIG_DISABLE, JTAG_CONFIG_ENABLE, JTAG_WRITE_SRAM,
	};
	bool rt = rt_task(current);
	ktime_t burst, page;
	unsigned int khz;
	u32 id, code;
	int last, bit;
	s64 inst, next;
	size_t i;
	u8 b;

	burst = page = ktime_get();
	jtag_reset();
	id = jtag_read_code(JTAG_IDCODE);
	printk("hbc3000: idcode %#x\n", id);
	if (!hbc3000_id_known(id)) {
		printk("hbc3000: idcode not known\n");
		return -1;
	}
	hbc3000_set_id_code(id);
	hbc3000_page_end(h, rt, &burst, &page, 0);

	code = jtag_read_code(JTAG_USERCODE);
	if (h->usercode && code == h->usercode) {
		printk("hbc3000: user code %x, already loaded\n", code);
		return 0;
	}
	printk("hbc3000: user code %x before the load\n", code);
	hbc3000_page_end(h, rt, &burst, &page, 0);

	jtag_reset();
	for (i = 0; i < ARRAY_SIZE(prologue); i++) {
		jtag_write_inst(prologue[i]);
		inst = hbc3000_page_end(h, rt, &burst, &page, 0);
	}
	idle_to_shift_dr();
	udelay(500);
	khz = cpufreq_quick_get(0);
	next = khz && h->page_khz > khz ? div_s64(h->page_ns * h->page_khz, khz) : h->page_ns;
	hbc3000_page_end(h, rt, &burst, &page, next);

	gpio_set_value(TMS, 0);
	last = -1;
	for (i = 0; i < h->fw_size; i++) {
		if (!(i % 256)) {
			if (i) {
				khz = cpufreq_quick_get(0);
				h->page_ns = hbc3000_page_end(h, rt, &burst, &page, 0);
				h->page_khz = khz;
			}
			last = -1;
		}
		b = h->fw[i];
		for (bit = 0; bit < 8; bit++) {
			hbc3000_edge(h, h->tck_bit, 0);
			if ((b & 0x80) != last) {
				last = b & 0x80;
				hbc3000_edge(h, h->tdi_bit, last);
			}
			hbc3000_edge(h, h->tck_bit, 1);
			b <<= 1;
		}
	}
	hbc3000_page_end(h, rt, &burst, &page, inst);
	udelay(500);
	jtag_tms(1);
	jtag_tms(1);
	jtag_tms(0);
	hbc3000_page_end(h, rt, &burst, &page, inst);
	if (id == IDCODE_GW1N_1) {
		code = jtag_read_code(JTAG_STATUS);
		if ((code & STATUS_CRC_ERROR) || !(code & STATUS_DONE_FINAL) || !(code & STATUS_READY)) {
			printk(KERN_ERR "hbc3000: load try %d: status %x\n", hbc3000_load_try, code);
			return -1;
		}
		hbc3000_page_end(h, rt, &burst, &page, inst);
	}
	jtag_write_inst(JTAG_CONFIG_DISABLE);
	hbc3000_page_end(h, rt, &burst, &page, inst);
	jtag_write_inst(JTAG_NOOP);
	hbc3000_page_end(h, rt, &burst, &page, inst);
	jtag_reset();

	if (id == IDCODE_GW1N_1) {
		code = jtag_read_code(JTAG_IDCODE);
		hbc3000_page_end(h, rt, &burst, &page, inst);
		if (code != IDCODE_GW1N_1)
			return 0;
		printk(KERN_ERR "hbc3000: load try %d: idcode %#x after the load\n", hbc3000_load_try, code);
		return -1;
	}
	code = jtag_read_code(JTAG_USERCODE);
	hbc3000_page_end(h, rt, &burst, &page, inst);
	if (!h->usercode || code == h->usercode) {
		printk("hbc3000: user code %x after the load\n", code);
		return 0;
	}
	printk("hbc3000: user code %x after the load, want %x%x\n", code, h->usercode >> 8 & 0xff,
	       h->usercode & 0xff);
	printk("hbc3000: status %x\n", jtag_read_code(JTAG_STATUS));
	return -1;
}

// ---- The SPI ----

// One 12-bit word, MSB first: data changes with the clock low.
static void hbc3000_spi_write_lock_or_unlock(u16 word, bool lock)
{
	struct hbc3000 *h = g_hbc3000;
	int i;

	if (lock)
		mutex_lock(&h->spi_mutex);
	if (h->share_spi_select >= 0)
		gpio_set_value(h->share_spi_select, 0);
	gpio_set_value(h->sdo, 0);
	gpio_set_value(h->clk, 0);
	gpio_set_value(h->cs, 0);
	for (i = 0; i < 12; i++) {
		gpio_set_value(h->clk, 0);
		gpio_set_value(h->sdo, (word & 0x800) ? 1 : 0);
		word <<= 1;
		gpio_set_value(h->clk, 1);
	}
	gpio_set_value(h->sdo, 0);
	gpio_set_value(h->cs, 1);
	if (lock)
		mutex_unlock(&h->spi_mutex);
}

static void hbc3000_spi_write(u16 word)
{
	hbc3000_spi_write_lock_or_unlock(word, true);
}

static void hbc3000_misc_update(u16 clear, u16 set)
{
	struct hbc3000 *h = g_hbc3000;

	mutex_lock(&h->spi_mutex);
	hbc3000_misc_cfg = (hbc3000_misc_cfg & ~clear) | set;
	hbc3000_spi_write_lock_or_unlock(REG_MISC | hbc3000_misc_cfg, false);
	mutex_unlock(&h->spi_mutex);
}

static void hbc3000_restore_gpo(void)
{
	hbc3000_spi_write(REG_GPO0 | hbc3000_gpo_val[0]);
	hbc3000_spi_write(REG_GPO1 | hbc3000_gpo_val[1]);
}

// ---- Pins and power ----

// JTAG for loading (0), SPI and the run line afterwards (1).
static void hbc3000_set_jtag_io_func(int func)
{
	struct hbc3000 *h = g_hbc3000;

	if (func == 1) {
		if (h->jtag_select >= 0)
			gpio_set_value(h->jtag_select, 1);
		if (h->tdo_as_share_spi_select)
			gpio_direction_output(h->share_spi_select, 0);
		if (h->tdo_as_reset)
			gpio_direction_output(h->reset, 0);
	} else {
		if (h->jtag_select >= 0)
			gpio_set_value(h->jtag_select, 0);
		if (h->tdo_as_share_spi_select || h->tdo_as_reset)
			gpio_direction_input(h->tdo);
	}
}

static void hbc3000_power_enable(struct hbc3000 *h, bool on)
{
	if (h->power < 0)
		return;
	gpio_set_value(h->power, on);
	if (!on) {
		h->off_at = ktime_get_boottime();
		h->off_known = true;
	}
}

static void hbc3000_wait_off(struct hbc3000 *h)
{
	s64 off;

	if (!h->off_known)
		return;
	off = ktime_ms_delta(ktime_get_boottime(), h->off_at);
	if (off >= HBC3000_OFF_MS)
		return;
	printk(KERN_INFO "hbc3000: off %lld ms, waiting %lld ms\n", off, HBC3000_OFF_MS - off);
	msleep(HBC3000_OFF_MS - off);
}

// Requests a pin, as an output unless out is negative. A pin that cannot be
// had is logged and skipped, as in the vendor module; the ones held are
// remembered for remove.
static void hbc3000_request(struct hbc3000 *h, int gpio, const char *label, int out,
			    const char *err)
{
	if (gpio_request(gpio, label)) {
		printk(err, gpio);
		return;
	}
	if (out < 0)
		gpio_direction_input(gpio);
	else
		gpio_direction_output(gpio, out);
	h->held[h->nheld++] = gpio;
}

static void hbc3000_gpio_init(struct hbc3000 *h)
{
	printk(KERN_INFO "hbc3000: pins\n");
	if (h->jtag_select >= 0)
		hbc3000_request(h, h->jtag_select, "hbc3000 jtag select", 0,
				KERN_INFO "hbc3000: jtag select pin %d request failed\n");

	printk(KERN_INFO "hbc3000: jtag pins\n");
	hbc3000_request(h, h->tdi, "hbc3000 tdi", 0, KERN_INFO "hbc3000: tdi pin %d request failed\n");
	hbc3000_request(h, h->tdo, "hbc3000 tdo", -1, KERN_INFO "hbc3000: tdo pin %d request failed\n");
	hbc3000_request(h, h->tms, "hbc3000 tms", 0, KERN_INFO "hbc3000: tms pin %d request failed\n");
	hbc3000_request(h, h->tck, "hbc3000 tck", 0, KERN_INFO "hbc3000: tck pin %d request failed\n");

	hbc3000_request(h, h->power, "hbc3000 power", 0,
			KERN_INFO "hbc3000: power pin %d request failed\n");
	if (!h->jtag_io_as_spi_io) {
		hbc3000_request(h, h->sdo, "hbc3000 sdo", 0,
				KERN_INFO "hbc3000: sdo pin %d request failed\n");
		hbc3000_request(h, h->clk, "hbc3000 clk", 0,
				KERN_INFO "hbc3000: clk pin %d request failed\n");
		hbc3000_request(h, h->cs, "hbc3000 cs", 1,
				KERN_INFO "hbc3000: cs pin %d request failed\n");
	} else {
		h->sdo = h->tdi;
		h->clk = h->tck;
		h->cs = h->tms;
	}
	if (!h->tdo_as_reset)
		hbc3000_request(h, h->reset, "hbc3000 reset", 0,
				KERN_INFO "hbc3000: reset pin %d request failed\n");
	else
		h->reset = h->tdo;

	if (h->share_spi) {
		if (!h->tdo_as_share_spi_select && h->share_spi_select >= 0)
			hbc3000_request(h, h->share_spi_select, "hbc3000 shared spi select", 0,
					KERN_INFO "hbc3000: shared spi select pin %d request failed\n");
		if (h->share_spi_cs1 >= 0)
			hbc3000_request(h, h->share_spi_cs1, "hbc3000 shared spi cs1", 1,
					KERN_INFO "hbc3000: shared spi cs1 pin %d request failed\n");
	}
}

// ---- Exported to the sound card ----

int hbc3000_start(void)
{
	if (!g_hbc3000)
		return -ENODEV;
	gpio_set_value(g_hbc3000->reset, 1);
	printk(KERN_INFO "hbc3000: start\n");
	return 0;
}
EXPORT_SYMBOL_GPL(hbc3000_start);

int hbc3000_stop(void)
{
	if (!g_hbc3000)
		return -ENODEV;
	gpio_set_value(g_hbc3000->reset, 0);
	printk(KERN_INFO "hbc3000: stop\n");
	return 0;
}
EXPORT_SYMBOL_GPL(hbc3000_stop);

int hbc3000_set_codec_type(int type)
{
	if ((unsigned int)type < 10 || (unsigned int)(type - 100) < 3)
		codec_type = type;
	printk(KERN_INFO "hbc3000: codec type %d\n", codec_type);
	return codec_type;
}
EXPORT_SYMBOL_GPL(hbc3000_set_codec_type);

int hbc3000_set_spdif_mode(int spdif)
{
	printk(KERN_INFO "hbc3000: spdif %d\n", spdif);
	hbc3000_spdif_enabled = spdif;
	return 0;
}
EXPORT_SYMBOL_GPL(hbc3000_set_spdif_mode);

// The clock table of the configured DAC, or S/PDIF's; mode is the low bits
// of the clock word.
static const struct hbc3000_rate *hbc3000_rate_table(int *n, int *mode)
{
	if (hbc3000_spdif_enabled) {
		*mode = 1;
		if (hbc3000_osc_type == 1) {
			*n = ARRAY_SIZE(spdif_table);
			return spdif_table;
		}
		*n = ARRAY_SIZE(spdif_table_22M);
		return spdif_table_22M;
	}

	*mode = codec_dsd_mode;
	switch (codec_type) {
	case CODEC_PCM1792:
		*n = ARRAY_SIZE(dsd_i2s_table_pcm1792);
		return dsd_i2s_table_pcm1792;
	case CODEC_AK4497:
		*n = ARRAY_SIZE(dsd_i2s_table_ak4497);
		return dsd_i2s_table_ak4497;
	case CODEC_CS43198:
		*n = ARRAY_SIZE(dsd_i2s_table_cs43198);
		return dsd_i2s_table_cs43198;
	case CODEC_AK4499:
		if (hbc3000_osc_type == 1) {
			*n = ARRAY_SIZE(dsd_i2s_table_ak4499);
			return dsd_i2s_table_ak4499;
		}
		*n = ARRAY_SIZE(dsd_i2s_table_ak4499_22M);
		return dsd_i2s_table_ak4499_22M;
	case CODEC_BD34301:
		*n = ARRAY_SIZE(dsd_i2s_table_bd34301);
		return dsd_i2s_table_bd34301;
	case CODEC_AK4191:
		*n = ARRAY_SIZE(dsd_i2s_table_ak4191);
		return dsd_i2s_table_ak4191;
	case CODEC_ES9018K2M:
		*n = ARRAY_SIZE(dsd_i2s_table_es9018k2m);
		return dsd_i2s_table_es9018k2m;
	case CODEC_AK4493:
		*n = ARRAY_SIZE(dsd_i2s_table_ak4493);
		return dsd_i2s_table_ak4493;
	case 100:
	case 102:
		*n = ARRAY_SIZE(dsd_i2s_table_es9xxx);
		return dsd_i2s_table_es9xxx;
	default:
		if (hbc3000_osc_type == 1) {
			*n = ARRAY_SIZE(dsd_i2s_table_es9xxx);
			return dsd_i2s_table_es9xxx;
		}
		*n = ARRAY_SIZE(dsd_i2s_table_es9xxx_22M);
		return dsd_i2s_table_es9xxx_22M;
	}
}

// Stops the FPGA and sets its clocks for a rate; mode 2 unpacks DoP. Returns
// the crystal used (1: 24.576 MHz), or -1 for a rate the table lacks.
int hbc3000_set_samplerate(int rate, int mode)
{
	const struct hbc3000_rate *t;
	int n, i, low;
	u16 word;

	printk(KERN_INFO "hbc3000: rate %d, codec type %d, spdif %d, mode %d\n", rate, codec_type,
	       hbc3000_spdif_enabled, mode);

	t = hbc3000_rate_table(&n, &low);
	for (i = 0; i < n && t[i].rate != rate; i++)
		;
	if (i == n) {
		printk(KERN_INFO "hbc3000: rate %d not in the table\n", rate);
		return -1;
	}
	if (!hbc3000_spdif_enabled)
		low = mode;
	current_samplerate = rate;
	codec_dsd_mode = mode;
	t += i;
	word = (t->reg & 3) << 10 | t->xtal << 9 | (t->mode & 3) << 7 | (t->div & 15) << 3 | (low & 7);

	if (!g_hbc3000)
		return -ENODEV;
	hbc3000_stop();
	// Both crystals on while switching; the sound card powers the unused one
	// down once playback runs.
	if (hbc3000_xtal_delay_power_down)
		hbc3000_misc_update(MISC_XTAL1_PD | MISC_XTAL2_PD, 0);
	hbc3000_spi_write(word);
	if (!hbc3000_xtal_delay_power_down)
		hbc3000_misc_update(MISC_XTAL1_PD | MISC_XTAL2_PD, t->xtal ? MISC_XTAL1_PD : MISC_XTAL2_PD);
	printk(KERN_INFO "hbc3000: rate %d set, clock word %#06x\n", t->rate, word);
	return t->xtal;
}
EXPORT_SYMBOL_GPL(hbc3000_set_samplerate);

int hbc3000_pcm_rates(unsigned int *out, int max)
{
	const struct hbc3000_rate *t;
	int n, low;

	t = hbc3000_rate_table(&n, &low);
	return hbc3000_pcm_list(t, n, out, max);
}
EXPORT_SYMBOL_GPL(hbc3000_pcm_rates);

// Power-down bits of the misc register: 0 the module, 1 and 2 the crystals,
// 3 bit 6, 4 all four.
int hbc3000_set_power_down(int module, int down)
{
	static const u16 bits[] = {
		MISC_MODULE_PD, MISC_XTAL1_PD, MISC_XTAL2_PD, MISC_LOADED,
		MISC_MODULE_PD | MISC_XTAL1_PD | MISC_XTAL2_PD | MISC_LOADED,
	};
	struct hbc3000 *h = g_hbc3000;

	printk(KERN_INFO "hbc3000: power down bit %d to %d\n", module, down);
	if (!h)
		return -ENODEV;
	mutex_lock(&h->spi_mutex);
	if ((unsigned int)module >= ARRAY_SIZE(bits)) {
		mutex_unlock(&h->spi_mutex);
		return -1;
	}
	if (down)
		hbc3000_misc_cfg |= bits[module];
	else
		hbc3000_misc_cfg &= ~bits[module];
	hbc3000_spi_write_lock_or_unlock(REG_MISC | hbc3000_misc_cfg, false);
	mutex_unlock(&h->spi_mutex);
	return 0;
}
EXPORT_SYMBOL_GPL(hbc3000_set_power_down);

// One GPO, by FPGA pin; a pin in neither group is ignored.
int hbc3000_set_gpo(int gpo, int value)
{
	const u8 *g0, *g1;
	int n0, n1, i;

	if (hbc3000_id_code == IDCODE_GW1N_9C) {
		g0 = hbc3000_gpo0_pins_gw1n_9c;
		n0 = ARRAY_SIZE(hbc3000_gpo0_pins_gw1n_9c);
		g1 = hbc3000_gpo1_pins_gw1n_9c;
		n1 = ARRAY_SIZE(hbc3000_gpo1_pins_gw1n_9c);
	} else {
		g0 = hbc3000_gpo0_pins_gw1n_1;
		n0 = ARRAY_SIZE(hbc3000_gpo0_pins_gw1n_1);
		g1 = hbc3000_gpo1_pins_gw1n_1;
		n1 = ARRAY_SIZE(hbc3000_gpo1_pins_gw1n_1);
	}

	for (i = 0; i < n0; i++) {
		if (gpo == g0[i]) {
			hbc3000_gpo_val[0] = (hbc3000_gpo_val[0] & ~(1 << i)) | value << i;
			if (g_hbc3000)
				hbc3000_spi_write(REG_GPO0 | hbc3000_gpo_val[0]);
			return 0;
		}
	}
	for (i = 0; i < n1; i++) {
		if (gpo == g1[i]) {
			hbc3000_gpo_val[1] = (hbc3000_gpo_val[1] & ~(1 << i)) | value << i;
			if (g_hbc3000)
				hbc3000_spi_write(REG_GPO1 | hbc3000_gpo_val[1]);
			return 0;
		}
	}
	return 0;
}
EXPORT_SYMBOL_GPL(hbc3000_set_gpo);

// Already on, takes the FPGA out of power-down and loads nothing; otherwise
// powers it after at least HBC3000_OFF_MS off and loads the configuration, up
// to three times with a power cycle between them. Then restores the GPOs and
// the clocks.
int hbc3000_enable(void)
{
	struct hbc3000 *h = g_hbc3000;
	int i, ret;

	if (!h)
		return -ENODEV;

	if (hbc3000_enabled) {
		hbc3000_misc_update(MISC_XTAL2_PD | MISC_XTAL1_PD | MISC_MODULE_PD | MISC_CLK_OFF, MISC_LOADED);
		printk(KERN_INFO "hbc3000: on\n");
	} else {
		hbc3000_wait_off(h);
		hbc3000_power_enable(h, true);
		usleep_range(50000, 50500);

		mutex_lock(&h->spi_mutex);
		for (i = 0; i < PROGRAM_TRIES; i++) {
			printk(KERN_INFO "hbc3000: load try %d, cpu0 %u kHz\n", i, cpufreq_quick_get(0));
			hbc3000_load_try = i;
			hbc3000_set_jtag_io_func(0);
			ret = hbc3000_jtag_program_ram(h);
			hbc3000_set_jtag_io_func(1);
			if (!ret)
				break;
			hbc3000_power_enable(h, false);
			msleep(1000);
			hbc3000_power_enable(h, true);
			usleep_range(50000, 50500);
		}
		mutex_unlock(&h->spi_mutex);

		if (i == PROGRAM_TRIES) {
			hbc3000_power_enable(h, false);
			printk(KERN_ERR "hbc3000: load failed\n");
			return -EIO;
		}
	}

	hbc3000_restore_gpo();
	hbc3000_misc_update(MISC_XTAL2_PD | MISC_XTAL1_PD | MISC_MODULE_PD, MISC_LOADED);
	hbc3000_start();
	usleep_range(1000, 1200);
	hbc3000_stop();
	hbc3000_enabled = true;
	printk(KERN_INFO "hbc3000: on\n");
	return hbc3000_set_samplerate(current_samplerate, codec_dsd_mode);
}
EXPORT_SYMBOL_GPL(hbc3000_enable);

static void hbc3000_cut(struct hbc3000 *h)
{
	hbc3000_power_enable(h, false);
	hbc3000_enabled = false;
	gpio_set_value(h->sdo, 0);
	gpio_set_value(h->clk, 0);
	gpio_set_value(h->cs, 0);
	gpio_set_value(h->reset, 0);
}

int hbc3000_disable(void)
{
	if (!g_hbc3000)
		return -ENODEV;
	hbc3000_cut(g_hbc3000);
	printk(KERN_INFO "hbc3000: off\n");
	return 0;
}
EXPORT_SYMBOL_GPL(hbc3000_disable);

// ---- The device ----

// The user code is set by the configuration's 0x0a command near its end:
// "0a 00 00 00" and the 32-bit code, followed by 0xff padding.
static u32 hbc3000_fw_usercode(const u8 *fw, size_t size)
{
	size_t p, from = size > 1024 ? size - 1024 : 0;

	for (p = size - 8; size >= 8 && p >= from && p < size; p--) {
		if (fw[p] == 0x0a && !fw[p + 1] && !fw[p + 2] && !fw[p + 3] &&
		    (p + 8 == size || fw[p + 8] == 0xff))
			return fw[p + 4] << 24 | fw[p + 5] << 16 | fw[p + 6] << 8 | fw[p + 7];
		if (!p)
			break;
	}
	return 0;
}

static int hbc3000_load_firmware(struct device *dev, struct hbc3000 *h)
{
	const struct firmware *fw;
	int ret;

	ret = request_firmware(&fw, HBC3000_FIRMWARE, dev);
	if (ret) {
		dev_err(dev, "no %s (%d): it is FS_data of the stock sa_sound_hbc3000.ko\n",
			HBC3000_FIRMWARE, ret);
		return ret;
	}
	if (!fw->size || fw->size % 256) {
		dev_err(dev, "%s: %zu bytes, not whole 256-byte pages\n", HBC3000_FIRMWARE, fw->size);
		release_firmware(fw);
		return -EINVAL;
	}
	h->fw = devm_kmemdup(dev, fw->data, fw->size, GFP_KERNEL);
	h->fw_size = fw->size;
	release_firmware(fw);
	if (!h->fw)
		return -ENOMEM;
	h->usercode = hbc3000_fw_usercode(h->fw, h->fw_size);
	h->page_ns = HBC3000_BURST_NS;
	if (!h->usercode)
		dev_warn(dev, "%s has no user code: loaded at every enable\n", HBC3000_FIRMWARE);
	return 0;
}

static bool hbc3000_held(struct hbc3000 *h, int gpio)
{
	int i;

	for (i = 0; i < h->nheld; i++)
		if (h->held[i] == gpio)
			return true;
	return false;
}

static int hbc3000_map_port(struct device *dev, struct hbc3000 *h)
{
	if (h->tck < 0 || h->tdi < 0 || h->tck / 32 != h->tdi / 32 || !hbc3000_held(h, h->tck) ||
	    !hbc3000_held(h, h->tdi)) {
		dev_err(dev, "tck %d and tdi %d are not held pins of one port\n", h->tck, h->tdi);
		return -EINVAL;
	}
	h->port = devm_ioremap(dev, HBC3000_GPIO_BASE + h->tck / 32 * HBC3000_GPIO_PORT, HBC3000_GPIO_PORT);
	if (!h->port)
		return -ENOMEM;
	h->tck_bit = BIT(h->tck % 32);
	h->tdi_bit = BIT(h->tdi % 32);
	return 0;
}

static int hbc3000_probe(struct platform_device *pdev)
{
	struct hbc3000 *h;
	int ret;

	printk(KERN_INFO "hbc3000: probe\n");
	hbc3000_misc_cfg = 0;

	h = devm_kzalloc(&pdev->dev, sizeof(*h), GFP_KERNEL);
	if (!h)
		return -ENOMEM;
	h->tdi = hbc3000_jtag_tdi_gpio;
	h->tdo = hbc3000_jtag_tdo_gpio;
	h->tms = hbc3000_jtag_tms_gpio;
	h->tck = hbc3000_jtag_tck_gpio;
	h->jtag_io_as_spi_io = hbc3000_jtag_io_as_spi_io;
	h->share_spi = hbc3000_share_spi;
	h->tdo_as_share_spi_select = hbc3000_jtag_tdo_as_share_spi_select;
	h->tdo_as_reset = hbc3000_jtag_tdo_as_reset;
	h->share_spi_select = -1;
	h->share_spi_cs1 = hbc3000_share_spi_cs1;
	h->jtag_select = hbc3000_jtag_select;
	h->cs = h->clk = h->sdo = h->reset = -1;
	h->power = hbc3000_power_gpio;
	if (h->tdo_as_share_spi_select && h->tdo_as_reset)
		printk(KERN_ERR "hbc3000: tdo set as both shared spi select and reset\n");

	ret = hbc3000_load_firmware(&pdev->dev, h);
	if (ret)
		return ret;

	mutex_init(&h->spi_mutex);
	hbc3000_gpio_init(h);
	ret = hbc3000_map_port(&pdev->dev, h);
	if (ret) {
		while (h->nheld)
			gpio_free(h->held[--h->nheld]);
		return ret;
	}
	TDO = h->tdo;
	TDI = h->tdi;
	TCK = h->tck;
	TMS = h->tms;
	g_hbc3000 = h;
	platform_set_drvdata(pdev, h);

	ret = hbc3000_enable();
	if (ret < 0)
		printk(KERN_ERR "hbc3000: enable failed at the probe (%d)\n", ret);
	hbc3000_stop();
	printk(KERN_INFO "hbc3000: probe done\n");
	return 0;
}

static int hbc3000_remove(struct platform_device *pdev)
{
	struct hbc3000 *h = platform_get_drvdata(pdev);

	hbc3000_power_enable(h, false);
	hbc3000_enabled = false;
	g_hbc3000 = NULL;
	msleep(HBC3000_OFF_MS);
	while (h->nheld)
		gpio_free(h->held[--h->nheld]);
	return 0;
}

static int hbc3000_suspend(struct device *dev)
{
	struct hbc3000 *h = g_hbc3000;

	printk(KERN_INFO "hbc3000: suspend\n");
	hbc3000_cut(h);
	return 0;
}

static int hbc3000_resume(struct device *dev)
{
	printk(KERN_INFO "hbc3000: resume\n");
	return 0;
}

static int hbc3000_poweroff(struct device *dev)
{
	printk(KERN_INFO "hbc3000: power off\n");
	hbc3000_power_enable(g_hbc3000, false);
	return 0;
}

static const struct dev_pm_ops pm_ops = {
	.suspend = hbc3000_suspend,
	.resume = hbc3000_resume,
	.poweroff = hbc3000_poweroff,
};

static struct platform_driver hbc3000_driver = {
	.probe = hbc3000_probe,
	.remove = hbc3000_remove,
	.driver = {
		.name = "hbc3000",
		.owner = THIS_MODULE,
		.pm = &pm_ops,
	},
};

static void sa_sound_hbc3000_release(struct device *dev)
{
}

static struct platform_device sa_sound_hbc3000_dev = {
	.name = "hbc3000",
	.id = -1,
	.dev = {
		.release = sa_sound_hbc3000_release,
	},
};

static int __init hbc3000_driver_init(void)
{
	int ret;

	printk(KERN_INFO "hbc3000: init\n");
	ret = platform_device_register(&sa_sound_hbc3000_dev);
	if (ret) {
		printk(KERN_ERR "hbc3000: device register failed %d\n", ret);
		return ret;
	}
	ret = platform_driver_register(&hbc3000_driver);
	if (ret) {
		printk(KERN_INFO "hbc3000: driver register failed %d\n", ret);
		platform_device_unregister(&sa_sound_hbc3000_dev);
		return ret;
	}
	printk(KERN_INFO "hbc3000: init done\n");
	return 0;
}
module_init(hbc3000_driver_init);

static void __exit hbc3000_driver_exit(void)
{
	printk(KERN_INFO "hbc3000: exit\n");
	platform_driver_unregister(&hbc3000_driver);
	platform_device_unregister(&sa_sound_hbc3000_dev);
}
module_exit(hbc3000_driver_exit);

MODULE_DESCRIPTION("HBC3000 FPGA of the TempoTec V1");
MODULE_AUTHOR("Mattia D'Oronzo <doronzomattia26@icloud.com>");
MODULE_LICENSE("GPL");
