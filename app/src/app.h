/* app.h: what the shell's files share (WP-1.13; design 4.1, 4.2, 4.3, 6.2).
 *
 *   main.c         wmain, `--cli` dispatch, hands every other command line to mk_app_main_utf8
 *   frame.c        frame window, toolbar and status bar (custom drawn), DPI, commands, message loop, bench timeline
 *   canvas.c       the page column: layout, scroll, zoom, input, painting from the bitmap cache
 *   docthread.c    the doc thread: owns the mk_session, opens, loads page boxes, renders; results come back by PostMessage
 *   cache.c        the page bitmap cache (design 4.3: 96 MB, evicted by distance from the viewport)
 *   selftest_ui.c  `--selftest-ui <script> --out <dir>`: scripted off-screen run, PNG shots, state JSON
 *   strings.c      the two language arrays (strings_ko.h, strings_en.h) indexed by the enum of strings.h (WP-1.14)
 *   commands.c     the command table (id, names, keys, enabled state), key dispatch, menus, the edit-box helper, go to page, history
 *   select.c       text selection: the text-page cache, mouse selection, the mini-bar, copy
 *   find.c         the find bar: search on the doc thread, hits, highlights, next and previous, the count
 *   sidebar.c      the left panel: thumbnails (24 MB cache) and the bookmark tree
 *   palette.c      the command palette (Ctrl+K)
 *   home.c, history.c, settings.c   the home screen, history.tsv and session.tsv, the single-file mutex, settings.ini (WP-1.15; history.h)
 *   organiser.c    the page organiser window (F4, design 6.6): a plan of page references, thumbnails, drag, undo, save (WP-1.19)
 *   org_plan.c     the organiser's plan: entries, selection, undo stack, range parser (no window code)
 *   dialogs.c, errors.c, settings.c (WP-1.20; dialogs.h)   the stamp and tool dialogs, the settings dialog, Save As and the first-use notice; the error table and the one place errors are shown; the keys of appendix E
 *
 * Thread rule (design 4.2): only docthread.c calls mk_* document functions. Everything else is the UI thread. */
#ifndef MK_APP_H
#define MK_APP_H

#include <windows.h>

#include <stddef.h>

#include "meok/core.h"
#include "strings.h"

/* ------------------------------------------------------------------ messages from the doc thread to the frame window */
/* Message numbers: WM_APP + 1..7 doc thread, + 8..9 history.h (WP-1.15), + 10 frame (WM_MK_SETTLED), + 20..22 organiser (WP-1.19), + 40..41 annotation UI (WP-1.18), + 50 dialogs (WP-1.20); keep them unique. */
#define WM_MK_OPENED  (WM_APP + 1)      /* lParam: dt_opened *   (the UI thread frees it with free()) */
#define WM_MK_BITMAP  (WM_APP + 2)      /* lParam: dt_bitmap *   (the cache takes the pixels, free() the struct) */
#define WM_MK_BOXES   (WM_APP + 3)      /* lParam: dt_boxes *    (free(b->wh) and free(b)) */
#define WM_MK_TEXT    (WM_APP + 4)      /* lParam: dt_text *     (the UI thread owns the page index from now on) */
#define WM_MK_FIND    (WM_APP + 5)      /* lParam: dt_find *     (free with dt_find_free) */
#define WM_MK_OUTLINE (WM_APP + 6)      /* lParam: dt_outline *  (mk_outline_free(items), free) */
#define WM_MK_LABELS  (WM_APP + 7)      /* lParam: dt_labels *   (free(lab), free) */
#define WM_MK_SETTLED (WM_APP + 10)     /* no payload: DWM has presented once since the frame was first shown (frame.c, first_show_settle) */
#define WM_MK_ORG_ATTACHED (WM_APP + 20) /* WP-1.19, lParam: dt_oattached * (free(wh), free)   the organiser: a file was added as a source of pages */
#define WM_MK_ORG_THUMB    (WM_APP + 21) /* WP-1.19, lParam: dt_obitmap *   (the organiser takes the pixels, free() the struct) */
#define WM_MK_ORG_SAVED    (WM_APP + 22) /* WP-1.19, lParam: dt_osaved *   (free) the organiser's save, or a one-page extract, finished */
#define WM_MK_RENDERFAIL   (WM_APP + 160) /* WP-2.7, lParam: dt_renderfail * (free) a page could not be drawn and the reason has its own sentence (a valid file with a compression Meok cannot read, C48) */
#define WM_MK_DOCINFO      (WM_APP + 161) /* WP-2.7, lParam: dt_docinfo * (free) what the doc thread read after the first paint: signatures, fonts, the safety net (C27, C37, C66) */

/* ------------------------------------------------------------------ time (frame.c) */
double      app_ms(void);               /* milliseconds on the QueryPerformanceCounter clock since the first call */

/* ------------------------------------------------------------------ doc thread (docthread.c) */
/* One wanted bitmap: a whole page, or a 1024 x 1024 tile of it when the zoom is above 200 % (design 4.3). The rectangle is in
 * device pixels of the page raster at `scale` (pixels per point), origin at page point (0, 0). */
typedef struct {
    unsigned doc;                  /* document serial: results for an older document are dropped */
    int      page;                 /* 0-based */
    float    scale;
    int      px0, py0, px1, py1;
    int      whole;                /* 1: the whole page, the doc thread passes an empty clip */
    int      prio;                 /* 0 visible, 1 prefetch */
    int      thumb;                /* 1: a sidebar thumbnail (not a page bitmap; the sidebar's own cache takes it) */
} dt_item;

typedef struct {
    dt_item         key;
    int             w, h;
    unsigned char  *bgra;          /* w * h * 4, owned by the receiver */
    double          list_ms, render_ms;
    double          t_done;        /* app_ms() when the doc thread finished */
} dt_bitmap;

typedef struct {
    unsigned doc;
    int      ok, pages, repaired;
    float    w0, h0;               /* page 1 size in points */
    char     code[48];             /* error code (FILE_NOT_FOUND ...) when !ok */
    char     msg[640];             /* mk_last_error() text when !ok */
    char     path[1040];           /* UTF-8 path as opened */
    double   open_ms, t_done;
    int      recovered;            /* WP-2.8: this was an open from a recovery file (ok: the session is the recovered one; not ok: code is RECOVERY_*) */
    int      denied, owner;        /* WP-2.9 (D4): the MK_PERM_MODIFY, _ANNOTATE and _ASSEMBLE bits that the file forbids and this session cannot lift (mk_denied_permissions) / the session holds the owner password */
} dt_opened;

typedef struct { unsigned doc; int first, n; float *wh; } dt_boxes;     /* wh: n pairs of width, height in points */
typedef struct { unsigned doc; int page; char code[40], msg[300]; } dt_renderfail;        /* WP-2.7 */
typedef struct {                                                        /* WP-2.7: read once, after the first page was drawn (docthread.c, dt_docinfo_start) */
    unsigned doc;
    int      ok, signed_fields, encrypted, repaired, subst, subst_system, subst_missing, fonts_total, big;
    char     first_font[96], second_font[96];
    double   ms;
} dt_docinfo;
int         frame_info(dt_docinfo *out);                                 /* the last document information read (0 until it was) */
void        dt_docinfo_start(unsigned doc);                             /* one job on the doc thread: mk_doc_info and the font report; answers WM_MK_DOCINFO */

void        dt_start(HWND notify);
int         dt_stop(int wait_ms);                                       /* 1: the engine is still at work after wait_ms: end the process, tear nothing down */
#define T_GO 80                                                         /* 1.1: the timer of the window while a request waits (frame_edits_first) */
#define T_DTW 79                                                        /* 1.0.3: the timer of the window that looks after the doc thread while it has work */
enum { DT_STUCK = 1, DT_SLOW = 2 };
int         dt_saving(void);                                            /* 1.1: the document is being written to its file: nothing hurries that */
int         dt_watch(void);                                             /* WM_TIMER T_DTW: stops what takes too long; what the window has to do about it */
void        dt_watch_forget(void);                                      /* DT_SLOW may be given again for the page it was given for */
void        dt_test_fault(int kind);                                    /* the self-test: the next job of this kind meets an engine error that nothing catches */
void        dt_open(const char *path_utf8, unsigned doc);
void        dt_open_recovered(const char *path_utf8, unsigned doc, const char *recovery_dir_utf8);   /* WP-2.8: open the same file from its recovery file (mk_recovery_open) */
void        dt_set_wanted(const dt_item *items, int n, unsigned doc);   /* replaces the whole wanted list; aborts a stale in-flight render */
int         dt_busy(void);                                              /* queued or running work */
long        dt_pending_results(void);                                   /* posted to the UI thread and not yet handled */
void        dt_result_handled(void);
void        dt_stats_json(mk_json_out *j);                              /* render timings grouped by scale (B13, B14) */

/* WP-1.14: more doc-thread work. Text pages are asked for by the selection (the index comes back by WM_MK_TEXT, the UI thread owns
 * it and frees it with mk_text_free; it never calls a document function on it). A find runs one page per turn of the doc thread's
 * loop, after rendering and page boxes, so a visible page waits for at most one page of search; results come back in batches by
 * WM_MK_FIND. The bookmark tree and the page labels are read once after an open. */
typedef struct { unsigned doc; int page; mk_textpage *t; } dt_text;                      /* t is NULL when the page could not be read */
typedef struct {
    unsigned doc, find;
    int      scanned, pages;       /* pages searched so far, pages in the document */
    int      done, font_fail, capped, unread;      /* unread: done: pages that could not be read (1.0.3) */
    int      nh;                   /* hits in this batch */
    int     *page, *nq;            /* per hit: 0-based page, number of quads */
    mk_quad *q;                    /* all quads of the batch, hit after hit */
    double   ms;                   /* done: doc-thread time from the first page to the last */
} dt_find;
typedef struct { unsigned doc; int n; mk_outline_item *items; } dt_outline;
typedef struct { unsigned doc; int n; char *lab; } dt_labels;                           /* n labels of 32 bytes (UTF-8), "" for none */
void        dt_want_text(int page, unsigned doc);
void        dt_find_start(unsigned find, const char *needle_utf8, int flags, int start_page, unsigned doc);
void        dt_find_cancel(void);
void        dt_find_free(dt_find *f);
void        dt_set_thumbs(const dt_item *items, int n, unsigned doc);                   /* replaces the wanted thumbnails (not the page bitmaps) */
void        dt_close(unsigned doc);                                                     /* drops the open document */
void        dt_release_for_save(mk_session *s);                                         /* WP-3.5 (C46): doc thread only, at the start of a save job: drops the display lists and MuPDF's store */

/* ------------------------------------------------------------------ bitmap cache (cache.c) */
typedef struct {
    dt_item         key;
    int             w, h;
    unsigned char  *px;
    size_t          bytes;
    unsigned long   used;
    int             dirty;         /* WP-1.18: the page was edited; the picture is only a placeholder until the new one arrives */
} cache_entry;

void        cache_init(size_t budget_bytes);
void        cache_clear(void);
void        cache_put(const dt_item *key, int w, int h, unsigned char *px);        /* takes the pixels */
const cache_entry *cache_get(const dt_item *key);                                  /* exact match, marks it used */
int         cache_count(void);
const cache_entry *cache_at(int i);
void        cache_drop_page_other_scales(int page, float scale);                    /* a current bitmap replaces the stale ones */
void        cache_trim(long long (*rank)(const cache_entry *e, void *user), void *user);    /* evict until under budget, the highest rank first; a rank below 0 stays */
size_t      cache_bytes(void);
size_t      cache_budget(void);
void        cache_retain(int (*keep)(const cache_entry *e, void *user), void *user);   /* WP-3.5 (C46): free every entry that keep() refuses */

/* ------------------------------------------------------------------ canvas (canvas.c) */
enum { ZM_FIXED = 0, ZM_FIT_WIDTH, ZM_FIT_PAGE };
enum { KM_SHIFT = 1, KM_CTRL = 2, KM_ALT = 4 };

HWND        canvas_create(HWND parent, int dpi);
void        canvas_move(int x, int y, int w, int h);
void        canvas_set_dpi(int dpi);
void        canvas_doc_loading(unsigned doc);
void        canvas_doc_opened(const dt_opened *o);
void        canvas_doc_failed(const wchar_t *text);                          /* nothing is open: show this message instead */
int         canvas_state(void);                                              /* 0 nothing, 1 opening, 2 ready, 3 failed */
void        canvas_on_bitmap(dt_bitmap *b);
void        canvas_on_boxes(dt_boxes *b);
void        canvas_set_zoom(int mode, float pct, int has_pointer, int px, int py);
void        canvas_zoom_step(int dir, int has_pointer, int px, int py);
void        canvas_goto_page(int page1);                                   /* 1-based; the page's top at the top of the view */
void        canvas_page_step(int dir);
void        canvas_scroll_by(int dx, int dy);
int         canvas_key(unsigned vk, int mods);                              /* the key goes to the command table (commands.c); 1 when it was a command */
void        canvas_present(void);                                           /* paint now if the view changed since the last paint */
int         canvas_dirty(void);
int         canvas_page(void);
int         canvas_pages(void);
float       canvas_zoom_pct(void);
int         canvas_zoom_mode(void);
HWND        canvas_hwnd(void);
void        canvas_dump(mk_json_out *j);
void        canvas_print(HDC dc);                                           /* paint the client area into any DC (WM_PRINT, shots) */
void        canvas_set_override_mods(int mods);                             /* self-test: -1 = read the keyboard */
int         canvas_missing_visible(void);                                   /* visible tiles without a bitmap of the current zoom */
void        canvas_release_for_save(void);                                  /* WP-3.5 (C46): before a save, free the bitmaps of every page that is not on the screen */
int         canvas_input_latency(double *out, int max);                     /* key message to the end of the paint that shows it, ms; returns the count */
/* WP-1.14 */
void        canvas_doc_closed(void);                                        /* nothing open any more */
float       canvas_scale(void);                                             /* device pixels per point */
int         canvas_page_size(int page0, float *w, float *h);                /* points; 0 when unknown */
int         canvas_page_origin(int page0, int *ox, int *oy);                /* top left of the page in canvas pixels; 0 when there is no such page */
int         canvas_client_to_page(int cx, int cy, int *page0, float *xp, float *yp);   /* the page nearest to the point and the point on it; 1 inside it */
void        canvas_reveal(int page0, float x0, float y0, float x1, float y1);          /* scroll so the rectangle (page points) shows, centred when it must move */
void        canvas_invalidate(void);                                        /* repaint now (a selection or highlight changed) */
void        canvas_hold_paint(int on);                                      /* WP-3.3: 1: a change of the view marks the canvas dirty and paints later, from WM_PAINT; 0: back to painting at once, and one paint is due */
void        canvas_client_size(int *w, int *h);
void        canvas_scroll_lines(int dx, int dy);                            /* arrow-key steps */
void        canvas_screen(int dir);                                         /* PgDn, Space: a page in fit-page mode, else 90 % of the view */
void        canvas_home(void);
void        canvas_end(void);
void        canvas_fit_cycle(void);                                         /* fit page, fit width, 100 % */
void        canvas_set_labels(const char *lab, int n);                      /* page labels from the doc thread (n labels of 32 bytes); NULL clears */
const wchar_t *canvas_label(int page0);                                     /* NULL when the page has no label different from its number */

/* ------------------------------------------------------------------ frame (frame.c) */
void        frame_open_file(const wchar_t *path);
void        frame_open_dialog(void);
void        frame_close_doc(void);
enum { GO_NONE, GO_SAVE, GO_SAVE_AS, GO_CLOSE, GO_OPEN, GO_QUIT, GO_CMD };                 /* GO_CMD: the command `page` once more */
int         frame_edits_first(int what, const wchar_t *path, int page, int priv);    /* 1.1: 1: what is being typed goes into the document first; `what` is done when that is over */
int         frame_waiting(void);                                            /* 1.1: a request waits for that */
int         frame_doc_busy(void);                                           /* 1.0.1: 1 (with a notice) while a redaction is applied and saved or the organiser saves: a change made now would be lost */
void        frame_reload(void);
const wchar_t *frame_path(void);                                            /* the open file, "" when none */
void        frame_notice(const wchar_t *text);                              /* the status bar's left text until the next notice or open */
void        frame_notice_add(const wchar_t *text);                          /* WP-2.7: the same, after what it already says (the notices of one opening) */
void        frame_doc_painted(void);                                        /* WP-2.7: canvas.c: the first paint of a document is complete */
void        frame_relayout(void);                                           /* the sidebar or a bar changed size */
void        frame_toggle_toolbar(void);
void        frame_toggle_menubar(void);
void        frame_toggle_fullscreen(void);
int         frame_toolbar_shown(void);
int         frame_menubar_shown(void);
int         frame_fullscreen(void);
HMENU       frame_menu(void);
void        app_set_focus(HWND h);                                          /* SetFocus, except in the self-test, which never takes the keyboard */
HWND        app_focus_hwnd(void);                                           /* the window that has (in the self-test: would have) the keyboard */
int         app_mods(void);                                                 /* KM_* of the keyboard, or the self-test's override */
void        app_set_mods_override(int mods);                                /* -1 = read the keyboard */
void        app_clip_set(const wchar_t *text);                              /* the clipboard; in the self-test only an in-memory copy */
const wchar_t *app_clip_test(void);                                         /* what the self-test copied, "" if nothing */
void        frame_status_changed(void);                                     /* the canvas changed page, zoom or state: repaint the bars */
void        frame_toolbar_changed(void);                                    /* the find count or a command's state changed */
void        frame_dump(mk_json_out *j);
void        frame_status_texts(wchar_t *left, wchar_t *right, size_t n);       /* the status bar text, left and right (512 wide characters each) */
void        frame_print(HDC dc, int w, int h);                              /* toolbar, canvas and status bar into one DC (shots) */
HWND        frame_hwnd(void);
unsigned    frame_doc(void);
int         frame_perm_locked(void);                                        /* WP-2.9 (D4): the document is restricted, the owner password was not given, and the setting honours that */
int         frame_perm_restricted(void);                                    /* the file forbids editing and the session is not the owner (whatever the setting says) */
int         frame_perm_lacks(int need);                                     /* nonzero when the file forbids one of the MK_PERM_* bits in `need` and the owner password was not given (whatever the setting says) */
void        frame_perm_unlocked(unsigned doc);                              /* the owner password was accepted for this document */                                                /* the serial of the document being shown (results of older ones are dropped) */
HFONT       frame_font(void);                                               /* the UI font at the current DPI */
int         frame_dpi(void);
void        frame_stall_note(HWND h, UINT msg, double ms);
void        frame_dispatch(MSG *m);                                          /* DispatchMessageW with the stall clock */
void        frame_json_stalls(mk_json_out *j);
void        frame_paint_stats_json(mk_json_out *j);
void        frame_paint_note(double ms, int complete);                      /* one WM_PAINT or present: duration, all tiles present? */
int         frame_settle_state(void);                                       /* 0 not shown yet, 1 shown and waiting for DWM, 2 repainted after DWM's first present */
void        frame_bench_mark(int what);                                      /* BM_* below, first call wins */
void        frame_bench_write(void);
void        frame_open_timeline(double t_request);                           /* B7: a document was requested at this time */
enum { BM_ENTRY = 0, BM_WINDOW, BM_PARSED, BM_PIXMAP, BM_BLIT, BM_HOME, BM__COUNT };   /* WP-3.3: BM_HOME = the first blit of the home screen (B6 directly) */
/* WP-3.3: finer marks of the launch timeline (bench log and state file only; the cost is one clock read each). Any thread; names are string literals. */
void        frame_mark(const char *name);
#define MARK_ONCE(name) do { static volatile LONG mk_once_; if (!mk_once_ && !InterlockedExchange(&mk_once_, 1)) frame_mark(name); } while (0)

/* the running self-test (selftest_ui.c) */
int         st_active(void);
int         st_load(const wchar_t *script, const wchar_t *out_dir, const wchar_t *base_dir);     /* 0 ok; message in st_error() */
const char *st_error(void);
int         st_step(void);                                                  /* run script lines while idle; 1 = finished (the loop quits) */
int         st_exit_code(void);

/* the shell's entry (frame.c): argv[0] is the program name. Also called by the development host through mk_cli_main_utf8. */
int         mk_app_main_utf8(int argc, char **argv);
/* WP-3.2 (C105): the large statics of the shell are zero-initialised (.bss); mk_app_main_utf8 calls these first to set the few fields whose start value is not zero. */
void        canvas_init_state(void);
void        org_init_state(void);
void        sel_init_state(void);
void        find_init_state(void);
void        annot_ui_init_state(void);
void        pii_panel_init_state(void);
void        redact_ui_init_state(void);

/* ------------------------------------------------------------------ text helpers (uitext.c, WP-2.7) */
wchar_t    *ui_wrap(HDC dc, const wchar_t *text, int width);                /* a copy with line feeds at the spaces where a line is full (Windows breaks Korean inside a word) */
int         ui_text_lines(const wchar_t *t);                                /* lines of a text (line feeds + 1) */
int         ui_wrap_height(HDC dc, const wchar_t *text, int width);         /* pixels of the text wrapped to width with the font in dc */
int         ui_drawtext(HDC dc, const wchar_t *text, int len, RECT *r, UINT flags);   /* DrawTextW; DT_WORDBREAK breaks at spaces only */
const wchar_t *ui_josa(const wchar_t *word, const wchar_t *pair);          /* "을/를", "이/가", "은/는", "과/와", "으로/로": the form that agrees with the last syllable of word */
void        ui_lint(HWND win, mk_json_out *j);                                  /* WP-2.7: a mechanical look at a dialog: text that does not fit its control, controls that cover each other, the order of Tab, the button Enter presses */
HFONT       ui_drawn_font(HWND parent, HWND ctl);                               /* WP-2.9c: the font a control really draws in (its parent may choose again in WM_CTLCOLOR*) */
void        ui_declare_heading(HWND h);                                          /* WP-2.9c: a control that is meant to be larger than the dialog font; the text-scale look leaves it alone */
int         ui_lint_selftest(char *err, size_t cap);                            /* WP-2.9c: the look must find a font that is too large, one changed by the parent and leave a heading alone; 0 = it does */

/* ------------------------------------------------------------------ the two palettes (theme.c, WP-2.7, design 6.8) */
enum { TC_BG = 0, TC_BAR, TC_BAR_HOT, TC_BAR_DOWN, TC_LINE, TC_EDGE, TC_TEXT, TC_TEXT2, TC_TEXT_OFF, TC_FIELD, TC_CANVAS, TC_CARD, TC_CANVAS_TEXT, TC_PANEL, TC_PANEL2, TC_SEL, TC_CUR, TC_ACCENT,
       TC_PRIMARY, TC_PRIMARY_TEXT, TC_DANGER, TC_ERR, TC_NOTE, TC_NOTE_TEXT, TC_BADGE, TC_CHIP, TC_CHIP_LINE, TC_ROW_LINE, TC_OK_BG, TC_OK_TEXT, TC_AMBER_BG, TC_AMBER_TEXT, TC_FAIL_BG,
       TC_FAIL_TEXT, TC_LINK, TC_STAR, TC_STRIP, TC__COUNT };
void        th_init(const char *setting);                       /* "system", "light" or "dark"; once, before the first window */
int         th_dark(void);
COLORREF    th(int id);                                          /* the colour of a role in the palette in use */
HBRUSH      th_brush(int id);                                    /* a brush of it that is never deleted */
void        th_window(HWND h);                                   /* a top-level window: a dark title bar when the palette is dark */
void        th_control(HWND h, int kind);                        /* a standard control: Windows draws it dark where it can (kind 1: a combo box) */
void        th_controls(HWND parent);                            /* every standard control among the children of a window */
LRESULT     th_ctlcolor(HDC dc, int field);                      /* the answer to WM_CTLCOLOR* in a dialog */

/* small helpers shared by the files */
wchar_t    *app_utf8_to_w(const char *s);                                   /* malloc'd */
char       *app_w_to_utf8(const wchar_t *w);                                /* malloc'd */


/* ------------------------------------------------------------------ commands (commands.c): one table drives keys, menus, palette and the toolbar */
enum { M_NONE = 0, M_FILE, M_EDIT, M_VIEW, M_REDACT, M_ANNOT, M_PAGES, M_STAMP, M_TOOLS, M_HELP, M__COUNT };
enum { CF_SEP = 1, CF_TEXTBOX = 2, CF_CHECK = 4 };       /* separator before it in its menu; also works while a text box has the keyboard; a check mark when on */
typedef struct {
    const char *name;                                    /* "CmdOpen": the stable id scripts and settings use */
    const char *key1, *key2;                             /* "Ctrl+Shift+O", "j", "F12", "+" ... or NULL */
    int         menu;                                    /* M_* */
    unsigned    flags;
    int       (*enabled)(void);
    int         vk1, mods1, loose1, vk2, mods2, loose2;  /* parsed keys (cmd_init) */
} cmd_info;
void        cmd_init(void);
const cmd_info *cmd_get(int id);                         /* NULL for an unknown id */
int         cmd_by_name(const char *name);               /* CMD_NONE when unknown */
const wchar_t *cmd_label(int id);                        /* the name in the current language */
const char *cmd_keys(int id);                            /* "Ctrl+O" or "j, Down" for menus and the palette ("" when none) */
int         cmd_enabled(int id);
int         cmd_checked(int id);
void        cmd_run(int id);                             /* runs an enabled command; a command not built yet says so in the status bar */
int         cmd_key(unsigned vk, int mods, int in_text); /* a key press: 1 when it was a command (in_text: a text box has the keyboard) */
int         cmd_key_typing(unsigned vk, int mods);            /* 1.1: in a note or a line that is being typed: the commands of the file */
HMENU       cmd_build_menubar(void);                     /* 6.4, from the table */
void        cmd_menu_update(HMENU popup);                /* enabled and check state, on WM_INITMENUPOPUP */
int         cmd_menu_has(int id);                        /* WP-4.1: the command is in its menu now (SumatraPDF hidden when not found); a script's question */
void        cmd_thumb_menu(int page0, int x, int y);     /* the thumbnail context menu (6.2); the self-test records it instead of showing it */
void        cmd_dump(mk_json_out *j);                    /* every command, the menus and the thumbnail menu */
void        nav_jump(int page1);                         /* go to a page and remember where we were (Alt+Left returns) */
void        nav_clear(void);
void        goto_open(void);                             /* Ctrl+G, g: the page box takes the keyboard */
void        goto_sync(void);                             /* the current page changed: refresh the page box */
void        goto_blur(void);                             /* the page box lost the keyboard: show the real page again */
HWND        goto_edit(void);
void        notyet(int id);
enum { ED_FIND = 1, ED_PAGE, ED_PALETTE, ED_HOME, ED_SEARCH, ED__COUNT };      /* ED_HOME: the home screen's filter box (WP-1.15); ED_SEARCH: the box of the folder search (1.2, search_win.c), which runs without a frame and without the command table */
HWND        ui_edit_create(HWND parent, int kind, int dpi);   /* an edit box with the IME kept on and the keys of its kind (commands.c) */
int         ui_edit_comp_len(HWND edit);                  /* characters of the syllable still being composed (Korean IME), 0 when none */
void        ui_edit_test_compose(HWND edit, int comp_len);   /* self-test: pretend the last comp_len characters are an uncommitted syllable */
double      ui_edit_last_ime_end(HWND edit);              /* app_ms() when the last composition ended, 0 before */
void        ui_set_font(HFONT f);                         /* the shell's UI font for the edit boxes */

/* ------------------------------------------------------------------ selection (select.c) */
void        sel_clear(void);
int         sel_has(void);
int         sel_mouse(UINT msg, WPARAM wp, LPARAM lp);   /* canvas mouse messages: 1 when consumed */
void        sel_on_text(dt_text *t);
void        sel_doc_changed(void);                       /* a document was opened or closed: forget the text pages */
void        sel_pages_changed(int first, int last);      /* 1.1: the content of these pages (0-based, -1 = all) was edited: forget their text, and a selection on them */
void        sel_copy(void);
void        sel_all(void);
void        sel_find_all(void);                          /* the selected text goes into the find box */
const wchar_t *sel_text(void);                           /* the selected text, line feeds as \n */
void        sel_paint_page(HDC dc, int page0, int px, int py, float scale);
void        sel_paint_bar(HDC dc);
void        sel_dump(mk_json_out *j);
int         sel_bar_point(int button, int *x, int *y);   /* self-test: where a mini-bar button is */
void        ov_quad(HDC dc, const mk_quad *q, int px, int py, float scale, COLORREF c, int alpha);   /* a translucent box over a quad (selection, find) */
void        ov_free(void);

/* ------------------------------------------------------------------ find (find.c) */
void        find_attach(HWND edit);
void        find_open(void);                             /* Ctrl+F: the box takes the keyboard */
void        find_step(int dir);                          /* F3 (1) and Shift+F3 (-1) */
void        find_enter(int shift);                       /* Enter in the box: a changed text searches, the same text goes on */
void        find_text_changed(void);                     /* EN_CHANGE of the box */
void        find_text(const wchar_t *text);              /* put this in the box and search */
void        find_text_from_search(const wchar_t *text);  /* 1.2: the same for a document that was opened from a hit of the folder search: when nothing is found, it says why */
void        find_close(void);                            /* Esc: the highlights go, the keyboard returns to the page */
void        find_on_result(dt_find *f);
void        find_doc_changed(void);
void        find_paint_page(HDC dc, int page0, int px, int py, float scale);
void        find_count_text(wchar_t *buf, size_t n);     /* "3 / 17", "찾는 중… 12", "일치 없음" or "" */
void        find_dump(mk_json_out *j);
HWND        find_edit(void);

/* ------------------------------------------------------------------ sidebar (sidebar.c) */
HWND        sidebar_create(HWND parent, int dpi);
int         sidebar_width(void);                         /* device pixels, 0 while hidden */
int         sidebar_visible(void);
void        sidebar_toggle(void);
void        sidebar_tab(int tab);                        /* 0 pages, 1 bookmarks; shows the panel */
void        sidebar_move(int x, int y, int w, int h);
void        sidebar_set_dpi(int dpi);
void        sidebar_doc_opened(int pages);
void        sidebar_doc_closed(void);
void        sidebar_doc_loading(void);                    /* WP-2.9c: a file is being opened: the bookmark pane says "loading" until the bookmarks come */
void        sidebar_on_thumb(dt_bitmap *b);
void        sidebar_on_outline(dt_outline *o);
void        sidebar_page_changed(void);                  /* the canvas shows another page */
void        sidebar_pages_changed(void);                 /* page boxes arrived */
void        sidebar_dump(mk_json_out *j);
int         sidebar_point_of(int index, int *x, int *y);  /* self-test: the client point of a thumbnail or bookmark row, scrolled into view */
HWND        sidebar_hwnd(void);

/* ------------------------------------------------------------------ palette (palette.c) */
HWND        palette_create(HWND parent, int dpi);
void        palette_open(int recent);                    /* Ctrl+K; recent = 1 starts with # (recent files, WP-1.15) */
void        palette_close(void);
int         palette_is_open(void);
void        palette_layout(int client_w, int top);       /* position inside the frame */
void        palette_set_dpi(int dpi);
void        palette_dump(mk_json_out *j);
int         palette_key(unsigned vk);                    /* a key in the palette's box: 1 when the palette took it (arrows, Enter, Esc) */
int         palette_match(const wchar_t *query, int *ids, int max);   /* the commands that match, in order; used by the self-test too */

/* ------------------------------------------------------------------ WP-1.19: the page organiser (organiser.c, org_plan.c, docthread.c) */
/* The organiser edits a plan (a list of page references) and applies it at save time through mk_pages_apply and mk_save (design 5.10). Its thumbnails
 * are rendered on the doc thread from a wanted list of their own (rendered after the visible pages and the prefetch, before the sidebar's). A file added
 * to the plan is attached to the session on the doc thread (mk_pages_attach: the file on disk is never changed) and answers with its page sizes.
 * Save applies the plan and writes the file in one doc-thread job; when the write fails, the apply is undone, so the session is as it was. */
typedef struct { unsigned doc; int src, page, rot, fw, fh; } dt_oitem;          /* page `page` of source `src` (0 = the document), turned by rot, fitted in fw x fh device pixels */
typedef struct { dt_oitem key; int w, h; unsigned char *bgra; } dt_obitmap;
typedef struct { unsigned doc; int tag, ok, src, pages; float *wh; char code[48], msg[640], path[1040]; } dt_oattached;     /* wh: pages pairs of width, height in points */
typedef struct { unsigned doc; int kind, tag, ok, pages, undone, state, contents; char code[48], msg[640], target[1040]; double apply_ms, save_ms; } dt_osaved;   /* kind 0 save, 1 extract; state, contents: 1.1, mk_change_count and mk_content_count after it */
void        dt_org_attach(const char *path_utf8, unsigned doc, int tag);
void        dt_org_set_thumbs(const dt_oitem *items, int n, unsigned doc);       /* replaces the whole wanted list */
void        dt_org_save(const mk_plan_entry *plan, int n, int flags, const char *target_utf8, int allow_overwrite, int keep_backup, unsigned doc, int tag);
void        dt_org_extract(const mk_plan_entry *plan, int n, const char *target_utf8, unsigned doc, int tag);
void        dt_org_detach(unsigned doc);                                          /* drop the attached sources (the organiser was closed) */

void        org_on_message(UINT msg, LPARAM lp);        /* WM_MK_ORG_*: from the frame, which has counted the result as handled */
void        org_open(void);                             /* F4: open (or bring forward) the organiser for the open document */
void        org_close(void);
int         org_is_open(void);
int         org_saving(void);                           /* 1.0.1: its save is on the way: the window and the document stay until the answer is there */
void        dt_test_org_delay(int ms);                  /* self-test: the organiser's save waits this long */
int         org_dirty(void);                            /* the plan differs from the document: not saved */
int         org_blocks_open(const wchar_t *path);       /* 1 (with a notice) when opening `path` would throw away unsaved changes */
int         org_confirm_exit(void);                     /* the frame is closing: 1 when it may (nothing unsaved, or the second try) */
void        org_path_changed(const wchar_t *path);        /* the document was saved under another name while the window is open: its Save goes there (1.0.1) */
void        org_doc_opened(int pages, const wchar_t *path);   /* the frame opened a document: re-base the organiser (after its own save) or close it */
void        org_page_command(int cmd, int page0);       /* the thumbnail menu and the 쪽 menu: delete, turn, blank, insert; open the organiser with the action done */
void        org_save_page(int page0);                   /* 이 쪽만 따로 저장…: a one-page copy through mk_pages_extract */
void        org_job(int cmd);                           /* WP-2.7 (C40): 쪽 추출… and PDF 합치기… of the Pages menu: this window with the job ready */
void        org_dump(mk_json_out *j);
int         org_selftest(char **t, int n);              /* the `org-*` script commands (selftest_ui.c); 1 when the line was one of them */
HWND        org_hwnd(void);

/* what selftest_ui.c offers the organiser's script commands */
void        st_fail(const char *fmt, ...);
LRESULT     st_send(HWND h, UINT msg, WPARAM wp, LPARAM lp);                     /* SendMessage, timed like any dispatched message */
unsigned    st_vk(const char *name, int *mods);                                   /* "CTRL+SHIFT+Z" -> VK_Z and the modifiers */
void        st_pump(double ms);                                                   /* dispatch the messages that are waiting (ms = 0: once, without waiting) */
void        st_shot(HWND h, const char *name);                                    /* the window and its children into <name>.png in the out folder */
void        st_resolve(const char *name, wchar_t *dst, size_t n);                 /* script path: "@out/x" is in the out folder, else relative to --base */
void        frame_saved_as(const wchar_t *path, int page1);                       /* the document was saved under this name: the window follows it, always (1.0.1) */
void        frame_reopen(const wchar_t *path, int page1);                         /* open this file (a saved copy) and go to the page */
void        frame_recover_open(void);                                            /* WP-2.8: open the document of this window again, from its recovery file */
void        st_wait_for(int (*pred)(void), double ms, const char *what);          /* WP-2.8: the script waits until pred() is true (fails after ms) */
void        cmd_thumb_pick(int page0, int cmd);         /* the thumbnail menu's choice (also the self-test's) */

#endif /* MK_APP_H */
