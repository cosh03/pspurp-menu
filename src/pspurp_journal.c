/* PSPURP change journal (see pspurp_journal.h for the format). MIT.
 * Canonical copy: pspurp-launcher/src/pspurp_journal.{c,h}. Copy: pspurp-menu/src. Keep them identical. */
#include "pspurp_journal.h"
#include <pspkernel.h>
#include <pspiofilemgr.h>
#include <psprtc.h>

static char root[8] = "ms0:";
static char jpath[48], jtmp[48], jack[48], jdir[40];
static unsigned c_head, c_base, c_id;
static int c_size = -1;   /* -1: not scanned */

static int pj_len(const char *s) { int n = 0; while (s[n]) n++; return n; }
static char *pj_cat(char *d, const char *s) { d += pj_len(d); while (*s) *d++ = *s++; *d = 0; return d; }
static void pj_paths(void) {
	if (jpath[0]) return;
	jdir[0] = 0; pj_cat(jdir, root); pj_cat(jdir, "/PSP/PSPURP");
	jpath[0] = 0; pj_cat(jpath, jdir); pj_cat(jpath, "/journal.txt");
	jtmp[0] = 0; pj_cat(jtmp, jdir); pj_cat(jtmp, "/journal.tmp");
	jack[0] = 0; pj_cat(jack, jdir); pj_cat(jack, "/journal.ack");
}
void pj_set_root(const char *r) {
	int i = 0;
	for (; r[i] && i < 7; i++) root[i] = r[i];
	root[i] = 0;
	jpath[0] = 0;
	c_size = -1;
}

/* 64-bit by 32-bit division without libgcc (the kernel plugin has none) */
unsigned long long pj_div(unsigned long long n, unsigned d) {
	/* constant shifts only (variable 64-bit shifts call libgcc) */
	unsigned long long q = 0, r = 0;
	for (int i = 0; i < 64; i++) {
		r = (r << 1) | (n >> 63);
		n <<= 1;
		q <<= 1;
		if (r >= d) { r -= d; q |= 1; }
	}
	return q;
}
unsigned pj_unix_now(void) {
	u64 t = 0;
	if (sceRtcGetCurrentTick(&t) < 0 || t < 62135596800000000ULL) return 0;
	return (unsigned)pj_div(t - 62135596800000000ULL, 1000000);
}

static char *pj_u(char *d, unsigned v) {
	char t[12]; int n = 0;
	d += pj_len(d);
	do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v);
	while (n) *d++ = t[--n];
	*d = 0;
	return d;
}
static unsigned pj_fnv(const char *s, int n) {
	unsigned h = 2166136261u;
	for (int i = 0; i < n; i++) { h ^= (unsigned char)s[i]; h *= 16777619u; }
	return h;
}
static const char HX[] = "0123456789abcdef";
char *pj_kv(char *buf, int len, const char *key, const char *value) {
	int n = pj_len(buf);
	if (n + pj_len(key) + 3 >= len) return buf;
	buf[n++] = ' ';
	for (const char *k = key; *k; k++) buf[n++] = *k;
	buf[n++] = '=';
	for (const unsigned char *v = (const unsigned char *)(value ? value : ""); *v && n < len - 4; v++) {
		if (*v <= 0x20 || *v == '%' || *v == '*' || *v == '=' || *v == 0x7F) { buf[n++] = '%'; buf[n++] = HX[*v >> 4]; buf[n++] = HX[*v & 15]; }
		else buf[n++] = (char)*v;
	}
	buf[n] = 0;
	return buf;
}
char *pj_kvu(char *buf, int len, const char *key, unsigned value) {
	char t[12] = "";
	pj_u(t, value);
	return pj_kv(buf, len, key, t);
}

static unsigned pj_num(const char *s, int n, int *ok) {
	unsigned v = 0; int i = 0;
	for (; i < n && s[i] >= '0' && s[i] <= '9'; i++) v = v * 10 + (unsigned)(s[i] - '0');
	*ok = i > 0;
	return v;
}
static int pj_hexv(const char *s, unsigned *out) {
	unsigned v = 0;
	for (int i = 0; i < 8; i++) {
		char c = s[i];
		int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
		if (d < 0) return 0;
		v = v << 4 | (unsigned)d;
	}
	*out = v;
	return 1;
}
/* a complete line (no '\n'): its seq when the checksum is right, else 0 */
static unsigned pj_line_seq(const char *l, int n) {
	if (n < 12 || l[0] < '0' || l[0] > '9') return 0;
	if (l[n - 10] != ' ' || l[n - 9] != '*') return 0;
	unsigned want;
	int ok;
	if (!pj_hexv(l + n - 8, &want) || pj_fnv(l, n - 10) != want) return 0;
	unsigned s = pj_num(l, n, &ok);
	return ok ? s : 0;
}
/* header: "#PSPURP-JOURNAL 1 id=.. base=.." */
static int pj_header(const char *l, int n, unsigned *id, unsigned *base) {
	static const char H[] = "#PSPURP-JOURNAL ";
	for (int i = 0; i < 16; i++) if (i >= n || l[i] != H[i]) return 0;
	for (int i = 16; i < n; i++) {
		int ok;
		if (l[i - 1] == ' ' && i + 3 < n && l[i] == 'i' && l[i + 1] == 'd' && l[i + 2] == '=') *id = pj_num(l + i + 3, n - i - 3, &ok);
		if (l[i - 1] == ' ' && i + 5 < n && l[i] == 'b' && l[i + 1] == 'a' && l[i + 2] == 's' && l[i + 3] == 'e' && l[i + 4] == '=')
			*base = pj_num(l + i + 5, n - i - 5, &ok);
	}
	return 1;
}

/* a leftover journal.tmp with no journal.txt = an ack rewrite that got past the remove: finish it */
static void pj_recover(void) {
	SceIoStat st;
	if (sceIoGetstat(jpath, &st) < 0 && sceIoGetstat(jtmp, &st) >= 0) sceIoRename(jtmp, jpath);
	else if (sceIoGetstat(jtmp, &st) >= 0) sceIoRemove(jtmp);
}

/* reads the whole file in pieces: header, newest valid seq, size */
static void pj_scan(void) {
	pj_paths();
	pj_recover();
	c_head = c_base = c_id = 0;
	c_size = 0;
	SceUID fd = sceIoOpen(jpath, PSP_O_RDONLY, 0);
	if (fd < 0) return;
	static char b[1024], line[PJ_LINE_MAX + 16];
	int ln = 0, first = 1, over = 0, n;
	while ((n = sceIoRead(fd, b, sizeof b)) > 0) {
		c_size += n;
		for (int i = 0; i < n; i++) {
			char c = b[i];
			if (c != '\n') { if (ln < PJ_LINE_MAX) line[ln++] = c; else over = 1; continue; }
			if (!over) {
				if (first) pj_header(line, ln, &c_id, &c_base);
				unsigned s = pj_line_seq(line, ln);
				if (s > c_head) c_head = s;
			}
			first = 0; ln = 0; over = 0;
		}
	}
	sceIoClose(fd);
	if (c_head < c_base) c_head = c_base;
}
static void pj_fresh(void) {
	SceIoStat st;
	pj_paths();
	if (c_size < 0 || sceIoGetstat(jpath, &st) < 0 || (int)st.st_size != c_size) pj_scan();
}
unsigned pj_head(void) { pj_fresh(); return c_head; }
unsigned pj_base(void) { pj_fresh(); return c_base; }
unsigned pj_id(void) { pj_fresh(); return c_id; }
int pj_size(void) { return c_size; }

static int pj_write_all(SceUID fd, const char *p, int n) {
	while (n > 0) {
		int w = sceIoWrite(fd, p, n);
		if (w <= 0) return -1;
		p += w; n -= w;
	}
	return 0;
}
static int pj_header_text(char *h, unsigned id, unsigned base, unsigned lost) {
	h[0] = 0;
	pj_cat(h, "#PSPURP-JOURNAL 1 id=");
	pj_u(h, id);
	pj_cat(h, " base=");
	pj_u(h, base);
	if (lost) { pj_cat(h, " lost="); pj_u(h, lost); }
	pj_cat(h, "\n");
	return pj_len(h);
}

int pj_append(const char *type, const char *fields) {
	pj_fresh();
	sceIoMkdir(jdir, 0777);
	char l[PJ_LINE_MAX + 24];
	unsigned seq = c_head + 1;
	l[0] = 0;
	pj_u(l, seq);
	pj_cat(l, " ");
	pj_u(l, pj_unix_now());
	pj_cat(l, " ");
	pj_cat(l, type);
	int n = pj_len(l), fl = pj_len(fields);
	if (n + fl > PJ_LINE_MAX - 12) fl = PJ_LINE_MAX - 12 - n;
	for (int i = 0; i < fl; i++) l[n++] = fields[i];
	unsigned h = pj_fnv(l, n);
	l[n++] = ' '; l[n++] = '*';
	for (int i = 7; i >= 0; i--) l[n++] = HX[(h >> (i * 4)) & 15];
	l[n++] = '\n';
	l[n] = 0;
	SceUID fd = sceIoOpen(jpath, PSP_O_RDWR | PSP_O_CREAT, 0777);
	if (fd < 0) return fd;
	int size = (int)sceIoLseek(fd, 0, PSP_SEEK_END), r = 0;
	if (size <= 0) {   /* new journal */
		char hd[96];
		c_id = pj_unix_now();
		c_base = 0;
		r = pj_write_all(fd, hd, pj_header_text(hd, c_id, 0, 0));
		size = 0;
	} else {
		char last = '\n';
		sceIoLseek(fd, size - 1, PSP_SEEK_SET);
		if (sceIoRead(fd, &last, 1) != 1) last = 0;
		sceIoLseek(fd, 0, PSP_SEEK_END);
		if (last != '\n') r = pj_write_all(fd, "\n", 1);   /* a torn last line stays alone on its line */
	}
	if (r >= 0) r = pj_write_all(fd, l, n);
	sceIoClose(fd);
	char dev[8];
	dev[0] = 0; pj_cat(dev, root);
	sceIoSync(dev, 0);
	if (r < 0) { c_size = -1; return -1; }
	SceIoStat st;
	c_size = sceIoGetstat(jpath, &st) >= 0 ? (int)st.st_size : -1;
	c_head = seq;
	return (int)seq;
}

/* rewrite: header (same id, base, lost) + the valid entries with seq > drop */
static int pj_rewrite(unsigned drop, unsigned lost, char *work, int worklen) {
	pj_fresh();
	SceUID fd = sceIoOpen(jpath, PSP_O_RDONLY, 0);
	if (fd < 0) return fd;
	int n = 0, r;
	while (n < worklen && (r = sceIoRead(fd, work + n, worklen - n)) > 0) n += r;
	sceIoClose(fd);
	if (n >= worklen) return -2;   /* the buffer must hold the whole file */
	unsigned base = drop > c_base ? drop : c_base;
	if (base > c_head) base = c_head;
	/* entries kept, compacted in place after a gap for the header */
	int out = 0, kept = 0, ls = 0;
	for (int i = 0; i < n; i++) {
		if (work[i] != '\n') continue;
		unsigned s = pj_line_seq(work + ls, i - ls);
		if (s && s > drop) {
			for (int k = ls; k <= i; k++) work[out++] = work[k];
			kept++;
		}
		ls = i + 1;
	}
	char hd[96];
	int hl = pj_header_text(hd, c_id ? c_id : pj_unix_now(), base, lost);
	sceIoRemove(jtmp);
	fd = sceIoOpen(jtmp, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
	if (fd < 0) return fd;
	r = pj_write_all(fd, hd, hl);
	if (r >= 0) r = pj_write_all(fd, work, out);
	if (sceIoClose(fd) < 0) r = -1;
	char dev[8];
	dev[0] = 0; pj_cat(dev, root);
	sceIoSync(dev, 0);
	if (r < 0) { sceIoRemove(jtmp); return -3; }
	sceIoRemove(jpath);
	sceIoRename(jtmp, jpath);
	sceIoSync(dev, 0);
	c_size = -1;
	return kept;
}

int pj_ack(unsigned seq, char *work, int worklen) {
	pj_fresh();
	if (!c_size || seq <= c_base) return 0;
	return pj_rewrite(seq, 0, work, worklen);
}

unsigned pj_ack_file(char *work, int worklen) {
	pj_paths();
	SceUID fd = sceIoOpen(jack, PSP_O_RDONLY, 0);
	if (fd < 0) return 0;
	char t[32];
	int n = sceIoRead(fd, t, sizeof t - 1), ok = 0;
	sceIoClose(fd);
	unsigned seq = n > 0 ? pj_num(t, n, &ok) : 0;
	if (ok && seq) {
		if (seq > pj_head()) seq = c_head;   /* an ack beyond what we have (an older journal id): all of it */
		if (pj_ack(seq, work, worklen) < 0) return 0;   /* kept for the next try */
	}
	sceIoRemove(jack);
	return ok ? seq : 0;
}

/* over maxbytes: the oldest entries go (lost= in the header tells the PC to rescan) */
int pj_trim(int maxbytes, char *work, int worklen) {
	pj_fresh();
	if (c_size <= maxbytes) return 0;
	SceUID fd = sceIoOpen(jpath, PSP_O_RDONLY, 0);
	if (fd < 0) return fd;
	/* drop entries until about half the limit is left: find the seq at that offset */
	int skip = c_size - maxbytes / 2, pos = 0, n;
	unsigned drop = 0;
	static char b[1024];
	static char line[PJ_LINE_MAX + 16];
	int ln = 0;
	while (pos < skip && (n = sceIoRead(fd, b, sizeof b)) > 0) {
		for (int i = 0; i < n && pos + i < skip; i++) {
			if (b[i] != '\n') { if (ln < PJ_LINE_MAX) line[ln++] = b[i]; continue; }
			unsigned s = pj_line_seq(line, ln);
			if (s > drop) drop = s;
			ln = 0;
		}
		pos += n;
	}
	sceIoClose(fd);
	return pj_rewrite(drop, drop, work, worklen);
}

int pj_put_file(const char *dst, const char *text, int len) {
	char tmp[96];
	tmp[0] = 0;
	pj_cat(tmp, dst);
	pj_cat(tmp, ".tmp");
	SceUID fd = sceIoOpen(tmp, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0666);
	if (fd < 0) return fd;
	int r = pj_write_all(fd, text, len);
	sceIoClose(fd);
	if (r < 0) return r;
	sceIoRemove(dst);
	return sceIoRename(tmp, dst) < 0 ? -1 : 0;
}

int pj_copy_to(const char *dst, char *work, int worklen) {
	pj_paths();
	char tmp[96];
	tmp[0] = 0;
	pj_cat(tmp, dst);
	pj_cat(tmp, ".tmp");
	SceUID in = sceIoOpen(jpath, PSP_O_RDONLY, 0);
	if (in < 0) return pj_put_file(dst, "", 0);
	SceUID out = sceIoOpen(tmp, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0666);
	if (out < 0) { sceIoClose(in); return out; }
	int n, r = 0;
	while (r >= 0 && (n = sceIoRead(in, work, worklen)) > 0) r = pj_write_all(out, work, n);   /* any buffer size */
	sceIoClose(in);
	sceIoClose(out);
	if (r < 0) return r;
	sceIoRemove(dst);
	return sceIoRename(tmp, dst) < 0 ? -1 : 0;
}

/* the copy for the PC without holding the caller's lock across host0: (a stalled host0: write must never block
 * a thread that appends): lock() / unlock() only around each Memory Stick read. The journal is append-only
 * between acks, so a copy taken in pieces is a consistent prefix. */
int pj_copy_locked(const char *dst, char *buf, int buflen, void (*lock)(void), void (*unlock)(void)) {
	pj_paths();
	char tmp[96];
	tmp[0] = 0;
	pj_cat(tmp, dst);
	pj_cat(tmp, ".tmp");
	SceUID out = sceIoOpen(tmp, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0666);
	if (out < 0) return out;
	int off = 0, r = 0;
	for (;;) {
		if (lock) lock();
		SceUID in = sceIoOpen(jpath, PSP_O_RDONLY, 0);
		int n = 0;
		if (in >= 0) {
			sceIoLseek(in, off, PSP_SEEK_SET);
			n = sceIoRead(in, buf, buflen);
			sceIoClose(in);
		}
		if (unlock) unlock();
		if (n <= 0) break;
		if ((r = pj_write_all(out, buf, n)) < 0) break;
		off += n;
	}
	sceIoClose(out);
	if (r < 0) return r;
	sceIoRemove(dst);
	return sceIoRename(tmp, dst) < 0 ? -1 : 0;
}
