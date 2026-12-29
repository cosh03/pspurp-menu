/* The PSPURP card-write lock (2026-12-05, "lost free space" hunt) and the menu's own Memory Stick write guard.
 *
 * One lock for every Memory Stick writer of PSPURP's own code on the PSP: this plugin, the launcher (a user-mode
 * EBOOT: the syscall exports below) and pspurp-link (kernel: sctrlHENFindFunction). Held for each single write call
 * (open-for-write, write, close of a written file, remove, rename, mkdir, rmdir, chstat), never across idle time.
 * The menu takes it before it opens (no write is half done when it takes memory for its overlay and pauses the
 * launcher / game) and keeps it until it has closed again; a sleep / standby is only asked for while it is held.
 *
 * Why: the card lost ALL its free space in one orphaned cluster chain three times on 2026-12-04 (games, low memory)
 * and again on 2026-12-05 18:05 on the launcher's home screen with HOME pressed a few times (menu open / close over
 * the launcher). The FAT driver leaves that chain when a write fails inside it (it allocates from its free-cluster
 * hint until nothing is left and never writes the directory entry or FSInfo); memory running short in the middle of
 * a write reproduced it (lowmem2). The guard makes sure no write starts while user memory is below CARDIO_USER_FLOOR
 * or kernel memory below CARDIO_KERNEL_FLOOR, and that no write is running while the menu pauses threads, takes
 * its overlay memory or asks for a power change.
 *
 * The recursion is per thread (the menu's main thread writes its settings while it holds the lock for the open
 * menu). A holder thread that is gone (killed with its game) is noticed by the waiters and the lock taken over. */
#include <pspkernel.h>
#include <pspsdk.h>
#include <pspiofilemgr.h>
#include <pspsysmem_kernel.h>
#include <pspthreadman_kernel.h>
#include "cardio.h"

static SceUID sema = -1;
static volatile SceUID owner;
static volatile int depth;
static volatile int menu_open, quiet;
static volatile unsigned coop_t;
volatile unsigned cardio_refused_mem, cardio_refused_busy, cardio_takeovers;
volatile int cardio_taker;     /* the thread that took the lock over last (menu.log names it) */

static unsigned ms_now(void) { return sceKernelGetSystemTimeLow() / 1000; }

void cardio_init(void) {
	if (sema < 0) sema = sceKernelCreateSema("PspurpCard", 0, 1, 1, NULL);
}

/* 0 only for a thread that is gone (deleted, ended, killed); a suspended or waiting holder is alive, and so is one the
 * status call can not read for another reason (a false "gone" would let two writers into the card at once) */
static int owner_alive(SceUID t) {
	SceKernelThreadInfo info;
	char *c = (char *)&info;
	for (unsigned i = 0; i < sizeof info; i++) c[i] = 0;
	info.size = sizeof info;
	int r = sceKernelReferThreadStatus(t, &info);
	if (r < 0) return r != (int)0x80020198;   /* SCE_KERNEL_ERROR_UNKNOWN_THID */
	return !(info.status & (PSP_THREAD_STOPPED | PSP_THREAD_KILLED));
}

/* ms < 0: wait as long as it takes, 0: try once, > 0: at most ms. 1 = held (once more by this thread) */
int cardio_lock(int ms) {
	if (sema < 0) return 1;
	SceUID me = sceKernelGetThreadId();
	if (owner == me) { depth++; return 1; }
	unsigned t0 = ms_now();
	for (;;) {
		int r;
		if (ms == 0) r = sceKernelPollSema(sema, 1);
		else {
			int left = ms < 0 ? 500 : ms - (int)(ms_now() - t0);
			if (left <= 0) return 0;
			SceUInt to = (left > 500 ? 500 : left) * 1000;
			r = sceKernelWaitSema(sema, 1, &to);
		}
		if (r >= 0) { owner = me; depth = 1; return 1; }
		/* a holder that is gone (a game thread killed with its game, or by its own watchdog in a write) never gives
		 * it back: checked by a try-once too, so retries that never wait still heal it */
		SceUID o = owner;
		if (o && o != me && !owner_alive(o)) {
			int f = sceKernelCpuSuspendIntr();   /* one waiter wins (two could see the same dead holder) */
			int won = owner == o;
			if (won) { owner = me; depth = 1; cardio_takeovers++; cardio_taker = me; }
			sceKernelCpuResumeIntr(f);
			if (won) return 1;   /* the sema count the dead holder took is ours now */
		}
		if (ms == 0) return 0;
	}
}

void cardio_unlock(void) {
	if (sema < 0) return;
	if (owner != sceKernelGetThreadId() || depth <= 0) return;
	if (--depth == 0) { owner = 0; sceKernelSignalSema(sema, 1); }
}

/* the watchdog's rescue: the menu thread is stuck, whatever it held goes */
void cardio_force_release(void) {
	if (sema < 0 || !owner) return;
	owner = 0; depth = 0;
	sceKernelSignalSema(sema, 1);
}

void cardio_set_menu_open(int on) { menu_open = on; }
void cardio_set_quiet(int on) { quiet = on; }
int cardio_coop_recent(void) { unsigned t = coop_t; return t && (int)(ms_now() - t) < 3000; }
int cardio_held_by_me(void) { return sema >= 0 && owner == sceKernelGetThreadId(); }

unsigned cardio_user_free_kb(void) { return sceKernelPartitionTotalFreeMemSize(2) / 1024; }
unsigned cardio_kernel_free_kb(void) { return sceKernelPartitionTotalFreeMemSize(1) / 1024; }
int cardio_mem_ok(void) { return cardio_user_free_kb() >= CARDIO_USER_FLOOR_KB && cardio_kernel_free_kb() >= CARDIO_KERNEL_FLOOR_KB; }

/* ---- exports (library PspurpCard, user-callable syscalls; pspurp-link finds them with sctrlHENFindFunction) ---- */
int pspurpCardLock(int ms) {
	u32 k1 = pspSdkSetK1(0);
	int r = cardio_lock(ms);
	pspSdkSetK1(k1);
	return r;
}
void pspurpCardUnlock(void) {
	u32 k1 = pspSdkSetK1(0);
	cardio_unlock();
	pspSdkSetK1(k1);
}
/* bit 0: the menu is open (a cooperating launcher idles: no input, no writes); bit 1: a sleep / standby is under
 * way. coop = 1: the caller (the launcher, every frame) pauses itself while bit 0 is set, so the menu does not
 * suspend its threads */
int pspurpCardState(int coop) {
	if (coop) coop_t = ms_now() | 1;
	return (menu_open ? 1 : 0) | (quiet ? 2 : 0);
}

/* ---- the menu's own writes (linked with --wrap) ---- */
SceUID __real_sceIoOpen(const char *file, int flags, SceMode mode);
int __real_sceIoClose(SceUID fd);
int __real_sceIoWrite(SceUID fd, const void *data, SceSize size);
int __real_sceIoRemove(const char *file);
int __real_sceIoRename(const char *oldname, const char *newname);
int __real_sceIoMkdir(const char *dir, SceMode mode);
int __real_sceIoRmdir(const char *path);

static int lc(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static int starts(const char *p, const char *w) { while (*w) if (lc(*p++) != *w++) return 0; return 1; }
static int is_card(const char *p) {
	return p && !starts(p, "host") && !starts(p, "flash") && !starts(p, "disc") && !starts(p, "umd") && !starts(p, "tty");
}
#define NFD 8
static volatile SceUID wfd[NFD];
static void fd_add(SceUID fd) { for (int i = 0; i < NFD; i++) if (!wfd[i]) { wfd[i] = fd; return; } }
static int fd_has(SceUID fd) { if (fd <= 0) return 0; for (int i = 0; i < NFD; i++) if (wfd[i] == fd) return 1; return 0; }
static void fd_del(SceUID fd) { for (int i = 0; i < NFD; i++) if (wfd[i] == fd) wfd[i] = 0; }

static int begin(void) {
	if (!cardio_mem_ok()) { cardio_refused_mem++; return (int)CARDIO_ERR_MEM; }
	if (!cardio_lock(CARDIO_MENU_WAIT_MS)) { cardio_refused_busy++; return (int)CARDIO_ERR_BUSY; }
	return 0;
}

SceUID __wrap_sceIoOpen(const char *file, int flags, SceMode mode) {
	if (!is_card(file) || !(flags & (PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC | PSP_O_APPEND)))
		return __real_sceIoOpen(file, flags, mode);
	int e = begin();
	if (e) return e;
	SceUID fd = __real_sceIoOpen(file, flags, mode);
	if (fd > 0) fd_add(fd);
	cardio_unlock();
	return fd;
}
int __wrap_sceIoWrite(SceUID fd, const void *data, SceSize size) {
	if (!fd_has(fd)) return __real_sceIoWrite(fd, data, size);
	int e = begin();
	if (e) return e;
	int r = __real_sceIoWrite(fd, data, size);
	cardio_unlock();
	return r;
}
int __wrap_sceIoClose(SceUID fd) {
	if (!fd_has(fd)) return __real_sceIoClose(fd);
	int got = cardio_lock(CARDIO_MENU_WAIT_MS * 3);   /* a close must happen: done even without the lock */
	int r = __real_sceIoClose(fd);
	fd_del(fd);
	if (got) cardio_unlock();
	return r;
}
#define GUARD1(call) do { if (!is_card(a)) return call; int e = begin(); if (e) return e; int r = call; cardio_unlock(); return r; } while (0)
int __wrap_sceIoRemove(const char *a) { GUARD1(__real_sceIoRemove(a)); }
int __wrap_sceIoRename(const char *a, const char *b) { GUARD1(__real_sceIoRename(a, b)); }
int __wrap_sceIoMkdir(const char *a, SceMode m) { GUARD1(__real_sceIoMkdir(a, m)); }
int __wrap_sceIoRmdir(const char *a) { GUARD1(__real_sceIoRmdir(a)); }
