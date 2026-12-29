/* host test: the card lock's takeover (src/cardio.c). Regression (Street 2026-12-19, Vacant): the game's audio
 * watchdog killed its mixer thread in a card write after a 75 s HOME menu; a holder that is gone must hand the lock to
 * the next waiter (once, to one waiter), a holder that is only suspended / waiting or unreadable must not, and a
 * try-once caller (the game's main-loop retries) heals it too. */
#include <stdio.h>
#include "fakepsp/fakepsp.h"
SceUID __real_sceIoOpen(const char *f, int fl, SceMode m) { return sceIoOpen(f, fl, m); }
int __real_sceIoClose(SceUID fd) { return sceIoClose(fd); }
int __real_sceIoWrite(SceUID fd, const void *d, SceSize n) { return sceIoWrite(fd, d, n); }
int __real_sceIoRemove(const char *f) { return sceIoRemove(f); }
int __real_sceIoRename(const char *a, const char *b) { return sceIoRename(a, b); }
int __real_sceIoMkdir(const char *a, SceMode m) { return sceIoMkdir(a, m); }
int __real_sceIoRmdir(const char *a) { return sceIoRmdir(a); }
#include "../src/cardio.c"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
enum { MENU = 2, MIXER = 3, MAIN = 4, OTHER = 5 };

int main(void) {
	for (int t = 1; t < FK_MAXT; t++) fk_status[t] = PSP_THREAD_RUNNING;
	cardio_init();
	/* the menu holds it (open), a game thread waits 1 s: no takeover, refused */
	fk_me = MENU; CHECK(cardio_lock(2000));
	fk_me = MIXER; CHECK(!cardio_lock(1000)); CHECK(cardio_takeovers == 0);
	/* holder suspended / waiting: alive */
	fk_status[MENU] = PSP_THREAD_WAITING | PSP_THREAD_SUSPEND; CHECK(!cardio_lock(600)); CHECK(cardio_takeovers == 0);
	/* the status call fails for another reason than "no such thread": alive (no second writer) */
	fk_refer_err[MENU] = (int)0x80020001; CHECK(!cardio_lock(600)); CHECK(!cardio_lock(0)); CHECK(cardio_takeovers == 0);
	fk_refer_err[MENU] = 0; fk_status[MENU] = PSP_THREAD_RUNNING;
	fk_me = MENU; cardio_unlock(); CHECK(fk_sema[0] == 1);

	/* the mixer takes it and is killed in the write (deleted): the main thread's wait takes it over, once */
	fk_me = MIXER; CHECK(cardio_lock(1000)); CHECK(fk_sema[0] == 0);
	fk_status[MIXER] = 0;
	fk_me = MAIN; unsigned long long w0 = fk_waited_us;
	CHECK(cardio_lock(1000)); CHECK(cardio_takeovers == 1); CHECK(cardio_taker == MAIN);
	CHECK(fk_waited_us - w0 <= 500000);   /* the first wait slice, not the whole timeout */
	CHECK(fk_intr == 0);                  /* interrupts back on */
	/* the count it took is the taker's: an unlock frees the lock for everybody */
	cardio_unlock(); CHECK(fk_sema[0] == 1);
	fk_me = OTHER; CHECK(cardio_lock(0)); cardio_unlock();
	fk_me = MENU; CHECK(cardio_lock(0)); cardio_unlock(); CHECK(fk_sema[0] == 1); CHECK(cardio_takeovers == 1);

	/* an ended holder (stopped, not deleted) and a try-once caller: taken over without any wait */
	fk_status[MIXER] = PSP_THREAD_RUNNING;
	fk_me = MIXER; CHECK(cardio_lock(0)); CHECK(cardio_lock(0)); /* recursive */ fk_status[MIXER] = PSP_THREAD_STOPPED;
	fk_me = MAIN; w0 = fk_waited_us; CHECK(cardio_lock(0)); CHECK(fk_waited_us == w0); CHECK(cardio_takeovers == 2);
	CHECK(depth == 1);                    /* the dead holder's recursion is not inherited */
	cardio_unlock(); CHECK(fk_sema[0] == 1); CHECK(owner == 0);
	/* the dead thread's late unlock (impossible, but a stale id) does nothing */
	fk_me = MIXER; cardio_unlock(); CHECK(fk_sema[0] == 1);

	/* the watchdog's rescue still frees a stuck menu */
	fk_me = MENU; CHECK(cardio_lock(0)); cardio_force_release(); CHECK(fk_sema[0] == 1); CHECK(owner == 0);
	printf(fails ? "host_cardio: %d FAILED\n" : "host_cardio: ok\n", fails);
	return fails != 0;
}
