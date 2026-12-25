// SPDX-License-Identifier: GPL-2.0-only
/*
 * mocord: run stock MOCOR code inside the phone's Linux, at stock's own
 * addresses (docs/modem.md, milestone M1). Single-threaded, no ThreadX yet: it calls
 * stock functions one by one, with a handful of OS functions replaced.
 *
 *   mocord [--fake FILE] [-d DIR] CMD...
 *     DIR   holds code.bin rw.bin iram.bin nv.bin hooks.txt (src/re/mocord_prep.py);
 *           default /sdcard/.weaveros/mocord
 *     CMD   call:ADDR[:ARG...]   call a stock function (Thumb), print r0
 *           acall:ADDR[:ARG...]  the same for an ARM-mode entry
 *           set:ADDR:VAL         32-bit write in the process (stock RAM)
 *           get:ADDR             32-bit read in the process
 *           pw:PHYS:VAL          32-bit physical write through /dev/mem
 *           pr:PHYS              32-bit physical read through /dev/mem
 *           isr:LINE             run the handler stock registered for LINE once
 *           load:FILE:ADDR       copy a file into the process at ADDR
 *           trace:1 | trace:0    print every register access of later calls
 *                                (I/O below 0xC0000000 is then emulated too)
 *           physsum:PHYS:LEN     checksum physical memory per MiB (who still writes there?)
 *           chain:ADDR:OFF:OFF.. print 4 words at ADDR, then at [ADDR]+OFF, ...
 *           native:NAME          remove the hooks called NAME (hooks.txt)
 *           txinit               start stock's ThreadX kernel (docs/modem.md)
 *           txrun:MS             run stock's threads for MS milliseconds (0 = until killed)
 *           tun:CID              bridge PDP context CID to the Linux interface mdm0 (docs/connectivity.md)
 *           serve:PORT           AT commands over TCP while stock runs (scripts/phone-at.py)
 *           later:MS:ADDR[:ARG..] call a stock function from a stock thread, MS into txrun
 *           at:MS:COMMAND        send an AT command line to stock's AT task, MS into txrun;
 *                                answers are printed as "AT< ..." (docs/modem.md)
 *           threads              list stock's threads
 *           park:NAME            never run that thread (spaces written as +)
 *           irqfwd               take stock's interrupt lines from Linux (/dev/mocirq)
 *           lines                list the handlers stock registered
 *           raise:LINE           pretend a line fired (before txrun)
 *           txtest               self-test: two threads, sleeps, tick
 *           dump:ADDR:LEN:FILE   write process memory (DSP RAM, on-chip RAM) to a file
 *           sleep:MS             wait
 *           timeout:SECONDS      abort later calls that run longer (default 5)
 *     --fake FILE  use a sparse file as "physical memory" instead of /dev/mem
 *                  (PC test under qemu-arm; nothing reaches hardware)
 *
 * Memory (virtual = physical where hardware or the DSPs can see it):
 *   0x00000000..0x00002000  not mappable on ARM Linux: stock's on-chip RAM code
 *                           (iram.bin) lives at IRAM_ALIAS; jumps redirected,
 *                           data accesses emulated
 *   0x00002000..0x00020000  /dev/mem: on-chip RAM (DSP dual-port queues)
 *   0x80000000..0x80E65000  /dev/mem: DSP RAMs, CM4 code, stock buffers
 *   0x80E65000..            private: code.bin (stock image, copy-on-write)
 *   0x81A92000..0x826B7000  private: RW data (rw.bin at 0x81C20000) and BSS
 *   0x83FE0000..0x84000000  private: zeroed (stock scatter record)
 *   0x84100000..0x84900000  private: pool for stock's OSA allocations
 *   other I/O below 0xC0000000: mapped page by page on first touch
 *   I/O at 0xC0000000 and up (modem blocks): each access is emulated in the
 *   SIGSEGV handler through a /dev/mem alias (Linux user space ends there).
 * Hazards (docs/gsm-dsp.md): never call stock code that reads 0xE0020000, 0xE0101000
 * or 0xD15Exxxx before the radio power-on 0x8106469a has run in this boot.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sched.h>
#include <setjmp.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <linux/if.h>
#include <linux/if_tun.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <termios.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

#define PG 0x1000u

static uint32_t user_len; /* bytes of user.bin mapped at 0x88000200 */
#define CODE_VA 0x80A06000u
#define RW_VA 0x81730000u
#define DATA_LO 0x8158F000u
#define DATA_HI 0x81E9A000u
#define IRAM_ALIAS \
	0x8F000000u /* stock's code for on-chip RAM 0..0x2000 (ARM Linux
				 * cannot map the first two pages): jumps there are
				 * redirected here, data accesses emulated against it */

static int memfd = -1;
static int fw_freed;
static const char *dir = "/sdcard/.weaveros/mocord";
static size_t code_map_len, user_map_len;
static sigjmp_buf abort_call;
static volatile int in_call;
void tx_dump_threads(void);
static unsigned long emulated, mapped_pages;

/* Shared words between mocord and its watchdog child.  The child runs at a
 * higher SCHED_FIFO priority than the main thread, because this kernel has
 * CONFIG_PREEMPT_NONE and no CONFIG_RT_GROUP_SCHED (so global RT throttling
 * is compiled out): if the main thread busy-loops at RT priority, a normal
 * watchdog and sshd are starved and the guest goes silent.  The main thread
 * updates the beat and answers the child's periodic SIGURG snapshots. */
enum {
	WD_BEAT,      /* activity counter updated by stock/host progress */
	WD_SNAP_SEQ,  /* incremented by on_snap after filling the fields below */
	WD_SNAP_PC,
	WD_SNAP_LR,
	WD_SNAP_SP,
	WD_SNAP_THREAD, /* stock OS thread pointer at the snapshot */
	WD_TXRUN,       /* 1 while tx_run is active */
	WD_SNAP_CUR,    /* stock TX_CUR at the snapshot */
	WD_SNAP_EXEC,   /* stock TX_EXEC at the snapshot */
	WD_SNAP_VIRQ,   /* virq_off at the snapshot */
	WD_L115_REASON, /* line 115 readiness gate state */
	WD_L115_EVENTS,
	WD_L115_PASS,
	WD_L115_BLOCK,
	WD_L115_RTC,
	WD_L115_PREV,
	WD_L115_R0,
	WD_L115_R1,
	WD_L115_US,
	WD_L115_PTR,
	WD_L115_MARK,
	WD_L113_EVENTS,
	WD_L113_PASS,
	WD_L113_BLOCK,
	WD_TX_TICKS,
	WD_TX_IRQS,
	WD_FWD_HELD,
	WD_PMIC_ADDR,
	WD_PMIC_VAL,
	WD_PMIC_WR,
	WD_PMIC_EVENTS,
	WD_GPIO_LINES,
	WD_FWD_OFF,
	WD_SWITCHES,
	WD_NWORDS,
};
static volatile uint32_t *wd_shm;

static void wd_beat(void)
{
	if (wd_shm)
		wd_shm[WD_BEAT]++;
}

static void die(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
	exit(1);
}

static void *map_fixed(uint32_t va, uint32_t len, int prot, int flags, int fd,
		       off_t off)
{
	void *p = mmap((void *)va, len, prot, flags | MAP_FIXED, fd, off);

	if (p == MAP_FAILED)
		die("mmap %#x+%#x: %s", va, len, strerror(errno));
	return p;
}

static long meminfo_kb(const char *key)
{
	char buf[2048], *p;
	ssize_t n;
	size_t off = 0;
	int fd = open("/proc/meminfo", O_RDONLY);
	long kb = -1;

	if (fd < 0)
		return -1;
	while (off + 1 < sizeof(buf)) {
		n = read(fd, buf + off, sizeof(buf) - 1 - off);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (n == 0)
			break;
		off += (size_t)n;
	}
	close(fd);
	buf[off] = 0;
	if ((p = strstr(buf, key))) {
		p += strlen(key);
		while (*p == ' ' || *p == '\t')
			p++;
		kb = strtol(p, NULL, 10);
	}
	return kb;
}

static long mem_available_kb(void)
{
	return meminfo_kb("MemAvailable:");
}

/* Read one "Key:   N kB" field from /proc/<pid>/status. */
static long proc_status_kb(pid_t pid, const char *key)
{
	char path[64], buf[4096], *p;
	ssize_t n;
	size_t off = 0;
	int fd;

	snprintf(path, sizeof(path), "/proc/%d/status", (int)pid);
	fd = open(path, O_RDONLY);
	if (fd < 0)
		return -1;
	while (off + 1 < sizeof(buf)) {
		n = read(fd, buf + off, sizeof(buf) - 1 - off);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (n == 0)
			break;
		off += (size_t)n;
	}
	close(fd);
	buf[off] = 0;
	if (!(p = strstr(buf, key)))
		return -1;
	p += strlen(key);
	while (*p == ' ' || *p == '\t')
		p++;
	return strtol(p, NULL, 10);
}

static void mem_summary(const char *tag)
{
	printf("  mem %s: MemAvailable %ld kB, Mlocked %ld kB, Unevictable %ld kB, Cached %ld kB, SwapFree %ld kB; mocord VmRSS %ld kB VmLck %ld kB\n",
	       tag, meminfo_kb("MemAvailable:"), meminfo_kb("Mlocked:"),
	       meminfo_kb("Unevictable:"), meminfo_kb("Cached:"),
	       meminfo_kb("SwapFree:"), proc_status_kb(getpid(), "VmRSS:"),
	       proc_status_kb(getpid(), "VmLck:"));
}

/* Sum Rss/Locked from /proc/self/smaps over a virtual range, scaling for
 * partially overlapping VMAs.  Used to verify that prefaulted CP code pages
 * are both resident and locked after mlock2(ONFAULT). */
static void range_smaps_kb(uint32_t lo, uint32_t hi, long *rss, long *locked)
{
	FILE *f = fopen("/proc/self/smaps", "r");
	char line[512];
	unsigned long span = 0, overlap = 0;
	long r = 0, l = 0;

	*rss = *locked = -1;
	if (!f)
		return;
	while (fgets(line, sizeof(line), f)) {
		unsigned long a, b;
		long v;

		if (sscanf(line, "%lx-%lx", &a, &b) == 2) {
			unsigned long lo2 = lo, hi2 = hi, x, y;

			span = b > a ? b - a : 0;
			x = a > lo2 ? a : lo2;
			y = b < hi2 ? b : hi2;
			overlap = y > x ? y - x : 0;
			continue;
		}
		if (!overlap || !span)
			continue;
		if (sscanf(line, "Rss: %ld kB", &v) == 1)
			r += v * (long)overlap / (long)span;
		else if (sscanf(line, "Locked: %ld kB", &v) == 1)
			l += v * (long)overlap / (long)span;
	}
	fclose(f);
	*rss = r;
	*locked = l;
}

/* Streaming SHA-256 for verifying staged images against the launcher's
 * manifest.  The earlier setup hashed whole mappings and called
 * drop_caches 18 times, faulting every code/user page and evicting the
 * clean page cache; that churn plus full-image mlock caused run-94 OOM and
 * left hot pages to major-fault again.  Verify bytes as they are read once,
 * leave those clean pages in the page cache, and let mlock2(ONFAULT) pin
 * only pages stock actually touches. */
struct sha256 {
	uint32_t s[8];
	uint64_t bits;
	uint8_t buf[64];
	size_t n;
};

static const uint32_t sha256_k[64] = {
	0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
	0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
	0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
	0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
	0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
	0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
	0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
	0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
	0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
	0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
	0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
	0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
	0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
	0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
	0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
	0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};

static uint32_t ror32(uint32_t x, unsigned n)
{
	return (x >> n) | (x << (32u - n));
}

static void sha256_init(struct sha256 *c)
{
	static const uint32_t iv[8] = {
		0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
		0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u,
	};

	memcpy(c->s, iv, sizeof(iv));
	c->bits = 0;
	c->n = 0;
}

static void sha256_block(struct sha256 *ctx, const uint8_t *p)
{
	uint32_t w[64], a, b, c, d, e, f, g, h;

	for (unsigned i = 0; i < 16; i++)
		w[i] = (uint32_t)p[i * 4] << 24 |
		       (uint32_t)p[i * 4 + 1] << 16 |
		       (uint32_t)p[i * 4 + 2] << 8 | p[i * 4 + 3];
	for (unsigned i = 16; i < 64; i++) {
		uint32_t s0 = ror32(w[i - 15], 7) ^ ror32(w[i - 15], 18) ^
			      (w[i - 15] >> 3);
		uint32_t s1 = ror32(w[i - 2], 17) ^ ror32(w[i - 2], 19) ^
			      (w[i - 2] >> 10);

		w[i] = w[i - 16] + s0 + w[i - 7] + s1;
	}
	a = ctx->s[0];
	b = ctx->s[1];
	c = ctx->s[2];
	d = ctx->s[3];
	e = ctx->s[4];
	f = ctx->s[5];
	g = ctx->s[6];
	h = ctx->s[7];
	for (unsigned i = 0; i < 64; i++) {
		uint32_t s1 = ror32(e, 6) ^ ror32(e, 11) ^ ror32(e, 25);
		uint32_t ch = (e & f) ^ (~e & g);
		uint32_t s0 = ror32(a, 2) ^ ror32(a, 13) ^ ror32(a, 22);
		uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
		uint32_t t1 = h + s1 + ch + sha256_k[i] + w[i];
		uint32_t t2 = s0 + maj;

		h = g;
		g = f;
		f = e;
		e = d + t1;
		d = c;
		c = b;
		b = a;
		a = t1 + t2;
	}
	ctx->s[0] += a;
	ctx->s[1] += b;
	ctx->s[2] += c;
	ctx->s[3] += d;
	ctx->s[4] += e;
	ctx->s[5] += f;
	ctx->s[6] += g;
	ctx->s[7] += h;
}

static void sha256_update(struct sha256 *c, const void *p, size_t n)
{
	const uint8_t *b = p;

	c->bits += (uint64_t)n * 8u;
	while (n) {
		size_t k = 64 - c->n;

		if (k > n)
			k = n;
		memcpy(c->buf + c->n, b, k);
		c->n += k;
		b += k;
		n -= k;
		if (c->n == 64) {
			sha256_block(c, c->buf);
			c->n = 0;
		}
	}
}

static void sha256_final(struct sha256 *c, uint8_t out[32])
{
	uint64_t bits = c->bits;
	uint8_t pad[72] = { 0x80 };
	size_t padn = (c->n < 56 ? 56 : 120) - c->n;

	for (unsigned i = 0; i < 8; i++)
		pad[padn + i] = (uint8_t)(bits >> (56 - i * 8));
	sha256_update(c, pad, padn + 8);
	for (unsigned i = 0; i < 8; i++) {
		out[i * 4] = (uint8_t)(c->s[i] >> 24);
		out[i * 4 + 1] = (uint8_t)(c->s[i] >> 16);
		out[i * 4 + 2] = (uint8_t)(c->s[i] >> 8);
		out[i * 4 + 3] = (uint8_t)c->s[i];
	}
}

static void sha256_hex(const uint8_t h[32], char out[65])
{
	static const char x[] = "0123456789abcdef";

	for (unsigned i = 0; i < 32; i++) {
		out[i * 2] = x[h[i] >> 4];
		out[i * 2 + 1] = x[h[i] & 15];
	}
	out[64] = 0;
}

/* Look up @path's basename in <dir>/manifest.sha256.  Returns 1 with the
 * expected hash, 0 when running directly from /lib/firmware without a
 * manifest (pre-trusted squashfs), or -1 for a staged image without a
 * matching manifest entry. */
static int manifest_lookup(const char *path, uint8_t out[32])
{
	const char *base = strrchr(path, '/');
	char mp[600], line[400];
	FILE *f;

	base = base ? base + 1 : path;
	snprintf(mp, sizeof(mp), "%s/manifest.sha256", dir);
	f = fopen(mp, "r");
	if (!f) {
		if (!strncmp(dir, "/lib/firmware/", 14))
			return 0;
		printf("!! %s: cannot open manifest for %s: %s\n", mp, path,
		       strerror(errno));
		return -1;
	}
	while (fgets(line, sizeof(line), f)) {
		uint8_t h[32];
		char *p = line;
		int ok = 1;

		while (*p == ' ' || *p == '\t')
			p++;
		if (strlen(p) < 66)
			continue;
		for (unsigned i = 0; i < 32; i++) {
			int hi = p[i * 2], lo = p[i * 2 + 1];
			unsigned a = hi >= '0' && hi <= '9' ? (unsigned)(hi - '0') :
				     hi >= 'a' && hi <= 'f' ? (unsigned)(hi - 'a' + 10) :
				     hi >= 'A' && hi <= 'F' ? (unsigned)(hi - 'A' + 10) : 99;
			unsigned b = lo >= '0' && lo <= '9' ? (unsigned)(lo - '0') :
				     lo >= 'a' && lo <= 'f' ? (unsigned)(lo - 'a' + 10) :
				     lo >= 'A' && lo <= 'F' ? (unsigned)(lo - 'A' + 10) : 99;

			if (a > 15 || b > 15) {
				ok = 0;
				break;
			}
			h[i] = (uint8_t)(a << 4 | b);
		}
		if (!ok)
			continue;
		p += 64;
		if (*p != ' ' && *p != '\t')
			continue;
		while (*p == ' ' || *p == '\t')
			p++;
		char *e = p + strlen(p);
		while (e > p && (e[-1] == '\n' || e[-1] == '\r' ||
				 e[-1] == ' ' || e[-1] == '\t'))
			*--e = 0;
		if (!strcmp(p, base)) {
			memcpy(out, h, 32);
			fclose(f);
			return 1;
		}
	}
	fclose(f);
	if (!strncmp(dir, "/lib/firmware/", 14))
		return 0;
	printf("!! %s: no manifest entry for %s\n", mp, base);
	return -1;
}

static void fadvise_drop(int fd)
{
	(void)posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED);
}

/* Hash @len bytes at offset 0; return 0 if @fd matches @want, 1 on a
 * hash mismatch, -1 on a read failure.  The file's clean page cache stays
 * populated on success, so later mapping faults are minor and fast. */
static int sha256_fd_check(int fd, const char *path, size_t len,
			   const uint8_t want[32], uint8_t got[32])
{
	uint8_t buf[4096];
	struct sha256 c;

	sha256_init(&c);
	for (off_t off = 0; off < (off_t)len;) {
		size_t n = len - (size_t)off;
		ssize_t k;

		if (n > sizeof(buf))
			n = sizeof(buf);
		k = pread(fd, buf, n, off);
		if (k < 0 && errno == EINTR)
			continue;
		if (k <= 0) {
			printf("!! %s: read failed at %#llx: %s\n", path,
			       (long long)off,
			       k < 0 ? strerror(errno) : "short read");
			return -1;
		}
		sha256_update(&c, buf, (size_t)k);
		off += k;
	}
	sha256_final(&c, got);
	return memcmp(got, want, 32) ? 1 : 0;
}

/* Verify a small read-only file before parsing it (hooks.txt). */
static void verify_file(const char *path)
{
	uint8_t want[32], got[32];
	char hx[65], wx[65];
	int have = manifest_lookup(path, want);
	struct stat st;
	int fd;

	if (have < 0)
		die("%s: manifest error", path);
	if (!have)
		return;
	fd = open(path, O_RDONLY);
	if (fd < 0 || fstat(fd, &st))
		die("%s: %s", path, strerror(errno));
	for (int attempt = 0; attempt < 5; attempt++) {
		int r = sha256_fd_check(fd, path, (size_t)st.st_size, want,
					got);

		if (!r) {
			close(fd);
			return;
		}
		if (r > 0) {
			sha256_hex(got, hx);
			sha256_hex(want, wx);
			printf("!! %s: sha256 mismatch %s != %s (attempt %d), retrying\n",
			       path, hx, wx, attempt + 1);
		}
		fadvise_drop(fd);
	}
	close(fd);
	die("%s: failed sha256 verification", path);
}

static void read_verified(int fd, const char *path, void *dst, size_t len)
{
	uint8_t want[32], got[32], buf[4096];
	char hx[65], wx[65];
	int have = manifest_lookup(path, want);

	if (have < 0)
		die("%s: manifest error", path);
	if (!have) {
		for (off_t off = 0; off < (off_t)len;) {
			ssize_t k = pread(fd, (char *)dst + off,
					  len - (size_t)off, off);

			if (k < 0 && errno == EINTR)
				continue;
			if (k <= 0)
				die("%s: read failed", path);
			off += k;
		}
		return;
	}
	for (int attempt = 0; attempt < 5; attempt++) {
		struct sha256 c;
		int ok = 1;

		sha256_init(&c);
		for (off_t off = 0; off < (off_t)len;) {
			size_t n = len - (size_t)off;
			ssize_t k;

			if (n > sizeof(buf))
				n = sizeof(buf);
			k = pread(fd, buf, n, off);
			if (k < 0 && errno == EINTR)
				continue;
			if (k <= 0) {
				printf("!! %s: read failed at %#llx: %s\n",
				       path, (long long)off,
				       k < 0 ? strerror(errno) : "short read");
				ok = 0;
				break;
			}
			sha256_update(&c, buf, (size_t)k);
			memcpy((char *)dst + off, buf, (size_t)k);
			off += k;
		}
		if (ok) {
			sha256_final(&c, got);
			if (!memcmp(got, want, 32))
				return;
			sha256_hex(got, hx);
			sha256_hex(want, wx);
			printf("!! %s: sha256 mismatch %s != %s (attempt %d), retrying\n",
			       path, hx, wx, attempt + 1);
		}
		fadvise_drop(fd);
	}
	die("%s: failed read verification", path);
}

/* Map a stock image directly from the file after verifying its bytes once
 * against the manifest.  Do not touch the new mapping: stock pages are
 * faulted lazily and mlock2(ONFAULT) pins them only when stock uses them.
 * The verified clean page cache stays warm, so first faults are minor. */
static void map_verified_image(const char *path, uint32_t va,
			       size_t map_len, size_t file_len, int prot)
{
	uint8_t want[32], got[32];
	char hx[65], wx[65];
	int have = manifest_lookup(path, want);

	if (have < 0)
		die("%s: manifest error", path);
	for (int attempt = 0; attempt < 6; attempt++) {
		struct stat st;
		int fd = open(path, O_RDONLY);

		if (fd < 0 || fstat(fd, &st))
			die("%s: %s", path, strerror(errno));
		if ((size_t)st.st_size != file_len)
			die("%s: size changed", path);
		if (have) {
			int r = sha256_fd_check(fd, path, file_len, want,
						got);

			if (r) {
				if (r > 0) {
					sha256_hex(got, hx);
					sha256_hex(want, wx);
					printf("!! %s: sha256 mismatch %s != %s (attempt %d), retrying\n",
					       path, hx, wx, attempt + 1);
				}
				fadvise_drop(fd);
				close(fd);
				continue;
			}
		}
		map_fixed(va, (uint32_t)map_len, prot, MAP_PRIVATE, fd, 0);
		close(fd);
		printf("  mapped verified %s at %#x (%#zx bytes, lazy)%s\n",
		       path, va, file_len, have ? "" : " (source)");
		return;
	}
	die("%s: failed mapping verification", path);
}

static void load_file(const char *name, uint32_t va, uint32_t max)
{
	char path[512];
	struct stat st;
	int fd;

	snprintf(path, sizeof(path), "%s/%s", dir, name);
	fd = open(path, O_RDONLY);
	if (fd < 0 || fstat(fd, &st))
		die("%s: %s", path, strerror(errno));
	if ((uint32_t)st.st_size > max)
		die("%s: too big", path);
	read_verified(fd, path, (void *)(uintptr_t)va, (size_t)st.st_size);
	close(fd);
}

/* ---- async-signal-safe writer for fault / signal paths ---- */

struct sigbuf {
	int fd;
	size_t n;
	char buf[512];
};

static void sb_flush(struct sigbuf *b)
{
	size_t off = 0;

	while (off < b->n) {
		ssize_t w = write(b->fd, b->buf + off, b->n - off);

		if (w < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (w == 0)
			break;
		off += (size_t)w;
	}
	b->n = 0;
}

static void sb_putc(struct sigbuf *b, char c)
{
	if (b->n == sizeof(b->buf))
		sb_flush(b);
	b->buf[b->n++] = c;
}

static void sb_puts(struct sigbuf *b, const char *s)
{
	while (*s)
		sb_putc(b, *s++);
}

static void sb_hex(struct sigbuf *b, unsigned long v, int width, int prefix)
{
	static const char xd[] = "0123456789abcdef";
	char tmp[16];
	int i = 0;

	if (prefix)
		sb_puts(b, "0x");
	do {
		tmp[i++] = xd[v & 15];
		v >>= 4;
	} while (v);
	while (i < width)
		tmp[i++] = '0';
	while (i > 0)
		sb_putc(b, tmp[--i]);
}

static void sb_u64(struct sigbuf *b, uint64_t v)
{
	char tmp[24];
	int i = 0;

	do {
		tmp[i++] = (char)('0' + (v % 10));
		v /= 10;
	} while (v);
	while (i > 0)
		sb_putc(b, tmp[--i]);
}

static void sb_dec(struct sigbuf *b, long v)
{
	if (v < 0) {
		sb_putc(b, '-');
		sb_u64(b, (uint64_t)(-(v + 1)) + 1u);
	} else {
		sb_u64(b, (uint64_t)v);
	}
}

/* ---- physical memory (/dev/mem or the fake file) ---- */

static volatile void *phys_alias(uint32_t pa)
{
	static struct {
		uint32_t page;
		char *va;
	} cache[128];
	static unsigned next;
	uint32_t page = pa & ~(PG - 1);

	for (unsigned i = 0; i < 128; i++)
		if (cache[i].va && cache[i].page == page)
			return cache[i].va + (pa & (PG - 1));
	char *va = mmap(NULL, PG, PROT_READ | PROT_WRITE, MAP_SHARED, memfd,
			(off_t)page);

	if (va == MAP_FAILED) {
		struct sigbuf b = { .fd = 2 };

		sb_puts(&b, "alias ");
		sb_hex(&b, pa, 0, 1);
		sb_puts(&b, ": mmap failed (errno ");
		sb_dec(&b, errno);
		sb_puts(&b, ")\n");
		sb_flush(&b);
		_exit(1);
	}
	if (cache[next].va)
		munmap(cache[next].va, PG);
	cache[next].page = page;
	cache[next].va = va;
	next = (next + 1) % 128;
	return va + (pa & (PG - 1));
}

static uint32_t prd(uint32_t pa, int size)
{
	volatile void *p = phys_alias(pa);

	return size == 1 ? *(volatile uint8_t *)p :
	       size == 2 ? *(volatile uint16_t *)p :
			   *(volatile uint32_t *)p;
}

static void pwr(uint32_t pa, uint32_t v, int size)
{
	volatile void *p = phys_alias(pa);

	if (size == 1)
		*(volatile uint8_t *)p = v;
	else if (size == 2)
		*(volatile uint16_t *)p = v;
	else
		*(volatile uint32_t *)p = v;
}

/* ---- fault handling: page-in low I/O, emulate high I/O, skip CP15 ---- */

static unsigned long *reg(mcontext_t *mc, int n)
{
	return &mc->arm_r0 + n; /* r0..r10, fp, ip, sp, lr, pc are contiguous */
}

static void it_advance(mcontext_t *mc)
{
	uint32_t cpsr = mc->arm_cpsr;
	uint32_t it = ((cpsr >> 8) & 0xFC) | ((cpsr >> 25) & 3);

	if (!it)
		return;
	it = (it & 7) == 0 ? 0 : (it & 0xE0) | ((it << 1) & 0x1F);
	cpsr &= ~((0x3Fu << 10) | (3u << 25));
	cpsr |= ((it >> 2) & 0x3F) << 10 | (it & 3) << 25;
	mc->arm_cpsr = cpsr;
}

static unsigned long stray_accesses;

static uint32_t low_rd(uint32_t a, int size)
{
	volatile uint8_t *p = (volatile uint8_t *)(IRAM_ALIAS + a);

	return size == 1 ? *p :
	       size == 2 ? *(volatile uint16_t *)p :
			   *(volatile uint32_t *)p;
}

static void low_wr(uint32_t a, uint32_t v, int size)
{
	volatile uint8_t *p = (volatile uint8_t *)(IRAM_ALIAS + a);

	if (size == 1)
		*p = v;
	else if (size == 2)
		*(volatile uint16_t *)p = v;
	else
		*(volatile uint32_t *)p = v;
}

static uint32_t last_pa, last_size, last_load, last_stock_pc,
	last_stock_lr; /* for fault reports */
static int tracing; /* trace:1: every I/O access is emulated and printed */
static uint32_t io_pages[512];
static unsigned n_io_pages;

/*
 * Real-time profile (MOCORD_RTPROF=1, docs/lte.md "real time"): where mocord's time
 * goes while LTE runs. Per stock thread: run time, longest run; interrupts:
 * service time and how long they waited behind the interrupt lock or a hook;
 * timer lateness; interrupt-off stretches; emulated I/O per stock pc; major
 * page faults; the LTE subframe-indication ring's fill level; and a timeline
 * of the last events, printed on a stock assert or with "!rtprof".
 */
static int rtp;
static uint64_t rtp_base;

static uint64_t rtp_now(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000000u + t.tv_nsec / 1000 - rtp_base;
}

static uint32_t mono_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint32_t)((uint64_t)t.tv_sec * 1000u + t.tv_nsec / 1000000u);
}

#define RTP_EV 4096
enum { EV_RUN = 1, EV_IRQ, EV_INTOFF, EV_TICK, EV_LONG, EV_LONG2 };
static struct {
	uint32_t t, kind, a, b;
} rtp_ev[RTP_EV];
static struct rusage rtp_ru; /* at the start of the running thread's turn */
static uint64_t rtp_cpu0; /* process CPU time then (us) */
static unsigned long rtp_emu0, rtp_printf0, rtp_sigs, rtp_sigs0;

static uint64_t rtp_cpu(void)
{
	struct timespec t;

	clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t);
	return (uint64_t)t.tv_sec * 1000000u + t.tv_nsec / 1000;
}
static uint32_t rtp_nev;

static void rtp_log(uint32_t kind, uint32_t a, uint32_t b)
{
	uint32_t i = rtp_nev++ % RTP_EV;

	rtp_ev[i].t = (uint32_t)rtp_now();
	rtp_ev[i].kind = kind;
	rtp_ev[i].a = a;
	rtp_ev[i].b = b;
}

static void rtp_report(unsigned last_events);

/* MOCORD_FAULTPROF=1: lightweight major-fault diagnostics.  Take a resident
 * page snapshot from mincore() at most every 100 ms at thread-switch points,
 * and when a stock thread turn increments ru_majflt print the pages that
 * became resident (or nonresident) since the last snapshot.  With
 * MLOCK_ONFAULT active, a major fault is normally a first touch of a cold
 * code/CP-data/user page or a swapped-out stock pool page; the candidate
 * addresses identify which mapping it came from without per-fault overhead. */
static int rtp_faultprof;
static const char *tx_name(uint32_t thread);
static uint64_t fp_last_snap;
static int fp_have;
static uint8_t fp_prev[20000], fp_cur[20000];

struct fp_range {
	const char *name;
	uint32_t va;
	size_t len;
};

static size_t fp_ranges(struct fp_range r[5])
{
	r[0] = (struct fp_range){ "code", CODE_VA,
				 code_map_len ? code_map_len :
						DATA_LO - CODE_VA };
	r[1] = (struct fp_range){ "cpdata", DATA_LO, DATA_HI - DATA_LO };
	r[2] = (struct fp_range){ "pool", DATA_HI, 0x83FE0000u - DATA_HI };
	r[3] = (struct fp_range){ "osa", 0x84100000u, 0x00800000u };
	r[4] = (struct fp_range){ "user", 0x88000000u, user_map_len };
	return 5;
}

static const char *fp_label(uint32_t a)
{
	struct fp_range r[5];

	fp_ranges(r);
	for (int i = 0; i < 5; i++)
		if (r[i].len && a >= r[i].va &&
		    (size_t)(a - r[i].va) < r[i].len)
			return r[i].name;
	return "?";
}

static int fp_scan(uint8_t *out)
{
	struct fp_range r[5];
	size_t off = 0;

	fp_ranges(r);
	for (int i = 0; i < 5; i++) {
		size_t n = (r[i].len + PG - 1) / PG;

		if (!n)
			continue;
		if (off + n > 20000)
			return -1;
		if (mincore((void *)(uintptr_t)r[i].va, r[i].len,
			    out + off)) {
			memset(out + off, 0, n);
			off += n;
			continue;
		}
		for (size_t k = 0; k < n; k++)
			out[off + k] &= 1;
		off += n;
	}
	return (int)off;
}

static int fp_addr(int idx, uint32_t *a)
{
	struct fp_range r[5];
	size_t off = 0;

	fp_ranges(r);
	for (int i = 0; i < 5; i++) {
		size_t n = (r[i].len + PG - 1) / PG;

		if ((size_t)idx < off + n) {
			*a = r[i].va + (uint32_t)((size_t)idx - off) * PG;
			return 1;
		}
		off += n;
	}
	return 0;
}

static void fp_snapshot(void)
{
	if (fp_scan(fp_prev) > 0) {
		fp_have = 1;
		fp_last_snap = rtp_now();
	}
}

static void fp_maybe_snapshot(void)
{
	uint64_t now;

	if (!rtp_faultprof)
		return;
	now = rtp_now();
	if (!fp_have || now - fp_last_snap >= 100000)
		fp_snapshot();
}

static void fp_report_major(unsigned long delta, uint32_t thread)
{
	int n = fp_scan(fp_cur), added = 0, gone = 0;
	uint32_t show_add[24], show_gone[8];
	int na = 0, ng = 0;
	uint32_t now_ms;
	const char *name = thread ? tx_name(thread) : "-";
	struct sigbuf b = { .fd = 1 };

	if (n <= 0)
		return;
	now_ms = (uint32_t)(rtp_now() / 1000);
	for (int i = 0; i < n; i++) {
		if (!fp_have || !(fp_prev[i] & 1)) {
			if (fp_cur[i] & 1) {
				added++;
				if (na < 24)
					fp_addr(i, &show_add[na++]);
			}
		} else if (!(fp_cur[i] & 1)) {
			gone++;
			if (ng < 8)
				fp_addr(i, &show_gone[ng++]);
		}
	}
	sb_puts(&b, "faultprof: t=");
	sb_u64(&b, now_ms);
	sb_puts(&b, " ms turn ");
	for (int i = 0; i < 20 && name[i]; i++)
		sb_putc(&b, name[i]);
	sb_puts(&b, " maj +");
	sb_u64(&b, delta);
	sb_puts(&b, ": +res ");
	sb_dec(&b, added);
	sb_puts(&b, " -res ");
	sb_dec(&b, gone);
	sb_puts(&b, " (snap age ");
	sb_u64(&b, fp_have ? (uint32_t)((rtp_now() - fp_last_snap) / 1000) : 0);
	sb_puts(&b, " ms)\n");
	for (int i = 0; i < na; i++) {
		sb_puts(&b, i ? " " : "  +");
		sb_hex(&b, show_add[i], 0, 1);
		sb_putc(&b, ' ');
		sb_puts(&b, fp_label(show_add[i]));
	}
	if (na)
		sb_putc(&b, '\n');
	for (int i = 0; i < ng; i++) {
		sb_puts(&b, i ? " " : "  -");
		sb_hex(&b, show_gone[i], 0, 1);
		sb_putc(&b, ' ');
		sb_puts(&b, fp_label(show_gone[i]));
	}
	if (ng)
		sb_putc(&b, '\n');
	sb_flush(&b);
	memcpy(fp_prev, fp_cur, (size_t)n);
	fp_have = 1;
	fp_last_snap = rtp_now();
}

/* sibling LTE subframe-ring profile omitted */
#define lte_polled (0ul)
#define lte_poll_hits (0ul)
static uint64_t printf_us, usleep_us, rtp_printf_us0, rtp_usleep_us0;
static unsigned long printf_n;

#define EMU_N 512
static struct {
	uint32_t pc, n;
} emu_tab[EMU_N];
static uint64_t emu_us;
static unsigned long emu_n, unaligned_io;

static void emu_count(uint32_t pc)
{
	uint32_t h = ((pc >> 1) * 2654435761u) >> 23;

	for (unsigned k = 0; k < EMU_N; k++, h = (h + 1) % EMU_N)
		if (emu_tab[h].pc == pc || !emu_tab[h].pc) {
			emu_tab[h].pc = pc;
			emu_tab[h].n++;
			return;
		}
}

/*
 * MOCORD_IOTRAP=1 | LO-HI[,LO-HI...] (LTE, docs/lte.md r49+): device pages in these
 * physical ranges are never mapped, so every stock access to them traps and is
 * emulated here. Each real access is timed with CLOCK_MONOTONIC (writes end
 * with a DSB, so a held posted write shows on its own access). An access of
 * 1 ms or more is printed at once with pc/lr and the LTE DSP sleep words; the
 * last 64 accesses are kept in a ring, printed after a slow access, on an
 * idle-wait overrun and on a stock assert. "1" = the LTE/DSP-side ranges.
 */
static struct {
	uint32_t lo, hi;
} iot_rng[8];
static int iot_n;
static struct iot_ent {
	uint32_t t, pa, v, pc, lr, us;
	uint8_t load, size;
} iot_ring[64];
static unsigned iot_pos, iot_slow, iot_dumps;
static unsigned long iot_count;
static uint32_t iot_max_us, iot_max_pa, iot_max_pc;

static int iot_match(uint32_t pa)
{
	for (int k = 0; k < iot_n; k++)
		if (pa >= iot_rng[k].lo && pa < iot_rng[k].hi)
			return 1;
	return 0;
}

static void iot_parse(const char *e)
{
	if (!strcmp(e, "1"))
		e = "0x33000000-0x34000000,0x60800000-0x60900000,0x70000000-0x72000000";
	while (*e && iot_n < 8) {
		char *end;

		iot_rng[iot_n].lo = strtoul(e, &end, 16);
		if (*end != '-')
			break;
		iot_rng[iot_n].hi = strtoul(end + 1, &end, 16);
		printf("  iotrap: %#x..%#x emulated and timed\n",
		       iot_rng[iot_n].lo, iot_rng[iot_n].hi);
		iot_n++;
		e = *end == ',' ? end + 1 : end;
		if (*end != ',')
			break;
	}
}

/*
 * MOCORD_FAKE=1 | LO-HI[,LO-HI...]: device ranges owned by the Linux USB
 * gadget. Stock's modem init re-initialises the MUSB controller, PHY and
 * AP-AHB OTG gates, which kills the only console link. Accesses in these
 * ranges read as 0 and writes are dropped; the stock init functions that
 * write the shared AON/AP-AHB registers are hooked to no-ops in setup().
 * "1" = the MUSB and USB PHY G8 blocks. "0" disables both hooks and ranges.
 */
static struct {
	uint32_t lo, hi;
} fake_rng[16];
static int fake_n;
static unsigned long fake_count;

static int fake_match(uint32_t pa)
{
	for (int k = 0; k < fake_n; k++)
		if (pa >= fake_rng[k].lo && pa < fake_rng[k].hi)
			return 1;
	return 0;
}

/* A page containing any faked sub-range must never be mapped: once mapped,
 * direct accesses to the faked addresses would reach the real device. */
static int fake_page_overlap(uint32_t page)
{
	for (int k = 0; k < fake_n; k++)
		if (page < fake_rng[k].hi && page + PG > fake_rng[k].lo)
			return 1;
	return 0;
}

static void fake_parse(const char *e)
{
	if (!strcmp(e, "1"))
		e = "0x20200000-0x20202000,0x40430000-0x40433000";
	while (*e && fake_n < 16) {
		char *end;

		fake_rng[fake_n].lo = strtoul(e, &end, 16);
		if (*end != '-')
			break;
		fake_rng[fake_n].hi = strtoul(end + 1, &end, 16);
		printf("  fake: %#x..%#x reads 0, writes dropped\n",
		       fake_rng[fake_n].lo, fake_rng[fake_n].hi);
		fake_n++;
		e = *end == ',' ? end + 1 : end;
		if (*end != ',')
			break;
	}
}

/*
 * MOCORD_GUARD=PA:MASK[,PA:MASK...]: shared device registers where some
 * bits belong to a Linux driver. A stock write is merged with the live
 * register value (the masked bits keep what is there), so stock's
 * read-modify-write clock/reset sequences cannot gate, reset or re-clock a
 * peripheral Linux is using. The page is always emulated so the merge sees
 * the live bits.
 *
 * MOCORD_NOWRITE=LO-HI[,LO-HI...]: windows owned by a Linux driver. Stock
 * still reads the live registers, but its writes are dropped. (run-41: the
 * stock SDIO bring-up reset and re-clocked the SDHCI controller Linux runs
 * the root filesystem from.)
 */
static struct {
	uint32_t pa, mask;
} guard_rng[8];
static int guard_n;
static unsigned long guard_hits;
static struct {
	uint32_t lo, hi;
} nowr_rng[8];
static int nowr_n;
static unsigned long nowr_hits;

/* MOCORD_GPTADBG=1: log the stock GPTA/Comanche busy-check inputs without
 * changing them (run-65 asserted at drv_rf_ic_comanche.c:633 because GPTA was
 * reported busy) and the accesses to the GPTA window 0xE0010000..0xE0019000. */
static int gpta_dbg;
static int gpta_io_dbg;
static unsigned long gpta_status_n, gpta_rd_n, gpta_wr_n;
static unsigned long gpta_status_seen, gpta_status_unrel, gpta_status_dropped;
static unsigned long gpta_rd_seen, gpta_rd_dropped;
static unsigned long gpta_wr_seen, gpta_wr_init, gpta_wr_cfg, gpta_wr_dropped;
static unsigned long wcdma_rd_seen, wcdma_rd_n, wcdma_rd_dropped;
static unsigned long wcdma_wr_seen, wcdma_wr_n, wcdma_wr_dropped;
/* Run-120 diagnostic: WCDMA search command/result window 0xE0590000..0xE05EFFFF. */
static unsigned long e059_rd_seen, e059_rd_n, e059_rd_dropped;
static unsigned long e059_wr_seen, e059_wr_n, e059_wr_dropped;

static void guard_parse(const char *e)
{
	while (*e && guard_n < 8) {
		char *end;
		uint32_t pa = strtoul(e, &end, 16);

		if (*end != ':')
			die("MOCORD_GUARD: expected PA:MASK near '%s'", e);
		guard_rng[guard_n].pa = pa;
		guard_rng[guard_n].mask = strtoul(end + 1, &end, 16);
		printf("  guard: %#x mask %#x keeps live bits\n",
		       guard_rng[guard_n].pa, guard_rng[guard_n].mask);
		guard_n++;
		e = *end == ',' ? end + 1 : end;
		if (*end != ',')
			break;
	}
}

static void nowr_parse(const char *e)
{
	while (*e && nowr_n < 8) {
		char *end;
		uint32_t lo = strtoul(e, &end, 16);

		if (*end != '-')
			die("MOCORD_NOWRITE: expected LO-HI near '%s'", e);
		nowr_rng[nowr_n].lo = lo;
		nowr_rng[nowr_n].hi = strtoul(end + 1, &end, 16);
		printf("  nowrite: %#x..%#x reads live, writes dropped\n",
		       nowr_rng[nowr_n].lo, nowr_rng[nowr_n].hi);
		nowr_n++;
		e = *end == ',' ? end + 1 : end;
		if (*end != ',')
			break;
	}
}

static int nowr_match(uint32_t pa)
{
	for (int k = 0; k < nowr_n; k++)
		if (pa >= nowr_rng[k].lo && pa < nowr_rng[k].hi)
			return 1;
	return 0;
}

/* A page holding any guarded/read-only word must never be /dev/mem-mapped:
 * direct accesses would bypass the guard. */
static int page_forced(uint32_t page)
{
	if (fake_n && fake_page_overlap(page))
		return 1;
	for (int k = 0; k < guard_n; k++)
		if (guard_rng[k].pa >= page && guard_rng[k].pa < page + PG)
			return 1;
	for (int k = 0; k < nowr_n; k++)
		if (page < nowr_rng[k].hi && page + PG > nowr_rng[k].lo)
			return 1;
	return 0;
}

static void iot_dump(const char *why)
{
	struct sigbuf b = { .fd = 1 };
	unsigned n;

	if (!iot_n || iot_dumps++ >= 12)
		return;
	n = iot_count < 64 ? (unsigned)iot_count : 64;
	sb_puts(&b, "  iotrap ring (");
	sb_puts(&b, why);
	sb_puts(&b, "): last ");
	sb_u64(&b, n);
	sb_puts(&b, " of ");
	sb_u64(&b, iot_count);
	sb_puts(&b, " accesses, t in us since start\n");
	for (unsigned i = 0; i < n; i++) {
		const struct iot_ent *e = &iot_ring[(iot_pos - n + i) % 64];

		sb_puts(&b, "    t=");
		sb_u64(&b, e->t);
		sb_putc(&b, ' ');
		sb_putc(&b, e->load ? 'R' : 'W');
		sb_u64(&b, (uint64_t)e->size * 8);
		sb_putc(&b, ' ');
		sb_hex(&b, e->pa, 0, 1);
		sb_puts(&b, e->load ? " -> " : " = ");
		sb_hex(&b, e->v, 0, 1);
		sb_puts(&b, " took ");
		sb_u64(&b, e->us);
		sb_puts(&b, " us pc ");
		sb_hex(&b, e->pc, 0, 1);
		sb_puts(&b, " lr ");
		sb_hex(&b, e->lr, 0, 1);
		sb_putc(&b, '\n');
	}
	sb_flush(&b);
}

static uint32_t iot_access(int load, uint32_t a, uint32_t v, int size,
			   uint32_t pc, uint32_t lr);

/* SIM bring-up trace (MOCORD_SIMDBG): print the clock/gate and SIM controller
 * accesses that decide whether the card gets a clock. In normal runs these
 * pages are mapped to /dev/mem and not traced; the launcher adds them to
 * MOCORD_IOTRAP so every access comes through access_reg(). */
static int simdbg_on;
static unsigned simdbg_rd_n, simdbg_wr_n;

static int simdbg_clk(uint32_t a)
{
	return (a >= 0x71300000u && a < 0x71303000u) ||
	       (a >= 0x21500000u && a < 0x21501000u);
}

static int simdbg_ctl(uint32_t a)
{
	return (a >= 0x70F00000u && a < 0x70F01000u) ||
	       (a >= 0x71000000u && a < 0x71001000u);
}

static void simdbg_event(int load, uint32_t a, uint32_t v, int size,
			 uint32_t pc, const char *tag)
{
	struct sigbuf b = { .fd = 1 };

	sb_puts(&b, "  simdbg ");
	sb_puts(&b, tag);
	sb_putc(&b, ' ');
	sb_putc(&b, load ? 'R' : 'W');
	sb_u64(&b, (uint64_t)size * 8);
	sb_putc(&b, ' ');
	sb_hex(&b, a, 0, 1);
	sb_puts(&b, load ? " -> " : " = ");
	sb_hex(&b, v, 0, 1);
	sb_puts(&b, " (pc ");
	sb_hex(&b, pc & ~1ul, 0, 1);
	sb_puts(&b, ")\n");
	sb_flush(&b);
}

/* MOCORD_SIMTRACE: low-stack runtime trace of the SIM card driver state
 * machine.  The traced functions run on stock task stacks (often 0x650 bytes),
 * so the formatter uses a static buffer instead of printf/sigbuf locals. */
static int simtr_on;
static char simtr_buf[256];
static unsigned simtr_off;
static unsigned simtr_n_ccd2, simtr_n_aafc, simtr_n_aa72,
	simtr_n_df7e, simtr_n_dir;

static void simtr_ch(char c)
{
	if (simtr_off < sizeof(simtr_buf))
		simtr_buf[simtr_off++] = c;
}

static void simtr_str(const char *s)
{
	while (*s)
		simtr_ch(*s++);
}

static void simtr_hex(uint32_t v)
{
	static const char xd[] = "0123456789abcdef";
	char t[8];
	int i = 0;

	if (!v) {
		simtr_ch('0');
		return;
	}
	while (v) {
		t[i++] = xd[v & 15];
		v >>= 4;
	}
	while (i > 0)
		simtr_ch(t[--i]);
}

static const char *tx_name(uint32_t thread);

static void simtr_tx(void)
{
	uint32_t t = *(volatile uint32_t *)0x81731F74u;
	const char *n = tx_name(t);
	int k;

	simtr_str(" tx=");
	simtr_hex(t);
	simtr_ch('(');
	for (k = 0; n && n[k] && k < 12; k++)
		simtr_ch(n[k] == ' ' ? '_' : n[k]);
	simtr_ch(')');
}

static void simtr_line(const char *tag, uint32_t a, uint32_t b,
		       uint32_t lr, uint32_t extra)
{
	if (!simtr_on)
		return;
	simtr_off = 0;
	simtr_str("simtr ");
	simtr_str(tag);
	simtr_str(" a=");
	simtr_hex(a);
	simtr_str(" b=");
	simtr_hex(b);
	simtr_str(" lr=");
	simtr_hex(lr & ~1u);
	simtr_str(" x=");
	simtr_hex(extra);
	simtr_tx();
	simtr_ch('\n');
	write(1, simtr_buf, simtr_off);
}

static __attribute__((always_inline)) inline uint32_t simtr_lr(void)
{
	uint32_t lr;

	__asm__ volatile("mov %0, lr" : "=r"(lr) :: "memory");
	return lr;
}

static void gpta_io_log(int load, uint32_t a, uint32_t v, int size,
			uint32_t pc, uint32_t lr)
{
	int status = a == 0xE0010008u;
	int first = a >= 0xE0010000u && a < 0xE0010200u;
	struct sigbuf b = { .fd = 1 };

	if (!gpta_dbg || !gpta_io_dbg)
		return;
	if (status) {
		gpta_status_seen++;
		/* The WCDMA wrapper polls GPTA status through 0x80c49f.. on
		 * every pass (lr 0x80d4ef13); keep those out of the cap so
		 * Comanche/GPTA apply-time status reads are always captured. */
		if (lr == 0x80D4EF13u ||
		    (pc >= 0x80C49F94u && pc <= 0x80C49FFEu)) {
			gpta_status_unrel++;
			return;
		}
		if (gpta_status_n >= 4096) {
			gpta_status_dropped++;
			return;
		}
		gpta_status_n++;
	} else if (!load) {
		gpta_wr_seen++;
		/* GPTA init clears two config arrays (0xE0014000..40fc and
		 * 0xE0018000..853c, 400 writes) from PCs 0x80d4ec*.  Do not
		 * let that one-time loop consume the useful write log. */
		if (v == 0 && lr == 0x810C97C7u &&
		    (pc == 0x80D4ECE2u || pc == 0x80D4ECE6u ||
		     pc == 0x80D4ECF4u || pc == 0x80D4ECF6u) &&
		    ((a >= 0xE0014000u && a <= 0xE00140FCu) ||
		     (a >= 0xE0018000u && a <= 0xE00187FCu))) {
			gpta_wr_init++;
			return;
		}
		/* Run-94: 763 FUN_80d4ef0a sequences (lr 80d4ef13) and 2
		 * FUN_80d4ef42 sequences (lr 80d4ef4b) during WCDMA CP init
		 * write 0xE0014078/7c/8140/8144 and 0xE0010004=0x8000. That
		 * is 3815+10 lines; keep the first 8 sequences visible and
		 * count the rest so Comanche apply-time writes survive. */
		if ((lr == 0x80D4EF13u &&
		     (pc == 0x80D4EF1Cu || pc == 0x80D4EF22u ||
		      pc == 0x80D4EF2Cu || pc == 0x80D4EF30u ||
		      pc == 0x80D4EF3Eu)) ||
		    (lr == 0x80D4EF4Bu &&
		     (pc == 0x80D4EF54u || pc == 0x80D4EF5Au ||
		      pc == 0x80D4EF64u || pc == 0x80D4EF68u ||
		      pc == 0x80D4F108u))) {
			if (gpta_wr_cfg++ >= 40)
				return;
		}
		if (gpta_wr_n >= 4096) {
			gpta_wr_dropped++;
			return;
		}
		gpta_wr_n++;
	} else if (first) {
		gpta_rd_seen++;
		if (gpta_rd_n >= 4096) {
			gpta_rd_dropped++;
			return;
		}
		gpta_rd_n++;
	} else {
		return;
	}
	sb_puts(&b, "  gpta-io: ");
	sb_putc(&b, load ? 'R' : 'W');
	sb_u64(&b, (uint64_t)size * 8);
	sb_putc(&b, ' ');
	sb_hex(&b, a, 0, 1);
	sb_puts(&b, load ? " -> " : " = ");
	sb_hex(&b, v, 0, 1);
	sb_puts(&b, " pc ");
	sb_hex(&b, pc & ~1u, 0, 1);
	sb_puts(&b, " lr ");
	sb_hex(&b, lr, 0, 1);
	if (status)
		sb_puts(&b, " [GPTA+8]");
	sb_putc(&b, '\n');
	sb_flush(&b);
}

static void wcdma_io_log(int load, uint32_t a, uint32_t v, int size,
			 uint32_t pc, uint32_t lr)
{
	unsigned long *seen = load ? &wcdma_rd_seen : &wcdma_wr_seen;
	unsigned long *n = load ? &wcdma_rd_n : &wcdma_wr_n;
	unsigned long *drop = load ? &wcdma_rd_dropped : &wcdma_wr_dropped;
	struct sigbuf b = { .fd = 1 };

	if (!gpta_dbg || !gpta_io_dbg)
		return;
	(*seen)++;
	if (*n >= 2048) {
		(*drop)++;
		return;
	}
	(*n)++;
	sb_puts(&b, "  wcdma-io: ");
	sb_putc(&b, load ? 'R' : 'W');
	sb_u64(&b, (uint64_t)size * 8);
	sb_putc(&b, ' ');
	sb_hex(&b, a, 0, 1);
	sb_puts(&b, load ? " -> " : " = ");
	sb_hex(&b, v, 0, 1);
	sb_puts(&b, " pc ");
	sb_hex(&b, pc & ~1u, 0, 1);
	sb_puts(&b, " lr ");
	sb_hex(&b, lr, 0, 1);
	sb_putc(&b, '\n');
	sb_flush(&b);
}

static void e059_io_log(int load, uint32_t a, uint32_t v, int size,
			uint32_t pc, uint32_t lr)
{
	unsigned long *seen = load ? &e059_rd_seen : &e059_wr_seen;
	unsigned long *n = load ? &e059_rd_n : &e059_wr_n;
	unsigned long *drop = load ? &e059_rd_dropped : &e059_wr_dropped;
	struct sigbuf b = { .fd = 1 };

	if (!gpta_dbg || !gpta_io_dbg)
		return;
	(*seen)++;
	if (*n >= 8192) {
		(*drop)++;
		return;
	}
	(*n)++;
	sb_puts(&b, "  e059-io t=");
	sb_u64(&b, rtp ? rtp_now() / 1000 : 0);
	sb_putc(&b, ' ');
	sb_putc(&b, load ? 'R' : 'W');
	sb_u64(&b, (uint64_t)size * 8);
	sb_putc(&b, ' ');
	sb_hex(&b, a, 0, 1);
	sb_puts(&b, load ? " -> " : " = ");
	sb_hex(&b, v, 0, 1);
	sb_puts(&b, " pc ");
	sb_hex(&b, pc & ~1u, 0, 1);
	sb_puts(&b, " lr ");
	sb_hex(&b, lr, 0, 1);
	sb_putc(&b, '\n');
	sb_flush(&b);
}

static void gpta_dbg_report(void)
{
	if (!gpta_dbg)
		return;
	printf("  gpta-io totals: status seen %lu logged %lu unrelated %lu dropped %lu\n",
	       gpta_status_seen, gpta_status_n, gpta_status_unrel,
	       gpta_status_dropped);
	printf("  gpta-io totals: rd seen %lu logged %lu dropped %lu; wr seen %lu logged %lu init-clear %lu cfg-noise %lu dropped %lu\n",
	       gpta_rd_seen, gpta_rd_n, gpta_rd_dropped, gpta_wr_seen,
	       gpta_wr_n, gpta_wr_init, gpta_wr_cfg, gpta_wr_dropped);
	printf("  wcdma-io totals: rd seen %lu logged %lu dropped %lu; wr seen %lu logged %lu dropped %lu\n",
	       wcdma_rd_seen, wcdma_rd_n, wcdma_rd_dropped, wcdma_wr_seen,
	       wcdma_wr_n, wcdma_wr_dropped);
	printf("  e059-io totals: rd seen %lu logged %lu dropped %lu; wr seen %lu logged %lu dropped %lu\n",
	       e059_rd_seen, e059_rd_n, e059_rd_dropped, e059_wr_seen,
	       e059_wr_n, e059_wr_dropped);
}

static int adi_pmic_range(uint32_t addr);
static int adi_pmic_rw(uint32_t addr);
static uint32_t adi_pmic_read(uint32_t addr);
static uint32_t adi_pmic_write(uint32_t addr, uint32_t val);
static void pmic_log_access(uint32_t addr, int wr, uint32_t val,
			    int passed, int ok);

static void access_reg(mcontext_t *mc, int load, int size, int sign, int rt,
		       uint32_t a)
{
	last_pa = a;
	last_size = size;
	last_load = load;
	last_stock_pc = mc->arm_pc;
	last_stock_lr = mc->arm_lr;
	if (a >= 0x20000u && (a & (size - 1))) {
		/* an unaligned access to device memory faults on the real chip
		 * too: it is a garbage pointer (stock's NVM Idle task once read
		 * 0xE0010002 that way and mocord died of SIGBUS, docs/lte.md). Reads
		 * give 0, writes are dropped. */
		if (unaligned_io++ < 8) {
			struct sigbuf b = { .fd = 1 };

			sb_puts(&b, "  unaligned I/O ");
			sb_puts(&b, load ? "read" : "write");
			sb_puts(&b, " at ");
			sb_hex(&b, a, 0, 1);
			sb_puts(&b, " (pc ");
			sb_hex(&b, mc->arm_pc & ~1ul, 0, 1);
			sb_puts(&b, "): ");
			sb_puts(&b, load ? "0\n" : "dropped\n");
			sb_flush(&b);
		}
		if (load)
			*reg(mc, rt) = 0;
		return;
	}
	if (rtp)
		emu_count((uint32_t)mc->arm_pc & ~1u);
	if (a < 0x2000) {
		if (load)
			*reg(mc, rt) = low_rd(a, size);
		else
			low_wr(a, *reg(mc, rt), size);
		return;
	}
	if (a >= 0x20000 && a < 0x20000000u) {
		/* nothing is there, in stock either. Stock reads such addresses
		 * through null pointers before its logger is set up (0x81519c3c:
		 * trace level of a null context) and gets away with it: reads
		 * give 0, writes are dropped, both counted. */
		stray_accesses++;
		if (stray_accesses <= 8) {
			struct sigbuf b = { .fd = 1 };

			sb_puts(&b, "  stray ");
			sb_puts(&b, load ? "read" : "write");
			sb_puts(&b, " at ");
			sb_hex(&b, a, 0, 1);
			sb_puts(&b, " (pc ");
			sb_hex(&b, mc->arm_pc & ~1ul, 0, 1);
			sb_puts(&b, "): ");
			sb_puts(&b, load ? "0\n" : "dropped\n");
			sb_flush(&b);
		}
		if (load)
			*reg(mc, rt) = 0;
		return;
	}
	if (fake_n && fake_match(a)) {
		if (adi_pmic_range(a)) {
			/* Direct PMIC access (not through stock's ANA helper):
			 * apply the same whitelist as h_adi_read/write. */
			if (load) {
				uint32_t v = 0;

				if (adi_pmic_rw(a) && size == 4)
					v = adi_pmic_read(a);
				else
					pmic_log_access(a, 0, 0, 0, 0);
				*reg(mc, rt) = v;
			} else {
				uint32_t v = *reg(mc, rt);

				if (adi_pmic_rw(a) && size == 4)
					adi_pmic_write(a, v);
				else
					pmic_log_access(a, 1, v, 0, 0);
			}
			return;
		}
		/* a device the Linux USB gadget owns (MOCORD_FAKE): reads give
		 * 0, writes are dropped, so stock's modem init cannot reset the
		 * controller out from under the console link */
		if (fake_count++ < 8) {
			struct sigbuf b = { .fd = 1 };

			sb_puts(&b, "  fake ");
			sb_puts(&b, load ? "read" : "write");
			sb_puts(&b, " at ");
			sb_hex(&b, a, 0, 1);
			sb_puts(&b, " (pc ");
			sb_hex(&b, mc->arm_pc & ~1ul, 0, 1);
			sb_puts(&b, "): ");
			sb_puts(&b, load ? "0\n" : "dropped\n");
			sb_flush(&b);
		}
		if (load)
			*reg(mc, rt) = 0;
		return;
	}
	if (simdbg_on && simdbg_ctl(a)) {
		/* SIM0/SIM1 controller: only touch the block while its clock gate
		 * is on (the bus faults otherwise). */
		uint32_t gate = prd(0x71300000u, 4);
		int on = a < 0x71000000u ? (gate & 1u) != 0 :
					   (gate & 0x800000u) != 0;

		if (load) {
			uint32_t v = on ? prd(a, size) : 0;

			if (simdbg_rd_n++ < 256)
				simdbg_event(1, a, v, size, mc->arm_pc,
					     on ? "simctl" : "simctl-gated");
			if (sign && size == 1)
				v = (int8_t)v;
			if (sign && size == 2)
				v = (int16_t)v;
			*reg(mc, rt) = v;
		} else {
			uint32_t v = *reg(mc, rt);

			if (size < 4)
				v &= (1u << (size * 8)) - 1;
			if (simdbg_wr_n++ < 512)
				simdbg_event(0, a, v, size, mc->arm_pc,
					     on ? "simctl" : "simctl-gated");
			if (on)
				pwr(a, v, size);
		}
		return;
	}
	if (load) {
		uint32_t v = iot_n && iot_match(a) ?
				     iot_access(1, a, 0, size, mc->arm_pc,
						mc->arm_lr) :
				     prd(a, size);

		if (simdbg_on && simdbg_clk(a) && simdbg_rd_n++ < 256)
			simdbg_event(1, a, v, size, mc->arm_pc, "clk");

		if (gpta_dbg && a >= 0xE0010000u && a < 0xE0019000u)
			gpta_io_log(1, a, v, size, mc->arm_pc, mc->arm_lr);
		if (gpta_dbg && a >= 0xE00F2000u && a < 0xE00F2100u)
			wcdma_io_log(1, a, v, size, mc->arm_pc, mc->arm_lr);
		if (gpta_dbg && a >= 0xE0580000u && a < 0xE05F0000u)
			e059_io_log(1, a, v, size, mc->arm_pc, mc->arm_lr);
		if (tracing) {
			struct sigbuf b = { .fd = 1 };

			sb_puts(&b, "  ");
			sb_hex(&b, mc->arm_pc & ~1ul, 8, 0);
			sb_puts(&b, " R");
			sb_u64(&b, (uint64_t)size * 8);
			sb_putc(&b, ' ');
			sb_hex(&b, a, 0, 1);
			sb_puts(&b, " -> ");
			sb_hex(&b, v, 0, 1);
			sb_putc(&b, '\n');
			sb_flush(&b);
		}
		if (sign && size == 1)
			v = (int8_t)v;
		if (sign && size == 2)
			v = (int16_t)v;
		*reg(mc, rt) = v;
	} else {
		uint32_t v = *reg(mc, rt);

		if (size < 4)
			v &= (1u << (size * 8)) - 1;
		if (nowr_n && nowr_match(a)) {
			if (nowr_hits++ < 64) {
				struct sigbuf b = { .fd = 1 };

				sb_puts(&b, "  nowrite dropped write ");
				sb_hex(&b, a, 0, 1);
				sb_puts(&b, " = ");
				sb_hex(&b, v, 0, 1);
				sb_puts(&b, " (pc ");
				sb_hex(&b, mc->arm_pc & ~1ul, 0, 1);
				sb_puts(&b, ")\n");
				sb_flush(&b);
			}
			return;
		}
		for (int k = 0; k < guard_n; k++) {
			uint32_t cur, mask = guard_rng[k].mask;

			if (a != guard_rng[k].pa)
				continue;
			if (size < 4)
				mask &= (1u << (size * 8)) - 1;
			cur = prd(a, size);
			v = (v & ~mask) | (cur & mask);
			if (guard_hits++ < 32) {
				struct sigbuf b = { .fd = 1 };

				sb_puts(&b, "  guard write ");
				sb_hex(&b, a, 0, 1);
				sb_puts(&b, " keeps ");
				sb_hex(&b, cur & mask, 0, 1);
				sb_puts(&b, "/");
				sb_hex(&b, mask, 0, 1);
				sb_puts(&b, " (pc ");
				sb_hex(&b, mc->arm_pc & ~1ul, 0, 1);
				sb_puts(&b, ")\n");
				sb_flush(&b);
			}
			break;
		}
		if (gpta_dbg && a >= 0xE0010000u && a < 0xE0019000u)
			gpta_io_log(0, a, v, size, mc->arm_pc, mc->arm_lr);
		if (gpta_dbg && a >= 0xE00F2000u && a < 0xE00F2100u)
			wcdma_io_log(0, a, v, size, mc->arm_pc, mc->arm_lr);
		if (gpta_dbg && a >= 0xE0580000u && a < 0xE05F0000u)
			e059_io_log(0, a, v, size, mc->arm_pc, mc->arm_lr);
		if (tracing) {
			struct sigbuf b = { .fd = 1 };

			sb_puts(&b, "  ");
			sb_hex(&b, mc->arm_pc & ~1ul, 8, 0);
			sb_puts(&b, " W");
			sb_u64(&b, (uint64_t)size * 8);
			sb_putc(&b, ' ');
			sb_hex(&b, a, 0, 1);
			sb_puts(&b, " = ");
			sb_hex(&b, v, 0, 1);
			sb_putc(&b, '\n');
			sb_flush(&b);
		}
		if (simdbg_on && simdbg_clk(a) && simdbg_wr_n++ < 512)
			simdbg_event(0, a, v, size, mc->arm_pc, "clk");
		if (iot_n && iot_match(a))
			iot_access(0, a, v, size, mc->arm_pc, mc->arm_lr);
		else
			pwr(a, v, size);
	}
}

static int multi(mcontext_t *mc, int load, int rn, uint32_t list, int db,
		 int wb)
{
	int n = __builtin_popcount(list);
	uint32_t a = *reg(mc, rn) - (db ? 4 * n : 0);

	for (int r = 0; r < 16; r++)
		if (list & (1u << r)) {
			access_reg(mc, load, 4, 0, r, a);
			a += 4;
		}
	if (wb)
		*reg(mc, rn) += db ? -4 * n : 4 * n;
	return 0;
}

/* ARM-state load/store (stock has ARM-mode code too, e.g. 0x81949664). */
static int emulate_arm(mcontext_t *mc, uint32_t fa)
{
	uint32_t in = *(uint32_t *)mc->arm_pc;
	int rn = (in >> 16) & 15, rt = (in >> 12) & 15, load = (in >> 20) & 1;
	int p = (in >> 24) & 1, u = (in >> 23) & 1, w = (in >> 21) & 1;

	if ((in & 0x0E000000) == 0x08000000) { /* LDM/STM */
		uint32_t list = in & 0xFFFF, base = *reg(mc, rn);
		int n = __builtin_popcount(list);
		uint32_t a = u ? base + (p ? 4 : 0) :
				 base - 4 * n + (p ? 0 : 4);

		for (int r = 0; r < 16; r++)
			if (list & (1u << r)) {
				access_reg(mc, load, 4, 0, r, a);
				a += 4;
			}
		if (w && !(load && (list & (1u << rn))))
			*reg(mc, rn) = u ? base + 4 * n : base - 4 * n;
	} else if ((in & 0x0C000000) == 0x04000000) { /* LDR/STR(B) */
		if ((w || !p) && (in & 0x02000000))
			return -1; /* register offset + writeback */
		access_reg(mc, load, (in >> 22) & 1 ? 1 : 4, 0, rt, fa);
		if (w || !p)
			*reg(mc, rn) += u ? (in & 0xFFF) : -(in & 0xFFF);
	} else if ((in & 0x0E000090) == 0x00000090 &&
		   (in & 0x60)) { /* halfword, dual */
		int sh = (in >> 5) & 3;
		uint32_t imm =
			(in & 0x00400000) ? ((in >> 4) & 0xF0) | (in & 0xF) : 0;

		if ((w || !p) && !(in & 0x00400000))
			return -1;
		if (!load && sh >= 2) { /* LDRD (sh 2) / STRD (sh 3) */
			uint32_t a = fa;

			access_reg(mc, sh == 2, 4, 0, rt, a);
			access_reg(mc, sh == 2, 4, 0, rt + 1, a + 4);
		} else {
			access_reg(mc, load,
				   sh == 1 ? 2 :
				   sh == 2 ? 1 :
					     2,
				   load && sh >= 2, rt, fa);
		}
		if (w || !p)
			*reg(mc, rn) += u ? imm : -imm;
	} else {
		return -1;
	}
	mc->arm_pc += 4;
	emulated++;
	return 0;
}

/* Emulate the Thumb load/store at pc against fault address @fa. 0 = done. */
static int emulate_ls(mcontext_t *mc, uint32_t fa)
{
	uint16_t h1 = *(uint16_t *)mc->arm_pc,
		 h2 = *(uint16_t *)(mc->arm_pc + 2);
	int len = 2;

	if (!(mc->arm_cpsr & 0x20))
		return emulate_arm(mc, fa);
	if ((h1 & 0xF000) == 0x5000) { /* reg offset */
		static const int sz[8] = { 4, 2, 1, 1, 4, 2, 1, 2 };
		static const int ld[8] = { 0, 0, 0, 1, 1, 1, 1, 1 };
		int op = (h1 >> 9) & 7;

		access_reg(mc, ld[op], sz[op], op == 3 || op == 7, h1 & 7, fa);
	} else if ((h1 & 0xE000) == 0x6000) { /* word / byte imm5 */
		access_reg(mc, h1 & 0x800, h1 & 0x1000 ? 1 : 4, 0, h1 & 7, fa);
	} else if ((h1 & 0xF000) == 0x8000) { /* half imm5 */
		access_reg(mc, h1 & 0x800, 2, 0, h1 & 7, fa);
	} else if ((h1 & 0xF000) == 0xC000) { /* LDM/STM */
		int rn = (h1 >> 8) & 7, load = h1 & 0x800;

		multi(mc, load, rn, h1 & 0xFF, 0, !(load && (h1 & (1u << rn))));
	} else if ((h1 & 0xFE00) == 0xF800) { /* 32-bit single */
		int size = 1 << ((h1 >> 5) & 3), load = h1 & 0x10,
		    sign = h1 & 0x100;
		int rn = h1 & 15, rt = h2 >> 12;

		len = 4;
		if (size > 4)
			return -1;
		access_reg(mc, load, size, sign, rt, fa);
		if (!(h1 & 0x80) && (h2 & 0x800) &&
		    ((h2 & 0x100) || !(h2 & 0x400))) {
			int32_t imm = h2 & 0xFF; /* imm8 with writeback */

			*reg(mc, rn) += (h2 & 0x200) ? imm : -imm;
		}
	} else if ((h1 & 0xFE40) == 0xE840) { /* LDRD/STRD */
		int load = h1 & 0x10, rn = h1 & 15;
		int32_t imm = (h2 & 0xFF) * 4;
		uint32_t a = *reg(mc, rn),
			 ad = (h1 & 0x100) ? a + ((h1 & 0x80) ? imm : -imm) : a;

		len = 4;
		access_reg(mc, load, 4, 0, h2 >> 12, ad);
		access_reg(mc, load, 4, 0, (h2 >> 8) & 15, ad + 4);
		if (h1 & 0x20)
			*reg(mc, rn) = a + ((h1 & 0x80) ? imm : -imm);
	} else if ((h1 & 0xFE40) == 0xE800 &&
		   ((h1 >> 7) & 3) % 3) { /* LDM/STM.W */
		len = 4;
		multi(mc, h1 & 0x10, h1 & 15, h2, ((h1 >> 7) & 3) == 2,
		      h1 & 0x20);
	} else {
		return -1;
	}
	mc->arm_pc += len;
	it_advance(mc);
	emulated++;
	return 0;
}

static const char *tx_name(uint32_t thread);

static uint32_t iot_access(int load, uint32_t a, uint32_t v, int size,
			   uint32_t pc, uint32_t lr)
{
	struct timespec t0, t1;
	struct iot_ent *e;
	uint32_t us;

	clock_gettime(CLOCK_MONOTONIC, &t0);
	if (load) {
		v = prd(a, size);
	} else {
		pwr(a, v, size);
		__asm__ volatile("dsb" ::: "memory");
	}
	clock_gettime(CLOCK_MONOTONIC, &t1);
	us = (uint32_t)((t1.tv_sec - t0.tv_sec) * 1000000 +
			(t1.tv_nsec - t0.tv_nsec) / 1000);
	e = &iot_ring[iot_pos++ % 64];
	iot_count++;
	e->t = rtp ? (uint32_t)rtp_now() :
		     (uint32_t)(t0.tv_sec * 1000000 + t0.tv_nsec / 1000);
	e->pa = a;
	e->v = v;
	e->pc = pc & ~1u;
	e->lr = lr;
	e->us = us;
	e->load = load;
	e->size = size;
	if (us > iot_max_us) {
		iot_max_us = us;
		iot_max_pa = a;
		iot_max_pc = pc & ~1u;
	}
	if (us >= 1000) {
		struct sigbuf b = { .fd = 1 };

		iot_slow++;
		sb_puts(&b, "  iotrap SLOW: ");
		sb_putc(&b, load ? 'R' : 'W');
		sb_u64(&b, (uint64_t)size * 8);
		sb_putc(&b, ' ');
		sb_hex(&b, a, 0, 1);
		sb_puts(&b, load ? " -> " : " = ");
		sb_hex(&b, v, 0, 1);
		sb_puts(&b, " took ");
		sb_u64(&b, us);
		sb_puts(&b, " us, pc ");
		sb_hex(&b, pc & ~1u, 0, 1);
		sb_puts(&b, " lr ");
		sb_hex(&b, lr, 0, 1);
		sb_puts(&b, ", thread \"");
		sb_puts(&b, tx_name(*(volatile uint32_t *)0x81731F74u));
		sb_puts(&b, "\", DSP words [0x80467C40] ");
		sb_hex(&b, *(volatile uint32_t *)0x80467C40u, 0, 1);
		sb_puts(&b, " [0x80467E14] ");
		sb_hex(&b, *(volatile uint32_t *)0x80467E14u, 0, 1);
		sb_putc(&b, '\n');
		sb_flush(&b);
		if (rtp)
			rtp_log(15, a, us);
		iot_dump("slow access");
	}
	return v;
}

/* tx_service's cipher engine probe: the engine's registers bus-fault while
 * stock has its clock off (between operations), so a fault while probing
 * means "no interrupt" */
static volatile int cipher_probing;
static sigjmp_buf cipher_jb;

/* Guarded live hardware read for GPTA/WCDMA diagnostic snapshots: a gated
 * peripheral can bus-fault, which must not kill the diagnostic run. */
static volatile int hw_probe_active;
static sigjmp_buf hw_probe_jb;

static int hw_probe_r32(uint32_t a, uint32_t *out)
{
	volatile int ok = 0;
	volatile uint32_t v = 0;

	if (sigsetjmp(hw_probe_jb, 1) == 0) {
		hw_probe_active = 1;
		v = prd(a, 4);
		hw_probe_active = 0;
		ok = 1;
	} else {
		hw_probe_active = 0;
	}
	if (ok) {
		*out = v;
		return 0;
	}
	*out = 0;
	return -1;
}

/* Fault-recovery guard for live !get / !set / !call commands in serve_cmd. */
static volatile int live_guard, live_guard_sig;
static volatile uint32_t live_guard_thread, live_guard_fa;
static sigjmp_buf live_jb;

static int pc_readable(uint32_t pc)
{
	extern char __executable_start[], _end[];
	uint32_t lo = (uint32_t)(uintptr_t)__executable_start;
	uint32_t hi = (uint32_t)(uintptr_t)_end;

	if (pc & 1u)
		return 0;
	return (pc >= CODE_VA && pc + 4u <= 0x8158E090u) ||
	       (user_len >= 4u && pc >= 0x88000200u &&
		pc - 0x88000200u <= user_len - 4u) ||
	       (pc >= IRAM_ALIAS && pc + 4u <= IRAM_ALIAS + 0x2000u) ||
	       (pc >= lo && pc + 4u <= hi);
}

static void raw_dump_threads(void)
{
	struct sigbuf b = { .fd = 2 };
	uint32_t head = *(volatile uint32_t *)0x81731F7Cu, t = head;
	uint32_t cur = *(volatile uint32_t *)0x81731F74u;
	unsigned count = 0;

	while (t && count < 300) {
		if ((t & 3u) || !((t >= DATA_LO && t < 0x84900000u) ||
				  (t >= 0x90000000u && t < 0xA0000000u)))
			break;
		uint32_t *w = (uint32_t *)(uintptr_t)t;

		sb_puts(&b, "  ");
		sb_hex(&b, t, 0, 1);
		sb_puts(&b, " prio ");
		sb_u64(&b, w[11]);
		sb_puts(&b, " state ");
		sb_u64(&b, w[12]);
		sb_puts(&b, " runs ");
		sb_u64(&b, w[1]);
		sb_puts(&b, " \"");
		sb_puts(&b, tx_name(t));
		sb_putc(&b, '"');
		if (t == cur)
			sb_puts(&b, "  <- current");
		sb_putc(&b, '\n');
		count++;
		t = w[42];
		if (t == head)
			break;
	}
	sb_puts(&b, "  ");
	sb_u64(&b, count);
	sb_puts(&b, " threads\n");
	sb_flush(&b);
}

static int diag_word_ok(uint32_t a);
extern uint32_t hook_caller_sp, hook_stack_top;
extern uint32_t sigstack_lo, sigstack_hi;

static volatile sig_atomic_t in_segv, segv_read_armed;
static sigjmp_buf segv_read_jb;

static void on_segv(int sig, siginfo_t *si, void *ctx)
{
	mcontext_t *mc = &((ucontext_t *)ctx)->uc_mcontext;
	uint32_t fa = (uint32_t)(uintptr_t)si->si_addr;
	struct sigbuf b = { .fd = 2 };

	if (in_segv) {
		if (segv_read_armed) {
			/* the instruction fetch of the faulting pc itself
			 * faulted; finish the outer report with "????" */
			segv_read_armed = 0;
			in_segv = 0;
			siglongjmp(segv_read_jb, 1);
		}
		struct sigbuf nb = { .fd = 2 };

		sb_puts(&nb, "!! nested fault inside signal handler fa=");
		sb_hex(&nb, fa, 0, 1);
		sb_puts(&nb, " pc=");
		sb_hex(&nb, mc->arm_pc, 0, 1);
		sb_puts(&nb, " lr=");
		sb_hex(&nb, mc->arm_lr, 0, 1);
		sb_puts(&nb, " sp=");
		sb_hex(&nb, mc->arm_sp, 0, 1);
		sb_puts(&nb, " sig=");
		sb_dec(&nb, si->si_signo);
		sb_puts(&nb, " code=");
		sb_dec(&nb, si->si_code);
		sb_putc(&nb, '\n');
		sb_flush(&nb);
		_exit(9);
	}
	in_segv = 1;
	(void)sig;
	if (cipher_probing) {
		cipher_probing = 0;
		in_segv = 0;
		siglongjmp(cipher_jb, 1);
	}
	if (hw_probe_active) {
		hw_probe_active = 0;
		in_segv = 0;
		siglongjmp(hw_probe_jb, 1);
	}
	if (fa < 0x2000 &&
	    (mc->arm_pc & ~1ul) == fa) { /* a jump into on-chip RAM code */
		uint32_t sp = (uint32_t)mc->arm_sp;

		sb_puts(&b, "!! low-vector fetch fa=");
		sb_hex(&b, fa, 0, 1);
		sb_puts(&b, " pc=");
		sb_hex(&b, mc->arm_pc, 0, 1);
		sb_puts(&b, " lr=");
		sb_hex(&b, mc->arm_lr, 0, 1);
		sb_puts(&b, " sp=");
		sb_hex(&b, sp, 0, 1);
		sb_puts(&b, " cpsr=");
		sb_hex(&b, mc->arm_cpsr, 0, 1);
		sb_puts(&b, "\n   r0..r12:");
		for (int i = 0; i < 13; i++) {
			sb_putc(&b, ' ');
			sb_hex(&b, *reg(mc, i), 8, 0);
		}
		sb_puts(&b, " sp=");
		sb_hex(&b, sp, 0, 1);
		sb_puts(&b, " lr=");
		sb_hex(&b, mc->arm_lr, 0, 1);
		sb_puts(&b, " pc=");
		sb_hex(&b, mc->arm_pc, 0, 1);
		sb_puts(&b, " hook_caller_sp=");
		sb_hex(&b, hook_caller_sp, 0, 1);
		sb_puts(&b, " hook_stack_top=");
		sb_hex(&b, hook_stack_top, 0, 1);
		sb_putc(&b, '\n');
		if ((sp & 3u) == 0 && sp >= 16u) {
			uint32_t base = sp - 16u;

			sb_puts(&b, "   frame @sp-16:");
			for (int i = 0; i < 20; i++) {
				uint32_t a = base + 4u * (uint32_t)i;

				if (!diag_word_ok(a)) {
					sb_puts(&b, " ...");
					break;
				}
				sb_putc(&b, ' ');
				sb_hex(&b,
				       *(volatile uint32_t *)(uintptr_t)a,
				       8, 0);
			}
			sb_putc(&b, '\n');
		}
		sb_flush(&b);
		mc->arm_pc = IRAM_ALIAS + fa;
		in_segv = 0;
		return;
	}
	if (fa < 0x2000 || fa >= 0xC0000000u ||
	    (fa >= 0x20000 && fa < 0x20000000u)) {
		if (rtp) {
			uint64_t t0 = rtp_now();
			int r = emulate_ls(mc, fa);

			emu_us += rtp_now() - t0;
			emu_n++;
			if (!r) {
				in_segv = 0;
				return;
			}
		} else if (!emulate_ls(mc, fa)) {
			in_segv = 0;
			return;
		}
	} else if (iot_n && iot_match(fa)) {
		if (!emulate_ls(mc, fa)) {
			in_segv = 0;
			return;
		}
	} else if (fake_n && fake_match(fa)) {
		/* MOCORD_FAKE range: the page was never mapped to /dev/mem, so
		 * this only happens before the first access is emulated */
		if (!emulate_ls(mc, fa)) {
			in_segv = 0;
			return;
		}
	} else if (tracing && fa >= 0x20000000u && fa < 0x80000000u) {
		if (!emulate_ls(mc, fa)) {
			in_segv = 0;
			return;
		}
	} else if (page_forced(fa & ~(PG - 1))) {
		if (!emulate_ls(mc, fa)) {
			in_segv = 0;
			return;
		}
	} else if (fa >= 0x20000000u && fa < 0x80000000u) {
		uint32_t page = fa & ~(PG - 1);
		int mapped = 0;

		for (unsigned k = 0; k < n_io_pages; k++)
			if (io_pages[k] == page) {
				mapped = 1;
				break;
			}
		if (sig == SIGBUS && mapped) {
			/* The /dev/mem page exists but the bus aborts on
			 * access (not a peripheral the AP answers for). A
			 * remap plus return would execute the same faulting
			 * instruction forever; report and fail instead. */
			sb_puts(&b, "!! SIGBUS at mapped I/O page ");
			sb_hex(&b, page, 0, 1);
			sb_puts(&b, ", pc ");
			sb_hex(&b, mc->arm_pc, 0, 1);
			sb_puts(&b, ", lr ");
			sb_hex(&b, mc->arm_lr, 0, 1);
			sb_putc(&b, '\n');
			sb_flush(&b);
			in_segv = 0;
			if (in_call)
				siglongjmp(abort_call, 1);
			_exit(2);
		}
		if (!mapped && n_io_pages < 512)
			io_pages[n_io_pages++] = page;
		if (mmap((void *)page, PG, PROT_READ | PROT_WRITE,
			 MAP_SHARED | MAP_FIXED, memfd,
			 (off_t)page) != MAP_FAILED) {
			mapped_pages++;
			if (rtp) { /* which device pages stock touches, and when (docs/lte.md) */
				struct sigbuf ob = { .fd = 1 };

				sb_puts(&ob, "  io page ");
				sb_hex(&ob, fa & ~(PG - 1), 0, 1);
				sb_puts(&ob, " mapped at t=");
				sb_u64(&ob, rtp_now() / 1000);
				sb_puts(&ob, " ms, pc ");
				sb_hex(&ob, mc->arm_pc, 0, 1);
				sb_puts(&ob, " lr ");
				sb_hex(&ob, mc->arm_lr, 0, 1);
				sb_putc(&ob, '\n');
				sb_flush(&ob);
			}
			in_segv = 0;
			return;
		}
	}
	if (sig == SIGBUS) {
		long av = mem_available_kb(), sw = meminfo_kb("SwapFree:");

		sb_puts(&b, "!! SIGBUS at ");
		sb_hex(&b, fa, 0, 1);
		sb_puts(&b, " (si_code ");
		sb_dec(&b, (unsigned)si->si_code);
		sb_puts(&b, "), MemAvailable ");
		sb_dec(&b, (unsigned)(av < 0 ? 0 : av));
		sb_puts(&b, " kB, swapfree ");
		sb_dec(&b, (unsigned)(sw < 0 ? 0 : sw));
		sb_puts(&b, " kB\n");
		sb_flush(&b);
	}
	sb_puts(&b, "!! signal ");
	sb_dec(&b, si->si_signo);
	sb_puts(&b, ", fault at ");
	sb_hex(&b, fa, 0, 1);
	sb_puts(&b, ", pc ");
	sb_hex(&b, mc->arm_pc, 0, 1);
	sb_puts(&b, " (");
	sb_flush(&b); /* keep this heading if the pc page cannot be read */
	if (pc_readable((uint32_t)mc->arm_pc)) {
		segv_read_armed = 1;
		if (sigsetjmp(segv_read_jb, 1) == 0) {
			uint16_t i1 = *(volatile uint16_t *)mc->arm_pc;
			uint16_t i2 =
				*(volatile uint16_t *)(mc->arm_pc + 2);

			segv_read_armed = 0;
			in_segv = 1;
			sb_hex(&b, i1, 4, 0);
			sb_putc(&b, ' ');
			sb_hex(&b, i2, 4, 0);
		} else { /* nested fault recovered above */
			segv_read_armed = 0;
			in_segv = 1;
			sb_puts(&b, "???? ????");
		}
	} else {
		sb_puts(&b, "???? ????");
	}
	sb_puts(&b, ")\n   lr ");
	sb_hex(&b, mc->arm_lr, 0, 1);
	sb_puts(&b, " sp ");
	sb_hex(&b, mc->arm_sp, 0, 1);
	sb_puts(&b, " r0 ");
	sb_hex(&b, mc->arm_r0, 0, 1);
	sb_puts(&b, " r1 ");
	sb_hex(&b, mc->arm_r1, 0, 1);
	sb_puts(&b, " r2 ");
	sb_hex(&b, mc->arm_r2, 0, 1);
	sb_puts(&b, " r3 ");
	sb_hex(&b, mc->arm_r3, 0, 1);
	sb_puts(&b, ", thread ");
	sb_hex(&b, *(volatile uint32_t *)0x81731F74u, 0, 1);
	sb_putc(&b, '\n');
	if (mc->arm_sp >= DATA_LO && mc->arm_sp < 0x84000000u - 384 &&
	    !(mc->arm_sp & 3u)) {
		uint32_t *sp = (uint32_t *)mc->arm_sp;

		sb_puts(&b, "   stack:");
		for (int i = 0, k = 0; i < 96 && k < 10; i++)
			if ((sp[i] & 1) && sp[i] >= CODE_VA &&
			    sp[i] < 0x888601C0u) {
				sb_putc(&b, ' ');
				sb_hex(&b, sp[i], 0, 1);
				k++;
			}
		sb_putc(&b, '\n');
	}
	if (mc->arm_pc >= 0x90000000u && mc->arm_pc < 0xA0000000u) {
		sb_puts(&b, "   inside mocord, emulating stock pc ");
		sb_hex(&b, last_stock_pc, 0, 1);
		sb_puts(&b, " (lr ");
		sb_hex(&b, last_stock_lr, 0, 1);
		sb_puts(&b, "): ");
		sb_puts(&b, last_load ? "read" : "write");
		sb_puts(&b, " of ");
		sb_u64(&b, last_size);
		sb_puts(&b, " bytes at phys ");
		sb_hex(&b, last_pa, 0, 1);
		sb_putc(&b, '\n');
	}
	sb_flush(&b);
	if (in_call) {
		in_segv = 0;
		siglongjmp(abort_call, 1);
	}
	if (live_guard && *(volatile uint32_t *)0x81731F90u == 0 &&
	    (!live_guard_thread ||
	     *(volatile uint32_t *)0x81731F74u == live_guard_thread)) {
		live_guard = 0;
		live_guard_sig = si->si_signo;
		live_guard_fa = fa;
		in_segv = 0;
		siglongjmp(live_jb, 1);
	}
	if (*(volatile uint32_t *)0x81731F7Cu)
		raw_dump_threads();
	_exit(2);
}

static void on_ill(int sig, siginfo_t *si, void *ctx)
{
	mcontext_t *mc = &((ucontext_t *)ctx)->uc_mcontext;
	uint16_t h1 = 0, h2 = 0;
	struct sigbuf b = { .fd = 2 };

	(void)sig;
	(void)si;
	if (pc_readable(mc->arm_pc) && pc_readable(mc->arm_pc + 2)) {
		h1 = *(uint16_t *)mc->arm_pc;
		h2 = *(uint16_t *)(mc->arm_pc + 2);

		if ((mc->arm_cpsr & 0x20) && (h1 & 0xEF00) == 0xEE00 &&
		    ((h2 >> 8) & 15) == 15) {
			if ((h1 & 0x10) &&
			    (h2 >> 12) != 15) /* MRC p15: reads as 0 */
				*reg(mc, h2 >> 12) = 0;
			mc->arm_pc += 4;
			it_advance(mc);
			return;
		}
		/* FUN_80c81052 contains 0xfaba0008 where the compiler emitted
		 * ldrh.w r0,[sl,#8] (the 0xf8ba encoding).  The intended
		 * instruction loads the 16-bit field at +8 of the card/status
		 * structure passed in r8+8 and immediately stores it to
		 * [sp,#0x12c] (0x80c810da).  Emulate just that site. */
		if ((mc->arm_cpsr & 0x20) && mc->arm_pc == 0x80C810D6u &&
		    h1 == 0xFABA && h2 == 0x0008) {
			uint32_t base = *reg(mc, 10);

			if (base >= 0x80000000u && base < 0x84000000u) {
				*reg(mc, 0) =
					*(volatile uint16_t *)(uintptr_t)(base + 8);
				mc->arm_pc += 4;
				it_advance(mc);
				return;
			}
		}
		if (!(mc->arm_cpsr & 0x20) &&
		    !(mc->arm_pc & 3)) { /* ARM mode MRC/MCR p15 */
			uint32_t w =
				*(uint32_t *)mc
					 ->arm_pc; /* e.g. the v7 flush-all in _VBC_DMA_Open */

			if ((w & 0x0F000F10) == 0x0E000F10) {
				uint32_t rt = (w >> 12) & 15;

				if ((w & (1u << 20)) &&
				    rt != 15) /* MRC reads as 0: CLIDR 0 ends the loop */
					*reg(mc, rt) = 0;
				mc->arm_pc += 4;
				return;
			}
		}
		if ((mc->arm_cpsr & 0x20) &&
		    (h1 == 0xBF30 || h1 == 0xBF20)) { /* WFI / WFE */
			mc->arm_pc += 2;
			it_advance(mc);
			return;
		}
	}
	sb_puts(&b, "!! illegal instruction at ");
	sb_hex(&b, mc->arm_pc, 0, 1);
	sb_puts(&b, " (");
	sb_hex(&b, h1, 4, 0);
	sb_putc(&b, ' ');
	sb_hex(&b, h2, 4, 0);
	sb_puts(&b, ")\n");
	if (!in_call && !live_guard) {
		static const char rn[] = "r0r1r2r3r4r5r6r7r8r9slfpip";
		unsigned long sp = mc->arm_sp, lr = mc->arm_lr;

		sb_puts(&b, "  regs:");
		for (int i = 0; i < 13; i++) {
			sb_putc(&b, ' ');
			sb_puts(&b, (char[]){rn[i*2], rn[i*2+1], 0});
			sb_putc(&b, '=');
			sb_hex(&b, (uint32_t)*reg(mc, i), 0, 1);
		}
		sb_puts(&b, " sp=");
		sb_hex(&b, (uint32_t)sp, 0, 1);
		sb_puts(&b, " lr=");
		sb_hex(&b, (uint32_t)lr, 0, 1);
		sb_puts(&b, " pc=");
		sb_hex(&b, (uint32_t)mc->arm_pc, 0, 1);
		sb_puts(&b, " cpsr=");
		sb_hex(&b, (uint32_t)mc->arm_cpsr, 0, 1);
		sb_putc(&b, '\n');
		sb_puts(&b, "  stack:");
		for (unsigned i = 0; i < 0x60; i++) {
			if (!(i % 4))
				sb_puts(&b, "\n   ");
			sb_hex(&b, sp + i * 4, 0, 1);
			sb_putc(&b, ':');
			sb_hex(&b, *(volatile uint32_t *)(uintptr_t)(sp + i * 4), 0, 1);
			sb_putc(&b, ' ');
		}
		sb_putc(&b, '\n');
		uint32_t card = 0xffffffffu;
		if (sp >= 0x80000000u && sp < 0x84000000u) {
			uint32_t *fr = (uint32_t *)(uintptr_t)sp;
			if (pc_readable((uint32_t)sp) || 1)
				card = fr[0x124 / 4];
			sb_puts(&b, "  frame: card=");
			sb_hex(&b, card, 0, 1);
			sb_puts(&b, " param2=");
			sb_hex(&b, fr[0x14c / 4], 0, 1);
			sb_puts(&b, " ret=");
			sb_hex(&b, fr[0x15c / 4], 0, 1);
			sb_putc(&b, '\n');
			uint32_t p2 = fr[0x14c / 4];
			if (p2 >= 0x80000000u && p2 < 0x84000000u) {
				sb_puts(&b, "  param2 mem:");
				for (int i = 0; i < 8; i++) {
					sb_putc(&b, ' ');
					sb_hex(&b, *(volatile uint32_t *)(uintptr_t)(p2 + i * 4), 0, 1);
				}
				sb_putc(&b, '\n');
			}
		}
		if (card < 4) {
			uint32_t a = 0x8197d588u + card * 0x148u;
			uint32_t c = 0x81983150u + card * 0x4c74u;
			sb_puts(&b, "  mnsim ptr ");
			sb_hex(&b, *(volatile uint32_t *)(uintptr_t)(0x8173effcu + card * 4), 0, 1);
			sb_puts(&b, " base ");
			sb_hex(&b, a, 0, 1);
			sb_puts(&b, " bytes100..11c:");
			for (int i = 0x100; i <= 0x11c; i += 4)
				sb_puts(&b, (i % 8) ? " " : "  "),
				sb_hex(&b, *(volatile uint32_t *)(uintptr_t)(a + i), 0, 1);
			sb_puts(&b, "\n  card2 base ");
			sb_hex(&b, c, 0, 1);
			sb_puts(&b, " words340..37c:");
			for (int i = 0x340; i <= 0x37c; i += 4)
				sb_puts(&b, (i % 8) ? " " : "  "),
				sb_hex(&b, *(volatile uint32_t *)(uintptr_t)(c + i), 0, 1);
			sb_putc(&b, '\n');
			uint32_t msg = (uint32_t)*reg(mc, 10);
			sb_puts(&b, "  r10mem:");
			if (msg >= 0x80000000u && msg < 0x84000000u) {
				for (int i = 0; i < 8; i++) {
					sb_putc(&b, ' ');
					sb_hex(&b, *(volatile uint32_t *)(uintptr_t)(msg + i * 4), 0, 1);
				}
			} else sb_puts(&b, " n/a");
			sb_putc(&b, '\n');
		}
		sb_puts(&b, "  cards:");
		for (uint32_t c = 0; c < 4; c++) {
			sb_puts(&b, " c");
			sb_hex(&b, c, 1, 0);
			sb_puts(&b, ":b10c=");
			sb_hex(&b, *(volatile uint8_t *)(uintptr_t)(0x8197d588u + c * 0x148u + 0x10c), 2, 0);
			sb_puts(&b, " b114=");
			sb_hex(&b, *(volatile uint8_t *)(uintptr_t)(0x8197d588u + c * 0x148u + 0x114), 2, 0);
			sb_puts(&b, " f35c=");
			sb_hex(&b, *(volatile uint8_t *)(uintptr_t)(0x81983150u + c * 0x4c74u + 0x35c), 2, 0);
		}
		sb_putc(&b, '\n');
	}
	sb_flush(&b);
	if (in_call)
		siglongjmp(abort_call, 1);
	if (live_guard && *(volatile uint32_t *)0x81731F90u == 0 &&
	    (!live_guard_thread ||
	     *(volatile uint32_t *)0x81731F74u == live_guard_thread)) {
		live_guard = 0;
		live_guard_sig = SIGILL;
		live_guard_fa = (uint32_t)mc->arm_pc;
		siglongjmp(live_jb, 1);
	}
	_exit(3);
}

/* a stock wait loop that never ends: say where it spins, abort the call */
static unsigned call_timeout = 5;

static void on_alarm(int sig, siginfo_t *si, void *uc_)
{
	ucontext_t *uc = uc_;
	struct sigbuf b = { .fd = 1 };

	(void)sig;
	(void)si;
	sb_puts(&b, "!! call timed out after ");
	sb_u64(&b, call_timeout);
	sb_puts(&b, " s at pc ");
	sb_hex(&b, uc->uc_mcontext.arm_pc, 0, 1);
	sb_puts(&b, " lr ");
	sb_hex(&b, uc->uc_mcontext.arm_lr, 0, 1);
	sb_putc(&b, '\n');
	sb_flush(&b);
	if (in_call)
		siglongjmp(abort_call, 1);
	_exit(5);
}

/* ---- the replaced stock OS functions ---- */

static int is_text(uint32_t p)
{
	return p >= CODE_VA && p < 0x8158E090u;
}

static const char *str(uint32_t p)
{
	/* text, data, bss, the pool (thread stacks and OSA objects live
	 * there), the user image */
	return is_text(p) || (p >= DATA_LO && p < 0x84000000u) ||
			       (p >= 0x84100000u && p < 0x84900000u) ||
			       (p >= 0x88000200u && p < 0x888601C0u) ?
		       (const char *)p :
		       "?";
}

static uint32_t h_zero(void)
{
	return 0;
}
/* SFS FAT format path (AP sub_88711A64): the emulated CP partition geometry
 * word copied into the SFS descriptor is corrupt (0x80C124F1, run-51), so
 * the format allocation asserts in OSA_MemAlloc.  Fail the format cleanly
 * with the same nonzero error code it returns on allocation failure; the
 * SFS/FAT mount caller closes the device and returns the error. */
static uint32_t h_format_fail(void)
{
	return 2;
}
static uint32_t h_trace(void)
{
	return 0;
}

extern uint32_t hook_caller_sp;
static const char *str(uint32_t p);

/* printf for stock's format strings: arguments come from r1..r3 and the
 * caller's stack; a %s whose pointer is not stock memory prints as "?" */
static void stock_format(char *out, size_t cap, const char *fmt,
			 const uint32_t *regs, int nregs)
{
	const uint32_t *stack =
		(const uint32_t *)(uintptr_t)(hook_caller_sp + 16);
	size_t n = 0;
	int ai = 0;

#define NEXT() (ai < nregs ? regs[ai++] : stack[ai++ - nregs])
	for (const char *f = fmt; *f && n + 40 < cap; f++) {
		char spec[16], one[40];
		int k = 0;

		if (*f != '%') {
			out[n++] = *f;
			continue;
		}
		spec[k++] = *f++;
		while (*f && strchr("-+ #0123456789.lh", *f) && k < 12) {
			if (*f != 'l' && *f != 'h')
				spec[k++] = *f;
			f++;
		}
		if (!*f)
			break;
		spec[k++] = *f;
		spec[k] = 0;
		switch (*f) {
		case '%':
			out[n++] = '%';
			break;
		case 's': {
			const char *sp = str(NEXT());

			n += snprintf(out + n, cap - n, "%.200s", sp);
			break;
		}
		case 'd':
		case 'i':
		case 'u':
		case 'x':
		case 'X':
		case 'c':
		case 'p':
			if (*f == 'p')
				strcpy(spec, "%#x");
			snprintf(one, sizeof(one), spec, NEXT());
			n += snprintf(out + n, cap - n, "%s", one);
			break;
		default:
			n += snprintf(out + n, cap - n, "%s", spec);
		}
		if (n >= cap)
			n = cap - 1;
	}
#undef NEXT
	while (n && (out[n - 1] == '\n' || out[n - 1] == '\r'))
		n--;
	out[n] = 0;
}

static unsigned long gpio_lines;

static uint32_t h_printf(uint32_t fmt, uint32_t a1, uint32_t a2, uint32_t a3)
{
	uint32_t regs[3] = { a1, a2, a3 };
	char line[400];
	uint64_t t0 = rtp ? rtp_now() : 0;
	int trace_caller =
		!strncmp(str(fmt), "s_is_layer1_active", 18) ||
		!strncmp(str(fmt), "RRDM:", 5) ||
		!strncmp(str(fmt), "RRA:", 4) ||
		!strncmp(str(fmt), "LRRCA:", 6);

	wd_beat();
	stock_format(line, sizeof(line), str(fmt), regs, 3);
	if (strstr(line, "GPIO_PROD") || strstr(line, "GPIO_"))
		gpio_lines++;
	if (!strncmp(line, "Error",
		     5) || trace_caller) /* where stock reports it: caller's lr */
		printf("  stock: %s (from %#x)\n", line,
		       ((const uint32_t *)(uintptr_t)hook_caller_sp)[3]);
	else
		printf("  stock: %s\n", line);
	if (rtp) {
		printf_n++;
		printf_us += rtp_now() - t0;
	}
	return 0;
}

/* SCI assert-message formatter 0x815224AC: fmt, varargs -> stock buffer.
 * This is not sprintf(dst, fmt, ...); its first argument is read-only text.
 * The stock implementation formats into the global buffer at 0x81793061 and
 * returns it; callers retain/append to that pointer.  Format there too, not
 * in host BSS: run-84 put it in a 100-byte host static buffer next to `tr`
 * and callers appending past 100 bytes silently enabled trace modules
 * (tr.on at h_sprintf_buf+104) and corrupted host state. */
#define H_SPRINTF_BUF 0x81793061u

static uint32_t h_sprintf(uint32_t fmt, uint32_t a1, uint32_t a2, uint32_t a3)
{
	uint32_t regs[3] = { a1, a2, a3 };
	char *buf = (char *)(uintptr_t)H_SPRINTF_BUF;

	stock_format(buf, 100, str(fmt), regs, 3);
	return H_SPRINTF_BUF;
}

static volatile int tx_running_fwd;
static uint32_t h_sleep(uint32_t ms);

/* SIO read 0x80f35bbc(port, buf, len, *got): stock's serial driver is not set
 * up under Linux (the diagnostics task T_CM reads commands there). Nothing
 * ever arrives, but the real driver blocks the caller until its read timeout,
 * which is what lets the lower-priority tasks run: T_CM (priority 215) spins
 * on a read that returns at once and, since ThreadX does not time-slice, it
 * starved every ready task with a lower priority (MTA Task 248, MS_MTA_RECV
 * 223, mocord serve/sysfs 221, run 40). Yield like the driver would, then
 * report no data. Raw hook (it sleeps). */
static uint32_t h_sio_read(uint32_t port, uint32_t buf, uint32_t len,
			   uint32_t got)
{
	(void)port;
	(void)buf;
	(void)len;
	h_sleep(50);
	if (got)
		*(uint32_t *)(uintptr_t)got = 0;
	return 0;
}
/* set with tx_running (defined below) */

/* SCI_Sleep. Raw hook (caller's stack): in a stock thread it is stock's own
 * tx_thread_sleep, which switches threads; 1 tick = 1 ms. */
static uint32_t h_sleep(uint32_t ms)
{
	if (tx_running_fwd && *(volatile uint32_t *)0x81731F74u &&
	    !*(volatile uint32_t *)0x81731F90u)
		return ((uint32_t (*)(uint32_t))0x80A84599u)(ms);
	{
		uint64_t t0 = rtp_now();

		usleep(ms * 1000);
		usleep_us += rtp_now() - t0;
	}
	return 0;
}

extern uint32_t hook_caller_sp;

/* likely return addresses on the stack of whoever called the current hook */
static void hook_backtrace(void)
{
	uint32_t *sp = (uint32_t *)(uintptr_t)hook_caller_sp;

	if (!sp)
		return;
	printf("   called from:");
	for (int i = 3, k = 0; i < 160 && k < 12; i++)
		if ((sp[i] & 1) &&
		    ((sp[i] >= CODE_VA && sp[i] < 0x8158E090u) ||
		     (sp[i] >= 0x88000200u && sp[i] < 0x888601C0u))) {
			printf(" %#x", sp[i] & ~1u);
			k++;
		}
	printf("\n");
}

#if 0 /* sibling upages feature omitted in the INOI port */
/*
 * MOCORD_UPAGES=FILE (docs/lte.md): stock's user image (0x88000000) is mapped from
 * the SD card, and the first touch of a page there costs a 7..20 ms card read
 * during which the whole stock system stands (no interrupt is serviced). In LTE
 * mode the DSP's per-subframe command region (6 slots) overflows then, or the
 * DSP stops. FILE is a bitmap (1 bit per 4 KiB) of the hot set: user-image
 * pages that came in after "!upmark" (taken by lte-test.sh at the stack
 * power-on). On a stock assert and on "!upages" they are added to FILE; at
 * start-up they are touched and mlock'ed, page by page while MemAvailable
 * stays above 4 MB (all unlocked again if it ends below).
 */
static const char *upages_path;
static unsigned char *upages_mark;	/* resident at "!upmark" (stack power-on) */
static uint32_t *upages_locked;	/* page numbers locked at start-up */
static unsigned upages_nlocked;

static long mem_available_kb(void)
{
	char buf[1024], *p;
	ssize_t n;
	size_t off = 0;
	long kb = -1;
	int fd = open("/proc/meminfo", O_RDONLY);

	if (fd < 0)
		return -1;
	while (off + 1 < sizeof(buf)) {
		n = read(fd, buf + off, sizeof(buf) - 1 - off);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (n == 0)
			break;
		off += (size_t)n;
	}
	close(fd);
	buf[off] = 0;
	p = strstr(buf, "MemAvailable:");
	if (p) {
		p += 13;
		while (*p == ' ' || *p == '\t')
			p++;
		kb = strtol(p, NULL, 10);
	}
	return kb;
}

static void upages_mark_now(void)
{
	unsigned n = user_len / PG;

	if (!user_len)
		return;
	if (!upages_mark)
		upages_mark = calloc(n, 1);
	if (upages_mark && mincore((void *)0x88000200u, user_len, upages_mark))
		memset(upages_mark, 0, n);
	if (upages_mark)
		for (unsigned i = 0; i < n; i++)
			upages_mark[i] |= 2;	/* marked */
}

static void upages_save(void)
{
	unsigned n = user_len / PG, set = 0;
	unsigned char *v, *bits;
	FILE *fp;

	if (!upages_path || !user_len)
		return;
	v = calloc(n, 1);
	bits = calloc((n + 7) / 8, 1);
	if (!v || !bits || mincore((void *)0x88000200u, user_len, v)) {
		free(v);
		free(bits);
		return;
	}
	if ((fp = fopen(upages_path, "rb"))) {
		if (fread(bits, 1, (n + 7) / 8, fp) != (n + 7) / 8)
			memset(bits, 0, (n + 7) / 8);
		fclose(fp);
	}
	for (unsigned i = 0; i < n; i++) {
		/* the hot set: pages that came in after the mark (LTE power-on),
		 * or every resident page when no mark was taken */
		if ((v[i] & 1) && (!upages_mark || !(upages_mark[i] & 1)))
			bits[i / 8] |= 1 << (i % 8);
		set += bits[i / 8] >> (i % 8) & 1;
	}
	if ((fp = fopen(upages_path, "wb"))) {
		fwrite(bits, 1, (n + 7) / 8, fp);
		fclose(fp);
		printf("  upages: %u of %u user-image pages in %s\n", set, n, upages_path);
	}
	free(v);
	free(bits);
}

static void upages_load(void)
{
	unsigned n = user_len / PG, got = 0;
	unsigned char *bits;
	volatile uint8_t sum = 0;
	FILE *fp;

	upages_path = getenv("MOCORD_UPAGES");
	if (!upages_path || !user_len || !(fp = fopen(upages_path, "rb")))
		return;
	long before = mem_available_kb(), after;

	bits = calloc((n + 7) / 8, 1);
	upages_locked = calloc(n, sizeof(uint32_t));
	if (bits && upages_locked && fread(bits, 1, (n + 7) / 8, fp) == (n + 7) / 8)
		for (unsigned i = 0; i < n; i++)
			if (bits[i / 8] >> (i % 8) & 1) {
				/* keep 4 MB for Linux (wtui must not swap-thrash) */
				if ((got & 63) == 0 && mem_available_kb() < 4096) {
					printf("  upages: MemAvailable below 4 MB, stopped at %u pages\n", got);
					break;
				}
				sum += *(volatile uint8_t *)(uintptr_t)(0x88000200u + i * PG);
				if (!mlock((void *)(uintptr_t)(0x88000200u + i * PG), PG))
					upages_locked[upages_nlocked++] = i;
				got++;
			}
	fclose(fp);
	free(bits);
	after = mem_available_kb();
	if (after >= 0 && after < 4096) {
		for (unsigned k = 0; k < upages_nlocked; k++)
			munlock((void *)(uintptr_t)(0x88000200u + upages_locked[k] * PG), PG);
		printf("  upages: MemAvailable %ld kB after locking: all %u unlocked again\n", after,
		       upages_nlocked);
		upages_nlocked = 0;
	}
	printf("  upages: %u hot user-image pages prefaulted, %u locked, from %s (MemAvailable %ld -> %ld kB)\n",
	       got, upages_nlocked, upages_path, before, mem_available_kb());
}
#endif

static int diag_word_ok(uint32_t a)
{
	extern char __executable_start[], _end[];
	uint32_t lo = (uint32_t)(uintptr_t)__executable_start;
	uint32_t hi = (uint32_t)(uintptr_t)_end;

	if (a & 3u)
		return 0;
	return (a >= 0x80000000u && a <= 0x83FFFFFCu) ||
	       (a >= 0x84100000u && a <= 0x848FFFFCu) ||
	       (a >= lo && a + 4u <= hi) ||
	       (user_len >= 4u && a >= 0x88000200u &&
		a - 0x88000200u <= user_len - 4u);
}

static void diag_stack_words(const char *tag, uint32_t sp, unsigned words)
{
	if (sp & 3u)
		sp &= ~3u;
	if (!diag_word_ok(sp)) {
		printf("   %s @%#x: unreadable\n", tag, sp);
		return;
	}
	printf("   %s @%#x:", tag, sp);
	for (unsigned i = 0; i < words; i++) {
		uint32_t a = sp + i * 4u;

		if (!diag_word_ok(a)) {
			printf(" ...");
			break;
		}
		if (i && !(i % 4))
			printf("\n     %#x:", a);
		printf(" %08x", *(volatile uint32_t *)(uintptr_t)a);
	}
	printf("\n");
}

static void diag_exc_ctx(const char *tag, uint32_t addr)
{
	const volatile uint32_t *c = (const volatile uint32_t *)(uintptr_t)addr;

	printf("   %s @%#x: r0=%08x r1=%08x r2=%08x r3=%08x\n", tag, addr,
	       c[0], c[1], c[2], c[3]);
	printf("      r4=%08x r5=%08x r6=%08x r7=%08x\n",
	       c[4], c[5], c[6], c[7]);
	printf("      r8=%08x r9=%08x r10=%08x r11=%08x\n",
	       c[8], c[9], c[10], c[11]);
	printf("      r12=%08x sp=%08x lr=%08x pc=%08x\n",
	       c[12], c[13], c[14], c[15]);
	printf("      spsr=%08x (mode=%#x T=%u) apsr=%08x\n",
	       c[16], c[16] & 0x1fu, (c[16] >> 5) & 1u, c[17]);
}

static void diag_bank(const char *tag, uint32_t addr)
{
	const volatile uint32_t *b = (const volatile uint32_t *)(uintptr_t)addr;

	printf("   bank %-4s @%#x: sp=%08x lr=%08x spsr=%08x\n",
	       tag, addr, b[0], b[1], b[2]);
}

static uint32_t diag_bank_for_mode(uint32_t mode)
{
	switch (mode & 0x1fu) {
	case 0x13: return 0x81790A0Cu; /* SVC */
	case 0x12: return 0x81790A00u; /* IRQ */
	case 0x17: return 0x81790A24u; /* abort */
	case 0x1b: return 0x81790A18u; /* undefined */
	case 0x11: return 0x81790A30u; /* FIQ */
	default: return 0;
	}
}

static unsigned soft_dsp_assert_n;
static uint32_t h_assert(uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
	uint32_t cur = *(volatile uint32_t *)0x81731F74u;
	const volatile uint32_t *ctx1 = (const volatile uint32_t *)0x81790A3Cu;
	const volatile uint32_t *ctx2 = (const volatile uint32_t *)0x817909B8u;
	uint32_t spsr = ctx1[16];
	uint32_t bank = diag_bank_for_mode(spsr);

	printf("!! stock assert: %s / %s / %#x / %#x\n", str(a), str(b), c, d);
	printf("   raw a=%#x b=%#x c=%#x d=%#x; str(a)=\"%s\" str(b)=\"%s\"\n",
	       a, b, c, d, str(a), str(b));
	if (d == H_SPRINTF_BUF)
		printf("   detail: %s\n", (char *)(uintptr_t)H_SPRINTF_BUF);
	else if (d)
		printf("   detail: %s\n", str(d));
	if (soft_dsp_assert_n < 64 &&
	    ((!strcmp(str(b), "dspintisr.c") && c == 0x24b) ||
	     (!strcmp(str(b), "systeminfo.c") && c == 0xb90) ||
	     (!strcmp(str(b), "wl1c_srch_inter_rat.c") && c == 0x30f))) {
		soft_dsp_assert_n++;
		printf("   soft assert #%u (%s:%#x): returning without exit\n",
		       soft_dsp_assert_n, str(b), c);
		fflush(stdout);
		return 0;
	}
	diag_exc_ctx("exc ctx1", 0x81790A3Cu);
	diag_exc_ctx("exc ctx2", 0x817909B8u);
	diag_bank("SVC", 0x81790A0Cu);
	diag_bank("IRQ", 0x81790A00u);
	diag_bank("ABT", 0x81790A24u);
	diag_bank("UND", 0x81790A18u);
	diag_bank("FIQ", 0x81790A30u);
	printf("   saved LR @0x81790a1c=%#x (ctx2 lr=%#x)\n",
	       *(volatile uint32_t *)0x81790A1Cu, ctx2[14]);
	if (bank) {
		uint32_t sp = *(volatile uint32_t *)(uintptr_t)bank;

		if (sp != 0)
			diag_stack_words("interrupted-mode stack", sp, 24);
	}
	diag_stack_words("ctx1 stack", ctx1[13], 16);
	diag_stack_words("ctx2 stack", ctx2[13], 24);
	printf("   hook_caller_sp=%#x hook_stack_top=%#x sigstack=[%#x,%#x) %s\n",
	       hook_caller_sp, hook_stack_top, sigstack_lo, sigstack_hi,
	       hook_caller_sp >= sigstack_lo && hook_caller_sp < sigstack_hi ?
		       "(on sigstack; hook_stack_top not used)" :
		       "(not on sigstack)");
	diag_stack_words("hook caller frame", hook_caller_sp, 16);
	diag_stack_words("stack above hook frame", hook_caller_sp + 16, 32);
	printf("   ctx1/ctx2 PCs are stock handler STM markers (not fault pc)\n");
	printf("   osa tasks %u/%u\n",
	       *(volatile uint16_t *)0x81790B7Eu,
	       *(volatile uint16_t *)(0x818E6008u + 4));
	hook_backtrace();
	if (iot_n) {
		printf("  iotrap: %lu accesses, %u of 1 ms or more, slowest %u us at %#x (pc %#x)\n",
		       iot_count, iot_slow, iot_max_us, iot_max_pa, iot_max_pc);
		iot_dumps = 0;
		iot_dump("assert");
	}
	rtp_report(800);
	if (cur)
		printf("   in thread %#x \"%s\", system state %#x\n", cur,
		       str(*(uint32_t *)(uintptr_t)(cur + 0x28)),
		       *(volatile uint32_t *)0x81731F90u);
	if (!in_call && *(volatile uint32_t *)0x81731F7Cu)
		tx_dump_threads();
	/* A longjmp out of a stock call leaves the modem/guest wedged and
	 * unreachable; exit so SSH stays usable and the log can be read. */
	printf("   exiting mocord\n");
	fflush(stdout);
	exit(4);
}

/* stock's OSA heap (osa_threadx_mem_mgr.c) is set up by ThreadX start-up, which
 * mocord skips: allocations come from a bump pool instead, frees are ignored */
#define POOL_VA 0x84100000u
#define POOL_SIZE 0x00800000u
static uint32_t pool_next = POOL_VA;

static uint32_t h_alloc(uint32_t ent, uint32_t id, uint32_t type, uint32_t size)
{
	uint32_t p = (pool_next + 7) & ~7u;

	(void)ent;
	(void)id;
	(void)type;
	if (p + size > POOL_VA + POOL_SIZE) {
		printf("!! stock heap pool full (%#x bytes asked)\n", size);
		if (in_call)
			siglongjmp(abort_call, 1);
		exit(4);
	}
	pool_next = p + size;
	return p;
}

/* Zero/fill with aligned stores only: musl's memset uses unaligned
 * halfword stores, which fault on the /dev/mem (device) mappings. */
static void *safe_memset(void *dst, int c, size_t n)
{
	volatile uint8_t *b = dst;
	uint8_t v = (uint8_t)c;
	uint32_t vv = 0x01010101u * v;

	while (n && ((uintptr_t)b & 3u)) {
		*b++ = v;
		n--;
	}
	while (n >= 4) {
		*(volatile uint32_t *)b = vv;
		b += 4;
		n -= 4;
	}
	while (n--)
		*b++ = v;
	return dst;
}

/* Copy with byte stores only, for the /dev/mem (device) mappings where
 * wider unaligned stores fault. */
static void safe_copy_bytes(void *dst, const void *src, size_t n)
{
	volatile uint8_t *d = dst;
	const uint8_t *s = src;

	while (n--)
		*d++ = *s++;
}

/* read_verified for a /dev/mem (device) destination, streaming through a
 * 4 KB buffer instead of malloc'ing the whole 3 MB LTE DSP image: at run-79
 * setup the 13.5 MB MemAvailable could not afford that temporary copy, and
 * the freed pages ended up in zram.  Hash the streamed bytes against the
 * staging manifest while copying; on mismatch evict just this file's clean
 * cache and retry instead of dropping the whole system's page cache. */
static void read_verified_ram(int fd, const char *path, uint32_t dst,
			      size_t len)
{
	unsigned char buf[4096];
	uint8_t want[32], got[32];
	char hx[65], wx[65];
	struct stat st;
	size_t file_len;
	int have = manifest_lookup(path, want);

	if (have < 0)
		die("%s: manifest error", path);
	if (fstat(fd, &st) || st.st_size < 0 ||
	    (size_t)st.st_size < len)
		die("%s: bad size", path);
	file_len = (size_t)st.st_size;
	if (!have) {
		for (size_t off = 0; off < len;) {
			size_t n = len - off;
			ssize_t k;

			if (n > sizeof(buf))
				n = sizeof(buf);
			k = pread(fd, buf, n, (off_t)off);
			if (k < 0 && errno == EINTR)
				continue;
			if (k <= 0)
				die("%s: read failed at %#llx: %s", path,
				    (long long)off,
				    k < 0 ? strerror(errno) : "short read");
			safe_copy_bytes((void *)(uintptr_t)(dst + off),
					buf, (size_t)k);
			off += (size_t)k;
		}
		return;
	}
	/* Hash the whole file (the manifest covers the full staged image),
	 * while copying only the @len-byte prefix stock loads into RAM.  The
	 * LTE DSP file is 0x300000 bytes but loadpad copies 0x2e4000. */
	for (int attempt = 0; attempt < 5; attempt++) {
		struct sha256 c;
		size_t off = 0;
		int ok = 1;

		sha256_init(&c);
		while (off < file_len) {
			size_t n = file_len - off;
			ssize_t k;

			if (n > sizeof(buf))
				n = sizeof(buf);
			k = pread(fd, buf, n, (off_t)off);
			if (k < 0 && errno == EINTR)
				continue;
			if (k <= 0) {
				printf("!! %s: read failed at %#llx: %s\n",
				       path, (long long)off,
				       k < 0 ? strerror(errno) : "short read");
				ok = 0;
				break;
			}
			sha256_update(&c, buf, (size_t)k);
			if (off < len) {
				size_t copy = (size_t)k;

				if (copy > len - off)
					copy = len - off;
				safe_copy_bytes((void *)(uintptr_t)(dst + off),
						buf, copy);
			}
			off += (size_t)k;
		}
		if (ok) {
			sha256_final(&c, got);
			if (!memcmp(got, want, 32))
				return;
			sha256_hex(got, hx);
			sha256_hex(want, wx);
			printf("!! %s: sha256 mismatch %s != %s (attempt %d), retrying\n",
			       path, hx, wx, attempt + 1);
		}
		fadvise_drop(fd);
	}
	die("%s: failed read verification", path);
}

/* cm.c 0x80cdb1d6: append a message to the CM diagnostic ring at
 * 0x81911844 (head at +0, tail at +4, 0xf000-byte data at +8).  Stock
 * computes used = head - tail (mod 0xf000, with head == tail meaning
 * "full"), clamps the copy to the free space, then reports the clamped
 * count.  When the ring is full it waits on the cm_mta_event event group
 * (0x81737aa0), which only exists after the T_CM task (the last step of CP
 * init), so an early burst would abort on an invalid event group.
 *
 * This port never runs T_CM, so the ring never drains.  We therefore copy
 * what fits (bounded by the free space) but always report the *requested*
 * length as consumed: the logging caller retries until its whole buffer is
 * accepted, and returning a short count made it spin forever on the 64000
 * byte CM burst (run 20).  The caller's done word lives on a stock thread
 * stack in the OSA pool (0x84100000..), not below 0x84000000, so the old
 * range check never wrote it. */
static unsigned cm_drops;
static uint32_t h_cm_diag(uint32_t src, uint32_t len, uint32_t done,
			  uint32_t d)
{
	volatile uint32_t *r = (volatile uint32_t *)(uintptr_t)0x81911844u;

	(void)d;
	uint32_t head = r[0], tail = r[1];
	uint32_t used = head > tail ? head - tail : head + 0xf000u - tail;
	uint32_t space = used >= 0xf000u ? 0u : 0xf000u - used;
	uint32_t n = len > space ? space : len;
	uint8_t *data = (uint8_t *)(uintptr_t)(0x81911844u + 8u);
	static int first;

	if (!first) {
		first = 1;
		printf("  cm: first diag call src=%#x len=%u done=%#x head=%#x tail=%#x space=%u\n",
		       src, len, done, head, tail, space);
	}
	if (n) {
		if (head + n <= 0xf000u) {
			safe_copy_bytes(data + head, (void *)(uintptr_t)src, n);
		} else {
			uint32_t first = 0xf000u - head;

			safe_copy_bytes(data + head, (void *)(uintptr_t)src,
					first);
			safe_copy_bytes(data, (void *)(uintptr_t)(src + first),
					n - first);
		}
		head += n;
		if (head > 0xf000u)
			head -= 0xf000u;
		r[0] = head;
	}
	if (n < len) {
		cm_drops++;
		if (cm_drops <= 3 || !(cm_drops % 100000))
			printf("  cm: diagnostic ring full, dropped %u of %u bytes (%u drops)\n",
			       len - n, len, cm_drops);
	}
	if (done >= DATA_LO && done < 0x84000000u)
		*(uint32_t *)(uintptr_t)done = len;
	else if (done >= POOL_VA && done < POOL_VA + POOL_SIZE)
		*(uint32_t *)(uintptr_t)done = len;
	return len;
}

/* osa_mem_set 0x8151fe14: stock zeroes its 25 MB of pools at start-up. Fresh
 * anonymous pages are zero already, so whole pages are dropped instead of
 * written (the phone has about 6 MB free). */
static uint32_t h_mem_set(uint32_t dst, uint32_t val, uint32_t size)
{
	if (!dst) {
		printf("!! stock: osa_mem_set for NULL pointer (%#x bytes, val %#x)\n",
		       size, val);
		hook_backtrace();
		if (in_call)
			siglongjmp(abort_call, 1);
		exit(4);
	}
	if (!(val & 0xff) && size >= 0x10000 && dst >= DATA_HI &&
	    dst + size <= 0x83FE0000u) {
		uint32_t lo = (dst + PG - 1) & ~(PG - 1),
			 hi = (dst + size) & ~(PG - 1);

		safe_memset((void *)(uintptr_t)dst, 0, lo - dst);
		madvise((void *)(uintptr_t)lo, hi - lo, MADV_DONTNEED);
		safe_memset((void *)(uintptr_t)hi, 0, dst + size - hi);
	} else {
		safe_memset((void *)(uintptr_t)dst, (int)val, size);
	}
	return dst;
}

/* MUX_Write 0x81790360(data, len, link): everything stock's AT task answers
 * (and PPP bytes later) goes out here; under Linux there is no serial port. */
#define AT_LINK 1 /* not an app channel: answers go out through MUX_Write */
#define NCLI 4 /* AT clients on the serve socket (wtui, phoned, tools) */
static int cli[NCLI] = { -1, -1, -1, -1 };
#include "mocord_at.h"
static struct at_route atr = AT_ROUTE_INIT; /* the AT command in flight */

/* Dual SIM (docs/modem.md): stock's AT task runs in MUX mode here, and
 * every command goes to the SIM in ATC's "current SIM" word (dual_sys 0 or 1;
 * the link-to-SIM function 0x88B3D912 returns it for any link). Each client
 * picks its SIM with !sim:N (default 0) and the word is set before each of
 * its lines goes to stock. Unsolicited lines carry no SIM: clients ask both. */
/* INOI 244: the sibling's ATC_CUR_SIM global (0x81c37898) has no equivalent
 * found yet; single-default-SIM operation, so SIM selection is a no-op that
 * never claims per-card values. */
#define NSIM 1
static uint8_t cli_sim[NCLI];

static void at_select_sim(unsigned sim)
{
	(void)sim;
}

static void cli_send(int i, const void *p, size_t len)
{
	if (i >= 0 && i < NCLI && cli[i] >= 0 && write(cli[i], p, len) < 0 &&
	    errno != EAGAIN) {
		/* gone; serve_entry closes it on its next read */
	}
}

/* ---- sysfs producer: real +CSQ / +CREG? / +COPS? answers (MOCORD_SYSFS=1) ----
 * The poll runs as a stock thread (it must call the stock AT task from a stock
 * thread) and only ever publishes values parsed from the AT task's own answers
 * on the ATC link. Nothing is invented: invalid/absent answers publish -1 and
 * an empty operator name (the driver's unknown defaults). */
enum { PC_NONE, PC_CSQ, PC_CREG, PC_COPS, PC_CPIN, PC_CFUN };
static volatile int prod_active, prod_cmd, prod_done, prod_ok;
static char prod_line[160], prod_buf[512];
static size_t prod_llen, prod_blen;
static volatile unsigned prod_csq_rssi;
static volatile int prod_csq_valid;
static volatile unsigned prod_creg_stat;
static volatile int prod_creg_valid;
static volatile char prod_cops_name[64];
static volatile int prod_cops_valid, prod_cops_mode, prod_cops_act = -1;
static int prod_sysfs_warned;

static void prod_sysfs_write(const char *attr, const char *val)
{
	char path[160];
	int fd;

	snprintf(path, sizeof(path), "/sys/class/fplinux_modem/modem/%s", attr);
	fd = open(path, O_WRONLY);
	if (fd < 0) {
		if (!prod_sysfs_warned) {
			prod_sysfs_warned = 1;
			printf("  producer: %s: %s\n", path, strerror(errno));
		}
		return;
	}
	if (write(fd, val, strlen(val)) < 0)
		printf("  producer: write %s: %s\n", path, strerror(errno));
	close(fd);
}

static void prod_parse_line(const char *line)
{
	if (!strcmp(line, "OK")) {
		prod_done = 1;
		prod_ok = 1;
		return;
	}
	if (!strncmp(line, "ERROR", 5) || !strncmp(line, "+CME ERROR", 10) ||
	    !strncmp(line, "+CMS ERROR", 10)) {
		prod_done = 1;
		prod_ok = 0;
		return;
	}
	if (prod_cmd == PC_CSQ && !strncmp(line, "+CSQ:", 5)) {
		unsigned a, b;

		if (sscanf(line + 5, "%u,%u", &a, &b) == 2 && a <= 31) {
			prod_csq_rssi = a;
			prod_csq_valid = 1;
		}
	} else if (prod_cmd == PC_CREG && !strncmp(line, "+CREG:", 6)) {
		unsigned n, stat;
		int ok;

		if (strchr(line + 6, ','))
			ok = sscanf(line + 6, "%u,%u", &n, &stat) == 2;
		else
			ok = sscanf(line + 6, "%u", &stat) == 1;
		if (ok) {
			prod_creg_stat = stat;
			prod_creg_valid = 1;
		}
	} else if (prod_cmd == PC_COPS && !strncmp(line, "+COPS:", 6)) {
		unsigned mode, fmt;
		const char *q = strchr(line + 6, '"');
		const char *e = q ? strchr(q + 1, '"') : NULL;

		if (sscanf(line + 6, "%u,%u", &mode, &fmt) == 2 && mode <= 1 &&
		    fmt <= 2) {
			prod_cops_mode = (int)mode;
			if (e) {
				unsigned act;

				/* act is optional in some +COPS? answers (2G) */
				if (sscanf(e + 1, ",%u", &act) == 1)
					prod_cops_act = (int)act;
			}
			if (q && e && e > q + 1 &&
			    (size_t)(e - q - 1) < sizeof(prod_cops_name)) {
				size_t n = (size_t)(e - q - 1);
				int good = 1;

				for (size_t i = 0; i < n; i++) {
					unsigned char c =
						(unsigned char)q[1 + i];

					if (c < 0x20 || c == 0x7f)
						good = 0;
				}
				if (good) {
					memcpy((void *)prod_cops_name, q + 1,
					       n);
					prod_cops_name[n] = 0;
					prod_cops_valid = 1;
				}
			}
		}
	}
}

static void prod_feed(const uint8_t *p, uint32_t len)
{
	for (uint32_t i = 0; i < len; i++) {
		uint8_t c = p[i];

		if (c == '\r' || c == '\n') {
			if (prod_llen) {
				prod_line[prod_llen] = 0;
				prod_parse_line(prod_line);
				prod_llen = 0;
			}
		} else if (prod_llen + 1 < sizeof(prod_line)) {
			prod_line[prod_llen++] = (char)c;
		}
		if (prod_blen + 1 < sizeof(prod_buf))
			prod_buf[prod_blen++] = (char)c;
	}
}

static uint32_t h_mux_write(uint32_t data, uint32_t len, uint32_t link)
{
	const uint8_t *p = (const uint8_t *)(uintptr_t)data;
	char line[200];
	size_t k = 0;

	int handled = prod_active && link == AT_LINK;

	if (handled)
		prod_feed(p, len);

	for (uint32_t i = 0; i < len && k + 5 < sizeof(line); i++) {
		if (p[i] >= 0x20 && p[i] < 0x7f)
			line[k++] = (char)p[i];
		else if (p[i] == '\r' || p[i] == '\n') {
			if (k && line[k - 1] != ' ')
				line[k++] = ' ';
		} else
			k += snprintf(line + k, sizeof(line) - k, "\\x%02x",
				      p[i]);
	}
	line[k] = 0;
	printf("  AT< link %u: %s\n", link, line);
	/* answers (link 1) go to the client that asked; unsolicited lines
	 * (link 0: RING, ^CEND, +CMTI ...) and answers nobody waits for go to all;
	 * the rest of an answer whose client left is dropped (mocord_at.h) */
	int to = link == AT_LINK ? at_route_answer(&atr, p, len) : AT_FREE;

	if (handled)
		return len;
	if (to >= 0) {
		cli_send(to, p, len);
	} else if (to == AT_FREE) {
		for (int i = 0; i < NCLI; i++)
			cli_send(i, p, len);
	} else {
		printf("  AT: answer dropped, its client is gone\n");
	}
	return len;
}

static uint32_t h_sci_alloc(uint32_t size)
{
	return h_alloc(0, 0, 0, size);
}

static uint32_t h_os_fatal(uint32_t msg, uint32_t a, uint32_t b, uint32_t file)
{
	printf("!! stock OSA fatal: %s / %s / %#x / %#x\n", str(msg), str(file),
	       a, b);
	if (in_call)
		siglongjmp(abort_call, 1);
	exit(4);
}

static uint8_t *nv;
static size_t nv_len;

/* Items written by stock (e.g. 0x10 s_sys_begin_date during TM_Init) only
 * live in stock's NV cache, which needs the BML-backed nv_init we skip. Keep
 * them in a small in-process overlay so a write succeeds and later reads see
 * it, while nv.bin stays untouched. */
struct nv_override {
	uint32_t id;
	uint32_t len;
	uint8_t *data;
};
static struct nv_override *nv_over;
static int n_nv_over, nv_over_cap;

static struct nv_override *nv_override_find(uint32_t id)
{
	for (int i = 0; i < n_nv_over; i++)
		if (nv_over[i].id == id)
			return &nv_over[i];
	return NULL;
}

static const uint8_t *nv_item(uint32_t id, uint32_t *size)
{
	struct nv_override *ov = nv_override_find(id);

	if (ov) {
		*size = ov->len;
		return ov->data;
	}
	for (size_t o = 4; o + 4 <= nv_len;) {
		uint16_t i = nv[o] | nv[o + 1] << 8,
			 n = nv[o + 2] | nv[o + 3] << 8;

		if (i == 0xFFFF || n == 0xFFFF)
			break;
		if (i == id) {
			*size = n;
			return nv + o + 4;
		}
		o += 4 + ((n + 3u) & ~3u);
	}
	return NULL;
}

static uint32_t h_nv_size(uint32_t id)
{
	uint32_t n = 0;

	nv_item(id, &n);
	printf("  NV size %#x -> %#x\n", id, n);
	return n;
}

static uint32_t h_nv_read(uint32_t id, uint32_t len, uint32_t dst)
{
	uint32_t n = 0;
	const uint8_t *p = nv_item(id, &n);

	printf("  NV read %#x (%#x bytes) -> %#x%s\n", id, len, dst,
	       p ? "" : " MISSING");
	if (!p)
		return 1;
	memcpy((void *)dst, p, len < n ? len : n);
	return 0;
}

static uint32_t h_nv_write(uint32_t id, uint32_t len, uint32_t src)
{
	struct nv_override *o = nv_override_find(id);
	uint8_t *p = malloc(len ? len : 1);

	if (!p)
		die("nv_write %#x: out of memory", id);
	if (len)
		memcpy(p, (const void *)(uintptr_t)src, len);
	if (o) {
		free(o->data);
	} else {
		if (n_nv_over == nv_over_cap) {
			int ncap = nv_over_cap ? nv_over_cap * 2 : 128;
			struct nv_override *np =
				realloc(nv_over, (size_t)ncap * sizeof(*nv_over));

			if (!np) {
				free(p);
				printf("  NV write %#x (%#x bytes) FAILED: out of memory\n",
				       id, len);
				return 1;
			}
			nv_over = np;
			nv_over_cap = ncap;
		}
		o = &nv_over[n_nv_over++];
		o->id = id;
	}
	o->len = len;
	o->data = p;
	printf("  NV write %#x (%#x bytes) from %#x\n", id, len, src);
	return 0;
}

static struct {
	uint32_t irq, handler;
} isrs[64];
static int n_isrs;

static uint32_t h_isr_reg(uint32_t irq, uint32_t handler, uint32_t c,
			  uint32_t d)
{
	printf("  ISR register: line %u -> %#x (%#x %#x)\n", irq, handler, c,
	       d);
	if (n_isrs < 64) {
		isrs[n_isrs].irq = irq;
		isrs[n_isrs].handler = handler;
		n_isrs++;
	}
	return 0;
}

static uint32_t h_irq_enable(uint32_t irq);
static uint32_t h_irq_disable(uint32_t irq);
static uint64_t hw_timer_us(void);
static uint32_t h_hw_counter(void);

/* ---- stock's scheduler (ThreadX) in this process: docs/modem.md ----
 *
 * Stock's port layer switches tasks with privileged instructions. Here a task
 * switch happens inside a signal handler: the handler's ucontext is swapped
 * for the next task's saved one and the kernel's signal return restores it
 * (registers, CPSR with the Thumb and IT bits, VFP). The CPSR interrupt bit is
 * the flag virq_off; "interrupts" are signals that are remembered while it is
 * set. Replaced hooks run on their own stack with interrupts held off, since
 * stock task stacks can be as small as 1.5 KB.
 */
#define TX_CUR (*(volatile uint32_t *)0x81731F74u) /* _tx_thread_current_ptr */
#define TX_EXEC (*(volatile uint32_t *)0x81731F78u) /* _tx_thread_execute_ptr */
#define TX_PREEMPT_OFF (*(volatile uint32_t *)0x81731F88u)
#define TX_STATE \
	(*(volatile uint32_t *)0x81731F90u) /* interrupt nesting / init */
#define TX_INIT_STATE 0xF0F0F0F0u
#define TX_HIGH_INIT 0x80A087D1u /* _tx_initialize_high_level */
#define TX_TICK 0x80A07131u /* timer interrupt: wake the timer thread */
#define TX_THREAD_CREATE 0x80A9A88Du
#define TX_THREAD_SLEEP 0x80A84599u
#define HISR_QUEUE \
	0x80AC1D01u /* int_hal_hisr.c: queue line's HISR, by table index */
#define LISR_WANTS_HISR 0xE05A05A5u

#define SIG_SWITCH SIGUSR1
#define SIG_IRQ SIGUSR2 /* deliver what irq_pending holds */
#define SIG_SAMPLE SIGVTALRM /* MOCORD_SAMPLE: CPU-time PC sampler */
#define SIG_TICK (SIGRTMIN + 2)
#define IRQ_TICK 1u

volatile int in_hook; /* used by hook_common (assembly) */
uint32_t hook_caller_sp; /* the hooked function's caller: sp at entry - 16 */
/* Run-125: hook_caller_sp is a single global and is overwritten by nested
 * hooks (signals/emulated I/O) while an outer hook is running.  Save the
 * frame pointer by in_hook depth so callers can read their own return
 * address even if a nested hook runs before they finish logging. */
#define HOOK_DEPTH_MAX 32
uint32_t hook_frame_sp[HOOK_DEPTH_MAX];
static uint32_t hook_lr_at_depth(void);
volatile uint32_t irq_pending;

static int fwd_fd = -1; /* /dev/mocirq once irqfwd has run */
uint32_t hook_stack_top;
uint32_t sigstack_lo, sigstack_hi;
static volatile int virq_off, tx_running;
static volatile unsigned long tx_switches, tx_ticks, tx_irqs;

struct txctx {
	uint32_t thread; /* TX_THREAD *, 0 = the idle loop */
	int live, virq;
	unsigned long regs[17]; /* r0..r15, cpsr */
	unsigned long regspace[128]; /* the signal frame's VFP block */
	uint64_t since, run_us; /* MOCORD_RTPROF */
	uint32_t max_us, max_at, n;
};
static struct txctx tx_idle, tx_slots[160], *tx_now = &tx_idle;

/* MOCORD_RTPROF: how long a self-signal (thread switch, deferred interrupt)
 * takes from tgkill to its handler. On PREEMPT_RT both sides take the
 * sighand lock, a sleeping lock the mocirq threads (FIFO 80) also take. */
/* stock's LTE DSP deep-sleep status (layer1_adx_api.c skips the DSP interrupt while
 * it is set); DRAM, safe to read. Logged with system-wide stalls (docs/lte.md r44..r47). */
static uint32_t
	dsp_sleep_flag; /* stock sets this when the DSP may sleep; diagnostics only */
#define DSP_SLEEP_FLAG dsp_sleep_flag
static uint64_t sw_t0;
static uint32_t idle_over_n, idle_over_max;
static uint32_t sw_max_us, sw_hist[6], sw_n;
static int sw_sig;

static void tgkill_self(int sig)
{
	if (rtp) {
		struct timespec t;

		clock_gettime(CLOCK_MONOTONIC, &t);
		sw_t0 = (uint64_t)t.tv_sec * 1000000u + t.tv_nsec / 1000;
		sw_sig = sig;
	}
	syscall(SYS_tgkill, getpid(), syscall(SYS_gettid), sig);
}

static void sw_arrived(int sig)
{
	struct timespec t;
	uint64_t now;
	uint32_t d;

	if (!rtp || !sw_t0 || sig != sw_sig)
		return;
	clock_gettime(CLOCK_MONOTONIC, &t);
	now = (uint64_t)t.tv_sec * 1000000u + t.tv_nsec / 1000;
	d = (uint32_t)(now - sw_t0);
	sw_t0 = 0;
	sw_n++;
	sw_hist[d < 100	 ? 0 :
		d < 500	 ? 1 :
		d < 1000 ? 2 :
		d < 2000 ? 3 :
		d < 5000 ? 4 :
			   5]++;
	if (d > sw_max_us)
		sw_max_us = d;
	if (d >= 1000)
		rtp_log(12, (uint32_t)sig, d);
}

void deliver_pending(void) /* also called from hook_common */
{
	if (irq_pending && !virq_off && !in_hook && (tx_running || fwd_fd >= 0))
		tgkill_self(SIG_IRQ);
}

static struct txctx *tx_slot(uint32_t thread)
{
	struct txctx *free = NULL;

	for (size_t i = 0; i < sizeof(tx_slots) / sizeof(tx_slots[0]); i++) {
		if (tx_slots[i].thread == thread)
			return &tx_slots[i];
		if (!tx_slots[i].thread && !free)
			free = &tx_slots[i];
	}
	if (!free)
		die("more stock threads than context slots");
	memset(free, 0, sizeof(*free));
	free->thread = thread;
	return free;
}

static void tx_save(ucontext_t *uc)
{
	memcpy(tx_now->regs, &uc->uc_mcontext.arm_r0, sizeof(tx_now->regs));
	memcpy(tx_now->regspace, uc->uc_regspace, sizeof(tx_now->regspace));
	tx_now->virq = virq_off;
	tx_now->live = 1;
	if (rtp && tx_now->since) {
		uint64_t now = rtp_now();
		uint32_t d = (uint32_t)(now - tx_now->since);

		tx_now->run_us += d;
		tx_now->n++;
		if (d > tx_now->max_us) {
			tx_now->max_us = d;
			tx_now->max_at = (uint32_t)now;
		}
		if (rtp_faultprof) {
			struct rusage ru;

			getrusage(RUSAGE_SELF, &ru);
			if (ru.ru_majflt > rtp_ru.ru_majflt)
				fp_report_major(ru.ru_majflt - rtp_ru.ru_majflt,
						tx_now->thread);
		}
		if (d > 2000 && tx_now != &tx_idle) {
			/* a long turn: was mocord off the CPU (other tasks, page
			 * faults, reclaim) or did the thread compute? */
			struct rusage ru;
			uint32_t st = (uint32_t)(rtp_cpu() - rtp_cpu0);

			getrusage(RUSAGE_SELF, &ru);
			rtp_log(EV_LONG, tx_now->thread, d);
			rtp_log(EV_LONG2,
				(uint32_t)(ru.ru_minflt - rtp_ru.ru_minflt)
						<< 16 |
					(uint32_t)(ru.ru_majflt -
						   rtp_ru.ru_majflt),
				(uint32_t)(ru.ru_nivcsw - rtp_ru.ru_nivcsw)
						<< 16 |
					(uint32_t)(ru.ru_nvcsw -
						   rtp_ru.ru_nvcsw));
			rtp_log(EV_LONG2 + 1, st, (uint32_t)tx_now->regs[15]);
			rtp_log(EV_LONG2 + 2,
				(uint32_t)(emu_n - rtp_emu0) << 16 |
					(uint32_t)(printf_n - rtp_printf0),
				(uint32_t)(rtp_sigs - rtp_sigs0));
			rtp_log(EV_LONG2 + 3,
				(uint32_t)(printf_us - rtp_printf_us0),
				(uint32_t)(usleep_us - rtp_usleep_us0));
		}
		tx_now->since = 0;
	}
}

#if 0 /* sibling LTE frame-ring profiling omitted */
/* fill level of stock's LTE subframe-indication ring (8 slots at
 * *(0x822F34DC): byte 0 write index, byte 1 read index; 7 = full) */
static unsigned sf_max, sf_hist[8];

static unsigned sf_level(void)
{
	uint32_t p = *(volatile uint32_t *)0x822F34DCu;
	volatile uint8_t *r = (volatile uint8_t *)(uintptr_t)p;

	if (p < DATA_LO || p >= 0x84000000u)
		return 0;
	return (unsigned)(r[0] - r[1]) & 7;
}
#endif

static unsigned long rtp_majflt(void)
{
	struct rusage ru;

	getrusage(RUSAGE_SELF, &ru);
	return ru.ru_majflt;
}

/* Stock threads that must not run under Linux (the phone's own apps, serial
 * diagnostics, ...): "park:NAME" before txrun. A parked thread's entry is
 * swapped for a sleep loop the first time it is scheduled. */
static char parked[48][24];
static unsigned n_parked;

static void parked_entry(uint32_t arg)
{
	(void)arg;
	for (;;)
		((uint32_t (*)(uint32_t))TX_THREAD_SLEEP)(60000);
}

static const char *tx_name(uint32_t thread);

static void tx_where(uint32_t thread);
static void tx_irq_report(void);

void tx_dump_threads(void)
{
	uint32_t head = *(volatile uint32_t *)0x81731F7Cu, t = head;
	unsigned count = 0;

	while (t && count < 300) {
		uint32_t *w = (uint32_t *)(uintptr_t)t;

		printf("  %#x prio %3u state %2u runs %5u \"%s\"%s\n", t, w[11],
		       w[12], w[1], tx_name(t),
		       t == *(volatile uint32_t *)0x81731F74u ? "  <- current" :
								"");
		tx_where(t);
		count++;
		t = w[42];
		if (t == head)
			break;
	}
	printf("  %u threads\n", count);
	tx_irq_report();
	fflush(stdout);
}

#if 0 /* sibling LTE lock feature omitted in the INOI port */
/*
 * MOCORD_LTELOCK=1 (docs/lte.md 2026-11-18), acted on by "!ltelock" (lte-test.sh,
 * right before the stack power-on). The 10..20 ms T_P_ATC blocks of r48..r51
 * (0 us CPU, 5..6 voluntary sleeps, no counted fault, pc at the push of a
 * user-image function with a large frame) are SD-card reads on a fault: a
 * retried fault is not counted while a signal is pending, and the I/O wait
 * is not interruptible. Two kinds of page can be on the card then:
 * - user-image code (lte-test.sh runs with MOCORD_LOCK=core, so the pages
 *   touched at start-up stay evictable and LTE's memory use pushes them out;
 *   the hot set of MOCORD_UPAGES skips them, they were resident at !upmark);
 * - thread stacks in stock's pools: zram fills up (measured 32 MB of 32 MB
 *   used) and then pages go to /sdcard/.weaveros/swap.
 * So: fault in and lock every stock thread's stack (threads created later
 * are locked on their first run), at most LTELOCK_STACK_KB in all; then lock
 * the user image on fault (pages resident now are locked at once, so the
 * start-up set survives), but only if MemAvailable leaves room for the whole
 * image to end up locked plus a 4 MB reserve, since an on-fault lock has no
 * cap of its own. Nothing is unlocked afterwards (that would also drop the
 * MOCORD_UPAGES hot set).
 */
#define LTELOCK_STACK_KB 8192u
#define LTELOCK_USER_KB 2048u
#define LTELOCK_ATC_VA 0x88B30000u /* stock ATC module in user.bin (~1.1 MB) */
#define LTELOCK_ATC_END 0x88C50000u
static unsigned ltelock_stacks, ltelock_kb;

/* Non-blocking stack lock for newly created threads inside tx_load (signal context). */
static void lte_lock_stack_onfault(uint32_t thread)
{
	const uint32_t *w = (const uint32_t *)(uintptr_t)thread;
	uint32_t lo = w[3] & ~(PG - 1), hi = (w[4] + PG) & ~(PG - 1);	/* stack start, end */

	if (lo < DATA_LO || hi > 0x84900000u || hi <= lo || hi - lo > 0x40000u ||
	    ltelock_kb + (hi - lo) / 1024 > LTELOCK_STACK_KB)
		return;
	if (!syscall(SYS_mlock2, lo, hi - lo, 1 /* MLOCK_ONFAULT */)) {
		ltelock_stacks++;
		ltelock_kb += (hi - lo) / 1024;
	}
}

/* Snapshot thread stack ranges with virq_off=1, then lock pages with virq_off=0
 * so timer ticks and modem IRQs are never blocked behind up to 8 MiB of faults. */
static const char *lte_lock(void)
{
	struct { uint32_t lo, hi; } stacks[300];
	unsigned nstacks = 0, pages = 0;
	long before, after;
	int user = 0, low_mem = 0;

	if (!ltelock)
		return "off (MOCORD_LTELOCK=1)";
	if (ltelock == 2)
		return "already on";
	before = mem_available_kb();
	virq_off = 1;
	{
		uint32_t head = *(volatile uint32_t *)0x81731F7Cu, t = head;

		for (unsigned count = 0; t && count < 300; count++) {
			const uint32_t *w = (const uint32_t *)(uintptr_t)t;
			uint32_t lo = w[3] & ~(PG - 1), hi = (w[4] + PG) & ~(PG - 1);

			if (lo >= DATA_LO && hi <= 0x84900000u && hi > lo && hi - lo <= 0x40000u) {
				stacks[nstacks].lo = lo;
				stacks[nstacks].hi = hi;
				nstacks++;
			}
			t = w[42];
			if (t == head)
				break;
		}
	}
	virq_off = 0;
	deliver_pending();

	for (unsigned i = 0; i < nstacks && !low_mem; i++) {
		uint32_t lo = stacks[i].lo, hi = stacks[i].hi;
		int locked_any = 0;

		if (ltelock_kb + (hi - lo) / 1024 > LTELOCK_STACK_KB)
			continue;
		for (uint32_t p = lo; p < hi; p += PG) {
			if ((pages & 63u) == 0) {
				long avail = mem_available_kb();

				if (avail >= 0 && avail < 4096) {
					low_mem = 1;
					break;
				}
			}
			if (!mlock((void *)(uintptr_t)p, PG)) {
				ltelock_kb += PG / 1024;
				pages++;
				locked_any = 1;
			}
		}
		if (locked_any)
			ltelock_stacks++;
	}
	ltelock = 2;	/* from now on: new threads too (tx_load) */
	unsigned user_kb = 0;
	int user_atc = 0;

	/* Lock already-resident user.bin pages (startup/ATC/veneers) via mincore()
	 * without faulting new pages, capped to LTELOCK_USER_KB and a 3.5 MB
	 * MemAvailable floor. Checking after >= user_len/1024 + 4096 (~22 MB) was
	 * impossible on 42 MB RAM and always left user.bin completely unlocked. */
	if (user_len) {
		unsigned n = user_len / PG;
		unsigned char *vec = calloc(n, 1);

		if (vec && !mincore((void *)0x88000200u, user_len, vec)) {
			unsigned i = 0;

			while (i < n && user_kb < LTELOCK_USER_KB) {
				if (!(vec[i] & 1)) {
					i++;
					continue;
				}
				unsigned start = i;

				while (i < n && (vec[i] & 1) &&
				       user_kb + (i - start) * (PG / 1024) < LTELOCK_USER_KB)
					i++;
				long avail = mem_available_kb();

				if (avail >= 0 && avail < 3584)
					break;
				size_t len = (size_t)(i - start) * PG;

				if (!mlock((void *)(uintptr_t)(0x88000200u + start * PG), len)) {
					user_kb += (unsigned)(len / 1024);
					user = 1;
				}
			}
		}
		free(vec);
		after = mem_available_kb();
		if (after >= 5120 && user_len > (LTELOCK_ATC_VA - 0x88000200u)) {
			uint32_t end = 0x88000200u + user_len;

			if (end > LTELOCK_ATC_END)
				end = LTELOCK_ATC_END;
			if (end > LTELOCK_ATC_VA &&
			    !syscall(SYS_mlock2, LTELOCK_ATC_VA, end - LTELOCK_ATC_VA,
				     1 /* MLOCK_ONFAULT */)) {
				user_atc = 1;
				user = 1;
			}
		}
	}
	virq_off = 1;
	printf("  ltelock: user image %u kB locked%s, %u thread stacks locked (%u kB%s), MemAvailable %ld -> %ld kB\n",
	       user_kb, user_atc ? " (+ATC on-fault)" : "", ltelock_stacks, ltelock_kb,
	       low_mem ? ", stopped at 4 MB reserve" : "", before, mem_available_kb());
	virq_off = 0;
	deliver_pending();
	return user ? "on" : "stacks only (memory or mlock2 refused)";
}
#endif

static const char *tx_name(uint32_t thread)
{
	if (!thread)
		return "-";
	uint32_t p = *(uint32_t *)(uintptr_t)(thread + 0x28);

	return p >= CODE_VA && p < 0x888601C0u ? (const char *)(uintptr_t)p :
						 "?";
}

/* Put the next context into @uc: the thread stock chose, or the idle loop. */
static void tx_load(ucontext_t *uc)
{
	uint32_t next = TX_EXEC;
	struct txctx *c = next ? tx_slot(next) : &tx_idle;

	if (next && !c->live) {
		/* never ran: stock's stack builder left an interrupt frame
		 * (1, cpsr, r0..r12, lr, pc) at [thread + 8] */
		uint32_t *f = *(uint32_t **)(uintptr_t)(next + 8);

		if (f[0] != 1)
			die("thread %#x: unexpected first frame type %#x", next,
			    f[0]);
		for (unsigned k = 0; k < n_parked; k++)
			if (!strcmp(parked[k], tx_name(next)))
				*(uint32_t *)(uintptr_t)(next + 0x60) =
					(uint32_t)(uintptr_t)parked_entry;
		for (int i = 0; i < 13; i++)
			c->regs[i] = f[2 + i];
		c->regs[13] = (uint32_t)(uintptr_t)(f + 17);
		c->regs[14] = f[15];
		c->regs[15] = f[16] & ~1u;
		c->regs[16] = 0x10 | ((f[1] & 0x20) || (f[16] & 1) ? 0x20 : 0);
		memcpy(c->regspace, uc->uc_regspace, sizeof(c->regspace));
		c->virq = 0;
		c->live = 1;
	}
	if (next)
		(*(volatile uint32_t *)(uintptr_t)(next + 4))++; /* run count */
	TX_CUR = next;
	memcpy(&uc->uc_mcontext.arm_r0, c->regs, sizeof(c->regs));
	memcpy(uc->uc_regspace, c->regspace, sizeof(c->regspace));
	virq_off = c->virq;
	tx_now = c;
	tx_switches++;
	wd_beat();
	if (rtp) {
		c->since = rtp_now();
		fp_maybe_snapshot();
		getrusage(RUSAGE_SELF, &rtp_ru);
		rtp_cpu0 = rtp_cpu();
		rtp_emu0 = emu_n;
		rtp_printf0 = printf_n;
		rtp_printf_us0 = printf_us;
		rtp_usleep_us0 = usleep_us;
		rtp_sigs0 = rtp_sigs;
		rtp_log(EV_RUN, next, (uint32_t)(rtp_ru.ru_majflt & 0xffff));
	}
}

/* where a waiting thread stopped: its saved pc/lr and the stock return
 * addresses on its stack (only with MOCORD_WHERE set: long output) */
static void tx_where(uint32_t thread)
{
	static int want = -1;

	if (want < 0)
		want = getenv("MOCORD_WHERE") != NULL;
	if (!want)
		return;
	for (size_t i = 0; i < sizeof(tx_slots) / sizeof(tx_slots[0]); i++) {
		struct txctx *c = &tx_slots[i];
		uint32_t *sp;
		int k = 0;

		if (c->thread != thread || !c->live)
			continue;
		printf("      pc %#lx lr %#lx:", c->regs[15], c->regs[14]);
		sp = (uint32_t *)c->regs[13];
		if ((uint32_t)(uintptr_t)sp >= DATA_LO &&
		    (uint32_t)(uintptr_t)sp < 0x84000000u - 600)
			for (int j = 0; j < 140 && k < 9; j++)
				if ((sp[j] & 1) && ((sp[j] >= CODE_VA &&
						     sp[j] < 0x8158E090u) ||
						    (sp[j] >= 0x88000200u &&
						     sp[j] < 0x888601C0u))) {
					printf(" %#x", sp[j] & ~1u);
					k++;
				}
		printf("\n");
	}
}

static void on_switch(int sig, siginfo_t *si, void *ctx)
{
	(void)si;
	sw_arrived(sig);
	tx_save(ctx);
	TX_CUR = 0;
	tx_load(ctx);
}

/* stock's line table (int_hal.c): 128 entries of 28 bytes; the GIC
 * dispatcher 0x80ce6514 and registration 0x80ce6620 use the table at
 * 0x817302a4 (the parallel 0x81732290 table is only used by the GIC
 * enable/disable helpers and carries no LISR/HISR registrations) */
#define ISR_TABLE 0x817302A4u

static uint32_t stock_lisr(uint32_t line, uint32_t *index)
{
	for (uint32_t i = 0; i < 128; i++) {
		uint32_t *e = (uint32_t *)(uintptr_t)(ISR_TABLE + 28 * i);

		if (e[1] == line) {
			*index = i;
			return e[4] ? e[4] : e[6];
		}
	}
	return 0;
}

/* /dev/mocirq (ums9117-irqfwd.c): Linux hands these lines to this process */
#define MOCIRQ_IOC_SIGNAL _IOW('q', 1, int)
#define MOCIRQ_IOC_CLAIM _IOW('q', 2, int)
#define MOCIRQ_IOC_ACK _IOW('q', 3, unsigned int)
#define MOCIRQ_IOC_INDEX _IOW('q', 4, int)
#define SIG_HW (SIGRTMIN + 3)
static uint32_t fwd_line[16]; /* by the driver's bit number; 0 = none */
static uint32_t fwd_off; /* lines stock disabled: not unmasked */
static unsigned long fwd_count[16], fwd_held, fwd_held_cnt[16];

/* Line 113 (WCDMA/GPTA) readiness gate: stock initialises the GPTA/WCDMA
 * dispatch state after enabling the line.  Service it only when that state
 * and every resource callback it will dispatch are initialised; otherwise
 * keep the line masked and retry from the timer tick. */
enum l113_reason {
	L113_OK = 0,
	L113_OFF,
	L113_NO_BASE,
	L113_BAD_COUNT,
	L113_HW_FAULT,
	L113_NO_PENDING,
	L113_BAD_RESOURCE,
	L113_UNCOVERED,
	L113_NO_HANDLER,
	L113_NREASON,
};
static const char *const l113_reason_names[L113_NREASON] = {
	"ok",		 "stock_disabled", "no_wcdma_base",
	"bad_disp_count", "hw_fault",       "no_pending",
	"bad_resource",	 "uncovered",	   "no_handler",
};
static int fwd113_bit = -1, fwd113_deferred, fwd113_last_reason = -1;
static unsigned long fwd113_events, fwd113_retries, fwd113_pass,
	fwd113_block;

/* Line 115 (WCDMA sleep/RTC clock) readiness gate.  The stock handler writes
 * live AON/APB/modem registers and rejects RTC tick deltas below 2, so it is
 * only run when explicitly enabled and its live readiness words are stable at
 * the values its internal 0x80c24b78 poll requires. */
#define L115_RADIO_STATE 0x817371DCu
#define L115_STATE_PTR 0x81759008u
#define L115_STATE_EXPECT 0xE0040000u
#define L115_WCDMA_STATE 0x817420E4u
#define L115_RD_C4 0x402B00C4u
#define L115_RD_D4 0x402B00D4u

enum l115_reason {
	L115_OK = 0,
	L115_DISABLED,
	L115_STOCK_OFF,
	L115_NO_HANDLER,
	L115_BAD_PTR,
	L115_NO_STATE,
	L115_RADIO_OFF,
	L115_HW_FAULT,
	L115_NOT_READY,
	L115_BAD_DELTA,
	L115_NREASON,
};
static const char *const l115_reason_names[L115_NREASON] = {
	"ok",		  "disabled",	"stock_disabled",
	"no_handler",	  "bad_ptr",	"no_wcdma_state",
	"radio_off",	  "hw_fault",	"not_ready",
	"bad_delta",
};
static int l115_on, fwd115_bit = -1, fwd115_deferred;
static int l115_last_reason = -1;
static unsigned long l115_events, l115_pass, l115_block;
static uint32_t l115_last_rtc, l115_last_prev, l115_last_r0, l115_last_r1;
static uint32_t l115_last_us;
static uint64_t l115_next_retry_us;

static void tx_irq_report(void)
{
	printf("  interrupts serviced:");
	for (int n = 0; n < 16; n++)
		if (fwd_line[n])
			printf(" line %u: %lu%s%s;", fwd_line[n], fwd_count[n],
			       fwd_off & (1u << n) ? " (off)" : "",
			       fwd_held_cnt[n] ? " (held)" : "");
	printf(" held %lu", fwd_held);
	for (int n = 0; n < 16; n++)
		if (fwd_held_cnt[n])
			printf(" [line %u held %lu]", fwd_line[n],
			       fwd_held_cnt[n]);
	printf("; ticks %lu, switches %lu\n", tx_ticks, tx_switches);
	printf("  line113-gate: events %lu retries %lu pass %lu block %lu deferred %d reason %s\n",
	       fwd113_events, fwd113_retries, fwd113_pass, fwd113_block,
	       fwd113_deferred,
	       fwd113_last_reason >= 0 ?
		       l113_reason_names[fwd113_last_reason] :
		       "none");
	printf("  line115-gate: enabled %d events %lu pass %lu block %lu deferred %d reason %s ptr=%#x mark=%#x rtc=%#x prev=%#x r0=%#x r1=%#x us=%u\n",
	       l115_on, l115_events, l115_pass, l115_block,
	       fwd115_deferred,
	       l115_last_reason >= 0 ?
		       l115_reason_names[l115_last_reason] :
		       "none",
	       *((const volatile uint32_t *)(uintptr_t)L115_STATE_PTR),
	       *((const volatile uint32_t *)(uintptr_t)L115_RADIO_STATE),
	       l115_last_rtc, l115_last_prev, l115_last_r0, l115_last_r1,
	       l115_last_us);
	gpta_dbg_report();
}

/* Messages left in the DSP -> AP mailbox from before (the CM4 and the LTE
 * DSP keep running under Linux, earlier runs): stock's receive handler
 * stashes at most 32 messages for cores without a callback and asserts on
 * the next (mbox_phy.c:329). Pop them before the line is ours. Register use
 * as stock 0x81525088. */
static void mbox_drain(void)
{
	const uint32_t out = 0x400A8000u;
	uint32_t depth = (prd(out + 0x24, 4) & 0xff) + 1, n = 0;

	for (;;) {
		uint32_t sts = prd(out + 0x14, 4), wr = (sts >> 16) & 0xff,
			 rd = (sts >> 24) & 0xff;
		uint32_t left = wr == rd ? ((sts & 4) ? depth : 0) :
				wr > rd	 ? wr - rd :
					   depth - rd + wr;

		if (!left || n >= 512)
			break;
		pwr(out + 0x0C, 1, 4); /* next message */
		n++;
	}
	pwr(out + 0x18, (prd(out + 0x14, 4) & 0xff00) | 1,
	    4); /* interrupt status */
	printf("  mailbox: %u old messages dropped\n", n);
}

static void fwd_open(void)
{
	/* Reduced INOI port: DSP mailbox lines 68/69, 3G line 113
	 * (readiness-gated), line 115 (opt-in readiness-gated), and SIM
	 * controller lines 10/13.
	 * LTE SEC/cipher lines are omitted. */
	static const int lines[] = { 68, 69, 113, 115, 10, 13 };
	int sig = SIG_HW;

	fwd_fd = open("/dev/mocirq", O_RDWR | O_NONBLOCK);
	if (fwd_fd < 0) {
		printf("  /dev/mocirq: %s (no hardware interrupts)\n",
		       strerror(errno));
		return;
	}
	ioctl(fwd_fd, MOCIRQ_IOC_SIGNAL, &sig);
	mbox_drain();
	for (size_t i = 0; i < sizeof(lines) / sizeof(lines[0]); i++) {
		uint32_t index = 128;
		int line = lines[i], bit;

		/* claimed whether or not stock has registered a handler yet
		 * (layer-1 init does that later); an early interrupt gets
		 * stock's default handler */
		(void)index;
		/* the bit number first: a line that is already asserted fires
		 * inside the claim, and must find its entry (else the hit is
		 * dropped and the line stays masked for good) */
		bit = ioctl(fwd_fd, MOCIRQ_IOC_INDEX, &line);
		if (bit < 0 || bit > 15) {
			printf("  line %d: not in the mocirq node\n", line);
			continue;
		}
		fwd_line[bit] = line;
		if (ioctl(fwd_fd, MOCIRQ_IOC_CLAIM, &line) < 0) {
			printf("  line %d: claim failed: %s\n", line,
			       strerror(errno));
			fwd_line[bit] = 0;
			continue;
		}
		printf("  line %d claimed (bit %d)\n", line, bit);
		if (line == 113)
			fwd113_bit = bit;
		if (line == 115)
			fwd115_bit = bit;
	}
}

static void run_line(uint32_t line)
{
	uint32_t index, h = stock_lisr(line, &index);

	if (!h)
		return;
	tx_irqs++;
	if (((uint32_t (*)(uint32_t))(uintptr_t)(h | 1))(line) ==
	    LISR_WANTS_HISR)
		((void (*)(uint32_t))HISR_QUEUE)(index);
}

/* Stock's WCDMA/GPTA interrupt state (0x817420e4): FUN_80a3ee40 reads raw
 * status E00F2008/E00F2018, masks with wstate words 0/4, and dispatches every
 * pending mask through the 30-entry table 0x81742138 to resource entry
 * 0x81aaa074+idx*0x1c.  Type 1 uses +0x10 LISR / +0xc HISR, type 2 uses
 * +0x18 LISR / +0x14 HISR (the HISR runs later via FUN_80a3f01a).  Require
 * the base pointer, a valid nonzero pending set, and every matched resource's
 * type and both callbacks before running line 113; otherwise leave it masked
 * and retry from the timer tick. */
#define GPTA_DISP_STATE 0x817420E4u
#define GPTA_DISP_TABLE 0x81742138u
#define GPTA_RES_TABLE 0x81AAA074u
#define GPTA_RES_COUNT 0x40u
#define GPTA_WSTATE 0x81AABCA0u
#define GPTA_WCDMA_BASE 0xE00F2000u
#define GPTA_WCDMA_BASE_PTR 0x817420F0u
#define GPTA_WCDMA_STATUS_LO 0xE00F2008u
#define GPTA_WCDMA_STATUS_HI 0xE00F2018u

struct l113_gate {
	enum l113_reason why;
	uint32_t base;
	unsigned count;
	uint32_t raw_lo, raw_hi;
	uint32_t mask_lo, mask_hi;
	uint32_t pend_lo, pend_hi;
	uint32_t cover_lo, cover_hi;
	uint64_t match_bits;
	unsigned matched;
	uint16_t bad_idx, bad_type;
	uint32_t bad_hisr, bad_lisr;
};

static void l113_gate_eval(struct l113_gate *g)
{
	memset(g, 0, sizeof(*g));
	g->base = *(const volatile uint32_t *)(uintptr_t)GPTA_WCDMA_BASE_PTR;
	if (g->base != GPTA_WCDMA_BASE) {
		g->why = L113_NO_BASE;
		return;
	}
	g->count = *(const volatile uint8_t *)(uintptr_t)
		(GPTA_DISP_STATE + 2u);
	if (!g->count || g->count > 0x20u) {
		g->why = L113_BAD_COUNT;
		return;
	}
	if (hw_probe_r32(GPTA_WCDMA_STATUS_LO, &g->raw_lo) ||
	    hw_probe_r32(GPTA_WCDMA_STATUS_HI, &g->raw_hi)) {
		g->why = L113_HW_FAULT;
		return;
	}
	g->mask_lo = *(const volatile uint32_t *)(uintptr_t)GPTA_WSTATE;
	g->mask_hi = *(const volatile uint32_t *)(uintptr_t)
		(GPTA_WSTATE + 0x10u);
	g->pend_lo = g->raw_lo & ~g->mask_lo;
	g->pend_hi = g->raw_hi & ~g->mask_hi;
	if (!(g->pend_lo | g->pend_hi)) {
		g->why = L113_NO_PENDING;
		return;
	}
	for (unsigned i = 0; i < g->count; i++) {
		uint32_t ea = GPTA_DISP_TABLE + i * 8u;
		uint16_t idx = *(const volatile uint16_t *)(uintptr_t)
			(ea + 2u);
		uint32_t mask = *(const volatile uint32_t *)(uintptr_t)
			(ea + 4u);
		uint32_t pend = idx < 0x20u ? g->pend_lo : g->pend_hi;

		if (!(pend & mask))
			continue;
		g->matched++;
		if (idx >= GPTA_RES_COUNT) {
			g->bad_idx = idx;
			g->why = L113_BAD_RESOURCE;
			return;
		}
		g->match_bits |= (uint64_t)1u << idx;
		uint32_t r = GPTA_RES_TABLE + (uint32_t)idx * 0x1cu;
		uint16_t type = *(const volatile uint16_t *)(uintptr_t)
			(r + 6u);
		uint32_t hisr = 0, lisr = 0;

		if (type == 1) {
			hisr = *(const volatile uint32_t *)(uintptr_t)
				(r + 0xcu);
			lisr = *(const volatile uint32_t *)(uintptr_t)
				(r + 0x10u);
		} else if (type == 2) {
			hisr = *(const volatile uint32_t *)(uintptr_t)
				(r + 0x14u);
			lisr = *(const volatile uint32_t *)(uintptr_t)
				(r + 0x18u);
		}
		if (!type || !hisr || !lisr) {
			g->bad_idx = idx;
			g->bad_type = type;
			g->bad_hisr = hisr;
			g->bad_lisr = lisr;
			g->why = L113_BAD_RESOURCE;
			return;
		}
		if (idx < 0x20u)
			g->cover_lo |= mask;
		else
			g->cover_hi |= mask;
	}
	if (!g->matched) {
		g->why = L113_UNCOVERED;
		return;
	}
	if ((g->cover_lo & g->pend_lo) != g->pend_lo ||
	    (g->cover_hi & g->pend_hi) != g->pend_hi) {
		g->why = L113_UNCOVERED;
		return;
	}
	uint32_t index;
	if (!stock_lisr(113, &index)) {
		g->why = L113_NO_HANDLER;
		return;
	}
	g->why = L113_OK;
}

static void l113_gate_log(const char *what, const struct l113_gate *g)
{
	printf("  line113-gate: %s t=%llums reason=%s base=%#x count=%u raw=%#x,%#x mask=%#x,%#x pend=%#x,%#x match=%#x:%#x cover=%#x,%#x matched=%u",
	       what, (unsigned long long)(rtp_now() / 1000),
	       l113_reason_names[g->why], g->base, g->count,
	       g->raw_lo, g->raw_hi, g->mask_lo, g->mask_hi,
	       g->pend_lo, g->pend_hi,
	       (unsigned)(g->match_bits >> 32), (unsigned)g->match_bits,
	       g->cover_lo, g->cover_hi, g->matched);
	if (g->why == L113_BAD_RESOURCE)
		printf(" bad_idx=%#x bad_type=%u hisr=%#x lisr=%#x",
		       (unsigned)g->bad_idx, (unsigned)g->bad_type,
		       g->bad_hisr, g->bad_lisr);
	printf("\n");
}

static int l113_attempt(uint32_t bit, int retry)
{
	struct l113_gate g;
	unsigned int ack = 1u << bit;

	if (retry)
		fwd113_retries++;
	else
		fwd113_events++;
	if (fwd_off & ack) {
		fwd113_deferred = 1;
		fwd113_block++;
		if (fwd113_last_reason != L113_OFF) {
			printf("  line113-gate: HOLD t=%llums reason=%s\n",
			       (unsigned long long)(rtp_now() / 1000),
			       l113_reason_names[L113_OFF]);
			fwd113_last_reason = L113_OFF;
		}
		return 0;
	}
	l113_gate_eval(&g);
	if (g.why == L113_OK) {
		int log = fwd113_last_reason != L113_OK;

		fwd113_deferred = 0;
		fwd113_pass++;
		fwd113_last_reason = L113_OK;
		fwd_count[bit]++;
		if (log)
			l113_gate_log("PASS", &g);
		run_line(113);
		if (!(fwd_off & ack))
			ioctl(fwd_fd, MOCIRQ_IOC_ACK, &ack);
		return 1;
	}
	fwd113_deferred = 1;
	fwd113_block++;
	if (fwd113_last_reason != (int)g.why) {
		l113_gate_log("HOLD", &g);
		fwd113_last_reason = (int)g.why;
	}
	return 0;
}

/* Line 115 (RTC/WCDMA sleep clock) readiness gate.  Stock's handler calls
 * 0x80c25154, which writes live AON/APB/modem registers and polls:
 *   [0x402b00c4] & 0x1f == 0 and ([0x402b00d4] >> 4) & 0xf == 6
 * three times, then writes *(*0x81759008 + 0x28) and checks the 32.768 kHz
 * tick counter advanced by at least 2.  CP init radio power-on (0x80c2506a)
 * sets byte 0x817371dc+3 and FUN_810c9778 calls FUN_80d919b8 to set
 * *0x81759008 = 0xe0040000.  Require all of that live before ever running
 * the handler, and keep the line masked while any check fails. */
struct l115_gate {
	enum l115_reason why;
	uint32_t ptr, mark, base, prev, now;
	unsigned count;
	uint32_t r0[3], r1[3];
	uint32_t handler, index;
};

static void l115_gate_eval(struct l115_gate *g)
{
	uint32_t index;

	memset(g, 0, sizeof(*g));
	g->ptr = *(const volatile uint32_t *)(uintptr_t)L115_STATE_PTR;
	g->mark = *(const volatile uint32_t *)(uintptr_t)L115_RADIO_STATE;
	g->base = *(const volatile uint32_t *)(uintptr_t)GPTA_WCDMA_BASE_PTR;
	g->count = *(const volatile uint8_t *)(uintptr_t)
		(L115_WCDMA_STATE + 2u);
	g->prev = *(const volatile uint32_t *)(uintptr_t)
		(L115_WCDMA_STATE + 0x28u);
	g->now = h_hw_counter();
	if (g->ptr != L115_STATE_EXPECT) {
		g->why = L115_BAD_PTR;
		return;
	}
	if (g->base != GPTA_WCDMA_BASE || !g->count || g->count > 0x20u) {
		g->why = L115_NO_STATE;
		return;
	}
	if (((g->mark >> 24) & 0xffu) != 1u) {
		g->why = L115_RADIO_OFF;
		return;
	}
	for (int i = 0; i < 3; i++)
		if (hw_probe_r32(L115_RD_C4, &g->r0[i]) ||
		    hw_probe_r32(L115_RD_D4, &g->r1[i])) {
			g->why = L115_HW_FAULT;
			return;
		}
	if (g->r0[0] != g->r0[1] || g->r0[1] != g->r0[2] ||
	    (g->r0[0] & 0x1fu) != 0 ||
	    g->r1[0] != g->r1[1] || g->r1[1] != g->r1[2] ||
	    ((g->r1[0] >> 4) & 0xfu) != 6u) {
		g->why = L115_NOT_READY;
		return;
	}
	if (g->prev != 0xffffffffu) {
		if (g->prev < g->now) {
			if (g->now - g->prev < 2) {
				g->why = L115_BAD_DELTA;
				return;
			}
		} else if (g->prev - g->now < 2) {
			g->why = L115_BAD_DELTA;
			return;
		}
	}
	g->handler = stock_lisr(115, &index);
	g->index = index;
	if (!g->handler) {
		g->why = L115_NO_HANDLER;
		return;
	}
	g->why = L115_OK;
}

static void l115_gate_log(const char *what, const struct l115_gate *g)
{
	printf("  line115-gate: %s t=%llums reason=%s ptr=%#x mark=%#x base=%#x count=%u c4=%#x/%#x/%#x d4=%#x/%#x/%#x prev=%#x now=%#x delta=%#x idx=%#x handler=%#x\n",
	       what, (unsigned long long)(rtp_now() / 1000),
	       l115_reason_names[g->why], g->ptr, g->mark, g->base,
	       g->count, g->r0[0], g->r0[1], g->r0[2],
	       g->r1[0], g->r1[1], g->r1[2], g->prev, g->now,
	       g->now - g->prev, g->index, g->handler);
}

static int l115_attempt(uint32_t bit, int retry)
{
	struct l115_gate g;
	unsigned int ack = 1u << bit;

	if (!retry)
		l115_events++;
	if (!l115_on) {
		fwd115_deferred = 1;
		l115_block++;
		if (l115_last_reason != L115_DISABLED) {
			printf("  line115-gate: HOLD t=%llums reason=%s\n",
			       (unsigned long long)(rtp_now() / 1000),
			       l115_reason_names[L115_DISABLED]);
			l115_last_reason = L115_DISABLED;
		}
		return 0;
	}
	if (fwd_off & ack) {
		fwd115_deferred = 1;
		l115_block++;
		if (l115_last_reason != L115_STOCK_OFF) {
			printf("  line115-gate: HOLD t=%llums reason=%s\n",
			       (unsigned long long)(rtp_now() / 1000),
			       l115_reason_names[L115_STOCK_OFF]);
			l115_last_reason = L115_STOCK_OFF;
		}
		return 0;
	}
	l115_gate_eval(&g);
	l115_last_rtc = g.now;
	l115_last_prev = g.prev;
	l115_last_r0 = g.r0[0];
	l115_last_r1 = g.r1[0];
	if (g.why == L115_OK) {
		int log = l115_last_reason != L115_OK;
		uint64_t t0 = hw_timer_us();

		fwd115_deferred = 0;
		l115_pass++;
		l115_last_reason = L115_OK;
		fwd_count[bit]++;
		if (log)
			l115_gate_log("PASS", &g);
		run_line(115);
		l115_last_us = (uint32_t)(hw_timer_us() - t0);
		if (l115_last_us > 5000)
			printf("  line115-gate: SLOW t=%llums handler_us=%u\n",
			       (unsigned long long)(rtp_now() / 1000),
			       l115_last_us);
		if (!(fwd_off & ack))
			ioctl(fwd_fd, MOCIRQ_IOC_ACK, &ack);
		return 1;
	}
	fwd115_deferred = 1;
	l115_block++;
	if (l115_last_reason != (int)g.why) {
		l115_gate_log("HOLD", &g);
		l115_last_reason = (int)g.why;
	}
	return 0;
}

#if 0 /* sibling LTE security-engine polling / SIM coalescing omitted */
/* MOCORD_SECPOLL=1 (LTE mode, docs/lte.md): the LTE security engine "SEC"
 * (0x60810000, sec_phy.c) does NAS/PDCP integrity and ciphering for stock's
 * LRRC HAL. Its completion interrupt is line 54 (ISR 0x8183FA61, registered at
 * 0x817f4dfe), which is not in the mocirq node. (Measured 2026-11-15: the engine
 * does not complete even its first job, so this poll found nothing yet; the
 * integrity-protected SECURITY MODE COMPLETE never comes back and the attach
 * stops after the NAS SECURITY MODE COMMAND, docs/lte.md.) While jobs are
 * outstanding (stock's submit counter 0x81C5B6C0 != completion counter
 * 0x81C5B6C4) mocord reads the engine's interrupt status (0x60810028, bits
 * 8/6/4/2/0, acknowledged by stock's ISR through 0x6081002C) on each tick and
 * when idle, and runs stock's line-54 handler when one is set. */
#define SEC_SUBMITTED (*(volatile uint32_t *)0x81C5B6C0u)
#define SEC_COMPLETED (*(volatile uint32_t *)0x81C5B6C4u)

static void secb_copy_back(void);

static void sec_check(int from_idle)
{
	volatile uint32_t st = 0;	/* survives siglongjmp */

	if (!sec_poll || SEC_SUBMITTED == SEC_COMPLETED)
		return;
	if (!sec_regs) {
		void *m = mmap(NULL, PG, PROT_READ | PROT_WRITE, MAP_SHARED, memfd, (off_t)0x60810000u);

		if (m == MAP_FAILED) {
			printf("  sec engine: mmap: %s, polling off\n", strerror(errno));
			sec_poll = 0;
			return;
		}
		sec_regs = m;
	}
	sec_polls++;
	if (!sigsetjmp(cipher_jb, 1)) {
		cipher_probing = 1;
		st = sec_regs[0x28 / 4] & 0x155u;
	}
	cipher_probing = 0;
	if (!st)
		return;
	sec_irqs++;
	if (secb && secb_all)
		secb_copy_back();
	if (rtp)
		rtp_log(EV_IRQ, 54, st);
	if (from_idle) {
		TX_STATE++;
		virq_off = 1;
		run_line(54);
		virq_off = 0;
		TX_STATE--;
	} else {
		run_line(54);
	}
}

/* bit 0 = ThreadX timer; bit 1 + n = /dev/mocirq line n; bits 17.. = raise: */
static uint32_t raised_line[14];

/*
 * MOCORD_SIMCOAL=US (docs/lte.md): coalesce the SIM controllers' interrupts (lines
 * 10/13). A fast SIM byte stream raised line 10 about 25 times in 2 ms, and each
 * forwarded interrupt costs mocord 30..60 us plus a HISR turn: the SIM HISR held
 * the LTE threads off for 7..10 ms. Stock's SIM LISR (0x80F318CA -> 0x80F31782)
 * drains the whole RX FIFO (264 bytes) per call, so the line is serviced at
 * once but unmasked again only US microseconds later; bytes that arrived
 * meanwhile are taken in one call.
 */
static unsigned sim_held;
static uint64_t sim_last;

static void sim_coal_check(void)
{
	if (!sim_held || rtp_now() - sim_last < sim_coal_us)
		return;
	for (int n = 0; n < 16; n++)
		if (sim_held & (1u << n)) {
			unsigned int ack = 1u << n;

			if (!(fwd_off & ack))
				ioctl(fwd_fd, MOCIRQ_IOC_ACK, &ack);
		}
	sim_held = 0;
}
#endif

/* bit 0 = ThreadX timer; bit 1 + n = /dev/mocirq line n; bits 17.. = raise: */
static uint32_t raised_line[14];

static void fwd_held_log(uint32_t bit, uint32_t line)
{
	struct sigbuf b = { .fd = 1 };
	const volatile uint32_t *c =
		(const volatile uint32_t *)(uintptr_t)0x81AA9EF4u;

	sb_puts(&b, "  held hardware interrupt: line ");
	sb_u64(&b, line);
	sb_puts(&b, " bit ");
	sb_u64(&b, bit);
	sb_puts(&b, " t=");
	sb_u64(&b, rtp_now() / 1000);
	sb_puts(&b, "ms");
	static const char *const labels[] = { "w00", "w10", "msk0", "msk1" };
	static const unsigned idx[] = { 0, 4, 8, 88 };
	for (unsigned k = 0; k < 4; k++) {
		sb_putc(&b, ' ');
		sb_puts(&b, labels[k]);
		sb_putc(&b, '=');
		for (int i = 0; i < 4; i++) {
			if (i)
				sb_putc(&b, ',');
			sb_hex(&b, c[idx[k] + i], 8, 0);
		}
	}
	sb_putc(&b, '\n');
	sb_flush(&b);
}

static void tx_service(uint32_t bits)
{
	int l113_was_deferred = fwd113_deferred;
	int l115_was_deferred = fwd115_deferred;

	TX_STATE++;
	if (bits & IRQ_TICK) {
		tx_ticks++;
		((void (*)(void))TX_TICK)();
	}
	for (int n = 0; n < 16; n++)
		if ((bits & (2u << n)) && fwd_line[n]) {
			unsigned int ack = 1u << n;

			if (fwd_line[n] == 115) {
				/* RTC/WCDMA sleep clock: opt-in and only
				 * while its live readiness words and tick
				 * delta are valid; otherwise keep masked and
				 * retry from the timer tick. */
				if (!l115_attempt((uint32_t)n, 0)) {
					if (!fwd_held_cnt[n]++)
						fwd_held_log(n, fwd_line[n]);
					fwd_held++;
				}
				continue;
			}
			if (fwd_line[n] == 113) {
				/* 3G/GPTA line: service only when stock's state
				 * and all matched resource callbacks are ready;
				 * otherwise keep it masked until a timer tick
				 * retries the gate. */
				if (!l113_attempt((uint32_t)n, 0)) {
					if (!fwd_held_cnt[n]++)
						fwd_held_log(n, fwd_line[n]);
					fwd_held++;
				}
				continue;
			}

			fwd_count[n]++;
			run_line(fwd_line[n]);
			if (!(fwd_off & ack))
				ioctl(fwd_fd, MOCIRQ_IOC_ACK, &ack);
		}
	for (int n = 0; n < 14; n++)
		if (bits & (0x20000u << n))
			run_line(raised_line[n]);
	if ((bits & IRQ_TICK) && l113_was_deferred && fwd113_deferred &&
	    fwd113_bit >= 0 && fwd113_bit < 16 &&
	    fwd_line[fwd113_bit] == 113)
		l113_attempt((uint32_t)fwd113_bit, 1);
	if ((bits & IRQ_TICK) && l115_was_deferred && fwd115_deferred &&
	    l115_on && fwd115_bit >= 0 && fwd115_bit < 16 &&
	    fwd_line[fwd115_bit] == 115 &&
	    hw_timer_us() >= l115_next_retry_us) {
		l115_next_retry_us = hw_timer_us() + 10000u;
		l115_attempt((uint32_t)fwd115_bit, 1);
	}
	TX_STATE--;
}

/* stock's interrupt enable 0x80eab854 / disable 0x80eab8b8 (GIC in stock) */
static unsigned irq_ctl_logged;

static uint32_t h_irq_enable(uint32_t irq)
{
	if (irq_ctl_logged++ < 40)
		printf("  stock: interrupt line %u on\n", irq);
	for (int n = 0; n < 16; n++)
		if (fwd_line[n] == irq && (fwd_off & (1u << n))) {
			unsigned int ack = 1u << n;

			fwd_off &= ~ack;
			/* If line 113 was deferred by its readiness gate, leave
			 * it masked until the gate passes and ACKs it.  Line 115
			 * is ACKed here only when explicitly enabled and not
			 * held by its cleanup gate. */
			if (irq == 113 && fwd113_deferred)
				continue;
			if (irq == 115 && (!l115_on || fwd115_deferred))
				continue;
			ioctl(fwd_fd, MOCIRQ_IOC_ACK, &ack);
		}
	return 0;
}

static uint32_t h_irq_disable(uint32_t irq)
{
	if (irq_ctl_logged++ < 40)
		printf("  stock: interrupt line %u off\n", irq);
	for (int n = 0; n < 16; n++)
		if (fwd_line[n] == irq)
			fwd_off |= 1u << n;
	return 0;
}

/* MOCORD_RTPROF: interrupt statistics */
static uint64_t irq_since, irq_us, tick_due;
static uint32_t irq_max_us, defer_max_us, defer_hist[6], tick_late_max,
	tick_late_hist[6];
static unsigned long defer_virq, defer_hook, irq_n;

static unsigned
hist_bucket(uint32_t us) /* <100us, <500us, <1ms, <2ms, <5ms, more */
{
	return us < 100	 ? 0 :
	       us < 500	 ? 1 :
	       us < 1000 ? 2 :
	       us < 2000 ? 3 :
	       us < 5000 ? 4 :
			   5;
}

static void on_irq(int sig, siginfo_t *si, void *ctx)
{
	uint32_t bits;
	uint64_t t0 = 0;

	(void)si;
	wd_beat();
	sw_arrived(sig);
	if (rtp) {
		t0 = rtp_now();
		rtp_sigs++;
		if (!irq_since && (sig == SIG_TICK || sig == SIG_HW))
			irq_since = t0;
		if (sig == SIG_TICK && tick_due) {
			uint32_t late =
				t0 > tick_due ? (uint32_t)(t0 - tick_due) : 0;

			tick_late_hist[hist_bucket(late)]++;
			if (late > tick_late_max)
				tick_late_max = late;
			if (late > 1000)
				rtp_log(EV_TICK, late, 0);
			tick_due = 0;
		}
	}
	if (sig == SIG_TICK)
		irq_pending |= IRQ_TICK;
	if (sig == SIG_HW && fwd_fd >= 0) {
		uint32_t mask = 0;

		if (read(fwd_fd, &mask, 4) == 4)
			irq_pending |= (mask & 0xffff) << 1;
	}
	/* before txrun (stock's init runs with interrupts on) only once the
	 * hardware lines are ours */
	if ((!tx_running && fwd_fd < 0) || virq_off || in_hook) {
		if (rtp && irq_pending) {
			if (virq_off)
				defer_virq++;
			else if (in_hook)
				defer_hook++;
		}
		return; /* delivered when the lock opens */
	}
	bits = irq_pending;
	irq_pending = 0;
	if (!bits)
		return;
	virq_off = 1; /* stock handlers run with interrupts off */
	tx_service(bits);
	virq_off = 0;
	if (rtp) {
		uint64_t t1 = rtp_now();
		uint32_t d = (uint32_t)(t1 - t0),
			 w = irq_since ? (uint32_t)(t0 - irq_since) : 0;

		irq_n++;
		irq_us += d;
		if (d > irq_max_us)
			irq_max_us = d;
		defer_hist[hist_bucket(w)]++;
		if (w > defer_max_us)
			defer_max_us = w;
		if (bits & ~IRQ_TICK)
			rtp_log(EV_IRQ, bits, w << 12 | (d > 4095 ? 4095 : d));
		irq_since = 0;
		if (tx_now->since) /* the handlers' time is not the thread's */
			tx_now->since += d;
	}
	if (tx_running && TX_CUR && !TX_PREEMPT_OFF &&
	    TX_EXEC != TX_CUR) { /* preempt */
		tx_save(ctx);
		TX_CUR = 0;
		tx_load(ctx);
	}
}

/* raise:LINE  pretend the line fired (tests) */
static void tx_raise(uint32_t line)
{
	static unsigned next;

	raised_line[next % 14] = line;
	irq_pending |= 0x20000u << (next++ % 14);
	deliver_pending();
}

/* _tx_thread_system_return: runs on the thread's own stack, must stay small */
static uint32_t h_tx_sysret(void)
{
	if (!tx_running)
		return 0;
	tgkill_self(SIG_SWITCH); /* returns when this thread is chosen again */
	return 0;
}

/* the three CPSR writers 0x81244a48/68/88 and the reader 0x81244aa8 */
static uint64_t off_t0;
static uint32_t off_lr, off_max_us, off_max_lr, off_hist[6];

static uint32_t h_tx_intctl(uint32_t new_bits)
{
	uint32_t old = virq_off ? 0x80 : 0;
	uint32_t lr = hook_lr_at_depth();

	if (gpta_dbg && lr >= 0x80bf8000u && lr < 0x80bfc000u) {
		printf("  txintctl-wslp t=%u lr=%#x new=%#x old=%#x in_hook=%d virq=%d\n",
		       rtp ? (unsigned)(rtp_now() / 1000) : 0, lr, new_bits,
		       old, in_hook, virq_off);
		fflush(stdout);
	}
	wd_beat();
	if (rtp) {
		if (!old && (new_bits & 0x80)) {
			off_t0 = rtp_now();
			off_lr = ((
				const uint32_t *)(uintptr_t)hook_caller_sp)[3];
		} else if (old && !(new_bits & 0x80) && off_t0) {
			uint32_t d = (uint32_t)(rtp_now() - off_t0);

			off_hist[hist_bucket(d)]++;
			if (d > off_max_us) {
				off_max_us = d;
				off_max_lr = off_lr;
			}
			if (d > 1000)
				rtp_log(EV_INTOFF, d, off_lr);
			off_t0 = 0;
		}
	}
	virq_off = (new_bits & 0x80) != 0;
	return old; /* pending interrupts go out when the hook returns */
}

/*
 * Stock's ThreadX is tickless: its timer thread keeps a sorted list and asks
 * the hardware for one interrupt after N ms (0x80e67230), which ends in
 * TX_TICK. Time is the 1 kHz system counter 0x4023000c (0x80e684ce).
 */
static timer_t tx_timer;
static int fake_hw;

static uint32_t h_tx_timer_set(uint32_t ms)
{
	struct itimerspec its = { { 0, 0 },
				  { ms / 1000, (ms % 1000) * 1000000 } };

	if (!tx_timer) {
		struct sigevent ev = { .sigev_notify = SIGEV_SIGNAL,
				       .sigev_signo = SIG_TICK };

		if (timer_create(CLOCK_MONOTONIC, &ev, &tx_timer))
			die("timer_create: %s", strerror(errno));
	}
	if (!ms)
		its.it_value.tv_nsec = 1000;
	timer_settime(tx_timer, 0, &its, NULL);
	if (rtp)
		tick_due = rtp_now() + ms * 1000u;
	return 0;
}

/* MOCORD_RTPROF report: to stdout (the log), on a stock assert or "!rtprof" */
static void rtp_report(unsigned last_events)
{
	static const char *const hb[6] = { "<0.1", "<0.5", "<1",
					   "<2",   "<5",   ">=5" };
	struct txctx *top[24] = { 0 };
	uint64_t now;

	if (!rtp)
		return;
	now = rtp_now();
	printf("rtprof: %llu ms since start (CLOCK_MONOTONIC %llu ms then), %lu major faults, %lu switches\n",
	       (unsigned long long)now / 1000,
	       (unsigned long long)rtp_base / 1000, rtp_majflt(), tx_switches);
	for (size_t i = 0; i < sizeof(tx_slots) / sizeof(tx_slots[0]) + 1;
	     i++) {
		struct txctx *c = i < sizeof(tx_slots) / sizeof(tx_slots[0]) ?
					  &tx_slots[i] :
					  &tx_idle;

		if (!c->run_us)
			continue;
		for (int k = 0; k < 24; k++)
			if (!top[k] || c->run_us > top[k]->run_us) {
				memmove(top + k + 1, top + k,
					(23 - k) * sizeof(top[0]));
				top[k] = c;
				break;
			}
	}
	for (int k = 0; k < 24 && top[k]; k++)
		printf("rtprof:  %-22s %8llu us in %6u runs, longest %6u us (at %u ms)\n",
		       top[k]->thread ? tx_name(top[k]->thread) :
					"(mocord idle loop)",
		       (unsigned long long)top[k]->run_us, top[k]->n,
		       top[k]->max_us, top[k]->max_at / 1000);
	printf("rtprof: interrupts %lu, handlers %llu us, longest %u us; waited:",
	       irq_n, (unsigned long long)irq_us, irq_max_us);
	for (int k = 0; k < 6; k++)
		printf(" %s ms %u;", hb[k], defer_hist[k]);
	printf(" max %u us (lock %lu, hook %lu)\n", defer_max_us, defer_virq,
	       defer_hook);
	printf("rtprof: timer lateness:");
	for (int k = 0; k < 6; k++)
		printf(" %s ms %u;", hb[k], tick_late_hist[k]);
	printf(" max %u us\n", tick_late_max);
	printf("rtprof: self-signals (tgkill to handler) %u:", sw_n);
	for (int k = 0; k < 6; k++)
		printf(" %s ms %u;", hb[k], sw_hist[k]);
	printf(" max %u us\n", sw_max_us);
	printf("rtprof: idle waits overrun (1 ms asked, 3 ms or more taken): %u, max %u us\n",
	       idle_over_n, idle_over_max);
	printf("rtprof: interrupts off:");
	for (int k = 0; k < 6; k++)
		printf(" %s ms %u;", hb[k], off_hist[k]);
	printf(" max %u us from %#x\n", off_max_us, off_max_lr);
	printf("rtprof: emulated I/O %lu traps, %llu us; printf %lu lines, %llu us; unaligned %lu\n",
	       emu_n, (unsigned long long)emu_us, printf_n,
	       (unsigned long long)printf_us, unaligned_io);
	printf("rtprof: emulated I/O by stock pc:");
	for (int k = 0; k < 16; k++) {
		unsigned best = 0;

		for (unsigned i = 1; i < EMU_N; i++)
			if (emu_tab[i].n > emu_tab[best].n)
				best = i;
		if (!emu_tab[best].n)
			break;
		printf(" %#x:%u", emu_tab[best].pc, emu_tab[best].n);
		emu_tab[best].n = 0; /* (destructive: the report is the end) */
	}
	printf("\n");
	if (last_events > RTP_EV)
		last_events = RTP_EV;
	if (last_events > rtp_nev)
		last_events = rtp_nev;
	for (uint32_t i = rtp_nev - last_events; i != rtp_nev; i++) {
		uint32_t k = i % RTP_EV, a = rtp_ev[k].a, b = rtp_ev[k].b;

		switch (rtp_ev[k].kind) {
		case EV_RUN:
			printf("rtev %9u run %-20.20s majflt %u\n", rtp_ev[k].t,
			       a ? tx_name(a) : "-", b & 0xffff);
			break;
		case EV_IRQ:
			if (!a) {
				printf("rtev %9u LTE ring poll: DSP index %u, stock's %u\n",
				       rtp_ev[k].t, b >> 20, (b >> 12) & 0xff);
				break;
			}
			printf("rtev %9u irq", rtp_ev[k].t);
			for (int n = 0; n < 16; n++)
				if (a & (2u << n))
					printf(" %u", fwd_line[n]);
			printf(" waited %u us, handlers %u us\n", b >> 12,
			       b & 4095);
			break;
		case EV_INTOFF:
			printf("rtev %9u interrupts were off %u us (from %#x)\n",
			       rtp_ev[k].t, a, b);
			break;
		case EV_TICK:
			printf("rtev %9u timer %u us late\n", rtp_ev[k].t, a);
			break;
		case EV_LONG:
			printf("rtev %9u long run %-20.20s %u us\n",
			       rtp_ev[k].t, tx_name(a), b);
			break;
		case EV_LONG2:
			printf("rtev %9u   in it: %u minor + %u major faults, %u preempted + %u blocked\n",
			       rtp_ev[k].t, a >> 16, a & 0xffff, b >> 16,
			       b & 0xffff);
			break;
		case EV_LONG2 + 1:
			printf("rtev %9u   in it: %u us CPU time, ends at pc %#x\n",
			       rtp_ev[k].t, a, b);
			break;
		case 13:
			printf("rtev %9u idle ppoll(1 ms) took %u us\n",
			       rtp_ev[k].t, a);
			break;
		case 12:
			printf("rtev %9u self-signal %u took %u us from tgkill to handler\n",
			       rtp_ev[k].t, a, b);
			break;
		case EV_LONG2 + 4:
			printf("rtev %9u slow hook %#x: %u us\n", rtp_ev[k].t,
			       a, b);
			break;
		case 15:
			printf("rtev %9u iotrap slow access %#x: %u us\n",
			       rtp_ev[k].t, a, b);
			break;
		case 14:
			printf("rtev %9u   LTE DSP deep-sleep flag [0x80467C40] %#x before, %#x after\n",
			       rtp_ev[k].t, a, b);
			break;
		case EV_LONG2 + 5:
			printf("rtev %9u   called from %#x, r0 %#x\n",
			       rtp_ev[k].t, a, b);
			break;
		case EV_LONG2 + 3:
			printf("rtev %9u   in it: %u us in printf, %u us in usleep (SCI_Sleep outside a thread)\n",
			       rtp_ev[k].t, a, b);
			break;
		case EV_LONG2 + 2:
			printf("rtev %9u   in it: %u emulated I/O, %u printf, %u async signals\n",
			       rtp_ev[k].t, a >> 16, a & 0xffff, b);
			break;
		}
	}
	fflush(stdout);
}

/* Stock's ADI read 0x8102F91E (adi_phy.c): write the address to 0x28, poll
 * 0x2C, and assert when the data does not echo the address. Linux reads the
 * PMIC over the same ADI bus (watchdog feed, battery, keypad light), and a
 * kernel read between stock's two steps makes stock assert ("ANA Read",
 * seen in CHGMNG_SRV once charging ran). This one retries instead, as
 * Linux's ums9117-adi.h does; the answer is never another register's. */
static unsigned long adi_retries;
static uint32_t h_adi_read(uint32_t addr);

/* Stock's raw ANA read 0x80A9EAC2 writes the address to 0x28 and polls 0x2C
 * without the OSA lock or the hooked wrapper 0x80B46168. CHGMNG calls it
 * every couple of seconds to read the charger status. Interleaved with a
 * Linux ADI read it can leave RD_CMD busy, which makes Linux's user unlock
 * mark the ADI controller faulted; every later PMIC read then fails and a
 * pending PMIC IRQ storms forever. Route it through the same fake read. */
static unsigned long adi_raw_n;

static uint32_t h_adi_read_raw(uint32_t addr)
{
	if (fake_n && adi_raw_n++ < 16)
		printf("  adi: raw read %#x (Linux owns the PMIC) -> 0\n",
		       addr);
	return h_adi_read(addr);
}

/* Stock's RTC driver (rtc_phy.c) talks to the PMIC RTC through ADI
 * registers 0x40608200.. (time read), 0x40608210.. (time write), 0x40608220..
 * (alarm) and synchronises completed accesses through busy bits in its
 * context at 0x81734444 plus an interrupt handler (sub_80B6F456) that clears
 * the status bits. Under MOCORD_FAKE the PMIC is owned by Linux and no RTC
 * interrupt reaches stock, so model the four read/write registers from the
 * Linux clock and let rtc_wait complete the busy bits as the interrupt
 * would. Day count is days since 1980-01-01 (matching the stock converter
 * at 0x80D67DB8); seconds/minutes/hours are binary, as stock writes them. */
#define RTC_CTX_ADDR 0x81734444u
#define RTC_UNIX_1980 315532800ull

static int rtc_emu_ready;
static uint64_t rtc_base_sec;
static uint64_t rtc_base_mono_us;
static unsigned rtc_write_n, rtc_wait_n;

static uint64_t rtc_mono_us(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u;
}

static void rtc_emu_init(void)
{
	time_t now;

	if (rtc_emu_ready)
		return;
	now = time(NULL);
	rtc_base_sec = now > (time_t)RTC_UNIX_1980 ?
			       (uint64_t)now - RTC_UNIX_1980 : 0;
	rtc_base_mono_us = rtc_mono_us();
	rtc_emu_ready = 1;
}

static void rtc_emu_now(uint32_t *sec, uint32_t *min, uint32_t *hour,
			uint32_t *day)
{
	uint64_t el, e;
	uint32_t sod;

	rtc_emu_init();
	el = (rtc_mono_us() - rtc_base_mono_us) / 1000000u;
	e = rtc_base_sec + el;
	*day = (uint32_t)(e / 86400u);
	sod = (uint32_t)(e % 86400u);
	*hour = sod / 3600u;
	*min = (sod / 60u) % 60u;
	*sec = sod % 60u;
}

static int rtc_emu_read(uint32_t addr, uint32_t *val)
{
	uint32_t s, m, h, d;

	if (addr < 0x40608200u || addr > 0x4060820cu || (addr & 3))
		return 0;
	rtc_emu_now(&s, &m, &h, &d);
	switch (addr) {
	case 0x40608200u: *val = s; break;
	case 0x40608204u: *val = m; break;
	case 0x40608208u: *val = h; break;
	case 0x4060820cu: *val = d & 0xffffu; break;
	default: return 0;
	}
	return 1;
}

static int rtc_emu_write(uint32_t addr, uint32_t val)
{
	uint32_t s, m, h, d;

	if (addr < 0x40608210u || addr > 0x4060821cu || (addr & 3))
		return 0;
	rtc_emu_now(&s, &m, &h, &d);
	switch (addr) {
	case 0x40608210u: s = val & 0x3fu; break;
	case 0x40608214u: m = val & 0x3fu; break;
	case 0x40608218u: h = val & 0x1fu; break;
	case 0x4060821cu: d = val & 0xffffu; break;
	default: return 0;
	}
	rtc_base_sec = (uint64_t)d * 86400u + (uint64_t)h * 3600u +
		       (uint64_t)m * 60u + s;
	rtc_base_mono_us = rtc_mono_us();
	return 1;
}

/* Stock's RTC bus wait (0x80B6F628): block (or test) until the busy bits in
 * the RTC context clear. The stock handler clears bits from the PMIC status
 * on the RTC interrupt; with the PMIC owned by Linux no interrupt arrives,
 * so complete the pending bits here just before stock tests them. */
static uint32_t h_rtc_wait(uint32_t which, uint32_t do_wait)
{
	volatile uint32_t *ctx = (volatile uint32_t *)(uintptr_t)RTC_CTX_ADDR;
	uint32_t mask, bits;

	if (which > 1)
		return 1;
	mask = which ? 0xf000u : 0x0f00u;
	bits = *ctx & mask;
	if (!fake_n) {
		if (!do_wait)
			return bits != 0;
		for (int i = 0; i < 100; i++) {
			struct timespec ts = { 0, 20000000L };

			if (!(*ctx & mask))
				return 0;
			nanosleep(&ts, NULL);
		}
		printf("  rtc: wait %u timed out (ctx %#x)\n", which, *ctx);
		return 1;
	}
	/* Under emulation every access completes immediately, so a
	 * nonblocking status check must also see the ready state (0), not
	 * the busy bits that were pending before this call. */
	if (bits) {
		*ctx &= ~mask;
		if (rtc_wait_n++ < 8)
			printf("  rtc: wait %u completed, ctx word0 %#x\n",
			       which, *ctx);
	}
	return 0;
}

/* Under MOCORD_FAKE the Linux drivers own most of the PMIC, so stock's
 * reads see zero and writes are dropped.  The two SIM rails and the RF/PA
 * rails are controlled only by the stock CP; Linux has no regulator driver
 * for them.  These registers, plus the shared auxiliary/sequence registers
 * the stock LDO driver read-modify-writes, go to the real SC2720 under the
 * ADI user lock.  Their reads must return the live value so stock's RMW
 * preserves every other rail's bits.  Registers Linux really owns
 * (CAMIO/CAMD/CAMA/SDCORE/SDIO/USB33 control and voltage, plus the charger,
 * RTC, efuse and power-off controls) stay fake/dropped.
 *
 * Linux's spi-sprd-adi driver shares the ADI controller through the
 * REG_ADI_USER_LOCK semaphore at 0x40600224: a read returns 0 and takes
 * ownership (the read itself is the acquire), and a write of 0x5348554c
 * releases it.  Never read the lock back after releasing: that acquires it
 * again. */
static unsigned long adi_lock_err_n;

static int adi_pmic_range(uint32_t addr)
{
	return addr >= 0x40608000u && addr < 0x40609000u;
}

static int adi_pmic_rw(uint32_t addr)
{
	/* Run-118: pass the CP's RF/clock/LDO/efuse blocks through, but keep
	 * the Linux-owned PMIC interrupt/RTC/EIC/charger/FGU blocks fake so
	 * CP RMWs cannot clobber Linux's PMIC IRQ enable (0x80c8) or EIC
	 * controller (0x8280..) and cause an irq/18-spi0.0 soft-lockup storm
	 * (run-117).  The SD/USB rails also stay Linux-owned as before:
	 * vddsdcore 0xd00/0xd04, vddsdio 0xd0c/0xd10, vddusb 0xd30/0xd34.
	 * RTC 0x200..0x21c is emulated before this check. */
	if (addr >= 0x40608300u && addr < 0x40608400u)
		return 1; /* efuse controller + ldo_phy 0x380 */
	if (addr >= 0x40608600u && addr < 0x40608700u)
		return 1; /* early PMIC analog writes */
	if (addr >= 0x40608C00u && addr < 0x40608E00u) {
		switch (addr) {
		case 0x40608D00u: case 0x40608D04u: /* vddsdcore */
		case 0x40608D0Cu: case 0x40608D10u: /* vddsdio */
		case 0x40608D30u: case 0x40608D34u: /* vddusb */
			return 0;
		default:
			return 1;
		}
	}
	if (addr == 0x40608E88u)
		return 1; /* WCDMA RF init LDO/switch control */
	return 0;
}

/* Bounded per-register ADI log: first access, any value change, and any
 * failure.  This exposes the complete PMIC register traffic without
 * flooding the serial console while stock polls status registers. */
static struct {
	uint32_t addr;
	uint32_t rd_n, wr_n;
	uint32_t last_rd, last_wr;
	uint32_t log_n;
	uint8_t have_rd, have_wr;
	uint8_t last_rd_ok, last_wr_ok;
} pmic_log[160];
static unsigned pmic_log_n;
static unsigned long pmic_log_n_evt;
static uint32_t pmic_last_addr, pmic_last_val, pmic_events;
static uint8_t pmic_last_wr;

static void pmic_log_access(uint32_t addr, int wr, uint32_t val,
			    int passed, int ok)
{
	int i, slot = -1;
	int status = passed ? (ok ? 2 : 1) : 0;

	pmic_last_addr = addr;
	pmic_last_val = val;
	pmic_last_wr = wr ? 1 : 0;
	pmic_events++;

	for (i = 0; i < (int)pmic_log_n; i++) {
		if (pmic_log[i].addr == addr) {
			slot = i;
			break;
		}
	}
	if (slot < 0) {
		if (pmic_log_n >= sizeof(pmic_log) / sizeof(pmic_log[0]))
			return;
		slot = (int)pmic_log_n++;
		pmic_log[slot].addr = addr;
	}
	if (wr) {
		pmic_log[slot].wr_n++;
		if (pmic_log[slot].have_wr &&
		    pmic_log[slot].last_wr == val &&
		    pmic_log[slot].last_wr_ok == status)
			return;
		pmic_log[slot].have_wr = 1;
		pmic_log[slot].last_wr = val;
		pmic_log[slot].last_wr_ok = status;
	} else {
		pmic_log[slot].rd_n++;
		if (pmic_log[slot].have_rd &&
		    pmic_log[slot].last_rd == val &&
		    pmic_log[slot].last_rd_ok == status)
			return;
		pmic_log[slot].have_rd = 1;
		pmic_log[slot].last_rd = val;
		pmic_log[slot].last_rd_ok = status;
	}
	/* The charger status poll 0x40608408 toggles between 0 and 4 every
	 * pass; keep a few samples but do not let it hide post-boot RF/LDO
	 * traffic.  Every other register gets more than enough changes. */
	if (addr == 0x40608408u && pmic_log[slot].log_n >= 8)
		return;
	if (pmic_log[slot].log_n >= 512)
		return;
	pmic_log[slot].log_n++;
	if (pmic_log_n_evt++ >= 100000)
		return;
	printf("  pmic: %s %#x %s %#x %s (n=%u)\n",
	       wr ? "wr" : "rd", addr, wr ? "=" : "->", val,
	       passed ? (ok ? "ok" : "FAILED") : "drop",
	       wr ? pmic_log[slot].wr_n : pmic_log[slot].rd_n);
}

static int adi_user_lock(void)
{
	struct timespec ts = { 0, 50000L };
	struct timespec now, limit;

	clock_gettime(CLOCK_MONOTONIC, &limit);
	limit.tv_nsec += 30000000L; /* Linux's own ADI timeout is 3 ms */
	if (limit.tv_nsec >= 1000000000L) {
		limit.tv_sec++;
		limit.tv_nsec -= 1000000000L;
	}
	for (;;) {
		if (!prd(0x40600224u, 4))
			return 1;
		clock_gettime(CLOCK_MONOTONIC, &now);
		if (now.tv_sec > limit.tv_sec ||
		    (now.tv_sec == limit.tv_sec &&
		     now.tv_nsec >= limit.tv_nsec))
			return 0;
		nanosleep(&ts, NULL);
	}
}

static void adi_user_unlock(void)
{
	int empty = 0, idle = 0;

	for (int spin = 0; spin < 20000; spin++) {
		if (prd(0x40600030u, 4) & (1u << 10)) {
			empty = 1;
			break;
		}
	}
	for (int spin = 0; empty && spin < 20000; spin++) {
		if (!(prd(0x4060002Cu, 4) & 0x80000000u)) {
			idle = 1;
			break;
		}
	}
	if (!idle) {
		if (adi_lock_err_n++ < 8)
			printf("!! adi: unlock %s timeout, lock left held\n",
			       empty ? "read-busy" : "fifo");
		return;
	}
	if (prd(0x40600014u, 4) & (1u << 3))
		pwr(0x4060001Cu, 1u << 3, 4);
	pwr(0x40600224u, 0x5348554Cu, 4);
}

static uint32_t adi_pmic_read(uint32_t addr)
{
	uint32_t val = 0xffffu;
	int ok = 0;

	if (!adi_user_lock()) {
		if (adi_lock_err_n++ < 8)
			printf("!! adi: lock timeout reading %#x\n", addr);
		pmic_log_access(addr, 0, 0, 1, 0);
		return 0;
	}
	for (int tries = 0; tries < 50 && !ok; tries++) {
		uint32_t a = 0x80000000u;

		pwr(0x40600028u, addr, 4);
		for (int spin = 0;
		     spin < 20000 &&
		     (a = prd(0x4060002Cu, 4)) & 0x80000000u;
		     spin++)
			;
		if (!(a & 0x80000000u) &&
		    (a >> 16 & 0x7fff) == (addr >> 2 & 0x7fff)) {
			val = a & 0xffffu;
			ok = 1;
		}
	}
	adi_user_unlock();
	pmic_log_access(addr, 0, ok ? val : 0, 1, ok);
	return ok ? val : 0;
}

static uint32_t adi_pmic_write(uint32_t addr, uint32_t val)
{
	int empty = 0;

	if (!adi_user_lock()) {
		if (adi_lock_err_n++ < 8)
			printf("!! adi: lock timeout writing %#x\n", addr);
		pmic_log_access(addr, 1, val, 1, 0);
		return 0;
	}
	for (int spin = 0; spin < 20000; spin++) {
		if (prd(0x40600030u, 4) & (1u << 10)) {
			empty = 1;
			break;
		}
	}
	if (empty)
		pwr(addr, val, 4);
	adi_user_unlock();
	pmic_log_access(addr, 1, val, 1, empty);
	return empty ? 0 : 0xFFFFFFFDu;
}

/* Stock's ANA write 0x80B46092 waits for space in the ADI FIFO and stores the
 * value straight to the target PMIC/ANA register, behind Linux's back. Under
 * MOCORD_FAKE the Linux drivers own the PMIC, so drop the write (stock's
 * reads already see zero); otherwise mirror the FIFO wait and store. */
static unsigned long adi_write_n;

static uint32_t h_adi_write(uint32_t addr, uint32_t val)
{
	if (fake_n) {
		if (rtc_emu_write(addr, val)) {
			if (rtc_write_n++ < 8)
				printf("  rtc: write %#x = %#x emulated\n",
				       addr, val);
			return 0;
		}
		if (adi_pmic_rw(addr))
			return adi_pmic_write(addr, val);
		if (adi_pmic_range(addr)) {
			pmic_log_access(addr, 1, val, 0, 0);
			return 0;
		}
		if (adi_write_n++ < 32)
			printf("  adi: write %#x = %#x dropped (Linux owns the PMIC)\n",
			       addr, val);
		return 0;
	}
	for (int spin = 0; spin < 1000; spin++) {
		if (!(prd(0x40600030u, 4) & (1u << 11))) {
			pwr(addr, val, 4);
			return 0;
		}
	}
	return 0xFFFFFFFDu; /* -3, like stock's FIFO-full return */
}

/* Stock's BVD NAND read 0x80ACD44E programs the NANDC controller to DMA into
 * stock RAM addresses (e.g. 0x81935880). In mocord those are virtual
 * addresses in private anonymous memory, so the bus-master DMA writes real
 * Linux physical RAM instead (run 33: 1024 bytes of 0xff into ld-musl's
 * page cache at physical 0x81935880). Skip the controller/DMA and report
 * success: its caller 0x80ACDC32 pre-fills the buffers with 0xff and copies
 * them out, so stock gets the same blank data the DMA left behind. */
static unsigned nand_read_n;

static uint32_t h_nand_read(void)
{
	if (nand_read_n++ < 8)
		printf("  nand: BVD read DMA skipped (stock RAM aliases Linux RAM)\n");
	return 0;
}

/* Stock CP NAND page read 0x80ACD3AA (Thumb).  It programs the NANDC
 * controller to DMA pages into fixed stock RAM addresses (0x81935880 main,
 * 0x81937880 spare, 0x81937c80 status) and then copies them to the caller's
 * buffers.  Those are private virtual addresses in mocord, so the bus-master
 * DMA writes unrelated Linux physical RAM (run-92 clobbered mocord's own text
 * at physical 0x81935880).  Skip controller/DMA and serve synthetic all-zero
 * pages with zero status directly to the caller: all-zero main and OOB is
 * valid BCH12 data for zero bytes and its spare marker byte is not 0xff, so
 * stock's ECC and bad-block checks accept it.  Reproduce stock's descriptor
 * and argument checks and return 4 (d3aa's invalid-argument status) on a bad
 * call.  Stack arguments come from the hooked caller's frame:
 * entry [sp+0]=count, [1]=main out, [2]=spare out, [3]=status out, [4]=p9. */
static unsigned nand_page_n, nand_page_err_n;

static int stock_buf_ok(uint32_t a, uint32_t n)
{
	if (!a)
		return 1;
	if (n > 0x100000u)
		return 0;
	if (a >= 0x88000000u)
		return a <= 0x89000000u && n <= 0x89000000u - a;
	if (a >= 0x84100000u)
		return a <= 0x84900000u && n <= 0x84900000u - a;
	return a >= 0x80000000u && a <= 0x83FE0000u &&
	       n <= 0x83FE0000u - a;
}

static uint32_t h_nand_page_read(uint32_t desc, uint32_t param2,
				 uint32_t page, uint32_t param4)
{
	const uint32_t *sp =
		(const uint32_t *)(uintptr_t)(hook_caller_sp + 16);
	const uint32_t *lrsp = (const uint32_t *)(uintptr_t)hook_caller_sp;
	uint32_t count = sp[0], main_out = sp[1], spare_out = sp[2];
	uint32_t status_out = sp[3], param9 = sp[4];
	uint32_t nand0 = *(const volatile uint32_t *)0x80ACDE78u;
	uint32_t ident = 0, field8 = 0, align16 = 0, sp_off = 0;
	uint32_t main_sz = 0, spare_sz = 0, max_page = 0;
	uint32_t main_len, spare_len;
	int bad = 0;

	if (desc == nand0 || desc == nand0 + 0x68) {
		ident = *(const volatile uint32_t *)desc;
		field8 = *(const volatile uint32_t *)(desc + 8);
		align16 = *(const volatile uint16_t *)(desc + 0x16);
		sp_off = *(const volatile uint16_t *)(desc + 0x24);
		main_sz = *(const volatile uint16_t *)(desc + 0xc);
		spare_sz = *(const volatile uint16_t *)(desc + 0x26);
		max_page = *(const volatile uint16_t *)(desc + 0xe);
	} else {
		bad = 4;
	}
	main_len = count * main_sz;
	spare_len = count * spare_sz;
	if (!bad && (!ident || page >= max_page || count > 8))
		bad = 4;
	else if (!bad &&
		 (main_len > 0x10000u || spare_len > 0x1000u ||
		  !stock_buf_ok(main_out, main_len) ||
		  !stock_buf_ok(spare_out, spare_len) ||
		  !stock_buf_ok(status_out, count)))
		bad = 4;
	if (nand_page_n++ < 16 || (bad && nand_page_err_n++ < 16))
		printf("  nand_page%s: desc %#x id %#x f8 %#x main %u spare %u maxp %u a16 %u spo %u page %#x p4 %#x p2 %#x count %u out %#x/%#x/%#x p9 %#x lr %#x\n",
		       bad ? " BAD" : "", desc, ident, field8, main_sz,
		       spare_sz, max_page, align16, sp_off, page, param4,
		       param2, count, main_out, spare_out, status_out,
		       param9, lrsp[3]);
	if (bad)
		return (uint32_t)bad;
	if (main_out && main_len)
		safe_memset((void *)(uintptr_t)main_out, 0, main_len);
	if (spare_out && spare_len)
		safe_memset((void *)(uintptr_t)spare_out, 0, spare_len);
	if (status_out && count)
		safe_memset((void *)(uintptr_t)status_out, 0, count);
	return 0;
}

/* Stock CP BML reader 0x80B9C310 for the MMI resource partition
 * ("BML MMI Resource Partition"): (dest, offset, len), returns nonzero on
 * success.  The AP resource loader reads its sres0001 container through this
 * function (AP sub_881EB5E4 type 3).  The stock BML stack is not present under
 * Linux, so serve the real saved sres partition staged beside the mocord
 * images.  The file stays on the SD card; pread does not keep it in RAM. */
/* Stock CP's ARM LDO driver 0x81537EC4 is a dead copy; the code that actually
 * runs is the Thumb ldo_disable at 0x80DF2BBC (both print the same message;
 * run-45 hooked the ARM copy and stock still printed "LDO[14] will be turn
 * off").  After Card_SD init fails against the Linux-owned SDHCI controller
 * stock tears down the SD rails: LDO[14] (vddsdio) and LDO[31] (vddsdcore).
 * Keep those two rails powered (writes to the PMIC are dropped anyway, but
 * skipping the disable keeps stock from running the rest of its teardown). */
static uint32_t call_thumb_orig(uint32_t at, void *rehook,
				uint32_t a, uint32_t b, uint32_t c, uint32_t d);
static unsigned ldo_off_kept;

static uint32_t h_ldo_off(uint32_t id, uint32_t b, uint32_t c, uint32_t d)
{
	if (id == 14 || id == 23 || id == 31) {
		if (ldo_off_kept++ < 32)
			printf("  ldo_off: keep LDO[%u] powered (Linux/WCDMA keepalive)\n",
			       id);
		return 0;
	}
	return call_thumb_orig(0x80DF2BBCu, (void *)h_ldo_off, id, b, c, d);
}

static uint64_t call_thumb_orig64(uint32_t at, void *rehook,
				  uint32_t a, uint32_t b, uint32_t c, uint32_t d);

/* Map byte per logical card and driver state arrays (from CP literals:
 * 0x80a0e224 -> 0x8173f0dc mapbyte, 0x80a0ac10 -> 0x8173d2ca base). */
static uint32_t h_simtr_ccd2(uint32_t slot, uint32_t b, uint32_t c, uint32_t d)
{
	uint32_t lr = simtr_lr();

	if (simtr_on && simtr_n_ccd2++ < 64) {
		uint32_t map = slot < 4 ? *(volatile uint8_t *)(uintptr_t)(0x8173F0DCu + slot) : 0xff;
		uint32_t mst = slot < 4 ? *(volatile uint8_t *)(uintptr_t)(0x8173D2CAu + slot) : 0xff;
		simtr_line("ccd2", slot, map, lr, mst);
	}
	call_thumb_orig64(0x80A0CCD2u, (void *)h_simtr_ccd2, slot, b, c, d);
	return 0;
}

static uint32_t h_simtr_aafc(uint32_t slot, uint32_t param2, uint32_t c, uint32_t d)
{
	uint32_t lr = simtr_lr();

	if (simtr_on && simtr_n_aafc++ < 128) {
		uint32_t map = slot < 4 ? *(volatile uint8_t *)(uintptr_t)(0x8173F0DCu + slot) : 0xff;
		uint32_t mst = slot < 4 ? *(volatile uint8_t *)(uintptr_t)(0x8173D2CAu + slot) : 0xff;
		uint32_t st = slot < 4 ? *(volatile uint32_t *)(uintptr_t)(0x8173D3F4u + slot * 4) : 0xffffffff;
		simtr_line("aafc", slot | (param2 << 8), map | (mst << 8), lr, st);
	}
	call_thumb_orig64(0x80A0AAFCu, (void *)h_simtr_aafc, slot, param2, c, d);
	return 0;
}

static uint32_t h_simtr_aa72(uint32_t slot, uint32_t param, uint32_t c, uint32_t d)
{
	uint32_t lr = simtr_lr();

	if (simtr_on && simtr_n_aa72++ < 128)
		simtr_line("aa72", slot, param, lr, 0);
	call_thumb_orig64(0x80A0AA72u, (void *)h_simtr_aa72, slot, param, c, d);
	return 0;
}

static uint64_t h_simtr_df7e(uint32_t slot, uint32_t p2, uint32_t c, uint32_t d)
{
	uint32_t lr = simtr_lr();

	if (simtr_on && simtr_n_df7e++ < 64) {
		uint32_t map = slot < 4 ? *(volatile uint8_t *)(uintptr_t)(0x8173F0DCu + slot) : 0xff;
		simtr_line("df7e", slot, p2, lr, map);
	}
	return call_thumb_orig64(0x80A0DF7Eu, (void *)h_simtr_df7e, slot, p2, c, d);
}

static uint32_t h_simtr_dir(uint32_t arg, uint32_t b, uint32_t c, uint32_t d)
{
	uint32_t lr = simtr_lr();
	uint32_t slot = (arg >> 16) & 0xff;

	if (simtr_on && simtr_n_dir++ < 64) {
		uint32_t map = slot < 4 ? *(volatile uint8_t *)(uintptr_t)(0x8173F0DCu + slot) : 0xff;
		simtr_line("dir", slot, arg, lr, map);
	}
	return call_thumb_orig64(0x80A10130u, (void *)h_simtr_dir, arg, b, c, d);
}

/* ---- GPTA/Comanche busy-check diagnostics (MOCORD_GPTADBG=1) ---- */
static unsigned gpta_hook42_n, gpta_hookcom_n;

static int gpta_ptr_ok(uint32_t p)
{
	return p >= 0x80000000u && p + 8u <= 0x83FE0000u;
}

static void gpta_dump_handle(const char *tag, uint32_t h, unsigned maxent)
{
	const volatile uint8_t *p;
	unsigned start, count, active = 0;
	uint16_t magic;

	if (!h) {
		printf("  gpta-dbg: %s NULL\n", tag);
		return;
	}
	if (!gpta_ptr_ok(h)) {
		printf("  gpta-dbg: %s %#x (unreadable)\n", tag, h);
		return;
	}
	p = (const volatile uint8_t *)(uintptr_t)h;
	magic = (uint16_t)(p[6] | (p[7] << 8));
	printf("  gpta-dbg: %s h=%#x bytes %02x %02x %02x %02x %02x %02x %02x %02x magic=%04x\n",
	       tag, h, p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7],
	       magic);
	if (magic != 0x6666)
		return;
	start = p[1];
	count = p[2];
	if (!count || count > 256 || start > 256 - count) {
		printf("    slice start=%u count=%u out of range\n", start,
		       count);
		return;
	}
	for (unsigned i = 0; i < count; i++) {
		uint32_t ea = 0x81AAA874u + (start + i) * 0x14u;
		const volatile uint8_t *e =
			(const volatile uint8_t *)(uintptr_t)ea;
		uint16_t w0 = (uint16_t)(e[0] | (e[1] << 8));
		uint32_t w1 = (uint32_t)e[4] | ((uint32_t)e[5] << 8) |
			      ((uint32_t)e[6] << 16) |
			      ((uint32_t)e[7] << 24);
		uint32_t w2 = (uint32_t)e[8] | ((uint32_t)e[9] << 8) |
			      ((uint32_t)e[10] << 16) |
			      ((uint32_t)e[11] << 24);
		uint32_t w3 = (uint32_t)e[12] | ((uint32_t)e[13] << 8) |
			      ((uint32_t)e[14] << 16) |
			      ((uint32_t)e[15] << 24);
		uint32_t w4 = (uint32_t)e[16] | ((uint32_t)e[17] << 8) |
			      ((uint32_t)e[18] << 16) |
			      ((uint32_t)e[19] << 24);

		if (!e[2] && !e[3])
			continue;
		if (active < maxent)
			printf("    tbl[%u]: f2=%u f3=%u w0=%04x w1=%#x w2=%#x w3=%#x w4=%#x\n",
			       start + i, e[2], e[3], w0, w1, w2, w3, w4);
		active++;
	}
	if (active)
		printf("    table active entries: %u/%u\n", active, count);
}

static void snap_mem_row(const char *name, uint32_t a, unsigned words)
{
	struct sigbuf b = { .fd = 1 };
	const volatile uint32_t *p = (const volatile uint32_t *)(uintptr_t)a;

	sb_puts(&b, "    ");
	sb_puts(&b, name);
	sb_puts(&b, " @");
	sb_hex(&b, a, 8, 0);
	sb_putc(&b, ':');
	for (unsigned i = 0; i < words; i++) {
		sb_putc(&b, ' ');
		sb_hex(&b, p[i], 8, 0);
	}
	sb_putc(&b, '\n');
	sb_flush(&b);
}

static void snap_hw_row(const char *name, uint32_t a, unsigned words)
{
	struct sigbuf b = { .fd = 1 };

	sb_puts(&b, "    ");
	sb_puts(&b, name);
	sb_puts(&b, " @");
	sb_hex(&b, a, 8, 0);
	sb_putc(&b, ':');
	for (unsigned i = 0; i < words; i++) {
		uint32_t v;

		sb_putc(&b, ' ');
		if (hw_probe_r32(a + 4 * i, &v) == 0)
			sb_hex(&b, v, 8, 0);
		else
			sb_puts(&b, "--------");
	}
	sb_putc(&b, '\n');
	sb_flush(&b);
}

static unsigned gpta_snap_n;

static void gpta_dbg_snapshot(const char *tag)
{
	unsigned n = gpta_snap_n++;

	if (!gpta_dbg || n >= 48)
		return;
	printf("  gpta-snap#%u: %s t=%llums\n", n, tag,
	       (unsigned long long)(rtp_now() / 1000));
	snap_mem_row("cache0", 0x81AA9EF4u, 16);
	snap_mem_row("cache1", 0x81AA9EF4u + 0x150u, 12);
	snap_mem_row("wstate", 0x81AABCA0u, 20);
	snap_hw_row("gpta-ctl", 0xE0010000u, 4);
	snap_hw_row("gpta-act", 0xE0010010u, 4);
	snap_hw_row("gpta-msk", 0xE0010020u, 4);
	snap_hw_row("gpta-raw", 0xE0010030u, 4);
	snap_hw_row("gpta1-ctl", 0xE0010150u, 4);
	snap_hw_row("gpta1-msk", 0xE0010160u, 4);
	snap_hw_row("gpta1-raw", 0xE0010170u, 4);
	snap_hw_row("wcdma", 0xE00F2000u, 8);
}

static uint32_t h_gpta_dbg_42dd2(uint32_t h, uint32_t arg2, uint32_t c,
				 uint32_t d)
{
	unsigned n = gpta_hook42_n++;
	uint32_t r;

	if (gpta_dbg && n < 120) {
		printf("  gpta-dbg: 42dd2#%u h=%#x arg2=%#x\n", n, h, arg2);
		gpta_dump_handle("handle", h, 8);
		gpta_dbg_snapshot("42dd2-in");
	}
	r = call_thumb_orig(0x80A42DD2u, (void *)h_gpta_dbg_42dd2, h, arg2,
			    c, d);
	if (gpta_dbg && n < 120) {
		uint32_t cached =
			*(volatile uint32_t *)(uintptr_t)0x81AA9EFCu;

		printf("  gpta-dbg: 42dd2#%u -> %u cached_hw=%#x\n", n, r,
		       cached);
		gpta_dump_handle("handle after", h, 8);
		gpta_dbg_snapshot("42dd2-out");
	}
	return r;
}

static uint32_t h_gpta_dbg_comanche(uint32_t r0, uint32_t r1, uint32_t r2,
				    uint32_t r3)
{
	unsigned n = gpta_hookcom_n++;
	uint32_t p0, p1, p2, ret;

	if (gpta_dbg && n < 80) {
		p0 = *(volatile uint32_t *)(uintptr_t)0x817577D4u;
		p1 = *(volatile uint32_t *)(uintptr_t)0x817577D8u;
		p2 = *(volatile uint32_t *)(uintptr_t)0x817577DCu;
		printf("  gpta-dbg: comanche#%u action=%u r0=%#x r1=%#x ptrs=%#x %#x %#x\n",
		       n, r2, r0, r1, p0, p1, p2);
		gpta_dump_handle("h0", p0, 4);
		gpta_dump_handle("h1", p1, 4);
		gpta_dump_handle("h2", p2, 4);
		gpta_dbg_snapshot("comanche-in");
	}
	ret = call_thumb_orig(0x810B728Au, (void *)h_gpta_dbg_comanche, r0,
			      r1, r2, r3);
	if (gpta_dbg && n < 80) {
		p0 = *(volatile uint32_t *)(uintptr_t)0x817577D4u;
		p1 = *(volatile uint32_t *)(uintptr_t)0x817577D8u;
		p2 = *(volatile uint32_t *)(uintptr_t)0x817577DCu;
		printf("  gpta-dbg: comanche#%u returned %#x ptrs=%#x %#x %#x\n",
		       n, ret, p0, p1, p2);
		gpta_dump_handle("h0 after", p0, 4);
		gpta_dump_handle("h1 after", p1, 4);
		gpta_dump_handle("h2 after", p2, 4);
		gpta_dbg_snapshot("comanche-out");
	}
	return ret;
}

static int sres_fd = -1;
static unsigned sres_reads, sres_errors;

static uint32_t h_bml_read(uint32_t dest, uint32_t offset, uint32_t len)
{
	char path[512];
	ssize_t n;

	if (sres_fd < 0) {
		const char *e = getenv("MOCORD_SRES");

		if (e && *e)
			snprintf(path, sizeof(path), "%s", e);
		else
			snprintf(path, sizeof(path), "%s/sres.bin", dir);
		sres_fd = open(path, O_RDONLY);
		if (sres_fd < 0) {
			printf("!! bml_read: cannot open %s: %s\n", path,
			       strerror(errno));
			return 0;
		}
		printf("  bml_read: serving sres from %s\n", path);
	}
	if (!len)
		return 1;
	if (!dest)
		return 0;
	n = pread(sres_fd, (void *)(uintptr_t)dest, len, offset);
	if (sres_reads++ < 24 || n != (ssize_t)len)
		printf("  bml_read(%#x, %#x, %#x) -> %zd%s\n", dest, offset,
		       len, n, n == (ssize_t)len ? "" : " FAILED");
	if (n != (ssize_t)len) {
		if (sres_errors++ < 16)
			printf("!! bml_read failed at offset %#x len %#x\n",
			       offset, len);
		return 0;
	}
	return 1;
}

/* Stock's WCDMA GPTA wrapper (drv_bb_gptm_act_wcdma.c) calls this no-arg
 * helper after every GPTA register update; it polls GPTA status via
 * 0xE0010008 (at *0x81742100 + 8) and caches it at 0x81aa9efc. The stock
 * loop costs eight emulated-I/O SIGSEGV traps per call and runs 192 times
 * during WCDMA init, holding the TX critical section for ~30 ms and
 * tripping the 4.6 ms GSM DSP deadline. Do the same reads through the fast
 * /dev/mem alias instead. */
static uint32_t gpta_hw_read32(uint32_t addr)
{
	if (addr >= 0xC0000000u)
		return prd(addr, 4);
	return *(volatile uint32_t *)(uintptr_t)addr;
}

static uint32_t h_gpta_wait_ready(uint32_t a, uint32_t b, uint32_t c,
				  uint32_t d)
{
	volatile uint32_t *cache =
		(volatile uint32_t *)(uintptr_t)0x81aa9ef4u;
	volatile uint32_t *basep =
		(volatile uint32_t *)(uintptr_t)0x81742100u;
	uint32_t mask =
		*(volatile uint32_t *)(uintptr_t)(0x817424e8u + 4);
	uint32_t status = 0;
	unsigned long n = 0;
	int warned = 0;

	(void)a; (void)b; (void)c; (void)d;
	for (int i = 0; i < 2; i++) {
		uint32_t base = *basep;

		status = gpta_hw_read32(base + 8);
		cache[2] = status;
	}
	for (;;) {
		uint32_t base = *basep;

		status = gpta_hw_read32(base + 8);
		cache[2] = status;
		if (!(status & mask))
			break;
		cache[2] = gpta_hw_read32(base + 8);
		n++;
		if (!warned && n >= 50000u) {
			warned = 1;
			printf("  gpta-wait: base=%#x status=%#x mask=%#x busy at 50k\n",
			       base, status, mask);
		}
		if (n >= 5000000u) {
			printf("  gpta-wait: timeout base=%#x status=%#x mask=%#x lr=%#x\n",
			       base, status, mask, hook_lr_at_depth());
			break;
		}
	}
	for (int i = 0; i < 5; i++) {
		uint32_t base = *basep;

		cache[2] = gpta_hw_read32(base + 8);
	}
	return 0;
}

/* Run-108 diagnostics: high-level WCDMA/WRRC callback traffic and the
 * stock work-mode decision.  The WL1C API callback dispatches on the
 * message type at [r0]; log the first calls and their first words so a
 * missing cell-search response or an unhandled callback type is visible. */
static unsigned wrcc_cb_n, workmode_n, rftemp_n;

static uint32_t h_wrcc_cb(uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
	unsigned n = wrcc_cb_n++;
	uint32_t w0 = 0, w1 = 0, w2 = 0, w3 = 0;

	if (gpta_dbg && n < 200 && a >= 0x80000000u && a < 0x88000000u) {
		const volatile uint32_t *m = (const volatile uint32_t *)(uintptr_t)a;

		w0 = m[0]; w1 = m[1]; w2 = m[2]; w3 = m[3];
		printf("  wrcc-cb#%u ptr=%#x b=%#x id=%u w=%08x %08x %08x %08x\n",
		       n, a, b, w0, w0, w1, w2, w3);
	}
	return call_thumb_orig(0x80DD911EU, (void *)h_wrcc_cb, a, b, c, d);
}

static uint32_t h_workmode_set(uint32_t v, uint32_t b, uint32_t c, uint32_t d)
{
	unsigned n = workmode_n++;
	uint32_t lr = ((const uint32_t *)(uintptr_t)hook_caller_sp)[3];

	if (gpta_dbg && n < 64)
		printf("  workmode-set#%u -> %u lr=%#x\n", n, v, lr);
	return call_thumb_orig(0x8106B034U, (void *)h_workmode_set, v, b, c, d);
}

/* Run-122 diagnostics: search-result timing and search-context lifecycle.
 * The WCDMA searcher hardware completes ~25 ms after the trigger, while the
 * stock reader polls the result block after ~7 ms and again at ~20 ms.  A
 * short stock-thread sleep before the reader makes that race deterministic. */
static unsigned srch_result_n, srch_reset_n, srch_init_n, srch_store_n;
static unsigned srch_step_n, srch_eval_n, srch_start_n, srch_req_n;
static unsigned srch_msg_n, srch_wrap5a_n, srch_wrap5b_n, srch_wrap5c_n;
static unsigned srch_disp_n, srch_iram_eval_n, srch_proc407a_n, srch_proc4012_n;
static volatile unsigned srch_bank_msg_n;
static int dc6_skip_reset;
static volatile uint32_t srch_start_seq, srch_start_ms, srch_done_seq;
static unsigned srch_svc_n;

static void srch_ctx_log(const char *tag, unsigned n, uint32_t a,
			 uint32_t b, uint32_t c, uint32_t d)
{
	volatile uint32_t *ctx = (volatile uint32_t *)(uintptr_t)0x81a0b9d0u;

	if (!gpta_dbg || n >= 512)
		return;
	printf("  %s#%u t=%u a=%#x b=%#x c=%#x d=%#x lr=%#x ctx=%08x %08x %08x %08x %08x %08x %08x %08x\n",
	       tag, n, rtp ? (unsigned)(rtp_now() / 1000) : 0, a, b, c, d,
	       hook_lr_at_depth(), ctx[0], ctx[1], ctx[2], ctx[3], ctx[4],
	       ctx[5], ctx[6], ctx[7]);
}

static uint32_t h_srch_step(uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
	unsigned n = srch_step_n++;

	srch_ctx_log("srch-step", n, a, b, c, d);
	return call_thumb_orig(0x80C95774u, (void *)h_srch_step, a, b, c, d);
}

static uint32_t h_srch_eval(uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
	unsigned n = srch_eval_n++;

	srch_ctx_log("srch-eval", n, a, b, c, d);
	return call_thumb_orig(0x80C6F2DAu, (void *)h_srch_eval, a, b, c, d);
}

static uint32_t h_srch_start(uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
	unsigned n = srch_start_n++;
	uint32_t r;

	srch_ctx_log("srch-start", n, a, b, c, d);
	r = call_thumb_orig(0x80C9401Cu, (void *)h_srch_start, a, b, c, d);
	/* Run-129: the stock flow only invokes the search-result step once per
	 * WRCC request, so stage 2/3 results are never read.  Record every
	 * issued command and let the search service thread call the stock
	 * result step after the hardware has filled the result block. */
	srch_start_ms = mono_ms();
	srch_start_seq++;
	return r;
}

static uint32_t h_srch_req(uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
	unsigned n = srch_req_n++;

	srch_ctx_log("srch-req", n, a, b, c, d);
	return call_thumb_orig(0x80C68D32u, (void *)h_srch_req, a, b, c, d);
}

static uint32_t h_srch_result(uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
	unsigned n = srch_result_n++;

	uint64_t t0;
	uint32_t r;
	sigset_t block, old;

	if (gpta_dbg && n < 128)
		printf("  srch-result#%u t=%u wait<=30ms a=%#x b=%#x lr=%#x\n",
		       n, rtp ? (unsigned)(rtp_now() / 1000) : 0, a, b,
		       hook_lr_at_depth());
	/* Run-127: keep the result read from being preempted by a task switch
	 * or interrupt while the hardware fills the block.
	 * Run-136: the search service already waits 35 ms after srch-start, so
	 * only wait for the remainder of the ~30 ms hardware-fill window when
	 * this result read is entered early.  A full 30 ms spin on every stage
	 * blocked the DSP interrupt for ~270 ms across the run-135 scan burst
	 * and tripped dspintisr.c:0x24b. */
	sigemptyset(&block);
	sigaddset(&block, SIG_SWITCH);
	sigaddset(&block, SIG_IRQ);
	sigaddset(&block, SIG_TICK);
	sigaddset(&block, SIG_HW);
	sigprocmask(SIG_BLOCK, &block, &old);
	t0 = rtp_now();
	while (srch_start_ms &&
	       (uint32_t)(mono_ms() - srch_start_ms) < 30u &&
	       rtp_now() - t0 < 35000u)
		;
	r = call_thumb_orig(0x80CA5CE6u, (void *)h_srch_result, a, b, c, d);
	sigprocmask(SIG_SETMASK, &old, NULL);
	return r;
}

static uint32_t h_srch_reset(uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
	unsigned n = srch_reset_n++;

	if (dc6_skip_reset) {
		if (gpta_dbg && n < 128)
			printf("  srch-reset#%u t=%u card=%u skipped (dc6 type2)\n",
			       n, rtp ? (unsigned)(rtp_now() / 1000) : 0, a);
		return 0;
	}
	if (gpta_dbg && n < 128) {
		int d = in_hook;
		uint32_t sp = (d > 0 && d < HOOK_DEPTH_MAX) ?
				      hook_frame_sp[d] : hook_caller_sp;

		printf("  srch-reset#%u t=%u card=%u lr=%#x d=%d sp=%#x",
		       n, rtp ? (unsigned)(rtp_now() / 1000) : 0, a,
		       hook_lr_at_depth(), d, sp);
		if (sp >= 0x80000000u && sp < 0x84000000u) {
			const uint32_t *w = (const uint32_t *)(uintptr_t)sp;

			printf(" r4..r6=%08x %08x %08x", w[0], w[1], w[2]);
			if (n < 64) {
				int k = 0;

				printf(" stack:");
				for (int i = 4; i < 96 && k < 12; i++) {
					uint32_t v = w[i];

					if ((v & 1) && v >= 0x80a06000u &&
					    v < 0x8158e090u) {
						printf(" %#x", v & ~1u);
						k++;
					}
				}
			}
		}
		putchar('\n');
	}
	return call_thumb_orig(0x80C62978u, (void *)h_srch_reset, a, b, c, d);
}

static uint32_t h_srch_init(uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
	unsigned n = srch_init_n++;

	if (gpta_dbg && n < 128)
		printf("  srch-init#%u t=%u a=%#x b=%#x c=%#x d=%#x lr=%#x\n", n,
		       rtp ? (unsigned)(rtp_now() / 1000) : 0, a, b, c, d,
		       hook_lr_at_depth());
	return call_thumb_orig(0x80C627EEu, (void *)h_srch_init, a, b, c, d);
}

static uint32_t h_srch_store(uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
	unsigned n = srch_store_n++;

	if (gpta_dbg && n < 128) {
		printf("  srch-store#%u t=%u card=%u src=%#x lr=%#x", n,
		       rtp ? (unsigned)(rtp_now() / 1000) : 0, a, b,
		       hook_lr_at_depth());
		if (b >= 0x80000000u && b < 0xa0000000u && !(b & 3u)) {
			const uint32_t *w = (const uint32_t *)(uintptr_t)b;

			printf(" data=%08x %08x %08x %08x %08x %08x",
			       w[0], w[1], w[2], w[3], w[4], w[5]);
		}
		putchar('\n');
	}
	return call_thumb_orig(0x80C970AAu, (void *)h_srch_store, a, b, c, d);
}

static unsigned m_c42_n, m_dc6_n, m_f88_n, m_710_n;
static uint32_t h_m_c42(uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
	unsigned n = m_c42_n++;

	if (gpta_dbg && n < 128)
		printf("  mark-c42#%u t=%u lr=%#x\n", n,
		       rtp ? (unsigned)(rtp_now() / 1000) : 0, hook_lr_at_depth());
	return call_thumb_orig(0x80C6425Au, (void *)h_m_c42, a, b, c, d);
}
static uint32_t h_m_dc6(uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
	unsigned n = m_dc6_n++;
	uint32_t r;
	int type2 = 0, save = dc6_skip_reset;

	if (a >= 0x80000000u && a < 0x88000000u && !(a & 3u)) {
		const volatile uint32_t *w =
			(const volatile uint32_t *)(uintptr_t)a;

		type2 = (w[1] & 0xffff) == 2 && w[7] == 4;
		if (gpta_dbg && n < 128)
			printf("  mark-dc6#%u t=%u lr=%#x msg=%04x %04x %04x %04x %08x %08x %08x %08x %08x\n",
			       n, rtp ? (unsigned)(rtp_now() / 1000) : 0,
			       hook_lr_at_depth(), w[0] & 0xffff,
			       w[1] & 0xffff, w[1] >> 16, w[0] >> 16,
			       w[4], w[5], w[6], w[7], w[8]);
	} else if (gpta_dbg && n < 128) {
		printf("  mark-dc6#%u t=%u lr=%#x a=%#x\n", n,
		       rtp ? (unsigned)(rtp_now() / 1000) : 0,
		       hook_lr_at_depth(), a);
	}
	if (type2)
		dc6_skip_reset = 1;
	r = call_thumb_orig(0x80D90DC6u, (void *)h_m_dc6, a, b, c, d);
	dc6_skip_reset = save;
	return r;
}
static uint32_t h_m_f88(uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
	unsigned n = m_f88_n++;

	if (gpta_dbg && n < 128)
		printf("  mark-f88#%u t=%u lr=%#x\n", n,
		       rtp ? (unsigned)(rtp_now() / 1000) : 0, hook_lr_at_depth());
	return call_thumb_orig(0x80D90F88u, (void *)h_m_f88, a, b, c, d);
}
static uint32_t h_m_710(uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
	unsigned n = m_710_n++;

	if (gpta_dbg && n < 128)
		printf("  mark-710#%u t=%u lr=%#x\n", n,
		       rtp ? (unsigned)(rtp_now() / 1000) : 0, hook_lr_at_depth());
	return call_thumb_orig(0x80D09710u, (void *)h_m_710, a, b, c, d);
}

static unsigned iram_req_n, iram_cfg_n, iram_b0_n, iram_b1_n, iram_b2_n, iram_b3_n, iram_b4_n;
static volatile uint32_t iram_req_seq, iram_req_ms, iram_req_mask;
static volatile unsigned iram_eval_at_req;

static uint32_t h_iram_req(uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
	unsigned n = iram_req_n++;

	iram_req_mask = a;
	iram_req_ms = mono_ms();
	iram_eval_at_req = srch_iram_eval_n;
	iram_req_seq++;
	if (gpta_dbg && n < 64) {
		const volatile uint32_t *tbl =
			(const volatile uint32_t *)(uintptr_t)0x81a720bcu;

		printf("  iram-req#%u t=%u r0=%#x r1=%#x r2=%#x r3=%#x lr=%#x state0=%08x act18=%08x flags0=%08x flags1=%08x\n",
		       n, rtp ? (unsigned)(rtp_now() / 1000) : 0, a, b, c, d,
		       hook_lr_at_depth(), tbl[0], tbl[6],
		       *(const volatile uint32_t *)(uintptr_t)0x81a667d8u,
		       *(const volatile uint32_t *)(uintptr_t)0x81a667dcu);
	}
	return call_thumb_orig(0x80C941ECu, (void *)h_iram_req, a, b, c, d);
}

static uint32_t h_iram_cfg(uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
	unsigned n = iram_cfg_n++;

	if (gpta_dbg && n < 64) {
		printf("  iram-cfg#%u t=%u r0=%#x r1=%#x r2=%#x lr=%#x",
		       n, rtp ? (unsigned)(rtp_now() / 1000) : 0, a, b, c,
		       hook_lr_at_depth());
		if (a >= 0x80000000u && a < 0x88000000u && !(a & 1u))
			printf(" p1=%04x %04x %04x %04x",
			       *(const volatile uint16_t *)(uintptr_t)a,
			       *(const volatile uint16_t *)(uintptr_t)(a + 2),
			       *(const volatile uint16_t *)(uintptr_t)(a + 4),
			       *(const volatile uint16_t *)(uintptr_t)(a + 6));
		if (b >= 0x80000000u && b < 0xa0000000u) {
			const volatile uint8_t *q = (const volatile uint8_t *)(uintptr_t)b;

			printf(" p2=");
			for (int i = 0; i < 32; i++)
				printf("%02x", q[i]);
		}
		if (c >= 0x80000000u && c < 0x88000000u && !(c & 3u))
			printf(" p3=%08x %08x f=%08x %08x %08x %08x",
			       *(const volatile uint32_t *)(uintptr_t)c,
			       *(const volatile uint32_t *)(uintptr_t)(c + 4),
			       *(const volatile uint32_t *)(uintptr_t)(c + 8),
			       *(const volatile uint32_t *)(uintptr_t)(c + 0x50),
			       *(const volatile uint32_t *)(uintptr_t)(c + 0x98),
			       *(const volatile uint32_t *)(uintptr_t)(c + 0xe0));
		putchar('\n');
	}
	return call_thumb_orig(0x80DC46ECu, (void *)h_iram_cfg, a, b, c, d);
}

#define DEF_IRAM_BANK_HOOK(tag, addr) \
static uint32_t h_iram_##tag(uint32_t a, uint32_t b, uint32_t c, uint32_t d) \
{ \
	unsigned n = iram_##tag##_n++; \
	if (gpta_dbg && n < 64) \
		printf("  iram-" #tag "#%u t=%u r0=%#x r1=%#x r2=%#x lr=%#x\n", \
		       n, rtp ? (unsigned)(rtp_now() / 1000) : 0, a, b, c, \
		       hook_lr_at_depth()); \
	return call_thumb_orig(addr##u, (void *)h_iram_##tag, a, b, c, d); \
}
DEF_IRAM_BANK_HOOK(b0, 0x80DC52CC)
DEF_IRAM_BANK_HOOK(b1, 0x80DC5398)
DEF_IRAM_BANK_HOOK(b2, 0x80DC5462)
DEF_IRAM_BANK_HOOK(b3, 0x80DC552C)
DEF_IRAM_BANK_HOOK(b4, 0x80DC5648)

/* Run-135 diagnostics: trace pending-result flag bit writes (0x81a667d8/0x81a667dc)
 * to explain why the 5b/5c bank-completion wrapper can take its early-return
 * path even though the IRAM bank request was issued. */
static unsigned flag_set_n;
static uint32_t h_flag_set(uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
	uint32_t card = c;
	uint32_t lr = hook_lr_at_depth();
	uint32_t before = card < 2 ?
		*(volatile uint32_t *)(uintptr_t)(0x81a667d0u + card * 4u + 8u) : 0;
	unsigned n = flag_set_n++;
	uint32_t r = call_thumb_orig(0x80C925E2u, (void *)h_flag_set,
				     a, b, c, d);
	uint32_t after = card < 2 ?
		*(volatile uint32_t *)(uintptr_t)(0x81a667d0u + card * 4u + 8u) : 0;

	if (gpta_dbg && n < 1024 &&
	    (b == 3 || b == 15 || b == 0xa || b == 0xd || b == 0x11 ||
	     before != after))
		printf("  flag-set#%u t=%u set=%u bit=%u card=%u %08x->%08x lr=%#x\n",
		       n, rtp ? (unsigned)(rtp_now() / 1000) : 0, a, b, card,
		       before, after, lr);
	return r;
}

/* Run-139 diagnostics: trace the WCDMA-sleep path that precedes the
 * post-LDO[23] guest freeze, and allow the watchdog to snapshot it. */
static unsigned wslp_n;
static uint32_t h_wslp_main(uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
	unsigned n = wslp_n++;
	uint32_t t = rtp ? (unsigned)(rtp_now() / 1000) : 0;
	uint32_t r;

	printf("  wslp-main#%u enter t=%u a=%#x b=%#x lr=%#x in_hook=%d virq=%d\n",
	       n, t, a, b, hook_lr_at_depth(), in_hook, virq_off);
	fflush(stdout);
	if (t > 20000u) {
		printf("  wslp-main#%u skip t=%u (avoid post-sleep guest freeze)\n",
		       n, t);
		fflush(stdout);
		return 0;
	}
	r = call_thumb_orig(0x80BF86C2u, (void *)h_wslp_main, a, b, c, d);
	printf("  wslp-main#%u exit t=%u r=%#x in_hook=%d virq=%d\n",
	       n, rtp ? (unsigned)(rtp_now() / 1000) : 0, r, in_hook, virq_off);
	fflush(stdout);
	return r;
}

#define DEF_WSLP_HOOK(tag, addr) \
static unsigned wslp_##tag##_n; \
static uint32_t h_wslp_##tag(uint32_t a, uint32_t b, uint32_t c, uint32_t d) \
{ \
	unsigned n = wslp_##tag##_n++; \
	uint32_t r; \
	if (gpta_dbg && n < 64) { \
		printf("  wslp-%s#%u enter t=%u a=%#x lr=%#x in_hook=%d virq=%d\n", \
		       #tag, n, rtp ? (unsigned)(rtp_now() / 1000) : 0, a, \
		       hook_lr_at_depth(), in_hook, virq_off); \
		fflush(stdout); \
	} \
	r = call_thumb_orig(addr##u, (void *)h_wslp_##tag, a, b, c, d); \
	if (gpta_dbg && n < 64) { \
		printf("  wslp-%s#%u exit t=%u r=%#x in_hook=%d virq=%d\n", \
		       #tag, n, rtp ? (unsigned)(rtp_now() / 1000) : 0, r, \
		       in_hook, virq_off); \
		fflush(stdout); \
	} \
	return r; \
}
DEF_WSLP_HOOK(8296, 0x80BF8296)
DEF_WSLP_HOOK(83ca, 0x80BF83CA)
DEF_WSLP_HOOK(8628, 0x80BF8628)
DEF_WSLP_HOOK(809c, 0x80BF809C)
DEF_WSLP_HOOK(8966, 0x80BF8966)
DEF_WSLP_HOOK(a3e6, 0x80BFA3E6)
DEF_WSLP_HOOK(14b8e, 0x80C14B8E)

static unsigned wslp_freeevt_n;
static uint32_t h_wslp_freeevt(uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
	unsigned n = wslp_freeevt_n++;
	uint32_t lr = hook_lr_at_depth();
	uint32_t r;

	if (gpta_dbg && n < 256 && lr >= 0x80bfa000u && lr < 0x80bfb000u)
		printf("  wslp-freeevt#%u enter t=%u a=%#x lr=%#x\n", n,
		       rtp ? (unsigned)(rtp_now() / 1000) : 0, a, lr);
	r = call_thumb_orig(0x810A77C2u, (void *)h_wslp_freeevt,
			    a, b, c, d);
	if (gpta_dbg && n < 256 && lr >= 0x80bfa000u && lr < 0x80bfb000u) {
		printf("  wslp-freeevt#%u exit t=%u r=%#x lr=%#x\n", n,
		       rtp ? (unsigned)(rtp_now() / 1000) : 0, r, lr);
		fflush(stdout);
	}
	return r;
}

/* Run-132 diagnostics: follow WL1C message delivery and search dispatch. */
static uint32_t h_srch_msg(uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
	unsigned n = srch_msg_n++;

	if (a >= 0x80000000u && a < 0x88000000u && !(a & 3u)) {
		const volatile uint32_t *m = (const volatile uint32_t *)(uintptr_t)a;
		uint32_t id = m[0];

		if (id == 0x5b || id == 0x5c)
			srch_bank_msg_n++;
		if (gpta_dbg && n < 256) {
			unsigned card = ((const volatile uint8_t *)(uintptr_t)a)[4];
			const volatile uint32_t *tbl =
				(const volatile uint32_t *)(uintptr_t)0x81a720bcu;
			uint32_t fl = card < 2 ?
				*(const volatile uint32_t *)(uintptr_t)
					(0x81a667d0u + card * 4u + 8u) : 0;
			uint8_t cb = card < 2 ?
				((const volatile uint8_t *)(uintptr_t)0x8174121au)[card] : 0;

			printf("  srch-msg#%u t=%u id=%#x card=%u f5=%u mask=%#x lr=%#x st0=%08x slots=%04x,%04x,%04x,%04x,%04x b20=%02x b29=%u fl=%08x cb=%02x\n",
			       n, rtp ? (unsigned)(rtp_now() / 1000) : 0, id,
			       card,
			       ((const volatile uint8_t *)(uintptr_t)a)[5],
			       m[2], hook_lr_at_depth(), tbl[0],
			       tbl[2], tbl[3], tbl[4], tbl[5], tbl[6],
			       ((const volatile uint8_t *)tbl)[0x20],
			       ((const volatile uint8_t *)tbl)[0x29], fl, cb);
		}
	} else if (gpta_dbg && n < 256) {
		printf("  srch-msg#%u t=%u p=%#x lr=%#x\n", n,
		       rtp ? (unsigned)(rtp_now() / 1000) : 0, a,
		       hook_lr_at_depth());
	}
	return call_thumb_orig(0x80C971C0u, (void *)h_srch_msg, a, b, c, d);
}

#define DEF_SRCH_WRAP_HOOK(tag, addr, counter, bank) \
static uint32_t h_srch_wrap_##tag(uint32_t a, uint32_t b, uint32_t c, uint32_t d) \
{ \
	unsigned n = (counter)++; \
	unsigned d0 = srch_disp_n, e0 = srch_iram_eval_n; \
	uint32_t r, id = 0, msgmask = 0, card = 0, pre_sub = 0; \
	if (a >= 0x80000000u && a < 0x88000000u && !(a & 3u)) { \
		const volatile uint32_t *m = (const volatile uint32_t *)(uintptr_t)a; \
		id = m[0]; msgmask = m[2]; \
		card = ((const volatile uint8_t *)(uintptr_t)a)[4]; \
		if (msgmask < 16) { \
			unsigned idx = ((const volatile uint8_t *) \
				(uintptr_t)0x814aff5cu)[msgmask]; \
			pre_sub = *(const volatile uint32_t *)(uintptr_t) \
				(0x81a720bcu + 8u + idx * 4u); \
		} \
		if (gpta_dbg && n < 128) \
			printf("  srch-wrap-%s#%u t=%u id=%#x card=%u f5=%u mask=%#x pre=%#x lr=%#x\n", \
			       #tag, n, rtp ? (unsigned)(rtp_now() / 1000) : 0, id, \
			       card, ((const volatile uint8_t *)(uintptr_t)a)[5], \
			       msgmask, pre_sub, hook_lr_at_depth()); \
	} \
	r = call_thumb_orig(addr##u, (void *)h_srch_wrap_##tag, a, b, c, d); \
	if ((bank) && (srch_disp_n == d0) && \
	    (id == 0x5b || id == 0x5c) && pre_sub == 3 && card < 2 && \
	    msgmask == iram_req_mask && iram_req_ms && \
	    (uint32_t)(mono_ms() - iram_req_ms) < 1000u && \
	    srch_iram_eval_n == e0) { \
		if (gpta_dbg && n < 128) \
			printf("  srch-wrap-%s-force#%u t=%u card=%u mask=%#x subtype=3 lr=%#x\n", \
			       #tag, n, rtp ? (unsigned)(rtp_now() / 1000) : 0, \
			       card, msgmask, hook_lr_at_depth()); \
		((uint32_t (*)(uint32_t, uint32_t, uint32_t, uint32_t)) \
			(uintptr_t)0x80C9529Du)(card, msgmask, pre_sub, 0); \
	} \
	if (gpta_dbg && n < 128) \
		printf("  srch-wrap-%s-done#%u t=%u disp=%u eval=%u\n", #tag, n, \
		       rtp ? (unsigned)(rtp_now() / 1000) : 0, \
		       srch_disp_n - d0, srch_iram_eval_n - e0); \
	return r; \
}
DEF_SRCH_WRAP_HOOK(5a, 0x80C96E8C, srch_wrap5a_n, 0)
DEF_SRCH_WRAP_HOOK(5b, 0x80C96F80, srch_wrap5b_n, 1)
DEF_SRCH_WRAP_HOOK(5c, 0x80C97014, srch_wrap5c_n, 1)

static uint32_t h_srch_disp(uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
	unsigned n = srch_disp_n++;

	if (gpta_dbg && n < 256)
		printf("  srch-disp#%u t=%u card=%u mask=%#x subtype=%#x lr=%#x\n",
		       n, rtp ? (unsigned)(rtp_now() / 1000) : 0, a, b, c,
		       hook_lr_at_depth());
	return call_thumb_orig(0x80C9529Cu, (void *)h_srch_disp, a, b, c, d);
}

static uint32_t h_srch_iram_eval(uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
	unsigned n = srch_iram_eval_n++;
	const volatile uint32_t *tbl = (const volatile uint32_t *)(uintptr_t)0x81a720bcu;

	if (gpta_dbg && n < 256)
		printf("  srch-iram-eval#%u t=%u mask=%#x card=%u lr=%#x tbl=%04x %04x %04x %04x %04x b29=%u\n",
		       n, rtp ? (unsigned)(rtp_now() / 1000) : 0, a, b,
		       hook_lr_at_depth(), tbl[2], tbl[3], tbl[4], tbl[5],
		       tbl[6], ((const volatile uint8_t *)tbl)[0x29]);
	return call_thumb_orig(0x80C95A26u, (void *)h_srch_iram_eval, a, b, c, d);
}

static uint32_t h_srch_proc407a(uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
	unsigned n = srch_proc407a_n++;

	if (gpta_dbg && n < 128)
		printf("  srch-407a#%u t=%u a=%#x b=%#x c=%#x d=%#x lr=%#x\n",
		       n, rtp ? (unsigned)(rtp_now() / 1000) : 0, a, b, c, d,
		       hook_lr_at_depth());
	return call_thumb_orig(0x80DC407Au, (void *)h_srch_proc407a, a, b, c, d);
}

static uint32_t h_srch_proc4012(uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
	unsigned n = srch_proc4012_n++;

	if (gpta_dbg && n < 128)
		printf("  srch-4012#%u t=%u mask=%#x lr=%#x\n", n,
		       rtp ? (unsigned)(rtp_now() / 1000) : 0, a,
		       hook_lr_at_depth());
	return call_thumb_orig(0x80DC4012u, (void *)h_srch_proc4012, a, b, c, d);
}

static uint32_t h_rf_temp(uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
	unsigned n = rftemp_n++;
	uint32_t lr = ((const uint32_t *)(uintptr_t)hook_caller_sp)[3];
	uint32_t r;

	r = call_thumb_orig(0x80A3C912U, (void *)h_rf_temp, a, b, c, d);
	if (gpta_dbg && n < 64)
		printf("  rf-temp#%u -> %d (%#x) lr=%#x\n", n, (int32_t)r, r, lr);
	return r;
}

static uint32_t h_adi_read(uint32_t addr)
{
	/* MOCORD_FAKE answers every ADI read with zero so stock never sees
	 * real PMIC/ANA state the Linux drivers own. The CP boot-mode check
	 * (sub_80AE16AC) still needs the PMU power-on-reason field at ANA
	 * 0x40608E24 bits [8:4]; zero means "unknown reason" and, with the
	 * normal-boot flag still clear, stock CP takes the power-off path
	 * (0x80AE1A86 -> sub_80A9E66A). Report 0x1B (power-key boot), the
	 * value the normal power-on sequence leaves there. */
	if (fake_n) {
		/* PMIC efuse controller status at 0x40608314: stock's
		 * efuse reader polls bit 2 (0x04) and bit 4 (0x10) via
		 * 0x80d156fc and otherwise waits out its 5-minute deadline
		 * for every efuse block. Report both ready so it reads the
		 * data register (0) and moves on. */
		if (addr == 0x40608E24u)
			return 0x1B0u;
		if (addr == 0x40608314u)
			return 0x14u;
		{
			uint32_t v;

			if (rtc_emu_read(addr, &v))
				return v;
		}
		if (adi_pmic_rw(addr))
			return adi_pmic_read(addr);
		if (adi_pmic_range(addr)) {
			pmic_log_access(addr, 0, 0, 0, 0);
			return 0;
		}
		return 0;
	}
	for (int tries = 0; tries < 50; tries++) {
		uint32_t a = 0x80000000u;

		pwr(0x40600028u, addr, 4);
		for (int spin = 0;
		     spin < 20000 && (a = prd(0x4060002Cu, 4)) & 0x80000000u;
		     spin++)
			;
		if (!(a & 0x80000000u) &&
		    (a >> 16 & 0x7fff) == (addr >> 2 & 0x7fff))
			return a & 0xffff;
		if (++adi_retries % 100 == 1)
			printf("adi: read %#x interleaved, retrying (%lu so far)\n",
			       addr, adi_retries);
	}
	printf("!! adi: read %#x gave no answer\n", addr);
	return 0xffff;
}

static uint32_t h_tick_read(void)
{
	struct timespec t;

	if (!fake_hw)
		return prd(0x4023000Cu, 4);
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint32_t)(t.tv_sec * 1000 + t.tv_nsec / 1000000);
}

/* tx_kernel_enter up to the scheduler: low-level values, high-level init */
static void tx_init(void)
{
	*(volatile uint32_t *)0x81731F70u =
		0x82FE1208u; /* system stack (unused here) */
	*(volatile uint32_t *)0x81731F98u =
		0x82FE120Cu; /* timer thread stack */
	*(volatile uint32_t *)0x81731F9Cu = 0x800;
	*(volatile uint32_t *)0x81731FA0u = 2; /* its priority */
	*(volatile uint32_t *)0x81731FB4u =
		0x82FE1A0Cu; /* first unused memory */
	TX_STATE = TX_INIT_STATE;
	((void (*)(void))TX_HIGH_INIT)();
	printf("  ThreadX initialised (timer thread priority %u)\n",
	       *(uint32_t *)0x81731FA0u);
}

static void later_start(void);
static void producer_start(void);
static void sample_start(void);
static void sdlog_start(void);

#if 0 /* sibling LTE response-ring polling omitted in the INOI port */
/*
 * MOCORD_LTEPOLL=1 (LTE mode, docs/lte.md): the LTE DSP's responses (subframe
 * indications, one per 1 ms in connected mode) reach stock through mailbox
 * core 3 on line 69. Under mocord that interrupt sometimes does not come for
 * 20..40 ms while the DSP keeps filling its 12-slot response ring; the next
 * interrupt then hands the LTE ADX task 8+ subframe indications at once and
 * stock asserts ("no idle subframeInd buffer", mar_pal_mimoon.c:2380). So
 * while stock is idle mocord wakes every 1 ms and, if the ring holds
 * responses stock has not taken, runs stock's core-3 callback 0x81866EC4
 * itself, as an interrupt would (the callback walks the ring to the DSP's
 * index and signals the ADX task, so a later real interrupt finds nothing).
 */
#define LTE_RESP_Q           \
	(*(volatile uint32_t \
		   *)0x81C8E4A0u) /* -> IRAM 0xE478: u16 DSP in-index */
#define LTE_RESP_OUT \
	(*(volatile uint8_t *)0x81C8E47Eu) /* stock's read index (0..11) */
#define LTE_CORE3_CB 0x81866EC5u
static int lte_poll;

static void lte_resp_poll(void)
{
	uint32_t q = LTE_RESP_Q;
	unsigned in;

	lte_polled++;
	if (q < 0xE000u || q >= 0x11000u || !*(volatile uint8_t *)0x81C8E496u)	/* DSP not up */
		return;
	in = *(volatile uint16_t *)(uintptr_t)q;
	if (in >= 12 || in == LTE_RESP_OUT)
		return;
	lte_poll_hits++;
	if (rtp)
		rtp_log(EV_IRQ, 0, (in << 8 | LTE_RESP_OUT) << 12);
	TX_STATE++;
	virq_off = 1;
	((void (*)(void))LTE_CORE3_CB)();
	virq_off = 0;
	TX_STATE--;
}
#endif /* LTE response-ring polling */

/* Run stock's threads for @ms milliseconds of wall time (0 = until idle). */
static void tx_run(unsigned ms)
{
	struct timespec t0, t;
	sigset_t async, old;

	sigemptyset(&async);
	sigaddset(&async, SIG_TICK);
	sigaddset(&async, SIG_IRQ);
	sigaddset(&async, SIG_HW);
	sdlog_start();
	later_start();
	producer_start();
	sample_start();
	/* Real-time priority: the GSM DSP wants its frame instruction every
	 * 4.6 ms; as a normal task mocord was preempted by telnetd, shells, zram
	 * reclaim or a big read past that deadline (dsp assert 0x1c20,
	 * dspintisr.c:0x24b). mocord sleeps in sigsuspend when stock is idle,
	 * and the kernel's RT throttling still leaves Linux 5% of the CPU.
	 * MOCORD_RT=0 turns it off. */
	{
		const char *e = getenv("MOCORD_RT");
		struct sched_param sp = { .sched_priority = e ? atoi(e) : 50 };

		if (sp.sched_priority > 0) {
			if (syscall(SYS_sched_setscheduler, 0, SCHED_FIFO, &sp))
				printf("  real-time priority: %s\n",
				       strerror(errno));
			else
				printf("  real-time priority %d (SCHED_FIFO)\n",
				       sp.sched_priority);
		}
	}
	clock_gettime(CLOCK_MONOTONIC, &t0);
	TX_STATE = 0;
	virq_off = 0;
	tx_running = tx_running_fwd = 1;
	if (wd_shm) {
		__sync_synchronize();
		wd_shm[WD_TXRUN] = 1;
		__sync_synchronize();
	}
	for (;;) {
		wd_beat();
		clock_gettime(CLOCK_MONOTONIC, &t);
		if (ms && (t.tv_sec - t0.tv_sec) * 1000 +
					  (t.tv_nsec - t0.tv_nsec) / 1000000 >=
				  (long)ms)
			break;
		if (TX_EXEC) {
			tgkill_self(
				SIG_SWITCH); /* back here when all threads wait */
			continue;
		}
		sigprocmask(SIG_BLOCK, &async, &old);
		if (!TX_EXEC && !irq_pending)
			sigsuspend(&old);
		sigprocmask(SIG_SETMASK, &old, NULL);
		deliver_pending();
	}
	if (tx_timer) {
		struct itimerspec off = { { 0, 0 }, { 0, 0 } };

		timer_settime(tx_timer, 0, &off, NULL);
	}
	tx_running = tx_running_fwd = 0;
	if (wd_shm) {
		__sync_synchronize();
		wd_shm[WD_TXRUN] = 0;
		__sync_synchronize();
	}
	TX_STATE =
		TX_INIT_STATE; /* later single calls are "initialisation" again */
	printf("  ran %u ms: %lu switches, %lu ticks, %lu interrupts\n", ms,
	       tx_switches, tx_ticks, tx_irqs);
	for (int n = 0; n < 16; n++)
		if (fwd_line[n]) {
			printf("  line %u: %lu%s", fwd_line[n], fwd_count[n],
			       fwd_off & (1u << n) ? " (stock has it off)" : "");
			if (fwd_held_cnt[n])
				printf(" held %lu", fwd_held_cnt[n]);
			printf("\n");
		}
	printf("  held hardware interrupts: %lu\n", fwd_held);
	gpta_dbg_report();
}

/*
 * later:MS:ADDR[:ARG..]  call a stock function from a stock thread MS after
 * txrun starts (requests to the protocol stack must come from a thread).
 * One helper thread, made with stock's tx_thread_create; calls run in the
 * order given.
 */
#define ATC_RECEIVE \
	0x887B4537u /* user image: ATC receive callback (link, len, data), docs/modem.md */
#define LATER_MAX 64
static struct {
	uint32_t ms, fn, a[4];
	char at[100];
	char prio[24];
	uint32_t prio_val;
} later[LATER_MAX];
static unsigned n_later;

/* Stock's _tx_thread_priority_change 0x80A08940 (Thumb entry
 * 0x80A08941; the error-checking entry 0x80A07F84 refuses callers outside
 * a thread).  Called from the
 * "mocord calls" thread after CP init has returned, when the stock protocol
 * threads exist.  LTE mode: LGRANT (13) above the ADX task (12), so each
 * subframe indication the ADX task queues is taken at once; a burst of 8 from
 * the DSP otherwise overflows stock's 8-slot ring (docs/lte.md). */
static void later_prio(const char *want, uint32_t newprio)
{
	uint32_t head = *(volatile uint32_t *)0x81731F7Cu, t = head, old = 0;
	unsigned k = 0;

	while (t && k++ < 300) {
		const char *nm = tx_name(t);

		if (!strncmp(nm, want, strlen(want)) &&
		    (!nm[strlen(want)] || nm[strlen(want)] == ' ')) {
			uint32_t r =
				((uint32_t (*)(uint32_t, uint32_t,
					       uint32_t *))0x80A08941u)(
					t, newprio, &old);

			printf("  thread %#x \"%s\": priority %u -> %u (status %#x)\n",
			       t, nm, old, newprio, r);
			return;
		}
		t = ((uint32_t *)(uintptr_t)t)[42];
		if (t == head)
			t = 0;
	}
	printf("  prio: no thread \"%s\"\n", want);
}

static void later_entry(uint32_t arg)
{
	uint32_t now = 0;

	(void)arg;
	for (unsigned i = 0; i < n_later; i++) {
		uint32_t r;

		if (later[i].ms > now) {
			((uint32_t (*)(uint32_t))TX_THREAD_SLEEP)(later[i].ms -
								  now);
			now = later[i].ms;
		}
		if (later[i].prio[0]) {
			virq_off = 1;
			printf("> at %u ms: prio %s:%u\n", now,
			       later[i].prio, later[i].prio_val);
			fflush(stdout);
			virq_off = 0;
			deliver_pending();
			later_prio(later[i].prio, later[i].prio_val);
			virq_off = 1;
			fflush(stdout);
			virq_off = 0;
			deliver_pending();
			continue;
		}
		if (later[i].at[0]) { /* an AT command line for stock's AT task */
			virq_off = 1;
			printf("> at %u ms: %s\n", now, later[i].at);
			fflush(stdout);
			virq_off = 0;
			deliver_pending();
			strcat(later[i].at, "\r");
			at_select_sim(0);
			((uint32_t (*)(uint32_t, uint32_t,
				       const char *))ATC_RECEIVE)(
				AT_LINK, strlen(later[i].at), later[i].at);
			continue;
		}
		virq_off = 1;
		printf("> at %u ms: %#x(%#x, %#x)\n", now, later[i].fn,
		       later[i].a[0], later[i].a[1]);
		fflush(stdout);
		virq_off = 0;
		deliver_pending();
		r = ((uint32_t (*)(uint32_t, uint32_t, uint32_t, uint32_t))(
			uintptr_t)(later[i].fn |
				   1))(later[i].a[0], later[i].a[1],
				       later[i].a[2], later[i].a[3]);
		virq_off = 1;
		printf("  %#x returned %#x\n", later[i].fn, r);
		fflush(stdout);
		virq_off = 0;
		deliver_pending();
	}
	for (;;)
		((uint32_t (*)(uint32_t))TX_THREAD_SLEEP)(60000);
}

/* Stock's CP init 0x80ae1b56 starts by calling OSA init 0x810aafa6, which
 * creates the OSA task table and the first OSA thread (0x6e).  A thread made
 * with raw TX_THREAD_CREATE has no OSA header before its TCB, so stock's
 * SCI_GetCurrentThreadId returns the "no OSA thread" sentinel and
 * SCI_GetThreadInfo(current) asserts (threadx_os.c:0xaea) as soon as a
 * service (e.g. IMG_DEC) asks for the caller's thread info.
 *
 * Run OSA init on the raw bootstrap thread, patch out the now-duplicate call
 * in 0x80ae1b56, then create the real "mocord calls" thread through stock
 * SCI_CreateThread 0x810ab928 so it has a proper OSA object/queue/id. */
#define OSA_INIT 0x810AAFA7u
#define SCI_CREATE_THREAD 0x810AB929u
#define CP_INIT_OSA_CALL 0x80AE1B5Eu

/* Stock's AP-side ATC task is created by the user image function at Ghidra
 * 0x8800f104 (atc_main.c); its runtime address is 0x200 higher.  The task
 * (T_P_ATC, entry 0x887bc4a5) is what registers the MUX AT callback and
 * initialises the ATC context at 0x8173b968, including the signal queue
 * pointer [0x8173b968+0x1c] that prod_at_ready() waits for.  Nothing else in
 * the CP init creates it, so run atc_main from a stock thread after CP init
 * has had time to build the MUX/task tables. */
#define ATC_MAIN 0x8800F305u

static void atc_entry(uint32_t arg)
{
	uint32_t r;

	(void)arg;
	/* CP init starts at 1000 ms and takes a while; it eventually runs the
	 * PS stack init itself and calls this AP-side atc_main, which checks
	 * NULL == P_ATC_THREAD_ADDR (0x81735e00) and trips stock's own
	 * "atc_main.c:0x67" assert if called twice (run 46: the old fixed
	 * 4 s fallback raced ahead of CP init and called it first, then stock
	 * called it again and asserted).  Wait for stock's init to create the
	 * ATC thread; only call atc_main ourselves if it never shows up. */
	for (unsigned i = 1; i <= 60; i++) {
		((uint32_t (*)(uint32_t))TX_THREAD_SLEEP)(1000);
		if (*(volatile uint32_t *)0x81735E00u) {
			virq_off = 1;
			printf("  atc: stock init ran atc_main after %u s (atc thread %#x, ctx %#x)\n",
			       i, *(volatile uint32_t *)0x81735E00u,
			       *(volatile uint32_t *)0x8173B984u);
			fflush(stdout);
			virq_off = 0;
			deliver_pending();
			break;
		}
	}
	if (*(volatile uint32_t *)0x81735E00u)
		for (;;)
			((uint32_t (*)(uint32_t))TX_THREAD_SLEEP)(60000);
	virq_off = 1;
	printf("> atc: fallback atc_main %#x (atc ctx %#x)\n", ATC_MAIN,
	       *(volatile uint32_t *)0x8173B984u);
	fflush(stdout);
	virq_off = 0;
	deliver_pending();
	r = ((uint32_t (*)(void))ATC_MAIN)();
	virq_off = 1;
	printf("  atc: atc_main returned %#x, atc ctx %#x\n", r,
	       *(volatile uint32_t *)0x8173B984u);
	fflush(stdout);
	virq_off = 0;
	deliver_pending();
	for (;;)
		((uint32_t (*)(uint32_t))TX_THREAD_SLEEP)(60000);
}

/* Run-129: periodically advance WCDMA search stages.  The stock result step
 * 0x80C95774(0,0) is normally called from a WL1C callback event only once per
 * WRCC request; when the first result starts the next search stage the next
 * result is otherwise left unread until the next 10 s request resets it. */
static void search_entry(uint32_t arg)
{
	uint32_t iram_done_seq = 0;
	unsigned iram_forced_n = 0;
	(void)arg;
	/* Let CP/RF init finish before this thread starts periodic polling;
	 * a 5 ms wake during RFIC init exposed the g_rfic_type=-1 assert
	 * (run 129). */
	for (int i = 0; i < 18; i++)
		((uint32_t (*)(uint32_t))TX_THREAD_SLEEP)(1000);
	for (;;) {
		uint32_t seq = srch_start_seq;
		uint32_t now = mono_ms();

		if (seq != srch_done_seq &&
		    (uint32_t)(now - srch_start_ms) >= 35) {
			volatile uint32_t *ctx =
				(volatile uint32_t *)(uintptr_t)0x81a0b9d0u;
			uint32_t w0 = ctx[0];

			if ((w0 & 0xffu) == 0 && ((w0 >> 8) & 0xffu) &&
			    ((w0 >> 16) & 0xffu)) {
				uint32_t idx = ctx[6], r;

				srch_svc_n++;
				if (gpta_dbg && srch_svc_n < 256)
					printf("  srch-svc#%u t=%u seq=%u idx=%u\n",
					       srch_svc_n, now, seq, idx);
				fflush(stdout);
				r = ((uint32_t (*)(uint32_t, uint32_t,
						   uint32_t, uint32_t))(
					     uintptr_t)0x80C95775u)(
					0, 0, 0, 0);
				if (gpta_dbg && srch_svc_n < 256)
					printf("  srch-svc#%u -> %#x\n",
					       srch_svc_n, r);
			}
			srch_done_seq = seq;
		}
		/* Run-134: natural completion message reaches the WL1C
		 * wrapper, but the wrapper can take its early-return path.
		 * If no e05a eval ran shortly after the request, dispatch the
		 * recorded subtype 3 directly before the WRCC tick resets. */
		{
			uint32_t iseq = iram_req_seq;

			if (iseq && iseq != iram_done_seq && iram_req_ms &&
			    (uint32_t)(now - iram_req_ms) >= 100u &&
			    srch_iram_eval_n == iram_eval_at_req) {
				uint32_t mask = iram_req_mask;

				if (gpta_dbg && iram_forced_n < 128)
					printf("  iram-force#%u t=%u seq=%u direct subtype=3 mask=%#x bankmsg=%u\n",
					       iram_forced_n++, now, iseq,
					       mask, srch_bank_msg_n);
				fflush(stdout);
				((uint32_t (*)(uint32_t, uint32_t,
					       uint32_t, uint32_t))(
					uintptr_t)0x80C9529Du)(
					0, mask, 3, 0);
				iram_done_seq = iseq;
			}
		}
		((uint32_t (*)(uint32_t))TX_THREAD_SLEEP)(10);
	}
}

static void bootstrap_entry(uint32_t arg)
{
	typedef uint32_t (*sci_create_fn)(const char *, const char *,
					  void (*)(uint32_t), uint32_t,
					  uint32_t, uint32_t, uint32_t,
					  uint32_t, uint32_t, uint32_t);
	const char *e = getenv("MOCORD_LATER_PRIO");
	uint32_t prio = e && *e ? (uint32_t)atoi(e) : 1;
	uint32_t r;

	(void)arg;
	printf("  bootstrap: stock OSA init\n");
	fflush(stdout);
	r = ((uint32_t (*)(void))OSA_INIT)();
	printf("  bootstrap: OSA init returned %#x, tasks %u/%u\n", r,
	       *(volatile uint16_t *)0x81790B7Eu,
	       *(volatile uint16_t *)(0x818E6008u + 4));
	printf("  bootstrap: osa block pools");
	for (unsigned i = 0; i < 9; i++)
		printf(" %#x",
		       *(volatile uint32_t *)(uintptr_t)(0x81730234u + i * 4u));
	printf("\n  bootstrap: osa byte heaps %#x %#x %#x, atc %#x\n",
	       *(volatile uint32_t *)0x81730228u,
	       *(volatile uint32_t *)0x8173022Cu,
	       *(volatile uint32_t *)0x81730230u,
	       *(volatile uint32_t *)0x8173B984u);
	fflush(stdout);
	if (*(volatile uint32_t *)(uintptr_t)CP_INIT_OSA_CALL == 0xF222F1C9u) {
		*(volatile uint16_t *)(uintptr_t)CP_INIT_OSA_CALL = 0xBF00;
		*(volatile uint16_t *)(uintptr_t)(CP_INIT_OSA_CALL + 2) =
			0xBF00;
		__builtin___clear_cache((char *)(uintptr_t)CP_INIT_OSA_CALL,
					(char *)(uintptr_t)(CP_INIT_OSA_CALL + 4));
		printf("  bootstrap: patched duplicate OSA init call at %#x\n",
		       CP_INIT_OSA_CALL);
	} else {
		printf("!! bootstrap: unexpected %#x at %#x\n",
		       *(volatile uint32_t *)(uintptr_t)CP_INIT_OSA_CALL,
		       CP_INIT_OSA_CALL);
	}
	fflush(stdout);
	r = ((sci_create_fn)SCI_CREATE_THREAD)(
		"mocord calls", "mocord calls q", later_entry, 0, 0, 0x20000,
		0x14, prio, 1, 1);
	printf("  bootstrap: SCI_CreateThread returned %#x (prio %u)\n", r,
	       prio);
	fflush(stdout);
	/* Separate thread: CP init never returns, so a later: call after it
	 * would never run. */
	r = ((sci_create_fn)SCI_CREATE_THREAD)(
		"mocord atc", "mocord atc q", atc_entry, 0, 0, 0x4000, 0x14,
		prio, 1, 1);
	printf("  bootstrap: ATC thread returned %#x\n", r);
	fflush(stdout);
	if (!getenv("MOCORD_NO_SRCH_SVC")) {
		r = ((sci_create_fn)SCI_CREATE_THREAD)(
			"mocord srch", "mocord srch q", search_entry, 0, 0,
			0x8000, 0x14, prio, 1, 1);
		printf("  bootstrap: search thread returned %#x\n", r);
		fflush(stdout);
	}
	for (;;)
		((uint32_t (*)(uint32_t))TX_THREAD_SLEEP)(60000);
}

static void later_start(void)
{
	typedef uint32_t (*create_fn)(void *, const char *, void (*)(uint32_t),
				      uint32_t, void *, uint32_t, uint32_t,
				      uint32_t, uint32_t, uint32_t);
	static uint8_t cb[0x200], stack[0x20000];
	static int made;
	const char *e = getenv("MOCORD_LATER_PRIO");
	/* Stock's init is the highest-priority task while it runs.  At the
	 * sibling default 220 the newly created modem tasks preempt it and
	 * hit uninitialised OSA semaphores (Invalid sem-id). */
	uint32_t prio = e && *e ? (uint32_t)atoi(e) : 1;

	if (made || !n_later)
		return;
	made = 1;
	printf("  bootstrap thread priority %u\n", prio);
	((create_fn)TX_THREAD_CREATE)(cb, "mocord calls", bootstrap_entry, 0,
				      stack, sizeof(stack), prio, prio, 0, 1);
}

/* ---- sysfs producer thread (MOCORD_SYSFS=1) ---- */
static int prod_send(int cmd, const char *text)
{
	char buf[64];
	size_t n = strlen(text);

	if (n + 1 >= sizeof(buf))
		return 0;
	memcpy(buf, text, n);
	buf[n++] = '\r';
	prod_cmd = cmd;
	prod_llen = 0;
	prod_blen = 0;
	prod_done = 0;
	prod_ok = 0;
	prod_csq_valid = 0;
	prod_creg_valid = 0;
	prod_cops_valid = 0;
	prod_cops_mode = -1;
	prod_cops_act = -1;
	((char *)prod_cops_name)[0] = 0;
	prod_active = 1;
	virq_off = 1;
	printf("> AT %s\n", text);
	fflush(stdout);
	virq_off = 0;
	deliver_pending();
	at_select_sim(0);
	((uint32_t (*)(uint32_t, uint32_t, const char *))ATC_RECEIVE)(AT_LINK,
								      n, buf);
	for (unsigned i = 0; i < 300 && !prod_done; i++) {
		((uint32_t (*)(uint32_t))TX_THREAD_SLEEP)(10);
		deliver_pending();
	}
	prod_active = 0;
	return prod_done && prod_ok;
}

/* INOI ATC context pointer: [0x8173b968 + 0x1c] (0x8173b984) is non-NULL only
 * once stock's ATC task has initialised its context; never inject before it. */
static int prod_at_ready(void)
{
	return *(volatile uint32_t *)0x8173B984u != 0;
}

static void producer_entry(uint32_t arg)
{
	int last_level = -2;
	char last_op[64] = "\x01";

	(void)arg;
	/* let stock's modem tasks start before talking to the AT task */
	for (int i = 0; i < 100; i++)
		((uint32_t (*)(uint32_t))TX_THREAD_SLEEP)(100);
	for (;;) {
		if (!prod_at_ready()) {
			for (int i = 0; i < 100; i++)
				((uint32_t (*)(uint32_t))TX_THREAD_SLEEP)(10);
			continue;
		}
		printf("  producer: ATC ready (ctx %#x)\n",
		       *(volatile uint32_t *)0x8173B984u);
		fflush(stdout);
		break;
	}
	for (;;) {
		int csq_ok = prod_send(PC_CSQ, "AT+CSQ");
		int csq_valid = prod_csq_valid;
		unsigned rssi = prod_csq_rssi;
		int creg_ok = prod_send(PC_CREG, "AT+CREG?");
		int creg_valid = prod_creg_valid;
		unsigned creg_stat = prod_creg_stat;
		int reg = creg_ok && creg_valid &&
			  (creg_stat == 1 || creg_stat == 5);
		int cops_ok = prod_send(PC_COPS, "AT+COPS?");
		int cops_valid = prod_cops_valid;
		int cops_mode = prod_cops_mode, cops_act = prod_cops_act;
		char cops_name[64];
		int cpin_ok, cfun_ok;
		int level = -1;
		char op[64] = "";

		/* Copy +COPS before the next prod_send() clears its buffer. */
		memcpy(cops_name, (const void *)prod_cops_name,
		       sizeof(cops_name));
		cops_name[sizeof(cops_name) - 1] = 0;
		cpin_ok = prod_send(PC_CPIN, "AT+CPIN?");
		cfun_ok = prod_send(PC_CFUN, "AT+CFUN?");
		if (reg && csq_ok && csq_valid) {
			long v = ((long)rssi - 2) * 5 / 28;

			if (v < 0)
				v = 0;
			if (v > 5)
				v = 5;
			level = (int)v;
		}
		if (reg && cops_ok && cops_valid && cops_name[0] &&
		    cops_mode <= 1 && cops_act <= 9) {
			memcpy(op, cops_name, sizeof(op));
			op[sizeof(op) - 1] = 0;
		}
		printf("  producer: sample mode=%u reason=%08x raw=%08x "
		       "mem=%ldkB csq=%d/%u creg=%d/%u cops=%d cpin=%d "
		       "cfun=%d level=%d\n",
		       *(volatile uint32_t *)0x81732034u,
		       *(volatile uint32_t *)0x81732030u,
		       *(volatile uint32_t *)0x81732040u,
		       mem_available_kb(), csq_ok, rssi, creg_ok, creg_stat,
		       cops_ok, cpin_ok, cfun_ok, level);
		fflush(stdout);
		if (level != last_level) {
			char v[8];

			snprintf(v, sizeof(v), "%d\n", level);
			prod_sysfs_write("signal_level", v);
			printf("  producer: signal_level %d\n", level);
			last_level = level;
		}
		if (strcmp(op, last_op)) {
			char v[66];

			snprintf(v, sizeof(v), "%s\n", op);
			prod_sysfs_write("operator_name", v);
			printf("  producer: operator_name \"%s\"\n", op);
			strcpy(last_op, op);
		}
		for (int i = 0; i < 500; i++)
			((uint32_t (*)(uint32_t))TX_THREAD_SLEEP)(10);
	}
}

static void producer_start(void)
{
	typedef uint32_t (*create_fn)(void *, const char *, void (*)(uint32_t),
				      uint32_t, void *, uint32_t, uint32_t,
				      uint32_t, uint32_t, uint32_t);
	static uint8_t cb[0x200], stack[0x4000];
	static int made;
	const char *e = getenv("MOCORD_SYSFS");

	if (made || !e || !*e || !strcmp(e, "0"))
		return;
	made = 1;
	printf("  sysfs producer enabled\n");
	((create_fn)TX_THREAD_CREATE)(cb, "mocord sysfs", producer_entry, 0,
				      stack, sizeof(stack), 221, 221, 0, 1);
}

/*
 * serve:PORT  AT commands over TCP while stock runs (txrun:0 = until killed).
 * One client; each line it sends goes to stock's AT task, and everything the
 * AT task writes (MUX_Write) is sent back. A stock thread polls the sockets:
 * Linux calls must not block inside a stock thread.
 */
static int srv_fd = -1;
static int pty_slot = -1,
	   pty_sl =
		   -1; /* cli[] index of /dev/ttyMODEM0's master, never closed */
static uint32_t num(const char *s);

#if 0 /* sibling calls/SMS/speech features omitted in the INOI port */
/*
 * Speech into a call (docs/calls-and-sms.md): stock's layer-1 "uplink PCM" path, the one
 * its UPLINK_CODEC (user uplink_codec_adp.c, 0x88688F30..0x886899C4) drives.
 *   UL_START 0x80FC338E(mode, cb, a, b): stores cb in the L1 audio context
 *     (0x81C277A8 + 0x58) and sends DSP audio command 11 (a, b, mode)
 *     through the L1 task (signal 0x3DC). The codec passes (0, cb, 0, 1).
 *   Each time the DSP wants a 20 ms uplink frame (DSP response 17,
 *   0x81180470 -> 0x80FC37D0) stock calls cb(); cb hands 160 samples
 *   (8 kHz, S16) to UL_WRITE 0x80FC369E(buf, n) -> 0x8147CB4C, which copies
 *   them into a ring of 3 x 0x500 bytes in DSP shared block B (+0x54B4).
 *   cb returns 0 when it wrote a frame, 1 when it had none.
 *   UL_STOP 0x80FC36BC(): clears cb and sends the stop command.
 */
#define UL_START 0x80FC338Fu
#define UL_WRITE 0x80FC369Fu
#define UL_STOP 0x80FC36BDu
#define SAY_FRAME 160u
static int16_t *say_buf;
static uint32_t say_len, say_pos, say_frames, say_idle;	/* samples, frames */
static volatile int say_on, say_done;

static uint32_t say_frame(void)
{
	int16_t fr[SAY_FRAME];
	uint32_t n;

	if (!say_buf || say_pos >= say_len) {
		say_done = 1;
		say_idle++;
		return 1;
	}
	n = say_len - say_pos;
	if (n > SAY_FRAME)
		n = SAY_FRAME;
	memcpy(fr, say_buf + say_pos, n * 2);
	if (n < SAY_FRAME)
		memset(fr + n, 0, (SAY_FRAME - n) * 2);
	((uint32_t (*)(const void *, uint32_t))UL_WRITE)(fr, SAY_FRAME);
	say_pos += n;
	say_frames++;
	return 0;
}

static void say_stop(void)
{
	if (say_on)
		((uint32_t (*)(void))UL_STOP)();
	say_on = 0;
	say_done = 0;
}

/* load FILE (raw S16LE mono 8 kHz, or a WAV with such data) REPEAT times
 * with GAP ms of silence between, and start the uplink player */
static int say_start(const char *path, unsigned repeat, unsigned gap_ms, uint32_t a, uint32_t b,
		     char *out, size_t outsz)
{
	int fd = open(path, O_RDONLY);
	struct stat st;
	uint8_t *raw;
	uint32_t off = 0, bytes, one, gap, total;

	if (fd < 0 || fstat(fd, &st) || st.st_size < 2 || st.st_size > (4 << 20)) {
		snprintf(out, outsz, "! say: %s: %s\r\n", path, fd < 0 ? strerror(errno) : "bad size");
		if (fd >= 0)
			close(fd);
		return -1;
	}
	raw = malloc((size_t)st.st_size);
	if (!raw) {
		close(fd);
		snprintf(out, outsz, "! say: no memory\r\n");
		return -1;
	}
	for (off_t done = 0; done < st.st_size;) {
		ssize_t n = read(fd, raw + done, (size_t)(st.st_size - done));

		if (n < 0) {
			if (errno == EINTR)
				continue;
			close(fd);
			free(raw);
			snprintf(out, outsz, "! say: read failed\r\n");
			return -1;
		}
		if (n == 0) {
			close(fd);
			free(raw);
			snprintf(out, outsz, "! say: short read\r\n");
			return -1;
		}
		done += n;
	}
	close(fd);
	bytes = st.st_size;
	if (bytes > 44 && !memcmp(raw, "RIFF", 4) && !memcmp(raw + 8, "WAVE", 4)) {
		/* walk the chunks to "data" (the format is not checked: 8 kHz mono S16 expected) */
		for (off = 12; off + 8 <= bytes;) {
			uint32_t len = raw[off + 4] | raw[off + 5] << 8 | raw[off + 6] << 16 | (uint32_t)raw[off + 7] << 24;

			if (!memcmp(raw + off, "data", 4)) {
				off += 8;
				if (len < bytes - off)
					bytes = off + len;
				break;
			}
			if (len > bytes - off - 8) {
				off = bytes;
				break;
			}
			off += 8 + len + (len & 1);
		}
		if (off >= bytes) {
			free(raw);
			snprintf(out, outsz, "! say: no data chunk\r\n");
			return -1;
		}
	}
	one = (bytes - off) / 2;
	if (!repeat || repeat > 5)
		repeat = 1;
	gap = gap_ms > 5000 ? 40000 : gap_ms * 8;
	total = one * repeat + gap * (repeat - 1);
	say_stop();
	free(say_buf);
	say_buf = calloc(total, 2);
	if (!say_buf) {
		free(raw);
		snprintf(out, outsz, "! say: no memory\r\n");
		return -1;
	}
	for (unsigned i = 0; i < repeat; i++)
		memcpy(say_buf + i * (one + gap), raw + off, one * 2);
	free(raw);
	say_len = total;
	say_pos = say_frames = say_idle = 0;
	say_done = 0;
	say_on = 1;
	((uint32_t (*)(uint32_t, uint32_t (*)(void), uint32_t, uint32_t))UL_START)(0, say_frame, a, b);
	snprintf(out, outsz, "! say: playing %u samples (%u ms)\r\n", total, total / 8);
	return 0;
}

/*
 * Incoming calls: ALERTING to the network (docs/calls-and-sms.md, "Incoming calls:
 * confirming to the network"). On a mobile-terminated SETUP the kernel's MN
 * layer answers CALL CONFIRMED by itself, puts the call in state 4 and posts
 * APP_MN_SETUP_IND and APP_MN_ALERTING_IND (type 1 = "alert the user") to the
 * app. The app must then send MNCALL_IndicateAlert 0x8174CC94(sim, call_id)
 * (request 8195 -> MN 0x80FCC810 -> MNCC alert request 2074 -> CC sends
 * ALERTING). Stock's call app does that in its ALERTING_IND handler
 * (ccapp 0x880E41FC); it is parked here, and the ATC sends it only in some
 * modes (the gate byte at *(0x81C3B370)+120 is 0 on this phone), so without
 * this the caller heard silence and the network dropped the call.
 *
 * mocord replaces 0x8174CC94 with the same request built here (so every
 * alert, from the ATC or from mocord, is logged and counted), and the serve
 * thread alerts any MN call that sits in state 4 and has not been alerted.
 */
#define MN_SEND_APP \
	0x80FB950Du /* (sim, request, msg): post an app request to MN */
#define SCI_ALLOC_SIG 0x81518B47u /* (size, 0, 1, owner): signal buffer */
#define MN_CALLS(sim)                                    \
	(*(volatile uint32_t *)(uintptr_t)(0x81C3A9A8u + \
					   4 * (sim))) /* 7 x 304 bytes */
#define MN_UP(sim) (*(volatile uint32_t *)(uintptr_t)(0x81C3B2D4u + 4 * (sim)))
#define MN_CALL_SIZE 304u
#define MN_CALL_MT 4u /* entry +16: mobile-terminated call, not yet connected */
static uint8_t mt_alerted[2][7], mt_seen[2][7];

static uint32_t mn_alert(uint32_t sim, uint32_t id, const char *who)
{
	uint32_t up = sim < 2 ? MN_UP(sim) : 0, m = 0;

	if (id < 7 && up && *(volatile uint32_t *)(uintptr_t)up)
		m = ((uint32_t (*)(uint32_t, uint32_t, uint32_t, uint32_t))SCI_ALLOC_SIG)(152, 0, 1, 641);
	if (m) {
		*(volatile uint8_t *)(uintptr_t)(m + 8) = (uint8_t)id;
		((void (*)(uint32_t, uint32_t, uint32_t))MN_SEND_APP)(sim, 8195, m);
		mt_alerted[sim][id] = 1;
	}
	virq_off = 1;
	printf("  incoming call: alert request sim %u call %u from %s%s\n", sim, id, who,
	       m ? "" : " (refused: MN not up or bad call)");
	fflush(stdout);
	virq_off = 0;
	deliver_pending();
	return m ? 0 : 1;
}

/* raw hook on MNCALL_IndicateAlert 0x8174CC94 (caller's stack: it sends a signal) */
static uint32_t h_mn_alert(uint32_t sim, uint32_t id)
{
	return mn_alert(sim, id, "stock");
}

/*
 * Incoming call answer (ATA -> user.bin 0x886A70FC -> 0x8174CCF0 -> 0x8174CE42):
 * Stock ATC's ATA handler calls 0x8174CCF0(sim, call_id) before calling
 * MNCALL_ConnectCall 0x8174CE42(sim, call_id). When 0x8174CCF0 returns 1, ATA
 * aborts with "+CME ERROR: 100" and opens the voice codec without sending
 * MN connect request 8196, leaving the call ringing in AT+CLCC (stat=4).
 *
 * Replace 0x8174CCF0 so any mobile-terminated call in MN state 4 (or matching
 * call_id in MN_CALLS(sim)) returns 0 (ready to connect), and in mt_alert_poll
 * synchronize ATC's call table (0x81E5DA2C + sim * 5256, 744-byte entries,
 * state at +8: 3 = incoming -> 5 = active) once MN transitions the call out of
 * state 4 into active state, so AT+CLCC immediately reports stat=0.
 */
#define ATC_CALLS(sim) (0x81E5DA2Cu + (sim) * 5256u)
#define ATC_CALL_STRIDE 744u
#define ATC_STATE_INC 3u /* ATC call state 3 -> AT+CLCC stat=4 (incoming) */
#define ATC_STATE_ACT 5u /* ATC call state 5 -> AT+CLCC stat=0 (active) */
#define MN_CALL_ACT 3u /* MN call state 3 (connected/active) */

static uint32_t h_mn_can_connect(uint32_t sim, uint32_t id)
{
	uint32_t calls = sim < 2 ? MN_CALLS(sim) : 0;

	if (id < 7 && calls >= 0x80000000u && calls < 0x84000000u) {
		for (uint32_t i = 0; i < 7; i++) {
			uint32_t e = calls + i * MN_CALL_SIZE;
			uint32_t st = *(volatile uint32_t *)(uintptr_t)(e + 16);
			uint8_t cid = *(volatile uint8_t *)(uintptr_t)(e + 33);

			if (st == MN_CALL_MT && (cid == id || i == id))
				return 0;
		}
		for (uint32_t i = 0; i < 7; i++) {
			uint32_t e = calls + i * MN_CALL_SIZE;

			if (*(volatile uint32_t *)(uintptr_t)(e + 16) == MN_CALL_MT)
				return 0;
		}
	}
	return 1;
}

static void atc_sync_active_call(uint32_t sim, uint32_t id)
{
	uint32_t base = ATC_CALLS(sim);
	uint8_t count = *(volatile uint8_t *)(uintptr_t)base;

	if (count > 7)
		count = 7;
	for (uint32_t i = 0; i < count; i++) {
		uint32_t entry = base + i * ATC_CALL_STRIDE;
		uint8_t cid = *(volatile uint8_t *)(uintptr_t)(entry + 5);
		uint32_t st = *(volatile uint32_t *)(uintptr_t)(entry + 8);

		if (cid == id && st == ATC_STATE_INC) {
			*(volatile uint32_t *)(uintptr_t)(entry + 8) = ATC_STATE_ACT;
			virq_off = 1;
			printf("  incoming call: ATC table synced to active (sim %u call %u)\n", sim, id);
			fflush(stdout);
			virq_off = 0;
			deliver_pending();
		}
	}
}

/*
 * Direct incoming-call connect (!answer[:SIM]): finds the ringing MT call in
 * MN_CALLS(sim) (state 4) or ATC_CALLS(sim) (state 3), invokes stock's
 * MNCALL_ConnectCall 0x8174CE42(sim, call_id, 0) and stock ATC's voice-enable
 * helper 0x88BE0F14(sim, 1) (which starts the voice codec and audio route),
 * and syncs ATC's call table (AT+CLCC stat=0). Used as wtui's fallback if
 * stock's ATA returns an error or leaves the call ringing.
 */
#define MN_CONNECT_CALL 0x8174CE43u
#define ATC_VOICE_CTL 0x88BE0F15u
#define LAYER1_VOICE_ON 0x817574B1u

static int mn_answer_call(uint32_t sim_hint, char *out, size_t outsz)
{
	for (uint32_t pass = 0; pass < 2; pass++) {
		uint32_t sim = (sim_hint + pass) & 1u;
		uint32_t calls = MN_CALLS(sim);
		int found = -1;

		if (calls >= 0x80000000u && calls < 0x84000000u) {
			for (uint32_t i = 0; i < 7; i++) {
				uint32_t e = calls + i * MN_CALL_SIZE;

				if (*(volatile uint32_t *)(uintptr_t)(e + 16) == MN_CALL_MT) {
					uint8_t cid = *(volatile uint8_t *)(uintptr_t)(e + 33);

					found = cid < 7 ? cid : i;
					break;
				}
			}
		}
		if (found < 0) {
			uint32_t base = ATC_CALLS(sim);
			uint8_t count = *(volatile uint8_t *)(uintptr_t)base;

			if (count > 7)
				count = 7;
			for (uint32_t i = 0; i < count; i++) {
				uint32_t entry = base + i * ATC_CALL_STRIDE;

				if (*(volatile uint32_t *)(uintptr_t)(entry + 8) == ATC_STATE_INC) {
					found = *(volatile uint8_t *)(uintptr_t)(entry + 5);
					break;
				}
			}
		}
		if (found >= 0 && found < 7) {
			uint32_t r;

			r = ((uint32_t (*)(uint32_t, uint32_t, uint32_t))MN_CONNECT_CALL)(sim, (uint32_t)found, 0);
			if (user_len >= 0xBE1000u)
				((uint32_t (*)(uint32_t, uint32_t))ATC_VOICE_CTL)(sim, 1);
			((void (*)(void))LAYER1_VOICE_ON)();
			atc_sync_active_call(sim, (uint32_t)found);
			snprintf(out, outsz, "! answer: sim %u call %d -> %#x\r\n", sim, found, r);
			return 0;
		}
	}
	snprintf(out, outsz, "! answer: no incoming call\r\n");
	return -1;
}

static long serve_ms(void);

/* serve thread, every pass: alert a ringing call that nobody alerted */
static void mt_alert_poll(void)
{
	long now = serve_ms();
	static long mt_seen_at[2][7];

	for (uint32_t sim = 0; sim < 2; sim++) {
		uint32_t calls = MN_CALLS(sim);

		if (calls < 0x80000000u || calls >= 0x84000000u)
			continue;
		for (uint32_t i = 0; i < 7; i++) {
			uint32_t e = calls + i * MN_CALL_SIZE;
			uint32_t st = *(volatile uint32_t *)(uintptr_t)(e + 16);
			uint8_t cid = *(volatile uint8_t *)(uintptr_t)(e + 33);

			if (st != MN_CALL_MT || cid != i) {
				if (mt_alerted[sim][i] && st != 0 && cid == i)
					atc_sync_active_call(sim, i);
				mt_alerted[sim][i] = mt_seen[sim][i] = 0;
				mt_seen_at[sim][i] = 0;
				continue;
			}
			/* give stock's own request ~100 ms to come first */
			if (!mt_alerted[sim][i]) {
				if (!mt_seen[sim][i]) {
					mt_seen[sim][i] = 1;
					mt_seen_at[sim][i] = now;
				} else if (now - mt_seen_at[sim][i] >= 100) {
					mn_alert(sim, i, "mocord");
				}
			}
		}
	}
}

/* calls MN knows of (ringing, dialling, active, held), both SIMs. An idle
 * entry has state 0 and 0x80 in its id byte (seen on the phone). */
static unsigned mn_calls_in_use(void)
{
	unsigned n = 0;

	for (uint32_t sim = 0; sim < 2; sim++) {
		uint32_t calls = MN_CALLS(sim);

		if (calls < 0x80000000u || calls >= 0x84000000u)
			continue;
		for (uint32_t i = 0; i < 7; i++) {
			uint32_t e = calls + i * MN_CALL_SIZE;

			if (*(volatile uint32_t *)(uintptr_t)(e + 16) &&
			    *(volatile uint8_t *)(uintptr_t)(e + 33) == i)
				n++;
		}
	}
	return n;
}
#endif /* calls/SMS/speech */

static int parse_u32(const char *s, uint32_t *out)
{
	char *end;
	unsigned long long v;

	if (!s || !*s || *s == '-' || *s == '+' || *s == ' ' || *s == '\t')
		return 0;
	errno = 0;
	v = strtoull(s, &end, 0);
	if (errno || *end != '\0' || v > 0xFFFFFFFFull)
		return 0;
	*out = (uint32_t)v;
	return 1;
}

static int live_read_ok(uint32_t a)
{
	if (a & 3u)
		return 0;
	return (a >= 0x00002000u && a < 0x00020000u) ||
	       (a >= 0x80000000u && a < 0x84000000u) ||
	       (a >= POOL_VA && a < POOL_VA + POOL_SIZE) ||
	       (user_len >= 4u && a >= 0x88000200u &&
		a - 0x88000200u <= user_len - 4u);
}

static int live_write_ok(uint32_t a)
{
	if (a & 3u)
		return 0;
	return (a >= 0x80000000u && a < CODE_VA) ||
	       (a >= DATA_LO && a < 0x84000000u) ||
	       (a >= POOL_VA && a < POOL_VA + POOL_SIZE);
}

static int live_call_ok(uint32_t fn)
{
	uint32_t a = fn & ~1u;

	return is_text(a) || (user_len >= 2u && a >= 0x88000200u &&
			      a - 0x88000200u <= user_len - 2u);
}

/*
 * Live commands on the serve socket (a line starting with '!'):
 *   !call:ADDR[:A0..A3]   call a stock Thumb function from the serve thread
 *   !get:ADDR             read a word        !set:ADDR:VAL   write a word
 *   !dump:ADDR:LEN:FILE   write a live memory range to FILE (len 4-aligned)
 * The result goes to the log and back to that client as "! ..." text.
 */
static void serve_cmd(char *s, int who)
{
	char *f[6], out[120];
	static uint8_t live_dumpbuf[0x4000];
	int n = 0;

	for (char *t = strtok(s, ":"); t && n < 6; t = strtok(NULL, ":"))
		f[n++] = t;
	out[0] = 0;
	if (n >= 2 && !strcmp(f[0], "call")) {
		uint32_t a[4] = { 0 }, fn = 0;
		volatile uint32_t r = 0;
		int bad = !parse_u32(f[1], &fn);

		for (int i = 2; i < n && !bad; i++)
			if (!parse_u32(f[i], &a[i - 2]))
				bad = 1;
		if (bad || !live_call_ok(fn)) {
			snprintf(out, sizeof(out),
				 "! refused: bad call address %s\r\n", f[1]);
		} else {
			virq_off = 1;
			printf("> live call %#x(%#x, %#x, %#x, %#x)\n", fn,
			       a[0], a[1], a[2], a[3]);
			fflush(stdout);
			virq_off = 0;
			deliver_pending();
			live_guard_sig = 0;
			live_guard_fa = 0;
			live_guard_thread = TX_CUR;
			if (!sigsetjmp(live_jb, 1)) {
				live_guard = 1;
				r = ((uint32_t (*)(uint32_t, uint32_t, uint32_t,
						   uint32_t))(
					uintptr_t)(fn | 1))(a[0], a[1], a[2],
							    a[3]);
				live_guard = 0;
				live_guard_thread = 0;
				snprintf(out, sizeof(out),
					 "! %#x returned %#x\r\n", fn, r);
			} else {
				live_guard = 0;
				live_guard_thread = 0;
				in_hook = 0;
				virq_off = 0;
				deliver_pending();
				snprintf(
					out, sizeof(out),
					"! fault in call %#x (sig %d at %#x)\r\n",
					fn, live_guard_sig, live_guard_fa);
			}
		}
	} else if (n == 2 && !strcmp(f[0], "get")) {
		uint32_t a = 0;
		volatile uint32_t val = 0;

		if (!parse_u32(f[1], &a) || !live_read_ok(a)) {
			snprintf(out, sizeof(out),
				 "! refused: bad read address %s\r\n", f[1]);
		} else {
			virq_off = 1;
			live_guard_sig = 0;
			live_guard_fa = 0;
			live_guard_thread = TX_CUR;
			if (!sigsetjmp(live_jb, 1)) {
				live_guard = 1;
				val = *(volatile uint32_t *)(uintptr_t)a;
				live_guard = 0;
				live_guard_thread = 0;
				virq_off = 0;
				deliver_pending();
				snprintf(out, sizeof(out), "! [%#x] = %#x\r\n",
					 a, val);
			} else {
				live_guard = 0;
				live_guard_thread = 0;
				virq_off = 0;
				deliver_pending();
				snprintf(
					out, sizeof(out),
					"! fault reading %#x (sig %d at %#x)\r\n",
					a, live_guard_sig, live_guard_fa);
			}
		}
	} else if (n == 3 && !strcmp(f[0], "set")) {
		uint32_t a = 0, v = 0;

		if (!parse_u32(f[1], &a) || !parse_u32(f[2], &v) ||
		    !live_write_ok(a)) {
			snprintf(out, sizeof(out),
				 "! refused: bad write address %s\r\n", f[1]);
		} else {
			virq_off = 1;
			live_guard_sig = 0;
			live_guard_fa = 0;
			live_guard_thread = TX_CUR;
			if (!sigsetjmp(live_jb, 1)) {
				live_guard = 1;
				*(volatile uint32_t *)(uintptr_t)a = v;
				live_guard = 0;
				live_guard_thread = 0;
				virq_off = 0;
				deliver_pending();
				snprintf(out, sizeof(out), "! [%#x] := %#x\r\n",
					 a, v);
			} else {
				live_guard = 0;
				live_guard_thread = 0;
				virq_off = 0;
				deliver_pending();
				snprintf(
					out, sizeof(out),
					"! fault writing %#x (sig %d at %#x)\r\n",
					a, live_guard_sig, live_guard_fa);
			}
		}
	} else if (n == 4 && !strcmp(f[0], "dump")) {
		uint32_t a = 0, len = 0;
		int bad = !parse_u32(f[1], &a) || !parse_u32(f[2], &len) ||
			  !len || (len & 3u) || len > sizeof(live_dumpbuf) ||
			  !live_read_ok(a) || !live_read_ok(a + len - 4);

		if (bad) {
			snprintf(out, sizeof(out),
				 "! refused: bad dump %s:%s\r\n", f[1], f[2]);
		} else {
			int fd = open(f[3], O_WRONLY | O_CREAT | O_TRUNC, 0644);

			if (fd < 0) {
				snprintf(out, sizeof(out),
					 "! dump open %s: %s\r\n", f[3],
					 strerror(errno));
			} else {
				ssize_t w = -1;

				virq_off = 1;
				live_guard_sig = 0;
				live_guard_fa = 0;
				live_guard_thread = TX_CUR;
				if (!sigsetjmp(live_jb, 1)) {
					live_guard = 1;
					for (uint32_t off = 0; off < len; off += 4)
						*(volatile uint32_t *)(live_dumpbuf + off) =
							*(volatile uint32_t *)(uintptr_t)(a + off);
					live_guard = 0;
					live_guard_thread = 0;
					virq_off = 0;
					deliver_pending();
					w = write(fd, live_dumpbuf, len);
					snprintf(out, sizeof(out),
						 "! dumped %#x+%#x to %s (%zd)\r\n",
						 a, len, f[3], w);
				} else {
					live_guard = 0;
					live_guard_thread = 0;
					virq_off = 0;
					deliver_pending();
					snprintf(out, sizeof(out),
						 "! fault in dump %#x (sig %d at %#x)\r\n",
						 a, live_guard_sig, live_guard_fa);
				}
				close(fd);
			}
		}
	} else if (n == 1 && !strcmp(f[0], "rtprof")) {
		virq_off = 1;
		rtp_report(0);
		virq_off = 0;
		deliver_pending();
		snprintf(out, sizeof(out), "! rtprof %s\r\n",
			 rtp ? "written to the log" : "off (MOCORD_RTPROF=1)");
	} else {
		snprintf(out, sizeof(out), "! bad command\r\n");
	}
	virq_off = 1;
	printf("  %s", out);
	fflush(stdout);
	virq_off = 0;
	deliver_pending();
	cli_send(who, out, strlen(out));
}

static long serve_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000L + t.tv_nsec / 1000000;
}

/*
 * serve:PORT  AT commands over TCP while stock runs (txrun:0 = until killed).
 * Up to NCLI clients. Each line a client sends goes to stock's AT task; one
 * AT command is in flight at a time (stock has one AT channel here), the
 * answer goes back to the client that sent it, and other clients' lines wait
 * until its final result code (or 60 s); after an SMS prompt the same
 * client's next line is the text (mocord_at.h). Unsolicited lines go to every
 * client. A stock thread polls the sockets: Linux calls must not block inside
 * a stock thread.
 */
static void at_to_stock(const char *s, size_t n)
{
	((uint32_t (*)(uint32_t, uint32_t, const char *))ATC_RECEIVE)(AT_LINK,
								      n, s);
}

/* stock waits for SMS text nobody will send: ESC cancels the input */
static void at_cancel_text(const char *why)
{
	virq_off = 1;
	printf("  AT: SMS text input cancelled (%s)\n", why);
	fflush(stdout);
	virq_off = 0;
	deliver_pending();
	at_to_stock("\x1b", 1);
}

static void serve_entry(uint32_t arg)
{
	static char line[NCLI][300];
	static size_t len[NCLI];
	static int ready[NCLI]; /* a complete AT line waits in line[i] */
	int rr = 0, esc, text;
	long last_act = serve_ms();

	(void)arg;
	for (;;) {
		int fd = accept4(srv_fd, NULL, NULL, SOCK_NONBLOCK);
		int busy = 0;

		if (fd >= 0) {
			int i;

			busy = 1;
			for (i = 0; i < NCLI && (cli[i] >= 0 || i == pty_slot);
			     i++)
				;
			if (i == NCLI) {
				close(fd); /* full */
			} else {
				cli[i] = fd;
				cli_sim[i] = 0;
				len[i] = 0;
				ready[i] = 0;
			}
		}
		/* no final result: don't block the others forever. The route state is
		 * shared with h_mux_write (a hook, run from stock's AT task): change it
		 * with virtual interrupts off so no answer lands halfway. */
		virq_off = 1;
		esc = at_route_expire(&atr, serve_ms());
		virq_off = 0;
		deliver_pending();
		if (esc)
			at_cancel_text("no text within 60 s");
		for (int i = 0; i < NCLI; i++) {
			char c;
			int dead = 0;

			while (cli[i] >= 0 && !ready[i]) {
				ssize_t k = read(cli[i], &c, 1);

				if (k == 0) {
					dead = 1;
					break;
				}
				if (k < 0) {
					if (errno == EINTR)
						continue;
					if (errno != EAGAIN &&
					    errno != EWOULDBLOCK)
						dead = 1;
					break;
				}
				busy = 1;
				if (c == '\r')
					continue;
				if (c != '\n') {
					if (len[i] + 2 < sizeof(line[i]))
						line[i][len[i]++] = c;
					continue;
				}
				line[i][len[i]] = 0;
				if (line[i][0] ==
				    '!') { /* live mocord command, answered now */
					serve_cmd(line[i] + 1, i);
					len[i] = 0;
					continue;
				}
				if (len[i])
					ready[i] = 1;
			}
			if (cli[i] >= 0 && dead &&
			    i != pty_slot) { /* client gone or reset */
				busy = 1;
				close(cli[i]);
				cli[i] = -1;
				ready[i] = 0;
				len[i] = 0;
				virq_off = 1;
				esc = at_route_gone(&atr, i, serve_ms());
				virq_off = 0;
				deliver_pending();
				if (esc)
					at_cancel_text(
						"client left at the prompt");
			}
		}
		/* send one waiting AT line, clients in turn */
		for (int j = 0; j < NCLI && at_route_free(&atr); j++) {
			int i = (rr + j) % NCLI;

			if (!ready[i])
				continue;
			busy = 1;
			line[i][len[i]++] = '\r';
			line[i][len[i]] = 0;
			/* whatever piled up on the tty while nobody read it is stale:
			 * drop it so the answer is what the reader sees next */
			if (i == pty_slot && pty_sl >= 0)
				tcflush(pty_sl, TCIFLUSH);
			/* owner first: stock may answer before ATC_RECEIVE returns */
			virq_off = 1;
			at_route_send(&atr, i, serve_ms());
			virq_off = 0;
			deliver_pending();
			at_select_sim(cli_sim[i]);
			at_to_stock(line[i], len[i]);
			ready[i] = 0;
			len[i] = 0;
			rr = i + 1;
		}
		/* a line typed after the SMS prompt belongs to the same command */
		virq_off = 1;
		text = at_route_wants_text(&atr) && ready[atr.owner] ?
			       atr.owner :
			       -1;
		if (text >= 0)
			at_route_text(&atr, serve_ms());
		virq_off = 0;
		deliver_pending();
		if (text >= 0) {
			int i = text;

			busy = 1;
			line[i][len[i]++] = '\r';
			line[i][len[i]] = 0;
			at_select_sim(cli_sim[i]);
			at_to_stock(line[i], len[i]);
			ready[i] = 0;
			len[i] = 0;
		}
		if (busy || !at_route_free(&atr))
			last_act = serve_ms();
		/* 20 ms while active/calling, 100 ms when idle to reduce ThreadX wakeups */
		((uint32_t (*)(uint32_t))TX_THREAD_SLEEP)(
			serve_ms() - last_act < 2000 ? 20 : 100);
	}
}

static void serve_start(unsigned port)
{
	typedef uint32_t (*create_fn)(void *, const char *, void (*)(uint32_t),
				      uint32_t, void *, uint32_t, uint32_t,
				      uint32_t, uint32_t, uint32_t);
	static uint8_t cb[0x200], stack[0x8000];
	const char *bind_all = getenv("MOCORD_BIND_ALL");
	int any = bind_all && *bind_all && strcmp(bind_all, "0");
	struct sockaddr_in a = {
		.sin_family = AF_INET,
		.sin_port = htons(port),
		.sin_addr.s_addr = htonl(any ? INADDR_ANY : INADDR_LOOPBACK),
	};
	int one = 1;

	srv_fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
	if (srv_fd < 0)
		die("serve port %u: %s", port, strerror(errno));
	setsockopt(srv_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	if (bind(srv_fd, (struct sockaddr *)&a, sizeof(a)) ||
	    listen(srv_fd, NCLI))
		die("serve port %u: %s", port, strerror(errno));
	/* the same AT channel as a serial device, like a USB modem's AT port:
	 * a pty whose slave is linked to /dev/ttyMODEM0 (raw, no echo). mocord
	 * keeps the slave open itself so the master never sees a hang-up. */
	{
		int m = posix_openpt(O_RDWR | O_NOCTTY | O_NONBLOCK), sl;
		const char *name;
		struct termios t;

		if (m >= 0 && !grantpt(m) && !unlockpt(m) &&
		    (name = ptsname(m)) &&
		    (sl = open(name, O_RDWR | O_NOCTTY)) >= 0) {
			tcgetattr(sl, &t);
			cfmakeraw(&t);
			tcsetattr(sl, TCSANOW, &t);
			chmod(name, 0660);
			unlink("/dev/ttyMODEM0");
			if (symlink(name, "/dev/ttyMODEM0"))
				printf("  /dev/ttyMODEM0: %s\n",
				       strerror(errno));
			pty_slot = NCLI - 1;
			pty_sl = sl;
			cli[pty_slot] = m;
			printf("  AT commands on /dev/ttyMODEM0 (%s)\n", name);
		} else {
			printf("  no AT tty: %s\n", strerror(errno));
		}
	}
	((create_fn)TX_THREAD_CREATE)(cb, "mocord serve", serve_entry, 0, stack,
				      sizeof(stack), 221, 221, 0, 1);
	printf("  AT commands on TCP %s:%u\n", any ? "0.0.0.0" : "127.0.0.1",
	       port);
}

#if 0 /* sibling data bridge (TUN/DSM) omitted in the INOI port */
/*
 * Mobile data: stock's DSM layer <-> a Linux TUN interface (docs/connectivity.md). Stock's
 * own TCP/IP stack is bypassed: uplink IP packets read from the TUN device go
 * into 0x80faae24(sim, buf, len, cid) from a stock thread; downlink packets,
 * which all radio technologies deliver through 0x80fa89b4 (and 0x81063566),
 * are written to the TUN device. "tun:CID" before txrun; the interface is
 * mdm0, configured by the caller once the context is active (AT+CGPADDR).
 */
#define DSM_UPLINK 0x80FAAE25u
#define DSM_FREE_CHAIN 0x812D4C0Fu

/*
 * A chain can carry one IP packet split over several buffers: stock's
 * downlink buffers hold about 1000 bytes, so every packet over that came out
 * as two broken TUN packets (2026-11-14: ping -s 972 passed, -s 980 and all
 * full-size TCP segments were lost). Join buffers until the IPv4 total
 * length is reached; anything else goes out one buffer per packet as before.
 */
static uint8_t tun_pkt[2048];

static void tun_deliver(uint32_t first)
{
	uint32_t have = 0, want = 0;

	for (uint32_t p = first; p; p = *(uint32_t *)(uintptr_t)p) {
		const uint8_t *data = (const uint8_t *)(uintptr_t)*(uint32_t *)(uintptr_t)(p + 8);
		uint32_t len = *(uint32_t *)(uintptr_t)(p + 0xC);

		if (!data || !len) {
			tun_down_dropped++;
			continue;
		}
		if (!have) {
			want = (len >= 4 && (data[0] >> 4) == 4) ? (uint32_t)data[2] << 8 | data[3] : len;
			if (want <= len || want > sizeof(tun_pkt)) {
				/* whole packet in this buffer (or not IPv4 / too big to join) */
				if (tun_fd >= 0 && write(tun_fd, data, len) == (ssize_t)len)
					tun_down++;
				else
					tun_down_dropped++;
				continue;
			}
		}
		if (have + len > sizeof(tun_pkt)) {
			tun_down_dropped++;
			have = 0;
			continue;
		}
		memcpy(tun_pkt + have, data, len);
		have += len;
		if (have >= want) {
			if (tun_fd >= 0 && write(tun_fd, tun_pkt, want) == (ssize_t)want)
				tun_down++;
			else
				tun_down_dropped++;
			have = 0;
		}
	}
	if (have)
		tun_down_dropped++;
	if (first)
		((void (*)(uint32_t))DSM_FREE_CHAIN)(first);
}

/* raw hooks (they call stock's free, which may wait): caller's stack */
static uint32_t h_dsm_down(uint32_t msg)		/* 0x80fa89b4(msg) */
{
	tun_deliver(*(uint32_t *)(uintptr_t)(msg + 8));
	return 0;
}

static uint32_t h_dsm_down_chain(uint32_t sim, uint32_t cid, uint32_t chain)	/* 0x81063566 */
{
	(void)sim; (void)cid;
	tun_deliver(chain);
	return 0;
}

static void tun_entry(uint32_t arg)
{
	static uint8_t pkt[2048];
	uint64_t last_tx = 0;

	(void)arg;
	for (;;) {
		ssize_t n = read(tun_fd, pkt, sizeof(pkt));

		if (n > 0) {
			tun_up++;
			last_tx = serve_ms();
			((uint32_t (*)(uint32_t, void *, uint32_t, uint32_t))DSM_UPLINK)(tun_sim, pkt, n, tun_cid);
			continue;
		}
		/* 10 ms while traffic is flowing, 80 ms when idle to cut wakeups */
		uint32_t nap = (serve_ms() - last_tx < 2000) ? 10 : 80;
		((uint32_t (*)(uint32_t))TX_THREAD_SLEEP)(nap);
	}
}

static void tun_start(uint32_t cid)
{
	typedef uint32_t (*create_fn)(void *, const char *, void (*)(uint32_t), uint32_t,
				      void *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
	static uint8_t cb[0x200], stack[0x8000];
	struct ifreq ifr = { .ifr_flags = IFF_TUN | IFF_NO_PI };

	strcpy(ifr.ifr_name, "mdm0");
	tun_fd = open("/dev/net/tun", O_RDWR | O_NONBLOCK);
	if (tun_fd < 0 || ioctl(tun_fd, TUNSETIFF, &ifr)) {
		printf("  /dev/net/tun: %s (no data bridge; needs a kernel with CONFIG_TUN)\n",
		       strerror(errno));
		if (tun_fd >= 0)
			close(tun_fd);
		tun_fd = -1;
		return;
	}
	tun_cid = cid;
	((create_fn)TX_THREAD_CREATE)(cb, "mocord tun", tun_entry, 0, stack, sizeof(stack),
				      190, 190, 0, 1);
	printf("  data bridge: PDP context %u <-> Linux interface mdm0\n", cid);
}
#endif /* data bridge */

/* PC self-test: two threads made by stock's own tx_thread_create */
static volatile int txtest_done;
static char txtest_log[256];

static void txtest_entry(uint32_t id)
{
	for (int i = 0; i < 5; i++) {
		size_t n = strlen(txtest_log);

		if (n + 12 < sizeof(txtest_log)) {
			struct timespec t;

			clock_gettime(CLOCK_MONOTONIC, &t);
			sprintf(txtest_log + n, "%c%d@%ld ", (int)id, i,
				(long)((t.tv_sec % 100) * 1000 +
				       t.tv_nsec / 1000000));
		}
		((uint32_t (*)(uint32_t))TX_THREAD_SLEEP)(id == 'A' ? 30 : 50);
	}
	txtest_done++;
	for (;;)
		((uint32_t (*)(uint32_t))TX_THREAD_SLEEP)(1000);
}

static void tx_test(void)
{
	typedef uint32_t (*create_fn)(void *, const char *, void (*)(uint32_t),
				      uint32_t, void *, uint32_t, uint32_t,
				      uint32_t, uint32_t, uint32_t);
	static uint8_t cb[2][0x200];
	static uint8_t stacks[2][0x4000];

	for (int i = 0; i < 2; i++) {
		uint32_t r = ((create_fn)TX_THREAD_CREATE)(
			cb[i], i ? "test B" : "test A", txtest_entry,
			i ? 'B' : 'A', stacks[i], sizeof(stacks[i]), 10 + i,
			10 + i, 0, 1);

		printf("  tx_thread_create %c -> %u\n", 'A' + i, r);
	}
	tx_run(400);
	printf("  order: %s(%d threads finished)\n", txtest_log, txtest_done);
}

__asm__("	.text\n"
	"	.arm\n"
	"	.align 2\n"
	"	.global hook_common\n"
	"	.type hook_common, %function\n"
	"hook_common:\n" /* ip = the C hook; r0..r3 its arguments */
	"	push {r4, r5, r6, lr}\n"
	"	mov r4, sp\n"
	"	ldr r5, =hook_caller_sp\n"
	"	str r4, [r5]\n"
	"	ldr r5, =in_hook\n"
	"	ldr r6, [r5]\n"
	"	cmp r6, #0\n"
	"	bne 2f\n"
	/* A hook called from a Linux signal handler is already running on
	 * the signal stack: switching to hook_stack_top would make a nested
	 * signal frame land at the signal-stack top, overlapping the active
	 * handler.  Stay on the signal stack when SP is already inside it. */
	"	ldr lr, =sigstack_lo\n"
	"	ldr lr, [lr]\n"
	"	cmp r4, lr\n"
	"	blo 3f\n"
	"	ldr lr, =sigstack_hi\n"
	"	ldr lr, [lr]\n"
	"	cmp r4, lr\n"
	"	blo 2f\n"
	"3:	ldr lr, =hook_stack_top\n"
	"	ldr sp, [lr]\n"
	"2:	add r6, r6, #1\n"
	"	str r6, [r5]\n"
	"	ldr r5, =hook_frame_sp\n"
	"	str r4, [r5, r6, lsl #2]\n"
	"	ldr r6, =hook_fn\n"
	"	str ip, [r6]\n"
	"	bl hook_dispatch\n"
	"	ldr r5, =in_hook\n"
	"	ldr r6, [r5]\n"
	"	sub r6, r6, #1\n"
	"	str r6, [r5]\n"
	"	mov sp, r4\n"
	"	cmp r6, #0\n"
	"	bne 1f\n"
	"	ldr r5, =irq_pending\n"
	"	ldr r5, [r5]\n"
	"	cmp r5, #0\n"
	"	beq 1f\n"
	"	push {r0, r1}\n"
	"	bl deliver_pending\n"
	"	pop {r0, r1}\n"
	"1:	pop {r4, r5, r6, pc}\n"
	"	.ltorg\n"
	"	.thumb\n");
extern void hook_common(void);

/* hook_common calls every non-raw hook through here: with MOCORD_RTPROF, a
 * hook that runs 3 ms or more (interrupts are held meanwhile) is logged with
 * its address and the stock caller (docs/lte.md: a 22 ms stretch killed the LTE DSP) */
uint32_t hook_fn;
uint64_t hook_dispatch(uint32_t a, uint32_t b, uint32_t c, uint32_t d);
static unsigned long hook_slow_n;
static uint32_t hook_lr_at_depth(void)
{
	int d = in_hook;

	if (d > 0 && d < HOOK_DEPTH_MAX && hook_frame_sp[d])
		return ((const uint32_t *)(uintptr_t)hook_frame_sp[d])[3];
	if (hook_caller_sp)
		return ((const uint32_t *)(uintptr_t)hook_caller_sp)[3];
	return 0;
}

uint64_t hook_dispatch(uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
	uint32_t fn = hook_fn, sp = hook_caller_sp, f0;
	uint64_t t0, r;

	if (!rtp)
		return ((uint64_t (*)(uint32_t, uint32_t, uint32_t, uint32_t))(
			uintptr_t)fn)(a, b, c, d);
	f0 = DSP_SLEEP_FLAG;
	t0 = rtp_now();
	r = ((uint64_t (*)(uint32_t, uint32_t, uint32_t, uint32_t))(
		uintptr_t)fn)(a, b, c, d);
	t0 = rtp_now() - t0;
	if (t0 >= 3000) {
		hook_slow_n++;
		rtp_log(EV_LONG2 + 4, fn, (uint32_t)t0);
		rtp_log(EV_LONG2 + 5, ((const uint32_t *)(uintptr_t)sp)[3], a);
		rtp_log(14, f0, DSP_SLEEP_FLAG);
		if (hook_slow_n <= 20)
			printf("  slow hook %#x(%#x, %#x, %#x) %llu us, caller %#x\n",
			       fn, a, b, c, (unsigned long long)t0,
			       ((const uint32_t *)(uintptr_t)sp)[3]);
	}
	return r;
}

#include "mocord_trace.h"

static const struct {
	const char *name;
	void *fn;
	int raw; /* 0: Thumb via hook_common, 1: direct, 2: direct ARM */
} impls[] = {
	{ "isr_reg", h_isr_reg, 0 },
	{ "irq_enable", h_irq_enable, 0 },
	{ "irq_disable", h_irq_disable, 0 },
	{ "zero", h_zero, 0 },
	{ "cm_diag", h_cm_diag, 0 },
	{ "trace", h_trace, 0 },
	{ "printf", h_printf, 0 },
	{ "sprintf", h_sprintf, 0 },
	{ "sleep", h_sleep, 1 },
	{ "assert", h_assert, 0 },
	{ "irq_off", h_zero, 0 },
	{ "irq_restore", h_zero, 0 },
	{ "nv_size", h_nv_size, 0 },
	{ "nv_read", h_nv_read, 0 },
	{ "nv_write", h_nv_write, 0 },
	/* INOI CP NV init 0x80a3ad6a: skip (returning 0 leaves all NV ready
	 * flags clear and every consumer degrades cleanly; evidence note). */
	{ "nv_init", h_zero, 0 },
	{ "format_fail", h_format_fail, 0 },
	{ "tr_d", h_tr_d, 0 },
	{ "tr_f", h_tr_f, 0 },
	{ "tr_0", h_tr_0, 0 },
	{ "tr_w", h_tr_w, 0 },
	{ "tr_e", h_tr_e, 0 },
	{ "tr_r", h_tr_r, 0 },
	{ "tx_sysret", h_tx_sysret, 1 },
	{ "tx_intctl", h_tx_intctl, 0 },
	{ "mux_write", h_mux_write, 0 },
	{ "mem_set", h_mem_set, 0 },
	{ "sio_read", h_sio_read, 1 },
	{ "tx_timer_set", h_tx_timer_set, 0 },
	{ "tick_read", h_tick_read, 0 },
	{ "gpta_wait", h_gpta_wait_ready, 0 },
	{ "wrcc_cb", h_wrcc_cb, 0 },
	{ "workmode_set", h_workmode_set, 0 },
	{ "rf_temp", h_rf_temp, 0 },
	{ "srch_result", h_srch_result, 0 },
	{ "srch_reset", h_srch_reset, 0 },
	{ "srch_init", h_srch_init, 0 },
	{ "srch_store", h_srch_store, 0 },
	{ "srch_step", h_srch_step, 0 },
	{ "srch_eval", h_srch_eval, 0 },
	{ "srch_start", h_srch_start, 0 },
	{ "srch_req", h_srch_req, 0 },
	{ "srch_msg", h_srch_msg, 0 },
	{ "srch_wrap5a", h_srch_wrap_5a, 0 },
	{ "srch_wrap5b", h_srch_wrap_5b, 0 },
	{ "srch_wrap5c", h_srch_wrap_5c, 0 },
	{ "srch_disp", h_srch_disp, 0 },
	{ "srch_iram_eval", h_srch_iram_eval, 0 },
	{ "flag_set", h_flag_set, 0 },
	{ "wslp_main", h_wslp_main, 0 },
	{ "wslp_8296", h_wslp_8296, 0 },
	{ "wslp_83ca", h_wslp_83ca, 0 },
	{ "wslp_8628", h_wslp_8628, 0 },
	{ "wslp_809c", h_wslp_809c, 0 },
	{ "wslp_8966", h_wslp_8966, 0 },
	{ "wslp_a3e6", h_wslp_a3e6, 0 },
	{ "wslp_14b8e", h_wslp_14b8e, 0 },
	{ "wslp_freeevt", h_wslp_freeevt, 0 },
	{ "srch_407a", h_srch_proc407a, 0 },
	{ "srch_4012", h_srch_proc4012, 0 },
	{ "m_c42", h_m_c42, 0 },
	{ "m_dc6", h_m_dc6, 0 },
	{ "m_f88", h_m_f88, 0 },
	{ "m_710", h_m_710, 0 },
	{ "iram_req", h_iram_req, 0 },
	{ "iram_cfg", h_iram_cfg, 0 },
	{ "iram_b0", h_iram_b0, 0 },
	{ "iram_b1", h_iram_b1, 0 },
	{ "iram_b2", h_iram_b2, 0 },
	{ "iram_b3", h_iram_b3, 0 },
	{ "iram_b4", h_iram_b4, 0 },
	{ "adi_read", h_adi_read, 0 },
	{ "adi_read_raw", h_adi_read_raw, 0 },
	{ "adi_write", h_adi_write, 0 },
	{ "rtc_wait", h_rtc_wait, 0 },
	{ "nand_read", h_nand_read, 0 },
	{ "nand_page", h_nand_page_read, 0 },
	{ "bml_read", h_bml_read, 1 },
	{ "ldo_off", h_ldo_off, 1 },
	{ "alloc", h_alloc, 0 },
	{ "sci_alloc", h_sci_alloc, 0 },
	{ "free", h_zero, 0 },
	{ "os_fatal", h_os_fatal, 0 },
	{ "simtr_ccd2", h_simtr_ccd2, 1 },
	{ "simtr_aafc", h_simtr_aafc, 1 },
	{ "simtr_aa72", h_simtr_aa72, 1 },
	{ "simtr_df7e", h_simtr_df7e, 1 },
	{ "simtr_dir", h_simtr_dir, 1 },
};

/* Patch a Thumb function entry with "ldr.w pc, [pc, #k]" and the address. */
static struct {
	uint32_t at;
	char name[20];
	uint8_t orig[12];
	void *stub; /* reinstall target: stub for raw=0, fn for raw=1/2 */
	int raw;
} hooked[128];
static unsigned n_hooked;

static void hook(uint32_t at, void *fn);

/* Patch a normal ARM function entry with the classic ARM veneer
 * "ldr pc, [pc, #-4]; .word target".  Unlike hook() (Thumb), the hooked
 * function can be restored and called through call_thumb_orig(). */
static void hook_arm(uint32_t at, void *fn)
{
	uint32_t *p = (uint32_t *)(uintptr_t)at;

	p[0] = 0xE51FF004u;
	p[1] = (uint32_t)(uintptr_t)fn;
	__builtin___clear_cache((char *)p, (char *)p + 8);
}

static void call_thumb_rehook(uint32_t at, unsigned i)
{
	if (hooked[i].raw == 2)
		hook_arm(at & ~3u, hooked[i].stub);
	else
		hook(at, hooked[i].stub);
}

static uint32_t call_thumb_orig(uint32_t at, void *rehook,
				uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
	uint32_t *p = (uint32_t *)(uintptr_t)(at & ~1u);
	unsigned i;
	uint32_t ret;

	(void)rehook;
	for (i = 0; i < n_hooked; i++)
		if (hooked[i].at == at || hooked[i].at == (at & ~1u))
			break;
	if (i == n_hooked)
		return 0;
	memcpy(p, hooked[i].orig, 12);
	__builtin___clear_cache((char *)p, (char *)p + 12);
	ret = ((uint32_t (*)(uint32_t, uint32_t, uint32_t, uint32_t))(
		       uintptr_t)(at | 1u))(a, b, c, d);
	call_thumb_rehook(at, i);
	return ret;
}

static uint64_t call_thumb_orig64(uint32_t at, void *rehook,
				  uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
	uint32_t *p = (uint32_t *)(uintptr_t)(at & ~1u);
	unsigned i;
	uint64_t ret;

	(void)rehook;
	for (i = 0; i < n_hooked; i++)
		if (hooked[i].at == at || hooked[i].at == (at & ~1u))
			break;
	if (i == n_hooked)
		return 0;
	memcpy(p, hooked[i].orig, 12);
	__builtin___clear_cache((char *)p, (char *)p + 12);
	ret = ((uint64_t (*)(uint32_t, uint32_t, uint32_t, uint32_t))(
		       uintptr_t)(at | 1u))(a, b, c, d);
	call_thumb_rehook(at, i);
	return ret;
}

static void hook(uint32_t at, void *fn)
{
	uint16_t *p = (uint16_t *)at;
	uint32_t target = (uint32_t)(uintptr_t)fn;

	if (!(at & 3) && *(uint32_t *)(uintptr_t)at == 0xE51FF004u) {
		/* an ARM veneer "ldr pc, [pc, #-4]; .word target" (the kernel's
		 * calls into the user image): swap its target */
		memcpy((void *)(uintptr_t)(at + 4), &target, 4);
		return;
	}

	if (at & 2) {
		p[0] = 0xF8DF;
		p[1] = 0xF004;
		p[2] = 0xBF00; /* literal at at + 6 */
		memcpy(p + 3, &target, 4);
	} else {
		p[0] = 0xF8DF;
		p[1] = 0xF000; /* literal at at + 4 */
		memcpy(p + 2, &target, 4);
	}
	__builtin___clear_cache((char *)at, (char *)at + 12);
}

static void *make_hook_stub(void *fn)
{
	static uint32_t *stubs;
	static unsigned used;
	void *p;

	if (!stubs) {
		stubs = mmap(NULL, 0x4000, PROT_READ | PROT_WRITE | PROT_EXEC,
			     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (stubs == MAP_FAILED)
			die("stub page: %s", strerror(errno));
	}
	if (used + 4 > 0x4000 / 4)
		die("too many hooks");
	stubs[used] = 0xE59FC000; /* ldr ip, [pc]     */
	stubs[used + 1] = 0xE59FF000; /* ldr pc, [pc]     */
	stubs[used + 2] = (uint32_t)(uintptr_t)fn;
	stubs[used + 3] = (uint32_t)(uintptr_t)hook_common;
	__builtin___clear_cache((char *)&stubs[used], (char *)&stubs[used + 4]);
	p = &stubs[used];
	used += 4;
	return p;
}

#if 0 /* sibling spy diagnostics omitted in the INOI port */
/* spy:ADDR (up to 4): log a stock function's arguments, then run it unchanged
 * (the entry is unpatched for the call and patched again after). Made for the
 * LTE security engine's command writers 0x8183FCAE / 0x8183FDBC (docs/lte.md):
 * r0 = the 40-byte job descriptor; the dump says for each pointer field
 * whether it is physical memory the engine can reach (/dev/mem, below
 * 0x80E65000) or mocord-private memory (stock code/data/pool: the engine
 * would read Linux's RAM at that physical address). */
#define SPY_MAX 4
static uint32_t spy_at[SPY_MAX];
static uint8_t spy_orig[SPY_MAX][12];
static void *spy_stub[SPY_MAX];
static unsigned spy_calls[SPY_MAX];

static const char *spy_where(uint32_t a)
{
	if (a == 0xFFFFFFFFu || a == 0)
		return "none";
	if (a >= 0x80000000u && a < 0x80E65000u)
		return "phys";
	if (a >= 0x80E65000u && a < 0x826B7000u)
		return "PRIVATE(stock data)";
	if (a >= 0x84100000u && a < 0x84900000u)
		return "PRIVATE(pool)";
	if (a >= 0x826B7000u && a < 0x83FE0000u)
		return "PRIVATE(stock heap)";
	if (a >= 0x2000 && a < 0x20000)
		return "iram";
	return "?";
}

/* a page of the lazily populated stock heap that was never touched: reading it
 * would only show zeros, but skip it anyway (no need to fault pages in) */
static int mincore_miss(uint32_t a)
{
	unsigned char v = 0;

	return mincore((void *)(uintptr_t)(a & ~(PG - 1)), PG, &v) || !(v & 1);
}

static int spy_readable(uint32_t a, uint32_t len)
{
	return (a >= 0x80000000u && a + len <= 0x826B7000u) ||
	       (a >= 0x826B7000u && a + len <= 0x83FE0000u && !mincore_miss(a)) ||
	       (a >= 0x84100000u && a + len <= 0x84900000u);
}

static void spy_hexdump(const char *what, uint32_t a, uint32_t len)
{
	if (!spy_readable(a, len))
		return;
	printf("    %s @%#x:", what, a);
	for (uint32_t i = 0; i < len; i++)
		printf(" %02x", ((volatile uint8_t *)(uintptr_t)a)[i]);
	printf("\n");
}

static uint32_t spy_call(int i, uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3);
static uint32_t h_spy0(uint32_t a, uint32_t b, uint32_t c, uint32_t d) { return spy_call(0, a, b, c, d); }
static uint32_t h_spy1(uint32_t a, uint32_t b, uint32_t c, uint32_t d) { return spy_call(1, a, b, c, d); }
static uint32_t h_spy2(uint32_t a, uint32_t b, uint32_t c, uint32_t d) { return spy_call(2, a, b, c, d); }
static uint32_t h_spy3(uint32_t a, uint32_t b, uint32_t c, uint32_t d) { return spy_call(3, a, b, c, d); }
static void *const spy_fn[SPY_MAX] = { h_spy0, h_spy1, h_spy2, h_spy3 };
static void hook(uint32_t at, void *fn);

static uint32_t spy_call(int i, uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3)
{
	uint32_t at = spy_at[i], ret;

	if (spy_calls[i]++ < 24) {
		printf("  spy %#x(%#x, %#x, %#x, %#x) call %u\n", at, r0, r1, r2, r3, spy_calls[i]);
		if (spy_readable(r0, 40)) {
			const volatile uint32_t *w = (const volatile uint32_t *)(uintptr_t)r0;

			spy_hexdump("r0", r0, 40);
			for (int k = 1; k <= 9; k++)
				if (k != 5 && k != 6)	/* +20..+27: byte fields */
					printf("    +%d = %#x %s\n", 4 * k, w[k], spy_where(w[k]));
			if (w[3] != 0xFFFFFFFFu) spy_hexdump("key[+12]", w[3], 16);
			if (w[4] != 0xFFFFFFFFu) spy_hexdump("key[+16]", w[4], 16);
			for (int k = 7; k <= 8; k++) {	/* input / output: HW link lists? */
				const volatile uint32_t *l = (const volatile uint32_t *)(uintptr_t)w[k];

				if (!spy_readable(w[k], 32))
					continue;
				spy_hexdump(k == 7 ? "in[+28]" : "out[+32]", w[k], 32);
				for (int j = 0; j < 8; j++)
					if (spy_readable(l[j], 32) && l[j] != w[k]) {
						printf("    ->word %d %#x %s\n", j, l[j], spy_where(l[j]));
						spy_hexdump("     ", l[j], 32);
					}
			}
		}
	}
	{
		int prev_virq = virq_off;

		virq_off = 1;
		memcpy((void *)(uintptr_t)at, spy_orig[i], 12);
		__builtin___clear_cache((char *)(uintptr_t)at, (char *)(uintptr_t)at + 12);
		ret = ((uint32_t (*)(uint32_t, uint32_t, uint32_t, uint32_t))(uintptr_t)(at | 1))(r0, r1, r2, r3);
		hook(at, spy_stub[i]);
		virq_off = prev_virq;
	}
	return ret;
}
#endif /* spy */

#if 0 /* sibling LTE secbounce/adxwait/adxdrop features omitted in the INOI port */
/* secbounce (LTE, docs/lte.md): the SEC engine is a DMA master. Stock hands it
 * link-list nodes {0, 0, data, len, len, 0, ctx, 0} and data in its heap, which
 * under mocord is private memory: physically those addresses are Linux's RAM,
 * and the engine never completes. This hook copies each command's input node
 * and data into a slot of a bounce area in physical memory nobody uses (the
 * first part of stock's kernel image as loaded by the boot, 0x80FF0000; mocord
 * runs a private copy of that code), points the command there, and copies the
 * output back when stock takes the job's status (h_secstatus), or with
 * secbounce:all on every engine signal (sec_check, the first version). */
#define SECB_PHYS 0x80FE0000u
#define SECB_SLOTS 8
#define SECB_SLOT 0x4000u
#define SECB_MAX_NODES 16
/* secb: uncached /dev/mem mapping of the bounce area (declared above) */
static struct {
	uint32_t out_node[SECB_MAX_NODES], out_data[SECB_MAX_NODES], len[SECB_MAX_NODES], out_boff[SECB_MAX_NODES];
	unsigned n_out;
	uint8_t mod, ctx;
	int busy;
} secb_job[SECB_SLOTS];
static uint8_t secb_orig[12], secs_orig[12];
static void *secb_stub, *secs_stub;
static uint32_t h_secbounce(uint32_t d, uint32_t mod, uint32_t c, uint32_t e);
static void secb_retire(int k);

/* Walk a 2D scatter-gather list (n[0]=nextPdu, n[1]=nextSegment) into a bounce
 * slot, rewriting links and data pointers to physical addresses in pslot. */
static int secb_copy_list(uint32_t head, volatile uint8_t *slot, uint32_t pslot,
			  uint32_t *off_p, int is_out, int slot_idx)
{
	uint32_t cur_pdu = head, prev_pdu_off = ~0u;
	unsigned pdu_count = 0;

	while (cur_pdu) {
		uint32_t cur_seg = cur_pdu, prev_seg_off = ~0u, pdu_head_off = ~0u;

		while (cur_seg) {
			const uint32_t *n = (const uint32_t *)(uintptr_t)cur_seg;
			uint32_t node_off, data_off, slen;

			if (++pdu_count > SECB_MAX_NODES || !spy_readable(cur_seg, 32))
				return 0;
			slen = n[3];
			if (!slen || slen > 0x2800u || !spy_readable(n[2], slen))
				return 0;
			node_off = (*off_p + 63u) & ~63u;
			data_off = (node_off + 32u + 63u) & ~63u;
			if (data_off + slen > SECB_SLOT)
				return 0;
			*off_p = data_off + slen;

			volatile uint32_t *b = (volatile uint32_t *)(slot + node_off);
			for (int j = 0; j < 8; j++)
				b[j] = n[j];
			b[0] = 0;
			b[1] = 0;
			b[2] = pslot + data_off;
			if (is_out) {
				unsigned idx = secb_job[slot_idx].n_out++;
				secb_job[slot_idx].out_node[idx] = cur_seg;
				secb_job[slot_idx].out_data[idx] = n[2];
				secb_job[slot_idx].len[idx] = slen;
				secb_job[slot_idx].out_boff[idx] = node_off;
				for (uint32_t j = 0; j < slen; j++)
					slot[data_off + j] = 0;
			} else {
				const uint8_t *src = (const uint8_t *)(uintptr_t)n[2];
				for (uint32_t j = 0; j < slen; j++)
					slot[data_off + j] = src[j];
			}
			if (pdu_head_off == ~0u)
				pdu_head_off = node_off;
			if (prev_seg_off != ~0u)
				((volatile uint32_t *)(slot + prev_seg_off))[1] = pslot + node_off;
			prev_seg_off = node_off;
			cur_seg = n[1];
		}
		if (prev_pdu_off != ~0u)
			((volatile uint32_t *)(slot + prev_pdu_off))[0] = pslot + pdu_head_off;
		prev_pdu_off = pdu_head_off;
		cur_pdu = ((const uint32_t *)(uintptr_t)cur_pdu)[0];
	}
	return pdu_count > 0;
}

static uint32_t h_secbounce(uint32_t d, uint32_t mod, uint32_t c, uint32_t e)
{
	volatile uint32_t *w = (volatile uint32_t *)(uintptr_t)d;
	uint32_t in = w[7], out = w[8], ret, k = secb_next;
	uint8_t ctx = ((volatile uint8_t *)w)[36];
	int bounced = 0, prev_virq = virq_off;

	/* Installed via hook_common (in_hook > 0) and guarded with virq_off=1 so
	 * unhook -> call -> rehook and secb_job[] updates cannot race with IRQs
	 * or another ThreadX thread. */
	virq_off = 1;
	for (int j = 0; j < SECB_SLOTS; j++)
		if (secb_job[j].busy && secb_job[j].mod == mod && secb_job[j].ctx == ctx) {
			/* its status was never taken and stock reuses the context:
			 * the old job is lost, do not hand its slot to the new one */
			printf("  secbounce: slot %u ctx %u module %u still busy, dropped\n", j, ctx, mod);
			secb_job[j].busy = 0;
		}
	for (int j = 0; j < SECB_SLOTS && secb_job[k].busy; j++)
		k = (k + 1) % SECB_SLOTS;
	if (secb && !secb_job[k].busy) {
		volatile uint8_t *slot = secb + k * SECB_SLOT;
		uint32_t pslot = SECB_PHYS + k * SECB_SLOT;
		uint32_t off = 0, in_off = 0, out_off;

		secb_job[k].n_out = 0;
		if (secb_copy_list(in, slot, pslot, &off, 0, k) &&
		    (out_off = (off + 63u) & ~63u, off = out_off,
		     secb_copy_list(out, slot, pslot, &off, 1, k))) {
			secb_job[k].mod = mod;
			secb_job[k].ctx = ctx;
			secb_job[k].busy = 1;
			secb_next = (k + 1) % SECB_SLOTS;
			w[7] = pslot + in_off;
			w[8] = pslot + out_off;
			bounced = 1;
			secb_n++;
			if (secb_n <= 16)
				printf("  secbounce %u: slot %u ctx %u module %u (%u out nodes, %u B) -> %#x\n",
				       secb_n, k, ctx, mod, secb_job[k].n_out, off, pslot);
		} else {
			secb_job[k].n_out = 0;
			if (secb_n < 16)
				printf("  secbounce: command %#x not bounced (in %#x out %#x)\n", d, in, out);
		}
	} else if (secb_n < 16) {
		printf("  secbounce: command %#x not bounced (in %#x out %#x)\n", d, in, out);
	}
	memcpy((void *)(uintptr_t)0x8183FCAEu, secb_orig, 12);
	__builtin___clear_cache((char *)0x8183FCAEu, (char *)0x8183FCAEu + 12);
	ret = ((uint32_t (*)(uint32_t, uint32_t, uint32_t, uint32_t))0x8183FCAFu)(d, mod, c, e);
	hook(0x8183FCAEu, secb_stub);
	if (bounced) {
		w[7] = in;
		w[8] = out;
		if (ret)	/* not queued (fifo full): free the slot */
			secb_job[k].busy = 0;
	}
	virq_off = prev_virq;
	return ret;
}

/* Per-job copy-back (docs/lte.md, 2026-11-20). Each SEC module (0, 1) has its own
 * status FIFO (pop port 0x60813800 / 0x60813000, entry count in 0x60810043 /
 * 0x6081003F). Stock's SEC HAL task (0x817EEC5C) pops one entry per finished job
 * with 0x8183FC0E(st, module), counts it in 0x81C5B6C4 and calls the completion
 * callback 0x8159ED9E(ok, module, st[0]). st[0] (status bits 24..31) is the
 * job's context index, the byte stock put at descriptor +36 when it submitted
 * the job (0x817EEEDE -> 0x8183FCAE), so the slot of (module, ctx) is copied back
 * here, just before stock reads the output. Stock asserts that a channel
 * completes in submission order (hal.c 1691/1705 "CB disorder"). */
static uint32_t h_secstatus(uint32_t st, uint32_t mod, uint32_t c, uint32_t e)
{
	uint32_t ret;
	uint8_t ctx;
	int k, waiting, prev_virq = virq_off;

	virq_off = 1;
	/* the pop reads the port with no empty check (an empty FIFO reads as ctx 0):
	 * retire a slot only when the module's entry count (0x81840038's second
	 * byte) says an entry was there; read the way stock reads it */
	waiting = mod == 0 ? (*(volatile uint8_t *)0x60810043u & 0x1f)
		: mod == 1 ? (*(volatile uint8_t *)0x6081003Fu & 0x1f) : 0;
	memcpy((void *)(uintptr_t)0x8183FC0Eu, secs_orig, 12);
	__builtin___clear_cache((char *)0x8183FC0Eu, (char *)0x8183FC0Eu + 12);
	ret = ((uint32_t (*)(uint32_t, uint32_t, uint32_t, uint32_t))0x8183FC0Fu)(st, mod, c, e);
	hook(0x8183FC0Eu, secs_stub);
	ctx = *(volatile uint8_t *)(uintptr_t)st;
	if (!waiting) {
		if (secb_miss++ < 16)
			printf("  secbounce: status pop on module %u with an empty FIFO, no slot retired\n", mod);
		virq_off = prev_virq;
		return ret;
	}
	for (k = 0; k < SECB_SLOTS; k++)
		if (secb_job[k].busy && secb_job[k].mod == mod && secb_job[k].ctx == ctx)
			break;
	if (k < SECB_SLOTS) {
		if (secb_back < 16)
			printf("  secbounce: slot %u ctx %u module %u done%s\n", k, ctx, mod,
			       ret ? "" : " (engine reports a failure)");
		secb_retire(k);
	} else if (secb_miss++ < 16) {
		printf("  secbounce: status ctx %u module %u matches no slot\n", ctx, mod);
	}
	virq_off = prev_virq;
	return ret;
}

/* adxwait[:MS] (LTE, docs/lte.md): the ARM -> LTE DSP command region is 6 slots of
 * 440 bytes in on-chip RAM; the header at [0x81C8E4B4] (= 0xE444) holds
 * usInIndex (ARM writes) and usOutIndex (DSP writes). Stock's slot allocator
 * 0x812C8952 asserts "LTE_ADX: CMD REGION IS FULL" when in + 1 == out. This
 * replacement logs each call (time, in, out) and, when the region is full,
 * waits for the DSP in 1 ms stock sleeps (other stock threads run) for up to
 * MS (default 0 = measure only), then returns the slot as stock does or falls
 * through to stock's assert.
 *
 * MOCORD_ADXDROP=N (LTE flow control, docs/lte.md 2026-11-18): in steady state the
 * DSP has taken the previous command before LGRANT asks for the next slot
 * (0 pending). After a mocord stand-still LGRANT works off the backlog of
 * subframe indications in one burst, 5..6 commands within 1 ms, for subframes
 * that are already gone; the region overflows. With N set, a command asked for
 * while N or more are still pending is dropped: the allocator hands out a
 * scratch buffer and the commit (0x812C89AE / 0x812C8A0C, replaced by
 * h_adx_commit) neither advances usInIndex nor rings the DSP. The DSP then
 * sees what it saw during the stand-still itself: no new command for that
 * subframe. N is 1..5 (2 if unparsable). */
#define ADXD_SLOTS 4
static uint8_t adxw_orig[12];
static struct { uint32_t t, thread; uint16_t in, out; } adxw_hist[16];
static uint32_t adxd_buf[ADXD_SLOTS][448 / 4];	/* per-slot scratch for dropped commands */
static uint32_t adxd_thread[ADXD_SLOTS];	/* threads whose next commit is dropped */
static uint8_t adxc_orig[2][12];	/* the two commit functions' entries */

static void adxw_hist_print(void)
{
	for (unsigned k = adxw_calls > 16 ? adxw_calls - 16 : 0; k < adxw_calls; k++) {
		unsigned i = k % 16;

		printf("    cmd %u t=%u.%03u in %u out %u by %s\n", k + 1, adxw_hist[i].t / 1000000,
		       adxw_hist[i].t / 1000 % 1000, adxw_hist[i].in, adxw_hist[i].out,
		       tx_name(adxw_hist[i].thread));
	}
	for (int k = 0; k < 6; k++) {
		const volatile uint16_t *c = (const volatile uint16_t *)(uintptr_t)(0xF160u + 440u * k);

		printf("    slot %d: %04x %04x %04x %04x %04x %04x %04x %04x\n", k, c[0], c[1], c[2], c[3],
		       c[4], c[5], c[6], c[7]);
	}
}

static void adxw_note(uint32_t in, uint32_t out, const char *what)
{
	uint64_t t = rtp_now();

	if (out != adxw_last_out) {
		adxw_last_out = out;
		adxw_out_t = t;
	} else if (in != out && t - adxw_out_t > adxw_stuck_max) {
		adxw_stuck_max = t - adxw_out_t;
	}
	if (adxw_calls <= 60 || *what != '.')
		printf("  adx cmd %u t=%llu.%03llu in %u out %u%s (out unchanged %llu ms)\n", adxw_calls,
		       (unsigned long long)(t / 1000000), (unsigned long long)(t / 1000 % 1000), in, out,
		       what, (unsigned long long)((t - adxw_out_t) / 1000));
}

static void adxw_dump(void)
{
	unsigned long l69 = 0;

	for (int n = 0; n < 16; n++)
		if (fwd_line[n] == 69)
			l69 = fwd_count[n];
	printf("  adx state: line 69 count %lu\n", l69);
	for (uint32_t a = 0x80467C00u; a < 0x80467E40u; a += 32) {	/* DSP-shared flags */
		printf("    dram %#x:", a);
		for (int k = 0; k < 8; k++)
			printf(" %08x", *(volatile uint32_t *)(uintptr_t)(a + 4 * k));
		printf("\n");
	}
	for (uint32_t a = 0xE400; a < 0xE4DC; a += 16) {
		printf("    iram %#x:", a);
		for (int k = 0; k < 4; k++)
			printf(" %08x", *(volatile uint32_t *)(uintptr_t)(a + 4 * k));
		printf("\n");
	}
}

static uint32_t h_adxwait(void)
{
	volatile uint16_t *h = (volatile uint16_t *)(uintptr_t)*(volatile uint32_t *)0x81C8E4B4u;
	uint32_t in = h[0], out = h[1];
	unsigned w = 0;

	adxw_hist[adxw_calls % 16].t = (uint32_t)rtp_now();
	adxw_hist[adxw_calls % 16].thread = *(volatile uint32_t *)0x81731F74u;
	adxw_hist[adxw_calls % 16].in = in;
	adxw_hist[adxw_calls % 16].out = out;
	adxw_calls++;
	if (adxw_calls == 30)
		adxw_dump();	/* a healthy moment, to compare */
	if (adxd_max && TX_CUR && in < 6 && out < 6 && (in + 6 - out) % 6 >= adxd_max) {
		uint32_t cur = TX_CUR;	/* 0 would mark a free entry: never drop outside a thread */
		int prev_virq = virq_off, slot = -1;

		virq_off = 1;
		for (int k = 0; k < ADXD_SLOTS; k++)
			if (adxd_thread[k] == cur) {
				slot = k;
				break;
			}
		if (slot < 0)
			for (int k = 0; k < ADXD_SLOTS; k++)
				if (!adxd_thread[k]) {
					adxd_thread[k] = cur;
					slot = k;
					break;
				}
		if (slot >= 0) {
			adxd_n++;
			if (adxd_n <= 20 || adxd_n % 1000 == 0)
				adxw_note(in, out, " dropped (backlog)");
		}
		virq_off = prev_virq;
		if (!prev_virq)
			deliver_pending();
		if (slot >= 0)
			return (uint32_t)(uintptr_t)adxd_buf[slot];
		/* no free entry (cannot happen with one producer): stock's way */
	}
	adxw_note(in, out, (in + 1) % 6 == out ? " FULL" : ".");
	if (in < 6 && out < 6 && (in + 1) % 6 == out) {
		adxw_full++;
		adxw_dump();
		adxw_hist_print();
		while (w < adxw_ms && (h[0] + 1) % 6 == h[1]) {
			h_sleep(1);
			w++;
		}
		if (w > adxw_waited_max)
			adxw_waited_max = w;
		in = h[0];
		out = h[1];
		adxw_note(in, out, (in + 1) % 6 == out ? " still FULL -> stock assert" : " freed");
		adxw_dump();
	}
	if (in >= 6 || out >= 6 || (in + 1) % 6 == out) {
		fflush(stdout);
		memcpy((void *)(uintptr_t)0x812C8952u, adxw_orig, 12);
		__builtin___clear_cache((char *)0x812C8952u, (char *)0x812C8952u + 12);
		return ((uint32_t (*)(void))0x812C8953u)();
	}
	return 440 * in + 61792;
}

/* stock's two commits 0x812C89AE (L1 command, msg 33) and 0x812C8A0C (msg 256),
 * identical apart from the assert line: slot descriptor {12, 440, 440 * in}
 * at header + 4 + 8 * in, in = (in + 1) % 6, ring mailbox core 3. A commit of
 * a dropped command (MOCORD_ADXDROP) does nothing. */
#define ADX_LOADING (*(volatile uint8_t *)0x81C8E494u) /* IsDspLoadingCode */

static uint32_t adx_commit(int which)
{
	static const uint32_t at[2] = { 0x812C89AEu, 0x812C8A0Cu };
	volatile uint16_t *h = (volatile uint16_t *)(uintptr_t)*(volatile uint32_t *)0x81C8E4B4u;
	uint32_t cur = TX_CUR, in = h[0];

	if (cur) {
		int prev_virq = virq_off, dropped = 0;

		virq_off = 1;
		for (int k = 0; k < ADXD_SLOTS; k++)
			if (adxd_thread[k] == cur) {
				adxd_thread[k] = 0;
				dropped = 1;
				break;
			}
		virq_off = prev_virq;
		if (!prev_virq)
			deliver_pending();
		if (dropped)
			return 0;
	}
	if (ADX_LOADING == 1 || in >= 6) {
		/* stock's assert path ("sending interrupt to DSP ... when DSP is
		 * loading"): put the original back and let it report */
		fflush(stdout);
		memcpy((void *)(uintptr_t)at[which], adxc_orig[which], 12);
		__builtin___clear_cache((char *)(uintptr_t)at[which], (char *)(uintptr_t)at[which] + 12);
		return ((uint32_t (*)(void))(at[which] | 1))();
	}
	h[2 + 4 * in] = 12;
	h[2 + 4 * in + 1] = 440;
	*(volatile uint32_t *)(h + 2 + 4 * in + 2) = 440 * in;
	__sync_synchronize();	/* descriptor before the index the DSP polls */
	h[0] = (in + 1) % 6;
	((uint32_t (*)(uint32_t, uint32_t))0x812BA3F5u)(0, 3);
	return 0;
}

static uint32_t h_adx_commit0(void) { return adx_commit(0); }
static uint32_t h_adx_commit1(void) { return adx_commit(1); }

/* the allocator hook (adxwait, also for MOCORD_ADXDROP) and, with dropping on,
 * the commit hooks; each installed once */
static void adx_install(int drop)
{
	static int alloc_on, commit_on;

	if (!alloc_on) {
		memcpy(adxw_orig, (void *)(uintptr_t)0x812C8952u, 12);
		hook(0x812C8952u, h_adxwait);
		alloc_on = 1;
	}
	if (drop && !commit_on) {
		memcpy(adxc_orig[0], (void *)(uintptr_t)0x812C89AEu, 12);
		memcpy(adxc_orig[1], (void *)(uintptr_t)0x812C8A0Cu, 12);
		hook(0x812C89AEu, h_adx_commit0);
		hook(0x812C8A0Cu, h_adx_commit1);
		commit_on = 1;
	}
}

/* copy slot k's output data and nodes back to stock's buffers and free it */
static void secb_retire(int k)
{
	volatile uint8_t *slot = secb + k * SECB_SLOT;

	for (unsigned i = 0; i < secb_job[k].n_out; i++) {
		volatile uint32_t *bo = (volatile uint32_t *)(slot + secb_job[k].out_boff[i]);
		uint32_t *no = (uint32_t *)(uintptr_t)secb_job[k].out_node[i];
		uint32_t data_off = (secb_job[k].out_boff[i] + 32u + 63u) & ~63u;
		uint8_t *dst = (uint8_t *)(uintptr_t)secb_job[k].out_data[i];

		for (uint32_t j = 0; j < secb_job[k].len[i]; j++)
			dst[j] = slot[data_off + j];
		for (int j = 3; j < 8; j++)
			if (j != 6)
				no[j] = bo[j];
	}
	secb_job[k].busy = 0;
	secb_back++;
}

/* secbounce:all, the first version: on an engine signal copy every busy slot
 * back. Right only while one job is in flight at a time (the attach); with
 * several, an unfinished slot is copied too early and freed. */
static void secb_copy_back(void)
{
	for (int k = 0; k < SECB_SLOTS; k++)
		if (secb_job[k].busy)
			secb_retire(k);
}
#endif /* secbounce/adxwait/adxdrop */

/* INOI CP reads a free-running 32.768 kHz counter at [0x40040000+4]. The
 * accessor sub_80A084B6 (0x80a084b6, 45 callers: timestamps and timeouts)
 * returns it, and the busy-wait sub_80A0855E (0x80a0855e) spins on the same
 * word (`30 * delta < us`; DAT_80c24d44 = 1000000 confirms microseconds).
 * The AP does not map 0x40040000: every read is an external abort, and
 * on_segv's /dev/mem mapping re-faulted forever (the 0x40040004 storm that
 * wedged USB-NCM). Replace both with the Linux monotonic clock. */
static uint64_t hw_timer_us(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u;
}

static uint32_t h_hw_counter(void)
{
	return (uint32_t)((hw_timer_us() << 15) / 1000000u);
}

static uint32_t h_hw_delay(uint32_t us)
{
	uint64_t end;

	/* sub_80A0855E clamps anything below 0x20 to 0x20 and leaves the
	 * (clamped) argument in r0 on return. Match both. */
	if (us < 0x20)
		us = 0x20;
	end = hw_timer_us() + us;
	for (;;) {
		struct timespec req;
		uint64_t now = hw_timer_us();

		if (now >= end)
			break;
		req.tv_sec = (time_t)((end - now) / 1000000u);
		req.tv_nsec = (long)(((end - now) % 1000000u) * 1000u);
		nanosleep(&req, NULL);
	}
	return us;
}

/* 0x80a084b6 is only 6 bytes (ldr r0,literal; ldr r0,[r0,#4]; bx lr), too
 * small for the usual 8-byte hook veneer. Branch to a veneer in the unused
 * tail page of the code.bin mapping (file ends at 0x8158e090). */
#define HW_COUNTER_STUB 0x8158E200u
static void install_hw_timer(void)
{
	uint32_t at = 0x80A084B6u;
	uint32_t off = HW_COUNTER_STUB - (at + 4);
	uint32_t s = (off >> 24) & 1u, i1 = (off >> 23) & 1u,
		 i2 = (off >> 22) & 1u;
	uint32_t imm10 = (off >> 12) & 0x3FFu, imm11 = (off >> 1) & 0x7FFu;
	uint32_t j1 = !(i1 ^ s), j2 = !(i2 ^ s);
	uint16_t *p = (uint16_t *)(uintptr_t)at;
	uint16_t *stub = (uint16_t *)(uintptr_t)HW_COUNTER_STUB;
	uint32_t target = (uint32_t)(uintptr_t)h_hw_counter;

	/* b.w HW_COUNTER_STUB; nop (replaces the 6-byte function) */
	p[0] = (uint16_t)(0xF000u | (s << 10) | imm10);
	p[1] = (uint16_t)(0x8000u | (j1 << 13) | 0x1000u | (j2 << 11) |
			  imm11);
	p[2] = 0xBF00u;
	__builtin___clear_cache((char *)p, (char *)p + 6);
	/* ldr.w pc, [pc, #0]; .word target */
	stub[0] = 0xF8DFu;
	stub[1] = 0xF000u;
	memcpy(stub + 2, &target, 4);
	__builtin___clear_cache((char *)stub, (char *)stub + 8);
	/* 0x80a0855e is large enough for the standard raw hook */
	hook(0x80A0855Eu, (void *)h_hw_delay);
}

/*
 * The Linux musb/ums9117 gadget driver owns the MUSB controller and the USB
 * PHY. Stock's modem init re-initialises both (soft reset, AP-AHB OTG reset,
 * AON USB power-down, PHY isolation), which kills the NCM link that is the
 * only console. With MOCORD_FAKE the device ranges below read 0 / drop
 * writes, and these stock entry points that touch registers shared with
 * other blocks (AP-AHB gates, AON power) are replaced with no-ops. Their
 * callers ignore the return value (0x80ab9004 tail-calls 0x80ab8fdc).
 *
 * 0x80ab3194 is stock's USB device enumeration wait: it polls the MUSB
 * setup registers for up to 15 s after 0x80ac470c has (partly) brought the
 * controller up. Under Linux those reads must never see the real gadget
 * state, and the loop would otherwise sit there while Linux owns the port.
 * Its only caller (0x80ae183c) ignores the return value.
 */
static void install_usb_fake(void)
{
	if (!fake_n)
		return;
	hook(0x80AB3194u, (void *)h_zero); /* USB device enumeration wait */
	hook(0x80AB8FCCu, (void *)h_zero); /* MUSB soft reset/config */
	hook(0x80AB8FF6u, (void *)h_zero); /* AP-AHB OTG gate/reset */
	hook(0x80AB8FDCu, (void *)h_zero); /* AON USB power + PHY top */
	hook(0x80AB9004u, (void *)h_zero); /* full AP-AHB/PHY USB init */
	printf("  usb fake: 5 stock USB init hooks disabled\n");
}

/* AP code is mapped directly from user.bin as PROT_READ|PROT_EXEC.  A hook
 * needs to modify that private file mapping, which faults in a writable COW
 * page for the hooked page. */
static void make_hook_page_writable(uint32_t at)
{
	uint32_t start = at & ~(PG - 1);
	uint32_t end = (at + 12 + PG - 1) & ~(PG - 1);

	if (mprotect((void *)(uintptr_t)start, end - start,
		     PROT_READ | PROT_WRITE | PROT_EXEC) != 0)
		die("mprotect hook %#x: %s", at, strerror(errno));
}

static void load_hooks(void)
{
	char path[512], name[64];
	unsigned addr, n = 0;
	FILE *f;

	snprintf(path, sizeof(path), "%s/hooks.txt", dir);
	verify_file(path);
	f = fopen(path, "r");
	if (!f)
		die("%s: %s", path, strerror(errno));
	while (fscanf(f, "%x %63s", &addr, name) == 2) {
		size_t i;

		for (i = 0; i < sizeof(impls) / sizeof(impls[0]); i++)
			if (!strcmp(impls[i].name, name))
				break;
		if (i == sizeof(impls) / sizeof(impls[0]))
			die("hooks.txt: unknown %s", name);
		if (n_hooked == 128)
			die("too many hooks");
		hooked[n_hooked].at = addr;
		snprintf(hooked[n_hooked].name, sizeof(hooked[0].name), "%s",
			 name);
		memcpy(hooked[n_hooked].orig, (void *)(uintptr_t)addr, 12);
		make_hook_page_writable(addr);
		hooked[n_hooked].raw = impls[i].raw;
		if (impls[i].raw == 2) {
			hooked[n_hooked].stub = impls[i].fn;
			hook_arm(addr, impls[i].fn);
		} else if (impls[i].raw == 1) {
			hooked[n_hooked].stub = impls[i].fn;
			hook(addr, impls[i].fn);
		} else { /* ARM stub: ip = the hook, jump to hook_common */
			hooked[n_hooked].stub =
				make_hook_stub(impls[i].fn);
			hook(addr, hooked[n_hooked].stub);
		}
		n_hooked++;
		n++;
	}
	fclose(f);
	printf("%u stock functions replaced\n", n);
}

static void install_debug_hooks(void)
{
	const char *e = getenv("MOCORD_GPTADBG");
	struct {
		uint32_t at;
		void *fn;
		const char *name;
	} dbg[2] = {
		{ 0x80A42DD2u, (void *)h_gpta_dbg_42dd2, "gpta_dbg_42dd2" },
		{ 0x810B728Au, (void *)h_gpta_dbg_comanche,
		  "gpta_dbg_comanche" },
	};

	if (!e || !*e || !strcmp(e, "0"))
		return;
	gpta_dbg = 1;
	e = getenv("MOCORD_IO_DBG");
	gpta_io_dbg = e && *e ? atoi(e) : 0;
	for (unsigned i = 0; i < sizeof(dbg) / sizeof(dbg[0]); i++) {
		if (n_hooked == 128)
			die("too many hooks");
		hooked[n_hooked].at = dbg[i].at;
		snprintf(hooked[n_hooked].name,
			 sizeof(hooked[0].name), "%s", dbg[i].name);
		memcpy(hooked[n_hooked].orig,
		       (void *)(uintptr_t)dbg[i].at, 12);
		hooked[n_hooked].raw = 1;
		hooked[n_hooked].stub = dbg[i].fn;
		n_hooked++;
		hook(dbg[i].at, dbg[i].fn);
	}
	printf("  gpta-dbg: installed %u hooks\n", 2u);
}

/* ---- set-up ---- */

/* MOCORD_SAMPLE: on CPU-time expiry, print the stock PC.  A stall in the
 * hosted CP shows as a repeated small PC range instead of silence.  The
 * handler runs on the signal stack, so it cannot overflow a stock 1.5 KB
 * thread stack. */
static void on_sample(int sig, siginfo_t *si, void *uc)
{
	ucontext_t *u = uc;
	struct sigbuf b = { .fd = 1 };

	(void)sig;
	(void)si;
	sb_puts(&b, "sample pc=");
	sb_hex(&b, u->uc_mcontext.arm_pc, 8, 0);
	sb_puts(&b, " lr=");
	sb_hex(&b, u->uc_mcontext.arm_lr, 8, 0);
	sb_putc(&b, '\n');
	sb_flush(&b);
}

/* On-demand snapshot: SIGURG has an empty mask of its own, so it can interrupt
 * any handler including a stock interrupt handler stuck inside tx_service
 * (where the shared sa_mask blocks SIG_SAMPLE).  Send with `kill -URG <pid>`.
 * Keep this handler strictly async-signal-safe: it only reads fixed mapped
 * words and writes the shared snapshot; the watchdog child formats the line.
 * SIGURG can land on top of on_segv() while stock is taking a device-page
 * fault, so any libc call or speculative stack read here is dangerous. */
static void on_snap(int sig, siginfo_t *si, void *uc)
{
	ucontext_t *u = uc;
	uint32_t pc = (uint32_t)u->uc_mcontext.arm_pc;
	uint32_t lr = (uint32_t)u->uc_mcontext.arm_lr;
	uint32_t sp = (uint32_t)u->uc_mcontext.arm_sp;
	uint32_t thread = *(volatile uint32_t *)0x81731F74u;
	uint32_t cur = TX_CUR;
	uint32_t exec = TX_EXEC;
	uint32_t virq = (uint32_t)virq_off;
	uint32_t seq;

	(void)sig;
	(void)si;
	if (!wd_shm)
		return;
	seq = wd_shm[WD_SNAP_SEQ];
	__sync_synchronize();
	wd_shm[WD_SNAP_PC] = pc;
	wd_shm[WD_SNAP_LR] = lr;
	wd_shm[WD_SNAP_SP] = sp;
	wd_shm[WD_SNAP_THREAD] = thread;
	wd_shm[WD_SNAP_CUR] = cur;
	wd_shm[WD_SNAP_EXEC] = exec;
	wd_shm[WD_SNAP_VIRQ] = virq;
	wd_shm[WD_L115_REASON] =
		(uint32_t)(l115_last_reason >= 0 &&
				   l115_last_reason < L115_NREASON ?
				   l115_last_reason : 0xff);
	wd_shm[WD_L115_EVENTS] = (uint32_t)l115_events;
	wd_shm[WD_L115_PASS] = (uint32_t)l115_pass;
	wd_shm[WD_L115_BLOCK] = (uint32_t)l115_block;
	wd_shm[WD_L115_RTC] = l115_last_rtc;
	wd_shm[WD_L115_PREV] = l115_last_prev;
	wd_shm[WD_L115_R0] = l115_last_r0;
	wd_shm[WD_L115_R1] = l115_last_r1;
	wd_shm[WD_L115_US] = l115_last_us;
	wd_shm[WD_L115_PTR] =
		*(const volatile uint32_t *)(uintptr_t)L115_STATE_PTR;
	wd_shm[WD_L115_MARK] =
		*(const volatile uint32_t *)(uintptr_t)L115_RADIO_STATE;
	wd_shm[WD_L113_EVENTS] = (uint32_t)fwd113_events;
	wd_shm[WD_L113_PASS] = (uint32_t)fwd113_pass;
	wd_shm[WD_L113_BLOCK] = (uint32_t)fwd113_block;
	wd_shm[WD_TX_TICKS] = (uint32_t)tx_ticks;
	wd_shm[WD_TX_IRQS] = (uint32_t)tx_irqs;
	wd_shm[WD_FWD_HELD] = (uint32_t)fwd_held;
	wd_shm[WD_PMIC_ADDR] = pmic_last_addr;
	wd_shm[WD_PMIC_VAL] = pmic_last_val;
	wd_shm[WD_PMIC_WR] = pmic_last_wr;
	wd_shm[WD_PMIC_EVENTS] = pmic_events;
	wd_shm[WD_GPIO_LINES] = (uint32_t)gpio_lines;
	wd_shm[WD_FWD_OFF] = fwd_off;
	wd_shm[WD_SWITCHES] = (uint32_t)tx_switches;
	__sync_synchronize();
	wd_shm[WD_SNAP_SEQ] = seq + 1;
}

static void sample_start(void)
{
	const char *e = getenv("MOCORD_SAMPLE");
	struct itimerval it;
	int ms;

	if (!e || !*e || !strcmp(e, "0"))
		return;
	ms = atoi(e);
	if (ms < 10)
		ms = 10;
	memset(&it, 0, sizeof(it));
	it.it_interval.tv_sec = ms / 1000;
	it.it_interval.tv_usec = (ms % 1000) * 1000;
	it.it_value = it.it_interval;
	if (setitimer(ITIMER_VIRTUAL, &it, NULL))
		printf("  pc sampler: %s\n", strerror(errno));
	else
		printf("  pc sampler every %d ms CPU\n", ms);
}

/* MOCORD_WATCHDOG=<seconds>: a forked child logs where the main process is
 * (state, blocked syscall, wchan) once a second to MOCORD_WD_LOG (default
 * /tmp/mocord-wd.log) and prints the same line to the gadget serial console.
 * It asks the main thread for a SIGURG snapshot every second (MOCORD_WD_SNAP=0
 * disables) and reads the shared beat/snapshot words.  The child runs at a
 * higher SCHED_FIFO priority than mocord's main thread (MOCORD_WD_RT, default
 * MOCORD_RT+10) because this kernel has PREEMPT_NONE and no RT group
 * throttling: a normal-priority watchdog would never run if the main thread
 * busy-looped at RT priority.  MOCORD_WD_KEEP=1 logs forever instead of
 * SIGKILLing the main process after the timeout. */
struct wd_hist {
	uint32_t beat, snap, dbeat;
	unsigned long cpu, dcpu;
	unsigned stall;
	int have;
	char state;
};

struct wd_snap {
	uint32_t seq, pc, lr, sp, thread, cur, exec, virq;
};

static int wd_child_prio(void)
{
	const char *wr = getenv("MOCORD_WD_RT");
	const char *mr;
	int mp;

	if (wr && *wr)
		return atoi(wr);
	mr = getenv("MOCORD_RT");
	mp = mr && *mr ? atoi(mr) : 50;
	if (mp <= 0)
		return 0;
	return mp >= 90 ? 99 : mp + 10;
}

static int wd_appendf(char *b, size_t sz, int n, const char *fmt, ...)
{
	va_list ap;
	int m;

	if (n < 0)
		n = 0;
	if ((size_t)n >= sz)
		return (int)sz - 1;
	va_start(ap, fmt);
	m = vsnprintf(b + n, sz - (size_t)n, fmt, ap);
	va_end(ap);
	if (m < 0)
		return n;
	n += m;
	if ((size_t)n >= sz)
		n = (int)sz - 1;
	return n;
}

static ssize_t wd_read_file(const char *path, char *buf, size_t sz)
{
	int f = open(path, O_RDONLY);
	ssize_t k;

	if (f < 0)
		return -1;
	k = read(f, buf, sz - 1);
	close(f);
	if (k < 0)
		return -1;
	buf[k] = 0;
	while (k > 0 && (buf[k - 1] == '\n' || buf[k - 1] == '\r' ||
			 buf[k - 1] == ' '))
		buf[--k] = 0;
	return k;
}

static int wd_read_stat(pid_t pp, char *state, unsigned long *cpu)
{
	char path[64], buf[1024];
	ssize_t k;
	char *rp, *p, *end;
	unsigned long ut, st;

	snprintf(path, sizeof(path), "/proc/%d/stat", (int)pp);
	if ((k = wd_read_file(path, buf, sizeof(buf))) <= 0)
		return -1;
	rp = strrchr(buf, ')');
	if (!rp || rp[1] != ' ' || !rp[2])
		return -1;
	*state = rp[2];
	p = rp + 3;
	/* Fields after state: ppid pgrp session tty_nr tpgid flags minflt
	 * cminflt majflt cmajflt, then utime and stime. */
	for (int i = 0; i < 10; i++) {
		while (*p == ' ')
			p++;
		while (*p && *p != ' ')
			p++;
	}
	while (*p == ' ')
		p++;
	ut = strtoul(p, &end, 10);
	if (end == p)
		return -1;
	p = end;
	st = strtoul(p, &end, 10);
	if (end == p)
		return -1;
	*cpu = ut + st;
	return 0;
}

static void wd_read_snap(struct wd_snap *s)
{
	memset(s, 0, sizeof(*s));
	if (!wd_shm)
		return;
	for (int tries = 0; tries < 4; tries++) {
		uint32_t q0 = wd_shm[WD_SNAP_SEQ];

		__sync_synchronize();
		s->pc = wd_shm[WD_SNAP_PC];
		s->lr = wd_shm[WD_SNAP_LR];
		s->sp = wd_shm[WD_SNAP_SP];
		s->thread = wd_shm[WD_SNAP_THREAD];
		s->cur = wd_shm[WD_SNAP_CUR];
		s->exec = wd_shm[WD_SNAP_EXEC];
		s->virq = wd_shm[WD_SNAP_VIRQ];
		__sync_synchronize();
		if (q0 == wd_shm[WD_SNAP_SEQ]) {
			s->seq = q0;
			return;
		}
	}
	s->seq = wd_shm[WD_SNAP_SEQ];
}

static void wd_one_line(pid_t pp, unsigned sec, int fd, int fd2,
			struct wd_hist *h)
{
	char path[64], b[1200], tmp[256];
	int n = 0, f;
	ssize_t k;
	char state = '?';
	unsigned long cpu = 0, dcpu = 0;
	struct wd_snap sn;
	uint32_t beat, tx;
	uint32_t dbeat = 0, dsnap = 0;
	int had = h->have;

	if (wd_read_stat(pp, &state, &cpu) != 0)
		cpu = 0;
	if (had && cpu >= h->cpu)
		dcpu = cpu - h->cpu;
	wd_read_snap(&sn);
	beat = wd_shm ? wd_shm[WD_BEAT] : 0;
	tx = wd_shm ? wd_shm[WD_TXRUN] : 0;
	if (had) {
		dbeat = beat - h->beat;
		dsnap = sn.seq - h->snap;
	}
	if (had && tx && dbeat <= 1 && dcpu >= 5)
		h->stall++;
	else if (had)
		h->stall = 0;
	h->beat = beat;
	h->snap = sn.seq;
	h->cpu = cpu;
	h->dcpu = dcpu;
	h->dbeat = dbeat;
	h->state = state;
	h->have = 1;
	n = wd_appendf(b, sizeof(b), n,
		       "[wd] t=%u state=%c cpu=%lu dcpu=%lu beat=%u dbeat=%u tx=%u snap=%u dsnap=%u stall=%u pc=%08x lr=%08x sp=%08x th=%08x cur=%08x exec=%08x virq=%u",
		       sec, state, cpu, dcpu, beat, dbeat, tx, sn.seq, dsnap,
		       h->stall, sn.pc, sn.lr, sn.sp, sn.thread, sn.cur,
		       sn.exec, sn.virq);
	if (wd_shm) {
		uint32_t r = wd_shm[WD_L115_REASON];
		const char *rn = r < L115_NREASON ?
			l115_reason_names[r] : "none";

		n = wd_appendf(b, sizeof(b), n,
			       " l115=%s ev=%u ps=%u bl=%u ptr=%08x mk=%08x rtc=%08x pv=%08x r0=%08x r1=%08x us=%u l113=%u/%u/%u txk=%u txi=%u held=%u",
			       rn, wd_shm[WD_L115_EVENTS],
			       wd_shm[WD_L115_PASS], wd_shm[WD_L115_BLOCK],
			       wd_shm[WD_L115_PTR], wd_shm[WD_L115_MARK],
			       wd_shm[WD_L115_RTC], wd_shm[WD_L115_PREV],
			       wd_shm[WD_L115_R0], wd_shm[WD_L115_R1],
			       wd_shm[WD_L115_US], wd_shm[WD_L113_EVENTS],
			       wd_shm[WD_L113_PASS], wd_shm[WD_L113_BLOCK],
			       wd_shm[WD_TX_TICKS], wd_shm[WD_TX_IRQS],
			       wd_shm[WD_FWD_HELD]);
		n = wd_appendf(b, sizeof(b), n,
			       " pmic=%s %08x=%08x ev=%u gpio=%u fwd_off=%08x sw=%u",
			       wd_shm[WD_PMIC_WR] ? "wr" : "rd",
			       wd_shm[WD_PMIC_ADDR], wd_shm[WD_PMIC_VAL],
			       wd_shm[WD_PMIC_EVENTS], wd_shm[WD_GPIO_LINES],
			       wd_shm[WD_FWD_OFF], wd_shm[WD_SWITCHES]);
	}
	snprintf(path, sizeof(path), "/proc/%d/syscall", (int)pp);
	if ((f = open(path, O_RDONLY)) >= 0) {
		k = read(f, tmp, sizeof(tmp) - 1);
		close(f);
		if (k > 0) {
			char *e;

			tmp[k] = 0;
			if ((e = strpbrk(tmp, "\r\n")))
				*e = 0;
			n = wd_appendf(b, sizeof(b), n, " sc=%s", tmp);
		}
	}
	snprintf(path, sizeof(path), "/proc/%d/wchan", (int)pp);
	if ((k = wd_read_file(path, tmp, sizeof(tmp))) > 0)
		n = wd_appendf(b, sizeof(b), n, " wchan=%s", tmp);
	if (sec <= 1 || sec % 5 == 0)
		n = wd_appendf(b, sizeof(b), n,
			       " avail=%ldkB swapfree=%ldkB mlocked=%ldkB unevict=%ldkB rss=%ldkB lck=%ldkB",
			       mem_available_kb(), meminfo_kb("SwapFree:"),
			       meminfo_kb("Mlocked:"),
			       meminfo_kb("Unevictable:"),
			       proc_status_kb(pp, "VmRSS:"),
			       proc_status_kb(pp, "VmLck:"));
	n = wd_appendf(b, sizeof(b), n, "\n");
	if (fd >= 0) {
		ssize_t w = write(fd, b, (size_t)n);

		(void)w;
	}
	if (fd2 >= 0 && fd2 != fd) {
		ssize_t w = write(fd2, b, (size_t)n);

		(void)w;
	}
}

static void watchdog_start(void)
{
	const char *e = getenv("MOCORD_WATCHDOG");
	const char *keepenv = getenv("MOCORD_WD_KEEP");
	const char *logpath = getenv("MOCORD_WD_LOG");
	const char *snape = getenv("MOCORD_WD_SNAP");
	unsigned secs;
	int keep, wp, snap_req;
	pid_t p;

	if (!e || !*e || !strcmp(e, "0"))
		return;
	secs = (unsigned)atoi(e);
	if (!secs)
		return;
	keep = keepenv && *keepenv && strcmp(keepenv, "0");
	snap_req = !snape || !*snape || strcmp(snape, "0");
	wp = wd_child_prio();
	if (wp > 99)
		wp = 99;
	p = fork();
	if (p < 0) {
		printf("  watchdog: fork: %s\n", strerror(errno));
		return;
	}
	if (p > 0) {
		printf("  watchdog: %u s%s (child %d, fifo %d, snap %d)\n",
		       secs, keep ? " keep" : "", (int)p, wp, snap_req);
		return;
	}
	{
		pid_t pp = getppid();
		int fd = open(logpath && *logpath ? logpath :
			   "/tmp/mocord-wd.log",
			   O_WRONLY | O_CREAT | O_APPEND, 0644);
		int rt_err = 0;
		struct wd_hist h = { 0 };
		uint32_t prev_beat = 0;
		unsigned slow_secs = 0, demoted = 0;
		int have_prev = 0;

		/* Keep the watchdog from blocking forever on a stalled
		 * ttyGS0 write when the FIFO-50 main thread spins. */
		{
			int fl = fcntl(1, F_GETFL, 0);

			if (fl >= 0)
				fcntl(1, F_SETFL, fl | O_NONBLOCK);
		}

		if (wp > 0) {
			struct sched_param sp = { .sched_priority = wp };

			if (syscall(SYS_sched_setscheduler, 0, SCHED_FIFO,
				    &sp))
				rt_err = errno;
		}
		{
			char sb[256];
			int sn = snprintf(sb, sizeof(sb),
					  "[wd] start pp=%d secs=%u keep=%d fifo=%d%s%s\n",
					  (int)pp, secs, keep, wp,
					  rt_err ? " err=" : "",
					  rt_err ? strerror(rt_err) : "");
			ssize_t w;

			if (sn > 0) {
				if (fd >= 0) {
					w = write(fd, sb, (size_t)sn);
					(void)w;
				}
				w = write(1, sb, (size_t)sn);
				(void)w;
			}
		}
		for (unsigned s = 1; keep || s <= secs; s++) {
			struct timespec req = { 1, 0 }, rem;

			while (nanosleep(&req, &rem) && errno == EINTR)
				req = rem;
			if (getppid() != pp)
				_exit(0);
			if (snap_req && wd_shm) {
				struct timespec tiny = { 0, 3000000 };

				kill(pp, SIGURG);
				/* Let the main thread (lower RT priority) run
				 * its handler and fill wd_shm before logging. */
				nanosleep(&tiny, NULL);
			}
			wd_one_line(pp, s, fd, 1, &h);
			if (have_prev) {
				uint32_t db = h.beat - prev_beat;

				if (db < 5000u)
					slow_secs++;
				else
					slow_secs = 0;
			}
			prev_beat = h.beat;
			have_prev = 1;
			if (s >= 10u && slow_secs >= 4u && !demoted &&
			    h.state == 'R' && h.dcpu >= 80 && h.dbeat < 1500u) {
				struct sched_param sp0 = { .sched_priority = 0 };
				char mb[160];
				int mn;
				int dr = (int)syscall(SYS_sched_setscheduler,
					(pid_t)pp, SCHED_OTHER, &sp0);

				if (dr == 0)
					demoted = 1;
				mn = snprintf(mb, sizeof(mb),
					"[wd] demote%s main pid=%d at s=%u beat=%u slow=%u errno=%d\n",
					dr ? " FAILED" : "", (int)pp, s, h.beat,
					slow_secs, dr ? errno : 0);
				if (fd >= 0 && mn > 0) {
					ssize_t w = write(fd, mb, (size_t)mn);

					(void)w;
				}
				if (mn > 0) {
					ssize_t w = write(1, mb, (size_t)mn);

					(void)w;
				}
			}
		}
		if (!keep)
			kill(pp, SIGKILL);
		_exit(0);
	}
}

#ifndef SCHED_IDLE
#define SCHED_IDLE 5
#endif
static int sdlog_started;

static void sdlog_add(char *b, size_t cap, int *n, const char *s)
{
	size_t l = strlen(s);
	size_t r = cap - 1u > (size_t)(*n < 0 ? 0 : *n) ?
			   cap - 1u - (size_t)(*n < 0 ? 0 : *n) :
			   0;

	if (*n < 0)
		*n = 0;
	if (l > r)
		l = r;
	memcpy(b + *n, s, l);
	*n += (int)l;
	b[*n] = 0;
}

static void sdlog_proc(const char *path, char *b, size_t cap, int *n,
		       int interrupts)
{
	char buf[4096];
	int f = open(path, O_RDONLY);
	ssize_t k;

	if (f < 0)
		return;
	k = read(f, buf, sizeof(buf) - 1);
	close(f);
	if (k <= 0)
		return;
	buf[k] = 0;
	for (char *p = buf; *p && *n < (int)cap - 160;) {
		char *e = strchr(p, '\n'), *line = p;
		int keep;

		if (e)
			*e = 0;
		while (*line == ' ' || *line == '\t')
			line++;
		if (interrupts)
			keep = strstr(line, "mocirq") ||
			       strstr(line, "irqfwd") ||
			       strstr(line, "musb") ||
			       strstr(line, "mmc") ||
			       strstr(line, "sdhci") ||
			       strstr(line, "usb") ||
			       strstr(line, "adi") ||
			       strstr(line, "rtc");
		else
			keep = !strncmp(line, "cpu ", 4) ||
			       !strncmp(line, "intr ", 5) ||
			       !strncmp(line, "ctxt ", 5) ||
			       !strncmp(line, "procs_running ", 14) ||
			       !strncmp(line, "procs_blocked ", 14) ||
			       !strncmp(line, "softirq ", 8);
		if (keep && *line) {
			sdlog_add(b, cap, n, line);
			sdlog_add(b, cap, n, "; ");
		}
		if (!e)
			break;
		p = e + 1;
	}
}

/* MOCORD_SD_LOG: low-priority (nice 19 / SCHED_IDLE) child copies compact
 * per-second diagnostics to the SD card, so a guest freeze still leaves a
 * persistent trail for the next boot.  The FIFO watchdog and mocord's RT
 * main loop never touch the card here; this child only appends bounded
 * lines and flushes once per second. */
static void sdlog_start(void)
{
	const char *path = getenv("MOCORD_SD_LOG");
	const char *wdp;
	pid_t pp, p;

	if (sdlog_started || !path || !*path)
		return;
	sdlog_started = 1;
	wdp = getenv("MOCORD_WD_LOG");
	if (!wdp || !*wdp)
		wdp = "/tmp/mocord-wd.log";
	pp = getpid();
	p = fork();
	if (p < 0) {
		printf("  sdlog: fork: %s\n", strerror(errno));
		return;
	}
	if (p > 0) {
		printf("  sdlog: child %d -> %s\n", (int)p, path);
		return;
	}
	{
		struct sched_param sp = { .sched_priority = 0 };
		char out[4096], wdbuf[1800];
		int sdf = -1, wdf = -1;
		off_t wdoff = 0;

		(void)nice(19);
		(void)syscall(SYS_sched_setscheduler, 0, SCHED_IDLE, &sp);
		for (;;) {
			struct timespec req = { 1, 0 }, rem;
			struct stat st;
			int n = 0, k;

			if (getppid() != pp || kill(pp, 0))
				_exit(0);
			if (sdf < 0)
				sdf = open(path, O_WRONLY | O_CREAT |
						   O_APPEND,
					   0644);
			if (wdf < 0)
				wdf = open(wdp, O_RDONLY);
			if (sdf >= 0) {
				if (fstat(sdf, &st) == 0 &&
				    st.st_size > 2 * 1024 * 1024) {
					if (ftruncate(sdf, 0) == 0)
						lseek(sdf, 0, SEEK_SET);
				}
				{
					int ui = open("/proc/uptime",
						      O_RDONLY);
					char ub[64] = "";

					if (ui >= 0) {
						char *e;

						k = (int)read(ui, ub,
							      sizeof(ub) - 1);
						close(ui);
						if (k > 0) {
							ub[k] = 0;
							e = strpbrk(ub,
								    " \r\n");
							if (e)
								*e = 0;
						}
					}
					k = snprintf(out, sizeof(out),
						     "S up=%s", ub);
					if (k < 0)
						k = 0;
					if (k >= (int)sizeof(out))
						k = (int)sizeof(out) - 1;
					n = k;
				}
				sdlog_proc("/proc/stat", out, sizeof(out),
					   &n, 0);
				sdlog_proc("/proc/interrupts", out,
					   sizeof(out), &n, 1);
				if (wd_shm) {
					uint32_t r = wd_shm[WD_L115_REASON];
					const char *rn = r < L115_NREASON ?
								 l115_reason_names[r] :
								 "none";
					char line[300];
					int m = snprintf(
						line, sizeof(line),
						"l115=%s ev=%u ps=%u bl=%u ptr=%08x mk=%08x rtc=%08x pv=%08x r0=%08x r1=%08x us=%u l113=%u/%u/%u txk=%u txi=%u held=%u pmic=%s %08x=%08x ev=%u gpio=%u foff=%08x sw=%u; ",
						rn, wd_shm[WD_L115_EVENTS],
						wd_shm[WD_L115_PASS],
						wd_shm[WD_L115_BLOCK],
						wd_shm[WD_L115_PTR],
						wd_shm[WD_L115_MARK],
						wd_shm[WD_L115_RTC],
						wd_shm[WD_L115_PREV],
						wd_shm[WD_L115_R0],
						wd_shm[WD_L115_R1],
						wd_shm[WD_L115_US],
						wd_shm[WD_L113_EVENTS],
						wd_shm[WD_L113_PASS],
						wd_shm[WD_L113_BLOCK],
						wd_shm[WD_TX_TICKS],
						wd_shm[WD_TX_IRQS],
						wd_shm[WD_FWD_HELD],
						wd_shm[WD_PMIC_WR] ? "wr" :
								     "rd",
						wd_shm[WD_PMIC_ADDR],
						wd_shm[WD_PMIC_VAL],
						wd_shm[WD_PMIC_EVENTS],
						wd_shm[WD_GPIO_LINES],
						wd_shm[WD_FWD_OFF],
						wd_shm[WD_SWITCHES]);
					if (m > 0)
						sdlog_add(out, sizeof(out),
							  &n, line);
				}
				sdlog_add(out, sizeof(out), &n, "\n");
				if (wdf >= 0 && fstat(wdf, &st) == 0) {
					if (st.st_size < wdoff)
						wdoff = 0;
					if (st.st_size > wdoff) {
						k = (int)pread(
							wdf, wdbuf,
							sizeof(wdbuf) - 1,
							wdoff);
						if (k > 0) {
							wdoff += k;
							wdbuf[k] = 0;
							sdlog_add(
								out,
								sizeof(out),
								&n,
								wdbuf);
						}
					}
				}
				if (n > 0) {
					ssize_t w = write(sdf, out,
							  (size_t)n);

					(void)w;
					(void)fdatasync(sdf);
				}
			}
			while (nanosleep(&req, &rem) && errno == EINTR)
				req = rem;
		}
	}
}

static void setup(const char *fake)
{
	fake_hw = fake != NULL;
	struct sigaction sa = { .sa_flags = SA_SIGINFO | SA_NODEFER |
					    SA_ONSTACK };
	/* 8-byte aligned (AAPCS): printf of 64-bit values from a hook went wrong on a
	 * 4-aligned hook stack */
	static uint8_t sigstack[0x20000] __attribute__((aligned(16))),
		hookstack[0x20000] __attribute__((aligned(16)));
	stack_t ss = { .ss_sp = sigstack, .ss_size = sizeof(sigstack) };

	sigaltstack(&ss, NULL);
	sigstack_lo = (uint32_t)(uintptr_t)sigstack;
	sigstack_hi = sigstack_lo + (uint32_t)sizeof(sigstack);
	hook_stack_top =
		(uint32_t)(uintptr_t)(hookstack + sizeof(hookstack) - 16);
	sigemptyset(&sa.sa_mask);
	sigaddset(&sa.sa_mask, SIG_SWITCH);
	sigaddset(&sa.sa_mask, SIG_IRQ);
	sigaddset(&sa.sa_mask, SIG_TICK);
	sigaddset(&sa.sa_mask, SIG_HW);
	sigaddset(&sa.sa_mask, SIGALRM);
	/* SIG_SAMPLE is deliberately not in sa_mask: ITIMER_VIRTUAL must be
	 * able to interrupt a stock handler stuck inside tx_service. */
	char path[512];
	struct stat st;
	int fd;

	/* When the launcher staged the images to the card, nothing in this
	 * process needs /lib/firmware.  Free its ~14 MB ramfs-backed squashfs
	 * before loading the images, so copying code.bin and user.bin into
	 * swap-backed anonymous memory fits.  (The old "freefw" token after
	 * loadpad freed it too late for the images to be copied.) */
	if (strncmp(dir, "/lib/firmware", 13)) {
		long before = mem_available_kb();
		int r = umount2("/lib/firmware", MNT_DETACH);

		fw_freed = !r;
		printf("  freefw(early): umount /lib/firmware -> %d (%s), MemAvailable %ld -> %ld kB\n",
		       r, r ? strerror(errno) : "ok", before,
		       mem_available_kb());
	}

	if (fake) {
		memfd = open(fake, O_RDWR | O_CREAT, 0600);
		if (memfd < 0 || ftruncate(memfd, (off_t)1 << 32))
			die("%s: %s", fake, strerror(errno));
	} else {
		memfd = open("/dev/mem", O_RDWR | O_SYNC);
		if (memfd < 0)
			die("/dev/mem: %s", strerror(errno));
		fd = open("/proc/sys/vm/mmap_min_addr", O_WRONLY);
		if (fd >= 0) {
			if (write(fd, "0\n", 2) < 0)
				perror("mmap_min_addr");
			close(fd);
		}
	}

	map_fixed(IRAM_ALIAS, 0x2000, PROT_READ | PROT_WRITE | PROT_EXEC,
		  MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	load_file("iram.bin", IRAM_ALIAS, 0x2000);
	map_fixed(0x2000, 0x1E000, PROT_READ | PROT_WRITE, MAP_SHARED, memfd,
		  0x2000);
	/* 0x80000000..0x80800000 is CP/DSP SRAM outside Linux's memory node
	 * (0x80800000..0x83E00000); 0x80800000..CODE_VA overlaps Linux RAM, so
	 * use private zeroed anonymous pages for stock's descriptor-cleared
	 * windows instead of exposing the kernel's RAM through /dev/mem. */
	map_fixed(0x80000000u, 0x80800000u - 0x80000000u,
		  PROT_READ | PROT_WRITE, MAP_SHARED, memfd,
		  (off_t)0x80000000u);
	map_fixed(0x80800000u, CODE_VA - 0x80800000u, PROT_READ | PROT_WRITE,
		  MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	/* INOI CP descriptor records 3..5: these physical SRAM windows are
	 * zero-filled by the stock CP bootstrap, which mocord skips. The first
	 * one is a /dev/mem mapping (device memory): musl's memset uses
	 * unaligned stores, which fault there, so use aligned stores. */
	safe_memset((void *)0x80000000u, 0, 0x20000);
	memset((void *)0x80874000u, 0, 0x6000);
	memset((void *)0x8088A000u, 0, 0x30000);

	/* Map the CP code lazily from the verified staged file.  lock_memory()
	 * marks CODE_VA..DATA_HI MLOCK_ONFAULT; MOCORD_PREFAULT=1 then touches
	 * all CP code while its verified page cache is warm, pinning it before
	 * layer 1 runs.  Run-98 lost the DSP to cold CP code pages faulting from
	 * SD in the WTX power-on window; user.bin stays pageable with
	 * MOCORD_LOCK=core so the 47 MB guest is not OOM-killed (run-94). */
	snprintf(path, sizeof(path), "%s/code.bin", dir);
	if (stat(path, &st))
		die("%s: %s", path, strerror(errno));
	code_map_len = ((size_t)st.st_size + PG - 1) & ~(size_t)(PG - 1);
	map_verified_image(path, CODE_VA, code_map_len, (size_t)st.st_size,
			   PROT_READ | PROT_WRITE | PROT_EXEC);
	printf("setup: code image loaded and verified (MemAvailable %ld kB)\n",
	       mem_available_kb());
	/* Stock's boot-mode classifier sub_80AE16AC returns 3 (charge-only)
	 * whenever the PMIC reports a charger, which powers the RF/PS stack
	 * down. The USB cable is always attached while Linux runs. Mode 0 is
	 * not usable: FUN_80ae17b4 sends it to func_0x80a9e66a (shutdown/halt)
	 * when func_0x80a35c1a() is 0 (observed run 25). Mode 4 is the stock
	 * full-boot path proven to register and report real AT measurements,
	 * and falls through the classifier's mode switch unconditionally. */
	if (*(volatile uint16_t *)0x80AE16FAu == 0x2003u) {
		*(volatile uint16_t *)0x80AE16FAu = 0x2004u;
		__builtin___clear_cache((char *)0x80AE16FAu,
					(char *)(0x80AE16FAu + 2));
		printf("setup: patched boot-mode classifier at 0x80ae16fa -> mode 4\n");
	} else {
		printf("!! setup: unexpected %#x at 0x80ae16fa\n",
		       *(volatile uint16_t *)0x80AE16FAu);
	}
	/* The classifier above only stores its mode in the PS block at
	 * [0x8173202c+8] (0x80a9c51c).  CP init 0x80ae1b56 at 0x80ae1b70 calls
	 * 0x80a9c37a itself and branches to the charge-only path (0x80ae1b92)
	 * when the raw result is 3 or 5, or the 0x80ae1bba path for 1.  On run 34
	 * the raw result at boot was 3/5, so the normal PS init 0x80a9c3ba never
	 * ran: PS state [0x8173202c+12] stayed 0 and 0x8173568c stayed NULL.
	 * Force the CP init result to 4 so it takes the 0x80a9c3ba full-boot path
	 * regardless of the charger/USB state. */
	if (*(volatile uint16_t *)0x80AE1B74u == 0xB280u) {
		*(volatile uint16_t *)0x80AE1B74u = 0x2004u; /* uxth -> movs r0,#4 */
		__builtin___clear_cache((char *)0x80AE1B74u,
					(char *)(0x80AE1B74u + 2));
		printf("setup: patched CP init mode result at 0x80ae1b74 -> 4\n");
	} else {
		printf("!! setup: unexpected %#x at 0x80ae1b74\n",
		       *(volatile uint16_t *)0x80AE1B74u);
	}
	/* Before PS init, stock CP init FUN_80ae17b4 draws the boot logo through
	 * the stock LCD layer: 0x80aa1556 -> 0x80aa106a -> 0x80b46398 ->
	 * 0x80b42236 -> 0x80ab1de2, which then waits forever (TX_WAIT_FOREVER)
	 * for bit 0 of the "lcd abstract layer event" ([0x817320cc+8], event
	 * group 0x82de5094, flags stayed 0).  FPLinux's Linux display driver
	 * owns the panel, so the stock LCD completion interrupt is never
	 * delivered to the CP and CP init never reaches 0x80a9c37a/0x80a9c3ba
	 * (PS state [0x8173202c+12] stayed 0, run 35).  The logo is not needed
	 * for the modem, so drop that one call and let the rest of
	 * FUN_80ae17b4 (and then PS init) run. */
	if (*(volatile uint32_t *)0x80AA158Cu == 0xFD6DF7FFu) {
		*(volatile uint32_t *)0x80AA158Cu = 0xBF00BF00u; /* bl -> nop;nop */
		__builtin___clear_cache((char *)0x80AA158Cu,
					(char *)(0x80AA158Cu + 4));
		printf("setup: skipped stock boot-logo draw at 0x80aa158c\n");
	} else {
		printf("!! setup: unexpected %#x at 0x80aa158c\n",
		       *(volatile uint32_t *)0x80AA158Cu);
	}
	map_fixed(DATA_LO, DATA_HI - DATA_LO,
		  PROT_READ | PROT_WRITE | PROT_EXEC,
		  MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
	load_file("rw.bin", RW_VA, 0x61194);
	/* INOI AP image: user.bin is prepared with a 0x200-byte zero prefix
	 * so its payload (runtime base 0x88000200) maps directly at
	 * 0x88000000.  Keep it as a verified clean file mapping (not an
	 * anonymous copy) so cold AP pages can be evicted without zram;
	 * hooks get their own writable COW page via make_hook_page_writable. */
	snprintf(path, sizeof(path), "%s/user.bin", dir);
	if (!stat(path, &st)) {
		size_t map_len = ((size_t)st.st_size + PG - 1) & ~(size_t)(PG - 1);

		if (st.st_size < 0x200)
			die("%s: missing 0x200-byte AP prefix", path);
		user_len = (uint32_t)(st.st_size - 0x200);
		user_map_len = map_len;
		map_verified_image(path, 0x88000000u, map_len,
				   (size_t)st.st_size,
				   PROT_READ | PROT_EXEC);
		printf("user image loaded at 0x88000200 (%#llx bytes, MemAvailable %ld kB)\n",
		       (long long)user_len, mem_available_kb());
	}
	/* stock's memory pools (INFRA, STACK, OSA: 0x8276d000 up), used once its
	 * own memory managers are initialised (docs/modem.md); pages come on first use */
	map_fixed(DATA_HI, 0x83FE0000u - DATA_HI,
		  PROT_READ | PROT_WRITE | PROT_EXEC,
		  MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
	/* INOI CP descriptor record 8 (zero 0x82fe0000/0x20000) lies inside
	 * this anonymous pool range; make it explicitly zero. */
	memset((void *)0x82FE0000u, 0, 0x20000);
	map_fixed(POOL_VA, POOL_SIZE, PROT_READ | PROT_WRITE,
		  MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);

	snprintf(path, sizeof(path), "%s/nv.bin", dir);
	printf("setup: loading %s\n", path);
	fd = open(path, O_RDONLY);
	if (fd < 0 || fstat(fd, &st))
		die("%s: %s", path, strerror(errno));
	nv_len = st.st_size;
	nv = malloc(nv_len);
	if (!nv)
		die("nv.bin: out of memory");
	read_verified(fd, path, nv, nv_len);
	close(fd);
	printf("setup: NV loaded (%zu bytes)\n", nv_len);

	sa.sa_sigaction = on_segv;
	sigaction(SIGSEGV, &sa, NULL);
	sigaction(SIGBUS, &sa, NULL);
	sa.sa_sigaction = on_ill;
	sigaction(SIGILL, &sa, NULL);
	sa.sa_sigaction = on_alarm;
	sigaction(SIGALRM, &sa, NULL);
	sa.sa_sigaction = on_switch;
	sigaction(SIG_SWITCH, &sa, NULL);
	sa.sa_sigaction = on_irq;
	sigaction(SIG_IRQ, &sa, NULL);
	sigaction(SIG_TICK, &sa, NULL);
	sigaction(SIG_HW, &sa, NULL);
	sa.sa_sigaction = on_sample;
	sigaction(SIG_SAMPLE, &sa, NULL);
	{
		struct sigaction snap = { .sa_flags = SA_SIGINFO | SA_ONSTACK |
							    SA_RESTART };

		/* Block every other signal while on_snap snapshots.  The
		 * context-switching handlers use SA_NODEFER; if one interrupts
		 * on_snap on the shared signal stack, its saved frame can be
		 * resumed as a stock context and on_snap re-enters forever
		 * (run-114: ~550k snapshots/s from t=11, CPU pinned). */
		sigfillset(&snap.sa_mask);
		snap.sa_sigaction = on_snap;
		sigaction(SIGURG, &snap, NULL);
	}
	printf("setup: installing hooks\n");
	load_hooks();
	install_debug_hooks();
	install_hw_timer();
	install_usb_fake();
	printf("setup: ready\n");
}

static uint32_t num(const char *s)
{
	return (uint32_t)strtoul(s, NULL, 0);
}

static void run(char *cmd);
static void lock_memory(void);

static void run(char *cmd)
{
	char *f[8];
	int n = 0;

	for (char *t = strtok(cmd, ":"); t && n < 8; t = strtok(NULL, ":"))
		f[n++] = t;
	if (n >= 2 && (!strcmp(f[0], "call") || !strcmp(f[0], "acall"))) {
		/* call: Thumb entry; acall: ARM-mode entry (veneers such as 0x813ef820) */
		uint32_t (*fn)(uint32_t, uint32_t, uint32_t, uint32_t) =
			(void *)(uintptr_t)(f[0][0] == 'a' ? num(f[1]) & ~3u :
							     num(f[1]) | 1);
		uint32_t a[4] = { 0 };
		struct timespec t0, t1;

		for (int i = 2; i < n && i < 6; i++)
			a[i - 2] = num(f[i]);
		printf("> call %s\n", f[1]);
		fflush(stdout);
		emulated = mapped_pages = 0;
		clock_gettime(CLOCK_MONOTONIC, &t0);
		if (sigsetjmp(abort_call, 1)) {
			alarm(0);
			in_call = 0;
			in_hook = 0;
			printf("  aborted\n");
			return;
		}
		in_call = 1;
		sample_start();
		alarm(call_timeout);
		uint32_t r = fn(a[0], a[1], a[2], a[3]);

		alarm(0);
		in_call = 0;
		clock_gettime(CLOCK_MONOTONIC, &t1);
		printf("  returns %#x (%.1f ms, %lu emulated accesses, %lu I/O pages mapped)\n",
		       r,
		       (t1.tv_sec - t0.tv_sec) * 1e3 +
			       (t1.tv_nsec - t0.tv_nsec) / 1e6,
		       emulated, mapped_pages);
	} else if (n >= 2 &&
		   !strcmp(f[0], "isr")) { /* isr:LINE  run its handler once */
		uint32_t index, h = stock_lisr(num(f[1]), &index);
		char c[40];

		if (!h)
			die("line %s: stock registered no handler", f[1]);
		snprintf(c, sizeof(c), "call:%#x:%u", h & ~1u, num(f[1]));
		run(c);
	} else if (n == 3 && !strcmp(f[0], "load")) { /* load:FILE:ADDR */
		int fd = open(f[1], O_RDONLY);
		struct stat st;

		if (fd < 0 || fstat(fd, &st))
			die("%s: %s", f[1], strerror(errno));
		for (off_t done = 0; done < st.st_size;) {
			ssize_t k = pread(fd,
					  (char *)(uintptr_t)num(f[2]) + done,
					  st.st_size - done, done);

			if (k <= 0)
				die("%s: read failed", f[1]);
			done += k;
		}
		close(fd);
		printf("  loaded %s (%#llx bytes) at %#x\n", f[1],
		       (long long)st.st_size, num(f[2]));
	} else if (n == 4 &&
		   !strcmp(f[0], "loadpad")) { /* loadpad:FILE:ADDR:LEN */
		const char *path = f[1];
		uint32_t dst = num(f[2]), len = num(f[3]);
		int fd = open(path, O_RDONLY);
		struct stat st;

		if (fd < 0 || fstat(fd, &st))
			die("%s: %s", path, strerror(errno));
		size_t want = st.st_size > (off_t)len ? len :
							(size_t)st.st_size;

		read_verified_ram(fd, path, dst, want);
		close(fd);
		/* Stock loads the raw partition bytes: image then 0xff padding. */
		if (want < len)
			safe_memset((void *)(uintptr_t)(dst + want), 0xff,
				    len - want);
		printf("  loadpad %s: %zu bytes at %#x, %u bytes 0xff (total %#x)\n",
		       path, want, dst, len - (uint32_t)want, len);
	} else if (n == 3 &&
		   !strcmp(f[0], "hook")) { /* hook:ADDR:NAME */
		uint32_t at = num(f[1]);
		size_t i;

		for (i = 0; i < sizeof(impls) / sizeof(impls[0]); i++)
			if (!strcmp(impls[i].name, f[2]))
				break;
		if (i == sizeof(impls) / sizeof(impls[0]))
			die("hook: unknown %s", f[2]);
		if (n_hooked == 128)
			die("too many hooks");
		hooked[n_hooked].at = at;
		snprintf(hooked[n_hooked].name, sizeof(hooked[0].name),
			 "%s", f[2]);
		memcpy(hooked[n_hooked].orig, (void *)(uintptr_t)at, 12);
		hooked[n_hooked].raw = impls[i].raw;
		if (impls[i].raw == 2) {
			hooked[n_hooked].stub = impls[i].fn;
			hook_arm(at, impls[i].fn);
		} else if (impls[i].raw == 1) {
			hooked[n_hooked].stub = impls[i].fn;
			hook(at, impls[i].fn);
		} else {
			hooked[n_hooked].stub =
				make_hook_stub(impls[i].fn);
			hook(at, hooked[n_hooked].stub);
		}
		n_hooked++;
		printf("  hooked %#x as %s\n", at, f[2]);
	} else if (n == 3 &&
		   !strcmp(f[0],
			   "physsum")) { /* physsum:PHYS:LEN  hash per MiB */
		uint32_t pa = num(f[1]), len = num(f[2]);

		for (uint32_t o = 0; o < len; o += 0x100000) {
			uint32_t k = len - o < 0x100000 ? len - o : 0x100000,
				 h = 2166136261u;
			uint8_t *p = mmap(NULL, k, PROT_READ, MAP_SHARED, memfd,
					  (off_t)(pa + o));

			if (p == MAP_FAILED)
				die("physsum %#x: %s", pa + o, strerror(errno));
			for (uint32_t i = 0; i < k; i++)
				h = (h ^ p[i]) * 16777619u;
			munmap(p, k);
			printf("  %#x %08x\n", pa + o, h);
		}
	} else if (n >= 2 &&
		   !strcmp(f[0],
			   "chain")) { /* chain:ADDR:OFF:OFF..  follow pointers */
		uint32_t p = num(f[1]);

		for (int k = 1; k < n; k++) {
			uint32_t *w;

			if (k > 1)
				p += num(f[k]);
			if (p < 0x80000000u || p >= 0x888601C0u || (p & 3)) {
				printf("  %#x: not readable\n", p);
				break;
			}
			w = (uint32_t *)(uintptr_t)p;
			printf("  [%#x] = %08x %08x %08x %08x\n", p, w[0], w[1],
			       w[2], w[3]);
			p = w[0];
		}
	} else if (n == 2 &&
		   !strcmp(f[0],
			   "native")) { /* native:NAME  undo those hooks */
		unsigned k = 0;

		for (unsigned i = 0; i < n_hooked; i++)
			if (!strcmp(hooked[i].name, f[1])) {
				memcpy((void *)(uintptr_t)hooked[i].at,
				       hooked[i].orig, 12);
				__builtin___clear_cache(
					(char *)(uintptr_t)hooked[i].at,
					(char *)(uintptr_t)hooked[i].at + 12);
				k++;
			}
		printf("  %u \"%s\" hooks removed: stock's own code runs there\n",
		       k, f[1]);
	} else if (n == 1 && !strcmp(f[0], "txinit")) {
		tx_init();
		printf("  MemAvailable %ld kB after txinit\n",
		       mem_available_kb());
	} else if (n == 2 && !strcmp(f[0], "txrun")) { /* txrun:MS */
		tx_run(num(f[1]));
	} else if (n == 1 && !strcmp(f[0], "txtest")) {
		tx_test();
	} else if (n == 2 &&
		   !strcmp(f[0], "raise")) { /* raise:LINE before txrun */
		tx_raise(num(f[1]));
	} else if (n == 2 &&
		   !strcmp(f[0], "serve")) { /* serve:PORT, then txrun:0 */
		serve_start(num(f[1]));
	} else if (n == 3 &&
		   !strcmp(f[0],
			   "at")) { /* at:MS:COMMAND  e.g. at:2000:AT+CPIN? */
		if (n_later < LATER_MAX) {
			later[n_later].ms = num(f[1]);
			snprintf(later[n_later].at, sizeof(later[0].at) - 2,
				 "%s", f[2]);
			n_later++;
		}
	} else if (n >= 3 &&
		   !strcmp(f[0], "later")) { /* later:MS:ADDR[:ARG..] */
		if (n_later < LATER_MAX) {
			later[n_later].ms = num(f[1]);
			later[n_later].fn = num(f[2]);
			for (int i = 3; i < n && i < 7; i++)
				later[n_later].a[i - 3] = num(f[i]);
			n_later++;
		}
	} else if (n == 2 &&
		   !strcmp(f[0], "park")) { /* park:NAME (spaces as +) */
		if (n_parked < 48) {
			snprintf(parked[n_parked], sizeof(parked[0]), "%s",
				 f[1]);
			for (char *c = parked[n_parked]; *c; c++)
				if (*c == '+')
					*c = ' ';
			n_parked++;
		}
	} else if (n == 3 &&
		   !strcmp(f[0], "prio")) { /* prio:NAME:N (spaces as +) */
		/* Deferred to later_entry at the same logical time as the
		 * preceding later:/at: entry (normally the 1000 ms CP-init call),
		 * so stock's protocol threads exist when the priority changes. */
		if (n_later < LATER_MAX) {
			snprintf(later[n_later].prio,
				 sizeof(later[0].prio), "%s", f[1]);
			for (char *c = later[n_later].prio; *c; c++)
				if (*c == '+')
					*c = ' ';
			later[n_later].prio_val = num(f[2]);
			later[n_later].ms = n_later ? later[n_later - 1].ms : 0;
			n_later++;
		} else {
			printf("  prio: later table full\n");
		}
	} else if (n == 1 &&
		   !strcmp(f[0], "threads")) { /* stock's thread list */
		tx_dump_threads();
	} else if (n == 1 &&
		   !strcmp(f[0],
			   "irqfwd")) { /* claim stock's lines from Linux */
		fwd_open();
	} else if (n == 1 &&
		   !strcmp(f[0], "lines")) { /* stock's registered handlers */
		for (uint32_t i = 0; i < 128; i++) {
			uint32_t *e =
				(uint32_t *)(uintptr_t)(ISR_TABLE + 28 * i);

			if (e[4] || e[6])
				printf("  line %u: handler %#x / %#x\n", e[1],
				       e[4], e[6]);
		}
	} else if (n == 4 && !strcmp(f[0], "dump")) { /* dump:ADDR:LEN:FILE */
		int fd = open(f[3], O_WRONLY | O_CREAT | O_TRUNC, 0644);
		uint32_t a = num(f[1]), len = num(f[2]);

		if (fd < 0 ||
		    write(fd, (void *)(uintptr_t)a, len) != (ssize_t)len)
			die("%s: %s", f[3], strerror(errno));
		close(fd);
		printf("  dumped %#x+%#x to %s\n", a, len, f[3]);
	} else if (n == 2 && !strcmp(f[0], "trace")) { /* trace:1 | trace:0 */
		tracing = num(f[1]);
		if (tracing) { /* unmap the I/O pages so every access traps */
			for (unsigned k = 0; k < n_io_pages; k++)
				munmap((void *)(uintptr_t)io_pages[k], PG);
			n_io_pages = 0;
		}
	} else if (n == 1 && !strcmp(f[0], "freefw")) {
		/* Drop the firmware squashfs from RAM once every stock image has
		 * been read.  switch_root already unlinked /firmware.squashfs, so
		 * the loop device is its last reference; unmounting it releases
		 * ~14 MB that the CP's pools need. */
		if (fw_freed) {
			printf("  freefw: already unmounted, MemAvailable %ld kB\n",
			       mem_available_kb());
		} else {
			long before = mem_available_kb();
			int r = umount2("/lib/firmware", MNT_DETACH);

			fw_freed = !r;
			printf("  freefw: umount /lib/firmware -> %d (%s), MemAvailable %ld -> %ld kB\n",
			       r, r ? strerror(errno) : "ok", before,
			       mem_available_kb());
		}
	} else if (n == 1 && !strcmp(f[0], "lockmem")) {
		lock_memory();
	} else if (n == 2 && !strcmp(f[0], "sleep")) { /* sleep:MS */
		usleep(num(f[1]) * 1000);
		printf("  slept %u ms\n", num(f[1]));
	} else if (n == 2 && !strcmp(f[0], "timeout")) { /* timeout:SECONDS */
		call_timeout = num(f[1]);
	} else if (n == 3 && !strcmp(f[0], "set")) {
		*(volatile uint32_t *)(uintptr_t)num(f[1]) = num(f[2]);
	} else if (n == 2 && !strcmp(f[0], "get")) {
		printf("> get %#x\n", num(f[1]));
		printf("  [%#x] = %#x\n", num(f[1]),
		       *(volatile uint32_t *)(uintptr_t)num(f[1]));
	} else if (n == 3 && !strcmp(f[0], "pw")) {
		pwr(num(f[1]), num(f[2]), 4);
	} else if (n == 2 && !strcmp(f[0], "pr")) {
		printf("> pr %#x\n", num(f[1]));
		printf("  phys %#x = %#x\n", num(f[1]), prd(num(f[1]), 4));
	} else {
		die("bad command %s", f[0]);
	}
	fflush(stdout);
}

/*
 * Keep stock's pages in RAM while the CP runs.  The GSM DSP needs layer 1 to
 * answer within its 4.6 ms frame; a major page fault (CP code/CP data or a
 * user-image page evicted to SD/zram) takes longer and the DSP reports its
 * own assert (dspintisr.c:0x24B, "dsp assert 0x1c20/0x1c61,...").
 * MLOCK_ONFAULT over CODE_VA..DATA_HI and (unless MOCORD_LOCK=core) the user
 * image pins pages when stock touches them, while stock's memory pools stay
 * pageable/zram-backed.  Run-98 showed that on-fault locking alone still lets
 * never-touched CP code pages be evicted from the page cache; when layer 1
 * first reached them inside WTX's power-on critical section they major-faulted
 * from SD and the DSP asserted.  Default MOCORD_PREFAULT=1 therefore touches
 * all CP code right after locking while its verified page cache is warm, so
 * every CP code page is resident and unevictable before the CP starts.
 * MOCORD_LOCK=core (launcher default, sibling LTE recipe) leaves user.bin
 * pageable: run-94 OOM-killed mocord when the whole image and ~17 MB of
 * unevictable pages coexisted on the 47 MB guest.  Our own image/libraries
 * are locked per VMA so the fault/signal handler never faults while the CP
 * runs.  MOCORD_LOCK=0 turns this off; "all" uses mlockall; "1" also pins the
 * user image on fault.
 */
static void lock_memory(void)
{
	const char *e = getenv("MOCORD_LOCK");
	long before = mem_available_kb();

	if (e && !strcmp(e, "0")) {
		printf("lockmem: off (MOCORD_LOCK=0), MemAvailable %ld kB\n",
		       before);
		return;
	}
	if (e && !strcmp(e, "all")) {
		if (mlockall(MCL_CURRENT | MCL_FUTURE | 4 /* MCL_ONFAULT */))
			printf("mlockall: %s\n", strerror(errno));
		else
			printf("memory locked on fault (all)\n");
	} else {
		FILE *f = fopen("/proc/self/maps", "r");
		char line[512];
		unsigned long total = 0;
		unsigned n = 0;

		/* Lock each file-backed VMA of our own executable and the
		 * dynamic loader/libraries separately (MLOCK_ONFAULT).  A
		 * single mlock2 over __executable_start.._end fails with
		 * ENOMEM whenever the linker leaves a gap/guard page between
		 * segments (run-98 left mocord's own image unlocked).  Skip
		 * code/user images and large ranges so nothing cold is
		 * prefaulted here. */
		if (f) {
			while (fgets(line, sizeof(line), f)) {
				unsigned long lo, hi, off, ino;
				char perms[8], dev[16], path[256] = "";
				char *p;

				if (sscanf(line, "%lx-%lx %7s %lx %15s %lu "
						 " %255[^\n]",
					   &lo, &hi, perms, &off, dev, &ino,
					   path) < 6)
					continue;
				p = path;
				while (*p == ' ' || *p == '\t')
					p++;
				if (*p != '/' || !ino)
					continue;
				if (lo >= CODE_VA && lo < DATA_HI)
					continue;
				if (user_map_len && lo >= 0x88000000u &&
				    lo < 0x88000000u + user_map_len)
					continue;
				if (hi <= lo || hi - lo > 0x200000u ||
				    total + (hi - lo) > 0x400000u)
					continue;
				if (syscall(SYS_mlock2, lo, hi - lo,
					    1 /* MLOCK_ONFAULT */)) {
					printf("mlock2 %#lx+%#lx: %s\n", lo,
					       hi - lo, strerror(errno));
					continue;
				}
				total += hi - lo;
				n++;
			}
			fclose(f);
		}
		printf("mocord image/libraries locked: %u ranges, %lu kB\n",
		       n, total / 1024);
		/* Code mapping is exactly CODE_VA..DATA_LO; CP RW/BSS data
		 * is DATA_LO..DATA_HI.  Mark both ONFAULT; none of these pages
		 * are prefaulted by the lazy mapping, only hook/patch pages
		 * and copied rw.bin pages are resident now. */
		if (syscall(SYS_mlock2, CODE_VA,
			    code_map_len ? code_map_len : DATA_LO - CODE_VA,
			    1 /* MLOCK_ONFAULT */))
			printf("mlock2 CP code %#x+%zu: %s\n", CODE_VA,
			       (size_t)(code_map_len ? code_map_len :
						      DATA_LO - CODE_VA),
			       strerror(errno));
		else
			printf("CP code %#x+%zu locked on fault (MemAvailable %ld kB)\n",
			       CODE_VA,
			       (size_t)(code_map_len ? code_map_len :
						      DATA_LO - CODE_VA),
			       mem_available_kb());
		if (syscall(SYS_mlock2, DATA_LO, DATA_HI - DATA_LO,
			    1 /* MLOCK_ONFAULT */))
			printf("mlock2 CP data %#x..%#x: %s\n", DATA_LO,
			       DATA_HI, strerror(errno));
		else
			printf("CP data %#x..%#x locked on fault (MemAvailable %ld kB)\n",
			       DATA_LO, DATA_HI, mem_available_kb());
		if (e && !strcmp(e, "core"))
			printf("user image not locked (MOCORD_LOCK=core)\n");
		else if (user_len) {
			if (syscall(SYS_mlock2, 0x88000000u, user_map_len,
				    1 /* MLOCK_ONFAULT */))
				printf("mlock2 user image: %s\n",
				       strerror(errno));
			else
				printf("user image %#x+%zu locked on fault (MemAvailable %ld kB, hooks kept)\n",
				       0x88000000u, user_map_len,
				       mem_available_kb());
		}
	}
	e = getenv("MOCORD_PREFAULT");
	if (e && !strcmp(e, "1")) {
		volatile uint8_t sum = 0;
		uint32_t ce = CODE_VA +
			(uint32_t)(code_map_len ? code_map_len :
						  DATA_LO - CODE_VA);
		unsigned pages = 0;

		/* Touch every CP code page now, while the freshly verified
		 * page cache is still warm and the stack is not powered on.
		 * With MLOCK_ONFAULT above, each first touch also locks the
		 * page.  Run-98 showed cold code pages evicted under memory
		 * pressure and then major-faulted from SD inside the WTX
		 * power-on window (2 major faults -> dsp assert 0x1c20). */
		for (uint32_t a = CODE_VA; a < ce; a += PG) {
			sum += *(volatile uint8_t *)(uintptr_t)a;
			pages++;
		}
		(void)sum;
		printf("stock kernel image prefaulted (%u pages, MemAvailable %ld kB)\n",
		       pages, mem_available_kb());
		{
			long rss, lck;
			size_t cl = code_map_len ? code_map_len :
							   DATA_LO - CODE_VA;

			range_smaps_kb(CODE_VA, CODE_VA + (uint32_t)cl, &rss, &lck);
			printf("  range code %#x+%zu: Rss %ld kB Locked %ld kB\n",
			       CODE_VA, cl, rss, lck);
			range_smaps_kb(DATA_LO, DATA_HI, &rss, &lck);
			printf("  range cpdata %#x..%#x: Rss %ld kB Locked %ld kB\n",
			       DATA_LO, DATA_HI, rss, lck);
			if (user_map_len) {
				range_smaps_kb(0x88000000u,
					       0x88000000u + (uint32_t)user_map_len,
					       &rss, &lck);
				printf("  range user %#x+%zu: Rss %ld kB Locked %ld kB\n",
				       0x88000000u, user_map_len, rss, lck);
			}
		}
	}
	printf("lockmem: MemAvailable %ld -> %ld kB\n", before,
	       mem_available_kb());
	mem_summary("lockmem");
}

int main(int argc, char **argv)
{
	const char *fake = NULL;
	int i = 1;

	/* The launcher streams our stdout to the gadget serial console.  If
	 * the host reader is not draining it yet (or falls behind), a blocking
	 * write from the emulated CP stops all stock execution and starves
	 * the DSP until it asserts (run-57/58: /dev/ttyGS0 filled while the
	 * host reader was not attached).  Never let log output block the
	 * modem: write what fits and drop the rest. */
	fcntl(1, F_SETFL, fcntl(1, F_GETFL) | O_NONBLOCK);
	fcntl(2, F_SETFL, fcntl(2, F_GETFL) | O_NONBLOCK);
	setvbuf(stdout, NULL, _IOLBF, 0);
	for (; i < argc && argv[i][0] == '-'; i++) {
		if (!strcmp(argv[i], "--fake") && i + 1 < argc)
			fake = argv[++i];
		else if (!strcmp(argv[i], "-d") && i + 1 < argc)
			dir = argv[++i];
		else
			die("usage: mocord [--fake FILE] [-d DIR] call:ADDR[:ARG..] set:A:V get:A pw:P:V pr:P ...");
	}
	/* the AT client may close its socket while stock writes a URC to it:
	 * without this, SIGPIPE ends mocord silently (it did mid-call) */
	signal(SIGPIPE, SIG_IGN);
	/* if the guest runs out of RAM, let the OOM killer take mocord (and
	 * leave sshd/usb networking alive) instead of a random process */
	{
		int fd = open("/proc/self/oom_score_adj", O_WRONLY);

		if (fd >= 0) {
			if (write(fd, "1000\n", 5) != 5)
				perror("oom_score_adj");
			close(fd);
		}
	}
	printf("mocord: MemAvailable %ld kB at start\n", mem_available_kb());
	if (getenv("MOCORD_RTPROF") && strcmp(getenv("MOCORD_RTPROF"), "0")) {
		rtp_base = rtp_now();
		rtp = 1;
		printf("real-time profile on (MOCORD_RTPROF)\n");
	}
	if (getenv("MOCORD_FAULTPROF") && strcmp(getenv("MOCORD_FAULTPROF"), "0")) {
		rtp_faultprof = 1;
		printf("faultprof: major-fault page diagnostics on (MOCORD_FAULTPROF)\n");
	}
	if (getenv("MOCORD_IOTRAP") && strcmp(getenv("MOCORD_IOTRAP"), "0"))
		iot_parse(getenv("MOCORD_IOTRAP"));
	if (getenv("MOCORD_SIMDBG") && strcmp(getenv("MOCORD_SIMDBG"), "0")) {
		simdbg_on = 1;
		printf("simdbg: tracing SIM clock/gate and controller accesses\n");
	}
	if (getenv("MOCORD_SIMTRACE") && strcmp(getenv("MOCORD_SIMTRACE"), "0")) {
		simtr_on = 1;
		printf("simtr: tracing SIM state-machine calls\n");
	}
	if (getenv("MOCORD_L115") && strcmp(getenv("MOCORD_L115"), "0")) {
		l115_on = 1;
		printf("line115-gate: opt-in enabled (MOCORD_L115)\n");
	}
	tr_load();
	{
		const char *e = getenv("MOCORD_TRACE");
		int non = 0;

		for (int m = 0; m < TR_NMOD; m++)
			non += !!tr.on[m];
		printf("trace: MOCORD_TRACE=%s -> %d/%d modules on (rate %u)\n",
		       e ? e : "(unset)", non, TR_NMOD, tr.rate);
	}
	if (getenv("MOCORD_FAKE") && strcmp(getenv("MOCORD_FAKE"), "0"))
		fake_parse(getenv("MOCORD_FAKE"));
	if (getenv("MOCORD_GUARD") && strcmp(getenv("MOCORD_GUARD"), "0"))
		guard_parse(getenv("MOCORD_GUARD"));
	if (getenv("MOCORD_NOWRITE") && strcmp(getenv("MOCORD_NOWRITE"), "0"))
		nowr_parse(getenv("MOCORD_NOWRITE"));
	setup(fake);
	/* Shared with the watchdog child before fork; on_snap also fills it.
	 * Allocate after setup's fixed mappings so mmap() cannot land in one. */
	wd_shm = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
		      MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	if ((void *)wd_shm == MAP_FAILED) {
		wd_shm = NULL;
		printf("watchdog shared memory: %s\n", strerror(errno));
	}
	/* locking/prefaulting happens through the launcher's "lockmem" token
	 * after "freefw" releases the firmware squashfs pages */
	watchdog_start();
	for (; i < argc; i++)
		run(argv[i]);
	return 0;
}
