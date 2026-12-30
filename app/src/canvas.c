/* canvas.c: the page column (design 6.2): continuous, centred, 8 px gaps, background #808080; wheel scrolls, Ctrl+wheel zooms
 * about the pointer; presets fit width, fit page, 100 %. The UI thread only blits from the bitmap cache (cache.c); what is
 * missing is asked of the doc thread (docthread.c) with the visible pages first, then a prefetch, and a stretched older bitmap
 * stands in while the right one renders (design 4.3). Painting is GDI into a back buffer, then one BitBlt (decision 0003: the
 * bench reads this window's own DC). Above 200 % a page is 1024 x 1024 px tiles (design 4.3). */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "annot_ui.h"
#include "red_ui.h"
#include "history.h"

#include <imm.h>

#define TILE      1024
#define PREFETCH  2
#define STALE_RANK 1000000000000LL      /* evict_rank: more than any distance in a document */
#define MAX_ITEMS 96
#define CANVAS_CLASS L"MEOK_CANVAS"
#define LABEL_W 32                      /* wide characters kept of a page label, the last one 0: dt_labels gives 32 bytes of UTF-8 (1.1: with 16 a long label ran into the next one) */

typedef struct { int page; float off_y_pt, dx_pt; int px, py; } Anchor;

static struct {
    HWND   hwnd;
    int    dpi, cw, ch, pad;
    unsigned doc;
    int    state;                      /* 0 nothing, 1 opening, 2 ready, 3 failed */
    int    npages;
    float *pw, *ph;
    unsigned char *known;
    int    nknown;
    int    mode;
    float  pct, scale;                 /* effective zoom percent (100 % = 96 dpi on a 96 dpi screen) and pixels per point */
    int   *ytop, *wpx, *hpx;
    int    total_h, max_w;
    int    sx, sy;
    int    cur_page, page_override;
    HDC    mdc;
    HBITMAP mbmp, mold;
    int    mw, mh;
    int    dirty, hbar, in_sb, first_blit_page0;
    unsigned info_doc;
    int    pan;
    POINT  pan_pt;
    wchar_t *lab;                      /* page labels, LABEL_W wide characters each, NULL when the document has none */
    int    nlab;
    int    wheel_lines, wheel_acc;
    HFONT  font, font_big;
    HBRUSH bg, white;
    wchar_t msg[400];
    unsigned long n_requests, n_items_requested, n_wm_paint;
    double t_input;                    /* app_ms() of the last key or wheel message not yet painted, 0 = none */
    double ktp[2048];                  /* input to painted frame, ms (the bench log reports it: how long after a key the window shows it) */
    int    n_ktp;
    int    hold_paint;                 /* WP-3.3: canvas_hold_paint: a layout does not paint at once (the frame's DPI handler) */
} cv;
/* C105 (WP-3.2): zero-initialised, so the state is in .bss and not 'in the file'; its non-zero start values are set by canvas_init_state(), the first thing mk_app_main_utf8 does. */
void canvas_init_state(void) { cv.page_override = -1; cv.mode = ZM_FIT_PAGE; cv.pct = 100.0f; cv.scale = 1.0f; cv.wheel_lines = 3; }

static int col_w(void) { int w = cv.max_w + 2 * cv.pad; return w > cv.cw ? w : cv.cw; }
static int page_x(int p) { return (col_w() - cv.wpx[p]) / 2 - cv.sx; }
static int px_ext(float pt, float scale) { int v = (int)ceilf(pt * scale - 0.001f); return v < 1 ? 1 : v; }
static int imax(int a, int b) { return a > b ? a : b; }
static int imin(int a, int b) { return a < b ? a : b; }

HWND canvas_hwnd(void) { return cv.hwnd; }
int  canvas_page(void) { return cv.cur_page + 1; }
int  canvas_pages(void) { return cv.npages; }
float canvas_zoom_pct(void) { return cv.pct; }
int  canvas_zoom_mode(void) { return cv.mode; }
int  canvas_state(void) { return cv.state; }
const wchar_t *canvas_message(void) { return cv.state == 3 ? cv.msg : L""; }       /* WP-1.20: the sentence of the error screen */
int  canvas_dirty(void) { return cv.dirty; }
void canvas_set_override_mods(int mods) { app_set_mods_override(mods); }

/* ------------------------------------------------------------------ layout */

static void make_fonts(void)
{
    NONCLIENTMETRICSW ncm;
    LOGFONTW lf;
    if (cv.font) DeleteObject(cv.font);
    if (cv.font_big) DeleteObject(cv.font_big);
    memset(&ncm, 0, sizeof ncm);
    ncm.cbSize = sizeof ncm;
    if (!SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof ncm, &ncm, 0, (UINT)cv.dpi)) memset(&ncm.lfMessageFont, 0, sizeof ncm.lfMessageFont);
    lf = ncm.lfMessageFont;
    cv.font = CreateFontIndirectW(&lf);
    lf.lfHeight = lf.lfHeight * 3 / 2;
    lf.lfWeight = FW_SEMIBOLD;
    cv.font_big = CreateFontIndirectW(&lf);
}

static void layout(void)
{
    float maxw = 1.0f, maxh = 1.0f, fw, fp;
    int i, y;
    cv.pad = MulDiv(8, cv.dpi, 96);
    for (i = 0; i < cv.npages; i++) { if (cv.pw[i] > maxw) maxw = cv.pw[i]; if (cv.ph[i] > maxh) maxh = cv.ph[i]; }
    fw = (float)imax(cv.cw - 2 * cv.pad, 16) / maxw;
    fp = (float)imax(cv.ch - 2 * cv.pad, 16) / maxh;
    if (fp > fw) fp = fw;
    if (cv.mode == ZM_FIT_WIDTH) cv.scale = fw;
    else if (cv.mode == ZM_FIT_PAGE) cv.scale = fp;
    else cv.scale = cv.pct / 100.0f * (float)cv.dpi / 72.0f;
    if (cv.scale < 0.05f) cv.scale = 0.05f;
    if (cv.scale > 48.0f) cv.scale = 48.0f;
    cv.pct = cv.scale * 72.0f / (float)cv.dpi * 100.0f;
    y = cv.pad;
    cv.max_w = 0;
    for (i = 0; i < cv.npages; i++) {
        cv.wpx[i] = px_ext(cv.pw[i], cv.scale);
        cv.hpx[i] = px_ext(cv.ph[i], cv.scale);
        cv.ytop[i] = y;
        y += cv.hpx[i] + cv.pad;
        if (cv.wpx[i] > cv.max_w) cv.max_w = cv.wpx[i];
    }
    cv.total_h = y;
}

static int page_at_y(int y)                          /* the last page whose top is at or above y */
{
    int lo = 0, hi = cv.npages - 1;
    while (lo < hi) {
        int mid = (lo + hi + 1) / 2;
        if (cv.ytop[mid] <= y) lo = mid; else hi = mid - 1;
    }
    return lo;
}

static void clamp_scroll(void)
{
    int max_sy = imax(0, cv.total_h - cv.ch), max_sx = imax(0, col_w() - cv.cw);
    if (cv.sy > max_sy) cv.sy = max_sy;
    if (cv.sy < 0) cv.sy = 0;
    if (cv.sx > max_sx) cv.sx = max_sx;
    if (cv.sx < 0) cv.sx = 0;
}

static Anchor anchor_at(int px, int py)
{
    Anchor a;
    int docy = cv.sy + py, p;
    memset(&a, 0, sizeof a);
    a.px = px;
    a.py = py;
    if (cv.npages < 1) return a;
    p = page_at_y(docy);
    a.page = p;
    a.off_y_pt = (float)(docy - cv.ytop[p]) / cv.scale;
    a.dx_pt = ((float)px - ((float)col_w() / 2.0f - (float)cv.sx)) / cv.scale;
    return a;
}

static void anchor_apply(const Anchor *a)
{
    if (cv.npages < 1) return;
    cv.sy = cv.ytop[a->page] + (int)lroundf(a->off_y_pt * cv.scale) - a->py;
    cv.sx = (int)lroundf((float)col_w() / 2.0f - ((float)a->px - a->dx_pt * cv.scale));
    clamp_scroll();
}

static void visible_range(int *p0, int *p1)
{
    int a = page_at_y(cv.sy), b = page_at_y(cv.sy + cv.ch - 1);
    if (cv.ytop[a] + cv.hpx[a] <= cv.sy && a < b) a++;
    *p0 = a;
    *p1 = b;
}

static void update_cur_page(void)
{
    int p0, p1, p, best = 0, best_h = -1;
    if (cv.state != 2 || cv.npages < 1) { cv.cur_page = 0; return; }
    visible_range(&p0, &p1);
    for (p = p0; p <= p1; p++) {
        int vh = imin(cv.ytop[p] + cv.hpx[p], cv.sy + cv.ch) - imax(cv.ytop[p], cv.sy);
        if (vh > best_h) { best_h = vh; best = p; }
    }
    if (cv.page_override >= p0 && cv.page_override <= p1) best = cv.page_override;
    cv.cur_page = best;
}

/* ------------------------------------------------------------------ asking the doc thread */

static dt_item make_item(int p, int tiled, int tx, int ty, int prio)
{
    dt_item it;
    memset(&it, 0, sizeof it);
    it.doc = cv.doc;
    it.page = p;
    it.scale = cv.scale;
    it.prio = prio;
    if (!tiled) { it.whole = 1; it.px1 = cv.wpx[p]; it.py1 = cv.hpx[p]; }
    else {
        it.px0 = tx * TILE; it.py0 = ty * TILE;
        it.px1 = imin(cv.wpx[p], it.px0 + TILE); it.py1 = imin(cv.hpx[p], it.py0 + TILE);
    }
    return it;
}

/* A page is drawn in tiles above 200 %, and (1.0.3) when its bitmap alone is too much for the cache: a large plan took 500 MB for one picture and stayed white above 1 GB. */
static int page_tiled(int p) { return cv.pct > 200.5f || (size_t)cv.wpx[p] * (size_t)cv.hpx[p] * 4 > cache_budget() * 8 / 10; }

static int g_centre;
static int cmp_dist(const void *a, const void *b)
{
    const dt_item *x = (const dt_item *)a, *y = (const dt_item *)b;
    int dx, dy;
    if (x->prio != y->prio) return x->prio - y->prio;
    dx = abs(x->page - g_centre) * 2 + (x->page < g_centre);
    dy = abs(y->page - g_centre) * 2 + (y->page < g_centre);
    return dx - dy;
}

static void request(void)
{
    dt_item items[MAX_ITEMS];
    int n = 0, p, p0, p1;
    size_t set_bytes = 0;
    if (cv.state != 2 || cv.npages < 1 || cv.cw < 1 || cv.ch < 1) return;
    visible_range(&p0, &p1);
    for (p = imax(0, p0 - PREFETCH); p <= imin(cv.npages - 1, p1 + PREFETCH) && n < MAX_ITEMS; p++) {
        int py = cv.ytop[p] - cv.sy, px = page_x(p);
        int vis = p >= p0 && p <= p1;
        if (!page_tiled(p)) {
            dt_item it = make_item(p, 0, 0, 0, vis ? 0 : 1);
            size_t bytes = (size_t)cv.wpx[p] * (size_t)cv.hpx[p] * 4;
            int have = cache_get(&it) != NULL;
            /* the visible pages and the prefetch together must fit in 80 % of the cache (what is cached further away is evicted for them) */
            if (!vis && (set_bytes + bytes > cache_budget() * 8 / 10 || bytes > cache_budget() / 4)) continue;
            set_bytes += bytes;
            if (have) continue;
            items[n++] = it;
        } else {
            int vx0 = imax(0, -px), vx1 = imin(cv.wpx[p], cv.cw - px), vy0 = imax(0, -py), vy1 = imin(cv.hpx[p], cv.ch - py);
            int ex0 = imax(0, -px - TILE), ex1 = imin(cv.wpx[p], cv.cw - px + TILE), ey0 = imax(0, -py - TILE), ey1 = imin(cv.hpx[p], cv.ch - py + TILE);
            int tx, ty;
            if (ex1 <= ex0 || ey1 <= ey0) continue;                 /* not even in the margin */
            for (ty = ey0 / TILE; ty <= (ey1 - 1) / TILE; ty++)
                for (tx = ex0 / TILE; tx <= (ex1 - 1) / TILE && n < MAX_ITEMS; tx++) {
                    int inside = vx1 > vx0 && vy1 > vy0 && tx * TILE < vx1 && (tx + 1) * TILE > vx0 && ty * TILE < vy1 && (ty + 1) * TILE > vy0;
                    dt_item it = make_item(p, 1, tx, ty, inside ? 0 : 1);
                    if (!cache_get(&it)) items[n++] = it;
                }
        }
    }
    g_centre = cv.cur_page;
    qsort(items, (size_t)n, sizeof items[0], cmp_dist);
    cv.n_requests++;
    cv.n_items_requested += (unsigned long)n;
    dt_set_wanted(items, n, cv.doc);
}

/* WP-3.5 (C46): a bitmap stays through a save when the window shows it: the page is on the screen and, above 200 %, the tile meets the view. Every other bitmap is freed before the save
 * (a save of a large scan peaked at 252 MiB with 91 MiB of them in the cache). Nothing is asked of the doc thread: the pictures that the window needs after the save are asked for
 * by the next request() as for any scroll, and the visible page, which stays, is on the screen all along (the save reloads the session and marks nothing dirty by itself). */
typedef struct { int p0, p1; } keep_view;

static int keep_for_save(const cache_entry *e, void *user)
{
    const keep_view *k = (const keep_view *)user;
    int p = e->key.page;
    if (p < k->p0 || p > k->p1) return 0;
    if (!e->key.whole) {
        int px = page_x(p), py = cv.ytop[p] - cv.sy;
        if (px + e->key.px1 <= 0 || px + e->key.px0 >= cv.cw || py + e->key.py1 <= 0 || py + e->key.py0 >= cv.ch) return 0;
    }
    return 1;
}

/* The order in which the cache gives bitmaps away (cache_trim): by their distance from the view, those of another zoom before all others. Pages drawn whole stay as far as they are fetched ahead.
 * 1.1: tiles stay as far as request() asks for them and one screen further, so that a scroll by one screen and back draws nothing twice. Every tile of the pages around the view used to stay:
 * at 800 % that was 570 MB for five pages of A4. */
static long long evict_rank(const cache_entry *e, void *user)
{
    const keep_view *k = (const keep_view *)user;
    int p = e->key.page, stale = e->key.scale != cv.scale;
    float f = stale ? cv.scale / e->key.scale : 1.0f;
    long long x0, y0, x1, y1, dx, dy;
    if (p < 0 || p >= cv.npages) return 2 * STALE_RANK;
    x0 = page_x(p) + (long long)((float)e->key.px0 * f); x1 = page_x(p) + (long long)((float)e->key.px1 * f);
    y0 = (long long)cv.ytop[p] - cv.sy + (long long)((float)e->key.py0 * f); y1 = (long long)cv.ytop[p] - cv.sy + (long long)((float)e->key.py1 * f);
    dx = x0 > cv.cw ? x0 - cv.cw : x1 < 0 ? -x1 : 0;
    dy = y0 > cv.ch ? y0 - cv.ch : y1 < 0 ? -y1 : 0;
    if (stale) return STALE_RANK + dx + dy;
    if (e->key.whole ? p >= k->p0 - PREFETCH && p <= k->p1 + PREFETCH : dx < TILE && dy < TILE + cv.ch) return -1;
    return dx + dy;
}

static struct { int calls, before_n, kept_n; size_t before_bytes, kept_bytes; } g_rel;          /* what the last release did (dump-state: "save_release") */

void canvas_release_for_save(void)
{
    keep_view k;
    g_rel.calls++;
    g_rel.before_n = cache_count();
    g_rel.before_bytes = cache_bytes();
    if (cv.state != 2 || cv.npages < 1) cache_clear();
    else {
        visible_range(&k.p0, &k.p1);
        cache_retain(keep_for_save, &k);
    }
    g_rel.kept_n = cache_count();
    g_rel.kept_bytes = cache_bytes();
}

int canvas_missing_visible(void)
{
    int p, p0, p1, missing = 0;
    if (cv.state != 2 || cv.npages < 1) return 0;
    visible_range(&p0, &p1);
    for (p = p0; p <= p1; p++) {
        int py = cv.ytop[p] - cv.sy, px = page_x(p), tx, ty;
        if (!page_tiled(p)) { dt_item it = make_item(p, 0, 0, 0, 0); if (!cache_get(&it)) missing++; continue; }
        for (ty = imax(0, -py) / TILE; ty <= (imin(cv.hpx[p], cv.ch - py) - 1) / TILE; ty++)
            for (tx = imax(0, -px) / TILE; tx <= (imin(cv.wpx[p], cv.cw - px) - 1) / TILE; tx++) {
                dt_item it = make_item(p, 1, tx, ty, 0);
                if (!cache_get(&it)) missing++;
            }
    }
    return missing;
}

/* ------------------------------------------------------------------ scrollbars and view changes */

static void invalidate(void)
{
    cv.dirty = 1;
    if (cv.hwnd) InvalidateRect(cv.hwnd, NULL, FALSE);
}

/* Paint now instead of waiting for WM_PAINT. On a DWM-composed desktop a posted WM_PAINT is delivered late: measured here, a key
 * reached the handler, the handler took 1.5 ms and the paint then started 7.5 ms later (median, 100 keys), so the window showed
 * the new page after about 10 ms. Painting inside the handler removes that wait; the paint itself takes about 1 ms. */
static void invalidate_now(void)
{
    invalidate();
    if (cv.hwnd && !cv.hold_paint) UpdateWindow(cv.hwnd);
}

/* WP-3.3 (B17): while the frame handles a change of DPI the canvas is laid out three times (the window's new size, the layout, the new scale) and each ended in a paint at once, in the
 * handler, of a canvas whose bitmaps are all gone (design 6.8). With the paint held the canvas is only marked dirty and paints once, from WM_PAINT, when the handler has returned. */
void canvas_hold_paint(int on) { cv.hold_paint = on; if (!on) invalidate(); }

static void refresh_client(void)
{
    RECT rc;
    GetClientRect(cv.hwnd, &rc);
    cv.cw = rc.right;
    cv.ch = rc.bottom;
}

static void update_scrollbars(void)
{
    SCROLLINFO si;
    int need;
    if (!cv.hwnd) return;
    memset(&si, 0, sizeof si);
    si.cbSize = sizeof si;
    si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS | SIF_DISABLENOSCROLL;
    si.nMin = 0;
    si.nMax = imax(cv.total_h - 1, 0);
    si.nPage = (UINT)imax(cv.ch, 1);
    si.nPos = cv.sy;
    SetScrollInfo(cv.hwnd, SB_VERT, &si, TRUE);
    need = cv.state == 2 && cv.mode == ZM_FIXED && cv.max_w + 2 * cv.pad > cv.cw;
    if (need != cv.hbar) {                                   /* showing the bar shrinks the client: lay out again once */
        Anchor a;
        cv.hbar = need;
        cv.in_sb = 1;
        ShowScrollBar(cv.hwnd, SB_HORZ, need);
        cv.in_sb = 0;
        a = anchor_at(cv.cw / 2, 0);
        refresh_client();
        layout();
        anchor_apply(&a);
    }
    if (cv.hbar) {
        memset(&si, 0, sizeof si);
        si.cbSize = sizeof si;
        si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
        si.nMin = 0;
        si.nMax = imax(col_w() - 1, 0);
        si.nPage = (UINT)imax(cv.cw, 1);
        si.nPos = cv.sx;
        SetScrollInfo(cv.hwnd, SB_HORZ, &si, TRUE);
    }
}

static void after_view_change(void)
{
    update_scrollbars();
    update_cur_page();
    request();
    invalidate_now();
    frame_status_changed();
}

void canvas_scroll_by(int dx, int dy)
{
    if (cv.state != 2) return;
    cv.sx += dx;
    cv.sy += dy;
    cv.page_override = -1;
    clamp_scroll();
    after_view_change();
}

void canvas_goto_page(int page1)
{
    int p = page1 - 1;
    if (cv.state != 2 || cv.npages < 1) return;
    if (p < 0) p = 0;
    if (p >= cv.npages) p = cv.npages - 1;
    cv.sy = cv.ytop[p] - cv.pad;
    cv.page_override = p;
    clamp_scroll();
    after_view_change();
}

void canvas_page_step(int dir) { canvas_goto_page(cv.cur_page + 1 + dir); }

/* WP-1.15: the position history.tsv keeps. The page at the top of the view, and how far below that page's own "go to" position the
 * view is, in points (independent of the zoom, so it can be restored at another one). */
int canvas_view_pos(int *page1, float *off_pt)
{
    int p;
    if (cv.state != 2 || cv.npages < 1 || cv.scale <= 0.0f) return 0;
    p = page_at_y(cv.sy + cv.pad);
    *page1 = p + 1;
    *off_pt = (float)(cv.sy - (cv.ytop[p] - cv.pad)) / cv.scale;
    if (*off_pt < 0.0f) *off_pt = 0.0f;
    return 1;
}

void canvas_view_set(int page1, float off_pt)
{
    int p = page1 - 1;
    if (cv.state != 2 || cv.npages < 1) return;
    if (p < 0) p = 0;
    if (p >= cv.npages) p = cv.npages - 1;
    cv.sy = cv.ytop[p] - cv.pad + (int)lroundf(off_pt * cv.scale);
    cv.page_override = off_pt > 0.5f ? -1 : p;
    clamp_scroll();
    after_view_change();
}

void canvas_set_zoom(int mode, float pct, int has_pointer, int px, int py)
{
    Anchor a;
    int keep_page;
    if (cv.state != 2) {                                     /* before the document: only remember the choice */
        cv.mode = mode;
        if (mode == ZM_FIXED) cv.pct = pct;
        return;
    }
    keep_page = cv.cur_page;
    a = has_pointer ? anchor_at(px, py) : anchor_at(cv.cw / 2, cv.ch / 2);
    cv.mode = mode;
    if (mode == ZM_FIXED) cv.pct = pct < 8.0f ? 8.0f : pct;
    if (mode != ZM_FIXED && cv.hbar) {                       /* fit modes never need the horizontal bar: hide it before sizing */
        cv.hbar = 0;
        cv.in_sb = 1;
        ShowScrollBar(cv.hwnd, SB_HORZ, FALSE);
        cv.in_sb = 0;
        refresh_client();
    }
    layout();
    if (mode == ZM_FIT_PAGE) { cv.sy = cv.ytop[keep_page] - cv.pad; cv.sx = 0; cv.page_override = keep_page; clamp_scroll(); }
    else { anchor_apply(&a); cv.page_override = -1; }
    after_view_change();
}

void canvas_zoom_step(int dir, int has_pointer, int px, int py)
{
    static const float k_steps[] = {8.33f, 12.5f, 18.0f, 25.0f, 33.33f, 50.0f, 70.0f, 100.0f, 125.0f, 150.0f, 200.0f, 300.0f, 400.0f, 600.0f,
                                    800.0f, 1200.0f, 1600.0f, 2400.0f, 3200.0f};
    int i, n = (int)(sizeof k_steps / sizeof k_steps[0]);
    float cur = cv.pct, to = cur;
    if (dir > 0) { for (i = 0; i < n; i++) if (k_steps[i] > cur * 1.002f) { to = k_steps[i]; break; } if (i == n) to = k_steps[n - 1]; }
    else { for (i = n - 1; i >= 0; i--) if (k_steps[i] < cur * 0.998f) { to = k_steps[i]; break; } if (i < 0) to = k_steps[0]; }
    canvas_set_zoom(ZM_FIXED, to, has_pointer, px, py);
}

/* ------------------------------------------------------------------ document events from the frame */

static void free_doc_arrays(void)
{
    free(cv.lab);
    cv.lab = NULL;
    cv.nlab = 0;
    free(cv.pw); free(cv.ph); free(cv.known); free(cv.ytop); free(cv.wpx); free(cv.hpx);
    cv.pw = cv.ph = NULL; cv.known = NULL; cv.ytop = cv.wpx = cv.hpx = NULL;
    cv.npages = cv.nknown = 0;
    cv.total_h = cv.max_w = 0;
}

void canvas_doc_loading(unsigned doc)
{
    free_doc_arrays();
    cache_clear();
    cv.doc = doc;
    cv.state = 1;
    cv.sx = cv.sy = cv.cur_page = 0;
    cv.page_override = -1;
    cv.msg[0] = 0;
    cv.first_blit_page0 = 0;
    update_scrollbars();
    invalidate();
    frame_status_changed();
}

void canvas_doc_closed(void)
{
    free_doc_arrays();
    cache_clear();
    cv.state = 0;
    cv.msg[0] = 0;
    cv.sx = cv.sy = cv.cur_page = 0;
    cv.page_override = -1;
    update_scrollbars();
    invalidate();
    frame_status_changed();
}

void canvas_doc_failed(const wchar_t *text)
{
    free_doc_arrays();
    cache_clear();
    cv.state = 3;
    _snwprintf(cv.msg, sizeof cv.msg / sizeof cv.msg[0], L"%ls", text ? text : L"");
    update_scrollbars();
    invalidate();
    frame_status_changed();
}

void canvas_doc_opened(const dt_opened *o)
{
    int i;
    free_doc_arrays();
    cv.npages = o->pages;
    cv.pw = (float *)malloc((size_t)o->pages * sizeof(float));
    cv.ph = (float *)malloc((size_t)o->pages * sizeof(float));
    cv.known = (unsigned char *)calloc((size_t)o->pages, 1);
    cv.ytop = (int *)malloc((size_t)o->pages * sizeof(int));
    cv.wpx = (int *)malloc((size_t)o->pages * sizeof(int));
    cv.hpx = (int *)malloc((size_t)o->pages * sizeof(int));
    if (!cv.pw || !cv.ph || !cv.known || !cv.ytop || !cv.wpx || !cv.hpx) { canvas_doc_failed(ui_w(US_ERR_OTHER)); return; }
    for (i = 0; i < o->pages; i++) { cv.pw[i] = o->w0; cv.ph[i] = o->h0; }      /* estimates until the page boxes arrive */
    cv.known[0] = 1;
    cv.nknown = 1;
    cv.state = 2;
    cv.sx = cv.sy = 0;
    cv.page_override = 0;
    refresh_client();
    layout();
    clamp_scroll();
    after_view_change();
}

void canvas_on_boxes(dt_boxes *b)
{
    int i, changed = 0;
    if (b->doc == cv.doc && cv.state == 2) {
        for (i = 0; i < b->n; i++) {
            int p = b->first + i;
            float w = b->wh[2 * i], h = b->wh[2 * i + 1];
            if (p < 0 || p >= cv.npages || w <= 0 || h <= 0) continue;
            if (w != cv.pw[p] || h != cv.ph[p]) changed = 1;
            cv.pw[p] = w; cv.ph[p] = h;
            if (!cv.known[p]) { cv.known[p] = 1; cv.nknown++; }
        }
        if (changed) {
            /* 1.1: the page that the person looks at stays where it is. A page that was gone to is gone to again (its place may have been cut off at the end of the estimated document); otherwise
             * the first page below the top edge holds the view, and the gap above it is counted in pixels. The page before it was the anchor, and its own change of size moved the view away. */
            Anchor a = anchor_at(cv.cw / 2, 0);
            int p = cv.page_override >= 0 && cv.page_override < cv.npages ? cv.page_override : page_at_y(cv.sy + cv.pad), gap = cv.sy - cv.ytop[p];
            layout();
            anchor_apply(&a);
            if (cv.page_override >= 0) cv.sy = cv.ytop[p] - cv.pad;
            else if (gap <= 0) cv.sy = cv.ytop[p] + gap;
            clamp_scroll();
            after_view_change();
        }
    }
    free(b->wh);
    free(b);
}

void canvas_on_bitmap(dt_bitmap *b)
{
    keep_view k;
    int b_page;
    if (b->key.doc != cv.doc || cv.state != 2 || b->key.scale != cv.scale) { free(b->bgra); free(b); return; }   /* stale */
    if (!b->key.thumb) MARK_ONCE("canvas_bitmap_in");
    b_page = b->key.page;
    cache_put(&b->key, b->w, b->h, b->bgra);
    if (b->key.whole) cache_drop_page_other_scales(b->key.page, cv.scale);
    visible_range(&k.p0, &k.p1);
    cache_trim(evict_rank, &k);
    free(b);
    frame_bench_mark(BM_PIXMAP);
    if (b_page >= k.p0 && b_page <= k.p1) invalidate_now();      /* a prefetched page changes nothing on the screen */
}

void canvas_set_dpi(int dpi)
{
    Anchor a = anchor_at(cv.cw / 2, 0);
    cv.dpi = dpi;
    make_fonts();
    cache_clear();                                           /* design 6.8: WM_DPICHANGED flushes the bitmap cache */
    if (cv.state == 2) { layout(); anchor_apply(&a); }
    after_view_change();
}

/* ------------------------------------------------------------------ painting */

static void blit(HDC dc, const cache_entry *e, int dx, int dy, int clip_w, int clip_h)
{
    BITMAPINFO bi;
    int x0 = imax(0, -dx), y0 = imax(0, -dy), x1 = imin(e->w, clip_w - dx), y1 = imin(e->h, clip_h - dy);
    if (x1 <= x0 || y1 <= y0) return;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = e->w;
    bi.bmiHeader.biHeight = -e->h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    if (x0 == 0 && y0 == 0) {
        StretchDIBits(dc, dx, dy, x1, y1, 0, 0, x1, y1, e->px, &bi, DIB_RGB_COLORS, SRCCOPY);
    } else {                                                 /* WP-2.7: a bitmap cut on its left or top edge (the page is scrolled sideways) is drawn whole through a clip: a source offset into a top-down DIB left the page white */
        int saved = SaveDC(dc);
        IntersectClipRect(dc, dx + x0, dy + y0, dx + x1, dy + y1);
        StretchDIBits(dc, dx, dy, e->w, e->h, 0, 0, e->w, e->h, e->px, &bi, DIB_RGB_COLORS, SRCCOPY);
        RestoreDC(dc, saved);
    }
}

static void stretch_stale(HDC dc, const cache_entry *e, int px, int py)
{
    BITMAPINFO bi;
    float k = cv.scale / e->key.scale;
    int dx0 = px + (int)lroundf((float)e->key.px0 * k), dy0 = py + (int)lroundf((float)e->key.py0 * k);
    int dx1 = px + (int)lroundf((float)e->key.px1 * k), dy1 = py + (int)lroundf((float)e->key.py1 * k);
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = e->w;
    bi.bmiHeader.biHeight = -e->h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    if (dx1 <= dx0 || dy1 <= dy0 || dx0 >= cv.cw || dy0 >= cv.ch || dx1 <= 0 || dy1 <= 0) return;
    SetStretchBltMode(dc, COLORONCOLOR);
    StretchDIBits(dc, dx0, dy0, dx1 - dx0, dy1 - dy0, 0, 0, e->w, e->h, e->px, &bi, DIB_RGB_COLORS, SRCCOPY);
}

static void draw_message(HDC dc)
{
    RECT all = {0, 0, cv.cw, cv.ch}, r;
    const wchar_t *l1 = cv.state == 1 ? ui_w(US_OPENING) : cv.state == 3 ? cv.msg : ui_w(US_OPEN_PDF);
    const wchar_t *l2 = cv.state == 0 ? ui_w(US_DROP) : NULL;
    int bw = imin(cv.cw - 2 * cv.pad, MulDiv(640, cv.dpi, 96));
    FillRect(dc, &all, cv.bg);                                /* design 6.2: the canvas is #808080 in every state (WP-1.20, C11: the error screen was white) */
    SetBkMode(dc, TRANSPARENT);
    r.left = (cv.cw - bw) / 2; r.right = r.left + bw; r.top = cv.ch / 3; r.bottom = cv.ch;
    SelectObject(dc, cv.state == 3 ? cv.font : cv.font_big);
    if (cv.state == 3 && l1[0]) {                              /* the sentence sits on a white card, as a page does on the grey canvas */
        RECT m = r, card;
        int pad = MulDiv(20, cv.dpi, 96);
        ui_drawtext(dc, l1, -1, &m, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX | DT_CALCRECT);
        card.left = r.left - pad; card.right = r.right + pad; card.top = r.top - pad; card.bottom = r.top + (m.bottom - m.top) + pad;
        { HBRUSH cb = CreateSolidBrush(th(TC_CARD)); FillRect(dc, &card, cb); DeleteObject(cb); }
    }
    SetTextColor(dc, cv.state == 3 ? th(TC_ERR) : th(TC_CANVAS_TEXT));
    ui_drawtext(dc, l1, -1, &r, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX);
    if (l2) {
        RECT m = r;
        ui_drawtext(dc, l1, -1, &m, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX | DT_CALCRECT);
        r.top = m.bottom + MulDiv(10, cv.dpi, 96);
        SelectObject(dc, cv.font);
        SetTextColor(dc, th(TC_CANVAS_TEXT));
        ui_drawtext(dc, l2, -1, &r, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX);
    }
}

static int paint_pages(HDC dc)                               /* returns the number of visible tiles without a current bitmap */
{
    RECT all = {0, 0, cv.cw, cv.ch};
    int p, p0, p1, missing = 0, i;
    FillRect(dc, &all, cv.bg);
    visible_range(&p0, &p1);
    for (p = p0; p <= p1; p++) {
        int px = page_x(p), py = cv.ytop[p] - cv.sy, tx, ty, any_missing = 0, edited = 0;     /* edited: a picture of the page before an edit stands in (WP-1.18) */
        RECT pr = {px, py, px + cv.wpx[p], py + cv.hpx[p]};
        FillRect(dc, &pr, cv.white);
        for (i = 0; i < cache_count(); i++) {                /* stale bitmaps of another zoom first, as a placeholder */
            const cache_entry *e = cache_at(i);
            if (e->key.doc == cv.doc && e->key.page == p && (e->key.scale != cv.scale || e->dirty)) { stretch_stale(dc, e, px, py); if (e->dirty) edited = 1; }
        }
        if (!page_tiled(p)) {
            dt_item it = make_item(p, 0, 0, 0, 0);
            const cache_entry *e = cache_get(&it);
            if (e) { blit(dc, e, px, py, cv.cw, cv.ch); if (p == 0) cv.first_blit_page0 = 1; }
            else any_missing = missing++ + 1;
        } else {
            for (ty = imax(0, -py) / TILE; ty <= (imin(cv.hpx[p], cv.ch - py) - 1) / TILE; ty++)
                for (tx = imax(0, -px) / TILE; tx <= (imin(cv.wpx[p], cv.cw - px) - 1) / TILE; tx++) {
                    dt_item it = make_item(p, 1, tx, ty, 0);
                    const cache_entry *e = cache_get(&it);
                    if (e) { blit(dc, e, px + it.px0, py + it.py0, cv.cw, cv.ch); if (p == 0) cv.first_blit_page0 = 1; }
                    else { missing++; any_missing = 1; }
                }
        }
        sel_paint_page(dc, p, px, py, cv.scale);                 /* WP-1.14: the selection and the find highlights over the page */
        find_paint_page(dc, p, px, py, cv.scale);
        annot_paint_page(dc, p, px, py, cv.scale);                 /* WP-1.18: the selected annotation, the tool's rubber band, the editor's place */
        red_paint_page(dc, p, px, py, cv.scale);                   /* WP-1.16: the hits of the review list and the marks of the person */
        if (any_missing && !edited) {                                   /* no bitmap yet: the page number, so the blank is not mistaken for a broken page */
            wchar_t t[16];
            RECT r = pr;
            _snwprintf(t, 16, L"%d", p + 1);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, RGB(0xB0, 0xB0, 0xB0));
            SelectObject(dc, cv.font_big);
            DrawTextW(dc, t, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        }
    }
    sel_paint_bar(dc);
    annot_paint_end();                                            /* WP-1.18 */
    return missing;
}

void canvas_print(HDC dc)
{
    if (cv.state == 2) paint_pages(dc); else draw_message(dc);
}

static void draw_to(HDC target)
{
    double t0 = app_ms();
    int missing = 0;
    if (cv.cw < 1 || cv.ch < 1) return;
    MARK_ONCE("canvas_paint_begin");
    if (!cv.mdc) cv.mdc = CreateCompatibleDC(target);
    if (!cv.mbmp || cv.mw != cv.cw || cv.mh != cv.ch) {
        if (cv.mbmp) { SelectObject(cv.mdc, cv.mold); DeleteObject(cv.mbmp); }
        cv.mbmp = CreateCompatibleBitmap(target, cv.cw, cv.ch);
        cv.mold = (HBITMAP)SelectObject(cv.mdc, cv.mbmp);
        cv.mw = cv.cw; cv.mh = cv.ch;
    }
    if (cv.state == 2) missing = paint_pages(cv.mdc); else draw_message(cv.mdc);
    BitBlt(target, 0, 0, cv.cw, cv.ch, cv.mdc, 0, 0, SRCCOPY);
    GdiFlush();
    cv.dirty = 0;
    MARK_ONCE("canvas_paint_end");
    frame_paint_note(app_ms() - t0, missing == 0);
    if (cv.t_input > 0) { if (cv.n_ktp < 2048) cv.ktp[cv.n_ktp++] = app_ms() - cv.t_input; cv.t_input = 0; }
    if (cv.first_blit_page0) { cv.first_blit_page0 = 0; frame_bench_mark(BM_BLIT); }
    if (cv.state == 2 && missing == 0 && cv.info_doc != cv.doc) { cv.info_doc = cv.doc; frame_doc_painted(); }          /* WP-2.7: the first complete paint of this document: the idle work may start */
}

void canvas_present(void)
{
    HDC dc;
    if (!cv.hwnd || !cv.dirty) return;
    dc = GetDC(cv.hwnd);
    if (!dc) return;
    draw_to(dc);
    ReleaseDC(cv.hwnd, dc);
}

/* ------------------------------------------------------------------ input */

/* Every key goes to the command table (commands.c): navigation, zoom, find, the palette and the rest are commands, so the keys, the
 * menus and the palette cannot disagree. The canvas has no input context (ImmAssociateContextEx), so in Hangul mode a letter key still
 * arrives as its virtual key (design 6.5, checklist 8.6 item 8). */
int canvas_key(unsigned vk, int mods) { return cmd_key(vk, mods, 0); }

void canvas_scroll_lines(int dx, int dy) { int line = MulDiv(40, cv.dpi, 96); canvas_scroll_by(dx * line, dy * line); }

void canvas_screen(int dir)
{
    if (cv.mode == ZM_FIT_PAGE) canvas_page_step(dir);
    else canvas_scroll_by(0, dir * (cv.ch - cv.ch / 10));
}

void canvas_home(void) { cv.sx = 0; canvas_goto_page(1); }

void canvas_end(void)
{
    if (cv.state != 2) return;
    cv.sy = cv.total_h;
    cv.page_override = -1;
    clamp_scroll();
    after_view_change();
}

void canvas_fit_cycle(void)
{
    if (cv.mode == ZM_FIT_PAGE) canvas_set_zoom(ZM_FIT_WIDTH, 0, 0, 0, 0);
    else if (cv.mode == ZM_FIT_WIDTH) canvas_set_zoom(ZM_FIXED, 100.0f, 0, 0, 0);
    else canvas_set_zoom(ZM_FIT_PAGE, 0, 0, 0, 0);
}

float canvas_scale(void) { return cv.scale; }
void canvas_client_size(int *w, int *h) { *w = cv.cw; *h = cv.ch; }
void canvas_invalidate(void) { invalidate_now(); }

int canvas_page_size(int p, float *w, float *h)
{
    if (cv.state != 2 || p < 0 || p >= cv.npages) return 0;
    *w = cv.pw[p]; *h = cv.ph[p];
    return 1;
}

int canvas_page_origin(int p, int *ox, int *oy)
{
    if (cv.state != 2 || p < 0 || p >= cv.npages) return 0;
    *ox = page_x(p);
    *oy = cv.ytop[p] - cv.sy;
    return 1;
}

int canvas_client_to_page(int cx, int cy, int *page0, float *xp, float *yp)
{
    int p, ox, oy;
    if (cv.state != 2 || cv.npages < 1) return 0;
    p = page_at_y(cy + cv.sy);
    ox = page_x(p);
    oy = cv.ytop[p] - cv.sy;
    *page0 = p;
    *xp = (float)(cx - ox) / cv.scale;
    *yp = (float)(cy - oy) / cv.scale;
    return cx >= ox && cx < ox + cv.wpx[p] && cy >= oy && cy < oy + cv.hpx[p];
}

/* Scrolls only when the rectangle is not already in view (with a margin); then it is centred, so a hit is never at the very edge. */
void canvas_reveal(int p, float x0, float y0, float x1, float y1)
{
    int margin = MulDiv(24, cv.dpi, 96), dx0, dx1, dy0, dy1, moved = 0;
    if (cv.state != 2 || p < 0 || p >= cv.npages) return;
    if (cv.mode == ZM_FIT_PAGE && p != cv.cur_page) { canvas_goto_page(p + 1); return; }     /* one page fills the view: show it from its top */
    dx0 = page_x(p) + cv.sx + (int)(x0 * cv.scale); dx1 = page_x(p) + cv.sx + (int)(x1 * cv.scale);       /* document coordinates */
    dy0 = cv.ytop[p] + (int)(y0 * cv.scale);          dy1 = cv.ytop[p] + (int)(y1 * cv.scale);
    if (dy0 < cv.sy + margin || dy1 > cv.sy + cv.ch - margin) { cv.sy = (dy0 + dy1) / 2 - cv.ch / 2; moved = 1; }
    if (dx0 < cv.sx + margin || dx1 > cv.sx + cv.cw - margin) { cv.sx = (dx0 + dx1) / 2 - cv.cw / 2; moved = 1; }
    if (!moved) { invalidate_now(); return; }
    cv.page_override = -1;
    clamp_scroll();
    after_view_change();
}

void canvas_set_labels(const char *lab, int n)
{
    int i;
    free(cv.lab);
    cv.lab = NULL;
    cv.nlab = 0;
    if (!lab || n < 1) return;
    cv.lab = (wchar_t *)calloc((size_t)n, LABEL_W * sizeof(wchar_t));
    if (!cv.lab) return;
    cv.nlab = n;
    for (i = 0; i < n; i++) if (!MultiByteToWideChar(CP_UTF8, 0, lab + 32 * i, -1, cv.lab + LABEL_W * i, LABEL_W)) cv.lab[LABEL_W * i] = 0;
    frame_status_changed();
}

const wchar_t *canvas_label(int p)
{
    wchar_t num[16];
    if (!cv.lab || p < 0 || p >= cv.nlab) return NULL;
    _snwprintf(num, 16, L"%d", p + 1);
    return cv.lab[LABEL_W * p] && wcscmp(cv.lab + LABEL_W * p, num) ? cv.lab + LABEL_W * p : NULL;
}

static void on_wheel(WPARAM wp, LPARAM lp)
{
    int delta = GET_WHEEL_DELTA_WPARAM(wp), keys = GET_KEYSTATE_WPARAM(wp);
    POINT pt = {(short)LOWORD(lp), (short)HIWORD(lp)};
    ScreenToClient(cv.hwnd, &pt);
    if (cv.state != 2 || delta == 0) return;
    if (keys & MK_CONTROL) {                                      /* one zoom step per notch; a fine-grained wheel accumulates */
        int steps;
        cv.wheel_acc += delta;
        steps = cv.wheel_acc / WHEEL_DELTA;
        cv.wheel_acc -= steps * WHEEL_DELTA;
        for (; steps > 0; steps--) canvas_zoom_step(1, 1, pt.x, pt.y);
        for (; steps < 0; steps++) canvas_zoom_step(-1, 1, pt.x, pt.y);
        return;
    }
    {
        int notch = MulDiv(100, cv.dpi, 96) * cv.wheel_lines / 3;
        int amount = -(int)lroundf((float)delta * (float)notch / 120.0f);
        if (keys & MK_SHIFT) canvas_scroll_by(amount, 0); else canvas_scroll_by(0, amount);
    }
}

static void on_scroll(int bar, WPARAM wp)
{
    SCROLLINFO si;
    int pos, line = MulDiv(40, cv.dpi, 96);
    memset(&si, 0, sizeof si);
    si.cbSize = sizeof si;
    si.fMask = SIF_ALL;
    GetScrollInfo(cv.hwnd, bar, &si);
    pos = si.nPos;
    switch (LOWORD(wp)) {
    case SB_LINEUP: pos -= line; break;
    case SB_LINEDOWN: pos += line; break;
    case SB_PAGEUP: pos -= (int)si.nPage; break;
    case SB_PAGEDOWN: pos += (int)si.nPage; break;
    case SB_THUMBTRACK: case SB_THUMBPOSITION: pos = si.nTrackPos; break;
    case SB_TOP: pos = 0; break;
    case SB_BOTTOM: pos = si.nMax; break;
    default: return;
    }
    if (bar == SB_VERT) canvas_scroll_by(0, pos - cv.sy); else canvas_scroll_by(pos - cv.sx, 0);
}

static LRESULT CALLBACK canvas_proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_ERASEBKGND: return 1;
    case WM_SIZE:
        if (cv.in_sb || !cv.hwnd) { refresh_client(); return 0; }
        {
            Anchor a = anchor_at(cv.cw / 2, 0);
            refresh_client();
            if (cv.state == 2) { layout(); anchor_apply(&a); after_view_change(); }
            else { update_scrollbars(); invalidate(); }
        }
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        cv.n_wm_paint++;
        draw_to(dc);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_PRINT:
        if (lp & PRF_CLIENT) canvas_print((HDC)wp);
        if (lp & PRF_NONCLIENT) DefWindowProcW(h, m, wp, PRF_NONCLIENT);        /* the scroll bars, for the self-test shots */
        return 0;
    case WM_PRINTCLIENT: canvas_print((HDC)wp); return 0;
    case WM_GETDLGCODE: return DLGC_WANTARROWS | DLGC_WANTCHARS | DLGC_WANTALLKEYS;
    case WM_KEYDOWN: cv.t_input = app_ms(); canvas_key((unsigned)wp, app_mods()); return 0;
    case WM_SYSKEYDOWN: if (canvas_key((unsigned)wp, app_mods())) return 0; break;       /* Alt+Left, Alt+Right; anything else is Windows' */
    case WM_MOUSEWHEEL: on_wheel(wp, lp); return 0;
    case WM_VSCROLL: on_scroll(SB_VERT, wp); return 0;
    case WM_HSCROLL: on_scroll(SB_HORZ, wp); return 0;
    case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_CAPTURECHANGED: case WM_TIMER:
        if (m == WM_LBUTTONDOWN) app_set_focus(h);
        if (m == WM_CAPTURECHANGED) cv.pan = 0;
        if (red_mouse(m, wp, lp)) return 0;                    /* WP-1.16: the rectangle tool, a click on a hit or a mark */
        if (annot_mouse(m, wp, lp)) return 0;                  /* WP-1.18: an armed tool, a click on an annotation */
        sel_mouse(m, wp, lp);
        return 0;
    case WM_MBUTTONDOWN:
        app_set_focus(h);
        cv.pan = 1;
        cv.pan_pt.x = (short)LOWORD(lp);
        cv.pan_pt.y = (short)HIWORD(lp);
        SetCapture(h);
        return 0;
    case WM_MOUSEMOVE:
        if (!cv.pan && !red_mouse(m, wp, lp) && !annot_mouse(m, wp, lp)) sel_mouse(m, wp, lp);
        if (cv.pan) {
            int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
            canvas_scroll_by(cv.pan_pt.x - x, cv.pan_pt.y - y);
            cv.pan_pt.x = x;
            cv.pan_pt.y = y;
        }
        return 0;
    case WM_MBUTTONUP:
        if (cv.pan) { cv.pan = 0; if (GetCapture() == h) ReleaseCapture(); }
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) { HCURSOR ac = cv.pan ? NULL : red_cursor(); if (!ac && !cv.pan) ac = annot_cursor(); SetCursor(ac ? ac : LoadCursorW(NULL, cv.pan ? IDC_SIZEALL : IDC_ARROW)); return TRUE; }
        break;
    case WM_DESTROY:
        if (cv.mbmp) { SelectObject(cv.mdc, cv.mold); DeleteObject(cv.mbmp); cv.mbmp = NULL; }
        if (cv.mdc) { DeleteDC(cv.mdc); cv.mdc = NULL; }
        break;
    default: break;
    }
    return DefWindowProcW(h, m, wp, lp);
}

HWND canvas_create(HWND parent, int dpi)
{
    WNDCLASSEXW wc;
    cv.dpi = dpi;
    cv.pad = MulDiv(8, dpi, 96);
    cv.bg = CreateSolidBrush(th(TC_CANVAS));                           /* design 6.2: #808080 (light theme), #202020 (dark) */
    cv.white = CreateSolidBrush(RGB(0xFF, 0xFF, 0xFF));
    make_fonts();
    cache_init(96u * 1024u * 1024u);                                   /* design 4.3 */
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = canvas_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = CANVAS_CLASS;
    RegisterClassExW(&wc);
    cv.hwnd = CreateWindowExW(0, CANVAS_CLASS, L"", WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_TABSTOP, 0, 0, 100, 100, parent, NULL, wc.hInstance, NULL);
    if (cv.hwnd) {
        ImmAssociateContextEx(cv.hwnd, NULL, 0);                       /* design 6.5: letter keys work in Hangul mode */
        SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &cv.wheel_lines, 0);
        if (cv.wheel_lines <= 0 || cv.wheel_lines > 20) cv.wheel_lines = 3;
        refresh_client();
        update_scrollbars();
    }
    return cv.hwnd;
}

void canvas_move(int x, int y, int w, int h)
{
    if (cv.hwnd) MoveWindow(cv.hwnd, x, y, w, h, TRUE);
}

/* ------------------------------------------------------------------ state for dump-state */

void canvas_dump(mk_json_out *j)
{
    int p0 = 0, p1 = -1, i;
    if (cv.state == 2) visible_range(&p0, &p1);
    mk_json_begin_object(j);
    mk_json_kint(j, "state", cv.state);
    mk_json_kint(j, "doc", (long long)cv.doc);
    mk_json_kint(j, "pages", cv.npages);
    mk_json_kint(j, "boxes_known", cv.nknown);
    mk_json_kint(j, "page", cv.cur_page + 1);
    mk_json_kint(j, "first_visible", p0 + 1);
    mk_json_kint(j, "last_visible", p1 + 1);
    mk_json_kstr(j, "zoom_mode", cv.mode == ZM_FIT_WIDTH ? "fit-width" : cv.mode == ZM_FIT_PAGE ? "fit-page" : "fixed");
    mk_json_knum(j, "zoom_pct", cv.pct);
    mk_json_knum(j, "px_per_pt", cv.scale);
    mk_json_kint(j, "dpi", cv.dpi);
    mk_json_kint(j, "client_w", cv.cw);
    mk_json_kint(j, "client_h", cv.ch);
    mk_json_kint(j, "scroll_x", cv.sx);
    mk_json_kint(j, "scroll_y", cv.sy);
    mk_json_kint(j, "content_h", cv.total_h);
    mk_json_kint(j, "content_w", cv.max_w + 2 * cv.pad);
    mk_json_kint(j, "pad", cv.pad);
    mk_json_kbool(j, "tiled", cv.state == 2 && cv.npages > 0 ? page_tiled(cv.cur_page) : cv.pct > 200.5f);
    mk_json_kbool(j, "hbar", cv.hbar);
    mk_json_kint(j, "missing_visible", canvas_missing_visible());
    if (cv.state == 2 && cv.npages > 0) {
        mk_json_kint(j, "page1_w_px", cv.wpx[0]);
        mk_json_kint(j, "page1_h_px", cv.hpx[0]);
        mk_json_kint(j, "cur_page_top_px", cv.ytop[cv.cur_page] - cv.sy);
    }
    mk_json_key(j, "cache");
    mk_json_begin_object(j);
    mk_json_kint(j, "entries", cache_count());
    mk_json_knum(j, "mib", (double)cache_bytes() / 1048576.0);
    mk_json_knum(j, "budget_mib", (double)cache_budget() / 1048576.0);
    {
        int stale = 0;
        for (i = 0; i < cache_count(); i++) if (cache_at(i)->key.scale != cv.scale) stale++;
        mk_json_kint(j, "stale_entries", stale);
    }
    mk_json_end_object(j);
    mk_json_key(j, "save_release");                                  /* WP-3.5 (C46): the last release before a save */
    mk_json_begin_object(j);
    mk_json_kint(j, "calls", g_rel.calls);
    mk_json_kint(j, "before_entries", g_rel.before_n);
    mk_json_knum(j, "before_mib", (double)g_rel.before_bytes / 1048576.0);
    mk_json_kint(j, "kept_entries", g_rel.kept_n);
    mk_json_knum(j, "kept_mib", (double)g_rel.kept_bytes / 1048576.0);
    mk_json_end_object(j);
    mk_json_kint(j, "wm_paint_messages", (long long)cv.n_wm_paint);
    mk_json_kint(j, "requests", (long long)cv.n_requests);
    mk_json_kint(j, "items_requested", (long long)cv.n_items_requested);
    if (cv.msg[0]) { char *u = app_w_to_utf8(cv.msg); mk_json_kstr(j, "message", u ? u : ""); free(u); }
    mk_json_end_object(j);
}

/* Input to painted frame: the time from a key message reaching the canvas to the end of the paint that shows its effect. */
int canvas_input_latency(double *out, int max)
{
    int n = cv.n_ktp < max ? cv.n_ktp : max;
    memcpy(out, cv.ktp, (size_t)n * sizeof(double));
    return n;
}

/* WP-1.18: these pages (0-based, -1 = all) were edited. The old pictures stay on the screen as placeholders (cache.c) while new ones are asked for. */
void canvas_pages_changed(int first0, int last0)
{
    cache_mark_dirty(first0, last0);
    if (cv.state != 2) return;
    request();
    invalidate_now();
}
