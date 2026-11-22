// SPDX-License-Identifier: GPL-2.0
// Changed for funeOS by seilent, 2026
#include <linux/delay.h>
#include <linux/fb.h>
#include <linux/gpio.h>
#include <linux/i2c.h>
#include <linux/input.h>
#include <linux/interrupt.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/regulator/consumer.h>
#include <linux/slab.h>
#include <linux/workqueue.h>

extern const struct kernel_param_ops param_gpio_ops;

#define HYN_NAME		"hyn_ts"

#ifdef CST_R1
#define HYN_BOARD		"HiBy R1"
#define HYN_REG_CHIP_ID		0xaa
#define HYN_REG_FW_VER		0xa6
#define HYN_REG_SLEEP		0xa5
#else
#define HYN_BOARD		"TempoTec V1"
#define HYN_REG_CHIP_ID		0xa7
#define HYN_REG_FW_VER		0xa9
#define HYN_REG_SLEEP		0xe5
#endif
#define HYN_REG_PROJECT_ID	0xa8
#define HYN_REG_DATA		0x00
#define HYN_SLEEP_DEEP		0x03

#define HYN_POINTS_OFF		3
#define HYN_POINT_LEN		6
#define HYN_MAX_TOUCH		2
#define HYN_MAX_ID		2
#define HYN_RESET_MS		20
#define HYN_START_MS		200

#define HYN_VDD_MIN_UV		2800000
#define HYN_VDD_MAX_UV		3300000

struct hyn_contact {
	int x;
	int y;
	int p;
	int flag;
	int id;
	int area;
	int down;
};

struct hyn_ts {
	struct i2c_client *client;
	struct input_dev *input;
	struct regulator *vdd;
	struct workqueue_struct *wq;
	struct work_struct resume_work;
	struct notifier_block fb_notif;
	int reset_gpio;
	int irq_gpio;
	int irq;
	int max_touch;
	int x0, x1, y0, y1;
	u8 chip_id;
	u8 fw_ver;
	u8 project_id;
	bool powered;
	bool suspended;
	bool failing;
	struct hyn_contact contacts[HYN_MAX_TOUCH];
	u8 buf[HYN_POINTS_OFF + HYN_POINT_LEN * HYN_MAX_TOUCH];
};

static int cst_i2c_bus_num;
static int cst_i2c_addr = -1;
static int cst_x_coords_min;
static int cst_y_coords_min;
static int cst_x_coords_max;
static int cst_y_coords_max;
static int cst_x_coords_flip;
static int cst_y_coords_flip;
static int cst_x_y_coords_exchange;
static int cst_reset_gpio = -1;
static int cst_irq_gpio = -1;
static int cst_power_en_gpio = -1;
static int cst_power_en_level = -1;
static int cst_max_touch_number;
static char *cst_regulator_name = "";

module_param(cst_regulator_name, charp, 0644);
module_param(cst_x_y_coords_exchange, int, 0644);
module_param(cst_y_coords_flip, int, 0644);
module_param(cst_x_coords_flip, int, 0644);
module_param(cst_max_touch_number, int, 0644);
module_param(cst_power_en_level, int, 0644);
module_param_cb(cst_power_en_gpio, &param_gpio_ops, &cst_power_en_gpio, 0644);
module_param_cb(cst_irq_gpio, &param_gpio_ops, &cst_irq_gpio, 0644);
module_param_cb(cst_reset_gpio, &param_gpio_ops, &cst_reset_gpio, 0644);
module_param(cst_y_coords_max, int, 0644);
module_param(cst_x_coords_max, int, 0644);
module_param(cst_y_coords_min, int, 0644);
module_param(cst_x_coords_min, int, 0644);
module_param(cst_i2c_addr, int, 0644);
module_param(cst_i2c_bus_num, int, 0644);

static struct hyn_ts *hyn;

static int hyn_read(struct hyn_ts *ts, u8 reg, u8 *buf, int len)
{
	struct i2c_msg msgs[2] = {
		{ .addr = ts->client->addr, .len = 1, .buf = &reg },
		{ .addr = ts->client->addr, .flags = I2C_M_RD, .len = len, .buf = buf },
	};
	int ret = i2c_transfer(ts->client->adapter, msgs, 2);

	return ret == 2 ? 0 : ret < 0 ? ret : -EIO;
}

static int hyn_write(struct hyn_ts *ts, u8 reg, u8 val)
{
	u8 buf[2] = { reg, val };
	int ret = i2c_master_send(ts->client, (char *)buf, sizeof(buf));

	return ret == (int)sizeof(buf) ? 0 : ret < 0 ? ret : -EIO;
}

static int hyn_power_on(struct hyn_ts *ts)
{
	int ret = regulator_enable(ts->vdd);

	if (ret) {
		printk(KERN_ERR HYN_NAME ": supply %s on failed %d\n", cst_regulator_name, ret);
		return ret;
	}
	ts->powered = true;
	return 0;
}

static void hyn_power_off(struct hyn_ts *ts)
{
	if (ts->powered)
		regulator_disable(ts->vdd);
	ts->powered = false;
	gpio_direction_output(ts->reset_gpio, 0);
}

static void hyn_reset(struct hyn_ts *ts)
{
	gpio_direction_output(ts->reset_gpio, 0);
	msleep(HYN_RESET_MS);
	gpio_direction_output(ts->reset_gpio, 1);
	msleep(HYN_START_MS);
}

static void hyn_report(struct hyn_ts *ts, struct hyn_contact *c)
{
	struct input_dev *input = ts->input;

	input_report_abs(input, ABS_MT_TRACKING_ID, c->id);
	input_report_abs(input, ABS_MT_PRESSURE, c->p > 0 ? c->p : 0x3f);
	input_report_abs(input, ABS_MT_TOUCH_MAJOR, c->area > 0 ? c->area : 9);
	input_report_abs(input, ABS_MT_POSITION_X, clamp(c->x, ts->x0, ts->x1));
	input_report_abs(input, ABS_MT_POSITION_Y, clamp(c->y, ts->y0, ts->y1));
	input_mt_sync(input);
}

static irqreturn_t hyn_irq(int irq, void *data)
{
	struct hyn_ts *ts = data;
	struct input_dev *input = ts->input;
	struct hyn_contact *c;
	int i, n, ret, points;

	ret = hyn_read(ts, HYN_REG_DATA, ts->buf, HYN_POINTS_OFF + HYN_POINT_LEN * ts->max_touch);
	if (ret) {
		if (!ts->failing)
			printk(KERN_ERR HYN_NAME ": frame read failed %d\n", ret);
		ts->failing = true;
		return IRQ_HANDLED;
	}
	ts->failing = false;
	points = ts->buf[2] & 0x0f;
	if (points > ts->max_touch)
		return IRQ_HANDLED;
	for (n = 0; n < ts->max_touch; n++) {
		u8 *p = ts->buf + HYN_POINTS_OFF + HYN_POINT_LEN * n;

		if (p[2] >> 4 >= HYN_MAX_ID)
			break;
		c = &ts->contacts[n];
		c->x = ((p[0] & 0x0f) << 8) | p[1];
		c->y = ((p[2] & 0x0f) << 8) | p[3];
		c->flag = p[0] >> 6;
		c->id = p[2] >> 4;
		c->p = p[4];
		c->area = p[5] >> 4;
	}
	if (!n) {
		for (i = 0; i < ts->max_touch; i++)
			ts->contacts[i].down = 0;
		return IRQ_HANDLED;
	}
	for (i = 0; i < n; i++) {
		c = &ts->contacts[i];
		if (i >= points || (c->flag & ~2)) {
			c->down = 0;
			continue;
		}
		if (!c->down)
			hyn_report(ts, c);
		if (++c->down >= 2)
			c->down = 0;
	}
	if (points) {
		input_report_key(input, BTN_TOUCH, 1);
	} else {
		for (i = 0; i < ts->max_touch; i++)
			ts->contacts[i].down = 0;
		input_report_key(input, BTN_TOUCH, 0);
		input_mt_sync(input);
	}
	input_sync(input);
	return IRQ_HANDLED;
}

static void hyn_suspend(struct hyn_ts *ts)
{
	int ret;

	cancel_work_sync(&ts->resume_work);
	if (ts->suspended)
		return;
	disable_irq(ts->irq);
	ret = hyn_write(ts, HYN_REG_SLEEP, HYN_SLEEP_DEEP);
	if (ret)
		printk(KERN_ERR HYN_NAME ": sleep write failed %d\n", ret);
	hyn_power_off(ts);
	ts->suspended = true;
}

static void hyn_resume_work(struct work_struct *work)
{
	struct hyn_ts *ts = container_of(work, struct hyn_ts, resume_work);
	u8 id = 0;
	int i, ret;

	if (!ts->suspended)
		return;
	for (i = 0; i < ts->max_touch; i++)
		ts->contacts[i].down = 0;
	input_mt_sync(ts->input);
	input_report_key(ts->input, BTN_TOUCH, 0);
	input_sync(ts->input);
	if (hyn_power_on(ts))
		return;
	hyn_reset(ts);
	ret = hyn_read(ts, HYN_REG_CHIP_ID, &id, 1);
	if (ret || id != ts->chip_id)
		printk(KERN_ERR HYN_NAME ": chip id after unblank: read %d, 0x%02x, want 0x%02x\n", ret, id,
		       ts->chip_id);
	enable_irq(ts->irq);
	ts->suspended = false;
}

static int hyn_fb_event(struct notifier_block *nb, unsigned long event, void *data)
{
	struct hyn_ts *ts = container_of(nb, struct hyn_ts, fb_notif);
	struct fb_event *ev = data;
	int blank;

	if (event != FB_EVENT_BLANK)
		return 0;
	blank = *(int *)ev->data;
	if (blank == FB_BLANK_UNBLANK)
		queue_work(ts->wq, &ts->resume_work);
	else if (blank == FB_BLANK_POWERDOWN)
		hyn_suspend(ts);
	return 0;
}

static int hyn_params(void)
{
	if (cst_max_touch_number < 1 || cst_max_touch_number > HYN_MAX_TOUCH) {
		printk(KERN_ERR HYN_NAME ": cst_max_touch_number %d, want 1 or 2\n", cst_max_touch_number);
		return -EINVAL;
	}
	if (cst_x_coords_max <= cst_x_coords_min || cst_y_coords_max <= cst_y_coords_min) {
		printk(KERN_ERR HYN_NAME ": coords x %d..%d y %d..%d, want max above min\n", cst_x_coords_min,
		       cst_x_coords_max, cst_y_coords_min, cst_y_coords_max);
		return -EINVAL;
	}
	if (cst_x_coords_flip || cst_y_coords_flip || cst_x_y_coords_exchange || cst_power_en_gpio != -1) {
		printk(KERN_ERR HYN_NAME ": flip %d %d, exchange %d, power_en_gpio %d: not supported\n",
		       cst_x_coords_flip, cst_y_coords_flip, cst_x_y_coords_exchange, cst_power_en_gpio);
		return -EINVAL;
	}
	return 0;
}

static int hyn_identify(struct hyn_ts *ts)
{
	static const u8 regs[] = { HYN_REG_CHIP_ID, HYN_REG_FW_VER, HYN_REG_PROJECT_ID };
	u8 id[ARRAY_SIZE(regs)];
	int i, ret;

	for (i = 0; i < (int)ARRAY_SIZE(regs); i++) {
		ret = hyn_read(ts, regs[i], &id[i], 1);
		if (ret) {
			printk(KERN_ERR HYN_NAME ": no answer at %d-%04x register 0x%02x: %d\n", cst_i2c_bus_num,
			       ts->client->addr, regs[i], ret);
			return ret;
		}
	}
	if (id[0] == 0x00 || id[0] == 0xff) {
		printk(KERN_ERR HYN_NAME ": no chip id at register 0x%02x: 0x%02x\n", HYN_REG_CHIP_ID, id[0]);
		return -ENODEV;
	}
	ts->chip_id = id[0];
	ts->fw_ver = id[1];
	ts->project_id = id[2];
	return 0;
}

static int hyn_input(struct hyn_ts *ts)
{
	struct input_dev *input = input_allocate_device();
	int ret;

	if (!input) {
		printk(KERN_ERR HYN_NAME ": no memory for the input device\n");
		return -ENOMEM;
	}
	input->name = HYN_NAME;
	input->id.bustype = BUS_I2C;
	input->dev.parent = &ts->client->dev;
	__set_bit(EV_SYN, input->evbit);
	__set_bit(EV_KEY, input->evbit);
	__set_bit(EV_ABS, input->evbit);
	__set_bit(BTN_TOUCH, input->keybit);
	__set_bit(INPUT_PROP_DIRECT, input->propbit);
	input_set_abs_params(input, ABS_MT_TRACKING_ID, 0, 15, 0, 0);
	input_set_abs_params(input, ABS_MT_POSITION_X, ts->x0, ts->x1, 0, 0);
	input_set_abs_params(input, ABS_MT_POSITION_Y, ts->y0, ts->y1, 0, 0);
	input_set_abs_params(input, ABS_MT_TOUCH_MAJOR, 0, 255, 0, 0);
	input_set_abs_params(input, ABS_MT_PRESSURE, 0, 255, 0, 0);
	ret = input_register_device(input);
	if (ret) {
		printk(KERN_ERR HYN_NAME ": input register failed %d\n", ret);
		input_free_device(input);
		return ret;
	}
	ts->input = input;
	return 0;
}

static void hyn_supply_put(struct hyn_ts *ts)
{
	hyn_power_off(ts);
	if (regulator_count_voltages(ts->vdd) > 0)
		regulator_set_voltage(ts->vdd, 0, HYN_VDD_MAX_UV);
	regulator_put(ts->vdd);
}

static int hyn_supply(struct hyn_ts *ts)
{
	int ret;

	ts->vdd = regulator_get(&ts->client->dev, cst_regulator_name);
	if (IS_ERR(ts->vdd)) {
		ret = PTR_ERR(ts->vdd);
		printk(KERN_ERR HYN_NAME ": no supply %s: %d\n", cst_regulator_name, ret);
		return ret;
	}
	if (regulator_count_voltages(ts->vdd) > 0) {
		ret = regulator_set_voltage(ts->vdd, HYN_VDD_MIN_UV, HYN_VDD_MAX_UV);
		if (ret) {
			printk(KERN_ERR HYN_NAME ": supply %s voltage failed %d\n", cst_regulator_name, ret);
			regulator_put(ts->vdd);
			return ret;
		}
	}
	ret = hyn_power_on(ts);
	if (ret)
		hyn_supply_put(ts);
	return ret;
}

static int __init hyn_init(void)
{
	struct i2c_board_info info = { I2C_BOARD_INFO("i2c-cst8xx", 0) };
	struct i2c_adapter *adapter;
	struct hyn_ts *ts;
	int ret = hyn_params();

	if (ret)
		return ret;
	ts = kzalloc(sizeof(*ts), GFP_KERNEL);
	if (!ts) {
		printk(KERN_ERR HYN_NAME ": no memory\n");
		return -ENOMEM;
	}
	ts->max_touch = cst_max_touch_number;
	ts->x0 = cst_x_coords_min;
	ts->x1 = cst_x_coords_max - 1;
	ts->y0 = cst_y_coords_min;
	ts->y1 = cst_y_coords_max - 1;
	ts->reset_gpio = cst_reset_gpio;
	ts->irq_gpio = cst_irq_gpio;
	INIT_WORK(&ts->resume_work, hyn_resume_work);

	adapter = i2c_get_adapter(cst_i2c_bus_num);
	if (!adapter) {
		printk(KERN_ERR HYN_NAME ": no i2c bus %d\n", cst_i2c_bus_num);
		ret = -ENODEV;
		goto err_free;
	}
	info.addr = cst_i2c_addr;
	ts->client = i2c_new_device(adapter, &info);
	i2c_put_adapter(adapter);
	if (!ts->client) {
		printk(KERN_ERR HYN_NAME ": no i2c device %d-%04x\n", cst_i2c_bus_num, cst_i2c_addr);
		ret = -ENODEV;
		goto err_free;
	}
	ret = gpio_request(ts->reset_gpio, "tp_reset");
	if (ret) {
		printk(KERN_ERR HYN_NAME ": reset pin %d: %d\n", ts->reset_gpio, ret);
		goto err_client;
	}
	ret = gpio_request(ts->irq_gpio, "tp_irq");
	if (ret) {
		printk(KERN_ERR HYN_NAME ": interrupt pin %d: %d\n", ts->irq_gpio, ret);
		goto err_reset;
	}
	ret = hyn_supply(ts);
	if (ret)
		goto err_irq_pin;
	hyn_reset(ts);
	ret = hyn_identify(ts);
	if (ret)
		goto err_supply;
	ts->wq = create_singlethread_workqueue("hyn_wq");
	if (!ts->wq) {
		printk(KERN_ERR HYN_NAME ": no workqueue\n");
		ret = -ENOMEM;
		goto err_supply;
	}
	ret = hyn_input(ts);
	if (ret)
		goto err_wq;
	ts->irq = gpio_to_irq(ts->irq_gpio);
	if (ts->irq < 0) {
		ret = ts->irq;
		printk(KERN_ERR HYN_NAME ": no interrupt for pin %d: %d\n", ts->irq_gpio, ret);
		goto err_input;
	}
	ret = request_threaded_irq(ts->irq, NULL, hyn_irq, IRQF_TRIGGER_FALLING | IRQF_ONESHOT, HYN_NAME, ts);
	if (ret) {
		printk(KERN_ERR HYN_NAME ": interrupt %d: %d\n", ts->irq, ret);
		goto err_input;
	}
	ts->fb_notif.notifier_call = hyn_fb_event;
	ret = fb_register_client(&ts->fb_notif);
	if (ret) {
		printk(KERN_ERR HYN_NAME ": fb notifier failed %d\n", ret);
		goto err_irq;
	}
	hyn = ts;
	printk(KERN_INFO HYN_NAME ": chip 0x%02x firmware 0x%02x project 0x%02x, x %d..%d y %d..%d, contacts %d\n",
	       ts->chip_id, ts->fw_ver, ts->project_id, ts->x0, ts->x1, ts->y0, ts->y1, ts->max_touch);
	return 0;

err_irq:
	free_irq(ts->irq, ts);
err_input:
	input_unregister_device(ts->input);
err_wq:
	destroy_workqueue(ts->wq);
err_supply:
	hyn_supply_put(ts);
err_irq_pin:
	gpio_free(ts->irq_gpio);
err_reset:
	gpio_free(ts->reset_gpio);
err_client:
	i2c_unregister_device(ts->client);
err_free:
	kfree(ts);
	printk(KERN_ERR HYN_NAME ": load failed %d\n", ret);
	return ret;
}

static void __exit hyn_exit(void)
{
	struct hyn_ts *ts = hyn;

	fb_unregister_client(&ts->fb_notif);
	cancel_work_sync(&ts->resume_work);
	destroy_workqueue(ts->wq);
	free_irq(ts->irq, ts);
	input_unregister_device(ts->input);
	hyn_supply_put(ts);
	gpio_free(ts->irq_gpio);
	gpio_free(ts->reset_gpio);
	i2c_unregister_device(ts->client);
	kfree(ts);
	hyn = NULL;
}

module_init(hyn_init);
module_exit(hyn_exit);

MODULE_DESCRIPTION("CST8xx touch panel of the " HYN_BOARD);
MODULE_AUTHOR("Mattia D'Oronzo <doronzomattia26@icloud.com>");
MODULE_LICENSE("GPL v2");
