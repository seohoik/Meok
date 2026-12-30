/* find.c: the find bar (design 6.2): `Ctrl+F` or `/` puts the keyboard in the search box of the toolbar; Enter and F3 go to the next
 * match, Shift+F3 and Shift+Enter to the previous one; every match is highlighted and the matches are counted ("3 / 17").
 *
 * The search runs on the doc thread, one page per turn of its loop, starting at the page on the screen and wrapping round, so the
 * first match shows after one page of work and a visible page never waits for more than one page of search (design 4.2). Results
 * come back in batches; they are kept sorted by page, so "3 / 17" is a position in document order once the scan is complete. A new
 * search or a changed text cancels the running one. The needle is matched against the normalised stream (design 5.2): spaced
 * 홍 길 동, full-width digits and a number broken over two lines all match.
 *
 * IME (checklist 8.6 item 7): while a Hangul syllable is being composed the edit box already holds it, but only the completed
 * syllables are searched (ui_edit_comp_len says how many characters at the end are still composing), so typing 주민 searches 주 and
 * then 주민 and never a doubled or half-built text. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "history.h"

#define MAX_RUNS 48

typedef struct { int page, nq; mk_quad *q; } FHit;

static struct {
    HWND     edit;
    wchar_t  text[256];             /* what the running or last search was started for */
    char     needle[1100];
    unsigned id, from_search;
    int      active, scanning, done, scanned, pages, capped, font_fail, jump_pending, anchor;
    FHit    *h;
    int      nh, cap;
    int      cur_page, cur_k;       /* the current match: its page and its number on that page; cur_page -1 = none yet */
    double   t_start, ms_doc, ms_ui, ms_first;
    struct { char needle[48]; int hits, pages; double ms_doc, ms_ui, ms_first; } run[MAX_RUNS];
    int      nrun;
} fb;
/* C105 (WP-3.2): zero-initialised, so the state is in .bss and not 'in the file'; its non-zero start values are set by find_init_state(), the first thing mk_app_main_utf8 does. */
void find_init_state(void) { fb.cur_page = -1; }

HWND find_edit(void) { return fb.edit; }
void find_attach(HWND edit) { fb.edit = edit; }

static void hits_free(void)
{
    int i;
    for (i = 0; i < fb.nh; i++) free(fb.h[i].q);
    fb.nh = 0;
    fb.cur_page = -1;
    fb.cur_k = 0;
}

static int first_of_page(int page)                       /* the first hit whose page is >= page (binary search) */
{
    int lo = 0, hi = fb.nh;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (fb.h[mid].page < page) lo = mid + 1; else hi = mid;
    }
    return lo;
}

static int cur_index(void)
{
    int i;
    if (fb.cur_page < 0) return -1;
    i = first_of_page(fb.cur_page) + fb.cur_k;
    return i < fb.nh && fb.h[i].page == fb.cur_page ? i : -1;
}

static void set_current(int gi)
{
    fb.cur_page = fb.h[gi].page;
    fb.cur_k = gi - first_of_page(fb.cur_page);
}

static void show_current(void)
{
    int gi = cur_index(), k;
    float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;
    const FHit *h;
    if (gi < 0) return;
    h = &fb.h[gi];
    if (h->nq < 1) return;
    for (k = 0; k < 8; k += 2) {
        const float *f = &h->q[0].ulx;
        if (f[k] < x0) x0 = f[k];
        if (f[k] > x1) x1 = f[k];
        if (f[k + 1] < y0) y0 = f[k + 1];
        if (f[k + 1] > y1) y1 = f[k + 1];
    }
    canvas_reveal(h->page, x0, y0, x1, y1);
}

/* ------------------------------------------------------------------ starting and stopping */

static void trimmed(wchar_t *s)
{
    size_t n = wcslen(s), a = 0;
    while (n > 0 && (s[n - 1] == L' ' || s[n - 1] == L'\t')) s[--n] = 0;
    while (s[a] == L' ' || s[a] == L'\t') a++;
    if (a) memmove(s, s + a, (n - a + 1) * sizeof(wchar_t));
}

static void start(const wchar_t *text)
{
    char *u;
    dt_find_cancel();
    hits_free();
    fb.id++;
    fb.needle[0] = 0;
    _snwprintf(fb.text, 256, L"%ls", text);
    fb.active = fb.scanning = fb.done = fb.capped = fb.font_fail = 0;
    fb.scanned = 0;
    fb.ms_first = fb.ms_doc = fb.ms_ui = 0;
    fb.pages = canvas_pages();
    if (!fb.text[0] || canvas_state() != 2) { fb.active = 0; frame_toolbar_changed(); canvas_invalidate(); return; }
    u = app_w_to_utf8(fb.text);
    snprintf(fb.needle, sizeof fb.needle, "%s", u ? u : "");
    free(u);
    fb.anchor = canvas_page() - 1;
    fb.active = fb.scanning = fb.jump_pending = 1;
    fb.t_start = app_ms();
    dt_find_start(fb.id, fb.needle, 0, fb.anchor, frame_doc());
    frame_toolbar_changed();
    canvas_invalidate();
}

static void committed_text(wchar_t *buf, int n)
{
    int len, comp;
    GetWindowTextW(fb.edit, buf, n);
    len = (int)wcslen(buf);
    comp = ui_edit_comp_len(fb.edit);
    if (comp > len) comp = len;
    buf[len - comp] = 0;
    trimmed(buf);
}

void find_text_changed(void)
{
    wchar_t t[256];
    if (!fb.edit) return;
    committed_text(t, 256);
    if (!wcscmp(t, fb.text)) return;                      /* only the unfinished syllable changed: nothing to search for yet */
    start(t);
}

void find_text(const wchar_t *text)
{
    if (!fb.edit) return;
    SetWindowTextW(fb.edit, text);                        /* EN_CHANGE starts the search */
    find_text_changed();
}

void find_text_from_search(const wchar_t *text) { find_text(text); fb.from_search = fb.active ? fb.id : 0; }

void find_open(void)
{
    if (!fb.edit) return;
    if (!frame_toolbar_shown()) frame_toggle_toolbar();   /* 1.1: the search box is part of the toolbar: with the toolbar hidden the keys went into a box that nobody saw */
    app_set_focus(fb.edit);
    SendMessageW(fb.edit, EM_SETSEL, 0, -1);
}

void find_close(void)
{
    dt_find_cancel();
    hits_free();
    fb.active = fb.scanning = fb.done = 0;
    fb.text[0] = 0;
    fb.needle[0] = 0;
    if (fb.edit) SetWindowTextW(fb.edit, L"");
    app_set_focus(app_main_target());
    frame_toolbar_changed();
    canvas_invalidate();
}

void find_doc_changed(void)
{
    dt_find_cancel();
    hits_free();
    fb.active = fb.scanning = fb.done = 0;
    fb.text[0] = 0;
    fb.needle[0] = 0;
    if (fb.edit) SetWindowTextW(fb.edit, L"");
}

/* ------------------------------------------------------------------ results from the doc thread */

static int add_page_block(const dt_find *f, int from, int to, int *qoff)       /* hits from..to-1 of the batch are all on one page */
{
    int pos = first_of_page(f->page[from]), n = to - from, i, k;
    while (pos < fb.nh && fb.h[pos].page == f->page[from]) pos++;               /* a later batch of the same page goes after the earlier hits */
    if (fb.nh + n > fb.cap) {
        int nc = fb.cap ? fb.cap * 2 : 256;
        FHit *nh;
        while (nc < fb.nh + n) nc *= 2;
        nh = (FHit *)realloc(fb.h, (size_t)nc * sizeof *nh);
        if (!nh) return -1;
        fb.h = nh; fb.cap = nc;
    }
    memmove(fb.h + pos + n, fb.h + pos, (size_t)(fb.nh - pos) * sizeof *fb.h);
    for (i = 0, k = pos; i < n; i++, k++) {
        int nq = f->nq[from + i];
        fb.h[k].page = f->page[from];
        fb.h[k].nq = nq;
        fb.h[k].q = (mk_quad *)malloc((size_t)(nq ? nq : 1) * sizeof(mk_quad));
        if (fb.h[k].q && nq) memcpy(fb.h[k].q, f->q + *qoff, (size_t)nq * sizeof(mk_quad));
        else if (!fb.h[k].q) fb.h[k].nq = 0;
        *qoff += nq;
    }
    fb.nh += n;
    return pos;
}

void find_on_result(dt_find *f)
{
    int i, qoff = 0, first_page = f->nh > 0 ? f->page[0] : -1, cur_gi = cur_index(), inserted_before = 0;
    if (f->doc != frame_doc() || f->find != fb.id || !fb.active) { dt_find_free(f); return; }
    if (f->done && f->font_fail) {                                    /* design 5.1: no count when the font loader failed */
        hits_free();
        fb.font_fail = 1; fb.scanning = 0; fb.done = 1;
        frame_notice(ui_w(US_ERR_FONTS));
        dt_find_free(f);
        frame_toolbar_changed();
        canvas_invalidate();
        return;
    }
    fb.scanned = f->scanned;
    fb.pages = f->pages;
    for (i = 0; i < f->nh;) {
        int j = i, pos;
        while (j < f->nh && f->page[j] == f->page[i]) j++;
        pos = add_page_block(f, i, j, &qoff);
        if (pos < 0) break;
        if (cur_gi >= 0 && pos <= cur_gi) { cur_gi += j - i; inserted_before = 1; }
        i = j;
    }
    if (inserted_before && cur_gi >= 0 && cur_gi < fb.nh) set_current(cur_gi);      /* the current match keeps its identity */
    if (fb.jump_pending && fb.nh > 0 && first_page >= 0) {
        set_current(first_of_page(first_page));
        fb.jump_pending = 0;
        fb.ms_first = app_ms() - fb.t_start;                          /* the first match is on the screen */
        show_current();
    }
    if (f->done && f->unread > 0) {                                  /* 1.0.3: "no match" is not the whole truth then */
        wchar_t t[200];
        _snwprintf(t, 200, ui_w(US_FIND_UNREAD), f->unread);
        frame_notice(t);
    }
    if (f->done && fb.nh == 0 && fb.from_search && fb.from_search == fb.id) frame_notice(ui_w(US_FIND_ELSEWHERE));      /* the index knows it from a scan, a comment, a bookmark or the title */
    if (f->done) {
        fb.scanning = 0; fb.done = 1; fb.capped = f->capped; fb.ms_doc = f->ms; fb.ms_ui = app_ms() - fb.t_start;
        if (fb.nrun < MAX_RUNS) {
            snprintf(fb.run[fb.nrun].needle, sizeof fb.run[0].needle, "%s", fb.needle);
            fb.run[fb.nrun].hits = fb.nh; fb.run[fb.nrun].pages = f->pages; fb.run[fb.nrun].ms_doc = f->ms; fb.run[fb.nrun].ms_ui = fb.ms_ui; fb.run[fb.nrun].ms_first = fb.ms_first;
            fb.nrun++;
        }
    }
    dt_find_free(f);
    frame_toolbar_changed();
    canvas_invalidate();
}

/* ------------------------------------------------------------------ next, previous */

void find_step(int dir)
{
    int gi, p;
    if (!fb.active || fb.nh < 1) {
        wchar_t t[256];
        if (fb.edit && !fb.active) { committed_text(t, 256); if (t[0]) start(t); }
        return;
    }
    gi = cur_index();
    if (gi < 0) {                                                     /* nothing current yet: the first match from the page on the screen */
        p = canvas_page() - 1;
        gi = dir > 0 ? first_of_page(p) : first_of_page(p) - 1;
        if (gi >= fb.nh) gi = 0;
        if (gi < 0) gi = fb.nh - 1;
    } else gi = (gi + dir + fb.nh) % fb.nh;
    set_current(gi);
    show_current();
    frame_toolbar_changed();
    canvas_invalidate();
}

void find_enter(int shift)
{
    wchar_t t[256];
    if (!fb.edit) return;
    if (app_ms() - ui_edit_last_ime_end(fb.edit) < 60.0) return;       /* this Enter completed a syllable: the search for it is already on its way */
    committed_text(t, 256);
    if (wcscmp(t, fb.text)) { start(t); return; }
    find_step(shift ? -1 : 1);
}

/* ------------------------------------------------------------------ painting and the count */

void find_paint_page(HDC dc, int page0, int px, int py, float scale)
{
    int i, k, cur = cur_index();
    if (!fb.active || fb.nh < 1) return;
    for (i = first_of_page(page0); i < fb.nh && fb.h[i].page == page0; i++)
        for (k = 0; k < fb.h[i].nq; k++) ov_quad(dc, &fb.h[i].q[k], px, py, scale, i == cur ? RGB(0xFF, 0x80, 0x00) : RGB(0xFF, 0xD9, 0x00), i == cur ? 150 : 110);
}

void find_count_text(wchar_t *buf, size_t n)
{
    buf[0] = 0;
    if (!fb.active || fb.font_fail) return;
    if (fb.scanning) { _snwprintf(buf, n, ui_w(US_FIND_SCANNING), fb.nh); return; }
    if (fb.nh == 0) { _snwprintf(buf, n, L"%ls", ui_w(US_FIND_NONE)); return; }
    _snwprintf(buf, n, ui_w(fb.capped ? US_FIND_CAPPED : US_FIND_COUNT), cur_index() + 1, fb.nh);
}

void find_dump(mk_json_out *j)
{
    int i;
    wchar_t cnt[64];
    char *u;
    find_count_text(cnt, 64);
    mk_json_begin_object(j);
    u = app_w_to_utf8(fb.text); mk_json_kstr(j, "text", u ? u : ""); free(u);
    mk_json_kstr(j, "needle", fb.needle);
    u = app_w_to_utf8(cnt); mk_json_kstr(j, "count_text", u ? u : ""); free(u);
    mk_json_kbool(j, "active", fb.active);
    mk_json_kbool(j, "scanning", fb.scanning);
    mk_json_kbool(j, "done", fb.done);
    mk_json_kbool(j, "capped", fb.capped);
    mk_json_kbool(j, "font_fail", fb.font_fail);
    mk_json_kint(j, "scanned_pages", fb.scanned);
    mk_json_kint(j, "pages", fb.pages);
    mk_json_kint(j, "hits", fb.nh);
    mk_json_kint(j, "current", cur_index() + 1);
    mk_json_kint(j, "current_page", fb.cur_page + 1);
    mk_json_kint(j, "start_page", fb.anchor + 1);
    mk_json_knum(j, "doc_thread_ms", fb.ms_doc);
    mk_json_knum(j, "ui_ms", fb.ms_ui);
    mk_json_knum(j, "first_match_ms", fb.ms_first);
    mk_json_kint(j, "comp_len", fb.edit ? ui_edit_comp_len(fb.edit) : 0);
    mk_json_key(j, "hit_list");                                       /* the first 300: page and the box of the first quad */
    mk_json_begin_array(j);
    for (i = 0; i < fb.nh && i < 300; i++) {
        mk_json_begin_object(j);
        mk_json_kint(j, "page", fb.h[i].page + 1);
        mk_json_kint(j, "quads", fb.h[i].nq);
        if (fb.h[i].nq > 0) {
            mk_json_knum(j, "x0", fb.h[i].q[0].ulx); mk_json_knum(j, "y0", fb.h[i].q[0].uly);
            mk_json_knum(j, "x1", fb.h[i].q[0].lrx); mk_json_knum(j, "y1", fb.h[i].q[0].lry);
        }
        mk_json_end_object(j);
    }
    mk_json_end_array(j);
    mk_json_key(j, "runs");                                           /* every finished search of this run: for the timings */
    mk_json_begin_array(j);
    for (i = 0; i < fb.nrun; i++) {
        mk_json_begin_object(j);
        mk_json_kstr(j, "needle", fb.run[i].needle);
        mk_json_kint(j, "hits", fb.run[i].hits);
        mk_json_kint(j, "pages", fb.run[i].pages);
        mk_json_knum(j, "doc_thread_ms", fb.run[i].ms_doc);
        mk_json_knum(j, "ui_ms", fb.run[i].ms_ui);
        mk_json_knum(j, "first_match_ms", fb.run[i].ms_first);
        mk_json_end_object(j);
    }
    mk_json_end_array(j);
    mk_json_end_object(j);
}
