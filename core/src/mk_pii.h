/* mk_pii.h: the PII matchers and their shared pieces (design 5.3, WP-1.4).
 * No MuPDF types here. A matcher works on a normalised stream (mk_text.h) and returns stream ranges, so every matcher can be tested on
 * a plain string without a PDF (selftest suite pii) and the page layer (mk_pii.c) turns the ranges into quads with mk_text_quads(). */
#ifndef MK_PII_H
#define MK_PII_H

#include <stdint.h>
#include "mk_internal.h"
#include "mk_text.h"

/* A normalised stream: cp is the stream (tokens above U+10FFFF), lc the same with Latin letters lower-cased, n its length.
 * xpos (WP-1.5, may be NULL) gives the left x in points of the glyph behind stream entry i, or a negative number when there is none
 * (invented spaces, tokens): the name layer uses it to line up a table cell with the label in the cell above.
 * brk (WP-2.3b, may be NULL) says whether the page implies a word space between entries i - 1 and i although the stream has none (Korean words that a file spaces by position only,
 * C38): the name matcher reads such a boundary as a space and nothing else does; the stream text, the quads and the verifier are unchanged.
 * anc, nanc (WP-2.3c, may be NULL and 0): the places where a number of a person begins in this stream (a 주민등록번호, even a masked one, or a mobile number that is itself a hit), sorted by begin: the name layer
 * reads a name directly before one as that person's name. mk_pii_run_matchers fills them; the matchers of numbers and every other reader of a stream leave them alone. */
typedef struct mk_pii_anchor { int begin, end, kind; } mk_pii_anchor;                 /* kind: 1 a 주민등록번호 or 외국인등록번호, 2 a mobile number */
typedef struct { const uint32_t *cp, *lc; int n; float (*xpos)(const void *user, int i); const void *user;
                 int (*brk)(const void *user, int i); const mk_pii_anchor *anc; int nanc;
                 int read;       /* 1.1: this text was read from a picture (ours or the scanner's): numbers that are nearly right count too (mk_pii_read.c) */
               } mk_pii_stream;

struct mk_name_ctx;
/* Matcher settings: the mask preset, the representative-number switch, whether a phone's mark includes its extension, and the
 * date the age rule uses (all three zero = the system date). names (WP-1.5): the prepared name queries and switches, or NULL. */
typedef struct { int rrn_mask, phone_rep, phone_ext, year, month, day; const struct mk_name_ctx *names; } mk_pii_cfg;

/* One match: begin/end is everything it covers, mb/me what a mark removes (design 5.3.1 presets), both stream ranges [b, e). 1.1: b2/e2 and mb2/me2 are the same of the piece that stands in the
 * next line of a cell (mk_pii_wrapped), zero for none. */
typedef struct mk_pii_m {
    int begin, end, mb, me, b2, e2, mb2, me2;
    mk_pii_type type; int subtype;
    mk_conf conf; int checked;
    unsigned flags;              /* MK_HIT_* */
    unsigned tags;               /* MK_TAG_* */
    const char *rule, *label;    /* static strings */
    float score;
    int short_by;                /* 1.1, MK_TAG_MISREAD: characters of the number that were not read; the mark reaches that much further */
    char layer;                  /* names: 'a' (typed), 'b' (context), 'c' (sweep); 0 for every other type */
    const char *variant;         /* names: the variant of design 5.3.3 or the trigger, a static string */
    char norm[64];               /* canonical value: 13 digits for a 주민등록번호, domestic digits for a phone, the name for a name */
} mk_pii_m;
typedef struct { mk_pii_m *a; int n, cap, oom; } mk_pii_ml;
mk_pii_m *mk_pii_ml_add(mk_pii_ml *l);       /* a zeroed slot, or NULL (and oom set) when out of memory */
void      mk_pii_ml_free(mk_pii_ml *l);

/* ---- context labels (design 5.3.1 and 5.3.2) ---- */
typedef struct { const char *text; unsigned cls; } mk_pii_label;     /* cls: one of 1, 2, 4, 8; tables end with text == NULL */
typedef struct {
    unsigned classes;            /* bit per class that has a label in the window (after dropping a label inside a longer one) */
    const char *label[4];        /* per class, index 0..3 for 1, 2, 4, 8: the label nearest before the match, or NULL */
    const char *nearest;         /* the nearest label of any class (same row first), and its class: the fax rule reads it */
    unsigned nearest_cls;
} mk_pii_ctx;
/* Looks for labels before stream position pos: in the same row (up to 100 characters back) and in the previous row (up to 120
 * characters). A label in the previous row counts only when no digit follows it in that row: a label that already has its value
 * ("주민등록번호 900101-1234568") does not label the row below. The longest label wins: a label inside a longer one is dropped. */
void mk_pii_context(const mk_pii_stream *st, int pos, const mk_pii_label *tab, mk_pii_ctx *out);

/* 1.0.1: the classes of the labels that the number at pos can belong to, and per class the label (NULL: none). A label belongs to the first number after it: one with a digit between
 * itself and pos has its number already. The labels of the same row come first, at most one cell gap away; without any, those of the previous row: where both rows have the same number of
 * cells the label of the same column, else every label when the number is the first of its row. mk_pii_context answers "is there such a label nearby", which may only make a finding stronger;
 * a label that makes one weaker, or turns it into something else, has to own it. */
unsigned mk_pii_owner(const mk_pii_stream *st, int pos, const mk_pii_label *tab, const char *label[4]);

/* 1.0.2: a letter-spaced number. A page has a space, or a cell gap, wherever two characters stand further apart than usual, so a number set with wide spacing has one between all of its characters
 * or, near the limit, between some ("01 0-23 45-6789"). This is the text from position i on without that white space, as far as digits and the marks of numbers go. A line break stays, and
 * only beside a hyphen; it ends the text elsewhere. What the white space may mean is for the matcher to say. */
enum { MK_PII_COMPACT = 26 };
typedef struct {
    uint32_t cp[MK_PII_COMPACT], lc[MK_PII_COMPACT];
    int at[MK_PII_COMPACT];                      /* stream positions */
    unsigned char gap[MK_PII_COMPACT];           /* before the entry stood 1: a space, 2: a cell gap, 0: nothing */
    int n, blanks;                               /* entries; white space left out */
} mk_pii_compact;
void mk_pii_compact_at(const mk_pii_stream *st, int i, mk_pii_compact *v);
/* Does the row of single digits that is v [a, b) go on before it (dir -1) or after it (dir 1)? The number of further digits: 0, 1 or 2 (two and more). Where the stream has positions they have to
 * stand at the same pitch: a word space between two letter-spaced numbers is wider. Elsewhere a digit counts that stands by itself after a space or a cell gap. */
int  mk_pii_row_beside(const mk_pii_stream *st, const mk_pii_compact *v, int a, int b, int dir);
/* Do the digits of v in [a, b) stand at even distances on the page? That is letter spacing, whichever of them were far enough apart to get a space; figures side by side ("0 10 20 30 40 50") are not
 * even. s1, s2: entries that begin a group: the distance before them does not count, and white space there alone is no letter spacing. 0 also where the stream has no positions. */
int  mk_pii_even_pitch(const mk_pii_stream *st, const mk_pii_compact *v, int a, int b, int s1, int s2);

/* 1.1: a number that is broken in a narrow cell of a table ("900101-", and below it in the same cell "1234568"). The stream has the other cells of the row between the pieces. This is the text of the
 * cell from position i to its end, digits and the marks of numbers and with a hyphen, and what the lines below it (the next three at most) begin with in the same place across the page. The number of
 * entries of the first piece, or 0: no such thing, or a stream without positions. */
int  mk_pii_wrapped(const mk_pii_stream *st, int i, mk_pii_compact *v);

/* ---- the matchers (mk_pii_rrn.c, mk_pii_phone.c): append to *out, return the number appended ---- */
int  mk_pii_rrn_scan(const mk_pii_stream *st, const mk_pii_cfg *cfg, mk_pii_ml *out);
int  mk_pii_phone_scan(const mk_pii_stream *st, const mk_pii_cfg *cfg, mk_pii_ml *out);
/* 1.1 (mk_pii_read.c): in a stream that was read from a picture, the numbers of the wanted types that are nearly right; not where out[from ..] has a number already. */
int  mk_pii_read_scan(const mk_pii_stream *st, const mk_pii_cfg *cfg, unsigned types, int from, mk_pii_ml *out);

/* ---- names (mk_pii_name.c, WP-1.5; design 5.3.3) ---- */
typedef struct mk_name_ctx mk_name_ctx;
typedef struct { int context, sweep, mark_title; const char *const *stop; int n_stop; } mk_name_cfg;   /* layers (b) and (c) on or off; the mark takes the title; extra stop words (UTF-8) */
/* Expands the layer (a) queries into their variants and merges the extra stop words. NULL when out of memory. */
mk_name_ctx *mk_name_ctx_new(const mk_name_query *q, int nq, const mk_name_cfg *cfg);
/* Decision 0008: the same for names that layer (b) confirmed. The queries are searched by their Hangul forms only (exact, spaced, suffix, particle): no Latin forms, no word that merely
 * contains the name, no layers (b) and (c); the stop list applies to every form. cfg gives mark_title and the extra stop words (context and sweep are ignored). */
mk_name_ctx *mk_name_ctx_promoted(const mk_name_query *q, int nq, const mk_name_cfg *cfg);
void         mk_name_ctx_free(mk_name_ctx *c);
/* The three layers over one stream: appends the matches (type MK_PII_NAME, layer and variant set), returns the number appended. */
int          mk_pii_name_scan(const mk_pii_stream *st, const mk_name_ctx *c, mk_pii_ml *out);
/* WP-2.3c: 1 when the scan reads a name beside its own number (layer (b) on; a promoted context has it off): the caller then fills st->anc, nanc before the scan (mk_pii_run_matchers does). */
int          mk_name_wants_numbers(const mk_name_ctx *c);
/* Revised Romanization of one Hangul syllable (0 when it is not one); the spellings of a given-name syllable (the Revised Romanization
 * first, then the variants of ko_given_syllables.txt) as space-separated words in out, the number of spellings returned. */
int          mk_name_rr(uint32_t syllable, char *out, size_t cap);
int          mk_name_given_spellings(uint32_t syllable, char *out, size_t cap);
int          mk_name_surname_spellings(uint32_t s1, uint32_t s2, char *out, size_t cap);   /* s2 = 0 for a one-syllable surname */
int          mk_name_stopped(const mk_name_ctx *c, const uint32_t *word, int n);           /* 1 when a prefix of the word is a stop word and the rest a suffix chain */

/* ---- validators (testable on their own) ---- */
char mk_rrn_check_digit(const char *d12);                       /* '0'..'9' for the first 12 digits (weights 2..9, 2..5) */
int  mk_rrn_check_ok(const char *d13, int foreigner);           /* 1 when the 13th digit passes; foreigners also by (check + 2) mod 10 */
int  mk_rrn_date_ok(int mm, int dd);                            /* month 1..12, day valid for the month, February up to 29 */
/* 1 when the birth date is after the given day or the age is above 100 (design 5.3.1 plausibility). century is 1800, 1900 or 2000. */
int  mk_rrn_implausible(int century, int yy, int mm, int dd, int ty, int tm, int td);
int  mk_phone_prefix(const char *digits_with_zero, int *subtype);   /* length of a known area, mobile, 070, 050x prefix at the start of the string, 0 if none */

/* ---- streams and items for the page layer, the non-page locations and the tests (mk_pii.c) ---- */
/* Builds the stream of a plain string: "\n" is LB, "\t" is GAP, PAGE_END ends it. Returns 0, or -1 when out of memory. */
int  mk_pii_string_stream(mk_norm *m, const char *utf8);
void mk_pii_stream_of(const mk_norm *m, mk_pii_stream *st);
/* The matchers selected by a bit mask of (1 << mk_pii_type). */
int  mk_pii_run_matchers(const mk_pii_stream *st, const mk_pii_cfg *cfg, unsigned types, mk_pii_ml *out);
/* 1.2, for the folder search (mk_index_read.c). match_text: the matchers over one index of a page, as the scan runs them; adds to out. outside: every string of the document that lies outside the text of the
 * pages and that a person can read (comments, their authors, form fields, bookmarks, the document information, names of attachments): page 0-based or -1, loc MK_LOC_*, kind and key as the scan names
 * the place. The text is valid during the call. Returns how many sections could not be read. */
void mk_pii_today(mk_pii_cfg *c);           /* the date of the age rule, when none is set */
int  mk_pii_match_text(const mk_textpage *p, const mk_pii_cfg *cfg, unsigned types, mk_pii_ml *out);
typedef void (*mk_pii_outside_fn)(void *user, int page, int loc, const char *kind, const char *key, const char *text);
int  mk_pii_outside(mk_session *s, mk_pii_outside_fn each, void *user);
/* Overlap rule of design 5.3.6 for two matches in one stream: how many were dropped; the winner keeps the loser as an alternate. */
typedef struct { mk_hit h; mk_pii_info x; int sb, se; int uid, from_uid; int place; } mk_pii_item;      /* sb, se: the stream range (non-page overlap tests); uid: serial number in the scan, from_uid: the source of a propagated name (decision 0008), 0 for none; place: 1.0.1, which string of the walk outside the pages it is (two bookmarks share a `where`) */
typedef struct { mk_pii_item *a; int n, cap, oom, serial; } mk_pii_list;
void mk_pii_list_free(mk_pii_list *l);
/* Drops, among items[from, n), the loser of every overlap by more than 30 % of the smaller (user-supplied beats rule; then higher
 * confidence; then RRN, card, phone, account, others). Returns the number dropped. */
int  mk_pii_resolve(mk_pii_list *l, int from);
/* An allow-list key for a string: the canonical value the matchers give it, else its digits. Returns 0 and fills key, -1 if empty. */
int  mk_pii_allow_key(const char *entry_utf8, char *key, size_t cap);
/* Scans one string (a non-page location or a test) and appends items; page/location/where describe where the string lives. */
int  mk_pii_scan_string(const char *utf8, const mk_pii_cfg *cfg, unsigned types, int page, int location, const char *where, mk_pii_list *out);

#endif /* MK_PII_H */
