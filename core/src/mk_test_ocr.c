/* mk_test_ocr.c: in-process tests of the OCR module, with the built-in reader; Windows' recogniser is not on every PC (suite "ocr", WP-2.5, 1.1, design 5.4.5, 8.1 layer L1).
 * Recognised words are put into the session's cache by hand (mk_ocr_test_put): the index built from them, the joining of a number that the engine cut, the scan that reads the
 * index of a scanned page and no other, the stale rule, the find through it, and the whole-word removal of an invisible layer (decision of WP-2.5). Then the built-in engine on
 * drawn pages; Korean text, poor scans and whole redactions are tested through the CLI in tests/regress/. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_priv.h"
#include "mk_text.h"
#include "mk_ocr.h"
#include "mk_ocr_lines.h"
#include "mk_verify.h"

static size_t build_doc(char *buf, size_t cap, const char *const *objs, const char *content, int n)
{
    size_t len = 0, xref, off[12];
    int i;
    (void)content;
    len += (size_t)snprintf(buf + len, cap - len, "%%PDF-1.7\n");
    for (i = 0; i < n; i++) { off[i] = len; len += (size_t)snprintf(buf + len, cap - len, "%d 0 obj\n%s\nendobj\n", i + 1, objs[i]); }
    xref = len;
    len += (size_t)snprintf(buf + len, cap - len, "xref\n0 %d\n0000000000 65535 f \n", n + 1);
    for (i = 0; i < n; i++) len += (size_t)snprintf(buf + len, cap - len, "%010lu 00000 n \n", (unsigned long)off[i]);
    len += (size_t)snprintf(buf + len, cap - len, "trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%lu\n%%%%EOF\n", n + 1, (unsigned long)xref);
    return len;
}

/* One page 300 x 200 holding a full-page picture (a 1 x 1 grey image) and, when `layer` is not NULL, that text drawn invisibly (render mode 3, Helvetica 12 pt at 50, 100). */
static size_t build_scan(char *pdf, size_t cap, const char *layer)
{
    char c4[512], im[256], content[400];
    const char *objs[6];
    if (layer) snprintf(content, sizeof content, "q 300 0 0 200 0 0 cm /Im1 Do Q\nBT 3 Tr /F1 12 Tf 50 100 Td (%s) Tj ET", layer);
    else snprintf(content, sizeof content, "q 300 0 0 200 0 0 cm /Im1 Do Q");
    snprintf(c4, sizeof c4, "<< /Length %d >>\nstream\n%s\nendstream", (int)strlen(content) + 1, content);
    snprintf(im, sizeof im, "<< /Type /XObject /Subtype /Image /Width 1 /Height 1 /ColorSpace /DeviceGray /BitsPerComponent 8 /Length 1 >>\nstream\n\xF0\nendstream");
    objs[0] = "<< /Type /Catalog /Pages 2 0 R >>";
    objs[1] = "<< /Type /Pages /Count 1 /Kids [3 0 R] >>";
    objs[2] = "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 200] /Resources << /Font << /F1 5 0 R >> /XObject << /Im1 6 0 R >> >> /Contents 4 0 R >>";
    objs[3] = c4;
    objs[4] = "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>";
    objs[5] = im;
    return build_doc(pdf, cap, objs, content, 6);
}

static mk_session *open_scan(mk_test *t, const char *layer)
{
    char pdf[8192];
    mk_session *s = NULL;
    size_t n = build_scan(pdf, sizeof pdf, layer);
    MK_CHECK_INT(t, mk_open_memory(pdf, n, NULL, NULL, &s), MK_OK);
    return s;
}

static mk_ocr_word W(const char *text, float x0, float y0, float x1, float y1, int line)
{
    mk_ocr_word w;
    memset(&w, 0, sizeof w);
    w.text = (char *)text; w.x0 = x0; w.y0 = y0; w.x1 = x1; w.y1 = y1; w.line = line;
    return w;
}

static int has(const mk_textpage *p, const char *needle)
{
    mk_span sp[8];
    return mk_text_search(p, needle, 0, sp, 8);
}

/* the index from words: the characters are flagged, a number that the engine cut in two is one number, a complete number is never joined to the next word */
static void test_words(mk_test *t)
{
    mk_ocr_word w[7];
    mk_textpage *p;
    mk_span sp[4];
    mk_quad *q = NULL;
    int nq;
    w[0] = W("성명:", 70, 40, 100, 52, 0);          w[1] = W("홍길동", 104, 40, 134, 52, 0);
    w[2] = W("85031", 70, 80, 98, 92, 1);           w[3] = W("2-1234560", 101, 80, 150, 92, 1);                  /* one number, cut after the fifth digit; the gap is 3 pt of 12 */
    w[4] = W("010-1234-5678", 70, 120, 140, 132, 2); w[5] = W("12", 144, 120, 156, 132, 2);                      /* a complete number, then a word of two digits: not joined */
    w[6] = W("02-123", 70, 160, 110, 172, 3);                                                                     /* an incomplete number alone stays as it is */
    p = mk_text_from_ocr(w, 7, 0, NULL, 300, 200, 300, 200, 1.0f);
    MK_CHECK(t, p != NULL);
    if (!p) return;
    MK_CHECK(t, p->scanned == 1 && p->visible_chars == 0 && p->image_cover > 0.99f);
    MK_CHECK(t, p->n > 20 && (p->ch[0].flags & MK_CH_OCR) && (p->ch[0].flags & MK_CH_INVISIBLE));
    MK_CHECK(t, mk_text_search(p, "850312-1234560", 0, sp, 4) == 1);
    MK_CHECK(t, has(p, "홍길동") == 1 && has(p, "010-1234-5678") == 1);
    MK_CHECK(t, has(p, "010-1234-567812") == 0 && has(p, "02-123") == 1);
    nq = mk_text_quads(p, sp[0].begin, sp[0].end, &q);
    MK_CHECK_INT(t, nq, 1);
    if (nq == 1) {                                   /* the joined word's box 70..150 x 80..92, grown by 15 % of the line height (1.8 pt) at the ends and above and below */
        float x0 = q[0].ulx < q[0].llx ? q[0].ulx : q[0].llx, x1 = q[0].urx > q[0].lrx ? q[0].urx : q[0].lrx, y0 = q[0].uly, y1 = q[0].lly;
        MK_CHECK(t, x0 <= 68.5f && x0 >= 67.0f && x1 >= 151.0f && x1 <= 152.5f && y0 <= 78.5f && y1 >= 93.0f);
    }
    free(q);
    mk_text_free(p);
}

/* The page shows something else afterwards: its corner is redacted. */
static void blank_corner(mk_test *t, mk_session *s, int page)
{
    mk_quad q;
    mk_mark m;
    q.ulx = 2; q.uly = 2; q.urx = 12; q.ury = 2; q.llx = 2; q.lly = 12; q.lrx = 12; q.lry = 12;
    memset(&m, 0, sizeof m);
    m.page = page; m.n_quads = 1; m.quads = &q; m.source_hit = -1;
    MK_CHECK_INT(t, mk_redact_apply_ex(s, &m, 1, NULL, NULL, NULL), MK_OK);
}

/* 1.1: what was read of a page lasts as long as the page shows the same: notes and marks do not end it, a change of its content, a mark taken away and a picture put on it do */
static void test_kept_while_same(mk_test *t)
{
    static const float yellow[3] = { 1.0f, 0.9f, 0.2f };
    mk_session *s = open_scan(t, NULL);
    mk_ocr_word w[1];
    mk_quad q;
    int old = 0, id = 0;
    if (!s) return;
    q.ulx = 20; q.uly = 30; q.urx = 60; q.ury = 30; q.llx = 20; q.lly = 42; q.lrx = 60; q.lry = 42;
    MK_CHECK_INT(t, mk_annot_add_rect(s, 0, (mk_rect){ 100, 100, 140, 140 }, yellow, 2.0f, &old), MK_OK);
    w[0] = W("홍길동", 20, 30, 60, 42, 0);
    mk_ocr_test_put(s, 0, 0, NULL, w, 1);
    MK_CHECK_INT(t, mk_annot_add_markup(s, 0, MK_ANNOT_HIGHLIGHT, &q, 1, yellow, 0.5f, NULL, &id), MK_OK);
    MK_CHECK(t, mk_ocr_have(s, 0));
    MK_CHECK_INT(t, mk_annot_add_note(s, 0, 150, 50, "a note", &id), MK_OK);
    MK_CHECK(t, mk_ocr_have(s, 0));
    MK_CHECK_INT(t, mk_undo(s), MK_OK);
    MK_CHECK(t, mk_ocr_have(s, 0));
    MK_CHECK_INT(t, mk_annot_delete(s, 0, old), MK_OK);                                 /* it was there when the page was read: what it covered was not */
    MK_CHECK(t, !mk_ocr_have(s, 0));
    mk_ocr_test_put(s, 0, 0, NULL, w, 1);
    MK_CHECK(t, mk_ocr_have(s, 0));
    blank_corner(t, s, 0);
    MK_CHECK(t, !mk_ocr_have(s, 0));
    mk_close(s);
}

static void test_scan_and_stale(mk_test *t)
{
    mk_session *s = open_scan(t, NULL);
    mk_ocr_word w[3];
    mk_pii_opts o;
    mk_hit *h = NULL;
    mk_pii_info *x = NULL;
    mk_pii_run run;
    int n = 0, i, nrrn = 0, nph = 0;
    mk_json_out wj;
    if (!s) return;
    mk_pii_opts_init(&o);
    o.types = (1u << MK_PII_RRN) | (1u << MK_PII_PHONE);
    memset(&run, 0, sizeof run);
    mk_json_init(&wj);
    mk_json_begin_array(&wj);
    MK_CHECK_INT(t, mk_pii_scan_ex(s, &o, &run, &h, &x, &n, &wj, NULL), MK_OK);
    MK_CHECK_INT(t, n, 0);                                                         /* a scan with no index: nothing, and the warning says why */
    MK_CHECK_INT(t, run.n_scanned, 1);
    mk_pii_free(h, n); free(x); mk_pii_run_free(&run); h = NULL; x = NULL; n = 0;
    mk_json_free(&wj);

    w[0] = W("901231-1234567", 20, 30, 110, 42, 0); w[1] = W("연락처", 20, 60, 60, 72, 1); w[2] = W("010-9999-0000", 64, 60, 140, 72, 1);
    MK_CHECK_INT(t, mk_ocr_test_put(s, 0, 0, NULL, w, 3), 0);
    MK_CHECK(t, mk_ocr_have(s, 0) && mk_ocr_pages(s, NULL, 0) == 1);
    mk_json_init(&wj);
    mk_json_begin_array(&wj);
    memset(&run, 0, sizeof run);
    MK_CHECK_INT(t, mk_pii_scan_ex(s, &o, &run, &h, &x, &n, &wj, NULL), MK_OK);
    for (i = 0; i < n; i++) {
        nrrn += h[i].type == MK_PII_RRN; nph += h[i].type == MK_PII_PHONE;
        MK_CHECK(t, (h[i].flags & MK_HIT_FROM_IMAGE) && (h[i].flags & MK_HIT_INVISIBLE_TEXT) && h[i].n_quads == 1 && h[i].checked);
    }
    MK_CHECK_INT(t, nrrn, 1);
    MK_CHECK_INT(t, nph, 1);
    MK_CHECK_INT(t, run.n_scanned, 1);                                              /* the scan warning is still there */
    mk_pii_free(h, n); free(x); mk_pii_run_free(&run); h = NULL; x = NULL; n = 0;
    mk_json_free(&wj);
    /* the document changes, the page does not: what was read stays */
    MK_CHECK_INT(t, mk_set_metadata(s, "info:Title", "x"), MK_OK);
    MK_CHECK(t, mk_ocr_have(s, 0) && mk_ocr_pages(s, NULL, 0) == 1);
    /* the page changes: the index is stale and is not read */
    blank_corner(t, s, 0);
    MK_CHECK(t, !mk_ocr_have(s, 0) && mk_ocr_pages(s, NULL, 0) == 0 && mk_ocr_used(s));
    mk_json_init(&wj);
    mk_json_begin_array(&wj);
    memset(&run, 0, sizeof run);
    MK_CHECK_INT(t, mk_pii_scan_ex(s, &o, &run, &h, &x, &n, &wj, NULL), MK_OK);
    MK_CHECK_INT(t, n, 0);
    mk_pii_free(h, n); free(x); mk_pii_run_free(&run);
    mk_json_free(&wj);
    mk_close(s);
}

/* 1.0.1: a scan that carries the text of the scanner's own recognition and was recognised once more: a number that only one of the two readings has right is found, one that both have is one hit */
static void test_scan_and_layer(mk_test *t)
{
    mk_session *s = open_scan(t, "900101-1234568");
    mk_ocr_word w[2];
    mk_pii_opts o;
    mk_hit *h = NULL, f[4];
    mk_pii_info *x = NULL;
    mk_pii_run run;
    int n = 0, i, a = 0, b = 0, img = 0, nf = 0;
    if (!s) return;
    mk_pii_opts_init(&o);
    o.types = (1u << MK_PII_RRN) | (1u << MK_PII_PHONE);
    w[0] = W("900101-I2B4S68", 50, 89, 137, 102, 0); w[1] = W("901231-1234567", 20, 30, 110, 42, 1);
    MK_CHECK_INT(t, mk_ocr_test_put(s, 0, 0, NULL, w, 2), 0);
    memset(&run, 0, sizeof run);
    MK_CHECK_INT(t, mk_pii_scan_ex(s, &o, &run, &h, &x, &n, NULL, NULL), MK_OK);
    for (i = 0; i < n; i++) {
        if (h[i].type != MK_PII_RRN || !h[i].normalized) continue;
        a += strstr(h[i].normalized, "1234568") != NULL; b += strstr(h[i].normalized, "1234567") != NULL;
    }
    MK_CHECK_INT(t, a, 1);                                                          /* misread in the picture, right in the hidden text */
    MK_CHECK_INT(t, b, 1);                                                          /* only in the picture */
    mk_pii_free(h, n); free(x); mk_pii_run_free(&run); h = NULL; x = NULL; n = 0;
    MK_CHECK_INT(t, mk_text_find(s, "1234568", 0, 0, f, 4, &nf, NULL), MK_OK);
    MK_CHECK_INT(t, nf, 1);
    mk_text_hits_free(f, nf);
    mk_close(s);

    if (!(s = open_scan(t, "900101-1234568"))) return;
    w[0] = W("900101-1234568", 50, 89, 137, 102, 0);
    MK_CHECK_INT(t, mk_ocr_test_put(s, 0, 0, NULL, w, 1), 0);
    memset(&run, 0, sizeof run);
    MK_CHECK_INT(t, mk_pii_scan_ex(s, &o, &run, &h, &x, &n, NULL, NULL), MK_OK);
    MK_CHECK_INT(t, n, 1);
    for (i = 0; i < n; i++) img += (h[i].flags & MK_HIT_FROM_IMAGE) != 0;
    MK_CHECK_INT(t, img, 1);                                                        /* the boxes of the picture: that is where the ink is */
    mk_pii_free(h, n); free(x); mk_pii_run_free(&run);
    nf = 0;
    MK_CHECK_INT(t, mk_text_find(s, "1234568", 0, 0, f, 4, &nf, NULL), MK_OK);
    MK_CHECK_INT(t, nf, 1);
    mk_text_hits_free(f, nf);
    mk_close(s);
}

static void test_find_and_forget(mk_test *t)
{
    mk_session *s = open_scan(t, NULL);
    mk_ocr_word w[1], p[5];
    mk_hit hits[4], *one = NULL;
    int n = 0;
    if (!s) return;
    w[0] = W("홍길동", 20, 30, 60, 42, 0);
    mk_ocr_test_put(s, 0, 0, NULL, w, 1);
    MK_CHECK_INT(t, mk_text_find(s, "홍길동", 0, 0, hits, 4, &n, NULL), MK_OK);
    MK_CHECK_INT(t, n, 1);
    if (n == 1) { MK_CHECK(t, (hits[0].flags & MK_HIT_FROM_IMAGE) != 0); mk_text_hits_free(hits, n); }
    MK_CHECK_INT(t, mk_text_find_page(s, 0, "홍길동", MK_FIND_DISPLAYED | MK_FIND_NO_ALT, &one, &n), MK_OK);      /* the find bar */
    MK_CHECK_INT(t, n, 1);
    mk_text_hits_free(one, n); free(one);
    mk_ocr_forget(s);
    MK_CHECK(t, !mk_ocr_have(s, 0));
    MK_CHECK_INT(t, mk_text_find(s, "홍길동", 0, 0, hits, 4, &n, NULL), MK_OK);
    MK_CHECK_INT(t, n, 0);
    p[0] = W("홍", 20, 30, 32, 42, 0); p[1] = W("길동", 36, 30, 60, 42, 0); p[2] = W("010", 70, 30, 90, 42, 0); p[3] = W("1234", 96, 30, 120, 42, 0); p[4] = W("0018", 126, 30, 150, 42, 0);
    mk_ocr_test_put(s, 0, 0, NULL, p, 5);                                                /* a machine sees spaces in a name and none of the dashes of a number */
    MK_CHECK_INT(t, mk_text_find(s, "홍길동", 0, 0, hits, 4, &n, NULL), MK_OK);
    MK_CHECK_INT(t, n, 1);
    mk_text_hits_free(hits, n);
    MK_CHECK_INT(t, mk_text_find(s, "010-1234-0018", 0, 0, hits, 4, &n, NULL), MK_OK);
    MK_CHECK_INT(t, n, 1);
    if (n == 1) { MK_CHECK(t, hits[0].n_quads == 1 && hits[0].quads[0].ulx < 71 && hits[0].quads[0].urx > 149); mk_text_hits_free(hits, n); }
    mk_close(s);
}

/* an area mark that touches an invisible word in part takes the whole word (its text only), the picture is blanked under the mark only */
static void test_invisible_whole_word(mk_test *t)
{
    mk_session *s = open_scan(t, "ABCDEFGH 12345678");
    mk_textpage *p = NULL;
    mk_quad q;
    mk_mark m;
    mk_json_out res;
    int i, left = 0;
    if (!s) return;
    MK_CHECK_INT(t, mk_text_page(s, 0, MK_TEXT_NO_ALT, &p), MK_OK);
    MK_CHECK(t, p && p->n >= 17 && (p->ch[0].flags & MK_CH_INVISIBLE));
    if (p) mk_text_free(p);
    /* Helvetica 12 pt: 'A' is 8 pt wide, so x 50..82 covers A to D and the edge of E; the rest of the word (F, G, H) lies outside */
    q.ulx = 50; q.uly = 88; q.urx = 82; q.ury = 88; q.llx = 50; q.lly = 104; q.lrx = 82; q.lry = 104;
    memset(&m, 0, sizeof m);
    m.page = 0; m.n_quads = 1; m.quads = &q; m.source_hit = -1;
    mk_json_init(&res);
    MK_CHECK_INT(t, mk_redact_apply_ex(s, &m, 1, NULL, &res, NULL), MK_OK);
    MK_CHECK(t, strstr(mk_json_cstr(&res), "\"invisible_words\":1") != NULL);
    mk_json_free(&res);
    MK_CHECK_INT(t, mk_text_page(s, 0, MK_TEXT_NO_ALT, &p), MK_OK);
    if (p) {
        for (i = 0; i < p->n; i++) if (p->ch[i].cp >= 'A' && p->ch[i].cp <= 'H') left++;
        MK_CHECK_INT(t, left, 0);                                                    /* the whole word is gone ... */
        left = 0;
        for (i = 0; i < p->n; i++) if (p->ch[i].cp >= '1' && p->ch[i].cp <= '8') left++;
        MK_CHECK_INT(t, left, 8);                                                    /* ... and the next word, which the mark did not touch, is not */
        mk_text_free(p);
    }
    mk_close(s);
}


/* the segmentation's results travel with the words: a cut word gives its characters their own boxes, the mask of part of it follows the boxes, the verifier's V1 notices a mark that stops short */
static mk_ocr_word WC(const char *text, float x0, float y0, float x1, float y1, int line, const float *cuts, const unsigned char *lvl)
{
    mk_ocr_word w = W(text, x0, y0, x1, y1, line);
    int m = 0, k;
    const char *p = text;
    while (*p) { mk_utf8_next(&p); m++; }
    w.nch = m;
    w.cb = (float *)malloc((size_t)m * 4 * sizeof *w.cb);
    w.bsure = (unsigned char *)malloc((size_t)m + 1);
    for (k = 0; k < m; k++) {                                       /* char k lies between cuts[k - 1] and cuts[k]: x0 .. cuts[0] .. cuts[m - 2] .. x1 */
        w.cb[4 * k] = k == 0 ? x0 : cuts[k - 1]; w.cb[4 * k + 2] = k == m - 1 ? x1 : cuts[k];
        w.cb[4 * k + 1] = y0; w.cb[4 * k + 3] = y1;
    }
    for (k = 0; k <= m; k++) w.bsure[k] = k == 0 || k == m ? 2 : lvl[k - 1];
    return w;
}

static void test_boxed_word(mk_test *t)
{
    /* "(890524-2807302)": 16 characters; the true cuts are NOT where equal widths would put them (the first character is narrow) */
    float cuts[15] = { 74, 80, 86, 92, 98, 104, 110, 116, 122, 128, 134, 140, 146, 152, 158 };
    unsigned char lvl[15];
    mk_ocr_word w;
    mk_textpage *p;
    mk_span sp[2];
    mk_quad *q = NULL;
    int nq, k;
    for (k = 0; k < 15; k++) lvl[k] = 2;
    lvl[7] = 0;                                                      /* the boundary after the hyphen is a guess */
    w = WC("(890524-2807302)", 70, 40, 162, 52, 0, cuts, lvl);
    p = mk_text_from_ocr(&w, 1, 0, NULL, 300, 200, 300, 200, 1.0f);
    MK_CHECK(t, p != NULL);
    if (p) {
        /* digits 8 to 13 of the number: the last six: characters 9 to 14 of the word, between the cuts at 104 and 158 (characters 1-based: ( 8 9 0 5 2 4 - 2 8 0 7 3 0 2 ) ) */
        MK_CHECK_INT(t, mk_text_search(p, "807302", 0, sp, 2), 1);
        nq = mk_text_quads(p, sp[0].begin, sp[0].end, &q);
        MK_CHECK_INT(t, nq, 1);
        if (nq == 1) {
            float x0 = q[0].ulx < q[0].llx ? q[0].ulx : q[0].llx, x1 = q[0].urx > q[0].lrx ? q[0].urx : q[0].lrx;
            /* "807302" is characters 9 to 14 (0-based 9..14... ) with the cuts at 122 and 158; across a clean gap the box grows by 4 % of the height (12 pt: 0.5 pt) into the neighbour, so it starts at 121.5 and ends at 158.5 + 0 */
            MK_CHECK(t, x0 >= 121.0f && x0 <= 122.0f && x1 >= 157.9f && x1 <= 159.5f);
        }
        free(q);
        mk_text_free(p);
    }
    free(w.cb); free(w.bsure);                                       /* the text is a literal */
}

static void test_verify_ink(mk_test *t)
{
    char pdf[8192];
    size_t n = build_scan(pdf, sizeof pdf, NULL);
    int run;
    for (run = 0; run < 2; run++) {                                  /* run 0: the ink box lies inside the mark; run 1: it sticks out to the right by 6 pt */
        mk_verify_plan *pl = mk_verify_plan_new();
        mk_quad q;
        float box[4] = { 60, 90, run == 0 ? 140.0f : 156.0f, 110 };
        mk_json_out j;
        mk_status st;
        int passed = 0, v1_fail = -1;
        mk_jv *doc;
        const mk_jv *cs;
        size_t i;
        q.ulx = 55; q.uly = 85; q.urx = 150; q.ury = 85; q.llx = 55; q.lly = 115; q.lrx = 150; q.lry = 115;
        MK_CHECK(t, pl != NULL);
        if (!pl) return;
        MK_CHECK_INT(t, mk_vp_add_area(pl, 0, &q, 1, 0), 0);
        MK_CHECK_INT(t, mk_vp_add_seg(pl, 0, box), 0);
        mk_json_init(&j);
        st = mk_verify_image((const unsigned char *)pdf, n, NULL, pl, NULL, &j, NULL, &passed);
        MK_CHECK_INT(t, st, MK_OK);
        doc = mk_json_parse(mk_json_cstr(&j), strlen(mk_json_cstr(&j)), NULL, 0);
        cs = doc ? mk_jv_get(doc, "checks") : NULL;
        for (i = 0; cs && i < mk_jv_size(cs); i++) {
            const mk_jv *c = mk_jv_at(cs, i);
            if (strcmp(mk_jv_str(mk_jv_get(c, "id")), "V1") == 0) v1_fail = strcmp(mk_jv_str(mk_jv_get(c, "status")), "fail") == 0;
        }
        MK_CHECK_INT(t, v1_fail, run == 1);                              /* V1 fails exactly when the ink sticks out of the mark */
        if (run == 1) MK_CHECK(t, strstr(mk_json_cstr(&j), "mark short of the ink") != NULL);
        mk_jv_free(doc);
        mk_json_free(&j);
        mk_verify_plan_free(pl);
    }
}

static void test_probe(mk_test *t)
{
    mk_ocr_caps c;
    MK_CHECK(t, mk_ocr_probe(&c) && c.ok);                                            /* 1.1: the built-in reader is always there */
    MK_CHECK(t, strncmp(c.builtin, "Tesseract 5", 11) == 0);
    if (c.windows) MK_CHECK(t, c.languages[0] != '\0' && c.max_image_dimension >= 1000);
    else MK_CHECK(t, c.why[0] != '\0');                                              /* an absent module says why: never a silent "no" */
}

/* ---- 1.1: the readers on real pixels. The pages are drawn from Helvetica (digits and Latin letters; the font lies in MuPDF), turned into pictures, and the pictures into pages. */

/* A picture of `text` lines (24 pt apart, 14 pt high): 8-bit RGB, w x h pixels at 150 dpi, turned by `quarters` and tilted by `deg`. red: the lines from red_from on are drawn in red, and a
 * red disc lies over the first line. malloc'd. */
static unsigned char *draw_page(mk_test *t, const char *const *lines, int n, int quarters, double deg, int red_from, int disc, int *pw, int *ph)
{
    char pdf[8192], content[4096], c4[4400];
    const char *objs[5];
    size_t len = 0;
    mk_session *s = NULL;
    void *dl = NULL;
    unsigned char *px = NULL, *rgb = NULL;
    int i, w = 0, h = 0;
    double a = deg * 3.14159265358979323846 / 180.0;
    len += (size_t)snprintf(content + len, sizeof content - len, "q %.6f %.6f %.6f %.6f 210 150 cm 1 0 0 1 -210 -150 cm\n", cos(a), -sin(a), sin(a), cos(a));
    for (i = 0; i < n; i++) len += (size_t)snprintf(content + len, sizeof content - len, "%s rg BT /F1 14 Tf 40 %d Td (%s) Tj ET\n", i >= red_from ? "0.85 0.1 0.1" : "0 0 0", 250 - 24 * i, lines[i]);
    if (disc) len += (size_t)snprintf(content + len, sizeof content - len, "0.85 0.1 0.1 RG 3 w 120 235 40 40 re S 130 245 20 20 re S 0.95 0.35 0.35 rg 122 252 36 6 re f\n0 0 0 rg BT /F1 14 Tf 40 250 Td (%s) Tj ET\n", lines[0]);
    snprintf(content + len, sizeof content - len, "Q");
    snprintf(c4, sizeof c4, "<< /Length %d >>\nstream\n%s\nendstream", (int)strlen(content) + 1, content);
    objs[0] = "<< /Type /Catalog /Pages 2 0 R >>"; objs[1] = "<< /Type /Pages /Count 1 /Kids [3 0 R] >>";
    objs[2] = "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 420 300] /Resources << /Font << /F1 5 0 R >> >> /Contents 4 0 R >>";
    objs[3] = c4; objs[4] = "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>";
    MK_CHECK_INT(t, mk_open_memory(pdf, build_doc(pdf, sizeof pdf, objs, NULL, 5), NULL, NULL, &s), MK_OK);
    if (!s) return NULL;
    if (mk_page_display_list(s, 0, &dl) == MK_OK && mk_render_list(s->ctx, dl, 150.0f / 72.0f, 90 * quarters, (mk_rect){ 0, 0, 0, 0 }, &w, &h, &px, NULL) == MK_OK && (rgb = (unsigned char *)malloc((size_t)w * (size_t)h * 3)) != NULL)
        for (i = 0; i < w * h; i++) { rgb[3 * i] = px[4 * i + 2]; rgb[3 * i + 1] = px[4 * i + 1]; rgb[3 * i + 2] = px[4 * i]; }
    free(px);
    if (dl) mk_display_list_free(s, dl);
    mk_close(s);
    *pw = w; *ph = h;
    return rgb;
}

/* A document of n pages that are nothing but these pictures (150 dpi). */
static mk_session *scans(mk_test *t, unsigned char *const *rgb, const int *w, const int *h, int n)
{
    size_t cap = 4096, len = 0, off[64], xref;
    char *b;
    mk_session *s = NULL;
    int i, no = 3;
    for (i = 0; i < n; i++) cap += (size_t)w[i] * (size_t)h[i] * 3 + 1200;
    if (!(b = (char *)malloc(cap))) return NULL;
    len += (size_t)snprintf(b + len, cap - len, "%%PDF-1.7\n");
    off[1] = len; len += (size_t)snprintf(b + len, cap - len, "1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n");
    off[2] = len; len += (size_t)snprintf(b + len, cap - len, "2 0 obj\n<< /Type /Pages /Count %d /Kids [", n);
    for (i = 0; i < n; i++) len += (size_t)snprintf(b + len, cap - len, "%d 0 R ", 3 + 3 * i);
    len += (size_t)snprintf(b + len, cap - len, "] >>\nendobj\n");
    for (i = 0; i < n; i++) {
        float pw = (float)w[i] * 72.0f / 150.0f, ph = (float)h[i] * 72.0f / 150.0f;
        char c[80];
        snprintf(c, sizeof c, "q %.2f 0 0 %.2f 0 0 cm /I Do Q", (double)pw, (double)ph);
        off[no] = len; len += (size_t)snprintf(b + len, cap - len, "%d 0 obj\n<< /Type /Page /Parent 2 0 R /MediaBox [0 0 %.2f %.2f] /Resources << /XObject << /I %d 0 R >> >> /Contents %d 0 R >>\nendobj\n", no, (double)pw, (double)ph, no + 2, no + 1); no++;
        off[no] = len; len += (size_t)snprintf(b + len, cap - len, "%d 0 obj\n<< /Length %d >>\nstream\n%s\nendstream\nendobj\n", no, (int)strlen(c), c); no++;
        off[no] = len; len += (size_t)snprintf(b + len, cap - len, "%d 0 obj\n<< /Type /XObject /Subtype /Image /Width %d /Height %d /ColorSpace /DeviceRGB /BitsPerComponent 8 /Length %d >>\nstream\n", no, w[i], h[i], w[i] * h[i] * 3); no++;
        memcpy(b + len, rgb[i], (size_t)w[i] * (size_t)h[i] * 3); len += (size_t)w[i] * (size_t)h[i] * 3;
        len += (size_t)snprintf(b + len, cap - len, "\nendstream\nendobj\n");
    }
    xref = len;
    len += (size_t)snprintf(b + len, cap - len, "xref\n0 %d\n0000000000 65535 f \n", no);
    for (i = 1; i < no; i++) len += (size_t)snprintf(b + len, cap - len, "%010lu 00000 n \n", (unsigned long)off[i]);
    len += (size_t)snprintf(b + len, cap - len, "trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%lu\n%%%%EOF\n", no, (unsigned long)xref);
    MK_CHECK_INT(t, mk_open_memory(b, len, NULL, NULL, &s), MK_OK);
    free(b);
    return s;
}

static mk_session *one_scan(mk_test *t, const char *const *lines, int n, int quarters, double deg, int red_from, int disc)
{
    int w = 0, h = 0;
    unsigned char *rgb = draw_page(t, lines, n, quarters, deg, red_from, disc, &w, &h);
    mk_session *s = rgb ? scans(t, &rgb, &w, &h, 1) : NULL;
    free(rgb);
    return s;
}

static int in_reading(mk_session *s, int page, int k, const char *what)
{
    mk_textpage *p = mk_ocr_cached_text(s, page, k, NULL, NULL);
    int n = p ? has(p, what) : 0;
    mk_text_free(p);
    return n;
}

static const char *const k_lines[4] = { "Contract No. 2031-7745 of 12 March 2031", "Resident number 850312-1234560", "Telephone 010-1234-5678, extension 902", "Account 110-234-567890 mail kim@example.com" };

static void test_read(mk_test *t)
{
    static const struct { int turn; double deg; } k[] = { { 0, 0.0 }, { 0, 2.7 }, { 1, 0.0 }, { 2, 0.0 }, { 3, -1.6 } };
    int i;
    for (i = 0; i < (int)(sizeof k / sizeof k[0]); i++) {
        mk_session *s = one_scan(t, k_lines, 4, k[i].turn, k[i].deg, 99, 0);
        mk_ocr_opts o;
        mk_ocr_stats st;
        mk_hit h[4];
        int n = 0;
        if (!s) continue;
        memset(&o, 0, sizeof o);
        o.engines = MK_OCR_BUILTIN;
        MK_CHECK_INT(t, mk_ocr_page(s, 0, &o, &st), MK_OK);
        MK_CHECK_INT(t, st.engines, MK_OCR_BUILTIN);
        MK_CHECK_INT(t, st.turn, (4 - k[i].turn) % 4);                                  /* turned back */
        MK_CHECK(t, fabs(st.angle - k[i].deg) < 0.25);
        MK_CHECK(t, st.lines == 4 && !st.partial && !st.cached);
        MK_CHECK(t, in_reading(s, 0, 0, "850312-1234560") == 1 && in_reading(s, 0, 0, "010-1234-5678") == 1 && in_reading(s, 0, 0, "110-234-567890") == 1 && in_reading(s, 0, 0, "kim@example.com") == 1);
        MK_CHECK_INT(t, mk_text_find(s, "010-1234-5678", 0, 0, h, 4, &n, NULL), MK_OK);
        MK_CHECK_INT(t, n, 1);
        if (n == 1) {                                                                  /* the place on the page: the number starts 40 + the width of "Telephone " (70 pt) into the third line, is 95 pt wide, baseline 48 pt below 250 */
            double cx = 0, cy = 0, x = 110 + 47.5 - 210, y = 300 - 202 - 5 - 150, a = k[i].deg * 3.14159265358979323846 / 180.0, X, Y, u, v;
            int q;
            for (q = 0; q < 4; q++) { cx += (double)(&h[0].quads[0].ulx)[2 * q] / 4; cy += (double)(&h[0].quads[0].ulx)[2 * q + 1] / 4; }
            X = x * cos(a) - y * sin(a); Y = x * sin(a) + y * cos(a);                    /* tilted, then turned with the page */
            if (k[i].turn == 1) { u = 150 - Y; v = 210 + X; } else if (k[i].turn == 2) { u = 210 - X; v = 150 - Y; } else if (k[i].turn == 3) { u = 150 + Y; v = 210 - X; } else { u = 210 + X; v = 150 + Y; }
            MK_CHECK(t, fabs(cx - u) < 3 && fabs(cy - v) < 3);
            mk_text_hits_free(h, n);
        }
        MK_CHECK_INT(t, mk_ocr_page(s, 0, &o, &st), MK_OK);
        MK_CHECK_INT(t, st.cached, 1);
        mk_close(s);
    }
}

/* red ink: what lies under a seal is read as if the seal were not there, and what is itself red is read too */
static void test_read_red(mk_test *t)
{
    mk_session *s = one_scan(t, k_lines, 4, 0, 0.0, 2, 1);
    mk_ocr_opts o;
    mk_ocr_stats st;
    mk_hit h[4];
    int n = 0;
    if (!s) return;
    memset(&o, 0, sizeof o);
    o.engines = MK_OCR_BUILTIN;
    MK_CHECK_INT(t, mk_ocr_page(s, 0, &o, &st), MK_OK);
    MK_CHECK_INT(t, in_reading(s, 0, 0, "2031-7745"), 1);                               /* under the seal */
    MK_CHECK_INT(t, in_reading(s, 0, 0, "010-1234-5678"), 0);                           /* red: not in the first reading ... */
    MK_CHECK_INT(t, in_reading(s, 0, MK_OCR_RED, "010-1234-5678"), 1);                  /* ... but in the second */
    MK_CHECK_INT(t, mk_text_find(s, "010-1234-5678", 0, 0, h, 4, &n, NULL), MK_OK);
    MK_CHECK_INT(t, n, 1);
    mk_text_hits_free(h, n);
    mk_close(s);
}

/* the whole document at once: all scans are read, pages with text are left alone, the results do not depend on the number of threads, a stop stops, a change of the document ends it */
static void test_batch(mk_test *t)
{
    unsigned char *rgb[6];
    int w[6], h[6], i, k, r, waits = 0;
    char line[6][40];
    mk_session *s;
    mk_ocr_batch *b;
    mk_ocr_batch_info in;
    mk_ocr_opts o;
    for (i = 0; i < 6; i++) {
        const char *ls[2];
        snprintf(line[i], sizeof line[i], "Resident number %d50312-1234560", i + 1);
        ls[0] = line[i]; ls[1] = "Second line of this page";
        w[i] = h[i] = 0;
        rgb[i] = draw_page(t, ls, 2, 0, 0.0, 99, 0, &w[i], &h[i]);
        if (!rgb[i]) return;
    }
    s = scans(t, rgb, w, h, 6);
    for (i = 0; i < 6; i++) free(rgb[i]);
    if (!s) return;
    for (k = 1; k <= 3; k += 2) {
        memset(&o, 0, sizeof o);
        o.engines = MK_OCR_BUILTIN; o.threads = k;
        MK_CHECK(t, (b = mk_ocr_batch_new(s, NULL, 0, &o, NULL, NULL)) != NULL);
        while ((r = mk_ocr_batch_step(s, b, &in)) != MK_OCR_DONE) if (r == MK_OCR_WAIT) { mk_ocr_batch_wait(b, 200); if (++waits > 3000) break; }
        MK_CHECK(t, r == MK_OCR_DONE && in.total == 6 && in.seen == 6 && in.to_read == 6 && in.read == 6 && in.failed == 0 && !in.stopped && !in.changed);
        mk_ocr_batch_free(b);
        for (i = 0; i < 6; i++) MK_CHECK_INT(t, in_reading(s, i, 0, line[i] + 16), 1);
        b = mk_ocr_batch_new(s, NULL, 0, &o, NULL, NULL);                               /* a second one finds nothing to do */
        while ((r = mk_ocr_batch_step(s, b, &in)) == MK_OCR_MORE) { }
        MK_CHECK(t, r == MK_OCR_DONE && in.to_read == 0 && in.seen == 6);
        mk_ocr_batch_free(b);
        mk_ocr_forget(s);
    }
    b = mk_ocr_batch_new(s, NULL, 0, &o, NULL, NULL);                                   /* stopped after the first step */
    mk_ocr_batch_step(s, b, &in);
    mk_ocr_batch_stop(b);
    MK_CHECK_INT(t, mk_ocr_batch_step(s, b, &in), MK_OCR_DONE);
    MK_CHECK(t, in.stopped && in.read < 6);
    mk_ocr_batch_free(b);
    mk_ocr_forget(s);
    b = mk_ocr_batch_new(s, NULL, 0, &o, NULL, NULL);                                   /* the document changes under it, its pages do not: it goes on */
    mk_ocr_batch_step(s, b, &in);
    MK_CHECK_INT(t, mk_set_metadata(s, "info:Title", "x"), MK_OK);
    while ((r = mk_ocr_batch_step(s, b, &in)) != MK_OCR_DONE) if (r == MK_OCR_WAIT) { mk_ocr_batch_wait(b, 200); if (++waits > 6000) break; }
    MK_CHECK(t, r == MK_OCR_DONE && !in.changed && in.read == 6);
    mk_ocr_batch_free(b);
    MK_CHECK_INT(t, mk_ocr_pages(s, NULL, 0), 6);
    mk_ocr_forget(s);
    b = mk_ocr_batch_new(s, NULL, 0, &o, NULL, NULL);                                   /* a page changes after its picture was taken: nothing of the old pixels is kept, and it is told */
    mk_ocr_batch_step(s, b, &in);
    blank_corner(t, s, 0);
    while ((r = mk_ocr_batch_step(s, b, &in)) != MK_OCR_DONE) if (r == MK_OCR_WAIT) { mk_ocr_batch_wait(b, 200); if (++waits > 9000) break; }
    MK_CHECK(t, r == MK_OCR_DONE && in.changed);
    mk_ocr_batch_free(b);
    MK_CHECK(t, !mk_ocr_have(s, 0) && mk_ocr_have(s, 1) && mk_ocr_pages(s, NULL, 0) == 5);
    mk_close(s);
}

/* the readings stand side by side: what only one of them has right is found, what both have is one hit, and a mark is checked against the ink of the reading that it names */
/* One reading has a number that is whole but uncertain, another has it nearly right and is surer of it: the place is ticked. */
static void test_surer_misread(mk_test *t)
{
    mk_session *s = open_scan(t, NULL);
    mk_ocr_word a = W("820605.2510134", 20, 30, 118, 42, 0), b = W("820605-25101E4", 20, 30, 118, 42, 0);
    mk_pii_opts o;
    mk_hit *h = NULL;
    mk_pii_info *x = NULL;
    mk_pii_run run;
    int n = 0, i, low = 0;
    if (!s) return;
    MK_CHECK_INT(t, mk_ocr_test_put(s, 0, 0, NULL, &a, 1), 0);
    MK_CHECK_INT(t, mk_ocr_test_put(s, 0, MK_OCR_WIN, NULL, &b, 1), 0);
    mk_pii_opts_init(&o);
    o.types = 1u << MK_PII_RRN;
    memset(&run, 0, sizeof run);
    MK_CHECK_INT(t, mk_pii_scan_ex(s, &o, &run, &h, &x, &n, NULL, NULL), MK_OK);
    for (i = 0; i < n; i++) low += h[i].conf < MK_CONF_MEDIUM;
    MK_CHECK(t, n >= 1 && low == 0);
    mk_pii_free(h, n); free(x); mk_pii_run_free(&run);
    mk_close(s);
}

/* Bands a little thicker than a rule, with a dotted edge: thousands of runs that all end at the same place. This took 31 to 40 s. */
static void test_thick_bands(mk_test *t)
{
    const int w = 4900, h = 4900;
    unsigned char *g = (unsigned char *)malloc((size_t)w * (size_t)h);
    mk_ink_line *l = NULL;
    int x, y, r, left = 0;
    double t0;
    if (!g) { MK_CHECK(t, 0); return; }
    memset(g, 255, (size_t)w * (size_t)h);
    for (y = 0; y + 14 < h; y += 14) {
        for (x = 0; x < w; x += 2) g[(size_t)y * (size_t)w + (size_t)x] = 0;
        for (r = 1; r < 12; r++) memset(g + (size_t)(y + r) * (size_t)w, 0, (size_t)w);
    }
    t0 = mk_os_now_ms();
    MK_CHECK(t, mk_ink_lines(g, w, h, 100, 2000, &l, &left) >= 0);
    MK_CHECK(t, mk_os_now_ms() - t0 < 15000.0);
    free(l); free(g);
}

static void test_two_readings(mk_test *t)
{
    static const float cuts[13] = { 27, 34, 41, 48, 55, 62, 69, 76, 83, 90, 97, 104, 111 };
    static const mk_ocr_map tilt = { 0.999391f, 0.034899f, -0.034899f, 0.999391f, 3.6f, -5.1f };       /* 2 degrees */
    unsigned char lvl[13];
    mk_session *s = open_scan(t, NULL);
    mk_ocr_word a, b, c;
    mk_pii_opts o;
    mk_hit *h = NULL;
    mk_pii_info *x = NULL;
    mk_pii_run run;
    float *bx = NULL;
    int n = 0, i, n1 = 0, n2 = 0;
    if (!s) return;
    memset(lvl, 2, sizeof lvl);
    a = WC("901231-1234567", 20, 30, 118, 42, 0, cuts, lvl);
    b = WC("901231-1284567", 20, 30, 118, 42, 0, cuts, lvl);
    c = W("010-9999-0000", 20, 60, 98, 72, 1);
    MK_CHECK_INT(t, mk_ocr_test_put(s, 0, 0, &tilt, &a, 1), 0);
    {
        mk_ocr_word two[2];
        two[0] = b; two[1] = c;
        MK_CHECK_INT(t, mk_ocr_test_put(s, 0, MK_OCR_WIN, &tilt, two, 2), 0);
    }
    mk_pii_opts_init(&o);
    o.types = (1u << MK_PII_RRN) | (1u << MK_PII_PHONE);
    memset(&run, 0, sizeof run);
    MK_CHECK_INT(t, mk_pii_scan_ex(s, &o, &run, &h, &x, &n, NULL, NULL), MK_OK);
    for (i = 0; i < n; i++) {
        if (h[i].type != MK_PII_RRN || !h[i].normalized) continue;
        if (strstr(h[i].normalized, "1234567")) {
            n1++;
            MK_CHECK(t, h[i].n_quads == 1 && h[i].quads[0].ury > h[i].quads[0].uly + 2.5f);                /* the quad follows the tilt of the page */
            MK_CHECK_INT(t, mk_ocr_char_boxes(s, 0, h[i].quads, h[i].n_quads, "901231-1234567", &bx), 14);
            free(bx);
        }
        n2 += strstr(h[i].normalized, "1284567") != NULL;
    }
    MK_CHECK(t, n1 == 1 && n2 == 1);
    MK_CHECK_INT(t, n, 3);                                                              /* two readings of one number, and the telephone number that only the second reader saw */
    mk_pii_free(h, n); free(x); mk_pii_run_free(&run);
    free(a.cb); free(a.bsure); free(b.cb); free(b.bsure);
    mk_close(s);
}

/* two readings cut one number differently: the mark of the one (Windows' here) covers what sticks out in the other (up to 0.6 of the height), and the copy passes; a character further out is not this mark's */
static void test_cut_apart(mk_test *t)
{
    static const float cuts[13] = { 27, 34, 41, 48, 55, 62, 69, 76, 83, 90, 97, 104, 111 };
    unsigned char lvl[13];
    int run;
    memset(lvl, 2, sizeof lvl);
    for (run = 0; run < 2; run++) {
        mk_session *s = open_scan(t, NULL);
        mk_ocr_word a, b;
        mk_redact_opts o;
        mk_verify_plan *pl = NULL;
        mk_quad q = { 20, 30, 118, 30, 20, 42, 118, 42 };
        mk_mark m;
        float right = 0;
        int i;
        if (!s) return;
        a = WC("901231-1234567", 20, 30, 118, 42, 0, cuts, lvl);
        b = WC("901231-1234567", 20, 30, run == 0 ? 121.0f : 130.0f, 42, 0, cuts, lvl);
        MK_CHECK_INT(t, mk_ocr_test_put(s, 0, 0, NULL, &b, 1), 0);
        MK_CHECK_INT(t, mk_ocr_test_put(s, 0, MK_OCR_WIN, NULL, &a, 1), 0);
        memset(&o, 0, sizeof o); memset(&m, 0, sizeof m);
        o.plan_out = &pl;
        m.page = 0; m.quads = &q; m.n_quads = 1; m.source_hit = 1; m.expect_gone = "9012311234567";
        MK_CHECK_INT(t, mk_redact_apply_ex(s, &m, 1, &o, NULL, NULL), MK_OK);
        MK_CHECK(t, pl != NULL && pl->n_area == 1);
        for (i = 0; pl && pl->n_area == 1 && i < pl->area[0].n; i++) right = fmaxf(right, pl->area[0].q[i].urx);
        MK_CHECK(t, run == 0 ? right > 120.5f && right < 122.0f : right < 119.0f);
        mk_verify_plan_free(pl);
        free(a.cb); free(a.bsure); free(b.cb); free(b.bsure);
        mk_close(s);
    }
}

/* 1.1: one reading ends a name too early (or begins it too late), another has it whole. A mark that covers a part of a place is no reason to leave the rest of it out; one that covers all of it is. */
typedef struct { int n; float x0, x1; } reach_t;
static int note_reach(void *user, int page0, const mk_quad *q, int n)
{
    reach_t *r = (reach_t *)user;
    (void)page0;
    if (r->n == 0 || q[0].ulx < r->x0) r->x0 = q[0].ulx;
    if (r->n == 0 || q[n - 1].urx > r->x1) r->x1 = q[n - 1].urx;
    r->n++;
    return 0;
}

static void test_remaining_readings(mk_test *t)
{
    static const struct { const char *what, *first; float x0, x1; int places; } c[] = {
        { "the end is missing", "이민", 20, 44, 2 },
        { "the beginning is missing", "민정", 32, 56, 2 },
        { "both have it whole", "이민정", 19.5f, 56.5f, 1 },
    };
    int i;
    for (i = 0; i < 3; i++) {
        mk_session *s = open_scan(t, NULL);
        mk_ocr_word a = W(c[i].first, c[i].x0, 30, c[i].x1, 42, 0), b = W("이민정", 20, 30, 56, 42, 0);
        mk_verify_plan *p = mk_verify_plan_new();
        reach_t r;
        int page = 0;
        if (!s) return;
        MK_CHECK_INT(t, mk_ocr_test_put(s, 0, 0, NULL, &a, 1), 0);
        MK_CHECK_INT(t, mk_ocr_test_put(s, 0, MK_OCR_WIN, NULL, &b, 1), 0);
        mk_vp_add_expect(p, "이민정", "name");
        mk_vp_add_expect(p, "이민", "name");
        mk_vp_add_expect(p, "민정", "name");
        memset(&r, 0, sizeof r);
        MK_CHECK_INT(t, mk_verify_plan_remaining(s, p, &page, 1, note_reach, &r), MK_OK);
        MK_CHECK_STR(t, r.x0 < 21 && r.x1 > 55 ? "" : c[i].what, "");
        MK_CHECK_INT(t, r.n, c[i].places);
        mk_verify_plan_free(p);
        mk_close(s);
    }
}

/* 1.1: the same for a confirmed name that is looked for in the whole document: a shorter name that one reading has at the place does not stand for the whole one. */
static void test_confirmed_whole(mk_test *t)
{
    mk_session *s = open_scan(t, NULL);
    mk_ocr_word a[6], b[6];
    mk_pii_opts o;
    mk_hit *h = NULL;
    int n = 0, i;
    float x1 = 0;
    if (!s) return;
    a[0] = W("성명:", 20, 30, 50, 42, 0); a[1] = W("이민정", 54, 30, 90, 42, 0);
    a[2] = W("성명:", 20, 60, 50, 72, 1); a[3] = W("이민", 54, 60, 78, 72, 1);
    b[0] = a[0]; b[1] = a[1]; b[2] = a[2]; b[3] = a[3];
    a[4] = W("성명:", 86, 90, 116, 102, 2); a[5] = W("이민", 120, 90, 144, 102, 2);                    /* only the first reading knows by the label that a name stands here */
    b[4] = W("싱멍;", 86, 90, 116, 102, 2); b[5] = W("이민정", 120, 90, 156, 102, 2);
    MK_CHECK_INT(t, mk_ocr_test_put(s, 0, 0, NULL, a, 6), 0);
    MK_CHECK_INT(t, mk_ocr_test_put(s, 0, MK_OCR_WIN, NULL, b, 6), 0);
    mk_pii_opts_init(&o);
    o.types = 1u << MK_PII_NAME;
    MK_CHECK_INT(t, mk_pii_scan(s, &o, &h, &n, NULL, NULL), MK_OK);
    for (i = 0; i < n; i++) if (h[i].checked && h[i].n_quads == 1 && h[i].quads[0].ulx > 110 && h[i].quads[0].urx > x1) x1 = h[i].quads[0].urx;
    MK_CHECK(t, x1 > 155);
    mk_pii_free(h, n);
    mk_close(s);
}

const mk_test_case mk_tests_ocr[] = {
    { "ocr.words", test_words },
    { "ocr.scan_and_stale", test_scan_and_stale },
    { "ocr.kept_while_same", test_kept_while_same },
    { "ocr.scan_and_layer", test_scan_and_layer },
    { "ocr.find_and_forget", test_find_and_forget },
    { "ocr.invisible_whole_word", test_invisible_whole_word },
    { "ocr.boxed_word", test_boxed_word },
    { "ocr.verify_ink", test_verify_ink },
    { "ocr.probe", test_probe },
    { "ocr.read", test_read },
    { "ocr.read_red", test_read_red },
    { "ocr.batch", test_batch },
    { "ocr.two_readings", test_two_readings },
    { "ocr.cut_apart", test_cut_apart },
    { "ocr.surer_misread", test_surer_misread },
    { "ocr.thick_bands", test_thick_bands },
    { "ocr.remaining_readings", test_remaining_readings },
    { "ocr.confirmed_whole", test_confirmed_whole },
    { NULL, NULL },
};
