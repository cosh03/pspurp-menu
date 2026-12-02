/* PSPURP menu: drawing into the RGB565 overlay. Pure C, no PSP calls, no libc. */
#include "ui.h"
#include "font8x8.h"
#include "icons.h"
#include "theme.h"
#include "pspurp_controls.h"

#define RGB(r, g, b) ((uint16_t)((((r) >> 3) & 31) | ((((g) >> 2) & 63) << 5) | ((((b) >> 3) & 31) << 11)))

#define PX 88
#define PY 28
#define PW 304
#define PH 216
#define ROW_Y (PY + 60)
#define ROW_H 19

/* palette: theme.h, generated from ../pspurp-theme/theme.json (shared with the launcher and the PC app) */
static const uint16_t C_BG = TH_BG_565;
static const uint16_t C_EDGE = TH_EDGE_565;
static const uint16_t C_TEXT = TH_TEXT_565;
static const uint16_t C_DIM = TH_DIM_565;
static const uint16_t C_SEL = TH_SEL_565;
static const uint16_t C_ACCENT = TH_ACCENT_565;
static const uint16_t C_SHADOW = TH_SHADOW_565;
static const uint16_t C_BAR_BG = TH_BAR_BG_565;
static const uint16_t C_WARN = TH_WARN_565;

/* target surface: full overlay (stride 512, origin 0,0) or the panel scratch buffer (origin = panel corner) */
static int g_stride = OV_STRIDE, g_ox, g_oy, g_w = SCR_W, g_h = SCR_H;
/* vertical clip in screen coordinates (the Controls page's scrolling area) */
static int g_cy0 = 0, g_cy1 = SCR_H;

static void fill(uint16_t *d, int x, int y, int w, int h, uint16_t c) {
	if (y < g_cy0) { h -= g_cy0 - y; y = g_cy0; }
	if (y + h > g_cy1) h = g_cy1 - y;
	if (w <= 0 || h <= 0) return;
	x -= g_ox;
	y -= g_oy;
	if (x < 0) { w += x; x = 0; }
	if (y < 0) { h += y; y = 0; }
	if (x + w > g_w) w = g_w - x;
	if (y + h > g_h) h = g_h - y;
	for (int j = 0; j < h; j++) {
		uint16_t *p = d + (y + j) * g_stride + x;
		for (int i = 0; i < w; i++) p[i] = c;
	}
}

static void glyph(uint16_t *d, int x, int y, char ch, int scale, uint16_t c) {
	if (ch == UI_DOT) {   /* middle dot (the font is ASCII only) */
		fill(d, x + 2 * scale, y + 3 * scale, 2 * scale, 2 * scale, c);
		return;
	}
	if (ch < 32 || ch > 126) ch = '?';
	const unsigned char *g = font8x8[ch - 32];
	for (int r = 0; r < 8; r++)
		for (int b = 0; b < 8; b++)
			if (g[r] & (0x80 >> b)) fill(d, x + b * scale, y + r * scale, scale, scale, c);
}

static int text_w(const char *s, int scale) {
	int n = 0;
	while (s[n]) n++;
	return n * 7 * scale;   /* the msx glyphs are 5-6 px wide: 7 px advance reads tighter than 8 */
}

static void text(uint16_t *d, int x, int y, const char *s, int scale, uint16_t c) {
	for (int i = 0; s[i]; i++) {
		glyph(d, x + i * 7 * scale + 1, y + 1, s[i], scale, C_SHADOW);
		glyph(d, x + i * 7 * scale, y, s[i], scale, c);
	}
}

static char *cat(char *p, const char *s) {
	while (*s) *p++ = *s++;
	*p = 0;
	return p;
}

int fmt_int(char *buf, int v) {
	char t[12];
	int n = 0, o = 0;
	unsigned u = v < 0 ? (unsigned)-v : (unsigned)v;
	if (v < 0) buf[o++] = '-';
	do { t[n++] = (char)('0' + u % 10); u /= 10; } while (u && n < 11);
	while (n) buf[o++] = t[--n];
	buf[o] = 0;
	return o;
}

static char *cat_int(char *p, int v) { return p + fmt_int(p, v); }

int ui_items(const MenuView *v, int out[ITEM_COUNT]) {
	int n = 0;
	for (int i = 0; i < ITEM_COUNT; i++) {
		if (i == ITEM_SCREEN && !v->has_screen) continue;
		if (i == ITEM_MOUSE && !v->has_mouse) continue;
		if (i == ITEM_CONTROLS && !v->has_controls) continue;
		out[n++] = i;
	}
	return n;
}

int ui_step(const MenuView *v, int dir) {
	int it[ITEM_COUNT], n = ui_items(v, it), k = 0;
	for (int i = 0; i < n; i++) if (it[i] == v->sel) k = i;
	k = (k + dir + n) % n;
	return it[k];
}

void ui_copy_frame(uint16_t *dst, const void *src, int stride, int fmt) {
	for (int y = 0; y < SCR_H; y++) {
		uint16_t *o = dst + y * OV_STRIDE;
		if (!src) {
			for (int x = 0; x < SCR_W; x++) o[x] = RGB(8, 8, 14);
			continue;
		}
		for (int x = 0; x < SCR_W; x++) {
			unsigned r, g, b;
			if (fmt == FMT_8888) {
				uint32_t p = ((const uint32_t *)src)[y * stride + x];
				r = p & 255; g = (p >> 8) & 255; b = (p >> 16) & 255;
			} else {
				uint16_t p = ((const uint16_t *)src)[y * stride + x];
				if (fmt == FMT_565) { r = (p & 31) << 3; g = ((p >> 5) & 63) << 2; b = ((p >> 11) & 31) << 3; }
				else if (fmt == FMT_5551) { r = (p & 31) << 3; g = ((p >> 5) & 31) << 3; b = ((p >> 10) & 31) << 3; }
				else { r = (p & 15) << 4; g = ((p >> 4) & 15) << 4; b = ((p >> 8) & 15) << 4; }
			}
			/* darken to ~40 % so the panel reads, keep the game recognisable */
			o[x] = RGB(r * 2 / 5, g * 2 / 5, b * 2 / 5);
		}
	}
}

static const char *label(const MenuView *v, int item) {
	switch (item) {
	case ITEM_RESUME: return "Resume";
	case ITEM_VOLUME: return v->muted ? "Volume (muted)" : "Volume";
	case ITEM_BRIGHT: return "Brightness";
	case ITEM_SCREEN: {
		static char b[40];
		char *p = b;
		*p = 0;
		p = cat(p, "Screen mode");
		if (v->screen_name[0]) {
			p = cat(p, ": ");
			cat(p, v->screen_name);
		}
		return b;
	}
	case ITEM_MOUSE: return v->mouse_on ? "Mouse cursor: On" : "Mouse cursor: Off";
	case ITEM_CONTROLS: return "Controls";
	case ITEM_BACK: return v->has_back ? "Back to PSPURP" : "Quit to XMB";
	case ITEM_SLEEP: return "Sleep";
	default: return "System menu";
	}
}

static void draw_controls(uint16_t *d, const MenuView *v);

static void draw(uint16_t *d, const MenuView *v) {
	char buf[64], *p;
	if (v->page == PAGE_CONTROLS) { draw_controls(d, v); return; }
	fill(d, PX - 2, PY - 2, PW + 4, PH + 4, C_EDGE);
	fill(d, PX, PY, PW, PH, C_BG);
	fill(d, PX, PY, PW, 3, C_EDGE);

	text(d, PX + 12, PY + 12, "PSPURP", 2, C_ACCENT);
	if (v->hour >= 0) {
		p = buf;
		if (v->hour < 10) *p++ = '0';
		p = cat_int(p, v->hour);
		*p++ = ':';
		if (v->minute < 10) *p++ = '0';
		cat_int(p, v->minute);
		text(d, PX + PW - 12 - text_w(buf, 2), PY + 12, buf, 2, C_TEXT);
	}

	/* second line: battery under the clock (right), game under the title (left, truncated to fit) */
	p = buf;
	if (v->battery >= 0) {
		p = cat_int(p, v->battery);
		p = cat(p, "%");
		if (v->charging) p = cat(p, " charging");
		else if (v->ac) p = cat(p, " on AC");
		else if (v->batt_min > 0) {
			p = cat(p, " ");
			p = cat_int(p, v->batt_min / 60);
			p = cat(p, ":");
			if (v->batt_min % 60 < 10) p = cat(p, "0");
			p = cat_int(p, v->batt_min % 60);
			p = cat(p, " left");
		}
	} else {
		p = cat(p, v->ac ? "On AC power" : "");
	}
	int bw_ = text_w(buf, 1);
	text(d, PX + PW - 12 - bw_, PY + 36, buf, 1, v->battery >= 0 && v->battery <= 15 && !v->ac ? C_WARN : C_DIM);
	if (v->game[0]) {
		char g[48];
		int max = (PW - 24 - bw_ - 12) / 7, n = 0;
		while (v->game[n] && n < 47) n++;
		if (max > 47) max = 47;
		if (max < 4) max = 4;
		if (n > max) {
			/* keep the " . ENGINE" suffix, shorten the title with "..." */
			int dot = -1;
			for (int i = 0; i < n; i++) if (v->game[i] == UI_DOT) dot = i;
			int suf = dot > 0 ? n - (dot - 1) : 0;    /* " " + dot + " ENGINE" */
			if (suf > max - 4) suf = 0;
			int k = max - 3 - suf;
			while (k > 0 && v->game[k - 1] == ' ') k--;
			int o = 0;
			for (int i = 0; i < k; i++) g[o++] = v->game[i];
			g[o++] = '.'; g[o++] = '.'; g[o++] = '.';
			for (int i = n - suf; i < n; i++) g[o++] = v->game[i];
			g[o] = 0;
		} else {
			for (int i = 0; i <= n; i++) g[i] = v->game[i];
		}
		text(d, PX + 12, PY + 36, g, 1, C_TEXT);
	}
	fill(d, PX + 10, PY + 50, PW - 20, 1, C_BAR_BG);

	int it[ITEM_COUNT], n = ui_items(v, it);
	int rh = n >= 8 ? 16 : ROW_H;   /* 8 rows (AGS / LÖVE + Controls) still clear the footer */
	for (int i = 0; i < n; i++) {
		int y = ROW_Y + i * rh, item = it[i], sel = item == v->sel;
		if (sel) {
			fill(d, PX + 8, y - (rh - 8) / 2, PW - 16, rh - 1, C_SEL);
			fill(d, PX + 8, y - (rh - 8) / 2, 3, rh - 1, C_ACCENT);
		}
		/* icon (accent when selected), then the label */
		for (int r = 0; r < 8; r++)
			for (int c = 0; c < 8; c++)
				if (menu_icons[item][r] & (0x80 >> c))
					fill(d, PX + 18 + c, y + r, 1, 1, sel ? C_ACCENT : C_DIM);
		text(d, PX + 32, y, label(v, item), 1, sel ? C_TEXT : C_DIM);
		int val = -1, lo = 0, hi = 0;
		if (item == ITEM_BRIGHT) { val = v->bright; lo = v->bright_min; hi = v->bright_max; }
		if (item == ITEM_VOLUME) { val = v->volume; lo = 0; hi = v->volume_max; }
		if ((item == ITEM_BRIGHT || item == ITEM_VOLUME) && val >= 0) {
			int bx = PX + 150, bw = 92, range = hi - lo;
			int f = range > 0 ? (val - lo) * bw / range : bw;
			if (f < 0) f = 0;
			if (f > bw) f = bw;
			fill(d, bx, y + 1, bw, 6, C_BAR_BG);
			fill(d, bx, y + 1, f, 6, item == ITEM_VOLUME && v->muted ? C_BAR_BG : sel ? C_ACCENT : C_DIM);
			fmt_int(buf, val);
			text(d, PX + PW - 18 - text_w(buf, 1), y, buf, 1, sel ? C_TEXT : C_DIM);
			if (sel) {
				text(d, bx - 12, y, "<", 1, C_ACCENT);
				text(d, bx + bw + 5, y, ">", 1, C_ACCENT);
			}
		}
	}

	int fy = PY + PH - 16;
	fill(d, PX + 10, fy - 6, PW - 20, 1, C_BAR_BG);
	if (v->system_wait)
		text(d, PX + 12, fy, "Press HOME for the system menu   O back", 1, C_ACCENT);
	else if (v->sel == ITEM_SYSTEM)
		text(d, PX + 12, fy, "X opens the system HOME menu", 1, C_DIM);
	else if (v->sel == ITEM_SCREEN)
		text(d, PX + 12, fy, "Tip: Select + L switches this during play", 1, C_DIM);
	else if (v->sel == ITEM_MOUSE)
		text(d, PX + 12, fy, "Tip: Select + R switches this during play", 1, C_DIM);
	else if (v->sel == ITEM_CONTROLS)
		text(d, PX + 12, fy, "X shows this game's buttons   O resume", 1, C_DIM);
	else if (v->sel == ITEM_BRIGHT)
		text(d, PX + 12, fy, "<- -> fine   L R big steps   O resume", 1, C_DIM);
	else if (v->sel == ITEM_VOLUME)
		text(d, PX + 12, fy, "<- -> volume   L R big steps   O resume", 1, C_DIM);
	else
		text(d, PX + 12, fy, "X choose   O resume   hold HOME: system", 1, C_DIM);
}

int cfg_get_int(const char *t, const char *key, int def) {
	int kl = 0;
	while (key[kl]) kl++;
	const char *p = t;
	while (p && *p) {
		while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
		int i = 0;
		while (i < kl && p[i] == key[i]) i++;
		if (i == kl) {
			const char *q = p + kl;
			while (*q == ' ' || *q == '\t') q++;
			if (*q == '=') {
				q++;
				while (*q == ' ' || *q == '\t') q++;
				int neg = 0, v = 0, any = 0;
				if (*q == '-') { neg = 1; q++; }
				while (*q >= '0' && *q <= '9') { v = v * 10 + (*q - '0'); q++; any = 1; if (v > 100000) break; }
				if (any) return neg ? -v : v;
			}
		}
		while (*p && *p != '\n') p++;
	}
	return def;
}

void ui_draw(uint16_t *d, const MenuView *v) {
	g_stride = OV_STRIDE; g_ox = g_oy = 0; g_w = SCR_W; g_h = SCR_H;
	draw(d, v);
}

void ui_draw_panel(uint16_t *panel, const MenuView *v) {
	g_stride = PANEL_W; g_ox = PANEL_X; g_oy = PANEL_Y; g_w = PANEL_W; g_h = PANEL_H;
	draw(panel, v);
	g_stride = OV_STRIDE; g_ox = g_oy = 0; g_w = SCR_W; g_h = SCR_H;
}

void ui_blit_panel(uint16_t *ov, const uint16_t *panel) {
	for (int y = 0; y < PANEL_H; y++) {
		uint16_t *o = ov + (PANEL_Y + y) * OV_STRIDE + PANEL_X;
		const uint16_t *s = panel + y * PANEL_W;
		for (int x = 0; x < PANEL_W; x++) o[x] = s[x];
	}
}

/* ---- Controls page: the game's mapping (controls.cfg, or the engine's default preset), read-only ------------ */

static const pspurp_controls *g_ctl;
void ui_set_controls(const void *controls) { g_ctl = (const pspurp_controls *)controls; }

#define CTL_TOP (PY + 56)          /* scrolling area */
#define CTL_BOT (PY + PH - 24)
#define CTL_ROW 11
#define CTL_VIS ((CTL_BOT - CTL_TOP) / CTL_ROW)
#define CTL_MAP_ROWS 7             /* the button map scrolls with the list */
#define CTL_COLS 38                /* chars per text row */
#define CTL_VAL_COL 9              /* value column of "Name: value" rows */
#define CTL_MAX_LINES 64

enum { CL_HEAD, CL_KV, CL_TEXT, CL_MORE };
typedef struct { char k[12]; char t[CTL_COLS + 2]; unsigned char kind; } CtlLine;
static CtlLine c_lines[CTL_MAX_LINES];
static int c_n;

/* ASCII only (the font): a UTF-8 sequence becomes one '?' ("LÖVE" -> "L?VE"), O-umlaut -> O */
static void ascii(char *o, const char *s, int max) {
	int n = 0;
	for (const unsigned char *p = (const unsigned char *)s; *p && n < max - 1; p++) {
		if (*p < 128) { o[n++] = (char)*p; continue; }
		if ((*p & 0xC0) == 0x80) continue;
		o[n++] = (p[0] == 0xC3 && (p[1] == 0x96 || p[1] == 0xB6)) ? 'O' : '?';
	}
	o[n] = 0;
}

static void add(int kind, const char *k, const char *t) {
	/* wraps t at spaces into rows of CTL_COLS (values: CTL_COLS - CTL_VAL_COL); continuation rows are CL_MORE */
	char a[160];
	ascii(a, t ? t : "", sizeof a);
	int width = kind == CL_KV ? CTL_COLS - CTL_VAL_COL : CTL_COLS, pos = 0, len = 0, first = 1;
	while (a[len]) len++;
	do {
		if (c_n >= CTL_MAX_LINES) return;
		CtlLine *L = &c_lines[c_n++];
		int take = len - pos;
		if (take > width) {
			take = width;
			while (take > width / 2 && a[pos + take] != ' ') take--;
			if (a[pos + take] != ' ') take = width;
		}
		int i;
		for (i = 0; i < take; i++) L->t[i] = a[pos + i];
		L->t[i] = 0;
		L->kind = (unsigned char)(first ? kind : kind == CL_KV ? CL_MORE : kind);
		L->k[0] = 0;
		if (first && k) ascii(L->k, k, sizeof L->k);
		pos += take;
		while (a[pos] == ' ') pos++;
		first = 0;
	} while (pos < len);
}

static const char *stick_text(const char *m) {
	if (pctl_strieq(m, "dpad")) return "works as the d-pad";
	if (pctl_strieq(m, "mouse")) return "moves the mouse cursor";
	if (pctl_strieq(m, "analog")) return "analog stick (game axes)";
	if (pctl_strieq(m, "off")) return "not used";
	return "the player's default";
}

static void build_lines(void) {
	const pspurp_controls *c = g_ctl;
	char b[120];
	c_n = 0;
	if (!c) return;
	add(CL_HEAD, 0, "Buttons");
	for (int i = 0; i < PCTL_N; i++) {
		if (c->act[i][0]) pspurp_controls_label(c->act[i], b, sizeof b);
		else pctl_copy(b, "(player default)", sizeof b);
		add(CL_KV, pspurp_ctl_glyphs[i], b);
	}
	int any = 0;
	for (int i = 0; i < PCTL_N; i++) any |= c->mouse_act[i][0] != 0;
	if (any) {
		add(CL_HEAD, 0, "Virtual mouse on: also");
		for (int i = 0; i < PCTL_N; i++)
			if (c->mouse_act[i][0]) {
				pspurp_controls_label(c->mouse_act[i], b, sizeof b);
				add(CL_KV, pspurp_ctl_glyphs[i], b);
			}
	}
	add(CL_HEAD, 0, "Stick");
	add(CL_KV, "Stick", stick_text(c->stick));
	if (c->mouse[0]) {
		pctl_copy(b, pctl_strieq(c->mouse, "on") ? "on at start" : pctl_strieq(c->mouse, "off") ? "off at start"
		             : "on when the game uses one", sizeof b);
		add(CL_KV, "Mouse", b);
	}
	add(CL_HEAD, 0, "System (fixed)");
	for (int i = 0; ; i++) {
		const char *t = pspurp_controls_system(c->engine[0] ? c->engine : 0, i);
		if (!t) break;
		add(CL_TEXT, 0, t);
	}
}

int ui_ctl_max_scroll(void) {
	build_lines();
	int m = CTL_MAP_ROWS + c_n - CTL_VIS;
	return m > 0 ? m : 0;
}

/* 7x7 face-button symbols (bit 6 = left) */
static const unsigned char sym_tri[7] = { 0x08, 0x14, 0x14, 0x22, 0x22, 0x41, 0x7F };
static const unsigned char sym_cir[7] = { 0x1C, 0x22, 0x41, 0x41, 0x41, 0x22, 0x1C };
static const unsigned char sym_crs[7] = { 0x41, 0x22, 0x14, 0x08, 0x14, 0x22, 0x41 };
static const unsigned char sym_sqr[7] = { 0x7F, 0x41, 0x41, 0x41, 0x41, 0x41, 0x7F };

static void sym(uint16_t *d, int x, int y, const unsigned char *s, uint16_t c) {
	for (int r = 0; r < 7; r++)
		for (int b = 0; b < 7; b++)
			if (s[r] & (0x40 >> b)) fill(d, x + b, y + r, 1, 1, c);
}

static int mapped(int i) {
	const char *a = g_ctl ? g_ctl->act[i] : "";
	return !pctl_strieq(a, "none") && !(a[0] == 0 && g_ctl && g_ctl->source == PCTL_SRC_NONE);
}

/* a pixel PSP: shoulders, d-pad, stick, screen (stick mode), face buttons, Select / Start. Mapped buttons in the
 * accent colour, unmapped ("none") dim. top = the map's first pixel row (may be scrolled off). */
static void draw_map(uint16_t *d, int top) {
	int x0 = PX + 26, w = PW - 52, cx = PX + PW / 2;
	/* shoulders */
	fill(d, x0 + 6, top + 4, 40, 5, mapped(PCTL_L) ? C_ACCENT : C_DIM);
	fill(d, x0 + w - 46, top + 4, 40, 5, mapped(PCTL_R) ? C_ACCENT : C_DIM);
	text(d, x0 + 50, top + 1, "L", 1, C_DIM);
	text(d, x0 + w - 56, top + 1, "R", 1, C_DIM);
	/* body */
	fill(d, x0 + 2, top + 9, w - 4, 62, C_EDGE);
	fill(d, x0, top + 11, w, 58, C_EDGE);
	fill(d, x0 + 3, top + 11, w - 6, 58, C_BAR_BG);
	fill(d, x0 + 2, top + 12, w - 4, 56, C_BAR_BG);
	/* screen */
	fill(d, cx - 58, top + 15, 116, 50, C_EDGE);
	fill(d, cx - 57, top + 16, 114, 48, C_BG);
	const char *sm = g_ctl && g_ctl->stick[0] ? g_ctl->stick : "default";
	char b[24] = "Stick: ";
	int k = 7;
	for (int i = 0; sm[i] && k < 23; i++) b[k++] = sm[i];
	b[k] = 0;
	text(d, cx - text_w(b, 1) / 2, top + 30, b, 1, C_TEXT);
	if (g_ctl && g_ctl->mouse[0]) {
		char m[24] = "Mouse: ";
		k = 7;
		for (int i = 0; g_ctl->mouse[i] && k < 23; i++) m[k++] = g_ctl->mouse[i];
		m[k] = 0;
		text(d, cx - text_w(m, 1) / 2, top + 42, m, 1, C_DIM);
	}
	/* d-pad */
	int dx = x0 + 28, dy = top + 30;
	fill(d, dx - 3, dy - 12, 7, 9, mapped(PCTL_UP) ? C_ACCENT : C_DIM);
	fill(d, dx - 3, dy + 4, 7, 9, mapped(PCTL_DOWN) ? C_ACCENT : C_DIM);
	fill(d, dx - 12, dy - 3, 9, 7, mapped(PCTL_LEFT) ? C_ACCENT : C_DIM);
	fill(d, dx + 4, dy - 3, 9, 7, mapped(PCTL_RIGHT) ? C_ACCENT : C_DIM);
	/* stick (nub under the d-pad) */
	int stick_on = g_ctl && !pctl_strieq(g_ctl->stick, "off");
	fill(d, dx - 4, top + 50, 9, 9, C_EDGE);
	fill(d, dx - 3, top + 51, 7, 7, stick_on ? C_ACCENT : C_DIM);
	/* face buttons */
	int fx = x0 + w - 32, fy = top + 27;
	sym(d, fx, fy - 11, sym_tri, mapped(PCTL_TRIANGLE) ? C_ACCENT : C_DIM);
	sym(d, fx - 11, fy, sym_sqr, mapped(PCTL_SQUARE) ? C_ACCENT : C_DIM);
	sym(d, fx + 11, fy, sym_cir, mapped(PCTL_CIRCLE) ? C_ACCENT : C_DIM);
	sym(d, fx, fy + 11, sym_crs, mapped(PCTL_CROSS) ? C_ACCENT : C_DIM);
	/* select / start (right of the stick row, as on the PSP's lower edge) */
	fill(d, cx + 66, top + 60, 10, 3, mapped(PCTL_SELECT) ? C_ACCENT : C_DIM);
	fill(d, cx + 80, top + 60, 10, 3, mapped(PCTL_START) ? C_ACCENT : C_DIM);
}

static void draw_controls(uint16_t *d, const MenuView *v) {
	const pspurp_controls *c = g_ctl;
	char b[80];
	fill(d, PX - 2, PY - 2, PW + 4, PH + 4, C_EDGE);
	fill(d, PX, PY, PW, PH, C_BG);
	fill(d, PX, PY, PW, 3, C_EDGE);
	text(d, PX + 12, PY + 12, "Controls", 2, C_ACCENT);
	/* preset name (left), where it comes from (right) */
	const char *src = !c || c->source == PCTL_SRC_NONE ? "" : c->source == PCTL_SRC_GAME ? "this game" : "default";
	int sw = text_w(src, 1);
	text(d, PX + PW - 12 - sw, PY + 36, src, 1, c && c->source == PCTL_SRC_GAME ? C_ACCENT : C_DIM);
	char nm[64];
	ascii(nm, c ? (c->name[0] ? c->name : c->preset[0] ? c->preset : "No mapping") : "No mapping", sizeof nm);
	int max = (PW - 24 - sw - 10) / 7, n = 0;
	char *p = b;
	const char *pre = "Preset: ";
	while (*pre) *p++ = *pre++;
	for (int i = 0; nm[i] && n < max - 8 && n < 60; i++, n++) *p++ = nm[i];
	*p = 0;
	text(d, PX + 12, PY + 36, b, 1, C_TEXT);
	fill(d, PX + 10, PY + 50, PW - 20, 1, C_BAR_BG);

	build_lines();
	int total = CTL_MAP_ROWS + c_n, maxs = total - CTL_VIS > 0 ? total - CTL_VIS : 0;
	int sc = v->ctl_scroll < 0 ? 0 : v->ctl_scroll > maxs ? maxs : v->ctl_scroll;
	g_cy0 = CTL_TOP - 2;
	g_cy1 = CTL_BOT;
	int y0 = CTL_TOP - sc * CTL_ROW;
	draw_map(d, y0);
	for (int i = 0; i < c_n; i++) {
		int y = y0 + (CTL_MAP_ROWS + i) * CTL_ROW + 1;
		if (y < g_cy0 || y + 9 > g_cy1) continue;   /* whole rows only */
		const CtlLine *L = &c_lines[i];
		int x = PX + 14;
		if (L->kind == CL_HEAD) {
			text(d, x, y, L->t, 1, C_ACCENT);
			fill(d, x + text_w(L->t, 1) + 6, y + 4, PX + PW - 22 - (x + text_w(L->t, 1) + 6), 1, C_BAR_BG);
		} else if (L->kind == CL_KV || L->kind == CL_MORE) {
			if (L->kind == CL_KV) text(d, x, y, L->k, 1, C_DIM);
			text(d, x + CTL_VAL_COL * 7, y, L->t, 1, C_TEXT);
		} else text(d, x, y, L->t, 1, C_TEXT);
	}
	g_cy0 = 0;
	g_cy1 = SCR_H;
	/* scrollbar */
	if (maxs > 0) {
		int th = CTL_BOT - CTL_TOP, bh = th * CTL_VIS / total;
		if (bh < 8) bh = 8;
		int by = CTL_TOP + (th - bh) * sc / maxs;
		fill(d, PX + PW - 9, CTL_TOP, 2, th, C_BAR_BG);
		fill(d, PX + PW - 9, by, 2, bh, C_ACCENT);
	}
	int fy = PY + PH - 16;
	fill(d, PX + 10, fy - 6, PW - 20, 1, C_BAR_BG);
	text(d, PX + 12, fy, maxs > 0 ? "Up/Down scroll   O back   read-only" : "O back   read-only", 1, C_DIM);
}
