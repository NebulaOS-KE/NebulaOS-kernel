/* SPDX-License-Identifier: GPL-2.0 */
/* Host test environment for the actual recorder C, not a MIPS/DRAM emulator. */
#include <errno.h>
#include <setjmp.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t u8;
typedef uint32_t u32;
typedef unsigned long long u64;
typedef u64 phys_addr_t;
typedef long ssize_t;
typedef struct { u8 b[16]; } uuid_t;
#define __init
#define __initdata
#define __iomem
#define __force
#define __user
#define CONFIG_NEBULAOS_TASKREC_BUILD_ID "1212121212121212121212121212121212121212121212121212121212121212"
#define SZ_4K 4096
#define UUID_SIZE 16
#define U32_MAX UINT32_MAX
#define PF_KTHREAD 1
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define BUILD_BUG_ON(x) _Static_assert(!(x), "build assertion")
#define lower_32_bits(v) ((u32)(v))
#define upper_32_bits(v) ((u32)((u64)(v) >> 32))
#define DEFINE_MUTEX(name) int name
#define DEFINE_PER_CPU(type, name) type name[2]
#define raw_cpu_read(name) (name[test_cpu])
#define raw_cpu_write(name, value) (name[test_cpu] = (value))
#define smp_load_acquire(p) (*(p))
#define smp_store_release(p, v) (*(p) = (v))
#define preempt_disable() ((void)0)
#define preempt_enable() ((void)0)
#define local_irq_save(flags) ((flags) = 0)
#define local_irq_restore(flags) ((void)(flags))
#define memcpy_fromio memcpy
#define copy_from_user(to, from, size) (memcpy(to, from, size), 0)
#define pr_info(...) ((void)0)

static u32 retained[1024];
static unsigned int test_cpu, test_stores, test_completions;
static int fail_stage;
static jmp_buf panic_target;
static void *test_current;
#define current ((struct task_struct *)test_current)
struct task_struct {
	u64 start_boottime, self_exec_id;
	struct task_struct *group_leader;
	unsigned int pid, tgid, flags;
	bool nebulaos_taskrec_terminal, in_execve;
	void *mm;
};
static unsigned int raw_smp_processor_id(void) { return test_cpu; }
static void test_store(u32 *p, u32 v) { *p = v; test_stores++; }
#define WRITE_ONCE(p, v) test_store(&(p), (v))
static void wmb(void) { test_completions++; }
static int mutex_lock_interruptible(int *lock) { return 0; }
static void mutex_unlock(int *lock) {}

static u32 crc32_le(u32 crc, const u8 *bytes, size_t count)
{
	for (size_t i = 0; i < count; i++) {
		crc ^= bytes[i];
		for (unsigned int bit = 0; bit < 8; bit++)
			crc = (crc >> 1) ^ (0xedb88320U & (0U - (crc & 1)));
	}
	return crc;
}

static int hex2bin(u8 *out, const char *in, size_t count)
{
	for (size_t i = 0; i < count; i++) {
		unsigned int value;
		char pair[3] = { in[i * 2], in[i * 2 + 1], 0 };
		if (!pair[0] || !pair[1] || strspn(pair, "0123456789abcdefABCDEF") != 2)
			return -EINVAL;
		if (sscanf(pair, "%2x", &value) != 1)
			return -EINVAL;
		out[i] = value;
	}
	return 0;
}
static int uuid_parse(const char *text, uuid_t *uuid)
{
	char hex[33];
	unsigned int pos = 0;
	if (strlen(text) != 36)
		return -EINVAL;
	for (unsigned int i = 0; i < 36; i++) {
		if (i == 8 || i == 13 || i == 18 || i == 23) {
			if (text[i] != '-')
				return -EINVAL;
		} else {
			hex[pos++] = text[i];
		}
	}
	hex[32] = 0;
	return hex2bin(uuid->b, hex, 16);
}
static void get_boot_uuid(u8 *out)
{
	uuid_t boot;
	uuid_parse("fca4eb14-7881-46da-9ac9-4f3d29f17741", &boot);
	memcpy(out, boot.b, 16);
}
static bool uuid_equal(const uuid_t *a, const uuid_t *b) { return !memcmp(a, b, 16); }
static void *memchr_inv(const void *p, int value, size_t count)
{
	const u8 *bytes = p;
	for (size_t i = 0; i < count; i++)
		if (bytes[i] != value)
			return (void *)&bytes[i];
	return NULL;
}

struct inode {};
struct file {};
struct seq_file { char text[8192]; size_t used; };
static void seq_puts(struct seq_file *m, const char *s)
{
	m->used += snprintf(m->text + m->used, sizeof(m->text) - m->used, "%s", s);
}
static void seq_printf(struct seq_file *m, const char *format, ...)
{
	va_list args;
	va_start(args, format);
	m->used += vsnprintf(m->text + m->used, sizeof(m->text) - m->used, format, args);
	va_end(args);
}
static void seq_putc(struct seq_file *m, char c)
{
	char text[2] = { c, 0 };
	seq_puts(m, text);
}
static int single_open(struct file *f, int (*show)(struct seq_file *, void *), void *data) { return 0; }
static ssize_t seq_read(struct file *f, char *b, size_t n, loff_t *o) { return 0; }
static loff_t seq_lseek(struct file *f, loff_t o, int w) { return 0; }
static int single_release(struct inode *i, struct file *f) { return 0; }
struct proc_ops {
	int (*proc_open)(struct inode *, struct file *);
	ssize_t (*proc_read)(struct file *, char *, size_t, loff_t *);
	ssize_t (*proc_write)(struct file *, const char *, size_t, loff_t *);
	loff_t (*proc_lseek)(struct file *, loff_t, int);
	int (*proc_release)(struct inode *, struct file *);
};
static void *proc_create_single(const char *n, int mode, void *p, int (*s)(struct seq_file *, void *))
{
	return fail_stage == 5 ? NULL : (void *)1;
}
static void *proc_create(const char *n, int mode, void *p, const struct proc_ops *ops)
{
	return fail_stage == 5 ? NULL : (void *)1;
}

struct device_node {};
struct resource { u64 start, end; };
struct reserved_mem { u64 base, size; };
static struct device_node test_node;
static struct reserved_mem test_reserved = { 0x0e251000, 4096 };
static bool of_flat_dt_is_compatible(unsigned long node, const char *name) { return node == 1; }
static bool memblock_is_region_memory(phys_addr_t base, phys_addr_t size)
{
	return fail_stage != 7;
}
static struct device_node *of_find_compatible_node(void *a, void *b, const char *name)
{
	return fail_stage == 1 ? NULL : &test_node;
}
static int of_address_to_resource(struct device_node *node, int index, struct resource *r)
{
	r->start = 0x0e251000;
	r->end = r->start + 4095;
	return 0;
}
static struct reserved_mem *of_reserved_mem_lookup(struct device_node *node)
{
	return fail_stage == 2 ? NULL : &test_reserved;
}
static bool of_device_is_available(struct device_node *node) { return fail_stage != 3; }
static bool of_property_read_bool(struct device_node *node, const char *name) { return true; }
static u64 resource_size(struct resource *r) { return r->end - r->start + 1; }
static void of_node_put(struct device_node *node) {}
static void *ioremap(u64 address, size_t size) { return fail_stage == 4 ? NULL : retained; }
static void __attribute__((noreturn)) panic(const char *format, ...)
{
	longjmp(panic_target, 1);
}
