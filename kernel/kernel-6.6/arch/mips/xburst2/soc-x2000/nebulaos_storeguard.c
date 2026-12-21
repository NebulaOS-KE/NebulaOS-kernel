// SPDX-License-Identifier: GPL-2.0
/*
 * NebulaOS #41: X2000 store guard.
 *
 * Under load with both XBurst2 hardware threads busy, the X2000 can stop
 * for good on an ordinary user-space store (the whole pad freezes until the
 * watchdog resets it). Reproduced on a Nebula Pad by a Klipper motion-queue
 * stress replay: every freeze stops CPU0 on the same plain store. A kernel
 * entry followed by a short burst of uncached DRAM writes, each group
 * followed by a sync, prevented it when done before every such store. This
 * driver does the same memory work from a pinned high-resolution timer on
 * each CPU, so nothing in user space has to change.
 *
 * Per tick, on each CPU, into that CPU's own 16-word slot of one uncached
 * page: clear the last word + sync, fifteen words + sync, last word + sync.
 *
 * nebulaos_storeguard.interval_us (boot parameter and
 * /sys/module/nebulaos_storeguard/parameters/interval_us, root, runtime):
 *   100 (default), 10..10000 = timer period in microseconds, 0 = off.
 * /sys/module/nebulaos_storeguard/parameters/state: period and tick counts.
 */
#include <linux/cpu.h>
#include <linux/gfp.h>
#include <linux/hrtimer.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/mm.h>
#include <linux/moduleparam.h>
#include <linux/mutex.h>
#include <linux/percpu.h>
#include <linux/smp.h>
#include <asm/addrspace.h>
#include <asm/barrier.h>
#include <asm/io.h>

#define NSG_WORDS	16
#define NSG_MAX_CPUS	2
#define NSG_MIN_US	10
#define NSG_MAX_US	10000

static unsigned int nsg_interval_us = 100;
static bool nsg_ready;
static u32 *nsg_area;			/* KSEG1 (uncached) alias of one page */
static DEFINE_MUTEX(nsg_lock);
static DEFINE_PER_CPU(struct hrtimer, nsg_timer);
static DEFINE_PER_CPU(u32, nsg_ticks);

static enum hrtimer_restart nsg_tick(struct hrtimer *timer)
{
	unsigned int cpu = raw_smp_processor_id();
	unsigned int us = READ_ONCE(nsg_interval_us);
	u32 ticks, *slot;
	unsigned int i;

	if (!us)
		return HRTIMER_NORESTART;
	if (cpu < NSG_MAX_CPUS) {
		ticks = raw_cpu_read(nsg_ticks) + 1;
		raw_cpu_write(nsg_ticks, ticks);
		slot = nsg_area + cpu * NSG_WORDS;
		WRITE_ONCE(slot[NSG_WORDS - 1], 0);
		wmb();
		for (i = 0; i < NSG_WORDS - 1; i++)
			WRITE_ONCE(slot[i], ticks + i);
		wmb();
		WRITE_ONCE(slot[NSG_WORDS - 1], ticks);
		wmb();
	}
	hrtimer_forward_now(timer, ns_to_ktime((u64)us * NSEC_PER_USEC));
	return HRTIMER_RESTART;
}

/* Runs on the CPU whose timer it starts: each timer is pinned to its CPU. */
static void nsg_start_local(void *unused)
{
	hrtimer_start(this_cpu_ptr(&nsg_timer),
		      ns_to_ktime((u64)READ_ONCE(nsg_interval_us) * NSEC_PER_USEC),
		      HRTIMER_MODE_REL_PINNED);
}

/* Caller holds nsg_lock and the CPU hotplug read lock. */
static void nsg_apply(unsigned int us)
{
	unsigned int cpu;

	WRITE_ONCE(nsg_interval_us, 0);
	for_each_possible_cpu(cpu)
		hrtimer_cancel(per_cpu_ptr(&nsg_timer, cpu));
	if (us) {
		WRITE_ONCE(nsg_interval_us, us);
		on_each_cpu(nsg_start_local, NULL, 1);
	}
	pr_info("nebulaos-storeguard: %s (interval_us=%u)\n", us ? "on" : "off", us);
}

static int nsg_interval_set(const char *value, const struct kernel_param *kp)
{
	unsigned int us;
	int ret;

	ret = kstrtouint(value, 0, &us);
	if (ret)
		return ret;
	if (us && (us < NSG_MIN_US || us > NSG_MAX_US))
		return -EINVAL;
	if (!READ_ONCE(nsg_ready)) {	/* boot parameter: applied at init */
		nsg_interval_us = us;
		return 0;
	}
	mutex_lock(&nsg_lock);
	cpus_read_lock();
	nsg_apply(us);
	cpus_read_unlock();
	mutex_unlock(&nsg_lock);
	return 0;
}

static const struct kernel_param_ops nsg_interval_ops = {
	.set = nsg_interval_set,
	.get = param_get_uint,
};
module_param_cb(interval_us, &nsg_interval_ops, &nsg_interval_us, 0644);
MODULE_PARM_DESC(interval_us, "store guard period in microseconds (10..10000), 0 = off");

static int nsg_state_get(char *buffer, const struct kernel_param *kp)
{
	if (!nsg_area)
		return sysfs_emit(buffer, "FAILED\n");
	return sysfs_emit(buffer, "interval_us=%u ticks0=%u ticks1=%u\n",
			  READ_ONCE(nsg_interval_us),
			  per_cpu(nsg_ticks, 0), per_cpu(nsg_ticks, 1));
}

static const struct kernel_param_ops nsg_state_ops = {
	.get = nsg_state_get,
};
module_param_cb(state, &nsg_state_ops, NULL, 0444);

static int __init nebulaos_storeguard_init(void)
{
	struct page *page = alloc_page(GFP_KERNEL | __GFP_ZERO);
	phys_addr_t phys;
	unsigned int cpu;

	if (!page) {
		pr_err("nebulaos-storeguard: page allocation FAILED, guard off\n");
		return -ENOMEM;
	}
	phys = page_to_phys(page);
	if (phys + PAGE_SIZE > 0x20000000) {
		pr_err("nebulaos-storeguard: page 0x%08llx outside KSEG1, guard off\n",
		       (unsigned long long)phys);
		__free_page(page);
		return -ERANGE;
	}
	/* Only the uncached alias is used from here on. */
	dma_cache_wback_inv((unsigned long)page_address(page), PAGE_SIZE);
	nsg_area = (u32 *)CKSEG1ADDR(phys);
	for_each_possible_cpu(cpu) {
		hrtimer_init(per_cpu_ptr(&nsg_timer, cpu), CLOCK_MONOTONIC,
			     HRTIMER_MODE_REL_PINNED);
		per_cpu_ptr(&nsg_timer, cpu)->function = nsg_tick;
	}
	mutex_lock(&nsg_lock);
	cpus_read_lock();
	WRITE_ONCE(nsg_ready, true);
	nsg_apply(nsg_interval_us);
	cpus_read_unlock();
	mutex_unlock(&nsg_lock);
	return 0;
}
late_initcall(nebulaos_storeguard_init);
