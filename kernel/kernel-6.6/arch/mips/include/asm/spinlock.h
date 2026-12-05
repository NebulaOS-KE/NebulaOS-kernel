/*
 * This file is subject to the terms and conditions of the GNU General Public
 * License.  See the file "COPYING" in the main directory of this archive
 * for more details.
 *
 * Copyright (C) 1999, 2000, 06 Ralf Baechle (ralf@linux-mips.org)
 * Copyright (C) 1999, 2000 Silicon Graphics, Inc.
 */
#ifndef _ASM_SPINLOCK_H
#define _ASM_SPINLOCK_H

#include <asm/processor.h>

#include <asm-generic/qspinlock_types.h>

#define	queued_spin_unlock queued_spin_unlock
/**
 * queued_spin_unlock - release a queued spinlock
 * @lock : Pointer to queued spinlock structure
 */
static inline void queued_spin_unlock(struct qspinlock *lock)
{
	/* This could be optimised with ARCH_HAS_MMIOWB */
	mmiowb();
	smp_store_release(&lock->locked, 0);
	/*
	 * NebulaOS (#41): on XBurst2 push the release out at once, as
	 * Creality's stock 4.4 kernel does after every unlock (nudge_writes =
	 * sync); see cpu_relax() in asm/vdso/processor.h.
	 */
	if (IS_ENABLED(CONFIG_MACH_XBURST2))
		nudge_writes();
}

#include <asm/qspinlock.h>
#include <asm/qrwlock.h>

#ifdef CONFIG_MACH_XBURST2
/* NebulaOS (#41): the same for rwlocks (generic queued rwlocks). */
static __always_inline void xburst2_read_unlock(struct qrwlock *lock)
{
	queued_read_unlock(lock);
	nudge_writes();
}

static __always_inline void xburst2_write_unlock(struct qrwlock *lock)
{
	queued_write_unlock(lock);
	nudge_writes();
}

#undef arch_read_unlock
#undef arch_write_unlock
#define arch_read_unlock(l)	xburst2_read_unlock(l)
#define arch_write_unlock(l)	xburst2_write_unlock(l)
#endif

#endif /* _ASM_SPINLOCK_H */
