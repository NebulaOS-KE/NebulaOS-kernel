/*
 * Host simulation of NebulaOS-kernel clk-x2000.c's CPU clock code (the
 * section from NEBULAOS_CPU_MHZ_DEFAULT to x2000_clk_init), against a
 * simulated X2000 CPM with ke-dev's register values. Built twice:
 *   -DOLD: 1131814a (boot-time change only)
 *   -DNEW: the 1.0.6 kernel (boot-time + /proc/nebulaos_cpu_mhz)
 * "boot <scenario>" prints every register write and log line of the boot
 * path, for a byte-for-byte diff of old against new. "runtime" (NEW only)
 * checks the run-time path: register results, the delay-loop order
 * (longer before a faster change, after a slower one), no drift over many
 * changes, refusals, a PLL that does not lock, invalid input.
 */
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <stdarg.h>
#include <sys/types.h>

typedef uint32_t u32;
typedef uint16_t u16;
typedef uint8_t u8;
#define __init
#define __initdata
#define __initconst
#define __iomem
#define __user
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define EINVAL 22
#define EBUSY 16
#define EIO 5
#define ENOMEM 12
#include "cpm_offsets.h"

static char logbuf[1 << 16];
static size_t loglen;
#define pr_info(...) (loglen += snprintf(logbuf + loglen, sizeof(logbuf) - loglen, __VA_ARGS__))
#define pr_err(...) pr_info(__VA_ARGS__)
#define early_param(a, b)
#define late_initcall(f)

#define NR_CPUS 2
struct cpuinfo { unsigned int udelay_val; };
static struct cpuinfo cpu_data[NR_CPUS];
static unsigned long loops_per_jiffy;
#define for_each_possible_cpu(c) for ((c) = 0; (c) < NR_CPUS; (c)++)
#define mult_frac(x, n, d) ({ __typeof__(x) x_ = (x); __typeof__(n) n_ = (n); \
	__typeof__(d) d_ = (d); __typeof__(x_) q = x_ / d_; __typeof__(x_) r = x_ % d_; \
	q * n_ + r * n_ / d_; })
#define max(a, b) ((a) > (b) ? (a) : (b))

/* --- the simulated CPM ------------------------------------------------- */
static u32 regs[0x100 / 4];
static char fakebase[0x100];
static unsigned int apll_never_locks_at;	/* MHz; 0 = always locks */
struct wr { u32 off, val; unsigned int ud0, ud1; unsigned long lpj; };
static struct wr writes[512];
static int nwrites;

static unsigned int off_of(const volatile void *a)
{
	return (unsigned int)((const char *)a - fakebase);
}

static u32 readl(const volatile void *a)
{
	unsigned int off = off_of(a);
	u32 v = regs[off / 4];

	if (off == CPM_CPAPCR && (v & 1)) {	/* enabled: ON + LOCK after a while */
		unsigned int mhz = 24 * (((v >> 20) & 0x1ff) + 1);

		if (!apll_never_locks_at || mhz != apll_never_locks_at)
			v |= 0xc;
	}
	return v;	/* CPCSR: no divider busy, muxes settled */
}

static void writel(u32 v, volatile void *a)
{
	unsigned int off = off_of(a);

	if (off == CPM_CPAPCR || off == CPM_CPCCR)
		regs[off / 4] = v & ~(off == CPM_CPAPCR ? 0xcu : 0u);
	else
		regs[off / 4] = v;
	writes[nwrites++] = (struct wr){ off, v, cpu_data[0].udelay_val,
					 cpu_data[1].udelay_val, loops_per_jiffy };
}

/* ke-dev at power-up (boot loader: CPU 1200, L2 600; MPLL 1500; DDR from
 * the MPLL; peripherals off SCLK_A; I2S on the EPLL) */
static void kedev_regs(void)
{
	unsigned int i;
	static const u16 periph[] = { CPM_LPCDR, CPM_MSC0CDR, CPM_MSC1CDR, CPM_MSC2CDR,
		CPM_SFCCDR, CPM_SSICDR, CPM_CIMCDR, CPM_PWMCDR, CPM_ISPCDR, CPM_RSACDR,
		CPM_MACCDR, CPM_MACTXCDR, CPM_MACTXCDR1, CPM_MACPTP };
	static const u16 i2s[] = { CPM_I2S0CDR, CPM_I2S1CDR, CPM_I2S2CDR, CPM_I2S3CDR };

	memset(regs, 0, sizeof(regs));
	regs[CPM_CPCCR / 4] = 0x9a094410;
	regs[CPM_CPAPCR / 4] = 0x03100861;		/* reads 0x0310086d */
	regs[CPM_CPMPCR / 4] = (124u << 20) | (2u << 11) | 1;	/* 1500 MHz */
	regs[CPM_CPCSR / 4] = 0xf0000000;
	regs[CPM_DDRCDR / 4] = 0xa0000002;
	for (i = 0; i < ARRAY_SIZE(periph); i++)
		regs[periph[i] / 4] = 0x40000003;
	for (i = 0; i < ARRAY_SIZE(i2s); i++)
		regs[i2s[i] / 4] = 0x40000000;
	nwrites = 0;
	loglen = 0;
	logbuf[0] = 0;
	apll_never_locks_at = 0;
}

#ifdef NEW
struct inode;
struct file;
struct seq_file { char buf[64]; };
static int seq_printf(struct seq_file *m, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(m->buf, sizeof(m->buf), fmt, ap);
	va_end(ap);
	return 0;
}
static int single_open(struct file *f, int (*show)(struct seq_file *, void *), void *d)
{
	(void)f; (void)show; (void)d;
	return 0;
}
#define seq_read NULL
#define seq_lseek NULL
#define single_release NULL
struct proc_ops {
	int (*proc_open)(struct inode *, struct file *);
	void *proc_read, *proc_lseek, *proc_release;
	ssize_t (*proc_write)(struct file *, const char *, size_t, loff_t *);
};
static void *proc_create(const char *n, int mode, void *parent, const struct proc_ops *ops)
{
	(void)n; (void)mode; (void)parent; (void)ops;
	return (void *)1;
}
#define DEFINE_MUTEX(x) int x
#define mutex_lock(x) ((void)(x))
#define mutex_unlock(x) ((void)(x))
#define local_irq_save(f) ((f) = 0)
#define local_irq_restore(f) ((void)(f))
#endif

static int kstrtouint(const char *s, unsigned int base, unsigned int *res)
{
	char *e;
	unsigned long v;

	if (!*s || *s == '-' || *s == ' ' || *s == '+')
		return -EINVAL;
	v = strtoul(s, &e, base);
	if (*e == '\n')
		e++;
	if (*e || e == s || v > 0xffffffffUL)
		return -EINVAL;
	*res = (unsigned int)v;
	return 0;
}

#ifdef NEW
static int kstrtouint_from_user(const char *buf, size_t len, unsigned int base, unsigned int *res)
{
	char tmp[32];

	if (len >= sizeof(tmp))
		return -EINVAL;
	memcpy(tmp, buf, len);
	tmp[len] = 0;
	return kstrtouint(tmp, base, res);
}
#endif

#ifdef OLD
#include "old-section.c"
#else
#include "new-section.c"
#endif

/* --- boot: print everything, for the old/new diff ----------------------- */
static void dump(const char *title)
{
	int i;

	printf("== %s\n", title);
	for (i = 0; i < nwrites; i++)
		printf("W %02x %08x\n", writes[i].off, writes[i].val);
	printf("CPCCR %08x CPAPCR %08x\n", readl(fakebase + CPM_CPCCR), readl(fakebase + CPM_CPAPCR));
	printf("%s", logbuf);
}

static int boot(const char *scenario)
{
	kedev_regs();
	if (!strcmp(scenario, "912"))
		nebulaos_cpu_mhz = 912;
	else if (!strcmp(scenario, "960"))
		nebulaos_cpu_mhz = 960;
	else if (!strcmp(scenario, "1200"))
		nebulaos_cpu_mhz = 1200;
	else if (!strcmp(scenario, "0"))
		nebulaos_cpu_mhz = 0;
	else if (!strcmp(scenario, "1000"))
		nebulaos_cpu_mhz = 1000;
	else if (!strcmp(scenario, "i2s")) {
		nebulaos_cpu_mhz = 912;
		regs[CPM_I2S2CDR / 4] = 0;
	} else if (!strcmp(scenario, "msc")) {
		nebulaos_cpu_mhz = 912;
		regs[CPM_MSC1CDR / 4] = 0x00000003;
	} else if (!strcmp(scenario, "ahb")) {
		nebulaos_cpu_mhz = 912;
		regs[CPM_CPCCR / 4] = (0x9a094410 & ~(3u << 26)) | (1u << 26);
	} else if (!strcmp(scenario, "ddr")) {
		nebulaos_cpu_mhz = 912;
		regs[CPM_DDRCDR / 4] = 0x60000002;
	} else if (!strcmp(scenario, "mpll")) {
		nebulaos_cpu_mhz = 912;
		regs[CPM_CPMPCR / 4] = (123u << 20) | (2u << 11) | 1;
	} else if (!strcmp(scenario, "busy")) {
		nebulaos_cpu_mhz = 912;
		regs[CPM_CPCSR / 4] = 0xf0000001;
	} else if (!strcmp(scenario, "nolock")) {
		nebulaos_cpu_mhz = 912;
		apll_never_locks_at = 912;
	} else {
		fprintf(stderr, "unknown scenario %s\n", scenario);
		return 2;
	}
	nebulaos_x2000_cpu_clock(fakebase);
	dump(scenario);
	return 0;
}

#ifdef NEW
static int fails;
#define CHECK(cond, ...) do { if (!(cond)) { fails++; printf("FAIL %d: ", __LINE__); \
	printf(__VA_ARGS__); printf("\n"); } else passes++; } while (0)
static int passes;

static ssize_t pw(const char *s)
{
	loff_t pos = 0;

	nwrites = 0;
	loglen = 0;
	logbuf[0] = 0;
	return ncc_proc_write(NULL, s, strlen(s), &pos);
}

static int runtime(void)
{
	const unsigned int REF = 9085000;	/* about BogoMIPS 1817 at 912 MHz, HZ 100 */
	unsigned int up = mult_frac(REF, 1200u, 912u), i;
	struct seq_file m;
	ssize_t r;
	int k;

	kedev_regs();
	nebulaos_cpu_mhz = 912;
	nebulaos_x2000_cpu_clock(fakebase);
	ncc_base = fakebase;
	CHECK(ncc_cpu_mhz(fakebase) == 912, "boot clock %u", ncc_cpu_mhz(fakebase));
	/* calibrate_delay at the boot clock, both CPUs */
	cpu_data[0].udelay_val = cpu_data[1].udelay_val = REF;
	loops_per_jiffy = REF;
	CHECK(ncc_proc_init() == 0, "proc init");
	CHECK(ncc_ref_mhz == 912 && ncc_ref_lpj == REF && ncc_ref_udelay[1] == REF, "references");
	ncc_proc_show(&m, NULL);
	CHECK(!strcmp(m.buf, "912\n"), "read %s", m.buf);

	/* 912 -> 1200: longer delays before the first register write */
	r = pw("1200\n");
	CHECK(r == 5, "write 1200 returned %zd", r);
	CHECK(ncc_cpu_mhz(fakebase) == 1200, "now %u", ncc_cpu_mhz(fakebase));
	CHECK(readl(fakebase + CPM_CPAPCR) == 0x0310086d, "CPAPCR %08x", readl(fakebase + CPM_CPAPCR));
	CHECK(readl(fakebase + CPM_CPCCR) == 0x9a094410, "CPCCR %08x", readl(fakebase + CPM_CPCCR));
	CHECK(nwrites > 0, "no writes");
	for (k = 0; k < nwrites; k++)
		CHECK(writes[k].ud0 == up && writes[k].ud1 == up && writes[k].lpj == up,
		      "write %d of 912->1200 with udelay %u/%u (want %u before)", k,
		      writes[k].ud0, writes[k].ud1, up);
	CHECK(cpu_data[0].udelay_val == up && cpu_data[1].udelay_val == up && loops_per_jiffy == up,
	      "after 1200: %u %u %lu", cpu_data[0].udelay_val, cpu_data[1].udelay_val, loops_per_jiffy);
	CHECK(strstr(logbuf, "CPU 912 -> 1200 MHz, L2 600 MHz") && strstr(logbuf, "(run time)"),
	      "log: %s", logbuf);
	printf("log 912->1200: %s", logbuf);
	ncc_proc_show(&m, NULL);
	CHECK(!strcmp(m.buf, "1200\n"), "read %s", m.buf);

	/* 1200 -> 912: the delays stay long during the change, shorter after */
	r = pw("912");
	CHECK(r == 3, "write 912 returned %zd", r);
	CHECK(ncc_cpu_mhz(fakebase) == 912, "now %u", ncc_cpu_mhz(fakebase));
	for (k = 0; k < nwrites; k++)
		CHECK(writes[k].ud0 == up && writes[k].ud1 == up, "write %d of 1200->912 with udelay %u",
		      k, writes[k].ud0);
	CHECK(cpu_data[0].udelay_val == REF && cpu_data[1].udelay_val == REF && loops_per_jiffy == REF,
	      "after 912: %u %u %lu", cpu_data[0].udelay_val, cpu_data[1].udelay_val, loops_per_jiffy);
	printf("log 1200->912: %s", logbuf);

	/* no drift over many changes */
	for (i = 0; i < 500; i++) {
		r = pw(i & 1 ? "912" : "1200");
		CHECK(r > 0, "change %u returned %zd", i, r);
	}
	CHECK(ncc_cpu_mhz(fakebase) == 912 && cpu_data[0].udelay_val == REF &&
	      cpu_data[1].udelay_val == REF && loops_per_jiffy == REF,
	      "after 500 changes: %u MHz, %u %u %lu", ncc_cpu_mhz(fakebase),
	      cpu_data[0].udelay_val, cpu_data[1].udelay_val, loops_per_jiffy);
	r = pw("960");
	CHECK(r == 3 && ncc_cpu_mhz(fakebase) == 960 &&
	      cpu_data[0].udelay_val == mult_frac(REF, 960u, 912u), "960: %zd %u", r,
	      cpu_data[0].udelay_val);
	r = pw("912");

	/* already there: nothing written, no line, success */
	r = pw("912\n");
	CHECK(r == 4 && nwrites == 0 && loglen == 0, "same: %zd, %d writes, log %s", r, nwrites, logbuf);
	CHECK(cpu_data[0].udelay_val == REF, "same: udelay %u", cpu_data[0].udelay_val);

	/* invalid: nothing written */
	{
		static const char *bad[] = { "1000", "abc", "1224", "744", "", "\n", "-912", "1200 ",
					     "99999999999", "0", "1200x" };
		for (i = 0; i < ARRAY_SIZE(bad); i++) {
			r = pw(bad[i]);
			CHECK(r == -EINVAL && nwrites == 0, "'%s' returned %zd, %d writes", bad[i], r, nwrites);
		}
	}
	CHECK(cpu_data[0].udelay_val == REF && ncc_cpu_mhz(fakebase) == 912, "after invalid input");

	/* refused (an I2S clock on SCLK_A): nothing written, delays as before */
	regs[CPM_I2S1CDR / 4] = 0;
	r = pw("1200");
	CHECK(r == -EBUSY && nwrites == 0, "refused: %zd, %d writes", r, nwrites);
	CHECK(cpu_data[0].udelay_val == REF && cpu_data[1].udelay_val == REF && loops_per_jiffy == REF,
	      "refused: udelay %u", cpu_data[0].udelay_val);
	CHECK(strstr(logbuf, "CPU stays at 912 MHz: an I2S clock runs from SCLK_A"), "log: %s", logbuf);
	regs[CPM_I2S1CDR / 4] = 0x40000000;

	/* the APLL does not lock at 1200: back to the old setting, -EIO, 912 delays */
	apll_never_locks_at = 1200;
	r = pw("1200");
	CHECK(r == -EIO, "no lock: %zd", r);
	CHECK(ncc_cpu_mhz(fakebase) == 912, "no lock: now %u", ncc_cpu_mhz(fakebase));
	CHECK(cpu_data[0].udelay_val == REF && loops_per_jiffy == REF, "no lock: udelay %u",
	      cpu_data[0].udelay_val);
	CHECK(strstr(logbuf, "the APLL did not lock at the new clock; back to the old one"), "log: %s", logbuf);
	printf("log no lock: %s", logbuf);
	apll_never_locks_at = 0;
	r = pw("1200");
	CHECK(r == 4 && ncc_cpu_mhz(fakebase) == 1200 && cpu_data[0].udelay_val == up, "after no lock: %zd", r);

	printf("runtime: %d passed, %d failed\n", passes, fails);
	return fails ? 1 : 0;
}
#endif

int main(int argc, char **argv)
{
	if (argc == 3 && !strcmp(argv[1], "boot"))
		return boot(argv[2]);
#ifdef NEW
	if (argc == 2 && !strcmp(argv[1], "runtime"))
		return runtime();
#endif
	fprintf(stderr, "usage: sim boot <scenario> | sim runtime\n");
	return 2;
}
