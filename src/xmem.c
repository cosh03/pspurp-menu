/* Extra RAM for homebrew on 64 MB PSPs where the CFW leaves the user partition at its stock 24 MB. MIT.
 *
 * Seen on a PSP-2000 with the ARK-4 cIPL and ARK-4/ARK-5 (HW 2026-12-11): every game boot has p2 = 24 MB at
 * 0x08800000, p9 = 16 MB right after it, unassigned RAM up to p8 (1 MB at 0x0BB00000) and p11 (4 MB at 0x0BC00000),
 * whatever ARK's highmem setting or PARAM.SFO MEMSIZE says. The same players get ~50 MB on a Street with PRO.
 *
 * Written from the documented sysmem structures (uOFW, github.com/uofw/uofw: src/kd/sysmem/partition.h
 * SceSysmemMemoryPartition {next, addr, size, attr, firstCtlBlk, lastCtlBlk, ctlBlkCount}, SceSysmemCtlBlk
 * {next, prev, segCount, usedSeg, freeSeg, firstSeg, lastSeg, segs[30]} at 0x100-aligned addresses,
 * include/sysmem_kernel.h SceSysmemSeg {used:1 next:6 offset:25 | isProtected:1 sizeLocked:1 prev:6
 * checkOverflow:1 size:23}, offsets/sizes in 256-byte units; partition.c AddrToCB / PartitionQueryMaxFreeMemSize:
 * a partition is found by address range, free space is the free segments). No code from any CFW.
 *
 * The control blocks are found by matching those fields against what sceKernelQueryMemoryPartitionInfo reports
 * (one unique match in the kernel partition, else nothing is touched).
 *
 * What xmem_grow does, interrupts off, after re-checking: p2's last segment (free, reaching p2's end) and p2's
 * size grow by the room after p2: p9 (which must be one free segment) and the RAM after it that no partition covers,
 * up to max_kb, always leaving XMEM_P9_KEEP (1 MB) for p9: p9 keeps its control block and one free segment and moves
 * to the new end of p2 ([end, max(old p9 end, end + 1 MB))), so no address belongs to two partitions.
 *
 * HW Slim 2026-12-11: p2 grown over ALL of p9 (p9 left with size 0) to 40 MB or 51 MB kept its size into the game,
 * but the game hung at its first user code. HW Slim 2026-12-12 (probe "uprobe", xmem_user_probe): a user thread
 * reads/writes p9's RAM and the RAM after it up to 0x0BAFFFFF fine, the DDR runs in 64 MB mode and does not alias
 * (xmem_ddr_report), so user access is not what hung; every game boot allocates small blocks from p9 (High), which a
 * 0-size p9 refuses -> p9 now keeps 1 MB. The 0xBC000040.. words are only logged (xmem_prot_report). */
#include <pspkernel.h>
#include <pspsdk.h>
#include <pspsysmem_kernel.h>
#include "xmem.h"

typedef struct {
	unsigned used : 1;
	unsigned next : 6;
	unsigned offset : 25;
	unsigned isProtected : 1;
	unsigned sizeLocked : 1;
	unsigned prev : 6;
	unsigned checkOverflow : 1;
	unsigned size : 23;
} Seg;

typedef struct CtlBlk {
	struct CtlBlk *next, *prev;
	u16 segCount, usedSeg, freeSeg;
	u8 firstSeg, lastSeg;
	Seg segs[30];
} CtlBlk;

typedef struct Part {
	struct Part *next;
	u32 addr, size, attr;
	CtlBlk *firstCtlBlk, *lastCtlBlk;
	u32 ctlBlkCount;
} Part;

#define PHYS(a) ((a) & 0x1FFFFFFFu)
#define RAM_END 0x0C000000u   /* 64 MB from 0x08000000 */
#define XMEM_P9_KEEP 0x100000u   /* p9 keeps at least 1 MB at p2's new end */

static void ap(char *d, char *end, const char *s) { while (*d) d++; while (*s && d < end - 1) *d++ = *s++; *d = 0; }
static void apx(char *d, char *end, u32 v) {
	char b[12]; int n = 0; const char *h = "0123456789ABCDEF";
	for (int i = 7; i >= 0; i--) { int c = (v >> (i * 4)) & 15; if (c || n || i == 0) b[n++] = h[c]; }
	b[n] = 0; ap(d, end, b);
}
static void apd(char *d, char *end, int v) {
	char b[14]; int n = 0, neg = v < 0; unsigned u = neg ? (unsigned)-v : (unsigned)v;
	do { b[n++] = '0' + u % 10; u /= 10; } while (u && n < 12);
	char o[16]; int k = 0; if (neg) o[k++] = '-'; while (n) o[k++] = b[--n]; o[k] = 0; ap(d, end, o);
}

static int query(int p, PspSysmemPartitionInfo *pi) {
	pi->size = sizeof *pi; pi->startaddr = 0; pi->memsize = 0; pi->attr = 0;
	return sceKernelQueryMemoryPartitionInfo(p, pi);
}

void xmem_layout(char *rep, int cap) {
	char *e = rep + cap; rep[0] = 0;
	for (int p = 1; p <= 12; p++) {
		PspSysmemPartitionInfo pi;
		if (query(p, &pi) < 0) continue;
		ap(rep, e, " p"); apd(rep, e, p); ap(rep, e, "="); apx(rep, e, pi.startaddr); ap(rep, e, "+");
		apd(rep, e, (int)(pi.memsize >> 10)); ap(rep, e, "k");
	}
}

static int in_range(u32 v, u32 lo, u32 hi) { return v >= lo && v < hi; }

/* the one partition control block in the kernel partition [lo, hi) with Query's addr/size/attr; NULL if 0 or >1 */
static Part *find_part(const PspSysmemPartitionInfo *pi, u32 lo, u32 hi, int *count) {
	Part *hit = NULL; *count = 0;
	for (u32 a = lo; a + sizeof(Part) <= hi; a += 4) {
		const u32 *w = (const u32 *)a;
		if (w[1] != pi->startaddr || w[2] != pi->memsize || (w[3] & 0xF) != (pi->attr & 0xF)) continue;
		if (!in_range(w[4], lo, hi) || (w[4] & 0xFF) || !in_range(w[5], lo, hi) || (w[5] & 0xFF)) continue;
		if (w[6] < 1 || w[6] > 64) continue;
		hit = (Part *)a; (*count)++;
	}
	return *count == 1 ? hit : NULL;
}

static int kernel_range(u32 *lo, u32 *hi) {
	PspSysmemPartitionInfo k;
	if (query(1, &k) < 0 || !k.memsize) return -1;
	*lo = PHYS(k.startaddr) | 0x80000000u; *hi = *lo + k.memsize;
	return 0;
}

static void snap_part(char *rep, char *e, int p, u32 lo, u32 hi) {
	PspSysmemPartitionInfo pi; int n;
	ap(rep, e, " p"); apd(rep, e, p);
	if (query(p, &pi) < 0) { ap(rep, e, "=q?"); return; }
	ap(rep, e, "="); apx(rep, e, pi.startaddr); ap(rep, e, "+"); apd(rep, e, (int)(pi.memsize >> 10)); ap(rep, e, "k");
	Part *c = find_part(&pi, lo, hi, &n);
	if (!c) { ap(rep, e, " cb?"); apd(rep, e, n); return; }
	CtlBlk *b = c->firstCtlBlk;
	int shown = 0;
	for (u32 k = 0; k < c->ctlBlkCount && k < 4 && in_range((u32)b, lo, hi); k++, b = b->next) {
		ap(rep, e, " |");
		u32 i = b->firstSeg;
		for (int g = 0; g < 30 && i < 30 && shown < 14; g++, shown++) {
			Seg *s = &b->segs[i];
			ap(rep, e, s->used ? " U" : " F"); apd(rep, e, (int)(s->offset >> 2)); ap(rep, e, "+"); apd(rep, e, (int)(s->size >> 2));
			if (i == b->lastSeg) break;
			i = s->next;
		}
	}
	ap(rep, e, " mf="); apd(rep, e, (int)(sceKernelPartitionMaxFreeMemSize(p) >> 10));
}

void xmem_snapshot(char *rep, int cap) {
	char *e = rep + cap; rep[0] = 0;
	u32 lo, hi;
	if (kernel_range(&lo, &hi) < 0) { ap(rep, e, "query p1 failed"); return; }
	snap_part(rep, e, 2, lo, hi);
	snap_part(rep, e, 9, lo, hi);
}

#define XPROT ((volatile u32 *)0xBC000040u)
void xmem_prot_report(char *rep, int cap) {
	char *e = rep + cap; rep[0] = 0;
	ap(rep, e, "xprot");
	for (int i = 0; i < 16; i++) { ap(rep, e, " "); apx(rep, e, XPROT[i]); }
}

/* read-only: DDR controller config (0xBD000030: bit0 = 64 MB mode, bit4 always, per the open IPL SDK emcddr.c
 * DdrParams 32 MB {0x10} / 64 MB {0x11}), the system config word 0xBC100040, and an alias count: the upper 32 MB
 * compared (uncached) with the lower 32 MB at the same offset. If the DDR runs in 32 MB mode, 0x0A000000+o reads
 * the same RAM as 0x08000000+o (kernel code/data there: every non-zero sample matches). */
static int alias_count(u32 hi, u32 lo, int *nz) {
	int same = 0; *nz = 0;
	for (u32 k = 0; k < 64; k++) {
		u32 off = k * 0x7F00u + 0x40u;   /* spread over ~2 MB, not cache-line periodic */
		volatile u32 *a = (volatile u32 *)(hi + off), *b = (volatile u32 *)(lo + off);
		int z = 1, eq = 1;
		for (int i = 0; i < 16; i++) { u32 bv = b[i]; if (bv) z = 0; if (a[i] != bv) eq = 0; }
		if (!z) { (*nz)++; same += eq; }
	}
	return same;
}
void xmem_ddr_report(char *rep, int cap) {
	char *e = rep + cap; rep[0] = 0;
	ap(rep, e, "ddr30="); apx(rep, e, *(volatile u32 *)0xBD000030u);
	ap(rep, e, " ddr38="); apx(rep, e, *(volatile u32 *)0xBD000038u);
	ap(rep, e, " sys40="); apx(rep, e, *(volatile u32 *)0xBC100040u);
	static const u32 pairs[][2] = { { 0xAA000000u, 0xA8000000u }, { 0xAA100000u, 0xA8100000u }, { 0xAB000000u, 0xA9000000u },
	                                { 0xABB00000u, 0xA9B00000u } };
	for (unsigned i = 0; i < sizeof pairs / sizeof pairs[0]; i++) {
		int nz, same = alias_count(pairs[i][0], pairs[i][1], &nz);
		ap(rep, e, " alias@"); apx(rep, e, pairs[i][0] & 0x1FFFFFFFu); ap(rep, e, "="); apd(rep, e, same);
		ap(rep, e, "/"); apd(rep, e, nz);
	}
}

/* User-mode access test (no partition change): a 4 KB block in p2 gets a tiny MIPS loop that, run by a USER thread,
 * reads and writes back (same value) one word at each test address in turn, counting the ones done in base+0x80
 * (base+0x84 = 0x600D0000 when all passed). The kernel side polls for up to 600 ms, then terminates the thread.
 * done < n without a crash = that access stalled the thread; a bus error = the menu's crash handler (crash.log). */
#define R_T0 8
#define R_T1 9
#define R_T2 10
#define R_T3 11
#define R_T4 12
#define R_T5 13
#define R_T6 14
#define LUI(rt, i) (0x3C000000u | (rt) << 16 | ((i) & 0xFFFFu))
#define ORI(rt, rs, i) (0x34000000u | (rs) << 21 | (rt) << 16 | ((i) & 0xFFFFu))
#define ADDIU(rt, rs, i) (0x24000000u | (rs) << 21 | (rt) << 16 | ((i) & 0xFFFFu))
#define LW(rt, o, rs) (0x8C000000u | (rs) << 21 | (rt) << 16 | ((o) & 0xFFFFu))
#define SW(rt, o, rs) (0xAC000000u | (rs) << 21 | (rt) << 16 | ((o) & 0xFFFFu))
#define BEQ(rs, rt, o) (0x10000000u | (rs) << 21 | (rt) << 16 | ((u32)(o) & 0xFFFFu))
void xmem_user_probe(char *rep, int cap, const unsigned *addrs, int n) {
	char *e = rep + cap; rep[0] = 0;
	ap(rep, e, "uprobe");
	if (n > 32) n = 32;
	SceUID b = sceKernelAllocPartitionMemory(2, "xmuprobe", PSP_SMEM_Low, 4096, NULL);
	if (b < 0) { ap(rep, e, " alloc "); apx(rep, e, (u32)b); return; }
	volatile u32 *m = (volatile u32 *)sceKernelGetBlockHeadAddr(b);
	u32 base = (u32)m;
	const u32 code[] = {
		LUI(R_T0, base >> 16), ORI(R_T0, R_T0, base), LW(R_T1, 0x100, R_T0), ADDIU(R_T2, R_T0, 0x104), ADDIU(R_T3, 0, 0),
		/* 5 loop: */ BEQ(R_T3, R_T1, 8), 0,
		LW(R_T4, 0, R_T2), LW(R_T5, 0, R_T4), SW(R_T5, 0, R_T4), ADDIU(R_T3, R_T3, 1), ADDIU(R_T2, R_T2, 4),
		/* 12 */ BEQ(0, 0, -8), /* 13 delay slot */ SW(R_T3, 0x80, R_T0),
		/* 14 done: */ LUI(R_T6, 0x600D), SW(R_T6, 0x84, R_T0), /* 16 spin: */ BEQ(0, 0, -1), 0 };
	for (unsigned i = 0; i < sizeof code / sizeof code[0]; i++) m[i] = code[i];
	m[0x80 / 4] = 0; m[0x84 / 4] = 0; m[0x100 / 4] = (u32)n;
	for (int i = 0; i < n; i++) m[0x104 / 4 + i] = addrs[i];
	sceKernelDcacheWritebackInvalidateAll();
	sceKernelIcacheInvalidateAll();
	SceUID th = sceKernelCreateThread("xmuprobe", (SceKernelThreadEntry)base, 0x70, 0x1000, PSP_THREAD_ATTR_USER, NULL);
	if (th < 0) { ap(rep, e, " thread "); apx(rep, e, (u32)th); sceKernelFreePartitionMemory(b); return; }
	sceKernelStartThread(th, 0, NULL);
	int t = 0;
	while (m[0x84 / 4] != 0x600D0000u && t < 600) { sceKernelDelayThread(10000); t += 10; }
	u32 done = m[0x80 / 4], ok = m[0x84 / 4];
	sceKernelTerminateDeleteThread(th);
	sceKernelFreePartitionMemory(b);
	ap(rep, e, " base="); apx(rep, e, base);
	ap(rep, e, " done="); apd(rep, e, (int)done); ap(rep, e, "/"); apd(rep, e, n);
	ap(rep, e, ok == 0x600D0000u ? " all ok" : " stalled at "); if (ok != 0x600D0000u && done < (u32)n) apx(rep, e, addrs[done]);
	ap(rep, e, " ms="); apd(rep, e, t);
}

int xmem_grow(char *rep, int cap, unsigned max_kb) {
	char *e = rep + cap; rep[0] = 0;
	PspSysmemPartitionInfo u, x;
	u32 lo, hi;
	if (kernel_range(&lo, &hi) < 0 || query(2, &u) < 0 || query(9, &x) < 0) { ap(rep, e, "query failed"); return -1; }
	u32 u0 = PHYS(u.startaddr), u1 = u0 + u.memsize, x0 = PHYS(x.startaddr), x1 = x0 + x.memsize;
	ap(rep, e, "p2="); apx(rep, e, u.startaddr); ap(rep, e, "+"); apd(rep, e, (int)(u.memsize >> 10));
	ap(rep, e, "k p9="); apx(rep, e, x.startaddr); ap(rep, e, "+"); apd(rep, e, (int)(x.memsize >> 10)); ap(rep, e, "k");
	if (!x.memsize) { ap(rep, e, " -> p9 empty: nothing to add"); return 0; }
	if (x0 != u1) { ap(rep, e, " -> p9 not right after p2"); return -2; }
	/* top: p9's end, then on over RAM no other partition covers, up to the next partition / the RAM end */
	u32 top = RAM_END;
	for (int p = 1; p <= 12; p++) {
		PspSysmemPartitionInfo o;
		if (p == 2 || p == 9 || query(p, &o) < 0 || !o.memsize) continue;
		u32 o0 = PHYS(o.startaddr), o1 = o0 + o.memsize;
		if (o0 == u0 && o.memsize == u.memsize) continue;   /* an alias of p2 (p6 = the same partition) */
		if (o0 < x1 && o1 > u0) { ap(rep, e, " -> p"); apd(rep, e, p); ap(rep, e, " overlaps p2/p9"); return -3; }
		if (o0 >= x1 && o0 < top) top = o0;
	}
	/* p2's new end: below the top by XMEM_P9_KEEP (p9 stays a usable partition: the system allocates a few small
	 * blocks from it in every game boot), at most max_kb, 1 MB aligned */
	u32 end = top - XMEM_P9_KEEP;
	if (max_kb && end > u0 + (max_kb << 10)) end = u0 + (max_kb << 10);
	end &= ~0xFFFFFu;
	if (end <= u1) { ap(rep, e, " -> no room above p2"); return 0; }
	u32 p9end = x1 > end + XMEM_P9_KEEP ? x1 : end + XMEM_P9_KEEP;   /* p9 = [end, p9end): what is left of it, >= the keep */
	u32 add = end - u1;
	ap(rep, e, " end="); apx(rep, e, end); ap(rep, e, " p9end="); apx(rep, e, p9end);
	int n2, n9;
	Part *p2 = find_part(&u, lo, hi, &n2), *p9 = find_part(&x, lo, hi, &n9);
	ap(rep, e, " cb2="); apx(rep, e, (u32)p2); ap(rep, e, "/"); apd(rep, e, n2);
	ap(rep, e, " cb9="); apx(rep, e, (u32)p9); ap(rep, e, "/"); apd(rep, e, n9);
	if (!p2 || !p9 || p2 == p9) { ap(rep, e, " -> control blocks not found uniquely"); return -4; }
	unsigned st = pspSdkDisableInterrupts();
	int why = 0;
	CtlBlk *c9 = p9->firstCtlBlk, *c2 = p2->lastCtlBlk;
	Seg *s9 = 0, *s2 = 0;
	if (p2->addr != u.startaddr || p2->size != u.memsize || p9->addr != x.startaddr || p9->size != x.memsize) why = -5;
	else if (p9->ctlBlkCount != 1 || c9 != p9->lastCtlBlk || !in_range((u32)c9, lo, hi) || c9->segCount != 1 ||
	         c9->firstSeg != c9->lastSeg || c9->firstSeg >= 30) why = -6;
	else {
		s9 = &c9->segs[c9->firstSeg];
		if (s9->used || s9->offset || s9->size != x.memsize >> 8) why = -6;
		else if (!in_range((u32)c2, lo, hi) || c2->lastSeg >= 30) why = -7;
		else {
			s2 = &c2->segs[c2->lastSeg];
			if (s2->used || (u32)s2->offset + (u32)s2->size != u.memsize >> 8) why = -8;
			else if ((u32)s2->size + (add >> 8) >= (1u << 23) || ((p9end - end) >> 8) >= (1u << 23)) why = -9;
		}
	}
	if (!why) {
		s2->size += add >> 8;
		p2->size += add;
		s9->size = (p9end - end) >> 8;
		p9->size = p9end - end;
		p9->addr = (x.startaddr & ~0x1FFFFFFFu) | end;
	}
	pspSdkEnableInterrupts(st);
	if (why) {
		static const char *const msg[] = { "partition changed meanwhile", "p9 has allocations", "p2 last control block bad",
		                                   "p2 does not end in a free segment", "size overflow" };
		ap(rep, e, " -> "); ap(rep, e, msg[-why - 5]);
		return why;
	}
	sceKernelDcacheWritebackAll();
	query(2, &u);
	query(9, &x);
	ap(rep, e, " -> p2 now "); apd(rep, e, (int)(u.memsize >> 10)); ap(rep, e, "k maxfree ");
	apd(rep, e, (int)(sceKernelPartitionMaxFreeMemSize(2) >> 10)); ap(rep, e, "k p9 now ");
	apx(rep, e, x.startaddr); ap(rep, e, "+"); apd(rep, e, (int)(x.memsize >> 10)); ap(rep, e, "k");
	return (int)(add >> 10);
}
