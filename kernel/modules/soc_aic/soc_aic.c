// SPDX-License-Identifier: GPL-2.0
// Changed for funeOS by seilent, 2026
//
// soc_aic -- the X1600 AIC (I2S controller) as the ASoC CPU DAI and platform
// "ingenic-aic": the DAI, its PCM over cyclic DMA, and the hooks the HiBy
// sound cards use when the AIC is the I2S slave.
//
// A drop-in replacement for the vendor module of the same name, with the same
// parameters (the stock soc_aic.sh passes them):
//
//   aic_select_clk                       2: playback and capture share the
//                                        transmit clocks (symmetric rates)
//   aic_if_send_invalid_data             1: the first playback hw_params
//                                        plays a period of silence
//   aic_if_send_invalid_data_everytime   1: every playback hw_params does
//   aic_send_invalid_data_time_ms        how long that silence plays
//
// Playback: the DMA runs cyclically over the runtime buffer; an hrtimer reads
// the DMA position, zeroes what has been played and reports the period.
// Capture: the DMA runs cyclically over a separate buffer, and a kernel
// thread copies from it into the runtime buffer. Starting and stopping run
// on an ordered workqueue.
//
// Exported: aic_slave_trigger(start, stop), callbacks for the sound card,
// called with the sample rate around the start of playback when the codec
// side is the clock master.

#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/dmaengine.h>
#include <linux/gpio.h>
#include <linux/hrtimer.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/kthread.h>
#include <linux/math64.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/mutex.h>
#include <linux/platform_device.h>
#include <linux/sched.h>
#include <linux/workqueue.h>
#include <sound/core.h>
#include <sound/pcm.h>
#include <sound/pcm_params.h>
#include <sound/soc.h>
#include <asm/addrspace.h>
#include <soc/gpio.h>
#include "aic_chan.h"
#include "aic_period.h"
#include "aic_drain.h"
#ifdef AIC_CODEC_OPS
#include "aic_codec_ops.h"
#endif

extern int gpio_set_func(int gpio, int func);
extern char *gpio_to_str(int gpio, char *buf);
extern u64 local_clock_us(void);
#ifdef AIC_CODEC_OPS
extern u32 ingenic_dma_read_dtc(struct dma_chan *chan);
#endif

// --- registers --------------------------------------------------------------

#define AIC_PHYS		0x10079000
#define AIC_REG(off)		((void __iomem *)CKSEG1ADDR(AIC_PHYS + (off)))
#define AICFR			0x00
#define AICCR			0x04
#define I2SCR			0x10
#define AICSR			0x14
#define I2SDIV			0x30
#define AICDR			0x34

#define AICFR_ENB		BIT(0)
#define AICFR_SYNCD		BIT(1)
#define AICFR_BCKD		BIT(2)
#define AICFR_RST		BIT(3)
#define AICFR_AUSEL		BIT(4)
#define AICFR_LSMP		BIT(6)
#define AICFR_DMODE		BIT(8)
#define AICFR_MSB		BIT(12)
#define AICFR_TFTH_MASK		(0x1f << 16)
#define AICFR_RFTH_MASK		(0xf << 24)

#define AICCR_EREC		BIT(0)
#define AICCR_ERPL		BIT(1)
#define AICCR_RFLUSH		BIT(7)
#define AICCR_TFLUSH		BIT(8)
#define AICCR_TDMS		BIT(14)
#define AICCR_RDMS		BIT(15)
#define AICCR_M2S		(3 << 12)
#define AICCR_ISS_MASK		(7 << 16)
#define AICCR_OSS_MASK		(7 << 19)
#define AICCR_CHANNEL_MASK	(7 << 24)
#define AICCR_PACK16		BIT(28)
// Cleared at every initialisation of the common settings.
#define AICCR_INIT_CLEAR	0x47f

#define I2SCR_AMSL		BIT(0)
#define I2SCR_INIT_CLEAR	(3 << 16)

#define AICSR_TFL(v)		(((v) >> 8) & 0x3f)
#define AICSR_RFL(v)		(((v) >> 24) & 0x3f)

#define I2SDIV_DV_MASK		0x1ff
#define I2SDIV_IDV_MASK		(0x1ff << 16)

// DMA request types of the AIC on the X1600 DMA controller.
#define AIC_DMA_TX		62
#define AIC_DMA_RX		63

// The I2S pins, port B.
#define PIN_RX_DATA		53
#define PIN_RX_MCLK		54
#define PIN_RX_BCLK		55
#define PIN_RX_LRCLK		56
#define PIN_TX_DATA		57
#define PIN_TX_MCLK		58
#define PIN_TX_BCLK		59
#define PIN_TX_LRCLK		60

// set_sysclk ids of the sound cards: MCLK output on and off.
#define AIC_SYSCLK_MCLK_ON	2
#define AIC_SYSCLK_MCLK_OFF	3

#define AIC_CLK_RATE		12288000
#define AIC_PREALLOC_BYTES	0x200000
#define AIC_CAPTURE_CHUNK	512
#define AIC_DMA_DESCS		127
#define AIC_FRAME_BYTES_MAX	8

static int aic_select_clk;
static int aic_send_invalid_data_time_ms;
static int aic_if_send_invalid_data_everytime;
static int aic_if_send_invalid_data;
module_param(aic_select_clk, int, 0644);
module_param(aic_if_send_invalid_data, int, 0644);
module_param(aic_if_send_invalid_data_everytime, int, 0644);
module_param(aic_send_invalid_data_time_ms, int, 0644);

static int debug;
module_param(debug, int, 0644);

static int aic_floor = 2;

static void (*aic_slave_trigger_start)(void *data);
static void (*aic_slave_trigger_stop)(void *data);

// Clocks set to the MCLK rate at every hw_params: the i2s0t ones for
// playback, the i2s0r ones for capture.
static const char *const aic_tx_clk_table[] = {
	"mux_i2s0t", "div_i2s0t", "gate_i2s0t", "ce_i2s0t",
};

static const char *const aic_rx_clk_table[] = {
	"mux_i2s0r", "div_i2s0r", "gate_i2s0r", "ce_i2s0r",
};

struct aic_dma_param {
	int type;
	struct dma_chan *chan;
	dma_addr_t fifo;
	dma_addr_t buf;
	size_t len;
	size_t period;
	enum dma_slave_buswidth width;
	u32 burst;
};

// One direction. Positions are byte offsets. Playback: the DMA reads the
// runtime buffer (dma_area) and dma_pos is the hardware pointer. Capture:
// the DMA writes dma_area, a buffer of its own; the copy thread moves what
// it holds (avail bytes from read_pos) into the runtime buffer (area), and
// copy_pos is the hardware pointer.
struct aic_stream {
	u32 dma_pos;
	u32 read_pos;
	u32 copy_pos;
	u32 avail;
	u32 period_ns;
	u32 burst;
	u32 period_frames;
	u32 frame_bytes;
	u32 channels;
	u32 format;
	u32 div;
	void *dma_area;
	void *area;
	u32 buf_bytes;
	u32 dma_range;
	int running;
	int started;
	u32 stop_seq;
	u32 seen;
	u32 moved;
	u32 part;
	u32 period_bytes;
	int submit_logged;
	int readout;
	ktime_t t_prepare, t_trigger, t_work, t_enable;
	struct {
		s64 trigger, work, enable, report;
		long hdelta, limit;
		u32 moved, period;
		unsigned long base, base_after, interrupt;
		int state;
	} shown;
	struct work_struct readout_work;
	struct aic_dma_param dma;
	struct hrtimer timer;
	struct mutex mutex;
	struct task_struct *thread;
	int stop;
	int exited;
	struct work_struct work;
	struct snd_pcm_substream *substream;
#ifdef AIC_CODEC_OPS
	int lingering;
	int stop_cmd;
#endif
};

static struct {
	struct device *dev;
	struct platform_device *pdev;
	struct aic_stream playback;
	struct aic_stream capture;
	int master;		// the AIC drives BCLK and LRCLK
	int left_justified;
	u32 rate;
	int sysclk_id;
	int sysclk_dir;
	u32 sysclk_freq;
	int mclk_en;
#ifdef AIC_CODEC_OPS
	int mclk_hold;
	int mclk_parked;
#endif
	u32 inited;		// BIT(0) playback, BIT(1) capture
	int enable_cnt;
	int pcm_cnt;
	struct clk *gate;
	struct mutex mutex;
	struct workqueue_struct *wq;
} aic_dev;

static u32 gpio_status;

static int aic_ro_set(const char *val, const struct kernel_param *kp)
{
	return -EPERM;
}

static const struct kernel_param_ops aic_ro_ops = {
	.set = aic_ro_set,
	.get = param_get_int,
};
module_param_cb(enable_cnt, &aic_ro_ops, &aic_dev.enable_cnt, 0444);
module_param_cb(floor, &aic_ro_ops, &aic_floor, 0444);

static int aic_started_get(char *buf, const struct kernel_param *kp)
{
#ifdef AIC_CODEC_OPS
	return scnprintf(buf, PAGE_SIZE, "%d",
			 READ_ONCE(aic_dev.playback.started) | READ_ONCE(aic_dev.capture.started) << 1 |
			 READ_ONCE(aic_dev.playback.lingering) << 2);
#else
	return scnprintf(buf, PAGE_SIZE, "%d",
			 READ_ONCE(aic_dev.playback.started) | READ_ONCE(aic_dev.capture.started) << 1);
#endif
}

static const struct kernel_param_ops aic_started_ops = {
	.set = aic_ro_set,
	.get = aic_started_get,
};
module_param_cb(started, &aic_started_ops, NULL, 0444);

#ifdef AIC_CODEC_OPS
#define AIC_SILENCE_BYTES	4096
#define AIC_FADE_MS_MAX		10
#define AIC_DOP_IDLE		0x6969
#define AIC_DOP_MARK_EVEN	0x05
#define AIC_DOP_MARK_ODD	0xfa

static const struct aic_codec_ops *aic_ops;
static void *aic_silence;
static int aic_invalid;
static int linger = 1;
static int fade_ms = 4;
static int aic_trace;
static int drain_order = 1;
static int drain_settle_us = AIC_SETTLE_US;
static atomic_t aic_force = ATOMIC_INIT(0);
module_param(fade_ms, int, 0644);
module_param(aic_trace, int, 0644);

static int aic_linger_param_set(const char *val, const struct kernel_param *kp)
{
	if (READ_ONCE(aic_dev.enable_cnt))
		return -EBUSY;
	return param_set_int(val, kp);
}

static const struct kernel_param_ops aic_linger_param_ops = {
	.set = aic_linger_param_set,
	.get = param_get_int,
};
module_param_cb(linger, &aic_linger_param_ops, &linger, 0644);

static int aic_drain_param_set(const char *val, const struct kernel_param *kp)
{
	int v, ret;

	if (kstrtoint(val, 0, &v))
		return -EINVAL;
	ret = aic_dr_param(kp->arg == &drain_order ? AIC_PARAM_ORDER : AIC_PARAM_SETTLE, v,
			   READ_ONCE(aic_dev.enable_cnt));
	if (!ret)
		*(int *)kp->arg = v;
	return ret;
}

static const struct kernel_param_ops aic_drain_param_ops = {
	.set = aic_drain_param_set,
	.get = param_get_int,
};
module_param_cb(drain_order, &aic_drain_param_ops, &drain_order, 0644);
module_param_cb(drain_settle_us, &aic_drain_param_ops, &drain_settle_us, 0644);

static int aic_force_set(const char *val, const struct kernel_param *kp)
{
	int v, ret;

	if (kstrtoint(val, 0, &v))
		return -EINVAL;
	ret = aic_dr_param(AIC_PARAM_FORCE, v, 0);
	if (!ret)
		atomic_set(&aic_force, v);
	return ret;
}

static int aic_force_get(char *buf, const struct kernel_param *kp)
{
	return scnprintf(buf, PAGE_SIZE, "%d", atomic_read(&aic_force));
}

static const struct kernel_param_ops aic_force_ops = {
	.set = aic_force_set,
	.get = aic_force_get,
};
module_param_cb(force_fallback, &aic_force_ops, NULL, 0644);

static int codec_ops = 1;
module_param(codec_ops, int, 0444);

#define aic_tr(fmt, ...) \
	do { if (READ_ONCE(aic_trace) & 1) pr_info("AIC: " fmt "\n", ##__VA_ARGS__); } while (0)

static struct aic_tr_ring aic_tr_ring;
static DEFINE_SPINLOCK(aic_tr_lock);
static struct aic_dr_run aic_seq;

static void aic_tr_print(struct work_struct *work)
{
	struct aic_tr_rec *rec;
	char line[AIC_TR_LINE];
	unsigned int i, n;

	for (;;) {
		spin_lock(&aic_tr_lock);
		rec = aic_tr_next(&aic_tr_ring);
		spin_unlock(&aic_tr_lock);
		if (!rec)
			return;
		n = aic_tr_lines(rec);
		for (i = 0; i < n; i++) {
			aic_tr_line(rec, i, line, sizeof(line));
			pr_info("AIC: %s\n", line);
		}
		spin_lock(&aic_tr_lock);
		aic_tr_free(rec);
		spin_unlock(&aic_tr_lock);
	}
}

static DECLARE_WORK(aic_tr_work, aic_tr_print);

static void aic_seq_open(int kind)
{
	aic_seq.g = aic_dr_pick(aic_dr_order, aic_dev.master, READ_ONCE(drain_order));
	aic_seq.settle = READ_ONCE(drain_settle_us);
	aic_seq.rec = NULL;
	if (!(READ_ONCE(aic_trace) & 2))
		return;
	spin_lock(&aic_tr_lock);
	aic_seq.rec = aic_tr_claim(&aic_tr_ring, kind, aic_seq.g - aic_dr_order);
	spin_unlock(&aic_tr_lock);
	aic_seq.t0 = local_clock_us();
}

static void aic_seq_mark(u16 pt, u16 aux, u32 a, u32 b)
{
	if (aic_seq.rec)
		aic_tr_add(aic_seq.rec, (u32)(local_clock_us() - aic_seq.t0), pt, aux, a, b);
}

static void aic_seq_close(void)
{
	if (!aic_seq.rec)
		return;
	spin_lock(&aic_tr_lock);
	aic_tr_close(aic_seq.rec);
	spin_unlock(&aic_tr_lock);
	aic_seq.rec = NULL;
	schedule_work(&aic_tr_work);
}

static void aic_tr_shut(void)
{
	spin_lock(&aic_tr_lock);
	aic_tr_ring.shut = true;
	spin_unlock(&aic_tr_lock);
	flush_work(&aic_tr_work);
}
#endif

static inline u32 aic_read(unsigned int off)
{
	return readl(AIC_REG(off));
}

static inline void aic_write(unsigned int off, u32 v)
{
	writel(v, AIC_REG(off));
}

static inline void aic_update(unsigned int off, u32 mask, u32 v)
{
	aic_write(off, (aic_read(off) & ~mask) | (v & mask));
}

void aic_slave_trigger(void (*start)(void *data), void (*stop)(void *data))
{
	aic_slave_trigger_start = start;
	aic_slave_trigger_stop = stop;
}
EXPORT_SYMBOL(aic_slave_trigger);

void aic_slave_flush(void)
{
	flush_work(&aic_dev.playback.work);
}
EXPORT_SYMBOL(aic_slave_flush);

static void aic_slave_start(void)
{
	void (*start)(void *data) = READ_ONCE(aic_slave_trigger_start);

	if (!aic_dev.master && start)
		start((void *)(unsigned long)aic_dev.rate);
}

static void aic_slave_stop(void)
{
	void (*stop)(void *data) = READ_ONCE(aic_slave_trigger_stop);

	if (!aic_dev.master && stop)
		stop((void *)(unsigned long)aic_dev.rate);
}

// --- pins and clocks --------------------------------------------------------

// Requests the pin and sets its function, once: a pin already held is left
// as it is.
static int m_gpio_request(int gpio, const char *name, int func)
{
	char buf[16];

	if ((gpio_status >> (gpio % 32)) & 1)
		return 0;
	if (gpio_request(gpio, name)) {
		pr_err("AIC: pin %s (%s) request failed\n", name, gpio_to_str(gpio, buf));
		return -EINVAL;
	}
	gpio_set_func(gpio, func);
	gpio_status |= 1 << (gpio % 32);
	return 0;
}

static void m_gpio_free(int gpio)
{
	if (gpio < 0 || !((gpio_status >> (gpio & 31)) & 1))
		return;
	gpio_free(gpio);
	gpio_status &= ~(1 << (gpio & 31));
}

static int aic_clk_start(const char *name, unsigned long rate)
{
	struct clk *clk = clk_get(NULL, name);
	int ret;

	if (IS_ERR(clk)) {
		ret = PTR_ERR(clk);
	} else {
		clk_set_rate(clk, rate);
		ret = clk_prepare_enable(clk);
		clk_put(clk);
	}
	if (ret)
		pr_err("AIC: clock %s failed %d\n", name, ret);
	return ret;
}

static void aic_clk_stop(const char *name)
{
	struct clk *clk = clk_get(NULL, name);

	if (IS_ERR(clk)) {
		pr_err("AIC: clock %s stop failed %ld\n", name, PTR_ERR(clk));
		return;
	}
	clk_disable_unprepare(clk);
	clk_put(clk);
}

// --- the controller ---------------------------------------------------------

static void aic_enable(void)
{
	if (!aic_dev.enable_cnt++)
		aic_update(AICFR, AICFR_ENB, AICFR_ENB);
}

static void aic_disable(void)
{
	if (!aic_dev.enable_cnt) {
		pr_err_once("AIC: disable with no enable\n");
		return;
	}
	if (!--aic_dev.enable_cnt)
		aic_update(AICFR, AICFR_ENB, 0);
}

static void aic_hal_init(void)
{
	aic_update(AICFR, AICFR_ENB, 0);
	aic_update(AICCR, AICCR_TDMS, 0);
	aic_update(AICCR, AICCR_TFLUSH, AICCR_TFLUSH);
	aic_update(AICCR, AICCR_ERPL, 0);
}

// Waits for the transmit FIFO to drain, flushing it, and says so once after
// 16 ms.
static void aic_wait_tx_empty(bool flush)
{
	int tries = 15;

	while (AICSR_TFL(aic_read(AICSR))) {
		if (flush)
			aic_update(AICCR, AICCR_TFLUSH, AICCR_TFLUSH);
		udelay(1000);
		if (!tries) {
			printk("AIC: tx fifo not empty after 16 ms: %x\n", aic_read(AICSR));
			tries = -1;
		}
		tries--;
	}
}

static void aic_hal_start_playback(void)
{
	aic_wait_tx_empty(true);
	aic_update(AICCR, AICCR_TDMS, AICCR_TDMS);
	aic_update(AICCR, AICCR_ERPL, AICCR_ERPL);
	aic_enable();
}

static void aic_stop_playback(void)
{
	mutex_lock(&aic_dev.mutex);
	aic_disable();
	aic_update(AICCR, AICCR_TDMS, 0);
	aic_update(AICCR, AICCR_TFLUSH, AICCR_TFLUSH);
	aic_wait_tx_empty(false);
	aic_update(AICCR, AICCR_ERPL, 0);
	aic_dev.playback.dma_pos = 0;
	snd_pcm_period_elapsed(aic_dev.playback.substream);
	aic_dev.playback.started = 0;
	aic_dev.inited &= ~BIT(0);
	mutex_unlock(&aic_dev.mutex);
}

// Format, clock directions and FIFO thresholds, then a reset of the AIC. A
// reset that does not finish in 100 ms means no bit clock: the codec is not
// running.
static int aic_hal_init_common_setting(void)
{
	u32 fr = aic_read(AICFR);
	u64 t0;

	fr = (fr & ~AICFR_TFTH_MASK) | (0x10 << 16);
	fr = (fr & ~AICFR_RFTH_MASK) | (0x3 << 24);
	fr &= ~(AICFR_MSB | AICFR_LSMP);
	fr |= AICFR_AUSEL;
	if (aic_select_clk == 2)
		fr &= ~AICFR_DMODE;
	else
		fr |= AICFR_DMODE;
	fr = (fr & ~AICFR_BCKD) | (aic_dev.master << 2 & AICFR_BCKD);
	fr = (fr & ~AICFR_SYNCD) | (aic_dev.master << 1 & AICFR_SYNCD);
	fr = (fr & ~AICFR_ENB) | (aic_dev.enable_cnt ? AICFR_ENB : 0);
	aic_write(AICFR, fr);

	aic_update(AICFR, AICFR_RST, AICFR_RST);
	t0 = local_clock_us();
	while (aic_read(AICFR) & AICFR_RST) {
		if (local_clock_us() - t0 >= 100001) {
			pr_err("%s", aic_dev.sysclk_id ? "AIC: reset did not finish\n" :
			       "AIC: reset did not finish, the codec clock is off\n");
			return -EIO;
		}
	}

	aic_write(AICCR, aic_read(AICCR) & ~AICCR_INIT_CLEAR);
	aic_write(I2SCR, (aic_read(I2SCR) & ~I2SCR_INIT_CLEAR & ~I2SCR_AMSL) |
		  (aic_dev.left_justified & I2SCR_AMSL));
	return 0;
}

static int aic_init_common_setting(struct aic_stream *s)
{
	if (!aic_dev.inited && aic_hal_init_common_setting())
		return -EIO;
	aic_dev.inited |= s->substream->stream == SNDRV_PCM_STREAM_PLAYBACK ? BIT(0) : BIT(1);
	return 0;
}

// Sample size field of AICCR for a PCM format.
static u32 aic_sample_size(u32 format)
{
	switch (format) {
	case SNDRV_PCM_FORMAT_S16_LE:
		return 1;
	case SNDRV_PCM_FORMAT_S24_LE:
		return 4;
	default:
		return 0;
	}
}

static void aic_init_playback_setting(struct aic_stream *s)
{
	bool stereo = s->channels == 2;
	u32 cr;

	if (aic_dev.master)
		aic_write(I2SDIV, s->div & I2SDIV_DV_MASK);
	cr = aic_read(AICCR);
	cr = (cr & ~AICCR_PACK16) |
	     (stereo && s->format == SNDRV_PCM_FORMAT_S16_LE ? AICCR_PACK16 : 0);
	cr = (cr & ~AICCR_CHANNEL_MASK) | (stereo ? 1 << 24 : 0);
	cr = (cr & ~AICCR_OSS_MASK) | (aic_sample_size(s->format) << 19);
	aic_write(AICCR, cr);
}

static void aic_init_capture_setting(struct aic_stream *s)
{
	u32 cr;

	if (aic_dev.master) {
		if (aic_select_clk == 2)
			aic_write(I2SDIV, s->div & I2SDIV_DV_MASK);
		else
			aic_write(I2SDIV, s->div << 16 & I2SDIV_IDV_MASK);
	}
	cr = aic_read(AICCR);
	cr = (cr & ~AICCR_ISS_MASK) | (aic_sample_size(s->format) << 16);
	cr = (cr & ~AICCR_M2S) | (s->channels != 2 ? 1 << 12 : 0);
	aic_write(AICCR, cr);
}

// --- DMA --------------------------------------------------------------------

static int dma_param_config(struct aic_dma_param *p, enum dma_transfer_direction dir)
{
	struct dma_slave_config cfg = {
		.direction = dir,
		.src_addr_width = p->width,
		.dst_addr_width = p->width,
		.src_maxburst = p->burst,
		.dst_maxburst = p->burst,
	};

	if (dir == DMA_DEV_TO_MEM) {
		cfg.src_addr = p->fifo;
		cfg.slave_id = AIC_DMA_RX;
	} else {
		cfg.dst_addr = p->fifo;
		cfg.slave_id = AIC_DMA_TX;
	}
	if (dmaengine_slave_config(p->chan, &cfg)) {
		pr_err("AIC: dma channel config failed\n");
		return -1;
	}
	return 0;
}

static int dma_param_submit_cyclic(struct aic_dma_param *p, enum dma_transfer_direction dir)
{
	struct dma_async_tx_descriptor *desc;
	dma_addr_t buf = p->buf;
	size_t len = p->len, period = p->period;

	if (dma_param_config(p, dir) < 0)
		return -1;
	desc = dmaengine_prep_dma_cyclic(p->chan, buf, len, period, dir, DMA_CTRL_ACK);
	if (!desc)
		return -1;
	desc->callback = NULL;
	desc->callback_param = p;
	dmaengine_submit(desc);
	dma_async_issue_pending(p->chan);
	return 0;
}

static int aic_dma_submit_cyclic(struct aic_stream *s, enum dma_transfer_direction dir)
{
	s->dma.buf = virt_to_phys(s->dma_area);
	s->dma.len = s->buf_bytes;
	s->dma.period = dir == DMA_MEM_TO_DEV ? s->period_bytes : s->period_frames;
	if (!dma_param_submit_cyclic(&s->dma, dir))
		return 0;
	if (!s->submit_logged)
		pr_err("AIC: no cyclic DMA for a %u byte buffer in %zu byte descriptors, %u frames of %u bytes a period\n",
		       s->buf_bytes, s->dma.period, s->period_frames, s->frame_bytes);
	s->submit_logged = 1;
	return -EIO;
}

// A cyclic transfer of len bytes at virt, KSEG0.
static int aic_dma_invalid_data_cyclic(struct aic_dma_param *p, enum dma_transfer_direction dir,
				       void *virt, size_t len)
{
	struct dma_async_tx_descriptor *desc;

	if (dma_param_config(p, dir) < 0)
		return -1;
	desc = dmaengine_prep_dma_cyclic(p->chan, virt_to_phys(virt), len, len, dir, DMA_CTRL_ACK);
	if (!desc) {
		pr_err("AIC: cyclic dma descriptor failed\n");
		return -1;
	}
	desc->callback = NULL;
	desc->callback_param = NULL;
	dmaengine_submit(desc);
	dma_async_issue_pending(p->chan);
	return 0;
}

static void aic_dma_terminate(struct aic_stream *s)
{
	dmaengine_terminate_all(s->dma.chan);
}

// The address the DMA is at, through the Ingenic legacy hook; read twice
// before giving up on one outside [start, start + size).
static dma_addr_t get_dma_addr(struct dma_chan *chan, dma_addr_t start, size_t size,
			       enum dma_transfer_direction dir)
{
	dma_addr_t addr = 0;
	int tries;

	for (tries = 0; tries < 2; tries++) {
		addr = chan->device->get_current_trans_addr(chan, NULL, NULL, dir);
		if (addr >= start && addr < start + size)
			return addr;
	}
	printk(KERN_WARNING "AIC: dma address %#x outside %#x to %#x\n",
	       addr, start, start + size);
	return start;
}

static void *m_dma_alloc_coherent(size_t size)
{
	dma_addr_t handle;
	void *mem = dma_alloc_coherent(NULL, size, &handle, GFP_KERNEL);

	if (!mem) {
		pr_err("AIC: no coherent memory for %zu bytes\n", size);
		return NULL;
	}
	return (void *)CKSEG0ADDR(mem);
}

static void m_dma_free_coherent(void *virt, size_t size)
{
	dma_free_coherent(NULL, size, (void *)CKSEG1ADDR(virt), virt_to_phys(virt));
}

// --- playback timer and capture thread --------------------------------------

static void readout_print(struct work_struct *work)
{
	struct aic_stream *s = container_of(work, struct aic_stream, readout_work);

	pr_info("AIC: playback start prepare 0 trigger %lld work %lld enable %lld report %lld hdelta %ld limit %ld moved %u of %u base %lu to %lu interrupt %lu state %d\n",
		s->shown.trigger, s->shown.work, s->shown.enable, s->shown.report, s->shown.hdelta, s->shown.limit,
		s->shown.moved, s->shown.period, s->shown.base, s->shown.base_after, s->shown.interrupt, s->shown.state);
}

static void aic_period_report(struct aic_stream *s)
{
	struct snd_pcm_runtime *rt = s->substream->runtime;

	if (!s->readout) {
		snd_pcm_period_elapsed(s->substream);
		return;
	}
	s->readout = 0;
	s->shown.report = ktime_ms_delta(ktime_get(), s->t_prepare);
	s->shown.trigger = ktime_ms_delta(s->t_trigger, s->t_prepare);
	s->shown.work = ktime_ms_delta(s->t_work, s->t_prepare);
	s->shown.enable = ktime_ms_delta(s->t_enable, s->t_prepare);
	s->shown.hdelta = (long)(jiffies - rt->hw_ptr_jiffies);
	s->shown.limit = (long)(rt->hw_ptr_buffer_jiffies / 2 + 1);
	s->shown.moved = s->moved;
	s->shown.period = s->period_bytes;
	s->shown.base = rt->hw_ptr_base;
	s->shown.interrupt = rt->hw_ptr_interrupt;
	snd_pcm_period_elapsed(s->substream);
	s->shown.base_after = rt->hw_ptr_base;
	s->shown.state = (int)rt->status->state;
	schedule_work(&s->readout_work);
}

static enum hrtimer_restart aic_hrtimer_callback(struct hrtimer *timer)
{
	struct aic_stream *s = &aic_dev.playback;
	dma_addr_t phys = virt_to_phys(s->dma_area);
	u32 old = s->dma_pos, pos, delta;
	bool crossed;

	hrtimer_forward(timer, hrtimer_get_expires(timer), ns_to_ktime(s->period_ns));
	pos = get_dma_addr(s->dma.chan, phys, s->dma_range, DMA_MEM_TO_DEV) - phys;
	if (pos == old)
		return HRTIMER_RESTART;
	s->dma_pos = pos;
	delta = (pos + s->buf_bytes - old) % s->buf_bytes;
	s->moved += delta;
	s->part += delta;
	crossed = s->part >= s->period_bytes;
	if (crossed)
		s->part %= s->period_bytes;
	if (!pos) {
		if (crossed)
			aic_period_report(s);
		return HRTIMER_RESTART;
	}
	if ((int)old < (int)pos) {
		memset(s->dma_area + old, 0, pos - old);
		dma_cache_sync(NULL, s->dma_area + old, pos - old, DMA_TO_DEVICE);
	} else {
		memset(s->dma_area + old, 0, s->buf_bytes - old);
		dma_cache_sync(NULL, s->dma_area + old, s->buf_bytes - old, DMA_TO_DEVICE);
		memset(s->dma_area, 0, pos);
		dma_cache_sync(NULL, s->dma_area, pos, DMA_TO_DEVICE);
	}
	if (crossed)
		aic_period_report(s);
	return HRTIMER_RESTART;
}

static void do_memcpy(void *dst, void *src, size_t n)
{
	dma_cache_sync(NULL, src, n, DMA_FROM_DEVICE);
	memcpy(dst, src, n);
}

// Moves at most AIC_CAPTURE_CHUNK bytes per round from the DMA buffer to
// the runtime buffer, keeping one burst back; sleeps a timer period when a
// round comes up short. A DMA that catches up with the read position
// moves it to the burst after the DMA's.
static int capture_dma_copy_thread(void *data)
{
	struct aic_stream *s = data;
	u32 buf_bytes = s->dma_range;
	u32 sleep_us = s->period_ns / 1000;
	u32 chunk, left, copied, hw, delta, n, end, size;
	dma_addr_t phys;
	void *dst;

	s->copy_pos = 0;
	s->exited = 0;
	while (!s->stop) {
		mutex_lock(&s->mutex);
		chunk = min_t(int, buf_bytes - s->copy_pos, AIC_CAPTURE_CHUNK);
		dst = s->area + s->copy_pos;
		left = chunk;
		copied = 0;
		while (left) {
			phys = virt_to_phys(s->dma_area);
			size = s->buf_bytes;
			hw = get_dma_addr(s->dma.chan, phys, size, DMA_DEV_TO_MEM) - phys;
			delta = (size - s->dma_pos + hw) % size;
			s->dma_pos = hw;
			s->avail += delta;
			if (s->avail > size - s->burst) {
				s->read_pos = (((s->burst - 1 + hw) & -s->burst) + s->burst) % size;
				s->avail = size - (size - hw + s->read_pos) % size;
			}
			if (s->avail <= s->burst)
				break;
			n = min(s->avail - s->burst, left);
			end = s->read_pos + n;
			size = s->buf_bytes;
			if (end > size) {
				do_memcpy(dst, s->dma_area + s->read_pos, size - s->read_pos);
				do_memcpy(dst + size - s->read_pos, s->dma_area, n - (size - s->read_pos));
			} else {
				do_memcpy(dst, s->dma_area + s->read_pos, n);
			}
			copied += n;
			dma_cache_sync(NULL, dst, n, DMA_TO_DEVICE);
			s->read_pos = end % size;
			dst += n;
			left -= n;
			s->avail -= n;
		}
		s->copy_pos += copied;
		if (s->copy_pos >= buf_bytes)
			s->copy_pos = 0;
		if (copied)
			snd_pcm_period_elapsed(s->substream);
		mutex_unlock(&s->mutex);
		if (copied != chunk)
			usleep_range(sleep_us, sleep_us);
	}
	s->exited = 1;
	return 0;
}

static void aic_cb_terminate(void)
{
	aic_dma_terminate(&aic_dev.playback);
}

static void aic_cb_tdms(bool on)
{
	aic_update(AICCR, AICCR_TDMS, on ? AICCR_TDMS : 0);
}

static void aic_cb_erpl(bool on)
{
	aic_update(AICCR, AICCR_ERPL, on ? AICCR_ERPL : 0);
}

static void aic_cb_enb(bool on)
{
	if (on)
		aic_enable();
	else
		aic_disable();
}

static void aic_cb_flush(void)
{
	aic_update(AICCR, AICCR_TFLUSH, AICCR_TFLUSH);
}

static u32 aic_cb_aicsr(void)
{
	return aic_read(AICSR);
}

static u32 aic_cb_aicfr(void)
{
	return aic_read(AICFR);
}

static void aic_cb_udelay(u32 us)
{
	udelay(us);
}

static void aic_cb_usleep(u32 min, u32 max)
{
	usleep_range(min, max);
}

static void aic_cb_lock(void)
{
	mutex_lock(&aic_dev.mutex);
}

static void aic_cb_unlock(void)
{
	mutex_unlock(&aic_dev.mutex);
}

static void aic_cb_timer_stop(void)
{
	hrtimer_cancel(&aic_dev.playback.timer);
}

#ifdef AIC_CODEC_OPS
static u32 aic_tx_drain(bool flush)
{
	u64 t0 = local_clock_us();
	u32 sr;

	while (AICSR_TFL(sr = aic_read(AICSR)) && local_clock_us() - t0 < AIC_DRAIN_US) {
		if (flush)
			aic_update(AICCR, AICCR_TFLUSH, AICCR_TFLUSH);
		usleep_range(1000, 1200);
	}
	return sr;
}

static u32 aic_cb_dtc(void)
{
	struct dma_chan *chan = aic_dev.playback.dma.chan;

	return chan ? ingenic_dma_read_dtc(chan) : 0;
}

static int aic_cb_submit(void)
{
	struct aic_stream *s = &aic_dev.playback;

	if (aic_dma_submit_cyclic(s, DMA_MEM_TO_DEV))
		return -EIO;
	s->moved = 0;
	s->part = 0;
	s->dma_pos = 0;
	s->readout = !!(debug & 8);
	hrtimer_forward_now(&s->timer, ns_to_ktime(s->period_ns));
	hrtimer_start_expires(&s->timer, HRTIMER_MODE_ABS);
	return 0;
}

static void aic_cb_resumed(void)
{
	struct aic_stream *s = &aic_dev.playback;

	s->t_enable = ktime_get();
	s->started = 1;
	s->lingering = 0;
}

static void aic_cb_stopped(bool report)
{
	struct aic_stream *s = &aic_dev.playback;
	struct snd_pcm_runtime *rt = s->substream ? s->substream->runtime : NULL;
	unsigned long base = 0;

	s->dma_pos = 0;
	if (aic_seq.rec && rt) {
		base = rt->hw_ptr_base;
		aic_seq_mark(AIC_TP_REPORT, report, (u32)(jiffies - rt->hw_ptr_jiffies),
			     (u32)(rt->hw_ptr_buffer_jiffies / 2 + 1));
	}
	if (report)
		snd_pcm_period_elapsed(s->substream);
	if (aic_seq.rec && rt)
		aic_seq_mark(AIC_TP_BASE, report, base, rt->hw_ptr_base);
	s->started = 0;
	aic_dev.inited &= ~BIT(0);
}

static bool aic_cb_forced(void)
{
	return atomic_xchg(&aic_force, 0);
}

static void aic_cb_note(int what, u32 sr, u64 us)
{
	switch (what) {
	case AIC_DR_RESUMED:
		aic_tr("fifo drain %llu us, tfl %u", us, AICSR_TFL(sr));
		break;
	case AIC_DR_TIMEOUT:
		pr_err("AIC: fifo drain timeout, tfl %u after %llu us\n", AICSR_TFL(sr), us);
		aic_tr("fifo drain timeout");
		break;
	case AIC_DR_FORCED:
		pr_err("AIC: forced fallback\n");
		break;
	case AIC_DR_NO_SUBMIT:
		pr_err("AIC: resume submit failed\n");
		aic_tr("resume submit failed");
		break;
	case AIC_DR_STOP_FULL:
		pr_err("AIC: tx fifo not empty at stop: %x\n", aic_read(AICSR));
		break;
	case AIC_DR_INV_START_FULL:
		pr_err("AIC: tx fifo not empty at invalid data start: %x\n", aic_read(AICSR));
		break;
	case AIC_DR_INV_STOP_FULL:
		pr_err("AIC: tx fifo not empty at invalid data stop: %x\n", aic_read(AICSR));
		break;
	}
}

static const struct aic_dr_cb aic_dr_kcb = {
	.terminate = aic_cb_terminate,
	.tdms = aic_cb_tdms,
	.erpl = aic_cb_erpl,
	.enb = aic_cb_enb,
	.slave_stop = aic_slave_stop,
	.flush = aic_cb_flush,
	.aicsr = aic_cb_aicsr,
	.aicfr = aic_cb_aicfr,
	.dtc = aic_cb_dtc,
	.delay = aic_cb_udelay,
	.sleep = aic_cb_usleep,
	.clock = local_clock_us,
	.lock = aic_cb_lock,
	.unlock = aic_cb_unlock,
	.timer_stop = aic_cb_timer_stop,
	.submit = aic_cb_submit,
	.resumed = aic_cb_resumed,
	.stopped = aic_cb_stopped,
	.forced = aic_cb_forced,
	.note = aic_cb_note,
};

static int __playback_start(struct aic_stream *s)
{
	u64 t;
	u32 sr;

	aic_slave_start();
	if (aic_init_common_setting(s)) {
		aic_slave_stop();
		snd_pcm_stop_xrun(s->substream);
		return -EIO;
	}
	aic_init_playback_setting(s);
	aic_slave_stop();
	if (aic_dma_submit_cyclic(&aic_dev.playback, DMA_MEM_TO_DEV)) {
		snd_pcm_stop_xrun(s->substream);
		return -EIO;
	}
	s->moved = 0;
	s->part = 0;
	s->readout = !!(debug & 8);
	hrtimer_forward_now(&aic_dev.playback.timer, ns_to_ktime(aic_dev.playback.period_ns));
	hrtimer_start_expires(&aic_dev.playback.timer, HRTIMER_MODE_ABS);
	mutex_lock(&aic_dev.mutex);
	t = local_clock_us();
	sr = aic_tx_drain(true);
	if (aic_seq.rec)
		aic_seq_mark(AIC_TP_START, local_clock_us() - t, sr, aic_cb_dtc());
	if (AICSR_TFL(sr))
		pr_err("AIC: tx fifo not empty at start: %x\n", aic_read(AICSR));
	aic_update(AICCR, AICCR_TDMS, AICCR_TDMS);
	aic_update(AICCR, AICCR_ERPL, AICCR_ERPL);
	aic_enable();
	s->t_enable = ktime_get();
	s->started = 1;
	mutex_unlock(&aic_dev.mutex);
	aic_slave_start();
	return 0;
}

static void __playback_stop(struct aic_stream *s, bool fallback)
{
	aic_dr_stop(&aic_dr_kcb, &aic_seq, fallback);
}

static void aic_invariant(const char *where)
{
	int want;

	mutex_lock(&aic_dev.mutex);
	want = !!aic_dev.playback.started + !!aic_dev.capture.started + !!aic_dev.playback.lingering;
	if (!aic_invalid && aic_dev.enable_cnt != want)
		pr_err("AIC: after %s enable_cnt %d, want %d (playback %d, capture %d, lingering %d)\n", where,
		       aic_dev.enable_cnt, want, aic_dev.playback.started, aic_dev.capture.started,
		       aic_dev.playback.lingering);
	mutex_unlock(&aic_dev.mutex);
}

static int aic_live_pos(u32 *at_out, struct aic_stream *s)
{
	dma_addr_t base = virt_to_phys(s->dma_area), at;
	int n;

	for (n = 0; n < 2; n++) {
		at = s->dma.chan->device->get_current_trans_addr(s->dma.chan, NULL, NULL, DMA_MEM_TO_DEV);
		if (at >= base && at < base + s->dma_range) {
			*at_out = at - base;
			return 0;
		}
	}
	return -EIO;
}

static u32 aic_ahead(struct aic_stream *s, u32 from, u32 to)
{
	return (to + s->buf_bytes - from) % s->buf_bytes;
}

static void aic_ring_fill(u8 *ring, struct aic_stream *s, u32 at, u32 len, int byte)
{
	u32 head = s->buf_bytes - at;

	if (head > len)
		head = len;
	memset(ring + at, byte, head);
	if (len > head)
		memset(ring, byte, len - head);
}

static void aic_alias_check(struct aic_stream *s, u32 at)
{
	u32 i, off, diff = 0;

	if (!(READ_ONCE(aic_trace) & 1))
		return;
	for (i = 0; i < 64; i++) {
		off = (at + i * 4) % s->buf_bytes;
		diff += *(u32 *)((u8 *)s->dma_area + off) != *(u32 *)((u8 *)CKSEG1ADDR(s->dma_area) + off);
	}
	aic_tr("alias diff %u of 64", diff);
}

static bool aic_ring_zero_at(u8 *ring, struct aic_stream *s, u32 at)
{
	u32 k;

	for (k = 0; k < s->frame_bytes; k++)
		if (ring[(at + k) % s->buf_bytes])
			return false;
	return true;
}

static u32 aic_lead_bytes(struct aic_stream *s)
{
	u32 burst = s->dma.burst ? s->dma.burst : s->frame_bytes;
	u32 ms = DIV_ROUND_UP(aic_dev.rate, 1000) * s->frame_bytes;

	return roundup(max(burst, ms), burst);
}

static u32 aic_bytes_ms(struct aic_stream *s, u32 bytes)
{
	u32 per_ms = max_t(u32, 1, aic_dev.rate / 1000 * s->frame_bytes);

	return DIV_ROUND_UP(bytes, per_ms);
}

static bool aic_wait_past(struct aic_stream *s, u32 start, u32 len, u32 ms)
{
	u32 now, t;

	for (t = 0; t <= ms; t++) {
		if (!aic_live_pos(&now, s)) {
			now = aic_ahead(s, start, now);
			if (now >= len && now < s->buf_bytes / 2)
				return true;
		}
		usleep_range(1000, 1200);
	}
	return false;
}

static void aic_scale_frame(struct aic_stream *s, u8 *frame, u32 num, u32 den)
{
	u32 k;

	if (s->format == SNDRV_PCM_FORMAT_S16_LE) {
		for (k = 0; k + 2 <= s->frame_bytes; k += 2) {
			s16 *v = (s16 *)(frame + k);

			*v = (s16)div_s64((s64)*v * num, den);
		}
		return;
	}
	for (k = 0; k + 4 <= s->frame_bytes; k += 4) {
		u32 *w = (u32 *)(frame + k);
		s32 v = sign_extend32(*w, 23);

		*w = (u32)div_s64((s64)v * num, den) & 0xffffff;
	}
}

static void aic_pcm_stop_ring(struct aic_stream *s)
{
	u8 *ring = (u8 *)CKSEG1ADDR(s->dma_area);
	u32 fb = s->frame_bytes, size = s->buf_bytes, pos, now, lead, fade, n, i, start;
	int ms = clamp(READ_ONCE(fade_ms), 0, AIC_FADE_MS_MAX);

	if (!fb || !size)
		return;
	if (aic_live_pos(&pos, s)) {
		aic_tr("pos unknown");
		aic_ring_fill(ring, s, 0, size, 0);
		return;
	}
	pos = roundup(pos, fb) % size;
	lead = aic_lead_bytes(s);
	n = aic_dev.rate / 1000 * ms;
	fade = n * fb;
	if (lead + fade >= size / 2) {
		n = 0;
		fade = 0;
	}
	start = (pos + lead) % size;
	aic_alias_check(s, start);
	if (!aic_live_pos(&now, s) && aic_ahead(s, pos, now) >= lead && aic_ahead(s, pos, now) < size / 2) {
		aic_tr("fade late");
		aic_ring_fill(ring, s, 0, size, 0);
		return;
	}
	for (i = 0; i < n; i++)
		aic_scale_frame(s, ring + (start + i * fb) % size, n - 1 - i, n);
	if (n && !aic_live_pos(&now, s) && aic_ahead(s, pos, now) >= lead && aic_ahead(s, pos, now) < size / 2)
		aic_tr("fade overrun");
	aic_ring_fill(ring, s, (start + fade) % size, size - lead - fade, 0);
	aic_tr("fade lead %u frames, late %u", lead / fb, aic_live_pos(&now, s) ? 0 : aic_ahead(s, pos, now) / fb);
	if (!aic_wait_past(s, pos, lead + fade, aic_bytes_ms(s, lead + fade) + 2))
		aic_tr("fade wait timeout");
	aic_ring_fill(ring, s, pos, lead, 0);
	aic_tr("fill check %s", aic_ring_zero_at(ring, s, pos) && aic_ring_zero_at(ring, s, (start + fade) % size) &&
	       aic_ring_zero_at(ring, s, (pos + size - fb) % size) ? "ok" : "bad");
}

static void aic_dop_frame(struct aic_stream *s, u8 *ring, u32 at, u8 mark)
{
	u32 k;

	for (k = 0; k + 4 <= s->frame_bytes; k += 4)
		*(u32 *)(ring + (at + k) % s->buf_bytes) = (u32)mark << 16 | AIC_DOP_IDLE;
}

static u8 aic_dop_next(u8 *ring, struct aic_stream *s, u32 prev, bool *ring_src)
{
	u8 m = ring[(prev + 2) % s->buf_bytes];

	*ring_src = true;
	if (m == AIC_DOP_MARK_EVEN)
		return AIC_DOP_MARK_ODD;
	if (m == AIC_DOP_MARK_ODD)
		return AIC_DOP_MARK_EVEN;
	*ring_src = false;
	return ((prev / s->frame_bytes + 1) % (s->buf_bytes / s->frame_bytes)) & 1 ? AIC_DOP_MARK_ODD : AIC_DOP_MARK_EVEN;
}

static void aic_dop_run(u8 *ring, struct aic_stream *s, u32 at, u32 count, u8 mark)
{
	u32 k;

	for (k = 0; k < count; k++) {
		aic_dop_frame(s, ring, (at + k * s->frame_bytes) % s->buf_bytes, mark);
		mark = mark == AIC_DOP_MARK_EVEN ? AIC_DOP_MARK_ODD : AIC_DOP_MARK_EVEN;
	}
}

static void aic_dop_stop_ring(struct aic_stream *s)
{
	u8 *ring = (u8 *)CKSEG1ADDR(s->dma_area);
	u32 fb = s->frame_bytes, size = s->buf_bytes, pos, lead, start, frames, i;
	bool src;
	u8 mark;

	if (!fb || !size || s->format != SNDRV_PCM_FORMAT_S24_LE)
		return;
	if (aic_live_pos(&pos, s)) {
		aic_tr("pos unknown");
		for (i = 0; i < size / fb; i++)
			aic_dop_frame(s, ring, i * fb, i & 1 ? AIC_DOP_MARK_ODD : AIC_DOP_MARK_EVEN);
		return;
	}
	pos = roundup(pos, fb) % size;
	lead = aic_lead_bytes(s);
	if (lead >= size / 2)
		lead = 0;
	start = (pos + lead) % size;
	aic_alias_check(s, start);
	frames = (size - lead) / fb;
	mark = aic_dop_next(ring, s, (start + size - fb) % size, &src);
	aic_dop_run(ring, s, start, frames, mark);
	aic_tr("dop fill %u phase %#x src %s", frames, mark, src ? "ring" : "parity");
	if (!lead)
		return;
	if (!aic_wait_past(s, pos, lead, aic_bytes_ms(s, lead) + 2))
		aic_tr("dop wait timeout");
	mark = aic_dop_next(ring, s, (pos + size - fb) % size, &src);
	aic_dop_run(ring, s, pos, lead / fb, mark);
	aic_tr("dop lead %u", lead / fb);
}

static void __aic_linger_end(struct aic_stream *s, const struct aic_codec_ops *ops, bool fallback)
{
	if (!s->lingering)
		return;
	if (ops)
		ops->quiet();
	__playback_stop(s, fallback);
	mutex_lock(&aic_dev.mutex);
	s->lingering = 0;
	mutex_unlock(&aic_dev.mutex);
	xchg(&s->stop_cmd, 0);
	aic_tr("end");
	aic_invariant("linger end");
}

static bool aic_resume(struct aic_stream *s)
{
	return aic_dr_resume(&aic_dr_kcb, &aic_seq);
}

static int aic_ops_start(struct aic_stream *s)
{
	const struct aic_codec_ops *ops;
	int ret = 0;

	mutex_lock(&s->mutex);
	aic_seq_open(AIC_TR_START);
	ops = READ_ONCE(aic_ops);
	if (!(s->lingering && ops && aic_resume(s))) {
		__aic_linger_end(s, ops, true);
		ret = __playback_start(s);
	} else {
		aic_tr("resume");
	}
	if (!ret && ops) {
		ops->clock_on();
		ops->wake();
		ops->unmute();
	}
	aic_invariant("start");
	aic_seq_close();
	mutex_unlock(&s->mutex);
	return ret;
}

static void aic_ops_stop(struct aic_stream *s, int cmd)
{
	const struct aic_codec_ops *ops;
	bool pcm;

	mutex_lock(&s->mutex);
	aic_seq_open(AIC_TR_STOP);
	ops = READ_ONCE(aic_ops);
	if (!ops) {
		__playback_stop(s, false);
		goto out;
	}
	hrtimer_cancel(&aic_dev.playback.timer);
	if (cmd != SNDRV_PCM_TRIGGER_STOP + 1) {
		if (!ops->linger_ok())
			aic_dop_stop_ring(s);
		ops->quiet();
		__playback_stop(s, false);
		goto out;
	}
	pcm = ops->linger_ok();
	if (!pcm) {
		aic_dop_stop_ring(s);
		ops->quiet();
		__playback_stop(s, false);
		goto out;
	}
	aic_pcm_stop_ring(s);
	if (aic_silence) {
		aic_dma_terminate(&aic_dev.playback);
		aic_dma_invalid_data_cyclic(&s->dma, DMA_MEM_TO_DEV, aic_silence, AIC_SILENCE_BYTES);
	}
	if (aic_silence && READ_ONCE(linger)) {
		ops->mute();
		mutex_lock(&aic_dev.mutex);
		s->part = 0;
		s->moved = 0;
		s->dma_pos = 0;
		snd_pcm_period_elapsed(s->substream);
		s->started = 0;
		s->lingering = 1;
		mutex_unlock(&aic_dev.mutex);
		aic_tr("linger");
	} else {
		ops->quiet();
		__playback_stop(s, false);
	}
out:
	aic_invariant("stop");
	aic_seq_close();
	mutex_unlock(&s->mutex);
}

static void aic_linger_end(void)
{
	struct aic_stream *s = &aic_dev.playback;

	mutex_lock(&s->mutex);
	aic_seq_open(AIC_TR_END);
	__aic_linger_end(s, READ_ONCE(aic_ops), false);
	aic_seq_close();
	mutex_unlock(&s->mutex);
}

void aic_codec_ops_set(const struct aic_codec_ops *ops)
{
	struct aic_stream *s = &aic_dev.playback;

	if (!ops && aic_dev.wq)
		flush_workqueue(aic_dev.wq);
	mutex_lock(&s->mutex);
	aic_seq_open(AIC_TR_OPS);
	if (!ops)
		__aic_linger_end(s, READ_ONCE(aic_ops), false);
	WRITE_ONCE(aic_ops, ops);
	aic_seq_close();
	mutex_unlock(&s->mutex);
}
EXPORT_SYMBOL(aic_codec_ops_set);

void aic_mclk_hold(void)
{
	mutex_lock(&aic_dev.mutex);
	aic_dev.mclk_hold = 1;
	aic_dev.mclk_parked = 0;
	gpio_set_func(PIN_TX_MCLK, GPIO_FUNC_0);
	mutex_unlock(&aic_dev.mutex);
	aic_tr("mclk hold");
}
EXPORT_SYMBOL(aic_mclk_hold);

int aic_mclk_park(bool trylock)
{
	if (!trylock)
		mutex_lock(&aic_dev.mutex);
	else if (!mutex_trylock(&aic_dev.mutex))
		return -EBUSY;
	aic_dev.mclk_hold = 0;
	if ((gpio_status >> (PIN_TX_MCLK % 32)) & 1)
		gpio_direction_output(PIN_TX_MCLK, 0);
	aic_dev.mclk_parked = 1;
	mutex_unlock(&aic_dev.mutex);
	aic_tr("mclk park");
	return 0;
}
EXPORT_SYMBOL(aic_mclk_park);

int aic_mclk_state(void)
{
	int st;

	mutex_lock(&aic_dev.mutex);
	st = !!aic_dev.mclk_hold | !!aic_dev.mclk_parked << 1;
	mutex_unlock(&aic_dev.mutex);
	return st;
}
EXPORT_SYMBOL(aic_mclk_state);

static void aic_inv_start(void)
{
	aic_seq_open(AIC_TR_INV_START);
	if (aic_seq.g != &aic_dr_order[0])
		aic_dr_inv_start(&aic_dr_kcb, &aic_seq);
	else
		aic_hal_start_playback();
	aic_seq_close();
}

static void aic_inv_stop(void)
{
	aic_seq_open(AIC_TR_INV_STOP);
	if (aic_seq.g != &aic_dr_order[0])
		aic_dr_inv_stop(&aic_dr_kcb, &aic_seq);
	else
		aic_stop_playback();
	aic_seq_close();
}
#else
static int playback_start(struct aic_stream *s)
{
	mutex_lock(&s->mutex);
	aic_slave_start();
	if (aic_init_common_setting(s)) {
		aic_slave_stop();
		mutex_unlock(&s->mutex);
		snd_pcm_stop_xrun(s->substream);
		return -EIO;
	}
	aic_init_playback_setting(s);
	aic_slave_stop();
	if (aic_dma_submit_cyclic(&aic_dev.playback, DMA_MEM_TO_DEV)) {
		mutex_unlock(&s->mutex);
		snd_pcm_stop_xrun(s->substream);
		return -EIO;
	}
	s->moved = 0;
	s->part = 0;
	s->readout = !!(debug & 8);
	hrtimer_forward_now(&aic_dev.playback.timer, ns_to_ktime(aic_dev.playback.period_ns));
	hrtimer_start_expires(&aic_dev.playback.timer, HRTIMER_MODE_ABS);
	mutex_lock(&aic_dev.mutex);
	aic_hal_start_playback();
	s->t_enable = ktime_get();
	s->started = 1;
	mutex_unlock(&aic_dev.mutex);
	aic_slave_start();
	mutex_unlock(&s->mutex);
	return 0;
}

static void aic_v1_stopped(bool report)
{
	struct aic_stream *s = &aic_dev.playback;

	s->dma_pos = 0;
	if (report)
		snd_pcm_period_elapsed(s->substream);
	s->started = 0;
	aic_dev.inited &= ~BIT(0);
}

static void aic_v1_note(int what, u32 sr, u64 us)
{
	if (what == AIC_DR_STOP_FULL)
		pr_err("AIC: tx fifo not drained: level %u after %llu us\n", AICSR_TFL(sr), us);
}

static const struct aic_dr_cb aic_dr_vcb = {
	.terminate = aic_cb_terminate,
	.tdms = aic_cb_tdms,
	.erpl = aic_cb_erpl,
	.enb = aic_cb_enb,
	.slave_stop = aic_slave_stop,
	.flush = aic_cb_flush,
	.aicsr = aic_cb_aicsr,
	.aicfr = aic_cb_aicfr,
	.delay = aic_cb_udelay,
	.sleep = aic_cb_usleep,
	.clock = local_clock_us,
	.lock = aic_cb_lock,
	.unlock = aic_cb_unlock,
	.timer_stop = aic_cb_timer_stop,
	.stopped = aic_v1_stopped,
	.note = aic_v1_note,
};

static void playback_stop(struct aic_stream *s)
{
	struct aic_dr_run r = { .g = &aic_dr_order[AIC_DR_SLAVE] };

	mutex_lock(&s->mutex);
	aic_dr_stop(&aic_dr_vcb, &r, false);
	mutex_unlock(&s->mutex);
}

#endif

static int capture_start(struct aic_stream *s)
{
	struct task_struct *t;

	mutex_lock(&s->mutex);
#ifdef AIC_CODEC_OPS
	aic_linger_end();
#endif
	mutex_lock(&aic_dev.mutex);
	aic_enable();
	s->started = 1;
	aic_update(AICCR, AICCR_RFLUSH, AICCR_RFLUSH);
	aic_update(AICCR, AICCR_EREC, AICCR_EREC);
	{
		u64 t0 = local_clock_us();

		while (!AICSR_RFL(aic_read(AICSR))) {
			if (local_clock_us() - t0 < 10001)
				continue;
			if (!AICSR_RFL(aic_read(AICSR)))
				printk("AIC: rx fifo still empty after 10 ms: %x\n", aic_read(AICSR));
		}
	}
	aic_update(AICCR, AICCR_RDMS, AICCR_RDMS);
	mutex_unlock(&aic_dev.mutex);
	if (aic_dma_submit_cyclic(&aic_dev.capture, DMA_DEV_TO_MEM)) {
		mutex_lock(&aic_dev.mutex);
		aic_update(AICCR, AICCR_RDMS, 0);
		aic_update(AICCR, AICCR_EREC, 0);
		aic_update(AICCR, AICCR_RFLUSH, AICCR_RFLUSH);
		aic_disable();
		s->started = 0;
		mutex_unlock(&aic_dev.mutex);
		mutex_unlock(&s->mutex);
		snd_pcm_stop_xrun(s->substream);
		return -EIO;
	}
	aic_dev.capture.exited = 1;
	t = kthread_create(capture_dma_copy_thread, &aic_dev.capture, "capture_dma_copy");
	aic_dev.capture.thread = t;
	if (t && !IS_ERR(t))
		wake_up_process(t);
	mutex_unlock(&s->mutex);
	return 0;
}

static void capture_stop(struct aic_stream *s)
{
	s->stop = 1;
	while (!aic_dev.capture.exited)
		usleep_range(300, 300);
	aic_dev.capture.thread = NULL;
	mutex_lock(&s->mutex);
	aic_dma_terminate(&aic_dev.capture);
	mutex_lock(&aic_dev.mutex);
	aic_update(AICCR, AICCR_RDMS, 0);
	aic_update(AICCR, AICCR_EREC, 0);
	aic_update(AICCR, AICCR_RFLUSH, AICCR_RFLUSH);
	aic_disable();
	s->started = 0;
	mutex_unlock(&aic_dev.mutex);
	mutex_unlock(&s->mutex);
}

static void stream_work(struct work_struct *work)
{
	struct aic_stream *s = container_of(work, struct aic_stream, work);
	bool playback = s == &aic_dev.playback;
	const char *action = "none";
	int running, started;
	u32 seq, seen;
#ifdef AIC_CODEC_OPS
	int cmd = 0;
#endif

	if (playback)
		s->t_work = ktime_get();
	if (debug & 2)
		msleep(100);
	seq = READ_ONCE(s->stop_seq);
	if (debug & 4)
		msleep(100);
	running = READ_ONCE(s->running);
#ifdef AIC_CODEC_OPS
	if (playback)
		cmd = xchg(&s->stop_cmd, 0);
#endif
	seen = s->seen;
	started = s->started;
	s->seen = seq;
	if (started && (!running || seq != seen)) {
		if (playback)
#ifdef AIC_CODEC_OPS
			aic_ops_stop(s, cmd);
#else
			playback_stop(s);
#endif
		else
			capture_stop(s);
		action = "stop";
	}
	if (running && !s->started) {
#ifdef AIC_CODEC_OPS
		if (playback ? aic_ops_start(s) : capture_start(s))
#else
		if (playback ? playback_start(s) : capture_start(s))
#endif
			action = "start failed";
		if (s->started)
			action = started ? "stop, start" : "start";
	}
	if (debug & 1)
		pr_info("AIC: %s seq %u seen %u running %d started %d %s count %d\n",
			playback ? "playback" : "capture", seq, seen, running, started, action,
			aic_dev.enable_cnt);
}

// --- DAI --------------------------------------------------------------------

static int aic_set_sysclk(struct snd_soc_dai *dai, int clk_id, unsigned int freq, int dir)
{
	aic_dev.sysclk_id = clk_id;
	aic_dev.sysclk_freq = freq;
	aic_dev.sysclk_dir = dir;
	if (clk_id == AIC_SYSCLK_MCLK_ON)
		aic_dev.mclk_en = 1;
	else if (clk_id == AIC_SYSCLK_MCLK_OFF)
		aic_dev.mclk_en = 0;
	return 0;
}

static int aic_set_dai_fmt(struct snd_soc_dai *dai, unsigned int fmt)
{
	switch (fmt & SND_SOC_DAIFMT_FORMAT_MASK) {
	case SND_SOC_DAIFMT_I2S:
		aic_dev.left_justified = 0;
		break;
	case SND_SOC_DAIFMT_LEFT_J:
		aic_dev.left_justified = 1;
		break;
	default:
		pr_err("AIC: dai format %#x not supported\n", fmt & SND_SOC_DAIFMT_FORMAT_MASK);
		return -EINVAL;
	}
	switch (fmt & SND_SOC_DAIFMT_MASTER_MASK) {
	case SND_SOC_DAIFMT_CBM_CFM:
		aic_dev.master = 0;
		break;
	case SND_SOC_DAIFMT_CBS_CFS:
		aic_dev.master = 1;
		break;
	default:
		pr_err("AIC: clock master %#x not supported\n", fmt & SND_SOC_DAIFMT_MASTER_MASK);
		return -EINVAL;
	}
	return 0;
}

// MCLK when the sound card set none: 768, 512, 384 or 256 times the rate.
static u32 aic_default_mclk(u32 rate)
{
	if (rate <= 16000)
		return rate * 768;
	if (rate <= 24000)
		return rate * 512;
	if (rate <= 32000)
		return rate * 384;
	return rate * 256;
}

static int aic_request_tx_pins(void)
{
	if (m_gpio_request(PIN_TX_MCLK, "i2s-tx-mclk", GPIO_OUTPUT0) < 0)
		return -EINVAL;
	if (m_gpio_request(PIN_TX_BCLK, "i2s-tx-bclk", GPIO_FUNC_0) < 0)
		goto free_mclk;
	if (m_gpio_request(PIN_TX_LRCLK, "i2s-tx-LR-clk", GPIO_FUNC_0) < 0)
		goto free_bclk;
	if (m_gpio_request(PIN_TX_DATA, "i2s-tx-data-out", GPIO_FUNC_0) < 0)
		goto free_lrclk;
	return 0;

free_lrclk:
	m_gpio_free(PIN_TX_LRCLK);
free_bclk:
	m_gpio_free(PIN_TX_BCLK);
free_mclk:
	m_gpio_free(PIN_TX_MCLK);
	return -EINVAL;
}

// Capture pins by aic_select_clk: 2 the transmit clocks, 1 the transmit
// MCLK with the receive clocks, 0 the receive clocks; then the data pin.
static int aic_request_rx_pins(void)
{
	int sel = aic_select_clk;

	if (sel == 2) {
		if (m_gpio_request(PIN_TX_MCLK, "i2s-tx-mclk", GPIO_OUTPUT0) < 0)
			return -EINVAL;
		if (m_gpio_request(PIN_TX_BCLK, "i2s-tx-bclk", GPIO_FUNC_0) < 0 ||
		    m_gpio_request(PIN_TX_LRCLK, "i2s-tx-lr_clk", GPIO_FUNC_0) < 0)
			goto fail;
	} else if (sel == 1) {
		if (m_gpio_request(PIN_TX_MCLK, "i2s-tx-mclk", GPIO_OUTPUT0) < 0)
			return -EINVAL;
		if (m_gpio_request(PIN_RX_BCLK, "i2s-rx-bclk", GPIO_FUNC_0) < 0 ||
		    m_gpio_request(PIN_RX_LRCLK, "i2s-rx-LR-clk", GPIO_FUNC_0) < 0)
			goto fail;
	} else if (sel == 0) {
		if (m_gpio_request(PIN_RX_MCLK, "i2s-rx-mclk", GPIO_FUNC_0) < 0)
			return -EINVAL;
		if (m_gpio_request(PIN_RX_BCLK, "i2s-rx-bclk", GPIO_FUNC_0) < 0 ||
		    m_gpio_request(PIN_RX_LRCLK, "i2s-rx-LR-clk", GPIO_FUNC_0) < 0)
			goto fail;
	}
	if (m_gpio_request(PIN_RX_DATA, "i2s-rx-data-in", GPIO_FUNC_0) < 0)
		goto fail;
	return 0;

fail:
	m_gpio_free(PIN_RX_DATA);
	if (sel == 2) {
		m_gpio_free(PIN_TX_MCLK);
		m_gpio_free(PIN_TX_BCLK);
		m_gpio_free(PIN_TX_LRCLK);
	} else if (sel == 1) {
		m_gpio_free(PIN_TX_MCLK);
		m_gpio_free(PIN_RX_BCLK);
		m_gpio_free(PIN_RX_LRCLK);
	} else if (sel == 0) {
		m_gpio_free(PIN_RX_MCLK);
		m_gpio_free(PIN_RX_BCLK);
		m_gpio_free(PIN_RX_LRCLK);
	}
	return -EINVAL;
}

static int aic_hw_params(struct snd_pcm_substream *substream, struct snd_pcm_hw_params *params,
			 struct snd_soc_dai *dai)
{
	bool playback = substream->stream == SNDRV_PCM_STREAM_PLAYBACK;
	const char *const *clks = playback ? aic_tx_clk_table : aic_rx_clk_table;
	struct aic_stream *s = playback ? &aic_dev.playback : &aic_dev.capture;
	u32 rate = params_rate(params);
	u32 mclk, div;
	int i, ret;

	flush_work(&s->work);
#ifdef AIC_CODEC_OPS
	if (!playback)
		flush_work(&aic_dev.playback.work);
	aic_linger_end();
#endif
	mutex_lock(&aic_dev.mutex);
	if (playback && (aic_dev.inited & BIT(0))) {
		pr_err("AIC: playback already set up\n");
		ret = -EBUSY;
		goto out;
	}
	if (!playback && (aic_dev.inited & BIT(1))) {
		pr_err("AIC: capture already set up\n");
		ret = -EBUSY;
		goto out;
	}
	if (aic_dev.inited && rate != aic_dev.rate) {
		pr_err("AIC: rate %u asked, the other stream runs at %u\n", rate, aic_dev.rate);
		ret = -EINVAL;
		goto out;
	}

	s->channels = params_channels(params);
	s->format = params_format(params);
	s->substream = substream;
	aic_dev.rate = rate;
	mclk = aic_dev.sysclk_freq ? aic_dev.sysclk_freq : aic_default_mclk(rate);
	div = (mclk / rate) >> 6;
	if (div & 1)
		div--;
	s->div = div;
	for (i = 0; i < ARRAY_SIZE(aic_tx_clk_table); i++) {
		ret = aic_clk_start(clks[i], mclk);
		if (ret)
			goto out;
	}

	ret = 0;
	if (playback) {
		if (aic_request_tx_pins() < 0)
			ret = -EBUSY;
		else if (aic_dev.mclk_en == 1)
			gpio_set_func(PIN_TX_MCLK, GPIO_FUNC_0);
#ifdef AIC_CODEC_OPS
		if (!ret && aic_dev.mclk_en == 1)
			aic_dev.mclk_parked = 0;
#endif
		goto out;
	}

	if (aic_init_common_setting(s)) {
		ret = -EIO;
		goto out;
	}
	if (aic_request_rx_pins() < 0) {
		ret = -EINVAL;
		goto out;
	}
	if (aic_select_clk && aic_dev.mclk_en == 1)
		gpio_set_func(PIN_TX_MCLK, GPIO_FUNC_0);
	aic_init_capture_setting(s);
out:
	mutex_unlock(&aic_dev.mutex);
	return ret;
}

static int aic_free(struct snd_pcm_substream *substream, struct snd_soc_dai *dai)
{
	mutex_lock(&aic_dev.mutex);
	if (substream->stream == SNDRV_PCM_STREAM_PLAYBACK)
		aic_dev.inited &= ~BIT(0);
	else
		aic_dev.inited &= ~BIT(1);
#ifdef AIC_CODEC_OPS
	if (!aic_dev.mclk_en && !aic_dev.mclk_hold)
#else
	if (!aic_dev.mclk_en)
#endif
		gpio_direction_output(PIN_TX_MCLK, 0);
	mutex_unlock(&aic_dev.mutex);
	return 0;
}

static int aic_trigger(struct snd_pcm_substream *substream, int cmd, struct snd_soc_dai *dai)
{
	struct aic_stream *s = substream->stream == SNDRV_PCM_STREAM_PLAYBACK ?
			       &aic_dev.playback : &aic_dev.capture;

	switch (cmd) {
	case SNDRV_PCM_TRIGGER_START:
	case SNDRV_PCM_TRIGGER_PAUSE_RELEASE:
	case SNDRV_PCM_TRIGGER_RESUME:
		s->t_trigger = ktime_get();
		WRITE_ONCE(s->running, 1);
		break;
	case SNDRV_PCM_TRIGGER_STOP:
	case SNDRV_PCM_TRIGGER_PAUSE_PUSH:
	case SNDRV_PCM_TRIGGER_SUSPEND:
		if (cmd == SNDRV_PCM_TRIGGER_SUSPEND && s == &aic_dev.playback)
			hrtimer_try_to_cancel(&s->timer);
#ifdef AIC_CODEC_OPS
		if (s == &aic_dev.playback)
			WRITE_ONCE(s->stop_cmd, cmd + 1);
#endif
		WRITE_ONCE(s->stop_seq, s->stop_seq + 1);
		WRITE_ONCE(s->running, 0);
		break;
	default:
		return -EINVAL;
	}
	queue_work(aic_dev.wq, &s->work);
	return 0;
}

static int aic_dai_probe(struct snd_soc_dai *dai)
{
	return 0;
}

static int aic_dai_suspend(struct snd_soc_dai *dai)
{
	flush_workqueue(aic_dev.wq);
#ifdef AIC_CODEC_OPS
	aic_linger_end();
#endif
	return 0;
}

static const struct snd_soc_dai_ops aic_dai_ops = {
	.set_sysclk = aic_set_sysclk,
	.set_fmt = aic_set_dai_fmt,
	.hw_params = aic_hw_params,
	.hw_free = aic_free,
	.trigger = aic_trigger,
};

// 8 to 768 kHz without 5512, 11025, 22050 and 64000 Hz.
#define AIC_RATES		0x1feea
#define AIC_FORMATS		(SNDRV_PCM_FMTBIT_S16_LE | SNDRV_PCM_FMTBIT_S24_LE)

static struct snd_soc_dai_driver aic_dai = {
	.probe = aic_dai_probe,
	.suspend = aic_dai_suspend,
	.ops = &aic_dai_ops,
	.playback = {
		.formats = AIC_FORMATS,
		.rates = AIC_RATES,
		.channels_min = 1,
		.channels_max = 2,
	},
	.capture = {
		.formats = AIC_FORMATS,
		.rates = AIC_RATES,
		.channels_min = 1,
		.channels_max = 2,
	},
};

static const struct snd_soc_component_driver aic_component = {
	.name = "ingenic-aic-component",
};

// --- PCM --------------------------------------------------------------------

static const struct snd_pcm_hardware aic_pcm_hardware = {
	.info = SNDRV_PCM_INFO_MMAP | SNDRV_PCM_INFO_MMAP_VALID | SNDRV_PCM_INFO_INTERLEAVED |
		SNDRV_PCM_INFO_PAUSE | SNDRV_PCM_INFO_RESUME | SNDRV_PCM_INFO_BLOCK_TRANSFER,
	.formats = AIC_FORMATS,
	.rates = AIC_RATES,
	.channels_min = 1,
	.channels_max = 2,
	.buffer_bytes_max = AIC_PREALLOC_BYTES,
	.period_bytes_min = 0x100,
	.period_bytes_max = AIC_PREALLOC_BYTES,
	.periods_min = 2,
	.periods_max = AIC_DMA_DESCS,
};

static const struct snd_pcm_hardware aic_capture_hardware = {
	.info = SNDRV_PCM_INFO_MMAP | SNDRV_PCM_INFO_MMAP_VALID | SNDRV_PCM_INFO_INTERLEAVED |
		SNDRV_PCM_INFO_PAUSE | SNDRV_PCM_INFO_RESUME | SNDRV_PCM_INFO_BLOCK_TRANSFER,
	.formats = AIC_FORMATS,
	.rates = AIC_RATES,
	.channels_min = 1,
	.channels_max = 2,
	.buffer_bytes_max = AIC_PREALLOC_BYTES,
	.period_bytes_min = 0x1000,
	.period_bytes_max = AIC_PREALLOC_BYTES,
	.periods_min = 4,
	.periods_max = AIC_DMA_DESCS / AIC_FRAME_BYTES_MAX,
};

static int aic_playback_constraints(struct snd_pcm_runtime *runtime)
{
	int ret;

	ret = snd_pcm_hw_constraint_minmax(runtime, SNDRV_PCM_HW_PARAM_PERIOD_TIME, 5000, UINT_MAX);
	if (ret < 0) {
		pr_err("AIC: period time floor failed ret = %d\n", ret);
		return ret;
	}
	ret = snd_pcm_hw_constraint_step(runtime, 0, SNDRV_PCM_HW_PARAM_PERIOD_SIZE, 32);
	if (ret)
		pr_err("AIC: period size step failed %d\n", ret);
	return ret;
}

static int aic_dma_pcm_open(struct snd_pcm_substream *substream)
{
	struct snd_pcm_runtime *runtime = substream->runtime;
	bool playback = substream->stream == SNDRV_PCM_STREAM_PLAYBACK;
	int ret;

	ret = snd_soc_set_runtime_hwparams(substream, playback ? &aic_pcm_hardware : &aic_capture_hardware);
	if (ret) {
		pr_err("AIC: runtime hw params failed %d\n", ret);
		return ret;
	}
	ret = snd_pcm_hw_constraint_step(runtime, 0, SNDRV_PCM_HW_PARAM_BUFFER_BYTES, 32);
	if (ret) {
		pr_err("AIC: buffer bytes step failed %d\n", ret);
		return ret;
	}
	ret = snd_pcm_hw_constraint_step(runtime, 0, SNDRV_PCM_HW_PARAM_PERIOD_BYTES, 32);
	if (ret) {
		pr_err("AIC: period bytes step failed %d\n", ret);
		return ret;
	}
	ret = snd_pcm_hw_constraint_integer(runtime, SNDRV_PCM_HW_PARAM_PERIODS);
	if (ret < 0) {
		pr_err("AIC: whole periods constraint failed %d\n", ret);
		return ret;
	}
	return playback ? aic_playback_constraints(runtime) : 0;
}

static int aic_dma_pcm_close(struct snd_pcm_substream *substream)
{
	return 0;
}

static int aic_send_invalid_data(struct aic_stream *s)
{
	void *mem = m_dma_alloc_coherent(s->period_frames);

	if (!mem)
		return -ENOMEM;
	memset(mem, 0, s->period_frames);
	dma_cache_sync(NULL, mem, s->period_frames, DMA_TO_DEVICE);
	mutex_lock(&s->mutex);
	mutex_lock(&aic_dev.mutex);
#ifdef AIC_CODEC_OPS
	aic_invalid = 1;
	aic_inv_start();
#else
	aic_hal_start_playback();
#endif
	mutex_unlock(&aic_dev.mutex);
	aic_dma_invalid_data_cyclic(&s->dma, DMA_MEM_TO_DEV, mem, s->period_frames);
	mutex_unlock(&s->mutex);
	usleep_range(aic_send_invalid_data_time_ms * 1000, aic_send_invalid_data_time_ms * 1000);
	mutex_lock(&s->mutex);
	aic_dma_terminate(s);
#ifdef AIC_CODEC_OPS
	aic_inv_stop();
	aic_invalid = 0;
#else
	aic_stop_playback();
#endif
	mutex_unlock(&s->mutex);
	m_dma_free_coherent(mem, s->period_frames);
	if (!aic_if_send_invalid_data_everytime)
		aic_if_send_invalid_data = 0;
	return 0;
}

static int aic_dma_pcm_hw_params(struct snd_pcm_substream *substream,
				 struct snd_pcm_hw_params *params)
{
	bool playback = substream->stream == SNDRV_PCM_STREAM_PLAYBACK;
	struct aic_stream *s = playback ? &aic_dev.playback : &aic_dev.capture;
	u32 buffer_bytes = params_buffer_bytes(params);
	u64 period_ns;
	int ret;

	s->period_frames = params_period_size(params);
	if (s->format == SNDRV_PCM_FORMAT_S24_LE ||
	    (s->format == SNDRV_PCM_FORMAT_S16_LE && playback && s->channels != 1)) {
		s->dma.width = DMA_SLAVE_BUSWIDTH_4_BYTES;
		s->dma.burst = 32;
	} else if (s->format == SNDRV_PCM_FORMAT_S16_LE && playback) {
		s->dma.width = DMA_SLAVE_BUSWIDTH_2_BYTES;
		s->dma.burst = 16;
	} else if (s->format == SNDRV_PCM_FORMAT_S16_LE) {
		s->dma.width = DMA_SLAVE_BUSWIDTH_2_BYTES;
		s->dma.burst = 2;
	}
	if (buffer_bytes % s->dma.burst) {
		pr_err("AIC: buffer of %d bytes not a whole dma burst\n", buffer_bytes);
		return -EINVAL;
	}
	s->burst = s->dma.burst;
	s->dma_range = buffer_bytes;
	s->buf_bytes = buffer_bytes;
	s->frame_bytes = snd_pcm_format_physical_width(params_format(params)) * (int)s->channels / 8;
	period_ns = aic_period_interval_ns(s->period_frames, aic_dev.rate, s->frame_bytes);
	if (!period_ns) {
		pr_err("AIC: DMA period of %u bytes at %u Hz is %llu ns, over %u ns\n", s->period_frames,
		       aic_dev.rate, aic_period_raw_ns(s->period_frames, aic_dev.rate, s->frame_bytes), U32_MAX);
		return -EINVAL;
	}

	substream->dma_buffer.dev.type = SNDRV_DMA_TYPE_DEV;
	ret = snd_pcm_lib_malloc_pages(substream, buffer_bytes);
	if (ret < 0)
		return ret;

	if (playback) {
		if (aic_if_send_invalid_data) {
			ret = aic_send_invalid_data(s);
			if (ret) {
				snd_pcm_lib_free_pages(substream);
				return ret;
			}
		}
		s->dma_area = (void *)CKSEG0ADDR(substream->dma_buffer.area);
	} else {
		s->area = (void *)CKSEG0ADDR(substream->dma_buffer.area);
		s->dma_area = m_dma_alloc_coherent(s->buf_bytes);
		if (!s->dma_area) {
			snd_pcm_lib_free_pages(substream);
			return -ENOMEM;
		}
	}

	s->period_ns = period_ns;
	s->period_bytes = s->period_frames * s->frame_bytes;
	s->submit_logged = 0;
	s->part = 0;
	s->dma_pos = 0;
	s->read_pos = 0;
	s->avail = 0;
	s->stop = 0;
	s->substream = substream;
	return 0;
}

static int aic_dma_pcm_hw_free(struct snd_pcm_substream *substream)
{
	bool playback = substream->stream == SNDRV_PCM_STREAM_PLAYBACK;
	bool waited = flush_work(playback ? &aic_dev.playback.work : &aic_dev.capture.work);

	if (debug & 1)
		pr_info("AIC: hw_free flush %d\n", waited);
#ifdef AIC_CODEC_OPS
	if (playback)
		aic_linger_end();
#endif
	if (!playback && aic_dev.capture.dma_area) {
		m_dma_free_coherent(aic_dev.capture.dma_area, aic_dev.capture.buf_bytes);
		aic_dev.capture.dma_area = NULL;
	}
	return snd_pcm_lib_free_pages(substream);
}

static int aic_dma_pcm_prepare(struct snd_pcm_substream *substream)
{
	bool playback = substream->stream == SNDRV_PCM_STREAM_PLAYBACK;
	bool waited = flush_work(playback ? &aic_dev.playback.work : &aic_dev.capture.work);

	if (playback)
		aic_dev.playback.t_prepare = ktime_get();
	if (debug & 1)
		pr_info("AIC: prepare flush %d\n", waited);
	return 0;
}

static snd_pcm_uframes_t aic_dma_pcm_pointer(struct snd_pcm_substream *substream)
{
	u32 pos = substream->stream == SNDRV_PCM_STREAM_PLAYBACK ?
		  aic_dev.playback.dma_pos : aic_dev.capture.copy_pos;

	return bytes_to_frames(substream->runtime, pos);
}

// Playback maps the runtime buffer uncached.
static int aic_dma_pcm_mmap(struct snd_pcm_substream *substream, struct vm_area_struct *vma)
{
	if (substream->stream != SNDRV_PCM_STREAM_PLAYBACK)
		return snd_pcm_lib_default_mmap(substream, vma);
	vma->vm_pgoff = ((virt_to_phys(aic_dev.playback.dma_area) & PAGE_MASK) +
			 (vma->vm_pgoff << PAGE_SHIFT)) >> PAGE_SHIFT;
	vma->vm_flags |= VM_IO;
	pgprot_val(vma->vm_page_prot) &= ~_CACHE_MASK;
	if (remap_pfn_range(vma, vma->vm_start, vma->vm_pgoff, vma->vm_end - vma->vm_start,
			    vma->vm_page_prot))
		return -EAGAIN;
	return 0;
}

static const struct snd_pcm_ops aic_dma_pcm_ops = {
	.open = aic_dma_pcm_open,
	.close = aic_dma_pcm_close,
	.ioctl = snd_pcm_lib_ioctl,
	.hw_params = aic_dma_pcm_hw_params,
	.hw_free = aic_dma_pcm_hw_free,
	.prepare = aic_dma_pcm_prepare,
	.pointer = aic_dma_pcm_pointer,
	.mmap = aic_dma_pcm_mmap,
};

static int aic_chan_request(int tx)
{
	struct aic_dma_param *p = tx ? &aic_dev.playback.dma : &aic_dev.capture.dma;
	dma_cap_mask_t mask;

	dma_cap_zero(mask);
	dma_cap_set(DMA_SLAVE, mask);
	dma_cap_set(DMA_CYCLIC, mask);
	p->chan = dma_request_channel(mask, NULL, p);
	if (p->chan)
		return 0;
	pr_err("AIC: no %s dma channel\n", tx ? "tx" : "rx");
	return -ENXIO;
}

static void aic_chan_release(int tx)
{
	struct aic_dma_param *p = tx ? &aic_dev.playback.dma : &aic_dev.capture.dma;

	dma_release_channel(p->chan);
	p->chan = NULL;
}

static const struct aic_chan_cb aic_chan_kcb = {
	.request = aic_chan_request,
	.release = aic_chan_release,
};

static int aic_dma_pcm_new(struct snd_soc_pcm_runtime *rtd)
{
	int ret;

	ret = snd_pcm_lib_preallocate_pages_for_all(rtd->pcm, SNDRV_DMA_TYPE_DEV, &aic_dev.pdev->dev,
						    AIC_PREALLOC_BYTES, AIC_PREALLOC_BYTES);
	if (ret) {
		pr_err("AIC: dma buffer preallocation failed %d\n", ret);
		return ret;
	}
	return aic_chan_new(&aic_dev.pcm_cnt, &aic_chan_kcb);
}

static void aic_dma_pcm_free(struct snd_pcm *pcm)
{
	aic_chan_free(&aic_dev.pcm_cnt, &aic_chan_kcb);
	snd_pcm_lib_preallocate_free_for_all(pcm);
}

static struct snd_soc_platform_driver pcm_platform_driver = {
	.pcm_new = aic_dma_pcm_new,
	.pcm_free = aic_dma_pcm_free,
	.ops = &aic_dma_pcm_ops,
};

// --- platform device --------------------------------------------------------

static int aic_probe(struct platform_device *pdev)
{
	static struct lock_class_key aic_key, aic_capture_key, aic_playback_key;
	struct clk *gate;
	int i, ret;

	__mutex_init(&aic_dev.mutex, "fe-aic", &aic_key);
	__mutex_init(&aic_dev.capture.mutex, "fe-aic capture", &aic_capture_key);
	__mutex_init(&aic_dev.playback.mutex, "fe-aic playback", &aic_playback_key);
	gate = clk_get(NULL, "gate_audio");
	if (IS_ERR(gate)) {
		pr_err("AIC: clock gate_audio failed %ld\n", PTR_ERR(gate));
		return PTR_ERR(gate);
	}
	ret = clk_prepare_enable(gate);
	if (ret) {
		pr_err("AIC: clock gate_audio failed %d\n", ret);
		clk_put(gate);
		return ret;
	}
	aic_dev.gate = gate;
	for (i = 0; i < ARRAY_SIZE(aic_tx_clk_table); i++) {
		ret = aic_clk_start(aic_tx_clk_table[i], AIC_CLK_RATE);
		if (ret)
			goto clk_err;
		ret = aic_clk_start(aic_rx_clk_table[i], AIC_CLK_RATE);
		if (ret) {
			aic_clk_stop(aic_tx_clk_table[i]);
			goto clk_err;
		}
	}

	aic_dev.dev = &pdev->dev;
	platform_set_drvdata(pdev, NULL);
	aic_dev.pdev = pdev;
	aic_dev.playback.dma.type = AIC_DMA_TX;
	aic_dev.capture.dma.type = AIC_DMA_RX;
	aic_dev.playback.dma.fifo = AIC_PHYS + AICDR;
	aic_dev.capture.dma.fifo = AIC_PHYS + AICDR;
	hrtimer_init(&aic_dev.playback.timer, CLOCK_MONOTONIC, HRTIMER_MODE_REL);
	aic_dev.playback.timer.function = aic_hrtimer_callback;
	hrtimer_init(&aic_dev.capture.timer, CLOCK_MONOTONIC, HRTIMER_MODE_REL);
	aic_dev.capture.timer.function = aic_hrtimer_callback;
	INIT_WORK(&aic_dev.playback.work, stream_work);
	INIT_WORK(&aic_dev.playback.readout_work, readout_print);
	INIT_WORK(&aic_dev.capture.work, stream_work);
	aic_dev.wq = create_singlethread_workqueue("fe-aic");
	if (!aic_dev.wq) {
		pr_err("AIC: workqueue failed\n");
		ret = -ENOMEM;
		goto clk_err;
	}
	if (aic_select_clk == 2)
		aic_dai.symmetric_rates = 1;
#ifdef AIC_CODEC_OPS
	aic_tr_ring.shut = false;
	aic_silence = m_dma_alloc_coherent(AIC_SILENCE_BYTES);
	if (aic_silence) {
		memset(aic_silence, 0, AIC_SILENCE_BYTES);
		dma_cache_sync(NULL, aic_silence, AIC_SILENCE_BYTES, DMA_TO_DEVICE);
	}
#endif

	// Function 0 on the transmit clock and data pins, then released.
	if (m_gpio_request(PIN_TX_BCLK, "i2s-tx-bclk", GPIO_FUNC_0) >= 0)
		m_gpio_free(PIN_TX_BCLK);
	if (m_gpio_request(PIN_TX_LRCLK, "i2s-tx-LR-clk", GPIO_FUNC_0) >= 0)
		m_gpio_free(PIN_TX_LRCLK);
	if (m_gpio_request(PIN_TX_DATA, "i2s-tx-data-out", GPIO_FUNC_0) >= 0)
		m_gpio_free(PIN_TX_DATA);
	aic_hal_init();

	ret = snd_soc_register_component(&pdev->dev, &aic_component, &aic_dai, 1);
	if (ret) {
		pr_err("AIC: component register failed %d\n", ret);
		goto reg_err;
	}
	ret = snd_soc_register_platform(&pdev->dev, &pcm_platform_driver);
	if (ret) {
		pr_err("AIC: platform register failed %d\n", ret);
		snd_soc_unregister_component(&pdev->dev);
		goto reg_err;
	}
	return 0;

reg_err:
#ifdef AIC_CODEC_OPS
	if (aic_silence)
		m_dma_free_coherent(aic_silence, AIC_SILENCE_BYTES);
	aic_silence = NULL;
#endif
	destroy_workqueue(aic_dev.wq);
	aic_dev.wq = NULL;
	i = ARRAY_SIZE(aic_tx_clk_table);
clk_err:
	while (i--) {
		aic_clk_stop(aic_tx_clk_table[i]);
		aic_clk_stop(aic_rx_clk_table[i]);
	}
	clk_disable_unprepare(gate);
	clk_put(gate);
	aic_dev.gate = NULL;
	return ret;
}

static int aic_remove(struct platform_device *pdev)
{
	int i;

#ifdef AIC_CODEC_OPS
	aic_linger_end();
	aic_tr_shut();
#endif
	destroy_workqueue(aic_dev.wq);
	aic_dev.wq = NULL;
	hrtimer_cancel(&aic_dev.playback.timer);
	cancel_work_sync(&aic_dev.playback.readout_work);
#ifdef AIC_CODEC_OPS
	cancel_work_sync(&aic_tr_work);
#endif
	snd_soc_unregister_platform(&pdev->dev);
	snd_soc_unregister_component(&pdev->dev);
	m_gpio_free(PIN_RX_DATA);
	m_gpio_free(PIN_RX_LRCLK);
	m_gpio_free(PIN_RX_BCLK);
	m_gpio_free(PIN_RX_MCLK);
	m_gpio_free(PIN_TX_DATA);
	m_gpio_free(PIN_TX_LRCLK);
	m_gpio_free(PIN_TX_BCLK);
	m_gpio_free(PIN_TX_MCLK);
	gpio_status = 0;
	for (i = 0; i < ARRAY_SIZE(aic_tx_clk_table); i++) {
		aic_clk_stop(aic_tx_clk_table[i]);
		aic_clk_stop(aic_rx_clk_table[i]);
	}
	clk_disable_unprepare(aic_dev.gate);
	clk_put(aic_dev.gate);
#ifdef AIC_CODEC_OPS
	if (aic_silence)
		m_dma_free_coherent(aic_silence, AIC_SILENCE_BYTES);
	aic_silence = NULL;
#endif
	return 0;
}

static void aic_device_release(struct device *dev)
{
}

static struct platform_device aic_device = {
	.name = "ingenic-aic",
	.id = PLATFORM_DEVID_NONE,
	.dev = {
		.release = aic_device_release,
	},
};

static struct platform_driver aic_driver = {
	.probe = aic_probe,
	.remove = aic_remove,
	.driver = {
		.name = "ingenic-aic",
		.owner = THIS_MODULE,
	},
};

static int __init aic_init(void)
{
	int ret = platform_device_register(&aic_device);

	if (ret) {
		pr_err("AIC: device register failed %d\n", ret);
		return ret;
	}
	return platform_driver_register(&aic_driver);
}

static void __exit aic_exit(void)
{
	platform_device_unregister(&aic_device);
	platform_driver_unregister(&aic_driver);
}

module_init(aic_init);
module_exit(aic_exit);

MODULE_AUTHOR("Mattia D'Oronzo <doronzomattia26@icloud.com>");
MODULE_LICENSE("GPL");
