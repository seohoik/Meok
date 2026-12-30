/* selftest_ui.c: `Meok.exe --selftest-ui <script> --out <dir> [--base <dir>]` (design 8.5).
 *
 * The window is created off-screen (x = -32000, WS_EX_NOACTIVATE, shown without activation, never on the user's desktop; frame.c).
 * The script runs on the UI thread inside the real message loop: one command per loop turn, input is injected as real messages
 * (WM_KEYDOWN, WM_MOUSEWHEEL, WM_DPICHANGED) sent to the real window procedures, and every dispatch and every injected message is
 * timed, so the stall log in the state JSON is the log of the UI thread that served the script (B17). An off-screen window gets
 * no WM_PAINT, so after each turn the loop paints by itself (canvas_present) and `shot` paints with WM_PRINT into a memory DC.
 *
 * Commands (one per line, # comments; paths are relative to --base, default the script's folder):
 *   open <file>   wait-idle [ms]   sleep <ms>   goto <page>   zoom <fit-width|fit-page|PERCENT>   dpi <dpi>
 *   key [CTRL+][SHIFT+]<PGDN|PGUP|HOME|END|SPACE|UP|DOWN|LEFT|RIGHT|PLUS|MINUS|A..Z|0..9>
 *   wheel <notches> [ctrl|shift] [x y]       positive notches scroll up or zoom in; the point is in canvas pixels, default the centre
 *   scrollrun <steps> <notches per step> [interval ms]     the scripted scroll of B16 and B17: wheel, paint, pump messages
 *   shot <name>   dump-state <name>   quit
 *   assert-pages N   assert-page N   assert-zoom-mode <fit-width|fit-page|fixed>   assert-zoom PERCENT [tolerance]
 *   assert-status contains "text"   assert-title contains "text"   assert-stalls MAX   assert-complete   assert-page-at-least N   assert-error-shown
 *
 * WP-1.14: keys go to the window that has (in the self-test: would have) the keyboard, so a script follows the same path as a person:
 *   key also takes F1..F12, ENTER, ESC, TAB, BACK, DEL, SLASH, COMMA, ALT+; `type "text"` sends WM_CHAR to the focused box
 *   cmd <CmdName>   assert-cmd <CmdName> <0|1>   (run a command of the table; whether it is enabled)
 *   click <x> <y> [clicks]   click-pt <page> <x> <y> [clicks]   drag-pt <page> <x0> <y0> <x1> <y1>   click-minibar <0..4>
 *     (the mouse as real messages to the canvas; -pt takes a point on a page in points from its top left)
 *   thumb-click <page>   thumb-rclick <page>   outline-click <row>   sidebar-wheel <delta>        (sidebar)
 *   dt-fault <kind>  (1.0.3: the next job of this kind on the doc thread, J_* in docthread.c, meets an engine error that nothing catches)
 *   dt-hold <ms>     (1.1: a job on the doc thread that takes this long and cannot be stopped, as an edit or a save of a large file)
 *   clear            (empties the text box that has the keyboard)
 *   find <text>      (the text goes into the search box in one piece, as a paste)
 *   ime <text>   ime-end        (simulates the Korean IME's composition in the search box: the last character of text is still composing)
 *   assert-selection "text"   assert-clipboard "text"   assert-find-count N   assert-find-current N   assert-find-needle "text"
 *   assert-notice "text"   assert-edit <page|find> "text"
 * WP-1.15 (home screen, history, single-file mutex): keys and `type` go to the home screen's box or list like any others, and
 *   open-private <file>     hist-flush (write the pending view state now, as the 5 s debounce would)
 *   home-click <row> [star]   home-button <open|import|clear|folders>    (the mouse as real messages to the home window; rows count from 0)
 *   locate-pick <path>      (the answer of the dialog "where did this file go"; the self-test shows no dialog)
 *   import-file <path>      (SumatraPDF's settings, read only; the default file is never read in the self-test)
 *   hist-bulk <n> <prefix>  (n touches of invented paths, one write cycle each: the concurrent-writer test)
 *   wait-file <path> <ms>   wait-forward <n> <ms>   settings-set <key> <value>   assert-home <shown|hidden>
 * WP-3.7 (a refused profile write is waited out and kept; carried C57): io-selftest (the write helper, in this process, on the test profile)
 *   wait-hist <counter> <n|+k> <ms>   (until a counter of the writers is at least n, or k more than it is now: retries giveups kept replayed writes errors, settings_*)
 *   hist-session <path> <page>   settings-put-async <key> <value>   settings-try <key> <value>   (one settings_set on the UI thread: its answer and its time are in the state file)
 * WP-2.4: touch-file <path>   (an empty file: the script's signal to a helper process, which locks a file or removes a drive when it sees it; wait-file is the other half)
 * wp-paint: wait-settled [ms]   (until the frame has repainted after DWM's first present since it was shown; frame.c first_show_settle)
 * The self-test never takes the keyboard focus, the mouse capture, the system clipboard or a popup menu, never starts Explorer or another
 * Meok, and without --test-profile-dir has no history at all. */
#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "dialogs.h"
#include "annot_ui.h"
#include "history.h"
#include "red_ui.h"
#include "recovery.h"
#include "bridge_ui.h"
#include "search_win.h"

#include <shellapi.h>
#include <shlobj.h>

#define MAX_LINES 512
#define MAX_FAIL  24
#define MAX_RUNS  8

static struct {
    int      active, n, pc, done, exit_code;
    char    *line[MAX_LINES];
    int      lineno[MAX_LINES];
    wchar_t  out[520], base[520];
    char     err[600];
    int      waiting, sleeping, wait_fwd, wait_settled;
    int    (*wait_pred)(void);                               /* WP-2.8: wait until this is true (st_wait_for) */
    char     wait_what[80];
    wchar_t  wait_file[520];
    double   wait_until;
    double   wait_since, wait_limit, sleep_until, t_start;
    int      nfail;
    char     fail[MAX_FAIL][320];
    int      ncmd, last_sy;
    struct { int steps, notches; double interval, frame_p50, frame_p95, frame_max, wheel_max, paint_max; } run[MAX_RUNS];
    int      nrun;
} st;

int st_active(void) { return st.active; }
const char *st_error(void) { return st.err; }
int st_exit_code(void) { return st.exit_code; }

/* ------------------------------------------------------------------ files */

static int read_all(const wchar_t *path, char **data, size_t *len)
{
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    LARGE_INTEGER sz;
    DWORD got = 0;
    if (h == INVALID_HANDLE_VALUE) return -1;
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart > (1 << 20)) { CloseHandle(h); return -1; }
    *data = (char *)malloc((size_t)sz.QuadPart + 1);
    if (!*data || !ReadFile(h, *data, (DWORD)sz.QuadPart, &got, NULL)) { CloseHandle(h); free(*data); return -1; }
    CloseHandle(h);
    (*data)[got] = 0;
    *len = got;
    return 0;
}

static int write_all(const wchar_t *path, const void *data, size_t n)
{
    DWORD done = 0;
    HANDLE h = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return -1;
    WriteFile(h, data, (DWORD)n, &done, NULL);
    CloseHandle(h);
    return done == n ? 0 : -1;
}

static void out_path(wchar_t *dst, size_t n, const wchar_t *name, const wchar_t *ext)
{
    _snwprintf(dst, n, L"%ls\\%ls%ls", st.out, name, ext);
}

static void vfail(const char *fmt, va_list ap)
{
    char msg[260];
    vsnprintf(msg, sizeof msg, fmt, ap);
    if (st.nfail < MAX_FAIL) snprintf(st.fail[st.nfail], sizeof st.fail[0], "line %d: %s (%s)", st.pc > 0 && st.pc <= st.n ? st.lineno[st.pc - 1] : 0, msg, st.pc > 0 && st.pc <= st.n ? st.line[st.pc - 1] : "");
    st.nfail++;
}

static void fail(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vfail(fmt, ap);
    va_end(ap);
}

void st_fail(const char *fmt, ...)                                  /* for organiser.c's script commands */
{
    va_list ap;
    va_start(ap, fmt);
    vfail(fmt, ap);
    va_end(ap);
}

/* ------------------------------------------------------------------ load */

int st_load(const wchar_t *script, const wchar_t *out_dir, const wchar_t *base_dir)
{
    char *txt = NULL, *p;
    size_t len = 0;
    int ln = 0;
    wchar_t tmp[520];
    memset(&st, 0, sizeof st);
    if (read_all(script, &txt, &len) != 0) { snprintf(st.err, sizeof st.err, "cannot read the script"); return 1; }
    _snwprintf(st.out, 520, L"%ls", out_dir);
    if (base_dir && base_dir[0]) _snwprintf(st.base, 520, L"%ls", base_dir);
    else {
        wchar_t *s;
        _snwprintf(tmp, 520, L"%ls", script);
        s = wcsrchr(tmp, L'\\');
        if (!s) s = wcsrchr(tmp, L'/');
        if (s) *s = 0; else wcscpy(tmp, L".");
        _snwprintf(st.base, 520, L"%ls", tmp);
    }
    SHCreateDirectoryExW(NULL, st.out, NULL);
    p = txt;
    if ((unsigned char)p[0] == 0xEF && (unsigned char)p[1] == 0xBB && (unsigned char)p[2] == 0xBF) p += 3;
    while (*p && st.n < MAX_LINES) {
        char *e = strchr(p, '\n'), *s;
        size_t l = e ? (size_t)(e - p) : strlen(p);
        ln++;
        while (l && (p[l - 1] == '\r' || p[l - 1] == ' ' || p[l - 1] == '\t')) l--;
        s = p;
        while (l && (*s == ' ' || *s == '\t')) { s++; l--; }
        if (l && *s != '#') {
            st.line[st.n] = (char *)malloc(l + 1);
            memcpy(st.line[st.n], s, l);
            st.line[st.n][l] = 0;
            st.lineno[st.n++] = ln;
        }
        p = e ? e + 1 : p + strlen(p);
    }
    free(txt);
    st.active = 1;
    st.t_start = app_ms();
    st.last_sy = -1;
    return 0;
}

/* ------------------------------------------------------------------ helpers for commands */

static int tokenise(char *s, char **tok, int max)
{
    int n = 0;
    while (*s && n < max) {
        while (*s == ' ' || *s == '\t') s++;
        if (!*s) break;
        if (*s == '"') { tok[n++] = ++s; while (*s && *s != '"') s++; if (*s) *s++ = 0; }
        else { tok[n++] = s; while (*s && *s != ' ' && *s != '\t') s++; if (*s) *s++ = 0; }
    }
    return n;
}

static int hold_job(mk_session *s, void *ms) { (void)s; Sleep((DWORD)(INT_PTR)ms); return 0; }              /* dt-hold */

static int is_idle(void)
{
    MSG m;
    if (dt_busy() || dt_pending_results() > 0 || hist_busy() || settings_async_busy() || settings_purge_busy() || frame_waiting()) return 0;
    if (PeekMessageW(&m, NULL, 0, 0, PM_NOREMOVE)) return 0;
    return !canvas_dirty();
}

static void pump(double ms)
{
    double end = app_ms() + ms;
    for (;;) {
        MSG m;
        double left;
        while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) {
            if (m.message == WM_QUIT) { PostQuitMessage((int)m.wParam); return; }
            TranslateMessage(&m);
            frame_dispatch(&m);
        }
        canvas_present();
        left = end - app_ms();
        if (left <= 0) break;
        MsgWaitForMultipleObjectsEx(0, NULL, (DWORD)ceil(left), QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    }
}

/* SendMessage to a real window procedure, timed like any dispatched message. */
static LRESULT send_timed(HWND h, UINT m, WPARAM w, LPARAM l)
{
    double t0 = app_ms(), ms;
    LRESULT r = SendMessageW(h, m, w, l);
    ms = app_ms() - t0;
    frame_stall_note(h, m, ms);
    return r;
}

LRESULT st_send(HWND h, UINT m, WPARAM w, LPARAM l) { return send_timed(h, m, w, l); }

static void pump(double ms);
void st_pump(double ms) { pump(ms); }                              /* handle what has arrived (thumbnails, results), as the message loop would between two timer ticks */

static void resolve(const char *name, wchar_t *dst, size_t n);
void st_resolve(const char *name, wchar_t *dst, size_t n)            /* "@out/x" is in the folder of --out (a place a script may write to), else as `open` */
{
    if (!strncmp(name, "@out/", 5)) {
        wchar_t *w = app_utf8_to_w(name + 5), *p;
        if (w) for (p = w; *p; p++) if (*p == L'/') *p = L'\\';
        _snwprintf(dst, n, L"%ls\\%ls", st.out, w ? w : L"");
        free(w);
    } else resolve(name, dst, n);
}

static void resolve(const char *name, wchar_t *dst, size_t n)
{
    wchar_t *w = app_utf8_to_w(name), *p;
    if (w) for (p = w; *p; p++) if (*p == L'/') *p = L'\\';
    if (w && (w[1] == L':' || (w[0] == L'\\' && w[1] == L'\\'))) _snwprintf(dst, n, L"%ls", w);
    else _snwprintf(dst, n, L"%ls\\%ls", st.base, w ? w : L"");
    free(w);
}

static unsigned vk_of(const char *name, int *mods)
{
    char buf[64];
    char *tok, *save = NULL;
    unsigned vk = 0;
    snprintf(buf, sizeof buf, "%s", name);
    *mods = 0;
    for (tok = strtok_s(buf, "+", &save); tok; tok = strtok_s(NULL, "+", &save)) {
        if (!_stricmp(tok, "CTRL")) *mods |= KM_CTRL;
        else if (!_stricmp(tok, "SHIFT")) *mods |= KM_SHIFT;
        else if (!_stricmp(tok, "ALT")) *mods |= KM_ALT;
        else if (!_stricmp(tok, "PGDN")) vk = VK_NEXT;
        else if (!_stricmp(tok, "PGUP")) vk = VK_PRIOR;
        else if (!_stricmp(tok, "HOME")) vk = VK_HOME;
        else if (!_stricmp(tok, "END")) vk = VK_END;
        else if (!_stricmp(tok, "SPACE")) vk = VK_SPACE;
        else if (!_stricmp(tok, "UP")) vk = VK_UP;
        else if (!_stricmp(tok, "DOWN")) vk = VK_DOWN;
        else if (!_stricmp(tok, "LEFT")) vk = VK_LEFT;
        else if (!_stricmp(tok, "RIGHT")) vk = VK_RIGHT;
        else if (!_stricmp(tok, "PLUS")) vk = VK_OEM_PLUS;
        else if (!_stricmp(tok, "MINUS")) vk = VK_OEM_MINUS;
        else if (!_stricmp(tok, "ENTER")) vk = VK_RETURN;
        else if (!_stricmp(tok, "ESC")) vk = VK_ESCAPE;
        else if (!_stricmp(tok, "TAB")) vk = VK_TAB;
        else if (!_stricmp(tok, "BACK")) vk = VK_BACK;
        else if (!_stricmp(tok, "DEL")) vk = VK_DELETE;
        else if (!_stricmp(tok, "SLASH")) vk = VK_OEM_2;
        else if (!_stricmp(tok, "COMMA")) vk = VK_OEM_COMMA;
        else if ((tok[0] == 'F' || tok[0] == 'f') && atoi(tok + 1) >= 1 && atoi(tok + 1) <= 12) vk = (unsigned)(VK_F1 + atoi(tok + 1) - 1);
        else if (strlen(tok) == 1) vk = (unsigned)toupper((unsigned char)tok[0]);
    }
    return vk;
}

unsigned st_vk(const char *name, int *mods) { return vk_of(name, mods); }

static void send_key(const char *name)
{
    int mods;
    unsigned vk = vk_of(name, &mods);
    HWND c = app_focus_hwnd();
    if (!vk) { fail("unknown key %s", name); return; }
    if (!c) c = canvas_hwnd();
    app_set_mods_override(mods);
    send_timed(c, (mods & KM_ALT) ? WM_SYSKEYDOWN : WM_KEYDOWN, vk, 1 | ((LPARAM)MapVirtualKeyW(vk, MAPVK_VK_TO_VSC) << 16) | ((mods & KM_ALT) ? (1 << 29) : 0));
    if (vk == VK_BACK && c != canvas_hwnd()) send_timed(c, WM_CHAR, 8, 1);               /* TranslateMessage would add this character */
    app_set_mods_override(-1);
}

static void send_wheel(int notches, int keys, int has_pt, int x, int y)
{
    HWND c = canvas_hwnd();
    RECT rc;
    POINT pt;
    GetClientRect(c, &rc);
    pt.x = has_pt ? x : rc.right / 2;
    pt.y = has_pt ? y : rc.bottom / 2;
    ClientToScreen(c, &pt);
    send_timed(c, WM_MOUSEWHEEL, MAKEWPARAM(keys, (short)(notches * WHEEL_DELTA)), MAKELPARAM((short)pt.x, (short)pt.y));
}

/* ------------------------------------------------------------------ WP-1.14: mouse, text and the sidebar */

static void send_click(HWND w, int x, int y, int clicks)
{
    int i;
    for (i = 0; i < (clicks > 0 ? clicks : 1); i++) {
        send_timed(w, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM((short)x, (short)y));
        send_timed(w, WM_LBUTTONUP, 0, MAKELPARAM((short)x, (short)y));
    }
}

static int pt_to_client(int page1, double xp, double yp, int *x, int *y)
{
    int ox, oy;
    if (!canvas_page_origin(page1 - 1, &ox, &oy)) return 0;
    *x = ox + (int)lround(xp * canvas_scale());
    *y = oy + (int)lround(yp * canvas_scale());
    return 1;
}

static void send_drag(int x0, int y0, int x1, int y1)
{
    HWND c = canvas_hwnd();
    int i;
    send_timed(c, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM((short)x0, (short)y0));
    for (i = 1; i <= 6; i++) send_timed(c, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM((short)(x0 + (x1 - x0) * i / 6), (short)(y0 + (y1 - y0) * i / 6)));
    send_timed(c, WM_LBUTTONUP, 0, MAKELPARAM((short)x1, (short)y1));
}

/* Typing: what the keyboard sends for each character, the key press first (a letter is a virtual key, a Korean character arrives with the
 * IME's VK_PROCESSKEY) and then the character, so a script that types into the page, the sidebar or a box takes the same path as a person. */
static void send_text(const char *utf8)
{
    wchar_t *w = app_utf8_to_w(utf8), *p;
    HWND f = app_focus_hwnd();
    if (!f) f = canvas_hwnd();
    if (w) for (p = w; *p; p++) {
        SHORT ks = *p < 128 ? VkKeyScanW(*p) : -1;
        unsigned vk = ks != -1 ? (unsigned)(ks & 0xFF) : VK_PROCESSKEY;
        int mods = ks != -1 ? ((ks & 0x100) ? KM_SHIFT : 0) | ((ks & 0x200) ? KM_CTRL : 0) : 0;
        app_set_mods_override(mods);
        send_timed(f, WM_KEYDOWN, vk, 1);
        app_set_mods_override(-1);
        send_timed(f, WM_CHAR, (WPARAM)*p, 1);
    }
    free(w);
}

static HWND box_of(const char *which) { return !strcmp(which, "page") ? goto_edit() : find_edit(); }

/* ------------------------------------------------------------------ shot and dump-state */

static void do_shot_of(HWND hw, const char *name)
{
    RECT rc;
    HDC sdc = GetDC(NULL), mdc;
    HBITMAP bmp, old;
    BITMAPINFO bi;
    void *bits = NULL;
    wchar_t *wn = app_utf8_to_w(name), path[600];
    char *u8;
    int w, h;
    int pop = (GetWindowLongW(hw, GWL_STYLE) & WS_POPUP) != 0;                  /* WP-1.20: a dialog is a popup: the whole window, title bar included (the client alone would shift its children) */
    GetClientRect(hw, &rc);
    if (pop) { GetWindowRect(hw, &rc); rc.right -= rc.left; rc.bottom -= rc.top; rc.left = rc.top = 0; }
    w = rc.right; h = rc.bottom;
    mdc = CreateCompatibleDC(sdc);
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    bmp = CreateDIBSection(sdc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!bmp || !bits) { fail("cannot make the shot bitmap"); DeleteDC(mdc); ReleaseDC(NULL, sdc); free(wn); return; }
    old = (HBITMAP)SelectObject(mdc, bmp);
    SendMessageW(hw, WM_PRINT, (WPARAM)mdc, PRF_CLIENT | PRF_CHILDREN | PRF_ERASEBKGND | (pop ? PRF_NONCLIENT : 0));      /* design 8.5 */
    GdiFlush();
    out_path(path, 600, wn, L".png");
    u8 = app_w_to_utf8(path);
    if (mk_write_png_bgra(u8, (const unsigned char *)bits, w, h) != MK_OK) fail("cannot write %s", u8);
    free(u8);
    SelectObject(mdc, old);
    DeleteObject(bmp);
    DeleteDC(mdc);
    ReleaseDC(NULL, sdc);
    free(wn);
}

static void do_shot(const char *name) { do_shot_of(frame_hwnd(), name); }
void st_shot(HWND hw, const char *name) { if (hw) do_shot_of(hw, name); else fail("no window to shoot"); }

static void state_json(mk_json_out *j, const char *name)
{
    int i;
    mk_json_begin_object(j);
    mk_json_kint(j, "schema", 1);
    mk_json_kstr(j, "name", name);
    mk_json_knum(j, "script_elapsed_ms", app_ms() - st.t_start);
    mk_json_kint(j, "script_line", st.pc > 0 && st.pc <= st.n ? st.lineno[st.pc - 1] : 0);
    mk_json_key(j, "frame");
    frame_dump(j);
    mk_json_key(j, "canvas");
    canvas_dump(j);
    mk_json_key(j, "selection");
    sel_dump(j);
    mk_json_key(j, "find");
    find_dump(j);
    mk_json_key(j, "sidebar");
    sidebar_dump(j);
    mk_json_key(j, "palette");
    palette_dump(j);
    mk_json_key(j, "organiser");
    org_dump(j);
    mk_json_key(j, "commands");
    cmd_dump(j);
    mk_json_key(j, "home");
    home_dump(j);
    mk_json_key(j, "history");
    hist_dump(j);
    mk_json_key(j, "instance");
    inst_dump(j);
    mk_json_key(j, "settings");
    settings_dump(j);
    mk_json_key(j, "annot");
    annot_dump(j);
    mk_json_key(j, "redact");
    red_dump(j);                                                    /* WP-1.16: the review panel, the marks, the confirmation and the result dialog */
    mk_json_key(j, "dialogs");
    dlg_dump(j);
    mk_json_key(j, "bridge");
    bridge_dump(j);                                                 /* WP-4.1: where SumatraPDF is, the command lines built, the counts */
    mk_json_key(j, "recovery");
    rec_dump(j);                                                    /* WP-2.8: the snapshot schedule, what was written and when, the question */
    mk_json_key(j, "folder_search");
    sw_dump(j);                                                     /* 1.2 */
    mk_json_key(j, "render");
    dt_stats_json(j);
    mk_json_key(j, "stalls");
    frame_json_stalls(j);
    mk_json_key(j, "paint");
    frame_paint_stats_json(j);
    mk_json_key(j, "scroll_runs");
    mk_json_begin_array(j);
    for (i = 0; i < st.nrun; i++) {
        mk_json_begin_object(j);
        mk_json_kint(j, "steps", st.run[i].steps);
        mk_json_kint(j, "notches_per_step", st.run[i].notches);
        mk_json_knum(j, "interval_ms", st.run[i].interval);
        mk_json_knum(j, "frame_p50_ms", st.run[i].frame_p50);
        mk_json_knum(j, "frame_p95_ms", st.run[i].frame_p95);
        mk_json_knum(j, "frame_max_ms", st.run[i].frame_max);
        mk_json_knum(j, "wheel_handler_max_ms", st.run[i].wheel_max);
        mk_json_knum(j, "paint_max_ms", st.run[i].paint_max);
        mk_json_end_object(j);
    }
    mk_json_end_array(j);
    mk_json_end_object(j);
}

static void do_dump(const char *name)
{
    mk_json_out j;
    wchar_t *wn = app_utf8_to_w(name), path[600];
    mk_json_init(&j);
    state_json(&j, name);
    out_path(path, 600, wn, L".json");
    if (!mk_json_complete(&j) || write_all(path, mk_json_cstr(&j), strlen(mk_json_cstr(&j))) != 0) fail("cannot write the state file %s", name);
    mk_json_free(&j);
    free(wn);
}

static int cmp_d(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return (x > y) - (x < y); }

static void do_scrollrun(int steps, int notches, double interval)
{
    double *fr_ms = (double *)malloc((size_t)steps * sizeof(double));
    double wheel_max = 0, paint_max = 0;
    int i, rn = st.nrun < MAX_RUNS ? st.nrun : MAX_RUNS - 1;
    if (!fr_ms) return;
    for (i = 0; i < steps; i++) {
        double t0 = app_ms(), t1, t2;
        send_wheel(-notches, 0, 0, 0, 0);
        t1 = app_ms();
        canvas_present();                                     /* this paint is the frame: bitmaps from the cache, one back-buffer blit */
        t2 = app_ms();
        fr_ms[i] = t2 - t0;
        if (t1 - t0 > wheel_max) wheel_max = t1 - t0;
        if (t2 - t1 > paint_max) paint_max = t2 - t1;
        pump(interval);
    }
    qsort(fr_ms, (size_t)steps, sizeof(double), cmp_d);
    st.run[rn].steps = steps;
    st.run[rn].notches = notches;
    st.run[rn].interval = interval;
    st.run[rn].frame_p50 = fr_ms[(int)ceil(0.50 * steps) - 1];
    st.run[rn].frame_p95 = fr_ms[(int)ceil(0.95 * steps) - 1];
    st.run[rn].frame_max = fr_ms[steps - 1];
    st.run[rn].wheel_max = wheel_max;
    st.run[rn].paint_max = paint_max;
    st.nrun = rn + 1;
    free(fr_ms);
}

static void finish(void)
{
    mk_json_out j;
    wchar_t path[600];
    int i;
    mk_json_init(&j);
    state_json(&j, "final");
    out_path(path, 600, L"final-state", L".json");
    write_all(path, mk_json_cstr(&j), strlen(mk_json_cstr(&j)));
    mk_json_reset(&j);
    mk_json_begin_object(&j);
    mk_json_kint(&j, "schema", 1);
    mk_json_kbool(&j, "ok", st.nfail == 0);
    mk_json_kint(&j, "commands", st.ncmd);
    mk_json_knum(&j, "elapsed_ms", app_ms() - st.t_start);
    mk_json_kint(&j, "failure_count", st.nfail);
    mk_json_key(&j, "failures");
    mk_json_begin_array(&j);
    for (i = 0; i < st.nfail && i < MAX_FAIL; i++) mk_json_str(&j, st.fail[i]);
    mk_json_end_array(&j);
    mk_json_end_object(&j);
    out_path(path, 600, L"result", L".json");
    write_all(path, mk_json_cstr(&j), strlen(mk_json_cstr(&j)));
    mk_json_free(&j);
    st.exit_code = st.nfail ? 1 : 0;
    st.done = 1;
}

/* ------------------------------------------------------------------ the interpreter */

static int contains(const wchar_t *hay, const char *needle_utf8)
{
    wchar_t *n = app_utf8_to_w(needle_utf8);
    int r = n && wcsstr(hay, n) != NULL;
    free(n);
    return r;
}

static char g_wh_name[40];                                                  /* wait-hist: the counter and the value it must reach */
static int  g_wh_n;
static int wh_pred(void) { return hist_stat(g_wh_name) >= g_wh_n; }

static void run_command(char *line)
{
    char *t[24];
    int n = tokenise(line, t, 24);
    wchar_t path[1040];
    if (n == 0) return;
    st.ncmd++;
    if (!strcmp(t[0], "open") && n >= 2) { resolve(t[1], path, 1040); frame_open_file(path); }
    else if (!strcmp(t[0], "wait-idle")) {
        st.waiting = 1;
        st.wait_since = app_ms();
        st.wait_limit = n >= 2 ? atof(t[1]) : 30000.0;
    }
    else if (!strcmp(t[0], "sleep") && n >= 2) { st.sleeping = 1; st.sleep_until = app_ms() + atof(t[1]); }
    else if (!strcmp(t[0], "wait-settled")) { st.wait_settled = 1; st.wait_until = app_ms() + (n >= 2 ? atof(t[1]) : 5000.0); }
    else if (!strcmp(t[0], "goto") && n >= 2) canvas_goto_page(atoi(t[1]));
    else if (!strcmp(t[0], "zoom") && n >= 2) {
        if (!strcmp(t[1], "fit-width")) canvas_set_zoom(ZM_FIT_WIDTH, 0, 0, 0, 0);
        else if (!strcmp(t[1], "fit-page")) canvas_set_zoom(ZM_FIT_PAGE, 0, 0, 0, 0);
        else canvas_set_zoom(ZM_FIXED, (float)atof(t[1]), 0, 0, 0);
    }
    else if (!strcmp(t[0], "dpi") && n >= 2) {
        RECT r;
        int d = atoi(t[1]), cur = frame_dpi();
        GetWindowRect(frame_hwnd(), &r);
        r.right = r.left + MulDiv(r.right - r.left, d, cur);
        r.bottom = r.top + MulDiv(r.bottom - r.top, d, cur);
        send_timed(frame_hwnd(), WM_DPICHANGED, MAKEWPARAM(d, d), (LPARAM)&r);
    }
    else if (!strcmp(t[0], "key") && n >= 2) send_key(t[1]);
    else if (!strcmp(t[0], "wheel") && n >= 2) {
        int keys = 0, has_pt = 0, x = 0, y = 0, i;
        for (i = 2; i < n; i++) {
            if (!strcmp(t[i], "ctrl")) keys |= MK_CONTROL;
            else if (!strcmp(t[i], "shift")) keys |= MK_SHIFT;
            else if (i + 1 < n) { has_pt = 1; x = atoi(t[i]); y = atoi(t[i + 1]); i++; }
        }
        send_wheel(atoi(t[1]), keys, has_pt, x, y);
    }
    else if (!strcmp(t[0], "scrollrun") && n >= 3) do_scrollrun(atoi(t[1]) > 0 ? atoi(t[1]) : 1, atoi(t[2]), n >= 4 ? atof(t[3]) : 16.0);
    else if (!strcmp(t[0], "shot") && n >= 2) do_shot(t[1]);
    else if (!strcmp(t[0], "dump-state") && n >= 2) do_dump(t[1]);
    else if (!strcmp(t[0], "dt-fault") && n >= 2) dt_test_fault(atoi(t[1]));                      /* 1.0.3: the next job of this kind (docthread.c, J_*) meets an engine error that nothing catches */
    else if (!strcmp(t[0], "dt-hold") && n >= 2) dt_job(hold_job, (void *)(INT_PTR)atoi(t[1]));
    else if (!strcmp(t[0], "quit")) finish();
    else if (!strcmp(t[0], "open-private") && n >= 2) { resolve(t[1], path, 1040); frame_open_file_ex(path, 0, 1); }
    else if (!strcmp(t[0], "hist-flush")) frame_view_flush();
    else if (!strcmp(t[0], "home-click") && n >= 2) {
        int x, y, ok = (n >= 3 && !strcmp(t[2], "star")) ? home_star_point_of(atoi(t[1]), &x, &y) : home_point_of(atoi(t[1]), &x, &y);
        if (!ok) fail("no home row %s", t[1]); else send_click(home_hwnd(), x, y, 1);
    }
    else if (!strcmp(t[0], "home-button") && n >= 2) {
        int x, y, which = !strcmp(t[1], "open") ? 0 : !strcmp(t[1], "import") ? 1 : !strcmp(t[1], "folders") ? 3 : 2;
        home_button_point(which, &x, &y);
        send_click(home_hwnd(), x, y, 1);
    }
    else if (!strcmp(t[0], "locate-pick") && n >= 2) { resolve(t[1], path, 1040); home_locate_done(path); }
    else if (!strcmp(t[0], "import-file") && n >= 2) { char *u; resolve(t[1], path, 1040); u = app_w_to_utf8(path); if (u) home_import_file(u); free(u); }
    else if (!strcmp(t[0], "hist-bulk") && n >= 3) hist_test_bulk(atoi(t[1]), t[2]);
    else if (!strcmp(t[0], "settings-set") && n >= 3) {                     /* a thread that reads or writes the file right now is waited for: the script goes on with the setting in place */
        double t0 = app_ms();
        int rc;
        while ((rc = settings_set(t[1], t[2])) != 0 && app_ms() - t0 < 3000) Sleep(20);
        if (rc != 0) fail("settings_set %s failed", t[1]);
        bridge_sumatra_reset();
    }
    else if (!strcmp(t[0], "assert-menu-has") && n >= 3) { int id = cmd_by_name(t[1]); if (!id || cmd_menu_has(id) != atoi(t[2])) fail("command %s is %s its menu, want %s", t[1], id && cmd_menu_has(id) ? "in" : "not in", atoi(t[2]) ? "in it" : "out of it"); }
    else if (!strcmp(t[0], "settings-put-async") && n >= 3) settings_put_async(t[1], t[2]);
    else if (!strcmp(t[0], "settings-try") && n >= 3) { double t0 = app_ms(); int rc = settings_set(t[1], t[2]); settings_try_note(rc, app_ms() - t0); }
    else if (!strcmp(t[0], "hist-session") && n >= 3) hist_session_set(t[1], atoi(t[2]));
    else if (!strcmp(t[0], "read-fail") && n >= 2) {              /* WP-4.8 (C153): history | session | settings | off: that file opens but its read fails (a ReadFile error); nothing may be written over it */
        unsigned m = !strcmp(t[1], "history") ? 1 : !strcmp(t[1], "session") ? 2 : !strcmp(t[1], "settings") ? 4 : 0;
        if (m == 0 && strcmp(t[1], "off")) fail("read-fail takes history, session, settings or off"); else hist_test_read_fail(m);
    }
    else if (!strcmp(t[0], "io-selftest")) { char e[400] = ""; if (hist_io_selftest(e, sizeof e)) fail("%s", e); }
    else if (!strcmp(t[0], "wait-hist") && n >= 4) {
        if (hist_stat(t[1]) < 0) fail("wait-hist: no counter %s", t[1]);
        else {
            char what[100];
            snprintf(g_wh_name, sizeof g_wh_name, "%s", t[1]);
            g_wh_n = t[2][0] == '+' ? hist_stat(t[1]) + atoi(t[2] + 1) : atoi(t[2]);          /* +k: k more than now */
            snprintf(what, sizeof what, "%s >= %d", t[1], g_wh_n);
            st_wait_for(wh_pred, atof(t[3]), what);
        }
    }
    else if (!strcmp(t[0], "wait-file") && n >= 3) { st_resolve(t[1], st.wait_file, 520); st.wait_until = app_ms() + atof(t[2]); }     /* WP-2.4: "@out/x" is understood, as in save-as */
    else if (!strcmp(t[0], "touch-file") && n >= 2) {                    /* WP-2.4: the script's half of a two-process hand-shake: an empty file the other process waits for */
        wchar_t p[520];
        HANDLE h;
        st_resolve(t[1], p, 520);
        h = CreateFileW(p, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h == INVALID_HANDLE_VALUE) fail("touch-file %s failed (error %lu)", t[1], GetLastError()); else CloseHandle(h);
    }
    else if (!strcmp(t[0], "append-file") && n >= 3) {                  /* WP-4.8 (C150): another program appends text to a file (the document that is open here, say): size and last-write time change */
        wchar_t p[520];
        HANDLE h;
        DWORD done = 0;
        st_resolve(t[1], p, 520);
        h = CreateFileW(p, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h == INVALID_HANDLE_VALUE || !WriteFile(h, t[2], (DWORD)strlen(t[2]), &done, NULL)) fail("append-file %s failed (error %lu)", t[1], GetLastError());
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }
    else if (!strcmp(t[0], "wait-forward") && n >= 3) { st.wait_fwd = atoi(t[1]); st.wait_until = app_ms() + atof(t[2]); }
    else if (!strcmp(t[0], "assert-home") && n >= 2) { if ((home_visible() != 0) != (!strcmp(t[1], "shown"))) fail("the home screen is %s, want %s", home_visible() ? "shown" : "hidden", t[1]); }
    else if (!strcmp(t[0], "cmd") && n >= 2) { int id = cmd_by_name(t[1]); if (!id) fail("unknown command %s", t[1]); else cmd_run(id); }
    else if (!strcmp(t[0], "assert-cmd") && n >= 3) { int id = cmd_by_name(t[1]); if (!id || cmd_enabled(id) != atoi(t[2])) fail("command %s enabled is %d, want %s", t[1], id ? cmd_enabled(id) : -1, t[2]); }
    else if (!strcmp(t[0], "type") && n >= 2) send_text(t[1]);
    else if (!strcmp(t[0], "click") && n >= 3) send_click(canvas_hwnd(), atoi(t[1]), atoi(t[2]), n >= 4 ? atoi(t[3]) : 1);
    else if (!strcmp(t[0], "click-pt") && n >= 4) {
        int x, y;
        if (!pt_to_client(atoi(t[1]), atof(t[2]), atof(t[3]), &x, &y)) fail("page %s is not laid out", t[1]);
        else send_click(canvas_hwnd(), x, y, n >= 5 ? atoi(t[4]) : 1);
    }
    else if (!strcmp(t[0], "drag-pt") && n >= 6) {
        int x0, y0, x1, y1;
        if (!pt_to_client(atoi(t[1]), atof(t[2]), atof(t[3]), &x0, &y0) || !pt_to_client(atoi(t[1]), atof(t[4]), atof(t[5]), &x1, &y1)) fail("page %s is not laid out", t[1]);
        else send_drag(x0, y0, x1, y1);
    }
    else if (!strcmp(t[0], "drag-hold") && n >= 6) {                         /* WP-2.7: a drag that stops with the button still down: the glyph boxes of the rectangle can be looked at */
        int x0, y0, x1, y1, i;
        if (!pt_to_client(atoi(t[1]), atof(t[2]), atof(t[3]), &x0, &y0) || !pt_to_client(atoi(t[1]), atof(t[4]), atof(t[5]), &x1, &y1)) fail("page %s is not laid out", t[1]);
        else {
            HWND c = canvas_hwnd();
            send_timed(c, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM((short)x0, (short)y0));
            for (i = 1; i <= 6; i++) send_timed(c, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM((short)(x0 + (x1 - x0) * i / 6), (short)(y0 + (y1 - y0) * i / 6)));
        }
    }
    else if (!strcmp(t[0], "drag-release") && n >= 4) {
        int x, y;
        if (!pt_to_client(atoi(t[1]), atof(t[2]), atof(t[3]), &x, &y)) fail("page %s is not laid out", t[1]);
        else send_timed(canvas_hwnd(), WM_LBUTTONUP, 0, MAKELPARAM((short)x, (short)y));
    }
    else if (!strcmp(t[0], "click-minibar") && n >= 2) {
        int x, y;
        if (!sel_bar_point(atoi(t[1]), &x, &y)) fail("the selection bar is not shown");
        else send_click(canvas_hwnd(), x, y, 1);
    }
    else if (!strcmp(t[0], "sidebar-wheel") && n >= 2) SendMessageW(sidebar_hwnd(), WM_MOUSEWHEEL, MAKEWPARAM(0, (WORD)(short)atoi(t[1])), 0);
    else if (!strcmp(t[0], "thumb-click") && n >= 2) {
        int x, y;
        if (!sidebar_point_of(atoi(t[1]) - 1, &x, &y)) fail("no thumbnail row %s", t[1]);
        else send_click(sidebar_hwnd(), x, y, 1);
    }
    else if (!strcmp(t[0], "thumb-rclick") && n >= 2) {
        int x, y;
        if (!sidebar_point_of(atoi(t[1]) - 1, &x, &y)) fail("no thumbnail row %s", t[1]);
        else { POINT p = {x, y}; ClientToScreen(sidebar_hwnd(), &p); send_timed(sidebar_hwnd(), WM_CONTEXTMENU, (WPARAM)sidebar_hwnd(), MAKELPARAM((short)p.x, (short)p.y)); }
    }
    else if (!strcmp(t[0], "outline-click") && n >= 2) {
        int x, y;
        if (!sidebar_point_of(atoi(t[1]) - 1, &x, &y)) fail("no bookmark row %s", t[1]);
        else send_click(sidebar_hwnd(), x, y, 1);
    }
    else if (!strcmp(t[0], "ime") && n >= 2) {                        /* the Korean IME: the box holds the text, its last character is still being composed */
        HWND e = find_edit();
        wchar_t *w = app_utf8_to_w(t[1]);
        if (w) { ui_edit_test_compose(e, w[0] ? 1 : 0); SetWindowTextW(e, w); }
        free(w);
    }
    else if (!strcmp(t[0], "clear")) { HWND f = app_focus_hwnd(); wchar_t cls[16] = L""; if (f) GetClassNameW(f, cls, 16); if (!wcscmp(cls, L"Edit")) SetWindowTextW(f, L""); else fail("the focus is not in a text box"); }
    else if (!strcmp(t[0], "find") && n >= 2) { wchar_t *w = app_utf8_to_w(t[1]); if (w) find_text(w); free(w); }      /* the whole text at once, as a paste */
    else if (!strcmp(t[0], "ime-end")) { ui_edit_test_compose(find_edit(), 0); find_text_changed(); }
    else if (!strcmp(t[0], "assert-selection") && n >= 2) {
        char *u = app_w_to_utf8(sel_text());
        if (!u || strcmp(u, t[1])) fail("the selection is \"%s\", want \"%s\"", u ? u : "", t[1]);
        free(u);
    }
    else if (!strcmp(t[0], "assert-clipboard") && n >= 2) {
        char *u = app_w_to_utf8(app_clip_test());
        if (!u || strcmp(u, t[1])) fail("the clipboard holds \"%s\", want \"%s\"", u ? u : "", t[1]);
        free(u);
    }
    else if (!strcmp(t[0], "assert-notice") && n >= 2) {
        wchar_t left[512], right[512];
        frame_status_texts(left, right, 512);
        if (!contains(left, t[1])) { char *u = app_w_to_utf8(left); fail("the notice is \"%s\", want it to contain \"%s\"", u, t[1]); free(u); }
    }
    else if (!strcmp(t[0], "assert-edit") && n >= 3) {
        wchar_t w[260];
        GetWindowTextW(box_of(t[1]), w, 260);
        if (!contains(w, t[2])) { char *u = app_w_to_utf8(w); fail("the %s box holds \"%s\", want it to contain \"%s\"", t[1], u, t[2]); free(u); }
    }
    else if (!strcmp(t[0], "assert-find-count") || !strcmp(t[0], "assert-find-current") || !strcmp(t[0], "assert-find-needle")) {
        mk_json_out j;
        const char *key = !strcmp(t[0], "assert-find-count") ? "\"hits\":" : !strcmp(t[0], "assert-find-current") ? "\"current\":" : "\"needle\":\"";
        const char *at;
        int want_num = n >= 2 ? atoi(t[1]) : 0, ok = 0;
        mk_json_init(&j);
        find_dump(&j);
        at = strstr(mk_json_cstr(&j), key);
        if (at && key[strlen(key) - 1] == '"') {                       /* the needle: compare the JSON text, which is the UTF-8 itself */
            const char *want = n >= 2 ? t[1] : "";
            at += strlen(key);
            ok = !strncmp(at, want, strlen(want)) && at[strlen(want)] == '"';
        } else if (at) ok = atoi(at + strlen(key)) == want_num;
        if (!ok) fail("%s: the find state is %.120s, want %s", t[0], at ? at : "(missing)", n >= 2 ? t[1] : "");
        mk_json_free(&j);
    }

    else if (!strncmp(t[0], "org-", 4)) org_selftest(t, n);                              /* WP-1.19: the organiser window (organiser.c) */
    else if (!strcmp(t[0], "assert-pages") && n >= 2) { if (canvas_pages() != atoi(t[1])) fail("pages is %d, want %s", canvas_pages(), t[1]); }
    else if (!strcmp(t[0], "assert-page") && n >= 2) { if (canvas_page() != atoi(t[1])) fail("current page is %d, want %s", canvas_page(), t[1]); }
    else if (!strcmp(t[0], "assert-zoom-mode") && n >= 2) {
        int m = canvas_zoom_mode();
        const char *have = m == ZM_FIT_WIDTH ? "fit-width" : m == ZM_FIT_PAGE ? "fit-page" : "fixed";
        if (strcmp(have, t[1])) fail("zoom mode is %s, want %s", have, t[1]);
    }
    else if (!strcmp(t[0], "assert-zoom") && n >= 2) {
        double tol = n >= 3 ? atof(t[2]) : 1.0;
        if (fabs((double)canvas_zoom_pct() - atof(t[1])) > tol) fail("zoom is %.2f %%, want %s", canvas_zoom_pct(), t[1]);
    }
    else if (!strcmp(t[0], "assert-status") && n >= 3) {
        wchar_t left[512], right[512], all[1100];
        frame_status_texts(left, right, 512);
        _snwprintf(all, 1100, L"%ls | %ls", left, right);
        if (!contains(all, t[2])) { char *u = app_w_to_utf8(all); fail("status is \"%s\", want it to contain \"%s\"", u, t[2]); free(u); }
    }
    else if (!strcmp(t[0], "assert-title") && n >= 3) {
        wchar_t title[300];
        GetWindowTextW(frame_hwnd(), title, 300);
        if (!contains(title, t[2])) { char *u = app_w_to_utf8(title); fail("title is \"%s\", want it to contain \"%s\"", u, t[2]); free(u); }
    }
    else if (!strcmp(t[0], "assert-josa") && n >= 4) {                       /* WP-2.7 (C30): assert-josa "5개" "을/를" "를" */
        wchar_t *word = app_utf8_to_w(t[1]), *pair = app_utf8_to_w(t[2]), *want = app_utf8_to_w(t[3]);
        const wchar_t *got = word && pair ? ui_josa(word, pair) : L"";
        if (!want || wcscmp(got, want)) { char *g = app_w_to_utf8(got); fail("the particle of \"%s\" is \"%s\", want \"%s\"", t[1], g ? g : "", t[3]); free(g); }
        free(word); free(pair); free(want);
    }
    else if (!strcmp(t[0], "assert-lint-selftest")) { char err[400] = ""; if (ui_lint_selftest(err, sizeof err) != 0) fail("%s", err); }      /* WP-2.9c (C81): the text-scale look finds what it must */
    else if (!strcmp(t[0], "assert-stalls") && n >= 2) {
        mk_json_out j;
        const char *s;
        int over = 0;
        mk_json_init(&j);
        frame_json_stalls(&j);
        s = strstr(mk_json_cstr(&j), "\"over_50ms_count\":");
        if (s) over = atoi(s + 18);
        if (over > atoi(t[1])) fail("%d UI-thread handlers took more than 50 ms (allowed %s)", over, t[1]);
        mk_json_free(&j);
    }
    else if (!strcmp(t[0], "assert-complete")) { int m = canvas_missing_visible(); if (m) fail("%d visible tiles have no bitmap", m); }
    else if (!strcmp(t[0], "assert-page-at-least") && n >= 2) { if (canvas_page() < atoi(t[1])) fail("current page is %d, want at least %s", canvas_page(), t[1]); }
    else if (!strcmp(t[0], "assert-error-shown")) { if (canvas_state() != 3) fail("no error is shown (state %d)", canvas_state()); }
    else {
        char e[200] = "";
        int r = annot_selftest(t, n, e, sizeof e);                         /* WP-1.18 */
        if (r == 0) r = dlg_selftest(t, n, e, sizeof e);                   /* WP-1.20: dialogs, Save As, errors, settings, backups */
        if (r == 0) r = red_selftest(t, n, e, sizeof e);                   /* WP-1.16: the review panel, marks, the confirmation, the result dialog */
        if (r == 0) r = rec_selftest(t, n, e, sizeof e);                   /* WP-2.8: the recovery snapshot: rec-wait-written, rec-kill, assert-rec */
        if (r == 0) r = bridge_selftest(t, n, e, sizeof e);                /* WP-4.1: the SumatraPDF bridge, the print hand-off and the About box */
        if (r == 0) r = sw_selftest(t, n, e, sizeof e);                    /* 1.2: the folder search: fs-* */
        if (r == 0) fail("unknown command or missing argument"); else if (r < 0) fail("%s", e);
    }
}

void st_wait_for(int (*pred)(void), double ms, const char *what)
{
    st.wait_pred = pred;
    st.wait_until = app_ms() + ms;
    snprintf(st.wait_what, sizeof st.wait_what, "%s", what ? what : "a condition");
}

int st_step(void)
{
    if (!st.active) return 0;
    if (st.done) return 1;
    if (st.waiting) {
        if (is_idle()) st.waiting = 0;
        else if (app_ms() - st.wait_since > st.wait_limit) { fail("wait-idle timed out after %.0f ms (busy %d, pending %ld, dirty %d)", st.wait_limit, dt_busy(), dt_pending_results(), canvas_dirty()); st.waiting = 0; }
        return 0;
    }
    if (st.sleeping) { if (app_ms() >= st.sleep_until) st.sleeping = 0; return 0; }
    if (st.wait_file[0]) {                                                  /* a file another process writes appears (the sync point of the two-process tests) */
        if (GetFileAttributesW(st.wait_file) != INVALID_FILE_ATTRIBUTES) st.wait_file[0] = 0;
        else if (app_ms() > st.wait_until) { fail("wait-file timed out"); st.wait_file[0] = 0; }
        return 0;
    }
    if (st.wait_settled) {                                                  /* the repaint after DWM's first present (frame.c) */
        if (frame_settle_state() == 2) st.wait_settled = 0;
        else if (app_ms() > st.wait_until) { fail("wait-settled timed out (state %d)", frame_settle_state()); st.wait_settled = 0; }
        return 0;
    }
    if (st.wait_pred) {                                                     /* WP-2.8: a condition of the shell (the recovery snapshot written, the question open) */
        if (st.wait_pred()) st.wait_pred = NULL;
        else if (app_ms() > st.wait_until) { fail("timed out waiting for %s", st.wait_what); st.wait_pred = NULL; }
        return 0;
    }
    if (st.wait_fwd) {                                                      /* another Meok asked for the file this window shows */
        if (inst_forwards() >= st.wait_fwd) st.wait_fwd = 0;
        else if (app_ms() > st.wait_until) { fail("wait-forward timed out (%d received)", inst_forwards()); st.wait_fwd = 0; }
        return 0;
    }
    if (st.pc >= st.n) { finish(); return 1; }
    {
        char copy[400];
        snprintf(copy, sizeof copy, "%s", st.line[st.pc]);
        st.pc++;
        run_command(copy);
    }
    return st.done;
}
