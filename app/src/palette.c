/* palette.c: the command palette (design 6.1, 6.5): `Ctrl+K` opens a box over the page, the list is every command of the table
 * filtered as you type. A word matches a command when it is a part of its Korean or English name or of its stable name
 * ("CmdFind"); a word made only of initial consonants (초성, "ㅊㄱ") matches the initials of the Korean name ("찾기"). Several
 * words must all match. `Enter` runs the highlighted command, `Esc` closes, the arrows move. `#` is the hook for the recent files
 * of the home screen (WP-1.15). The box is a child of the frame (no new top-level window, so nothing can take the focus away), with
 * an edit control whose input context stays on: Korean typed in Hangul mode reaches it. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>

#include "app.h"
#include "history.h"

#define PALETTE_CLASS L"MEOK_PALETTE"
#define MAX_ROWS 10

static struct {
    HWND    hwnd, edit;
    int     open, dpi, n, sel, top, recent, cw, top_y;
    int     ids[512];                                  /* command ids, or history indexes after `#` */
    wchar_t query[200];
} pl;

static int S(int v) { return MulDiv(v, pl.dpi ? pl.dpi : 96, 96); }
int palette_is_open(void) { return pl.open; }

/* ------------------------------------------------------------------ matching */

static wchar_t initial_of(wchar_t c)
{
    static const wchar_t L[19] = {0x3131, 0x3132, 0x3134, 0x3137, 0x3138, 0x3139, 0x3141, 0x3142, 0x3143, 0x3145,
                                  0x3146, 0x3147, 0x3148, 0x3149, 0x314A, 0x314B, 0x314C, 0x314D, 0x314E};
    if (c >= 0xAC00 && c <= 0xD7A3) return L[(c - 0xAC00) / 588];
    return (wchar_t)towlower(c);
}

static int is_consonant_jamo(wchar_t c) { return c >= 0x3131 && c <= 0x314E; }

static int contains_ci(const wchar_t *hay, const wchar_t *needle, size_t n)
{
    size_t i, k, hl = wcslen(hay);
    for (i = 0; i + n <= hl; i++) {
        for (k = 0; k < n; k++) if (towlower(hay[i + k]) != towlower(needle[k])) break;
        if (k == n) return i == 0 ? 2 : 1;                         /* 2: at the start of the name, which ranks first */
    }
    return 0;
}

static int token_matches(int id, const wchar_t *tok, size_t n, int jamo_only)
{
    wchar_t init[80];
    wchar_t name[48];
    size_t i;
    const wchar_t *ko = ui_ko(id);
    int s = contains_ci(ko, tok, n), s2 = contains_ci(ui_en(id), tok, n);
    if (s2 > s) s = s2;
    MultiByteToWideChar(CP_UTF8, 0, cmd_get(id)->name, -1, name, 48);
    if (!s) s = contains_ci(name, tok, n) ? 1 : 0;
    if (!s && jamo_only) {
        for (i = 0; ko[i] && i < 79; i++) init[i] = initial_of(ko[i]);
        init[i] = 0;
        s = contains_ci(init, tok, n);
    }
    return s;
}

int palette_match(const wchar_t *query, int *ids, int max)
{
    wchar_t q[200], *tok[8];
    int ntok = 0, id, n = 0, pass;
    size_t i;
    _snwprintf(q, 200, L"%ls", query);
    for (i = 0; q[i]; ) {
        while (q[i] == L' ') q[i++] = 0;
        if (!q[i]) break;
        if (ntok < 8) tok[ntok++] = q + i;
        while (q[i] && q[i] != L' ') i++;
    }
    for (pass = 2; pass >= 1; pass--)                              /* names that start with the word first, then the rest, each in table order */
        for (id = 1; id < CMD__COUNT && n < max; id++) {
            int k, ok = 1, best = 0;
            if (!cmd_get(id)) continue;
            for (k = 0; k < ntok && ok; k++) {
                size_t len = wcslen(tok[k]), j;
                int jamo = 1, s;
                for (j = 0; j < len; j++) if (!is_consonant_jamo(tok[k][j])) jamo = 0;
                s = token_matches(id, tok[k], len, jamo);
                if (!s) ok = 0; else if (k == 0) best = s;
            }
            if (ok && (ntok == 0 ? pass == 1 : best == pass)) ids[n++] = id;
        }
    return n;
}

/* ------------------------------------------------------------------ the list */

static void refresh(void)
{
    GetWindowTextW(pl.edit, pl.query, 200);
    pl.recent = pl.query[0] == L'#';
    pl.n = pl.recent ? hist_list(pl.query + 1, pl.ids, 512) : palette_match(pl.query, pl.ids, CMD__COUNT);     /* `#`: the recent files, the rest of the text filters them */
    pl.sel = 0;
    pl.top = 0;
    if (pl.open) palette_layout(pl.cw, pl.top_y);
    InvalidateRect(pl.hwnd, NULL, FALSE);
}

static void move_sel(int d)
{
    if (pl.n < 1) return;
    pl.sel += d;
    if (pl.sel < 0) pl.sel = 0;
    if (pl.sel >= pl.n) pl.sel = pl.n - 1;
    if (pl.sel < pl.top) pl.top = pl.sel;
    if (pl.sel >= pl.top + MAX_ROWS) pl.top = pl.sel - MAX_ROWS + 1;
    InvalidateRect(pl.hwnd, NULL, FALSE);
}

static void run_selected(int i)
{
    int id;
    if (i < 0 || i >= pl.n) return;
    id = pl.ids[i];
    palette_close();
    if (pl.recent) home_open_index(id); else cmd_run(id);
}

int palette_key(unsigned vk)
{
    switch (vk) {
    case VK_UP: move_sel(-1); return 1;
    case VK_DOWN: move_sel(1); return 1;
    case VK_PRIOR: move_sel(-MAX_ROWS); return 1;
    case VK_NEXT: move_sel(MAX_ROWS); return 1;
    case VK_RETURN: run_selected(pl.sel); return 1;
    case VK_ESCAPE: palette_close(); return 1;
    default: return 0;
    }
}

/* ------------------------------------------------------------------ window */

static int box_w(void) { RECT rc; GetClientRect(GetParent(pl.hwnd), &rc); return rc.right - S(24) < S(560) ? rc.right - S(24) : S(560); }
static int box_h(void)                                      /* as many rows as there are matches (at least one line for the message), at most ten */
{
    int rows = pl.n < 1 ? 1 : pl.n > MAX_ROWS ? MAX_ROWS : pl.n;
    return S(8) + S(28) + S(6) + rows * S(26) + S(8);
}

void palette_layout(int cw, int top)
{
    int w;
    if (!pl.hwnd) return;
    w = box_w();
    if (w < S(200)) w = S(200);
    MoveWindow(pl.hwnd, (cw - w) / 2, top + S(8), w, box_h(), TRUE);
    {
        HDC dc = GetDC(pl.hwnd);
        TEXTMETRICW tm;
        int eh = S(24);
        HGDIOBJ old = dc ? SelectObject(dc, frame_font()) : NULL;
        if (dc && GetTextMetricsW(dc, &tm)) eh = tm.tmHeight + S(4);
        if (dc) { SelectObject(dc, old); ReleaseDC(pl.hwnd, dc); }
        MoveWindow(pl.edit, S(10), S(8) + (S(28) - eh) / 2, w - S(20), eh, TRUE);      /* the text sits in the middle of the framed row */
    }
    pl.cw = cw; pl.top_y = top;
}

void palette_set_dpi(int dpi) { pl.dpi = dpi; }

void palette_open(int recent)
{
    RECT rc;
    if (!pl.hwnd) return;
    if (pl.open) { palette_close(); return; }
    GetClientRect(GetParent(pl.hwnd), &rc);
    pl.open = 1;
    palette_layout(rc.right, frame_toolbar_shown() ? MulDiv(30, frame_dpi(), 96) : 0);
    SetWindowTextW(pl.edit, recent ? L"#" : L"");
    refresh();
    SetWindowPos(pl.hwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW | SWP_NOACTIVATE);
    app_set_focus(pl.edit);
    SendMessageW(pl.edit, EM_SETSEL, 1000, 1000);
}

void palette_close(void)
{
    if (!pl.open) return;
    pl.open = 0;
    ShowWindow(pl.hwnd, SW_HIDE);
    app_set_focus(app_main_target());
}

static void paint(HDC dc)
{
    RECT all, r;
    HBRUSH bg = CreateSolidBrush(th(TC_FIELD)), line = CreateSolidBrush(th(TC_TEXT2)), sel = CreateSolidBrush(th(TC_SEL));
    HGDIOBJ old = SelectObject(dc, frame_font());
    int i, top = S(8) + S(28) + S(6), w;
    GetClientRect(pl.hwnd, &all);
    w = all.right;
    FillRect(dc, &all, bg);
    FrameRect(dc, &all, line);
    {
        RECT er = {S(8), S(8), w - S(8), S(8) + S(28)};
        HBRUSH light = CreateSolidBrush(th(TC_EDGE));
        FrameRect(dc, &er, light);
        DeleteObject(light);
    }
    SetBkMode(dc, TRANSPARENT);
    if (pl.n == 0) {
        r.left = S(14); r.right = w - S(14); r.top = top + S(4); r.bottom = r.top + S(26);
        SetTextColor(dc, th(TC_TEXT2));
        DrawTextW(dc, ui_w(pl.recent ? US_PAL_RECENT : US_PAL_NONE), -1, &r, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }
    for (i = 0; i < MAX_ROWS && pl.top + i < pl.n; i++) {
        int id = pl.ids[pl.top + i], on;
        if (pl.recent) {                                           /* a recent file: its name, then its folder; grey when the file is gone */
            const hist_entry *e = hist_entry_at(id);
            wchar_t wp[1040], *sl;
            RECT nr;
            if (!e) continue;
            r.left = S(4); r.right = w - S(4); r.top = top + i * S(26); r.bottom = r.top + S(26);
            if (pl.top + i == pl.sel) FillRect(dc, &r, sel);
            MultiByteToWideChar(CP_UTF8, 0, e->path, -1, wp, 1040);
            sl = wcsrchr(wp, L'\\');
            nr = r; nr.left += S(10); nr.right = r.left + (w - S(8)) * 45 / 100;
            SetTextColor(dc, e->exists == 0 ? th(TC_TEXT_OFF) : th(TC_TEXT));
            DrawTextW(dc, sl ? sl + 1 : wp, -1, &nr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
            if (sl) *sl = 0;
            nr.left = nr.right + S(8); nr.right = r.right - S(10);
            SetTextColor(dc, th(TC_TEXT2));
            DrawTextW(dc, wp, -1, &nr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_PATH_ELLIPSIS);
            continue;
        }
        on = cmd_enabled(id);
        wchar_t keys[48];
        RECT kr;
        r.left = S(4); r.right = w - S(4); r.top = top + i * S(26); r.bottom = r.top + S(26);
        if (pl.top + i == pl.sel) FillRect(dc, &r, sel);
        kr = r;
        kr.left += S(10); kr.right -= S(10);
        SetTextColor(dc, on ? th(TC_TEXT) : th(TC_TEXT_OFF));
        DrawTextW(dc, cmd_label(id), -1, &kr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
        MultiByteToWideChar(CP_UTF8, 0, cmd_keys(id), -1, keys, 48);
        SetTextColor(dc, th(TC_TEXT2));
        DrawTextW(dc, keys, -1, &kr, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }
    SelectObject(dc, old);
    DeleteObject(bg); DeleteObject(line); DeleteObject(sel);
}

static LRESULT CALLBACK palette_proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_CTLCOLOREDIT: case WM_CTLCOLORSTATIC: return th_ctlcolor((HDC)wp, 1);                      /* WP-2.7: a box you type in follows the palette */
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: { PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps); paint(dc); EndPaint(h, &ps); return 0; }
    case WM_PRINT: case WM_PRINTCLIENT: {
        RECT er;
        paint((HDC)wp);
        GetWindowRect(pl.edit, &er);                               /* the edit box is a child: print it where it is */
        {
            POINT o = {er.left, er.top};
            int saved = SaveDC((HDC)wp);
            ScreenToClient(h, &o);
            OffsetViewportOrgEx((HDC)wp, o.x, o.y, NULL);
            SendMessageW(pl.edit, WM_PRINT, wp, PRF_CLIENT | PRF_ERASEBKGND);
            RestoreDC((HDC)wp, saved);
        }
        return 0;
    }
    case WM_COMMAND: if ((HWND)lp == pl.edit && HIWORD(wp) == EN_CHANGE) refresh(); return 0;
    case WM_MOUSEWHEEL: move_sel(GET_WHEEL_DELTA_WPARAM(wp) > 0 ? -3 : 3); return 0;
    case WM_LBUTTONDOWN: {
        int row = ((short)HIWORD(lp) - (S(8) + S(28) + S(6))) / S(26);
        if ((short)HIWORD(lp) >= S(8) + S(28) + S(6) && row >= 0 && row < MAX_ROWS) run_selected(pl.top + row);
        return 0;
    }
    default: break;
    }
    return DefWindowProcW(h, m, wp, lp);
}

HWND palette_create(HWND parent, int dpi)
{
    WNDCLASSEXW wc;
    pl.dpi = dpi;
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = palette_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = PALETTE_CLASS;
    RegisterClassExW(&wc);
    pl.hwnd = CreateWindowExW(0, PALETTE_CLASS, L"", WS_CHILD | WS_CLIPCHILDREN, 0, 0, 100, 100, parent, NULL, wc.hInstance, NULL);
    if (pl.hwnd) pl.edit = ui_edit_create(pl.hwnd, ED_PALETTE, dpi);
    return pl.hwnd;
}

void palette_dump(mk_json_out *j)
{
    int i;
    mk_json_begin_object(j);
    mk_json_kbool(j, "open", pl.open);
    {
        char *u = app_w_to_utf8(pl.query);
        mk_json_kstr(j, "query", u ? u : "");
        free(u);
    }
    mk_json_kbool(j, "recent_mode", pl.recent);
    mk_json_kint(j, "matches", pl.n);
    mk_json_kint(j, "selected", pl.sel + 1);
    mk_json_kint(j, "total_commands", CMD__COUNT - 1);
    mk_json_key(j, "rows");
    mk_json_begin_array(j);
    for (i = 0; i < pl.n; i++) {
        char *u;
        if (pl.recent) {                                            /* a recent file */
            const hist_entry *e = hist_entry_at(pl.ids[i]);
            mk_json_begin_object(j);
            mk_json_kstr(j, "path", e ? e->path : "");
            mk_json_kbool(j, "pinned", e && e->pinned);
            mk_json_kbool(j, "missing", e && e->exists == 0);
            mk_json_end_object(j);
            continue;
        }
        u = app_w_to_utf8(cmd_label(pl.ids[i]));
        mk_json_begin_object(j);
        mk_json_kstr(j, "name", cmd_get(pl.ids[i])->name);
        mk_json_kstr(j, "label", u ? u : "");
        mk_json_kstr(j, "keys", cmd_keys(pl.ids[i]));
        mk_json_kbool(j, "enabled", cmd_enabled(pl.ids[i]));
        mk_json_end_object(j);
        free(u);
    }
    mk_json_end_array(j);
    mk_json_end_object(j);
}
