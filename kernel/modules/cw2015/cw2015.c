// SPDX-License-Identifier: GPL-2.0
// Changed for funeOS by seilent, 2026
// Copyright (C) 2012, RockChip
// Copyright (C) 2020, Tobias Schramm
// Authors: xuhuicong <xhc@rock-chips.com>
// Authors: Tobias Schramm <t.schramm@manjaro.org>
// Copyright (C) 2012, CellWise
// Authors: ChenGang <ben.chen@cellwise-semi.com>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/i2c.h>
#include <linux/jiffies.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/mutex.h>
#include <linux/notifier.h>
#include <linux/power_supply.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/workqueue.h>

extern const struct kernel_param_ops param_gpio_ops;
extern struct i2c_client *i2c_register_device(struct i2c_board_info *info, int busnum);

#define REG_VCELL		0x02
#define REG_SOC			0x04
#define REG_RRT_ALERT		0x06
#define REG_CONFIG		0x08
#define REG_MODE		0x0a
#define REG_BATINFO		0x10
#define REG_HIGH_SOC		0x4f

#define CONFIG_UPDATE_FLG	0x02
#define CONFIG_ATHD_MASK	0xf8
#define MODE_SLEEP		0xc0
#define MODE_NORMAL		0x00
#define MODE_RESTART		0x0f

#define SIZE_BATINFO		64

#define POLL_MS			5000
#define RETRY_MS		1000
#define FULL_POLLS		(420 * 1000 / POLL_MS)

#define HIGH_SOC_SHORT		0x80
#define HIGH_SOC_MASK		0x7f

struct cw_bat_platform_data {
	u8 *cw_bat_config_info;
};

struct cw_battery {
	struct i2c_client *client;
	struct workqueue_struct *battery_workqueue;
	struct delayed_work battery_delay_work;
	struct cw_bat_platform_data *plat_data;
	struct power_supply *rk_bat;
	struct notifier_block psy_notif;
	int charger_mode;
	int capacity;
	int voltage;
	int status;
	int time_to_empty;
	int change;
	bool failing;
	bool asleep;
	bool over_100;
};

static int i2c_bus_num = -1;
static int int_gpio = -1;
static char fuel_gauge[200];

module_param_string(fuel_gauge, fuel_gauge, sizeof(fuel_gauge), 0644);
module_param(i2c_bus_num, int, 0644);
module_param_cb(int_gpio, &param_gpio_ops, &int_gpio, 0644);

static u8 cw_bat_config_info[SIZE_BATINFO];

static struct cw_bat_platform_data cw_bat_platdata;

static struct i2c_board_info cw2015_board_info = {
	I2C_BOARD_INFO("cw201x", 0x62),
};

static struct i2c_client *cw2015_dev;
static u8 *config_info;
static bool user_config_update;
static DEFINE_MUTEX(cw_lock);

static u8 last_charger_high_soc = 96;
static u8 mark_no_charger_full;
static int last_real_soc;
static int charging_time_loop;

static struct power_supply *chrg_ac_psy;
static struct power_supply *chrg_usb_psy;

static int cw_write(struct i2c_client *client, u8 reg, u8 *buf)
{
	return i2c_smbus_write_i2c_block_data(client, reg, 1, buf);
}

static int cw_read(struct i2c_client *client, u8 reg, u8 *buf)
{
	return i2c_smbus_read_i2c_block_data(client, reg, 1, buf);
}

static int cw_update_config_info(struct cw_battery *cw_bat)
{
	u8 reg_val, reset_val;
	int ret, i;

	ret = cw_read(cw_bat->client, REG_MODE, &reg_val);
	if (ret < 0)
		return ret;
	reset_val = reg_val;
	if ((reg_val & MODE_SLEEP) == MODE_SLEEP) {
		printk(KERN_ERR "cw2015: gauge asleep, no profile written\n");
		return -EIO;
	}

	for (i = 0; i < SIZE_BATINFO; i++) {
		ret = cw_write(cw_bat->client, REG_BATINFO + i, &config_info[i]);
		if (ret < 0)
			return ret;
	}
	for (i = 0; i < SIZE_BATINFO; i++) {
		ret = cw_read(cw_bat->client, REG_BATINFO + i, &reg_val);
		if (ret < 0)
			return ret;
		if (reg_val != config_info[i]) {
			printk(KERN_ERR "cw2015: profile byte %d reads 0x%02x, written 0x%02x\n", i + 1, reg_val,
			       config_info[i]);
			return -EIO;
		}
	}

	ret = cw_read(cw_bat->client, REG_CONFIG, &reg_val);
	if (ret < 0)
		return ret;
	reg_val = (reg_val & 0x07) | CONFIG_UPDATE_FLG;
	ret = cw_write(cw_bat->client, REG_CONFIG, &reg_val);
	if (ret < 0)
		return ret;
	ret = cw_read(cw_bat->client, REG_CONFIG, &reg_val);
	if (ret < 0)
		return ret;
	if (!(reg_val & CONFIG_UPDATE_FLG) || (reg_val & CONFIG_ATHD_MASK)) {
		printk(KERN_ERR "cw2015: config reads 0x%02x after the profile\n", reg_val);
		return -EIO;
	}

	reset_val &= ~MODE_RESTART;
	reg_val = reset_val | MODE_RESTART;
	ret = cw_write(cw_bat->client, REG_MODE, &reg_val);
	if (ret < 0)
		return ret;
	msleep(10);
	ret = cw_write(cw_bat->client, REG_MODE, &reset_val);
	if (ret < 0)
		return ret;
	msleep(100);
	return 0;
}

static int cw_init(struct cw_battery *cw_bat)
{
	u8 reg_val = MODE_NORMAL;
	int ret, i;

	ret = cw_write(cw_bat->client, REG_MODE, &reg_val);
	if (ret < 0)
		return ret;

	ret = cw_read(cw_bat->client, REG_CONFIG, &reg_val);
	if (ret < 0)
		return ret;
	if (reg_val & CONFIG_ATHD_MASK) {
		reg_val &= 0x07;
		ret = cw_write(cw_bat->client, REG_CONFIG, &reg_val);
		if (ret < 0)
			return ret;
	}
	ret = cw_read(cw_bat->client, REG_CONFIG, &reg_val);
	if (ret < 0)
		return ret;

	if (!(reg_val & CONFIG_UPDATE_FLG)) {
		ret = cw_update_config_info(cw_bat);
		if (ret < 0)
			return ret;
	} else {
		for (i = 0; i < SIZE_BATINFO - 1; i++) {
			ret = cw_read(cw_bat->client, REG_BATINFO + i, &reg_val);
			if (ret < 0)
				return ret;
			if (config_info[i] != reg_val)
				break;
		}
		if (i < SIZE_BATINFO - 1) {
			ret = cw_update_config_info(cw_bat);
			if (ret < 0)
				return ret;
		}
	}

	msleep(10);
	for (i = 30; ; ) {
		ret = cw_read(cw_bat->client, REG_SOC, &reg_val);
		if (ret < 0)
			return ret;
		if (reg_val <= 100) {
			last_real_soc = reg_val;
			return 0;
		}
		msleep(120);
		if (--i == 0)
			break;
	}

	printk(KERN_ERR "cw2015: capacity %d after 3.6 s\n", reg_val);
	return -ETIMEDOUT;
}

static int cw_por(struct cw_battery *cw_bat)
{
	u8 reset_val = MODE_SLEEP;
	int ret;

	ret = cw_write(cw_bat->client, REG_MODE, &reset_val);
	if (ret < 0)
		return ret;
	msleep(10);
	reset_val = MODE_NORMAL;
	ret = cw_write(cw_bat->client, REG_MODE, &reset_val);
	if (ret < 0)
		return ret;
	return cw_init(cw_bat);
}

static int cw_get_capacity(struct cw_battery *cw_bat, int *capacity)
{
	u8 reg_val[2], new_high;
	int cw_capacity, real_soc, remainder, full, ui_soc, ui_100, ret;

	ret = i2c_smbus_read_i2c_block_data(cw_bat->client, REG_SOC, 2, reg_val);
	if (ret < 0)
		return ret;

	real_soc = reg_val[0];
	remainder = reg_val[1];

	if (real_soc > 100) {
		if (!cw_bat->over_100)
			printk(KERN_ERR "cw2015: capacity %d is over 100\n", real_soc);
		cw_bat->over_100 = true;
		last_real_soc = -ENODATA;
		*capacity = -ENODATA;
		return 0;
	}
	cw_bat->over_100 = false;

	full = mark_no_charger_full == 1 ? last_charger_high_soc : 100;
	ui_100 = (real_soc << 8) + remainder;
	ui_soc = ui_100 * 100 / (full << 8);
	if (ui_soc < 100) {
		int frac = ui_100 * 10000 / (full << 8) % 100;

		if (frac < 30 || frac > 70) {
			if (ui_soc >= cw_bat->capacity - 1 && ui_soc <= cw_bat->capacity + 1)
				ui_soc = cw_bat->capacity;
		}
	} else {
		ui_soc = 100;
	}

	if (cw_bat->charger_mode > 0 && real_soc >= 96) {
		if (last_real_soc < real_soc) {
			charging_time_loop = 0;
		} else if (++charging_time_loop > FULL_POLLS) {
			cw_capacity = max(real_soc, last_real_soc);
			last_charger_high_soc = cw_capacity;
			mark_no_charger_full = (u8)cw_capacity != 100;
			new_high = mark_no_charger_full << 7 | cw_capacity;
			charging_time_loop = 0;
			ret = cw_write(cw_bat->client, REG_HIGH_SOC, &new_high);
			if (ret < 0)
				return ret;
		}
		if (last_real_soc == 100) {
			new_high = 100;
			last_charger_high_soc = 100;
			mark_no_charger_full = 0;
			ret = cw_write(cw_bat->client, REG_HIGH_SOC, &new_high);
			if (ret < 0)
				return ret;
		}
	} else {
		charging_time_loop = 0;
	}

	last_real_soc = real_soc;
	*capacity = ui_soc;
	return 0;
}

static int cw_get_vol(struct cw_battery *cw_bat)
{
	u8 reg_val[2];
	u16 value16, value16_1, value16_2, value16_3;
	int ret;

	ret = i2c_smbus_read_i2c_block_data(cw_bat->client, REG_VCELL, 2, reg_val);
	if (ret < 0)
		return ret;
	value16 = (reg_val[0] << 8) + reg_val[1];

	ret = i2c_smbus_read_i2c_block_data(cw_bat->client, REG_VCELL, 2, reg_val);
	if (ret < 0)
		return ret;
	value16_1 = (reg_val[0] << 8) + reg_val[1];

	ret = i2c_smbus_read_i2c_block_data(cw_bat->client, REG_VCELL, 2, reg_val);
	if (ret < 0)
		return ret;
	value16_2 = (reg_val[0] << 8) + reg_val[1];

	if (value16 > value16_1)
		swap(value16, value16_1);
	if (value16_1 > value16_2)
		value16_1 = value16_2;
	value16_3 = value16 > value16_1 ? value16 : value16_1;

	return value16_3 * 312 / 1024;
}

static int cw_get_time_to_empty(struct cw_battery *cw_bat)
{
	u8 reg_val;
	u16 value16;
	int ret;

	ret = cw_read(cw_bat->client, REG_RRT_ALERT, &reg_val);
	if (ret < 0)
		return ret;
	value16 = reg_val;
	ret = cw_read(cw_bat->client, REG_RRT_ALERT + 1, &reg_val);
	if (ret < 0)
		return ret;
	value16 = ((value16 << 8) + reg_val) & 0x1fff;
	return value16;
}

static int cw_update_vol(struct cw_battery *cw_bat)
{
	int voltage = cw_get_vol(cw_bat);

	if (voltage < 0)
		return voltage;
	if (abs(cw_bat->voltage - voltage) > 100)
		cw_bat->change = 1;
	cw_bat->voltage = voltage;
	return 0;
}

static int cw_update_time_to_empty(struct cw_battery *cw_bat)
{
	int rrt = cw_get_time_to_empty(cw_bat);

	if (rrt < 0)
		return rrt;
	if (cw_bat->time_to_empty != rrt) {
		cw_bat->time_to_empty = rrt;
		cw_bat->change = 1;
	}
	return 0;
}

static int cw_psy_type(struct device *dev, const void *data)
{
	struct power_supply *psy = dev_get_drvdata(dev);

	return psy->desc->type == *(const enum power_supply_type *)data;
}

static struct power_supply *cw_find_psy(enum power_supply_type type)
{
	struct device *dev = class_find_device(power_supply_class, NULL, &type, cw_psy_type);

	return dev ? dev_get_drvdata(dev) : NULL;
}

static void cw_update_charge_status(struct cw_battery *cw_bat)
{
	union power_supply_propval val;
	int usb_online = 0, ac_online = 0, usb_current = 500;
	int mode;

	if (!chrg_usb_psy)
		chrg_usb_psy = cw_find_psy(POWER_SUPPLY_TYPE_USB);
	if (!chrg_ac_psy)
		chrg_ac_psy = cw_find_psy(POWER_SUPPLY_TYPE_MAINS);

	if (chrg_usb_psy) {
		if (!power_supply_get_property(chrg_usb_psy, POWER_SUPPLY_PROP_ONLINE, &val))
			usb_online = val.intval;
		if (!power_supply_get_property(chrg_usb_psy, POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT_MAX, &val))
			usb_current = val.intval;
	}
	if (chrg_ac_psy) {
		if (!power_supply_get_property(chrg_ac_psy, POWER_SUPPLY_PROP_ONLINE, &val))
			ac_online = val.intval;
	}

	mode = (usb_online | ac_online) ? usb_current > 0 : 0;
	if (cw_bat->charger_mode != mode) {
		cw_bat->charger_mode = mode;
		cw_bat->change = 1;
	}
}

static void cw_update_status(struct cw_battery *cw_bat)
{
	int status;

	if (cw_bat->charger_mode > 0 && cw_bat->capacity < 0)
		status = -ENODATA;
	else if (cw_bat->charger_mode > 0)
		status = cw_bat->capacity < 100 ? POWER_SUPPLY_STATUS_CHARGING : POWER_SUPPLY_STATUS_FULL;
	else
		status = POWER_SUPPLY_STATUS_DISCHARGING;

	if (cw_bat->status != status) {
		cw_bat->status = status;
		cw_bat->change = 1;
	}
}

static int cw_bat_poll(struct cw_battery *cw_bat)
{
	u8 reg_val;
	int ret, capacity;

	if (user_config_update) {
		user_config_update = false;
		ret = cw_update_config_info(cw_bat);
		if (ret < 0) {
			printk(KERN_ERR "cw2015: config_info profile not loaded %d\n", ret);
			return ret;
		}
	}

	ret = cw_read(cw_bat->client, REG_MODE, &reg_val);
	if (ret < 0)
		return ret;
	if ((reg_val & MODE_SLEEP) == MODE_SLEEP) {
		ret = cw_por(cw_bat);
		if (ret == -ETIMEDOUT)
			cw_bat->over_100 = true;
		else if (ret < 0)
			return ret;
		else
			printk(KERN_INFO "cw2015: gauge was asleep, restarted\n");
	}

	ret = cw_get_capacity(cw_bat, &capacity);
	if (ret < 0)
		return ret;
	if (cw_bat->capacity != capacity) {
		cw_bat->capacity = capacity;
		cw_bat->change = 1;
	}

	ret = cw_update_vol(cw_bat);
	if (ret < 0)
		return ret;
	cw_update_charge_status(cw_bat);
	cw_update_status(cw_bat);
	return cw_update_time_to_empty(cw_bat);
}

static void cw_no_data(struct cw_battery *cw_bat)
{
	if (cw_bat->capacity != -ENODATA || cw_bat->voltage != -ENODATA || cw_bat->time_to_empty != -ENODATA)
		cw_bat->change = 1;
	cw_bat->capacity = cw_bat->voltage = cw_bat->time_to_empty = -ENODATA;
	last_real_soc = -ENODATA;
	cw_update_charge_status(cw_bat);
	cw_update_status(cw_bat);
}

static void cw_bat_work(struct work_struct *work)
{
	struct cw_battery *cw_bat = container_of(work, struct cw_battery, battery_delay_work.work);
	int ret;

	mutex_lock(&cw_lock);
	ret = cw_bat_poll(cw_bat);
	if (ret < 0)
		cw_no_data(cw_bat);
	mutex_unlock(&cw_lock);
	if (ret < 0 && !cw_bat->failing)
		printk(KERN_ERR "cw2015: gauge read failed %d\n", ret);
	cw_bat->failing = ret < 0;

	if (cw_bat->change == 1) {
		power_supply_changed(cw_bat->rk_bat);
		cw_bat->change = 0;
	}

	queue_delayed_work(cw_bat->battery_workqueue, &cw_bat->battery_delay_work,
			   msecs_to_jiffies(ret < 0 ? RETRY_MS : POLL_MS));
}

static int cw_psy_event(struct notifier_block *nb, unsigned long event, void *data)
{
	struct cw_battery *cw_bat = container_of(nb, struct cw_battery, psy_notif);

	if (event == PSY_EVENT_PROP_CHANGED && data != cw_bat->rk_bat && !READ_ONCE(cw_bat->asleep))
		mod_delayed_work(cw_bat->battery_workqueue, &cw_bat->battery_delay_work, 0);
	return NOTIFY_OK;
}

static int cw_battery_get_property(struct power_supply *psy, enum power_supply_property psp,
				   union power_supply_propval *val)
{
	struct cw_battery *cw_bat = power_supply_get_drvdata(psy);
	int v;

	switch (psp) {
	case POWER_SUPPLY_PROP_CAPACITY:
		v = cw_bat->capacity;
		break;
	case POWER_SUPPLY_PROP_STATUS:
		v = cw_bat->status;
		break;
	case POWER_SUPPLY_PROP_HEALTH:
		v = POWER_SUPPLY_HEALTH_GOOD;
		break;
	case POWER_SUPPLY_PROP_PRESENT:
		v = cw_bat->voltage < 0 ? cw_bat->voltage : cw_bat->voltage > 0;
		break;
	case POWER_SUPPLY_PROP_VOLTAGE_NOW:
		v = cw_bat->voltage < 0 ? cw_bat->voltage : cw_bat->voltage * 1000;
		break;
	case POWER_SUPPLY_PROP_TIME_TO_EMPTY_NOW:
		v = cw_bat->time_to_empty;
		break;
	case POWER_SUPPLY_PROP_TECHNOLOGY:
		v = POWER_SUPPLY_TECHNOLOGY_LION;
		break;
	default:
		return -EINVAL;
	}
	if (v < 0)
		return v;
	val->intval = v;
	return 0;
}

static enum power_supply_property cw_battery_properties[] = {
	POWER_SUPPLY_PROP_CAPACITY,
	POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_HEALTH,
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_TIME_TO_EMPTY_NOW,
	POWER_SUPPLY_PROP_TECHNOLOGY,
};

static ssize_t write_config_info(struct device *dev, struct device_attribute *attr,
				 const char *buf, size_t count)
{
	u8 info[SIZE_BATINFO];
	unsigned int val;
	int i, used;

	for (i = 0; i < SIZE_BATINFO; i++) {
		if (sscanf(buf, "%x%n", &val, &used) != 1 || val > 0xff)
			return -EINVAL;
		info[i] = val;
		buf += used;
	}
	mutex_lock(&cw_lock);
	memcpy(config_info, info, SIZE_BATINFO);
	user_config_update = true;
	mutex_unlock(&cw_lock);
	return count;
}

static DEVICE_ATTR(config_info, 0200, NULL, write_config_info);

static struct attribute *sysfs_attributes[] = {
	&dev_attr_config_info.attr,
	NULL,
};

static const struct attribute_group sysfs_group = {
	.attrs = sysfs_attributes,
};

static int cw2015_probe(struct i2c_client *client, const struct i2c_device_id *id)
{
	struct power_supply_config psy_cfg = { 0 };
	struct power_supply_desc *psy_desc;
	struct cw_battery *cw_bat;
	u8 reg_val[2];
	int ret, capacity;

	cw_bat = devm_kzalloc(&client->dev, sizeof(*cw_bat), GFP_KERNEL);
	if (!cw_bat)
		return -ENOMEM;
	i2c_set_clientdata(client, cw_bat);

	cw_bat->plat_data = client->dev.platform_data;
	if (!cw_bat->plat_data || !cw_bat->plat_data->cw_bat_config_info) {
		printk(KERN_ERR "cw2015: no profile\n");
		return -EINVAL;
	}
	config_info = cw_bat->plat_data->cw_bat_config_info;

	cw_bat->client = client;
	cw_bat->capacity = -ENODATA;

	ret = cw_init(cw_bat);
	if (ret) {
		if (ret == -ETIMEDOUT) {
			reg_val[0] = MODE_SLEEP;
			cw_write(client, REG_MODE, reg_val);
		}
		printk(KERN_ERR "cw2015: gauge set-up failed %d\n", ret);
		return ret;
	}

	ret = cw_read(client, REG_HIGH_SOC, reg_val);
	if (ret < 0)
		goto err_data;
	if (reg_val[0] == config_info[SIZE_BATINFO - 1] || !(reg_val[0] & HIGH_SOC_MASK) ||
	    (reg_val[0] & HIGH_SOC_MASK) > 100) {
		reg_val[0] = 96;
		last_charger_high_soc = 96;
		mark_no_charger_full = 0;
		ret = cw_write(client, REG_HIGH_SOC, reg_val);
		if (ret < 0)
			goto err_data;
	} else {
		last_charger_high_soc = reg_val[0] & HIGH_SOC_MASK;
		mark_no_charger_full = reg_val[0] >> 7;
	}

	ret = cw_get_capacity(cw_bat, &capacity);
	if (ret < 0)
		goto err_data;
	cw_bat->capacity = capacity;

	ret = cw_update_vol(cw_bat);
	if (ret < 0)
		goto err_data;
	cw_update_charge_status(cw_bat);
	cw_update_status(cw_bat);
	ret = cw_update_time_to_empty(cw_bat);
	if (ret < 0)
		goto err_data;

	psy_desc = devm_kzalloc(&client->dev, sizeof(*psy_desc), GFP_KERNEL);
	if (!psy_desc) {
		ret = -ENOMEM;
		goto err_chrg;
	}
	psy_desc->name = "battery";
	psy_desc->type = POWER_SUPPLY_TYPE_BATTERY;
	psy_desc->properties = cw_battery_properties;
	psy_desc->num_properties = ARRAY_SIZE(cw_battery_properties);
	psy_desc->get_property = cw_battery_get_property;

	psy_cfg.drv_data = cw_bat;
	cw_bat->rk_bat = power_supply_register(&client->dev, psy_desc, &psy_cfg);
	if (IS_ERR(cw_bat->rk_bat)) {
		ret = PTR_ERR(cw_bat->rk_bat);
		printk(KERN_ERR "cw2015: power supply failed %d\n", ret);
		goto err_chrg;
	}

	ret = sysfs_create_group(&client->dev.kobj, &sysfs_group);
	if (ret) {
		printk(KERN_ERR "cw2015: config_info failed %d\n", ret);
		goto err_psy;
	}

	cw_bat->battery_workqueue = create_singlethread_workqueue("cwfg_gauge");
	if (!cw_bat->battery_workqueue) {
		printk(KERN_ERR "cw2015: no workqueue\n");
		ret = -ENOMEM;
		goto err_group;
	}
	INIT_DELAYED_WORK(&cw_bat->battery_delay_work, cw_bat_work);
	queue_delayed_work(cw_bat->battery_workqueue, &cw_bat->battery_delay_work, msecs_to_jiffies(50));
	cw_bat->psy_notif.notifier_call = cw_psy_event;
	ret = power_supply_reg_notifier(&cw_bat->psy_notif);
	if (ret) {
		printk(KERN_ERR "cw2015: power supply notifier failed %d\n", ret);
		goto err_work;
	}
	return 0;

err_work:
	cancel_delayed_work_sync(&cw_bat->battery_delay_work);
	destroy_workqueue(cw_bat->battery_workqueue);
err_group:
	sysfs_remove_group(&client->dev.kobj, &sysfs_group);
err_psy:
	power_supply_unregister(cw_bat->rk_bat);
	goto err_chrg;
err_data:
	printk(KERN_ERR "cw2015: gauge read failed %d\n", ret);
err_chrg:
	if (chrg_usb_psy)
		put_device(&chrg_usb_psy->dev);
	if (chrg_ac_psy)
		put_device(&chrg_ac_psy->dev);
	chrg_usb_psy = chrg_ac_psy = NULL;
	return ret;
}

static int cw2015_remove(struct i2c_client *client)
{
	struct cw_battery *cw_bat = i2c_get_clientdata(client);

	power_supply_unreg_notifier(&cw_bat->psy_notif);
	cancel_delayed_work_sync(&cw_bat->battery_delay_work);
	destroy_workqueue(cw_bat->battery_workqueue);
	sysfs_remove_group(&client->dev.kobj, &sysfs_group);
	power_supply_unregister(cw_bat->rk_bat);
	if (chrg_usb_psy)
		put_device(&chrg_usb_psy->dev);
	if (chrg_ac_psy)
		put_device(&chrg_ac_psy->dev);
	chrg_usb_psy = chrg_ac_psy = NULL;
	return 0;
}

static int cw_bat_suspend(struct device *dev)
{
	struct cw_battery *cw_bat = dev_get_drvdata(dev);

	WRITE_ONCE(cw_bat->asleep, true);
	cancel_delayed_work_sync(&cw_bat->battery_delay_work);
	return 0;
}

static int cw_bat_resume(struct device *dev)
{
	struct cw_battery *cw_bat = dev_get_drvdata(dev);

	WRITE_ONCE(cw_bat->asleep, false);
	queue_delayed_work(cw_bat->battery_workqueue, &cw_bat->battery_delay_work, 1);
	return 0;
}

static const struct dev_pm_ops cw_bat_pm_ops = {
	.suspend = cw_bat_suspend,
	.resume = cw_bat_resume,
};

static const struct i2c_device_id cw2015_id_table[] = {
	{ "cw201x", 0 },
	{ }
};

static struct i2c_driver cw2015_driver = {
	.driver = {
		.name = "cw201x",
		.owner = THIS_MODULE,
		.pm = &cw_bat_pm_ops,
	},
	.probe = cw2015_probe,
	.remove = cw2015_remove,
	.id_table = cw2015_id_table,
};

static int cw2015_dev_init(void)
{
	const char *s = fuel_gauge;
	int i;

	if (strlen(fuel_gauge) != SIZE_BATINFO * 3 - 1) {
		printk(KERN_ERR "cw2015: fuel_gauge is %d characters, want %d\n", (int)strlen(fuel_gauge),
		       SIZE_BATINFO * 3 - 1);
		return -EINVAL;
	}
	for (i = 0; i < SIZE_BATINFO; i++, s += 3) {
		if (hex2bin(&cw_bat_config_info[i], s, 1) || (i < SIZE_BATINFO - 1 && s[2] != ',')) {
			printk(KERN_ERR "cw2015: fuel_gauge byte %d is no hex byte\n", i + 1);
			return -EINVAL;
		}
	}

	cw_bat_platdata.cw_bat_config_info = cw_bat_config_info;
	cw2015_board_info.platform_data = &cw_bat_platdata;
	cw2015_dev = i2c_register_device(&cw2015_board_info, i2c_bus_num);
	if (!cw2015_dev) {
		printk(KERN_ERR "cw2015: i2c device on bus %d failed\n", i2c_bus_num);
		return -ENODEV;
	}
	return 0;
}

static int __init cw215_init(void)
{
	int ret;

	ret = cw2015_dev_init();
	if (ret)
		return ret;
	ret = i2c_add_driver(&cw2015_driver);
	if (ret) {
		printk(KERN_ERR "cw2015: driver register failed %d\n", ret);
		i2c_unregister_device(cw2015_dev);
		return ret;
	}
	if (!cw2015_dev->dev.driver) {
		printk(KERN_ERR "cw2015: probe failed\n");
		i2c_del_driver(&cw2015_driver);
		i2c_unregister_device(cw2015_dev);
		return -ENODEV;
	}
	return 0;
}
module_init(cw215_init);

static void __exit cw215_exit(void)
{
	i2c_unregister_device(cw2015_dev);
	i2c_del_driver(&cw2015_driver);
}
module_exit(cw215_exit);

MODULE_DESCRIPTION("CW2015 fuel gauge of the TempoTec V1 and the HiBy R1");
MODULE_AUTHOR("Mattia D'Oronzo <doronzomattia26@icloud.com>");
MODULE_LICENSE("GPL v2");
