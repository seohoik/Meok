/* mk_test_robust.c: in-process tests of what keeps one bad file from holding or ending the program (suite "robust", 1.0.3): reads that another thread can stop, engine errors that
 * nothing caught, and the walks over the bookmarks, the page labels and the resource dictionaries of a page. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_priv.h"

/* A growing file text; objects are added in order and numbered from 1, object 1 is the catalog. */
typedef struct { char *p; size_t n, cap; size_t off[6000]; int objs; } file;

static void put(file *f, const char *s)
{
    size_t k = strlen(s);
    if (f->n + k + 1 > f->cap) {
        size_t c = 2 * (f->n + k + 1) + 65536;
        char *q = (char *)realloc(f->p, c);
        if (!q) return;
        f->p = q; f->cap = c;
    }
    memcpy(f->p + f->n, s, k + 1);
    f->n += k;
}

static int obj(file *f, const char *body)
{
    char h[32];
    if (f->objs == 0) put(f, "%PDF-1.7\n");
    f->off[++f->objs] = f->n;
    snprintf(h, sizeof h, "%d 0 obj\n", f->objs);
    put(f, h); put(f, body); put(f, "\nendobj\n");
    return f->objs;
}

static int stream(file *f, const char *dict, const char *data)
{
    char *b = (char *)malloc(strlen(dict) + strlen(data) + 80);
    int n;
    if (!b) return 0;
    sprintf(b, "<< %s /Length %d >>\nstream\n%s\nendstream", dict, (int)strlen(data), data);
    n = obj(f, b);
    free(b);
    return n;
}

static mk_session *finish(mk_test *t, file *f)
{
    char h[64];
    size_t xref = f->n;
    int i;
    mk_session *s = NULL;
    snprintf(h, sizeof h, "xref\n0 %d\n0000000000 65535 f \n", f->objs + 1);
    put(f, h);
    for (i = 1; i <= f->objs; i++) { snprintf(h, sizeof h, "%010lu 00000 n \n", (unsigned long)f->off[i]); put(f, h); }
    snprintf(h, sizeof h, "trailer\n<< /Size %d /Root 1 0 R >>\n", f->objs + 1);
    put(f, h);
    snprintf(h, sizeof h, "startxref\n%lu\n%%%%EOF\n", (unsigned long)xref);
    put(f, h);
    MK_CHECK_INT(t, mk_open_memory(f->p, f->n, NULL, NULL, &s), MK_OK);
    if (s) MK_CHECK_INT(t, s->repaired, 0);
    return s;
}

static file *new_file(void) { return (file *)calloc(1, sizeof(file)); }
static void drop(file *f, mk_session *s) { if (s) mk_close(s); if (f) free(f->p); free(f); }

/* Catalog 1 (with `extra`), pages 2, page objects 3 .. 2 + n without a content of their own. */
static void pages(file *f, const char *extra, int n)
{
    char *b = (char *)malloc(200 + (size_t)n * 12 + strlen(extra));
    int i;
    size_t k;
    if (!b) return;
    sprintf(b, "<< /Type /Catalog /Pages 2 0 R %s >>", extra);
    obj(f, b);
    k = (size_t)sprintf(b, "<< /Type /Pages /Count %d /Kids [", n);
    for (i = 0; i < n; i++) k += (size_t)sprintf(b + k, "%d 0 R ", 3 + i);
    sprintf(b + k, "] >>");
    obj(f, b);
    for (i = 0; i < n; i++) obj(f, "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 100] /Resources << >> >>");
    free(b);
}

/* One page with two lines of text and a bookmark. */
static file *plain(void)
{
    file *f = new_file();
    if (!f) return NULL;
    obj(f, "<< /Type /Catalog /Pages 2 0 R /Outlines << /First 6 0 R /Last 6 0 R /Count 1 >> /PageLabels << /Nums [0 << /S /r >>] >> >>");
    obj(f, "<< /Type /Pages /Count 1 /Kids [3 0 R] >>");
    obj(f, "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 100] /Contents 4 0 R /Resources << /Font << /F 5 0 R >> >> >>");
    stream(f, "", "BT /F 12 Tf 20 60 Td (first line) Tj 0 -20 Td (second line) Tj ET");
    obj(f, "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>");
    obj(f, "<< /Title (start) /Dest [3 0 R /Fit] >>");
    return f;
}

/* ------------------------------------------------------------------ errors that nothing caught */

static void throws(void *arg) { mk_test_uncaught((mk_session *)arg); }
static void counts(void *arg) { ++*(int *)arg; }

typedef struct { mk_session *s; int inner, after; } nest;
static void nested(void *arg) { nest *n = (nest *)arg; n->inner = mk_guarded(throws, n->s); n->after = 1; mk_test_uncaught(n->s); }

/* A change that is cut off in the middle: the operation is open and the page has another box. */
static void half_change(void *arg)
{
    mk_session *s = (mk_session *)arg;
    pdf_begin_operation(s->ctx, s->pdf, "half");
    pdf_dict_put_rect(s->ctx, pdf_lookup_page_obj(s->ctx, s->pdf, 0), PDF_NAME(MediaBox), fz_make_rect(0, 0, 50, 50));
    mk_test_uncaught(s);
}

static int text_len(mk_test *t, mk_session *s, mk_status want)
{
    mk_textpage *x = NULL;
    void *dl = NULL;
    MK_CHECK_INT(t, mk_text_page(s, 0, MK_TEXT_DISPLAYED | MK_TEXT_NO_ALT, &x), want);
    MK_CHECK(t, (x != NULL) == (want == MK_OK));
    if (x) mk_text_free(x);
    MK_CHECK_INT(t, mk_page_display_list(s, 0, &dl), want);
    MK_CHECK(t, (dl != NULL) == (want == MK_OK));
    if (dl) mk_display_list_free(s, dl);
    return 0;
}

static void t_guard(mk_test *t)
{
    file *f = plain();
    mk_session *s = f ? finish(t, f) : NULL;
    int n = 0;
    nest q;
    mk_rect r;
    if (!s) { drop(f, s); return; }
    MK_CHECK_INT(t, mk_guarded(counts, &n), 0);
    MK_CHECK_INT(t, n, 1);
    MK_CHECK_INT(t, mk_guarded(throws, s), 1);
    text_len(t, s, MK_OK);                                   /* the session works on */
    q.s = s; q.inner = q.after = 0;
    MK_CHECK_INT(t, mk_guarded(nested, &q), 1);              /* an inner guard takes its own error and the outer one the next */
    MK_CHECK_INT(t, q.inner, 1);
    MK_CHECK_INT(t, q.after, 1);
    MK_CHECK_INT(t, mk_guarded(half_change, s), 1);
    mk_after_cutoff(s);
    MK_CHECK_INT(t, mk_page_box(s, 0, &r), MK_OK);
    MK_CHECK(t, r.x1 - r.x0 == 200 && r.y1 - r.y0 == 100);
    MK_CHECK_INT(t, mk_is_dirty(s), 0);
    MK_CHECK_INT(t, mk_can_undo(s), 0);
    MK_CHECK_INT(t, mk_saving(), 0);
    text_len(t, s, MK_OK);
    drop(f, s);
}

static void op_box(fz_context *ctx, mk_session *s, void *arg)
{
    pdf_dict_put_rect(ctx, pdf_lookup_page_obj(ctx, s->pdf, 0), PDF_NAME(MediaBox), fz_make_rect(0, 0, 300, 300));
    if (arg) fz_throw(ctx, FZ_ERROR_GENERIC, "test");
}

/* A change that nobody has saved stays unsaved, and can be undone, whatever happens to the work after it. */
static void t_unsaved(mk_test *t)
{
    int how;
    for (how = 0; how < 3; how++) {
        file *f = plain();
        mk_session *s = f ? finish(t, f) : NULL;
        mk_rect r;
        if (!s) { drop(f, s); return; }
        MK_CHECK_INT(t, mk_is_dirty(s), 0);
        MK_CHECK_INT(t, mk_run_op(s, "one", op_box, NULL), MK_OK);
        MK_CHECK_INT(t, mk_is_dirty(s), 1);
        if (how == 0) MK_CHECK(t, mk_run_op(s, "two", op_box, s) != MK_OK);                          /* a change that fails */
        else { MK_CHECK_INT(t, mk_guarded(how == 1 ? half_change : throws, s), 1); mk_after_cutoff(s); }      /* one that is cut off; an error outside of any change */
        MK_CHECK_INT(t, mk_is_dirty(s), 1);
        MK_CHECK_INT(t, mk_can_undo(s), 1);
        MK_CHECK_INT(t, mk_undo(s), MK_OK);
        MK_CHECK_INT(t, mk_page_box(s, 0, &r), MK_OK);
        MK_CHECK(t, r.x1 - r.x0 == 200 && r.y1 - r.y0 == 100);
        MK_CHECK_INT(t, mk_is_dirty(s), 0);
        drop(f, s);
    }
}

/* ------------------------------------------------------------------ a read that is stopped */

static void t_stop(mk_test *t)
{
    file *f = plain();
    mk_session *s = f ? finish(t, f) : NULL;
    mk_render_cookie *c = mk_render_cookie_new();
    mk_outline_item *it = NULL;
    char lab[32];
    int n = 0;
    if (!s || !c) { mk_render_cookie_free(c); drop(f, s); return; }
    mk_stop_use(c);
    MK_CHECK_INT(t, mk_stopped(), 0);
    text_len(t, s, MK_OK);
    mk_render_cookie_abort(c);
    MK_CHECK_INT(t, mk_stopped(), 1);
    text_len(t, s, MK_E_CANCELLED);                          /* nothing, and not a part */
    MK_CHECK_INT(t, mk_outline(s, &it, &n), MK_E_CANCELLED);
    MK_CHECK(t, it == NULL && n == 0);
    MK_CHECK_INT(t, mk_page_labels(s, lab, 1, 32), MK_E_CANCELLED);
    MK_CHECK_STR(t, mk_last_error(s), "CANCELLED: stopped");
    mk_stop_use(NULL);                                       /* what edits and saves is not stopped by the cookie */
    MK_CHECK_INT(t, mk_stopped(), 0);
    text_len(t, s, MK_OK);
    mk_stop_use(c);
    mk_render_cookie_reset(c);
    text_len(t, s, MK_OK);                                   /* and nothing of the stopped reads was kept */
    MK_CHECK_INT(t, mk_outline(s, &it, &n), MK_OK);
    MK_CHECK_INT(t, n, 1);
    if (n == 1) { MK_CHECK_STR(t, it[0].title, "start"); MK_CHECK_INT(t, it[0].page, 1); }
    mk_outline_free(it, n);
    mk_stop_use(NULL);
    mk_render_cookie_free(c);
    drop(f, s);
}

/* ------------------------------------------------------------------ page labels */

static void same_labels(mk_test *t, const char *labels, int n)      /* our reader against the engine's, for every page */
{
    file *f = new_file();
    mk_session *s;
    char *a = (char *)calloc((size_t)n, 32), b[256], one[32];
    int i, bad = 0;
    if (!f || !a) { free(a); drop(f, NULL); return; }
    pages(f, labels, n);
    s = finish(t, f);
    if (s) {
        MK_CHECK_INT(t, mk_page_labels(s, a, n, 32), MK_OK);
        for (i = 0; i < n && bad < 3; i++) {
            pdf_page_label(s->ctx, s->pdf, i, b, sizeof b);
            b[31] = 0;
            if (strcmp(a + 32 * i, b) != 0) { bad++; MK_CHECK_STR(t, a + 32 * i, b); }
        }
        MK_CHECK_INT(t, mk_page_label(s, n / 2, one, 32), MK_OK);
        MK_CHECK_STR(t, one, a + 32 * (n / 2));
        MK_CHECK_INT(t, mk_is_dirty(s), 0);
    }
    free(a);
    drop(f, s);
}

static void t_labels(mk_test *t)
{
    file *f;
    mk_session *s;
    char lab[4 * 32];
    same_labels(t, "/PageLabels << /Nums [0 << /S /r >> 8 << /S /D >> 100 << /S /A /P (App-) >> 130 << /S /a /St 25 >> 160 << /P (cover) >> 170 << /S /R /St 1990 >>] >>", 200);
    same_labels(t, "/PageLabels << /Kids [ << /Limits [0 9] /Nums [0 << /S /r >>] >> << /Limits [10 40] /Kids [ << /Limits [10 40] /Nums [10 << /S /D /St 5 >> 40 << /S /D >>] >> ] >> ] >>", 60);
    same_labels(t, "/PageLabels << /Nums [5 << /S /D >>] >>", 12);                              /* no range for the first pages */
    same_labels(t, "/PageLabels << /Nums [0 << /S /D /St -4 >> 6 null 9 << /S /Q >>] >>", 14);
    same_labels(t, "/PageLabels << /Nums [] >>", 3);
    same_labels(t, "", 3);
    f = new_file();                                                                              /* branches that name each other: the engine never came back */
    if (!f) return;
    obj(f, "<< /Type /Catalog /Pages 2 0 R /PageLabels 7 0 R >>");
    obj(f, "<< /Type /Pages /Count 4 /Kids [3 0 R 4 0 R 5 0 R 6 0 R] >>");
    obj(f, "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 100] >>");
    obj(f, "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 100] >>");
    obj(f, "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 100] >>");
    obj(f, "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 100] >>");
    obj(f, "<< /Kids [8 0 R 8 0 R 7 0 R] >>");
    obj(f, "<< /Kids [7 0 R 9 0 R 8 0 R] >>");
    obj(f, "<< /Nums [0 << /S /r >> 2 << /S /D >>] >>");
    s = finish(t, f);
    if (s) {
        MK_CHECK_INT(t, mk_page_labels(s, lab, 4, 32), MK_OK);
        MK_CHECK_STR(t, lab, "i"); MK_CHECK_STR(t, lab + 32, "ii"); MK_CHECK_STR(t, lab + 64, "1"); MK_CHECK_STR(t, lab + 96, "2");
    }
    drop(f, s);
}

/* ------------------------------------------------------------------ bookmarks */

static void t_outline(mk_test *t)
{
    file *f = new_file();
    mk_session *s;
    mk_outline_item *it = NULL;
    char b[200];
    int n = 0, i;
    if (!f) return;
    /* /Parent, /Prev and /Last are wrong or missing (the engine's reader puts them right and the document counts as changed), the last entry names the first as its next one */
    obj(f, "<< /Type /Catalog /Pages 2 0 R /Outlines << /First 5 0 R /Count 9 >> >>");
    obj(f, "<< /Type /Pages /Count 2 /Kids [3 0 R 4 0 R] >>");
    obj(f, "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 100] >>");
    obj(f, "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 100] >>");
    obj(f, "<< /Title (one) /Next 6 0 R /First 7 0 R /Dest [3 0 R /XYZ 0 0 0] >>");
    obj(f, "<< /Title <FEFFB450> /Parent 3 0 R /Prev 7 0 R /Next 5 0 R /A << /S /GoTo /D [4 0 R /Fit] >> >>");
    obj(f, "<< /Title (below one) /Parent 6 0 R /Dest [99 0 R /Fit] /Next 7 0 R >>");
    s = finish(t, f);
    if (s) {
        MK_CHECK_INT(t, mk_outline(s, &it, &n), MK_OK);
        MK_CHECK_INT(t, n, 3);
        if (n == 3) {
            MK_CHECK_STR(t, it[0].title, "one"); MK_CHECK_INT(t, it[0].level, 0); MK_CHECK_INT(t, it[0].page, 1);
            MK_CHECK_STR(t, it[1].title, "below one"); MK_CHECK_INT(t, it[1].level, 1);
            MK_CHECK_STR(t, it[2].title, "\xeb\x91\x90"); MK_CHECK_INT(t, it[2].level, 0); MK_CHECK_INT(t, it[2].page, 2);
        }
        MK_CHECK_INT(t, pdf_has_unsaved_changes(s->ctx, s->pdf), 0);      /* reading is not changing */
        MK_CHECK_INT(t, mk_is_dirty(s), 0);
        mk_outline_free(it, n);
    }
    drop(f, s);
    f = new_file();                                                       /* 5,000 levels: listed as deep as the sidebar shows them, without a recursion as deep as the file */
    if (!f) return;
    obj(f, "<< /Type /Catalog /Pages 2 0 R /Outlines << /First 4 0 R >> >>");
    obj(f, "<< /Type /Pages /Count 1 /Kids [3 0 R] >>");
    obj(f, "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 100] >>");
    for (i = 0; i < 5000; i++) { snprintf(b, sizeof b, "<< /Title (level) /First %d 0 R /Dest [3 0 R /Fit] >>", i < 4999 ? 5 + i : 3); obj(f, b); }
    s = finish(t, f);
    if (s) {
        MK_CHECK_INT(t, mk_outline(s, &it, &n), MK_OK);
        MK_CHECK_INT(t, n, 32);
        if (n == 32) MK_CHECK_INT(t, it[31].level, 31);
        mk_outline_free(it, n);
    }
    drop(f, s);
}

/* ------------------------------------------------------------------ resource dictionaries */

/* `n` forms share one dictionary that lists all of them, and each has a font of its own there. Every dictionary comes once for each tag; following every form into it again takes n * n * n ... steps. */
static void t_reswalk(mk_test *t)
{
    file *f = new_file();
    mk_session *s;
    char b[4000];
    int i, tag, seen[2] = { 0, 0 }, err = 0;
    size_t k;
    mk_reswalk w;
    if (!f) return;
    obj(f, "<< /Type /Catalog /Pages 2 0 R >>");
    obj(f, "<< /Type /Pages /Count 1 /Kids [3 0 R] >>");
    obj(f, "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 100] /Resources 4 0 R >>");
    k = (size_t)sprintf(b, "<< /XObject << ");
    for (i = 0; i < 60; i++) k += (size_t)sprintf(b + k, "/X%d %d 0 R ", i, 5 + i);
    sprintf(b + k, ">> >>");
    obj(f, b);
    for (i = 0; i < 60; i++) stream(f, i % 2 ? "/Type /XObject /Subtype /Form /BBox [0 0 9 9] /Resources 4 0 R" : "/Type /XObject /Subtype /Form /BBox [0 0 9 9] /Resources << /XObject << /A 6 0 R /B 5 0 R >> >>", "0 0 5 5 re f");
    s = finish(t, f);
    if (!s) { drop(f, s); return; }
    memset(&w, 0, sizeof w);
    fz_try(s->ctx) {
        pdf_obj *page = pdf_lookup_page_obj(s->ctx, s->pdf, 0), *res;
        mk_reswalk_push(s->ctx, &w, page, pdf_dict_get(s->ctx, page, PDF_NAME(Resources)), 0);
        mk_reswalk_push(s->ctx, &w, page, pdf_dict_get(s->ctx, page, PDF_NAME(Resources)), 1);
        while ((res = mk_reswalk_next(s->ctx, &w, &tag, NULL)) != NULL && seen[tag] < 1000) {
            pdf_obj *xo = pdf_dict_get(s->ctx, res, PDF_NAME(XObject));
            seen[tag]++;
            for (i = 0; i < pdf_dict_len(s->ctx, xo); i++) {
                pdf_obj *x = pdf_dict_get_val(s->ctx, xo, i);
                mk_reswalk_push(s->ctx, &w, x, pdf_dict_get(s->ctx, x, PDF_NAME(Resources)), tag);
            }
        }
    }
    fz_always(s->ctx) mk_reswalk_drop(s->ctx, &w);
    fz_catch(s->ctx) err = 1;
    MK_CHECK_INT(t, err, 0);
    MK_CHECK_INT(t, seen[0], 31);                            /* the shared one and the 30 that belong to one form each */
    MK_CHECK_INT(t, seen[1], 31);
    drop(f, s);
}

const mk_test_case mk_tests_robust[] = {
    { "robust.guard", t_guard },
    { "robust.unsaved", t_unsaved },
    { "robust.stop", t_stop },
    { "robust.labels", t_labels },
    { "robust.outline", t_outline },
    { "robust.reswalk", t_reswalk },
    { NULL, NULL }
};
