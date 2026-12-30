/* meok/core.h: the only public header of libmeokcore (design 4.5).
 *
 * The block between the BEGIN and END markers is design 4.5 verbatim. Functions in it that no work package
 * has implemented yet are declared only; calling one is a link error, never fake behaviour.
 * Everything outside that block is the minimal glue it needs to compile (forward declarations, the
 * mk_json_out definition) and the WP-0.2 additions at the end (JSON writer and reader, CLI entry point).
 */
#ifndef MEOK_CORE_H
#define MEOK_CORE_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Needed by the 4.5 block below. A struct tag that first appears inside a prototype would have prototype
 * scope in C, so the tags used before their definition are declared here. */
typedef struct mk_json_out mk_json_out;
struct mk_hit;
struct mk_verify_plan;
struct mk_sanitize_opts;

/* ===== BEGIN design 4.5 (verbatim) ===== */
/* ---- basics ---- */
typedef enum { MK_OK = 0, MK_E_ARG, MK_E_IO, MK_E_PASSWORD, MK_E_FORMAT, MK_E_PERMISSION,
               MK_E_UNSUPPORTED, MK_E_VERIFY_FAILED, MK_E_CANCELLED, MK_E_INTERNAL } mk_status;
typedef struct mk_session mk_session;            /* one open document */
typedef struct { float x0, y0, x1, y1; } mk_rect;
typedef struct { float ulx, uly, urx, ury, llx, lly, lrx, lry; } mk_quad;   /* same order as fz_quad */
typedef struct { int abort; int progress; int progress_max; } mk_progress;  /* shared with the caller */

mk_status   mk_global_init(const char *data_dir_utf8);         /* font index is built lazily. WP-4.8: NULL keeps what is set (the default is %LOCALAPPDATA%\\Meok); "" means NO data folder: a save asks for no backup (a run with no profile) */
void        mk_global_shutdown(void);
const char *mk_version(void);                                   /* "meok 1.1.0 (mupdf 1.28.7)" */

mk_status   mk_open(const char *path_utf8, const char *password_or_null, mk_session **out);
void        mk_close(mk_session *s);
const char *mk_last_error(mk_session *s);                       /* UTF-8, English, stable prefix code */
int         mk_page_count(mk_session *s);
mk_status   mk_page_box(mk_session *s, int page, mk_rect *out); /* 0-based page index everywhere in the API */
int         mk_is_dirty(mk_session *s);
mk_status   mk_doc_info(mk_session *s, mk_json_out *out);       /* pages, encryption, permissions, signatures,
                                                                   was_repaired, fonts summary, layers, forms */

/* ---- undo / redo (MuPDF journal) ---- */
int         mk_can_undo(mk_session *s);
int         mk_can_redo(mk_session *s);
mk_status   mk_undo(mk_session *s);
mk_status   mk_redo(mk_session *s);
const char *mk_undo_title(mk_session *s);                       /* stable English id, mapped to Korean in the shell */

/* ---- save ---- */
typedef struct {
    int   mode;                 /* MK_SAVE_FULL (always in v1) */
    int   garbage;              /* 3 */
    int   subset_fonts;         /* 1 */
    int   object_streams;       /* 1 */
    int   encrypt;              /* MK_ENC_KEEP | MK_ENC_NONE | MK_ENC_AES256 */
    char  user_pw[128], owner_pw[128];
    int   permissions;          /* PDF_PERM_* bits */
    int   allow_overwrite;      /* 0: target must not exist or must equal the source path with consent */
    int   keep_backup;          /* 1: previous target moved to the backup folder */
    const struct mk_verify_plan *verify;   /* NULL or the redaction expectations (5.6) */
    int   keep_locked_copy;     /* WP-2.4: 1 (the default): when the target is locked, the finished copy is kept as <target>.~mkmeok-<pid>-<n>.kept and named in the message
                                   (design 4.6 step 5); 0: it is deleted (the shell, which does not offer that copy) */
} mk_save_opts;
/* Content that MuPDF cannot read without an error stops a save only when it is new since the document was opened (1.0.1). A page that had such an error already is written as it was: the report
 * says "warnings" CONTENT_ERRORS_KEPT and "content_error_pages" (1-based). */
/* Called with the path after each file that mk_save has put in its place, on the thread that saved; NULL: nothing is called. */
void        mk_set_saved_hook(void (*fn)(const char *path_utf8));
mk_status   mk_save(mk_session *s, const char *target_utf8, const mk_save_opts *o,
                    mk_json_out *report, mk_progress *p);
/* 1.0.3: how keep_backup names the copy of this file, after the time and "_": its name without the folder (a very long name is shortened and gets a number made from the whole path). */
void        mk_backup_name(const char *target_utf8, char *out, size_t cap);

/* ---- rendering (called on the doc thread; bitmaps may be produced on render threads) ---- */
mk_status   mk_page_display_list(mk_session *s, int page, void **fz_display_list_out);
mk_status   mk_render_list(void *fz_ctx_clone, void *display_list, float zoom, int rotate,
                           mk_rect clip, int *w, int *h, unsigned char **bgra_out, mk_progress *p);

/* ---- text ---- */
typedef struct mk_textpage mk_textpage;
mk_status   mk_text_page(mk_session *s, int page, int flags, mk_textpage **out);
void        mk_text_free(mk_textpage *t);
mk_status   mk_text_select(mk_textpage *t, float ax, float ay, float bx, float by, int mode,
                           mk_quad *quads, int max, int *n, char **utf8_out);
mk_status   mk_text_find(mk_session *s, const char *needle_utf8, int flags, int from_page,
                         struct mk_hit *hits, int max, int *n, mk_progress *p);

/* ---- PII ---- */
typedef enum { MK_PII_NAME = 1, MK_PII_RRN, MK_PII_PHONE,                       /* P0 */
               MK_PII_EMAIL, MK_PII_ACCOUNT, MK_PII_CARD, MK_PII_PASSPORT,
               MK_PII_LICENCE, MK_PII_BRN, MK_PII_CORPNO, MK_PII_ADDRESS,       /* P1 */
               MK_PII_CUSTOM } mk_pii_type;
typedef enum { MK_CONF_LOW = 1, MK_CONF_MEDIUM, MK_CONF_HIGH } mk_conf;
typedef struct {
    char        display[64];        /* "홍길동" */
    char        latin[64];          /* "Hong Gildong" or "" to auto-generate */
    char        aliases[4][64];     /* Hanja, nickname, other spellings */
    int         given_only;         /* also find "길동" */
    int         surname_title;      /* also find "홍 대표" */
} mk_name_query;
typedef struct {
    unsigned    types;              /* bit mask of mk_pii_type */
    int         rrn_mask;           /* MK_RRN_BACK6 | MK_RRN_BACK7 | MK_RRN_FULL */
    int         phone_representative;   /* include 15xx/16xx/18xx and 080: default 0 */
    int         phone_include_ext;      /* include 내선 digits in the mark: default 1 */
    int         name_context;       /* layer (b): default 1 */
    int         name_sweep;         /* layer (c): default 1, results unchecked */
    const mk_name_query *names; int n_names;      /* layer (a) */
    const char **custom_terms;  int n_custom;     /* literal strings, matched with the name tolerance */
    const char **allow_list;    int n_allow;      /* never pre-checked */
    int         scan_annotations, scan_forms, scan_outline, scan_metadata;   /* default 1 */
} mk_pii_opts;
typedef struct mk_hit {
    int         id;                 /* stable within one scan */
    mk_pii_type type;  int subtype; /* e.g. MK_PHONE_MOBILE */
    int         page;               /* −1 for non-page locations */
    int         location;           /* MK_LOC_PAGE, _ANNOT, _FORM, _OUTLINE, _METADATA, _ATTACHMENT_NAME */
    int         n_quads; mk_quad *quads;          /* what the match covers */
    int         n_mask;  mk_quad *mask;           /* what will be removed (differs for back-6) */
    char       *text;               /* matched text as extracted */
    char       *normalized;         /* canonical form, e.g. digits only */
    char       *context;            /* up to 30 characters each side, the match in [ ] */
    mk_conf     conf;  float score; const char *rule;   /* "rrn.hyphen.checksum" */
    unsigned    flags;              /* MK_HIT_CROSSLINE, _ALLOWLISTED, _MASKED_ALREADY, _INVISIBLE_TEXT … */
    int         checked;            /* default review state */
} mk_hit;
mk_status   mk_pii_scan(mk_session *s, const mk_pii_opts *o, mk_hit **hits, int *n,
                        mk_json_out *warnings, mk_progress *p);
void        mk_pii_free(mk_hit *hits, int n);

/* ---- redaction ---- */
typedef struct {
    int page; int n_quads; const mk_quad *quads;  /* already snapped or raw; the core snaps again */
    int source_hit;                               /* hit id or −1 for a manual mark */
    int vector_mode;                              /* MK_VEC_COVERED (default) | MK_VEC_TOUCHED */
    int rasterise;                                /* 1: burn this page to an image instead (5.4.6) */
    const char *expect_gone;                      /* normalised string for the verifier, or NULL */
} mk_mark;
mk_status   mk_redact_snap(mk_session *s, int page, mk_rect user_rect, mk_quad *out, int max, int *n);
mk_status   mk_redact_apply(mk_session *s, const mk_mark *marks, int n,
                            const struct mk_sanitize_opts *san, struct mk_verify_plan **plan_out,
                            mk_progress *p);
mk_status   mk_sanitize(mk_session *s, const struct mk_sanitize_opts *o, mk_json_out *report);
mk_status   mk_verify_file(const char *path_utf8, const char *password_or_null,
                           const struct mk_verify_plan *plan, mk_json_out *report, mk_progress *p);

/* ---- text editing ---- */
typedef struct { int page; int run_id; mk_rect box; char *text; char font[96]; float size;
                 int embedded, subset, vertical, invisible; } mk_run;
mk_status   mk_run_at(mk_session *s, int page, float x, float y, mk_run *out);
mk_status   mk_run_measure(mk_session *s, const mk_run *r, const char *new_text,
                           float *new_width, float *room, int *font_tier, char *font_used, int cap);
mk_status   mk_run_replace(mk_session *s, const mk_run *r, const char *new_text, int flags,
                           mk_json_out *result);

/* ---- pages ---- */
typedef struct { int src; int page; int rotate; int blank; float w, h; } mk_plan_entry;   /* src 0 = this document */
mk_status   mk_pages_attach(mk_session *s, const char *path_utf8, const char *password, int *src_index);
mk_status   mk_pages_apply(mk_session *s, const mk_plan_entry *plan, int n, int flags, mk_progress *p);
mk_status   mk_pages_extract(mk_session *s, const int *pages, int n, const char *target_utf8,
                             const mk_save_opts *o);

/* ---- stamps ---- */
typedef struct {
    int   kind;                      /* MK_STAMP_WATERMARK, _HEADER, _FOOTER, _PAGENO, _BATES, _IMAGE */
    char  text[512];                 /* tokens {page} {pages} {date} {file} {bates} */
    char  image_path[520];
    char  font_family[96]; int bold; float size;       /* size 0 = fit to 80% of the page */
    float rgb[3]; float opacity;                       /* 0..1 */
    float angle;                     /* degrees; MK_ANGLE_DIAGONAL follows the page diagonal */
    int   anchor;                    /* 9-point grid */
    float margin_x_mm, margin_y_mm;
    int   under;                     /* draw beneath page content */
    int   tile;                      /* repeat across the page */
    char  page_range[128]; int odd_even; int skip_first;
    char  bates_prefix[32], bates_suffix[32]; int bates_start, bates_digits;
} mk_stamp;
mk_status   mk_stamp_apply(mk_session *s, const mk_stamp *st, char *id_out, int cap);
mk_status   mk_stamp_list(mk_session *s, mk_json_out *out);
mk_status   mk_stamp_remove(mk_session *s, const char *id);

/* ---- annotations ---- */
mk_status   mk_annot_add_markup(mk_session *s, int page, int kind, const mk_quad *q, int n,
                                const float rgb[3], float opacity, const char *note, int *id);
mk_status   mk_annot_add_freetext(mk_session *s, int page, mk_rect r, const char *text,
                                  const char *font_family, float size, const float rgb[3], int *id);
mk_status   mk_annot_add_note(mk_session *s, int page, float x, float y, const char *text, int *id);
mk_status   mk_annot_add_rect(mk_session *s, int page, mk_rect r, const float rgb[3], float width, int *id);
mk_status   mk_annot_add_image(mk_session *s, int page, mk_rect r, const char *image_path, int *id);
mk_status   mk_annot_set(mk_session *s, int page, int id, const char *key, const char *value);
mk_status   mk_annot_delete(mk_session *s, int page, int id);
mk_status   mk_annot_list(mk_session *s, int page_or_minus1, mk_json_out *out);
mk_status   mk_annot_export(mk_session *s, const char *target_utf8, int format);   /* CSV, MD, TXT */

/* ---- extras ---- */
mk_status   mk_fonts_report(mk_session *s, mk_json_out *out);
mk_status   mk_flatten(mk_session *s, int annots, int widgets);
mk_status   mk_compress_images(mk_session *s, int preset);
mk_status   mk_set_metadata(mk_session *s, const char *key, const char *value);
/* ===== END design 4.5 ===== */

/* ===== WP-1.1 additions (the 4.5 block above is unchanged) =====
 * Values and helpers the 4.5 comments name but do not define, plus the few functions a caller needs to use the render
 * pair and the save options correctly. All are implemented in mk_session.c, mk_save.c and mk_render.c. */
enum { MK_SAVE_FULL = 0 };                                   /* mk_save_opts.mode */
enum { MK_ENC_KEEP = 0, MK_ENC_NONE = 1, MK_ENC_AES256 = 2 };   /* mk_save_opts.encrypt; KEEP is the zero value */

/* Fills the design defaults: full rewrite, garbage 3, font subsetting when mk_request_doc_subset asked for it and the guard passes (decision
 * 0006, see mk_subset.c), object streams on, encryption kept, permissions all, no overwrite, no backup, no verify plan. */
void        mk_save_opts_init(mk_save_opts *o);

/* Rendering conventions (mk_render.c):
 *  - zoom is pixels per point, so 1.0 is 72 dpi and a shell at 100 % on a 96 dpi screen passes 96.0f / 72.0f;
 *  - clip is a rectangle in page space (points); an empty rectangle (x1 <= x0 or y1 <= y0) means the whole page;
 *  - rotate is added to the page's own rotation (0, 90, 180, 270);
 *  - *bgra_out is w * h * 4 bytes, B, G, R, A with A = 255, tightly packed, top row first; release it with mk_free();
 *  - fz_ctx_clone is a context from mk_context_clone(); a display list belongs to the session that made it and is
 *    released with mk_display_list_free() on the doc thread. */
void        mk_free(void *p);
void        mk_display_list_free(mk_session *s, void *display_list);
void        mk_release_memory(mk_session *s);                /* WP-3.5 (C46): evicts MuPDF's store (decoded images, cached glyphs and other cached objects that nothing holds); doc thread only; the document is unchanged */
void       *mk_context_clone(mk_session *s);                 /* NULL on failure; for a render thread */
void        mk_context_free(void *fz_ctx_clone);

/* The Korean text (design 6.9) for an error code that has one, else NULL; the shell shows it, the CLI adds it as "message_ko". */
const char *mk_error_text_ko(const char *code);

/* Stable codes in front of mk_last_error() text ("CODE: message"): FILE_NOT_FOUND, CANNOT_READ, FILE_LOCKED,
 * FILE_TOO_LARGE, PASSWORD_REQUIRED, PASSWORD_WRONG, NOT_PDF, DAMAGED, PAGE_RANGE, TARGET_EXISTS, TARGET_READONLY,
 * TARGET_LOCKED, FOLDER_READONLY, FOLDER_MISSING, DISK_FULL, LOCATION_UNAVAILABLE, WRITE_FAILED, VALIDATION_FAILED,
 * BACKUP_FAILED, OWNER_PASSWORD_REQUIRED, DAMAGED_SOURCE, CHANGED_ON_DISK (WP-4.8: the target changed since it was read, nothing written), REPLACE_FAILED (the replace failed and
 * the original is missing or changed: the new version and the backup are kept and named), TEMP_LOCKED (another program holds the temporary copy), CANCELLED, UNSUPPORTED, INTERNAL. mk_last_error(NULL) returns the last error of mk_open() and
 * mk_global_init() on the calling thread. */

/* ===== WP-0.2 additions ===== */

/* ---- JSON writer (mk_json.c) ----
 * One caller-owned growable UTF-8 buffer. Commas and nesting are tracked, so a document is written by calling
 * begin/key/value/end in order. Strings are escaped (quote, backslash, control characters, DEL, C1 controls,
 * U+2028/2029); invalid UTF-8 bytes become U+FFFD, so the output is always valid UTF-8 JSON. Any misuse or
 * allocation failure sets `error`; mk_json_complete() then returns 0. */
#define MK_JSON_MAX_DEPTH 32

struct mk_json_out {
    char          *buf;                        /* NUL-terminated after every call; NULL until first use */
    size_t         len, cap;
    int            depth;
    int            error;                      /* nonzero after allocation failure or structural misuse */
    int            after_key;                  /* a key was written and its value is pending */
    int            roots;                      /* completed top-level values */
    unsigned char  kind[MK_JSON_MAX_DEPTH];    /* '{' or '[' per level */
    unsigned char  has_item[MK_JSON_MAX_DEPTH];
};

void        mk_json_init(mk_json_out *j);
void        mk_json_free(mk_json_out *j);
void        mk_json_reset(mk_json_out *j);               /* empty the document, keep the allocation */
const char *mk_json_cstr(const mk_json_out *j);          /* "" when nothing was written */
int         mk_json_complete(const mk_json_out *j);      /* 1: no error, balanced, exactly one top-level value */
void        mk_json_begin_object(mk_json_out *j);
void        mk_json_end_object(mk_json_out *j);
void        mk_json_begin_array(mk_json_out *j);
void        mk_json_end_array(mk_json_out *j);
void        mk_json_key(mk_json_out *j, const char *utf8);
void        mk_json_str(mk_json_out *j, const char *utf8);
void        mk_json_strn(mk_json_out *j, const char *utf8, size_t n);
void        mk_json_int(mk_json_out *j, long long v);
void        mk_json_num(mk_json_out *j, double v);       /* NaN and infinities become null */
void        mk_json_bool(mk_json_out *j, int v);
void        mk_json_null(mk_json_out *j);
void        mk_json_raw(mk_json_out *j, const char *json_value);   /* caller guarantees one valid JSON value */
void        mk_json_kstr(mk_json_out *j, const char *key, const char *utf8);
void        mk_json_kint(mk_json_out *j, const char *key, long long v);
void        mk_json_knum(mk_json_out *j, const char *key, double v);
void        mk_json_kbool(mk_json_out *j, const char *key, int v);

/* ---- JSON reader (mk_json.c): a strict parser into a small tree ---- */
typedef struct mk_jv mk_jv;
enum { MK_JV_NULL = 0, MK_JV_BOOL, MK_JV_NUM, MK_JV_STR, MK_JV_ARR, MK_JV_OBJ };

mk_jv         *mk_json_parse(const char *utf8, size_t len, char *err, size_t errcap);   /* NULL and a message on error */
void           mk_jv_free(mk_jv *v);
int            mk_jv_type(const mk_jv *v);
const char    *mk_jv_str(const mk_jv *v);                 /* NULL unless a string */
double         mk_jv_num(const mk_jv *v);
int            mk_jv_bool(const mk_jv *v);
size_t         mk_jv_size(const mk_jv *v);                /* elements of an array, members of an object */
const mk_jv   *mk_jv_at(const mk_jv *arr, size_t i);
const mk_jv   *mk_jv_get(const mk_jv *obj, const char *key);

/* ---- command line (mk_cli.c, design 4.7) ----
 * argv[0] is the program name; argv[1] is the command. All strings are UTF-8. Writes one JSON document to
 * standard output (JSON lines in batch mode), diagnostics to standard error; returns the exit code of 4.7. */
int         mk_cli_main_utf8(int argc, char **argv);

/* ===== WP-1.2 additions: the system-font loader (mk_fonts.c, mk_fonts_report.c; design 5.1, 6.9) =====
 * Every context the core creates (the session's, its clones for render threads, the save validation) has MuPDF's three system
 * font hooks installed, serving Korean and other CJK fonts and non-embedded Latin fonts from the Windows fonts folders. Nothing
 * is installed by the caller and nothing needs the session: the hooks work from the first mk_open().
 *
 * THE FAILURE FLAG. A build without MuPDF's bundled CJK fonts cannot read text set in a non-embedded CJK font unless the loader
 * supplies one, and then it reports "0 found" without any error (design 5.1, run A). When MuPDF asks for a CJK font (or a
 * Hangul/Han/kana fallback) and the loader cannot supply one, because no suitable file is installed or the test switch is on,
 * the hook counts the request in the session. The count only grows for the life of the session.
 *
 *   mk_fonts_unavailable(s)  how many CJK font requests failed since mk_open(); 0 means none did.
 *   mk_fonts_require(s)      MK_OK when none failed; otherwise MK_E_UNSUPPORTED with mk_last_error() starting
 *                            "FONT_LOADER_UNAVAILABLE: System fonts could not be loaded. Operation stopped. (...)" and
 *                            mk_error_text_ko("FONT_LOADER_UNAVAILABLE") for the Korean text of design 6.9.
 *
 * RULE FOR WP-1.3 (text), WP-1.4/1.5 (PII), WP-1.6 and WP-1.8 (redaction, verifier) and every other search over text: read all
 * the pages first, then call mk_fonts_require(s) BEFORE reporting any result or count; on failure return that status and print
 * no "found" or "0 found" at all. In the CLI: `if (mk_fonts_require(s) != MK_OK) return mk_cli_fail_font_loader(cli, s);`
 * (declared in mk_fonts.h): exit 3, code FONT_LOADER_UNAVAILABLE. A command that works over a few pages and wants a narrower
 * test may compare mk_fonts_unavailable() before and after its own pass. Drawing a page does not refuse: render adds the warning
 * FONT_LOADER_UNAVAILABLE to its result instead.
 *
 * mk_fonts_report: the font report (4.5 block above): one JSON object {fonts, summary, non_embedded, loader}. See mk_fonts_report.c. */
int         mk_fonts_unavailable(mk_session *s);
mk_status   mk_fonts_require(mk_session *s);

/* ===== WP-1.9 additions: page operations (design 5.10); the 4.5 block above is unchanged =====
 *
 * mk_pages_attach() opens a second document (a PDF, or a picture that becomes a one-page document) as a source of pages
 * and returns its index (1, 2, ...; 0 is the session's own document). A plan entry then names {src, page}. Annotations and
 * form fields of an attached PDF are flattened into its pages in memory first (5.10 step 2); the file on disk is never touched.
 *
 * mk_plan_entry (4.5): src 0 = this document, page = 0-based page of that source, rotate = degrees added to the page's own
 * rotation (multiple of 90, may be negative), blank = 1 inserts an empty page (src and page are ignored; w and h in points,
 * 0 = the size and rotation of the nearest page that is not blank). A page listed twice becomes two independent page objects.
 *
 * mk_pages_apply flags (bookmarks of the result):
 *   MK_PAGES_BM_KEEP    the bookmarks of the session's document stay; those of attached sources follow as top-level entries
 *   MK_PAGES_BM_BYFILE  every source's bookmarks go under one parent named after the file (names: mk_pages_source_name)
 *   MK_PAGES_BM_NONE    the result has no bookmarks
 * In every mode a bookmark whose page is not in the plan disappears (its children stay under a grouping entry); the
 * same holds for links. The whole call is one journal operation named "pages.apply"; the file is not written (use mk_save). */
enum { MK_PAGES_BM_KEEP = 0, MK_PAGES_BM_BYFILE = 1, MK_PAGES_BM_NONE = 2 };
int         mk_pages_source_pages(mk_session *s, int src);                       /* page count of a source, 0 if it does not exist */
void        mk_pages_source_name(mk_session *s, int src, const char *name_utf8);  /* the name BM_BYFILE uses (default: file name) */

/* ===== WP-1.3 additions: the text index and find (mk_text.c, design 5.2; the internal structures are in core/src/mk_text.h) =====
 * mk_text_page builds the index of one page (0-based); free it with mk_text_free. Flags: MK_TEXT_DISPLAYED leaves optional-content layers as
 * the document has them (find bar, selection); without it every layer is switched on for the call and restored afterwards, so text on
 * hidden layers is present (PII, verifier, tests). MK_TEXT_NO_ALT skips the second pass with ActualText ignored.
 * mk_text_find searches pages from_page to the end for a needle (normalised like the page: NFC, width folding, dashes, dots, spaces;
 * matches across line breaks and table-cell gaps, see mk_text.h) and fills up to max hits (mk_hit, type MK_PII_CUSTOM, rule "find",
 * page 0-based, exact quads, one per row and per cell). Flags: MK_FIND_CASE, MK_FIND_WORD, MK_FIND_DISPLAYED (as MK_TEXT_DISPLAYED),
 * MK_FIND_NO_ALT, MK_FIND_LOOSE (the verifier's rule: spaces, line breaks and cell gaps may stand between any two characters, dashes and dots
 * between two digits or where the needle has a separator: "01012345678" and "010-1234-5678" both find 010-1234-5678 and 010 1234 5678). It follows the font-loader rule of WP-1.2: after reading the pages it calls mk_fonts_require() and fails with
 * FONT_LOADER_UNAVAILABLE instead of reporting a count. Free the hits with mk_text_hits_free (the array stays the caller's).
 * With MK_FIND_DISPLAYED | MK_FIND_NO_ALT, the flags of the find bar, the text of form fields and text boxes is searched too, after the text of the page.
 * mk_text_select (4.5) is not implemented: it belongs to the selection work package (1.14). */
enum { MK_TEXT_DISPLAYED = 1, MK_TEXT_NO_ALT = 2 };
enum { MK_FIND_CASE = 1, MK_FIND_WORD = 2, MK_FIND_DISPLAYED = 4, MK_FIND_NO_ALT = 8, MK_FIND_LOOSE = 16 };
/* mk_hit.location and mk_hit.flags values that 4.5 names in comments. */
enum { MK_LOC_PAGE = 0, MK_LOC_ANNOT, MK_LOC_FORM, MK_LOC_OUTLINE, MK_LOC_METADATA, MK_LOC_ATTACHMENT_NAME };
enum { MK_HIT_CROSSLINE = 1, MK_HIT_ALLOWLISTED = 2, MK_HIT_MASKED_ALREADY = 4, MK_HIT_INVISIBLE_TEXT = 8 };
void        mk_text_hits_free(struct mk_hit *hits, int n);

/* ===== WP-1.13 additions: what the window shell needs (design 4.2; mk_render.c, mk_session.c) =====
 * Cancellable rendering. A render cookie is a MuPDF fz_cookie behind an opaque handle: the doc thread makes one, resets it before
 * each render and passes it to mk_render_list_ex(); any other thread calls mk_render_cookie_abort() to stop that render at the next
 * device call (the call then returns MK_E_CANCELLED and no bitmap). mk_render_list() is mk_render_list_ex() with a private cookie. */
typedef struct mk_render_cookie mk_render_cookie;
mk_render_cookie *mk_render_cookie_new(void);
void        mk_render_cookie_reset(mk_render_cookie *c);
void        mk_render_cookie_abort(mk_render_cookie *c);       /* safe from any thread */
void        mk_render_cookie_free(mk_render_cookie *c);
mk_status   mk_render_list_ex(void *fz_ctx_clone, void *display_list, float zoom, int rotate, mk_rect clip,
                              int *w, int *h, unsigned char **bgra_out, mk_render_cookie *c);
/* 1.0.3: reads that another thread can stop, and errors that nothing caught.
 * mk_stop_use: from now on the reads of the calling thread (a page's display list, its text, the bookmarks, the labels, the font report) look at this cookie;
 * after mk_render_cookie_abort() they end at the next step and return MK_E_CANCELLED, never a part of an answer. NULL: no read of this thread is stopped (as it was
 * before, and as every edit, save, redaction and verification needs it). mk_stopped: 1 when the calling thread's cookie was aborted.
 * mk_guarded: runs fn(arg); 0 when it ran to its end, 1 when an engine error that nothing caught cut it off. Without a guard MuPDF ends the program there. What fn had
 * allocated is lost; the caller reports the failure and, when fn was working on a session, calls mk_after_cutoff() before it uses the session again (an unfinished change
 * is taken back). Guards nest. */
void        mk_stop_use(mk_render_cookie *c);
int         mk_stopped(void);
int         mk_guarded(void (*fn)(void *arg), void *arg);
void        mk_after_cutoff(mk_session *s);
void        mk_test_uncaught(mk_session *s);                   /* the tests: an engine error outside every fz_try; does not return */
/* 1 while a file is being written by this process (any thread may ask): the program must not be ended then. */
int         mk_saving(void);
/* 1 when MuPDF had to repair the file (design 6.9 "Damaged file"): the shell shows the notice. Cheap; mk_doc_info() is not. */
int         mk_was_repaired(mk_session *s);
int         mk_reload_count(mk_session *s);          /* 1.0.1: how often a save has replaced the document by the saved file, which numbers its objects anew: object numbers kept from an earlier count are void */
/* PNG file from a BGRA bitmap (alpha is written as opaque), through MuPDF's PNG writer and a private context, so it needs no
 * session: the self-test screenshots (design 8.5). */
mk_status   mk_write_png_bgra(const char *path_utf8, const unsigned char *bgra, int w, int h);

/* ===== WP-1.4 additions: PII detection of 주민등록번호, 외국인등록번호 and phone numbers (design 5.3.1, 5.3.2, 5.3.5 to 5.3.7) =====
 * The 4.5 block is unchanged. mk_pii_scan() and mk_pii_free() of that block are implemented in mk_pii.c.
 *
 * mk_hit has no room for a subtype name, a context label, tags or the place of a non-page hit, so mk_pii_scan_ex() returns a parallel
 * array of mk_pii_info (same index) and the CLI and the shell print both: mk_pii_items_json() is the one writer of the "items" array
 * of design 4.7. mk_pii_opts_init() sets the design defaults (types: name, rrn and phone; the name layers are WP-1.5).
 *
 * Subtypes (mk_hit.subtype). MK_PII_RRN: MK_RRN_SUB_RRN, _FRN (외국인등록번호), _MASKED (already masked, never checked). MK_PII_CORPNO: 1.
 * MK_PII_PHONE: the MK_PHONE_* values; a number whose label says fax is MK_PHONE_FAX with the underlying kind in the tags
 * (MK_TAG_LANDLINE or MK_TAG_VOIP), as decision 0002 rules.
 *
 * The font rule of WP-1.2 holds: the pages are read first, then mk_fonts_require() is called, and a failed loader returns
 * MK_E_UNSUPPORTED with no hits at all. TEXT_UNRELIABLE, SCANNED_PAGE and PICTURE_PAGE (5.2) are written into `warnings`, which the caller opens
 * as a JSON array first (mk_text_warnings_json does the same); a page with either warning is never silently "0 found".
 *
 * Non-page locations (5.3.5, WP-1.4): annotation contents, authors, subjects and rich text (the last two 1.0.1), link URIs, form field names and values, outline titles, the
 * Info dictionary, XMP text and attachment names and descriptions are scanned by the same matchers (opts.scan_*). Their hits have
 * location MK_LOC_ANNOT / _FORM / _OUTLINE / _METADATA / _ATTACHMENT_NAME, no quads, and page -1 except annotations and links (their page).
 * Applying them (blanking the item) is sanitising, WP-1.7. */
enum { MK_RRN_BACK6 = 0, MK_RRN_BACK7 = 1, MK_RRN_FULL = 2 };                    /* mk_pii_opts.rrn_mask: back6 is the default (decision D3) */
enum { MK_RRN_SUB_RRN = 1, MK_RRN_SUB_FRN = 2, MK_RRN_SUB_MASKED = 3 };
enum { MK_PHONE_MOBILE = 1, MK_PHONE_LANDLINE, MK_PHONE_VOIP, MK_PHONE_SAFE, MK_PHONE_REPRESENTATIVE, MK_PHONE_FAX };
enum { MK_TAG_LONG_CHAIN = 1, MK_TAG_ACCOUNT_MAYBE = 2, MK_TAG_ALLOWLIST = 4, MK_TAG_LANDLINE = 8, MK_TAG_VOIP = 16,
       MK_TAG_INSIDE_WORD = 32, MK_TAG_REFERENCE = 64, MK_TAG_MISREAD = 128 };                          /* mk_pii_info.tags; INSIDE_WORD is WP-1.5, REFERENCE (a number with a reference label, "참고번호 가능") WP-2.3b;
                                                                                  * MISREAD (1.1): in a picture, nearly a number: its place counts, not its digits */

typedef struct mk_pii_info {
    const char *type, *subtype;     /* "rrn", "frn"-style names: static strings */
    const char *label;              /* the context label that was found ("주민등록번호"), static, or NULL */
    unsigned    tags;               /* MK_TAG_*: 긴 번호의 일부, 계좌번호 가능, 허용 목록, landline/voip under a fax label, 참고번호 가능 (WP-2.3b) */
    char        where[48];          /* non-page hits: "info:Author", "annotation:Text:contents", "outline:title" ...; "" on a page */
    char        alt[2][24];         /* losers of an overlap (5.3.6) as "type/subtype", for display */
    int         n_alt;
    int         pass2;              /* found only in the second (ActualText ignored) pass */
    char        layer;              /* WP-1.5, names: 'a' typed, 'b' context, 'c' sweep; 0 for every other type */
    const char *variant;            /* WP-1.5, names: the variant of 5.3.3 ("exact", "spaced", "latin" ...) or the trigger ("label" ...), static */
    int         from;               /* decision 0008, propagated names: the id of the hit that confirmed the name, 0 for every other hit (see the block at the end) */
    int         object;             /* 1.0.1, non-page hits: the object number of the annotation, bookmark, field or file specification that holds the string, 0 when it has none: two bookmarks share a `where` */
} mk_pii_info;

/* Inputs and outputs of one scan that the 4.5 signature cannot carry. All fields zero = defaults. */
typedef struct mk_pii_run {
    int     today_y, today_m, today_d;       /* in: the date the age rule uses; 0 = the system clock (tests fix it) */
    const int *pages; int n_pages;           /* in: 0-based pages to scan; NULL = all */
    int     no_alt;                          /* in: skip the second pass with ActualText ignored */
    double *ms_index, *ms_match;             /* in: NULL, or arrays with one slot per scanned page: text index time, matcher time (ms) */
    int     pages_scanned;                   /* out */
    double  ms_nonpage;                      /* out: time of the non-page locations */
    int    *unreliable; int n_unreliable;    /* out: 0-based pages with TEXT_UNRELIABLE (free with mk_pii_run_free) */
    int    *scanned;    int n_scanned;       /* out: 0-based pages with SCANNED_PAGE */
    int     cjk_requests, cjk_failed;        /* out: what the font loader reported over the scan (WP-1.2) */
    int     name_mark_title;                 /* in (WP-1.5): the mark of a name also covers the title or honorific after it (호칭·직함까지 가림) */
    const char *const *stop_words; int n_stop;   /* in (WP-1.5): extra stop words (UTF-8), merged with core/data/ko_name_stop.txt ("항상 제외") */
    int     no_name_propagate;               /* in (decision 0008): 1 switches the promotion of confirmed names off (the setting NamePropagate = 0); 0 = on, the default */
    int     propagated_names;                /* out (decision 0008): how many distinct confirmed names were looked for everywhere */
    double  ms_propagate;                    /* out (decision 0008): the time of that second pass over the pages and the non-page locations */
    int    *picture;    int n_picture;       /* out (WP-2.7, C50): 0-based pages with 20 or more real characters and a picture on them (5 % of the page or more; it took 85 % before 1.0.1 and half before 1.1): not scans, but the picture's own text is not in the index (free with mk_pii_run_free) */
    int     nonpage_cut;                     /* out (1.1): how many kinds of place outside the pages (form fields, bookmarks, ...) were not read to their end; each is a NONPAGE_SCAN_INCOMPLETE warning too */
} mk_pii_run;

void        mk_pii_opts_init(mk_pii_opts *o);
mk_status   mk_pii_scan_ex(mk_session *s, const mk_pii_opts *o, mk_pii_run *run, mk_hit **hits, mk_pii_info **info, int *n,
                           mk_json_out *warnings, mk_progress *p);
void        mk_pii_run_free(mk_pii_run *r);
const char *mk_pii_type_name(mk_pii_type t);                          /* "rrn", "phone", "corpno" ... */
const char *mk_pii_subtype_name(mk_pii_type t, int subtype);          /* "rrn", "frn", "rrn_masked", "mobile", "fax" ... */
const char *mk_pii_conf_name(mk_conf c);                              /* "high", "medium", "low" */
/* Writes the items of design 4.7 as one JSON array: id, type, subtype, page (1-based, -1 for a document-level item), location,
 * text, normalized, quads, mask, confidence, score, rule, context, label, flags, tags, alternates, checked, and where / pass2 when set. */
void        mk_pii_items_json(mk_json_out *j, const mk_hit *hits, const mk_pii_info *info, int n);

/* ===== WP-1.5 additions: the name layers (mk_pii_name.c, design 5.3.3); the 4.5 block above is unchanged =====
 * MK_PII_NAME hits come from three layers: (a) the names typed in mk_pii_opts.names (variants: spacing, suffix, particle, Latin forms,
 * given name only, surname plus title, aliases, embedded in a longer word), (b) context triggers (a label, a label in the cell above, an
 * honorific or a job title after the name), (c) the surname-dictionary sweep (Low, unchecked, group "이름일 수 있음"). name_context and
 * name_sweep switch (b) and (c); mk_pii_opts_init() puts MK_PII_NAME into the default types with both on. mk_hit.subtype is the layer
 * (MK_NAME_SUB_*); mk_pii_info.layer and .variant say which layer and which variant or trigger. The mark covers the name only; with
 * mk_pii_run.name_mark_title it also covers the title or honorific that follows. mk_pii_run.stop_words merges the user's own stop words.
 * mk_hit.normalized of a Hangul name is its NFC form without spaces (decision 0002); of a Latin name the lower-case tokens in written
 * order, the given part joined ("hong gildong"). Names in the non-page locations (bookmarks, annotation authors, Info fields) use layer (a)
 * and, when switched on, (b) and (c) over the string. */
enum { MK_NAME_SUB_QUERY = 1, MK_NAME_SUB_CONTEXT = 2, MK_NAME_SUB_SWEEP = 3 };

/* ===== WP-1.10 additions: stamps (mk_stamp.c, design 5.11); the 4.5 block above is unchanged =====
 * mk_stamp_init fills the defaults of a kind (the zero struct is not usable: opacity 0 is refused). mk_stamp_apply stamps the
 * pages the page range, odd/even and skip_first select, in one journal operation "stamp.apply", and returns the id of the stamp
 * ("S1", "S2" ...). mk_stamp_apply_ex adds the start number of page numbers and a report of what was made.
 *   text         tokens {page} {pages} {date} {file} {bates}; empty text means "{page}" for MK_STAMP_PAGENO, "{bates}" for MK_STAMP_BATES
 *   font_family  empty = Malgun Gothic (design 5.11 default); any installed family whose font may be embedded; only the used glyphs are
 *                kept: the font is subset when the stamp is added (decision 0006), not at save
 *   size         points; 0 = a text or image watermark that fills 80 % of the page (image: size is the width in points)
 *   angle        degrees, positive rises to the right; MK_ANGLE_DIAGONAL follows the page diagonal
 *   anchor       MK_ANCHOR_*; margin_x_mm, margin_y_mm from the visible page edge (the crop box)
 *   tile         repeat the text or image over the page
 *   under        the stamp is drawn before the page content (default: over)
 *   bates_*      Bates number = prefix + zero-padded counter (bates_digits, default 6) + suffix, counting from bates_start
 * page_start in mk_stamp_ext: 0 numbers pages by their place in the file; N >= 1 gives the first stamped page N (so skipping a
 * cover and starting at 1 numbers the second page "1"); {pages} is then the last number shown.
 * mk_stamp_list writes a JSON array of {id, kind, created, text, pages (1-based), page_count, xobjects}. mk_stamp_remove takes
 * one id, or NULL or "*" for every Meok stamp, and touches nothing that Meok did not make. */
enum { MK_STAMP_WATERMARK = 1, MK_STAMP_HEADER, MK_STAMP_FOOTER, MK_STAMP_PAGENO, MK_STAMP_BATES, MK_STAMP_IMAGE };
enum { MK_ANCHOR_TL = 0, MK_ANCHOR_TC, MK_ANCHOR_TR, MK_ANCHOR_ML, MK_ANCHOR_C, MK_ANCHOR_MR, MK_ANCHOR_BL, MK_ANCHOR_BC, MK_ANCHOR_BR };
enum { MK_STAMP_ALL = 0, MK_STAMP_ODD = 1, MK_STAMP_EVEN = 2 };                         /* mk_stamp.odd_even */
#define MK_ANGLE_DIAGONAL (-1000.0f)
typedef struct { int page_start; } mk_stamp_ext;
typedef struct { char id[16]; int pages, xobjects, fonts, streams; } mk_stamp_result;   /* pages stamped, Form XObjects made, fonts added, page streams made */
void        mk_stamp_init(mk_stamp *st, int kind);
/* WP-2.9 (C70): the words in braces of a stamp text that are not tokens. The tokens are {page} {pages} {date} {file} {bates} (MK_STAMP_TOKENS); a word in braces of letters, digits
 * and underscores that starts with a letter ({total}, {Page}) and is none of them is printed as typed on every page, which is rarely what was meant. Fills tokens[0..n-1]
 * (each "{word}", at most `max`, every word once, in order of appearance) and returns n. The engine itself does not refuse such a text: the command line warns, the window refuses. */
#define MK_STAMP_TOKENS "{page}, {pages}, {date}, {file}, {bates}"
int         mk_stamp_unknown_tokens(const char *text_utf8, char (*tokens)[24], int max);
mk_status   mk_stamp_apply_ex(mk_session *s, const mk_stamp *st, const mk_stamp_ext *ext, mk_stamp_result *res);

/* ===== WP-1.12 additions: annotations and extras (mk_annot.c, mk_extras.c; design 5.8 and 5.12); the 4.5 block above is unchanged =====
 *
 * ANNOTATION ID. `id` is the object number of the annotation's dictionary: stable while the session lives (also across undo and redo),
 * invalid after mk_save (the session is reloaded and the objects renumbered, appendix B10). mk_annot_list gives the current ids. /NM, the
 * annotation's name ("mk" + 16 hex digits, written by every add), survives saving: mk_annot_find turns a name into page and id.
 * Pages are 0-based in the C API and 1-based in the JSON that mk_annot_list writes (the CLI schema, design 4.7).
 *
 * mk_annot_add_markup kind: MK_ANNOT_HIGHLIGHT, _UNDERLINE, _STRIKEOUT. quads are in page space (what mk_text_find gives); rgb NULL = the type's
 * default colour, opacity 0 = 1, note = the comment (or NULL). mk_annot_add_note: x, y is the top-left of the icon. mk_annot_add_rect:
 * border width 0 = 1 pt. mk_annot_add_freetext: font_family NULL or "" = 맑은 고딕; the font must allow embedding (FONT_NOT_EMBEDDABLE
 * otherwise, B8); size 0 = 12 pt; the box grows downwards when the text does not fit; text is wrapped at spaces. mk_annot_add_image: a PNG or
 * JPEG file; r.y1 <= r.y0 takes the height from the picture's aspect ratio, an empty r makes it 2 inches wide. Text boxes and image stamps
 * add fonts or images: a text box embeds a subset holding the glyphs it draws (decision 0006), changing its contents embeds a new one.
 * mk_annot_set keys: "contents", "author", "color" ("r,g,b" 0..1 or "#rrggbb"), "opacity", "rect" ("x0,y0,x1,y1" in page space). Changing the
 * contents of a text box lays it out again; of any other annotation it leaves the appearance alone. Annotations of other producers are
 * touched only by this call, never by add, delete of another annotation, list or export.
 * mk_annot_list writes a JSON array (id, page, type, name, author, date, contents, rect, quads and text for markup, color, opacity,
 * has_appearance, font). mk_annot_export writes CSV (UTF-8 with byte order mark; a cell that starts with = + - @ gets a leading quote), Markdown or
 * text. mk_annot_set_default_author sets the author (the setting AnnotAuthor) written by the next adds; process-wide, empty by default.
 *
 * MK_PERM_*: the permission bits of mk_save_opts.permissions (the PDF specification's bits; PDF_PERM_* in MuPDF).
 * mk_encrypt_options fills `o` for AES-256: both passwords printable ASCII, an omitted owner password becomes the user password (an empty
 * owner password would open the file as its owner), `permissions` is a mask of MK_PERM_* (MK_PERM_ALL: everything). mk_decrypt_options sets
 * MK_ENC_NONE. mk_save still refuses to change the protection of a restricted file unless the session was opened with its owner password.
 * mk_compress_images presets: MK_COMPRESS_SCREEN (images above 150 dpi to 150, JPEG 60) and MK_COMPRESS_PRINT (above 300 to 300, JPEG 80), only
 * where the result is smaller; it also calls mk_request_doc_subset. mk_flatten leaves links alone and fails if an annotation
 * or field is still on a page afterwards. mk_set_metadata keys: Title, Author, Subject, Keywords, Creator, Producer (or "info:Title" ...). */
enum { MK_ANNOT_HIGHLIGHT = 1, MK_ANNOT_UNDERLINE, MK_ANNOT_STRIKEOUT };
enum { MK_EXPORT_CSV = 0, MK_EXPORT_MD, MK_EXPORT_TXT };
enum { MK_COMPRESS_SCREEN = 1, MK_COMPRESS_PRINT = 2 };
enum { MK_PERM_PRINT = 1 << 2, MK_PERM_MODIFY = 1 << 3, MK_PERM_COPY = 1 << 4, MK_PERM_ANNOTATE = 1 << 5, MK_PERM_FORM = 1 << 8,
       MK_PERM_ACCESSIBILITY = 1 << 9, MK_PERM_ASSEMBLE = 1 << 10, MK_PERM_PRINT_HQ = 1 << 11, MK_PERM_ALL = (int)0xFFFFFFFC };
void        mk_annot_set_default_author(const char *utf8);
/* ===== Font subsetting scope (decision 0006, mk_subset.c; supersedes design 4.6 step 3) =====
 * Fonts that Meok adds (stamps, text boxes) are subset when they are added; a save never subsets because a font was added.
 * mk_request_doc_subset(s) asks the NEXT mk_save to cut the fonts of the whole document down to the glyphs MuPDF finds in page content, Form
 * XObjects and annotation appearances (pdf_subset_fonts, never with a page list). It is for compress and for a redaction save. It runs only if
 * a guard passes: when a font file that is reachable from a tiling pattern, an ExtGState soft mask, a Type 3 font, a Link or Popup appearance
 * or the AcroForm /DR is also listed where MuPDF looks (page, Form XObject, annotation appearance), the subsetting is SKIPPED for the whole
 * document, the file is saved with its fonts as they are, and the save report says so: "warnings" contains "FONT_SUBSET_SKIPPED",
 * "font_subset" is "skipped" and "font_subset_reason" is "pattern", "softmask", "type3", "acroform-dr", "extgstate", "annotation" or
 * "unreadable". "font_subset" is otherwise "done", "failed" (also warning SUBSET_FONTS_FAILED) or "not_requested". The request is cleared when the
 * session reloads after the save. mk_save_opts.subset_fonts = 0 turns the subsetting off whatever was requested. */
void        mk_request_doc_subset(mk_session *s);
mk_status   mk_annot_find(mk_session *s, const char *name_utf8, int *page, int *id);
mk_status   mk_annot_name(mk_session *s, int page, int id, char *out, size_t cap);
mk_status   mk_encrypt_options(mk_session *s, mk_save_opts *o, const char *user_pw, const char *owner_pw, int permissions);
mk_status   mk_decrypt_options(mk_session *s, mk_save_opts *o);

/* ===== WP-2.9 (C4, design D4): editing permissions (mk_perm.c) =====
 * Every function that changes the document (annotations, stamps, text edit, redaction, sanitise, flatten, compress, properties, page operations) is refused with
 * MK_E_PERMISSION and the code EDIT_NOT_PERMITTED ("Editing is restricted. Enter the owner password.", design 6.9) when the file's permission flags forbid it and
 * the session does not hold the owner password; nothing is changed. The permission an operation needs is the table at the top of mk_perm.c (annotations: annotate,
 * page operations: assemble, everything else: modify). Saving, saving as a copy and extracting nothing but a copy are not changes. The owner password lifts the
 * refusals; a save keeps the encryption dictionary as it was (same owner password, same permissions) unless the operation is encrypt or decrypt.
 *   Pages put into another document (C85): mk_pages_attach refuses a file that forbids copying (bit 5) or assembling (bit 11; revision 2: bit 4) unless it was opened with its
 *                             owner password (the password given to mk_pages_attach is tried as the owner password too), MK_E_PERMISSION, code SOURCE_RESTRICTED. HonorPermissions = 0 passes it.
 *   mk_authenticate           the owner password, in a session that is open (MK_E_PASSWORD, code PASSWORD_WRONG, when it is not the owner password; the session is
 *                             then as before). The session keeps it for its saves.
 *   mk_editing_restricted     1 when the document forbids modify, annotate or assemble and this session cannot lift it (mk_doc_info: "editing_restricted").
 *   mk_is_owner               1 when the session holds the owner password.   mk_session_password: the password the session holds ("" if none; do not log it).
 *   mk_set_honour_permissions process-wide, default 1. The window sets 0 for the setting HonorPermissions = 0 (every refusal passes); the command line never does.
 *   mk_take_signed_notice     (C14) 1 once when a save on this thread since the last call wrote a copy of a document that holds a signed signature field: the signature
 *                             is not valid in the copy (design 4.6, 6.9 "Signed document"). The command line turns it into a warning (code SIGNED_DOCUMENT) after every command. */
mk_status   mk_authenticate(mk_session *s, const char *password);
int         mk_editing_restricted(mk_session *s);
int         mk_denied_permissions(mk_session *s);        /* the MK_PERM_MODIFY, _ANNOTATE and _ASSEMBLE bits this session lacks (0 for the owner and for a file that is not encrypted); a question that cannot be answered counts as "lacks" */
int         mk_is_owner(mk_session *s);
const char *mk_session_password(mk_session *s);
void        mk_set_honour_permissions(int honour);
int         mk_honour_permissions(void);
int         mk_take_signed_notice(void);

/* ===== WP-1.14 additions: selection, one-page find, bookmarks, page labels (mk_select.c, mk_outline.c; design 5.2, 6.2) =====
 * mk_text_select (declared in the 4.5 block): the two points are in displayed page space (the space of the glyph quads). mode:
 *   MK_SEL_CHAR  from the caret nearest to (ax, ay) to the caret nearest to (bx, by); equal points select nothing
 *   MK_SEL_WORD  the words under both points and everything between (a word is a run of letters and digits on one line, a run of
 *                spaces, or one other character); equal points select one word
 *   MK_SEL_LINE  the visual rows under both points and everything between
 *   MK_SEL_ALL   the whole page (the points are ignored)
 * quads receives up to max quads (one per row and per table-cell gap, as a find match has), *n how many; quads may be NULL. utf8_out
 * (may be NULL) receives the text as extracted, malloc'd, release with free(): "\t" where the index has a cell gap, "\n" between rows.
 * It works on the index alone and touches no document: the UI thread may call it on an index the doc thread built (mk_text_free is
 * equally safe), but mk_text_page itself is for the doc thread.
 *
 * mk_text_find_page: one page of mk_text_find (the shell's search runs a page at a time so that it can stop between pages and let a
 * visible page render first). Flags as mk_text_find; hits are mk_hit as there. Release with mk_text_hits_free(hits, n), then free(hits).
 *
 * mk_outline: the bookmarks in document order, level 0 = top, page 1-based (0 = the destination could not be resolved), title UTF-8.
 * mk_has_page_labels: 1 when the catalogue has /PageLabels. mk_page_label: the label of a page as a reader shows it ("iv", "A-3",
 * or the plain number when there are no labels). All three are for the doc thread. */
enum { MK_SEL_CHAR = 0, MK_SEL_WORD = 1, MK_SEL_LINE = 2, MK_SEL_ALL = 3 };
mk_status   mk_text_find_page(mk_session *s, int page, const char *needle_utf8, int flags, struct mk_hit **hits, int *n);
typedef struct { int level; int page; char *title; } mk_outline_item;
mk_status   mk_outline(mk_session *s, mk_outline_item **items, int *n);
void        mk_outline_free(mk_outline_item *items, int n);
int         mk_has_page_labels(mk_session *s);
mk_status   mk_page_label(mk_session *s, int page, char *buf, int cap);
/* 1.0.3: the labels of the pages 0 .. n - 1 at once, each in its own `stride` bytes of buf: the tree is read one time, not once per page. */
mk_status   mk_page_labels(mk_session *s, char *buf, int n, int stride);

/* ===== WP-1.6 additions: redaction (mk_redact.c, mk_redact_scan.c, design 5.4); the 4.5 block above is unchanged =====
 * mk_mark (4.5): page is 0-based; quads are in page space (points, top left, after /Rotate and the crop box) and are the exact union of the
 * characters to remove (a PII hit's `mask`, a find hit's quads): one mark, one /Redact annotation, one or more quads (a hit across a line break
 * has two). source_hit < 0 marks a manual mark: its quads are rectangles and the core snaps them to whole glyphs (5.4.1: every character whose
 * box meets the rectangle by more than 0.02 pt gets its full quad, one quad per run in a row; the rectangle itself stays, for images and OCR).
 * Marks with source_hit >= 0 are used as given (a neighbour that only shares an edge with the quads must survive, T-RED-03). A mark whose
 * characters are all invisible (an OCR layer) grows by 15 % of its height on both sides. vector_mode MK_VEC_TOUCHED also removes every line the
 * mark touches (a second pass; the default MK_VEC_COVERED removes only lines wholly inside the mark). rasterise = 1 replaces the whole page by
 * a picture of it with the marks painted black (5.4.6; n_quads may be 0 then). expect_gone is for the verifier (WP-1.8) and is not read here.
 *
 * mk_redact_apply (4.5) and mk_redact_apply_ex run ONE journal operation named "redact": marks, annotations and widgets under a mark, MuPDF's
 * redaction with every option set, the stored text of Meok stamps, the mandatory clean-up of 5.4.4 (thumbnails, structure tree, private data), and
 * the ToUnicode maps of the fonts of the redacted pages. They do not write a file: mk_save subsets the fonts and rewrites everything (the session
 * is marked so). Undo before the save restores the document. The font-loader rule of WP-1.2 holds: pages are read first, and a failed loader is
 * FONT_LOADER_UNAVAILABLE with nothing changed. `san` (mk_redact_apply) or mk_redact_opts.san (mk_redact_apply_ex) runs the sanitise step of WP-1.7 inside the same operation, after the clean-up; *plan_out is filled as the WP-1.8 block says.
 * mk_redact_apply_ex writes one JSON object into `result` (caller-initialised; may be NULL): marks, pages (1-based), passes, annots_created,
 * removed {annotations, widgets, links, items}, images [{object, blanked_pages, other_pages}] (V6 data: other pages that still draw the image),
 * rasterised, cleanup {...} and warnings (SCANNED_PAGE, PICTURE_PAGE, TEXT_UNRELIABLE, IMAGE_SHARED, FORM_VALUE_SHARED, EXISTING_REDACT_ANNOTS).
 * mk_redact_snap: out[0] is the rectangle, out[1..] the quads of the touched characters; MK_E_ARG SNAP_OVERFLOW when max is too small. */
enum { MK_VEC_COVERED = 0, MK_VEC_TOUCHED = 1 };
typedef struct {
    int raster_dpi;                                  /* 0 = 200 dpi; 72 to 600 */
    const struct mk_sanitize_opts *san;              /* WP-1.7: sanitise inside the same journal operation (step 5 of 5.4), NULL = none */
    mk_json_out *san_report;                         /* WP-1.7: caller-initialised; receives the sanitise report (mk_sanitize report below) when san is set */
    struct mk_verify_plan **plan_out;                /* WP-1.8: receives the verify plan of this run (see the WP-1.8 block); NULL = none */
    const char *const *confirm; int n_confirm;       /* WP-2.2: strings that the person confirmed without a mark (typed text, typed names): the sweep removes them too */
} mk_redact_opts;mk_status   mk_redact_apply_ex(mk_session *s, const mk_mark *marks, int n, const mk_redact_opts *o, mk_json_out *result, mk_progress *p);

/* ===== WP-1.7 additions: sanitising for sharing (mk_sanitize.c, mk_cmd_sanitize.c; design 5.5 and 5.3.5); the 4.5 block above is unchanged =====
 * mk_sanitize (4.5) is one journal operation named "sanitize"; the file is written by mk_save (never by this call). mk_redact_apply_ex runs the same
 * code inside the "redact" operation (mk_redact_opts.san), so one undo restores both. Profiles of mk_sanitize_opts_init:
 *   MK_SAN_SHARE  Author, Subject and Keywords of the Info dictionary, XMP, annotation authors (/T), attachments, JavaScript and actions, the
 *                 clean-up of 5.4.4 (thumbnails, structure tree, private data). Comments, bookmarks and form fields are kept.
 *   MK_SAN_FULL   everything of share, plus every Info key, all comments and markup (removed), all bookmarks, form fields flattened.
 *   MK_SAN_HITS   nothing but the targets below (the checked non-page hits of a scan).
 *   MK_SAN_NONE   all items kept (the caller sets the items it wants).
 * Hidden layers are reported only (5.5). Earlier revisions go with every save (full rewrite): the report says how many the source had.
 *
 * TARGETS (5.3.5, carried item C19). A mk_np_target is one checked hit with location != MK_LOC_PAGE (mk_np_targets_collect builds the array from a scan; the
 * strings stay owned by the hits). `where` is mk_pii_info.where ("annotation:Text:contents", "annotation:Text:author", "annotation:Text:subject", "annotation:Text:richtext", "link:uri", "attachment:file",
 * "attachment:description", "attachment:name", "form:<field>", "form-name", "outline:title", "info:<Key>", "xmp"), `text` the matched text, `page` the 0-based
 * page of an annotation or link or -1. Applying a target finds the items at that place whose text contains `text` (so a scan of another session or of the
 * same file in another process works; two equal strings in two items are both treated, unless `object` (1.0.1, mk_pii_info.object; 0 = any) says which one is meant) and then:
 *   annotation contents  the matched text becomes "***" in /Contents and /RC goes; an annotation whose appearance draws text (FreeText, Stamp, any with a
 *                        font in its appearance) is deleted instead; annotation author: /T is deleted; link URI: the link is deleted;
 *   annotation subject   the matched text becomes "***" in /Subj; rich text (/RC, reported only where it says something else than /Contents): /RC is deleted, or the
 *                        annotation when its appearance draws text (1.0.1);
 *   outline title        the matched text becomes "***" (the outline keeps its structure); with opts.bookmarks = MK_SAN_BM_HITS the bookmark is removed
 *                        instead, its children take its place and /First /Last /Prev /Next /Parent /Count are rewritten;
 *   Info field           the key is deleted; XMP: the whole packet is deleted (a packet cannot be edited safely);
 *   form value           /V and /DV go and the widget appearances are emptied; form name: the matched text becomes "***";
 *   attachment name or description  the attachment is removed (name-tree entry or FileAttachment annotation, and its /AF references).
 * A deleted annotation is scrubbed (every key removed) so that a structure-tree reference cannot keep its text in the file, and replies (/IRT) lose their
 * link to it. The report lists every target with the number of items it was applied to; a target that matched nothing is NONPAGE_TARGET_NOT_FOUND.
 *
 * REPORT (JSON object): profile-independent. "items": [{id, status "removed"|"kept"|"not_present", count (present before), removed}], ids info, xmp,
 * annotation_authors, comments, attachments, javascript, bookmarks, form_fields, hidden_layers, thumbnails, structure_tree, private_data, form_values_unshown (1.0.1), revisions;
 * "info_remaining" (the Info keys that stay), "targets" {given, applied, not_found, list[{where, page (1-based, -1), expect_gone, items, action}]},
 * "warnings". expect_gone is the hit's normalized string (else its text): the verifier's V3 input (5.6). */
enum { MK_SAN_NONE = 0, MK_SAN_SHARE, MK_SAN_FULL, MK_SAN_HITS };
enum { MK_SAN_KEEP = 0, MK_SAN_REMOVE = 1 };                                           /* xmp, annot_authors, attachments, javascript, cleanup */
enum { MK_SAN_INFO_KEEP = 0, MK_SAN_INFO_SHARE = 1, MK_SAN_INFO_ALL = 2 };             /* info: share = Author, Subject, Keywords */
enum { MK_SAN_COMMENTS_KEEP = 0, MK_SAN_COMMENTS_REMOVE = 1, MK_SAN_COMMENTS_FLATTEN = 2 };
enum { MK_SAN_BM_KEEP = 0, MK_SAN_BM_ALL = 1, MK_SAN_BM_HITS = 2 };
enum { MK_SAN_FORMS_KEEP = 0, MK_SAN_FORMS_FLATTEN = 1 };
typedef struct mk_np_target { int location; int page; const char *where; const char *text; const char *normalized; int object; } mk_np_target;
struct mk_sanitize_opts {
    int info, xmp, annot_authors, comments, attachments, javascript, bookmarks, forms, cleanup;
    const mk_np_target *targets; int n_targets;
    const char *const *confirm; int n_confirm;       /* WP-2.2: strings confirmed without a target (sanitise without marks); see the sweep below */
    const struct mk_verify_plan *plan;               /* WP-2.2: its kept-by-choice entries outside the pages are not swept */
    int page_labels, extra_catalog, regen_id;        /* WP-4.6 (C154): full profile strips /PageLabels, non-standard catalogue keys (/Threads, /OutputIntents, /SpiderInfo, /Collection, custom), and regenerates trailer /ID */
};
typedef struct mk_sanitize_opts mk_sanitize_opts;
void        mk_sanitize_opts_init(mk_sanitize_opts *o, int profile);
/* The checked (hits[i].checked) hits that are not on a page, as an array for mk_sanitize_opts.targets; free with free(). *n may be 0 (then *out is NULL). */
mk_status   mk_np_targets_collect(const mk_hit *hits, const mk_pii_info *info, int n, mk_np_target **out, int *n_out);

/* ===== WP-1.19 additions: the organiser window (mk_pages.c; design 5.10, 6.6) =====
 * The organiser edits a plan and shows pages of files that are attached but not yet in the document, so it reads them here (doc thread).
 * mk_pages_source_display_list and mk_pages_source_box are mk_page_display_list and mk_page_box for source src (0 = the session's own
 * document, the same as the 4.5 functions). mk_pages_detach_all drops every attached source (their file images included); the document
 * and its journal are not touched. */
mk_status   mk_pages_source_display_list(mk_session *s, int src, int page, void **display_list_out);
mk_status   mk_pages_source_box(mk_session *s, int src, int page, mk_rect *out);
void        mk_pages_detach_all(mk_session *s);

/* ===== WP-1.11 additions: replacing the original text of a run (mk_textedit.c, design 5.7); the 4.5 block above is unchanged =====
 * A run is a maximal sequence of characters of the text index on one MuPDF line that share size and colour; its font may change (1.0.2). mk_run_at finds the run under a
 * point of the displayed page (page 0-based, points, top left, as the glyph quads); run_id is the index of its first character, valid for the page
 * as it is now (mk_run_replace checks that the text is still the same: EDIT_STALE). Release a run with mk_run_free. `vertical` and `invisible` runs are
 * refused by mk_run_measure and mk_run_replace (EDIT_VERTICAL, EDIT_INVISIBLE), as is a document that does not allow editing (EDIT_NOT_PERMITTED, MK_E_PERMISSION).
 *
 * mk_run_measure: new_width = the width of the whole run after the change (pt), room = free width to the right of the run (up to the next text on
 * its row, or the page edge), font_tier 1 = the document's own font (embedded, has every glyph), 2 = the same family from Windows, 3 = fallback
 * 바탕 / 맑은 고딕 (the shell shows the amber warning), 0 = nothing is drawn; font_used = the family. It changes nothing.
 *
 * mk_run_replace: one journal operation "text.replace". The old glyphs go through the redaction path (no black box; links, annotations and form fields
 * of the page are not touched); the new glyphs are drawn at the same baseline, size and colour into a Form XObject MkT<n> on this page only, in an
 * embedded subset font with a ToUnicode map of the glyphs used (decision 0006: no save-time subset is requested). The unchanged prefix and suffix of
 * the text are never touched, unless the changed middle has another width: then the suffix is re-inserted shifted. A text that needs more room
 * than there is to the next text is squeezed to 90 %; beyond that it is refused (RUN_OVERFLOW) unless MK_RUN_FORCE is given. A new text that is
 * identical to the old one changes nothing ("changed": false). The self-check (5.7.2 step 8) abandons the operation on any difference around the
 * run: MK_E_VERIFY_FAILED, EDIT_SELFCHECK, the page is as before. `result` (may be NULL) receives one JSON object: page, old, new, changed, font
 * {tier, tier_name, used, original, embedded, subset, substituted}, touched {from, to, removed_glyphs, drawn_glyphs, suffix_moved}, width {before, after,
 * room, hscale, overflow}, form, actualtext_keys, tounicode_fonts_trimmed, warnings [FONT_SUBSTITUTED, RUN_OVERFLOW]. font_family (the _ex calls) names a
 * Windows family that must have every character (EDIT_GLYPH_MISSING otherwise). mk_run_replace(s, r, t, flags, j) is mk_run_replace_ex with opts {flags, NULL}.
 *
 * mk_run_find: occurrence (1-based) of needle on one page (0-based) and the run that holds it, with the match as code point offsets of run->text;
 * occurrence 0 only counts (*total). A match that crosses a line, a table cell or runs of different size or colour is EDIT_SPANS_RUNS. */
enum { MK_RUN_FORCE = 1 };
typedef struct { int flags; const char *font_family; } mk_run_opts;
void        mk_run_free(mk_run *r);
mk_status   mk_run_measure_ex(mk_session *s, const mk_run *r, const char *new_text, const mk_run_opts *o,
                              float *new_width, float *room, int *font_tier, char *font_used, int cap);
mk_status   mk_run_replace_ex(mk_session *s, const mk_run *r, const char *new_text, const mk_run_opts *o, mk_json_out *result);
mk_status   mk_run_find(mk_session *s, int page, const char *needle_utf8, int occurrence, mk_run *out, int *cp_begin, int *cp_end, int *total);

/* ===== WP-1.17 addition: the test hook of mk_textedit.c, for the shell's self-test (the CLI has it as --test-fail-selfcheck and --test-hide-font) =====
 * fail_selfcheck = 1: the self-check of design 5.7.2 step 8 fails whatever the page looks like (EDIT_SELFCHECK, nothing changes); hide_family: tier 2 cannot use that
 * Windows family (NULL: none). Both are process-wide and stay until set again; nothing but a test calls it. */
void        mk_textedit_test(int fail_selfcheck, const char *hide_family);

/* ===== Decision 0008 additions: a confirmed name is removed everywhere (mk_pii.c, mk_pii_name.c); the 4.5 block is unchanged =====
 * Design 5.3.3 calls the name layer find-one-remove-all. After layers (a), (b) and (c) have run, every distinct Hangul name string that has at least one
 * CHECKED hit of layer (b) (a name the person was shown and the scan trusted: a label, a honorific or a title) is promoted: layer (a) then runs for it over
 * every page and every non-page location of 5.3.5, with the Hangul forms exact, spaced, suffix and particle (5.3.3, layer (a) table). A name typed in
 * mk_pii_opts.names is already searched everywhere and is not promoted; the generated Latin forms are not searched for a promoted name, because no person
 * confirmed it; a word that merely contains the name is not read as the name; the stop list (also mk_pii_run.stop_words) applies to every form.
 *
 * What a propagated hit is: Medium, checked, mk_hit.subtype MK_NAME_SUB_PROPAGATED ("propagated"), mk_pii_info.layer 'p', rule "name.p.<variant>", and
 * mk_pii_info.from = the id of the source hit (the first checked layer (b) hit of that name in document order). An occurrence that another layer already
 * reported is UPGRADED IN PLACE (a Low unchecked sweep hit of layer (c) becomes the propagated hit; a hit that is already checked is left alone), never
 * duplicated. The JSON items carry "from" for such a hit. A consumer that applies a scan file treats a propagated hit as checked only while its source
 * is (redact --from-scan and sanitize --from-scan do); the review list (WP-1.16) groups the hits under their source.
 * mk_pii_run.no_name_propagate = 1 (CLI --no-name-propagate, setting NamePropagate = 0) gives the scan of WP-1.5 unchanged. mk_pii_run.propagated_names and
 * .ms_propagate report what the second pass did and cost: it re-reads every page, so a scan that confirms no name pays nothing. */
enum { MK_NAME_SUB_PROPAGATED = 4 };

/* ===== WP-1.8 additions: the verifier (mk_verify.c and its parts, mk_cmd_verify.c; design 5.6); the 4.5 block above is unchanged =====
 * The verifier runs on the bytes of the SAVED temp file in a session of its own (fresh MuPDF context, system fonts), never on the in-memory document. mk_verify_plan (an
 * opaque type, 4.5) is what the saved file must satisfy: the marked areas (the snapped quads that went to MuPDF), the confirmed strings that must be gone from the whole file
 * (normalised: digits for numbers, NFC for names; names promoted by decision 0008 and the strings of sanitise targets are in the list), the hits that the person unchecked
 * ("kept by choice"), the images that other pages still draw, the sanitise items that were applied and whether the clean-up of 5.4.4 must hold.
 *
 * mk_redact_opts.plan_out (WP-1.8): when set, mk_redact_apply_ex stores the plan of that run there (a new plan, or, when *plan_out is not NULL on entry, that plan extended); the caller owns it
 * and frees it with mk_verify_plan_free. mk_redact_apply (4.5) fills its plan_out the same way. mk_save_opts.verify (4.5) makes mk_save run the verifier on the temp file at step 4,
 * after the re-parse validation and before anything is replaced: a failing plan is MK_E_VERIFY_FAILED, code VERIFY_FAILED, nothing is replaced and the temp file is deleted (5.6;
 * there is no override), and the failing report is written to mk_save's `report` as {"target", "saved": false, "verify": {...}}. On success the save report has "verify" and ms.verify.
 *
 * mk_verify_file (4.5): reads the file and runs the same checks; MK_OK when every check passed, MK_E_VERIFY_FAILED otherwise, `report` receives the "verify" object either way:
 *   result "pass"|"fail", passed, remaining (failures), warnings, kept_by_choice, possible (V11), summary and summary_ko (5.6 wording), counts, checks[{id V1..V11, name, status pass|warn|fail|cannot_verify|not_run,
 *   failures, warnings, note, ms}], findings[{check, severity fail|warning|info, page (1-based, absent for the file), where, object, target (index in the plan's strings), kept_by_choice, message,
 *   message_ko}], tool. A finding names its place and the start of the string ("901..."), never the whole value, so a report can be filed. Checks: V1 no character of the text index
 *   (both ActualText passes, every layer on) has its centre inside a mark; V2 every confirmed string is absent from every page's text (spaces, line breaks, width and dashes tolerated), an occurrence
 *   inside a kept entry is only counted; V3 every string object and XML stream of the file (annotations, authors, form values, bookmarks, Info, XMP, attachment names, link URIs, page labels, stamp text) and
 *   the sanitise items applied; V4 99 % of each mark's interior is black at 100 dpi; V5 a recording device finds no text, no image with pixels and no stencil under a mark (vector items warn); V6 pages that
 *   still draw the original of a blanked image (warning); V7 one revision and, for a redaction, no thumbnails, structure tree or private data; V8 the bytes of the file and of every inflated stream, in the
 *   ASCII, UTF-8, UTF-16BE and hex forms; V9 the file opens, was not repaired, has the page count and its marked pages run; V10 (OCR) is not built and says not_run; V11 the second search (below). A check that cannot run is cannot_verify
 *   and fails the result; one with nothing to check is not_run. */
typedef struct mk_verify_plan mk_verify_plan;
mk_verify_plan *mk_verify_plan_new(void);
void            mk_verify_plan_free(mk_verify_plan *p);

#ifdef __cplusplus
}
#endif


/* ===== WP-1.20 additions (mk_annot.c, at its end: the one core file this package may edit) =====
 * mk_get_metadata reads one Info field (Title, Author, Subject, Keywords, Creator, Producer, or "info:Title" ...) as UTF-8 into out; an absent field is taken from the XMP packet
 * (1.0.3), and is "" when that has none either. mk_set_metadata changes both.
 * It is the reading half of mk_set_metadata, for the document properties dialog. */
mk_status   mk_get_metadata(mk_session *s, const char *key, char *out, size_t cap);

/* ===== WP-1.16 addition (mk_verify_pub.c): kept by choice =====
 * mk_verify_plan_add_kept records a hit that the person unchecked, so that the verifier counts it ("의도적으로 남긴 항목 n개", 5.6) and does not fail on it: a page hit by its page (0-based)
 * and quads (what the scan reported), a hit outside the pages by page -1, no quads and the place (mk_pii_info.where, "info:Author", "outline:title" ...). text is the hit's normalised string.
 * Call it on the plan that mk_redact_apply_ex returned (mk_redact_opts.plan_out), before mk_save. */
mk_status   mk_verify_plan_add_kept(mk_verify_plan *p, int page0, const mk_quad *q, int n, const char *where, const char *text_utf8);
/* 1.1: the opposite, for a redaction on top of one that is not saved yet: what it marks (a place on a page, or the place and text of a hit outside the pages) is no longer left on purpose. Before mk_redact_apply_ex. */
void        mk_verify_plan_unkeep(mk_verify_plan *p, int page0, const mk_quad *q, int n, const char *where, const char *text_utf8);
/* mk_verify_report_file writes that record (the report file of 5.6, setting WriteRedactionReport) to report_path from the report that mk_save returned with a verify plan; in_path and out_path name the files whose
 * SHA-256 it prints (either may be NULL), sanitize_json is the sanitise report of the redaction or NULL. Call it after mk_save succeeded. */
mk_status   mk_verify_report_file(const char *report_path, const char *save_report_json, const char *in_path, const char *out_path, const char *sanitize_json);

/* ===== WP-2.7 addition (mk_verify_pub.c): a verify plan written by hand (the window's 파일 검증…) =====
 * mk_verify_plan_add_expect adds a string that must be absent from the whole file (the verifier searches it as it searches a redaction's strings: spaces, line breaks, dashes tolerated);
 * mk_verify_plan_set_cleanup asks for V7 (no thumbnails, structure tree, private data or earlier revision). Then mk_verify_file(path, password, plan, report, NULL). */
mk_status   mk_verify_plan_add_expect(mk_verify_plan *p, const char *text_utf8);
void        mk_verify_plan_set_cleanup(mk_verify_plan *p, int on);

/* ===== 1.1 additions: what the window needs so that a mark is never applied to a page that has changed under it =====
 * mk_change_count: a number that goes up with every change of the document, undo, redo and save that replaced it. mk_content_count: the same for the changes of what the pages say (text, stamps, pages,
 *   flattening, redaction), not for annotations and properties, and not for a save. What was read from the pages, and a place on them, is good as long as the number is the same (mk_session.c).
 * mk_verify_plan_copy: a plan of its own with the same contents, NULL without memory (mk_verify_pub.c). mk_verify_plan_words: the same without the marked places.
 * mk_verify_plan_remaining: what the verifier would still find on these pages (0-based) of the open document, by its own search and its own rule for what was left on purpose (mk_verify.c). fn is called for each
 *   place, with its quads; it answers 0 to go on. A page that was read by text recognition is searched in that text as well.
 * mk_verify_plan_note_kept, mk_verify_plan_now: the plan between the redaction and the save: the first remembers what the places hold that were left on purpose, the second gives a plan (the caller's own; NULL
 *   without memory: do not save then) for the pages as they are now and for the order that mk_pages_apply is about to give them (NULL: as they are). mk_quads_turn: places of a page of w x h points after the page
 *   was turned by so many degrees.
 * mk_pages_extract_plan: mk_pages_extract for a plan of mk_pages_apply, with pages of attached files, blank and turned ones; report as in mk_save, may be NULL. The document stays as it is.
 * mk_under: the text that a mark takes, so that the mark can be followed when the page changes (mk_under.c). mk_under_read: what the quads take on this page now (a page's index made with MK_TEXT_NO_ALT, as the
 *   engine reads it); NULL without memory; a mark that lies on no text has no rows. mk_under_follow: where that text is on the page as it is now. MK_UNDER_SAME: still under the mark; MK_UNDER_MOVED: in another
 *   place, *out (malloc'd, *nout) are its quads there; MK_UNDER_LOST: it is not there any more, or it cannot be told which one it is; -1: no memory. After SAME and MOVED, u says where the text is now.
 *   mk_under_box: the box around it, 0 when there is no text. */
int             mk_change_count(mk_session *s);
int             mk_content_count(mk_session *s);
mk_verify_plan *mk_verify_plan_copy(const mk_verify_plan *p);
mk_verify_plan *mk_verify_plan_words(const mk_verify_plan *p);
void            mk_verify_plan_note_kept(mk_session *s, mk_verify_plan *p);
mk_verify_plan *mk_verify_plan_now(mk_session *s, const mk_verify_plan *p, const mk_plan_entry *pages, int n);
void            mk_quads_turn(mk_quad *q, int n, int turn, float w, float h);
mk_status       mk_pages_extract_plan(mk_session *s, const mk_plan_entry *plan, int n, const char *target_utf8, const mk_save_opts *o, mk_json_out *report);
typedef int (*mk_remaining_fn)(void *user, int page0, const mk_quad *quads, int n);
mk_status       mk_verify_plan_remaining(mk_session *s, const mk_verify_plan *p, const int *pages0, int n, mk_remaining_fn fn, void *user);
typedef struct mk_under mk_under;
enum { MK_UNDER_SAME = 0, MK_UNDER_MOVED = 1, MK_UNDER_LOST = 2 };
mk_under       *mk_under_read(const mk_textpage *t, const mk_quad *q, int n);
mk_under       *mk_under_copy(const mk_under *u);
void            mk_under_free(mk_under *u);
int             mk_under_follow(const mk_textpage *t, mk_under *u, const mk_quad *q, int n, mk_quad **out, int *nout);
int             mk_under_box(const mk_under *u, mk_rect *box);

/* ===== WP-2.2 addition (mk_sweep.c): the sweep =====
 * After the marks, the clean-up and the sanitise step (inside the same "redact" journal operation; also at the end of mk_sanitize), one sweep reads every object of the file that is not a
 * content stream: the trailer and each indirect object, dictionaries and arrays at any depth, objects that nothing points to. A string that holds a confirmed string (the strings of the marks
 * and of the sanitise targets, mk_redact_opts.confirm, mk_sanitize_opts.confirm) is rewritten with each occurrence replaced by "***", found as the verifier finds it (spaces, hyphens, dots,
 * width, NFD; PDFDocEncoding, UTF-16BE with or without a byte order mark; literal or hex), so an XML string (/RC) stays well formed. Streams (XMP, files, scripts, XFA) keep their own handling.
 * An occurrence that lies in a kept-by-choice entry outside the pages (the plan's kept list) stays. A named destination whose name holds a confirmed string is dropped after every link, bookmark
 * and action that used it by name was given the explicit destination; the name tree's /Limits are rebuilt. A font name (/BaseFont, /FontName) is replaced when the font program is embedded;
 * otherwise it stays and V3 refuses the save. The result document of mk_redact_apply_ex has "sweep": {strings, destinations, fonts}; so has the sanitise report of mk_sanitize. */

/* ===== WP-2.1 addition (mk_select.c): the clipboard form of a selection (C#10) =====
 * MK_SEL_COPY, OR-ed into the mode of mk_text_select, makes the returned text the text for the clipboard: as the stream has it, and a space where a Korean file spaces its words by
 * position only (no space glyph, gap above 0.2 em). Without the flag the text is the stream's, which is what find, the scan and a redaction by selected text match on. */
enum { MK_SEL_COPY = 0x100 };

/* ===== WP-2.5 additions (mk_ocr.c, design 5.4.5), rebuilt for 1.1: the text in scanned pages =====
 * Two readers. The built-in one (Tesseract with Korean, Latin and digits; it lies in the program and needs nothing installed, no network and no particular Windows) reads every page. Where the
 * PC has Windows' own recogniser for the language (Windows.Media.Ocr, loaded at run time), that one reads the page too. Their readings are kept apart and each is searched, so what one of them
 * misreads the other may still find. Neither proves that a page holds nothing: the SCANNED_PAGE warning of a page stays whatever was read on it.
 *
 * What is read is kept in the session as an in-memory text index; nothing is written into the PDF. What was read of a page is dropped when the page changes (its content, or a
 * mark on it that was there is taken away; a note or a highlight that is added changes nothing) and with the session. mk_pii_scan_ex, find and the verifier read it through mk_ocr.h: hits carry MK_HIT_INVISIBLE_TEXT and MK_HIT_FROM_IMAGE, and their quads follow the ink of the picture.
 *
 * mk_ocr_probe     which readers there are.
 * mk_ocr_page      one page (0-based), now. A page that is cached returns at once (stats->cached = 1) unless o->force. Options that are 0 or NULL take their default: lang "ko" (for Windows'
 *                  recogniser only; a prefix is enough), dpi 200 (less for a page so large that its picture would pass 24 million pixels), engines both, threads by the PC (all but one, 6 at most).
 *                  Failure is MK_E_UNSUPPORTED (OCR_UNAVAILABLE, OCR_NO_LANGUAGE: only when o->engines asks for Windows' reader alone) or MK_E_INTERNAL (OCR_FAILED) and leaves no entry.
 * mk_ocr_batch     many pages at a time. Pages are rendered and results are kept on the doc thread, in mk_ocr_batch_step; between the steps the thread is free for other work. The reading itself
 *                  runs on threads of the batch, below normal priority. `wake` (may be NULL) is called on one of them whenever a page is finished or given up: it must only pass the word on.
 *                  pages NULL: the whole document. Every page of the list is looked at, and those that are scans or have a picture on them and are not cached are read; o->force: every page is read again.
 *                    step     keeps what has been read and renders at most one page. MK_OCR_MORE: call again when convenient, there is room for another page; MK_OCR_WAIT: nothing to do until
 *                             the next wake; MK_OCR_DONE: all pages are through, or the batch was stopped (info->stopped) or a page that was
 *                             read has changed since, or pages came or went (info->changed).
 *                    wait     for a caller without a message loop: returns when a page is finished or after ms.
 *                    stop     from any thread; the pages in hand are given up within a word or so.
 *                    free     stops it and waits for its threads. It may be called from any thread, not while a step runs. */
#ifndef MK_CORE_WP25_H
#define MK_CORE_WP25_H
enum { MK_OCR_BUILTIN = 1, MK_OCR_WINDOWS = 2 };
typedef struct { int ok; char languages[96]; int max_image_dimension; char why[200]; int windows; char builtin[40]; } mk_ocr_caps;      /* ok: some reader is there; languages, max_image_dimension, why: Windows' (why it is not) */
typedef struct { const char *lang; int dpi; int force; int engines; int threads; } mk_ocr_opts;
typedef struct {
    int words, lines, chars, width_px, height_px, dpi, cached; double ms_render, ms_ocr, ms_total; char lang[24];
    double angle; int has_angle;                                     /* the tilt that was taken out, degrees */
    int engines;                                                     /* who read it: MK_OCR_BUILTIN | MK_OCR_WINDOWS */
    int turn;                                                        /* quarter turns clockwise that made the page upright */
    int unsure;                                                      /* lines that the built-in reader is not confident of: what they say may be missing from every search */
    int partial;                                                     /* the page was not read to its end (time limit, too many lines) */
} mk_ocr_stats;
typedef struct mk_ocr_batch mk_ocr_batch;
typedef struct {
    int total, seen;                                                 /* pages of the list; pages that are through: read, given up or not in need of it */
    int to_read, read, failed;                                       /* pages in need of reading found so far; read; could not be */
    int words, unsure, partial;                                      /* sums over the pages read; partial: how many pages */
    int stopped, changed;
    char code[32], why[220]; int why_page;                           /* of the first page that could not be read (0-based), or of the batch */
} mk_ocr_batch_info;
enum { MK_OCR_MORE = 1, MK_OCR_WAIT, MK_OCR_DONE };
enum { MK_HIT_FROM_IMAGE = 16 };                                     /* mk_hit.flags: found in the OCR index of a picture (the position is the engine's) */
int         mk_ocr_probe(mk_ocr_caps *c);
mk_status   mk_ocr_page(mk_session *s, int page, const mk_ocr_opts *o, mk_ocr_stats *stats);
mk_ocr_batch *mk_ocr_batch_new(mk_session *s, const int *pages, int n, const mk_ocr_opts *o, void (*wake)(void *user), void *user);      /* NULL when out of memory */
int         mk_ocr_batch_step(mk_session *s, mk_ocr_batch *b, mk_ocr_batch_info *info);
void        mk_ocr_batch_wait(mk_ocr_batch *b, int ms);
void        mk_ocr_batch_stop(mk_ocr_batch *b);
void        mk_ocr_batch_free(mk_ocr_batch *b);
int         mk_ocr_page_stats(mk_session *s, int page, mk_ocr_stats *stats);      /* of a page that has an index for the current state of the document: 1, else 0 */
int         mk_ocr_have(mk_session *s, int page);                   /* 1 when page (0-based) has an index for the current state of the document */
/* WP-2.7 (C31): the Latin spelling that the review panel pre-fills beside a typed Hangul name ("홍길동" gives "Hong Gildong"; mk_name_suggest.c). It needs no document. Returns the length written, 0 when
 * the text is not a Hangul name of two to four syllables; the person may change the spelling. */
int         mk_name_latin_suggest(const char *hangul_utf8, char *out, size_t cap);
int         mk_ocr_pages(mk_session *s, int *pages, int max);       /* how many pages have one; the first max of them (0-based) are written to pages when it is not NULL */
void        mk_ocr_forget(mk_session *s);
/* V10 of the verifier on or off for a plan (mk_verify_pub.c); mk_redact_apply_ex sets it itself when the document's OCR index was used. */
void        mk_verify_plan_set_ocr(mk_verify_plan *p, int on);
/* 1.0.1, V11: a second, looser search of the saved file. V2, V3 and V8 prove that what was chosen is gone; they cannot say whether the search missed something. V11 reads the pages and every
 * string of the file with its own simple rules (mk_verify_loose.c, no code shared with the matchers) for anything that looks like a number of these types (bits 1 << MK_PII_RRN and
 * 1 << MK_PII_PHONE: what the person had searched for; other bits are ignored) and warns; it never fails a save. Kept entries are left out. The types add up; a plan without any has no V11. */
void        mk_verify_plan_add_second(mk_verify_plan *p, unsigned types);
#endif /* MK_CORE_WP25_H */
/* ===== WP-2.8 addition (mk_recover.c): the recovery snapshot =====
 * Every call takes the recovery folder (the shell passes <profile>\recovery; the core never looks for the profile) and runs on the doc thread. A file is written to a temp file and renamed,
 * so a kill leaves the old complete file or none. 1.0.1: a session writes to a file of its own (info.file: `<key>.mkrec`, or `<key>-1.mkrec` to `-9` while that name is taken) and leaves the
 * others alone: a copy whose question was put off stays until it is answered.
 *   mk_recovery_write   the tail of MuPDF's incremental snapshot (the original file is not repeated; no undo journal, decision 0012), in one file. Writes nothing and returns MK_OK with info.skipped set when:
 *                       there is no unsaved change (the session's own file is deleted: MK_REC_SKIP_CLEAN), nothing changed since the last write (UNCHANGED), the document is encrypted,
 *                       damaged, not a file or read in place above 256 MB (UNSUPPORTED), or a redaction or sanitise is applied (PRIVATE: the snapshot would hold what was removed; the session's own file is deleted). MK_REC_WRITTEN on a write.
 *                       A failure is MK_E_IO or MK_E_INTERNAL with the code RECOVERY_WRITE_FAILED.
 *   mk_recovery_probe   what is there for this file, without opening it (of several files the newest that can be opened; info.file is its name): info.state is MK_REC_NONE, READY, ORIG_CHANGED (the file on disk is not the one the snapshot was made from: size or SHA-256),
 *                       ORIG_MISSING, ORIG_UNREADABLE, CORRUPT (short, wrong hash), IN_USE (the process that wrote it still runs) or SEPARATE (1.0.1: the original was saved over since, and
 *                       the copy holds the old one: it opens, and a save to the original's name is refused with CHANGED_ON_DISK). info.time_ft is when it was written (FILETIME, UTC).
 *   mk_recovery_open    a session on the recovered document, without the undo history of the earlier changes (decision 0012), unsaved (mk_is_dirty is 1) and with the path of the original: it does not save over it until mk_save is
 *                       called. Codes: RECOVERY_NOT_FOUND, RECOVERY_CORRUPT, RECOVERY_IN_USE, RECOVERY_ORIGINAL_CHANGED, RECOVERY_ORIGINAL_MISSING, RECOVERY_ORIGINAL_UNREADABLE,
 *                       RECOVERY_RELOAD_FAILED (original plus tail does not open, needs repair, or the page count differs from what was saved). The file is not deleted.
 *   MK_REC_UNREADABLE (WP-4.8, C153): the file is there and cannot be read right now (held, out of memory, too large): it is kept; only MK_REC_CORRUPT (a bad footer, digest or metadata) is a damaged file.
 *   mk_recovery_before_save   before a mk_save to target_utf8: the unanswered copies of that file take the original in, which the save replaces (they are SEPARATE from then on). 1 when the save writes a
 *                       redaction or a clean-up over its own original: call mk_recovery_forget once it has succeeded, the copies hold what was removed.
 *   mk_recovery_forget  deletes every file of this document that no other running program writes (the number); mk_recovery_forget_file one of them, by info.file (1 when there was one); mk_recovery_sweep deletes files older than max_age_days (all != 0: every file) and old temp files;
 *                       mk_recovery_dir_size gives the bytes and the number of recovery files. */
enum { MK_REC_NONE = 0, MK_REC_READY, MK_REC_ORIG_CHANGED, MK_REC_ORIG_MISSING, MK_REC_ORIG_UNREADABLE, MK_REC_CORRUPT, MK_REC_IN_USE, MK_REC_RELOAD_FAILED, MK_REC_UNREADABLE, MK_REC_SEPARATE };
enum { MK_REC_WRITTEN = 0, MK_REC_SKIP_CLEAN = 1, MK_REC_SKIP_UNCHANGED, MK_REC_SKIP_UNSUPPORTED, MK_REC_SKIP_PRIVATE };
typedef struct {
    int                state;            /* MK_REC_* (probe, open); MK_REC_READY after a write */
    int                skipped;          /* write: MK_REC_WRITTEN or MK_REC_SKIP_* */
    char               path[1040];       /* the document the file belongs to, UTF-8 */
    char               iso[24];          /* when it was written, "2026-12-20T02:08:01Z" */
    char               reason[200];      /* write: why it was skipped; open: what differed */
    unsigned long long time_ft;          /* the same as a FILETIME value, UTC */
    unsigned long long orig_size, cur_size, tail_bytes, journal_bytes;     /* the original's size when the snapshot was made and now (probe, open); sizes of the two parts */
    int                pages, steps, pos, owner_alive;
    double             ms;               /* write and open: the time they took */
    char               file[64];         /* 1.0.1: the name of the recovery file in the folder (write, probe, open) */
} mk_recovery_info;
mk_status   mk_recovery_write(mk_session *s, const char *dir_utf8, mk_recovery_info *info);
mk_status   mk_recovery_probe(const char *dir_utf8, const char *path_utf8, mk_recovery_info *info);
mk_status   mk_recovery_open(const char *dir_utf8, const char *path_utf8, mk_session **out, mk_recovery_info *info);
int         mk_recovery_forget(const char *dir_utf8, const char *path_utf8);
int         mk_recovery_forget_file(const char *dir_utf8, const char *file);
int         mk_recovery_before_save(mk_session *s, const char *dir_utf8, const char *target_utf8);
mk_status   mk_recovery_sweep(const char *dir_utf8, int max_age_days, int all, int *removed, int *kept);
long long   mk_recovery_dir_size(const char *dir_utf8, int *files);
void        mk_recovery_test_fail_reopen(void);                                    /* WP-4.G (RR-4) test switch: the next reopen of a recovery file fails as a shortage of memory does, once */
void        mk_recovery_test(int ignore_owner, int crash_stage, int crash_skip);   /* test switches: see mk_recover.c (the shell's --test-recovery-*) */

#endif /* MEOK_CORE_H */
