/* SPDX-License-Identifier: GPL-2.0 */
#ifndef FUNEOS_DROID_H
#define FUNEOS_DROID_H

#include <linux/kernel.h>
#include <linux/kallsyms.h>
#include <linux/string.h>
#include <linux/usb/composite.h>

#define DROID_NO_REQUEST 0xff

struct android_usb_function {
	char *name;
	void *config;
	struct device *dev;
	char *dev_name;
	struct device_attribute **attributes;
	struct list_head enabled_list;
	int (*init)(struct android_usb_function *, struct usb_composite_dev *);
	void (*cleanup)(struct android_usb_function *);
	void (*enable)(struct android_usb_function *);
	void (*disable)(struct android_usb_function *);
	int (*bind_config)(struct android_usb_function *, struct usb_configuration *);
	void (*unbind_config)(struct android_usb_function *, struct usb_configuration *);
	int (*ctrlrequest)(struct android_usb_function *, struct usb_composite_dev *, const struct usb_ctrlrequest *);
};

static inline void droid_layout(void)
{
	BUILD_BUG_ON(offsetof(struct android_usb_function, bind_config) != 44);
	BUILD_BUG_ON(offsetof(struct android_usb_function, unbind_config) != 48);
	BUILD_BUG_ON(offsetof(struct android_usb_function, ctrlrequest) != 52);
}

static inline void *droid_known(const char *name, unsigned size)
{
	unsigned long at = kallsyms_lookup_name(name);
	char have[KSYM_SYMBOL_LEN], want[KSYM_SYMBOL_LEN];

	if (!at) {
		pr_err(KBUILD_MODNAME ": no %s\n", name);
		return NULL;
	}
	if (size) {
		sprint_symbol(have, at);
		snprintf(want, sizeof(want), "%s+0x0/0x%x", name, size);
		if (strcmp(have, want)) {
			pr_err(KBUILD_MODNAME ": %s, want %s\n", have, want);
			return NULL;
		}
	}
	return (void *)at;
}

static inline int droid_first(struct android_usb_function *e, struct usb_composite_dev *cdev,
			      const struct usb_ctrlrequest *c)
{
	struct usb_ctrlrequest *w = (struct usb_ctrlrequest *)c;
	bool vendor_out = (c->bRequestType & (USB_TYPE_MASK | USB_DIR_IN)) == (USB_TYPE_VENDOR | USB_DIR_OUT);
	bool endpoint = (c->bRequestType & USB_RECIP_MASK) == USB_RECIP_ENDPOINT;

	if (vendor_out || endpoint) {
		w->bRequestType = (c->bRequestType & USB_DIR_IN) | USB_TYPE_VENDOR | USB_RECIP_DEVICE;
		w->bRequest = DROID_NO_REQUEST;
	}
	return -EOPNOTSUPP;
}

#endif
