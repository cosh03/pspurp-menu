/* PSPURP controls editor model, see pspurp_ctl_edit.h. Pure C, no libc. Canonical copy in pspurp-launcher. */
#include "pspurp_ctl_edit.h"

#define B_SELECT 0x1
#define B_UP 0x10
#define B_RIGHT 0x20
#define B_DOWN 0x40
#define B_LEFT 0x80
#define B_L 0x100
#define B_R 0x200
#define B_CIRCLE 0x2000
#define B_CROSS 0x4000

static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }
static int cat(char *o, int pos, int len, const char *s) {
	while (*s && pos < len - 1) o[pos++] = *s++;
	if (len > 0) o[pos] = 0;
	return pos;
}
static int cat_int(char *o, int pos, int len, int v) {
	char t[12];
	int n = 0;
	do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v && n < 11);
	while (n && pos < len - 1) o[pos++] = t[--n];
	if (len > 0) o[pos] = 0;
	return pos;
}

/* the game view (defined below with the keys) */
static void build_game(CtlEdit *e);
static unsigned row_buttons(const CtlEdit *e, const char *acts);

/* ------------------------------------------------------------------ actions */
static void add_action(CtlEdit *e, int *pos, const char *act, const char *label) {
	int need = slen(act) + slen(label) + 2;
	if (e->n_act >= CE_MAX_ACTS || *pos + need > CE_ACTIONS_MAX) return;
	for (int i = 0; i < e->n_act; i++) if (pctl_streq(e->actions + e->act_off[i], act)) return;
	e->act_off[e->n_act] = (unsigned short)*pos;
	*pos = cat(e->actions, *pos, CE_ACTIONS_MAX, act) + 1;
	e->lab_off[e->n_act++] = (unsigned short)*pos;
	*pos = cat(e->actions, *pos, CE_ACTIONS_MAX, label) + 1;
}

/* "<action>\t<label>" lines, '#' comments, split in place */
static void parse_actions(CtlEdit *e) {
	char *p = e->actions;
	while (*p && e->n_act < CE_MAX_ACTS) {
		char *ls = p, *tab = 0;
		while (*p && *p != '\n') { if (*p == '\t' && !tab) tab = p; p++; }
		char *le = p;
		if (*p) p++;
		while (le > ls && (le[-1] == '\r' || le[-1] == ' ')) le--;
		*le = 0;
		while (*ls == ' ') ls++;
		if (!*ls || *ls == '#') continue;
		char *lab = ls;
		if (tab && tab < le) { *tab = 0; lab = tab + 1; while (*lab == ' ' || *lab == '\t') lab++; }
		if (!*lab) lab = ls;
		e->act_off[e->n_act] = (unsigned short)(ls - e->actions);
		e->lab_off[e->n_act++] = (unsigned short)(lab - e->actions);
	}
}

/* no actions file: every action the engine's presets use (built-in and card), with the built-in labels */
static void fallback_actions(CtlEdit *e) {
	int pos = 0;
	e->actions[0] = 0;
	for (int k = 0; k < e->npl; k++) {
		pspurp_controls_clear(&e->tmp);
		if (!pspurp_controls_fill(&e->tmp, e->pl[k].id, e->presets[0] ? e->presets : 0)) continue;
		for (int i = 0; i < PCTL_N; i++) {
			const char *v = e->tmp.act[i];
			pspurp_action a;
			while (pspurp_action_next(&v, &a)) {
				char act[56], lab[48];
				if (pctl_strieq(a.kind, "none")) continue;
				int n = cat(act, 0, sizeof act, a.kind);
				if (a.arg[0]) { n = cat(act, n, sizeof act, ":"); cat(act, n, sizeof act, a.arg); }
				pspurp_action_label(&a, lab, sizeof lab);
				add_action(e, &pos, act, lab);
			}
		}
	}
}

void ce_action_text(const CtlEdit *e, const char *act, char *out, int len) {
	const char *s = act;
	pspurp_action a;
	if (*s == '~') s++;
	for (int i = 0; i < e->n_act; i++)
		if (pctl_strieq(e->actions + e->act_off[i], s)) { pctl_copy(out, e->actions + e->lab_off[i], len); return; }
	if (pspurp_action_next(&act, &a)) pspurp_action_label(&a, out, len);
	else pctl_copy(out, "-", len);
}

/* ------------------------------------------------------------------ presets of this engine */
static void add_presets(CtlEdit *e, const char *text) {
	const char *p = text;
	while (p && *p) {
		const char *ls = p;
		while (*p && *p != '\n') p++;
		if (*p) p++;
		while (*ls == ' ' || *ls == '\t') ls++;
		if (*ls != '[') continue;
		char id[40];
		int n = 0;
		ls++;
		while (*ls && *ls != ']' && *ls != '\n' && n < (int)sizeof id - 1) id[n++] = *ls++;
		id[n] = 0;
		if (!n) continue;
		pspurp_controls_clear(&e->tmp);
		pspurp_controls_parse(&e->tmp, text, id);
		if (!pctl_strieq(e->tmp.engine, e->engine)) continue;
		int k = 0;
		while (k < e->npl && !pctl_streq(e->pl[k].id, id)) k++;
		if (k == e->npl) {
			if (e->npl >= CE_MAX_PRESETS) continue;
			e->npl++;
		}
		pctl_copy(e->pl[k].id, id, sizeof e->pl[k].id);
		pctl_copy(e->pl[k].name, e->tmp.name[0] ? e->tmp.name : id, sizeof e->pl[k].name);
	}
}

static void sync_pl_sel(CtlEdit *e) {
	for (int k = 0; k < e->npl; k++) if (pctl_streq(e->pl[k].id, e->c->preset)) { e->pl_sel = k; return; }
}

/* ------------------------------------------------------------------ keys the game polled that no button sends */
int ce_value_is_base(const CtlEdit *e, int k) {
	return k >= 0 && k < PCTL_N && !e->c->act[k][0] && e->has_base && e->basec.act[k][0];
}

const char *ce_value(const CtlEdit *e, int k) {
	return ce_value_is_base(e, k) ? e->basec.act[k] : e->c->act[k];
}

static int sends(const CtlEdit *e, const char *kind, const char *arg) {
	for (int i = 0; i < PCTL_N; i++)
		if (pspurp_action_has(ce_value(e, i), kind, arg) || pspurp_action_has(e->c->mouse_act[i], kind, arg)) return 1;
	return 0;
}

/* a seen / used line as an action: a bare name is a key (LOVE writes "j"), else the whole action ("tic:a") */
static void raw_act(const char *raw, char *act, int len) {
	int colon = 0;
	for (const char *p = raw; *p; p++) colon |= *p == ':';
	if (colon) pctl_copy(act, raw, len);
	else cat(act, cat(act, 0, len, "key:"), len, raw);
}

static int sends_act(const CtlEdit *e, const char *act) {
	pspurp_action a;
	if (!pspurp_action_next(&act, &a)) return 0;
	return sends(e, a.kind, a.arg[0] ? a.arg : 0);
}

static void compute_seen(CtlEdit *e) {
	e->n_seen = 0;
	for (int k = 0; k < e->n_seen_raw && e->n_seen < CE_MAX_SEEN; k++) {
		char act[40];
		raw_act(e->seen_raw[k], act, sizeof act);
		if (!sends_act(e, act)) e->seen[e->n_seen++] = k;
	}
}

/* one entry per line ('#' comments, at most 24 characters, lower-cased, no duplicates) */
static int parse_lines(const char *t, char (*out)[25], int max) {
	int n_out = 0;
	while (t && *t && n_out < max) {
		const char *ls = t;
		while (*t && *t != '\n') t++;
		const char *le = t;
		if (*t) t++;
		while (ls < le && (*ls == ' ' || *ls == '\t')) ls++;
		while (le > ls && (le[-1] == '\r' || le[-1] == ' ' || le[-1] == '\t')) le--;
		if (ls == le || *ls == '#' || le - ls > 24) continue;
		char *k = out[n_out];
		int n = 0;
		while (ls < le) { char ch = *ls++; k[n++] = ch >= 'A' && ch <= 'Z' ? (char)(ch + 32) : ch; }
		k[n] = 0;
		int dup = 0;
		for (int j = 0; j < n_out; j++) dup |= pctl_streq(out[j], k);
		if (!dup) n_out++;
	}
	return n_out;
}

void ce_set_seen(CtlEdit *e, const char *t) { e->n_seen_raw = parse_lines(t, e->seen_raw, CE_SEEN_RAW); }
void ce_set_used(CtlEdit *e, const char *t) { e->n_used_raw = parse_lines(t, e->used_raw, CE_MAX_USED); }

void ce_seen_text(const CtlEdit *e, int k, char *out, int len) {
	char act[40];
	if (k < 0 || k >= e->n_seen) { pctl_copy(out, "-", len); return; }
	raw_act(e->seen_raw[e->seen[k]], act, sizeof act);
	ce_action_text(e, act, out, len);
}

void ce_set_rmp(CtlEdit *e, const char *t) {
	e->n_rmp = 0;
	while (t && *t && e->n_rmp < CE_MAX_RMP) {
		const char *ls = t;
		while (*t && *t != '\n') t++;
		const char *le = t;
		if (*t) t++;
		while (ls < le && (*ls == ' ' || *ls == '\t' || *ls == '/')) ls++;
		while (le > ls && (le[-1] == '\r' || le[-1] == ' ' || le[-1] == '\t')) le--;
		if (ls == le || *ls == '#' || le - ls >= (int)sizeof e->rmp[0]) continue;
		int n = 0;
		while (ls < le) e->rmp[e->n_rmp][n++] = *ls++;
		e->rmp[e->n_rmp++][n] = 0;
	}
}

int ce_set_auto(CtlEdit *e, const char *text) {
	pspurp_controls *a = &e->autoc;
	pspurp_controls_clear(a);
	e->has_auto = 0;
	if (!text || pspurp_controls_parse(a, text, 0) <= 0) return 0;
	e->has_auto = 1;
	a->source = PCTL_SRC_GAME;
	if (!a->engine[0]) pctl_copy(a->engine, e->engine, sizeof a->engine);
	if (a->preset[0]) pspurp_controls_fill(a, a->preset, e->presets[0] ? e->presets : 0);
	return 1;
}

int ce_set_base(CtlEdit *e, const char *text) {
	pspurp_controls *b = &e->basec;
	pspurp_controls_clear(b);
	e->has_base = 0;
	if (!text || pspurp_controls_parse(b, text, 0) <= 0) return 0;
	for (int k = 0; k < PCTL_N; k++) if (b->act[k][0]) e->has_base = 1;
	return e->has_base;
}

void ce_init(CtlEdit *e, pspurp_controls *c) {
	e->c = c;
	if (!e->engine[0]) pctl_copy(e->engine, c->engine, sizeof e->engine);
	e->npl = 0;
	add_presets(e, pspurp_controls_builtin());
	add_presets(e, e->presets);
	e->n_act = 0;
	if (e->has_actions_file) parse_actions(e);
	if (!e->n_act) fallback_actions(e);
	sync_pl_sel(e);
	compute_seen(e);
	build_game(e);
	e->cur = e->last_btn = PCTL_CROSS;
	e->list = CE_LIST_NONE;
}

/* ------------------------------------------------------------------ changes */
static void changed(CtlEdit *e) {
	e->dirty_cfg = 1;
	e->edits++;
	e->c->source = PCTL_SRC_GAME;
	if (!e->c->engine[0]) pctl_copy(e->c->engine, e->engine, sizeof e->c->engine);
	compute_seen(e);
}

static void apply_preset(CtlEdit *e, const char *id) {
	pspurp_controls *c = e->c;
	pspurp_controls_clear(c);
	pspurp_controls_fill(c, id, e->presets[0] ? e->presets : 0);
	pctl_copy(c->preset, id, sizeof c->preset);
	changed(e);
}

static const char *const stick_modes[] = { "dpad", "mouse", "analog", "off" };
static const char *const stick_labels[] = { "D-pad", "Mouse", "Analog", "Off" };
const char *ce_stick_label(const char *mode) {
	if (!mode || !mode[0]) return "Default";
	for (int i = 0; i < 4; i++) if (pctl_strieq(mode, stick_modes[i])) return stick_labels[i];
	return mode;
}
static void cycle_stick(CtlEdit *e, int dir) {
	int k = -1;
	for (int i = 0; i < 4; i++) if (pctl_strieq(e->c->stick, stick_modes[i])) k = i;
	k = k < 0 ? (dir > 0 ? 0 : 3) : (k + dir + 4) % 4;
	pctl_copy(e->c->stick, stick_modes[k], sizeof e->c->stick);
	changed(e);
}

static int has_section(const char *t, const char *id) {
	int n = slen(id);
	for (const char *p = t; *p; p++) {
		if (*p != '[' || (p != t && p[-1] != '\n')) continue;
		int i = 0;
		while (i < n && p[1 + i] == id[i]) i++;
		if (i == n && p[1 + n] == ']') return 1;
	}
	return 0;
}

static void save_preset(CtlEdit *e) {
	char id[24], name[24];
	int n = 1;
	for (; n < 1000; n++) {
		int k = cat(id, 0, sizeof id, "user-psp-");
		cat_int(id, k, sizeof id, n);
		if (!has_section(e->presets, id)) break;
	}
	cat_int(name, cat(name, 0, sizeof name, "My preset "), sizeof name, n);
	if (e->presets_full) { pctl_copy(e->msg, "No room for more presets", sizeof e->msg); e->msg_err = 1; return; }
	pspurp_controls *c = e->c;
	char old_name[64];
	pctl_copy(old_name, c->name, sizeof old_name);
	pctl_copy(c->name, name, sizeof c->name);
	if (!c->engine[0]) pctl_copy(c->engine, e->engine, sizeof c->engine);
	int len = pspurp_controls_format(c, id, e->out, CE_OUT_MAX);
	int pos = e->presets_len;
	int sep = pos > 0 && e->presets[pos - 1] != '\n' ? 2 : pos > 0 ? 1 : 0;
	if (len < 0 || pos + sep + len >= CE_PRESETS_MAX - 1) {
		pctl_copy(c->name, old_name, sizeof c->name);
		pctl_copy(e->msg, "No room for more presets", sizeof e->msg);
		e->msg_err = 1;
		return;
	}
	if (sep == 2) e->presets[pos++] = '\n';
	if (sep) e->presets[pos++] = '\n';
	for (int i = 0; i < len; i++) e->presets[pos++] = e->out[i];
	e->presets[pos] = 0;
	e->presets_len = pos;
	pctl_copy(c->preset, id, sizeof c->preset);
	if (e->npl < CE_MAX_PRESETS) {
		pctl_copy(e->pl[e->npl].id, id, sizeof e->pl[0].id);
		pctl_copy(e->pl[e->npl].name, name, sizeof e->pl[0].name);
		e->npl++;
	}
	sync_pl_sel(e);
	e->saved_preset = 1;
	changed(e);
	cat(e->msg, cat(e->msg, 0, sizeof e->msg, "Saved as "), sizeof e->msg, name);
}

static void reset(CtlEdit *e) {
	if (e->has_auto) {
		*e->c = e->autoc;
		changed(e);
		pctl_copy(e->msg, "Back to the Auto mapping", sizeof e->msg);
	} else {
		const char *id = pspurp_controls_default_preset(e->engine);
		if (!id) return;
		apply_preset(e, id);
		pctl_copy(e->msg, "Back to the default preset", sizeof e->msg);
	}
	sync_pl_sel(e);
}

/* ------------------------------------------------------------------ lists */
static void entry_act(const CtlEdit *e, int k, char *act, int len) {
	int v = e->pick[k];
	if (v == CE_PICK_NOTHING) pctl_copy(act, "none", len);
	else if (v <= CE_PICK_USED) raw_act(e->used_raw[CE_PICK_USED - v], act, len);
	else if (v <= CE_PICK_SEEN) raw_act(e->seen_raw[CE_PICK_SEEN - v], act, len);
	else pctl_copy(act, e->actions + e->act_off[v], len);
}

static int value_has(const char *value, const char *act) {
	pspurp_action a;
	if (pctl_strieq(act, "none")) return pctl_strieq(value, "none");
	if (!pspurp_action_next(&act, &a)) return 0;
	return pspurp_action_has(value, a.kind, a.arg[0] ? a.arg : 0);
}

/* the entry's action is already in pick[0..n) */
static int picked(const CtlEdit *e, int n, const char *act) {
	char b[64];
	for (int j = 1; j < n; j++) {
		entry_act(e, j, b, sizeof b);
		if (pctl_strieq(b, act)) return 1;
	}
	return 0;
}

/* Nothing, the seen entries no button sends, the used ones, then every other action of the actions file */
static void open_pick(CtlEdit *e, int btn) {
	int n = 0;
	char act[40];
	e->pick[n++] = CE_PICK_NOTHING;
	for (int k = 0; k < e->n_seen; k++) e->pick[n++] = (short)(CE_PICK_SEEN - e->seen[k]);
	for (int k = 0; k < e->n_used_raw; k++) {
		raw_act(e->used_raw[k], act, sizeof act);
		if (!picked(e, n, act)) e->pick[n++] = (short)(CE_PICK_USED - k);
	}
	int fixed = n;
	for (int i = 0; i < e->n_act; i++)
		if (fixed == 1 || !picked(e, fixed, e->actions + e->act_off[i])) e->pick[n++] = (short)i;
	e->list = CE_LIST_PICK;
	e->list_btn = btn;
	e->list_n = n;
	e->list_sel = 0;
	for (int k = 0; k < n; k++) {
		char act[64];
		entry_act(e, k, act, sizeof act);
		if (value_has(ce_value(e, btn), act)) { e->list_sel = k; break; }
	}
	e->list_scroll = e->list_sel > CE_LIST_VIS / 2 ? e->list_sel - CE_LIST_VIS / 2 : 0;
}

static void open_system(CtlEdit *e) {
	int n = 0;
	while (pspurp_controls_system(e->engine, n)) n++;
	e->list = CE_LIST_SYSTEM;
	e->list_n = n;
	e->list_sel = e->list_scroll = 0;
}

int ce_list_row(const CtlEdit *e, int k, char *out, int len, int *current, int *tag) {
	*current = *tag = 0;
	if (k < 0 || k >= e->list_n) return 0;
	if (e->list == CE_LIST_SYSTEM) {
		pctl_copy(out, pspurp_controls_system(e->engine, k), len);
		return 1;
	}
	if (e->list == CE_LIST_BIND) {
		int t = e->pick[k];
		if (t == CE_BIND_NONE) { pctl_copy(out, "No button", len); return 1; }
		if (t == CE_BIND_DPAD) {
			unsigned m = row_buttons(e, e->game[e->g_sel].acts), dp = (1u << PCTL_UP) | (1u << PCTL_DOWN) | (1u << PCTL_LEFT) | (1u << PCTL_RIGHT);
			*current = (m & dp) == dp;
			pctl_copy(out, "D-pad (all four)", len);
			return 1;
		}
		char v[80];
		*current = (row_buttons(e, e->game[e->g_sel].acts) >> t) & 1;
		int pos = cat(out, cat(out, 0, len, pspurp_ctl_glyphs[t]), len, ": ");
		const char *val = ce_value(e, t), *p = val;
		pspurp_action a;
		int n = 0;
		while (pspurp_action_next(&p, &a)) n++;
		if (!val[0]) pctl_copy(v, "(default)", sizeof v);
		else if (pctl_strieq(val, "none")) pctl_copy(v, "Nothing", sizeof v);
		else if (n == 1) ce_action_text(e, val, v, sizeof v);
		else pspurp_controls_label(val, v, sizeof v);
		cat(out, pos, len, v);
		return 1;
	}
	char act[64];
	entry_act(e, k, act, sizeof act);
	*current = value_has(ce_value(e, e->list_btn), act);
	*tag = e->pick[k] <= CE_PICK_USED ? CE_TAG_USED : e->pick[k] <= CE_PICK_SEEN ? CE_TAG_SEEN : CE_TAG_NONE;
	if (e->pick[k] == CE_PICK_NOTHING) pctl_copy(out, "Nothing", len);
	else ce_action_text(e, act, out, len);
	return 1;
}

/* ------------------------------------------------------------------ the game's controls (Select view) */
/* the n-th space-separated action of a row ("" past the end) */
static int row_act(const char *acts, int n, char *out, int len) {
	const char *p = acts;
	for (;;) {
		while (*p == ' ') p++;
		if (!*p) { out[0] = 0; return 0; }
		const char *s = p;
		while (*p && *p != ' ') p++;
		if (n-- == 0) {
			int k = 0;
			while (s < p && k < len - 1) out[k++] = *s++;
			out[k] = 0;
			return 1;
		}
	}
}

static int row_has(const char *acts, const char *act) {
	char b[40];
	for (int i = 0; row_act(acts, i, b, sizeof b); i++) if (pctl_strieq(b, act)) return 1;
	return 0;
}

/* 0 up, 1 down, 2 left, 3 right (W/A/S/D only in a row with all four), -1 not a direction */
static int dir_of(const char *act, const char *acts) {
	static const char *const d[4] = { "up", "down", "left", "right" };
	const char *arg = act;
	int key = act[0] == 'k' && act[1] == 'e' && act[2] == 'y' && act[3] == ':';
	if (*arg == '~') arg++;
	while (*arg && *arg != ':') arg++;
	if (!*arg) return -1;
	arg++;
	if (arg[0] == 'd' && arg[1] == 'p') arg += 2;
	for (int i = 0; i < 4; i++) if (pctl_strieq(arg, d[i])) return i;
	if (key && arg[0] && !arg[1] && row_has(acts, "key:w") && row_has(acts, "key:a") && row_has(acts, "key:s")
	    && row_has(acts, "key:d")) {
		static const char wasd[4] = { 'w', 's', 'a', 'd' };
		for (int i = 0; i < 4; i++) if (arg[0] == wasd[i]) return i;
	}
	return -1;
}

static int row_directional(const char *acts) {
	char b[40];
	int seen = 0;
	for (int i = 0; row_act(acts, i, b, sizeof b); i++) { int d = dir_of(b, acts); if (d >= 0) seen |= 1 << d; }
	return seen == 15;
}

/* buttons (bit i = act[i], bit 16+i = mouse_act[i]) sending any action of the row */
static unsigned row_buttons(const CtlEdit *e, const char *acts) {
	char b[40];
	unsigned m = 0;
	for (int i = 0; row_act(acts, i, b, sizeof b); i++) {
		const char *s = b;
		pspurp_action a;
		if (!pspurp_action_next(&s, &a)) continue;
		for (int k = 0; k < PCTL_N; k++) {
			if (pspurp_action_has(ce_value(e, k), a.kind, a.arg[0] ? a.arg : 0)) m |= 1u << k;
			if (pspurp_action_has(e->c->mouse_act[k], a.kind, a.arg[0] ? a.arg : 0)) m |= 1u << (16 + k);
		}
	}
	return m;
}

static int row_state(const CtlEdit *e, const char *acts) {
	char b[40];
	int need = 0, have = 0;
	for (int i = 0; row_act(acts, i, b, sizeof b); i++) {
		int d = dir_of(b, acts), slot = 1 << (d >= 0 ? d : 4);
		need |= slot;
		if (sends_act(e, b)) have |= slot;
	}
	return have == need ? CE_GAME_OK : have ? CE_GAME_PARTIAL : CE_GAME_NONE;
}

/* "<actions>\t<sources>\t<name>\t<verb>" lines */
void ce_set_game(CtlEdit *e, const char *t) {
	e->n_game = 0;
	while (t && *t && e->n_game < CE_MAX_GAME) {
		const char *ls = t;
		while (*t && *t != '\n') t++;
		const char *le = t;
		if (*t) t++;
		while (le > ls && (le[-1] == '\r' || le[-1] == ' ')) le--;
		if (ls == le || *ls == '#') continue;
		char *field[4];
		int size[4];
		field[0] = e->game[e->n_game].acts; size[0] = sizeof e->game[0].acts;
		char src[8];
		field[1] = src; size[1] = sizeof src;
		field[2] = e->game[e->n_game].name; size[2] = sizeof e->game[0].name;
		field[3] = e->game[e->n_game].verb; size[3] = sizeof e->game[0].verb;
		for (int f = 0; f < 4; f++) {
			int n = 0;
			while (ls < le && *ls != '\t') { if (n < size[f] - 1) field[f][n++] = *ls; ls++; }
			field[f][n] = 0;
			if (ls < le) ls++;
		}
		if (!e->game[e->n_game].acts[0]) continue;
		unsigned char bits = 0;
		for (const char *p = src; *p; p++) bits |= *p == 'i' ? CE_SRC_ITCH : *p == 'd' ? CE_SRC_DETECTED : *p == 'p' ? CE_SRC_SEEN : 0;
		e->game[e->n_game].src = bits ? bits : CE_SRC_DETECTED;
		if (!e->game[e->n_game].name[0]) pctl_copy(e->game[e->n_game].name, e->game[e->n_game].acts, sizeof e->game[0].name);
		e->n_game++;
	}
}

/* a seen / used entry no row has becomes a row of its own */
static void game_add_raw(CtlEdit *e, const char *raw, unsigned char src) {
	char act[40];
	raw_act(raw, act, sizeof act);
	for (int k = 0; k < e->n_game; k++)
		if (row_has(e->game[k].acts, act)) { e->game[k].src |= src; return; }
	if (e->n_game >= CE_MAX_GAME) return;
	pctl_copy(e->game[e->n_game].acts, act, sizeof e->game[0].acts);
	ce_action_text(e, act, e->game[e->n_game].name, sizeof e->game[0].name);
	e->game[e->n_game].verb[0] = 0;
	e->game[e->n_game].src = src;
	e->n_game++;
}

static void build_game(CtlEdit *e) {
	if (!e->n_game)
		for (int k = 0; k < e->n_used_raw; k++) game_add_raw(e, e->used_raw[k], CE_SRC_DETECTED);
	for (int k = 0; k < e->n_seen_raw; k++) game_add_raw(e, e->seen_raw[k], CE_SRC_SEEN);
}

static int add_word(char *o, int pos, int len, const char *w) {
	if (pos) pos = cat(o, pos, len, " ");
	return cat(o, pos, len, w);
}

static int buttons_text(char *o, int len, unsigned m) {
	int pos = 0;
	o[0] = 0;
	unsigned dpad = (1u << PCTL_UP) | (1u << PCTL_DOWN) | (1u << PCTL_LEFT) | (1u << PCTL_RIGHT);
	if ((m & dpad) == dpad) { pos = add_word(o, pos, len, "D-pad"); m &= ~dpad; }
	for (int k = 0; k < PCTL_N; k++) if (m & (1u << k)) pos = add_word(o, pos, len, pspurp_ctl_glyphs[k]);
	if (m >> 16) {
		pos = add_word(o, pos, len, "(mouse:");
		for (int k = 0; k < PCTL_N; k++) if (m & (1u << (16 + k))) pos = add_word(o, pos, len, pspurp_ctl_glyphs[k]);
		pos = cat(o, pos, len, ")");
	}
	return pos;
}

int ce_game_row(const CtlEdit *e, int k, char *name, int nlen, char *verb, int vlen, char *btns, int blen, int *src,
                int *state) {
	if (k < 0 || k >= e->n_game) return 0;
	pctl_copy(name, e->game[k].name, nlen);
	pctl_copy(verb, e->game[k].verb, vlen);
	buttons_text(btns, blen, row_buttons(e, e->game[k].acts));
	*src = e->game[k].src;
	*state = row_state(e, e->game[k].acts);
	return 1;
}

int ce_game_unmapped(const CtlEdit *e) {
	int n = 0;
	for (int k = 0; k < e->n_game; k++) n += row_state(e, e->game[k].acts) != CE_GAME_OK;
	return n;
}

/* value v without action act (and without its held form); "none" when nothing is left */
static void value_remove(char *v, const char *act) {
	char out[PCTL_ACT_LEN];
	const char *p = v;
	int pos = 0;
	const char *bare = *act == '~' ? act + 1 : act;
	out[0] = 0;
	for (;;) {
		while (*p == ' ') p++;
		if (!*p) break;
		char tok[64];
		int n = 0;
		while (*p && *p != ' ') { if (n < (int)sizeof tok - 1) tok[n++] = *p; p++; }
		tok[n] = 0;
		if (pctl_strieq(tok[0] == '~' ? tok + 1 : tok, bare)) continue;
		if (pos) pos = cat(out, pos, sizeof out, " ");
		pos = cat(out, pos, sizeof out, tok);
	}
	pctl_copy(v, pos ? out : "none", PCTL_ACT_LEN);
}

static void open_bind(CtlEdit *e) {
	int n = 0;
	const char *acts = e->game[e->g_sel].acts;
	if (row_directional(acts)) e->pick[n++] = CE_BIND_DPAD;
	for (int k = 0; k < PCTL_N; k++) e->pick[n++] = (short)k;
	e->pick[n++] = CE_BIND_NONE;
	e->list = CE_LIST_BIND;
	e->list_n = n;
	e->list_sel = 0;
	unsigned m = row_buttons(e, acts);
	for (int k = 0; k < n; k++) if (e->pick[k] >= 0 && (m & (1u << e->pick[k]))) { e->list_sel = k; break; }
	e->list_scroll = e->list_sel > CE_LIST_VIS / 2 ? e->list_sel - CE_LIST_VIS / 2 : 0;
	if (e->list_scroll > n - CE_LIST_VIS) e->list_scroll = n - CE_LIST_VIS > 0 ? n - CE_LIST_VIS : 0;
}

static void do_bind(CtlEdit *e, int target) {
	const char *acts = e->game[e->g_sel].acts;
	char b[40];
	if (target == CE_BIND_NONE) {
		for (int i = 0; row_act(acts, i, b, sizeof b); i++)
			for (int k = 0; k < PCTL_N; k++) {
				if (ce_value_is_base(e, k) && value_has(e->basec.act[k], b))   /* off the game's own map: written out */
					pctl_copy(e->c->act[k], e->basec.act[k], PCTL_ACT_LEN);
				if (e->c->act[k][0]) value_remove(e->c->act[k], b);
				if (e->c->mouse_act[k][0]) {
					value_remove(e->c->mouse_act[k], b);
					if (pctl_strieq(e->c->mouse_act[k], "none")) e->c->mouse_act[k][0] = 0;
				}
			}
		pctl_copy(e->msg, "No button sends it now", sizeof e->msg);
	} else if (target == CE_BIND_DPAD) {
		static const int btn[4] = { PCTL_UP, PCTL_DOWN, PCTL_LEFT, PCTL_RIGHT };
		for (int i = 0; row_act(acts, i, b, sizeof b); i++) {
			int d = dir_of(b, acts);
			if (d >= 0) pctl_copy(e->c->act[btn[d]], b, PCTL_ACT_LEN);
		}
		pctl_copy(e->msg, "Now on the d-pad", sizeof e->msg);
	} else {
		row_act(acts, 0, b, sizeof b);
		pctl_copy(e->c->act[target], b, PCTL_ACT_LEN);
		cat(e->msg, cat(e->msg, 0, sizeof e->msg, "Now on "), sizeof e->msg, pspurp_ctl_glyphs[target]);
	}
	changed(e);
}

static int game_key(CtlEdit *e, unsigned pr) {
	int s = e->g_sel;
	if (pr & B_CROSS) {
		if (e->n_game) open_bind(e);
		return CE_CHANGED;
	}
	if (pr & B_UP) s--;
	if (pr & B_DOWN) s++;
	if (pr & B_L) s -= CE_GAME_VIS - 1;
	if (pr & B_R) s += CE_GAME_VIS - 1;
	if (s > e->n_game - 1) s = e->n_game - 1;
	if (s < 0) s = 0;
	e->g_sel = s;
	if (s < e->g_scroll) e->g_scroll = s;
	if (s >= e->g_scroll + CE_GAME_VIS) e->g_scroll = s - CE_GAME_VIS + 1;
	return CE_CHANGED;
}

/* ------------------------------------------------------------------ keys */
#define ROWS (-2)
/* map neighbours: up, down, left, right (-1 = stay, ROWS = to the rows below the map) */
static const signed char nb[PCTL_N][4] = {
	/* UP */       { PCTL_L, PCTL_DOWN, PCTL_LEFT, PCTL_RIGHT },
	/* DOWN */     { PCTL_UP, ROWS, PCTL_LEFT, PCTL_RIGHT },
	/* LEFT */     { PCTL_UP, PCTL_DOWN, -1, PCTL_RIGHT },
	/* RIGHT */    { PCTL_UP, PCTL_DOWN, PCTL_LEFT, PCTL_SQUARE },
	/* CROSS */    { PCTL_TRIANGLE, PCTL_START, PCTL_SQUARE, PCTL_CIRCLE },
	/* CIRCLE */   { PCTL_TRIANGLE, PCTL_CROSS, PCTL_SQUARE, -1 },
	/* SQUARE */   { PCTL_TRIANGLE, PCTL_CROSS, PCTL_RIGHT, PCTL_CIRCLE },
	/* TRIANGLE */ { PCTL_R, PCTL_CROSS, PCTL_SQUARE, PCTL_CIRCLE },
	/* L */        { -1, PCTL_UP, -1, PCTL_R },
	/* R */        { -1, PCTL_TRIANGLE, PCTL_L, -1 },
	/* START */    { PCTL_CROSS, ROWS, PCTL_SELECT, -1 },
	/* SELECT */   { PCTL_CROSS, ROWS, PCTL_DOWN, PCTL_START },
};

static int list_key(CtlEdit *e, unsigned pr) {
	int s = e->list_sel;
	if (pr & B_CIRCLE) { e->list = CE_LIST_NONE; return CE_CHANGED; }
	if (pr & B_UP) s--;
	if (pr & B_DOWN) s++;
	if (pr & B_L) s -= CE_LIST_VIS - 1;
	if (pr & B_R) s += CE_LIST_VIS - 1;
	if (s < 0) s = 0;
	if (s > e->list_n - 1) s = e->list_n - 1;
	if (s < 0) s = 0;
	e->list_sel = s;
	if (s < e->list_scroll) e->list_scroll = s;
	if (s >= e->list_scroll + CE_LIST_VIS) e->list_scroll = s - CE_LIST_VIS + 1;
	if (pr & B_CROSS) {
		if (e->list == CE_LIST_BIND && e->list_n > 0) do_bind(e, e->pick[s]);
		else if (e->list == CE_LIST_PICK && e->list_n > 0) {
			char act[64];
			entry_act(e, s, act, sizeof act);
			pctl_copy(e->c->act[e->list_btn], act, PCTL_ACT_LEN);
			changed(e);
		}
		e->list = CE_LIST_NONE;
	}
	return CE_CHANGED;
}

int ce_key(CtlEdit *e, unsigned pr) {
	if (!pr) return CE_NONE;
	if (e->list) return list_key(e, pr);
	e->msg[0] = 0;
	e->msg_err = 0;
	if (pr & B_CIRCLE) return CE_BACK;
	if (pr & B_SELECT) { e->view = e->view == CE_VIEW_GAME ? CE_VIEW_MAP : CE_VIEW_GAME; return CE_CHANGED; }
	if (e->view == CE_VIEW_GAME) return game_key(e, pr);
	int c = e->cur;
	if (c < PCTL_N) {
		int d = pr & B_UP ? 0 : pr & B_DOWN ? 1 : pr & B_LEFT ? 2 : pr & B_RIGHT ? 3 : -1;
		if (d >= 0) {
			int to = nb[c][d];
			if (to == ROWS) { e->last_btn = c; e->cur = CE_ROW_STICK; }
			else if (to >= 0) e->cur = e->last_btn = to;
		}
		if (pr & B_CROSS) open_pick(e, c);
		return CE_CHANGED;
	}
	if (pr & B_UP) e->cur = c == CE_ROW_STICK ? e->last_btn : c - 1;
	else if (pr & B_DOWN) { if (c < CE_CURSORS - 1) e->cur = c + 1; }
	else if (pr & (B_LEFT | B_RIGHT)) {
		int dir = pr & B_LEFT ? -1 : 1;
		if (c == CE_ROW_STICK) cycle_stick(e, dir);
		if (c == CE_ROW_PRESET && e->npl) e->pl_sel = (e->pl_sel + dir + e->npl) % e->npl;
	} else if (pr & B_CROSS) {
		if (c == CE_ROW_STICK) cycle_stick(e, 1);
		else if (c == CE_ROW_PRESET && e->npl) {
			apply_preset(e, e->pl[e->pl_sel].id);
			cat(e->msg, cat(e->msg, 0, sizeof e->msg, "Using "), sizeof e->msg, e->pl[e->pl_sel].name);
		}
		else if (c == CE_ROW_SAVE) save_preset(e);
		else if (c == CE_ROW_RESET) reset(e);
		else if (c == CE_ROW_SYSTEM) open_system(e);
	}
	return CE_CHANGED;
}

/* ------------------------------------------------------------------ RetroArch remap */
int ce_rmp_text(const pspurp_controls *c, char *out, int len) {
	static const char *const slot[PCTL_N] = { "up", "down", "left", "right", "b", "a", "y", "x", "l", "r", "start",
	                                          "select" };
	static const char *const ids[16] = { "b", "y", "select", "start", "up", "down", "left", "right", "a", "x", "l", "r",
	                                     "l2", "r2", "l3", "r3" };
	int pos = 0;
	out[0] = 0;
	for (int i = 0; i < PCTL_N; i++) {
		int id = -1;
		const char *v = c->act[i];
		pspurp_action a;
		while (id < 0 && pspurp_action_next(&v, &a)) {
			if (!pctl_strieq(a.kind, "retro")) continue;
			for (int k = 0; k < 16; k++) if (pctl_strieq(a.arg, ids[k])) { id = k; break; }
		}
		pos = cat(out, pos, len, "input_player1_btn_");
		pos = cat(out, pos, len, slot[i]);
		pos = cat(out, pos, len, " = \"");
		pos = id < 0 ? cat(out, pos, len, "-1") : cat_int(out, pos, len, id);
		pos = cat(out, pos, len, "\"\n");
	}
	int analog = pctl_streq(c->stick, "analog") || pctl_streq(c->stick, "off");
	pos = cat(out, pos, len, "input_player1_analog_dpad_mode = \"");
	pos = cat(out, pos, len, analog ? "0" : "1");
	return cat(out, pos, len, "\"\n");
}
