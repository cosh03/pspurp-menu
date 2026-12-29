/* host test: src/powerquiet.h. Regression (Slim 2026-12-12): a POWER slide that did not sleep kept the card lock
 * (power_suspending was set by the switch too, and the 60 s timeout wanted it 0): link and launcher card writes were
 * refused until the next LoadExec. */
#include <stdio.h>
#include "../src/powerquiet.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

int main(void) {
	unsigned s = 4000000000u;   /* near the 32-bit wrap: now - start must still work */
	CHECK(!powerquiet_expired(s + 11000, s, 0, 0, 0));    /* switch only: still waiting at 11 s */
	CHECK(powerquiet_expired(s + 12001, s, 0, 0, 0));     /* switch only: released after 12 s */
	CHECK(powerquiet_expired(s + 400000000u, s, 0, 0, 0));/* across the wrap */
	CHECK(!powerquiet_expired(s + 30000, s, 1, 0, 0));    /* a suspend started: 60 s */
	CHECK(powerquiet_expired(s + 60001, s, 1, 0, 0));
	CHECK(!powerquiet_expired(s + 90000, s, 0, 1, 0));    /* the wake came: the normal end runs */
	CHECK(!powerquiet_expired(s + 90000, s, 1, 0, s + 1000)); /* end already set */
	CHECK(!powerquiet_expired(s + 90000, 0, 0, 0, 0));    /* not started */
	printf(fails ? "host_powerquiet: %d FAILED\n" : "host_powerquiet: ok\n", fails);
	return fails != 0;
}
