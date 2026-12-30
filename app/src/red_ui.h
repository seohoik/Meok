/* red_ui.h: what the three files of the redaction screen share (WP-1.16; design 5.3.7, 5.4, 5.5, 5.6, 6.2, 6.7).
 *
 *   pii_panel.c   the review panel (5.3.7): the scan options, the list of hits in groups with check boxes and counts, the keyboard map, the
 *                 scan job (doc thread, with progress and Esc to cancel), the drawing of the hits on the page
 *   redact_ui.c   the marks (from the selection mini-bar, the rectangle tool, whole pages as images), the confirmation of 6.7, the apply job
 *                 (redact then sanitise, one journal operation, one undo step), the commands and keys, the state file, the self-test commands
 *   verify_dlg.c  save under a new name with the verifier's plan attached, the result dialog (pass, kept by choice, each failure with its
 *                 fix), the small dialog window that the confirmation and the result share
 *
 * Thread rule (design 4.2): the UI never calls the core. Every scan, apply and save is a job on the doc thread (dt_job) that answers with one
 * RMsg posted to the panel window (WM_MK_RED); the UI thread owns the hits and the marks. */
#ifndef MK_RED_UI_H
#define MK_RED_UI_H

#include "app.h"

#define WM_MK_RED   (WM_APP + 70)       /* lParam: RMsg * to the panel window; the UI thread frees it (red_on_msg) */
#define WM_MK_OCR   (WM_APP + 110)      /* WP-2.5, 1.1; lParam: OcrMsg * (pii_panel.c) to the panel window: one step of the reading of the scanned pages is done; the UI thread frees it */
#define WM_MK_OCRNEWS (WM_APP + 112)    /* 1.1, wParam: the serial: a reader has finished a page (posted by the readers' threads) */

/* ------------------------------------------------------------------ the strings of this screen (Korean first, as appendix D) */
#include "red_str.h"
enum {
#define X(id, ko, en) id,
    RSTR(X)
#undef X
    R__COUNT
};
const wchar_t *rs(int id);                                  /* the string in the current language (redact_ui.c) */

/* ------------------------------------------------------------------ the data */
enum { G_RRN = 0, G_PHONE, G_NAME, G_MAYBE, G_OTHER, G_NONPAGE, G_MANUAL, G__COUNT };

typedef struct RHit {                                       /* one hit of a scan, copied from the core on the doc thread */
    int       id, from;                                     /* the hit's id; the source hit of a propagated name (decision 0008), 0 for any other */
    int       type, subtype, page, loc, conf, layer;        /* mk_pii_type, subtype, 0-based page (-1), MK_LOC_*, MK_CONF_*, 'a' 'b' 'c' 'p' or 0 */
    int       checked, group;
    int       by_hand;                                      /* 1.0.1: the person set or cleared the tick, so the next search leaves it as it is */
    unsigned  flags, tags;
    int       nq, nm;
    mk_quad  *q, *m;                                        /* what the match covers; what is removed (the back-6 part) */
    char     *text, *norm, *ctx, *where;
    int       object;                                       /* 1.0.1: mk_pii_info.object, good for one numbering of the file (pii_searched) */
    int       lost;                                         /* 1.1, only of an item that is remembered and not in the list any more: it was ticked, and the document changed */
    int       unseen;                                       /* 1.1: it came with a search that the program made after a change; when it goes with the next change and the person had no hand in it, nothing is lost */
} RHit;

typedef struct RMark {                                      /* a mark of the person: an area, the selected text, or a whole page as an image */
    int       id, page;                                     /* page 0-based */
    float     rect[4];
    int       nq;
    mk_quad  *q;                                            /* the snapped glyph quads (the core snaps again when it applies) */
    int       snapped, raster, checked, from_sel;           /* from_sel: quads are the selection's, applied as given */
    mk_under *under;                                        /* 1.1: the text that it takes (mk_under.c), by which it is found again when the page changes; NULL: not read yet */
    int       lost, was;                                    /* 1.1: that text is not there any more, so the mark was unticked (2: and the person has been told); what the tick was. As the answer of a check: MK_UNDER_* in `lost`, -1 = could not be read */
} RMark;

/* 1.1: the document comes back from the disk under another name or with its pages in another order (Save As, the cleaning, the organiser), and the list and the marks go with it. from: by new page the old
 * one, or -1 (a page of another file, a blank one); turn: degrees clockwise that it was turned by; w, h: the size of the old page as it was shown. n = 0: the pages are the same. */
typedef struct { int n, *from, *turn; float *w, *h; } RPark;

typedef struct RMsg {                                       /* one answer of a job */
    int       kind, ok;                                     /* RM_* */
    unsigned  doc, serial;
    char      code[48], msg[400];
    RHit     *h;  int nh;                                   /* scan */
    int      *ocr, n_ocr, *hard, n_hard;                    /* scan, 1.1: the scanned pages (0-based) whose recognised text was searched; those of them that were hard to read */
    int      *scanned, n_scanned, *unrel, n_unrel, *picture, n_picture;      /* picture: WP-2.7, pages that are mostly picture but have real text (C50) */
    int       propagated;
    int       nonpage_cut;                                  /* scan, 1.1: the kinds of place outside the pages that were not read to their end */
    int       numbering;                                    /* scan: mk_reload_count when the list was made (1.0.1) */
    int       state, contents;                              /* 1.1, scan, marks, apply: mk_change_count and mk_content_count of the document that the answer is about */
    double    ms;
    int       id, nq;                                       /* snap: the mark; its quads below */
    mk_quad  *q;
    char     *json;                                         /* apply: the core's result; save: the verifier's report */
    char      path[1040];
    int       a, b, c;                                      /* apply: pages touched, warnings counted; save: unverified */
    RMark    *fm;  int nfm;                                 /* fix: the marks found on the pages the verifier named */
    int      *from, nfrom;                                  /* save: 1.1, a save of the organiser: which page (1-based; 0: none) of the document each page of the file is */
    int       backups;                                      /* save: 1.0.3, the copies of the original in the backup folder; backups: how many could not be deleted (a: deleted) */
    mk_progress *prog;                                      /* scan and apply: the progress block the UI polled (freed with the message) */
} RMsg;
enum { RM_SCAN = 1, RM_APPLY, RM_SNAP, RM_SAVE, RM_FIX, RM_BACKUPS, RM_MARKS };       /* RM_MARKS, 1.1: where the marks are now (fm) */

/* ------------------------------------------------------------------ pii_panel.c */
HWND        pii_create(HWND parent, int dpi);
HWND        pii_hwnd(void);
int         pii_visible(void);
int         pii_width(void);                                // device pixels, 0 while hidden
void        pii_move(int x, int y, int w, int h);
void        pii_set_dpi(int dpi);
void        pii_show(int on);                               // the panel only while in use (6.1)
void        pii_scan_start(void);                           // CmdPiiScan
void        pii_scan_cancel(void);
int         pii_catch_up(int now);                          // 1.1: the document changed after the search: search again, quietly (now: Apply is waiting, so it is done however long it takes); 1 while an answer is on its way
int         pii_list_old(void);                             // 1.1: the pages say something else than when the list was made: its places are not shown and not used
void        pii_saved(int before, int state);               // 1.1: a save that changes nothing has moved the count from before to state
int         pii_lost(void);                                 // 1.1: how many ticked items and marks were lost by a change of the document
int         pii_fresh(int reset);                           // 1.1: how many items the searches have found that were not in the list before
int         pii_rev(void);                                  // 1.1: goes up when the list is replaced
void        pii_drop_applied(void);                         // 1.1: the ticked items outside the pages were just removed by a cleaning
void        pii_turn_quads(mk_quad *q, int n, int turn, float w, float h);
void        red_want_off(void);                             // 1.1: the search that Apply waited for did not come to its end
void        red_mark_told(int i);                           // 1.1: the person has been told that this mark was lost
int         pii_quiet(void);                                // 1.1: the search that is running was started by the program
int         pii_scanning(void);
void        pii_ocr_start(void);                            // "글자 인식" (WP-2.5; 1.1: the whole document): every page that is a scan or mostly a picture is read, then the search runs again
void        pii_ocr_stop(void);                             // the pages read so far are kept and searched
int         pii_ocr_busy(void);
int         pii_ocr_read(void);                             // how many pages the reading has finished
void        pii_page_ranges(const int *pages0, int n, wchar_t *out, size_t cap);      // "1-12, 15, 18-20", in the order of the pages; "... 외 30쪽" when there is no more room
void        pii_on_scan(RMsg *m);
void        pii_changed(void);                              // the marks or the hits changed: rebuild the rows and repaint
void        pii_doc_loading(void);                          // a document is opened or closed: forget the list
const RHit *pii_hits(int *n);
void        pii_set_checked(int i, int on);                 // one hit, with the cascade of decision 0008 (a source takes its group with it)
void        pii_select_hit(int i, int navigate);
void        pii_select_mark(int i);                         // the row of a mark becomes the current row
void        pii_tick(void);                                 // WM_TIMER of the progress: the status bar says how far a scan or an apply is
#define T_PROG 0x9A2            // the row of a hit becomes the current row
int         pii_hit_at(int page0, float x, float y);        // the topmost hit under a point of a page, -1 for none
void        pii_paint_page(HDC dc, int page0, int px, int py, float scale);
int         pii_selected(void);                             // checked hits and marks together
int         pii_have_list(void);                            // a scan has filled the list, or a mark exists
void        pii_dump(mk_json_out *j);
void        pii_note_pages(int *scanned, int n);            // pages the last scan said are scans
int         pii_page_is_scan(int page0);
int         pii_page_ocr(int page0);                        // WP-2.7: this page was read by text recognition, and the list holds what was found there
int         pii_page_picture(int page0);                    // WP-2.7: mostly a picture with real text (C50): the last scan said so
int         pii_name_hit_stop(void);                        // WP-2.7: "항상 제외": the name of the current row goes to the always-skip list; 1 when it did
int         pii_key_test(const char *what, int arg);        // self-test: row clicks, group toggles, the chips ("row" n, "toggle" n, "group" n, "chip" n)
int         pii_row_point(int row, int *x, int *y);         // the client point of a row (scrolled into view); 0 when there is no such row
int         pii_button_point(const char *which, int *x, int *y);
void        pii_test_delay(int ms);
void        pii_test_ghost(const char *where, const char *text);   // self-test: add a checked non-page hit that the document does not hold                         // self-test: the scan job waits this long (a scan to cancel)
int         pii_name_count(void);
void        pii_name_add(const wchar_t *name, const wchar_t *latin);
unsigned    pii_searched(int *numbering);                   // 1.0.1: the types (1 << MK_PII_*) that the list was searched for, 0 without a list; the numbering of the file that its object numbers belong to
void        pii_options(int *rrn_mask, int *rep);           // what the hits in the list were made with (1.0.1; the panel's choice may be one search ahead)

/* ------------------------------------------------------------------ redact_ui.c */
void        red_init(HWND frame, int dpi);
void        red_doc_loading(void);
void        red_doc_state(int before, int state, int contents, int saved);     // 1.1: what an answer of the doc thread says about the document: the counts before and after its job
int         red_state(void);                                // 1.1: mk_change_count as the window last heard it, -1 before the first answer
int         red_contents(void);
void        red_settled(void);                              // 1.1: an answer has come in: an Apply that waited for it goes on
void        red_park(const RPark *p);                       // 1.1: call it right before the document is opened again: NULL for the same pages
void        red_park_done(void);                            // ... and this right after
const RPark *red_parked(void);
void        red_doc_is(const wchar_t *path);                // the window shows this file now (NULL: none): the result of a save of another file goes (1.0.1)
void        red_on_msg(RMsg *m);                            // WM_MK_RED
int         red_mouse(UINT msg, WPARAM wp, LPARAM lp);      // canvas mouse messages before the annotation tools see them: 1 when consumed
HCURSOR     red_cursor(void);
void        red_paint_page(HDC dc, int page0, int px, int py, float scale);
int         red_esc(void);                                  // Esc: the scan, then the area tool
void        red_cmd(int id);                                // a command of the table
int         red_en_apply(void);
int         red_en_sel(void);
int         red_en_doc(void);
int         red_en_ocr(void);
int         red_en_delete(void);
int         red_delete_mark(void);                          // Delete with a mark selected: 1 when it removed one
const RMark *red_marks(int *n);
int         red_mark_selected(void);
void        red_mark_set_checked(int i, int on);
void        red_mark_remove(int i);
void        red_mark_select(int i, int navigate);
int         red_mark_count(void);                           // the checked marks (the status bar's 가림 표시 N개)
const wchar_t *red_status_text(void);                       // "가림 표시 N개", the verifier's last word, "" when there is nothing to say
int         red_page_marked(int page0);                     // a mark or a checked hit on this page (the red dot of the thumbnails)
void        red_dump(mk_json_out *j);
int         red_selftest(char **t, int n, char *err, size_t cap);   // 0 not mine, 1 done, -1 failed
void        red_apply_open(int sanitise_only);              // the confirmation of 6.7
int         red_busy(void);                                 // 1.0.1: a redaction is being applied, or the file it goes to is being written
int         red_confirm_stop(void);                         // 1.0.1: before the document goes: 1 nothing is under way, 2 the person said go on and lose it, 0 no
void        red_stop(void);                                 // 1.0.1: ends a redaction that is being applied
void        red_pending_is(int on);                         // 1.1: what the doc thread says about that after an undo, a redo or any other change
int         red_redacted_unsaved(void);                     // a redaction was applied and not yet saved: Ctrl+S must not overwrite the original
int         red_same_file(const wchar_t *a, const wchar_t *b);   // WP-4.8: one file under two names (same path, or same volume and file index)
int         red_confirm_overwrite(HWND owner);               // WP-4.8 (C152): the one question before a redacted document goes over its original (Save As, the organiser); 1 = yes
void        red_new_name_path(wchar_t *full, size_t n);      // WP-4.8: the default new name of a redaction, beside the document, numbered when taken
void        red_save_new_name(void);                        // Ctrl+S then: the confirmation's target
void        red_fix_pages(const int *pages1, const int *ocr, int n);   // the verifier's "mark all remaining" for these pages (1-based; ocr[i]: the finding came from V10, the picture is read again first): marks for what remains there, then the same apply again
void        red_raster_page(int page0);
void        red_reapply(void);                              // the same apply again, with the marks the verifier asked for

/* ------------------------------------------------------------------ verify_dlg.c */
/* 1.1: a text that grows. The confirmation and the result put sentences together, any number of them and of any length; they were added to arrays of a fixed size, some without a look at the room. */
typedef struct { wchar_t *t; size_t n, cap; } RText;
void        rt_add(RText *b, const wchar_t *s);
void        rt_fmt(RText *b, const wchar_t *fmt, ...);
void        vd_init(HWND frame, int dpi);
int         vd_open(void);                                  // a dialog of this screen is open
void        vd_close(void);
void        vd_doc_loading(void);                           // a document is being opened: the confirmation closes, a result stays
int         vd_msg(MSG *m);                                 // Tab, Enter and Esc of the open dialog; 1 when it took the message
void        vd_confirm(const wchar_t *body, const wchar_t *warn, const wchar_t *target, int profile, int report, int sanitise_only);
void        vd_on_save(RMsg *m);                            // the save finished (WM_MK_RED, RM_SAVE)
void        vd_on_backups(RMsg *m);                         // 1.0.3: the earlier copies were deleted (RM_BACKUPS)
void        vd_dump(mk_json_out *j);
int         vd_selftest(char **t, int n, char *err, size_t cap);
int         vd_state(void);                                 // 0 none, 1 confirmation open, 2 result open
const wchar_t *vd_last_word(void);                          // "검증 완료: 남은 항목 0개" etc. for the status bar, "" until a save ended
void        vd_reset_result(void);
void        vd_doc_is(const wchar_t *path);
void        vd_set_dpi(int dpi);
void        vd_feed_report(const char *json, int unverified);   // self-test: show this report as the save's answer
void        vd_feed_standalone(const char *json);               // WP-2.7: the result of 파일 검증…: no save was waiting on it, no "mark all remaining"
void        vd_note_warning(int code_id, const wchar_t *text);  // the apply's warnings, listed in the result dialog

/* the doc thread's side of the save (annot_ui.c calls these inside its AJ_SAVE job) */
const struct mk_verify_plan *red_fix_plan(void);            // 1.1: what "mark all remaining" goes by
const struct mk_verify_plan *red_save_plan(void);           // the plan of the last redaction, or NULL
mk_status   red_plan_now(mk_session *s, const mk_plan_entry *pages, int n, const struct mk_verify_plan **out);      // 1.1: the same for the document as it is now and the pages that the save is about to write (NULL: all); the caller frees it; not MK_OK: do not save
void        red_save_done(unsigned doc, int status, const char *report_json, const char *path, const char *last_error, const mk_plan_entry *pages, int n);
int         red_plan_pending(void);                         // 1.1: a redaction or a cleaning is in the document and not in a file yet
int         red_plan_room(void);                            // 1.1: 0 when there is no memory to keep the plan of one more redaction
void        red_plan_push(struct mk_verify_plan *plan, const char *san_json);   // the apply job hands over what the file must satisfy now (NULL: only cleaned) and the sanitise report that the record lists
void        red_plan_moved(const char *title, int redo);    // 1.1: undo and redo of the operation with this title take the plan with them
void        red_report_request(int on, const char *in_path_utf8);   // the record of 5.6 beside the next save of this redaction (the confirmation's box)

/* helpers */
char       *rd_dup(const char *s);
void        rd_quad_rect(const mk_quad *q, float *x0, float *y0, float *x1, float *y1);
void        rd_hit_box(const RHit *h, float *x0, float *y0, float *x1, float *y1);

/* confirmation result (verify_dlg.c to redact_ui.c) */
void        red_confirm_done(const wchar_t *target, int profile, int report, int overwrite);

#endif /* MK_RED_UI_H */
