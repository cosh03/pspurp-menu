/* host test: src/xmemcfg.h (MEMSIZE from PARAM.SFO / EBOOT.PBP, state.txt last=, index.json eboot lookup) */
#include <stdio.h>
#include <string.h>
#include "../src/xmemcfg.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static void w32(unsigned char *p, unsigned v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
static void w16(unsigned char *p, unsigned v) { p[0] = v; p[1] = v >> 8; }
/* an SFO with keys (sorted as the PSP writes them) BOOTABLE, CATEGORY("MG"), [MEMSIZE=mem], TITLE */
static int mk_sfo(unsigned char *b, int with_mem, int mem, int fmt) {
	const char *keys[4] = { "BOOTABLE", "CATEGORY", "MEMSIZE", "TITLE" };
	int nk = with_mem ? 4 : 3, kt = 20 + 16 * nk, ko = 0, dof = 0;
	memset(b, 0, 512);
	b[1] = 'P'; b[2] = 'S'; b[3] = 'F'; w32(b + 4, 0x101);
	int klen = 0;
	for (int i = 0; i < 4; i++) if (with_mem || i != 2) klen += strlen(keys[i]) + 1;
	int dt = (kt + klen + 3) & ~3;
	w32(b + 8, kt); w32(b + 12, dt); w32(b + 16, nk);
	int e = 0;
	for (int i = 0; i < 4; i++) {
		if (!with_mem && i == 2) continue;
		unsigned char *en = b + 20 + 16 * e++;
		w16(en, ko); strcpy((char *)b + kt + ko, keys[i]); ko += strlen(keys[i]) + 1;
		int isint = i == 0 || i == 2;
		w16(en + 2, i == 2 ? fmt : isint ? 0x0404 : 0x0204);
		w32(en + 4, 4); w32(en + 8, 4); w32(en + 12, dof);
		if (i == 2) w32(b + dt + dof, mem);
		else if (i == 0) w32(b + dt + dof, 1);
		else memcpy(b + dt + dof, i == 1 ? "MG\0" : "T\0\0", 4);
		dof += 4;
	}
	return dt + dof;
}

static void test_sfo(void) {
	unsigned char b[1024], p[1100];
	int n = mk_sfo(b, 1, 1, 0x0404);
	CHECK(xmc_sfo_memsize(b, n) == 1);
	n = mk_sfo(b, 1, 2, 0x0404);
	CHECK(xmc_sfo_memsize(b, n) == 2);
	CHECK(xmc_sfo_memsize(b, 30) == -1);          /* cut off */
	n = mk_sfo(b, 0, 0, 0x0404);
	CHECK(xmc_sfo_memsize(b, n) == -1);           /* no MEMSIZE */
	n = mk_sfo(b, 1, 1, 0x0204);
	CHECK(xmc_sfo_memsize(b, n) == -1);           /* MEMSIZE as a string: not ours to guess */
	/* in a PBP: header 40 bytes, SFO at 40 */
	n = mk_sfo(b, 1, 1, 0x0404);
	memset(p, 0, sizeof p);
	p[1] = 'P'; p[2] = 'B'; p[3] = 'P'; w32(p + 4, 0x10000); w32(p + 8, 40); w32(p + 12, 40 + n);
	memcpy(p + 40, b, n);
	CHECK(xmc_sfo_memsize(p, 40 + n) == 1);
	CHECK(xmc_sfo_memsize(p, 50) == -1);
	w32(p + 8, 5000);
	CHECK(xmc_sfo_memsize(p, 40 + n) == -1);      /* offset past what was read */
	CHECK(xmc_sfo_memsize((const unsigned char *)"hello world, not a file at all.........", 40) == -1);
}

int main(void) {
	test_sfo();
	if (fails) { printf("host_xmem: %d failed\n", fails); return 1; }
	printf("host_xmem: all passed\n");
	return 0;
}
