/* host test: dev.txt link choice (src/devtxt.h) */
#include <stdio.h>
#include "../src/devtxt.h"
static int fails;
static void t(const char *txt, int want) {
	int got = devtxt_wants_psplink(txt);
	if (got != want) { fails++; printf("FAIL want %d got %d: [%s]\n", want, got, txt); }
}
int main(void) {
	/* the launcher's own file (devlink_set): its comment names link=psplink, the setting is pspurp-link */
	t("# PSPURP developer mode: pspurp-link with its developer extras (shell, tty, crash capture). Delete this\n"
	  "# file to turn it off. A line link=psplink loads the old PSPLink (ms0:/PSP/GAME/PSPLINK) instead.\n"
	  "link=pspurp-link\n", 0);
	t("", 0);
	t("\n", 0);
	t("link=psplink\n", 1);
	t("link=psplink", 1);
	t("link=psplink\r\n", 1);
	t("link=psplink/ \r\n", 1);
	t("# c\nlink=psplink\n", 1);
	t("link=psplink2\n", 0);
	t("link=pspurp-link\n", 0);
	t("xlink=psplink\n", 0);
	t(" link=psplink\n", 0);          /* the launcher needs it at the line start too */
	t("# link=psplink\n", 0);
	t("link=psplink\nlink=pspurp-link\n", 0);   /* the last one wins, as in the launcher */
	t("link=pspurp-link\nlink=psplink\n", 1);
	t("link=\n", 0);
	t("link", 0);
	printf("%s (%d failures)\n", fails ? "FAIL" : "ok", fails);
	return fails != 0;
}
