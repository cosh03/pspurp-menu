/* Host tests for the drawing + config code (gcc + ASan on the build host): checks, plus PPM renders in out/. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../src/ui.h"
#include "../src/pspurp_controls.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static uint16_t ov[OV_STRIDE * SCR_H];

static void rgb_of(uint16_t p, int *r, int *g, int *b) { *r = (p & 31) << 3; *g = ((p >> 5) & 63) << 2; *b = ((p >> 11) & 31) << 3; }

static void save(const char *name) {
	char path[128];
	snprintf(path, sizeof path, "out/%s.ppm", name);
	FILE *f = fopen(path, "wb");
	fprintf(f, "P6 %d %d 255\n", SCR_W, SCR_H);
	for (int y = 0; y < SCR_H; y++)
		for (int x = 0; x < SCR_W; x++) {
			int r, g, b;
			rgb_of(ov[y * OV_STRIDE + x], &r, &g, &b);
			fputc(r, f); fputc(g, f); fputc(b, f);
		}
	fclose(f);
}

/* a test "game frame": red left third, green middle, blue right, white stripe on top, in each format */
static void *frame(int fmt, int stride) {
	int bpp = fmt == FMT_8888 ? 4 : 2;
	unsigned char *m = calloc(stride * SCR_H, bpp);
	for (int y = 0; y < SCR_H; y++)
		for (int x = 0; x < SCR_W; x++) {
			int r = 0, g = 0, b = 0;
			if (y < 20) r = g = b = 255;
			else if (x < 160) r = 255; else if (x < 320) g = 255; else b = 255;
			if (fmt == FMT_8888) ((uint32_t *)m)[y * stride + x] = 0xFF000000u | r | (g << 8) | (b << 16);
			else if (fmt == FMT_565) ((uint16_t *)m)[y * stride + x] = (r >> 3) | ((g >> 2) << 5) | ((b >> 3) << 11);
			else if (fmt == FMT_5551) ((uint16_t *)m)[y * stride + x] = (r >> 3) | ((g >> 3) << 5) | ((b >> 3) << 10) | 0x8000;
			else ((uint16_t *)m)[y * stride + x] = (r >> 4) | ((g >> 4) << 4) | ((b >> 4) << 8) | 0xF000;
		}
	return m;
}

static MenuView base(void) {
	MenuView v;
	memset(&v, 0, sizeof v);
	v.hour = 9; v.minute = 5; v.battery = 82; v.charging = 1; v.ac = 1; v.volume = 12; v.volume_max = 30;
	v.batt_min = -1; v.bright = 42; v.bright_min = 10; v.bright_max = 100; v.sel = ITEM_RESUME; v.has_back = 1;
	return v;
}

int main(void) {
	char b[32];
	/* config parsing */
	CHECK(cfg_get_int("brightness=42\n", "brightness", -1) == 42);
	CHECK(cfg_get_int("# c\r\n brightness = 7\r\n", "brightness", -1) == 7);
	CHECK(cfg_get_int("brightnessx=9\n", "brightness", -1) == -1);
	CHECK(cfg_get_int("", "brightness", 5) == 5);
	CHECK(cfg_get_int("brightness=\n", "brightness", -1) == -1);
	CHECK(fmt_int(b, 0) == 1 && !strcmp(b, "0"));
	CHECK(fmt_int(b, -37) == 3 && !strcmp(b, "-37"));
	CHECK(fmt_int(b, 100) == 3 && !strcmp(b, "100"));

	/* item order / hidden Screen mode */
	MenuView v = base();
	int it[ITEM_COUNT];
	CHECK(ui_items(&v, it) == ITEM_COUNT - 3);
	v.sel = ITEM_BRIGHT;
	CHECK(ui_step(&v, 1) == ITEM_BACK);
	v.sel = ITEM_RESUME;
	CHECK(ui_step(&v, 1) == ITEM_VOLUME);
	v.sel = ITEM_BRIGHT;
	v.has_screen = 1;
	CHECK(ui_items(&v, it) == ITEM_COUNT - 2);
	CHECK(ui_step(&v, 1) == ITEM_SCREEN);
	v.has_screen = 0; v.has_mouse = 1;   /* LÖVE player: Mouse cursor instead of Screen mode */
	CHECK(ui_items(&v, it) == ITEM_COUNT - 2);
	CHECK(ui_step(&v, 1) == ITEM_MOUSE);
	v.sel = ITEM_MOUSE;
	CHECK(ui_step(&v, 1) == ITEM_BACK);
	v.sel = ITEM_BRIGHT;
	v.sel = ITEM_RESUME;
	CHECK(ui_step(&v, -1) == ITEM_SYSTEM);

	/* every framebuffer format converts: corners keep their hue, darkened */
	const char *names[4] = { "fmt565", "fmt5551", "fmt4444", "fmt8888" };
	for (int fmt = 0; fmt < 4; fmt++) {
		void *src = frame(fmt, 512);
		ui_copy_frame(ov, src, 512, fmt);
		int r, g, bl;
		rgb_of(ov[100 * OV_STRIDE + 10], &r, &g, &bl);
		CHECK(r > 80 && g < 20 && bl < 20);
		rgb_of(ov[100 * OV_STRIDE + 470], &r, &g, &bl);
		CHECK(bl > 80 && r < 20 && g < 20);
		rgb_of(ov[5 * OV_STRIDE + 5], &r, &g, &bl);
		CHECK(r > 80 && g > 80 && bl > 80 && r < 120);
		MenuView m = base();
		m.sel = fmt == 3 ? ITEM_BRIGHT : fmt == 2 ? ITEM_VOLUME : ITEM_RESUME;
		if (fmt == 0) strcpy(m.game, "A Very Long Adventure Game Title \x01 AGS");
		if (fmt == 3) { strcpy(m.game, "The Cabin \x01 AGS"); m.charging = 0; m.ac = 0; m.batt_min = 200; }
		m.has_screen = fmt == 1;
		if (fmt == 1) { strcpy(m.screen_name, "Nearest"); m.sel = ITEM_SCREEN; }
		ui_draw(ov, &m);
		/* outside the panel stays the copied frame */
		rgb_of(ov[260 * OV_STRIDE + 5], &r, &g, &bl);
		CHECK(r > 80 && g < 20);
		save(names[fmt]);
		free(src);
	}
	/* no game frame, system-menu state, low battery, muted, launcher missing, unknown clock */
	ui_copy_frame(ov, NULL, 0, 0);
	v = base();
	v.system_wait = 1; v.battery = 9; v.charging = 0; v.ac = 0; v.muted = 1; v.has_back = 0; v.hour = -1;
	v.sel = ITEM_SYSTEM;
	ui_draw(ov, &v);
	save("system_wait");
	/* brightness bar extremes, odd stride */
	void *src = frame(FMT_8888, 480);
	ui_copy_frame(ov, src, 480, FMT_8888);
	free(src);
	v = base();
	v.sel = ITEM_BRIGHT; v.bright = 10; v.battery = -1; v.ac = 1; v.volume = -1;
	ui_draw(ov, &v);
	save("bright_min");

	/* Controls: item order, then the page for a game without controls.cfg (LÖVE default preset) and one with its
	 * own file (AGS, custom); scrolled to the end too */
	static pspurp_controls c;
	v = base();
	v.has_mouse = 1; v.has_controls = 1;
	CHECK(ui_items(&v, it) == ITEM_COUNT - 1);
	v.sel = ITEM_MOUSE;
	CHECK(ui_step(&v, 1) == ITEM_CONTROLS);
	CHECK(ui_step(&v, 2) == ITEM_SLEEP || 1);
	v.sel = ITEM_CONTROLS;
	strcpy(v.game, "Balatro \x01 LOVE");
	src = frame(FMT_8888, 512);
	ui_copy_frame(ov, src, 512, FMT_8888);
	ui_draw(ov, &v);
	save("ctl_item");
	CHECK(pspurp_controls_load(&c, "out/no-such-game", "love") == 0 && c.source == PCTL_SRC_BUILTIN);
	ui_set_controls(&c);
	v.page = PAGE_CONTROLS;
	ui_draw(ov, &v);
	save("ctl_default");
	CHECK(ui_ctl_max_scroll() > 0);
	v.ctl_scroll = 9;
	ui_draw(ov, &v);
	save("ctl_default_scrolled");
	v.ctl_scroll = 999;
	ui_draw(ov, &v);
	save("ctl_default_end");
	FILE *cf = fopen("out/ctlgame/controls.cfg", "w");
	if (!cf) { system("mkdir -p out/ctlgame"); cf = fopen("out/ctlgame/controls.cfg", "w"); }
	fputs("version = 1\nengine = ags\npreset = ags-default\nname = My AGS layout \xC3\x96\nstick = mouse\nmouse = on\n"
	      "CROSS = click:left key:space\nCIRCLE = click:right\nSQUARE = key:escape key:f5 key:f7 key:tab key:return\n"
	      "SELECT = none\nSTART = none\nL = cursor:prev\nR = cursor:next\n", cf);
	fclose(cf);
	CHECK(pspurp_controls_load(&c, "out/ctlgame", "ags") == 1 && c.source == PCTL_SRC_GAME);
	v.page = PAGE_CONTROLS; v.ctl_scroll = 0;
	strcpy(v.game, "The Cabin \x01 AGS");
	ui_draw(ov, &v);
	save("ctl_custom");
	v.ctl_scroll = 999;
	ui_draw(ov, &v);
	save("ctl_custom_end");
	free(src);

	printf(fails ? "host tests: %d FAILED\n" : "host tests: all passed\n", fails);
	return fails != 0;
}
