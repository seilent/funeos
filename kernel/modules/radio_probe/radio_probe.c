// SPDX-License-Identifier: GPL-2.0
#include <linux/delay.h>
#include <linux/gpio.h>
#include <linux/module.h>
#include <linux/moduleparam.h>

extern const struct kernel_param_ops param_gpio_ops;
extern int jzmmc_manual_detect(int index, int on);
extern void ingenic_rtc32k_enable(void);
extern void ingenic_rtc32k_disable(void);

static int wlan_mmc_num;
static int gpio_wlan_reg_on = -1;
module_param(wlan_mmc_num, int, 0444);
module_param_cb(gpio_wlan_reg_on, &param_gpio_ops, &gpio_wlan_reg_on, 0444);

static void radio_off(void)
{
	gpio_set_value(gpio_wlan_reg_on, 0);
	msleep(100);
	gpio_free(gpio_wlan_reg_on);
	ingenic_rtc32k_disable();
}

static int __init radio_probe_init(void)
{
	int ret;

	if (gpio_wlan_reg_on < 0)
		return -EINVAL;
	ret = gpio_request_one(gpio_wlan_reg_on, GPIOF_OUT_INIT_LOW, "radio_probe");
	if (ret)
		return ret;
	ingenic_rtc32k_enable();
	msleep(100);
	gpio_set_value(gpio_wlan_reg_on, 1);
	msleep(100);
	if (jzmmc_manual_detect(wlan_mmc_num, 1)) {
		radio_off();
		return -ENODEV;
	}
	return 0;
}

static void __exit radio_probe_exit(void)
{
	jzmmc_manual_detect(wlan_mmc_num, 0);
	msleep(200);
	radio_off();
}

module_init(radio_probe_init);
module_exit(radio_probe_exit);
MODULE_DESCRIPTION("powers the radio slot for an SDIO vendor read");
MODULE_LICENSE("GPL v2");
