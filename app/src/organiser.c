/* organiser.c: the page organiser window (design 6.6, `F4`).
 *
 * What it is. A separate top-level window, owned by the main window, that shows the pages of the open document as thumbnails and edits a PLAN:
 * a list of page references (org_plan.c), exactly the `mk_plan_entry[]` of design 5.10. Nothing happens to the document or the file until Save:
 * Save sends the plan to the doc thread, which applies it with mk_pages_apply (one journal operation) and writes the file with mk_save (4.6), so the
 * saved file equals what the thumbnails showed. When the write fails the apply is undone and the plan stays on screen. After a successful save the
 * main window reopens the file (a new document serial: its page boxes, bitmaps, thumbnails and find results belong to the old pages) and this window
 * starts again from the saved document.
 *
 * Threads (4.2). Everything here is the UI thread. It never calls a core document function: thumbnails (including those of a file that was just
 * added, which the doc thread attaches with mk_pages_attach), the attach, the save and the one-page extract are doc-thread jobs (docthread.c) and
 * their results arrive as WM_MK_ORG_* through the frame. Thumbnails are cached here in a 24 MB LRU cache (4.3) as DIB sections.
 *
 * Interaction (6.6). Click, Ctrl+click, Shift+click, rubber band, Ctrl+A, "범위로 선택…" (`2, 5-7, 13-`). Move by dragging with a blue drop bar and
 * an autoscroll near the top and bottom edges (pdfsam #507), or Ctrl+X / Ctrl+V; copy with Ctrl+C / Ctrl+V; turn with `[` and `]`; Delete removes
 * (dimmed with a cross until save) or, pressed again, restores (so does the round arrow on the page). Files dropped between thumbnails, "PDF 추가…",
 * "빈 쪽", "그림 추가…" insert. Every action is one undo step. Pages of another file carry a coloured strip and the status bar a legend.
 *
 * Self-test (8.5). The window is off-screen and never activated; no timer, capture or dialog is taken. The autoscroll is one function that the
 * timer calls (WM_TIMER) and the script calls the same way (`org-tick`); a drop from Explorer is the script's `org-drop`, which calls what
 * WM_DROPFILES calls. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>

#include "app.h"
#include "org.h"
#include "dialogs.h"
#include "history.h"
#include "red_ui.h"

#include <commctrl.h>
#include <commdlg.h>
#include <imm.h>
#include <shellapi.h>

#define ORG_CLASS     L"MEOK_ORGANISER"
#define VIEW_CLASS    L"MEOK_ORGVIEW"
#define TIMER_SCROLL  0x0A11
#define THUMB_BUDGET  (24u * 1024u * 1024u)
#define MAX_SRC       33                 /* sources 1..32 (core limit) and the document itself as 0 */
#define MAX_BATCH     16
#define MAX_TB        24
#define RANGE_EDIT_ID 7001

/* ------------------------------------------------------------------ texts (kept here: the shared string table is another package's) */

enum { OT_TITLE, OT_ADD_PDF, OT_BLANK, OT_ADD_IMG, OT_UNDO, OT_REDO, OT_ROT_L, OT_ROT_R, OT_DELETE, OT_RANGE, OT_SIZE, OT_BM, OT_SAVE, OT_SAVE_AS, OT_N_PAGES, OT_N_SEL,
       OT_N_DEL, OT_MOVING, OT_E_RANGE, OT_E_NONE, OT_SAVING, OT_WAIT_SAVE, OT_SAVED, OT_NO_CHANGE, OT_WARN_EXIT, OT_ADDING, OT_DIRTY, OT_EXTRACTED, OT_E_SAVE, OT_E_LOCKED, OT_E_DAMAGED,
       OT_F_PDF, OT_F_IMG, OT_E_LIMIT, OT_BLANK_LABEL, OT_SAVE_AS_SUFFIX, OT_EXTRACT, OT_EXTRACT_SUFFIX, OT_E_EXTRACT_NONE, OT__COUNT };
static const wchar_t *const k_tko[OT__COUNT] = {
    [OT_TITLE] = L"쪽 정리 · %ls", [OT_ADD_PDF] = L"PDF 추가…", [OT_BLANK] = L"빈 쪽", [OT_ADD_IMG] = L"그림 추가…", [OT_UNDO] = L"↶", [OT_REDO] = L"↷",
    [OT_ROT_L] = L"⟲ 왼쪽", [OT_ROT_R] = L"⟳ 오른쪽", [OT_DELETE] = L"삭제", [OT_RANGE] = L"범위로 선택…", [OT_SIZE] = L"크기",
    [OT_BM] = L"파일 이름으로 묶기", [OT_SAVE] = L"저장", [OT_SAVE_AS] = L"다른 이름으로…", [OT_N_PAGES] = L"%d쪽", [OT_N_SEL] = L"%d쪽 선택",
    [OT_N_DEL] = L"%d쪽 삭제 예정", [OT_MOVING] = L"%d쪽 이동", [OT_E_RANGE] = L"범위를 확인하세요 (예: 2, 5-7, 13-). 1 - %d쪽 안에서 입력합니다.",
    [OT_E_NONE] = L"남는 쪽이 없어 저장할 수 없습니다. 삭제를 취소하거나 쪽을 추가하세요.", [OT_SAVING] = L"저장하는 중…", [OT_WAIT_SAVE] = L"저장하는 중입니다. 저장이 끝난 뒤에 닫으세요.", [OT_SAVED] = L"저장했습니다: %ls (%d쪽)",
    [OT_NO_CHANGE] = L"저장할 변경이 없습니다.", [OT_WARN_EXIT] = L"저장하지 않은 변경이 있습니다. 닫으려면 한 번 더 누르세요.", [OT_ADDING] = L"쪽을 추가하는 중…",
    [OT_DIRTY] = L"● 쪽 정리: 저장 안 됨", [OT_EXTRACTED] = L"%d쪽을 저장했습니다: %ls", [OT_E_SAVE] = L"저장하지 못했습니다.",
    [OT_E_LOCKED] = L"다른 프로그램이 이 파일을 쓰고 있어 저장하지 못했습니다. 그 프로그램에서 파일을 닫거나 다른 이름으로 저장하세요.",
    [OT_E_DAMAGED] = L"파일이 손상되어 일부만 읽었습니다. 원본은 그대로 두고, 저장할 때는 새 파일로 저장합니다. 「다른 이름으로…」를 누르세요.",
    [OT_F_PDF] = L"PDF 파일", [OT_F_IMG] = L"그림 파일", [OT_E_LIMIT] = L"한 번에 %d개까지만 추가할 수 있습니다.", [OT_BLANK_LABEL] = L"빈 쪽", [OT_SAVE_AS_SUFFIX] = L"_정리",
    [OT_EXTRACT] = L"선택한 쪽만 새 파일로…", [OT_EXTRACT_SUFFIX] = L"_추출",
    [OT_E_EXTRACT_NONE] = L"뽑을 쪽이 없습니다. 쪽을 하나 이상 고른 뒤 다시 누르세요(범위로 선택… 도 쓸 수 있습니다).",
};
static const wchar_t *const k_ten[OT__COUNT] = {
    [OT_TITLE] = L"Organise pages · %ls", [OT_ADD_PDF] = L"Add PDF…", [OT_BLANK] = L"Blank page", [OT_ADD_IMG] = L"Add picture…", [OT_UNDO] = L"↶", [OT_REDO] = L"↷",
    [OT_ROT_L] = L"⟲ Left", [OT_ROT_R] = L"⟳ Right", [OT_DELETE] = L"Remove", [OT_RANGE] = L"Select range…", [OT_SIZE] = L"Size",
    [OT_BM] = L"Group bookmarks by file", [OT_SAVE] = L"Save", [OT_SAVE_AS] = L"Save as…", [OT_N_PAGES] = L"%d pages", [OT_N_SEL] = L"%d selected",
    [OT_N_DEL] = L"%d to be removed", [OT_MOVING] = L"Move %d", [OT_E_RANGE] = L"Check the range (for example 2, 5-7, 13-). Use pages 1 to %d.",
    [OT_E_NONE] = L"No page would be left, so nothing can be saved. Restore a page or add one.", [OT_SAVING] = L"Saving…", [OT_WAIT_SAVE] = L"Saving. Close it when the save has finished.", [OT_SAVED] = L"Saved: %ls (%d pages)",
    [OT_NO_CHANGE] = L"There is nothing to save.", [OT_WARN_EXIT] = L"There are unsaved changes. Close again to discard them.", [OT_ADDING] = L"Adding pages…",
    [OT_DIRTY] = L"● Page changes not saved", [OT_EXTRACTED] = L"Saved %d page(s): %ls", [OT_E_SAVE] = L"Not saved.",
    [OT_E_LOCKED] = L"The file is in use by another program, so it was not saved. Close it there or save under another name.",
    [OT_E_DAMAGED] = L"The file is damaged and was partly recovered. The original stays as it is; saving writes a new file. Choose \"Save as…\".",
    [OT_F_PDF] = L"PDF files", [OT_F_IMG] = L"Pictures", [OT_E_LIMIT] = L"At most %d files can be added at once.", [OT_BLANK_LABEL] = L"Blank", [OT_SAVE_AS_SUFFIX] = L"_organised",
    [OT_EXTRACT] = L"Save selected pages as…", [OT_EXTRACT_SUFFIX] = L"_extract",
    [OT_E_EXTRACT_NONE] = L"No page to extract. Select one or more pages, then press it again (Select range… also works).",
};
static const wchar_t *TX(int id) { return ui_is_ko() ? k_tko[id] : k_ten[id]; }

/* ------------------------------------------------------------------ state */

enum { A_NONE = 0, A_ADD_PDF, A_BLANK, A_ADD_IMG, A_UNDO, A_REDO, A_ROT_L, A_ROT_R, A_DELETE, A_RANGE, A_SIZE_S, A_SIZE_M, A_SIZE_L, A_BM, A_SAVE, A_SAVE_AS,
       A_CUT, A_COPY, A_PASTE, A_SELALL, A_CLOSE, A_EXTRACT, A__COUNT };
static const char *const k_aname[A__COUNT] = {"", "add-pdf", "blank", "add-image", "undo", "redo", "rotate-left", "rotate-right", "delete", "range", "size-small",
                                              "size-medium", "size-large", "bookmarks-by-file", "save", "save-as", "cut", "copy", "paste", "select-all", "close", "extract"};
enum { OM_IDLE = 0, OM_PRESS, OM_DRAG, OM_BAND };

typedef struct { int pages; float *wh; wchar_t name[260]; } OSrc;
typedef struct { dt_oitem key; HBITMAP bmp; int w, h; size_t bytes; unsigned long used; } OThumb;
typedef struct { int act, enabled, pressed, primary; wchar_t text[64]; RECT r; } OTb;
typedef struct { int done, ok, src, pages; char code[48], msg[640]; wchar_t name[260]; } OBatchRes;

static struct {
    HWND     frame, view, edit;
    int      open, dpi, size;
    HFONT    font;
    int      tb_h, sb_h, vw, vh, cols, rows, scroll, content_h;
    OPlan    plan;
    OHist    hist;
    OClip    clip;
    OSrc     src[MAX_SRC];
    int      nsrc;
    unsigned doc;
    int      n_doc;
    wchar_t  path[1040];
    int      saving, reloading, warned, bm, range_on, has_foreign, dirty_shown, msg_err, save_as_pending, has_backup_dir;   /* has_backup_dir: a script named a backup folder without a profile (org-backup-dir) */
    wchar_t  msg[420], title[1100];
    OThumb  *th;
    int      nth;
    size_t   tbytes;
    unsigned long tick;
    long     thumbs_in, thumbs_requested;
    int      wheel_acc;                                                  /* the parts of a notch with Ctrl that are not a step yet */
    HDC      tdc, adc, bdc;
    HBITMAP  abmp, aold, bbmp, bold;
    int      bw, bh;
    OTb      tb[MAX_TB], sbtn[2];
    int      ntb, hot, down;
    /* the pointer */
    int      mode, down_idx, down_mods, moved, drop_valid, drop_row, drop_col, drop_slot, vel, drag_n;
    POINT    down_pt, pt;
    int      band_x0, band_y0;
    unsigned char *band_base;
    int      band_keep;
    long     ticks, tick_px;
    /* files being added */
    struct { int active, expect, got, pos, serial; OBatchRes r[MAX_BATCH]; } bt;
    long     n_saves, n_inserts;
    double   paint_ms[4096], frame_ms[4096], t_open, t_ready, open_ms;       /* paint and tick+paint times; the open and the first complete screen of thumbnails */
    long     n_paint, n_frame;
} og;
/* C105 (WP-3.2): zero-initialised, so the state is in .bss and not 'in the file'; its non-zero start values are set by org_init_state(), the first thing mk_app_main_utf8 does. */
void org_init_state(void) { og.size = 1; }

static void focus(HWND h) { if (!st_active() && h) SetFocus(h); }       /* the self-test never takes the keyboard */
static int S(int v) { return MulDiv(v, og.dpi ? og.dpi : 96, 96); }
static int busy(void) { return og.saving || og.bt.active; }
static void say(const wchar_t *text, int err);
static int red_busy_say(void) { if (!red_busy()) return 0; say(ui_w(US_DOC_BUSY), 1); return 1; }     /* 1.0.1: the redaction of the main window comes first, or this save would write it over the original */

/* ------------------------------------------------------------------ geometry */

static int box_w(void) { static const int w[3] = {84, 128, 184}; return S(w[og.size]); }
static int box_h(void) { return box_w() * 142 / 100; }
static int cell_w(void) { return box_w() + S(24); }
static int cell_h(void) { return box_h() + S(24) + S(22); }
static int top_pad(void) { return S(8); }
static int grid_x0(void) { int x = (og.vw - cell_w() * og.cols) / 2; return x < S(4) ? S(4) : x; }

static RECT cell_rect(int i)
{
    RECT r;
    int row = i / og.cols, col = i % og.cols;
    r.left = grid_x0() + col * cell_w();
    r.top = top_pad() + row * cell_h() - og.scroll;
    r.right = r.left + cell_w();
    r.bottom = r.top + cell_h();
    return r;
}

static RECT img_box(int i)
{
    RECT c = cell_rect(i), r;
    r.left = c.left + S(12); r.top = c.top + S(12); r.right = r.left + box_w(); r.bottom = r.top + box_h();
    return r;
}

static int hit_cell(int x, int y)
{
    int col, row, i;
    if (og.cols < 1 || x < grid_x0() || y + og.scroll < top_pad()) return -1;
    col = (x - grid_x0()) / cell_w();
    row = (y + og.scroll - top_pad()) / cell_h();
    i = row * og.cols + col;
    return col < og.cols && i < og.plan.n ? i : -1;
}

static void ent_size(const OEnt *e, float *w, float *h)                 /* displayed size in points, turn applied */
{
    float pw = e->w, ph = e->h;
    if (!e->blank) {
        if (e->src == 0) {
            if ((!canvas_page_size(e->page, &pw, &ph) || pw <= 0) && (!canvas_page_size(0, &pw, &ph) || pw <= 0)) { pw = 595.0f; ph = 842.0f; }
        } else if (e->src < MAX_SRC && og.src[e->src].wh && e->page < og.src[e->src].pages) { pw = og.src[e->src].wh[2 * e->page]; ph = og.src[e->src].wh[2 * e->page + 1]; }
    }
    if (e->rot % 180) { float t = pw; pw = ph; ph = t; }
    *w = pw; *h = ph;
}

static RECT page_rect(int i)                                             /* where the page itself is drawn inside the cell's box */
{
    RECT b = img_box(i), r;
    float w, h, sc;
    int iw, ih;
    ent_size(&og.plan.e[i], &w, &h);
    if (w <= 0 || h <= 0) { w = 595.0f; h = 842.0f; }
    sc = (float)(b.right - b.left) / w < (float)(b.bottom - b.top) / h ? (float)(b.right - b.left) / w : (float)(b.bottom - b.top) / h;
    iw = (int)(w * sc + 0.5f); ih = (int)(h * sc + 0.5f);
    if (iw < 1) iw = 1;
    if (ih < 1) ih = 1;
    r.left = b.left + (b.right - b.left - iw) / 2; r.top = b.top + (b.bottom - b.top - ih) / 2;
    r.right = r.left + iw; r.bottom = r.top + ih;
    return r;
}

static RECT restore_rect(int i)                                          /* the round arrow of a removed page */
{
    RECT b = img_box(i), r;
    r.right = b.right - S(4); r.left = r.right - S(28); r.top = b.top + S(4); r.bottom = r.top + S(28);
    return r;
}

static void scroll_to(int y);

static void reveal(int i)
{
    RECT c;
    int y;
    if (i < 0 || i >= og.plan.n || og.cols < 1) return;
    c = cell_rect(i);
    y = og.scroll;
    if (c.top < 0) y += c.top - top_pad();
    else if (c.bottom > og.vh) y += c.bottom - og.vh + top_pad();
    if (y != og.scroll) scroll_to(y);
}

/* ------------------------------------------------------------------ thumbnails: the cache (24 MB, LRU) and the requests */

static dt_oitem key_of(const OEnt *e)
{
    dt_oitem k;
    memset(&k, 0, sizeof k);
    k.doc = og.doc; k.src = e->src; k.page = e->page; k.rot = e->rot; k.fw = box_w(); k.fh = box_h();
    return k;
}

static OThumb *th_find(const dt_oitem *k)
{
    int i;
    for (i = 0; i < og.nth; i++) {
        const dt_oitem *c = &og.th[i].key;
        if (c->src == k->src && c->page == k->page && c->rot == k->rot && c->fw == k->fw && c->fh == k->fh) { og.th[i].used = ++og.tick; return &og.th[i]; }
    }
    return NULL;
}

static void th_clear(void)
{
    int i;
    for (i = 0; i < og.nth; i++) DeleteObject(og.th[i].bmp);
    free(og.th);
    og.th = NULL;
    og.nth = 0;
    og.tbytes = 0;
}

static size_t th_budget(void)                                             /* 1.1: at least what the window shows (and as much again): on a large screen the pages in view threw each other out */
{
    size_t need = (size_t)(og.vh / cell_h() + 4) * (size_t)(og.cols > 0 ? og.cols : 1) * (size_t)box_w() * (size_t)box_h() * 4 * 2;
    return need > THUMB_BUDGET ? need : THUMB_BUDGET;
}

static void th_put(dt_obitmap *m)
{
    BITMAPINFO bi;
    void *bits = NULL;
    HBITMAP b;
    OThumb *t, *nt;
    OThumb *old = th_find(&m->key);
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = m->w;
    bi.bmiHeader.biHeight = -m->h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    b = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!b || !bits) { if (b) DeleteObject(b); return; }
    memcpy(bits, m->bgra, (size_t)m->w * (size_t)m->h * 4);
    if (old) { og.tbytes -= old->bytes; DeleteObject(old->bmp); t = old; }
    else {
        nt = (OThumb *)realloc(og.th, (size_t)(og.nth + 1) * sizeof *nt);
        if (!nt) { DeleteObject(b); return; }
        og.th = nt;
        t = &og.th[og.nth++];
    }
    t->key = m->key; t->bmp = b; t->w = m->w; t->h = m->h; t->bytes = (size_t)m->w * (size_t)m->h * 4; t->used = ++og.tick;
    og.tbytes += t->bytes;
    while (og.tbytes > th_budget() && og.nth > 1) {                      /* least recently drawn first */
        int i, worst = 0;
        for (i = 1; i < og.nth; i++) if (og.th[i].used < og.th[worst].used) worst = i;
        og.tbytes -= og.th[worst].bytes;
        DeleteObject(og.th[worst].bmp);
        og.th[worst] = og.th[--og.nth];
    }
}

static int first_visible(void) { return og.cols < 1 ? 0 : ((og.scroll > top_pad() ? og.scroll - top_pad() : 0) / cell_h()) * og.cols; }

static int visible_missing(int *visible)                                  /* pages on the screen (and one row more) that have no thumbnail yet */
{
    int a = first_visible(), b = a + og.cols * ((og.vh + cell_h() - 1) / cell_h() + 1), i, miss = 0, vis = 0;
    for (i = a; i < b && i < og.plan.n; i++) {
        dt_oitem k;
        if (og.plan.e[i].blank) continue;
        vis++;
        k = key_of(&og.plan.e[i]);
        if (!th_find(&k)) miss++;
    }
    if (visible) *visible = vis;
    return miss;
}

static void request_thumbs(void)
{
    dt_oitem *it;
    int *idx, n = 0, r0, r1, a, b, i, centre;
    if (!og.open || og.cols < 1 || og.plan.n < 1 || !og.frame) return;
    r0 = (og.scroll > top_pad() ? (og.scroll - top_pad()) / cell_h() : 0) - 1;
    r1 = (og.scroll + og.vh) / cell_h() + 1;
    if (r0 < 0) r0 = 0;
    a = r0 * og.cols;
    b = (r1 + 1) * og.cols - 1;
    if (b >= og.plan.n) b = og.plan.n - 1;
    centre = ((og.scroll + og.vh / 2) / cell_h()) * og.cols + og.cols / 2;
    it = (dt_oitem *)malloc((size_t)(b - a + 2) * sizeof *it); idx = (int *)malloc((size_t)(b - a + 2) * sizeof *idx);
    if (!it || !idx) { free(it); free(idx); return; }
    for (i = a; i <= b; i++) {                                             /* 1.1: all of them: after the first 64 the rest of a large window stayed blank until something was scrolled */
        dt_oitem k;
        int j, dup = 0;
        if (og.plan.e[i].blank) continue;
        k = key_of(&og.plan.e[i]);
        if (th_find(&k)) continue;
        for (j = 0; j < n; j++) if (it[j].src == k.src && it[j].page == k.page && it[j].rot == k.rot) dup = 1;
        if (dup) continue;
        it[n] = k; idx[n] = i; n++;
    }
    for (i = 1; i < n; i++) {                                              /* nearest to the middle of the view first */
        dt_oitem t = it[i];
        int ti = idx[i], q = i - 1;
        while (q >= 0 && abs(idx[q] - centre) > abs(ti - centre)) { it[q + 1] = it[q]; idx[q + 1] = idx[q]; q--; }
        it[q + 1] = t; idx[q + 1] = ti;
    }
    og.thumbs_requested += n;
    dt_org_set_thumbs(it, n, og.doc);
    free(it); free(idx);
}

/* ------------------------------------------------------------------ layout and scrolling */

static void update_bar(void)
{
    SCROLLINFO si;
    if (!og.view) return;
    memset(&si, 0, sizeof si);
    si.cbSize = sizeof si;
    si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS | SIF_DISABLENOSCROLL;
    si.nMin = 0;
    si.nMax = og.content_h > 0 ? og.content_h - 1 : 0;
    si.nPage = (UINT)(og.vh > 0 ? og.vh : 1);
    si.nPos = og.scroll;
    SetScrollInfo(og.view, SB_VERT, &si, TRUE);
}

static void relayout(void)
{
    RECT rc;
    int mx;
    if (!og.view) return;
    GetClientRect(og.view, &rc);
    og.vw = rc.right; og.vh = rc.bottom;
    og.cols = (og.vw - S(8)) / cell_w();
    if (og.cols < 1) og.cols = 1;
    og.rows = (og.plan.n + og.cols - 1) / og.cols;
    og.content_h = og.rows * cell_h() + 2 * top_pad();
    mx = og.content_h - og.vh;
    if (mx < 0) mx = 0;
    if (og.scroll > mx) og.scroll = mx;
    if (og.scroll < 0) og.scroll = 0;
    update_bar();
}

static void scroll_to(int y)
{
    int mx = og.content_h - og.vh;
    if (mx < 0) mx = 0;
    if (y > mx) y = mx;
    if (y < 0) y = 0;
    if (y == og.scroll) return;
    og.scroll = y;
    update_bar();
    InvalidateRect(og.view, NULL, FALSE);
    request_thumbs();
}

static void set_size(int idx)                                             /* the thumbnail size; the first visible page stays first */
{
    int first = first_visible();
    if (idx < 0 || idx > 2 || idx == og.size) return;
    og.size = idx;
    relayout();
    og.scroll = (first / og.cols) * cell_h();
    relayout();
    update_bar();
    InvalidateRect(og.view, NULL, FALSE);
    request_thumbs();
}

/* ------------------------------------------------------------------ state: dirty flag, title, toolbar, status */

static COLORREF src_colour(int id)
{
    static const COLORREF c[8] = {RGB(0x4E, 0x79, 0xA7), RGB(0xF2, 0x8E, 0x2B), RGB(0x59, 0xA1, 0x4F), RGB(0xB0, 0x7A, 0xA1), RGB(0xE1, 0x57, 0x59),
                                  RGB(0x76, 0xB7, 0xB2), RGB(0xED, 0xC9, 0x48), RGB(0x9C, 0x75, 0x5F)};
    return c[(id < 0 ? 0 : id) % 8];
}

static int is_dirty(void) { return og.open && (!op_identity(&og.plan, og.n_doc) || (og.bm && og.has_foreign)); }

static const wchar_t *base_name(const wchar_t *p)
{
    const wchar_t *b = wcsrchr(p, L'\\'), *c = wcsrchr(p, L'/');
    if (c && (!b || c > b)) b = c;
    return b ? b + 1 : p;
}

static void tb_add(int *x, int act, const wchar_t *text, int enabled, int pressed, int minw, HDC dc)
{
    OTb *t;
    SIZE sz = {0, 0};
    int w, bh;
    if (og.ntb >= MAX_TB) return;
    t = &og.tb[og.ntb++];
    memset(t, 0, sizeof *t);
    t->act = act; t->enabled = enabled; t->pressed = pressed;
    _snwprintf(t->text, 64, L"%ls", text ? text : L"");
    if (t->text[0]) GetTextExtentPoint32W(dc, t->text, (int)wcslen(t->text), &sz);
    w = act < 0 ? S(12) : sz.cx + 2 * S(10);
    if (act >= 0 && w < S(minw)) w = S(minw);
    bh = og.tb_h - 2 * S(4);
    t->r.left = *x; t->r.right = *x + w; t->r.top = (og.tb_h - bh) / 2; t->r.bottom = t->r.top + bh;
    *x += w + S(2);
}

static void tb_build(void)
{
    HDC dc;
    HGDIOBJ old;
    int x = S(6), idle, kept, nsel, i;
    og.ntb = 0;
    if (!og.frame || !og.font) return;
    dc = GetDC(og.frame);
    if (!dc) return;
    old = SelectObject(dc, og.font);
    idle = !busy();
    nsel = op_nsel(&og.plan);
    kept = op_kept(&og.plan);
    tb_add(&x, A_ADD_PDF, TX(OT_ADD_PDF), idle, 0, 26, dc);
    tb_add(&x, A_BLANK, TX(OT_BLANK), idle, 0, 26, dc);
    tb_add(&x, A_ADD_IMG, TX(OT_ADD_IMG), idle, 0, 26, dc);
    tb_add(&x, -1, NULL, 0, 0, 0, dc);
    tb_add(&x, A_UNDO, TX(OT_UNDO), idle && og.hist.nu > 0, 0, 30, dc);
    tb_add(&x, A_REDO, TX(OT_REDO), idle && og.hist.nr > 0, 0, 30, dc);
    tb_add(&x, -1, NULL, 0, 0, 0, dc);
    tb_add(&x, A_ROT_L, TX(OT_ROT_L), idle && nsel > 0, 0, 26, dc);
    tb_add(&x, A_ROT_R, TX(OT_ROT_R), idle && nsel > 0, 0, 26, dc);
    tb_add(&x, A_DELETE, TX(OT_DELETE), idle && nsel > 0, 0, 26, dc);
    tb_add(&x, -1, NULL, 0, 0, 0, dc);
    tb_add(&x, A_RANGE, TX(OT_RANGE), idle, og.range_on, og.range_on ? 180 : 26, dc);
    tb_add(&x, A_EXTRACT, TX(OT_EXTRACT), idle && nsel > 0, 0, 26, dc);                        /* WP-2.7 (C40): 쪽 ▸ 쪽 추출… opens this window with the range box ready */
    tb_add(&x, -1, NULL, 0, 0, 0, dc);
    tb_add(&x, A_NONE, TX(OT_SIZE), 0, 0, 0, dc);
    tb_add(&x, A_SIZE_S, L"▂", 1, og.size == 0, 28, dc);
    tb_add(&x, A_SIZE_M, L"▃", 1, og.size == 1, 28, dc);
    tb_add(&x, A_SIZE_L, L"▅", 1, og.size == 2, 28, dc);
    if (og.has_foreign) { tb_add(&x, -1, NULL, 0, 0, 0, dc); tb_add(&x, A_BM, TX(OT_BM), idle, og.bm, 26, dc); }
    /* the two buttons of the status bar, right aligned */
    {
        int w1, w2, y0 = S(4), y1;
        SIZE a = {0, 0}, b = {0, 0};
        GetTextExtentPoint32W(dc, TX(OT_SAVE), (int)wcslen(TX(OT_SAVE)), &a);
        GetTextExtentPoint32W(dc, TX(OT_SAVE_AS), (int)wcslen(TX(OT_SAVE_AS)), &b);
        w1 = a.cx + 2 * S(18); w2 = b.cx + 2 * S(14);
        y1 = og.sb_h - S(4);
        memset(og.sbtn, 0, sizeof og.sbtn);
        og.sbtn[1].act = A_SAVE; og.sbtn[1].primary = 1; og.sbtn[1].enabled = idle && is_dirty() && kept > 0;
        og.sbtn[0].act = A_SAVE_AS; og.sbtn[0].enabled = idle && kept > 0;
        _snwprintf(og.sbtn[0].text, 64, L"%ls", TX(OT_SAVE_AS));
        _snwprintf(og.sbtn[1].text, 64, L"%ls", TX(OT_SAVE));
        {
            RECT rc;
            int right;
            GetClientRect(og.frame, &rc);
            right = rc.right - S(8);
            og.sbtn[1].r.right = right; og.sbtn[1].r.left = right - w1;
            og.sbtn[0].r.right = og.sbtn[1].r.left - S(6); og.sbtn[0].r.left = og.sbtn[0].r.right - w2;
            og.sbtn[0].r.top = og.sbtn[1].r.top = rc.bottom - og.sb_h + y0; og.sbtn[0].r.bottom = og.sbtn[1].r.bottom = rc.bottom - og.sb_h + y1;
        }
    }
    SelectObject(dc, old);
    ReleaseDC(og.frame, dc);
    for (i = 0; i < og.ntb; i++) if (og.tb[i].act == A_RANGE && og.edit) {                 /* the range box sits where the button is while it is on */
        RECT r = og.tb[i].r;
        if (og.range_on) {
            int h = r.bottom - r.top - S(6);
            MoveWindow(og.edit, r.left + S(4), r.top + S(3), r.right - r.left - S(8), h, TRUE);
            if (!IsWindowVisible(og.edit)) ShowWindow(og.edit, SW_SHOWNA);
        } else if (IsWindowVisible(og.edit)) ShowWindow(og.edit, SW_HIDE);
    }
}

static void dirty_notice(int on)                                          /* the main window says it too, and keeps any other notice it has */
{
    wchar_t l[512], r[512];
    og.dirty_shown = on;
    frame_status_texts(l, r, 512);
    if (on) frame_notice(TX(OT_DIRTY)); else if (!wcscmp(l, TX(OT_DIRTY))) frame_notice(L"");
}

static void update_state(void)
{
    int dirty;
    wchar_t t[1100];
    if (!og.open || !og.frame) return;
    og.has_foreign = 0;
    {
        int i;
        for (i = 0; i < og.plan.n; i++) if (og.plan.e[i].src != 0) { og.has_foreign = 1; break; }
    }
    dirty = is_dirty();
    _snwprintf(t, 1100, TX(OT_TITLE), base_name(og.path));
    if (dirty) wcscat(t, L" ●");
    if (wcscmp(t, og.title)) { wcscpy(og.title, t); SetWindowTextW(og.frame, t); }
    if (dirty != og.dirty_shown) dirty_notice(dirty);
    tb_build();
    InvalidateRect(og.frame, NULL, FALSE);
}

static void say(const wchar_t *text, int err)
{
    _snwprintf(og.msg, 420, L"%ls", text ? text : L"");
    og.msg_err = err;
    if (og.frame) update_state();
}

/* ------------------------------------------------------------------ the plan as text (script asserts, state file) */

static void ent_token(const OEnt *e, wchar_t *tok)                        /* "5", "5r90", "~5", "s1:2", "blank" (the CLI's plan echo, with ~ for a removed page) */
{
    int n = 0;
    if (e->removed) tok[n++] = L'~';
    if (e->blank) n += _snwprintf(tok + n, 24, L"blank");
    else if (e->src == 0) n += _snwprintf(tok + n, 24, L"%d", e->page + 1);
    else n += _snwprintf(tok + n, 24, L"s%d:%d", e->src, e->page + 1);
    if (e->rot) n += _snwprintf(tok + n, 8, L"r%d", e->rot);
    tok[n] = 0;
}

static void plan_string(wchar_t *out, size_t cap)
{
    int i;
    size_t k = 0;
    out[0] = 0;
    for (i = 0; i < og.plan.n && k + 24 < cap; i++) {
        wchar_t tok[40];
        ent_token(&og.plan.e[i], tok);
        k += (size_t)_snwprintf(out + k, cap - k, L"%ls%ls", i ? L" " : L"", tok);
    }
}

static void sel_string(wchar_t *out, size_t cap)
{
    int i = 0;
    size_t k = 0;
    out[0] = 0;
    while (i < og.plan.n && k + 24 < cap) {
        int j;
        if (!og.plan.e[i].sel) { i++; continue; }
        for (j = i; j + 1 < og.plan.n && og.plan.e[j + 1].sel; j++) {}
        k += (size_t)(j > i ? _snwprintf(out + k, cap - k, L"%ls%d-%d", k ? L"," : L"", i + 1, j + 1) : _snwprintf(out + k, cap - k, L"%ls%d", k ? L"," : L"", i + 1));
        i = j + 1;
    }
}

/* ------------------------------------------------------------------ actions: each one is one undo step */

static void after_change(void)
{
    relayout();
    InvalidateRect(og.view, NULL, FALSE);
    request_thumbs();
    og.warned = 0;
    og.msg[0] = 0;                                                              /* an earlier message is about an earlier action */
    update_state();
}

static void commit(OSnap *b, const char *title)
{
    oh_commit(&og.hist, b, &og.plan, title);
    after_change();
}

static void act_delete(void) { OSnap *b = oh_begin(&og.plan); op_toggle_remove(&og.plan); commit(b, "remove"); }
static void act_rotate(int d) { OSnap *b = oh_begin(&og.plan); op_rotate(&og.plan, d); commit(b, d < 0 ? "rotate-left" : "rotate-right"); }
static void act_cut(void) { OSnap *b = oh_begin(&og.plan); op_cut(&og.plan, &og.clip); commit(b, "cut"); }
static void act_copy(void) { op_copy(&og.plan, &og.clip); update_state(); }
static void act_paste(void) { OSnap *b = oh_begin(&og.plan); op_paste(&og.plan, &og.clip); commit(b, "paste"); if (og.plan.focus >= 0) reveal(og.plan.focus); }

static void act_restore(int i) { OSnap *b = oh_begin(&og.plan); op_set_removed(&og.plan, i, 0); commit(b, "restore"); }

static void act_undo(void) { if (oh_undo(&og.hist, &og.plan)) { after_change(); if (og.plan.focus >= 0) reveal(og.plan.focus); } }
static void act_redo(void) { if (oh_redo(&og.hist, &og.plan)) { after_change(); if (og.plan.focus >= 0) reveal(og.plan.focus); } }

static void act_select_all(void) { op_select_all(&og.plan); InvalidateRect(og.view, NULL, FALSE); update_state(); }

static void act_blank(int pos)
{
    OEnt e;
    OSnap *b;
    float w = 595.0f, h = 842.0f;
    int nb = pos > 0 ? pos - 1 : pos < og.plan.n ? pos : -1;                  /* the page before, else the page after: the new page takes its size */
    memset(&e, 0, sizeof e);
    if (nb >= 0 && nb < og.plan.n) ent_size(&og.plan.e[nb], &w, &h);
    e.blank = 1; e.w = w; e.h = h;
    b = oh_begin(&og.plan);
    op_insert(&og.plan, &e, 1, pos);
    commit(b, "blank");
    reveal(pos);
}

static void do_range_open(void);

static void do_action(int act);

/* Files being added (the open dialog, a drop, the script). The doc thread attaches each one and answers with its page sizes; when all have answered
 * the pages go into the plan in ONE undo step. */
static void begin_insert(wchar_t **paths, int n, int pos)
{
    int i;
    if (busy() || n < 1) return;
    if (n > MAX_BATCH) { wchar_t m[120]; _snwprintf(m, 120, TX(OT_E_LIMIT), MAX_BATCH); say(m, 1); return; }      /* 1.0.3: none of them, and it says so; the first 16 went in and the others were dropped without a word */
    memset(&og.bt, 0, sizeof og.bt);
    og.bt.active = 1; og.bt.expect = n; og.bt.pos = pos; og.bt.serial = (int)(++og.n_inserts % 100000);
    for (i = 0; i < n; i++) {
        char *u = app_w_to_utf8(paths[i]);
        _snwprintf(og.bt.r[i].name, 260, L"%ls", base_name(paths[i]));
        if (u) dt_org_attach(u, og.doc, og.bt.serial * 100 + i);
        free(u);
    }
    say(TX(OT_ADDING), 0);
}

static void attach_error_text(const dt_oattached *a, const wchar_t *name, wchar_t *out, size_t n)
{
    const wchar_t *base;
    wchar_t *detail = NULL, buf[640];
    const char *c = a->code;
    if (!strcmp(c, "NOT_PDF")) base = ui_w(US_ERR_NOT_PDF);
    else if (!strcmp(c, "PASSWORD_REQUIRED")) base = ui_w(US_ERR_PW_NEED);
    else if (!strcmp(c, "PASSWORD_WRONG")) base = ui_w(US_ERR_PW_WRONG);
    else if (!strcmp(c, "FILE_NOT_FOUND")) base = ui_w(US_ERR_NOTFOUND);
    else if (!strcmp(c, "FILE_LOCKED")) base = ui_w(US_ERR_LOCKED);
    else if (!strcmp(c, "DAMAGED")) base = ui_w(US_ERR_DAMAGED);
    else if (!strcmp(c, "SOURCE_RESTRICTED") && err_text(c)) base = err_text(c);                      /* WP-2.9 (C85): cause and fix from the one table */
    else if (!strcmp(c, "FILE_TOO_LARGE")) base = ui_w(US_ERR_BIG);
    else { detail = app_utf8_to_w(a->msg); _snwprintf(buf, 640, L"%ls %ls", ui_w(US_ERR_OTHER), detail ? detail : L""); base = buf; }
    _snwprintf(out, n, L"%ls: %ls", name, base);
    free(detail);
}

static void finish_insert(void)
{
    OEnt *ents;
    int total = 0, i, k = 0;
    wchar_t err[420] = L"";
    for (i = 0; i < og.bt.expect; i++) if (og.bt.r[i].ok) total += og.bt.r[i].pages;
    ents = (OEnt *)calloc((size_t)(total > 0 ? total : 1), sizeof *ents);
    if (ents) {
        for (i = 0; i < og.bt.expect; i++) {
            OBatchRes *r = &og.bt.r[i];
            int p;
            if (!r->ok) continue;
            for (p = 0; p < r->pages; p++) {
                OEnt *e = &ents[k++];
                e->src = r->src; e->page = p;
                e->w = og.src[r->src].wh ? og.src[r->src].wh[2 * p] : 595.0f;
                e->h = og.src[r->src].wh ? og.src[r->src].wh[2 * p + 1] : 842.0f;
            }
        }
        if (k > 0) {
            OSnap *b = oh_begin(&og.plan);
            int pos = og.bt.pos > og.plan.n ? og.plan.n : og.bt.pos;
            op_insert(&og.plan, ents, k, pos);
            commit(b, "insert");
            reveal(pos);
        }
        free(ents);
    }
    for (i = 0; i < og.bt.expect && !err[0]; i++) if (!og.bt.r[i].ok) {
        dt_oattached a;
        memset(&a, 0, sizeof a);
        snprintf(a.code, sizeof a.code, "%s", og.bt.r[i].code);
        snprintf(a.msg, sizeof a.msg, "%s", og.bt.r[i].msg);
        attach_error_text(&a, og.bt.r[i].name, err, 420);
    }
    og.bt.active = 0;
    say(err, err[0] != 0);
}

static void on_attached(dt_oattached *a)
{
    int i = a->tag % 100;
    OBatchRes *r;
    if (!og.open || a->doc != og.doc || !og.bt.active || a->tag / 100 != og.bt.serial || i >= og.bt.expect) {       /* a stale answer: let the doc thread drop the source later */
        free(a->wh); free(a);
        return;
    }
    r = &og.bt.r[i];
    r->done = 1; r->ok = a->ok;
    if (a->ok && a->src > 0 && a->src < MAX_SRC) {
        OSrc *s = &og.src[a->src];
        free(s->wh);
        s->wh = a->wh; a->wh = NULL;
        s->pages = a->pages;
        _snwprintf(s->name, 260, L"%ls", r->name);
        if (a->src > og.nsrc) og.nsrc = a->src;
        r->src = a->src; r->pages = a->pages;
    } else if (a->ok) r->ok = 0;
    snprintf(r->code, sizeof r->code, "%s", a->code);
    snprintf(r->msg, sizeof r->msg, "%s", a->msg);
    free(a->wh); free(a);
    if (++og.bt.got >= og.bt.expect) finish_insert();
}

/* ------------------------------------------------------------------ files: the dialogs (never in the self-test) and the drop */

static int pick_files(int pictures, wchar_t ***out, int *count)
{
    wchar_t *buf = (wchar_t *)calloc(32768, sizeof(wchar_t)), filter[320];
    OPENFILENAMEW ofn;
    int n = 0;
    *out = NULL; *count = 0;
    if (!buf || st_active()) { free(buf); return 0; }
    n = _snwprintf(filter, 320, L"%ls", TX(pictures ? OT_F_IMG : OT_F_PDF));
    filter[n++] = 0;
    n += _snwprintf(filter + n, 320 - (size_t)n, L"%ls", pictures ? L"*.png;*.jpg;*.jpeg;*.tif;*.tiff;*.gif;*.bmp" : L"*.pdf");
    filter[n++] = 0; filter[n] = 0;
    memset(&ofn, 0, sizeof ofn);
    ofn.lStructSize = sizeof ofn;
    ofn.hwndOwner = og.frame;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = buf;
    ofn.nMaxFile = 32768;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_ALLOWMULTISELECT | frame_dialog_flags();
    if (!GetOpenFileNameW(&ofn)) { free(buf); return 0; }
    {
        const wchar_t *p = buf + wcslen(buf) + 1;
        wchar_t **list = (wchar_t **)calloc(MAX_BATCH + 1, sizeof *list);                 /* one more than the limit, so that begin_insert() sees that there are too many */
        if (!list) { free(buf); return 0; }
        if (!*p) { list[n = 0] = _wcsdup(buf); n = 1; }                           /* one file: the whole path */
        else for (n = 0; *p && n <= MAX_BATCH; n++) {
            size_t k = wcslen(buf) + 1 + wcslen(p) + 1;
            list[n] = (wchar_t *)malloc(k * sizeof(wchar_t));
            if (list[n]) _snwprintf(list[n], k, L"%ls\\%ls", buf, p);
            p += wcslen(p) + 1;
        }
        *out = list; *count = n;
    }
    free(buf);
    return *count > 0;
}

static void free_list(wchar_t **l, int n) { int i; if (!l) return; for (i = 0; i < n; i++) free(l[i]); free(l); }

static void add_files(int pictures)
{
    wchar_t **l;
    int n;
    if (busy()) return;
    if (pick_files(pictures, &l, &n)) { begin_insert(l, n, op_insert_pos(&og.plan)); free_list(l, n); }
}

static int slot_at(int x, int y, int *row, int *col)                      /* the gap nearest to a point: its slot index, and where to draw the bar */
{
    int r = og.scroll + y - top_pad() < 0 ? 0 : (y + og.scroll - top_pad()) / cell_h(), c, s, n = og.plan.n;
    double fx = (double)(x - grid_x0()) / (double)cell_w();
    if (r > og.rows - 1) r = og.rows - 1;
    if (r < 0) r = 0;
    c = (int)floor(fx + 0.5);
    if (c < 0) c = 0;
    if (c > og.cols) c = og.cols;
    s = r * og.cols + c;
    if (s >= n) { s = n; if (n > 0) { r = (n - 1) / og.cols; c = (n - 1) % og.cols + 1; } else { r = 0; c = 0; } }
    *row = r; *col = c;
    return s;
}

static void drop_files(wchar_t **paths, int n, int slot) { begin_insert(paths, n, slot < 0 ? op_insert_pos(&og.plan) : slot); }

/* ------------------------------------------------------------------ extract the selected pages into a new file (WP-2.7, C40) */

/* The pages of the plan as a save takes them. sel: only the selected ones. *n: how many. */
static mk_plan_entry *plan_entries(int sel, int *n)
{
    mk_plan_entry *pl = (mk_plan_entry *)calloc((size_t)og.plan.n + 1, sizeof *pl);
    int i, k = 0;
    for (i = 0; pl && i < og.plan.n; i++) {
        const OEnt *e = &og.plan.e[i];
        if (e->removed || (sel && !e->sel)) continue;
        pl[k].src = e->blank ? 0 : e->src;
        pl[k].page = e->blank ? 0 : e->page;
        pl[k].rotate = e->rot;
        pl[k].blank = e->blank;
        if (e->blank) { pl[k].w = e->w; pl[k].h = e->h; }
        k++;
    }
    *n = k;
    return pl;
}

static void act_extract(const wchar_t *given)
{
    mk_plan_entry *pages;
    int n = 0;
    wchar_t file[1040], dir[1040], *dot;
    char *u;
    if (busy() || red_busy_say()) return;
    if (!(pages = plan_entries(1, &n))) { say(err_text("INTERNAL"), 1); return; }      /* 1.1: the pages as the window shows them, turned ones, blank ones and those of added files too; these were left out without a word */
    if (n == 0) { say(TX(OT_E_EXTRACT_NONE), 1); free(pages); return; }
    _snwprintf(file, 1040, L"%ls", base_name(frame_path()));
    dot = wcsrchr(file, L'.');
    if (dot) *dot = 0;
    _snwprintf(file + wcslen(file), 1040 - wcslen(file), L"%ls.pdf", TX(OT_EXTRACT_SUFFIX));
    if (given && given[0]) _snwprintf(file, 1040, L"%ls", given);
    else if (st_active()) { free(pages); return; }
    else {
        OPENFILENAMEW ofn;
        wchar_t filter[160];
        int k = _snwprintf(filter, 160, L"%ls", TX(OT_F_PDF));
        filter[k++] = 0;
        k += _snwprintf(filter + k, 160 - (size_t)k, L"*.pdf");
        filter[k++] = 0; filter[k] = 0;
        memset(&ofn, 0, sizeof ofn);
        ofn.lStructSize = sizeof ofn; ofn.hwndOwner = og.frame; ofn.lpstrFilter = filter; ofn.lpstrFile = file; ofn.nMaxFile = 1040; ofn.lpstrDefExt = L"pdf";
        _snwprintf(dir, 1040, L"%ls", frame_path());
        if (wcsrchr(dir, L'\\')) { *wcsrchr(dir, L'\\') = 0; ofn.lpstrInitialDir = dir; }
        ofn.Flags = OFN_PATHMUSTEXIST | OFN_OVERWRITEPROMPT | OFN_HIDEREADONLY | OFN_EXPLORER | OFN_NOCHANGEDIR | frame_dialog_flags();
        if (!GetSaveFileNameW(&ofn)) { free(pages); return; }
    }
    u = app_w_to_utf8(file);
    if (u) dt_org_extract(pages, n, u, frame_doc(), 2);
    free(u);
    free(pages);
}

/* ------------------------------------------------------------------ save */

static void do_save(int as_new, const wchar_t *given)
{
    wchar_t target[1040];
    mk_plan_entry *pl;
    int k = 0, same, allow, flags, kept = op_kept(&og.plan), red = red_redacted_unsaved(), keep_bak;
    char *u;
    if (busy() || red_busy_say()) return;
    if (kept < 1) { say(TX(OT_E_NONE), 1); return; }
    if (!as_new && !is_dirty() && !red) { say(TX(OT_NO_CHANGE), 0); return; }
    if (!as_new && red) red_new_name_path(target, 1040);                      /* WP-4.8 (C152 / R16): as Ctrl+S: a redaction that is waiting is saved under a new name, never over the original */
    else if (as_new) {
        if (given && given[0]) _snwprintf(target, 1040, L"%ls", given);
        else if (st_active()) return;
        else {
            OPENFILENAMEW ofn;
            wchar_t file[1040], filter[160];
            int n;
            wchar_t *dot;
            _snwprintf(file, 1040, L"%ls", base_name(og.path));
            dot = wcsrchr(file, L'.');
            if (dot) *dot = 0;
            wcscat(file, red ? rs(R_SFX_REDACTED) : TX(OT_SAVE_AS_SUFFIX));
            wcscat(file, L".pdf");
            n = _snwprintf(filter, 160, L"%ls", TX(OT_F_PDF));
            filter[n++] = 0;
            n += _snwprintf(filter + n, 160 - (size_t)n, L"*.pdf");
            filter[n++] = 0; filter[n] = 0;
            memset(&ofn, 0, sizeof ofn);
            ofn.lStructSize = sizeof ofn;
            ofn.hwndOwner = og.frame;
            ofn.lpstrFilter = filter;
            ofn.lpstrFile = file;
            ofn.nMaxFile = 1040;
            ofn.lpstrDefExt = L"pdf";
            {
                wchar_t dir[1040];
                _snwprintf(dir, 1040, L"%ls", og.path);
                if (wcsrchr(dir, L'\\')) { *wcsrchr(dir, L'\\') = 0; ofn.lpstrInitialDir = dir; }
            }
            ofn.Flags = OFN_PATHMUSTEXIST | OFN_OVERWRITEPROMPT | OFN_HIDEREADONLY | OFN_EXPLORER | OFN_NOCHANGEDIR | frame_dialog_flags();
            if (!GetSaveFileNameW(&ofn)) return;
            _snwprintf(target, 1040, L"%ls", file);
        }
    } else _snwprintf(target, 1040, L"%ls", og.path);
    same = red ? red_same_file(target, og.path) : !_wcsicmp(target, og.path);
    if (red && same) { if (!red_confirm_overwrite(og.frame)) return; allow = 1; }                      /* the explicit question, with the warning of the redaction's own confirmation */
    else if (!as_new && red) allow = 0;                                                                /* Ctrl+S's default name is a free one: never over a file that has appeared since */
    else allow = same || !(as_new && given && given[0]);                                               /* the dialog already asked before replacing; a script's name must be free */
    keep_bak = (hist_profile()[0] || og.has_backup_dir) && settings_num("BackupDays") != 0 && !red && !frame_is_private();
    flags = og.bm && og.has_foreign ? MK_PAGES_BM_BYFILE : MK_PAGES_BM_KEEP;
    if (!(pl = plan_entries(0, &k))) { say(err_text("INTERNAL"), 1); return; }
    u = app_w_to_utf8(target);
    if (u && !red_busy_say()) {                                                /* asked again: a redaction may have been started while the file dialog was open */
        og.saving = 1;
        og.save_as_pending = as_new;
        say(TX(OT_SAVING), 0);
        dt_org_save(pl, k, flags, u, allow, keep_bak, og.doc, 1);
        og.n_saves++;
    }
    free(u);
    free(pl);
}

static void save_error_text(const dt_osaved *r, wchar_t *out, size_t n)
{
    const char *c = r->code;
    wchar_t *detail;
    if (!strcmp(c, "DAMAGED_SOURCE")) _snwprintf(out, n, L"%ls", TX(OT_E_DAMAGED));
    else if (!strcmp(c, "TARGET_LOCKED")) _snwprintf(out, n, L"%ls", TX(OT_E_LOCKED));
    else if (!strcmp(c, "LOCATION_UNAVAILABLE")) {
        wchar_t drive[8] = L"?", *p = app_utf8_to_w(r->target);
        if (p && p[0] && p[1] == L':') { drive[0] = p[0]; drive[1] = L':'; drive[2] = 0; }
        free(p);
        _snwprintf(out, n, ui_w(US_ERR_NET), drive);
    } else if (err_text(c)) _snwprintf(out, n, L"%ls", err_text(c));          /* WP-1.20: cause and fix from the one table (errors.c) */
    else {
        detail = app_utf8_to_w(r->msg);
        _snwprintf(out, n, L"%ls %ls", TX(OT_E_SAVE), detail ? detail : L"");
        free(detail);
    }
}

/* 1.1: the document comes back with its pages in the order of the plan: what was found and marked goes with its page, turned as the page was (red_park). It was thrown away. */
static void park_marks(void)
{
    RPark p;
    int i, k = 0, n = op_kept(&og.plan);
    memset(&p, 0, sizeof p);
    p.from = (int *)malloc((size_t)(n + 1) * sizeof(int)); p.turn = (int *)calloc((size_t)n + 1, sizeof(int));
    p.w = (float *)calloc((size_t)n + 1, sizeof(float)); p.h = (float *)calloc((size_t)n + 1, sizeof(float));
    if (!p.from || !p.turn || !p.w || !p.h) { free(p.from); free(p.turn); free(p.w); free(p.h); return; }
    for (i = 0; i < og.plan.n; i++) {
        const OEnt *e = &og.plan.e[i];
        if (e->removed) continue;
        p.from[k] = e->blank || e->src != 0 ? -1 : e->page;
        p.turn[k] = (e->rot % 360 + 360) % 360;
        if (p.from[k] >= 0 && !canvas_page_size(e->page, &p.w[k], &p.h[k])) p.from[k] = -1;
        k++;
    }
    p.n = k;
    red_park(&p);
}

static void on_saved(dt_osaved *r)
{
    wchar_t *target = app_utf8_to_w(r->target), m[420];
    if (r->kind == 1) {                                                          /* "이 쪽만 따로 저장…" */
        if (r->ok) { _snwprintf(m, 420, TX(OT_EXTRACTED), r->pages, target ? base_name(target) : L""); frame_notice(m); if (og.open) say(m, 0); }
        else {                                                                    /* an error is shown once: in the organiser while it is open, else in the window */
            save_error_text(r, m, 420);
            if (og.open) say(m, 1); else frame_notice(m);
        }
    } else if (og.open && r->doc == og.doc) {
        og.saving = 0;
        if (r->ok) {
            _snwprintf(m, 420, TX(OT_SAVED), target ? base_name(target) : L"", r->pages);
            say(m, 0);
            annot_mark_saved();                                                   /* WP-1.20 (C22): the save wrote the annotations too; the reopen must not ask to discard them */
            og.reloading = 1;
            if (target) { int pg = canvas_page(); park_marks(); frame_reopen(target, pg > r->pages ? r->pages : pg); red_park_done(); }
        } else {
            save_error_text(r, m, 420);
            say(m, 1);
            if (r->contents > 0) red_doc_state(red_state(), r->state, r->contents, 0);          /* 1.1: the pages were moved and moved back, which counts as a change: a mark that is made now belongs to them */
        }
        update_state();
    }
    free(target);
    free(r);
}

/* ------------------------------------------------------------------ painting */

static void dim(HDC dc, RECT r, COLORREF c, int alpha)
{
    BLENDFUNCTION bf = {AC_SRC_OVER, 0, (BYTE)alpha, 0};
    if (!og.adc) {
        HDC sdc = GetDC(NULL);
        og.adc = CreateCompatibleDC(sdc);
        og.abmp = CreateCompatibleBitmap(sdc, 1, 1);
        ReleaseDC(NULL, sdc);
        if (!og.adc || !og.abmp) return;
        og.aold = (HBITMAP)SelectObject(og.adc, og.abmp);
    }
    SetPixelV(og.adc, 0, 0, c);
    AlphaBlend(dc, r.left, r.top, r.right - r.left, r.bottom - r.top, og.adc, 0, 0, 1, 1, bf);
}

static void draw_restore_icon(HDC dc, RECT r)                                      /* a round arrow in a white disc */
{
    const double d2r = 3.14159265358979 / 180.0;
    int cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2, rad = (r.right - r.left) / 2, a = rad * 56 / 100, h = S(6), w = S(4);
    int sx = cx + (int)lround(a * cos(70 * d2r)), sy = cy - (int)lround(a * sin(70 * d2r));
    int ex = cx + (int)lround(a * cos(20 * d2r)), ey = cy - (int)lround(a * sin(20 * d2r));
    double tx = -sin(20 * d2r), ty = -cos(20 * d2r), px = -ty, py = tx;           /* the way the arc runs at its end (counter-clockwise on the screen) */
    HPEN pen = CreatePen(PS_SOLID, S(2) > 2 ? S(2) : 2, RGB(0x1F, 0x5F, 0xBF)), edge = CreatePen(PS_SOLID, 1, RGB(0x90, 0x90, 0x90)), op;
    HBRUSH white = CreateSolidBrush(RGB(0xFF, 0xFF, 0xFF)), blue = CreateSolidBrush(RGB(0x1F, 0x5F, 0xBF)), ob;
    POINT tri[3];
    op = (HPEN)SelectObject(dc, edge);
    ob = (HBRUSH)SelectObject(dc, white);
    Ellipse(dc, r.left, r.top, r.right, r.bottom);
    SelectObject(dc, pen);
    Arc(dc, cx - a, cy - a, cx + a, cy + a, sx, sy, ex, ey);
    tri[0].x = ex + (int)lround(tx * h); tri[0].y = ey + (int)lround(ty * h);
    tri[1].x = ex + (int)lround(px * w); tri[1].y = ey + (int)lround(py * w);
    tri[2].x = ex - (int)lround(px * w); tri[2].y = ey - (int)lround(py * w);
    SelectObject(dc, blue);
    Polygon(dc, tri, 3);
    SelectObject(dc, ob); SelectObject(dc, op);
    DeleteObject(pen); DeleteObject(edge); DeleteObject(white); DeleteObject(blue);
}

static void draw_cell(HDC dc, int i, int lifted)
{
    OEnt *e = &og.plan.e[i];
    RECT c = cell_rect(i), b = img_box(i), pr = page_rect(i), lab;
    HBRUSH white = CreateSolidBrush(RGB(0xFF, 0xFF, 0xFF)), edge = CreateSolidBrush(RGB(0xA8, 0xA8, 0xA8)), acc = CreateSolidBrush(RGB(0x33, 0x99, 0xFF));
    wchar_t num[40];
    if (e->sel) {
        HBRUSH tint = CreateSolidBrush(th(TC_SEL));
        RECT in = {c.left + S(3), c.top + S(3), c.right - S(3), c.bottom - S(3)};
        FillRect(dc, &in, tint);
        FrameRect(dc, &in, acc);
        DeleteObject(tint);
    }
    FillRect(dc, &pr, white);
    if (!e->blank) {
        dt_oitem k = key_of(e);
        OThumb *t = th_find(&k);
        if (t) {
            HGDIOBJ old;
            if (!og.tdc) og.tdc = CreateCompatibleDC(NULL);
            old = SelectObject(og.tdc, t->bmp);
            BitBlt(dc, pr.left + ((pr.right - pr.left) - t->w) / 2, pr.top + ((pr.bottom - pr.top) - t->h) / 2, t->w, t->h, og.tdc, 0, 0, SRCCOPY);
            SelectObject(og.tdc, old);
        }
    } else {
        RECT tr = pr;
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(0xB8, 0xB8, 0xB8));
        DrawTextW(dc, TX(OT_BLANK_LABEL), -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }
    FrameRect(dc, &pr, edge);
    if (og.has_foreign) {                                                         /* the strip: one colour per file */
        HBRUSH sb = CreateSolidBrush(e->blank ? RGB(0xC8, 0xC8, 0xC8) : src_colour(e->src));
        RECT st = {b.left, c.top + S(4), b.right, c.top + S(9)};
        FillRect(dc, &st, sb);
        DeleteObject(sb);
    }
    lab.left = c.left; lab.right = c.right; lab.top = b.bottom + S(2); lab.bottom = lab.top + S(18);
    _snwprintf(num, 40, L"%d", i + 1);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, th(TC_TEXT));
    DrawTextW(dc, num, -1, &lab, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    if (e->removed) {
        HPEN pen = CreatePen(PS_SOLID, S(3) > 3 ? S(3) : 3, RGB(0xC0, 0x39, 0x2B)), op = (HPEN)SelectObject(dc, pen);
        int cx = (pr.left + pr.right) / 2, cy = (pr.top + pr.bottom) / 2, d = (pr.right - pr.left < pr.bottom - pr.top ? pr.right - pr.left : pr.bottom - pr.top) / 5;
        dim(dc, pr, RGB(0xFF, 0xFF, 0xFF), 150);
        MoveToEx(dc, cx - d, cy - d, NULL); LineTo(dc, cx + d, cy + d);
        MoveToEx(dc, cx - d, cy + d, NULL); LineTo(dc, cx + d, cy - d);
        SelectObject(dc, op);
        DeleteObject(pen);
        draw_restore_icon(dc, restore_rect(i));
    }
    if (lifted) dim(dc, c, RGB(0xF0, 0xF0, 0xF0), 120);
    DeleteObject(white); DeleteObject(edge); DeleteObject(acc);
}

static void view_paint_timed(HDC out, int client_w, int client_h);

static void view_paint(HDC out, int client_w, int client_h)
{
    double t0 = app_ms();
    view_paint_timed(out, client_w, client_h);
    og.paint_ms[og.n_paint++ % 4096] = app_ms() - t0;
}

static void view_paint_timed(HDC out, int client_w, int client_h)
{
    HDC sdc, dc;
    HBRUSH bg = CreateSolidBrush(th_dark() ? th(TC_PANEL) : RGB(0xEE, 0xEE, 0xEE));
    RECT all = {0, 0, client_w, client_h};
    int r0, r1, i, a, b;
    if (client_w < 1 || client_h < 1) { DeleteObject(bg); return; }
    if (!og.bdc || og.bw != client_w || og.bh != client_h) {
        if (og.bdc) { SelectObject(og.bdc, og.bold); DeleteObject(og.bbmp); DeleteDC(og.bdc); }
        sdc = GetDC(NULL);
        og.bdc = CreateCompatibleDC(sdc);
        og.bbmp = CreateCompatibleBitmap(sdc, client_w, client_h);
        ReleaseDC(NULL, sdc);
        og.bold = (HBITMAP)SelectObject(og.bdc, og.bbmp);
        og.bw = client_w; og.bh = client_h;
    }
    dc = og.bdc;
    FillRect(dc, &all, bg);
    DeleteObject(bg);
    SelectObject(dc, og.font);
    r0 = (og.scroll > top_pad() ? (og.scroll - top_pad()) / cell_h() : 0);
    r1 = (og.scroll + client_h) / cell_h();
    a = r0 * og.cols;
    b = (r1 + 1) * og.cols - 1;
    if (b >= og.plan.n) b = og.plan.n - 1;
    for (i = a; i <= b; i++) draw_cell(dc, i, og.mode == OM_DRAG && og.plan.e[i].sel);
    if (og.mode == OM_DRAG && og.drop_valid) {                                    /* the blue drop bar */
        HBRUSH bar = CreateSolidBrush(RGB(0x0A, 0x64, 0xD8));
        RECT cr = cell_rect(og.drop_row * og.cols < og.plan.n ? og.drop_row * og.cols : 0), br;
        int x = grid_x0() + og.drop_col * cell_w();
        br.left = x - S(2); br.right = x + S(2); br.top = cr.top + S(6); br.bottom = cr.bottom - S(6);
        FillRect(dc, &br, bar);
        DeleteObject(bar);
        {
            wchar_t t[40];
            RECT tr = {og.pt.x + S(12), og.pt.y + S(8), og.pt.x + S(110), og.pt.y + S(28)};
            _snwprintf(t, 40, TX(OT_MOVING), og.drag_n);
            dim(dc, tr, RGB(0x20, 0x20, 0x20), 200);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, RGB(0xFF, 0xFF, 0xFF));
            DrawTextW(dc, t, -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        }
    }
    if (og.mode == OM_BAND) {
        RECT br;
        HBRUSH acc = CreateSolidBrush(RGB(0x33, 0x99, 0xFF));
        br.left = og.band_x0 < og.pt.x ? og.band_x0 : og.pt.x; br.right = (og.band_x0 > og.pt.x ? og.band_x0 : og.pt.x) + 1;
        br.top = (og.band_y0 - og.scroll < og.pt.y ? og.band_y0 - og.scroll : og.pt.y); br.bottom = (og.band_y0 - og.scroll > og.pt.y ? og.band_y0 - og.scroll : og.pt.y) + 1;
        dim(dc, br, RGB(0x33, 0x99, 0xFF), 70);
        FrameRect(dc, &br, acc);
        DeleteObject(acc);
    }
    BitBlt(out, 0, 0, client_w, client_h, dc, 0, 0, SRCCOPY);
}

static void paint_frame(HDC dc, int w, int h)
{
    HBRUSH bar = CreateSolidBrush(th(TC_BAR)), line = CreateSolidBrush(th(TC_LINE)), acc = CreateSolidBrush(th(TC_ACCENT));
    HGDIOBJ old = SelectObject(dc, og.font);
    RECT tb = {0, 0, w, og.tb_h}, sb = {0, h - og.sb_h, w, h}, ln;
    wchar_t counts[200], t[80];
    int i, x, nsel = op_nsel(&og.plan), nrem = op_nremoved(&og.plan);
    FillRect(dc, &tb, bar);
    ln = tb; ln.top = og.tb_h - 1; FillRect(dc, &ln, line);
    SetBkMode(dc, TRANSPARENT);
    for (i = 0; i < og.ntb; i++) {
        const OTb *b = &og.tb[i];
        RECT r = b->r;
        if (b->act < 0) { RECT s = {r.left + (r.right - r.left) / 2, r.top + S(3), r.left + (r.right - r.left) / 2 + 1, r.bottom - S(3)}; FillRect(dc, &s, line); continue; }
        if (b->act == A_RANGE && og.range_on) { FrameRect(dc, &r, line); continue; }
        if (b->act != A_NONE) {
            COLORREF fill = b->pressed ? th(TC_SEL) : (i == og.hot && b->enabled) ? th(TC_BAR_HOT) : th(TC_BAR);
            HBRUSH f = CreateSolidBrush(i == og.down && b->enabled ? th(TC_BAR_DOWN) : fill);
            FillRect(dc, &r, f);
            DeleteObject(f);
        }
        SetTextColor(dc, b->act == A_NONE ? th(TC_TEXT2) : b->enabled ? th(TC_TEXT) : th(TC_TEXT_OFF));
        DrawTextW(dc, b->text, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }
    FillRect(dc, &sb, bar);
    ln = sb; ln.bottom = ln.top + 1; FillRect(dc, &ln, line);
    counts[0] = 0;
    _snwprintf(t, 80, TX(OT_N_PAGES), og.plan.n);
    wcscat(counts, t);
    if (nsel) { _snwprintf(t, 80, TX(OT_N_SEL), nsel); wcscat(counts, L" · "); wcscat(counts, t); }
    if (nrem) { _snwprintf(t, 80, TX(OT_N_DEL), nrem); wcscat(counts, L" · "); wcscat(counts, t); }
    {
        RECT cr = {S(10), sb.top, w, sb.bottom};
        SIZE sz;
        SetTextColor(dc, th(TC_TEXT));
        DrawTextW(dc, counts, -1, &cr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        GetTextExtentPoint32W(dc, counts, (int)wcslen(counts), &sz);
        x = S(10) + sz.cx + S(16);
        if (og.msg[0]) {
            RECT mr = {x, sb.top, og.sbtn[0].r.left - S(8), sb.bottom};
            SetTextColor(dc, og.msg_err ? th(TC_ERR) : th(TC_TEXT));
            DrawTextW(dc, og.msg, -1, &mr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
        } else if (og.has_foreign) {                                                  /* the legend: a square and the file name, for each file in the plan */
            int used[MAX_SRC] = {0}, id;
            for (i = 0; i < og.plan.n; i++) if (!og.plan.e[i].blank && og.plan.e[i].src < MAX_SRC) used[og.plan.e[i].src] = 1;
            for (id = 0; id < MAX_SRC; id++) {
                const wchar_t *nm = id == 0 ? base_name(og.path) : og.src[id].name;
                RECT sq = {x, sb.top + (og.sb_h - S(10)) / 2, x + S(10), sb.top + (og.sb_h - S(10)) / 2 + S(10)}, tr;
                HBRUSH cb;
                SIZE ts;
                if (!used[id] || !nm[0]) continue;
                cb = CreateSolidBrush(src_colour(id));
                FillRect(dc, &sq, cb);
                DeleteObject(cb);
                GetTextExtentPoint32W(dc, nm, (int)wcslen(nm), &ts);
                tr.left = x + S(14); tr.top = sb.top; tr.bottom = sb.bottom; tr.right = tr.left + ts.cx + S(2);
                if (tr.right > og.sbtn[0].r.left - S(8)) break;
                DrawTextW(dc, nm, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
                x = tr.right + S(14);
            }
        }
    }
    for (i = 0; i < 2; i++) {
        const OTb *b = &og.sbtn[i];
        RECT r = b->r;
        HBRUSH f = CreateSolidBrush(b->primary ? (b->enabled ? th(TC_ACCENT) : (th_dark() ? RGB(0x2A, 0x4A, 0x6A) : RGB(0xBF, 0xD9, 0xF5))) : th(TC_FIELD));
        FillRect(dc, &r, f);
        DeleteObject(f);
        if (!b->primary) FrameRect(dc, &r, line);
        SetTextColor(dc, b->primary ? RGB(0xFF, 0xFF, 0xFF) : b->enabled ? th(TC_TEXT) : th(TC_TEXT_OFF));
        DrawTextW(dc, b->text, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }
    SelectObject(dc, old);
    DeleteObject(bar); DeleteObject(line); DeleteObject(acc);
}

/* ------------------------------------------------------------------ the range box ("범위로 선택…") */

static LRESULT CALLBACK range_sub(HWND h, UINT m, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref);

static void range_close(void)
{
    og.range_on = 0;
    if (og.edit) ShowWindow(og.edit, SW_HIDE);
    tb_build();
    InvalidateRect(og.frame, NULL, FALSE);
    if (og.view) focus(og.view);
}

static void do_range_open(void)
{
    if (busy() || !og.edit) return;
    og.range_on = 1;
    SetWindowTextW(og.edit, L"");
    tb_build();
    InvalidateRect(og.frame, NULL, FALSE);
    focus(og.edit);
}

static void range_commit(void)
{
    wchar_t text[260];
    unsigned char *mask = (unsigned char *)calloc((size_t)(og.plan.n > 0 ? og.plan.n : 1), 1);
    int bad = 0, cnt, i, first = -1;
    GetWindowTextW(og.edit, text, 260);
    cnt = mask ? op_parse_range(text, og.plan.n, mask, &bad) : -1;
    if (cnt < 0) {
        wchar_t m[200];
        _snwprintf(m, 200, TX(OT_E_RANGE), og.plan.n);
        say(m, 1);
    } else {
        for (i = 0; i < og.plan.n; i++) { og.plan.e[i].sel = mask[i]; if (mask[i] && first < 0) first = i; }
        og.plan.anchor = og.plan.focus = first;
        say(L"", 0);
        range_close();
        reveal(first);
        InvalidateRect(og.view, NULL, FALSE);
        update_state();
    }
    free(mask);
}

static LRESULT CALLBACK range_sub(HWND h, UINT m, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref)
{
    (void)id; (void)ref;
    switch (m) {
    case WM_CHAR: if (wp == '\r' || wp == '\n' || wp == 27) return 0; break;
    case WM_KEYDOWN:
        if (wp == VK_RETURN) { range_commit(); return 0; }
        if (wp == VK_ESCAPE) { range_close(); return 0; }
        break;
    case WM_NCDESTROY: RemoveWindowSubclass(h, range_sub, id); break;
    default: break;
    }
    return DefSubclassProc(h, m, wp, lp);
}

/* ------------------------------------------------------------------ actions by id (the toolbar, the keys and the script) */

static void do_action(int act)
{
    int idle = !busy();
    switch (act) {
    case A_ADD_PDF: if (idle) add_files(0); break;
    case A_ADD_IMG: if (idle) add_files(1); break;
    case A_BLANK: if (idle) act_blank(op_insert_pos(&og.plan)); break;
    case A_UNDO: if (idle) act_undo(); break;
    case A_REDO: if (idle) act_redo(); break;
    case A_ROT_L: if (idle) act_rotate(-90); break;
    case A_ROT_R: if (idle) act_rotate(90); break;
    case A_DELETE: if (idle) act_delete(); break;
    case A_RANGE: if (og.range_on) range_close(); else do_range_open(); break;
    case A_SIZE_S: set_size(0); update_state(); break;
    case A_SIZE_M: set_size(1); update_state(); break;
    case A_SIZE_L: set_size(2); update_state(); break;
    case A_BM: og.bm = !og.bm; update_state(); break;
    case A_EXTRACT: if (idle) act_extract(NULL); break;
    case A_SAVE: do_save(0, NULL); break;
    case A_SAVE_AS: do_save(1, NULL); break;
    case A_CUT: if (idle) act_cut(); break;
    case A_COPY: act_copy(); break;
    case A_PASTE: if (idle) act_paste(); break;
    case A_SELALL: act_select_all(); break;
    case A_CLOSE:
        if (og.saving) say(TX(OT_WAIT_SAVE), 1);                              /* 1.0.1: a failed save had nobody left to tell, and the page changes were gone */
        else if (is_dirty() && !og.warned) { og.warned = 1; say(TX(OT_WARN_EXIT), 1); }
        else org_close();
        break;
    default: break;
    }
}

/* ------------------------------------------------------------------ the pointer: click, drag with autoscroll, rubber band */

static void stop_drag(void)
{
    if (og.mode == OM_IDLE) return;
    og.mode = OM_IDLE;                                                         /* first: ReleaseCapture sends WM_CAPTURECHANGED to us */
    if (!st_active()) { KillTimer(og.view, TIMER_SCROLL); if (GetCapture() == og.view) ReleaseCapture(); }
    og.vel = 0;
    og.drop_valid = 0;
    free(og.band_base);
    og.band_base = NULL;
    InvalidateRect(og.view, NULL, FALSE);
}

static int edge_velocity(int y)                                           /* scroll px per tick: none in the middle, faster the nearer the edge (or beyond it) */
{
    int z = S(44), depth;
    if (og.vh < 3 * z) return 0;
    if (y < z) { depth = z - y; if (depth > 2 * z) depth = 2 * z; return -(S(5) + depth * S(26) / z); }
    if (y > og.vh - z) { depth = y - (og.vh - z); if (depth > 2 * z) depth = 2 * z; return S(5) + depth * S(26) / z; }
    return 0;
}

static void band_update(void)
{
    RECT br;
    int i;
    br.left = og.band_x0 < og.pt.x ? og.band_x0 : og.pt.x; br.right = og.band_x0 > og.pt.x ? og.band_x0 : og.pt.x;
    br.top = og.band_y0 < og.pt.y + og.scroll ? og.band_y0 : og.pt.y + og.scroll; br.bottom = og.band_y0 > og.pt.y + og.scroll ? og.band_y0 : og.pt.y + og.scroll;
    for (i = 0; i < og.plan.n; i++) {
        RECT c = cell_rect(i), x;
        int hit;
        c.top += og.scroll; c.bottom += og.scroll;
        hit = IntersectRect(&x, &c, &br);
        og.plan.e[i].sel = (unsigned char)(hit || (og.band_keep && og.band_base && og.band_base[i]));
    }
}

static void drag_update(void)
{
    int r = 0, c = 0, s = slot_at(og.pt.x, og.pt.y, &r, &c);
    og.drop_slot = s; og.drop_row = r; og.drop_col = c;
    og.drop_valid = 1;
}

static void autoscroll_tick(void)                                         /* the timer's work; the script calls it as WM_TIMER */
{
    int before = og.scroll;
    if ((og.mode != OM_DRAG && og.mode != OM_BAND) || og.vel == 0) return;
    scroll_to(og.scroll + og.vel);
    og.ticks++;
    og.tick_px += og.scroll - before;
    og.vel = edge_velocity(og.pt.y);
    if (og.mode == OM_DRAG) drag_update(); else band_update();
    InvalidateRect(og.view, NULL, FALSE);
    if (og.mode == OM_BAND) update_state();
}

static void on_down(int x, int y, WPARAM wp)
{
    int ctrl = (wp & MK_CONTROL) != 0, shift = (wp & MK_SHIFT) != 0, i = hit_cell(x, y);
    if (busy() || og.plan.n < 1) return;
    og.warned = 0;
    og.msg[0] = 0;
    og.down_pt.x = x; og.down_pt.y = y; og.pt = og.down_pt; og.moved = 0; og.down_mods = (ctrl ? KM_CTRL : 0) | (shift ? KM_SHIFT : 0);
    if (og.range_on) range_close();
    if (i >= 0) {
        POINT p = {x, y};
        RECT rr = restore_rect(i);
        if (og.plan.e[i].removed && PtInRect(&rr, p)) { act_restore(i); return; }
        og.down_idx = i;
        if (ctrl) { og.plan.e[i].sel = !og.plan.e[i].sel; og.plan.anchor = og.plan.focus = i; og.plan.caret = i + 1; }
        else if (shift) { op_select_range(&og.plan, og.plan.anchor < 0 ? i : og.plan.anchor, i, 0); og.plan.focus = i; if (og.plan.anchor < 0) og.plan.anchor = i; }
        else if (!og.plan.e[i].sel) op_select_only(&og.plan, i);
        og.mode = og.plan.e[i].sel ? OM_PRESS : OM_IDLE;
    } else {
        og.mode = OM_BAND;
        og.band_x0 = x; og.band_y0 = y + og.scroll;
        og.band_keep = ctrl || shift;
        og.band_base = (unsigned char *)calloc((size_t)og.plan.n, 1);
        if (og.band_base) { int k; for (k = 0; k < og.plan.n; k++) og.band_base[k] = og.plan.e[k].sel; }
        if (!og.band_keep) op_clear_sel(&og.plan);
    }
    if (og.mode != OM_IDLE && !st_active()) SetCapture(og.view);
    if (og.mode == OM_BAND && !st_active()) SetTimer(og.view, TIMER_SCROLL, 25, NULL);
    InvalidateRect(og.view, NULL, FALSE);
    update_state();
}

static void on_move(int x, int y)
{
    if (og.mode == OM_IDLE) return;
    og.pt.x = x; og.pt.y = y;
    if (og.mode == OM_PRESS) {
        int thr = S(5);
        if (abs(x - og.down_pt.x) < thr && abs(y - og.down_pt.y) < thr) return;
        og.mode = OM_DRAG;
        og.drag_n = op_nsel(&og.plan);
        if (!st_active()) SetTimer(og.view, TIMER_SCROLL, 25, NULL);          /* the autoscroll: one timer for the whole drag, so wiggling the mouse never restarts it */
    }
    og.vel = edge_velocity(y);
    if (og.mode == OM_DRAG) drag_update(); else band_update();
    InvalidateRect(og.view, NULL, FALSE);
    if (og.mode == OM_BAND) update_state();
}

static void on_up(int x, int y)
{
    int mode = og.mode;
    (void)y; (void)x;
    if (mode == OM_IDLE) return;
    if (mode == OM_PRESS && !og.down_mods) op_select_only(&og.plan, og.down_idx);      /* a click on one of several selected pages selects just that one */
    if (mode == OM_DRAG && og.drop_valid) {
        OSnap *b = oh_begin(&og.plan);
        int slot = og.drop_slot;
        stop_drag();
        op_move(&og.plan, slot);
        commit(b, "move");
        if (og.plan.focus >= 0) reveal(og.plan.focus);
        return;
    }
    stop_drag();
    update_state();
}

static void cancel_drag(void)
{
    if (og.mode == OM_BAND && og.band_base) { int i; for (i = 0; i < og.plan.n; i++) og.plan.e[i].sel = og.band_base[i]; }
    stop_drag();
    update_state();
}

/* ------------------------------------------------------------------ keys */

static void nav_to(int i, int shift)
{
    if (og.plan.n < 1) return;
    if (i < 0) i = 0;
    if (i >= og.plan.n) i = og.plan.n - 1;
    if (shift && og.plan.anchor >= 0) { op_select_range(&og.plan, og.plan.anchor, i, 0); og.plan.focus = i; og.plan.caret = i + 1; }
    else op_select_only(&og.plan, i);
    reveal(i);
    InvalidateRect(og.view, NULL, FALSE);
    update_state();
}

static int on_key(unsigned vk, int mods)
{
    int ctrl = (mods & KM_CTRL) != 0, shift = (mods & KM_SHIFT) != 0, f = og.plan.focus >= 0 ? og.plan.focus : -1;
    if (og.saving) return 0;
    if (vk == VK_ESCAPE) {
        if (og.mode == OM_DRAG || og.mode == OM_BAND) cancel_drag();
        else if (og.range_on) range_close();
        else do_action(A_CLOSE);
        return 1;
    }
    if (vk == VK_F4) { do_action(A_CLOSE); return 1; }
    if (ctrl && vk == 'A') { do_action(A_SELALL); return 1; }
    if (ctrl && vk == 'Z') { do_action(shift ? A_REDO : A_UNDO); return 1; }
    if (ctrl && vk == 'Y') { do_action(A_REDO); return 1; }
    if (ctrl && vk == 'X') { do_action(A_CUT); return 1; }
    if (ctrl && vk == 'C') { do_action(A_COPY); return 1; }
    if (ctrl && vk == 'V') { do_action(A_PASTE); return 1; }
    if (ctrl && vk == 'S') { do_action(shift ? A_SAVE_AS : A_SAVE); return 1; }
    if (ctrl && vk == 'G') { do_action(A_RANGE); return 1; }
    if (ctrl && shift && vk == 'I') { do_action(A_ADD_IMG); return 1; }
    if (vk == VK_DELETE) { do_action(A_DELETE); return 1; }
    if (vk == VK_INSERT) { do_action(shift ? A_BLANK : A_ADD_PDF); return 1; }
    if (!ctrl && vk == VK_OEM_4) { do_action(A_ROT_L); return 1; }
    if (!ctrl && vk == VK_OEM_6) { do_action(A_ROT_R); return 1; }
    switch (vk) {
    case VK_LEFT: nav_to(f < 0 ? 0 : f - 1, shift); return 1;
    case VK_RIGHT: nav_to(f < 0 ? 0 : f + 1, shift); return 1;
    case VK_UP: nav_to(f < 0 ? 0 : f - og.cols, shift); return 1;
    case VK_DOWN: nav_to(f < 0 ? 0 : f + og.cols, shift); return 1;
    case VK_HOME: nav_to(0, shift); return 1;
    case VK_END: nav_to(og.plan.n - 1, shift); return 1;
    case VK_PRIOR: scroll_to(og.scroll - og.vh * 9 / 10); return 1;
    case VK_NEXT: scroll_to(og.scroll + og.vh * 9 / 10); return 1;
    default: return 0;
    }
}

/* ------------------------------------------------------------------ the windows */

static void make_font(void)
{
    NONCLIENTMETRICSW ncm;
    memset(&ncm, 0, sizeof ncm);
    ncm.cbSize = sizeof ncm;
    if (og.font) DeleteObject(og.font);
    if (!SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof ncm, &ncm, 0, (UINT)og.dpi)) memset(&ncm.lfMessageFont, 0, sizeof ncm.lfMessageFont);
    og.font = CreateFontIndirectW(&ncm.lfMessageFont);
}

static void layout_frame(void)
{
    RECT rc;
    if (!og.frame) return;
    GetClientRect(og.frame, &rc);
    og.tb_h = S(32);
    og.sb_h = S(36);
    MoveWindow(og.view, 0, og.tb_h, rc.right, rc.bottom - og.tb_h - og.sb_h > 0 ? rc.bottom - og.tb_h - og.sb_h : 0, TRUE);
    relayout();
    tb_build();
    request_thumbs();
    InvalidateRect(og.frame, NULL, FALSE);
}

static void print_frame(HDC dc, int w, int h)
{
    HBRUSH white = CreateSolidBrush(th(TC_BAR));
    RECT all = {0, 0, w, h}, vr;
    FillRect(dc, &all, white);
    DeleteObject(white);
    paint_frame(dc, w, h);
    GetWindowRect(og.view, &vr);
    MapWindowPoints(NULL, og.frame, (POINT *)&vr, 2);
    {
        int saved = SaveDC(dc);
        IntersectClipRect(dc, vr.left, vr.top, vr.right, vr.bottom);
        SetViewportOrgEx(dc, vr.left, vr.top, NULL);
        SendMessageW(og.view, WM_PRINT, (WPARAM)dc, PRF_CLIENT | PRF_NONCLIENT | PRF_ERASEBKGND);
        RestoreDC(dc, saved);
    }
    if (og.edit && IsWindowVisible(og.edit)) {
        RECT er;
        int saved = SaveDC(dc);
        GetWindowRect(og.edit, &er);
        MapWindowPoints(NULL, og.frame, (POINT *)&er, 2);
        IntersectClipRect(dc, er.left, er.top, er.right, er.bottom);
        SetViewportOrgEx(dc, er.left, er.top, NULL);
        SendMessageW(og.edit, WM_PRINT, (WPARAM)dc, PRF_CLIENT | PRF_ERASEBKGND);
        RestoreDC(dc, saved);
    }
}

static int tb_hit(int x, int y, OTb **which)
{
    POINT p = {x, y};
    int i;
    for (i = 0; i < og.ntb; i++) if (og.tb[i].act > 0 && PtInRect(&og.tb[i].r, p)) { *which = &og.tb[i]; return i; }
    for (i = 0; i < 2; i++) if (og.sbtn[i].act > 0 && PtInRect(&og.sbtn[i].r, p)) { *which = &og.sbtn[i]; return 100 + i; }
    return -1;
}

static LRESULT CALLBACK view_proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        RECT rc;
        HDC dc = BeginPaint(h, &ps);
        GetClientRect(h, &rc);
        view_paint(dc, rc.right, rc.bottom);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_PRINT: case WM_PRINTCLIENT: {
        RECT rc;
        GetClientRect(h, &rc);
        view_paint((HDC)wp, rc.right, rc.bottom);
        if (m == WM_PRINT && (lp & PRF_NONCLIENT)) DefWindowProcW(h, m, wp, PRF_NONCLIENT);
        return 0;
    }
    case WM_SIZE: if (og.open) { relayout(); request_thumbs(); } return 0;
    case WM_LBUTTONDOWN: on_down((short)LOWORD(lp), (short)HIWORD(lp), wp); return 0;
    case WM_MOUSEMOVE: on_move((short)LOWORD(lp), (short)HIWORD(lp)); return 0;
    case WM_LBUTTONUP: on_up((short)LOWORD(lp), (short)HIWORD(lp)); return 0;
    case WM_CAPTURECHANGED: if (og.mode != OM_IDLE && (HWND)lp != h && !st_active()) cancel_drag(); return 0;
    case WM_TIMER: if (wp == TIMER_SCROLL) autoscroll_tick(); return 0;
    case WM_MOUSEWHEEL: {
        int delta = GET_WHEEL_DELTA_WPARAM(wp);
        if (LOWORD(wp) & MK_CONTROL) {                                       /* 1.1: as on the pages: a touchpad and a fine wheel send parts of a notch (they did not scroll at all, and with Ctrl every one of them made the pages smaller) */
            int steps = (og.wheel_acc += delta) / WHEEL_DELTA;
            og.wheel_acc -= steps * WHEEL_DELTA;
            if (steps) { set_size(og.size + (steps > 0 ? 1 : -1)); update_state(); }
        } else scroll_to(og.scroll - (int)lround(delta * (double)S(100) / WHEEL_DELTA));
        return 0;
    }
    case WM_VSCROLL: {
        SCROLLINFO si;
        int pos = og.scroll;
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
        case SB_TOP: pos = 0; break;
        case SB_BOTTOM: pos = og.content_h; break;
        default: break;
        }
        scroll_to(pos);
        return 0;
    }
    case WM_KEYDOWN: return on_key((unsigned)wp, app_mods()) ? 0 : DefWindowProcW(h, m, wp, lp);
    case WM_SYSKEYDOWN: if (on_key((unsigned)wp, app_mods())) return 0; break;
    case WM_DROPFILES: {
        UINT n = DragQueryFileW((HDROP)wp, 0xFFFFFFFF, NULL, 0), i;
        POINT pt;
        wchar_t **l = (wchar_t **)calloc(n ? n : 1, sizeof *l);
        int slot, r, c, k = 0;
        DragQueryPoint((HDROP)wp, &pt);
        slot = slot_at(pt.x, pt.y, &r, &c);
        for (i = 0; l && i < n && k <= MAX_BATCH; i++) {
            wchar_t f[1040];
            if (DragQueryFileW((HDROP)wp, i, f, 1040)) l[k++] = _wcsdup(f);
        }
        DragFinish((HDROP)wp);
        if (l) { drop_files(l, k, slot); free_list(l, k); }
        return 0;
    }
    default: break;
    }
    return DefWindowProcW(h, m, wp, lp);
}

static LRESULT CALLBACK org_proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_CTLCOLOREDIT: case WM_CTLCOLORSTATIC: return th_ctlcolor((HDC)wp, 1);
    case WM_CREATE: {
        og.frame = h;
        og.dpi = (int)GetDpiForWindow(h);
        if (og.dpi < 48) og.dpi = 96;
        make_font();
        og.view = CreateWindowExW(0, VIEW_CLASS, L"", WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_CLIPSIBLINGS, 0, 0, 10, 10, h, NULL, GetModuleHandleW(NULL), NULL);
        if (og.view) { ImmAssociateContextEx(og.view, NULL, 0); DragAcceptFiles(og.view, TRUE); }          /* design 6.5: no input context on the page area */
        og.edit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL, 0, 0, 10, 10, h, (HMENU)(INT_PTR)RANGE_EDIT_ID, GetModuleHandleW(NULL), NULL);
        if (og.edit) {
            SendMessageW(og.edit, WM_SETFONT, (WPARAM)og.font, TRUE);
            SendMessageW(og.edit, EM_SETLIMITTEXT, 200, 0);
            SetWindowSubclass(og.edit, range_sub, 1, 0);
        }
        og.tb_h = S(32); og.sb_h = S(36);
        th_window(h);                                                  /* WP-2.7: the title bar follows the palette */
        return 0;
    }
    case WM_SIZE: if (og.view) layout_frame(); return 0;
    case WM_GETMINMAXINFO: {
        MINMAXINFO *mm = (MINMAXINFO *)lp;
        mm->ptMinTrackSize.x = S(900);
        mm->ptMinTrackSize.y = S(380);
        if (st_active()) { mm->ptMaxTrackSize.x = S(4000); mm->ptMaxTrackSize.y = S(3000); }          /* a test of a large window does not depend on the screen */
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        RECT rc;
        HDC dc = BeginPaint(h, &ps);
        GetClientRect(h, &rc);
        paint_frame(dc, rc.right, rc.bottom);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_PRINT: case WM_PRINTCLIENT: {
        RECT rc;
        GetClientRect(h, &rc);
        print_frame((HDC)wp, rc.right, rc.bottom);
        return 0;
    }
    case WM_SETFOCUS: if (og.view && !st_active()) SetFocus(og.view); return 0;
    case WM_KEYDOWN: if (on_key((unsigned)wp, app_mods())) return 0; break;
    case WM_COMMAND: if (LOWORD(wp) == RANGE_EDIT_ID && HIWORD(wp) == EN_KILLFOCUS && og.range_on && !st_active()) range_close(); return 0;
    case WM_MOUSEMOVE: {
        OTb *b = NULL;
        int i = tb_hit((short)LOWORD(lp), (short)HIWORD(lp), &b);
        TRACKMOUSEEVENT te = {sizeof te, TME_LEAVE, h, 0};
        TrackMouseEvent(&te);
        if (i != og.hot) { og.hot = i; InvalidateRect(h, NULL, FALSE); }
        return 0;
    }
    case WM_MOUSELEAVE: og.hot = og.down = -1; InvalidateRect(h, NULL, FALSE); return 0;
    case WM_LBUTTONDOWN: {
        OTb *b = NULL;
        og.down = tb_hit((short)LOWORD(lp), (short)HIWORD(lp), &b);
        InvalidateRect(h, NULL, FALSE);
        return 0;
    }
    case WM_LBUTTONUP: {
        OTb *b = NULL;
        int i = tb_hit((short)LOWORD(lp), (short)HIWORD(lp), &b), was = og.down;
        og.down = -1;
        InvalidateRect(h, NULL, FALSE);
        if (i >= 0 && i == was && b->enabled) { do_action(b->act); if (og.open && !og.range_on) focus(og.view); }
        return 0;
    }
    case WM_DPICHANGED: {
        const RECT *r = (const RECT *)lp;
        og.dpi = (int)HIWORD(wp);
        make_font();
        if (og.edit) SendMessageW(og.edit, WM_SETFONT, (WPARAM)og.font, TRUE);
        if (r) SetWindowPos(h, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        layout_frame();
        return 0;
    }
    case WM_CLOSE: do_action(A_CLOSE); return 0;
    case WM_DESTROY: {
        int i;
        stop_drag();
        if (og.view) KillTimer(og.view, TIMER_SCROLL);
        th_clear();
        for (i = 0; i < MAX_SRC; i++) { free(og.src[i].wh); og.src[i].wh = NULL; og.src[i].pages = 0; og.src[i].name[0] = 0; }
        oh_clear(&og.hist);
        op_free(&og.plan);
        oc_free(&og.clip);
        if (og.bdc) { SelectObject(og.bdc, og.bold); DeleteObject(og.bbmp); DeleteDC(og.bdc); og.bdc = NULL; og.bw = og.bh = 0; }
        if (og.tdc) { DeleteDC(og.tdc); og.tdc = NULL; }
        if (og.adc) { SelectObject(og.adc, og.aold); DeleteObject(og.abmp); DeleteDC(og.adc); og.adc = NULL; }
        if (og.font) { DeleteObject(og.font); og.font = NULL; }
        og.frame = og.view = og.edit = NULL;
        og.open = 0;
        return 0;
    }
    default: break;
    }
    return DefWindowProcW(h, m, wp, lp);
}

/* ------------------------------------------------------------------ opening, re-basing, closing */

static void rebase(int pages, const wchar_t *path)                       /* the document is (re)opened: start again from its pages */
{
    float *wh = (float *)calloc((size_t)(pages > 0 ? pages : 1) * 2, sizeof(float));
    int i;
    if (wh) for (i = 0; i < pages; i++) { float w = 0, h = 0; canvas_page_size(i, &w, &h); wh[2 * i] = w; wh[2 * i + 1] = h; }
    for (i = 0; i < MAX_SRC; i++) { free(og.src[i].wh); og.src[i].wh = NULL; og.src[i].pages = 0; og.src[i].name[0] = 0; }
    og.nsrc = 0;
    th_clear();
    oh_clear(&og.hist);
    oc_free(&og.clip);
    op_reset(&og.plan, pages, wh);
    free(wh);
    og.doc = frame_doc();
    og.n_doc = pages;
    if (path) _snwprintf(og.path, 1040, L"%ls", path);
    og.bm = 0; og.bt.active = 0; og.saving = 0; og.warned = 0; og.reloading = 0; og.has_foreign = 0;
    og.mode = OM_IDLE;
    og.dirty_shown = 0;
    relayout();
    InvalidateRect(og.view, NULL, FALSE);
    request_thumbs();
    update_state();
}

void org_open(void)
{
    WNDCLASSEXW wc;
    DWORD style = WS_OVERLAPPEDWINDOW, ex = st_active() ? (WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW) : 0;
    RECT rc;
    int x = st_active() ? -32000 : CW_USEDEFAULT, y = st_active() ? -32000 : CW_USEDEFAULT;
    if (canvas_state() != 2) return;
    if (og.open) {                                                       /* already there: bring it forward */
        if (!st_active()) { ShowWindow(og.frame, SW_SHOWNORMAL); SetForegroundWindow(og.frame); SetFocus(og.view); }
        return;
    }
    og.dpi = frame_dpi() ? frame_dpi() : 96;
    og.t_open = app_ms();
    og.t_ready = 0;
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = view_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = VIEW_CLASS;
    RegisterClassExW(&wc);
    wc.lpfnWndProc = org_proc;
    wc.lpszClassName = ORG_CLASS;
    wc.hIcon = (HICON)LoadImageW(wc.hInstance, MAKEINTRESOURCEW(1), IMAGE_ICON, 0, 0, LR_DEFAULTSIZE | LR_SHARED);
    RegisterClassExW(&wc);
    rc.left = rc.top = 0; rc.right = S(1000); rc.bottom = S(700);
    AdjustWindowRectExForDpi(&rc, style, FALSE, ex, (UINT)og.dpi);
    og.open = 1;
    og.hot = og.down = -1;
    og.scroll = 0;
    og.msg[0] = 0;
    og.title[0] = 0;
    if (!CreateWindowExW(ex, ORG_CLASS, L"", style, x, y, rc.right - rc.left, rc.bottom - rc.top, frame_hwnd(), NULL, wc.hInstance, NULL)) { og.open = 0; return; }
    layout_frame();
    rebase(canvas_pages(), frame_path());
    ShowWindow(og.frame, st_active() ? SW_SHOWNOACTIVATE : SW_SHOW);
    if (!st_active()) SetFocus(og.view);
    layout_frame();
    og.open_ms = app_ms() - og.t_open;
}

void org_close(void)
{
    if (!og.open) return;
    if (og.dirty_shown) dirty_notice(0);
    dt_org_detach(og.doc);
    og.open = 0;
    DestroyWindow(og.frame);
}

int org_is_open(void) { return og.open; }
int org_saving(void) { return og.open && og.saving; }
int org_dirty(void) { return is_dirty(); }
HWND org_hwnd(void) { return og.frame; }

int org_blocks_open(const wchar_t *path)
{
    (void)path;
    if (org_saving()) { frame_notice(TX(OT_WAIT_SAVE)); say(TX(OT_WAIT_SAVE), 1); return 1; }
    if (!og.open || og.reloading || !is_dirty() || og.warned) return 0;          /* 1.1: "once more" is true here as well: no number of tries opened or closed the file */
    og.warned = 1;
    frame_notice(TX(OT_WARN_EXIT));
    say(TX(OT_WARN_EXIT), 1);
    return 1;
}

/* 1.0.1: the save wrote every change so far, also what a redaction removed: the pages are drawn again, and [Save] of this window means the new file, not the original. */
void org_path_changed(const wchar_t *path)
{
    if (!og.open || !path) return;
    _snwprintf(og.path, 1040, L"%ls", path);
    th_clear();
    request_thumbs();
    InvalidateRect(og.view, NULL, FALSE);
}

int org_confirm_exit(void)
{
    if (org_saving()) { frame_notice(TX(OT_WAIT_SAVE)); say(TX(OT_WAIT_SAVE), 1); return 0; }
    if (!og.open || !is_dirty() || og.warned) return 1;
    og.warned = 1;
    say(TX(OT_WARN_EXIT), 1);
    frame_notice(TX(OT_WARN_EXIT));
    if (!st_active()) { ShowWindow(og.frame, SW_SHOWNORMAL); SetForegroundWindow(og.frame); }
    return 0;
}

void org_doc_opened(int pages, const wchar_t *path)
{
    if (!og.open) return;
    if (og.reloading && pages > 0) { rebase(pages, path); return; }                  /* our own save: the same window, the saved pages */
    og.dirty_shown = 0;                                                            /* another document: nothing of this plan applies to it */
    org_close();
}

void org_on_message(UINT msg, LPARAM lp)
{
    if (msg == WM_MK_ORG_ATTACHED) on_attached((dt_oattached *)lp);
    else if (msg == WM_MK_ORG_SAVED) on_saved((dt_osaved *)lp);
    else if (msg == WM_MK_ORG_THUMB) {
        dt_obitmap *b = (dt_obitmap *)lp;
        if (og.open && b->key.doc == og.doc && b->key.fw == box_w() && b->key.fh == box_h()) {
            th_put(b);
            og.thumbs_in++;
            if (og.t_open > 0 && og.t_ready == 0 && visible_missing(NULL) == 0) og.t_ready = app_ms();
            InvalidateRect(og.view, NULL, FALSE);
        }
        free(b->bgra); free(b);
    }
}

/* The thumbnail menu (6.2) and the 쪽 menu: the page action is done in the organiser, which opens for it, so that it is one undo step there and
 * nothing happens to the file until Save. page0 is the page of the document that was clicked. */
void org_page_command(int cmd, int page0)
{
    int i, at = -1;
    org_open();
    if (!og.open || busy()) return;
    for (i = 0; i < og.plan.n; i++) if (!og.plan.e[i].blank && og.plan.e[i].src == 0 && og.plan.e[i].page == page0) { at = i; break; }
    if (at >= 0) { op_select_only(&og.plan, at); reveal(at); InvalidateRect(og.view, NULL, FALSE); update_state(); }
    switch (cmd) {
    case CMD_PAGE_DELETE: act_delete(); break;
    case CMD_PAGE_ROTATE: case CMD_THUMB_ROTATE_R: act_rotate(90); break;
    case CMD_THUMB_ROTATE_L: act_rotate(-90); break;
    case CMD_PAGE_BLANK: act_blank(at >= 0 ? at + 1 : og.plan.n); break;
    case CMD_PAGE_INSERT: add_files(0); break;
    default: break;
    }
}

/* The Pages menu entries that are jobs of this window (C40): 쪽 추출… opens it with the range box ready (type 2, 5-7, then 선택한 쪽만 새 파일로…); PDF 합치기… opens it and the picker of the
 * PDF whose pages are added after the last one. Splitting into several files and interleaving two files stay in the command line (the window has no job for them). */
void org_job(int cmd)
{
    org_open();
    if (!og.open || busy()) return;
    if (cmd == CMD_PAGE_EXTRACT) { op_clear_sel(&og.plan); InvalidateRect(og.view, NULL, FALSE); update_state(); if (!og.range_on) do_range_open(); }
    else if (cmd == CMD_PAGE_MERGE) { og.plan.caret = og.plan.n; op_clear_sel(&og.plan); add_files(0); }
}

void org_save_page(int page0)
{
    wchar_t file[1040];
    OPENFILENAMEW ofn;
    wchar_t filter[160], dir[1040];
    char *u;
    int n;
    wchar_t *dot;
    if (st_active() || canvas_state() != 2) return;
    _snwprintf(file, 1040, L"%ls", base_name(frame_path()));
    dot = wcsrchr(file, L'.');
    if (dot) *dot = 0;
    _snwprintf(file + wcslen(file), 1040 - wcslen(file), L"_%d.pdf", page0 + 1);
    n = _snwprintf(filter, 160, L"%ls", TX(OT_F_PDF));
    filter[n++] = 0;
    n += _snwprintf(filter + n, 160 - (size_t)n, L"*.pdf");
    filter[n++] = 0; filter[n] = 0;
    memset(&ofn, 0, sizeof ofn);
    ofn.lStructSize = sizeof ofn;
    ofn.hwndOwner = frame_hwnd();
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = file;
    ofn.nMaxFile = 1040;
    ofn.lpstrDefExt = L"pdf";
    _snwprintf(dir, 1040, L"%ls", frame_path());
    if (wcsrchr(dir, L'\\')) { *wcsrchr(dir, L'\\') = 0; ofn.lpstrInitialDir = dir; }
    ofn.Flags = OFN_PATHMUSTEXIST | OFN_OVERWRITEPROMPT | OFN_HIDEREADONLY | OFN_EXPLORER | OFN_NOCHANGEDIR | frame_dialog_flags();
    if (!GetSaveFileNameW(&ofn)) return;
    u = app_w_to_utf8(file);
    if (u) { mk_plan_entry e = {0, page0, 0, 0, 0, 0}; dt_org_extract(&e, 1, u, frame_doc(), 2); }
    free(u);
}

/* ------------------------------------------------------------------ state file and script commands (8.5) */

static int cmp_dbl(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return (x > y) - (x < y); }

void org_dump(mk_json_out *j)
{
    wchar_t *ps = (wchar_t *)malloc((size_t)(og.plan.n * 20 + 64) * sizeof(wchar_t)), ss[600], title[300];
    char *u;
    RECT wr;
    int i;
    mk_json_begin_object(j);
    mk_json_kbool(j, "open", og.open);
    if (!og.open) { mk_json_end_object(j); free(ps); return; }
    GetWindowTextW(og.frame, title, 300);
    GetWindowRect(og.frame, &wr);
    u = app_w_to_utf8(title); mk_json_kstr(j, "title", u ? u : ""); free(u);
    mk_json_kint(j, "window_x", wr.left);
    mk_json_kint(j, "window_y", wr.top);
    mk_json_kbool(j, "foreground", GetForegroundWindow() == og.frame);
    mk_json_kbool(j, "visible", IsWindowVisible(og.frame));
    mk_json_kint(j, "pages", og.plan.n);
    mk_json_kint(j, "pages_in_document", og.n_doc);
    mk_json_kint(j, "kept", op_kept(&og.plan));
    mk_json_kint(j, "removed", op_nremoved(&og.plan));
    mk_json_kint(j, "selected", op_nsel(&og.plan));
    mk_json_kbool(j, "dirty", is_dirty());
    mk_json_kbool(j, "saving", og.saving);
    mk_json_kbool(j, "adding", og.bt.active);
    mk_json_kint(j, "undo_depth", og.hist.nu);
    mk_json_kint(j, "redo_depth", og.hist.nr);
    mk_json_kstr(j, "next_undo", oh_next_undo(&og.hist));
    mk_json_kint(j, "clipboard", og.clip.n);
    mk_json_kint(j, "sources", og.nsrc);
    mk_json_kbool(j, "has_foreign", og.has_foreign);
    mk_json_kint(j, "size", og.size);
    {
        HIMC im = ImmGetContext(og.view);                                      /* design 6.5: the page area has no input context, so the letter keys work in Hangul mode */
        mk_json_kbool(j, "view_has_ime_context", im != NULL);
        if (im) ImmReleaseContext(og.view, im);
    }
    if (ps) { plan_string(ps, (size_t)(og.plan.n * 20 + 64)); u = app_w_to_utf8(ps); mk_json_kstr(j, "plan", u ? u : ""); free(u); }
    sel_string(ss, 600);
    u = app_w_to_utf8(ss); mk_json_kstr(j, "selection", u ? u : ""); free(u);
    u = app_w_to_utf8(og.msg); mk_json_kstr(j, "message", u ? u : ""); free(u);
    mk_json_kbool(j, "message_is_error", og.msg_err);
    mk_json_key(j, "view");
    mk_json_begin_object(j);
    mk_json_kint(j, "client_w", og.vw);
    mk_json_kint(j, "client_h", og.vh);
    mk_json_kint(j, "cell_w", cell_w());
    mk_json_kint(j, "cell_h", cell_h());
    mk_json_kint(j, "columns", og.cols);
    mk_json_kint(j, "rows", og.rows);
    mk_json_kint(j, "scroll", og.scroll);
    mk_json_kint(j, "content_h", og.content_h);
    mk_json_kint(j, "first_visible", first_visible() + 1);
    mk_json_end_object(j);
    mk_json_key(j, "pointer");
    mk_json_begin_object(j);
    mk_json_kint(j, "mode", og.mode);
    mk_json_kint(j, "drop_slot", og.drop_valid ? og.drop_slot : -1);
    mk_json_kint(j, "velocity", og.vel);
    mk_json_kint(j, "autoscroll_ticks", (long long)og.ticks);
    mk_json_kint(j, "autoscroll_px", (long long)og.tick_px);
    mk_json_end_object(j);
    mk_json_key(j, "thumbnails");
    mk_json_begin_object(j);
    {
        int vis = 0, missing = visible_missing(&vis);
        mk_json_kint(j, "cached", og.nth);
        mk_json_knum(j, "cache_mib", (double)og.tbytes / 1048576.0);
        mk_json_knum(j, "budget_mib", (double)th_budget() / 1048576.0);
        mk_json_kint(j, "visible", vis);
        mk_json_kint(j, "visible_missing", missing);
        mk_json_kint(j, "arrived", (long long)og.thumbs_in);
        mk_json_kint(j, "requested", (long long)og.thumbs_requested);
    }
    mk_json_end_object(j);
    mk_json_key(j, "timing");
    mk_json_begin_object(j);
    mk_json_knum(j, "open_call_ms", og.open_ms);
    mk_json_knum(j, "open_to_first_complete_screen_ms", og.t_ready > 0 ? og.t_ready - og.t_open : -1.0);
    {
        static double v[4096];
        int cnt = og.n_paint < 4096 ? (int)og.n_paint : 4096, k;
        memcpy(v, og.paint_ms, (size_t)cnt * sizeof v[0]);
        qsort(v, (size_t)cnt, sizeof v[0], cmp_dbl);
        mk_json_kint(j, "paints", (long long)og.n_paint);
        mk_json_knum(j, "paint_p50_ms", cnt ? v[(cnt + 1) / 2 - 1] : 0);
        mk_json_knum(j, "paint_p95_ms", cnt ? v[(int)ceil(0.95 * cnt) - 1] : 0);
        mk_json_knum(j, "paint_max_ms", cnt ? v[cnt - 1] : 0);
        cnt = og.n_frame < 4096 ? (int)og.n_frame : 4096;
        memcpy(v, og.frame_ms, (size_t)cnt * sizeof v[0]);
        qsort(v, (size_t)cnt, sizeof v[0], cmp_dbl);
        k = cnt;
        mk_json_kint(j, "frames", (long long)og.n_frame);
        mk_json_knum(j, "frame_p50_ms", k ? v[(k + 1) / 2 - 1] : 0);
        mk_json_knum(j, "frame_p95_ms", k ? v[(int)ceil(0.95 * k) - 1] : 0);
        mk_json_knum(j, "frame_max_ms", k ? v[k - 1] : 0);
    }
    mk_json_end_object(j);
    mk_json_key(j, "toolbar");
    mk_json_begin_array(j);
    for (i = 0; i < og.ntb + 2; i++) {
        const OTb *b = i < og.ntb ? &og.tb[i] : &og.sbtn[i - og.ntb];
        if (b->act <= 0) continue;
        mk_json_begin_object(j);
        mk_json_kstr(j, "action", k_aname[b->act]);
        u = app_w_to_utf8(b->text); mk_json_kstr(j, "text", u ? u : ""); free(u);
        mk_json_kbool(j, "enabled", b->enabled);
        mk_json_kbool(j, "pressed", b->pressed);
        mk_json_end_object(j);
    }
    mk_json_end_array(j);
    mk_json_end_object(j);
    free(ps);
}

static int by_name(const char *name)
{
    int i;
    for (i = 1; i < A__COUNT; i++) if (!strcmp(k_aname[i], name)) return i;
    return 0;
}

static int visible_cell_point(int i, int *x, int *y)
{
    RECT b;
    if (i < 0 || i >= og.plan.n) return 0;
    b = img_box(i);
    *x = (b.left + b.right) / 2;
    *y = (b.top + b.bottom) / 2;
    return b.top >= -S(4) && b.bottom <= og.vh + S(4);
}

static void present(void)                                                 /* an off-screen window gets no WM_PAINT: paint it as the paint message would */
{
    HDC dc = GetDC(og.view);
    if (dc) { view_paint(dc, og.vw, og.vh); ReleaseDC(og.view, dc); }
}

static void tick_once(void)                                               /* one timer tick as the message loop has it: the handler, the paint, then what has arrived */
{
    double t0 = app_ms();
    st_send(og.view, WM_TIMER, TIMER_SCROLL, 0);
    present();
    og.frame_ms[og.n_frame++ % 4096] = app_ms() - t0;
    st_pump(0);
}

static LPARAM pt_lp(int x, int y) { return MAKELPARAM((short)x, (short)y); }

/* org-click <page> [ctrl|shift]   org-down <page>   org-move <x> <y>   org-move-edge top|bottom [px beyond the edge]   org-move-gap <page>   org-tick <n>   org-up
 * org-tick-until <page> <max>   org-drag <page> <gap>   org-band <x0> <y0> <x1> <y1>   org-key <KEY>   org-cmd <action> [text]   org-range "<text>"
 * org-add <path> [gap]   org-drop <gap> <path>...   org-blank   org-save   org-save-as <path>   org-extract <page> <path>   org-backup-dir <dir>
 * org-scroll <px>   org-wheel <delta> [ctrl]   org-client <w> <h> (points of the window at 96 dpi)   org-size <0|1|2>   org-shot <name>   org-open   org-close   org-thumb-menu <page> <CmdName>
 * org-assert-plan "<tokens>"   org-assert-sel "<list>"   org-assert-dirty <0|1>   org-assert-depth <undo> <redo>   org-assert-scroll-gt <px>   org-assert-open <0|1>
 * org-assert-message "<text>"   org-assert-visible <page>   org-assert-thumbs                (a page number is 1-based; a gap is the slot before that page, n+1 = the end) */
int org_selftest(char **t, int n)
{
    int x = 0, y = 0, i;
    if (strncmp(t[0], "org-", 4) != 0) return 0;
    if (!strcmp(t[0], "org-open")) { org_open(); if (!og.open) st_fail("the organiser did not open (is a document open?)"); return 1; }
    if (!strcmp(t[0], "org-close")) { org_close(); return 1; }
    if (!strcmp(t[0], "org-close-box")) { if (og.open) SendMessageW(og.frame, WM_CLOSE, 0, 0); return 1; }                         /* what the close box does */
    if (!strcmp(t[0], "org-save-delay") && n >= 2) { dt_test_org_delay(atoi(t[1])); return 1; }
    if (!strcmp(t[0], "org-backup-dir") && n >= 2) { wchar_t w[1040]; char *u; st_resolve(t[1], w, 1040); u = app_w_to_utf8(w); if (u) { mk_global_init(u); og.has_backup_dir = 1; } free(u); return 1; }
    if (!strcmp(t[0], "org-thumb-menu") && n >= 3) { int id = cmd_by_name(t[2]); if (!id) st_fail("unknown command %s", t[2]); else cmd_thumb_pick(atoi(t[1]) - 1, id); return 1; }
    if (!strcmp(t[0], "org-extract") && n >= 3) {
        wchar_t w[1040];
        char *u;
        int p = atoi(t[1]) - 1;
        st_resolve(t[2], w, 1040);
        u = app_w_to_utf8(w);
        if (u) { mk_plan_entry e = {0, p, 0, 0, 0, 0}; dt_org_extract(&e, 1, u, frame_doc(), 2); }
        free(u);
        return 1;
    }
    if (!strcmp(t[0], "org-extract-sel") && n >= 2 && og.open) {                  /* the selected pages of the window into this file (the toolbar's button, with the name given) */
        wchar_t w[1040];
        st_resolve(t[1], w, 1040);
        act_extract(w);
        return 1;
    }
    if (!strcmp(t[0], "org-assert-open") && n >= 2) { if (og.open != atoi(t[1])) st_fail("open is %d, want %s", og.open, t[1]); return 1; }
    if (!og.open) { st_fail("%s: the organiser is not open", t[0]); return 1; }
    if (!strcmp(t[0], "org-click") && n >= 2) {
        int fl = MK_LBUTTON | (n >= 3 && !strcmp(t[2], "ctrl") ? MK_CONTROL : 0) | (n >= 3 && !strcmp(t[2], "shift") ? MK_SHIFT : 0);
        if (!visible_cell_point(atoi(t[1]) - 1, &x, &y)) { st_fail("page %s is not in view", t[1]); return 1; }
        st_send(og.view, WM_LBUTTONDOWN, (WPARAM)fl, pt_lp(x, y));
        st_send(og.view, WM_LBUTTONUP, 0, pt_lp(x, y));
    }
    else if (!strcmp(t[0], "org-down") && n >= 2) {
        if (!visible_cell_point(atoi(t[1]) - 1, &x, &y)) { st_fail("page %s is not in view", t[1]); return 1; }
        st_send(og.view, WM_LBUTTONDOWN, MK_LBUTTON, pt_lp(x, y));
    }
    else if (!strcmp(t[0], "org-move") && n >= 3) st_send(og.view, WM_MOUSEMOVE, MK_LBUTTON, pt_lp(atoi(t[1]), atoi(t[2])));
    else if (!strcmp(t[0], "org-move-edge") && n >= 2) {
        int beyond = n >= 3 ? atoi(t[2]) : 0, mx = og.vw / 2;
        int yy = !strcmp(t[1], "top") ? S(10) - beyond : og.vh - S(10) + beyond;
        st_send(og.view, WM_MOUSEMOVE, MK_LBUTTON, pt_lp(mx, yy));
    }
    else if (!strcmp(t[0], "org-move-gap") && n >= 2) {
        int g = atoi(t[1]) - 1;
        if (g >= og.plan.n) { if (!visible_cell_point(og.plan.n - 1, &x, &y)) { st_fail("the last page is not in view"); return 1; } x = cell_rect(og.plan.n - 1).right - S(14); }
        else { if (!visible_cell_point(g, &x, &y)) { st_fail("page %s is not in view", t[1]); return 1; } x = cell_rect(g).left + S(16); }
        st_send(og.view, WM_MOUSEMOVE, MK_LBUTTON, pt_lp(x, y));
    }
    else if (!strcmp(t[0], "org-tick") && n >= 2) {
        for (i = 0; i < atoi(t[1]); i++) tick_once();
    }
    else if (!strcmp(t[0], "org-scrollrun") && n >= 3) {                       /* the wheel through the whole document: scroll, paint, as the wheel handler does */
        for (i = 0; i < atoi(t[1]); i++) {
            double t0 = app_ms();
            scroll_to(og.scroll + atoi(t[2]));
            present();
            og.frame_ms[og.n_frame++ % 4096] = app_ms() - t0;
            st_pump(0);
        }
    }
    else if (!strcmp(t[0], "org-restore") && n >= 2) {
        RECT rr;
        int k = atoi(t[1]) - 1;
        if (!visible_cell_point(k, &x, &y)) { st_fail("page %s is not in view", t[1]); return 1; }
        rr = restore_rect(k);
        x = (rr.left + rr.right) / 2; y = (rr.top + rr.bottom) / 2;
        st_send(og.view, WM_LBUTTONDOWN, MK_LBUTTON, pt_lp(x, y));
        st_send(og.view, WM_LBUTTONUP, 0, pt_lp(x, y));
    }
    else if (!strcmp(t[0], "org-band-pages") && n >= 3) {                      /* from the margin level with page a to the middle of page b, through the real mouse messages */
        int a = atoi(t[1]) - 1, b = atoi(t[2]) - 1, x0, y0, x1, y1, k;
        if (!visible_cell_point(a, &x0, &y0) || !visible_cell_point(b, &x1, &y1)) { st_fail("pages %s and %s are not both in view", t[1], t[2]); return 1; }
        x0 = grid_x0() - 2;
        if (x0 < 1) { st_fail("there is no margin left of the grid"); return 1; }
        st_send(og.view, WM_LBUTTONDOWN, MK_LBUTTON, pt_lp(x0, y0));
        for (k = 1; k <= 5; k++) st_send(og.view, WM_MOUSEMOVE, MK_LBUTTON, pt_lp(x0 + (x1 - x0) * k / 5, y0 + (y1 - y0) * k / 5));
        st_send(og.view, WM_LBUTTONUP, 0, pt_lp(x1, y1));
    }
    else if (!strcmp(t[0], "org-tick-until") && n >= 3) {
        int k = atoi(t[1]) - 1, max = atoi(t[2]);
        for (i = 0; i < max && !visible_cell_point(k, &x, &y); i++) tick_once();
        if (!visible_cell_point(k, &x, &y)) st_fail("page %s did not come into view after %d autoscroll ticks (scroll %d)", t[1], max, og.scroll);
    }
    else if (!strcmp(t[0], "org-up")) st_send(og.view, WM_LBUTTONUP, 0, pt_lp(og.pt.x, og.pt.y));
    else if (!strcmp(t[0], "org-drag") && n >= 3) {
        int g = atoi(t[2]) - 1, k;
        if (!visible_cell_point(atoi(t[1]) - 1, &x, &y)) { st_fail("page %s is not in view", t[1]); return 1; }
        st_send(og.view, WM_LBUTTONDOWN, MK_LBUTTON, pt_lp(x, y));
        if (g >= og.plan.n) { int lx = 0, ly = 0; if (!visible_cell_point(og.plan.n - 1, &lx, &ly)) { st_fail("the last page is not in view"); return 1; } x = cell_rect(og.plan.n - 1).right - S(14); y = ly; }
        else { int gx = 0, gy = 0; if (!visible_cell_point(g, &gx, &gy)) { st_fail("page %s is not in view", t[2]); return 1; } x = cell_rect(g).left + S(16); y = gy; }
        for (k = 1; k <= 6; k++) st_send(og.view, WM_MOUSEMOVE, MK_LBUTTON, pt_lp(og.down_pt.x + (x - og.down_pt.x) * k / 6, og.down_pt.y + (y - og.down_pt.y) * k / 6));
        st_send(og.view, WM_LBUTTONUP, 0, pt_lp(x, y));
    }
    else if (!strcmp(t[0], "org-band") && n >= 5) {
        int k, x0 = atoi(t[1]), y0 = atoi(t[2]), x1 = atoi(t[3]), y1 = atoi(t[4]);
        st_send(og.view, WM_LBUTTONDOWN, MK_LBUTTON, pt_lp(x0, y0));
        for (k = 1; k <= 5; k++) st_send(og.view, WM_MOUSEMOVE, MK_LBUTTON, pt_lp(x0 + (x1 - x0) * k / 5, y0 + (y1 - y0) * k / 5));
        st_send(og.view, WM_LBUTTONUP, 0, pt_lp(x1, y1));
    }
    else if (!strcmp(t[0], "org-key") && n >= 2) {
        int mods = 0;
        unsigned vk = !_stricmp(t[1], "LBRACKET") ? VK_OEM_4 : !_stricmp(t[1], "RBRACKET") ? VK_OEM_6 : st_vk(t[1], &mods);
        if (!vk) { st_fail("unknown key %s", t[1]); return 1; }
        app_set_mods_override(mods);
        st_send(og.view, (mods & KM_ALT) ? WM_SYSKEYDOWN : WM_KEYDOWN, vk, 1);
        app_set_mods_override(-1);
    }
    else if (!strcmp(t[0], "org-cmd") && n >= 2) { int a = by_name(t[1]); if (!a) st_fail("unknown organiser action %s", t[1]); else do_action(a); }
    else if (!strcmp(t[0], "org-range") && n >= 2) {
        do_range_open();
        if (!og.range_on) { st_fail("the range box did not open"); return 1; }
        { wchar_t *w = app_utf8_to_w(t[1]); if (w) { SetWindowTextW(og.edit, w); free(w); } }
        st_send(og.edit, WM_KEYDOWN, VK_RETURN, 1);
    }
    else if (!strcmp(t[0], "org-add") && n >= 2) {
        wchar_t w[1040], *l[1] = {w};
        st_resolve(t[1], w, 1040);
        begin_insert(l, 1, n >= 3 ? (atoi(t[2]) - 1 > og.plan.n ? og.plan.n : atoi(t[2]) - 1) : op_insert_pos(&og.plan));
    }
    else if (!strcmp(t[0], "org-drop") && n >= 3) {                          /* what WM_DROPFILES does after it has read the files and the point */
        wchar_t *l[MAX_BATCH + 1];
        int k, cnt = 0;
        for (k = 2; k < n && cnt <= MAX_BATCH; k++) { l[cnt] = (wchar_t *)malloc(1040 * sizeof(wchar_t)); st_resolve(t[k], l[cnt], 1040); cnt++; }
        drop_files(l, cnt, atoi(t[1]) - 1 > og.plan.n ? og.plan.n : atoi(t[1]) - 1);
        for (k = 0; k < cnt; k++) free(l[k]);
    }
    else if (!strcmp(t[0], "org-blank")) act_blank(op_insert_pos(&og.plan));
    else if (!strcmp(t[0], "org-save")) do_save(0, NULL);
    else if (!strcmp(t[0], "org-save-as") && n >= 2) { wchar_t w[1040]; st_resolve(t[1], w, 1040); do_save(1, w); }
    else if (!strcmp(t[0], "org-scroll") && n >= 2) scroll_to(atoi(t[1]));
    else if (!strcmp(t[0], "org-wheel") && n >= 2) st_send(og.view, WM_MOUSEWHEEL, MAKEWPARAM(n >= 3 && !strcmp(t[2], "ctrl") ? MK_CONTROL : 0, (short)atoi(t[1])), 0);
    else if (!strcmp(t[0], "org-client") && n >= 3) {
        RECT rc = {0, 0, S(atoi(t[1])), S(atoi(t[2]))};
        AdjustWindowRectExForDpi(&rc, (DWORD)GetWindowLongW(og.frame, GWL_STYLE), FALSE, (DWORD)GetWindowLongW(og.frame, GWL_EXSTYLE), (UINT)og.dpi);
        SetWindowPos(og.frame, NULL, 0, 0, rc.right - rc.left, rc.bottom - rc.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    else if (!strcmp(t[0], "org-size") && n >= 2) { set_size(atoi(t[1])); update_state(); }
    else if (!strcmp(t[0], "org-shot") && n >= 2) st_shot(og.frame, t[1]);
    else if (!strcmp(t[0], "org-dpi") && n >= 2) {                              /* the organiser moved to a monitor of another scale (the message the system sends) */
        RECT r;
        int d = atoi(t[1]);
        GetWindowRect(og.frame, &r);
        r.right = r.left + MulDiv(r.right - r.left, d, og.dpi);
        r.bottom = r.top + MulDiv(r.bottom - r.top, d, og.dpi);
        st_send(og.frame, WM_DPICHANGED, MAKEWPARAM(d, d), (LPARAM)&r);
    }
    else if (!strcmp(t[0], "org-assert-plan") && n >= 2) {
        wchar_t *ps = (wchar_t *)malloc((size_t)(og.plan.n * 20 + 64) * sizeof(wchar_t)), *want = app_utf8_to_w(t[1]);
        if (ps && want) { plan_string(ps, (size_t)(og.plan.n * 20 + 64)); if (wcscmp(ps, want)) { char *u = app_w_to_utf8(ps); st_fail("the plan is \"%s\", want \"%s\"", u ? u : "", t[1]); free(u); } }
        free(ps); free(want);
    }
    else if (!strcmp(t[0], "org-assert-at") && n >= 3) {                       /* the token at a 1-based position (a long plan does not fit one script line) */
        int p = atoi(t[1]);
        wchar_t tok[40], *want = app_utf8_to_w(t[2]);
        if (p < 1 || p > og.plan.n) st_fail("position %s is outside the plan of %d pages", t[1], og.plan.n);
        else {
            ent_token(&og.plan.e[p - 1], tok);
            if (want && wcscmp(tok, want)) { char *u = app_w_to_utf8(tok); st_fail("position %s holds \"%s\", want \"%s\"", t[1], u ? u : "", t[2]); free(u); }
        }
        free(want);
    }
    else if (!strcmp(t[0], "org-assert-sel") && n >= 2) {
        wchar_t ss[600], *want = app_utf8_to_w(t[1]);
        sel_string(ss, 600);
        if (want && wcscmp(ss, want)) { char *u = app_w_to_utf8(ss); st_fail("the selection is \"%s\", want \"%s\"", u ? u : "", t[1]); free(u); }
        free(want);
    }
    else if (!strcmp(t[0], "org-assert-dirty") && n >= 2) { if (is_dirty() != atoi(t[1])) st_fail("dirty is %d, want %s", is_dirty(), t[1]); }
    else if (!strcmp(t[0], "org-assert-depth") && n >= 3) { if (og.hist.nu != atoi(t[1]) || og.hist.nr != atoi(t[2])) st_fail("undo/redo depth is %d/%d, want %s/%s", og.hist.nu, og.hist.nr, t[1], t[2]); }
    else if (!strcmp(t[0], "org-assert-scroll-gt") && n >= 2) { if (og.scroll <= atoi(t[1])) st_fail("the scroll position is %d, want more than %s", og.scroll, t[1]); }
    else if (!strcmp(t[0], "org-assert-visible") && n >= 2) { if (!visible_cell_point(atoi(t[1]) - 1, &x, &y)) st_fail("page %s is not in view (scroll %d)", t[1], og.scroll); }
    else if (!strcmp(t[0], "org-assert-message") && n >= 2) {
        wchar_t *w = app_utf8_to_w(t[1]);
        if (w && !wcsstr(og.msg, w)) { char *u = app_w_to_utf8(og.msg); st_fail("the message is \"%s\", want it to contain \"%s\"", u ? u : "", t[1]); free(u); }
        free(w);
    }
    else if (!strcmp(t[0], "org-assert-thumbs")) {                              /* every visible page has its thumbnail */
        int missing = visible_missing(NULL);
        if (missing) st_fail("%d visible pages have no thumbnail", missing);
    }
    else st_fail("unknown organiser command %s", t[0]);
    return 1;
}
