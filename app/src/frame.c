/* frame.c: the main window (design 6.2): the menu bar (6.4, native, built from the command table), a thin custom-drawn toolbar with
 * the page box and the search box, the sidebar, the page canvas, the palette over them, a status bar. Also the process entry of the
 * shell (mk_app_main_utf8), the message loop with the stall clock (B17), DPI handling (per-monitor v2, WM_DPICHANGED), the focus and
 * clipboard helpers that the self-test replaces (it must never take the keyboard or touch the clipboard of the desktop it runs on),
 * and the bench timeline (`--bench-log`, design 3.3 rule 4).
 *
 * Every command goes through cmd_run() (commands.c); the toolbar is an array of items built in toolbar_build(); the task groups of
 * 6.2 that later packages own (가림, 글자, 주석, 쪽 정리, 도장) are added there. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "search_win.h"
#include "annot_ui.h"
#include "red_ui.h"
#include "textedit_ui.h"
#include "history.h"
#include "dialogs.h"
#include "recovery.h"

#include <dwmapi.h>
#include <psapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <commdlg.h>
#include <imm.h>

#define FRAME_CLASS L"MEOK_FRAME"
#define MAX_ITEMS 24
#define MAX_STALLS 32
#define MAX_PAINT 8192
#define MAX_B7 64
#define T_HIST 77                    /* the debounce timer of the view-state write (design 4.8: 5 s) */

enum { K_BTN, K_LABEL, K_SEP, K_EDIT };
typedef struct { int kind, cmd, enabled, pressed; wchar_t text[48]; RECT r; HWND edit; } Item;

static struct {
    HWND     hwnd;
    int      dpi, tb_h, sb_h;
    HFONT    font;
    HMENU    menu;
    HWND     focus, page_edit, find_edit;
    int      show_tb, show_menu, full, full_menu;
    RECT     full_rc;
    LONG_PTR full_style;
    RECT     edit_rc[2];
    int      edit_h;
    Item     it[MAX_ITEMS];
    int      nit, hot, down;
    wchar_t  left[512];
    int      slow_page;                     /* 1.1: the page (from 1) that was on the screen when the status bar said US_PAGE_SLOW; 0: it does not say it */
    wchar_t  path[1040];
    char     hpath[1040];                  /* the open document's absolute path as history.tsv stores it (UTF-8) */
    int      testmode;                      /* --selftest-ui was asked for: from the first line of start-up the shell never takes the keyboard */
    int      restore_page;
    int      zoom_only;                     /* an explicit page (--page, SumatraPDF) was given: only the zoom comes from history; the value is that page */
    int      handed;                       /* 1.0.3: the file that was to be opened went to another Meok, and this one ends */
    int      private_doc, start_private, from_sumatra, is_reload, restore_wait, prev_count, hv_dirty, hv_page, hist_started;
    int      ending;                        /* 1.0.1: the session ends (WM_ENDSESSION): what the next start needs stays on the disk */
    int      recovering, hand_tried;        /* 1.0.3: the document that is being opened comes from its recovery file; its hand-over to a new Meok was tried */
    int      recover_next, keep_rec_once;   /* WP-2.8: the next open is from the recovery file of the document; the next open keeps the recovery file */
    char     rec_fail_code[48], rec_fail_msg[260];   /* WP-2.8: a recovery that failed: told after the file has been opened as it is on disk */
    char     hv_zoom[16];
    float    hv_scroll;
    unsigned serial;
    int      repaired, background, ghost, tracking;
    dt_docinfo info;                       /* WP-2.7: what the doc thread read after the first paint (signatures, fonts) */
    int      info_ok, safety_told, info_asked, safety_off;
    int      denied, owner;                 /* WP-2.9 (D4): from the open (the permission bits that are forbidden), and owner after the owner password was accepted */
    /* start-up options */
    int      cw_req, ch_req, has_pos, px, py;
    int      zmode;
    float    zpct;
    int      page0;
    wchar_t  find0[256];                    /* 1.2: what the document is searched for once it is open: it was opened from a hit of the folder search */
    int      starting;                      /* WP-3.3: the start-up is not done (the window is made, the file not yet asked for): the layout leaves the home screen alone until it is */
    unsigned early_serial;                  /* WP-3.3: the open that main() asked the doc thread for before the window existed (0: none); frame_open_file_ex adopts it */
    char     early_path[1040];
    wchar_t *bench_path;
    /* bench timeline (design 3.3 rule 4): app_ms() of each mark, -1 = not reached; origin = ms from process creation to the entry */
    double   bm[BM__COUNT], origin_ms;
    int      b7_pending, nb7;
    double   b7_t0, b7_parsed, b7_pixmap;
    struct { double parsed, pixmap, blit; } b7[MAX_B7];
    /* B17 and B16 */
    struct { double ms, at; UINT msg; char cls[32]; } stall[MAX_STALLS];
    int      nstall;
    double   max_handler_ms;
    double   dpi_max_ms;                    /* WP-3.3: the longest WM_DPICHANGED handler of this run, and how many there were (the state file says them) */
    int      n_dpi;
    unsigned long n_handlers;
    double   paint_all[MAX_PAINT], paint_ok[MAX_PAINT];
    unsigned long n_paint_all, n_paint_ok;
    /* the repaint after DWM's first present since the first show (first_show_settle) */
    int      settle_state, settle_repainted;  /* 0 not shown yet, 1 waiting for DWM, 2 done; the handler did repaint the canvas */
    double   settle_show_ms, settle_done_ms;
    unsigned long settle_paints, settle_complete;     /* canvas paints after that repaint, and those with every visible tile */
} fr;
/* C105 (WP-3.2): zero-initialised, so the state is in .bss and not 'in the file'; its non-zero start values are set by frame_init_state(), the first thing mk_app_main_utf8 does. */
static void frame_init_state(void) { fr.hot = -1; fr.down = -1; fr.zmode = ZM_FIT_PAGE; fr.zpct = 100.0f; fr.show_tb = 1; fr.show_menu = 1; }

/* ------------------------------------------------------------------ small helpers */

double app_ms(void)
{
    static LARGE_INTEGER freq, base;
    LARGE_INTEGER now;
    if (!freq.QuadPart) { QueryPerformanceFrequency(&freq); QueryPerformanceCounter(&base); }
    QueryPerformanceCounter(&now);
    return (double)(now.QuadPart - base.QuadPart) * 1000.0 / (double)freq.QuadPart;
}

wchar_t *app_utf8_to_w(const char *s)
{
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    wchar_t *w = (wchar_t *)malloc((size_t)(n > 0 ? n : 1) * sizeof(wchar_t));
    if (!w) return NULL;
    if (n <= 0 || !MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n)) w[0] = 0;
    return w;
}

char *app_w_to_utf8(const wchar_t *w)
{
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    char *s = (char *)malloc((size_t)(n > 0 ? n : 1));
    if (!s) return NULL;
    if (n <= 0 || !WideCharToMultiByte(CP_UTF8, 0, w, -1, s, n, NULL, NULL)) s[0] = 0;
    return s;
}

HWND frame_hwnd(void) { return fr.hwnd; }
int frame_dpi(void) { return fr.dpi; }
unsigned frame_doc(void) { return fr.serial; }
int frame_perm_restricted(void) { return fr.denied && !fr.owner; }
int frame_perm_lacks(int need) { return !fr.owner && (fr.denied & need); }
int frame_perm_locked(void) { return frame_perm_restricted() && settings_num("HonorPermissions"); }
void frame_perm_unlocked(unsigned doc) { if (doc == fr.serial) fr.owner = 1; }
HFONT frame_font(void) { return fr.font; }
const wchar_t *frame_path(void) { return fr.path; }
HMENU frame_menu(void) { return fr.menu; }
int frame_toolbar_shown(void) { return fr.show_tb; }
int frame_menubar_shown(void) { return fr.show_menu; }
int frame_fullscreen(void) { return fr.full; }

/* ------------------------------------------------------------------ focus, modifiers and clipboard: what the self-test replaces */

static int g_mods_override = -1;
static wchar_t g_clip_test[4096];

static int quiet_focus(void) { return st_active() || fr.testmode || fr.background; }       /* a test or bench window keeps its own bookkeeping and never calls SetFocus */
void app_set_focus(HWND h) { fr.focus = h; if (!quiet_focus() && h) SetFocus(h); }
HWND app_focus_hwnd(void) { return quiet_focus() ? fr.focus : GetFocus(); }
void app_set_mods_override(int mods) { g_mods_override = mods; }

int app_mods(void)
{
    if (g_mods_override >= 0) return g_mods_override;
    return ((GetKeyState(VK_SHIFT) & 0x8000) ? KM_SHIFT : 0) | ((GetKeyState(VK_CONTROL) & 0x8000) ? KM_CTRL : 0) | ((GetKeyState(VK_MENU) & 0x8000) ? KM_ALT : 0);
}

const wchar_t *app_clip_test(void) { return g_clip_test; }

void app_clip_set(const wchar_t *text)
{
    size_t bytes = (wcslen(text) + 1) * sizeof(wchar_t);
    HGLOBAL g;
    if (st_active()) { _snwprintf(g_clip_test, 4096, L"%ls", text); return; }       /* the self-test never touches the real clipboard */
    if (!OpenClipboard(fr.hwnd)) return;
    EmptyClipboard();
    g = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (g) {
        void *p = GlobalLock(g);
        if (p) { memcpy(p, text, bytes); GlobalUnlock(g); }
        if (!p || !SetClipboardData(CF_UNICODETEXT, g)) GlobalFree(g);
    }
    CloseClipboard();
}

static double ft_ms(FILETIME f) { ULARGE_INTEGER u; u.LowPart = f.dwLowDateTime; u.HighPart = f.dwHighDateTime; return (double)u.QuadPart / 10000.0; }

/* ------------------------------------------------------------------ B17 (stalls), B16 (paint times) */

static int cmp_d(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return (x > y) - (x < y); }
static double nearest_rank(double *v, int n, double p)
{
    int k;
    if (n <= 0) return 0;
    qsort(v, (size_t)n, sizeof *v, cmp_d);
    k = (int)ceil(p * n) - 1;
    return v[k < 0 ? 0 : k >= n ? n - 1 : k];
}

void frame_stall_note(HWND h, UINT msg, double ms)
{
    if (ms > fr.max_handler_ms) fr.max_handler_ms = ms;
    if (ms > 50.0 && fr.nstall < MAX_STALLS) {
        fr.stall[fr.nstall].ms = ms;
        fr.stall[fr.nstall].at = app_ms();
        fr.stall[fr.nstall].msg = msg;
        fr.stall[fr.nstall].cls[0] = 0;
        if (h) GetClassNameA(h, fr.stall[fr.nstall].cls, sizeof fr.stall[0].cls);
        fr.nstall++;
    } else if (ms > 50.0) fr.nstall++;
}

void frame_dispatch(MSG *m)
{
    double t0 = app_ms(), ms;
    DispatchMessageW(m);
    ms = app_ms() - t0;
    fr.n_handlers++;
    if (ms > fr.max_handler_ms || ms > 50.0) frame_stall_note(m->hwnd, m->message, ms);
}

void frame_json_stalls(mk_json_out *j)
{
    int i;
    mk_json_begin_object(j);
    mk_json_knum(j, "threshold_ms", 50.0);
    mk_json_kint(j, "handlers_measured", (long long)fr.n_handlers);
    mk_json_knum(j, "max_handler_ms", fr.max_handler_ms);
    mk_json_kint(j, "over_50ms_count", fr.nstall);
    mk_json_kint(j, "dpi_changed_count", fr.n_dpi);
    mk_json_knum(j, "dpi_changed_max_ms", fr.dpi_max_ms);
    mk_json_key(j, "over_50ms");
    mk_json_begin_array(j);
    for (i = 0; i < fr.nstall && i < MAX_STALLS; i++) {
        mk_json_begin_object(j);
        mk_json_knum(j, "ms", fr.stall[i].ms);
        mk_json_knum(j, "at_ms", fr.stall[i].at);
        mk_json_kint(j, "message", fr.stall[i].msg);
        mk_json_kstr(j, "window_class", fr.stall[i].cls);
        mk_json_end_object(j);
    }
    mk_json_end_array(j);
    mk_json_end_object(j);
}

void frame_paint_note(double ms, int complete)
{
    fr.paint_all[fr.n_paint_all++ % MAX_PAINT] = ms;
    if (complete) fr.paint_ok[fr.n_paint_ok++ % MAX_PAINT] = ms;
    if (fr.settle_state == 2) { fr.settle_paints++; if (complete) fr.settle_complete++; }
}

/* ------------------------------------------------------------------ the first show: paint again once DWM has presented */

/* Measured on the bench PC (locked console, 2026-12-19): when another process starts reading a window's DC at the moment the window
 * is first shown (meok-bench polls from the instant the window is visible), that first read blocks for 60 to 150 ms and leaves the
 * window showing stale video memory: what the window painted meanwhile is lost, and Windows sends no WM_PAINT. A read that starts
 * 0.1 s after the show is fast and sees the page. Meok paints its whole first frame 5 to 30 ms after ShowWindow and then nothing until
 * an event, so the window stayed blank (SumatraPDF paints its page about 0.5 s after its window appears and was never hit; with a
 * history entry, the view restore repainted Meok late enough). So once DWM has presented after the first show (DwmFlush returns:
 * about one frame on a composed desktop, 0.3 to 0.5 s on the locked console), the whole window is painted again, once. The wait is
 * on a short-lived thread: the UI thread never blocks, and the paints for input (WP-1.13 deviation 5) are unchanged. */
static DWORD WINAPI settle_main(void *frame)
{
    DwmFlush();                                               /* an error (no composition) only means: repaint now */
    PostMessageW((HWND)frame, WM_MK_SETTLED, 0, 0);
    return 0;
}

static void on_settled(void)
{
    unsigned long before = fr.n_paint_all;
    if (fr.settle_state == 2) return;
    fr.settle_state = 2;
    fr.settle_done_ms = app_ms();
    RedrawWindow(fr.hwnd, NULL, NULL, RDW_INVALIDATE | RDW_FRAME | RDW_ALLCHILDREN);      /* the bars, the panels, the menu bar */
    canvas_invalidate();                                      /* the canvas at once; off-screen (self-test) through canvas_present */
    fr.settle_repainted = fr.n_paint_all != before || canvas_dirty();
}

static void first_show_settle(void)
{
    HANDLE t;
    fr.settle_state = 1;
    fr.settle_show_ms = app_ms();
    t = CreateThread(NULL, 0, settle_main, fr.hwnd, 0, NULL);
    if (t) CloseHandle(t); else on_settled();
}

int frame_settle_state(void) { return fr.settle_state; }

void frame_paint_stats_json(mk_json_out *j)
{
    static double tmp[MAX_PAINT];
    int n;
    mk_json_begin_object(j);
    n = (int)(fr.n_paint_all < MAX_PAINT ? fr.n_paint_all : MAX_PAINT);
    memcpy(tmp, fr.paint_all, (size_t)n * sizeof(double));
    mk_json_kint(j, "paints", (long long)fr.n_paint_all);
    mk_json_knum(j, "all_p50_ms", nearest_rank(tmp, n, 0.5));
    mk_json_knum(j, "all_p95_ms", nearest_rank(tmp, n, 0.95));
    mk_json_knum(j, "all_max_ms", n ? tmp[n - 1] : 0.0);
    n = (int)(fr.n_paint_ok < MAX_PAINT ? fr.n_paint_ok : MAX_PAINT);
    memcpy(tmp, fr.paint_ok, (size_t)n * sizeof(double));
    mk_json_kint(j, "cached_paints", (long long)fr.n_paint_ok);
    mk_json_knum(j, "cached_p50_ms", nearest_rank(tmp, n, 0.5));
    mk_json_knum(j, "cached_p95_ms", nearest_rank(tmp, n, 0.95));
    mk_json_knum(j, "cached_max_ms", n ? tmp[n - 1] : 0.0);
    mk_json_end_object(j);
}

/* ------------------------------------------------------------------ bench timeline (design 3.3 rule 4) and B7 */

static double since_creation_now(void)
{
    FILETIME c, e, k, u, now;
    if (!GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u)) return 0;
    GetSystemTimePreciseAsFileTime(&now);
    return (ft_ms(now) - ft_ms(c));
}

/* WP-3.3: the finer marks of the launch (frame_mark, MARK_ONCE): name and app_ms(), in the order they were taken, from any thread. They are written with the
 * timeline (`marks_ms`, in ms since process creation like the other marks) and shown in the state file; nothing reads them in a normal run. */
#define MAX_MARKS 96
static struct { const char *name; double ms; } g_marks[MAX_MARKS];
static volatile LONG g_nmarks;

void frame_mark(const char *name)
{
    LONG i = InterlockedIncrement(&g_nmarks) - 1;
    if (i < MAX_MARKS) { g_marks[i].ms = app_ms(); g_marks[i].name = name; }
}

static int marks_json(char *out, size_t cap)            /* "name":ms,... as ms since process creation (the entry mark is the origin) */
{
    int n = 0, i, cnt = (int)(g_nmarks < MAX_MARKS ? g_nmarks : MAX_MARKS);
    for (i = 0; i < cnt; i++) {
        if (!g_marks[i].name) continue;
        n += snprintf(out + n, cap - (size_t)n, "%s\"%s\":%.2f", n ? "," : "", g_marks[i].name, fr.origin_ms + (g_marks[i].ms - fr.bm[BM_ENTRY]));
        if ((size_t)n + 80 > cap) break;
    }
    return n;
}

void frame_bench_write(void)
{
    char line[4096];
    HANDLE h;
    DWORD done;
    int n, i;
    if (!fr.bench_path) return;
    n = snprintf(line, sizeof line, "{\"schema\":1,\"pid\":%lu,\"dpi\":%d,\"since_process_creation_ms\":{", GetCurrentProcessId(), fr.dpi);
    for (i = 0; i < BM__COUNT; i++) {
        static const char *const names[] = {"wmain_entry", "window_created", "document_parsed", "first_pixmap_ready", "first_blit_done", "home_first_blit"};
        n += snprintf(line + n, sizeof line - (size_t)n, "%s\"%s\":%.2f", i ? "," : "", names[i], fr.bm[i] < 0 ? -1.0 : fr.origin_ms + (fr.bm[i] - fr.bm[BM_ENTRY]));
    }
    n += snprintf(line + n, sizeof line - (size_t)n, "},\"marks_ms\":{");
    n += marks_json(line + n, sizeof line - (size_t)n);
    { long nr; double rms; settings_read_stats(&nr, &rms); n += snprintf(line + n, sizeof line - (size_t)n, "},\"settings_reads\":%ld,\"settings_read_ms\":%.2f}\n", nr, rms); }
    h = CreateFileW(fr.bench_path, FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    WriteFile(h, line, (DWORD)n, &done, NULL);
    CloseHandle(h);
}

static void bench_write_input_latency(void)                  /* one more line in the bench log: how long after a key the window had painted it */
{
    double v[2048];
    char line[300];
    HANDLE h;
    DWORD done;
    int n = canvas_input_latency(v, 2048), len;
    if (!fr.bench_path || n < 1) return;
    qsort(v, (size_t)n, sizeof v[0], cmp_d);
    len = snprintf(line, sizeof line, "{\"schema\":1,\"pid\":%lu,\"key_to_painted_frame_ms\":{\"n\":%d,\"p50\":%.2f,\"p95\":%.2f,\"max\":%.2f}}\n",
                   GetCurrentProcessId(), n, v[(n + 1) / 2 - 1], v[(int)ceil(0.95 * n) - 1], v[n - 1]);
    h = CreateFileW(fr.bench_path, FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    WriteFile(h, line, (DWORD)len, &done, NULL);
    CloseHandle(h);
}

void frame_bench_mark(int what)
{
    double now = app_ms();
    if (what < 0 || what >= BM__COUNT) return;
    if (fr.bm[what] < 0) {
        fr.bm[what] = now;
        if (what == BM_ENTRY) fr.origin_ms = since_creation_now();
        if (what == BM_BLIT || what == BM_HOME) frame_bench_write();
    }
    if (fr.b7_pending) {                                      /* B7: this open request, in a running window */
        if (what == BM_PARSED) fr.b7_parsed = now - fr.b7_t0;
        else if (what == BM_PIXMAP && fr.b7_pixmap < 0) fr.b7_pixmap = now - fr.b7_t0;
        else if (what == BM_BLIT) {
            if (fr.nb7 < MAX_B7) { fr.b7[fr.nb7].parsed = fr.b7_parsed; fr.b7[fr.nb7].pixmap = fr.b7_pixmap; fr.b7[fr.nb7].blit = now - fr.b7_t0; }
            fr.nb7++;
            fr.b7_pending = 0;
        }
    }
}

void frame_open_timeline(double t_request)
{
    fr.b7_pending = 1;
    fr.b7_t0 = t_request;
    fr.b7_parsed = fr.b7_pixmap = -1;
}

/* ------------------------------------------------------------------ toolbar and status bar */

static void make_font(void)
{
    NONCLIENTMETRICSW ncm;
    memset(&ncm, 0, sizeof ncm);
    ncm.cbSize = sizeof ncm;
    if (fr.font) DeleteObject(fr.font);
    if (!SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof ncm, &ncm, 0, (UINT)fr.dpi)) memset(&ncm.lfMessageFont, 0, sizeof ncm.lfMessageFont);
    fr.font = CreateFontIndirectW(&ncm.lfMessageFont);
}

static int text_w(HDC dc, const wchar_t *t)
{
    SIZE sz = {0, 0};
    if (t && t[0]) GetTextExtentPoint32W(dc, t, (int)wcslen(t), &sz);
    return sz.cx;
}

static void add_item(HDC dc, int *x, int kind, int cmd, const wchar_t *text, int enabled, int pressed, int minw)
{
    Item *t;
    int pad = MulDiv(10, fr.dpi, 96), bh = fr.tb_h - 2 * MulDiv(3, fr.dpi, 96), w, tw = text_w(dc, text);
    if (fr.nit >= MAX_ITEMS) return;
    t = &fr.it[fr.nit++];
    memset(t, 0, sizeof *t);
    t->kind = kind; t->cmd = cmd; t->enabled = enabled; t->pressed = pressed;
    _snwprintf(t->text, 48, L"%ls", text ? text : L"");
    w = kind == K_SEP ? MulDiv(12, fr.dpi, 96) : kind == K_EDIT ? minw : kind == K_LABEL ? tw + MulDiv(8, fr.dpi, 96) : tw + 2 * pad;
    if (kind == K_BTN && w < MulDiv(26, fr.dpi, 96)) w = MulDiv(26, fr.dpi, 96);          /* design 6.8: hit target at least 24 px at 100 % */
    if (kind == K_LABEL && w < minw) w = minw;
    t->r.left = *x; t->r.right = *x + w; t->r.top = (fr.tb_h - bh) / 2; t->r.bottom = t->r.top + bh;
    *x += w + MulDiv(2, fr.dpi, 96);
}

static void place_edit(HWND e, const RECT *r, int slot)                  /* inside its frame of 1 px; only when it moved */
{
    RECT want = {r->left + 1, r->top + 1, r->right - 1, r->bottom - 1};
    int pad = (want.bottom - want.top - fr.edit_h) / 2;
    if (!e) return;
    if (fr.edit_h > 0 && pad > 0) { want.top += pad; want.bottom -= pad; }                 /* the text sits in the middle of the box, not at its top */
    if (!fr.show_tb) { ShowWindow(e, SW_HIDE); return; }
    if (!IsWindowVisible(e)) ShowWindow(e, SW_SHOWNA);
    if (!EqualRect(&fr.edit_rc[slot], &want)) {
        fr.edit_rc[slot] = want;
        MoveWindow(e, want.left, want.top, want.right - want.left, want.bottom - want.top, TRUE);
    }
}

/* WP-2.7 (6.1: nothing clipped): the toolbar is built at full width; when the window is narrower than that, the items that can be done without go, one level at a time: the count beside the
 * search box, then the three fit buttons (the keys z, Ctrl+0, Ctrl+1 and Ctrl+2 stay), then the search box shrinks. The page box, the zoom, the search box and the tasks never go. */
static void toolbar_items(HDC dc, int level, int ready, int mode)
{
    wchar_t zm[16], count[64], total[24];
    int x = MulDiv(6, fr.dpi, 96), i;
    fr.nit = 0;
    if (ready) _snwprintf(total, 24, ui_w(US_PAGE_OF), canvas_pages()); else _snwprintf(total, 24, L"/ -");
    _snwprintf(zm, 16, L"%d%%", (int)(canvas_zoom_pct() + 0.5f));
    find_count_text(count, 64);
    add_item(dc, &x, K_BTN, CMD_OPEN, ui_w(US_OPEN), 1, 0, 0);
    add_item(dc, &x, K_BTN, CMD_SAVE, ui_w(US_SAVE), 0, 0, 0);               /* placeholder: saving is WP-1.16 and later */
    add_item(dc, &x, K_SEP, 0, NULL, 0, 0, 0);
    add_item(dc, &x, K_BTN, CMD_PAGE_PREV, L"\u25C0", ready, 0, 0);
    add_item(dc, &x, K_EDIT, CMD_GOTO, L"", 1, 0, MulDiv(50, fr.dpi, 96));        /* the page box (6.2) */
    fr.it[fr.nit - 1].edit = fr.page_edit;
    add_item(dc, &x, K_LABEL, 0, total, 1, 0, text_w(dc, L"/ 9999"));
    add_item(dc, &x, K_BTN, CMD_PAGE_NEXT, L"\u25B6", ready, 0, 0);
    add_item(dc, &x, K_SEP, 0, NULL, 0, 0, 0);
    add_item(dc, &x, K_BTN, CMD_ZOOM_OUT, L"\u2212", ready, 0, 0);
    add_item(dc, &x, K_LABEL, 0, ready ? zm : L"", 1, 0, text_w(dc, L"3200%"));
    add_item(dc, &x, K_BTN, CMD_ZOOM_IN, L"+", ready, 0, 0);
    if (level < 2) {
        add_item(dc, &x, K_SEP, 0, NULL, 0, 0, 0);
        add_item(dc, &x, K_BTN, CMD_FIT_WIDTH, ui_w(US_FIT_WIDTH), ready, ready && mode == ZM_FIT_WIDTH, 0);
        add_item(dc, &x, K_BTN, CMD_FIT_PAGE, ui_w(US_FIT_PAGE), ready, ready && mode == ZM_FIT_PAGE, 0);
        add_item(dc, &x, K_BTN, CMD_ACTUAL, ui_w(US_ACTUAL), ready, ready && mode == ZM_FIXED && (int)(canvas_zoom_pct() + 0.5f) == 100, 0);
    }
    add_item(dc, &x, K_SEP, 0, NULL, 0, 0, 0);
    add_item(dc, &x, K_EDIT, CMD_FIND, L"", 1, 0, MulDiv(level >= 4 ? 70 : level >= 3 ? 110 : 170, fr.dpi, 96));        /* the search box (6.2) */
    fr.it[fr.nit - 1].edit = fr.find_edit;
    if (level < 1) add_item(dc, &x, K_LABEL, 0, count, 1, 0, text_w(dc, L"찾는 중… 9999"));
    add_item(dc, &x, K_SEP, 0, NULL, 0, 0, 0);
    add_item(dc, &x, K_BTN, CMD_PII_SCAN, ui_w(US_MB_REDACT), ready, pii_visible(), 0);               /* WP-1.16: the 가림 group of 6.2 */
    add_item(dc, &x, K_BTN, CMD_EDIT_TEXT, ui_w(CMD_EDIT_TEXT), ready, ready && te_active(), 0);        /* WP-1.17: the 글자 group of 6.2 */
    add_item(dc, &x, K_BTN, CMD_ORGANISER, ui_w(CMD_ORGANISER), ready, 0, 0);                 /* WP-1.19: the 쪽 정리 group of 6.2 */
    for (i = 0; i < fr.nit; i++) if (fr.it[i].kind == K_BTN) fr.it[i].enabled = cmd_enabled(fr.it[i].cmd);
}

static void toolbar_build(void)
{
    HDC dc = GetDC(fr.hwnd);
    HGDIOBJ old;
    RECT cr;
    int ready = canvas_state() == 2, mode = canvas_zoom_mode(), i, level;
    fr.nit = 0;
    if (!dc) return;
    old = SelectObject(dc, fr.font);
    { TEXTMETRICW tm; if (GetTextMetricsW(dc, &tm)) fr.edit_h = tm.tmHeight + MulDiv(4, fr.dpi, 96); }
    GetClientRect(fr.hwnd, &cr);
    for (level = 0; level <= 4; level++) {
        toolbar_items(dc, level, ready, mode);
        if (fr.it[fr.nit - 1].r.right <= cr.right) break;
    }
    place_edit(fr.page_edit, &fr.it[4].r, 0);
    for (i = 0; i < fr.nit; i++) if (fr.it[i].kind == K_EDIT && fr.it[i].edit == fr.find_edit) place_edit(fr.find_edit, &fr.it[i].r, 1);
    SelectObject(dc, old);
    ReleaseDC(fr.hwnd, dc);
}

static void status_texts(wchar_t *left, wchar_t *right, size_t n)
{
    wchar_t dirty[64] = L"";
    if (annot_dirty() && canvas_state() == 2) {                                                          /* design 6.1 item 4: unsaved changes are always visible */
        _snwprintf(dirty, 64, L"\u25CF %ls", ui_w(US_DIRTY));
        if (fr.safety_off) _snwprintf(dirty + wcslen(dirty), 64 - wcslen(dirty), L"  \u00B7  %ls", ui_w(US_SAFE_ITEM));          /* C66: and that no copy of them is kept */
    }
    _snwprintf(left, n, L"%ls%ls%ls", dirty, dirty[0] && fr.left[0] ? L"  \u00B7  " : L"", fr.left);
    if (fr.info_ok && canvas_state() == 2) {         /* WP-2.7: design 6.1 item 4: signatures and substituted fonts stay visible, not only in a notice that the next one replaces */
        wchar_t item[80];
        size_t l = wcslen(left);
        if (fr.info.signed_fields > 0) { _snwprintf(item, 80, L"%ls", ui_w(US_DOC_SIGNED_ITEM)); if (l + wcslen(item) + 8 < n) { _snwprintf(left + l, n - l, L"%ls%ls", l ? L"  \u00B7  " : L"", item); l = wcslen(left); } }
        if (fr.info.subst > 0) { _snwprintf(item, 80, ui_w(US_DOC_FONTS_ITEM), fr.info.subst); if (l + wcslen(item) + 8 < n) _snwprintf(left + l, n - l, L"%ls%ls", l ? L"  \u00B7  " : L"", item); }
    }
    {   /* WP-1.16: the number of pending marks, and the verifier's last word, are always visible (design 6.1 item 4) */
        const wchar_t *rt = canvas_state() == 2 || vd_last_word()[0] ? red_status_text() : L"";
        size_t l = wcslen(left);
        if (rt[0] && l + wcslen(rt) + 8 < n) _snwprintf(left + l, n - l, L"%ls%ls", l ? L"  \u00B7  " : L"", rt);
    }
    right[0] = 0;
    if (canvas_state() == 2) {
        wchar_t pg[96];
        const wchar_t *lab = canvas_label(canvas_page() - 1);
        if (lab) _snwprintf(pg, 96, ui_w(US_PAGES_LABEL), lab, canvas_page(), canvas_pages());
        else _snwprintf(pg, 96, ui_w(US_PAGES), canvas_page(), canvas_pages());
        _snwprintf(right, n, L"%ls  ·  %d%%", pg, (int)(canvas_zoom_pct() + 0.5f));
    }
}

void frame_status_texts(wchar_t *left, wchar_t *right, size_t n) { status_texts(left, right, n); }

static void paint_bars(HDC dc, int w, int h)
{
    RECT r = {0, 0, w, fr.tb_h}, sb = {0, h - fr.sb_h, w, h};
    HBRUSH b1 = CreateSolidBrush(th(TC_BAR)), line = CreateSolidBrush(th(TC_LINE));
    HGDIOBJ old = SelectObject(dc, fr.font);
    int i;
    if (fr.tb_h > 0) { FillRect(dc, &r, b1); r.top = fr.tb_h - 1; FillRect(dc, &r, line); }
    SetBkMode(dc, TRANSPARENT);
    for (i = 0; fr.tb_h > 0 && i < fr.nit; i++) {
        const Item *t = &fr.it[i];
        RECT tr = t->r;
        if (t->kind == K_SEP) {
            RECT s = {t->r.left + (t->r.right - t->r.left) / 2, t->r.top + 3, t->r.left + (t->r.right - t->r.left) / 2 + 1, t->r.bottom - 3};
            FillRect(dc, &s, line);
            continue;
        }
        if (t->kind == K_EDIT) {                              /* the edit box is a child window over this rectangle; this is its frame */
            HBRUSH white = CreateSolidBrush(th(TC_FIELD));
            FillRect(dc, &tr, white);
            FrameRect(dc, &tr, line);
            DeleteObject(white);
            continue;
        } else if (t->kind == K_BTN) {
            COLORREF fill = t->pressed ? th(TC_SEL) : (i == fr.hot && t->enabled) ? th(TC_BAR_HOT) : th(TC_BAR);
            HBRUSH fb = CreateSolidBrush(fill);
            if (i == fr.down && t->enabled) { DeleteObject(fb); fb = CreateSolidBrush(th(TC_BAR_DOWN)); }
            FillRect(dc, &tr, fb);
            DeleteObject(fb);
            SetTextColor(dc, t->enabled ? th(TC_TEXT) : th(TC_TEXT_OFF));
        } else SetTextColor(dc, th(TC_TEXT));
        DrawTextW(dc, t->text, -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }
    FillRect(dc, &sb, b1);
    {
        RECT top = {0, sb.top, w, sb.top + 1}, lt = sb, rt = sb;
        wchar_t left[512], right[512];
        int pad = MulDiv(8, fr.dpi, 96);
        FillRect(dc, &top, line);
        status_texts(left, right, 512);
        SetTextColor(dc, canvas_state() == 3 ? th(TC_ERR) : th(TC_TEXT));
        rt.right -= pad;
        DrawTextW(dc, right, -1, &rt, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        {
            RECT m = rt;
            DrawTextW(dc, right, -1, &m, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_CALCRECT);
            lt.left += pad;
            lt.right = rt.right - (m.right - m.left) - pad;
        }
        DrawTextW(dc, left, -1, &lt, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    }
    SelectObject(dc, old);
    DeleteObject(b1);
    DeleteObject(line);
}

static void layout_children(void)
{
    RECT rc;
    int sw, pw, rw, top, ch;
    frame_mark("layout_begin");
    GetClientRect(fr.hwnd, &rc);
    fr.tb_h = fr.show_tb ? MulDiv(30, fr.dpi, 96) : 0;
    fr.sb_h = MulDiv(22, fr.dpi, 96);
    sw = sidebar_width();
    pw = annot_panel_width();
    rw = pii_width();                                              /* WP-1.16: the review panel sits left of the annotation panel */
    top = fr.tb_h;
    ch = rc.bottom - top - fr.sb_h > 0 ? rc.bottom - top - fr.sb_h : 0;
    sidebar_move(0, top, sw, ch);
    frame_mark("layout_sidebar");
    canvas_move(sw, top, rc.right - sw - pw - rw > 0 ? rc.right - sw - pw - rw : 0, ch);
    frame_mark("layout_canvas");
    pii_move(rc.right - pw - rw, top, rw, ch);
    annot_panel_move(rc.right - pw, top, pw, ch);
    home_move(sw, top, rc.right - sw > 0 ? rc.right - sw : 0, ch);
    frame_mark("layout_panels");
    if (palette_is_open()) palette_layout(rc.right, top);
    toolbar_build();
    frame_mark("layout_toolbar");
    if (!fr.starting) home_sync();                                  /* WP-3.3: while the shell starts, whether the home screen is wanted is not known yet (a file may be about to open): main() decides once */
    frame_mark("layout_home");
    InvalidateRect(fr.hwnd, NULL, FALSE);
}

void frame_relayout(void) { if (fr.hwnd) layout_children(); }

static void view_changed_hook(void);

/* The reason (in the current language) why unsaved changes of this document get no recovery copy, or NULL when they do (C66, design 4.6). A private open is the person's own
 * choice and is not told. */
static const wchar_t *safety_off_reason(void)
{
    int r = rec_off_reason();
    if (r == 1) return ui_w(US_SAFE_REMEMBER);
    if (r == 2) return ui_w(US_SAFE_SNAP);
    if (r < 0) return NULL;                                   /* private, or no profile folder in a test run */
    if (fr.info_ok && fr.info.encrypted) return ui_w(US_SAFE_ENC);
    if (fr.repaired) return ui_w(US_SAFE_REPAIRED);
    if (fr.info_ok && fr.info.big) return ui_w(US_SAFE_BIG);
    return NULL;
}

/* 1.1: "this page takes long to draw" goes when it is no longer so: the page is there, or another one is on the screen. It stayed until something else was said. */
static void slow_over(void)
{
    if (!fr.slow_page || (canvas_state() == 2 && canvas_page() == fr.slow_page && canvas_missing_visible())) return;
    fr.slow_page = 0;
    dt_watch_forget();
    if (!wcscmp(fr.left, ui_w(US_PAGE_SLOW))) frame_notice(L"");
}

void frame_status_changed(void)
{
    RECT rc;
    if (!fr.hwnd) return;
    slow_over();
    if (!fr.safety_told && canvas_state() == 2 && annot_dirty()) {                  /* C66: said once per document, when the first change makes it matter, in the status bar */
        const wchar_t *why = safety_off_reason();
        fr.safety_told = 1;
        if (why) {
            wchar_t t[400];
            size_t l = wcslen(fr.left);
            fr.safety_off = 1;
            _snwprintf(t, 400, ui_w(US_SAFE_OFF), why);
            if (l && l + wcslen(t) + 6 < 512) _snwprintf(fr.left + l, 512 - l, L"  \u00B7  %ls", t);      /* after what the change itself said */
            else _snwprintf(fr.left, 512, L"%ls", t);
        }
    }
    if (!fr.starting) home_sync();                                                 /* WP-3.3: not while the shell starts (main() asks once, when it knows whether a file is being opened) */
    view_changed_hook();
    toolbar_build();
    goto_sync();
    sidebar_page_changed();
    GetClientRect(fr.hwnd, &rc);
    {
        RECT bars[2] = {{0, 0, rc.right, fr.tb_h}, {0, rc.bottom - fr.sb_h, rc.right, rc.bottom}};
        InvalidateRect(fr.hwnd, &bars[0], FALSE);
        InvalidateRect(fr.hwnd, &bars[1], FALSE);
    }
}

void frame_toolbar_changed(void) { frame_status_changed(); }

void frame_notice_add(const wchar_t *text)                                     /* after what the status bar already says, for the notices of one opening */
{
    size_t l = wcslen(fr.left);
    if (!text || !text[0]) return;
    if (l && l + wcslen(text) + 6 < 512) _snwprintf(fr.left + l, 512 - l, L"  \u00B7  %ls", text);
    else _snwprintf(fr.left, 512, L"%ls", text);
    if (fr.hwnd) frame_status_changed();
}

void frame_notice(const wchar_t *text)
{
    _snwprintf(fr.left, 512, L"%ls", text ? text : L"");
    if (fr.hwnd) frame_status_changed();
}

void frame_print(HDC dc, int w, int h)
{
    RECT all = {0, 0, w, h};
    HBRUSH white = CreateSolidBrush(th(TC_BAR));
    HWND c = GetWindow(fr.hwnd, GW_CHILD);
    FillRect(dc, &all, white);
    DeleteObject(white);
    paint_bars(dc, w, h);
    if (c) c = GetWindow(c, GW_HWNDLAST);
    for (; c; c = GetWindow(c, GW_HWNDPREV)) {               /* every visible child, bottom to top, each where it is */
        RECT r;
        int saved;
        if (!IsWindowVisible(c)) continue;
        GetWindowRect(c, &r);
        MapWindowPoints(NULL, fr.hwnd, (POINT *)&r, 2);
        if (r.right <= r.left || r.bottom <= r.top) continue;
        saved = SaveDC(dc);
        IntersectClipRect(dc, r.left, r.top, r.right, r.bottom);
        SetViewportOrgEx(dc, r.left, r.top, NULL);
        SendMessageW(c, WM_PRINT, (WPARAM)dc, PRF_CLIENT | PRF_NONCLIENT | PRF_ERASEBKGND);
        RestoreDC(dc, saved);
    }
}

/* ------------------------------------------------------------------ opening a file; the errors of design 6.9 are errors.c (WP-1.20) */

static void set_title(const wchar_t *path)
{
    wchar_t t[1100];
    const wchar_t *name = path ? wcsrchr(path, L'\\') : NULL;
    if (!path || !path[0]) { SetWindowTextW(fr.hwnd, L"Meok"); return; }
    name = name ? name + 1 : path;
    _snwprintf(t, 1100, L"%ls%ls · Meok", annot_dirty() ? L"* " : L"", name);
    SetWindowTextW(fr.hwnd, t);
}

void frame_title_refresh(void) { if (fr.hwnd && fr.path[0] && canvas_state() == 2) set_title(fr.path); }

/* ---- the view state kept in history.tsv: last page, zoom and scroll (design 4.8, 5.9). Written at open and, debounced, at a change;
 * a restore is applied when the document opens, and again when the first snapshot that includes this open arrives if the user has not
 * moved (the model may have been loaded after the open, or be older than another window's change). */

static void zoom_str(char *out)
{
    int m = canvas_zoom_mode();
    if (m == ZM_FIT_PAGE) strcpy(out, "fit-page");
    else if (m == ZM_FIT_WIDTH) strcpy(out, "fit-width");
    else snprintf(out, 16, "%d", (int)(canvas_zoom_pct() + 0.5f));
}

static int view_now(int *page, char *zoom, float *scroll) { zoom_str(zoom); return canvas_view_pos(page, scroll); }

static void view_remember(void)                                    /* what is on the screen now counts as what history knows */
{
    int pg;
    float sc;
    char z[16];
    if (!view_now(&pg, z, &sc)) return;
    fr.hv_page = pg; fr.hv_scroll = sc; snprintf(fr.hv_zoom, sizeof fr.hv_zoom, "%s", z);
    fr.hv_dirty = 0;
}

static int view_differs(void)
{
    int pg;
    float sc;
    char z[16];
    if (!view_now(&pg, z, &sc)) return 0;
    return pg != fr.hv_page || strcmp(z, fr.hv_zoom) || (sc - fr.hv_scroll > 3.0f || fr.hv_scroll - sc > 3.0f);
}

void frame_view_flush(void)                                        /* now, as the debounce timer would */
{
    int pg;
    float sc;
    char z[16];
    KillTimer(fr.hwnd, T_HIST);
    if (!fr.hv_dirty || fr.private_doc || !fr.hpath[0] || !hist_enabled() || !view_now(&pg, z, &sc)) { fr.hv_dirty = 0; return; }
    hist_view(fr.hpath, pg, z, sc);
    hist_session_set(NULL, pg);
    fr.hv_page = pg; fr.hv_scroll = sc; snprintf(fr.hv_zoom, sizeof fr.hv_zoom, "%s", z);
    fr.hv_dirty = 0;
}

static void view_changed(void)                                     /* the canvas changed: arm the debounce */
{
    if (!hist_enabled() || fr.private_doc || !fr.hpath[0] || canvas_state() != 2) return;
    if (!view_differs()) return;
    fr.hv_dirty = 1;
    SetTimer(fr.hwnd, T_HIST, (UINT)hist_debounce(), NULL);        /* the same id replaces the timer: the write comes `debounce` ms after the last change */
}

static void view_changed_hook(void) { view_changed(); }

static void view_apply(const hist_entry *e, int zoom_only)
{
    if (!strcmp(e->zoom, "fit-page")) canvas_set_zoom(ZM_FIT_PAGE, 0, 0, 0, 0);
    else if (!strcmp(e->zoom, "fit-width")) canvas_set_zoom(ZM_FIT_WIDTH, 0, 0, 0, 0);
    else if (atoi(e->zoom) >= 8) canvas_set_zoom(ZM_FIXED, (float)atoi(e->zoom), 0, 0, 0);
    if (!zoom_only) canvas_view_set(e->page, e->scroll);
}

static void snapshot_arrived(void)
{
    const hist_entry *e;
    int i;
    if (!fr.restore_wait || canvas_state() != 2 || !fr.hpath[0] || (i = hist_find(fr.hpath)) < 0) return;
    e = hist_entry_at(i);
    if (e->count <= fr.prev_count) return;                         /* a snapshot from before this open: wait for the next one */
    fr.restore_wait = 0;
    if (view_differs()) return;                                    /* the user has moved since the open: leave the view alone */
    view_apply(e, fr.zoom_only);
    if (fr.zoom_only) canvas_goto_page(fr.zoom_only);              /* the page that was asked for stays */
    view_remember();
}

int frame_is_repaired(void) { return fr.repaired; }
void frame_open_file(const wchar_t *path) { frame_open_file_ex(path, 0, 0); }
void frame_open_file_page(const wchar_t *path, int page) { frame_open_file_ex(path, page, 0); }
/* 1.0.3: the document of this window once more (read again, its password typed, a recovery, the organiser's save): a file that was opened without history stays so */
void frame_open_again(const wchar_t *path, int page) { frame_open_file_ex(path, page, fr.private_doc); }
int frame_is_private(void) { return fr.private_doc; }
DWORD frame_dialog_flags(void) { return fr.private_doc ? OFN_DONTADDTORECENT : 0; }

int frame_doc_busy(void)
{
    if (!red_busy() && !org_saving()) return 0;
    frame_notice(ui_w(US_DOC_BUSY));
    return 1;
}

static int may_leave(void)                                       /* the document goes: 1 = nothing is lost, or the person said so. A redaction that is under way comes first (1.0.1): it was dropped without a word */
{
    int r = red_confirm_stop();
    return r == 2 || (r == 1 && annot_confirm_discard());
}

static void open_refused(void) { fr.is_reload = fr.keep_rec_once = fr.recover_next = fr.page0 = 0; }      /* 1.0.1: what was meant for this open is not for the next one */

/* 1.1: a note or a line of text that is still open, and a change that the doc thread has not made yet, belong to the document: a save, a close, an open and the exit come after them. The
 * text went with the document without a word, or the file was saved with the old one. What is open goes in, the request is kept, and a timer brings it back when nothing is under way. When the
 * engine refuses the change the request is dropped: the person sees why, and the text is open again. A change that takes longer than GO_MAX_MS is not waited for: a save follows it on the doc
 * thread anyway, and before a close the person is asked (annot_confirm_discard). */
#define GO_MS 15
#define GO_TELL_MS 300
#define GO_MAX_MS 3000

static struct { int what, now, page, priv, page0, is_reload, recover_next, keep_rec_once, told, refused; unsigned serial; double t0, t_told; wchar_t path[1040]; } go;

int frame_waiting(void) { return go.what != GO_NONE; }

static void go_drop(void) { go.what = GO_NONE; KillTimer(fr.hwnd, T_GO); }

int frame_edits_first(int what, const wchar_t *path, int page, int priv)
{
    if (go.now) return 0;                                         /* the request that was kept: now it is done */
    if (go.what == what && (what != GO_CMD || go.page == page) && !wcscmp(go.path, path ? path : L"")) { annot_finish(); if (what == GO_OPEN) open_refused(); return 1; }     /* asked for once more: the time goes on */
    if (go.what) go_drop();                                       /* the last request counts */
    if (canvas_state() != 2 || red_busy() || org_saving()) return 0;       /* nothing is open; or a question of its own comes first */
    go.refused = annot_refused();
    annot_finish();
    if (dlg_holds()) { if (what == GO_OPEN) open_refused(); return 1; }     /* the text needs the owner password, and that question is on the screen now */
    if (!annot_unfinished()) return 0;
    go.what = what; go.page = page; go.priv = priv; go.serial = fr.serial; go.told = 0; go.t0 = go.t_told = app_ms();
    _snwprintf(go.path, 1040, L"%ls", path ? path : L"");
    go.path[1039] = 0;
    go.page0 = fr.page0; go.is_reload = fr.is_reload; go.recover_next = fr.recover_next; go.keep_rec_once = fr.keep_rec_once;
    if (what == GO_OPEN) open_refused();                          /* they wait with it */
    SetTimer(fr.hwnd, T_GO, GO_MS, NULL);
    return 1;
}

static void go_tick(void)
{
    double now = app_ms();
    int what = go.what;
    if (!what) { go_drop(); return; }
    if (go.serial != fr.serial || go.refused != annot_refused() || dlg_holds()) { go_drop(); return; }
    if (annot_unfinished()) {
        if (te_pending() == 2) go.t0 = go.t_told = now;             /* a question is on the screen */
        else if (dt_saving()) go.t0 = now;                         /* the file is being written: that takes as long as it takes */
        if (!go.told && now - go.t_told > GO_TELL_MS) { go.told = 1; frame_notice(ui_w(US_GO_WAIT)); }
        if (now - go.t0 < GO_MAX_MS) return;
    }
    go_drop();
    if (go.told && !wcscmp(fr.left, ui_w(US_GO_WAIT))) frame_notice(L"");
    go.now = 1;
    switch (what) {
    case GO_SAVE: dlg_save_cmd(); break;
    case GO_SAVE_AS: dlg_save_as_ex(go.path[0] ? go.path : NULL, go.page); break;
    case GO_CLOSE: frame_close_doc(); break;
    case GO_QUIT: SendMessageW(fr.hwnd, WM_CLOSE, 0, 0); break;
    case GO_CMD: cmd_run(go.page); break;
    default:
        fr.page0 = go.page0; fr.is_reload = go.is_reload; fr.recover_next = go.recover_next; fr.keep_rec_once = go.keep_rec_once;
        frame_open_file_ex(go.path, go.page, go.priv);
        fr.recover_next = 0;
        break;
    }
    go.now = 0;
}

void frame_open_file_ex(const wchar_t *path, int page, int priv)
{
    char *u;
    if (org_blocks_open(path)) { open_refused(); return; }       /* WP-1.19: unsaved page changes would be thrown away */
    if (fr.path[0] && frame_edits_first(GO_OPEN, path, page, priv)) return;
    if (fr.path[0] && !may_leave()) { open_refused(); return; }  /* unsaved annotations: a person decides */
    if (!fr.is_reload && inst_acquire(path, page)) { frame_notice(ui_w(US_HOME_ALREADY)); open_refused(); return; }    /* open in another window: it was told, and this one stays as it is */
    if (fr.path[0] && !fr.recover_next && !fr.keep_rec_once) rec_doc_gone();     /* WP-2.8: the document of this window is replaced and its changes may go: so does its recovery file */
    u = app_w_to_utf8(path);
    if (!u) return;
    if (fr.hwnd) frame_view_flush();
    fr.private_doc = priv;
    fr.hpath[0] = 0;
    fr.restore_wait = 0;
    if (page > 0) fr.page0 = page;
    fr.serial++;
    _snwprintf(fr.path, 1040, L"%ls", path);
    _snwprintf(fr.left, 512, L"%ls", ui_w(US_OPENING));
    fr.repaired = 0;
    fr.handed = fr.hand_tried = 0;
    fr.recovering = fr.recover_next;
    fr.info_ok = fr.info_asked = fr.safety_told = fr.safety_off = 0;
    fr.denied = fr.owner = 0;
    memset(&fr.info, 0, sizeof fr.info);
    frame_open_timeline(app_ms());
    sel_doc_changed();
    annot_doc_loading();
    red_doc_is(path);
    find_doc_changed();
    sidebar_doc_closed();
    sidebar_doc_loading();                                     /* WP-2.9c (C82): "loading" only while a file is being opened */
    nav_clear();
    canvas_doc_loading(fr.serial);
    fr.keep_rec_once = 0;
    if (fr.recover_next) { fr.recover_next = 0; dt_open_recovered(u, fr.serial, rec_dir()); }       /* WP-2.8 */
    else if (fr.early_serial && fr.early_serial == fr.serial && !strcmp(fr.early_path, u)) { frame_mark("early_open_adopted"); }     /* WP-3.3: the doc thread has been reading this file since before the window */
    else dt_open(u, fr.serial);
    fr.early_serial = 0;
    free(u);
}

void frame_close_doc(void)
{
    if (org_blocks_open(NULL)) return;
    if (frame_edits_first(GO_CLOSE, NULL, 0, 0)) return;
    if (!may_leave()) return;
    rec_doc_gone();                                              /* WP-2.8: a clean close, "don't save" included, leaves no recovery file */
    org_close();
    frame_view_flush();
    if (fr.hpath[0] && !fr.private_doc) hist_session_clear();
    inst_release();
    fr.hpath[0] = 0;
    fr.private_doc = 0;
    fr.restore_wait = 0;
    fr.serial++;
    dt_close(fr.serial);
    sel_doc_changed();
    annot_doc_closed();
    red_doc_is(NULL);
    find_doc_changed();
    sidebar_doc_closed();
    nav_clear();
    canvas_doc_closed();
    fr.path[0] = 0;
    fr.left[0] = 0;
    fr.info_ok = fr.info_asked = fr.safety_told = fr.safety_off = 0;
    fr.denied = fr.owner = 0;
    set_title(NULL);
    frame_status_changed();
}

void frame_reload(void)
{
    wchar_t p[1040];
    if (!fr.path[0]) return;
    _snwprintf(p, 1040, L"%ls", fr.path);
    fr.page0 = canvas_page();
    fr.is_reload = 1;
    frame_open_again(p, 0);
}

/* WP-2.8: the question was answered "recover": the same file again, from its recovery file. It is a reload (history is not touched, the page stays). */
void frame_recover_open(void)
{
    wchar_t p[1040];
    if (!fr.path[0]) return;
    _snwprintf(p, 1040, L"%ls", fr.path);
    fr.page0 = canvas_page();
    fr.is_reload = 1;
    fr.recover_next = 1;
    frame_open_again(p, 0);
    fr.recover_next = 0;                                         /* when the open was refused (a question about unsaved changes cannot arise here, but the page-organiser block can) */
}

/* WP-1.19: a copy of this file was saved by the organiser: open it, at this page */
void frame_reopen(const wchar_t *path, int page1)
{
    wchar_t p[1040];
    _snwprintf(p, 1040, L"%ls", path);
    frame_open_again(p, page1);                                  /* the page asked for wins over the history restore (WP-1.15) */
}

/* 1.0.1: the document of this window was saved under another name, and the session goes on from that file. The window's own path changes first, whatever happens next: Ctrl+S, the
 * organiser and the recovery copy all go by it, and a window that kept the old name would write the saved copy over the original. Then the file is opened as usual; where that has to
 * wait (page changes that nobody has saved yet, the file is open in another window, the person keeps an edit) the window goes on with the session it has, under the new name. */
void frame_saved_as(const wchar_t *path, int page1)
{
    wchar_t p[1040];
    unsigned was = fr.serial;
    int elsewhere;
    _snwprintf(p, 1040, L"%ls", path);
    p[1039] = 0;
    frame_view_flush();                                          /* the last page and zoom of the name that goes */
    rec_doc_gone();
    _snwprintf(fr.path, 1040, L"%ls", p);
    org_path_changed(p);
    elsewhere = inst_acquire(p, page1);
    if (!elsewhere && !(org_is_open() && org_dirty()) && !annot_dirty() && !annot_unfinished()) {      /* 1.1: a change that was made during the save lives in this session */
        frame_open_again(p, page1);
        if (fr.serial != was) return;
    }
    hist_path_utf8(fr.path, fr.hpath, sizeof fr.hpath);
    if (!fr.private_doc && hist_enabled()) { hist_touch(fr.hpath); hist_session_set(fr.hpath, page1); }
    set_title(fr.path);
    rec_doc_opened(fr.path, fr.private_doc, 0);
    if (elsewhere) frame_notice(ui_w(US_HOME_ALREADY));
    frame_status_changed();
}

static void on_docinfo(dt_docinfo *d)                                             /* WP-2.7: the notices of one opening: signed (C27), substituted fonts (C37) */
{
    if (d->doc == fr.serial && canvas_state() == 2) {
        wchar_t t[512];
        fr.info = *d;
        fr.info_ok = d->ok || d->fonts_total > 0;
        if (d->signed_fields > 0) frame_notice_add(ui_w(US_DOC_SIGNED));
        if (frame_perm_locked()) frame_notice_add(ui_w(US_DOC_RESTRICTED));                 /* WP-2.9 (D4): cause, then fix (design 6.9); not when the setting ignores the restriction */
        if (d->subst > 0) {
            wchar_t who[200], nm[200];
            wchar_t *w1 = app_utf8_to_w(d->first_font);
            _snwprintf(nm, 200, L"%ls", w1 ? w1 : L"");
            free(w1);
            if (d->subst > 1) _snwprintf(who, 200, ui_w(US_DOC_FONTS_MORE), nm, d->subst - 1); else _snwprintf(who, 200, L"%ls", nm);
            _snwprintf(t, 512, ui_w(US_DOC_FONTS), d->subst, who);
            frame_notice_add(t);
        }
        frame_status_changed();
    }
    free(d);
}

void frame_doc_painted(void)                                                       /* canvas.c: every visible tile of the document has its bitmap: now the idle work may start */
{
    if (canvas_state() == 2 && !fr.info_asked) { fr.info_asked = 1; dt_docinfo_start(fr.serial); }
}

int frame_info(dt_docinfo *out) { if (!fr.info_ok) return 0; if (out) *out = fr.info; return 1; }

static void on_opened(dt_opened *o)
{
    if (o->doc == fr.serial) {
        frame_bench_mark(BM_PARSED);
        if (!o->ok) org_doc_opened(0, NULL);
        if (o->ok) {
            fr.repaired = o->repaired;
            fr.denied = o->denied; fr.owner = o->owner;                              /* WP-2.9 (D4) */
            mk_set_honour_permissions(settings_num("HonorPermissions"));
            _snwprintf(fr.left, 512, L"%ls", o->repaired ? ui_w(US_WARN_REPAIRED) : L"");
            int explicit = fr.page0 > 0, was_reload = fr.is_reload, i;
            fr.restore_page = fr.page0;
            set_title(fr.path);
            canvas_doc_opened(o);
            sidebar_doc_opened(o->pages);
            annot_doc_opened(o->recovered);
            org_doc_opened(o->pages, fr.path);
            if (fr.page0 > 1) canvas_goto_page(fr.page0);
            fr.page0 = 0;
            hist_path_utf8(fr.path, fr.hpath, sizeof fr.hpath);
            fr.prev_count = -1;
            if (!fr.is_reload && !fr.private_doc && hist_enabled()) {                  /* recorded at open, not at exit: a kill cannot lose it */
                i = hist_find(fr.hpath);
                fr.prev_count = i >= 0 ? hist_entry_at(i)->count : 0;
                hist_touch(fr.hpath);
                hist_session_set(fr.hpath, 1);
            }
            if (fr.private_doc) frame_notice(ui_w(US_HOME_PRIVATE));
            if (o->recovered) frame_notice(ui_w(US_REC_DONE));                           /* WP-2.8: unsaved changes, the original untouched until the person saves */
            if (fr.rec_fail_code[0]) { err_show(fr.rec_fail_code, fr.rec_fail_msg, !strcmp(fr.rec_fail_code, "RECOVERY_RELOAD_FAILED") ? rec_dir() : NULL, ERR_STATUS); fr.rec_fail_code[0] = 0; }   /* a recovery that failed: said once, after the file opened as it is */
            fr.is_reload = 0;
            view_remember();
            rec_doc_opened(fr.path, fr.private_doc, o->recovered);                      /* WP-2.8: the timer, and the question when a recovery file is there */
            fr.zoom_only = explicit && fr.restore_page > 1 ? fr.restore_page : (explicit ? 1 : 0);
            if (hist_enabled() && !was_reload) {                                        /* last page, zoom and scroll (5.9); an explicit page keeps its page but takes the zoom */
                i = hist_find(fr.hpath);
                if (i >= 0) { view_apply(hist_entry_at(i), explicit); if (explicit && fr.restore_page > 1) canvas_goto_page(fr.restore_page); view_remember(); }
                fr.restore_wait = 1;
            }
            if (explicit && !was_reload && !fr.private_doc && hist_enabled()) { fr.hv_page = -1; fr.hv_dirty = 1; frame_view_flush(); }   /* where this window opened is recorded at once */
            if (fr.find0[0]) { find_text_from_search(fr.find0); fr.find0[0] = 0; }          /* the search begins on the page that is shown */
        } else if (o->recovered) {                                /* WP-2.8: the recovery could not be opened: say why once, then the file as it is on disk */
            snprintf(fr.rec_fail_code, sizeof fr.rec_fail_code, "%s", o->code);
            snprintf(fr.rec_fail_msg, sizeof fr.rec_fail_msg, "%s", o->msg);
            if (!strcmp(o->code, "RECOVERY_CORRUPT")) rec_forget_current();     /* a damaged file (its own checksum fails) will never open: it goes. WP-4.G (RR-4): a copy that merely failed to reopen (a shortage of memory, a file that is busy) is kept: it goes only when the person discards it */
            fr.is_reload = 1;
            fr.keep_rec_once = 1;                                 /* the file that could not be opened is not deleted because the document is opened again */
            { wchar_t p[1040]; _snwprintf(p, 1040, L"%ls", fr.path); frame_open_again(p, 0); }
        } else {
            sidebar_doc_closed();                                 /* WP-2.9c (C82): nothing is loading any more: the bookmark pane shows its empty state */
            inst_release();                                       /* a file that did not open is not "open in this window" */
            fr.is_reload = 0;
            set_title(NULL);
            fr.b7_pending = 0;
            fr.left[0] = 0;
            if (!strcmp(o->code, "PASSWORD_REQUIRED") || !strcmp(o->code, "PASSWORD_WRONG")) {      /* WP-1.20: ask for it; the prompt carries the sentence, the canvas stays empty */
                canvas_doc_failed(L"");
                dlg_password_prompt(fr.path, !strcmp(o->code, "PASSWORD_WRONG"));
            } else err_show(o->code, o->msg, o->path, ERR_SCREEN);      /* the sentence is shown once: on the canvas (6.9), not also in the status bar */
        }
    }
    free(o);
}

static int pick_file(const wchar_t *dir, const wchar_t *hint, wchar_t *out, size_t n, DWORD flags)
{
    wchar_t filter[160];
    OPENFILENAMEW ofn;
    int k;
    if (st_active()) return 0;                                /* a modal dialog would wait for a person */
    k = _snwprintf(filter, 160, L"%ls (*.pdf)", ui_w(US_PDF_FILES));
    filter[k++] = 0;
    k += _snwprintf(filter + k, 160 - (size_t)k, L"*.pdf");
    filter[k++] = 0;
    k += _snwprintf(filter + k, 160 - (size_t)k, L"%ls (*.*)", ui_w(US_ALL_FILES));
    filter[k++] = 0;
    k += _snwprintf(filter + k, 160 - (size_t)k, L"*.*");
    filter[k++] = 0;
    filter[k] = 0;
    out[0] = 0;
    if (hint) _snwprintf(out, n, L"%ls", hint);
    memset(&ofn, 0, sizeof ofn);
    ofn.lStructSize = sizeof ofn;
    ofn.hwndOwner = fr.hwnd;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = out;
    ofn.nMaxFile = (DWORD)n;
    ofn.lpstrInitialDir = dir;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_EXPLORER | OFN_NOCHANGEDIR | flags;
    return GetOpenFileNameW(&ofn);
}

int frame_pick_file(const wchar_t *dir, const wchar_t *hint, wchar_t *out, size_t n) { return pick_file(dir, hint, out, n, 0); }

void frame_open_dialog(void)
{
    wchar_t file[1040];
    if (frame_pick_file(NULL, NULL, file, 1040)) frame_open_file(file);
}

void frame_open_dialog_private(void)                         /* Ctrl+Shift+O: nothing about this document is recorded */
{
    wchar_t file[1040];
    if (pick_file(NULL, NULL, file, 1040, OFN_DONTADDTORECENT)) frame_open_file_ex(file, 0, 1);
}

int frame_run_flags(void) { return (fr.background ? 1 : 0) | (fr.ghost ? 2 : 0); }

/* A second Meok was started for a file this window shows: bring the window forward. The self-test and the background and ghost windows
 * of the bench only count it (state file): they must never take the focus of the desktop they run on. */
static void frame_raise(void)
{
    if (st_active() || fr.background || fr.ghost) { inst_note_suppressed(); return; }
    if (IsIconic(fr.hwnd)) ShowWindow(fr.hwnd, SW_RESTORE);
    SetForegroundWindow(fr.hwnd);
}

void frame_toggle_toolbar(void)
{
    fr.show_tb = !fr.show_tb;
    layout_children();
}

void frame_toggle_menubar(void)
{
    fr.show_menu = !fr.show_menu;
    if (!fr.full) SetMenu(fr.hwnd, fr.show_menu ? fr.menu : NULL);
    layout_children();
}

/* F11 and f: the window covers its monitor without a frame; the menu bar goes with it. In the self-test only the flag changes (the
 * test window must never move onto the desktop). */
void frame_toggle_fullscreen(void)
{
    if (!fr.full) {
        MONITORINFO mi;
        mi.cbSize = sizeof mi;
        fr.full = 1;
        if (st_active()) return;
        GetWindowRect(fr.hwnd, &fr.full_rc);
        fr.full_style = GetWindowLongPtrW(fr.hwnd, GWL_STYLE);
        if (GetMonitorInfoW(MonitorFromWindow(fr.hwnd, MONITOR_DEFAULTTONEAREST), &mi)) {
            SetMenu(fr.hwnd, NULL);
            SetWindowLongPtrW(fr.hwnd, GWL_STYLE, fr.full_style & ~(LONG_PTR)WS_OVERLAPPEDWINDOW);
            SetWindowPos(fr.hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top,
                         SWP_FRAMECHANGED | SWP_NOACTIVATE);
        }
    } else {
        fr.full = 0;
        if (st_active()) return;
        SetWindowLongPtrW(fr.hwnd, GWL_STYLE, fr.full_style);
        if (fr.show_menu) SetMenu(fr.hwnd, fr.menu);
        SetWindowPos(fr.hwnd, NULL, fr.full_rc.left, fr.full_rc.top, fr.full_rc.right - fr.full_rc.left, fr.full_rc.bottom - fr.full_rc.top,
                     SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOACTIVATE);
    }
}

/* ------------------------------------------------------------------ the frame window */

static int hit_item(int x, int y)
{
    POINT p = {x, y};
    int i;
    for (i = 0; i < fr.nit; i++) if (fr.it[i].kind == K_BTN && PtInRect(&fr.it[i].r, p)) return i;
    return -1;
}

static LRESULT on_dpichanged(WPARAM wp, LPARAM lp)
{
    const RECT *r = (const RECT *)lp;
    double t0 = app_ms(), t_end;
    fr.dpi = (int)HIWORD(wp);
    make_font();
    ui_set_font(fr.font);
    canvas_hold_paint(1);                                           /* WP-3.3 (B17): the canvas is laid out three times below; it is painted once, after the handler (what nobody sees in this frame waits) */
    sidebar_set_dpi(fr.dpi);
    palette_set_dpi(fr.dpi);
    annot_panel_set_dpi(fr.dpi);
    pii_set_dpi(fr.dpi);                                           /* a panel that is not shown only takes the number: it is laid out when it is shown */
    vd_set_dpi(fr.dpi);
    dlg_set_dpi(fr.dpi);
    home_set_dpi(fr.dpi);
    fr.edit_rc[0] = fr.edit_rc[1] = (RECT){0, 0, 0, 0};
    if (r) SetWindowPos(fr.hwnd, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
    layout_children();
    canvas_set_dpi(fr.dpi);
    canvas_hold_paint(0);
    t_end = app_ms() - t0;
    fr.n_dpi++;
    if (t_end > fr.dpi_max_ms) fr.dpi_max_ms = t_end;
    return 0;
}

/* 1.0.1: the end of the Windows session (shutdown, restart for an update, sign-out). Nobody was asked, and what had been done since the last snapshot was gone. Now the open text is taken, a
 * snapshot is written at once, and the shutdown goes on: the next open of the file offers it. Only what no snapshot holds (page changes of the organiser, a redaction that is not saved, a
 * document without recovery copies) makes Windows wait: it shows the reason, and the person goes back or shuts down all the same. */
static LRESULT session_query(HWND h)
{
    int ok;
    annot_editor_end(1);
    te_commit();
    ok = !red_busy() && !annot_typing() && rec_session_end();     /* 1.1: a text that waits for a save (annot_editor_end) is in no snapshot */
    if (org_saving() || (org_is_open() && org_dirty())) ok = 0;
    if (ok) return TRUE;
    ShutdownBlockReasonCreate(h, ui_w(US_END_REASON));
    frame_notice(ui_w(US_END_REASON));
    return FALSE;
}

static void session_end(HWND h, int ends, LPARAM why)
{
    ShutdownBlockReasonDestroy(h);
    if (!ends) return;                                             /* another program or the person stopped it: work goes on */
    fr.ending = 1;
    frame_view_flush();
    rec_shutdown();
    hist_stop();                                                   /* the process may be gone as soon as this message returns */
    if (why & ENDSESSION_CLOSEAPP) DestroyWindow(h);               /* an installer needs the files of the program: it waits for the exit */
}

/* 1.0.3: a file is waiting to be opened and the engine is still inside the old one (a path with millions of points, a mesh: one step that nothing can stop). The file goes to a new Meok
 * and this one ends; dt_stop() then ends the process without touching what the engine is working on. Nothing is lost by it: what had to be asked about the old document was
 * asked before the new one was asked for. The self-test writes the command line down and stays. */
static void hand_over(void)
{
    char *u;
    int page = fr.page0 > 0 ? fr.page0 : 0;
    if (fr.handed || fr.hand_tried || !fr.path[0]) return;
    fr.hand_tried = 1;
    u = app_w_to_utf8(fr.path);
    inst_release();                                              /* the new window is the one that has the file open */
    if (!u || !home_spawn(u, page, (fr.private_doc ? SPAWN_PRIVATE : 0) | (fr.recovering ? SPAWN_RECOVER : 0))) { inst_acquire(fr.path, page); free(u); return; }      /* it could not be started: this window goes on waiting */
    fr.handed = 1;
    free(u);
    if (!st_active()) DestroyWindow(fr.hwnd);
}

static LRESULT CALLBACK frame_proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_CREATE:
        fr.hwnd = h;
        fr.dpi = (int)GetDpiForWindow(h);
        if (fr.dpi < 48) fr.dpi = 96;
        frame_mark("wm_create");
        make_font();
        th_window(h);                                              /* WP-2.7: the title bar follows the palette */
        frame_mark("create_font_theme");
        cmd_init();
        frame_mark("create_cmd_init");
        canvas_create(h, fr.dpi);
        frame_mark("create_canvas");
        fr.focus = canvas_hwnd();
        sidebar_create(h, fr.dpi);
        frame_mark("create_sidebar");
        fr.page_edit = ui_edit_create(h, ED_PAGE, fr.dpi);
        fr.find_edit = ui_edit_create(h, ED_FIND, fr.dpi);
        find_attach(fr.find_edit);
        frame_mark("create_edits");
        home_create(h, fr.dpi);
        frame_mark("create_home");
        palette_create(h, fr.dpi);
        frame_mark("create_palette");
        annot_ui_init(h, fr.dpi);                                  /* WP-1.18: the annotation panel (F7) and the receiver of the doc thread's answers */
        frame_mark("create_annot_ui");
        red_init(h, fr.dpi);                                       /* WP-1.16: the review panel and the receiver of its jobs' answers */
        frame_mark("create_red");
        dlg_init(h);                                               /* WP-1.20: the receiver of the dialogs' answers */
        frame_mark("create_dlg");
        inst_set_window(h);
        if (!fr.menu) fr.menu = cmd_build_menubar();                 /* WP-3.3: create_frame made it before the window, so that the window is born with its menu */
        frame_mark("create_menubar");
        DragAcceptFiles(h, TRUE);
        fr.tb_h = MulDiv(30, fr.dpi, 96);
        fr.sb_h = MulDiv(22, fr.dpi, 96);
        return 0;
    case WM_SIZE: if (fr.hwnd) layout_children(); return 0;
    case WM_CTLCOLOREDIT: case WM_CTLCOLORSTATIC: return th_ctlcolor((HDC)wp, 1);                      /* WP-2.7: a box you type in follows the palette */
    case WM_ERASEBKGND: return 1;
    case WM_GETMINMAXINFO: {
        MINMAXINFO *mm = (MINMAXINFO *)lp;
        mm->ptMinTrackSize.x = MulDiv(720, fr.dpi ? fr.dpi : 96, 96);              /* WP-2.7: the narrowest window whose toolbar is not cut off (toolbar_build drops what can go) */
        mm->ptMinTrackSize.y = MulDiv(320, fr.dpi ? fr.dpi : 96, 96);
        return 0;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        RECT rc;
        HDC dc = BeginPaint(h, &ps);
        MARK_ONCE("frame_paint_begin");
        GetClientRect(h, &rc);
        paint_bars(dc, rc.right, rc.bottom);
        EndPaint(h, &ps);
        MARK_ONCE("frame_paint_end");
        return 0;
    }
    case WM_PRINT: case WM_PRINTCLIENT: {
        RECT rc;
        GetClientRect(h, &rc);
        frame_print((HDC)wp, rc.right, rc.bottom);
        return 0;
    }
    case WM_SETFOCUS: app_set_focus(app_main_target()); return 0;
    case WM_KEYDOWN: canvas_key((unsigned)wp, app_mods()); return 0;
    case WM_SYSKEYDOWN: if (canvas_key((unsigned)wp, app_mods())) return 0; break;
    case WM_COMMAND:
        if (lp) {
            if (LOWORD(wp) == ED_FIND && HIWORD(wp) == EN_CHANGE) find_text_changed();
            else if (LOWORD(wp) == ED_PAGE && HIWORD(wp) == EN_KILLFOCUS) goto_blur();
        }
        else cmd_run(LOWORD(wp));                                  /* a menu item: its id is the command id */
        return 0;
    case WM_INITMENUPOPUP: cmd_menu_update((HMENU)wp); return 0;
    case WM_MOUSEWHEEL: return SendMessageW(canvas_hwnd(), m, wp, lp);
    case WM_MK_ORG_ATTACHED: case WM_MK_ORG_THUMB: case WM_MK_ORG_SAVED: dt_result_handled(); org_on_message(m, lp); return 0;
    case WM_MK_REC: dt_result_handled(); rec_on_result((void *)lp); return 0;                      /* WP-2.8 */
    case WM_MK_DOCINFO: dt_result_handled(); on_docinfo((dt_docinfo *)lp); return 0;                /* WP-2.7 */
    case WM_MK_RENDERFAIL: {                                                                        /* WP-2.7 (C48): a page that this version cannot draw, with the reason in words of its own */
        dt_renderfail *rf = (dt_renderfail *)lp;
        dt_result_handled();
        if (rf->doc == fr.serial) err_show(rf->code, rf->msg, NULL, ERR_STATUS);
        free(rf);
        return 0;
    }
    case WM_MK_TEXT: dt_result_handled(); sel_on_text((dt_text *)lp); return 0;
    case WM_MK_FIND: dt_result_handled(); find_on_result((dt_find *)lp); return 0;
    case WM_MK_OUTLINE: dt_result_handled(); sidebar_on_outline((dt_outline *)lp); return 0;
    case WM_MK_LABELS: {
        dt_labels *lb = (dt_labels *)lp;
        dt_result_handled();
        if (lb->doc == fr.serial) { canvas_set_labels(lb->lab, lb->n); sidebar_pages_changed(); }
        free(lb->lab); free(lb);
        return 0;
    }
    case WM_MOUSEMOVE: {
        int i = hit_item((short)LOWORD(lp), (short)HIWORD(lp));
        if (!fr.tracking) { TRACKMOUSEEVENT te = {sizeof te, TME_LEAVE, h, 0}; TrackMouseEvent(&te); fr.tracking = 1; }
        if (i != fr.hot) { fr.hot = i; InvalidateRect(h, NULL, FALSE); }
        return 0;
    }
    case WM_MOUSELEAVE: fr.tracking = 0; fr.hot = fr.down = -1; InvalidateRect(h, NULL, FALSE); return 0;
    case WM_LBUTTONDOWN: {
        int i = hit_item((short)LOWORD(lp), (short)HIWORD(lp));
        fr.down = i;
        if (i >= 0) { SetCapture(h); InvalidateRect(h, NULL, FALSE); } else app_set_focus(app_main_target());
        return 0;
    }
    case WM_LBUTTONUP: {
        int i = hit_item((short)LOWORD(lp), (short)HIWORD(lp)), was = fr.down;
        fr.down = -1;
        if (GetCapture() == h) ReleaseCapture();
        InvalidateRect(h, NULL, FALSE);
        if (i >= 0 && i == was && fr.it[i].enabled) { cmd_run(fr.it[i].cmd); if (!palette_is_open() && fr.it[i].cmd != CMD_GOTO) app_set_focus(app_main_target()); }
        return 0;
    }
    case WM_DPICHANGED: return on_dpichanged(wp, lp);
    case WM_DROPFILES: {
        wchar_t f[1040];
        if (DragQueryFileW((HDROP)wp, 0, f, 1040)) frame_open_file(f);
        DragFinish((HDROP)wp);
        return 0;
    }
    case WM_MK_OPENED: dt_result_handled(); on_opened((dt_opened *)lp); return 0;
    case WM_MK_HISTORY: hist_on_snap((hist_snap *)lp); home_on_history(); snapshot_arrived(); return 0;
    case WM_MK_EXIST: hist_on_exist((hist_exist *)lp); home_on_exist(); return 0;
    case WM_MK_SETTLED: on_settled(); return 0;
    case WM_TIMER:
        if (wp == T_HIST) frame_view_flush();
        else if (wp == T_REC) rec_tick();
        else if (wp == T_GO) go_tick();
        else if (wp == T_DTW) { int w = dt_watch(); if (w == DT_STUCK) hand_over(); else if (w == DT_SLOW && canvas_missing_visible()) { frame_notice(ui_w(US_PAGE_SLOW)); fr.slow_page = canvas_page(); } }
        return 0;
    case WM_COPYDATA: {                                        /* another Meok was asked to open the file this window shows (design 4.1) */
        int page = 0;
        if (!inst_on_copydata((const COPYDATASTRUCT *)lp, &page)) return FALSE;
        if (page > 0 && canvas_state() == 2) canvas_goto_page(page);
        if (inst_found_text()[0]) { if (canvas_state() == 2) find_text_from_search(inst_found_text()); else _snwprintf(fr.find0, 256, L"%ls", inst_found_text()); }
        frame_raise();
        return TRUE;
    }
    case WM_MK_BITMAP:
        dt_result_handled();
        if (((dt_bitmap *)lp)->key.thumb) sidebar_on_thumb((dt_bitmap *)lp); else { canvas_on_bitmap((dt_bitmap *)lp); slow_over(); }
        return 0;
    case WM_MK_BOXES: dt_result_handled(); canvas_on_boxes((dt_boxes *)lp); sidebar_pages_changed(); return 0;
    case WM_CLOSE: if (frame_edits_first(GO_QUIT, NULL, 0, 0) || !org_confirm_exit() || !may_leave()) return 0; dlg_close(); DestroyWindow(h); return 0;
    case WM_QUERYENDSESSION: return session_query(h);
    case WM_ENDSESSION: session_end(h, wp != 0, lp); return 0;
    case WM_DESTROY:
        red_stop();                                                     /* 1.0.1: the doc thread is waited for */
        if (!fr.ending && !fr.handed) rec_doc_gone();                                 /* WP-2.8: every ordinary exit is a clean close; only a kill leaves a recovery file (1.0.1: and the end of the session) */
        frame_view_flush();
        if (!fr.ending && fr.hpath[0] && !fr.private_doc) hist_session_clear();      /* a normal exit leaves no "unclosed" line behind */
        ov_free();
        bench_write_input_latency();
        PostQuitMessage(st_active() ? st_exit_code() : 0);
        return 0;
    default: break;
    }
    return DefWindowProcW(h, m, wp, lp);
}

static int create_frame(void)
{
    WNDCLASSEXW wc;
    DWORD style = WS_OVERLAPPEDWINDOW, ex = fr.background ? (WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW) : 0;
    if (fr.ghost) ex |= WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW;
    int x = fr.has_pos ? fr.px : CW_USEDEFAULT, y = fr.has_pos ? fr.py : CW_USEDEFAULT, dpi, guess;
    RECT rc;
    fr.starting = 1;
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = frame_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hIcon = (HICON)LoadImageW(wc.hInstance, MAKEINTRESOURCEW(1), IMAGE_ICON, 0, 0, LR_DEFAULTSIZE | LR_SHARED);
    wc.lpszClassName = FRAME_CLASS;
    if (!RegisterClassExW(&wc)) return 0;
    frame_mark("frame_class");
    /* WP-3.3 (B4, B6): the window is born with its menu and at its final size. It used to be made at 1100 x 850, given its menu (which resized it and laid it out, with the home screen built for
     * nothing) and then sized (laid out again). The size is worked out here for the system's DPI; when the window's own DPI turns out different (another monitor) it is sized again below. */
    cmd_init();
    fr.menu = cmd_build_menubar();
    guess = (int)GetDpiForSystem();
    if (guess < 48) guess = 96;
    rc.left = rc.top = 0;
    rc.right = fr.cw_req > 0 ? fr.cw_req : MulDiv(1060, guess, 96);                 /* --client-size is device pixels; the default is logical */
    rc.bottom = fr.ch_req > 0 ? fr.ch_req : MulDiv(780, guess, 96);
    AdjustWindowRectExForDpi(&rc, style, TRUE, ex, (UINT)guess);
    frame_mark("frame_menu_built");
    if (!CreateWindowExW(ex, FRAME_CLASS, L"Meok", style, x, y, rc.right - rc.left, rc.bottom - rc.top, NULL, fr.menu, wc.hInstance, NULL)) return 0;
    frame_mark("frame_created");
    dpi = fr.dpi;
    if (dpi != guess) {                                                           /* the window's monitor is not the system's: the size for this DPI */
        rc.left = rc.top = 0;
        rc.right = fr.cw_req > 0 ? fr.cw_req : MulDiv(1060, dpi, 96);
        rc.bottom = fr.ch_req > 0 ? fr.ch_req : MulDiv(780, dpi, 96);
        AdjustWindowRectExForDpi(&rc, style, TRUE, ex, (UINT)dpi);
        SetWindowPos(fr.hwnd, NULL, x == CW_USEDEFAULT ? 0 : x, y == CW_USEDEFAULT ? 0 : y, rc.right - rc.left, rc.bottom - rc.top,
                     SWP_NOZORDER | SWP_NOACTIVATE | (fr.has_pos ? 0 : SWP_NOMOVE));
    }
    layout_children();                                                            /* a hidden window gets its WM_SIZE only when it is shown: the canvas must know its size now, because the first page is asked for before that */
    frame_mark("frame_sized");
    if (fr.ghost) { BOOL on = TRUE; DwmSetWindowAttribute(fr.hwnd, DWMWA_CLOAK, &on, sizeof on); }   /* composed but never shown (bench runs on an unlocked PC) */
    return 1;
}

/* ------------------------------------------------------------------ dump-state (frame part) */

void frame_dump(mk_json_out *j)
{
    wchar_t left[512], right[512];
    char *u;
    RECT wr, cr;
    wchar_t title[260], cls[64];
    HWND f;
    int i;
    GetWindowRect(fr.hwnd, &wr);
    GetClientRect(fr.hwnd, &cr);
    GetWindowTextW(fr.hwnd, title, 260);
    status_texts(left, right, 512);
    mk_json_begin_object(j);
    u = app_w_to_utf8(title); mk_json_kstr(j, "title", u); free(u);
    u = app_w_to_utf8(left); mk_json_kstr(j, "status_left", u); free(u);
    u = app_w_to_utf8(right); mk_json_kstr(j, "status_right", u); free(u);
    u = app_w_to_utf8(fr.path); mk_json_kstr(j, "path", u); free(u);
    mk_json_kbool(j, "repaired", fr.repaired);
    mk_json_kbool(j, "handed_over", fr.handed);
    mk_json_kbool(j, "perm_restricted", fr.denied != 0);
    mk_json_kint(j, "perm_denied", fr.denied);                                    /* WP-2.9 */
    mk_json_kbool(j, "perm_owner", fr.owner);
    mk_json_kstr(j, "language", ui_is_ko() ? "ko" : "en");
    mk_json_kint(j, "pid", (int)GetCurrentProcessId());
    mk_json_kbool(j, "private_doc", fr.private_doc);
    mk_json_kbool(j, "from_sumatra", fr.from_sumatra);
    mk_json_kstr(j, "history_path", fr.hpath);
    mk_json_kbool(j, "restore_wait", fr.restore_wait);
    mk_json_kbool(j, "menubar_shown", fr.show_menu);
    mk_json_kbool(j, "toolbar_shown", fr.show_tb);
    mk_json_kbool(j, "fullscreen", fr.full);
    mk_json_kint(j, "dpi", fr.dpi);
    mk_json_kint(j, "window_x", wr.left);
    mk_json_kint(j, "window_y", wr.top);
    mk_json_kint(j, "client_w", cr.right);
    mk_json_kint(j, "client_h", cr.bottom);
    mk_json_kint(j, "toolbar_h", fr.tb_h);
    mk_json_kint(j, "statusbar_h", fr.sb_h);
    mk_json_kbool(j, "visible", IsWindowVisible(fr.hwnd));
    mk_json_kbool(j, "foreground", GetForegroundWindow() == fr.hwnd);
    f = GetFocus();
    cls[0] = 0;
    if (f) GetClassNameW(f, cls, 64);
    u = app_w_to_utf8(cls); mk_json_kstr(j, "focus_class", u); free(u);
    {
        wchar_t lc[64] = L"";                                                         /* the window that has the keyboard in the self-test (it never takes the real focus) */
        HWND lf = app_focus_hwnd();
        if (lf) GetClassNameW(lf, lc, 64);
        u = app_w_to_utf8(lc); mk_json_kstr(j, "logical_focus_class", u); free(u);
        mk_json_kint(j, "logical_focus_id", lf ? GetDlgCtrlID(lf) : 0);
        mk_json_key(j, "has_ime_context");                                            /* design 6.5: none on the canvas and the sidebar, so letter keys work in Hangul mode */
        mk_json_begin_object(j);
        {
            HWND w[5] = {canvas_hwnd(), sidebar_hwnd(), find_edit(), goto_edit(), NULL};
            static const char *const names[4] = {"canvas", "sidebar", "find_box", "page_box"};
            int k;
            for (k = 0; k < 4; k++) {
                HIMC im = w[k] ? ImmGetContext(w[k]) : NULL;
                mk_json_kbool(j, names[k], im != NULL);
                if (im) ImmReleaseContext(w[k], im);
            }
        }
        mk_json_end_object(j);
    }
    {
        PROCESS_MEMORY_COUNTERS_EX pmc;
        memset(&pmc, 0, sizeof pmc);
        pmc.cb = sizeof pmc;
        GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&pmc, sizeof pmc);
        mk_json_key(j, "process_memory_mib");                                      /* B9, B11 context; the harness samples these from outside */
        mk_json_begin_object(j);
        mk_json_knum(j, "private", (double)pmc.PrivateUsage / 1048576.0);
        mk_json_knum(j, "working_set", (double)pmc.WorkingSetSize / 1048576.0);
        mk_json_knum(j, "peak_working_set", (double)pmc.PeakWorkingSetSize / 1048576.0);
        mk_json_end_object(j);
    }
    mk_json_key(j, "toolbar");
    mk_json_begin_array(j);
    for (i = 0; i < fr.nit; i++) {
        if (fr.it[i].kind == K_SEP) continue;
        mk_json_begin_object(j);
        if (fr.it[i].kind == K_EDIT) { wchar_t et[260]; GetWindowTextW(fr.it[i].edit, et, 260); u = app_w_to_utf8(et); mk_json_kstr(j, "edit_text", u); free(u); }
        u = app_w_to_utf8(fr.it[i].text); mk_json_kstr(j, "text", u); free(u);
        mk_json_kint(j, "cmd", fr.it[i].cmd);
        mk_json_kbool(j, "enabled", fr.it[i].enabled);
        mk_json_kbool(j, "pressed", fr.it[i].pressed);
        mk_json_kint(j, "w", fr.it[i].r.right - fr.it[i].r.left);
        mk_json_kint(j, "h", fr.it[i].r.bottom - fr.it[i].r.top);
        mk_json_end_object(j);
    }
    mk_json_end_array(j);
    mk_json_key(j, "timeline_ms_since_process_creation");
    mk_json_begin_object(j);
    {
        static const char *const names[] = {"wmain_entry", "window_created", "document_parsed", "first_pixmap_ready", "first_blit_done", "home_first_blit"};
        for (i = 0; i < BM__COUNT; i++) {
            mk_json_key(j, names[i]);
            if (fr.bm[i] < 0) mk_json_null(j); else mk_json_num(j, fr.origin_ms + (fr.bm[i] - fr.bm[BM_ENTRY]));
        }
    }
    mk_json_end_object(j);
    mk_json_key(j, "launch_marks_ms");                                            /* WP-3.3: the finer marks, in the order taken (name, ms since process creation) */
    mk_json_begin_array(j);
    for (i = 0; i < (int)(g_nmarks < MAX_MARKS ? g_nmarks : MAX_MARKS); i++) {
        if (!g_marks[i].name) continue;
        mk_json_begin_object(j);
        mk_json_kstr(j, "name", g_marks[i].name);
        mk_json_knum(j, "ms", fr.origin_ms + (g_marks[i].ms - fr.bm[BM_ENTRY]));
        mk_json_end_object(j);
    }
    mk_json_end_array(j);
    { long nr; double rms; settings_read_stats(&nr, &rms); mk_json_kint(j, "settings_reads", nr); mk_json_knum(j, "settings_read_ms", rms); }
    mk_json_key(j, "first_show_settle");                                          /* the repaint after DWM's first present since the window was shown */
    mk_json_begin_object(j);
    mk_json_kstr(j, "state", fr.settle_state == 2 ? "done" : fr.settle_state == 1 ? "waiting" : "none");
    mk_json_knum(j, "after_show_ms", fr.settle_state == 2 ? fr.settle_done_ms - fr.settle_show_ms : -1.0);
    mk_json_kbool(j, "canvas_repainted", fr.settle_repainted);
    mk_json_kint(j, "canvas_paints_after", (long long)fr.settle_paints);
    mk_json_kint(j, "complete_canvas_paints_after", (long long)fr.settle_complete);
    mk_json_end_object(j);
    mk_json_key(j, "open_to_first_paint");                                        /* B7: in a running window, per open request */
    mk_json_begin_array(j);
    for (i = 0; i < fr.nb7 && i < MAX_B7; i++) {
        mk_json_begin_object(j);
        mk_json_knum(j, "parsed_ms", fr.b7[i].parsed);
        mk_json_knum(j, "first_pixmap_ms", fr.b7[i].pixmap);
        mk_json_knum(j, "first_blit_ms", fr.b7[i].blit);
        mk_json_end_object(j);
    }
    mk_json_end_array(j);
    mk_json_end_object(j);
}

/* ------------------------------------------------------------------ message loop and entry */

static void release_working_directory(void);

static int run_loop(void)
{
    MSG m;
    for (;;) {
        MARK_ONCE("loop_first_pass");
        while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) {
            if (m.message == WM_QUIT) return (int)m.wParam;
            if (dlg_msg(&m)) continue;                                /* WP-1.20: Tab, Enter and Esc of an open dialog */
            if (vd_msg(&m)) continue;                                 /* WP-1.16: the same for the confirmation and the result of a redaction */
            TranslateMessage(&m);
            frame_dispatch(&m);
        }
        if (!fr.hist_started) { fr.hist_started = 1; frame_mark("first_idle"); release_working_directory(); hist_go(); settings_purge_start(); rec_start(); frame_mark("idle_work_started"); }     /* WP-3.3: the working directory is let go here (shell32 costs 2 ms to load); every path is absolute since the command line was read (WP-2.1, C#23) */     /* the first idle after the first paint: history loads now, not before (design 3.3) */
        if (st_active()) {
            canvas_present();                                 /* an off-screen window gets no WM_PAINT: paint here (self-test only) */
            if (st_step()) { DestroyWindow(fr.hwnd); continue; }
            MsgWaitForMultipleObjectsEx(0, NULL, 2, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        } else MsgWaitForMultipleObjectsEx(0, NULL, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    }
}

static unsigned long long fnv_str(const char *s) { unsigned long long h = 1469598103934665603ULL; for (; *s; s++) h = (h ^ (unsigned char)(*s >= 'A' && *s <= 'Z' ? *s + 32 : *s)) * 1099511628211ULL; return h; }

/* WP-2.1, C#23 (SU#5052: the folder stays locked while the viewer runs). A process keeps its working directory open, so a window that
 * starts in a document's folder (Explorer launches a document's program there) stops that folder from being renamed, moved or deleted
 * until Meok exits. Every path of the command line is made absolute first (it would otherwise be read against the new directory), then
 * the working directory moves to the person's Documents folder (the system folder if there is none): a place nobody renames, and a
 * sensible start for a file dialog that is given no folder. The file dialogs carry OFN_NOCHANGEDIR so that they do not move it back. */
static char *abs_utf8(const char *p)
{
    wchar_t *w, full[1040];
    char *u = NULL;
    if (!p) return NULL;
    w = app_utf8_to_w(p);
    if (w && GetFullPathNameW(w, 1040, full, NULL)) u = app_w_to_utf8(full);
    free(w);
    return u ? u : _strdup(p);
}

static void release_working_directory(void)
{
    wchar_t dir[520];
    if (SHGetFolderPathW(NULL, CSIDL_PERSONAL, NULL, SHGFP_TYPE_CURRENT, dir) != S_OK && GetSystemDirectoryW(dir, 520) == 0) return;
    SetCurrentDirectoryW(dir);
}

static int parse_size(const char *s, int *w, int *h) { return sscanf(s, "%dx%d", w, h) == 2 && *w > 100 && *h > 100; }

/* WP-3.3 (B4): when the doc thread has already opened the file given on the command line, its answer is handled now, before the window is shown, so that the first page is asked for
 * (and drawn on the doc thread) while the UI thread shows the window and builds the toolbar, instead of after them. An answer that says the open failed (a password, a damaged file)
 * is put back and handled by the loop as it always was: its dialogs and messages belong to a window that is shown. */
static void early_opened(void)
{
    MSG m;
    if (!PeekMessageW(&m, fr.hwnd, WM_MK_OPENED, WM_MK_OPENED, PM_REMOVE)) return;
    if (!((dt_opened *)m.lParam)->ok) { PostMessageW(fr.hwnd, m.message, m.wParam, m.lParam); return; }
    frame_mark("early_opened_handled");
    frame_dispatch(&m);
}

int mk_app_main_utf8(int argc, char **argv)
{
    const char *script = NULL, *out = NULL, *base = NULL, *file = NULL, *test_profile = NULL, *theme_opt = NULL;
    char profile[1040] = "";
    int i, rc, selftest = 0, folders = 0, lang_set = 0, debounce = 5000, rec_ms = 0, rec_crash = 0, rec_skip = 0;
    frame_init_state();                                                               /* C105: the shell's statics start zeroed; these set what is not zero */
    canvas_init_state(); org_init_state(); sel_init_state(); find_init_state(); annot_ui_init_state(); pii_panel_init_state(); redact_ui_init_state();
    for (i = 0; i < BM__COUNT; i++) fr.bm[i] = -1;
    frame_bench_mark(BM_ENTRY);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);       /* the manifest says the same; the dev host has none */
    ui_set_lang(PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_KOREAN);
    frame_mark("dpi_lang");
    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--selftest-ui") && i + 1 < argc) { script = argv[++i]; selftest = 1; fr.testmode = 1; }
        else if (!strcmp(a, "--out") && i + 1 < argc) out = argv[++i];
        else if (!strcmp(a, "--base") && i + 1 < argc) base = argv[++i];
        else if (!strcmp(a, "--bench-log") && i + 1 < argc) { char *ab = abs_utf8(argv[++i]); fr.bench_path = app_utf8_to_w(ab); free(ab); }
        else if (!strcmp(a, "--client-size") && i + 1 < argc) { if (!parse_size(argv[++i], &fr.cw_req, &fr.ch_req)) fr.cw_req = fr.ch_req = 0; }
        else if (!strcmp(a, "--pos") && i + 1 < argc) { fr.has_pos = sscanf(argv[++i], "%d,%d", &fr.px, &fr.py) == 2; }
        else if (!strcmp(a, "--zoom") && i + 1 < argc) {
            const char *z = argv[++i];
            if (!strcmp(z, "fit-width")) fr.zmode = ZM_FIT_WIDTH;
            else if (!strcmp(z, "fit-page")) fr.zmode = ZM_FIT_PAGE;
            else { fr.zmode = ZM_FIXED; fr.zpct = (float)atof(z); if (fr.zpct < 8.0f) fr.zpct = 100.0f; }
        }
        else if (!strcmp(a, "--page") && i + 1 < argc) fr.page0 = atoi(argv[++i]);
        else if (!strcmp(a, "--lang") && i + 1 < argc) { ui_set_lang(!strcmp(argv[++i], "ko")); lang_set = 1; }
        else if (!strcmp(a, "--theme") && i + 1 < argc) theme_opt = argv[++i];                        /* WP-2.7: light, dark or system (the setting Theme says the same) */
        else if (!strcmp(a, "--test-profile-dir") && i + 1 < argc) test_profile = argv[++i];        /* tests only: the folder for settings.ini, history.tsv and session.tsv */
        else if (!strcmp(a, "--test-hist-debounce-ms") && i + 1 < argc) debounce = atoi(argv[++i]);
        else if (!strcmp(a, "--test-recovery-ms") && i + 1 < argc) rec_ms = atoi(argv[++i]);              /* WP-2.8: the snapshot interval (default 60 000 ms) */
        else if (!strcmp(a, "--test-recovery-crash") && i + 1 < argc) sscanf(argv[++i], "%d:%d", &rec_crash, &rec_skip);        /* WP-2.8: STAGE[:N] kill the process in the middle of a snapshot write (1 temp file part written, 2 not yet renamed), after N writes went through */
        else if (!strcmp(a, "--folder-search")) folders = 1;                      /* 1.2: the window of the folder search, not a document window */
        else if (!strcmp(a, "--recover")) fr.recover_next = 1;                    /* 1.0.3: from its recovery file: the person had said so in the window that hands the file over */
        else if (!strcmp(a, "--private")) fr.start_private = 1;                    /* open without history (the command-line form of Ctrl+Shift+O) */
        else if (!strcmp(a, "--from-sumatra")) fr.from_sumatra = 1;               /* started by SumatraPDF's external-viewer entry (design 10.3): `--page N` is where it was */
        else if (!strcmp(a, "--background")) fr.background = 1;                   /* never activate, never on the task bar (bench runs) */
        else if (!strcmp(a, "--ghost")) fr.background = fr.ghost = 1;             /* as --background, and fully transparent and click-through */
        else if (a[0] != '-') file = a;
    }
    script = abs_utf8(script);                                              /* WP-2.1 (C#23): every path absolute, then the working directory is let go */
    out = abs_utf8(out ? out : ".");
    base = abs_utf8(base);
    file = abs_utf8(file);
    test_profile = abs_utf8(test_profile);
    frame_mark("args_cwd");
    if (selftest) { fr.background = 1; if (!fr.has_pos) { fr.has_pos = 1; fr.px = fr.py = -32000; } if (!lang_set) ui_set_lang(1); }   /* design 8.5 */
    /* The profile folder (design 4.8): --test-profile-dir, else meok.portable beside the exe means .\data\, else %LOCALAPPDATA%\Meok. A
     * self-test, --background or --ghost run without --test-profile-dir has none: no test and no benchmark touches the user's history. */
    if (test_profile) { wchar_t *w = app_utf8_to_w(test_profile), full[1040]; if (w && GetFullPathNameW(w, 1040, full, NULL)) { char *u = app_w_to_utf8(full); snprintf(profile, sizeof profile, "%s", u ? u : ""); free(u); } free(w); }
    else if (!selftest && !fr.background) {
        wchar_t exe[520], mark[560], local[520];
        wchar_t *sl;
        GetModuleFileNameW(NULL, exe, 520);
        sl = wcsrchr(exe, L'\\');
        if (sl) *sl = 0;
        _snwprintf(mark, 560, L"%ls\\meok.portable", exe);
        if (GetFileAttributesW(mark) != INVALID_FILE_ATTRIBUTES) { wchar_t d[560]; char *u; _snwprintf(d, 560, L"%ls\\data", exe); u = app_w_to_utf8(d); snprintf(profile, sizeof profile, "%s", u ? u : ""); free(u); }
        else if (GetEnvironmentVariableW(L"LOCALAPPDATA", local, 480) > 0) { char *u; wcscat(local, L"\\Meok"); u = app_w_to_utf8(local); snprintf(profile, sizeof profile, "%s", u ? u : ""); free(u); }
    }
    frame_mark("profile_dir");
    hist_init(profile, test_profile != NULL);
    hist_set_debounce(debounce > 0 ? debounce : 5000);
    frame_mark("hist_init");
    settings_snapshot_begin();                                   /* WP-3.3: Language and Theme from one read of settings.ini */
    if (!lang_set) { char lv[8]; settings_value("Language", lv, sizeof lv); if (strcmp(lv, "auto")) ui_set_lang(!strcmp(lv, "ko")); }      /* WP-1.20: Language = ko|en (auto: as Windows, appendix E) */
    {   /* WP-2.7 (design 6.8): the palette, once, before the first window; the self-test never reads Windows' own choice, so `system` is light there */
        char tv[16];
        if (theme_opt) snprintf(tv, sizeof tv, "%s", theme_opt); else settings_value("Theme", tv, sizeof tv);
        if (selftest && !strcmp(tv, "system")) snprintf(tv, sizeof tv, "light");
        th_init(tv);
    }
    settings_snapshot_end();
    frame_mark("settings_theme");
    inst_init(profile[0] != 0, test_profile ? (unsigned)(fnv_str(profile) & 0xFFFFFFFFu) : 0);
    mk_global_init(profile);                 /* WP-4.8 (R22): "" disables %LOCALAPPDATA%\Meok fallback in profile-less runs */
    if (folders && !selftest) return sw_main(fr.background);
    {   /* 1.2: opened from a hit of the folder search: the text to look for comes in the environment, and is not handed on */
        DWORD n = GetEnvironmentVariableW(SW_ENV, fr.find0, 256);
        if (n >= 256) fr.find0[0] = 0;
        if (n) SetEnvironmentVariableW(SW_ENV, NULL);
        inst_set_find(fr.find0);
    }
    sw_after_saves_start();
    rec_init(profile, rec_ms, rec_crash, rec_skip);                        /* WP-2.8: the recovery folder is beside it */
    frame_mark("inst_global_rec");
    if (file && !selftest) {                                  /* the same file is open in another Meok: that window is told and this process leaves (design 4.1) */
        wchar_t *w = app_utf8_to_w(file);
        int fwd = w ? inst_acquire(w, fr.page0) : 0;
        free(w);
        if (fwd) return 0;
        inst_set_find(NULL);
    }
    frame_mark("instance_check");
    if (!file) fr.recover_next = 0;
    if (file && !fr.recover_next) {                           /* WP-3.3 (B4): the file is read and parsed, and the list of its first page made, while the window is being made; the answers wait for it */
        fr.early_serial = fr.serial + 1;
        snprintf(fr.early_path, sizeof fr.early_path, "%s", file);
        dt_start(NULL);
        dt_open(file, fr.early_serial);
        frame_mark("early_open_requested");
    }
    if (!create_frame()) return 2;
    frame_bench_mark(BM_WINDOW);
    dt_start(fr.hwnd);
    frame_mark("dt_started");
    canvas_set_zoom(fr.zmode, fr.zpct, 0, 0, 0);
    frame_mark("zoom_set");
    if (selftest) {
        wchar_t *ws = app_utf8_to_w(script), *wo = app_utf8_to_w(out), *wb = base ? app_utf8_to_w(base) : NULL;
        int bad = st_load(ws, wo, wb);
        free(ws); free(wo); free(wb);
        if (bad) {
            char msg[600];
            snprintf(msg, sizeof msg, "meok --selftest-ui: %s\n", st_error());
            { DWORD done; HANDLE h = GetStdHandle(STD_ERROR_HANDLE); if (h && h != INVALID_HANDLE_VALUE) WriteFile(h, msg, (DWORD)strlen(msg), &done, NULL); }
            DestroyWindow(fr.hwnd);
            dt_stop(5000);
            return 2;
        }
    }
    if (file) {
        wchar_t *w = app_utf8_to_w(file);
        if (w) { frame_open_file_ex(w, 0, fr.start_private); free(w); }     /* the doc thread parses while the window is being shown */
    }
    frame_mark("open_requested");
    fr.starting = 0;
    home_sync();                                              /* now it is known whether a file is being opened: the home screen only when it is not */
    early_opened();
    ShowWindow(fr.hwnd, fr.background ? SW_SHOWNOACTIVATE : SW_SHOW);
    frame_mark("shown");
    first_show_settle();
    toolbar_build();
    frame_mark("toolbar_built");
    rc = run_loop();
    rec_shutdown();                                           /* WP-2.8: a recovery file that a clean exit deletes is deleted before the doc thread stops */
    hist_stop();                                              /* the writer finishes what is queued (at most 1.5 s) */
    settings_async_wait(1500);                                /* WP-1.20: and the settings that were queued */
    if (st_active()) rc = st_exit_code();
    i = dt_stop(fr.handed ? 0 : 5000);
    sw_after_saves_flush();                                   /* 1.2: the last save is on the disk now */
    if (i) TerminateProcess(GetCurrentProcess(), (UINT)rc);      /* 1.0.3: the engine is still at work: its memory is not touched, and neither is any teardown */
    return rc;
}
