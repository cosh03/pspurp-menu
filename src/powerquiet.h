/* the menu's power quiet (main.c): from a suspend-side power event until 1 s after the wake, no I/O and the card lock
 * held. When no wake comes the suspend never happened (the system timer stands still in a real sleep), so the quiet
 * ends: after 12 s when only the POWER switch was seen (the launcher and pspurp-link give up at 10 s), after 60 s when
 * a SUSPENDING / STANDBY event came. Not once the wake is in (resumed / end set: the normal 1 s end runs). */
#ifndef PSPURP_POWERQUIET_H
#define PSPURP_POWERQUIET_H
#define POWERQUIET_SWITCH_MS 12000u
#define POWERQUIET_SUSPEND_MS 60000u
static inline int powerquiet_expired(unsigned now, unsigned start, int slept, int resumed, unsigned end) {
	return start && !end && !resumed && now - start > (slept ? POWERQUIET_SUSPEND_MS : POWERQUIET_SWITCH_MS);
}
#endif
