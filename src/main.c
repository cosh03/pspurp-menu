/* PSPURP menu: a PRO / ARK-4 game plugin (kernel PRX) that replaces the HOME dialog in games with our menu.
 *
 * How it works (details in README.md):
 *  - game mode only (sceKernelInitKeyConfig == GAME); the XMB/VSH never loads it (game.txt / "game," line).
 *  - the system HOME dialog is switched off with sceImposeSetHomePopup(0); a kernel thread polls the pad
 *    (kernel reads see HOME). Short press -> our menu. Hold ~1 s, or "System menu" -> the popup is switched
 *    back on and the panel says "Press HOME"; that press opens the real dialog (impose sees it, we step aside).
 *  - open: the game's user threads are suspended, user input is masked (sceCtrlSetButtonIntercept), the
 *    game's current frame (16- or 32-bit) is copied, darkened, into our own 565 buffer, the panel is drawn
 *    on it and shown on display priority 0 (sceDisplaySetFrameBufferInternal). Close = priority 0 off: the
 *    game's own framebuffer was never written, so the screen comes back exactly.
 *  - anything missing (unresolved import, no memory, display call fails) -> HOME goes to the system.
 *  - no file I/O while the game is paused (a suspended thread may hold the Memory Stick lock). */
#include <pspkernel.h>
#include <pspsdk.h>
#include <pspctrl.h>
#include <pspctrl_kernel.h>
#include <pspdisplay.h>
#include <pspdisplay_kernel.h>
#include <psppower.h>
#include <psprtc.h>
#include <pspimpose.h>
#include <pspimpose_driver.h>
#include <pspinit.h>
#include <psploadexec_kernel.h>
#include <pspsysmem_kernel.h>
#include <pspthreadman_kernel.h>
#include <psploadcore.h>
#include <systemctrl.h>
#include <pspmodulemgr_kernel.h>
#include "ui.h"
#include <pspusb.h>
#include "pspurp_remote.h"
#include "pspurp_home.h"
#include "pspurp_controls.h"
#include "pspurp_journal.h"
#include "cardio.h"
#include "powerquiet.h"
#include "devtxt.h"
#include "xmem.h"
#include "xmemcfg.h"
static char xm_note[200], xm_rep[300];   /* extra RAM decision / result (xm_boot, xm_on_start), logged by main_thread */

PSP_MODULE_INFO("pspurp_menu", PSP_MODULE_KERNEL, 1, 0);

#define VERSION "1.0"
#define HOLD_MS 1000
#define HANDOVER_MAX_MS 60000
#define OV_BYTES (OV_STRIDE * SCR_H * 2)
#define USER_BUTTONS 0xFFFF

/* ---- tiny string helpers (no libc in a kernel plugin) ---------------------------------------------- */

static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }
static char *scat(char *d, const char *s) { d += slen(d); while (*s) *d++ = *s++; *d = 0; return d; }
static void scpy(char *d, const char *s) { *d = 0; scat(d, s); }
static void mzero(void *p, int n) { char *c = p; while (n--) *c++ = 0; }
static int memcmp_(const void *a, const void *b, int n) {
	const char *x = a, *y = b;
	while (n--) if (*x++ != *y++) return 1;
	return 0;
}
static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static int ci_contains(const char *h, const char *n) {
	int nl = slen(n);
	for (; *h; h++) {
		int i = 0;
		while (i < nl && h[i] && lower(h[i]) == lower(n[i])) i++;
		if (i == nl) return 1;
	}
	return 0;
}
static char *scat_int(char *d, int v) { d += slen(d); d += fmt_int(d, v); return d; }
static char *scat_u(char *d, unsigned v) { char t[12]; int n = 0; d += slen(d); do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v); while (n) *d++ = t[--n]; *d = 0; return d; }
static char *scat_hex(char *d, unsigned v) {
	d += slen(d);
	for (int i = 7; i >= 0; i--) *d++ = "0123456789ABCDEF"[(v >> (i * 4)) & 15];
	*d = 0;
	return d;
}


static unsigned now_ms(void) { return sceKernelGetSystemTimeLow() / 1000; }

/* an import stub the loader linked: kernel-to-kernel stubs become "j target" */
static int linked(void *stub) { return stub && ((*(volatile u32 *)stub) >> 26) == 2; }

/* ---- paths, log ------------------------------------------------------------------------------------ */

static char boot_file[192];
static char root[8] = "ms0:";        /* storage our files live on */
static char cfg_path[64], log_path[64], launcher[PSPURP_HOME_MAX + 16];
/* the launcher's folder (pspurp_home.h: <dev>:/PSP/PSPURP/home.txt, else <dev>:/PSP/GAME/PSPURP; may be in a
 * CAT_ category folder) and the same without the device, for matching boot paths */
static char home[PSPURP_HOME_MAX], home_rel[PSPURP_HOME_MAX + 24];
static int home_txt;   /* home came from home.txt */
static int has_launcher, is_ags, is_love, model = -1;
static int paused;                     /* game threads suspended: no file I/O */
/* the system is going to sleep (our request or the power switch) until resume + 1 s: no I/O of any kind (a
 * Memory Stick write racing the suspend sequence left the PSP blinking green, never asleep) */
static volatile int power_quiet;
/* PSPLink's console (Kprintf / fd 1 -> usbhostfs) only on a settled link: USB connection established (0x002)
 * for 1.5 s in a row, and not until 3 s after a wake. Writing to it while the link was coming back up after a
 * resume powered the PSP off (the same as host0: during the link bring-up at boot). */
static volatile unsigned tty_up_since, tty_wake_t;
static int tty_dev;   /* developer mode: the console copy (the everyday link has no console) */
static int tty_ok(void) {
	if (power_quiet || !tty_dev) return 0;
	unsigned t = now_ms();
	if (tty_wake_t && (int)(t - tty_wake_t) < 3000) { tty_up_since = 0; return 0; }
	if (!(sceUsbGetState() & 0x002)) { tty_up_since = 0; return 0; }
	if (!tty_up_since) tty_up_since = t | 1;
	return (int)(t - tty_up_since) >= 1500;   /* signed: tty_up_since = t | 1 */
}
static unsigned t_quiet_end;
static char logbuf[4096];
static volatile unsigned t_home_act, log_first_t;

static int loglen, log_started;

void Kprintf(const char *fmt, ...);

static int vsh_mode;   /* loaded in the XMB: brightness only, no I/O except reading menu.cfg */
/* menu.log is appended from the main thread, the watchdog, the link thread and the power callback: one at a time.
 * The PSP's FAT driver is not safe for two handles on one file (HW 2026-12-04: concurrent appends lost lines and
 * leaked clusters; with a rename between them it cross-linked a directory and freed another file's cluster).
 * Created in module_start before any thread; a writer that can't get it within 200 ms drops its line / flush. */
static SceUID log_sema = -1;
static int log_lock(void) { if (log_sema < 0) return 1; SceUInt to = 200000; return sceKernelWaitSema(log_sema, 1, &to) >= 0; }
static void log_unlock(void) { if (log_sema >= 0) sceKernelSignalSema(log_sema, 1); }

static void logs(const char *msg) {
	if (vsh_mode) return;
	char s[220];
	scpy(s, "[");
	scat_int(s, (int)(now_ms() / 100));   /* tenths of a second since boot */
	scat(s, "] ");
	if (slen(msg) < 200) scat(s, msg);
	int tty = tty_ok();
	if (tty && linked((void *)Kprintf)) Kprintf("pspurp_menu: %s\n", s);
	if (tty) {
		char o[240] = "pspurp_menu: ";
		scat(o, s);
		scat(o, "\n");
		sceIoWrite(1, o, slen(o));   /* PSPLink: shown in the shell / run-ags.sh log */
	}
	int n = slen(s);
	if (!log_lock()) return;
	if (loglen + n + 1 < (int)sizeof logbuf) {
		if (!loglen) log_first_t = now_ms() | 1;
		for (int i = 0; i < n; i++) logbuf[loglen++] = s[i];
		logbuf[loglen++] = '\n';
	}
	log_unlock();
}

static int in_launcher;   /* loaded in the PSPURP launcher: it logs the sleep itself */

/* force: from the power callback, during the quiet time (one open + write + close, the lines so far) */
/* HOME was pressed / released at this time (ms, 0 never): menu.log waits until 3 s after the last one, so no card
 * write of ours is running when the menu opens (2026-12-05: "home: down" was written at the press, the freeze
 * came in the open right after); lines also wait 2 s to go out together */
static void log_flush_x(int force) {
	if (vsh_mode || paused || (power_quiet && !force) || !loglen) return;
	if (!force) {
		unsigned t = now_ms();
		if (t_home_act && (int)(t - t_home_act) < 3000) return;
		if (log_first_t && (int)(t - log_first_t) < 2000) return;
	}
	if (!log_lock()) return;
	if (!log_started) {   /* keep the previous run (the in-game log survives the launcher's boot after a return / freeze) */
		/* and the one before: a freeze in the launcher is followed by two boots (the owner's start + the developer-mode
		 * restart), which rotated the frozen run away (Slim 2026-12-10 21:56) */
		char prev[72], prev2[72];
		scpy(prev, log_path);
		prev[slen(prev) - 4] = 0;
		scpy(prev2, prev);
		scat(prev, ".prev.log");
		scat(prev2, ".prev2.log");
		sceIoRemove(prev2);
		sceIoRename(prev, prev2);
		sceIoRename(log_path, prev);
	}
	int fl = PSP_O_WRONLY | PSP_O_CREAT | (log_started ? PSP_O_APPEND : PSP_O_TRUNC);
	SceUID fd = sceIoOpen(log_path, fl, 0777);
	if (fd >= 0) {
		sceIoWrite(fd, logbuf, loglen);
		sceIoClose(fd);
		log_started = 1;
	}
	loglen = 0;
	log_first_t = 0;
	log_unlock();
}
static void log_flush(void) { log_flush_x(0); }

static int exists(const char *p) {
	SceIoStat st;
	mzero(&st, sizeof st);
	return sceIoGetstat(p, &st) >= 0;
}

/* home_rel + tail (one static buffer: use the result before the next call) */
static const char *home_of(const char *tail) {
	static char b[PSPURP_HOME_MAX + 40];
	scpy(b, home_rel);
	scat(b, tail);
	return b;
}

static void find_paths(void) {
	const char *f = sceKernelInitFileName();
	scpy(boot_file, f ? f : "");
	/* storage: the game's own (ms0/ef0), else whichever has the PSPURP launcher, else whichever has PSP/ */
	const char *cands[3] = { 0, "ms0:", "ef0:" };
	if (!slen(boot_file) || (lower(boot_file[0]) == 'e' && boot_file[1] == 'f')) cands[0] = "ef0:";
	if (lower(boot_file[0]) == 'm' && lower(boot_file[1]) == 's') cands[0] = "ms0:";
	int chosen = 0;
	for (int pass = 0; pass < 2 && !chosen; pass++)
		for (int i = 0; i < 3 && !chosen; i++) {
			if (!cands[i]) continue;
			char p[PSPURP_HOME_MAX + 16];
			if (pass == 0) { pspurp_home_get(cands[i], p, PSPURP_HOME_MAX); scat(p, "/EBOOT.PBP"); }
			else { scpy(p, cands[i]); scat(p, "/PSP"); }
			if (exists(p)) {
				scpy(root, cands[i]);
				chosen = 1;
				if (pass == 0) has_launcher = 1;
			}
		}
	home_txt = pspurp_home_get(root, home, sizeof home);
	scpy(launcher, home);
	scat(launcher, "/EBOOT.PBP");
	{ const char *c = home; while (*c && *c != ':') c++; scpy(home_rel, *c ? c + 1 : home); }   /* "/PSP/GAME/..." */
	char dir[48];
	scpy(dir, root);
	scat(dir, "/PSP/PSPURP");
	sceIoMkdir(dir, 0777);
	scpy(cfg_path, dir);
	scat(cfg_path, "/menu.cfg");
	scpy(log_path, dir);
	scat(log_path, "/menu.log");
	in_launcher = ci_contains(boot_file, home_of("/EBOOT.PBP"));
	/* sceKernelInitFileName() is empty after any LoadExec that did not come from the XMB: the launcher's
	 * restart after an update, pspurp_boot.prx, a player returning to it. Taken for a game there, the plugin
	 * loaded its own PSPLink and ran a second sleep handler next to the launcher's (stopping/restarting the
	 * same USB link, writing menu.log in the suspend): the next sleep never woke. The launcher is told by
	 * its module, whatever started it. */
	if (!in_launcher && linked((void *)sceKernelFindModuleByName) && sceKernelFindModuleByName("PSPURPLauncher")) {
		in_launcher = 1;
		if (!boot_file[0]) scpy(boot_file, launcher);
	}
	/* our AGS player has the Select+L screen-mode chord */
	is_ags = ci_contains(boot_file, home_of("/players/ags/"));
	/* our LÖVE player (players/love, or a test copy players/love-*) */
	is_love = ci_contains(boot_file, home_of("/players/love"));
}

/* ---- brightness, config ---------------------------------------------------------------------------- */

static int b_min = 30, b_max = 84, b_saved = -1;

static void model_range(void) {
	if (linked((void *)sceKernelGetModel)) model = sceKernelGetModel();
	/* 0 = PSP-1000: its older panel gets murky low down; everything else: 10..100. sceDisplaySetBrightness
	 * takes 0..100; the built-in steps never go this low (the lowest is far brighter than 10). */
	/* hardware floor: below it the backlight goes fully off. Measured on the PSP Street E1000: 23 = black,
	 * 24 = lit (owner, 2026-12-01). Other models not measured yet: 30 (a little high is fine, black is not). */
	b_min = model == 10 ? 24 : 30;
	/* ceiling: 100 turns the E1000 backlight off (owner, 2026-12-01). 84 = the highest stock level; used for
	 * every model until measured */
	b_max = 84;
}

static int clamp_b(int v) { return v < b_min ? b_min : v > b_max ? b_max : v; }

static int get_bright(void) {
	if (!linked((void *)sceDisplayGetBrightness)) return -1;
	int lv = -1, u = 0;
	sceDisplayGetBrightness(&lv, &u);
	return lv;
}

static int b_expected = -1;   /* the level we set last; anything else on the display was set by the system */

static void set_bright(int v) {
	if (!linked((void *)sceDisplaySetBrightness)) return;
	b_expected = clamp_b(v);
	sceDisplaySetBrightness(b_expected, 0);
}

/* the system's stock level per brightness step (impose param 0..3), learned from what it sets */
static int stock_level[4] = { -1, -1, -1, -1 };
static int b_dimmed;          /* we answered an idle dim */

static int impose_step(void) {
	if (!linked((void *)sceImposeGetParam)) return -1;
	int p = sceImposeGetParam(PSP_IMPOSE_BACKLIGHT_BRIGHTNESS);
	return p >= 0 && p <= 3 ? p : -1;
}

static void logs(const char *msg);
static void cfg_save(void);

/* Keep the user's level against the system (impose / power), polled every 20 ms while the game runs:
 *  - brightness step changed (a model with the screen button): the user picked a stock level -> adopt it;
 *  - the system set its stock level again (activity after an idle dim, backlight back on): ours again;
 *  - the system set something below its stock level with the step unchanged = idle dim: dim relative to
 *    ours (2/3 of it, never above its dim level, never below the model floor);
 *  - 0 = backlight off: leave it. */
static unsigned t_screen_btn;   /* last press of the screen (brightness) button */

static void brightness_follow(void) {
	static int last_step = -2, last_cur = -2, last_unk = -2, nlog;
	int cur = -1, unk = 0, step = impose_step();
	if (linked((void *)sceDisplayGetBrightness)) sceDisplayGetBrightness(&cur, &unk);
	/* every change the system makes, for the log (first 40) */
	if ((cur != last_cur || unk != last_unk || step != last_step) && nlog < 40) {
		nlog++;
		char line[80] = "brightness: display ";
		scat_int(line, cur);
		scat(line, " unk ");
		scat_int(line, unk);
		scat(line, " step ");
		scat_int(line, step);
		scat(line, " ours ");
		scat_int(line, b_expected);
		logs(line);
	}
	last_cur = cur;
	last_unk = unk;
	if (b_saved <= 0 || b_expected < 0) { last_step = step; return; }
	if (last_step == -2) last_step = step;
	if (cur < 0) return;
	if (step != last_step) {
		last_step = step;
		/* a new step counts as the user's pick only right after the screen button */
		if (cur > 0 && cur != b_expected && t_screen_btn && now_ms() - t_screen_btn < 1500) {
			if (step >= 0) stock_level[step] = cur;
			b_saved = clamp_b(cur);
			b_dimmed = 0;
			set_bright(b_saved);
			char line[64] = "brightness: screen button -> ";
			scat_int(line, b_saved);
			logs(line);
			cfg_save();
		}
		return;
	}
	if (cur == b_expected || cur == 0) return;
	int stock = step >= 0 ? stock_level[step] : -1;
	if (stock < 0 || cur >= stock) {
		if (step >= 0 && cur > stock) stock_level[step] = cur;
		set_bright(b_saved);
		if (b_dimmed) logs("brightness: system restored its level -> ours");
		b_dimmed = 0;
	} else {
		int d = b_saved * 2 / 3;
		if (d > cur) d = cur;
		set_bright(d);    /* clamp_b keeps the floor */
		if (!b_dimmed) {
			char line[64] = "brightness: idle dim ";
			scat_int(line, cur);
			scat(line, " -> ");
			scat_int(line, b_expected);
			logs(line);
		}
		b_dimmed = 1;
	}
}

static int system_trigger = 1;   /* menu.cfg system_trigger=0: wait for a real HOME press instead */
int sceImposeHomeButton(int value);   /* sceImpose_driver; meaning unverified */

static char cfg_last[256];   /* menu.cfg as on the card (read or written) */
static void cfg_load(void) {
	char t[256];
	SceUID fd = sceIoOpen(cfg_path, PSP_O_RDONLY, 0);
	if (fd < 0) return;
	int n = sceIoRead(fd, t, sizeof t - 1);
	sceIoClose(fd);
	if (n <= 0) return;
	t[n] = 0;
	if (n < (int)sizeof cfg_last) scpy(cfg_last, t);
	system_trigger = cfg_get_int(t, "system_trigger", 1) != 0;
	int b = cfg_get_int(t, "brightness", -1);
	if (b > 0) b_saved = clamp_b(b);
}

static void cfg_save(void) {
	if (vsh_mode || paused || power_quiet || b_saved < 0) return;
	char t[96] = "";
	scat(t, "# PSPURP menu (written by the plugin)\nbrightness=");
	scat_int(t, b_saved);
	scat(t, "\n");
	if (!system_trigger) scat(t, "system_trigger=0\n");
	/* only when it changed: it used to be rewritten (TRUNC + write) at every close of the menu, right when the
	 * launcher / game threads start running and writing again */
	if (!memcmp_(t, cfg_last, slen(t) + 1)) return;
	SceUID fd = sceIoOpen(cfg_path, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
	if (fd >= 0) {
		if (sceIoWrite(fd, t, slen(t)) == slen(t)) scpy(cfg_last, t);
		sceIoClose(fd);
	}
}

/* ---- HOME popup ------------------------------------------------------------------------------------ */

static void popup(int on) { sceImposeSetHomePopup(on ? 1 : 0); }

/* ---- pausing the game ------------------------------------------------------------------------------ */

static int menu_card_held, menu_coop;   /* the menu holds the card lock (open .. closed); the launcher idles itself */
static void menu_card_release(void) {
	cardio_set_menu_open(0);
	if (menu_card_held) { menu_card_held = 0; cardio_unlock(); }
}

#define MAX_THREADS 128
static SceUID susp[MAX_THREADS];
static int nsusp;

static void pause_game(void) {
	static SceUID ids[MAX_THREADS];
	int n = 0;
	nsusp = 0;
	if (sceKernelGetThreadmanIdList(SCE_KERNEL_TMID_Thread, ids, MAX_THREADS, &n) < 0) return;
	if (n > MAX_THREADS) n = MAX_THREADS;
	SceUID me = sceKernelGetThreadId();
	for (int i = 0; i < n; i++) {
		if (ids[i] == me) continue;
		SceKernelThreadInfo info;
		mzero(&info, sizeof info);
		info.size = sizeof info;
		if (sceKernelReferThreadStatus(ids[i], &info) < 0) continue;
		if (!(info.attr & PSP_THREAD_ATTR_USER)) continue;           /* kernel threads (PSPLink, drivers) stay */
		if (info.status & (PSP_THREAD_SUSPEND | PSP_THREAD_STOPPED | PSP_THREAD_KILLED)) continue;
		if (ci_contains(info.name, "psplink")) continue;
		if (ci_contains(info.name, "pspurp remote")) continue;               /* the game's remote-input poller: paused mid-read on host0: it would hold usbhostfs and starve ours */
		if (sceKernelSuspendThread(ids[i]) >= 0) susp[nsusp++] = ids[i];
	}
	paused = 1;
}

static void resume_game(void) {
	for (int i = nsusp - 1; i >= 0; i--) sceKernelResumeThread(susp[i]);
	nsusp = 0;
	paused = 0;
}

/* ---- pad ------------------------------------------------------------------------------------------- */

static u32 pad_now(void) {
	SceCtrlData pad;
	mzero(&pad, sizeof pad);
	if (sceCtrlPeekBufferPositive(&pad, 1) <= 0) return 0;
	pspurp_remote_apply(&pad);   /* developer mode: buttons from the PC, HOME included (press.sh home) */
	return pad.Buttons;
}

static void wait_release(u32 mask, unsigned max_ms) {
	unsigned t0 = now_ms();
	while ((pad_now() & mask) && now_ms() - t0 < max_ms) sceKernelDelayThread(16000);
}

/* ---- power callback (runs in the main thread during its *CB waits) --------------------------------------- */

static volatile int power_suspending, power_resumed;
static volatile int power_slept;   /* a SUSPENDING / STANDBY event came since the quiet began (not just the switch) */

/* runs in our main thread while it waits with *CB; sets flags. Its only I/O, in games (the launcher logs its
 * own): menu.log gets "power: suspending" when a sleep starts and "power: resumed" at resume complete, written
 * at once (open + write + close, not while the menu has the game paused), so a PSP that dies in the sleep
 * shows where. No file is kept open across a sleep: every write is open + write + close, assets are built in. */
static volatile int power_flags;

/* ---- developer mode across sleep: PSPLink's USB link does not survive a suspend ----
 * dev_mode = dev.txt exists. On suspend (if PSPLink is loaded) its USB function and drivers are stopped:
 * usbhostfs deletes its semaphores/event flags, so every thread waiting in a host0: call (remote input,
 * log writers) wakes with an error instead of hanging. After the resume (1 s later) the bus + usbhostfs
 * driver are started and PID 0x1C9 activated again; pspsh / usbhostfs_pc reconnect, and the remote-input
 * poller waits for the link to be up 1.5 s again. These are USB driver calls, no Memory Stick I/O. */
#define HOSTFS_DRIVER "USBHostFSDriver"
#define HOSTFS_PID 0x1C9
static int dev_mode;
static int dev_ours;         /* dev.txt link=pspurp-link: our link stops / restarts its own USB around sleep, and
                              * the PSPLink devpower fallback below stays off (it keys on the PSPLINK module only) */
static int dev_link_owner;   /* 1 in games; 0 in the launcher (it stops / restarts the link itself) */
static volatile int dev_usb_down, dev_usb_codes[3];
static unsigned dev_resume_t;
static void dev_usb_stop(void) {
	if (!dev_mode || !dev_link_owner || dev_usb_down || !linked((void *)sceKernelFindModuleByName) || !sceKernelFindModuleByName("PSPLINK")) return;
	pspurp_remote_pause(1);
	dev_usb_codes[0] = sceUsbDeactivate(HOSTFS_PID);
	dev_usb_codes[1] = sceUsbStop(HOSTFS_DRIVER, 0, 0);
	dev_usb_codes[2] = sceUsbStop(PSP_USBBUS_DRIVERNAME, 0, 0);
	dev_usb_down = 1;
}
static void dev_usb_restart(void) {
	char line[120] = "dev: sleep: link stopped ";
	for (int i = 0; i < 3; i++) { scat_hex(line, (u32)dev_usb_codes[i]); scat(line, " "); }
	scat(line, "/ restarted ");
	scat_hex(line, (u32)sceUsbStart(PSP_USBBUS_DRIVERNAME, 0, 0));
	scat(line, " ");
	scat_hex(line, (u32)sceUsbStart(HOSTFS_DRIVER, 0, 0));
	scat(line, " ");
	scat_hex(line, (u32)sceUsbActivate(HOSTFS_PID));
	dev_usb_down = 0;
	logs(line);
}

/* ---- PSPLink in this power cycle: the power switch turns the PSP off instead of sleeping ----
 * Once PSPLink (developer mode) has run, every later sleep in the same power cycle never woke, whatever runs
 * then (reboots, the XMB and quitting do not clear it, only a power-off does; root cause not found: not the
 * USB drivers, the boot file name, the memory layout, PSPLink's hardware debugger). From the first sight of
 * PSPLink, <root>/PSP/PSPURP/devpower.txt marks the power cycle; while it is marked the switch only notifies
 * (scePowerSetPowerSwMode 1) and we ask for a standby (a clean power-off) instead. The mark goes just before
 * that standby, so the next power-on starts unmarked. */
/* scePowerSetPowerSwMode is not in the SDK's stubs: found in scePower_Service by its 6.60 driver NID */
static int (*power_set_sw_mode)(u32 mode);
static int devpower;            /* marked: the switch powers off */
static volatile int devpower_off;
static char devpower_path[64];
static void devpower_check(void) {
	if (devpower || !linked((void *)scePowerRequestStandby) || !linked((void *)sctrlHENFindFunction)) return;
	if (!power_set_sw_mode) power_set_sw_mode = (void *)sctrlHENFindFunction("scePower_Service", "scePower_driver", 0x73785D34);
	if (!power_set_sw_mode) return;
	int link = linked((void *)sceKernelFindModuleByName) && sceKernelFindModuleByName("PSPLINK") != 0;
	if (!devpower_path[0]) { scpy(devpower_path, root); scat(devpower_path, "/PSP/PSPURP/devpower.txt"); }
	if (!link && !exists(devpower_path)) return;
	/* only the old PSPLink sets the mark (pspurp-link sleeps fine). It stays until our standby: the system timer
	 * restarts at every LoadExec, so a power cycle can not be told from it (HW 2026-12-03) */
	if (link && !vsh_mode && !paused && !power_quiet && !exists(devpower_path)) {
		SceUID fd = sceIoOpen(devpower_path, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
		if (fd >= 0) {
			const char *t = "PSPLink ran in this power cycle: the power switch turns the PSP off (removed at that power-off).\n";
			sceIoWrite(fd, t, slen(t));
			sceIoClose(fd);
		}
	}
	devpower = 1;
	power_set_sw_mode(1);   /* callbacks only: no suspend from the switch */
	logs(link ? "devpower: PSPLink loaded: the power switch turns the PSP off" : "devpower: PSPLink ran earlier in this power cycle: the power switch turns the PSP off");
}

static int pw_card_held;   /* the power callback (main thread) holds the card lock from suspend to resume */
static int power_cb(int unknown, int flags, void *arg) {
	(void)unknown; (void)arg;
	power_flags = flags;
	if (devpower && (flags & (PSP_POWER_CB_POWER_SWITCH | 0x40000000)) && !devpower_off) {
		devpower_off = 1;
		if (!vsh_mode) {
			sceIoRemove(devpower_path);
			logs("devpower: power switch -> standby (power off) instead of sleep");
			log_flush_x(1);
		}
		scePowerRequestStandby();
		return 0;
	}
	if (flags & (PSP_POWER_CB_SUSPENDING | PSP_POWER_CB_STANDBY | PSP_POWER_CB_POWER_SWITCH)) {
		int first = !power_quiet;
		if (first) power_slept = 0;
		if (flags & (PSP_POWER_CB_SUSPENDING | PSP_POWER_CB_STANDBY)) power_slept = 1;
		power_suspending = 1;
		power_quiet = 1;
		cardio_set_quiet(1);
		/* no new write of ours (launcher, link, menu) starts while the system goes down; released at resume */
		if (!pw_card_held && cardio_lock(0)) pw_card_held = 1;
		pspurp_remote_pause(1);   /* host0: polling stops now, not on the next main-loop pass */
		dev_usb_stop();
		if (first && !in_launcher) {
			char l[48] = "power: suspending, flags ";
			scat_hex(l, (u32)flags);
			logs(l);
			log_flush_x(1);
		}
	}
	if (flags & PSP_POWER_CB_RESUMING) power_suspending = 0;
	if (flags & PSP_POWER_CB_RESUME_COMPLETE) {
		power_suspending = 0; power_resumed = 1;
		cardio_set_quiet(0);
		if (pw_card_held) { pw_card_held = 0; cardio_unlock(); }
		dev_resume_t = tty_wake_t = now_ms() | 1;
		tty_up_since = 0;
		if (!in_launcher) { logs("power: resumed"); log_flush_x(1); }
	}
	return 0;
}

/* AEMU's atpro.prx (a "game" plugin, Slim) takes a power lock in its module_start at every game boot while the WLAN
 * switch is on ("Disabled Power Button!", aemu atpro/main.c: no sleep during infrastructure play). So the POWER switch
 * never slept in the launcher (Slim 2026-12-12: flags 800000A1, no SUSPENDING, scePowerRequestSuspend 0 and no sleep;
 * the XMB, which has no game plugins, sleeps). The launcher runs no AEMU game and pspurp_wnet takes its own WiFi down
 * for a sleep: release that lock there, once. Games keep it (LoadExec starts a new count). scePowerUnlock (user
 * library, as atpro locked it) only counts down from > 0 (uOFW powerSwitch.c), so a missing lock costs nothing. */
static void aemu_sleep_unlock(void) {
	if (!in_launcher || vsh_mode || !linked((void *)sceKernelFindModuleByName) || !linked((void *)sctrlHENFindFunction)) return;
	if (!sceKernelFindModuleByName("ATPRO")) return;
	int (*unlock)(int) = (int (*)(int))sctrlHENFindFunction("scePower_Service", "scePower", 0xCA3D34C1);
	char l[96] = "power: AEMU atpro's sleep lock released in the launcher: ";
	scat_hex(l, unlock ? (u32)unlock(0) : 0xFFFFFFFFu);
	logs(l);
}

static int pw_slot = -1;   /* our power callback slot, released at module stop */
static void power_cb_register(void) {
	if (!linked((void *)sceKernelCreateCallback) || !linked((void *)scePowerRegisterCallback)) {
		logs("power callback: imports missing");
		return;
	}
	SceUID cb = sceKernelCreateCallback("PspurpMenuPower", power_cb, NULL);
	/* slot -1 ("any free") returned 0x80000004 in a game on 6.60 PRO: try the slots from the top down */
	int r = cb >= 0 ? scePowerRegisterCallback(-1, cb) : cb;
	pw_slot = r;   /* slot -1: the slot it took */
	for (int slot = 15; cb >= 0 && r < 0 && slot >= 0; slot--) { r = scePowerRegisterCallback(slot, cb); pw_slot = slot; }
	if (r < 0) pw_slot = -1;
	char line[48] = "power callback: ";
	scat_hex(line, (u32)r);
	logs(line);
}

/* ---- status for the panel -------------------------------------------------------------------------- */

/* clock, battery, volume. Also called while the game is paused (live panel): these are short reads of
 * driver state; if one ever blocked on a lock a paused game thread holds, the watchdog resumes the game. */
static void refresh_status(MenuView *v) {
	ScePspDateTime t;
	mzero(&t, sizeof t);
	v->hour = v->minute = -1;
	if (linked((void *)sceRtcGetCurrentClockLocalTime) && sceRtcGetCurrentClockLocalTime(&t) >= 0) {
		v->hour = t.hour;
		v->minute = t.minute;
	}
	v->battery = -1;
	v->charging = v->ac = 0;
	if (linked((void *)scePowerGetBatteryLifePercent)) {
		int b = scePowerGetBatteryLifePercent();
		v->battery = b >= 0 && b <= 100 ? b : -1;
		v->charging = scePowerIsBatteryCharging() == 1;
		v->ac = scePowerIsPowerOnline() == 1;
		int m = linked((void *)scePowerGetBatteryLifeTime) ? scePowerGetBatteryLifeTime() : -1;
		v->batt_min = m > 0 && m < 6000 ? m : -1;
	} else v->batt_min = -1;
	v->volume = -1;
	v->volume_max = 30;
	v->muted = 0;
	if (linked((void *)sceImposeGetParam)) {
		int vol = sceImposeGetParam(PSP_IMPOSE_MAIN_VOLUME);
		v->volume = vol >= 0 && vol <= 30 ? vol : -1;
		v->muted = sceImposeGetParam(PSP_IMPOSE_MUTE) == 1;
	}
}


static u16 *ov_draw;      /* defined with the overlay below */
static MenuView st_cache;

/* the AGS player's Select+L chord: Select held, then L, then both released (250 ms steps: AGS games can
 * run at 4-10 fps). rest = the mask mode the two buttons go back to (IGNORE while the menu is open). */
static void inject_chord(u32 second, int rest) {   /* Select held, then `second` pressed and let go */
	sceKernelDelayThread(150000);
	sceCtrlSetButtonIntercept(PSP_CTRL_SELECT, SCE_CTRL_MASK_APPLY_BUTTONS);
	sceKernelDelayThread(250000);
	sceCtrlSetButtonIntercept(second, SCE_CTRL_MASK_APPLY_BUTTONS);
	sceKernelDelayThread(250000);
	sceCtrlSetButtonIntercept(second, rest);
	sceKernelDelayThread(150000);
	sceCtrlSetButtonIntercept(PSP_CTRL_SELECT, rest);
}
static void inject_screen_chord(int rest) { inject_chord(PSP_CTRL_LTRIGGER, rest); }

/* ---- a player's mouse cursor: the player writes <dev>/PSP/PSPURP/<engine>-mouse.txt ("on" / "off") at start and
 * on every change; Select+R in the game turns it on / off. LÖVE: love-mouse.txt; Ren'Py: renpy-mouse.txt (written
 * with a delay after the chord, the card lock being ours while the menu is open). Returns 1 on, 0 off, -1 no file. */
static const char *mouse_file = "/PSP/PSPURP/love-mouse.txt";
static int read_love_mouse(void) {
	if (paused) return -1;
	char p[80], t[8];
	scpy(p, root);
	scat(p, mouse_file);
	SceUID fd = sceIoOpen(p, PSP_O_RDONLY, 0);
	if (fd < 0) return -1;
	int n = sceIoRead(fd, t, sizeof t - 1);
	sceIoClose(fd);
	return n >= 2 && t[0] == 'o' && t[1] == 'n';
}

/* ---- AGS screen mode ------------------------------------------------------------------------------- */

static char game_dir[PSPURP_HOME_MAX + 56];   /* the game folder, from the launcher's state.txt (last=<id>) */

static void find_game_dir(void) {
	char p[PSPURP_HOME_MAX + 16], t[400];
	scpy(p, home);
	scat(p, "/state.txt");
	SceUID fd = sceIoOpen(p, PSP_O_RDONLY, 0);
	if (fd < 0) return;
	int n = sceIoRead(fd, t, sizeof t - 1);
	sceIoClose(fd);
	if (n <= 0) return;
	t[n] = 0;
	for (char *q = t; *q; q++) {
		if ((q == t || q[-1] == '\n') && q[0] == 'l' && q[1] == 'a' && q[2] == 's' && q[3] == 't' && q[4] == '=') {
			char id[48];
			int k = 0;
			q += 5;
			while (*q && *q != '\r' && *q != '\n' && *q != '/' && k < 47) id[k++] = *q++;
			id[k] = 0;
			if (!k) return;
			scpy(game_dir, home);
			scat(game_dir, "/games/");
			scat(game_dir, id);
			return;
		}
	}
}

/* the AGS player's current mode from <game>/screen.cfg ("" when unknown). File I/O: never while paused. */
static void read_screen_name(char *out) {
	out[0] = 0;
	if (paused || !game_dir[0]) return;
	char p[120], t[16];
	scpy(p, game_dir);
	scat(p, "/screen.cfg");
	SceUID fd = sceIoOpen(p, PSP_O_RDONLY, 0);
	if (fd < 0) return;
	int n = sceIoRead(fd, t, sizeof t - 1);
	sceIoClose(fd);
	int k = 0;
	for (int i = 0; i < n && k < 15; i++) {
		char c = t[i];
		if (c == '\r' || c == '\n' || c == ' ') break;
		if (c == '_' || c == '-') c = ' ';
		if (k == 0 && c >= 'a' && c <= 'z') c = (char)(c - 32);
		out[k++] = c;
	}
	out[k] = 0;
}

/* ---- text size (AGS: <game>/display.cfg [display] text_scale, see ui_text_scales) ------------------------ */

static int text_pending = -1;   /* index to write when the menu closes, -1 = unchanged */

/* the game's text_scale as an index into ui_text_scales (0 = auto when unset). File I/O: never while paused. */
static int read_text_scale(void) {
	if (paused || !game_dir[0]) return 0;
	char p[120], t[256];
	scpy(p, game_dir);
	scat(p, "/display.cfg");
	SceUID fd = sceIoOpen(p, PSP_O_RDONLY, 0);
	if (fd < 0) return 0;
	int n = sceIoRead(fd, t, sizeof t - 1);
	sceIoClose(fd);
	if (n <= 0) return 0;
	t[n] = 0;
	for (char *q = t; *q; q++) {
		if (q != t && q[-1] != '\n') continue;
		const char *k = "text_scale";
		int i = 0;
		while (k[i] && q[i] == k[i]) i++;
		if (k[i]) continue;
		const char *v = q + i;
		while (*v == ' ' || *v == '=') v++;
		for (int j = 0; j < UI_TEXT_SCALES; j++) {
			const char *w = ui_text_scales[j];
			int m = 0;
			while (w[m] && v[m] == w[m]) m++;
			if (!w[m] && (v[m] == 0 || v[m] == '\r' || v[m] == '\n' || v[m] == ' ' || v[m] == 'x')) return j;
		}
		return 0;
	}
	return 0;
}

static void jr_add(const char *type, const char *file);
/* after the game runs again: write display.cfg and signal the players (they reload it with controls.cfg) */
static void save_text_scale(void) {
	if (text_pending < 0) return;
	const int idx = text_pending;
	text_pending = -1;
	if (power_quiet || power_suspending || !game_dir[0]) { logs("text: not written (suspending / no game)"); return; }
	char p[120], t[64], line[160];
	scpy(p, game_dir);
	scat(p, "/display.cfg");
	scpy(t, "[display]\ntext_scale=");
	scat(t, ui_text_scales[idx % UI_TEXT_SCALES]);
	scat(t, "\n");
	int r = pspurp_controls_write_file(p, t, slen(t));
	if (r >= 0) jr_add("display", p);
	scpy(line, "text: wrote text_scale=");
	scat(line, ui_text_scales[idx % UI_TEXT_SCALES]);
	scat(line, r < 0 ? " FAILED" : " signalled ");
	if (r >= 0) scat_int(line, pspurp_controls_signal());
	logs(line);
}

/* a player module by name. C++ players get their name stringized by PSP_MODULE_INFO ("\"FAKE08\"" with the
 * quotes: fake08, AGS, EasyRPG), so the quoted form is tried too. */
static int module_loaded(const char *name) {
	if (!linked((void *)sceKernelFindModuleByName)) return 0;
	if (sceKernelFindModuleByName(name)) return 1;
	char q[48] = "\"";
	if (slen(name) > 40) return 0;
	scat(scat(q, name), "\"");
	return sceKernelFindModuleByName(q) != NULL;
}

/* our AGS player is the running game: by EBOOT path, or (PSPLink) by its module name */
static int ags_running(void) {
	if (is_ags) return 1;
	return module_loaded("PSPURP AGS");
}

/* ---- "The Cabin . AGS" under the title -------------------------------------------------------------- */

static char game_label[48];
static int game_label_done;
static char game_sys[16];   /* pspurp.json "system" of our player's game ("" = not ours) */

/* "key": "value" in the first 4 KB of a JSON text (no escapes beyond \" kept simple) */
static int json_str(const char *t, const char *key, char *out, int max) {
	int kl = slen(key);
	for (const char *p = t; *p; p++) {
		if (*p != '"') continue;
		int i = 0;
		while (i < kl && p[1 + i] == key[i]) i++;
		if (i != kl || p[1 + kl] != '"') continue;
		const char *q = p + 2 + kl;
		while (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n') q++;
		if (*q != ':') continue;
		q++;
		while (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n') q++;
		if (*q != '"') return 0;
		q++;
		int o = 0;
		while (*q && *q != '"' && o < max - 1) {
			if (*q == '\\' && q[1]) q++;
			unsigned char c = (unsigned char)*q++;
			out[o++] = c < 128 ? (char)c : '?';   /* the font is ASCII */
		}
		/* drop the "?" run of a multi-byte UTF-8 character: keep one */
		out[o] = 0;
		return o > 0;
	}
	return 0;
}

static const char *engine_name(const char *system) {
	static const char *map[][2] = { { "ags", "AGS" }, { "love", "LOVE" }, { "pico8", "PICO-8" },
		{ "tic80", "TIC-80" }, { "bitsy", "Bitsy" }, { "rpgmaker", "EasyRPG" }, { "easyrpg", "EasyRPG" },
		{ "godot", "Godot" }, { "gamemaker", "GameMaker" } };
	for (unsigned i = 0; i < sizeof map / sizeof map[0]; i++) {
		const char *a = map[i][0], *b = system;
		while (*a && *a == *b) { a++; b++; }
		if (!*a && !*b) return map[i][1];
	}
	return system[0] ? "RetroArch" : "";
}

/* TITLE from a PARAM.SFO at offset off of file p */
static int sfo_title(const char *p, u32 off, char *out, int max) {
	SceUID fd = sceIoOpen(p, PSP_O_RDONLY, 0);
	if (fd < 0) return 0;
	static unsigned char b[2048];
	sceIoLseek(fd, off, PSP_SEEK_SET);
	int n = sceIoRead(fd, b, sizeof b);
	sceIoClose(fd);
	if (n < 20 || b[0] != 0 || b[1] != 'P' || b[2] != 'S' || b[3] != 'F') return 0;
	u32 kt = b[8] | b[9] << 8 | b[10] << 16 | (u32)b[11] << 24, dt = b[12] | b[13] << 8 | b[14] << 16 | (u32)b[15] << 24;
	u32 cnt = b[16] | b[17] << 8;
	for (u32 i = 0; i < cnt && 20 + i * 16 + 16 <= (u32)n; i++) {
		unsigned char *e = b + 20 + i * 16;
		u32 ko = e[0] | e[1] << 8, dlen = e[4] | e[5] << 8, doff = e[12] | e[13] << 8 | e[14] << 16;
		if (kt + ko + 6 > (u32)n) continue;
		const char *k = (const char *)b + kt + ko;
		if (k[0] == 'T' && k[1] == 'I' && k[2] == 'T' && k[3] == 'L' && k[4] == 'E' && k[5] == 0) {
			int o = 0;
			for (u32 j = 0; j < dlen && dt + doff + j < (u32)n && o < max - 1; j++) {
				unsigned char c = b[dt + doff + j];
				if (!c) break;
				if (c < 128) out[o++] = (char)c;
			}
			out[o] = 0;
			return o > 0;
		}
	}
	return 0;
}

/* our players (module names) -> the game is the launcher's last one (state.txt). "PSPURP GODOT" = the shared Godot
 * player (godot-psp gdrt); "GDRT" = gdrt EBOOTs built before that rename (per-game play folders); "GameMaker player"
 * = gamemaker-psp, the shared one and those that ready-made games bring along */
static int pspurp_player_running(void) {
	static const char *names[] = { "PSPURP AGS", "PSPURP LOVE", "Balatro", "FAKE08", "BitsyPSP", "EasyRPG Player",
		"TIC80", "RetroArch", "PSPURP GODOT", "GDRT", "GameMaker player" };
	for (unsigned i = 0; i < sizeof names / sizeof names[0]; i++)
		if (module_loaded(names[i])) return 1;
	return 0;
}

static void make_game_label(void) {
	if (game_label_done || paused) return;
	game_label_done = 1;
	char title[40] = "", sys[16] = "";
	if (pspurp_player_running() && game_dir[0]) {
		char p[120];
		static char t[4096];
		scpy(p, game_dir);
		scat(p, "/pspurp.json");
		SceUID fd = sceIoOpen(p, PSP_O_RDONLY, 0);
		if (fd >= 0) {
			int n = sceIoRead(fd, t, sizeof t - 1);
			sceIoClose(fd);
			t[n > 0 ? n : 0] = 0;
			/* title_ascii: the PC app's ASCII form of a title with other characters (the 8x8 font is ASCII) */
			json_str(t, "title_ascii", title, sizeof title);
			if (!title[0]) json_str(t, "title", title, sizeof title);
			json_str(t, "system", sys, sizeof sys);
			scpy(game_sys, sys);
		}
	}
	const char *eng = sys[0] ? engine_name(sys) : "";
	if (!title[0]) {
		/* any other game: PARAM.SFO TITLE (EBOOT.PBP: offset in the PBP header; UMD / ISO: disc0:) */
		if (slen(boot_file) > 4) {
			unsigned char h[12];
			SceUID fd = sceIoOpen(boot_file, PSP_O_RDONLY, 0);
			if (fd >= 0) {
				int n = sceIoRead(fd, h, sizeof h);
				sceIoClose(fd);
				if (n == 12 && h[0] == 0 && h[1] == 'P' && h[2] == 'B' && h[3] == 'P')
					sfo_title(boot_file, h[8] | h[9] << 8 | h[10] << 16 | (u32)h[11] << 24, title, sizeof title);
			}
		}
		if (!title[0]) sfo_title("disc0:/PSP_GAME/PARAM.SFO", 0, title, sizeof title);
		if (!eng[0]) eng = "PSP game";
	}
	char *o = game_label;
	*o = 0;
	if (title[0]) {
		scpy(o, title);
		char sep[4] = { ' ', UI_DOT, ' ', 0 };
		scat(o, sep);
	}
	scat(o, eng);
	char line[80] = "game: ";
	scat(line, game_label);
	logs(line);
}

/* ---- Controls page: the game's controls.cfg (or the engine default), read before pausing ------------------- */

static pspurp_controls ctl;

/* pspurp.json system -> controls engine id (gba / gb / gbc / nes ... run in RetroArch) */
static const char *controls_engine(const char *sys) {
	static const char *ours[] = { "love", "pico8", "tic80", "ags", "easyrpg", "rpgmaker", "bitsy", "godot", "gamemaker" };
	for (unsigned i = 0; i < sizeof ours / sizeof ours[0]; i++)
		if (pctl_strieq(sys, ours[i])) return ours[i];
	return "retro";
}

/* 1 when the Controls item can show (one of our players runs a game we know). File I/O: never while paused. */
static int load_controls(void) {
	if (paused || !game_dir[0] || !game_sys[0]) return 0;
	int own = pspurp_controls_load(&ctl, game_dir, controls_engine(game_sys));
	char line[96] = "controls: ";
	scat(line, own ? "controls.cfg, preset " : "default preset ");
	scat(line, ctl.preset[0] ? ctl.preset : "-");
	logs(line);
	return 1;
}

/* ---- Controls editor: everything it needs is read here, before pausing; written in finish() after the resume ---- */

static CtlEdit *ce;          /* in the overlay allocation (after the panel scratch); NULL when none */

static int read_into(const char *path, char *buf, int max) {
	SceUID fd = sceIoOpen(path, PSP_O_RDONLY, 0);
	if (fd < 0) { buf[0] = 0; return -1; }
	int n = sceIoRead(fd, buf, max - 1);
	sceIoClose(fd);
	if (n < 0) n = 0;
	buf[n] = 0;
	return n;
}

static void ctl_dir_path(char *p, const char *file) {
	scpy(p, root);
	scat(p, "/PSP/PSPURP/controls");
	if (file) { scat(p, "/"); scat(p, file); }
}

static void load_editor(void) {
	if (paused || !ce) return;
	char p[160], line[120];
	mzero(ce, sizeof *ce);
	const char *eng = ctl.engine[0] ? ctl.engine : controls_engine(game_sys);
	scpy(ce->engine, pctl_strieq(eng, "rpgmaker") ? "easyrpg" : eng);
	ctl_dir_path(p, "presets.cfg");
	int n = read_into(p, ce->presets, CE_PRESETS_MAX);
	ce->presets_len = n > 0 ? n : 0;
	ce->presets_full = n >= CE_PRESETS_MAX - 1;
	ctl_dir_path(p, "actions-");
	scat(p, ce->engine);
	scat(p, ".txt");
	ce->has_actions_file = read_into(p, ce->actions, CE_ACTIONS_MAX) > 0;
	scpy(p, game_dir);
	scat(p, "/controls-auto.cfg");
	if (read_into(p, ce->out, CE_OUT_MAX) > 0) ce_set_auto(ce, ce->out);
	scpy(p, game_dir);
	scat(p, "/controls-base.cfg");
	if (read_into(p, ce->out, CE_OUT_MAX) > 0) ce_set_base(ce, ce->out);
	scpy(p, game_dir);
	scat(p, "/controls-seen.txt");
	if (read_into(p, ce->out, CE_OUT_MAX) > 0) ce_set_seen(ce, ce->out);
	scpy(p, game_dir);
	scat(p, "/controls-used.txt");
	if (read_into(p, ce->out, CE_OUT_MAX) > 0) ce_set_used(ce, ce->out);
	scpy(p, game_dir);
	scat(p, "/controls-game.txt");
	if (read_into(p, ce->out, CE_OUT_MAX) > 0) ce_set_game(ce, ce->out);
	if (pctl_strieq(ce->engine, "retro")) {
		scpy(p, game_dir);
		scat(p, "/controls-rmp.txt");
		if (read_into(p, ce->out, CE_OUT_MAX) > 0) ce_set_rmp(ce, ce->out);
	}
	ce->out[0] = 0;
	ce_init(ce, &ctl);
	scpy(line, "editor: ");
	scat(line, ce->engine);
	scat(line, ", ");
	scat_int(line, ce->n_act);
	scat(line, ce->has_actions_file ? " actions" : " actions (no actions file)");
	scat(line, ", ");
	scat_int(line, ce->npl);
	scat(line, " presets, auto ");
	scat_int(line, ce->has_auto);
	scat(line, ", base ");
	scat_int(line, ce->has_base);
	scat(line, ", seen ");
	scat_int(line, ce->n_seen);
	scat(line, ", used ");
	scat_int(line, ce->n_used_raw);
	scat(line, ", rmp ");
	scat_int(line, ce->n_rmp);
	scat(line, ", game ");
	scat_int(line, ce->n_game);
	logs(line);
}

static void log_write(const char *what, const char *path, int r, int n) {
	char line[200];
	scpy(line, "controls: ");
	scat(line, what);
	scat(line, slen(path) < 150 ? path : "...");
	if (r < 0) { scat(line, " FAILED "); scat_hex(line, (u32)r); }
	else { scat(line, " ("); scat_int(line, n); scat(line, " bytes)"); }
	logs(line);
}

/* after the game runs again: one write per changed file, then signal the players (they reload controls.cfg) */
static void save_controls(void) {
	if (!ce || !(ce->edits || ce->saved_preset)) return;
	if (power_quiet || power_suspending) { logs("controls: changes not written (system suspending)"); return; }
	char p[200];
	int any = 0;
	if (ce->presets_len < 0 || ce->presets_len >= CE_PRESETS_MAX) {   /* never write past the buffer */
		logs("controls: editor state bad, nothing written");
		return;
	}
	if (ce->saved_preset) {
		ctl_dir_path(p, 0);
		sceIoMkdir(p, 0777);
		ctl_dir_path(p, "presets.cfg");
		int r = pspurp_controls_write_file(p, ce->presets, ce->presets_len);
		log_write("wrote ", p, r, ce->presets_len);
		if (r >= 0) jr_add("presets", p);
	}
	if (ce->edits) {
		int n = pspurp_controls_format(&ctl, 0, ce->out, CE_OUT_MAX);
		scpy(p, game_dir);
		scat(p, "/controls.cfg");
		int r = n < 0 ? -1 : pspurp_controls_write_file(p, ce->out, n);
		log_write("wrote ", p, r, n);
		any = r >= 0;
		if (r >= 0) jr_add("controls", p);
		if (pctl_strieq(ce->engine, "retro") && ce->n_rmp) {
			n = ce_rmp_text(&ctl, ce->out, CE_OUT_MAX);
			for (int i = 0; i < ce->n_rmp; i++) {
				scpy(p, root);
				scat(p, "/");
				scat(p, ce->rmp[i]);
				r = pspurp_controls_write_file(p, ce->out, n);
				log_write("wrote ", p, r, n);
				if (r >= 0) jr_add("controls", p);
			}
		}
	}
	if (any) {
		char line[64] = "controls: signalled ";
		scat_int(line, pspurp_controls_signal());
		scat(line, " player(s)");
		logs(line);
	}
}

static void copy_game_frame(void) {
	void *top = 0;
	int bw = 0, fmt = 0;
	sceDisplayGetFrameBuf(&top, &bw, &fmt, PSP_DISPLAY_SETBUF_IMMEDIATE);
	const void *src = 0;
	if (top && bw >= SCR_W && bw <= 1024 && fmt >= 0 && fmt <= 3)
		src = (const void *)(0xA0000000 | ((u32)top & 0x1FFFFFFF));
	ui_copy_frame(ov_draw, src, bw, fmt);
}

/* ---- the menu -------------------------------------------------------------------------------------- */

enum { ACT_FAIL, ACT_RESUME, ACT_SCREEN, ACT_BACK, ACT_SLEEP, ACT_SYSTEM, ACT_BUSY, ACT_FOREIGN_EXIT };

/* Another plugin's own in-game menu that quits on a held START: AEMU's atpro.prx ("ATPRO") toggles its HUD on
 * every HOME press, so it opens together with ours, and START held 3 s there calls sceKernelExitVSHVSH. With our
 * menu still open at that moment (launcher / game paused, our priority 0 frame up, input masked, the card lock and
 * the WiFi link held) the Slim went black, froze and powered off (owner, ARK-5, 2026-12-10 and 12-11, 3 of 3);
 * with ours closed first (System menu item) the same exit worked. So: START held FOREIGN_EXIT_MS while such a
 * plugin is loaded closes our menu (and, over the launcher, stops the WiFi link as for the system HOME dialog)
 * before its exit fires. */
#define FOREIGN_EXIT_MS 1500
static const char *const foreign_exit_mods[] = { "ATPRO" };
static int foreign_exit_loaded(void) {
	for (unsigned i = 0; i < sizeof foreign_exit_mods / sizeof foreign_exit_mods[0]; i++)
		if (module_loaded(foreign_exit_mods[i])) return 1;
	return 0;
}
/* set by module_reboot_phase (any LoadExec, whoever started it): the menu closes, the main thread parks */
static volatile int rebooting;
static SceUID main_thid = -1;
static volatile int main_parked;

#define CE_BYTES ((sizeof(CtlEdit) + 63) & ~63u)
static SceUID ov_block = -1;
static u16 *ov_draw;      /* cached alias (draw here, then write back) */
static u16 *panel_buf;    /* panel scratch (cached), drawn off-screen then copied onto the overlay */
static void *ov_show;     /* uncached alias, handed to the display */
static int shown;
static volatile unsigned heartbeat;     /* menu thread alive (ms) */
static volatile int in_menu, rescued;   /* rescued: the watchdog resumed the game */

#define OV_KERNEL_LEFT_KB 256
#define OV_USER_LEFT_KB 1536
static int ov_part;
static int ov_alloc(void) {
	static const int parts[] = { 1, 2 };   /* kernel, then user (the game is paused while we hold it) */
	/* never the last of either: the Memory Stick driver breaks the card when a write runs short of memory
	 * (2026-12-04/05, cardio.c). Kernel: at least OV_KERNEL_LEFT_KB left; user: OV_USER_LEFT_KB */
	const unsigned need = OV_BYTES + PANEL_BYTES + CE_BYTES;
	for (unsigned i = 0; i < sizeof parts / sizeof parts[0]; i++) {
		unsigned fr = sceKernelPartitionMaxFreeMemSize(parts[i]), tot = sceKernelPartitionTotalFreeMemSize(parts[i]);
		unsigned left_kb = parts[i] == 1 ? OV_KERNEL_LEFT_KB : OV_USER_LEFT_KB;
		if (fr < need || tot < need + left_kb * 1024) continue;
		ov_block = sceKernelAllocPartitionMemory(parts[i], "pspurp_menu_ov", PSP_SMEM_High, need, NULL);
		if (ov_block >= 0) {
			u32 phys = (u32)sceKernelGetBlockHeadAddr(ov_block) & 0x1FFFFFFF;
			ov_draw = (u16 *)(0x80000000 | phys);
			ov_show = (void *)(0xA0000000 | phys);
			panel_buf = ov_draw + OV_BYTES / 2;
			ce = (CtlEdit *)(ov_draw + (OV_BYTES + PANEL_BYTES) / 2);
			/* partition memory is not cleared: zero the editor now, not only in load_editor() (which runs only
			 * when the game has controls), else save_controls() at close reads old memory as "edits" /
			 * "saved_preset" (HW 2026-12-09, HOME over the launcher: 2.8 MB of launcher pixels written as
			 * presets.cfg, the last game's controls.cfg replaced) */
			mzero(ce, sizeof *ce);
			ov_part = parts[i];
			return 1;
		}
	}
	ov_block = -1;
	return 0;
}

static void ov_free(void) {
	ui_set_editor(0);
	ui_set_controls(0);
	ce = 0;
	if (ov_block >= 0) sceKernelFreePartitionMemory(ov_block);
	ov_block = -1;
}

static void ov_flush(void) { sceKernelDcacheWritebackAll(); }

static void close_overlay(void) {
	if (shown) {
		logs("close: priority 0 frame off");
		sceDisplaySetFrameBufferInternal(0, 0, OV_STRIDE, 0, PSP_DISPLAY_SETBUF_NEXTFRAME);
		sceDisplayWaitVblankStart();
		sceDisplayWaitVblankStart();
		shown = 0;
	}
}

/* open and run the menu; returns ACT_*. The game stays paused on return (caller resumes). */
static int run_menu(int system_first) {
	char line[96];
	/* the card lock first: no write of ours (launcher, link, menu) is half done while we take memory and pause,
	 * and none starts until we have closed again (finish) */
	if (!cardio_lock(2000)) {
		/* over the launcher: not opened (it pauses itself, HOME again opens it); over a game its threads must not
		 * be suspended in the middle of that write: the system HOME menu instead (it does not suspend them) */
		if (in_launcher) {
			logs("open: a Memory Stick write is still running after 2 s -> not opened (press HOME again)");
			return ACT_BUSY;
		}
		logs("open: a Memory Stick write of the game is still running after 2 s -> system HOME");
		return ACT_FAIL;
	}
	menu_card_held = 1;
	unsigned ufree0 = cardio_user_free_kb(), kfree0 = cardio_kernel_free_kb();
	if (!ov_alloc()) {
		scpy(line, "open: no memory for the overlay (user ");
		scat_u(line, ufree0); scat(line, " KB, kernel "); scat_u(line, kfree0); scat(line, " KB free) -> system HOME");
		logs(line);
		menu_card_release();
		return ACT_FAIL;
	}
	void *top = 0;
	int bw = 0, fmt = 0;
	refresh_status(&st_cache);         /* before pausing: power / impose / RTC calls are not made while paused */
	int ags = ags_running();
	make_game_label();
	char sname[16];
	sname[0] = 0;
	if (ags) read_screen_name(sname);
	int tscale = ags ? read_text_scale() : 0;
	/* our LÖVE player: by EBOOT path, or (boot file unknown, e.g. started from the launcher in developer mode) by its
	 * module name ("PSPURP LOVE"; "Balatro" = LÖVE players built before the rename) */
	int love = is_love || (module_loaded("PSPURP LOVE") || module_loaded("Balatro"));
	int renpy = !love && module_loaded("PSPURPRenPy");
	mouse_file = renpy ? "/PSP/PSPURP/renpy-mouse.txt" : "/PSP/PSPURP/love-mouse.txt";
	int lmouse = love || renpy ? read_love_mouse() : -1;
	int has_ctl = load_controls();
	if (has_ctl) load_editor();
	ui_set_controls(has_ctl ? &ctl : 0);
	ui_set_editor(has_ctl ? ce : 0);
	scpy(line, "open: pausing; free user ");
	scat_u(line, ufree0); scat(line, " KB, kernel "); scat_u(line, kfree0); scat(line, " KB; overlay from partition ");
	scat_int(line, ov_part);
	logs(line);
	heartbeat = now_ms();
	in_menu = 1;
	cardio_set_menu_open(1);
	/* the launcher pauses itself while the menu is open (it asks every frame, pspurpCardState): its threads are
	 * never suspended, so none can stop inside the Memory Stick driver */
	menu_coop = in_launcher && cardio_coop_recent();
	if (menu_coop) { paused = 1; nsusp = 0; } else pause_game();
	sceCtrlSetButtonIntercept(USER_BUTTONS, SCE_CTRL_MASK_IGNORE_BUTTONS);
	sceDisplayWaitVblankStart();
	sceDisplayWaitVblankStart();       /* let a GE list already in flight land */
sceDisplayGetFrameBuf(&top, &bw, &fmt, PSP_DISPLAY_SETBUF_IMMEDIATE);   /* for the log */
	copy_game_frame();

	MenuView v;
	mzero(&v, sizeof v);
	v.has_screen = ags;
	v.has_mouse = lmouse >= 0;
	v.has_controls = has_ctl;
	v.mouse_on = lmouse > 0;
	scpy(v.screen_name, sname);
	v.has_text = ags;
	v.text_scale = tscale;
	v.has_back = has_launcher;
	v.bright_min = b_min;
	v.bright_max = b_max;
	v.bright = get_bright();
	v.sel = ITEM_RESUME;
	(void)system_first;   /* the popup is never switched on while our overlay / pause is active */
	v.hour = v.minute = -1;
	v.battery = st_cache.battery; v.charging = st_cache.charging; v.ac = st_cache.ac;
	v.volume = st_cache.volume; v.volume_max = 30; v.muted = st_cache.muted;
	v.hour = st_cache.hour; v.minute = st_cache.minute;
	v.batt_min = st_cache.batt_min;
	scpy(v.game, game_label);
	ui_draw_panel(panel_buf, &v);
	ui_blit_panel(ov_draw, panel_buf);
	ov_flush();
	MenuView drawn = v;
	if (sceDisplaySetFrameBufferInternal(0, ov_show, OV_STRIDE, FMT_565, PSP_DISPLAY_SETBUF_NEXTFRAME) < 0) {
		logs("open: sceDisplaySetFrameBufferInternal failed -> system HOME");
		resume_game();
		in_menu = 0;
		ov_free();
		menu_card_release();
		return ACT_FAIL;
	}
	shown = 1;
	heartbeat = now_ms();
	scpy(line, "open: frame ");
	scat_hex(line, (u32)top);
	scat(line, " w");
	scat_int(line, bw);
	scat(line, " fmt");
	scat_int(line, fmt);
	scat(line, menu_coop ? ", launcher paused itself" : ", paused ");
	if (!menu_coop) { scat_int(line, nsusp); scat(line, " threads"); }
	logs(line);

	u32 last = pad_now();
	unsigned t_status = now_ms(), t_rep = 0;
	int act = 0;
#ifdef MENU_SELFTEST
	unsigned t_open = now_ms();
	static int bright_done;
	if (v.bright >= 0 && !bright_done++) {   /* brightness round trip: -20, read back, restore */
		int b0 = v.bright;
		set_bright(b0 - 20);
		scpy(line, "selftest: brightness ");
		scat_int(line, b0);
		scat(line, " -> set ");
		scat_int(line, clamp_b(b0 - 20));
		scat(line, " -> read ");
		scat_int(line, get_bright());
		logs(line);
		sceKernelDelayThread(1500000);
		set_bright(b0);
	}
#endif
	int frames = 0;
	int foreign = foreign_exit_loaded();
	unsigned t_start_held = 0;
	while (!act) {
		if (linked((void *)sceDisplayWaitVblankStartCB)) sceDisplayWaitVblankStartCB();
		else sceDisplayWaitVblankStart();
		heartbeat = now_ms();
		if (power_suspending) { act = ACT_RESUME; logs("menu: system is suspending, closing"); break; }
		if (rescued) { act = ACT_RESUME; logs("menu: watchdog rescued, closing"); break; }
		if (rebooting) { act = ACT_FOREIGN_EXIT; logs("menu: LoadExec under way, closing"); break; }
		u32 b = pad_now(), pr = b & ~last;
		unsigned t = now_ms();
		if (foreign && (b & PSP_CTRL_START)) {
			if (!t_start_held) t_start_held = t | 1;
			else if (t - t_start_held >= FOREIGN_EXIT_MS) {
				act = ACT_FOREIGN_EXIT;
				logs("menu: START held 1.5 s with a hold-START exit plugin (ATPRO) loaded -> closing before its exit");
				break;
			}
		} else t_start_held = 0;
		int dirty = 0;
		/* still ours on top? (log + put it back if anything replaced it) */
		if (++frames % 30 == 0 && linked((void *)sceDisplay_driver_5B5AEFAD)) {
			void *tp = 0; int w = 0, f = 0, sy = 0;
			sceDisplay_driver_5B5AEFAD(0, &tp, &w, &f, &sy);
			if (((u32)tp & 0x1FFFFFFF) != ((u32)ov_show & 0x1FFFFFFF)) {
				scpy(line, "menu: priority 0 frame was ");
				scat_hex(line, (u32)tp);
				scat(line, ", set again");
				logs(line);
				sceDisplaySetFrameBufferInternal(0, ov_show, OV_STRIDE, FMT_565, PSP_DISPLAY_SETBUF_NEXTFRAME);
			}
		}
		/* left/right auto-repeat on the brightness row */
		if (b & (PSP_CTRL_LEFT | PSP_CTRL_RIGHT)) {
			if (pr & (PSP_CTRL_LEFT | PSP_CTRL_RIGHT)) t_rep = t + 350;
			else if (t >= t_rep) { pr |= b & (PSP_CTRL_LEFT | PSP_CTRL_RIGHT); t_rep = t + 50; }
		}
		/* up/down auto-repeat on the Controls page (lists) */
		if (v.page == PAGE_CONTROLS && (b & (PSP_CTRL_UP | PSP_CTRL_DOWN))) {
			if (pr & (PSP_CTRL_UP | PSP_CTRL_DOWN)) t_rep = t + 350;
			else if (t >= t_rep) { pr |= b & (PSP_CTRL_UP | PSP_CTRL_DOWN); t_rep = t + 60; }
		}
		last = b;
#ifdef MENU_SELFTEST
		if (t - t_open > 5000) { act = ACT_RESUME; break; }
		if (t - t_open > 2500 && v.sel == ITEM_RESUME) { v.sel = ITEM_BRIGHT; dirty = 1; }
#endif
		if (pr & PSP_CTRL_HOME) act = ACT_RESUME;
		else if (v.page == PAGE_CONTROLS) {
			/* the editor: all changes stay in memory until the menu closes (written in finish) */
			int r = ce ? ce_key(ce, pr & USER_BUTTONS) : (pr & PSP_CTRL_CIRCLE) ? CE_BACK : CE_NONE;
			if (r == CE_BACK) v.page = PAGE_MAIN;
			else if (r == CE_CHANGED) v.ctl_rev++;
		} else if (pr & PSP_CTRL_CIRCLE) {
			if (v.system_wait) { v.system_wait = 0; popup(0); dirty = 1; }
			else act = ACT_RESUME;
		} else if (!v.system_wait) {
			if (pr & PSP_CTRL_UP) { v.sel = ui_step(&v, -1); dirty = 1; }
			if (pr & PSP_CTRL_DOWN) { v.sel = ui_step(&v, 1); dirty = 1; }
			if (v.sel == ITEM_TEXT && (pr & (PSP_CTRL_LEFT | PSP_CTRL_RIGHT | PSP_CTRL_CROSS))) {
				/* written when the menu closes (no file I/O while the game is paused) */
				int d = (pr & PSP_CTRL_LEFT) ? UI_TEXT_SCALES - 1 : 1;
				v.text_scale = (v.text_scale + d) % UI_TEXT_SCALES;
				text_pending = v.text_scale;
				dirty = 1;
			}
			if (v.sel == ITEM_VOLUME && v.volume >= 0 && linked((void *)sceImposeSetParam)) {
				int d = 0;
				if (pr & PSP_CTRL_LEFT) d -= 1;
				if (pr & PSP_CTRL_RIGHT) d += 1;
				if (pr & PSP_CTRL_LTRIGGER) d -= 5;
				if (pr & PSP_CTRL_RTRIGGER) d += 5;
				if (d) {
					int nv = v.volume + d;
					if (nv < 0) nv = 0;
					if (nv > 30) nv = 30;
					if (nv != v.volume) {
						sceImposeSetParam(PSP_IMPOSE_MAIN_VOLUME, nv);   /* the same setting the volume buttons change */
						v.volume = nv;
					}
				}
			}
			if (v.sel == ITEM_BRIGHT && v.bright >= 0) {
				int d = 0;
				if (pr & PSP_CTRL_LEFT) d -= 1;
				if (pr & PSP_CTRL_RIGHT) d += 1;
				if (pr & PSP_CTRL_LTRIGGER) d -= 10;
				if (pr & PSP_CTRL_RTRIGGER) d += 10;
				if (d) {
					int nb = clamp_b(v.bright + d);
					if (nb != v.bright) {
						v.bright = nb;
						set_bright(nb);
						b_saved = nb;
						dirty = 1;
					}
				}
			}
			if (pr & PSP_CTRL_CROSS) {
				switch (v.sel) {
				case ITEM_RESUME: act = ACT_RESUME; break;
				case ITEM_SCREEN: {
					/* let the game run under the overlay just long enough to take the chord, then pause again
					 * and show the new mode + the new picture behind the panel */
					logs("screen: resuming the game for the Select+L chord");
					resume_game();
					heartbeat = now_ms();
					inject_screen_chord(SCE_CTRL_MASK_IGNORE_BUTTONS);
					sceKernelDelayThread(400000);
					read_screen_name(v.screen_name);
					heartbeat = now_ms();
					pause_game();
					sceDisplayWaitVblankStart();
					sceDisplayWaitVblankStart();
					copy_game_frame();
					ui_draw_panel(panel_buf, &v);
					ui_blit_panel(ov_draw, panel_buf);
					ov_flush();
					drawn = v;
					scpy(line, "screen: now '");
					scat(line, v.screen_name);
					scat(line, "', paused ");
					scat_int(line, nsusp);
					logs(line);
					last = pad_now();
					break;
				}
				case ITEM_MOUSE: {
					/* like Screen mode: the game takes the Select+R chord, then the new state is read back */
					logs("mouse: resuming the game for the Select+R chord");
					resume_game();
					heartbeat = now_ms();
					inject_chord(PSP_CTRL_RTRIGGER, SCE_CTRL_MASK_IGNORE_BUTTONS);
					sceKernelDelayThread(400000);
					int mo = read_love_mouse();
					if (mo >= 0 && (love || mo != v.mouse_on)) v.mouse_on = mo;
					else if (!love) v.mouse_on = !v.mouse_on;   /* (Ren'Py writes its file later: the chord toggled it) */
					heartbeat = now_ms();
					pause_game();
					sceDisplayWaitVblankStart();
					sceDisplayWaitVblankStart();
					copy_game_frame();
					ui_draw_panel(panel_buf, &v);
					ui_blit_panel(ov_draw, panel_buf);
					ov_flush();
					drawn = v;
					logs(v.mouse_on ? "mouse: now on" : "mouse: now off");
					last = pad_now();
					break;
				}
				case ITEM_CONTROLS: v.page = PAGE_CONTROLS; v.ctl_rev++; break;
				case ITEM_BACK: act = ACT_BACK; break;
				case ITEM_SLEEP: act = ACT_SLEEP; break;
				case ITEM_SYSTEM: act = ACT_SYSTEM; break;
				default: break;
				}
			}
		}
		if (t - t_status >= 250) {   /* live: clock, battery, charger, volume buttons */
			t_status = t;
			refresh_status(&v);
		}
		(void)dirty;
		/* redraw only when something on the panel changed, off-screen first */
		if (!act && memcmp_(&v, &drawn, sizeof v)) {
			ui_draw_panel(panel_buf, &v);
			ui_blit_panel(ov_draw, panel_buf);
			ov_flush();
			drawn = v;
		}
	}
	return act;
}

/* the game runs again; user buttons stay masked until everything is let go (a Cross that picked
 * "Resume" must not reach the game) */
static void finish(int wait_buttons) {
	close_overlay();
	if (wait_buttons) wait_release(USER_BUTTONS, 10000);
	sceCtrlSetButtonIntercept(USER_BUTTONS, SCE_CTRL_MASK_NO_MASK);
	logs("close: input unmasked");
	t_home_act = now_ms() | 1;   /* menu.log waits 3 s after a close too */
	int n = nsusp;
	resume_game();
	in_menu = 0;
	char line[48] = "close: resumed ";
	scat_int(line, n);
	scat(line, rescued ? " threads (after watchdog)" : " threads");
	logs(line);
	rescued = 0;
	save_controls();   /* the game runs again: file I/O is allowed */
	save_text_scale();
	ov_free();
	menu_card_release();
}

/* watchdog: if the menu thread stops ticking for 3 s while the game is paused (blocked on a lock a suspended
 * game thread holds), resume the game and give HOME back to the system for good */
static volatile int home_disabled_for_good;
#ifdef MENU_SELFTEST
static const int getenv_chord = 0;   /* set to 1 to test the Select+L injection (changes the AGS screen mode) */
#endif
static int watchdog_thread(SceSize args, void *argp) {
	(void)args; (void)argp;
	for (;;) {
		sceKernelDelayThread(500000);
		if (in_menu && paused && now_ms() - heartbeat > 3000) {
			rescued = 1;
			home_disabled_for_good = 1;
			resume_game();
			cardio_set_menu_open(0);
			cardio_force_release();
			menu_card_held = 0;
			sceCtrlSetButtonIntercept(USER_BUTTONS, SCE_CTRL_MASK_NO_MASK);
			sceDisplaySetFrameBufferInternal(0, 0, OV_STRIDE, 0, PSP_DISPLAY_SETBUF_NEXTFRAME);
			shown = 0;
			sceImposeSetHomePopup(1);
			logs("watchdog: menu thread stuck 3 s -> game resumed, HOME back to the system");
		}
	}
	return 0;
}

/* players with their own clean way back to the launcher on L + R + Start (saves written, audio and the Media Engine
 * decoders stopped, then their LoadExec of the launcher). EasyRPG and RetroArch have no such combo. */
static int clean_quit_player(void) {
	static const char *names[] = { "PSPURPRenPy", "PSPURP LOVE", "Balatro", "FAKE08", "BitsyPSP", "TIC80", "PSPURP AGS",
		"PSPURP GODOT", "GDRT", "GameMaker player" };
	for (unsigned i = 0; i < sizeof names / sizeof names[0]; i++)
		if (module_loaded(names[i])) return 1;
	return 0;
}

#define QUIT_WAIT_MS 4000   /* AGS needs the combo held 1 s (at 4-10 fps); Ren'Py's leave waits up to ~1.5 s */

static void back_to_pspurp(void);
static const char *back_tag = "pspurp-return=menu";   /* argv[1] for the launcher */
static const char *back_extra;   /* argv[2] for the launcher when set (the crash path: "pspurp-crash=<what, where>") */
static volatile int exit_busy;   /* the exit hook below is already going back to the launcher */
/* "Back to PSPURP" with the game running again (finish(1) resumed it): a LoadExec from here while the game's
 * threads are mid-call (the Ren'Py player's sceMp3 / sceMpeg decoder threads) froze the PSP (HW 2026-12-04). Our
 * players are asked to quit themselves first (L + R + Start held through the button intercept, as for the AGS
 * screen chord); the forced LoadExec only runs if the game is still here after QUIT_WAIT_MS. */
static void quit_game_then_back(void) {
	cfg_save();
	if (!has_launcher || !exists(launcher) || !clean_quit_player()) { back_to_pspurp(); return; }
	const u32 combo = PSP_CTRL_LTRIGGER | PSP_CTRL_RTRIGGER | PSP_CTRL_START;
	logs("back: asking the game to quit (L+R+Start)");
	log_flush_x(1);   /* lines right before a LoadExec: the 2 s batching would drop them */
	sceCtrlSetButtonIntercept(combo, SCE_CTRL_MASK_APPLY_BUTTONS);
	unsigned t0 = now_ms();
	while ((int)(now_ms() - t0) < QUIT_WAIT_MS && !exit_busy) sceKernelDelayThreadCB(50000);
	sceCtrlSetButtonIntercept(combo, SCE_CTRL_MASK_NO_MASK);
	/* the game quit via sceKernelExitGame: the exit hook's LoadExec runs, never a second one from here */
	if (exit_busy) { for (;;) sceKernelSleepThreadCB(); }
	logs("back: game still running after the quit wait -> LoadExec");
	back_to_pspurp();
}

/* pspurp_wnet.prx (user module "PSPURPWNet", the WiFi link; pspurp-link WIFI.md) must be down before any
 * LoadExec / exit: one left running hung or powered off the Slim (2026-12-10 18:15, 21:55). Its module_stop answers
 * 1 (busy) until its threads have left the net modules: ask again every 100 ms, <= 3 s. Same as pspurp_boot. */
static void wnet_stop(const char *why) {
	if (!linked((void *)sceKernelFindModuleByName) || !linked((void *)sceKernelStopModule)) return;
	SceModule *m = sceKernelFindModuleByName("PSPURPWNet");
	if (!m) return;
	SceUID id = m->modid;
	char line[96] = "wnet: stopping before ";
	scat(line, why);
	for (int t = 0; t < 30; t++) {
		int st = 0, r = sceKernelStopModule(id, 0, NULL, &st, NULL);
		if (r >= 0 && st == 0) {
			if (linked((void *)sceKernelUnloadModule)) sceKernelUnloadModule(id);
			scat(line, ": stopped after ");
			scat_int(line, t * 100);
			scat(line, " ms");
			logs(line);
			log_flush_x(1);
			return;
		}
		sceKernelDelayThread(100000);
	}
	scat(line, ": still busy after 3 s");
	logs(line);
	log_flush_x(1);
}

static void back_to_pspurp(void) {
	cfg_save();
	wnet_stop("the LoadExec / exit");
	if (has_launcher && exists(launcher)) {
		static char args[512];
		int n = 0;
		for (int i = 0; launcher[i]; i++) args[n++] = launcher[i];
		args[n++] = 0;
		const char *tag = back_tag;
		for (int i = 0; tag[i]; i++) args[n++] = tag[i];
		args[n++] = 0;
		if (back_extra) {   /* bounded: launcher <= 176 + tag ~24, extra cut at 250 */
			for (int i = 0; back_extra[i] && i < 250; i++) args[n++] = back_extra[i];
			args[n++] = 0;
		}
		struct SceKernelLoadExecVSHParam p;
		mzero(&p, sizeof p);
		p.size = sizeof p;
		p.args = n;
		p.argp = args;
		p.key = "game";
		int ef = lower(launcher[0]) == 'e';
		int r = -1;
		logs(ef ? "back: LoadExecVSH ef0 launcher" : "back: LoadExecVSH ms0 launcher");
		log_flush_x(1);
		if (linked((void *)sctrlKernelLoadExecVSHWithApitype))
			r = sctrlKernelLoadExecVSHWithApitype(ef ? PSP_INIT_APITYPE_EF2 : PSP_INIT_APITYPE_MS2, launcher, &p);
		else if (!ef && linked((void *)sceKernelLoadExecVSHMs2))
			r = sceKernelLoadExecVSHMs2(launcher, &p);
		char line[48] = "back: LoadExec failed ";
		scat_hex(line, (u32)r);
		logs(line);
	} else {
		logs("back: no launcher -> XMB");
	}
	log_flush_x(1);
	sceKernelExitVSHVSH(NULL);
}

/* ---- handover to the system HOME dialog ------------------------------------------------------------
 * Only with our menu fully closed (frame restored, game running, input unmasked): the popup goes on and the
 * next HOME press reaches impose untouched (H_WAIT, 5 s). After that press (H_DIALOG) we watch for signs of
 * the dialog (impose masking the game's buttons, a display layer changing); none within 1 s -> not shown,
 * HOME is ours again. Otherwise ours again when the dialog is closed (Circle / Cross / HOME) or after 60 s.
 * Experimental: menu.cfg system_trigger=1 calls sceImposeHomeButton(1) instead of waiting for a press. */

enum { H_OFF, H_WAIT, H_DIALOG };
static int hstate, h_released, h_evidence, h_trigger_step;
static unsigned h_trigger_t;
static unsigned h_t0;
static u32 h_icpt0;
static u32 h_fb0[4];

static void layers(u32 out[4]) {
	for (int i = 0; i < 4; i++) {
		void *tp = 0; int w = 0, f = 0, sy = 0;
		out[i] = 0;
		if (linked((void *)sceDisplay_driver_5B5AEFAD) && sceDisplay_driver_5B5AEFAD(i, &tp, &w, &f, &sy) >= 0)
			out[i] = (u32)tp;
	}
}

static void log_layers(const char *what) {
	u32 l[4];
	layers(l);
	char line[120];
	scpy(line, what);
	scat(line, " layers");
	for (int i = 0; i < 4; i++) { scat(line, " "); scat_hex(line, l[i]); }
	scat(line, " intercept ");
	scat_hex(line, sceCtrlGetButtonIntercept(USER_BUTTONS));
	scat(line, " popup ");
	scat_int(line, sceImposeGetHomePopup());
	logs(line);
}

static void h_dialog_begin(void) {
	hstate = H_DIALOG;
	h_t0 = now_ms();
	h_released = 0;
	h_evidence = 0;
	sceKernelDelayThread(50000);
	log_layers("handover: HOME pressed,");
	/* the dialog's Quit ends the launcher without its exit callback or exit code (HW Slim 2026-12-10: no exit line,
	 * forced flush or not, in 3 quits) and a WiFi link still running then powered the PSP off: stop it now. The
	 * launcher sees the module gone and starts it again 60 s later if the dialog was cancelled. */
	if (in_launcher) wnet_stop("the system HOME dialog");
}

static void handover_start(const char *why) {
	popup(1);
	h_icpt0 = sceCtrlGetButtonIntercept(USER_BUTTONS);
	layers(h_fb0);
	hstate = H_WAIT;
	h_t0 = now_ms();
	char line[80] = "handover: ";
	scat(line, why);
	scat(line, " -> popup on, waiting 5 s for HOME");
	logs(line);
	log_layers("handover: start,");
	/* open the dialog right away: one synthetic HOME press for impose. 1) sceImposeHomeButton(1), the entry
	 * the controller driver reports HOME through; 2) if impose shows nothing within 300 ms, HOME forced on in
	 * the controller data for ~3 samples (button intercept APPLY). menu.cfg system_trigger=0 = wait for a
	 * real press instead. */
	if (system_trigger) {
		h_dialog_begin();
		h_trigger_t = now_ms();
		h_trigger_step = 1;
		if (linked((void *)sceImposeHomeButton)) {
			int r = sceImposeHomeButton(1);
			scpy(line, "handover: trigger 1 sceImposeHomeButton(1) = ");
			scat_hex(line, (u32)r);
			logs(line);
		} else logs("handover: trigger 1 unavailable (import not linked)");
	}
}

static void handover_end(const char *why) {
	popup(0);
	hstate = H_OFF;
	char line[80] = "handover: ";
	scat(line, why);
	scat(line, " -> popup off, HOME is ours again");
	logs(line);
	log_flush_x(1);   /* the dialog's Quit ends the process right after: the 2 s batching lost these lines */
}

/* returns 1 while HOME belongs to the system */
static int handover_tick(u32 b, u32 pr, int *ignore_home) {
	unsigned t = now_ms();
	if (hstate == H_WAIT) {
		if (pr & PSP_CTRL_HOME) h_dialog_begin();
		else if (t - h_t0 > 5000) handover_end("no HOME press in 5 s");
		return hstate != H_OFF;
	}
	if (hstate != H_DIALOG) return 0;
	if (!(b & PSP_CTRL_HOME)) h_released = 1;
	if (!h_evidence) {
		u32 l[4];
		layers(l);
		int changed = sceCtrlGetButtonIntercept(USER_BUTTONS) != h_icpt0;
		for (int i = 0; i < 4; i++) if (l[i] != h_fb0[i] && i != 0 && l[i]) changed = 1;
		if (changed) { h_evidence = 1; h_trigger_step = 0; log_layers("handover: dialog seen,"); }
		else if (h_trigger_step == 1 && t - h_trigger_t > 300) {
			h_trigger_step = 2;
			logs("handover: trigger 2, HOME forced on in the controller data for 50 ms");
			sceCtrlSetButtonIntercept(PSP_CTRL_HOME, SCE_CTRL_MASK_APPLY_BUTTONS);
			sceKernelDelayThread(50000);
			sceCtrlSetButtonIntercept(PSP_CTRL_HOME, SCE_CTRL_MASK_NO_MASK);
			h_released = 0;   /* that synthetic press must not count as "dialog closed" */
			return 1;
		}
		else if (t - h_t0 > 1000) {
			log_layers("handover: no sign of the dialog after 1 s,");
			handover_end("dialog not seen");
			if (b & PSP_CTRL_HOME) *ignore_home = 1;
			return 0;
		}
	}
	int done = (pr & (PSP_CTRL_CIRCLE | PSP_CTRL_CROSS)) || t - h_t0 > HANDOVER_MAX_MS;
	if (h_released && (pr & PSP_CTRL_HOME)) { done = 1; *ignore_home = 1; }
	if (done) {
		handover_end(t - h_t0 > HANDOVER_MAX_MS ? "60 s" : "dialog closed");
		if (b & PSP_CTRL_HOME) *ignore_home = 1;
	}
	return hstate != H_OFF;
}

/* ---- main thread ----------------------------------------------------------------------------------- */

/* ---- the PC link in games ------------------------------------------------------------------------------
 * Developer mode (<home>/dev.txt, home = PSP/GAME/PSPURP or its CAT_ folder): pspurp-link with its developer extras ("dev"), or the old
 * PSPLink when dev.txt says link=psplink; remote input as before. Otherwise the everyday link: the launcher
 * leaves <root>/PSP/PSPURP/link.txt when it had pspurp-link up with the cable in at the launch, and the plugin
 * loads pspurp-link in "user" mode (host0: + its own power callback) into the game. Either way argv[0] = the
 * link's EBOOT (its folder: link.ini / psplink.ini), argv[2] "pspurp" (no sceKernelExitGame hook: quitting a
 * game still goes to the XMB). The launcher loads its own.
 * While a pspurp-link runs here, the "PspurpMenuLink" thread keeps host0:/pspurp-hello (running=game) and
 * host0:/pspurp-journal current, the way the launcher does on the home screen. */
/* owner start / stop: console only, never menu.log (a card write per button burst all session long; 2026-12-05) */
static void owner_log(const char *what) {
	if (tty_ok() && linked((void *)Kprintf)) Kprintf("pspurp_menu: owner: %s\n", what);
}
static int link_here;        /* pspurp-link loaded / found in this game */
static int link_user;        /* ... in user mode */
static char game_id[48];

static void dev_psplink(void) {
	char p[PSPURP_HOME_MAX + 16], mk[48], prx[80], args[320];
	scpy(p, home);
	scat(p, "/dev.txt");
	scpy(mk, root);
	scat(mk, "/PSP/PSPURP/link.txt");
	int dev = exists(p), user = !dev && exists(mk);
	if (!dev && !user) return;
	dev_ours = 1;
	if (dev) {
		dev_mode = 1;
		tty_dev = 1;
		pspurp_remote_set_log(owner_log);   /* owner start/stop in menu.log (the status file is the game's) */
		char t[256];
		SceUID fd = sceIoOpen(p, PSP_O_RDONLY, 0);
		int n = fd >= 0 ? sceIoRead(fd, t, sizeof t - 1) : 0;
		if (fd >= 0) sceIoClose(fd);
		t[n > 0 ? n : 0] = 0;
		dev_ours = !devtxt_wants_psplink(t);   /* pspurp-link unless a link=psplink line asks for the old PSPLink */
	}
	dev_link_owner = dev;
	if (ci_contains(boot_file, home_of("/EBOOT.PBP")) || ci_contains(boot_file, "/PSPLINK/") || ci_contains(boot_file, "/PSPURPLINK/")) {
		dev_link_owner = 0;   /* the launcher / the link's own EBOOT own the link and its sleep handling */
		if (dev) pspurp_remote_start(1);
		return;
	}
	if (!linked((void *)sceKernelFindModuleByName) || !linked((void *)sceKernelLoadModule) ||
	    !linked((void *)sceKernelStartModule)) { logs("link: module imports not linked, no link"); return; }
	if (sceKernelFindModuleByName(dev_ours ? "PSPURPLink" : "PSPLINK")) {
		logs(dev_ours ? "link: pspurp-link already loaded" : "link: PSPLink already loaded");
		link_here = dev_ours;
		if (dev) pspurp_remote_start(1);
		return;
	}
	scpy(prx, root);
	scat(prx, dev_ours ? "/PSP/GAME/PSPURPLINK/pspurp_link.prx" : "/PSP/GAME/PSPLINK/psplink.prx");
	scpy(args, root);
	scat(args, dev_ours ? "/PSP/GAME/PSPURPLINK/EBOOT.PBP" : "/PSP/GAME/PSPLINK/EBOOT.PBP");
	int n = slen(args) + 1;
	scpy(args + n, "host0:/");
	n += slen("host0:/") + 1;
	scpy(args + n, "pspurp");   /* our PSPLink fork: no sceKernelExitGame hook, HOME > quit still goes to the XMB */
	n += slen("pspurp") + 1;
	if (dev_ours) {
		scpy(args + n, dev ? "dev" : "user");
		n += slen(args + n) + 1;
		/* the running game's folder: the link's transfer engine refuses to write into it (XFER.md) */
		if (game_dir[0]) { scpy(args + n, "busy="); scat(args + n, game_dir); n += slen(args + n) + 1; }
	}
	char line[160];
	SceUID id = sceKernelLoadModule(prx, 0, NULL);
	int r = id;
	if (id >= 0) {
		int st = 0;
		r = sceKernelStartModule(id, n, args, &st, NULL);
	}
	scpy(line, !dev_ours ? "dev: PSPLink " : dev ? "link: pspurp-link (dev, own power callback) " : "link: pspurp-link (user, own power callback) ");
	scat(line, prx);
	scat(line, r < 0 ? " failed " : " loaded ");
	scat_hex(line, (u32)r);
	logs(line);
	link_here = dev_ours && r >= 0;
	link_user = link_here && !dev;
	if (dev) pspurp_remote_start(1);
}

/* journal entries from the menu (controls / display edits) */
static SceUID jr_sema = -1;
static volatile unsigned jr_changes;
static void jr_lock(void) { if (jr_sema >= 0) sceKernelWaitSema(jr_sema, 1, 0); }
static void jr_unlock(void) { if (jr_sema >= 0) sceKernelSignalSema(jr_sema, 1); }
static void jr_add(const char *type, const char *file) {
	char fl[PJ_LINE_MAX];
	fl[0] = 0;
	if (game_id[0]) pj_kv(fl, sizeof fl, "game", game_id);
	pj_kv(fl, sizeof fl, "file", file);
	pj_kv(fl, sizeof fl, "by", "menu");
	if (jr_sema >= 0) sceKernelWaitSema(jr_sema, 1, 0);
	int r = pj_append(type, fl);
	if (jr_sema >= 0) sceKernelSignalSema(jr_sema, 1);
	if (r > 0) jr_changes++;
	char l[64] = "journal: ";
	scat_int(l, r);
	scat(l, " ");
	scat(l, type);
	logs(l);
}

static char hello_launcher[24] = "-", card_id[64] = "-";
static unsigned card_free_mb, card_total_mb;
static int hello_build(char *b) {
	b[0] = 0;
	scat(b, "pspurp-hello=1\ncard_id=");
	scat(b, card_id);
	scat(b, "\nlauncher=");
	scat(b, hello_launcher);
	scat(b, "\nmenu=" VERSION "\nlink=");
	SceModule *m = sceKernelFindModuleByName("PSPURPLink");
	if (m) { scat_u(b, m->version[1]); scat(b, "."); scat_u(b, m->version[0]); } else scat(b, "-");
	scat(b, link_user ? "\nlink_mode=user" : "\nlink_mode=dev");
	scat(b, "\nrunning=game\ngame=");
	scat(b, game_id[0] ? game_id : "-");
	scat(b, "\ngame_dir=");
	scat(b, game_dir[0] ? game_dir : "-");
	scat(b, "\neboot=");
	scat(b, boot_file[0] && slen(boot_file) < 200 ? boot_file : "-");
	scat(b, "\ncard_free_mb=");
	if (card_free_mb) scat_u(b, card_free_mb); else scat(b, "-1");   /* 0 = the FAT driver's drifted count: unknown */
	scat(b, "\ncard_total_mb=");
	scat_u(b, card_total_mb);
	int bat = linked((void *)scePowerGetBatteryLifePercent) ? scePowerGetBatteryLifePercent() : -1;
	scat(b, "\nbattery=");
	if (bat < 0) scat(b, "-1"); else scat_u(b, (unsigned)bat);
	scat(b, "\ncharging=");
	scat(b, linked((void *)scePowerIsBatteryCharging) && scePowerIsBatteryCharging() == 1 ? "1" : "0");
	scat(b, "\nac=");
	scat(b, linked((void *)scePowerIsPowerOnline) && scePowerIsPowerOnline() == 1 ? "1" : "0");
	if (jr_sema >= 0) sceKernelWaitSema(jr_sema, 1, 0);
	unsigned head = pj_head(), base = pj_base(), id = pj_id();
	if (jr_sema >= 0) sceKernelSignalSema(jr_sema, 1);
	scat(b, "\njournal_id=");
	scat_u(b, id);
	scat(b, "\njournal_head=");
	scat_u(b, head);
	scat(b, "\njournal_base=");
	scat_u(b, base);
	scat(b, "\npsp_time=");
	scat_u(b, pj_unix_now());
	scat(b, dev_mode ? "\ndev=1\n" : "\ndev=0\n");
	return slen(b);
}
static int link_thread(SceSize args, void *argp) {
	(void)args; (void)argp;
	static char buf[1024];
	unsigned up = 0, hello_t = 0, pushed = 0xFFFFFFFF;
	int ok = 0;
	for (;;) {
		sceKernelDelayThread(500000);
		unsigned t = now_ms();
		/* host0: only on a settled link: up 1.5 s, not within 3 s of a wake, nothing while the game is paused
		 * (a suspended game thread may hold the Memory Stick) or the system is suspending */
		if (paused || power_quiet || (tty_wake_t && (int)(t - tty_wake_t) < 3000) || !(sceUsbGetState() & 0x002)) { up = 0; continue; }
		if (!up) up = t | 1;
		if ((int)(t - up) < 1500) continue;
		if (!ok || (int)(t - hello_t) >= 10000 || pushed != jr_changes) {
			int n = hello_build(buf);
			int r = pj_put_file("host0:/pspurp-hello", buf, n);
			if (r >= 0 && !ok) { pushed = jr_changes - 1; logs("link: PC app answers (hello written)"); }
			ok = r >= 0;
			hello_t = t;
		}
		if (ok && pushed != jr_changes) {
			unsigned c = jr_changes;
			/* the lock only around the Memory Stick reads: a stalled host0: must never hold up jr_add */
			int r = pj_copy_locked("host0:/pspurp-journal", buf, sizeof buf, jr_lock, jr_unlock);
			if (r >= 0) pushed = c;
		}
	}
	return 0;
}
/* before the game is paused: game id, card space, the launcher's version (device.json) */
static void link_prepare(void) {
	jr_sema = sceKernelCreateSema("PspurpMenuJr", 0, 1, 1, NULL);
	pj_set_root(root);
	const char *g = game_dir;
	for (const char *q = game_dir; *q; q++) if (*q == '/') g = q + 1;
	if (game_dir[0]) scpy(game_id, g);
	if (!link_here || in_launcher) return;
	struct { u32 max_clusters, free_clusters, max_sectors, sector_size, sector_count; } di;
	mzero(&di, sizeof di);
	void *pdi = &di;
	char dev[8];
	scpy(dev, root);
	if (sceIoDevctl(dev, 0x02425818, &pdi, sizeof pdi, 0, 0) >= 0) {
		unsigned ckb = di.sector_size * di.sector_count / 1024;
		card_free_mb = di.free_clusters * ckb / 1024;
		card_total_mb = di.max_clusters * ckb / 1024;
	}
	char p[PSPURP_HOME_MAX + 16], t[512];
	scpy(p, home);
	scat(p, "/device.json");
	SceUID fd = sceIoOpen(p, PSP_O_RDONLY, 0);
	int n = fd >= 0 ? sceIoRead(fd, t, sizeof t - 1) : 0;
	if (fd >= 0) sceIoClose(fd);
	t[n > 0 ? n : 0] = 0;
	{   /* PSP/PSPURP/card-id.txt (written by the PC app): first word */
		char cp[64], c[64];
		scpy(cp, root);
		scat(cp, "/PSP/PSPURP/card-id.txt");
		SceUID cf = sceIoOpen(cp, PSP_O_RDONLY, 0);
		int cn = cf >= 0 ? sceIoRead(cf, c, sizeof c - 1) : 0;
		if (cf >= 0) sceIoClose(cf);
		int k = 0;
		while (k < cn && k < 63 && c[k] > ' ') { card_id[k] = c[k]; k++; }
		if (k) card_id[k] = 0;
	}
	static const char K[] = "PSPURP Launcher ";
	for (int i = 0; i + 16 < n; i++) {
		int k = 0;
		while (k < 16 && t[i + k] == K[k]) k++;
		if (k < 16) continue;
		int j = 0;
		while (j < 23 && t[i + 16 + j] && t[i + 16 + j] != '"') { hello_launcher[j] = t[i + 16 + j]; j++; }
		hello_launcher[j] = 0;
		break;
	}
	SceUID th = sceKernelCreateThread("PspurpMenuLink", link_thread, 0x30, 0x1800, 0, NULL);
	if (th >= 0) sceKernelStartThread(th, 0, NULL);
}

/* ---- game exits go back to the launcher (owner 2026-12-06) ---------------------------------------------
 * sceKernelExitGame / sceKernelExitGameWithStatus from a game started from PSPURP (a player's error screen or
 * its failed chain-load, libc exit(), a crash handler, pspurp-link) used to drop to the XMB, and from there only
 * the owner could get back. Both syscalls are patched: in a game (not the launcher itself, launcher present)
 * they LoadExec the launcher (back_to_pspurp, argv[1] pspurp-return=exit) from a kernel thread of our own (its
 * stack, not the caller's small syscall stack); the caller sleeps until the reboot. The system HOME dialog's
 * "Quit game" (hstate H_DIALOG) still goes to the XMB like every PSP game. */
static void *exit_orig, *exit_status_orig;
static int exit_back_thread(SceSize a, void *p) {
	(void)a; (void)p;
	back_tag = "pspurp-return=exit";
	back_to_pspurp();   /* LoadExec; if it fails: sceKernelExitVSHVSH */
	return 0;
}
static int exit_redirect(const char *what) {
	if (in_launcher || !has_launcher || hstate == H_DIALOG || exit_busy++) return 0;
	u32 k1 = pspSdkSetK1(0);
	logs(what);
	log_flush_x(1);
	SceUID th = sceKernelCreateThread("PspurpMenuExit", exit_back_thread, 0x10, 0x4000, 0, NULL);
	if (th < 0 || sceKernelStartThread(th, 0, NULL) < 0) { pspSdkSetK1(k1); return 0; }
	for (;;) sceKernelSleepThread();   /* the LoadExec reboots the kernel */
}
static void exit_hook(void) {
	exit_redirect("exit hook: sceKernelExitGame -> launcher");
	((void (*)(void))exit_orig)();
}
static void exit_status_hook(int status) {
	exit_redirect("exit hook: sceKernelExitGameWithStatus -> launcher");
	((void (*)(int))exit_status_orig)(status);
}
static void exit_hook_install(void) {
	if (in_launcher || !has_launcher) return;
	if (!linked((void *)sctrlHENFindFunction) || !linked((void *)sctrlHENPatchSyscall)) { logs("exit hook: no systemctrl"); return; }
	exit_orig = (void *)sctrlHENFindFunction("sceLoadExec", "LoadExecForUser", 0x05572A5F);
	exit_status_orig = (void *)sctrlHENFindFunction("sceLoadExec", "LoadExecForUser", 0x2AC9954B);
	if (exit_orig) sctrlHENPatchSyscall(exit_orig, (void *)exit_hook);
	if (exit_status_orig) sctrlHENPatchSyscall(exit_status_orig, (void *)exit_status_hook);
	sctrlFlushCache();
	logs(exit_orig ? (exit_status_orig ? "exit hook: on (ExitGame, ExitGameWithStatus)" : "exit hook: on (ExitGame)") : "exit hook: ExitGame not found");
}

/* ---- timed return (PC smoke runs; over WiFi the link stops while a game runs) --------------------------
 * <root>/PSP/PSPURP/return-after.txt "secs=N" (psplink-host launch.sh --back N writes it just before a remote
 * launch): the game started next goes back to the launcher after N s the "Back to PSPURP" way (our players are
 * asked to quit cleanly first). Read and deleted at the game's start; a file older than TIMED_MAX_AGE_S (a
 * launch that never happened) is ignored, the launcher itself leaves it alone (written while it runs). */
#define TIMED_MAX_AGE_S 300
static unsigned timed_ms;   /* 0 = off, else go back once now_ms() reaches it */
static unsigned dt_secs(const ScePspDateTime *t) {   /* ordering + differences within a month (else: "stale") */
	return ((((unsigned)(t->year % 100) * 12 + t->month) * 31 + t->day) * 24 + t->hour) * 3600 + t->minute * 60 + t->second;
}
static void timed_return_load(void) {
	if (in_launcher || !has_launcher) return;
	char p[48];
	scpy(p, root);
	scat(p, "/PSP/PSPURP/return-after.txt");
	SceIoStat st;
	mzero(&st, sizeof st);
	if (sceIoGetstat(p, &st) < 0) return;
	char t[64];
	int n = -1;
	SceUID fd = sceIoOpen(p, PSP_O_RDONLY, 0);
	if (fd >= 0) { n = sceIoRead(fd, t, sizeof t - 1); sceIoClose(fd); }
	sceIoRemove(p);
	t[n > 0 ? n : 0] = 0;
	int secs = cfg_get_int(t, "secs", -1);
	char line[96] = "timed return: ";
	ScePspDateTime now;
	mzero(&now, sizeof now);
	if (linked((void *)sceRtcGetCurrentClockLocalTime) && sceRtcGetCurrentClockLocalTime(&now) >= 0) {
		unsigned a = dt_secs(&now), m = dt_secs(&st.sce_st_mtime);
		if (a < m || a - m > TIMED_MAX_AGE_S) {
			scat(line, "stale return-after.txt ignored, age ");
			scat_int(line, a < m ? -1 : (int)(a - m));
			logs(line);
			return;
		}
	}
	if (secs < 5 || secs > 3600) { scat(line, "bad secs= ignored: "); scat_int(line, secs); logs(line); return; }
	timed_ms = now_ms() + (unsigned)secs * 1000;
	if (!timed_ms) timed_ms = 1;
	scat(line, "back to PSPURP in ");
	scat_int(line, secs);
	scat(line, " s (PC request)");
	logs(line);
}
/* main loop: time up and no HOME dialog / exit under way -> back; never returns once it fires */
static void timed_return_tick(void) {
	if (!timed_ms || (int)(now_ms() - timed_ms) < 0 || hstate != H_OFF || exit_busy) return;
	timed_ms = 0;
	logs("timed return: time is up -> back to PSPURP");
	log_flush_x(1);
	back_tag = "pspurp-return=timed";
	quit_game_then_back();
}

/* ---- a game crash goes back to the launcher (owner 2026-12-10) -----------------------------------------
 * An unhandled CPU exception (bad address, unaligned access, break, ...) froze the PSP: the system's last
 * default exception handler spins with interrupts off, and the owner held the power switch and came back in
 * the XMB. We register a default exception handler in module_start, before the game, its players' own crash
 * handlers (AGS exception.prx: logs, then its own return to the launcher), pspurp-link (crash=1) or PSPLink
 * load: those are registered later, so they come first in the system's chain and keep the crash for themselves.
 * Ours gets what nobody else handles. PSPLink's exception_asm.S (as in pspurp-link) saves the registers, puts
 * the faulting thread in kernel mode and calls psplinkTrap() on it: we log the crash (menu.log: cause, EPC,
 * module + offset, ra, BadVAddr, thread) and LoadExec the launcher (pspurp-return=crash) from a kernel thread
 * of our own, like the exit hook; the faulting thread stays asleep. In the launcher itself, without a launcher
 * on the card or with an exit already under way the thread is only halted (the rest keeps running: HOME works). */
typedef struct {
	unsigned frame[6];
	unsigned r[32];
	unsigned status, lo, hi, badvaddr, cause, epc;
	float fpr[32];
	unsigned fsr, fir, frame_ptr, unused;
	unsigned cop0[15];
	unsigned prid, type;
	int pad;
	float vfpu[128];
} CrashRegs;   /* PSPLink PsplinkRegBlock: the layout exception_asm.S writes */
struct PsplinkContext {
	int valid;
	struct PsplinkContext *pNext;
	CrashRegs regs;
	SceUID thid;
	unsigned drcntl;
	int cont, error;
};
#define CRASH_NCTX 4
struct PsplinkContext g_psplinkContext[CRASH_NCTX] __attribute__((aligned(16)));   /* exception_asm.S's slots */
void psplinkDefaultExHandler(void);
int sceKernelRegisterDefaultExceptionHandler(void *func);
int sceKernelReleaseDefaultExceptionHandler(void *func);
int sceKernelIsIntrContext(void);
static int crash_registered;
static volatile int paths_ready;   /* main_thread found the launcher (has_launcher / in_launcher are valid) */
static volatile struct { SceUID thid; unsigned cause, epc, ra, badvaddr, sp; const char *by; } crash_info;
static volatile int crash_count;
static const char *const crash_cause[16] = { "Interrupt", "TLB modification", "TLB load/inst fetch", "TLB store",
	"Address load/inst fetch", "Address store", "Bus error (instr)", "Bus error (data)", "Syscall", "Breakpoint",
	"Reserved instruction", "Coprocessor unusable", "Arithmetic overflow", "Unknown 13", "Unknown 14", "FPU exception" };
static void crash_where(char *line, const char *tag, unsigned a) {
	scat(line, tag);
	scat_hex(line, a);
	SceModule *m = linked((void *)sceKernelFindModuleByAddress) ? sceKernelFindModuleByAddress(a) : NULL;
	if (m && a >= m->text_addr) {
		char n[28];
		int i = 0;
		while (i < 27 && m->modname[i]) { n[i] = m->modname[i]; i++; }
		n[i] = 0;
		scat(line, " (");
		scat(line, n);
		scat(line, "+");
		scat_hex(line, a - m->text_addr);
		scat(line, ")");
	}
}
/* <root>/PSP/PSPURP/crash.log: the crash lines again, appended, never rotated (menu.log keeps 3 boots, and dev
 * mode boots the launcher more than once after a return: the crashed run's menu.log was gone by then). One
 * "== <date> <game>" header per crash; over CRASH_LOG_MAX the file starts over. Written right before the LoadExec. */
#define CRASH_LOG_MAX 32768
static char crash_rec[1024];
static int crash_rec_n;
/* argv[2] for the launcher ("pspurp-crash=" + the first two crash lines): its launcher.log gets the crash even
 * when the menu could not write (a game holding nearly all user memory is under the card-write floor: cardio.c) */
static char crash_arg[252];
static void crash_arg_add(const char *s) {
	int n = slen(crash_arg);
	while (*s && n < (int)sizeof crash_arg - 1) crash_arg[n++] = *s++;
	crash_arg[n] = 0;
}
static void crash_line(const char *l) {
	logs(l);
	int n = slen(l);
	if (crash_rec_n + n + 2 < (int)sizeof crash_rec) {
		for (int i = 0; i < n; i++) crash_rec[crash_rec_n++] = l[i];
		crash_rec[crash_rec_n++] = '\n';
		crash_rec[crash_rec_n] = 0;
	}
}
static void crash_log_write(void) {
	if (!log_path[0] || !crash_rec_n) return;
	char p[72];
	scpy(p, log_path);
	p[slen(p) - 8] = 0;   /* ".../menu.log" -> ".../" */
	scat(p, "crash.log");
	SceIoStat st;
	mzero(&st, sizeof st);
	int big = sceIoGetstat(p, &st) >= 0 && st.st_size > CRASH_LOG_MAX;
	SceUID fd = sceIoOpen(p, PSP_O_WRONLY | PSP_O_CREAT | (big ? PSP_O_TRUNC : PSP_O_APPEND), 0777);
	if (fd < 0) return;
	char h[PSPURP_HOME_MAX + 120] = "== ";
	ScePspDateTime t;
	mzero(&t, sizeof t);
	if (linked((void *)sceRtcGetCurrentClockLocalTime) && sceRtcGetCurrentClockLocalTime(&t) >= 0) {
		const int v[6] = { t.year, t.month, t.day, t.hour, t.minute, t.second };
		const char *sep[6] = { "", "-", "-", " ", ":", ":" };
		for (int i = 0; i < 6; i++) {
			scat(h, sep[i]);
			if (v[i] < 10) scat(h, "0");
			scat_int(h, v[i]);
		}
	}
	scat(h, " game ");
	scat(h, game_dir[0] ? game_dir : boot_file[0] ? boot_file : "?");
	scat(h, "\n");
	sceIoWrite(fd, h, slen(h));
	sceIoWrite(fd, crash_rec, crash_rec_n);
	sceIoClose(fd);
}
static int crash_thread(SceSize a, void *p) {
	(void)a; (void)p;
	/* a crash in the game's first 1.5 s: main_thread is still finding the launcher */
	for (int i = 0; i < 100 && !paths_ready; i++) sceKernelDelayThread(50000);
	unsigned code = (crash_info.cause >> 2) & 31;
	char line[200] = "crash: ";
	scat(line, code < 16 ? crash_cause[code] : "Unknown");
	SceKernelThreadInfo ti;
	mzero(&ti, sizeof ti);
	ti.size = sizeof ti;
	if (sceKernelReferThreadStatus(crash_info.thid, &ti) >= 0) { scat(line, " in thread "); ti.name[31] = 0; scat(line, ti.name); }
	scat(line, " (caught by ");
	scat(line, crash_info.by);
	scat(line, ")");
	crash_line(line);
	scpy(crash_arg, "pspurp-crash=");
	crash_arg_add(line + 7);   /* after "crash: " */
	scpy(line, "crash:");
	crash_where(line, " epc ", crash_info.epc);
	crash_where(line, " ra ", crash_info.ra);
	scat(line, " badvaddr ");
	scat_hex(line, crash_info.badvaddr);
	scat(line, " sp ");
	scat_hex(line, crash_info.sp);
	crash_line(line);
	crash_arg_add(";");
	crash_arg_add(line + 6);   /* after "crash:" (starts with " epc ") */
	if (!paths_ready || in_launcher || !has_launcher || !exists(launcher) || exit_busy++) {
		crash_line(in_launcher ? "crash: in the launcher -> thread halted" : exit_busy > 1 ? "crash: already leaving -> thread halted"
		                                                                   : "crash: no launcher -> thread halted");
		log_flush_x(1);
		crash_log_write();
		return 0;
	}
	crash_line("crash: -> launcher");
	log_flush_x(1);
	crash_log_write();
	back_tag = "pspurp-return=crash";
	back_extra = crash_arg;
	back_to_pspurp();   /* LoadExec; if it fails: sceKernelExitVSHVSH */
	return 0;
}
/* runs on the faulting thread, kernel mode (exception_asm.S); never returns: the thread stays asleep */
struct PsplinkContext *psplinkTrap(struct PsplinkContext *ctx) {
	if (sceKernelIsIntrContext()) for (;;) {}   /* as PSPLink: nothing can be done from an interrupt */
	ctx->thid = sceKernelGetThreadId();
	asm volatile("mfc0 $v0, $12\n ori $v0, $v0, 1\n mtc0 $v0, $12\n nop\n" ::: "v0");   /* interrupts on */
	if (crash_count++ == 0) {   /* the first crash decides; later ones (other threads) only sleep */
		CrashRegs *r = &ctx->regs;
		crash_info.thid = ctx->thid;
		crash_info.cause = r->cause;
		crash_info.epc = r->epc;
		crash_info.ra = r->r[31];
		crash_info.badvaddr = r->badvaddr;
		crash_info.sp = r->r[29];
		crash_info.by = "pspurp_menu";
		SceUID th = sceKernelCreateThread("PspurpMenuCrash", crash_thread, 0x10, 0x4000, 0, NULL);
		if (th >= 0) sceKernelStartThread(th, 0, NULL);
	}
	for (;;) sceKernelSleepThread();
	return ctx;
}
/* export (library PspurpCrash): a crash handler registered after ours (pspurp-link crash=1 in developer mode: it
 * comes first in the system's chain and halts the thread) hands the crash on once it has reported it, so the PSP
 * still goes back to the launcher the menu's way. r = thid, cause, epc, ra, badvaddr, sp; by = the caller's name.
 * Returns 0: taken (menu.log + launcher, or a halt in the launcher / without one), 1: a crash is already being
 * handled, <0: bad arguments. Runs on the caller's thread (not the faulting one, no interrupt context). */
int pspurpCrashReturn(const unsigned *r, int n, const char *by) {
	if (!r || n < 6 || sceKernelIsIntrContext()) return -1;
	int intr = sceKernelCpuSuspendIntr();
	int first = crash_count++ == 0;
	sceKernelCpuResumeIntr(intr);
	if (!first) return 1;
	crash_info.thid = (SceUID)r[0];
	crash_info.cause = r[1];
	crash_info.epc = r[2];
	crash_info.ra = r[3];
	crash_info.badvaddr = r[4];
	crash_info.sp = r[5];
	crash_info.by = by && by[0] ? by : "?";
	SceUID th = sceKernelCreateThread("PspurpMenuCrash", crash_thread, 0x10, 0x4000, 0, NULL);
	if (th >= 0) sceKernelStartThread(th, 0, NULL);
	return 0;
}
static void crash_hook_install(void) {
	mzero(g_psplinkContext, sizeof g_psplinkContext);
	for (int i = 0; i < CRASH_NCTX - 1; i++) g_psplinkContext[i].pNext = &g_psplinkContext[i + 1];
	crash_registered = sceKernelRegisterDefaultExceptionHandler((void *)psplinkDefaultExHandler) >= 0;
}

static int main_thread(SceSize args, void *argp) {
	(void)args; (void)argp;
	main_thid = sceKernelGetThreadId();
	sceKernelDelayThread(1500000);
	find_paths();
	paths_ready = 1;
	find_game_dir();   /* before the link: it gets the game's folder as busy= */
	dev_psplink();
	link_prepare();
	model_range();
	cfg_load();
	power_cb_register();
	aemu_sleep_unlock();
	devpower_check();

	char line[200] = "PSPURP menu " VERSION " model ";
	scat_int(line, model);
	scat(line, " file ");
	scat(line, boot_file);
	logs(line);
	if (xm_note[0] || xm_rep[0]) {
		static char xl[200];
		scpy(xl, "xmem: ");
		if (slen(xm_note) < 120) scat(xl, xm_note);
		if (xm_rep[0]) {
			scat(xl, " | ");
			int n = slen(xl), i = 0;
			while (xm_rep[i] && n < (int)sizeof xl - 1) xl[n++] = xm_rep[i++];
			xl[n] = 0;
		}
		logs(xl);
	}
	scpy(line, "root ");
	scat(line, root);
	scat(line, has_launcher ? " launcher yes" : " launcher no");
	scat(line, is_ags ? " ags yes" : "");
	scat(line, " brightness ");
	scat_int(line, get_bright());
	scat(line, " saved ");
	scat_int(line, b_saved);
	logs(line);
	{
		char hl[PSPURP_HOME_MAX + 64] = "home ";
		scat(hl, home);
		scat(hl, home_txt ? " (home.txt)" : " (default)");
		scat(hl, in_launcher ? " in launcher" : "");
		scat(hl, is_love ? " love" : "");
		logs(hl);
	}
	exit_hook_install();
	timed_return_load();
	logs(!crash_registered ? "crash hook: not registered" : in_launcher || !has_launcher ? "crash hook: on (halt only)"
	                                                                                    : "crash hook: on (-> launcher)");

	/* everything HOME handling needs; if one is missing we leave HOME to the system */
	void *need[] = { (void *)sceImposeSetHomePopup, (void *)sceImposeGetHomePopup,
	                 (void *)sceCtrlPeekBufferPositive, (void *)sceCtrlSetButtonIntercept,
	                 (void *)sceDisplay_driver_63E22A26, (void *)sceDisplayGetFrameBuf,
	                 (void *)sceDisplayWaitVblankStart, (void *)sceKernelGetThreadmanIdList,
	                 (void *)sceKernelReferThreadStatus, (void *)sceKernelSuspendThread,
	                 (void *)sceKernelResumeThread, (void *)sceKernelAllocPartitionMemory,
	                 (void *)sceKernelGetBlockHeadAddr, (void *)sceKernelFreePartitionMemory,
	                 (void *)sceKernelDcacheWritebackAll, (void *)sceKernelExitVSHVSH };
	int armed = 1;
	for (unsigned i = 0; i < sizeof need / sizeof need[0]; i++)
		if (!linked(need[i])) {
			scpy(line, "import ");
			scat_int(line, (int)i);
			scat(line, " not linked (stub word ");
			scat_hex(line, *(volatile u32 *)need[i]);
			scat(line, ") -> HOME left to the system");
			logs(line);
			armed = 0;
		}
	{
		int st = impose_step(), cur = get_bright();
		if (st >= 0 && cur > 0) stock_level[st] = cur;
		scpy(line, "brightness: stock step ");
		scat_int(line, st);
		scat(line, " level ");
		scat_int(line, cur);
		logs(line);
	}
	if (b_saved > 0) set_bright(b_saved);
	if (armed && sceImposeSetHomePopup(0) < 0) {
		logs("sceImposeSetHomePopup failed -> HOME left to the system");
		armed = 0;
	}
	log_flush();
	if (!armed) {
		/* still re-apply the brightness after sleep below, but never touch HOME */
	}

	unsigned t_start = now_ms(), t_popup = t_start, t_wake = 0;
	unsigned t_home = 0, last_sys = sceKernelGetSystemTimeLow();
	u64 last_rtc = 0;
	int reapplied_boot = 0, home_down = 0, ignore_home = 0;
	if (linked((void *)sceRtcGetCurrentTick)) sceRtcGetCurrentTick(&last_rtc);
	u32 last = pad_now();

	for (;;) {
		sceKernelDelayThreadCB(20000);   /* CB: lets power_cb run */
		if (rebooting) { main_parked = 1; for (;;) sceKernelSleepThread(); }   /* LoadExec: nothing of ours runs into it */
		/* quiet ends 1 s after resume, or 60 s after it began if the suspend never happened */
		static unsigned t_quiet_start;
		if (power_quiet && !t_quiet_start) t_quiet_start = now_ms();
		if (!power_quiet) t_quiet_start = 0;
		if (power_quiet && t_quiet_end && now_ms() >= t_quiet_end) { power_quiet = 0; t_quiet_end = 0; }
		/* developer mode: PSPLink's USB back 1 s after the wake (if the suspend callback came too late to
		 * stop it, the stale link is stopped here first) */
		if (dev_mode && dev_resume_t && (int)(now_ms() - dev_resume_t) >= 1200) {
			dev_resume_t = 0;
			if (dev_link_owner) {
				if (!dev_usb_down) dev_usb_stop();
				if (dev_usb_down) dev_usb_restart();
			}
		}
		/* remote input (host0:) not until 3 s after a wake; it then still wants the link up 1.5 s */
		pspurp_remote_pause(power_quiet || dev_usb_down || (tty_wake_t && (int)(now_ms() - tty_wake_t) < 3000));
		/* no wake came: the suspend never happened (the system timer stands still in a real sleep). Only the switch
		 * (no SUSPENDING / STANDBY): 12 s, like the launcher and pspurp-link (10 s); else 60 s. Before, the switch
		 * set power_suspending too and this never fired: a POWER slide that did not sleep (Slim over WiFi, 2026-12-12)
		 * kept the card lock until the next LoadExec and every link / launcher card write was refused. */
		if (power_quiet && powerquiet_expired(now_ms(), t_quiet_start, power_slept, power_resumed, t_quiet_end)) {
			int slept = power_slept;
			power_quiet = 0;
			power_suspending = 0;
			cardio_set_quiet(0);
			if (pw_card_held) { pw_card_held = 0; cardio_unlock(); }
			if (dev_mode && dev_link_owner && dev_usb_down) dev_usb_restart();
			logs(slept ? "power: quiet timed out (no suspend happened)" : "power: switch without a sleep: card lock released");
		}
		{
			static int last_flags;
			if (power_flags != last_flags) {
				last_flags = power_flags;
				char fl[40] = "power: callback flags ";
				scat_hex(fl, (u32)last_flags);
				logs(fl);   /* buffered; written after resume */
			}
		}
		{   /* PSPLink loaded later (developer mode turned on in the launcher): check once a second */
			static unsigned t_dp;
			if (!devpower && now_ms() - t_dp >= 1000) { t_dp = now_ms(); devpower_check(); }
		}
		if (power_resumed) {
			power_resumed = 0;
			t_quiet_end = now_ms() + 1000;
			t_wake = now_ms() + 1000;
			char pl[96] = "power: resume complete; paused ";
			scat_int(pl, paused);
			scat(pl, " suspended ");
			scat_int(pl, nsusp);
			scat(pl, " in_menu ");
			scat_int(pl, in_menu);
			scat(pl, " shown ");
			scat_int(pl, shown);
			scat(pl, " intercept ");
			scat_hex(pl, sceCtrlGetButtonIntercept(USER_BUTTONS));
			scat(pl, " popup ");
			scat_int(pl, sceImposeGetHomePopup());
			logs(pl);
		}
		unsigned t = now_ms();
		u32 b = pad_now(), pr = b & ~last;
		last = b;
		if (b & 0x00400000) t_screen_btn = t;   /* PSP_CTRL_SCREEN */

		/* woke from sleep? (the RTC ran on, the system timer did not) */
		if (linked((void *)sceRtcGetCurrentTick)) {
			u64 rtc = 0;
			sceRtcGetCurrentTick(&rtc);
			unsigned sys = sceKernelGetSystemTimeLow();
			long long gap = (long long)(rtc - last_rtc) - (long long)(unsigned)(sys - last_sys);
			last_rtc = rtc;
			last_sys = sys;
			if (gap > 3000000LL) {
				t_wake = t + 1000;
				logs("woke from sleep");
			}
		}
		if (b_saved > 0) {
			if (!reapplied_boot && t - t_start > 2500) { set_bright(b_saved); reapplied_boot = 1; }
			if (t_wake && t >= t_wake) { set_bright(b_saved); t_wake = 0; }
		}
		if (!power_quiet) brightness_follow();
		{   /* card writes the guard refused (cardio.c): low memory / lock busy */
			static unsigned rm, rb, tk;
			if (rm != cardio_refused_mem || rb != cardio_refused_busy || tk != cardio_takeovers) {
				rm = cardio_refused_mem; rb = cardio_refused_busy; tk = cardio_takeovers;
				char l[120] = "card: writes refused low memory ";
				scat_u(l, rm); scat(l, ", lock busy "); scat_u(l, rb); scat(l, ", lock taken over "); scat_u(l, tk);
				scat(l, "; free user "); scat_u(l, cardio_user_free_kb()); scat(l, " KB, kernel "); scat_u(l, cardio_kernel_free_kb()); scat(l, " KB");
				logs(l);
				static unsigned tk_named;
				if (tk != tk_named) {   /* who took it over (the holder had ended holding it: a thread killed in a write) */
					tk_named = tk;
					SceKernelThreadInfo ti;
					mzero(&ti, sizeof ti);
					ti.size = sizeof ti;
					char t2[80] = "card: lock last taken over by thread ";
					if (sceKernelReferThreadStatus(cardio_taker, &ti) >= 0) { ti.name[31] = 0; scat(t2, ti.name); }
					else scat(t2, "(gone)");
					logs(t2);
				}
			}
		}
		log_flush();
		timed_return_tick();
		if (!armed || home_disabled_for_good) continue;

		if (hstate != H_OFF) {
			if (handover_tick(b, pr, &ignore_home)) continue;
			last = pad_now();
			continue;
		}
		if (t - t_popup >= 1000) {   /* a game may switch the popup on again */
			t_popup = t;
			if (sceImposeGetHomePopup() != 0) popup(0);
		}
		if (ignore_home) {
			if (!(b & PSP_CTRL_HOME)) { ignore_home = 0; logs("home: released (ignored press over)"); }
			continue;
		}

		int open = 0, system_first = 0;
#ifdef MENU_SELFTEST
		static int selftest_n;   /* three open/close rounds: 12 s, 22 s, 32 s after start */
		if (selftest_n < 3 && t - t_start > 12000u + 10000u * selftest_n) { selftest_n++; open = 1; logs("selftest: opening the menu"); }
#endif
		if (b & PSP_CTRL_HOME) t_home_act = t | 1;
		if (pr & PSP_CTRL_HOME) { home_down = 1; t_home = t; logs("home: down"); }
		else if (home_down && !(b & PSP_CTRL_HOME)) { home_down = 0; open = 1; }
		else if (home_down && t - t_home >= HOLD_MS) {
			home_down = 0;
			logs("home: held 1 s");
			handover_start("HOME held");
			continue;
		}
		if (!open) continue;
		log_flush();

		int act = run_menu(system_first);
		if (act == ACT_BUSY) { log_flush(); continue; }
		if (act == ACT_FAIL) {
			if (paused || shown || ov_block >= 0) finish(0);
			in_menu = 0;
			sceCtrlSetButtonIntercept(USER_BUTTONS, SCE_CTRL_MASK_NO_MASK);
			handover_start("menu failed");
			log_flush();
			continue;
		}
		if (act == ACT_FOREIGN_EXIT) {
			/* START is still held for the other plugin's exit: no wait for the release. Over the launcher the WiFi
			 * link goes down now, as for the system HOME dialog (the launcher restarts it 60 s later if no exit
			 * came); not once the LoadExec runs (the module manager is held then; its own reboot hook stops it) */
			finish(0);
			if (in_launcher && !rebooting) wnet_stop("a plugin's hold-START exit");
			log_flush_x(1);
			if (rebooting) { main_parked = 1; for (;;) sceKernelSleepThread(); }
			continue;
		}
		scpy(line, "action ");
		scat_int(line, act);
		logs(line);
		if (act == ACT_SYSTEM) {
			/* fully closed first (frame, threads, input), Cross released, settings written */
			finish(1);
			cfg_save();
			log_flush();
			handover_start("System menu item");
		} else {
			finish(1);
#ifdef MENU_SELFTEST
			if (act == ACT_RESUME && getenv_chord) { inject_screen_chord(SCE_CTRL_MASK_NO_MASK); logs("selftest: Select+L chord sent"); }
#endif
			if (act == ACT_RESUME && (b = pad_now()) & PSP_CTRL_HOME) { ignore_home = 1; logs("home: still held after close"); }
			if (act == ACT_SCREEN) inject_screen_chord(SCE_CTRL_MASK_NO_MASK);
			else if (act == ACT_BACK) quit_game_then_back();
			else if (act == ACT_SLEEP) {
				cfg_save();
				/* clean state first: menu closed, frame restored, game threads running, input unmasked (all
				 * done by finish(1) above); give the game half a second to run, then ask for sleep */
				sceKernelDelayThreadCB(500000);
				/* no write of ours may be running into the sleep / power-off: wait for the card lock and keep it
				 * (the power callback releases it at resume complete) */
				if (!pw_card_held && cardio_lock(2000)) pw_card_held = 1;
				if (!pw_card_held) logs("sleep: a Memory Stick write still runs after 2 s; asking anyway");
				if (devpower) {   /* PSPLink ran in this power cycle: a sleep would never wake */
					sceIoRemove(devpower_path);
					logs("devpower: Sleep item -> standby (power off) instead of sleep");
					log_flush();
					devpower_off = 1;
					scePowerRequestStandby();
					for (;;) sceKernelDelayThreadCB(100000);
				}
				logs("sleep: requesting suspend");
				log_flush();
				/* from here until resume: no file I/O, no tty writes; our thread just waits (CB) */
				power_quiet = 1;
				if (linked((void *)scePowerRequestSuspend)) scePowerRequestSuspend();
				for (int i = 0; i < 100 && !power_resumed; i++) sceKernelDelayThreadCB(100000);
			}
		}
		cfg_save();
		last = pad_now();
		log_flush();
	}
	return 0;
}

/* XMB instance (vsh.txt / PLUGINS.TXT "vsh,"): re-apply the saved brightness at startup and after sleep,
 * answer the idle dim like in games. No menu, no HOME, no writes. Anything missing -> the thread just ends. */
static int vsh_thread(SceSize args, void *argp) {
	(void)args; (void)argp;
	vsh_mode = 1;
	sceKernelDelayThread(3000000);
	if (!linked((void *)sceDisplayGetBrightness) || !linked((void *)sceDisplaySetBrightness) ||
	    !linked((void *)sceKernelDelayThread))
		return 0;
	scpy(cfg_path, "ms0:/PSP/PSPURP/menu.cfg");
	if (!exists(cfg_path)) scpy(cfg_path, "ef0:/PSP/PSPURP/menu.cfg");
	if (!exists(cfg_path)) return 0;
	model_range();
	cfg_load();
	if (b_saved <= 0) return 0;
	int st = impose_step(), cur = get_bright();
	if (st >= 0 && cur > 0) stock_level[st] = cur;
	set_bright(b_saved);
	u64 last_rtc = 0;
	unsigned last_sys = sceKernelGetSystemTimeLow(), t_wake = 0;
	int rtc_ok = linked((void *)sceRtcGetCurrentTick);
	if (rtc_ok) sceRtcGetCurrentTick(&last_rtc);
	for (;;) {
		sceKernelDelayThread(50000);
		unsigned t = now_ms();
		if (linked((void *)sceCtrlPeekBufferPositive)) {   /* plain read: no developer-mode remote input here */
			SceCtrlData pad;
			mzero(&pad, sizeof pad);
			if (sceCtrlPeekBufferPositive(&pad, 1) > 0 && (pad.Buttons & 0x00400000)) t_screen_btn = t;
		}
		if (rtc_ok) {
			u64 rtc = 0;
			sceRtcGetCurrentTick(&rtc);
			unsigned sys = sceKernelGetSystemTimeLow();
			long long gap = (long long)(rtc - last_rtc) - (long long)(unsigned)(sys - last_sys);
			last_rtc = rtc;
			last_sys = sys;
			if (gap > 3000000LL) t_wake = t + 1000;
		}
		if (t_wake && t >= t_wake) { set_bright(b_saved); t_wake = 0; }
		brightness_follow();
	}
	return 0;
}

/* ---- extra RAM for homebrew (xmem.c, xmemcfg.h) ---------------------------------------------------------
 * A homebrew game whose PARAM.SFO asks for the extended memory of a 64 MB PSP (MEMSIZE=1: all of it, 2: +16 MB)
 * still gets the stock 24 MB user partition where the CFW's unlock does not take (PSP-2000, ARK-4 cIPL with
 * ARK-4 / ARK-5, 2026-12-11: TIC-80 heap 19 MB there, 46+ MB on a Street with PRO). So: decided and done at
 * module_start by xmem_grow (which leaves any unexpected layout alone), while p2 is still entirely free: by the
 * first user-mode module start (sceKernelLibrary) its start thread's stack already sits at p2's top, and p2 can
 * only grow by its free last segment (HW Slim 2026-12-11). The EBOOT is sceKernelInitFileName(): the launcher
 * starts games with their path (sceKernelLoadExecVSHMs2); an empty one is the launcher's restart / a player's
 * return to it. Not in the launcher (left as the CFW sets it up), not on a PSP-1000 (no extra RAM) or Go (its
 * pause feature keeps a game image in the extra RAM), not for UMD / ISO / PSN games (apitype).
 * ON by default; ms0:/PSP/PSPURP/xmem-off.txt switches it off, ms0:/PSP/PSPURP/xmem-on.txt (content: the largest
 * p2 in KB) caps it. MEMSIZE 2 grows by 16 MB at most. p9 keeps 1 MB at p2's new end (xmem.c): growing over all of
 * p9 hung every game (2026-12-11), with the 1 MB kept TIC-80 got 34.7 MB (p2 39 MB) and 46 MB (p2 51 MB) heaps on
 * the Slim and returned to the launcher (HW 2026-12-12). Logged as "xmem: ..." in menu.log.
 * ms0:/PSP/PSPURP/xmem-probe.txt ("grow" / "obs", one boot): also logs the partitions at every later module start,
 * every 2 s in game and at the LoadExec to ms0:/PSP/PSPURP/xmem.log (synchronous writes), for HW diagnosis;
 * "grow" grows for any game boot, whatever its MEMSIZE. */
static int xm_mode;      /* probe: 0 off, 1 observe, 2 grow */
static int xm_uprobe;    /* probe "uprobe": observe + user-mode access test of the extra RAM (xmem_user_probe) */
static int xm_want;      /* 1 / 2 = MEMSIZE of the booted EBOOT: grow; 0 = no */
/* the largest p2 (xmem-on.txt / probe "grow <kb>"; 0 = no cap: up to the next partition less p9's 1 MB) */
static unsigned xm_cap_kb;
static int xm_mods, xm_res;
static STMOD_HANDLER xm_prev;
static void xm_file(const char *tag, const char *s, int trunc) {
	if (!xm_mode) return;
	SceUID fd = sceIoOpen("ms0:/PSP/PSPURP/xmem.log", PSP_O_WRONLY | PSP_O_CREAT | (trunc ? PSP_O_TRUNC : PSP_O_APPEND), 0777);
	if (fd < 0) return;
	char t[16] = "[";
	scat_int(t, (int)(now_ms() / 100));
	scat(t, "] ");
	sceIoWrite(fd, t, slen(t));
	sceIoWrite(fd, tag, slen(tag));
	sceIoWrite(fd, s, slen(s));
	sceIoWrite(fd, "\n", 1);
	sceIoClose(fd);
}
static int xm_on_start(SceModule *mod) {
	static char s[400];
	char tag[64];
	if (xm_mode && xm_mods++ < 48) {
		scpy(tag, "mod ");
		int n = slen(tag);
		for (int i = 0; i < 27 && mod->modname[i]; i++) tag[n++] = mod->modname[i];
		tag[n] = 0;
		scat(tag, mod->attribute & 0x1000 ? " k:" : " u:");
		xmem_snapshot(s, sizeof s);
		xm_file(tag, s, 0);
	}
	return xm_prev ? xm_prev(mod) : 0;
}
static int xm_thread(SceSize a, void *p) {
	(void)a; (void)p;
	static char s[400];
	for (int i = 1; i <= 10; i++) {
		sceKernelDelayThread(2000000);
		xmem_snapshot(s, sizeof s);
		xm_file("t: ", s, 0);
	}
	return 0;
}
/* MEMSIZE of an EBOOT.PBP / PARAM.SFO (-1 none / unreadable) */
static int xm_memsize_of(const char *path) {
	static unsigned char b[2048];
	SceUID fd = sceIoOpen(path, PSP_O_RDONLY, 0);
	if (fd < 0) return -1;
	int n = sceIoRead(fd, b, sizeof b);
	sceIoClose(fd);
	return n > 0 ? xmc_sfo_memsize(b, n) : -1;
}
/* 1 = path is the launcher's EBOOT (<home>/EBOOT.PBP on ms0: or ef0:) */
static int xm_is_launcher(const char *path) {
	static char h[PSPURP_HOME_MAX + 16];
	const char *devs[2] = { "ms0:", "ef0:" };
	for (int d = 0; d < 2; d++) {
		pspurp_home_get(devs[d], h, PSPURP_HOME_MAX);
		scat(h, "/EBOOT.PBP");
		if (slen(path) == slen(h) && ci_contains(path, h)) return 1;
	}
	return 0;
}
/* Probe boots only: a test build of this plugin puts the menu named by the test script back in its place before it
 * grows anything (ms0:/PSP/PSPURP/xmem-restore.prx -> ms0:/SEPLUGINS/pspurp_menu.prx, through a .xm copy and a
 * rename), so the boot after a hang (power cycle) runs that menu. This boot keeps running the loaded test build. */
static void xm_self_restore(char *s) {
	static unsigned char buf[8192];
	const char *src = "ms0:/PSP/PSPURP/xmem-restore.prx", *dst = "ms0:/SEPLUGINS/pspurp_menu.prx",
	           *tmp = "ms0:/SEPLUGINS/pspurp_menu.prx.xm";
	SceUID in = sceIoOpen(src, PSP_O_RDONLY, 0);
	if (in < 0) { scpy(s, "restore: no xmem-restore.prx"); return; }
	int size = (int)sceIoLseek(in, 0, PSP_SEEK_END), tot = 0, n, ok = size > 0;
	sceIoLseek(in, 0, PSP_SEEK_SET);
	SceUID out = ok ? sceIoOpen(tmp, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777) : -1;
	if (out < 0) ok = 0;
	while (ok && (n = sceIoRead(in, buf, sizeof buf)) > 0) { if (sceIoWrite(out, buf, n) != n) ok = 0; tot += n; }
	sceIoClose(in);
	if (out >= 0) sceIoClose(out);
	if (ok && tot == size) {
		sceIoRemove(dst);
		ok = sceIoRename(tmp, dst) >= 0;
		if (ok) sceIoRemove(src);
	} else ok = 0;
	scpy(s, ok ? "restore: menu put back (" : "restore: FAILED (");
	scat_int(s, tot);
	scat(s, " of ");
	scat_int(s, size);
	scat(s, " bytes)");
}
/* the first number in s into *kb (left as is when there is none) */
static void xm_parse_kb(const char *s, unsigned *kb) {
	while (*s && (*s < '0' || *s > '9')) s++;
	if (!*s) return;
	*kb = 0;
	while (*s >= '0' && *s <= '9') *kb = *kb * 10 + (unsigned)(*s++ - '0');
}
static void xm_boot(void) {
	static char s[400], eb[200];
	char b[24] = { 0 };
	int on = !exists("ms0:/PSP/PSPURP/xmem-off.txt");
	SceUID fd = sceIoOpen("ms0:/PSP/PSPURP/xmem-on.txt", PSP_O_RDONLY, 0);
	if (fd >= 0) {
		sceIoRead(fd, b, sizeof b - 1);
		sceIoClose(fd);
		xm_parse_kb(b, &xm_cap_kb);
	}
	const char *f = "ms0:/PSP/PSPURP/xmem-probe.txt";
	fd = sceIoOpen(f, PSP_O_RDONLY, 0);
	if (fd >= 0) {   /* one boot only: "obs" | "grow" [<max p2 KB>, 0 = no cap] */
		for (unsigned i = 0; i < sizeof b; i++) b[i] = 0;
		sceIoRead(fd, b, sizeof b - 1);
		sceIoClose(fd);
		sceIoRemove(f);
		if (!exists(f)) xm_mode = b[0] == 'g' ? 2 : 1;
		if (xm_mode == 1 && b[0] == 'u') xm_uprobe = 1;
		if (xm_mode == 2) xm_parse_kb(b, &xm_cap_kb);
	}
	int api = sceKernelInitApitype(), mdl = linked((void *)sceKernelGetModel) ? sceKernelGetModel() : -1;
	const char *ifn = sceKernelInitFileName();
	PspSysmemPartitionInfo u, x;
	u.size = x.size = sizeof u;
	int q = sceKernelQueryMemoryPartitionInfo(2, &u) >= 0 && sceKernelQueryMemoryPartitionInfo(9, &x) >= 0;
	int ms = -1, game = 0;
	eb[0] = 0;
	if (api != 0x141 && api != 0x152) scpy(xm_note, "not a homebrew boot");
	else if (mdl <= 0 || mdl == 4) scpy(xm_note, "model without usable extra RAM");
	else if (!q || !x.memsize || u.memsize != 24u << 20) {
		scpy(xm_note, "user partition already ");
		scat_int(xm_note, q ? (int)(u.memsize >> 10) : -1);
		scat(xm_note, "k");
	} else if (!ifn || !ifn[0]) scpy(xm_note, "no boot file (the launcher's restart / return): left alone");
	else if (slen(ifn) >= (int)sizeof eb) scpy(xm_note, "boot file name too long");
	else if (xm_is_launcher(ifn)) scpy(xm_note, "the launcher: left alone");
	else {
		scpy(eb, ifn);
		game = 1;
		ms = xm_memsize_of(eb);
		scpy(xm_note, "MEMSIZE ");
		scat_int(xm_note, ms);
		scat(xm_note, " ");
		scat(xm_note, eb);
		if (!on) scat(xm_note, " (off: xmem-off.txt)");
		else if (ms == 1 || ms == 2) xm_want = ms;
	}
	if (xm_mode) {
		scpy(s, xm_mode == 2 ? "grow" : "obs");
		scat(s, " apitype ");
		scat_hex(s, (unsigned)api);
		scat(s, " model ");
		scat_int(s, mdl);
		scat(s, " file ");
		scat(s, ifn ? ifn : "-");
		scat(s, " | ");
		scat(s, xm_note);
		xm_file("xmem probe: ", s, 1);
		xmem_layout(s, sizeof s);
		xm_file("layout:", s, 0);
		xmem_snapshot(s, sizeof s);
		xm_file("module_start:", s, 0);
		char r[96] = "prot";
		static const u32 regs[] = { 0xBC000000, 0xBC000004, 0xBC000008, 0xBC00000C, 0xBC000040, 0xBC000044, 0xBC000048, 0xBC00004C };
		for (unsigned i = 0; i < sizeof regs / sizeof regs[0]; i++) { scat(r, " "); scat_hex(r, *(volatile u32 *)regs[i]); }
		xm_file(r, "", 0);
		xmem_prot_report(s, sizeof s);
		xm_file(s, "", 0);
		xmem_ddr_report(s, sizeof s);
		xm_file(s, "", 0);
		if (xm_uprobe) {   /* "uprobe": user-mode access to p2 (control), p9's RAM and the RAM after it, ascending */
			static const unsigned ua[] = { 0x08A00000, 0x09F00000, 0x0A000100, 0x0A200100, 0x0A5FFF00, 0x0A600100,
			                               0x0A7FFF00, 0x0A800100, 0x0A940100, 0x0AC00100, 0x0AFE0000, 0x0B200100,
			                               0x0B800100, 0x0BAFFF00 };
			xm_file("uprobe: start", "", 0);
			xmem_user_probe(s, sizeof s, ua, sizeof ua / sizeof ua[0]);
			xm_file(s, "", 0);
		}
		if (xm_mode == 1) xm_want = 0;           /* observe only */
		else if (game && !xm_want) xm_want = 1;  /* the probe grows whatever MEMSIZE says */
	}
	if (xm_mode && xm_want) {
		xm_self_restore(s);
		xm_file(s, "", 0);
	}
	if (xm_want) {
		unsigned cap = xm_want == 2 && (!xm_cap_kb || xm_cap_kb > 40960) ? 40960 : xm_cap_kb;   /* MEMSIZE 2: p2 + 16 MB at most */
		xm_res = xmem_grow(xm_rep, sizeof xm_rep, cap);
		if (xm_mode) {
			xm_file("grow: ", xm_rep, 0);
			xmem_snapshot(s, sizeof s);
			xm_file("after:", s, 0);
			xmem_prot_report(s, sizeof s);
			xm_file(s, "", 0);
		}
	}
	if (!xm_mode) return;
	if (linked((void *)sctrlHENSetStartModuleHandler)) xm_prev = sctrlHENSetStartModuleHandler(xm_on_start);
	SceUID th = sceKernelCreateThread("PspurpXmem", xm_thread, 0x30, 0x1000, 0, NULL);
	if (th >= 0) sceKernelStartThread(th, 0, NULL);
}

int module_start(SceSize args, void *argp) {
	(void)args; (void)argp;
	int kc = sceKernelInitKeyConfig();
	if (kc == PSP_INIT_KEYCONFIG_VSH) {
		SceUID th = sceKernelCreateThread("PspurpMenuVsh", vsh_thread, 0x20, 0x1000, 0, NULL);
		if (th >= 0) sceKernelStartThread(th, 0, NULL);
		return 0;
	}
	if (kc != PSP_INIT_KEYCONFIG_GAME) return 0;   /* POPS, updater, apps: nothing */
	xm_boot();
	log_sema = sceKernelCreateSema("PspurpMenuLog", 0, 1, 1, NULL);
	cardio_init();
	crash_hook_install();   /* first, so the game's / players' / links' own handlers (registered later) come first */
	SceUID th = sceKernelCreateThread("PspurpMenu", main_thread, 0x10, 0x2000, 0, NULL);
	if (th >= 0) sceKernelStartThread(th, 0, NULL);
	SceUID wd = sceKernelCreateThread("PspurpMenuWd", watchdog_thread, 0x0F, 0x1000, 0, NULL);
	if (wd >= 0) sceKernelStartThread(wd, 0, NULL);
	return 0;
}

/* Every LoadExec calls module_reboot_phase (3, then 2) of each started kernel module, after the user modules'
 * module_reboot_before and before the user threads are suspended (uOFW loadexec runExec / modulemgr
 * sceKernelRebootPhaseForKernel). A LoadExec someone else started while our menu is open (another plugin's exit,
 * a crash handler): close the menu first so the reboot never runs with the game paused by us, our frame on top,
 * input masked or the card lock held; then our main thread parks. Bounded: <= 1 s, then the watchdog's forced close. */
int module_reboot_phase(int phase, void *argp, int a3, int a4) {
	(void)argp; (void)a3; (void)a4;
	if (xm_mode) {
		static char s[400];
		xmem_snapshot(s, sizeof s);
		xm_file(phase == 3 ? "reboot 3:" : "reboot 2:", s, 0);
	}

	if (phase != 3 || rebooting) return 0;
	rebooting = 1;
	if (sceKernelGetThreadId() == main_thid) return 0;   /* our own LoadExec (Back to PSPURP): the menu is closed then */
	if (!in_menu && !shown && !paused) return 0;          /* main parks at its next tick (20 ms) */
	logs("reboot: LoadExec with the menu open -> closing it first");
	for (int i = 0; i < 40 && !main_parked; i++) sceKernelDelayThread(25000);
	if (!main_parked) {
		resume_game();
		cardio_set_menu_open(0);
		cardio_force_release();
		menu_card_held = 0;
		sceCtrlSetButtonIntercept(USER_BUTTONS, SCE_CTRL_MASK_NO_MASK);
		sceDisplaySetFrameBufferInternal(0, 0, OV_STRIDE, 0, PSP_DISPLAY_SETBUF_NEXTFRAME);
		shown = 0;
		in_menu = 0;
		logs("reboot: menu thread did not close in 1 s -> forced closed");
	}
	return 0;
}

int module_stop(SceSize args, void *argp) {
	(void)args; (void)argp;
	if (pw_slot >= 0 && linked((void *)scePowerUnregisterCallback)) scePowerUnregisterCallback(pw_slot);
	pw_slot = -1;
	if (crash_registered) sceKernelReleaseDefaultExceptionHandler((void *)psplinkDefaultExHandler);
	crash_registered = 0;
	return 0;
}
