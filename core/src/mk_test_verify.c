/* mk_test_verify.c: in-process tests of the verifier (suite "verify", WP-1.8, design 5.6, 8.1 layer L1).
 * Small documents are built in memory (Helvetica text, a black box, a second revision, a literal string in a content stream) and run through mk_verify_image: the
 * tolerant search and its boundary rule, kept-by-choice, the area checks, the revision count, the raw scan and the refusals. The corpus-based T-VER tests are in tests/suites/t_ver.py. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_priv.h"
#include "mk_verify.h"
#include "mk_verify_int.h"

static size_t build_doc(char *buf, size_t cap, const char *content, int extra_revision)
{
    const char *objs[5] = { "<< /Type /Catalog /Pages 2 0 R >>", "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
                            "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 200] /Resources << /Font << /F1 5 0 R >> >> /Contents 4 0 R >>", NULL,
                            "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>" };
    char c4[8192];
    size_t len = 0, xref, off[6];
    int i;
    snprintf(c4, sizeof c4, "<< /Length %d >>\nstream\n%s\nendstream", (int)strlen(content) + 1, content);
    objs[3] = c4;
    len += (size_t)snprintf(buf + len, cap - len, "%%PDF-1.7\n");
    for (i = 0; i < 5; i++) { off[i] = len; len += (size_t)snprintf(buf + len, cap - len, "%d 0 obj\n%s\nendobj\n", i + 1, objs[i]); }
    xref = len;
    len += (size_t)snprintf(buf + len, cap - len, "xref\n0 6\n0000000000 65535 f \n");
    for (i = 0; i < 5; i++) len += (size_t)snprintf(buf + len, cap - len, "%010lu 00000 n \n", (unsigned long)off[i]);
    len += (size_t)snprintf(buf + len, cap - len, "trailer\n<< /Size 6 /Root 1 0 R >>\nstartxref\n%lu\n%%%%EOF\n", (unsigned long)xref);
    if (extra_revision) {                                    /* a second revision that only restates the catalogue: the first one is still inside the file */
        size_t o6 = len, x2;
        len += (size_t)snprintf(buf + len, cap - len, "6 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n");
        x2 = len;
        len += (size_t)snprintf(buf + len, cap - len, "xref\n6 1\n%010lu 00000 n \ntrailer\n<< /Size 7 /Root 6 0 R /Prev %lu >>\nstartxref\n%lu\n%%%%EOF\n", (unsigned long)o6, (unsigned long)xref, (unsigned long)x2);
    }
    return len;
}

typedef struct { mk_jv *doc; int passed; } vres;

static int run(const char *content, int rev, mk_verify_plan *pl, vres *r)
{
    char pdf[16384];
    size_t n = build_doc(pdf, sizeof pdf, content, rev);
    mk_json_out j;
    mk_status st;
    mk_json_init(&j);
    st = mk_verify_image((const unsigned char *)pdf, n, NULL, pl, NULL, &j, NULL, &r->passed);
    r->doc = st == MK_OK ? mk_json_parse(mk_json_cstr(&j), strlen(mk_json_cstr(&j)), NULL, 0) : NULL;
    mk_json_free(&j);
    return st == MK_OK && r->doc != NULL;
}

static const char *chk(const vres *r, const char *id)
{
    const mk_jv *cs = mk_jv_get(r->doc, "checks");
    size_t i;
    for (i = 0; cs && i < mk_jv_size(cs); i++) {
        const mk_jv *c = mk_jv_at(cs, i);
        if (strcmp(mk_jv_str(mk_jv_get(c, "id")), id) == 0) return mk_jv_str(mk_jv_get(c, "status"));
    }
    return "?";
}

static const char *TEXT = "BT /F1 12 Tf 20 150 Td (Tel 010-1234-5678 end) Tj 0 -20 Td (Ref 1,234,567,890 and 02-123-4567) Tj 0 -20 Td (Hong) Tj 0 -14 Td (Gildong here) Tj ET";

static void t_plan(mk_test *t)
{
    mk_verify_plan *p = mk_verify_plan_new();
    vres r;
    MK_CHECK(t, p != NULL);
    MK_CHECK_INT(t, mk_vp_add_expect(p, "abc", ""), 0);
    MK_CHECK_INT(t, mk_vp_add_expect(p, "def", ""), 1);
    MK_CHECK_INT(t, mk_vp_add_expect(p, "abc", "rrn"), 0);                    /* distinct strings: the same string is the same target */
    MK_CHECK_INT(t, mk_vp_add_expect(p, "", ""), -1);
    mk_verify_plan_free(p);
    p = mk_verify_plan_new();                                                  /* a plan that names nothing is not a pass */
    MK_CHECK(t, run(TEXT, 0, p, &r));
    MK_CHECK(t, !r.passed);
    mk_jv_free(r.doc);
    mk_verify_plan_free(p);
}

static void t_search(mk_test *t)
{
    static const struct { const char *s; int found; } k[] = {
        { "01012345678", 1 },          /* the whole number, dashes tolerated */
        { "010-1234-5678", 1 },        /* as typed */
        { "12345678", 0 },             /* part of a longer number reached across a dash: not found */
        { "234567", 0 },               /* "010-1234-5678" and "1,234,567": no contiguous run */
        { "1234567890", 0 },           /* commas are not separators */
        { "021234567", 1 },            /* 02-123-4567 */
        { "hong gildong", 1 },         /* a name across two lines, in any case */
        { "tel 010", 1 },
        { "nothing like this", 0 },
    };
    size_t i;
    for (i = 0; i < sizeof k / sizeof *k; i++) {
        mk_verify_plan *p = mk_verify_plan_new();
        vres r;
        mk_vp_add_expect(p, k[i].s, "");
        MK_CHECK(t, run(TEXT, 0, p, &r));
        if (!r.doc) { mk_verify_plan_free(p); continue; }
        if (strcmp(chk(&r, "V2"), k[i].found ? "fail" : "pass") != 0) fprintf(stderr, "verify.search: '%s' gave V2 %s\n", k[i].s, chk(&r, "V2"));
        MK_CHECK_STR(t, chk(&r, "V2"), k[i].found ? "fail" : "pass");
        MK_CHECK(t, r.passed == !k[i].found || strcmp(chk(&r, "V8"), "fail") == 0);
        mk_jv_free(r.doc);
        mk_verify_plan_free(p);
    }
}

/* 1.1: the back half of a resident registration number is looked for by itself and at the end of the whole number, in the text (V2) and in the bytes of the file (V8); the digits of another number that happen to be the same are
 * not its rest. A string that the person typed is looked for wherever it stands. */
static void t_half(mk_test *t)
{
    static const struct { const char *text; int found, typed; } k[] = {
        { "Reg. 750927-2590727 here", 1, 1 }, { "Reg. 7509272590727 here", 1, 1 }, { "Reg. 2590727 here", 1, 1 }, { "Reg. 2 5 9 0 7 2 7 here", 1, 1 },
        { "A 750927-2 and B 590727-1034567", 0, 0 }, { "Account 12590727", 0, 1 }, { "Account 25907271", 0, 1 }, { "Sum 1002590727 won", 0, 1 }, { "Tel 259-0727", 0, 1 } };
    size_t i;
    int typed;
    for (i = 0; i < sizeof k / sizeof *k; i++) for (typed = 0; typed < 2; typed++) {
        mk_verify_plan *p = mk_verify_plan_new();
        char content[200];
        vres r;
        int want = typed ? k[i].typed : k[i].found;
        if (typed) mk_vp_mark_global(p, "2590727"); else mk_vp_add_expect(p, "2590727", "rrn");
        snprintf(content, sizeof content, "BT /F1 12 Tf 20 150 Td (%s) Tj ET", k[i].text);
        MK_CHECK(t, run(content, 0, p, &r));
        if (r.doc) {
            if (strcmp(chk(&r, "V2"), want ? "fail" : "pass") != 0) fprintf(stderr, "verify.half: '%s'%s gave V2 %s\n", k[i].text, typed ? " (typed)" : "", chk(&r, "V2"));
            MK_CHECK_STR(t, chk(&r, "V2"), want ? "fail" : "pass");
            if (!typed) MK_CHECK_STR(t, chk(&r, "V8"), want ? "fail" : "pass");
            mk_jv_free(r.doc);
        }
        mk_verify_plan_free(p);
    }
}

static void t_kept(mk_test *t)
{
    mk_verify_plan *p = mk_verify_plan_new(), *p2 = mk_verify_plan_new();
    mk_quad over = { 15, 38, 150, 38, 15, 56, 150, 56 }, elsewhere = { 15, 120, 150, 120, 15, 130, 150, 130 };    /* the first line is at y 50 from the top (200 - 150) */
    vres r;
    mk_vp_add_expect(p, "01012345678", "phone");
    mk_vp_add_kept(p, 0, &over, 1, "page", "01012345678");
    MK_CHECK(t, run(TEXT, 0, p, &r));
    MK_CHECK_STR(t, chk(&r, "V2"), "pass");
    MK_CHECK_INT(t, (int)mk_jv_num(mk_jv_get(r.doc, "kept_by_choice")), 1);
    MK_CHECK(t, r.passed);
    mk_jv_free(r.doc);
    mk_vp_add_expect(p2, "01012345678", "phone");
    mk_vp_add_kept(p2, 0, &elsewhere, 1, "page", "01012345678");                 /* a kept entry somewhere else excuses nothing */
    MK_CHECK(t, run(TEXT, 0, p2, &r));
    MK_CHECK_STR(t, chk(&r, "V2"), "fail");
    MK_CHECK(t, !r.passed);
    mk_jv_free(r.doc);
    mk_verify_plan_free(p); mk_verify_plan_free(p2);
}

/* 1.1: what a second redaction marks is no longer left on purpose; other places, other pages and other values are. */
static void t_unkeep(mk_test *t)
{
    mk_verify_plan *p = mk_verify_plan_new();
    mk_quad line = { 15, 38, 150, 38, 15, 56, 150, 56 }, part = { 20, 40, 60, 40, 20, 54, 60, 54 }, below = { 15, 60, 150, 60, 15, 78, 150, 78 };
    vres r;
    mk_vp_add_expect(p, "01012345678", "phone");
    mk_vp_add_kept(p, 0, &line, 1, "page", "01012345678");
    mk_vp_add_kept(p, -1, NULL, 0, "outline:a", "01012345678");
    mk_vp_add_kept(p, -1, NULL, 0, "outline:b", "01012345678");
    mk_verify_plan_unkeep(p, 0, &below, 1, NULL, NULL);
    mk_verify_plan_unkeep(p, 1, &line, 1, NULL, NULL);
    mk_verify_plan_unkeep(p, -1, NULL, 0, "outline:a", "01099999999");
    MK_CHECK_INT(t, p->n_kept, 3);
    mk_verify_plan_unkeep(p, -1, NULL, 0, "outline:a", "01012345678");
    MK_CHECK_INT(t, p->n_kept, 2);
    MK_CHECK(t, run(TEXT, 0, p, &r));
    MK_CHECK_STR(t, chk(&r, "V2"), "pass");
    mk_jv_free(r.doc);
    mk_verify_plan_unkeep(p, 0, &part, 1, NULL, NULL);                           /* a mark over a part of it is enough */
    MK_CHECK_INT(t, p->n_kept, 1);
    MK_CHECK_STR(t, p->kept[0].where, "outline:b");
    MK_CHECK(t, run(TEXT, 0, p, &r));
    MK_CHECK_STR(t, chk(&r, "V2"), "fail");
    mk_jv_free(r.doc);
    mk_verify_plan_unkeep(NULL, 0, &line, 1, NULL, NULL);
    mk_verify_plan_free(p);
}

/* 1.1: a plan with thousands of strings: the same string is the same target, every one is found where it stands, and the later of two that begin at one place is the one that is named. */
static void t_many(mk_test *t)
{
    mk_verify_plan *p = mk_verify_plan_new(), *c;
    mk_pfind *f;
    const char *far = "5000 - - - - - - - - - - 123 and 5001042 and 50010421 and 7007007";
    int i, n, b[8], e[8], tg[8];
    char s[24];
    for (i = 0; i < 5000; i++) { snprintf(s, sizeof s, "%07d", 5000000 + i); MK_CHECK_INT(t, mk_vp_add_expect(p, s, ""), i); }
    for (i = 0; i < 5000; i += 7) { snprintf(s, sizeof s, "%07d", 5000000 + i); MK_CHECK_INT(t, mk_vp_add_expect(p, s, ""), i); }
    MK_CHECK_INT(t, mk_vp_add_expect(p, "50010421", ""), 5000);
    MK_CHECK_INT(t, p->n_expect, 5001);
    MK_CHECK_INT(t, mk_verify_plan_add_expect(p, "7007007"), MK_OK);               /* any string after the first was called a failure */
    c = mk_verify_plan_copy(p);
    MK_CHECK_INT(t, mk_vp_add_expect(c, "5000123", ""), 123);                      /* a copy finds its strings too, and has a list of its own */
    MK_CHECK_INT(t, mk_vp_add_expect(c, "nothing like this", ""), 5002);
    MK_CHECK_INT(t, p->n_expect, 5002);
    f = mk_pfind_new((const char *const *)p->expect, p->n_expect, NULL);
    n = mk_pfind_spans(f, far, b, e, tg, 8);
    MK_CHECK_INT(t, n, 3);                                                         /* "5001042" of the longer number is a part of it, and a half of a number has to stand by itself */
    MK_CHECK_INT(t, tg[0], 1042); MK_CHECK_INT(t, tg[1], 5000); MK_CHECK_INT(t, tg[2], 5001);
    mk_pfind_free(f);
    mk_verify_plan_free(c); mk_verify_plan_free(p);
}

/* 1.1: four hundred notes about what was left on purpose filled the list of the findings; the failure after them was neither listed nor counted, and the result was a pass. */
static void t_full_list(mk_test *t)
{
    mk_verify_plan *p = mk_verify_plan_new();
    mk_quad top = { 0, 0, 300, 0, 0, 100, 300, 100 };
    char body[6000];
    const mk_jv *f, *last;
    size_t w = 0, n;
    vres r;
    int i;
    w += (size_t)snprintf(body + w, sizeof body - w, "BT /F1 1 Tf 5 190 Td 1 TL");
    for (i = 0; i < 60; i++) w += (size_t)snprintf(body + w, sizeof body - w, " (7777 7777 7777 7777 7777 7777 7777 7777) '");
    for (i = 0; i < 2; i++) w += (size_t)snprintf(body + w, sizeof body - w, " 0 %d Td (a 7777 b) Tj", i ? -10 : -80);
    snprintf(body + w, sizeof body - w, " ET");
    mk_vp_add_expect(p, "7777", "");
    mk_vp_add_kept(p, 0, &top, 1, "page", "7777");
    MK_CHECK(t, run(body, 0, p, &r));
    MK_CHECK(t, !r.passed);
    MK_CHECK_STR(t, chk(&r, "V2"), "fail");
    f = mk_jv_get(r.doc, "findings"); n = mk_jv_size(f);
    MK_CHECK_INT(t, (int)n, 400);
    last = mk_jv_at(f, n - 1);
    MK_CHECK_STR(t, mk_jv_str(mk_jv_get(last, "severity")), "fail");
    MK_CHECK(t, mk_jv_num(mk_jv_get(r.doc, "remaining")) >= 2);
    MK_CHECK(t, mk_jv_num(mk_jv_get(r.doc, "findings_not_listed")) > 0);
    MK_CHECK_INT(t, (int)mk_jv_size(mk_jv_get(r.doc, "fail_pages")), 1);
    MK_CHECK_INT(t, (int)mk_jv_num(mk_jv_at(mk_jv_get(r.doc, "fail_pages"), 0)), 1);
    MK_CHECK_INT(t, (int)mk_jv_size(mk_jv_get(r.doc, "fail_pages_ocr")), 0);
    mk_jv_free(r.doc);
    mk_verify_plan_free(p);
}

typedef struct { int n, nq; float x0, x1; } left_t;
static int note_left(void *user, int page0, const mk_quad *q, int n) { left_t *l = (left_t *)user; (void)page0; l->n++; l->nq += n; l->x0 = q[0].ulx; l->x1 = q[n - 1].urx; return 0; }

/* 1.1: what "mark all remaining" marks: what the check would name, and not what was left on purpose. */
static void t_remaining(mk_test *t)
{
    const char *body = "BT /F1 12 Tf 20 150 Td (Tel 010-1234-5678 end) Tj 0 -40 Td (Tel 010-1234-5678 end) Tj 0 -40 Td (Hong) Tj 0 -14 Td (Gildong here) Tj ET";
    char pdf[8192];
    size_t len = build_doc(pdf, sizeof pdf, body, 0);
    mk_session *s = NULL;
    mk_verify_plan *p = mk_verify_plan_new(), *w;
    mk_quad first = { 15, 38, 150, 38, 15, 56, 150, 56 };
    left_t l;
    int page = 0;
    MK_CHECK_INT(t, mk_open_memory((const unsigned char *)pdf, len, NULL, NULL, &s), MK_OK);
    mk_vp_add_expect(p, "01012345678", "phone");
    memset(&l, 0, sizeof l);
    MK_CHECK_INT(t, mk_verify_plan_remaining(s, p, &page, 1, note_left, &l), MK_OK);
    MK_CHECK_INT(t, l.n, 2);
    MK_CHECK(t, l.x0 > 40 && l.x0 < 48 && l.x1 > 110 && l.x1 < 130);               /* the number, not the words beside it */
    mk_vp_add_kept(p, 0, &first, 1, "page", "01012345678");
    mk_vp_add_expect(p, "hong gildong", "name");
    mk_vp_add_area(p, 0, &first, 1, 0);
    memset(&l, 0, sizeof l);
    MK_CHECK_INT(t, mk_verify_plan_remaining(s, p, &page, 1, note_left, &l), MK_OK);
    MK_CHECK_INT(t, l.n, 2);                                                       /* the second number and the name */
    MK_CHECK_INT(t, l.nq, 3);                                                      /* the name stands on two lines */
    w = mk_verify_plan_words(p);
    MK_CHECK(t, w && w->n_area == 0 && w->n_expect == 2 && w->n_kept == 1 && p->n_area == 1);
    mk_verify_plan_free(w); mk_verify_plan_free(p);
    mk_close(s);
}

/* 1.1: of two strings that begin at one place the longer one is taken, whichever comes first in the list, and one that begins inside another and ends behind it is taken as well: what is marked, or
 * replaced in a title, leaves no letter of either. */
static void t_longest(mk_test *t)
{
    static const char *const text = "BT /F1 12 Tf 20 150 Td (Lee Minjung here) Tj ET", *const over = "BT /F1 12 Tf 20 150 Td (Minjung here) Tj ET";
    static const char *const w[4][2] = { { "lee minjung", "lee min" }, { "lee min", "lee minjung" }, { "minju", "njung" }, { "njung", "minju" } };
    char pdf[8192];
    int i;
    for (i = 0; i < 4; i++) {
        const char *body = i < 2 ? text : over, *str = i < 2 ? "Lee Minjung here" : "Minjung here";
        size_t len = build_doc(pdf, sizeof pdf, body, 0);
        mk_session *s = NULL;
        mk_verify_plan *p = mk_verify_plan_new(), *whole = mk_verify_plan_new();
        mk_pfind *f;
        left_t l, all;
        int page = 0, b[4], e[4], tg[4], n, k, end = 0;
        MK_CHECK_INT(t, mk_open_memory((const unsigned char *)pdf, len, NULL, NULL, &s), MK_OK);
        mk_vp_add_expect(whole, i < 2 ? "lee minjung" : "minjung", "name");
        mk_vp_add_expect(p, w[i][0], "name"); mk_vp_add_expect(p, w[i][1], "name");
        memset(&l, 0, sizeof l); memset(&all, 0, sizeof all);
        MK_CHECK_INT(t, mk_verify_plan_remaining(s, whole, &page, 1, note_left, &all), MK_OK);
        MK_CHECK_INT(t, mk_verify_plan_remaining(s, p, &page, 1, note_left, &l), MK_OK);
        MK_CHECK_INT(t, all.n, 1);
        MK_CHECK(t, l.n > 0 && l.x1 > all.x1 - 0.5f);
        f = mk_pfind_new((const char *const *)p->expect, p->n_expect, NULL);
        n = mk_pfind_spans(f, str, b, e, tg, 4);
        for (k = 0; k < n; k++) { MK_CHECK(t, k == 0 || b[k] > b[k - 1]); if (e[k] > end) end = e[k]; }
        MK_CHECK_INT(t, end, i < 2 ? 11 : 7);
        mk_pfind_free(f);
        mk_verify_plan_free(p); mk_verify_plan_free(whole);
        mk_close(s);
    }
}

static void t_areas(mk_test *t)
{
    mk_verify_plan *p = mk_verify_plan_new(), *p2 = mk_verify_plan_new(), *p3 = mk_verify_plan_new();
    const char *boxed = "0 g 20 100 120 20 re f BT /F1 12 Tf 20 150 Td (Tel 010-1234-5678 end) Tj ET";            /* a black box at y 80..100 from the top, text elsewhere */
    mk_quad on_box = { 30, 82, 130, 82, 30, 98, 130, 98 }, on_text = { 20, 38, 140, 38, 20, 54, 140, 54 }, on_white = { 150, 150, 250, 150, 150, 180, 250, 180 };
    vres r;
    mk_vp_add_area(p, 0, &on_box, 1, 0);
    MK_CHECK(t, run(boxed, 0, p, &r));
    MK_CHECK_STR(t, chk(&r, "V1"), "pass");
    MK_CHECK_STR(t, chk(&r, "V4"), "pass");                                    /* the box is black */
    MK_CHECK_STR(t, chk(&r, "V5"), "pass");                                    /* the recorder ignores the box that equals the mark */
    MK_CHECK(t, r.passed);
    mk_jv_free(r.doc);
    mk_vp_add_area(p2, 0, &on_text, 1, 0);
    MK_CHECK(t, run(boxed, 0, p2, &r));
    MK_CHECK_STR(t, chk(&r, "V1"), "fail");                                    /* live text inside the mark */
    MK_CHECK_STR(t, chk(&r, "V4"), "fail");                                    /* and no box over it */
    MK_CHECK_STR(t, chk(&r, "V5"), "fail");
    MK_CHECK(t, !r.passed);
    mk_jv_free(r.doc);
    mk_vp_add_area(p3, 0, &on_white, 1, 0);
    MK_CHECK(t, run(boxed, 0, p3, &r));
    MK_CHECK_STR(t, chk(&r, "V4"), "fail");                                    /* an empty mark is not black: the redaction did not draw its box */
    mk_jv_free(r.doc);
    mk_verify_plan_free(p); mk_verify_plan_free(p2); mk_verify_plan_free(p3);
}

static void t_revisions_and_raw(mk_test *t)
{
    mk_verify_plan *p = mk_verify_plan_new(), *p2 = mk_verify_plan_new();
    vres r;
    mk_vp_add_expect(p, "900101", "");
    MK_CHECK(t, run(TEXT, 1, p, &r));                                          /* two revisions: the second restates the catalogue, the page of the first is still in the file */
    MK_CHECK_STR(t, chk(&r, "V7"), "fail");
    MK_CHECK_STR(t, chk(&r, "V9"), "pass");
    MK_CHECK(t, !r.passed);
    mk_jv_free(r.doc);
    mk_vp_add_expect(p2, "9012311234567", "rrn");
    MK_CHECK(t, run("BT /F1 12 Tf 20 150 Td (Reg. 901231-1234567 here) Tj ET", 0, p2, &r));   /* a literal ASCII string in the content stream: V2 and V8 both see it */
    MK_CHECK_STR(t, chk(&r, "V2"), "fail");
    MK_CHECK_STR(t, chk(&r, "V8"), "fail");
    mk_jv_free(r.doc);
    mk_verify_plan_free(p); mk_verify_plan_free(p2);
}

static void t_refuse(mk_test *t)
{
    mk_verify_plan *p = mk_verify_plan_new();
    mk_json_out j;
    int passed = 1;
    const char *junk = "this is not a pdf";
    mk_vp_add_expect(p, "abc", "");
    mk_json_init(&j);
    MK_CHECK_INT(t, mk_verify_image((const unsigned char *)junk, strlen(junk), NULL, p, NULL, &j, NULL, &passed), MK_OK);
    MK_CHECK(t, !passed);
    MK_CHECK(t, strstr(mk_json_cstr(&j), "\"result\":\"fail\"") != NULL);
    MK_CHECK(t, strstr(mk_json_cstr(&j), "\"id\":\"V9\",\"name\":\"file_sound\",\"status\":\"fail\"") != NULL);
    MK_CHECK_INT(t, mk_verify_image((const unsigned char *)junk, strlen(junk), NULL, NULL, NULL, &j, NULL, &passed), MK_E_ARG);
    mk_json_free(&j);
    mk_verify_plan_free(p);
}

/* V11 (1.0.1): what the second search takes for a number, and what it leaves. "R" a resident number, "P" a telephone number, each with its digits. A "|" stands for the line break of a page */
static void loose(mk_test *t, const char *in, const char *expect)
{
    mk_norm m;
    vloose h[8];
    char got[200] = "";
    int n = 0, i;
    size_t w = 0;
    mk_norm_init(&m);
    if (mk_norm_utf8(&m, in) == 0) { for (i = 0; i < m.n; i++) if (m.lc[i] == '|') m.lc[i] = MK_TOK_LB; }
    n = vk_loose_find(m.lc, m.n, 1u << MK_PII_RRN | 1u << MK_PII_PHONE, h, 8);
    for (i = 0; i < n; i++) w += (size_t)snprintf(got + w, sizeof got - w, "%s%c%s", i ? " " : "", h[i].type == MK_PII_RRN ? 'R' : 'P', h[i].digits);
    mk_norm_free(&m);
    mk_test_check_str(t, got, expect, __FILE__, __LINE__);
}

static mk_rect box_q(const mk_quad *q)
{
    const float *f = &q->ulx;
    mk_rect r = { f[0], f[1], f[0], f[1] };
    int i;
    for (i = 1; i < 4; i++) { if (f[2 * i] < r.x0) r.x0 = f[2 * i]; if (f[2 * i] > r.x1) r.x1 = f[2 * i]; if (f[2 * i + 1] < r.y0) r.y0 = f[2 * i + 1]; if (f[2 * i + 1] > r.y1) r.y1 = f[2 * i + 1]; }
    return r;
}

static int same_box(mk_rect a, mk_rect b) { return a.x0 - b.x0 < 0.2f && b.x0 - a.x0 < 0.2f && a.y0 - b.y0 < 0.2f && b.y0 - a.y0 < 0.2f && a.x1 - b.x1 < 0.2f && b.x1 - a.x1 < 0.2f && a.y1 - b.y1 < 0.2f && b.y1 - a.y1 < 0.2f; }

/* 1.1: the plan between the redaction and its save: its places go with the pages that the organiser moves, turns, takes out and doubles, and lie on the same characters there. */
static void t_moved(mk_test *t)
{
    char pdf[8192];
    size_t len = build_doc(pdf, sizeof pdf, TEXT, 0);
    int turn;
    for (turn = 0; turn < 360; turn += 90) {
        mk_session *s = NULL;
        mk_verify_plan *p = mk_verify_plan_new(), *m;
        mk_plan_entry e[3];
        mk_textpage *x = NULL;
        mk_quad a, k;
        float seg[4];
        int two[2] = { 0, 0 };
        memset(e, 0, sizeof e);
        e[0].blank = 1; e[1].rotate = turn; e[2].rotate = -90;
        MK_CHECK_INT(t, mk_open_memory((const unsigned char *)pdf, len, NULL, NULL, &s), MK_OK);
        MK_CHECK_INT(t, mk_text_page(s, 0, MK_TEXT_NO_ALT, &x), MK_OK);
        a = x->ch[0].quad; k = x->ch[5].quad;
        seg[0] = box_q(&k).x0; seg[1] = box_q(&k).y0; seg[2] = box_q(&k).x1; seg[3] = box_q(&k).y1;
        mk_text_free(x); x = NULL;
        mk_vp_add_expect(p, "01012345678", "phone");
        mk_vp_add_area(p, 0, &a, 1, 0); mk_vp_add_kept(p, 0, &k, 1, "page", "x"); mk_vp_add_kept(p, -1, NULL, 0, "info", "y"); mk_vp_add_seg(p, 0, seg); mk_vp_add_shared(p, two, 1, two + 1, 1);
        mk_verify_plan_options(p, 1, 1);
        m = mk_verify_plan_now(s, p, e, 3);
        MK_CHECK_INT(t, mk_pages_apply(s, e, 3, MK_PAGES_BM_KEEP, NULL), MK_OK);
        MK_CHECK(t, m != NULL);
        MK_CHECK_INT(t, m->n_area, 2); MK_CHECK_INT(t, m->n_kept, 3); MK_CHECK_INT(t, m->n_seg, 2); MK_CHECK_INT(t, m->n_expect, 1); MK_CHECK_INT(t, m->expect_pages, 3);
        MK_CHECK_INT(t, m->n_shared, 1); MK_CHECK_INT(t, m->shared[0].nb, 2);
        MK_CHECK_INT(t, m->area[0].page, 1); MK_CHECK_INT(t, m->area[1].page, 2); MK_CHECK_INT(t, m->kept[1].page, 2); MK_CHECK_INT(t, m->kept[2].page, -1);
        MK_CHECK_INT(t, mk_text_page(s, 1, MK_TEXT_NO_ALT, &x), MK_OK);
        MK_CHECK(t, same_box(box_q(&m->area[0].q[0]), box_q(&x->ch[0].quad)));
        MK_CHECK(t, same_box(box_q(&m->kept[0].q[0]), box_q(&x->ch[5].quad)));
        { mk_rect g = { m->seg[0].x0, m->seg[0].y0, m->seg[0].x1, m->seg[0].y1 }; MK_CHECK(t, same_box(g, box_q(&x->ch[5].quad))); }
        mk_text_free(x); x = NULL;
        MK_CHECK_INT(t, mk_text_page(s, 2, MK_TEXT_NO_ALT, &x), MK_OK);
        MK_CHECK(t, same_box(box_q(&m->area[1].q[0]), box_q(&x->ch[0].quad)));
        mk_text_free(x);
        mk_verify_plan_free(m);
        m = mk_verify_plan_now(s, p, e, 1);                                          /* its page is taken out: the strings still have to be gone */
        MK_CHECK_INT(t, m->n_area, 0); MK_CHECK_INT(t, m->n_kept, 1); MK_CHECK_INT(t, m->n_shared, 0); MK_CHECK_INT(t, m->n_expect, 1); MK_CHECK_INT(t, m->expect_pages, 1);
        mk_verify_plan_free(m); mk_verify_plan_free(p);
        mk_close(s);
    }
}

/* 1.1: a number that was left on purpose is found again after its line changed; not among more of them than before, and not after a later redaction took it. */
static void t_kept_again(mk_test *t)
{
    static const char *const doc[5] = {
        "BT /F1 12 Tf 40 100 Td (No 900101-1234568 end) Tj ET",
        "BT /F1 12 Tf 40 100 Td (The number is 900101-1234568 end) Tj ET",
        "BT /F1 12 Tf 40 100 Td (The number is 900101-1234568 end) Tj 0 40 Td (900101-1234568 as well) Tj ET",
        "BT /F1 12 Tf 40 100 Td (No end) Tj ET",
        "BT /F1 12 Tf 40 100 Td (No end) Tj 0 60 Td (900101-1234568 was missed) Tj ET" };
    mk_verify_plan *p = mk_verify_plan_new(), *m;
    int d, i;
    for (d = 0; d < 5; d++) {
        char pdf[8192];
        size_t len = build_doc(pdf, sizeof pdf, doc[d], 0);
        mk_session *s = NULL;
        mk_textpage *x = NULL;
        MK_CHECK_INT(t, mk_open_memory((const unsigned char *)pdf, len, NULL, NULL, &s), MK_OK);
        if (!s) break;
        MK_CHECK_INT(t, mk_text_page(s, 0, MK_TEXT_NO_ALT, &x), MK_OK);
        if (d == 0) {
            i = 0;
            while (i < x->n && x->ch[i].cp != '9') i++;
            { mk_quad q = mk_run_quad(&x->ch[i], 14); mk_vp_add_kept(p, 0, &q, 1, "page", "9001011234568"); }
            mk_verify_plan_note_kept(s, p);
            MK_CHECK_INT(t, p->n_kept, 1); MK_CHECK(t, p->kept[0].under != NULL);
        } else if (d < 3) {
            i = 0;
            while (i < x->n && x->ch[i].cp != '9') i++;
            { mk_quad q = mk_run_quad(&x->ch[i], 14); m = mk_verify_plan_now(s, p, NULL, 0); MK_CHECK_INT(t, m->n_kept, 1); MK_CHECK(t, same_box(box_q(&m->kept[0].q[0]), box_q(d == 1 ? &q : &p->kept[0].q[0]))); }
            mk_verify_plan_free(m);
        } else {                                                                      /* 3: the redaction took it; 4: and a rest of it stands somewhere else */
            m = mk_verify_plan_copy(p);
            mk_verify_plan_note_kept(s, m);
            MK_CHECK_INT(t, m->n_kept, 0);
            mk_verify_plan_free(m);
        }
        mk_text_free(x);
        mk_close(s);
    }
    mk_verify_plan_free(p);
}

static void t_loose(mk_test *t)
{
    loose(t, "900101-1234567", "R9001011234567");
    loose(t, "번호 900101 / 1234567 입니다", "R9001011234567");
    loose(t, "90 01 01 - 1234567", "R9001011234567");
    loose(t, "9 0 0 1 0 1 - 1 2 3 4 5 6 7", "R9001011234567");
    loose(t, "900101 \xE2\x88\xBC 1 234567", "R9001011234567");
    loose(t, "900101 1234568", "R9001011234568");                                   /* white space alone: the check digit has to fit */
    loose(t, "900101|1234568", "R9001011234568");
    loose(t, "9001011234568", "R9001011234568");
    loose(t, "250314 3456789", "R2503143456789");                                   /* 2020 and later: no check digit */
    loose(t, "250314|3456789", "");                                                 /* but in two cells or lines it needs one */
    loose(t, "900101 1234567", "");                                                 /* a date and an amount */
    loose(t, "901301-1234567", "");                                                 /* month 13 */
    loose(t, "900101-9234567", "");
    loose(t, "1900101-1234567", "");                                                /* part of a longer number */
    loose(t, "900101-12345678", "");
    loose(t, "900101 A 1234567", "");
    loose(t, "010 1234 5678, 010.2222.3333", "P01012345678 P01022223333");
    loose(t, "010)1234-5678", "P01012345678");
    loose(t, "01012345678", "P01012345678");
    loose(t, "010-1234|-5678", "P01012345678");
    loose(t, "+82 10-1234-5678 / 82-(0)10 1234 5678", "P01012345678 P01012345678");
    loose(t, "011-234-5678", "P0112345678");
    loose(t, "02)123-4567 031/1234/5678", "P021234567 P03112345678");
    loose(t, "070-1234-5678 0505-123-4567", "P07012345678 P05051234567");
    loose(t, "021234567", "");                                                      /* a landline needs its marks */
    loose(t, "02-123|4567", "");                                                  /* and one row */
    loose(t, "2010-1234-5678 010-1234-56789 010-123-4567", "");
    loose(t, "1588-0000 2024-01-01 12:34:56", "");
    /* 1.0.2: letter spacing, even and uneven; "\t": a cell gap */
    loose(t, "0 1 0 - 2 3 4 5 - 6 7 8 9", "P01023456789");
    loose(t, "01 0-23 45-6789, 0 2 -345- 67 8 9", "P01023456789 P023456789");
    loose(t, "0 1 0 . 2 3 4 5 . 6 7 8 9", "P01023456789");
    loose(t, "0 1 0 2 3 4 5 6 7 8 9", "P01023456789");
    loose(t, "0\t1\t0\t2\t3\t4\t5\t6\t7\t8\t9", "P01023456789");
    loose(t, "+ 8 2 - 1 0 - 2 3 4 5 - 6 7 8 9", "P01023456789");
    loose(t, "9 001 01-1 234 567", "R9001011234567");
    loose(t, "0 10 20 30 40 50", "");                                               /* an axis */
    loose(t, "0 1 0 1 1 0 1 0 0 1 1", "");                                          /* flags */
    loose(t, "0 1 0 2 3 4 5 6 7 8 9 1", "");                                        /* a row of single digits */
    loose(t, "0 2 3 4 5 6 7 8 9", "");
    loose(t, "0 1 0 2 3 4 5 6 7 8 9|1", "P01023456789");                            /* the next row is not part of it */
    loose(t, "9 0 0 1 0 1 - 1|8 5 0 5 0 5 2", "");                                  /* what two masked numbers leave */
    loose(t, "9 0 0 1 0 1 - 1 2 3|4 5 6 7", "R9001011234567");
    loose(t, "2 0 2 6 - 1 2 - 1 8", "");
    loose(t, "900101 1234568|900102 1234567|900103 1234567|900104 1234567", "");     /* one of four fits: a column of dates beside a column of figures */
    loose(t, "900101 1234568|900102 1234567|900103 1234567", "R9001011234568");
    loose(t, "900101-1234567|900102 1234567|900103 1234567|900104 1234567", "R9001011234567");
}

/* 1.1: the words of the PDF format are in every file, so "Contents" or "Page" could not be taken out of a text. They are passed over where the format puts them, and nowhere else: a name that the
 * document chose is reported although it is spelt like one of them. */
static void t_format_words(mk_test *t)
{
    static const struct { const char *target; int pass; const char *cat, *page, *font, *obj6, *trailer; } k[] = {
        { "Contents", 1, "", "", "", "", "" }, { "Page", 1, "", "", "", "", "" }, { "age", 1, "", "", "", "", "" }, { "Helvetica", 1, "", "", "", "", "" }, { "trailer", 1, "", "", "", "", "" },
        { "Encoding", 1, "", "", "/Encoding /WinAnsiEncoding", "", "" }, { "Span", 1, "", "", "", "", "" },
        { "Contents", 0, "", "", "", "<< /Contents (x) >>", "/Info 6 0 R" },                                                      /* an entry of its own in the document information */
        { "Author", 1, "", "", "", "<< /Author (x) >>", "/Info 6 0 R" },
        { "Page", 0, "/Dests << /Page [3 0 R /Fit] >>", "", "", "", "" }, { "Page", 0, "/Dests 6 0 R", "", "", "<< /Page [3 0 R /Fit] >>", "" },
        { "Page", 0, "/OpenAction << /S /GoTo /D /Page >>", "", "", "", "" },
        { "Contents", 0, "/OCProperties << /OCGs [6 0 R] /D << >> >>", "", "", "<< /Type /OCG /Name (Contents) >>", "" },          /* a layer */
        { "Contents", 0, "/AcroForm << /Fields [6 0 R] >>", "", "", "<< /FT /Tx /T (Contents) >>", "" },
        { "Count", 0, "", "/Annots [6 0 R]", "", "<< /Type /Annot /Subtype /Widget /FT /Btn /Rect [0 0 9 9] /AS /Off /AP << /N << /Count 7 0 R /Off 7 0 R >> >> >>", "" },          /* a state of a check box */
        { "Count", 0, "", "/Annots [6 0 R]", "", "<< /Type /Annot /Subtype /Widget /FT /Btn /Rect [0 0 9 9] /AS /Count >>", "" },
        { "Count", 0, "", "", "/Encoding << /Type /Encoding /Differences [65 /Count] >>", "", "" },
        { "Count", 0, "/Own << /ColorSpace << /C0 [/Separation /Count /DeviceGray 7 0 R] >> >>", "", "", "", "" }, { "Count", 0, "/Own 6 0 R", "", "", "[/DeviceN [/Count] /DeviceGray 7 0 R]", "" },
        { "Device", 1, "/Own 6 0 R", "", "", "[/DeviceN [/Blue] /DeviceGray 7 0 R]", "" },
        { "Helvetica", 0, "", "", "/Own /HelveticaKim", "", "" }, { "Page", 0, "", "", "/Own /PageOfKim", "", "" }, { "Symbol", 0, "", "", "/Own << /BaseFont /SymbolKim >>", "", "" },
        { "Contents", 0, "", "", "", "<< /Length 13 >>\nstream\nsee /Contents\nendstream", "" },                                   /* a stream that is no syntax */
    };
    static const char content[] = "/Span << /MCID 0 >> BDC BT /F1 12 Tf 20 90 Td (nothing) Tj ET EMC";
    size_t c;
    for (c = 0; c < sizeof k / sizeof *k; c++) {
        char buf[4096], ob[7][600];
        size_t len = 0, off[8], xref;
        int i, n = 7, passed = -1;
        mk_verify_plan *pl = mk_verify_plan_new();
        mk_json_out j;
        snprintf(ob[0], sizeof ob[0], "<< /Type /Catalog /Pages 2 0 R %s >>", k[c].cat);
        snprintf(ob[1], sizeof ob[1], "<< /Type /Pages /Count 1 /Kids [3 0 R] >>");
        snprintf(ob[2], sizeof ob[2], "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 200] /Resources << /Font << /F1 5 0 R >> >> /Contents 4 0 R %s >>", k[c].page);
        snprintf(ob[3], sizeof ob[3], "<< /Length %d >>\nstream\n%s\nendstream", (int)sizeof content - 1, content);
        snprintf(ob[4], sizeof ob[4], "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica %s >>", k[c].font);
        snprintf(ob[5], sizeof ob[5], "%s", k[c].obj6[0] ? k[c].obj6 : "null");
        snprintf(ob[6], sizeof ob[6], "<< /Type /XObject /Subtype /Form /BBox [0 0 9 9] /Length 0 >>\nstream\n\nendstream");
        len += (size_t)snprintf(buf + len, sizeof buf - len, "%%PDF-1.7\n");
        for (i = 0; i < n; i++) { off[i] = len; len += (size_t)snprintf(buf + len, sizeof buf - len, "%d 0 obj\n%s\nendobj\n", i + 1, ob[i]); }
        xref = len;
        len += (size_t)snprintf(buf + len, sizeof buf - len, "xref\n0 %d\n0000000000 65535 f \n", n + 1);
        for (i = 0; i < n; i++) len += (size_t)snprintf(buf + len, sizeof buf - len, "%010lu 00000 n \n", (unsigned long)off[i]);
        len += (size_t)snprintf(buf + len, sizeof buf - len, "trailer\n<< /Size %d /Root 1 0 R %s >>\nstartxref\n%lu\n%%%%EOF\n", n + 1, k[c].trailer, (unsigned long)xref);
        mk_vp_add_expect(pl, k[c].target, "");
        mk_json_init(&j);
        MK_CHECK_INT(t, mk_verify_image((const unsigned char *)buf, len, NULL, pl, NULL, &j, NULL, &passed), MK_OK);
        if (passed != k[c].pass) fprintf(stderr, "verify.format_words: case %d (%s): %.600s\n", (int)c, k[c].target, mk_json_cstr(&j));
        MK_CHECK_INT(t, passed, k[c].pass);
        mk_json_free(&j);
        mk_verify_plan_free(pl);
    }
}

const mk_test_case mk_tests_verify[] = {
    { "verify.plan", t_plan },
    { "verify.search", t_search },
    { "verify.half", t_half },
    { "verify.kept", t_kept },
    { "verify.unkeep", t_unkeep },
    { "verify.many", t_many },
    { "verify.full_list", t_full_list },
    { "verify.remaining", t_remaining },
    { "verify.longest", t_longest },
    { "verify.moved", t_moved },
    { "verify.kept_again", t_kept_again },
    { "verify.areas", t_areas },
    { "verify.revisions_raw", t_revisions_and_raw },
    { "verify.refuse", t_refuse },
    { "verify.loose", t_loose },
    { "verify.format_words", t_format_words },
    { NULL, NULL }
};
