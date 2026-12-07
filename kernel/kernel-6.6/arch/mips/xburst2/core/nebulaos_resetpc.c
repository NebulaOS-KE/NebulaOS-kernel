// SPDX-License-Identifier: GPL-2.0
/*
 * NebulaOS (#41, 2026-12-07): where each CPU thread was when the last reset hit.
 *
 * A MIPS reset (power-on, soft or watchdog) makes the core store the PC it was
 * executing in CP0 ErrorEPC before it jumps to the reset vector (MIPS32 PRA,
 * Reset exception: "ErrorEPC <- PC"). After a power-on reset the value means
 * nothing; after a watchdog reset it is the instruction the thread was stuck
 * on, unless the boot ROM, SPL or U-Boot changed ErrorEPC on the way here.
 * Linux itself writes ErrorEPC only on a cache-error or NMI exception.
 *
 * Read once per CPU: CPU0 at early_initcall (before the other thread runs),
 * CPU1 from xburst2_init_secondary(). CPU1 starts through a CCU soft reset, so
 * its value most likely shows that reset, not the watchdog's; it is recorded
 * anyway so the first test answers that.
 *
 * No runtime cost: one CP0 read per CPU at boot. Shown as kernel log lines
 * ("nebulaos-resetpc:") and in /proc/nebulaos_resetpc, which the black box
 * (nebulaos-blackbox) copies next to a freeze's flight recording.
 */
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/printk.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/smp.h>
#include <asm/mipsregs.h>

static unsigned long nrp_errorepc[NR_CPUS];
static bool nrp_valid[NR_CPUS];

void nebulaos_resetpc_capture(void)
{
	int cpu = raw_smp_processor_id();

	if (cpu >= NR_CPUS || nrp_valid[cpu])
		return;
	nrp_errorepc[cpu] = read_c0_errorepc();
	nrp_valid[cpu] = true;
}

static void nrp_print_one(struct seq_file *m, int cpu)
{
	unsigned long pc = nrp_errorepc[cpu];
	const char *where = (pc >= 0x80000000UL && pc < 0xc0000000UL) ? "kernel" :
			    (pc < 0x80000000UL ? "user" : "other");

	if (m)
		seq_printf(m, "cpu%d errorepc=0x%08lx %s %pS\n", cpu, pc, where, (void *)pc);
	else
		pr_info("nebulaos-resetpc: cpu%d errorepc=0x%08lx %s %pS\n",
			cpu, pc, where, (void *)pc);
}

static int nrp_show(struct seq_file *m, void *v)
{
	int cpu;

	seq_puts(m, "# CP0 ErrorEPC at boot = PC when the last reset hit (meaningful after a\n"
		    "# watchdog reset only; cpu1 is started by a soft reset of its own)\n");
	for (cpu = 0; cpu < NR_CPUS; cpu++)
		if (nrp_valid[cpu])
			nrp_print_one(m, cpu);
	return 0;
}

static int __init nrp_early(void)
{
	nebulaos_resetpc_capture();	/* CPU0, before SMP bring-up */
	return 0;
}
early_initcall(nrp_early);

static int __init nrp_late(void)
{
	int cpu;

	for (cpu = 0; cpu < NR_CPUS; cpu++)
		if (nrp_valid[cpu])
			nrp_print_one(NULL, cpu);
	proc_create_single("nebulaos_resetpc", 0444, NULL, nrp_show);
	return 0;
}
late_initcall(nrp_late);
