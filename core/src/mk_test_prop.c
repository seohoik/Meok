/* mk_test_prop.c: in-process tests of the promotion of confirmed names (selftest suite `prop`, decision 0008).
 *   forms   the promoted matcher on plain strings: exact, spaced, particle and suffix forms, a word that contains the name (Low), no Latin spelling, the stop list
 *   scan    a small document whose non-page strings carry one confirmed name and four unconfirmed copies of it: the copies become propagated hits in place (no
 *           second hit), `from` is the id of the confirming hit, and mk_pii_run.no_name_propagate gives the earlier scan
 * The corpus-based tests (the lead's held-out file, the false-positive control, --no-name-propagate) are tests/suites/t_prop.py. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_priv.h"
#include "mk_pii.h"
#include "mk_text.h"

/* "text|variant" of each match, joined by ';', in reading order */
static void run_forms(const mk_name_ctx *c, const char *in, char *out, size_t cap)
{
    mk_norm n;
    mk_pii_stream st;
    mk_pii_ml ml;
    int done = -1, k, i;
    size_t w = 0;
    memset(&ml, 0, sizeof ml);
    mk_pii_string_stream(&n, in);
    mk_pii_stream_of(&n, &st);
    mk_pii_name_scan(&st, c, &ml);
    out[0] = '\0';
    for (k = 0; k < ml.n; k++) {
        int best = -1;
        for (i = 0; i < ml.n; i++) if (ml.a[i].begin > done && (best < 0 || ml.a[i].begin < ml.a[best].begin)) best = i;
        if (best < 0) break;
        {
            char a[64];
            size_t m = 0;
            for (i = ml.a[best].begin; i < ml.a[best].end && m + 5 < sizeof a; i++) m += (size_t)mk_utf8_put(a + m, n.cp[i]);
            a[m] = '\0';
            w += (size_t)snprintf(out + w, cap - w, "%s%s|%s|%c", w ? ";" : "", a, ml.a[best].variant, ml.a[best].conf == MK_CONF_HIGH ? 'H' : ml.a[best].conf == MK_CONF_MEDIUM ? 'M' : 'L');
        }
        done = ml.a[best].begin;
    }
    mk_pii_ml_free(&ml);
    mk_norm_free(&n);
}

static void want(mk_test *t, const mk_name_ctx *c, const char *in, const char *expect)
{
    char got[400];
    run_forms(c, in, got, sizeof got);
    mk_test_check_str(t, got, expect, __FILE__, __LINE__);
}

static mk_name_ctx *promoted(const char *name, const char *const *stop, int nstop, int mark)
{
    mk_name_query q;
    mk_name_cfg cfg;
    memset(&q, 0, sizeof q);
    memset(&cfg, 0, sizeof cfg);
    snprintf(q.display, sizeof q.display, "%s", name);
    snprintf(q.latin, sizeof q.latin, "Park Seojun");                            /* a promoted name ignores everything but its Hangul forms */
    cfg.stop = stop; cfg.n_stop = nstop; cfg.mark_title = mark;
    return mk_name_ctx_promoted(&q, 1, &cfg);
}

static void t_forms(mk_test *t)
{
    static const char *const stop[] = { "박서준" };
    mk_name_ctx *c = promoted("박서준", NULL, 0, 0), *cs = promoted("박서준", stop, 1, 0), *cm = promoted("박서준", NULL, 0, 1);
    want(t, c, "박서준", "박서준|exact|H");                                          /* the layer (a) matcher says High: the scan makes it Medium */
    want(t, c, "성명 박서준 외 1명", "박서준|exact|H");
    want(t, c, "박 서 준", "박 서 준|spaced|H");
    want(t, c, "박서 준", "박서 준|spaced|H");
    want(t, c, "박서준은 왔고 박서준의 서명", "박서준|particle|H;박서준|particle|H");
    want(t, c, "박서준님께", "박서준|suffix|H");
    want(t, c, "박서준 대표이사", "박서준|exact|H");
    want(t, c, "메일 mailto:a@b.c?subject=박서준", "박서준|exact|H");
    want(t, c, "박서준_소득증빙.txt", "박서준|exact|H");
    want(t, c, "박서준학원 수강생", "박서준|embedded|L");                           /* 1.1: a longer word that contains the name is not the name; it is shown (Low, unchecked), because the check after a save finds it */
    want(t, c, "박서준전자 주식회사", "박서준|embedded|L");
    want(t, c, "신박서준", "박서준|embedded|L");
    want(t, c, "호박 서준비", "박 서준|embedded|L");
    want(t, c, "Park Seojun and Seojun Park", "");                                   /* no generated Latin form, whatever the query carries */
    want(t, c, "박서", "");
    want(t, cs, "박서준 씨", "박서준|embedded|L");                                                    /* the stop list applies to every promoted form */
    want(t, cm, "박서준님", "박서준|suffix|H");
    {
        mk_norm n;
        mk_pii_stream st;
        mk_pii_ml ml;
        memset(&ml, 0, sizeof ml);
        mk_pii_string_stream(&n, "박서준 대표이사님");
        mk_pii_stream_of(&n, &st);
        mk_pii_name_scan(&st, cm, &ml);
        MK_CHECK_INT(t, ml.n, 1);
        MK_CHECK(t, ml.n == 1 && ml.a[0].me > ml.a[0].end);                          /* the mark follows mark_title, as for a typed name */
        mk_pii_ml_free(&ml);
        mk_norm_free(&n);
    }
    mk_name_ctx_free(c); mk_name_ctx_free(cs); mk_name_ctx_free(cm);
}

/* ---------------------------------------------------------------- a document with the name in non-page strings */

typedef struct { char *p; size_t cap, n; long off[32]; int nobj; } pdfb;

static void pb_add(pdfb *b, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    b->n += (size_t)vsnprintf(b->p + b->n, b->cap - b->n, fmt, ap);
    va_end(ap);
}

static void pb_obj(pdfb *b, const char *body)
{
    b->off[++b->nobj] = (long)b->n;
    pb_add(b, "%d 0 obj\n%s\nendobj\n", b->nobj, body);
}

/* a PDF text string: UTF-16BE with a byte order mark as a hex string */
static const char *hex16(const char *utf8, char *out)
{
    const char *p = utf8;
    uint32_t c;
    size_t w = 0;
    w += (size_t)sprintf(out + w, "<FEFF");
    while ((c = mk_utf8_next(&p)) != 0) w += (size_t)sprintf(out + w, "%04X", (unsigned)c);
    strcpy(out + w, ">");
    return out;
}

static size_t build(char *buf, size_t cap, const char *note, const char *title)
{
    pdfb b;
    char h1[200], h2[200], h3[200], h4[200], body[600];
    size_t xref;
    int i;
    memset(&b, 0, sizeof b);
    b.p = buf; b.cap = cap;
    pb_add(&b, "%%PDF-1.5\n");
    pb_obj(&b, "<< /Type /Catalog /Pages 2 0 R /Outlines 5 0 R >>");
    pb_obj(&b, "<< /Type /Pages /Count 1 /Kids [3 0 R] >>");
    pb_obj(&b, "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 200] /Contents 4 0 R /Annots [6 0 R 7 0 R] >>");
    b.off[++b.nobj] = (long)b.n;
    pb_add(&b, "4 0 obj\n<< /Length 3 >>\nstream\nq Q\nendstream\nendobj\n");
    pb_obj(&b, "<< /Type /Outlines /First 8 0 R /Last 8 0 R /Count 1 >>");
    snprintf(body, sizeof body, "<< /Type /Annot /Subtype /Text /Rect [10 10 30 30] /Contents %s /T %s >>", hex16(note, h1), hex16("박서준", h2));
    pb_obj(&b, body);
    snprintf(body, sizeof body, "<< /Type /Annot /Subtype /Link /Rect [40 10 80 30] /A << /S /URI /URI %s >> >>", hex16("mailto:x@example.invalid?subject=박서준", h3));
    pb_obj(&b, body);
    snprintf(body, sizeof body, "<< /Title %s /Parent 5 0 R /Dest [3 0 R /Fit] >>", hex16(title, h4));
    pb_obj(&b, body);
    snprintf(body, sizeof body, "<< /Title %s /Author (nobody) >>", hex16("박서준 대출신청서", h1));
    pb_obj(&b, body);
    xref = b.n;
    pb_add(&b, "xref\n0 %d\n0000000000 65535 f \n", b.nobj + 1);
    for (i = 1; i <= b.nobj; i++) pb_add(&b, "%010ld 00000 n \n", b.off[i]);
    pb_add(&b, "trailer\n<< /Size %d /Root 1 0 R /Info 9 0 R >>\nstartxref\n%lu\n%%%%EOF\n", b.nobj + 1, (unsigned long)xref);
    return b.n;
}

static int index_of_where(const mk_pii_info *x, int n, const char *w)
{
    int i;
    for (i = 0; i < n; i++) if (strcmp(x[i].where, w) == 0) return i;
    return -1;
}

static void scan_doc(mk_test *t, int no_prop)
{
    static char buf[8192];
    size_t len = build(buf, sizeof buf, "성명: 박서준 메모", "박서준 신청서");
    mk_session *s = NULL;
    mk_pii_opts o;
    mk_pii_run run;
    mk_hit *h = NULL;
    mk_pii_info *x = NULL;
    int n = 0, i, src = -1, nprop = 0, nname = 0;
    static const char *const copies[] = { "annotation:Text:author", "link:uri", "outline:title", "info:Title" };
    MK_CHECK_INT(t, mk_open_memory(buf, len, NULL, NULL, &s), MK_OK);
    if (!s) return;
    mk_pii_opts_init(&o);
    memset(&run, 0, sizeof run);
    run.no_name_propagate = no_prop;
    MK_CHECK_INT(t, mk_pii_scan_ex(s, &o, &run, &h, &x, &n, NULL, NULL), MK_OK);
    for (i = 0; i < n; i++) {
        if (h[i].type != MK_PII_NAME) continue;
        nname++;
        if (strcmp(x[i].where, "annotation:Text:contents") == 0) src = i;
        if (h[i].subtype == MK_NAME_SUB_PROPAGATED) nprop++;
    }
    MK_CHECK(t, src >= 0);
    if (src >= 0) {
        MK_CHECK_STR(t, x[src].variant, "label");                                   /* the confirming hit: layer (b), High, checked */
        MK_CHECK(t, h[src].checked && h[src].conf == MK_CONF_HIGH && x[src].layer == 'b');
    }
    MK_CHECK_INT(t, nname, 5);                                                      /* the source and four copies, one hit each: upgraded in place, never twice */
    MK_CHECK_INT(t, nprop, no_prop ? 0 : 4);
    for (i = 0; i < 4; i++) {
        int k = index_of_where(x, n, copies[i]);
        MK_CHECK(t, k >= 0 && h[k].type == MK_PII_NAME);
        if (k < 0) continue;
        if (no_prop) MK_CHECK(t, !h[k].checked && h[k].conf == MK_CONF_LOW && x[k].layer == 'c' && x[k].from == 0);
        else {
            MK_CHECK(t, h[k].checked && h[k].conf == MK_CONF_MEDIUM && x[k].layer == 'p' && h[k].subtype == MK_NAME_SUB_PROPAGATED);
            MK_CHECK_STR(t, x[k].subtype, "propagated");
            MK_CHECK_INT(t, x[k].from, src >= 0 ? h[src].id : -1);                  /* `from` is an id, not an index */
            MK_CHECK_STR(t, h[k].normalized, "박서준");
        }
    }
    MK_CHECK_INT(t, run.propagated_names, no_prop ? 0 : 1);
    mk_pii_run_free(&run);
    mk_pii_free(h, n);
    free(x);
    mk_close(s);
}

/* 1.0.1: 700 names confirmed in one comment and named once more, without a label, in a bookmark each: every one is promoted, and each hit says which bookmark holds it (they all share a `where`) */
static void t_many(mk_test *t)
{
    enum { N = 700 };
    static const char *const sur[] = { "김", "이", "박", "최", "정", "강", "조", "윤", "장", "임" }, *const mid[] = { "민", "서", "지", "현", "수", "영", "도", "하", "은", "태" }, *const end[] = { "호", "준", "우", "진", "아", "연", "석" };
    size_t cap = 400000, xref;
    char *buf = (char *)malloc(cap), *txt = (char *)malloc(N * 40), *hex = (char *)malloc(N * 160), h1[200], nm[40];
    long *off = (long *)calloc(N + 8, sizeof *off);
    pdfb b;
    mk_session *s = NULL;
    mk_pii_opts o;
    mk_pii_run run;
    mk_hit *h = NULL;
    mk_pii_info *x = NULL;
    int n = 0, i, k, prom = 0, wrong = 0;
    size_t w = 0;
    MK_CHECK(t, buf && txt && hex && off);
    if (!buf || !txt || !hex || !off) { free(buf); free(txt); free(hex); free(off); return; }
    memset(&b, 0, sizeof b);
    b.p = buf; b.cap = cap;
#define NAME(k) snprintf(nm, sizeof nm, "%s%s%s", sur[(k) % 10], mid[(k) / 10 % 10], end[(k) / 100 % 7])
    for (k = 0; k < N; k++) { NAME(k); w += (size_t)snprintf(txt + w, N * 40 - w, "성명: %s\n", nm); }
    pb_add(&b, "%%PDF-1.5\n");
#define OBJ(i, ...) do { off[i] = (long)b.n; pb_add(&b, "%d 0 obj\n", i); pb_add(&b, __VA_ARGS__); pb_add(&b, "\nendobj\n"); } while (0)
    OBJ(1, "<< /Type /Catalog /Pages 2 0 R /Outlines 5 0 R >>");
    OBJ(2, "<< /Type /Pages /Count 1 /Kids [3 0 R] >>");
    OBJ(3, "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 200] /Contents 4 0 R /Annots [6 0 R] >>");
    OBJ(4, "<< /Length 3 >>\nstream\nq Q\nendstream");
    OBJ(5, "<< /Type /Outlines /First 7 0 R /Last %d 0 R /Count %d >>", N + 6, N);
    OBJ(6, "<< /Type /Annot /Subtype /Text /Rect [10 10 30 30] /Contents %s >>", hex16(txt, hex));
    for (k = 0; k < N; k++) {
        char title[80], next[32] = "";
        NAME(k);
        snprintf(title, sizeof title, "%s 이력서", nm);
        if (k + 1 < N) snprintf(next, sizeof next, "/Next %d 0 R", k + 8);
        OBJ(k + 7, "<< /Title %s /Parent 5 0 R /Dest [3 0 R /Fit] %s >>", hex16(title, h1), next);
    }
    xref = b.n;
    pb_add(&b, "xref\n0 %d\n0000000000 65535 f \n", N + 7);
    for (i = 1; i < N + 7; i++) pb_add(&b, "%010ld 00000 n \n", off[i]);
    pb_add(&b, "trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%lu\n%%%%EOF\n", N + 7, (unsigned long)xref);
    MK_CHECK(t, b.n < cap);
    MK_CHECK_INT(t, mk_open_memory(buf, b.n, NULL, NULL, &s), MK_OK);
    mk_pii_opts_init(&o);
    memset(&run, 0, sizeof run);
    if (s) MK_CHECK_INT(t, mk_pii_scan_ex(s, &o, &run, &h, &x, &n, NULL, NULL), MK_OK);
    for (i = 0; i < n; i++) {
        if (h[i].type != MK_PII_NAME || strcmp(x[i].where, "outline:title") != 0) continue;
        if (h[i].checked) prom++;
        k = x[i].object - 7;
        if (k >= 0 && k < N) { NAME(k); if (!h[i].normalized || strcmp(h[i].normalized, nm) != 0) wrong++; } else wrong++;
    }
    MK_CHECK_INT(t, prom, N);
    MK_CHECK_INT(t, wrong, 0);
#undef NAME
#undef OBJ
    mk_pii_run_free(&run);
    mk_pii_free(h, n);
    free(x);
    mk_close(s);
    free(buf); free(txt); free(hex); free(off);
}

/* 1.1: two confirmed names, and a place where the letters of the second begin inside the first: the first is the name there */
static void t_inside(mk_test *t)
{
    static char buf[8192];
    size_t len = build(buf, sizeof buf, "성명: 정하나\n성명: 하나은", "정하나 은행 서류");
    mk_session *s = NULL;
    mk_pii_opts o;
    mk_hit *h = NULL;
    mk_pii_info *x = NULL;
    int n = 0, i, whole = 0, wrong = 0;
    MK_CHECK_INT(t, mk_open_memory(buf, len, NULL, NULL, &s), MK_OK);
    if (!s) return;
    mk_pii_opts_init(&o);
    MK_CHECK_INT(t, mk_pii_scan_ex(s, &o, NULL, &h, &x, &n, NULL, NULL), MK_OK);
    for (i = 0; i < n; i++) {
        if (h[i].type != MK_PII_NAME || strcmp(x[i].where, "outline:title") != 0) continue;
        if (h[i].checked && strcmp(h[i].text, "정하나") == 0) whole++; else if (h[i].checked) wrong++;
    }
    MK_CHECK_INT(t, whole, 1);
    MK_CHECK_INT(t, wrong, 0);
    mk_pii_free(h, n);
    free(x);
    mk_close(s);
}

static void t_scan(mk_test *t) { scan_doc(t, 0); }
static void t_scan_off(mk_test *t) { scan_doc(t, 1); }

const mk_test_case mk_tests_prop[] = {
    { "prop.forms", t_forms },
    { "prop.scan", t_scan },
    { "prop.scan_off", t_scan_off },
    { "prop.many", t_many },
    { "prop.inside", t_inside },
    { NULL, NULL },
};
