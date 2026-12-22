/* mk_test_ocr.c: in-process tests of the OCR module's parts that need no Windows recogniser (suite "ocr", WP-2.5, design 5.4.5, 8.1 layer L1).
 * Recognised words are put into the session's cache by hand (mk_ocr_test_put): the index built from them, the joining of a number that the engine cut, the scan that reads the
 * index of a scanned page and no other, the stale rule, the find through it, and the whole-word removal of an invisible layer (decision of WP-2.5). The engine itself (reading
 * pixels, language, timing) is tested through the CLI in tests/suites/t_scan.py, on a PC that has one. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_priv.h"
#include "mk_text.h"
#include "mk_ocr.h"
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
    p = mk_text_from_ocr(w, 7, 0, 300, 200, 1.0f);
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
    MK_CHECK_INT(t, mk_ocr_test_put(s, 0, w, 3), 0);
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
    /* the document changes: the index is stale and is not read */
    MK_CHECK_INT(t, mk_set_metadata(s, "info:Title", "x"), MK_OK);
    MK_CHECK(t, !mk_ocr_have(s, 0) && mk_ocr_pages(s, NULL, 0) == 0);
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
    MK_CHECK_INT(t, mk_ocr_test_put(s, 0, w, 2), 0);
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
    MK_CHECK_INT(t, mk_ocr_test_put(s, 0, w, 1), 0);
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
    mk_ocr_word w[1];
    mk_hit hits[4];
    int n = 0;
    if (!s) return;
    w[0] = W("홍길동", 20, 30, 60, 42, 0);
    mk_ocr_test_put(s, 0, w, 1);
    MK_CHECK_INT(t, mk_text_find(s, "홍길동", 0, 0, hits, 4, &n, NULL), MK_OK);
    MK_CHECK_INT(t, n, 1);
    if (n == 1) { MK_CHECK(t, (hits[0].flags & MK_HIT_FROM_IMAGE) != 0); mk_text_hits_free(hits, n); }
    mk_ocr_forget(s);
    MK_CHECK(t, !mk_ocr_have(s, 0));
    MK_CHECK_INT(t, mk_text_find(s, "홍길동", 0, 0, hits, 4, &n, NULL), MK_OK);
    MK_CHECK_INT(t, n, 0);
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
    p = mk_text_from_ocr(&w, 1, 0, 300, 200, 1.0f);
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
    int ok = mk_ocr_probe(&c);
    MK_CHECK(t, ok == c.ok);
    if (ok) MK_CHECK(t, c.languages[0] != '\0' && c.max_image_dimension >= 1000);
    else MK_CHECK(t, c.why[0] != '\0');                                              /* an absent module says why: never a silent "no" */
}

const mk_test_case mk_tests_ocr[] = {
    { "ocr.words", test_words },
    { "ocr.scan_and_stale", test_scan_and_stale },
    { "ocr.scan_and_layer", test_scan_and_layer },
    { "ocr.find_and_forget", test_find_and_forget },
    { "ocr.invisible_whole_word", test_invisible_whole_word },
    { "ocr.boxed_word", test_boxed_word },
    { "ocr.verify_ink", test_verify_ink },
    { "ocr.probe", test_probe },
    { NULL, NULL },
};
