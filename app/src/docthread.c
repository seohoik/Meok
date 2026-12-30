/* docthread.c: the doc thread (design 4.2). It owns the mk_session and a cloned fz_context; the UI thread never calls a core
 * document function. Work arrives through a small locked queue, results go back with PostMessage (WM_MK_*).
 *
 * Queue (design 4.2, three classes): 1. an open request; 2. wanted bitmaps, visible first (prio 0); 3. page boxes in chunks of
 * about 8 ms, then prefetch bitmaps (prio 1). The wanted list is replaced as a whole by every dt_set_wanted(), which is how
 * stale requests are cancelled on scroll or zoom; a render already running that is no longer wanted is aborted through its
 * MuPDF cookie (mk_render_cookie_abort). Prototype simplification of 4.2: bitmaps are rendered on this thread, not on a pool.
 *
 * WP-1.14 adds, in priority order after the bitmaps: text pages the selection asked for, a find (one page per turn, so a visible
 * page never waits for more than one page of search), the bookmark tree and the page labels (once per open), and last the sidebar
 * thumbnails (their own wanted list, rendered from a display list that is dropped at once so the 8 display lists belong to the
 * visible pages).
 *
 * WP-1.19 adds the organiser's work (design 6.6): a FIFO of user commands (attach a file as a source of pages, save the plan, extract one page,
 * detach) that runs right after the visible bitmaps (class 2 of 4.2), and a wanted list of organiser thumbnails (class 3) that is rendered after the
 * prefetch and before the sidebar's. Their results go to the frame like every other result and the frame hands them on to organiser.c.
 *
 * 1.0.3: one bad page does not hold the thread. Every job that only reads runs with the cookie (mk_stop_use), and stop_run() ends it at the next step when its document or page is no
 * longer wanted (WHY_GONE), when it is background work and something that the person sees is waiting (WHY_YIELD: it is done again later), or when background work goes on for too
 * long (WHY_LIMIT: it is given up). dt_watch() asks these questions, on a timer of the window that runs while there is work. What changes or saves the document is never stopped. One
 * path or one shading is a single step for the engine and can take for ever: when a document is waiting and the engine does not come back, dt_watch() says so and the window hands the
 * file to a new Meok (frame.c, hand_over). An engine error that nothing caught costs the job that met it (mk_guarded, cut_off), not the program. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "annot_ui.h"
#include "dialogs.h"
#include "recovery.h"
#include "red_ui.h"

#define MAX_WANT   128
#define DL_CACHE   8                            /* design 4.3: 8 display lists, LRU */
#define MAX_SAMP   4096
#define BOX_CHUNK  256
#define BOX_SLICE_MS 8.0
#define MAX_THUMB  96
#define MAX_TEXTQ  8
#define FIND_CAP   20000                        /* hits kept per search; the count then reads "20000+" */
#define FIND_BATCH_MS 40.0
#define FIND_FLAGS (MK_FIND_DISPLAYED | MK_FIND_NO_ALT)
#define MAX_JOBS   32

typedef struct { dt_job_fn fn; void *arg; int read, quiet; } Job;      /* 1.0.3: read: it changes nothing and may be stopped; quiet: nobody waits for it */

enum { J_OPEN = 1, J_RENDER, J_BOXES, J_TEXT, J_FIND, J_OUTLINE, J_LABELS, J_CLOSE, J_ORG, J_OTHUMB, J_USER, J_DOCINFO, J_WARM, J_SCAN };      /* J_WARM: the list of page 1 (WP-3.3). J_SCAN: some pages of the list of comments (1.1) */
enum { WHY_YIELD = 1, WHY_LIMIT, WHY_GONE };
#define YIELD_MS     500.0                      /* background work that has run this long makes room for what the person waits for */
#define YIELD_PAGE_MS 2000.0                    /* the page on the screen makes room for a command (an edit, a save) */
#define YIELDS       3                          /* ... at most this often in a row, so that it is done in the end */
#define QUIET_MS     20000.0                    /* the same for a job that nobody waits for (the recovery copy, the text under the pointer); twice as long after each time, so that the page is drawn in the end */
#define QUIET_MAX_MS 300000.0
#define LIMIT_MS     10000.0                    /* background work is given up after this time */
#define LIMIT_READ_MS 20000.0                   /* the text of one page, for the selection or a search */
#define LIMIT_STEP_MS 5000.0                    /* one page of a job that reads several (dt_job_reads) */
#define LEAVE_MS     2000.0                     /* a stopped job that is still in the engine after this time does not come back soon */
#define LEAVE_EDIT_MS 15000.0                   /* the same for a job that cannot be stopped, from the moment a document waits for it */
#define LEAVE_WRITE_MS 120000.0                 /* the same for a job that writes a file which the person asked for (one page, the list of comments) */
#define SLOW_MS      6000.0                     /* the status bar says that the page takes long */
#define MAX_SLOW     64
#define SCAN_MS      40.0                       /* pages of comments that are read before the thread looks for other work */

#define MAX_OQ     32

typedef struct {                                 /* one queued organiser command */
    int             kind;                        /* 1 attach, 2 save, 3 extract, 4 detach */
    unsigned        doc;
    int             tag, n, flags, allow, backup;
    char            path[1040];
    mk_plan_entry  *plan;
} OJob;

typedef struct { float scale; int whole, w, h; double list_ms, render_ms; } Samp;

static struct {
    HWND               notify;
    HANDLE             thread, ev;
    CRITICAL_SECTION   cs;
    int                started, quit;
    /* shared, under cs */
    int                has_open, open_recover;                /* WP-2.8: open_recover: open the file from its recovery file */
    char               open_path[1040], open_rdir[1040];
    unsigned           open_doc, doc_shared;
    dt_item            want[MAX_WANT];
    int                nwant;
    int                box_pending;
    int                run_draft;                            /* 1.1: a dt_job draws a picture that is shown for the moment (dt_job_draft) */
    int                run, run_read, run_list, run_page, cur_stale;      /* 1.0.3: the job that runs now (J_*, 0 none); it may be stopped; it is still building the display list of run_page; nobody wants its bitmap any more */
    double             step_t0;                              /* 1.0.3: when a dt_job said that it reads the next page (dt_job_reads); 0: it did not */
    double             quiet_ms;                             /* how long a page on the screen is drawn before a quiet job may interrupt it */
    volatile LONG      writing;                              /* dt_job_writes */
    int                org_applied;                          /* doc thread: the organiser's plan is in the document and not yet in the file */
    double             run_t0, stop_t0, wait_t0;             /* when it began, when it was asked to stop, when a document began to wait */
    int                stop_why, yields;
    dt_item            cur;                                  /* the bitmap that J_RENDER makes */
    int                has_close;
    dt_item            twant[MAX_THUMB];                     /* sidebar thumbnails, a list of its own */
    int                ntwant;
    int                tq[MAX_TEXTQ], ntq;                   /* pages whose text index the UI asked for */
    unsigned           tq_doc;
    int                outline_pending, labels_pending;
    Job                jobs[MAX_JOBS];                       /* WP-1.18: user jobs (edits, saves), first in first out */
    int                njobs;
    OJob               oq[MAX_OQ];                           /* WP-1.19: the organiser's commands, in order */
    int                noq;
    dt_oitem          *owant;                                /* WP-1.19: the organiser's thumbnails, a list of its own (1.1: as long as the window asks for) */
    int                nowant, cap_owant;
    int                docinfo_pending;                      /* WP-2.7: read the signatures and the fonts once the first page is on the screen (idle work, like the outline) */
    int                scan_pending, scan_again, scan_first, scan_next;      /* 1.1: the comments of all pages are read in slices (dt_scan): some are left; from the beginning; a page to read before that (-1: none); the page after the last one read */
    dt_scan_fn         scan_fn;
    int                scan_n, scan_one;                     /* doc thread: pages of this slice so far; it is over after this page */
    int                warm_pending;                         /* WP-3.3: build the display list of page 1 right after an open, before anyone asks for the bitmap (the list is what a first render needs first) */
    struct { UINT msg; void *p; } held[16];                   /* WP-3.3: results posted before the window existed (dt_start(NULL) at the start of a launch with a file); sent by dt_start(frame) */
    int                nheld;
    unsigned           docinfo_doc;
    int                find_active, find_flags, find_start, find_next, find_total_hits;
    unsigned           find_id, find_doc;
    char               needle[1100];
    double             find_t0;
    mk_render_cookie  *cookie;
    Samp               samp[MAX_SAMP];
    int                nsamp;
    int                n_cancelled, n_failed, n_yield, n_limit, n_cut;
    volatile LONG      pending;
    /* doc thread only */
    mk_session        *s;
    void              *clone;
    unsigned           doc;
    int                npages, next_box;
    dt_find           *batch;                                /* hits not yet posted */
    int                batch_cap, batch_quads, batch_qcap;
    double             batch_t0;
    unsigned           batch_id;
    int                first_posted;                         /* the first hits of this search went out at once */
    void              *dl[DL_CACHE];
    int                dl_page[DL_CACHE];
    unsigned long      dl_use[DL_CACHE], tick;
    int                fail_posted;                          /* WP-2.7: a render failure with a sentence of its own was told for this document */
    int                slow[MAX_SLOW], nslow;                /* 1.0.3: pages that were given up as background work: drawn when they are looked at, not before */
    int                find_unread;                          /* pages of this search that could not be read */
    int                cut, uj_back;                         /* the job in hand is being reported after an error cut it off; the function of the user job has returned (its argument is gone) */
    unsigned           n_posted;                             /* results posted by the doc thread */
    DWORD              tid;
} dt;

static void drop_msg(UINT msg, void *p)
{
    if (msg == WM_MK_BITMAP) { free(((dt_bitmap *)p)->bgra); free(p); }
    else if (msg == WM_MK_BOXES) { free(((dt_boxes *)p)->wh); free(p); }
    else if (msg == WM_MK_TEXT) { mk_text_free(((dt_text *)p)->t); free(p); }
    else if (msg == WM_MK_FIND) dt_find_free((dt_find *)p);
    else if (msg == WM_MK_OUTLINE) { mk_outline_free(((dt_outline *)p)->items, ((dt_outline *)p)->n); free(p); }
    else if (msg == WM_MK_LABELS) { free(((dt_labels *)p)->lab); free(p); }
    else if (msg == WM_MK_ORG_ATTACHED) { free(((dt_oattached *)p)->wh); free(p); }
    else if (msg == WM_MK_ORG_THUMB) { free(((dt_obitmap *)p)->bgra); free(p); }
    else free(p);
}

static int same_item(const dt_item *a, const dt_item *b);
static int g_fault;                                          /* the self-test: the next job of this kind meets an error that nothing catches */
#define FAULT_ORG_WRITE 100                                  /* ... the organiser's save, between the plan and the file */

static void post(UINT msg, void *p)
{
    HWND to;
    dt.n_posted++;                                           /* only the doc thread posts here */
    InterlockedIncrement(&dt.pending);
    EnterCriticalSection(&dt.cs);
    to = dt.notify;
    if (!to && dt.nheld < (int)(sizeof dt.held / sizeof dt.held[0])) {          /* no window yet (WP-3.3): the answer waits for it, in order */
        dt.held[dt.nheld].msg = msg; dt.held[dt.nheld].p = p; dt.nheld++;
        LeaveCriticalSection(&dt.cs);
        return;
    }
    LeaveCriticalSection(&dt.cs);
    if (!to || !PostMessageW(to, msg, 0, (LPARAM)p)) {
        InterlockedDecrement(&dt.pending);
        drop_msg(msg, p);
    }
}

void dt_find_free(dt_find *f)
{
    if (!f) return;
    free(f->page); free(f->nq); free(f->q);
    free(f);
}

void dt_result_handled(void) { InterlockedDecrement(&dt.pending); }
long dt_pending_results(void) { return (long)dt.pending; }

/* ------------------------------------------------------------------ display lists (8, LRU) */

static void dl_clear(void)
{
    int i;
    for (i = 0; i < DL_CACHE; i++) {
        if (dt.dl[i]) mk_display_list_free(dt.s, dt.dl[i]);
        dt.dl[i] = NULL;
    }
}

static void *dl_get(int page)
{
    int i, victim = 0;
    void *dl = NULL;
    for (i = 0; i < DL_CACHE; i++)
        if (dt.dl[i] && dt.dl_page[i] == page) { dt.dl_use[i] = ++dt.tick; return dt.dl[i]; }
    for (i = 0; i < DL_CACHE; i++) {
        if (!dt.dl[i]) { victim = i; break; }
        if (dt.dl_use[i] < dt.dl_use[victim]) victim = i;
    }
    if (mk_page_display_list(dt.s, page, &dl) != MK_OK || !dl) return NULL;
    if (dt.dl[victim]) mk_display_list_free(dt.s, dt.dl[victim]);
    dt.dl[victim] = dl;
    dt.dl_page[victim] = page;
    dt.dl_use[victim] = ++dt.tick;
    return dl;
}

/* WP-3.5 (C46): at the start of a save the doc thread lets go of what the save does not need. The 8 display lists hold references to the page's images; with them gone MuPDF's store
 * can be emptied (decoded images are the large part of "the session" of a scan). A visible page that the window shows is not touched: it is a bitmap in the UI thread's cache, and
 * after the save (which reloads the session) it is rendered again as it always was. Also called by the organiser's save, whose plan is written by the same pipeline. */
void dt_release_for_save(mk_session *s)
{
    if (s && s == dt.s) dl_clear();
    mk_release_memory(s);
}

/* ------------------------------------------------------------------ jobs */

static void watch_on(void);

static void batch_drop(void)
{
    dt_find_free(dt.batch);
    dt.batch = NULL;
    dt.batch_cap = dt.batch_quads = dt.batch_qcap = 0;
}

static void close_doc(void)
{
    rec_dt_reset();                                          /* WP-2.8 */
    batch_drop();
    dl_clear();
    if (dt.clone) mk_context_free(dt.clone);
    dt.clone = NULL;
    if (dt.s) mk_close(dt.s);
    dt.s = NULL;
    dt.npages = dt.next_box = 0;
    dt.nslow = 0;
}

/* ------------------------------------------------------------------ 1.0.3: stopping a job */

static void stop_run(int why)                                /* under cs */
{
    if (!dt.run || !dt.run_read) return;
    if (!dt.stop_why) { dt.stop_t0 = app_ms(); if (why == WHY_YIELD) dt.n_yield++; else if (why == WHY_LIMIT) dt.n_limit++; }
    if (why > dt.stop_why) dt.stop_why = why;
    mk_render_cookie_abort(dt.cookie);
}

static int stopped(void)                                     /* doc thread: why the job in hand was stopped, 0: it was not */
{
    int why;
    if (!mk_stopped()) return 0;
    EnterCriticalSection(&dt.cs);
    why = dt.stop_why;
    LeaveCriticalSection(&dt.cs);
    return why ? why : WHY_GONE;
}

/* A dt_job says that it only reads from here on, and says it again before each page: it can then be stopped, and a page that takes too long is given up without the pages after it.
 * 0: the document is on its way out and nobody wants the result. */
int dt_job_reads(void)
{
    int go;
    EnterCriticalSection(&dt.cs);
    go = !dt.quit && !dt.has_open && !dt.has_close && dt.stop_why != WHY_GONE;
    if (go) { dt.stop_why = 0; dt.run_read = 1; dt.step_t0 = app_ms(); mk_render_cookie_reset(dt.cookie); }
    LeaveCriticalSection(&dt.cs);
    if (go) mk_stop_use(dt.cookie);
    return go;
}

/* 1.1: a dt_job begins (on: 1) to draw a picture that is shown for the moment, the preview of a dialog: from here on it can be stopped, by dt_stop_draft and when the document goes. It has no
 * time limit. Returns the cookie to draw with, NULL when the document is on its way out. on: 0: the drawing is over, and what follows must not be stopped. */
mk_render_cookie *dt_job_draft(int on)
{
    int go;
    EnterCriticalSection(&dt.cs);
    go = on && !dt.quit && !dt.has_open && !dt.has_close;
    if (go) { dt.stop_why = 0; mk_render_cookie_reset(dt.cookie); }
    dt.run_read = dt.run_draft = go;
    LeaveCriticalSection(&dt.cs);
    mk_stop_use(go ? dt.cookie : NULL);
    return go ? dt.cookie : NULL;
}

void dt_stop_draft(void)                                     /* UI thread: nobody waits for that picture any more */
{
    if (!dt.started) return;
    EnterCriticalSection(&dt.cs);
    if (dt.run == J_USER && dt.run_draft) stop_run(WHY_GONE);
    LeaveCriticalSection(&dt.cs);
}

/* A dt_job says that it writes a file that the person asked for. 2: a save of the document: this process does not end before the job has (the recovery copies go after the file is
 * written, and so does the record of a redaction). 1: another file: it is waited for longer than an edit. */
void dt_job_writes(int what) { InterlockedExchange(&dt.writing, what); }
int dt_saving(void) { return dt.writing == 2 || mk_saving(); }

static int run_is_background(void)                           /* under cs */
{
    return (dt.run == J_RENDER && (dt.cur.thumb || dt.cur.prio > 0)) || dt.run == J_OUTLINE || dt.run == J_LABELS || dt.run == J_OTHUMB || dt.run == J_DOCINFO;
}

static int page_is_slow(int page) { int i; for (i = 0; i < dt.nslow; i++) if (dt.slow[i] == page) return 1; return 0; }
static void page_slow(int page) { if (dt.nslow < MAX_SLOW && !page_is_slow(page)) dt.slow[dt.nslow++] = page; }

int dt_was_cut(void) { return dt.cut; }                      /* doc thread: the job is asked to report an engine error that cut it off */

/* What a job says when it has no document to work on: the document was replaced, or (1.0.3) an engine error cut the job off. */
void dt_no_doc(char *code, size_t ncode, char *msg, size_t nmsg)
{
    snprintf(code, ncode, "%s", dt.cut ? "INTERNAL" : "STALE");
    snprintf(msg, nmsg, "%s", dt.cut ? "the PDF engine stopped with an error" : "the document changed");
}

/* WP-1.20: the password for the next open only (the prompt of dialogs.c); wiped as soon as the open has used it, never logged or written. */
static char g_open_pw[128];
void dt_set_password(const char *utf8) { EnterCriticalSection(&dt.cs); snprintf(g_open_pw, sizeof g_open_pw, "%s", utf8 ? utf8 : ""); LeaveCriticalSection(&dt.cs); }

static void do_open(const char *path, unsigned doc, int recover, const char *rdir)
{
    dt_opened *o = (dt_opened *)calloc(1, sizeof *o);
    char pw[128];
    double t0 = app_ms();
    mk_rect r;
    mk_recovery_info ri;
    int n = 0;
    if (!o) return;
    MARK_ONCE("dt_open_begin");
    close_doc();
    dt.doc = doc;
    dt.fail_posted = 0;
    o->doc = doc;
    snprintf(o->path, sizeof o->path, "%s", path);
    mk_global_init(NULL);
    EnterCriticalSection(&dt.cs);
    snprintf(pw, sizeof pw, "%s", g_open_pw);
    SecureZeroMemory(g_open_pw, sizeof g_open_pw);
    LeaveCriticalSection(&dt.cs);
    o->recovered = recover;
    if ((recover ? mk_recovery_open(rdir, path, &dt.s, &ri) : mk_open(path, pw[0] ? pw : NULL, &dt.s)) != MK_OK || !dt.s) {
        const char *e = mk_last_error(NULL), *colon = e ? strchr(e, ':') : NULL;
        snprintf(o->msg, sizeof o->msg, "%s", e ? e : "");
        snprintf(o->code, sizeof o->code, "%.*s", colon ? (int)(colon - e) : 0, e ? e : "");
        if (!o->code[0]) snprintf(o->code, sizeof o->code, "INTERNAL");
        dt.s = NULL;
    } else if ((n = mk_page_count(dt.s)) < 1 || mk_page_box(dt.s, 0, &r) != MK_OK) {
        snprintf(o->code, sizeof o->code, "DAMAGED");
        snprintf(o->msg, sizeof o->msg, "DAMAGED: the document has no readable first page");
        mk_close(dt.s);
        dt.s = NULL;
    } else {
        o->ok = 1;
        o->pages = n;
        o->w0 = r.x1 - r.x0;
        o->h0 = r.y1 - r.y0;
        o->repaired = mk_was_repaired(dt.s);
        o->denied = mk_denied_permissions(dt.s);
        o->owner = mk_is_owner(dt.s);
        dt.clone = mk_context_clone(dt.s);
        dt.npages = n;
        dt.next_box = 1;
        if (recover) rec_dt_opened_recovered(path, ri.file);          /* its recovery file stays until a save or a discard takes it */
    }
    SecureZeroMemory(pw, sizeof pw);
    o->open_ms = app_ms() - t0;
    MARK_ONCE("dt_open_done");
    EnterCriticalSection(&dt.cs);
    dt.box_pending = o->ok && n > 1;
    dt.outline_pending = dt.labels_pending = o->ok;
    dt.scan_pending = 0;
    dt.warm_pending = o->ok;                                 /* WP-3.3: the list of page 1 is made while the window is still being made, or while the UI lays the view out */
    LeaveCriticalSection(&dt.cs);
    o->t_done = app_ms();
    post(WM_MK_OPENED, o);
}

/* ------------------------------------------------------------------ 1.1: the comments of all pages, in slices */

/* On the doc thread, from a job of the open document: read them from the first page on, the page `first` before the others (0-based, -1: none). The document used to be read from end to end in one
 * go, before the page on the screen was drawn: two seconds for 1,000 pages with 4,000 marks, at every open, undo and text edit. */
void dt_scan(dt_scan_fn fn, int first)
{
    EnterCriticalSection(&dt.cs);
    if (dt.s && dt.doc == dt.doc_shared && !dt.has_open && !dt.has_close) { dt.scan_fn = fn; dt.scan_first = first < dt.npages ? first : -1; dt.scan_pending = dt.scan_again = 1; }
    LeaveCriticalSection(&dt.cs);
}

void dt_scan_drop(void) { EnterCriticalSection(&dt.cs); dt.scan_pending = 0; LeaveCriticalSection(&dt.cs); }       /* on the doc thread: the whole list has just been read by other means */
int dt_scan_left(void) { return dt.scan_pending; }

/* In the slice (dt_scan_fn): the next page to read, -1 when the slice is over: after SCAN_MS, when something else waits, at the end, and when the document goes. Each page has the time of
 * dt_job_reads. *gave_up counts those that took too long, 0 again when the list begins again: from the third on the pages are read without the text under their marks (as if stopped). */
int dt_scan_page(int *gave_up)
{
    int p = -1, i, wait = 0;
    EnterCriticalSection(&dt.cs);
    for (i = 0; i < dt.nwant; i++) if (dt.want[i].prio == 0) wait = 1;
    if (dt.quit || dt.has_open || dt.has_close || dt.stop_why == WHY_GONE || !dt.scan_pending) ;
    else if (dt.scan_n > 0 && (dt.scan_one || dt.scan_again || wait || dt.njobs > 0 || dt.noq > 0 || dt.ntq > 0 || app_ms() - dt.run_t0 > SCAN_MS)) ;
    else {
        if (dt.scan_again) { dt.scan_again = 0; dt.scan_next = 0; *gave_up = 0; }
        if (dt.scan_first >= 0) { p = dt.scan_first; dt.scan_first = -1; dt.scan_one = 1; }
        else if (dt.scan_next < dt.npages) p = dt.scan_next++;
        dt.scan_pending = dt.scan_next < dt.npages;
        dt.scan_n++;
        dt.stop_why = 0; dt.step_t0 = app_ms();
        mk_render_cookie_reset(dt.cookie);
        if (*gave_up >= 3) mk_render_cookie_abort(dt.cookie);
    }
    LeaveCriticalSection(&dt.cs);
    return p;
}

/* WP-3.3: the display list of page 1, in the cache that do_render reads, before the first bitmap is asked for. It is what do_render would build first anyway. */
static void do_warm(void)
{
    if (!dt.s || !dt.clone || dt.npages < 1) return;
    MARK_ONCE("dt_warm_begin");
    dl_get(0);
    MARK_ONCE("dt_warm_done");
}

static void do_boxes(void)
{
    dt_boxes *b = (dt_boxes *)calloc(1, sizeof *b);
    double t0 = app_ms();
    int n = 0;
    if (!b) return;
    b->wh = (float *)calloc(BOX_CHUNK * 2, sizeof(float));
    if (!b->wh) { free(b); return; }
    b->doc = dt.doc;
    b->first = dt.next_box;
    while (dt.next_box < dt.npages && n < BOX_CHUNK && app_ms() - t0 < BOX_SLICE_MS) {
        mk_rect r;
        if (mk_page_box(dt.s, dt.next_box, &r) == MK_OK) { b->wh[2 * n] = r.x1 - r.x0; b->wh[2 * n + 1] = r.y1 - r.y0; }
        n++;
        dt.next_box++;
    }
    b->n = n;
    EnterCriticalSection(&dt.cs);
    dt.box_pending = dt.next_box < dt.npages;
    LeaveCriticalSection(&dt.cs);
    post(WM_MK_BOXES, b);
}

/* C48: a page that cannot be drawn because of a compression this build does not read says so once, in words of its own (a valid file is not "damaged"). Other failures stay as they were. */
static void render_failed(int page)
{
    const char *e = dt.s ? mk_last_error(dt.s) : NULL;
    dt_renderfail *f;
    if (!e || strncmp(e, "COMPRESSION_UNSUPPORTED", 23) != 0 || dt.fail_posted) return;
    f = (dt_renderfail *)calloc(1, sizeof *f);
    if (!f) return;
    dt.fail_posted = 1;
    f->doc = dt.doc; f->page = page;
    snprintf(f->code, sizeof f->code, "COMPRESSION_UNSUPPORTED");
    snprintf(f->msg, sizeof f->msg, "%s", e);
    post(WM_MK_RENDERFAIL, f);
}

static void again(const dt_item *it)                         /* it made room for something else and is due again, when the lists are still those of this document */
{
    int i, prio;
    EnterCriticalSection(&dt.cs);
    prio = same_item(&dt.cur, it) ? dt.cur.prio : it->prio;  /* it may have come into view since it was started */
    if (it->doc != dt.doc_shared) ;
    else if (it->thumb) { if (dt.ntwant < MAX_THUMB) dt.twant[dt.ntwant++] = *it; }
    else if (prio == 0 && !dt.cur_stale) {                   /* a page on the screen: right after the command that it made room for */
        for (i = 0; i < dt.nwant && !same_item(&dt.want[i], it); i++) ;
        if (i == dt.nwant && dt.nwant < MAX_WANT) { dt.want[dt.nwant] = *it; dt.want[dt.nwant++].prio = 0; }
    }
    LeaveCriticalSection(&dt.cs);
}

static void do_render(const dt_item *it)
{
    void *dl;
    double t0 = app_ms(), t1, t2;
    mk_rect clip = {0, 0, 0, 0};
    unsigned char *px = NULL;
    int w = 0, h = 0, stale, why;
    mk_status st;
    if (!dt.s || !dt.clone || it->page < 0 || it->page >= dt.npages) return;
    if ((it->thumb || it->prio > 0) && page_is_slow(it->page)) return;
    if (!it->thumb) MARK_ONCE("dt_render_begin");
    if (it->thumb) {                                        /* a sidebar thumbnail: its own short-lived display list */
        dl = NULL;
        if (mk_page_display_list(dt.s, it->page, &dl) != MK_OK) dl = NULL;
    } else dl = dl_get(it->page);
    t1 = app_ms();
    if (!it->thumb) MARK_ONCE("dt_list_done");
    why = stopped();
    EnterCriticalSection(&dt.cs);
    dt.run_list = 0;                                         /* from here on it is the bitmap that is wanted or not */
    stale = dt.cur_stale;
    if (!dl && !why) dt.n_failed++;
    else if (stale || why) dt.n_cancelled++;
    LeaveCriticalSection(&dt.cs);
    if (why == WHY_LIMIT) page_slow(it->page);
    if (why == WHY_YIELD) again(it);
    if (!dl) { if (!why) render_failed(it->page); return; }
    if (stale || why) { if (it->thumb) mk_display_list_free(dt.s, dl); return; }
    if (!it->whole) { clip.x0 = it->px0 / it->scale; clip.y0 = it->py0 / it->scale; clip.x1 = it->px1 / it->scale; clip.y1 = it->py1 / it->scale; }
    st = mk_render_list_ex(dt.clone, dl, it->scale, 0, clip, &w, &h, &px, dt.cookie);
    if (it->thumb) mk_display_list_free(dt.s, dl);
    t2 = app_ms();
    if (!it->thumb) MARK_ONCE("dt_render_done");
    EnterCriticalSection(&dt.cs);
    if (st == MK_OK && !it->thumb) {
        Samp *s = &dt.samp[dt.nsamp % MAX_SAMP];
        s->scale = it->scale; s->whole = it->whole; s->w = w; s->h = h; s->list_ms = t1 - t0; s->render_ms = t2 - t1;
        dt.nsamp++;
    } else if (st == MK_E_CANCELLED) dt.n_cancelled++;
    else if (st != MK_OK) dt.n_failed++;
    LeaveCriticalSection(&dt.cs);
    if (st == MK_E_CANCELLED && (why = stopped()) == WHY_LIMIT) page_slow(it->page);
    else if (st == MK_E_CANCELLED && why == WHY_YIELD) again(it);
    if (st != MK_OK && st != MK_E_CANCELLED) render_failed(it->page);
    if (st == MK_OK) {
        dt_bitmap *b = (dt_bitmap *)calloc(1, sizeof *b);
        if (!b) { mk_free(px); return; }
        b->key = *it; b->w = w; b->h = h; b->bgra = px; b->list_ms = t1 - t0; b->render_ms = t2 - t1; b->t_done = app_ms();
        post(WM_MK_BITMAP, b);
    }
}

/* ------------------------------------------------------------------ WP-1.14 jobs */

static void do_text(void)
{
    int page = -1;
    unsigned doc;
    dt_text *m;
    EnterCriticalSection(&dt.cs);
    if (dt.ntq > 0) { page = dt.tq[0]; memmove(dt.tq, dt.tq + 1, (size_t)(dt.ntq - 1) * sizeof dt.tq[0]); dt.ntq--; }
    doc = dt.tq_doc;
    LeaveCriticalSection(&dt.cs);
    if (page < 0 || !dt.s || doc != dt.doc) return;
    m = (dt_text *)calloc(1, sizeof *m);
    if (!m) return;
    m->doc = doc;
    m->page = page;
    if (mk_text_page(dt.s, page, MK_TEXT_DISPLAYED | MK_TEXT_NO_ALT, &m->t) != MK_OK) m->t = NULL;
    if (stopped() == WHY_YIELD) {                            /* after the page that waits to be drawn */
        EnterCriticalSection(&dt.cs);
        if (doc == dt.tq_doc && doc == dt.doc_shared && dt.ntq < MAX_TEXTQ) { dt.tq[dt.ntq++] = page; page = -1; }
        LeaveCriticalSection(&dt.cs);
        if (page < 0) { free(m); return; }
    }
    post(WM_MK_TEXT, m);
}

static void batch_post(int done, int font_fail)
{
    dt_find *b = dt.batch;
    if (!b) return;
    dt.batch = NULL;
    dt.batch_cap = dt.batch_quads = dt.batch_qcap = 0;
    b->done = done;
    b->font_fail = font_fail;
    post(WM_MK_FIND, b);
}

static int batch_add(unsigned id, int page, const mk_hit *h)
{
    dt_find *b = dt.batch;
    if (!b) {
        b = (dt_find *)calloc(1, sizeof *b);
        if (!b) return -1;
        dt.batch = b;
        dt.batch_t0 = app_ms();
        dt.batch_id = id;
    }
    if (b->nh == dt.batch_cap) {
        int nc = dt.batch_cap ? dt.batch_cap * 2 : 32;
        int *np = (int *)realloc(b->page, (size_t)nc * sizeof(int)), *nn;
        if (!np) return -1;
        b->page = np;
        nn = (int *)realloc(b->nq, (size_t)nc * sizeof(int));
        if (!nn) return -1;
        b->nq = nn;
        dt.batch_cap = nc;
    }
    if (dt.batch_quads + h->n_quads > dt.batch_qcap) {
        int nc = dt.batch_qcap ? dt.batch_qcap * 2 : 64;
        mk_quad *nq;
        while (nc < dt.batch_quads + h->n_quads) nc *= 2;
        nq = (mk_quad *)realloc(b->q, (size_t)nc * sizeof *nq);
        if (!nq) return -1;
        b->q = nq;
        dt.batch_qcap = nc;
    }
    b->page[b->nh] = page;
    b->nq[b->nh] = h->n_quads;
    if (h->n_quads > 0) memcpy(b->q + dt.batch_quads, h->quads, (size_t)h->n_quads * sizeof(mk_quad));
    dt.batch_quads += h->n_quads;
    b->nh++;
    return 0;
}

typedef struct { int page, flags, nh; const char *needle; mk_hit *hits; mk_status st; } FindPage;
static void find_page(void *p) { FindPage *f = (FindPage *)p; f->st = mk_text_find_page(dt.s, f->page, f->needle, f->flags, &f->hits, &f->nh); }

/* One page of the active search. The search belongs to the doc thread's loop, not to a job of its own: every turn re-reads the queue. */
static void do_find_step(void)
{
    char needle[1100];
    unsigned id, doc;
    int flags, page, pages, done, fail = 0, i, nh = 0, capped = 0, step;
    mk_hit *hits = NULL;
    double t_now;
    EnterCriticalSection(&dt.cs);
    if (!dt.find_active) { LeaveCriticalSection(&dt.cs); return; }
    snprintf(needle, sizeof needle, "%s", dt.needle);
    id = dt.find_id; doc = dt.find_doc; flags = dt.find_flags;
    pages = dt.npages;
    step = dt.find_next;
    page = (dt.find_start + step) % (pages > 0 ? pages : 1);
    LeaveCriticalSection(&dt.cs);
    if (dt.batch && dt.batch_id != id) batch_drop();            /* hits of a search that was replaced */
    if (!dt.s || doc != dt.doc || pages < 1) { EnterCriticalSection(&dt.cs); dt.find_active = 0; LeaveCriticalSection(&dt.cs); batch_drop(); return; }
    if (step == 0) { dt.find_t0 = app_ms(); dt.first_posted = 0; dt.find_unread = 0; }
    {
        FindPage fp = { page, flags, 0, needle, NULL, MK_OK };
        int cut = mk_guarded(find_page, &fp), why = cut ? 0 : stopped();
        if (why == WHY_YIELD || why == WHY_GONE) { mk_text_hits_free(fp.hits, fp.nh); free(fp.hits); return; }      /* the same page again, unless the search or the document is gone */
        if (cut) dt.n_cut++;
        else if (fp.st == MK_OK) { hits = fp.hits; nh = fp.nh; }
        if (cut || fp.st != MK_OK) dt.find_unread++;         /* 1.0.3: a page that could not be read was searched "without a match" */
    }
    EnterCriticalSection(&dt.cs);
    if (id != dt.find_id) {                                       /* replaced or cancelled while this page was being read: drop it */
        LeaveCriticalSection(&dt.cs);
        mk_text_hits_free(hits, nh); free(hits);
        return;
    }
    step = ++dt.find_next;
    dt.find_total_hits += nh;
    capped = dt.find_total_hits >= FIND_CAP;
    done = step >= pages || capped;
    if (done) dt.find_active = 0;
    LeaveCriticalSection(&dt.cs);
    for (i = 0; i < nh; i++) if (batch_add(id, page, &hits[i]) < 0) break;
    mk_text_hits_free(hits, nh); free(hits);
    t_now = app_ms();
    if (done) fail = mk_fonts_require(dt.s) != MK_OK;            /* design 5.1: no count is reported when the font loader failed */
    if (dt.batch || done) {
        if (!dt.batch && done) { dt.batch = (dt_find *)calloc(1, sizeof *dt.batch); dt.batch_t0 = t_now; }
        if (dt.batch && (done || !dt.first_posted || t_now - dt.batch_t0 >= FIND_BATCH_MS || dt.batch->nh >= 2000)) {
            dt.first_posted = 1;                                  /* the first match is on the screen after one page of work, the rest in batches */
            dt.batch->doc = doc; dt.batch->find = id; dt.batch->pages = pages; dt.batch->scanned = step; dt.batch->capped = capped;
            dt.batch->ms = t_now - dt.find_t0;
            dt.batch->unread = dt.find_unread;
            batch_post(done, fail);
        }
    } else if (step % 32 == 0) {                                 /* progress with no hits */
        dt_find *b = (dt_find *)calloc(1, sizeof *b);
        if (b) { b->doc = doc; b->find = id; b->pages = pages; b->scanned = step; b->ms = t_now - dt.find_t0; post(WM_MK_FIND, b); }
    }
}

static int do_again(int *pending)                            /* 1: the job made room for something else and is due again */
{
    int again = 0;
    if (stopped() != WHY_YIELD) return 0;
    EnterCriticalSection(&dt.cs);
    if (dt.doc == dt.doc_shared) *pending = again = 1;
    LeaveCriticalSection(&dt.cs);
    return again;
}

static void do_outline(void)
{
    dt_outline *o = (dt_outline *)calloc(1, sizeof *o);
    if (!o) return;
    o->doc = dt.doc;
    if (mk_outline(dt.s, &o->items, &o->n) != MK_OK) { o->items = NULL; o->n = 0; }
    if (do_again(&dt.outline_pending)) { free(o); return; }
    post(WM_MK_OUTLINE, o);
}

static void do_labels(void)
{
    dt_labels *m = (dt_labels *)calloc(1, sizeof *m);
    if (!m) return;
    m->doc = dt.doc;
    if (mk_has_page_labels(dt.s)) {
        m->lab = (char *)calloc((size_t)dt.npages, 32);
        if (m->lab) {
            m->n = dt.npages;
            if (mk_page_labels(dt.s, m->lab, dt.npages, 32) != MK_OK) { free(m->lab); m->lab = NULL; m->n = 0; }
        }
    }
    if (do_again(&dt.labels_pending)) { free(m->lab); free(m); return; }
    post(WM_MK_LABELS, m);
}

/* ------------------------------------------------------------------ WP-2.7: what the status bar says about the document (C27, C37, C66) */

static int base14(const char *name)                                  /* the fourteen fonts every viewer has: not worth a notice when they are not embedded */
{
    static const char *const n[] = {"Helvetica", "Times", "Courier", "Symbol", "ZapfDingbats"};
    int i;
    if (strlen(name) > 7 && name[6] == '+') name += 7;                /* a subset prefix */
    for (i = 0; i < 5; i++) if (!strncmp(name, n[i], strlen(n[i]))) return 1;
    return 0;
}

static void do_docinfo(void)
{
    dt_docinfo *d = (dt_docinfo *)calloc(1, sizeof *d);
    mk_json_out j;
    mk_jv *root;
    double t0 = app_ms();
    if (!d) return;
    d->doc = dt.doc;
    if (dt.s) {
        d->repaired = mk_was_repaired(dt.s);
        mk_json_init(&j);
        if (mk_doc_info(dt.s, &j) == MK_OK && mk_json_complete(&j) && (root = mk_json_parse(mk_json_cstr(&j), strlen(mk_json_cstr(&j)), NULL, 0)) != NULL) {
            const mk_jv *v = mk_jv_get(root, "signed_signatures"), *en = mk_jv_get(root, "encryption"), *by = mk_jv_get(root, "bytes");
            d->ok = 1;
            d->signed_fields = v ? (int)mk_jv_num(v) : 0;
            d->encrypted = en && mk_jv_get(en, "encrypted") ? mk_jv_bool(mk_jv_get(en, "encrypted")) : 0;
            d->big = by && mk_jv_num(by) > 256.0 * 1024.0 * 1024.0;
            mk_jv_free(root);
        }
        mk_json_free(&j);
        mk_json_init(&j);
        if (mk_fonts_report(dt.s, &j) == MK_OK && mk_json_complete(&j) && (root = mk_json_parse(mk_json_cstr(&j), strlen(mk_json_cstr(&j)), NULL, 0)) != NULL) {
            const mk_jv *fl = mk_jv_get(root, "fonts");
            size_t i;
            d->fonts_total = fl ? (int)mk_jv_size(fl) : 0;
            for (i = 0; fl && i < mk_jv_size(fl); i++) {
                const mk_jv *f = mk_jv_at(fl, i), *emb = mk_jv_get(f, "embedded"), *nm = mk_jv_get(f, "name"), *sub = mk_jv_get(f, "substitute"), *kind = sub ? mk_jv_get(sub, "kind") : NULL;
                const char *name = nm && mk_jv_str(nm) ? mk_jv_str(nm) : "", *k = kind && mk_jv_str(kind) ? mk_jv_str(kind) : "";
                if (!f || (emb && mk_jv_bool(emb)) || base14(name)) continue;
                d->subst++;
                if (!strcmp(k, "system")) d->subst_system++; else if (!strcmp(k, "missing") || !strcmp(k, "error")) d->subst_missing++;
                if (d->subst == 1) snprintf(d->first_font, sizeof d->first_font, "%s", name);
                else if (d->subst == 2) snprintf(d->second_font, sizeof d->second_font, "%s", name);
            }
            mk_jv_free(root);
        }
        mk_json_free(&j);
    }
    if (do_again(&dt.docinfo_pending)) { free(d); return; }
    d->ms = app_ms() - t0;
    post(WM_MK_DOCINFO, d);
}

void dt_docinfo_start(unsigned doc)
{
    EnterCriticalSection(&dt.cs);
    if (doc == dt.doc_shared) { dt.docinfo_pending = 1; dt.docinfo_doc = doc; }
    LeaveCriticalSection(&dt.cs);
    SetEvent(dt.ev);
    watch_on();
}

/* ------------------------------------------------------------------ WP-1.18: user jobs */

/* A job is a function of the doc thread with the session: an annotation edit, an undo, a save. It owns its argument and answers by
 * dt_post_to. When it says the document changed, the display lists are dropped so that the next render shows the edit. */
static void do_user_job(const Job *j)
{
    int changed = j->fn(dt.s, j->arg);
    dt.uj_back = 1;
    if (changed) dl_clear();
}

static void job_push(dt_job_fn fn, void *arg, int read, int quiet)
{
    int ok;
    EnterCriticalSection(&dt.cs);
    ok = dt.njobs < MAX_JOBS;
    if (ok) { dt.jobs[dt.njobs].fn = fn; dt.jobs[dt.njobs].arg = arg; dt.jobs[dt.njobs].read = read; dt.jobs[dt.njobs].quiet = quiet; dt.njobs++; }
    LeaveCriticalSection(&dt.cs);
    if (ok) { SetEvent(dt.ev); watch_on(); }
    else fn(NULL, arg);                                     /* the queue is full: the job reports the failure itself (it frees its argument) */
}

void dt_job(dt_job_fn fn, void *arg) { job_push(fn, arg, 0, 0); }
/* 1.0.3: a job that reads and changes nothing in the document: it is stopped when the document goes. Its reads then fail (MK_E_CANCELLED); its answer is for a document that is gone. */
void dt_job_read(dt_job_fn fn, void *arg) { job_push(fn, arg, 1, 0); }
void dt_job_quiet(dt_job_fn fn, void *arg) { job_push(fn, arg, 0, 1); }      /* 1.0.3: a job that nobody waits for: a page that is being drawn does not make room for it so soon */

unsigned dt_job_doc(void) { return dt.doc; }

int dt_post_to(HWND h, UINT msg, void *p)
{
    if (GetCurrentThreadId() == dt.tid) dt.n_posted++;
    InterlockedIncrement(&dt.pending);
    if (!h || !PostMessageW(h, msg, 0, (LPARAM)p)) { InterlockedDecrement(&dt.pending); return 0; }
    return 1;
}

/* ------------------------------------------------------------------ WP-1.19: the organiser's jobs */

static void oq_free_job(OJob *j) { free(j->plan); j->plan = NULL; }
static void oq_clear(void)                                  /* under cs */
{
    int i;
    for (i = 0; i < dt.noq; i++) oq_free_job(&dt.oq[i]);
    dt.noq = 0;
    dt.nowant = 0;
}

static void split_error(const char *e, char *code, size_t ncode, char *msg, size_t nmsg)      /* "CODE: text" as mk_last_error gives it */
{
    const char *colon = e ? strchr(e, ':') : NULL;
    snprintf(msg, nmsg, "%s", colon && colon[1] == ' ' ? colon + 2 : (e ? e : ""));
    snprintf(code, ncode, "%.*s", colon ? (int)(colon - e) : 0, e ? e : "");
    if (!code[0]) snprintf(code, ncode, "INTERNAL");
}

static void do_org_attach(const OJob *j)
{
    dt_oattached *a = (dt_oattached *)calloc(1, sizeof *a);
    int src = 0;
    if (!a) return;
    a->doc = j->doc;
    a->tag = j->tag;
    snprintf(a->path, sizeof a->path, "%s", j->path);
    if (!dt.s || j->doc != dt.doc) dt_no_doc(a->code, sizeof a->code, a->msg, sizeof a->msg);
    else if (mk_pages_attach(dt.s, j->path, NULL, &src) != MK_OK) split_error(mk_last_error(dt.s), a->code, sizeof a->code, a->msg, sizeof a->msg);
    else {
        int n = mk_pages_source_pages(dt.s, src), i;
        a->wh = (float *)calloc((size_t)(n > 0 ? n : 1) * 2, sizeof(float));
        if (!a->wh) { snprintf(a->code, sizeof a->code, "INTERNAL"); snprintf(a->msg, sizeof a->msg, "out of memory"); }
        else {
            a->ok = 1; a->src = src; a->pages = n;
            for (i = 0; i < n; i++) {
                mk_rect r;
                if (mk_pages_source_box(dt.s, src, i, &r) == MK_OK) { a->wh[2 * i] = r.x1 - r.x0; a->wh[2 * i + 1] = r.y1 - r.y0; }
                else { a->wh[2 * i] = 595.0f; a->wh[2 * i + 1] = 842.0f; }
            }
        }
    }
    post(WM_MK_ORG_ATTACHED, a);
}

static volatile LONG g_org_delay;
void dt_test_org_delay(int ms) { InterlockedExchange(&g_org_delay, ms); }

/* Apply the plan, then write the file. The plan is applied in one journal operation; when the write fails, that operation is undone so the session is as it
 * was and the organiser can offer another name (a damaged source is never overwritten: mk_save says so before it writes anything). */
static void do_org_save(const OJob *j)
{
    dt_osaved *r = (dt_osaved *)calloc(1, sizeof *r);
    mk_status st = MK_E_INTERNAL;
    if (!r) return;
    const struct mk_verify_plan *proof = NULL;
    r->doc = j->doc; r->kind = 0; r->tag = j->tag;
    snprintf(r->target, sizeof r->target, "%s", j->path);
    if (g_org_delay > 0) Sleep((DWORD)g_org_delay);
    if (!dt.s || j->doc != dt.doc) dt_no_doc(r->code, sizeof r->code, r->msg, sizeof r->msg);
    else {
        int identity = j->n == mk_page_count(dt.s) && j->flags == MK_PAGES_BM_KEEP, i, applied;
        double t0 = app_ms(), t1;
        for (i = 0; i < j->n && identity; i++) if (j->plan[i].blank || j->plan[i].src != 0 || j->plan[i].page != i || j->plan[i].rotate != 0) identity = 0;
        st = red_plan_now(dt.s, j->plan, j->n, &proof);          /* 1.1: asked before the pages move: its places go with them (every save after an unsaved redaction failed when a page was taken out) */
        if (st == MK_OK) st = mk_pages_apply(dt.s, j->plan, j->n, j->flags, NULL); else snprintf(r->code, sizeof r->code, "INTERNAL");
        applied = st == MK_OK && !identity;
        dt_release_for_save(dt.s);                                   /* WP-3.5 (C46): the display lists as before, and MuPDF's store with them */
        t1 = app_ms();
        r->apply_ms = t1 - t0;
        if (st == MK_OK) {
            mk_save_opts o;
            mk_json_out vrep;
            int wipe;
            mk_save_opts_init(&o);
            o.keep_locked_copy = 0;                                  /* WP-2.4 (C27): a refused save leaves no .~mk<pid>.tmp behind */
            o.allow_overwrite = j->allow;
            o.verify = proof;                                        /* WP-4.8 (C152 / R16): attach active redaction verifier plan */
            o.keep_backup = j->backup && !o.verify;
            mk_json_init(&vrep);
            wipe = rec_dt_before_save(dt.s, j->path);
            dt_job_writes(2);
            dt.org_applied = applied;
            if (applied && g_fault == FAULT_ORG_WRITE) { g_fault = 0; mk_test_uncaught(dt.s); }
            st = mk_save(dt.s, j->path, &o, o.verify ? &vrep : NULL, NULL);
            dt.org_applied = 0;
            rec_dt_after_save(wipe, st == MK_OK, j->path);
            if (red_plan_pending()) red_save_done(j->doc, (int)st, mk_json_complete(&vrep) ? mk_json_cstr(&vrep) : "", j->path, st != MK_OK ? mk_last_error(dt.s) : "", j->plan, j->n);
            mk_json_free(&vrep);
            r->save_ms = app_ms() - t1;
            if (st != MK_OK && applied) { if (mk_undo(dt.s) == MK_OK) r->undone = 1; }
        }
        if (st != MK_OK && !r->code[0]) split_error(mk_last_error(dt.s), r->code, sizeof r->code, r->msg, sizeof r->msg);
        mk_verify_plan_free((struct mk_verify_plan *)proof);
        r->ok = st == MK_OK;
        r->pages = mk_page_count(dt.s);
        r->state = mk_change_count(dt.s); r->contents = mk_content_count(dt.s);
        dt.npages = r->pages;
        dl_clear();
    }
    post(WM_MK_ORG_SAVED, r);
}

static void do_org_extract(const OJob *j)
{
    dt_osaved *r = (dt_osaved *)calloc(1, sizeof *r);
    if (!r) return;
    r->doc = j->doc; r->kind = 1; r->tag = j->tag;
    snprintf(r->target, sizeof r->target, "%s", j->path);
    if (!dt.s || j->doc != dt.doc) dt_no_doc(r->code, sizeof r->code, r->msg, sizeof r->msg);
    else {
        mk_save_opts o;
        mk_json_out vrep;
        mk_status st;
        mk_save_opts_init(&o);
        o.keep_locked_copy = 0;                                  /* WP-2.4 (C27): a refused save leaves no .~mk<pid>.tmp behind */
        dt_job_writes(1);
        if (red_plan_now(dt.s, j->plan, j->n, &o.verify) != MK_OK) { snprintf(r->code, sizeof r->code, "INTERNAL"); post(WM_MK_ORG_SAVED, r); return; }      /* 1.1: pages of a redaction that is not saved yet are proved as well */
        mk_json_init(&vrep);
        st = mk_pages_extract_plan(dt.s, j->plan, j->n, j->path, &o, o.verify ? &vrep : NULL);
        if (st == MK_E_VERIFY_FAILED) red_save_done(j->doc, (int)st, mk_json_complete(&vrep) ? mk_json_cstr(&vrep) : "", j->path, mk_last_error(dt.s), j->plan, j->n);      /* the message names the result: here it is (a proved extract says so in its own notice: the document itself is still unsaved) */
        mk_json_free(&vrep);
        mk_verify_plan_free((struct mk_verify_plan *)o.verify);
        if (st != MK_OK) split_error(mk_last_error(dt.s), r->code, sizeof r->code, r->msg, sizeof r->msg);
        r->ok = st == MK_OK;
        r->pages = j->n;
    }
    post(WM_MK_ORG_SAVED, r);
}

static void do_org_job(OJob *j)
{
    if (j->kind == 1) do_org_attach(j);
    else if (j->kind == 2) do_org_save(j);
    else if (j->kind == 3) do_org_extract(j);
    else if (j->kind == 4 && dt.s && j->doc == dt.doc) mk_pages_detach_all(dt.s);
}

static void do_org_thumb(const dt_oitem *it)
{
    mk_rect b, clip = {0, 0, 0, 0};
    void *dl = NULL;
    unsigned char *px = NULL;
    int w = 0, h = 0;
    float pw, ph, sc;
    mk_status st;
    if (!dt.s || !dt.clone || it->doc != dt.doc || it->fw < 1 || it->fh < 1) return;
    if (mk_pages_source_box(dt.s, it->src, it->page, &b) != MK_OK) return;
    pw = b.x1 - b.x0; ph = b.y1 - b.y0;
    if (it->rot % 180) { float t = pw; pw = ph; ph = t; }
    if (pw <= 0 || ph <= 0) return;
    sc = (float)it->fw / pw < (float)it->fh / ph ? (float)it->fw / pw : (float)it->fh / ph;
    st = mk_pages_source_display_list(dt.s, it->src, it->page, &dl);
    if (st == MK_OK && dl) {
        st = mk_render_list_ex(dt.clone, dl, sc, it->rot, clip, &w, &h, &px, dt.cookie);
        mk_display_list_free(dt.s, dl);
    }
    if (st != MK_OK) {
        int why = stopped();
        EnterCriticalSection(&dt.cs);
        if (!why) dt.n_failed++;
        else if (why == WHY_YIELD && it->doc == dt.doc_shared && dt.nowant < dt.cap_owant) dt.owant[dt.nowant++] = *it;
        LeaveCriticalSection(&dt.cs);
    }
    if (st == MK_OK) {
        dt_obitmap *m = (dt_obitmap *)calloc(1, sizeof *m);
        if (!m) { mk_free(px); return; }
        m->key = *it; m->w = w; m->h = h; m->bgra = px;
        post(WM_MK_ORG_THUMB, m);
    }
}

/* ------------------------------------------------------------------ the thread */

static int pick_render(dt_item *out, int max_prio)         /* under cs */
{
    int i;
    for (i = 0; i < dt.nwant; i++) {
        if (dt.want[i].prio > max_prio) continue;
        *out = dt.want[i];
        memmove(dt.want + i, dt.want + i + 1, (size_t)(dt.nwant - i - 1) * sizeof dt.want[0]);
        dt.nwant--;
        return 1;
    }
    return 0;
}

static int pick_othumb(dt_oitem *out)                        /* under cs */
{
    if (dt.nowant < 1) return 0;
    *out = dt.owant[0];
    memmove(dt.owant, dt.owant + 1, (size_t)(dt.nowant - 1) * sizeof dt.owant[0]);
    dt.nowant--;
    return 1;
}

static int pick_thumb(dt_item *out)                          /* under cs */
{
    if (dt.ntwant < 1) return 0;
    *out = dt.twant[0];
    memmove(dt.twant, dt.twant + 1, (size_t)(dt.ntwant - 1) * sizeof dt.twant[0]);
    dt.ntwant--;
    return 1;
}

typedef struct {                                             /* the job in hand: outside dt_main's frame, so that an error that cuts it off leaves it readable */
    int      kind, recover;
    unsigned doc;
    char     path[1040], rdir[1040];
    dt_item  it;
    dt_oitem oit;
    Job      uj;
    OJob     oj;
} Run;

void dt_test_fault(int kind) { g_fault = kind; }

static void run_job(void *arg)
{
    Run *r = (Run *)arg;
    if (g_fault == r->kind && dt.s) { g_fault = 0; mk_test_uncaught(dt.s); }
    switch (r->kind) {
    case J_OPEN: do_open(r->path, r->doc, r->recover, r->rdir); break;
    case J_WARM: do_warm(); break;
    case J_RENDER: do_render(&r->it); break;
    case J_BOXES: do_boxes(); break;
    case J_TEXT: do_text(); break;
    case J_FIND: do_find_step(); break;
    case J_OUTLINE: do_outline(); break;
    case J_LABELS: do_labels(); break;
    case J_ORG: do_org_job(&r->oj); break;
    case J_OTHUMB: do_org_thumb(&r->oit); break;
    case J_USER: do_user_job(&r->uj); break;
    case J_SCAN: dt.scan_fn(dt.s, NULL); break;
    case J_DOCINFO: if (dt.docinfo_doc == dt.doc) do_docinfo(); break;
    default: close_doc(); break;
    }
    if (r->kind == J_USER || r->kind == J_ORG) rec_dt_after_job(dt.s);   /* WP-2.8: a saved or fully undone document has no recovery file any more */
}

static void report_user(void *arg) { Run *r = (Run *)arg; r->uj.fn(NULL, r->uj.arg); }
static void undo_plan(void *arg) { (void)arg; mk_undo(dt.s); }

/* 1.0.3: the job met an engine error that nothing caught. What it had allocated is lost. The window gets the answer it waits for, and a change that was half made is taken back. */
static void cut_off(Run *r, unsigned posted)
{
    int told = dt.n_posted != posted;                        /* the job had answered before the error */
    dt.n_cut++;
    dt.cut = 1;
    if (r->kind == J_USER || r->kind == J_ORG) { if (dt.s) { mk_after_cutoff(dt.s); if (dt.org_applied) mk_guarded(undo_plan, NULL); dt.npages = mk_page_count(dt.s); } dt.org_applied = 0; dl_clear(); }      /* the page plan is still on the screen: it must not be applied twice */
    if (r->kind == J_OPEN || r->kind == J_CLOSE) {           /* nothing of the session can be trusted, not even to be freed */
        dt.s = NULL; dt.clone = NULL;
        memset(dt.dl, 0, sizeof dt.dl);
        dt.npages = dt.next_box = dt.nslow = 0;
    }
    if (r->kind == J_OPEN && !told) {
        dt_opened *o = (dt_opened *)calloc(1, sizeof *o);
        dt.doc = r->doc;
        if (o) {
            o->doc = r->doc;
            snprintf(o->path, sizeof o->path, "%s", r->path);
            snprintf(o->code, sizeof o->code, "DAMAGED");
            snprintf(o->msg, sizeof o->msg, "DAMAGED: the PDF engine stopped with an error in this file");
            post(WM_MK_OPENED, o);
        }
    } else if (r->kind == J_BOXES) {
        EnterCriticalSection(&dt.cs);
        dt.box_pending = ++dt.next_box < dt.npages;
        LeaveCriticalSection(&dt.cs);
    } else if (r->kind == J_RENDER || r->kind == J_OTHUMB) {
        EnterCriticalSection(&dt.cs);
        dt.n_failed++;
        LeaveCriticalSection(&dt.cs);
        if (r->kind == J_RENDER) page_slow(r->it.page);
    } else if (r->kind == J_TEXT && !told) {
        dt_text *m = (dt_text *)calloc(1, sizeof *m);
        if (m) { m->doc = dt.doc; m->page = dt.run_page; post(WM_MK_TEXT, m); }
    } else if (r->kind == J_FIND) {
        EnterCriticalSection(&dt.cs);
        dt.find_active = 0;
        LeaveCriticalSection(&dt.cs);
    } else if (r->kind == J_OUTLINE && !told) {
        dt_outline *o = (dt_outline *)calloc(1, sizeof *o);
        if (o) { o->doc = dt.doc; post(WM_MK_OUTLINE, o); }
    } else if (r->kind == J_DOCINFO && !told) {
        dt_docinfo *d = (dt_docinfo *)calloc(1, sizeof *d);
        if (d) { d->doc = dt.doc; post(WM_MK_DOCINFO, d); }
    } else if (r->kind == J_ORG && !told) {
        mk_session *s = dt.s;
        dt.s = NULL;                                         /* without a document the job only reports */
        if (r->oj.kind == 1) do_org_attach(&r->oj); else if (r->oj.kind == 2) do_org_save(&r->oj); else if (r->oj.kind == 3) do_org_extract(&r->oj);
        dt.s = s;
    } else if (r->kind == J_SCAN) dt.scan_fn(NULL, NULL);    /* what the slice had read before the error is told; the page with the error is not read again */
    else if (r->kind == J_USER && !dt.uj_back) mk_guarded(report_user, r);      /* also when it had posted: a scan posts its progress */
    dt.cut = 0;
}

static DWORD WINAPI dt_main(LPVOID arg)
{
    static Run r;                                            /* one doc thread */
    (void)arg;
    dt.tid = GetCurrentThreadId();
    MARK_ONCE("dt_thread_up");
    for (;;) {
        int job = 0;
        unsigned posted = dt.n_posted;
        memset(&r.oj, 0, sizeof r.oj);
        EnterCriticalSection(&dt.cs);
        if (dt.quit) { LeaveCriticalSection(&dt.cs); break; }
        if (dt.has_open) {
            snprintf(r.path, sizeof r.path, "%s", dt.open_path);
            snprintf(r.rdir, sizeof r.rdir, "%s", dt.open_rdir);
            r.recover = dt.open_recover;
            r.doc = dt.open_doc;
            dt.has_open = 0;
            dt.open_recover = 0;
            job = J_OPEN;
        } else if (!dt.notify) { if (dt.warm_pending) { dt.warm_pending = 0; job = J_WARM; } }     /* WP-3.3: before the window exists only the open and the list of its first page run */
        else if (dt.has_close) { dt.has_close = 0; job = J_CLOSE; }
        else if (dt.njobs > 0) { r.uj = dt.jobs[0]; memmove(dt.jobs, dt.jobs + 1, (size_t)(dt.njobs - 1) * sizeof dt.jobs[0]); dt.njobs--; job = J_USER; }
        else if (pick_render(&r.it, 0)) job = J_RENDER;
        else if (dt.warm_pending) { dt.warm_pending = 0; job = J_WARM; }
        else if (dt.noq > 0) {                             /* WP-1.19: a user command of the organiser (class 2 of 4.2) */
            r.oj = dt.oq[0];
            memmove(dt.oq, dt.oq + 1, (size_t)(dt.noq - 1) * sizeof dt.oq[0]);
            dt.noq--;
            job = J_ORG;
        }
        else if (dt.ntq > 0) job = J_TEXT;
        else if (dt.box_pending) job = J_BOXES;
        else if (dt.find_active) job = J_FIND;
        else if (dt.outline_pending) { dt.outline_pending = 0; job = J_OUTLINE; }
        else if (dt.labels_pending) { dt.labels_pending = 0; job = J_LABELS; }
        else if (pick_render(&r.it, 1)) job = J_RENDER;
        else if (dt.scan_pending) { dt.scan_n = dt.scan_one = 0; job = J_SCAN; }
        else if (dt.docinfo_pending) { dt.docinfo_pending = 0; job = J_DOCINFO; }                 /* WP-2.7: only when no page is waiting; the thumbnails may wait for it */
        else if (pick_othumb(&r.oit)) job = J_OTHUMB;
        else if (pick_thumb(&r.it)) { r.it.thumb = 1; job = J_RENDER; }
        if (job) {
            dt.run = r.kind = job;
            dt.run_read = job != J_USER && job != J_ORG && job != J_CLOSE;
            if (job == J_USER && r.uj.read) dt.run_read = 1;
            dt.run_list = job == J_RENDER || job == J_WARM;
            dt.run_page = job == J_RENDER ? r.it.page : job == J_TEXT ? dt.tq[0] : 0;
            dt.run_t0 = app_ms();
            dt.stop_why = dt.cur_stale = dt.uj_back = dt.run_draft = 0;
            dt.step_t0 = 0;
            if (job == J_RENDER) dt.cur = r.it;
            mk_render_cookie_reset(dt.cookie);
        }
        LeaveCriticalSection(&dt.cs);
        if (!job) { WaitForSingleObject(dt.ev, INFINITE); continue; }
        mk_stop_use(dt.run_read ? dt.cookie : NULL);
        if (mk_guarded(run_job, &r)) { mk_stop_use(NULL); cut_off(&r, posted); }
        mk_stop_use(NULL);
        if (r.kind == J_ORG) oq_free_job(&r.oj);
        dt_job_writes(0);
        EnterCriticalSection(&dt.cs);
        if (dt.run == J_OPEN || (dt.run == J_RENDER && !dt.cur.thumb && dt.cur.prio == 0 && !dt.stop_why)) dt.quiet_ms = QUIET_MS;
        if (run_is_background()) { if (dt.stop_why == WHY_YIELD) dt.yields++; else dt.yields = 0; }
        dt.run = dt.run_list = 0;
        LeaveCriticalSection(&dt.cs);
    }
    close_doc();
    return 0;
}

/* ------------------------------------------------------------------ the UI thread's side */

/* WP-3.3: the window now exists: the answers that waited for it go to it, in the order they were made, and later ones follow at once. */
static void dt_set_notify(HWND notify)
{
    int i;
    EnterCriticalSection(&dt.cs);
    dt.notify = notify;
    for (i = 0; i < dt.nheld; i++) {
        if (!notify || !PostMessageW(notify, dt.held[i].msg, 0, (LPARAM)dt.held[i].p)) { InterlockedDecrement(&dt.pending); drop_msg(dt.held[i].msg, dt.held[i].p); }
    }
    dt.nheld = 0;
    LeaveCriticalSection(&dt.cs);
    if (notify) watch_on();
    SetEvent(dt.ev);                                         /* the thread has held back every job but the open: let it look again */
}

/* dt_start(NULL) starts the thread before the window exists (a launch with a file: the file is read and parsed while the window is made); dt_start(frame) is the call that gives it
 * the window, and is the whole start when nothing was started before. */
void dt_start(HWND notify)
{
    if (dt.started) { if (notify) dt_set_notify(notify); return; }
    dt.notify = notify;
    InitializeCriticalSection(&dt.cs);
    dt.ev = CreateEventW(NULL, FALSE, FALSE, NULL);
    dt.cookie = mk_render_cookie_new();
    dt.quiet_ms = QUIET_MS;
    dt.started = 1;
    dt.thread = CreateThread(NULL, 0, dt_main, NULL, 0, NULL);
}

/* The end of the program. 1: the thread is still in the engine (one step that cannot be stopped) and everything it uses is left alone: the caller ends the process at once, without any
 * teardown. (Before 1.0.3 the cookie and the lock were freed under it.) A file that is being written is waited for, however long that takes. */
int dt_stop(int wait_ms)
{
    DWORD gone = WAIT_OBJECT_0;
    if (!dt.started) return 0;
    EnterCriticalSection(&dt.cs);
    dt.quit = 1;
    stop_run(WHY_GONE);
    LeaveCriticalSection(&dt.cs);
    SetEvent(dt.ev);
    if (dt.thread) {
        gone = WaitForSingleObject(dt.thread, (DWORD)wait_ms);
        while (gone == WAIT_TIMEOUT && (mk_saving() || dt.writing == 2)) gone = WaitForSingleObject(dt.thread, 100);
    }
    if (gone == WAIT_TIMEOUT) {
        Job left[MAX_JOBS];
        int i, n;
        EnterCriticalSection(&dt.cs);
        n = dt.njobs;
        memcpy(left, dt.jobs, (size_t)n * sizeof left[0]);
        dt.njobs = 0;
        LeaveCriticalSection(&dt.cs);
        for (i = 0; i < n; i++) left[i].fn(NULL, left[i].arg);       /* among them: the recovery copy of a document whose changes were given up is to go */
        return 1;
    }
    if (dt.thread) CloseHandle(dt.thread);
    dt.thread = NULL;
    mk_render_cookie_free(dt.cookie);
    dt.cookie = NULL;
    CloseHandle(dt.ev);
    DeleteCriticalSection(&dt.cs);
    dt.started = 0;
    return 0;
}

/* ------------------------------------------------------------------ 1.0.3: the watch (UI thread, WM_TIMER T_DTW of the window) */

static int g_watch, g_told_page = -1;
static unsigned g_told_doc;

static void watch_on(void)
{
    if (g_watch || !dt.notify || GetWindowThreadProcessId(dt.notify, NULL) != GetCurrentThreadId()) return;
    g_watch = SetTimer(dt.notify, T_DTW, 200, NULL) != 0;
}

void dt_watch_forget(void) { g_told_page = -1; }             /* 1.1: the window does not say it any more: a page that is slow again is told again */

/* DT_STUCK: the engine does not come back and a document is waiting to be opened. DT_SLOW: a page that the person looks at has been in the making for a while (said once for each page). */
int dt_watch(void)
{
    double now = app_ms(), ran;
    int i, visible = 0, waiting, stuck = 0, slow = 0, urgent, quiet = 0;
    EnterCriticalSection(&dt.cs);
    ran = now - dt.run_t0;
    for (i = 0; i < dt.nwant; i++) if (dt.want[i].prio == 0) visible = 1;
    waiting = visible || dt.njobs > 0 || dt.noq > 0;
    urgent = dt.noq > 0;
    for (i = 0; i < dt.njobs; i++) if (dt.jobs[i].quiet) quiet = 1; else urgent = 1;
    if (dt.run && run_is_background()) {
        if (ran > LIMIT_MS) stop_run(WHY_LIMIT);
        else if (ran > YIELD_MS && dt.yields < YIELDS && (waiting || dt.ntq > 0 || dt.find_active)) stop_run(WHY_YIELD);
    } else if (dt.run == J_TEXT || dt.run == J_FIND) {
        if (ran > LIMIT_READ_MS) stop_run(WHY_LIMIT);
        else if (ran > YIELD_MS && (waiting || (dt.run == J_FIND && dt.ntq > 0))) stop_run(WHY_YIELD);
    } else if (dt.run == J_RENDER || dt.run == J_WARM) {     /* a page on the screen: an edit or a save does not wait for it for ever */
        if (dt.stop_why) ;
        else if (urgent && ran > YIELD_PAGE_MS) stop_run(WHY_YIELD);
        else if (quiet && ran > dt.quiet_ms) { stop_run(WHY_YIELD); dt.quiet_ms = dt.quiet_ms * 2 < QUIET_MAX_MS ? dt.quiet_ms * 2 : QUIET_MAX_MS; }
    } else if ((dt.run == J_USER || dt.run == J_SCAN) && dt.step_t0 > 0 && now - dt.step_t0 > (waiting ? YIELD_PAGE_MS : LIMIT_STEP_MS)) stop_run(WHY_LIMIT);      /* one page of a job that reads (dt_job_reads) */
    if (dt.run && dt.has_open) {
        if (dt.run_read) stuck = dt.stop_why && now - dt.stop_t0 > LEAVE_MS;
        else stuck = now - dt.wait_t0 > (dt.writing ? LEAVE_WRITE_MS : LEAVE_EDIT_MS) && !mk_saving() && dt.writing != 2;
    }
    if ((dt.run == J_WARM || (dt.run == J_RENDER && !dt.cur.thumb && dt.cur.prio == 0)) && !dt.has_open && !dt.has_close && ran > SLOW_MS && (dt.run_page != g_told_page || dt.doc_shared != g_told_doc)) {
        slow = 1;
        g_told_page = dt.run_page; g_told_doc = dt.doc_shared;
    }
    LeaveCriticalSection(&dt.cs);
    if (!dt_busy() && g_watch) { KillTimer(dt.notify, T_DTW); g_watch = 0; }
    return stuck ? DT_STUCK : slow ? DT_SLOW : 0;
}

static void dt_open_ex(const char *path_utf8, unsigned doc, int recover, const char *rdir)
{
    EnterCriticalSection(&dt.cs);
    snprintf(dt.open_path, sizeof dt.open_path, "%s", path_utf8);
    dt.open_recover = recover;                             /* WP-2.8: read by the doc thread together with the request, under the same lock */
    snprintf(dt.open_rdir, sizeof dt.open_rdir, "%s", rdir ? rdir : "");
    dt.open_doc = doc;
    dt.has_open = 1;
    dt.has_close = 0;                                      /* 1.1: a close that is still waiting is done by the open itself; carried out after it, it closed the new document (a blank window until the program was started again) */
    dt.doc_shared = doc;
    dt.nwant = dt.ntwant = dt.ntq = 0;
    oq_clear();
    dt.box_pending = dt.outline_pending = dt.labels_pending = dt.find_active = dt.docinfo_pending = dt.scan_pending = 0;
    dt.wait_t0 = app_ms();
    stop_run(WHY_GONE);                                    /* whatever is being read of the old document is not needed any more */
    LeaveCriticalSection(&dt.cs);
    SetEvent(dt.ev);
    watch_on();
}

void dt_open(const char *path_utf8, unsigned doc) { dt_open_ex(path_utf8, doc, 0, NULL); }
void dt_open_recovered(const char *path_utf8, unsigned doc, const char *recovery_dir_utf8) { dt_open_ex(path_utf8, doc, 1, recovery_dir_utf8); }

void dt_close(unsigned doc)
{
    EnterCriticalSection(&dt.cs);
    dt.open_doc = doc;
    dt.has_close = 1;
    dt.doc_shared = doc;
    dt.nwant = dt.ntwant = dt.ntq = 0;
    oq_clear();
    dt.box_pending = dt.outline_pending = dt.labels_pending = dt.find_active = dt.docinfo_pending = dt.scan_pending = 0;
    stop_run(WHY_GONE);
    LeaveCriticalSection(&dt.cs);
    SetEvent(dt.ev);
    watch_on();
}

void dt_want_text(int page, unsigned doc)
{
    int i;
    EnterCriticalSection(&dt.cs);
    if (doc == dt.doc_shared) {
        if (dt.tq_doc != doc) { dt.ntq = 0; dt.tq_doc = doc; }
        for (i = 0; i < dt.ntq; i++) if (dt.tq[i] == page) break;
        if (i == dt.ntq && dt.ntq < MAX_TEXTQ) dt.tq[dt.ntq++] = page;
    }
    LeaveCriticalSection(&dt.cs);
    SetEvent(dt.ev);
    watch_on();
}

void dt_find_start(unsigned find, const char *needle_utf8, int flags, int start_page, unsigned doc)
{
    EnterCriticalSection(&dt.cs);
    snprintf(dt.needle, sizeof dt.needle, "%s", needle_utf8 ? needle_utf8 : "");
    dt.find_id = find;
    dt.find_doc = doc;
    dt.find_flags = flags | FIND_FLAGS;
    dt.find_start = start_page < 0 ? 0 : start_page;
    dt.find_next = dt.find_total_hits = 0;
    dt.find_active = dt.needle[0] != 0 && doc == dt.doc_shared;
    LeaveCriticalSection(&dt.cs);
    SetEvent(dt.ev);
    watch_on();
}

void dt_find_cancel(void)
{
    EnterCriticalSection(&dt.cs);
    dt.find_id = 0;                                        /* a page in flight is dropped when it finishes (ids of the UI start at 1) */
    dt.find_active = 0;
    LeaveCriticalSection(&dt.cs);
}

void dt_set_thumbs(const dt_item *items, int n, unsigned doc)
{
    int i, k = 0, keep = 0;
    EnterCriticalSection(&dt.cs);
    if (doc != dt.doc_shared) n = 0;
    for (i = 0; i < n && k < MAX_THUMB; i++) {
        if (dt.run == J_RENDER && dt.cur.thumb && !dt.stop_why && same_item(&dt.cur, &items[i])) { keep = 1; continue; }      /* being rendered now */
        dt.twant[k] = items[i];
        dt.twant[k++].thumb = 1;
    }
    dt.ntwant = k;
    if (dt.run == J_RENDER && dt.cur.thumb && !keep && k > 0) stop_run(WHY_GONE);
    LeaveCriticalSection(&dt.cs);
    if (k) { SetEvent(dt.ev); watch_on(); }
}

static int same_item(const dt_item *a, const dt_item *b)
{
    return a->doc == b->doc && a->page == b->page && a->scale == b->scale && a->px0 == b->px0 && a->py0 == b->py0 && a->px1 == b->px1 &&
           a->py1 == b->py1;
}

void dt_set_wanted(const dt_item *items, int n, unsigned doc)
{
    int i, k = 0, keep_running = 0, same_page = 0;
    EnterCriticalSection(&dt.cs);
    if (doc != dt.doc_shared) n = 0;
    for (i = 0; i < n && k < MAX_WANT; i++) {
        if (items[i].page == dt.run_page) same_page = 1;
        if (dt.run == J_RENDER && !dt.cur.thumb && !dt.stop_why && same_item(&dt.cur, &items[i])) { keep_running = 1; dt.cur.prio = items[i].prio; continue; }   /* already being rendered */
        dt.want[k++] = items[i];
    }
    dt.nwant = k;
    if (dt.run == J_RENDER && !dt.cur.thumb) {
        dt.cur_stale = !keep_running;
        if (!keep_running && !(dt.run_list && same_page)) stop_run(WHY_GONE);      /* stale: stop it at the next device call. The list of a page that is still wanted is finished: every scale is drawn from it */
    } else if (dt.run == J_WARM && k > 0 && !same_page) stop_run(WHY_GONE);      /* 1.0.3: the person went on to another page */
    LeaveCriticalSection(&dt.cs);
    if (k) { SetEvent(dt.ev); watch_on(); }
}

int dt_busy(void)
{
    int b;
    EnterCriticalSection(&dt.cs);
    b = dt.has_open || dt.has_close || dt.run || dt.nwant > 0 || dt.box_pending || dt.ntq > 0 || dt.find_active || dt.outline_pending ||
        dt.labels_pending || dt.docinfo_pending || dt.scan_pending || dt.ntwant > 0 || dt.noq > 0 || dt.nowant > 0 || dt.njobs > 0;
    LeaveCriticalSection(&dt.cs);
    return b;
}

/* ------------------------------------------------------------------ WP-1.19: the organiser's side of the queue (UI thread) */

static void oq_push(const OJob *j)
{
    EnterCriticalSection(&dt.cs);
    if (dt.noq < MAX_OQ && j->doc == dt.doc_shared) dt.oq[dt.noq++] = *j;
    else { OJob d = *j; oq_free_job(&d); }
    LeaveCriticalSection(&dt.cs);
    SetEvent(dt.ev);
    watch_on();
}

void dt_org_attach(const char *path_utf8, unsigned doc, int tag)
{
    OJob j;
    memset(&j, 0, sizeof j);
    j.kind = 1; j.doc = doc; j.tag = tag;
    snprintf(j.path, sizeof j.path, "%s", path_utf8);
    oq_push(&j);
}

void dt_org_save(const mk_plan_entry *plan, int n, int flags, const char *target_utf8, int allow_overwrite, int keep_backup, unsigned doc, int tag)
{
    OJob j;
    memset(&j, 0, sizeof j);
    j.kind = 2; j.doc = doc; j.tag = tag; j.n = n; j.flags = flags; j.allow = allow_overwrite; j.backup = keep_backup;
    snprintf(j.path, sizeof j.path, "%s", target_utf8);
    j.plan = (mk_plan_entry *)malloc((size_t)(n > 0 ? n : 1) * sizeof *j.plan);
    if (j.plan) memcpy(j.plan, plan, (size_t)n * sizeof *j.plan);
    oq_push(&j);
}

void dt_org_extract(const mk_plan_entry *plan, int n, const char *target_utf8, unsigned doc, int tag)
{
    OJob j;
    memset(&j, 0, sizeof j);
    j.kind = 3; j.doc = doc; j.tag = tag; j.n = n;
    snprintf(j.path, sizeof j.path, "%s", target_utf8);
    j.plan = (mk_plan_entry *)malloc((size_t)(n > 0 ? n : 1) * sizeof *j.plan);
    if (j.plan) memcpy(j.plan, plan, (size_t)n * sizeof *j.plan);
    oq_push(&j);
}

void dt_org_detach(unsigned doc)
{
    OJob j;
    memset(&j, 0, sizeof j);
    j.kind = 4; j.doc = doc;
    oq_push(&j);
}

void dt_org_set_thumbs(const dt_oitem *items, int n, unsigned doc)
{
    int i, k = 0;
    EnterCriticalSection(&dt.cs);
    if (doc != dt.doc_shared) n = 0;
    if (n > dt.cap_owant) { dt_oitem *more = (dt_oitem *)realloc(dt.owant, (size_t)n * sizeof *more); if (more) { dt.owant = more; dt.cap_owant = n; } }
    for (i = 0; i < n && k < dt.cap_owant; i++) dt.owant[k++] = items[i];
    dt.nowant = k;
    LeaveCriticalSection(&dt.cs);
    if (k) { SetEvent(dt.ev); watch_on(); }
}

/* ------------------------------------------------------------------ statistics (B13, B14: render time inside the shell) */

static int cmp_d(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return (x > y) - (x < y); }

static double pct_of(double *v, int n, double p)
{
    int k;
    if (n <= 0) return 0;
    qsort(v, (size_t)n, sizeof *v, cmp_d);
    k = (int)ceil(p * n) - 1;                              /* nearest rank, as the CLI bench uses */
    if (k < 0) k = 0;
    if (k >= n) k = n - 1;
    return v[k];
}

void dt_stats_json(mk_json_out *j)
{
    static Samp snap[MAX_SAMP];
    static double a[MAX_SAMP], b[MAX_SAMP];
    int n, i, g, ngroups = 0;
    struct { int scale1000, whole, w, h; } grp[16];
    EnterCriticalSection(&dt.cs);
    n = dt.nsamp < MAX_SAMP ? dt.nsamp : MAX_SAMP;
    memcpy(snap, dt.samp, (size_t)n * sizeof snap[0]);
    mk_json_begin_object(j);
    mk_json_kint(j, "renders", dt.nsamp);
    mk_json_kint(j, "cancelled", dt.n_cancelled);
    mk_json_kint(j, "failed", dt.n_failed);
    mk_json_kint(j, "yielded", dt.n_yield);
    mk_json_kint(j, "given_up", dt.n_limit);
    mk_json_kint(j, "cut_off", dt.n_cut);
    LeaveCriticalSection(&dt.cs);
    mk_json_key(j, "by_scale");
    mk_json_begin_array(j);
    for (i = 0; i < n; i++) {
        int k, s1000 = (int)(snap[i].scale * 1000.0f + 0.5f);
        for (k = 0; k < ngroups; k++) if (grp[k].scale1000 == s1000 && grp[k].whole == snap[i].whole) break;
        if (k == ngroups && ngroups < 16) { grp[ngroups].scale1000 = s1000; grp[ngroups].whole = snap[i].whole; grp[ngroups].w = snap[i].w; grp[ngroups].h = snap[i].h; ngroups++; }
    }
    for (g = 0; g < ngroups; g++) {
        int m = 0;
        double lp[MAX_SAMP], mx = 0;
        for (i = 0; i < n; i++) {
            if ((int)(snap[i].scale * 1000.0f + 0.5f) != grp[g].scale1000 || snap[i].whole != grp[g].whole) continue;
            a[m] = snap[i].render_ms; b[m] = snap[i].list_ms + snap[i].render_ms; lp[m] = snap[i].list_ms;
            if (b[m] > mx) mx = b[m];
            m++;
        }
        mk_json_begin_object(j);
        mk_json_knum(j, "px_per_pt", grp[g].scale1000 / 1000.0);
        mk_json_kbool(j, "whole_page", grp[g].whole);
        mk_json_kint(j, "w", grp[g].w);
        mk_json_kint(j, "h", grp[g].h);
        mk_json_kint(j, "n", m);
        mk_json_knum(j, "render_p50_ms", pct_of(a, m, 0.50));
        mk_json_knum(j, "render_p95_ms", pct_of(a, m, 0.95));
        mk_json_knum(j, "total_p50_ms", pct_of(b, m, 0.50));
        mk_json_knum(j, "total_p95_ms", pct_of(b, m, 0.95));
        mk_json_knum(j, "total_max_ms", mx);
        mk_json_knum(j, "list_p50_ms", pct_of(lp, m, 0.50));
        mk_json_end_object(j);
    }
    mk_json_end_array(j);
    mk_json_end_object(j);
}
