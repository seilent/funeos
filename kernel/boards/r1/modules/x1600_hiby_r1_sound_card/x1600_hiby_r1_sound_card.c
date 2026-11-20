// SPDX-License-Identifier: GPL-2.0
// Changed for funeOS by seilent, 2026
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/mutex.h>
#include <sound/core.h>
#include <sound/pcm.h>
#include <sound/pcm_params.h>
#include <sound/soc.h>

#define AIC_SYSCLK_MCLK_OFF	3
#define AIC_SYSCLK_MCLK_ON	2

extern int cs43131_port_power(int on);

static int codec_board_ot;
static DEFINE_MUTEX(out_lock);

static int codec_board_port_get(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	struct soc_mixer_control *mc = (struct soc_mixer_control *)kcontrol->private_value;

	if (mc->reg)
		return -EINVAL;
	ucontrol->value.integer.value[0] = codec_board_ot;
	return 0;
}

static unsigned int r1_mclk_for(unsigned int rate)
{
	unsigned int mclk = 0;

	if (rate == 44100 || rate == 88200 || rate == 176400 || rate == 352800)
		mclk = 22579200;
	else if (rate == 48000 || rate == 96000 || rate == 192000 || rate == 384000)
		mclk = 24576000;
	return mclk;
}

static int codec_board_port_put(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	int val = ucontrol->value.integer.value[0];

	mutex_lock(&out_lock);
	if (val != codec_board_ot) {
		cs43131_port_power((unsigned int)(val - 2) < 2);
		codec_board_ot = val;
	}
	mutex_unlock(&out_lock);
	return 0;
}

static const struct snd_kcontrol_new codec_board_controls[] = {
	SOC_SINGLE_EXT("Output Port Switch", 0, 0, 5, 0, codec_board_port_get, codec_board_port_put),
};

static int codec_board_i2s_hw_params(struct snd_pcm_substream *substream, struct snd_pcm_hw_params *params)
{
	struct snd_soc_pcm_runtime *rtd = substream->private_data;
	struct snd_soc_dai *cpu_dai = rtd->cpu_dai;
	unsigned int mclk = r1_mclk_for(params_rate(params));
	int ret = snd_soc_dai_set_sysclk(cpu_dai, AIC_SYSCLK_MCLK_ON, mclk, SND_SOC_CLOCK_IN);

	if (!ret)
		ret = snd_soc_dai_set_fmt(cpu_dai, SND_SOC_DAIFMT_CBS_CFS | SND_SOC_DAIFMT_I2S);
	return ret;
}

static int codec_board_i2s_hw_free(struct snd_pcm_substream *substream)
{
	struct snd_soc_pcm_runtime *rtd = substream->private_data;

	return snd_soc_dai_set_sysclk(rtd->cpu_dai, AIC_SYSCLK_MCLK_OFF, 0, SND_SOC_CLOCK_IN);
}

static void codec_board_dev_release(struct device *dev)
{
}

static struct snd_soc_ops i2s_ops = {
	.hw_free = codec_board_i2s_hw_free,
	.hw_params = codec_board_i2s_hw_params,
};

static struct snd_soc_dai_link codec_board_dais[] = {
	{
		.name = "x1600-i2s",
		.stream_name = "x1600-i2s-pcm",
		.cpu_dai_name = "ingenic-aic",
		.platform_name = "ingenic-aic",
		.codec_name = "cs43131.3-0030",
		.codec_dai_name = "cs43131-hifi",
		.dai_fmt = SND_SOC_DAIFMT_CBS_CFS | SND_SOC_DAIFMT_I2S,
		.ops = &i2s_ops,
	},
};

static struct snd_soc_card codec_snd_card = {
	.name = "hiby-sound-card",
	.owner = THIS_MODULE,
	.controls = codec_board_controls,
	.num_controls = ARRAY_SIZE(codec_board_controls),
	.dai_link = codec_board_dais,
	.num_links = ARRAY_SIZE(codec_board_dais),
};

static int codec_board_remove(struct platform_device *pdev)
{
	platform_set_drvdata(pdev, NULL);
	snd_soc_unregister_card(&codec_snd_card);
	return 0;
}

static int codec_board_probe(struct platform_device *pdev)
{
	int ret;

	codec_snd_card.dev = &pdev->dev;
	ret = snd_soc_register_card(&codec_snd_card);
	if (ret == -EPROBE_DEFER) {
		dev_err(&pdev->dev, "no cs43131.3-0030 codec or ingenic-aic, not deferring\n");
		ret = -ENODEV;
	}
	return ret;
}

static struct platform_device codec_board_device = {
	.name = "hiby-hifi-board",
	.id = 0,
	.dev = {
		.release = codec_board_dev_release,
	},
};

static struct platform_driver codec_board_driver = {
	.driver = {
		.name = "hiby-hifi-board",
		.owner = THIS_MODULE,
		.pm = &snd_soc_pm_ops,
	},
	.probe = codec_board_probe,
	.remove = codec_board_remove,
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
