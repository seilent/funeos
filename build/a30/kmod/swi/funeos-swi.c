#include <linux/kallsyms.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/stop_machine.h>
#include <linux/uaccess.h>
#include <asm/cacheflush.h>
#include <asm/rodata.h>

#define TST_THUMB 0xe3180020
#define MOVNE_R10 0x13a0a000
#define LDREQ_SWI 0x051ea004
#define MOVEQ_R10 0x03a0a000

static int swi_put(void *p)
{
	u32 w = MOVEQ_R10;
	int r = probe_kernel_write(p, &w, sizeof(w));

	if (!r)
		flush_icache_range((unsigned long)p, (unsigned long)p + sizeof(w));
	return r;
}

static int __init swi_init(void)
{
	u32 *p = (u32 *)kallsyms_lookup_name("vector_swi");
	unsigned long page;
	int i, r;

	for (i = 2; p && i < 16; i++)
		if (p[i] == LDREQ_SWI && p[i - 1] == MOVNE_R10 && p[i - 2] == TST_THUMB)
			break;
	if (!p || i == 16) {
		pr_err("funeos-swi: another system call entry, left as it is\n");
		return -ENODEV;
	}
	page = (unsigned long)(p + i) & PAGE_MASK;
	set_memory_rw(page, 1);
	r = stop_machine(swi_put, p + i, NULL);
	set_memory_ro(page, 1);
	if (r) {
		pr_err("funeos-swi: the system call entry was not written (%d)\n", r);
		return r;
	}
	pr_info("funeos-swi: the system call entry no longer reads the caller's code\n");
	return 0;
}

module_init(swi_init);
MODULE_LICENSE("GPL");
