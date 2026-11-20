// SPDX-License-Identifier: GPL-2.0
//
// keyboard_adc, keyboard_adc_multifunc -- the keys of the TempoTec V1 and the
// HiBy R1 on a resistor ladder, read as a voltage on an ADC channel of
// soc_adc.ko and reported as the input device "jz adc keyboard".
//
// A drop-in replacement for the vendor modules of the same names, with the
// same parameters (the stock keyboard_adc.sh and keyboard_adc_multifunc.sh
// pass them). keyboard_adc_multifunc.c builds this file with KEYS_MULTIFUNC.
//
//   adc_channel          ADC channel of the ladder
//   adc_init_value       voltage with no key pressed, mV (not read)
//   adc_deviation        a key matches within this many mV of its value
//   adc_key_detectime    poll interval, ms, 1 or more, read at every poll
//   keyN_code, keyN_value
//                        N = 1..8: key code and its voltage in mV; the
//                        first code of -1 ends the table
//   keyN_reuse_code, keyN_multifunc_enable
//                        KEYS_MULTIFUNC: the second code, and 1 for a
//                        multi-function key
//   debug                1: log every reading
//
// While the input device is open, delayed work reads the channel once per
// poll interval; nothing sleeps between reads. A plain key reports a press
// when it is pressed and a release when it is let go. A multi-function key
// reports nothing at once: a second press within ten poll intervals reports
// reuse_code, otherwise code, each as a press and a release. A read that
// fails changes nothing and is logged.
//
// /sys/devices/platform/adc_key.<channel>/key_config (KEYS_MULTIFUNC, 0644):
//   read   "key N: enable=E code=C reuse_code=R" for every key
//   write  "<key> <enable> <swap>": multi-function on or off for key N
//          (from 0); a swap that differs from the last one written exchanges
//          that key's code and reuse_code
//
// Loaded after soc_adc.ko.

#include <linux/input.h>
#include <linux/jiffies.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/mutex.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/workqueue.h>

extern int adc_enable(void);
extern int adc_disable(void);
extern int adc_read_channel_voltage(int channel);

#define ADC_KEY_MAX	8
#define ADC_KEY_CLICK	10

struct adc_key_info {
	int code;
	int reuse_code;
	int multifunc_enable;
	int value;
};

struct adc_keys_data {
	int adc_init_value;
	int adc_deviation;
	int adc_key_detectime;
	struct adc_key_info *key_info;
	int key_count;
	unsigned int swapped;
};

struct adc_keys {
	int channel;
	bool opened;
	bool failing;
	struct input_dev *input;
	struct adc_keys_data *pdata;
	struct delayed_work work;
	struct mutex lock;
	int last;
	int pressed;
	bool click_pending;
	int click_key;
	unsigned long click_end;
};

static struct adc_key_info adc_key_info[ADC_KEY_MAX] = {
	[0 ... ADC_KEY_MAX - 1] = { .code = -1, .reuse_code = -1 },
};

static struct adc_keys_data data = {
	.adc_init_value = 1800,
	.adc_deviation = 50,
	.adc_key_detectime = 100,
	.key_info = adc_key_info,
};

static int debug;

static void adc_keys_dev_release(struct device *dev)
{
}

static struct platform_device adc_keys_dev = {
	.name = "adc_key",
	.dev = {
		.platform_data = &data,
		.release = adc_keys_dev_release,
	},
};

static int adc_key_set_detectime(const char *val, const struct kernel_param *kp)
{
	int ms, ret;

	ret = kstrtoint(val, 0, &ms);
	if (ret)
		return ret;
	if (ms < 1)
		return -EINVAL;
	*(int *)kp->arg = ms;
	return 0;
}

static const struct kernel_param_ops adc_key_detectime_ops = {
	.set = adc_key_set_detectime,
	.get = param_get_int,
};

#define ADC_KEY_PARAMS(n)									\
	module_param_named(key##n##_code, adc_key_info[n - 1].code, int, 0644);			\
	module_param_named(key##n##_value, adc_key_info[n - 1].value, int, 0644)

ADC_KEY_PARAMS(1);
ADC_KEY_PARAMS(2);
ADC_KEY_PARAMS(3);
ADC_KEY_PARAMS(4);
ADC_KEY_PARAMS(5);
ADC_KEY_PARAMS(6);
ADC_KEY_PARAMS(7);
ADC_KEY_PARAMS(8);

#ifdef KEYS_MULTIFUNC
#define ADC_KEY_MULTI_PARAMS(n)									\
	module_param_named(key##n##_reuse_code, adc_key_info[n - 1].reuse_code, int, 0644);	\
	module_param_named(key##n##_multifunc_enable, adc_key_info[n - 1].multifunc_enable, int, 0644)

ADC_KEY_MULTI_PARAMS(1);
ADC_KEY_MULTI_PARAMS(2);
ADC_KEY_MULTI_PARAMS(3);
ADC_KEY_MULTI_PARAMS(4);
ADC_KEY_MULTI_PARAMS(5);
ADC_KEY_MULTI_PARAMS(6);
ADC_KEY_MULTI_PARAMS(7);
ADC_KEY_MULTI_PARAMS(8);
#define ADC_KEY_CONFIG	1
#else
#define ADC_KEY_CONFIG	0
#endif

module_param_named(adc_init_value, data.adc_init_value, int, 0644);
module_param_named(adc_channel, adc_keys_dev.id, int, 0644);
module_param_named(adc_deviation, data.adc_deviation, int, 0644);
module_param_cb(adc_key_detectime, &adc_key_detectime_ops, &data.adc_key_detectime, 0644);
module_param(debug, int, 0644);

static void adc_keys_report(struct input_dev *input, int code, int value)
{
	input_report_key(input, code, value);
	input_sync(input);
}

static void adc_keys_tap(struct adc_keys *kb, int code)
{
	adc_keys_report(kb->input, code, 1);
	adc_keys_report(kb->input, code, 0);
}

static void adc_keys_release(struct adc_keys *kb)
{
	if (kb->pressed)
		adc_keys_report(kb->input, kb->pressed, 0);
	kb->pressed = 0;
}

static int adc_key_index(struct adc_keys_data *pdata, int mv)
{
	struct adc_key_info *info = pdata->key_info;
	int i;

	for (i = 0; i < pdata->key_count; i++)
		if (info[i].value - pdata->adc_deviation < mv && mv < info[i].value + pdata->adc_deviation)
			return i;
	return -1;
}

static void adc_keys_sample(struct adc_keys *kb, int idx)
{
	struct adc_keys_data *pdata = kb->pdata;
	struct adc_key_info *key;

	if (kb->click_pending && time_after_eq(jiffies, kb->click_end)) {
		kb->click_pending = false;
		adc_keys_tap(kb, pdata->key_info[kb->click_key].code);
	}
	if (idx == kb->last)
		return;
	kb->last = idx;
	adc_keys_release(kb);
	if (idx < 0)
		return;
	key = &pdata->key_info[idx];
	if (key->multifunc_enable != 1) {
		kb->pressed = key->code;
		adc_keys_report(kb->input, key->code, 1);
	} else if (kb->click_pending && kb->click_key == idx) {
		kb->click_pending = false;
		adc_keys_tap(kb, key->reuse_code);
	} else if (!kb->click_pending) {
		kb->click_pending = true;
		kb->click_key = idx;
		kb->click_end = jiffies + msecs_to_jiffies(ADC_KEY_CLICK * pdata->adc_key_detectime);
	}
}

static void adc_keys_work(struct work_struct *work)
{
	struct adc_keys *kb = container_of(to_delayed_work(work), struct adc_keys, work);
	int mv = adc_read_channel_voltage(kb->channel);

	if (mv < 0) {
		if (!kb->failing)
			printk(KERN_ERR KBUILD_MODNAME ": read failed %d\n", mv);
		kb->failing = true;
	} else {
		kb->failing = false;
		if (debug)
			printk(KERN_INFO KBUILD_MODNAME ": %d mV\n", mv);
		mutex_lock(&kb->lock);
		adc_keys_sample(kb, adc_key_index(kb->pdata, mv));
		mutex_unlock(&kb->lock);
	}
	queue_delayed_work(system_wq, &kb->work, msecs_to_jiffies(kb->pdata->adc_key_detectime));
}

static int adc_keys_open(struct input_dev *input)
{
	struct adc_keys *kb = input_get_drvdata(input);
	int ret = adc_enable();

	if (ret) {
		printk(KERN_ERR KBUILD_MODNAME ": adc enable failed %d\n", ret);
		return ret;
	}
	kb->opened = true;
	queue_delayed_work(system_wq, &kb->work, 0);
	return 0;
}

static void adc_keys_stop(struct adc_keys *kb)
{
	cancel_delayed_work_sync(&kb->work);
	adc_disable();
}

static void adc_keys_close(struct input_dev *input)
{
	struct adc_keys *kb = input_get_drvdata(input);

	kb->opened = false;
	adc_keys_stop(kb);
	mutex_lock(&kb->lock);
	adc_keys_release(kb);
	kb->last = -1;
	kb->click_pending = false;
	mutex_unlock(&kb->lock);
}

static int adc_keys_suspend(struct device *dev)
{
	struct adc_keys *kb = dev_get_drvdata(dev);

	if (kb->opened)
		adc_keys_stop(kb);
	return 0;
}

static int adc_keys_resume(struct device *dev)
{
	struct adc_keys *kb = dev_get_drvdata(dev);

	if (kb->opened) {
		adc_enable();
		queue_delayed_work(system_wq, &kb->work, 0);
	}
	return 0;
}

static SIMPLE_DEV_PM_OPS(adc_keys_pm_ops, adc_keys_suspend, adc_keys_resume);

static ssize_t key_config_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct adc_keys *kb = dev_get_drvdata(dev);
	struct adc_key_info *info = kb->pdata->key_info;
	ssize_t len = 0;
	int i;

	mutex_lock(&kb->lock);
	for (i = 0; i < kb->pdata->key_count; i++)
		len += scnprintf(buf + len, PAGE_SIZE - len, "key %d: enable=%d code=%u reuse_code=%u\n", i,
				 info[i].multifunc_enable, info[i].code, info[i].reuse_code);
	mutex_unlock(&kb->lock);
	return len;
}

static ssize_t key_config_store(struct device *dev, struct device_attribute *attr,
				const char *buf, size_t count)
{
	struct adc_keys *kb = dev_get_drvdata(dev);
	struct adc_keys_data *pdata = kb->pdata;
	unsigned int n, enable, swap;
	struct adc_key_info *key;
	int code;

	if (sscanf(buf, "%u %u %u", &n, &enable, &swap) != 3 || n >= (unsigned int)pdata->key_count ||
	    enable > 1 || swap > 1)
		return -EINVAL;
	mutex_lock(&kb->lock);
	key = &pdata->key_info[n];
	key->multifunc_enable = enable;
	if (pdata->swapped != swap) {
		code = key->code;
		key->code = key->reuse_code;
		key->reuse_code = code;
		pdata->swapped = swap;
	}
	if (!enable && kb->click_pending && kb->click_key == (int)n)
		kb->click_pending = false;
	mutex_unlock(&kb->lock);
	return count;
}

static DEVICE_ATTR(key_config, 0644, key_config_show, key_config_store);

static bool adc_key_valid(int code)
{
	return code > 0 && code <= KEY_MAX;
}

static int adc_keys_probe(struct platform_device *pdev)
{
	struct adc_keys_data *pdata = dev_get_platdata(&pdev->dev);
	struct adc_key_info *info = pdata->key_info;
	struct input_dev *input;
	struct adc_keys *kb;
	int i, ret;

	for (i = 0; i < ADC_KEY_MAX && info[i].code != -1; i++) {
		if (!adc_key_valid(info[i].code) || (info[i].reuse_code != -1 && !adc_key_valid(info[i].reuse_code))) {
			printk(KERN_ERR KBUILD_MODNAME ": key%d code %d reuse_code %d out of range\n", i + 1,
			       info[i].code, info[i].reuse_code);
			return -EINVAL;
		}
	}
	if (!i) {
		printk(KERN_ERR KBUILD_MODNAME ": no keys\n");
		return -EINVAL;
	}
	pdata->key_count = i;

	kb = kzalloc(sizeof(*kb), GFP_KERNEL);
	input = input_allocate_device();
	if (!kb || !input) {
		printk(KERN_ERR KBUILD_MODNAME ": no memory\n");
		input_free_device(input);
		kfree(kb);
		return -ENOMEM;
	}

	input->name = "jz adc keyboard";
	input->id.bustype = BUS_HOST;
	input->id.vendor = 0x0005;
	input->id.product = 0x0001;
	input->id.version = 0x0100;
	input->open = adc_keys_open;
	input->close = adc_keys_close;
	input->evbit[0] = BIT_MASK(EV_SYN) | BIT_MASK(EV_KEY);
	for (i = 0; i < pdata->key_count; i++) {
		__set_bit(info[i].code, input->keybit);
		if (info[i].reuse_code != -1)
			__set_bit(info[i].reuse_code, input->keybit);
	}

	kb->channel = pdev->id;
	kb->pdata = pdata;
	kb->input = input;
	kb->last = -1;
	mutex_init(&kb->lock);
	INIT_DELAYED_WORK(&kb->work, adc_keys_work);
	input_set_drvdata(input, kb);
	platform_set_drvdata(pdev, kb);

	ret = input_register_device(input);
	if (ret) {
		printk(KERN_ERR KBUILD_MODNAME ": input register failed %d\n", ret);
		input_free_device(input);
		kfree(kb);
		return ret;
	}
	if (ADC_KEY_CONFIG) {
		ret = device_create_file(&pdev->dev, &dev_attr_key_config);
		if (ret) {
			printk(KERN_ERR KBUILD_MODNAME ": key_config failed %d\n", ret);
			input_unregister_device(input);
			kfree(kb);
			return ret;
		}
	}
	printk(KERN_INFO KBUILD_MODNAME ": %d keys on adc channel %d\n", pdata->key_count, kb->channel);
	return 0;
}

static int adc_keys_remove(struct platform_device *pdev)
{
	struct adc_keys *kb = platform_get_drvdata(pdev);

	if (ADC_KEY_CONFIG)
		device_remove_file(&pdev->dev, &dev_attr_key_config);
	input_unregister_device(kb->input);
	kfree(kb);
	return 0;
}

static struct platform_driver adc_keys_drv = {
	.remove = adc_keys_remove,
	.driver = {
		.name = "adc_key",
		.pm = &adc_keys_pm_ops,
	},
};

static int __init adc_keys_init(void)
{
	int ret = platform_device_register(&adc_keys_dev);

	if (ret) {
		printk(KERN_ERR KBUILD_MODNAME ": device register failed %d\n", ret);
		return ret;
	}
	ret = platform_driver_probe(&adc_keys_drv, adc_keys_probe);
	if (ret) {
		printk(KERN_ERR KBUILD_MODNAME ": load failed %d\n", ret);
		platform_device_unregister(&adc_keys_dev);
	}
	return ret;
}

static void __exit adc_keys_exit(void)
{
	platform_device_unregister(&adc_keys_dev);
	platform_driver_unregister(&adc_keys_drv);
}

module_init(adc_keys_init);
module_exit(adc_keys_exit);

MODULE_DESCRIPTION("ADC keys of the TempoTec V1 and the HiBy R1");
MODULE_AUTHOR("Mattia D'Oronzo <doronzomattia26@icloud.com>");
MODULE_LICENSE("GPL");
