/* Which extra RAM a homebrew boot asks for: PARAM.SFO MEMSIZE of its EBOOT.PBP. Pure, host-tested (tests/host_xmem.c). MIT. */
#ifndef XMEMCFG_H
#define XMEMCFG_H

/* MEMSIZE (int32) from a PARAM.SFO, or from an EBOOT.PBP's start (its PARAM.SFO is at the offset in word 2).
 * buf = the first bytes of the file. -1 = no MEMSIZE / not an SFO / cut off. */
static int xmc_rd32(const unsigned char *p) { return (int)(p[0] | p[1] << 8 | p[2] << 16 | (unsigned)p[3] << 24); }
static int xmc_rd16(const unsigned char *p) { return p[0] | p[1] << 8; }
static int xmc_sfo_memsize(const unsigned char *b, int len) {
	if (len >= 40 && b[0] == 0 && b[1] == 'P' && b[2] == 'B' && b[3] == 'P') {
		int off = xmc_rd32(b + 8);
		if (off < 40 || off >= len) return -1;
		b += off;
		len -= off;
	}
	if (len < 20 || b[0] != 0 || b[1] != 'P' || b[2] != 'S' || b[3] != 'F') return -1;
	int kt = xmc_rd32(b + 8), dt = xmc_rd32(b + 12), n = xmc_rd32(b + 16);
	if (kt < 20 || dt < 20 || kt >= len || dt >= len || n < 0 || n > 256 || 20 + 16 * n > len) return -1;
	for (int i = 0; i < n; i++) {
		const unsigned char *e = b + 20 + 16 * i;
		int ko = kt + xmc_rd16(e), fmt = xmc_rd16(e + 2), dl = xmc_rd32(e + 4), dof = dt + xmc_rd32(e + 12);
		const char *k = "MEMSIZE";
		int j = 0;
		while (ko + j < len && k[j] && b[ko + j] == (unsigned char)k[j]) j++;
		if (k[j] || ko + j >= len || b[ko + j]) continue;
		if (fmt != 0x0404 || dl != 4 || dof < 0 || dof + 4 > len) return -1;
		return xmc_rd32(b + dof);
	}
	return -1;
}
#endif
