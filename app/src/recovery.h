/* recovery.h: the recovery snapshot of the shell (WP-2.8; design 4.6 "Recovery snapshot", 4.8; decision 0012).
 *
 * Every 60 s (the test switch --test-recovery-ms makes it shorter) a document with unsaved changes is written as a recovery file in `<profile>\recovery\` by a job on the
 * doc thread (the UI thread only queues it, B17). On the next open of the same file after a kill, a question is asked once: recover, delete or later. The core does the
 * work (mk_recovery_*, core.h); this file is the schedule, the doc-thread jobs, the lifecycle and the self-test commands.
 *
 * Written only when: there is a profile folder, the setting RecoverySnapshots is on (default), RememberFiles is on (a person who asks the program to remember nothing
 * does not get document content on disk), and the document was not opened privately (Ctrl+Shift+O, --private).
 * Deleted: when the document is saved or its changes are undone (the doc thread, after the job that did it), on a clean close, a replacement by another document (also
 * "don't save"), "delete" in the question, and by the start-up sweep when older than 7 days.
 * Messages: WM_APP + 130 (WM_MK_REC) to the frame window. Timer: id 78 on the frame window. */
#ifndef MK_RECOVERY_H
#define MK_RECOVERY_H

#include "app.h"

#define WM_MK_REC (WM_APP + 130)       /* lParam: RMsg * (the UI thread frees it with free() after dt_result_handled) */
#define T_REC 78                       /* the snapshot timer of the frame window */
#define REC_DAYS 7                     /* files older than this are swept at start */

enum { REC_RECOVER = 1, REC_DISCARD = 2, REC_LATER = 3 };      /* the answers of the question */

/* UI thread */
void        rec_init(const char *profile_utf8, int interval_ms, int crash_stage, int crash_skip);   /* the profile folder ("" = none) and the test switches; before the first window */
void        rec_start(void);                                                       /* the first idle after the first paint: the sweep of old files on a thread of its own */
void        rec_doc_opened(const wchar_t *path, int private_open, int was_recovery);   /* a document is open: arm the timer, look for a recovery file to offer */
void        rec_doc_gone(void);                                                    /* the document is closed or replaced and the person accepted losing its changes: delete its file */
void        rec_tick(void);                                                        /* WM_TIMER T_REC */
void        rec_on_result(void *msg);                                              /* WM_MK_REC */
void        rec_forget_current(void);                                              /* the recovery file of the document of this window cannot be opened: delete it */
void        rec_answer(int what);                                                  /* the question was answered (dialogs.c) */
void        rec_shutdown(void);                                                    /* the process ends: wait (at most 1.5 s) for the jobs that are queued */
const char *rec_dir(void);                                                         /* "<profile>\recovery", "" without a profile */
int         rec_dialog_info(char *iso, size_t cap, unsigned long long *time_ft, int *state);   /* what the open question shows */
void        rec_purge_all_start(void);                                             /* "Empty now" in Settings: every recovery file, on a thread of its own */
long long   rec_dir_size(int *files);
int         rec_off_reason(void);                                                  /* WP-2.7 (C66): 1 RememberFiles is off, 2 RecoverySnapshots is off, 0 a copy will be written, -1 nothing to say (a private open, no profile folder) */
void        rec_dump(mk_json_out *j);
int         rec_selftest(char **t, int n, char *err, size_t cap);                  /* the `rec-*` script commands: 0 not mine, 1 done, -1 failed */

/* doc thread (called from docthread.c) */
void        rec_dt_reset(void);                                                    /* a document was closed or another one opened */
void        rec_dt_opened_recovered(const char *path_utf8);                        /* the session was opened from a recovery file: its file stays until a save or a discard */
void        rec_dt_after_job(mk_session *s);                                       /* after every job: a saved or undone document has no recovery file any more */

#endif /* MK_RECOVERY_H */
