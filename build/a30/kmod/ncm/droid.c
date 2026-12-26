// SPDX-License-Identifier: GPL-2.0
#include <linux/module.h>
#include <linux/uaccess.h>
#include <linux/mutex.h>
#include <linux/netdevice.h>
#include "droid.h"
#include "u_ether.h"

struct android_dev {
	struct android_usb_function **functions;
	struct list_head enabled_functions;
	struct usb_composite_dev *cdev;
	struct device *dev;
	bool enabled;
	int disable_depth;
	struct mutex mutex;
};

static const char * const names[] = {
	"ffs", "adb", "acm", "mtp", "ptp", "rndis", "mass_storage", "accessory", "audio_func",
};

static struct eth_dev *eth;
static u8 host_mac[ETH_ALEN];

static int bind_config(struct android_usb_function *f, struct usb_configuration *c)
{
	u8 was = c->next_interface_id;
	int i, r = ncm_bind_config(c, host_mac, eth);

	if (!r)
		return 0;
	pr_err("funeos-ncm: bind failed, %d\n", r);
	for (i = was; i < c->next_interface_id && i < MAX_CONFIG_INTERFACES; i++)
		c->interface[i] = NULL;
	c->next_interface_id = was;
	return 0;
}

static struct android_usb_function ncm_function = {
	.name = "ncm",
	.bind_config = bind_config,
	.ctrlrequest = droid_first,
};

static struct android_usb_function *list[ARRAY_SIZE(names) + 2];

static int peek(void *to, const void *from, size_t n)
{
	return from && !probe_kernel_read(to, from, n) ? 0 : -EFAULT;
}

static int look(struct android_dev *d, struct android_usb_function **stock)
{
	struct android_usb_function **at, *f;
	char *name, text[16];
	size_t n;
	int i;

	if (peek(&at, &d->functions, sizeof(at)) || at != stock)
		return -ENOEXEC;
	for (i = 0; i < ARRAY_SIZE(names); i++) {
		n = strlen(names[i]) + 1;
		if (peek(&f, &stock[i], sizeof(f)) || peek(&name, &f->name, sizeof(name)) || peek(text, name, n) ||
		    memcmp(text, names[i], n))
			return -ENOEXEC;
		list[i] = f;
	}
	if (peek(&f, &stock[i], sizeof(f)) || f)
		return -ENOEXEC;
	return 0;
}

static int ready(struct android_dev *d, struct android_usb_function **stock)
{
	if (look(d, stock))
		return -ENOEXEC;
	return d->enabled || !d->cdev || !d->cdev->gadget ? -EBUSY : 0;
}

static int __init ncm_init(void)
{
	struct android_dev **at = droid_known("_android_dev", 0);
	struct android_usb_function **stock = droid_known("supported_functions", 0);
	struct android_dev *d;
	int r;

	BUILD_BUG_ON(offsetof(struct android_dev, enabled) != 20 || offsetof(struct android_dev, mutex) != 28);
	BUILD_BUG_ON(sizeof(names[0]) * ARRAY_SIZE(names) != 36);
	droid_layout();
	if (!stock || peek(&d, at, sizeof(d)) || !d || look(d, stock)) {
		pr_err("funeos-ncm: not the usb driver this was made for\n");
		return -ENOEXEC;
	}
	mutex_lock(&d->mutex);
	r = ready(d, stock);
	mutex_unlock(&d->mutex);
	if (r)
		goto out;
	eth = gether_setup_name(d->cdev->gadget, host_mac, "usb");
	if (IS_ERR(eth)) {
		r = PTR_ERR(eth);
		goto out;
	}
	mutex_lock(&d->mutex);
	r = ready(d, stock);
	if (!r) {
		list[ARRAY_SIZE(names)] = &ncm_function;
		smp_wmb();
		ACCESS_ONCE(d->functions) = list;
	}
	mutex_unlock(&d->mutex);
	if (r)
		gether_cleanup(eth);
out:
	if (r)
		pr_err("funeos-ncm: not added, %d\n", r);
	else
		pr_info("funeos-ncm: added\n");
	return r;
}
module_init(ncm_init);

MODULE_LICENSE("GPL");
