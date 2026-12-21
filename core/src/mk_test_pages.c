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

const mk_test_case mk_tests_pages[] = {
    { "pages.labels.ranges", t_label_ranges },
    { "pages.apply.reorder_undo", t_reorder_undo },
    { "pages.apply.two_steps", t_two_steps },
    { "pages.apply.duplicate", t_duplicate },
    { "pages.apply.errors", t_errors },
    { "pages.apply.blank_foreign_extract", t_blank_foreign_extract },
    { "pages.attach.not_pdf", t_attach_not_pdf },
    { "pages.source.read_detach", t_source_read_detach },
    { NULL, NULL }
};
