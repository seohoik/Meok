/* mk_verify.h: internal declarations of the verifier (design 5.6, WP-1.8). Not part of the public API (meok/core.h).
 * No MuPDF types: the plan is data, so the CLI and the redaction engine can build one without mk_priv.h. */
#ifndef MK_VERIFY_H
#define MK_VERIFY_H

#include "mk_internal.h"
#include "mk_strix.h"

/* What the saved file must satisfy. Built by mk_redact_apply_ex (marks, sanitise targets, shared images) and by the CLI (kept by choice, counts),
 * or loaded from a plan or scan document (mk_cmd_verify.c). Every string and array is owned by the plan. Pages are 0-based. */
typedef struct { int page, n, raster; mk_quad *q; } mk_vp_area;                 /* a mark: its quads; raster with n == 0: the whole page was burnt into an image */
typedef struct { int page, n; mk_quad *q; char *where; char *text; mk_under *under; } mk_vp_kept;   /* a hit the person unchecked: page and quads, or (page -1) the place and text of a non-page hit */
typedef struct { int nb, no; int *blanked, *other; } mk_vp_shared;              /* one image: the pages where it was blanked, the pages that still draw the original */
typedef struct { int page; float x0, y0, x1, y1; } mk_vp_seg;                  /* WP-2.5 rework: the ink box of one character that a mark names and that was read from a picture (the slice mk_ocr.c cut from the pixels) */

struct mk_verify_plan {
    mk_vp_area   *area;   int n_area, cap_area;
    char        **expect; char **etype; unsigned char *eglobal; int n_expect, cap_expect; mk_strix xi;  /* distinct normalised strings that must be gone from the whole file; etype: "rrn", "name" ... or ""; eglobal: 1 when confirmed globally (--text, --expect-gone, typed_names) */
    mk_vp_kept   *kept;   int n_kept, cap_kept;
    mk_vp_shared *shared; int n_shared, cap_shared;
    mk_vp_seg    *seg;    int n_seg, cap_seg;                                    /* V1: each lies wholly inside the marks of its page, or part of its ink would stay visible */
    int  san_set, san_info, san_xmp, san_authors, san_comments, san_attach, san_js, san_bookmarks, san_forms, san_page_labels;   /* the sanitise items that were applied (MK_SAN_* values) */
    int  cleanup;                                                               /* V7 also checks thumbnails, structure tree and private data */
    int  expect_pages;                                                          /* V9: the page count the file must have, 0 = not checked */
    int  ocr;                                                                   /* WP-2.5, V10: read the marked image pages with the OCR module and look for the targets (set when OCR was used on the document) */
    unsigned char *no_text; int n_no_text;                                      /* 1.1: by page: a typed page whose pictures were read before the redaction and show nothing at all (mk_ocr_no_text) */
    unsigned second;                                                            /* 1.0.1, V11: the types (1 << MK_PII_RRN, 1 << MK_PII_PHONE) that the second search looks for */
    char count_key[12][24]; int count_val[12]; int n_count;                     /* the report's "counts by type" */
};

/* Extra facts of one run that the plan cannot know. */
typedef struct { int font_subset_skipped; char font_subset_reason[24]; } mk_vopts;

/* Plan builders (all return 0, or -1 when out of memory; expect returns the index of the string). Strings are copied. */
int  mk_vp_add_area(struct mk_verify_plan *p, int page, const mk_quad *q, int n, int raster);
int  mk_vp_add_expect(struct mk_verify_plan *p, const char *text_utf8, const char *type);
void mk_vp_mark_global(struct mk_verify_plan *p, const char *text_utf8);         /* WP-4.6 (C145): mark an expect_gone target global (overrides any kept entry) */
int  mk_vp_in_quads(const mk_quad *q, int n, float x, float y);
int  mk_vp_covers(const mk_quad *q, int n, const mk_quad *of, int nof);
void mk_vp_prune_kept(struct mk_verify_plan *p);                                 /* WP-4.6 (C145): drop kept entries whose text matches a global target */
int  mk_vp_kept_matches_place(const mk_vp_kept *k, int page, const char *place_en); /* WP-4.6 (C145): 1 only when kept entry `k` authorises `place_en` (and `page` for page entries) */
int  mk_vp_add_kept(struct mk_verify_plan *p, int page, const mk_quad *q, int n, const char *where, const char *text);
int  mk_vp_in_kept(const struct mk_verify_plan *p, int page, float x, float y);     /* 1.1: does the point lie in something that was kept by choice? */
int  mk_vp_add_shared(struct mk_verify_plan *p, const int *blanked, int nb, const int *other, int no);
int  mk_vp_add_seg(struct mk_verify_plan *p, int page, const float box[4]);
void mk_vp_count(struct mk_verify_plan *p, const char *kind, int n);            /* adds n to the counter of that kind */
/* Records the sanitise items (flags) and the strings of the non-page targets (V3), and sets cleanup. */
int  mk_vp_from_sanitize(struct mk_verify_plan *p, const struct mk_sanitize_opts *o);
/* V11 for the types that a pii-scan document says it searched for ("options": {"types": [...]}). 1.0.1. */
void mk_vp_second_from_scan(struct mk_verify_plan *p, const mk_jv *doc);
/* The page count the saved file must have (0 = not checked) and whether the clean-up of 5.4.4 must hold (V7). */
void mk_verify_plan_options(struct mk_verify_plan *p, int expect_pages, int cleanup);

/* The verifier's tolerant find (spaces, hyphens and dots between digits, width, NFC; the same code as V2 and V3) for a caller that has no plan: the sweep of mk_sweep.c.
 * mk_pfind_spans finds the occurrences in a UTF-8 string and gives each as a byte range [begin, end) of that string and the index of the string that matched; at most max. The ranges are in order;
 * one may begin inside the one before it, and then ends behind it.
 * mk_pfind_excuses: does a kept-by-choice text cover the string with that index (as V3 decides)? */
typedef struct mk_pfind mk_pfind;
mk_pfind *mk_pfind_new(const char *const *strings, int n, const struct mk_verify_plan *plan);
void      mk_pfind_free(mk_pfind *f);
int       mk_pfind_spans(const mk_pfind *f, const char *utf8, int *begin, int *end, int *target, int max);
int       mk_pfind_excuses(const mk_pfind *f, int target, const char *kept_text);

/* Runs the verifier on a file image (the bytes of the saved temp file). Returns MK_OK when it ran; *passed says whether every check passed.
 * report (may be NULL) receives one JSON object (the "verify" object of the save report and of the CLI: result, checks, remaining, kept_by_choice, summary).
 * password may be NULL. A file that cannot be opened is a failed V9, not an error status. */
mk_status mk_verify_image(const unsigned char *img, size_t n, const char *password, const struct mk_verify_plan *plan, const mk_vopts *vo,
                          mk_json_out *report, mk_progress *p, int *passed);

/* The plain-text record of design 5.6 (UTF-8, no personal values): `verify_json` is the object that mk_verify_image wrote, the other strings
 * are what the caller knows. Returns a malloc'd string (free with free()), or NULL when out of memory. */
char *mk_verify_report_text(const char *verify_json, const char *input_name, const char *input_sha, const char *output_name, const char *output_sha,
                            const char *sanitize_json);

/* mk_cmd_verify.c: SHA-256 of a file as 64 hex digits (0, or -1), and the report file: the text record, or the verification object itself when the name ends in .json.
 * in_path and out_path are the files of the run (either may be NULL), sanitize_json the "sanitize" object of a redaction (or NULL). */
int  mk_sha256_file(const char *path, char out[65]);
char *mk_json_extract(const char *json, const char *key);      /* the raw text of a top-level value of a JSON object (malloc'd), or NULL */
int  mk_report_write(const char *path, const char *verify_json, const char *in_path, const char *out_path, const char *sanitize_json);

#endif /* MK_VERIFY_H */
