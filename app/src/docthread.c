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
 * prefetch and before the sidebar's. Their results go to the frame like every other result and the frame hands them on to organiser.c. */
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

typedef struct { dt_job_fn fn; void *arg; } Job;

#define MAX_OQ     32
#define MAX_OTHUMB 96

typedef struct {                                 /* one queued organiser command */
    int             kind;                        /* 1 attach, 2 save, 3 extract, 4 detach */
    unsigned        doc;
    int             tag, n, flags, allow, backup;
    char            path[1040];
    mk_plan_entry  *plan;
    int            *pages;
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
    int                inflight, box_pending, cur_valid;     /* cur_valid: a bitmap render (not an open or a box chunk) is running */
    dt_item            cur;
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
    dt_oitem           owant[MAX_OTHUMB];                    /* WP-1.19: the organiser's thumbnails, a list of its own */
    int                nowant;
    int                docinfo_pending;                      /* WP-2.7: read the signatures and the fonts once the first page is on the screen (idle work, like the outline) */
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
    int                n_cancelled, n_failed;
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

static void post(UINT msg, void *p)
{
    HWND to;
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
    dt.warm_pending = o->ok;                                 /* WP-3.3: the list of page 1 is made while the window is still being made, or while the UI lays the view out */
    LeaveCriticalSection(&dt.cs);
    o->t_done = app_ms();
    post(WM_MK_OPENED, o);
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

static void do_render(const dt_item *it)
{
    void *dl;
    double t0 = app_ms(), t1, t2;
    mk_rect clip = {0, 0, 0, 0};
    unsigned char *px = NULL;
    int w = 0, h = 0;
    mk_status st;
    if (!dt.s || !dt.clone || it->page < 0 || it->page >= dt.npages) return;
    if (!it->thumb) MARK_ONCE("dt_render_begin");
    if (it->thumb) {                                        /* a sidebar thumbnail: its own short-lived display list */
        dl = NULL;
        if (mk_page_display_list(dt.s, it->page, &dl) != MK_OK) dl = NULL;
    } else dl = dl_get(it->page);
    t1 = app_ms();
    if (!it->thumb) MARK_ONCE("dt_list_done");
    if (!dl) { EnterCriticalSection(&dt.cs); dt.n_failed++; LeaveCriticalSection(&dt.cs); render_failed(it->page); return; }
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
    if (step == 0) { dt.find_t0 = app_ms(); dt.first_posted = 0; }
    if (mk_text_find_page(dt.s, page, needle, flags, &hits, &nh) != MK_OK) nh = 0;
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
            batch_post(done, fail);
        }
    } else if (step % 32 == 0) {                                 /* progress with no hits */
        dt_find *b = (dt_find *)calloc(1, sizeof *b);
        if (b) { b->doc = doc; b->find = id; b->pages = pages; b->scanned = step; b->ms = t_now - dt.find_t0; post(WM_MK_FIND, b); }
    }
}

static void do_outline(void)
{
    dt_outline *o = (dt_outline *)calloc(1, sizeof *o);
    if (!o) return;
    o->doc = dt.doc;
    if (mk_outline(dt.s, &o->items, &o->n) != MK_OK) { o->items = NULL; o->n = 0; }
    post(WM_MK_OUTLINE, o);
}

static void do_labels(void)
{
    dt_labels *m = (dt_labels *)calloc(1, sizeof *m);
    int i;
    if (!m) return;
    m->doc = dt.doc;
    if (mk_has_page_labels(dt.s)) {
        m->lab = (char *)calloc((size_t)dt.npages, 32);
        if (m->lab) {
            m->n = dt.npages;
            for (i = 0; i < dt.npages; i++) mk_page_label(dt.s, i, m->lab + 32 * i, 32);
        }
    }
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
    d->ms = app_ms() - t0;
    post(WM_MK_DOCINFO, d);
}

void dt_docinfo_start(unsigned doc)
{
    EnterCriticalSection(&dt.cs);
    if (doc == dt.doc_shared) { dt.docinfo_pending = 1; dt.docinfo_doc = doc; }
    LeaveCriticalSection(&dt.cs);
    SetEvent(dt.ev);
}

/* ------------------------------------------------------------------ WP-1.18: user jobs */

/* A job is a function of the doc thread with the session: an annotation edit, an undo, a save. It owns its argument and answers by
 * dt_post_to. When it says the document changed, the display lists are dropped so that the next render shows the edit. */
static void do_user_job(const Job *j)
{
    if (j->fn(dt.s, j->arg)) dl_clear();
}

void dt_job(dt_job_fn fn, void *arg)
{
    int ok;
    EnterCriticalSection(&dt.cs);
    ok = dt.njobs < MAX_JOBS;
    if (ok) { dt.jobs[dt.njobs].fn = fn; dt.jobs[dt.njobs].arg = arg; dt.njobs++; }
    LeaveCriticalSection(&dt.cs);
    if (ok) SetEvent(dt.ev);
    else fn(NULL, arg);                                     /* the queue is full: the job reports the failure itself (it frees its argument) */
}

unsigned dt_job_doc(void) { return dt.doc; }

int dt_post_to(HWND h, UINT msg, void *p)
{
    InterlockedIncrement(&dt.pending);
    if (!h || !PostMessageW(h, msg, 0, (LPARAM)p)) { InterlockedDecrement(&dt.pending); return 0; }
    return 1;
}

/* ------------------------------------------------------------------ WP-1.19: the organiser's jobs */

static void oq_free_job(OJob *j) { free(j->plan); free(j->pages); j->plan = NULL; j->pages = NULL; }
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
    if (!dt.s || j->doc != dt.doc) { snprintf(a->code, sizeof a->code, "STALE"); snprintf(a->msg, sizeof a->msg, "the document changed"); }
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
    r->doc = j->doc; r->kind = 0; r->tag = j->tag;
    snprintf(r->target, sizeof r->target, "%s", j->path);
    if (g_org_delay > 0) Sleep((DWORD)g_org_delay);
    if (!dt.s || j->doc != dt.doc) { snprintf(r->code, sizeof r->code, "STALE"); snprintf(r->msg, sizeof r->msg, "the document changed"); }
    else {
        int identity = j->n == mk_page_count(dt.s) && j->flags == MK_PAGES_BM_KEEP, i, applied;
        double t0 = app_ms(), t1;
        for (i = 0; i < j->n && identity; i++) if (j->plan[i].blank || j->plan[i].src != 0 || j->plan[i].page != i || j->plan[i].rotate != 0) identity = 0;
        st = mk_pages_apply(dt.s, j->plan, j->n, j->flags, NULL);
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
            o.verify = red_save_plan();                              /* WP-4.8 (C152 / R16): attach active redaction verifier plan */
            o.keep_backup = j->backup && !o.verify;
            mk_json_init(&vrep);
            wipe = rec_dt_before_save(dt.s, j->path);
            st = mk_save(dt.s, j->path, &o, o.verify ? &vrep : NULL, NULL);
            rec_dt_after_save(wipe, st == MK_OK, j->path);
            if (o.verify) red_save_done(j->doc, (int)st, mk_json_complete(&vrep) ? mk_json_cstr(&vrep) : "", j->path, st != MK_OK ? mk_last_error(dt.s) : "");
            mk_json_free(&vrep);
            r->save_ms = app_ms() - t1;
            if (st != MK_OK && applied) { if (mk_undo(dt.s) == MK_OK) r->undone = 1; }
        }
        if (st != MK_OK) split_error(mk_last_error(dt.s), r->code, sizeof r->code, r->msg, sizeof r->msg);
        r->ok = st == MK_OK;
        r->pages = mk_page_count(dt.s);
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
    if (!dt.s || j->doc != dt.doc) { snprintf(r->code, sizeof r->code, "STALE"); snprintf(r->msg, sizeof r->msg, "the document changed"); }
    else {
        mk_save_opts o;
        mk_status st;
        mk_save_opts_init(&o);
        o.keep_locked_copy = 0;                                  /* WP-2.4 (C27): a refused save leaves no .~mk<pid>.tmp behind */
        st = mk_pages_extract(dt.s, j->pages, j->n, j->path, &o);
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
    oq_free_job(j);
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
    if (mk_pages_source_display_list(dt.s, it->src, it->page, &dl) != MK_OK || !dl) { EnterCriticalSection(&dt.cs); dt.n_failed++; LeaveCriticalSection(&dt.cs); return; }
    mk_render_cookie_reset(dt.cookie);
    st = mk_render_list_ex(dt.clone, dl, sc, it->rot, clip, &w, &h, &px, dt.cookie);
    mk_display_list_free(dt.s, dl);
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

static DWORD WINAPI dt_main(LPVOID arg)
{
    (void)arg;
    MARK_ONCE("dt_thread_up");
    for (;;) {
        char path[1040], rdir[1040];
        unsigned doc = 0;
        int recover = 0;
        dt_item it;
        Job uj = {NULL, NULL};
                dt_oitem oit;
        OJob oj = {0};
        int job = 0;                                       /* 1 open, 2 render, 3 boxes, 4 text page, 5 find step, 6 outline, 7 labels, 8 close, 9 organiser command, 10 organiser thumbnail, 11 user job (WP-1.18), 12 document information (WP-2.7), 13 the list of page 1 (WP-3.3) */
        EnterCriticalSection(&dt.cs);
        if (dt.quit) { LeaveCriticalSection(&dt.cs); break; }
        if (dt.has_open) {
            snprintf(path, sizeof path, "%s", dt.open_path);
            snprintf(rdir, sizeof rdir, "%s", dt.open_rdir);
            recover = dt.open_recover;
            doc = dt.open_doc;
            dt.has_open = 0;
            dt.open_recover = 0;
            job = 1;
        } else if (!dt.notify) { if (dt.warm_pending) { dt.warm_pending = 0; job = 13; } }     /* WP-3.3: before the window exists only the open and the list of its first page run */
        else if (dt.has_close) { dt.has_close = 0; job = 8; }
        else if (dt.njobs > 0) { uj = dt.jobs[0]; memmove(dt.jobs, dt.jobs + 1, (size_t)(dt.njobs - 1) * sizeof dt.jobs[0]); dt.njobs--; job = 11; }
        else if (pick_render(&it, 0)) job = 2;
        else if (dt.warm_pending) { dt.warm_pending = 0; job = 13; }
        else if (dt.noq > 0) {                             /* WP-1.19: a user command of the organiser (class 2 of 4.2) */
            oj = dt.oq[0];
            memmove(dt.oq, dt.oq + 1, (size_t)(dt.noq - 1) * sizeof dt.oq[0]);
            dt.noq--;
            job = 9;
        }
        else if (dt.ntq > 0) job = 4;
        else if (dt.box_pending) job = 3;
        else if (dt.find_active) job = 5;
        else if (dt.outline_pending) { dt.outline_pending = 0; job = 6; }
        else if (dt.labels_pending) { dt.labels_pending = 0; job = 7; }
        else if (pick_render(&it, 1)) job = 2;
        else if (dt.docinfo_pending) { dt.docinfo_pending = 0; job = 12; }                 /* WP-2.7: only when no page is waiting; the thumbnails may wait for it */
        else if (pick_othumb(&oit)) job = 10;
        else if (pick_thumb(&it)) { it.thumb = 1; job = 2; }
        if (job) {
            dt.inflight = 1;
            if (job == 2) { dt.cur = it; dt.cur_valid = 1; mk_render_cookie_reset(dt.cookie); }
        }
        LeaveCriticalSection(&dt.cs);
        if (!job) { WaitForSingleObject(dt.ev, INFINITE); continue; }
        if (job == 1) do_open(path, doc, recover, rdir);
        else if (job == 13) do_warm();
        else if (job == 2) do_render(&it);
        else if (job == 3) do_boxes();
        else if (job == 4) do_text();
        else if (job == 5) do_find_step();
        else if (job == 6) do_outline();
        else if (job == 7) do_labels();
        else if (job == 9) do_org_job(&oj);
        else if (job == 10) do_org_thumb(&oit);
        else if (job == 11) do_user_job(&uj);
        else if (job == 12) { if (dt.docinfo_doc == dt.doc) do_docinfo(); }
        else close_doc();
        if (job == 11 || job == 9) rec_dt_after_job(dt.s);   /* WP-2.8: a saved or fully undone document has no recovery file any more */
        EnterCriticalSection(&dt.cs);
        dt.inflight = dt.cur_valid = 0;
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
    dt.started = 1;
    dt.thread = CreateThread(NULL, 0, dt_main, NULL, 0, NULL);
}

void dt_stop(void)
{
    if (!dt.started) return;
    EnterCriticalSection(&dt.cs);
    dt.quit = 1;
    mk_render_cookie_abort(dt.cookie);
    LeaveCriticalSection(&dt.cs);
    SetEvent(dt.ev);
    if (dt.thread) { WaitForSingleObject(dt.thread, 5000); CloseHandle(dt.thread); }
    dt.thread = NULL;
    mk_render_cookie_free(dt.cookie);
    dt.cookie = NULL;
    CloseHandle(dt.ev);
    DeleteCriticalSection(&dt.cs);
    dt.started = 0;
}

static void dt_open_ex(const char *path_utf8, unsigned doc, int recover, const char *rdir)
{
    EnterCriticalSection(&dt.cs);
    snprintf(dt.open_path, sizeof dt.open_path, "%s", path_utf8);
    dt.open_recover = recover;                             /* WP-2.8: read by the doc thread together with the request, under the same lock */
    snprintf(dt.open_rdir, sizeof dt.open_rdir, "%s", rdir ? rdir : "");
    dt.open_doc = doc;
    dt.has_open = 1;
    dt.doc_shared = doc;
    dt.nwant = dt.ntwant = dt.ntq = 0;
    oq_clear();
    dt.box_pending = dt.outline_pending = dt.labels_pending = dt.find_active = dt.docinfo_pending = 0;
    if (dt.cur_valid) mk_render_cookie_abort(dt.cookie);   /* the old document's render: not needed any more */
    LeaveCriticalSection(&dt.cs);
    SetEvent(dt.ev);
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
    dt.box_pending = dt.outline_pending = dt.labels_pending = dt.find_active = dt.docinfo_pending = 0;
    if (dt.cur_valid) mk_render_cookie_abort(dt.cookie);
    LeaveCriticalSection(&dt.cs);
    SetEvent(dt.ev);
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
    int i, k = 0;
    EnterCriticalSection(&dt.cs);
    if (doc != dt.doc_shared) n = 0;
    for (i = 0; i < n && k < MAX_THUMB; i++) {
        if (dt.cur_valid && dt.cur.thumb && same_item(&dt.cur, &items[i])) continue;      /* being rendered now */
        dt.twant[k] = items[i];
        dt.twant[k++].thumb = 1;
    }
    dt.ntwant = k;
    LeaveCriticalSection(&dt.cs);
    if (k) SetEvent(dt.ev);
}

static int same_item(const dt_item *a, const dt_item *b)
{
    return a->doc == b->doc && a->page == b->page && a->scale == b->scale && a->px0 == b->px0 && a->py0 == b->py0 && a->px1 == b->px1 &&
           a->py1 == b->py1;
}

void dt_set_wanted(const dt_item *items, int n, unsigned doc)
{
    int i, k = 0, keep_running = 0;
    EnterCriticalSection(&dt.cs);
    if (doc != dt.doc_shared) n = 0;
    for (i = 0; i < n && k < MAX_WANT; i++) {
        if (dt.cur_valid && !dt.cur.thumb && same_item(&dt.cur, &items[i])) { keep_running = 1; continue; }   /* already being rendered */
        dt.want[k++] = items[i];
    }
    dt.nwant = k;
    if (dt.cur_valid && !dt.cur.thumb && !keep_running) mk_render_cookie_abort(dt.cookie);   /* stale: stop it at the next device call */
    LeaveCriticalSection(&dt.cs);
    if (k) SetEvent(dt.ev);
}

int dt_busy(void)
{
    int b;
    EnterCriticalSection(&dt.cs);
    b = dt.has_open || dt.has_close || dt.inflight || dt.nwant > 0 || dt.box_pending || dt.ntq > 0 || dt.find_active || dt.outline_pending ||
        dt.labels_pending || dt.docinfo_pending || dt.ntwant > 0 || dt.noq > 0 || dt.nowant > 0 || dt.njobs > 0;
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

void dt_org_extract(const int *pages0, int n, const char *target_utf8, unsigned doc, int tag)
{
    OJob j;
    memset(&j, 0, sizeof j);
    j.kind = 3; j.doc = doc; j.tag = tag; j.n = n;
    snprintf(j.path, sizeof j.path, "%s", target_utf8);
    j.pages = (int *)malloc((size_t)(n > 0 ? n : 1) * sizeof(int));
    if (j.pages) memcpy(j.pages, pages0, (size_t)n * sizeof(int));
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
    for (i = 0; i < n && k < MAX_OTHUMB; i++) dt.owant[k++] = items[i];
    dt.nowant = k;
    LeaveCriticalSection(&dt.cs);
    if (k) SetEvent(dt.ev);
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
