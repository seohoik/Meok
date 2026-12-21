/* Internal declarations shared by the core sources. Not part of the public API (that is meok/core.h). */
#ifndef MK_INTERNAL_H
#define MK_INTERNAL_H

#include <stddef.h>
#include "meok/core.h"

/* ------------------------------------------------------------------ build identity (generated, see tools/configure.py) */
#include "meok_version.h"      /* MK_VERSION_STR, MK_VERSION_RC ... */
#ifndef MK_BUILD_CONFIG
#define MK_BUILD_CONFIG "unknown"
#endif

/* ------------------------------------------------------------------ session.c */
const char *mk_mupdf_version(void);          /* FZ_VERSION of the headers this core was compiled against */
const char *mk_global_data_dir(void);        /* data directory from mk_global_init(), default %LOCALAPPDATA%\Meok ('\\' kept) */

/* ------------------------------------------------------------------ OS shim (mk_os_win.c, UTF-8 in, UTF-16 inside) */
/* Write to standard output (fd 1) or standard error (fd 2). A console gets UTF-16 through WriteConsoleW, a pipe or
 * file gets the UTF-8 bytes unchanged. A missing handle (GUI process with nothing attached) is not an error.
 * Returns 0 on success, -1 on failure. Never goes through the C runtime, so there is no CR LF translation. */
int         mk_os_write(int fd, const char *bytes, size_t n);
/* Whole file into a malloc'd buffer (NUL appended, not counted in *len). path "-" reads standard input.
 * Returns 0, or -1 with a short English reason in err. Files above 64 MiB are refused. */
int         mk_os_read_file(const char *path_utf8, char **data, size_t *len, char *err, size_t errcap);
/* The process ANSI code page (GetACP). 65001 when the application manifest (design 7.5, activeCodePage) took effect;
 * a host without that manifest, such as the development test host, reports the system code page (949 on this PC). */
unsigned    mk_os_acp(void);
/* File name of the module (exe or dll) that contains this code, UTF-8, no directory. */
const char *mk_os_module_name(void);
/* Control Flow Guard facts. image: GuardFlags of the PE image containing this code; returns -1 if the image has no
 * load config. enforced: process policy, 1/0, -1 unknown. */
#define MK_GUARD_CF_INSTRUMENTED     0x00000100u
#define MK_GUARD_CF_FUNCTION_TABLE   0x00000400u
int         mk_os_cfg_image_flags(unsigned *guard_flags);
int         mk_os_cfg_process_enforced(void);

/* ------------------------------------------------------------------ OS shim, WP-1.1 additions (mk_os_win.c)
 * Paths are UTF-8 outside. Inside, every path becomes an absolute UTF-16 path (GetFullPathNameW) and gets the \\?\ prefix
 * when it is 240 characters or longer, so a 300-character Korean path works whether or not the process manifest enables
 * long paths (the development host has none). */
typedef enum { MK_OSE_NONE = 0, MK_OSE_NOT_FOUND, MK_OSE_ACCESS, MK_OSE_LOCKED, MK_OSE_EXISTS, MK_OSE_DISK_FULL,
               MK_OSE_NETWORK, MK_OSE_BAD_PATH, MK_OSE_TOO_LARGE, MK_OSE_OTHER,
               MK_OSE_TEMP_LOCKED } mk_oserr_class;     /* WP-4.8 (R20): the temp file of the save, not the target, is held by another program */
typedef struct { mk_oserr_class cls; unsigned win; } mk_oserr;       /* win = GetLastError() value, 0 if none */
const char *mk_os_err_name(mk_oserr_class c);
void        mk_os_test_mutate(const char *path_utf8, int kind);                                 /* WP-4.8: test switch only, see mk_test_hooks.mutate_kind */

int         mk_os_full_path(const char *path_utf8, char *out, size_t cap);          /* 0, or -1 if invalid or too long */
/* 1 exists, 0 does not, -1 cannot tell. *is_dir and *readonly may be NULL. */
int         mk_os_exists(const char *path_utf8, int *is_dir, int *readonly);
int         mk_os_same_path(const char *a_utf8, const char *b_utf8);                /* same file name after normalisation, case-insensitive */
/* Same file by identity (volume serial number and file index), so ".\b.pdf", another case, an 8.3 short name and a hard link all
 * match. Falls back to mk_os_same_path() when either file cannot be opened. */
int         mk_os_same_file(const char *a_utf8, const char *b_utf8);
/* Whole file into one malloc'd block. Refuses files above max_bytes (class MK_OSE_TOO_LARGE). Shares read, write and
 * delete, so nothing here ever locks the file against another program (design 4.3). */
int         mk_os_read_all(const char *path_utf8, size_t max_bytes, unsigned char **data, size_t *len, mk_oserr *e);
int         mk_os_write_file(const char *path_utf8, const void *data, size_t n, mk_oserr *e);   /* simple create/overwrite, flushed */
int         mk_os_write_file_atomic(const char *path_utf8, const void *data, size_t n, mk_oserr *e); /* WP-4.8 (R20): durable temp + replace */
int         mk_os_make_dirs(const char *dir_utf8, mk_oserr *e);
int         mk_os_copy_file(const char *from_utf8, const char *to_utf8, mk_oserr *e);           /* overwrites */
int         mk_os_backup_copy(const char *from_utf8, const char *to_utf8, mk_oserr *e);         /* WP-4.8 (R17, R20): fail-if-exists + FlushFileBuffers */
int         mk_os_delete(const char *path_utf8);
int         mk_os_rmdir(const char *path_utf8);
int         mk_os_rename(const char *from_utf8, const char *to_utf8);                    /* replaces an existing target */
int         mk_os_rename_excl(const char *from_utf8, const char *to_utf8);               /* WP-4.8 (R20): fails if target exists */
/* WP-4.8 (C150, R9): what a file looked like when it was opened (or when a save began): volume serial, file index, size and last-write time. */
typedef struct { int valid; unsigned vol, idx_hi, idx_lo; unsigned long long size, mtime_ft; } mk_filestamp;
int         mk_os_file_stamp(const char *path_utf8, mk_filestamp *st);                     /* 0 ok (st->valid = 1), -1 the file cannot be examined */
int         mk_filestamp_same(const mk_filestamp *a, const mk_filestamp *b);                /* 1 same file, same size, same time; the index counts only when both have one */
int         mk_os_mark_keep(const char *path_utf8);                                          /* WP-4.8 (R20): a kept copy that could not be renamed is made read-only so that no sweep takes it */
/* Test switches only (resave --test-hold-target, --test-readonly-dir): real OS locks and ACLs, undone by the matching call. */
int         mk_os_test_short_path(const char *path_utf8, char *out, size_t cap);
void       *mk_os_test_lock_open(const char *path_utf8);
void       *mk_os_test_open_open(const char *path_utf8);                                      /* WP-4.8: a handle with every share flag (a viewer that lets everything happen to the file) */
size_t      mk_os_test_read_at(void *h, unsigned long long off, void *buf, size_t n);
void       *mk_os_test_open_writer(const char *path_utf8);                                    /* WP-4.8: a program that has the file open for writing */
int         mk_os_test_can_write(const char *path_utf8);                                      /* WP-4.8: 1 when another program could open the file for writing right now */
void       *mk_os_test_hold_open(const char *path_utf8, int mode);                           /* WP-4.8: 1 share read only, 2 no sharing; the temp file held as a scanner holds it */
void        mk_os_test_lock_close(void *h);
void       *mk_os_test_deny_dir(const char *dir_utf8);
void        mk_os_test_deny_dir_undo(void *state);                                          /* empty directory only */

/* Durable temp file in the target's own directory: "<target>.~mkmeok-<pid>-<n>.tmp" (design 4.6 step 1; WP-4.8: the name carries a marker that only Meok writes, so the sweep
 * never takes another program's "x.~mk123.tmp"). */
typedef struct mk_os_tmp mk_os_tmp;
mk_os_tmp  *mk_os_tmp_create(const char *target_utf8, mk_oserr *e);
const char *mk_os_tmp_path(const mk_os_tmp *t);                          /* UTF-8 absolute path, valid until discard */
int         mk_os_tmp_write(mk_os_tmp *t, const void *p, size_t n, mk_oserr *e);
int         mk_os_tmp_commit(mk_os_tmp *t, mk_oserr *e);                 /* FlushFileBuffers, then close */
void        mk_os_tmp_discard(mk_os_tmp *t, int delete_file);            /* closes if still open; frees t */
/* Step 5. allow_overwrite 0: fails with MK_OSE_EXISTS if the target exists. 1: ReplaceFileW, and MoveFileExW with
 * REPLACE_EXISTING when ReplaceFileW is unsupported (design 4.6). A locked target gives MK_OSE_LOCKED. */
int         mk_os_replace(const char *tmp_utf8, const char *target_utf8, int allow_overwrite, mk_oserr *e);
/* WP-2.4 (carried C1). Deletes the leftovers of killed saves in the folder of target_utf8: files named exactly "<anything>.~mkmeok-<pid>-<n>.tmp" (the form
 * mk_os_tmp_create writes; WP-4.8: nothing else) whose process (the pid) is no longer running and that are not read-only (a kept copy is). A temp file of a live process (this one included, another Meok writing at this moment) is never touched; a
 * process id that is alive but unrelated (id reuse) keeps its file, which is the safe side. Returns how many files were deleted. */
int         mk_os_sweep_orphans(const char *target_utf8);
/* WP-2.4: 1 when the file exists and its access control list refuses a write to it (the read-only attribute is checked apart, by mk_os_exists). ReplaceFile
 * swaps the file by way of its folder, so an entry that denies writing the file does not stop it: it would be replaced, and the protection lost. */
int         mk_os_write_denied(const char *path_utf8);
/* WP-2.4 (design 4.3, stream mode, carried C3). A file opened to be read in place: shares read, write and delete, so nothing here locks it against
 * another program. mk_os_file_open_shared returns an OS handle (NULL on failure, with *e set) and the size; reads take an absolute offset.
 * A read at or past the end returns 0 bytes and success. */
void       *mk_os_file_open_shared(const char *path_utf8, unsigned long long *size, mk_oserr *e);
int         mk_os_file_read_at(void *handle, unsigned long long offset, void *buf, size_t n, size_t *got, mk_oserr *e);
void        mk_os_file_close(void *handle);
unsigned long long mk_os_file_size_of(void *handle);

double      mk_os_now_ms(void);                                          /* QueryPerformanceCounter, milliseconds */
unsigned    mk_os_pid(void);
void        mk_os_sleep_ms(unsigned ms);
void        mk_os_terminate_self(int code);                              /* TerminateProcess(self): a kill, nothing runs */
void        mk_os_local_time(char *out, size_t cap);                     /* "yyyymmdd-HHMMSS" */
int         mk_os_local_data_dir(char *out, size_t cap);                 /* %LOCALAPPDATA%\Meok, 0 or -1 */
int         mk_os_local_appdata(char *out, size_t cap);                  /* %LOCALAPPDATA%, 0 or -1 (WP-4.1) */
int         mk_os_module_dir(char *out, size_t cap);                     /* the folder of the exe (or of meokdev.dll), no trailing backslash, 0 or -1 (WP-4.1) */
int         mk_os_glob_exists(const char *pattern_utf8);                 /* 1 a file matches, 0 none, -1 the folder cannot be read (WP-4.1) */
const char *mk_os_temp_dir(void);                                        /* GetTempPathW, UTF-8, no trailing slash */
/* MuPDF lock callbacks (design 4.2): one CRITICAL_SECTION per FZ_LOCK_*. */
#define MK_OS_NLOCKS 4
void        mk_os_locks_init(void);
void        mk_os_lock_cb(void *user, int lock);
void        mk_os_unlock_cb(void *user, int lock);

/* ------------------------------------------------------------------ test switches (mk_save.c)
 * Process-global, all zero by default. Only the CLI command `resave` sets them, from options that are documented as test
 * switches; the shell never does, so in the GUI path they stay zero and every branch that reads them is skipped. They
 * are deliberately not part of mk_save_opts (design 4.5) and not reachable through the environment or a file. */
typedef struct {
    int                fail_validate;       /* step 4 reports a failure (T-IO-02) */
    unsigned           slow_write_ms;       /* sleep this long after every write call of step 1 (T-IO-01) */
    unsigned long long crash_after_bytes;   /* TerminateProcess(self) once this many bytes are in the temp file (T-IO-01) */
    int                announce;            /* print "meok-test: tmp=<path> pid=<pid>" to stderr when the temp file exists */
    int                full_fonts;          /* annots: embed a text box's font whole instead of a subset (the fixture of T-X-01: a font another program left whole) */
    int                crash_at;            /* WP-2.4: a mk_crash_point; the process kills itself when the save reaches it (T-RB-KILL, every step of design 4.6) */
    int                perm_throw;          /* WP-2.9 follow-up: the question "is this permission granted?" throws, to test that it fails closed (every command, --test-perm-throw) */
    unsigned long long sweep_now_unix;      /* WP-2.9 (C49): the orphan sweep takes this as "now" (seconds since 1970), so that a test can date its files against a fixed time however long the run takes before the save */
    int                mutate_at;           /* WP-4.8 (C150): a mk_crash_point at which the target is changed on disk, as another program would (--test-change-source AT:KIND) */
    int                mutate_kind;         /*   1 append one byte (size and time change)   2 only the last-write time moves   3 another file with the same size and time takes its place (new file index) */
    int                replace_fail;        /* WP-4.8 (C151): the next replace step fails as ReplaceFileW does with this Windows error (1175, 1176 or 1177), once (--test-replace-fail CODE[:nomove]) */
    int                replace_nomove;      /*   1: the fallback move fails too (a scanner holds the temp file) */
    int                read_fail;           /* WP-4.8 (C153): bit 1 a recovery file reads as a failure although it is there (in-process tests of recover) */
    int                hold_temp;           /* WP-4.8 (R15, R20): 1 or 2: another program holds the finished temp file (mk_os_test_hold_open mode) until the save ends (--test-hold-temp rw|none) */
    int                reopen_fail;         /* WP-4.G (RR-4): the next reopen of a recovery file fails as an out-of-memory error, once (--test-fail-reopen; the script command `rec-fail-reopen`) */
    const char        *backup_stamp;        /* WP-4.8 (R17): the "YYYYMMDD-HHMMSS" of the backup name, so that a test can make two saves collide in one second (--test-backup-stamp) */
} mk_test_hooks;
extern mk_test_hooks g_mk_test_hooks;

/* The points of the save pipeline where a test switch can kill the process (`--test-crash-at NAME`, same style as --test-crash-after, which kills in the
 * middle of the temp write). Each name is the moment right after the step it names has finished, except `replace` (right BEFORE the replace call) and
 * `fail-cleanup` (on the failure path, before the temp file is deleted):
 *   create       the temp file exists and is empty              flush     every byte is written, FlushFileBuffers not yet called
 *   flushed      flushed and closed                             validate  the re-parse validation passed (step 4)
 *   verify       the verifier passed (step 4, redaction only)   backup    the backup copy was made (step 5)
 *   replace      about to replace the target                    replaced  the target was replaced
 *   cleanup      the temp handle is gone, the session not yet reloaded                  fail-cleanup  a failed save, temp file not yet deleted
 *   start        (WP-4.8) the save has just been asked for, nothing looked at yet
 * --test-change-source takes `start`, `flushed` or `backup` (the moment after the backup step, made or not, right before the last comparison of the file). */
typedef enum { MK_CP_NONE = 0, MK_CP_CREATE, MK_CP_FLUSH, MK_CP_FLUSHED, MK_CP_VALIDATE, MK_CP_VERIFY, MK_CP_BACKUP, MK_CP_REPLACE, MK_CP_REPLACED,
               MK_CP_CLEANUP, MK_CP_FAIL_CLEANUP, MK_CP_START } mk_crash_point;
int         mk_test_crash_point_by_name(const char *name);                 /* the enum value, or -1 if the name is unknown */

/* ------------------------------------------------------------------ page labels (mk_pages.c, no MuPDF needed; design 5.10 step 7, 8.1 L1)
 * mk_label: what one page shows (style 'D' 'R' 'r' 'A' 'a', or 0 for a prefix only; the prefix as UTF-8; the number it carries).
 * mk_label_ranges() compresses one label per page into /PageLabels ranges: a new range starts on the first page, where the
 * style or prefix changes and where the number is not the previous one plus one. Returns the number of ranges (at most cap). */
typedef struct { char style; int number; char prefix[128]; } mk_label;
typedef struct { int first; mk_label label; } mk_label_range;
int mk_label_ranges(const mk_label *pg, int n, mk_label_range *out, int cap);

/* ------------------------------------------------------------------ command line (mk_cli.c) */
enum { MK_EXIT_OK = 0, MK_EXIT_USAGE = 1, MK_EXIT_OPEN = 2, MK_EXIT_FAILED = 3, MK_EXIT_VERIFY = 4, MK_EXIT_WARN = 5 };

typedef struct mk_cli mk_cli;
struct mk_cli {
    mk_json_out out;                 /* the result document of the command being run (exactly one value) */
    char        message[512];        /* one-line English diagnostic for standard error, "" if none */
    char        message_ko[384];     /* the Korean text of the same error when the core has one (mk_error_text_ko), "" if none */
    int         in_batch;
    char        command[64];         /* name of the command being run, for error documents */
    /* where JSON lines of a streaming command (batch) go; NULL = standard output */
    void      (*sink)(void *user, const char *s, size_t n);
    void       *sink_user;
};

/* A command receives argv[0] = its own name and returns its exit code. It must leave one complete JSON value in
 * cli->out, or call mk_cli_fail(). Adding a command = one row in MK_CLI_COMMANDS (mk_cli.c) + one file with
 * `int mk_cmd_<name>(mk_cli *cli, int argc, char **argv)`. */
typedef int (*mk_cli_fn)(mk_cli *cli, int argc, char **argv);

void mk_cli_init(mk_cli *cli);
void mk_cli_free(mk_cli *cli);
/* Writes {"schema":1,"ok":false,"command":..,"error":{"code":..,"message":..}} into cli->out and the message into
 * cli->message; returns exit_code so a command can `return mk_cli_fail(...)`. */
int  mk_cli_fail(mk_cli *cli, int exit_code, const char *code, const char *fmt, ...);
/* Starts the standard envelope {"schema":1,"ok":<ok>,"command":name,... and leaves the object open. */
void mk_cli_begin_doc(mk_cli *cli, int ok, const char *command);
void mk_cli_begin_ok(mk_cli *cli, const char *command);
/* Runs argv[0] as a command (argv[0] is the command name). Clears cli->out first. Returns the exit code. */
int  mk_cli_dispatch(mk_cli *cli, int argc, char **argv);
/* WP-2.9: one line "meok-cli: warning: <text>" on standard error, for a warning the command also puts in its "warnings" array (C14, C70). */
void mk_cli_warn_stderr(const char *text);
/* Emits one line (the string plus '\n') to the sink or standard output. */
void mk_cli_emit_line(mk_cli *cli, const char *s);
/* Runs a JSONL script held in memory (the engine of `batch`); lines go to the sink. Returns the highest exit code. */
int  mk_cli_run_script(mk_cli *cli, const char *text, size_t len, int *commands, int *failed);

/* ------------------------------------------------------------------ selftest frame (mk_selftest.c, design 8.1) */
typedef struct mk_test {
    const char *name;
    int         checks, failed;
    char        message[320];        /* first failing check: file:line and what differed */
} mk_test;
typedef void (*mk_test_fn)(mk_test *t);
typedef struct { const char *name; mk_test_fn fn; } mk_test_case;     /* arrays end with { NULL, NULL } */

/* WP-3.2 (C103): the unit tests (mk_selftest.c and mk_test_*.c) are linked into meokdev.dll only; the release images carry
 * mk_selftest_none.c instead, where `selftest` answers with a short message and `help` does not list it. mk_selftest_present()
 * is 1 in the first and 0 in the second. */
int mk_selftest_present(void);

void mk_test_check(mk_test *t, int ok, const char *file, int line, const char *expr);
void mk_test_check_str(mk_test *t, const char *got, const char *want, const char *file, int line);
void mk_test_check_mem(mk_test *t, const void *got, size_t got_n, const void *want, size_t want_n,
                       const char *file, int line);
void mk_test_check_int(mk_test *t, long long got, long long want, const char *file, int line);
#define MK_CHECK(t, cond)           mk_test_check((t), (cond) ? 1 : 0, __FILE__, __LINE__, #cond)
#define MK_CHECK_STR(t, got, want)  mk_test_check_str((t), (got), (want), __FILE__, __LINE__)
#define MK_CHECK_INT(t, got, want)  mk_test_check_int((t), (long long)(got), (long long)(want), __FILE__, __LINE__)
#define MK_CHECK_MEM(t, g, gn, w, wn) mk_test_check_mem((t), (g), (gn), (w), (wn), __FILE__, __LINE__)

/* ------------------------------------------------------------------ WP-2.8: recovery snapshot, OS helpers (mk_os_rec.c)
 * mk_os_path_key: the full path in lower case, UTF-8: one file name, one key, whatever the spelling. mk_os_utc_ft: now as a FILETIME value (100 ns since 1601, UTC).
 * mk_os_proc_alive: 1 when a process with this id AND this creation time (0 = any) is running; a pid that was reused does not count. */
typedef void (*mk_os_dirent_fn)(void *user, const char *name_utf8, unsigned long long size, unsigned long long mtime_ft);
int                 mk_os_path_key(const char *path_utf8, char *out, size_t cap);
unsigned long long  mk_os_utc_ft(void);
unsigned long long  mk_os_proc_start_ft(void);
int                 mk_os_proc_alive(unsigned pid, unsigned long long start_ft);
int                 mk_os_file_stat(const char *path_utf8, unsigned long long *size, unsigned long long *mtime_ft);   /* 0 ok */
int                 mk_os_list_files(const char *dir_utf8, mk_os_dirent_fn fn, void *user);                              /* regular files only; the count, or -1 */
void                mk_os_ft_iso(unsigned long long ft, char *out, size_t cap);                                        /* "2026-12-20T02:08:01Z" */

#endif /* MK_INTERNAL_H */
