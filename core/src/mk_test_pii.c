/* mk_test_pii.c: in-process tests of the 주민등록번호 and phone matchers on plain strings (suite "pii", design 8.1 L1, WP-1.4).
 *
 * Every matcher test runs on a string, no PDF: "\n" is a line break (LB), "\t" a table-cell boundary (GAP). The two big tables are
 * Appendix C (C.1 and C.2) as encoded in tests/cases/rrn.json and phone.json after decision 0002; the table text was generated from those
 * files when this package was written. R-21 (two pages) is written out by hand. The page layer, the presets against real glyph widths, the
 * non-page locations, the allow list and the items JSON are tested on a PDF built in memory (Helvetica, base 14). The corpus-based
 * tests (T-PII-*, T-PII-PRESET-*) are in tests/suites/t_pii.py. */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_priv.h"
#include "mk_pii.h"

#define PII_TYPES ((1u << MK_PII_RRN) | (1u << MK_PII_PHONE))
static const mk_pii_cfg k_cfg = { MK_RRN_BACK6, 0, 1, 2026, 12, 18, NULL };       /* fixed date: the age rule must not depend on the day the test runs */

static void ckf(mk_test *t, int ok, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void ckf(mk_test *t, int ok, const char *fmt, ...)
{
    char buf[240];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    mk_test_check(t, ok, __FILE__, __LINE__, buf);
}

/* ---------------------------------------------------------------- one scanned string */

typedef struct { mk_norm n; mk_pii_stream st; mk_pii_ml ml; } sc;

static void sc_run(sc *x, const char *s, const mk_pii_cfg *cfg)
{
    memset(x, 0, sizeof *x);
    mk_pii_string_stream(&x->n, s);
    mk_pii_stream_of(&x->n, &x->st);
    mk_pii_run_matchers(&x->st, cfg, PII_TYPES, &x->ml);
}

static void sc_free(sc *x) { mk_pii_ml_free(&x->ml); mk_norm_free(&x->n); }

/* The stream range [b, e) as UTF-8 (LB "\n", GAP "\t"); eight rotating buffers so one call can hold several. */
static const char *rng(const sc *x, int b, int e)
{
    static char buf[8][160];
    static int k;
    char *w = buf[k++ & 7];
    size_t n = 0;
    int i;
    for (i = b; i < e && n + 5 < sizeof buf[0]; i++) n += (size_t)mk_utf8_put(w + n, x->n.cp[i]);
    w[n] = '\0';
    return w;
}

static const char *kind_of(const mk_pii_item *it) { return it->h.type == MK_PII_CORPNO ? "corpno" : it->x.subtype; }

static int ck1(mk_test *t, const char *text, const mk_pii_cfg *cfg, const char *kind, int conf, int checked, const char *norm, unsigned tags)
{
    mk_pii_list l;
    int ok;
    memset(&l, 0, sizeof l);
    mk_pii_scan_string(text, cfg, PII_TYPES, 0, MK_LOC_PAGE, "", &l);
    ok = l.n == 1 && strcmp(kind_of(&l.a[0]), kind) == 0 && l.a[0].h.conf == (mk_conf)conf && l.a[0].h.checked == checked &&
         strcmp(l.a[0].h.normalized, norm) == 0 && l.a[0].x.tags == tags;
    ckf(t, ok, "\"%.40s\": got %d item(s), first %s conf %d checked %d norm %s tags %u", text, l.n, l.n ? kind_of(&l.a[0]) : "-",
        l.n ? (int)l.a[0].h.conf : 0, l.n ? l.a[0].h.checked : 0, l.n ? l.a[0].h.normalized : "-", l.n ? l.a[0].x.tags : 0);
    mk_pii_list_free(&l);
    return ok;
}

static int none(mk_test *t, const char *text, const mk_pii_cfg *cfg)
{
    mk_pii_list l;
    int ok;
    memset(&l, 0, sizeof l);
    mk_pii_scan_string(text, cfg, PII_TYPES, 0, MK_LOC_PAGE, "", &l);
    ok = l.n == 0;
    ckf(t, ok, "\"%.40s\": want no item, got %d (%s)", text, l.n, l.n ? l.a[0].h.text : "");
    mk_pii_list_free(&l);
    return ok;
}

/* ---------------------------------------------------------------- Appendix C as a table */

typedef struct { const char *kind; int conf; int checked; const char *norm; const char *matched; unsigned tags; } texp;
typedef struct { const char *id; const char *text; int n; texp e[2]; } tcase;

static const tcase k_cases[] = {
    { "R-01", "주민등록번호 900101-1234568", 1, { { "rrn", MK_CONF_HIGH, 1, "9001011234568", "900101-1234568", 0 } } },
    { "R-02", "주민번호: 901231-1234567", 1, { { "rrn", MK_CONF_HIGH, 1, "9012311234567", "901231-1234567", 0 } } },
    { "R-03", "901231-1234567", 1, { { "rrn", MK_CONF_MEDIUM, 1, "9012311234567", "901231-1234567", 0 } } },
    { "R-04", "주민등록번호 9001011234568", 1, { { "rrn", MK_CONF_HIGH, 1, "9001011234568", "9001011234568", 0 } } },
    { "R-05", "9001011234568", 1, { { "rrn", MK_CONF_MEDIUM, 1, "9001011234568", "9001011234568", 0 } } },
    { "R-06", "9012311234567", 1, { { "rrn", MK_CONF_LOW, 0, "9012311234567", "9012311234567", 0 } } },
    { "R-07", "900101 - 1234568", 1, { { "rrn", MK_CONF_HIGH, 1, "9001011234568", "900101 - 1234568", 0 } } },
    { "R-08", "주민번호 900101 1234568", 1, { { "rrn", MK_CONF_HIGH, 1, "9001011234568", "900101 1234568", 0 } } },
    { "R-09", "９００１０１－１２３４５６８", 1, { { "rrn", MK_CONF_HIGH, 1, "9001011234568", "９００１０１－１２３４５６８", 0 } } },
    { "R-10", "900101-\n1234568", 1, { { "rrn", MK_CONF_HIGH, 1, "9001011234568", "900101-\n1234568", 0 } } },
    { "R-11", "900101\n-1234568", 1, { { "rrn", MK_CONF_HIGH, 1, "9001011234568", "900101\n-1234568", 0 } } },
    { "R-12", "주민등록번호 900101\n1234568", 1, { { "rrn", MK_CONF_HIGH, 1, "9001011234568", "900101\n1234568", 0 } } },
    { "R-13", "9 0 0 1 0 1 - 1 2 3 4 5 6 8", 1, { { "rrn", MK_CONF_HIGH, 1, "9001011234568", "9 0 0 1 0 1 - 1 2 3 4 5 6 8", 0 } } },
    { "R-14", "900101–1234568", 1, { { "rrn", MK_CONF_HIGH, 1, "9001011234568", "900101–1234568", 0 } } },
    { "R-15", "외국인등록번호 990630-5112233", 1, { { "frn", MK_CONF_HIGH, 1, "9906305112233", "990630-5112233", 0 } } },
    { "R-16", "990630-5112235", 1, { { "frn", MK_CONF_HIGH, 1, "9906305112235", "990630-5112235", 0 } } },
    { "R-17", "010203-3123451", 1, { { "rrn", MK_CONF_HIGH, 1, "0102033123451", "010203-3123451", 0 } } },
    { "R-18", "성명\t주민등록번호\n홍길동\t850505-2345674", 1, { { "rrn", MK_CONF_HIGH, 1, "8505052345674", "850505-2345674", 0 } } },
    { "R-19", "900101-1234568, 850505-2345674", 2, { { "rrn", MK_CONF_HIGH, 1, "9001011234568", "900101-1234568", 0 }, { "rrn", MK_CONF_HIGH, 1, "8505052345674", "850505-2345674", 0 } } },
    { "R-20", "900101-1******", 1, { { "rrn_masked", 0, 0, "9001011", "900101-1******", 0 } } },
    { "R-N1", "901332-1234567", 0, {  } },
    { "R-N2", "900230-1234567", 0, {  } },
    { "R-N3", "법인등록번호 110111-0123456", 1, { { "corpno", 0, 0, "1101110123456", "110111-0123456", 0 } } },
    { "R-N4", "법인등록번호 110111-1234567", 1, { { "corpno", 0, 0, "1101111234567", "110111-1234567", 0 } } },
    { "R-N5", "110111-1234567", 1, { { "rrn", MK_CONF_LOW, 0, "1101111234567", "110111-1234567", 0 } } },
    { "R-N6", "110111-3234567", 1, { { "rrn", MK_CONF_MEDIUM, 1, "1101113234567", "110111-3234567", 0 } } },
    { "R-N7", "문서번호 261218-1000001", 1, { { "rrn", MK_CONF_LOW, 0, "2612181000001", "261218-1000001", 0 } } },
    { "R-N8", "123-900101-1234568-01", 1, { { "rrn", MK_CONF_LOW, 0, "9001011234568", "900101-1234568", MK_TAG_LONG_CHAIN } } },
    { "R-N9", "90010112345689", 0, {  } },
    { "R-N10", "450101-3123456", 1, { { "rrn", MK_CONF_LOW, 0, "4501013123456", "450101-3123456", 0 } } },
    { "R-N11", "880808-9123456", 1, { { "rrn", MK_CONF_LOW, 0, "8808089123456", "880808-9123456", 0 } } },
    { "R-N12", "2019-01-01~2020-12-31", 0, {  } },
    { "R-N13", "010-1234-5678", 0, {  } },
    { "P-01", "010-1234-5678", 1, { { "mobile", MK_CONF_HIGH, 1, "01012345678", "010-1234-5678", 0 } } },
    { "P-02", "연락처 010.1234.5678", 1, { { "mobile", MK_CONF_HIGH, 1, "01012345678", "010.1234.5678", 0 } } },
    { "P-03", "010 1234 5678", 1, { { "mobile", MK_CONF_MEDIUM, 1, "01012345678", "010 1234 5678", 0 } } },
    { "P-04", "H.P 01012345678", 1, { { "mobile", MK_CONF_HIGH, 1, "01012345678", "01012345678", 0 } } },
    { "P-05", "01012345678", 1, { { "mobile", MK_CONF_MEDIUM, 1, "01012345678", "01012345678", 0 } } },
    { "P-06", "011-234-5678", 1, { { "mobile", MK_CONF_HIGH, 1, "0112345678", "011-234-5678", 0 } } },
    { "P-07", "016-1234-5678", 1, { { "mobile", MK_CONF_HIGH, 1, "01612345678", "016-1234-5678", 0 } } },
    { "P-08", "+82-10-1234-5678", 1, { { "mobile", MK_CONF_HIGH, 1, "01012345678", "+82-10-1234-5678", 0 } } },
    { "P-09", "+82 10 1234 5678", 1, { { "mobile", MK_CONF_HIGH, 1, "01012345678", "+82 10 1234 5678", 0 } } },
    { "P-10", "+82 (0)10-1234-5678", 1, { { "mobile", MK_CONF_HIGH, 1, "01012345678", "+82 (0)10-1234-5678", 0 } } },
    { "P-11", "0082-10-1234-5678", 1, { { "mobile", MK_CONF_HIGH, 1, "01012345678", "0082-10-1234-5678", 0 } } },
    { "P-12", "82-10-1234-5678", 1, { { "mobile", MK_CONF_MEDIUM, 1, "01012345678", "82-10-1234-5678", 0 } } },
    { "P-13", "02-123-4567", 1, { { "landline", MK_CONF_HIGH, 1, "021234567", "02-123-4567", 0 } } },
    { "P-14", "02-1234-5678", 1, { { "landline", MK_CONF_HIGH, 1, "0212345678", "02-1234-5678", 0 } } },
    { "P-15", "031-123-4567", 1, { { "landline", MK_CONF_HIGH, 1, "0311234567", "031-123-4567", 0 } } },
    { "P-16", "(02) 123-4567", 1, { { "landline", MK_CONF_HIGH, 1, "021234567", "(02) 123-4567", 0 } } },
    { "P-17", "064-123-4567", 1, { { "landline", MK_CONF_HIGH, 1, "0641234567", "064-123-4567", 0 } } },
    { "P-18", "070-1234-5678", 1, { { "voip", MK_CONF_HIGH, 1, "07012345678", "070-1234-5678", 0 } } },
    { "P-19", "0507-1234-5678", 1, { { "safe", MK_CONF_HIGH, 1, "050712345678", "0507-1234-5678", 0 } } },
    { "P-20", "０１０－１２３４－５６７８", 1, { { "mobile", MK_CONF_HIGH, 1, "01012345678", "０１０－１２３４－５６７８", 0 } } },
    { "P-21", "02-123-4567 내선 123", 1, { { "landline", MK_CONF_HIGH, 1, "021234567", "02-123-4567 내선 123", 0 } } },
    { "P-22", "010-1234-\n5678", 1, { { "mobile", MK_CONF_HIGH, 1, "01012345678", "010-1234-\n5678", 0 } } },
    { "P-23", "010-\n1234-5678", 1, { { "mobile", MK_CONF_HIGH, 1, "01012345678", "010-\n1234-5678", 0 } } },
    { "P-24", "010-1234\n5678", 1, { { "mobile", MK_CONF_MEDIUM, 1, "01012345678", "010-1234\n5678", 0 } } },
    { "P-25", "전화\t010-1234-5678", 1, { { "mobile", MK_CONF_HIGH, 1, "01012345678", "010-1234-5678", 0 } } },
    { "P-26", "팩스 02-123-4568", 1, { { "fax", MK_CONF_HIGH, 1, "021234568", "02-123-4568", MK_TAG_LANDLINE } } },
    { "P-27", "T. 02 123 4567", 1, { { "landline", MK_CONF_HIGH, 1, "021234567", "02 123 4567", 0 } } },
    { "P-28", "TEL 0212345678", 1, { { "landline", MK_CONF_MEDIUM, 1, "0212345678", "0212345678", 0 } } },
    { "P-29", "0212345678", 1, { { "landline", MK_CONF_LOW, 0, "0212345678", "0212345678", 0 } } },
    { "P-30", "1588-1234", 0, {  } },
    { "P-31", "고객센터 1544-0000", 0, {  } },
    { "P-32", "080-123-4567", 0, {  } },
    { "P-N1", "2026-12-18", 0, {  } },
    { "P-N2", "2026.12.18", 0, {  } },
    { "P-N3", "1,234,567원", 0, {  } },
    { "P-N4", "123-45-67890", 0, {  } },
    { "P-N5", "110-123-456789", 0, {  } },
    { "P-N6", "1002-123-456789", 0, {  } },
    { "P-N7", "010-12-34567", 0, {  } },
    { "P-N8", "1234-5678-9012-3456", 0, {  } },
    { "P-N9", "010-1234-56789", 0, {  } },
    { "P-N10", "계좌 010-1234-5678 (기업은행)", 1, { { "mobile", MK_CONF_MEDIUM, 1, "01012345678", "010-1234-5678", MK_TAG_ACCOUNT_MAYBE } } },
    { "P-N11", "302-1234-5678-91", 0, {  } },
    { "P-N12", "051-1234-5678-01", 1, { { "landline", MK_CONF_LOW, 0, "05112345678", "051-1234-5678", MK_TAG_LONG_CHAIN } } },
    { "P-N13", "99-010-1234-5678", 1, { { "mobile", MK_CONF_LOW, 0, "01012345678", "010-1234-5678", MK_TAG_LONG_CHAIN } } },
    { "P-N14", "010.123.4567", 0, {  } },
    { "P-N15", "031-12-3456", 0, {  } },
    { "P-N16", "02-12-2026", 0, {  } },
    { "P-N17", "부품번호 031-234-5678", 1, { { "landline", MK_CONF_HIGH, 1, "0312345678", "031-234-5678", 0 } } },
    { "P-N18", "10.1234.5678", 0, {  } },
};

static void run_case(mk_test *t, const tcase *tc, const mk_pii_cfg *cfg)
{
    mk_pii_list l;
    int rrn = tc->id[0] == 'R', k, i, seen = 0;
    memset(&l, 0, sizeof l);
    mk_pii_scan_string(tc->text, cfg, PII_TYPES, 0, MK_LOC_PAGE, "", &l);
    for (i = 0; i < l.n; i++) if ((l.a[i].h.type == MK_PII_PHONE) == !rrn) seen++;
    ckf(t, seen == tc->n, "%s: %d item(s) of its kind, want %d", tc->id, seen, tc->n);
    for (k = 0, i = 0; i < l.n && k < tc->n; i++) {
        const mk_pii_item *it = &l.a[i];
        const texp *e = &tc->e[k];
        if ((it->h.type == MK_PII_PHONE) == rrn) continue;
        ckf(t, strcmp(kind_of(it), e->kind) == 0, "%s: type %s, want %s", tc->id, kind_of(it), e->kind);
        if (e->conf) ckf(t, it->h.conf == (mk_conf)e->conf, "%s: confidence %d, want %d", tc->id, (int)it->h.conf, e->conf);
        ckf(t, it->h.checked == e->checked, "%s: checked %d, want %d", tc->id, it->h.checked, e->checked);
        ckf(t, strcmp(it->h.normalized, e->norm) == 0, "%s: normalised %s, want %s", tc->id, it->h.normalized, e->norm);
        ckf(t, strcmp(it->h.text, e->matched) == 0, "%s: matched \"%s\", want \"%s\"", tc->id, it->h.text, e->matched);
        ckf(t, it->x.tags == e->tags, "%s: tags %u, want %u", tc->id, it->x.tags, e->tags);
        k++;
    }
    mk_pii_list_free(&l);
}

static void t_cases(mk_test *t)
{
    size_t i;
    for (i = 0; i < sizeof k_cases / sizeof k_cases[0]; i++) run_case(t, &k_cases[i], &k_cfg);
    none(t, "주민등록번호 900101-", &k_cfg);                         /* R-21: a number split across two pages is not joined */
    none(t, "1234568", &k_cfg);
}

/* ---------------------------------------------------------------- validators */

static void t_check(mk_test *t)
{
    MK_CHECK_INT(t, mk_rrn_check_digit("900101123456"), '8');
    MK_CHECK_INT(t, mk_rrn_check_digit("850505234567"), '4');
    MK_CHECK_INT(t, mk_rrn_check_digit("990630511223"), '3');
    MK_CHECK_INT(t, mk_rrn_check_digit("000000000000"), '1');         /* sum 0: (11 - 0) mod 10 */
    MK_CHECK(t, mk_rrn_check_ok("9001011234568", 0));
    MK_CHECK(t, !mk_rrn_check_ok("9001011234567", 0));
    MK_CHECK(t, mk_rrn_check_ok("9906305112233", 1));                 /* a foreigner passes by the plain digit ... */
    MK_CHECK(t, mk_rrn_check_ok("9906305112235", 1));                 /* ... or by (check + 2) mod 10 */
    MK_CHECK(t, !mk_rrn_check_ok("9906305112235", 0));                /* a citizen only by the plain digit */
    MK_CHECK(t, !mk_rrn_check_ok("9906305112234", 1));
    MK_CHECK(t, mk_rrn_check_ok("9001011234560", 1));                 /* 8 + 2 wraps to 0 */
    MK_CHECK(t, mk_rrn_date_ok(1, 31) && mk_rrn_date_ok(2, 29) && mk_rrn_date_ok(12, 31) && mk_rrn_date_ok(4, 30));
    MK_CHECK(t, !mk_rrn_date_ok(13, 1) && !mk_rrn_date_ok(0, 1) && !mk_rrn_date_ok(2, 30) && !mk_rrn_date_ok(4, 31) && !mk_rrn_date_ok(1, 0) && !mk_rrn_date_ok(1, 32));
    MK_CHECK(t, mk_rrn_implausible(2000, 45, 1, 1, 2026, 12, 18));    /* born in 2045 */
    MK_CHECK(t, !mk_rrn_implausible(2000, 26, 12, 18, 2026, 12, 18)); /* born today */
    MK_CHECK(t, mk_rrn_implausible(2000, 26, 12, 19, 2026, 12, 18));  /* born tomorrow */
    MK_CHECK(t, !mk_rrn_implausible(1900, 26, 12, 18, 2026, 12, 18)); /* exactly 100 */
    MK_CHECK(t, mk_rrn_implausible(1900, 25, 12, 18, 2026, 12, 18));  /* 101 today */
    MK_CHECK(t, !mk_rrn_implausible(1900, 25, 12, 19, 2026, 12, 18)); /* still 100: the birthday is tomorrow */
    MK_CHECK(t, mk_rrn_implausible(1900, 11, 1, 1, 2026, 12, 18));
    {
        int sub = 0;
        MK_CHECK_INT(t, mk_phone_prefix("01012345678", &sub), 3); MK_CHECK_INT(t, sub, MK_PHONE_MOBILE);
        MK_CHECK_INT(t, mk_phone_prefix("0212345678", &sub), 2); MK_CHECK_INT(t, sub, MK_PHONE_LANDLINE);
        MK_CHECK_INT(t, mk_phone_prefix("0507123", &sub), 4); MK_CHECK_INT(t, sub, MK_PHONE_SAFE);
        MK_CHECK_INT(t, mk_phone_prefix("0301234567", &sub), 0);
        MK_CHECK_INT(t, mk_phone_prefix("0701234567", &sub), 3); MK_CHECK_INT(t, sub, MK_PHONE_VOIP);
    }
}

/* ---------------------------------------------------------------- 주민등록번호 */

static void t_rrn_preset(mk_test *t)                              /* the mark covers exactly the digits the preset removes */
{
    static const char *const in[] = { "주민등록번호 900101-1234568", "9 0 0 1 0 1 - 1 2 3 4 5 6 8", "900101-\n1234568", "9001011234568", "900101 - 1234568", NULL };
    static const char *const b6[] = { "234568", "2 3 4 5 6 8", "234568", "234568", "234568" };
    int i;
    for (i = 0; in[i]; i++) {
        mk_pii_cfg c = k_cfg;
        sc x;
        c.rrn_mask = MK_RRN_BACK6;
        sc_run(&x, in[i], &c);
        ckf(t, x.ml.n == 1, "preset back6 \"%.30s\": %d matches", in[i], x.ml.n);
        if (x.ml.n == 1) MK_CHECK_STR(t, rng(&x, x.ml.a[0].mb, x.ml.a[0].me), b6[i]);
        sc_free(&x);
    }
    {
        mk_pii_cfg c = k_cfg;
        sc x;
        c.rrn_mask = MK_RRN_BACK7;
        sc_run(&x, "주민등록번호 900101-1234568", &c);
        MK_CHECK_INT(t, x.ml.n, 1);
        MK_CHECK_STR(t, rng(&x, x.ml.a[0].mb, x.ml.a[0].me), "1234568");
        MK_CHECK_STR(t, rng(&x, x.ml.a[0].begin, x.ml.a[0].end), "900101-1234568");   /* quads always cover the whole number */
        sc_free(&x);
        sc_run(&x, "9 0 0 1 0 1 - 1 2 3 4 5 6 8", &c);
        MK_CHECK_STR(t, rng(&x, x.ml.a[0].mb, x.ml.a[0].me), "1 2 3 4 5 6 8");
        sc_free(&x);
        c.rrn_mask = MK_RRN_FULL;
        sc_run(&x, "주민등록번호 900101-1234568", &c);
        MK_CHECK_STR(t, rng(&x, x.ml.a[0].mb, x.ml.a[0].me), "900101-1234568");
        sc_free(&x);
        sc_run(&x, "900101-\n1234568", &c);
        MK_CHECK_STR(t, rng(&x, x.ml.a[0].mb, x.ml.a[0].me), "900101-\n1234568");
        sc_free(&x);
    }
    {
        sc x;
        sc_run(&x, "900101-1******", &k_cfg);                       /* already masked: the mark would remove the visible front part */
        ckf(t, x.ml.n == 1 && x.ml.a[0].subtype == MK_RRN_SUB_MASKED, "masked: %d matches", x.ml.n);
        if (x.ml.n == 1) {
            MK_CHECK_STR(t, rng(&x, x.ml.a[0].mb, x.ml.a[0].me), "900101-1");
            MK_CHECK_STR(t, rng(&x, x.ml.a[0].begin, x.ml.a[0].end), "900101-1******");
            MK_CHECK_STR(t, x.ml.a[0].norm, "9001011");
            MK_CHECK(t, !x.ml.a[0].checked && (x.ml.a[0].flags & MK_HIT_MASKED_ALREADY));
        }
        sc_free(&x);
    }
}

static void t_rrn_masked(mk_test *t)
{
    static const char *const yes[] = { "900101-1******", "900101-1xxxxxx", "900101-1XXXXXX", "900101-1●●●●●●", "900101-1○○○○○○", "900101-1######", "900101-1■■■■■■", "900101-1＊＊＊＊＊＊", "900101 - 1******" };
    size_t i;
    for (i = 0; i < sizeof yes / sizeof yes[0]; i++) ck1(t, yes[i], &k_cfg, "rrn_masked", MK_CONF_LOW, 0, "9001011", 0);
    none(t, "900101-1*****", &k_cfg);                               /* five stars: not the masked shape */
    none(t, "900101-1*******", &k_cfg);                             /* seven: not either */
    none(t, "901301-1******", &k_cfg);                              /* month 13 */
}

static void t_rrn_context(mk_test *t)
{
    /* the label raises a failing number from Medium to High; before the number only; the longest label wins */
    ck1(t, "901231-1234567", &k_cfg, "rrn", MK_CONF_MEDIUM, 1, "9012311234567", 0);
    ck1(t, "주민등록번호 901231-1234567", &k_cfg, "rrn", MK_CONF_HIGH, 1, "9012311234567", 0);
    ck1(t, "주민번호 901231-1234567", &k_cfg, "rrn", MK_CONF_HIGH, 1, "9012311234567", 0);
    ck1(t, "주민 번호 901231-1234567", &k_cfg, "rrn", MK_CONF_HIGH, 1, "9012311234567", 0);
    ck1(t, "주 민 등 록 번 호: 901231-1234567", &k_cfg, "rrn", MK_CONF_HIGH, 1, "9012311234567", 0);   /* spaced label of a 한글 form */
    ck1(t, "외국인 등록번호 901231-1234567", &k_cfg, "rrn", MK_CONF_HIGH, 1, "9012311234567", 0);
    ck1(t, "등록번호 901231-1234567", &k_cfg, "rrn", MK_CONF_HIGH, 1, "9012311234567", 0);
    ck1(t, "RRN 901231-1234567", &k_cfg, "rrn", MK_CONF_HIGH, 1, "9012311234567", 0);
    ck1(t, "rrn: 901231-1234567", &k_cfg, "rrn", MK_CONF_HIGH, 1, "9012311234567", 0);
    ck1(t, "Resident Registration No. 901231-1234567", &k_cfg, "rrn", MK_CONF_HIGH, 1, "9012311234567", 0);
    ck1(t, "901231-1234567 주민등록번호", &k_cfg, "rrn", MK_CONF_MEDIUM, 1, "9012311234567", 0);       /* a label after the number is not context */
    ck1(t, "ARRN 901231-1234567", &k_cfg, "rrn", MK_CONF_MEDIUM, 1, "9012311234567", 0);             /* Latin labels need a word boundary */
    /* counter-context: the corporate labels contain 등록번호 or sit beside it, the longer label wins */
    ck1(t, "법인등록번호 901231-1234567", &k_cfg, "corpno", MK_CONF_LOW, 0, "9012311234567", 0);
    ck1(t, "법인번호 901231-1234567", &k_cfg, "corpno", MK_CONF_LOW, 0, "9012311234567", 0);
    ck1(t, "등기번호 901231-1234567", &k_cfg, "corpno", MK_CONF_LOW, 0, "9012311234567", 0);
    ck1(t, "corporate registration no 901231-1234567", &k_cfg, "corpno", MK_CONF_LOW, 0, "9012311234567", 0);
    ck1(t, "주민등록번호 법인번호 901231-1234567", &k_cfg, "rrn", MK_CONF_HIGH, 1, "9012311234567", 0);        /* 1.0.1: one field for either number: a person's number until shown otherwise */
    none(t, "134511-0123456", &k_cfg);
    ck1(t, "법인등록번호 134511-0123456", &k_cfg, "corpno", MK_CONF_LOW, 0, "1345110123456", 0);        /* a corporate number need not hold a date */
    /* serial-number labels lower one level */
    ck1(t, "관리번호 900101-1234568", &k_cfg, "rrn", MK_CONF_MEDIUM, 1, "9001011234568", 0);
    ck1(t, "일련번호 900101-1234568", &k_cfg, "rrn", MK_CONF_MEDIUM, 1, "9001011234568", 0);
    ck1(t, "문서번호 901231-1234567", &k_cfg, "rrn", MK_CONF_LOW, 0, "9012311234567", 0);
    /* rows: an unbound label in the previous row, a table's header cell, and a label that already has its value */
    ck1(t, "주민등록번호\n901231-1234567", &k_cfg, "rrn", MK_CONF_HIGH, 1, "9012311234567", 0);
    ck1(t, "성명\t주민등록번호\n홍길동\t901231-1234567", &k_cfg, "rrn", MK_CONF_HIGH, 1, "9012311234567", 0);
    {
        mk_pii_list l;
        memset(&l, 0, sizeof l);
        mk_pii_scan_string("주민등록번호 900101-1234568\n901231-1234567", &k_cfg, PII_TYPES, 0, MK_LOC_PAGE, "", &l);
        ckf(t, l.n == 2 && l.a[0].h.conf == MK_CONF_HIGH && l.a[1].h.conf == MK_CONF_MEDIUM, "a label with its own value does not label the row below: %d, %d",
            l.n, l.n == 2 ? (int)l.a[1].h.conf : 0);
        mk_pii_list_free(&l);
    }
}

/* The classes found before the first "X" of the text. */
static unsigned ctx_at(const char *text, const mk_pii_label *tab, mk_pii_ctx *cx)
{
    mk_norm m;
    mk_pii_stream st;
    int pos;
    mk_pii_string_stream(&m, text);
    mk_pii_stream_of(&m, &st);
    for (pos = 0; pos < m.n && m.cp[pos] != 'X'; pos++) { }
    mk_pii_context(&st, pos, tab, cx);
    mk_norm_free(&m);
    return cx->classes;
}

static void t_context(mk_test *t)                                  /* the label finder on its own, with a table of its own */
{
    static const mk_pii_label tab[] = { { "등록번호", 1 }, { "법인등록번호", 2 }, { "외국인등록번호", 1 }, { "전화", 4 }, { "연락처", 4 }, { NULL, 0 } };
    static const struct { const char *text; unsigned classes; const char *l0, *l1, *near; } c[] = {
        { "법인등록번호 X", 2, NULL, "법인등록번호", "법인등록번호" },                       /* the label inside the longer one is dropped */
        { "외국인등록번호 X", 1, "외국인등록번호", NULL, "외국인등록번호" },
        { "등록번호 X", 1, "등록번호", NULL, "등록번호" },
        { "등 록 번 호 X", 1, "등록번호", NULL, "등록번호" },                                 /* spaces inside a label are ignored */
        { "등록 X", 0, NULL, NULL, NULL },
        { "전화 연락처 X", 4, NULL, NULL, "연락처" },                                          /* the nearest label of any class */
        { "연락처 전화 X", 4, NULL, NULL, "전화" },
        { "전화\n연락처 X", 4, NULL, NULL, "연락처" },                                         /* the same row before the previous row */
        { "연락처\n전화 X", 4, NULL, NULL, "전화" },
        { "연락처\nX", 4, NULL, NULL, "연락처" },                                              /* an unbound label of the previous row */
        { "연락처 010\nX", 0, NULL, NULL, NULL },                                              /* a label that has its value does not label the next row */
        { "연락처\n\n전화\nX", 4, NULL, NULL, "전화" },                                         /* blank rows are no rows: the previous row is 전화 */
        { "연락처\nA\nX", 0, NULL, NULL, NULL },                                              /* two rows up is too far */
        { "X 전화", 0, NULL, NULL, NULL },                                                    /* after the position: not context */
    };
    char text[400];
    mk_pii_ctx cx;
    int i, n;
    for (i = 0; i < (int)(sizeof c / sizeof c[0]); i++) {
        ctx_at(c[i].text, tab, &cx);
        ckf(t, cx.classes == c[i].classes, "context case %d: classes %u, want %u", i, cx.classes, c[i].classes);
        ckf(t, (cx.label[0] == NULL) == (c[i].l0 == NULL) && (!c[i].l0 || strcmp(cx.label[0], c[i].l0) == 0), "context case %d: class 1 label", i);
        ckf(t, (cx.label[1] == NULL) == (c[i].l1 == NULL) && (!c[i].l1 || strcmp(cx.label[1], c[i].l1) == 0), "context case %d: class 2 label", i);
        ckf(t, (cx.nearest == NULL) == (c[i].near == NULL) && (!c[i].near || strcmp(cx.nearest, c[i].near) == 0), "context case %d: nearest label", i);
    }
    /* the windows: a label that starts 100 characters before the position is seen, 101 is not; in the previous row 120 and 121 */
    for (n = 98; n <= 99; n++) {
        int k = snprintf(text, sizeof text, "전화");
        memset(text + k, 'x', (size_t)n);
        text[k + n] = 'X'; text[k + n + 1] = '\0';
        MK_CHECK_INT(t, ctx_at(text, tab, &cx), n == 98 ? 4 : 0);
    }
    for (n = 118; n <= 119; n++) {
        int k = snprintf(text, sizeof text, "전화");
        memset(text + k, 'x', (size_t)n);
        text[k + n] = '\n'; text[k + n + 1] = 'X'; text[k + n + 2] = '\0';
        MK_CHECK_INT(t, ctx_at(text, tab, &cx), n == 118 ? 4 : 0);
    }
}

static void t_rrn_shapes(mk_test *t)
{
    /* separators: every form of design 5.3.1, and the ones it does not list */
    ck1(t, "900101-1234568", &k_cfg, "rrn", MK_CONF_HIGH, 1, "9001011234568", 0);
    ck1(t, "900101 - 1234568", &k_cfg, "rrn", MK_CONF_HIGH, 1, "9001011234568", 0);
    ck1(t, "900101 1234568", &k_cfg, "rrn", MK_CONF_HIGH, 1, "9001011234568", 0);
    ck1(t, "900101\n1234568", &k_cfg, "rrn", MK_CONF_HIGH, 1, "9001011234568", 0);
    ck1(t, "900101-\n1234568", &k_cfg, "rrn", MK_CONF_HIGH, 1, "9001011234568", 0);
    ck1(t, "900101\n-1234568", &k_cfg, "rrn", MK_CONF_HIGH, 1, "9001011234568", 0);
    ck1(t, "９００１０１－１２３４５６８", &k_cfg, "rrn", MK_CONF_HIGH, 1, "9001011234568", 0);
    ck1(t, "900101–1234568", &k_cfg, "rrn", MK_CONF_HIGH, 1, "9001011234568", 0);          /* en dash */
    ck1(t, "9 0 0 1 0 1 - 1 2 3 4 5 6 8", &k_cfg, "rrn", MK_CONF_HIGH, 1, "9001011234568", 0);
    ck1(t, "9 0 0 1 0 1 1 2 3 4 5 6 8", &k_cfg, "rrn", MK_CONF_HIGH, 1, "9001011234568", 0);
    none(t, "9 0 0 1 0 1 1 2 3 4 5 6 8 9", &k_cfg);                      /* a longer letter-spaced chain */
    ck1(t, "1 9 0 0 1 0 1 - 1 2 3 4 5 6 8", &k_cfg, "rrn", MK_CONF_LOW, 0, "9001011234568", MK_TAG_LONG_CHAIN);      /* 1.0.2: a row number before it? Its hyphen says enough to list it */
    none(t, "1 9 0 0 1 0 1 1 2 3 4 5 6 8", &k_cfg);
    ck1(t, "12 9 0 0 1 0 1 - 1 2 3 4 5 6 8", &k_cfg, "rrn", MK_CONF_HIGH, 1, "9001011234568", 0);
    ck1(t, "9 0 0 1 0 1-1 2 3 4 5 6 8", &k_cfg, "rrn", MK_CONF_HIGH, 1, "9001011234568", 0);           /* 1.0.1: a hyphen between two spaced groups, or a spaced and a plain one */
    ck1(t, "9 0 0 1 0 1 - 1234568", &k_cfg, "rrn", MK_CONF_HIGH, 1, "9001011234568", 0);
    ck1(t, "9 001 01-1 234 568", &k_cfg, "rrn", MK_CONF_HIGH, 1, "9001011234568", 0);                /* 1.0.2: uneven letter spacing, and one digit to a box */
    ck1(t, "90 01 01 - 1234567", &k_cfg, "rrn", MK_CONF_MEDIUM, 1, "9001011234567", 0);
    ck1(t, "90 0101 -12345 68", &k_cfg, "rrn", MK_CONF_HIGH, 1, "9001011234568", 0);
    ck1(t, "9\t0\t0\t1\t0\t1\t-\t1\t2\t3\t4\t5\t6\t8", &k_cfg, "rrn", MK_CONF_HIGH, 1, "9001011234568", 0);
    ck1(t, "9\t0\t0\t1\t0\t1\t1\t2\t3\t4\t5\t6\t8", &k_cfg, "rrn", MK_CONF_MEDIUM, 1, "9001011234568", 0);
    none(t, "9 001 01 1 234 568", &k_cfg); none(t, "9 013 32-1 234 567", &k_cfg); none(t, "9 001 01-1 234 5689", &k_cfg);
    none(t, "0\t1\t0\t1\t0\t1\t1\t0\t1\t1\t0\t0\t1", &k_cfg);                                       /* a row of flags */
    ck1(t, "9\t0\t0\t1\t0\t1\t1\t2\t3\t4\t5\t6\t8\t3", &k_cfg, "rrn", MK_CONF_LOW, 0, "9001011234568", MK_TAG_LONG_CHAIN);      /* one more cell: a column of its own? */
    none(t, "9\t0\t0\t1\t0\t1\t1\t2\t3\t4\t5\t6\t8\t3\t7", &k_cfg);
    none(t, "900101 1 2 3 4 5 6 8", &k_cfg);                             /* without a hyphen a row of single digits is a row of single digits */
    none(t, "900101\t1234567", &k_cfg);                                  /* two cells are two values, unless the label or the check digit says something else (t_rrn_written) */
    /* boundaries */
    none(t, "90010112345689", &k_cfg);
    none(t, "1900101-1234568", &k_cfg);
    none(t, "900101-12345689", &k_cfg);
    ck1(t, "A900101-1234568", &k_cfg, "rrn", MK_CONF_HIGH, 1, "9001011234568", 0);
    ck1(t, "900101-1234568A", &k_cfg, "rrn", MK_CONF_HIGH, 1, "9001011234568", 0);
    ck1(t, "123-900101-1234568-01", &k_cfg, "rrn", MK_CONF_LOW, 0, "9001011234568", MK_TAG_LONG_CHAIN);
    ck1(t, "123-900101-1234568", &k_cfg, "rrn", MK_CONF_LOW, 0, "9001011234568", MK_TAG_LONG_CHAIN);
    ck1(t, "900101-1234568-01", &k_cfg, "rrn", MK_CONF_LOW, 0, "9001011234568", MK_TAG_LONG_CHAIN);
    ck1(t, "123 900101-1234568 01", &k_cfg, "rrn", MK_CONF_HIGH, 1, "9001011234568", 0);   /* a space is not a hyphenated chain */
    /* dates */
    none(t, "901332-1234567", &k_cfg);
    none(t, "900230-1234567", &k_cfg);
    none(t, "900431-1234567", &k_cfg);
    none(t, "900100-1234567", &k_cfg);
    ck1(t, "900229-1234568", &k_cfg, "rrn", MK_CONF_MEDIUM, 1, "9002291234568", 0);        /* February 29 is allowed without looking at the year */
    /* G: foreigner, 1800s, and what the century does */
    ck1(t, "990630-5112233", &k_cfg, "frn", MK_CONF_HIGH, 1, "9906305112233", 0);
    ck1(t, "990630-5112235", &k_cfg, "frn", MK_CONF_HIGH, 1, "9906305112235", 0);
    ck1(t, "990630-5112234", &k_cfg, "frn", MK_CONF_MEDIUM, 1, "9906305112234", 0);
    ck1(t, "990630-6112233", &k_cfg, "frn", MK_CONF_MEDIUM, 1, "9906306112233", 0);        /* the check digit depends on every digit */
    ck1(t, "900101-9234567", &k_cfg, "rrn", MK_CONF_LOW, 0, "9001019234567", 0);
    ck1(t, "900101-0234567", &k_cfg, "rrn", MK_CONF_LOW, 0, "9001010234567", 0);
}

/* 1.0.1: a space or a cell gap on either side of the hyphen, and other marks in its place. */
static void t_rrn_separators(mk_test *t)
{
    static const char *const hy[] = { "900101- 1234568", "900101 -1234568", "900101 -\n1234568", "900101\n- 1234568", "900101\t-\t1234568", "900101-\t1234568", NULL };
    static const char *const odd[] = { "900101.1234568", "900101 . 1234568", "900101·1234568", "900101/1234568", "900101_1234568", "900101~1234568", "900101=1234568", NULL };
    int i;
    for (i = 0; hy[i]; i++) ck1(t, hy[i], &k_cfg, "rrn", MK_CONF_HIGH, 1, "9001011234568", 0);
    ck1(t, "901231- 1234567", &k_cfg, "rrn", MK_CONF_MEDIUM, 1, "9012311234567", 0);                   /* as with a plain hyphen: a failing check digit is Medium */
    for (i = 0; odd[i]; i++) ck1(t, odd[i], &k_cfg, "rrn", MK_CONF_MEDIUM, 1, "9001011234568", 0);
    ck1(t, "주민등록번호 900101.1234568", &k_cfg, "rrn", MK_CONF_HIGH, 1, "9001011234568", 0);
    ck1(t, "901231.1234567", &k_cfg, "rrn", MK_CONF_LOW, 0, "9012311234567", 0);                       /* no label, no check digit: listed, not ticked */
    ck1(t, "900101- 1******", &k_cfg, "rrn_masked", MK_CONF_LOW, 0, "9001011", 0);
    ck1(t, "1.900101.1234568", &k_cfg, "rrn", MK_CONF_LOW, 0, "9001011234568", MK_TAG_LONG_CHAIN);
    ck1(t, "900101.1234568.2", &k_cfg, "rrn", MK_CONF_LOW, 0, "9001011234568", MK_TAG_LONG_CHAIN);
    none(t, "900101,1234568", &k_cfg);                                                                /* a comma separates the columns of a list */
    none(t, "900101---1234568", &k_cfg); none(t, "900101 - - 1234568", &k_cfg);
    none(t, "901332- 1234567", &k_cfg); none(t, "900101- 12345689", &k_cfg);
    none(t, "2026.12.18 - 2027.01.17", &k_cfg);
    {
        mk_pii_cfg c = k_cfg;
        sc x;
        c.rrn_mask = MK_RRN_BACK7;
        sc_run(&x, "900101 -1234568", &c);
        MK_CHECK_INT(t, x.ml.n, 1);
        if (x.ml.n == 1) { MK_CHECK_STR(t, rng(&x, x.ml.a[0].mb, x.ml.a[0].me), "1234568"); MK_CHECK_STR(t, rng(&x, x.ml.a[0].begin, x.ml.a[0].end), "900101 -1234568"); }
        sc_free(&x);
    }
}

/* 1.1: other ways to write one: the marks that people type for a hyphen, the birth date as a date, and the halves in two cells */
static void t_rrn_written(mk_test *t)
{
    static const char *const hy[] = { "900101ㅡ1234568", "900101─1234568", "900101\u00AD1234568", "900101 ㅡ 1234568", "900101--1234568", NULL };
    static const char *const odd[] = { "900101ㆍ1234568", "900101∙1234568", "900101•1234568", "900101:1234568", "900101+1234568", "90.01.01-1234568", "90-01-01-1234568", "90/01/01-1234568",
                                       "1990.01.01-1234568", "1990-01-01 - 1234568", "1990. 01. 01-1234568", NULL };
    int i;
    mk_pii_cfg c = k_cfg;
    sc x;
    for (i = 0; hy[i]; i++) ck1(t, hy[i], &k_cfg, "rrn", MK_CONF_HIGH, 1, "9001011234568", 0);
    for (i = 0; odd[i]; i++) ck1(t, odd[i], &k_cfg, "rrn", MK_CONF_MEDIUM, 1, "9001011234568", 0);
    ck1(t, "900102ㅡ1234567", &k_cfg, "rrn", MK_CONF_MEDIUM, 1, "9001021234567", 0);
    ck1(t, "900102ㆍ1234567", &k_cfg, "rrn", MK_CONF_LOW, 0, "9001021234567", 0);
    ck1(t, "90.01.17-1234567", &k_cfg, "rrn", MK_CONF_LOW, 0, "9001171234567", 0);                     /* no label, no check digit */
    ck1(t, "주민등록번호 90.01.17-1234567", &k_cfg, "rrn", MK_CONF_MEDIUM, 1, "9001171234567", 0);
    ck1(t, "주민등록번호 1990.01.01-1234568", &k_cfg, "rrn", MK_CONF_HIGH, 1, "9001011234568", 0);
    ck1(t, "12-90-01-01-1234568", &k_cfg, "rrn", MK_CONF_LOW, 0, "9001011234568", MK_TAG_LONG_CHAIN);
    ck1(t, "90.01.17-1******", &k_cfg, "rrn_masked", MK_CONF_LOW, 0, "9001171", 0);
    ck1(t, "900114-1◯◯◯◯◯◯", &k_cfg, "rrn_masked", MK_CONF_LOW, 0, "9001141", 0);
    ck1(t, "900114-1••••••", &k_cfg, "rrn_masked", MK_CONF_LOW, 0, "9001141", 0);
    none(t, "2024.01.21-1234567", &k_cfg);                                                            /* the day and the number of a document: 2024 and the 1 of the 1900s do not agree */
    none(t, "90.01.32-1234567", &k_cfg); none(t, "90.1.17-1234567", &k_cfg); none(t, "90.01-17-1234567", &k_cfg); none(t, "90.01.17 1234567", &k_cfg); none(t, "990.01.17-1234567", &k_cfg);
    /* two cells */
    ck1(t, "주민등록번호\t900101\t1234568", &k_cfg, "rrn", MK_CONF_MEDIUM, 1, "9001011234568", 0);
    ck1(t, "주민등록번호\t900101\t1234567", &k_cfg, "rrn", MK_CONF_LOW, 0, "9001011234567", 0);
    ck1(t, "성명\t주민등록번호\t비고\n홍길동\t900101\t1234567", &k_cfg, "rrn", MK_CONF_LOW, 0, "9001011234567", 0);
    ck1(t, "900101\t1234568", &k_cfg, "rrn", MK_CONF_LOW, 0, "9001011234568", 0);
    none(t, "240115\t1250000", &k_cfg); none(t, "240115\t3250000", &k_cfg);                            /* a date and an amount */
    none(t, "주민등록번호\t입사일\t급여\n900101-*******\t240115\t3250000", &k_cfg);
    c.rrn_mask = MK_RRN_BACK6;
    sc_run(&x, "90.01.17-1234567", &c);
    ckf(t, x.ml.n == 1 && !strcmp(rng(&x, x.ml.a[0].mb, x.ml.a[0].me), "234567"), "the mark of a dated number");
    sc_free(&x);
}

/* 1.0.1: whose number is it? A 법인등록번호 label speaks for the number that stands at it, not for every number after it. */
static void t_rrn_owner(mk_test *t)
{
    static const struct { const char *text; const char *k[2]; int conf[2]; } c[] = {
        { "법인등록번호 110111-1234567 대표자 주민등록번호 900101-1234568", { "corpno", "rrn" }, { MK_CONF_LOW, MK_CONF_HIGH } },
        { "법인등록번호 110111-1234567 대표자 900101-1234568", { "corpno", "rrn" }, { MK_CONF_LOW, MK_CONF_HIGH } },
        { "법인등록번호 110111-1234567 대표자 홍길동 901231-1234567", { "corpno", "rrn" }, { MK_CONF_LOW, MK_CONF_MEDIUM } },
        { "주민등록번호 901231-1234567 법인등록번호 110111-1234567", { "rrn", "corpno" }, { MK_CONF_HIGH, MK_CONF_LOW } },
        { "주민등록번호\t법인등록번호\n901231-1234567\t110111-0085450", { "rrn", "corpno" }, { MK_CONF_HIGH, MK_CONF_LOW } },      /* a table: the header of its own column */
        { "법인등록번호\t주민등록번호\n110111-0085450\t901231-1234567", { "corpno", "rrn" }, { MK_CONF_LOW, MK_CONF_HIGH } },
        { "법인등록번호\n110111-0085450 901231-1234567", { "corpno", "rrn" }, { MK_CONF_LOW, MK_CONF_MEDIUM } },                    /* the first number took the label above */
        { "법인등록번호 110111-0085450, 110111-2487050", { "corpno", "corpno" }, { MK_CONF_LOW, MK_CONF_LOW } },                      /* a list of them: the second has the check digit of one */
    };
    int i;
    for (i = 0; i < (int)(sizeof c / sizeof c[0]); i++) {
        mk_pii_list l;
        memset(&l, 0, sizeof l);
        mk_pii_scan_string(c[i].text, &k_cfg, 1u << MK_PII_RRN, 0, MK_LOC_PAGE, "", &l);
        ckf(t, l.n == 2 && !strcmp(kind_of(&l.a[0]), c[i].k[0]) && !strcmp(kind_of(&l.a[1]), c[i].k[1]) && (int)l.a[0].h.conf == c[i].conf[0] && (int)l.a[1].h.conf == c[i].conf[1],
            "owner case %d: %d item(s), %s %d, %s %d", i, l.n, l.n > 0 ? kind_of(&l.a[0]) : "-", l.n > 0 ? (int)l.a[0].h.conf : 0, l.n > 1 ? kind_of(&l.a[1]) : "-", l.n > 1 ? (int)l.a[1].h.conf : 0);
        mk_pii_list_free(&l);
    }
    /* one field for either number, as tax forms have it: a person's, unless the date cannot be a birthday and the check digit is a company's */
    ck1(t, "주민등록번호(법인등록번호) 901231-1234567", &k_cfg, "rrn", MK_CONF_HIGH, 1, "9012311234567", 0);
    ck1(t, "법인등록번호(주민등록번호): 901231-1234567", &k_cfg, "rrn", MK_CONF_HIGH, 1, "9012311234567", 0);
    ck1(t, "주민(법인)등록번호 901231-1234567", &k_cfg, "rrn", MK_CONF_HIGH, 1, "9012311234567", 0);
    ck1(t, "주민등록번호(법인등록번호) 110111-0085450", &k_cfg, "corpno", MK_CONF_LOW, 0, "1101110085450", 0);
    /* a person's number written at the wrong label: date and check digit speak for it, and a company's check digit does not */
    ck1(t, "법인등록번호 900101-1234568", &k_cfg, "rrn", MK_CONF_MEDIUM, 1, "9001011234568", 0);
    ck1(t, "법인등록번호 130111-0006246", &k_cfg, "corpno", MK_CONF_LOW, 0, "1301110006246", 0);
    /* the same for a serial number: one that has its value lowers nothing after it */
    ck1(t, "문서번호 2024-12 신청인 901231-1234567", &k_cfg, "rrn", MK_CONF_MEDIUM, 1, "9012311234567", 0);
    ck1(t, "문서번호 901231-1234567", &k_cfg, "rrn", MK_CONF_LOW, 0, "9012311234567", 0);
}

static const mk_pii_m *only(const sc *x) { return x->ml.n == 1 ? &x->ml.a[0] : NULL; }

static void t_age_boundary(mk_test *t)
{
    char n[20], norm[16];
    mk_pii_cfg c = k_cfg;
    sc x;
    snprintf(n, sizeof n, "251218-1000000");
    n[13] = mk_rrn_check_digit("251218100000");
    snprintf(norm, sizeof norm, "2512181000000");
    norm[12] = n[13];
    c.year = 2026; c.month = 12; c.day = 17;                           /* born 1925-12-18: 100 until tomorrow, High */
    sc_run(&x, n, &c);
    ckf(t, only(&x) && only(&x)->conf == MK_CONF_HIGH && strcmp(only(&x)->norm, norm) == 0, "age 100 on the day before the birthday: %d matches", x.ml.n);
    sc_free(&x);
    c.day = 18;                                                       /* 101 today: one level lower */
    sc_run(&x, n, &c);
    ckf(t, only(&x) && only(&x)->conf == MK_CONF_MEDIUM, "age 101 on the birthday: %d matches", x.ml.n);
    sc_free(&x);
    c.year = 2027; c.month = 1; c.day = 1;
    sc_run(&x, n, &c);
    ckf(t, only(&x) && only(&x)->conf == MK_CONF_MEDIUM, "age 101: %d matches", x.ml.n);
    sc_free(&x);
    snprintf(n, sizeof n, "451218-3000000");                         /* born in 2045: the future */
    n[13] = mk_rrn_check_digit("451218300000");
    sc_run(&x, n, &k_cfg);
    ckf(t, only(&x) && only(&x)->conf == MK_CONF_MEDIUM, "born in the future: %d matches", x.ml.n);
    sc_free(&x);
    snprintf(n, sizeof n, "261218-4000000");                         /* born today: plausible */
    n[13] = mk_rrn_check_digit("261218400000");
    sc_run(&x, n, &k_cfg);
    ckf(t, only(&x) && only(&x)->conf == MK_CONF_HIGH, "born today: %d matches", x.ml.n);
    sc_free(&x);
}

/* ---------------------------------------------------------------- phone numbers */

static void t_phone_forms(mk_test *t)
{
    mk_pii_cfg rep = k_cfg;
    sc x;
    rep.phone_rep = 1;
    ck1(t, "+82-2-123-4567", &k_cfg, "landline", MK_CONF_HIGH, 1, "021234567", 0);
    ck1(t, "+82 2 123 4567", &k_cfg, "landline", MK_CONF_HIGH, 1, "021234567", 0);
    ck1(t, "+82 (0)2-123-4567", &k_cfg, "landline", MK_CONF_HIGH, 1, "021234567", 0);
    ck1(t, "+82(0)10-1234-5678", &k_cfg, "mobile", MK_CONF_HIGH, 1, "01012345678", 0);
    ck1(t, "+82-(0)10 1234 5678", &k_cfg, "mobile", MK_CONF_HIGH, 1, "01012345678", 0);
    ck1(t, "+821012345678", &k_cfg, "mobile", MK_CONF_HIGH, 1, "01012345678", 0);
    ck1(t, "00821012345678", &k_cfg, "mobile", MK_CONF_HIGH, 1, "01012345678", 0);
    none(t, "821012345678", &k_cfg);                                 /* 82 without a separator is no country code */
    ck1(t, "+82-70-1234-5678", &k_cfg, "voip", MK_CONF_HIGH, 1, "07012345678", 0);
    ck1(t, "+82-507-1234-5678", &k_cfg, "safe", MK_CONF_HIGH, 1, "050712345678", 0);
    ck1(t, "82 10 1234 5678", &k_cfg, "mobile", MK_CONF_LOW, 0, "01012345678", 0);        /* no +: one level lower than Medium (spaces, no label) */
    ck1(t, "031-1234-5678", &k_cfg, "landline", MK_CONF_HIGH, 1, "03112345678", 0);
    ck1(t, "(031)123-4567", &k_cfg, "landline", MK_CONF_HIGH, 1, "0311234567", 0);
    ck1(t, "(02)1234 5678", &k_cfg, "landline", MK_CONF_HIGH, 1, "0212345678", 0);
    ck1(t, "(02) 123 4567", &k_cfg, "landline", MK_CONF_HIGH, 1, "021234567", 0);
    ck1(t, "070 1234 5678", &k_cfg, "voip", MK_CONF_MEDIUM, 1, "07012345678", 0);
    ck1(t, "0701234567", &k_cfg, "voip", MK_CONF_LOW, 0, "0701234567", 0);
    ck1(t, "0111234567", &k_cfg, "mobile", MK_CONF_MEDIUM, 1, "0111234567", 0);          /* 011 without separators, ten digits */
    ck1(t, "01112345678", &k_cfg, "mobile", MK_CONF_MEDIUM, 1, "01112345678", 0);
    ck1(t, "0507-123-4567", &k_cfg, "safe", MK_CONF_HIGH, 1, "05071234567", 0);
    ck1(t, "010-1234-5678.", &k_cfg, "mobile", MK_CONF_HIGH, 1, "01012345678", 0);
    ck1(t, "tel:02-123-4567", &k_cfg, "landline", MK_CONF_HIGH, 1, "021234567", 0);
    /* extensions */
    ck1(t, "02-123-4567 내선 123", &k_cfg, "landline", MK_CONF_HIGH, 1, "021234567", 0);
    ck1(t, "02-123-4567 ext. 12", &k_cfg, "landline", MK_CONF_HIGH, 1, "021234567", 0);
    ck1(t, "02-123-4567x12", &k_cfg, "landline", MK_CONF_HIGH, 1, "021234567", 0);
    ck1(t, "02-123-4567 교환 5", &k_cfg, "landline", MK_CONF_HIGH, 1, "021234567", 0);
    sc_run(&x, "02-123-4567 내선", &k_cfg);                               /* a keyword without digits is no extension */
    ckf(t, only(&x) && strcmp(rng(&x, only(&x)->begin, only(&x)->end), "02-123-4567") == 0, "extension without digits");
    sc_free(&x);
    sc_run(&x, "02-123-4567 내선 123456", &k_cfg);                        /* six digits are too many for an extension */
    ckf(t, only(&x) && strcmp(rng(&x, only(&x)->begin, only(&x)->end), "02-123-4567") == 0, "extension of six digits");
    sc_free(&x);
    sc_run(&x, "02-123-4567 내선 123", &k_cfg);
    ckf(t, only(&x) && strcmp(rng(&x, only(&x)->mb, only(&x)->me), "02-123-4567 내선 123") == 0, "the mark includes the extension by default");
    sc_free(&x);
    {
        mk_pii_cfg c = k_cfg;
        c.phone_ext = 0;
        sc_run(&x, "02-123-4567 내선 123", &c);
        ckf(t, only(&x) && strcmp(rng(&x, only(&x)->mb, only(&x)->me), "02-123-4567") == 0 && strcmp(rng(&x, only(&x)->begin, only(&x)->end), "02-123-4567 내선 123") == 0,
            "phone_include_ext off: the mark stops before the extension, the match still covers it");
        sc_free(&x);
    }
    /* WP-2.3: a spaced hyphen between the groups ("010 - 1234 - 5678"), as 5.3.1 has it for a 주민등록번호; it was missed by every phone scan before */
    ck1(t, "010 - 1234 - 5678", &k_cfg, "mobile", MK_CONF_MEDIUM, 1, "01012345678", 0);
    ck1(t, "연락처 010 - 1234 - 5678", &k_cfg, "mobile", MK_CONF_HIGH, 1, "01012345678", 0);
    ck1(t, "02 - 123 - 4567", &k_cfg, "landline", MK_CONF_MEDIUM, 1, "021234567", 0);
    none(t, "2026 - 12 - 18", &k_cfg); none(t, "02 - 12 - 2026", &k_cfg); none(t, "010 - 12 - 34567", &k_cfg); none(t, "010 - 1234 - 56789", &k_cfg);
    /* follow-up: the area code closed by a lone bracket, common in Korean business documents */
    ck1(t, "02)345-6789", &k_cfg, "landline", MK_CONF_HIGH, 1, "023456789", 0);
    ck1(t, "02) 345-6789", &k_cfg, "landline", MK_CONF_HIGH, 1, "023456789", 0);
    ck1(t, "031)777-8899", &k_cfg, "landline", MK_CONF_HIGH, 1, "0317778899", 0);
    ck1(t, "(02)345-6789", &k_cfg, "landline", MK_CONF_HIGH, 1, "023456789", 0);
    ck1(t, "전화 02)3456-7890", &k_cfg, "landline", MK_CONF_HIGH, 1, "0234567890", 0);
    none(t, "02)12-2026", &k_cfg); none(t, "02)3456", &k_cfg); none(t, "2026)12-18", &k_cfg); none(t, "(031)12-3456", &k_cfg);
    /* representative numbers: absent unless asked for */
    none(t, "1588-1234", &k_cfg); none(t, "1544-0000", &k_cfg); none(t, "1644-1234", &k_cfg); none(t, "1899-0000", &k_cfg); none(t, "080-123-4567", &k_cfg);
    ck1(t, "1588-1234", &rep, "representative", MK_CONF_MEDIUM, 1, "15881234", 0);
    ck1(t, "1544-0000", &rep, "representative", MK_CONF_MEDIUM, 1, "15440000", 0);
    ck1(t, "1644-1234", &rep, "representative", MK_CONF_MEDIUM, 1, "16441234", 0);
    ck1(t, "1899 0000", &rep, "representative", MK_CONF_MEDIUM, 1, "18990000", 0);
    ck1(t, "080-123-4567", &rep, "representative", MK_CONF_MEDIUM, 1, "0801234567", 0);
    ck1(t, "080-1234-5678", &rep, "representative", MK_CONF_MEDIUM, 1, "08012345678", 0);
    none(t, "1488-1234", &rep); none(t, "1588-123", &rep); none(t, "2026-1234", &rep); none(t, "11588-1234", &rep);
    ck1(t, "1588-1234-5", &rep, "representative", MK_CONF_LOW, 0, "15881234", MK_TAG_LONG_CHAIN);
    ck1(t, "고객센터 1544-0000", &rep, "representative", MK_CONF_MEDIUM, 1, "15440000", 0);
}

/* 1.0.1: a closing bracket after any prefix, a space on one side of the hyphen, and the last two groups written as one. */
static void t_phone_variants(mk_test *t)
{
    ck1(t, "010)1234-5678", &k_cfg, "mobile", MK_CONF_HIGH, 1, "01012345678", 0);
    ck1(t, "(010) 2345-6789", &k_cfg, "mobile", MK_CONF_HIGH, 1, "01023456789", 0);
    ck1(t, "(010)2345-6789", &k_cfg, "mobile", MK_CONF_HIGH, 1, "01023456789", 0);
    ck1(t, "070) 1234-5678", &k_cfg, "voip", MK_CONF_HIGH, 1, "07012345678", 0);
    ck1(t, "010-34567890", &k_cfg, "mobile", MK_CONF_MEDIUM, 1, "01034567890", 0);
    ck1(t, "휴대폰 010 34567890", &k_cfg, "mobile", MK_CONF_HIGH, 1, "01034567890", 0);
    ck1(t, "010)34567890", &k_cfg, "mobile", MK_CONF_MEDIUM, 1, "01034567890", 0);
    ck1(t, "+82-10-34567890", &k_cfg, "mobile", MK_CONF_HIGH, 1, "01034567890", 0);
    ck1(t, "02-34567890", &k_cfg, "landline", MK_CONF_LOW, 0, "0234567890", 0);                       /* as a number without separators: a label makes it Medium */
    ck1(t, "전화 02-34567890", &k_cfg, "landline", MK_CONF_MEDIUM, 1, "0234567890", 0);
    ck1(t, "010- 1234- 5678", &k_cfg, "mobile", MK_CONF_MEDIUM, 1, "01012345678", 0);
    ck1(t, "연락처 010 -1234 -5678", &k_cfg, "mobile", MK_CONF_HIGH, 1, "01012345678", 0);
    none(t, "010-3456789", &k_cfg); none(t, "010-345678901", &k_cfg); none(t, "010)123-4567", &k_cfg);
    none(t, "2026 -12 -18", &k_cfg); none(t, "02- 12- 2026", &k_cfg); none(t, "(010) 12-3456", &k_cfg);
    none(t, "080)123-4567", &k_cfg);
}

/* 1.1: the country code in brackets, the marks that people type for a hyphen or a dot, slashes, groups in cells */
static void t_phone_written(mk_test *t)
{
    static const char *const intl[] = { "(+82) 10-2345-6789", "(+82)10-2345-6789", "+82) 10-2345-6789", "(+82-10) 2345-6789", "+82 (10) 2345-6789", "+82-010-2345-6789", "(+82) (0)10-2345-6789", NULL };
    static const char *const dots[] = { "010 . 2345 . 6789", "010. 2345. 6789", "010ㆍ2345ㆍ6789", "010∙2345∙6789", "010•2345•6789", "010--2345--6789", "010.-2345-6789", "010/2345/6789",
                                        "010 / 2345 / 6789", "010/2345-6789", NULL };
    sc x;
    int i;
    for (i = 0; intl[i]; i++) ck1(t, intl[i], &k_cfg, "mobile", MK_CONF_HIGH, 1, "01023456789", 0);
    for (i = 0; dots[i]; i++) ck1(t, dots[i], &k_cfg, "mobile", MK_CONF_MEDIUM, 1, "01023456789", 0);
    ck1(t, "82)10-2345-6789", &k_cfg, "mobile", MK_CONF_MEDIUM, 1, "01023456789", 0);
    ck1(t, "(82-2) 723-4567", &k_cfg, "landline", MK_CONF_MEDIUM, 1, "027234567", 0);
    ck1(t, "(+82-2)723-4567", &k_cfg, "landline", MK_CONF_HIGH, 1, "027234567", 0);
    ck1(t, "+82-2)723-4567", &k_cfg, "landline", MK_CONF_HIGH, 1, "027234567", 0);
    ck1(t, "82) 2-723-4567", &k_cfg, "landline", MK_CONF_LOW, 0, "027234567", 0);                      /* or the 82nd item of a list */
    ck1(t, "홍길동(82) 010-2345-6789", &k_cfg, "mobile", MK_CONF_HIGH, 1, "01023456789", 0);           /* an age */
    ck1(t, "82 010-2345-6789", &k_cfg, "mobile", MK_CONF_HIGH, 1, "01023456789", 0);
    ck1(t, "010ㅡ2345ㅡ6789", &k_cfg, "mobile", MK_CONF_HIGH, 1, "01023456789", 0);
    ck1(t, "010─2345─6789", &k_cfg, "mobile", MK_CONF_HIGH, 1, "01023456789", 0);
    ck1(t, "02\u00AD723\u00AD4567", &k_cfg, "landline", MK_CONF_HIGH, 1, "027234567", 0);
    ck1(t, "02ㆍ723ㆍ4567", &k_cfg, "landline", MK_CONF_MEDIUM, 1, "027234567", 0);
    /* a slash, or a dot with a space, between the groups of a landline says little: a label has to say more */
    ck1(t, "02/723/4567", &k_cfg, "landline", MK_CONF_LOW, 0, "027234567", 0);
    ck1(t, "02/723-4567", &k_cfg, "landline", MK_CONF_LOW, 0, "027234567", 0);
    ck1(t, "02. 723. 4567", &k_cfg, "landline", MK_CONF_LOW, 0, "027234567", 0);
    ck1(t, "전화 02/723-4567", &k_cfg, "landline", MK_CONF_HIGH, 1, "027234567", 0);
    ck1(t, "2026/02/723-4567", &k_cfg, "landline", MK_CONF_LOW, 0, "027234567", MK_TAG_LONG_CHAIN);
    ck1(t, "Tel/010/2345/6789", &k_cfg, "mobile", MK_CONF_HIGH, 1, "01023456789", 0);
    none(t, "img/010/2345/6789.jpg", &k_cfg); none(t, "a/010/2345/6789/b", &k_cfg); none(t, "02-723/4567", &k_cfg); none(t, "02. 723-4567", &k_cfg); none(t, "02/12/2026", &k_cfg); none(t, "02/7234567", &k_cfg);
    ck1(t, "010-2345-6789/02", &k_cfg, "mobile", MK_CONF_HIGH, 1, "01023456789", 0);
    /* groups in cells */
    ck1(t, "전화\t010\t2345\t6789", &k_cfg, "mobile", MK_CONF_LOW, 0, "01023456789", 0);
    ck1(t, "전화\t02\t723\t4567", &k_cfg, "landline", MK_CONF_LOW, 0, "027234567", 0);
    ck1(t, "전화\t010\t2345-6789", &k_cfg, "mobile", MK_CONF_MEDIUM, 1, "01023456789", 0);
    ck1(t, "010\t2345\t6789", &k_cfg, "mobile", MK_CONF_LOW, 0, "01023456789", 0);
    none(t, "02\t723\t4567", &k_cfg); none(t, "월\t건수\t금액\n02\t350\t1200", &k_cfg); none(t, "02\t723-4567", &k_cfg); none(t, "010\t2345 6789", &k_cfg);
    /* an x at the start of the next line is no extension, and an extension does not take the next number */
    {
        mk_pii_list l;
        static const char *const two[] = { "010-1234-5678\nX 010-2345-6789", "+8210-1234-5678 x 010-2345-6789", "02-123-4567 내선 010 2345 6789", NULL };
        for (i = 0; two[i]; i++) {
            memset(&l, 0, sizeof l);
            mk_pii_scan_string(two[i], &k_cfg, PII_TYPES, 0, MK_LOC_PAGE, "", &l);
            ckf(t, l.n == 2 && !strcmp(l.a[1].h.normalized, "01023456789"), "\"%s\": %d numbers", two[i], l.n);
            mk_pii_list_free(&l);
        }
    }
    sc_run(&x, "02-123-4567 / 내선 123", &k_cfg);
    ckf(t, only(&x) && strcmp(rng(&x, only(&x)->mb, only(&x)->me), "02-123-4567 / 내선 123") == 0, "an extension after a slash");
    sc_free(&x);
}

/* 1.0.2: letter spacing: the page has a space, or a cell gap ("\t"), between the characters */
static void t_phone_spaced(mk_test *t)
{
    mk_pii_list l;
    sc x;
    memset(&l, 0, sizeof l);
    ck1(t, "0 1 0 - 2 3 4 5 - 6 7 8 9", &k_cfg, "mobile", MK_CONF_HIGH, 1, "01023456789", 0);
    ck1(t, "0 1 0-2 3 4 5-6 7 8 9", &k_cfg, "mobile", MK_CONF_HIGH, 1, "01023456789", 0);
    ck1(t, "0\t1\t0\t-\t2\t3\t4\t5\t-\t6\t7\t8\t9", &k_cfg, "mobile", MK_CONF_HIGH, 1, "01023456789", 0);
    ck1(t, "0 1 0 . 2 3 4 5 . 6 7 8 9", &k_cfg, "mobile", MK_CONF_MEDIUM, 1, "01023456789", 0);
    ck1(t, "0 1 0 2 3 4 5 6 7 8 9", &k_cfg, "mobile", MK_CONF_MEDIUM, 1, "01023456789", 0);
    ck1(t, "휴 대 폰 : 0 1 0 2 3 4 5 6 7 8 9", &k_cfg, "mobile", MK_CONF_HIGH, 1, "01023456789", 0);
    ck1(t, "0\t1\t0\t2\t3\t4\t5\t6\t7\t8\t9", &k_cfg, "mobile", MK_CONF_MEDIUM, 1, "01023456789", 0);          /* one digit to a box */
    ck1(t, "0 1 0 ) 2 3 4 5 - 6 7 8 9", &k_cfg, "mobile", MK_CONF_HIGH, 1, "01023456789", 0);
    ck1(t, "( 0 3 1 ) 7 7 7 - 8 8 9 9", &k_cfg, "landline", MK_CONF_HIGH, 1, "0317778899", 0);
    ck1(t, "( 02 ) 345-6789", &k_cfg, "landline", MK_CONF_HIGH, 1, "023456789", 0);
    ck1(t, "0 2 - 3 4 5 - 6 7 8 9", &k_cfg, "landline", MK_CONF_HIGH, 1, "023456789", 0);
    ck1(t, "0 2 3 4 5 6 7 8 9", &k_cfg, "landline", MK_CONF_LOW, 0, "023456789", 0);
    ck1(t, "0 5 0 7 - 2 3 4 - 5 6 7 8", &k_cfg, "safe", MK_CONF_HIGH, 1, "05072345678", 0);
    ck1(t, "+ 8 2 - 1 0 - 2 3 4 5 - 6 7 8 9", &k_cfg, "mobile", MK_CONF_HIGH, 1, "01023456789", 0);
    ck1(t, "8 2 - 1 0 - 2 3 4 5 - 6 7 8 9", &k_cfg, "mobile", MK_CONF_MEDIUM, 1, "01023456789", 0);
    ck1(t, "0 1 0 - 2 3 4 5 -\n6 7 8 9", &k_cfg, "mobile", MK_CONF_HIGH, 1, "01023456789", 0);
    ck1(t, "팩 스 0 2 - 3 4 5 - 6 7 8 9", &k_cfg, "fax", MK_CONF_HIGH, 1, "023456789", MK_TAG_LANDLINE);
    /* near the limit only some of the distances become a space: hyphens hold the number together */
    ck1(t, "01 0-23 45-6789", &k_cfg, "mobile", MK_CONF_HIGH, 1, "01023456789", 0);
    ck1(t, "0 10 -2345- 67 8 9.", &k_cfg, "mobile", MK_CONF_HIGH, 1, "01023456789", 0);
    ck1(t, "(031) 777-889 9", &k_cfg, "landline", MK_CONF_HIGH, 1, "0317778899", 0);
    none(t, "0 10 20 30 40 50", &k_cfg);                                                                     /* an axis: eleven digits that begin with 010 */
    none(t, "01 02 03 04 05 6", &k_cfg); none(t, "0 10 2345 6789", &k_cfg); none(t, "010 23 45 67 89", &k_cfg);
    /* rows of single digits */
    none(t, "0 1 0 1 1 0 1 0 0 1 1", &k_cfg); none(t, "0 1 0 2 3 4 5 6 7 8 9 1", &k_cfg); none(t, "3 0 1 0 2 3 4 5 6 7 8 9", &k_cfg);
    none(t, "0 1 0 - 2 3 4 5 - 6 7 8", &k_cfg); none(t, "0 2 - 1 2 - 2 0 2 6", &k_cfg); none(t, "2 0 2 6 - 1 2 - 1 8", &k_cfg);
    ck1(t, "0\t1\t6\t2\t3\t4\t5\t6\t7\t8\t9", &k_cfg, "mobile", MK_CONF_LOW, 0, "01623456789", 0);              /* cells, and not 010 */
    ck1(t, "3\t0\t1\t0\t2\t3\t4\t5\t6\t7\t8\t9", &k_cfg, "mobile", MK_CONF_LOW, 0, "01023456789", MK_TAG_LONG_CHAIN);
    ck1(t, "12\t0\t1\t0\t2\t3\t4\t5\t6\t7\t8\t9", &k_cfg, "mobile", MK_CONF_MEDIUM, 1, "01023456789", 0);                 /* a row number of two digits is another column */
    none(t, "3\t7\t0\t1\t0\t2\t3\t4\t5\t6\t7\t8\t9", &k_cfg);
    ck1(t, "0 1 0 - 2 3 4 5 - 6 7 8 9 1", &k_cfg, "mobile", MK_CONF_LOW, 0, "01023456789", MK_TAG_LONG_CHAIN);
    ck1(t, "9 0 1 0 - 2 3 4 5 - 6 7 8 9", &k_cfg, "mobile", MK_CONF_LOW, 0, "01023456789", MK_TAG_LONG_CHAIN);
    mk_pii_scan_string("0 1 0 - 2 3 4 5 - 6 7 8 9 0 2 - 3 4 5 - 6 7 8 9", &k_cfg, PII_TYPES, 0, MK_LOC_PAGE, "", &l);
    ckf(t, l.n == 2 && l.a[0].h.conf == MK_CONF_HIGH && l.a[1].h.conf == MK_CONF_HIGH, "two letter-spaced numbers on a row: %d items", l.n);
    mk_pii_list_free(&l);
    sc_run(&x, "0 2 - 1 2 3 - 4 5 6 7 내 선 1 2 3", &k_cfg);
    ckf(t, only(&x) && strcmp(rng(&x, only(&x)->mb, only(&x)->me), "0 2 - 1 2 3 - 4 5 6 7 내 선 1 2 3") == 0, "a letter-spaced extension");
    sc_free(&x);
    /* a figure before a number, which looks like an area code */
    ck1(t, "02 010-2345-6789", &k_cfg, "mobile", MK_CONF_HIGH, 1, "01023456789", 0);
    ck1(t, "031 010 2345 6789", &k_cfg, "mobile", MK_CONF_MEDIUM, 1, "01023456789", 0);
    ck1(t, "02 031 2345 6789", &k_cfg, "landline", MK_CONF_MEDIUM, 1, "03123456789", 0);
    ck1(t, "02 070-2345-6789", &k_cfg, "voip", MK_CONF_HIGH, 1, "07023456789", 0);
    ck1(t, "02-345-6789 010", &k_cfg, "landline", MK_CONF_HIGH, 1, "023456789", 0);
}

static void t_phone_rows(mk_test *t)
{
    mk_pii_list l;
    memset(&l, 0, sizeof l);
    /* two numbers side by side are two numbers: only a hyphen or dot chain is a longer number */
    mk_pii_scan_string("010-1234-5678 02-123-4567", &k_cfg, PII_TYPES, 0, MK_LOC_PAGE, "", &l);
    ckf(t, l.n == 2 && l.a[0].h.conf == MK_CONF_HIGH && l.a[1].h.conf == MK_CONF_HIGH, "two numbers after a space: %d, conf %d %d", l.n, l.n > 0 ? (int)l.a[0].h.conf : 0, l.n > 1 ? (int)l.a[1].h.conf : 0);
    mk_pii_list_free(&l);
    mk_pii_scan_string("010-1234-5678\n02-123-4567", &k_cfg, PII_TYPES, 0, MK_LOC_PAGE, "", &l);
    ckf(t, l.n == 2 && l.a[0].h.conf == MK_CONF_HIGH && l.a[1].h.conf == MK_CONF_HIGH, "two numbers on two rows: %d", l.n);
    mk_pii_list_free(&l);
    mk_pii_scan_string("010-1234-5678, 010-9876-5432 / 02-123-4567", &k_cfg, PII_TYPES, 0, MK_LOC_PAGE, "", &l);
    ckf(t, l.n == 3 && l.a[2].h.conf == MK_CONF_HIGH, "three numbers: %d", l.n);
    mk_pii_list_free(&l);
    mk_pii_scan_string("연락처 010-1111-2222\n010 1234 5678", &k_cfg, PII_TYPES, 0, MK_LOC_PAGE, "", &l);   /* a label with its own value does not label the row below */
    ckf(t, l.n == 2 && l.a[0].h.conf == MK_CONF_HIGH && l.a[1].h.conf == MK_CONF_MEDIUM, "label with its value, then a spaced number: %d items", l.n);
    mk_pii_list_free(&l);
    /* labels: weak separators need one; the previous row's unbound label counts, a label with its value does not */
    ck1(t, "010 1234 5678", &k_cfg, "mobile", MK_CONF_MEDIUM, 1, "01012345678", 0);
    ck1(t, "휴대폰 010 1234 5678", &k_cfg, "mobile", MK_CONF_HIGH, 1, "01012345678", 0);
    ck1(t, "휴대전화: 010 1234 5678", &k_cfg, "mobile", MK_CONF_HIGH, 1, "01012345678", 0);
    ck1(t, "Mobile 010 1234 5678", &k_cfg, "mobile", MK_CONF_HIGH, 1, "01012345678", 0);
    ck1(t, "M. 010 1234 5678", &k_cfg, "mobile", MK_CONF_HIGH, 1, "01012345678", 0);
    ck1(t, "H.P 01012345678", &k_cfg, "mobile", MK_CONF_HIGH, 1, "01012345678", 0);
    ck1(t, "HP: 01012345678", &k_cfg, "mobile", MK_CONF_HIGH, 1, "01012345678", 0);
    ck1(t, "☎ 02 123 4567", &k_cfg, "landline", MK_CONF_HIGH, 1, "021234567", 0);
    ck1(t, "AM. 010 1234 5678", &k_cfg, "mobile", MK_CONF_MEDIUM, 1, "01012345678", 0);   /* "M." inside a word is no label */
    ck1(t, "전화\n010 1234 5678", &k_cfg, "mobile", MK_CONF_HIGH, 1, "01012345678", 0);
    ck1(t, "전화\t010 1234 5678", &k_cfg, "mobile", MK_CONF_HIGH, 1, "01012345678", 0);
    /* account words lower one level and tag the number */
    ck1(t, "계좌 010-1234-5678", &k_cfg, "mobile", MK_CONF_MEDIUM, 1, "01012345678", MK_TAG_ACCOUNT_MAYBE);
    ck1(t, "예금주 홍길동 010-1234-5678", &k_cfg, "mobile", MK_CONF_MEDIUM, 1, "01012345678", MK_TAG_ACCOUNT_MAYBE);
    ck1(t, "입금 계좌 02-123-4567", &k_cfg, "landline", MK_CONF_MEDIUM, 1, "021234567", MK_TAG_ACCOUNT_MAYBE);
    ck1(t, "account 010-1234-5678", &k_cfg, "mobile", MK_CONF_MEDIUM, 1, "01012345678", MK_TAG_ACCOUNT_MAYBE);
    /* a bare line break is one level lower; a hyphen at the break is not */
    ck1(t, "010-1234\n5678", &k_cfg, "mobile", MK_CONF_MEDIUM, 1, "01012345678", 0);
    ck1(t, "010-1234-\n5678", &k_cfg, "mobile", MK_CONF_HIGH, 1, "01012345678", 0);
    ck1(t, "010\n-1234-5678", &k_cfg, "mobile", MK_CONF_HIGH, 1, "01012345678", 0);
    ck1(t, "010-\n1234\n5678", &k_cfg, "mobile", MK_CONF_MEDIUM, 1, "01012345678", 0);
    ck1(t, "02-123\n4567", &k_cfg, "landline", MK_CONF_MEDIUM, 1, "021234567", 0);
    /* fax: the subtype follows a fax label, the kind stays as a tag (decision 0002) */
    ck1(t, "팩스 02-123-4568", &k_cfg, "fax", MK_CONF_HIGH, 1, "021234568", MK_TAG_LANDLINE);
    ck1(t, "FAX 070-1234-5678", &k_cfg, "fax", MK_CONF_HIGH, 1, "07012345678", MK_TAG_VOIP);
    ck1(t, "F. 02-123-4568", &k_cfg, "fax", MK_CONF_HIGH, 1, "021234568", MK_TAG_LANDLINE);
    ck1(t, "팩스 010-1234-5678", &k_cfg, "mobile", MK_CONF_HIGH, 1, "01012345678", 0);   /* a mobile number is not a fax */
    mk_pii_scan_string("팩스 02-123-4568 전화 02-123-4567", &k_cfg, PII_TYPES, 0, MK_LOC_PAGE, "", &l);
    ckf(t, l.n == 2 && strcmp(l.a[0].x.subtype, "fax") == 0 && strcmp(l.a[1].x.subtype, "landline") == 0, "fax then phone on one row: %d items", l.n);
    mk_pii_list_free(&l);
    mk_pii_scan_string("전화 02-123-4567 팩스 02-123-4568", &k_cfg, PII_TYPES, 0, MK_LOC_PAGE, "", &l);
    ckf(t, l.n == 2 && strcmp(l.a[0].x.subtype, "landline") == 0 && strcmp(l.a[1].x.subtype, "fax") == 0, "phone then fax on one row: %d items", l.n);
    mk_pii_list_free(&l);
}

/* WP-2.3b (C35): a number with the shape of a landline that is written directly after the name of a reference is a reference: Low, unchecked, tagged. A phone label of its own, a mobile number and a number with
 * no such label are left as they were. */
static void t_phone_ref(mk_test *t)
{
    mk_pii_list l;
    memset(&l, 0, sizeof l);
    ck1(t, "참고 번호 02-2026-1219", &k_cfg, "landline", MK_CONF_LOW, 0, "0220261219", MK_TAG_REFERENCE);       /* the lead's held-out line: a year between the area code and the serial number */
    ck1(t, "참고번호: 02-2026-1219", &k_cfg, "landline", MK_CONF_LOW, 0, "0220261219", MK_TAG_REFERENCE);
    ck1(t, "문서번호 031-2026-0417", &k_cfg, "landline", MK_CONF_LOW, 0, "03120260417", MK_TAG_REFERENCE);
    ck1(t, "관리번호 : 02-345-6789", &k_cfg, "landline", MK_CONF_LOW, 0, "023456789", MK_TAG_REFERENCE);          /* the middle group need not be a year */
    ck1(t, "접수 번호 051-123-4567", &k_cfg, "landline", MK_CONF_LOW, 0, "0511234567", MK_TAG_REFERENCE);
    ck1(t, "문서번호: 제02-2026-1219호", &k_cfg, "landline", MK_CONF_LOW, 0, "0220261219", MK_TAG_REFERENCE);   /* 제 is written before an official number */
    ck1(t, "문서번호\n02-2026-1219", &k_cfg, "landline", MK_CONF_LOW, 0, "0220261219", MK_TAG_REFERENCE);      /* the label ends the line above */
    ck1(t, "문서번호\t02-2026-1219", &k_cfg, "landline", MK_CONF_LOW, 0, "0220261219", MK_TAG_REFERENCE);      /* or the cell on the left */
    ck1(t, "일련번호 02.2026.1219", &k_cfg, "landline", MK_CONF_LOW, 0, "0220261219", MK_TAG_REFERENCE);
    ck1(t, "Ref. No. 02-2026-1219", &k_cfg, "landline", MK_CONF_LOW, 0, "0220261219", MK_TAG_REFERENCE);
    ck1(t, "REF 02-2026-1219", &k_cfg, "landline", MK_CONF_LOW, 0, "0220261219", MK_TAG_REFERENCE);
    ck1(t, "No. 02-2026-1219", &k_cfg, "landline", MK_CONF_LOW, 0, "0220261219", MK_TAG_REFERENCE);
    ck1(t, "Case No: 031-2026-0417", &k_cfg, "landline", MK_CONF_LOW, 0, "03120260417", MK_TAG_REFERENCE);
    ck1(t, "070 번호 문서번호 070-1234-5678", &k_cfg, "voip", MK_CONF_LOW, 0, "07012345678", MK_TAG_REFERENCE);
    /* what stays a phone number */
    ck1(t, "Tel No. 02-2026-1219", &k_cfg, "landline", MK_CONF_HIGH, 1, "0220261219", 0);                      /* "No." after a phone label is the number's own label */
    ck1(t, "Phone No. 02-123-4567", &k_cfg, "landline", MK_CONF_HIGH, 1, "021234567", 0);
    ck1(t, "연락처 02-2026-1219", &k_cfg, "landline", MK_CONF_HIGH, 1, "0220261219", 0);
    ck1(t, "02-2026-1219", &k_cfg, "landline", MK_CONF_HIGH, 1, "0220261219", 0);                             /* no label: the shape alone does not decide (02-2072-2114 is a real hospital number) */
    ck1(t, "문서번호 A-12 연락처 02-123-4567", &k_cfg, "landline", MK_CONF_HIGH, 1, "021234567", 0);              /* a phone label directly before the number */
    ck1(t, "관리번호 010-1234-5678", &k_cfg, "mobile", MK_CONF_HIGH, 1, "01012345678", 0);                     /* a mobile number is no reference */
    ck1(t, "부품번호 031-234-5678", &k_cfg, "landline", MK_CONF_HIGH, 1, "0312345678", 0);                     /* design P-N17, an accepted false positive, is unchanged */
    mk_pii_scan_string("계약번호 02-3456-7890 담당 홍 02-123-4567", &k_cfg, PII_TYPES, 0, MK_LOC_PAGE, "", &l);
    ckf(t, l.n == 2 && l.a[0].h.conf == MK_CONF_LOW && l.a[1].h.conf == MK_CONF_HIGH && l.a[1].h.checked, "the label belongs to the number directly after it, not to the next one: %d items", l.n);
    mk_pii_list_free(&l);
    mk_pii_scan_string("문서번호 02-2026-1219 연락처 02-123-4567", &k_cfg, PII_TYPES, 0, MK_LOC_PAGE, "", &l);
    ckf(t, l.n == 2 && l.a[0].h.conf == MK_CONF_LOW && !l.a[0].h.checked && l.a[1].h.conf == MK_CONF_HIGH && l.a[1].h.checked, "a reference, then a phone number on one row: %d items", l.n);
    mk_pii_list_free(&l);
    mk_pii_scan_string("연락처 02-123-4567 문서번호 02-2026-1219", &k_cfg, PII_TYPES, 0, MK_LOC_PAGE, "", &l);
    ckf(t, l.n == 2 && l.a[0].h.conf == MK_CONF_HIGH && l.a[0].h.checked && l.a[1].h.conf == MK_CONF_LOW && !l.a[1].h.checked, "a phone number, then a reference on one row: %d items", l.n);
    mk_pii_list_free(&l);
}

static void t_phone_near(mk_test *t)                              /* the near misses of Appendix C that need no table row, and chains */
{
    none(t, "010-1234-56789", &k_cfg);
    none(t, "0101-234-5678", &k_cfg);
    none(t, "010-123-45678", &k_cfg);
    none(t, "010-1234-567", &k_cfg);
    none(t, "0010-1234-5678", &k_cfg);
    none(t, "9010-1234-5678", &k_cfg);
    none(t, "012-345-6789", &k_cfg);                                   /* 012 is not a mobile prefix */
    none(t, "010-1234", &k_cfg);
    none(t, "01012345", &k_cfg);
    none(t, "010123456789", &k_cfg);                                   /* twelve digits */
    none(t, "0212345678901", &k_cfg);
    none(t, "02-123", &k_cfg);
    ck1(t, "99-010-1234-5678", &k_cfg, "mobile", MK_CONF_LOW, 0, "01012345678", MK_TAG_LONG_CHAIN);
    ck1(t, "051-1234-5678-01", &k_cfg, "landline", MK_CONF_LOW, 0, "05112345678", MK_TAG_LONG_CHAIN);
    ck1(t, "010.1234.5678.9", &k_cfg, "mobile", MK_CONF_LOW, 0, "01012345678", MK_TAG_LONG_CHAIN);
    ck1(t, "1.010-1234-5678", &k_cfg, "mobile", MK_CONF_LOW, 0, "01012345678", MK_TAG_LONG_CHAIN);
}

/* ---------------------------------------------------------------- the same strings through the page matchers' list API */

static void t_list(mk_test *t)
{
    mk_pii_list l;
    memset(&l, 0, sizeof l);
    mk_pii_scan_string("성명 홍길동\n주민등록번호 900101-1234568 연락처 010-1234-5678", &k_cfg, PII_TYPES, 2, MK_LOC_ANNOT, "annotation:Text:contents", &l);
    MK_CHECK_INT(t, l.n, 2);
    if (l.n == 2) {
        MK_CHECK_STR(t, l.a[0].h.text, "900101-1234568");
        MK_CHECK_STR(t, l.a[0].h.normalized, "9001011234568");
        MK_CHECK_STR(t, l.a[0].h.context, "성명 홍길동 주민등록번호 [900101-1234568] 연락처 010-1234-5678");
        MK_CHECK_STR(t, l.a[1].h.text, "010-1234-5678");
        MK_CHECK_STR(t, l.a[1].h.context, "홍길동 주민등록번호 900101-1234568 연락처 [010-1234-5678]");
        MK_CHECK_INT(t, l.a[0].h.page, 2); MK_CHECK_INT(t, l.a[0].h.location, MK_LOC_ANNOT);
        MK_CHECK_INT(t, l.a[0].h.n_quads, 0);
        MK_CHECK_STR(t, l.a[0].x.where, "annotation:Text:contents");
        MK_CHECK_STR(t, l.a[0].x.label, "주민등록번호");
        MK_CHECK_STR(t, l.a[1].x.label, "연락처");
        MK_CHECK_STR(t, l.a[0].h.rule, "rrn.sep.checksum.label");
    }
    mk_pii_list_free(&l);
    mk_pii_scan_string("900101-\n1234568", &k_cfg, PII_TYPES, 0, MK_LOC_PAGE, "", &l);        /* a number broken at the line end keeps its break in the text */
    ckf(t, l.n == 1 && strcmp(l.a[0].h.text, "900101-\n1234568") == 0 && (l.a[0].h.flags & MK_HIT_CROSSLINE), "crossline text");
    mk_pii_list_free(&l);
}

/* ---------------------------------------------------------------- overlaps (5.3.6) and the allow list */

static mk_pii_item *add_box(mk_pii_list *l, mk_pii_type ty, int sub, mk_conf cf, int page, float x0, float x1)
{
    mk_pii_item *it;
    mk_quad *q;
    if (l->n == l->cap) { l->cap = l->cap ? l->cap * 2 : 8; l->a = (mk_pii_item *)realloc(l->a, (size_t)l->cap * sizeof *l->a); }
    it = &l->a[l->n++];
    memset(it, 0, sizeof *it);
    q = (mk_quad *)calloc(1, sizeof *q);
    q->ulx = q->llx = x0; q->urx = q->lrx = x1; q->uly = q->ury = 0; q->lly = q->lry = 10;
    it->h.quads = q; it->h.n_quads = 1; it->h.type = ty; it->h.subtype = sub; it->h.conf = cf; it->h.page = page;
    it->x.type = mk_pii_type_name(ty); it->x.subtype = mk_pii_subtype_name(ty, sub);
    return it;
}

static void t_overlap(mk_test *t)
{
    mk_pii_list l;
    memset(&l, 0, sizeof l);
    add_box(&l, MK_PII_PHONE, MK_PHONE_MOBILE, MK_CONF_MEDIUM, 0, 0, 100);       /* same box: the higher confidence wins */
    add_box(&l, MK_PII_RRN, MK_RRN_SUB_RRN, MK_CONF_HIGH, 0, 0, 100);
    MK_CHECK_INT(t, mk_pii_resolve(&l, 0), 1);
    MK_CHECK_INT(t, l.n, 1);
    MK_CHECK_INT(t, l.a[0].h.type, MK_PII_RRN);
    MK_CHECK_INT(t, l.a[0].x.n_alt, 1);
    MK_CHECK_STR(t, l.a[0].x.alt[0], "phone/mobile");
    mk_pii_list_free(&l);
    add_box(&l, MK_PII_PHONE, MK_PHONE_MOBILE, MK_CONF_HIGH, 0, 0, 100);         /* a tie in confidence: RRN before phone, whichever comes first */
    add_box(&l, MK_PII_RRN, MK_RRN_SUB_RRN, MK_CONF_HIGH, 0, 0, 100);
    MK_CHECK_INT(t, mk_pii_resolve(&l, 0), 1);
    MK_CHECK_INT(t, l.a[0].h.type, MK_PII_RRN);
    mk_pii_list_free(&l);
    add_box(&l, MK_PII_RRN, MK_RRN_SUB_RRN, MK_CONF_HIGH, 0, 0, 100);            /* and the same with the RRN first */
    add_box(&l, MK_PII_PHONE, MK_PHONE_MOBILE, MK_CONF_HIGH, 0, 0, 100);
    MK_CHECK_INT(t, mk_pii_resolve(&l, 0), 1);
    MK_CHECK_INT(t, l.a[0].h.type, MK_PII_RRN);
    mk_pii_list_free(&l);
    add_box(&l, MK_PII_PHONE, MK_PHONE_MOBILE, MK_CONF_HIGH, 0, 0, 100);         /* equal priority and confidence: the first stays */
    add_box(&l, MK_PII_PHONE, MK_PHONE_LANDLINE, MK_CONF_HIGH, 0, 0, 100);
    MK_CHECK_INT(t, mk_pii_resolve(&l, 0), 1);
    MK_CHECK_INT(t, l.a[0].h.subtype, MK_PHONE_MOBILE);
    mk_pii_list_free(&l);
    add_box(&l, MK_PII_RRN, MK_RRN_SUB_RRN, MK_CONF_HIGH, 0, 0, 100);            /* a user-supplied term beats a rule hit, even at Low */
    add_box(&l, MK_PII_CUSTOM, 0, MK_CONF_LOW, 0, 0, 100);
    MK_CHECK_INT(t, mk_pii_resolve(&l, 0), 1);
    MK_CHECK_INT(t, l.a[0].h.type, MK_PII_CUSTOM);
    mk_pii_list_free(&l);
    add_box(&l, MK_PII_RRN, MK_RRN_SUB_RRN, MK_CONF_HIGH, 0, 0, 100);            /* 25 % of the smaller one overlaps: both stay */
    add_box(&l, MK_PII_PHONE, MK_PHONE_MOBILE, MK_CONF_HIGH, 0, 75, 175);
    MK_CHECK_INT(t, mk_pii_resolve(&l, 0), 0);
    MK_CHECK_INT(t, l.n, 2);
    mk_pii_list_free(&l);
    add_box(&l, MK_PII_RRN, MK_RRN_SUB_RRN, MK_CONF_HIGH, 0, 0, 100);            /* 35 %: one is dropped */
    add_box(&l, MK_PII_PHONE, MK_PHONE_MOBILE, MK_CONF_HIGH, 0, 65, 165);
    MK_CHECK_INT(t, mk_pii_resolve(&l, 0), 1);
    mk_pii_list_free(&l);
    add_box(&l, MK_PII_RRN, MK_RRN_SUB_RRN, MK_CONF_HIGH, 0, 0, 100);            /* the smaller box decides: a small hit inside a big one */
    add_box(&l, MK_PII_PHONE, MK_PHONE_MOBILE, MK_CONF_LOW, 0, 10, 40);
    MK_CHECK_INT(t, mk_pii_resolve(&l, 0), 1);
    MK_CHECK_INT(t, l.a[0].h.type, MK_PII_RRN);
    mk_pii_list_free(&l);
    add_box(&l, MK_PII_RRN, MK_RRN_SUB_RRN, MK_CONF_HIGH, 0, 0, 100);            /* another page: no overlap */
    add_box(&l, MK_PII_RRN, MK_RRN_SUB_RRN, MK_CONF_HIGH, 1, 0, 100);
    MK_CHECK_INT(t, mk_pii_resolve(&l, 0), 0);
    mk_pii_list_free(&l);
    add_box(&l, MK_PII_RRN, MK_RRN_SUB_RRN, MK_CONF_HIGH, 0, 0, 100);            /* "from" leaves the earlier items alone */
    add_box(&l, MK_PII_PHONE, MK_PHONE_MOBILE, MK_CONF_HIGH, 0, 0, 100);
    MK_CHECK_INT(t, mk_pii_resolve(&l, 1), 0);
    mk_pii_list_free(&l);
}

static void t_allow(mk_test *t)
{
    char a[32], b[32];
    MK_CHECK_INT(t, mk_pii_allow_key("010-1234-5678", a, sizeof a), 0);
    MK_CHECK_STR(t, a, "01012345678");
    MK_CHECK_INT(t, mk_pii_allow_key("+82 10 1234 5678", b, sizeof b), 0);
    MK_CHECK_STR(t, b, a);                                            /* one number written two ways is one key */
    MK_CHECK_INT(t, mk_pii_allow_key("010.1234.5678", b, sizeof b), 0);
    MK_CHECK_STR(t, b, a);
    MK_CHECK_INT(t, mk_pii_allow_key("02-369-3000", a, sizeof a), 0);
    MK_CHECK_STR(t, a, "023693000");
    MK_CHECK_INT(t, mk_pii_allow_key("1588-1234", a, sizeof a), 0);   /* representative numbers can be listed */
    MK_CHECK_STR(t, a, "15881234");
    MK_CHECK_INT(t, mk_pii_allow_key("900101-1234568", a, sizeof a), 0);
    MK_CHECK_STR(t, a, "9001011234568");
    MK_CHECK_INT(t, mk_pii_allow_key("12-34 56", a, sizeof a), 0);    /* not a number the matchers know: its digits */
    MK_CHECK_STR(t, a, "123456");
    MK_CHECK_INT(t, mk_pii_allow_key("no digits", a, sizeof a), -1);
    MK_CHECK_INT(t, mk_pii_allow_key("", a, sizeof a), -1);
}

/* ---------------------------------------------------------------- a PDF in memory: the page layer, the presets against real glyph widths, the non-page locations */

typedef struct { char *p; size_t n, cap; size_t off[64]; int nobj; } pdfb;

static void pb_add(pdfb *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void pb_add(pdfb *b, const char *fmt, ...)
{
    va_list ap;
    int k;
    va_start(ap, fmt);
    k = vsnprintf(b->p + b->n, b->cap - b->n, fmt, ap);
    va_end(ap);
    b->n += (size_t)k;
}

static void pb_obj(pdfb *b, const char *body) { b->off[++b->nobj] = b->n; pb_add(b, "%d 0 obj\n%s\nendobj\n", b->nobj, body); }

static void pb_stream(pdfb *b, const char *dict_extra, const char *content)
{
    b->off[++b->nobj] = b->n;
    pb_add(b, "%d 0 obj\n<< %s/Length %d >>\nstream\n%s\nendstream\nendobj\n", b->nobj, dict_extra, (int)strlen(content), content);
}

/* Objects: 1 catalogue, 2 pages, 3 page, 4 contents, 5 Helvetica, 6 outline root, 7 outline item, 8 form field, 9 text annotation,
 * 10 attachment, 11 Info, 12 link, 13 XMP. Page text (Helvetica 12 pt, x = 20): a landline row at y 30 from the top, then the RRN row, then a mobile row,
 * so that the order of the items (by position, not by matcher) is visible. */
static size_t build(char *buf, size_t cap, const char *content, int extras)
{
    pdfb b;
    size_t xref;
    int i;
    memset(&b, 0, sizeof b);
    b.p = buf; b.cap = cap;
    pb_add(&b, "%%PDF-1.5\n");
    pb_obj(&b, extras ? "<< /Type /Catalog /Pages 2 0 R /Outlines 6 0 R /Metadata 13 0 R /AcroForm << /Fields [8 0 R] >> "
                        "/Names << /EmbeddedFiles << /Names [(a.txt) 10 0 R] >> >> >>" : "<< /Type /Catalog /Pages 2 0 R >>");
    pb_obj(&b, "<< /Type /Pages /Count 1 /Kids [3 0 R] >>");
    pb_obj(&b, extras ? "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 200] /Contents 4 0 R /Resources << /Font << /F1 5 0 R >> >> /Annots [9 0 R 12 0 R] >>"
                      : "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 200] /Contents 4 0 R /Resources << /Font << /F1 5 0 R >> >> >>");
    pb_stream(&b, "", content);
    pb_obj(&b, "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>");
    pb_obj(&b, "<< /Type /Outlines /First 7 0 R /Last 7 0 R /Count 1 >>");
    pb_obj(&b, "<< /Title (Memo 010-1234-5678) /Parent 6 0 R /Dest [3 0 R /Fit] >>");
    pb_obj(&b, "<< /FT /Tx /T (rrn) /V (900101-1234568) >>");
    pb_obj(&b, "<< /Type /Annot /Subtype /Text /Rect [10 10 30 30] /Contents (note 031-123-4567) /T (author) >>");
    pb_obj(&b, "<< /Type /Filespec /F (f.txt) /UF (900101-1234568.txt) /Desc (desc 010-9999-8888) >>");
    pb_obj(&b, "<< /Author (Test Author) /Subject (RRN 850505-2345674) >>");
    pb_obj(&b, "<< /Type /Annot /Subtype /Link /Rect [40 10 80 30] /A << /S /URI /URI (https://example.invalid/?p=010-2222-3333) >> >>");
    pb_stream(&b, "/Type /Metadata /Subtype /XML ", "<x:xmpmeta><rdf:RDF><rdf:Description><dc:description>RRN 900101-1234568</dc:description></rdf:Description></rdf:RDF></x:xmpmeta>");
    xref = b.n;
    pb_add(&b, "xref\n0 %d\n0000000000 65535 f \n", b.nobj + 1);
    for (i = 1; i <= b.nobj; i++) pb_add(&b, "%010lu 00000 n \n", (unsigned long)b.off[i]);
    pb_add(&b, "trailer\n<< /Size %d /Root 1 0 R /Info 11 0 R >>\nstartxref\n%lu\n%%%%EOF\n", b.nobj + 1, (unsigned long)xref);
    return b.n;
}

static float qw(const mk_quad *q) { return q->urx - q->ulx; }

static void t_pdf(mk_test *t)
{
    static char buf[16384];
    size_t n = build(buf, sizeof buf, "BT /F1 12 Tf 20 170 Td (Tel 02-123-4567) Tj 0 -20 Td (RRN 900101-1234568) Tj 0 -20 Td (Tel 010-1111-2222) Tj ET", 1);
    mk_session *s = NULL;
    mk_pii_opts o;
    mk_pii_run run;
    mk_hit *h = NULL;
    mk_pii_info *x = NULL;
    int cnt = 0, i, rrn = 0, phone = 0, page_items = 0;
    const char *where[] = { "form:rrn", "xmp", "info:Subject", "attachment:file", "outline:title", "annotation:Text:contents", "link:uri", "attachment:description" };
    int seen[8] = { 0 };
    mk_json_out j;
    const char *js;
    mk_jv *doc;
    char jerr[120];
    MK_CHECK_INT(t, mk_open_memory(buf, n, NULL, NULL, &s), MK_OK);
    if (!s) return;
    mk_pii_opts_init(&o);
    memset(&run, 0, sizeof run);
    run.today_y = 2026; run.today_m = 12; run.today_d = 18;
    MK_CHECK_INT(t, mk_pii_scan_ex(s, &o, &run, &h, &x, &cnt, NULL, NULL), MK_OK);
    MK_CHECK_INT(t, run.pages_scanned, 1);
    ckf(t, cnt == 11, "11 items expected (3 on the page, 8 elsewhere), got %d", cnt);
    for (i = 0; i < cnt; i++) {
        int k;
        if (h[i].type == MK_PII_RRN) rrn++; else if (h[i].type == MK_PII_PHONE) phone++;
        if (h[i].location == MK_LOC_PAGE) page_items++;
        for (k = 0; k < 8; k++) if (strcmp(x[i].where, where[k]) == 0) seen[k]++;
        MK_CHECK_INT(t, h[i].id, i + 1);
    }
    MK_CHECK_INT(t, rrn, 5); MK_CHECK_INT(t, phone, 6); MK_CHECK_INT(t, page_items, 3);
    for (i = 0; i < 8; i++) ckf(t, seen[i] == 1, "non-page location %s found %d time(s)", where[i], seen[i]);
    if (cnt == 11) {
        const mk_hit *a = &h[1];
        /* the page items come first, in reading order: the landline, then the RRN with the label RRN in its row, then the mobile number */
        MK_CHECK_STR(t, x[0].subtype, "landline"); MK_CHECK_STR(t, h[0].normalized, "021234567"); MK_CHECK_STR(t, x[0].label, "tel");
        MK_CHECK_STR(t, x[1].subtype, "rrn"); MK_CHECK_STR(t, h[1].text, "900101-1234568");
        MK_CHECK_INT(t, h[1].conf, MK_CONF_HIGH); MK_CHECK_STR(t, x[1].label, "rrn");
        MK_CHECK_INT(t, h[1].n_quads, 1); MK_CHECK_INT(t, h[1].n_mask, 1);
        /* Helvetica digits are 556/1000 em = 6.672 pt at 12 pt, the hyphen 333/1000 = 3.996 pt: the mask is exactly six digits */
        ckf(t, qw(&a->mask[0]) > 40.0f && qw(&a->mask[0]) < 40.06f, "back6 mask width %.3f, want 40.032", qw(&a->mask[0]));
        ckf(t, qw(&a->quads[0]) > 90.7f && qw(&a->quads[0]) < 90.8f, "number width %.3f, want 90.732", qw(&a->quads[0]));
        ckf(t, a->mask[0].urx > a->quads[0].urx - 0.01f && a->mask[0].ulx > a->quads[0].ulx + 50.0f, "the mask is the right-hand end of the number");
        MK_CHECK_STR(t, h[2].normalized, "01011112222");
        MK_CHECK(t, h[0].quads[0].uly < h[1].quads[0].uly && h[1].quads[0].uly < h[2].quads[0].uly);
        for (i = 3; i < cnt; i++) MK_CHECK_INT(t, h[i].n_quads, 0);                                    /* non-page hits have no quads */
        for (i = 0; i < cnt; i++) if (strcmp(x[i].where, "annotation:Text:contents") == 0) { MK_CHECK_INT(t, h[i].page, 0); MK_CHECK_INT(t, h[i].location, MK_LOC_ANNOT); }
        for (i = 0; i < cnt; i++) if (strcmp(x[i].where, "info:Subject") == 0) { MK_CHECK_INT(t, h[i].page, -1); MK_CHECK_INT(t, h[i].location, MK_LOC_METADATA); MK_CHECK_STR(t, h[i].text, "850505-2345674"); }
        for (i = 0; i < cnt; i++) if (strcmp(x[i].where, "form:rrn") == 0) { MK_CHECK_INT(t, h[i].location, MK_LOC_FORM); MK_CHECK_STR(t, h[i].text, "900101-1234568"); }
        for (i = 0; i < cnt; i++) if (strcmp(x[i].where, "outline:title") == 0) MK_CHECK_INT(t, h[i].location, MK_LOC_OUTLINE);
        for (i = 0; i < cnt; i++) if (strcmp(x[i].where, "attachment:file") == 0) MK_CHECK_INT(t, h[i].location, MK_LOC_ATTACHMENT_NAME);
        for (i = 0; i < cnt; i++) if (strcmp(x[i].where, "link:uri") == 0) { MK_CHECK_STR(t, h[i].normalized, "01022223333"); MK_CHECK_INT(t, h[i].page, 0); }
        /* the items JSON parses and carries the fields of design 4.7 */
        mk_json_init(&j);
        mk_pii_items_json(&j, h, x, cnt);
        js = mk_json_cstr(&j);
        doc = mk_json_parse(js, strlen(js), jerr, sizeof jerr);
        ckf(t, doc && mk_jv_type(doc) == MK_JV_ARR && (int)mk_jv_size(doc) == cnt, "items JSON: %d items", doc ? (int)mk_jv_size(doc) : -1);
        if (doc && mk_jv_size(doc) > 0) {
            const mk_jv *it = mk_jv_at(doc, 0);
            MK_CHECK_STR(t, mk_jv_str(mk_jv_get(it, "type")), "phone");
            MK_CHECK_STR(t, mk_jv_str(mk_jv_get(it, "subtype")), "landline");
            MK_CHECK_STR(t, mk_jv_str(mk_jv_get(it, "confidence")), "high");
            MK_CHECK_STR(t, mk_jv_str(mk_jv_get(it, "location")), "page");
            MK_CHECK_STR(t, mk_jv_str(mk_jv_get(it, "label")), "tel");
            MK_CHECK_INT(t, (int)mk_jv_num(mk_jv_get(it, "page")), 1);
            MK_CHECK(t, mk_jv_bool(mk_jv_get(it, "checked")));
            MK_CHECK_INT(t, (int)mk_jv_size(mk_jv_get(it, "quads")), 1);
        }
        mk_jv_free(doc);
        mk_json_free(&j);
    }
    mk_pii_free(h, cnt); free(x); mk_pii_run_free(&run);
    /* presets and the allow list through the same document */
    {
        const char *allow[] = { "010-1111-2222", "+82 10 9999 8888" };
        int variant;
        for (variant = 0; variant < 3; variant++) {
            mk_pii_opts_init(&o);
            o.rrn_mask = variant == 0 ? MK_RRN_BACK7 : variant == 1 ? MK_RRN_FULL : MK_RRN_BACK6;
            o.scan_annotations = o.scan_forms = o.scan_outline = o.scan_metadata = 0;
            if (variant == 2) { o.allow_list = allow; o.n_allow = 2; }
            h = NULL; x = NULL; cnt = 0;
            MK_CHECK_INT(t, mk_pii_scan_ex(s, &o, &run, &h, &x, &cnt, NULL, NULL), MK_OK);
            MK_CHECK_INT(t, cnt, 3);
            if (cnt == 3) {
                float w = qw(&h[1].mask[0]);
                if (variant == 0) ckf(t, w > 46.67f && w < 46.74f, "back7 mask width %.3f, want 46.704", w);
                if (variant == 1) ckf(t, w > 90.7f && w < 90.77f && h[1].n_mask == 1, "full mask width %.3f, want 90.732", w);
                if (variant == 2) {
                    MK_CHECK_INT(t, h[2].checked, 0);                                                  /* 010-1111-2222 is listed */
                    MK_CHECK(t, (h[2].flags & MK_HIT_ALLOWLISTED) != 0 && (x[2].tags & MK_TAG_ALLOWLIST) != 0);
                    MK_CHECK_INT(t, h[0].checked, 1);                                                  /* the landline and the RRN are not */
                    MK_CHECK_INT(t, h[1].checked, 1);
                }
            }
            mk_pii_free(h, cnt); free(x);
        }
    }
    mk_pii_opts_init(&o);
    o.types = 1u << MK_PII_PHONE;                                  /* only phones: the RRN on the page and elsewhere is not looked for */
    h = NULL; cnt = 0;
    MK_CHECK_INT(t, mk_pii_scan(s, &o, &h, &cnt, NULL, NULL), MK_OK);   /* the 4.5 entry point */
    ckf(t, cnt == 6, "phones only, through mk_pii_scan: %d", cnt);
    for (i = 0; i < cnt; i++) MK_CHECK_INT(t, h[i].type, MK_PII_PHONE);
    mk_pii_free(h, cnt);
    {
        mk_json_out w;
        mk_pii_opts_init(&o);
        o.types |= 1u << MK_PII_EMAIL;                                             /* a type that is not built is a warning, never a silent zero (names are built since WP-1.5) */
        mk_json_init(&w);
        mk_json_begin_array(&w);
        h = NULL; cnt = 0;
        MK_CHECK_INT(t, mk_pii_scan(s, &o, &h, &cnt, &w, NULL), MK_OK);
        mk_json_end_array(&w);
        MK_CHECK(t, strstr(mk_json_cstr(&w), "TYPE_NOT_BUILT") && !strstr(mk_json_cstr(&w), "\"name\"") && strstr(mk_json_cstr(&w), "\"email\""));
        mk_pii_free(h, cnt);
        mk_json_free(&w);
    }
    mk_close(s);
}

/* 1.0.1: a number that breaks at the end of a line lies on two lines, at the right of one and the left of the next. One box around both covers the whole of both lines, so any other hit
 * there counted as an overlap and the broken number was dropped. The parts of a hit are compared line by line. */
static void t_pdf_rows(mk_test *t)
{
    static char buf[16384];
    size_t n = build(buf, sizeof buf, "BT /F1 12 Tf 20 170 Td (Tel 010-1111-2222 RRN 900101-) Tj 0 -16 Td (1234568 Tel 010-3333-4444 end) Tj ET", 0);
    mk_session *s = NULL;
    mk_pii_opts o;
    mk_hit *h = NULL;
    mk_pii_info *x = NULL;
    int cnt = 0, i, rrn = 0, tel = 0, alt = 0;
    MK_CHECK_INT(t, mk_open_memory(buf, n, NULL, NULL, &s), MK_OK);
    if (!s) return;
    mk_pii_opts_init(&o);
    o.scan_annotations = o.scan_forms = o.scan_outline = o.scan_metadata = 0;
    MK_CHECK_INT(t, mk_pii_scan_ex(s, &o, NULL, &h, &x, &cnt, NULL, NULL), MK_OK);
    for (i = 0; i < cnt; i++) {
        if (h[i].type == MK_PII_RRN) { rrn++; MK_CHECK_STR(t, h[i].normalized, "9001011234568"); MK_CHECK_INT(t, h[i].n_quads, 2); }
        if (h[i].type == MK_PII_PHONE) tel++;
        alt += x[i].n_alt;
    }
    MK_CHECK_INT(t, rrn, 1);
    MK_CHECK_INT(t, tel, 2);
    MK_CHECK_INT(t, alt, 0);
    mk_pii_free(h, cnt); free(x);
    mk_close(s);
}

/* 1.1: a number that a narrow cell breaks in two lines. The other cells of the row stand between the pieces in the stream; both are one number, with one value, and the preset says where the mark goes. */
static void t_pdf_broken(mk_test *t)
{
    static const struct { int preset, n_mask; float x; } k[] = { { MK_RRN_BACK6, 1, 66.67f }, { MK_RRN_BACK7, 1, 60.0f }, { MK_RRN_FULL, 2, 60.0f } };
    static char buf[16384];
    size_t n = build(buf, sizeof buf, "BT /F1 12 Tf 1 0 0 1 10 170 Tm (1) Tj 1 0 0 1 60 170 Tm (900101-) Tj 1 0 0 1 130 170 Tm (010-2345-) Tj 1 0 0 1 220 170 Tm (Seoul) Tj "
                                      "1 0 0 1 60 156 Tm (1234568) Tj 1 0 0 1 130 156 Tm (6789) Tj 1 0 0 1 220 156 Tm (Mapo) Tj "
                                      "1 0 0 1 10 130 Tm (2) Tj 1 0 0 1 60 130 Tm (900102-22) Tj 1 0 0 1 130 130 Tm (02-723-) Tj 1 0 0 1 220 123 Tm (Busan) Tj "
                                      "1 0 0 1 60 116 Tm (34567) Tj 1 0 0 1 130 116 Tm (4567) Tj "
                                      "1 0 0 1 10 90 Tm (3) Tj 1 0 0 1 60 90 Tm (900103-) Tj 1 0 0 1 130 90 Tm (010-2345-) Tj "
                                      "1 0 0 1 10 70 Tm (4) Tj 1 0 0 1 60 70 Tm (900104-1234567) Tj 1 0 0 1 180 70 Tm (6789) Tj ET", 0);      /* the third row has nothing below it that goes on */
    mk_session *s = NULL;
    mk_pii_opts o;
    int cnt, i, j;
    MK_CHECK_INT(t, mk_open_memory(buf, n, NULL, NULL, &s), MK_OK);
    if (!s) return;
    mk_pii_opts_init(&o);
    o.types = PII_TYPES;
    o.scan_annotations = o.scan_forms = o.scan_outline = o.scan_metadata = 0;
    for (j = 0; j < 3; j++) {
        static const char *const want[] = { "9001011234568", "01023456789", "9001022234567", "027234567", "9001041234567" };
        mk_hit *h = NULL;
        mk_pii_info *x = NULL;
        cnt = 0;
        o.rrn_mask = k[j].preset;
        MK_CHECK_INT(t, mk_pii_scan_ex(s, &o, NULL, &h, &x, &cnt, NULL, NULL), MK_OK);
        MK_CHECK_INT(t, cnt, 5);
        for (i = 0; i < cnt && i < 5; i++) {
            MK_CHECK_STR(t, h[i].normalized, want[i]);
            MK_CHECK_INT(t, h[i].checked, i != 2);                                  /* broken inside its second half, with no label: listed, not ticked */
        }
        if (cnt == 5) {
            MK_CHECK_STR(t, h[0].text, "900101-\n1234568");
            MK_CHECK_INT(t, h[0].n_quads, 2);
            MK_CHECK_INT(t, h[0].n_mask, k[j].n_mask);
            if (h[0].n_mask) { const mk_quad *q = &h[0].mask[h[0].n_mask - 1]; ckf(t, fabsf(q->ulx - k[j].x) < 0.6f && q->uly > 30.0f, "preset %d: the mark begins at %.1f %.1f", j, (double)q->ulx, (double)q->uly); }
            MK_CHECK_INT(t, h[1].n_mask, 2);
            ckf(t, strstr(h[0].context, "[900101- 1234568]") != NULL, "context '%s'", h[0].context);
            MK_CHECK_INT(t, h[0].flags & MK_HIT_CROSSLINE ? 1 : 0, 1);
        }
        mk_pii_free(h, cnt); free(x);
    }
    mk_close(s);
}

/* A page of 300 x 300 with Korean text: a font of one shape with a map to the characters. cm: the matrix of the whole text. */
typedef struct { int x, y; const char *s; } cell_t;

static size_t build_ko(char *buf, size_t cap, const char *cm, const cell_t *cell, int ncell)
{
    static char body[6000], map[4000], content[4000];
    uint32_t ch[64];
    int nch = 0, i, k;
    size_t w, xref;
    pdfb b;
    w = (size_t)sprintf(content, "q %s cm BT /F1 12 Tf ", cm);
    for (i = 0; i < ncell; i++) {
        const char *p = cell[i].s;
        uint32_t c;
        w += (size_t)sprintf(content + w, "1 0 0 1 %d %d Tm <", cell[i].x, cell[i].y);
        while ((c = mk_utf8_next(&p)) != 0) {
            for (k = 0; k < nch && ch[k] != c; k++) { }
            if (k == nch) ch[nch++] = c;
            w += (size_t)sprintf(content + w, "%02X", k + 1);
        }
        w += (size_t)sprintf(content + w, "> Tj ");
    }
    strcpy(content + w, "ET Q");
    w = (size_t)sprintf(map, "/CIDInit /ProcSet findresource begin 12 dict begin begincmap /CMapName /X def /CMapType 2 def 1 begincodespacerange <00> <FF> endcodespacerange %d beginbfchar ", nch);
    for (k = 0; k < nch; k++) w += (size_t)sprintf(map + w, "<%02X> <%04X> ", k + 1, (unsigned)ch[k]);
    strcpy(map + w, "endbfchar endcmap end end");
    memset(&b, 0, sizeof b);
    b.p = buf; b.cap = cap;
    pb_add(&b, "%%PDF-1.5\n");
    pb_obj(&b, "<< /Type /Catalog /Pages 2 0 R >>");
    pb_obj(&b, "<< /Type /Pages /Count 1 /Kids [3 0 R] >>");
    pb_obj(&b, "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 300] /Contents 4 0 R /Resources << /Font << /F1 5 0 R >> >> >>");
    pb_stream(&b, "", content);
    w = (size_t)sprintf(body, "<< /Type /Font /Subtype /Type3 /FontBBox [0 0 1000 1000] /FontMatrix [0.001 0 0 0.001 0 0] /CharProcs << /g 6 0 R >> /ToUnicode 7 0 R /FirstChar 1 /LastChar %d /Encoding << /Type /Encoding /Differences [1", nch);
    for (k = 0; k < nch; k++) w += (size_t)sprintf(body + w, " /g");
    w += (size_t)sprintf(body + w, "] >> /Widths [");
    for (k = 0; k < nch; k++) w += (size_t)sprintf(body + w, "1000 ");
    strcpy(body + w, "] >>");
    pb_obj(&b, body);
    pb_stream(&b, "", "1000 0 0 0 900 800 d1 50 0 700 700 re f");
    pb_stream(&b, "", map);
    xref = b.n;
    pb_add(&b, "xref\n0 %d\n0000000000 65535 f \n", b.nobj + 1);
    for (i = 1; i <= b.nobj; i++) pb_add(&b, "%010lu 00000 n \n", (unsigned long)b.off[i]);
    pb_add(&b, "trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%lu\n%%%%EOF\n", b.nobj + 1, (unsigned long)xref);
    return b.n;
}

/* 1.1: a list that is set sideways on an upright page: the column under a label runs across the page. The same list at 0, 90, 180 and 270 degrees has the same names. */
static void t_pdf_sideways(mk_test *t)
{
    static const char *const cm[] = { "1 0 0 1 0 0", "0 1 -1 0 300 0", "-1 0 0 -1 300 300", "0 -1 1 0 0 300" };
    static const cell_t cell[] = { { 40, 250, "성명" }, { 160, 250, "부서" }, { 40, 230, "김민수" }, { 160, 230, "영업" }, { 40, 210, "박쿠민" }, { 160, 210, "총무" }, { 40, 190, "윤슬" }, { 160, 190, "기획" } };
    static const char *const want[] = { "김민수", "박쿠민", "윤슬" };
    static char buf[16384];
    int r, i, k;
    for (r = 0; r < 4; r++) {
        int cnt = 0;
        mk_session *s = NULL;
        mk_pii_opts o;
        mk_hit *h = NULL;
        mk_pii_info *x = NULL;
        MK_CHECK_INT(t, mk_open_memory(buf, build_ko(buf, sizeof buf, cm[r], cell, (int)(sizeof cell / sizeof *cell)), NULL, NULL, &s), MK_OK);
        if (!s) return;
        mk_pii_opts_init(&o);
        MK_CHECK_INT(t, mk_pii_scan_ex(s, &o, NULL, &h, &x, &cnt, NULL, NULL), MK_OK);
        ckf(t, cnt == 3, "%d degrees: %d names", r * 90, cnt);
        for (k = 0; k < 3; k++) {                                                /* (the items stand in the order of the page) */
            for (i = 0; i < cnt && strcmp(h[i].text, want[k]) != 0; i++) { }
            ckf(t, i < cnt && h[i].type == MK_PII_NAME && h[i].checked && strcmp(h[i].rule, "name.b.label_above") == 0, "%d degrees: '%s' is not read by its label", r * 90, want[k]);
        }
        mk_pii_free(h, cnt); free(x);
        mk_close(s);
    }
}

/* 1.1: 하나 and 정하 are confirmed. In "정하 나라" the letters "하 나" stand inside other words: they do not take the place of 정하, which is ticked there, whichever name comes first. */
static void t_pdf_two_names(mk_test *t)
{
    static const cell_t cell[2][3] = { { { 40, 250, "성명: 하나" }, { 40, 220, "성명: 정하" }, { 40, 190, "정하 나라 서류" } }, { { 40, 250, "성명: 정하" }, { 40, 220, "성명: 하나" }, { 40, 190, "정하 나라 서류" } } };
    static char buf[16384];
    int r, i;
    for (r = 0; r < 2; r++) {
        int cnt = 0, whole = 0, part = 0;
        mk_session *s = NULL;
        mk_pii_opts o;
        mk_hit *h = NULL;
        MK_CHECK_INT(t, mk_open_memory(buf, build_ko(buf, sizeof buf, "1 0 0 1 0 0", cell[r], 3), NULL, NULL, &s), MK_OK);
        if (!s) return;
        mk_pii_opts_init(&o);
        MK_CHECK_INT(t, mk_pii_scan(s, &o, &h, &cnt, NULL, NULL), MK_OK);
        for (i = 0; i < cnt; i++) if (h[i].checked) { if (strcmp(h[i].text, "정하") == 0) whole++; else if (strcmp(h[i].text, "하나") != 0) part++; }
        ckf(t, whole == 2 && part == 0, "order %d: 정하 is ticked %d time(s), part of a word %d", r, whole, part);
        mk_pii_free(h, cnt);
        mk_close(s);
    }
}

/* 1.0.1: a page that holds something and hardly any text is said to be so, whatever part of it the picture covers: a scan with margins, the copy of an identity card on an empty page,
 * letters drawn as shapes. A page with some text that is half a picture or more says that too. */
static void t_pdf_pictures(mk_test *t)
{
#define PIC(w, h, x, y) "q " #w " 0 0 " #h " " #x " " #y " cm BI /W 1 /H 1 /CS /G /BPC 8 ID \x80 EI Q "
#define HEAD "BT /F1 10 Tf 20 185 Td (Application form, page 3 of 12) Tj ET "
    static const struct { const char *what, *content, *code; } c[] = {
        { "scan with margins", PIC(240, 150, 30, 25), "SCANNED_PAGE" },                                      /* 60 % of the page */
        { "scan with margins and a page number", PIC(240, 150, 30, 25) "BT /F1 10 Tf 140 10 Td (- 3 -) Tj ET", "SCANNED_PAGE" },
        { "identity card", PIC(86, 54, 100, 70), "SCANNED_PAGE" },                                           /* 8 % */
        { "scan under a heading", HEAD PIC(240, 150, 30, 25), "PICTURE_PAGE" },
        { "full page with text", HEAD PIC(300, 200, 0, 0), "PICTURE_PAGE" },                                 /* the window said so already, the command line did not */
        { "identity card in a typed letter", HEAD PIC(86, 54, 100, 70), "PICTURE_PAGE" },                    /* 1.1; nothing was said about it before */
        { "logo beside text", HEAD PIC(40, 20, 240, 170), NULL },
        { "small logo alone", PIC(20, 10, 20, 180), NULL },
        { "rules and boxes", "0 0 200 1 re f 0 20 200 1 re f 0 40 200 1 re f 10 60 m 200 60 l S 20 80 50 30 re S", NULL },
        { "empty", "", NULL },
    };
    static char buf[32768], shapes[12000];
    int i, k;
    size_t at = 0;
    for (k = 0; k < 14; k++) {                                                                               /* fourteen characters as outlines: a ring of eight curves each */
        int x = 20 + 15 * k, m;
        at += (size_t)snprintf(shapes + at, sizeof shapes - at, "%d 100 m ", x);
        for (m = 0; m < 2; m++) at += (size_t)snprintf(shapes + at, sizeof shapes - at, "%d 104 %d 108 %d 108 c %d 108 %d 104 %d 100 c %d 96 %d 92 %d 92 c %d 92 %d 96 %d 100 c ",
                                                        x, x + 2, x + 5, x + 8, x + 10, x + 10, x + 10, x + 8, x + 5, x + 2, x, x);
        at += (size_t)snprintf(shapes + at, sizeof shapes - at, "f ");
    }
    for (i = 0; i <= (int)(sizeof c / sizeof c[0]); i++) {
        int last = i == (int)(sizeof c / sizeof c[0]), n = 0, scan, pic;
        const char *what = last ? "letters as shapes" : c[i].what, *code = last ? "SCANNED_PAGE" : c[i].code, *w;
        size_t len = build(buf, sizeof buf, last ? shapes : c[i].content, 0);
        mk_session *s = NULL;
        mk_pii_opts o;
        mk_pii_run run;
        mk_hit *h = NULL;
        mk_json_out wj;
        MK_CHECK_INT(t, mk_open_memory(buf, len, NULL, NULL, &s), MK_OK);
        if (!s) continue;
        mk_pii_opts_init(&o);
        memset(&run, 0, sizeof run);
        mk_json_init(&wj);
        mk_json_begin_array(&wj);
        MK_CHECK_INT(t, mk_pii_scan_ex(s, &o, &run, &h, NULL, &n, &wj, NULL), MK_OK);
        mk_json_end_array(&wj);
        w = mk_json_cstr(&wj); scan = run.n_scanned; pic = run.n_picture;
        ckf(t, code ? strstr(w, code) != NULL && scan == !strcmp(code, "SCANNED_PAGE") && pic == !strcmp(code, "PICTURE_PAGE") : !strcmp(w, "[]") && !scan && !pic,
            "%s: want %s, got scanned %d picture %d %s", what, code ? code : "nothing", scan, pic, w);
        mk_json_free(&wj); mk_pii_free(h, n); mk_pii_run_free(&run);
        mk_close(s);
    }
#undef PIC
#undef HEAD
}

/* An empty page with these keys in its catalogue and these objects, from number 5 on. */
static size_t build_bare(char *buf, size_t cap, const char *root, const char *const *obj, int n, const char *xmp)
{
    char cat[300];
    pdfb b;
    size_t xref;
    int i;
    memset(&b, 0, sizeof b);
    b.p = buf; b.cap = cap;
    pb_add(&b, "%%PDF-1.5\n");
    snprintf(cat, sizeof cat, "<< /Type /Catalog /Pages 2 0 R %s >>", root);
    pb_obj(&b, cat);
    pb_obj(&b, "<< /Type /Pages /Count 1 /Kids [3 0 R] >>");
    pb_obj(&b, "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 200] /Resources << >> /Contents 4 0 R >>");
    pb_stream(&b, "", "");
    for (i = 0; i < n; i++) pb_obj(&b, obj[i]);
    if (xmp) pb_stream(&b, "/Type /Metadata /Subtype /XML ", xmp);
    xref = b.n;
    pb_add(&b, "xref\n0 %d\n0000000000 65535 f \n", b.nobj + 1);
    for (i = 1; i <= b.nobj; i++) pb_add(&b, "%010lu 00000 n \n", (unsigned long)b.off[i]);
    pb_add(&b, "trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%lu\n%%%%EOF\n", b.nobj + 1, (unsigned long)xref);
    return b.n;
}

/* The numbers that a scan of the file finds outside the page, each as "place=last four digits;", and the places that it says it did not read to their end. */
static void outside(mk_test *t, const char *buf, size_t n, char *out, size_t cap, char *cut, size_t ccap)
{
    mk_session *s = NULL;
    mk_pii_opts o;
    mk_pii_run run;
    mk_hit *h = NULL;
    mk_pii_info *x = NULL;
    mk_json_out wj;
    char err[120];
    mk_jv *w;
    int cnt = 0, i;
    out[0] = cut[0] = '\0';
    MK_CHECK_INT(t, mk_open_memory(buf, n, NULL, NULL, &s), MK_OK);
    if (!s) return;
    mk_pii_opts_init(&o);
    o.types = PII_TYPES;
    memset(&run, 0, sizeof run);
    mk_json_init(&wj);
    mk_json_begin_array(&wj);
    MK_CHECK_INT(t, mk_pii_scan_ex(s, &o, &run, &h, &x, &cnt, &wj, NULL), MK_OK);
    mk_json_end_array(&wj);
    for (i = 0; i < cnt; i++) if (h[i].page < 0) snprintf(out + strlen(out), cap - strlen(out), "%s=%s;", x[i].where, h[i].normalized + (strlen(h[i].normalized) > 4 ? strlen(h[i].normalized) - 4 : 0));
    w = mk_json_parse(mk_json_cstr(&wj), strlen(mk_json_cstr(&wj)), err, sizeof err);
    for (i = 0; w && i < (int)mk_jv_size(w); i++) if (!strcmp(mk_jv_str(mk_jv_get(mk_jv_at(w, (size_t)i), "code")), "NONPAGE_SCAN_INCOMPLETE")) snprintf(cut + strlen(cut), ccap - strlen(cut), "%s;", mk_jv_str(mk_jv_get(mk_jv_at(w, (size_t)i), "location")));
    MK_CHECK_INT(t, run.nonpage_cut, cut[0] ? 1 : 0);
    mk_jv_free(w); mk_json_free(&wj); mk_pii_free(h, cnt); free(x); mk_pii_run_free(&run);
    mk_close(s);
}

/* 1.1: a form field can hold a number in more places than the string /V. */
static void t_form(mk_test *t)
{
    static const char *const f[] = {
        "<< /T (a) /FT /Tx /V (Tel 010-2000-0001) /DV (Tel 010-2000-0002) >>",
        "<< /T (b) /FT /Ch /V [(One) (Tel 010-2000-0003)] /Opt [(Tel 010-2000-0004) [(1) (Tel 010-2000-0005)]] >>",
        "<< /T (c) /FT /Tx /V 9 0 R /TU (Tel 010-2000-0006) >>",
        "<< /T (d) /FT /Tx /V (Tel 010-2000-0007) /RV (<body><p>Tel <b>010-20</b>00-0007</p></body>) >>",       /* the same words: one item */
        "<< /Length 17 >>\nstream\nTel 010-2000-0008\nendstream",
        "<< /T (e) /FT /Tx /V (none) /RV (<body><p>Tel <b>010-20</b>00-0009</p></body>) >>" };
    static char buf[16384];
    char out[600], cut[100], w[48];
    outside(t, buf, build_bare(buf, sizeof buf, "/AcroForm << /Fields [5 0 R 6 0 R 7 0 R 8 0 R 10 0 R] >>", f, 6, NULL), out, sizeof out, cut, sizeof cut);
    MK_CHECK_STR(t, out, "form-default:a=0002;form-option:b=0004;form-option:b=0005;form-richtext:e=0009;form-tooltip:c=0006;form:a=0001;form:b=0003;form:c=0008;form:d=0007;");
    MK_CHECK_STR(t, cut, "");
    /* a long name is cut at a whole character: half of one did not come back from the JSON of a saved list */
    MK_CHECK_STR(t, mk_np_where(w, "form", "\uac00\uac01\uac02\uac03\uac04\uac05\uac06\uac07\uac08\uac09\uac0a\uac0b\uac0c\uac0d\uac0e"), "form:\uac00\uac01\uac02\uac03\uac04\uac05\uac06\uac07\uac08\uac09\uac0a\uac0b\uac0c\uac0d");
    MK_CHECK_STR(t, mk_np_where(w, "form-default", "\uac00\uac01\uac02\uac03\uac04\uac05\uac06\uac07\uac08\uac09\uac0a\uac0b"), "form-default:\uac00\uac01\uac02\uac03\uac04\uac05\uac06\uac07\uac08\uac09\uac0a");
    MK_CHECK_STR(t, mk_np_where(w, "form-name", ""), "form-name");
}

/* 1.1: what the scan reads outside the pages it reads to the end, and where it does not it says so. */
static void t_nonpage_limits(mk_test *t)
{
    static const struct { const char *what, *root, *step; int depth; const char *leaf, *want, *cut; } c[] = {
        { "a form of 20 levels", "/AcroForm << /Fields [5 0 R] >>", "<< /T (x) /Kids [%d 0 R] >>", 20, "<< /T (last) /FT /Tx /V (010-2000-0001) >>", "form:last=0001;", "" },
        { "a form of 40 levels", "/AcroForm << /Fields [5 0 R] >>", "<< /T (x) /Kids [%d 0 R] >>", 40, "<< /T (last) /FT /Tx /V (010-2000-0001) >>", "", "forms;" },
        { "a list of attachments of 12 levels", "/Names << /EmbeddedFiles 5 0 R >>", "<< /Kids [%d 0 R] >>", 12, "<< /Names [(a) << /Type /Filespec /F (010-2000-0001.txt) >>] >>", "attachment:file=0001;", "" },
        { "a list of attachments of 40 levels", "/Names << /EmbeddedFiles 5 0 R >>", "<< /Kids [%d 0 R] >>", 40, "<< /Names [(a) << /Type /Filespec /F (010-2000-0001.txt) >>] >>", "", "attachments;" },
        { "page labels of 12 levels", "/PageLabels 5 0 R", "<< /Kids [%d 0 R] >>", 12, "<< /Nums [0 << /P (010-2000-0001 ) >>] >>", "pagelabel:prefix=0001;", "" },
        { "page labels of 40 levels", "/PageLabels 5 0 R", "<< /Kids [%d 0 R] >>", 40, "<< /Nums [0 << /P (010-2000-0001 ) >>] >>", "", "pagelabels;" },
        { "bookmarks of 40 levels", "/Outlines << /First 5 0 R /Last 5 0 R /Count 1 >>", "<< /Title (x) /First %d 0 R >>", 40, "<< /Title (010-2000-0001) >>", "", "outline;" },
    };
    static const char *const ring[] = { "<< /T (a) /Kids [6 0 R 7 0 R] >>", "<< /T (b) /FT /Tx /V (010-2000-0001) /Kids [5 0 R 7 0 R] >>", "<< /T (c) /FT /Tx /V (010-2000-0002) /Kids [5 0 R 6 0 R] >>" };
    static char buf[16384], step[41][120];
    char out[400], cut[100], *big = (char *)malloc(10u << 20), *xmp = (char *)malloc(9u << 20);
    int i, k;
    for (i = 0; i < (int)(sizeof c / sizeof c[0]); i++) {
        const char *obj[41];
        char what[80];
        for (k = 0; k < c[i].depth; k++) {
            snprintf(step[k], sizeof step[k], c[i].step, 6 + k);
            obj[k] = step[k];
        }
        obj[k] = c[i].leaf;
        outside(t, buf, build_bare(buf, sizeof buf, c[i].root, obj, c[i].depth + 1, NULL), out, sizeof out, cut, sizeof cut);
        snprintf(what, sizeof what, "%s", c[i].what);
        ckf(t, !strcmp(out, c[i].want) && !strcmp(cut, c[i].cut), "%s: found '%s', not read '%s'", what, out, cut);
    }
    /* a tree that runs back into itself: each field once (it was read again at every level, 33,331 items for this one) */
    outside(t, buf, build_bare(buf, sizeof buf, "/AcroForm << /Fields [5 0 R] >>", ring, 3, NULL), out, sizeof out, cut, sizeof cut);
    MK_CHECK_STR(t, out, "form:b=0001;form:c=0002;");
    if (!big || !xmp) { MK_CHECK(t, big && xmp); free(big); free(xmp); return; }
    for (i = 0; i < 2; i++) {                                                         /* a packet of 2 MB (a long editing history), and one of 8.5 MB */
        size_t n = i ? 8912896 : 2097152;
        memset(xmp, ' ', n);
        memcpy(xmp, "<x:xmpmeta><a>", 14);
        strcpy(xmp + n, "Tel 010-2000-0001</a></x:xmpmeta>");
        outside(t, big, build_bare(big, 10u << 20, "/Metadata 5 0 R", NULL, 0, xmp), out, sizeof out, cut, sizeof cut);
        MK_CHECK_STR(t, out, i ? "" : "xmp=0001;"); MK_CHECK_STR(t, cut, i ? "xmp;" : "");
    }
    /* what programs call a document and its versions is no telephone number, also where ten of its digits look like one */
    outside(t, big, build_bare(big, 10u << 20, "/Metadata 5 0 R", NULL, 0, "<x:xmpmeta><a>xmp.did:0263337298745FC022418704E44C595B</a><a>xmp.iid:86C72ABC80833AF9FB12D0183071044C</a>"
            "<a>uuid:f81d4fae-7dec-11d0-a765-0102000000 1</a><a>010-2000-0001</a><a>ABCDEF 010-2000-0002</a></x:xmpmeta>"), out, sizeof out, cut, sizeof cut);
    MK_CHECK_STR(t, out, "xmp=0001;xmp=0002;");
    free(big); free(xmp);
}

/* The second pass (ActualText ignored) reads the number the first pass replaced, and must not report the plain line twice. */
static void t_pdf_alt(mk_test *t)
{
    static char buf[16384];
    size_t n = build(buf, sizeof buf, "/Span << /ActualText (REPLACED) >> BDC BT /F1 12 Tf 20 170 Td (Tel 02-123-4567) Tj ET EMC\n"
                                      "BT /F1 12 Tf 20 150 Td (Tel 010-1111-2222) Tj ET", 0);
    mk_session *s = NULL;
    mk_pii_opts o;
    mk_hit *h = NULL;
    mk_pii_info *x = NULL;
    int cnt = 0, i, second = 0, first = 0;
    MK_CHECK_INT(t, mk_open_memory(buf, n, NULL, NULL, &s), MK_OK);
    if (!s) return;
    mk_pii_opts_init(&o);
    o.scan_annotations = o.scan_forms = o.scan_outline = o.scan_metadata = 0;      /* the trailer of build() names an Info dictionary: page text only here */
    MK_CHECK_INT(t, mk_pii_scan_ex(s, &o, NULL, &h, &x, &cnt, NULL, NULL), MK_OK);
    ckf(t, cnt == 2, "the plain number once, the replaced one once: %d items", cnt);
    for (i = 0; i < cnt; i++) {
        if (strcmp(h[i].normalized, "021234567") == 0) second += x[i].pass2 == 1;
        if (strcmp(h[i].normalized, "01011112222") == 0) first += x[i].pass2 == 0;
    }
    MK_CHECK_INT(t, second, 1);
    MK_CHECK_INT(t, first, 1);
    for (i = 0; i < cnt; i++) MK_CHECK_INT(t, x[i].n_alt, 0);                      /* the same number found twice is not an alternate reading */
    mk_pii_free(h, cnt); free(x);
    o.types = 1u << MK_PII_PHONE;
    {
        mk_pii_run run;
        memset(&run, 0, sizeof run);
        run.no_alt = 1;                                                    /* without the second pass the replaced number is not seen */
        h = NULL; x = NULL; cnt = 0;
        MK_CHECK_INT(t, mk_pii_scan_ex(s, &o, &run, &h, &x, &cnt, NULL, NULL), MK_OK);
        MK_CHECK_INT(t, cnt, 1);
        mk_pii_free(h, cnt); free(x); mk_pii_run_free(&run);
    }
    mk_close(s);
}

static void t_old(mk_test *t)                                              /* born in the 1800s: G 9 or 0 and the age rule each lower one level, floor Low */
{
    char n[20];
    sc x;
    snprintf(n, sizeof n, "880808-9123456");
    n[13] = mk_rrn_check_digit("880808912345");
    sc_run(&x, n, &k_cfg);
    ckf(t, only(&x) && only(&x)->conf == MK_CONF_LOW && !only(&x)->checked, "a valid number with G 9: Low, unchecked (%d matches)", x.ml.n);
    sc_free(&x);
    snprintf(n, sizeof n, "900101-0123456");
    n[13] = mk_rrn_check_digit("900101012345");
    sc_run(&x, n, &k_cfg);
    ckf(t, only(&x) && only(&x)->conf == MK_CONF_LOW, "a valid number with G 0: Low (%d matches)", x.ml.n);
    sc_free(&x);
}

/* 1.1: in text that was read from a picture a number that is nearly right counts too, with the tag MK_TAG_MISREAD; in typed text it does not. mark: what is covered (back6), more: characters that were not read. */
static void t_misread(mk_test *t)
{
    static const struct { const char *text, *kind; int conf; const char *norm, *mark; int more; } yes[] = {
        { "휴대전화 010-1234-00072", "mobile", MK_CONF_MEDIUM, "010123400072", "010-1234-00072", 0 },                    /* a digit too many */
        { "연락처: 010-3732-415201 미사용", "mobile", MK_CONF_MEDIUM, "0103732415201", "010-3732-415201", 0 },            /* two from the next column */
        { "연락처: 010-7952-57:doh@korea.kr", "mobile", MK_CONF_MEDIUM, "0107952570", "010-7952-57:do", 0 },               /* the end taken for letters */
        { "010-372356737 mina", "mobile", MK_CONF_MEDIUM, "010372356737", "010-372356737", 0 },                         /* the hyphen taken for a digit */
        { "신성연 010-5&565583 lee", "mobile", MK_CONF_MEDIUM, "01058565583", "010-5&565583", 0 },
        { "010-3568-hana.kim", "mobile", MK_CONF_MEDIUM, "0103568", "010-3568-hana", 0 },                               /* half of it gone */
        { "010-3568- 서울", "mobile", MK_CONF_MEDIUM, "0103568", "010-3568-", 4 },
        { "O10-5822-3734", "mobile", MK_CONF_MEDIUM, "01058223734", "O10-5822-3734", 0 },
        { "010010-5822-3734", "mobile", MK_CONF_MEDIUM, "01058223734", "010-5822-3734", 0 },                            /* the first group twice */
        { "011-2345-678", "mobile", MK_CONF_MEDIUM, "0112345678", "011-2345-678", 1 },
        { "820327-256006%0", "rrn", MK_CONF_MEDIUM, "8203272560060", "56006%0", 0 },
        { "760411-27641(a) 경기", "rrn", MK_CONF_MEDIUM, "76041127641", "7641(a", 0 },
        { "820605-2510:13", "rrn", MK_CONF_LOW, "820605251013", "510:13", 1 },
        { "주민등록번호 820605-251013", "rrn", MK_CONF_MEDIUM, "820605251013", "51013", 1 },
        { "970714-2043.0108", "rrn", MK_CONF_MEDIUM, "97071420430108", "043.0108", 0 },
        { "921010-19360112", "rrn", MK_CONF_MEDIUM, "92101019360112", "9360112", 0 },
        { "주민번호: 821907-2741891", "rrn", MK_CONF_MEDIUM, "8219072741891", "741891", 0 },                            /* a month that does not exist */
        { "821907-2741891", "rrn", MK_CONF_MEDIUM, "8219072741891", "741891", 0 },
        { "90011|-1234568", "rrn", MK_CONF_MEDIUM, "9001111234568", "234568", 0 },
        { "821907-7741891", "rrn", MK_CONF_LOW, "8219077741891", "741891", 0 },
        { "12820605-2510213", "rrn", MK_CONF_MEDIUM, "8206052510213", "510213", 0 },                                   /* a row number stands against it */
        { "820605-2510:\t안호영", "rrn", MK_CONF_LOW, "8206052510", "510:", 3 },
        { "830315-223456", "rrn", MK_CONF_LOW, "830315223456", "23456", 1 },
    };
    static const char *const no[] = { "011-12-345678", "010-123456-01-011", "010-12-3456-789", "1010-5822-3734-1111", "110-123-456789", "010-1234-****", "900101-1%%%%%%", "900101-12", "240315-3234", "240315-323456", "20250217-8105475-93012130", "20250217-81054756", "20201120-3183889", "SN452907-8454748", "990217-23456789-12", "123-990217-23456789",
        "010-717323~21", "011-63~727459", "010-7342560-54", "010-7342-560-54", "02-010-1234-567", "011~20=587560", "011-32+474797", "530421-38-119258", "240603-3364.", "160312-8627.", "2026-12-23",
        "123456-789012", "010-2026", "123-45-67890", "01-2345-6789", "010-1234-567890123", "900101-123456789012", "1577-15770", "940230-9123456", "010.5", "3.010-2", "-010-", "010-", "900101-", "O", "o1", "90011|", "12345|-1234567-1" };
    size_t i;
    for (i = 0; i < sizeof yes / sizeof yes[0]; i++) {
        sc x;
        const mk_pii_m *m;
        sc_run(&x, yes[i].text, &k_cfg);
        ckf(t, x.ml.n == 0 || !(x.ml.a[0].tags & MK_TAG_MISREAD), "typed: '%s' gave a misread number", yes[i].text);
        sc_free(&x);
        memset(&x, 0, sizeof x);
        mk_pii_string_stream(&x.n, yes[i].text);
        mk_pii_stream_of(&x.n, &x.st);
        x.st.read = 1;
        mk_pii_run_matchers(&x.st, &k_cfg, PII_TYPES, &x.ml);
        ckf(t, x.ml.n == 1, "read: '%s' gave %d numbers", yes[i].text, x.ml.n);
        if (x.ml.n == 1) {
            m = &x.ml.a[0];
            ckf(t, m->type == (yes[i].kind[0] == 'r' ? MK_PII_RRN : MK_PII_PHONE) && (int)m->conf == yes[i].conf && m->checked == (yes[i].conf >= 2) && m->tags == MK_TAG_MISREAD, "'%s': %s, %d, tags %u",
                yes[i].text, mk_pii_subtype_name(m->type, m->subtype), (int)m->conf, m->tags);
            ckf(t, !strcmp(m->norm, yes[i].norm) && !strcmp(rng(&x, m->mb, m->me), yes[i].mark) && m->short_by == yes[i].more, "'%s': norm %s, mark '%s', %d more", yes[i].text, m->norm, rng(&x, m->mb, m->me), m->short_by);
        }
        sc_free(&x);
    }
    for (i = 0; i < sizeof no / sizeof no[0]; i++) {
        sc x;
        memset(&x, 0, sizeof x);
        mk_pii_string_stream(&x.n, no[i]);
        mk_pii_stream_of(&x.n, &x.st);
        x.st.read = 1;
        mk_pii_run_matchers(&x.st, &k_cfg, PII_TYPES, &x.ml);
        ckf(t, x.ml.n == 0 || !(x.ml.a[0].tags & MK_TAG_MISREAD), "read: '%s' gave a misread number ('%s')", no[i], x.ml.n ? rng(&x, x.ml.a[0].begin, x.ml.a[0].end) : "");
        sc_free(&x);
    }
}

const mk_test_case mk_tests_pii[] = {
    { "pii.check", t_check },
    { "pii.cases", t_cases },
    { "pii.context", t_context },
    { "pii.rrn.preset", t_rrn_preset },
    { "pii.rrn.masked", t_rrn_masked },
    { "pii.rrn.context", t_rrn_context },
    { "pii.rrn.shapes", t_rrn_shapes },
    { "pii.rrn.separators", t_rrn_separators },
    { "pii.rrn.written", t_rrn_written },
    { "pii.rrn.owner", t_rrn_owner },
    { "pii.rrn.age", t_age_boundary },
    { "pii.phone.forms", t_phone_forms },
    { "pii.phone.variants", t_phone_variants },
    { "pii.phone.written", t_phone_written },
    { "pii.phone.spaced", t_phone_spaced },
    { "pii.phone.rows", t_phone_rows },
    { "pii.phone.near", t_phone_near },
    { "pii.phone.ref", t_phone_ref },
    { "pii.list", t_list },
    { "pii.overlap", t_overlap },
    { "pii.allow", t_allow },
    { "pii.misread", t_misread },
    { "pii.pdf", t_pdf },
    { "pii.pdf.rows", t_pdf_rows },
    { "pii.pdf.broken", t_pdf_broken },
    { "pii.pdf.sideways", t_pdf_sideways },
    { "pii.pdf.two_names", t_pdf_two_names },
    { "pii.pdf.pictures", t_pdf_pictures },
    { "pii.pdf.alt", t_pdf_alt },
    { "pii.form", t_form },
    { "pii.nonpage.limits", t_nonpage_limits },
    { "pii.rrn.old", t_old },
    { NULL, NULL } };
