// SPDX-License-Identifier: GPL-2.0
// Changed for funeOS by seilent, 2026
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/delay.h>
#include <linux/gpio.h>
#include <linux/mutex.h>
#include <linux/workqueue.h>
#include <sound/core.h>
#include <sound/pcm.h>
#include <sound/pcm_params.h>
#include <sound/soc.h>

extern int hbc3000_enable(void);
extern int hbc3000_disable(void);
extern int hbc3000_start(void);
extern int hbc3000_stop(void);
extern int hbc3000_set_codec_type(int type);
extern int hbc3000_set_gpo(int gpo, int value);
extern int hbc3000_set_power_down(int xtal, int down);
extern int hbc3000_set_samplerate(int rate, int mode);
extern int hbc3000_pcm_rates(unsigned int *out, int max);
extern int hbc3000_set_spdif_mode(int spdif);
extern void cs43198_set_dsd_en(int en);
extern void cs43198_clk_start(void);
extern void cs43198_clk_stop(void);
extern void cs43198_hp_down(void);
extern int cs43198_hp_bracket(int shutdown);
extern void cs43198_rail_on(void);
extern void cs43198_rail_off(void);
extern void aic_slave_trigger(void (*start)(void *data), void (*stop)(void *data));
extern void aic_slave_flush(void);

#define GPIO_DAC_PWR_EN		11
#define GPO_OUT_A		0x1c
#define GPO_OUT_B		0x14
#define HBC3000_CODEC_CS43198	4
#define HBC3000_RATE_PCM	0
#define HBC3000_RATE_DOP	2
#define DOP_MIN_RATE		176400
#define CODEC_BOARD_RATES	16
#define AIC_SYSCLK_MCLK_OFF	3

#define ROUTE_HP		1
#define ROUTE_HEADSET		2
#define ROUTE_BALANCED		3
#define ROUTE_SPDIF		4

static int codec_board_ot = -1;
static int current_samplerate;
static int dop_en;
static bool out_shutdown;
static DEFINE_MUTEX(out_lock);
static struct delayed_work snd_card_delay_work;
static struct workqueue_struct *snd_card_wq;

static int codec_board_ot_get(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	struct soc_mixer_control *mc = (struct soc_mixer_control *)kcontrol->private_value;

	if (mc->reg)
		return -EINVAL;
	ucontrol->value.integer.value[0] = max(codec_board_ot, 0);
	return 0;
}

static void out_set(int on)
{
	hbc3000_set_gpo(GPO_OUT_A, on);
	hbc3000_set_gpo(GPO_OUT_B, on);
}

static void dac_off(void)
{
	cs43198_hp_down();
	cs43198_clk_stop();
	cs43198_rail_off();
	out_set(0);
	msleep(20);
	gpio_set_value(GPIO_DAC_PWR_EN, 0);
}

static void dac_quiet(void)
{
	if (!cs43198_hp_bracket(1))
		return;
	hbc3000_start();
	cs43198_clk_start();
	cs43198_hp_down();
	hbc3000_stop();
	cs43198_clk_stop();
}

static void dac_on(void)
{
	usleep_range(2000, 2500);
	gpio_set_value(GPIO_DAC_PWR_EN, 1);
	usleep_range(10000, 10500);
	out_set(1);
	cs43198_rail_on();
}

static int route_on(int val)
{
	int ret = 0;

	switch (val) {
	case ROUTE_HP:
	case ROUTE_HEADSET:
	case ROUTE_BALANCED:
		dac_off();
		hbc3000_set_spdif_mode(0);
		ret = hbc3000_enable();
		if (ret != -EIO)
			dac_on();
		break;
	case ROUTE_SPDIF:
		dac_off();
		hbc3000_set_spdif_mode(1);
		ret = hbc3000_enable();
		break;
	default:
		dac_quiet();
		dac_off();
		hbc3000_set_spdif_mode(0);
		hbc3000_disable();
		break;
	}
	return ret;
}

static int codec_board_ot_put(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	int val = ucontrol->value.integer.value[0];
	bool same_path;

	if (val < 0 || val > ROUTE_SPDIF)
		return -EINVAL;
	mutex_lock(&out_lock);
	if (out_shutdown || val == codec_board_ot) {
		mutex_unlock(&out_lock);
		return 0;
	}
	same_path = (val == ROUTE_HP && codec_board_ot == ROUTE_HEADSET) ||
		    (val == ROUTE_HEADSET && codec_board_ot == ROUTE_HP);
	if (!same_path && route_on(val) == -EIO) {
		mutex_unlock(&out_lock);
		return -EIO;
	}
	codec_board_ot = val;
	mutex_unlock(&out_lock);
	return 1;
}

static int codec_board_suspend_pre(struct snd_soc_card *card)
{
	mutex_lock(&out_lock);
	if (!out_shutdown)
		dac_off();
	mutex_unlock(&out_lock);
	return 0;
}

static int codec_board_resume_post(struct snd_soc_card *card)
{
	mutex_lock(&out_lock);
	if (!out_shutdown && codec_board_ot >= ROUTE_HP && codec_board_ot <= ROUTE_SPDIF &&
	    route_on(codec_board_ot) == -EIO) {
		pr_err("%s: route %d not restored\n", __func__, codec_board_ot);
		codec_board_ot = 0;
	}
	mutex_unlock(&out_lock);
	return 0;
}

static int dop_en_get(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	ucontrol->value.integer.value[0] = dop_en;
	return 0;
}

static int dop_en_put(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	long v = ucontrol->value.integer.value[0];

	if (v < 0 || v > 1)
		return -EINVAL;
	if (v == dop_en)
		return 0;
	dop_en = v;
	return 1;
}

static const struct snd_kcontrol_new codec_board_controls[] = {
	SOC_SINGLE_EXT("Output Port Switch", 0, 0, 7, 0, codec_board_ot_get, codec_board_ot_put),
	SOC_SINGLE_EXT("DOP_EN", 0, 0, 1, 0, dop_en_get, dop_en_put),
};

static int codec_board_i2s_hw_params(struct snd_pcm_substream *substream, struct snd_pcm_hw_params *params)
{
	struct snd_soc_pcm_runtime *rtd = substream->private_data;
	struct snd_soc_dai *cpu_dai = rtd->cpu_dai;
	int rate = params_rate(params);
	bool dop = rate >= DOP_MIN_RATE && dop_en == 1;
	int ret;

	mutex_lock(&out_lock);
	cs43198_clk_stop();
	ret = hbc3000_set_samplerate(rate, dop ? HBC3000_RATE_DOP : HBC3000_RATE_PCM);
	if (ret < 0) {
		mutex_unlock(&out_lock);
		pr_err("%s: no clock for %d Hz\n", __func__, rate);
		return ret == -ENODEV ? ret : -EINVAL;
	}
	current_samplerate = rate;
	cs43198_set_dsd_en(dop);
	mutex_unlock(&out_lock);

	ret = snd_soc_dai_set_sysclk(cpu_dai, AIC_SYSCLK_MCLK_OFF, rate, SND_SOC_CLOCK_IN);
	if (ret)
		return ret;
	ret = snd_soc_dai_set_fmt(cpu_dai, SND_SOC_DAIFMT_I2S | SND_SOC_DAIFMT_CBM_CFM);
	if (ret)
		return ret;
	mutex_lock(&out_lock);
	if (!out_shutdown && codec_board_ot >= ROUTE_HP && codec_board_ot <= ROUTE_SPDIF) {
		hbc3000_start();
		cs43198_clk_start();
	}
	mutex_unlock(&out_lock);
	return 0;
}

static int codec_board_i2s_prepare(struct snd_pcm_substream *substream)
{
	aic_slave_flush();
	mutex_lock(&out_lock);
	if (!out_shutdown && codec_board_ot >= ROUTE_HP && codec_board_ot <= ROUTE_SPDIF) {
		hbc3000_start();
		cs43198_clk_start();
	}
	mutex_unlock(&out_lock);
	return 0;
}

static int codec_board_i2s_hw_free(struct snd_pcm_substream *substream)
{
	struct snd_soc_pcm_runtime *rtd = substream->private_data;

	return snd_soc_dai_set_sysclk(rtd->cpu_dai, AIC_SYSCLK_MCLK_OFF, 0, SND_SOC_CLOCK_IN);
}

static int codec_board_i2s_trigger(struct snd_pcm_substream *substream, int cmd)
{
	switch (cmd) {
	case SNDRV_PCM_TRIGGER_START:
	case SNDRV_PCM_TRIGGER_RESUME:
	case SNDRV_PCM_TRIGGER_PAUSE_RELEASE:
	case SNDRV_PCM_TRIGGER_STOP:
	case SNDRV_PCM_TRIGGER_SUSPEND:
	case SNDRV_PCM_TRIGGER_PAUSE_PUSH:
		return 0;
	default:
		return -EINVAL;
	}
}

static unsigned int codec_board_rates[CODEC_BOARD_RATES];
static struct snd_pcm_hw_constraint_list codec_board_rate_list = {
	.list = codec_board_rates,
};

static int codec_board_i2s_startup(struct snd_pcm_substream *substream)
{
	int n = hbc3000_pcm_rates(codec_board_rates, ARRAY_SIZE(codec_board_rates));

	if (n <= 0)
		return -ENODEV;
	codec_board_rate_list.count = n;
	return snd_pcm_hw_constraint_list(substream->runtime, 0, SNDRV_PCM_HW_PARAM_RATE, &codec_board_rate_list);
}

static struct snd_soc_ops i2s_ops = {
	.startup = codec_board_i2s_startup,
	.hw_params = codec_board_i2s_hw_params,
	.prepare = codec_board_i2s_prepare,
	.hw_free = codec_board_i2s_hw_free,
	.trigger = codec_board_i2s_trigger,
};

static struct snd_soc_dai_link codec_board_dais[] = {
	{
		.name = "x1600-i2s",
		.stream_name = "x1600-i2s-pcm",
		.cpu_dai_name = "ingenic-aic",
		.platform_name = "ingenic-aic",
		.codec_name = "cs43198.3-0030",
		.codec_dai_name = "cs43198-hifi",
		.dai_fmt = SND_SOC_DAIFMT_I2S | SND_SOC_DAIFMT_CBM_CFM,
		.ops = &i2s_ops,
	},
	{
		.name = "x1600-spdif",
		.stream_name = "x1600-i2s-pcm",
		.cpu_dai_name = "ingenic-aic",
		.platform_name = "ingenic-aic",
		.codec_name = "snd-soc-dummy",
		.codec_dai_name = "snd-soc-dummy-dai",
		.dai_fmt = SND_SOC_DAIFMT_I2S | SND_SOC_DAIFMT_CBM_CFM,
		.ops = &i2s_ops,
	},
};

static struct snd_soc_card codec_snd_card = {
	.name = "hiby-sound-card",
	.owner = THIS_MODULE,
	.dai_link = codec_board_dais,
	.num_links = ARRAY_SIZE(codec_board_dais),
	.controls = codec_board_controls,
	.num_controls = ARRAY_SIZE(codec_board_controls),
	.suspend_pre = codec_board_suspend_pre,
	.resume_post = codec_board_resume_post,
};

static int playback_xtal(void)
{
	return current_samplerate % 44100 ? 1 : 2;
}

static void snd_card_work_schedule(struct work_struct *work)
{
	hbc3000_set_power_down(playback_xtal(), 1);
}

static void aic_trigger_start(void *data)
{
	mutex_lock(&out_lock);
	if (!out_shutdown && codec_board_ot >= ROUTE_HP && codec_board_ot <= ROUTE_SPDIF) {
		if (dop_en)
			mdelay(10);
		hbc3000_start();
		cs43198_clk_start();
		cancel_delayed_work_sync(&snd_card_delay_work);
		queue_delayed_work(snd_card_wq, &snd_card_delay_work, HZ);
	}
	mutex_unlock(&out_lock);
}

static void aic_trigger_stop(void *data)
{
	mutex_lock(&out_lock);
	cs43198_clk_stop();
	cancel_delayed_work_sync(&snd_card_delay_work);
	hbc3000_set_power_down(playback_xtal(), 0);
	if (dop_en)
		mdelay(10);
	hbc3000_stop();
	mutex_unlock(&out_lock);
}

static int codec_board_probe(struct platform_device *pdev)
{
	int ret;

	ret = gpio_request(GPIO_DAC_PWR_EN, "DAC_PWR_EN");
	if (ret) {
		dev_err(&pdev->dev, "DAC_PWR_EN GPIO[A]_%d error:%d\n", GPIO_DAC_PWR_EN, ret);
		return ret;
	}
	ret = gpio_direction_output(GPIO_DAC_PWR_EN, 0);
	if (ret)
		goto err_gpio;

	snd_card_wq = create_singlethread_workqueue("snd_card");
	if (!snd_card_wq) {
		ret = -ENOMEM;
		goto err_gpio;
	}
	INIT_DELAYED_WORK(&snd_card_delay_work, snd_card_work_schedule);

	hbc3000_set_codec_type(HBC3000_CODEC_CS43198);
	cs43198_rail_off();
	aic_slave_trigger(aic_trigger_start, aic_trigger_stop);

	codec_snd_card.dev = &pdev->dev;
	ret = snd_soc_register_card(&codec_snd_card);
	if (ret)
		goto err_hooks;
	return 0;

err_hooks:
	cs43198_rail_off();
	aic_slave_trigger(NULL, NULL);
	cancel_delayed_work_sync(&snd_card_delay_work);
	destroy_workqueue(snd_card_wq);
	snd_card_wq = NULL;
err_gpio:
	gpio_free(GPIO_DAC_PWR_EN);
	return ret;
}

static int codec_board_remove(struct platform_device *pdev)
{
	mutex_lock(&out_lock);
	if (!out_shutdown)
		dac_off();
	mutex_unlock(&out_lock);
	snd_soc_unregister_card(&codec_snd_card);
	cs43198_rail_off();
	aic_slave_trigger(NULL, NULL);
	cancel_delayed_work_sync(&snd_card_delay_work);
	destroy_workqueue(snd_card_wq);
	snd_card_wq = NULL;
	gpio_free(GPIO_DAC_PWR_EN);
	platform_set_drvdata(pdev, NULL);
	return 0;
}

static void codec_board_shutdown(struct platform_device *pdev)
{
	mutex_lock(&out_lock);
	out_shutdown = true;
	dac_quiet();
	dac_off();
	msleep(20);
	mutex_unlock(&out_lock);
	cancel_delayed_work_sync(&snd_card_delay_work);
}

static void codec_board_dev_release(struct device *dev)
{
}

static struct platform_device codec_board_device = {
	.name = "hiby-hifi-board",
	.id = 0,
	.dev = {
		.release = codec_board_dev_release,
	},
};

static struct platform_driver codec_board_driver = {
	.probe = codec_board_probe,
	.remove = codec_board_remove,
	.shutdown = codec_board_shutdown,
	.driver = {
		.name = "hiby-hifi-board",
		.owner = THIS_MODULE,
		.pm = &snd_soc_pm_ops,
	},
};

static int __init codec_board_init(void)
{
	int ret;

	ret = platform_device_register(&codec_board_device);
	if (ret)
		return ret;
	ret = platform_driver_register(&codec_board_driver);
	if (ret)
		platform_device_unregister(&codec_board_device);
	return ret;
}

static void __exit codec_board_exit(void)
{
	platform_driver_unregister(&codec_board_driver);
	platform_device_unregister(&codec_board_device);
}

module_init(codec_board_init);
module_exit(codec_board_exit);

MODULE_LICENSE("GPL");
