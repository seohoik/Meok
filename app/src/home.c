/* home.c: the home screen (design 6.3, 5.9), shown over the page canvas while no document is open or opening. WP-1.15.
 *
 * What it shows: an unclosed-documents row (only when session.tsv names a window whose process is gone; nothing reopens by itself), the
 * pinned files, the recent files, the five folders opened most in the last 30 days, a filter box, and a footer with the keys and
 * "기록 지우기". An empty history shows only the open button and the SumatraPDF import (6.3). A missing file stays in its place, grey
 * with "(없음)": the checker thread re-asks on every display (5.9), Enter on it asks where the file went (the entry then follows the
 * file), Delete removes it.
 *
 * Keys. The filter box has the keyboard, so typing filters at once and the IME works. Up, Down, PgUp and PgDn move the highlight and
 * hand the keyboard to the list; there P pins or unpins, Delete removes, Esc or Tab returns to the filter, and any other character goes
 * back into the filter. Enter opens, Ctrl+Enter shows the folder. In both places the Ctrl, Alt and F-key commands of the table work.
 * The window has no input context (ImmAssociateContextEx), so a letter key reaches it in Hangul mode as well (design 6.5).
 *
 * Everything on the list comes from the UI thread's snapshot of history.tsv (history.c); this file never touches a file of the profile. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>

#include "history.h"

#include <imm.h>
#include <shellapi.h>

#define HOME_CLASS L"MEOK_HOME"
#define MAX_RECENT_DEFAULT 30
#define MAX_RECENT_FILTER  200
#define MAX_SPAWN 8

enum { R_HEAD, R_FILE, R_FOLDER, R_UNCLOSED };
typedef struct { int kind, hi, y, h; wchar_t *text; } Row;

static struct {
    HWND    hwnd, edit;
    int     dpi, w, h, shown, list_mode, armed, empty, cx, cw, top, total, sel;
    HFONT   bold, big;
    Row    *rows;
    int     nrows;
    wchar_t filter[200];
    RECT    r_open, r_folders, r_import, r_filter, r_list, r_clear;
    char    sel_path[1040];
    int     sel_kind;
    char    locate_old[1040], last_folder[1040], last_dialog[1040], spawn[MAX_SPAWN][1100];
    int     nspawn, import_blocked;
    double  first_paint_ms;
} hm;

static int S(int v) { return MulDiv(v, hm.dpi ? hm.dpi : 96, 96); }
HWND home_hwnd(void) { return hm.hwnd; }
HWND home_edit(void) { return hm.edit; }

HWND app_main_target(void)
{
    if (!hm.shown) return canvas_hwnd();
    return hm.list_mode || hm.empty ? hm.hwnd : hm.edit;
}
int home_visible(void) { return hm.shown; }

/* ------------------------------------------------------------------ the model: rows from the snapshot */

static int selectable(int kind) { return kind != R_HEAD; }

static void rows_free(void)
{
    int i;
    for (i = 0; i < hm.nrows; i++) free(hm.rows[i].text);
    free(hm.rows);
    hm.rows = NULL;
    hm.nrows = 0;
}

static Row *add_row(int kind, int hi, const wchar_t *text)
{
    Row *r;
    hm.rows = (Row *)realloc(hm.rows, (size_t)(hm.nrows + 1) * sizeof(Row));
    r = &hm.rows[hm.nrows++];
    r->kind = kind;
    r->hi = hi;
    r->text = text ? _wcsdup(text) : NULL;
    r->h = S(kind == R_HEAD ? 32 : kind == R_FILE ? 28 : kind == R_FOLDER ? 26 : 34);
    return r;
}

static int row_path(const Row *r, char *out, size_t cap)                  /* the identity of a row, to keep the highlight across a rebuild */
{
    out[0] = 0;
    if (r->kind == R_FILE) { const hist_entry *e = hist_entry_at(r->hi); if (e) snprintf(out, cap, "%s", e->path); }
    else if (r->kind == R_FOLDER && r->text) WideCharToMultiByte(CP_UTF8, 0, r->text, -1, out, (int)cap, NULL, NULL);
    return r->kind;
}

static const wchar_t *base_of(const wchar_t *p) { const wchar_t *s = wcsrchr(p, L'\\'); return s ? s + 1 : p; }

/* the five folders with the most opens among the files opened in the last 30 days (5.9; the count is the file's lifetime count, since
 * history.tsv keeps no list of opens) */
static int top_folders(wchar_t words[][100], int nw, wchar_t out[5][1040])
{
    static struct { wchar_t dir[1040]; long long score; char newest[32]; } f[512];
    int nf = 0, i, k, n = 0;
    FILETIME now, ft;
    ULARGE_INTEGER un, ut;
    GetSystemTimeAsFileTime(&now);
    un.LowPart = now.dwLowDateTime; un.HighPart = now.dwHighDateTime;
    for (i = 0; i < hist_count(); i++) {
        const hist_entry *e = hist_entry_at(i);
        wchar_t w[1040], *s;
        if (!e->opened[0] || !hist_parse_time(e->opened, &ft)) continue;
        ut.LowPart = ft.dwLowDateTime; ut.HighPart = ft.dwHighDateTime;
        if (un.QuadPart < ut.QuadPart || (un.QuadPart - ut.QuadPart) / 10000000ULL > 30ULL * 86400ULL) continue;
        MultiByteToWideChar(CP_UTF8, 0, e->path, -1, w, 1040);
        s = wcsrchr(w, L'\\');
        if (!s) continue;
        *s = 0;
        for (k = 0; k < nf; k++) if (!_wcsicmp(f[k].dir, w)) break;
        if (k == nf) { if (nf == 512) continue; nf++; _snwprintf(f[k].dir, 1040, L"%ls", w); f[k].score = 0; f[k].newest[0] = 0; }
        f[k].score += e->count > 0 ? e->count : 1;
        if (strcmp(e->opened, f[k].newest) > 0) snprintf(f[k].newest, sizeof f[k].newest, "%s", e->opened);
    }
    while (n < 5) {
        int best = -1;
        for (k = 0; k < nf; k++) {
            int j, ok = 1;
            wchar_t lw[1040];
            if (f[k].score < 0) continue;
            for (j = 0; f[k].dir[j] && j < 1039; j++) lw[j] = (wchar_t)towlower(f[k].dir[j]);
            lw[j] = 0;
            for (j = 0; j < nw; j++) if (!wcsstr(lw, words[j])) ok = 0;
            if (!ok) continue;
            if (best < 0 || f[k].score > f[best].score || (f[k].score == f[best].score && strcmp(f[k].newest, f[best].newest) > 0)) best = k;
        }
        if (best < 0) break;
        _snwprintf(out[n++], 1040, L"%ls", f[best].dir);
        f[best].score = -1;
    }
    return n;
}

static void split_words(wchar_t words[][100], int *nw)
{
    size_t j = 0;
    *nw = 0;
    while (hm.filter[j] && *nw < 8) {
        size_t k = 0;
        while (hm.filter[j] == L' ') j++;
        if (!hm.filter[j]) break;
        while (hm.filter[j] && hm.filter[j] != L' ' && k < 99) words[*nw][k++] = (wchar_t)towlower(hm.filter[j++]);
        while (hm.filter[j] && hm.filter[j] != L' ') j++;
        words[(*nw)++][k] = 0;
    }
}

static void layout(void);

static void rebuild(void)
{
    int idx[512], n, i, y = 0, npin = 0, shown = 0, limit;
    wchar_t words[8][100], fold[5][1040], buf[160];
    char keep[1040];
    int keep_kind = hm.sel_kind;
    snprintf(keep, sizeof keep, "%s", hm.sel_path);
    if (hm.edit) GetWindowTextW(hm.edit, hm.filter, 200);
    rows_free();
    n = hist_list(hm.filter, idx, 512);
    hm.empty = hist_count() == 0 && hist_unclosed_count() == 0;
    if (hist_unclosed_count() > 0 && !hm.filter[0]) {
        _snwprintf(buf, 160, ui_w(US_HOME_UNCLOSED), hist_unclosed_count());
        add_row(R_UNCLOSED, 0, buf);
    }
    for (i = 0; i < n; i++) if (hist_entry_at(idx[i])->pinned) npin++;
    if (npin) { add_row(R_HEAD, 0, ui_w(US_HOME_PINNED)); for (i = 0; i < npin; i++) add_row(R_FILE, idx[i], NULL); }
    limit = hm.filter[0] ? MAX_RECENT_FILTER : MAX_RECENT_DEFAULT;
    if (n > npin) {
        add_row(R_HEAD, 0, ui_w(US_HOME_RECENT));
        for (i = npin; i < n && shown < limit; i++, shown++) add_row(R_FILE, idx[i], NULL);
    }
    { int nw; split_words(words, &nw); n = top_folders(words, nw, fold); }
    if (n > 0) { add_row(R_HEAD, 0, ui_w(US_HOME_FOLDERS)); for (i = 0; i < n; i++) add_row(R_FOLDER, 0, fold[i]); }
    for (i = 0; i < hm.nrows; i++) { hm.rows[i].y = y; y += hm.rows[i].h; }
    hm.total = y;
    hm.sel = -1;                                                           /* the highlight stays on the same file; else the first file */
    for (i = 0; i < hm.nrows && keep[0]; i++) { char p[1040]; if (row_path(&hm.rows[i], p, sizeof p) == keep_kind && !_stricmp(p, keep)) { hm.sel = i; break; } }
    for (i = 0; i < hm.nrows && hm.sel < 0; i++) if (hm.rows[i].kind == R_FILE) hm.sel = i;
    for (i = 0; i < hm.nrows && hm.sel < 0; i++) if (selectable(hm.rows[i].kind)) hm.sel = i;
    if (hm.sel >= 0) hm.sel_kind = row_path(&hm.rows[hm.sel], hm.sel_path, sizeof hm.sel_path); else { hm.sel_path[0] = 0; hm.sel_kind = 0; }
    layout();
    if (hm.hwnd) InvalidateRect(hm.hwnd, NULL, FALSE);
}

static void request_checks(int all)
{
    const char *paths[512];
    int i, n = 0;
    for (i = 0; i < hm.nrows && n < 512; i++) {
        const hist_entry *e;
        if (hm.rows[i].kind != R_FILE || !(e = hist_entry_at(hm.rows[i].hi))) continue;
        if (all || e->exists < 0) paths[n++] = e->path;
    }
    hist_check(paths, n);
}

/* ------------------------------------------------------------------ layout and painting */

static void layout(void)
{
    int top, ph;
    hm.cw = hm.w - 2 * S(24) < S(780) ? hm.w - 2 * S(24) : S(780);
    if (hm.cw < S(240)) hm.cw = S(240);
    hm.cx = (hm.w - hm.cw) / 2;
    SetRect(&hm.r_open, hm.cx, S(24), hm.cx + S(170), S(24) + S(34));
    SetRect(&hm.r_folders, hm.r_open.right + S(10), S(24), hm.r_open.right + S(10) + S(150), S(24) + S(34));
    SetRect(&hm.r_import, hm.cx, S(24) + S(34) + S(36), hm.cx + S(260), S(24) + S(34) + S(36) + S(30));
    SetRect(&hm.r_filter, hm.cx, S(24) + S(34) + S(18), hm.cx + hm.cw, S(24) + S(34) + S(18) + S(30));
    top = hm.r_filter.bottom + S(8);
    SetRect(&hm.r_list, hm.cx, top, hm.cx + hm.cw, hm.h - S(30) > top ? hm.h - S(30) : top);
    SetRect(&hm.r_clear, hm.cx + hm.cw - S(300), hm.h - S(28), hm.cx + hm.cw, hm.h - S(4));
    ph = hm.r_list.bottom - hm.r_list.top;
    if (hm.top > hm.total - ph) hm.top = hm.total - ph;
    if (hm.top < 0) hm.top = 0;
    if (hm.edit) {
        HDC dc = GetDC(hm.hwnd);
        TEXTMETRICW tm;
        int eh = S(22);
        HGDIOBJ old = dc ? SelectObject(dc, frame_font()) : NULL;
        if (dc && GetTextMetricsW(dc, &tm)) eh = tm.tmHeight + S(4);
        if (dc) { SelectObject(dc, old); ReleaseDC(hm.hwnd, dc); }
        MoveWindow(hm.edit, hm.r_filter.left + S(6), hm.r_filter.top + (S(30) - eh) / 2, hm.cw - S(12), eh, TRUE);
        ShowWindow(hm.edit, hm.empty || !hm.shown ? SW_HIDE : SW_SHOWNA);
    }
}

static void fmt_time(const char *iso, wchar_t *out, size_t n)
{
    FILETIME ft, fa, fb;
    SYSTEMTIME u, l, now;
    ULARGE_INTEGER a, b;
    long long days;
    out[0] = 0;
    if (!hist_parse_time(iso, &ft) || !FileTimeToSystemTime(&ft, &u) || u.wYear < 2001) return;     /* an imported entry has no real date */
    SystemTimeToTzSpecificLocalTime(NULL, &u, &l);
    GetLocalTime(&now);
    { SYSTEMTIME d1 = l, d2 = now; d1.wHour = d1.wMinute = d1.wSecond = d1.wMilliseconds = 0; d2.wHour = d2.wMinute = d2.wSecond = d2.wMilliseconds = 0;
      SystemTimeToFileTime(&d1, &fa); SystemTimeToFileTime(&d2, &fb); }
    a.LowPart = fa.dwLowDateTime; a.HighPart = fa.dwHighDateTime; b.LowPart = fb.dwLowDateTime; b.HighPart = fb.dwHighDateTime;
    days = ((long long)b.QuadPart - (long long)a.QuadPart) / 864000000000LL;
    if (days == 0) _snwprintf(out, n, ui_w(US_HOME_TODAY), l.wHour, l.wMinute);
    else if (days == 1) _snwprintf(out, n, L"%ls", ui_w(US_HOME_YESTERDAY));
    else if (l.wYear == now.wYear) _snwprintf(out, n, L"%02d-%02d", l.wMonth, l.wDay);
    else _snwprintf(out, n, L"%04d-%02d-%02d", l.wYear, l.wMonth, l.wDay);
}

static void text(HDC dc, const wchar_t *t, RECT r, COLORREF c, UINT flags, HFONT f)
{
    HGDIOBJ old = SelectObject(dc, f ? f : frame_font());
    SetTextColor(dc, c);
    DrawTextW(dc, t, -1, &r, flags | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(dc, old);
}

static void fill(HDC dc, const RECT *r, COLORREF c) { HBRUSH b = CreateSolidBrush(c); FillRect(dc, r, b); DeleteObject(b); }
static void frame_rect(HDC dc, const RECT *r, COLORREF c) { HBRUSH b = CreateSolidBrush(c); FrameRect(dc, r, b); DeleteObject(b); }

static void paint_row(HDC dc, const Row *r, int y, int selected)
{
    RECT rc = {hm.r_list.left, y, hm.r_list.right, y + r->h}, t;
    int time_w = S(112), star_w = S(26);
    if (r->kind == R_HEAD) {
        t = rc; t.left += S(4); t.top += S(8);
        text(dc, r->text, t, th(TC_TEXT2), DT_LEFT, hm.bold);
        return;
    }
    if (selected) fill(dc, &rc, th(TC_SEL));
    if (r->kind == R_FILE) {
        const hist_entry *e = hist_entry_at(r->hi);
        wchar_t w[1040], nm[1100], when[40];
        COLORREF c;
        int name_w;
        if (!e) return;
        MultiByteToWideChar(CP_UTF8, 0, e->path, -1, w, 1040);
        c = e->exists == 0 ? th(TC_TEXT_OFF) : th(TC_TEXT);
        t = rc; t.left += S(4); t.right = t.left + star_w;
        if (e->pinned) text(dc, L"★", t, th(TC_STAR), DT_CENTER, NULL);
        _snwprintf(nm, 1100, e->exists == 0 ? L"%ls  %ls" : L"%ls", base_of(w), ui_w(US_HOME_MISSING));
        name_w = (rc.right - rc.left - star_w - time_w) * 45 / 100;
        t = rc; t.left += S(4) + star_w; t.right = t.left + name_w - S(8);
        text(dc, nm, t, c, DT_LEFT | DT_END_ELLIPSIS, NULL);
        { wchar_t *s = wcsrchr(w, L'\\'); if (s) *s = 0; }
        t.left = t.right + S(8); t.right = rc.right - time_w;
        text(dc, w, t, e->exists == 0 ? th(TC_TEXT_OFF) : th(TC_TEXT2), DT_LEFT | DT_PATH_ELLIPSIS, NULL);
        fmt_time(e->opened, when, 40);
        t.left = rc.right - time_w; t.right = rc.right - S(6);
        text(dc, when, t, th(TC_TEXT2), DT_RIGHT, NULL);
    } else if (r->kind == R_FOLDER) {
        t = rc; t.left += S(4) + star_w;
        text(dc, L"▸", (RECT){rc.left + S(4), rc.top, rc.left + S(4) + star_w, rc.bottom}, th(TC_TEXT2), DT_CENTER, NULL);
        text(dc, r->text, t, th(TC_TEXT), DT_LEFT | DT_PATH_ELLIPSIS, NULL);
    } else {
        t = rc; t.left += S(8);
        text(dc, r->text, t, th(TC_LINK), DT_LEFT, hm.bold);
    }
}

static void paint(HDC target)
{
    RECT all = {0, 0, hm.w, hm.h}, t;
    HDC dc = CreateCompatibleDC(target);
    HBITMAP bmp = CreateCompatibleBitmap(target, hm.w > 0 ? hm.w : 1, hm.h > 0 ? hm.h : 1), old = (HBITMAP)SelectObject(dc, bmp);
    int i;
    if (hm.first_paint_ms == 0.0) hm.first_paint_ms = app_ms();
    SetBkMode(dc, TRANSPARENT);
    fill(dc, &all, th(TC_FIELD));
    fill(dc, &hm.r_open, th(TC_PRIMARY));                                 /* the one primary button, in the accent colour (6.1) */
    text(dc, ui_w(US_OPEN_PDF), hm.r_open, th(TC_PRIMARY_TEXT), DT_CENTER, hm.bold);
    fill(dc, &hm.r_folders, th(TC_BAR));                                  /* 1.2 */
    frame_rect(dc, &hm.r_folders, th(TC_LINE));
    text(dc, ui_w(CMD_FOLDER_SEARCH), hm.r_folders, th(TC_TEXT), DT_CENTER, NULL);
    t = hm.r_folders; t.left = t.right + S(16); t.right = hm.cx + hm.cw;
    text(dc, ui_w(US_DROP), t, th(TC_TEXT2), DT_LEFT, NULL);
    if (hm.empty) {
        if (hm.nrows == 0 && hist_loaded()) {
            fill(dc, &hm.r_import, th(TC_BAR));
            frame_rect(dc, &hm.r_import, th(TC_LINE));
            text(dc, ui_w(US_HOME_IMPORT), hm.r_import, th(TC_TEXT), DT_CENTER, NULL);
        }
    } else {
        RECT lr = hm.r_list;
        fill(dc, &hm.r_filter, th(TC_FIELD));
        frame_rect(dc, &hm.r_filter, th(TC_EDGE));
        SaveDC(dc);
        IntersectClipRect(dc, lr.left, lr.top, lr.right, lr.bottom);
        for (i = 0; i < hm.nrows; i++) {
            int y = lr.top + hm.rows[i].y - hm.top;
            if (y + hm.rows[i].h < lr.top || y > lr.bottom) continue;
            paint_row(dc, &hm.rows[i], y, i == hm.sel);
        }
        if (hm.nrows == 0 || (hm.nrows == 1 && hm.rows[0].kind == R_UNCLOSED)) {
            t = lr; t.top += S(40); t.bottom = t.top + S(28);
            text(dc, ui_w(US_HOME_NONE), t, th(TC_TEXT2), DT_CENTER, NULL);
        }
        if (hm.total > lr.bottom - lr.top) {                                    /* a thin thumb, so a long list shows that it scrolls */
            int ph = lr.bottom - lr.top, thh = ph * ph / hm.total, ty = lr.top + (ph - thh) * hm.top / (hm.total - ph > 0 ? hm.total - ph : 1);
            RECT thumb = {lr.right + S(2), ty, lr.right + S(6), ty + thh};
            fill(dc, &thumb, th(TC_LINE));
        }
        RestoreDC(dc, -1);
        t = hm.r_list; t.top = hm.h - S(28); t.bottom = hm.h - S(4); t.right = hm.r_clear.left - S(8);
        text(dc, ui_w(US_HOME_HELP), t, th(TC_TEXT2), DT_LEFT | DT_END_ELLIPSIS, NULL);
        text(dc, ui_w(hm.armed ? US_HOME_CLEAR_SURE : US_HOME_CLEAR), hm.r_clear, hm.armed ? th(TC_ERR) : th(TC_TEXT2), DT_RIGHT | DT_END_ELLIPSIS, NULL);
    }
    BitBlt(target, 0, 0, hm.w, hm.h, dc, 0, 0, SRCCOPY);
    SelectObject(dc, old);
    DeleteObject(bmp);
    DeleteDC(dc);
    frame_bench_mark(BM_HOME);                                            /* WP-3.3 (B6 directly): the first blit of the home screen is a mark of the bench log like the first page's */
}

/* ------------------------------------------------------------------ actions */

static const hist_entry *sel_entry(void) { return hm.sel >= 0 && hm.sel < hm.nrows && hm.rows[hm.sel].kind == R_FILE ? hist_entry_at(hm.rows[hm.sel].hi) : NULL; }

static void ensure_visible(void)
{
    int ph = hm.r_list.bottom - hm.r_list.top;
    if (hm.sel < 0 || hm.sel >= hm.nrows) return;
    if (hm.rows[hm.sel].y < hm.top) hm.top = hm.rows[hm.sel].y;
    if (hm.rows[hm.sel].y + hm.rows[hm.sel].h > hm.top + ph) hm.top = hm.rows[hm.sel].y + hm.rows[hm.sel].h - ph;
    if (hm.sel > 0 && hm.rows[hm.sel - 1].kind == R_HEAD && hm.rows[hm.sel - 1].y < hm.top) hm.top = hm.rows[hm.sel - 1].y;   /* the section title with its first row */
    if (hm.top < 0) hm.top = 0;
}

static void select_row(int i)
{
    if (i < 0 || i >= hm.nrows || !selectable(hm.rows[i].kind)) return;
    hm.sel = i;
    hm.sel_kind = row_path(&hm.rows[i], hm.sel_path, sizeof hm.sel_path);
    hm.armed = 0;
    ensure_visible();
    InvalidateRect(hm.hwnd, NULL, FALSE);
}

static void move_sel(int dir, int steps)
{
    int i = hm.sel, k;
    for (k = 0; k < steps; k++) {
        int j = i + dir;
        while (j >= 0 && j < hm.nrows && !selectable(hm.rows[j].kind)) j += dir;
        if (j < 0 || j >= hm.nrows) break;
        i = j;
    }
    select_row(i);
}

static void focus_list(void) { hm.list_mode = 1; app_set_focus(hm.hwnd); InvalidateRect(hm.hwnd, NULL, FALSE); }
static void focus_filter(void) { hm.list_mode = 0; app_set_focus(hm.edit); InvalidateRect(hm.hwnd, NULL, FALSE); }

/* WP-4.9 (R21): no GetFileAttributesW on the UI thread. A file's existence is the answer the worker of request_checks already gave (hist_entry.exists: 1 yes, 0 no, -1 not asked yet);
 * a call here stalled for the whole SMB time-out when the file lay on a network path that no longer answered. Explorer's /select on a file that is not there opens its folder. */
static void open_folder(const wchar_t *dir_or_file, int is_file, int file_exists)
{
    wchar_t args[1100];
    char u[1040];
    WideCharToMultiByte(CP_UTF8, 0, dir_or_file, -1, u, (int)sizeof u, NULL, NULL);
    snprintf(hm.last_folder, sizeof hm.last_folder, "%s", u);
    if (st_active()) return;                                                    /* the self-test never starts Explorer */
    if (is_file && file_exists != 0) _snwprintf(args, 1100, L"/select,\"%ls\"", dir_or_file);
    else {
        wchar_t d[1040];
        _snwprintf(d, 1040, L"%ls", dir_or_file);
        if (is_file) { wchar_t *s = wcsrchr(d, L'\\'); if (s) *s = 0; }
        _snwprintf(args, 1100, L"\"%ls\"", d);
    }
    ShellExecuteW(NULL, L"open", L"explorer.exe", args, NULL, SW_SHOWNORMAL);
}

void home_open_index(int hi)
{
    const hist_entry *e = hist_entry_at(hi);
    wchar_t *w, dir[1040];
    if (!e) return;
    w = app_utf8_to_w(e->path);
    if (!w) return;
    if (e->exists == 0) {                                                       /* missing: where did it go? */
        wchar_t picked[1040] = L"";
        wchar_t *s;
        snprintf(hm.locate_old, sizeof hm.locate_old, "%s", e->path);
        _snwprintf(dir, 1040, L"%ls", w);
        s = wcsrchr(dir, L'\\');
        if (s) *s = 0;
        snprintf(hm.last_dialog, sizeof hm.last_dialog, "%s", e->path);
        frame_notice(ui_w(US_HOME_LOCATE));
        if (frame_pick_file(dir, base_of(w), picked, 1040)) home_locate_done(picked);                  /* WP-4.9: the folder is a hint: the common dialog falls back to its own folder when it is gone, and the UI thread does not ask the disk */
    } else frame_open_file(w);
    free(w);
}

void home_locate_done(const wchar_t *np)
{
    char u[1040];
    if (!hm.locate_old[0] || !np || !np[0]) return;
    hist_path_utf8(np, u, sizeof u);
    hist_relocate(hm.locate_old, u);                                            /* the entry follows the file: count, pin and page stay */
    hm.locate_old[0] = 0;
    frame_open_file(np);
}

int home_spawn(const char *path, int page, int how)               /* another Meok with this file; 1: it was started (in the self-test: written down) */
{
    wchar_t exe[520], cmd[2200], *wp = path ? app_utf8_to_w(path) : NULL;
    wchar_t flags[600] = L"";
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    int rf = frame_run_flags(), ok = 0;
    char shown[1100];
    GetModuleFileNameW(NULL, exe, 520);
    if (GetModuleHandleW(L"meokdev.dll")) wcscat(flags, L" --ui");               /* started through the development host */
    if (rf & 2) wcscat(flags, L" --ghost"); else if (rf & 1) wcscat(flags, L" --background");
    if (hist_test_profile()) { wchar_t *pd = app_utf8_to_w(hist_profile()); _snwprintf(flags + wcslen(flags), 300, L" --test-profile-dir \"%ls\"", pd); free(pd); }
    if (how & SPAWN_PRIVATE) wcscat(flags, L" --private");
    if (how & SPAWN_RECOVER) wcscat(flags, L" --recover");
    if (wp) _snwprintf(cmd, 2200, L"\"%ls\"%ls --page %d \"%ls\"", exe, flags, page, wp); else _snwprintf(cmd, 2200, L"\"%ls\"%ls --folder-search", exe, flags);
    cmd[2199] = 0;
    WideCharToMultiByte(CP_UTF8, 0, cmd, -1, shown, (int)sizeof shown, NULL, NULL);
    if (hm.nspawn < MAX_SPAWN) snprintf(hm.spawn[hm.nspawn++], sizeof hm.spawn[0], "%s", shown);
    if (!st_active()) {                                                          /* the self-test records the command line and starts nothing */
        memset(&si, 0, sizeof si);
        si.cb = sizeof si;
        ok = CreateProcessW(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi);
        if (ok) { CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
    } else ok = 1;
    free(wp);
    return ok;
}

void home_reopen_unclosed(void)
{
    int n = hist_unclosed_count(), i;
    char *first = NULL, *paths[MAX_SPAWN + 1];
    int pages[MAX_SPAWN + 1], np = 0;
    for (i = 0; i < n && np <= MAX_SPAWN; i++) {
        const hist_unclosed *u = hist_unclosed_at(i);
        paths[np] = _strdup(u->path);
        pages[np++] = hist_find(u->path) >= 0 ? 0 : u->page;                    /* history knows the whole view (page, zoom, scroll); the session only the page */
    }
    hist_session_drop_dead();                                                    /* they are being reopened: the old lines go */
    for (i = 0; i < np; i++) {
        if (i == 0) { wchar_t *w = app_utf8_to_w(paths[0]); frame_open_file_page(w, pages[0]); free(w); first = paths[0]; }
        else { home_spawn(paths[i], pages[i], 0); }
    }
    for (i = 0; i < np; i++) free(paths[i]);
    (void)first;
}

void home_import_file(const char *file) { hist_import(file); }

void home_import_default(void)
{
    wchar_t p[520];
    char u[1040];
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", p, 400);
    if (st_active()) { hm.import_blocked++; return; }                           /* a script must never read the real file: it names a fixture itself */
    if (!n || n >= 400) return;
    wcscat(p, L"\\SumatraPDF\\SumatraPDF-settings.txt");
    WideCharToMultiByte(CP_UTF8, 0, p, -1, u, (int)sizeof u, NULL, NULL);
    home_import_file(u);
}

static void do_clear(void)
{
    if (!hm.armed) { hm.armed = 1; InvalidateRect(hm.hwnd, NULL, FALSE); return; }
    hm.armed = 0;
    hist_clear();
    InvalidateRect(hm.hwnd, NULL, FALSE);
}

static void activate(int ctrl)
{
    const Row *r = hm.sel >= 0 && hm.sel < hm.nrows ? &hm.rows[hm.sel] : NULL;
    if (!r) return;
    hm.armed = 0;
    if (r->kind == R_FILE) {
        const hist_entry *e = hist_entry_at(r->hi);
        wchar_t *w;
        if (!e) return;
        if (!ctrl) { home_open_index(r->hi); return; }
        w = app_utf8_to_w(e->path);
        if (w) { open_folder(w, 1, e->exists); free(w); }
    } else if (r->kind == R_FOLDER) {
        if (ctrl) open_folder(r->text, 0, 1);
        else { wchar_t picked[1040] = L""; WideCharToMultiByte(CP_UTF8, 0, r->text, -1, hm.last_dialog, (int)sizeof hm.last_dialog, NULL, NULL); if (frame_pick_file(r->text, NULL, picked, 1040)) frame_open_file(picked); }
    } else if (r->kind == R_UNCLOSED) home_reopen_unclosed();
}

static void remove_selected(void)
{
    const Row *r = hm.sel >= 0 && hm.sel < hm.nrows ? &hm.rows[hm.sel] : NULL;
    const hist_entry *e = sel_entry();
    if (e) hist_remove(e->path);
    else if (r && r->kind == R_UNCLOSED) hist_session_drop_dead();               /* dismissed: they are not offered again */
}

static void toggle_pin(void) { const hist_entry *e = sel_entry(); if (e) hist_pin(e->path, !e->pinned); }

/* ------------------------------------------------------------------ keys */

int home_edit_key(unsigned vk, int mods)
{
    switch (vk) {
    case VK_UP: case VK_DOWN: case VK_PRIOR: case VK_NEXT:
        move_sel(vk == VK_UP || vk == VK_PRIOR ? -1 : 1, vk == VK_PRIOR || vk == VK_NEXT ? 8 : 1);
        focus_list();
        return 1;
    case VK_RETURN: activate((mods & KM_CTRL) != 0); return 1;
    case VK_ESCAPE:
        if (hm.armed) { hm.armed = 0; InvalidateRect(hm.hwnd, NULL, FALSE); }
        else if (hm.filter[0]) SetWindowTextW(hm.edit, L"");
        return 1;
    case VK_TAB: focus_list(); return 1;
    case VK_DELETE:
        if ((mods & KM_CTRL) && (mods & KM_SHIFT)) { do_clear(); return 1; }
        {
            DWORD a = 0, b = 0;
            SendMessageW(hm.edit, EM_GETSEL, (WPARAM)&a, (LPARAM)&b);
            if (a == b && (int)a >= GetWindowTextLengthW(hm.edit)) { remove_selected(); return 1; }     /* the caret is at the end: Delete would do nothing there */
        }
        return 0;
    default: return 0;
    }
}

static int list_key(unsigned vk, int mods)
{
    switch (vk) {
    case VK_UP: move_sel(-1, 1); return 1;
    case VK_DOWN: move_sel(1, 1); return 1;
    case VK_PRIOR: move_sel(-1, 8); return 1;
    case VK_NEXT: move_sel(1, 8); return 1;
    case VK_HOME: move_sel(-1, 1000); return 1;
    case VK_END: move_sel(1, 1000); return 1;
    case VK_RETURN: activate((mods & KM_CTRL) != 0); return 1;
    case VK_DELETE: if ((mods & KM_CTRL) && (mods & KM_SHIFT)) do_clear(); else remove_selected(); return 1;
    case VK_ESCAPE: if (hm.armed) { hm.armed = 0; InvalidateRect(hm.hwnd, NULL, FALSE); } else focus_filter(); return 1;
    case VK_TAB: focus_filter(); return 1;
    case VK_BACK: focus_filter(); SendMessageW(hm.edit, WM_CHAR, 8, 1); return 1;
    case 'P': if (!mods) { toggle_pin(); return 1; } return 0;
    default: return 0;
    }
}

/* ------------------------------------------------------------------ window */

static int row_at(int y)
{
    int i, yy = y - hm.r_list.top + hm.top;
    if (y < hm.r_list.top || y >= hm.r_list.bottom) return -1;
    for (i = 0; i < hm.nrows; i++) if (yy >= hm.rows[i].y && yy < hm.rows[i].y + hm.rows[i].h) return i;
    return -1;
}

static void on_click(int x, int y)
{
    POINT p = {x, y};
    int i;
    if (PtInRect(&hm.r_open, p)) { cmd_run(CMD_OPEN); return; }
    if (PtInRect(&hm.r_folders, p)) { cmd_run(CMD_FOLDER_SEARCH); return; }
    if (hm.empty) { if (hist_loaded() && PtInRect(&hm.r_import, p)) home_import_default(); return; }
    if (PtInRect(&hm.r_clear, p)) { do_clear(); return; }
    i = row_at(y);
    if (i < 0 || !selectable(hm.rows[i].kind)) return;
    select_row(i);
    focus_list();
    if (hm.rows[i].kind == R_FILE && x < hm.r_list.left + S(4) + S(26)) toggle_pin();      /* the star column */
    else activate(0);
}

static LRESULT CALLBACK home_proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_CTLCOLOREDIT: case WM_CTLCOLORSTATIC: return th_ctlcolor((HDC)wp, 1);                      /* WP-2.7: a box you type in follows the palette */
    case WM_ERASEBKGND: return 1;
    case WM_SIZE: hm.w = LOWORD(lp); hm.h = HIWORD(lp); layout(); return 0;
    case WM_PAINT: { PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps); paint(dc); EndPaint(h, &ps); return 0; }
    case WM_PRINT: case WM_PRINTCLIENT: {
        POINT o = {0, 0};
        RECT er;
        int saved;
        paint((HDC)wp);
        if (hm.edit && IsWindowVisible(hm.edit)) {                              /* the edit box is a child: print it where it is */
            GetWindowRect(hm.edit, &er);
            o.x = er.left; o.y = er.top;
            ScreenToClient(h, &o);
            saved = SaveDC((HDC)wp);
            OffsetViewportOrgEx((HDC)wp, o.x, o.y, NULL);
            SendMessageW(hm.edit, WM_PRINT, wp, PRF_CLIENT | PRF_ERASEBKGND);
            RestoreDC((HDC)wp, saved);
        }
        return 0;
    }
    case WM_COMMAND:
        if ((HWND)lp == hm.edit && HIWORD(wp) == EN_CHANGE) { hm.armed = 0; hm.sel_path[0] = 0; hm.sel_kind = 0; rebuild(); hm.top = 0; }   /* typing selects the first match */
        else if ((HWND)lp == hm.edit && HIWORD(wp) == EN_SETFOCUS) { hm.list_mode = 0; InvalidateRect(h, NULL, FALSE); }
        return 0;
    case WM_MOUSEWHEEL: {
        int ph = hm.r_list.bottom - hm.r_list.top;
        hm.top -= GET_WHEEL_DELTA_WPARAM(wp) * S(84) / 120;
        if (hm.top > hm.total - ph) hm.top = hm.total - ph;
        if (hm.top < 0) hm.top = 0;
        InvalidateRect(h, NULL, FALSE);
        return 0;
    }
    case WM_LBUTTONDOWN: on_click((short)LOWORD(lp), (short)HIWORD(lp)); return 0;
    case WM_GETDLGCODE: return DLGC_WANTARROWS | DLGC_WANTCHARS | DLGC_WANTALLKEYS;
    case WM_KEYDOWN: case WM_SYSKEYDOWN: {
        int mods = app_mods();
        if (list_key((unsigned)wp, mods)) return 0;
        if (cmd_key((unsigned)wp, mods, 2)) return 0;
        return m == WM_SYSKEYDOWN ? DefWindowProcW(h, m, wp, lp) : 0;
    }
    case WM_CHAR:
        if (wp >= 32 && wp != 'p' && wp != 'P' && wp != 127) {                  /* anything else typed on the list goes back into the filter */
            wchar_t c[2] = {(wchar_t)wp, 0};
            focus_filter();
            SendMessageW(hm.edit, EM_SETSEL, 1000, 1000);
            SendMessageW(hm.edit, EM_REPLACESEL, TRUE, (LPARAM)c);
        }
        return 0;
    case WM_SETFOCUS: if (hm.edit && IsWindowVisible(hm.edit) && !hm.list_mode) app_set_focus(hm.edit); return 0;
    default: break;
    }
    return DefWindowProcW(h, m, wp, lp);
}

HWND home_create(HWND parent, int dpi)
{
    WNDCLASSEXW wc;
    LOGFONTW lf;
    hm.dpi = dpi;
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = home_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = HOME_CLASS;
    RegisterClassExW(&wc);
    hm.hwnd = CreateWindowExW(0, HOME_CLASS, L"", WS_CHILD | WS_CLIPCHILDREN, 0, 0, 100, 100, parent, NULL, wc.hInstance, NULL);
    if (!hm.hwnd) return NULL;
    ImmAssociateContextEx(hm.hwnd, NULL, 0);                                    /* design 6.5: shortcut letters work in Hangul mode */
    hm.edit = ui_edit_create(hm.hwnd, ED_HOME, dpi);
    GetObjectW(frame_font(), sizeof lf, &lf);
    lf.lfWeight = FW_SEMIBOLD;
    hm.bold = CreateFontIndirectW(&lf);
    return hm.hwnd;
}

void home_move(int x, int y, int w, int h) { if (hm.hwnd) MoveWindow(hm.hwnd, x, y, w, h, TRUE); }

void home_set_dpi(int dpi)
{
    LOGFONTW lf;
    hm.dpi = dpi;
    if (hm.bold) DeleteObject(hm.bold);
    GetObjectW(frame_font(), sizeof lf, &lf);
    lf.lfWeight = FW_SEMIBOLD;
    hm.bold = CreateFontIndirectW(&lf);
    rebuild();
}

void home_sync(void)
{
    int want = canvas_state() == 0;
    if (!hm.hwnd) return;
    if (want && !hm.shown) {
        hm.shown = 1;
        hm.list_mode = 0;
        frame_mark("home_sync_begin");
        SetWindowPos(hm.hwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW | SWP_NOACTIVATE);
        frame_mark("home_shown");
        rebuild();
        frame_mark("home_rebuilt");
        request_checks(1);                                                      /* a file that was missing may be back: ask again at every display (5.9) */
        frame_mark("home_checks");
        app_set_focus(hm.empty ? hm.hwnd : hm.edit);
    } else if (!want && hm.shown) {
        hm.shown = 0;
        ShowWindow(hm.hwnd, SW_HIDE);
        if (app_focus_hwnd() == hm.hwnd || app_focus_hwnd() == hm.edit) app_set_focus(canvas_hwnd());      /* a document opened */
    }
}

void home_on_history(void)
{
    if (!hm.hwnd) return;
    rebuild();
    if (hm.shown) request_checks(0);
    if (hm.shown && !hm.empty && !hm.list_mode && app_focus_hwnd() == hm.hwnd) app_set_focus(hm.edit);       /* the filter box has appeared */
}

void home_on_exist(void) { if (hm.hwnd && hm.shown) InvalidateRect(hm.hwnd, NULL, FALSE); }

/* ------------------------------------------------------------------ state for the self-test */

int home_point_of(int row, int *x, int *y)
{
    int ph = hm.r_list.bottom - hm.r_list.top;
    if (row < 0 || row >= hm.nrows) return 0;
    if (hm.rows[row].y < hm.top || hm.rows[row].y + hm.rows[row].h > hm.top + ph) { hm.top = hm.rows[row].y - ph / 2; if (hm.top < 0) hm.top = 0; }
    *x = hm.r_list.left + S(80);
    *y = hm.r_list.top + hm.rows[row].y - hm.top + hm.rows[row].h / 2;
    return 1;
}

int home_star_point_of(int row, int *x, int *y)
{
    if (!home_point_of(row, x, y)) return 0;
    *x = hm.r_list.left + S(4) + S(10);
    return 1;
}

int home_button_point(int which, int *x, int *y)                                 /* 0 open, 1 import, 2 clear, 3 folders */
{
    const RECT *r = which == 0 ? &hm.r_open : which == 1 ? &hm.r_import : which == 3 ? &hm.r_folders : &hm.r_clear;
    *x = (r->left + r->right) / 2;
    *y = (r->top + r->bottom) / 2;
    return 1;
}

void home_dump(mk_json_out *j)
{
    int i;
    char *u;
    mk_json_begin_object(j);
    mk_json_kbool(j, "shown", hm.shown);
    mk_json_knum(j, "first_paint_ms", hm.first_paint_ms);
    mk_json_kbool(j, "empty_state", hm.empty);
    mk_json_kstr(j, "mode", hm.list_mode ? "list" : "filter");
    u = app_w_to_utf8(hm.filter); mk_json_kstr(j, "filter", u ? u : ""); free(u);
    mk_json_kint(j, "selected", hm.sel);
    mk_json_kbool(j, "clear_armed", hm.armed);
    mk_json_kint(j, "unclosed", hist_unclosed_count());
    mk_json_kint(j, "scroll_top", hm.top);
    mk_json_kint(j, "content_height", hm.total);
    mk_json_kstr(j, "last_folder_opened", hm.last_folder);
    mk_json_kstr(j, "last_dialog_for", hm.last_dialog);
    mk_json_kstr(j, "locate_pending_for", hm.locate_old);
    mk_json_kint(j, "default_import_blocked", hm.import_blocked);
    mk_json_key(j, "spawn_command_lines");
    mk_json_begin_array(j);
    for (i = 0; i < hm.nspawn; i++) mk_json_str(j, hm.spawn[i]);
    mk_json_end_array(j);
    mk_json_key(j, "rows");
    mk_json_begin_array(j);
    for (i = 0; i < hm.nrows; i++) {
        const Row *r = &hm.rows[i];
        mk_json_begin_object(j);
        mk_json_kstr(j, "kind", r->kind == R_HEAD ? "head" : r->kind == R_FILE ? "file" : r->kind == R_FOLDER ? "folder" : "unclosed");
        if (r->kind == R_FILE) {
            const hist_entry *e = hist_entry_at(r->hi);
            if (e) {
                wchar_t *w = app_utf8_to_w(e->path);
                u = app_w_to_utf8(base_of(w ? w : L"")); mk_json_kstr(j, "name", u ? u : ""); free(u); free(w);
                mk_json_kstr(j, "path", e->path);
                mk_json_kbool(j, "pinned", e->pinned);
                mk_json_kbool(j, "missing", e->exists == 0);
                mk_json_kint(j, "exists_state", e->exists);
                mk_json_kint(j, "count", e->count);
                mk_json_kint(j, "page", e->page);
                mk_json_kstr(j, "zoom", e->zoom);
                mk_json_knum(j, "scroll", e->scroll);
                mk_json_kstr(j, "opened", e->opened);
                mk_json_kstr(j, "missing_since", e->missing);
            }
        } else if (r->text) { u = app_w_to_utf8(r->text); mk_json_kstr(j, "text", u ? u : ""); free(u); }
        mk_json_kbool(j, "selected", i == hm.sel);
        mk_json_end_object(j);
    }
    mk_json_end_array(j);
    mk_json_end_object(j);
}
