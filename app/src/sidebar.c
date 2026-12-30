/* sidebar.c: the left panel (design 6.2, `F12`) with two tabs: 쪽 (thumbnails) and 책갈피 (the outline tree). A click goes to the
 * page; the thumbnail context menu comes from the command table (commands.c).
 *
 * Thumbnails are rendered on the doc thread (dt_set_thumbs: the visible rows first, from a display list that is dropped at once) and
 * kept in a cache of their own, 24 MB (design 4.3), evicted by distance from the rows on the screen. The bookmark tree arrives once
 * after an open (WM_MK_OUTLINE). The panel is one window: a tab strip, then the list of the tab, with the native scroll bar. It has
 * no input context (the keys work in Hangul mode) and takes the keyboard only after a click. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "red_ui.h"

#include <imm.h>

#define SIDEBAR_CLASS L"MEOK_SIDEBAR"
#define THUMB_BUDGET  (24u * 1024u * 1024u)
#define MAX_REQ       48

typedef struct { int page, w, h; float scale; unsigned char *px; size_t bytes; unsigned long used; } Thumb;
typedef struct { int level, page, kids, open; wchar_t *title; } OItem;

static struct {
    HWND     hwnd;
    int      dpi, visible, tab, w, cw, ch, npages;
    Thumb   *th;
    int      nth;
    size_t   tbytes;
    unsigned long tick;
    int     *ytop;                   /* top of each thumbnail row in list coordinates; ytop[npages] is the height of the list */
    int      sy, cur;                /* scroll position of the active list; the current page of the canvas (0-based) */
    OItem   *ol;
    int      nol, ol_loaded, ol_sel, ol_scroll;
    int     *vis, nvis;              /* indices of the bookmark rows that show (parents closed hide their children) */
    HDC      mdc;
    HBITMAP  mbmp, mold;
    int      mw, mh;
} sb = { .tab = 0, .cur = 0 };

static int S(int v) { return MulDiv(v, sb.dpi ? sb.dpi : 96, 96); }
static int tab_h(void) { return S(28); }
static int row_h(void) { return S(22); }
static int thumb_w(void) { return S(150); }

int sidebar_visible(void) { return sb.visible; }
int sidebar_width(void) { return sb.visible ? sb.w : 0; }

/* ------------------------------------------------------------------ geometry */

static float thumb_scale(int page)
{
    float w, h;
    if (!canvas_page_size(page, &w, &h) || w <= 0) return 1.0f;
    return (float)thumb_w() / w;
}

static int thumb_h(int page)
{
    float w, h;
    int v;
    if (!canvas_page_size(page, &w, &h) || w <= 0) return thumb_w();
    v = (int)ceilf(h * (float)thumb_w() / w);
    return v > 3 * thumb_w() ? 3 * thumb_w() : v < S(24) ? S(24) : v;
}

static void relayout(void)
{
    int i, y = S(6);
    free(sb.ytop);
    sb.ytop = NULL;
    if (sb.npages < 1) return;
    sb.ytop = (int *)malloc((size_t)(sb.npages + 1) * sizeof(int));
    if (!sb.ytop) return;
    for (i = 0; i < sb.npages; i++) { sb.ytop[i] = y; y += thumb_h(i) + S(22); }      /* the picture, then the label and the gap */
    sb.ytop[sb.npages] = y;
}

static int list_h(void) { return sb.tab == 0 ? (sb.ytop ? sb.ytop[sb.npages] : 0) : sb.nvis * row_h(); }
static int view_h(void) { return sb.ch - tab_h() > 1 ? sb.ch - tab_h() : 1; }

static int *scroll_ref(void) { return sb.tab == 0 ? &sb.sy : &sb.ol_scroll; }

static void clamp_scroll(void)
{
    int *s = scroll_ref(), mx = list_h() - view_h();
    if (mx < 0) mx = 0;
    if (*s > mx) *s = mx;
    if (*s < 0) *s = 0;
}

static void update_bar(void)
{
    SCROLLINFO si;
    if (!sb.hwnd) return;
    clamp_scroll();
    memset(&si, 0, sizeof si);
    si.cbSize = sizeof si;
    si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS | SIF_DISABLENOSCROLL;
    si.nMin = 0;
    si.nMax = list_h() > 0 ? list_h() - 1 : 0;
    si.nPage = (UINT)view_h();
    si.nPos = *scroll_ref();
    SetScrollInfo(sb.hwnd, SB_VERT, &si, TRUE);
}

static int page_row_at(int y)                             /* the thumbnail row at a client y, -1 when there is none */
{
    int ly = y - tab_h() + sb.sy, lo = 0, hi = sb.npages - 1;
    if (!sb.ytop || y < tab_h() || sb.npages < 1) return -1;
    while (lo < hi) {
        int mid = (lo + hi + 1) / 2;
        if (sb.ytop[mid] <= ly) lo = mid; else hi = mid - 1;
    }
    return ly >= sb.ytop[lo] && ly < sb.ytop[lo + 1] ? lo : -1;
}

/* ------------------------------------------------------------------ thumbnails: cache and requests */

static Thumb *th_find(int page, float scale)
{
    int i;
    for (i = 0; i < sb.nth; i++) if (sb.th[i].page == page && sb.th[i].scale == scale) { sb.th[i].used = ++sb.tick; return &sb.th[i]; }
    return NULL;
}

static void th_clear(void)
{
    int i;
    for (i = 0; i < sb.nth; i++) free(sb.th[i].px);
    free(sb.th);
    sb.th = NULL;
    sb.nth = 0;
    sb.tbytes = 0;
}

static void th_evict(int centre)                          /* over the budget: stale entries first, then the farthest from the rows on the screen */
{
    while (sb.tbytes > THUMB_BUDGET && sb.nth > 0) {
        int i, worst = 0;
        long wd = -1;
        for (i = 0; i < sb.nth; i++) {
            long d = labs((long)sb.th[i].page - centre) + (sb.th[i].scale != thumb_scale(sb.th[i].page) ? 1000000L : 0);
            if (d > wd) { wd = d; worst = i; }
        }
        sb.tbytes -= sb.th[worst].bytes;
        free(sb.th[worst].px);
        sb.th[worst] = sb.th[--sb.nth];
    }
}

static void visible_rows(int *r0, int *r1)
{
    int a = page_row_at(tab_h() + 1), b = page_row_at(sb.ch - 1);
    if (a < 0) a = 0;
    if (b < 0) b = sb.npages - 1;
    *r0 = a; *r1 = b;
}

static void request_thumbs(void)
{
    dt_item it[MAX_REQ];
    int n = 0, r0, r1, p, mid;
    if (!sb.visible || sb.tab != 0 || sb.npages < 1 || !sb.ytop || canvas_state() != 2) return;
    visible_rows(&r0, &r1);
    mid = (r0 + r1) / 2;
    for (p = r0 - 2; p <= r1 + 2 && n < MAX_REQ; p++) {
        float sc;
        if (p < 0 || p >= sb.npages) continue;
        sc = thumb_scale(p);
        if (th_find(p, sc)) continue;
        memset(&it[n], 0, sizeof it[0]);
        it[n].doc = frame_doc();
        it[n].page = p;
        it[n].scale = sc;
        it[n].whole = 1;
        it[n].px1 = (int)ceilf((float)thumb_w());
        it[n].py1 = thumb_h(p);
        it[n].thumb = 1;
        n++;
    }
    for (p = 1; p < n; p++) {                              /* nearest to the middle of the view first */
        dt_item t = it[p];
        int q = p - 1;
        while (q >= 0 && abs(it[q].page - mid) > abs(t.page - mid)) { it[q + 1] = it[q]; q--; }
        it[q + 1] = t;
    }
    dt_set_thumbs(it, n, frame_doc());
}

void sidebar_on_thumb(dt_bitmap *b)
{
    Thumb *t;
    if (b->key.doc != frame_doc() || !sb.visible || b->key.page >= sb.npages) { free(b->bgra); free(b); return; }
    if ((t = th_find(b->key.page, b->key.scale)) != NULL) { sb.tbytes -= t->bytes; free(t->px); }
    else {
        Thumb *nt = (Thumb *)realloc(sb.th, (size_t)(sb.nth + 1) * sizeof *nt);
        if (!nt) { free(b->bgra); free(b); return; }
        sb.th = nt;
        t = &sb.th[sb.nth++];
    }
    t->page = b->key.page; t->scale = b->key.scale; t->w = b->w; t->h = b->h; t->px = b->bgra;
    t->bytes = (size_t)b->w * (size_t)b->h * 4; t->used = ++sb.tick;
    sb.tbytes += t->bytes;
    free(b);
    {
        int r0, r1;
        visible_rows(&r0, &r1);
        th_evict((r0 + r1) / 2);                          /* 1.0.3: it was the current page, and far from it the rows on the screen lost every picture as it came */
    }
    if (sb.hwnd && sb.visible && sb.tab == 0) InvalidateRect(sb.hwnd, NULL, FALSE);
}

/* ------------------------------------------------------------------ the bookmark tree */

static void ol_free(void)
{
    int i;
    for (i = 0; i < sb.nol; i++) free(sb.ol[i].title);
    free(sb.ol); free(sb.vis);
    sb.ol = NULL; sb.vis = NULL;
    sb.nol = sb.nvis = 0;
    sb.ol_loaded = 0;
    sb.ol_sel = -1;
}

static void ol_rebuild(void)                              /* the rows that show */
{
    int i, hide_below = 1 << 30;
    free(sb.vis);
    sb.vis = (int *)malloc((size_t)(sb.nol ? sb.nol : 1) * sizeof(int));
    sb.nvis = 0;
    if (!sb.vis) return;
    for (i = 0; i < sb.nol; i++) {
        if (sb.ol[i].level > hide_below) continue;
        hide_below = 1 << 30;
        sb.vis[sb.nvis++] = i;
        if (sb.ol[i].kids && !sb.ol[i].open) hide_below = sb.ol[i].level;
    }
    update_bar();
}

static int ol_current(void)                               /* the bookmark of the current page: the last entry that starts at or before it */
{
    int i, best = -1;
    for (i = 0; i < sb.nol; i++) if (sb.ol[i].page > 0 && sb.ol[i].page - 1 <= sb.cur) best = i;
    return best;
}

void sidebar_on_outline(dt_outline *o)
{
    int i;
    if (o->doc != frame_doc()) { mk_outline_free(o->items, o->n); free(o); return; }
    ol_free();
    sb.ol = (OItem *)calloc((size_t)(o->n ? o->n : 1), sizeof(OItem));
    if (sb.ol) {
        sb.nol = o->n;
        for (i = 0; i < o->n; i++) {
            sb.ol[i].level = o->items[i].level;
            sb.ol[i].page = o->items[i].page;
            sb.ol[i].title = app_utf8_to_w(o->items[i].title);
        }
        for (i = 0; i < sb.nol; i++) {
            sb.ol[i].kids = i + 1 < sb.nol && sb.ol[i + 1].level > sb.ol[i].level;
            sb.ol[i].open = sb.nol <= 300 || sb.ol[i].level < 1;       /* a long tree opens only its top level */
        }
    }
    sb.ol_loaded = 1;
    mk_outline_free(o->items, o->n);
    free(o);
    ol_rebuild();
    if (sb.hwnd && sb.visible) InvalidateRect(sb.hwnd, NULL, FALSE);
}

/* ------------------------------------------------------------------ painting */

static void draw_tabs(HDC dc, int w)
{
    RECT r = {0, 0, w, tab_h()}, t0, t1;
    HBRUSH bg = CreateSolidBrush(th(TC_PANEL2)), act = CreateSolidBrush(th(TC_PANEL)), acc = CreateSolidBrush(th(TC_ACCENT));
    int half = w / 2;
    FillRect(dc, &r, bg);
    t0.left = 0; t0.top = 0; t0.right = half; t0.bottom = tab_h();
    t1.left = half; t1.top = 0; t1.right = w; t1.bottom = tab_h();
    FillRect(dc, sb.tab == 0 ? &t0 : &t1, act);
    {
        RECT line = sb.tab == 0 ? t0 : t1;
        line.top = line.bottom - S(2);
        FillRect(dc, &line, acc);
    }
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, th(TC_TEXT));
    DrawTextW(dc, ui_w(US_TAB_PAGES), -1, &t0, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    DrawTextW(dc, ui_w(US_TAB_OUTLINE), -1, &t1, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    DeleteObject(bg); DeleteObject(act); DeleteObject(acc);
}

static void draw_thumbs(HDC dc, int w)
{
    HBRUSH bg = CreateSolidBrush(th(TC_PANEL)), cur = CreateSolidBrush(th(TC_SEL)), acc = CreateSolidBrush(th(TC_ACCENT));
    HBRUSH white = CreateSolidBrush(RGB(0xFF, 0xFF, 0xFF)), edge = CreateSolidBrush(th(TC_EDGE));
    int p, r0, r1;
    RECT all = {0, tab_h(), w, sb.ch};
    FillRect(dc, &all, bg);
    if (sb.ytop && sb.npages > 0) {
        visible_rows(&r0, &r1);
        for (p = r0; p <= r1 && p < sb.npages; p++) {
            int top = tab_h() + sb.ytop[p] - sb.sy, thh = thumb_h(p), tw = thumb_w(), x = (w - tw) / 2;
            RECT row = {0, top - S(4), w, top + thh + S(20)}, img = {x, top, x + tw, top + thh}, lab = {0, top + thh + S(1), w, top + thh + S(19)};
            Thumb *t = th_find(p, thumb_scale(p));
            const wchar_t *label = canvas_label(p);
            wchar_t num[48];
            if (p == sb.cur) {
                RECT bar = {0, row.top, S(4), row.bottom};
                FillRect(dc, &row, cur);
                FillRect(dc, &bar, acc);
            }
            FillRect(dc, &img, white);
            if (t) {
                BITMAPINFO bi;
                memset(&bi, 0, sizeof bi);
                bi.bmiHeader.biSize = sizeof bi.bmiHeader;
                bi.bmiHeader.biWidth = t->w;
                bi.bmiHeader.biHeight = -t->h;
                bi.bmiHeader.biPlanes = 1;
                bi.bmiHeader.biBitCount = 32;
                bi.bmiHeader.biCompression = BI_RGB;
                SetStretchBltMode(dc, HALFTONE);
                StretchDIBits(dc, img.left, img.top, tw, thh, 0, 0, t->w, t->h, t->px, &bi, DIB_RGB_COLORS, SRCCOPY);
            }
            FrameRect(dc, &img, edge);
            if (pii_page_is_scan(p)) {                                           /* WP-1.16, design 6.2: a scanned page carries a badge, a page with pending marks a red dot */
                RECT b = {img.left + S(3), img.bottom - S(17), img.left + S(3) + S(34), img.bottom - S(3)};
                HBRUSH bb = CreateSolidBrush(RGB(0x40, 0x40, 0x40));
                FillRect(dc, &b, bb);
                DeleteObject(bb);
                SetBkMode(dc, TRANSPARENT);
                SetTextColor(dc, RGB(0xFF, 0xFF, 0xFF));
                DrawTextW(dc, rs(R_B_SCANPAGE), -1, &b, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            }
            if (red_page_marked(p)) {
                HBRUSH rb = CreateSolidBrush(RGB(0xD0, 0x20, 0x20)), ob = (HBRUSH)SelectObject(dc, rb);
                HPEN rp = CreatePen(PS_SOLID, 1, RGB(0xFF, 0xFF, 0xFF)), op = (HPEN)SelectObject(dc, rp);
                Ellipse(dc, img.right - S(15), img.top + S(4), img.right - S(5), img.top + S(14));
                SelectObject(dc, op); SelectObject(dc, ob); DeleteObject(rp); DeleteObject(rb);
            }
            if (label) _snwprintf(num, 47, L"%d  (%ls)", p + 1, label); else _snwprintf(num, 47, L"%d", p + 1);
            num[47] = 0;
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, th(TC_TEXT2));
            DrawTextW(dc, num, -1, &lab, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        }
    }
    DeleteObject(bg); DeleteObject(cur); DeleteObject(acc); DeleteObject(white); DeleteObject(edge);
}

/* What the bookmark pane says when it has no rows (WP-2.9c C82, WP-3.3 C101): "loading" while the bookmarks of a file being opened are on their way; the sentence about bookmarks only for an
 * open document that has none; nothing at all when no document is open (after a failed open, or none opened), where it would speak of a document that is not there. */
static const wchar_t *outline_empty_text(void)
{
    if (sb.nol) return L"";
    if (!sb.ol_loaded) return ui_w(US_LOADING);
    return sb.npages > 0 ? ui_w(US_NO_OUTLINE) : L"";
}

static void draw_outline(HDC dc, int w)
{
    HBRUSH bg = CreateSolidBrush(th(TC_PANEL)), sel = CreateSolidBrush(th(TC_SEL)), cur = CreateSolidBrush(th(TC_CUR));
    RECT all = {0, tab_h(), w, sb.ch};
    int i, curi = ol_current();
    FillRect(dc, &all, bg);
    SetBkMode(dc, TRANSPARENT);
    if (!sb.nol) {
        RECT r = {S(10), tab_h() + S(10), w - S(10), sb.ch};
        SetTextColor(dc, th(TC_TEXT2));
        ui_drawtext(dc, outline_empty_text(), -1, &r, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);
    }
    for (i = 0; i < sb.nvis; i++) {
        int idx = sb.vis[i], top = tab_h() + i * row_h() - sb.ol_scroll;
        RECT r = {0, top, w, top + row_h()}, t;
        const OItem *o = &sb.ol[idx];
        if (r.bottom <= tab_h() || r.top >= sb.ch) continue;
        if (idx == sb.ol_sel) FillRect(dc, &r, sel); else if (idx == curi) FillRect(dc, &r, cur);
        t = r;
        t.left = S(8) + o->level * S(14);
        if (o->kids) {
            RECT tri = {t.left, r.top, t.left + S(12), r.bottom};
            SetTextColor(dc, th(TC_TEXT2));
            DrawTextW(dc, o->open ? L"▾" : L"▸", -1, &tri, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        }
        t.left += S(14);
        SetTextColor(dc, o->page > 0 ? th(TC_TEXT) : th(TC_TEXT_OFF));
        DrawTextW(dc, o->title ? o->title : L"", -1, &t, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    }
    DeleteObject(bg); DeleteObject(sel); DeleteObject(cur);
}

static void paint_to(HDC dc, int w)
{
    HGDIOBJ old = SelectObject(dc, frame_font());
    if (sb.tab == 0) draw_thumbs(dc, w); else draw_outline(dc, w);
    draw_tabs(dc, w);
    SelectObject(dc, old);
}

/* ------------------------------------------------------------------ view changes */

static void ensure_row_visible(int top, int bottom)       /* list coordinates */
{
    int *s = scroll_ref();
    if (top < *s) *s = top - S(6);
    else if (bottom > *s + view_h()) *s = bottom - view_h() + S(6);
    clamp_scroll();
}

static void changed(void)
{
    update_bar();
    if (sb.hwnd) InvalidateRect(sb.hwnd, NULL, FALSE);
    request_thumbs();
}

void sidebar_page_changed(void)
{
    int p = canvas_page() - 1;
    if (p == sb.cur && sb.npages == canvas_pages()) return;
    sb.cur = p;
    if (!sb.visible) return;
    if (sb.tab == 0 && sb.ytop && p >= 0 && p < sb.npages) ensure_row_visible(sb.ytop[p], sb.ytop[p + 1]);
    changed();
}

void sidebar_pages_changed(void)
{
    int row = -1, was = 0;
    if (sb.npages != canvas_pages()) sb.npages = canvas_pages();
    else if (sb.ytop && sb.npages > 0) {                   /* 1.1: the sizes of the pages change the height of the rows: the row of the current page (or, when it is not in view, the first one that is) stays where it is */
        row = sb.cur;
        if (row < 0 || row >= sb.npages || sb.ytop[row + 1] <= sb.sy || sb.ytop[row] >= sb.sy + view_h()) row = page_row_at(tab_h());
        if (row >= 0) was = sb.ytop[row];
    }
    relayout();
    if (row >= 0 && sb.ytop) sb.sy += sb.ytop[row] - was;
    if (sb.visible) changed();
}

void sidebar_doc_opened(int pages)
{
    sb.npages = pages;
    sb.cur = 0;
    sb.sy = sb.ol_scroll = 0;
    relayout();
    if (sb.visible) changed();
}

void sidebar_doc_closed(void)
{
    th_clear();
    ol_free();
    sb.ol_loaded = 1;                                      /* WP-2.9c (C82): no document is no document: the pane shows its empty state, never "불러오는 중…" (that is sidebar_doc_loading) */
    free(sb.ytop);
    sb.ytop = NULL;
    sb.npages = sb.cur = sb.sy = sb.ol_scroll = 0;
    if (sb.hwnd) { update_bar(); InvalidateRect(sb.hwnd, NULL, FALSE); }
}

/* A file is being opened: until its bookmarks arrive (sidebar_on_outline) the pane says so. A failed open calls sidebar_doc_closed instead, so the word does not stay. */
void sidebar_doc_loading(void)
{
    sb.ol_loaded = 0;
    if (sb.hwnd) InvalidateRect(sb.hwnd, NULL, FALSE);
}

void sidebar_set_dpi(int dpi)
{
    sb.dpi = dpi;
    sb.w = MulDiv(208, dpi, 96);
    th_clear();
    relayout();
    if (sb.visible) changed();
}

void sidebar_move(int x, int y, int w, int h)
{
    if (!sb.hwnd) return;
    MoveWindow(sb.hwnd, x, y, w, h, TRUE);
}

void sidebar_tab(int tab)
{
    sb.tab = tab ? 1 : 0;
    if (!sb.visible) sidebar_toggle();
    if (sb.tab == 1) { if (sb.nol) sb.ol_sel = ol_current(); }
    else if (sb.ytop && sb.cur < sb.npages) ensure_row_visible(sb.ytop[sb.cur], sb.ytop[sb.cur + 1]);
    changed();
}

void sidebar_toggle(void)
{
    sb.visible = !sb.visible;
    if (sb.hwnd) ShowWindow(sb.hwnd, sb.visible ? SW_SHOWNA : SW_HIDE);
    frame_relayout();
    if (sb.visible) { sb.cur = canvas_page() - 1; if (sb.ytop && sb.cur >= 0 && sb.cur < sb.npages && sb.tab == 0) ensure_row_visible(sb.ytop[sb.cur], sb.ytop[sb.cur + 1]); changed(); }
    else dt_set_thumbs(NULL, 0, frame_doc());
}

/* ------------------------------------------------------------------ input */

static void go_page(int p)
{
    if (p < 0 || p >= sb.npages) return;
    nav_jump(p + 1);
}

static void outline_click(int i, int x)
{
    OItem *o;
    if (i < 0 || i >= sb.nvis) return;
    o = &sb.ol[sb.vis[i]];
    if (o->kids && x >= S(8) + o->level * S(14) - S(2) && x < S(8) + o->level * S(14) + S(14)) { o->open = !o->open; ol_rebuild(); changed(); return; }
    sb.ol_sel = sb.vis[i];
    if (o->page > 0) go_page(o->page - 1);
    changed();
}

static int outline_row_at(int y) { int i = (y - tab_h() + sb.ol_scroll) / row_h(); return y >= tab_h() && i >= 0 && i < sb.nvis ? i : -1; }

static void on_key(unsigned vk, int mods)
{
    if (mods & (KM_CTRL | KM_ALT)) { cmd_key(vk, mods, 0); return; }
    if (vk == VK_ESCAPE) { app_set_focus(canvas_hwnd()); return; }
    if (sb.tab == 0) {
        int rows = 4;
        switch (vk) {
        case VK_UP: go_page(canvas_page() - 2); return;
        case VK_DOWN: go_page(canvas_page()); return;
        case VK_PRIOR: go_page(canvas_page() - 1 - rows); return;
        case VK_NEXT: go_page(canvas_page() - 1 + rows); return;
        case VK_HOME: go_page(0); return;
        case VK_END: go_page(sb.npages - 1); return;
        default: break;
        }
    } else if (sb.nvis > 0) {
        int vi = 0, k;
        for (k = 0; k < sb.nvis; k++) if (sb.vis[k] == sb.ol_sel) vi = k;
        switch (vk) {
        case VK_UP: if (vi > 0) sb.ol_sel = sb.vis[vi - 1]; break;
        case VK_DOWN: if (vi + 1 < sb.nvis) sb.ol_sel = sb.vis[vi + 1]; break;
        case VK_HOME: sb.ol_sel = sb.vis[0]; break;
        case VK_END: sb.ol_sel = sb.vis[sb.nvis - 1]; break;
        case VK_RIGHT: if (sb.ol_sel >= 0 && sb.ol[sb.ol_sel].kids && !sb.ol[sb.ol_sel].open) { sb.ol[sb.ol_sel].open = 1; ol_rebuild(); } break;
        case VK_LEFT:
            if (sb.ol_sel >= 0 && sb.ol[sb.ol_sel].kids && sb.ol[sb.ol_sel].open) { sb.ol[sb.ol_sel].open = 0; ol_rebuild(); }
            else if (sb.ol_sel >= 0) { int q; for (q = sb.ol_sel - 1; q >= 0; q--) if (sb.ol[q].level < sb.ol[sb.ol_sel].level) { sb.ol_sel = q; break; } }
            break;
        case VK_RETURN: case VK_SPACE: if (sb.ol_sel >= 0 && sb.ol[sb.ol_sel].page > 0) go_page(sb.ol[sb.ol_sel].page - 1); break;
        default: cmd_key(vk, mods, 0); return;
        }
        for (k = 0; k < sb.nvis; k++) if (sb.vis[k] == sb.ol_sel) ensure_row_visible(k * row_h(), (k + 1) * row_h());
        changed();
        return;
    }
    cmd_key(vk, mods, 0);
}

static void scroll_to(int pos) { *scroll_ref() = pos; clamp_scroll(); changed(); }

static LRESULT CALLBACK sidebar_proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_ERASEBKGND: return 1;
    case WM_SIZE: {
        RECT rc;
        GetClientRect(h, &rc);
        sb.cw = rc.right; sb.ch = rc.bottom;
        if (sb.visible) changed();
        return 0;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        if (sb.cw > 0 && sb.ch > 0) {
            if (!sb.mdc) sb.mdc = CreateCompatibleDC(dc);
            if (!sb.mbmp || sb.mw != sb.cw || sb.mh != sb.ch) {
                if (sb.mbmp) { SelectObject(sb.mdc, sb.mold); DeleteObject(sb.mbmp); }
                sb.mbmp = CreateCompatibleBitmap(dc, sb.cw, sb.ch);
                sb.mold = (HBITMAP)SelectObject(sb.mdc, sb.mbmp);
                sb.mw = sb.cw; sb.mh = sb.ch;
            }
            paint_to(sb.mdc, sb.cw);
            BitBlt(dc, 0, 0, sb.cw, sb.ch, sb.mdc, 0, 0, SRCCOPY);
        }
        EndPaint(h, &ps);
        return 0;
    }
    case WM_PRINT: case WM_PRINTCLIENT: paint_to((HDC)wp, sb.cw); if (m == WM_PRINT && (lp & PRF_NONCLIENT)) DefWindowProcW(h, m, wp, PRF_NONCLIENT); return 0;
    case WM_VSCROLL: {
        SCROLLINFO si;
        int pos = *scroll_ref();
        memset(&si, 0, sizeof si);
        si.cbSize = sizeof si;
        si.fMask = SIF_ALL;
        GetScrollInfo(h, SB_VERT, &si);
        switch (LOWORD(wp)) {
        case SB_LINEUP: pos -= S(40); break;
        case SB_LINEDOWN: pos += S(40); break;
        case SB_PAGEUP: pos -= (int)si.nPage; break;
        case SB_PAGEDOWN: pos += (int)si.nPage; break;
        case SB_THUMBTRACK: case SB_THUMBPOSITION: pos = si.nTrackPos; break;
        default: return 0;
        }
        scroll_to(pos);
        return 0;
    }
    case WM_MOUSEWHEEL: scroll_to(*scroll_ref() - (short)HIWORD(wp) * S(90) / WHEEL_DELTA); return 0;
    case WM_GETDLGCODE: return DLGC_WANTARROWS | DLGC_WANTCHARS | DLGC_WANTALLKEYS;
    case WM_KEYDOWN: on_key((unsigned)wp, app_mods()); return 0;
    case WM_SYSKEYDOWN: if (cmd_key((unsigned)wp, app_mods(), 0)) return 0; break;
    case WM_LBUTTONDOWN: {
        int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
        app_set_focus(h);
        if (y < tab_h()) { sidebar_tab(x < sb.cw / 2 ? 0 : 1); return 0; }
        if (sb.tab == 0) go_page(page_row_at(y)); else outline_click(outline_row_at(y), x);
        return 0;
    }
    case WM_CONTEXTMENU: {
        POINT p = {(short)LOWORD(lp), (short)HIWORD(lp)};
        int row;
        ScreenToClient(h, &p);
        if (sb.tab != 0) return 0;
        row = page_row_at(p.y);
        if (row >= 0) cmd_thumb_menu(row, (short)LOWORD(lp), (short)HIWORD(lp));
        return 0;
    }
    case WM_DESTROY:
        if (sb.mbmp) { SelectObject(sb.mdc, sb.mold); DeleteObject(sb.mbmp); sb.mbmp = NULL; }
        if (sb.mdc) { DeleteDC(sb.mdc); sb.mdc = NULL; }
        break;
    default: break;
    }
    return DefWindowProcW(h, m, wp, lp);
}

HWND sidebar_create(HWND parent, int dpi)
{
    WNDCLASSEXW wc;
    sb.dpi = dpi;
    sb.w = MulDiv(208, dpi, 96);
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = sidebar_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = SIDEBAR_CLASS;
    RegisterClassExW(&wc);
    sb.hwnd = CreateWindowExW(0, SIDEBAR_CLASS, L"", WS_CHILD | WS_VSCROLL | WS_CLIPSIBLINGS, 0, 0, sb.w, 100, parent, NULL, wc.hInstance, NULL);
    if (sb.hwnd) ImmAssociateContextEx(sb.hwnd, NULL, 0);          /* design 6.5: no input context, so the letter keys work in Hangul mode */
    sb.ol_sel = -1;
    sb.ol_loaded = 1;                                              /* no document yet: the empty state, not "loading" (WP-2.9c, C82) */
    return sb.hwnd;
}

/* ------------------------------------------------------------------ script hooks and the state */

void sidebar_dump(mk_json_out *j)
{
    int i, r0 = 0, r1 = -1;
    mk_json_begin_object(j);
    mk_json_kbool(j, "visible", sb.visible);
    mk_json_kint(j, "tab", sb.tab);
    mk_json_kint(j, "width", sb.visible ? sb.w : 0);
    mk_json_kint(j, "client_h", sb.ch);
    mk_json_kint(j, "pages", sb.npages);
    mk_json_kint(j, "current_page", sb.cur + 1);
    mk_json_kint(j, "scroll", *scroll_ref());
    if (sb.visible && sb.tab == 0 && sb.ytop) visible_rows(&r0, &r1);
    mk_json_kint(j, "first_row", r0 + 1);
    mk_json_kint(j, "last_row", r1 + 1);
    mk_json_kint(j, "thumbs_cached", sb.nth);
    mk_json_knum(j, "thumb_cache_mib", (double)sb.tbytes / 1048576.0);
    mk_json_knum(j, "thumb_cache_budget_mib", (double)THUMB_BUDGET / 1048576.0);
    {
        int have = 0;
        if (sb.visible && sb.tab == 0) for (i = r0; i <= r1; i++) if (th_find(i, thumb_scale(i))) have++;
        mk_json_kint(j, "visible_thumbs_ready", have);
        mk_json_kint(j, "visible_thumbs_wanted", r1 >= r0 ? r1 - r0 + 1 : 0);
    }
    mk_json_kbool(j, "outline_loaded", sb.ol_loaded);
    { char *u = app_w_to_utf8(outline_empty_text()); mk_json_kstr(j, "outline_empty_text", u ? u : ""); free(u); }          /* WP-2.9c: what the bookmark pane says when it has no rows */
    mk_json_kint(j, "outline_entries", sb.nol);
    mk_json_kint(j, "outline_rows", sb.nvis);
    mk_json_kint(j, "outline_selected", sb.ol_sel + 1);
    mk_json_kint(j, "outline_current", ol_current() + 1);
    mk_json_key(j, "outline");
    mk_json_begin_array(j);
    for (i = 0; i < sb.nol && i < 400; i++) {
        char *u = app_w_to_utf8(sb.ol[i].title ? sb.ol[i].title : L"");
        mk_json_begin_object(j);
        mk_json_kint(j, "level", sb.ol[i].level);
        mk_json_kint(j, "page", sb.ol[i].page);
        mk_json_kbool(j, "open", sb.ol[i].open);
        mk_json_kstr(j, "title", u ? u : "");
        mk_json_end_object(j);
        free(u);
    }
    mk_json_end_array(j);
    mk_json_end_object(j);
}

/* The client point of a thumbnail row or a bookmark row, scrolling it into view first (the self-test clicks there). 1 when it exists. */
int sidebar_point_of(int index, int *x, int *y)
{
    if (!sb.visible) return 0;
    if (sb.tab == 0) {
        if (!sb.ytop || index < 0 || index >= sb.npages) return 0;
        ensure_row_visible(sb.ytop[index], sb.ytop[index + 1]);
        changed();
        *x = sb.cw / 2;
        *y = tab_h() + sb.ytop[index] - sb.sy + thumb_h(index) / 2;
        return 1;
    }
    if (index < 0 || index >= sb.nvis) return 0;
    ensure_row_visible(index * row_h(), (index + 1) * row_h());
    changed();
    *x = S(8) + sb.ol[sb.vis[index]].level * S(14) + S(40);
    *y = tab_h() + index * row_h() - sb.ol_scroll + row_h() / 2;
    return 1;
}

HWND sidebar_hwnd(void) { return sb.hwnd; }

/* WP-1.18: pages were edited (0-based, -1 = all): their thumbnails are dropped and asked for again. */
void sidebar_pages_edited(int first0, int last0)
{
    int i;
    for (i = 0; i < sb.nth;) {
        if (first0 < 0 || (sb.th[i].page >= first0 && sb.th[i].page <= last0)) { sb.tbytes -= sb.th[i].bytes; free(sb.th[i].px); sb.th[i] = sb.th[--sb.nth]; }
        else i++;
    }
    if (sb.visible && sb.tab == 0) { request_thumbs(); if (sb.hwnd) InvalidateRect(sb.hwnd, NULL, FALSE); }
}
