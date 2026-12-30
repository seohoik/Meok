/* pii_panel.c: the review panel (design 5.3.7; WP-1.16). Nothing is applied from a scan: it only fills this list (C#3).
 *
 * The window is one custom-drawn child of the frame, like the other task panels (320 px, shown only while in use), with two real edit boxes
 * (the name to add and its Latin form). Above the list: the scan button, the types, the name box, the resident-number mask and the
 * representative-number switch; the list shows the hits in groups (주민등록번호, 전화번호, 이름, 이름일 수 있음, 문서 정보·주석·책갈피, the marks of the person),
 * each group with a tri-state box and "N개 중 M개 선택"; propagated names (decision 0008) sit under their source. The footer counts what is selected
 * and holds [영역 직접 추가] and the one primary button [적용 ▸].
 *
 * The scan is a job on the doc thread (dt_job). It reports progress through a shared mk_progress that the status bar polls, Esc sets its abort flag,
 * and the answer (RM_SCAN) is posted to this window. The UI thread never calls the core; the hits are copies.
 *
 * Keys (5.3.7), with the list focused: Up and Down move, Space toggles, Enter or F8 jump to the hit on the page (Shift+F8 the previous one), A
 * checks and R unchecks the whole group, Ctrl+A then Space toggles everything, Delete unchecks, Alt+Enter puts the text on the allow list, Esc
 * cancels a running scan. Left and Right fold a group. The window has no input context, so these letters work in Hangul mode (design 6.5). */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "red_ui.h"
#include "annot_ui.h"
#include "dialogs.h"
#include "history.h"

#include <commctrl.h>
#include <imm.h>

#define PANEL_CLASS L"MEOK_PIIPANEL"
#define T_PULSE 0x9A1
#define S(x) MulDiv((x), pp.dpi ? pp.dpi : 96, 96)

enum { C_FIND, C_CLOSE, C_T_NAME, C_T_RRN, C_T_PHONE, C_T_OTHER, C_PLUS, C_RRN6, C_RRN7, C_RRNF, C_REP, C_AREA, C_APPLY, C_OCR, C__COUNT, C_CHIPX = C__COUNT };      /* C_CHIPX + i: the chip of name i, which has its place in the list of names */
enum { PR_GROUP = 1, PR_CHIPS, PR_HIT, PR_MARK, PR_WARN };
typedef struct { int kind, g, idx, y, h; } PRow;
typedef struct { char name[64], latin[64]; RECT r; } RName;                 /* r: its chip, from the top of the first row of chips */
/* 1.1: who starts a search. The program, because the document changed: it says nothing unless something was lost. One that follows something else (a name was added, the mask was changed, pages were read):
 * it says what it found. The person, with the button or the command: the list is shown from its top and takes the keyboard. */
enum { HOW_QUIET = 1, HOW_FOLLOW, HOW_PERSON };
#define QUICK_MS 1500.0                              /* 1.1: a list that was made in this time is made again after every change of the document; one that took longer waits for Apply or for the person */
typedef struct { char code[40]; wchar_t text[300]; int page; } Warn;
typedef struct { unsigned doc, serial; mk_name_query *names; int nn; unsigned types; int rrn_mask, rep, ctx, sweep, propagate, delay; char allow[1100], stop[1100]; mk_progress *prog; RMsg *answer; } ScanArg;
/* 1.1: one step of the reading of the scanned pages, sent to the doc thread and back to the panel as WM_MK_OCR. b: the batch (NULL: this step makes it); whoever holds the message holds b */
typedef struct { unsigned doc, serial; int ok, state; mk_ocr_batch *b; mk_ocr_batch_info in; char code[48], msg[400]; } OcrMsg;
#define MAX_WARN 8

static struct {
    HWND     hwnd, e_name, e_latin;
    int      visible, dpi, cw, ch, scroll, mw, mh;
    HDC      mdc;
    HBITMAP  mbmp, mold;
    HFONT    bold;
    int      bold_dpi;
    /* options */
    int      t_name, t_rrn, t_phone, rrn_mask, rep, propagate;
    unsigned run_types, list_types;                /* 1.0.1: the same for the types: the verifier looks for them once more (V11) */
    int      list_numbering;                       /* 1.0.1: RMsg.numbering of the list */
    int      run_mask, list_mask;                  /* 1.0.1: the mask that the search in flight and the list were made with; the marks and what the verifier looks for go by the list's */
    RName   *names;                                /* 1.1: as many as there are; the ninth one was dropped without a word */
    int      nnames, names_cap;
    RECT     chips;                                /* 1.1: the names in rows, a quarter of the panel at most, then they scroll */
    int      chips_h, chip_scroll;                 /* the height of all rows; how far they are scrolled */
    int      names_rev, run_names, list_names;     /* 1.1: goes up when a name is added or removed; the same of the search in flight and of the list */
    int      run_how;                              /* 1.1: HOW_* of the search in flight */
    HWND     run_focus;                            /* 1.1: where the keyboard was when the person started it */
    int      list_state, list_contents;            /* 1.1: RMsg.state and .contents of the list; -2: made in the document as it was before it was opened again */
    int      rev, fresh;                           /* 1.1: pii_rev, pii_fresh */
    RHit    *past;                                 /* 1.1: items that the person had ticked or cleared and that are not in the list since the document changed: a later search may find them again (Ctrl+Z, a page that is read again) */
    int      npast;
    /* result */
    RHit    *h;
    int      nh, have_scan, propagated_names;
    int     *scanned, n_scanned, *unrel, n_unrel, *picture, n_picture;
    int     *hard, n_hard;                         /* 1.1: pages (0-based) that text recognition found hard to read */
    Warn     warn[MAX_WARN];
    int      nwarn, nstate;                        /* 1.1: the last nstate of them speak of the state of the list (state_rows) and are shown first */
    double   scan_ms;
    /* scan in flight */
    int      scanning, ocr_busy, again;            /* again (1.0.1): a name or the mask changed while a search was running, so another one follows it */
    unsigned ocr_serial;
    int      ocr_flight, ocr_news, ocr_stop, ocr_tried, ocr_none;      /* 1.1: a step is with the doc thread; a page was finished meanwhile; the person stopped it; it went through to the end (what is unread then could not be read); there was nothing to read */
    mk_ocr_batch *ocr_batch;
    mk_ocr_batch_info ocr_in;
    double   ocr_t0;
    int     *ocr_pages, n_ocr_pages;               /* pages (0-based) whose recognised text the last search read; the text lives in the session until the document changes */
    unsigned serial;
    mk_progress *prog;
    int      test_delay;
    /* list */
    int      collapsed[G__COUNT];
    PRow    *rows;
    int      nrows, rcap, cur, all_sel, total_h;
    double   pulse_t;
    RECT     c[C__COUNT], list, foot;
    char     status[200];
    wchar_t  status_w[200];
    int      last_row_key;
    int      where_w, where_raw, where_dirty;       /* WP-2.9c (C83): the width of the location column of a row that is not on a page; where_raw is the widest label, measured when the hits change (WP-4.9) */
    int      lay_cw, lay_ch, lay_dpi, lay_nn, lay_two, lay_ok;      /* WP-4.9 (R21): what layout() was made for: a paint that finds another key lays out again (and counts it) */
    int      warn_h[MAX_WARN], warn_h_cw, warn_h_dpi;      /* WP-4.9: the heights of the notice rows, measured once for a width and a DPI (a GetDC and a text wrap each) */
} pp;
/* WP-4.9 (R21): the index of the hits, built when a scan arrives: id -> index (a hash table), the source of each child hit, and the children of each source in index order. The row builder,
 * `group_of`, `is_child` and the cascade of the check boxes were each a linear search over all hits for every hit (quadratic in the number of hits). */
static struct { int *key, *val, cap; int *par, *chead, *cnext, n; } ix;
/* WP-4.9 (R21): the counts that the paint and the footer show, made when a check box, a group or the list changes, never in a paint: per group (hits, checked), per phone chip, the checked
 * hits and marks, and the distinct pages they lie on. `mk` is the signature of the marks they were made for: marks live in redact_ui.c and change under their own rules. */
static struct { int n[7], s[7], chip_n[4], chip_on[4], sel, pages; int valid, mk_n, mk_on; } cn;
typedef char cn_has_one_slot_per_group[G__COUNT == 7 ? 1 : -1];
/* WP-4.9 (R21): what the window's handlers cost on the UI thread, for the self-test (the state file says "handlers"); never read by the program itself.
 * `layouts_in_paint` counts layout() runs and `counts_in_paint` recounts made while a paint is running (the paint reads the caches: both stay 0); `stale_layouts` counts the paints that found the
 * layout made for another size, DPI, name list or scan state than the one they draw (refresh() makes the layout whenever any of them changes: 0 in every test). */
static struct { double worst_ms, paint_ms, click_ms, key_ms, app_ms; UINT worst_msg; int n, paints, in_paint, layouts_in_paint, stale_layouts, counts_in_paint; } hp;
/* C105 (WP-3.2): zero-initialised, so the state is in .bss and not 'in the file'; its non-zero start values are set by pii_panel_init_state(), the first thing mk_app_main_utf8 does. */
void pii_panel_init_state(void) { pp.t_name = 1; pp.t_rrn = 1; pp.t_phone = 1; pp.propagate = 1; pp.cur = -1; }

static void refresh(void);
static int g_latin_user, g_latin_self;                       /* WP-2.7: the Latin box was typed in by the person; the program is setting it itself */
static int ocr_enabled(void);
static void pii_on_ocr(OcrMsg *m);
static void ocr_push(void);
static void ocr_drop(void);
static void ocr_progress(wchar_t *out, int cap);

/* ------------------------------------------------------------------ small helpers */

static wchar_t *w_of(const char *u) { return app_utf8_to_w(u ? u : ""); }
#define K_TEXT th(TC_TEXT)
#define K_DIM th(TC_TEXT2)

static void rhit_free(RHit *h) { free(h->q); free(h->m); free(h->text); free(h->norm); free(h->ctx); free(h->where); }
static void hits_free(RHit *h, int n) { int i; for (i = 0; i < n; i++) rhit_free(&h[i]); free(h); }
static void rmsg_free_scan(RMsg *m)
{
    if (m->prog) { if (m->prog == pp.prog) pp.prog = NULL; free(m->prog); }
    hits_free(m->h, m->nh); free(m->scanned); free(m->unrel); free(m->picture); free(m->ocr); free(m->hard); free(m);
}

static HFONT bold_font(void)
{
    if (!pp.bold || pp.bold_dpi != pp.dpi) {
        LOGFONTW lf;
        if (pp.bold) DeleteObject(pp.bold);
        GetObjectW(frame_font(), sizeof lf, &lf);
        lf.lfWeight = FW_BOLD;
        pp.bold = CreateFontIndirectW(&lf);
        pp.bold_dpi = pp.dpi;
    }
    return pp.bold ? pp.bold : frame_font();
}

static void count_text(wchar_t *out, size_t n, int total, int sel)
{
    if (ui_is_ko()) _snwprintf(out, n, rs(R_COUNT), total, sel); else _snwprintf(out, n, rs(R_COUNT), sel, total);
}

static const wchar_t *where_label(const char *w)
{
    if (!strncmp(w, "info:", 5)) return rs(R_W_INFO);
    if (!strcmp(w, "xmp")) return rs(R_W_XMP);
    if (strstr(w, ":author")) return rs(R_W_ANN_A);
    if (!strncmp(w, "annotation:", 11) && strstr(w, ":subject")) return rs(R_W_ANN_S);
    if (!strncmp(w, "annotation:", 11)) return rs(R_W_ANN_C);
    if (!strncmp(w, "link:", 5)) return rs(R_W_LINK);
    if (!strncmp(w, "attachment", 10)) return rs(R_W_ATT);
    if (!strncmp(w, "form", 4)) return rs(R_W_FORM);
    if (!strncmp(w, "outline", 7)) return rs(R_W_BM);
    return rs(R_W_OTHER);
}

/* The location text of a row: "p. 3" on a page, else the place ("Comment author", "Bookmark") and the page it hangs on when it has one. */
static void row_label(const RHit *h, wchar_t *buf, size_t n)
{
    if (h->loc == MK_LOC_PAGE && h->page >= 0) _snwprintf(buf, n, rs(R_PAGE), h->page + 1);
    else if (h->page >= 0) _snwprintf(buf, n, L"%ls %d", where_label(h->where ? h->where : ""), h->page + 1);
    else _snwprintf(buf, n, L"%ls", where_label(h->where ? h->where : ""));
}

static unsigned id_slot(int id, int cap) { return ((unsigned)id * 2654435761u) & (unsigned)(cap - 1); }

static int hit_index_by_id(int id)
{
    unsigned k;
    if (!ix.cap) return -1;
    for (k = id_slot(id, ix.cap); ix.val[k] >= 0; k = (k + 1) & (unsigned)(ix.cap - 1)) if (ix.key[k] == id) return ix.val[k];
    return -1;
}

/* Built again whenever pp.h changes (a scan arrives, a ghost hit is added, the document changes): O(n). The first hit of an id wins, as the linear search did. */
static void index_rebuild(void)
{
    int i, cap = 16;
    free(ix.key); free(ix.val); free(ix.par); free(ix.chead); free(ix.cnext);
    memset(&ix, 0, sizeof ix);
    pp.where_dirty = 1;
    if (pp.nh <= 0) return;
    while (cap < pp.nh * 2 + 2) cap <<= 1;
    ix.key = (int *)calloc((size_t)cap, sizeof(int)); ix.val = (int *)malloc((size_t)cap * sizeof(int));
    ix.par = (int *)malloc((size_t)pp.nh * sizeof(int)); ix.chead = (int *)malloc((size_t)pp.nh * sizeof(int)); ix.cnext = (int *)malloc((size_t)pp.nh * sizeof(int));
    if (!ix.key || !ix.val || !ix.par || !ix.chead || !ix.cnext) { free(ix.key); free(ix.val); free(ix.par); free(ix.chead); free(ix.cnext); memset(&ix, 0, sizeof ix); return; }
    for (i = 0; i < cap; i++) ix.val[i] = -1;
    ix.cap = cap; ix.n = pp.nh;
    for (i = 0; i < pp.nh; i++) {
        unsigned k = id_slot(pp.h[i].id, cap);
        while (ix.val[k] >= 0 && ix.key[k] != pp.h[i].id) k = (k + 1) & (unsigned)(cap - 1);
        if (ix.val[k] < 0) { ix.key[k] = pp.h[i].id; ix.val[k] = i; }
    }
    for (i = 0; i < pp.nh; i++) { ix.chead[i] = -1; ix.par[i] = pp.h[i].from > 0 ? hit_index_by_id(pp.h[i].from) : -1; if (ix.par[i] == i) ix.par[i] = -1; }
    for (i = pp.nh - 1; i >= 0; i--) if (ix.par[i] >= 0) { ix.cnext[i] = ix.chead[ix.par[i]]; ix.chead[ix.par[i]] = i; }
}

static int is_child(const RHit *h)
{
    int i = (int)(h - pp.h);
    if (ix.n == pp.nh && i >= 0 && i < pp.nh) return ix.par[i] >= 0;
    return h->from > 0 && hit_index_by_id(h->from) >= 0;                                  /* no index (a hit that is not in the list, or the list is empty) */
}

static int group_of(const RHit *h)
{
    if (is_child(h)) return G_NAME;
    if (h->loc != MK_LOC_PAGE) return G_NONPAGE;
    switch (h->type) {
    case MK_PII_RRN: return G_RRN;
    case MK_PII_PHONE: return G_PHONE;
    case MK_PII_NAME: return h->conf == MK_CONF_LOW ? G_MAYBE : G_NAME;
    default: return G_OTHER;
    }
}

static int phone_cat(const RHit *h)
{
    if (h->subtype == MK_PHONE_MOBILE) return 0;
    if (h->subtype == MK_PHONE_LANDLINE) return 1;
    if (h->subtype == MK_PHONE_FAX) return 2;
    return 3;
}

/* ------------------------------------------------------------------ counts */

static void counts_make(void)
{
    int i, nm, g;
    const RMark *mk = red_marks(&nm);
    int maxp = -1;
    char *seen;
    memset(&cn, 0, sizeof cn);
    for (i = 0; i < pp.nh; i++) {
        const RHit *h = &pp.h[i];
        int c = h->checked != 0;
        if (h->group >= 0 && h->group < G__COUNT) { cn.n[h->group]++; cn.s[h->group] += c; }
        if (h->group == G_PHONE) { int k = phone_cat(h); cn.chip_n[k]++; cn.chip_on[k] += c; }
        if (c && h->loc == MK_LOC_PAGE && h->page > maxp) maxp = h->page;
    }
    for (i = 0; i < nm; i++) { cn.n[G_MANUAL]++; cn.s[G_MANUAL] += mk[i].checked != 0; if (mk[i].checked) { cn.mk_on++; if (mk[i].page > maxp) maxp = mk[i].page; } }
    cn.mk_n = nm;
    for (g = 0; g < G__COUNT; g++) cn.sel += cn.s[g];
    seen = maxp >= 0 ? (char *)calloc((size_t)maxp + 1, 1) : NULL;                        /* the pages that carry a checked hit or mark, each counted once */
    if (seen) {
        for (i = 0; i < pp.nh; i++) if (pp.h[i].checked && pp.h[i].loc == MK_LOC_PAGE && pp.h[i].page >= 0 && !seen[pp.h[i].page]) { seen[pp.h[i].page] = 1; cn.pages++; }
        for (i = 0; i < nm; i++) if (mk[i].checked && mk[i].page >= 0 && !seen[mk[i].page]) { seen[mk[i].page] = 1; cn.pages++; }
        free(seen);
    }
    cn.valid = 1;
}

/* Called from every place that changes a check box, a group, the hits or the marks (refresh_light, refresh). A reader finds the counts valid; if the marks changed behind the panel's back
 * (redact_ui.c owns them) the signature differs and the counts are made again. */
static void counts_update(void) { counts_make(); }

static void counts_ensure(void)
{
    int nm, i, on = 0;
    const RMark *mk = red_marks(&nm);
    if (cn.valid) { for (i = 0; i < nm; i++) on += mk[i].checked != 0; if (nm == cn.mk_n && on == cn.mk_on) return; }
    if (hp.in_paint) hp.counts_in_paint++;                                                /* a paint that has to count is a fault of the caller: the self-test says "recounts_in_paint" */
    counts_make();
}

static int group_counts(int g, int *sel)
{
    counts_ensure();
    if (sel) *sel = cn.s[g];
    return cn.n[g];
}

int pii_selected(void)
{
    counts_ensure();
    return cn.sel;
}

int pii_list_old(void) { return pp.have_scan && pp.list_contents != red_contents(); }
int pii_rev(void) { return pp.rev; }
int pii_fresh(int reset) { int n = pp.fresh; if (reset) pp.fresh = 0; return n; }
int pii_quiet(void) { return pp.scanning && pp.run_how == HOW_QUIET; }
void pii_saved(int before, int state) { if (pp.list_state == before) pp.list_state = state; }
int pii_have_list(void) { int nm; red_marks(&nm); return pp.nh > 0 || nm > 0; }
const RHit *pii_hits(int *n) { *n = pp.nh; return pp.h; }
unsigned pii_searched(int *numbering) { *numbering = pp.list_numbering; return pp.have_scan ? pp.list_types : 0u; }
void pii_options(int *rrn_mask, int *rep) { *rrn_mask = pp.have_scan ? pp.list_mask : pp.rrn_mask; *rep = pp.rep; }
int pii_page_is_scan(int page0) { int i; for (i = 0; i < pp.n_scanned; i++) if (pp.scanned[i] == page0) return 1; return 0; }
int pii_page_picture(int page0) { int i; for (i = 0; i < pp.n_picture; i++) if (pp.picture[i] == page0) return 1; return 0; }
int pii_page_ocr(int page0) { int k; for (k = 0; k < pp.n_ocr_pages; k++) if (pp.ocr_pages[k] == page0) return 1; return 0; }
int pii_scanning(void) { return pp.scanning; }
void pii_test_delay(int ms) { pp.test_delay = ms; }
void pii_test_ghost(const char *where, const char *text)
{
    RHit *nh = (RHit *)realloc(pp.h, (size_t)(pp.nh + 1) * sizeof *nh);
    RHit *g;
    if (!nh) return;
    pp.h = nh;
    g = &pp.h[pp.nh];
    memset(g, 0, sizeof *g);
    g->id = 9000 + pp.nh; g->type = MK_PII_NAME; g->subtype = MK_NAME_SUB_QUERY; g->page = -1; g->loc = MK_LOC_METADATA; g->conf = MK_CONF_HIGH; g->layer = 'a'; g->checked = 1;
    g->text = rd_dup(text); g->norm = rd_dup(text); g->ctx = rd_dup(text); g->where = rd_dup(where);
    g->group = G_NONPAGE;
    pp.nh++;
    if (!pp.have_scan) { pp.list_state = red_state(); pp.list_contents = red_contents(); }
    pp.have_scan = 1;
    index_rebuild();
    cn.valid = 0;
    refresh();
}

int pii_name_count(void) { return pp.nnames; }

/* ------------------------------------------------------------------ rows */

static void row_add(int kind, int g, int idx, int h)
{
    if (pp.nrows == pp.rcap) {
        int nc = pp.rcap ? pp.rcap * 2 : 128;
        PRow *nr = (PRow *)realloc(pp.rows, (size_t)nc * sizeof *nr);
        if (!nr) return;
        pp.rows = nr; pp.rcap = nc;
    }
    pp.rows[pp.nrows].kind = kind; pp.rows[pp.nrows].g = g; pp.rows[pp.nrows].idx = idx; pp.rows[pp.nrows].h = h;
    pp.rows[pp.nrows].y = pp.total_h;
    pp.total_h += h;
    pp.nrows++;
}

static void state_rows(void);
static int warn_row_h_measure(int i);
static int warn_row_h(int i)                                    /* a notice row is as high as its text needs at the panel's width (nothing clipped, 6.1); WP-4.9: measured once for a width and a DPI */
{
    int k;
    if (pp.warn_h_cw != pp.cw || pp.warn_h_dpi != pp.dpi) { for (k = 0; k < MAX_WARN; k++) pp.warn_h[k] = 0; pp.warn_h_cw = pp.cw; pp.warn_h_dpi = pp.dpi; }
    if (i >= 0 && i < MAX_WARN && !pp.warn_h[i]) pp.warn_h[i] = warn_row_h_measure(i);
    return i >= 0 && i < MAX_WARN ? pp.warn_h[i] : warn_row_h_measure(i);
}

static int warn_row_h_measure(int i)
{
    HDC dc = GetDC(pp.hwnd);
    HGDIOBJ old;
    wchar_t *w;
    int n;
    if (!dc) return S(40);
    old = SelectObject(dc, frame_font());
    w = ui_wrap(dc, pp.warn[i].text, (pp.cw > 0 ? pp.cw : S(320)) - S(18));
    n = ui_text_lines(w);
    free(w);
    SelectObject(dc, old);
    ReleaseDC(pp.hwnd, dc);
    return n * S(17) + S(8);
}

static void rebuild_rows(void)
{
    int g, i, nm;
    red_marks(&nm);
    counts_update();                                            /* the rows follow the counts: made here once, read by every row below (it was a linear count per group) */
    pp.nrows = 0; pp.total_h = 0;
    state_rows();
    for (i = pp.nwarn - pp.nstate; i < pp.nwarn; i++) row_add(PR_WARN, -1, i, warn_row_h(i));
    for (i = 0; i < pp.nwarn - pp.nstate; i++) row_add(PR_WARN, -1, i, warn_row_h(i));
    for (g = 0; g < G__COUNT; g++) {
        if (!cn.n[g]) continue;
        row_add(PR_GROUP, g, 0, S(28));
        if (pp.collapsed[g]) continue;
        if (g == G_PHONE) row_add(PR_CHIPS, g, 0, S(26));
        if (g == G_MANUAL) { for (i = 0; i < nm; i++) row_add(PR_MARK, g, i, S(26)); continue; }
        for (i = 0; i < pp.nh; i++) {
            if (pp.h[i].group != g || is_child(&pp.h[i])) continue;
            row_add(PR_HIT, g, i, S(26));
            if (g == G_NAME && ix.n == pp.nh) { int k; for (k = ix.chead[i]; k >= 0; k = ix.cnext[k]) row_add(PR_HIT, g, k, S(26)); }          /* the children of a source, in index order (a linear search of all hits for each source before) */
        }
    }
    if (pp.cur >= pp.nrows) pp.cur = pp.nrows - 1;
}

static int row_of_hit(int i) { int r; for (r = 0; r < pp.nrows; r++) if (pp.rows[r].kind == PR_HIT && pp.rows[r].idx == i) return r; return -1; }
static int row_of_group(int g) { int r; for (r = 0; r < pp.nrows; r++) if (pp.rows[r].kind == PR_GROUP && pp.rows[r].g == g) return r; return -1; }

static int view_h(void) { return pp.list.bottom - pp.list.top > 1 ? pp.list.bottom - pp.list.top : 1; }
static void clamp_scroll(void)
{
    int mx = pp.total_h - view_h();
    if (mx < 0) mx = 0;
    if (pp.scroll > mx) pp.scroll = mx;
    if (pp.scroll < 0) pp.scroll = 0;
}

static void ensure_visible(int r)
{
    if (r < 0 || r >= pp.nrows) return;
    if (pp.rows[r].y < pp.scroll) pp.scroll = pp.rows[r].y;
    else if (pp.rows[r].y + pp.rows[r].h > pp.scroll + view_h()) pp.scroll = pp.rows[r].y + pp.rows[r].h - view_h();
    clamp_scroll();
}

static void update_bar(void)
{
    SCROLLINFO si;
    if (!pp.hwnd) return;
    clamp_scroll();
    memset(&si, 0, sizeof si);
    si.cbSize = sizeof si;
    si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS | SIF_DISABLENOSCROLL;
    si.nMax = pp.total_h > 0 ? pp.total_h - 1 : 0;
    si.nPage = (UINT)view_h();
    si.nPos = pp.scroll;
    SetScrollInfo(pp.hwnd, SB_VERT, &si, TRUE);
}

static void layout(void);
static void where_measure(void);
/* What a change of a check box, a group or the cursor needs (WP-4.9, R21): the counts, a repaint of the list, the marks on the page, the dots on the thumbnails and the status line. The rows, the
 * layout and the scroll bar do not depend on a check box, so a click on one no longer rebuilds them. */
static void refresh_light(void)
{
    counts_update();
    if (pp.hwnd && pp.visible) InvalidateRect(pp.hwnd, NULL, FALSE);
    canvas_invalidate();
    if (sidebar_hwnd()) InvalidateRect(sidebar_hwnd(), NULL, FALSE);                 // the red dots and the scan badges of the thumbnails
    frame_status_changed();
}

static void refresh(void)
{
    if (pp.where_dirty) where_measure();
    rebuild_rows();
    layout();
    update_bar();
    refresh_light();
}

void pii_changed(void) { refresh(); }

/* ------------------------------------------------------------------ checking (with the cascade of decision 0008) */

/* by hand: not for the two "always skip" lists below, which the next search reads itself */
static void tick(int i, int on) { pp.h[i].checked = on != 0; pp.h[i].by_hand = 1; }

void pii_set_checked(int i, int on)
{
    int k;
    if (i < 0 || i >= pp.nh || frame_doc_busy()) return;
    tick(i, on);
    cn.valid = 0;
    if (ix.n == pp.nh) { for (k = ix.chead[i]; k >= 0; k = ix.cnext[k]) tick(k, on); }
    else for (k = 0; k < pp.nh; k++) if (pp.h[k].from == pp.h[i].id && k != i) tick(k, on);      /* a source takes its group with it, both ways; a child can still be set alone */
}

static void set_group(int g, int on)
{
    int i, nm;
    cn.valid = 0;
    if (g == G_MANUAL) { red_marks(&nm); for (i = 0; i < nm; i++) red_mark_set_checked(i, on); return; }
    for (i = 0; i < pp.nh; i++) if (pp.h[i].group == g) tick(i, on);
}

static void toggle_group(int g)
{
    int sel, n = group_counts(g, &sel);
    set_group(g, sel < n);
}

static void toggle_all(void)
{
    int g, any_off = 0;
    for (g = 0; g < G__COUNT; g++) { int sel, n = group_counts(g, &sel); if (sel < n) any_off = 1; }
    for (g = 0; g < G__COUNT; g++) set_group(g, any_off);
}

static void toggle_chip(int cat)
{
    int i, all = 1;
    cn.valid = 0;
    for (i = 0; i < pp.nh; i++) if (pp.h[i].group == G_PHONE && phone_cat(&pp.h[i]) == cat && !pp.h[i].checked) all = 0;
    for (i = 0; i < pp.nh; i++) if (pp.h[i].group == G_PHONE && phone_cat(&pp.h[i]) == cat) tick(i, !all);
}

static void toggle_row(int r)
{
    if (r < 0 || r >= pp.nrows) return;
    switch (pp.rows[r].kind) {
    case PR_GROUP: toggle_group(pp.rows[r].g); break;
    case PR_HIT: pii_set_checked(pp.rows[r].idx, !pp.h[pp.rows[r].idx].checked); break;
    case PR_MARK: { int nm; const RMark *mk = red_marks(&nm); if (pp.rows[r].idx < nm) { red_mark_set_checked(pp.rows[r].idx, !mk[pp.rows[r].idx].checked); cn.valid = 0; } break; }
    default: break;
    }
}

/* ------------------------------------------------------------------ jumping to a hit */

void rd_quad_rect(const mk_quad *q, float *x0, float *y0, float *x1, float *y1)
{
    const float *f = &q->ulx;
    int k;
    *x0 = *x1 = f[0]; *y0 = *y1 = f[1];
    for (k = 2; k < 8; k += 2) { if (f[k] < *x0) *x0 = f[k]; if (f[k] > *x1) *x1 = f[k]; if (f[k + 1] < *y0) *y0 = f[k + 1]; if (f[k + 1] > *y1) *y1 = f[k + 1]; }
}

void rd_hit_box(const RHit *h, float *x0, float *y0, float *x1, float *y1)
{
    const mk_quad *q = h->nm > 0 ? h->m : h->q;
    int n = h->nm > 0 ? h->nm : h->nq, k;
    float a, b, c, d;
    *x0 = *y0 = 1e30f; *x1 = *y1 = -1e30f;
    for (k = 0; k < n; k++) { rd_quad_rect(&q[k], &a, &b, &c, &d); if (a < *x0) *x0 = a; if (b < *y0) *y0 = b; if (c > *x1) *x1 = c; if (d > *y1) *y1 = d; }
    if (n == 0) *x0 = *y0 = *x1 = *y1 = 0;
}

static void pulse(void)
{
    pp.pulse_t = app_ms();
    if (!st_active() && pp.hwnd) SetTimer(pp.hwnd, T_PULSE, 90, NULL);
}

static void jump_row(int r)
{
    if (r < 0 || r >= pp.nrows) return;
    if (pp.rows[r].kind == PR_HIT) {
        const RHit *h = &pp.h[pp.rows[r].idx];
        if (h->loc == MK_LOC_PAGE && h->page >= 0 && h->nq > 0) {
            float x0, y0, x1, y1;
            rd_hit_box(h, &x0, &y0, &x1, &y1);
            nav_jump(h->page + 1);
            canvas_reveal(h->page, x0, y0, x1, y1);
        } else if (h->page >= 0) nav_jump(h->page + 1);
    } else if (pp.rows[r].kind == PR_MARK) red_mark_select(pp.rows[r].idx, 1);
    else if (pp.rows[r].kind == PR_WARN) { int pg = pp.warn[pp.rows[r].idx].page; if (pg > 0) nav_jump(pg); }
    pulse();
    canvas_invalidate();
}

void pii_select_hit(int i, int navigate)
{
    int r;
    if (i < 0 || i >= pp.nh) return;
    if (pp.collapsed[pp.h[i].group]) { pp.collapsed[pp.h[i].group] = 0; rebuild_rows(); }
    r = row_of_hit(i);
    if (r < 0) return;
    pp.cur = r;
    pp.all_sel = 0;
    ensure_visible(r);
    update_bar();
    if (navigate) jump_row(r);
    if (pp.hwnd && pp.visible) InvalidateRect(pp.hwnd, NULL, FALSE);
    canvas_invalidate();
}

void pii_select_mark(int i)
{
    int r;
    if (pp.collapsed[G_MANUAL]) { pp.collapsed[G_MANUAL] = 0; rebuild_rows(); }
    for (r = 0; r < pp.nrows; r++) if (pp.rows[r].kind == PR_MARK && pp.rows[r].idx == i) { pp.cur = r; pp.all_sel = 0; ensure_visible(r); update_bar(); break; }
    if (pp.hwnd && pp.visible) InvalidateRect(pp.hwnd, NULL, FALSE);
}

int pii_hit_at(int page0, float x, float y)
{
    int i, k;
    float tol = 2.0f / (canvas_scale() > 0.1f ? canvas_scale() : 1.0f);
    if (pii_list_old()) return -1;
    for (i = pp.nh - 1; i >= 0; i--) {
        const RHit *h = &pp.h[i];
        const mk_quad *q = h->nm > 0 ? h->m : h->q;
        int n = h->nm > 0 ? h->nm : h->nq;
        if (h->loc != MK_LOC_PAGE || h->page != page0) continue;
        for (k = 0; k < n; k++) {
            float a, b, c, d;
            rd_quad_rect(&q[k], &a, &b, &c, &d);
            if (x >= a - tol && x <= c + tol && y >= b - tol && y <= d + tol) return i;
        }
    }
    return -1;
}

/* ------------------------------------------------------------------ painting the hits on the page (5.3.7: "On the page") */

static void quad_rc(const mk_quad *q, int px, int py, float scale, RECT *r)
{
    float x0, y0, x1, y1;
    rd_quad_rect(q, &x0, &y0, &x1, &y1);
    r->left = px + (int)floorf(x0 * scale); r->top = py + (int)floorf(y0 * scale);
    r->right = px + (int)ceilf(x1 * scale); r->bottom = py + (int)ceilf(y1 * scale);
    if (r->right - r->left < 2) r->right = r->left + 2;
    if (r->bottom - r->top < 2) r->bottom = r->top + 2;
}

static void frame_rc(HDC dc, const RECT *r, COLORREF c, int w)
{
    HBRUSH b = CreateSolidBrush(c);
    RECT t = *r;
    int k;
    for (k = 0; k < w; k++) { FrameRect(dc, &t, b); InflateRect(&t, -1, -1); }
    DeleteObject(b);
}

static void dashed_rc(HDC dc, const RECT *r, COLORREF c)
{
    HPEN pen = CreatePen(PS_DASH, 1, c), old = (HPEN)SelectObject(dc, pen);
    HGDIOBJ ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
    int om = SetBkMode(dc, TRANSPARENT);
    Rectangle(dc, r->left, r->top, r->right, r->bottom);
    SetBkMode(dc, om);
    SelectObject(dc, ob);
    SelectObject(dc, old);
    DeleteObject(pen);
}

void pii_paint_page(HDC dc, int page0, int px, int py, float scale)
{
    int i, k, curhit = pp.cur >= 0 && pp.cur < pp.nrows && pp.rows[pp.cur].kind == PR_HIT ? pp.rows[pp.cur].idx : -1;
    int pulsing = app_ms() - pp.pulse_t < 650.0;
    if ((!pp.visible && !pp.nh) || pii_list_old()) return;                /* 1.1: boxes that lie beside what they were made for say that something else is removed */
    for (i = 0; i < pp.nh; i++) {
        const RHit *h = &pp.h[i];
        const mk_quad *q = h->nm > 0 ? h->m : h->q;                      /* with the back-6 preset only the part that will be removed */
        int n = h->nm > 0 ? h->nm : h->nq;
        if (h->loc != MK_LOC_PAGE || h->page != page0) continue;
        for (k = 0; k < n; k++) {
            RECT r;
            quad_rc(&q[k], px, py, scale, &r);
            if (h->checked) {
                ov_quad(dc, &q[k], px, py, scale, RGB(0xFF, 0x50, 0x50), 70);
                frame_rc(dc, &r, RGB(0xD0, 0x20, 0x20), i == curhit ? 3 : 2);
            } else dashed_rc(dc, &r, RGB(0x70, 0x70, 0x70));
            if (i == curhit && pulsing) { RECT o = r; InflateRect(&o, 4, 4); frame_rc(dc, &o, RGB(0x2A, 0x6F, 0xDB), 2); }
        }
    }
}

/* ------------------------------------------------------------------ scan */

static void warn_clear(void) { pp.nwarn = pp.nstate = 0; }
static void warn_add(const char *code, const wchar_t *text, int page)
{
    if (pp.nwarn >= MAX_WARN) return;
    snprintf(pp.warn[pp.nwarn].code, sizeof pp.warn[0].code, "%s", code);
    _snwprintf(pp.warn[pp.nwarn].text, 300, L"%ls", text);
    pp.warn[pp.nwarn].page = page;
    pp.warn_h[pp.nwarn] = 0;                                              /* another text, another height */
    pp.nwarn++;
}

/* 1.1: how many ticked items and marks the last changes of the document cost, and their pages (0-based, rising, each once) into `pages` (NULL: only the number). While pages are being read again it is
 * not known yet: what was found on them may come back. */
static int lost_list(int *pages, int *np)
{
    int i, k, n = 0, m = 0, nm;
    const RMark *mk = red_marks(&nm);
    for (i = 0; i < pp.npast + nm; i++) {
        int pg = i < pp.npast ? pp.past[i].page : mk[i - pp.npast].page;
        if (i < pp.npast ? !pp.past[i].lost || pp.ocr_busy : mk[i - pp.npast].lost != 1 || !mk[i - pp.npast].was) continue;
        n++;
        if (!pages || pg < 0) continue;
        for (k = m; k > 0 && pages[k - 1] > pg; k--) { }
        if (k > 0 && pages[k - 1] == pg) continue;
        memmove(&pages[k + 1], &pages[k], (size_t)(m - k) * sizeof *pages);
        pages[k] = pg; m++;
    }
    if (np) *np = m;
    return n;
}

int pii_lost(void) { return lost_list(NULL, NULL); }

/* 1.1: the rows that say what became of the list since the search: something in it was lost, or it is made again only when it is needed */
static void state_rows(void)
{
    int nm, np = 0, n, *pages;
    wchar_t list[120] = L"", t[300];
    red_marks(&nm);
    pp.nwarn -= pp.nstate; pp.nstate = 0;
    pages = (int *)malloc((size_t)(pp.npast + nm + 1) * sizeof(int));
    if ((n = lost_list(pages, &np)) > 0) {
        if (pages && np) pii_page_ranges(pages, np, list, 120);
        if (list[0]) _snwprintf(t, 299, rs(R_W_LOST), n, list); else _snwprintf(t, 299, rs(R_W_LOST0), n);
        t[299] = 0;
        warn_add("MARKS_LOST", t, pages && np ? pages[0] + 1 : 0);
        pp.nstate++;
    }
    if (pii_list_old() && !pp.scanning && !pp.ocr_busy && pp.nwarn < MAX_WARN) { warn_add("LIST_OLD", rs(R_W_LIST_OLD), 0); pp.nstate++; }
    free(pages);
}

/* A warning about some pages: a row of the list (a click goes to the first of them) and the status bar */
static void warn_pages(const char *code, const wchar_t *fmt, const int *pages0, int n, int quiet)
{
    wchar_t list[120], t[300];
    char *u;
    if (n <= 0 || !pages0 || !fmt) return;
    pii_page_ranges(pages0, n, list, 120);
    _snwprintf(t, 299, fmt, list);
    t[299] = 0;
    warn_add(code, t, pages0[0] + 1);
    if (quiet) return;                                                     /* 1.1: the search ran by itself: what it says about the pages has been said */
    u = app_w_to_utf8(list);
    err_show(code, "", u, ERR_STATUS);
    free(u);
}

static void copy_quads(const mk_quad *src, int n, mk_quad **dst)
{
    *dst = NULL;
    if (n > 0 && src) { *dst = (mk_quad *)malloc((size_t)n * sizeof(mk_quad)); if (*dst) memcpy(*dst, src, (size_t)n * sizeof(mk_quad)); }
}

/* The entries of a setting that is a list with semicolons between them; the text is cut up. out has room for one entry in every two bytes. */
static int list_items(char *text, const char **out)
{
    char *tok, *save = NULL;
    int n = 0;
    for (tok = strtok_s(text, ";", &save); tok; tok = strtok_s(NULL, ";", &save)) { while (*tok == ' ') tok++; if (*tok) out[n++] = tok; }
    return n;
}

static void scan_arg_free(ScanArg *a) { if (a) { free(a->names); free(a); } }

static int scan_job(mk_session *s, void *arg)
{
    ScanArg *a = (ScanArg *)arg;
    RMsg *m = a->answer;
    m->kind = RM_SCAN; m->doc = a->doc; m->serial = a->serial; m->prog = a->prog;
    if (!s || a->doc != dt_job_doc()) dt_no_doc(m->code, sizeof m->code, m->msg, sizeof m->msg);
    else {
        mk_pii_opts po;
        mk_pii_run run;
        const char *allow[sizeof a->allow / 2 + 1], *stop[sizeof a->stop / 2 + 1];              /* 1.1: every entry that fits in the setting (they ended at forty) */
        mk_json_out w;
        mk_hit *hits = NULL;
        mk_pii_info *info = NULL;
        int n = 0, i, na = 0, ns = 0;
        mk_status st;
        double t0 = app_ms();
        mk_pii_opts_init(&po);
        po.types = a->types;
        po.rrn_mask = a->rrn_mask; po.phone_representative = a->rep; po.name_context = a->ctx; po.name_sweep = a->sweep;
        po.names = a->names; po.n_names = a->nn;
        na = list_items(a->allow, allow);
        ns = list_items(a->stop, stop);
        po.allow_list = allow; po.n_allow = na;
        memset(&run, 0, sizeof run);
        run.no_name_propagate = !a->propagate;
        run.stop_words = stop; run.n_stop = ns;
        while (a->delay > 0 && !a->prog->abort) { Sleep(10); a->delay -= 10; }          /* a test makes a scan long enough to cancel */
        mk_json_init(&w);
        mk_json_begin_array(&w);
        st = a->prog->abort ? MK_E_CANCELLED : mk_pii_scan_ex(s, &po, &run, &hits, &info, &n, &w, a->prog);
        mk_json_end_array(&w);
        if (st != MK_OK) {
            const char *e = st == MK_E_CANCELLED ? "SCAN_CANCELLED: cancelled" : mk_last_error(s);
            err_split(e, m->code, sizeof m->code, m->msg, sizeof m->msg);
            if (!strcmp(m->code, "CANCELLED")) snprintf(m->code, sizeof m->code, "SCAN_CANCELLED");
        } else {
            m->ok = 1;
            m->h = (RHit *)calloc((size_t)(n > 0 ? n : 1), sizeof *m->h);
            m->nh = m->h ? n : 0;
            for (i = 0; i < m->nh; i++) {
                RHit *r = &m->h[i];
                const mk_hit *h = &hits[i];
                r->id = h->id; r->from = info[i].from; r->type = h->type; r->subtype = h->subtype; r->page = h->page; r->loc = h->location; r->conf = h->conf;
                r->layer = info[i].layer; r->checked = h->checked != 0; r->flags = h->flags; r->tags = info[i].tags;
                r->nq = h->n_quads; r->nm = h->n_mask;
                copy_quads(h->quads, h->n_quads, &r->q); copy_quads(h->mask, h->n_mask, &r->m);
                r->text = rd_dup(h->text); r->norm = rd_dup(h->normalized); r->ctx = rd_dup(h->context); r->where = rd_dup(info[i].where); r->object = info[i].object;
            }
            m->n_scanned = run.n_scanned;
            if (run.n_scanned > 0 && run.scanned) { m->scanned = (int *)malloc((size_t)run.n_scanned * sizeof(int)); if (m->scanned) memcpy(m->scanned, run.scanned, (size_t)run.n_scanned * sizeof(int)); else m->n_scanned = 0; }
            if (m->n_scanned > 0) {                                                       /* 1.1: which of them were read by text recognition: the session says so, a change of the document drops what was read */
                m->ocr = (int *)malloc((size_t)m->n_scanned * sizeof(int)); m->hard = (int *)malloc((size_t)m->n_scanned * sizeof(int));
                for (i = 0; m->ocr && m->hard && i < m->n_scanned; i++) {
                    mk_ocr_stats os;
                    if (!mk_ocr_page_stats(s, m->scanned[i], &os)) continue;
                    m->ocr[m->n_ocr++] = m->scanned[i];
                    if (os.partial || (os.unsure >= 4 && os.unsure * 100 >= os.lines * 8)) m->hard[m->n_hard++] = m->scanned[i];
                }
            }
            m->n_picture = run.n_picture;
            if (run.n_picture > 0 && run.picture) { m->picture = (int *)malloc((size_t)run.n_picture * sizeof(int)); if (m->picture) memcpy(m->picture, run.picture, (size_t)run.n_picture * sizeof(int)); else m->n_picture = 0; }
            m->n_unrel = run.n_unreliable;
            if (run.n_unreliable > 0 && run.unreliable) { m->unrel = (int *)malloc((size_t)run.n_unreliable * sizeof(int)); if (m->unrel) memcpy(m->unrel, run.unreliable, (size_t)run.n_unreliable * sizeof(int)); else m->n_unrel = 0; }
            m->propagated = run.propagated_names;
            m->nonpage_cut = run.nonpage_cut;
            m->numbering = mk_reload_count(s);
            m->state = mk_change_count(s); m->contents = mk_content_count(s);
        }
        if (hits) mk_pii_free(hits, n);
        free(info);
        mk_pii_run_free(&run);
        mk_json_free(&w);
        m->ms = app_ms() - t0;
    }
    scan_arg_free(a);
    if (!dt_post_to(pii_hwnd(), WM_MK_RED, m)) rmsg_free_scan(m);
    return 0;
}

static void settings_text(const char *key, char *out, size_t cap)
{
    settings_value(key, out, cap);
}

static void again(int how) { if (pp.again < how) pp.again = how; }                                  /* another one follows the search or the reading that is running */

static void scan_go(int how)
{
    ScanArg *a;
    int i;
    if (canvas_state() != 2) return;
    if (pp.scanning) { if (pp.run_how != HOW_PERSON) again(how); return; }
    if (how == HOW_QUIET ? red_busy() || org_saving() : frame_doc_busy()) return;
    if (pp.ocr_busy) { again(how); if (how != HOW_QUIET) frame_notice(rs(R_N_OCR_SHORT)); return; }                   /* the search follows when the pages are read */
    a = (ScanArg *)calloc(1, sizeof *a);
    if (!a) return;
    a->doc = frame_doc();
    a->serial = ++pp.serial;
    { char pv[8]; settings_value("NamePropagate", pv, sizeof pv); pp.propagate = strcmp(pv, "0") != 0; }      /* decision 0008: the setting is read at every scan, so the settings dialog takes effect at once */
    a->types = (pp.t_name || pp.nnames ? 1u << MK_PII_NAME : 0) | (pp.t_rrn ? 1u << MK_PII_RRN : 0) | (pp.t_phone ? 1u << MK_PII_PHONE : 0);
    pp.run_types = a->types;
    a->rrn_mask = pp.run_mask = pp.rrn_mask; a->rep = pp.rep;
    a->ctx = pp.t_name && settings_num("NameContext"); a->sweep = pp.t_name && settings_num("NameSweep");
    a->propagate = pp.propagate;
    a->nn = pp.nnames;
    a->names = (mk_name_query *)calloc((size_t)pp.nnames + 1, sizeof *a->names);
    for (i = 0; a->names && i < pp.nnames; i++) { snprintf(a->names[i].display, sizeof a->names[i].display, "%s", pp.names[i].name); snprintf(a->names[i].latin, sizeof a->names[i].latin, "%s", pp.names[i].latin); }
    settings_text("AllowList", a->allow, sizeof a->allow);
    settings_text("NameStopExtra", a->stop, sizeof a->stop);
    a->delay = pp.test_delay;
    a->prog = (mk_progress *)calloc(1, sizeof *a->prog);
    a->answer = (RMsg *)calloc(1, sizeof *a->answer);                              /* 1.1: made beforehand: a search without an answer would be waited for for ever */
    if (!a->prog || !a->answer || !a->names) { free(a->prog); free(a->answer); scan_arg_free(a); frame_notice(err_text("INTERNAL")); red_want_off(); return; }
    pp.prog = a->prog;
    pp.scanning = 1;
    pp.again = 0;
    pp.run_how = how; pp.run_names = pp.names_rev; pp.run_focus = app_focus_hwnd();
    snprintf(pp.status, sizeof pp.status, "scanning");
    if (pp.hwnd) SetTimer(pp.hwnd, T_PROG, 120, NULL);                         /* 1.1: the line "page 12 of 300" of the panel moves; only Apply had started this timer. pii_tick ends it */
    if (how != HOW_QUIET) frame_notice(rs(R_N_SCANNING_SHORT));
    dt_job_read(scan_job, a);
    refresh();
}

void pii_scan_start(void)                                    /* the person asks: what was said about lost items has been read */
{
    int i, nm;
    const RMark *mk = red_marks(&nm);
    for (i = 0; i < pp.npast; i++) pp.past[i].lost = 0;
    for (i = 0; i < nm; i++) if (mk[i].lost) red_mark_told(i);
    scan_go(HOW_PERSON);
}

/* 1.0.1: what is searched for has changed (a name, the mask). A search that is running was started without it, so another one follows. */
static void scan_anew(void)
{
    if (pp.scanning || pp.ocr_busy) again(HOW_FOLLOW); else scan_go(HOW_FOLLOW);
}

/* 1.1: the places of a list belong to the pages as they were when it was made. After a change (an edited line, a stamp, Ctrl+Z, pages in another order) the search runs again by itself, and what the person
 * ticked and cleared is found again by its words and its place (keep_ticks). A list that took long to make is only made again when it is needed; until then it says so and shows no places. For Apply every
 * change counts, also one of a comment or of the properties: they are searched too. */
int pii_catch_up(int now)
{
    if (pp.scanning || pp.ocr_busy) return pp.have_scan || now;
    if (!pp.have_scan || (now ? pp.list_state == red_state() && !pii_list_old() : !pii_list_old())) return 0;
    if (!now && pp.scan_ms > QUICK_MS) { refresh(); return 0; }
    scan_go(HOW_QUIET);
    if (pp.scanning) refresh();
    return pp.scanning || now;                                                                /* (one that could not start yet is started by the next answer of the doc thread) */
}

/* The mask is in the list: every resident number carries the quads that the search was told to remove. A list made with another mask is made again; one without such a number needs nothing. */
static void set_mask(int mask)
{
    int i, any = 0;
    if (mask == pp.rrn_mask) return;
    pp.rrn_mask = mask;
    if (pp.scanning || pp.ocr_busy) { again(HOW_FOLLOW); return; }
    if (!pp.have_scan || mask == pp.list_mask) return;
    for (i = 0; i < pp.nh && !any; i++) any = pp.h[i].type == MK_PII_RRN && pp.h[i].subtype != MK_RRN_SUB_MASKED;
    if (any) scan_go(HOW_FOLLOW); else pp.list_mask = mask;
}

/* Ticks that the person set or cleared stay as they are in the new list (1.0.1).
 * 1.1: also when the document has changed in between, by the value of an item and its place. First every item is given to the one with the same words in the same place. What is left over on both sides
 * moved: of the same words on the same page the first goes to the first and so on when there are as many as before, else each to the nearest. An item without a counterpart is kept in pp.past when the
 * person had a hand in it or it was ticked, and is looked for again by the later searches: Ctrl+Z brings its tick back. It counts as lost (a row of the panel says so, state_rows) when it was ticked, the
 * pages have changed and this search looked for its kind. */
static int same_words(const RHit *a, const RHit *b)
{
    const char *an = a->norm ? a->norm : "", *bn = b->norm ? b->norm : "", *aw = a->where ? a->where : "", *bw = b->where ? b->where : "";
    return a->type == b->type && a->loc == b->loc && a->page == b->page && !strcmp(an, bn) && !strcmp(aw, bw);
}

static int same_place(const RHit *a, const RHit *b)
{
    if (a->nq < 1 || b->nq < 1) return a->nq == b->nq;
    return fabsf(a->q[0].llx - b->q[0].llx) < 1.0f && fabsf(a->q[0].lly - b->q[0].lly) < 1.0f;
}

static unsigned words_slot(const RHit *h, unsigned cap)
{
    unsigned u = 2166136261u;
    const char *p;
    u = (u ^ (unsigned)h->type) * 16777619u; u = (u ^ (unsigned)h->loc) * 16777619u; u = (u ^ (unsigned)(h->page + 1)) * 16777619u;
    for (p = h->norm; p && *p; p++) u = (u ^ (unsigned char)*p) * 16777619u;
    for (p = h->where; p && *p; p++) u = (u ^ (unsigned char)*p) * 16777619u;
    return (u ^ u >> 15) & (cap - 1);
}

static void give_tick(const RHit *from, RHit *to) { if (from->by_hand) { to->checked = from->checked; to->by_hand = 1; } to->unseen = from->unseen; }

static void keep_ticks(RHit *now, int nnow, int same_numbers, int moved)
{
    int i, k, j, n = pp.nh + pp.npast, npast = 0;
    unsigned cap = 16;
    int *mem, *nhead, *nnext, *ohead, *onext, *a, *b;
    unsigned char *tk, *done;                                                                  /* taken, of the new ones; settled, of the old ones */
    RHit **o, *past;
    while (cap < 2u * (unsigned)(nnow > n ? nnow : n)) cap <<= 1;
    mem = (int *)malloc(((size_t)cap * 2 + (size_t)(nnow + n) * 2 + 1) * sizeof(int));
    tk = (unsigned char *)calloc((size_t)(nnow + n + 1), 1);
    o = (RHit **)malloc((size_t)(n + 1) * sizeof *o);
    past = (RHit *)malloc((size_t)(n + 1) * sizeof *past);
    if (!mem || !tk || !o || !past) { free(mem); free(tk); free(o); free(past); return; }
    done = tk + nnow; nhead = mem; ohead = nhead + cap; nnext = ohead + cap; onext = nnext + nnow; a = onext + n; b = a + n;
    for (i = 0; i < n; i++) o[i] = i < pp.nh ? &pp.h[i] : &pp.past[i - pp.nh];
    for (i = 0; i < (int)cap * 2; i++) mem[i] = -1;
    for (i = nnow - 1; i >= 0; i--) { unsigned u = words_slot(&now[i], cap); nnext[i] = nhead[u]; nhead[u] = i; }
    for (i = n - 1; i >= 0; i--) { unsigned u = words_slot(o[i], cap); onext[i] = ohead[u]; ohead[u] = i; }
    for (i = 0; i < n; i++) {
        int *head = &nhead[words_slot(o[i], cap)];
        while (*head >= 0 && tk[*head]) *head = nnext[*head];                                  /* both lists are in the order of the search: the first one that is left is nearly always the one */
        for (k = *head; k >= 0; k = nnext[k]) {
            if (tk[k] || !same_words(o[i], &now[k]) || !same_place(o[i], &now[k])) continue;             /* taken: two mentions in one place are two items */
            if (same_numbers && o[i]->object != now[k].object) continue;                       /* two bookmarks with the same words are two items; a save renumbers them */
            give_tick(o[i], &now[k]);
            tk[k] = done[i] = 1;
            break;
        }
    }
    for (i = 0; i < n; i++) if (!done[i]) {
        int na = 0, nb = 0;
        for (k = i; k >= 0; k = onext[k]) if (!done[k] && same_words(o[i], o[k])) { done[k] = 1; a[na++] = k; }
        for (k = nhead[words_slot(o[i], cap)]; k >= 0; k = nnext[k]) if (!tk[k] && same_words(o[i], &now[k])) b[nb++] = k;
        for (j = 0; j < 2 * na; j++) {
            RHit *h = o[a[j % na]];
            int to = na == nb ? b[j % na] : -1, remembered = a[j % na] >= pp.nh;
            float best = 1e30f;
            if ((h->checked != 0) != (j < na)) continue;                                       /* the ticked ones choose first: in doubt an item stays ticked */
            if (remembered && !h->checked) to = -1;                                            /* an item that was cleared and is gone: only one in its old place is that item, any other is new */
            else if (na != nb) for (k = 0; k < nb; k++) if (!tk[b[k]]) {
                float d = h->nq > 0 && now[b[k]].nq > 0 ? fabsf(h->q[0].llx - now[b[k]].q[0].llx) + 4 * fabsf(h->q[0].lly - now[b[k]].q[0].lly) : 0;
                if (d < best) { best = d; to = b[k]; }
            }
            if (to >= 0 && same_numbers && h->object && now[to].object && h->object != now[to].object) to = -1;
            if (to >= 0) { give_tick(h, &now[to]); tk[to] = 1; continue; }
            if (!h->by_hand && !h->checked) continue;
            past[npast] = *h;
            if (!remembered) past[npast].lost = moved && h->checked && (h->by_hand || !h->unseen) && (pp.run_types & pp.list_types & 1u << h->type) && (h->type != MK_PII_NAME || pp.run_names == pp.list_names);
            npast++;
            memset(h, 0, sizeof *h);                                                     /* it has moved: the old list is freed without it */
        }
    }
    for (i = 0; i < nnow; i++) if (!tk[i]) { pp.fresh++; now[i].unseen = pp.run_how == HOW_QUIET; }
    hits_free(pp.past, pp.npast);
    pp.past = past; pp.npast = npast;
    free(mem); free(tk); free(o);
}

/* ------------------------------------------------------------------ "글자 인식" (WP-2.5; 1.1: the whole document at once)
 * Every page that is a scan or mostly a picture is read by text recognition, several at a time (mk_ocr_batch, core.h). The pictures are made on the doc thread, one page to a job, so pages are still
 * drawn and scrolled in between; the readers work on threads of their own and say when a page is done (WM_MK_OCRNEWS). A step goes to the doc thread with the batch and comes back as WM_MK_OCR: at any
 * time either the panel holds the batch (ocr_batch, nothing in flight) or the message does. At the end, and when the person stops it, the search runs again and reads what was recognised.
 * Nothing is written into the PDF. The warning of a scanned page stays: a reader can miss a word, so the person is asked to look. */

/* "1-12, 15, 18-20" of 0-based pages in rising order; "1-3, 5 외 20쪽" when the room is used up */
void pii_page_ranges(const int *pages0, int n, wchar_t *out, size_t cap)
{
    int i, k;
    size_t used = 0;
    out[0] = 0;
    for (i = 0; i < n; i = k) {
        wchar_t one[48];
        size_t l;
        for (k = i + 1; k < n && pages0[k] == pages0[k - 1] + 1; k++) { }
        if (k - i > 2) _snwprintf(one, 47, L"%ls%d-%d", i ? L", " : L"", pages0[i] + 1, pages0[k - 1] + 1);
        else { k = i + 1; _snwprintf(one, 47, L"%ls%d", i ? L", " : L"", pages0[i] + 1); }
        one[47] = 0;
        l = wcslen(one);
        if (used + l + 24 >= cap) { _snwprintf(out + used, cap - used - 1, rs(R_PAGES_MORE), n - i); out[cap - 1] = 0; return; }
        wcscpy(out + used, one);
        used += l;
    }
}

static DWORD WINAPI batch_free_main(LPVOID b) { mk_ocr_batch_free((mk_ocr_batch *)b); return 0; }
static void batch_drop(mk_ocr_batch *b)                              /* its readers stop within a word or so; nobody waits for them */
{
    if (!b) return;
    mk_ocr_batch_stop(b);
    if (!QueueUserWorkItem(batch_free_main, b, WT_EXECUTELONGFUNCTION)) mk_ocr_batch_free(b);
}

static void ocr_wake(void *user) { PostMessageW(pii_hwnd(), WM_MK_OCRNEWS, (WPARAM)(uintptr_t)user, 0); }

static int ocr_job(mk_session *s, void *arg)
{
    OcrMsg *a = (OcrMsg *)arg;
    a->ok = 0; a->state = MK_OCR_DONE;
    if (!s || a->doc != dt_job_doc()) dt_no_doc(a->code, sizeof a->code, a->msg, sizeof a->msg);
    else if (!a->b && !(a->b = mk_ocr_batch_new(s, NULL, 0, NULL, ocr_wake, (void *)(uintptr_t)a->serial))) { snprintf(a->code, sizeof a->code, "INTERNAL"); snprintf(a->msg, sizeof a->msg, "out of memory"); }
    else { a->ok = 1; a->state = mk_ocr_batch_step(s, a->b, &a->in); }
    if (!dt_post_to(pii_hwnd(), WM_MK_OCR, a)) { batch_drop(a->b); free(a); }
    return 0;
}

/* The next step. Without memory for it the reading ends here; the pages read so far stay read. */
static void ocr_push(void)
{
    OcrMsg *a = (OcrMsg *)calloc(1, sizeof *a);
    if (!a) { ocr_drop(); refresh(); return; }
    a->doc = frame_doc(); a->serial = pp.ocr_serial; a->b = pp.ocr_batch; a->in = pp.ocr_in;
    pp.ocr_batch = NULL;
    pp.ocr_flight = 1; pp.ocr_news = 0;
    dt_job_read(ocr_job, a);
}

/* The document goes, or the reading is over: the batch is given up. The one that a step has with it comes back with an old serial and is dropped then. */
static void ocr_drop(void)
{
    batch_drop(pp.ocr_batch);
    pp.ocr_batch = NULL;
    pp.ocr_busy = pp.ocr_flight = pp.ocr_news = pp.ocr_stop = 0;
    ++pp.ocr_serial;
}

static int ocr_enabled(void) { return canvas_state() == 2 && !pp.scanning; }                                    /* while it runs the button stops it */

int pii_ocr_busy(void) { return pp.ocr_busy; }
int pii_ocr_read(void) { return pp.ocr_in.read; }

static void ocr_progress(wchar_t *out, int cap)
{
    _snwprintf(out, (size_t)cap - 1, rs(R_N_OCR_BUSY), pp.ocr_in.seen, pp.ocr_in.total > 0 ? pp.ocr_in.total : canvas_pages());
    out[cap - 1] = 0;
}

void pii_ocr_start(void)
{
    wchar_t t[160];
    if (!ocr_enabled() || pp.ocr_busy || frame_doc_busy()) return;
    memset(&pp.ocr_in, 0, sizeof pp.ocr_in);
    ++pp.ocr_serial;
    pp.ocr_busy = 1; pp.ocr_stop = pp.ocr_tried = pp.ocr_none = 0; pp.again = 0;
    pp.ocr_t0 = app_ms();
    ocr_progress(t, 160);
    frame_notice(t);
    ocr_push();
    refresh();
}

void pii_ocr_stop(void)
{
    if (!pp.ocr_busy || pp.ocr_stop) return;
    pp.ocr_stop = 1;
    if (!pp.ocr_flight) { mk_ocr_batch_stop(pp.ocr_batch); ocr_push(); }                      /* a last step keeps what is finished */
}

static void pii_on_ocr(OcrMsg *m)
{
    wchar_t t[240];
    int search;
    dt_result_handled();                                    // the doc thread counts every message it posted (dt_post_to)
    if (m->doc != frame_doc() || m->serial != pp.ocr_serial || !pp.ocr_busy) { batch_drop(m->b); free(m); return; }
    pp.ocr_flight = 0;
    pp.ocr_batch = m->b;
    if (m->ok) pp.ocr_in = m->in;
    if (m->state != MK_OCR_DONE) {
        if (pp.ocr_stop) mk_ocr_batch_stop(pp.ocr_batch);
        if (pp.ocr_stop || pp.ocr_news || m->state == MK_OCR_MORE) ocr_push();
        ocr_progress(t, 240);
        frame_notice(t);
        free(m);
        InvalidateRect(pp.hwnd, NULL, FALSE);
        return;
    }
    search = pp.again || (m->ok && (pp.ocr_in.read > 0 || !pp.ocr_in.stopped));
    if (m->ok && !pp.ocr_in.changed && !pp.ocr_in.stopped) { pp.ocr_tried = 1; pp.ocr_none = pp.ocr_in.to_read == 0; }
    ocr_drop();
    if (search) scan_go(HOW_FOLLOW);                        // reads what was recognised; the notice of the search follows this one
    if (!m->ok) err_show(m->code, m->msg, NULL, ERR_STATUS);
    else {
        if (pp.ocr_in.changed) _snwprintf(t, 239, L"%ls", rs(R_N_OCR_CHANGED));
        else if (pp.ocr_in.stopped) _snwprintf(t, 239, rs(R_N_OCR_STOPPED), pp.ocr_in.read);
        else _snwprintf(t, 239, rs(R_N_OCR_DONE), pp.ocr_in.read, (int)((app_ms() - pp.ocr_t0) / 1000.0 + 0.5));
        t[239] = 0;
        frame_notice(t);
    }
    free(m);
    refresh();
    red_settled();
}

void pii_scan_cancel(void)
{
    if (pp.scanning && pp.prog) pp.prog->abort = 1;
}

static int in_list(const int *l, int n, int v) { int i; for (i = 0; i < n; i++) if (l[i] == v) return 1; return 0; }

void pii_on_scan(RMsg *m)
{
    int i, quiet, moved, lost, reread = 0, next;
    if (m->doc != frame_doc() || m->serial != pp.serial) { rmsg_free_scan(m); return; }
    pp.scanning = 0;
    quiet = pp.run_how == HOW_QUIET;
    if (!m->ok) {
        if (!strcmp(m->code, "SCAN_CANCELLED")) snprintf(pp.status, sizeof pp.status, "cancelled");
        else snprintf(pp.status, sizeof pp.status, "failed");
        err_show(m->code, m->msg, NULL, ERR_STATUS);
        rmsg_free_scan(m);
        pp.again = 0;
        if (pp.have_scan) pp.rrn_mask = pp.list_mask;                                                   /* the list is unchanged, so the panel shows the mask it has */
        refresh();
        red_want_off();
        return;
    }
    moved = pp.have_scan && m->contents != pp.list_contents;
    lost = pii_lost();
    for (i = 0; moved && i < pp.n_ocr_pages; i++) {                                                     /* 1.1: a page that had been read and was changed must be read again; what was found on it waits in pp.past */
        int pg = pp.ocr_pages[i];
        if (!in_list(m->ocr, m->n_ocr, pg) && (in_list(m->scanned, m->n_scanned, pg) || in_list(m->picture, m->n_picture, pg))) reread = 1;
    }
    keep_ticks(m->h, m->nh, m->numbering == pp.list_numbering, moved);
    pp.list_types = pp.run_types; pp.list_numbering = m->numbering; pp.list_names = pp.run_names;
    pp.list_state = m->state; pp.list_contents = m->contents;
    pp.rev++;
    hits_free(pp.h, pp.nh);
    pp.list_mask = pp.run_mask;
    free(pp.scanned); free(pp.unrel); free(pp.ocr_pages); free(pp.hard);
    pp.ocr_pages = m->ocr; pp.n_ocr_pages = m->n_ocr; m->ocr = NULL;
    pp.hard = m->hard; pp.n_hard = m->n_hard; m->hard = NULL;
    pp.h = m->h; pp.nh = m->nh; m->h = NULL; m->nh = 0;
    pp.scanned = m->scanned; pp.n_scanned = m->n_scanned; m->scanned = NULL;
    pp.unrel = m->unrel; pp.n_unrel = m->n_unrel; m->unrel = NULL;
    free(pp.picture); pp.picture = m->picture; pp.n_picture = m->n_picture; m->picture = NULL;
    pp.propagated_names = m->propagated;
    pp.scan_ms = m->ms;
    index_rebuild();                                                                                    /* WP-4.9 (R21): id -> index, the source of each child; group_of and the rows read it */
    for (i = 0; i < pp.nh; i++) pp.h[i].group = group_of(&pp.h[i]);
    cn.valid = 0;
    if (!quiet || !pp.have_scan) for (i = 0; i < G__COUNT; i++) pp.collapsed[i] = i == G_MAYBE || i == G_NONPAGE;                    // the unchecked and the non-page groups start folded (design 5.3.7)
    pp.have_scan = 1;
    if (reread) pp.ocr_tried = 0;                                                                       /* 1.1: not read yet as it is now, which is not "could not be read" */
    warn_clear();
    {
        int *unread = (int *)malloc((size_t)(pp.n_scanned + 1) * sizeof(int)), nu = 0, k;
        for (k = 0; unread && k < pp.n_scanned; k++) if (!pii_page_ocr(pp.scanned[k])) unread[nu++] = pp.scanned[k];
        if (unread) warn_pages(pp.ocr_tried ? "OCR_PAGES_FAILED" : "SCANNED_PAGE", pp.ocr_tried ? rs(R_C_OCRFAIL) : rs(R_C_SCANWARN), unread, nu, quiet);
        free(unread);
        warn_pages("SCANNED_PAGE_OCR", rs(R_C_OCRWARN), pp.ocr_pages, pp.n_ocr_pages, quiet);            /* C59: a scan that was read is not told "mark by hand" */
        warn_pages("OCR_HARD", rs(R_C_OCRHARD), pp.hard, pp.n_hard, quiet);
        warn_pages("PICTURE_PAGE", pp.ocr_tried ? rs(R_C_OCRFAIL) : rs(R_C_PICWARN2), pp.picture, pp.n_picture, quiet);      /* C50: mostly picture, with some real text: what the picture says is not in the list */
        warn_pages("TEXT_UNRELIABLE", err_text("TEXT_UNRELIABLE"), pp.unrel, pp.n_unrel, quiet);
        if (m->nonpage_cut) { warn_add("NONPAGE_SCAN_INCOMPLETE", err_text("NONPAGE_SCAN_INCOMPLETE"), 0); if (!quiet) err_show("NONPAGE_SCAN_INCOMPLETE", "", NULL, ERR_STATUS); }      /* 1.1: it was in the JSON of the scan alone */
    }
    snprintf(pp.status, sizeof pp.status, "done");
    if (!quiet) { pp.cur = -1; pp.all_sel = 0; pp.scroll = 0; }
    rmsg_free_scan(m);
    if (!(pp.nwarn > 0) && !quiet) {
        wchar_t t[160];
        if (pp.ocr_none && pp.n_scanned + pp.n_picture == 0) _snwprintf(t, 160, L"%ls", rs(R_N_OCR_NONE));
        else _snwprintf(t, 160, rs(pp.nh ? R_SCAN_DONE : R_NONE_FOUND), pp.nh, (int)pp.scan_ms);
        frame_notice(t);
    }
    pp.ocr_none = 0;
    refresh();
    if (pp.run_how == HOW_PERSON && pii_visible() && app_focus_hwnd() == pp.run_focus && (pp.run_focus == canvas_hwnd() || pp.run_focus == frame_hwnd() || !pp.run_focus)) app_set_focus(pp.hwnd);
    next = pp.again;
    if (next) scan_go(next);
    else if (reread) pii_ocr_start();
    if (!pp.scanning) pii_catch_up(0);                                                                  /* the document changed again while this search ran */
    if (pii_lost() > lost && !pp.scanning && !pp.ocr_busy) { wchar_t t[300]; _snwprintf(t, 299, rs(R_N_LOST), pii_lost()); t[299] = 0; frame_notice(t); }
    red_settled();
}

/* ------------------------------------------------------------------ names */

void pii_name_add(const wchar_t *name, const wchar_t *latin)
{
    char *n = app_w_to_utf8(name), *l = app_w_to_utf8(latin ? latin : L"");
    int i;
    if (!n || !n[0]) { free(n); free(l); return; }
    {
        char *e = n + strlen(n);
        while (e > n && (e[-1] == ' ' || e[-1] == '\t')) *--e = 0;
        while (*n == ' ') memmove(n, n + 1, strlen(n));
    }
    if (strlen(n) > 60 || (l && strlen(l) > 60)) { frame_notice(rs(R_N_TOOLONG)); free(n); free(l); return; }
    for (i = 0; i < pp.nnames; i++) if (!strcmp(pp.names[i].name, n)) { frame_notice(rs(R_N_DUP)); free(n); free(l); return; }   // added once
    if (pp.nnames == pp.names_cap) {
        int nc = pp.names_cap ? pp.names_cap * 2 : 8;
        RName *nn = (RName *)realloc(pp.names, (size_t)nc * sizeof *nn);
        if (!nn) { frame_notice(err_text("INTERNAL")); free(n); free(l); return; }
        pp.names = nn; pp.names_cap = nc;
    }
    memset(&pp.names[pp.nnames], 0, sizeof *pp.names);
    snprintf(pp.names[pp.nnames].name, 64, "%s", n);
    snprintf(pp.names[pp.nnames].latin, 64, "%s", l ? l : "");
    pp.nnames++;
    pp.names_rev++;
    pp.t_name = 1;
    {
        wchar_t t[160];
        _snwprintf(t, 160, rs(R_N_ADDED), name);
        frame_notice(t);
    }
    free(n); free(l);
    g_latin_self = 1;
    SetWindowTextW(pp.e_name, L"");
    SetWindowTextW(pp.e_latin, L"");
    g_latin_self = 0;
    g_latin_user = 0;
    pii_show(1);
    layout();
    pp.chip_scroll = pp.chips_h;                            /* 1.1: the new one is in view (layout holds it to what there is) */
    scan_anew();                                            // the name is looked for at once, everywhere (5.3.3 layer a)
    layout();
    InvalidateRect(pp.hwnd, NULL, FALSE);
}

/* C31: the Latin spelling beside a typed Hangul name is filled in as the name is typed, unless the person has typed in that box themselves (design 6.7: "영문 표기 (pre-filled, editable)") */
static void latin_prefill(void)
{
    wchar_t n[80], l[80];
    char *u, sug[96];
    if (g_latin_user || !pp.e_name || !pp.e_latin) return;
    GetWindowTextW(pp.e_name, n, 80);
    u = app_w_to_utf8(n);
    sug[0] = 0;
    if (u && u[0]) mk_name_latin_suggest(u, sug, sizeof sug);
    free(u);
    { wchar_t *w = app_utf8_to_w(sug); GetWindowTextW(pp.e_latin, l, 80); if (wcscmp(l, w ? w : L"")) { g_latin_self = 1; SetWindowTextW(pp.e_latin, w ? w : L""); g_latin_self = 0; } free(w); }
}

static void name_add_from_boxes(void)
{
    wchar_t n[80], l[80];
    GetWindowTextW(pp.e_name, n, 80);
    GetWindowTextW(pp.e_latin, l, 80);
    pii_name_add(n, l);
}

static void name_remove(int i)
{
    if (i < 0 || i >= pp.nnames) return;
    memmove(&pp.names[i], &pp.names[i + 1], (size_t)(pp.nnames - i - 1) * sizeof pp.names[0]);
    pp.nnames--;
    pp.names_rev++;
    layout();
    InvalidateRect(pp.hwnd, NULL, FALSE);
    scan_anew();
}

/* ------------------------------------------------------------------ the allow list (Alt+Enter) */

/* One more entry for a setting that is a list. 1: it is in it; 0: there is no room (the settings keep 1000 bytes); -1: it could not be written, which settings_put has said. */
static int list_put(const char *key, const char *entry)
{
    char cur[1100], tmp[1100];
    const char *have[sizeof tmp / 2 + 1];
    int i, n;
    settings_value(key, cur, sizeof cur);
    snprintf(tmp, sizeof tmp, "%s", cur);
    for (n = list_items(tmp, have), i = 0; i < n; i++) if (!strcmp(have[i], entry)) return 1;
    if (strchr(entry, ';') || strlen(cur) + strlen(entry) + 1 > 1000) return 0;
    if (cur[0]) strcat(cur, ";");
    strcat(cur, entry);
    return settings_put(key, cur) == 0 ? 1 : -1;
}

static void list_told(int in, const char *entry, const wchar_t *added)          /* 1.1: "added" was said also when it was not */
{
    wchar_t m[400], *w = w_of(entry);
    if (in >= 0) { _snwprintf(m, 399, in ? added : rs(R_N_LISTFULL), w ? w : L""); m[399] = 0; frame_notice(m); }
    free(w);
}

/* A name that is no name ("대표", a company's word) goes on the always-skip list of the settings (NameStopExtra; design 5.3.3, 6.7 "항상 제외"): the scan no longer offers it. Every row of the
 * same text is unchecked at once; the list takes the change at the next scan. Returns 1 when the current row was a name. */
int pii_name_hit_stop(void)
{
    char *u;
    const RHit *h;
    int i, in;
    if (pp.cur < 0 || pp.rows[pp.cur].kind != PR_HIT) return 0;
    h = &pp.h[pp.rows[pp.cur].idx];
    if (h->type != MK_PII_NAME || !h->text || !h->text[0]) return 0;
    u = rd_dup(h->text);
    if (!u) return 0;
    in = list_put("NameStopExtra", u);
    for (i = 0; i < pp.nh; i++) if (pp.h[i].type == MK_PII_NAME && pp.h[i].text && !strcmp(pp.h[i].text, u)) { pp.h[i].checked = 0; pp.h[i].by_hand = 1; }
    list_told(in, u, rs(R_N_STOPNAME));
    free(u);
    refresh();
    return 1;
}

static void allow_current(void)
{
    char *u;
    const RHit *h;
    if (pii_name_hit_stop()) return;                          // a name: "항상 제외"; anything else: the allow list
    if (pp.cur < 0 || pp.rows[pp.cur].kind != PR_HIT) { frame_notice(rs(R_N_ALLOW_NONE)); return; }
    h = &pp.h[pp.rows[pp.cur].idx];
    u = h->text;
    if (!u || !u[0]) { frame_notice(rs(R_N_ALLOW_NONE)); return; }
    pp.h[pp.rows[pp.cur].idx].checked = 0;                  // an item on the allow list is never pre-checked
    pp.h[pp.rows[pp.cur].idx].by_hand = 1;
    list_told(list_put("AllowList", u), u, rs(R_N_ALLOW));
    refresh();
}

/* ------------------------------------------------------------------ layout */

static int text_w(HDC dc, const wchar_t *t, int n) { SIZE sz; GetTextExtentPoint32W(dc, t, n, &sz); return sz.cx; }

/* The text of a text button as it is painted now. The button of the header is 92 px wide at 96 dpi: while a scan runs it says one word, because the sentence with its Esc hint
 * is already in the list, in the line under the types and in the status bar, and the button is greyed (WP-2.9c, C82: the sentence was cut at both ends). */
static const wchar_t *btn_text(int c)
{
    switch (c) {
    case C_FIND: return pp.scanning ? rs(R_SCANNING_BTN) : pp.have_scan ? rs(R_RESCAN) : rs(R_FIND);
    case C_AREA: return rs(R_AREA);
    case C_OCR: return rs(pp.ocr_busy ? R_OCR_STOP : R_OCR);
    case C_APPLY: return rs(R_APPLY);
    default: return L"";
    }
}

static void layout(void)
{
    int pad = S(8), w, y = 0, x, bw;
    HDC dc;
    HGDIOBJ old;
    SIZE sz;
    if (!pp.hwnd) return;
    if (hp.in_paint) hp.layouts_in_paint++;
    w = pp.cw;
    dc = GetDC(pp.hwnd);
    old = SelectObject(dc, frame_font());
    memset(pp.c, 0, sizeof pp.c);
    /* header */
    pp.c[C_CLOSE] = (RECT){w - pad - S(22), S(6), w - pad, S(6) + S(22)};
    pp.c[C_FIND] = (RECT){pp.c[C_CLOSE].left - S(6) - S(92), S(5), pp.c[C_CLOSE].left - S(6), S(29)};
    y = S(34);
    /* types */
    x = pad;
    {
        static const int ids[4] = {R_T_NAME, R_T_RRN, R_T_PHONE, R_T_OTHER};
        GetTextExtentPoint32W(dc, rs(R_TYPES), (int)wcslen(rs(R_TYPES)), &sz);
        x += sz.cx + S(6);
        for (int i = 0; i < 3; i++) {                                              /* WP-2.7 (C31): no "기타…" box: the other types of 5.3.4 have no matcher, so a greyed box that does nothing is left out */
            GetTextExtentPoint32W(dc, rs(ids[i]), (int)wcslen(rs(ids[i])), &sz);
            bw = S(18) + sz.cx + S(8);
            pp.c[C_T_NAME + i] = (RECT){x, y, x + bw, y + S(24)};
            x += bw;
        }
    }
    y += S(26);
    /* name and Latin boxes */
    {
        int lab = S(66);
        GetTextExtentPoint32W(dc, rs(R_ADDNAME), (int)wcslen(rs(R_ADDNAME)), &sz);
        if (sz.cx + S(6) > lab) lab = sz.cx + S(6);
        pp.c[C_PLUS] = (RECT){w - pad - S(26), y + S(1), w - pad, y + S(27)};
        MoveWindow(pp.e_name, pad + lab, y + S(1), pp.c[C_PLUS].left - S(4) - (pad + lab), S(26), TRUE);
        y += S(30);
        MoveWindow(pp.e_latin, pad + lab, y + S(1), w - pad - (pad + lab), S(26), TRUE);
        y += S(30);
    }
    /* the names already added, in rows of chips (1.1: one row, which ran out of the panel after the fourth) */
    memset(&pp.chips, 0, sizeof pp.chips); pp.chips_h = 0;
    if (pp.nnames > 0) {
        int cy = 0, most = pp.ch / 4 / S(24) * S(24);
        x = pad;
        for (int i = 0; i < pp.nnames; i++) {
            wchar_t *wn = w_of(pp.names[i].name);
            GetTextExtentPoint32W(dc, wn, (int)wcslen(wn), &sz);
            free(wn);
            bw = sz.cx + S(30);
            if (bw > w - 2 * pad) bw = w - 2 * pad;
            if (x > pad && x + bw > w - pad) { x = pad; cy += S(24); }
            pp.names[i].r = (RECT){x, cy, x + bw, cy + S(22)};
            x += bw + S(4);
        }
        pp.chips_h = cy + S(24);
        if (most < S(48)) most = S(48);
        pp.chips = (RECT){0, y, w, y + (pp.chips_h < most ? pp.chips_h : most)};
        y = pp.chips.bottom + S(2);
    }
    if (pp.chip_scroll > pp.chips_h - (pp.chips.bottom - pp.chips.top)) pp.chip_scroll = pp.chips_h - (pp.chips.bottom - pp.chips.top);
    if (pp.chip_scroll < 0) pp.chip_scroll = 0;
    /* resident number mask */
    {
        static const int ids[3] = {R_RRN6, R_RRN7, R_RRNF};
        GetTextExtentPoint32W(dc, rs(R_RRN_MODE), (int)wcslen(rs(R_RRN_MODE)), &sz);
        x = pad + sz.cx + S(6);
        for (int i = 0; i < 3; i++) {
            GetTextExtentPoint32W(dc, rs(ids[i]), (int)wcslen(rs(ids[i])), &sz);
            bw = S(18) + sz.cx + S(8);
            pp.c[C_RRN6 + i] = (RECT){x, y, x + bw, y + S(24)};
            x += bw;
        }
        y += S(24);
    }
    pp.c[C_REP] = (RECT){pad, y, w - pad, y + S(24)};
    y += S(26);
    pp.list = (RECT){0, y + S(22) + (pp.have_scan && pp.propagated_names > 0 && !pp.scanning ? S(18) : 0), w, pp.ch - S(40)};          /* a second line says that names were looked for everywhere (nothing is cut off, 6.1) */
    pp.c[C_AREA] = (RECT){pad, pp.ch - S(34), pad + S(104), pp.ch - S(6)};
    pp.c[C_APPLY] = (RECT){w - pad - S(84), pp.ch - S(34), w - pad, pp.ch - S(6)};
    pp.c[C_OCR] = (RECT){pad + S(104) + S(6), pp.ch - S(34), w - pad - S(84) - S(6), pp.ch - S(6)};
    if (pp.c[C_OCR].right - pp.c[C_OCR].left < S(40)) memset(&pp.c[C_OCR], 0, sizeof pp.c[C_OCR]);         /* no room: a very narrow panel loses the button, the menu command stays */
    pp.where_w = pp.where_raw > S(84) ? pp.where_raw : S(84);                                        /* WP-2.9c (C83): as wide as the widest location label of the rows needs ("Comment author 12" in English); measured in where_measure() when the hits change */
    if (pp.where_w > w * 2 / 5 && w * 2 / 5 > S(84)) pp.where_w = w * 2 / 5;                      /* never more than two fifths of the panel: the text of the hit keeps the rest */
    pp.foot = (RECT){0, pp.ch - S(40), w, pp.ch};
    if (pp.list.bottom < pp.list.top + S(40)) pp.list.bottom = pp.list.top + S(40);
    SelectObject(dc, old);
    ReleaseDC(pp.hwnd, dc);
    pp.lay_cw = pp.cw; pp.lay_ch = pp.ch; pp.lay_dpi = pp.dpi; pp.lay_nn = pp.nnames; pp.lay_two = pp.have_scan && pp.propagated_names > 0 && !pp.scanning; pp.lay_ok = 1;
}

/* WP-4.9 (R21): the widest location label among the hits that are not on a page. It was measured inside layout(), which a paint and a click ran: a GetTextExtent for every such hit each time.
 * Now it is measured when the hits or the DPI change (refresh), and layout() only takes the cap of two fifths of the width. */
static void where_measure(void)
{
    HDC dc;
    HGDIOBJ old;
    int i;
    pp.where_dirty = 0;
    pp.where_raw = 0;
    if (!pp.hwnd) { pp.where_dirty = 1; return; }
    dc = GetDC(pp.hwnd);
    if (!dc) return;
    old = SelectObject(dc, frame_font());
    for (i = 0; i < pp.nh; i++) {
        wchar_t b[200];
        int tw;
        if (pp.h[i].loc == MK_LOC_PAGE) continue;
        row_label(&pp.h[i], b, 200);
        tw = text_w(dc, b, (int)wcslen(b)) + S(6);
        if (tw > pp.where_raw) pp.where_raw = tw;
    }
    SelectObject(dc, old);
    ReleaseDC(pp.hwnd, dc);
}

/* The layout is made by refresh() whenever the size, the DPI, the name chips or the scan state change. A caller that is not sure (a click, a paint) asks for it to be current: when the key of the
 * last layout is the one of now this is a comparison, else the layout is made (and a paint that had to counts it in `stale_layouts`: it is always 0 in the tests). */
static int layout_key_now(void) { return pp.have_scan && pp.propagated_names > 0 && !pp.scanning; }
static void layout_ensure(void)
{
    if (pp.lay_ok && pp.lay_cw == pp.cw && pp.lay_ch == pp.ch && pp.lay_dpi == pp.dpi && pp.lay_nn == pp.nnames && pp.lay_two == layout_key_now()) return;
    if (hp.in_paint) hp.stale_layouts++;
    layout();
}

/* ------------------------------------------------------------------ painting */

static void box(HDC dc, const RECT *r, int state, int radio, int enabled)       // state: 0 off, 1 on, 2 mixed
{
    RECT b = {r->left, r->top + ((r->bottom - r->top) - S(14)) / 2, r->left + S(14), 0};
    UINT f = radio ? DFCS_BUTTONRADIO : DFCS_BUTTONCHECK;
    b.bottom = b.top + S(14);
    if (state == 1) f |= DFCS_CHECKED;
    if (state == 2) f |= DFCS_CHECKED | DFCS_INACTIVE;
    if (!enabled) f |= DFCS_INACTIVE;
    DrawFrameControl(dc, &b, DFC_BUTTON, f);
}

static void button(HDC dc, const RECT *r, const wchar_t *t, int primary, int enabled)
{
    HBRUSH bg = CreateSolidBrush(!enabled ? th(TC_BG) : primary ? th(TC_DANGER) : th(TC_BAR_HOT)), ln = CreateSolidBrush(th(TC_EDGE));
    RECT t2 = *r;
    FillRect(dc, r, bg);
    FrameRect(dc, r, ln);
    SetTextColor(dc, !enabled ? th(TC_TEXT_OFF) : primary ? RGB(0xFF, 0xFF, 0xFF) : K_TEXT);
    DrawTextW(dc, t, -1, &t2, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    DeleteObject(bg); DeleteObject(ln);
}


static void draw_ctx(HDC dc, RECT r, const RHit *h)
{
    wchar_t *all = w_of(h->ctx && h->ctx[0] ? h->ctx : h->text), *lb, *rb, *before, *match, *after;
    int avail = r.right - r.left, mw, bw, aw, nb, na;
    HFONT bf = bold_font(), nf = frame_font();
    if (!all) return;
    lb = wcschr(all, L'['); rb = wcsrchr(all, L']');
    if (h->ctx && h->ctx[0] && lb && rb && rb > lb) { *lb = 0; *rb = 0; before = all; match = lb + 1; after = rb + 1; }
    else { before = all + wcslen(all); match = all; after = before; }
    SelectObject(dc, bf);
    mw = text_w(dc, match, (int)wcslen(match));
    SelectObject(dc, nf);
    if (mw > avail) mw = avail;
    nb = (int)wcslen(before); na = (int)wcslen(after);
    bw = text_w(dc, before, nb); aw = text_w(dc, after, na);
    {
        int room = avail - mw, wb, wa;
        wb = bw < room * 2 / 5 ? bw : (aw < room - room * 2 / 5 ? room - aw : room * 2 / 5);
        if (wb > bw) wb = bw;
        if (wb < 0) wb = 0;
        wa = room - wb;
        if (wa > aw) wa = aw;
        if (wa < 0) wa = 0;
        /* the text before: its end, so the match stays next to what leads to it */
        { int k, lo = 0, hi = nb;
          while (lo < hi) { int mid = (lo + hi) / 2; if (text_w(dc, before + mid, nb - mid) > wb) lo = mid + 1; else hi = mid; }      /* WP-4.9 (R21): the first k whose rest fits; the rest is the narrower the larger k is, so a binary search (a measurement per character before: about 3 ms for a row, and a paint draws 25) */
          k = lo; if (k > 0 && wb > S(10)) { before += k; if (before[0] && k < nb) before[0] = L'…'; } else if (k > 0) before += nb; nb = (int)wcslen(before); bw = text_w(dc, before, nb); }
        { RECT b = {r.left, r.top, r.left + bw, r.bottom}; SetTextColor(dc, K_DIM); DrawTextW(dc, before, nb, &b, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX); }
        {
            RECT m = {r.left + bw, r.top + S(3), r.left + bw + mw, r.bottom - S(3)};
            HBRUSH hb = CreateSolidBrush(h->checked ? (th_dark() ? RGB(0x6A, 0x2A, 0x2A) : RGB(0xFF, 0xD8, 0xD8)) : th(TC_BAR_HOT));
            FillRect(dc, &m, hb);
            DeleteObject(hb);
            SelectObject(dc, bf);
            SetTextColor(dc, h->checked ? (th_dark() ? RGB(0xFF, 0xC8, 0xC8) : RGB(0xA0, 0x10, 0x10)) : K_TEXT);
            m.top = r.top; m.bottom = r.bottom;
            DrawTextW(dc, match, -1, &m, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
            SelectObject(dc, nf);
        }
        { RECT a = {r.left + bw + mw, r.top, r.right, r.bottom}; SetTextColor(dc, K_DIM); DrawTextW(dc, after, -1, &a, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS); }
    }
    free(all);
}

static const wchar_t *badge_of(const RHit *h)
{
    if (h->flags & MK_HIT_ALLOWLISTED) return rs(R_B_ALLOW);
    if (h->flags & MK_HIT_MASKED_ALREADY) return rs(R_B_MASKED);
    if (h->tags & MK_TAG_MISREAD) return rs(R_B_MISREAD);                    /* 1.1: read from a picture and only nearly a number: the place is right, the digits may not be */
    if (h->flags & MK_HIT_INVISIBLE_TEXT) return rs(R_B_OCR);
    if (h->tags & MK_TAG_LONG_CHAIN) return rs(R_B_LONG);
    if (h->tags & MK_TAG_ACCOUNT_MAYBE) return rs(R_B_ACCT);
    if (h->tags & MK_TAG_REFERENCE) return rs(R_B_REFNO);                    /* C67 (WP-2.3b): a landline-shaped number after a reference label */
    if (h->tags & MK_TAG_INSIDE_WORD) return rs(R_B_INSIDE);
    if (h->conf != MK_CONF_HIGH && h->group != G_MAYBE) return rs(R_B_CHECK);
    return NULL;
}

static void paint_row(HDC dc, int r, int w, int top)
{
    const PRow *pr = &pp.rows[r];
    RECT rc = {0, top, w, top + pr->h}, t;
    int focus = app_focus_hwnd() == pp.hwnd, cur = r == pp.cur || pp.all_sel;
    HBRUSH hb;
    wchar_t buf[200];
    if (pr->kind == PR_GROUP) {
        int sel = cn.s[pr->g], n = cn.n[pr->g];                                              /* WP-4.9 (R21): the counts of cn, made when something changed */
        static const int ids[G__COUNT] = {R_G_RRN, R_G_PHONE, R_G_NAME, R_G_MAYBE, R_G_OTHER, R_G_NONPAGE, R_G_MANUAL};
        hb = CreateSolidBrush(cur ? th(TC_SEL) : th(TC_BG));
        FillRect(dc, &rc, hb);
        DeleteObject(hb);
        SetTextColor(dc, K_TEXT);
        t = (RECT){S(6), top, S(22), top + pr->h};
        DrawTextW(dc, pp.collapsed[pr->g] ? L"▸" : L"▾", -1, &t, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        t = (RECT){S(22), top, S(40), top + pr->h};
        box(dc, &t, sel == n ? 1 : sel == 0 ? 0 : 2, 0, 1);
        count_text(buf, 200, n, sel);
        t = (RECT){S(44), top, w - S(8), top + pr->h};
        { RECT cr = t; SelectObject(dc, bold_font()); DrawTextW(dc, buf, -1, &cr, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX); SelectObject(dc, frame_font()); cr.left = cr.right - text_w(dc, buf, (int)wcslen(buf)) - S(4); t.right = cr.left; }
        SelectObject(dc, bold_font());
        DrawTextW(dc, rs(ids[pr->g]), -1, &t, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
        SelectObject(dc, frame_font());
    } else if (pr->kind == PR_CHIPS) {
        static const int ids[4] = {R_CH_MOBILE, R_CH_LAND, R_CH_FAX, R_CH_OTHER};
        int cat, x = S(28);
        for (cat = 0; cat < 4; cat++) {
            int n = cn.chip_n[cat], on = cn.chip_on[cat], cw;
            if (!n) continue;
            _snwprintf(buf, 200, L"%ls %d", rs(ids[cat]), n);
            cw = text_w(dc, buf, (int)wcslen(buf)) + S(14);
            t = (RECT){x, top + S(3), x + cw, top + pr->h - S(3)};
            hb = CreateSolidBrush(on == n ? (th_dark() ? RGB(0x6A, 0x2A, 0x2A) : RGB(0xFF, 0xD8, 0xD8)) : on == 0 ? th(TC_BG) : th(TC_BADGE));
            FillRect(dc, &t, hb);
            DeleteObject(hb);
            hb = CreateSolidBrush(th(TC_EDGE)); FrameRect(dc, &t, hb); DeleteObject(hb);
            SetTextColor(dc, K_TEXT);
            DrawTextW(dc, buf, -1, &t, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            x += cw + S(6);
        }
    } else if (pr->kind == PR_WARN) {
        hb = CreateSolidBrush(th(TC_NOTE));
        FillRect(dc, &rc, hb);
        DeleteObject(hb);
        SetTextColor(dc, th(TC_NOTE_TEXT));
        t = (RECT){S(8), top + S(2), w - S(8), top + pr->h - S(2)};
        ui_drawtext(dc, pp.warn[pr->idx].text, -1, &t, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);
    } else if (pr->kind == PR_MARK) {
        int nm;
        const RMark *mk = red_marks(&nm);
        const RMark *m = pr->idx < nm ? &mk[pr->idx] : NULL;
        if (!m) return;
        if (cur) { hb = CreateSolidBrush(th(TC_SEL)); FillRect(dc, &rc, hb); DeleteObject(hb); }
        t = (RECT){S(28), top, S(46), top + pr->h};
        box(dc, &t, m->checked ? 1 : 0, 0, 1);
        if (m->raster) _snwprintf(buf, 200, rs(R_M_RASTER), m->page + 1);
        else _snwprintf(buf, 200, rs(R_M_AREA), m->page + 1);
        if (!m->raster && m->nq > 0) { wchar_t x2[60]; _snwprintf(x2, 60, rs(R_M_CHARS), m->nq); wcscat(buf, L" · "); wcscat(buf, x2); }
        SetTextColor(dc, K_TEXT);
        t = (RECT){S(52), top, w - S(8), top + pr->h};
        DrawTextW(dc, buf, -1, &t, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    } else {
        const RHit *h = &pp.h[pr->idx];
        int ind = is_child(h) ? S(16) : 0, x = S(28) + ind;
        const wchar_t *bg = badge_of(h);
        if (cur) { hb = CreateSolidBrush(th(TC_SEL)); FillRect(dc, &rc, hb); DeleteObject(hb); }
        if (focus && r == pp.cur) { RECT f = rc; InflateRect(&f, -1, -1); DrawFocusRect(dc, &f); }
        t = (RECT){x, top, x + S(18), top + pr->h};
        box(dc, &t, h->checked ? 1 : 0, 0, 1);
        x += S(20);
        if (ind) { SetTextColor(dc, K_DIM); t = (RECT){x - S(34), top, x - S(20), top + pr->h}; DrawTextW(dc, L"↳", -1, &t, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX); }
        row_label(h, buf, 200);
        SetTextColor(dc, K_TEXT);
        { int pw = h->loc == MK_LOC_PAGE ? S(34) : pp.where_w; t = (RECT){x, top, x + pw, top + pr->h}; DrawTextW(dc, buf, -1, &t, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS); x += pw + S(2); }
        {
            int bwid = 0;
            if (bg) { bwid = text_w(dc, bg, (int)wcslen(bg)) + S(12); }
            t = (RECT){x, top, w - S(8) - (bwid ? bwid + S(4) : 0), top + pr->h};
            draw_ctx(dc, t, h);
            if (bg) {
                RECT b = {w - S(8) - bwid, top + S(4), w - S(8), top + pr->h - S(4)};
                hb = CreateSolidBrush(th(TC_BADGE)); FillRect(dc, &b, hb); DeleteObject(hb);
                SetTextColor(dc, th(TC_NOTE_TEXT));
                DrawTextW(dc, bg, -1, &b, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            }
        }
    }
    { HBRUSH ln = CreateSolidBrush(th(TC_ROW_LINE)); RECT s = {0, top + pr->h - 1, w, top + pr->h}; FillRect(dc, &s, ln); DeleteObject(ln); }
}

static RECT chip_rect(int i) { RECT r = pp.names[i].r; OffsetRect(&r, 0, pp.chips.top - pp.chip_scroll); return r; }

static void paint_to(HDC dc, int w)
{
    RECT all = {0, 0, w, pp.ch};
    hp.in_paint++; hp.paints++;
    HBRUSH bg = CreateSolidBrush(th(TC_FIELD)), head = CreateSolidBrush(th(TC_BAR)), line = CreateSolidBrush(th(TC_LINE));
    HGDIOBJ old = SelectObject(dc, frame_font());
    int r, pad = S(8), sel, apply_on = red_en_apply();
    wchar_t buf[200];
    layout_ensure();                                                       /* WP-4.9 (R21): the layout and the counts were made when something changed (refresh); a paint reads them */
    sel = cn.valid ? cn.sel : 0;
    FillRect(dc, &all, bg);
    SetBkMode(dc, TRANSPARENT);
    /* the list */
    {
        int saved = SaveDC(dc);                                            /* the clip is in logical units: a shot prints through an origin shift */
        IntersectClipRect(dc, pp.list.left, pp.list.top, pp.list.right, pp.list.bottom);
        for (r = 0; r < pp.nrows; r++) {
            int top = pp.list.top + pp.rows[r].y - pp.scroll;
            if (top + pp.rows[r].h <= pp.list.top || top >= pp.list.bottom) continue;
            paint_row(dc, r, w, top);
        }
        if (pp.nrows == 0) {
            RECT m = {S(14), pp.list.top + S(18), w - S(14), pp.list.top + S(110)};
            SetTextColor(dc, K_DIM);
            ui_drawtext(dc, pp.ocr_busy ? rs(R_N_OCR_SHORT) : pp.scanning ? rs(R_N_SCANNING_SHORT) : pp.have_scan ? rs(R_NONE_FOUND) : rs(R_EMPTY), -1, &m, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX);
        }
        RestoreDC(dc, saved);
        SelectObject(dc, frame_font());
    }
    /* header and options */
    { RECT hd = {0, 0, w, S(34)}; FillRect(dc, &hd, head); }
    { RECT b = {0, S(33), w, S(34)}; FillRect(dc, &b, line); }
    { RECT b = {0, 0, 1, pp.ch}; FillRect(dc, &b, line); }
    { RECT t = {pad, 0, pp.c[C_FIND].left - S(4), S(34)}; SelectObject(dc, bold_font()); SetTextColor(dc, K_TEXT); DrawTextW(dc, rs(R_TITLE), -1, &t, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS); SelectObject(dc, frame_font()); }
    button(dc, &pp.c[C_FIND], btn_text(C_FIND), 0, !pp.scanning && !pp.ocr_busy);
    button(dc, &pp.c[C_CLOSE], L"×", 0, 1);
    {
        static const int ids[4] = {R_T_NAME, R_T_RRN, R_T_PHONE, R_T_OTHER};
        int i, on[4] = {pp.t_name, pp.t_rrn, pp.t_phone, 0};
        RECT t = {pad, pp.c[C_T_NAME].top, pp.c[C_T_NAME].left - S(2), pp.c[C_T_NAME].bottom};
        SetTextColor(dc, K_TEXT);
        DrawTextW(dc, rs(R_TYPES), -1, &t, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        for (i = 0; i < 3; i++) {
            RECT c = pp.c[C_T_NAME + i], tx = c;
            box(dc, &c, on[i], 0, 1);
            tx.left += S(18);
            SetTextColor(dc, K_TEXT);
            DrawTextW(dc, rs(ids[i]), -1, &tx, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        }
    }
    {
        RECT lab = {pad, S(34) + S(26), S(120), S(34) + S(26) + S(30)}, lab2 = {pad, S(34) + S(56), S(120), S(34) + S(86)};
        SetTextColor(dc, K_TEXT);
        DrawTextW(dc, rs(R_ADDNAME), -1, &lab, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        DrawTextW(dc, rs(R_LATIN), -1, &lab2, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        button(dc, &pp.c[C_PLUS], L"+", 0, 1);
    }
    if (pp.nnames > 0) {
        int i, seen = pp.chips.bottom - pp.chips.top, was = SaveDC(dc);
        HBRUSH hb = CreateSolidBrush(th(TC_CHIP)), ln = CreateSolidBrush(th(TC_CHIP_LINE));
        IntersectClipRect(dc, pp.chips.left, pp.chips.top, pp.chips.right, pp.chips.bottom);
        for (i = 0; i < pp.nnames; i++) {
            RECT c = chip_rect(i), t = c;
            wchar_t *wn;
            if (c.bottom <= pp.chips.top || c.top >= pp.chips.bottom) continue;
            wn = w_of(pp.names[i].name);
            FillRect(dc, &c, hb); FrameRect(dc, &c, ln);
            SetTextColor(dc, K_TEXT);
            t.left += S(8); t.right -= S(20);
            DrawTextW(dc, wn, -1, &t, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
            t = c; t.left = t.right - S(20);
            DrawTextW(dc, L"×", -1, &t, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            free(wn);
        }
        if (pp.chips_h > seen) {                                                /* more of them than are shown: where one is in them, at the edge */
            RECT b = {pp.cw - S(4), pp.chips.top + (int)((double)pp.chip_scroll * seen / pp.chips_h), pp.cw - S(1), 0};
            b.bottom = b.top + (int)((double)seen * seen / pp.chips_h);
            FillRect(dc, &b, ln);
        }
        DeleteObject(hb); DeleteObject(ln);
        RestoreDC(dc, was);
    }
    {
        static const int ids[3] = {R_RRN6, R_RRN7, R_RRNF};
        int i;
        RECT t = {pad, pp.c[C_RRN6].top, pp.c[C_RRN6].left - S(2), pp.c[C_RRN6].bottom};
        SetTextColor(dc, K_TEXT);
        DrawTextW(dc, rs(R_RRN_MODE), -1, &t, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        for (i = 0; i < 3; i++) {
            RECT c = pp.c[C_RRN6 + i], tx = c;
            box(dc, &c, pp.rrn_mask == i, 1, 1);
            tx.left += S(18);
            DrawTextW(dc, rs(ids[i]), -1, &tx, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        }
        { RECT c = pp.c[C_REP], tx = c; box(dc, &c, pp.rep, 0, 1); tx.left += S(18); DrawTextW(dc, rs(R_REP), -1, &tx, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS); }
    }
    {
        int two = pp.have_scan && pp.propagated_names > 0 && !pp.scanning;
        RECT st = {pad, pp.list.top - S(22) - (two ? S(18) : 0), w - pad, pp.list.top - (two ? S(18) : 0)}, st2 = {pad, pp.list.top - S(22), w - pad, pp.list.top - S(2)};
        if (pp.ocr_busy) ocr_progress(buf, 200);
        else if (pp.scanning && pp.prog) _snwprintf(buf, 200, rs(R_SCANNING), pp.prog->progress, pp.prog->progress_max);
        else if (pp.have_scan) _snwprintf(buf, 200, rs(R_SCAN_DONE2), pp.nh);
        else buf[0] = 0;
        SetTextColor(dc, K_DIM);
        DrawTextW(dc, buf, -1, &st, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
        if (two) { wchar_t x2[120]; _snwprintf(x2, 120, rs(R_SCAN_NAMES), pp.propagated_names); DrawTextW(dc, x2, -1, &st2, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS); }
        { RECT b = {0, pp.list.top - 1, w, pp.list.top}; FillRect(dc, &b, line); }
    }
    /* footer */
    { RECT b = {0, pp.foot.top, w, pp.foot.bottom}; FillRect(dc, &b, head); RECT l = {0, pp.foot.top, w, pp.foot.top + 1}; FillRect(dc, &l, line); }
    _snwprintf(buf, 200, rs(R_FOOT), sel, cn.valid ? cn.pages : 0);                                 /* the count of checked hits and of the pages they lie on: cn (counts_update), no loop in a paint */
    {
        RECT t = {pad, pp.foot.top + S(2), w - pad, pp.foot.top + S(18)};
        SetTextColor(dc, K_TEXT);
        DrawTextW(dc, buf, -1, &t, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }
    pp.c[C_AREA].top = pp.c[C_OCR].top = pp.c[C_APPLY].top = pp.foot.top + S(19);
    pp.c[C_AREA].bottom = pp.c[C_OCR].bottom = pp.c[C_APPLY].bottom = pp.foot.bottom - S(3);
    button(dc, &pp.c[C_AREA], btn_text(C_AREA), 0, canvas_state() == 2);
    if (pp.c[C_OCR].right > pp.c[C_OCR].left) button(dc, &pp.c[C_OCR], btn_text(C_OCR), 0, ocr_enabled());
    button(dc, &pp.c[C_APPLY], btn_text(C_APPLY), 1, apply_on);
    SelectObject(dc, old);
    DeleteObject(bg); DeleteObject(head); DeleteObject(line);
    hp.in_paint--;
}

/* ------------------------------------------------------------------ input */

static int control_at(int x, int y)
{
    POINT p = {x, y};
    int i;
    for (i = 0; i < C__COUNT; i++) if (pp.c[i].right > pp.c[i].left && PtInRect(&pp.c[i], p)) return i;
    for (i = 0; i < pp.nnames && PtInRect(&pp.chips, p); i++) { RECT r = chip_rect(i); if (PtInRect(&r, p)) return C_CHIPX + i; }
    return -1;
}

static int row_at(int y)
{
    int lo = 0, hi = pp.nrows - 1, yy = y - pp.list.top + pp.scroll;
    if (y < pp.list.top || y >= pp.list.bottom) return -1;
    while (lo <= hi) {                                                     /* the rows are in the order of their y: a binary search (it was a walk over all rows) */
        int mid = (lo + hi) / 2;
        if (yy < pp.rows[mid].y) hi = mid - 1;
        else if (yy >= pp.rows[mid].y + pp.rows[mid].h) lo = mid + 1;
        else return mid;
    }
    return -1;
}

static void click_control(int c)
{
    if (c == C_FIND) pii_scan_start();
    else if (c == C_CLOSE) { if (pp.scanning && !pii_quiet()) pii_scan_cancel(); pii_ocr_stop(); pii_show(0); }
    else if (c == C_T_NAME) pp.t_name = !pp.t_name;
    else if (c == C_T_RRN) pp.t_rrn = !pp.t_rrn;
    else if (c == C_T_PHONE) pp.t_phone = !pp.t_phone;
    else if (c == C_PLUS) name_add_from_boxes();
    else if (c >= C_RRN6 && c <= C_RRNF) set_mask(c - C_RRN6);
    else if (c == C_REP) pp.rep = !pp.rep;
    else if (c == C_AREA) red_cmd(CMD_MARK_AREA);
    else if (c == C_APPLY) { if (red_en_apply() && !dlg_perm_gate(CMD_REDACT_APPLY)) red_cmd(CMD_REDACT_APPLY); }       /* WP-2.9 (C86): this button does not come through cmd_run */
    else if (c == C_OCR) { if (pp.ocr_busy) pii_ocr_stop(); else pii_ocr_start(); }
    else if (c >= C_CHIPX) name_remove(c - C_CHIPX);
    InvalidateRect(pp.hwnd, NULL, FALSE);
}

static void click_row(int r, int x)
{
    const PRow *pr;
    int rows_changed = 0, checks_changed = 0;
    if (r < 0) return;
    pr = &pp.rows[r];
    pp.cur = r; pp.all_sel = 0;
    if (pr->kind == PR_GROUP) {
        if (x < S(22)) { pp.collapsed[pr->g] = !pp.collapsed[pr->g]; rows_changed = 1; }
        else if (x < S(42)) { toggle_group(pr->g); checks_changed = 1; }
    } else if (pr->kind == PR_CHIPS) {
        HDC dc = GetDC(pp.hwnd);
        HGDIOBJ old = SelectObject(dc, frame_font());
        static const int ids[4] = {R_CH_MOBILE, R_CH_LAND, R_CH_FAX, R_CH_OTHER};
        int cat, cx = S(28);
        for (cat = 0; cat < 4; cat++) {
            int n = cn.chip_n[cat], cw;                                    /* the number of numbers of a chip: counted when something changed, not by a walk over all hits */
            wchar_t buf[60];
            if (!n) continue;
            _snwprintf(buf, 60, L"%ls %d", rs(ids[cat]), n);
            cw = text_w(dc, buf, (int)wcslen(buf)) + S(14);
            if (x >= cx && x < cx + cw) { toggle_chip(cat); checks_changed = 1; break; }
            cx += cw + S(6);
        }
        SelectObject(dc, old);
        ReleaseDC(pp.hwnd, dc);
    } else if (pr->kind == PR_HIT) {
        const RHit *h = &pp.h[pr->idx];
        int cx0 = S(28) + (is_child(h) ? S(16) : 0);
        if (x >= cx0 && x < cx0 + S(20)) { pii_set_checked(pr->idx, !h->checked); checks_changed = 1; }
        else jump_row(r);
    } else if (pr->kind == PR_MARK) {
        if (x >= S(28) && x < S(48)) { toggle_row(r); checks_changed = 1; } else jump_row(r);
    } else if (pr->kind == PR_WARN) jump_row(r);
    /* WP-4.9 (R21): this was refresh() for every click: the rows, the layout and the scroll bar again. A fold changes the rows; a check box changes the counts and what shows them; a jump only moves the cursor. */
    if (rows_changed) refresh();
    else if (checks_changed) refresh_light();
    else if (pp.hwnd && pp.visible) InvalidateRect(pp.hwnd, NULL, FALSE);
}

static void move_cur(int to)
{
    if (pp.nrows == 0) return;
    if (to < 0) to = 0;
    if (to >= pp.nrows) to = pp.nrows - 1;
    pp.cur = to; pp.all_sel = 0;
    ensure_visible(to);
    update_bar();
    InvalidateRect(pp.hwnd, NULL, FALSE);
    if (pp.rows[to].kind == PR_HIT) canvas_invalidate();
}

static void next_hit(int dir)
{
    int r = pp.cur < 0 ? (dir > 0 ? -1 : pp.nrows) : pp.cur;
    for (r += dir; r >= 0 && r < pp.nrows; r += dir) if (pp.rows[r].kind == PR_HIT || pp.rows[r].kind == PR_MARK) { move_cur(r); jump_row(r); return; }
}

static void on_key(unsigned vk, int mods)
{
    int r = pp.cur;
    if ((mods & KM_CTRL) && !(mods & KM_ALT) && vk == 'A') { pp.all_sel = 1; InvalidateRect(pp.hwnd, NULL, FALSE); return; }
    if (mods & KM_ALT) { if (vk == VK_RETURN) { allow_current(); return; } cmd_key(vk, mods, 0); return; }
    if ((mods & KM_CTRL) && (vk == VK_DOWN || vk == VK_UP)) { next_hit(vk == VK_DOWN ? 1 : -1); return; }      /* WP-2.7 (C31): the next and the previous hit; F8 belongs to the toolbar (design 6.4), it was taken here before */
    if (!(mods & KM_CTRL)) {
        switch (vk) {
        case VK_UP: move_cur(r < 0 ? pp.nrows - 1 : r - 1); return;
        case VK_DOWN: move_cur(r < 0 ? 0 : r + 1); return;
        case VK_HOME: move_cur(0); return;
        case VK_END: move_cur(pp.nrows - 1); return;
        case VK_PRIOR: move_cur(r - 6); return;
        case VK_NEXT: move_cur(r + 6); return;
        case VK_SPACE:
            if (pp.all_sel) toggle_all(); else toggle_row(r);
            refresh_light();                                                /* only check boxes change (WP-4.9) */
            return;
        case VK_RETURN:
            if (r >= 0 && pp.rows[r].kind == PR_GROUP) { pp.collapsed[pp.rows[r].g] = !pp.collapsed[pp.rows[r].g]; refresh(); }
            else jump_row(r);
            return;
        case VK_DELETE:
            if (pp.all_sel) { int g; for (g = 0; g < G__COUNT; g++) set_group(g, 0); }
            else if (r >= 0 && pp.rows[r].kind == PR_GROUP) set_group(pp.rows[r].g, 0);
            else if (r >= 0 && pp.rows[r].kind == PR_HIT) pii_set_checked(pp.rows[r].idx, 0);
            else if (r >= 0 && pp.rows[r].kind == PR_MARK) { red_mark_set_checked(pp.rows[r].idx, 0); cn.valid = 0; }
            refresh_light();
            return;
        case VK_LEFT: case VK_RIGHT:
            if (r >= 0) { int g = pp.rows[r].g; if (g >= 0) { pp.collapsed[g] = vk == VK_LEFT; rebuild_rows(); { int gr = row_of_group(g); if (vk == VK_LEFT && gr >= 0) pp.cur = gr; } refresh(); } }
            return;
        case VK_ESCAPE:
            if (red_esc()) return;                                  // a running scan or apply, the rectangle tool, the selected mark
            app_set_focus(canvas_hwnd());
            return;
        case VK_TAB: app_set_focus((mods & KM_SHIFT) ? pp.e_latin : pp.e_name); return;
        case 'A': case 'R':
            if (r >= 0 && pp.rows[r].g >= 0) { set_group(pp.rows[r].g, vk == 'A'); refresh_light(); }
            return;
        default: break;
        }
    }
    cmd_key(vk, mods, 0);
}

static LRESULT CALLBACK panel_proc_inner(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_CTLCOLOREDIT: case WM_CTLCOLORSTATIC: return th_ctlcolor((HDC)wp, 1);                      /* WP-2.7: a box you type in follows the palette */
    case WM_MK_RED: red_on_msg((RMsg *)lp); return 0;
    case WM_MK_OCR: pii_on_ocr((OcrMsg *)lp); return 0;
    case WM_MK_OCRNEWS: if (pp.ocr_busy && (unsigned)wp == pp.ocr_serial) { if (pp.ocr_flight) pp.ocr_news = 1; else ocr_push(); } return 0;
    case WM_ERASEBKGND: return 1;
    case WM_SIZE: { RECT rc; GetClientRect(h, &rc); pp.cw = rc.right; pp.ch = rc.bottom; if (pp.visible) refresh(); return 0; }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        if (pp.cw > 0 && pp.ch > 0) {
            if (!pp.mdc) pp.mdc = CreateCompatibleDC(dc);
            if (!pp.mbmp || pp.mw != pp.cw || pp.mh != pp.ch) {
                if (pp.mbmp) { SelectObject(pp.mdc, pp.mold); DeleteObject(pp.mbmp); }
                pp.mbmp = CreateCompatibleBitmap(dc, pp.cw, pp.ch);
                pp.mold = (HBITMAP)SelectObject(pp.mdc, pp.mbmp);
                pp.mw = pp.cw; pp.mh = pp.ch;
            }
            paint_to(pp.mdc, pp.cw);
            BitBlt(dc, 0, 0, pp.cw, pp.ch, pp.mdc, 0, 0, SRCCOPY);
        }
        EndPaint(h, &ps);
        return 0;
    }
    case WM_PRINT: case WM_PRINTCLIENT:
        paint_to((HDC)wp, pp.cw);
        if (m == WM_PRINT && (lp & PRF_NONCLIENT)) DefWindowProcW(h, m, wp, PRF_NONCLIENT);                                          /* the scroll bar */
        {   /* the two edit boxes, where they are (the frame's shot prints this window without PRF_CHILDREN) */
            HWND e[2] = {pp.e_name, pp.e_latin};
            int k;
            for (k = 0; k < 2; k++) {
                RECT r;
                int saved;
                if (!e[k] || !IsWindowVisible(e[k])) continue;
                GetWindowRect(e[k], &r);
                MapWindowPoints(NULL, h, (POINT *)&r, 2);
                saved = SaveDC((HDC)wp);
                IntersectClipRect((HDC)wp, r.left, r.top, r.right, r.bottom);
                OffsetViewportOrgEx((HDC)wp, r.left, r.top, NULL);
                SendMessageW(e[k], WM_PRINT, wp, PRF_CLIENT | PRF_NONCLIENT | PRF_ERASEBKGND);
                RestoreDC((HDC)wp, saved);
            }
        }
        return 0;
    case WM_VSCROLL: {
        SCROLLINFO si;
        int pos = pp.scroll;
        memset(&si, 0, sizeof si);
        si.cbSize = sizeof si; si.fMask = SIF_ALL;
        GetScrollInfo(h, SB_VERT, &si);
        switch (LOWORD(wp)) {
        case SB_LINEUP: pos -= S(26); break;
        case SB_LINEDOWN: pos += S(26); break;
        case SB_PAGEUP: pos -= (int)si.nPage; break;
        case SB_PAGEDOWN: pos += (int)si.nPage; break;
        case SB_THUMBTRACK: case SB_THUMBPOSITION: pos = si.nTrackPos; break;
        default: return 0;
        }
        pp.scroll = pos; clamp_scroll(); update_bar(); InvalidateRect(h, NULL, FALSE);
        return 0;
    }
    case WM_MOUSEWHEEL: {
        POINT at = {(short)LOWORD(lp), (short)HIWORD(lp)};
        ScreenToClient(h, &at);
        if (pp.chips_h > pp.chips.bottom - pp.chips.top && PtInRect(&pp.chips, at)) {             /* 1.1: over the names, their rows */
            pp.chip_scroll -= (short)HIWORD(wp) * S(24) / WHEEL_DELTA;
            layout();
            InvalidateRect(h, NULL, FALSE);
            return 0;
        }
        pp.scroll -= (short)HIWORD(wp) * (S(26) * 2) / WHEEL_DELTA; clamp_scroll(); update_bar(); InvalidateRect(h, NULL, FALSE); return 0;
    }
    case WM_COMMAND:
        if (HIWORD(wp) == EN_CHANGE) {
            if ((HWND)lp == pp.e_name) latin_prefill();
            else if ((HWND)lp == pp.e_latin && !g_latin_self) { wchar_t l[8]; GetWindowTextW(pp.e_latin, l, 8); g_latin_user = l[0] != 0; }       /* typing in the box is the person's own spelling; emptying it gives the box back */
        }
        return 0;
    case WM_GETDLGCODE: return DLGC_WANTARROWS | DLGC_WANTCHARS | DLGC_WANTALLKEYS;
    case WM_KEYDOWN: on_key((unsigned)wp, app_mods()); return 0;
    case WM_SYSKEYDOWN: on_key((unsigned)wp, app_mods() | KM_ALT); return 0;
    case WM_CHAR: return 0;
    case WM_LBUTTONDOWN: {
        int x = (short)LOWORD(lp), y = (short)HIWORD(lp), c;
        app_set_focus(h);
        layout_ensure();
        c = control_at(x, y);
        if (c >= 0) { click_control(c); return 0; }
        click_row(row_at(y), x);
        return 0;
    }
    case WM_TIMER:
        if (wp == T_PULSE) { canvas_invalidate(); if (app_ms() - pp.pulse_t > 700.0) KillTimer(h, T_PULSE); }
        else if (wp == T_PROG) pii_tick();
        return 0;
    case WM_DESTROY:
        if (pp.mbmp) { SelectObject(pp.mdc, pp.mold); DeleteObject(pp.mbmp); pp.mbmp = NULL; }
        if (pp.mdc) { DeleteDC(pp.mdc); pp.mdc = NULL; }
        break;
    default: break;
    }
    return DefWindowProcW(h, m, wp, lp);
}

static LRESULT CALLBACK panel_proc(HWND h, UINT m, WPARAM wp, LPARAM lp)         /* WP-4.9 (R21): the cost of every handler of the panel, as the frame measures its own */
{
    double t0 = app_ms(), ms;
    LRESULT r = panel_proc_inner(h, m, wp, lp);
    ms = app_ms() - t0;
    hp.n++;
    if (ms > hp.worst_ms) { hp.worst_ms = ms; hp.worst_msg = m; }
    if (m == WM_PAINT && ms > hp.paint_ms) hp.paint_ms = ms;
    else if (m == WM_LBUTTONDOWN && ms > hp.click_ms) hp.click_ms = ms;
    else if ((m == WM_KEYDOWN || m == WM_SYSKEYDOWN) && ms > hp.key_ms) hp.key_ms = ms;
    else if (m >= WM_APP && ms > hp.app_ms) hp.app_ms = ms;                          /* the answers of the doc thread (the scan result, the OCR answer) */
    return r;
}

/* the two edit boxes: Enter adds the name once (not while a syllable is still being composed), Esc and Tab move on */
static LRESULT CALLBACK edit_sub(HWND h, UINT m, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref)
{
    int *composing = (int *)ref;
    switch (m) {
    case WM_IME_STARTCOMPOSITION: *composing = 1; break;
    case WM_IME_ENDCOMPOSITION: { LRESULT r = DefSubclassProc(h, m, wp, lp); *composing = 0; return r; }
    case WM_CHAR: if (wp == '\r' || wp == '\n' || wp == 27 || wp == '\t') return 0; break;
    case WM_KEYDOWN: {
        unsigned vk = (unsigned)wp;
        int mods = app_mods();
        if (vk == VK_PROCESSKEY) break;
        if (vk == VK_RETURN && !*composing) { name_add_from_boxes(); return 0; }
        if (vk == VK_ESCAPE && !*composing) { app_set_focus(pp.hwnd); return 0; }
        if (vk == VK_TAB) { HWND to = h == pp.e_name && !(mods & KM_SHIFT) ? pp.e_latin : h == pp.e_latin && (mods & KM_SHIFT) ? pp.e_name : pp.hwnd; app_set_focus(to); if (to != pp.hwnd) SendMessageW(to, EM_SETSEL, 0, -1); return 0; }
        if (cmd_key(vk, mods, 1)) return 0;
        break;
    }
    case WM_SYSKEYDOWN: if (cmd_key((unsigned)wp, app_mods() | KM_ALT, 1)) return 0; break;
    case WM_PAINT: case WM_PRINTCLIENT: case WM_PRINT: {
        LRESULT r = DefSubclassProc(h, m, wp, lp);
        if (GetWindowTextLengthW(h) == 0 && app_focus_hwnd() != h) {
            const wchar_t *cue = h == pp.e_name ? rs(R_NAME_HINT) : rs(R_LATIN_HINT);
            HDC dc = m == WM_PAINT ? GetDC(h) : (HDC)wp;
            RECT rc;
            GetClientRect(h, &rc);
            rc.left += S(5);
            if (dc) {
                HGDIOBJ old = SelectObject(dc, frame_font());
                SetBkMode(dc, TRANSPARENT); SetTextColor(dc, th(TC_TEXT_OFF));
                DrawTextW(dc, cue, -1, &rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
                SelectObject(dc, old);
                if (m == WM_PAINT) ReleaseDC(h, dc);
            }
        }
        return r;
    }
    case WM_NCDESTROY: RemoveWindowSubclass(h, edit_sub, id); break;
    default: break;
    }
    return DefSubclassProc(h, m, wp, lp);
}

static int g_comp[2];

HWND pii_create(HWND parent, int dpi)
{
    WNDCLASSEXW wc;
    char v[16];
    pp.dpi = dpi;
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = panel_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = PANEL_CLASS;
    RegisterClassExW(&wc);
    pp.hwnd = CreateWindowExW(0, PANEL_CLASS, L"", WS_CHILD | WS_VSCROLL | WS_CLIPSIBLINGS | WS_CLIPCHILDREN, 0, 0, S(320), 100, parent, NULL, wc.hInstance, NULL);
    if (!pp.hwnd) return NULL;
    ImmAssociateContextEx(pp.hwnd, NULL, 0);                                  // design 6.5: letter keys work in Hangul mode
    pp.e_name = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL, 0, 0, 10, 10, pp.hwnd, NULL, wc.hInstance, NULL);
    pp.e_latin = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL, 0, 0, 10, 10, pp.hwnd, NULL, wc.hInstance, NULL);
    { HWND e[2] = {pp.e_name, pp.e_latin}; int i; for (i = 0; i < 2; i++) { SendMessageW(e[i], WM_SETFONT, (WPARAM)frame_font(), TRUE); SendMessageW(e[i], EM_SETLIMITTEXT, 60, 0); SendMessageW(e[i], EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELONG(S(4), S(4))); SetWindowSubclass(e[i], edit_sub, (UINT_PTR)(i + 1), (DWORD_PTR)&g_comp[i]); } }
    settings_value("RrnMask", v, sizeof v);
    pp.rrn_mask = !strcmp(v, "back7") ? MK_RRN_BACK7 : !strcmp(v, "full") ? MK_RRN_FULL : MK_RRN_BACK6;
    pp.rep = settings_num("PhoneRepresentative");
    settings_value("NamePropagate", v, sizeof v);
    pp.propagate = strcmp(v, "0") != 0;
    return pp.hwnd;
}

HWND pii_hwnd(void) { return pp.hwnd; }
int pii_visible(void) { return pp.visible; }
int pii_width(void) { return pp.visible ? S(320) : 0; }
void pii_move(int x, int y, int w, int h) { if (pp.hwnd) MoveWindow(pp.hwnd, x, y, w, h, TRUE); }

void pii_set_dpi(int dpi)
{
    pp.dpi = dpi;
    pp.where_dirty = 1;                                                                               /* the label widths are in pixels of this DPI */
    if (pp.e_name) { SendMessageW(pp.e_name, WM_SETFONT, (WPARAM)frame_font(), TRUE); SendMessageW(pp.e_latin, WM_SETFONT, (WPARAM)frame_font(), TRUE); }
    if (pp.visible) refresh();                              /* WP-3.3 (B17): a panel nobody sees is laid out when it is shown (pii_show calls refresh), not in the handler of the DPI change: it cost 5 to 8 ms there */
}

void pii_show(int on)
{
    if (on == pp.visible || !pp.hwnd) return;
    pp.visible = on;
    ShowWindow(pp.hwnd, on ? SW_SHOWNA : SW_HIDE);
    frame_relayout();
    if (on) { refresh(); app_set_focus(pp.hwnd); }
    else { app_set_focus(canvas_hwnd()); canvas_invalidate(); frame_status_changed(); }
}

/* 1.1: a quarter turn or more, clockwise, of quads on a page that was shown w points wide and h high. The corners keep their names: the upper left one of a turned word is where the word begins. */
void pii_turn_quads(mk_quad *q, int n, int turn, float w, float h)
{
    int i, k;
    for (i = 0; i < n; i++) for (k = 0; k < 4; k++) {
        float *p = &q[i].ulx + 2 * k, x = p[0], y = p[1];
        if (turn == 90) { p[0] = h - y; p[1] = x; }
        else if (turn == 180) { p[0] = w - x; p[1] = h - y; }
        else if (turn == 270) { p[0] = y; p[1] = w - x; }
    }
}

/* 1.1: the items with the pages as they are now: one that stood on a page goes with it, one whose page was taken out goes, a page that is there twice has them twice */
static void park_hits(RHit **h, int *n, const RPark *p)
{
    int i, k, m = 0, most = 0;
    RHit *to;
    for (i = 0; i < *n; i++) for (k = (*h)[i].page < 0 ? p->n : 0; k <= p->n; k++) most += k == p->n ? (*h)[i].page < 0 : p->from[k] == (*h)[i].page;
    to = (RHit *)calloc((size_t)most + 1, sizeof *to);
    for (i = 0; to && i < *n; i++) {
        const RHit *f = &(*h)[i];
        for (k = f->page < 0 ? p->n : 0; k <= p->n; k++) {
            if (k == p->n ? f->page >= 0 : p->from[k] != f->page) continue;
            to[m] = *f;
            if (k < p->n) to[m].page = k;
            copy_quads(f->q, f->nq, &to[m].q); copy_quads(f->m, f->nm, &to[m].m);
            if (!to[m].q) to[m].nq = 0;
            if (!to[m].m) to[m].nm = 0;
            to[m].text = rd_dup(f->text); to[m].norm = rd_dup(f->norm); to[m].ctx = rd_dup(f->ctx); to[m].where = rd_dup(f->where);
            if (k < p->n) { pii_turn_quads(to[m].q, to[m].nq, p->turn[k], p->w[k], p->h[k]); pii_turn_quads(to[m].m, to[m].nm, p->turn[k], p->w[k], p->h[k]); }
            m++;
        }
    }
    hits_free(*h, *n);
    *h = to; *n = m;
}

static void park_pages(int **l, int *n, const RPark *p)
{
    int k, m = 0, *to = (int *)malloc((size_t)(p->n + 1) * sizeof(int));
    for (k = 0; to && k < p->n; k++) if (p->from[k] >= 0 && in_list(*l, *n, p->from[k])) to[m++] = k;
    free(*l);
    *l = to; *n = m;
}

/* 1.1: the ticked items outside the pages were removed by the cleaning just now: they are done, not lost */
void pii_drop_applied(void)
{
    int i, k = 0;
    for (i = 0; i < pp.nh; i++) {
        if (pp.h[i].checked && (pp.h[i].loc != MK_LOC_PAGE || pp.h[i].page < 0 || pp.h[i].nq == 0)) { rhit_free(&pp.h[i]); continue; }
        if (k != i) pp.h[k] = pp.h[i];
        k++;
    }
    pp.nh = k;
    index_rebuild();
    cn.valid = 0;
    refresh();
}

void pii_doc_loading(void)
{
    const RPark *park = red_parked();
    if (pp.scanning && pp.prog) pp.prog->abort = 1;
    pp.scanning = pp.again = 0;
    ++pp.serial;
    if (park) {                                             /* 1.1: the same document comes back: the list stays, as one that was made before a change, and is searched again when the document is there */
        ocr_drop();
        if (park->n > 0) {
            park_hits(&pp.h, &pp.nh, park); park_hits(&pp.past, &pp.npast, park);
            park_pages(&pp.scanned, &pp.n_scanned, park); park_pages(&pp.unrel, &pp.n_unrel, park); park_pages(&pp.picture, &pp.n_picture, park);
            park_pages(&pp.ocr_pages, &pp.n_ocr_pages, park); park_pages(&pp.hard, &pp.n_hard, park);
        }
        pp.list_state = pp.list_contents = -2; pp.list_numbering = -1;
        index_rebuild();
        cn.valid = 0;
        refresh();
        return;
    }
    hits_free(pp.h, pp.nh);
    hits_free(pp.past, pp.npast); pp.past = NULL; pp.npast = 0; pp.fresh = 0;
    free(pp.scanned); free(pp.unrel); free(pp.picture);
    pp.h = NULL; pp.nh = 0; pp.scanned = pp.unrel = pp.picture = NULL; pp.n_scanned = pp.n_unrel = pp.n_picture = 0;
    index_rebuild();                                                                                  /* (no hits: the index is emptied) */
    cn.valid = 0;
    pp.have_scan = 0; pp.nwarn = pp.nstate = 0; pp.cur = -1; pp.scroll = 0; pp.all_sel = 0; pp.propagated_names = 0;
    ocr_drop();
    free(pp.ocr_pages); pp.ocr_pages = NULL; pp.n_ocr_pages = 0; free(pp.hard); pp.hard = NULL; pp.n_hard = 0; pp.ocr_tried = pp.ocr_none = 0;      /* WP-2.5: what was read belongs to the document as it was */
    pp.status[0] = 0;
    pp.rev++;
    if (pp.visible) pii_show(0);
    rebuild_rows();
}

/* ------------------------------------------------------------------ the self-test's hands and the state file */

int pii_row_point(int row, int *x, int *y)
{
    if (!pp.visible || row < 0 || row >= pp.nrows) return 0;
    layout_ensure();
    ensure_visible(row);
    update_bar();
    *x = S(36) + (pp.rows[row].kind == PR_HIT && is_child(&pp.h[pp.rows[row].idx]) ? S(16) : 0);        // the middle of the row's check box
    *y = pp.list.top + pp.rows[row].y - pp.scroll + pp.rows[row].h / 2;
    return 1;
}

int pii_button_point(const char *which, int *x, int *y)
{
    int c = !strcmp(which, "find") ? C_FIND : !strcmp(which, "apply") ? C_APPLY : !strcmp(which, "area") ? C_AREA : !strcmp(which, "ocr") ? C_OCR : !strcmp(which, "plus") ? C_PLUS : !strcmp(which, "close") ? C_CLOSE :
            !strcmp(which, "t_name") ? C_T_NAME : !strcmp(which, "t_rrn") ? C_T_RRN : !strcmp(which, "t_phone") ? C_T_PHONE : !strcmp(which, "rrn6") ? C_RRN6 :
            !strcmp(which, "rrn7") ? C_RRN7 : !strcmp(which, "rrnf") ? C_RRNF : !strcmp(which, "rep") ? C_REP : -1;
    if (c < 0 || !pp.visible) return 0;
    layout_ensure();
    *x = (pp.c[c].left + pp.c[c].right) / 2; *y = (pp.c[c].top + pp.c[c].bottom) / 2;
    if (c == C_T_NAME || c == C_T_RRN || c == C_T_PHONE || c == C_RRN6 || c == C_RRN7 || c == C_RRNF || c == C_REP) *x = pp.c[c].left + S(6);
    return pp.c[c].right > pp.c[c].left;
}

int pii_key_test(const char *what, int arg)
{
    if (!strcmp(what, "name_focus")) { HWND e = arg ? pp.e_latin : pp.e_name; app_set_focus(e); SendMessageW(e, EM_SETSEL, 0, -1); return 1; }          /* as Tab does: the text is selected, so typing replaces a pre-filled spelling */
    if (!strcmp(what, "list_focus")) { app_set_focus(pp.hwnd); return 1; }
    if (!strcmp(what, "collapse")) { if (arg >= 0 && arg < G__COUNT) { pp.collapsed[arg] = 0; refresh(); } return 1; }
    return 0;
}

void pii_dump(mk_json_out *j)
{
    int i, g, nm, shown = 0;
    char *u;
    const RMark *mk = red_marks(&nm);
    static const char *const gk[G__COUNT] = {"rrn", "phone", "name", "maybe", "other", "nonpage", "manual"};
    mk_json_begin_object(j);
    mk_json_kbool(j, "visible", pp.visible);
    mk_json_kbool(j, "scanning", pp.scanning);
    mk_json_kbool(j, "have_scan", pp.have_scan);
    mk_json_kstr(j, "status", pp.status);
    mk_json_kint(j, "width", pii_width());
    mk_json_kint(j, "hits", pp.nh);
    mk_json_kint(j, "selected", pii_selected());
    mk_json_kbool(j, "list_old", pii_list_old());                                      /* 1.1 */
    mk_json_kint(j, "lost", pii_lost());
    mk_json_kint(j, "remembered", pp.npast);
    mk_json_key(j, "handlers");                                                       /* WP-4.9 (R21): the panel's own handler times on the UI thread, and the work a paint does */
    mk_json_begin_object(j);
    mk_json_kint(j, "n", hp.n); mk_json_knum(j, "worst_ms", hp.worst_ms); mk_json_kint(j, "worst_msg", (long long)hp.worst_msg);
    mk_json_knum(j, "paint_worst_ms", hp.paint_ms); mk_json_knum(j, "click_worst_ms", hp.click_ms); mk_json_knum(j, "key_worst_ms", hp.key_ms); mk_json_knum(j, "answer_worst_ms", hp.app_ms);
    mk_json_kint(j, "paints", hp.paints); mk_json_kint(j, "layouts_in_paint", hp.layouts_in_paint); mk_json_kint(j, "stale_layouts", hp.stale_layouts); mk_json_kint(j, "recounts_in_paint", hp.counts_in_paint);
    mk_json_end_object(j);
    mk_json_kint(j, "propagated_names", pp.propagated_names);
    mk_json_knum(j, "scan_ms", pp.scan_ms);
    mk_json_kbool(j, "apply_enabled", red_en_apply());
    mk_json_kint(j, "cursor_row", pp.cur);
    mk_json_kint(j, "list_top", pp.list.top); mk_json_kint(j, "list_bottom", pp.list.bottom); mk_json_kint(j, "total_h", pp.total_h); mk_json_kint(j, "client_h", pp.ch); mk_json_kint(j, "client_w", pp.cw);
    mk_json_kbool(j, "all_selected", pp.all_sel);
    mk_json_kint(j, "scroll", pp.scroll);
    mk_json_kint(j, "rrn_mask", pp.rrn_mask); mk_json_kint(j, "list_mask", pp.list_mask);
    mk_json_kbool(j, "representative", pp.rep);
    mk_json_kbool(j, "type_name", pp.t_name); mk_json_kbool(j, "type_rrn", pp.t_rrn); mk_json_kbool(j, "type_phone", pp.t_phone);
    mk_json_kbool(j, "has_focus", app_focus_hwnd() == pp.hwnd);
    mk_json_kstr(j, "focus_edit", app_focus_hwnd() == pp.e_name ? "name" : app_focus_hwnd() == pp.e_latin ? "latin" : "");
    mk_json_kint(j, "name_count", pp.nnames);
    {                                                                                                    /* 1.1: where the names stand: how many of them can be seen whole, the rows, and whether one leaves the panel */
        int k, whole = 0, out = 0;
        for (k = 0; k < pp.nnames; k++) { RECT r = chip_rect(k); whole += r.top >= pp.chips.top && r.bottom <= pp.chips.bottom; out += r.left < 0 || r.right > pp.cw; }
        mk_json_kint(j, "names_seen", whole); mk_json_kint(j, "names_outside", out); mk_json_kint(j, "names_height", pp.chips_h); mk_json_kint(j, "names_top", pp.chips.top);
    }
    mk_json_key(j, "names");
    mk_json_begin_array(j);
    for (i = 0; i < pp.nnames; i++) { mk_json_begin_object(j); mk_json_kstr(j, "name", pp.names[i].name); mk_json_kstr(j, "latin", pp.names[i].latin); mk_json_end_object(j); }
    mk_json_end_array(j);
    mk_json_key(j, "scanned_pages");
    mk_json_begin_array(j);
    for (i = 0; i < pp.n_scanned; i++) mk_json_int(j, pp.scanned[i] + 1);
    mk_json_end_array(j);
    mk_json_key(j, "ocr_pages");
    mk_json_begin_array(j);
    for (i = 0; i < pp.n_ocr_pages; i++) mk_json_int(j, pp.ocr_pages[i] + 1);
    mk_json_end_array(j);
    mk_json_key(j, "picture_pages");                                                  /* WP-2.7 (C50) */
    mk_json_begin_array(j);
    for (i = 0; i < pp.n_picture; i++) mk_json_int(j, pp.picture[i] + 1);
    mk_json_end_array(j);
    { wchar_t nb[80] = L"", lb[80] = L""; char *un, *ul;                               /* WP-2.7 (C31): what the two boxes hold */
      if (pp.e_name) GetWindowTextW(pp.e_name, nb, 80);
      if (pp.e_latin) GetWindowTextW(pp.e_latin, lb, 80);
      un = app_w_to_utf8(nb); ul = app_w_to_utf8(lb);
      mk_json_kstr(j, "name_box", un ? un : ""); mk_json_kstr(j, "latin_box", ul ? ul : ""); mk_json_kbool(j, "latin_typed", g_latin_user);
      free(un); free(ul); }
    { static const struct { int c; const char *name; } bt[4] = {{C_FIND, "find"}, {C_AREA, "area"}, {C_OCR, "ocr"}, {C_APPLY, "apply"}};            /* WP-2.9c (C82): does the text of each text button fit its rectangle? The find button is
                                                                                                                                                    * measured with the text it has now and each of the three it can have, so the answer does not depend on the state it is in. */
      HDC dc = pp.hwnd && pp.visible ? GetDC(pp.hwnd) : NULL;
      int bad = 0;
      if (dc) layout();
      HGDIOBJ old = dc ? SelectObject(dc, frame_font()) : NULL;
      mk_json_key(j, "buttons");
      mk_json_begin_array(j);
      for (i = 0; dc && i < 4; i++) {
          const RECT *r = &pp.c[bt[i].c];
          int have = r->right - r->left, need = 0, k;
          const wchar_t *tx[4];
          int nt = 1;
          if (have <= 0) continue;                                          /* no room: the button is left out (a very narrow panel) */
          tx[0] = btn_text(bt[i].c);                                        /* what is painted now ... */
          if (bt[i].c == C_FIND) { tx[1] = rs(R_FIND); tx[2] = rs(R_RESCAN); tx[3] = rs(R_SCANNING_BTN); nt = 4; }
          if (bt[i].c == C_OCR) { tx[1] = rs(R_OCR); tx[2] = rs(R_OCR_STOP); nt = 3; }       /* ... and, for the find button, each of the three texts it can have */
          for (k = 0; k < nt; k++) { int w = text_w(dc, tx[k], (int)wcslen(tx[k])) + S(8); if (w > need) need = w; }
          if (need > have) bad++;
          u = app_w_to_utf8(btn_text(bt[i].c));
          mk_json_begin_object(j);
          mk_json_kstr(j, "id", bt[i].name); mk_json_kstr(j, "text", u ? u : ""); mk_json_kint(j, "need", need); mk_json_kint(j, "have", have);
          mk_json_end_object(j);
          free(u);
      }
      mk_json_end_array(j);
      mk_json_kint(j, "buttons_clipped", bad);
      if (dc) { SelectObject(dc, old); ReleaseDC(pp.hwnd, dc); } }
    { HDC dc = pp.hwnd && pp.visible ? GetDC(pp.hwnd) : NULL;                                         /* WP-2.9c (C83): every location label that is not "p. N" fits the column that is drawn for it */
      HGDIOBJ old = dc ? SelectObject(dc, frame_font()) : NULL;
      int bad = 0, k, labels = 0;
      for (k = 0; dc && k < pp.nh; k++) {
          wchar_t b[200];
          if (pp.h[k].loc == MK_LOC_PAGE) continue;
          row_label(&pp.h[k], b, 200);
          labels++;
          if (text_w(dc, b, (int)wcslen(b)) > pp.where_w) bad++;
      }
      mk_json_kint(j, "where_w", pp.where_w); mk_json_kint(j, "where_labels", labels); mk_json_kint(j, "where_clipped", bad);
      if (dc) { SelectObject(dc, old); ReleaseDC(pp.hwnd, dc); } }
    mk_json_kbool(j, "ocr_busy", pp.ocr_busy);
    mk_json_kbool(j, "ocr_enabled", ocr_enabled());
    mk_json_key(j, "ocr");                                                            /* 1.1: the reading that runs, or the last one */
    mk_json_begin_object(j);
    mk_json_kint(j, "total", pp.ocr_in.total); mk_json_kint(j, "seen", pp.ocr_in.seen); mk_json_kint(j, "to_read", pp.ocr_in.to_read); mk_json_kint(j, "read", pp.ocr_in.read);
    mk_json_kint(j, "failed", pp.ocr_in.failed); mk_json_kint(j, "unsure", pp.ocr_in.unsure); mk_json_kbool(j, "stopped", pp.ocr_in.stopped); mk_json_kbool(j, "changed", pp.ocr_in.changed);
    mk_json_end_object(j);
    mk_json_key(j, "hard_pages");
    mk_json_begin_array(j);
    for (i = 0; i < pp.n_hard; i++) mk_json_int(j, pp.hard[i] + 1);
    mk_json_end_array(j);
    mk_json_key(j, "unreliable_pages");
    mk_json_begin_array(j);
    for (i = 0; i < pp.n_unrel; i++) mk_json_int(j, pp.unrel[i] + 1);
    mk_json_end_array(j);
    mk_json_key(j, "warnings");
    mk_json_begin_array(j);
    for (i = 0; i < pp.nwarn; i++) { u = app_w_to_utf8(pp.warn[i].text); mk_json_begin_object(j); mk_json_kstr(j, "code", pp.warn[i].code); mk_json_kstr(j, "text", u ? u : ""); mk_json_kint(j, "page", pp.warn[i].page); mk_json_end_object(j); free(u); }
    mk_json_end_array(j);
    mk_json_key(j, "groups");
    mk_json_begin_array(j);
    for (g = 0; g < G__COUNT; g++) {
        int sel, n = group_counts(g, &sel);
        wchar_t cnt[80];
        count_text(cnt, 80, n, sel);
        u = app_w_to_utf8(cnt);
        mk_json_begin_object(j);
        mk_json_kstr(j, "key", gk[g]);
        mk_json_kint(j, "total", n); mk_json_kint(j, "selected", sel);
        mk_json_kbool(j, "collapsed", pp.collapsed[g]);
        mk_json_kstr(j, "count_text", u ? u : "");
        mk_json_end_object(j);
        free(u);
    }
    mk_json_end_array(j);
    mk_json_key(j, "rows");
    mk_json_begin_array(j);
    for (i = 0; i < pp.nrows && shown < 400; i++, shown++) {
        const PRow *pr = &pp.rows[i];
        mk_json_begin_object(j);
        mk_json_kstr(j, "kind", pr->kind == PR_GROUP ? "group" : pr->kind == PR_CHIPS ? "chips" : pr->kind == PR_HIT ? "hit" : pr->kind == PR_MARK ? "mark" : "warn");
        mk_json_kint(j, "y", pr->y);
        if (pr->g >= 0) mk_json_kstr(j, "group", gk[pr->g]);
        if (pr->kind == PR_WARN) { u = app_w_to_utf8(pp.warn[pr->idx].text); mk_json_kstr(j, "code", pp.warn[pr->idx].code); mk_json_kstr(j, "text", u ? u : ""); mk_json_kint(j, "page", pp.warn[pr->idx].page); free(u); }
        if (pr->kind == PR_GROUP) { int sel, n = group_counts(pr->g, &sel); mk_json_kint(j, "total", n); mk_json_kint(j, "selected", sel); }
        if (pr->kind == PR_HIT) {
            const RHit *h = &pp.h[pr->idx];
            mk_json_kint(j, "id", h->id); mk_json_kint(j, "from", h->from);
            mk_json_kstr(j, "type", mk_pii_type_name((mk_pii_type)h->type));
            mk_json_kstr(j, "subtype", mk_pii_subtype_name((mk_pii_type)h->type, h->subtype));
            mk_json_kint(j, "page", h->page + 1);
            mk_json_kstr(j, "text", h->text ? h->text : "");
            mk_json_kstr(j, "norm", h->norm ? h->norm : "");
            mk_json_kstr(j, "where", h->where ? h->where : "");
            mk_json_kstr(j, "confidence", mk_pii_conf_name((mk_conf)h->conf));
            mk_json_kbool(j, "checked", h->checked);
            mk_json_kbool(j, "child", is_child(h));
            mk_json_kint(j, "nq", h->nq); mk_json_kint(j, "nm", h->nm);
            if (h->loc == MK_LOC_PAGE && h->nq > 0) {                                  /* what is drawn on the page (the mask when there is one), in page points: a test compares it with PyMuPDF's own boxes */
                float x0, y0, x1, y1;
                rd_hit_box(h, &x0, &y0, &x1, &y1);
                mk_json_key(j, "box");
                mk_json_begin_array(j); mk_json_num(j, x0); mk_json_num(j, y0); mk_json_num(j, x1); mk_json_num(j, y1); mk_json_end_array(j);
            }
            if (h->ctx) mk_json_kstr(j, "context", h->ctx);
            { const wchar_t *b = badge_of(h); if (b) { u = app_w_to_utf8(b); mk_json_kstr(j, "badge", u ? u : ""); free(u); } }
        }
        if (pr->kind == PR_MARK && pr->idx < nm) { mk_json_kint(j, "mark", mk[pr->idx].id); mk_json_kbool(j, "checked", mk[pr->idx].checked); mk_json_kbool(j, "raster", mk[pr->idx].raster); mk_json_kint(j, "page", mk[pr->idx].page + 1); }
        mk_json_end_object(j);
    }
    mk_json_end_array(j);
    mk_json_end_object(j);
}
