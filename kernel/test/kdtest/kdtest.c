// SPDX-License-Identifier: GPL-2.0
#include <linux/irqflags.h>
#include <linux/jiffies.h>
#include <linux/module.h>
#include <linux/preempt.h>
#include <linux/sched.h>

static uint d;
module_param(d, uint, 0444);
static uint spin;
module_param(spin, uint, 0444);
static bool irqoff;
module_param(irqoff, bool, 0444);

static int __init kdtest_init(void)
{
	unsigned long end;

	if (irqoff) {
		pr_emerg("kdtest: interrupts off\n");
		local_irq_disable();
		for (;;)
			cpu_relax();
	}
	if (spin) {
		pr_emerg("kdtest: preemption off for %u s\n", spin);
		end = jiffies + spin * HZ;
		preempt_disable();
		while (time_before(jiffies, end))
			cpu_relax();
		preempt_enable();
	}
	if (d) {
		pr_info("kdtest: %u s in D\n", d);
		schedule_timeout_uninterruptible(d * HZ);
	}
	pr_info("kdtest: done\n");
	return -EAGAIN;
}

module_init(kdtest_init);
MODULE_LICENSE("GPL v2");
