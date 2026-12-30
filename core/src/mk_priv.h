/* mk_priv.h: the session structure and the helpers that every MuPDF-facing core file shares (WP-1.1).
 * Files that must not see MuPDF (mk_json.c, mk_pii*.c, the CLI dispatch) include mk_internal.h only. */
#ifndef MK_PRIV_H
#define MK_PRIV_H

#include "mupdf/fitz.h"
#include "mupdf/pdf.h"

#include "mk_internal.h"
#include "mk_fonts.h"

#define MK_STORE_LIMIT   (64u * 1024u * 1024u)       /* design 4.2 and appendix B15: never FZ_STORE_DEFAULT (256 MB) */
#define MK_MAX_FILE      (256u * 1024u * 1024u)      /* design 4.3: whole file in memory up to this size */
#define MK_MAX_STREAM    (2048ull * 1024ull * 1024ull)   /* WP-2.4: above MK_MAX_FILE a file is read in place (stream mode) up to this size; above it FILE_TOO_LARGE */

/* MuPDF prints warnings and errors to stderr by default. The core keeps the first few of them here instead (info shows
 * them) so that standard error carries only what the CLI itself reports. */
typedef struct mk_diag {
    int total; int n; char msg[8][200];
    mk_fontnotes fonts;              /* WP-1.2: what the system-font hooks could not supply (fz_user_context points at this struct) */
} mk_diag;

/* WP-1.9: a document attached to a session as a source of pages (mk_pages_attach); mk_pages.c owns the structure. */
typedef struct mk_source mk_source;
#define MK_MAX_SOURCES 32
/* 1.0.1 (mk_faults.c): where a page that this session made came from, and a page of a saved copy that has content errors. */
typedef struct { int num, src, page; } mk_origin;
typedef struct { int page, errors; } mk_page_fault;
#define MK_PAGE_UNREADABLE (1 << 28)      /* the errors of a page that does not run at all */

struct mk_session {
    fz_context   *ctx;               /* the master context: doc thread only (design 4.2) */
    fz_document  *doc;
    pdf_document *pdf;               /* borrowed from doc */
    unsigned char *bytes;            /* the file image; fz_open_memory reads it, so it outlives doc. NULL in stream mode (streamed): the document reads s->path in place */
    size_t        nbytes;            /* the size of the file, in memory or not */
    int           streamed;          /* WP-2.4, design 4.3: the file is above MK_MAX_FILE and is read from disk, not held in memory */
    char         *path;              /* absolute UTF-8 path of the file on disk, NULL for a memory session */
    char          password[128];     /* the password the document was authenticated with, "" if none */
    int           encrypted;
    int           pw_needed;         /* the document could not be read without a password */
    int           auth;              /* pdf_authenticate_password result: 1 not encrypted, 2 user, 4 owner (6 both) */
    int           repaired;          /* pdf_was_repaired seen at open or later */
    char         *damaged_src;       /* path of a source file that needed repair: mk_save never writes to it (6.9), for the life of the session */
    int           generation;        /* incremented by every mutation, undo, redo and reload (design 4.2) */
    int           contents;          /* 1.1: the same for the changes of what the pages say: not for annotations and properties (mk_content_count) */
    struct { fz_font *font; char name[96]; int bold, italic; } sys_font[4];     /* 1.1: the last fonts taken from Windows for text that goes into the document (mk_system_font) */
    int           sys_font_next;
    int           reloads;           /* 1.0.1: incremented when the saved file takes the place of the document: the save renumbers the objects */
    unsigned char *changed;          /* per page: 1 = changed since the last save (step 4 renders these) */
    int           changed_cap;
    int           changed_all;       /* page structure changed: every page counts as changed */
    int           needs_subset;      /* mk_request_doc_subset was called: the next save subsets the fonts of the whole document IF the guard passes (decision 0006) */
    mk_source    *sources[MK_MAX_SOURCES + 1];    /* attached page sources, index 1 .. nsources (0 is this document) */
    int           nsources;
    mk_origin    *origins;           /* 1.0.1: the pages made by page operations since the document was loaded, oldest first (mk_faults.c) */
    int           norigins, origins_cap;
    char          base_name[260];    /* what MK_PAGES_BM_BYFILE calls this document, "" = the file name without .pdf */
    mk_diag       diag;              /* what MuPDF said while this session was open */
    char          err[640];          /* "CODE: message", the text mk_last_error() returns */
    void         *ocr;               /* WP-2.5: the OCR index of the pages that were recognised (mk_ocr.c owns it; stale once `generation` moves) */
    int           signed_known, signed_n;   /* WP-2.9 (C14): signed signature fields counted before the first change of this document (a flatten may remove the field before the save looks) */
    void         *rec;               /* WP-2.8: bookkeeping of the recovery snapshot (mk_recover.c owns it; freed with the session) */
    mk_filestamp  src_stamp;         /* WP-4.8 (C150, R9): volume, file index, size and last-write time of s->path as it was read (or as it was written by the last save of this session) */
};

/* Records "CODE: message" in the session (or in the thread's open error when s is NULL) and returns st. */
mk_status mk_fail(mk_session *s, mk_status st, const char *code, const char *fmt, ...);
/* Same, with the caught MuPDF message appended: "CODE: message (mupdf: ...)". */
mk_status mk_fail_fz(mk_session *s, fz_context *ctx, mk_status st, const char *code, const char *what);
/* 1.0.3: a read that can be stopped (core.h, mk_stop_use). mk_ck: the cookie of the calling thread, NULL when it has none: hand it to every engine call that runs a page.
 * The engine ends such a run early and says nothing, so the result is a part of the page: mk_run_done() closes the device after a whole run and throws after one that was
 * stopped. mk_stop_check() is the same question inside our own loops. mk_new_page_list: fz_new_display_list_from_page() with the cookie. */
fz_cookie *mk_ck(void);
void mk_stop_check(fz_context *ctx);
void mk_run_done(fz_context *ctx, fz_device *dev);
fz_display_list *mk_new_page_list(fz_context *ctx, fz_page *page);
/* 1.0.3: how many saves the calling thread is inside of (mk_save.c); mk_guarded() puts the count back when it cuts one off. */
int  mk_saving_here(void);
void mk_saving_add(int d);
/* WP-2.4 stream mode (mk_stream.c): a stream over a file read in place (shares read, write and delete). mk_stream_from_handle takes ownership of the
 * OS handle, also when it throws. mk_stream_open_path throws a MuPDF error with the OS class in its text. */
fz_stream *mk_stream_from_handle(fz_context *ctx, void *handle, unsigned long long size);
fz_stream *mk_stream_open_path(fz_context *ctx, const char *path_utf8, unsigned long long *size_out);
/* Opens a session on a file that is read in place (size above MK_MAX_FILE); mk_open's tail. */
mk_status mk_open_streamed(const char *full_path_utf8, unsigned long long size, const char *password, mk_session **out);
/* Open from a buffer (the session copies it). Used by the self-tests and by mk_open's own tail. */
mk_status mk_open_memory(const void *data, size_t len, const char *password, const char *path_or_null, mk_session **out);
/* Takes ownership of a malloc'd buffer; on failure the buffer is freed too. */
mk_status mk_open_owned(unsigned char *bytes, size_t len, const char *password, const char *path_or_null, mk_session **out);
/* WP-4.8 (C150): as mk_open_owned / mk_open_streamed, with the stamp the file had BEFORE the caller read it (so a change during the read is never taken for the original). NULL: taken now. */
mk_status mk_open_owned_stamped(unsigned char *bytes, size_t len, const char *password, const char *path_or_null, const mk_filestamp *pre, mk_session **out);
/* WP-2.8 (mk_recover.c): 1 when the session was opened from a recovery file and not saved since: it is unsaved although its journal is empty (MuPDF 1.28.7 cannot read a
 * journal back, decision 0012, so the undo history of a recovered document starts at the recovery). */
int mk_recovery_forced_dirty(mk_session *s);
void mk_recovery_force_dirty(mk_session *s);       /* 1.0.3: the journal cannot be trusted to say so any more */

/* 1.1 (mk_pages_graft.c): to be called before pdf_bake_document(ctx, pdf, annots, widgets), in the same journal operation. The engine forgets the layer of an annotation that it paints into its
 * page, so a comment or a field on a layer that is off appeared: the layer goes to what is painted. And it named the pictures of two annotations alike in some files. */
void mk_before_bake(fz_context *ctx, pdf_document *pdf, int annots, int widgets);

/* 1.0.1: the objects a walk has met, by number (mk_objset.c). A file can chain its bookmarks in a circle or hang one branch under several entries; a walk that asks here first
 * meets every object once, whatever the links say. mk_objset_new_obj: 1 the first time (and for a direct object, which cannot be part of a circle), 0 when it was met before.
 * mk_objset_drop accepts a set that was never used. */
typedef struct { unsigned char *bits; int n; } mk_objset;
int  mk_objset_new_obj(fz_context *ctx, mk_objset *set, pdf_obj *o);
void mk_objset_drop(fz_context *ctx, mk_objset *set);

/* 1.0.3: a walk over the resource dictionaries of a page and of the forms, patterns, fonts and soft masks below them (mk_objset.c). Producers let many forms share one dictionary
 * that lists all of them, and a walk that follows every form into it again takes 40 * 40 * 40 ... steps. This one hands out each dictionary once per tag (0 or 1: what the caller
 * must keep apart), the nearest first, without a recursion and so without a limit on the depth.
 *   memset(&w, 0, sizeof w);  mk_reswalk_push(ctx, &w, page, resources, 0);
 *   while ((res = mk_reswalk_next(ctx, &w, &tag, &owner)) != NULL) ... push(ctx, &w, form, its /Resources, tag) ...
 *   mk_reswalk_drop(ctx, &w)      (in fz_always; the walk holds a reference to what it has handed out until then) */
typedef struct { pdf_obj *owner, *res; int tag; } mk_resitem;
typedef struct { mk_resitem *v; int n, cap, next; mk_objset met[2], owners[2]; } mk_reswalk;
void     mk_reswalk_push(fz_context *ctx, mk_reswalk *w, pdf_obj *owner, pdf_obj *res, int tag);
pdf_obj *mk_reswalk_next(fz_context *ctx, mk_reswalk *w, int *tag, pdf_obj **owner);
void     mk_reswalk_drop(fz_context *ctx, mk_reswalk *w);

/* 1.0.3: the document properties in the XMP packet (mk_xmp.c). key: Title, Author, Subject, Keywords, Creator or Producer. mk_xmp_get: "" when the packet does not have it. mk_xmp_set:
 * "" removes it; old: the value before (an author is replaced wherever the packet holds exactly that name). Both throw; mk_xmp_set belongs in a journal operation. */
void mk_xmp_get(fz_context *ctx, pdf_document *pdf, const char *key, char *out, size_t cap);
void mk_xmp_set(fz_context *ctx, pdf_document *pdf, const char *key, const char *old, const char *value);

/* Every mutating core function runs its body through this (appendix B1): one named journal operation, abandoned on any
 * error, generation bumped on success. title is a stable English identifier such as "annot.add". fn runs inside
 * fz_try with the session's context and may throw. */
typedef void (*mk_op_fn)(fz_context *ctx, mk_session *s, void *arg);
mk_status mk_run_op(mk_session *s, const char *title, mk_op_fn fn, void *arg);

/* WP-2.9 (C4, design D4; mk_perm.c): mk_run_op calls this before it opens the journal operation. MK_OK, or MK_E_PERMISSION with the code EDIT_NOT_PERMITTED
 * (design 6.9) when the document forbids what `op` (the title given to mk_run_op) does and the session does not hold the owner password. Callers that can
 * return early without an operation (a no-op shortcut) call it first, so that a restricted document is refused whatever the content. mk_perm_need: the
 * MK_PERM_* bit an operation needs (the table in mk_perm.c). */
mk_status mk_perm_check(mk_session *s, const char *op);
int       mk_perm_need(const char *op);
mk_status mk_perm_check_source(mk_session *s, pdf_document *src);      /* C85: a source of pages (mk_pages_attach), see mk_perm.c */

/* WP-2.9 (C14): mk_signed_fields: the signature fields that hold a signature (a change or a rewrite breaks them). mk_save and mk_pages_extract_ex raise the notice
 * after they wrote a copy of such a document; the command line takes it (mk_take_signed_notice, core.h) and warns. Per thread. */
int  mk_signed_fields(mk_session *s);
void mk_signed_notice_raise(void);

/* WP-1.10: MuPDF keeps a table of the fonts, images and colour spaces it has added to the document (pdf_add_cid_font and friends find
 * a font by its digest there). The journal does not know the table: after an undo, a redo or an abandoned operation its entries
 * point at objects that no longer exist. mk_run_op (on failure), mk_undo, mk_redo and the stamp engine empty it; nothing is lost
 * but the sharing between operations. */
void mk_forget_resources(mk_session *s);

/* Page change tracking for save step 4 (design 4.6). mk_mark_all_changed: page structure changed (insert, delete,
 * move, rotate, merge): every page is validated. mk_mark_needs_subset: the old name of mk_request_doc_subset (core.h); it no longer means
 * "a font was added" (a font Meok adds is subset when it is added, mk_subset_added_font) and is now guarded like it. */
void mk_mark_changed(mk_session *s, int page);
void mk_mark_all_changed(mk_session *s);
void mk_mark_needs_subset(mk_session *s);

/* mk_subset.c (decision 0006). mk_subset_added_font: `font` is the Type0 font object just made by pdf_add_cid_font from a system font; its font file is
 * replaced by a subset holding the n glyph ids drawn (plus .notdef), the font gets an ABCDEF+ name. Call it inside the journal operation that
 * added the font, after the last glyph is known, and drop the document's font cache afterwards (the cached object is now a subset). Other fonts
 * (substitutes, no font file) are left alone. mk_subset_guard: 0 when pdf_subset_fonts(doc, 0, NULL) may run, 1 when it must be skipped, with
 * the reason ("pattern", "softmask", "type3", "acroform-dr", "extgstate", "annotation", "unreadable") in reason. */
void mk_subset_added_font(fz_context *ctx, pdf_document *doc, pdf_obj *font, const int *gids, int n);
/* mk_session.c (1.1): a font of Windows by its family name, or NULL; the caller drops it. The session keeps the last few: MuPDF takes the checksum of the whole file and
 * the width of every glyph for a font that it has not seen, and an edit or a text box on every page asks for the same font each time. */
fz_font *mk_system_font(fz_context *ctx, mk_session *s, const char *name, int bold, int italic);
/* 1.1: the map of characters of a font object just made by pdf_add_cid_font: in the place of the one MuPDF made for every glyph of the font. */
void mk_put_to_unicode(fz_context *ctx, pdf_document *doc, pdf_obj *font, fz_buffer *map);
int  mk_subset_guard(fz_context *ctx, pdf_document *doc, char *reason, size_t cap);
/* mk_subset.c (WP-1.11): decision 0006 for one font the PDF device just embedded: ToUnicode of exactly the n glyphs drawn (gid[i] stands for cp[i]),
 * then the font file cut to them. The caller calls mk_forget_resources afterwards. */
void mk_font_finish_added(fz_context *ctx, pdf_document *doc, pdf_obj *fobj, const int *gid, const int *cp, int n);
/* mk_textedit.c: test switches of the CLI command replace-text (hidden): make the self-check of the next replacement fail, and hide a font family from tier 2
 * (a family whose key contains this one), so that tier 3 and its warning can be tested. Process-global, reset by the command. */
void mk_textedit_test(int fail_selfcheck, const char *hide_family);
/* mk_textedit.c (WP-2.9b): hidden CLI switch --test-append-text: the new text is appended after the page contents, the placement of WP-1.11. */
void mk_textedit_test_append(int on);

/* Opens a new context over the same lock set as the session's (render threads clone; validation uses a private one). */
fz_context *mk_new_context(int with_locks, mk_diag *diag);

/* mk_session.c: step 7. Replaces the session's document with the one in img (ownership of img and new_path passes to the
 * session, also on failure). On failure the old document is still in place. */
mk_status mk_reload_from_image(mk_session *s, unsigned char *img, size_t n, const char *password, char *new_path);
/* The same for a saved file that is above MK_MAX_FILE: the session continues reading it in place from new_path (ownership of new_path passes). */
mk_status mk_reload_from_path(mk_session *s, const char *password, char *new_path);

/* mk_pages.c: drops every attached source (the session's context must still be alive). */
void mk_pages_free_sources(mk_session *s);
/* The document of an attached source (1 .. nsources), NULL when there is none (the session's context). */
fz_document *mk_pages_source_doc(mk_session *s, int src);

/* mk_twin.c (1.0.1): a second document with what the session's document holds now, which a save may renumber and cut as it likes. mk_twin_drop before the session is reloaded or
 * changed: the twin reads the session's bytes. mk_write_changes: the file as it was loaded plus a section with the changed objects, the session's document as before (0 ok, -1 the
 * write failed, -2 the document could not be put back). */
typedef struct { fz_document *doc; pdf_document *pdf; fz_buffer *part; mk_os_tmp *tmp; } mk_twin;
mk_status mk_twin_open(mk_session *s, const char *near_utf8, mk_twin *t);
void      mk_twin_drop(mk_session *s, mk_twin *t);
int       mk_write_changes(mk_session *s, fz_output *out);

/* mk_faults.c (1.0.1): content errors that a page had before this session touched it do not stop a save. */
int       mk_page_errors(fz_context *ctx, fz_document *doc, int page);
/* latest: the notes that there were before the operation, by object number (below len): where the last one about that page stands + 1. The caller frees it with fz_free. */
int      *mk_origin_index(fz_context *ctx, const mk_session *s, int len);
void      mk_origin_note(fz_context *ctx, mk_session *s, pdf_obj *page, int src, int page_or_num, const int *latest, int len);
void      mk_origin_clear(mk_session *s, int detached);
mk_status mk_faults_check(mk_session *s, const mk_page_fault *f, int n);
/* First pages (0-based, once each) of the bookmarks at outline level `level` (1 = top), at most cap; -1 on failure. */
int mk_pages_outline_starts(mk_session *s, int level, int *out, int cap);
/* mk_pages_extract with the save report (what the CLI prints for each part of a split). */
mk_status mk_pages_extract_ex(mk_session *s, const int *pages, int n, const char *target_utf8, const mk_save_opts *o, mk_json_out *report);
/* 1.1: the whole document in parts, which follow one another and hold every page once (0-based, both ends included). done: after part k was saved, with the save report. */
typedef struct { int first, last; const char *target; } mk_part;
typedef void (*mk_part_done)(void *arg, int k, mk_json_out *report);
mk_status mk_pages_split(mk_session *s, const mk_part *part, int nparts, const mk_save_opts *o, mk_part_done done, void *arg);

/* mk_render.c: PNG bytes from the BGRA bitmap of mk_render_list. Caller frees *png with mk_free(). */
mk_status mk_png_from_bgra(mk_session *s, const unsigned char *bgra, int w, int h, float dpi, unsigned char **png, size_t *n);

/* mk_save.c: step 4 on a file image. Returns MK_OK or MK_E_VERIFY_FAILED with s->err set. 1.0.1: *faults takes the changed pages that have content errors (malloc'd, NULL when
 * there are none, the caller frees it): whether they stop the save is for mk_faults_check to say. */
mk_status mk_validate_image(mk_session *s, const unsigned char *img, size_t n, const char *password, int expect_pages,
                            int check_all_pages, const unsigned char *changed, int nchanged, int changed_all, mk_page_fault **faults, int *nfaults);
/* The same on a file that is read in place (img is NULL, path is the file): a saved copy above MK_MAX_FILE is never put in memory. */
mk_status mk_validate_file(mk_session *s, const char *path_utf8, const char *password, int expect_pages,
                           int check_all_pages, const unsigned char *changed, int nchanged, int changed_all, mk_page_fault **faults, int *nfaults);

/* WP-2.8 (mk_cmd_recover.c): a digest of what a person can see of the document (page count, the pixels of every page at 50 %, the text of every page, the annotation
 * list) as 32 hex digits, and the first 60 characters of each page's text in `text` when it is not NULL. Two sessions with the same signature show the same document. */
int  mk_chain_general(fz_context *ctx, pdf_obj *flt);          /* WP-4.G (RR-2), mk_verify_raw.c: a /Filter (a name or an array) made only of the general-purpose filters: ASCIIHex, ASCII85, LZW, Flate, RunLength */
void mk_recovery_signature(mk_session *s, char out[33], char *text, size_t text_cap);

/* mk_richtext.c (1.0.1): rich text as the words a reader sees. mk_markup_text: UTF-8 with tags to plain text (NULL when there is no tag, or no memory). mk_rich_source: a /RC or /RV value, tags
 * included. mk_rich_text: the words of an annotation's /RC, NULL when it has none or when /Contents says the same. All three malloc'd; the last two can throw. */
char *mk_markup_text(const char *utf8);
char *mk_rich_source(fz_context *ctx, pdf_obj *o);
char *mk_rich_text(fz_context *ctx, pdf_obj *annot);
/* 1.1: the texts of one form field, without its kids. A value stands in a string, a stream or, in a list with several choices, an array; it has copies (the default /DV, the rich text /RV) and
 * company (the tooltip /TU, the choices of a list /Opt), and all of them can name a person. mk_field_texts gives each to fn with its place in the list of hits: "form" (/V), "form-default",
 * "form-richtext" (only where it says something else than the value), "form-tooltip", "form-option". mk_field_parts gives the objects that hold them, with the number of their key
 * (mk_field_key: V, DV, RV, TU, Opt). Both may throw, and so may fn. */
#define MK_FIELD_KEYS 5
typedef void mk_field_text_fn(fz_context *ctx, void *arg, const char *place, const char *text);
typedef void mk_field_part_fn(fz_context *ctx, void *arg, int key, pdf_obj *part);
const char *mk_field_key(int key);
void mk_field_texts(fz_context *ctx, pdf_obj *f, mk_field_text_fn *fn, void *arg);
void mk_field_parts(fz_context *ctx, pdf_obj *f, mk_field_part_fn *fn, void *arg);

/* The name of a place outside the pages, "form:rrn", as the list of hits, the sanitise step and a saved list spell it: buf holds 48 bytes, and a long key ends at a whole character (1.1: half a
 * character did not survive the JSON of a saved list, and the item was then not found again). Gives buf back. */
const char *mk_np_where(char *buf, const char *kind, const char *key);

/* 1.1: how far the scan (mk_pii.c) and the sanitise step (mk_sanitize.c) go into a tree of fields, files or page labels, and the largest XMP packet that they read. They walk each object once, so
 * nothing else ends a walk early; what lies beyond these two is reported by the scan. */
#define MK_NP_DEPTH 32
#define MK_XMP_MAX  (8u << 20)

#endif /* MK_PRIV_H */