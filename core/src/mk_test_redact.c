/* mk_test_redact.c: in-process tests of the redaction engine (suite "redact", WP-1.6, design 5.4, 8.1 layer L1).
 * Snapping and mark geometry are pinned with Helvetica metrics (the base 14 font: 556/1000 em for a digit, 12 pt, so a digit is 6.672 pt wide);
 * the apply tests build a small document in memory (text, a note under the mark, a note and a link elsewhere, and every kind of data that the
 * mandatory clean-up must remove) and prove the effect, the undo and the errors. The corpus-based T-RED tests are in tests/suites/t_red.py. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_priv.h"
#include "mk_text.h"
#include "mk_verify.h"

#define NEAR(x, y, tol) (fabsf((float)(x) - (float)(y)) < (tol))

/* objs[i] is the body of object i + 1. */
static size_t build_doc(char *buf, size_t cap, const char *const *objs, int n)
{
    size_t len = 0, xref, off[24];
    int i;
    len += (size_t)snprintf(buf + len, cap - len, "%%PDF-1.7\n");
    for (i = 0; i < n; i++) { off[i] = len; len += (size_t)snprintf(buf + len, cap - len, "%d 0 obj\n%s\nendobj\n", i + 1, objs[i]); }
    xref = len;
    len += (size_t)snprintf(buf + len, cap - len, "xref\n0 %d\n0000000000 65535 f \n", n + 1);
    for (i = 0; i < n; i++) len += (size_t)snprintf(buf + len, cap - len, "%010lu 00000 n \n", (unsigned long)off[i]);
    len += (size_t)snprintf(buf + len, cap - len, "trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%lu\n%%%%EOF\n", n + 1, (unsigned long)xref);
    return len;
}

/* "<< /Length N extra >> stream ... endstream" into out. */
static const char *stream_obj(char *out, size_t cap, const char *extra, const char *content)
{
    snprintf(out, cap, "<< /Length %d %s>>\nstream\n%s\nendstream", (int)strlen(content) + 1, extra, content);
    return out;
}

/* "Tel 010-1234-5678 end" at (20, 150) and "Second line text" 20 pt below; "5678" spans x 94.7 to 121.4. A note under it, a link and a note elsewhere. */
static mk_session *open_doc(mk_test *t, int with_keys)
{
    char c4[512], c9[128], c11[128];
    const char *objs[11] = {
        "<< /Type /Catalog /Pages 2 0 R /StructTreeRoot 10 0 R /MarkInfo << /Marked true >> /PieceInfo << /Meok << /LastModified (D:20260101000000Z) >> >> >>",
        "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
        ("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 200] /Resources << /Font << /F1 5 0 R >> >> /Contents 4 0 R /Annots [6 0 R 7 0 R 8 0 R] "
         "/Thumb 9 0 R /PieceInfo << /X 1 >> /LastModified (D:20260101000000Z) /StructParents 0 /Metadata 11 0 R >>"),
        NULL,
        "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>",
        "<< /Type /Annot /Subtype /Text /Rect [100 148 120 168] /Contents (under the mark) >>",
        "<< /Type /Annot /Subtype /Link /Rect [200 100 260 120] /A << /S /URI /URI (https://example.invalid/) >> >>",
        "<< /Type /Annot /Subtype /Text /Rect [250 20 270 40] /Contents (elsewhere) >>",
        NULL,
        "<< /Type /StructTreeRoot >>",
        NULL,
    };
    char pdf[8192];
    size_t n;
    mk_session *s = NULL;
    (void)with_keys;
    objs[3] = stream_obj(c4, sizeof c4, "", "BT /F1 12 Tf 20 150 Td (Tel 010-1234-5678 end) Tj 0 -20 Td (Second line text) Tj ET\nBT /F1 12 Tf 20 60 Td (Last line) Tj ET");
    objs[8] = stream_obj(c9, sizeof c9, "", "abc");
    objs[10] = stream_obj(c11, sizeof c11, "/Type /Metadata /Subtype /XML ", "xyz");
    n = build_doc(pdf, sizeof pdf, objs, 11);
    MK_CHECK_INT(t, mk_open_memory(pdf, n, NULL, NULL, &s), MK_OK);
    return s;
}

static int count_find(mk_session *s, const char *needle)
{
    mk_hit *h = (mk_hit *)calloc(32, sizeof *h);
    int n = 0;
    mk_status st;
    if (!h) return -1;
    st = mk_text_find(s, needle, 0, 0, h, 32, &n, NULL);
    mk_text_hits_free(h, n);
    free(h);
    return st == MK_OK ? n : -1;
}

/* One hit of `needle` as a mark (the quads are malloc'd: free hits' arrays with mk_text_hits_free). */
static int mark_of(mk_session *s, const char *needle, mk_hit *h, mk_mark *m)
{
    int n = 0;
    if (mk_text_find(s, needle, 0, 0, h, 1, &n, NULL) != MK_OK || n < 1) return -1;
    memset(m, 0, sizeof *m);
    m->page = h->page; m->n_quads = h->n_quads; m->quads = h->quads; m->source_hit = 0;
    return 0;
}

static mk_jv *parse_result(mk_test *t, mk_json_out *j)
{
    char err[120];
    mk_jv *v = mk_json_parse(mk_json_cstr(j), strlen(mk_json_cstr(j)), err, sizeof err);
    MK_CHECK(t, v != NULL);
    return v;
}

static int ji(const mk_jv *v, const char *a) { const mk_jv *e = mk_jv_get(v, a); return e ? (int)mk_jv_num(e) : -999; }

static int has_key(mk_session *s, pdf_obj *o, const char *k)
{
    int r = 0;
    fz_try(s->ctx) r = pdf_dict_gets(s->ctx, o, k) != NULL;
    fz_catch(s->ctx) r = -1;
    return r;
}

static int annot_count(mk_session *s, int page, const char *sub)
{
    int c = 0;
    fz_try(s->ctx) {
        pdf_obj *arr = pdf_dict_get(s->ctx, pdf_lookup_page_obj(s->ctx, s->pdf, page), PDF_NAME(Annots));
        int i, n = pdf_array_len(s->ctx, arr);
        for (i = 0; i < n; i++) { const char *st = pdf_dict_get_name(s->ctx, pdf_array_get(s->ctx, arr, i), PDF_NAME(Subtype)); if (st && strcmp(st, sub) == 0) c++; }
    }
    fz_catch(s->ctx) c = -1;
    return c;
}

/* ------------------------------------------------------------------ snapping and mark geometry (T-RED-17) */

static void t_snap(mk_test *t)
{
    mk_session *s = open_doc(t, 1);
    mk_quad q[16];
    mk_rect r;
    int n = 0;
    if (!s) return;
    /* a digit is 6.672 pt wide: '5' 94.7 to 101.37, '6' to 108.04, '7' to 114.71, '8' to 121.38 */
    r.x0 = 101.0f; r.y0 = 40; r.x1 = 108.2f; r.y1 = 54;                       /* clips 0.37 pt of the '5' (5.5 %) and 0.16 pt of the '7' (2.4 %) */
    MK_CHECK_INT(t, mk_redact_snap(s, 0, r, q, 16, &n), MK_OK);
    MK_CHECK_INT(t, n, 2);
    MK_CHECK(t, NEAR(q[0].ulx, 101.0f, 0.001f) && NEAR(q[0].urx, 108.2f, 0.001f));                               /* the user's rectangle stays, for images and OCR */
    MK_CHECK(t, NEAR(q[1].ulx, 94.70f, 0.1f) && NEAR(q[1].urx, 114.71f, 0.1f));                                   /* 5, 6 and 7 whole: one quad for the run */
    r.x0 = 101.37f; r.x1 = 108.04f;                                            /* exactly the '6': the neighbours share an edge and are not taken */
    MK_CHECK_INT(t, mk_redact_snap(s, 0, r, q, 16, &n), MK_OK);
    MK_CHECK_INT(t, n, 2);
    MK_CHECK(t, NEAR(q[1].ulx, 101.37f, 0.1f) && NEAR(q[1].urx, 108.04f, 0.1f));
    r.x0 = 20; r.x1 = 90; r.y0 = 40; r.y1 = 76;                                 /* both lines: one quad per row */
    MK_CHECK_INT(t, mk_redact_snap(s, 0, r, q, 16, &n), MK_OK);
    MK_CHECK_INT(t, n, 3);
    MK_CHECK(t, !NEAR(q[1].uly, q[2].uly, 1.0f));
    r.x0 = 20; r.x1 = 90; r.y0 = 41; r.y1 = 60;                                 /* 1.1: the upper line and the top edge of the boxes of the lower one, above its letters: the lower line stays */
    MK_CHECK_INT(t, mk_redact_snap(s, 0, r, q, 16, &n), MK_OK);
    MK_CHECK_INT(t, n, 2);
    r.x0 = 200; r.x1 = 250; r.y0 = 150; r.y1 = 190;                             /* no text there: the rectangle alone */
    MK_CHECK_INT(t, mk_redact_snap(s, 0, r, q, 16, &n), MK_OK);
    MK_CHECK_INT(t, n, 1);
    r.x0 = 20; r.x1 = 90; r.y0 = 40; r.y1 = 76;
    MK_CHECK_INT(t, mk_redact_snap(s, 0, r, q, 2, &n), MK_E_ARG);              /* too small a buffer is an error, never a silent cut */
    MK_CHECK(t, strncmp(mk_last_error(s), "SNAP_OVERFLOW", 13) == 0);
    MK_CHECK_INT(t, mk_redact_snap(s, 5, r, q, 16, &n), MK_E_ARG);
    mk_close(s);
}

/* ------------------------------------------------------------------ apply, clean-up, undo (T-RED-16) */

static void t_apply(mk_test *t)
{
    mk_session *s = open_doc(t, 1);
    mk_hit h;
    mk_mark m;
    mk_json_out res;
    mk_jv *v;
    pdf_obj *po;
    const mk_jv *rem, *cl;
    if (!s) return;
    memset(&h, 0, sizeof h);
    MK_CHECK_INT(t, count_find(s, "5678"), 1);
    MK_CHECK_INT(t, mark_of(s, "5678", &h, &m), 0);
    mk_json_init(&res);
    MK_CHECK_INT(t, mk_redact_apply_ex(s, &m, 1, NULL, &res, NULL), MK_OK);
    v = parse_result(t, &res);
    if (v) {
        rem = mk_jv_get(v, "removed"); cl = mk_jv_get(v, "cleanup");
        MK_CHECK_INT(t, ji(v, "marks"), 1);
        MK_CHECK_INT(t, ji(v, "annots_created"), 1);
        MK_CHECK_INT(t, ji(v, "passes"), 1);
        MK_CHECK_INT(t, ji(rem, "annotations"), 1);                                  /* the note under the mark */
        MK_CHECK_INT(t, ji(rem, "links"), 0);
        MK_CHECK_INT(t, ji(cl, "thumbnails"), 1);
        MK_CHECK_INT(t, ji(cl, "page_metadata"), 1);
        MK_CHECK_INT(t, ji(cl, "last_modified"), 1);
        MK_CHECK_INT(t, ji(cl, "struct_parents"), 1);
        MK_CHECK_INT(t, ji(cl, "piece_info"), 2);                                    /* catalogue and page */
        MK_CHECK(t, mk_jv_bool(mk_jv_get(cl, "structure_tree")) && mk_jv_bool(mk_jv_get(cl, "mark_info")));
        mk_jv_free(v);
    }
    mk_json_free(&res);
    MK_CHECK_INT(t, count_find(s, "5678"), 0);                                     /* the glyphs are gone from the content, not hidden */
    MK_CHECK_INT(t, count_find(s, "Tel 010-1234"), 1);
    MK_CHECK_INT(t, count_find(s, "Second line text"), 1);
    MK_CHECK_INT(t, annot_count(s, 0, "Text"), 1);                                  /* only the note elsewhere */
    MK_CHECK_INT(t, annot_count(s, 0, "Link"), 1);                                  /* the link elsewhere is untouched */
    po = pdf_lookup_page_obj(s->ctx, s->pdf, 0);
    MK_CHECK_INT(t, has_key(s, po, "Thumb"), 0);
    MK_CHECK_INT(t, has_key(s, po, "Metadata"), 0);
    MK_CHECK_INT(t, has_key(s, po, "PieceInfo"), 0);
    MK_CHECK_INT(t, has_key(s, po, "LastModified"), 0);
    MK_CHECK_INT(t, has_key(s, po, "StructParents"), 0);
    MK_CHECK_INT(t, has_key(s, pdf_dict_get(s->ctx, pdf_trailer(s->ctx, s->pdf), PDF_NAME(Root)), "StructTreeRoot"), 0);
    MK_CHECK_INT(t, has_key(s, pdf_dict_get(s->ctx, pdf_trailer(s->ctx, s->pdf), PDF_NAME(Root)), "PieceInfo"), 0);
    MK_CHECK(t, mk_can_undo(s));
    MK_CHECK_STR(t, mk_undo_title(s), "redact");                                    /* one operation: one undo step */
    MK_CHECK_INT(t, mk_undo(s), MK_OK);
    MK_CHECK_INT(t, count_find(s, "5678"), 1);                                     /* undo before the save restores the text ... */
    MK_CHECK_INT(t, annot_count(s, 0, "Text"), 2);                                  /* ... the note ... */
    po = pdf_lookup_page_obj(s->ctx, s->pdf, 0);
    MK_CHECK_INT(t, has_key(s, po, "Thumb"), 1);                                    /* ... and everything the clean-up took */
    MK_CHECK_INT(t, has_key(s, po, "Metadata"), 1);
    MK_CHECK_INT(t, has_key(s, pdf_dict_get(s->ctx, pdf_trailer(s->ctx, s->pdf), PDF_NAME(Root)), "StructTreeRoot"), 1);
    MK_CHECK(t, !mk_can_undo(s));
    mk_text_hits_free(&h, 1);
    mk_close(s);
}

/* ------------------------------------------------------------------ invisible text, the rasterise fallback, errors */

static void t_invisible_and_raster(mk_test *t)
{
    char c4[256], pdf[4096];
    const char *objs[5] = {
        "<< /Type /Catalog /Pages 2 0 R >>",
        "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
        "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 200] /Resources << /Font << /F1 5 0 R >> >> /Contents 4 0 R /Rotate 90 >>",
        NULL,
        "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>",
    };
    size_t n;
    objs[3] = stream_obj(c4, sizeof c4, "", "BT /F1 12 Tf 20 150 Td (Visible word) Tj ET\nBT /F1 12 Tf 3 Tr 20 100 Td (SECRET0123) Tj ET");
    n = build_doc(pdf, sizeof pdf, objs, 5);
    mk_session *s = NULL;
    mk_hit hv, hi;
    mk_mark m;
    mk_json_out res;
    mk_jv *v;
    float hvis = 0, hinv = 0;
    memset(&hv, 0, sizeof hv); memset(&hi, 0, sizeof hi);
    MK_CHECK_INT(t, mk_open_memory(pdf, n, NULL, NULL, &s), MK_OK);
    if (!s) return;
    MK_CHECK_INT(t, mark_of(s, "Visible", &hv, &m), 0);
    hvis = hv.quads[0].lly - hv.quads[0].uly;
    hvis = fabsf(hv.quads[0].lly - hv.quads[0].uly) + fabsf(hv.quads[0].llx - hv.quads[0].ulx);        /* the page is turned: the height runs along x */
    mk_json_init(&res);
    MK_CHECK_INT(t, mk_redact_apply_ex(s, &m, 1, NULL, &res, NULL), MK_OK);
    v = parse_result(t, &res);
    if (v) {
        const mk_jv *q = mk_jv_at(mk_jv_get(mk_jv_at(mk_jv_get(v, "marks_detail"), 0), "quads"), 0);
        float a[8];
        int i;
        for (i = 0; i < 8; i++) a[i] = (float)mk_jv_num(mk_jv_at(q, (size_t)i));
        MK_CHECK(t, NEAR(fabsf(a[5] - a[1]) + fabsf(a[4] - a[0]), hvis, 0.01f));           /* visible text: the box is not padded */
        mk_jv_free(v);
    }
    mk_json_free(&res);
    MK_CHECK_INT(t, mk_undo(s), MK_OK);
    MK_CHECK_INT(t, mark_of(s, "SECRET0123", &hi, &m), 0);
    MK_CHECK(t, (hi.flags & MK_HIT_INVISIBLE_TEXT) != 0);
    hinv = fabsf(hi.quads[0].lly - hi.quads[0].uly) + fabsf(hi.quads[0].llx - hi.quads[0].ulx);
    mk_json_init(&res);
    MK_CHECK_INT(t, mk_redact_apply_ex(s, &m, 1, NULL, &res, NULL), MK_OK);
    v = parse_result(t, &res);
    if (v) {
        const mk_jv *q = mk_jv_at(mk_jv_get(mk_jv_at(mk_jv_get(v, "marks_detail"), 0), "quads"), 0);
        float a[8];
        int i;
        for (i = 0; i < 8; i++) a[i] = (float)mk_jv_num(mk_jv_at(q, (size_t)i));
        MK_CHECK(t, NEAR(fabsf(a[5] - a[1]) + fabsf(a[4] - a[0]), hinv * 1.3f, 0.02f));    /* invisible text: 15 % of the height on each side (5.4.1) */
        mk_jv_free(v);
    }
    mk_json_free(&res);
    MK_CHECK_INT(t, count_find(s, "SECRET0123"), 0);                                  /* the invisible text itself is removed, not only covered */
    MK_CHECK_INT(t, mk_undo(s), MK_OK);
    MK_CHECK_INT(t, count_find(s, "SECRET0123"), 1);

    /* rasterise: the page becomes one picture of the displayed size, no text, no annotations; undo brings it back */
    {
        mk_mark rm;
        mk_rect box;
        pdf_obj *po;
        memset(&rm, 0, sizeof rm);
        rm.page = 0; rm.rasterise = 1; rm.source_hit = -1;
        mk_json_init(&res);
        MK_CHECK_INT(t, mk_redact_apply_ex(s, &rm, 1, NULL, &res, NULL), MK_OK);
        v = parse_result(t, &res);
        if (v) { MK_CHECK_INT(t, (int)mk_jv_size(mk_jv_get(v, "rasterised")), 1); mk_jv_free(v); }
        mk_json_free(&res);
        MK_CHECK_INT(t, count_find(s, "Visible"), 0);
        MK_CHECK_INT(t, count_find(s, "SECRET0123"), 0);
        MK_CHECK_INT(t, mk_page_box(s, 0, &box), MK_OK);
        MK_CHECK(t, NEAR(box.x1 - box.x0, 200, 0.01f) && NEAR(box.y1 - box.y0, 300, 0.01f));      /* displayed size: the 300 x 200 page turned by 90 */
        po = pdf_lookup_page_obj(s->ctx, s->pdf, 0);
        MK_CHECK_INT(t, pdf_dict_get_int(s->ctx, po, PDF_NAME(Rotate)), 0);
        MK_CHECK_INT(t, pdf_dict_len(s->ctx, pdf_dict_getp(s->ctx, po, "Resources/XObject")), 1);
        MK_CHECK_INT(t, pdf_dict_len(s->ctx, pdf_dict_getp(s->ctx, po, "Resources/Font")), 0);
        MK_CHECK_INT(t, mk_undo(s), MK_OK);
        MK_CHECK_INT(t, count_find(s, "Visible"), 1);
    }
    mk_text_hits_free(&hv, 1);
    mk_text_hits_free(&hi, 1);
    mk_close(s);
}

static void t_errors(mk_test *t)
{
    mk_session *s = open_doc(t, 1);
    mk_mark m;
    mk_quad q;
    if (!s) return;
    q.ulx = 0; q.uly = 0; q.urx = 10; q.ury = 0; q.llx = 0; q.lly = 10; q.lrx = 10; q.lry = 10;
    memset(&m, 0, sizeof m);
    m.page = 7; m.n_quads = 1; m.quads = &q; m.source_hit = 0;
    MK_CHECK_INT(t, mk_redact_apply(s, &m, 1, NULL, NULL, NULL), MK_E_ARG);              /* a page that does not exist */
    MK_CHECK(t, strncmp(mk_last_error(s), "PAGE_RANGE", 10) == 0);
    m.page = 0; m.n_quads = 0;
    MK_CHECK_INT(t, mk_redact_apply(s, &m, 1, NULL, NULL, NULL), MK_E_ARG);              /* a mark with no area */
    MK_CHECK_INT(t, mk_redact_apply(s, &m, 0, NULL, NULL, NULL), MK_E_ARG);              /* no marks */
    m.n_quads = 1;
    {
        mk_sanitize_opts bad;
        mk_sanitize_opts_init(&bad, MK_SAN_SHARE);
        bad.n_targets = 2;                                                               /* targets promised and not given */
        MK_CHECK_INT(t, mk_redact_apply(s, &m, 1, &bad, NULL, NULL), MK_E_ARG);
        MK_CHECK(t, strncmp(mk_last_error(s), "USAGE", 5) == 0);
    }
    MK_CHECK(t, !mk_can_undo(s));                                                       /* a refused call changes nothing and leaves nothing to undo */
    MK_CHECK_INT(t, count_find(s, "5678"), 1);
    mk_close(s);
}

/* ------------------------------------------------------------------ 1.0.1: what a mark removes must be gone from the file, not only from the page */

typedef struct { mk_session *s; unsigned char *seen; int n; const char *needle; int hits; } reach;

/* Every object that the trailer still reaches is what a save writes: strings, names and decoded streams are searched, as someone who opens the file with a tool would. */
static void reach_obj(reach *r, pdf_obj *o, int depth)
{
    fz_context *ctx = r->s->ctx;
    int i, num = pdf_to_num(ctx, o);
    if (!o || depth > 200) return;
    if (num > 0) {
        if (num >= r->n || r->seen[num]) return;
        r->seen[num] = 1;
        if (pdf_is_stream(ctx, o)) {
            fz_buffer *b = pdf_load_stream(ctx, o);
            unsigned char *d = NULL;
            size_t len = fz_buffer_storage(ctx, b, &d), k, nl = strlen(r->needle);
            for (k = 0; k + nl <= len; k++) if (memcmp(d + k, r->needle, nl) == 0) { r->hits++; break; }
            fz_drop_buffer(ctx, b);
        }
    }
    if (pdf_is_string(ctx, o)) { if (strstr(pdf_to_text_string(ctx, o), r->needle)) r->hits++; }
    else if (pdf_is_name(ctx, o)) { if (strstr(pdf_to_name(ctx, o), r->needle)) r->hits++; }
    else if (pdf_is_dict(ctx, o)) { for (i = 0; i < pdf_dict_len(ctx, o); i++) reach_obj(r, pdf_dict_get_val(ctx, o, i), depth + 1); }
    else if (pdf_is_array(ctx, o)) { for (i = 0; i < pdf_array_len(ctx, o); i++) reach_obj(r, pdf_array_get(ctx, o, i), depth + 1); }
}

static int in_file(mk_session *s, const char *needle)
{
    reach r;
    memset(&r, 0, sizeof r);
    r.s = s; r.needle = needle;
    r.n = pdf_xref_len(s->ctx, s->pdf);
    r.seen = (unsigned char *)calloc((size_t)r.n + 1, 1);
    if (!r.seen) return -1;
    fz_try(s->ctx) reach_obj(&r, pdf_trailer(s->ctx, s->pdf), 0);
    fz_catch(s->ctx) r.hits = -1;
    free(r.seen);
    return r.hits;
}

/* Page 1 (300 x 200), top left coordinates of the widgets: ssn 20..180 x 20..40, name 20..180 x 60..80, memo 20..180 x 100..120, choice 200..220 x 20..40 and 240..260 x 20..40.
 * The value sits in the field, the widget is its kid (as many form tools write it). name is also on page 2; memo has a second, hidden widget there; "stray" has no widget at all. */
static size_t form_doc(char *pdf, size_t cap)
{
    static char ap[256], xfa[256];
    const char *objs[22] = {
        "<< /Type /Catalog /Pages 2 0 R /AcroForm 5 0 R >>",
        "<< /Type /Pages /Count 2 /Kids [3 0 R 4 0 R] >>",
        "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 200] /Annots [7 0 R 9 0 R 12 0 R 16 0 R 17 0 R] >>",
        "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 200] /Annots [10 0 R 13 0 R 14 0 R] >>",
        "<< /Fields [6 0 R 8 0 R 11 0 R 14 0 R 15 0 R 18 0 R] /CO [6 0 R 14 0 R] /DA (/Helv 0 Tf) /DR << /Font << /Helv 19 0 R >> >> /XFA 20 0 R >>",
        "<< /FT /Tx /T (ssn) /V (900101-1234568) /DV (900101-1234568) /Kids [7 0 R] >>",
        "<< /Type /Annot /Subtype /Widget /Parent 6 0 R /Rect [20 160 180 180] /F 4 /AP << /N 21 0 R >> >>",
        "<< /FT /Tx /T (name) /V (SHOWNTWICE) /Kids [9 0 R 10 0 R] >>",
        "<< /Type /Annot /Subtype /Widget /Parent 8 0 R /Rect [20 120 180 140] /F 4 >>",
        "<< /Type /Annot /Subtype /Widget /Parent 8 0 R /Rect [20 120 180 140] /F 4 >>",
        "<< /FT /Tx /T (memo) /V (HIDDENTWIN) /Kids [12 0 R 13 0 R] >>",
        "<< /Type /Annot /Subtype /Widget /Parent 11 0 R /Rect [20 80 180 100] /F 4 >>",
        "<< /Type /Annot /Subtype /Widget /Parent 11 0 R /Rect [20 80 180 100] /F 2 >>",
        "<< /Type /Annot /Subtype /Widget /FT /Tx /T (other) /V (LEFTALONE) /Rect [20 20 180 40] /F 4 >>",
        "<< /FT /Btn /Ff 49152 /T (choice) /V /PICKEDONE /Kids [16 0 R 17 0 R] >>",
        "<< /Type /Annot /Subtype /Widget /Parent 15 0 R /Rect [200 160 220 180] /F 4 /AS /PICKEDONE >>",
        "<< /Type /Annot /Subtype /Widget /Parent 15 0 R /Rect [240 160 260 180] /F 4 /AS /Off >>",
        "<< /FT /Tx /T (stray) /V (NEVERSHOWN) >>",
        "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>",
        NULL,
        NULL,
        "<< >>",
    };
    objs[19] = stream_obj(xfa, sizeof xfa, "", "<xdp><ssn>900101-1234568</ssn></xdp>");
    objs[20] = stream_obj(ap, sizeof ap, "/Type /XObject /Subtype /Form /BBox [0 0 160 20] /Resources << /Font << /Helv 19 0 R >> >> ", "BT /Helv 12 Tf 2 5 Td (900101-1234568) Tj ET");
    return build_doc(pdf, cap, objs, 22);
}

static mk_session *open_form(mk_test *t)
{
    static char pdf[8192];
    mk_session *s = NULL;
    MK_CHECK_INT(t, mk_open_memory(pdf, form_doc(pdf, sizeof pdf), NULL, NULL, &s), MK_OK);
    return s;
}

static mk_mark area(mk_quad *q, float x0, float y0, float x1, float y1)
{
    mk_mark m;
    q->ulx = x0; q->uly = y0; q->urx = x1; q->ury = y0; q->llx = x0; q->lly = y1; q->lrx = x1; q->lry = y1;
    memset(&m, 0, sizeof m);
    m.page = 0; m.n_quads = 1; m.quads = q; m.source_hit = -1;
    return m;
}

static int warned_pages(const mk_jv *v, const char *code)            /* how many pages the warning `code` names; 0: no such warning */
{
    const mk_jv *w = v ? mk_jv_get(v, "warnings") : NULL;
    size_t i;
    for (i = 0; w && i < mk_jv_size(w); i++) {
        const mk_jv *e = mk_jv_at(w, i), *c = mk_jv_get(e, "code");
        if (c && mk_jv_str(c) && strcmp(mk_jv_str(c), code) == 0) return (int)mk_jv_size(mk_jv_get(e, "pages"));
    }
    return 0;
}

/* A mark over a widget: the value goes with it. */
static void t_form_area(mk_test *t)
{
    mk_session *s = open_form(t);
    mk_quad q[4];
    mk_mark m[4];
    mk_json_out res;
    mk_jv *v;
    if (!s) return;
    MK_CHECK(t, in_file(s, "900101-1234568") >= 4);                                    /* value, default value, appearance, XFA copy */
    m[0] = area(&q[0], 30, 22, 170, 38);                                             /* ssn */
    mk_json_init(&res);
    MK_CHECK_INT(t, mk_redact_apply_ex(s, m, 1, NULL, &res, NULL), MK_OK);
    v = parse_result(t, &res);
    if (v) { MK_CHECK_INT(t, ji(mk_jv_get(v, "removed"), "widgets"), 1); MK_CHECK_INT(t, warned_pages(v, "FORM_VALUE_SHARED"), 0); mk_jv_free(v); }
    mk_json_free(&res);
    MK_CHECK_INT(t, in_file(s, "900101-1234568"), 0);
    MK_CHECK_INT(t, in_file(s, "NEVERSHOWN"), 0);                                       /* a value that no page shows goes with the mandatory clean-up */
    MK_CHECK(t, in_file(s, "LEFTALONE") > 0);                                           /* the fields that were not marked keep their values */
    MK_CHECK(t, in_file(s, "SHOWNTWICE") > 0);
    MK_CHECK(t, in_file(s, "HIDDENTWIN") > 0);
    MK_CHECK_INT(t, annot_count(s, 0, "Widget"), 4);
    MK_CHECK_INT(t, annot_count(s, 1, "Widget"), 3);
    MK_CHECK_INT(t, mk_undo(s), MK_OK);
    MK_CHECK(t, in_file(s, "900101-1234568") >= 4);                                    /* one operation: undo brings all of it back */
    MK_CHECK(t, in_file(s, "NEVERSHOWN") > 0);
    MK_CHECK_INT(t, annot_count(s, 0, "Widget"), 5);
    mk_close(s);
}

/* One value, several widgets: a visible one elsewhere keeps the value and is reported; hidden ones do not keep it; a button keeps nothing that no button shows. */
static void t_form_twins(mk_test *t)
{
    mk_session *s = open_form(t);
    mk_quad q[4];
    mk_mark m[4];
    mk_json_out res;
    mk_jv *v;
    if (!s) return;
    m[0] = area(&q[0], 30, 62, 170, 78);                                             /* name: also shown on page 2 */
    m[1] = area(&q[1], 30, 102, 170, 118);                                           /* memo: the other widget is hidden */
    m[2] = area(&q[2], 202, 22, 218, 38);                                            /* choice: the button that is on */
    mk_json_init(&res);
    MK_CHECK_INT(t, mk_redact_apply_ex(s, m, 3, NULL, &res, NULL), MK_OK);
    v = parse_result(t, &res);
    if (v) {
        MK_CHECK_INT(t, warned_pages(v, "FORM_VALUE_SHARED"), 1);
        MK_CHECK_INT(t, ji(mk_jv_get(v, "removed"), "form_values"), 2);                 /* memo and choice, each counted once */
        mk_jv_free(v);
    }
    mk_json_free(&res);
    MK_CHECK(t, in_file(s, "SHOWNTWICE") > 0);
    MK_CHECK_INT(t, in_file(s, "HIDDENTWIN"), 0);
    MK_CHECK_INT(t, in_file(s, "PICKEDONE"), 0);
    MK_CHECK_INT(t, annot_count(s, 0, "Widget"), 2);                                    /* ssn and the button that is off */
    MK_CHECK_INT(t, annot_count(s, 1, "Widget"), 2);                                    /* name and other; the hidden memo went */
    mk_close(s);
}

/* The page as a picture: its widgets go, so do their values. */
static void t_form_raster(mk_test *t)
{
    mk_session *s = open_form(t);
    mk_mark m;
    mk_json_out res;
    mk_jv *v;
    if (!s) return;
    memset(&m, 0, sizeof m);
    m.rasterise = 1; m.source_hit = -1;
    mk_json_init(&res);
    MK_CHECK_INT(t, mk_redact_apply_ex(s, &m, 1, NULL, &res, NULL), MK_OK);
    v = parse_result(t, &res);
    if (v) { MK_CHECK_INT(t, warned_pages(v, "FORM_VALUE_SHARED"), 1); mk_jv_free(v); }
    mk_json_free(&res);
    MK_CHECK_INT(t, in_file(s, "900101-1234568"), 0);
    MK_CHECK_INT(t, in_file(s, "HIDDENTWIN"), 0);
    MK_CHECK_INT(t, in_file(s, "PICKEDONE"), 0);
    MK_CHECK(t, in_file(s, "SHOWNTWICE") > 0);
    MK_CHECK(t, in_file(s, "LEFTALONE") > 0);
    mk_close(s);
}

/* The verifier on its own: a file as 1.0.0 wrote it (the widget gone, the value still in the field) must not pass. */
static void t_form_verify(mk_test *t)
{
    mk_session *s = open_form(t);
    mk_quad q;
    mk_mark m;
    struct mk_verify_plan *pl = NULL;
    mk_redact_opts o;
    static char pdf[8192];
    int pass, kind;
    if (!s) return;
    m = area(&q, 30, 22, 170, 38);
    memset(&o, 0, sizeof o);
    o.plan_out = &pl;
    MK_CHECK_INT(t, mk_redact_apply_ex(s, &m, 1, &o, NULL, NULL), MK_OK);
    MK_CHECK(t, pl != NULL);
    for (kind = 0; kind < 3 && pl; kind++) {
        const char *objs[6] = {
            "<< /Type /Catalog /Pages 2 0 R /AcroForm 5 0 R >>",
            "<< /Type /Pages /Count 2 /Kids [3 0 R 4 0 R] >>",
            NULL,
            "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 200] >>",
            NULL,
            "<< /Type /Annot /Subtype /Widget /FT /Tx /T (ssn) /V (900101-1234568) /Rect [20 20 180 40] /F 4 >>",
        };
        const char *box = "0 g 20 150 170 40 re f";
        mk_json_out rep;
        size_t n;
        static char page[400], body[600];
        snprintf(page, sizeof page, "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 200] /Contents 7 0 R%s >>", kind == 2 ? " /Annots [6 0 R]" : "");
        objs[2] = page;
        objs[4] = kind == 0 ? "<< /Fields [6 0 R] >>" : kind == 1 ? "<< /Fields [] /XFA (x) >>" : "<< /Fields [6 0 R] >>";      /* a value without a widget; the XFA copy; the same field shown on the page */
        {
            const char *all[7];
            int i;
            for (i = 0; i < 6; i++) all[i] = objs[i];
            all[6] = stream_obj(body, sizeof body, "", box);
            n = build_doc(pdf, sizeof pdf, all, 7);
        }
        pass = -1;
        mk_json_init(&rep);
        MK_CHECK_INT(t, mk_verify_image((const unsigned char *)pdf, n, NULL, pl, NULL, &rep, NULL, &pass), MK_OK);
        MK_CHECK_INT(t, pass, kind == 2 ? 1 : 0);
        mk_json_free(&rep);
    }
    mk_verify_plan_free(pl);
    mk_close(s);
}

/* A comment under a mark whose reply sits elsewhere: the reply still points at it (/IRT), so its text would be written to the file. */
static void t_reply(mk_test *t)
{
    char pdf[4096];
    const char *objs[5] = {
        "<< /Type /Catalog /Pages 2 0 R >>",
        "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
        "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 200] /Annots [4 0 R 5 0 R] >>",
        "<< /Type /Annot /Subtype /Text /Rect [30 160 50 180] /Contents (UNDERMARK) /T (WRITER) /Subj (SUBJECT) >>",
        "<< /Type /Annot /Subtype /Text /Rect [200 20 220 40] /Contents (elsewhere) /IRT 4 0 R >>",
    };
    mk_session *s = NULL;
    mk_quad q;
    mk_mark m;
    MK_CHECK_INT(t, mk_open_memory(pdf, build_doc(pdf, sizeof pdf, objs, 5), NULL, NULL, &s), MK_OK);
    if (!s) return;
    m = area(&q, 25, 15, 60, 45);
    MK_CHECK_INT(t, mk_redact_apply_ex(s, &m, 1, NULL, NULL, NULL), MK_OK);
    MK_CHECK_INT(t, annot_count(s, 0, "Text"), 1);
    MK_CHECK_INT(t, in_file(s, "UNDERMARK"), 0);
    MK_CHECK_INT(t, in_file(s, "WRITER"), 0);
    MK_CHECK_INT(t, in_file(s, "SUBJECT"), 0);
    MK_CHECK(t, in_file(s, "elsewhere") > 0);
    mk_close(s);
}

/* 1.1: a picture that was a JPEG is one again after its pixels under a mark went, black there and all but the same elsewhere; any other picture keeps every other pixel to the bit. */
static void t_jpeg(mk_test *t)
{
    int run;
    for (run = 0; run < 2; run++) {
        mk_session *s = open_doc(t, 0);
        fz_context *ctx;
        fz_pixmap *pix = NULL, *now = NULL, *was = NULL;
        fz_image *img = NULL;
        fz_buffer *buf = NULL;
        pdf_page *page = NULL;
        mk_quad q;
        mk_mark m;
        int x, y, k, far = 0, black = 0, in = 0, jpeg = -1;
        if (!s) return;
        ctx = s->ctx;
        fz_var(pix); fz_var(now); fz_var(was); fz_var(img); fz_var(buf); fz_var(page);
        fz_try(ctx) {
            static const char op[] = "q 300 0 0 200 0 0 cm /Im Do Q\n";
            pdf_obj *res, *xo, *io;
            pix = fz_new_pixmap(ctx, fz_device_rgb(ctx), 600, 400, NULL, 0);
            for (y = 0; y < 400; y++) for (x = 0; x < 600; x++) {
                unsigned char *p = pix->samples + (size_t)y * (size_t)pix->stride + (size_t)x * 3;
                p[0] = (unsigned char)(120 + x / 8); p[1] = (unsigned char)(200 - y / 5); p[2] = (unsigned char)((x / 20 + y / 20) % 2 ? 230 : 90);
            }
            if (run == 0) { buf = fz_new_buffer_from_pixmap_as_jpeg(ctx, pix, fz_default_color_params, 80, 0); img = fz_new_image_from_buffer(ctx, buf); }
            else img = fz_new_image_from_pixmap(ctx, pix, NULL);
            was = fz_get_pixmap_from_image(ctx, img, NULL, NULL, NULL, NULL);
            pdf_begin_operation(ctx, s->pdf, "picture");
            page = pdf_load_page(ctx, s->pdf, 0);
            res = pdf_dict_put_dict(ctx, page->obj, PDF_NAME(Resources), 1);
            xo = pdf_dict_put_dict(ctx, res, PDF_NAME(XObject), 1);
            io = pdf_add_image(ctx, s->pdf, img);
            pdf_dict_puts_drop(ctx, xo, "Im", io);
            fz_drop_buffer(ctx, buf); buf = NULL;
            buf = fz_new_buffer_from_copied_data(ctx, (const unsigned char *)op, sizeof op - 1);
            pdf_dict_put_drop(ctx, page->obj, PDF_NAME(Contents), pdf_add_stream(ctx, s->pdf, buf, NULL, 0));
            pdf_end_operation(ctx, s->pdf);
        }
        fz_always(ctx) { fz_drop_page(ctx, (fz_page *)page); fz_drop_image(ctx, img); fz_drop_buffer(ctx, buf); fz_drop_pixmap(ctx, pix); }
        fz_catch(ctx) { MK_CHECK(t, 0 && "the picture could not be placed"); mk_close(s); return; }
        page = NULL; img = NULL;
        m = area(&q, 100, 60, 203, 81);
        MK_CHECK_INT(t, mk_redact_apply_ex(s, &m, 1, NULL, NULL, NULL), MK_OK);
        fz_try(ctx) {
            pdf_obj *xo, *io;
            page = pdf_load_page(ctx, s->pdf, 0);
            xo = pdf_dict_getl(ctx, page->obj, PDF_NAME(Resources), PDF_NAME(XObject), NULL);
            io = pdf_dict_get_val(ctx, xo, 0);
            jpeg = pdf_name_eq(ctx, pdf_dict_get(ctx, io, PDF_NAME(Filter)), PDF_NAME(DCTDecode));
            img = pdf_load_image(ctx, s->pdf, io);
            now = fz_get_pixmap_from_image(ctx, img, NULL, NULL, NULL, NULL);
            if (now->w == 600 && now->h == 400 && now->n == 3) for (y = 0; y < 400; y++) for (x = 0; x < 600; x++) {
                const unsigned char *a = was->samples + (size_t)y * (size_t)was->stride + (size_t)x * 3, *b = now->samples + (size_t)y * (size_t)now->stride + (size_t)x * 3;
                int inside = x >= 201 && x < 405 && y >= 121 && y < 161, outside = x < 192 || x >= 416 || y < 112 || y >= 172;      /* a block of 8 pixels around the mark may ring */
                for (k = 0; k < 3; k++) { if (inside) { in++; black += b[k] <= 40; } else if (outside && abs((int)a[k] - (int)b[k]) > (run == 0 ? 12 : 0)) far++; }
            }
        }
        fz_always(ctx) { fz_drop_pixmap(ctx, now); fz_drop_pixmap(ctx, was); fz_drop_image(ctx, img); fz_drop_page(ctx, (fz_page *)page); }
        fz_catch(ctx) MK_CHECK(t, 0 && "the picture could not be read back");
        MK_CHECK_INT(t, jpeg, run == 0);
        MK_CHECK(t, in > 0 && black * 1000 >= in * 995);
        MK_CHECK_INT(t, far, 0);
        mk_close(s);
    }
}

/* 1.1, mk_under.c: a mark is followed when the text under it moves, stays when something is added over it, and is given up when its text is gone or cannot be told apart. */
static void t_under(mk_test *t)
{
    static const struct { const char *was, *now; float x0, x1; int res; float to; } k[] = {        /* a line of Helvetica 12 at x = 20; the mark is x0 .. x1; `to` is the left edge of the text afterwards */
        { "Tel 010-1234-5678 end", "Tel 010-1234-5678 end",      40.5f, 121, MK_UNDER_SAME, 0 },
        { "Tel 010-1234-5678 end", "Tel No. 010-1234-5678 end",  40.5f, 121, MK_UNDER_MOVED, 62.0f },
        { "Tel 010-1234-5678 end", "Tel 010-1234-9999 end",      40.5f, 121, MK_UNDER_LOST, 0 },
        { "Tel 010-1234-5678 end", "",                           40.5f, 121, MK_UNDER_LOST, 0 },
        { "77 a 77 b 77", "xxxxxxxxxxxx 77 a 77 b 77",           48, 60,  MK_UNDER_MOVED, 122.04f },      /* the second of three stays the second, though the first is nearer now */
        { "77 a 77 b", "aaaaaaaaaa 77 b",                        48, 60,  MK_UNDER_LOST, 0 },             /* one of two is gone: it may be this one */
        { "", "Tel 010-1234-5678 end",                           40.5f, 121, MK_UNDER_SAME, 0 },             /* no text was under it: the place is the mark */
    };
    int i;
    for (i = 0; i < (int)(sizeof k / sizeof k[0]); i++) {
        mk_quad q = {k[i].x0, 40, k[i].x1, 40, k[i].x0, 52, k[i].x1, 52}, *to = NULL;
        mk_under *u = NULL, *c;
        mk_rect b;
        int run, n = 0;
        for (run = 0; run < 2; run++) {
            const char *objs[5] = { "<< /Type /Catalog /Pages 2 0 R >>", "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
                "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 200] /Resources << /Font << /F1 5 0 R >> >> /Contents 4 0 R >>", NULL, "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>" };
            char pdf[4096], c4[512], body[256];
            mk_session *s = NULL;
            mk_textpage *tp = NULL;
            size_t len;
            snprintf(body, sizeof body, "BT /F1 12 Tf 20 150 Td (%s) Tj 0 -40 Td (Another line) Tj ET", run ? k[i].now : k[i].was);
            objs[3] = stream_obj(c4, sizeof c4, "", body);
            len = build_doc(pdf, sizeof pdf, objs, 5);
            if (mk_open_memory(pdf, len, NULL, NULL, &s) != MK_OK || mk_text_page(s, 0, MK_TEXT_NO_ALT, &tp) != MK_OK) { MK_CHECK(t, 0 && "the page could not be read"); mk_close(s); mk_under_free(u); return; }
            if (!run) { u = mk_under_read(tp, &q, 1); MK_CHECK(t, u != NULL); c = mk_under_copy(u); mk_under_free(u); u = c; }
            else {
                int res = mk_under_follow(tp, u, &q, 1, &to, &n);
                MK_CHECK_INT(t, res, k[i].res);
                if (res == MK_UNDER_MOVED) {
                    MK_CHECK_INT(t, n, 1);
                    MK_CHECK(t, n == 1 && NEAR(to[0].ulx, k[i].to, 0.6) && NEAR(to[0].urx - to[0].ulx, k[i].x1 - k[i].x0, 1.7));
                    MK_CHECK(t, mk_under_box(u, &b) && NEAR(b.x0, to[0].ulx, 0.1));
                    { mk_quad *again = NULL; int na = 0; MK_CHECK_INT(t, mk_under_follow(tp, u, to, n, &again, &na), MK_UNDER_SAME); free(again); }        /* and it is under its new place */
                }
            }
            mk_text_free(tp);
            mk_close(s);
        }
        free(to);
        mk_under_free(u);
    }
}

const mk_test_case mk_tests_redact[] = {
    { "redact.under", t_under },
    { "redact.snap", t_snap },
    { "redact.apply", t_apply },
    { "redact.invisible_raster", t_invisible_and_raster },
    { "redact.errors", t_errors },
    { "redact.form.area", t_form_area },
    { "redact.form.twins", t_form_twins },
    { "redact.form.raster", t_form_raster },
    { "redact.form.verify", t_form_verify },
    { "redact.reply", t_reply },
    { "redact.jpeg", t_jpeg },
    { NULL, NULL } };
