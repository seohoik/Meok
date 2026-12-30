/* textedit_ui.h: what textedit_ui.c (the screen for replacing the text of a run, WP-1.17; design 5.7.1) shares with the rest of the shell.
 *
 * The hooks that the shell calls are few and sit in the files of the annotation UI (annot_ui.c: mouse, cursor, painting, Esc, the script
 * commands and the state file) and the command table (commands.c: the key E and the menu item). Everything that touches a document is a
 * doc-thread job (dt_job, annot_ui.h); the UI thread owns the mode, the hover outline and the edit box. */
#ifndef MK_TEXTEDIT_UI_H
#define MK_TEXTEDIT_UI_H

#include "app.h"

#define WM_MK_TE      (WM_APP + 60)    /* lParam: TRes *   (to the sink window; the UI thread frees it) */
#define WM_MK_TE_END  (WM_APP + 61)    /* wParam 1 commit, 0 cancel; lParam: serial of the box that asked */
#define WM_MK_TE_GO   (WM_APP + 62)    /* lParam: serial; posted after the IME was told to finish, so its own messages come first */

void        te_init(HWND frame);                        /* once, with the frame window (from annot_ui_init) */
void        te_doc_changed(void);                       /* a document is being opened or closed: the mode, the hover and the box go */
void        te_cmd(void);                               /* CmdEditText (E): into the mode, or out of it */
int         te_en(void);                                /* the command is enabled: a document is shown */
int         te_active(void);                            /* the mode is on */
int         te_pending(void);                           /* 1.0.1: a replacement is on its way to the document; 2 (1.1): the person is being asked about it */
void        te_commit(void);                            /* 1.0.1: the open box ends as with Enter */
void        te_finish(void);                            /* 1.1: the same, and an open syllable is finished first: the box may still be there for a moment */
int         te_refused(void);                           /* 1.1: how many texts were not taken (the box is open again) */
int         te_box_open(void);                          /* an edit box (or the password box) is open */
void        te_pages_edited(void);                      /* an edit, undo or redo changed pages: the hover outline is out of date */
void        te_leave(void);                             /* another tool was chosen: out of the mode */
int         te_esc(void);                               /* Esc outside the box: out of the mode; 1 when it did */
int         te_mouse(UINT msg, WPARAM wp, LPARAM lp);   /* canvas mouse messages before the annotation tools: 1 when consumed */
HCURSOR     te_cursor(void);                            /* the I-beam while the mode is on, else NULL */
void        te_paint_page(HDC dc, int page0, int px, int py, float scale);   /* the outline of the run under the pointer */
void        te_paint_end(void);                         /* after the pages: the box follows its page */
int         te_selftest(char **t, int n, char *err, size_t cap);   /* script commands te-*, assert-te-*: 0 not mine, 1 done, -1 failed */
void        te_dump(mk_json_out *j);                    /* the `textedit` object of the state file */

/* docthread.c: the password for the next open (the owner password of a restricted document); used once and forgotten */
void        dt_set_password(const char *utf8);                  /* docthread.c (WP-1.20): the password for the next open, wiped after use */

#endif /* MK_TEXTEDIT_UI_H */
