/* mk_recover.c: the recovery snapshot (WP-2.8; design 4.6, "Recovery snapshot"; decision 0012).
 *
 * What it keeps. MuPDF writes a document that has unsaved changes as an incremental snapshot (pdf_write_snapshot: the file as it was opened, then one more xref
 * section holding the changed objects). The design said "pdf_save_snapshot and pdf_save_journal"; the journal half does not work in MuPDF 1.28.7 (decision 0012:
 * pdf_deserialise_journal adds fragments through pdf_add_journal_fragment, which needs an operation that only pdf_begin_operation starts, and the loader never starts
 * one, so a journal with any fragment is refused with "Can't add a journal fragment absent an operation"; tested by recover.mupdf_journal_load). So the undo history
 * is not kept: a recovered document is the saved state, unsaved, with an empty history that starts at the recovery.
 *
 * Facts found by reading MuPDF 1.28.7 and by the tests of this package, each one decided a line below:
 *   1. The snapshot repeats the whole original file. Written every minute, that is the size of the document again and again. This file keeps only the new tail: the
 *      write callback of the fz_output drops the first `file_size` bytes (the copy of the original) and counts them, so every offset in the tail is still absolute.
 *      The original is read from its own place when a recovery is opened, and its SHA-256 (recorded here) says whether it is the same file.
 *   2. pdf_write_snapshot sets num_incremental_sections to 0 when it is done ("saved"): the document in memory then looks as if it had no unsaved changes, and the
 *      next snapshot would hold only what came after the first. The count is put back, and the whole call runs inside one operation that is abandoned (as
 *      mk_pages.c's session_image does) so that the trailer objects it touches come back too.
 *   3. A recovered session is a document opened from original + tail. Its next snapshot must hold that tail again plus what is new, so the tail of the session's own
 *      bytes (everything after the original) is copied in front of the new part ("carry"). The first xref section of the new part names the old tail's xref as /Prev
 *      by itself: the loaded file's last startxref is exactly that.
 *   4. An encrypted document gets no snapshot, and neither does a session in which a redaction or sanitise is applied: the snapshot is the original plus the changed
 *      objects, so it would hold what the redaction removed (design 4.6: "Redaction or sanitise: none ... the purpose is irrecoverable deletion").
 *
 * One file per document, `<key>.mkrec`, key = the first 128 bits of the SHA-256 of the lower-cased full path. It is written to a temp file next to it and renamed over
 * the old one, so a kill at any moment leaves the previous complete file or none (never a half file that is offered). Layout:
 *     [tail bytes][meta text][footer, 64 bytes]
 *   footer = "MKREC002", u64 tail length, u64 0 (reserved), u64 meta length (little endian), SHA-256 of tail + meta + the first 32 footer bytes.
 *   meta   = "key=value\n" lines in UTF-8: path, orig_size, orig_sha256, time_ft, pid, pid_start_ft, pages, pos, steps, generation, carry.
 * Nothing here knows the profile folder: the caller passes the recovery folder. Everything runs on the doc thread (the session's context is the master). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_priv.h"

#define REC_FOOTER 64
#define REC_MAX_FILE (512u * 1024u * 1024u)

/* Test switches (process-global, zero by default; the shell sets them from `--test-recovery-*`, the selftest from C). The process that wrote a recovery file
 * counts as its owner while it runs (a second window must not "recover" a document that is open), which a test that writes and recovers in one process has to
 * switch off. A write can be killed half way (stage 1: after the first bytes of the temp file; stage 2: the temp file complete, not yet renamed), the first
 * `crash_skip` writes going through. */
static int g_ignore_owner, g_crash_stage, g_crash_skip, g_writes;
void mk_recovery_test_fail_reopen(void) { g_mk_test_hooks.reopen_fail = 1; }
void mk_recovery_test(int ignore_owner, int crash_stage, int crash_skip) { g_ignore_owner = ignore_owner; g_crash_stage = crash_stage; g_crash_skip = crash_skip; g_writes = 0; }
static int owner_running(unsigned pid, unsigned long long start_ft)
{
    if (g_ignore_owner) return 0;
    return mk_os_proc_alive(pid, start_ft);           /* the id AND the start time: this process counts for a file it wrote itself, a reused id does not */
}

typedef struct {
    const unsigned char *base;           /* the buffer the hash below was made from (a session keeps one until it is reloaded) */
    size_t               base_n;         /* the number of bytes hashed: the original file's size */
    unsigned char        sha[32];
    int                  sha_ok;
    size_t               orig_n;         /* the size of the original file this session came from; 0 = this session's own file_size (not recovered) */
    int                  forced;         /* opened from a recovery file and not saved since: unsaved although the journal is empty */
    int                  gen, gen_valid; /* s->generation of the last file written or opened */
} rec_state;

static rec_state *rec_get(mk_session *s)
{
    if (!s->rec) s->rec = calloc(1, sizeof(rec_state));
    return (rec_state *)s->rec;
}

int mk_recovery_forced_dirty(mk_session *s) { return s && s->rec && ((rec_state *)s->rec)->forced; }

/* ---------------------------------------------------------------- small helpers */

static void hex(const unsigned char *d, size_t n, char *out)
{
    static const char *h = "0123456789abcdef";
    size_t i;
    for (i = 0; i < n; i++) { out[2 * i] = h[d[i] >> 4]; out[2 * i + 1] = h[d[i] & 15]; }
    out[2 * n] = '\0';
}

static void sha256_of(const void *data, size_t n, unsigned char out[32])
{
    fz_sha256 sh;
    fz_sha256_init(&sh);
    fz_sha256_update(&sh, (const unsigned char *)data, n);
    fz_sha256_final(&sh, out);
}

static void put_u64(unsigned char *p, unsigned long long v) { int i; for (i = 0; i < 8; i++) p[i] = (unsigned char)(v >> (8 * i)); }
static unsigned long long get_u64(const unsigned char *p) { unsigned long long v = 0; int i; for (i = 7; i >= 0; i--) v = (v << 8) | p[i]; return v; }

/* "<dir>\<key>.mkrec" for a document path; 0 on success */
static int rec_file(const char *dir, const char *path, char *out, size_t cap, char *key_out)
{
    char pk[2300], key[40];
    unsigned char dg[32];
    if (!dir || !dir[0] || !path || !path[0]) return -1;
    if (mk_os_path_key(path, pk, sizeof pk) != 0) return -1;
    sha256_of(pk, strlen(pk), dg);
    hex(dg, 16, key);
    if (key_out) strcpy(key_out, key);
    return snprintf(out, cap, "%s\\%s.mkrec", dir, key) < (int)cap ? 0 : -1;
}

typedef struct { char names[256][300]; unsigned long long size[256], mt[256]; int n; } rec_list;

static void collect(void *user, const char *name, unsigned long long size, unsigned long long mtime_ft)
{
    rec_list *l = (rec_list *)user;
    if (l->n < 256 && strlen(name) < 300) { strcpy(l->names[l->n], name); l->size[l->n] = size; l->mt[l->n] = mtime_ft; l->n++; }
}

static int ends_with(const char *s, const char *suffix)
{
    size_t a = strlen(s), b = strlen(suffix);
    return a >= b && strcmp(s + a - b, suffix) == 0;
}

/* Deletes this document's recovery file and the temp files of its killed writes (<key>.mkrec.~mk<pid>.tmp), then the folder if it is empty;
 * 1 when the recovery file was there and is gone. */
int mk_recovery_forget(const char *dir, const char *path)
{
    char file[2300], key[40], pre[64];
    int removed = 0, i;
    rec_list *l;
    if (rec_file(dir, path, file, sizeof file, key) != 0) return 0;
    if (mk_os_exists(file, NULL, NULL) == 1) { if (mk_os_delete(file) == 0) removed = 1; }
    snprintf(pre, sizeof pre, "%s.mkrec.~mk", key);
    l = (rec_list *)calloc(1, sizeof *l);
    if (l) {
        mk_os_list_files(dir, collect, l);
        for (i = 0; i < l->n; i++) if (strncmp(l->names[i], pre, strlen(pre)) == 0) { char p[2700]; snprintf(p, sizeof p, "%s\\%s", dir, l->names[i]); mk_os_delete(p); }
        free(l);
    }
    mk_os_rmdir(dir);                                               /* fails, harmlessly, while anything is left in it */
    return removed;
}

/* ---------------------------------------------------------------- write */

typedef struct {
    mk_os_tmp           *tmp;
    unsigned long long   pos, skip, kept;
    fz_sha256            sha;
    mk_oserr             err;
    int                  os_failed, crash;
} rec_out;

static void rec_write(fz_context *ctx, void *state, const void *data, size_t n)
{
    rec_out *o = (rec_out *)state;
    const unsigned char *p = (const unsigned char *)data;
    size_t drop = 0;
    if (o->pos < o->skip) { unsigned long long d = o->skip - o->pos; drop = d < n ? (size_t)d : n; }
    o->pos += n;
    p += drop;
    n -= drop;
    if (!n) return;
    if (mk_os_tmp_write(o->tmp, p, n, &o->err) != 0) { o->os_failed = 1; fz_throw(ctx, FZ_ERROR_SYSTEM, "writing the recovery file failed"); }
    fz_sha256_update(&o->sha, p, n);
    o->kept += n;
    if (o->crash == 1) mk_os_terminate_self(137);                    /* test switch: a kill with the temp file part written */
}

static int64_t rec_tell(fz_context *ctx, void *state) { (void)ctx; return (int64_t)((rec_out *)state)->pos; }

static int step_is_private(const char *t)
{
    return t && (strncmp(t, "redact", 6) == 0 || strncmp(t, "sanitize", 8) == 0 || strncmp(t, "sanitise", 8) == 0);
}

/* The steps from the start of the history to the current position: 1 when one of them is a redaction or a sanitise. */
static int has_private_step(mk_session *s, int pos)
{
    int i, found = 0;
    fz_try(s->ctx) {
        for (i = 0; i < pos && !found; i++) found = step_is_private(pdf_undoredo_step(s->ctx, s->pdf, i));
    }
    fz_catch(s->ctx) found = 1;                                    /* cannot tell: treat it as private */
    return found;
}

static mk_status skip_with(mk_recovery_info *info, int why, const char *reason)
{
    info->skipped = why;
    snprintf(info->reason, sizeof info->reason, "%s", reason);
    return MK_OK;
}

mk_status mk_recovery_write(mk_session *s, const char *dir, mk_recovery_info *info_out)
{
    mk_recovery_info local, *info = info_out ? info_out : &local;
    fz_context *ctx;
    rec_state *rec;
    char target[2300], meta[1800], iso[24], shahex[65];
    int steps = 0, pos = 0, nis0 = 0, wfail = 0, abandon_failed = 0, begun = 0, pages, forced;
    double t0 = mk_os_now_ms();
    mk_os_tmp *tmp = NULL;
    mk_oserr oe = {0, 0};
    rec_out o;
    fz_output *out = NULL;
    size_t mlen, orig_n, file_n, carry_n;
    unsigned char footer[REC_FOOTER], dg[32];

    memset(info, 0, sizeof *info);
    if (!s || !dir || !dir[0]) return MK_E_ARG;
    ctx = s->ctx;
    if (!s->path) return skip_with(info, MK_REC_SKIP_UNSUPPORTED, "a document that is not a file");
    if (rec_file(dir, s->path, target, sizeof target, NULL) != 0) return mk_fail(s, MK_E_ARG, "RECOVERY_WRITE_FAILED", "the recovery file name could not be made");
    rec = rec_get(s);
    if (!rec) return mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory");
    forced = rec->forced;
    snprintf(info->path, sizeof info->path, "%s", s->path);
    fz_try(ctx) pos = pdf_undoredo_state(ctx, s->pdf, &steps);
    fz_catch(ctx) { pos = 0; steps = 0; }
    info->pos = pos;
    info->steps = steps;
    if (pos == 0 && !forced) { mk_recovery_forget(dir, s->path); return skip_with(info, MK_REC_SKIP_CLEAN, "no unsaved change"); }
    if (s->encrypted) return skip_with(info, MK_REC_SKIP_UNSUPPORTED, "encrypted document");
    if (s->repaired || s->damaged_src) return skip_with(info, MK_REC_SKIP_UNSUPPORTED, "damaged document (MuPDF writes no incremental snapshot of a repaired file)");
    if (s->pdf->bias != 0) return skip_with(info, MK_REC_SKIP_UNSUPPORTED, "data before the PDF header");
    if (s->streamed || !s->bytes) return skip_with(info, MK_REC_SKIP_UNSUPPORTED, "a file above 256 MB is read in place, not held in memory (no recovery copy)");   /* WP-2.4 stream mode: s->bytes is NULL; hashing it crashed (lead, WP-2.8 merge) */
    file_n = (size_t)s->pdf->file_size;
    if (s->pdf->file_size <= 0 || file_n > s->nbytes) return skip_with(info, MK_REC_SKIP_UNSUPPORTED, "the file image is not the one MuPDF loaded");
    orig_n = rec->orig_n ? rec->orig_n : file_n;                   /* a recovered session's bytes are the original and the tail of the recovery */
    if (orig_n > file_n) return skip_with(info, MK_REC_SKIP_UNSUPPORTED, "the original is longer than the loaded file");
    carry_n = file_n - orig_n;
    if (has_private_step(s, pos)) { mk_recovery_forget(dir, s->path); return skip_with(info, MK_REC_SKIP_PRIVATE, "a redaction or sanitise is applied"); }
    if (rec->gen_valid && rec->gen == s->generation && mk_os_exists(target, NULL, NULL) == 1) return skip_with(info, MK_REC_SKIP_UNCHANGED, "nothing changed since the last snapshot");

    /* the identity of the original: the SHA-256 of its bytes (the first orig_n of the session's) */
    if (!rec->sha_ok || rec->base != s->bytes || rec->base_n != orig_n) {
        sha256_of(s->bytes, orig_n, rec->sha);
        rec->base = s->bytes;
        rec->base_n = orig_n;
        rec->sha_ok = 1;
    }
    hex(rec->sha, 32, shahex);

    if (mk_os_make_dirs(dir, &oe) != 0) return mk_fail(s, MK_E_IO, "RECOVERY_WRITE_FAILED", "the recovery folder could not be made (%s)", mk_os_err_name(oe.cls));
    tmp = mk_os_tmp_create(target, &oe);
    if (!tmp) return mk_fail(s, MK_E_IO, "RECOVERY_WRITE_FAILED", "the recovery file could not be created (%s)", mk_os_err_name(oe.cls));
    memset(&o, 0, sizeof o);
    o.tmp = tmp;
    o.skip = (unsigned long long)file_n;
    o.crash = g_crash_stage && g_writes++ >= g_crash_skip ? g_crash_stage : 0;
    fz_sha256_init(&o.sha);

    /* 1. what a recovered session already carries: the tail of the file it was opened from */
    if (carry_n) {
        if (mk_os_tmp_write(tmp, s->bytes + orig_n, carry_n, &oe) != 0) { mk_os_tmp_discard(tmp, 1); return mk_fail(s, MK_E_IO, "RECOVERY_WRITE_FAILED", "the recovery file could not be written (%s)", mk_os_err_name(oe.cls)); }
        fz_sha256_update(&o.sha, s->bytes + orig_n, carry_n);
        o.kept += carry_n;
    }

    /* 2. the snapshot of what is new: the tail only. Inside an operation that is abandoned, with the section count put back before the abandon (swap_fragments
     *    needs the incremental section that is still there). Nothing is new when every change was undone after a recovery. */
    if (pos > 0) {
        nis0 = s->pdf->num_incremental_sections;
        fz_var(begun);
        fz_var(out);
        fz_try(ctx) {
            pdf_begin_operation(ctx, s->pdf, "recovery.snapshot");
            begun = 1;
            out = fz_new_output(ctx, 1 << 16, &o, rec_write, NULL, NULL);
            out->tell = rec_tell;
            pdf_write_snapshot(ctx, s->pdf, out);
            fz_close_output(ctx, out);
        }
        fz_always(ctx) fz_drop_output(ctx, out);
        fz_catch(ctx) wfail = 1;
        s->pdf->num_incremental_sections = nis0;
        if (begun) { fz_try(ctx) pdf_abandon_operation(ctx, s->pdf); fz_catch(ctx) abandon_failed = 1; }
        if (abandon_failed) { mk_os_tmp_discard(tmp, 1); return mk_fail(s, MK_E_INTERNAL, "INTERNAL", "the snapshot operation could not be closed"); }
        if (wfail) {
            mk_os_tmp_discard(tmp, 1);
            if (o.os_failed) return mk_fail(s, MK_E_IO, "RECOVERY_WRITE_FAILED", "the recovery file could not be written (%s)", mk_os_err_name(o.err.cls));
            return mk_fail_fz(s, ctx, MK_E_INTERNAL, "RECOVERY_WRITE_FAILED", "the snapshot could not be written");
        }
    }
    if (o.kept == 0) { mk_os_tmp_discard(tmp, 1); return mk_fail(s, MK_E_INTERNAL, "RECOVERY_WRITE_FAILED", "the snapshot is empty"); }

    /* 3. meta and footer, then flush and rename */
    pages = mk_page_count(s);
    info->time_ft = mk_os_utc_ft();
    mk_os_ft_iso(info->time_ft, iso, sizeof iso);
    mlen = (size_t)snprintf(meta, sizeof meta,
                            "meok-recovery=2\npath=%s\norig_size=%llu\norig_sha256=%s\ntime_ft=%llu\npid=%u\npid_start_ft=%llu\npages=%d\npos=%d\nsteps=%d\ngeneration=%d\ncarry=%llu\n",
                            s->path, (unsigned long long)orig_n, shahex, info->time_ft, mk_os_pid(), mk_os_proc_start_ft(), pages, pos, steps, s->generation, (unsigned long long)carry_n);
    memcpy(footer, "MKREC002", 8);
    put_u64(footer + 8, o.kept);
    put_u64(footer + 16, 0);
    put_u64(footer + 24, (unsigned long long)mlen);
    fz_sha256_update(&o.sha, (const unsigned char *)meta, mlen);
    fz_sha256_update(&o.sha, footer, 32);
    fz_sha256_final(&o.sha, dg);
    memcpy(footer + 32, dg, 32);
    if (mk_os_tmp_write(tmp, meta, mlen, &oe) != 0 || mk_os_tmp_write(tmp, footer, REC_FOOTER, &oe) != 0 || mk_os_tmp_commit(tmp, &oe) != 0 ||
        (o.crash == 2 && (mk_os_terminate_self(137), 0)) || mk_os_replace(mk_os_tmp_path(tmp), target, 1, &oe) != 0) {
        mk_os_tmp_discard(tmp, 1);
        return mk_fail(s, MK_E_IO, "RECOVERY_WRITE_FAILED", "the recovery file could not be finished (%s)", mk_os_err_name(oe.cls));
    }
    mk_os_tmp_discard(tmp, 0);
    rec->gen = s->generation;
    rec->gen_valid = 1;
    info->skipped = MK_REC_WRITTEN;
    info->state = MK_REC_READY;
    info->pages = pages;
    info->orig_size = (unsigned long long)orig_n;
    info->tail_bytes = o.kept;
    info->ms = mk_os_now_ms() - t0;
    snprintf(info->iso, sizeof info->iso, "%s", iso);
    return MK_OK;
}

/* ---------------------------------------------------------------- read */

typedef struct {
    unsigned char *data;                 /* the whole file */
    size_t         n, tail_n, meta_n;
    char           path[1040], sha_hex[65];
    unsigned long long orig_size, time_ft, pid_start;
    unsigned       pid;
    int            pages, steps, pos, generation;
} rec_file_t;

static void rec_free(rec_file_t *r) { if (r) { free(r->data); r->data = NULL; } }

static const char *meta_get(const char *meta, size_t n, const char *key, char *out, size_t cap)
{
    size_t kl = strlen(key), i = 0;
    while (i < n) {
        size_t e = i;
        while (e < n && meta[e] != '\n') e++;
        if (e - i > kl && memcmp(meta + i, key, kl) == 0 && meta[i + kl] == '=') {
            size_t vl = e - i - kl - 1;
            if (vl >= cap) vl = cap - 1;
            memcpy(out, meta + i + kl + 1, vl);
            out[vl] = '\0';
            return out;
        }
        i = e + 1;
    }
    out[0] = '\0';
    return NULL;
}

/* Reads and checks a recovery file: 0 ok; 1 missing; 2 damaged (positive integrity failure: short, wrong magic, lengths, hash, meta); 3 exists but unreadable right now (WP-4.8, C153 / R19). */
static int rec_load(const char *file, rec_file_t *r)
{
    unsigned char *d = NULL, dg[32];
    size_t n = 0;
    mk_oserr e;
    fz_sha256 sh;
    unsigned long long tl, rl, ml;
    char v[1100];
    const char *m;
    memset(r, 0, sizeof *r);
    if (mk_os_exists(file, NULL, NULL) != 1) return 1;
    if ((g_mk_test_hooks.read_fail & 1) || mk_os_read_all(file, REC_MAX_FILE, &d, &n, &e) != 0) return mk_os_exists(file, NULL, NULL) == 1 ? 3 : 1;   /* WP-4.8 (C153 / R19): a file that is there and cannot be read is NOT damaged */
    if (n < REC_FOOTER || memcmp(d + n - REC_FOOTER, "MKREC002", 8) != 0) { free(d); return 2; }
    tl = get_u64(d + n - REC_FOOTER + 8);
    rl = get_u64(d + n - REC_FOOTER + 16);
    ml = get_u64(d + n - REC_FOOTER + 24);
    if (rl != 0 || tl > n || ml > n || tl + ml + REC_FOOTER != n || tl == 0) { free(d); return 2; }
    fz_sha256_init(&sh);
    fz_sha256_update(&sh, d, (size_t)(tl + ml));
    fz_sha256_update(&sh, d + n - REC_FOOTER, 32);
    fz_sha256_final(&sh, dg);
    if (memcmp(dg, d + n - REC_FOOTER + 32, 32) != 0) { free(d); return 2; }
    r->data = d;
    r->n = n;
    r->tail_n = (size_t)tl;
    r->meta_n = (size_t)ml;
    m = (const char *)d + tl;
    if (!meta_get(m, (size_t)ml, "meok-recovery", v, sizeof v) || strcmp(v, "2") != 0) { rec_free(r); return 2; }
    if (!meta_get(m, (size_t)ml, "path", r->path, sizeof r->path) || !meta_get(m, (size_t)ml, "orig_sha256", r->sha_hex, sizeof r->sha_hex) || strlen(r->sha_hex) != 64) { rec_free(r); return 2; }
    meta_get(m, (size_t)ml, "orig_size", v, sizeof v); r->orig_size = strtoull(v, NULL, 10);
    meta_get(m, (size_t)ml, "time_ft", v, sizeof v); r->time_ft = strtoull(v, NULL, 10);
    meta_get(m, (size_t)ml, "pid", v, sizeof v); r->pid = (unsigned)strtoul(v, NULL, 10);
    meta_get(m, (size_t)ml, "pid_start_ft", v, sizeof v); r->pid_start = strtoull(v, NULL, 10);
    meta_get(m, (size_t)ml, "pages", v, sizeof v); r->pages = atoi(v);
    meta_get(m, (size_t)ml, "pos", v, sizeof v); r->pos = atoi(v);
    meta_get(m, (size_t)ml, "steps", v, sizeof v); r->steps = atoi(v);
    meta_get(m, (size_t)ml, "generation", v, sizeof v); r->generation = atoi(v);
    if (r->orig_size == 0 || r->pages < 1) { rec_free(r); return 2; }
    return 0;
}

static void fill_info(mk_recovery_info *info, const rec_file_t *r)
{
    snprintf(info->path, sizeof info->path, "%s", r->path);
    info->time_ft = r->time_ft;
    mk_os_ft_iso(r->time_ft, info->iso, sizeof info->iso);
    info->orig_size = r->orig_size;
    info->tail_bytes = r->tail_n;
    info->pages = r->pages;
    info->steps = r->steps;
    info->pos = r->pos;
}

/* The original as it is on disk now against what the snapshot was made from: 0 the same bytes, 1 other bytes (size or content), 2 not there, 3 cannot read.
 * On 0, *bytes_out takes the file image (the caller frees it) when it is not NULL. */
static int original_state(const rec_file_t *r, const char *path, unsigned char **bytes_out, size_t *n_out, unsigned long long *cur_size)
{
    unsigned char *b = NULL, dg[32];
    size_t n = 0;
    mk_oserr e;
    char hx[65];
    if (mk_os_exists(path, NULL, NULL) != 1) return 2;
    if (mk_os_read_all(path, MK_MAX_FILE, &b, &n, &e) != 0) return e.cls == MK_OSE_NOT_FOUND ? 2 : 3;
    if (cur_size) *cur_size = n;
    if (n != r->orig_size) { free(b); return 1; }
    sha256_of(b, n, dg);
    hex(dg, 32, hx);
    if (strcmp(hx, r->sha_hex) != 0) { free(b); return 1; }
    if (bytes_out) { *bytes_out = b; *n_out = n; } else free(b);
    return 0;
}

mk_status mk_recovery_probe(const char *dir, const char *path, mk_recovery_info *info_out)
{
    mk_recovery_info local, *info = info_out ? info_out : &local;
    char file[2300];
    rec_file_t r;
    int rc;
    memset(info, 0, sizeof *info);
    if (rec_file(dir, path, file, sizeof file, NULL) != 0) return MK_E_ARG;
    rc = rec_load(file, &r);
    if (rc == 1) { info->state = MK_REC_NONE; return MK_OK; }
    if (rc == 2) { info->state = MK_REC_CORRUPT; return MK_OK; }
    if (rc == 3) { info->state = MK_REC_UNREADABLE; return MK_OK; }
    fill_info(info, &r);
    if (owner_running(r.pid, r.pid_start)) { info->state = MK_REC_IN_USE; info->owner_alive = 1; rec_free(&r); return MK_OK; }
    {
        int os = original_state(&r, path, NULL, NULL, &info->cur_size);
        info->state = os == 0 ? MK_REC_READY : os == 1 ? MK_REC_ORIG_CHANGED : os == 2 ? MK_REC_ORIG_MISSING : MK_REC_ORIG_UNREADABLE;
    }
    rec_free(&r);
    return MK_OK;
}

mk_status mk_recovery_open(const char *dir, const char *path, mk_session **out, mk_recovery_info *info_out)
{
    mk_recovery_info local, *info = info_out ? info_out : &local;
    char file[2300];
    rec_file_t r;
    unsigned char *orig = NULL, *img = NULL;
    size_t orig_n = 0, img_n;
    int rc, os, pages;
    mk_status st;
    mk_session *s = NULL;
    rec_state *rec;
    mk_filestamp pre;
    double t0 = mk_os_now_ms();
    memset(info, 0, sizeof *info);
    *out = NULL;
    mk_global_init(NULL);
    if (rec_file(dir, path, file, sizeof file, NULL) != 0) return mk_fail(NULL, MK_E_ARG, "RECOVERY_NOT_FOUND", "There is nothing to recover for this file.");
    rc = rec_load(file, &r);
    if (rc == 1) { info->state = MK_REC_NONE; return mk_fail(NULL, MK_E_IO, "RECOVERY_NOT_FOUND", "There is nothing to recover for this file."); }
    if (rc == 2) { info->state = MK_REC_CORRUPT; return mk_fail(NULL, MK_E_FORMAT, "RECOVERY_CORRUPT", "The recovery file is damaged."); }
    if (rc == 3) { info->state = MK_REC_UNREADABLE; return mk_fail(NULL, MK_E_IO, "RECOVERY_UNREADABLE", "The recovery file could not be read right now and was kept."); }
    fill_info(info, &r);
    if (owner_running(r.pid, r.pid_start)) { info->state = MK_REC_IN_USE; info->owner_alive = 1; rec_free(&r); return mk_fail(NULL, MK_E_IO, "RECOVERY_IN_USE", "The file is open in another Meok window."); }
    if (mk_os_file_stamp(path, &pre) != 0) memset(&pre, 0, sizeof pre);      /* WP-4.8 (C150): the original's identity, taken before it is read */
    os = original_state(&r, path, &orig, &orig_n, &info->cur_size);
    if (os != 0) {
        info->state = os == 1 ? MK_REC_ORIG_CHANGED : os == 2 ? MK_REC_ORIG_MISSING : MK_REC_ORIG_UNREADABLE;
        rec_free(&r);
        return os == 1 ? mk_fail(NULL, MK_E_IO, "RECOVERY_ORIGINAL_CHANGED", "The file was changed after the recovery copy was made.")
                       : mk_fail(NULL, MK_E_IO, os == 2 ? "RECOVERY_ORIGINAL_MISSING" : "RECOVERY_ORIGINAL_UNREADABLE", "The original file cannot be read.");
    }
    img_n = orig_n + r.tail_n;
    img = (unsigned char *)malloc(img_n + 1);
    if (!img) { free(orig); rec_free(&r); return mk_fail(NULL, MK_E_INTERNAL, "INTERNAL", "out of memory"); }
    memcpy(img, orig, orig_n);
    memcpy(img + orig_n, r.data, r.tail_n);
    img[img_n] = 0;
    free(orig);
    if (g_mk_test_hooks.reopen_fail) {                                  /* WP-4.G (RR-4) test switch, once: the reopen fails as a memory shortage does */
        g_mk_test_hooks.reopen_fail = 0;
        free(img);
        st = mk_fail(NULL, MK_E_INTERNAL, "INTERNAL", "out of memory");
        s = NULL;
    } else st = mk_open_owned_stamped(img, img_n, NULL, path, &pre, &s);   /* takes img, also on failure */
    if (st != MK_OK) {                                                  /* WP-4.G (RR-4): a reopen that failed (a shortage of memory included) never deletes the recovery file: it stays until the person discards it */
        info->state = MK_REC_RELOAD_FAILED;
        snprintf(info->reason, sizeof info->reason, "%s", mk_last_error(NULL));
        rec_free(&r);
        return mk_fail(NULL, MK_E_FORMAT, "RECOVERY_RELOAD_FAILED", "The recovered document cannot be opened (%s).", info->reason);
    }
    /* what came back must be what was saved: parsed without repair (a snapshot MuPDF wrote never needs one), the same number of pages */
    pages = mk_page_count(s);
    if (s->repaired || pages != r.pages) {
        snprintf(info->reason, sizeof info->reason, "%s, %d pages (saved: %d)", s->repaired ? "needed repair" : "parsed", pages, r.pages);
        mk_close(s);
        info->state = MK_REC_RELOAD_FAILED;
        rec_free(&r);
        return mk_fail(NULL, MK_E_FORMAT, "RECOVERY_RELOAD_FAILED", "The recovered document is not the one that was saved (%s).", info->reason);
    }
    rec = rec_get(s);
    if (!rec) { mk_close(s); rec_free(&r); return mk_fail(NULL, MK_E_INTERNAL, "INTERNAL", "out of memory"); }
    {
        size_t i;
        for (i = 0; i < 32; i++) { char h[3] = { r.sha_hex[2 * i], r.sha_hex[2 * i + 1], 0 }; rec->sha[i] = (unsigned char)strtoul(h, NULL, 16); }
    }
    rec->base = s->bytes;                            /* the hash is of the original, the first orig_n bytes of the session's own */
    rec->base_n = orig_n;
    rec->sha_ok = 1;
    rec->orig_n = orig_n;
    rec->forced = 1;                                 /* unsaved, though the journal is empty */
    rec->gen = s->generation;                        /* the file on disk is what this session holds: the first write may skip */
    rec->gen_valid = 1;
    mk_mark_all_changed(s);                          /* the save validates every page of a document it did not make itself */
    info->state = MK_REC_READY;
    info->ms = mk_os_now_ms() - t0;
    rec_free(&r);
    *out = s;
    return MK_OK;
}

/* ---------------------------------------------------------------- the folder: sweep, size */

mk_status mk_recovery_sweep(const char *dir, int max_age_days, int all, int *removed, int *kept)
{
    rec_list *l;
    int i, rem = 0, keep = 0;
    unsigned long long now = mk_os_utc_ft(), age_limit = (unsigned long long)max_age_days * 24ull * 3600ull * 10000000ull, tmp_limit = 600ull * 10000000ull;
    if (removed) *removed = 0;
    if (kept) *kept = 0;
    if (!dir || !dir[0]) return MK_E_ARG;
    l = (rec_list *)calloc(1, sizeof *l);
    if (!l) return MK_E_INTERNAL;
    mk_os_list_files(dir, collect, l);
    for (i = 0; i < l->n; i++) {
        char p[2700];
        int is_rec = ends_with(l->names[i], ".mkrec"), is_tmp = ends_with(l->names[i], ".tmp") && strstr(l->names[i], ".mkrec.~mk") != NULL;
        unsigned long long age = now > l->mt[i] ? now - l->mt[i] : 0;
        if (!is_rec && !is_tmp) continue;                             /* only what this module wrote */
        if (all || (is_rec && age >= age_limit) || (is_tmp && age >= tmp_limit)) {
            snprintf(p, sizeof p, "%s\\%s", dir, l->names[i]);
            if (mk_os_delete(p) == 0) rem++; else keep++;
        } else keep++;
    }
    free(l);
    if (removed) *removed = rem;
    if (kept) *kept = keep;
    mk_os_rmdir(dir);
    return MK_OK;
}

long long mk_recovery_dir_size(const char *dir, int *files)
{
    rec_list *l;
    int i, n = 0;
    long long total = 0;
    if (files) *files = 0;
    if (!dir || !dir[0]) return 0;
    l = (rec_list *)calloc(1, sizeof *l);
    if (!l) return 0;
    mk_os_list_files(dir, collect, l);
    for (i = 0; i < l->n; i++) if (ends_with(l->names[i], ".mkrec")) { total += (long long)l->size[i]; n++; }
    free(l);
    if (files) *files = n;
    return total;
}
