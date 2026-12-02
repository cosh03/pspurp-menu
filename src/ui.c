/* PSPURP menu: drawing into the RGB565 overlay. Pure C, no PSP calls, no libc. */
#include "ui.h"
#include "font8x8.h"
#include "icons.h"
#include "theme.h"

#define RGB(r, g, b) ((uint16_t)((((r) >> 3) & 31) | ((((g) >> 2) & 63) << 5) | ((((b) >> 3) & 31) << 11)))

#define PX 88
#define PY 28
#define PW 304
#define PH 216
#define ROW_Y (PY + 60)
#define ROW_H 19

/* palette: theme.h, generated from ~/psp-easyrpg/pspurp-theme/theme.json (shared with the launcher and the PC app) */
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

static void fill(uint16_t *d, int x, int y, int w, int h, uint16_t c) {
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
	case ITEM_BACK: return v->has_back ? "Back to PSPURP" : "Quit to XMB";
	case ITEM_SLEEP: return "Sleep";
	default: return "System menu";
	}
}

static void draw(uint16_t *d, const MenuView *v) {
	char buf[64], *p;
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
	for (int i = 0; i < n; i++) {
		int y = ROW_Y + i * ROW_H, item = it[i], sel = item == v->sel;
		if (sel) {
			fill(d, PX + 8, y - 5, PW - 16, ROW_H - 1, C_SEL);
			fill(d, PX + 8, y - 5, 3, ROW_H - 1, C_ACCENT);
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
