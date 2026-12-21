/* uitext.c: small text helpers of the window shell (WP-2.7, design 6.1 item 5, 6.8; carried C30 and C36).
 *
 *   ui_wrap       Windows breaks a Korean text between any two syllables when a line is full (DT_WORDBREAK and the static control do not know that a
 *                 Korean word ends at a space), so "실행 취소" came out as "실" and "행 취소". This measures the text with the font in the DC and puts a line
 *                 break at the last space that still fits, so a word is cut only when it is longer than the whole line.
 *   ui_drawtext   DrawTextW that wraps in that way when DT_WORDBREAK is asked for.
 *   ui_josa       the particle that agrees with the last syllable of a word: 5개를, 이름을, 쪽이, 영역은.
 *   ui_lint       a mechanical look at a dialog: clipped text, overlapping controls, Tab order, and (WP-2.9c, C81) the scale of every text against the dialog font.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>

#include "app.h"

static int text_px(HDC dc, const wchar_t *t, int n)
{
    SIZE sz = {0, 0};
    if (n > 0) GetTextExtentPoint32W(dc, t, n, &sz);
    return sz.cx;
}

/* A copy of text in which the spaces that start a new line are line feeds. Existing line breaks stay. Never longer than the original. */
wchar_t *ui_wrap(HDC dc, const wchar_t *text, int width)
{
    size_t n = text ? wcslen(text) : 0, ls = 0, p = 0;
    wchar_t *o = (wchar_t *)malloc((n + 1) * sizeof(wchar_t));
    if (!o) return NULL;
    if (n) memcpy(o, text, n * sizeof(wchar_t));
    o[n] = 0;
    if (width < 8) return o;
    while (p < n) {                                           /* word by word: a word that does not fit after the others on its line starts the next line */
        size_t ws, we;
        if (o[p] == L'\n') { ls = ++p; continue; }
        if (o[p] == L' ') { p++; continue; }
        ws = p;
        while (p < n && o[p] != L' ' && o[p] != L'\n') p++;
        we = p;
        if (ws > ls && text_px(dc, o + ls, (int)(we - ls)) > width) { o[ws - 1] = L'\n'; ls = ws; }
    }
    return o;
}

int ui_text_lines(const wchar_t *t)
{
    int n = 1;
    for (; t && *t; t++) if (*t == L'\n') n++;
    return n;
}

/* The height of text wrapped to the width, in pixels, with the font of the DC. */
int ui_wrap_height(HDC dc, const wchar_t *text, int width)
{
    TEXTMETRICW tm;
    wchar_t *w = ui_wrap(dc, text, width);
    int lines = ui_text_lines(w);
    free(w);
    if (!GetTextMetricsW(dc, &tm)) return lines * 16;
    return lines * (tm.tmHeight + tm.tmExternalLeading);
}

int ui_drawtext(HDC dc, const wchar_t *text, int len, RECT *r, UINT flags)
{
    int h;
    wchar_t *w;
    if (!(flags & DT_WORDBREAK) || (flags & DT_SINGLELINE)) return DrawTextW(dc, text, len, r, flags);
    if (len >= 0 && (size_t)len < wcslen(text)) { wchar_t *c = (wchar_t *)malloc(((size_t)len + 1) * sizeof(wchar_t)); if (!c) return 0; memcpy(c, text, (size_t)len * sizeof(wchar_t)); c[len] = 0; w = ui_wrap(dc, c, r->right - r->left); free(c); }
    else w = ui_wrap(dc, text, r->right - r->left);
    if (!w) return 0;
    h = DrawTextW(dc, w, -1, r, flags & ~(UINT)DT_WORDBREAK);
    free(w);
    return h;
}

/* ------------------------------------------------------------------ particles */

/* 1 when the last character that carries a sound has a final consonant (받침). Digits are read as Korean numbers (영 일 이 삼 사 오 육 칠 팔 구); a closing bracket or a space is skipped. */
static int has_batchim(const wchar_t *w)
{
    size_t n = w ? wcslen(w) : 0;
    while (n > 0 && (w[n - 1] == L' ' || w[n - 1] == L')' || w[n - 1] == L']' || w[n - 1] == L'"' || w[n - 1] == L'\'' || w[n - 1] == L'.' || w[n - 1] == L',')) n--;
    if (n == 0) return 0;
    {
        wchar_t c = w[n - 1];
        if (c >= 0xAC00 && c <= 0xD7A3) return ((c - 0xAC00) % 28) != 0;
        if (c >= L'0' && c <= L'9') return c == L'0' || c == L'1' || c == L'3' || c == L'6' || c == L'7' || c == L'8';
        if ((c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z')) {                         /* a Latin letter is read by its Korean name: L (엘), M (엠), N (엔), R (알), B (비) ... */
            wchar_t u = (wchar_t)towupper(c);
            return u == L'L' || u == L'M' || u == L'N' || u == L'R';
        }
        return 0;
    }
}

static int ends_in_rieul(const wchar_t *w)
{
    size_t n = w ? wcslen(w) : 0;
    while (n > 0 && w[n - 1] == L' ') n--;
    if (n == 0) return 0;
    { wchar_t c = w[n - 1]; if (c >= 0xAC00 && c <= 0xD7A3) return ((c - 0xAC00) % 28) == 8; return c == L'1' || c == L'7' || c == L'8' || c == L'L' || c == L'l'; }
}

/* pair: "을/를", "이/가", "은/는", "과/와", "으로/로", "이/" (이다). The first form follows a final consonant, the second a vowel; 로 also follows ㄹ. */
const wchar_t *ui_josa(const wchar_t *word, const wchar_t *pair)
{
    static wchar_t buf[8][8];
    static int k;
    const wchar_t *slash = wcschr(pair, L'/');
    wchar_t *o = buf[k++ & 7];
    size_t la = slash ? (size_t)(slash - pair) : wcslen(pair);
    int batchim = has_batchim(word);
    if (!wcscmp(pair, L"으로/로") && ends_in_rieul(word)) batchim = 0;
    if (batchim) { if (la > 6) la = 6; memcpy(o, pair, la * sizeof(wchar_t)); o[la] = 0; }
    else { const wchar_t *b = slash ? slash + 1 : L""; wcsncpy(o, b, 6); o[6] = 0; }
    return o;
}

/* ------------------------------------------------------------------ the scale of text in a dialog (WP-2.9c, C81) */

/* A control that is a heading says so, and the scale check leaves it alone (a heading is meant to be larger). No dialog has one yet. */
#define HEADING_PROP L"MeokHeading"
void ui_declare_heading(HWND h) { if (h) SetPropW(h, HEADING_PROP, (HANDLE)(INT_PTR)1); }

/* The character height in pixels of a font (the em, without the internal leading), measured through a DC so that a font of either sign convention counts the same way. */
static int font_px(HDC dc, HFONT f)
{
    TEXTMETRICW tm;
    HGDIOBJ old = SelectObject(dc, f ? (HGDIOBJ)f : GetStockObject(DEFAULT_GUI_FONT));
    int px = GetTextMetricsW(dc, &tm) ? tm.tmHeight - tm.tmInternalLeading : 0;
    SelectObject(dc, old);
    return px;
}

/* The dialog font at the dpi of the shell, asked of Windows afresh (design 6.8: the system message font at that dpi), not taken from the font the shell keeps: a shell font that was not
 * rebuilt after a dpi change is exactly the defect this check is for. */
static int dialog_font_px(HDC dc)
{
    NONCLIENTMETRICSW ncm;
    HFONT f;
    int px = 0;
    memset(&ncm, 0, sizeof ncm);
    ncm.cbSize = sizeof ncm;
    if (!SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof ncm, &ncm, 0, (UINT)frame_dpi())) return 0;
    f = CreateFontIndirectW(&ncm.lfMessageFont);
    if (f) { px = font_px(dc, f); DeleteObject(f); }
    return px;
}

/* The font a control really draws its text with. WM_GETFONT is what the control was given, but a static control or a button lets its parent choose again in WM_CTLCOLOR*, and a parent
 * that selects another font there (the stock 96-dpi font, in the old banner of the result dialog) draws with that one. So the parent is asked, on a scratch DC that holds the control's own font. */
static HFONT drawn_font(HWND parent, HWND ctl, HDC scratch, const wchar_t *cls)
{
    HFONT own = (HFONT)SendMessageW(ctl, WM_GETFONT, 0, 0), eff;
    UINT msg = !_wcsicmp(cls, L"Static") ? WM_CTLCOLORSTATIC : !_wcsicmp(cls, L"Button") ? WM_CTLCOLORBTN : !_wcsicmp(cls, L"Edit") ? WM_CTLCOLOREDIT : !_wcsicmp(cls, L"ListBox") ? WM_CTLCOLORLISTBOX : 0;
    HGDIOBJ old = SelectObject(scratch, own ? (HGDIOBJ)own : GetStockObject(DEFAULT_GUI_FONT));
    if (msg) SendMessageW(parent, msg, (WPARAM)scratch, (LPARAM)ctl);
    eff = (HFONT)GetCurrentObject(scratch, OBJ_FONT);
    SelectObject(scratch, old);
    return eff;
}

/* The font a control draws in, for a test that wants its metrics (the verify dialog's state file). */
HFONT ui_drawn_font(HWND parent, HWND ctl)
{
    wchar_t cls[24] = L"";
    HDC dc = GetDC(parent), scratch = CreateCompatibleDC(dc);
    HFONT f;
    GetClassNameW(ctl, cls, 24);
    f = drawn_font(parent, ctl, scratch, cls);
    DeleteDC(scratch);
    ReleaseDC(parent, dc);
    return f;
}

static int scale_class(const wchar_t *cls)
{
    return !_wcsicmp(cls, L"Static") || !_wcsicmp(cls, L"Button") || !_wcsicmp(cls, L"Edit") || !_wcsicmp(cls, L"ListBox") || !_wcsicmp(cls, L"ComboBox") || !_wcsicmp(cls, L"SysTabControl32");
}

/* Writes "scale": [...], "scale_n", "dialog_font_px", "headings": every label, button, banner, edit box, list and tab of the dialog draws in a font whose character height is within 15 %
 * of the dialog font's at the dpi in use (headings declared with ui_declare_heading excepted). Returns the number of findings. WP-2.7's look measured clipping and overlap only, so text that
 * fits its box at too small a size passed it (the banner at 144 and 192 dpi). */
static int lint_scale(HWND win, mk_json_out *j)
{
    HDC dc = GetDC(win), scratch = CreateCompatibleDC(dc);
    int ref = dialog_font_px(scratch), n = 0, heads = 0;
    HWND h;
    mk_json_key(j, "scale");
    mk_json_begin_array(j);
    for (h = GetWindow(win, GW_CHILD); h; h = GetWindow(h, GW_HWNDNEXT)) {
        wchar_t cls[24], txt[40] = L"";
        char entry[200], *u;
        int px, off;
        HFONT f;
        if (!IsWindowVisible(h)) continue;
        GetClassNameW(h, cls, 24);
        if (!scale_class(cls)) continue;
        if (_wcsicmp(cls, L"Edit")) GetWindowTextW(h, txt, 40);                                     /* never the text of an edit box (T-UI-DLG-02) */
        if (!_wcsicmp(cls, L"Static") && (!txt[0] || (GetWindowLongW(h, GWL_STYLE) & (SS_BITMAP | SS_ICON | SS_OWNERDRAW)))) continue;      /* a coloured box behind a text has no text of its own */
        if (GetPropW(h, HEADING_PROP)) { heads++; continue; }
        f = drawn_font(win, h, scratch, cls);
        px = font_px(scratch, f);
        off = ref > 0 ? px - ref : 0;
        if (ref > 0 && (off < 0 ? -off : off) * 100 > ref * 15) {
            u = app_w_to_utf8(txt);
            snprintf(entry, sizeof entry, "%ls:%.40s (font %d px, dialog font %d px, %d%%)", cls, u ? u : "", px, ref, ref ? px * 100 / ref : 0);
            mk_json_str(j, entry);
            free(u);
            n++;
        }
    }
    mk_json_end_array(j);
    mk_json_kint(j, "scale_n", n);
    mk_json_kint(j, "dialog_font_px", ref);
    mk_json_kint(j, "headings", heads);
    DeleteDC(scratch);
    ReleaseDC(win, dc);
    return n;
}

/* ------------------------------------------------------------------ a mechanical look at a dialog (WP-2.7: "nothing clipped, nothing overlapping", design 6.1) */

typedef struct { RECT r; wchar_t cls[24], text[60]; DWORD style; HFONT font; HWND h; } LintCtl;

/* Writes {"controls": n, "clipped": [...], "overlap": [...]}: a visible label, check box or button whose text does not fit its rectangle (width for one line, height for a paragraph), and two
 * visible controls that cover each other by more than a few pixels. Edit boxes, list boxes, combo boxes and the page preview have no text of their own to measure. */
void ui_lint(HWND win, mk_json_out *j)
{
    LintCtl c[96];
    int n = 0, i, k, nclip = 0, nov = 0;
    HWND h;
    HDC dc = GetDC(win), scratch = CreateCompatibleDC(dc);
    for (h = GetWindow(win, GW_CHILD); h && n < 96; h = GetWindow(h, GW_HWNDNEXT)) {
        LintCtl *l = &c[n];
        POINT p;
        if (!IsWindowVisible(h)) continue;
        GetWindowRect(h, &l->r);
        p.x = l->r.left; p.y = l->r.top; ScreenToClient(win, &p);
        OffsetRect(&l->r, p.x - l->r.left, p.y - l->r.top);
        GetClassNameW(h, l->cls, 24);
        if (_wcsicmp(l->cls, L"Edit")) GetWindowTextW(h, l->text, 60);               /* never the text of an edit box: it may hold a password (T-UI-DLG-02) */
        else l->text[0] = 0;
        l->style = (DWORD)GetWindowLongW(h, GWL_STYLE);
        l->font = drawn_font(win, h, scratch, l->cls);                              /* the font the control really draws in, not only the one it was given (WP-2.9c) */
        l->h = h;
        n++;
    }
    mk_json_begin_object(j);
    mk_json_kint(j, "controls", n);
    mk_json_key(j, "clipped");
    mk_json_begin_array(j);
    for (i = 0; i < n; i++) {
        LintCtl *l = &c[i];
        int is_static = !_wcsicmp(l->cls, L"Static"), is_button = !_wcsicmp(l->cls, L"Button");
        wchar_t full[1200];
        HGDIOBJ old;
        RECT m = {0, 0, l->r.right - l->r.left, 0};
        int w = l->r.right - l->r.left, h2 = l->r.bottom - l->r.top, need_w, need_h, lines;
        if (!(is_static || is_button) || !l->text[0] || (is_static && (l->style & (SS_PATHELLIPSIS | SS_ENDELLIPSIS | SS_BITMAP | SS_ICON | SS_OWNERDRAW)))) continue;
        GetWindowTextW(l->h, full, 1200);
        old = SelectObject(dc, l->font ? l->font : (HFONT)GetStockObject(DEFAULT_GUI_FONT));
        DrawTextW(dc, full, -1, &m, DT_CALCRECT | DT_NOPREFIX | DT_EXPANDTABS);
        need_w = m.right - m.left; need_h = m.bottom - m.top;
        lines = ui_text_lines(full);
        SelectObject(dc, old);
        if (is_button && (l->style & 0xF) != BS_PUSHBUTTON && (l->style & 0xF) != BS_DEFPUSHBUTTON) need_w += 20;        /* the box or circle and its gap */
        else if (is_button) need_w += 8;
        if (need_w > w + 1 || (lines > 1 && need_h > h2 + 2)) {
            char *u = app_w_to_utf8(l->text);
            char entry[160];
            snprintf(entry, sizeof entry, "%.60s (needs %dx%d, has %dx%d)", u ? u : "", need_w, need_h, w, h2);
            mk_json_str(j, entry);
            free(u);
            nclip++;
        }
    }
    mk_json_end_array(j);
    mk_json_key(j, "overlap");
    mk_json_begin_array(j);
    for (i = 0; i < n; i++) for (k = i + 1; k < n; k++) {
        RECT x;
        long area;
        if (!IntersectRect(&x, &c[i].r, &c[k].r)) continue;
        area = (x.right - x.left) * (x.bottom - x.top);
        if (area > 6 && !(c[i].text[0] == 0 && !_wcsicmp(c[i].cls, L"Static")) && !(c[k].text[0] == 0 && !_wcsicmp(c[k].cls, L"Static"))) {      /* an empty static is a coloured box behind a text */
            char entry[200], *a = app_w_to_utf8(c[i].text), *b = app_w_to_utf8(c[k].text);
            snprintf(entry, sizeof entry, "%.40s | %.40s (%ld px)", a ? a : "", b ? b : "", area);
            mk_json_str(j, entry);
            free(a); free(b);
            nov++;
        }
    }
    mk_json_end_array(j);
    mk_json_kint(j, "clipped_n", nclip);
    mk_json_kint(j, "overlap_n", nov);
    lint_scale(win, j);                                                       /* WP-2.9c (C81): the scale of the text against the dialog font */
    mk_json_key(j, "tab");                                                    /* the order Tab takes: "Class:start of the text", round once; and which button Enter presses */
    mk_json_begin_array(j);
    {
        HWND first = GetNextDlgTabItem(win, NULL, FALSE), cur = first, def = NULL;
        int guard = 0;
        while (cur && guard++ < 80) {
            wchar_t cls[24] = L"", tx[24] = L"";
            char ent[100], *a, *b;
            GetClassNameW(cur, cls, 24);
            if (_wcsicmp(cls, L"Edit")) GetWindowTextW(cur, tx, 24);                 /* never the text of an edit box */
            if (!_wcsicmp(cls, L"Button") && (GetWindowLongW(cur, GWL_STYLE) & 0xF) == BS_DEFPUSHBUTTON) def = cur;
            a = app_w_to_utf8(cls); b = app_w_to_utf8(tx);
            snprintf(ent, sizeof ent, "%s:%s", a ? a : "", b ? b : "");
            mk_json_str(j, ent);
            free(a); free(b);
            cur = GetNextDlgTabItem(win, cur, FALSE);
            if (cur == first) break;
        }
        mk_json_end_array(j);
        { wchar_t tx[40] = L""; char *u; if (def) GetWindowTextW(def, tx, 40); u = app_w_to_utf8(tx); mk_json_kstr(j, "default_button", u ? u : ""); free(u); }
    }
    mk_json_end_object(j);
    DeleteDC(scratch);
    ReleaseDC(win, dc);
}

/* ------------------------------------------------------------------ a self-test of the look itself (script command assert-lint-selftest) */

static HWND g_lt_swapped;                                   /* the label whose font the test window changes in WM_CTLCOLORSTATIC, as the old banner of the result dialog did */
static HFONT g_lt_small;

static LRESULT CALLBACK lt_proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    if (m == WM_CTLCOLORSTATIC) {
        if ((HWND)lp == g_lt_swapped && g_lt_small) SelectObject((HDC)wp, g_lt_small);
        SetBkMode((HDC)wp, TRANSPARENT);
        return (LRESULT)GetStockObject(NULL_BRUSH);
    }
    return DefWindowProcW(h, m, wp, lp);
}

/* Four labels in a hidden window: one in the dialog font (clean), one in a font twice as large, the same declared a heading (left alone), and one that has the dialog font but has its parent draw it in
 * a font half the size (the banner of C81). The look must report exactly the second and the fourth. 0 when it does, else a sentence in err. */
int ui_lint_selftest(char *err, size_t cap)
{
    static int registered;
    WNDCLASSW wc;
    HWND win, a, b, c, d;
    HFONT big = NULL;
    HDC dc;
    int ref, rc = 0;
    mk_json_out j;
    const char *t;
    LOGFONTW lf;
    if (!registered) {
        memset(&wc, 0, sizeof wc);
        wc.lpfnWndProc = lt_proc; wc.hInstance = GetModuleHandleW(NULL); wc.lpszClassName = L"MEOK_LINTTEST";
        if (!RegisterClassW(&wc)) { snprintf(err, cap, "the test window class was not registered"); return -1; }
        registered = 1;
    }
    dc = GetDC(NULL);
    ref = dialog_font_px(dc);
    ReleaseDC(NULL, dc);
    win = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"MEOK_LINTTEST", L"lint", WS_POPUP | WS_VISIBLE, -32000, -32000, 400, 200, NULL, NULL, GetModuleHandleW(NULL), NULL);
    if (!win || ref <= 0) { snprintf(err, cap, "no test window or no dialog font (%d px)", ref); if (win) DestroyWindow(win); return -1; }
    GetObjectW(frame_font(), sizeof lf, &lf);
    lf.lfHeight = lf.lfHeight * 2; lf.lfWidth = 0;
    big = CreateFontIndirectW(&lf);
    lf.lfHeight = lf.lfHeight / 4;
    g_lt_small = CreateFontIndirectW(&lf);
    a = CreateWindowExW(0, L"STATIC", L"normal", WS_CHILD | WS_VISIBLE | SS_LEFT, 5, 5, 300, 20, win, NULL, GetModuleHandleW(NULL), NULL);
    b = CreateWindowExW(0, L"STATIC", L"too big", WS_CHILD | WS_VISIBLE | SS_LEFT, 5, 30, 300, 20, win, NULL, GetModuleHandleW(NULL), NULL);
    c = CreateWindowExW(0, L"STATIC", L"a heading", WS_CHILD | WS_VISIBLE | SS_LEFT, 5, 55, 300, 20, win, NULL, GetModuleHandleW(NULL), NULL);
    d = CreateWindowExW(0, L"STATIC", L"swapped", WS_CHILD | WS_VISIBLE | SS_LEFT, 5, 80, 300, 20, win, NULL, GetModuleHandleW(NULL), NULL);
    SendMessageW(a, WM_SETFONT, (WPARAM)frame_font(), TRUE);
    SendMessageW(b, WM_SETFONT, (WPARAM)big, TRUE);
    SendMessageW(c, WM_SETFONT, (WPARAM)big, TRUE);
    SendMessageW(d, WM_SETFONT, (WPARAM)frame_font(), TRUE);
    ui_declare_heading(c);
    g_lt_swapped = d;
    mk_json_init(&j);
    ui_lint(win, &j);
    t = mk_json_cstr(&j);
    {
        const char *s0 = strstr(t, "\"scale\":["), *s1 = strstr(t, "\"scale_n\"");                 /* only the findings: the Tab list also names every label */
        char found[600] = "";
        if (s0 && s1 && s1 > s0) snprintf(found, sizeof found, "%.*s", (int)(s1 - s0) < 599 ? (int)(s1 - s0) : 599, s0);
        if (!mk_json_complete(&j)) { snprintf(err, cap, "the look wrote broken JSON"); rc = -1; }
        else if (!strstr(t, "\"scale_n\":2") || !strstr(t, "\"headings\":1") || !strstr(found, "too big") || !strstr(found, "swapped") || strstr(found, "normal") || strstr(found, "a heading")) {
            snprintf(err, cap, "the text-scale look should report 'too big' and 'swapped' (a font changed by the parent) and leave 'normal' and the declared heading alone; it found: %.200s", found[0] ? found : t);
            rc = -1;
        }
    }
    mk_json_free(&j);
    g_lt_swapped = NULL;
    DestroyWindow(win);
    if (big) DeleteObject(big);
    if (g_lt_small) { DeleteObject(g_lt_small); g_lt_small = NULL; }
    return rc;
}

