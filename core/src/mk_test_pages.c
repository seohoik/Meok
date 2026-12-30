/* mk_test_pages.c: in-process tests of the page operations (suite "pages", WP-1.9, design 8.1 layer L1).
 * Documents are built in memory; files go to a scratch folder under %TEMP% and are removed again.
 * The page of a test document carries its token as a comment in the content stream ("% PG-0003"), so a test can tell which
 * original page sits where without rendering. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_priv.h"

/* n pages of 200 x 100 pt; page i carries token first + i; optional /PageLabels (pages 1 and 2 roman, then decimal from 1). */
static size_t build_pdf(char *buf, size_t cap, int pages, int first, int labels)
{
    size_t n = 0, xref;
    size_t *off = (size_t *)calloc((size_t)pages * 2 + 4, sizeof *off);
    int i;
    n += (size_t)snprintf(buf + n, cap - n, "%%PDF-1.4\n");
    off[1] = n;
    n += (size_t)snprintf(buf + n, cap - n, "1 0 obj\n<< /Type /Catalog /Pages 2 0 R %s>>\nendobj\n",
                          labels ? "/PageLabels << /Nums [0 << /S /r >> 2 << /S /D >>] >> " : "");
    off[2] = n;
    n += (size_t)snprintf(buf + n, cap - n, "2 0 obj\n<< /Type /Pages /Count %d /Kids [", pages);
    for (i = 0; i < pages; i++) n += (size_t)snprintf(buf + n, cap - n, "%d 0 R ", 3 + 2 * i);
    n += (size_t)snprintf(buf + n, cap - n, "] >>\nendobj\n");
    for (i = 0; i < pages; i++) {
        char content[96];
        int len = snprintf(content, sizeof content, "%% PG-%04d\n0 0 1 rg 10 10 80 40 re f", first + i);
        off[3 + 2 * i] = n;
        n += (size_t)snprintf(buf + n, cap - n, "%d 0 obj\n<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 100] /Contents %d 0 R >>\nendobj\n", 3 + 2 * i, 4 + 2 * i);
        off[4 + 2 * i] = n;
        n += (size_t)snprintf(buf + n, cap - n, "%d 0 obj\n<< /Length %d >>\nstream\n%s\nendstream\nendobj\n", 4 + 2 * i, len, content);
    }
    xref = n;
    n += (size_t)snprintf(buf + n, cap - n, "xref\n0 %d\n0000000000 65535 f \n", 3 + 2 * pages);
    for (i = 1; i < 3 + 2 * pages; i++) n += (size_t)snprintf(buf + n, cap - n, "%010lu 00000 n \n", (unsigned long)off[i]);
    n += (size_t)snprintf(buf + n, cap - n, "trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%lu\n%%%%EOF\n", 3 + 2 * pages, (unsigned long)xref);
    free(off);
    return n;
}

static mk_session *open_doc(mk_test *t, int pages, int first, int labels)
{
    static char pdf[16384];
    size_t n = build_pdf(pdf, sizeof pdf, pages, first, labels);
    mk_session *s = NULL;
    mk_status st = mk_open_memory(pdf, n, NULL, NULL, &s);
    MK_CHECK_INT(t, st, MK_OK);
    return s;
}

/* A file from the bodies of its objects 1 .. n ("<< ... >>"); object 1 is the catalog. */
static size_t build_objs(char *buf, size_t cap, const char *const *obj, int n)
{
    size_t len = 0, off[40], xref;
    int i;
    len += (size_t)snprintf(buf + len, cap - len, "%%PDF-1.4\n");
    for (i = 1; i <= n; i++) { off[i] = len; len += (size_t)snprintf(buf + len, cap - len, "%d 0 obj\n%s\nendobj\n", i, obj[i - 1]); }
    xref = len;
    len += (size_t)snprintf(buf + len, cap - len, "xref\n0 %d\n0000000000 65535 f \n", n + 1);
    for (i = 1; i <= n; i++) len += (size_t)snprintf(buf + len, cap - len, "%010lu 00000 n \n", (unsigned long)off[i]);
    len += (size_t)snprintf(buf + len, cap - len, "trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%lu\n%%%%EOF\n", n + 1, (unsigned long)xref);
    return len;
}

#define PG(c) "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 100] /Resources << >> /Contents " c " 0 R >>"

/* Three pages; the content of page 2 draws a picture that is not there: one content error, in the file as it came. */
static size_t build_faulty(char *buf, size_t cap)
{
    static const char *const o[] = { "<< /Type /Catalog /Pages 2 0 R >>", "<< /Type /Pages /Count 3 /Kids [3 0 R 5 0 R 7 0 R] >>",
        PG("4"), "<< /Length 28 >>\nstream\n% PG-0001\n10 10 80 40 re f \nendstream",
        PG("6"), "<< /Length 38 >>\nstream\n% PG-0002\n10 10 80 40 re f /Gone Do \nendstream",
        PG("8"), "<< /Length 28 >>\nstream\n% PG-0003\n10 10 80 40 re f \nendstream" };
    return build_objs(buf, cap, o, 8);
}

/* Three pages and two bookmarks, 9 and 10, that name each other as the next entry and as the first child: a circle in both directions. */
static size_t build_circle(char *buf, size_t cap)
{
    static const char *const o[] = { "<< /Type /Catalog /Pages 2 0 R /Outlines 11 0 R >>", "<< /Type /Pages /Count 3 /Kids [3 0 R 5 0 R 7 0 R] >>",
        PG("4"), "<< /Length 28 >>\nstream\n% PG-0001\n10 10 80 40 re f \nendstream",
        PG("6"), "<< /Length 28 >>\nstream\n% PG-0002\n10 10 80 40 re f \nendstream",
        PG("8"), "<< /Length 28 >>\nstream\n% PG-0003\n10 10 80 40 re f \nendstream",
        "<< /Title (call 010-1234-5678) /Parent 11 0 R /Dest [3 0 R /Fit] /Next 10 0 R /First 10 0 R /Last 10 0 R /Count 1 >>",
        "<< /Title (two) /Parent 11 0 R /Dest [5 0 R /Fit] /Next 9 0 R /First 9 0 R /Last 9 0 R /Count 1 >>",
        "<< /Type /Outlines /First 9 0 R /Last 10 0 R /Count 2 >>" };
    return build_objs(buf, cap, o, 11);
}

static void scratch(char *dir, size_t cap)
{
    snprintf(dir, cap, "%s\\meok-selftest-pages-%u-%u\\\xed\x8e\x98\xec\x9d\xb4\xec\xa7\x80", mk_os_temp_dir(), mk_os_pid(), (unsigned)mk_os_now_ms());   /* "페이지" */
    mk_os_make_dirs(dir, NULL);
}

static void rm_scratch(const char *dir, const char *const *names, int n)
{
    char p[2400], *cut;
    int i;
    for (i = 0; i < n; i++) { snprintf(p, sizeof p, "%s\\%s", dir, names[i]); mk_os_delete(p); }
    mk_os_rmdir(dir);
    snprintf(p, sizeof p, "%s", dir);
    cut = strrchr(p, '\\');
    if (cut) { *cut = '\0'; mk_os_rmdir(p); }
}

/* The token of page i (0-based) read from its content stream, -1 for a page without one (a blank page). */
static int token_of(mk_session *s, int i)
{
    fz_context *ctx = s->ctx;
    fz_buffer *b = NULL;
    int tok = -1;
    fz_var(b);
    fz_try(ctx) {
        pdf_obj *c = pdf_dict_get(ctx, pdf_lookup_page_obj(ctx, s->pdf, i), PDF_NAME(Contents));
        if (c) {
            const char *p;
            size_t len;
            b = pdf_load_stream(ctx, c);
            len = fz_buffer_storage(ctx, b, (unsigned char **)&p);
            for (; len > 5; p++, len--) if (memcmp(p, "PG-", 3) == 0) { tok = atoi(p + 3); break; }
        }
    }
    fz_always(ctx) fz_drop_buffer(ctx, b);
    fz_catch(ctx) tok = -2;
    return tok;
}

static int page_num(mk_session *s, int i) { return pdf_to_num(s->ctx, pdf_lookup_page_obj(s->ctx, s->pdf, i)); }
static int page_rotate(mk_session *s, int i) { return pdf_dict_get_int(s->ctx, pdf_lookup_page_obj(s->ctx, s->pdf, i), PDF_NAME(Rotate)); }

static const char *label_of(mk_session *s, int i, char *buf, size_t cap)
{
    buf[0] = '\0';
    fz_try(s->ctx) pdf_page_label(s->ctx, s->pdf, i, buf, cap);
    fz_catch(s->ctx) buf[0] = '\0';
    return buf;
}

static mk_plan_entry E(int src, int page, int rotate) { mk_plan_entry e; memset(&e, 0, sizeof e); e.src = src; e.page = page; e.rotate = rotate; return e; }

/* ------------------------------------------------------------------ tests */

static void t_label_ranges(mk_test *t)
{
    mk_label pg[8];
    mk_label_range r[8];
    int k;
    memset(pg, 0, sizeof pg);
    /* i, ii, 1, 2, 3 : three ranges */
    pg[0].style = 'r'; pg[0].number = 1;
    pg[1].style = 'r'; pg[1].number = 2;
    pg[2].style = 'D'; pg[2].number = 1;
    pg[3].style = 'D'; pg[3].number = 2;
    pg[4].style = 'D'; pg[4].number = 3;
    k = mk_label_ranges(pg, 5, r, 8);
    MK_CHECK_INT(t, k, 2);
    MK_CHECK_INT(t, r[0].first, 0);
    MK_CHECK_INT(t, r[0].label.style, 'r');
    MK_CHECK_INT(t, r[1].first, 2);
    MK_CHECK_INT(t, r[1].label.number, 1);
    /* a page moved: i, 1, ii: every page starts a range, numbers are kept */
    pg[0].style = 'r'; pg[0].number = 1;
    pg[1].style = 'D'; pg[1].number = 1;
    pg[2].style = 'r'; pg[2].number = 2;
    k = mk_label_ranges(pg, 3, r, 8);
    MK_CHECK_INT(t, k, 3);
    MK_CHECK_INT(t, r[2].label.number, 2);
    /* the same style but the number jumps: 1, 2, 5, 6 : two ranges, the second starts at 5 */
    pg[0].style = 'D'; pg[0].number = 1;
    pg[1].style = 'D'; pg[1].number = 2;
    pg[2].style = 'D'; pg[2].number = 5;
    pg[3].style = 'D'; pg[3].number = 6;
    k = mk_label_ranges(pg, 4, r, 8);
    MK_CHECK_INT(t, k, 2);
    MK_CHECK_INT(t, r[1].first, 2);
    MK_CHECK_INT(t, r[1].label.number, 5);
    /* a prefix change starts a range even when the numbers continue: A-1, A-2, B-3 */
    memset(pg, 0, sizeof pg);
    pg[0].style = 'D'; pg[0].number = 1; strcpy(pg[0].prefix, "A-");
    pg[1].style = 'D'; pg[1].number = 2; strcpy(pg[1].prefix, "A-");
    pg[2].style = 'D'; pg[2].number = 3; strcpy(pg[2].prefix, "B-");
    k = mk_label_ranges(pg, 3, r, 8);
    MK_CHECK_INT(t, k, 2);
    MK_CHECK_STR(t, r[1].label.prefix, "B-");
    /* no numbering (prefix only): the number is irrelevant, one range */
    memset(pg, 0, sizeof pg);
    strcpy(pg[0].prefix, "Cover"); pg[0].number = 7;
    strcpy(pg[1].prefix, "Cover"); pg[1].number = 99;
    k = mk_label_ranges(pg, 2, r, 8);
    MK_CHECK_INT(t, k, 1);
    /* capacity is honoured */
    memset(pg, 0, sizeof pg);
    pg[0].style = 'D'; pg[0].number = 1; pg[1].style = 'D'; pg[1].number = 9; pg[2].style = 'D'; pg[2].number = 20;
    MK_CHECK_INT(t, mk_label_ranges(pg, 3, r, 2), 2);
}

static void t_reorder_undo(mk_test *t)
{
    mk_session *s = open_doc(t, 5, 1, 1);
    mk_plan_entry plan[3];
    char b[32];
    if (!s) return;
    MK_CHECK_STR(t, label_of(s, 0, b, sizeof b), "i");
    plan[0] = E(0, 4, 0); plan[1] = E(0, 2, 0); plan[2] = E(0, 0, 0);          /* pages 5, 3, 1: a reorder that also deletes two */
    MK_CHECK_INT(t, mk_pages_apply(s, plan, 3, MK_PAGES_BM_KEEP, NULL), MK_OK);
    MK_CHECK_INT(t, mk_page_count(s), 3);
    MK_CHECK_INT(t, token_of(s, 0), 5);
    MK_CHECK_INT(t, token_of(s, 1), 3);
    MK_CHECK_INT(t, token_of(s, 2), 1);
    MK_CHECK_STR(t, label_of(s, 0, b, sizeof b), "3");                        /* labels follow their pages */
    MK_CHECK_STR(t, label_of(s, 1, b, sizeof b), "1");
    MK_CHECK_STR(t, label_of(s, 2, b, sizeof b), "i");
    MK_CHECK_INT(t, mk_can_undo(s), 1);                                        /* the whole operation is ONE undo step */
    MK_CHECK_STR(t, mk_undo_title(s), "pages.apply");
    MK_CHECK_INT(t, mk_is_dirty(s), 1);
    MK_CHECK_INT(t, mk_undo(s), MK_OK);
    MK_CHECK_INT(t, mk_can_undo(s), 0);
    MK_CHECK_INT(t, mk_page_count(s), 5);
    MK_CHECK_INT(t, token_of(s, 0), 1);
    MK_CHECK_INT(t, token_of(s, 4), 5);
    MK_CHECK_STR(t, label_of(s, 0, b, sizeof b), "i");
    MK_CHECK_STR(t, label_of(s, 4, b, sizeof b), "3");
    MK_CHECK_INT(t, mk_redo(s), MK_OK);
    MK_CHECK_INT(t, mk_page_count(s), 3);
    MK_CHECK_INT(t, token_of(s, 0), 5);
    mk_close(s);
}

static void t_two_steps(mk_test *t)
{
    mk_session *s = open_doc(t, 5, 1, 1);
    mk_plan_entry a[3], b[2];
    char lb[32];
    if (!s) return;
    a[0] = E(0, 4, 0); a[1] = E(0, 2, 0); a[2] = E(0, 0, 0);                   /* tokens 5, 3, 1 */
    b[0] = E(0, 2, 0); b[1] = E(0, 1, 0);                                      /* then 1, 3 */
    MK_CHECK_INT(t, mk_pages_apply(s, a, 3, MK_PAGES_BM_KEEP, NULL), MK_OK);
    MK_CHECK_INT(t, mk_pages_apply(s, b, 2, MK_PAGES_BM_KEEP, NULL), MK_OK);
    MK_CHECK_INT(t, mk_page_count(s), 2);
    MK_CHECK_INT(t, token_of(s, 0), 1);
    MK_CHECK_INT(t, token_of(s, 1), 3);
    MK_CHECK_STR(t, label_of(s, 0, lb, sizeof lb), "i");
    MK_CHECK_STR(t, label_of(s, 1, lb, sizeof lb), "1");
    MK_CHECK_INT(t, mk_undo(s), MK_OK);                                        /* one step back: the first result */
    MK_CHECK_INT(t, mk_page_count(s), 3);
    MK_CHECK_INT(t, token_of(s, 0), 5);
    MK_CHECK_STR(t, label_of(s, 0, lb, sizeof lb), "3");
    MK_CHECK_INT(t, mk_undo(s), MK_OK);                                        /* and the original */
    MK_CHECK_INT(t, mk_page_count(s), 5);
    MK_CHECK_INT(t, token_of(s, 3), 4);
    MK_CHECK_INT(t, mk_is_dirty(s), 0);
    MK_CHECK_INT(t, mk_redo(s), MK_OK);
    MK_CHECK_INT(t, mk_redo(s), MK_OK);
    MK_CHECK_INT(t, mk_page_count(s), 2);
    mk_close(s);
}

static void t_duplicate(mk_test *t)
{
    mk_session *s = open_doc(t, 3, 1, 0);
    mk_plan_entry plan[4];
    if (!s) return;
    plan[0] = E(0, 0, 0); plan[1] = E(0, 0, 90); plan[2] = E(0, 1, 0); plan[3] = E(0, 0, 0);   /* page 1 three times, the second one turned */
    MK_CHECK_INT(t, mk_pages_apply(s, plan, 4, MK_PAGES_BM_KEEP, NULL), MK_OK);
    MK_CHECK_INT(t, mk_page_count(s), 4);
    MK_CHECK_INT(t, token_of(s, 0), 1);
    MK_CHECK_INT(t, token_of(s, 1), 1);
    MK_CHECK_INT(t, token_of(s, 2), 2);
    MK_CHECK_INT(t, token_of(s, 3), 1);
    MK_CHECK(t, page_num(s, 0) != page_num(s, 1) && page_num(s, 0) != page_num(s, 3) && page_num(s, 1) != page_num(s, 3));   /* own page objects */
    MK_CHECK_INT(t, page_rotate(s, 0), 0);                                     /* turning one copy leaves the others */
    MK_CHECK_INT(t, page_rotate(s, 1), 90);
    MK_CHECK_INT(t, page_rotate(s, 3), 0);
    fz_try(s->ctx) {                                                           /* design 5.10 step 3: the content is shared */
        MK_CHECK_INT(t, pdf_to_num(s->ctx, pdf_dict_get(s->ctx, pdf_lookup_page_obj(s->ctx, s->pdf, 0), PDF_NAME(Contents))),
                        pdf_to_num(s->ctx, pdf_dict_get(s->ctx, pdf_lookup_page_obj(s->ctx, s->pdf, 1), PDF_NAME(Contents))));
    }
    fz_catch(s->ctx) MK_CHECK(t, 0);
    mk_close(s);
}

static void t_errors(mk_test *t)
{
    mk_session *s = open_doc(t, 3, 1, 0);
    mk_plan_entry plan[2];
    mk_session *x = NULL;
    int src = 0;
    if (!s) return;
    plan[0] = E(0, 3, 0);
    MK_CHECK_INT(t, mk_pages_apply(s, plan, 1, MK_PAGES_BM_KEEP, NULL), MK_E_ARG);
    MK_CHECK(t, strncmp(mk_last_error(s), "PAGE_RANGE: ", 12) == 0);
    plan[0] = E(1, 0, 0);
    MK_CHECK_INT(t, mk_pages_apply(s, plan, 1, MK_PAGES_BM_KEEP, NULL), MK_E_ARG);              /* source 1 was never attached */
    plan[0] = E(0, 0, 45);
    MK_CHECK_INT(t, mk_pages_apply(s, plan, 1, MK_PAGES_BM_KEEP, NULL), MK_E_ARG);
    MK_CHECK(t, strncmp(mk_last_error(s), "USAGE: ", 7) == 0);
    MK_CHECK_INT(t, mk_pages_apply(s, plan, 0, MK_PAGES_BM_KEEP, NULL), MK_E_ARG);              /* no pages at all */
    plan[0] = E(0, 0, 0); plan[1] = E(0, 1, 0);
    MK_CHECK_INT(t, mk_pages_apply(s, plan, 2, 7, NULL), MK_E_ARG);                            /* unknown flags */
    MK_CHECK_INT(t, mk_can_undo(s), 0);                                                         /* nothing was touched */
    MK_CHECK_INT(t, mk_page_count(s), 3);
    plan[0] = E(0, 0, 0); plan[1] = E(0, 1, 0);
    MK_CHECK_INT(t, mk_pages_apply(s, plan, 2, MK_PAGES_BM_KEEP, NULL), MK_OK);
    MK_CHECK_INT(t, mk_pages_attach(s, "C:\\no\\such\\folder\\x.pdf", NULL, &src), MK_E_IO);
    MK_CHECK(t, strncmp(mk_last_error(s), "FILE_NOT_FOUND: ", 16) == 0);
    (void)x;
    mk_close(s);
}

/* How many of the objects that the trailer leads to hold this text (a string, a name, or in the content of a stream) */
static int reach_count(mk_session *s, const char *text)
{
    fz_context *ctx = s->ctx;
    int len = pdf_xref_len(ctx, s->pdf), n = 0, k = 0, hits = 0, i;
    int *todo = (int *)calloc((size_t)len + 1, sizeof *todo);
    unsigned char *met = (unsigned char *)calloc((size_t)len + 1, 1);
    for (i = -1; i < n; i++) {
        pdf_obj *o = i < 0 ? pdf_keep_obj(ctx, pdf_trailer(ctx, s->pdf)) : pdf_load_object(ctx, s->pdf, todo[i]);
        size_t tl = 0;
        char *txt = pdf_sprint_obj(ctx, NULL, 0, &tl, o, 1, 0), *p;
        if (strstr(txt, text)) hits++;
        if (i >= 0 && pdf_obj_num_is_stream(ctx, s->pdf, todo[i])) {
            fz_buffer *b = pdf_load_stream_number(ctx, s->pdf, todo[i]);
            if (strstr(fz_string_from_buffer(ctx, b), text)) hits++;
            fz_drop_buffer(ctx, b);
        }
        for (p = strstr(txt, " 0 R"); p; p = strstr(p + 4, " 0 R")) {                    /* every reference in the object */
            char *d = p;
            while (d > txt && d[-1] >= '0' && d[-1] <= '9') d--;
            k = atoi(d);
            if (k > 0 && k < len && !met[k]) { met[k] = 1; todo[n++] = k; }
        }
        fz_free(ctx, txt);
        pdf_drop_obj(ctx, o);
    }
    free(todo); free(met);
    return hits;
}

/* 1.1: a page that is taken out leaves nothing that the file still leads to, and undo brings it back with all that led to it. Page 2 has a field, a signature value and a comment; page 1 has a
 * button, a named place and an entry of its own that lead to them. */
static void t_gone(mk_test *t)
{
    static const char *const o[] = { "<< /Type /Catalog /Pages 2 0 R /AcroForm << /Fields [9 0 R 10 0 R] >> /Names << /Dests << /Names [(a) [5 0 R /Fit] (b) [7 0 R /FitH 33]] >> >> >>",
        "<< /Type /Pages /Count 3 /Kids [3 0 R 5 0 R 7 0 R] >>",
        "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 100] /Resources << >> /Contents 4 0 R /Annots [9 0 R] /MkOwn [5 0 R 7 0 R] >>", "<< /Length 28 >>\nstream\n% PG-0001\n10 10 80 40 re f \nendstream",
        "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 100] /Resources << >> /Contents 6 0 R /Annots [10 0 R 11 0 R] >>", "<< /Length 28 >>\nstream\n% PG-0002\n% SECRET CONTENT \nendstream",
        "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 100] /Resources << >> /Contents 8 0 R /AA << /O << /S /GoTo /D [5 0 R /Fit] >> /C << /S /GoTo /D [3 0 R /FitH 44] >> >> >>",
        "<< /Length 28 >>\nstream\n% PG-0003\n10 10 80 40 re f \nendstream",
        "<< /Type /Annot /Subtype /Widget /FT /Btn /Ff 65536 /T (knob) /Rect [0 0 9 9] /A << /S /ResetForm /Fields [10 0 R] /Next [<< /S /GoTo /D [5 0 R /Fit] >> << /S /GoTo /D [7 0 R /FitH 55] >>] >> >>",
        "<< /Type /Annot /Subtype /Widget /FT /Sig /T (SECRET FIELD) /V << /Type /Sig /Name (SECRET SIGNER) >> /Rect [0 0 9 9] >>",
        "<< /Type /Annot /Subtype /Text /Contents (SECRET NOTE) /Rect [0 0 9 9] >>" };
    char buf[8192];
    mk_session *s = NULL;
    mk_plan_entry plan[2];
    int before, round;
    if (mk_open_memory(buf, build_objs(buf, sizeof buf, o, 11), NULL, NULL, &s) != MK_OK || !s) { MK_CHECK(t, 0); return; }
    before = reach_count(s, "SECRET");
    MK_CHECK_INT(t, before, 3);
    plan[0] = E(0, 0, 0);
    plan[1] = E(0, 2, 0);
    MK_CHECK_INT(t, mk_pages_apply(s, plan, 2, MK_PAGES_BM_KEEP, NULL), MK_OK);
    for (round = 0; round < 2; round++) {
        MK_CHECK_INT(t, mk_page_count(s), 2);
        MK_CHECK_INT(t, reach_count(s, "SECRET"), 0);
        MK_CHECK_INT(t, reach_count(s, "/FitH 33"), 1);                                          /* what leads to a page that stays is there */
        MK_CHECK_INT(t, reach_count(s, "/FitH 44"), 1);
        MK_CHECK_INT(t, reach_count(s, "/FitH 55"), 1);
        MK_CHECK_INT(t, reach_count(s, "(knob)"), 1);
        MK_CHECK_INT(t, mk_undo(s), MK_OK);
        MK_CHECK_INT(t, mk_page_count(s), 3);
        MK_CHECK_INT(t, reach_count(s, "SECRET"), before);
        MK_CHECK_INT(t, reach_count(s, "/ResetForm"), 1);
        MK_CHECK_INT(t, mk_redo(s), MK_OK);
    }
    mk_close(s);
}

/* 1.1: the layer of an added page is off in the window too, before the file is saved, and again after a step back and forth. */
static void t_layers(mk_test *t)
{
    static const char *const o[] = { "<< /Type /Catalog /Pages 2 0 R /OCProperties << /OCGs [5 0 R] /D << /OFF [5 0 R] >> >> >>", "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
        "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 100] /Resources << /Properties << /L 5 0 R >> >> /Contents 4 0 R >>", "<< /Length 25 >>\nstream\n/OC /L BDC % PG-0009\nEMC \nendstream",
        "<< /Type /OCG /Name (Draft) >>" };
    char dir[1024], other[1100], buf[8192];
    const char *const names[] = { "layer.pdf" };
    mk_session *s = open_doc(t, 2, 1, 0);
    mk_plan_entry plan[3];
    int src = 0, round;
    if (!s) return;
    scratch(dir, sizeof dir);
    snprintf(other, sizeof other, "%s\\layer.pdf", dir);
    MK_CHECK_INT(t, mk_os_write_file(other, buf, build_objs(buf, sizeof buf, o, 5), NULL), 0);
    MK_CHECK_INT(t, mk_pages_attach(s, other, NULL, &src), MK_OK);
    MK_CHECK_INT(t, pdf_count_layers(s->ctx, s->pdf), 0);                                         /* the engine has read the list of layers, as after a page was drawn */
    plan[0] = E(0, 0, 0); plan[1] = E(1, 0, 0); plan[2] = E(0, 1, 0);
    MK_CHECK_INT(t, mk_pages_apply(s, plan, 3, MK_PAGES_BM_KEEP, NULL), MK_OK);
    for (round = 0; round < 2; round++) {
        pdf_obj *g = pdf_dict_getp(s->ctx, pdf_lookup_page_obj(s->ctx, s->pdf, 1), "Resources/Properties/L");
        MK_CHECK_INT(t, pdf_is_ocg_hidden(s->ctx, s->pdf, NULL, "View", g), 1);
        MK_CHECK_INT(t, mk_undo(s), MK_OK);
        MK_CHECK_INT(t, pdf_count_layers(s->ctx, s->pdf), 0);
        MK_CHECK_INT(t, mk_redo(s), MK_OK);
    }
    mk_close(s);
    rm_scratch(dir, names, 1);
}

static void t_blank_foreign_extract(mk_test *t)
{
    char dir[1024], other[1100], target[1100], img[16384];
    const char *const names[] = { "other.pdf", "part.pdf" };
    mk_session *s = open_doc(t, 3, 1, 0), *r = NULL;
    mk_plan_entry plan[4];
    mk_save_opts so;
    mk_rect box;
    int src = 0, pages[2];
    size_t n;
    mk_status st;
    if (!s) return;
    scratch(dir, sizeof dir);
    snprintf(other, sizeof other, "%s\\other.pdf", dir);
    snprintf(target, sizeof target, "%s\\part.pdf", dir);
    n = build_pdf(img, sizeof img, 3, 101, 0);
    MK_CHECK_INT(t, mk_os_write_file(other, img, n, NULL), 0);
    MK_CHECK_INT(t, mk_pages_attach(s, other, NULL, &src), MK_OK);
    MK_CHECK_INT(t, src, 1);
    MK_CHECK_INT(t, mk_pages_source_pages(s, 1), 3);
    MK_CHECK_INT(t, mk_pages_source_pages(s, 2), 0);
    plan[0] = E(0, 0, 0);
    memset(&plan[1], 0, sizeof plan[1]); plan[1].blank = 1;
    plan[2] = E(1, 2, 90);
    plan[3] = E(0, 1, 0);
    MK_CHECK_INT(t, mk_pages_apply(s, plan, 4, MK_PAGES_BM_KEEP, NULL), MK_OK);
    MK_CHECK_INT(t, mk_page_count(s), 4);
    MK_CHECK_INT(t, token_of(s, 0), 1);
    MK_CHECK_INT(t, token_of(s, 1), -1);                                       /* blank */
    MK_CHECK_INT(t, token_of(s, 2), 103);                                      /* grafted from the other file */
    MK_CHECK_INT(t, token_of(s, 3), 2);
    MK_CHECK_INT(t, page_rotate(s, 2), 90);
    MK_CHECK_INT(t, mk_page_box(s, 1, &box), MK_OK);
    MK_CHECK(t, box.x1 - box.x0 == 200 && box.y1 - box.y0 == 100);             /* the blank page took its neighbour's size */
    MK_CHECK_INT(t, mk_can_undo(s), 1);

    /* extract works from the current (unsaved) state and leaves the session alone */
    pages[0] = 2; pages[1] = 0;
    mk_save_opts_init(&so);
    st = mk_pages_extract(s, pages, 2, target, &so);
    MK_CHECK_INT(t, st, MK_OK);
    if (st != MK_OK) MK_CHECK_STR(t, mk_last_error(s), "(no error)");
    MK_CHECK_INT(t, mk_page_count(s), 4);
    MK_CHECK_INT(t, mk_can_undo(s), 1);
    MK_CHECK_INT(t, mk_is_dirty(s), 1);
    MK_CHECK_INT(t, mk_open(target, NULL, &r), MK_OK);
    if (r) {
        MK_CHECK_INT(t, mk_page_count(r), 2);
        MK_CHECK_INT(t, token_of(r, 0), 103);
        MK_CHECK_INT(t, token_of(r, 1), 1);
        MK_CHECK_INT(t, r->repaired, 0);
        mk_close(r);
    }
    MK_CHECK_INT(t, mk_pages_extract(s, pages, 2, target, &so), MK_E_ARG);    /* the target exists and no consent was given */
    MK_CHECK(t, strncmp(mk_last_error(s), "TARGET_EXISTS: ", 15) == 0);
    pages[0] = 4;
    MK_CHECK_INT(t, mk_pages_extract(s, pages, 1, target, &so), MK_E_ARG);
    MK_CHECK(t, strncmp(mk_last_error(s), "PAGE_RANGE: ", 12) == 0);
    mk_close(s);
    rm_scratch(dir, names, 2);
}

/* 1.1: what the organiser shows is written to another file: pages of another document and of a picture, a blank one, turned ones, one page twice. The document stays as it is. */
static void t_extract_plan(mk_test *t)
{
    char dir[1024], other[1100], pic[1100], target[1100], img[16384];
    const char *const names[] = { "other.pdf", "pic.ppm", "part.pdf" };
    const char ppm[] = "P6\n2 2\n255\nabcdefghijkl";
    mk_session *s = open_doc(t, 3, 1, 0), *r = NULL;
    mk_plan_entry plan[5];
    mk_save_opts so;
    int a = 0, b = 0;
    size_t n;
    if (!s) return;
    scratch(dir, sizeof dir);
    snprintf(other, sizeof other, "%s\\other.pdf", dir);
    snprintf(pic, sizeof pic, "%s\\pic.ppm", dir);
    snprintf(target, sizeof target, "%s\\part.pdf", dir);
    n = build_pdf(img, sizeof img, 3, 101, 0);
    MK_CHECK_INT(t, mk_os_write_file(other, img, n, NULL), 0);
    MK_CHECK_INT(t, mk_os_write_file(pic, ppm, sizeof ppm - 1, NULL), 0);
    MK_CHECK_INT(t, mk_pages_attach(s, other, NULL, &a), MK_OK);
    MK_CHECK_INT(t, mk_pages_attach(s, pic, NULL, &b), MK_OK);
    plan[0] = E(b, 0, 0); plan[1] = E(a, 1, 90); memset(&plan[2], 0, sizeof plan[2]); plan[2].blank = 1; plan[3] = E(0, 2, 0); plan[4] = E(0, 2, 180);
    mk_save_opts_init(&so);
    MK_CHECK_INT(t, mk_pages_extract_plan(s, plan, 5, target, &so, NULL), MK_OK);
    MK_CHECK_INT(t, mk_page_count(s), 3);
    MK_CHECK_INT(t, mk_can_undo(s), 0);
    MK_CHECK_INT(t, mk_pages_source_pages(s, a), 3);
    MK_CHECK_INT(t, mk_open(target, NULL, &r), MK_OK);
    if (r) {
        MK_CHECK_INT(t, mk_page_count(r), 5);
        MK_CHECK_INT(t, token_of(r, 0), -1);
        MK_CHECK_INT(t, token_of(r, 1), 102); MK_CHECK_INT(t, page_rotate(r, 1), 90);
        MK_CHECK_INT(t, token_of(r, 2), -1);
        MK_CHECK_INT(t, token_of(r, 3), 3); MK_CHECK_INT(t, page_rotate(r, 3), 0);
        MK_CHECK_INT(t, token_of(r, 4), 3); MK_CHECK_INT(t, page_rotate(r, 4), 180);
        MK_CHECK_INT(t, r->repaired, 0);
        mk_close(r);
    }
    plan[1].page = 3;
    so.allow_overwrite = 1;
    MK_CHECK_INT(t, mk_pages_extract_plan(s, plan, 5, target, &so, NULL), MK_E_ARG);
    plan[1].src = 3;
    MK_CHECK_INT(t, mk_pages_extract_plan(s, plan, 5, target, &so, NULL), MK_E_ARG);
    MK_CHECK(t, strncmp(mk_last_error(s), "PAGE_RANGE: ", 12) == 0);
    mk_close(s);
    rm_scratch(dir, names, 3);
}

static void t_attach_not_pdf(mk_test *t)
{
    char dir[1024], f[1100];
    const char *const names[] = { "notes.txt" };
    mk_session *s = open_doc(t, 2, 1, 0);
    int src = 0;
    if (!s) return;
    scratch(dir, sizeof dir);
    snprintf(f, sizeof f, "%s\\notes.txt", dir);
    MK_CHECK_INT(t, mk_os_write_file(f, "plain text, no picture", 22, NULL), 0);
    MK_CHECK_INT(t, mk_pages_attach(s, f, NULL, &src), MK_E_FORMAT);
    MK_CHECK(t, strncmp(mk_last_error(s), "NOT_PDF: ", 9) == 0);
    MK_CHECK_INT(t, mk_pages_source_pages(s, 1), 0);
    mk_close(s);
    rm_scratch(dir, names, 1);
}

/* WP-1.19: what the organiser reads before anything is applied: the box and a display list of a page of an attached file (and of the document itself as
 * source 0), errors for a source or page that does not exist, and detaching every source without touching the document or its journal. */
static void t_source_read_detach(mk_test *t)
{
    char dir[1024], other[1100], img[16384];
    const char *const names[] = { "other.pdf" };
    mk_session *s = open_doc(t, 2, 1, 0);
    mk_rect box;
    void *dl = NULL;
    int src = 0;
    size_t n;
    if (!s) return;
    scratch(dir, sizeof dir);
    snprintf(other, sizeof other, "%s\\other.pdf", dir);
    n = build_pdf(img, sizeof img, 3, 101, 0);
    MK_CHECK_INT(t, mk_os_write_file(other, img, n, NULL), 0);
    MK_CHECK_INT(t, mk_pages_attach(s, other, NULL, &src), MK_OK);
    MK_CHECK_INT(t, mk_pages_source_box(s, 0, 1, &box), MK_OK);                         /* source 0 is the document itself */
    MK_CHECK(t, box.x1 - box.x0 == 200 && box.y1 - box.y0 == 100);
    MK_CHECK_INT(t, mk_pages_source_box(s, 1, 2, &box), MK_OK);
    MK_CHECK(t, box.x1 - box.x0 == 200 && box.y1 - box.y0 == 100);
    MK_CHECK_INT(t, mk_pages_source_display_list(s, 1, 2, &dl), MK_OK);
    MK_CHECK(t, dl != NULL);
    if (dl) mk_display_list_free(s, dl);
    dl = NULL;
    MK_CHECK_INT(t, mk_pages_source_display_list(s, 0, 1, &dl), MK_OK);
    MK_CHECK(t, dl != NULL);
    if (dl) mk_display_list_free(s, dl);
    dl = NULL;
    MK_CHECK_INT(t, mk_pages_source_display_list(s, 1, 3, &dl), MK_E_ARG);              /* the source has pages 0..2 */
    MK_CHECK(t, dl == NULL && strncmp(mk_last_error(s), "PAGE_RANGE: ", 12) == 0);
    MK_CHECK_INT(t, mk_pages_source_box(s, 2, 0, &box), MK_E_ARG);                      /* no second source */
    MK_CHECK_INT(t, mk_pages_source_box(s, 0, 2, &box), MK_E_ARG);                      /* the document has pages 0..1 */
    MK_CHECK_INT(t, mk_is_dirty(s), 0);                                                 /* reading changed nothing */
    mk_pages_detach_all(s);
    MK_CHECK_INT(t, mk_pages_source_pages(s, 1), 0);
    MK_CHECK_INT(t, mk_pages_source_box(s, 1, 0, &box), MK_E_ARG);
    MK_CHECK_INT(t, mk_page_count(s), 2);
    MK_CHECK_INT(t, mk_pages_source_box(s, 0, 1, &box), MK_OK);                         /* the document is still there */
    MK_CHECK_INT(t, mk_pages_attach(s, other, NULL, &src), MK_OK);                      /* and a source can be added again, as number 1 */
    MK_CHECK_INT(t, src, 1);
    mk_close(s);
    rm_scratch(dir, names, 1);
}

/* 1.0.1: bookmarks that lead back to themselves. Every page operation read them an exponential number of times and never came back. */
static int bookmarks(mk_session *s)                                  /* entries of the outline, each once; -1 when it is not a tree */
{
    pdf_obj *stack[16], *it = pdf_dict_getl(s->ctx, pdf_trailer(s->ctx, s->pdf), PDF_NAME(Root), PDF_NAME(Outlines), PDF_NAME(First), NULL);
    int depth = 0, n = 0;
    while (it) {
        pdf_obj *kid = pdf_dict_get(s->ctx, it, PDF_NAME(First));
        if (++n > 100) return -1;
        if (kid && depth < 16) { stack[depth++] = it; it = kid; continue; }
        while (it && !pdf_dict_get(s->ctx, it, PDF_NAME(Next))) it = depth > 0 ? stack[--depth] : NULL;
        if (it) it = pdf_dict_get(s->ctx, it, PDF_NAME(Next));
    }
    return n;
}

static void t_circle(mk_test *t)
{
    char dir[1024], other[1100], part[1100], out[1100], img[16384];
    const char *const names[] = { "other.pdf", "part.pdf", "out.pdf" };
    size_t n = build_circle(img, sizeof img);
    mk_session *s = NULL, *r = NULL;
    mk_plan_entry plan[3];
    mk_save_opts so;
    int starts[8], page = 0, src = 0;
    MK_CHECK_INT(t, mk_open_memory(img, n, NULL, NULL, &s), MK_OK);
    if (!s) return;
    scratch(dir, sizeof dir);
    snprintf(other, sizeof other, "%s\\other.pdf", dir); snprintf(part, sizeof part, "%s\\part.pdf", dir); snprintf(out, sizeof out, "%s\\out.pdf", dir);
    MK_CHECK_INT(t, mk_os_write_file(other, img, n, NULL), 0);
    mk_save_opts_init(&so);

    MK_CHECK_INT(t, mk_pages_outline_starts(s, 1, starts, 8), 2);          /* the split at the bookmarks */
    MK_CHECK_INT(t, mk_pages_extract(s, &page, 1, part, &so), MK_OK);
    plan[0] = E(0, 2, 0); plan[1] = E(0, 0, 0); plan[2] = E(0, 1, 0);        /* move a page */
    MK_CHECK_INT(t, mk_pages_apply(s, plan, 3, MK_PAGES_BM_KEEP, NULL), MK_OK);
    MK_CHECK_INT(t, bookmarks(s), 2);                                       /* each entry once, and a tree again */
    MK_CHECK_INT(t, mk_pages_attach(s, other, NULL, &src), MK_OK);          /* a merge with a file that has the same fault */
    plan[2] = E(1, 0, 0);
    MK_CHECK_INT(t, mk_pages_apply(s, plan, 3, MK_PAGES_BM_BYFILE, NULL), MK_OK);
    MK_CHECK_INT(t, mk_save(s, out, &so, NULL, NULL), MK_OK);
    MK_CHECK_INT(t, mk_open(out, NULL, &r), MK_OK);
    if (r) { MK_CHECK_INT(t, bookmarks(r) >= 3, 1); mk_close(r); }
    mk_close(s);
    rm_scratch(dir, names, 3);
}

/* The two other places that read the bookmarks: the search for personal data (each title once) and the clean-up that removes the ones with a hit. */
static void t_circle_scan(mk_test *t)
{
    char img[16384];
    size_t n = build_circle(img, sizeof img);
    mk_session *s = NULL;
    mk_pii_opts po;
    mk_sanitize_opts so;
    mk_hit *h = NULL;
    mk_pii_info *x = NULL;
    mk_np_target *tg = NULL;
    int nh = 0, nt = 0, i, titles = 0;
    MK_CHECK_INT(t, mk_open_memory(img, n, NULL, NULL, &s), MK_OK);
    if (!s) return;
    mk_pii_opts_init(&po);
    po.types = 1u << MK_PII_PHONE;
    MK_CHECK_INT(t, mk_pii_scan_ex(s, &po, NULL, &h, &x, &nh, NULL, NULL), MK_OK);
    for (i = 0; i < nh; i++) if (strncmp(x[i].where, "outline:", 8) == 0) { titles++; h[i].checked = 1; }
    MK_CHECK_INT(t, titles, 1);
    MK_CHECK_INT(t, mk_np_targets_collect(h, x, nh, &tg, &nt), MK_OK);
    mk_sanitize_opts_init(&so, MK_SAN_HITS);
    so.targets = tg; so.n_targets = nt;
    so.bookmarks = MK_SAN_BM_HITS;
    MK_CHECK_INT(t, mk_sanitize(s, &so, NULL), MK_OK);
    MK_CHECK_INT(t, bookmarks(s), 1);
    free(tg);
    mk_pii_free(h, nh);
    free(x);
    mk_close(s);
}

/* 1.0.1: one page that had a content error when the file was opened stopped every save that looked at it. */
static void break_page(fz_context *ctx, mk_session *s, void *arg)           /* page *arg gets a content that draws two things that are not there */
{
    int page = *(int *)arg;
    pdf_obj *pg = pdf_lookup_page_obj(ctx, s->pdf, page);
    fz_buffer *b = fz_new_buffer_from_copied_data(ctx, (const unsigned char *)"/Gone Do /Lost Do ", 18);
    fz_try(ctx) pdf_dict_put_drop(ctx, pg, PDF_NAME(Contents), pdf_add_stream(ctx, s->pdf, b, NULL, 0));
    fz_always(ctx) fz_drop_buffer(ctx, b);
    fz_catch(ctx) fz_rethrow(ctx);
    mk_mark_changed(s, page);
}

/* Saves s to `out`: OK, and the report names page `where` (from 1) as the one that was kept as it was. */
static void expect_kept(mk_test *t, mk_session *s, const char *out, const char *where)
{
    mk_save_opts so;
    mk_json_out j;
    mk_status st;
    mk_save_opts_init(&so);
    so.allow_overwrite = 1;
    mk_json_init(&j);
    st = mk_save(s, out, &so, &j, NULL);
    MK_CHECK_INT(t, st, MK_OK);
    if (st != MK_OK) MK_CHECK_STR(t, mk_last_error(s), "(no error)");
    MK_CHECK(t, strstr(mk_json_cstr(&j), "CONTENT_ERRORS_KEPT") != NULL);
    if (!strstr(mk_json_cstr(&j), where)) MK_CHECK_STR(t, mk_json_cstr(&j), where);
    mk_json_free(&j);
}

static void t_old_fault(mk_test *t)
{
    char dir[1024], other[1100], out[1100], part[1100], img[16384];
    const char *const names[] = { "other.pdf", "out.pdf", "part.pdf" };
    size_t n = build_faulty(img, sizeof img), k;
    mk_session *s = NULL;
    mk_plan_entry plan[4];
    mk_save_opts so;
    int src = 0, page = 1;
    scratch(dir, sizeof dir);
    snprintf(other, sizeof other, "%s\\other.pdf", dir); snprintf(out, sizeof out, "%s\\out.pdf", dir); snprintf(part, sizeof part, "%s\\part.pdf", dir);
    MK_CHECK_INT(t, mk_os_write_file(other, img, n, NULL), 0);

    MK_CHECK_INT(t, mk_open_memory(img, n, NULL, NULL, &s), MK_OK);         /* another order; saved twice, the second time from the copy */
    if (!s) return;
    plan[0] = E(0, 2, 0); plan[1] = E(0, 0, 0); plan[2] = E(0, 1, 0);
    MK_CHECK_INT(t, mk_pages_apply(s, plan, 3, MK_PAGES_BM_KEEP, NULL), MK_OK);
    expect_kept(t, s, out, "\"content_error_pages\":[3]");
    MK_CHECK_INT(t, mk_pages_apply(s, plan, 3, MK_PAGES_BM_KEEP, NULL), MK_OK);
    expect_kept(t, s, out, "\"content_error_pages\":[1]");

    MK_CHECK_INT(t, mk_pages_apply(s, plan, 3, MK_PAGES_BM_KEEP, NULL), MK_OK);     /* undo: every page counts as changed */
    MK_CHECK_INT(t, mk_undo(s), MK_OK);
    expect_kept(t, s, out, "\"content_error_pages\":[1]");
    mk_mark_all_changed(s);
    page = 0;
    mk_save_opts_init(&so);
    MK_CHECK_INT(t, mk_pages_extract(s, &page, 1, part, &so), MK_OK);       /* the page alone, as a file of its own */

    plan[0] = E(0, 0, 0); plan[1] = E(0, 0, 0); plan[2] = E(0, 1, 0);       /* the page twice, then a copy of the copy */
    MK_CHECK_INT(t, mk_pages_apply(s, plan, 3, MK_PAGES_BM_KEEP, NULL), MK_OK);
    plan[0] = E(0, 1, 0); plan[1] = E(0, 1, 0); plan[2] = E(0, 2, 0);
    MK_CHECK_INT(t, mk_pages_apply(s, plan, 3, MK_PAGES_BM_KEEP, NULL), MK_OK);
    expect_kept(t, s, out, "\"content_error_pages\":[1,2]");
    mk_close(s);

    k = build_pdf(img, sizeof img, 2, 1, 0);                                 /* a sound file takes in the page of a file with the fault */
    s = NULL;
    MK_CHECK_INT(t, mk_open_memory(img, k, NULL, NULL, &s), MK_OK);
    if (s) {
        MK_CHECK_INT(t, mk_pages_attach(s, other, NULL, &src), MK_OK);
        plan[0] = E(0, 0, 0); plan[1] = E(1, 1, 0); plan[2] = E(0, 1, 0); memset(&plan[3], 0, sizeof plan[3]); plan[3].blank = 1;
        MK_CHECK_INT(t, mk_pages_apply(s, plan, 4, MK_PAGES_BM_KEEP, NULL), MK_OK);
        expect_kept(t, s, out, "\"content_error_pages\":[2]");
        mk_close(s);
    }
    rm_scratch(dir, names, 3);
}

/* What the check is for: an error that was not there before. */
static void t_new_fault(mk_test *t)
{
    char dir[1024], out[1100], other[1100], img[16384];
    const char *const names[] = { "out.pdf", "other.pdf" };
    size_t n = build_faulty(img, sizeof img);
    mk_session *s = NULL;
    mk_plan_entry plan[2];
    mk_save_opts so;
    int page, src = 0;
    scratch(dir, sizeof dir);
    snprintf(out, sizeof out, "%s\\out.pdf", dir); snprintf(other, sizeof other, "%s\\other.pdf", dir);
    mk_save_opts_init(&so);
    MK_CHECK_INT(t, mk_os_write_file(other, img, n, NULL), 0);
    for (page = 0; page < 2; page++) {                                        /* page 1 was sound; page 2 had one error and has two now */
        MK_CHECK_INT(t, mk_open_memory(img, n, NULL, NULL, &s), MK_OK);
        if (!s) break;
        MK_CHECK_INT(t, mk_run_op(s, "test.break", break_page, &page), MK_OK);
        MK_CHECK_INT(t, mk_save(s, out, &so, NULL, NULL), MK_E_VERIFY_FAILED);
        MK_CHECK(t, strncmp(mk_last_error(s), "VALIDATION_FAILED: ", 19) == 0);
        MK_CHECK_INT(t, mk_os_exists(out, NULL, NULL), 0);
        MK_CHECK_INT(t, mk_undo(s), MK_OK);                                   /* the session is as it was: undo, then the save goes through */
        MK_CHECK_INT(t, mk_save(s, out, &so, NULL, NULL), MK_OK);
        mk_os_delete(out);
        mk_close(s);
        s = NULL;
    }
    MK_CHECK_INT(t, mk_open(other, NULL, &s), MK_OK);                         /* the attached page is gone from the plan's reach: nothing vouches for its error any more */
    if (s) {
        MK_CHECK_INT(t, mk_pages_attach(s, other, NULL, &src), MK_OK);
        plan[0] = E(0, 0, 0); plan[1] = E(1, 1, 0);
        MK_CHECK_INT(t, mk_pages_apply(s, plan, 2, MK_PAGES_BM_KEEP, NULL), MK_OK);
        mk_pages_detach_all(s);
        MK_CHECK_INT(t, mk_save(s, out, &so, NULL, NULL), MK_E_VERIFY_FAILED);
        mk_close(s);
    }
    rm_scratch(dir, names, 2);
}

/* 1.0.1: a save that was refused after the copy was written (the file is locked, a check says no) left the document with other object numbers than its undo history: undo said "done" and
 * changed nothing. The organiser undoes its page changes after a refused save, the review panel after a refused redaction. */
static void t_refused_undo(mk_test *t)
{
    char dir[1024], out[1100], rec[1100], img[16384];
    const char *const names[] = { "out.pdf", "doc.pdf" };
    size_t n = build_pdf(img, sizeof img, 3, 1, 0);
    mk_session *s = NULL;
    mk_save_opts so;
    mk_plan_entry plan[2];
    mk_recovery_info info;
    int page = 0, num0, round;
    scratch(dir, sizeof dir);
    snprintf(out, sizeof out, "%s\\out.pdf", dir);
    snprintf(rec, sizeof rec, "%s\\doc.pdf", dir);
    MK_CHECK_INT(t, mk_os_write_file(rec, img, n, NULL), 0);
    mk_save_opts_init(&so);
    for (round = 0; round < 2; round++) {                                    /* 0: a changed page; 1: pages removed and moved */
        MK_CHECK_INT(t, mk_open(rec, NULL, &s), MK_OK);
        if (!s) break;
        num0 = page_num(s, 0);
        plan[0] = E(0, 2, 0); plan[1] = E(0, 0, 0);
        if (round == 0) MK_CHECK_INT(t, mk_run_op(s, "test.break", break_page, &page), MK_OK);
        else MK_CHECK_INT(t, mk_pages_apply(s, plan, 2, MK_PAGES_BM_KEEP, NULL), MK_OK);
        g_mk_test_hooks.fail_validate = 1;
        MK_CHECK_INT(t, mk_save(s, out, &so, NULL, NULL), MK_E_VERIFY_FAILED);
        MK_CHECK_INT(t, mk_save(s, out, &so, NULL, NULL), MK_E_VERIFY_FAILED);
        memset(&g_mk_test_hooks, 0, sizeof g_mk_test_hooks);
        MK_CHECK_INT(t, page_num(s, round), num0);                            /* the same objects */
        if (round == 1) {                                                     /* the recovery copy of the document after a refusal */
            mk_session *r = NULL;
            mk_recovery_test(1, 0, 0);
            MK_CHECK_INT(t, mk_recovery_write(s, dir, &info), MK_OK);
            MK_CHECK_INT(t, mk_recovery_open(dir, rec, &r, &info), MK_OK);
            if (r) { MK_CHECK_INT(t, mk_page_count(r), 2); MK_CHECK_INT(t, token_of(r, 0), 3); MK_CHECK_INT(t, token_of(r, 1), 1); mk_close(r); }
            mk_recovery_forget(dir, rec);
            mk_recovery_test(0, 0, 0);
        }
        MK_CHECK_INT(t, mk_undo(s), MK_OK);
        MK_CHECK_INT(t, mk_page_count(s), 3);
        MK_CHECK_INT(t, token_of(s, 0), 1);
        MK_CHECK_INT(t, token_of(s, 1), 2);
        MK_CHECK_INT(t, token_of(s, 2), 3);
        MK_CHECK_INT(t, mk_redo(s), MK_OK);
        MK_CHECK_INT(t, round == 0 ? token_of(s, 0) : token_of(s, 1), round == 0 ? -1 : 1);
        MK_CHECK_INT(t, mk_undo(s), MK_OK);
        MK_CHECK_INT(t, mk_save(s, out, &so, NULL, NULL), MK_OK);
        MK_CHECK_INT(t, token_of(s, 0), 1);
        MK_CHECK_INT(t, mk_page_count(s), 3);
        mk_os_delete(out);
        mk_close(s);
        s = NULL;
    }
    rm_scratch(dir, names, 2);
}

const mk_test_case mk_tests_pages[] = {
    { "pages.save.refused_undo", t_refused_undo },
    { "pages.outline.circle", t_circle },
    { "pages.outline.circle_scan", t_circle_scan },
    { "pages.save.old_fault", t_old_fault },
    { "pages.save.new_fault", t_new_fault },
    { "pages.labels.ranges", t_label_ranges },
    { "pages.apply.reorder_undo", t_reorder_undo },
    { "pages.apply.two_steps", t_two_steps },
    { "pages.apply.duplicate", t_duplicate },
    { "pages.apply.errors", t_errors },
    { "pages.apply.blank_foreign_extract", t_blank_foreign_extract },
    { "pages.extract.plan", t_extract_plan },
    { "pages.apply.gone", t_gone },
    { "pages.apply.layers", t_layers },
    { "pages.attach.not_pdf", t_attach_not_pdf },
    { "pages.source.read_detach", t_source_read_detach },
    { NULL, NULL }
};
