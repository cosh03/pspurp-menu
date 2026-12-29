/* PSPURP card-write lock + the menu's Memory Stick write guard (cardio.c) */
#ifndef PSPURP_CARDIO_H
#define PSPURP_CARDIO_H

#define CARDIO_USER_FLOOR_KB 1024     /* below it no card write starts (HW 2026-12-04: the card broke near 1 MB) */
#define CARDIO_KERNEL_FLOOR_KB 64
#define CARDIO_MENU_WAIT_MS 1000
#define CARDIO_ERR_MEM 0x80020190u    /* SCE_KERNEL_ERROR_NO_MEMORY */
#define CARDIO_ERR_BUSY 0x80010010u   /* EBUSY */

void cardio_init(void);
int  cardio_lock(int ms);
void cardio_unlock(void);
void cardio_force_release(void);
void cardio_set_menu_open(int on);
void cardio_set_quiet(int on);
int  cardio_coop_recent(void);
int  cardio_held_by_me(void);
int  cardio_mem_ok(void);
unsigned cardio_user_free_kb(void);
unsigned cardio_kernel_free_kb(void);
extern volatile unsigned cardio_refused_mem, cardio_refused_busy, cardio_takeovers;
extern volatile int cardio_taker;   /* SceUID of the thread that took the lock over last */

int  pspurpCardLock(int ms);
void pspurpCardUnlock(void);
int  pspurpCardState(int coop);
#endif
