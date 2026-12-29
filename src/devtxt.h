/* dev.txt (developer mode flag, written by the launcher's devlink_set) parsing shared with the host test.
 * Same rule as the launcher (pspurp-launcher src/devlink.c devlink_dir): line by line, a line starting with "link="
 * whose value (trailing CR/LF/spaces/'/' cut) is "psplink" asks for the old PSPLink; the last link= line wins;
 * comment lines never count. The launcher writes a comment that mentions "link=psplink" (HW Street 2026-12-11:
 * a whole-file substring match loaded the old PSPLink into every game, so no pspurp-link / hello in games). */
#pragma once
static int devtxt_wants_psplink(const char *t) {
	static const char key[] = "link=", val[] = "psplink";
	int want = 0;
	while (*t) {
		const char *s = t, *e;
		while (*t && *t != '\n') t++;
		e = t;
		if (*t) t++;
		while (e > s && (e[-1] == '\r' || e[-1] == ' ' || e[-1] == '/')) e--;
		int i = 0;
		while (i < 5 && s + i < e && s[i] == key[i]) i++;
		if (i < 5) continue;
		s += 5;
		int j = 0;
		while (j < 7 && s + j < e && s[j] == val[j]) j++;
		want = j == 7 && s + 7 == e;
	}
	return want;
}
