/* annot_ui.h: what annot_ui.c (tools, selection, editor, doc-thread jobs) and annot_list.c (the F7 panel) share (WP-1.18; design 5.8, 6.2, 6.5).
 *
 * Thread rule (design 4.2): every document call is a job that runs on the doc thread (dt_job, docthread.c); the UI thread builds the
 * request, the job answers with one AResult, posted to the panel window (WM_MK_ANNOT), which hands it to annot_on_result. The UI
 * thread owns the list of annotations (AItem) that the hit test, the panel and the self-test state read. */
#ifndef MK_ANNOT_UI_H
#define MK_ANNOT_UI_H

#include "app.h"

#define WM_MK_ANNOT        (WM_APP + 40)      /* lParam: AResult *   (to the panel window; the UI thread frees it) */
#define WM_MK_ANNOT_END    (WM_APP + 41)      /* wParam 1 commit, 0 cancel: the text editor asked to close (posted, never inside its own handler) */

enum { AK_OTHER = 0, AK_HIGHLIGHT, AK_UNDERLINE, AK_STRIKE, AK_NOTE, AK_TEXTBOX, AK_RECT, AK_STAMP, AK_REDACT };
enum { TL_NONE = 0, TL_NOTE, TL_BOX, TL_RECT, TL_IMAGE };

typedef struct {
    int      id, page;                        /* id: object number (renumbered by a save, then listed again); page 1-based */
    int      kind;                            /* AK_* */
    char     type[24], name[28];              /* the PDF subtype ("Highlight") and /NM ("" for another producer's) */
    char    *author, *date, *contents, *text; /* UTF-8, never NULL; text = the page text under a markup */
    wchar_t *line;                            /* what the panel shows in its second row */
    float    rect[4];
    int      nq;
    mk_quad *q;
} AItem;

/* ---- annot_ui.c */
void        annot_ui_init(HWND frame, int dpi);
void        annot_doc_loading(void);                          /* a document is being opened: forget everything */
void        annot_doc_opened(int recovered);                  /* list its annotations */
void        annot_doc_closed(void);
void        annot_on_result(void *result);                    /* WM_MK_ANNOT */
void        annot_editor_end(int commit);
void        annot_editor_msg(int commit, int serial);         /* WM_MK_ANNOT_END: ignored when the editor it was posted for is gone */
int         annot_mouse(UINT msg, WPARAM wp, LPARAM lp);      /* canvas mouse messages before the text selection sees them: 1 when consumed */
HCURSOR     annot_cursor(void);                               /* the cursor of the armed tool, NULL for the arrow */
void        annot_paint_page(HDC dc, int page0, int px, int py, float scale);
int         annot_esc(void);                                  /* Esc: closes the editor, drops the tool, then the selected annotation; 1 when it did */
void        annot_cmd(int id);                                /* a command of the table */
int         annot_confirm_discard(void);                      /* 1 when unsaved changes may be dropped (asks a person; the self-test never asks) */
int         annot_dirty(void);
int         annot_saving(void);                         /* 1.0.1: a save is queued or running */
int         annot_pending(void);                        /* 1.0.1: a change is on its way to the document: annot_dirty may not know it yet */
int         annot_typing(void);                         /* 1.1: a note, a text box or a line of the page is being typed */
int         annot_unfinished(void);                     /* 1.1: something was typed or asked for, and the document does not have it yet */
void        annot_finish(void);                         /* 1.1: the texts that are being typed go in */
int         annot_refused(void);                        /* 1.1: how many changes the engine refused so far */
int         annot_tool_busy(void);                      /* 1.1: a tool is armed or a note is being typed: a click on the page is meant for it */
int         annot_en_doc(void);
int         annot_en_save(void);
int         annot_en_undo(void);
int         annot_en_redo(void);
int         annot_en_delete(void);
const AItem *annot_items(int *n);
int         annot_scanning(void);                             /* 1.1: the list is not complete yet */
int         annot_selected(void);                             /* index into annot_items, -1 when nothing is selected */
void        annot_select_item(int index, int navigate);       /* the panel's row: select it, and (navigate) go to its page and show it */
void        annot_delete_selected(void);
void        annot_export_ask(void);
void        annot_dump(mk_json_out *j);
int         annot_selftest(char **t, int n, char *err, size_t errcap);   /* 0 not mine, 1 done, -1 failed (message in err) */
const wchar_t *annot_type_label(int kind);

/* ---- annot_list.c: the panel (F7) */
HWND        annot_panel_create(HWND parent, int dpi);
HWND        annot_panel_hwnd(void);
int         annot_panel_width(void);                          /* device pixels, 0 while hidden */
int         annot_panel_visible(void);
void        annot_panel_toggle(void);
void        annot_panel_move(int x, int y, int w, int h);
void        annot_panel_set_dpi(int dpi);
void        annot_panel_changed(void);                        /* the list or the selection changed */
int         annot_panel_row_point(int row, int *x, int *y);   /* self-test: the client point in a row (scrolled into view) */
int         annot_panel_button_point(int *x, int *y);         /* self-test: the export button */
void        annot_panel_dump(mk_json_out *j);

/* ---- what the hooks of this package add to files of other packages */
void        canvas_pages_changed(int first0, int last0);      /* canvas.c: these pages were edited (-1, -1: all); the old picture stays until the new one arrives */
void        cache_mark_dirty(int first0, int last0);          /* cache.c */
void        sidebar_pages_edited(int first0, int last0);      /* sidebar.c: drop the thumbnails of these pages and ask for new ones */
int         sel_quads(int *page0, const mk_quad **q, int *n); /* select.c: the text selection as page and quads (valid until the selection changes) */
void        frame_title_refresh(void);                        /* frame.c: the title shows the unsaved mark */
void        annot_paint_end(void);                            /* canvas.c, after the pages: the editor is hidden when its page is off the screen */
void        st_resolve(const char *name, wchar_t *dst, size_t n);   /* selftest_ui.c: a path in a script, relative to --base */

/* ---- docthread.c: user jobs. fn runs on the doc thread with the open session (NULL when none) and owns arg; it returns 1 when the
 * document changed (the display lists are dropped). The job checks dt_job_doc() against its own serial before it touches the session. */
typedef int (*dt_job_fn)(mk_session *s, void *arg);
void        dt_job(dt_job_fn fn, void *arg);
void        dt_job_quiet(dt_job_fn fn, void *arg);            /* 1.0.3: a job that nobody waits for (the recovery copy, the text under the pointer) */
int         dt_job_reads(void);                               /* in a dt_job: from here on it only reads and may be stopped; said again before each page. 0: the document goes */
mk_render_cookie *dt_job_draft(int on);                       /* 1.1: in a dt_job: 1: it draws a picture for a dialog and may be stopped, with this cookie; NULL: the document goes. 0: that is over */
void        dt_stop_draft(void);                              /* 1.1: UI thread: such a picture that is being drawn now is not wanted any more */
typedef int (*dt_scan_fn)(mk_session *s, void *none);         /* 1.1: one slice of the list of comments: asks dt_scan_page for its pages, reads them and posts them; s NULL: an engine error cut it off */
void        dt_scan(dt_scan_fn fn, int first);                /* in a dt_job: read the comments of all pages, slice by slice, after whatever else there is to do; page `first` before the others */
int         dt_scan_page(int *gave_up);
int         dt_scan_left(void);                               /* pages are left after this slice */
void        dt_scan_drop(void);
void        dt_job_writes(int what);                          /* in a dt_job: 2 it saves the document, 1 it writes another file, 0 it is done with that */
int         dt_was_cut(void);                                 /* in a dt_job called without a session: an engine error cut it off */
void        dt_job_read(dt_job_fn fn, void *arg);             /* 1.0.3: a job that changes nothing in the document: it is stopped when the document goes */
void        dt_no_doc(char *code, size_t ncode, char *msg, size_t nmsg);      /* what a job says when it gets no session: the document changed, or an engine error cut it off */
unsigned    dt_job_doc(void);
int         dt_post_to(HWND h, UINT msg, void *p);            /* 1 posted (the receiver calls dt_result_handled); 0 failed, the caller frees p */

#endif /* MK_ANNOT_UI_H */
