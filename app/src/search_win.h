/* search_win.h: the window "폴더에서 찾기" (1.2, search_win.c) and what follows a save in the index of the folder search. */
#ifndef MK_SEARCH_WIN_H
#define MK_SEARCH_WIN_H

#include "app.h"

#define SW_CLASS L"MEOK_SEARCH"

/* The window as a program of its own, `Meok.exe --folder-search`: a window of the same index that is there already is brought forward instead. Returns the exit code. */
int         sw_main(int background);
void        sw_open(void);                                   /* the self-test: the window inside the process of the script */
void        sw_start(const wchar_t *query);                  /* the command and the button of the home screen: starts the program above; query (may be NULL): what to look for */
const wchar_t *sw_cue(void);                                 /* the grey text of the empty box */
int         sw_edit_key(unsigned vk, int mods);              /* a key in the box: 1 when the window took it */
void        sw_text_changed(void);
HWND        sw_hwnd(void);
void        sw_dump(mk_json_out *j);
int         sw_selftest(char **t, int n, char *err, size_t cap);      /* the `fs-*` script commands: 0 not mine, 1 done, -1 failed */

/* The text that a document window looks for when it was opened from a hit. It travels in the environment of the new process, never on its command line: a number that somebody looks for must not end in a log of
 * process starts. */
#define SW_ENV L"MEOK_FIND"

/* After Meok has written a PDF file: if there is an index, a second Meok without a window reads the file again, so that what was just redacted is out of the index as well. */
void        sw_after_saves_start(void);                      /* once, before the first save */
void        sw_after_saves_flush(void);                      /* at the end: what still waits is started now */
int         sw_after_saves_count(void);                      /* the self-test: how many were started */

#endif /* MK_SEARCH_WIN_H */
