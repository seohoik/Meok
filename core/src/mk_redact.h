/* mk_redact.h: internal declarations of the redaction engine (design 5.4, WP-1.6). Not part of the public API (meok/core.h). */
#ifndef MK_REDACT_H
#define MK_REDACT_H

#include "mk_priv.h"
#include "mk_strix.h"

/* ------------------------------------------------------------------ the content walker (mk_redact_scan.c)
 * One MuPDF content processor that follows q, Q, cm and Do (Form XObjects, with their /Matrix) and records what the redaction needs to
 * know about a page: where every image XObject is drawn (page space), and which character codes every font with a ToUnicode stream shows
 * (annotation and widget appearance streams included). It writes nothing. The page space is the one of the marks: points, origin at the
 * top left of the visible page, after /Rotate and the crop box. */
typedef struct {
    int             tu;           /* object number of the ToUnicode stream (the key) */
    pdf_obj        *tuobj;        /* the stream, kept */
    pdf_font_desc  *fd;           /* the first font that uses it, kept: its encoding decodes the strings */
    unsigned char  *bits;         /* 65536 bits: character codes shown */
    int             ncodes, big;  /* codes seen; big: a code above 65535 or no encoding, so the map is left alone */
} rd_fuse;

typedef struct {
    int         xref;             /* object number of the image XObject (0: a direct object, never shared) */
    fz_matrix   ctm;              /* unit square to page space */
    fz_quad     q;                /* the unit square under ctm */
    pdf_obj    *xo;               /* the /XObject dictionary of the resources that hold the name (borrowed: valid while the page is loaded) */
    char        name[48];
} rd_iplace;

typedef struct { fz_matrix ctm; int font; } rd_gs;
#define RD_GS_MAX 96

typedef struct rd_scan {
    pdf_processor super;          /* must be first */
    rd_gs         gs[RD_GS_MAX + 1];
    int           sp, floor, overflow, depth;
    int           want_fonts, want_images;
    pdf_document *doc;
    rd_fuse      *fu;  int nfu, capfu;
    rd_iplace    *ip;  int nip, capip;
    int          *inv; int ninv, capinv;        /* Form XObjects that a `Do` invoked: one that sits in /Resources and was not is text nobody walked (WP-2.2) */
    int          *prot; int nprot, capprot;    /* ToUnicode streams of fonts that places the walk does not enter also reach (rd_scan_protect) */
} rd_scan;

rd_scan *rd_scan_new(fz_context *ctx, pdf_document *doc, int want_fonts, int want_images);
void     rd_scan_free(fz_context *ctx, rd_scan *sc);
/* Records the fonts that the walk cannot see all uses of: reachable from tiling patterns, ExtGState soft masks, Type 3 font resources or
 * AcroForm /DR. rd_trim_tounicode leaves their ToUnicode maps alone (decision 0006 is about the same blind spots in the font subset). */
void     rd_scan_protect(fz_context *ctx, rd_scan *sc);
/* Walks the contents of a loaded page (and, for fonts, its annotations and widgets). May throw. */
void     rd_scan_page(fz_context *ctx, rd_scan *sc, pdf_page *page);
/* Rewrites the ToUnicode streams of the fonts in `before` (fonts of the redacted pages) so that they hold only the codes `after` (the whole
 * document, after redaction) still shows. Returns the number of fonts rewritten; *removed counts the entries that went. May throw. */
int      rd_trim_tounicode(fz_context *ctx, pdf_document *doc, const rd_scan *before, const rd_scan *after, int *removed);

/* ------------------------------------------------------------------ ActualText, Alt and E in inline marked content (mk_redact_actual.c) */
typedef struct { char path[128]; int n; int *bytes; } rd_form_spans;
typedef struct { char *text; int bytes; } rd_label;                        /* a property list with one of the keys, and how much text its span showed (1.0.2) */
typedef struct { int n; int *bytes; rd_form_spans *forms; int nforms, capforms;
                 rd_label *label; int nlabel, caplabel, incomplete; } rd_spans; /* per marked-content span on page and nested Form XObjects (WP-4.7, R12); incomplete: something was not read */
/* The spans of a page's contents as MuPDF normalises them now (call before the filter); free with rd_spans_free. May throw. */
void rd_spans_before(fz_context *ctx, pdf_document *doc, pdf_page *page, rd_spans *out);
void rd_spans_free(fz_context *ctx, rd_spans *sp);
/* After the filter: removes /ActualText, /Alt and /E from the inline property lists of spans whose text was removed (see the file header).
 * pre may be NULL (then only empty spans are stripped). Returns the number of keys removed. May throw. */
int  rd_strip_actualtext(fz_context *ctx, pdf_document *doc, pdf_page *page, const rd_spans *pre);

/* ------------------------------------------------------------------ form values and removed annotations (mk_redact_form.c, 1.0.1; the rules are in the file header)
 * rd_forms_before: what the pages show now; free with rd_forms_free. rd_forms_lost, after the marks were applied: a field that lost a widget loses its value too, unless a widget that
 * can be seen still shows it (then `shared` is called with that page), and every annotation that left the pages is emptied. Returns the number of values that went.
 * rd_forms_unshown: the fields with a value that no page shows, and the XFA copy; apply = 0 only counts (the verifier). May throw; inside a journal operation when changing. */
typedef struct rd_forms rd_forms;
typedef void (rd_page_fn)(fz_context *ctx, void *arg, int page);
rd_forms *rd_forms_before(fz_context *ctx, pdf_document *doc);
int       rd_forms_lost(fz_context *ctx, mk_session *s, const rd_forms *before, rd_page_fn *shared, void *arg);
void      rd_forms_unshown(fz_context *ctx, pdf_document *doc, int apply, int *fields, int *xfa);
void      rd_forms_free(fz_context *ctx, rd_forms *f);

/* ------------------------------------------------------------------ text only (mk_redact.c, WP-1.11, design 5.7.2 step 5)
 * Removes the glyphs under `nq` quads (page space, as marks) from ONE page, inside the caller's journal operation, and nothing else: no black box, no
 * image or line art, and every annotation, widget and link of the page is set aside for the call and put back (a text edit must not delete the link
 * over the text, which MuPDF's own redaction would). ActualText of the spans that lost glyphs is stripped and the ToUnicode maps of the page's fonts are
 * trimmed, exactly as mk_redact_apply does. May throw. */
typedef struct { int actual_keys, tounicode_fonts, tounicode_entries; } mk_text_removal;
/* WP-2.9b (decision 0015): `hook` may be NULL. When it is given it is called by the filter (patched MuPDF, pdf_redact_page_with_hook) where the first removed
 * run was, in the content stream that held it, as described for at_removed_text in include/mupdf/pdf/interpret.h; mk_textedit.c leaves a marker there and splices the new text in (decision 0015). */
typedef void (mk_removed_text_fn)(fz_context *ctx, void *opaque, pdf_document *doc, pdf_processor *chain, fz_matrix ctm, pdf_obj *resources);
void mk_redact_text_only(fz_context *ctx, mk_session *s, int pageno, const mk_quad *q, int nq, mk_text_removal *out, mk_removed_text_fn *hook, void *hook_opaque);

/* ------------------------------------------------------------------ the clean-up of 5.4.4 and the sanitise step (mk_redact.c, mk_sanitize.c; WP-1.7)
 * mk_redact_cleanup is the one implementation of the mandatory clean-up: thumbnails, structure tree and mark info, private application data, form values that no page shows. The redaction
 * runs it on every save; a sanitise run reuses it (nothing is duplicated). apply = 0 only counts. May throw; call inside a journal operation when applying. */
typedef struct { int thumbs, struct_tree, mark_info, piece_cat, piece_pages, page_meta, last_mod, struct_parents, xobj_meta, form_values, xfa; } mk_cleanup;     /* xobj_meta: /Metadata and /PieceInfo of image and form XObjects (WP-2.2); form_values, xfa: 1.0.1 */
void mk_redact_cleanup(fz_context *ctx, pdf_document *doc, mk_cleanup *c, int apply);

/* One sanitise run (mk_sanitize.c). mk_san_new copies nothing: opts and its targets must outlive the run. mk_san_run does the work inside the caller's
 * journal operation and may throw; `prior` (may be NULL) is a clean-up that the caller already ran, whose counts join the report. removed_by_marks is the number
 * of annotations, widgets and links that the redaction deleted under its marks before this call: a target in such a place that is no longer found counts as done. */
typedef struct mk_san mk_san;
mk_san *mk_san_new(const struct mk_sanitize_opts *o);
void    mk_san_run(fz_context *ctx, mk_session *s, mk_san *z, const mk_cleanup *prior, int removed_by_marks);
void    mk_san_report(mk_json_out *j, const mk_san *z);
void    mk_san_free(mk_san *z);

/* The sweep (mk_sweep.c, WP-2.2; core.h): strings = the confirmed strings, plan = its kept entries outside the pages are left (may be NULL). May throw; inside a journal operation. */
typedef struct { int strings, destinations, links, fonts; } mk_sweep_stats;
typedef struct { const char *const *strings; int n; const struct mk_verify_plan *plan; } mk_sweep_in;
void mk_sweep_run(fz_context *ctx, pdf_document *doc, const mk_sweep_in *in, mk_sweep_stats *out);
void mk_sweep_stats_json(mk_json_out *j, const mk_sweep_stats *st);                      /* writes the key "sweep" and its object */
typedef struct { char **s; int n, cap; mk_strix xi; } mk_sweep_list;                                  /* a list of distinct strings it owns (shorter than 3 bytes are not kept) */
int  mk_sweep_list_add_opts(mk_sweep_list *l, const struct mk_sanitize_opts *o);          /* the targets' strings and o->confirm */
int  mk_sweep_list_add(mk_sweep_list *l, const char *s);                                 /* 0, or -1 when out of memory */
void mk_sweep_list_free(mk_sweep_list *l);

/* A growing list of targets whose strings it owns (the CLI builds one from a scan file or a live scan). location is an MK_LOC_*; page is 0-based or -1. */
typedef struct { mk_np_target *t; int n, cap; } mk_np_list;
int  mk_np_list_add(mk_np_list *l, int location, int page, int object, const char *where, const char *text, const char *normalized);   /* 0, or -1 when out of memory */
void mk_np_list_free(mk_np_list *l);
int  mk_np_location(const char *name);                                  /* "annotation", "form", "outline", "metadata", "attachment_name" to MK_LOC_*; -1 otherwise */
int  mk_np_add_item(mk_np_list *l, const mk_jv *item);                  /* mk_cmd_sanitize.c: one non-page item of a pii-scan document; 0 added, 1 unusable, -1 out of memory */
/* Is item `it` of a pii-scan document selected? `only` 0: the item is checked; else its confidence is in the mask (allow-listed and already masked items never, by `only`; also in the checked
 * mode when flagged_never). A propagated name (decision 0008, "from" = the id of the hit that confirmed it) counts only while that hit is selected too: unchecking the source takes its group with it. */
int  mk_scan_item_on(const mk_jv *items, const mk_jv *it, unsigned only, int flagged_never);
int  mk_cli_open_failed(mk_cli *cli);                                   /* mk_cmd_redact.c: the error documents of the commands that open and save a session */
int  mk_cli_session_failed(mk_cli *cli, mk_session *s, mk_status st);

#endif /* MK_REDACT_H */
