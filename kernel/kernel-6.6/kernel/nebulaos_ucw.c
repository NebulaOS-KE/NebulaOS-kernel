// SPDX-License-Identifier: GPL-2.0
/*
 * NebulaOS #41 experiment: uncached DRAM writes on every context switch.
 *
 * The retained task recorder (nebulaos_taskrec.c) stopped the #41 freeze
 * under the synthetic replay while it was armed. Per context switch it does
 * nothing else of note than: one uncached store + wmb() when the switch
 * begins, and twelve uncached stores + wmb() + one store + wmb() when it
 * ends, into a per-CPU slot of a 4 KiB area. This file repeats exactly that
 * memory traffic, with no recording, no CRC and no reserved-memory node, to
 * test whether the traffic itself is what prevents the freeze.
 *
 * /sys/module/nebulaos_ucw/parameters/mode (runtime-writable, root):
 *   0  off (default since the switch-write test froze in <1 s)
 *   1  the uncached stores only, no wmb()
 *   2  stores and wmb() as the task recorder does
 *
 * /proc/nebulaos_ucw_call (root, write-only): the per-move half of the
 * operand recorder (nebulaos_operandrec.c) without its record. Each 12-byte
 * write() does what the recorder's write does - copy_from_user, mutex, one
 * uncached store + wmb(), fifteen uncached stores + wmb(), commit store +
 * wmb() - but stores a counter instead of an identity record and computes
 * no CRC. Combined with a Klipper test copy that writes before every tail
 * store, it is the address logger minus the recording.
 * /sys/module/nebulaos_ucw/parameters/state reports the area and counts.
 *
 * tick_us (runtime-writable, root): a Klipper-free form of the call. 0 = off
 * (default); N = a pinned high-resolution timer on each CPU every N
 * microseconds (10..10000) whose handler does the call's memory work - one
 * uncached store + wmb(), fifteen + wmb(), commit + wmb() - into that CPU's
 * own slot. The timer interrupt is the kernel entry; no user code changes.
 *
 * work (runtime-writable, root), for both the call and the tick:
 *   0  full: uncached stores and wmb() (default, as above)
 *   1  uncached stores, no wmb()
 *   2  wmb() only, no stores
 *   3  cached stores and wmb()
 *
 * DEV experiment only, not for shipping.
 */
#include <linux/cpu.h>
#include <linux/gfp.h>
#include <linux/hrtimer.h>
#include <linux/init.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/nebulaos_ucw.h>
#include <linux/percpu.h>
#include <linux/proc_fs.h>
#include <linux/mutex.h>
#include <linux/uaccess.h>
#include <linux/smp.h>
#include <asm/addrspace.h>
#include <asm/barrier.h>
#include <asm/io.h>

#define NUCW_HEADER_WORDS	4
#define NUCW_SLOT_WORDS		13
#define NUCW_CPUS		2
#define NUCW_CALL_OFFSET	32
#define NUCW_CALL_WORDS		16
#define NUCW_TICK_OFFSET	64	/* + cpu * NUCW_CALL_WORDS */

static int nucw_mode;
module_param_named(mode, nucw_mode, int, 0644);
MODULE_PARM_DESC(mode, "0 off, 1 uncached stores, 2 uncached stores + wmb (taskrec pattern)");

static u32 *nucw_base __read_mostly;
static phys_addr_t nucw_phys;
static DEFINE_PER_CPU(u32, nucw_sequence);
static DEFINE_MUTEX(nucw_call_lock);
static u32 nucw_calls;

static int nucw_work;
module_param_named(work, nucw_work, int, 0644);
MODULE_PARM_DESC(work, "0 uncached+wmb, 1 uncached no wmb, 2 wmb only, 3 cached+wmb");

static DEFINE_MUTEX(nucw_tick_lock);
static unsigned int nucw_tick_us;
static DEFINE_PER_CPU(struct hrtimer, nucw_tick_timer);
static DEFINE_PER_CPU(u32, nucw_ticks);
static u32 nucw_cached_area[NUCW_CPUS + 1][NUCW_CALL_WORDS] ____cacheline_aligned;

/* The call's memory work on one 16-word slot: commit word cleared, fifteen
 * words, commit word set, each step followed by wmb() (work 0). */
static void nucw_slot_work(u32 *uncached, u32 *cached, u32 value, u32 operand)
{
	int work = READ_ONCE(nucw_work);
	u32 *slot = work == 3 ? cached : uncached;
	bool stores = work != 2, barriers = work != 1;
	unsigned int i;

	if (stores)
		WRITE_ONCE(slot[NUCW_CALL_WORDS - 1], 0);
	if (barriers)
		wmb();
	if (stores)
		for (i = 0; i < NUCW_CALL_WORDS - 1; i++)
			WRITE_ONCE(slot[i], i == 13 ? operand : value + i);
	if (barriers)
		wmb();
	if (stores)
		WRITE_ONCE(slot[NUCW_CALL_WORDS - 1], value);
	if (barriers)
		wmb();
}

static int nucw_state_get(char *buffer, const struct kernel_param *kp)
{
	if (!nucw_base)
		return sysfs_emit(buffer, "FAILED\n");
	return sysfs_emit(buffer, "mode=%d work=%d tick_us=%u area=0x%08llx uncached=0x%08lx "
			  "seq0=%u seq1=%u calls=%u ticks0=%u ticks1=%u\n",
			  READ_ONCE(nucw_mode), READ_ONCE(nucw_work), READ_ONCE(nucw_tick_us),
			  (unsigned long long)nucw_phys, (unsigned long)nucw_base,
			  per_cpu(nucw_sequence, 0), per_cpu(nucw_sequence, 1),
			  READ_ONCE(nucw_calls),
			  per_cpu(nucw_ticks, 0), per_cpu(nucw_ticks, 1));
}

static const struct kernel_param_ops nucw_state_ops = {
	.get = nucw_state_get,
};
module_param_cb(state, &nucw_state_ops, NULL, 0444);

static inline u32 *nucw_slot(unsigned int cpu)
{
	return nucw_base + NUCW_HEADER_WORDS + cpu * NUCW_SLOT_WORDS;
}

void nebulaos_ucw_switch_begin(void)
{
	unsigned int cpu = raw_smp_processor_id();
	int mode = READ_ONCE(nucw_mode);

	if (!mode || !nucw_base || cpu >= NUCW_CPUS)
		return;
	WRITE_ONCE(nucw_slot(cpu)[NUCW_SLOT_WORDS - 1], 0);
	if (mode == 2)
		wmb();
}

void nebulaos_ucw_switch_end(void)
{
	unsigned int cpu = raw_smp_processor_id();
	int mode = READ_ONCE(nucw_mode);
	u32 sequence, *slot;
	unsigned int i;

	if (!mode || !nucw_base || cpu >= NUCW_CPUS)
		return;
	sequence = raw_cpu_read(nucw_sequence) + 1;
	raw_cpu_write(nucw_sequence, sequence);
	slot = nucw_slot(cpu);
	for (i = 0; i < NUCW_SLOT_WORDS - 1; i++)
		WRITE_ONCE(slot[i], sequence + i);
	if (mode == 2)
		wmb();
	WRITE_ONCE(slot[NUCW_SLOT_WORDS - 1], sequence);
	if (mode == 2)
		wmb();
}

static ssize_t nucw_call_write(struct file *file, const char __user *buffer,
			       size_t count, loff_t *offset)
{
	u32 command[3], *slot = nucw_base + NUCW_CALL_OFFSET, calls;

	if (count != sizeof(command))
		return -EINVAL;
	if (copy_from_user(command, buffer, sizeof(command)))
		return -EFAULT;
	if (mutex_lock_interruptible(&nucw_call_lock))
		return -EINTR;
	calls = nucw_calls + 1;
	nucw_slot_work(slot, nucw_cached_area[NUCW_CPUS], calls, command[2]);
	WRITE_ONCE(nucw_calls, calls);
	mutex_unlock(&nucw_call_lock);
	return count;
}

static enum hrtimer_restart nucw_tick(struct hrtimer *timer)
{
	unsigned int cpu = raw_smp_processor_id();
	unsigned int us = READ_ONCE(nucw_tick_us);
	u32 ticks;

	if (!us)
		return HRTIMER_NORESTART;
	if (cpu < NUCW_CPUS) {
		ticks = raw_cpu_read(nucw_ticks) + 1;
		raw_cpu_write(nucw_ticks, ticks);
		nucw_slot_work(nucw_base + NUCW_TICK_OFFSET + cpu * NUCW_CALL_WORDS,
			       nucw_cached_area[cpu], ticks, cpu);
	}
	hrtimer_forward_now(timer, ns_to_ktime((u64)us * NSEC_PER_USEC));
	return HRTIMER_RESTART;
}

/* Runs on the CPU whose timer it starts: the timer is pinned there. */
static void nucw_tick_start_local(void *unused)
{
	struct hrtimer *timer = this_cpu_ptr(&nucw_tick_timer);

	hrtimer_start(timer, ns_to_ktime((u64)READ_ONCE(nucw_tick_us) * NSEC_PER_USEC),
		      HRTIMER_MODE_REL_PINNED);
}

static int nucw_tick_set(const char *value, const struct kernel_param *kp)
{
	unsigned int us, cpu;
	int ret;

	ret = kstrtouint(value, 0, &us);
	if (ret)
		return ret;
	if (us && (us < 10 || us > 10000))
		return -EINVAL;
	if (!nucw_base)
		return -ENODEV;
	mutex_lock(&nucw_tick_lock);
	cpus_read_lock();
	WRITE_ONCE(nucw_tick_us, 0);
	for_each_possible_cpu(cpu)
		hrtimer_cancel(per_cpu_ptr(&nucw_tick_timer, cpu));
	if (us) {
		WRITE_ONCE(nucw_tick_us, us);
		on_each_cpu(nucw_tick_start_local, NULL, 1);
	}
	cpus_read_unlock();
	mutex_unlock(&nucw_tick_lock);
	pr_info("nebulaos-ucw: tick_us=%u work=%d (#41 experiment)\n", us, READ_ONCE(nucw_work));
	return 0;
}

static const struct kernel_param_ops nucw_tick_ops = {
	.set = nucw_tick_set,
	.get = param_get_uint,
};
module_param_cb(tick_us, &nucw_tick_ops, &nucw_tick_us, 0644);

static const struct proc_ops nucw_call_ops = {
	.proc_flags = PROC_ENTRY_PERMANENT,
	.proc_write = nucw_call_write,
	.proc_lseek = no_llseek,
};

static int __init nebulaos_ucw_init(void)
{
	struct page *page = alloc_page(GFP_KERNEL | __GFP_ZERO);
	unsigned long cached;
	unsigned int cpu;

	if (!page) {
		pr_err("nebulaos-ucw: page allocation FAILED\n");
		return -ENOMEM;
	}
	nucw_phys = page_to_phys(page);
	if (nucw_phys + PAGE_SIZE > 0x20000000) {
		pr_err("nebulaos-ucw: page 0x%08llx not in KSEG1 range, FAILED\n",
		       (unsigned long long)nucw_phys);
		__free_page(page);
		return -ERANGE;
	}
	/* Nothing may stay in the cache for this page: the area is used only
	 * through its uncached KSEG1 alias from here on. */
	cached = (unsigned long)page_address(page);
	dma_cache_wback_inv(cached, PAGE_SIZE);
	smp_store_release(&nucw_base, (u32 *)CKSEG1ADDR(nucw_phys));
	for_each_possible_cpu(cpu) {
		hrtimer_init(per_cpu_ptr(&nucw_tick_timer, cpu), CLOCK_MONOTONIC,
			     HRTIMER_MODE_REL_PINNED);
		per_cpu_ptr(&nucw_tick_timer, cpu)->function = nucw_tick;
	}
	if (!proc_create("nebulaos_ucw_call", 0200, NULL, &nucw_call_ops))
		pr_err("nebulaos-ucw: cannot create /proc/nebulaos_ucw_call\n");
	pr_info("nebulaos-ucw: uncached switch writes mode=%d area=0x%08llx (#41 experiment)\n",
		nucw_mode, (unsigned long long)nucw_phys);
	return 0;
}
core_initcall(nebulaos_ucw_init);
