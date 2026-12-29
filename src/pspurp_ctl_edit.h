/* PSPURP controls editor model: the Controls page of the HOME menu (in-game) and of the launcher (game details).
 * Canonical copy: pspurp-launcher/src/pspurp_ctl_edit.{c,h}; identical copy in pspurp-menu/src. Keep them identical.
 * Pure C, no PSP calls, no libc, no big stack buffers (the menu is a kernel module with a small stack): the caller
 * reads the card files into a CtlEdit (presets.cfg, actions-<engine>.txt; ce_set_auto / ce_set_seen / ce_set_used / ce_set_rmp
 * for the game's files), ce_init, feeds key presses to ce_key, draws from the state, and writes controls.cfg
 * (pspurp_controls_format), presets.cfg (e->presets when e->saved_preset) and the .rmp files (ce_rmp_text) with
 * pspurp_controls_write_file. The menu keeps its CtlEdit in the overlay allocation, the launcher in a static. */
#ifndef PSPURP_CTL_EDIT_H
#define PSPURP_CTL_EDIT_H

#include "pspurp_controls.h"

#define CE_PRESETS_MAX 20480     /* card presets.cfg + room for one appended section */
#define CE_ACTIONS_MAX 6144      /* actions-<engine>.txt */
#define CE_MAX_ACTS 200
#define CE_MAX_PRESETS 32
#define CE_MAX_SEEN 12
#define CE_SEEN_RAW 24
#define CE_MAX_USED 24
#define CE_MAX_RMP 4
#define CE_OUT_MAX 4096
#define CE_LIST_VIS 11           /* list rows the page shows */
#define CE_MAX_GAME 24           /* game view rows (games/<id>/controls-game.txt + seen keys) */
#define CE_GAME_VIS 9            /* game view rows the page shows */

/* cursor: 0..PCTL_N-1 = a button on the map, then the rows below it */
enum { CE_ROW_STICK = PCTL_N, CE_ROW_PRESET, CE_ROW_SAVE, CE_ROW_RESET, CE_ROW_SYSTEM, CE_CURSORS };
enum { CE_LIST_NONE, CE_LIST_PICK, CE_LIST_SYSTEM, CE_LIST_BIND };
enum { CE_VIEW_MAP, CE_VIEW_GAME };             /* Select switches: the button map / the game's controls */
/* game rows: where they come from (bits) and whether a button sends them */
enum { CE_SRC_ITCH = 1, CE_SRC_DETECTED = 2, CE_SRC_SEEN = 4 };
enum { CE_GAME_OK, CE_GAME_PARTIAL, CE_GAME_NONE };
/* CE_LIST_BIND entries (pick[]): a button 0..PCTL_N-1, or */
#define CE_BIND_NONE (-1)
#define CE_BIND_DPAD (-2)
enum { CE_NONE, CE_CHANGED, CE_BACK };          /* ce_key results */
/* pick[] entries: -1 Nothing, -2..-25 seen entry -(2+k), -40..-63 used entry -(40+k), >= 0 action */
#define CE_PICK_NOTHING (-1)
#define CE_PICK_SEEN (-2)
#define CE_PICK_USED (-40)
/* ce_list_row tags */
enum { CE_TAG_NONE, CE_TAG_SEEN, CE_TAG_USED };

typedef struct {
	/* filled by the caller from the card (before pausing), then ce_init */
	char engine[16];
	char presets[CE_PRESETS_MAX];    /* card presets.cfg text ("" = none) */
	int presets_len, presets_full;   /* full: the file did not fit -> no "Save as new preset" */
	char actions[CE_ACTIONS_MAX];    /* actions file text, split in place by ce_init */
	int has_actions_file;
	pspurp_controls autoc;           /* games/<id>/controls-auto.cfg, filled from its preset */
	int has_auto;
	pspurp_controls basec;           /* games/<id>/controls-base.cfg: what a button controls.cfg leaves empty does
	                                  * (Godot: the game's own map, the converter's psp_map; written by the app) */
	int has_base;
	char seen_raw[CE_SEEN_RAW][25];  /* games/<id>/controls-seen.txt: bare names are keys, else whole actions */
	int n_seen_raw;
	char used_raw[CE_MAX_USED][25];  /* games/<id>/controls-used.txt: actions the game reads (app detection) */
	int n_used_raw;
	char rmp[CE_MAX_RMP][120];       /* games/<id>/controls-rmp.txt: card-relative .rmp paths */
	int n_rmp;
	/* games/<id>/controls-game.txt (ce_set_game): "<actions>\t<sources i/d/p>\t<name>\t<verb>" per line; ce_init
	 * adds the seen keys no row has (and, without the file, the used ones) */
	struct { char acts[64]; char name[24]; char verb[24]; unsigned char src; } game[CE_MAX_GAME];
	int n_game;

	/* editor state */
	pspurp_controls *c;              /* the mapping being edited */
	pspurp_controls tmp;             /* scratch (kernel threads have small stacks) */
	int n_act;
	unsigned short act_off[CE_MAX_ACTS], lab_off[CE_MAX_ACTS];
	struct { char id[40]; char name[48]; } pl[CE_MAX_PRESETS];
	int npl, pl_sel;
	int seen[CE_MAX_SEEN], n_seen;   /* seen_raw entries no button sends */
	int cur, last_btn;
	int list, list_btn, list_sel, list_scroll, list_n;
	short pick[1 + CE_MAX_SEEN + CE_MAX_USED + CE_MAX_ACTS];
	int view, g_sel, g_scroll;       /* CE_VIEW_*, the game view's cursor */
	int dirty_cfg, saved_preset, edits;
	char msg[48];                    /* one-off footer message after an action */
	int msg_err;                     /* msg is a refusal (error colour + sound) */
	char out[CE_OUT_MAX];            /* text written at close */
} CtlEdit;

/* parse the actions file (or build a small list from the engine's presets), list the presets, seen keys */
void ce_init(CtlEdit *e, pspurp_controls *c);
/* parse a "key or action per line" text (controls-seen.txt), an "action per line" text (controls-used.txt) /
 * "path per line" text (controls-rmp.txt) into e */
void ce_set_seen(CtlEdit *e, const char *text);
void ce_set_used(CtlEdit *e, const char *text);
void ce_set_rmp(CtlEdit *e, const char *text);
/* parse games/<id>/controls-auto.cfg text into e->autoc (filled from its preset; call after e->engine and
 * e->presets are set); returns e->has_auto */
int ce_set_auto(CtlEdit *e, const char *text);
/* parse games/<id>/controls-base.cfg text into e->basec (before ce_init); returns e->has_base */
int ce_set_base(CtlEdit *e, const char *text);
/* what button k sends: controls.cfg's value, or, when that leaves it empty, controls-base.cfg's ("" = neither) */
const char *ce_value(const CtlEdit *e, int k);
/* 1 when button k's value comes from controls-base.cfg (the game's own map) */
int ce_value_is_base(const CtlEdit *e, int k);
/* games/<id>/controls-game.txt (call before ce_init) */
void ce_set_game(CtlEdit *e, const char *text);
/* game view row k: its name ("Arrow keys"), the game's word ("jump", "" unknown), the buttons sending it now
 * ("Cross", "D-pad", "" none), *src CE_SRC_* bits, *state CE_GAME_*; 0 past the end */
int ce_game_row(const CtlEdit *e, int k, char *name, int nlen, char *verb, int vlen, char *btns, int blen, int *src,
                int *state);
/* how many game rows no button (or not every direction) sends */
int ce_game_unmapped(const CtlEdit *e);
/* one press (PSP_CTRL_* bits of the newly pressed buttons) -> CE_*; Select switches the view */
int ce_key(CtlEdit *e, unsigned pressed);
/* list rows: label of entry k, *current 1 if it is (part of) the button's current value, *tag CE_TAG_SEEN (the game
 * polled it while playing, no button sends it) / CE_TAG_USED (detection says the game reads it); 0 past the end */
int ce_list_row(const CtlEdit *e, int k, char *out, int len, int *current, int *tag);
/* label of seen entry k (0..n_seen-1: the ones no button sends), for a "Game also uses" line */
void ce_seen_text(const CtlEdit *e, int k, char *out, int len);
/* label of an action string ("key:space" -> the actions file label, else the short built-in one) */
void ce_action_text(const CtlEdit *e, const char *act, char *out, int len);
/* RetroArch remap text for the mapping (the PC app's rmp_text, byte for byte); returns the length */
int ce_rmp_text(const pspurp_controls *c, char *out, int len);
/* display label of a stick mode ("dpad" -> "D-pad", "" -> "Default"; unknown values as written) */
const char *ce_stick_label(const char *mode);

#endif
