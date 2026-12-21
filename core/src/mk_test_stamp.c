/* mk_test_stamp.c: in-process tests of the stamp engine (suite "stamp", WP-1.10, design 8.1 layer L1).
 * The pure maths and number formatting are pinned with hand-computed values; the engine tests build small documents in memory
 * (three pages: two of 200 x 100 pt that share one resources object, one of 300 x 150 pt with /Rotate 90) and use the system fonts of
 * this PC (Malgun Gothic), as the font loader tests do. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_priv.h"
#include "mk_stamp.h"

#define NEAR(x, y) (fabsf((float)(x) - (float)(y)) < 0.01f)
#define MK_CHECK_NEAR(t, x, y) mk_test_check((t), NEAR(x, y), __FILE__, __LINE__, #x " ~ " #y)

/* ------------------------------------------------------------------ maths and formats */

static void t_maths(mk_test *t)
{
    float bw, bh, cx, cy, ox, oy;
    MK_CHECK_NEAR(t, mk_stamp_diag_angle(100, 100), 45.0f);
    MK_CHECK_NEAR(t, mk_stamp_diag_angle(200, 100), 26.565f);
    MK_CHECK_NEAR(t, mk_stamp_diag_angle(100, 200), 63.435f);
    mk_stamp_rot_bbox(100, 20, 0, &bw, &bh);   MK_CHECK_NEAR(t, bw, 100); MK_CHECK_NEAR(t, bh, 20);
    mk_stamp_rot_bbox(100, 20, 90, &bw, &bh);  MK_CHECK_NEAR(t, bw, 20);  MK_CHECK_NEAR(t, bh, 100);
    mk_stamp_rot_bbox(100, 20, -45, &bw, &bh); MK_CHECK_NEAR(t, bw, 84.853f); MK_CHECK_NEAR(t, bh, 84.853f);
    MK_CHECK_NEAR(t, MK_MM_TO_PT(25.4f), 72.0f);
    /* size 0: 3 em x 1 em text on a 600 x 800 page at 80 %: width limits at 0 degrees, height at 90 */
    MK_CHECK_NEAR(t, mk_stamp_fit_size(3, 1, 0, 600, 800, 0.8f), 160.0f);
    MK_CHECK_NEAR(t, mk_stamp_fit_size(3, 1, 90, 600, 800, 0.8f), 213.333f);
    {   /* and the rotated box really is inside 80 % and touches one limit */
        float a = mk_stamp_diag_angle(600, 800), k = mk_stamp_fit_size(3, 1.3f, a, 600, 800, 0.8f);
        mk_stamp_rot_bbox(3 * k, 1.3f * k, a, &bw, &bh);
        MK_CHECK(t, bw <= 480.01f && bh <= 640.01f && (NEAR(bw, 480) || NEAR(bh, 640)));
    }
    /* anchors: 600 x 800 page, 100 x 20 box, margins 30 and 40 */
    mk_stamp_anchor_centre(MK_ANCHOR_TL, 600, 800, 100, 20, 30, 40, &cx, &cy); MK_CHECK_NEAR(t, cx, 80);  MK_CHECK_NEAR(t, cy, 50);
    mk_stamp_anchor_centre(MK_ANCHOR_TC, 600, 800, 100, 20, 30, 40, &cx, &cy); MK_CHECK_NEAR(t, cx, 300); MK_CHECK_NEAR(t, cy, 50);
    mk_stamp_anchor_centre(MK_ANCHOR_TR, 600, 800, 100, 20, 30, 40, &cx, &cy); MK_CHECK_NEAR(t, cx, 520); MK_CHECK_NEAR(t, cy, 50);
    mk_stamp_anchor_centre(MK_ANCHOR_ML, 600, 800, 100, 20, 30, 40, &cx, &cy); MK_CHECK_NEAR(t, cx, 80);  MK_CHECK_NEAR(t, cy, 400);
    mk_stamp_anchor_centre(MK_ANCHOR_C,  600, 800, 100, 20, 30, 40, &cx, &cy); MK_CHECK_NEAR(t, cx, 300); MK_CHECK_NEAR(t, cy, 400);
    mk_stamp_anchor_centre(MK_ANCHOR_MR, 600, 800, 100, 20, 30, 40, &cx, &cy); MK_CHECK_NEAR(t, cx, 520); MK_CHECK_NEAR(t, cy, 400);
    mk_stamp_anchor_centre(MK_ANCHOR_BL, 600, 800, 100, 20, 30, 40, &cx, &cy); MK_CHECK_NEAR(t, cx, 80);  MK_CHECK_NEAR(t, cy, 750);
    mk_stamp_anchor_centre(MK_ANCHOR_BC, 600, 800, 100, 20, 30, 40, &cx, &cy); MK_CHECK_NEAR(t, cx, 300); MK_CHECK_NEAR(t, cy, 750);
    mk_stamp_anchor_centre(MK_ANCHOR_BR, 600, 800, 100, 20, 30, 40, &cx, &cy); MK_CHECK_NEAR(t, cx, 520); MK_CHECK_NEAR(t, cy, 750);
    /* the baseline origin: a 100 pt wide line with 18 above and 6 below the baseline, centred on (300, 400) */
    mk_stamp_baseline_origin(300, 400, 100, 18, 6, 0, &ox, &oy);  MK_CHECK_NEAR(t, ox, 250); MK_CHECK_NEAR(t, oy, 406);
    mk_stamp_baseline_origin(300, 400, 100, 18, 6, 90, &ox, &oy); MK_CHECK_NEAR(t, ox, 306); MK_CHECK_NEAR(t, oy, 450);        /* runs upward */
    mk_stamp_baseline_origin(300, 400, 100, 18, 6, 180, &ox, &oy); MK_CHECK_NEAR(t, ox, 350); MK_CHECK_NEAR(t, oy, 394);      /* upside down */
}

static void t_select(mk_test *t)
{
    unsigned char sel[20];
    char err[200];
    int i, n;
    n = mk_stamp_select_pages("", 10, 0, 0, sel, err, sizeof err);      MK_CHECK_INT(t, n, 10);
    n = mk_stamp_select_pages("2-3", 10, 0, 0, sel, err, sizeof err);   MK_CHECK_INT(t, n, 2); MK_CHECK(t, !sel[0] && sel[1] && sel[2] && !sel[3]);
    n = mk_stamp_select_pages("9-5,1", 10, 0, 0, sel, err, sizeof err); MK_CHECK_INT(t, n, 6); MK_CHECK(t, sel[0] && sel[4] && sel[8] && !sel[9]);
    n = mk_stamp_select_pages("13-", 15, 0, 0, sel, err, sizeof err);   MK_CHECK_INT(t, n, 3);
    n = mk_stamp_select_pages("", 10, MK_STAMP_ODD, 0, sel, err, sizeof err);  MK_CHECK_INT(t, n, 5); MK_CHECK(t, sel[0] && !sel[1] && sel[2]);       /* odd page numbers 1, 3 ... */
    n = mk_stamp_select_pages("", 10, MK_STAMP_EVEN, 0, sel, err, sizeof err); MK_CHECK_INT(t, n, 5); MK_CHECK(t, !sel[0] && sel[1]);
    n = mk_stamp_select_pages("", 10, 0, 2, sel, err, sizeof err);      MK_CHECK_INT(t, n, 8); MK_CHECK(t, !sel[0] && !sel[1] && sel[2]);
    n = mk_stamp_select_pages("1-4", 10, MK_STAMP_EVEN, 1, sel, err, sizeof err); MK_CHECK_INT(t, n, 2); MK_CHECK(t, sel[1] && sel[3]);
    n = mk_stamp_select_pages("", 3, 0, 5, sel, err, sizeof err);       MK_CHECK_INT(t, n, 0);                     /* everything skipped */
    for (i = 0; i < 4; i++) {
        static const char *const bad[] = { "0", "x", "11", "3,,4" };
        n = mk_stamp_select_pages(bad[i], 10, 0, 0, sel, err, sizeof err);
        MK_CHECK_INT(t, n, -1);
        MK_CHECK(t, err[0] != '\0');
    }
}

static void t_tokens(mk_test *t)
{
    mk_stamp_fields f;
    char out[64], pre[32], suf[32];
    int digits, start, page, pages;
    memset(&f, 0, sizeof f);
    f.page = 3; f.pages = 12;
    snprintf(f.date, sizeof f.date, "2026-12-18");
    snprintf(f.file, sizeof f.file, "report.pdf");
    snprintf(f.bates, sizeof f.bates, "ABC-000103");
    MK_CHECK_INT(t, mk_stamp_expand("Page {page} of {pages} | {file} | {date} | {bates}", &f, out, sizeof out), 0);
    MK_CHECK_STR(t, out, "Page 3 of 12 | report.pdf | 2026-12-18 | ABC-000103");
    MK_CHECK_INT(t, mk_stamp_expand("{nope} {page", &f, out, sizeof out), 0);                 /* unknown or unclosed: as typed */
    MK_CHECK_STR(t, out, "{nope} {page");
    MK_CHECK_INT(t, mk_stamp_expand("{file}{file}{file}{file}{file}{file}", &f, out, 32), -1);   /* too small: refused, never cut */

    mk_bates_format("ABC-", "", 6, 103, out, sizeof out);       MK_CHECK_STR(t, out, "ABC-000103");
    mk_bates_format("", "/X", 4, 7, out, sizeof out);           MK_CHECK_STR(t, out, "0007/X");
    mk_bates_format("P", "", 3, 12345, out, sizeof out);        MK_CHECK_STR(t, out, "P12345");      /* a longer number is never cut */
    MK_CHECK_INT(t, mk_stamp_parse_bates("ABC-{000103}z", pre, sizeof pre, suf, sizeof suf, &digits, &start), 0);
    MK_CHECK_STR(t, pre, "ABC-"); MK_CHECK_STR(t, suf, "z"); MK_CHECK_INT(t, digits, 6); MK_CHECK_INT(t, start, 103);
    MK_CHECK_INT(t, mk_stamp_parse_bates("{01}", pre, sizeof pre, suf, sizeof suf, &digits, &start), 0);
    MK_CHECK_INT(t, digits, 2); MK_CHECK_INT(t, start, 1);
    MK_CHECK_INT(t, mk_stamp_parse_bates("ABC", pre, sizeof pre, suf, sizeof suf, &digits, &start), -1);
    MK_CHECK_INT(t, mk_stamp_parse_bates("A{12x}", pre, sizeof pre, suf, sizeof suf, &digits, &start), -1);
    MK_CHECK_INT(t, mk_stamp_parse_bates("A{}", pre, sizeof pre, suf, sizeof suf, &digits, &start), -1);

    {   /* WP-2.9 (C70): the words in braces that are not tokens */
        char tk[4][24];
        MK_CHECK_INT(t, mk_stamp_unknown_tokens("{page} / {pages} {date} {file} {bates}", tk, 4), 0);        /* every token is known */
        MK_CHECK_INT(t, mk_stamp_unknown_tokens("{page} / {total}", tk, 4), 1);                                MK_CHECK_STR(t, tk[0], "{total}");
        MK_CHECK_INT(t, mk_stamp_unknown_tokens("{Page} {pages} {total} {total} {x_1}", tk, 4), 3);           /* case counts, every word once, in order */
        MK_CHECK_STR(t, tk[0], "{Page}"); MK_CHECK_STR(t, tk[1], "{total}"); MK_CHECK_STR(t, tk[2], "{x_1}");
        MK_CHECK_INT(t, mk_stamp_unknown_tokens("{a} {b} {c} {d} {e}", tk, 2), 2);                             /* at most max */
        MK_CHECK_INT(t, mk_stamp_unknown_tokens("{000001} {} { page} {pa ge} {page", tk, 4), 0);             /* digits only (a Bates pattern), empty, a space, unclosed: not tokens */
        MK_CHECK_INT(t, mk_stamp_unknown_tokens("{\xed\x95\x9c\xea\xb8\x80} {abcdefghijklmnopqrstuvwxyz}", tk, 4), 0);   /* Hangul, or more than 20 letters: left alone */
        MK_CHECK_INT(t, mk_stamp_unknown_tokens("", tk, 4), 0);
    }

    mk_stamp_numbers(0, 0, 10, 4, 12, &page, &pages);   MK_CHECK_INT(t, page, 5); MK_CHECK_INT(t, pages, 12);     /* by place in the file */
    mk_stamp_numbers(1, 0, 11, 1, 12, &page, &pages);   MK_CHECK_INT(t, page, 1); MK_CHECK_INT(t, pages, 11);     /* cover skipped, start at 1 */
    mk_stamp_numbers(5, 3, 11, 4, 12, &page, &pages);   MK_CHECK_INT(t, page, 8); MK_CHECK_INT(t, pages, 15);
}

/* ------------------------------------------------------------------ documents */

typedef struct { int w, h, rotate; } pspec;

/* Page i (200 x 100 or as given) with the shared resources object 3; content "% PG-000i" and a blue rectangle; when foreign is set the
 * page also has a second content stream drawn by "another producer": an /Artifact watermark in Helvetica. */
static size_t build_pdf(char *buf, size_t cap, const pspec *p, int n, int foreign)
{
    size_t len = 0, xref, *off = (size_t *)calloc((size_t)n * 3 + 5, sizeof *off);
    int i;
    len += (size_t)snprintf(buf + len, cap - len, "%%PDF-1.4\n");
    off[1] = len; len += (size_t)snprintf(buf + len, cap - len, "1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n");
    off[2] = len; len += (size_t)snprintf(buf + len, cap - len, "2 0 obj\n<< /Type /Pages /Count %d /Kids [", n);
    for (i = 0; i < n; i++) len += (size_t)snprintf(buf + len, cap - len, "%d 0 R ", 4 + 3 * i);
    len += (size_t)snprintf(buf + len, cap - len, "] >>\nendobj\n");
    off[3] = len; len += (size_t)snprintf(buf + len, cap - len, "3 0 obj\n<< /Font << /F1 << /Type /Font /Subtype /Type1 /BaseFont /Helvetica >> >> >>\nendobj\n");
    for (i = 0; i < n; i++) {
        char c1[96], c2[160], ref[40];
        int l1 = snprintf(c1, sizeof c1, "%% PG-%04d\n0 0 1 rg 10 10 80 40 re f", i + 1);
        int l2 = snprintf(c2, sizeof c2, "/Artifact <</Type /Pagination /Subtype /Watermark>> BDC BT /F1 14 Tf 20 70 Td (OTHER) Tj ET EMC");
        if (foreign) snprintf(ref, sizeof ref, "[%d 0 R %d 0 R]", 5 + 3 * i, 6 + 3 * i); else snprintf(ref, sizeof ref, "%d 0 R", 5 + 3 * i);
        off[4 + 3 * i] = len;
        len += (size_t)snprintf(buf + len, cap - len, "%d 0 obj\n<< /Type /Page /Parent 2 0 R /MediaBox [0 0 %d %d] /Rotate %d /Resources 3 0 R /Contents %s >>\nendobj\n",
                                4 + 3 * i, p[i].w, p[i].h, p[i].rotate, ref);
        off[5 + 3 * i] = len;
        len += (size_t)snprintf(buf + len, cap - len, "%d 0 obj\n<< /Length %d >>\nstream\n%s\nendstream\nendobj\n", 5 + 3 * i, l1, c1);
        off[6 + 3 * i] = len;
        len += (size_t)snprintf(buf + len, cap - len, "%d 0 obj\n<< /Length %d >>\nstream\n%s\nendstream\nendobj\n", 6 + 3 * i, l2, c2);
    }
    xref = len;
    len += (size_t)snprintf(buf + len, cap - len, "xref\n0 %d\n0000000000 65535 f \n", 4 + 3 * n);
    for (i = 1; i < 4 + 3 * n; i++) len += (size_t)snprintf(buf + len, cap - len, "%010lu 00000 n \n", (unsigned long)off[i]);
    len += (size_t)snprintf(buf + len, cap - len, "trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%lu\n%%%%EOF\n", 4 + 3 * n, (unsigned long)xref);
    free(off);
    return len;
}

static mk_session *open_doc(mk_test *t, int foreign)
{
    static char pdf[16384];
    static const pspec pages[3] = { { 200, 100, 0 }, { 200, 100, 0 }, { 300, 150, 90 } };
    size_t n;
    mk_session *s = NULL;
    /* without foreign the second content stream of each page exists in the file but no page refers to it */
    n = build_pdf(pdf, sizeof pdf, pages, 3, foreign);
    MK_CHECK_INT(t, mk_open_memory(pdf, n, NULL, NULL, &s), MK_OK);
    return s;
}

/* "5 0 R,6 0 R" style signature of a page's /Contents: object numbers of the entries. */
static void contents_sig(mk_session *s, int i, char *out, size_t cap)
{
    fz_context *ctx = s->ctx;
    size_t n = 0;
    out[0] = '\0';
    fz_try(ctx) {
        pdf_obj *c = pdf_dict_get(ctx, pdf_lookup_page_obj(ctx, s->pdf, i), PDF_NAME(Contents));
        if (pdf_is_array(ctx, c)) { int k; for (k = 0; k < pdf_array_len(ctx, c); k++) n += (size_t)snprintf(out + n, cap - n, "%d,", pdf_to_num(ctx, pdf_array_get(ctx, c, k))); }
        else if (c) snprintf(out, cap, "%d,", pdf_to_num(ctx, c));
        else snprintf(out, cap, "none");
    }
    fz_catch(ctx) snprintf(out, cap, "error");
}

/* The object number of the first Meok form XObject in the page's resources, 0 if none. */
static int form_num(mk_session *s, int i)
{
    fz_context *ctx = s->ctx;
    int num = 0, k;
    fz_try(ctx) {
        pdf_obj *xo = pdf_dict_getp(ctx, pdf_lookup_page_obj(ctx, s->pdf, i), "Resources/XObject");
        for (k = 0; k < pdf_dict_len(ctx, xo); k++)
            if (strncmp(pdf_to_name(ctx, pdf_dict_get_key(ctx, xo, k)), "MkS", 3) == 0) { num = pdf_to_num(ctx, pdf_dict_get_val(ctx, xo, k)); break; }
    }
    fz_catch(ctx) num = -1;
    return num;
}

static int find_count(mk_session *s, const char *needle)
{
    struct mk_hit *hits = (struct mk_hit *)calloc(64, sizeof *hits);
    int n = 0;
    mk_status st;
    if (!hits) return -1;
    st = mk_text_find(s, needle, 0, 0, hits, 64, &n, NULL);
    mk_text_hits_free(hits, n);
    free(hits);
    return st == MK_OK ? n : -1;
}

/* The listed stamps as a parsed JSON array (caller frees with mk_jv_free). */
static mk_jv *listed(mk_test *t, mk_session *s)
{
    mk_json_out j;
    mk_jv *v;
    char err[100];
    mk_json_init(&j);
    MK_CHECK_INT(t, mk_stamp_list(s, &j), MK_OK);
    v = mk_json_parse(mk_json_cstr(&j), strlen(mk_json_cstr(&j)), err, sizeof err);
    MK_CHECK(t, v != NULL);
    mk_json_free(&j);
    return v;
}

static void scratch_file(char *path, size_t cap)
{
    snprintf(path, cap, "%s\\meok-selftest-stamp-%u-%u.pdf", mk_os_temp_dir(), mk_os_pid(), (unsigned)mk_os_now_ms());
}

/* ------------------------------------------------------------------ engine tests */

static void t_apply_share_undo(mk_test *t)
{
    mk_session *s = open_doc(t, 0);
    mk_stamp st;
    mk_stamp_result r;
    char before[3][64], after[64], id[16];
    mk_jv *v;
    int i;
    if (!s) return;
    for (i = 0; i < 3; i++) contents_sig(s, i, before[i], sizeof before[i]);
    mk_stamp_init(&st, MK_STAMP_WATERMARK);
    snprintf(st.text, sizeof st.text, "CONFIDENTIAL");
    MK_CHECK_INT(t, mk_stamp_apply_ex(s, &st, NULL, &r), MK_OK);
    MK_CHECK_STR(t, r.id, "S1");
    MK_CHECK_INT(t, r.pages, 3);
    MK_CHECK_INT(t, r.xobjects, 2);                                         /* pages 1 and 2 have the same size: one form; page 3 another */
    MK_CHECK_INT(t, r.fonts, 1);
    MK_CHECK_INT(t, r.streams, 3);
    MK_CHECK(t, form_num(s, 0) > 0 && form_num(s, 0) == form_num(s, 1) && form_num(s, 2) != form_num(s, 0));
    MK_CHECK_INT(t, mk_can_undo(s), 1);
    MK_CHECK_STR(t, mk_undo_title(s), "stamp.apply");
    MK_CHECK_INT(t, find_count(s, "CONFIDENTIAL"), 3);                     /* the stamp is text, found by the text index on every page */
    MK_CHECK_INT(t, find_count(s, "OTHER"), 0);
    v = listed(t, s);
    if (v) {
        const mk_jv *e = mk_jv_at(v, 0);
        MK_CHECK_INT(t, (int)mk_jv_size(v), 1);
        MK_CHECK_STR(t, mk_jv_str(mk_jv_get(e, "id")), "S1");
        MK_CHECK_STR(t, mk_jv_str(mk_jv_get(e, "kind")), "watermark");
        MK_CHECK_STR(t, mk_jv_str(mk_jv_get(e, "text")), "CONFIDENTIAL");
        MK_CHECK_INT(t, (int)mk_jv_num(mk_jv_get(e, "page_count")), 3);
        MK_CHECK_INT(t, (int)mk_jv_num(mk_jv_get(e, "xobjects")), 2);
        mk_jv_free(v);
    }
    contents_sig(s, 0, after, sizeof after);
    MK_CHECK(t, strcmp(after, before[0]) != 0);

    /* undo: no stamp, the original content streams exactly; redo: back */
    MK_CHECK_INT(t, mk_undo(s), MK_OK);
    v = listed(t, s);
    if (v) { MK_CHECK_INT(t, (int)mk_jv_size(v), 0); mk_jv_free(v); }
    for (i = 0; i < 3; i++) { contents_sig(s, i, after, sizeof after); MK_CHECK_STR(t, after, before[i]); }
    MK_CHECK_INT(t, find_count(s, "CONFIDENTIAL"), 0);
    MK_CHECK_INT(t, mk_redo(s), MK_OK);
    MK_CHECK_INT(t, find_count(s, "CONFIDENTIAL"), 3);
    MK_CHECK_INT(t, mk_undo(s), MK_OK);

    /* apply again after an undo: MuPDF's font cache must not hand out the font object that the undo took away */
    snprintf(st.text, sizeof st.text, "DRAFT");
    MK_CHECK_INT(t, mk_stamp_apply(s, &st, id, sizeof id), MK_OK);
    MK_CHECK_STR(t, id, "S1");
    MK_CHECK_INT(t, find_count(s, "DRAFT"), 3);
    {
        char path[1100];
        mk_session *s2 = NULL;
        mk_save_opts o;
        mk_oserr e;
        unsigned char *img = NULL;
        size_t len = 0;
        scratch_file(path, sizeof path);
        mk_save_opts_init(&o);
        MK_CHECK_INT(t, mk_save(s, path, &o, NULL, NULL), MK_OK);
        if (mk_os_read_all(path, MK_MAX_FILE, &img, &len, &e) == 0) {
            MK_CHECK(t, len < 40000);                                       /* the font is subset, the ToUnicode map trimmed: a few KB, not 7.5 MB */
            free(img);
        }
        MK_CHECK_INT(t, mk_open(path, NULL, &s2), MK_OK);
        if (s2) { MK_CHECK_INT(t, find_count(s2, "DRAFT"), 3); mk_close(s2); }
        mk_os_delete(path);
    }
    mk_close(s);
}

static void t_remove_foreign(mk_test *t)
{
    mk_session *s = open_doc(t, 1);
    mk_stamp st;
    char before[3][64], after[64], id[16];
    mk_jv *v;
    int i;
    if (!s) return;
    for (i = 0; i < 3; i++) contents_sig(s, i, before[i], sizeof before[i]);
    MK_CHECK_INT(t, find_count(s, "OTHER"), 3);                              /* another producer's watermark, in two streams per page */
    mk_stamp_init(&st, MK_STAMP_WATERMARK);
    snprintf(st.text, sizeof st.text, "DRAFT");
    st.under = 1;
    MK_CHECK_INT(t, mk_stamp_apply(s, &st, id, sizeof id), MK_OK);
    mk_stamp_init(&st, MK_STAMP_FOOTER);
    snprintf(st.text, sizeof st.text, "Page {page}");
    MK_CHECK_INT(t, mk_stamp_apply(s, &st, id, sizeof id), MK_OK);
    MK_CHECK_STR(t, id, "S2");
    v = listed(t, s);
    if (v) { MK_CHECK_INT(t, (int)mk_jv_size(v), 2); mk_jv_free(v); }
    MK_CHECK_INT(t, find_count(s, "OTHER"), 3);
    MK_CHECK_INT(t, find_count(s, "Page 2"), 1);
    MK_CHECK_INT(t, mk_stamp_remove(s, "S1"), MK_OK);                        /* only the first one */
    v = listed(t, s);
    if (v) { MK_CHECK_INT(t, (int)mk_jv_size(v), 1); MK_CHECK_STR(t, mk_jv_str(mk_jv_get(mk_jv_at(v, 0), "id")), "S2"); mk_jv_free(v); }
    MK_CHECK_INT(t, find_count(s, "DRAFT"), 0);
    MK_CHECK_INT(t, find_count(s, "Page 3"), 1);
    MK_CHECK_INT(t, mk_stamp_remove(s, "S1"), MK_E_ARG);                    /* already gone */
    MK_CHECK(t, strncmp(mk_last_error(s), "STAMP_NOT_FOUND: ", 17) == 0);
    MK_CHECK_INT(t, mk_stamp_remove(s, "*"), MK_OK);                         /* everything of Meok's */
    v = listed(t, s);
    if (v) { MK_CHECK_INT(t, (int)mk_jv_size(v), 0); mk_jv_free(v); }
    for (i = 0; i < 3; i++) { contents_sig(s, i, after, sizeof after); MK_CHECK_STR(t, after, before[i]); }   /* the other producer's two streams, untouched */
    MK_CHECK_INT(t, find_count(s, "OTHER"), 3);
    MK_CHECK_INT(t, form_num(s, 0), 0);
    MK_CHECK_INT(t, mk_stamp_remove(s, "*"), MK_E_ARG);
    mk_close(s);
}

static void t_errors(mk_test *t)
{
    mk_session *s = open_doc(t, 0);
    mk_stamp st;
    char id[16], before[64], after[64];
    if (!s) return;
    contents_sig(s, 0, before, sizeof before);
    mk_stamp_init(&st, MK_STAMP_WATERMARK);
    snprintf(st.text, sizeof st.text, "X");
    snprintf(st.font_family, sizeof st.font_family, "No Such Family 9");
    MK_CHECK_INT(t, mk_stamp_apply(s, &st, id, sizeof id), MK_E_ARG);
    MK_CHECK(t, strncmp(mk_last_error(s), "FONT_NOT_FOUND: ", 16) == 0);
    st.font_family[0] = '\0';
    snprintf(st.text, sizeof st.text, "A\xee\x80\x80Z");                     /* U+E000, private use: no font has it */
    MK_CHECK_INT(t, mk_stamp_apply(s, &st, id, sizeof id), MK_E_ARG);
    MK_CHECK(t, strncmp(mk_last_error(s), "GLYPH_MISSING: ", 15) == 0);
    snprintf(st.text, sizeof st.text, "X");
    st.opacity = 0;
    MK_CHECK_INT(t, mk_stamp_apply(s, &st, id, sizeof id), MK_E_ARG);
    st.opacity = 0.5f;
    snprintf(st.page_range, sizeof st.page_range, "4");
    MK_CHECK_INT(t, mk_stamp_apply(s, &st, id, sizeof id), MK_E_ARG);
    MK_CHECK(t, strncmp(mk_last_error(s), "PAGE_RANGE: ", 12) == 0);
    st.page_range[0] = '\0';
    st.skip_first = 3;
    MK_CHECK_INT(t, mk_stamp_apply(s, &st, id, sizeof id), MK_E_ARG);
    MK_CHECK(t, strncmp(mk_last_error(s), "STAMP_NO_PAGES: ", 16) == 0);
    st.skip_first = 0;
    st.text[0] = '\0';
    MK_CHECK_INT(t, mk_stamp_apply(s, &st, id, sizeof id), MK_E_ARG);
    mk_stamp_init(&st, MK_STAMP_IMAGE);
    snprintf(st.image_path, sizeof st.image_path, "C:\\no\\such\\logo.png");
    MK_CHECK_INT(t, mk_stamp_apply(s, &st, id, sizeof id), MK_E_IO);
    /* every refusal left the document and the undo list as they were */
    MK_CHECK_INT(t, mk_can_undo(s), 0);
    MK_CHECK_INT(t, mk_is_dirty(s), 0);
    contents_sig(s, 0, after, sizeof after);
    MK_CHECK_STR(t, after, before);
    mk_close(s);
}

const mk_test_case mk_tests_stamp[] = {
    { "stamp.maths", t_maths },
    { "stamp.select", t_select },
    { "stamp.tokens", t_tokens },
    { "stamp.apply.share_undo", t_apply_share_undo },
    { "stamp.remove.foreign", t_remove_foreign },
    { "stamp.errors", t_errors },
    { NULL, NULL }
};
