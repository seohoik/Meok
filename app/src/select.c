/* select.c: text selection on the page (design 6.2): drag selects, a double click a word, a triple click a line; Ctrl+C copies as
 * Unicode; a small bar with 가림, 형광펜, 밑줄, 복사 and 이 글자 모두 찾기 appears over the selection.
 *
 * Threads (design 4.2). The text index of a page is built by the doc thread (mk_text_page) and handed to the UI thread by
 * WM_MK_TEXT; the UI thread keeps 16 of them (design 4.3) and calls mk_text_select on them, which works on that plain data and
 * touches no document, so a drag never waits for the doc thread once the page has arrived. The first mouse-down on a page asks for
 * its index; the selection is computed as soon as it arrives (perf500: 1.4 ms of doc-thread time).
 *
 * Selection is on one page, the page where the drag began; a drag beyond it selects to its start or end. The self-test never takes
 * the mouse capture, a timer or the system clipboard (it must not disturb the desktop it runs on). */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"

#define MAX_TP   16
#define SEL_TIMER 0x5E1
#define SEL_BLUE RGB(0x33, 0x99, 0xFF)

typedef struct { int page; mk_textpage *t; unsigned long used; } TP;
typedef struct { RECT r; int cmd; } Btn;

static struct {
    TP        tp[MAX_TP];
    int       ntp, asked[MAX_TP], nasked;
    unsigned long tick;
    int       page, mode, dragging, moved, all;
    float     ax, ay, bx, by;
    mk_quad  *q;                 /* one per run of text; grows with the selection (1.0.1: it held 256, and a mark made from a larger selection left the rest) */
    int       nq, qcap;
    wchar_t  *w;                 /* the selected text, "\n" between rows, "\t" between cells */
    char     *utf8;
    wchar_t  *cw;                /* the same for the clipboard: with the word spaces a Korean file only implies by position (C#10) */
    double    t_click;
    int       n_click;
    POINT     p_click;
    int       bar_on, nbtn;
    RECT      bar;
    Btn       btn[5];
    HDC       adc;
    HBITMAP   abmp, aold;
} sl;
/* C105 (WP-3.2): zero-initialised, so the state is in .bss and not 'in the file'; its non-zero start values are set by sel_init_state(), the first thing mk_app_main_utf8 does. */
void sel_init_state(void) { sl.page = -1; }

/* ------------------------------------------------------------------ translucent boxes (also used by the find highlights) */

void ov_quad(HDC dc, const mk_quad *q, int px, int py, float scale, COLORREF c, int alpha)
{
    BLENDFUNCTION bf = {AC_SRC_OVER, 0, (BYTE)alpha, 0};
    const float *f = &q->ulx;
    float x0 = f[0], x1 = f[0], y0 = f[1], y1 = f[1];
    int k, dx, dy, dw, dh;
    for (k = 2; k < 8; k += 2) { if (f[k] < x0) x0 = f[k]; if (f[k] > x1) x1 = f[k]; if (f[k + 1] < y0) y0 = f[k + 1]; if (f[k + 1] > y1) y1 = f[k + 1]; }
    dx = px + (int)floorf(x0 * scale); dy = py + (int)floorf(y0 * scale);
    dw = px + (int)ceilf(x1 * scale) - dx; dh = py + (int)ceilf(y1 * scale) - dy;
    if (dw < 1) dw = 1;
    if (dh < 1) dh = 1;
    if (!sl.adc) {
        sl.adc = CreateCompatibleDC(dc);
        sl.abmp = CreateCompatibleBitmap(dc, 1, 1);
        if (!sl.adc || !sl.abmp) return;
        sl.aold = (HBITMAP)SelectObject(sl.adc, sl.abmp);
    }
    SetPixelV(sl.adc, 0, 0, c);
    AlphaBlend(dc, dx, dy, dw, dh, sl.adc, 0, 0, 1, 1, bf);
}

void ov_free(void)
{
    if (sl.adc) { SelectObject(sl.adc, sl.aold); DeleteObject(sl.abmp); DeleteDC(sl.adc); }
    sl.adc = NULL; sl.abmp = NULL;
}

/* ------------------------------------------------------------------ text pages (16, LRU) */

static mk_textpage *tp_get(int page, int ask)
{
    int i;
    for (i = 0; i < sl.ntp; i++) if (sl.tp[i].page == page) { sl.tp[i].used = ++sl.tick; return sl.tp[i].t; }
    if (!ask) return NULL;
    for (i = 0; i < sl.nasked; i++) if (sl.asked[i] == page) return NULL;
    if (sl.nasked < MAX_TP) sl.asked[sl.nasked++] = page;
    dt_want_text(page, frame_doc());
    return NULL;
}

static void tp_free_all(void)
{
    int i;
    for (i = 0; i < sl.ntp; i++) mk_text_free(sl.tp[i].t);
    sl.ntp = sl.nasked = 0;
}

/* ------------------------------------------------------------------ the selection */

static void sel_reset(void)
{
    free(sl.w); free(sl.utf8); free(sl.cw);
    sl.w = NULL; sl.utf8 = NULL; sl.cw = NULL;
    sl.nq = 0; sl.page = -1; sl.dragging = sl.moved = sl.all = 0; sl.bar_on = 0; sl.nbtn = 0;
}

void sel_clear(void)
{
    int had = sl.page >= 0;
    if (sl.dragging && !st_active() && GetCapture() == canvas_hwnd()) ReleaseCapture();
    sel_reset();
    if (had) canvas_invalidate();
}

int sel_has(void) { return sl.page >= 0 && sl.nq > 0; }
const wchar_t *sel_text(void) { return sl.w ? sl.w : L""; }

/* WP-1.18: the selection as a page and its quads, for the annotation tools (the pointer is valid until the selection changes) */
int sel_quads(int *page0, const mk_quad **q, int *n)
{
    if (!sel_has()) return 0;
    *page0 = sl.page; *q = sl.q; *n = sl.nq;
    return 1;
}

void sel_doc_changed(void)
{
    tp_free_all();
    sel_reset();
    sl.n_click = 0;
}

/* 1.1: the content of these pages (0-based, -1 = all) was changed: what was read from them is out of date. Their text is asked for again when it is needed, and a selection on one of them goes:
 * the letters under it are others now, and Ctrl+C, a highlight or a redaction mark went by the text and the places of before. An answer that is still on its way was made before the change or
 * after it, and comes in that order, so nothing else has to be remembered. */
void sel_pages_changed(int first, int last)
{
    int i;
    for (i = sl.ntp - 1; i >= 0; i--) if (first < 0 || (sl.tp[i].page >= first && sl.tp[i].page <= last)) { mk_text_free(sl.tp[i].t); sl.tp[i] = sl.tp[--sl.ntp]; }
    if (sl.page >= 0 && (first < 0 || (sl.page >= first && sl.page <= last))) { sel_clear(); sl.n_click = 0; }
}

static void recompute(void)
{
    mk_textpage *t;
    char *u = NULL;
    int n = 0;
    if (sl.page < 0) return;
    t = tp_get(sl.page, 1);
    if (!t) return;                                              /* asked for; sel_on_text comes back here */
    for (;;) {                                                   /* a full list may be a cut one: a larger one is tried until there is room to spare */
        mk_quad *q;
        if (sl.qcap && mk_text_select(t, sl.ax, sl.ay, sl.bx, sl.by, sl.all ? MK_SEL_ALL : sl.mode, sl.q, sl.qcap, &n, &u) != MK_OK) { sl.nq = 0; return; }
        if (n < sl.qcap) break;
        free(u); u = NULL;
        q = (mk_quad *)realloc(sl.q, (size_t)(sl.qcap ? sl.qcap * 4 : 256) * sizeof *q);
        if (!q) { sl.nq = 0; return; }                           /* no selection is better than a part of one */
        sl.q = q; sl.qcap = sl.qcap ? sl.qcap * 4 : 256;
    }
    free(sl.utf8); free(sl.w); free(sl.cw);
    sl.utf8 = u;
    sl.nq = n;
    sl.w = app_utf8_to_w(u ? u : "");
    sl.cw = NULL;
    {
        int nc = 0;
        char *uc = NULL;                                         /* the clipboard form: same range, word spaces added where the file implies them */
        if (mk_text_select(t, sl.ax, sl.ay, sl.bx, sl.by, (sl.all ? MK_SEL_ALL : sl.mode) | MK_SEL_COPY, NULL, 0, &nc, &uc) == MK_OK && uc) sl.cw = app_utf8_to_w(uc);
        free(uc);
    }
}

void sel_on_text(dt_text *m)
{
    int i, k;
    if (m->doc != frame_doc()) { mk_text_free(m->t); free(m); return; }
    for (i = 0; i < sl.nasked; i++) if (sl.asked[i] == m->page) { sl.asked[i] = sl.asked[--sl.nasked]; break; }
    if (m->t) {
        for (i = 0; i < sl.ntp; i++) if (sl.tp[i].page == m->page) break;
        if (i == sl.ntp) {
            if (sl.ntp == MAX_TP) {                              /* the least recently used page goes */
                for (k = 1, i = 0; k < sl.ntp; k++) if (sl.tp[k].used < sl.tp[i].used) i = k;
                mk_text_free(sl.tp[i].t);
            } else sl.ntp++;
        } else mk_text_free(sl.tp[i].t);
        sl.tp[i].page = m->page; sl.tp[i].t = m->t; sl.tp[i].used = ++sl.tick;
    }
    if (m->page == sl.page) {
        recompute();
        if (!sl.dragging && sl.nq > 0) sl.bar_on = 1;
        canvas_invalidate();
    }
    free(m);
}

/* ------------------------------------------------------------------ the mini-bar */

static const int k_bar_cmd[5] = {CMD_MARK_SEL, CMD_HIGHLIGHT, CMD_UNDERLINE, CMD_COPY, CMD_FIND_ALL};
static const int k_bar_str[5] = {US_MB_REDACT, US_MB_HIGHLIGHT, US_MB_UNDERLINE, US_MB_COPY, US_MB_FINDALL};

/* Lays the bar out over the first quad of the selection (below the last one when there is no room above). Returns 0 when the page is
 * not on the screen. */
static int bar_layout(HDC dc)
{
    int ox, oy, cw, ch, i, x, h, pad, w = 0, tw[5];
    const float *f;
    float qx = 1e30f, qy = 1e30f, qy2 = -1e30f;
    float sc = canvas_scale();
    HGDIOBJ old;
    SIZE sz;
    if (!sl.bar_on || sl.nq < 1 || !canvas_page_origin(sl.page, &ox, &oy)) return 0;
    canvas_client_size(&cw, &ch);
    f = &sl.q[0].ulx;
    for (i = 0; i < 8; i += 2) { if (f[i] < qx) qx = f[i]; if (f[i + 1] < qy) qy = f[i + 1]; }
    f = &sl.q[sl.nq - 1].ulx;
    for (i = 0; i < 8; i += 2) if (f[i + 1] > qy2) qy2 = f[i + 1];
    old = SelectObject(dc, frame_font());
    pad = MulDiv(10, frame_dpi(), 96);
    h = MulDiv(26, frame_dpi(), 96);
    for (i = 0; i < 5; i++) {
        const wchar_t *t = ui_w(k_bar_str[i]);
        GetTextExtentPoint32W(dc, t, (int)wcslen(t), &sz);
        tw[i] = sz.cx + 2 * pad;
        w += tw[i];
    }
    SelectObject(dc, old);
    x = ox + (int)(qx * sc);
    if (x + w > cw - 4) x = cw - 4 - w;
    if (x < 4) x = 4;
    sl.bar.left = x; sl.bar.right = x + w;
    sl.bar.top = oy + (int)(qy * sc) - h - MulDiv(4, frame_dpi(), 96);
    sl.bar.bottom = sl.bar.top + h;
    if (sl.bar.top < 2) { sl.bar.top = oy + (int)ceilf(qy2 * sc) + MulDiv(4, frame_dpi(), 96); sl.bar.bottom = sl.bar.top + h; }
    if (sl.bar.bottom < 0 || sl.bar.top > ch) return 0;
    for (i = 0, x = sl.bar.left; i < 5; i++) {
        sl.btn[i].r.left = x; sl.btn[i].r.right = x + tw[i]; sl.btn[i].r.top = sl.bar.top; sl.btn[i].r.bottom = sl.bar.bottom;
        sl.btn[i].cmd = k_bar_cmd[i];
        x += tw[i];
    }
    sl.nbtn = 5;
    return 1;
}

void sel_paint_bar(HDC dc)
{
    HBRUSH bg, line;
    HGDIOBJ old;
    int i;
    if (sl.dragging || !bar_layout(dc)) { sl.nbtn = 0; return; }
    bg = CreateSolidBrush(th_dark() ? th(TC_BAR) : RGB(0xFA, 0xFA, 0xFA));
    line = CreateSolidBrush(RGB(0x90, 0x90, 0x90));
    FillRect(dc, &sl.bar, bg);
    FrameRect(dc, &sl.bar, line);
    old = SelectObject(dc, frame_font());
    SetBkMode(dc, TRANSPARENT);
    for (i = 0; i < sl.nbtn; i++) {
        RECT r = sl.btn[i].r;
        SetTextColor(dc, cmd_enabled(sl.btn[i].cmd) ? th(TC_TEXT) : th(TC_TEXT_OFF));
        DrawTextW(dc, ui_w(k_bar_str[i]), -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        if (i > 0) { RECT s = {r.left, r.top + 4, r.left + 1, r.bottom - 4}; FillRect(dc, &s, line); }
    }
    SelectObject(dc, old);
    DeleteObject(bg);
    DeleteObject(line);
}

/* The client point in the middle of mini-bar button i (the self-test clicks there). 0 when the bar is not shown. */
int sel_bar_point(int i, int *x, int *y)
{
    if (!sl.bar_on || sl.nbtn < 1 || i < 0 || i >= sl.nbtn) return 0;
    *x = (sl.btn[i].r.left + sl.btn[i].r.right) / 2;
    *y = (sl.btn[i].r.top + sl.btn[i].r.bottom) / 2;
    return 1;
}

static int bar_hit(int x, int y)
{
    POINT p = {x, y};
    int i;
    if (!sl.bar_on || sl.dragging) return -1;
    for (i = 0; i < sl.nbtn; i++) if (PtInRect(&sl.btn[i].r, p)) return i;
    return -1;
}

void sel_paint_page(HDC dc, int page0, int px, int py, float scale)
{
    int i;
    if (page0 != sl.page) return;
    for (i = 0; i < sl.nq; i++) ov_quad(dc, &sl.q[i], px, py, scale, SEL_BLUE, 100);
}

/* ------------------------------------------------------------------ mouse */

static void drag_to(int x, int y)
{
    int ox, oy;
    float sc = canvas_scale();
    if (!canvas_page_origin(sl.page, &ox, &oy) || sc <= 0) return;
    sl.bx = (float)(x - ox) / sc;
    sl.by = (float)(y - oy) / sc;
}

static void autoscroll(void)
{
    POINT p;
    RECT rc;
    int dy = 0;
    if (!sl.dragging || st_active()) return;
    GetCursorPos(&p);
    ScreenToClient(canvas_hwnd(), &p);
    GetClientRect(canvas_hwnd(), &rc);
    if (p.y < 0) dy = p.y / 2 - 8; else if (p.y > rc.bottom) dy = (p.y - rc.bottom) / 2 + 8;
    if (!dy) return;
    canvas_scroll_by(0, dy);
    drag_to(p.x, p.y);
    recompute();
    canvas_invalidate();
}

int sel_mouse(UINT msg, WPARAM wp, LPARAM lp)
{
    int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
    (void)wp;
    switch (msg) {
    case WM_LBUTTONDOWN: {
        int p = 0, b, near_same;
        float xp = 0, yp = 0;
        double now = app_ms();
        if (canvas_state() != 2) return 0;
        if ((b = bar_hit(x, y)) >= 0) { cmd_run(sl.btn[b].cmd); return 1; }
        if (!canvas_client_to_page(x, y, &p, &xp, &yp)) { sel_clear(); sl.n_click = 0; return 1; }       /* the grey around the pages: nothing to select, the selection goes */
        near_same = abs(x - sl.p_click.x) <= GetSystemMetrics(SM_CXDOUBLECLK) / 2 && abs(y - sl.p_click.y) <= GetSystemMetrics(SM_CYDOUBLECLK) / 2;
        sl.n_click = (sl.n_click > 0 && near_same && now - sl.t_click <= (double)GetDoubleClickTime()) ? (sl.n_click >= 3 ? 3 : sl.n_click + 1) : 1;
        sl.t_click = now;
        sl.p_click.x = x; sl.p_click.y = y;
        sel_reset();
        sl.page = p;
        sl.mode = sl.n_click == 1 ? MK_SEL_CHAR : sl.n_click == 2 ? MK_SEL_WORD : MK_SEL_LINE;
        sl.ax = sl.bx = xp; sl.ay = sl.by = yp;
        sl.dragging = 1;
        if (!st_active()) { SetCapture(canvas_hwnd()); SetTimer(canvas_hwnd(), SEL_TIMER, 40, NULL); }
        recompute();
        canvas_invalidate();
        return 1;
    }
    case WM_MOUSEMOVE:
        if (!sl.dragging) return 0;
        if (!sl.moved && abs(x - sl.p_click.x) < 3 && abs(y - sl.p_click.y) < 3) return 1;
        sl.moved = 1;
        drag_to(x, y);
        recompute();
        canvas_invalidate();
        return 1;
    case WM_LBUTTONUP:
        if (!sl.dragging) return 0;
        sl.dragging = 0;
        if (!st_active()) { if (GetCapture() == canvas_hwnd()) ReleaseCapture(); KillTimer(canvas_hwnd(), SEL_TIMER); }
        if (!sl.moved && sl.mode == MK_SEL_CHAR) sel_reset();                                                /* a plain click clears */
        else sl.bar_on = sl.nq > 0;
        canvas_invalidate();
        return 1;
    case WM_CAPTURECHANGED:
        if (sl.dragging) { sl.dragging = 0; sl.bar_on = sl.nq > 0; if (!st_active()) KillTimer(canvas_hwnd(), SEL_TIMER); }
        return 0;
    case WM_TIMER:
        if (wp == SEL_TIMER) autoscroll();
        return 1;
    default: return 0;
    }
}

/* ------------------------------------------------------------------ commands: copy, select all, find all */

void sel_copy(void)
{
    wchar_t *out;
    size_t i, n, k = 0;
    const wchar_t *src = sl.cw ? sl.cw : sl.w;
    if (!sel_has() || !src) return;
    n = wcslen(src);
    out = (wchar_t *)malloc((2 * n + 1) * sizeof(wchar_t));
    if (!out) return;
    for (i = 0; i < n; i++) { if (src[i] == L'\n') out[k++] = L'\r'; out[k++] = src[i]; }      /* the clipboard's line ends */
    out[k] = 0;
    app_clip_set(out);
    free(out);
}

void sel_all(void)
{
    if (canvas_state() != 2) return;
    sel_reset();
    sl.page = canvas_page() - 1;
    sl.mode = MK_SEL_ALL;
    sl.all = 1;
    recompute();
    if (sl.nq > 0) sl.bar_on = 1;
    canvas_invalidate();
}

void sel_find_all(void)
{
    wchar_t t[512];
    size_t i, k = 0;
    if (!sel_has() || !sl.w) return;
    for (i = 0; sl.w[i] && k + 1 < 512; i++) {
        wchar_t c = sl.w[i];
        if (c == L'\n' || c == L'\t') c = L' ';
        if (c == L' ' && (k == 0 || t[k - 1] == L' ')) continue;
        t[k++] = c;
    }
    while (k > 0 && t[k - 1] == L' ') k--;
    t[k] = 0;
    if (k) find_text(t);
}

void sel_dump(mk_json_out *j)
{
    int i;
    mk_json_begin_object(j);
    mk_json_kbool(j, "has", sel_has());
    mk_json_kint(j, "page", sl.page + 1);
    mk_json_kint(j, "mode", sl.all ? MK_SEL_ALL : sl.mode);
    mk_json_kint(j, "quads", sl.nq);
    mk_json_kstr(j, "text", sl.utf8 ? sl.utf8 : "");
    mk_json_kbool(j, "dragging", sl.dragging);
    mk_json_kint(j, "text_pages_cached", sl.ntp);
    {
        char *c = app_w_to_utf8(app_clip_test());
        mk_json_kstr(j, "clipboard", c ? c : "");
        free(c);
    }
    mk_json_key(j, "minibar");
    mk_json_begin_object(j);
    mk_json_kbool(j, "shown", sl.bar_on && sl.nbtn > 0);
    mk_json_key(j, "buttons");
    mk_json_begin_array(j);
    for (i = 0; i < 5; i++) {
        char *u = app_w_to_utf8(ui_w(k_bar_str[i]));
        mk_json_begin_object(j);
        mk_json_kstr(j, "label", u ? u : "");
        mk_json_kstr(j, "command", cmd_get(k_bar_cmd[i])->name);
        mk_json_kbool(j, "enabled", cmd_enabled(k_bar_cmd[i]));
        mk_json_end_object(j);
        free(u);
    }
    mk_json_end_array(j);
    mk_json_end_object(j);
    mk_json_end_object(j);
}
