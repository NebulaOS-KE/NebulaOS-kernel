/* SPDX-License-Identifier: GPL-2.0 */
/* NebulaOS #41 experiment: uncached DRAM writes on every context switch. */
#ifndef _LINUX_NEBULAOS_UCW_H
#define _LINUX_NEBULAOS_UCW_H

#ifdef CONFIG_NEBULAOS_UCW
void nebulaos_ucw_switch_begin(void);
void nebulaos_ucw_switch_end(void);
#else
static inline void nebulaos_ucw_switch_begin(void) {}
static inline void nebulaos_ucw_switch_end(void) {}
#endif

#endif
