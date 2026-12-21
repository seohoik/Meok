/* mk_test_save.c: in-process tests of "never lose a file" (suite "save", WP-4.8, carried C150 to C153 and R20).
 *
 *   save.stamp.compare           what the stamp of a file notices (size, time, file index) and what it does not
 *   save.changed_on_disk         a file that another program changed while it was open is never overwritten: three kinds of change, at three moments of the save
 *   save.backup.names            backups never overwrite each other, long names are shortened, a failed replace removes only the backup it made
 *   save.atomic.write            the report and the comments export are written to a temp file and replaced: a reader that has the old file open still reads the old one
 *
 * Files go to a scratch folder under %TEMP% and are removed again. The test switches that the CLI sets (mk_test_hooks) are set here by hand and always cleared. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_priv.h"
#include "mk_verify.h"

/* A valid n-page PDF (200 x 100 pt) with a correct xref, built in memory (as mk_test_session.c does; the bytes differ with `tag`, so that two files are two files). */
static size_t build_pdf(char *buf, size_t cap, int pages, const char *tag)
{
    size_t n = 0, xref;
    size_t *off = (size_t *)calloc((size_t)pages * 2 + 4, sizeof *off);
    int i;
    n += (size_t)snprintf(buf + n, cap - n, "%%PDF-1.4\n%% %s\n", tag);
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

static void set_title(fz_context *ctx, mk_session *s, void *arg)
{
    pdf_obj *info = pdf_dict_get(ctx, pdf_trailer(ctx, s->pdf), PDF_NAME(Info));
    if (!pdf_is_dict(ctx, info)) {
        info = pdf_add_new_dict(ctx, s->pdf, 2);
        pdf_dict_put_drop(ctx, pdf_trailer(ctx, s->pdf), PDF_NAME(Info), info);
    }
    pdf_dict_put_text_string(ctx, info, PDF_NAME(Title), (const char *)arg);
}

static void scratch(char *dir, size_t cap)
{
    snprintf(dir, cap, "%s\\meok-selftest-save-%u-%u", mk_os_temp_dir(), mk_os_pid(), (unsigned)mk_os_now_ms());
    mk_os_make_dirs(dir, NULL);
}

typedef struct { int n; char names[40][300]; } flist;
static void collect(void *user, const char *name, unsigned long long size, unsigned long long mtime)
{
    flist *l = (flist *)user;
    (void)size; (void)mtime;
    if (l->n < 40) snprintf(l->names[l->n++], sizeof l->names[0], "%s", name);
}
static int count_files(const char *dir, flist *l)
{
    flist local;
    flist *p = l ? l : &local;
    memset(p, 0, sizeof *p);
    mk_os_list_files(dir, collect, p);
    return p->n;
}

/* Removes every file of dir, then dir (a scratch folder holds a few files and at most one level of folders). */
static void rm_dir(const char *dir)
{
    flist l;
    int i;
    char p[2400];
    count_files(dir, &l);
    for (i = 0; i < l.n; i++) { snprintf(p, sizeof p, "%s\\%s", dir, l.names[i]); mk_os_delete(p); }
    mk_os_rmdir(dir);
}

static int file_is(const char *path, const void *want, size_t n)
{
    unsigned char *d = NULL;
    size_t got = 0;
    int same;
    if (mk_os_read_all(path, 1u << 24, &d, &got, NULL) != 0) return 0;
    same = got == n && (n == 0 || memcmp(d, want, n) == 0);
    free(d);
    return same;
}

static int save_hooks_clear(void) { memset(&g_mk_test_hooks, 0, sizeof g_mk_test_hooks); return 0; }

/* ------------------------------------------------------------------ the stamp */

static void t_stamp(mk_test *t)
{
    char dir[1100], f[1200], pdf[4096];
    size_t n = build_pdf(pdf, sizeof pdf, 2, "stamp");
    mk_filestamp a, b, z;
    int k;
    scratch(dir, sizeof dir);
    snprintf(f, sizeof f, "%s\\a.pdf", dir);
    MK_CHECK_INT(t, mk_os_write_file(f, pdf, n, NULL), 0);
    MK_CHECK_INT(t, mk_os_file_stamp(f, &a), 0);
    MK_CHECK(t, a.valid && a.size == n && a.mtime_ft != 0);
    MK_CHECK_INT(t, mk_os_file_stamp(f, &b), 0);
    MK_CHECK_INT(t, mk_filestamp_same(&a, &b), 1);                         /* looking changes nothing */
    for (k = 1; k <= 3; k++) {                                              /* append a byte, move the time only, replace by a copy with the same size and time */
        mk_os_write_file(f, pdf, n, NULL);
        MK_CHECK_INT(t, mk_os_file_stamp(f, &a), 0);
        mk_os_test_mutate(f, k);
        MK_CHECK_INT(t, mk_os_file_stamp(f, &b), 0);
        if (k == 3) MK_CHECK(t, a.size == b.size && a.mtime_ft == b.mtime_ft);        /* the swap keeps size and time: only the file index tells */
        if (k == 3 && a.idx_hi == 0 && a.idx_lo == 0) continue;                       /* a volume without file indexes cannot show it */
        MK_CHECK_INT(t, mk_filestamp_same(&a, &b), 0);
    }
    z = a;                                                                  /* no file index: size and time decide alone */
    z.idx_hi = z.idx_lo = 0;
    b = z;
    b.vol ^= 1; b.idx_lo = 77;
    MK_CHECK_INT(t, mk_filestamp_same(&z, &b), 1);
    b.mtime_ft += 1;
    MK_CHECK_INT(t, mk_filestamp_same(&z, &b), 0);
    memset(&b, 0, sizeof b);
    MK_CHECK_INT(t, mk_filestamp_same(&a, &b), 0);                          /* a file that could not be examined is never "the same" */
    snprintf(f, sizeof f, "%s\\none.pdf", dir);
    MK_CHECK_INT(t, mk_os_file_stamp(f, &b), -1);
    MK_CHECK_INT(t, b.valid, 0);
    rm_dir(dir);
}

/* ------------------------------------------------------------------ a file changed on disk is not overwritten */

static mk_session *open_file(mk_test *t, const char *path, const char *title)
{
    mk_session *s = NULL;
    mk_status st = mk_open(path, NULL, &s);
    MK_CHECK_INT(t, st, MK_OK);
    if (s && title) MK_CHECK_INT(t, mk_run_op(s, "doc.title", set_title, (void *)title), MK_OK);
    return s;
}

static void expect_refused(mk_test *t, mk_session *s, const char *target)
{
    mk_save_opts o;
    mk_status st;
    mk_save_opts_init(&o);
    o.allow_overwrite = 1;
    o.keep_locked_copy = 0;
    st = mk_save(s, target, &o, NULL, NULL);
    MK_CHECK_INT(t, st, MK_E_IO);
    MK_CHECK(t, strncmp(mk_last_error(s), "CHANGED_ON_DISK: ", 17) == 0);
}

static void t_changed_on_disk(mk_test *t)
{
    char dir[1100], f[1200], g[1200], tmp[1300], data[1200], bk[1300], pdf[4096], want[4200];
    size_t n = build_pdf(pdf, sizeof pdf, 3, "changed");
    int kind, at;
    mk_session *s;
    mk_save_opts o;
    const int ats[] = { 0, MK_CP_FLUSHED, MK_CP_BACKUP };                   /* 0: before the save began (start) */
    char saved_dir[1100];
    snprintf(saved_dir, sizeof saved_dir, "%s", mk_global_data_dir());
    scratch(dir, sizeof dir);
    snprintf(f, sizeof f, "%s\\doc.pdf", dir);
    snprintf(g, sizeof g, "%s\\other.pdf", dir);
    snprintf(tmp, sizeof tmp, "%s\\*.~mkmeok-*.tmp", dir);
    snprintf(data, sizeof data, "%s\\data", dir);
    mk_os_make_dirs(data, NULL);
    snprintf(bk, sizeof bk, "%s\\backup", data);
    mk_global_init(data);

    /* a file nobody touched is saved over, again and again (the stamp follows our own saves) */
    mk_os_write_file(f, pdf, n, NULL);
    s = open_file(t, f, "one");
    if (s) {
        mk_save_opts_init(&o);
        o.allow_overwrite = 1; o.keep_backup = 1;
        MK_CHECK_INT(t, mk_save(s, f, &o, NULL, NULL), MK_OK);
        MK_CHECK_INT(t, mk_run_op(s, "doc.title", set_title, (void *)"two"), MK_OK);
        MK_CHECK_INT(t, mk_save(s, f, &o, NULL, NULL), MK_OK);
        mk_close(s);
    }

    for (at = 0; at < 3; at++) {
        for (kind = 1; kind <= 3; kind++) {
            flist l;
            mk_os_write_file(f, pdf, n, NULL);
            rm_dir(bk);
            memcpy(want, pdf, n);
            if (kind == 1) { want[n] = '\n'; }
            s = open_file(t, f, "edited");
            if (!s) continue;
            if (ats[at] == 0) mk_os_test_mutate(f, kind);
            else { g_mk_test_hooks.mutate_at = ats[at]; g_mk_test_hooks.mutate_kind = kind; }
            mk_save_opts_init(&o);
            o.allow_overwrite = 1; o.keep_backup = 1; o.keep_locked_copy = 0;
            MK_CHECK_INT(t, mk_save(s, f, &o, NULL, NULL), MK_E_IO);
            MK_CHECK(t, strncmp(mk_last_error(s), "CHANGED_ON_DISK: ", 17) == 0);
            save_hooks_clear();
            MK_CHECK(t, file_is(f, want, n + (kind == 1 ? 1 : 0)));                 /* the other program's file is exactly as it was left */
            MK_CHECK_INT(t, mk_os_glob_exists(tmp), 0);                             /* no temp file */
            MK_CHECK_INT(t, count_files(bk, &l), 0);                                /* no backup of a file that was not replaced */
            MK_CHECK_INT(t, mk_is_dirty(s), 1);                                     /* the work is still in the window */
            /* Save As under a new name is the way out; afterwards the session follows the new file */
            mk_os_delete(g);
            MK_CHECK_INT(t, mk_save(s, g, &o, NULL, NULL), MK_OK);
            MK_CHECK_INT(t, mk_os_exists(g, NULL, NULL), 1);
            MK_CHECK_INT(t, mk_run_op(s, "doc.title", set_title, (void *)"again"), MK_OK);
            MK_CHECK_INT(t, mk_save(s, g, &o, NULL, NULL), MK_OK);
            mk_close(s);
        }
    }

    /* a file that another program changed AFTER this session saved it: refused as well */
    mk_os_write_file(f, pdf, n, NULL);
    s = open_file(t, f, "first");
    if (s) {
        mk_save_opts_init(&o);
        o.allow_overwrite = 1;
        MK_CHECK_INT(t, mk_save(s, f, &o, NULL, NULL), MK_OK);
        mk_os_test_mutate(f, 1);
        MK_CHECK_INT(t, mk_run_op(s, "doc.title", set_title, (void *)"second"), MK_OK);
        expect_refused(t, s, f);
        mk_close(s);
    }

    /* a target that is not the session's own file: it is compared with what it was when the save began, so a change during the write is caught */
    mk_os_write_file(f, pdf, n, NULL);
    mk_os_write_file(g, pdf, n, NULL);
    s = open_file(t, f, "other");
    if (s) {
        g_mk_test_hooks.mutate_at = MK_CP_FLUSHED;
        g_mk_test_hooks.mutate_kind = 1;
        expect_refused(t, s, g);
        save_hooks_clear();
        memcpy(want, pdf, n);
        want[n] = '\n';
        MK_CHECK(t, file_is(g, want, n + 1));                                  /* the other program's byte is there: the file was left alone */
        mk_close(s);
    }

    /* a file that vanished meanwhile has nothing to overwrite: the save writes it */
    mk_os_write_file(f, pdf, n, NULL);
    s = open_file(t, f, "gone");
    if (s) {
        mk_os_delete(f);
        mk_save_opts_init(&o);
        o.allow_overwrite = 1;
        MK_CHECK_INT(t, mk_save(s, f, &o, NULL, NULL), MK_OK);
        MK_CHECK_INT(t, mk_os_exists(f, NULL, NULL), 1);
        mk_close(s);
    }
    mk_global_init(saved_dir[0] ? saved_dir : NULL);
    rm_dir(bk);
    rm_dir(data);
    rm_dir(dir);
}

/* ------------------------------------------------------------------ backups */

static void t_backup_names(mk_test *t)
{
    char dir[1100], a[1200], b[1200], data[1200], bk[1300], pdf1[4096], pdf2[4096], long_name[400], longp[1500], foreign[1500];
    size_t n1 = build_pdf(pdf1, sizeof pdf1, 2, "first original"), n2 = build_pdf(pdf2, sizeof pdf2, 3, "second original");
    flist l;
    int i, found1 = 0, found2 = 0, round;
    mk_save_opts o;
    mk_session *s;
    char saved_dir[1100];
    snprintf(saved_dir, sizeof saved_dir, "%s", mk_global_data_dir());
    scratch(dir, sizeof dir);
    snprintf(data, sizeof data, "%s\\data", dir);
    snprintf(bk, sizeof bk, "%s\\backup", data);
    mk_os_make_dirs(data, NULL);
    mk_global_init(data);
    snprintf(a, sizeof a, "%s\\a", dir); mk_os_make_dirs(a, NULL);
    snprintf(b, sizeof b, "%s\\b", dir); mk_os_make_dirs(b, NULL);
    snprintf(a, sizeof a, "%s\\a\\same.pdf", dir);
    snprintf(b, sizeof b, "%s\\b\\same.pdf", dir);
    mk_os_write_file(a, pdf1, n1, NULL);
    mk_os_write_file(b, pdf2, n2, NULL);
    g_mk_test_hooks.backup_stamp = "20261221-120000";                        /* every backup of this test is made in "the same second" */
    for (round = 0; round < 3; round++) {                                    /* six saves of two files with one name */
        const char *p[2] = { a, b };
        for (i = 0; i < 2; i++) {
            s = NULL;
            MK_CHECK_INT(t, mk_open(p[i], NULL, &s), MK_OK);
            if (!s) continue;
            mk_run_op(s, "doc.title", set_title, (void *)"round");
            mk_save_opts_init(&o);
            o.allow_overwrite = 1; o.keep_backup = 1;
            MK_CHECK_INT(t, mk_save(s, p[i], &o, NULL, NULL), MK_OK);
            mk_close(s);
        }
    }
    save_hooks_clear();
    MK_CHECK_INT(t, count_files(bk, &l), 6);                                  /* one backup per save */
    for (i = 0; i < l.n; i++) {
        char p[1700];
        snprintf(p, sizeof p, "%s\\%s", bk, l.names[i]);
        if (file_is(p, pdf1, n1)) found1 = 1;
        if (file_is(p, pdf2, n2)) found2 = 1;
        MK_CHECK(t, strncmp(l.names[i], "20261221-120000", 15) == 0 && strstr(l.names[i], "same.pdf") != NULL);
    }
    MK_CHECK(t, found1 && found2);                                            /* both originals are still in the backups: the first copy of one name did not take the other's place */

    /* a name of 250 UTF-16 units: the backup name is shortened as the temp name is, so that the copy can be made */
    rm_dir(bk);
    memset(long_name, 'n', 246);
    strcpy(long_name + 246, ".pdf");
    snprintf(longp, sizeof longp, "%s\\%s", dir, long_name);
    mk_os_write_file(longp, pdf1, n1, NULL);
    s = NULL;
    MK_CHECK_INT(t, mk_open(longp, NULL, &s), MK_OK);
    if (s) {
        mk_run_op(s, "doc.title", set_title, (void *)"long");
        mk_save_opts_init(&o);
        o.allow_overwrite = 1; o.keep_backup = 1;
        MK_CHECK_INT(t, mk_save(s, longp, &o, NULL, NULL), MK_OK);
        mk_close(s);
    }
    MK_CHECK_INT(t, count_files(bk, &l), 1);
    if (l.n == 1) {
        char p[1700];
        snprintf(p, sizeof p, "%s\\%s", bk, l.names[0]);
        MK_CHECK(t, strlen(l.names[0]) <= 255 && strlen(l.names[0]) >= 100);
        MK_CHECK(t, file_is(p, pdf1, n1));
    }

    /* a save that fails at the replace removes the backup it made and no other save's: a file of the same stamp and name is there already */
    rm_dir(bk);
    mk_os_make_dirs(bk, NULL);
    snprintf(foreign, sizeof foreign, "%s\\20261221-120000_same.pdf", bk);
    mk_os_write_file(foreign, "another save's backup", 21, NULL);
    mk_os_write_file(a, pdf1, n1, NULL);
    s = NULL;
    MK_CHECK_INT(t, mk_open(a, NULL, &s), MK_OK);
    if (s) {
        mk_run_op(s, "doc.title", set_title, (void *)"fails");
        mk_save_opts_init(&o);
        o.allow_overwrite = 1; o.keep_backup = 1; o.keep_locked_copy = 0;
        g_mk_test_hooks.backup_stamp = "20261221-120000";
        g_mk_test_hooks.replace_fail = 1177;
        g_mk_test_hooks.replace_nomove = 1;
        MK_CHECK_INT(t, mk_save(s, a, &o, NULL, NULL), MK_E_IO);
        MK_CHECK(t, strncmp(mk_last_error(s), "TEMP_LOCKED: ", 13) == 0);
        save_hooks_clear();
        MK_CHECK(t, file_is(a, pdf1, n1));                                    /* the original is there */
        MK_CHECK(t, file_is(foreign, "another save's backup", 21));
        MK_CHECK_INT(t, count_files(bk, &l), 1);                              /* its own copy was removed, nothing else */
        mk_close(s);
    }
    mk_global_init(saved_dir[0] ? saved_dir : NULL);
    rm_dir(bk);
    rm_dir(data);
    snprintf(a, sizeof a, "%s\\a", dir); rm_dir(a);
    snprintf(b, sizeof b, "%s\\b", dir); rm_dir(b);
    rm_dir(dir);
}

/* ------------------------------------------------------------------ the report and the export are atomic */

static void t_atomic_write(mk_test *t)
{
    char dir[1100], f[1200], tmp[1300];
    void *viewer;
    char buf[64];
    size_t got;
    flist l;
    scratch(dir, sizeof dir);
    snprintf(f, sizeof f, "%s\\r.json", dir);
    snprintf(tmp, sizeof tmp, "%s\\*.~mkmeok-*.tmp", dir);
    MK_CHECK_INT(t, mk_os_write_file(f, "{\"old\":1}", 9, NULL), 0);
    viewer = mk_os_test_open_open(f);                                         /* a program that has the old report open, letting everything happen to it */
    MK_CHECK(t, viewer != NULL);
    MK_CHECK_INT(t, mk_report_write(f, "{\"new\":22}", NULL, NULL, NULL), 0);
    MK_CHECK(t, file_is(f, "{\"new\":22}", 10));                              /* the name holds the new report */
    memset(buf, 0, sizeof buf);
    got = mk_os_test_read_at(viewer, 0, buf, sizeof buf - 1);
    MK_CHECK(t, got == 9 && memcmp(buf, "{\"old\":1}", 9) == 0);             /* the open handle still reads the old one whole: a write in place would have cut it */
    mk_os_test_lock_close(viewer);
    MK_CHECK_INT(t, mk_os_glob_exists(tmp), 0);
    /* the same helper when the replace fails: the old file is as it was and no temp file is left */
    {
        mk_oserr e;
        g_mk_test_hooks.replace_fail = 1177;
        g_mk_test_hooks.replace_nomove = 1;
        MK_CHECK_INT(t, mk_os_write_file_atomic(f, "{\"x\":3}", 7, &e), -1);
        save_hooks_clear();
        MK_CHECK(t, file_is(f, "{\"new\":22}", 10));
        MK_CHECK_INT(t, mk_os_glob_exists(tmp), 0);
    }
    MK_CHECK_INT(t, count_files(dir, &l), 1);
    rm_dir(dir);
}

/* ------------------------------------------------------------------ a file read in place cannot be written by another program while it is open */

static void t_stream_share(mk_test *t)
{
    char dir[1100], f[1200], pdf[4096];
    size_t n = build_pdf(pdf, sizeof pdf, 2, "stream");
    unsigned long long size = 0;
    mk_oserr e;
    void *h, *writer;
    scratch(dir, sizeof dir);
    snprintf(f, sizeof f, "%s\\s.pdf", dir);
    MK_CHECK_INT(t, mk_os_write_file(f, pdf, n, NULL), 0);
    MK_CHECK_INT(t, mk_os_test_can_write(f), 1);
    h = mk_os_file_open_shared(f, &size, &e);                                 /* nobody else has it: opened so that no other program can write it */
    MK_CHECK(t, h != NULL && size == n);
    MK_CHECK_INT(t, mk_os_test_can_write(f), 0);
    mk_os_file_close(h);
    MK_CHECK_INT(t, mk_os_test_can_write(f), 1);                              /* and free again when it is closed */
    writer = mk_os_test_open_writer(f);                                       /* another program already has it open for writing: it still opens, as it always did */
    MK_CHECK(t, writer != NULL);
    h = mk_os_file_open_shared(f, &size, &e);
    MK_CHECK(t, h != NULL && size == n);
    mk_os_file_close(h);
    mk_os_test_lock_close(writer);
    rm_dir(dir);
}

const mk_test_case mk_tests_save[] = {
    { "save.stream.share", t_stream_share },
    { "save.stamp.compare", t_stamp },
    { "save.changed_on_disk", t_changed_on_disk },
    { "save.backup.names", t_backup_names },
    { "save.atomic.write", t_atomic_write },
    { NULL, NULL }
};
