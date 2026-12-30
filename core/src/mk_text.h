/* mk_text.h: the per-page text index and the normalised stream (design 5.2, WP-1.3).
 * No MuPDF types here, so the PII matchers (mk_pii*.c, WP-1.4 and 1.5) and the CLI can include it without mk_priv.h.
 *
 * Everything in this module works on one page at a time and keeps no global state except constant tables, so the shell's
 * document thread can build an index while another thread renders. mk_text_page() itself touches the document (it enables
 * optional-content layers for the duration of the call, then restores them) and therefore runs on the doc thread only. */
#ifndef MK_TEXT_H
#define MK_TEXT_H

#include <stdint.h>
#include "mk_internal.h"

/* ---- tokens: private code points above U+10FFFF, never produced by text ----
 * LB: a line break between two rows of the same column (or between columns). GAP: a table-cell or column gap inside a row.
 * PAGE_END: ends the stream of every page (nothing is joined across pages, design 8.4 R-21). */
#define MK_TOK_LB        0x110001u
#define MK_TOK_GAP       0x110002u
#define MK_TOK_PAGE_END  0x110003u
#define MK_IS_TOKEN(c)   ((c) > 0x10FFFFu)
#define MK_CP_UNMAPPED   0xFFFDu          /* what the stream holds for a glyph with no Unicode value */

/* mk_char.flags */
enum { MK_UNREL_UNMAPPED = 1, MK_UNREL_TOUNICODE = 2, MK_UNREL_SCRIPT_DIGITS = 4 };   /* WP-4.G (RR-3): why a page is flagged TEXT_UNRELIABLE */
enum { MK_CH_BOLD = 1, MK_CH_INVISIBLE = 2, MK_CH_UNMAPPED = 4, MK_CH_SYNTHETIC = 8, MK_CH_OCR = 16, MK_CH_ACTUAL_ZERO = 32 };   /* MK_CH_OCR (WP-2.5); MK_CH_ACTUAL_ZERO (WP-4.7, R6): flush_actualtext zero-width char */

/* WP-3.5, for the tests (mk_text_page's flags, beside MK_TEXT_DISPLAYED and MK_TEXT_NO_ALT of core.h): run the second pass, with ActualText ignored, whether or not the display list of the page begins
 * an ActualText. Without it the pass is skipped on a page whose content has none, where it cannot differ (mk_text.c); with it a test can compare the two. */
enum { MK_TEXT_FORCE_ALT = 0x100 };

typedef struct { uint32_t cp; mk_quad quad; float origin_x, origin_y; float size; uint32_t argb;
                 uint16_t flags;     /* MK_CH_BOLD, _INVISIBLE, _UNMAPPED, _SYNTHETIC (copied from FZ_STEXT_* bits) */
                 uint16_t font_id; int32_t line; int32_t row; } mk_char;

struct mk_row { int first, n; int col; mk_rect box; };     /* characters ch[first .. first+n) in reading order */

/* A page's index. ch[] is in READING order (rows top to bottom within a column, segments left to right within a row);
 * `line` keeps MuPDF's own line number, `row` the visual row. The normalised stream is norm[0 .. n_norm), always ending with
 * PAGE_END. Entry i comes from the source characters ch[norm_src[i] .. norm_src[i] + norm_len[i]) (one or many: a decomposed
 * jamo sequence is one syllable, a run of spaces is one space); tokens and spaces the builder invented have norm_src -1. */
struct mk_textpage {
    int page; int n; mk_char *ch;                /* reading order */
    int n_rows; struct mk_row *rows;             /* visual rows */
    int n_norm; uint32_t *norm; int32_t *norm_src;   /* normalised stream + back-map */
    float unmapped_ratio; float image_cover;
    float image_ppi;                             /* 1.1: pixels per inch of page of the finest picture that takes a tenth of the page or more, else of the largest one; 0 without a picture */
    uint64_t pics[64];                           /* 1.1: the page as 64 by 64 cells, a row each, from the top left: the cells that pictures touch */
    /* WP-1.3 additions */
    uint32_t *norm_lc;                           /* the same stream with Latin letters lower-cased (name matching) */
    int32_t  *norm_len;                          /* source characters consumed by entry i, 0 for tokens */
    int       unmapped;                          /* glyphs with no Unicode value (CID only, U+FFFD, private use) */
    int       countable;                         /* the denominator of unmapped_ratio: real, non-blank glyphs */
    int       visible_chars;                     /* real, non-blank, not invisible */
    int       unreliable;                        /* TEXT_UNRELIABLE (design 5.2, 6.9): the text layer cannot be trusted; unreliable_why says why */
    int       unreliable_why;                    /* WP-4.G (RR-3), a mask of MK_UNREL_*: unmapped_ratio above 5 %; a /ToUnicode that contradicts the font's encoding; digits of another script */
    int       scanned;                           /* fewer than 20 visible characters, and something else is there: a picture (image_cover >= 0.05) or shapes (drawn): SCANNED_PAGE (WP-2.7: also a picture page
                                                  * that the person had read by OCR, see picture). 1.0.1: it took 85 % of the page before, so a scan with margins passed as an empty page */
    int       picture;                           /* WP-2.7 (C50): 20 or more visible characters and pictures too, image_cover >= 0.05 (0.85 before 1.0.1, 0.50 before 1.1): a scan with a stamped number, but also a typed letter with a
                                                  * copy of an identity card in it: PICTURE_PAGE. 1.1: 0 once the pictures of a typed page were read and show nothing at all (mk_ocr_no_text) */
    int       read;                              /* 1.1: made from the words that a reader of pictures found (mk_text_from_ocr) */
    int       drawn;                             /* 1.0.1: few characters and many path segments that no rule, box or table has: letters may be drawn as shapes */
    int       loader_failed;                     /* CJK font requests failed while this page was read (mk_fonts_require has the details) */
    int       layers_forced;                     /* optional-content layers that were off in the document and were switched on for this index */
    int       n_fonts; char **font_names;        /* font_id indexes this table */
    float     width, height;                     /* page box in points */
    double    extract_ms, index_ms;              /* MuPDF text extraction, then the rows and the stream (this pass only) */
    struct mk_textpage *alt;                     /* second pass with ActualText ignored; NULL unless it differs from this one */
    int       alt_ran;                           /* WP-3.5: 1 when the second pass ran (the page's content begins an ActualText); 0 when it was skipped because it could not differ, or was not asked for */
};

/* ---- the normaliser (design 5.2 table), usable on plain strings ----
 * mk_norm_put() appends one source character with its index `src` (-1: invented). Characters that normalise to nothing
 * (soft hyphen, zero-width) leave no entry; a character that combines with the previous entry extends it (norm_len grows).
 * 1.1: a soft hyphen, the vowel ㅡ, a box line, or one of the dots ㆍ ∙ ⋅ • between two digits is the hyphen or the full stop that it stands for ("02ㅡ123ㅡ4567"); join, join_at, join_src and join_new hold one until the next
 * digit comes. */
typedef struct mk_norm { uint32_t *cp, *lc; int32_t *src, *len; int n, cap, oom; uint32_t join; int join_at, join_src, join_new; } mk_norm;
void     mk_norm_init(mk_norm *m);
void     mk_norm_free(mk_norm *m);
void     mk_norm_put(mk_norm *m, uint32_t cp, int src);
void     mk_norm_token(mk_norm *m, uint32_t tok);     /* LB, GAP or PAGE_END: removes a trailing space first */
int      mk_norm_utf8(mk_norm *m, const char *utf8);  /* every code point, src = its ordinal; 0, or -1 when out of memory */
uint32_t mk_text_lower(uint32_t cp);                  /* Latin-1 and Latin Extended-A, else unchanged */
int      mk_utf8_put(char *out, uint32_t cp);         /* encodes one code point (tokens as LB \n, GAP \t); returns bytes, 0 for PAGE_END */
uint32_t mk_utf8_next(const char **p);                /* decodes one code point, U+FFFD for a bad byte; never reads past the NUL */

/* ---- the decodings a recipient applies without thinking (mk_dec.c, WP-2.2 follow-up) ----
 * The scan of non-page links, the sweep and the verifier read a string through these views and nowhere else (see mk_dec.c). mk_dec_run decodes one kind of `src` into UTF-8
 * (s, n bytes) and gives, for every decoded byte i, the range [b[i], e[i]) of src that produced it; it returns 1, 0 when src holds nothing of that kind, -1 when out of memory.
 * mk_dec_stars is "***" in that kind's encoding (a URI gets %2A%2A%2A, so it stays valid). mk_dec_contains: needle in value, plainly or in the view.
 * mk_dec_forms_make: the byte patterns of a target when the value itself was written encoded (percent, numeric references, \uXXXX), for the raw scan; free with mk_dec_forms_free. */
enum { MK_DEC_NONE = 0, MK_DEC_PERCENT = 1, MK_DEC_ENTITY = 2, MK_DEC_JS = 3, MK_DEC_KINDS = 4 };
typedef struct { char *s; int *b, *e; int n; } mk_dec;
int         mk_dec_run(int kind, const char *src, mk_dec *out);
void        mk_dec_free(mk_dec *d);
const char *mk_dec_stars(int kind);
int         mk_dec_contains(const char *value, const char *needle, int kind);
typedef struct { char *v[16]; int len[16]; const char *label[16]; int n; } mk_dec_forms;
int         mk_dec_forms_make(const char *utf8, mk_dec_forms *f);
void        mk_dec_forms_free(mk_dec_forms *f);

/* ---- search over the stream (design 5.2: "find across lines and widths") ----
 * The needle is normalised exactly like the page (NFC, width folding, dashes, dots, spaces), then matched against the stream:
 * LB is transparent (a word or number may be broken after any character), a space in the needle matches one or more of
 * space, LB or GAP, and every other character must match itself. Matches do not overlap. flags: MK_FIND_CASE, MK_FIND_WORD,
 * MK_SEARCH_JOINED (1.0.2: "36개월" also matches "36 개월" when that space was only read out of a gap between a digit or Latin letter and Hangul). */
enum { MK_SEARCH_JOINED = 0x100 };
typedef struct { int begin, end; } mk_span;           /* normalised offsets [begin, end) */
int  mk_text_search(const mk_textpage *t, const char *needle_utf8, int flags, mk_span *out, int max);
/* Quads of the stream range [nb, ne): the union of the characters of each run, one quad per row and per GAP (design 5.2 "A
 * match's quads"), in the frame of the run's first glyph. *out is malloc'd (free with free()); returns the count, -1 on error. */
int  mk_text_quads(const mk_textpage *t, int nb, int ne, mk_quad **out);
/* The stream range as UTF-8 ("\n" for LB, "\t" for GAP) or the source characters of the range as extracted. malloc'd. */
char *mk_text_range_norm(const mk_textpage *t, int nb, int ne);
char *mk_text_range_src(const mk_textpage *t, int nb, int ne);
/* As mk_text_range_src, for the clipboard: a space is written where two neighbouring characters of a row have a gap above 0.2 em and no space
 * between them (Korean words that the file spaces by position only, C#10). Only the clipboard gets them: find, the scan, the verifier and the
 * redaction by selected text use the stream, and a spaced needle finds the spaced form only (TXT-FIND-01), so the spaced text must not go there. */
char *mk_text_range_copy(const mk_textpage *t, int nb, int ne);
/* WP-2.3b (C38): 1 when the file implies a word space by position between stream entries i - 1 and i (the rule of mk_text_range_copy, above). The scan's name tokeniser treats it as a
 * space; the stream, the quads, find and the verifier do not change. */
int  mk_text_word_gap(const mk_textpage *t, int i);
/* Hits (the mk_hit of design 4.5, type MK_PII_CUSTOM, rule "find") for one span of a page's stream, and for every match of a needle
 * on a page and its ActualText-ignored second pass (a second-pass hit overlapping a first-pass hit is dropped). The hits' strings and
 * quad arrays are malloc'd; free them with mk_text_hits_free(). *hits grows by realloc; both functions return 0, or -1 when out of memory. */
int  mk_text_hit_from_span(const mk_textpage *t, mk_span sp, mk_hit *h);
int  mk_text_hit_from_spans(const mk_textpage *t, mk_span sp, mk_span more, mk_hit *h);      /* 1.1: a hit in two pieces with other text between them (a number broken in a table cell); more may be empty */
int  mk_text_find_on(mk_session *s, int page, const mk_textpage *t, const char *needle_utf8, int flags, mk_hit **hits, int *n, int *cap);      /* the same, and what was read of the page when it is a scan */
int  mk_text_find_in_page(const mk_textpage *t, const char *needle_utf8, int flags, mk_hit **hits, int *n, int *cap);
/* The text that lies over the page on the screen: what is typed into its form fields, text boxes and other annotations that show text. MK_TEXT_DISPLAYED | MK_TEXT_NO_ALT, which the find bar and the
 * selection use, reads the page itself without it. A page of its own, so that a box over a line does not break the line. *out is NULL when nothing lies over the page. */
mk_status mk_text_over(mk_session *s, int page, mk_textpage **out);
mk_status mk_text_find_shown(mk_session *s, int page, const char *needle_utf8, int flags, mk_hit **hits, int *n, int *cap);
/* Writes one JSON object into an open array for each condition of the page: TEXT_UNRELIABLE, SCANNED_PAGE, PICTURE_PAGE (codes, ratio,
 * English text and the Korean text of design 6.9). Returns how many it wrote. PII scans and the CLI share this. */
int  mk_text_warnings_json(const mk_textpage *t, mk_json_out *j);

/* 1.1: does a redaction mark with these quads take the character? The rule of the engine (mk_redact.c), for mk_under.c. */
int     mk_mark_takes(const mk_char *c, const mk_quad *q, int nq);
mk_quad mk_run_quad(const mk_char *c, int n);                /* the union of consecutive characters of one row, as one quad (rotated text stays rotated) */
int mk_under_follow_sure(const mk_textpage *t, struct mk_under *u, const mk_quad *q, int n, mk_quad **out, int *nout);      /* 1.1: mk_under_follow for the check: it never chooses among more */

#endif /* MK_TEXT_H */
