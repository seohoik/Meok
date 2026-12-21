/* mk_test_session.c: in-process tests of open, journal, save and render (suite "session", WP-1.1).
 * Files go to a scratch folder under %TEMP% and are removed again; nothing outside it is touched. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_priv.h"

/* A valid n-page PDF (200 x 100 pt, a blue rectangle on each page) with a correct xref, built in memory. */
static size_t build_pdf(char *buf, size_t cap, int pages)
{
    size_t n = 0, xref;
    size_t *off = (size_t *)calloc((size_t)pages * 2 + 4, sizeof *off);
    int i;
    n += (size_t)snprintf(buf + n, cap - n, "%%PDF-1.4\n");
    off[1] = n; n += (size_t)snprintf(buf + n, cap - n, "1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n");
    off[2] = n; n += (size_t)snprintf(buf + n, cap - n, "2 0 obj\n<< /Type /Pages /Count %d /Kids [", pages);
    for (i = 0; i < pages; i++) n += (size_t)snprintf(buf + n, cap - n, "%d 0 R ", 3 + 2 * i);
    n += (size_t)snprintf(buf + n, cap - n, "] >>\nendobj\n");
    for (i = 0; i < pages; i++) {
        const char *content = "0 0 1 rg 10 10 80 40 re f";
        off[3 + 2 * i] = n;
        n += (size_t)snprintf(buf + n, cap - n, "%d 0 obj\n<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 100] /Contents %d 0 R >>\nendobj\n", 3 + 2 * i, 4 + 2 * i);
        off[4 + 2 * i] = n;
        n += (size_t)snprintf(buf + n, cap - n, "%d 0 obj\n<< /Length %d >>\nstream\n%s\nendstream\nendobj\n", 4 + 2 * i, (int)strlen(content), content);
    }
    xref = n;
    n += (size_t)snprintf(buf + n, cap - n, "xref\n0 %d\n0000000000 65535 f \n", 3 + 2 * pages);
    for (i = 1; i < 3 + 2 * pages; i++) n += (size_t)snprintf(buf + n, cap - n, "%010lu 00000 n \n", (unsigned long)off[i]);
    n += (size_t)snprintf(buf + n, cap - n, "trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%lu\n%%%%EOF\n", 3 + 2 * pages, (unsigned long)xref);
    free(off);
    return n;
}

static mk_session *open_n(mk_test *t, int pages, const char *pw)
{
    char pdf[4096];
    size_t n = build_pdf(pdf, sizeof pdf, pages);
    mk_session *s = NULL;
    mk_status st = mk_open_memory(pdf, n, pw, NULL, &s);
    MK_CHECK_INT(t, st, MK_OK);
    return s;
}

static void set_title(fz_context *ctx, mk_session *s, void *arg)
{
    pdf_obj *info = pdf_dict_get(ctx, pdf_trailer(ctx, s->pdf), PDF_NAME(Info));
    if (!pdf_is_dict(ctx, info)) {
        info = pdf_add_new_dict(ctx, s->pdf, 2);
        /* Fetch the trailer again: adding an object can make MuPDF switch to a new trailer copy (a trap for later packages). */
        pdf_dict_put_drop(ctx, pdf_trailer(ctx, s->pdf), PDF_NAME(Info), info);
    }
    pdf_dict_put_text_string(ctx, info, PDF_NAME(Title), (const char *)arg);
}

static const char *get_title(mk_session *s, char *buf, size_t cap)
{
    buf[0] = '\0';
    fz_try(s->ctx) {
        if (pdf_lookup_metadata(s->ctx, s->pdf, "info:Title", buf, cap) < 0) buf[0] = '\0';
    }
    fz_catch(s->ctx) buf[0] = '\0';
    return buf;
}

/* A scratch folder with a Korean name under %TEMP%. Returns the folder path in dir. */
static void scratch(char *dir, size_t cap)
{
    snprintf(dir, cap, "%s\\meok-selftest-%u-%u\\\xed\x95\x9c\xea\xb8\x80", mk_os_temp_dir(), mk_os_pid(), (unsigned)mk_os_now_ms());   /* "한글" */
    mk_os_make_dirs(dir, NULL);
}

/* Deletes dir\name, then dir, then dir's parent (the scratch() folder pair). */
static void rm_tree_one(const char *dir, const char *name)
{
    char p[2400], *cut;
    snprintf(p, sizeof p, "%s\\%s", dir, name);
    mk_os_delete(p);
    mk_os_rmdir(dir);
    snprintf(p, sizeof p, "%s", dir);
    cut = strrchr(p, '\\');
    if (cut) { *cut = '\0'; mk_os_rmdir(p); }
}

/* ------------------------------------------------------------------ tests */

static void t_open_memory(mk_test *t)
{
    mk_session *s = open_n(t, 2, NULL);
    mk_rect r;
    mk_json_out j;
    mk_jv *v;
    if (!s) return;
    MK_CHECK_INT(t, mk_page_count(s), 2);
    MK_CHECK_INT(t, mk_page_box(s, 1, &r), MK_OK);
    MK_CHECK(t, r.x1 - r.x0 == 200 && r.y1 - r.y0 == 100);
    MK_CHECK_INT(t, mk_page_box(s, 2, &r), MK_E_ARG);
    MK_CHECK(t, strncmp(mk_last_error(s), "PAGE_RANGE: ", 12) == 0);
    MK_CHECK_INT(t, s->repaired, 0);
    MK_CHECK_INT(t, mk_can_undo(s), 0);                      /* the journal is on, with nothing in it */
    MK_CHECK_INT(t, mk_is_dirty(s), 0);
    mk_json_init(&j);
    MK_CHECK_INT(t, mk_doc_info(s, &j), MK_OK);
    MK_CHECK(t, mk_json_complete(&j));
    v = mk_json_parse(mk_json_cstr(&j), j.len, NULL, 0);
    MK_CHECK(t, v != NULL);
    if (v) {
        MK_CHECK_INT(t, (long long)mk_jv_num(mk_jv_get(v, "pages")), 2);
        MK_CHECK_INT(t, mk_jv_bool(mk_jv_get(mk_jv_get(v, "journal"), "enabled")), 1);
        MK_CHECK_INT(t, mk_jv_bool(mk_jv_get(mk_jv_get(v, "encryption"), "encrypted")), 0);
        mk_jv_free(v);
    }
    mk_json_free(&j);
    mk_close(s);
}

static void t_open_errors(mk_test *t)
{
    mk_session *s = NULL;
    MK_CHECK_INT(t, mk_open_memory("", 0, NULL, NULL, &s), MK_E_FORMAT);
    MK_CHECK(t, s == NULL && strncmp(mk_last_error(NULL), "NOT_PDF: ", 9) == 0);
    MK_CHECK_INT(t, mk_open_memory("just some text, no header", 25, NULL, NULL, &s), MK_E_FORMAT);
    MK_CHECK(t, strncmp(mk_last_error(NULL), "NOT_PDF: ", 9) == 0);
    MK_CHECK_INT(t, mk_open_memory("%PDF-1.4\n1 0 obj\n<<", 19, NULL, NULL, &s), MK_E_FORMAT);   /* header, then nothing usable */
    MK_CHECK(t, strncmp(mk_last_error(NULL), "DAMAGED: ", 9) == 0);
    MK_CHECK_INT(t, mk_open("C:\\no\\such\\folder\\x.pdf", NULL, &s), MK_E_IO);
    MK_CHECK(t, strncmp(mk_last_error(NULL), "FILE_NOT_FOUND: ", 16) == 0);
}

static void t_journal(mk_test *t)
{
    mk_session *s = open_n(t, 1, NULL);
    char buf[64];
    if (!s) return;
    MK_CHECK_INT(t, mk_run_op(s, "doc.title", set_title, (void *)"first"), MK_OK);
    MK_CHECK_STR(t, get_title(s, buf, sizeof buf), "first");
    MK_CHECK_INT(t, mk_can_undo(s), 1);
    MK_CHECK_INT(t, mk_is_dirty(s), 1);
    MK_CHECK_STR(t, mk_undo_title(s), "doc.title");
    MK_CHECK_INT(t, mk_run_op(s, "doc.title", set_title, (void *)"second"), MK_OK);
    MK_CHECK_STR(t, get_title(s, buf, sizeof buf), "second");
    MK_CHECK_INT(t, mk_undo(s), MK_OK);
    MK_CHECK_STR(t, get_title(s, buf, sizeof buf), "first");
    MK_CHECK_INT(t, mk_can_redo(s), 1);
    MK_CHECK_INT(t, mk_redo(s), MK_OK);
    MK_CHECK_STR(t, get_title(s, buf, sizeof buf), "second");
    MK_CHECK_INT(t, mk_undo(s), MK_OK);
    MK_CHECK_INT(t, mk_undo(s), MK_OK);
    MK_CHECK_STR(t, get_title(s, buf, sizeof buf), "");
    MK_CHECK_INT(t, mk_is_dirty(s), 0);
    MK_CHECK_INT(t, mk_undo(s), MK_E_ARG);                  /* nothing left to undo */
    MK_CHECK(t, strncmp(mk_last_error(s), "NOTHING_TO_UNDO: ", 17) == 0);
    mk_close(s);
}

/* WP-1.20 found from the window: after an operation that threw, later operations succeeded but mk_is_dirty and mk_can_undo said 0, so Save was
 * disabled and closing asked nothing. The cause was mk_run_op reading `begun` after a throw without fz_var (fixed in WP-1.11): the open
 * operation was never abandoned and every later one nested inside it. This pins the behaviour: a failed operation leaves no trace, and the
 * next one is a normal, undoable, dirtying step (lead, 2026-12-18). */
static void throw_inside(fz_context *ctx, mk_session *s, void *arg)
{
    (void)arg;
    set_title(ctx, s, (void *)"half done");                  /* change something first, then fail, as GLYPH_MISSING does */
    fz_throw(ctx, FZ_ERROR_ARGUMENT, "GLYPH_MISSING: test");
}

static void t_journal_after_failure(mk_test *t)
{
    mk_session *s = open_n(t, 1, NULL);
    char buf[64];
    if (!s) return;
    MK_CHECK(t, mk_run_op(s, "doc.fail", throw_inside, NULL) != MK_OK);
    MK_CHECK_STR(t, get_title(s, buf, sizeof buf), "");      /* the half-done change was abandoned */
    MK_CHECK_INT(t, mk_is_dirty(s), 0);
    MK_CHECK_INT(t, mk_can_undo(s), 0);
    MK_CHECK_INT(t, mk_run_op(s, "doc.title", set_title, (void *)"after"), MK_OK);
    MK_CHECK_STR(t, get_title(s, buf, sizeof buf), "after");
    MK_CHECK_INT(t, mk_is_dirty(s), 1);
    MK_CHECK_INT(t, mk_can_undo(s), 1);
    MK_CHECK_STR(t, mk_undo_title(s), "doc.title");
    MK_CHECK_INT(t, mk_run_op(s, "doc.fail", throw_inside, NULL) != MK_OK, 1);   /* a second failure after a good step */
    MK_CHECK_STR(t, get_title(s, buf, sizeof buf), "after");
    MK_CHECK_INT(t, mk_undo(s), MK_OK);
    MK_CHECK_STR(t, get_title(s, buf, sizeof buf), "");
    MK_CHECK_INT(t, mk_is_dirty(s), 0);
    mk_close(s);
}

static void t_save_roundtrip(mk_test *t)
{
    char dir[1024], target[1100], buf[64];
    mk_session *s = open_n(t, 3, NULL), *r = NULL;
    mk_save_opts o;
    mk_json_out rep;
    mk_status st;
    if (!s) return;
    scratch(dir, sizeof dir);
    snprintf(target, sizeof target, "%s\\out.pdf", dir);
    MK_CHECK_INT(t, mk_run_op(s, "doc.title", set_title, (void *)"saved title"), MK_OK);
    mk_save_opts_init(&o);
    mk_json_init(&rep);
    st = mk_save(s, target, &o, &rep, NULL);
    MK_CHECK_INT(t, st, MK_OK);
    if (st != MK_OK) MK_CHECK_STR(t, mk_last_error(s), "(no error)");
    MK_CHECK(t, mk_json_complete(&rep));
    mk_json_free(&rep);
    MK_CHECK_INT(t, mk_os_exists(target, NULL, NULL), 1);
    MK_CHECK_INT(t, mk_can_undo(s), 0);                      /* step 7: the journal starts empty after a save */
    MK_CHECK_INT(t, mk_is_dirty(s), 0);
    MK_CHECK_STR(t, get_title(s, buf, sizeof buf), "saved title");
    MK_CHECK_INT(t, mk_page_count(s), 3);
    MK_CHECK(t, s->path && strstr(s->path, "out.pdf") != NULL);
    st = mk_open(target, NULL, &r);                          /* what is on disk reads back */
    MK_CHECK_INT(t, st, MK_OK);
    if (st != MK_OK) MK_CHECK_STR(t, mk_last_error(NULL), "(no error)");
    if (r) {
        MK_CHECK_INT(t, mk_page_count(r), 3);
        MK_CHECK_STR(t, get_title(r, buf, sizeof buf), "saved title");
        MK_CHECK_INT(t, r->repaired, 0);
        mk_close(r);
    }
    st = mk_save(s, target, &o, NULL, NULL);                 /* target exists, no consent */
    MK_CHECK_INT(t, st, MK_E_ARG);
    MK_CHECK(t, strncmp(mk_last_error(s), "TARGET_EXISTS: ", 15) == 0);
    o.allow_overwrite = 1;
    MK_CHECK_INT(t, mk_save(s, target, &o, NULL, NULL), MK_OK);
    MK_CHECK_INT(t, mk_os_exists(target, NULL, NULL), 1);
    {
        char tmp[1200];
        snprintf(tmp, sizeof tmp, "%s.~mk*.tmp", target);
        MK_CHECK_INT(t, mk_os_glob_exists(tmp), 0);    /* step 6: no temp file left behind */
    }
        mk_close(s);
    rm_tree_one(dir, "out.pdf");
}

static void t_save_failure_keeps_original(mk_test *t)
{
    char dir[1024], target[1100], buf[64];
    mk_session *s = open_n(t, 2, NULL);
    mk_save_opts o;
    unsigned char *before = NULL, *after = NULL;
    size_t nb = 0, na = 0;
    mk_status st;
    if (!s) return;
    scratch(dir, sizeof dir);
    snprintf(target, sizeof target, "%s\\keep.pdf", dir);
    mk_save_opts_init(&o);
    MK_CHECK_INT(t, mk_save(s, target, &o, NULL, NULL), MK_OK);
    MK_CHECK_INT(t, mk_os_read_all(target, 1 << 20, &before, &nb, NULL), 0);
    MK_CHECK_INT(t, mk_run_op(s, "doc.title", set_title, (void *)"unsaved"), MK_OK);
    o.allow_overwrite = 1;
    g_mk_test_hooks.fail_validate = 1;                       /* T-IO-02 in process */
    st = mk_save(s, target, &o, NULL, NULL);
    memset(&g_mk_test_hooks, 0, sizeof g_mk_test_hooks);
    MK_CHECK_INT(t, st, MK_E_VERIFY_FAILED);
    MK_CHECK(t, strncmp(mk_last_error(s), "VALIDATION_FAILED: ", 19) == 0);
    MK_CHECK_INT(t, mk_os_read_all(target, 1 << 20, &after, &na, NULL), 0);
    MK_CHECK_MEM(t, after, na, before, nb);                  /* the original is byte-identical */
    {
        char tmp[1200];
        snprintf(tmp, sizeof tmp, "%s.~mk*.tmp", target);
        MK_CHECK_INT(t, mk_os_glob_exists(tmp), 0);
    }
    /* The session is exactly where it was: edit present, undoable, still saveable. */
    MK_CHECK_STR(t, get_title(s, buf, sizeof buf), "unsaved");
    MK_CHECK_INT(t, mk_can_undo(s), 1);
    MK_CHECK_INT(t, mk_is_dirty(s), 1);
    MK_CHECK_INT(t, mk_page_count(s), 2);
    MK_CHECK_INT(t, mk_save(s, target, &o, NULL, NULL), MK_OK);
    MK_CHECK_STR(t, get_title(s, buf, sizeof buf), "unsaved");
    free(before);
    free(after);
    mk_close(s);
    rm_tree_one(dir, "keep.pdf");
}

static void t_save_encrypt(mk_test *t)
{
    char dir[1024], target[1100];
    mk_session *s = open_n(t, 1, NULL), *r = NULL;
    mk_save_opts o;
    if (!s) return;
    scratch(dir, sizeof dir);
    snprintf(target, sizeof target, "%s\\enc.pdf", dir);
    mk_save_opts_init(&o);
    o.encrypt = MK_ENC_AES256;
    snprintf(o.user_pw, sizeof o.user_pw, "%s", "user-pw");
    snprintf(o.owner_pw, sizeof o.owner_pw, "%s", "owner-pw");
    o.permissions = PDF_PERM_PRINT;
    MK_CHECK_INT(t, mk_save(s, target, &o, NULL, NULL), MK_OK);
    MK_CHECK_INT(t, s->encrypted, 1);                        /* the session reloaded the encrypted bytes */
    MK_CHECK_INT(t, mk_open(target, NULL, &r), MK_E_PASSWORD);
    MK_CHECK(t, strncmp(mk_last_error(NULL), "PASSWORD_REQUIRED: ", 19) == 0);
    MK_CHECK_INT(t, mk_open(target, "nope", &r), MK_E_PASSWORD);
    MK_CHECK(t, strncmp(mk_last_error(NULL), "PASSWORD_WRONG: ", 16) == 0);
    MK_CHECK_INT(t, mk_open(target, "user-pw", &r), MK_OK);
    if (r) { MK_CHECK_INT(t, r->auth & 4, 0); MK_CHECK_INT(t, r->auth & 2, 2); mk_close(r); r = NULL; }
    MK_CHECK_INT(t, mk_open(target, "owner-pw", &r), MK_OK);
    if (r) { MK_CHECK_INT(t, r->auth & 4, 4); mk_close(r); r = NULL; }
    mk_close(s);
    rm_tree_one(dir, "enc.pdf");
}

static size_t units(const char *u8)                         /* characters of a BMP-only UTF-8 string */
{
    size_t n = 0;
    for (; *u8; u8++) if (((unsigned char)*u8 & 0xC0) != 0x80) n++;
    return n;
}

static void t_long_korean_path(mk_test *t)
{
    char dir[1800], target[1900], seg[128];
    mk_session *s = open_n(t, 1, NULL), *r = NULL;
    mk_save_opts o;
    mk_oserr e;
    size_t baselen;
    int i;
    if (!s) return;
    snprintf(dir, sizeof dir, "%s\\meok-selftest-long-%u-%u", mk_os_temp_dir(), mk_os_pid(), (unsigned)mk_os_now_ms());
    seg[0] = '\0';
    for (i = 0; i < 10; i++) strcat(seg, "\xea\xb0\x80\xeb\x82\x98\xeb\x8b\xa4");     /* 30 Hangul syllables per folder name */
    baselen = strlen(dir);
    while (units(dir) < 300 - 6) { strcat(dir, "\\"); strcat(dir, seg); }
    snprintf(target, sizeof target, "%s\\x.pdf", dir);
    MK_CHECK(t, units(target) >= 300);                       /* T-IO-06: the path really is at least 300 characters */
    MK_CHECK_INT(t, mk_os_make_dirs(dir, &e), 0);
    mk_save_opts_init(&o);
    MK_CHECK_INT(t, mk_save(s, target, &o, NULL, NULL), MK_OK);
    MK_CHECK_INT(t, mk_open(target, NULL, &r), MK_OK);
    if (r) { MK_CHECK_INT(t, mk_page_count(r), 1); mk_close(r); }
    mk_close(s);
    mk_os_delete(target);
    for (;;) {                                               /* remove the nested folders, deepest first, down to the base folder */
        char *cut = strrchr(dir, '\\');
        size_t n = strlen(dir);
        mk_os_rmdir(dir);
        if (n <= baselen || !cut) break;
        *cut = '\0';
    }
}

static void t_damaged_source(mk_test *t)
{
    char dir[1024], src[1200], other[1200], dotted[1300], upper[1300], shortp[1300], pdf[4096], *x;
    size_t n = build_pdf(pdf, sizeof pdf, 2), i;
    mk_session *s = NULL, *r = NULL;
    mk_save_opts o;
    unsigned char *before = NULL, *after = NULL;
    size_t nb = 0, na = 0;
    mk_status st;
    scratch(dir, sizeof dir);
    snprintf(src, sizeof src, "%s\\damaged source with a long name.pdf", dir);
    snprintf(other, sizeof other, "%s\\clean copy.pdf", dir);
    x = strstr(pdf, "\nxref\n");                              /* spoil the cross-reference keyword: MuPDF has to repair the file */
    MK_CHECK(t, x != NULL);
    if (!x) return;
    memcpy(x + 1, "xrex", 4);
    MK_CHECK_INT(t, mk_os_write_file(src, pdf, n, NULL), 0);
    MK_CHECK_INT(t, mk_open(src, NULL, &s), MK_OK);
    if (!s) { mk_os_delete(src); mk_os_rmdir(dir); return; }
    MK_CHECK_INT(t, s->repaired, 1);
    MK_CHECK_INT(t, mk_os_read_all(src, 1 << 20, &before, &nb, NULL), 0);
    mk_save_opts_init(&o);
    o.allow_overwrite = 1;                                   /* consent does not matter: this file is never overwritten */
    /* the same file under four spellings: as opened, ".\name", another case, the 8.3 short name */
    snprintf(dotted, sizeof dotted, "%s\\.\\damaged source with a long name.pdf", dir);
    snprintf(upper, sizeof upper, "%s\\DAMAGED SOURCE WITH A LONG NAME.PDF", dir);
    MK_CHECK_INT(t, mk_os_test_short_path(src, shortp, sizeof shortp), 0);
    MK_CHECK(t, strlen(shortp) < strlen(src) && strstr(shortp, "~") != NULL);
    {
        const char *spell[4];
        spell[0] = src; spell[1] = dotted; spell[2] = upper; spell[3] = shortp;
        for (i = 0; i < 4; i++) {
            st = mk_save(s, spell[i], &o, NULL, NULL);
            MK_CHECK_INT(t, st, MK_E_PERMISSION);
            MK_CHECK(t, strncmp(mk_last_error(s), "DAMAGED_SOURCE: ", 16) == 0);
        }
    }
    MK_CHECK_INT(t, mk_os_read_all(src, 1 << 20, &after, &na, NULL), 0);
    MK_CHECK_MEM(t, after, na, before, nb);                  /* byte-identical */
    {
        char tmp[1300];
        snprintf(tmp, sizeof tmp, "%s.~mk*.tmp", src);
        MK_CHECK_INT(t, mk_os_glob_exists(tmp), 0);   /* refused before anything was written */
    }
    MK_CHECK(t, mk_error_text_ko("DAMAGED_SOURCE") != NULL && strlen(mk_error_text_ko("DAMAGED_SOURCE")) > 20);
    /* saving elsewhere works, and what it writes needs no repair */
    MK_CHECK_INT(t, mk_save(s, other, &o, NULL, NULL), MK_OK);
    MK_CHECK_INT(t, s->repaired, 0);                         /* the session now holds the clean file */
    MK_CHECK_INT(t, mk_open(other, NULL, &r), MK_OK);
    if (r) { MK_CHECK_INT(t, r->repaired, 0); MK_CHECK_INT(t, mk_page_count(r), 2); mk_close(r); }
    /* the damaged original stays protected for the life of the session */
    MK_CHECK_INT(t, mk_save(s, src, &o, NULL, NULL), MK_E_PERMISSION);
    MK_CHECK(t, strncmp(mk_last_error(s), "DAMAGED_SOURCE: ", 16) == 0);
    MK_CHECK_INT(t, mk_save(s, other, &o, NULL, NULL), MK_OK);   /* the new path is the session's own file now */
    free(before);
    free(after);
    mk_close(s);
    rm_tree_one(dir, "clean copy.pdf");
    mk_os_delete(src);                                       /* rm_tree_one removed the folders only if empty: now they are */
    mk_os_rmdir(dir);
    {
        char *cut = strrchr(dir, '\\');
        if (cut) { *cut = '\0'; mk_os_rmdir(dir); }
    }
}

static void t_render(mk_test *t)
{
    mk_session *s = open_n(t, 1, NULL);
    void *dl = NULL, *cc;
    unsigned char *px = NULL;
    int w = 0, h = 0;
    mk_rect none = { 0, 0, 0, 0 }, clip = { 0, 0, 100, 50 };
    if (!s) return;
    MK_CHECK_INT(t, mk_page_display_list(s, 0, &dl), MK_OK);
    MK_CHECK_INT(t, mk_page_display_list(s, 1, &dl), MK_E_ARG);
    MK_CHECK_INT(t, mk_page_display_list(s, 0, &dl), MK_OK);
    cc = mk_context_clone(s);
    MK_CHECK(t, cc != NULL && dl != NULL);
    if (cc && dl) {
        MK_CHECK_INT(t, mk_render_list(cc, dl, 1.0f, 0, none, &w, &h, &px, NULL), MK_OK);
        MK_CHECK_INT(t, w, 200);
        MK_CHECK_INT(t, h, 100);
        if (px) {
            /* the blue rectangle 10..90 x 10..50 from the PDF's bottom-left: page y 50..90 from the top */
            const unsigned char *in = px + ((size_t)70 * w + 50) * 4, *out = px + ((size_t)5 * w + 5) * 4;
            MK_CHECK(t, in[0] == 255 && in[1] == 0 && in[2] == 0 && in[3] == 255);      /* B, G, R, A: blue */
            MK_CHECK(t, out[0] == 255 && out[1] == 255 && out[2] == 255 && out[3] == 255);   /* white paper */
            mk_free(px);
        }
        MK_CHECK_INT(t, mk_render_list(cc, dl, 2.0f, 0, none, &w, &h, &px, NULL), MK_OK);
        MK_CHECK(t, w == 400 && h == 200);
        mk_free(px);
        MK_CHECK_INT(t, mk_render_list(cc, dl, 1.0f, 90, none, &w, &h, &px, NULL), MK_OK);
        MK_CHECK(t, w == 100 && h == 200);                   /* rotated a quarter turn */
        mk_free(px);
        MK_CHECK_INT(t, mk_render_list(cc, dl, 1.0f, 0, clip, &w, &h, &px, NULL), MK_OK);
        MK_CHECK(t, w == 100 && h == 50);                    /* a tile of the page */
        mk_free(px);
        MK_CHECK_INT(t, mk_render_list(cc, dl, 0.0f, 0, none, &w, &h, &px, NULL), MK_E_ARG);
    }
    mk_context_free(cc);
    mk_display_list_free(s, dl);
    mk_close(s);
}

const mk_test_case mk_tests_session[] = {
    { "session.open.memory", t_open_memory },
    { "session.open.errors", t_open_errors },
    { "session.journal.undo", t_journal },
    { "session.journal.after_failure", t_journal_after_failure },
    { "session.save.roundtrip", t_save_roundtrip },
    { "session.save.failure_keeps_original", t_save_failure_keeps_original },
    { "session.save.encrypt", t_save_encrypt },
    { "session.save.long_korean_path", t_long_korean_path },
    { "session.save.damaged_source", t_damaged_source },
    { "session.render.list", t_render },
    { NULL, NULL }
};
