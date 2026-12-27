// SPDX-License-Identifier: GPL-2.0
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/err.h>
#include <linux/rcupdate.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/platform_device.h>
#include <linux/usb/audio-v2.h>
#include <linux/usb/gadget.h>
#include <sound/core.h>
#include <sound/pcm.h>
#include "droid.h"

#define XFERS 4
#define CLOCK_ID 41
#define SELECTOR_ID 40
#define REQUEST_BYTES 66560
#define WIDE_BYTES 32768
#define CAPTURE_BYTES 131072

struct uac2_rtd_params;

struct uac2_req {
	struct uac2_rtd_params *pp;
	struct usb_request *req;
};

struct uac2_rtd_params {
	bool ep_enabled;
	size_t dma_bytes;
	unsigned char *dma_area;
	struct snd_pcm_substream *ss;
	ssize_t hw_ptr;
	void *rbuf;
	size_t period_size;
	unsigned max_psize;
	struct uac2_req ureq[XFERS];
	spinlock_t lock;
};

struct snd_uac2_chip {
	struct platform_device pdev;
	struct platform_driver pdrv;
	struct uac2_rtd_params p_prm;
	struct uac2_rtd_params c_prm;
	struct snd_card *card;
	struct snd_pcm *pcm;
	struct sock *sock;
};

struct audio_dev {
	u8 ac_intf, ac_alt;
	u8 as_out_intf, as_out_alt;
	u8 as_in_intf, as_in_alt;
	struct usb_ep *in_ep, *out_ep;
	struct usb_function func;
	struct snd_uac2_chip uac2;
};

static int (*sony_bind)(struct android_usb_function *, struct usb_configuration *);
static void (*sony_unbind)(struct android_usb_function *, struct usb_configuration *);
extern void composite_setup_complete(struct usb_ep *ep, struct usb_request *req);

static int (*sony_setup)(struct usb_function *, const struct usb_ctrlrequest *);
static int (*sony_set_alt)(struct usb_function *, unsigned, unsigned);
static void (*sony_disable)(struct usb_function *);
static void (*sony_data)(struct usb_ep *, struct usb_request *);
static DEFINE_SPINLOCK(stream_lock);
static bool stopped = true;
static struct android_usb_function *entry;
static struct audio_dev **dev_at;
static int *rate_at;
static bool lost;

static bool ready;
module_param(ready, bool, S_IRUGO);

static void rate_done(struct usb_ep *ep, struct usb_request *req)
{
	__le32 v;

	if (req->status || req->actual != sizeof(v))
		return;
	memcpy(&v, req->buf, sizeof(v));
	switch (le32_to_cpu(v)) {
	case 44100:
	case 48000:
	case 88200:
	case 96000:
	case 176400:
	case 192000:
		*rate_at = le32_to_cpu(v);
	}
}

static int host_set(struct audio_dev *a, struct usb_composite_dev *cdev, const struct usb_ctrlrequest *c)
{
	struct usb_request *req = cdev->req;
	u16 len = le16_to_cpu(c->wLength), index = le16_to_cpu(c->wIndex);
	bool rate = index >> 8 == CLOCK_ID && len == sizeof(__le32);

	if (c->bRequestType != (USB_DIR_OUT | USB_TYPE_CLASS | USB_RECIP_INTERFACE) || c->bRequest != UAC2_CS_CUR ||
	    le16_to_cpu(c->wValue) >> 8 != UAC2_CS_CONTROL_SAM_FREQ || (index & 0xff) != a->ac_intf)
		return -EOPNOTSUPP;
	if (!rate && !(index >> 8 == SELECTOR_ID && len == 1))
		return -EOPNOTSUPP;
	req->length = len;
	req->zero = 0;
	req->complete = rate ? rate_done : composite_setup_complete;
	return usb_ep_queue(cdev->gadget->ep0, req, GFP_ATOMIC);
}

static int uac_setup(struct usb_function *f, const struct usb_ctrlrequest *c)
{
	struct audio_dev *a = container_of(f, struct audio_dev, func);
	struct uac2_rtd_params *p = &a->uac2.c_prm;
	struct usb_composite_dev *cdev = f->config->cdev;
	unsigned long flags;
	int r = -ESHUTDOWN;

	spin_lock_irqsave(&cdev->lock, flags);
	if (cdev->config == f->config) {
		r = c->bRequestType & USB_DIR_IN ? sony_setup(f, c) : host_set(a, cdev, c);
		p->ep_enabled = p->ureq[0].req != NULL;
	}
	spin_unlock_irqrestore(&cdev->lock, flags);
	return r;
}

static void uac_data(struct usb_ep *ep, struct usb_request *req)
{
	struct uac2_rtd_params *p = &(*dev_at)->uac2.c_prm;
	unsigned long flags;

	if (!ACCESS_ONCE(p->ep_enabled))
		return;
	spin_lock_irqsave(&stream_lock, flags);
	if (p->ep_enabled)
		sony_data(ep, req);
	spin_unlock_irqrestore(&stream_lock, flags);
}

static int uac_set_alt(struct usb_function *f, unsigned intf, unsigned alt)
{
	struct audio_dev *a = container_of(f, struct audio_dev, func);
	struct usb_request *q;
	unsigned long flags;
	int r = -ESHUTDOWN, i;

	spin_lock_irqsave(&stream_lock, flags);
	if (intf == a->ac_intf)
		stopped = false;
	if (!stopped)
		r = sony_set_alt(f, intf, alt);
	for (i = 0; alt && i < XFERS; i++) {
		q = a->uac2.c_prm.ureq[i].req;
		if (!q || q->complete == uac_data)
			continue;
		sony_data = q->complete;
		q->complete = uac_data;
	}
	spin_unlock_irqrestore(&stream_lock, flags);
	return r;
}

static void uac_disable(struct usb_function *f)
{
	unsigned long flags;

	spin_lock_irqsave(&stream_lock, flags);
	stopped = true;
	sony_disable(f);
	spin_unlock_irqrestore(&stream_lock, flags);
}

static int no_alt(struct usb_function *f, unsigned intf, unsigned alt)
{
	return alt ? -EINVAL : 0;
}

static int no_setup(struct usb_function *f, const struct usb_ctrlrequest *c)
{
	return -EOPNOTSUPP;
}

static int give_up(const char *why)
{
	pr_err("funeos-uac: %s, usb audio stays off until the next start\n", why);
	if (!lost)
		__module_get(THIS_MODULE);
	lost = true;
	return 0;
}

static void take_back(struct usb_configuration *c, u8 first)
{
	while (c->next_interface_id > first)
		c->interface[--c->next_interface_id] = NULL;
}

static bool room(void)
{
	void *a = kmalloc(REQUEST_BYTES, GFP_KERNEL), *b = kmalloc(WIDE_BYTES, GFP_KERNEL);
	void *c = kmalloc(CAPTURE_BYTES, GFP_KERNEL);
	bool ok = a && b && c;

	kfree(c);
	kfree(b);
	kfree(a);
	return ok;
}

static int uac_bind(struct android_usb_function *e, struct usb_configuration *c)
{
	u8 first = c->next_interface_id;
	struct audio_dev *a;

	ready = false;
	if (lost)
		return give_up("an earlier start failed");
	if (!room()) {
		pr_err("funeos-uac: no memory for usb audio now\n");
		return 0;
	}
	if (sony_bind(e, c)) {
		take_back(c, first);
		*dev_at = NULL;
		return give_up("the usb audio function did not start");
	}
	a = *dev_at;
	__module_get(THIS_MODULE);
	if (a->func.setup != sony_setup || a->func.set_alt != sony_set_alt || a->func.disable != sony_disable ||
	    a->uac2.c_prm.ep_enabled || a->uac2.c_prm.max_psize != REQUEST_BYTES || !a->uac2.c_prm.rbuf ||
	    a->uac2.c_prm.ureq[0].req) {
		take_back(c, first);
		return give_up("the usb audio function is not the known one");
	}
	if (IS_ERR_OR_NULL(a->uac2.sock)) {
		a->uac2.sock = NULL;
		a->func.set_alt = no_alt;
		a->func.setup = no_setup;
		return give_up("no message socket");
	}
	stopped = true;
	a->func.set_alt = uac_set_alt;
	a->func.disable = uac_disable;
	a->func.setup = uac_setup;
	ready = true;
	return 0;
}

static void uac_unbind(struct android_usb_function *e, struct usb_configuration *c)
{
	struct usb_composite_dev *cdev = c->cdev;
	bool held = *dev_at != NULL;
	unsigned long flags;

	ready = false;
	synchronize_sched();
	spin_lock_irqsave(&cdev->lock, flags);
	if (cdev->req->complete == rate_done)
		cdev->req->complete = composite_setup_complete;
	spin_unlock_irqrestore(&cdev->lock, flags);
	sony_unbind(e, c);
	if (held)
		module_put(THIS_MODULE);
}

static bool word_is(const void *code, unsigned at, u32 want)
{
	u32 have = *(const u32 *)((unsigned long)code + at);

	if (have == want)
		return true;
	pr_err("funeos-uac: code word %x at +0x%x, want %x\n", have, at, want);
	return false;
}

static int __init uac_init(void)
{
	void *sony_free;

	droid_layout();
	BUILD_BUG_ON(offsetof(struct audio_dev, func) != 16);
	BUILD_BUG_ON(offsetof(struct audio_dev, uac2) != 16 + 88);
	BUILD_BUG_ON(offsetof(struct audio_dev, uac2.c_prm.ep_enabled) != 16 + 512);
	BUILD_BUG_ON(offsetof(struct audio_dev, uac2.c_prm.rbuf) != 16 + 532);
	BUILD_BUG_ON(offsetof(struct audio_dev, uac2.c_prm.ureq[0].req) != 16 + 548);
	BUILD_BUG_ON(offsetof(struct audio_dev, uac2.sock) != 16 + 588);

	sony_bind = droid_known("audio_function_bind_config", 0x260);
	sony_unbind = droid_known("audio_function_unbind_config", 0x3c);
	sony_setup = droid_known("afunc_setup", 0x330);
	sony_set_alt = droid_known("afunc_set_alt", 0x518);
	sony_disable = droid_known("afunc_disable", 0x198);
	entry = droid_known("audio_function", 0);
	dev_at = droid_known("agdev_g", 0);
	rate_at = droid_known("c_srate", 0);
	sony_free = droid_known("afunc_unbind", 0x78);
	if (!sony_free || !sony_bind || !sony_unbind || !sony_setup || !sony_set_alt || !sony_disable || !entry ||
	    !dev_at || !rate_at || !droid_known("uac2_set_complete", 0x114))
		return -ENODEV;
	if (!entry->name || strcmp(entry->name, "audio_func") || entry->bind_config != sony_bind ||
	    entry->unbind_config != sony_unbind || entry->ctrlrequest) {
		pr_err("funeos-uac: the usb audio entry is not the known one\n");
		return -ENODEV;
	}
	if (!word_is(sony_free, 0x14, 0xe2815058) || !word_is(sony_free, 0x2c, 0xe594024c) ||
	    !word_is(sony_setup, 0x180, 0xe5c02200))
		return -ENODEV;
	if (*dev_at) {
		pr_err("funeos-uac: usb audio already runs\n");
		return -EBUSY;
	}
	entry->unbind_config = uac_unbind;
	entry->bind_config = uac_bind;
	entry->ctrlrequest = droid_first;
	return 0;
}

static void __exit uac_exit(void)
{
	entry->ctrlrequest = NULL;
	entry->bind_config = sony_bind;
	entry->unbind_config = sony_unbind;
}

module_init(uac_init);
module_exit(uac_exit);
MODULE_LICENSE("GPL");
