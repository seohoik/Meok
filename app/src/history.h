/* history.h: what history.c, settings.c and home.c share (WP-1.15; design 4.8, 5.9, 6.3).
 *
 *   settings.c   settings.ini: `key = value`, UTF-8 without BOM, unknown keys, comments and order kept, temp file plus MoveFileExW.
 *                WP-1.20 extends it (the keys of appendix E); this package reads RememberFiles and nothing else.
 *   history.c    history.tsv and session.tsv, the profile folder, the named mutex, the single-file mutex, the writer thread
 *                and the file-exists thread. The UI thread never touches a file of the profile (design 4.2 and B17).
 *   home.c       the home screen (no document open), the recent-file list behind it, the palette's `#`.
 *
 * Profile folder (4.8): `--test-profile-dir DIR` (tests only), else `meok.portable` beside the exe means `.\data\`, else
 * `%LOCALAPPDATA%\Meok\`. A self-test or a --ghost or --background run without one of the first two has NO profile: nothing is read or
 * written, so no test and no benchmark can add to the user's history. */
#ifndef MK_HISTORY_H
#define MK_HISTORY_H

#include "app.h"

#define WM_MK_HISTORY (WM_APP + 8)      /* lParam: hist_snap *   (hist_snap_free) */
#define WM_MK_EXIST   (WM_APP + 9)      /* lParam: hist_exist *  (free) */

/* ------------------------------------------------------------------ settings.c */
void        settings_set_dir(const wchar_t *dir);                          /* the profile folder; "" = none */
int         settings_get(const char *key, char *out, size_t cap);          /* 1 when the key is present */
int         settings_get_int(const char *key, int def);
int         settings_set(const char *key, const char *value);              /* 0 ok; keeps every other line as it was */
void        settings_dump(mk_json_out *j);

/* ------------------------------------------------------------------ the profile's writes (WP-3.7, carried C57) */
/* A profile file is replaced whole: a temp file beside it, then MoveFileExW. A refusal of the moment (the file is held by another program for a few
 * milliseconds: ERROR_ACCESS_DENIED, ERROR_SHARING_VIOLATION, ERROR_LOCK_VIOLATION) is waited out by the writers, on a thread that is not the UI thread,
 * for a budget of about one second; every other error fails at once. The wait is OUTSIDE the named mutex: a writer repeats its whole cycle
 * (lock, read, change, write, unlock), so another process is never kept waiting while one of them sleeps. */
typedef struct { volatile LONG retries, giveups; } hist_iostat;           /* waits taken; budgets that ran out */
typedef struct { double t0, budget; int step; hist_iostat *st; } hist_retry;
#define HIST_RETRY_MS 1000                                                 /* the budget of one write: the save pipeline waits 240 ms (mk_os_replace) and 200 ms (create); this is the same scale with room for a slow scan */
int         hist_io_transient(DWORD err);                                  /* 1 for the three refusals above */
int         hist_write_once(const wchar_t *path, const char *data, size_t n);   /* one attempt: temp file, flush, replace; 1 ok; 0 with the Windows error left in GetLastError(), no temp file left */
void        hist_retry_begin(hist_retry *r, int budget_ms, hist_iostat *st);    /* budget 0: no wait, no give-up (the UI thread) */
int         hist_retry_next(hist_retry *r, DWORD err);                     /* the attempt failed with `err`: 1 after a short wait (try again), 0 for another error or a spent budget (counted as a give-up) */
void        hist_test_read_fail(unsigned mask);                             /* self-test (WP-4.8, C153): 1 history.tsv, 2 session.tsv, 4 settings.ini open but fail to read; 0 = none */
unsigned    hist_test_read_fail_mask(void);
int         hist_io_selftest(char *err, size_t cap);                       /* the helper, in this process; 0 passed (the script command io-selftest) */
int         hist_stat(const char *name);                                   /* a counter of the writers by name, -1 unknown (the script command wait-hist) */
void        settings_io_json(mk_json_out *j);                              /* the settings writer's counters, for the history block of the state file */
int         settings_io_stat(const char *name);
void        settings_try_note(int rc, double ms);                          /* the script command settings-try: what one UI-thread settings_set answered and how long it took */

/* ------------------------------------------------------------------ history.c */
typedef struct {
    char   *path;                  /* UTF-8, absolute */
    char    opened[32];            /* "2026-12-18T09:12:00.123Z" */
    int     count, pinned, page;   /* page: 1-based */
    char    zoom[16];              /* "", "fit-page", "fit-width" or a percent such as "125" */
    float   scroll;                /* points below the top of `page` */
    char    missing[32];           /* when the file was first found missing, "" while present */
    int     exists;                /* UI only: -1 not checked yet, 0 missing, 1 present */
} hist_entry;
typedef struct { int pid, page; char *path; } hist_unclosed;
typedef struct { unsigned seq; int n; hist_entry *e; int nu; hist_unclosed *u; int no_e, no_u; } hist_snap;     /* no_e, no_u (1.1): that list could not be read this time: the one from before stays */
typedef struct { char path[1040]; int exists; } hist_exist;

int         hist_init(const char *profile_utf8, int test_profile);         /* 1 when there is a profile; test_profile: the mutex names get a suffix */
int         hist_lock(void);                                               /* the named mutex Local\Meok.history; 0 after 5 s */
void        hist_unlock(void);
void        hist_snap_free(hist_snap *s);
int         hist_parse_time(const char *iso, FILETIME *ft);
void        hist_go(void);                                                 /* after the first paint: start the writer and load */
void        hist_stop(void);                                               /* flush, wait for the writer (at most 1.5 s) */
int         hist_enabled(void);
int         hist_busy(void);                                               /* queued or running work, or a result not yet handled */
const char *hist_profile(void);
int         hist_loaded(void);
void        hist_set_debounce(int ms);
int         hist_debounce(void);
void        hist_on_snap(hist_snap *s);                                    /* WM_MK_HISTORY */
void        hist_on_exist(hist_exist *x);                                  /* WM_MK_EXIST */
int         hist_count(void);
const hist_entry *hist_entry_at(int i);
int         hist_test_profile(void);                                       /* 1 under --test-profile-dir */
int         hist_find(const char *path_utf8);                              /* model index or -1 */
int         hist_list(const wchar_t *filter, int *idx, int max);           /* pinned first, then by last opened; every word of the filter must match name or path */
int         hist_unclosed_count(void);
const hist_unclosed *hist_unclosed_at(int i);
void        hist_touch(const char *path_utf8);                             /* a document was opened (no call for a private open) */
void        hist_view(const char *path_utf8, int page, const char *zoom, float scroll);   /* the view changed: debounced by the caller */
void        hist_pin(const char *path_utf8, int on);
void        hist_remove(const char *path_utf8);
void        hist_clear(void);                                              /* every entry that is not pinned, and the unclosed documents */
void        hist_relocate(const char *old_path, const char *new_path);
void        hist_session_set(const char *path, int page);                  /* this window shows `path` at `page` (path NULL: the same one) */
void        hist_session_clear(void);
void        hist_session_drop_dead(void);                                  /* the unclosed documents were reopened or dismissed */
void        hist_check(const char **paths, int n);                         /* ask the checker thread whether these files exist */
void        hist_import(const char *file_utf8);                            /* SumatraPDF-settings.txt, read only */
void        hist_dump(mk_json_out *j);
void        hist_test_bulk(int n, const char *prefix);                     /* self-test: n touches of invented paths, one write cycle each */
void        hist_path_utf8(const wchar_t *w, char *out, size_t cap);       /* the absolute path as stored */

/* the single-file mutex (design 4.1) */
void        inst_init(int enabled, unsigned salt);
void        inst_note_suppressed(void);
int         inst_acquire(const wchar_t *path, int forward_page);           /* 0: this process now owns the file; 1: it is open in another window and that window was told */
void        inst_release(void);
void        inst_set_window(HWND frame);                                   /* the property the other processes find */
void        inst_set_find(const wchar_t *text);                       /* 1.2: what the other window is to look for when the next inst_acquire finds the file open there; NULL: nothing */
const wchar_t *inst_found_text(void);                                 /* and what this window was asked to look for by the last inst_on_copydata, "" if nothing */
int         inst_on_copydata(const COPYDATASTRUCT *cd, int *page_out);     /* WM_COPYDATA: 1 when it is for this window's document */
void        inst_dump(mk_json_out *j);
int         inst_forwards(void);

/* ------------------------------------------------------------------ home.c */
HWND        home_create(HWND parent, int dpi);
void        home_move(int x, int y, int w, int h);
void        home_set_dpi(int dpi);
void        home_sync(void);                                               /* shown exactly while no document is open or opening */
void        home_on_history(void);                                         /* a new snapshot arrived */
int         home_visible(void);
int         home_edit_key(unsigned vk, int mods);                          /* a key in the filter box: 1 when consumed */
void        home_open_index(int hist_idx);                                 /* open it, or ask where the file went */
void        home_locate_done(const wchar_t *new_path);                     /* the file the user picked for the missing entry */
void        home_dump(mk_json_out *j);
int         home_point_of(int row, int *x, int *y);                        /* self-test: where a row is, in the home window */
int         home_star_point_of(int row, int *x, int *y);
HWND        home_hwnd(void);
HWND        home_edit(void);
HWND        app_main_target(void);                                         /* where the keyboard belongs when nothing else has it: the home screen's box or list, else the canvas (home.c) */
void        home_import_default(void);                                     /* the button: the default SumatraPDF settings file */
void        home_import_file(const char *file_utf8);
void        home_on_exist(void);
int         home_button_point(int which, int *x, int *y);                  /* 0 open, 1 import, 2 clear: self-test */
enum { SPAWN_PRIVATE = 1, SPAWN_RECOVER = 2 };
int         home_spawn(const char *path, int page, int how);               /* another Meok with this file; path NULL: the folder search (1.2) */
void        home_reopen_unclosed(void);

/* ------------------------------------------------------------------ frame.c additions (WP-1.15) */
void        frame_open_file_page(const wchar_t *path, int page);           /* open and show `page` (1-based; 0: where the history says) */
void        frame_open_file_ex(const wchar_t *path, int page, int private_open);
void        frame_open_again(const wchar_t *path, int page);               /* 1.0.3: this window's document again, private if it was */
int         frame_is_private(void);                                       /* 1.0.3: opened without history: no history, no recovery copy, no backup, no entry in Windows' recent files */
DWORD       frame_dialog_flags(void);                                     /* 1.0.3: for the file dialogs of a window with a private document: Windows does not list the file as a recent one */
int         frame_pick_file(const wchar_t *dir, const wchar_t *hint, wchar_t *out, size_t n);   /* the Open dialog; 0 when cancelled and in the self-test */
int         frame_run_flags(void);                                         /* 1 --background, 2 --ghost */
void        frame_open_dialog_private(void);                               /* Ctrl+Shift+O */
void        frame_view_flush(void);                                        /* write the pending last page, zoom and scroll now */
int         canvas_view_pos(int *page1, float *off_pt);                    /* the page at the top of the view and the distance below its own go-to position, in points */
void        canvas_view_set(int page1, float off_pt);

#endif /* MK_HISTORY_H */
