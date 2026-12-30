/* verify_dlg.c: the confirmation of 6.7, the save with the verifier's plan attached (design 4.6, 5.6) and the result dialog (WP-1.16).
 *
 * Two small dialog windows share one set of helpers: 가림 적용 확인 (the counts per type, the scanned-page warning, the new file's name, the sanitise
 * level, the report file and the overwrite box with its warning, one primary button) and 검증 결과 (a green, amber or red banner, the checks, each remaining
 * item with its place and its fix, one primary button). Like the other dialogs of the shell they are popup windows that a test shows off-screen and
 * never activates; a person gets them modal over the frame.
 *
 * The doc thread's half (red_plan_push, red_save_plan, red_save_done) is called by the save job of annot_ui.c: the plan of the last redaction is
 * attached to mk_save_opts.verify there, and the answer of the save (status, the verifier's report) is posted to the panel window as RM_SAVE.
 * WP-1.8: until the verifier is merged the plan is NULL, mk_save verifies nothing and the result dialog says so in amber; it never says "검증 완료"
 * without a report that says the verifier passed. The report's shape is read in vd_parse() only (one place to adapt). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "red_ui.h"
#include "annot_ui.h"
#include "dialogs.h"
#include "bridge_ui.h"

#define DLG_CLASS L"MEOK_REDDLG"
#define S(x) MulDiv((x), vd.dpi ? vd.dpi : 96, 96)
#define MAX_LINES 64

enum { ID_OPENSUM = 21, ID_FIX = 20, ID_BACKUPS = 22, ID_NAME = 30, ID_P0 = 31, ID_P1 = 32, ID_P2 = 33, ID_REPORT = 34, ID_OVER = 35 };
enum { BN_PASS = 1, BN_AMBER, BN_FAIL };

static struct {
    HWND     frame, win, name, over_warn, warn_h, ok, cancel, fix, text, banner, banner_bg, p[3], report, over, opensum, bak, bak_text;
    int      dpi, kind, y, w, serial;
    int      profile, want_report, overwrite, sanitise_only, standalone;
    wchar_t  body[700], warn[900], title[80], target[400], orig_name[400];
    /* result */
    int      banner_kind, remaining, kept, unverified, saved_ok, passed, nwarn, nfix_pages, nfix_other, fix_pages[64], fix_ocr[64];
    int      nposs;                                                   /* 1.0.1, V11: possible numbers that the search did not list: a pass is shown in amber as well */
    int      npics;                                                   /* 1.1: pages that are a scan or mostly a picture: the person has to look at them, so a pass is shown in amber */
    int      nunrel;                                                  /* WP-4.G (RR-3): pages whose text layer cannot be trusted: a pass is no proof for them */
    wchar_t  summary[600];
    wchar_t  banner_text[600], last[600];
    wchar_t *lines[MAX_LINES];
    int      nlines;
    char    *json;
    wchar_t  notes[8][400];
    int      nnotes;
    char     saved_path[1040], report_path[1100];
    char     orig_path[1040];                                         /* 1.0.3: the file that was redacted; its earlier copies in the backup folder, and what became of them */
    int      nbak, bak_dropped;
    int      opens, fixes, confirms;
    HFONT    bold;
} vd;

/* The doc thread's side: the redactions (and the cleaning for sharing) that wait to be saved, one step for each operation of the journal, the last one on top, and the ones that were undone.
 * 1.1: it was one plan, and Ctrl+Z left it in place: every save after that was checked against marks that were gone again, failed, and wrote nothing. A step holds what the file must satisfy in the
 * state after it: the plan of the step before it is copied and extended. NULL: nothing was marked, the file was only cleaned. Only the doc thread touches them. */
typedef struct { struct mk_verify_plan *plan; char *san; } PlanStep;
static PlanStep *g_done, *g_undone;
static int g_ndone, g_nundone, g_cdone, g_cundone;
static unsigned g_step_doc;

/* The record of 5.6 beside the output (setting WriteRedactionReport, the box of the confirmation): asked for by the UI thread before the jobs, written by the save job's doc thread after the save. */
static volatile LONG g_report_on;
static char g_report_in[1040];

void red_report_request(int on, const char *in_path_utf8)
{
    snprintf(g_report_in, sizeof g_report_in, "%s", in_path_utf8 ? in_path_utf8 : "");
    InterlockedExchange(&g_report_on, on != 0);
}

static void steps_clear(PlanStep *st, int *n)
{
    int i;
    for (i = 0; i < *n; i++) { if (st[i].plan) mk_verify_plan_free(st[i].plan); free(st[i].san); }
    *n = 0;
}

static int step_add(PlanStep **st, int *n, int *cap, PlanStep one)
{
    if (*n == *cap) {
        int nc = *cap ? *cap * 2 : 8;
        PlanStep *ns = (PlanStep *)realloc(*st, (size_t)nc * sizeof *ns);
        if (!ns) return 0;
        *st = ns; *cap = nc;
    }
    (*st)[(*n)++] = one;
    return 1;
}

static void steps_of_this_doc(void)
{
    if (g_step_doc == dt_job_doc()) return;
    steps_clear(g_done, &g_ndone); steps_clear(g_undone, &g_nundone);
    g_step_doc = dt_job_doc();
}

int red_plan_pending(void) { steps_of_this_doc(); return g_ndone > 0; }
const struct mk_verify_plan *red_save_plan(void) { return red_plan_pending() ? g_done[g_ndone - 1].plan : NULL; }

/* The plan that the report on the screen speaks of: that of the last redaction, also when Ctrl+Z has just taken it back. */
const struct mk_verify_plan *red_fix_plan(void) { return red_plan_pending() ? g_done[g_ndone - 1].plan : g_nundone > 0 ? g_undone[g_nundone - 1].plan : NULL; }

/* Room for one more step, asked for before the document is touched: a redaction whose plan could not be kept would be saved unchecked. */
int red_plan_room(void)
{
    PlanStep none = {NULL, NULL};
    steps_of_this_doc();
    if (!step_add(&g_done, &g_ndone, &g_cdone, none)) return 0;
    g_ndone--;
    return 1;
}

void red_plan_push(struct mk_verify_plan *plan, const char *san_json)          /* a redaction or a cleaning was applied: what had been undone can no longer be redone */
{
    PlanStep one = {plan, san_json ? rd_dup(san_json) : NULL};
    steps_of_this_doc();
    steps_clear(g_undone, &g_nundone);
    step_add(&g_done, &g_ndone, &g_cdone, one);
}

void red_plan_moved(const char *title, int redo)                                /* the journal went back over a step, or forward again */
{
    if (strcmp(title, "redact") && strcmp(title, "sanitize")) return;
    steps_of_this_doc();
    if (redo ? g_nundone > 0 : g_ndone > 0) {
        PlanStep one = redo ? g_undone[g_nundone - 1] : g_done[g_ndone - 1];
        if (redo ? step_add(&g_done, &g_ndone, &g_cdone, one) : step_add(&g_undone, &g_nundone, &g_cundone, one)) { if (redo) g_nundone--; else g_ndone--; }
    }
}

void red_save_done(unsigned doc, int status, const char *report_json, const char *path, const char *last_error)
{
    RMsg *m;
    if (doc != dt_job_doc() || !red_plan_pending()) return;
    m = (RMsg *)calloc(1, sizeof *m);
    if (!m) return;
    m->kind = RM_SAVE; m->doc = doc;
    m->ok = status == MK_OK;
    m->b = status == MK_E_VERIFY_FAILED;
    m->c = red_save_plan() == NULL;                                                         /* no plan (a sanitise without marks): nothing was verified */
    snprintf(m->path, sizeof m->path, "%s", path ? path : "");
    if (!m->ok) err_split(last_error, m->code, sizeof m->code, m->msg, sizeof m->msg);
    m->json = rd_dup(report_json ? report_json : "");
    if (m->ok && g_report_on && !m->c && report_json && strstr(report_json, "\"verify\"")) {          /* the record beside the output; its path goes to the result dialog in msg */
        char rp[1100], *sfx = app_w_to_utf8(rs(R_SFX_REPORT));                               /* WP-2.9c (C83): .가림보고서.txt or .redaction-report.txt */
        snprintf(rp, sizeof rp, "%s%s", path ? path : "", sfx ? sfx : ".txt");
        free(sfx);
        if (mk_verify_report_file(rp, report_json, g_report_in[0] ? g_report_in : NULL, path, g_done[g_ndone - 1].san) == MK_OK) { snprintf(m->msg, sizeof m->msg, "%s", rp); m->a = 1; }
    }
    if (m->ok) { PurgeStat s; m->backups = settings_backups_of(g_report_in, 0, &s); }                  /* 1.0.3: an earlier save of the original left copies that still hold everything */
    if (m->ok) { steps_clear(g_done, &g_ndone); steps_clear(g_undone, &g_nundone); }                    /* the journal begins anew with the saved file */
    if (!dt_post_to(pii_hwnd(), WM_MK_RED, m)) { free(m->json); free(m); }
}

/* ------------------------------------------------------------------ small helpers */

static HWND ctl(const wchar_t *cls, const wchar_t *text, DWORD style, int x, int y, int w, int h, int id)
{
    HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, x, y, w, h, vd.win, (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
    if (c) SendMessageW(c, WM_SETFONT, (WPARAM)frame_font(), TRUE);
    return c;
}

/* The text broken at spaces for the width (Windows breaks a Korean word anywhere: C36), and its height in pixels. */
static wchar_t *wrap_for(const wchar_t *t, int w)
{
    HDC dc = GetDC(vd.win);
    HGDIOBJ old = SelectObject(dc, frame_font());
    wchar_t *r = ui_wrap(dc, t, w - S(2));
    SelectObject(dc, old);
    ReleaseDC(vd.win, dc);
    return r;
}

static int text_h(const wchar_t *t, int w)
{
    HDC dc = GetDC(vd.win);
    HGDIOBJ old = SelectObject(dc, frame_font());
    int h = ui_wrap_height(dc, t, w - S(2));
    SelectObject(dc, old);
    ReleaseDC(vd.win, dc);
    return h + S(4);
}

static HWND para(const wchar_t *t)
{
    int w = vd.w - 2 * S(16), h = text_h(t, w);
    wchar_t *wr = wrap_for(t, w);
    HWND c = ctl(L"STATIC", wr ? wr : t, SS_LEFT | SS_NOPREFIX, S(16), vd.y, w, h, 0);
    free(wr);
    vd.y += h + S(6);
    return c;
}

int vd_open(void) { return vd.win != NULL; }
int vd_state(void) { return vd.win ? vd.kind : 0; }
const wchar_t *vd_last_word(void) { return vd.last; }
void vd_set_dpi(int dpi) { vd.dpi = dpi; }

static void free_lines(void) { int i; for (i = 0; i < vd.nlines; i++) free(vd.lines[i]); vd.nlines = 0; }

void vd_close(void)
{
    if (!vd.win) return;
    if (!st_active() && vd.frame) EnableWindow(vd.frame, TRUE);
    DestroyWindow(vd.win);
    vd.win = vd.name = vd.over_warn = vd.warn_h = vd.ok = vd.cancel = vd.fix = vd.text = vd.banner = vd.banner_bg = vd.report = vd.over = vd.opensum = vd.bak = vd.bak_text = NULL;
    vd.p[0] = vd.p[1] = vd.p[2] = NULL;
    vd.serial++;
    if (!st_active()) app_set_focus(canvas_hwnd());
}

void vd_doc_loading(void) { if (vd.win && vd.kind == 1) vd_close(); }

void vd_reset_result(void)
{
    free_lines();
    free(vd.json); vd.json = NULL;
    vd.last[0] = 0; vd.banner_kind = 0; vd.nnotes = 0; vd.remaining = vd.kept = vd.unverified = vd.saved_ok = vd.passed = vd.nwarn = vd.nfix_pages = vd.nfix_other = vd.nunrel = vd.npics = 0; vd.summary[0] = 0;
    vd.nbak = vd.bak_dropped = 0;
    vd.banner_text[0] = 0; vd.saved_path[0] = 0; vd.report_path[0] = 0; memset(vd.fix_ocr, 0, sizeof vd.fix_ocr);
}

/* 1.0.1: "검증 완료" speaks of the file that was saved. The window opens that file right after the save, and the words stay; with any other file, or none, they go. */
void vd_doc_is(const wchar_t *path)
{
    wchar_t *w = vd.saved_path[0] ? app_utf8_to_w(vd.saved_path) : NULL;
    int same = path && w && !_wcsicmp(path, w);
    free(w);
    if (same) return;
    if (vd.win && vd.kind == 2) vd_close();
    vd_reset_result();
}

void vd_note_warning(int code_id, const wchar_t *text)
{
    (void)code_id;
    if (vd.nnotes < 8) _snwprintf(vd.notes[vd.nnotes++], 400, L"%ls", text);
}

static void add_line(const wchar_t *t) { if (vd.nlines < MAX_LINES) vd.lines[vd.nlines++] = _wcsdup(t); }

/* ------------------------------------------------------------------ the window */

static HWND make_window(const wchar_t *title, int w)
{
    DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN, ex = st_active() ? (WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW) : WS_EX_DLGMODALFRAME;
    vd.dpi = frame_dpi();
    vd.w = S(w);
    vd.y = S(14);
    _snwprintf(vd.title, 80, L"%ls", title);
    vd.win = CreateWindowExW(ex, DLG_CLASS, vd.title, style, -32000, -32000, 100, 100, vd.frame, NULL, GetModuleHandleW(NULL), NULL);
    th_window(vd.win);
    return vd.win;
}

static void finish_window(int primary_id)
{
    RECT rc = {0, 0, vd.w, vd.y}, fr;
    DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN, ex = st_active() ? (WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW) : WS_EX_DLGMODALFRAME;
    int x = -32000, y = -32000;
    th_controls(vd.win);
    AdjustWindowRectEx(&rc, style, FALSE, ex);
    if (!st_active() && GetWindowRect(vd.frame, &fr)) { x = fr.left + ((fr.right - fr.left) - (rc.right - rc.left)) / 2; y = fr.top + ((fr.bottom - fr.top) - (rc.bottom - rc.top)) / 3; }
    SetWindowPos(vd.win, NULL, x, y, rc.right - rc.left, rc.bottom - rc.top, SWP_NOZORDER | SWP_NOACTIVATE);
    ShowWindow(vd.win, st_active() ? SW_SHOWNOACTIVATE : SW_SHOW);
    if (!st_active()) { EnableWindow(vd.frame, FALSE); SetForegroundWindow(vd.win); app_set_focus(GetDlgItem(vd.win, primary_id)); }
}

static void buttons(const wchar_t *ok_text, const wchar_t *cancel_text, int with_fix)
{
    int bw = S(150), gap = S(8), x = vd.w - S(16), cw = S(80);
    vd.ok = vd.fix = vd.cancel = vd.opensum = NULL;
    if (cancel_text) x -= cw + gap;
    /* WP-2.7: the main button is made first, so that Tab goes from left to right as the buttons stand (the audit found Cancel first) */
    if (with_fix) vd.fix = ctl(L"BUTTON", rs(R_V_FIXALL), BS_DEFPUSHBUTTON | WS_TABSTOP, x - S(250), vd.y, S(250), S(28), ID_FIX);
    else vd.ok = ctl(L"BUTTON", ok_text, BS_DEFPUSHBUTTON | WS_TABSTOP, x - bw, vd.y, bw, S(28), IDOK);
    if (cancel_text) vd.cancel = ctl(L"BUTTON", cancel_text, BS_PUSHBUTTON | WS_TABSTOP, vd.w - S(16) - cw, vd.y, cw, S(28), IDCANCEL);
    /* WP-4.1 (C32, design 10.3): the file that was just saved can be handed to SumatraPDF; the button is not made when SumatraPDF is not found, or when the checks failed */
    if (vd.kind == 2 && vd.saved_ok && vd.saved_path[0] && vd.banner_kind != BN_FAIL && bridge_sumatra_path()[0])
        vd.opensum = ctl(L"BUTTON", rs(R_V_OPENSUM), BS_PUSHBUTTON | WS_TABSTOP, S(16), vd.y, S(170), S(28), ID_OPENSUM);
    vd.y += S(28) + S(14);
}

/* ------------------------------------------------------------------ the confirmation (6.7) */

static void over_changed(void)
{
    int on = vd.over && SendMessageW(vd.over, BM_GETCHECK, 0, 0) == BST_CHECKED;
    if (vd.name) { EnableWindow(vd.name, !on); if (on) SetWindowTextW(vd.name, vd.orig_name); }
    if (vd.over_warn) ShowWindow(vd.over_warn, on ? SW_SHOWNA : SW_HIDE);
    vd.overwrite = on;
}

static int name_ok(const wchar_t *n)
{
    size_t k;
    if (!n[0] || wcslen(n) > 200) return 0;
    for (k = 0; n[k]; k++) if (wcschr(L"\\/:*?\"<>|", n[k]) || n[k] < 32) return 0;
    return 1;
}

static void confirm_ok(void)
{
    wchar_t n[400], full[1100], dir[1040], *sl;
    int overwrite = vd.over && SendMessageW(vd.over, BM_GETCHECK, 0, 0) == BST_CHECKED, profile = 0;
    int i;
    GetWindowTextW(vd.name, n, 400);
    { size_t l = wcslen(n); while (l && n[l - 1] == L' ') n[--l] = 0; }
    if (!overwrite) {
        if (!name_ok(n)) { err_show("PATH_INVALID", "", NULL, ERR_STATUS); return; }
        { size_t l = wcslen(n); if (l < 4 || _wcsicmp(n + l - 4, L".pdf")) wcscat(n, L".pdf"); }
        _snwprintf(dir, 1040, L"%ls", frame_path());
        sl = wcsrchr(dir, L'\\');
        _snwprintf(full, 1100, L"%.*ls\\%ls", sl ? (int)(sl - dir) : 1, sl ? dir : L".", n);
        if (GetFileAttributesW(full) != INVALID_FILE_ATTRIBUTES) { err_show("TARGET_EXISTS", "", NULL, ERR_STATUS); return; }
    }
    for (i = 0; i < 3; i++) if (vd.p[i] && SendMessageW(vd.p[i], BM_GETCHECK, 0, 0) == BST_CHECKED) profile = i;
    vd.confirms++;
    {
        int report = vd.report && SendMessageW(vd.report, BM_GETCHECK, 0, 0) == BST_CHECKED;
        wchar_t keep[400];
        _snwprintf(keep, 400, L"%ls", n);
        vd_close();
        red_confirm_done(keep, profile, report, overwrite);
    }
}

void vd_confirm(const wchar_t *body, const wchar_t *warn, const wchar_t *target, int profile, int report, int sanitise_only)
{
    wchar_t dir[1040], *sl;
    vd_close();
    if (!make_window(sanitise_only ? rs(R_C_TITLE_SAN) : rs(R_C_TITLE), 500)) return;
    vd.kind = 1; vd.opens++;
    vd.profile = profile; vd.want_report = report; vd.sanitise_only = sanitise_only;
    _snwprintf(vd.body, 700, L"%ls", body);
    _snwprintf(vd.warn, 900, L"%ls", warn ? warn : L"");
    _snwprintf(vd.target, 400, L"%ls", target);
    _snwprintf(dir, 1040, L"%ls", frame_path());
    sl = wcsrchr(dir, L'\\');
    _snwprintf(vd.orig_name, 400, L"%ls", sl ? sl + 1 : dir);
    para(vd.body);
    if (vd.warn[0]) vd.warn_h = para(vd.warn);
    para(rs(R_C_TARGET));
    vd.name = ctl(L"EDIT", vd.target, ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, S(16), vd.y, vd.w - 2 * S(16), S(26), ID_NAME);
    SendMessageW(vd.name, EM_SETLIMITTEXT, 200, 0);
    vd.y += S(34);
    para(rs(R_C_PROFILE));
    vd.p[0] = ctl(L"BUTTON", rs(R_P_SHARE), BS_AUTORADIOBUTTON | WS_GROUP | WS_TABSTOP, S(24), vd.y, vd.w - S(40), S(22), ID_P0); vd.y += S(24);
    vd.p[1] = ctl(L"BUTTON", rs(R_P_FULL), BS_AUTORADIOBUTTON, S(24), vd.y, vd.w - S(40), S(22), ID_P1); vd.y += S(24);
    vd.p[2] = ctl(L"BUTTON", rs(R_P_HITS), BS_AUTORADIOBUTTON, S(24), vd.y, vd.w - S(40), S(22), ID_P2); vd.y += S(28);
    SendMessageW(vd.p[profile < 0 || profile > 2 ? 0 : profile], BM_SETCHECK, BST_CHECKED, 0);
    vd.report = ctl(L"BUTTON", rs(R_C_REPORT), BS_AUTOCHECKBOX | WS_TABSTOP, S(16), vd.y, vd.w - S(32), S(22), ID_REPORT);
    SendMessageW(vd.report, BM_SETCHECK, report ? BST_CHECKED : BST_UNCHECKED, 0);
    vd.y += S(26);
    vd.over = ctl(L"BUTTON", rs(R_C_OVER), BS_AUTOCHECKBOX | WS_TABSTOP, S(16), vd.y, vd.w - S(32), S(22), ID_OVER);
    vd.y += S(26);
    vd.over_warn = para(rs(R_C_OVERWARN));
    ShowWindow(vd.over_warn, SW_HIDE);
    para(rs(R_C_UNDO));
    buttons(sanitise_only ? rs(R_C_OK_SAN) : rs(R_C_OK), rs(R_C_CANCEL), 0);
    vd.overwrite = 0;
    finish_window(IDOK);
}

/* ------------------------------------------------------------------ the verifier's report (the one place that reads its shape) */

static const wchar_t *st_text(const char *s)
{
    return !s ? L"" : !strcmp(s, "pass") ? rs(R_V_ST_PASS) : !strcmp(s, "warn") || !strcmp(s, "warning") ? rs(R_V_ST_WARN) : !strcmp(s, "not_run") ? rs(R_V_ST_NOTRUN) :
           !strcmp(s, "cannot_verify") ? rs(R_V_ST_CANNOT) : rs(R_V_ST_FAIL);
}

static const wchar_t *check_name(int n) { static const int ids[11] = {R_V_C1, R_V_C2, R_V_C3, R_V_C4, R_V_C5, R_V_C6, R_V_C7, R_V_C8, R_V_C9, R_V_C10, R_V_C11}; return n >= 1 && n <= 11 ? rs(ids[n - 1]) : L""; }

/* The object that mk_save writes into its report (WP-1.8): {"target", "saved", "verify": {result "pass"|"fail", passed, remaining (the failures), warnings, kept_by_choice,
 * summary, summary_ko, checks[{id, name, status, failures, warnings}], findings[{check, severity fail|warning|info, page (1-based, absent for the file), where, message, message_ko}]}}.
 * Returns 1 when it was read. The pages with a failing finding are the ones the "mark all remaining" button can work on; the failures outside the pages cannot be marked. */
static int vd_parse(const char *json)
{
    mk_jv *root = json && json[0] ? mk_json_parse(json, strlen(json), NULL, 0) : NULL;
    const mk_jv *v, *checks, *finds, *x;
    size_t i;
    int ok = 0;
    vd.passed = vd.remaining = vd.kept = vd.nfix_pages = vd.nfix_other = vd.nwarn = vd.nunrel = vd.nposs = vd.npics = 0;
    vd.summary[0] = 0;
    if (!root) return 0;
    v = mk_jv_get(root, "verify");
    if (!v) v = root;
    x = mk_jv_get(v, "result");
    if (x && mk_jv_str(x)) { ok = 1; vd.passed = !strcmp(mk_jv_str(x), "pass"); }
    x = mk_jv_get(v, "remaining"); vd.remaining = x ? (int)mk_jv_num(x) : 0;
    x = mk_jv_get(v, "warnings"); vd.nwarn = x ? (int)mk_jv_num(x) : 0;
    x = mk_jv_get(v, "unreliable_pages"); vd.nunrel = x ? (int)mk_jv_size(x) : 0;
    x = mk_jv_get(v, "n_picture_pages"); vd.npics = x ? (int)mk_jv_num(x) : 0;
    x = mk_jv_get(v, "possible"); vd.nposs = x ? (int)mk_jv_num(x) : 0;
    x = mk_jv_get(v, "kept_by_choice"); vd.kept = x ? (int)mk_jv_num(x) : 0;
    x = mk_jv_get(v, ui_is_ko() ? "summary_ko" : "summary");
    if (x && mk_jv_str(x)) { wchar_t *w = app_utf8_to_w(mk_jv_str(x)); _snwprintf(vd.summary, 599, L"%ls", w ? w : L""); free(w); }
    checks = mk_jv_get(v, "checks");
    for (i = 0; checks && i < mk_jv_size(checks); i++) {
        const mk_jv *c = mk_jv_at(checks, i);
        const char *id = mk_jv_str(mk_jv_get(c, "id")), *stt = mk_jv_str(mk_jv_get(c, "status"));
        wchar_t line[300];
        int num = id ? atoi(id + 1) : 0;
        if (stt && !strcmp(stt, "not_run")) continue;                                   // a check with nothing to look at is not a row
        _snwprintf(line, 300, L"%hs  %ls  %ls", id ? id : "", st_text(stt), check_name(num));
        add_line(line);
    }
    finds = mk_jv_get(v, "findings");
    for (i = 0; finds && i < mk_jv_size(finds); i++) {
        const mk_jv *e = mk_jv_at(finds, i), *pg = mk_jv_get(e, "page"), *m = mk_jv_get(e, ui_is_ko() ? "message_ko" : "message");
        const char *sev = mk_jv_str(mk_jv_get(e, "severity")), *ck = mk_jv_str(mk_jv_get(e, "check"));
        wchar_t *w;
        int page = pg ? (int)mk_jv_num(pg) : 0;
        if (!sev || !strcmp(sev, "info") || !m || !mk_jv_str(m)) continue;
        w = app_utf8_to_w(mk_jv_str(m));
        { wchar_t line[460]; _snwprintf(line, 460, L"%ls%ls", !strcmp(sev, "warning") ? L"\u26A0 " : L"\u2716 ", w ? w : L""); add_line(line); }
        free(w);
        if (!strcmp(sev, "fail")) {
            if (page > 0) {
                int k, dup = -1, v10 = ck && !strcmp(ck, "V10");                                      /* C54: a finding of V10 means the text is still readable in a picture: the boxes come from text recognition */
                for (k = 0; k < vd.nfix_pages; k++) if (vd.fix_pages[k] == page) dup = k;
                if (dup >= 0) { if (v10) vd.fix_ocr[dup] = 1; }
                else if (vd.nfix_pages < 64) { vd.fix_ocr[vd.nfix_pages] = v10; vd.fix_pages[vd.nfix_pages++] = page; }
            }
            else vd.nfix_other++;
        }
    }
    mk_jv_free(root);
    return ok;
}

/* ------------------------------------------------------------------ the result dialog */

/* one line of the list box, broken at spaces for its width, with the line ends an EDIT control wants */
static void add_wrapped(wchar_t *all, size_t cap, const wchar_t *line)
{
    wchar_t *w = wrap_for(line, vd.w - 2 * S(16) - S(28)), *p;
    for (p = w; p && *p; p++) {
        size_t l = wcslen(all);
        if (l + 4 >= cap) break;
        if (*p == L'\n') { all[l] = L'\r'; all[l + 1] = L'\n'; all[l + 2] = 0; } else { all[l] = *p; all[l + 1] = 0; }
    }
    free(w);
    if (wcslen(all) + 4 < cap) wcscat(all, L"\r\n");
}

/* 1.0.3: the backup folder still holds the file as it was before the redaction. The person is told and decides: the copy may be the only one of the original. */
static void backups_row(void)
{
    wchar_t t[1100], *w = app_utf8_to_w(vd.orig_path), *sv = app_utf8_to_w(vd.saved_path), *sl = w ? wcsrchr(w, L'\\') : NULL;
    _snwprintf(t, 900, rs(R_V_OLDBAK), vd.nbak, sl ? sl + 1 : (w ? w : L""));
    t[899] = 0;
    if (w && sv && !_wcsicmp(w, sv)) { wcscat(t, L" "); wcscat(t, rs(R_V_OLDBAK_ONLY)); }
    vd.bak_text = para(t);
    vd.bak = ctl(L"BUTTON", rs(R_V_OLDBAK_DEL), BS_PUSHBUTTON | WS_TABSTOP, S(16), vd.y, S(190), S(28), ID_BACKUPS);
    vd.y += S(28) + S(10);
    free(w); free(sv);
}

static DWORD WINAPI backups_main(LPVOID arg)                         /* a disk may be slow: not on the UI thread */
{
    RMsg *m = (RMsg *)arg;
    PurgeStat s;
    settings_backups_of(m->path, 1, &s);
    m->a = s.removed; m->backups = s.failed;
    if (!dt_post_to(pii_hwnd(), WM_MK_RED, m)) free(m);
    return 0;
}

static void backups_delete(void)
{
    RMsg *m = (RMsg *)calloc(1, sizeof *m);
    HANDLE t;
    if (!m) return;
    m->kind = RM_BACKUPS; m->serial = (unsigned)vd.serial;
    snprintf(m->path, sizeof m->path, "%s", vd.orig_path);
    if (!st_active()) app_set_focus(GetDlgItem(vd.win, vd.fix ? ID_FIX : IDOK));
    EnableWindow(vd.bak, FALSE);
    t = CreateThread(NULL, 0, backups_main, m, 0, NULL);
    if (t) CloseHandle(t); else backups_main(m);
}

void vd_on_backups(RMsg *m)
{
    if (m->serial == (unsigned)vd.serial && vd.win && vd.bak) {
        wchar_t t[400], *w;
        vd.bak_dropped += m->a;
        vd.nbak = m->backups;
        if (m->backups) _snwprintf(t, 400, rs(R_V_OLDBAK_LEFT), m->a, m->backups); else _snwprintf(t, 400, rs(R_V_OLDBAK_DONE), vd.bak_dropped);
        w = wrap_for(t, vd.w - 2 * S(16));
        SetWindowTextW(vd.bak_text, w ? w : t);
        free(w);
        if (m->backups) EnableWindow(vd.bak, TRUE); else ShowWindow(vd.bak, SW_HIDE);
    }
    free(m);
}

static void show_result(const char *json, int unverified, int failed)
{
    int bkind, parsed;
    vd_close();
    free_lines();
    vd.unverified = unverified;
    free(vd.json); vd.json = rd_dup(json ? json : "");
    parsed = vd_parse(json);
    if (failed || (parsed && !vd.passed)) {
        bkind = BN_FAIL;
        if (vd.remaining < 1) vd.remaining = 1;
        if (vd.summary[0]) _snwprintf(vd.banner_text, 599, L"%ls", vd.summary); else _snwprintf(vd.banner_text, 200, rs(R_V_FAIL), vd.remaining);
    } else if (unverified) { bkind = BN_AMBER; _snwprintf(vd.banner_text, 200, L"%ls", rs(R_V_NONE)); }
    else if (!parsed) { bkind = BN_AMBER; _snwprintf(vd.banner_text, 200, L"%ls", rs(R_V_BADREPORT)); }
    else if ((vd.nunrel > 0 || vd.nposs > 0 || vd.npics > 0) && vd.summary[0]) {                                      // WP-4.G (RR-3): "verified, but the text of page N cannot be trusted: check it by eye", in amber, never the plain pass
        bkind = BN_AMBER;
        _snwprintf(vd.banner_text, 599, L"%ls", vd.summary);
    }
    else {
        bkind = BN_PASS;
        _snwprintf(vd.banner_text, 200, L"%ls", rs(R_V_PASS));
        if (vd.kept > 0) { wchar_t k[80]; _snwprintf(k, 80, rs(R_V_KEPT), vd.kept); wcscat(vd.banner_text, L" "); wcscat(vd.banner_text, k); }       // "의도적으로 남긴 항목 n개" (5.6)
    }
    vd.banner_kind = bkind;
    _snwprintf(vd.last, 599, L"%ls", vd.banner_text);
    if (!make_window(rs(R_V_TITLE), 520)) return;
    vd.kind = 2; vd.opens++;
    {                                                            /* the coloured band: a plain box behind, the text inset in it (SS_CENTERIMAGE would put a wrapped text on one line) */
        int w = vd.w - 2 * S(16), tht = text_h(vd.banner_text, w - S(24)), h = tht + S(14);
        wchar_t *wr = wrap_for(vd.banner_text, w - S(24));
        if (h < S(34)) h = S(34);
        vd.banner_bg = ctl(L"STATIC", L"", SS_LEFT, S(16), vd.y, w, h, 0);
        vd.banner = ctl(L"STATIC", wr ? wr : vd.banner_text, SS_LEFT | SS_NOPREFIX, S(16) + S(12), vd.y + (h - tht + S(4)) / 2, w - S(24), tht, 0);
        free(wr);
        vd.y += h + S(8);
    }
    if (bkind == BN_PASS) para(rs(R_V_PASS2));
    else if (bkind == BN_AMBER && vd.nunrel > 0 && !unverified) para(rs(R_V_UNREL2));
    else if (bkind == BN_AMBER && vd.nposs > 0 && !unverified) para(rs(R_V_POSS2));
    else if (bkind == BN_AMBER && vd.npics > 0 && !unverified) para(rs(R_V_PICS2));
    else if (bkind == BN_AMBER) para(rs(R_V_NONE2));
    else if (bkind == BN_FAIL && vd.nfix_other > 0 && vd.nfix_pages == 0) para(rs(R_V_NONPAGE));
    if (vd.report_path[0] && !failed) {
        wchar_t *w = app_utf8_to_w(vd.report_path), l[1100], *sl = w ? wcsrchr(w, L'\\') : NULL;
        _snwprintf(l, 1100, rs(R_V_REPORT), sl ? sl + 1 : (w ? w : L""));
        para(l);
        free(w);
    }
    if (vd.saved_path[0] && !failed) {
        wchar_t *w = app_utf8_to_w(vd.saved_path), l[1100], *sl = w ? wcsrchr(w, L'\\') : NULL;
        _snwprintf(l, 1100, rs(R_V_SAVED), sl ? sl + 1 : (w ? w : L""));                  // the file name; the folder is the original's
        para(l);
        free(w);
    }
    if (vd.nbak > 0 && !failed) backups_row();
    {
        wchar_t *all;
        size_t cap = 4096, i;
        int k;
        all = (wchar_t *)calloc(cap, sizeof(wchar_t));
        if (all) {
            for (i = 0; i < (size_t)vd.nlines; i++) add_wrapped(all, cap, vd.lines[i]);
            if (vd.nnotes > 0) {
                wcscat(all, L"\r\n"); wcscat(all, rs(R_V_WARN)); wcscat(all, L":\r\n");
                for (k = 0; k < vd.nnotes; k++) add_wrapped(all, cap, vd.notes[k]);
            }
            if (all[0]) {
                int rows = 0, h;
                { const wchar_t *q; for (q = all; *q; q++) if (*q == L'\n') rows++; }                    /* the lines as they are broken for the box */
                h = S(36 + 17 * (rows > 14 ? 14 : rows));
                vd.text = ctl(L"EDIT", all, ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL | WS_BORDER | WS_TABSTOP, S(16), vd.y, vd.w - 2 * S(16), h, 0);
                vd.y += h + S(10);
            }
            free(all);
        }
    }
    if (bkind == BN_FAIL && vd.nfix_pages > 0 && !vd.standalone) buttons(NULL, rs(R_V_CLOSE), 1); else buttons(rs(R_V_CLOSE), NULL, 0);
    finish_window(vd.fix ? ID_FIX : IDOK);
    frame_status_changed();
}

void vd_on_save(RMsg *m)
{
    if (m->doc != frame_doc()) { free(m->json); free(m); return; }
    snprintf(vd.saved_path, sizeof vd.saved_path, "%s", m->path);
    vd.report_path[0] = 0;
    if (m->ok && m->a) snprintf(vd.report_path, sizeof vd.report_path, "%s", m->msg);
    if (m->ok) {
        vd.saved_ok = 1;
        snprintf(vd.orig_path, sizeof vd.orig_path, "%s", g_report_in);
        vd.nbak = m->backups; vd.bak_dropped = 0;
        show_result(m->json, m->c, 0);
    } else if (m->b) {                                           // the verifier failed: nothing was replaced, the dialog lists what remains (annot_ui.c shows the one-sentence error)
        vd.saved_ok = vd.nbak = 0;
        show_result(m->json, 0, 1);
    }                                                            // any other failure (target exists, locked ...) is shown once by annot_ui.c through err_show
    free(m->json);
    free(m);
}

void vd_feed_report(const char *json, int unverified)
{
    vd.saved_path[0] = 0;
    vd.standalone = vd.nbak = 0;
    show_result(json, unverified, 0);
}

/* The result of 파일 검증… (WP-2.7): the same dialog, but nothing was being saved, so there is no "mark all remaining and apply again" (there is no redaction in progress to extend). */
void vd_feed_standalone(const char *json)
{
    vd.saved_path[0] = 0;
    vd.nbak = 0;
    vd.standalone = 1;
    show_result(json, 0, 0);
}

static void fix_all(void)
{
    int pages[64], ocr[64], n = vd.nfix_pages, i;
    for (i = 0; i < n; i++) { pages[i] = vd.fix_pages[i]; ocr[i] = vd.fix_ocr[i]; }
    vd.fixes++;
    vd_close();
    red_fix_pages(pages, ocr, n);                                   // marks for what remains on those pages, then the same apply again (redact_ui.c)
}

/* ------------------------------------------------------------------ the window procedure, keys, set-up */

static LRESULT CALLBACK dlg_proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_COMMAND: {
        int id = LOWORD(wp), code = HIWORD(wp);
        if (code != BN_CLICKED) return 0;
        if (id == IDOK) { if (vd.kind == 1) confirm_ok(); else vd_close(); }
        else if (id == IDCANCEL) vd_close();
        else if (id == ID_FIX) fix_all();
        else if (id == ID_BACKUPS) backups_delete();
        else if (id == ID_OPENSUM) { wchar_t *w = app_utf8_to_w(vd.saved_path); if (w) bridge_open_in_sumatra(w, canvas_page()); free(w); }
        else if (id == ID_OVER) over_changed();
        return 0;
    }
    case WM_CLOSE: vd_close(); return 0;
    case WM_CTLCOLOREDIT: case WM_CTLCOLORLISTBOX: return th_ctlcolor((HDC)wp, 1);                       /* WP-2.7: the palette */
    case WM_CTLCOLORBTN: return th_ctlcolor((HDC)wp, 0);
    case WM_ERASEBKGND: { RECT rc; GetClientRect(h, &rc); FillRect((HDC)wp, &rc, th_brush(TC_BG)); return 1; }
    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)wp;
        SetBkMode(dc, TRANSPARENT);
        if ((HWND)lp == vd.banner || ((HWND)lp == vd.banner_bg && vd.banner_bg)) {
            SetTextColor(dc, th(vd.banner_kind == BN_PASS ? TC_OK_TEXT : vd.banner_kind == BN_AMBER ? TC_AMBER_TEXT : TC_FAIL_TEXT));
            return (LRESULT)th_brush(vd.banner_kind == BN_PASS ? TC_OK_BG : vd.banner_kind == BN_AMBER ? TC_AMBER_BG : TC_FAIL_BG);
        }
        if ((HWND)lp == vd.warn_h && lp) SetTextColor(dc, th(TC_NOTE_TEXT));                 /* WP-2.7: a note about pictures is a note, not an alarm; the overwrite warning is red */
        else if ((HWND)lp == vd.over_warn && lp) SetTextColor(dc, th(TC_ERR));
        else SetTextColor(dc, th(TC_TEXT));
        return (LRESULT)th_brush(TC_BG);
    }
    default: break;
    }
    return DefWindowProcW(h, m, wp, lp);
}

int vd_msg(MSG *m)
{
    if (!vd.win || st_active()) return 0;
    return IsDialogMessageW(vd.win, m) ? 1 : 0;
}

void vd_init(HWND frame, int dpi)
{
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc; wc.hInstance = GetModuleHandleW(NULL); wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpfnWndProc = dlg_proc; wc.lpszClassName = DLG_CLASS; wc.hbrBackground = (HBRUSH)(INT_PTR)(COLOR_3DFACE + 1);
    RegisterClassExW(&wc);
    vd.frame = frame; vd.dpi = dpi;
}

/* ------------------------------------------------------------------ state file and script commands */

void vd_dump(mk_json_out *j)
{
    int i;
    char *u;
    mk_json_begin_object(j);
    mk_json_kint(j, "state", vd_state());
    mk_json_kint(j, "opens", vd.opens);
    mk_json_kint(j, "confirms", vd.confirms);
    mk_json_kint(j, "fixes", vd.fixes);
    u = app_w_to_utf8(vd.title); mk_json_kstr(j, "title", u ? u : ""); free(u);
    u = app_w_to_utf8(vd.body); mk_json_kstr(j, "body", u ? u : ""); free(u);
    u = app_w_to_utf8(vd.warn); mk_json_kstr(j, "warn", u ? u : ""); free(u);
    if (vd.win && vd.kind == 1 && vd.name) { wchar_t n[400]; GetWindowTextW(vd.name, n, 400); u = app_w_to_utf8(n); mk_json_kstr(j, "target", u ? u : ""); free(u); }
    else mk_json_kstr(j, "target", "");
    mk_json_kint(j, "profile", vd.profile);
    mk_json_kbool(j, "report", vd.report && vd.win && SendMessageW(vd.report, BM_GETCHECK, 0, 0) == BST_CHECKED);
    mk_json_kbool(j, "overwrite", vd.over && vd.win && SendMessageW(vd.over, BM_GETCHECK, 0, 0) == BST_CHECKED);
    mk_json_kbool(j, "overwrite_warning_shown", vd.over_warn && vd.win && IsWindowVisible(vd.over_warn));
    mk_json_kbool(j, "name_enabled", vd.name && vd.win && IsWindowEnabled(vd.name));
    mk_json_kstr(j, "banner", vd.banner_kind == BN_PASS ? "pass" : vd.banner_kind == BN_AMBER ? (vd.unverified ? "unverified" : vd.nunrel > 0 ? "unreliable" : vd.nposs > 0 ? "possible" : vd.npics > 0 ? "pictures" : "unverified") : vd.banner_kind == BN_FAIL ? "fail" : "");
    mk_json_kint(j, "unreliable_pages", vd.nunrel);
    mk_json_kint(j, "possible", vd.nposs);
    mk_json_kint(j, "picture_pages", vd.npics);
    u = app_w_to_utf8(vd.banner_text); mk_json_kstr(j, "banner_text", u ? u : ""); free(u);
    u = app_w_to_utf8(vd.last); mk_json_kstr(j, "last_word", u ? u : ""); free(u);
    mk_json_kint(j, "remaining", vd.remaining);
    mk_json_kint(j, "kept", vd.kept);
    mk_json_kint(j, "warnings", vd.nwarn);
    mk_json_kbool(j, "passed", vd.passed);
    mk_json_kint(j, "fix_pages", vd.nfix_pages);
    mk_json_kint(j, "unfixable", vd.nfix_other);
    { char *u2 = app_w_to_utf8(vd.summary); mk_json_kstr(j, "summary", u2 ? u2 : ""); free(u2); }
    mk_json_kbool(j, "unverified", vd.unverified);
    mk_json_kbool(j, "fix_button", vd.fix != NULL && vd.win && vd.kind == 2);
    mk_json_kbool(j, "sumatra_button", vd.opensum != NULL && vd.win && vd.kind == 2);
    mk_json_kint(j, "old_backups", vd.nbak);
    mk_json_kint(j, "backups_removed", vd.bak_dropped);
    mk_json_kbool(j, "backups_button", vd.bak != NULL && vd.win && IsWindowVisible(vd.bak) && IsWindowEnabled(vd.bak));
    mk_json_kstr(j, "saved_path", vd.saved_path);
    mk_json_kstr(j, "report_path", vd.report_path);
    if (vd.win && vd.banner && vd.kind == 2) {                                                         /* WP-2.9c (C81): the banner's font and the room its wrapped text has */
        wchar_t bt[400] = L"";
        RECT br, bgr = {0, 0, 0, 0};
        TEXTMETRICW tm;
        HDC dc = GetDC(vd.win);
        HFONT bf = ui_drawn_font(vd.win, vd.banner);
        HGDIOBJ old = SelectObject(dc, bf);
        int lines = 1, line_px = 0, font_px = 0;
        const wchar_t *q;
        GetWindowTextW(vd.banner, bt, 400);
        for (q = bt; *q; q++) if (*q == L'\n') lines++;
        if (GetTextMetricsW(dc, &tm)) { line_px = tm.tmHeight + tm.tmExternalLeading; font_px = tm.tmHeight - tm.tmInternalLeading; }
        SelectObject(dc, old);
        ReleaseDC(vd.win, dc);
        GetWindowRect(vd.banner, &br);
        if (vd.banner_bg) GetWindowRect(vd.banner_bg, &bgr);
        mk_json_kint(j, "banner_lines", lines); mk_json_kint(j, "banner_line_px", line_px); mk_json_kint(j, "banner_font_px", font_px);
        mk_json_kint(j, "banner_h", br.bottom - br.top); mk_json_kint(j, "banner_box_h", bgr.bottom - bgr.top);
    }
    mk_json_key(j, "lint");
    if (vd.win) ui_lint(vd.win, j); else mk_json_null(j);
    mk_json_key(j, "lines");
    mk_json_begin_array(j);
    for (i = 0; i < vd.nlines; i++) { u = app_w_to_utf8(vd.lines[i]); mk_json_str(j, u ? u : ""); free(u); }
    mk_json_end_array(j);
    mk_json_key(j, "notes");
    mk_json_begin_array(j);
    for (i = 0; i < vd.nnotes; i++) { u = app_w_to_utf8(vd.notes[i]); mk_json_str(j, u ? u : ""); free(u); }
    mk_json_end_array(j);
    mk_json_end_object(j);
}

static int read_file(const wchar_t *path, char **out)
{
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    LARGE_INTEGER sz;
    DWORD got = 0;
    if (h == INVALID_HANDLE_VALUE) return -1;
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart > (1 << 20)) { CloseHandle(h); return -1; }
    *out = (char *)malloc((size_t)sz.QuadPart + 1);
    if (!*out || !ReadFile(h, *out, (DWORD)sz.QuadPart, &got, NULL)) { CloseHandle(h); free(*out); return -1; }
    CloseHandle(h);
    (*out)[got] = 0;
    return 0;
}

/* red-confirm ok|cancel   red-confirm-set target|overwrite|profile|report <value>   assert-confirm "text"   assert-vd "text"   assert-vd-state N
 * vd-feed <file> [unverified]   (the verifier's answer as a file, for the dialog's data path)   vd-click fix|backups|close */
int vd_selftest(char **t, int n, char *err, size_t cap)
{
    if (!strcmp(t[0], "red-confirm") && n >= 2) {
        if (vd.kind != 1 || !vd.win) { snprintf(err, cap, "the confirmation is not open"); return -1; }
        if (!strcmp(t[1], "ok")) { if (vd.ok) st_send(vd.win, WM_COMMAND, MAKEWPARAM(IDOK, BN_CLICKED), (LPARAM)vd.ok); }
        else vd_close();
        return 1;
    }
    if (!strcmp(t[0], "red-confirm-set") && n >= 3) {
        if (vd.kind != 1 || !vd.win) { snprintf(err, cap, "the confirmation is not open"); return -1; }
        if (!strcmp(t[1], "target")) { wchar_t *w = app_utf8_to_w(t[2]); SetWindowTextW(vd.name, w ? w : L""); free(w); }
        else if (!strcmp(t[1], "overwrite")) { SendMessageW(vd.over, BM_SETCHECK, atoi(t[2]) ? BST_CHECKED : BST_UNCHECKED, 0); over_changed(); }
        else if (!strcmp(t[1], "report")) SendMessageW(vd.report, BM_SETCHECK, atoi(t[2]) ? BST_CHECKED : BST_UNCHECKED, 0);
        else if (!strcmp(t[1], "profile")) { int i; for (i = 0; i < 3; i++) SendMessageW(vd.p[i], BM_SETCHECK, i == atoi(t[2]) ? BST_CHECKED : BST_UNCHECKED, 0); }
        else { snprintf(err, cap, "unknown field %s", t[1]); return -1; }
        return 1;
    }
    if (!strcmp(t[0], "assert-confirm") && n >= 2) {
        wchar_t *w = app_utf8_to_w(t[1]);
        int ok = vd.win && vd.kind == 1 && w && (wcsstr(vd.body, w) || wcsstr(vd.warn, w));
        free(w);
        if (!ok) { char *u = app_w_to_utf8(vd.body); snprintf(err, cap, "the confirmation says \"%.300s\", want it to contain \"%s\"", u ? u : "", t[1]); free(u); return -1; }
        return 1;
    }
    if (!strcmp(t[0], "assert-vd-state") && n >= 2) {
        if (vd_state() != atoi(t[1])) { snprintf(err, cap, "the dialog state is %d, want %s", vd_state(), t[1]); return -1; }
        return 1;
    }
    if (!strcmp(t[0], "assert-vd") && n >= 2) {
        wchar_t *w = app_utf8_to_w(t[1]);
        int ok = w && vd.win && vd.kind == 2 && (wcsstr(vd.banner_text, w) != NULL), i;
        for (i = 0; w && i < vd.nlines && !ok; i++) if (wcsstr(vd.lines[i], w)) ok = 1;
        for (i = 0; w && i < vd.nnotes && !ok; i++) if (wcsstr(vd.notes[i], w)) ok = 1;
        free(w);
        if (!ok) { char *u = app_w_to_utf8(vd.banner_text); snprintf(err, cap, "the result dialog says \"%.200s\", want it to contain \"%s\"", u ? u : "", t[1]); free(u); return -1; }
        return 1;
    }
    if (!strcmp(t[0], "vd-feed") && n >= 2) {
        wchar_t p[1040];
        char *js = NULL;
        st_resolve(t[1], p, 1040);
        if (read_file(p, &js) != 0) { snprintf(err, cap, "cannot read %s", t[1]); return -1; }
        vd_feed_report(js, n >= 3 && !strcmp(t[2], "unverified"));
        free(js);
        return 1;
    }
    if (!strcmp(t[0], "vd-click") && n >= 2) {
        if (vd.kind != 2 || !vd.win) { snprintf(err, cap, "the result dialog is not open"); return -1; }
        if (!strcmp(t[1], "sumatra")) { if (!vd.opensum) { snprintf(err, cap, "no SumatraPDF button"); return -1; } st_send(vd.win, WM_COMMAND, MAKEWPARAM(ID_OPENSUM, BN_CLICKED), (LPARAM)vd.opensum); }
        else if (!strcmp(t[1], "backups")) { if (!vd.bak) { snprintf(err, cap, "no button for earlier copies"); return -1; } st_send(vd.win, WM_COMMAND, MAKEWPARAM(ID_BACKUPS, BN_CLICKED), (LPARAM)vd.bak); }
        else if (!strcmp(t[1], "fix")) { if (!vd.fix) { snprintf(err, cap, "no fix button"); return -1; } st_send(vd.win, WM_COMMAND, MAKEWPARAM(ID_FIX, BN_CLICKED), (LPARAM)vd.fix); }
        else st_send(vd.win, WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED), (LPARAM)vd.cancel);
        return 1;
    }
    if (!strcmp(t[0], "assert-no-file") && n >= 2) {                                   /* a failed save must leave nothing behind: neither the target nor its temp file */
        wchar_t p[1040];
        st_resolve(t[1], p, 1040);
        if (GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES) { snprintf(err, cap, "%s exists", t[1]); return -1; }
        return 1;
    }
    if (!strcmp(t[0], "assert-file") && n >= 2) {
        wchar_t p[1040];
        st_resolve(t[1], p, 1040);
        if (GetFileAttributesW(p) == INVALID_FILE_ATTRIBUTES) { snprintf(err, cap, "%s does not exist", t[1]); return -1; }
        return 1;
    }
    if (!strcmp(t[0], "vd-shot") && n >= 2) { if (vd.win) st_shot(vd.win, t[1]); else { snprintf(err, cap, "no dialog to shoot"); return -1; } return 1; }
    return 0;
}
