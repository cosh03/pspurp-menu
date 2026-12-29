/* Hardware test for the crash hook: a user-mode game that faults a few seconds after start.
 * With pspurp_menu.prx active and a PSPURP launcher on the card the PSP must come back to the launcher
 * (launcher.log: return=crash; menu.log: "crash: <cause> in thread user_main", "crash: -> launcher").
 * <game dir>/mode.txt picks the fault (first byte; missing = 's'):
 *   s  store to address 0            l  load from address 0
 *   k  store to kernel memory 0x88000000 (address error in user mode)
 *   j  jump to address 0             b  break instruction
 * Each step goes to <game dir>/crashtest.log (open/append/close) and the screen; the delay is fixed
 * (6 s: the menu finds its paths at 1.5 s). */
#include <pspkernel.h>
#include <pspdebug.h>
#include <string.h>
PSP_MODULE_INFO("PSPURPCrashTest", 0, 1, 0);
PSP_MAIN_THREAD_ATTR(PSP_THREAD_ATTR_USER);
static char dir[256] = "ms0:/PSP/GAME/PSPURPCRASH";
volatile int sink;   /* mode l: the load's target */
static void step(const char *s) {
	char p[300];
	strcpy(p, dir); strcat(p, "/crashtest.log");
	SceUID fd = sceIoOpen(p, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_APPEND, 0777);
	if (fd >= 0) { sceIoWrite(fd, s, strlen(s)); sceIoWrite(fd, "\n", 1); sceIoClose(fd); }
	pspDebugScreenPrintf("%s\n", s);
}
int main(int argc, char **argv) {
	pspDebugScreenInit();
	if (argc > 0 && argv[0] && strlen(argv[0]) < sizeof dir) {   /* .../EBOOT.PBP -> its folder */
		char *e = strrchr(argv[0], '/');
		if (e && e - argv[0] > 4) { memcpy(dir, argv[0], e - argv[0]); dir[e - argv[0]] = 0; }
	}
	char mode = 's', p[300], line[80];
	strcpy(p, dir); strcat(p, "/mode.txt");
	SceUID fd = sceIoOpen(p, PSP_O_RDONLY, 0);
	if (fd >= 0) { if (sceIoRead(fd, &mode, 1) != 1) mode = 's'; sceIoClose(fd); }
	strcpy(line, "PSPURP crash test: start, mode ");
	line[strlen(line) + 1] = 0; line[strlen(line)] = mode;
	step(line);
	sceKernelDelayThread(6000000);
	step("faulting now");
	static volatile int *volatile bad;
	switch (mode) {
	case 'l': bad = 0; sink = *bad; break;
	case 'k': bad = (volatile int *)0x88000000; *bad = 0x1234; break;
	case 'j': { void (*volatile f)(void) = 0; f(); break; }
	case 'b': asm volatile("break"); break;
	default: bad = 0; *bad = 0x1234; break;
	}
	step("still here? (no exception)");
	sceKernelSleepThread();
	return 0;
}
