/* annot_list.c: the annotation list panel (design 5.8, 6.2: F7; "task panel, 320 px, only while in use").
 *
 * One row per annotation of every page: type, page, author, and the text (the page text under a markup, else the comment). A click selects
 * the annotation and goes to its page; Up and Down move through the list (and select), Enter goes to the page, Delete removes the selected
 * annotation (the command table's key), the button at the top exports the comments (CSV, Markdown or text) through the core. Annotations of
 * other producers are listed like the rest and are never changed by listing. The window has no input context (design 6.5: letter keys work
 * in Hangul mode) and is also the receiver of the doc thread's answers (WM_MK_ANNOT) because it always exists, shown or not. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "annot_ui.h"

#include <imm.h>

#define PANEL_CLASS L"MEOK_ANNOTLIST"

static struct {
    HWND    hwnd;
    int     visible, dpi, w, cw, ch, scroll, mw, mh;
    HDC     mdc;
    HBITMAP mbmp, mold;
    RECT    btn;
} al;

#define S(x) MulDiv((x), al.dpi ? al.dpi : 96, 96)

static int head_h(void) { return S(32); }
static int row_h(void) { return S(46); }

static int total_h(void) { int n; annot_items(&n); return n * row_h(); }
static int view_h(void) { return al.ch - head_h() > 1 ? al.ch - head_h() : 1; }

static void clamp_scroll(void)
{
    int mx = total_h() - view_h();
    if (mx < 0) mx = 0;
    if (al.scroll > mx) al.scroll = mx;
    if (al.scroll < 0) al.scroll = 0;
}

static void update_bar(void)
{
    SCROLLINFO si;
    if (!al.hwnd) return;
    clamp_scroll();
    memset(&si, 0, sizeof si);
    si.cbSize = sizeof si;
    si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS | SIF_DISABLENOSCROLL;
    si.nMax = total_h() > 0 ? total_h() - 1 : 0;
    si.nPage = (UINT)view_h();
    si.nPos = al.scroll;
    SetScrollInfo(al.hwnd, SB_VERT, &si, TRUE);
}

static void changed(void)
{
    update_bar();
    if (al.hwnd && al.visible) InvalidateRect(al.hwnd, NULL, FALSE);
}

static void ensure_visible(int row)
{
    int y0 = row * row_h(), y1 = y0 + row_h();
    if (y0 < al.scroll) al.scroll = y0;
    else if (y1 > al.scroll + view_h()) al.scroll = y1 - view_h();
    clamp_scroll();
}

/* ------------------------------------------------------------------ painting */

static void paint_to(HDC dc, int w)
{
    RECT all = {0, 0, w, al.ch}, hd = {0, 0, w, head_h()};
    HBRUSH bg = CreateSolidBrush(th(TC_FIELD)), head = CreateSolidBrush(th(TC_BAR)), line = CreateSolidBrush(th(TC_LINE));
    HBRUSH sel = CreateSolidBrush(th(TC_SEL));
    HGDIOBJ old = SelectObject(dc, frame_font());
    const AItem *it;
    wchar_t t[160];
    int n, i, selected = annot_selected(), y;
    it = annot_items(&n);
    FillRect(dc, &all, bg);
    SetBkMode(dc, TRANSPARENT);
    for (i = 0; i < n; i++) {
        const AItem *a = &it[i];
        RECT r;
        wchar_t pg[24], l1[200];
        r.left = 0; r.right = w; r.top = head_h() + i * row_h() - al.scroll; r.bottom = r.top + row_h();
        if (r.bottom <= head_h() || r.top >= al.ch) continue;
        if (i == selected) FillRect(dc, &r, sel);
        { RECT sep = {S(8), r.bottom - 1, w, r.bottom}; FillRect(dc, &sep, line); }
        _snwprintf(pg, 24, ui_w(US_AL_PAGE), a->page);
        { wchar_t *au = app_utf8_to_w(a->author ? a->author : ""); _snwprintf(l1, 200, L"%ls  ·  %ls%ls%ls", annot_type_label(a->kind), pg, au && au[0] ? L"  ·  " : L"", au ? au : L""); free(au); }
        { RECT l = {S(10), r.top + S(5), w - S(8), r.top + S(5) + S(18)}; SetTextColor(dc, th(TC_TEXT)); DrawTextW(dc, l1, -1, &l, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS); }
        { RECT l = {S(10), r.top + S(24), w - S(8), r.bottom - S(3)}; SetTextColor(dc, th(TC_TEXT2)); DrawTextW(dc, a->line && a->line[0] ? a->line : ui_w(US_AL_NOTEXT), -1, &l, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS); }
    }
    if (n == 0) { RECT m = {S(12), head_h() + S(20), w - S(12), head_h() + S(80)}; SetTextColor(dc, th(TC_TEXT2)); ui_drawtext(dc, ui_w(annot_scanning() ? US_LOADING : US_AL_EMPTY), -1, &m, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX); }
    FillRect(dc, &hd, head);
    { RECT b = {0, head_h() - 1, w, head_h()}; FillRect(dc, &b, line); }
    { RECT b = {0, 0, 1, al.ch}; FillRect(dc, &b, line); }
    _snwprintf(t, 160, ui_w(US_AL_TITLE), n);
    { RECT l = {S(10), 0, w - S(110), head_h()}; SetTextColor(dc, th(TC_TEXT)); DrawTextW(dc, t, -1, &l, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS); }
    al.btn.left = w - S(98); al.btn.right = w - S(8); al.btn.top = S(4); al.btn.bottom = head_h() - S(5);
    y = n > 0;
    { HBRUSH bb = CreateSolidBrush(y ? th(TC_BAR_HOT) : th(TC_BAR)); FillRect(dc, &al.btn, bb); FrameRect(dc, &al.btn, line); DeleteObject(bb); }
    SetTextColor(dc, y ? th(TC_TEXT) : th(TC_TEXT_OFF));
    { RECT l = al.btn; DrawTextW(dc, ui_w(US_AL_EXPORT), -1, &l, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX); }
    SelectObject(dc, old);
    DeleteObject(bg); DeleteObject(head); DeleteObject(line); DeleteObject(sel);
}

/* ------------------------------------------------------------------ input */

static int row_at(int y)
{
    int n, i = (y - head_h() + al.scroll) / row_h();
    annot_items(&n);
    return y >= head_h() && i >= 0 && i < n ? i : -1;
}

static void on_key(unsigned vk, int mods)
{
    int n, cur = annot_selected(), to = cur;
    annot_items(&n);
    if (!(mods & (KM_CTRL | KM_ALT)) && n > 0) {
        switch (vk) {
        case VK_UP: to = cur < 0 ? n - 1 : cur > 0 ? cur - 1 : 0; break;
        case VK_DOWN: to = cur < 0 ? 0 : cur + 1 < n ? cur + 1 : n - 1; break;
        case VK_HOME: to = 0; break;
        case VK_END: to = n - 1; break;
        case VK_RETURN: if (cur >= 0) annot_select_item(cur, 1); return;
        default: break;
        }
        if (to != cur && to >= 0) { annot_select_item(to, 0); ensure_visible(to); changed(); return; }
    }
    if (vk == VK_ESCAPE && !(mods & (KM_CTRL | KM_ALT))) { app_set_focus(canvas_hwnd()); return; }
    cmd_key(vk, mods, 0);
}

static LRESULT CALLBACK panel_proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_MK_ANNOT: annot_on_result((void *)lp); return 0;
    case WM_MK_ANNOT_END: annot_editor_msg((int)wp, (int)lp); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_SIZE: { RECT rc; GetClientRect(h, &rc); al.cw = rc.right; al.ch = rc.bottom; if (al.visible) changed(); return 0; }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        if (al.cw > 0 && al.ch > 0) {
            if (!al.mdc) al.mdc = CreateCompatibleDC(dc);
            if (!al.mbmp || al.mw != al.cw || al.mh != al.ch) {
                if (al.mbmp) { SelectObject(al.mdc, al.mold); DeleteObject(al.mbmp); }
                al.mbmp = CreateCompatibleBitmap(dc, al.cw, al.ch);
                al.mold = (HBITMAP)SelectObject(al.mdc, al.mbmp);
                al.mw = al.cw; al.mh = al.ch;
            }
            paint_to(al.mdc, al.cw);
            BitBlt(dc, 0, 0, al.cw, al.ch, al.mdc, 0, 0, SRCCOPY);
        }
        EndPaint(h, &ps);
        return 0;
    }
    case WM_PRINT: case WM_PRINTCLIENT: paint_to((HDC)wp, al.cw); if (m == WM_PRINT && (lp & PRF_NONCLIENT)) DefWindowProcW(h, m, wp, PRF_NONCLIENT); return 0;
    case WM_VSCROLL: {
        SCROLLINFO si;
        int pos = al.scroll;
        memset(&si, 0, sizeof si);
        si.cbSize = sizeof si;
        si.fMask = SIF_ALL;
        GetScrollInfo(h, SB_VERT, &si);
        switch (LOWORD(wp)) {
        case SB_LINEUP: pos -= row_h(); break;
        case SB_LINEDOWN: pos += row_h(); break;
        case SB_PAGEUP: pos -= (int)si.nPage; break;
        case SB_PAGEDOWN: pos += (int)si.nPage; break;
        case SB_THUMBTRACK: case SB_THUMBPOSITION: pos = si.nTrackPos; break;
        default: return 0;
        }
        al.scroll = pos; clamp_scroll(); changed();
        return 0;
    }
    case WM_MOUSEWHEEL: al.scroll -= (short)HIWORD(wp) * (row_h() * 2) / WHEEL_DELTA; clamp_scroll(); changed(); return 0;
    case WM_GETDLGCODE: return DLGC_WANTARROWS | DLGC_WANTCHARS | DLGC_WANTALLKEYS;
    case WM_KEYDOWN: on_key((unsigned)wp, app_mods()); return 0;
    case WM_SYSKEYDOWN: if (cmd_key((unsigned)wp, app_mods(), 0)) return 0; break;
    case WM_LBUTTONDOWN: {
        int x = (short)LOWORD(lp), y = (short)HIWORD(lp), r;
        POINT p = {x, y};
        app_set_focus(h);
        if (PtInRect(&al.btn, p)) { annot_export_ask(); return 0; }
        r = row_at(y);
        if (r >= 0) annot_select_item(r, 1);
        return 0;
    }
    case WM_DESTROY:
        if (al.mbmp) { SelectObject(al.mdc, al.mold); DeleteObject(al.mbmp); al.mbmp = NULL; }
        if (al.mdc) { DeleteDC(al.mdc); al.mdc = NULL; }
        break;
    default: break;
    }
    return DefWindowProcW(h, m, wp, lp);
}

HWND annot_panel_create(HWND parent, int dpi)
{
    WNDCLASSEXW wc;
    al.dpi = dpi;
    al.w = S(320);
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = panel_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = PANEL_CLASS;
    RegisterClassExW(&wc);
    al.hwnd = CreateWindowExW(0, PANEL_CLASS, L"", WS_CHILD | WS_VSCROLL | WS_CLIPSIBLINGS, 0, 0, al.w, 100, parent, NULL, wc.hInstance, NULL);
    if (al.hwnd) ImmAssociateContextEx(al.hwnd, NULL, 0);
    return al.hwnd;
}

HWND annot_panel_hwnd(void) { return al.hwnd; }
int annot_panel_visible(void) { return al.visible; }
int annot_panel_width(void) { return al.visible ? al.w : 0; }
void annot_panel_set_dpi(int dpi) { al.dpi = dpi; al.w = S(320); changed(); }
void annot_panel_move(int x, int y, int w, int h) { if (al.hwnd) MoveWindow(al.hwnd, x, y, w, h, TRUE); }

void annot_panel_toggle(void)
{
    al.visible = !al.visible;
    if (al.hwnd) ShowWindow(al.hwnd, al.visible ? SW_SHOWNA : SW_HIDE);
    frame_relayout();
    if (al.visible) { int s = annot_selected(); if (s >= 0) ensure_visible(s); changed(); app_set_focus(al.hwnd); }
    else app_set_focus(canvas_hwnd());
}

void annot_panel_changed(void)
{
    int s = annot_selected();
    if (s >= 0 && al.visible) ensure_visible(s);
    changed();
}

int annot_panel_row_point(int row, int *x, int *y)
{
    int n;
    annot_items(&n);
    if (!al.visible || row < 0 || row >= n) return 0;
    ensure_visible(row);
    changed();
    *x = al.cw / 2;
    *y = head_h() + row * row_h() - al.scroll + row_h() / 2;
    return 1;
}

int annot_panel_button_point(int *x, int *y)
{
    if (!al.visible) return 0;
    *x = (al.btn.left + al.btn.right) / 2;
    *y = (al.btn.top + al.btn.bottom) / 2;
    return al.btn.right > al.btn.left;
}

void annot_panel_dump(mk_json_out *j)
{
    int n, i;
    char *u;
    wchar_t t[160];
    const AItem *it = annot_items(&n);
    _snwprintf(t, 160, ui_w(US_AL_TITLE), n);
    mk_json_begin_object(j);
    mk_json_kbool(j, "visible", al.visible);
    mk_json_kint(j, "width", annot_panel_width());
    mk_json_kint(j, "rows", n);
    mk_json_kint(j, "row_h", row_h());
    mk_json_kint(j, "scroll", al.scroll);
    mk_json_kint(j, "selected_row", annot_selected() + 1);
    u = app_w_to_utf8(t); mk_json_kstr(j, "title", u ? u : ""); free(u);
    mk_json_key(j, "rows_text");
    mk_json_begin_array(j);
    for (i = 0; i < n && i < 100; i++) {
        mk_json_begin_object(j);
        u = app_w_to_utf8(annot_type_label(it[i].kind)); mk_json_kstr(j, "type", u ? u : ""); free(u);
        mk_json_kint(j, "page", it[i].page);
        u = app_w_to_utf8(it[i].line ? it[i].line : L""); mk_json_kstr(j, "text", u ? u : ""); free(u);
        mk_json_end_object(j);
    }
    mk_json_end_array(j);
    mk_json_end_object(j);
}
