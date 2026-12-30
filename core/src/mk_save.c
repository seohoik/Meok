/* mk_save.c: the save pipeline of design 4.6, steps 1 to 7, used by every command and by the shell.
 *
 *   pre-checks (target state, permissions)  ->  3 subset fonts, only when asked and only when the guard passes (decision 0006: mk_subset.c)
 *   ->  1 temp file "<target>.~mkmeok-<pid>-<n>.tmp" in the target's directory  ->  2 full rewrite through fz_output
 *   ->  flush and close  ->  4 read the temp file back, re-open it in a fresh context and validate
 *   ->  5 backup (if asked) and durable replace  ->  7 reload the session from the validated bytes.
 *   Step 6 (failure): the temp file is deleted, except when the target is locked (design 4.6 step 5 keeps the finished
 *   copy for "Save as"); the original is never touched before step 5.
 *
 * 1.0.1: steps 3 and 2 work on a second document (mk_twin.c). pdf_write_document renumbers the objects of the document it writes (appendix B10), and no journal operation takes that
 * back; the session's own document stays as it is, its undo history included, whatever the save comes to. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_priv.h"
#include "mk_verify.h"

mk_test_hooks g_mk_test_hooks;

/* WP-2.4: the kill points of the save pipeline (see mk_internal.h). All zero outside the CLI test switches, so in the shell this is a compare and a return. */
int mk_test_crash_point_by_name(const char *name)
{
    static const struct { const char *name; int point; } k[] = {
        { "create", MK_CP_CREATE }, { "flush", MK_CP_FLUSH }, { "flushed", MK_CP_FLUSHED }, { "validate", MK_CP_VALIDATE }, { "verify", MK_CP_VERIFY },
        { "backup", MK_CP_BACKUP }, { "replace", MK_CP_REPLACE }, { "replaced", MK_CP_REPLACED }, { "cleanup", MK_CP_CLEANUP },
        { "fail-cleanup", MK_CP_FAIL_CLEANUP }, { "start", MK_CP_START } };
    size_t i;
    for (i = 0; name && i < sizeof k / sizeof k[0]; i++) if (strcmp(k[i].name, name) == 0) return k[i].point;
    return -1;
}

static void crash_point(int point)
{
    if (g_mk_test_hooks.crash_at == point && point != MK_CP_NONE) mk_os_terminate_self(137);     /* a kill: nothing runs after this */
}

/* WP-4.8 (C150), test switch only: another program changes the target on disk at this point, so that a test of "changed on disk" needs no timing. */
static void mutate_point(int point, const char *target)
{
    if (g_mk_test_hooks.mutate_at == point && point != MK_CP_NONE && g_mk_test_hooks.mutate_kind) {
        mk_os_test_mutate(target, g_mk_test_hooks.mutate_kind);
        g_mk_test_hooks.mutate_at = MK_CP_NONE;                                                   /* once */
    }
}

void mk_save_opts_init(mk_save_opts *o)
{
    memset(o, 0, sizeof *o);
    o->mode = MK_SAVE_FULL;
    o->garbage = 3;
    o->subset_fonts = 1;
    o->object_streams = 1;
    o->encrypt = MK_ENC_KEEP;
    o->permissions = 0;                     /* 0 = all permissions (only read for MK_ENC_AES256) */
    o->keep_locked_copy = 1;                /* design 4.6 step 5; the shell sets 0: it offers no Save As for the copy, so it must not leave one (WP-2.4, C27) */
}

/* ---------------------------------------------------------------- step 4 */

static mk_status validate_impl(mk_session *s, const unsigned char *img, size_t n, const char *path, const char *password, int expect_pages,
                               int check_all_pages, const unsigned char *changed, int nchanged, int changed_all, mk_page_fault **faults, int *nfaults)
{
    mk_page_fault *bad = NULL;                     /* 1.0.1: the pages with content errors are collected, not refused here (mk_faults.c) */
    int nbad = 0, bad_cap = 0;
    fz_context *vc;
    fz_document *doc = NULL;
    fz_stream *stm = NULL;
    mk_status st = MK_OK;
    char why[300];

    *faults = NULL;
    *nfaults = 0;
    if (g_mk_test_hooks.fail_validate)
        return mk_fail(s, MK_E_VERIFY_FAILED, "VALIDATION_FAILED", "The saved copy failed its check (injected by a test switch). Nothing was saved; the original is unchanged.");
    vc = mk_new_context(0, NULL);                  /* a fresh context: nothing from the session can mask a defect */
    if (!vc) return mk_fail(s, MK_E_INTERNAL, "INTERNAL", "cannot create the validation context");
    why[0] = '\0';
    fz_var(doc);
    fz_var(stm);
    fz_var(bad);
    fz_try(vc) {
        pdf_document *pdf;
        int pages, i;
        stm = path ? mk_stream_open_path(vc, path, NULL) : fz_open_memory(vc, img, n);        /* a copy above MK_MAX_FILE is read in place, never held in memory */
        doc = fz_open_document_with_stream(vc, "application/pdf", stm);
        pdf = pdf_specifics(vc, doc);
        if (!pdf) fz_throw(vc, FZ_ERROR_FORMAT, "not a PDF");
        if (pdf_needs_password(vc, pdf) && !pdf_authenticate_password(vc, pdf, password ? password : ""))
            fz_throw(vc, FZ_ERROR_FORMAT, "the saved file cannot be opened with the expected password");
        pages = fz_count_pages(vc, doc);
        if (pages != expect_pages) fz_throw(vc, FZ_ERROR_FORMAT, "page count is %d, expected %d", pages, expect_pages);
        for (i = 0; i < pages; i++)
            if (!pdf_lookup_page_obj(vc, pdf, i)) fz_throw(vc, FZ_ERROR_FORMAT, "page object %d does not load", i + 1);
        for (i = 0; i < pages; i++) {
            int errors;
            if (!check_all_pages && !changed_all && !(changed && i < nchanged && changed[i])) continue;
            errors = mk_page_errors(vc, doc, i);
            if (!errors) continue;
            if (nbad == bad_cap) {
                mk_page_fault *more = (mk_page_fault *)realloc(bad, (size_t)(bad_cap ? 2 * bad_cap : 16) * sizeof *bad);
                if (!more) fz_throw(vc, FZ_ERROR_SYSTEM, "out of memory");
                bad = more;
                bad_cap = bad_cap ? 2 * bad_cap : 16;
            }
            bad[nbad].page = i;
            bad[nbad++].errors = errors;
        }
        if (pdf_was_repaired(vc, pdf)) fz_throw(vc, FZ_ERROR_FORMAT, "the saved file needed repair");
    }
    fz_always(vc) { fz_drop_document(vc, doc); fz_drop_stream(vc, stm); }
    fz_catch(vc) {
        snprintf(why, sizeof why, "%s", fz_caught_message(vc));
        st = MK_E_VERIFY_FAILED;
    }
    fz_drop_context(vc);
    if (st != MK_OK) {
        free(bad);
        return mk_fail(s, st, "VALIDATION_FAILED", "The saved copy failed its check (%s). Nothing was saved; the original is unchanged.", why);
    }
    *faults = bad;
    *nfaults = nbad;
    return MK_OK;
}

mk_status mk_validate_image(mk_session *s, const unsigned char *img, size_t n, const char *password, int expect_pages,
                            int check_all_pages, const unsigned char *changed, int nchanged, int changed_all, mk_page_fault **faults, int *nfaults)
{
    return validate_impl(s, img, n, NULL, password, expect_pages, check_all_pages, changed, nchanged, changed_all, faults, nfaults);
}

mk_status mk_validate_file(mk_session *s, const char *path_utf8, const char *password, int expect_pages,
                           int check_all_pages, const unsigned char *changed, int nchanged, int changed_all, mk_page_fault **faults, int *nfaults)
{
    return validate_impl(s, NULL, 0, path_utf8, password, expect_pages, check_all_pages, changed, nchanged, changed_all, faults, nfaults);
}

/* ---------------------------------------------------------------- helpers */

typedef struct {
    mk_os_tmp          *tmp;
    mk_progress        *p;
    unsigned long long  written;
    mk_oserr            err;
    int                 os_failed, cancelled, announced;
} outstate;

static void out_write(fz_context *ctx, void *state, const void *data, size_t n)
{
    outstate *o = (outstate *)state;
    const mk_test_hooks *h = &g_mk_test_hooks;
    if (o->p && o->p->abort) { o->cancelled = 1; fz_throw(ctx, FZ_ERROR_ABORT, "cancelled"); }
    if (mk_os_tmp_write(o->tmp, data, n, &o->err) != 0) { o->os_failed = 1; fz_throw(ctx, FZ_ERROR_SYSTEM, "writing the temporary file failed"); }
    o->written += n;
    if (h->announce && !o->announced) {                    /* test switch only: lets a test find the process and the temp file */
        char line[1200];
        int k = snprintf(line, sizeof line, "meok-test: tmp=%s pid=%u\n", mk_os_tmp_path(o->tmp), mk_os_pid());
        mk_os_write(2, line, (size_t)k);
        o->announced = 1;
    }
    if (h->crash_after_bytes && o->written >= h->crash_after_bytes) mk_os_terminate_self(137);   /* a kill: nothing runs after this */
    if (h->slow_write_ms) mk_os_sleep_ms(h->slow_write_ms);
}

/* pdf_write_document asks where it is (fz_tell_output adds what is still buffered): the bytes handed to the file so far. */
static int64_t out_tell(fz_context *ctx, void *state)
{
    (void)ctx;
    return (int64_t)((outstate *)state)->written;
}

/* Maps an OS failure to a status, a stable code and the message of design 6.9 (English; the shell translates). */
static mk_status os_fail(mk_session *s, mk_oserr e, int creating_temp, const char *target, const char *kept_tmp)
{
    char kept[1100];
    kept[0] = '\0';
    if (kept_tmp && kept_tmp[0]) snprintf(kept, sizeof kept, " The finished copy was kept as %s.", kept_tmp);
    switch (e.cls) {
    case MK_OSE_LOCKED:
        return mk_fail(s, MK_E_IO, "TARGET_LOCKED", "The file is in use by another program. Close it there or save under another name.%s", kept);
    case MK_OSE_TEMP_LOCKED:      /* WP-4.8 (R20): the temporary copy, not the file, is held (a scanner, an indexer) */
        return mk_fail(s, MK_E_IO, "TEMP_LOCKED", "Another program, such as a virus scanner, is holding the temporary copy of the file. The original is unchanged. Wait a moment and save again.%s", kept);
    case MK_OSE_ACCESS:
        return creating_temp
            ? mk_fail(s, MK_E_PERMISSION, "FOLDER_READONLY", "The folder is read-only or you have no permission to write there. Save to another folder.")
            : mk_fail(s, MK_E_PERMISSION, "TARGET_READONLY", "The file is read-only or protected. Clear the read-only flag or save under another name.%s", kept);
    case MK_OSE_NOT_FOUND:
        return mk_fail(s, MK_E_IO, "FOLDER_MISSING", "The folder does not exist: %s", target);
    case MK_OSE_DISK_FULL:
        return mk_fail(s, MK_E_IO, "DISK_FULL", "The disk is full. Free some space or save to another drive.");
    case MK_OSE_NETWORK:
        return mk_fail(s, MK_E_IO, "LOCATION_UNAVAILABLE", "The location is unavailable. Reconnect and try again, or save to another location.");
    case MK_OSE_TOO_LARGE:
        return mk_fail(s, MK_E_UNSUPPORTED, "FILE_TOO_LARGE_TASK", "This task cannot be done on a file above %u MB. Split the file or shrink it, then try again.", MK_MAX_FILE >> 20);
    case MK_OSE_BAD_PATH:
        return mk_fail(s, MK_E_ARG, "PATH_INVALID", "The file name or path is not valid: %s", target);
    case MK_OSE_EXISTS:
        return mk_fail(s, MK_E_ARG, "TARGET_EXISTS", "The target file already exists. Choose another name or allow overwriting.");
    default:
        return mk_fail(s, MK_E_IO, "WRITE_FAILED", "The file could not be written (%s, Windows error %u).%s", mk_os_err_name(e.cls), e.win, kept);
    }
}

static const char *base_name(const char *p)
{
    const char *b = p, *q;
    for (q = p; *q; q++) if (*q == '\\' || *q == '/') b = q + 1;
    return b;
}

/* design 4.6 step 5: a finished copy kept because the target is locked, or because the replace failed and the target is missing or changed (WP-4.8, R15).
 * Renamed from ".tmp" to ".kept" (exclusively: an earlier kept copy is never overwritten) so that the sweep of killed saves (mk_os_sweep_orphans, WP-2.4) never takes it.
 * WP-4.8 (R20): when the rename fails because a reader holds the temp file without delete sharing, the copy is made under the ".kept" name instead and the temp is
 * removed if it can be; when that fails too, the temp file itself is the kept copy: it is made read-only (the sweep never takes a read-only file) and its real name is
 * the one the message gives. Returns how the copy is kept: 0 not at all, 1 renamed, 2 copied (the temp may go), 3 the temp file itself. `out` is the path to name. */
enum { KEPT_NONE = 0, KEPT_RENAMED = 1, KEPT_COPIED = 2, KEPT_IN_PLACE = 3 };
static int keep_copy(const mk_os_tmp *tmp, char *out, size_t cap)
{
    const char *p = mk_os_tmp_path(tmp);
    size_t n = strlen(p);
    int seq;
    snprintf(out, cap, "%s", p);
    if (n > 4 && n + 12 < cap && strcmp(p + n - 4, ".tmp") == 0) {
        char kept[1200];
        for (seq = 1; seq <= 99; seq++) {
            if (seq == 1) snprintf(kept, sizeof kept, "%.*s.kept", (int)(n - 4), p);
            else snprintf(kept, sizeof kept, "%.*s-%d.kept", (int)(n - 4), p, seq);
            if (mk_os_rename_excl(p, kept) == 0) { snprintf(out, cap, "%s", kept); return KEPT_RENAMED; }
            if (mk_os_exists(kept, NULL, NULL) != 1) break;           /* the name is free and the rename still failed: not a name clash */
        }
        for (seq = 1; seq <= 99; seq++) {
            mk_oserr ce;
            if (seq == 1) snprintf(kept, sizeof kept, "%.*s.kept", (int)(n - 4), p);
            else snprintf(kept, sizeof kept, "%.*s-%d.kept", (int)(n - 4), p, seq);
            if (mk_os_backup_copy(p, kept, &ce) == 0) { snprintf(out, cap, "%s", kept); return KEPT_COPIED; }
            if (ce.cls != MK_OSE_EXISTS) break;
        }
    }
    mk_os_mark_keep(p);
    return KEPT_IN_PLACE;
}

/* WP-4.8 (C150 / R9): has the file at `target` changed since `expect` was taken? 1 yes (or it cannot be examined while it is there: refuse, the safe side),
 * 0 the same, or gone (then there is nothing to overwrite). */
static int changed_since(const char *target, const mk_filestamp *expect)
{
    mk_filestamp cur;
    if (!expect || !expect->valid) return 0;
    if (mk_os_file_stamp(target, &cur) != 0) return mk_os_exists(target, NULL, NULL) == 0 ? 0 : 1;
    return !mk_filestamp_same(expect, &cur);
}

/* WP-4.8 (C151 / R17): UTF-16 unit length of a UTF-8 string and safe shortening for backup names so "<stamp>-999_<name>" stays <= 255 UTF-16 units. */
static size_t utf16_len(const char *s)
{
    size_t u = 0;
    const unsigned char *p = (const unsigned char *)s;
    while (*p) {
        if (*p < 0x80) { u++; p++; }
        else if ((*p & 0xE0) == 0xC0 && p[1]) { u++; p += 2; }
        else if ((*p & 0xF0) == 0xE0 && p[1] && p[2]) { u++; p += 3; }
        else if ((*p & 0xF8) == 0xF0 && p[1] && p[2] && p[3]) { u += 2; p += 4; }
        else { u++; p++; }
    }
    return u;
}

void mk_backup_name(const char *target, char *out, size_t cap)
{
    const char *base = base_name(target);
    size_t ulen = utf16_len(base);
    if (ulen <= 220 && strlen(base) < cap) { strcpy(out, base); return; }
    {
        const char *dot = strrchr(base, '.');
        size_t ext_len = dot && strlen(dot) <= 16 ? strlen(dot) : 0;
        size_t ext_u16 = dot && ext_len ? utf16_len(dot) : 0;
        size_t stem_bytes = dot && ext_len ? (size_t)(dot - base) : strlen(base);
        size_t max_u16 = 220 > ext_u16 + 10 ? 220 - ext_u16 - 10 : 64;
        size_t u = 0, i = 0;
        unsigned int h = 2166136261u;
        const unsigned char *q;
        for (q = (const unsigned char *)target; *q; q++) h = (h ^ *q) * 16777619u;
        while (i < stem_bytes) {
            unsigned char c = (unsigned char)base[i];
            size_t cl = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 1;
            size_t cu = cl == 4 ? 2 : 1;
            if (i + cl > stem_bytes || u + cu > max_u16) break;
            i += cl;
            u += cu;
        }
        snprintf(out, cap, "%.*s_%08x%s", (int)i, base, h, ext_len ? dot : "");
    }
}

/* ---------------------------------------------------------------- mk_save */

static mk_status save_run(mk_session *s, const char *target_utf8, const mk_save_opts *o_in, mk_json_out *report, mk_progress *p);

/* 1.0.3: a window that leaves an engine behind (docthread.c) asks here first: a program that is writing a file is never ended */
static _Atomic int g_saving;
static _Thread_local int t_saving;
int  mk_saving(void) { return g_saving > 0; }
int  mk_saving_here(void) { return t_saving; }
void mk_saving_add(int d) { t_saving += d; g_saving += d; }

static void (*g_saved)(const char *path_utf8);
void mk_set_saved_hook(void (*fn)(const char *path_utf8)) { g_saved = fn; }

mk_status mk_save(mk_session *s, const char *target_utf8, const mk_save_opts *o_in, mk_json_out *report, mk_progress *p)
{
    mk_status st;
    mk_saving_add(1);
    st = save_run(s, target_utf8, o_in, report, p);
    mk_saving_add(-1);
    return st;
}

static mk_status save_run(mk_session *s, const char *target_utf8, const mk_save_opts *o_in, mk_json_out *report, mk_progress *p)
{
    mk_save_opts defaults;
    const mk_save_opts *o = o_in;
    fz_context *ctx;
    mk_os_tmp *tmp = NULL;
    outstate os;
    fz_output *out = NULL;
    pdf_write_options wo;
    mk_oserr oe;
    mk_status st = MK_OK;
    char target[2048], backup[2200], kept[1100], vpw[128];
    unsigned char *img = NULL;
    mk_twin twin = { NULL, NULL, NULL, NULL };                /* 1.0.1: the document that is written (mk_twin.c) */
    mk_page_fault *faults = NULL;                             /* 1.0.1: pages of the finished copy with content errors (mk_faults.c) */
    int nfaults = 0;
    size_t imgn = 0;
    int exists, readonly = 0, is_dir = 0, expect_pages, write_failed = 0, subset_warn = 0, subset_skipped = 0, subset_done = 0, overwrote = 0;
    char subset_reason[24] = "";
    double t0, t1 = 0, t2 = 0, t3 = 0, t4 = 0, t5 = 0, t6 = 0, tv = 0;
    unsigned long long written = 0;
    mk_json_out vj;
    int verified = 0, big = 0, swept = 0, was_signed, kept_how = KEPT_NONE;
    void *hold = NULL;                     /* WP-4.8 test switch: the temp file held by "another program" until this save ends */
    mk_filestamp expect;                   /* WP-4.8 (C150): the target as this save found it (or, for the session's own file, as it was when opened) */

    if (!s || !target_utf8 || !target_utf8[0]) return mk_fail(s, MK_E_ARG, "PATH_INVALID", "No target file name was given.");
    if (!o) { mk_save_opts_init(&defaults); o = &defaults; }
    if (o->encrypt < MK_ENC_KEEP || o->encrypt > MK_ENC_AES256 || o->garbage < 0 || o->garbage > 4)
        return mk_fail(s, MK_E_ARG, "USAGE", "invalid save options");
    if (mk_os_full_path(target_utf8, target, sizeof target) != 0)
        return mk_fail(s, MK_E_ARG, "PATH_INVALID", "The file name or path is not valid: %s", target_utf8);
    ctx = s->ctx;
    crash_point(MK_CP_START);
    mutate_point(MK_CP_START, target);                 /* the file changes after it was opened here and before this save begins */
    was_signed = (s->signed_known && s->signed_n > 0) || mk_signed_fields(s) > 0;      /* before the session is reloaded from the copy; a flatten may have removed the field since */
    t0 = mk_os_now_ms();
    mk_json_init(&vj);
    backup[0] = kept[0] = '\0';
    memset(&expect, 0, sizeof expect);
    if (p) { p->progress = 0; p->progress_max = 5; }

    /* Design 6.9: a file that needed repair is never overwritten ("Saving will write a new file"). Checked by file identity
     * (volume serial and file index), so ".\b.pdf", another case, a short name or a hard link cannot get past it, and
     * before anything else, whatever allow_overwrite says. The path stays protected after a Save As to a new file. */
    fz_try(ctx) { if (pdf_was_repaired(ctx, s->pdf)) s->repaired = 1; }
    fz_catch(ctx) { }
    if (s->repaired && s->path && !s->damaged_src) {      /* the repair happened after open (a lazy repair on a page load) */
        s->damaged_src = (char *)malloc(strlen(s->path) + 1);
        if (s->damaged_src) strcpy(s->damaged_src, s->path);
    }
    if (s->damaged_src && mk_os_same_file(target, s->damaged_src))
        return mk_fail(s, MK_E_PERMISSION, "DAMAGED_SOURCE", "The source file is damaged and was only partly recovered, so it is not overwritten. "
                       "Save under another file name; the original stays as it is.");

    /* Permissions: a restricted document may be copied as it is (same encryption), but its protection is only removed
     * or replaced by someone who has the owner password. */
    if (s->encrypted && o->encrypt != MK_ENC_KEEP && !(s->auth & 4) && (pdf_document_permissions(ctx, s->pdf) & (int)0xFFFFFFFC) != (int)0xFFFFFFFC)
        return mk_fail(s, MK_E_PERMISSION, "OWNER_PASSWORD_REQUIRED", "Editing is restricted. Enter the owner password to remove or change the protection.");

    /* Target state, before any side effect. */
    exists = mk_os_exists(target, &is_dir, &readonly);
    if (is_dir) return mk_fail(s, MK_E_ARG, "PATH_INVALID", "The target is a folder, not a file: %s", target);
    if (exists == 1 && !o->allow_overwrite) return os_fail(s, (mk_oserr){ MK_OSE_EXISTS, 0 }, 0, target, NULL);
    if (exists == 1 && readonly) return mk_fail(s, MK_E_PERMISSION, "TARGET_READONLY", "The file is read-only or protected. Clear the read-only flag or save under another name.");
    if (exists == 1 && mk_os_write_denied(target))            /* WP-2.4: an access control entry that denies writing the file; the replace would go round it by way of the folder */
        return mk_fail(s, MK_E_PERMISSION, "TARGET_READONLY", "The file is read-only or protected. Clear the read-only flag or save under another name.");
    if (exists == 1) {                                        /* WP-4.8 (C150 / R9): what the target looks like now; for the session's own file, what it looked like when it was opened */
        mk_filestamp now;
        int got = mk_os_file_stamp(target, &now) == 0, own = s->src_stamp.valid && s->path && (mk_os_same_path(target, s->path) || mk_os_same_file(target, s->path));
        expect = own ? s->src_stamp : now;
        if (!got) expect.valid = 0;
        if (got && own && !mk_filestamp_same(&expect, &now))
            return mk_fail(s, MK_E_IO, "CHANGED_ON_DISK", "The file was changed by another program after it was opened here, so it was not overwritten. Save under another name; the other changes stay in the file.");
    }
    expect_pages = mk_page_count(s);

    /* Step 1: temp file next to the target. First the leftovers of saves that were killed (a power cut, a task kill): their process is gone, nothing
     * will ever finish them (WP-2.4, carried C1). A temp file of a live process is never touched, and neither is one that was written to in the last 10 minutes,
     * whatever its process id says: in a folder that two PCs share, the id of the other PC's process means nothing here (WP-2.9, C49). */
    swept = mk_os_sweep_orphans(target);
    tmp = mk_os_tmp_create(target, &oe);
    if (!tmp) return os_fail(s, oe, 1, target, NULL);
    crash_point(MK_CP_CREATE);
    memset(&os, 0, sizeof os);
    os.tmp = tmp;
    os.p = p;

    wo = pdf_default_write_options;
    wo.do_incremental = 0;                     /* design 4.6 step 2: always a full rewrite in v1 */
    wo.do_garbage = o->garbage;
    wo.do_compress = 1;
    wo.do_compress_images = 1;
    wo.do_compress_fonts = 1;
    wo.do_use_objstms = o->object_streams ? 1 : 0;
    wo.do_clean = 0;
    wo.do_sanitize = 0;
    wo.do_appearance = 0;
    wo.do_encrypt = o->encrypt == MK_ENC_NONE ? PDF_ENCRYPT_NONE : o->encrypt == MK_ENC_AES256 ? PDF_ENCRYPT_AES_256 : PDF_ENCRYPT_KEEP;
    if (o->encrypt == MK_ENC_AES256) {
        wo.permissions = o->permissions ? o->permissions : (int)0xFFFFFFFC;
        snprintf(wo.upwd_utf8, sizeof wo.upwd_utf8, "%s", o->user_pw);
        snprintf(wo.opwd_utf8, sizeof wo.opwd_utf8, "%s", o->owner_pw);
    }

    /* Steps 3 and 2, on the twin. */
    st = mk_twin_open(s, target, &twin);
    if (st != MK_OK) goto fail;
    if (o->subset_fonts && s->needs_subset) {
        /* Decision 0006: MuPDF's subsetter does not see patterns, soft masks, Type 3 procedures or /DR; the whole document is skipped when a font
         * file it would cut is also used there. Never with a page list. */
        fz_var(subset_warn);
        fz_var(subset_skipped);
        fz_var(subset_done);
        fz_try(ctx) {
            if (mk_subset_guard(ctx, twin.pdf, subset_reason, sizeof subset_reason)) subset_skipped = 1;
            else { pdf_subset_fonts(ctx, twin.pdf, 0, NULL); subset_done = 1; }
        }
        fz_catch(ctx) { fz_ignore_error(ctx); subset_warn = 1; }           /* design 4.6 step 3: experimental call; a failure is a warning */
        if (subset_warn) {                                                 /* it may have stopped half way: a fresh twin, with the fonts as they are */
            mk_twin_drop(s, &twin);
            st = mk_twin_open(s, target, &twin);
            if (st != MK_OK) goto fail;
        }
    }
    fz_var(out);
    fz_try(ctx) {
        t1 = mk_os_now_ms();
        if (p) p->progress = 1;
        out = fz_new_output(ctx, 1 << 16, &os, out_write, NULL, NULL);
        out->tell = out_tell;
        pdf_write_document(ctx, twin.pdf, out, &wo);
        fz_close_output(ctx, out);
    }
    fz_always(ctx) fz_drop_output(ctx, out);
    fz_catch(ctx) write_failed = 1;
    if (write_failed) {
        if (os.cancelled) st = mk_fail(s, MK_E_CANCELLED, "CANCELLED", "The save was cancelled. The original is unchanged.");
        else if (os.os_failed) st = os_fail(s, os.err, 0, target, NULL);
        else st = mk_fail_fz(s, ctx, MK_E_INTERNAL, "WRITE_FAILED", "The document could not be written");
        goto fail;
    }
    mk_twin_drop(s, &twin);                                   /* its memory is wanted for what follows */
    written = os.written;
    crash_point(MK_CP_FLUSH);
    if (mk_os_tmp_commit(tmp, &oe) != 0) { st = os_fail(s, oe, 0, target, NULL); goto fail; }
    crash_point(MK_CP_FLUSHED);
    mutate_point(MK_CP_FLUSHED, target);               /* the file changes while the copy is being written */
    t2 = mk_os_now_ms();
    if (p) p->progress = 2;

    /* Step 4: read the file back from disk and validate it in a fresh context. */
    if (mk_os_read_all(mk_os_tmp_path(tmp), MK_MAX_FILE, &img, &imgn, &oe) != 0) {
        if (oe.cls != MK_OSE_TOO_LARGE) { st = os_fail(s, oe, 0, target, NULL); goto fail; }
        big = 1;                                              /* WP-2.4: a saved copy above the memory limit is checked and reloaded in place (design 4.3) */
        if (o->verify) { st = os_fail(s, oe, 0, target, NULL); goto fail; }     /* the verifier needs the whole file: refused, nothing replaced */
    }
    snprintf(vpw, sizeof vpw, "%s", o->encrypt == MK_ENC_NONE ? "" : o->encrypt == MK_ENC_AES256 ? (o->owner_pw[0] ? o->owner_pw : o->user_pw) : s->password);
    {
        int check_all = 0;
        const unsigned char *ch = s->changed;
        st = big ? mk_validate_file(s, mk_os_tmp_path(tmp), vpw, expect_pages, check_all, ch, s->changed_cap, s->changed_all, &faults, &nfaults)
                 : mk_validate_image(s, img, imgn, vpw, expect_pages, check_all, ch, s->changed_cap, s->changed_all, &faults, &nfaults);
        if (st != MK_OK) goto fail;
        if (nfaults) {                                        /* 1.0.1: only an error the page did not have before is a reason to refuse */
            st = mk_faults_check(s, faults, nfaults);
            if (st != MK_OK) goto fail;
        }
    }
    crash_point(MK_CP_VALIDATE);
    t3 = mk_os_now_ms();
    if (p) p->progress = 3;

    /* Step 4, second half (design 4.6, 5.6): the verifier, on the bytes just read back, before anything is replaced. A failure keeps the original and deletes the temp file. */
    if (o->verify) {
        mk_vopts vo;
        int passed = 0;
        mk_status vs;
        memset(&vo, 0, sizeof vo);
        vo.font_subset_skipped = subset_skipped;
        snprintf(vo.font_subset_reason, sizeof vo.font_subset_reason, "%s", subset_reason);
        vs = mk_verify_image(img, imgn, vpw, o->verify, &vo, &vj, NULL, &passed);
        tv = mk_os_now_ms();
        if (vs != MK_OK) { st = mk_fail(s, vs, "VERIFY_ERROR", "The saved copy could not be checked. Nothing was saved; the original is unchanged."); goto fail; }
        verified = 1;
        if (passed) crash_point(MK_CP_VERIFY);
        if (!passed) {
            st = mk_fail(s, MK_E_VERIFY_FAILED, "VERIFY_FAILED", "Verification failed: content that had to go is still in the saved copy. Nothing was saved; the original is unchanged.");
            if (report) {
                mk_json_begin_object(report);
                mk_json_kstr(report, "target", target);
                mk_json_kbool(report, "saved", 0);
                mk_json_key(report, "verify");
                mk_json_raw(report, mk_json_cstr(&vj));
                mk_json_end_object(report);
            }
            goto fail;
        }
    }

    /* Step 5: backup (only when asked, only when something is being replaced, never for a verified redaction: WP-4.8, R16), then the durable replace.
     * WP-4.8 (C150 / R9): the target is compared with what was recorded once more right before the replace, after the backup (which takes time on a large file). */
    if (exists == 1 && o->keep_backup && !o->verify && mk_global_data_dir()[0]) {
        char stamp[32], dir[1100], shortbase[768], cand[2200];
        mk_oserr ce;
        int copied = 0, seq;
        snprintf(dir, sizeof dir, "%s\\backup", mk_global_data_dir());
        if (g_mk_test_hooks.backup_stamp) snprintf(stamp, sizeof stamp, "%s", g_mk_test_hooks.backup_stamp); else mk_os_local_time(stamp, sizeof stamp);
        mk_backup_name(target, shortbase, sizeof shortbase);
        memset(&ce, 0, sizeof ce);
        if (mk_os_make_dirs(dir, &oe) == 0) {
            /* WP-4.8 (C151 / R17): a name that is taken is never overwritten (another save in the same second, or a file of the same name from another folder):
             * the copy fails if the name exists, and the next number is tried. `backup` is set only for a copy this save made. */
            for (seq = 1; seq <= 999; seq++) {
                if (seq == 1) snprintf(cand, sizeof cand, "%s\\%s_%s", dir, stamp, shortbase);
                else snprintf(cand, sizeof cand, "%s\\%s-%d_%s", dir, stamp, seq, shortbase);
                memset(&ce, 0, sizeof ce);
                if (mk_os_backup_copy(target, cand, &ce) == 0) { copied = 1; snprintf(backup, sizeof backup, "%s", cand); break; }
                if (ce.cls != MK_OSE_EXISTS) break;
            }
        } else ce = oe;
        if (!copied && ce.cls == MK_OSE_LOCKED) {
            /* WP-2.4: the copy failed because ANOTHER PROGRAM holds the file being backed up, not because of the backup folder: tell the person which. */
            if (o->keep_locked_copy) kept_how = keep_copy(tmp, kept, sizeof kept);
            st = os_fail(s, ce, 0, target, kept);
            goto fail;
        }
        if (!copied) {
            st = mk_fail(s, MK_E_IO, "BACKUP_FAILED", "The previous version could not be copied to the backup folder. Nothing was saved; the original is unchanged.");
            goto fail;
        }
        crash_point(MK_CP_BACKUP);
    }
    mutate_point(MK_CP_BACKUP, target);              /* test switch: another program changes the file now (--test-change-source backup:KIND) */
    if (g_mk_test_hooks.hold_temp) hold = mk_os_test_hold_open(mk_os_tmp_path(tmp), g_mk_test_hooks.hold_temp);      /* test switch: a scanner opens the finished temp file now */
    if (exists == 1 && changed_since(target, &expect)) {
        if (backup[0]) { mk_os_delete(backup); backup[0] = '\0'; }          /* a copy of a file this save will not touch */
        st = mk_fail(s, MK_E_IO, "CHANGED_ON_DISK", "The file was changed by another program while it was being saved, so it was not overwritten. Save under another name; the other changes stay in the file.");
        goto fail;
    }
    if (exists == 1 && mk_os_exists(target, NULL, NULL) == 0) exists = 0;   /* it vanished meanwhile: there is nothing to overwrite or to back up */
    t4 = mk_os_now_ms();
    crash_point(MK_CP_REPLACE);
    if (mk_os_replace(mk_os_tmp_path(tmp), target, o->allow_overwrite, &oe) != 0) {
        /* WP-4.8 (C151 / R15): ReplaceFileW can fail after it took the original away (error 1176), and the fallback move can fail too. Before anything is deleted, look at
         * the target: only a target that is still there with the identity it had may lose its backup and the temp copy. Missing, changed or unknown: keep both, say where. */
        int intact = exists != 1 ? 1 : (!changed_since(target, &expect) && mk_os_exists(target, NULL, NULL) == 1);        /* a new file has no original to lose */
        if (!intact) {
            kept_how = keep_copy(tmp, kept, sizeof kept);
            st = mk_fail(s, MK_E_IO, "REPLACE_FAILED", "The file could not be put in place, and the original is missing or has changed (Windows error %u). The new version is kept as %s.%s%s%s",
                         oe.win, kept, backup[0] ? " The previous version is kept as " : "", backup[0] ? backup : "", backup[0] ? "." : "");
            goto fail;
        }
        if (oe.cls == MK_OSE_LOCKED && o->keep_locked_copy) kept_how = keep_copy(tmp, kept, sizeof kept);
        if (backup[0]) { mk_os_delete(backup); backup[0] = '\0'; }          /* nothing was replaced, so the copy of the previous version that this save made is only clutter */
        st = os_fail(s, oe, 0, target, kept);
        goto fail;
    }
    crash_point(MK_CP_REPLACED);
    if (g_saved) g_saved(target);
    overwrote = exists == 1;
    t5 = mk_os_now_ms();
    if (p) p->progress = 4;
    mk_os_tmp_discard(tmp, 0);
    tmp = NULL;
    crash_point(MK_CP_CLEANUP);

    /* Step 7: the session continues from the bytes that are now on disk; the journal starts empty. */
    {
        const char *rpw = o->encrypt == MK_ENC_NONE ? "" : o->encrypt == MK_ENC_AES256 ? (o->owner_pw[0] ? o->owner_pw : o->user_pw) : s->password;
        char *newpath = NULL;
        newpath = (char *)malloc(strlen(target) + 1);
        if (newpath) strcpy(newpath, target);
        st = big ? mk_reload_from_path(s, rpw, newpath) : mk_reload_from_image(s, img, imgn, rpw, newpath);
        img = NULL;                                           /* ownership passed (also on failure: freed there) */
        if (st != MK_OK) {
            /* The file on disk is complete and validated; only the in-memory session could not follow. */
            mk_fail(s, MK_E_INTERNAL, "RELOAD_FAILED", "The file was saved, but the session could not be reloaded from it. Close and reopen the file.");
            mk_json_free(&vj);
            free(faults);
            return MK_E_INTERNAL;
        }
    }
    t6 = mk_os_now_ms();
    if (p) p->progress = 5;

    if (report) {
        mk_json_begin_object(report);
        mk_json_kstr(report, "target", target);
        mk_json_kint(report, "bytes", (long long)written);
        mk_json_kint(report, "pages", expect_pages);
        mk_json_kbool(report, "overwrote", overwrote);
        mk_json_kint(report, "swept_orphans", swept);
        mk_json_kbool(report, "streamed", big);
        mk_json_key(report, "backup");
        if (backup[0]) mk_json_str(report, backup); else mk_json_null(report);
        mk_json_key(report, "warnings");
        mk_json_begin_array(report);
        if (subset_warn) mk_json_str(report, "SUBSET_FONTS_FAILED");
        if (subset_skipped) mk_json_str(report, "FONT_SUBSET_SKIPPED");
        if (nfaults) mk_json_str(report, "CONTENT_ERRORS_KEPT");
        mk_json_end_array(report);
        if (nfaults) {                                        /* 1.0.1: the pages (from 1) with content errors that they had before this session: saved as they were */
            int k;
            mk_json_key(report, "content_error_pages");
            mk_json_begin_array(report);
            for (k = 0; k < nfaults && k < 100; k++) mk_json_int(report, faults[k].page + 1);
            mk_json_end_array(report);
        }
        if (verified) { mk_json_key(report, "verify"); mk_json_raw(report, mk_json_cstr(&vj)); }
        mk_json_kstr(report, "font_subset", subset_skipped ? "skipped" : subset_warn ? "failed" : subset_done ? "done" : "not_requested");
        if (subset_skipped) mk_json_kstr(report, "font_subset_reason", subset_reason);
        mk_json_key(report, "ms");
        mk_json_begin_object(report);
        mk_json_knum(report, "subset", t1 - t0);
        mk_json_knum(report, "write", t2 - t1);
        mk_json_knum(report, "validate", t3 - t2);
        if (verified) mk_json_knum(report, "verify", tv - t3);
        mk_json_knum(report, "backup", t4 - (verified ? tv : t3));
        mk_json_knum(report, "replace", t5 - t4);
        mk_json_knum(report, "reload", t6 - t5);
        mk_json_knum(report, "total", t6 - t0);
        mk_json_end_object(report);
        mk_json_end_object(report);
    }
    mk_json_free(&vj);
    free(faults);
    mk_os_test_lock_close(hold);
    if (was_signed) mk_signed_notice_raise();               /* WP-2.9 (C14): the copy that was just written holds no valid signature */
    return MK_OK;

fail:
    mk_json_free(&vj);
    free(faults);
    /* Step 6. The session's document was not touched. */
    mk_twin_drop(s, &twin);
    free(img);
    crash_point(MK_CP_FAIL_CLEANUP);
    mk_os_tmp_discard(tmp, kept_how == KEPT_RENAMED || kept_how == KEPT_IN_PLACE ? 0 : 1);       /* a copied keep leaves the temp to go, as far as a reader lets it */
    mk_os_test_lock_close(hold);
    return st;
}
