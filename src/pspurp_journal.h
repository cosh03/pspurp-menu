/* PSPURP change journal: what changed ON THE PSP since the PC last synced. MIT.
 * Canonical copy: pspurp-launcher/src/pspurp_journal.{c,h}. Copy: pspurp-menu/src. Keep them identical.
 * No libc (the menu plugin is a kernel module): sceIo* and sceRtc* only.
 *
 * File <root>/PSP/PSPURP/journal.txt, append-only text, one entry per line:
 *     #PSPURP-JOURNAL 1 id=<unix> base=<seq> [lost=<seq>]          first line (header)
 *     <seq> <unix> <type> <key>=<value> ... *<fnv1a32 hex>          entries
 * seq: monotonic per journal id (never reused; after an ack the header keeps base = the acked seq).
 * unix: UTC seconds from the RTC. Values are %XX-escaped (space, %, *, tab, CR, LF, '=' and bytes < 0x20).
 * The checksum covers everything before " *". A line without a valid checksum (torn by a power loss, or
 * zero-filled) is ignored by every reader; the writer starts a new line if the file does not end in '\n'.
 * id changes only when the file had to be created anew: the PC then knows it missed history (full rescan).
 * lost=<seq>: entries up to seq were dropped because the file grew too big without an ack (full rescan).
 * Types: see DESIGN.md "Change journal" (save, play, controls, presets, display, state, game). */
#ifndef PSPURP_JOURNAL_H
#define PSPURP_JOURNAL_H
#ifdef __cplusplus
extern "C" {
#endif

#define PJ_LINE_MAX 480

/* root = "ms0:" or "ef0:" (default ms0:) */
void pj_set_root(const char *root);
/* 64-bit / 32-bit without libgcc (kernel plugin) */
unsigned long long pj_div(unsigned long long n, unsigned d);
/* UTC unix seconds from the RTC (0 when the RTC can't be read) */
unsigned pj_unix_now(void);
/* appends " key=value" (value escaped) to buf (len = buf size); returns buf */
char *pj_kv(char *buf, int len, const char *key, const char *value);
char *pj_kvu(char *buf, int len, const char *key, unsigned value);
/* one entry; fields = " k=v k=v" built with pj_kv. Opens, appends, closes, syncs. Returns the seq, < 0 on error.
 * Not while the system is suspending / the PC owns the stick: the caller checks. */
int pj_append(const char *type, const char *fields);
/* the newest seq in the file (base when it has no entries), 0 when there is no journal */
unsigned pj_head(void);
unsigned pj_base(void);
unsigned pj_id(void);
/* entries up to seq are acknowledged by the PC: rewritten without them (temp file + rename; power-safe).
 * Needs a work buffer (the launcher passes malloc'd memory; size >= the file). Returns entries kept, < 0 error. */
int pj_ack(unsigned seq, char *work, int worklen);
/* journal.ack (<root>/PSP/PSPURP/journal.ack, "<seq>" written by the PC over the link or USB storage): applied
 * and removed. Returns the acked seq, 0 when there was none. */
unsigned pj_ack_file(char *work, int worklen);
/* over maxbytes without an ack: the oldest entries are dropped (header lost=<seq>); launcher only */
int pj_trim(int maxbytes, char *work, int worklen);
/* copies the journal to dst (e.g. "host0:/pspurp-journal") via dst.tmp + rename, in worklen pieces; 0 ok */
int pj_copy_to(const char *dst, char *work, int worklen);
/* the same, taking lock() / unlock() only around each read of the journal (never across the writes to dst) */
int pj_copy_locked(const char *dst, char *buf, int buflen, void (*lock)(void), void (*unlock)(void));
/* writes text to dst via dst.tmp + rename (host0: hello); 0 ok */
int pj_put_file(const char *dst, const char *text, int len);
/* the size the journal had after our last append / scan (changes = someone else wrote it) */
int pj_size(void);

#ifdef __cplusplus
}
#endif
#endif
