/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Copyright (C) 2020 ARM Ltd.
 */
#ifndef __ASM_VDSO_PROCESSOR_H
#define __ASM_VDSO_PROCESSOR_H

#ifndef __ASSEMBLY__

#if defined(CONFIG_CPU_LOONGSON64) || defined(CONFIG_MACH_XBURST2)
/*
 * Loongson-3's SFB (Store-Fill-Buffer) may buffer writes indefinitely when a
 * tight read loop is executed, because reads take priority over writes & the
 * hardware (incorrectly) doesn't ensure that writes will eventually occur.
 *
 * Since spin loops of any kind should have a cpu_relax() in them, force an SFB
 * flush from cpu_relax() such that any pending writes will become visible as
 * expected.
 *
 * NebulaOS (#41, 2026-12-05): Ingenic XBurst2 too. Its two hardware threads
 * share one L1 data cache; the X2000 freezes with both threads busy and no
 * kernel message, at 1200 and at 912 MHz. Creality's stock 4.4 kernel, which
 * rarely freezes, waits for a ticket lock in a register-only delay loop with
 * one load per round and ends every unlock with a sync (nudge_writes); this
 * kernel's queued spinlocks wait in tight load loops. A sync per spin
 * iteration keeps a waiting thread from monopolising the shared cache.
 */
#define cpu_relax()	smp_mb()
#else
#define cpu_relax()	barrier()
#endif

#endif /* __ASSEMBLY__ */

#endif /* __ASM_VDSO_PROCESSOR_H */
