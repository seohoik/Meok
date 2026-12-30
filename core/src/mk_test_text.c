/* mk_test_text.c: in-process tests of the normaliser and the page index (suite "text", WP-1.3, design 5.2, 8.4 T-TXT-01..06).
 * The normaliser tests run on plain strings; the page tests build small PDFs in memory (Helvetica from the base 14, a Type 3
 * font with no Unicode map, an optional-content layer) so that rows, GAP, LB, find, overstrike, hidden layers and the 5 % rule
 * can be proved without a corpus file. The corpus-based T-TXT tests are in tests/suites/t_txt.py. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_priv.h"
#include "mk_text.h"

/* ---------------------------------------------------------------- helpers */

/* The stream of a normalised string as UTF-8 (LB "\n", GAP "\t"), and the entry count. */
static char *norm_text(const mk_norm *m, int skip_page_end)
{
    char *b = (char *)malloc((size_t)m->n * 4 + 1);
    size_t n = 0;
    int i;
    for (i = 0; i < m->n; i++) if (!(skip_page_end && m->cp[i] == MK_TOK_PAGE_END)) n += (size_t)mk_utf8_put(b + n, m->cp[i]);
    b[n] = '\0';
    return b;
}

static void norm_is(mk_test *t, const char *in, const char *want)
{
    mk_norm m;
    char *got;
    mk_norm_init(&m);
    MK_CHECK_INT(t, mk_norm_utf8(&m, in), 0);
    got = norm_text(&m, 1);
    MK_CHECK_STR(t, got, want);
    free(got);
    mk_norm_free(&m);
}

/* ---------------------------------------------------------------- the normaliser */

static void t_hangul(mk_test *t)                                 /* T-TXT-01: NFD matches NFC */
{
    mk_norm m;
    norm_is(t, "\u1112\u1169\u11BC", "\uD64D");                  /* ᄒ ᅩ ᆼ -> 홍 (L V T) */
    norm_is(t, "\u1100\u1175\u11AF\u1103\u1169\u11BC", "\uAE38\uB3D9");                /* 길동 as six jamo */
    norm_is(t, "\u1112\u1169", "\uD638");                              /* L V to the syllable, no final */
    norm_is(t, "\uD638\u11BC", "\uD64D");                         /* LV syllable + T -> LVT */
    norm_is(t, "\uD64D\u11BC", "\uD64D\u11BC");                  /* LVT + T stays: no third composition */
    norm_is(t, "\u1112", "\u1112");                              /* a lone L stays */
    norm_is(t, "\u1169\u11BC", "\u1169\u11BC");                  /* V and T without an L stay */
    norm_is(t, "\uD64D\uAE38\uB3D9", "\uD64D\uAE38\uB3D9");     /* NFC input is unchanged */
    mk_norm_init(&m);
    mk_norm_utf8(&m, "\u1112\u1169\u11BC\u1100\u1175");
    MK_CHECK_INT(t, m.n, 2);                                       /* 홍 and 기: five jamo, two entries */
    MK_CHECK_INT(t, m.src[0], 0); MK_CHECK_INT(t, m.len[0], 3);
    MK_CHECK_INT(t, m.src[1], 3); MK_CHECK_INT(t, m.len[1], 2);
    mk_norm_free(&m);
}

static void t_latin(mk_test *t)
{
    norm_is(t, "e\u0301", "\u00E9");                             /* e + acute */
    norm_is(t, "A\u030A", "\u00C5");                             /* A + ring */
    norm_is(t, "n\u0303", "\u00F1");
    norm_is(t, "Jos\u00E9", "Jos\u00E9");
    norm_is(t, "x\u0301", "x\u0301");                            /* no such letter: unchanged */
    norm_is(t, "e\u0301\u0301", "\u00E9\u0301");                 /* only one mark is composed */
}

static void t_fold(mk_test *t)                                    /* T-TXT-02: full-width forms fold */
{
    norm_is(t, "\uFF10\uFF11\uFF10\uFF0D\uFF11\uFF12\uFF13\uFF14\uFF0D\uFF15\uFF16\uFF17\uFF18", "010-1234-5678");
    norm_is(t, "\uFF21\uFF22\uFF43\uFF0E\uFF1A\uFF3F", "ABc.:_");
    norm_is(t, "\uFF19\uFF10\uFF10\uFF11\uFF10\uFF11\uFF0D\uFF11\uFF12\uFF13\uFF14\uFF15\uFF16\uFF18", "900101-1234568");
    norm_is(t, "a\u3000b", "a b");                                /* ideographic space */
    norm_is(t, "\uFF5E", "~");
}

static void t_chars(mk_test *t)                                   /* dashes, dots, spaces, zero-width */
{
    norm_is(t, "1\u20102\u20113\u20124\u20135\u20146\u20157\u22128\uFE589\uFE6300\u30FC1", "1-2-3-4-5-6-7-8-9-00-1");
    norm_is(t, "a\u00B7b\u2024c\u2027d\u30FBe\uFF0Ef", "a.b.c.d.e.f");
    norm_is(t, "co\u00ADop", "coop");                             /* soft hyphen removed */
    /* 1.1: marks that stand for a hyphen or a middle dot between two digits, and are what they are anywhere else */
    norm_is(t, "02\u00AD723\u00AD4591", "02-723-4591");
    norm_is(t, "900104 \u00AD 1234567, 5\u00AD a, a\u00AD5", "900104 -1234567, 5 a, a5");
    norm_is(t, "010\u31612345\u31616789 1 \u2500 2", "010-2345-6789 1 - 2");
    norm_is(t, "\u3161 5\u3161 a\u31615 1\u2500\u25002", "\u3161 5\u3161 a\u31615 1\u2500\u25002");
    norm_is(t, "02\u318D723\u22194565 1\u22C52\u20223", "02.723.4565 1.2.3");
    norm_is(t, "\uAE40\u318D\uC774 1 \u2022 2 \u2022a 3\u318D 4", "\uAE40\u318D\uC774 1 \u2022 2 \u2022a 3\u318D 4");
    norm_is(t, "a\u200Bb\u200Cc\u200Dd\uFEFFe", "abcde");
    norm_is(t, "a\u00A0b\u2003c\u202Fd\u205Fe\tf", "a b c d e f");
    norm_is(t, "a   b \t c", "a b c");                            /* runs collapse */
    norm_is(t, "  lead and trail  ", "lead and trail ");                 /* no space at the start; the one at the end goes with the next token */
}

static void t_offsets(mk_test *t)                                 /* every entry maps back to its source characters */
{
    mk_norm m;
    mk_norm_init(&m);
    mk_norm_utf8(&m, "A  B");                                      /* the two spaces are one entry */
    MK_CHECK_INT(t, m.n, 3);
    MK_CHECK_INT(t, m.src[0], 0); MK_CHECK_INT(t, m.len[0], 1);
    MK_CHECK_INT(t, m.src[1], 1); MK_CHECK_INT(t, m.len[1], 2);
    MK_CHECK_INT(t, m.src[2], 3); MK_CHECK_INT(t, m.len[2], 1);
    mk_norm_free(&m);
    mk_norm_init(&m);
    mk_norm_utf8(&m, "ab\u00ADcd");                                /* a dropped character leaves a hole in the source numbers */
    MK_CHECK_INT(t, m.n, 4);
    MK_CHECK_INT(t, m.src[2], 3); MK_CHECK_INT(t, m.src[3], 4);
    mk_norm_free(&m);
    mk_norm_init(&m);
    mk_norm_put(&m, '1', 0); mk_norm_put(&m, 0xAD, 1);              /* 1.1: a soft hyphen between digits is an entry of its own, at its own place, also at the end of a line */
    mk_norm_token(&m, MK_TOK_LB);
    mk_norm_put(&m, '2', 2);
    MK_CHECK_INT(t, m.n, 4);
    if (m.n == 4) { MK_CHECK_INT(t, m.cp[1], '-'); MK_CHECK_INT(t, m.src[1], 1); MK_CHECK_INT(t, m.len[1], 1); MK_CHECK_INT(t, m.cp[2] == MK_TOK_LB, 1); MK_CHECK_INT(t, m.src[3], 2); }
    mk_norm_free(&m);
    mk_norm_init(&m);
    mk_norm_utf8(&m, "x\u1112\u200B\u1169y");                       /* jamo around a zero-width character: one syllable over three source characters */
    MK_CHECK_INT(t, m.n, 3);
    MK_CHECK_INT(t, m.cp[1], 0xD638);
    MK_CHECK_INT(t, m.src[1], 1); MK_CHECK_INT(t, m.len[1], 3);
    MK_CHECK_INT(t, m.src[2], 4);
    mk_norm_free(&m);
    mk_norm_init(&m);
    mk_norm_utf8(&m, "e\u0301");                                    /* e + acute: one entry, two source characters */
    MK_CHECK_INT(t, m.n, 1); MK_CHECK_INT(t, m.len[0], 2); MK_CHECK_INT(t, m.lc[0], 0xE9);
    mk_norm_free(&m);
}

static void t_tokens(mk_test *t)                                  /* LB, GAP, PAGE_END */
{
    mk_norm m;
    char *s;
    mk_norm_init(&m);
    mk_norm_token(&m, MK_TOK_LB);                                  /* nothing before the first character */
    mk_norm_put(&m, 'a', 0); mk_norm_put(&m, ' ', 1);
    mk_norm_token(&m, MK_TOK_LB);                                  /* the trailing space goes */
    mk_norm_token(&m, MK_TOK_LB);                                  /* and a repeated token is one */
    mk_norm_put(&m, ' ', 2);                                       /* no space after a token */
    mk_norm_put(&m, 'b', 3);
    mk_norm_token(&m, MK_TOK_GAP);
    mk_norm_put(&m, 'c', 4);
    mk_norm_token(&m, MK_TOK_PAGE_END);
    s = norm_text(&m, 0);
    MK_CHECK_STR(t, s, "a\nb\tc");
    MK_CHECK_INT(t, m.n, 6);
    MK_CHECK_INT(t, m.cp[m.n - 1], MK_TOK_PAGE_END);
    MK_CHECK_INT(t, m.src[1], -1);
    free(s);
    mk_norm_free(&m);
}

/* WP-2.2 follow-up 2: the shared decodings (mk_dec.c). The ranges map a decoded byte back to the encoded text that produced it. */
static void t_dec(mk_test *t)
{
    mk_dec d;
    mk_dec_forms f;
    int i;
    const char *u = "mailto:a@b.c?subject=%EC%A0%95%EB%8B%A4%EC%9D%80+%EC%83%81%EB%8B%B4&x=1+2";
    MK_CHECK_INT(t, mk_dec_run(MK_DEC_PERCENT, u, &d), 1);
    MK_CHECK_STR(t, d.s, "mailto:a@b.c?subject=\xEC\xA0\x95\xEB\x8B\xA4\xEC\x9D\x80 \xEC\x83\x81\xEB\x8B\xB4&x=1 2");
    MK_CHECK_INT(t, d.b[strlen("mailto:a@b.c?subject=")], (int)strlen("mailto:a@b.c?subject="));            /* the first decoded byte comes from the first %EC */
    MK_CHECK_INT(t, d.e[strlen("mailto:a@b.c?subject=")], (int)strlen("mailto:a@b.c?subject=") + 3);
    for (i = 0; i < d.n; i++) if (!(d.b[i] < d.e[i])) break;
    MK_CHECK_INT(t, i, d.n);                                                                                  /* every decoded byte has a non-empty source range */
    mk_dec_free(&d);
    MK_CHECK_INT(t, mk_dec_run(MK_DEC_PERCENT, "tel:+82-10-4567-8912", &d), 0);                               /* "+" before a "?" is a plus */
    MK_CHECK_INT(t, mk_dec_run(MK_DEC_PERCENT, "a%00b%zz", &d), 0);                                           /* %00 and a bad escape stay */
    MK_CHECK_INT(t, mk_dec_run(MK_DEC_ENTITY, "&#xC815;&#51221;&amp;&lt;&#0;&#xZZ;&bogus;", &d), 1);
    MK_CHECK_STR(t, d.s, "\xEC\xA0\x95\xEC\xA0\x95&<&#0;&#xZZ;&bogus;");
    MK_CHECK_INT(t, d.e[0], 8);                                                                               /* &#xC815; is eight bytes */
    mk_dec_free(&d);
    MK_CHECK_INT(t, mk_dec_run(MK_DEC_JS, "x=\"\\uC815\\uD83D\\uDE00\\x41\\n\\u{AC00}\"", &d), 1);
    MK_CHECK_STR(t, d.s, "x=\"\xEC\xA0\x95\xF0\x9F\x98\x80" "A\n\xEA\xB0\x80\"");
    mk_dec_free(&d);
    MK_CHECK_STR(t, mk_dec_stars(MK_DEC_PERCENT), "%2A%2A%2A");
    MK_CHECK_STR(t, mk_dec_stars(MK_DEC_ENTITY), "***");
    MK_CHECK_INT(t, mk_dec_contains("x?n=%EC%A0%95%EB%8B%A4%EC%9D%80", "\xEC\xA0\x95\xEB\x8B\xA4\xEC\x9D\x80", MK_DEC_PERCENT), 1);
    MK_CHECK_INT(t, mk_dec_contains("x?n=%EC%A0%95%EB%8B%A4%EC%9D%80", "\xEC\xA0\x95\xEB\x8B\xA4\xEC\x9D\x80", MK_DEC_ENTITY), 0);
    MK_CHECK_INT(t, mk_dec_forms_make("\xEC\xA0\x95\xEB\x8B\xA4\xEC\x9D\x80", &f), 0);
    MK_CHECK_INT(t, f.n >= 5, 1);
    for (i = 0; i < f.n; i++) if (!strcmp(f.v[i], "%EC%A0%95%EB%8B%A4%EC%9D%80")) break;
    MK_CHECK_INT(t, i < f.n, 1);
    for (i = 0; i < f.n; i++) if (!strcmp(f.v[i], "&#xC815;&#xB2E4;&#xC740;")) break;
    MK_CHECK_INT(t, i < f.n, 1);
    for (i = 0; i < f.n; i++) if (!strcmp(f.v[i], "\\uC815\\uB2E4\\uC740")) break;
    MK_CHECK_INT(t, i < f.n, 1);
    mk_dec_forms_free(&f);
}

static void t_lower(mk_test *t)
{
    MK_CHECK_INT(t, mk_text_lower('Q'), 'q');
    MK_CHECK_INT(t, mk_text_lower(0xC9), 0xE9);
    MK_CHECK_INT(t, mk_text_lower(0xD7), 0xD7);                    /* the multiplication sign is no letter */
    MK_CHECK_INT(t, mk_text_lower(0x100), 0x101);
    MK_CHECK_INT(t, mk_text_lower(0x139), 0x13A);
    MK_CHECK_INT(t, mk_text_lower(0xD64D), 0xD64D);                /* Hangul has no case */
    MK_CHECK_INT(t, mk_text_lower(MK_TOK_LB), MK_TOK_LB);
}

static void t_utf8(mk_test *t)
{
    const char *p = "a\xED\x99\x8D\xF0\x9F\x98\x80\xC0\x80z";   /* a, U+D64D, U+1F600, an overlong NUL, z */
    char b[8];
    MK_CHECK_INT(t, mk_utf8_next(&p), 'a');
    MK_CHECK_INT(t, mk_utf8_next(&p), 0xD64D);
    MK_CHECK_INT(t, mk_utf8_next(&p), 0x1F600);
    MK_CHECK_INT(t, mk_utf8_next(&p), 0xFFFD);                     /* a bad byte is U+FFFD, one byte at a time */
    MK_CHECK_INT(t, mk_utf8_next(&p), 0xFFFD);
    MK_CHECK_INT(t, mk_utf8_next(&p), 'z');
    MK_CHECK_INT(t, mk_utf8_next(&p), 0);
    MK_CHECK_INT(t, mk_utf8_put(b, 0x1F600), 4);
    MK_CHECK_INT(t, mk_utf8_put(b, MK_TOK_PAGE_END), 0);
}

/* ---------------------------------------------------------------- small PDFs in memory */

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

static void pb_obj(pdfb *b, const char *body)
{
    b->off[++b->nobj] = b->n;
    pb_add(b, "%d 0 obj\n%s\nendobj\n", b->nobj, body);
}

static void pb_stream(pdfb *b, const char *content)
{
    b->off[++b->nobj] = b->n;
    pb_add(b, "%d 0 obj\n<< /Length %d >>\nstream\n%s\nendstream\nendobj\n", b->nobj, (int)strlen(content), content);
}

/* Objects: 1 catalogue, 2 pages, 3 Helvetica (F1), 4 Type 3 font without a Unicode map (F2), 5 its glyph, then page i is 6+2i with its
 * contents 7+2i, then the caller's extra objects numbered 6+2*npages onwards. */
static size_t build_pdf(char *buf, size_t cap, const char *catalog_extra, const char *res_extra, const char *const *contents, int npages,
                        const char *const *extras, int nextras)
{
    pdfb b;
    size_t xref;
    int i;
    memset(&b, 0, sizeof b);
    b.p = buf; b.cap = cap;
    pb_add(&b, "%%PDF-1.5\n");
    {
        char o[600];
        snprintf(o, sizeof o, "<< /Type /Catalog /Pages 2 0 R %s >>", catalog_extra);
        pb_obj(&b, o);
    }
    {
        char o[600];
        int k = snprintf(o, sizeof o, "<< /Type /Pages /Count %d /Kids [", npages);
        for (i = 0; i < npages; i++) k += snprintf(o + k, sizeof o - (size_t)k, "%d 0 R ", 6 + 2 * i);
        snprintf(o + k, sizeof o - (size_t)k, "] >>");
        pb_obj(&b, o);
    }
    pb_obj(&b, "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>");
    pb_obj(&b, "<< /Type /Font /Subtype /Type3 /FontBBox [0 0 500 500] /FontMatrix [0.001 0 0 0.001 0 0] /CharProcs << /zz1 5 0 R >> "
               "/Encoding << /Type /Encoding /Differences [128 /zz1] >> /FirstChar 128 /LastChar 128 /Widths [500] >>");
    pb_stream(&b, "500 0 0 0 400 400 d1 0 0 400 400 re f");
    for (i = 0; i < npages; i++) {
        char o[700];
        snprintf(o, sizeof o, "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] /Contents %d 0 R /Resources << /Font << /F1 3 0 R /F2 4 0 R >> %s >> >>",
                 7 + 2 * i, res_extra);
        pb_obj(&b, o);
        pb_stream(&b, contents[i]);
    }
    for (i = 0; i < nextras; i++) pb_obj(&b, extras[i]);
    xref = b.n;
    pb_add(&b, "xref\n0 %d\n0000000000 65535 f \n", b.nobj + 1);
    for (i = 1; i <= b.nobj; i++) pb_add(&b, "%010lu 00000 n \n", (unsigned long)b.off[i]);
    pb_add(&b, "trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%lu\n%%%%EOF\n", b.nobj + 1, (unsigned long)xref);
    return b.n;
}

static mk_session *open_one(mk_test *t, const char *catalog_extra, const char *res_extra, const char *const *contents, int npages,
                            const char *const *extras, int nextras)
{
    static char buf[32768];
    size_t n = build_pdf(buf, sizeof buf, catalog_extra, res_extra, contents, npages, extras, nextras);
    mk_session *s = NULL;
    MK_CHECK_INT(t, mk_open_memory(buf, n, NULL, NULL, &s), MK_OK);
    return s;
}

static char *stream_of(const mk_textpage *p) { return mk_text_range_norm(p, 0, p->n_norm); }

/* ---------------------------------------------------------------- the page index */

static const char *k_rows[] = {
    "BT /F1 12 Tf 72 700 Td (Hello World) Tj ET\n"
    "BT /F1 12 Tf 300 680 Td (Value 123) Tj ET\n"          /* the right-hand cell is drawn first */
    "BT /F1 12 Tf 72 680 Td (Name) Tj ET\n"
    "BT /F1 12 Tf 72 660 Td (900101-) Tj ET\n"
    "BT /F1 12 Tf 72 646 Td (1234568) Tj ET\n"
};

static void t_rows(mk_test *t)                                    /* T-TXT-03 and 04 on a built page: GAP between cells, LB between rows */
{
    mk_session *s = open_one(t, "", "", k_rows, 1, NULL, 0);
    mk_textpage *p = NULL;
    char *n;
    if (!s) return;
    MK_CHECK_INT(t, mk_text_page(s, 0, 0, &p), MK_OK);
    if (p) {
        n = stream_of(p);
        MK_CHECK_STR(t, n, "Hello World\nName\tValue 123\n900101-\n1234568");   /* cells in x order although drawn the other way round */
        free(n);
        MK_CHECK_INT(t, p->n_rows, 4);
        MK_CHECK_INT(t, p->norm[p->n_norm - 1], MK_TOK_PAGE_END);
        MK_CHECK_INT(t, p->unmapped, 0);
        MK_CHECK(t, p->unmapped_ratio == 0.0f && !p->unreliable && !p->scanned && !p->alt);
        MK_CHECK_INT(t, p->ch[0].row, 0);
        MK_CHECK(t, p->ch[p->n - 1].row == 3);
        mk_text_free(p);
    }
    mk_close(s);
}

static void t_find(mk_test *t)                                    /* find across lines and cells, with exact quads */
{
    mk_session *s = open_one(t, "", "", k_rows, 1, NULL, 0);
    mk_textpage *p = NULL;
    mk_hit hit[8];
    int n = -1;
    if (!s) return;
    MK_CHECK_INT(t, mk_text_find(s, "900101-1234568", 0, 0, hit, 8, &n, NULL), MK_OK);
    MK_CHECK_INT(t, n, 1);
    if (n == 1) {
        MK_CHECK_INT(t, hit[0].n_quads, 2);                        /* one quad per line */
        MK_CHECK(t, (hit[0].flags & MK_HIT_CROSSLINE) != 0);
        MK_CHECK_STR(t, hit[0].text, "900101-\n1234568");
        MK_CHECK_STR(t, hit[0].normalized, "900101-\n1234568");
        MK_CHECK_STR(t, hit[0].rule, "find");
        MK_CHECK_INT(t, hit[0].page, 0);
        if (hit[0].n_quads == 2) MK_CHECK(t, hit[0].quads[0].uly < hit[0].quads[1].uly && hit[0].quads[0].ulx == hit[0].quads[1].ulx);
        mk_text_hits_free(hit, n);
    }
    MK_CHECK_INT(t, mk_text_find(s, "name value", 0, 0, hit, 8, &n, NULL), MK_OK);   /* a needle space matches a table-cell gap */
    MK_CHECK_INT(t, n, 1);
    if (n == 1) { MK_CHECK_INT(t, hit[0].n_quads, 2); MK_CHECK_STR(t, hit[0].context, "Hello World [Name Value] 123 900101- 1234568"); mk_text_hits_free(hit, n); }
    MK_CHECK_INT(t, mk_text_find(s, "namevalue", 0, 0, hit, 8, &n, NULL), MK_OK);    /* but no space in the needle does not */
    MK_CHECK_INT(t, n, 0);
    MK_CHECK_INT(t, mk_text_find(s, "hello world", 0, 0, hit, 8, &n, NULL), MK_OK);
    MK_CHECK_INT(t, n, 1);
    if (n == 1) { MK_CHECK_INT(t, hit[0].n_quads, 1); mk_text_hits_free(hit, n); }
    MK_CHECK_INT(t, mk_text_find(s, "hello world", MK_FIND_CASE, 0, hit, 8, &n, NULL), MK_OK);
    MK_CHECK_INT(t, n, 0);
    MK_CHECK_INT(t, mk_text_find(s, "Hell", MK_FIND_WORD, 0, hit, 8, &n, NULL), MK_OK);
    MK_CHECK_INT(t, n, 0);
    MK_CHECK_INT(t, mk_text_find(s, "World", MK_FIND_WORD, 0, hit, 8, &n, NULL), MK_OK);
    MK_CHECK_INT(t, n, 1);
    if (n == 1) {                                                  /* the quad is the union of the glyph boxes, nothing wider */
        mk_quad *q = NULL;
        float x0 = 1e30f, x1 = -1e30f, y0 = 1e30f, y1 = -1e30f;
        int i;
        MK_CHECK_INT(t, mk_text_page(s, 0, 0, &p), MK_OK);
        for (i = 6; p && i < 11; i++) {                            /* "World" is characters 6 to 10 of the first row */
            const float *f = &p->ch[i].quad.ulx;
            int k;
            for (k = 0; k < 8; k += 2) { if (f[k] < x0) x0 = f[k]; if (f[k] > x1) x1 = f[k]; if (f[k + 1] < y0) y0 = f[k + 1]; if (f[k + 1] > y1) y1 = f[k + 1]; }
        }
        q = hit[0].quads;
        MK_CHECK(t, hit[0].n_quads == 1 && q[0].ulx == x0 && q[0].urx == x1 && q[0].uly == y0 && q[0].lly == y1 && q[0].lrx == x1 && q[0].lry == y1);
        mk_text_free(p);
        mk_text_hits_free(hit, n);
    }
    MK_CHECK_INT(t, mk_text_find(s, "9001011234568", 0, 0, hit, 8, &n, NULL), MK_OK);              /* 1.1: a number by its digits alone, as the verifier looks for it */
    MK_CHECK_INT(t, n, 0);
    MK_CHECK_INT(t, mk_text_find(s, "9001011234568", MK_FIND_LOOSE, 0, hit, 8, &n, NULL), MK_OK);
    MK_CHECK_INT(t, n, 1);
    if (n == 1) { MK_CHECK_STR(t, hit[0].text, "900101-\n1234568"); mk_text_hits_free(hit, n); }
    MK_CHECK_INT(t, mk_text_find(s, "helloworld", MK_FIND_LOOSE, 0, hit, 8, &n, NULL), MK_OK);
    MK_CHECK_INT(t, n, 1);
    if (n == 1) mk_text_hits_free(hit, n);
    MK_CHECK_INT(t, mk_text_find(s, "1011234", MK_FIND_LOOSE, 0, hit, 8, &n, NULL), MK_OK);
    MK_CHECK_INT(t, n, 1);
    if (n == 1) { MK_CHECK_STR(t, hit[0].text, "101-\n1234"); mk_text_hits_free(hit, n); }
    MK_CHECK_INT(t, mk_text_find(s, "9-00.101 123-4568", MK_FIND_LOOSE, 0, hit, 8, &n, NULL), MK_OK);      /* the needle's own separators count for nothing, wherever they stand */
    MK_CHECK_INT(t, n, 1);
    if (n == 1) { MK_CHECK_STR(t, hit[0].text, "900101-\n1234568"); mk_text_hits_free(hit, n); }
    MK_CHECK_INT(t, mk_text_find(s, " - . ", MK_FIND_LOOSE, 0, hit, 8, &n, NULL), MK_OK);
    MK_CHECK_INT(t, n, 0);
    MK_CHECK_INT(t, mk_text_find(s, "no such text", 0, 0, hit, 8, &n, NULL), MK_OK);
    MK_CHECK_INT(t, n, 0);
    mk_close(s);
}

static void t_overstrike(mk_test *t)                              /* the same glyph drawn again 0.3 pt to the right is one glyph */
{
    static const char *c[] = { "BT /F1 12 Tf 72 700 Td (Hong Gildong) Tj ET\nBT /F1 12 Tf 72.3 700 Td (Hong Gildong) Tj ET\n"
                               "BT /F1 12 Tf 72 680 Td (Hong) Tj ET\nBT /F1 12 Tf 112 680 Td (Hong) Tj ET\n" };
    mk_session *s = open_one(t, "", "", c, 1, NULL, 0);
    mk_textpage *p = NULL;
    char *n;
    if (!s) return;
    MK_CHECK_INT(t, mk_text_page(s, 0, MK_TEXT_NO_ALT, &p), MK_OK);
    if (p) {
        n = stream_of(p);
        MK_CHECK_STR(t, n, "Hong Gildong\nHong\tHong");           /* the overstruck line once, the two separate words kept (40 pt apart: a cell gap) */
        free(n);
        MK_CHECK(t, (p->ch[0].flags & MK_CH_BOLD) != 0);
        mk_text_free(p);
    }
    mk_close(s);
}

static void t_hidden_layer(mk_test *t)                            /* T-TXT-05: text on a layer that is off is present, and the layer stays off */
{
    static const char *c[] = { "BT /F1 12 Tf 72 700 Td (visible line) Tj ET\n/OC /OC1 BDC BT /F1 12 Tf 72 680 Td (hidden 901231-1234567) Tj ET EMC\n" };
    static const char *x[] = { "<< /Type /OCG /Name (Hidden) >>" };
    mk_session *s = open_one(t, "/OCProperties << /OCGs [8 0 R] /D << /OFF [8 0 R] /Order [8 0 R] >> >>", "/Properties << /OC1 8 0 R >>", c, 1, x, 1);
    mk_textpage *p = NULL, *q = NULL;
    char *n;
    if (!s) return;
    MK_CHECK_INT(t, pdf_count_layers(s->ctx, s->pdf), 1);
    MK_CHECK_INT(t, pdf_layer_is_enabled(s->ctx, s->pdf, 0), 0);
    MK_CHECK_INT(t, mk_text_page(s, 0, 0, &p), MK_OK);             /* default: every layer on */
    if (p) {
        n = stream_of(p);
        MK_CHECK_STR(t, n, "visible line\nhidden 901231-1234567");
        free(n);
        MK_CHECK_INT(t, p->layers_forced, 1);
        mk_text_free(p);
    }
    MK_CHECK_INT(t, pdf_layer_is_enabled(s->ctx, s->pdf, 0), 0);   /* restored */
    MK_CHECK_INT(t, mk_text_page(s, 0, MK_TEXT_DISPLAYED, &q), MK_OK);
    if (q) {
        n = stream_of(q);
        MK_CHECK_STR(t, n, "visible line");                       /* as displayed: the hidden line is not there */
        free(n);
        MK_CHECK_INT(t, q->layers_forced, 0);
        mk_text_free(q);
    }
    MK_CHECK_INT(t, pdf_layer_is_enabled(s->ctx, s->pdf, 0), 0);
    mk_close(s);
}

/* A page of 100 glyphs, `bad` of them (code 128, glyph name zz1) from the Type 3 font that has no Unicode map: MuPDF has no code point for
 * them and reports the CID. */
static void unreliable_page(char *out, size_t cap, int bad)
{
    char good[128], many[256];
    int i;
    for (i = 0; i < 100 - bad; i++) good[i] = (char)('a' + i % 26);
    good[100 - bad] = '\0';
    for (i = 0; i < bad; i++) memcpy(many + 4 * i, "\\200", 4);
    many[4 * bad] = '\0';
    snprintf(out, cap, "BT /F1 12 Tf 20 700 Td (%s) Tj /F2 12 Tf 0 -20 Td (%s) Tj ET", good, many);
}

static void t_unreliable(mk_test *t)                              /* T-TXT-06: above 5 % unmapped, TEXT_UNRELIABLE; at 5 % it is not */
{
    static char pg[4][400];
    static const int bad[4] = { 6, 5, 4, 30 };
    const char *c[4];
    mk_session *s;
    int i;
    for (i = 0; i < 4; i++) { unreliable_page(pg[i], sizeof pg[i], bad[i]); c[i] = pg[i]; }
    s = open_one(t, "", "", c, 4, NULL, 0);
    if (!s) return;
    for (i = 0; i < 4; i++) {
        mk_textpage *p = NULL;
        MK_CHECK_INT(t, mk_text_page(s, i, MK_TEXT_NO_ALT, &p), MK_OK);
        if (!p) continue;
        MK_CHECK_INT(t, p->countable, 100);
        MK_CHECK_INT(t, p->unmapped, bad[i]);
        MK_CHECK_INT(t, p->unreliable, bad[i] > 5);
        MK_CHECK(t, p->unmapped_ratio > bad[i] / 100.0f - 1e-6f && p->unmapped_ratio < bad[i] / 100.0f + 1e-6f);
        if (i == 0) {                                              /* the unmapped glyphs are U+FFFD in the stream, never a CID taken for a letter */
            char *n = stream_of(p);
            MK_CHECK(t, strstr(n, "\xEF\xBF\xBD\xEF\xBF\xBD") != NULL);
            free(n);
        }
        mk_text_free(p);
    }
    mk_close(s);
}

static void t_unreliable_json(mk_test *t)                         /* the warning detectors and the CLI show: code, page, ratio, 6.9 texts */
{
    char pg[400];
    const char *c[1];
    mk_session *s;
    mk_textpage *p = NULL;
    mk_json_out j;
    unreliable_page(pg, sizeof pg, 8);
    c[0] = pg;
    s = open_one(t, "", "", c, 1, NULL, 0);
    if (!s) return;
    MK_CHECK_INT(t, mk_text_page(s, 0, MK_TEXT_NO_ALT, &p), MK_OK);
    mk_json_init(&j);
    mk_json_begin_array(&j);
    if (p) MK_CHECK_INT(t, mk_text_warnings_json(p, &j), 1);
    mk_json_end_array(&j);
    MK_CHECK(t, strstr(mk_json_cstr(&j), "\"code\":\"TEXT_UNRELIABLE\"") != NULL);
    MK_CHECK(t, strstr(mk_json_cstr(&j), "\"ratio\":0.08") != NULL);
    MK_CHECK(t, strstr(mk_json_cstr(&j), "Text mapping on page 1 is broken.") != NULL);
    MK_CHECK(t, strstr(mk_json_cstr(&j), "1쪽은 글자 정보가 깨져 있어") != NULL);
    mk_json_free(&j);
    mk_text_free(p);
    mk_close(s);
}

/* Two columns of prose drawn one after the other: the gutter (design 5.2: at least 18 pt wide, empty over 60 % of the page height) splits the
 * page, so the stream reads the whole left column, then the right. The same lines must not be paired into rows. */
static void t_columns(mk_test *t)
{
    static char c[4096];
    const char *cs[1];
    mk_session *s;
    mk_textpage *p = NULL;
    size_t n = 0;
    int i, side;
    for (side = 0; side < 2; side++) {
        n += (size_t)snprintf(c + n, sizeof c - n, "BT /F1 10 Tf %d 780 Td ", side ? 320 : 40);
        for (i = 1; i <= 10; i++) n += (size_t)snprintf(c + n, sizeof c - n, "(%s column line %02d: the quick brown fox jumps) Tj 0 -14 Td ", side ? "Right" : "Left", i);
        n += (size_t)snprintf(c + n, sizeof c - n, "ET\n");
    }
    cs[0] = c;
    s = open_one(t, "", "", cs, 1, NULL, 0);
    if (!s) return;
    MK_CHECK_INT(t, mk_text_page(s, 0, MK_TEXT_NO_ALT, &p), MK_OK);
    if (p) {
        char *st = stream_of(p);
        MK_CHECK_INT(t, p->n_rows, 20);
        MK_CHECK(t, strstr(st, "Left column line 10: the quick brown fox jumps\nRight column line 01: the quick brown fox jumps") != NULL);
        MK_CHECK(t, strchr(st, '\t') == NULL);                         /* no line was paired with its neighbour in the other column */
        MK_CHECK_INT(t, p->rows[0].col, 0);
        MK_CHECK_INT(t, p->rows[19].col, 1);
        free(st);
        mk_text_free(p);
    }
    mk_close(s);
}

/* A form: a narrow label column and a wide value column, 12 rows, every cell its own text object. The strip between them is as empty as a
 * gutter, but a label is not a line of prose (the 20 % width guard), so each label stays on its value's row: "Name GAP Value ...". */
static void t_label_column(mk_test *t)
{
    static char c[4096];
    const char *cs[1];
    mk_session *s;
    mk_textpage *p = NULL;
    size_t n = 0;
    int i, side;
    for (side = 0; side < 2; side++) {
        n += (size_t)snprintf(c + n, sizeof c - n, "BT /F1 10 Tf %d 780 Td ", side ? 250 : 72);
        for (i = 1; i <= 12; i++) n += (size_t)snprintf(c + n, sizeof c - n, "(%s) Tj 0 -14 Td ", side ? "Value 123 and some more text to fill the cell" : "Name");
        n += (size_t)snprintf(c + n, sizeof c - n, "ET\n");
    }
    cs[0] = c;
    s = open_one(t, "", "", cs, 1, NULL, 0);
    if (!s) return;
    MK_CHECK_INT(t, mk_text_page(s, 0, MK_TEXT_NO_ALT, &p), MK_OK);
    if (p) {
        char *st = stream_of(p);
        MK_CHECK_INT(t, p->n_rows, 12);
        MK_CHECK(t, strncmp(st, "Name\tValue 123 and some more text to fill the cell\nName\tValue", 60) == 0);
        MK_CHECK_INT(t, p->rows[11].col, 0);
        free(st);
        mk_text_free(p);
    }
    mk_close(s);
}

static void t_page_range(mk_test *t)
{
    mk_session *s = open_one(t, "", "", k_rows, 1, NULL, 0);
    mk_textpage *p = (mk_textpage *)1;
    mk_hit h[2];
    int n = 5;
    if (!s) return;
    MK_CHECK_INT(t, mk_text_page(s, 1, 0, &p), MK_E_ARG);
    MK_CHECK(t, p == NULL);
    MK_CHECK(t, strncmp(mk_last_error(s), "PAGE_RANGE", 10) == 0);
    MK_CHECK_INT(t, mk_text_find(s, "x", 0, 3, h, 2, &n, NULL), MK_E_ARG);
    MK_CHECK_INT(t, n, 0);
    MK_CHECK_INT(t, mk_text_find(s, "hello", 0, 0, h, 0, &n, NULL), MK_OK);   /* max 0: nothing asked for */
    MK_CHECK_INT(t, n, 0);
    mk_close(s);
}

/* ---------------------------------------------------------------- selection and one-page find (WP-1.14) */

static void quad_centre(const mk_quad *q, float *x, float *y) { *x = (q->ulx + q->urx + q->llx + q->lrx) * 0.25f; *y = (q->uly + q->ury + q->lly + q->lry) * 0.25f; }

/* Selects between the centres of characters a and b of the page (b < 0: the same point) and returns the text; *nq gets the quad count. */
static char *sel(mk_test *t, mk_textpage *p, int a, int b, int mode, int bias_a, int *nq)
{
    mk_quad q[16];
    char *txt = NULL;
    float ax, ay, bx, by;
    quad_centre(&p->ch[a].quad, &ax, &ay);
    quad_centre(&p->ch[b < 0 ? a : b].quad, &bx, &by);
    ax += (float)bias_a;                                           /* a point 1 pt right of the glyph centre is on its far side */
    MK_CHECK_INT(t, mk_text_select(p, ax, ay, bx, by, mode, q, 16, nq, &txt), MK_OK);
    return txt;
}

static void t_select(mk_test *t)                                  /* WP-1.14: char, word, line, all; text as extracted, quads per row */
{
    mk_session *s = open_one(t, "", "", k_rows, 1, NULL, 0);
    mk_textpage *p = NULL;
    char *x;
    int nq = -1;
    if (!s) return;
    MK_CHECK_INT(t, mk_text_page(s, 0, MK_TEXT_DISPLAYED | MK_TEXT_NO_ALT, &p), MK_OK);
    if (!p) { mk_close(s); return; }
    x = sel(t, p, 6, -1, MK_SEL_WORD, 0, &nq);                    /* a double click on "W" of World */
    MK_CHECK_STR(t, x, "World"); MK_CHECK_INT(t, nq, 1); free(x);
    x = sel(t, p, 2, 4, MK_SEL_CHAR, 0, &nq);                     /* drag from the middle of "l" to the middle of "o": the left halves go */
    MK_CHECK_STR(t, x, "ll"); MK_CHECK_INT(t, nq, 1); free(x);
    x = sel(t, p, 2, 4, MK_SEL_CHAR, 1, &nq);                     /* the start nudged right of the "l" centre: only the second "l" */
    MK_CHECK_STR(t, x, "l"); free(x);
    x = sel(t, p, 3, -1, MK_SEL_CHAR, 0, &nq);                    /* a click: nothing */
    MK_CHECK_STR(t, x, ""); MK_CHECK_INT(t, nq, 0); free(x);
    x = sel(t, p, 13, -1, MK_SEL_LINE, 0, &nq);                   /* a triple click in the left cell: the whole row, the gap is a tab */
    MK_CHECK_STR(t, x, "Name\tValue 123"); MK_CHECK_INT(t, nq, 2); free(x);
    x = sel(t, p, 2, 26, MK_SEL_LINE, 0, &nq);                    /* drag by line from row 1 into row 3 (char 26): rows 1 to 3 */
    MK_CHECK_STR(t, x, "Hello World\nName\tValue 123\n900101-"); MK_CHECK_INT(t, nq, 4); free(x);
    x = sel(t, p, 0, -1, MK_SEL_ALL, 0, &nq);
    MK_CHECK_STR(t, x, "Hello World\nName\tValue 123\n900101-\n1234568"); MK_CHECK_INT(t, nq, 5); free(x);
    x = sel(t, p, 20, 2, MK_SEL_CHAR, 0, &nq);                    /* a backward drag selects the same as a forward one */
    { char *y = sel(t, p, 2, 20, MK_SEL_CHAR, 0, &nq); MK_CHECK_STR(t, x, y); free(y); }
    free(x);
    MK_CHECK_INT(t, mk_text_select(p, 0, 0, 0, 0, MK_SEL_ALL, NULL, 0, &nq, NULL), MK_OK);     /* quads and text are both optional */
    MK_CHECK_INT(t, mk_text_select(NULL, 0, 0, 0, 0, MK_SEL_ALL, NULL, 0, &nq, NULL), MK_E_ARG);
    mk_text_free(p);
    mk_close(s);
}

static void t_find_page(mk_test *t)                               /* mk_text_find_page is one page of mk_text_find */
{
    mk_session *s = open_one(t, "", "", k_rows, 1, NULL, 0);
    mk_hit *h = NULL;
    int n = -1;
    if (!s) return;
    MK_CHECK_INT(t, mk_text_find_page(s, 0, "900101-1234568", MK_FIND_DISPLAYED | MK_FIND_NO_ALT, &h, &n), MK_OK);
    MK_CHECK_INT(t, n, 1);
    if (n == 1) MK_CHECK_INT(t, h[0].n_quads, 2);
    mk_text_hits_free(h, n); free(h);
    MK_CHECK_INT(t, mk_text_find_page(s, 0, "nothing here", 0, &h, &n), MK_OK);
    MK_CHECK_INT(t, n, 0);
    free(h);
    MK_CHECK_INT(t, mk_text_find_page(s, 5, "x", 0, &h, &n), MK_E_ARG);
    mk_close(s);
}

/* What is typed into a form field or a text box is on the screen, and the find bar finds it: after the text of the page, whose lines it does not break. A hidden comment is not found. */
static void t_find_over(mk_test *t)
{
    static const char *const obj[] = {
        "<< /Type /Catalog /Pages 2 0 R /AcroForm << /Fields [6 0 R] /DA (/Helv 0 Tf 0 g) /DR << /Font << /Helv 5 0 R >> >> >> >>",
        "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
        "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 400 300] /Resources << /Font << /F1 5 0 R >> >> /Contents 4 0 R /Annots [6 0 R 7 0 R 8 0 R] >>",
        "<< /Length 63 >>\nstream\nBT /F1 12 Tf 40 200 Td (Payment to Gildong is due in May) Tj ET\nendstream",
        "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>",
        "<< /Type /Annot /Subtype /Widget /FT /Tx /T (name) /V (Gildong Hong) /Rect [40 100 200 116] /F 4 /P 3 0 R /DA (/Helv 10 Tf 0 g) /AP << /N 9 0 R >> >>",
        "<< /Type /Annot /Subtype /FreeText /Contents (boxed) /Rect [60 196 120 212] /F 4 /P 3 0 R /DA (/Helv 10 Tf 0 g) /AP << /N 10 0 R >> >>",
        "<< /Type /Annot /Subtype /FreeText /Contents (secret) /Rect [60 40 120 56] /F 2 /P 3 0 R /DA (/Helv 10 Tf 0 g) /AP << /N 11 0 R >> >>",
        "<< /Type /XObject /Subtype /Form /BBox [0 0 160 16] /Resources << /Font << /Helv 5 0 R >> >> /Length 42 >>\nstream\nBT /Helv 10 Tf 2 4 Td (Gildong Hong) Tj ET\nendstream",
        "<< /Type /XObject /Subtype /Form /BBox [0 0 60 16] /Resources << /Font << /Helv 5 0 R >> >> /Length 36 >>\nstream\nBT /Helv 10 Tf 2 4 Td (boxed) Tj ET \nendstream",
        "<< /Type /XObject /Subtype /Form /BBox [0 0 60 16] /Resources << /Font << /Helv 5 0 R >> >> /Length 37 >>\nstream\nBT /Helv 10 Tf 2 4 Td (secret) Tj ET \nendstream" };
    static const struct { const char *needle; int want; } k[] = { { "Gildong", 2 }, { "Gildong Hong", 1 }, { "boxed", 1 }, { "Payment to Gildong is due", 1 }, { "secret", 0 } };
    char buf[6000];
    size_t len = (size_t)snprintf(buf, sizeof buf, "%%PDF-1.7\n"), off[12], xref;
    mk_session *s = NULL;
    int i, n, count = (int)(sizeof obj / sizeof obj[0]);
    for (i = 0; i < count; i++) { off[i] = len; len += (size_t)snprintf(buf + len, sizeof buf - len, "%d 0 obj\n%s\nendobj\n", i + 1, obj[i]); }
    xref = len;
    len += (size_t)snprintf(buf + len, sizeof buf - len, "xref\n0 %d\n0000000000 65535 f \n", count + 1);
    for (i = 0; i < count; i++) len += (size_t)snprintf(buf + len, sizeof buf - len, "%010lu 00000 n \n", (unsigned long)off[i]);
    len += (size_t)snprintf(buf + len, sizeof buf - len, "trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%lu\n%%%%EOF\n", count + 1, (unsigned long)xref);
    MK_CHECK_INT(t, mk_open_memory(buf, len, NULL, NULL, &s), MK_OK);
    if (!s) return;
    for (i = 0; i < (int)(sizeof k / sizeof k[0]); i++) {
        mk_hit *h = NULL, few[8];
        MK_CHECK_INT(t, mk_text_find_page(s, 0, k[i].needle, MK_FIND_DISPLAYED | MK_FIND_NO_ALT, &h, &n), MK_OK);
        if (n != k[i].want) MK_CHECK_STR(t, k[i].needle, "(found another number of times)");
        MK_CHECK_INT(t, n, k[i].want);
        if (i == 1 && n == 1) MK_CHECK(t, h[0].quads[0].uly > 180);                    /* in the field, not in the line above */
        mk_text_hits_free(h, n); free(h);
        MK_CHECK_INT(t, mk_text_find(s, k[i].needle, MK_FIND_DISPLAYED | MK_FIND_NO_ALT, 0, few, 8, &n, NULL), MK_OK);
        MK_CHECK_INT(t, n, k[i].want);
        mk_text_hits_free(few, n);
    }
    mk_close(s);
}

const mk_test_case mk_tests_text[] = {
    { "text.norm.hangul", t_hangul },
    { "text.norm.latin", t_latin },
    { "text.norm.fold", t_fold },
    { "text.norm.chars", t_chars },
    { "text.norm.offsets", t_offsets },
    { "text.norm.tokens", t_tokens },
    { "text.norm.lower", t_lower },
    { "text.dec", t_dec },
    { "text.utf8", t_utf8 },
    { "text.page.rows", t_rows },
    { "text.page.find", t_find },
    { "text.page.overstrike", t_overstrike },
    { "text.page.hidden_layer", t_hidden_layer },
    { "text.page.unreliable", t_unreliable },
    { "text.page.unreliable_json", t_unreliable_json },
    { "text.page.columns", t_columns },
    { "text.page.label_column", t_label_column },
    { "text.page.range", t_page_range },
    { "text.page.find_over", t_find_over },
    { "text.select", t_select },
    { "text.find_page", t_find_page },
    { NULL, NULL }
};
