/* dialogs.h: what the WP-1.20 files share (design 6.7, 6.9, appendix E, 4.6).
 *
 *   settings.c    the keys of appendix E (a table: type, default, range), validated reads, the round-trip self-check, the backup folder purge
 *   errors.c      every error code a person can meet with its Korean and English message (cause, then fix) and the one place that shows it
 *   dialogs.c     the dialog window (native controls, one column, Enter and Esc), the stamp dialogs (watermark, header and footer, page numbers,
 *                 Bates, remove), the tools (compress, password, flatten, properties), the settings dialog (built from the key table), Save As and
 *                 the first-use notice of Ctrl+S, the password prompt
 *
 * Thread rule (design 4.2): a dialog is UI. Whatever touches the document is a job for the doc thread (dt_job); the answer is posted back to the
 * dialog window (WM_MK_DLG) or to the annotation panel. Passwords live in the dialog's edit control and in one job's argument, are wiped when the
 * job ends, and are never logged, written to a setting or put in a state file. */
#ifndef MK_DIALOGS_H
#define MK_DIALOGS_H

#include "app.h"

#define WM_MK_DLG   (WM_APP + 50)       /* lParam: DResult * (to the hidden host window of dialogs.c; the UI thread frees it). WP-1.20 takes WM_APP + 50 to 59. */
#define WM_MK_DLG_STEP (WM_APP + 51)    /* WP-3.3, wParam: the serial of the dialog being opened: the next queued controls of it are made (dlg_step); no payload */

/* ------------------------------------------------------------------ settings.c */
enum { SK_ENUM = 1, SK_BOOL, SK_INT, SK_STR, SK_COLOUR, SK_ZOOM, SK_WPOS };
enum { ST_NONE = -1, ST_GENERAL = 0, ST_REDACT, ST_ANNOT, ST_BACKUP };      /* the tab of the settings dialog; ST_NONE: not in the dialog */
typedef struct { const char *key, *def; int type, lo, hi; const char *opts; int tab; } SKey;
int         settings_count(void);
void        settings_read_stats(long *n, double *ms);                         /* WP-3.3: reads of settings.ini so far and the time they took (ms) */
void        settings_snapshot_begin(void);                                    /* WP-3.3: until _end, on this thread, the reads of keys look in one copy of the file (nestable); never keep one across a message */
void        settings_snapshot_end(void);
const SKey *settings_def_at(int i);
const SKey *settings_def(const char *key);                                   /* NULL for an unknown key (Keys.<id> counts as a string key) */
int         settings_normalise(const SKey *d, const char *raw, char *out, size_t cap);   /* 1 when raw was valid as it stands; out is the clamped or default value either way */
void        settings_value(const char *key, char *out, size_t cap);          /* the validated value: the file's, clamped, or the default */
int         settings_num(const char *key);                                    /* bool and int keys */
int         settings_put(const char *key, const char *value);                /* validate, then write (0 ok) */
void        settings_put_async(const char *key, const char *value);          /* the same on a thread of its own (the UI thread never waits for a flush) */
int         settings_async_busy(void);
void        settings_async_wait(int ms);                                      /* at exit */
int         settings_selftest(char *err, size_t cap);                         /* the round trip on the test profile; 0 passed */
void        settings_selftest_json(mk_json_out *j);
typedef struct { int removed, kept, failed; long long bytes; } PurgeStat;
int         settings_purge_backups(int all, PurgeStat *st);                  /* BackupDays old copies (all: every copy) of the backup folder; the caller's thread */
int         settings_backups_of(const char *path_utf8, int drop, PurgeStat *st);   /* 1.0.3: the copies in the backup folder of a file with this name (st->kept; drop: they are deleted). The names there hold no folder. The caller's thread */
void        settings_purge_start(void);                                      /* once at start-up, on a thread of its own */
void        settings_purge_all_start(void);                                  /* 지금 비우기: every copy, on a thread of its own */
int         settings_purge_busy(void);
void        settings_backup_dir(wchar_t *out, size_t n);
void        settings_purge_json(mk_json_out *j);
long long   settings_backup_size(int *files);                                /* bytes and files of the backup folder (the settings dialog) */

/* ------------------------------------------------------------------ errors.c */
enum { ERR_STATUS = 1, ERR_SCREEN, ERR_DIALOG };
const wchar_t *err_text(const char *code);                                    /* the message in the current language (cause, then fix), NULL for a code with none */
void        err_show(const char *code, const char *detail_en, const char *subject_utf8, int where);   /* the one place an error is shown (counted, put in the ledger); subject: the path (the drive of LOCATION_UNAVAILABLE) */
void        err_split(const char *last_error, char *code, size_t ncode, char *msg, size_t nmsg);   /* "CODE: text" as mk_last_error gives it */
int         err_count(void);
void        err_dump(mk_json_out *j);
int         err_table_size(void);
const char *err_table_code(int i);

/* ------------------------------------------------------------------ dialogs.c */
void        dlg_init(HWND frame);
int         dlg_cmd(int cmd);                                                 /* a command of the table that opens a dialog: 1 when it was one */
int         dlg_holds(void);                                                  /* 1.1: a change waits for the owner password */
int         dlg_pending(void);                                                /* 1.0.1: a dialog's change is on its way to the document */
int         dlg_is_open(void);
void        dlg_step(int serial);                                             /* WP-3.3: a turn of the opening of a dialog (WM_MK_DLG_STEP, from the host window) */
void        dlg_close(void);
int         dlg_msg(MSG *m);                                                  /* the message loop: Tab, Enter and Esc of the open dialog; 1 when it took the message */
void        dlg_on_result(void *r);                                           /* WM_MK_DLG */
void        dlg_set_dpi(int dpi);
void        dlg_save_cmd(void);                                               /* Ctrl+S: the first-use notice, Save As by default, a repaired file */
void        dlg_save_as_ex(const wchar_t *given, int copy);                   /* 1.1: the same; copy: the name that is offered says that it is a copy (dlg_offer_save_as) */
void        dlg_save_as(const wchar_t *given);                                /* Ctrl+Shift+S (a script gives the name; NULL asks) */
void        dlg_offer_save_as(void);                                          /* WP-2.7 (C48): a save was refused because the file is locked: Save As is offered with the same document */
int         dlg_perm_gate(int cmd);                                         /* WP-2.9 (D4): 1 when the command waits for the owner password */
int         dlg_perm_hold(int need, void (*resume)(void *), void (*drop)(void *), void *arg);   /* the same for an action that does not come through a command: the permission it needs (MK_PERM_*), what runs after the password, what frees it on Cancel */
void        dlg_password_prompt(const wchar_t *path, int wrong);              /* a file that needs a password: ask for it and open it */
void        dlg_dump(mk_json_out *j);
int         dlg_selftest(char **t, int n, char *err, size_t cap);             /* 0 not mine, 1 done, -1 failed */
HWND        dlg_hwnd(void);
void        dlg_message(const wchar_t *text, int is_error);                  /* the open dialog's message line */
void        dlg_sheet(const wchar_t *title, const wchar_t *text);            /* WP-4.1: a read-only sheet of text with a Close button (About, the manual steps of the SumatraPDF bridge) */
int         dlg_en_save_as(void);
int         dlg_en_extra(void);                                               /* the tool dialogs need a document */
void        dlg_recover_open(int state);                                      /* WP-2.8: the question of a recovery file (recovery.c); state is MK_REC_READY, MK_REC_SEPARATE or MK_REC_ORIG_CHANGED */

/* hooks into other files of the shell (small additive edits, listed in the build note) */
void        annot_sync(int first0, int last0, int changed);                   /* annot_ui.c: a job that is not the annotation panel's changed the document (changed: it must now count as unsaved): read the state again, redraw pages */
void        annot_save_to(const wchar_t *path, int overwrite, int backup);    /* annot_ui.c: save the session to this file (the same one: Ctrl+S) */
void        annot_mark_saved(void);                                           /* annot_ui.c: the organiser wrote everything (annotations included): nothing is unsaved here any more */
int         frame_is_repaired(void);                                          /* frame.c: the open file needed repair */
const wchar_t *canvas_message(void);                                              /* canvas.c: the sentence of the error screen ("" when it shows none) */
void        dt_set_password(const char *utf8);                                /* docthread.c: the password for the next dt_open (wiped after use) */

#endif /* MK_DIALOGS_H */
