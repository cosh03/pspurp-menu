/* Extra RAM for homebrew on 64 MB PSPs (2000/3000/Street/Go) where the CFW leaves the user partition at its stock
 * 24 MB. MIT. See xmem.c. */
#ifndef XMEM_H
#define XMEM_H
/* Grow the user partition (2) over partition 9 (which starts where p2 ends) and, when max_kb allows, over the
 * unassigned RAM after p9 up to the next partition, less 1 MB that p9 keeps at the new end of p2 (the system
 * allocates from p9 in every game boot). Only when p2 still ends in one free segment reaching its end and p9 is one
 * free segment (nothing allocated): any other layout is left alone. max_kb: the largest p2 wanted (0 = as far as
 * free RAM goes: 51200 KB on a PSP-2000, p8 at 0x0BB00000).
 * One-line report into rep. Returns the KB added (>0), 0 left alone (nothing to do), <0 refused (see rep). */
int xmem_grow(char *rep, int cap, unsigned max_kb);
/* "xprot w0 .. w15": the extra RAM's user-access words (0xBC000040..7C), for the log */
void xmem_prot_report(char *rep, int cap);
/* read-only "ddr30=.. ddr38=.. sys40=.. alias@A000000=same/nonzero ...": DDR size mode + upper/lower 32 MB alias test */
void xmem_ddr_report(char *rep, int cap);
/* user-mode read + write-back of one word at each of addrs[0..n) (n <= 32) by a USER thread running a stub in p2;
 * "uprobe base=.. done=k/n all ok | stalled at <addr>". A fault there goes to the crash handler. */
void xmem_user_probe(char *rep, int cap, const unsigned *addrs, int n);

/* "p1=addr+sizek ..." of partitions 1..12 (Query), for the log */
void xmem_layout(char *rep, int cap);
/* read-only: p2 and p9 control blocks and their segments (KB) */
void xmem_snapshot(char *rep, int cap);
#endif
