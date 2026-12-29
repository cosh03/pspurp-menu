/* PSPURP menu: drawing into the RGB565 overlay. Pure C, no PSP calls, no libc. */
#include "ui.h"
#include "font8x8.h"
#include "icons.h"
#include "theme.h"
#include "pspurp_controls.h"
#include "logo16.h"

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

/* 7x7 face-button symbols (bit 6 = left); sym_lr: the d-pad's Left / Right pair */
static const unsigned char sym_tri[7] = { 0x08, 0x14, 0x14, 0x22, 0x22, 0x41, 0x7F };
static const unsigned char sym_cir[7] = { 0x1C, 0x22, 0x41, 0x41, 0x41, 0x22, 0x1C };
static const unsigned char sym_crs[7] = { 0x41, 0x22, 0x14, 0x08, 0x14, 0x22, 0x41 };
static const unsigned char sym_sqr[7] = { 0x7F, 0x41, 0x41, 0x41, 0x41, 0x41, 0x7F };
static const unsigned char sym_lr[7] = { 0x00, 0x14, 0x36, 0x77, 0x36, 0x14, 0x00 };

static void glyph(uint16_t *d, int x, int y, char ch, int scale, uint16_t c) {
	if (ch == UI_DOT) {   /* middle dot (the font is ASCII only) */
		fill(d, x + 2 * scale, y + 3 * scale, 2 * scale, 2 * scale, c);
		return;
	}
	if (ch == UI_CROSS || ch == UI_CIRCLE || ch == UI_LR) {   /* button symbols: accent, the shadow stays */
		const unsigned char *s = ch == UI_CROSS ? sym_crs : ch == UI_CIRCLE ? sym_cir : sym_lr;
		uint16_t sc = c == C_SHADOW ? c : C_ACCENT;
		for (int r = 0; r < 7; r++)
			for (int b = 0; b < 7; b++)
				if (s[r] & (0x40 >> b)) fill(d, x + b * scale, y + r * scale, scale, scale, sc);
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

const char *const ui_text_scales[UI_TEXT_SCALES] = { "auto", "off", "1.25", "1.5", "2" };
const char *const ui_text_scale_names[UI_TEXT_SCALES] = { "Auto", "Off", "1.25x", "1.5x", "2x" };

int ui_items(const MenuView *v, int out[ITEM_COUNT]) {
	int n = 0;
	for (int i = 0; i < ITEM_COUNT; i++) {
		if (i == ITEM_SCREEN && !v->has_screen) continue;
		if (i == ITEM_TEXT && !v->has_text) continue;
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
	case ITEM_TEXT: {
		static char b[40];
		cat(cat(b, "Text size: "), ui_text_scale_names[v->text_scale % UI_TEXT_SCALES]);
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

	for (int j = 0; j < 16; j++)   /* the PSPURP pixel phoenix, 1:1, next to the name */
		for (int i = 0; i < 16; i++)
			if (logo16_mask[j * 16 + i]) fill(d, PX + 12 + i, PY + 11 + j, 1, 1, logo16_px[j * 16 + i]);
	text(d, PX + 33, PY + 12, "PSPURP", 2, C_ACCENT);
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
	int rh = n >= 9 ? 14 : n >= 8 ? 16 : ROW_H;   /* 8-9 rows (AGS + Text size + Controls) still clear the footer */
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
		text(d, PX + 12, fy, "Press HOME for the system menu   \x03 back", 1, C_ACCENT);
	else if (v->sel == ITEM_SYSTEM)
		text(d, PX + 12, fy, "\x02 opens the system HOME menu", 1, C_DIM);
	else if (v->sel == ITEM_SCREEN)
		text(d, PX + 12, fy, "Tip: Select + L switches this during play", 1, C_DIM);
	else if (v->sel == ITEM_TEXT)
		text(d, PX + 12, fy, "\x04 speech and labels size   \x03 resume", 1, C_DIM);
	else if (v->sel == ITEM_MOUSE)
		text(d, PX + 12, fy, "Tip: Select + R switches this during play", 1, C_DIM);
	else if (v->sel == ITEM_CONTROLS)
		text(d, PX + 12, fy, "\x02 edits this game's buttons   \x03 resume", 1, C_DIM);
	else if (v->sel == ITEM_BRIGHT)
		text(d, PX + 12, fy, "\x04 fine   L R big steps   \x03 resume", 1, C_DIM);
	else if (v->sel == ITEM_VOLUME)
		text(d, PX + 12, fy, "\x04 volume   L R big steps   \x03 resume", 1, C_DIM);
	else
		text(d, PX + 12, fy, "\x02 choose   \x03 resume   hold HOME: system", 1, C_DIM);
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

/* ---- Controls page: the in-game editor (pspurp_ctl_edit.c) on a pixel PSP ------------------------------------------ */

static const pspurp_controls *g_ctl;
static const CtlEdit *g_ed;
void ui_set_controls(const void *controls) { g_ctl = (const pspurp_controls *)controls; }
void ui_set_editor(const CtlEdit *e) { g_ed = e; if (e) g_ctl = e->c; }

#define MAP_TOP (PY + 52)
#define INFO_Y (PY + 118)
#define SEEN_Y (PY + 129)
#define ROW0_Y (PY + 141)
#define ROW_P 10
#define LIST_Y (PY + 68)
#define LIST_P 11
#define COLS 39                    /* chars per full-width text row */

/* ASCII only (the font): a UTF-8 sequence becomes one '?' ("LÖVE" -> "L?VE"), O-umlaut -> O */
static void ascii(char *o, const char *s, int max) {
	int n = 0;
	for (const unsigned char *p = (const unsigned char *)s; *p && n < max - 1; p++) {
		if (*p < 128) { o[n++] = (char)*p; continue; }
		if ((*p & 0xC0) == 0x80) continue;
		if (p[0] == 0xE2 && p[1] == 0x86 && p[2] >= 0x90 && p[2] <= 0x93) {   /* arrows (the app's labels) */
			static const char *const arrow[4] = { "Left", "Up", "Right", "Down" };
			for (const char *w = arrow[p[2] - 0x90]; *w && n < max - 1; w++) o[n++] = *w;
			continue;
		}
		o[n++] = (p[0] == 0xC3 && (p[1] == 0x96 || p[1] == 0xB6)) ? 'O' : p[0] == 0xE2 && p[1] == 0x80 ? '-' : '?';
	}
	o[n] = 0;
}

/* ascii + cut to max chars with ".." (o holds max + 1) */
static void fit(char *o, const char *s, int max) {
	char a[96];
	ascii(a, s, sizeof a);
	if (max < 3) max = 3;
	if (max > 94) max = 94;
	int n = 0;
	while (a[n]) n++;
	if (n > max) { a[max - 2] = '.'; a[max - 1] = '.'; a[max] = 0; }
	int i = 0;
	while ((o[i] = a[i])) i++;
}


static void sym(uint16_t *d, int x, int y, const unsigned char *s, uint16_t c) {
	for (int r = 0; r < 7; r++)
		for (int b = 0; b < 7; b++)
			if (s[r] & (0x40 >> b)) fill(d, x + b, y + r, 1, 1, c);
}

static void outline(uint16_t *d, int x, int y, int w, int h, uint16_t c) {
	fill(d, x, y, w, 1, c);
	fill(d, x, y + h - 1, w, 1, c);
	fill(d, x, y, 1, h, c);
	fill(d, x + w - 1, y, 1, h, c);
}

static int mapped(int i) {
	const char *a = g_ed && g_ctl == g_ed->c ? ce_value(g_ed, i) : g_ctl ? g_ctl->act[i] : "";   /* Godot: game's map */
	return !pctl_strieq(a, "none") && !(a[0] == 0 && g_ctl && g_ctl->source == PCTL_SRC_NONE);
}

/* a pixel PSP: shoulders, d-pad, stick, screen (stick mode), face buttons, Select / Start. Mapped buttons in the
 * accent colour, unmapped ("none") dim, the selected one white with a frame. */
static void draw_map(uint16_t *d, int top, int sel) {
	int x0 = PX + 26, w = PW - 52, cx = PX + PW / 2;
	int bx[PCTL_N], by[PCTL_N], bw[PCTL_N], bh[PCTL_N];
#define COL(i) ((i) == sel ? C_TEXT : mapped(i) ? C_ACCENT : C_DIM)
#define AT(i, X, Y, W, H) (bx[i] = (X), by[i] = (Y), bw[i] = (W), bh[i] = (H))
	/* shoulders */
	AT(PCTL_L, x0 + 6, top + 3, 40, 5);
	AT(PCTL_R, x0 + w - 46, top + 3, 40, 5);
	fill(d, bx[PCTL_L], by[PCTL_L], 40, 5, COL(PCTL_L));
	fill(d, bx[PCTL_R], by[PCTL_R], 40, 5, COL(PCTL_R));
	text(d, x0 + 50, top, "L", 1, C_DIM);
	text(d, x0 + w - 56, top, "R", 1, C_DIM);
	/* body */
	fill(d, x0 + 2, top + 9, w - 4, 54, C_EDGE);
	fill(d, x0, top + 11, w, 50, C_EDGE);
	fill(d, x0 + 3, top + 11, w - 6, 50, C_BAR_BG);
	fill(d, x0 + 2, top + 12, w - 4, 48, C_BAR_BG);
	/* screen */
	fill(d, cx - 58, top + 14, 116, 42, C_EDGE);
	fill(d, cx - 57, top + 15, 114, 40, C_BG);
	const char *sm = ce_stick_label(g_ctl ? g_ctl->stick : "");
	char b[24] = "Stick: ";
	int k = 7;
	for (int i = 0; sm[i] && k < 23; i++) b[k++] = sm[i];
	b[k] = 0;
	text(d, cx - text_w(b, 1) / 2, top + 24, b, 1, C_TEXT);
	if (g_ctl && g_ctl->mouse[0]) {
		char m[24] = "Mouse: ";
		k = 7;
		for (int i = 0; g_ctl->mouse[i] && k < 23; i++) m[k++] = g_ctl->mouse[i];
		m[k] = 0;
		text(d, cx - text_w(m, 1) / 2, top + 36, m, 1, C_DIM);
	}
	/* d-pad */
	int dx = x0 + 28, dy = top + 28;
	AT(PCTL_UP, dx - 3, dy - 12, 7, 9);
	AT(PCTL_DOWN, dx - 3, dy + 4, 7, 9);
	AT(PCTL_LEFT, dx - 12, dy - 3, 9, 7);
	AT(PCTL_RIGHT, dx + 4, dy - 3, 9, 7);
	for (int i = PCTL_UP; i <= PCTL_RIGHT; i++) fill(d, bx[i], by[i], bw[i], bh[i], COL(i));
	/* stick (nub under the d-pad) */
	int stick_on = g_ctl && !pctl_strieq(g_ctl->stick, "off");
	fill(d, dx - 4, top + 45, 9, 9, C_EDGE);
	fill(d, dx - 3, top + 46, 7, 7, stick_on ? C_ACCENT : C_DIM);
	/* face buttons */
	int fx = x0 + w - 32, fy = top + 26;
	AT(PCTL_TRIANGLE, fx, fy - 11, 7, 7);
	AT(PCTL_SQUARE, fx - 11, fy, 7, 7);
	AT(PCTL_CIRCLE, fx + 11, fy, 7, 7);
	AT(PCTL_CROSS, fx, fy + 11, 7, 7);
	sym(d, bx[PCTL_TRIANGLE], by[PCTL_TRIANGLE], sym_tri, COL(PCTL_TRIANGLE));
	sym(d, bx[PCTL_SQUARE], by[PCTL_SQUARE], sym_sqr, COL(PCTL_SQUARE));
	sym(d, bx[PCTL_CIRCLE], by[PCTL_CIRCLE], sym_cir, COL(PCTL_CIRCLE));
	sym(d, bx[PCTL_CROSS], by[PCTL_CROSS], sym_crs, COL(PCTL_CROSS));
	/* select / start (right of the stick row, as on the PSP's lower edge) */
	AT(PCTL_SELECT, cx + 66, top + 54, 10, 3);
	AT(PCTL_START, cx + 80, top + 54, 10, 3);
	fill(d, bx[PCTL_SELECT], by[PCTL_SELECT], 10, 3, COL(PCTL_SELECT));
	fill(d, bx[PCTL_START], by[PCTL_START], 10, 3, COL(PCTL_START));
	if (sel >= 0 && sel < PCTL_N) outline(d, bx[sel] - 3, by[sel] - 3, bw[sel] + 6, bh[sel] + 6, C_TEXT);
#undef COL
#undef AT
}

/* "Cross: Space / Z" for a button's value */
static void value_text(char *o, int len, const char *v) {
	if (!v[0]) { cat(o, "(player default)"); return; }
	if (pctl_strieq(v, "none")) { cat(o, "Nothing"); return; }
	const char *p = v;
	pspurp_action a;
	int n = 0;
	while (pspurp_action_next(&p, &a)) n++;
	char t[80];
	if (n == 1 && g_ed) ce_action_text(g_ed, v, t, sizeof t);
	else pspurp_controls_label(v, t, sizeof t);
	int k = 0;
	while (o[k]) k++;
	for (int i = 0; t[i] && k < len - 1; i++) o[k++] = t[i];
	o[k] = 0;
}

static void draw_list(uint16_t *d, const CtlEdit *e) {
	char b[96], t[64];
	if (e->list == CE_LIST_SYSTEM) cat(b, "Fixed system shortcuts");
	else { b[0] = 0; cat(cat(b, pspurp_ctl_glyphs[e->list_btn]), " does:"); }
	text(d, PX + 14, PY + 56, b, 1, C_ACCENT);
	for (int r = 0; r < CE_LIST_VIS; r++) {
		int k = e->list_scroll + r, cur, tag;
		if (!ce_list_row(e, k, t, sizeof t, &cur, &tag)) break;
		int y = LIST_Y + r * LIST_P, sel = e->list == CE_LIST_PICK && k == e->list_sel;
		if (sel) {
			fill(d, PX + 8, y - 2, PW - 20, LIST_P - 1, C_SEL);
			fill(d, PX + 8, y - 2, 3, LIST_P - 1, C_ACCENT);
		}
		if (cur) text(d, PX + 16, y, "*", 1, C_ACCENT);
		fit(b, t, tag ? COLS - 14 : COLS - 4);
		text(d, PX + 26, y, b, 1, sel || e->list == CE_LIST_SYSTEM ? C_TEXT : C_DIM);
		/* seen: polled while playing, no button sends it; used: detection says the game reads it */
		const char *mark = tag == CE_TAG_SEEN ? "in play" : "game uses";
		if (tag) text(d, PX + PW - 16 - text_w(mark, 1), y, mark, 1, tag == CE_TAG_SEEN ? C_ACCENT : C_TEXT);
	}
	if (e->list_n > CE_LIST_VIS) {   /* scrollbar */
		int th = CE_LIST_VIS * LIST_P, bh = th * CE_LIST_VIS / e->list_n;
		if (bh < 8) bh = 8;
		int maxs = e->list_n - CE_LIST_VIS;
		int by = LIST_Y - 2 + (th - bh) * e->list_scroll / (maxs > 0 ? maxs : 1);
		fill(d, PX + PW - 9, LIST_Y - 2, 2, th, C_BAR_BG);
		fill(d, PX + PW - 9, by, 2, bh, C_ACCENT);
	}
}

static void draw_rows(uint16_t *d, const CtlEdit *e) {
	static const char *const names[] = { "Stick mode", "Preset", "Save as new preset", "Reset to Auto",
	                                     "System shortcuts" };
	char v[48];
	for (int r = 0; r < CE_CURSORS - CE_ROW_STICK; r++) {
		int row = CE_ROW_STICK + r, y = ROW0_Y + r * ROW_P, sel = e->cur == row;
		if (sel) {
			fill(d, PX + 8, y - 1, PW - 16, ROW_P - 1, C_SEL);
			fill(d, PX + 8, y - 1, 3, ROW_P - 1, C_ACCENT);
		}
		const char *name = row == CE_ROW_RESET && !e->has_auto ? "Reset to default" : names[r];
		text(d, PX + 16, y, name, 1, sel ? C_TEXT : C_DIM);
		v[0] = 0;
		if (row == CE_ROW_STICK) cat(v, ce_stick_label(e->c->stick));
		else if (row == CE_ROW_PRESET) {
			if (e->npl) fit(v, e->pl[e->pl_sel].name, 20);
			else cat(v, "-");
		} else if (row == CE_ROW_SYSTEM) cat(v, "Locked");
		if (!v[0]) continue;
		int arrows = sel && (row == CE_ROW_STICK || row == CE_ROW_PRESET);
		int vx = PX + PW - 16 - text_w(v, 1) - (arrows ? 10 : 0);
		text(d, vx, y, v, 1, row == CE_ROW_SYSTEM ? C_DIM : sel ? C_TEXT : C_DIM);
		if (arrows) {
			text(d, vx - 10, y, "<", 1, C_ACCENT);
			text(d, PX + PW - 20, y, ">", 1, C_ACCENT);
		}
	}
}

/* Select view: the game's controls, each with the PSP buttons sending it now (NOT MAPPED in amber) */
#define GV_Y (PY + 70)
#define GV_P 11
static void draw_game(uint16_t *d, const CtlEdit *e, int fy) {
	char b[96], f[48], name[32], verb[32], btns[64];
	int src, st;
	if (e->list == CE_LIST_BIND) {
		b[0] = 0;
		cat(cat(cat(b, e->game[e->g_sel].name), e->game[e->g_sel].verb[0] ? " - " : ""), e->game[e->g_sel].verb);
		fit(f, b, COLS);
		text(d, PX + 14, PY + 36, f, 1, C_TEXT);
		fill(d, PX + 10, PY + 50, PW - 20, 1, C_BAR_BG);
		text(d, PX + 14, PY + 56, "Send it with:", 1, C_ACCENT);
		for (int r = 0; r < CE_LIST_VIS; r++) {
			int k = e->list_scroll + r, cur, tag;
			if (!ce_list_row(e, k, b, sizeof b, &cur, &tag)) break;
			int y = LIST_Y + r * LIST_P, sel = k == e->list_sel;
			if (sel) {
				fill(d, PX + 8, y - 2, PW - 20, LIST_P - 1, C_SEL);
				fill(d, PX + 8, y - 2, 3, LIST_P - 1, C_ACCENT);
			}
			if (cur) text(d, PX + 16, y, "*", 1, C_ACCENT);
			fit(f, b, COLS - 4);
			text(d, PX + 26, y, f, 1, sel || cur ? C_TEXT : C_DIM);
		}
		text(d, PX + 12, fy, "\x02 set (replaces)   \x03 cancel", 1, C_DIM);
		return;
	}
	int bad = ce_game_unmapped(e);
	b[0] = 0;
	if (!e->n_game) cat(b, "Nothing known yet");
	else if (bad) cat(cat_int(b, bad), " not mapped");
	else cat(b, "All mapped");
	text(d, PX + 12, PY + 36, b, 1, bad ? C_WARN : C_DIM);
	if (e->n_game) {   /* where the selected row comes from, subtly */
		int s2 = e->game[e->g_sel].src;
		const char *w = s2 & CE_SRC_ITCH ? "itch page" : s2 & CE_SRC_SEEN ? "seen in play" : "detected";
		text(d, PX + PW - 12 - text_w(w, 1), PY + 36, w, 1, C_DIM);
	}
	fill(d, PX + 10, PY + 50, PW - 20, 1, C_BAR_BG);
	if (!e->n_game) {
		text(d, PX + 14, PY + 60, "Detect in the PSPURP app, or play:", 1, C_DIM);
		text(d, PX + 14, PY + 72, "keys the game asks for show here.", 1, C_DIM);
	} else {
		text(d, PX + 14, PY + 56, "Game expects", 1, C_DIM);
		text(d, PX + PW - 14 - text_w("PSP button", 1), PY + 56, "PSP button", 1, C_DIM);
	}
	for (int r = 0; r < CE_GAME_VIS; r++) {
		int k = e->g_scroll + r;
		if (!ce_game_row(e, k, name, sizeof name, verb, sizeof verb, btns, sizeof btns, &src, &st)) break;
		int y = GV_Y + r * GV_P, sel = k == e->g_sel;
		if (sel) {
			fill(d, PX + 8, y - 2, PW - 20, GV_P - 1, C_SEL);
			fill(d, PX + 8, y - 2, 3, GV_P - 1, C_ACCENT);
		}
		b[0] = 0;
		const char *right = st == CE_GAME_NONE ? "NOT MAPPED" : btns;
		char rb[24];
		fit(rb, right, 16);
		int rw = text_w(rb, 1);
		int left_max = (PW - 40 - rw) / 8;
		fit(f, name, left_max);
		int nw = text_w(f, 1);
		text(d, PX + 16, y, f, 1, sel ? C_TEXT : C_DIM);
		if (verb[0] && left_max - (nw / 8) > 4) {
			char vf[32];
			fit(vf, verb, left_max - nw / 8 - 1);
			text(d, PX + 16 + nw + 8, y, vf, 1, C_DIM);
		}
		text(d, PX + PW - 14 - rw, y, rb, 1, st == CE_GAME_OK ? C_ACCENT : C_WARN);
	}
	if (e->n_game > CE_GAME_VIS) {   /* scrollbar */
		int th = CE_GAME_VIS * GV_P, bh = th * CE_GAME_VIS / e->n_game;
		int by = GV_Y - 2 + (th - bh) * e->g_scroll / (e->n_game - CE_GAME_VIS);
		fill(d, PX + PW - 9, GV_Y - 2, 2, th, C_BAR_BG);
		fill(d, PX + PW - 9, by, 2, bh, C_ACCENT);
	}
	const char *hint = e->msg[0] ? e->msg : e->n_game ? "\x02 set button   \x03 back   SELECT map" : "\x03 back   SELECT button map";
	fit(f, hint, COLS + 2);
	text(d, PX + 12, fy, f, 1, e->msg[0] ? (e->msg_err ? C_WARN : C_ACCENT) : C_DIM);
}

static void draw_controls(uint16_t *d, const MenuView *v) {
	const CtlEdit *e = g_ed;
	const pspurp_controls *c = g_ctl;
	char b[96];
	(void)v;
	fill(d, PX - 2, PY - 2, PW + 4, PH + 4, C_EDGE);
	fill(d, PX, PY, PW, PH, C_BG);
	fill(d, PX, PY, PW, 3, C_EDGE);
	int game_view = e && g_ctl && e->view == CE_VIEW_GAME;
	text(d, PX + 12, PY + 12, game_view ? "Game controls" : "Controls", 2, C_ACCENT);
	if (game_view) {
		fill(d, PX + 10, PY + PH - 22, PW - 20, 1, C_BAR_BG);
		draw_game(d, e, PY + PH - 16);
		return;
	}
	/* preset name (left), where the mapping comes from / "edited" (right) */
	int retro = c && pctl_strieq(c->engine, "retro");
	int dirty = e && e->edits;
	const char *src = dirty ? (retro ? "next launch" : "edited")
	                : !c || c->source == PCTL_SRC_NONE ? "" : c->source == PCTL_SRC_GAME ? "this game" : "default";
	int sw = text_w(src, 1);
	text(d, PX + PW - 12 - sw, PY + 36, src, 1, dirty || (c && c->source == PCTL_SRC_GAME) ? C_ACCENT : C_DIM);
	b[0] = 0;
	cat(b, "Preset: ");
	fit(b + 8, c ? (c->name[0] ? c->name : c->preset[0] ? c->preset : "No mapping") : "No mapping",
	    (PW - 24 - sw - 10) / 7 - 8);
	text(d, PX + 12, PY + 36, b, 1, C_TEXT);
	fill(d, PX + 10, PY + 50, PW - 20, 1, C_BAR_BG);

	int fy = PY + PH - 16;
	fill(d, PX + 10, fy - 6, PW - 20, 1, C_BAR_BG);
	if (!e || !c) {
		text(d, PX + 12, fy, "\x03 back", 1, C_DIM);
		return;
	}
	if (e->list) {
		draw_list(d, e);
		text(d, PX + 12, fy, e->list == CE_LIST_PICK ? (e->list_n > CE_LIST_VIS ? "\x02 set   \x03 cancel   L R page" : "\x02 set   \x03 cancel")
		                     : "\x03 back   these can't change",
		     1, C_DIM);
		return;
	}
	draw_map(d, MAP_TOP, e->cur < PCTL_N ? e->cur : -1);
	/* the selected button's action */
	int btn = e->cur < PCTL_N ? e->cur : e->last_btn;
	b[0] = 0;
	cat(cat(b, pspurp_ctl_glyphs[btn]), ": ");
	value_text(b, sizeof b, ce_value(e, btn));   /* a Godot button controls.cfg leaves empty: the game's own map */
	char f[48];
	fit(f, b, COLS);
	text(d, PX + 14, INFO_Y, f, 1, e->cur < PCTL_N ? C_TEXT : C_DIM);
	/* the game view's summary (Select), else the keys the game polled that no button sends */
	if (e->n_game) {
		int bad = ce_game_unmapped(e);
		b[0] = 0;
		if (bad) cat(cat(cat_int(b, bad), bad == 1 ? " game control" : " game controls"), " not mapped");
		else cat(b, "Game controls all mapped");
		text(d, PX + 14, SEEN_Y, b, 1, bad ? C_WARN : C_DIM);
		text(d, PX + PW - 14 - text_w("SELECT", 1), SEEN_Y, "SELECT", 1, C_ACCENT);
	} else if (e->n_seen) {
		char *p = b;
		*p = 0;
		p = cat(p, "Game also uses: ");
		for (int k = 0; k < e->n_seen; k++) {
			char t[24];
			ce_seen_text(e, k, t, sizeof t);
			if (p - b + 3 + (int)sizeof t > (int)sizeof b) break;
			if (k) p = cat(p, ", ");
			p = cat(p, t);
		}
		fit(f, b, COLS);
		text(d, PX + 14, SEEN_Y, f, 1, C_ACCENT);
	} else if (retro) text(d, PX + 14, SEEN_Y, "RetroArch: applies at the next launch", 1, C_DIM);
	draw_rows(d, e);
	/* footer: the last action's message, else what the keys do here */
	const char *hint = e->msg[0] ? e->msg
	                 : e->cur < PCTL_N ? "\x02 change   \x03 back   d-pad: pick a button"
	                 : e->cur == CE_ROW_STICK ? "\x04 what the stick does   \x03 back"
	                 : e->cur == CE_ROW_PRESET ? "\x04 choose   \x02 use it   \x03 back"
	                 : e->cur == CE_ROW_SAVE ? "\x02 saves this layout as a preset"
	                 : e->cur == CE_ROW_RESET ? (e->has_auto ? "\x02 back to the detected mapping" : "\x02 back to the engine default")
	                 : "\x02 shows the fixed shortcuts";
	fit(f, hint, COLS + 2);
	text(d, PX + 12, fy, f, 1, e->msg[0] ? (e->msg_err ? C_WARN : C_ACCENT) : C_DIM);
}
