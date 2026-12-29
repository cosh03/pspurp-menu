/* PSPURP menu: drawing (no PSP calls here, so tests/host_render.c can build it natively).
 * The overlay surface is always RGB565 (PSP pixel format 0: red in the low 5 bits), 512 pixels per row. */
#ifndef PSPURP_MENU_UI_H
#define PSPURP_MENU_UI_H

#include <stdint.h>
#include "pspurp_ctl_edit.h"

/* a middle dot in MenuView text */
#define UI_DOT '\x01'
/* button symbols in footer hints (drawn in the accent colour, as the launcher's icon hints):
 * Cross, Circle, the d-pad's Left/Right pair; strings: "\x02 set   \x03 back" (a space after each) */
#define UI_CROSS '\x02'
#define UI_CIRCLE '\x03'
#define UI_LR '\x04'

#define SCR_W 480
#define SCR_H 272
#define OV_STRIDE 512

/* PSP display pixel formats (PspDisplayPixelFormats) */
enum { FMT_565 = 0, FMT_5551 = 1, FMT_4444 = 2, FMT_8888 = 3 };

/* menu items; ITEM_SCREEN and ITEM_TEXT only show for our AGS player, ITEM_MOUSE for our LÖVE player, ITEM_CONTROLS
 * for any of our players (the in-game controls editor) */
enum { ITEM_RESUME, ITEM_VOLUME, ITEM_BRIGHT, ITEM_SCREEN, ITEM_TEXT, ITEM_MOUSE, ITEM_CONTROLS, ITEM_BACK, ITEM_SLEEP, ITEM_SYSTEM,
       ITEM_COUNT };
/* pages */
enum { PAGE_MAIN, PAGE_CONTROLS };

typedef struct {
	int hour, minute;        /* -1 = unknown */
	int battery;             /* 0..100, -1 = no battery / unknown */
	int charging, ac;
	int volume, volume_max;  /* -1 = unknown */
	int muted;
	char game[48];           /* "The Cabin - AGS" under the title ("" = none) */
	int batt_min;            /* battery time left in minutes, -1 = unknown */
	int bright, bright_min, bright_max;  /* bright -1 = unknown */
	int sel;                 /* selected item (ITEM_*) */
	int has_screen;          /* show "Screen mode" */
	int has_mouse;           /* show "Mouse cursor" (LÖVE / Ren'Py player) */
	int mouse_on;            /* its state, from the player's <engine>-mouse.txt */
	int system_wait;         /* "press HOME for the system menu" state */
	int has_back;            /* launcher found */
	char screen_name[16];    /* current AGS screen mode ("" = unknown) */
	int has_text;            /* show "Text size" (players that read <game>/display.cfg text_scale) */
	int text_scale;          /* index into ui_text_scales */
	int has_controls;        /* show "Controls" (ui_set_controls was given the mapping) */
	int page;                /* PAGE_* */
	int ctl_rev;             /* Controls page: bumped on every editor change (redraw) */
} MenuView;

/* the mapping the Controls page lists (a pspurp_controls *, NULL = none); kept by pointer, read at draw time */
void ui_set_controls(const void *controls);
/* the Controls page editor (NULL = none); kept by pointer, read at draw time */
void ui_set_editor(const CtlEdit *e);

/* text size values for display.cfg [display] text_scale, and their labels */
#define UI_TEXT_SCALES 5
extern const char *const ui_text_scales[UI_TEXT_SCALES];
extern const char *const ui_text_scale_names[UI_TEXT_SCALES];

/* the visible items in order, returns their count */
int ui_items(const MenuView *v, int out[ITEM_COUNT]);
/* step the selection by dir (+1/-1), skipping hidden items */
int ui_step(const MenuView *v, int dir);

/* copy the game's frame (any format, any stride >= 480) into the 565 overlay, darkened.
 * src NULL = no game frame (fill dark). */
void ui_copy_frame(uint16_t *dst, const void *src, int src_stride, int src_fmt);
/* the panel rectangle (border included) */
#define PANEL_X 86
#define PANEL_Y 26
#define PANEL_W 308
#define PANEL_H 220
#define PANEL_BYTES (PANEL_W * PANEL_H * 2)

/* draw the panel into a PANEL_W x PANEL_H scratch buffer, then copy it onto the overlay in one pass (drawing
 * straight onto the shown overlay lets the display catch a half-drawn panel = flicker) */
void ui_draw_panel(uint16_t *panel, const MenuView *v);
void ui_blit_panel(uint16_t *ov, const uint16_t *panel);
/* draw the panel (only the panel area is touched) */
void ui_draw(uint16_t *dst, const MenuView *v);

/* config text "brightness=42\n..." -> value of key, or def */
int cfg_get_int(const char *text, const char *key, int def);
/* format a small int into buf (no libc printf in the kernel build); returns chars written */
int fmt_int(char *buf, int v);

#endif
