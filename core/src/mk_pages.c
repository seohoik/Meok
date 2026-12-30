/* mk_pages.c: page operations (design 5.10, WP-1.9).
 *
 * One primitive: a page plan (mk_plan_entry[]) applied by mk_pages_apply() in ONE journal operation, so every page command
 * (reorder, delete, duplicate, rotate, insert blank, insert a picture, insert or merge from another PDF) is one undo step
 * and the saved file equals the preview by construction. The file is written afterwards by mk_save() (design 4.6).
 *
 * pdf_rearrange_pages() builds the page tree, but it is not safe to use as it stands (appendix B3 and what WP-1.9 found):
 *   - it rebuilds the catalog and keeps only Type, Pages, Outlines, OCProperties and the Dests name tree, so AcroForm, PageLabels,
 *     Metadata, EmbeddedFiles, PageMode and the rest are gone;                           -> stash_take / the restore in apply_body
 *   - it strips from a field's /Kids every widget without /P (an optional entry);        -> set_widget_pages
 *   - its bookmark pruning loses the live children of a bookmark whose own page is gone;  -> bookmarks are detached and pruned here
 *     (restore_outline); pruned MuPDF-style, a dangling /Dest also kept deleted pages in the file
 *   - a named destination that is not plain ASCII (UTF-16, Hangul) never matches its own
 *     name list, so the link or bookmark that uses it is discarded;                     -> explicit_nonascii_dests
 *   - /Threads and the pages' /B beads keep removed pages reachable;                      -> dropped
 *   - with PDF_CLEAN_STRUCTURE_KEEP it rebuilds the parent tree in page order (an unsorted number tree) and mishandles pages
 *     without /StructParents; a pure reorder does not change the structure tree at all    -> always DROP, and the original tree is
 *     put back when every page stays exactly once.
 * pdf_graft_page copies no annotations (B5): links and bookmarks of added pages are recreated, comments and layers brought along by mk_pages_graft.c, form fields and other annotations
 * flattened first. What a removed page leaves behind in the rest of the file is the business of mk_pages_gone.c (1.1).
 *
 * Order of work inside the operation (apply_body): 1 labels of every source are read, 2 the final labels, 3 the form, and every action
 * that names a page which goes, are pruned, 4 the catalog is taken aside, 5 pages that are not in the page tree yet (copies of repeated
 * pages, blank pages, grafted pages with their comments and layers) are appended at its end, 6 pdf_rearrange_pages, 7 the catalog is put
 * back (bookmarks pruned, structure tree kept or dropped), 8 bookmarks and links of grafted pages, 9 page labels and rotations, 10 what
 * still leads to a removed page is cut.  B1 holds (everything runs in mk_run_op); B2 does not arise (mk_save subsets fonts). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_pages_int.h"

#define MK_MAX_PAGES_OUT   100000
#define MK_A4_LONG_EDGE    842.0f

/* ================================================================== page labels: the part that needs no MuPDF */

static int label_continues(const mk_label *a, const mk_label *b)
{
    if (a->style != b->style || strcmp(a->prefix, b->prefix) != 0) return 0;
    return a->style == 0 || b->number == a->number + 1;
}

/* Compresses one label per page into number-tree ranges: a new range starts on the first page, wherever the style or the
 * prefix changes, and wherever the number is not the previous number plus one (design 5.10 step 7). Returns the number of
 * ranges written to out (at most cap; n always suffices). */
int mk_label_ranges(const mk_label *pg, int n, mk_label_range *out, int cap)
{
    int j, k = 0;
    for (j = 0; j < n; j++) {
        if (j > 0 && label_continues(&pg[j - 1], &pg[j])) continue;
        if (k == cap) break;
        out[k].first = j;
        out[k].label = pg[j];
        if (out[k].label.number < 1) out[k].label.number = 1;
        k++;
    }
    return k;
}

typedef struct { int key; pdf_obj *val; } num_pair;

static int pair_cmp(const void *a, const void *b)
{
    int x = ((const num_pair *)a)->key, y = ((const num_pair *)b)->key;
    return x < y ? -1 : x > y;
}

static void collect_nums(fz_context *ctx, pdf_obj *node, num_pair **v, int *n, int *cap, int depth)
{
    pdf_obj *kids, *nums;
    int i, len;
    if (depth > 12 || !pdf_is_dict(ctx, node)) return;
    kids = pdf_dict_get(ctx, node, PDF_NAME(Kids));
    nums = pdf_dict_get(ctx, node, PDF_NAME(Nums));
    len = pdf_array_len(ctx, kids);
    for (i = 0; i < len; i++) collect_nums(ctx, pdf_array_get(ctx, kids, i), v, n, cap, depth + 1);
    len = pdf_array_len(ctx, nums);
    for (i = 0; i + 1 < len && *n < MK_MAX_PAGES_OUT; i += 2) {
        if (*n == *cap) {
            *cap = *cap ? *cap * 2 : 16;
            *v = (num_pair *)fz_realloc(ctx, *v, (size_t)*cap * sizeof **v);
        }
        (*v)[*n].key = pdf_array_get_int(ctx, nums, i);
        (*v)[*n].val = pdf_array_get(ctx, nums, i + 1);
        (*n)++;
    }
}

/* One label per page of pdf, from its /PageLabels (the effective style, prefix and number of every page). Returns 1 when the
 * document has page labels, 0 when it has none (out is then filled with plain decimal numbers). */
static int read_labels(fz_context *ctx, pdf_document *pdf, int n, mk_label *out)
{
    pdf_obj *tree = pdf_dict_get(ctx, pdf_dict_get(ctx, pdf_trailer(ctx, pdf), PDF_NAME(Root)), PDF_NAME(PageLabels));
    num_pair *v = NULL;
    int cnt = 0, cap = 0, i, j;
    fz_var(v);
    fz_try(ctx) {
        collect_nums(ctx, tree, &v, &cnt, &cap, 0);
        if (cnt > 1) qsort(v, (size_t)cnt, sizeof *v, pair_cmp);
        for (i = 0, j = -1; i < n; i++) {
            while (j + 1 < cnt && v[j + 1].key <= i) j++;
            memset(&out[i], 0, sizeof out[i]);
            if (j < 0) { out[i].style = 'D'; out[i].number = i + 1; }
            else {
                pdf_obj *d = v[j].val;
                const char *st = pdf_to_name(ctx, pdf_dict_get(ctx, d, PDF_NAME(S)));
                int start = pdf_dict_get(ctx, d, PDF_NAME(St)) ? pdf_dict_get_int(ctx, d, PDF_NAME(St)) : 1;
                out[i].style = st[0] && !st[1] && strchr("DRrAa", st[0]) ? st[0] : 0;
                snprintf(out[i].prefix, sizeof out[i].prefix, "%s", pdf_to_text_string(ctx, pdf_dict_get(ctx, d, PDF_NAME(P))));
                out[i].number = (start < 1 ? 1 : start) + (i - v[j].key);
            }
        }
    }
    fz_always(ctx) fz_free(ctx, v);
    fz_catch(ctx) fz_rethrow(ctx);
    return cnt > 0;
}

static void write_labels(fz_context *ctx, pdf_document *pdf, const mk_label *pg, int n)
{
    mk_label_range *r = (mk_label_range *)fz_malloc(ctx, (size_t)n * sizeof *r);
    pdf_obj *tree = NULL;
    fz_var(tree);
    fz_try(ctx) {
        int k = mk_label_ranges(pg, n, r, n), i;
        pdf_obj *nums;
        tree = pdf_new_dict(ctx, pdf, 1);
        nums = pdf_dict_put_array(ctx, tree, PDF_NAME(Nums), 2 * k);
        for (i = 0; i < k; i++) {
            const mk_label *l = &r[i].label;
            pdf_obj *d;
            char sty[2] = { l->style, 0 };
            pdf_array_push_int(ctx, nums, r[i].first);
            d = pdf_array_push_dict(ctx, nums, 3);
            if (l->style) pdf_dict_put_name(ctx, d, PDF_NAME(S), sty);
            if (l->prefix[0]) pdf_dict_put_text_string(ctx, d, PDF_NAME(P), l->prefix);
            if (l->style && l->number != 1) pdf_dict_put_int(ctx, d, PDF_NAME(St), l->number);
        }
        pdf_dict_put(ctx, pdf_dict_get(ctx, pdf_trailer(ctx, pdf), PDF_NAME(Root)), PDF_NAME(PageLabels), tree);
    }
    fz_always(ctx) { pdf_drop_obj(ctx, tree); fz_free(ctx, r); }
    fz_catch(ctx) fz_rethrow(ctx);
}

/* ================================================================== sources (attached documents)  */

struct mk_source {
    fz_document   *doc;
    pdf_document  *pdf;
    unsigned char *bytes;                 /* the file image of a PDF source: fz_open_memory reads from it */
    int            pages;
    char           name[260];
};

static void free_source(fz_context *ctx, mk_source *src)
{
    if (!src) return;
    fz_drop_document(ctx, src->doc);
    free(src->bytes);
    free(src);
}

void mk_pages_free_sources(mk_session *s)
{
    int i;
    for (i = 1; i <= s->nsources; i++) { free_source(s->ctx, s->sources[i]); s->sources[i] = NULL; }
    s->nsources = 0;
    mk_origin_clear(s, 1);
}

fz_document *mk_pages_source_doc(mk_session *s, int src) { return src > 0 && src <= s->nsources ? s->sources[src]->doc : NULL; }

int mk_pages_source_pages(mk_session *s, int src)
{
    if (!s || src < 0 || src > s->nsources) return 0;
    return src == 0 ? mk_page_count(s) : s->sources[src]->pages;
}

static const char *base_name_of(const char *p)
{
    const char *b = p, *q;
    for (q = p; *q; q++) if (*q == '\\' || *q == '/') b = q + 1;
    return b;
}

/* "dir\b.pdf" -> "b" (a trailing .pdf is dropped: it reads better as a bookmark title). */
static void default_name(char *dst, size_t cap, const char *path)
{
    size_t n;
    snprintf(dst, cap, "%s", path ? base_name_of(path) : "document");
    n = strlen(dst);
    if (n > 4 && dst[n - 4] == '.' && (dst[n - 3] | 32) == 'p' && (dst[n - 2] | 32) == 'd' && (dst[n - 1] | 32) == 'f') dst[n - 4] = '\0';
}

void mk_pages_source_name(mk_session *s, int src, const char *name_utf8)
{
    if (!s || !name_utf8 || src < 0 || src > s->nsources) return;
    if (src > 0) snprintf(s->sources[src]->name, sizeof s->sources[src]->name, "%s", name_utf8);
    else snprintf(s->base_name, sizeof s->base_name, "%s", name_utf8);
}

static int is_pdf_image(const unsigned char *b, size_t n)
{
    size_t i, lim = n < 1024 ? n : 1024;
    for (i = 0; i + 5 <= lim; i++) if (memcmp(b + i, "%PDF-", 5) == 0) return 1;
    return 0;
}

/* A picture becomes a one-page document in memory: the page is the picture at its own resolution (72 / dpi points per pixel),
 * shrunk to fit an A4 long edge if it is larger and never enlarged; a JPEG's EXIF rotation (not a mirrored one) is applied as /Rotate. */
static pdf_document *document_from_image(fz_context *ctx, const unsigned char *bytes, size_t n)
{
    fz_buffer *buf = NULL, *content = NULL;
    fz_image *img = NULL;
    pdf_document *pdf = NULL;
    pdf_obj *imgref = NULL, *res = NULL, *page = NULL, *xo;
    fz_var(buf); fz_var(content); fz_var(img); fz_var(pdf); fz_var(imgref); fz_var(res); fz_var(page);
    fz_try(ctx) {
        int xres = 0, yres = 0, rot = 0;
        float w, h, k;
        uint8_t o;
        buf = fz_new_buffer_from_copied_data(ctx, bytes, n);
        img = fz_new_image_from_buffer(ctx, buf);
        fz_image_resolution(img, &xres, &yres);
        if (xres <= 0) xres = 72;
        if (yres <= 0) yres = xres;
        w = (float)img->w * 72.0f / (float)xres;
        h = (float)img->h * 72.0f / (float)yres;
        k = w > h ? w : h;
        if (k > MK_A4_LONG_EDGE) { w *= MK_A4_LONG_EDGE / k; h *= MK_A4_LONG_EDGE / k; }
        o = fz_image_orientation(ctx, img);                /* MuPDF's numbering: 2 = 90 ccw, 3 = 180, 4 = 270 ccw; 5 to 8 flip and are not applied */
        rot = o == 3 ? 180 : o == 4 ? 90 : o == 2 ? 270 : 0;
        pdf = pdf_create_document(ctx);
        imgref = pdf_add_image(ctx, pdf, img);
        res = pdf_new_dict(ctx, pdf, 1);
        xo = pdf_dict_put_dict(ctx, res, PDF_NAME(XObject), 1);
        pdf_dict_puts(ctx, xo, "Im0", imgref);
        content = fz_new_buffer(ctx, 64);
        fz_append_printf(ctx, content, "q\n%g 0 0 %g 0 0 cm\n/Im0 Do\nQ\n", w, h);
        page = pdf_add_page(ctx, pdf, fz_make_rect(0, 0, w, h), rot, res, content);
        pdf_insert_page(ctx, pdf, 0, page);
    }
    fz_always(ctx) {
        pdf_drop_obj(ctx, page); pdf_drop_obj(ctx, res); pdf_drop_obj(ctx, imgref);
        fz_drop_buffer(ctx, content); fz_drop_buffer(ctx, buf); fz_drop_image(ctx, img);
    }
    fz_catch(ctx) { if (pdf) fz_drop_document(ctx, &pdf->super); fz_rethrow(ctx); }
    return pdf;
}

static mk_status attach_bytes(mk_session *s, unsigned char *bytes, size_t len, const char *path_utf8, const char *password, int *src_index)        /* takes bytes, also on failure */
{
    mk_source *src = NULL;
    fz_context *ctx = s->ctx;
    fz_stream *stm = NULL;
    fz_document *doc = NULL;
    mk_status st = MK_OK;
    int needs_pw = 0, wrong_pw = 0, is_pdf;

    if (s->nsources >= MK_MAX_SOURCES) { free(bytes); return mk_fail(s, MK_E_ARG, "TOO_MANY_SOURCES", "At most %d files can be added to one document.", MK_MAX_SOURCES); }
    src = (mk_source *)calloc(1, sizeof *src);
    if (!src) { free(bytes); return mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory"); }
    default_name(src->name, sizeof src->name, path_utf8);
    is_pdf = is_pdf_image(bytes, len);
    fz_var(stm); fz_var(doc);
    fz_try(ctx) {
        pdf_document *pdf;
        if (is_pdf) {
            stm = fz_open_memory(ctx, bytes, len);
            doc = fz_open_document_with_stream(ctx, "application/pdf", stm);
            pdf = pdf_specifics(ctx, doc);
            if (!pdf) fz_throw(ctx, FZ_ERROR_FORMAT, "not a PDF document");
            if (pdf_needs_password(ctx, pdf)) {
                if (!password || !password[0]) needs_pw = 1;
                else if (!pdf_authenticate_password(ctx, pdf, password)) wrong_pw = 1;
            } else if (pdf->crypt && password && password[0]) {              /* WP-2.9 (C85): a file that opens without a password may still be restricted: the password given is tried as its owner password */
                if (!pdf_authenticate_password(ctx, pdf, password)) pdf_authenticate_password(ctx, pdf, "");     /* a failed try leaves a wrong key behind: put it back */
            }
            if (!needs_pw && !wrong_pw) {
                src->pages = fz_count_pages(ctx, doc);
                if (src->pages < 1) fz_throw(ctx, FZ_ERROR_FORMAT, "the document has no pages");
                mk_bake_source(ctx, pdf);                  /* 5.10 step 2: fields, and annotations that are no comments (1.1), become part of their pages */
            }
            src->bytes = bytes;                            /* the stream reads from it until the document is dropped */
            bytes = NULL;
        } else {
            pdf = document_from_image(ctx, bytes, len);    /* throws if this is neither a PDF nor a picture */
            doc = &pdf->super;
            src->pages = 1;
        }
        src->doc = doc;
        src->pdf = pdf;
    }
    fz_always(ctx) fz_drop_stream(ctx, stm);
    fz_catch(ctx) {
        st = is_pdf ? mk_fail_fz(s, ctx, MK_E_FORMAT, "DAMAGED", "The file could not be read as a PDF")
                    : mk_fail_fz(s, ctx, MK_E_FORMAT, "NOT_PDF", "This is neither a PDF file nor a picture that can be added as a page");
    }
    if (st == MK_OK && needs_pw) st = mk_fail(s, MK_E_PASSWORD, "PASSWORD_REQUIRED", "This document needs a password: %s", path_utf8);
    if (st == MK_OK && wrong_pw) st = mk_fail(s, MK_E_PASSWORD, "PASSWORD_WRONG", "Wrong password: %s", path_utf8);
    if (st == MK_OK && is_pdf && src->pdf) st = mk_perm_check_source(s, src->pdf);        /* WP-2.9 (C85): a restricted file is not a source of pages unless its owner password was given */
    if (st != MK_OK) {
        src->doc = doc;                       /* dropped with the source; the file image goes after the document */
        free_source(ctx, src);
        free(bytes);
        return st;
    }
    free(bytes);                              /* NULL when a PDF source took the image over */
    s->sources[++s->nsources] = src;
    if (src_index) *src_index = s->nsources;
    return MK_OK;
}

mk_status mk_pages_attach(mk_session *s, const char *path_utf8, const char *password, int *src_index)
{
    unsigned char *bytes = NULL;
    size_t len = 0;
    mk_oserr e;
    if (!s || !path_utf8 || !path_utf8[0]) return mk_fail(s, MK_E_ARG, "FILE_NOT_FOUND", "No file name was given.");
    if (s->nsources >= MK_MAX_SOURCES) return mk_fail(s, MK_E_ARG, "TOO_MANY_SOURCES", "At most %d files can be added to one document.", MK_MAX_SOURCES);
    if (mk_os_read_all(path_utf8, MK_MAX_FILE, &bytes, &len, &e) != 0) {
        switch (e.cls) {
        case MK_OSE_NOT_FOUND: case MK_OSE_BAD_PATH: return mk_fail(s, MK_E_IO, "FILE_NOT_FOUND", "The file was not found: %s", path_utf8);
        case MK_OSE_LOCKED: return mk_fail(s, MK_E_IO, "FILE_LOCKED", "The file is in use by another program and cannot be read: %s", path_utf8);
        case MK_OSE_TOO_LARGE: return mk_fail(s, MK_E_UNSUPPORTED, "FILE_TOO_LARGE", "The file is larger than %u MB, the limit of this version: %s", MK_MAX_FILE >> 20, path_utf8);
        default: return mk_fail(s, MK_E_IO, "CANNOT_READ", "The file cannot be read (%s): %s", mk_os_err_name(e.cls), path_utf8);
        }
    }
    return attach_bytes(s, bytes, len, path_utf8, password, src_index);
}

/* ================================================================== the catalog, taken aside and put back (appendix B3) */

#define MAX_CARRIED 48

typedef struct {
    struct { char name[40]; pdf_obj *val; } item[MAX_CARRIED];     /* every catalog entry nobody else handles: copied back as it was */
    int       n;
    pdf_obj  *names, *acroform, *openaction, *structroot, *markinfo, *outlines;
    pdf_obj  *dests;                                  /* WP-2.9 (C41): the legacy catalog /Dests dictionary (PDF 1.1), which pdf_rearrange_pages drops */
    int       had_threads;                            /* /Threads (article beads name pages) is dropped, with the pages' /B */
} stash;

/* Entries that pdf_rearrange_pages keeps itself, or that need their own handling below. */
static int managed_key(const char *k)
{
    static const char *const m[] = { "Type", "Pages", "Outlines", "OCProperties", "Names", "AcroForm", "PageLabels", "OpenAction",
                                     "StructTreeRoot", "MarkInfo", "Threads", "Dests" };
    size_t i;
    for (i = 0; i < sizeof m / sizeof m[0]; i++) if (strcmp(k, m[i]) == 0) return 1;
    return 0;
}

static void stash_take(fz_context *ctx, pdf_obj *root, stash *st)
{
    int i, n = pdf_dict_len(ctx, root);
    for (i = 0; i < n; i++) {
        const char *k = pdf_to_name(ctx, pdf_dict_get_key(ctx, root, i));
        pdf_obj *v = pdf_dict_get_val(ctx, root, i);
        if (strcmp(k, "Names") == 0) st->names = pdf_keep_obj(ctx, v);
        else if (strcmp(k, "AcroForm") == 0) st->acroform = pdf_keep_obj(ctx, v);
        else if (strcmp(k, "OpenAction") == 0) st->openaction = pdf_keep_obj(ctx, v);
        else if (strcmp(k, "StructTreeRoot") == 0) st->structroot = pdf_keep_obj(ctx, v);
        else if (strcmp(k, "MarkInfo") == 0) st->markinfo = pdf_keep_obj(ctx, v);
        else if (strcmp(k, "Outlines") == 0) st->outlines = pdf_keep_obj(ctx, v);
        else if (strcmp(k, "Dests") == 0) { if (pdf_is_dict(ctx, v)) st->dests = pdf_keep_obj(ctx, v); }
        else if (strcmp(k, "Threads") == 0) st->had_threads = 1;
        else if (!managed_key(k) && st->n < MAX_CARRIED && strlen(k) < sizeof st->item[0].name) {
            strcpy(st->item[st->n].name, k);
            st->item[st->n].val = pdf_keep_obj(ctx, v);
            st->n++;
        }
    }
}

static void stash_drop(fz_context *ctx, stash *st)
{
    int i;
    for (i = 0; i < st->n; i++) pdf_drop_obj(ctx, st->item[i].val);
    pdf_drop_obj(ctx, st->names); pdf_drop_obj(ctx, st->acroform); pdf_drop_obj(ctx, st->openaction);
    pdf_drop_obj(ctx, st->structroot); pdf_drop_obj(ctx, st->markinfo); pdf_drop_obj(ctx, st->outlines); pdf_drop_obj(ctx, st->dests);
    memset(st, 0, sizeof *st);
}

static pdf_obj *root_of(fz_context *ctx, pdf_document *pdf)
{
    return pdf_dict_get(ctx, pdf_trailer(ctx, pdf), PDF_NAME(Root));     /* fetched anew every time: the trailer can be replaced (WP-1.1 trap) */
}

/* ------------------------------------------------------------------ AcroForm: keep the fields that still have a widget */

/* Returns 1 to keep the field, 0 to remove it. A terminal widget stays when it is on a retained page; a field with /Kids
 * stays when a kid does; a terminal that is no widget (a value-only field) always stays. What goes is noted in gone, with the signature that it held. judged: a field is asked once; one that is
 * met again below itself (a damaged file: the fields run in a circle, and each round doubled the work until the end of days) is no kid of its own. */
static int prune_field(fz_context *ctx, pdf_obj *f, const mk_numset *widgets, mk_numset *judged, mk_numset *kept, mk_numset *gone, int depth)
{
    pdf_obj *kids = pdf_dict_get(ctx, f, PDF_NAME(Kids));
    int num = pdf_to_num(ctx, f), keep;
    if (depth > 400) fz_throw(ctx, FZ_ERROR_LIMIT, "the form fields are nested too deeply");          /* the engine follows the kids without a limit, until the stack is full and the program ends */
    if (mk_numset_has(ctx, judged, f)) return mk_numset_has(ctx, kept, f);
    mk_numset_add(ctx, judged, f);
    if (pdf_is_array(ctx, kids)) {
        int i;
        for (i = 0, keep = 0; i < pdf_array_len(ctx, kids); i++) {
            pdf_obj *k = pdf_array_get(ctx, kids, i);
            if (!prune_field(ctx, k, widgets, judged, kept, gone, depth + 1)) continue;
            if (keep != i) pdf_array_put(ctx, kids, keep, k);
            keep++;
        }
        for (i = pdf_array_len(ctx, kids); i > keep; ) pdf_array_delete(ctx, kids, --i);
        keep = keep > 0;
    } else if (pdf_name_eq(ctx, pdf_dict_get(ctx, f, PDF_NAME(Subtype)), PDF_NAME(Widget))) {
        keep = num == 0 || mk_numset_has(ctx, widgets, f);
    } else keep = 1;
    if (keep) mk_numset_add(ctx, kept, f);
    else if (gone) { mk_numset_add(ctx, gone, f); if (pdf_is_dict(ctx, pdf_dict_get(ctx, f, PDF_NAME(V)))) mk_numset_add(ctx, gone, pdf_dict_get(ctx, f, PDF_NAME(V))); }
    return keep;
}

/* Prunes /Fields of the form, and /CO, the calculation order, to the fields that remain. Before the pages are rearranged (1.1; it was done after it): the actions of the pages that stay can
 * name a field that goes. Returns how many fields the form has left. */
static int prune_form(fz_context *ctx, pdf_document *pdf, pdf_obj *form, mk_gone *g)
{
    mk_numset widgets = { NULL, 0 }, judged = { NULL, 0 }, kept = { NULL, 0 };
    int i, j, n, k = 0, len = pdf_xref_len(ctx, pdf);
    fz_var(widgets); fz_var(judged); fz_var(kept);
    fz_try(ctx) {
        pdf_obj *fields = pdf_dict_get(ctx, form, PDF_NAME(Fields)), *co;
        mk_numset_init(ctx, &widgets, len);
        mk_numset_init(ctx, &judged, len);
        mk_numset_init(ctx, &kept, len);
        for (i = 0; i < g->npages; i++) {
            pdf_obj *an = g->stays[i] ? pdf_dict_get(ctx, g->page[i], PDF_NAME(Annots)) : NULL;
            n = pdf_array_len(ctx, an);
            for (j = 0; j < n; j++) {
                pdf_obj *a = pdf_array_get(ctx, an, j);
                if (pdf_name_eq(ctx, pdf_dict_get(ctx, a, PDF_NAME(Subtype)), PDF_NAME(Widget))) mk_numset_add(ctx, &widgets, a);
            }
        }
        n = pdf_array_len(ctx, fields);
        for (i = 0; i < n; i++) {
            pdf_obj *f = pdf_array_get(ctx, fields, i);
            if (!prune_field(ctx, f, &widgets, &judged, &kept, g->ngone ? &g->gone : NULL, 0)) continue;
            if (k != i) pdf_array_put(ctx, fields, k, f);
            k++;
        }
        for (i = n; i > k; ) pdf_array_delete(ctx, fields, --i);
        co = pdf_dict_get(ctx, form, PDF_NAME(CO));
        n = pdf_array_len(ctx, co);
        for (i = j = 0; i < n && k > 0; i++) {
            pdf_obj *f = pdf_array_get(ctx, co, i);
            if (!mk_numset_has(ctx, &kept, f)) continue;
            if (j != i) pdf_array_put(ctx, co, j, f);
            j++;
        }
        for (i = n; i > j && k > 0; ) pdf_array_delete(ctx, co, --i);
    }
    fz_always(ctx) { mk_numset_drop(ctx, &widgets); mk_numset_drop(ctx, &judged); mk_numset_drop(ctx, &kept); }
    fz_catch(ctx) fz_rethrow(ctx);
    return k;
}

/* pdf_rearrange_pages strips from every field's /Kids the widgets whose /P (the page they sit on) is not a retained page, and a
 * widget without /P counts as "not retained": an optional entry that many producers leave out. So before it runs, every widget
 * that is a kid of a field gets its page written into /P (the page whose /Annots lists it; harmless and standard).
 * 1.1: only the pages that stay are asked. A widget that a removed page lists as well got that page, and the field lost its widget. */
static void set_widget_pages(fz_context *ctx, pdf_obj **pages, const unsigned char *stays, int npages)
{
    int i, j;
    for (i = 0; i < npages; i++) {
        pdf_obj *page = pages[i], *an = stays[i] ? pdf_dict_get(ctx, page, PDF_NAME(Annots)) : NULL;
        int na = pdf_array_len(ctx, an);
        for (j = 0; j < na; j++) {
            pdf_obj *a = pdf_array_get(ctx, an, j);
            if (pdf_is_indirect(ctx, a) && pdf_name_eq(ctx, pdf_dict_get(ctx, a, PDF_NAME(Subtype)), PDF_NAME(Widget)) &&
                pdf_dict_get(ctx, a, PDF_NAME(Parent)) && pdf_to_num(ctx, pdf_dict_get(ctx, a, PDF_NAME(P))) != pdf_to_num(ctx, page))
                pdf_dict_put(ctx, a, PDF_NAME(P), page);
        }
    }
}

/* pdf_rearrange_pages checks a link's or bookmark's named destination by comparing raw bytes with the names it rewrites as UTF-8, so a
 * name that is not plain ASCII (a UTF-16 string such as one with Hangul) never matches and the link is discarded although its page
 * stays. Before it runs, such a name is replaced by the explicit destination it names (same page, same view). ASCII strings are left
 * (they live in the name tree, which MuPDF keeps). A destination that is a NAME OBJECT (/Dest /Chap1, PDF 1.1) is looked up in the
 * catalog's /Dests dictionary, which pdf_rearrange_pages drops with the rest of the catalog: it is replaced too, ASCII or not (WP-2.1,
 * C#18 and carried item C15: a reorder alone used to remove every such link and bookmark). */
static void explicit_dest_of(fz_context *ctx, pdf_document *pdf, pdf_obj *holder, pdf_obj *key)
{
    pdf_obj *d = pdf_dict_get(ctx, holder, key), *r;
    size_t n = 0, i;
    const char *b;
    if (!pdf_is_string(ctx, d) && !pdf_is_name(ctx, d)) return;
    b = pdf_is_name(ctx, d) ? pdf_to_name(ctx, d) : pdf_to_string(ctx, d, &n);
    if (pdf_is_name(ctx, d)) n = strlen(b);
    for (i = 0; i < n; i++) if ((unsigned char)b[i] >= 0x80) break;
    if (i == n && !pdf_is_name(ctx, d)) return;
    r = pdf_lookup_dest(ctx, pdf, d);
    if (pdf_is_dict(ctx, r)) r = pdf_dict_get(ctx, r, PDF_NAME(D));
    if (pdf_is_array(ctx, r)) pdf_dict_put_drop(ctx, holder, key, pdf_deep_copy_obj(ctx, r));
}

static void explicit_dest_item(fz_context *ctx, pdf_document *pdf, pdf_obj *item)
{
    pdf_obj *act = pdf_dict_get(ctx, item, PDF_NAME(A));
    if (pdf_is_dict(ctx, act) && pdf_name_eq(ctx, pdf_dict_get(ctx, act, PDF_NAME(S)), PDF_NAME(GoTo))) explicit_dest_of(ctx, pdf, act, PDF_NAME(D));
    explicit_dest_of(ctx, pdf, item, PDF_NAME(Dest));
}

static void explicit_dest_outline(fz_context *ctx, pdf_document *pdf, pdf_obj *item, int depth, mk_objset *met)
{
    for (; item && depth < 40 && mk_objset_new_obj(ctx, met, item); item = pdf_dict_get(ctx, item, PDF_NAME(Next))) {
        explicit_dest_item(ctx, pdf, item);
        explicit_dest_outline(ctx, pdf, pdf_dict_get(ctx, item, PDF_NAME(First)), depth + 1, met);
    }
}

static void explicit_nonascii_dests(fz_context *ctx, pdf_document *pdf, pdf_obj **pages, int npages, pdf_obj *outlines, pdf_obj *openaction)
{
    int i, j;
    for (i = 0; i < npages; i++) {
        pdf_obj *an = pdf_dict_get(ctx, pages[i], PDF_NAME(Annots));
        int na = pdf_array_len(ctx, an);
        for (j = 0; j < na; j++) {
            pdf_obj *a = pdf_array_get(ctx, an, j);
            if (pdf_name_eq(ctx, pdf_dict_get(ctx, a, PDF_NAME(Subtype)), PDF_NAME(Link))) explicit_dest_item(ctx, pdf, a);
        }
    }
    if (outlines) {
        mk_objset met = { NULL, 0 };
        fz_var(met);
        fz_try(ctx) explicit_dest_outline(ctx, pdf, pdf_dict_get(ctx, outlines, PDF_NAME(First)), 0, &met);
        fz_always(ctx) mk_objset_drop(ctx, &met);
        fz_catch(ctx) fz_rethrow(ctx);
    }
    if (openaction && pdf_is_dict(ctx, openaction) && pdf_name_eq(ctx, pdf_dict_get(ctx, openaction, PDF_NAME(S)), PDF_NAME(GoTo))) explicit_dest_of(ctx, pdf, openaction, PDF_NAME(D));
}

/* Does a destination still lead somewhere? NULL (no destination: a heading, or an action that is not a GoTo) lives; an array lives when
 * its page is in the document; a name or string is looked up in the (already filtered) name tree; a dict is read through its /D. */
static int dest_live(fz_context *ctx, pdf_document *pdf, pdf_obj *d, const mk_numset *pages, int depth)
{
    if (!d) return 1;
    if (depth > 4) return 0;
    if (pdf_is_array(ctx, d)) { pdf_obj *p = pdf_array_get(ctx, d, 0); return !pdf_is_indirect(ctx, p) || mk_numset_has(ctx, pages, p); }
    if (pdf_is_dict(ctx, d)) return dest_live(ctx, pdf, pdf_dict_get(ctx, d, PDF_NAME(D)), pages, depth + 1);
    if (pdf_is_name(ctx, d) || pdf_is_string(ctx, d)) { pdf_obj *r = pdf_lookup_dest(ctx, pdf, d); return r ? dest_live(ctx, pdf, r, pages, depth + 1) : 0; }
    return 1;
}

/* ------------------------------------------------------------------ links and bookmarks of grafted pages (appendix B5) */

/* The page a destination (explicit array, name, string, or dict with /D) names in src: its index, or -1. *arr gets the array. */
static int dest_page(fz_context *ctx, pdf_document *src, pdf_obj *d, pdf_obj **arr)
{
    int depth;
    for (depth = 0; d && depth < 4; depth++) {
        if (pdf_is_array(ctx, d)) {
            pdf_obj *p = pdf_array_get(ctx, d, 0);
            *arr = d;
            return pdf_is_indirect(ctx, p) ? pdf_lookup_page_number(ctx, src, p) : -1;
        }
        if (pdf_is_dict(ctx, d)) d = pdf_dict_get(ctx, d, PDF_NAME(D));
        else if (pdf_is_name(ctx, d) || pdf_is_string(ctx, d)) d = pdf_lookup_dest(ctx, src, d);
        else break;
    }
    return -1;
}

/* The destination of a link annotation or bookmark item: /A (GoTo) /D, else /Dest. */
static pdf_obj *item_dest(fz_context *ctx, pdf_obj *item)
{
    pdf_obj *act = pdf_dict_get(ctx, item, PDF_NAME(A));
    if (act) return pdf_name_eq(ctx, pdf_dict_get(ctx, act, PDF_NAME(S)), PDF_NAME(GoTo)) ? pdf_dict_get(ctx, act, PDF_NAME(D)) : NULL;
    return pdf_dict_get(ctx, item, PDF_NAME(Dest));
}

/* [page /Fit ...] with the page replaced; the other elements are numbers and names, which belong to no document. */
static pdf_obj *retarget(fz_context *ctx, pdf_document *dst, pdf_obj *newpage, pdf_obj *arr)
{
    int i, n = pdf_array_len(ctx, arr);
    pdf_obj *a = pdf_new_array(ctx, dst, n > 0 ? n : 1);
    fz_try(ctx) {
        pdf_array_push(ctx, a, newpage);
        for (i = 1; i < n; i++) pdf_array_push(ctx, a, pdf_array_get(ctx, arr, i));
        if (n < 2) pdf_array_push(ctx, a, PDF_NAME(Fit));
    }
    fz_catch(ctx) { pdf_drop_obj(ctx, a); fz_rethrow(ctx); }
    return a;
}

/* A new array with the numbers of src (one level of nesting, for a dash pattern). */
static pdf_obj *copy_numbers(fz_context *ctx, pdf_document *dst, pdf_obj *src, int depth)
{
    int i, n = pdf_array_len(ctx, src);
    pdf_obj *a = pdf_new_array(ctx, dst, n > 0 ? n : 1);
    fz_try(ctx) {
        for (i = 0; i < n; i++) {
            pdf_obj *e = pdf_array_get(ctx, src, i);
            if (pdf_is_int(ctx, e)) pdf_array_push_int(ctx, a, pdf_to_int(ctx, e));
            else if (pdf_is_number(ctx, e)) pdf_array_push_real(ctx, a, pdf_to_real(ctx, e));
            else if (pdf_is_array(ctx, e) && depth < 1) pdf_array_push_drop(ctx, a, copy_numbers(ctx, dst, e, depth + 1));
        }
    }
    fz_catch(ctx) { pdf_drop_obj(ctx, a); fz_rethrow(ctx); }
    return a;
}

/* A fresh link annotation for the grafted page (its look copied: rectangle, border, flags, colour) and an action made here. */
static void add_link(fz_context *ctx, pdf_document *dst, pdf_obj *newpage, pdf_obj *a, pdf_obj *action)
{
    pdf_obj *nl = pdf_new_dict(ctx, dst, 8), *ref = NULL, *annots;
    fz_var(ref);
    fz_try(ctx) {
        pdf_obj *v;
        pdf_dict_put(ctx, nl, PDF_NAME(Type), PDF_NAME(Annot));
        pdf_dict_put(ctx, nl, PDF_NAME(Subtype), PDF_NAME(Link));
        pdf_dict_put_rect(ctx, nl, PDF_NAME(Rect), pdf_dict_get_rect(ctx, a, PDF_NAME(Rect)));
        if ((v = pdf_dict_get(ctx, a, PDF_NAME(Border))) != NULL && pdf_is_array(ctx, v)) pdf_dict_put_drop(ctx, nl, PDF_NAME(Border), copy_numbers(ctx, dst, v, 0));
        if ((v = pdf_dict_get(ctx, a, PDF_NAME(BS))) != NULL && pdf_is_dict(ctx, v)) {
            pdf_obj *bs = pdf_dict_put_dict(ctx, nl, PDF_NAME(BS), 2);
            if (pdf_dict_get(ctx, v, PDF_NAME(W))) pdf_dict_put_real(ctx, bs, PDF_NAME(W), pdf_dict_get_real(ctx, v, PDF_NAME(W)));
            if (pdf_is_name(ctx, pdf_dict_get(ctx, v, PDF_NAME(S)))) pdf_dict_put_name(ctx, bs, PDF_NAME(S), pdf_to_name(ctx, pdf_dict_get(ctx, v, PDF_NAME(S))));
        }
        if ((v = pdf_dict_get(ctx, a, PDF_NAME(C))) != NULL && pdf_is_array(ctx, v)) pdf_dict_put_drop(ctx, nl, PDF_NAME(C), copy_numbers(ctx, dst, v, 0));
        if (pdf_dict_get(ctx, a, PDF_NAME(F))) pdf_dict_put_int(ctx, nl, PDF_NAME(F), pdf_dict_get_int(ctx, a, PDF_NAME(F)));
        pdf_dict_put(ctx, nl, PDF_NAME(A), action);
        ref = pdf_add_object(ctx, dst, nl);
        annots = pdf_dict_get(ctx, newpage, PDF_NAME(Annots));
        if (!pdf_is_array(ctx, annots)) annots = pdf_dict_put_array(ctx, newpage, PDF_NAME(Annots), 4);
        pdf_array_push(ctx, annots, ref);
    }
    fz_always(ctx) { pdf_drop_obj(ctx, nl); pdf_drop_obj(ctx, ref); }
    fz_catch(ctx) fz_rethrow(ctx);
}

/* Recreates the link annotations of source page sp on the grafted page: external addresses as they are, internal ones pointed
 * at the new position of their page when that page is in the plan (first_dst), dropped otherwise. Other actions are not
 * carried over (launch, JavaScript, remote GoTo). */
static void copy_links(fz_context *ctx, pdf_document *dst, pdf_obj *newpage, pdf_document *src, int sp, const int *first_dst, pdf_obj **pref)
{
    pdf_obj *annots = pdf_dict_get(ctx, pdf_lookup_page_obj(ctx, src, sp), PDF_NAME(Annots));
    int i, n = pdf_array_len(ctx, annots);
    for (i = 0; i < n; i++) {
        pdf_obj *a = pdf_array_get(ctx, annots, i), *act, *action = NULL, *arr = NULL;
        if (!pdf_name_eq(ctx, pdf_dict_get(ctx, a, PDF_NAME(Subtype)), PDF_NAME(Link))) continue;
        act = pdf_dict_get(ctx, a, PDF_NAME(A));
        fz_var(action);
        fz_try(ctx) {
            if (act && pdf_name_eq(ctx, pdf_dict_get(ctx, act, PDF_NAME(S)), PDF_NAME(URI))) {
                size_t len = 0;
                const char *uri = pdf_to_string(ctx, pdf_dict_get(ctx, act, PDF_NAME(URI)), &len);
                action = pdf_new_dict(ctx, dst, 2);
                pdf_dict_put(ctx, action, PDF_NAME(S), PDF_NAME(URI));
                pdf_dict_put_string(ctx, action, PDF_NAME(URI), uri, len);
            } else {
                int sidx = dest_page(ctx, src, item_dest(ctx, a), &arr);
                if (sidx >= 0 && first_dst[sidx] >= 0) {
                    action = pdf_new_dict(ctx, dst, 2);
                    pdf_dict_put(ctx, action, PDF_NAME(S), PDF_NAME(GoTo));
                    pdf_dict_put_drop(ctx, action, PDF_NAME(D), retarget(ctx, dst, pref[first_dst[sidx]], arr));
                }
            }
            if (action) add_link(ctx, dst, newpage, a, action);
        }
        fz_always(ctx) pdf_drop_obj(ctx, action);
        fz_catch(ctx) fz_rethrow(ctx);
    }
}

/* Links of a page that is repeated in the same document: fresh annotation objects with their own direct sub-objects. */
static void copy_links_same_doc(fz_context *ctx, pdf_document *pdf, pdf_obj *orig, pdf_obj *dup)
{
    pdf_obj *annots = pdf_dict_get(ctx, orig, PDF_NAME(Annots));
    int i, j, n = pdf_array_len(ctx, annots);
    for (i = 0; i < n; i++) {
        pdf_obj *a = pdf_array_get(ctx, annots, i), *nl = NULL, *ref = NULL, *out;
        if (!pdf_name_eq(ctx, pdf_dict_get(ctx, a, PDF_NAME(Subtype)), PDF_NAME(Link))) continue;
        fz_var(nl); fz_var(ref);
        fz_try(ctx) {
            nl = pdf_new_dict(ctx, pdf, pdf_dict_len(ctx, a));
            for (j = 0; j < pdf_dict_len(ctx, a); j++) {
                pdf_obj *k = pdf_dict_get_key(ctx, a, j);
                if (k == PDF_NAME(P) || k == PDF_NAME(Parent) || k == PDF_NAME(Popup) || k == PDF_NAME(StructParent) || k == PDF_NAME(IRT)) continue;
                pdf_dict_put_drop(ctx, nl, k, pdf_deep_copy_obj(ctx, pdf_dict_get_val(ctx, a, j)));
            }
            ref = pdf_add_object(ctx, pdf, nl);
            out = pdf_dict_get(ctx, dup, PDF_NAME(Annots));
            if (!pdf_is_array(ctx, out)) out = pdf_dict_put_array(ctx, dup, PDF_NAME(Annots), n);
            pdf_array_push(ctx, out, ref);
        }
        fz_always(ctx) { pdf_drop_obj(ctx, nl); pdf_drop_obj(ctx, ref); }
        fz_catch(ctx) fz_rethrow(ctx);
    }
}

/* ------------------------------------------------------------------ bookmarks */

typedef struct { pdf_obj *first, *last; int vis; } olist;       /* the chain made so far: first and last item, visible entries */

static void olist_drop(fz_context *ctx, olist *l) { pdf_drop_obj(ctx, l->first); pdf_drop_obj(ctx, l->last); l->first = l->last = NULL; }

/* Copies the sibling chain starting at item (a bookmark of src) as children of parent. An item whose page is not in the plan
 * disappears; if it has children that survive, it stays as a heading without a destination (as pdf_rearrange_pages does). Every bookmark
 * is copied once (met): a chain that leads back to an entry that was already read ends there. */
static void copy_chain(fz_context *ctx, pdf_document *dst, pdf_document *src, pdf_obj *item, pdf_obj *parent, const int *first_dst,
                       pdf_obj **pref, int depth, mk_objset *met, olist *out)
{
    for (; item && mk_objset_new_obj(ctx, met, item); item = pdf_dict_get(ctx, item, PDF_NAME(Next))) {
        pdf_obj *node = NULL, *arr = NULL, *v;
        olist sub = { NULL, NULL, 0 };
        int sidx = dest_page(ctx, src, item_dest(ctx, item), &arr), valid = sidx >= 0 && first_dst[sidx] >= 0;
        int open = pdf_dict_get_int(ctx, item, PDF_NAME(Count)) > 0;
        fz_var(node); fz_var(sub);
        fz_try(ctx) {
            node = pdf_add_new_dict(ctx, dst, 8);
            pdf_dict_put_text_string(ctx, node, PDF_NAME(Title), pdf_to_text_string(ctx, pdf_dict_get(ctx, item, PDF_NAME(Title))));
            if (parent) pdf_dict_put(ctx, node, PDF_NAME(Parent), parent);
            if (depth < 40 && pdf_dict_get(ctx, item, PDF_NAME(First)))
                copy_chain(ctx, dst, src, pdf_dict_get(ctx, item, PDF_NAME(First)), node, first_dst, pref, depth + 1, met, &sub);
            if (valid || sub.first) {
                if (valid) pdf_dict_put_drop(ctx, node, PDF_NAME(Dest), retarget(ctx, dst, pref[first_dst[sidx]], arr));
                if (sub.first) {
                    pdf_dict_put(ctx, node, PDF_NAME(First), sub.first);
                    pdf_dict_put(ctx, node, PDF_NAME(Last), sub.last);
                    pdf_dict_put_int(ctx, node, PDF_NAME(Count), open ? sub.vis : -sub.vis);
                }
                if ((v = pdf_dict_get(ctx, item, PDF_NAME(C))) != NULL && pdf_is_array(ctx, v)) pdf_dict_put_drop(ctx, node, PDF_NAME(C), copy_numbers(ctx, dst, v, 0));
                if (pdf_dict_get(ctx, item, PDF_NAME(F))) pdf_dict_put_int(ctx, node, PDF_NAME(F), pdf_dict_get_int(ctx, item, PDF_NAME(F)));
                if (out->last) { pdf_dict_put(ctx, out->last, PDF_NAME(Next), node); pdf_dict_put(ctx, node, PDF_NAME(Prev), out->last); }
                else out->first = pdf_keep_obj(ctx, node);
                pdf_drop_obj(ctx, out->last);
                out->last = pdf_keep_obj(ctx, node);
                out->vis += 1 + (open && sub.first ? sub.vis : 0);
            }
        }
        fz_always(ctx) { olist_drop(ctx, &sub); pdf_drop_obj(ctx, node); }
        fz_catch(ctx) fz_rethrow(ctx);
    }
}

/* The bookmarks of the session's own document, pruned here and not by MuPDF: pdf_rearrange_pages drops a bookmark whose page is gone
 * but forgets, for one that stays as a heading over live children, to count it and to make it the chain's first entry, so those
 * children (whose pages are kept) vanish with it. Here every entry whose page is gone disappears unless a descendant stays, then it
 * is kept as a heading without destination; /First /Last /Prev /Next /Parent /Count are rewritten for what is left. An entry that was met
 * before ends its chain (met), so what is written is a tree again even when the file's own links ran in a circle. */
static void prune_chain(fz_context *ctx, pdf_document *pdf, pdf_obj *parent, pdf_obj *first_item, const mk_numset *alive, int depth, mk_objset *met, olist *out)
{
    pdf_obj *item = pdf_keep_obj(ctx, first_item), *next = NULL;
    fz_var(item); fz_var(next);
    fz_try(ctx) {
        while (item && mk_objset_new_obj(ctx, met, item)) {
            int open = pdf_dict_get_int(ctx, item, PDF_NAME(Count)) > 0, kids = 0, vis_sub = 0, live;
            pdf_obj *sub_first = pdf_dict_get(ctx, item, PDF_NAME(First));
            next = pdf_keep_obj(ctx, pdf_dict_get(ctx, item, PDF_NAME(Next)));
            if (sub_first) {
                olist sub = { NULL, NULL, 0 };
                fz_var(sub);
                fz_try(ctx) {
                    if (depth < 40) prune_chain(ctx, pdf, item, sub_first, alive, depth + 1, met, &sub);
                    if (sub.first) {
                        pdf_dict_put(ctx, item, PDF_NAME(First), sub.first);
                        pdf_dict_put(ctx, item, PDF_NAME(Last), sub.last);
                        pdf_dict_put_int(ctx, item, PDF_NAME(Count), open ? sub.vis : -sub.vis);
                        kids = 1;
                        vis_sub = sub.vis;
                    } else {
                        pdf_dict_del(ctx, item, PDF_NAME(First)); pdf_dict_del(ctx, item, PDF_NAME(Last)); pdf_dict_del(ctx, item, PDF_NAME(Count));
                    }
                }
                fz_always(ctx) olist_drop(ctx, &sub);
                fz_catch(ctx) fz_rethrow(ctx);
            }
            live = dest_live(ctx, pdf, item_dest(ctx, item), alive, 0);
            if (live || kids) {
                if (!live) { pdf_dict_del(ctx, item, PDF_NAME(Dest)); pdf_dict_del(ctx, item, PDF_NAME(A)); }
                pdf_dict_put(ctx, item, PDF_NAME(Parent), parent);
                if (out->last) { pdf_dict_put(ctx, out->last, PDF_NAME(Next), item); pdf_dict_put(ctx, item, PDF_NAME(Prev), out->last); }
                else pdf_dict_del(ctx, item, PDF_NAME(Prev));
                if (!out->first) out->first = pdf_keep_obj(ctx, item);
                pdf_drop_obj(ctx, out->last);
                out->last = pdf_keep_obj(ctx, item);
                out->vis += 1 + (open && kids ? vis_sub : 0);
            }
            pdf_drop_obj(ctx, item);
            item = next;
            next = NULL;
        }
        if (out->last) pdf_dict_del(ctx, out->last, PDF_NAME(Next));
    }
    fz_always(ctx) { pdf_drop_obj(ctx, item); pdf_drop_obj(ctx, next); }
    fz_catch(ctx) fz_rethrow(ctx);
}

/* Puts the stashed /Outlines back and prunes it; no entry left means no /Outlines. */
static void restore_outline(fz_context *ctx, pdf_document *pdf, pdf_obj *outlines, const mk_numset *alive)
{
    olist top = { NULL, NULL, 0 };
    mk_objset met = { NULL, 0 };
    if (!pdf_is_dict(ctx, outlines)) return;
    fz_var(top); fz_var(met);
    fz_try(ctx) {
        pdf_dict_put(ctx, root_of(ctx, pdf), PDF_NAME(Outlines), outlines);
        prune_chain(ctx, pdf, outlines, pdf_dict_get(ctx, outlines, PDF_NAME(First)), alive, 0, &met, &top);
        if (top.first) {
            pdf_dict_put(ctx, outlines, PDF_NAME(First), top.first);
            pdf_dict_put(ctx, outlines, PDF_NAME(Last), top.last);
            pdf_dict_put_int(ctx, outlines, PDF_NAME(Count), top.vis);
        } else pdf_dict_del(ctx, root_of(ctx, pdf), PDF_NAME(Outlines));
    }
    fz_always(ctx) { olist_drop(ctx, &top); mk_objset_drop(ctx, &met); }
    fz_catch(ctx) fz_rethrow(ctx);
}

/* The top of the result's outline tree, created when the document has none. */
static pdf_obj *outline_root(fz_context *ctx, pdf_document *pdf)
{
    pdf_obj *root = root_of(ctx, pdf), *ol = pdf_dict_get(ctx, root, PDF_NAME(Outlines));
    if (ol) return pdf_keep_obj(ctx, ol);
    ol = pdf_add_new_dict(ctx, pdf, 4);
    fz_try(ctx) { pdf_dict_put(ctx, ol, PDF_NAME(Type), PDF_NAME(Outlines)); pdf_dict_put(ctx, root_of(ctx, pdf), PDF_NAME(Outlines), ol); }
    fz_catch(ctx) { pdf_drop_obj(ctx, ol); fz_rethrow(ctx); }
    return ol;
}

/* Appends a chain (first..last, vis visible entries) after the last top-level entry of the outline tree. */
static void outline_append(fz_context *ctx, pdf_document *pdf, const olist *l)
{
    pdf_obj *ol = outline_root(ctx, pdf), *last, *it;
    fz_try(ctx) {
        int old = pdf_dict_get_int(ctx, ol, PDF_NAME(Count)), guard = 0;
        last = pdf_dict_get(ctx, ol, PDF_NAME(Last));
        if (last) { pdf_dict_put(ctx, last, PDF_NAME(Next), l->first); pdf_dict_put(ctx, l->first, PDF_NAME(Prev), last); }
        else pdf_dict_put(ctx, ol, PDF_NAME(First), l->first);
        for (it = l->first; it && guard < 200000; it = pdf_dict_get(ctx, it, PDF_NAME(Next)), guard++) pdf_dict_put(ctx, it, PDF_NAME(Parent), ol);
        pdf_dict_put(ctx, ol, PDF_NAME(Last), l->last);
        pdf_dict_put_int(ctx, ol, PDF_NAME(Count), (old < 0 ? -old : old) + l->vis);
    }
    fz_always(ctx) pdf_drop_obj(ctx, ol);
    fz_catch(ctx) fz_rethrow(ctx);
}

/* [page /Fit]: the destination of a heading that leads to the first page of a file. */
static pdf_obj *fit_dest(fz_context *ctx, pdf_document *dst, pdf_obj *page)
{
    pdf_obj *a = pdf_new_array(ctx, dst, 2);
    fz_try(ctx) { pdf_array_push(ctx, a, page); pdf_array_push(ctx, a, PDF_NAME(Fit)); }
    fz_catch(ctx) { pdf_drop_obj(ctx, a); fz_rethrow(ctx); }
    return a;
}

/* The earliest position in the result of any page of a file (first_dst: its page -> first position, -1 if unused), or -1 when none of its pages is used. */
static int first_used(const int *first_dst, int pages)
{
    int i, best = -1;
    for (i = 0; first_dst && i < pages; i++) if (first_dst[i] >= 0 && (best < 0 || first_dst[i] < best)) best = first_dst[i];
    return best;
}

/* Copies the outline of source `src` to the end of the result's outline tree, under a heading when title is not NULL. The heading leads to page0, the
 * first page of this file in the result (WP-2.9, C71), and a file without bookmarks of its own gets the heading alone. */
static void append_source_outline(fz_context *ctx, pdf_document *dst, pdf_document *src, const char *title, const int *first_dst, pdf_obj **pref, pdf_obj *page0)
{
    pdf_obj *first = pdf_dict_get(ctx, pdf_dict_get(ctx, pdf_trailer(ctx, src), PDF_NAME(Root)), PDF_NAME(Outlines));
    olist out = { NULL, NULL, 0 };
    mk_objset met = { NULL, 0 };
    pdf_obj *g = NULL;
    first = pdf_dict_get(ctx, first, PDF_NAME(First));
    if (!first && !(title && page0)) return;
    fz_var(out); fz_var(g); fz_var(met);
    fz_try(ctx) {
        if (title) g = pdf_add_new_dict(ctx, dst, 6);
        if (first) copy_chain(ctx, dst, src, first, g, first_dst, pref, 0, &met, &out);
        if (g && page0) {                                          /* the heading: a file with no bookmark, or none left in the result, still gets it */
            olist grp;
            pdf_dict_put_text_string(ctx, g, PDF_NAME(Title), title);
            pdf_dict_put_drop(ctx, g, PDF_NAME(Dest), fit_dest(ctx, dst, page0));
            if (out.first) {
                pdf_dict_put(ctx, g, PDF_NAME(First), out.first);
                pdf_dict_put(ctx, g, PDF_NAME(Last), out.last);
                pdf_dict_put_int(ctx, g, PDF_NAME(Count), out.vis);
            }
            grp.first = grp.last = g;
            grp.vis = 1 + out.vis;
            outline_append(ctx, dst, &grp);
        } else if (out.first && g) {                               /* its bookmarks, but no page of the file in the result: they stay under a heading with no destination */
            olist grp;
            pdf_dict_put_text_string(ctx, g, PDF_NAME(Title), title);
            pdf_dict_put(ctx, g, PDF_NAME(First), out.first);
            pdf_dict_put(ctx, g, PDF_NAME(Last), out.last);
            pdf_dict_put_int(ctx, g, PDF_NAME(Count), out.vis);
            grp.first = grp.last = g;
            grp.vis = 1 + out.vis;
            outline_append(ctx, dst, &grp);
        } else if (out.first) outline_append(ctx, dst, &out);
    }
    fz_always(ctx) { olist_drop(ctx, &out); pdf_drop_obj(ctx, g); mk_objset_drop(ctx, &met); }
    fz_catch(ctx) fz_rethrow(ctx);
}

/* BM_BYFILE for the session's own document: one heading with the file's name that leads to its first page, its own top-level bookmarks (if it has any)
 * nested under it (WP-2.9, C71: a file without bookmarks gets the heading too). page0: the first page of this file in the result, NULL when none is. */
static void wrap_base_outline(fz_context *ctx, pdf_document *pdf, const char *title, pdf_obj *page0)
{
    pdf_obj *ol = pdf_dict_get(ctx, root_of(ctx, pdf), PDF_NAME(Outlines)), *g = NULL, *it;
    int guard = 0, c;
    fz_var(g);
    fz_try(ctx) {
        if (!ol || !pdf_dict_get(ctx, ol, PDF_NAME(First))) {                  /* no bookmarks of its own: the heading alone */
            if (page0) {
                olist grp = { NULL, NULL, 1 };
                g = pdf_add_new_dict(ctx, pdf, 6);
                pdf_dict_put_text_string(ctx, g, PDF_NAME(Title), title);
                pdf_dict_put_drop(ctx, g, PDF_NAME(Dest), fit_dest(ctx, pdf, page0));
                grp.first = grp.last = g;
                outline_append(ctx, pdf, &grp);
            }
        } else {
            c = pdf_dict_get_int(ctx, ol, PDF_NAME(Count));
            if (c < 0) c = -c;
            g = pdf_add_new_dict(ctx, pdf, 6);
            pdf_dict_put_text_string(ctx, g, PDF_NAME(Title), title);
            if (page0) pdf_dict_put_drop(ctx, g, PDF_NAME(Dest), fit_dest(ctx, pdf, page0));
            pdf_dict_put(ctx, g, PDF_NAME(Parent), ol);
            pdf_dict_put(ctx, g, PDF_NAME(First), pdf_dict_get(ctx, ol, PDF_NAME(First)));
            pdf_dict_put(ctx, g, PDF_NAME(Last), pdf_dict_get(ctx, ol, PDF_NAME(Last)));
            pdf_dict_put_int(ctx, g, PDF_NAME(Count), c);
            for (it = pdf_dict_get(ctx, ol, PDF_NAME(First)); it && guard < 200000; it = pdf_dict_get(ctx, it, PDF_NAME(Next)), guard++)
                pdf_dict_put(ctx, it, PDF_NAME(Parent), g);
            pdf_dict_put(ctx, ol, PDF_NAME(First), g);
            pdf_dict_put(ctx, ol, PDF_NAME(Last), g);
            pdf_dict_put_int(ctx, ol, PDF_NAME(Count), c + 1);
        }
    }
    fz_always(ctx) pdf_drop_obj(ctx, g);
    fz_catch(ctx) fz_rethrow(ctx);
}

/* ================================================================== mk_pages_apply */

typedef struct { const mk_plan_entry *plan; int n, flags; } apply_arg;

typedef struct {
    int           *order, *used, *cnt;
    int           *first_dst[MK_MAX_SOURCES + 1];     /* per source: source page -> first position in the result, -1 if it is not used */
    mk_label      *lab_final, *lab_src[MK_MAX_SOURCES + 1];
    unsigned char  has_lab[MK_MAX_SOURCES + 1], used_src[MK_MAX_SOURCES + 1];
    pdf_obj      **pref;                              /* kept references to the pages of the result */
    int            npref;
    pdf_graft_map *map[MK_MAX_SOURCES + 1];
    mk_numset      alive;                             /* object numbers of the pages of the result */
    pdf_obj      **opage;                             /* kept references to the pages before the operation, and to those that were added to them */
    int            nopage;
    int           *latest;                            /* mk_origin_index */
    unsigned char *partial;                           /* per result page: it came from a file of which not every page was taken */
    mk_gone        gone;                              /* 1.1: what must not stay reachable */
    stash          st;
} work;

static void work_drop(fz_context *ctx, work *w, int nsources)
{
    int k;
    fz_free(ctx, w->order); fz_free(ctx, w->used); fz_free(ctx, w->cnt); fz_free(ctx, w->lab_final); fz_free(ctx, w->partial); fz_free(ctx, w->latest);
    mk_numset_drop(ctx, &w->alive); mk_gone_drop(ctx, &w->gone);
    for (k = 0; k <= nsources; k++) { fz_free(ctx, w->first_dst[k]); fz_free(ctx, w->lab_src[k]); pdf_drop_graft_map(ctx, w->map[k]); }
    if (w->pref) { for (k = 0; k < w->npref; k++) pdf_drop_obj(ctx, w->pref[k]); fz_free(ctx, w->pref); }
    if (w->opage) { for (k = 0; k < w->nopage; k++) pdf_drop_obj(ctx, w->opage[k]); fz_free(ctx, w->opage); }
    stash_drop(ctx, &w->st);
}

/* A page that is already in the page tree, listed a second time: its own page object (a copy of the dictionary: the content and
 * the resources are shared, a rotation or a crop is not), without form fields or other annotations; its links are recreated. */
static pdf_obj *add_copy_of_page(fz_context *ctx, pdf_document *pdf, pdf_obj *orig)
{
    pdf_obj *copy = NULL, *ref = NULL;
    fz_var(copy); fz_var(ref);
    fz_try(ctx) {
        int i, n;
        pdf_flatten_inheritable_page_items(ctx, orig);
        n = pdf_dict_len(ctx, orig);
        copy = pdf_new_dict(ctx, pdf, n);
        for (i = 0; i < n; i++) {
            pdf_obj *k = pdf_dict_get_key(ctx, orig, i);
            if (k == PDF_NAME(Annots) || k == PDF_NAME(StructParents) || k == PDF_NAME(Parent)) continue;
            pdf_dict_put_drop(ctx, copy, k, pdf_deep_copy_obj(ctx, pdf_dict_get_val(ctx, orig, i)));     /* direct parts are copied; references stay shared */
        }
        ref = pdf_add_object(ctx, pdf, copy);
        copy_links_same_doc(ctx, pdf, orig, ref);
        mk_append_page(ctx, pdf, ref);
    }
    fz_always(ctx) pdf_drop_obj(ctx, copy);
    fz_catch(ctx) { pdf_drop_obj(ctx, ref); fz_rethrow(ctx); }
    return ref;
}

static pdf_obj *add_blank_page(fz_context *ctx, pdf_document *pdf, fz_rect box, int rotate)
{
    pdf_obj *ref = pdf_add_page(ctx, pdf, box, rotate, NULL, NULL);
    fz_try(ctx) mk_append_page(ctx, pdf, ref);
    fz_catch(ctx) { pdf_drop_obj(ctx, ref); fz_rethrow(ctx); }
    return ref;
}

static void apply_body(fz_context *ctx, mk_session *s, void *vp)
{
    apply_arg *a = (apply_arg *)vp;
    const mk_plan_entry *plan = a->plan;
    pdf_document *pdf = s->pdf;
    work w;
    int n = a->n, n0 = pdf_count_pages(ctx, pdf), i, k, base, xlen, nb = -1, keep_struct = 1, any_labels = 0, pass, foreign = 0, fields = 0;
    int ns = s->nsources;

    memset(&w, 0, sizeof w);
    fz_var(w);
    fz_try(ctx) {
        pdf_obj *root;
        w.order = (int *)fz_calloc(ctx, (size_t)n, sizeof(int));
        w.used = (int *)fz_calloc(ctx, (size_t)n0, sizeof(int));
        w.cnt = (int *)fz_calloc(ctx, (size_t)ns + 1, sizeof(int));
        w.lab_final = (mk_label *)fz_calloc(ctx, (size_t)n, sizeof(mk_label));
        for (i = 0; i < n; i++) if (!plan[i].blank) w.used_src[plan[i].src] = 1;

        /* 1 labels of every source in use (before anything changes), 2 the final label of every result page */
        for (k = 0; k <= ns; k++) {
            int pages = k == 0 ? n0 : s->sources[k]->pages;
            if (!w.used_src[k]) continue;
            w.lab_src[k] = (mk_label *)fz_calloc(ctx, (size_t)pages, sizeof(mk_label));
            w.has_lab[k] = (unsigned char)read_labels(ctx, k == 0 ? pdf : s->sources[k]->pdf, pages, w.lab_src[k]);
            if (w.has_lab[k]) any_labels = 1;
            w.first_dst[k] = (int *)fz_malloc(ctx, (size_t)pages * sizeof(int));
            for (i = 0; i < pages; i++) w.first_dst[k][i] = -1;
        }
        for (i = 0; i < n; i++) {
            const mk_plan_entry *e = &plan[i];
            mk_label *l = &w.lab_final[i];
            if (e->blank) {                                       /* continues the page before it */
                if (i == 0) { l->style = 'D'; l->number = 1; }
                else { *l = w.lab_final[i - 1]; if (l->style) l->number++; }
            } else {
                if (w.has_lab[e->src]) *l = w.lab_src[e->src][e->page];
                else { l->style = 'D'; l->number = ++w.cnt[e->src]; }
                if (w.first_dst[e->src][e->page] < 0) w.first_dst[e->src][e->page] = i;
            }
        }

        /* 3 the pages as they are, looked up once and before anything changes; what goes with those that are not in the result (1.1): fields, and actions and lists that lead to them */
        w.opage = (pdf_obj **)fz_calloc(ctx, (size_t)n0 + (size_t)n, sizeof(pdf_obj *));
        for (i = 0; i < n0; i++) {
            fz_try(ctx) w.opage[i] = pdf_keep_obj(ctx, pdf_lookup_page_obj(ctx, pdf, i));
            fz_catch(ctx) { fz_rethrow_if(ctx, FZ_ERROR_SYSTEM); fz_ignore_error(ctx); }            /* a page that the tree does not have; it matters only if the plan names it */
            w.nopage++;
        }
        base = pdf_count_pages(ctx, pdf);                         /* where new pages begin: less than n0 when the tree said more than it holds */
        for (i = 0; i < n; i++) if (plan[i].blank || plan[i].src > 0 || w.used[plan[i].page]++) keep_struct = 0;
        if (n != n0) keep_struct = 0;
        memset(w.used, 0, (size_t)n0 * sizeof(int));
        mk_gone_begin(ctx, &w.gone, pdf, w.opage, w.first_dst[0], n0, !keep_struct);
        root = root_of(ctx, pdf);
        if (pdf_is_dict(ctx, pdf_dict_get(ctx, root, PDF_NAME(AcroForm)))) fields = prune_form(ctx, pdf, pdf_dict_get(ctx, root, PDF_NAME(AcroForm)), &w.gone);
        mk_gone_actions(ctx, &w.gone);

        /* 4 the catalog aside; /PageLabels goes now so that appending pages does not shift it (it is rebuilt at the end) */
        stash_take(ctx, root, &w.st);
        pdf_dict_del(ctx, root, PDF_NAME(PageLabels));
        if (w.st.outlines) pdf_dict_del(ctx, root, PDF_NAME(Outlines));          /* MuPDF would prune it wrongly (see restore_outline) */

        /* 5 the pages that are not in the page tree yet go to its end; order[i] is where result page i is before rearranging */
        for (pass = 0; pass < 2; pass++) {                        /* pass 0: pages, pass 1: blank pages (they borrow a neighbour's size) */
            for (i = 0; i < n; i++) {
                const mk_plan_entry *e = &plan[i];
                if (pass == 1 && !e->blank) nb = i;
                if (!!e->blank != pass) continue;
                if (pass == 0) {
                    if (e->src == 0) {
                        if (!w.opage[e->page]) fz_throw(ctx, FZ_ERROR_FORMAT, "cannot find page %d in page tree", e->page + 1);
                        if (w.used[e->page]++ == 0) { w.order[i] = e->page; continue; }
                        w.opage[w.nopage] = add_copy_of_page(ctx, pdf, w.opage[e->page]);
                    } else {
                        if (!w.map[e->src]) w.map[e->src] = pdf_new_graft_map(ctx, pdf);
                        w.opage[w.nopage] = mk_graft_page(ctx, w.map[e->src], pdf, s->sources[e->src]->pdf, e->page);
                        mk_graft_comments(ctx, w.map[e->src], pdf, w.opage[w.nopage], s->sources[e->src]->pdf, e->page, w.first_dst[e->src][e->page] != i);
                        foreign = 1;
                    }
                } else {
                    fz_rect box = e->w > 0 && e->h > 0 ? fz_make_rect(0, 0, e->w, e->h) : fz_make_rect(0, 0, 595, 842);
                    int rot = 0;
                    if (!(e->w > 0 && e->h > 0)) {
                        if (nb < 0) for (nb = i + 1; nb < n && plan[nb].blank; ) nb++;            /* none before it: the next one (and then for every blank page up to there) */
                        if (nb < n) {
                            pdf_obj *pg = w.opage[w.order[nb] < base ? w.order[nb] : w.order[nb] - base + n0];
                            box = pdf_dict_get_inheritable_rect(ctx, pg, PDF_NAME(MediaBox));
                            rot = pdf_dict_get_inheritable_int(ctx, pg, PDF_NAME(Rotate));
                        }
                    }
                    w.opage[w.nopage] = add_blank_page(ctx, pdf, box, rot);
                }
                w.order[i] = base + w.nopage++ - n0;
            }
        }
        for (k = 1; k <= ns; k++) if (w.map[k]) mk_graft_layers(ctx, w.map[k], pdf, s->sources[k]->pdf);          /* 1.1: a layer that is off in its file stays off */

        if (w.st.acroform) set_widget_pages(ctx, w.opage, w.gone.stays, n0);
        explicit_nonascii_dests(ctx, pdf, w.opage, n0, w.st.outlines, w.st.openaction);

        /* 6 MuPDF builds the new page tree and prunes bookmarks, links and named destinations that name removed pages */
        pdf_rearrange_pages(ctx, pdf, n, w.order, PDF_CLEAN_STRUCTURE_DROP);
        w.pref = (pdf_obj **)fz_calloc(ctx, (size_t)n, sizeof(pdf_obj *));
        for (i = 0; i < n; i++) { w.pref[i] = pdf_keep_obj(ctx, pdf_lookup_page_obj(ctx, pdf, i)); w.npref++; }
        xlen = pdf_xref_len(ctx, pdf);
        w.latest = mk_origin_index(ctx, s, xlen);
        for (i = 0; i < n; i++) {                                  /* 1.0.1: where the new pages came from: the save asks whether an error on one of them is old */
            const mk_plan_entry *e = &plan[i];
            if (w.order[i] < base) continue;                       /* the page itself, wherever it stands now */
            if (e->blank) mk_origin_note(ctx, s, w.pref[i], -1, 0, w.latest, xlen);
            else mk_origin_note(ctx, s, w.pref[i], e->src, e->src > 0 ? e->page : pdf_to_num(ctx, w.pref[w.first_dst[0][e->page]]), w.latest, xlen);
        }
        mk_numset_init(ctx, &w.alive, pdf_xref_len(ctx, pdf));
        for (i = 0; i < n; i++) mk_numset_add(ctx, &w.alive, w.pref[i]);

        if (w.st.had_threads) for (i = 0; i < n; i++) pdf_dict_del(ctx, w.pref[i], PDF_NAME(B));      /* beads would keep removed pages reachable */

        /* 7 the catalog back. The structure tree describes pages: it stays only when every page is still there once (a pure
         * reorder or rotation), and then as the original objects (the page objects are the same, so nothing in it changes). */
        root = root_of(ctx, pdf);
        for (i = 0; i < w.st.n; i++) if (!pdf_dict_gets(ctx, root, w.st.item[i].name)) pdf_dict_puts(ctx, root, w.st.item[i].name, w.st.item[i].val);
        if (w.st.names) {
            pdf_obj *nn = pdf_dict_get(ctx, root, PDF_NAME(Names));
            int len = pdf_dict_len(ctx, w.st.names);
            for (i = 0; i < len; i++) {
                pdf_obj *key = pdf_dict_get_key(ctx, w.st.names, i);
                if (key == PDF_NAME(Dests)) continue;              /* rebuilt by MuPDF: only entries that name a retained page */
                if (!nn) nn = pdf_dict_put_dict(ctx, root, PDF_NAME(Names), 4);
                pdf_dict_put(ctx, nn, key, pdf_dict_get_val(ctx, w.st.names, i));
            }
        }
        if (w.st.dests) {                                           /* WP-2.9 (C41): the legacy /Dests dictionary: an entry stays when its page is in the result (the page object
                                                                     * is the same, so a moved page takes its names along), it goes when the page was deleted */
            pdf_obj *nd = NULL;
            int len = pdf_dict_len(ctx, w.st.dests);
            for (i = 0; i < len; i++) {
                pdf_obj *val = pdf_dict_get_val(ctx, w.st.dests, i);
                if (!dest_live(ctx, pdf, val, &w.alive, 0)) continue;
                if (!nd) nd = pdf_dict_put_dict(ctx, root, PDF_NAME(Dests), len);
                pdf_dict_put(ctx, nd, pdf_dict_get_key(ctx, w.st.dests, i), val);
            }
        }
        if (w.st.openaction && dest_live(ctx, pdf, w.st.openaction, &w.alive, 0)) pdf_dict_puts(ctx, root, "OpenAction", w.st.openaction);
        if (keep_struct && w.st.structroot) {
            pdf_dict_put(ctx, root, PDF_NAME(StructTreeRoot), w.st.structroot);
            if (w.st.markinfo) pdf_dict_puts(ctx, root, "MarkInfo", w.st.markinfo);
        }
        if (w.st.acroform && fields > 0) pdf_dict_put(ctx, root, PDF_NAME(AcroForm), w.st.acroform);
        if (w.st.outlines && a->flags != MK_PAGES_BM_NONE) restore_outline(ctx, pdf, w.st.outlines, &w.alive);

        /* 8 bookmarks and links of grafted pages */
        if (a->flags == MK_PAGES_BM_NONE) pdf_dict_del(ctx, root_of(ctx, pdf), PDF_NAME(Outlines));
        else {
            if (a->flags == MK_PAGES_BM_BYFILE && w.used_src[0]) {
                char nm[260];
                int fp = first_used(w.first_dst[0], n0);
                if (s->base_name[0]) snprintf(nm, sizeof nm, "%s", s->base_name); else default_name(nm, sizeof nm, s->path);
                wrap_base_outline(ctx, pdf, nm, fp >= 0 ? w.pref[fp] : NULL);
            }
            for (k = 1; k <= ns; k++)
                if (w.used_src[k]) {
                    int fp = first_used(w.first_dst[k], s->sources[k]->pages);
                    append_source_outline(ctx, pdf, s->sources[k]->pdf, a->flags == MK_PAGES_BM_BYFILE ? s->sources[k]->name : NULL, w.first_dst[k], w.pref, fp >= 0 ? w.pref[fp] : NULL);
                }
        }
        for (i = 0; i < n; i++)
            if (!plan[i].blank && plan[i].src > 0)
                copy_links(ctx, pdf, w.pref[i], s->sources[plan[i].src]->pdf, plan[i].page, w.first_dst[plan[i].src], w.pref);

        /* 9 labels follow their pages, then the rotations */
        if (any_labels) write_labels(ctx, pdf, w.lab_final, n);
        for (i = 0; i < n; i++) {
            int old, nr;
            if (!plan[i].rotate) continue;
            old = pdf_dict_get_int(ctx, w.pref[i], PDF_NAME(Rotate));
            nr = ((old + plan[i].rotate) % 360 + 360) % 360;
            pdf_dict_put_int(ctx, w.pref[i], PDF_NAME(Rotate), nr);
        }

        /* 10 (1.1) what shared resources still hold of the pages that went, and then whatever else leads to them */
        w.partial = (unsigned char *)fz_calloc(ctx, (size_t)n, 1);
        for (k = 1; k <= ns; k++) {
            int part = 0;
            for (i = 0; w.used_src[k] && i < s->sources[k]->pages; i++) part |= w.first_dst[k][i] < 0;
            for (i = 0; part && i < n; i++) if (!plan[i].blank && plan[i].src == k) w.partial[i] = 1;
        }
        mk_gone_resources(ctx, &w.gone, w.pref, w.partial, n);
        if (w.gone.ngone > 0 || foreign) mk_gone_cut(ctx, &w.gone, &w.alive);
    }
    fz_always(ctx) work_drop(ctx, &w, ns);
    fz_catch(ctx) fz_rethrow(ctx);
}

mk_status mk_pages_apply(mk_session *s, const mk_plan_entry *plan, int n, int flags, mk_progress *p)
{
    apply_arg arg;
    int i, n0, identity;
    mk_status st;
    if (!s || !plan || n < 1) return mk_fail(s, MK_E_ARG, "PAGE_RANGE", "The result would have no pages.");
    if ((st = mk_perm_check(s, "pages.apply")) != MK_OK) return st;          /* WP-2.9: before the identity shortcut below, so a restricted file is refused whatever the plan */
    if (n > MK_MAX_PAGES_OUT) return mk_fail(s, MK_E_ARG, "PAGE_RANGE", "The result would have more than %d pages.", MK_MAX_PAGES_OUT);
    if (flags < MK_PAGES_BM_KEEP || flags > MK_PAGES_BM_NONE) return mk_fail(s, MK_E_ARG, "USAGE", "unknown page operation flags %d", flags);
    n0 = mk_page_count(s);
    identity = n == n0;
    for (i = 0; i < n; i++) {
        const mk_plan_entry *e = &plan[i];
        if (e->rotate % 90 != 0) return mk_fail(s, MK_E_ARG, "USAGE", "rotation must be a multiple of 90 degrees (entry %d)", i + 1);
        if (e->blank) { identity = 0; continue; }
        if (e->src < 0 || e->src > s->nsources) return mk_fail(s, MK_E_ARG, "PAGE_RANGE", "entry %d names a file that was not added (source %d)", i + 1, e->src);
        if (e->page < 0 || e->page >= mk_pages_source_pages(s, e->src))
            return mk_fail(s, MK_E_ARG, "PAGE_RANGE", "entry %d names page %d, but source %d has %d pages", i + 1, e->page + 1, e->src, mk_pages_source_pages(s, e->src));
        if (e->src != 0 || e->page != i || e->rotate != 0) identity = 0;
    }
    if (identity && flags == MK_PAGES_BM_KEEP) return MK_OK;               /* nothing to do: no journal entry */
    if (p) { p->progress = 0; p->progress_max = n; if (p->abort) return mk_fail(s, MK_E_CANCELLED, "CANCELLED", "The operation was cancelled."); }
    arg.plan = plan; arg.n = n; arg.flags = flags;
    st = mk_run_op(s, "pages.apply", apply_body, &arg);
    if (st == MK_OK) { mk_mark_all_changed(s); if (p) p->progress = n; }
    return st;
}

/* ================================================================== extract and split */

/* The document as it is now, written into memory inside an operation that is abandoned. garbage 0: nothing is renumbered, so the session goes on as it was; 2: without the objects that nothing
 * leads to, the others in their old order; only for a session that is closed afterwards. hint: about how many bytes it takes. The caller owns *img. */
static mk_status doc_image(mk_session *s, pdf_document *pdf, int encrypt, int garbage, size_t hint, unsigned char **img, size_t *len)
{
    fz_context *ctx = s->ctx;
    unsigned char *copy = NULL;
    size_t n = 0;
    fz_buffer *buf = NULL;
    fz_output *out = NULL;
    int begun = 0, failed = 0;
    fz_var(buf); fz_var(out); fz_var(begun);
    fz_try(ctx) {
        pdf_write_options wo = pdf_default_write_options;
        unsigned char *data;
        wo.do_incremental = 0;
        wo.do_garbage = garbage;
        wo.do_compress = 0;
        wo.do_use_objstms = 0;
        wo.do_clean = 0;
        wo.do_sanitize = 0;
        wo.do_appearance = 0;
        wo.do_encrypt = encrypt;
        pdf_begin_operation(ctx, pdf, "pages.snapshot");
        begun = 1;
        buf = fz_new_buffer(ctx, hint + 4096);
        out = fz_new_output_with_buffer(ctx, buf);
        pdf_write_document(ctx, pdf, out, &wo);
        fz_close_output(ctx, out);
        n = fz_buffer_storage(ctx, buf, &data);
        copy = (unsigned char *)malloc(n + 1);
        if (!copy) fz_throw(ctx, FZ_ERROR_SYSTEM, "out of memory");
        memcpy(copy, data, n);
        copy[n] = 0;
    }
    fz_always(ctx) {
        fz_drop_output(ctx, out);
        fz_drop_buffer(ctx, buf);
        if (begun) { fz_try(ctx) pdf_abandon_operation(ctx, pdf); fz_catch(ctx) failed = 1; }
    }
    fz_catch(ctx) { free(copy); return mk_fail_fz(s, ctx, MK_E_INTERNAL, "INTERNAL", "the current state of the document could not be copied"); }
    if (failed) { free(copy); return mk_fail(s, MK_E_INTERNAL, "INTERNAL", "the snapshot operation could not be closed"); }
    *img = copy;
    *len = n;
    return MK_OK;
}

static unsigned char *bytes_dup(const unsigned char *b, size_t n)
{
    unsigned char *c = (unsigned char *)malloc(n + 1);
    if (c) { memcpy(c, b, n); c[n] = 0; }
    return c;
}

/* The document as it is now (unsaved edits included) as a file image: the bytes it was opened from when nothing changed, else a snapshot. The caller owns *img. */
static mk_status session_image(mk_session *s, unsigned char **img, size_t *len)
{
    *img = NULL;
    *len = 0;
    if (s->streamed || !s->bytes)        /* WP-2.4: a file above MK_MAX_FILE is read in place and never copied into memory (design 4.3) */
        return mk_fail(s, MK_E_UNSUPPORTED, "FILE_TOO_LARGE_TASK", "This task needs the whole file in memory and cannot be done on a file above %u MB. Split the file or shrink it first.", MK_MAX_FILE >> 20);
    if (mk_is_dirty(s)) return doc_image(s, s->pdf, PDF_ENCRYPT_KEEP, 0, s->nbytes, img, len);
    *img = bytes_dup(s->bytes, s->nbytes);
    if (!*img) return mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory");
    *len = s->nbytes;
    return MK_OK;
}

/* A session on a file image (which it takes, also on failure) with nothing but the given pages of it left. A failure is reported in s, whose password the image has. */
static mk_status pages_alone(mk_session *s, unsigned char *img, size_t len, const int *pages, int n, mk_session **out)
{
    mk_session *s2 = NULL;
    mk_plan_entry *plan;
    mk_status st = mk_open_owned(img, len, s->password, NULL, &s2);
    int i;
    *out = NULL;
    if (st != MK_OK) return mk_fail(s, st, "INTERNAL", "the copy of the document could not be opened: %s", mk_last_error(NULL));
    plan = (mk_plan_entry *)calloc((size_t)n, sizeof *plan);
    if (!plan) { mk_close(s2); return mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory"); }
    for (i = 0; i < n; i++) plan[i].page = pages[i];
    st = mk_pages_apply(s2, plan, n, MK_PAGES_BM_KEEP, NULL);
    free(plan);
    if (st != MK_OK) { snprintf(s->err, sizeof s->err, "%s", s2->err); mk_close(s2); return st; }
    *out = s2;
    return MK_OK;
}

static mk_status save_part(mk_session *s, unsigned char *img, size_t len, const int *pages, int n, const char *target_utf8, const mk_save_opts *o, mk_json_out *report)
{
    mk_session *s2 = NULL;
    mk_status st = pages_alone(s, img, len, pages, n, &s2);
    if (st == MK_OK) st = mk_save(s2, target_utf8, o, report, NULL);
    if (st != MK_OK && s2) snprintf(s->err, sizeof s->err, "%s", s2->err);
    mk_close(s2);
    return st;
}

static mk_status part_target(mk_session *s, const char *target_utf8)
{
    if (s->damaged_src && mk_os_same_file(target_utf8, s->damaged_src))
        return mk_fail(s, MK_E_PERMISSION, "DAMAGED_SOURCE", "The source file is damaged and was only partly recovered, so it is not overwritten. "
                       "Save under another file name; the original stays as it is.");
    return MK_OK;
}

static void signed_notice(mk_session *s)
{
    if ((s->signed_known && s->signed_n > 0) || mk_signed_fields(s) > 0) mk_signed_notice_raise();     /* WP-2.9 (C14): the pieces of a signed document hold no valid signature */
}

mk_status mk_pages_extract_plan(mk_session *s, const mk_plan_entry *plan, int n, const char *target_utf8, const mk_save_opts *o, mk_json_out *report)
{
    mk_session *s2 = NULL;
    mk_plan_entry *to = NULL;
    unsigned char *img = NULL;
    size_t len = 0;
    mk_status st;
    int i, count, src, at[MK_MAX_SOURCES + 1] = { 0 };                     /* the place of each attached file among those of the copy: only the ones that are used go along */
    if (!s || !plan || n < 1 || !target_utf8 || !target_utf8[0]) return mk_fail(s, MK_E_ARG, "PAGE_RANGE", "No pages were given to extract.");
    count = mk_page_count(s);
    for (i = 0; i < n; i++) {
        if (plan[i].blank) continue;
        if (plan[i].src < 0 || plan[i].src > s->nsources) return mk_fail(s, MK_E_ARG, "PAGE_RANGE", "source %d was not added", plan[i].src);
        if (plan[i].src > 0) continue;                                       /* mk_pages_apply looks at the page itself */
        if (plan[i].page < 0 || plan[i].page >= count) return mk_fail(s, MK_E_ARG, "PAGE_RANGE", "page %d is outside 1..%d", plan[i].page + 1, count);
    }
    if ((st = part_target(s, target_utf8)) != MK_OK) return st;
    if ((st = session_image(s, &img, &len)) != MK_OK) return st;
    st = mk_open_owned(img, len, s->password, NULL, &s2);                 /* takes img, also on failure */
    if (st != MK_OK) return mk_fail(s, st, "INTERNAL", "the copy of the document could not be opened: %s", mk_last_error(NULL));
    to = (mk_plan_entry *)malloc((size_t)n * sizeof *to);
    if (!to) st = mk_fail(s2, MK_E_INTERNAL, "INTERNAL", "out of memory");
    for (i = 0; i < n && st == MK_OK; i++) {
        to[i] = plan[i];
        src = plan[i].blank ? 0 : plan[i].src;
        if (src > 0 && !at[src]) {
            st = doc_image(s, s->sources[src]->pdf, PDF_ENCRYPT_NONE, 0, 0, &img, &len);
            if (st != MK_OK) { snprintf(s2->err, sizeof s2->err, "%s", s->err); break; }
            st = attach_bytes(s2, img, len, s->sources[src]->name, NULL, &at[src]);
            if (st == MK_OK) mk_pages_source_name(s2, at[src], s->sources[src]->name);
        }
        to[i].src = at[src];
    }
    if (st == MK_OK) st = mk_pages_apply(s2, to, n, MK_PAGES_BM_KEEP, NULL);
    free(to);
    if (st == MK_OK) st = mk_save(s2, target_utf8, o, report, NULL);
    if (st == MK_OK) signed_notice(s);
    else snprintf(s->err, sizeof s->err, "%s", s2->err);
    mk_close(s2);
    return st;
}

mk_status mk_pages_extract_ex(mk_session *s, const int *pages, int n, const char *target_utf8, const mk_save_opts *o, mk_json_out *report)
{
    mk_plan_entry *plan = pages && n > 0 ? (mk_plan_entry *)calloc((size_t)n, sizeof *plan) : NULL;
    mk_status st;
    int i;
    if (pages && n > 0 && !plan) return mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory");
    for (i = 0; plan && i < n; i++) plan[i].page = pages[i];
    st = mk_pages_extract_plan(s, plan, n, target_utf8, o, report);
    free(plan);
    return st;
}

mk_status mk_pages_extract(mk_session *s, const int *pages, int n, const char *target_utf8, const mk_save_opts *o)
{
    return mk_pages_extract_ex(s, pages, n, target_utf8, o, NULL);
}

/* 1.1: a part was made from the whole document each time: a file of 5,000 pages was opened, taken apart and thrown away 5,000 times for single pages. Now a file with many parts is halved first,
 * in memory, and the halves again, until a piece is small enough; the parts are made from these pieces. What a part holds is the same: to leave out the pages of the other half and then
 * those beside the part is to leave out all of them, and the objects that stay keep their order. */
#define PIECE_PARTS 4                        /* so few parts are made from one piece */
#define PIECE_BYTES (64u << 10)              /* and any number from a piece of this size: opening it costs less than halving it */

typedef struct { mk_session *s; const mk_part *part; const mk_save_opts *o; mk_part_done done; void *arg; } splitter;

/* The parts [a, b) from an image whose first page is page `base` of the document. Takes the image. */
static mk_status split_piece(splitter *w, unsigned char *img, size_t len, int base, int a, int b)
{
    mk_session *s = w->s;
    int n = w->part[b - 1].last - base + 1, i, k, *pages = (int *)malloc((size_t)n * sizeof(int));
    mk_status st = MK_OK;
    if (!pages) { free(img); return mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory"); }
    if (b - a <= PIECE_PARTS || len <= PIECE_BYTES) {
        for (k = a; k < b && st == MK_OK; k++) {
            const mk_part *p = &w->part[k];
            mk_json_out rep;
            unsigned char *copy = k + 1 < b ? bytes_dup(img, len) : img;                       /* the last one takes the image itself */
            if (k + 1 == b) img = NULL;
            if (!copy) { st = mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory"); break; }
            for (i = p->first; i <= p->last; i++) pages[i - p->first] = i - base;
            mk_json_init(&rep);
            st = part_target(s, p->target);
            if (st == MK_OK) st = save_part(s, copy, len, pages, p->last - p->first + 1, p->target, w->o, &rep); else free(copy);
            if (st == MK_OK) w->done(w->arg, k, &rep);
            mk_json_free(&rep);
        }
    } else {
        int mid = a + 1, half, half_n;
        while (mid < b - 1 && w->part[mid].first - base < n / 2) mid++;
        for (half = 0; half < 2 && st == MK_OK; half++) {
            int lo = half ? mid : a, hi = half ? b : mid, first = w->part[lo].first;
            mk_session *s2 = NULL;
            unsigned char *copy = half ? img : bytes_dup(img, len), *sub = NULL;
            size_t sublen = 0;
            if (half) img = NULL;
            if (!copy) { st = mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory"); break; }
            half_n = w->part[hi - 1].last - first + 1;
            for (i = 0; i < half_n; i++) pages[i] = first - base + i;
            st = pages_alone(s, copy, len, pages, half_n, &s2);
            if (st == MK_OK && (st = doc_image(s2, s2->pdf, PDF_ENCRYPT_KEEP, 2, 1 << 16, &sub, &sublen)) != MK_OK) snprintf(s->err, sizeof s->err, "%s", s2->err);
            mk_close(s2);
            if (st == MK_OK) st = split_piece(w, sub, sublen, first, lo, hi);
        }
    }
    free(img);
    free(pages);
    return st;
}

/* The parts, which follow one another and hold every page once, each as a file of its own; done is called after each with its number and the save report. */
mk_status mk_pages_split(mk_session *s, const mk_part *part, int nparts, const mk_save_opts *o, mk_part_done done, void *arg)
{
    splitter w;
    unsigned char *img = NULL;
    size_t len = 0;
    mk_status st;
    int k, at = 0;
    if (!s || !part || nparts < 1) return mk_fail(s, MK_E_ARG, "PAGE_RANGE", "No pages were given to extract.");
    for (k = 0; k < nparts; at = part[k++].last + 1)
        if (part[k].first != at || part[k].last < at || part[k].last >= mk_page_count(s) || !part[k].target || !part[k].target[0]) return mk_fail(s, MK_E_ARG, "PAGE_RANGE", "part %d is not in order", k + 1);
    if ((st = session_image(s, &img, &len)) != MK_OK) return st;
    w.s = s; w.part = part; w.o = o; w.done = done; w.arg = arg;
    if (s->repaired) {                                   /* a damaged file: each part from the file itself, as before */
        for (k = 0; k < nparts && st == MK_OK; k++) {
            unsigned char *copy = bytes_dup(img, len);
            if (!copy) { st = mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory"); break; }
            st = split_piece(&w, copy, len, 0, k, k + 1);
        }
        free(img);
    } else st = split_piece(&w, img, len, 0, 0, nparts);
    if (st == MK_OK) signed_notice(s);
    return st;
}

/* First pages (0-based, each once, in outline order) of the bookmarks at the given level (1 = top). Returns the count, at most cap. */
static void outline_walk(fz_context *ctx, pdf_document *pdf, pdf_obj *item, int depth, int level, unsigned char *seen, int pages, mk_objset *met, int *out, int *n, int cap)
{
    for (; item && mk_objset_new_obj(ctx, met, item); item = pdf_dict_get(ctx, item, PDF_NAME(Next))) {
        if (depth == level) {
            pdf_obj *arr = NULL;
            int p = dest_page(ctx, pdf, item_dest(ctx, item), &arr);
            if (p >= 0 && p < pages && !seen[p]) { seen[p] = 1; if (*n < cap) out[(*n)++] = p; }
        } else if (depth < level && depth < 40) outline_walk(ctx, pdf, pdf_dict_get(ctx, item, PDF_NAME(First)), depth + 1, level, seen, pages, met, out, n, cap);
    }
}

int mk_pages_outline_starts(mk_session *s, int level, int *out, int cap)
{
    int n = 0, pages = mk_page_count(s);
    unsigned char *seen = (unsigned char *)calloc((size_t)pages + 1, 1);
    mk_objset met = { NULL, 0 };
    if (!seen) return -1;
    fz_var(met);
    fz_try(s->ctx) {
        pdf_obj *ol = pdf_dict_get(s->ctx, root_of(s->ctx, s->pdf), PDF_NAME(Outlines));
        outline_walk(s->ctx, s->pdf, pdf_dict_get(s->ctx, ol, PDF_NAME(First)), 1, level, seen, pages, &met, out, &n, cap);
    }
    fz_always(s->ctx) mk_objset_drop(s->ctx, &met);
    fz_catch(s->ctx) n = -1;
    free(seen);
    return n;
}

/* ================================================================== WP-1.19: what the organiser window reads (read only; doc thread) */

/* The page of a source (src 0 = the session's own document) as a display list, so the organiser can show a thumbnail of a page that
 * is not in the document yet. The list belongs to the session; release it with mk_display_list_free(). */
mk_status mk_pages_source_display_list(mk_session *s, int src, int page, void **out)
{
    fz_page *pg = NULL;
    fz_display_list *dl = NULL;
    mk_status st = MK_OK;
    if (!s || !out) return MK_E_ARG;
    if (src == 0) return mk_page_display_list(s, page, out);
    *out = NULL;
    if (src < 0 || src > s->nsources) return mk_fail(s, MK_E_ARG, "PAGE_RANGE", "source %d was not added", src);
    if (page < 0 || page >= s->sources[src]->pages) return mk_fail(s, MK_E_ARG, "PAGE_RANGE", "page %d is outside 1..%d of source %d", page + 1, s->sources[src]->pages, src);
    fz_var(pg);
    fz_var(dl);
    fz_try(s->ctx) {
        pg = fz_load_page(s->ctx, s->sources[src]->doc, page);
        dl = mk_new_page_list(s->ctx, pg);
    }
    fz_always(s->ctx) fz_drop_page(s->ctx, pg);
    fz_catch(s->ctx) {
        fz_drop_display_list(s->ctx, dl);
        dl = NULL;
        st = mk_fail_fz(s, s->ctx, MK_E_FORMAT, "DAMAGED", "page could not be read");
    }
    *out = dl;
    return st;
}

mk_status mk_pages_source_box(mk_session *s, int src, int page, mk_rect *out)
{
    fz_page *pg = NULL;
    mk_status st = MK_OK;
    if (!s || !out) return MK_E_ARG;
    if (src == 0) return mk_page_box(s, page, out);
    if (src < 0 || src > s->nsources) return mk_fail(s, MK_E_ARG, "PAGE_RANGE", "source %d was not added", src);
    if (page < 0 || page >= s->sources[src]->pages) return mk_fail(s, MK_E_ARG, "PAGE_RANGE", "page %d is outside 1..%d of source %d", page + 1, s->sources[src]->pages, src);
    fz_var(pg);
    fz_try(s->ctx) {
        fz_rect r;
        pg = fz_load_page(s->ctx, s->sources[src]->doc, page);
        r = fz_bound_page(s->ctx, pg);
        out->x0 = r.x0; out->y0 = r.y0; out->x1 = r.x1; out->y1 = r.y1;
    }
    fz_always(s->ctx) fz_drop_page(s->ctx, pg);
    fz_catch(s->ctx) st = mk_fail_fz(s, s->ctx, MK_E_FORMAT, "DAMAGED", "page could not be loaded");
    return st;
}

/* Drops every attached source (a closed organiser window must not keep their file images). The document itself is untouched. */
void mk_pages_detach_all(mk_session *s)
{
    if (s) mk_pages_free_sources(s);
}
