/* recovery.c: the recovery snapshot of the shell (WP-2.8; recovery.h, core.h "WP-2.8 addition", decision 0012).
 *
 * Threads (design 4.2, B17). The UI thread never touches a file of the profile for this feature and never calls the core: the timer queues a job (dt_job), the job
 * writes on the doc thread, and a small message comes back (WM_MK_REC) for the counters and the question. The only things the UI thread does itself are the queueing,
 * the question and the state JSON. One job at a time: while a write is queued or running the timer does not queue another.
 *
 * The doc thread keeps a hint of its own (g_dt_*): the path of the document whose recovery file it wrote or opened. After every job (docthread.c calls
 * rec_dt_after_job) a document that has no unsaved change any more loses its file: that is how a save, from any window or the organiser, deletes it.
 *
 * 1.0.1: only a file that this process wrote or recovered from is deleted without a question (g_own, which outlives the document: the job that deletes the file of a closed document runs after
 * the next one is open). A copy that the person put off with "later" is another file, stays as it is, and is asked about again; a save over its original goes through rec_dt_before_save. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "recovery.h"
#include "annot_ui.h"
#include "textedit_ui.h"
#include "dialogs.h"
#include "history.h"

enum { RM_SNAP = 1, RM_PROBE = 2 };

typedef struct { unsigned doc; LONG ask; char dir[1040], path[1040], file[64]; } RJob;
typedef struct {
    int                kind;
    unsigned           doc;
    int                status, stale, corrupt_deleted;
    char               code[48], msg[260], path[1040];
    mk_recovery_info   info;
} RMsg;

static struct {
    char           dir[1040];                 /* "<profile>\recovery" or "" */
    int            interval_ms, crash_stage, inited;
    /* the document */
    int            active, timer_on, busy, written, warned, private_open;
    char           path[1040];
    unsigned       doc;
    /* the question */
    int            offered, answered;
    mk_recovery_info offer;
    int            offer_for_doc;
    /* counters */
    int            n_ticks, n_queued, n_results, n_written, n_unchanged, n_clean, n_private, n_unsupported, n_failed, n_probes, n_offers, n_recovered, n_discarded, n_later, n_forget_jobs, end_answer;
    int            n_corrupt_deleted, n_changed_offers, n_separate_offers, n_closed_forget, n_skipped_state;
    int            n_unreadable, probe_tries, retry_probe;     /* WP-4.8 (C153 / R19): a recovery file that is there and cannot be read now is kept, and looked at again at the next ticks (three times) */
    double         write_ms_last, write_ms_max, write_ms_sum, ui_ms_max;
    unsigned long long tail_last;
    char           last_iso[24], last_error[300], last_reason[200];
    volatile LONG  sweeps, sweep_removed, sweep_kept, purges;
} rc;

static volatile LONG g_jobs;                 /* jobs queued and not finished (the process waits for them at exit) */
static volatile LONG g_forgotten;            /* files deleted by the doc thread after a save or an undo */
/* doc thread only */
static int  g_dt_written;
static char g_dt_path[1040];
static struct { char path[1040], file[64]; } g_own[4];      /* 1.0.1: the recovery files that belong to this process, by document */
static int  g_own_next;

static void own_set(const char *path, const char *file)
{
    int i;
    for (i = 0; i < 4; i++) if (g_own[i].file[0] && !strcmp(g_own[i].path, path)) break;
    if (i == 4) { i = g_own_next; g_own_next = (g_own_next + 1) % 4; }
    snprintf(g_own[i].path, sizeof g_own[i].path, "%s", path);
    snprintf(g_own[i].file, sizeof g_own[i].file, "%s", file);
}

static void own_forget(const char *dir, const char *path)     /* deletes this process's recovery file of the document, and no other */
{
    int i;
    for (i = 0; i < 4; i++) if (g_own[i].file[0] && !strcmp(g_own[i].path, path)) { mk_recovery_forget_file(dir, g_own[i].file); g_own[i].file[0] = 0; }
}

static HWND frame(void) { return frame_hwnd(); }

/* ------------------------------------------------------------------ switches */

static int allowed(void)
{
    return rc.dir[0] && hist_profile()[0] && hist_enabled() && settings_get_int("RememberFiles", 1) != 0 && settings_get_int("RecoverySnapshots", 1) != 0;
}

const char *rec_dir(void) { return rc.dir; }

int rec_off_reason(void)
{
    if (!rc.inited || !rc.dir[0] || !hist_profile()[0] || rc.private_open) return -1;       /* a private open is the person's choice; a run without a profile folder has no safety net by design */
    if (settings_get_int("RememberFiles", 1) == 0 || !hist_enabled()) return 1;
    if (settings_get_int("RecoverySnapshots", 1) == 0) return 2;
    return 0;
}

void rec_init(const char *profile_utf8, int interval_ms, int crash_stage, int crash_skip)
{
    memset(&rc, 0, sizeof rc);
    rc.interval_ms = interval_ms > 0 ? interval_ms : 60000;
    rc.crash_stage = crash_stage;
    if (profile_utf8 && profile_utf8[0]) snprintf(rc.dir, sizeof rc.dir, "%s\\recovery", profile_utf8);
    rc.inited = 1;
    mk_recovery_test(0, crash_stage, crash_skip);
}

/* ------------------------------------------------------------------ doc thread */

void rec_dt_reset(void) { g_dt_written = 0; g_dt_path[0] = 0; }

void rec_dt_opened_recovered(const char *path_utf8, const char *file)
{
    g_dt_written = 1;
    snprintf(g_dt_path, sizeof g_dt_path, "%s", path_utf8 ? path_utf8 : "");
    own_set(g_dt_path, file);
}

int rec_dt_before_save(mk_session *s, const char *target_utf8) { return rc.dir[0] ? mk_recovery_before_save(s, rc.dir, target_utf8) : 0; }

void rec_dt_after_save(int before, int ok, const char *target_utf8)
{
    if (before && ok) mk_recovery_forget(rc.dir, target_utf8);        /* a redaction or a clean-up went over the original: no copy of what it removed stays behind */
}

void rec_dt_after_job(mk_session *s)
{
    if (!g_dt_written || !s) return;
    if (!mk_is_dirty(s)) {
        own_forget(rc.dir, g_dt_path);
        g_dt_written = 0;
        InterlockedIncrement(&g_forgotten);
    }
}

static void post_msg(RMsg *m)
{
    if (!dt_post_to(frame(), WM_MK_REC, m)) free(m);
}

static int snap_job(mk_session *s, void *arg)
{
    RJob *j = (RJob *)arg;
    RMsg *m = (RMsg *)calloc(1, sizeof *m);
    if (m) {
        m->kind = RM_SNAP;
        m->doc = j->doc;
        snprintf(m->path, sizeof m->path, "%s", j->path);
        if (!s || j->doc != dt_job_doc()) m->stale = 1;
        else {
            mk_status st = mk_recovery_write(s, j->dir, &m->info);
            m->status = (int)st;
            if (st != MK_OK) {
                const char *e = mk_last_error(s), *colon = e ? strchr(e, ':') : NULL;
                snprintf(m->code, sizeof m->code, "%.*s", colon ? (int)(colon - e) : 0, e ? e : "");
                snprintf(m->msg, sizeof m->msg, "%s", colon ? colon + 2 : (e ? e : ""));
            } else if (m->info.skipped == MK_REC_WRITTEN) { g_dt_written = 1; snprintf(g_dt_path, sizeof g_dt_path, "%s", j->path); own_set(j->path, m->info.file); }
            else if (m->info.skipped == MK_REC_SKIP_CLEAN || m->info.skipped == MK_REC_SKIP_PRIVATE) g_dt_written = 0;
        }
        post_msg(m);
    }
    free(j);
    InterlockedDecrement(&g_jobs);
    return 0;
}

static int probe_job(mk_session *s, void *arg)
{
    RJob *j = (RJob *)arg;
    RMsg *m = (RMsg *)calloc(1, sizeof *m);
    (void)s;
    if (m) {
        m->kind = RM_PROBE;
        m->doc = j->doc;
        snprintf(m->path, sizeof m->path, "%s", j->path);
        m->status = (int)mk_recovery_probe(j->dir, j->path, &m->info);
        if (m->info.state == MK_REC_CORRUPT) { mk_recovery_forget_file(j->dir, m->info.file); m->corrupt_deleted = 1; }     /* never offered, and no use to anyone */
        post_msg(m);
    }
    free(j);
    InterlockedDecrement(&g_jobs);
    return 0;
}

static int forget_job(mk_session *s, void *arg)
{
    RJob *j = (RJob *)arg;
    (void)s;
    if (j->file[0]) mk_recovery_forget_file(j->dir, j->file);                 /* the one the person was asked about */
    else own_forget(j->dir, j->path);
    free(j);
    InterlockedDecrement(&g_jobs);
    return 0;
}

/* 1.0.1: the snapshot at the end of the session. g_end is the answer to the question with this number: 1 nothing unsaved or all of it written, 2 not written. */
static volatile LONG g_end, g_end_ask;

static int end_job(mk_session *s, void *arg)
{
    RJob *j = (RJob *)arg;
    int ok = 1;
    if (s && j->doc == dt_job_doc() && mk_is_dirty(s)) {
        mk_recovery_info info;
        ok = j->dir[0] && mk_recovery_write(s, j->dir, &info) == MK_OK && (info.skipped == MK_REC_WRITTEN || info.skipped == MK_REC_SKIP_UNCHANGED);
        if (ok) { g_dt_written = 1; snprintf(g_dt_path, sizeof g_dt_path, "%s", j->path); own_set(j->path, info.file); }
    }
    if (j->ask == g_end_ask) InterlockedExchange(&g_end, ok ? 1 : 2);
    free(j);
    InterlockedDecrement(&g_jobs);
    return 0;
}

static RJob *new_job(const char *path)
{
    RJob *j = (RJob *)calloc(1, sizeof *j);
    if (!j) return NULL;
    j->doc = frame_doc();
    snprintf(j->dir, sizeof j->dir, "%s", rc.dir);
    snprintf(j->path, sizeof j->path, "%s", path);
    return j;
}

static void submit(dt_job_fn fn, RJob *j)
{
    if (!j) return;
    InterlockedIncrement(&g_jobs);
    if (fn == snap_job) dt_job_quiet(fn, j); else dt_job(fn, j);
}

/* ------------------------------------------------------------------ UI thread */

static void stop_timer(void)
{
    if (rc.timer_on && frame()) KillTimer(frame(), T_REC);
    rc.timer_on = 0;
}

void rec_doc_opened(const wchar_t *path, int private_open, int was_recovery)
{
    char u[1040];
    stop_timer();
    rc.active = rc.busy = rc.written = rc.warned = 0;
    rc.offered = 0;
    rc.probe_tries = rc.retry_probe = 0;
    rc.private_open = private_open != 0;
    if (!rc.inited || !path || !path[0]) return;
    hist_path_utf8(path, u, sizeof u);
    snprintf(rc.path, sizeof rc.path, "%s", u);
    rc.doc = frame_doc();
    if (private_open || !allowed()) return;                                   /* a private open, RememberFiles = 0, no profile or the setting off: nothing is written, nothing is offered */
    rc.active = 1;
    rc.written = was_recovery;                                                /* a recovered session already has its file */
    if (frame()) { SetTimer(frame(), T_REC, (UINT)rc.interval_ms, NULL); rc.timer_on = 1; }
    if (!was_recovery) { RJob *j = new_job(rc.path); rc.n_probes++; submit(probe_job, j); }
}

void rec_doc_gone(void)
{
    if (!rc.inited) return;
    stop_timer();
    if (rc.dir[0] && rc.path[0] && (rc.written || rc.busy)) { RJob *j = new_job(rc.path); rc.n_closed_forget++; submit(forget_job, j); }      /* only what this window made: a file it never wrote (the answer was "later") stays */
    rc.active = rc.written = rc.busy = 0;
    rc.offered = 0;
}

void rec_tick(void)
{
    rc.n_ticks++;
    if (!rc.active) return;
    if (!allowed()) {                                                         /* switched off while the document is open: the file goes with the setting */
        RJob *j;
        if (rc.written) { j = new_job(rc.path); rc.written = 0; submit(forget_job, j); }
        return;
    }
    if (canvas_state() != 2 || rc.busy || rc.offered) return;                 /* nothing open, a write still running, or the question not answered yet */
    if (rc.retry_probe) {                                                     /* WP-4.8 (C153): the file of an earlier run could not be read at the last look: look again before a snapshot could replace it */
        RJob *j = new_job(rc.path);
        rc.retry_probe = 0;
        if (j) { rc.n_probes++; submit(probe_job, j); }
        return;
    }
    if (!annot_dirty() && !rc.written) return;                                /* nothing unsaved and no file to take back */
    {
        RJob *j = new_job(rc.path);
        if (!j) return;
        rc.busy = 1;
        rc.n_queued++;
        submit(snap_job, j);
    }
}

static void to_local(unsigned long long ft, char *out, size_t cap)
{
    FILETIME f, l;
    SYSTEMTIME st;
    f.dwLowDateTime = (DWORD)(ft & 0xFFFFFFFFu);
    f.dwHighDateTime = (DWORD)(ft >> 32);
    if (FileTimeToLocalFileTime(&f, &l) && FileTimeToSystemTime(&l, &st)) snprintf(out, cap, "%04u-%02u-%02u %02u:%02u", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);
    else snprintf(out, cap, "?");
}

int rec_dialog_info(char *iso, size_t cap, unsigned long long *time_ft, int *state)
{
    if (!rc.offered) return 0;
    if (iso) to_local(rc.offer.time_ft, iso, cap);
    if (time_ft) *time_ft = rc.offer.time_ft;
    if (state) *state = rc.offer.state;
    return 1;
}

void rec_on_result(void *p)
{
    RMsg *m = (RMsg *)p;
    double t0 = app_ms();
    if (!m) return;
    rc.n_results++;
    if (m->kind == RM_SNAP) {
        if (m->doc != frame_doc() || strcmp(m->path, rc.path) != 0) { rc.n_skipped_state++; free(m); return; }       /* the document was replaced while the job ran: its result is not this window's */
        rc.busy = 0;
        if (m->stale) { free(m); return; }
        if (m->status != MK_OK) {
            rc.n_failed++;
            snprintf(rc.last_error, sizeof rc.last_error, "%s: %s", m->code, m->msg);
            if (!rc.warned) { rc.warned = 1; err_show("RECOVERY_WRITE_FAILED", m->msg, NULL, ERR_STATUS); }       /* once per document: the safety net is off, and why */
        } else switch (m->info.skipped) {
            case MK_REC_WRITTEN:
                rc.n_written++;
                rc.written = 1;
                rc.write_ms_last = m->info.ms;
                rc.write_ms_sum += m->info.ms;
                if (m->info.ms > rc.write_ms_max) rc.write_ms_max = m->info.ms;
                rc.tail_last = m->info.tail_bytes;
                snprintf(rc.last_iso, sizeof rc.last_iso, "%s", m->info.iso);
                break;
            case MK_REC_SKIP_UNCHANGED: rc.n_unchanged++; break;
            case MK_REC_SKIP_CLEAN: rc.n_clean++; rc.written = 0; break;
            case MK_REC_SKIP_PRIVATE: rc.n_private++; rc.written = 0; snprintf(rc.last_reason, sizeof rc.last_reason, "%s", m->info.reason); break;
            default: rc.n_unsupported++; snprintf(rc.last_reason, sizeof rc.last_reason, "%s", m->info.reason); break;
        }
    } else if (m->kind == RM_PROBE) {
        if (m->doc != frame_doc() || strcmp(m->path, rc.path) != 0 || !rc.active) { rc.n_skipped_state++; free(m); if (rc.ui_ms_max < app_ms() - t0) rc.ui_ms_max = app_ms() - t0; return; }
        if (m->corrupt_deleted) rc.n_corrupt_deleted++;
        if (m->info.state == MK_REC_UNREADABLE) { rc.n_unreadable++; rc.retry_probe = rc.probe_tries < 3; rc.probe_tries++; }       /* kept, never deleted for a read that failed; asked again at the next tick */
        else rc.retry_probe = 0;
        if (m->info.state == MK_REC_READY || m->info.state == MK_REC_ORIG_CHANGED || m->info.state == MK_REC_SEPARATE) {
            rc.offer = m->info;
            rc.offered = 1;
            rc.offer_for_doc = (int)m->doc;
            rc.n_offers++;
            if (m->info.state == MK_REC_ORIG_CHANGED) rc.n_changed_offers++;
            if (m->info.state == MK_REC_SEPARATE) rc.n_separate_offers++;
            dlg_recover_open(m->info.state);
            if (!dlg_is_open()) rc.offered = 0;                                  /* the window could not show it (no document any more): nothing is waiting for an answer */
        }
    }
    free(m);
    if (app_ms() - t0 > rc.ui_ms_max) rc.ui_ms_max = app_ms() - t0;
}

void rec_forget_current(void)                                       /* a recovery file that is damaged: it goes (the probe job looks again and deletes that one) */
{
    if (!rc.dir[0] || !rc.path[0]) return;
    rc.written = 0;
    submit(probe_job, new_job(rc.path));
}

void rec_answer(int what)
{
    rc.offered = 0;
    if (what == REC_RECOVER) {
        rc.n_recovered++;
        frame_recover_open();                                                 /* the same file again, from the recovery file */
    } else if (what == REC_DISCARD) {
        RJob *j = new_job(rc.path);
        rc.n_discarded++;
        rc.written = 0;
        if (j) snprintf(j->file, sizeof j->file, "%s", rc.offer.file);
        submit(forget_job, j);
        rc.n_probes++;
        submit(probe_job, new_job(rc.path));                                  /* 1.0.1: an older one may be waiting for its answer */
        frame_notice(ui_w(US_REC_DISCARDED));
    } else rc.n_later++;                                                      /* kept: the next open asks again */
}

int rec_session_end(void)
{
    DWORD t0 = GetTickCount();
    RJob *j;
    if (canvas_state() != 2 || (!annot_dirty() && !annot_pending() && !te_pending() && !dlg_pending())) return 1;
    j = new_job(rc.path);
    if (!j) return 0;
    if (!rc.active || !allowed()) j->dir[0] = 0;                              /* nothing is written for this document (private, switched off): only the question whether it is unsaved */
    InterlockedExchange(&g_end, 0);
    j->ask = InterlockedIncrement(&g_end_ask);
    submit(end_job, j);
    while (!g_end && GetTickCount() - t0 < 3000) Sleep(5);                    /* Windows waits five seconds for the answer; a job that takes longer counts as not written */
    if (g_end == 1 && rc.active) rc.written = 1;
    return g_end == 1;
}

void rec_shutdown(void)
{
    DWORD t0 = GetTickCount();
    while (g_jobs > 0 && GetTickCount() - t0 < 1500) Sleep(5);
}

/* ------------------------------------------------------------------ the folder: sweep, purge, size */

static DWORD WINAPI sweep_thread(LPVOID arg)
{
    int removed = 0, kept = 0, all = arg != NULL;
    if (rc.dir[0]) mk_recovery_sweep(rc.dir, REC_DAYS, all, &removed, &kept);
    InterlockedExchangeAdd(&rc.sweep_removed, removed);
    InterlockedExchange(&rc.sweep_kept, kept);
    if (all) InterlockedIncrement(&rc.purges); else InterlockedIncrement(&rc.sweeps);
    return 0;
}

void rec_start(void)
{
    HANDLE h;
    if (!rc.inited || !rc.dir[0] || !hist_profile()[0]) return;
    h = CreateThread(NULL, 0, sweep_thread, NULL, 0, NULL);
    if (h) CloseHandle(h);
}

void rec_purge_all_start(void)
{
    HANDLE h;
    if (!rc.dir[0]) return;
    h = CreateThread(NULL, 0, sweep_thread, (LPVOID)1, 0, NULL);
    if (h) CloseHandle(h);
}

long long rec_dir_size(int *files)
{
    if (!rc.dir[0]) { if (files) *files = 0; return 0; }
    return mk_recovery_dir_size(rc.dir, files);
}

/* ------------------------------------------------------------------ state and script commands */

void rec_dump(mk_json_out *j)
{
    int files = 0;
    long long bytes = rc.dir[0] ? mk_recovery_dir_size(rc.dir, &files) : 0;
    char loc[24];
    mk_json_begin_object(j);
    mk_json_kstr(j, "dir", rc.dir);
    mk_json_kbool(j, "enabled", allowed());
    mk_json_kbool(j, "setting", settings_get_int("RecoverySnapshots", 1) != 0);
    mk_json_kint(j, "interval_ms", rc.interval_ms);
    mk_json_kbool(j, "active", rc.active != 0);
    mk_json_kbool(j, "timer", rc.timer_on != 0);
    mk_json_kbool(j, "written", rc.written != 0);
    mk_json_kbool(j, "busy", rc.busy != 0);
    mk_json_kint(j, "jobs", g_jobs);
    mk_json_kstr(j, "path", rc.path);
    mk_json_kint(j, "ticks", rc.n_ticks);
    mk_json_kint(j, "queued", rc.n_queued);
    mk_json_kint(j, "results", rc.n_results);
    mk_json_kint(j, "written_count", rc.n_written);
    mk_json_kint(j, "unchanged", rc.n_unchanged);
    mk_json_kint(j, "clean", rc.n_clean);
    mk_json_kint(j, "private", rc.n_private);
    mk_json_kint(j, "unsupported", rc.n_unsupported);
    mk_json_kint(j, "failed", rc.n_failed);
    mk_json_kstr(j, "last_error", rc.last_error);
    mk_json_kstr(j, "last_reason", rc.last_reason);
    mk_json_kint(j, "probes", rc.n_probes);
    mk_json_kint(j, "offers", rc.n_offers);
    mk_json_kint(j, "offers_original_changed", rc.n_changed_offers);
    mk_json_kint(j, "offers_separate", rc.n_separate_offers);
    mk_json_kint(j, "recovered", rc.n_recovered);
    mk_json_kint(j, "discarded", rc.n_discarded);
    mk_json_kint(j, "later", rc.n_later);
    mk_json_kint(j, "corrupt_deleted", rc.n_corrupt_deleted);
    mk_json_kint(j, "unreadable_kept", rc.n_unreadable);                             /* WP-4.8 (C153): probes that found a file they could not read: it was kept */
    mk_json_kint(j, "probe_tries", rc.probe_tries);
    mk_json_kint(j, "forgotten_by_doc_thread", g_forgotten);
    mk_json_kint(j, "forget_on_close", rc.n_closed_forget);
    mk_json_kint(j, "end_answer", rc.end_answer);
    mk_json_knum(j, "write_ms_last", rc.write_ms_last);
    mk_json_knum(j, "write_ms_max", rc.write_ms_max);
    mk_json_knum(j, "write_ms_avg", rc.n_written ? rc.write_ms_sum / rc.n_written : 0.0);
    mk_json_knum(j, "ui_result_ms_max", rc.ui_ms_max);
    mk_json_kint(j, "tail_bytes_last", (long long)rc.tail_last);
    mk_json_kstr(j, "last_written_utc", rc.last_iso);
    mk_json_kint(j, "files", files);
    mk_json_kint(j, "bytes", bytes);
    mk_json_kint(j, "sweeps", rc.sweeps);
    mk_json_kint(j, "purges", rc.purges);
    mk_json_kint(j, "swept_removed", rc.sweep_removed);
    mk_json_kint(j, "swept_kept", rc.sweep_kept);
    mk_json_key(j, "offer");
    mk_json_begin_object(j);
    mk_json_kbool(j, "pending", rc.offered != 0);
    mk_json_kint(j, "state", rc.offer.state);
    mk_json_kstr(j, "utc", rc.offer.iso);
    to_local(rc.offer.time_ft, loc, sizeof loc);
    mk_json_kstr(j, "local", rc.offer.time_ft ? loc : "");
    mk_json_kint(j, "orig_size", (long long)rc.offer.orig_size);
    mk_json_kint(j, "cur_size", (long long)rc.offer.cur_size);
    mk_json_kint(j, "pages", rc.offer.pages);
    mk_json_end_object(j);
    mk_json_end_object(j);
}

static int g_want_written = 1;
static int pred_written(void) { return rc.n_written >= g_want_written && !rc.busy; }
static int pred_idle(void) { return g_jobs == 0 && !rc.busy; }
static int pred_offer(void) { return rc.offered != 0; }

int rec_selftest(char **t, int n, char *err, size_t cap)
{
    const char *c = t[0];
    if (strncmp(c, "rec-", 4) && strncmp(c, "assert-rec", 10)) return 0;
    if (!strcmp(c, "rec-tick")) { rec_tick(); return 1; }                                    /* the timer's work now, without waiting for it */
    if (!strcmp(c, "rec-kill")) {                                                              /* a kill: this process, at once, nothing runs after it (the test's own pid) */
        TerminateProcess(GetCurrentProcess(), (UINT)(n >= 2 ? atoi(t[1]) : 137));
        return 1;
    }
    if (!strcmp(c, "rec-session") && n >= 2) {                                                  /* 1.0.1: what Windows sends at a shutdown: query (the answer: end_answer), end, cancel */
        if (!strcmp(t[1], "query")) rc.end_answer = SendMessageW(frame(), WM_QUERYENDSESSION, 0, 0) != 0;
        else SendMessageW(frame(), WM_ENDSESSION, !strcmp(t[1], "end"), n >= 3 && !strcmp(t[2], "closeapp") ? ENDSESSION_CLOSEAPP : 0);
        return 1;
    }
    if (!strcmp(c, "rec-wait-written") && n >= 2) {                                           /* until a snapshot of this document has been written (and the job is done) */
        g_want_written = n >= 3 ? atoi(t[2]) : 1;                                              /* the number of snapshots written by this process so far, at least */
        if (g_want_written < 1) g_want_written = 1;
        st_wait_for(pred_written, atof(t[1]), "a recovery snapshot");
        return 1;
    }
    if (!strcmp(c, "rec-fail-reopen")) { mk_recovery_test_fail_reopen(); return 1; }          /* WP-4.G (RR-4): the next reopen of a recovery file fails as an out-of-memory error, once */
    if (!strcmp(c, "rec-wait-idle") && n >= 2) { st_wait_for(pred_idle, atof(t[1]), "the recovery jobs"); return 1; }
    if (!strcmp(c, "rec-wait-offer") && n >= 2) { st_wait_for(pred_offer, atof(t[1]), "the recovery question"); return 1; }
    if (!strcmp(c, "assert-rec") && n >= 3) {
        mk_json_out j;
        char key[80];
        const char *at;
        int got;
        mk_json_init(&j);
        rec_dump(&j);
        snprintf(key, sizeof key, "\"%s\":", t[1]);
        at = strstr(mk_json_cstr(&j), key);
        got = at ? atoi(at + strlen(key)) : -999999;
        if (!at || got != atoi(t[2])) snprintf(err, cap, "recovery %s is %d, want %s", t[1], got, t[2]);
        mk_json_free(&j);
        return at && got == atoi(t[2]) ? 1 : -1;
    }
    if (!strcmp(c, "assert-rec-at-least") && n >= 3) {
        mk_json_out j;
        char key[80];
        const char *at;
        int got;
        mk_json_init(&j);
        rec_dump(&j);
        snprintf(key, sizeof key, "\"%s\":", t[1]);
        at = strstr(mk_json_cstr(&j), key);
        got = at ? atoi(at + strlen(key)) : -999999;
        if (!at || got < atoi(t[2])) snprintf(err, cap, "recovery %s is %d, want at least %s", t[1], got, t[2]);
        mk_json_free(&j);
        return at && got >= atoi(t[2]) ? 1 : -1;
    }
    return 0;
}
