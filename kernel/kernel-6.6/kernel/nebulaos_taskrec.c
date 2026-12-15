// SPDX-License-Identifier: GPL-2.0
/* Diagnostic-only retained task state. This does not attribute a reset PC. */
#include <linux/crc32.h>
#include <linux/io.h>
#include <linux/mutex.h>
#include <linux/memblock.h>
#include <linux/nebulaos_taskrec.h>
#include <linux/of_address.h>
#include <linux/of_fdt.h>
#include <linux/of_reserved_mem.h>
#include <linux/percpu.h>
#include <linux/proc_fs.h>
#include <linux/random.h>
#include <linux/seq_file.h>
#include <linux/sizes.h>
#include <linux/uaccess.h>
#include <linux/uuid.h>

#define NTR_PHYS		0x0e251000
#define NTR_CPUS		2
#define NTR_HEADER_WORDS	20
#define NTR_SLOT_WORDS	13
#define NTR_WORDS	(NTR_HEADER_WORDS + NTR_CPUS * NTR_SLOT_WORDS)
#define NTR_MAGIC	0x54524331
#define NTR_VERSION	1
#define NTR_ENDIAN	0x12345678
#define NTR_HEADER_COMMIT 0x48445231
#define NTR_SLOT_COMMIT	0x534c5431

enum ntr_phase {
	NTR_UNKNOWN,
	NTR_STABLE_USER,
	NTR_EXEC_TRANSITION,
	NTR_NO_USER_MM,
	NTR_TERMINAL_EXEC,
	NTR_EXHAUSTED,
};

static void __iomem *ntr_base;
static u32 ntr_previous[NTR_WORDS];
static bool ntr_enabled;
static bool ntr_arm_attempted;
static bool ntr_reserved_ok __initdata;
static DEFINE_MUTEX(ntr_arm_lock);
static DEFINE_PER_CPU(u32, ntr_sequence);

void __init nebulaos_taskrec_reservation_result(unsigned long node,
			phys_addr_t base, phys_addr_t size, int result)
{
	if (!of_flat_dt_is_compatible(node, "nebulaos,taskrec")) {
		if (size && base < NTR_PHYS + SZ_4K &&
		    (base > NTR_PHYS || size > NTR_PHYS - base))
			panic("nebulaos-taskrec: retained page overlaps another reservation");
		return;
	}
	if (result || ntr_reserved_ok || base != NTR_PHYS || size != SZ_4K ||
	    !memblock_is_region_memory(base, size))
		panic("nebulaos-taskrec: mandatory page reservation failed");
	ntr_reserved_ok = true;
}

/* Uncached reserved RAM, not MMIO: complete stores at protocol boundaries. */
static void ntr_store(u32 value, void __iomem *address)
{
	WRITE_ONCE(*(u32 __force *)address, value);
}

static u32 ntr_crc(const u32 *words, size_t count)
{
	return crc32_le(~0U, (const u8 *)words, count * sizeof(*words)) ^ ~0U;
}

static void __iomem *ntr_slot(unsigned int cpu)
{
	return ntr_base + (NTR_HEADER_WORDS + cpu * NTR_SLOT_WORDS) * sizeof(u32);
}

static void ntr_invalidate(unsigned int cpu)
{
	ntr_store(0, ntr_slot(cpu) + (NTR_SLOT_WORDS - 1) * sizeof(u32));
	wmb();
}

static void ntr_commit_current(unsigned int cpu)
{
	struct task_struct *task = current;
	u64 birth = task->start_boottime;
	u64 leader_birth = task->group_leader->start_boottime;
	u64 exec_id = task->self_exec_id;
	u32 sequence = raw_cpu_read(ntr_sequence);
	enum ntr_phase phase;
	u32 words[NTR_SLOT_WORDS - 1];
	unsigned int i;

	if (sequence == U32_MAX) {
		phase = NTR_EXHAUSTED;
	} else {
		raw_cpu_write(ntr_sequence, ++sequence);
		if (task->nebulaos_taskrec_terminal)
			phase = NTR_TERMINAL_EXEC;
		else if (task->flags & PF_KTHREAD)
			phase = NTR_NO_USER_MM;
		else if (task->in_execve)
			phase = NTR_EXEC_TRANSITION;
		else if (!task->mm)
			phase = NTR_NO_USER_MM;
		else
			phase = NTR_STABLE_USER;
	}

	words[0] = cpu;
	words[1] = sequence;
	words[2] = phase;
	words[3] = task->pid;
	words[4] = task->tgid;
	words[5] = lower_32_bits(birth);
	words[6] = upper_32_bits(birth);
	words[7] = lower_32_bits(leader_birth);
	words[8] = upper_32_bits(leader_birth);
	words[9] = lower_32_bits(exec_id);
	words[10] = upper_32_bits(exec_id);
	words[11] = ntr_crc(words, 11);
	for (i = 0; i < ARRAY_SIZE(words); i++)
		ntr_store(words[i], ntr_slot(cpu) + i * sizeof(u32));
	wmb();
	ntr_store(NTR_SLOT_COMMIT,
		  ntr_slot(cpu) + (NTR_SLOT_WORDS - 1) * sizeof(u32));
	wmb();
}

void nebulaos_taskrec_switch_begin(void)
{
	unsigned int cpu = raw_smp_processor_id();

	if (smp_load_acquire(&ntr_enabled) && cpu < NTR_CPUS)
		ntr_invalidate(cpu);
}

void nebulaos_taskrec_switch_end(void)
{
	unsigned int cpu = raw_smp_processor_id();

	if (smp_load_acquire(&ntr_enabled) && cpu < NTR_CPUS)
		ntr_commit_current(cpu);
}

void nebulaos_taskrec_exec_begin(void)
{
	unsigned long flags;

	preempt_disable();
	local_irq_save(flags);
	nebulaos_taskrec_switch_begin();
	current->in_execve = 1;
	local_irq_restore(flags);
	preempt_enable();
}

void nebulaos_taskrec_exec_end(bool terminal)
{
	unsigned long flags;

	preempt_disable();
	local_irq_save(flags);
	nebulaos_taskrec_switch_begin();
	current->nebulaos_taskrec_terminal = terminal;
	current->in_execve = 0;
	nebulaos_taskrec_switch_end();
	local_irq_restore(flags);
	preempt_enable();
}

static bool ntr_header_valid(const u32 *h)
{
	return h[0] == NTR_MAGIC && h[1] == NTR_VERSION &&
	       h[2] == NTR_WORDS * sizeof(u32) && h[3] == NTR_ENDIAN &&
	       h[4] == NTR_CPUS && h[17] == 1 &&
	       h[18] == ntr_crc(h, 18) && h[19] == NTR_HEADER_COMMIT;
}

static int ntr_previous_show(struct seq_file *m, void *unused)
{
	const u32 *h = ntr_previous;
	unsigned int cpu, i;

	seq_puts(m, "RESET_ASSOCIATION=UNVERIFIED\nCPU0_USER_ASSOCIATION=UNKNOWN\n");
	if (!ntr_header_valid(h)) {
		seq_puts(m, "HEADER_INTEGRITY=INVALID\n");
	} else {
		seq_printf(m, "HEADER_INTEGRITY=VALID\nORIGIN_BOOT_ID=%pUb\n", &h[5]);
		seq_printf(m, "ORIGIN_BUILD_ID=%32phN\n", &h[9]);
		for (cpu = 0; cpu < NTR_CPUS; cpu++) {
			const u32 *s = h + NTR_HEADER_WORDS + cpu * NTR_SLOT_WORDS;

			if (s[0] != cpu || !s[1] || s[2] > NTR_EXHAUSTED ||
			    s[11] != ntr_crc(s, 11) || s[12] != NTR_SLOT_COMMIT) {
				seq_printf(m, "CPU%u_RECORD_INTEGRITY=INVALID\n", cpu);
				continue;
			}
			seq_printf(m, "CPU%u_RECORD_INTEGRITY=VALID sequence=%u phase=%u "
				   "pid=%u tgid=%u birth_ns=%llu leader_birth_ns=%llu "
				   "exec_id=%llu\n", cpu, s[1], s[2], s[3], s[4],
				   (u64)s[5] | (u64)s[6] << 32,
				   (u64)s[7] | (u64)s[8] << 32,
				   (u64)s[9] | (u64)s[10] << 32);
		}
	}
	seq_puts(m, "RAW_WORDS=");
	for (i = 0; i < NTR_WORDS; i++)
		seq_printf(m, "%s%08x", i ? "," : "", h[i]);
	seq_putc(m, '\n');
	return 0;
}

static int ntr_status_show(struct seq_file *m, void *unused)
{
	seq_printf(m, "TASKREC_ENABLED=%s\nBUILD_ID=%s\n",
		   smp_load_acquire(&ntr_enabled) ? "YES" : "NO",
		   CONFIG_NEBULAOS_TASKREC_BUILD_ID);
	seq_puts(m, "RESET_ASSOCIATION=UNVERIFIED\nCPU0_USER_ASSOCIATION=UNKNOWN\n");
	return 0;
}

static int ntr_status_open(struct inode *inode, struct file *file)
{
	return single_open(file, ntr_status_show, NULL);
}

static ssize_t ntr_arm_write(struct file *file, const char __user *buffer,
			     size_t count, loff_t *offset)
{
	char command[42];
	u32 header[NTR_HEADER_WORDS] = {
		NTR_MAGIC, NTR_VERSION, NTR_WORDS * sizeof(u32),
		NTR_ENDIAN, NTR_CPUS,
	};
	uuid_t supplied, actual;
	unsigned int cpu, i;
	int ret;

	if (count != 40 && count != 41)
		return -EINVAL;
	if (copy_from_user(command, buffer, count))
		return -EFAULT;
	if (count == 41 && command[40] != '\n')
		return -EINVAL;
	command[40] = '\0';
	if (strncmp(command, "arm ", 4) || uuid_parse(command + 4, &supplied))
		return -EINVAL;
	get_boot_uuid(actual.b);
	if (!uuid_equal(&supplied, &actual))
		return -EINVAL;
	if (strlen(CONFIG_NEBULAOS_TASKREC_BUILD_ID) != 64 ||
	    hex2bin((u8 *)&header[9], CONFIG_NEBULAOS_TASKREC_BUILD_ID, 32) ||
	    !memchr_inv(&header[9], 0, 32))
		return -EINVAL;
	memcpy(&header[5], actual.b, UUID_SIZE);
	header[17] = 1;
	header[18] = ntr_crc(header, 18);

	ret = mutex_lock_interruptible(&ntr_arm_lock);
	if (ret)
		return ret;
	if (ntr_arm_attempted) {
		mutex_unlock(&ntr_arm_lock);
		return -EBUSY;
	}
	ntr_arm_attempted = true;
	for (cpu = 0; cpu < NTR_CPUS; cpu++)
		ntr_invalidate(cpu);
	for (i = 0; i < NTR_HEADER_WORDS - 1; i++)
		ntr_store(header[i], ntr_base + i * sizeof(u32));
	wmb();
	ntr_store(NTR_HEADER_COMMIT, ntr_base + (NTR_HEADER_WORDS - 1) * sizeof(u32));
	wmb();
	smp_store_release(&ntr_enabled, true);
	mutex_unlock(&ntr_arm_lock);
	return count;
}

static const struct proc_ops ntr_status_ops = {
	.proc_open = ntr_status_open,
	.proc_read = seq_read,
	.proc_write = ntr_arm_write,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

void __init nebulaos_taskrec_boot(void)
{
	struct device_node *node;
	struct reserved_mem *reserved;
	struct resource resource;
	int ret;

	BUILD_BUG_ON(NTR_WORDS * sizeof(u32) > SZ_4K);
	if (!ntr_reserved_ok)
		panic("nebulaos-taskrec: mandatory page reservation not completed");
	node = of_find_compatible_node(NULL, NULL, "nebulaos,taskrec");
	if (!node)
		panic("nebulaos-taskrec: mandatory reserved page missing");
	ret = of_address_to_resource(node, 0, &resource);
	reserved = of_reserved_mem_lookup(node);
	if (ret || !of_device_is_available(node) ||
	    !of_property_read_bool(node, "no-map") || !reserved ||
	    reserved->base != NTR_PHYS || reserved->size != SZ_4K ||
	    resource.start != NTR_PHYS || resource_size(&resource) != SZ_4K) {
		of_node_put(node);
		panic("nebulaos-taskrec: invalid mandatory reserved page");
	}
	of_node_put(node);
	ntr_base = ioremap(resource.start, SZ_4K);
	if (!ntr_base)
		panic("nebulaos-taskrec: cannot map mandatory reserved page");
	memcpy_fromio(ntr_previous, ntr_base, sizeof(ntr_previous));
	ntr_store(0, ntr_base + (NTR_HEADER_WORDS - 1) * sizeof(u32));
	wmb();
	if (!proc_create_single("nebulaos_taskrec_prev", 0400, NULL, ntr_previous_show) ||
	    !proc_create("nebulaos_taskrec", 0600, NULL, &ntr_status_ops))
		panic("nebulaos-taskrec: cannot create diagnostic interface");
	pr_info("nebulaos-taskrec: previous bytes saved, header consumed; recording off; association unverified\n");
}
