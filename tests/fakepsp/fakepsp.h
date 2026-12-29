/* Host stand-in for the PSP kernel calls the card locks use (cardio.c, pspurp_cardlock.c, lastrun.c, cardfile.c): one
 * real host thread, "threads" are ids the test switches (fk_me), semaphores are counters, a wait on a taken one
 * advances the fake clock by its timeout and times out, thread status comes from a table, files are counted, not
 * written. Same file in pspurp-menu tests/fakepsp and pspurp-love tests/native_c/fakepsp. */
#ifndef FAKEPSP_H
#define FAKEPSP_H
#include <string.h>
typedef int SceUID; typedef unsigned SceUInt; typedef unsigned SceSize; typedef int SceMode; typedef unsigned u32;
typedef long long SceOff;
#define PSP_O_RDONLY 1
#define PSP_O_WRONLY 2
#define PSP_O_RDWR 3
#define PSP_O_APPEND 0x100
#define PSP_O_CREAT 0x200
#define PSP_O_TRUNC 0x400
#define PSP_SEEK_END 2
#define PSP_THREAD_RUNNING 1
#define PSP_THREAD_READY 2
#define PSP_THREAD_WAITING 4
#define PSP_THREAD_SUSPEND 8
#define PSP_THREAD_STOPPED 16
#define PSP_THREAD_KILLED 32
#define FK_TIMEOUT ((int)0x800201A8)
#define FK_UNKNOWN_THID ((int)0x80020198)
typedef struct { SceSize size; char name[32]; unsigned attr; int status; } SceKernelThreadInfo;
typedef struct SceKernelSemaOptParam SceKernelSemaOptParam;

#define FK_MAXT 16
#define FK_MAXS 16
static unsigned long long fk_us = 1000000;          /* the clock */
static SceUID fk_me = 1;                             /* the running "thread" */
static int fk_status[FK_MAXT];                       /* per thread id: 0 = deleted, else PSP_THREAD_* bits */
static int fk_refer_err[FK_MAXT];                    /* != 0: ReferThreadStatus fails with it */
static int fk_sema[FK_MAXS], fk_nsema;
static unsigned long long fk_waited_us;              /* total time spent in timed-out waits */
static int fk_writes, fk_intr;

static inline SceUID sceKernelCreateSema(const char *n, int a, int init, int max, void *o) { (void)n; (void)a; (void)max; (void)o; fk_sema[fk_nsema] = init; return 100 + fk_nsema++; }
static inline int sceKernelPollSema(SceUID s, int n) { if (fk_sema[s - 100] >= n) { fk_sema[s - 100] -= n; return 0; } return (int)0x80020199; }
static inline int sceKernelWaitSema(SceUID s, int n, SceUInt *to) {
	if (fk_sema[s - 100] >= n) { fk_sema[s - 100] -= n; return 0; }
	unsigned t = to ? *to : 1000000;   /* no timeout: a test bug if it would block; 1 s and give up */
	fk_us += t; fk_waited_us += t; return FK_TIMEOUT;
}
static inline int sceKernelSignalSema(SceUID s, int n) { fk_sema[s - 100] += n; return 0; }
static inline SceUID sceKernelGetThreadId(void) { return fk_me; }
static inline int sceKernelReferThreadStatus(SceUID t, SceKernelThreadInfo *i) {
	if (t <= 0 || t >= FK_MAXT) return FK_UNKNOWN_THID;
	if (fk_refer_err[t]) return fk_refer_err[t];
	if (!fk_status[t]) return FK_UNKNOWN_THID;
	i->status = fk_status[t]; strcpy(i->name, "t"); return 0;
}
static inline unsigned long long sceKernelGetSystemTimeWide(void) { return fk_us; }
static inline unsigned sceKernelGetSystemTimeLow(void) { return (unsigned)fk_us; }
static inline int sceKernelDelayThread(SceUInt us) { fk_us += us; return 0; }
static inline int sceKernelSleepThread(void) { return 0; }
static inline int sceKernelCpuSuspendIntr(void) { return ++fk_intr; }
static inline void sceKernelCpuResumeIntr(int f) { (void)f; fk_intr--; }
static inline SceSize sceKernelTotalFreeMemSize(void) { return 8u << 20; }
static inline SceSize sceKernelPartitionTotalFreeMemSize(int p) { (void)p; return 8u << 20; }
static inline void sceKernelExitGame(void) { }
static inline u32 pspSdkSetK1(u32 k) { return k; }
static inline SceUID sceIoOpen(const char *f, int fl, SceMode m) { (void)f; (void)fl; (void)m; return 3; }
static inline int sceIoWrite(SceUID fd, const void *d, SceSize n) { (void)d; if (fd != 1) fk_writes++; return (int)n; }
static inline int sceIoClose(SceUID fd) { (void)fd; return 0; }
static inline int sceIoLseek32(SceUID fd, int o, int w) { (void)fd; (void)o; (void)w; return 0; }
static inline int sceIoRemove(const char *f) { (void)f; return 0; }
static inline int sceIoRename(const char *a, const char *b) { (void)a; (void)b; return 0; }
static inline int sceIoMkdir(const char *a, SceMode m) { (void)a; (void)m; return 0; }
static inline int sceIoRmdir(const char *a) { (void)a; return 0; }
static inline int sceIoSync(const char *d, unsigned f) { (void)d; (void)f; return 0; }
#endif
