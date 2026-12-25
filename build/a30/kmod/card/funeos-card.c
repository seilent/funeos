// SPDX-License-Identifier: GPL-2.0
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/kthread.h>
#include <linux/wait.h>
#include <linux/spinlock.h>
#include <linux/interrupt.h>
#include <linux/jiffies.h>
#include <linux/err.h>
#include <linux/mmc/card.h>
#include <linux/mmc/host.h>
#include <mach/irqs.h>
#include <mach/eint.h>
#include <mach/board.h>
#include <mach/icx_carddet.h>
#include "mt_sd.h"

#ifdef FUNEOS_CARD_ZX300
#include <cust_eint.h>
#define card_eint_num() CUST_EINT_MSDC1_INS_NUM
#else
#define card_eint_num() (host->hw->eint_xins)
#endif

enum { SEQ_IDLE, SEQ_POWER, SEQ_PULL, SEQ_INIT, SEQ_RETRY };

#define WAIT_POWER_MS 1000
#define WAIT_PULL_MS 10
#define WAIT_INIT_MS 900
#define WAIT_RETRY_MS 750
#define RETRIES 3

static struct msdc_host *host;
static struct task_struct *worker;
static DECLARE_WAIT_QUEUE_HEAD(wake);
static DEFINE_SPINLOCK(lock);
static bool edge;
static bool asleep;
static int seq = SEQ_IDLE;
static unsigned int wait_ms;
static int state = ICX_CARDDET_STATE_REMOVED;
static int before_sleep = ICX_CARDDET_STATE_REMOVED;
static int tries;

static bool card_in(void)
{
	return (host->hw->cd_level ^ host->sd_cd_polarity) != 0;
}

static void forget(void)
{
	seq = SEQ_IDLE;
	wait_ms = 0;
	state = ICX_CARDDET_STATE_REMOVED;
	edge = false;
}

static void on_edge(void)
{
	tries = 0;
	if (card_in()) {
		seq = SEQ_POWER;
		wait_ms = WAIT_POWER_MS;
		state = ICX_CARDDET_STATE_INSERTED;
	} else {
		forget();
		tasklet_hi_schedule(&host->card_tasklet);
	}
}

static void check_card(void)
{
	bool ready = host->mmc && host->mmc->card && mmc_get_drvdata(host->mmc->card);

	if (!ready && tries < RETRIES) {
		tries++;
		seq = SEQ_RETRY;
		wait_ms = WAIT_RETRY_MS;
		return;
	}
	state = ready ? ICX_CARDDET_STATE_DETECTED : ICX_CARDDET_STATE_NG;
	seq = SEQ_IDLE;
	wait_ms = 0;
	tries = 0;
}

static void step(void)
{
	switch (seq) {
	case SEQ_POWER:
	case SEQ_RETRY:
		seq = SEQ_PULL;
		wait_ms = WAIT_PULL_MS;
		break;
	case SEQ_PULL:
		seq = SEQ_INIT;
		wait_ms = WAIT_INIT_MS;
		tasklet_hi_schedule(&host->card_tasklet);
		break;
	case SEQ_INIT:
		check_card();
		break;
	default:
		seq = SEQ_IDLE;
		wait_ms = 0;
		break;
	}
}

static int card_thread(void *unused)
{
	unsigned long f;
	unsigned int ms = 0;
	long r;

	while (!kthread_should_stop()) {
		if (ms)
			r = wait_event_interruptible_timeout(wake, edge || kthread_should_stop(),
							     msecs_to_jiffies(ms));
		else
			r = wait_event_interruptible(wake, edge || kthread_should_stop());
		if (r == -ERESTARTSYS)
			continue;
		spin_lock_irqsave(&lock, f);
		if (asleep) {
			edge = false;
			seq = SEQ_IDLE;
			wait_ms = 0;
		} else if (edge) {
			edge = false;
			on_edge();
		} else if (ms && !r) {
			step();
		}
		ms = wait_ms;
		spin_unlock_irqrestore(&lock, f);
	}
	return 0;
}

static int card_eint(int irq, void *arg)
{
	unsigned long f;
	bool bad = false;

	spin_lock_irqsave(&lock, f);
	if (!asleep && card_in()) {
		bad = host->block_bad_card;
		host->card_inserted = 0;
		if (host->mmc && host->mmc->card)
			mmc_card_set_removed(host->mmc->card);
	}
	host->sd_cd_polarity = (~host->sd_cd_polarity) & 0x1;
	host->block_bad_card = 0;
	mt_eint_set_polarity(card_eint_num(), host->sd_cd_polarity ? MT_POLARITY_HIGH : MT_POLARITY_LOW);
	if (!asleep && !bad) {
		edge = true;
		wake_up_interruptible(&wake);
	}
	spin_unlock_irqrestore(&lock, f);
	return IRQ_HANDLED;
}

#ifdef FUNEOS_CARD_ZX300
static void msdc_removed(void)
#else
static void msdc_removed(int id)
#endif
{
	unsigned long f;

#ifndef FUNEOS_CARD_ZX300
	if (id != 1)
		return;
#endif
	spin_lock_irqsave(&lock, f);
	forget();
	spin_unlock_irqrestore(&lock, f);
}

static int card_status(void)
{
	return ACCESS_ONCE(state) == ICX_CARDDET_STATE_REMOVED ? ICX_CARDDET_STATE_REMOVED
							       : ICX_CARDDET_STATE_INSERTED;
}

static struct carddet_eint_ops eint_ops = {
	.notifier_call = card_eint,
};

static struct carddet_func_tbl msdc_ops = {
	.card_removed = msdc_removed,
};

static struct carddet_to_msc_func msc_ops = {
	.get_status = card_status,
};

#ifdef FUNEOS_CARD_ZX300
#define card_eint_register(on) msdc_eint_register(&eint_ops, on)
#else
#define card_eint_register(on) msdc_eint_register(&eint_ops, on, 1)
#endif

static int card_suspend(struct platform_device *pdev, pm_message_t m)
{
	unsigned long f;

	spin_lock_irqsave(&lock, f);
	asleep = true;
	before_sleep = state;
	if (state == ICX_CARDDET_STATE_DETECTED)
		forget();
	spin_unlock_irqrestore(&lock, f);
	return 0;
}

static int card_resume(struct platform_device *pdev)
{
	unsigned long f;

	spin_lock_irqsave(&lock, f);
	asleep = false;
	if ((mt_eint_get_polarity(card_eint_num()) ^ host->hw->cd_level) != 0) {
		edge = true;
		seq = SEQ_POWER;
		wait_ms = 0;
		tries = 0;
		wake_up_interruptible(&wake);
	} else if (before_sleep != ICX_CARDDET_STATE_REMOVED) {
		forget();
		tasklet_hi_schedule(&host->card_tasklet);
	} else if (state != before_sleep) {
		tasklet_hi_schedule(&host->card_tasklet);
	}
	spin_unlock_irqrestore(&lock, f);
	return 0;
}

static void card_shutdown(struct platform_device *pdev)
{
	card_eint_register(false);
	kthread_stop(worker);
}

static int card_probe(struct platform_device *pdev)
{
	int r;

	host = mtk_msdc_host[1];
	if (!host || !host->hw) {
		pr_err("funeos-card: no msdc host 1\n");
		return -ENODEV;
	}
	worker = kthread_run(card_thread, NULL, "funeos-card");
	if (IS_ERR(worker)) {
		pr_err("funeos-card: thread not started (%ld)\n", PTR_ERR(worker));
		return PTR_ERR(worker);
	}
	msdc_set_carddet_func(&msdc_ops);
	msc_bind_carddet(&msc_ops);
	r = card_eint_register(true);
	if (r)
		pr_err("funeos-card: card eint not registered (%d)\n", r);
	return 0;
}

static struct platform_driver card_driver = {
	.suspend = card_suspend,
	.resume = card_resume,
	.shutdown = card_shutdown,
	.driver = {
		.name = "icx_carddet",
		.owner = THIS_MODULE,
	},
};

static int __init card_init(void)
{
	return platform_driver_probe(&card_driver, card_probe);
}
module_init(card_init);

MODULE_LICENSE("GPL");
