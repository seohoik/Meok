/* mk_test_actual.c: in-process tests of the skip of the ActualText-ignored text pass (suite "actual", WP-3.5, carried C28 and C107).
 *
 * mk_text_page runs a second pass with ActualText ignored and keeps its result only where it differs. WP-3.5 skips that pass on a page whose display list never begins an ActualText
 * (mk_text.c, list_has_actualtext). The page is the unit because the display list is exactly what both passes read. Every test here compares the page as mk_text_page now gives it with
 * the page as the earlier code gave it (MK_TEXT_FORCE_ALT runs the second pass whatever the list says): the text index, character by character, and the second pass with it.
 *
 *   actual.skip_clean       a page with no ActualText: the second pass was not run (alt_ran 0), the result is the forced one
 *   actual.fixtures         ActualText that hides a number (the glyphs say 901231-1234567, the ActualText says "withheld") and ActualText that carries one (the glyphs say "number
 *                           withheld", the ActualText says 010-1234-5678), stored in (a) a deflated page stream, (b) a Form XObject two levels down, (c) a property list named in
 *                           /Properties, (d) the appearance stream of an annotation, (e) a structure element that the page's marked content points to by MCID, (f) the key
 *                           written with # escapes, (g) the property lists inside an object stream, with an xref stream: in each the probe sees it, the second pass runs, the first pass has the ActualText and the second the glyphs, and both are the forced result
 *   actual.mixed            a two-page file, ActualText on the second page only: page 1 skips, page 2 does not, each as forced
 * The end-to-end tests (the PII scan, the redaction, the verifier on the same files, and the base build beside this one) are tests/suites/t_actual.py. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_text.h"
#include "mk_priv.h"

typedef struct { unsigned char *d; size_t n, cap; size_t off[40]; int nobj; fz_context *ctx; } adoc;

static void a_put(adoc *a, const void *p, size_t n)
{
    if (a->n + n + 1 > a->cap) {
        size_t nc = a->cap ? a->cap : 4096;
        while (nc < a->n + n + 1) nc *= 2;
        a->d = (unsigned char *)realloc(a->d, nc);
        a->cap = nc;
    }
    memcpy(a->d + a->n, p, n);
    a->n += n;
    a->d[a->n] = 0;
}

static void a_fmt(adoc *a, const char *fmt, ...)
{
    char t[4096];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(t, sizeof t, fmt, ap);
    va_end(ap);
    a_put(a, t, strlen(t));
}

static void a_obj(adoc *a, int num, const char *body)
{
    a->off[num] = a->n;
    if (num > a->nobj) a->nobj = num;
    a_fmt(a, "%d 0 obj\n%s\nendobj\n", num, body);
}

static void a_stream(adoc *a, int num, const char *dict, const char *data, int flate)
{
    unsigned char *z = NULL;
    size_t n = strlen(data), zn = 0;
    const void *p = data;
    if (flate) { z = fz_new_deflated_data(a->ctx, &zn, (const unsigned char *)data, n, FZ_DEFLATE_BEST); p = z; n = zn; }
    a->off[num] = a->n;
    if (num > a->nobj) a->nobj = num;
    a_fmt(a, "%d 0 obj\n<< %s%s /Length %lu >>\nstream\n", num, dict, flate ? " /Filter /FlateDecode" : "", (unsigned long)n);
    a_put(a, p, n);
    a_put(a, "\nendstream\nendobj\n", 18);
    if (z) fz_free(a->ctx, z);
}

static void a_finish(adoc *a)
{
    size_t xref = a->n;
    int i;
    a_fmt(a, "xref\n0 %d\n0000000000 65535 f \n", a->nobj + 1);
    for (i = 1; i <= a->nobj; i++) {
        if (a->off[i]) a_fmt(a, "%010lu 00000 n \n", (unsigned long)a->off[i]);
        else a_put(a, "0000000000 65535 f \n", 20);
    }
    a_fmt(a, "trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%lu\n%%%%EOF\n", a->nobj + 1, (unsigned long)xref);
}

/* The cross-reference as a stream (type 1 entries for the objects written, type 2 for the objects of object stream `objstm` in the order given), for the file that keeps objects in an object stream. */
static void a_finish_xstream(adoc *a, int objstm, const int *packed, int npacked)
{
    unsigned char *rows;
    unsigned char *z;
    size_t zn = 0, xref;
    int i, top = a->nobj + 1, n = top + 1;               /* the xref stream itself is object `top` */
    rows = (unsigned char *)calloc((size_t)(n + 1), 7);
    if (!rows) return;
    rows[0] = 0; rows[5] = 0xFF; rows[6] = 0xFF;          /* object 0: free */
    for (i = 1; i < n; i++) {
        unsigned char *r = rows + 7 * i;
        size_t off = a->off[i];
        int k, in_pack = -1;
        for (k = 0; k < npacked; k++) if (packed[k] == i) in_pack = k;
        if (in_pack >= 0) { r[0] = 2; r[1] = 0; r[2] = 0; r[3] = (unsigned char)(objstm >> 8); r[4] = (unsigned char)objstm; r[5] = 0; r[6] = (unsigned char)in_pack; }
        else if (i == top) { off = a->n; r[0] = 1; r[1] = (unsigned char)(off >> 24); r[2] = (unsigned char)(off >> 16); r[3] = (unsigned char)(off >> 8); r[4] = (unsigned char)off; }
        else if (off) { r[0] = 1; r[1] = (unsigned char)(off >> 24); r[2] = (unsigned char)(off >> 16); r[3] = (unsigned char)(off >> 8); r[4] = (unsigned char)off; }
        else r[0] = 0;
    }
    xref = a->n;
    z = fz_new_deflated_data(a->ctx, &zn, rows, (size_t)n * 7, FZ_DEFLATE_BEST);
    a_fmt(a, "%d 0 obj\n<< /Type /XRef /Size %d /W [1 4 2] /Root 1 0 R /Length %lu /Filter /FlateDecode >>\nstream\n", top, n, (unsigned long)zn);
    a_put(a, z, zn);
    a_fmt(a, "\nendstream\nendobj\nstartxref\n%lu\n%%%%EOF\n", (unsigned long)xref);
    fz_free(a->ctx, z);
    free(rows);
}

/* The two lines of every fixture. In an inline span the ActualText is written in the span's own dictionary; `how` 1 names a property list instead (/MC1, /MC2). */
static const char *const k_hidden_glyphs = "901231-1234567";         /* shown, hidden by an ActualText that says "withheld" */
static const char *const k_carried = "010-1234-5678";                /* carried by an ActualText over the glyphs "number withheld" */

static void lines(char *out, size_t cap, int named)
{
    if (named == 2) snprintf(out, cap, "BT /F1 12 Tf 20 170 Td /Span << /Actual#54ext (withheld) >> BDC (%s) Tj EMC ET\nBT /F1 12 Tf 20 150 Td /Span << /#41ctualText (%s) >> BDC (number withheld) Tj EMC ET\n",
                              k_hidden_glyphs, k_carried);
    else if (named) snprintf(out, cap, "BT /F1 12 Tf 20 170 Td /Span /MC1 BDC (%s) Tj EMC ET\nBT /F1 12 Tf 20 150 Td /Span /MC2 BDC (number withheld) Tj EMC ET\n", k_hidden_glyphs);
    else snprintf(out, cap, "BT /F1 12 Tf 20 170 Td /Span << /ActualText (withheld) >> BDC (%s) Tj EMC ET\nBT /F1 12 Tf 20 150 Td /Span << /ActualText (%s) >> BDC (number withheld) Tj EMC ET\n",
                  k_hidden_glyphs, k_carried);
}

/* kind: 'a' deflated page stream, 'b' form two levels down, 'c' named property list, 'd' annotation appearance, 'e' structure element, 'g' the key written /Actual#54ext, 'h' the property lists
 * in an object stream (the file has an xref stream), 'n' no ActualText at all, 'm' two pages */
static size_t build_fixture(char kind, fz_context *ctx, unsigned char **out)
{
    adoc a;
    int packed_stream = 0;
    char text[1024], page[600] = "", cat[300] = "<< /Type /Catalog /Pages 2 0 R >>", pages[120] = "<< /Type /Pages /Count 1 /Kids [3 0 R] >>";
    const char *font = "/Resources << /Font << /F1 5 0 R >> >>";
    memset(&a, 0, sizeof a);
    a.ctx = ctx;
    a_put(&a, "%PDF-1.7\n", 9);
    switch (kind) {
    case 'a':
        lines(text, sizeof text, 0);
        a_stream(&a, 4, "", text, 1);
        snprintf(page, sizeof page, "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 200] %s /Contents 4 0 R >>", font);
        break;
    case 'b':
        lines(text, sizeof text, 0);
        a_stream(&a, 4, "", "/Fm1 Do\n", 0);
        a_stream(&a, 6, "/Type /XObject /Subtype /Form /BBox [0 0 300 200] /Resources << /XObject << /Fm2 7 0 R >> >>", "/Fm2 Do\n", 1);
        a_stream(&a, 7, "/Type /XObject /Subtype /Form /BBox [0 0 300 200] /Resources << /Font << /F1 5 0 R >> >>", text, 1);
        snprintf(page, sizeof page, "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 200] /Resources << /XObject << /Fm1 6 0 R >> >> /Contents 4 0 R >>");
        break;
    case 'c':
        lines(text, sizeof text, 1);
        a_stream(&a, 4, "", text, 0);
        a_obj(&a, 6, "<< /ActualText (withheld) >>");
        a_obj(&a, 7, "<< /ActualText (010-1234-5678) >>");
        snprintf(page, sizeof page, "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 200] /Resources << /Font << /F1 5 0 R >> /Properties << /MC1 6 0 R /MC2 7 0 R >> >> /Contents 4 0 R >>");
        break;
    case 'd':
        lines(text, sizeof text, 0);
        a_stream(&a, 4, "", "0 g\n", 0);
        a_stream(&a, 6, "/Type /XObject /Subtype /Form /BBox [0 0 300 200] /Resources << /Font << /F1 5 0 R >> >>", text, 0);
        a_obj(&a, 7, "<< /Type /Annot /Subtype /Stamp /Rect [0 0 300 200] /F 4 /AP << /N 6 0 R >> >>");
        snprintf(page, sizeof page, "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 200] %s /Contents 4 0 R /Annots [7 0 R] >>", font);
        break;
    case 'e':
        snprintf(text, sizeof text, "BT /F1 12 Tf 20 170 Td /P << /MCID 0 >> BDC (%s) Tj EMC ET\nBT /F1 12 Tf 20 150 Td /P << /MCID 1 >> BDC (number withheld) Tj EMC ET\n", k_hidden_glyphs);
        a_stream(&a, 4, "", text, 0);
        a_obj(&a, 6, "<< /Type /StructTreeRoot /ParentTree << /Nums [0 [7 0 R 8 0 R]] >> /K [7 0 R 8 0 R] >>");
        a_obj(&a, 7, "<< /Type /StructElem /S /P /P 6 0 R /Pg 3 0 R /K 0 /ActualText (withheld) >>");
        a_obj(&a, 8, "<< /Type /StructElem /S /P /P 6 0 R /Pg 3 0 R /K 1 /ActualText (010-1234-5678) >>");
        snprintf(page, sizeof page, "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 200] %s /Contents 4 0 R /StructParents 0 >>", font);
        snprintf(cat, sizeof cat, "<< /Type /Catalog /Pages 2 0 R /StructTreeRoot 6 0 R /MarkInfo << /Marked true >> >>");
        break;
    case 'g':                                                   /* the key spelled with # escapes: the content lexer reads it as ActualText, a search of the bytes does not */
        lines(text, sizeof text, 2);
        a_stream(&a, 4, "", text, 1);
        snprintf(page, sizeof page, "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 200] %s /Contents 4 0 R >>", font);
        break;
    case 'h': {                                                 /* the two property lists live in an object stream; the file has an xref stream instead of a table */
        char hdr[64], body[256];
        lines(text, sizeof text, 1);
        a_stream(&a, 4, "", text, 0);
        snprintf(body, sizeof body, "<< /ActualText (withheld) >>\n<< /ActualText (%s) >>\n", k_carried);
        snprintf(hdr, sizeof hdr, "6 0 7 %lu\n", (unsigned long)strlen("<< /ActualText (withheld) >>\n"));
        {
            char whole[400];
            char dict[96];
            snprintf(whole, sizeof whole, "%s%s", hdr, body);
            snprintf(dict, sizeof dict, "/Type /ObjStm /N 2 /First %lu", (unsigned long)strlen(hdr));
            a_stream(&a, 8, dict, whole, 1);
        }
        snprintf(page, sizeof page, "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 200] /Resources << /Font << /F1 5 0 R >> /Properties << /MC1 6 0 R /MC2 7 0 R >> >> /Contents 4 0 R >>");
        packed_stream = 8;
        break;
    }
    case 'm':                                                   /* two pages: the first has no ActualText, the second has the inline kind */
        snprintf(text, sizeof text, "BT /F1 12 Tf 20 170 Td (%s) Tj ET\nBT /F1 12 Tf 20 150 Td (number %s) Tj ET\n", k_hidden_glyphs, k_carried);
        a_stream(&a, 4, "", text, 0);
        lines(text, sizeof text, 0);
        a_stream(&a, 7, "", text, 1);
        snprintf(page, sizeof page, "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 200] %s /Contents 4 0 R >>", font);
        a_obj(&a, 6, "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 200] /Resources << /Font << /F1 5 0 R >> >> /Contents 7 0 R >>");
        strcpy(pages, "<< /Type /Pages /Count 2 /Kids [3 0 R 6 0 R] >>");
        break;
    default:
        snprintf(text, sizeof text, "BT /F1 12 Tf 20 170 Td (%s) Tj ET\nBT /F1 12 Tf 20 150 Td (number %s) Tj ET\n", k_hidden_glyphs, k_carried);
        a_stream(&a, 4, "", text, 0);
        snprintf(page, sizeof page, "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 200] %s /Contents 4 0 R >>", font);
        break;
    }
    a_obj(&a, 1, cat);
    a_obj(&a, 2, pages);
    a_obj(&a, 3, page);
    a_obj(&a, 5, "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>");
    if (packed_stream) { static const int packed[2] = { 6, 7 }; a_finish_xstream(&a, packed_stream, packed, 2); }
    else a_finish(&a);
    *out = a.d;
    return a.n;
}

/* ---------------------------------------------------------------- comparing two pages of the index */

static int same_page(const mk_textpage *a, const mk_textpage *b)
{
    int i;
    if (a->n != b->n || a->n_norm != b->n_norm || a->n_rows != b->n_rows || a->unmapped != b->unmapped || a->visible_chars != b->visible_chars || a->scanned != b->scanned ||
        a->picture != b->picture || a->image_cover != b->image_cover || a->width != b->width || a->height != b->height) return 0;
    for (i = 0; i < a->n; i++) if (a->ch[i].cp != b->ch[i].cp || a->ch[i].flags != b->ch[i].flags || memcmp(&a->ch[i].quad, &b->ch[i].quad, sizeof a->ch[i].quad) != 0) return 0;
    for (i = 0; i < a->n_norm; i++) if (a->norm[i] != b->norm[i] || a->norm_lc[i] != b->norm_lc[i] || a->norm_src[i] != b->norm_src[i] || a->norm_len[i] != b->norm_len[i]) return 0;
    return 1;
}

/* The page as it is now and as the second pass would have made it: the same first pass, and a second pass that is absent in both or equal in both. */
static int same_as_forced(const mk_textpage *now, const mk_textpage *forced)
{
    if (!same_page(now, forced)) return 0;
    if ((now->alt == NULL) != (forced->alt == NULL)) return 0;
    return now->alt == NULL || same_page(now->alt, forced->alt);
}

static int has(const mk_textpage *t, const char *needle)
{
    char *s = mk_text_range_norm(t, 0, t->n_norm);
    int r = s && strstr(s, needle) != NULL;
    free(s);
    return r;
}

static mk_session *open_img(mk_test *t, const unsigned char *img, size_t n)
{
    mk_session *s = NULL;
    MK_CHECK_INT(t, mk_open_memory(img, n, "", NULL, &s), MK_OK);
    return s;
}

static void t_skip_clean(mk_test *t)
{
    fz_context *ctx = mk_new_context(0, NULL);
    unsigned char *img = NULL;
    size_t n = ctx ? build_fixture('n', ctx, &img) : 0;
    mk_session *s = img ? open_img(t, img, n) : NULL;
    mk_textpage *now = NULL, *forced = NULL;
    MK_CHECK(t, s != NULL);
    if (s) {
        MK_CHECK_INT(t, mk_text_page(s, 0, 0, &now), MK_OK);
        MK_CHECK_INT(t, mk_text_page(s, 0, MK_TEXT_FORCE_ALT, &forced), MK_OK);
        if (now && forced) {
            MK_CHECK_INT(t, now->alt_ran, 0);                                  /* nothing to ignore: the pass was not run */
            MK_CHECK_INT(t, forced->alt_ran, 1);
            MK_CHECK(t, now->alt == NULL && forced->alt == NULL);
            MK_CHECK(t, same_as_forced(now, forced));
            MK_CHECK(t, has(now, k_hidden_glyphs) && has(now, k_carried));
        }
        mk_text_free(now); mk_text_free(forced);
        MK_CHECK_INT(t, mk_text_page(s, 0, MK_TEXT_NO_ALT, &now), MK_OK);      /* a caller that does not want the pass never has it */
        if (now) MK_CHECK_INT(t, now->alt_ran, 0);
        mk_text_free(now);
        mk_close(s);
    }
    free(img);
    if (ctx) fz_drop_context(ctx);
}

static void t_fixtures(mk_test *t)
{
    static const char kinds[] = "abcdegh";
    static const char *const names[] = { "deflated page stream", "form two levels down", "named property list", "annotation appearance", "structure element", "key with # escapes", "object stream" };
    fz_context *ctx = mk_new_context(0, NULL);
    int k;
    for (k = 0; ctx && k < 7; k++) {
        unsigned char *img = NULL;
        size_t n = build_fixture(kinds[k], ctx, &img);
        mk_session *s = img ? open_img(t, img, n) : NULL;
        mk_textpage *now = NULL, *forced = NULL;
        MK_CHECK(t, s != NULL);
        if (!s) { free(img); continue; }
        MK_CHECK_INT(t, mk_text_page(s, 0, 0, &now), MK_OK);
        MK_CHECK_INT(t, mk_text_page(s, 0, MK_TEXT_FORCE_ALT, &forced), MK_OK);
        if (now && forced) {
            if (!now->alt_ran) fprintf(stderr, "actual: %s: the probe saw no ActualText, the second pass was skipped\n", names[k]);
            MK_CHECK_INT(t, now->alt_ran, 1);                                  /* the probe sees it, however the file stores it */
            MK_CHECK(t, same_as_forced(now, forced));
            if (!now->alt) { char *a = mk_text_range_norm(now, 0, now->n_norm); fprintf(stderr, "actual: %s: no second pass differs; the page reads: %s\n", names[k], a ? a : "?"); free(a); }
            MK_CHECK(t, now->alt != NULL);                                     /* the two passes read different text */
            MK_CHECK(t, has(now, "withheld") && has(now, k_carried) && !has(now, k_hidden_glyphs));            /* the first pass reads the ActualText */
            if (now->alt) MK_CHECK(t, has(now->alt, k_hidden_glyphs) && has(now->alt, "number withheld") && !has(now->alt, k_carried));   /* the second reads the glyphs */
        }
        mk_text_free(now); mk_text_free(forced);
        mk_close(s);
        free(img);
    }
    if (ctx) fz_drop_context(ctx);
}

static void t_mixed(mk_test *t)
{
    fz_context *ctx = mk_new_context(0, NULL);
    unsigned char *img = NULL;
    size_t n = ctx ? build_fixture('m', ctx, &img) : 0;
    mk_session *s = img ? open_img(t, img, n) : NULL;
    int pg;
    MK_CHECK(t, s != NULL);
    MK_CHECK_INT(t, s ? mk_page_count(s) : 0, 2);
    for (pg = 0; s && pg < 2; pg++) {
        mk_textpage *now = NULL, *forced = NULL;
        MK_CHECK_INT(t, mk_text_page(s, pg, 0, &now), MK_OK);
        MK_CHECK_INT(t, mk_text_page(s, pg, MK_TEXT_FORCE_ALT, &forced), MK_OK);
        if (now && forced) {
            MK_CHECK_INT(t, now->alt_ran, pg);                                 /* page 1 skips, page 2 does not */
            MK_CHECK(t, same_as_forced(now, forced));
            MK_CHECK_INT(t, now->alt != NULL, pg);
        }
        mk_text_free(now); mk_text_free(forced);
    }
    if (s) mk_close(s);
    free(img);
    if (ctx) fz_drop_context(ctx);
}

const mk_test_case mk_tests_actual[] = {
    { "actual.skip_clean", t_skip_clean },
    { "actual.fixtures", t_fixtures },
    { "actual.mixed", t_mixed },
    { NULL, NULL }
};
