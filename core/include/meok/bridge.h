/* meok/bridge.h: the SumatraPDF bridge helper (design 10.3, WP-4.1, carried items C32 and C39).
 *
 * "Into Meok": an ExternalViewers entry in SumatraPDF's settings file makes Ctrl+E in SumatraPDF open the page in Meok. This module edits that
 * file as TEXT and as little as possible: it backs the file up first, adds the entry only when no entry names Meok.exe, changes nothing else
 * (every byte outside the inserted block is the byte that was there), and when the file does not have the expected shape it changes nothing.
 * The functions that take a path never look for the real file: the caller passes it in. The finder of the real file is mk_bridge_default_settings_path,
 * the only place that reads the environment; no test calls it.
 *
 * "Back to SumatraPDF": mk_sumatra_pick is the order in which the shell looks for SumatraPDF.exe (the setting, then %LOCALAPPDATA%\SumatraPDF, then
 * App Paths); it takes the three candidates as arguments so that a test can give synthetic folders. The shell's own finder (app/src/bridge_ui.c)
 * reads the real environment and the registry (read only) and calls it. */
#ifndef MEOK_BRIDGE_H
#define MEOK_BRIDGE_H

#include <stddef.h>

/* What an edit did. */
typedef enum { MK_BRIDGE_INSERTED = 0, MK_BRIDGE_PRESENT, MK_BRIDGE_REMOVED, MK_BRIDGE_ABSENT } mk_bridge_what;
/* Why an edit did nothing (0 = it worked). */
typedef enum { MK_BRIDGE_OK = 0, MK_BRIDGE_UNEXPECTED = 1, MK_BRIDGE_NOT_FOUND = 2, MK_BRIDGE_IO = 3 } mk_bridge_err;

typedef struct {
    mk_bridge_what what;
    char           backup[1040];      /* the copy made before a change, "" when nothing was changed */
    char           why[240];          /* English reason when the call did not return MK_BRIDGE_OK */
} mk_bridge_result;

/* The text of the entry that is inserted, with the line ending given ("\n" or "\r\n"), tab indented, ending with a line ending. exe_utf8 is the full path of
 * Meok.exe. Returns the length, 0 when it does not fit or the path holds a quotation mark or a line break. */
size_t mk_bridge_entry_text(const char *exe_utf8, const char *eol, char *out, size_t cap);

/* In memory (no file access). in/n is the settings text. On MK_BRIDGE_OK *out is a new malloc'd buffer (NUL appended, not counted in *outn) that the caller frees;
 * for PRESENT and ABSENT it is a copy of the input. On any other result nothing is allocated. */
int mk_bridge_add_text(const char *in, size_t n, const char *exe_utf8, char **out, size_t *outn, mk_bridge_what *what, char *why, size_t whycap);
int mk_bridge_remove_text(const char *in, size_t n, char **out, size_t *outn, mk_bridge_what *what, char *why, size_t whycap);
/* 1 when the text holds an entry in exactly the form mk_bridge_entry_text writes (any path of Meok.exe), 0 when not, -1 when the text has not the expected shape. */
int mk_bridge_has_own_entry(const char *in, size_t n);

/* On files. date is yyyymmdd for the backup name (NULL: today). The backup is `<file>.meok-bak-<yyyymmdd>` (a free name: `-2`, `-3` ... when the day's copy exists) and is made
 * only when the file is going to change. The new text is written to a temporary file beside it and replaces it. */
int mk_bridge_add_file(const char *settings_utf8, const char *exe_utf8, const char *date, mk_bridge_result *r);
int mk_bridge_remove_file(const char *settings_utf8, const char *date, mk_bridge_result *r);
/* 1 when Meok put its entry into this file: an own entry is there AND a `.meok-bak-*` copy of the file is beside it. 0 when not, -1 when the file cannot be read. */
int mk_bridge_added_by_meok(const char *settings_utf8);

/* `Meok.exe` in the folder of the program that runs this code (the exe, or meokdev.dll of the development host): the path an entry names. 0, or -1 when it is not known. */
int mk_bridge_meok_exe(char *out, size_t cap);

/* The finder of the real file: %LOCALAPPDATA%\SumatraPDF\SumatraPDF-settings.txt. 0, or -1 when LOCALAPPDATA is not set. Never called by a test. */
int mk_bridge_default_settings_path(char *out, size_t cap);

/* Where SumatraPDF.exe is. setting: the user's `SumatraPath`; local_appdata: the value of %LOCALAPPDATA% (the file is `<it>\SumatraPDF\SumatraPDF.exe`); app_path: the value
 * of the App Paths key (may be quoted). NULL or "" skips a candidate. Returns 1 and the path in out when a candidate is an existing file; *source then names the candidate
 * ("setting", "localappdata", "apppaths"). 0 when none is. */
int mk_sumatra_pick(const char *setting, const char *local_appdata, const char *app_path, char *out, size_t cap, const char **source);

/* The command line that hands a file to SumatraPDF (design 10.3, "Back to SumatraPDF"): `"<exe>" "<file>" -page <n>`; and the print form (design 5.12):
 * `"<exe>" -print-dialog "<file>"`. UTF-8 in and out. Returns the length, 0 when it does not fit. page below 1 is written as 1. */
size_t mk_sumatra_open_cmdline(const char *exe_utf8, const char *file_utf8, int page, char *out, size_t cap);
size_t mk_sumatra_print_cmdline(const char *exe_utf8, const char *file_utf8, char *out, size_t cap);

#endif
