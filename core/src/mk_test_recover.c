/* mk_test_recover.c: in-process tests of the recovery snapshot (suite "recover", WP-2.8; design 4.6, 9.4; decision 0012).
 *
 * The kill criterion of the package is tested here, as close to the metal as the core allows. For every kind of change the document is edited in
 * session A, a recovery file is written, a second session B is opened from that file (what a relaunch after a kill does), and the two must agree:
 *   - the same page count, the same text of every page, the same pixels of every page at 50 %, the same annotation list (docsig);
 *   - B is unsaved (mk_is_dirty), has no undo history (MuPDF 1.28.7 cannot read a journal back: recover.mupdf_journal_load shows it), and an edit made in B
 *     can be undone back to the recovered state;
 *   - the same document after a save, rendered again from the saved file.
 * The original file is hashed before and after: nothing in this package writes it. Fixtures are built in memory and written to a folder with a
 * Korean name under %TEMP%; nothing outside it is touched. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_priv.h"

/* ------------------------------------------------------------------ fixture */

static size_t build_pdf(char *buf, size_t cap, int pages)
{
    size_t n = 0, xref;
    size_t *off = (size_t *)calloc((size_t)pages * 2 + 6, sizeof *off);
    int i, obj = 1;
    n += (size_t)snprintf(buf + n, cap - n, "%%PDF-1.7\n");
    off[obj] = n; n += (size_t)snprintf(buf + n, cap - n, "1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n"); obj++;
    off[obj] = n; n += (size_t)snprintf(buf + n, cap - n, "2 0 obj\n<< /Type /Pages /Count %d /Kids [", pages);
    for (i = 0; i < pages; i++) n += (size_t)snprintf(buf + n, cap - n, "%d 0 R ", 4 + 2 * i);
    n += (size_t)snprintf(buf + n, cap - n, "] >>\nendobj\n"); obj++;
    off[obj] = n; n += (size_t)snprintf(buf + n, cap - n, "3 0 obj\n<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>\nendobj\n"); obj++;
    for (i = 0; i < pages; i++) {
        char content[256];
        snprintf(content, sizeof content, "0 0 1 rg 10 10 %d 30 re f 0 g BT /F1 12 Tf 20 150 Td (Page %d alpha beta) Tj 0 -20 Td (Second line %d text) Tj ET", 40 + 30 * i, i + 1, i + 1);
        off[4 + 2 * i] = n;
        n += (size_t)snprintf(buf + n, cap - n, "%d 0 obj\n<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 200] /Resources << /Font << /F1 3 0 R >> >> /Contents %d 0 R >>\nendobj\n", 4 + 2 * i, 5 + 2 * i);
        off[5 + 2 * i] = n;
        n += (size_t)snprintf(buf + n, cap - n, "%d 0 obj\n<< /Length %d >>\nstream\n%s\nendstream\nendobj\n", 5 + 2 * i, (int)strlen(content), content);
    }
    xref = n;
    n += (size_t)snprintf(buf + n, cap - n, "xref\n0 %d\n0000000000 65535 f \n", 4 + 2 * pages);
    for (i = 1; i < 4 + 2 * pages; i++) n += (size_t)snprintf(buf + n, cap - n, "%010lu 00000 n \n", (unsigned long)off[i]);
    n += (size_t)snprintf(buf + n, cap - n, "trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%lu\n%%%%EOF\n", 4 + 2 * pages, (unsigned long)xref);
    free(off);
    return n;
}

typedef struct { char dir[1500], rec[1600], file[1700]; } fx_t;

/* A scratch folder with a Korean name, the fixture file in it, and the recovery folder beside it. */
static int fx_make(mk_test *t, fx_t *f, int pages)
{
    static unsigned serial;
    char *pdf = (char *)malloc(16384);
    size_t n;
    mk_oserr e;
    snprintf(f->dir, sizeof f->dir, "%s\\meok-selftest-rec-%u-%u-%u\\\xed\x95\x9c\xea\xb8\x80", mk_os_temp_dir(), mk_os_pid(), (unsigned)mk_os_now_ms(), serial++);
    snprintf(f->rec, sizeof f->rec, "%s\\recovery", f->dir);
    snprintf(f->file, sizeof f->file, "%s\\\xeb\xac\xb8\xec\x84\x9c fixture.pdf", f->dir);              /* "문서 fixture.pdf" */
    if (!pdf) return 0;
    mk_os_make_dirs(f->dir, NULL);
    n = build_pdf(pdf, 16384, pages);
    MK_CHECK_INT(t, mk_os_write_file(f->file, pdf, n, &e), 0);
    free(pdf);
    return 1;
}

static void fx_free(const fx_t *f)
{
    char p[1800], *cut;
    int rem, kept;
    mk_recovery_sweep(f->rec, 0, 1, &rem, &kept);
    mk_os_rmdir(f->rec);
    mk_os_delete(f->file);
    snprintf(p, sizeof p, "%s\\out1.pdf", f->dir); mk_os_delete(p);
    snprintf(p, sizeof p, "%s\\out2.pdf", f->dir); mk_os_delete(p);
    snprintf(p, sizeof p, "%s\\other.pdf", f->dir); mk_os_delete(p);
    mk_os_rmdir(f->dir);
    snprintf(p, sizeof p, "%s", f->dir);
    cut = strrchr(p, '\\');
    if (cut) { *cut = '\0'; mk_os_rmdir(p); }
}

static void file_sha(const char *path, char out[65])
{
    unsigned char *b = NULL, dg[32];
    size_t n = 0, i;
    fz_sha256 sh;
    static const char *h = "0123456789abcdef";
    out[0] = '\0';
    if (mk_os_read_all(path, 1u << 30, &b, &n, NULL) != 0) return;
    fz_sha256_init(&sh);
    fz_sha256_update(&sh, b, n);
    fz_sha256_final(&sh, dg);
    free(b);
    for (i = 0; i < 32; i++) { out[2 * i] = h[dg[i] >> 4]; out[2 * i + 1] = h[dg[i] & 15]; }
    out[64] = '\0';
}

/* ------------------------------------------------------------------ what "the same document" means */

typedef struct { char sha[65]; int pages, pos, steps; char text[4096]; } docsig;

static void sig_of(mk_session *s, docsig *g)
{
    memset(g, 0, sizeof *g);
    g->pages = mk_page_count(s);
    fz_try(s->ctx) g->pos = pdf_undoredo_state(s->ctx, s->pdf, &g->steps);
    fz_catch(s->ctx) { g->pos = -1; g->steps = -1; }
    mk_recovery_signature(s, g->sha, g->text, sizeof g->text);
}

static int same_sig(const docsig *a, const docsig *b) { return strcmp(a->sha, b->sha) == 0 && a->pages == b->pages; }      /* what is shown; the undo position is not part of it: a recovery has no history */

/* ------------------------------------------------------------------ the changes */

typedef void (*edit_fn)(mk_test *t, mk_session *s);

static void ed_annots(mk_test *t, mk_session *s)
{
    int id = 0;
    const float rgb[3] = {1.0f, 0.2f, 0.0f};
    mk_rect r = {40, 60, 200, 90};
    mk_quad q = {20, 40, 120, 40, 20, 55, 120, 55};
    MK_CHECK_INT(t, mk_annot_add_note(s, 0, 150, 30, "note one", &id), MK_OK);
    MK_CHECK_INT(t, mk_annot_add_rect(s, 1, r, rgb, 2.0f, &id), MK_OK);
    MK_CHECK_INT(t, mk_annot_add_freetext(s, 2, r, "boxed text", NULL, 12.0f, rgb, &id), MK_OK);
    MK_CHECK_INT(t, mk_annot_add_markup(s, 0, MK_ANNOT_HIGHLIGHT, &q, 1, NULL, 0.0f, "", &id), MK_OK);
}

static void ed_text(mk_test *t, mk_session *s)
{
    mk_run r;
    memset(&r, 0, sizeof r);
    MK_CHECK_INT(t, mk_run_at(s, 0, 25, 47, &r), MK_OK);
    MK_CHECK_INT(t, mk_run_replace(s, &r, "Page 1 gamma beta", 0, NULL), MK_OK);
    mk_run_free(&r);
    MK_CHECK_INT(t, mk_run_at(s, 2, 25, 67, &r), MK_OK);
    MK_CHECK_INT(t, mk_run_replace(s, &r, "Second line 3 changed", 0, NULL), MK_OK);
    mk_run_free(&r);
}

static void ed_pages(mk_test *t, mk_session *s)
{
    mk_plan_entry a[4], b[3];
    memset(a, 0, sizeof a); memset(b, 0, sizeof b);
    a[0].page = 3; a[1].page = 1; a[1].rotate = 90; a[2].page = 0; a[3].blank = 1; a[3].w = 300; a[3].h = 200;       /* reorder, delete one, turn one, add a blank */
    MK_CHECK_INT(t, mk_pages_apply(s, a, 4, MK_PAGES_BM_KEEP, NULL), MK_OK);
    b[0].page = 2; b[1].page = 0; b[2].page = 1;                                                                    /* a second step on the result */
    MK_CHECK_INT(t, mk_pages_apply(s, b, 3, MK_PAGES_BM_KEEP, NULL), MK_OK);
}

static void ed_stamp(mk_test *t, mk_session *s)
{
    mk_stamp st;
    char id[16];
    mk_stamp_init(&st, MK_STAMP_WATERMARK);
    snprintf(st.text, sizeof st.text, "DRAFT");
    MK_CHECK_INT(t, mk_stamp_apply(s, &st, id, sizeof id), MK_OK);
    mk_stamp_init(&st, MK_STAMP_PAGENO);
    MK_CHECK_INT(t, mk_stamp_apply(s, &st, id, sizeof id), MK_OK);
}

static void add_redact_mark(fz_context *ctx, mk_session *s, void *arg)
{
    pdf_page *pg = pdf_load_page(ctx, s->pdf, *(int *)arg);
    pdf_annot *a = NULL;
    fz_var(a);
    fz_try(ctx) {
        a = pdf_create_annot(ctx, pg, PDF_ANNOT_REDACT);
        pdf_set_annot_rect(ctx, a, fz_make_rect(15, 40, 180, 60));
        pdf_update_annot(ctx, a);
    }
    fz_always(ctx) { pdf_drop_annot(ctx, a); fz_drop_page(ctx, &pg->super); }
    fz_catch(ctx) fz_rethrow(ctx);
}

static void ed_marks(mk_test *t, mk_session *s)                  /* redaction marks that are pending: /Redact annotations nobody has applied */
{
    int p0 = 0, p1 = 1;
    MK_CHECK_INT(t, mk_run_op(s, "annot.mark", add_redact_mark, &p0), MK_OK);
    MK_CHECK_INT(t, mk_run_op(s, "annot.mark", add_redact_mark, &p1), MK_OK);
}

static void ed_mixed(mk_test *t, mk_session *s)
{
    mk_stamp st;
    char id[16];
    mk_plan_entry a[3];
    int nid = 0;
    ed_annots(t, s);
    ed_text(t, s);
    memset(a, 0, sizeof a);
    a[0].page = 1; a[1].page = 0; a[2].page = 2;
    MK_CHECK_INT(t, mk_pages_apply(s, a, 3, MK_PAGES_BM_KEEP, NULL), MK_OK);
    mk_stamp_init(&st, MK_STAMP_WATERMARK);
    snprintf(st.text, sizeof st.text, "COPY");
    MK_CHECK_INT(t, mk_stamp_apply(s, &st, id, sizeof id), MK_OK);
    MK_CHECK_INT(t, mk_annot_add_note(s, 1, 100, 100, "late note", &nid), MK_OK);
    MK_CHECK_INT(t, mk_undo(s), MK_OK);                           /* the last step is undone: the history is not at its end */
    MK_CHECK_INT(t, mk_undo(s), MK_OK);
}

/* ------------------------------------------------------------------ the round trip */

/* An edit made in the recovered session is one undo step, and undoing it gives back the recovered document: the recovery is a base the editor works on. */
static void edit_after_recovery(mk_test *t, mk_session *b, const docsig *base)
{
    docsig g1, g2;
    int id = 0;
    MK_CHECK_INT(t, mk_can_undo(b), 0);
    MK_CHECK_INT(t, mk_is_dirty(b), 1);
    MK_CHECK_INT(t, mk_annot_add_note(b, 0, 12, 12, "after the recovery", &id), MK_OK);
    sig_of(b, &g1);
    MK_CHECK(t, strcmp(g1.sha, base->sha) != 0);
    MK_CHECK_INT(t, mk_can_undo(b), 1);
    MK_CHECK_INT(t, mk_undo(b), MK_OK);
    sig_of(b, &g2);
    MK_CHECK(t, same_sig(&g2, base));
    MK_CHECK_INT(t, mk_can_undo(b), 0);
    MK_CHECK_INT(t, mk_is_dirty(b), 1);                              /* every change undone, still not what is on disk */
    MK_CHECK_INT(t, mk_redo(b), MK_OK);
    sig_of(b, &g2);
    MK_CHECK(t, same_sig(&g2, &g1));
    MK_CHECK_INT(t, mk_undo(b), MK_OK);
}

static void saved_sig(mk_test *t, mk_session *s, const char *path, docsig *g)
{
    mk_save_opts o;
    mk_session *x = NULL;
    mk_save_opts_init(&o);
    o.allow_overwrite = 1;
    MK_CHECK_INT(t, mk_save(s, path, &o, NULL, NULL), MK_OK);
    MK_CHECK_INT(t, mk_open(path, NULL, &x), MK_OK);
    if (x) { sig_of(x, g); mk_close(x); } else memset(g, 0, sizeof *g);
}

/* One kind of change: edit A, write, open B from the file, compare, walk the history, save both, compare the saved files, check the original. */
static void roundtrip(mk_test *t, edit_fn edit, int pages, int expect_dirty_pos)
{
    fx_t f;
    mk_session *a = NULL, *b = NULL;
    mk_recovery_info wi, oi;
    docsig ga, gb, sa, sb;
    char h0[65], h1[65], p1[1800], p2[1800];
    if (!fx_make(t, &f, pages)) return;
    file_sha(f.file, h0);
    MK_CHECK_INT(t, mk_open(f.file, NULL, &a), MK_OK);
    if (!a) { fx_free(&f); return; }
    edit(t, a);
    sig_of(a, &ga);
    MK_CHECK(t, ga.pos > 0 && mk_is_dirty(a));
    if (expect_dirty_pos) MK_CHECK_INT(t, ga.pos, expect_dirty_pos);
    MK_CHECK_INT(t, mk_recovery_write(a, f.rec, &wi), MK_OK);
    MK_CHECK_INT(t, wi.skipped, MK_REC_WRITTEN);
    MK_CHECK(t, wi.tail_bytes > 0);
    MK_CHECK_INT(t, mk_recovery_open(f.rec, f.file, &b, &oi), MK_OK);
    if (!b) fprintf(stderr, "recovery open: %s | %s\n", mk_last_error(NULL), oi.reason);
    MK_CHECK_INT(t, oi.state, MK_REC_READY);
    if (b) {
        sig_of(b, &gb);
        MK_CHECK(t, same_sig(&ga, &gb));
        MK_CHECK_INT(t, mk_is_dirty(b), 1);
        MK_CHECK(t, b->path && strcmp(b->path, f.file) == 0);
        edit_after_recovery(t, b, &gb);
        snprintf(p1, sizeof p1, "%s\\out1.pdf", f.dir);
        snprintf(p2, sizeof p2, "%s\\out2.pdf", f.dir);
        {   /* save first, while the histories are in step: the saved files must show the same document */
            saved_sig(t, a, p1, &sa);
            saved_sig(t, b, p2, &sb);
            MK_CHECK(t, strcmp(sa.sha, sb.sha) == 0 && sa.pages == sb.pages);
            MK_CHECK_INT(t, mk_is_dirty(b), 0);                      /* the save reloaded it: nothing unsaved any more */
        }
        mk_close(b);
        b = NULL;
        MK_CHECK_INT(t, mk_recovery_open(f.rec, f.file, &b, &oi), MK_OK);      /* the file is still there: the same recovery again (nothing deleted it) */
        if (b) { sig_of(b, &gb); MK_CHECK(t, same_sig(&ga, &gb)); mk_close(b); }
    }
    mk_close(a);
    file_sha(f.file, h1);
    MK_CHECK_STR(t, h1, h0);                                         /* the original was never written */
    fx_free(&f);
}

static void rt(mk_test *t, edit_fn e, int pages, int pos) { mk_recovery_test(1, 0, 0); roundtrip(t, e, pages, pos); mk_recovery_test(0, 0, 0); }
static void t_annots(mk_test *t) { rt(t, ed_annots, 3, 4); }
static void t_text(mk_test *t) { rt(t, ed_text, 3, 2); }
static void t_pages(mk_test *t) { rt(t, ed_pages, 4, 2); }
static void t_stamp(mk_test *t) { rt(t, ed_stamp, 3, 2); }
static void t_marks(mk_test *t) { rt(t, ed_marks, 3, 2); }
static void t_mixed(mk_test *t) { rt(t, ed_mixed, 3, 0); }          /* two steps undone before the snapshot: the recovery shows the document as it was then */

/* The marks stay marks: after the recovery, and after a save, the text under them is still in the file (nothing was applied). */
static void t_marks_not_applied(mk_test *t)
{
    fx_t f;
    mk_recovery_test(1, 0, 0);
    mk_session *a = NULL, *b = NULL;
    mk_recovery_info wi, oi;
    mk_hit h[8];
    int n = 0;
    if (!fx_make(t, &f, 3)) return;
    MK_CHECK_INT(t, mk_open(f.file, NULL, &a), MK_OK);
    if (!a) { fx_free(&f); return; }
    ed_marks(t, a);
    MK_CHECK_INT(t, mk_recovery_write(a, f.rec, &wi), MK_OK);
    MK_CHECK_INT(t, mk_recovery_open(f.rec, f.file, &b, &oi), MK_OK);
    if (b) {
        memset(h, 0, sizeof h);
        MK_CHECK_INT(t, mk_text_find(b, "alpha", 0, 0, h, 8, &n, NULL), MK_OK);
        MK_CHECK_INT(t, n, 3);                                                   /* one on each page: the two pages with a mark too */
        mk_text_hits_free(h, n);
        mk_close(b);
    }
    mk_close(a);
    fx_free(&f);
    mk_recovery_test(0, 0, 0);
}

/* Several snapshots of one session, with edits and an undo between them: the last one is what comes back. */
static void t_repeat(mk_test *t)
{
    fx_t f;
    mk_session *a = NULL, *b = NULL;
    mk_recovery_info wi, oi;
    docsig ga, gb;
    int id = 0, k;
    char h0[65], h1[65];
    mk_recovery_test(1, 0, 0);
    if (!fx_make(t, &f, 3)) return;
    file_sha(f.file, h0);
    MK_CHECK_INT(t, mk_open(f.file, NULL, &a), MK_OK);
    if (!a) { fx_free(&f); return; }
    for (k = 0; k < 3; k++) {
        char note[32];
        snprintf(note, sizeof note, "note %d", k);
        MK_CHECK_INT(t, mk_annot_add_note(a, k % 3, 40.0f + 30.0f * (float)k, 100, note, &id), MK_OK);
        MK_CHECK_INT(t, mk_recovery_write(a, f.rec, &wi), MK_OK);
        MK_CHECK_INT(t, wi.skipped, MK_REC_WRITTEN);
        MK_CHECK_INT(t, mk_recovery_write(a, f.rec, &wi), MK_OK);              /* nothing changed since */
        MK_CHECK_INT(t, wi.skipped, MK_REC_SKIP_UNCHANGED);
    }
    MK_CHECK_INT(t, mk_undo(a), MK_OK);                                        /* a later snapshot of an undone state */
    MK_CHECK_INT(t, mk_recovery_write(a, f.rec, &wi), MK_OK);
    MK_CHECK_INT(t, wi.skipped, MK_REC_WRITTEN);
    ed_text(t, a);
    MK_CHECK_INT(t, mk_recovery_write(a, f.rec, &wi), MK_OK);
    sig_of(a, &ga);
    MK_CHECK_INT(t, mk_recovery_open(f.rec, f.file, &b, &oi), MK_OK);
    if (b) { sig_of(b, &gb); MK_CHECK(t, same_sig(&ga, &gb)); mk_close(b); }
    mk_close(a);
    file_sha(f.file, h1);
    MK_CHECK_STR(t, h1, h0);
    fx_free(&f);
    mk_recovery_test(0, 0, 0);
}

/* Crash twice: recover, change more, write from the recovered session, recover again; then a third time. Each file carries the tail of the one before. */
static void t_chain(mk_test *t)
{
    fx_t f;
    mk_session *a = NULL, *b = NULL, *c = NULL, *d = NULL, *e = NULL;
    mk_recovery_info wi, oi;
    docsig ga, gb, gc, gd, ge;
    int id = 0;
    char h0[65], h1[65];
    unsigned long long size1 = 0, size2 = 0;
    mk_recovery_test(1, 0, 0);
    if (!fx_make(t, &f, 3)) return;
    file_sha(f.file, h0);
    MK_CHECK_INT(t, mk_open(f.file, NULL, &a), MK_OK);
    if (!a) { fx_free(&f); return; }
    ed_annots(t, a);
    MK_CHECK_INT(t, mk_recovery_write(a, f.rec, &wi), MK_OK);
    size1 = wi.tail_bytes;
    sig_of(a, &ga);
    MK_CHECK_INT(t, mk_recovery_open(f.rec, f.file, &b, &oi), MK_OK);            /* first recovery */
    if (b) {
        sig_of(b, &gb);
        MK_CHECK(t, same_sig(&ga, &gb));
        MK_CHECK_INT(t, mk_recovery_write(b, f.rec, &wi), MK_OK);                /* nothing changed: the file stays as it is */
        MK_CHECK_INT(t, wi.skipped, MK_REC_SKIP_UNCHANGED);
        ed_text(t, b);                                                           /* more work in the recovered session */
        MK_CHECK_INT(t, mk_annot_add_note(b, 2, 70, 100, "after the first crash", &id), MK_OK);
        MK_CHECK_INT(t, mk_recovery_write(b, f.rec, &wi), MK_OK);
        MK_CHECK_INT(t, wi.skipped, MK_REC_WRITTEN);
        size2 = wi.tail_bytes;
        MK_CHECK(t, size2 > size1);                                              /* the first tail is carried, the new part is added */
        sig_of(b, &gb);
        MK_CHECK_INT(t, mk_recovery_open(f.rec, f.file, &c, &oi), MK_OK);        /* second recovery */
        if (c) {
            sig_of(c, &gc);
            MK_CHECK(t, same_sig(&gb, &gc));
            MK_CHECK_INT(t, mk_annot_add_note(c, 1, 120, 100, "after the second crash", &id), MK_OK);
            MK_CHECK_INT(t, mk_undo(c), MK_OK);                                  /* undone again: the recovered state, which is still not what is on disk */
            MK_CHECK_INT(t, mk_recovery_write(c, f.rec, &wi), MK_OK);            /* a file with the carried tail and nothing new */
            MK_CHECK_INT(t, wi.skipped, MK_REC_WRITTEN);
            MK_CHECK_INT(t, (long long)wi.tail_bytes, (long long)size2);
            MK_CHECK_INT(t, mk_annot_add_note(c, 1, 120, 100, "after the second crash", &id), MK_OK);
            MK_CHECK_INT(t, mk_recovery_write(c, f.rec, &wi), MK_OK);            /* a third generation, from a twice-recovered session */
            MK_CHECK_INT(t, wi.skipped, MK_REC_WRITTEN);
            sig_of(c, &gc);
            MK_CHECK_INT(t, mk_recovery_open(f.rec, f.file, &d, &oi), MK_OK);
            if (d) {
                sig_of(d, &gd);
                MK_CHECK(t, same_sig(&gc, &gd));
                MK_CHECK(t, !same_sig(&gb, &gd));
                edit_after_recovery(t, d, &gd);
                MK_CHECK_INT(t, mk_recovery_write(d, f.rec, &wi), MK_OK);        /* the history of a recovered document is its own: undone all the way, back to the carried state */
                MK_CHECK_INT(t, wi.skipped, MK_REC_WRITTEN);
                MK_CHECK_INT(t, mk_recovery_open(f.rec, f.file, &e, &oi), MK_OK);
                if (e) { sig_of(e, &ge); MK_CHECK(t, same_sig(&gd, &ge)); mk_close(e); }
                mk_close(d);
            }
            mk_close(c);
        }
        mk_close(b);
    }
    mk_close(a);
    file_sha(f.file, h1);
    MK_CHECK_STR(t, h1, h0);
    fx_free(&f);
    mk_recovery_test(0, 0, 0);
}

/* ------------------------------------------------------------------ what is not written, and why */

static void t_skips(mk_test *t)
{
    fx_t f;
    mk_session *s = NULL, *m = NULL;
    mk_recovery_info wi;
    char p[1800];
    int id = 0, files = 0;
    mk_save_opts o;
    if (!fx_make(t, &f, 2)) return;
    MK_CHECK_INT(t, mk_open(f.file, NULL, &s), MK_OK);
    if (!s) { fx_free(&f); return; }
    MK_CHECK_INT(t, mk_recovery_write(s, f.rec, &wi), MK_OK);                    /* nothing to save */
    MK_CHECK_INT(t, wi.skipped, MK_REC_SKIP_CLEAN);
    MK_CHECK_INT(t, mk_recovery_dir_size(f.rec, &files), 0);
    MK_CHECK_INT(t, files, 0);
    MK_CHECK_INT(t, mk_annot_add_note(s, 0, 50, 50, "x", &id), MK_OK);
    MK_CHECK_INT(t, mk_recovery_write(s, f.rec, &wi), MK_OK);
    MK_CHECK_INT(t, wi.skipped, MK_REC_WRITTEN);
    MK_CHECK(t, mk_recovery_dir_size(f.rec, &files) > 0 && files == 1);
    MK_CHECK_INT(t, mk_undo(s), MK_OK);                                          /* undone: nothing unsaved, so the file goes */
    MK_CHECK_INT(t, mk_recovery_write(s, f.rec, &wi), MK_OK);
    MK_CHECK_INT(t, wi.skipped, MK_REC_SKIP_CLEAN);
    mk_recovery_dir_size(f.rec, &files);
    MK_CHECK_INT(t, files, 0);
    /* a redaction applied: no file, and one that is there goes (the journal holds what was removed) */
    MK_CHECK_INT(t, mk_annot_add_note(s, 0, 50, 50, "x", &id), MK_OK);
    MK_CHECK_INT(t, mk_recovery_write(s, f.rec, &wi), MK_OK);
    MK_CHECK_INT(t, wi.skipped, MK_REC_WRITTEN);
    {
        mk_mark m1;
        mk_quad q = {20, 30, 140, 30, 20, 48, 140, 48};
        memset(&m1, 0, sizeof m1);
        m1.page = 0; m1.n_quads = 1; m1.quads = &q; m1.source_hit = -1;
        MK_CHECK_INT(t, mk_redact_apply(s, &m1, 1, NULL, NULL, NULL), MK_OK);
    }
    MK_CHECK_INT(t, mk_recovery_write(s, f.rec, &wi), MK_OK);
    MK_CHECK_INT(t, wi.skipped, MK_REC_SKIP_PRIVATE);
    mk_recovery_dir_size(f.rec, &files);
    MK_CHECK_INT(t, files, 0);
    MK_CHECK_INT(t, mk_undo(s), MK_OK);                                          /* the redaction undone: snapshots are allowed again */
    MK_CHECK_INT(t, mk_recovery_write(s, f.rec, &wi), MK_OK);
    MK_CHECK_INT(t, wi.skipped, MK_REC_WRITTEN);
    MK_CHECK_INT(t, mk_redo(s), MK_OK);                                          /* and redone: private again, the file goes */
    MK_CHECK_INT(t, mk_recovery_write(s, f.rec, &wi), MK_OK);
    MK_CHECK_INT(t, wi.skipped, MK_REC_SKIP_PRIVATE);
    mk_recovery_dir_size(f.rec, &files);
    MK_CHECK_INT(t, files, 0);
    mk_close(s);
    /* an encrypted document: its journal would be written in clear */
    MK_CHECK_INT(t, mk_open(f.file, NULL, &s), MK_OK);
    if (s) {
        snprintf(p, sizeof p, "%s\\other.pdf", f.dir);
        mk_save_opts_init(&o);
        o.encrypt = MK_ENC_AES256;
        snprintf(o.user_pw, sizeof o.user_pw, "pw");
        snprintf(o.owner_pw, sizeof o.owner_pw, "pw");
        o.allow_overwrite = 1;
        MK_CHECK_INT(t, mk_save(s, p, &o, NULL, NULL), MK_OK);
        mk_close(s);
        MK_CHECK_INT(t, mk_open(p, "pw", &s), MK_OK);
        if (s) {
            MK_CHECK_INT(t, mk_annot_add_note(s, 0, 50, 50, "secret", &id), MK_OK);
            MK_CHECK_INT(t, mk_recovery_write(s, f.rec, &wi), MK_OK);
            MK_CHECK_INT(t, wi.skipped, MK_REC_SKIP_UNSUPPORTED);
            mk_recovery_dir_size(f.rec, &files);
            MK_CHECK_INT(t, files, 0);
            mk_close(s);
        }
    }
    /* a document that is not a file */
    {
        char *pdf = (char *)malloc(16384);
        size_t n = pdf ? build_pdf(pdf, 16384, 1) : 0;
        if (pdf && mk_open_memory(pdf, n, NULL, NULL, &m) == MK_OK) {
            MK_CHECK_INT(t, mk_annot_add_note(m, 0, 50, 50, "x", &id), MK_OK);
            MK_CHECK_INT(t, mk_recovery_write(m, f.rec, &wi), MK_OK);
            MK_CHECK_INT(t, wi.skipped, MK_REC_SKIP_UNSUPPORTED);
            mk_close(m);
        }
        free(pdf);
    }
    snprintf(p, sizeof p, "%s\\other.pdf", f.dir);
    mk_os_delete(p);
    fx_free(&f);
}

/* ------------------------------------------------------------------ the original changed, the file damaged */

/* Flips one byte: at offset `at` from the start (at >= 0) or from the end (at < 0, -1 = the last byte). */
static void flip_byte(const char *path, long at)
{
    unsigned char *b = NULL;
    size_t n = 0;
    if (mk_os_read_all(path, 1u << 28, &b, &n, NULL) != 0) return;
    if (at >= 0 && (size_t)at < n) b[at] ^= 0x55; else if (at < 0 && (size_t)(-at) <= n) b[n - (size_t)(-at)] ^= 0x55;
    mk_os_write_file(path, b, n, NULL);
    free(b);
}

static void rec_path(const char *dir, const char *doc, char *out, size_t cap)
{
    char key[2300], hx[65];
    unsigned char dg[32];
    fz_sha256 sh;
    size_t i;
    static const char *h = "0123456789abcdef";
    mk_os_path_key(doc, key, sizeof key);
    fz_sha256_init(&sh);
    fz_sha256_update(&sh, (const unsigned char *)key, strlen(key));
    fz_sha256_final(&sh, dg);
    for (i = 0; i < 16; i++) { hx[2 * i] = h[dg[i] >> 4]; hx[2 * i + 1] = h[dg[i] & 15]; }
    hx[32] = '\0';
    snprintf(out, cap, "%s\\%s.mkrec", dir, hx);
}

/* One document with an edit and its recovery file written; returns the session closed (the "process" ended). */
static int make_snapshot(mk_test *t, fx_t *f, int pages)
{
    mk_session *a = NULL;
    mk_recovery_info wi;
    int id = 0;
    if (!fx_make(t, f, pages)) return 0;
    MK_CHECK_INT(t, mk_open(f->file, NULL, &a), MK_OK);
    if (!a) return 0;
    MK_CHECK_INT(t, mk_annot_add_note(a, 0, 50, 50, "x", &id), MK_OK);
    MK_CHECK_INT(t, mk_recovery_write(a, f->rec, &wi), MK_OK);
    MK_CHECK_INT(t, wi.skipped, MK_REC_WRITTEN);
    mk_close(a);
    return 1;
}

/* Rewrites the meta block of a recovery file (replaces `from` by `to`) and makes the footer's hash match again, so that only the content differs. */
static int rewrite_meta(const char *path, const char *from, const char *to)
{
    unsigned char *d = NULL, *out, dg[32];
    size_t n = 0, tl, ml, nm, on, i;
    unsigned long long tl64 = 0, ml64 = 0;
    char *meta, *at, *nmeta;
    fz_sha256 sh;
    if (mk_os_read_all(path, 1u << 28, &d, &n, NULL) != 0) return 0;
    for (i = 8; i-- > 0;) { tl64 = (tl64 << 8) | d[n - 64 + 8 + i]; ml64 = (ml64 << 8) | d[n - 64 + 24 + i]; }
    tl = (size_t)tl64; ml = (size_t)ml64;
    meta = (char *)malloc(ml + 1);
    memcpy(meta, d + tl, ml);
    meta[ml] = '\0';
    at = strstr(meta, from);
    if (!at) { free(meta); free(d); return 0; }
    nmeta = (char *)malloc(ml + strlen(to) + 1);
    memcpy(nmeta, meta, (size_t)(at - meta));
    strcpy(nmeta + (at - meta), to);
    strcat(nmeta, at + strlen(from));
    nm = strlen(nmeta);
    on = tl + nm + 64;
    out = (unsigned char *)malloc(on);
    memcpy(out, d, tl);
    memcpy(out + tl, nmeta, nm);
    memcpy(out + tl + nm, d + n - 64, 32);
    for (i = 0; i < 8; i++) out[tl + nm + 24 + i] = (unsigned char)((unsigned long long)nm >> (8 * i));
    fz_sha256_init(&sh);
    fz_sha256_update(&sh, out, tl + nm);
    fz_sha256_update(&sh, out + tl + nm, 32);
    fz_sha256_final(&sh, dg);
    memcpy(out + tl + nm + 32, dg, 32);
    i = (size_t)(mk_os_write_file(path, out, on, NULL) == 0);
    free(meta); free(nmeta); free(out); free(d);
    return (int)i;
}

static void t_changed(mk_test *t)
{
    fx_t f;
    mk_session *b = NULL;
    mk_recovery_info pi, oi;
    unsigned char *orig = NULL;
    size_t on = 0;
    char rf[2300];
    if (!make_snapshot(t, &f, 2)) { fx_free(&f); return; }
    MK_CHECK_INT(t, mk_os_read_all(f.file, 1u << 28, &orig, &on, NULL), 0);
    rec_path(f.rec, f.file, rf, sizeof rf);
    /* the process that wrote it is this one and still runs: not offered, and not opened */
    mk_recovery_test(0, 0, 0);
    MK_CHECK_INT(t, mk_recovery_probe(f.rec, f.file, &pi), MK_OK);
    MK_CHECK_INT(t, pi.state, MK_REC_IN_USE);
    MK_CHECK_INT(t, pi.owner_alive, 1);
    MK_CHECK_INT(t, mk_recovery_open(f.rec, f.file, &b, &oi), MK_E_IO);
    MK_CHECK(t, b == NULL && strncmp(mk_last_error(NULL), "RECOVERY_IN_USE", 15) == 0);
    mk_recovery_test(1, 0, 0);                                                        /* from here the writer counts as gone, as after a kill */
    MK_CHECK_INT(t, mk_recovery_probe(f.rec, f.file, &pi), MK_OK);
    MK_CHECK_INT(t, pi.state, MK_REC_READY);
    MK_CHECK(t, pi.time_ft > 0 && strlen(pi.iso) == 20 && pi.pos == 1 && pi.pages == 2);
    /* one byte appended: another size */
    {
        unsigned char *b2 = (unsigned char *)malloc(on + 1);
        memcpy(b2, orig, on); b2[on] = '\n';
        MK_CHECK_INT(t, mk_os_write_file(f.file, b2, on + 1, NULL), 0);
        free(b2);
    }
    MK_CHECK_INT(t, mk_recovery_probe(f.rec, f.file, &pi), MK_OK);
    MK_CHECK_INT(t, pi.state, MK_REC_ORIG_CHANGED);
    MK_CHECK(t, pi.orig_size == on && pi.cur_size == on + 1);
    MK_CHECK_INT(t, mk_recovery_open(f.rec, f.file, &b, &oi), MK_E_IO);
    MK_CHECK(t, b == NULL && strncmp(mk_last_error(NULL), "RECOVERY_ORIGINAL_CHANGED", 25) == 0);
    /* the same size, one byte different (inside a content stream) */
    {
        unsigned char *b2 = (unsigned char *)malloc(on);
        memcpy(b2, orig, on); b2[on / 2] ^= 0x01;
        MK_CHECK_INT(t, mk_os_write_file(f.file, b2, on, NULL), 0);
        free(b2);
    }
    MK_CHECK_INT(t, mk_recovery_probe(f.rec, f.file, &pi), MK_OK);
    MK_CHECK_INT(t, pi.state, MK_REC_ORIG_CHANGED);
    MK_CHECK_INT(t, mk_recovery_open(f.rec, f.file, &b, &oi), MK_E_IO);
    MK_CHECK(t, b == NULL);
    MK_CHECK_INT(t, mk_os_exists(rf, NULL, NULL), 1);                              /* a refused recovery deletes nothing */
    /* the original back, byte for byte, with a new time stamp: the hash decides, not the date */
    MK_CHECK_INT(t, mk_os_write_file(f.file, orig, on, NULL), 0);
    MK_CHECK_INT(t, mk_recovery_probe(f.rec, f.file, &pi), MK_OK);
    MK_CHECK_INT(t, pi.state, MK_REC_READY);
    MK_CHECK_INT(t, mk_recovery_open(f.rec, f.file, &b, &oi), MK_OK);
    if (b) mk_close(b);
    /* the original gone */
    MK_CHECK_INT(t, mk_os_delete(f.file), 0);
    MK_CHECK_INT(t, mk_recovery_probe(f.rec, f.file, &pi), MK_OK);
    MK_CHECK_INT(t, pi.state, MK_REC_ORIG_MISSING);
    b = NULL;
    MK_CHECK_INT(t, mk_recovery_open(f.rec, f.file, &b, &oi), MK_E_IO);
    MK_CHECK(t, b == NULL && strncmp(mk_last_error(NULL), "RECOVERY_ORIGINAL_MISSING", 25) == 0);
    mk_os_write_file(f.file, orig, on, NULL);
    free(orig);
    mk_recovery_test(0, 0, 0);
    fx_free(&f);
}

/* Who owns a file: a process that is running with that id and that start time. Another process that runs counts (here: System, pid 4, which cannot be opened and so
 * "exists"); an id that is reused by a process that started later does not count (here: this process's own id with another start time). */
static void t_owner(mk_test *t)
{
    fx_t f;
    mk_recovery_info pi;
    char rf[2300], from[80], to[80], pid[32], start[48];
    const char *m;
    unsigned char *d = NULL;
    size_t n = 0;
    if (!make_snapshot(t, &f, 2)) { fx_free(&f); return; }
    rec_path(f.rec, f.file, rf, sizeof rf);
    mk_recovery_test(0, 0, 0);
    MK_CHECK_INT(t, mk_os_read_all(rf, 1u << 28, &d, &n, NULL), 0);
    m = (const char *)d;
    { const char *a = strstr(m, "pid="), *b = strstr(m, "pid_start_ft="); snprintf(pid, sizeof pid, "%.*s", (int)(strchr(a, '\n') - a), a); snprintf(start, sizeof start, "%.*s", (int)(strchr(b, '\n') - b), b); }
    free(d);
    MK_CHECK_INT(t, mk_recovery_probe(f.rec, f.file, &pi), MK_OK);
    MK_CHECK_INT(t, pi.state, MK_REC_IN_USE);                                      /* this process wrote it: the id and the start time match */
    snprintf(from, sizeof from, "%s\n", start);
    snprintf(to, sizeof to, "pid_start_ft=1\n");
    MK_CHECK_INT(t, rewrite_meta(rf, from, to), 1);                                /* the same id, a process that started at another time wrote it */
    MK_CHECK_INT(t, mk_recovery_probe(f.rec, f.file, &pi), MK_OK);
    MK_CHECK_INT(t, pi.state, MK_REC_READY);
    MK_CHECK_INT(t, rewrite_meta(rf, "pid_start_ft=1\n", "pid_start_ft=0\n"), 1);   /* 0: any start time */
    snprintf(from, sizeof from, "%s\n", pid);
    snprintf(to, sizeof to, "pid=4\n");
    MK_CHECK_INT(t, rewrite_meta(rf, from, to), 1);                                /* another process that is running */
    MK_CHECK_INT(t, mk_recovery_probe(f.rec, f.file, &pi), MK_OK);
    MK_CHECK_INT(t, pi.state, MK_REC_IN_USE);
    snprintf(from, sizeof from, "pid=4\n");
    snprintf(to, sizeof to, "pid=99999999\n");
    MK_CHECK_INT(t, rewrite_meta(rf, from, to), 1);                                /* an id nobody has */
    MK_CHECK_INT(t, mk_recovery_probe(f.rec, f.file, &pi), MK_OK);
    MK_CHECK_INT(t, pi.state, MK_REC_READY);
    fx_free(&f);
}

/* A sanitise is as private as a redaction: its undo entry holds what it removed. */
static void t_skips_sanitize(mk_test *t)
{
    fx_t f;
    mk_session *s = NULL;
    mk_recovery_info wi;
    mk_sanitize_opts so;
    mk_json_out j;
    int files = 0;
    mk_recovery_test(1, 0, 0);
    if (!fx_make(t, &f, 2)) return;
    MK_CHECK_INT(t, mk_open(f.file, NULL, &s), MK_OK);
    if (!s) { fx_free(&f); return; }
    MK_CHECK_INT(t, mk_set_metadata(s, "Author", "Someone Private"), MK_OK);
    MK_CHECK_INT(t, mk_recovery_write(s, f.rec, &wi), MK_OK);
    MK_CHECK_INT(t, wi.skipped, MK_REC_WRITTEN);                                   /* the metadata change alone may be snapshotted */
    mk_sanitize_opts_init(&so, MK_SAN_SHARE);
    mk_json_init(&j);
    MK_CHECK_INT(t, mk_sanitize(s, &so, &j), MK_OK);
    mk_json_free(&j);
    MK_CHECK_INT(t, mk_recovery_write(s, f.rec, &wi), MK_OK);
    MK_CHECK_INT(t, wi.skipped, MK_REC_SKIP_PRIVATE);
    mk_recovery_dir_size(f.rec, &files);
    MK_CHECK_INT(t, files, 0);
    mk_close(s);
    fx_free(&f);
    mk_recovery_test(0, 0, 0);
}

static void t_corrupt(mk_test *t)
{
    static const long at[] = { 0, 5, -1, -40, -64, -70, -200 };      /* the tail, the journal or meta, the footer: a byte of each */
    int k;
    mk_recovery_test(1, 0, 0);
    for (k = 0; k < (int)(sizeof at / sizeof at[0]); k++) {
        fx_t f;
        mk_session *b = NULL;
        mk_recovery_info pi, oi;
        char rf[2300];
        if (!make_snapshot(t, &f, 2)) { fx_free(&f); continue; }
        rec_path(f.rec, f.file, rf, sizeof rf);
        flip_byte(rf, at[k]);
        MK_CHECK_INT(t, mk_recovery_probe(f.rec, f.file, &pi), MK_OK);
        MK_CHECK_INT(t, pi.state, MK_REC_CORRUPT);
        MK_CHECK_INT(t, mk_recovery_open(f.rec, f.file, &b, &oi), MK_E_FORMAT);
        MK_CHECK(t, b == NULL && strncmp(mk_last_error(NULL), "RECOVERY_CORRUPT", 16) == 0);
        fx_free(&f);
    }
    {   /* cut short, emptied, replaced by text */
        fx_t f;
        mk_recovery_info pi;
        unsigned char *d = NULL;
        size_t n = 0;
        char rf[2300];
        if (!make_snapshot(t, &f, 2)) { fx_free(&f); return; }
        rec_path(f.rec, f.file, rf, sizeof rf);
        MK_CHECK_INT(t, mk_os_read_all(rf, 1u << 28, &d, &n, NULL), 0);
        MK_CHECK_INT(t, mk_os_write_file(rf, d, n - 1, NULL), 0);
        MK_CHECK_INT(t, mk_recovery_probe(f.rec, f.file, &pi), MK_OK);
        MK_CHECK_INT(t, pi.state, MK_REC_CORRUPT);
        MK_CHECK_INT(t, mk_os_write_file(rf, d, n / 2, NULL), 0);
        MK_CHECK_INT(t, mk_recovery_probe(f.rec, f.file, &pi), MK_OK);
        MK_CHECK_INT(t, pi.state, MK_REC_CORRUPT);
        MK_CHECK_INT(t, mk_os_write_file(rf, "", 0, NULL), 0);
        MK_CHECK_INT(t, mk_recovery_probe(f.rec, f.file, &pi), MK_OK);
        MK_CHECK_INT(t, pi.state, MK_REC_CORRUPT);
        MK_CHECK_INT(t, mk_os_write_file(rf, "not a recovery file at all, but long enough to hold a footer of sixty-four bytes and more", 96, NULL), 0);
        MK_CHECK_INT(t, mk_recovery_probe(f.rec, f.file, &pi), MK_OK);
        MK_CHECK_INT(t, pi.state, MK_REC_CORRUPT);
        free(d);
        fx_free(&f);
    }
    mk_recovery_test(0, 0, 0);
}

/* WP-4.8 (C153 / R19): a recovery file that is there and cannot be read right now is not a damaged file. It may hold the only copy of unsaved work: the probe and the open say
 * "unreadable", nothing is deleted, and the file is offered again as soon as it can be read. A damaged one stays CORRUPT (t_corrupt). */
static void t_unreadable(mk_test *t)
{
    fx_t f;
    mk_session *b = NULL;
    mk_recovery_info pi, oi;
    char rf[2300];
    unsigned char *d0 = NULL, *d1 = NULL;
    size_t n0 = 0, n1 = 0;
    void *hold;
    int round;
    mk_recovery_test(1, 0, 0);
    if (!make_snapshot(t, &f, 2)) { fx_free(&f); mk_recovery_test(0, 0, 0); return; }
    rec_path(f.rec, f.file, rf, sizeof rf);
    MK_CHECK_INT(t, mk_os_read_all(rf, 1u << 28, &d0, &n0, NULL), 0);
    for (round = 0; round < 2; round++) {                      /* 0: held by another program with no sharing (a scanner at start-up); 1: the read fails by a test switch (out of memory, over the limit) */
        hold = NULL;
        if (round == 0) { hold = mk_os_test_hold_open(rf, 2); MK_CHECK(t, hold != NULL); }
        else g_mk_test_hooks.read_fail = 1;
        MK_CHECK_INT(t, mk_recovery_probe(f.rec, f.file, &pi), MK_OK);
        MK_CHECK_INT(t, pi.state, MK_REC_UNREADABLE);
        b = NULL;
        MK_CHECK_INT(t, mk_recovery_open(f.rec, f.file, &b, &oi), MK_E_IO);
        MK_CHECK(t, b == NULL && strncmp(mk_last_error(NULL), "RECOVERY_UNREADABLE", 19) == 0);
        MK_CHECK_INT(t, oi.state, MK_REC_UNREADABLE);
        if (round == 0) mk_os_test_lock_close(hold);
        else g_mk_test_hooks.read_fail = 0;
        MK_CHECK_INT(t, mk_os_exists(rf, NULL, NULL), 1);        /* kept */
        MK_CHECK_INT(t, mk_os_read_all(rf, 1u << 28, &d1, &n1, NULL), 0);
        MK_CHECK_MEM(t, d1, n1, d0, n0);                         /* byte for byte */
        free(d1); d1 = NULL;
        MK_CHECK_INT(t, mk_recovery_probe(f.rec, f.file, &pi), MK_OK);
        MK_CHECK_INT(t, pi.state, MK_REC_READY);                 /* readable again: offered */
    }
    free(d0);
    fx_free(&f);
    mk_recovery_test(0, 0, 0);
}

/* Attempt 1 of the package, kept as a canary (decision 0012): MuPDF's own snapshot and journal, the route the design named. The snapshot opens; the journal does
 * not: pdf_deserialise_journal adds each fragment through pdf_add_journal_fragment, which needs an operation, and the loader starts none. When a MuPDF upgrade makes
 * this test fail, the undo history can be saved and restored again (mk_recover.c, decision 0012). */
static void t_mupdf_journal(mk_test *t)
{
    fx_t f;
    mk_session *a = NULL;
    char snap[1800], jr[1800];
    int id = 0, threw = 0, loaded = 0;
    fz_context *ctx;
    fz_document *doc = NULL;
    fz_stream *stm = NULL;
    char msg[300];
    if (!fx_make(t, &f, 2)) return;
    MK_CHECK_INT(t, mk_open(f.file, NULL, &a), MK_OK);
    if (!a) { fx_free(&f); return; }
    snprintf(snap, sizeof snap, "%s\\snap.pdf", f.dir);
    snprintf(jr, sizeof jr, "%s\\snap.journal", f.dir);
    MK_CHECK_INT(t, mk_annot_add_note(a, 0, 50, 50, "one", &id), MK_OK);
    MK_CHECK_INT(t, mk_annot_add_note(a, 1, 60, 60, "two", &id), MK_OK);
    ctx = a->ctx;
    fz_var(threw);
    fz_try(ctx) {
        pdf_begin_operation(ctx, a->pdf, "t.snapshot");
        pdf_save_journal(ctx, a->pdf, jr);                           /* MuPDF's own calls, as the design named them. The journal goes first: written after the snapshot its */
        pdf_save_snapshot(ctx, a->pdf, snap);                        /* fingerprint covers the section the snapshot made "saved", which a loaded file never matches (second finding) */
        pdf_abandon_operation(ctx, a->pdf);
    }
    fz_catch(ctx) threw = 1;
    MK_CHECK_INT(t, threw, 0);
    msg[0] = '\0';
    threw = 0;
    if (!threw) {
        fz_context *c2 = mk_new_context(0, NULL);
        pdf_document *pdf = NULL;
        fz_var(doc); fz_var(stm); fz_var(pdf); fz_var(loaded);
        if (c2) {
            fz_try(c2) {
                doc = fz_open_document(c2, snap);                    /* the snapshot itself is a good document: both notes are in it */
                pdf = pdf_specifics(c2, doc);
                loaded = pdf ? fz_count_pages(c2, doc) : 0;
                pdf_load_journal(c2, pdf, jr);
            }
            fz_catch(c2) { threw = 1; snprintf(msg, sizeof msg, "%s", fz_caught_message(c2)); }
            if (doc) fz_drop_document(c2, doc);
            fz_drop_context(c2);
        }
    }
    if (!loaded || !threw) fprintf(stderr, "canary: loaded %d threw %d msg [%s]\n", loaded, threw, msg);
    MK_CHECK_INT(t, loaded, 2);
    MK_CHECK_INT(t, threw, 1);
    MK_CHECK(t, strstr(msg, "absent an operation") != NULL);
    mk_close(a);
    mk_os_delete(snap);
    mk_os_delete(jr);
    fx_free(&f);
}

/* The folder: forget, sweep by age, a temp file of a killed write is not a recovery file, size. */
static void t_folder(mk_test *t)
{
    fx_t f;
    mk_session *b = NULL;
    mk_recovery_info pi, oi;
    char rf[2300], tmp[2400];
    int rem = -1, kept = -1, files = 0;
    mk_recovery_test(1, 0, 0);
    if (!make_snapshot(t, &f, 2)) { fx_free(&f); return; }
    rec_path(f.rec, f.file, rf, sizeof rf);
    snprintf(tmp, sizeof tmp, "%s.~mk99999.tmp", rf);
    MK_CHECK_INT(t, mk_os_write_file(tmp, "half a file", 11, NULL), 0);          /* what a kill during a write leaves */
    MK_CHECK_INT(t, mk_recovery_probe(f.rec, f.file, &pi), MK_OK);
    MK_CHECK_INT(t, pi.state, MK_REC_READY);                                      /* the complete file is still the offer */
    MK_CHECK_INT(t, mk_recovery_open(f.rec, f.file, &b, &oi), MK_OK);
    if (b) mk_close(b);
    MK_CHECK(t, mk_recovery_dir_size(f.rec, &files) > 0 && files == 1);           /* the temp file is not counted */
    MK_CHECK_INT(t, mk_recovery_sweep(f.rec, 7, 0, &rem, &kept), MK_OK);          /* a day old is not seven days old; the temp file is too young to go */
    MK_CHECK_INT(t, rem, 0);
    MK_CHECK_INT(t, kept, 2);
    MK_CHECK_INT(t, mk_os_exists(rf, NULL, NULL), 1);
    MK_CHECK_INT(t, mk_recovery_sweep(f.rec, 0, 0, &rem, &kept), MK_OK);          /* every recovery file older than now; the temp file is still too young */
    MK_CHECK_INT(t, rem, 1);
    MK_CHECK_INT(t, kept, 1);
    MK_CHECK_INT(t, mk_os_exists(rf, NULL, NULL), 0);
    MK_CHECK_INT(t, mk_recovery_sweep(f.rec, 7, 1, &rem, &kept), MK_OK);          /* "clear now": everything this module wrote */
    MK_CHECK_INT(t, rem, 1);
    MK_CHECK(t, mk_os_exists(f.rec, NULL, NULL) != 1);                            /* the empty folder goes too (a delete that is still pending reads as "cannot tell") */
    MK_CHECK_INT(t, mk_recovery_probe(f.rec, f.file, &pi), MK_OK);
    MK_CHECK_INT(t, pi.state, MK_REC_NONE);
    MK_CHECK_INT(t, mk_recovery_open(f.rec, f.file, &b, &oi), MK_E_IO);
    MK_CHECK(t, b == NULL && strncmp(mk_last_error(NULL), "RECOVERY_NOT_FOUND", 18) == 0);
    /* forget: the file and the temp files of that document, not another document's */
    fx_free(&f);
    MK_CHECK_INT(t, make_snapshot(t, &f, 2) ? 1 : 0, 1);
    rec_path(f.rec, f.file, rf, sizeof rf);
    snprintf(tmp, sizeof tmp, "%s.~mk99999.tmp", rf);
    MK_CHECK_INT(t, mk_os_write_file(tmp, "half a file", 11, NULL), 0);
    MK_CHECK_INT(t, mk_recovery_forget(f.rec, f.file), 1);
    MK_CHECK_INT(t, mk_os_exists(rf, NULL, NULL), 0);
    MK_CHECK_INT(t, mk_os_exists(tmp, NULL, NULL), 0);
    MK_CHECK_INT(t, mk_recovery_forget(f.rec, f.file), 0);                        /* nothing left: no error */
    mk_recovery_test(0, 0, 0);
    fx_free(&f);
}

/* 1.0.1: a copy whose question was put off ("later"). The next snapshot of the same document replaced it, and a save over the original left it without the file it was made from. */
static int note_count(mk_session *s)
{
    int n = 0;
    fz_try(s->ctx) { pdf_page *p = pdf_load_page(s->ctx, s->pdf, 0); pdf_annot *a; for (a = pdf_first_annot(s->ctx, p); a; a = pdf_next_annot(s->ctx, a)) n++; fz_drop_page(s->ctx, (fz_page *)p); }
    fz_catch(s->ctx) n = -1;
    return n;
}

static int files_in(const char *dir) { int files = 0; mk_recovery_dir_size(dir, &files); return files; }

static mk_session *open_with_notes(mk_test *t, const char *file, int notes)
{
    mk_session *s = NULL;
    int id;
    MK_CHECK_INT(t, mk_open(file, NULL, &s), MK_OK);
    while (s && notes-- > 0) MK_CHECK_INT(t, mk_annot_add_note(s, 0, 50.0f + 20.0f * notes, 50, "later", &id), MK_OK);
    return s;
}

static void t_unanswered(mk_test *t)
{
    fx_t f;
    mk_session *s, *r = NULL;
    mk_recovery_info wi, pi, oi;
    mk_save_opts so;
    char out[1800], first[64], own[64];
    int had;
    mk_recovery_test(1, 0, 0);
    if (!make_snapshot(t, &f, 2)) { fx_free(&f); return; }                      /* one note; the program ended */
    snprintf(out, sizeof out, "%s\\out1.pdf", f.dir);
    MK_CHECK_INT(t, mk_recovery_probe(f.rec, f.file, &pi), MK_OK);
    snprintf(first, sizeof first, "%s", pi.file);

    /* "later", and other work on the file as it is on disk: two notes */
    s = open_with_notes(t, f.file, 2);
    if (!s) { fx_free(&f); return; }
    MK_CHECK_INT(t, mk_recovery_write(s, f.rec, &wi), MK_OK);
    MK_CHECK_INT(t, wi.skipped, MK_REC_WRITTEN);
    MK_CHECK_INT(t, files_in(f.rec), 2);
    MK_CHECK(t, strcmp(wi.file, first) != 0);
    MK_CHECK_INT(t, mk_recovery_write(s, f.rec, &wi), MK_OK);
    MK_CHECK_INT(t, wi.skipped, MK_REC_SKIP_UNCHANGED);
    snprintf(own, sizeof own, "%s", wi.file);
    MK_CHECK_INT(t, mk_recovery_probe(f.rec, f.file, &pi), MK_OK);               /* the newest is asked about first */
    MK_CHECK_INT(t, pi.state, MK_REC_READY);
    MK_CHECK_STR(t, pi.file, own);

    /* everything undone: only the session's own file goes */
    MK_CHECK_INT(t, mk_undo(s), MK_OK); MK_CHECK_INT(t, mk_undo(s), MK_OK);
    MK_CHECK_INT(t, mk_recovery_write(s, f.rec, &wi), MK_OK);
    MK_CHECK_INT(t, wi.skipped, MK_REC_SKIP_CLEAN);
    MK_CHECK_INT(t, files_in(f.rec), 1);
    MK_CHECK_INT(t, mk_recovery_probe(f.rec, f.file, &pi), MK_OK);
    MK_CHECK_STR(t, pi.file, first);
    MK_CHECK_INT(t, pi.state, MK_REC_READY);

    /* the file is saved over: the copy opens all the same, beside the newer file */
    MK_CHECK_INT(t, mk_redo(s), MK_OK); MK_CHECK_INT(t, mk_redo(s), MK_OK);
    MK_CHECK_INT(t, mk_recovery_before_save(s, f.rec, f.file), 0);
    mk_save_opts_init(&so);
    so.allow_overwrite = 1; so.keep_backup = 0;
    MK_CHECK_INT(t, mk_save(s, f.file, &so, NULL, NULL), MK_OK);
    mk_close(s);
    MK_CHECK_INT(t, mk_recovery_probe(f.rec, f.file, &pi), MK_OK);
    MK_CHECK_INT(t, pi.state, MK_REC_SEPARATE);
    MK_CHECK_INT(t, mk_recovery_open(f.rec, f.file, &r, &oi), MK_OK);
    if (r) {
        int id;
        MK_CHECK_INT(t, note_count(r), 1);
        MK_CHECK(t, mk_is_dirty(r));
        MK_CHECK_INT(t, mk_save(r, f.file, &so, NULL, NULL), MK_E_IO);           /* never over the newer one */
        MK_CHECK(t, strncmp(mk_last_error(r), "CHANGED_ON_DISK", 15) == 0);
        MK_CHECK_INT(t, mk_annot_add_note(r, 0, 90, 90, "more", &id), MK_OK);
        MK_CHECK_INT(t, mk_annot_add_note(r, 0, 120, 90, "more", &id), MK_OK);
        MK_CHECK_INT(t, mk_recovery_write(r, f.rec, &wi), MK_OK);                /* its own copies hold the old original too */
        MK_CHECK_INT(t, wi.skipped, MK_REC_WRITTEN);
        MK_CHECK_STR(t, wi.file, first);
        MK_CHECK_INT(t, files_in(f.rec), 1);
        mk_close(r);
        r = NULL;
        MK_CHECK_INT(t, mk_recovery_open(f.rec, f.file, &r, &oi), MK_OK);
        MK_CHECK_INT(t, oi.state, MK_REC_SEPARATE);
        if (r) {
            MK_CHECK_INT(t, note_count(r), 3);
            MK_CHECK_INT(t, mk_save(r, out, &so, NULL, NULL), MK_OK);
            MK_CHECK_INT(t, note_count(r), 3);
            mk_close(r);
        }
    }

    /* a redaction or a clean-up saved over the original takes the copies with it */
    s = open_with_notes(t, f.file, 0);
    if (s) {
        mk_sanitize_opts sa;
        mk_sanitize_opts_init(&sa, MK_SAN_FULL);
        MK_CHECK_INT(t, mk_sanitize(s, &sa, NULL), MK_OK);
        MK_CHECK_INT(t, mk_recovery_write(s, f.rec, &wi), MK_OK);
        MK_CHECK_INT(t, wi.skipped, MK_REC_SKIP_PRIVATE);
        MK_CHECK_INT(t, files_in(f.rec), 1);                                      /* not before the save: it may still be undone */
        MK_CHECK_INT(t, mk_recovery_before_save(s, f.rec, out), 0);               /* under another name the original stays, and so does its copy */
        had = mk_recovery_before_save(s, f.rec, f.file);
        MK_CHECK_INT(t, had, 1);
        MK_CHECK_INT(t, mk_recovery_forget(f.rec, f.file), 1);
        MK_CHECK_INT(t, files_in(f.rec), 0);
        mk_close(s);
    }
    mk_recovery_test(0, 0, 0);
    fx_free(&f);
}

/* Ten files at most for one document; a file of a program that runs is not taken. */
static void t_slots(mk_test *t)
{
    fx_t f;
    mk_recovery_info wi, pi;
    char oldest[64] = "";
    int i;
    mk_recovery_test(1, 0, 0);
    if (!fx_make(t, &f, 1)) return;
    for (i = 0; i < 12; i++) {
        mk_session *s = open_with_notes(t, f.file, 1);
        if (!s) break;
        MK_CHECK_INT(t, mk_recovery_write(s, f.rec, &wi), MK_OK);
        MK_CHECK_INT(t, wi.skipped, MK_REC_WRITTEN);
        if (i == 0) snprintf(oldest, sizeof oldest, "%s", wi.file);
        MK_CHECK_INT(t, files_in(f.rec), i < 10 ? i + 1 : 10);
        if (i == 10) MK_CHECK_STR(t, wi.file, oldest);
        mk_close(s);
        mk_os_sleep_ms(20);
        MK_CHECK_INT(t, mk_recovery_probe(f.rec, f.file, &pi), MK_OK);
        MK_CHECK_STR(t, pi.file, wi.file);
    }
    mk_recovery_test(0, 0, 0);
    MK_CHECK_INT(t, mk_recovery_probe(f.rec, f.file, &pi), MK_OK);
    MK_CHECK_INT(t, pi.state, MK_REC_IN_USE);
    MK_CHECK_INT(t, mk_recovery_forget(f.rec, f.file), 10);
    fx_free(&f);
}

/* 1.0.1: work on a document whose page had a content error before it was opened could not be saved, and a recovered document would have met the same refusal. */
static void t_old_fault(mk_test *t)
{
    fx_t f;
    mk_session *s = NULL, *r = NULL;
    mk_recovery_info wi, oi;
    mk_save_opts so;
    unsigned char *d = NULL;
    size_t n = 0, i;
    char out[1800];
    int id;
    mk_recovery_test(1, 0, 0);
    if (!fx_make(t, &f, 2)) return;
    snprintf(out, sizeof out, "%s\\out1.pdf", f.dir);
    MK_CHECK_INT(t, mk_os_read_all(f.file, 1u << 20, &d, &n, NULL), 0);
    for (i = 0; d && i + 3 < n; i++) if (!memcmp(d + i, " Tj", 3)) { memcpy(d + i, " Qx", 3); break; }       /* an operator that does not exist, the same length */
    MK_CHECK(t, d && i + 3 < n);
    MK_CHECK_INT(t, mk_os_write_file(f.file, d, n, NULL), 0);
    free(d);
    MK_CHECK_INT(t, mk_open(f.file, NULL, &s), MK_OK);
    if (s) {
        MK_CHECK_INT(t, mk_annot_add_note(s, 0, 50, 50, "x", &id), MK_OK);
        MK_CHECK_INT(t, mk_recovery_write(s, f.rec, &wi), MK_OK);
        mk_close(s);
        MK_CHECK_INT(t, mk_recovery_open(f.rec, f.file, &r, &oi), MK_OK);
    }
    if (r) {
        mk_save_opts_init(&so);
        MK_CHECK_INT(t, mk_save(r, out, &so, NULL, NULL), MK_OK);
        MK_CHECK_INT(t, note_count(r), 1);
        mk_close(r);
    }
    mk_recovery_test(0, 0, 0);
    fx_free(&f);
}

const mk_test_case mk_tests_recover[] = {
    { "recover.unanswered", t_unanswered },
    { "recover.slots", t_slots },
    { "recover.old_fault", t_old_fault },
    { "recover.annots", t_annots },
    { "recover.text_edit", t_text },
    { "recover.pages", t_pages },
    { "recover.stamp", t_stamp },
    { "recover.redaction_marks", t_marks },
    { "recover.marks_not_applied", t_marks_not_applied },
    { "recover.mixed_history", t_mixed },
    { "recover.repeat", t_repeat },
    { "recover.chain", t_chain },
    { "recover.skips", t_skips },
    { "recover.original_changed", t_changed },
    { "recover.owner", t_owner },
    { "recover.skips_sanitize", t_skips_sanitize },
    { "recover.corrupt_file", t_corrupt },
    { "recover.unreadable_kept", t_unreadable },
    { "recover.mupdf_journal_load", t_mupdf_journal },
    { "recover.folder", t_folder },
    { NULL, NULL }
};
