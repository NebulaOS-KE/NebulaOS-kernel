// SPDX-License-Identifier: GPL-2.0
/*
 * NebulaOS move fence (#41): the X2000 freeze workaround for Klipper.
 *
 * On X2000 (XBurst2) both hardware threads can stop for good in plain user
 * code: Klipper's C helper, at the store that links a new move into the
 * trapq (trapq_add_move, tail_sentinel->print_time = 0). No kernel-only
 * change found so far prevents it. What does: right before that store, one
 * write() into this endpoint, whose kernel side does a short series of
 * uncached stores into a private page, each step followed by wmb().
 *
 * NebulaOS builds Klipper's c_helper.so with a one-line call to this
 * endpoint (scripts/build/lib/build-chelper.sh, used by the image build and
 * the package index CI); the Klipper checkout itself stays upstream. When
 * this endpoint does not exist the helper skips the call.
 *
 * /proc/nebulaos_move_fence (root, write-only): one write of exactly 12
 * bytes per call. The work is the #41 test kernels' /proc/nebulaos_ucw_call
 * at work=0, unchanged: copy_from_user, mutex, commit word cleared + wmb(),
 * fifteen uncached words + wmb(), commit word set + wmb().
 * /sys/module/nebulaos_move_fence/parameters/calls: calls so far.
 */
#include <linux/gfp.h>
#include <linux/init.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/mutex.h>
#include <linux/proc_fs.h>
#include <linux/uaccess.h>
#include <asm/addrspace.h>
#include <asm/barrier.h>
#include <asm/io.h>

#define NMF_WORDS	16

static u32 *nmf_slot __read_mostly;
static DEFINE_MUTEX(nmf_lock);
static unsigned int nmf_calls;
module_param_named(calls, nmf_calls, uint, 0444);
MODULE_PARM_DESC(calls, "move fence calls since boot");

static ssize_t nmf_write(struct file *file, const char __user *buffer,
			 size_t count, loff_t *offset)
{
	u32 command[3], value;
	unsigned int i;

	if (count != sizeof(command))
		return -EINVAL;
	if (copy_from_user(command, buffer, sizeof(command)))
		return -EFAULT;
	if (mutex_lock_interruptible(&nmf_lock))
		return -EINTR;
	value = nmf_calls + 1;
	WRITE_ONCE(nmf_slot[NMF_WORDS - 1], 0);
	wmb();
	for (i = 0; i < NMF_WORDS - 1; i++)
		WRITE_ONCE(nmf_slot[i], i == 13 ? command[2] : value + i);
	wmb();
	WRITE_ONCE(nmf_slot[NMF_WORDS - 1], value);
	wmb();
	WRITE_ONCE(nmf_calls, value);
	mutex_unlock(&nmf_lock);
	return count;
}

static const struct proc_ops nmf_ops = {
	.proc_flags = PROC_ENTRY_PERMANENT,
	.proc_write = nmf_write,
	.proc_lseek = no_llseek,
};

static int __init nebulaos_move_fence_init(void)
{
	struct page *page = alloc_page(GFP_KERNEL | __GFP_ZERO);
	phys_addr_t phys;

	if (!page)
		return -ENOMEM;
	phys = page_to_phys(page);
	if (phys + PAGE_SIZE > 0x20000000) {
		pr_err("nebulaos-move-fence: page 0x%08llx outside KSEG1, disabled\n",
		       (unsigned long long)phys);
		__free_page(page);
		return -ERANGE;
	}
	/* Used only through its uncached KSEG1 alias from here on. */
	dma_cache_wback_inv((unsigned long)page_address(page), PAGE_SIZE);
	nmf_slot = (u32 *)CKSEG1ADDR(phys + 32 * sizeof(u32));
	if (!proc_create("nebulaos_move_fence", 0200, NULL, &nmf_ops)) {
		pr_err("nebulaos-move-fence: cannot create /proc/nebulaos_move_fence\n");
		return -ENOMEM;
	}
	pr_info("nebulaos-move-fence: ready (#41)\n");
	return 0;
}
core_initcall(nebulaos_move_fence_init);
