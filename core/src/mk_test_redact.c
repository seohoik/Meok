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

const mk_test_case mk_tests_redact[] = {
    { "redact.snap", t_snap },
    { "redact.apply", t_apply },
    { "redact.invisible_raster", t_invisible_and_raster },
    { "redact.errors", t_errors },
    { NULL, NULL } };
