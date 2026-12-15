/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _LINUX_NEBULAOS_TASKREC_H
#define _LINUX_NEBULAOS_TASKREC_H

#include <linux/init.h>
#include <linux/sched.h>

#ifdef CONFIG_NEBULAOS_TASKREC
void __init nebulaos_taskrec_boot(void);
void __init nebulaos_taskrec_reservation_result(unsigned long node,
			phys_addr_t base, phys_addr_t size, int result);
void nebulaos_taskrec_switch_begin(void);
void nebulaos_taskrec_switch_end(void);
void nebulaos_taskrec_exec_begin(void);
void nebulaos_taskrec_exec_end(bool terminal);
#else
static inline void nebulaos_taskrec_boot(void) {}
static inline void nebulaos_taskrec_reservation_result(unsigned long node,
			phys_addr_t base, phys_addr_t size, int result) {}
static inline void nebulaos_taskrec_switch_begin(void) {}
static inline void nebulaos_taskrec_switch_end(void) {}
static inline void nebulaos_taskrec_exec_begin(void)
{
	current->in_execve = 1;
}
static inline void nebulaos_taskrec_exec_end(bool terminal)
{
	current->in_execve = 0;
}
#endif

#endif
