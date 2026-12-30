/* redact_ui.c: marks, the apply flow and the commands of the redaction screen (design 5.4, 5.5, 6.2, 6.4, 6.7; WP-1.16).
 *
 * A mark is the person's own: an area dragged with the rectangle tool (Shift+X), the selected text (the mini-bar's 가림, X) or a whole page to become a
 * picture (5.4.6). Marks and the hits of the review panel are UI state only; nothing touches the document until [적용]. A rectangle is snapped to whole
 * glyphs on the doc thread when it is released (mk_redact_snap), and the canvas then shows the snapped shape (5.4.1); the core snaps again when it applies.
 *
 * Apply is: the confirmation of 6.7 (counts per type, the sanitise profile, the new file's name), then ONE job on the doc thread that runs the
 * redaction and the sanitise step inside one journal operation ("redact", one Ctrl+Z), reporting progress through a shared mk_progress, then the save
 * under the new name with the verifier's plan attached (verify_dlg.c, annot_ui.c's save job). The plan is the one mk_redact_apply_ex returns; this file adds
 * the hits the person left unchecked as "kept by choice" (mk_verify_plan_add_kept). A redacted document is never saved over its original unless the person
 * ticks the box in the confirmation; Ctrl+S after an apply goes to the new name (design 4.6). When the verifier refuses the save, the result dialog's
 * "mark all remaining" asks for the places that still hold a confirmed string (a find job), marks them (or the whole page as a picture when it cannot find
 * the string) and applies again on the same, extended plan. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "red_ui.h"
#include "annot_ui.h"
#include "dialogs.h"
#include "history.h"
#include "textedit_ui.h"

#define MAX_MARKS 400

enum { PF_SHARE = 0, PF_FULL, PF_HITS };

typedef struct {
    unsigned doc;
    int      n, nt, profile, dpi;
    mk_mark *m;
    char   **expect;
    mk_np_target *t;
    mk_progress *prog;
    int      san_only, delay;
    struct { int page, n; mk_quad *q; char *where, *norm; } *kept;      /* the hits the person left unchecked: the verifier counts them as kept by choice (5.6) */
    int      nk;
    unsigned second;                                                    /* 1.0.1: the types of the search: V11 looks for them again in the saved file */
    int      numbering;                                                 /* the file's numbering that t[].object belongs to */
    int      contents;                                                  /* 1.1: mk_content_count of the pages that the quads belong to */
} ApplyArg;

typedef struct { unsigned doc; int id, page; mk_rect r; } SnapArg;
typedef struct { unsigned doc; int pages[64], ocr[64], np, nex, nkq; char **ex; int *kpage; mk_quad *kq; } FixArg;
typedef struct { unsigned doc; int page; char text[200]; } LeakArg;
typedef struct { unsigned doc; int contents, n; RMark *m; } MarksArg;      /* 1.1: marks to be read or followed; contents: what the pages were when the window sent them */

static struct {
    RMark   *m;
    int      n, cap, next_id, sel;
    int      tool, drag, drag_page, taken;
    float    d0x, d0y, d1x, d1y;
    int      applying, san_only, redacted_unsaved, apply_ok, apply_fail;
    mk_progress *prog;
    wchar_t  target[1040];
    int      overwrite, report, profile;
    double   apply_ms;
    int      warn_count;
    char     warn_codes[8][40];
    char     last_apply[200];
    int      confirm_counts[8];
    int      snaps, snap_overflow, test_hold_save, test_delay, stop_asked, test_stop_no;
    int      over_asked, test_over_yes;                  /* WP-4.8 (C152): how often the "overwrite the original" question was put (Save As, the organiser), and a script's answer to it */
    char   **expect;                                      /* the strings of the first apply of an unsaved redaction, kept so that "mark all remaining" can look for them again */
    int      nexpect, nkq, *kpage, nread;
    unsigned char *read;                                  /* by page: it was read by text recognition before that apply */
    mk_quad *kq;                                          /* the quads of the hits left unchecked (the page of each in kpage) */
    int      fixes, fix_marks, layer_words;
    mk_quad *dq;                                          /* WP-2.7 (C31): the glyph boxes the rectangle being dragged would take, shown while it is dragged */
    int      dnq, drag_busy, drag_requests, drag_answers;
    float    dr[4];                                       /* the rectangle of the last request, in page points */
    int      state, contents;                             /* 1.1: mk_change_count and mk_content_count as the last answer of the doc thread gave them, -1 before the first */
    int      mark_contents, mark_flight;                  /* 1.1: the pages that the marks were last compared with; checks that are on their way */
    int      want, want_lost, want_again;                 /* 1.1: Apply (1) or the cleaning (2) waits until the list and the marks are those of the document; pii_lost() when it began; how often a test saw it wait */
    int      ticks;                                       /* 1.1: how often the progress was shown (the self-test) */
    int      confirm_rev, marks_rev;                      /* 1.1: pii_rev() and marks_rev when the confirmation was opened: what it counted; goes up when a check changed a mark */
    int      parked;                                      /* 1.1: red_park: 1 = the next document is this one again, 2 = and it has been opened */
    RPark    park;
} rd;
/* C105 (WP-3.2): zero-initialised, so the state is in .bss and not 'in the file'; its non-zero start values are set by redact_ui_init_state(), the first thing mk_app_main_utf8 does. */
void redact_ui_init_state(void) { rd.sel = -1; rd.next_id = 1; rd.state = rd.contents = -1; }

/* ------------------------------------------------------------------ strings and small helpers */

static const wchar_t *const k_ko[R__COUNT] = {
#define X(id, ko, en) [id] = ko,
    RSTR(X)
#undef X
};
static const wchar_t *const k_en[R__COUNT] = {
#define X(id, ko, en) [id] = en,
    RSTR(X)
#undef X
};
const wchar_t *rs(int id) { return id >= 0 && id < R__COUNT ? (ui_is_ko() ? k_ko[id] : k_en[id]) : L""; }

char *rd_dup(const char *s)
{
    size_t n = s ? strlen(s) : 0;
    char *p = (char *)malloc(n + 1);
    if (p) { if (n) memcpy(p, s, n); p[n] = 0; }
    return p;
}

static void quad_of_rect(const float *r, mk_quad *q)
{
    q->ulx = r[0]; q->uly = r[1]; q->urx = r[2]; q->ury = r[1]; q->llx = r[0]; q->lly = r[3]; q->lrx = r[2]; q->lry = r[3];
}

static void mark_bbox(RMark *m)
{
    int k;
    float a, b, c, d;
    if (m->nq <= 0) return;
    m->rect[0] = m->rect[1] = 1e30f; m->rect[2] = m->rect[3] = -1e30f;
    for (k = 0; k < m->nq; k++) { rd_quad_rect(&m->q[k], &a, &b, &c, &d); if (a < m->rect[0]) m->rect[0] = a; if (b < m->rect[1]) m->rect[1] = b; if (c > m->rect[2]) m->rect[2] = c; if (d > m->rect[3]) m->rect[3] = d; }
}

/* ------------------------------------------------------------------ marks */

const RMark *red_marks(int *n) { *n = rd.n; return rd.m; }
int red_mark_selected(void) { return rd.sel; }
int red_mark_count(void) { return pii_selected(); }

/* 1.0.1: the marks go to the doc thread as they are when the person confirms, and the list is emptied when the redaction is done: a mark made in between was never applied and
 * vanished. From the confirmation until the file is written nothing is marked, ticked, changed or saved (frame_doc_busy says so), and the document goes only when the person says so. */
int red_busy(void) { return rd.applying || (rd.redacted_unsaved && annot_saving()); }

int red_confirm_stop(void)
{
    if (!red_busy()) return 1;
    rd.stop_asked++;
    if (st_active()) return rd.test_stop_no ? 0 : 2;
    return MessageBoxW(frame_hwnd(), rs(R_C_STOP), L"Meok", MB_OKCANCEL | MB_ICONWARNING | MB_DEFBUTTON2) == IDOK ? 2 : 0;
}

void red_stop(void)
{
    if (rd.prog) rd.prog->abort = 1;
    if (rd.applying && !st_active() && pii_hwnd()) KillTimer(pii_hwnd(), T_PROG);
    rd.applying = 0;
    rd.prog = NULL;                                       // on_apply frees it with the message
}

static RMark *mark_new(int page)
{
    RMark *m;
    if (rd.n >= MAX_MARKS || frame_doc_busy()) return NULL;
    if (rd.n == rd.cap) {
        int nc = rd.cap ? rd.cap * 2 : 16;
        RMark *nm = (RMark *)realloc(rd.m, (size_t)nc * sizeof *nm);
        if (!nm) return NULL;
        rd.m = nm; rd.cap = nc;
    }
    m = &rd.m[rd.n++];
    memset(m, 0, sizeof *m);
    m->id = rd.next_id++; m->page = page; m->checked = 1;
    return m;
}

static void mark_free(RMark *m) { free(m->q); mk_under_free(m->under); m->q = NULL; m->under = NULL; }

static void marks_clear(void)
{
    int i;
    for (i = 0; i < rd.n; i++) mark_free(&rd.m[i]);
    free(rd.m);
    rd.m = NULL; rd.n = rd.cap = 0; rd.sel = -1;
}

/* ------------------------------------------------------------------ 1.1: the marks follow the document
 * A mark is stored as a place, and Apply removes what is in that place. When the pages change, the text that the mark was made for may be somewhere else, so every mark carries that text (mk_under.c, read by a
 * job right after the mark is made), and after every change of the pages a job looks for it: the mark stays, moves with its text, or, when the text is gone or cannot be told from another one with the same words,
 * loses its tick; the panel, the status bar and the confirmation say so. A lost mark keeps its place and its text and is looked for again after the next change (Ctrl+Z). Marks on no text (a signature, a stamp)
 * and whole pages keep their place. Only the doc thread reads pages; it answers with the marks as RM_MARKS. */

static int marks_job(mk_session *s, void *arg)
{
    MarksArg *a = (MarksArg *)arg;
    RMsg *m = (RMsg *)calloc(1, sizeof *m);
    int i, k, page = -1, now = s ? mk_content_count(s) : 0;
    mk_textpage *t = NULL;
    if (s && m && a->doc == dt_job_doc()) for (i = 0; i < a->n; i++) {
        RMark *r = &a->m[i];
        mk_quad rq, *to = NULL;
        const mk_quad *q = r->from_sel && r->nq > 0 ? r->q : &rq;
        int nq = r->from_sel && r->nq > 0 ? r->nq : 1, nto = 0, res = -1;
        quad_of_rect(r->rect, &rq);
        if (r->page != page) {                                                       /* they come sorted by page */
            mk_text_free(t);
            t = NULL; page = r->page;
            if (dt_job_reads() && mk_text_page(s, page, MK_TEXT_NO_ALT, &t) != MK_OK) t = NULL;
        }
        if (!r->under) {
            if (now != a->contents) res = MK_UNDER_LOST;                             /* the page changed before anybody had read what the mark was made for */
            else if (t && (r->under = mk_under_read(t, q, nq))) res = MK_UNDER_SAME;
        } else if (t) {
            mk_rect b0, b1;
            int had = mk_under_box(r->under, &b0);
            res = mk_under_follow(t, r->under, q, nq, &to, &nto);
            if (res == MK_UNDER_MOVED && !r->from_sel && had && mk_under_box(r->under, &b1)) {       /* a drawn rectangle keeps its margins around the text, and its other marks: what the engine takes is made anew */
                mk_quad *sn;
                int cap = 256, n = 0;
                mk_rect pb;
                r->rect[0] += b1.x0 - b0.x0; r->rect[1] += b1.y0 - b0.y0; r->rect[2] += b1.x1 - b0.x1; r->rect[3] += b1.y1 - b0.y1;
                if (mk_page_box(s, page, &pb) == MK_OK) { float w = pb.x1 - pb.x0, h = pb.y1 - pb.y0; if (r->rect[0] < 0) r->rect[0] = 0; if (r->rect[1] < 0) r->rect[1] = 0; if (r->rect[2] > w) r->rect[2] = w; if (r->rect[3] > h) r->rect[3] = h; }
                free(to); to = NULL; nto = 0;
                for (sn = NULL; cap <= 65536; cap *= 4) {
                    mk_quad *more = (mk_quad *)realloc(sn, (size_t)cap * sizeof *sn);
                    mk_rect rr = {r->rect[0], r->rect[1], r->rect[2], r->rect[3]};
                    if (!more) break;
                    sn = more;
                    if (mk_redact_snap(s, page, rr, sn, cap, &n) == MK_OK) { if (n > 1) { to = (mk_quad *)malloc((size_t)(n - 1) * sizeof *to); if (to) { memcpy(to, sn + 1, (size_t)(n - 1) * sizeof *to); nto = n - 1; } } break; }
                }
                free(sn);
                quad_of_rect(r->rect, &rq);
                { mk_quad *none = NULL; int nn = 0; if (mk_under_follow(t, r->under, &rq, 1, &none, &nn) != MK_UNDER_SAME) res = MK_UNDER_LOST; free(none); }
            }
            if (res == MK_UNDER_MOVED && to) { free(r->q); r->q = to; r->nq = nto; to = NULL; if (r->from_sel) mark_bbox(r); }
        }
        free(to);
        r->lost = res;
    }
    mk_text_free(t);
    if (m) {
        m->kind = RM_MARKS; m->doc = a->doc; m->ok = s != NULL; m->contents = now;
        m->fm = a->m; m->nfm = a->n; a->m = NULL; a->n = 0;
    }
    for (k = 0; k < a->n; k++) mark_free(&a->m[k]);
    free(a->m); free(a);
    if (m && !dt_post_to(pii_hwnd(), WM_MK_RED, m)) { for (k = 0; k < m->nfm; k++) mark_free(&m->fm[k]); free(m->fm); free(m); }
    return 0;
}

static int by_page(const void *x, const void *y) { const RMark *a = (const RMark *)x, *b = (const RMark *)y; return a->page != b->page ? a->page - b->page : a->id - b->id; }

static int marks_old(void)                                    /* some mark was compared with other pages than the ones that are there */
{
    int i;
    if (rd.mark_contents == rd.contents) return 0;
    for (i = 0; i < rd.n; i++) if (!rd.m[i].raster) return 1;
    rd.mark_contents = rd.contents;
    return 0;
}

/* Sends every mark that has not been read, and all of them after a change of the pages. */
static void marks_check(void)
{
    MarksArg *a;
    int i, old = marks_old(), oom = 0;
    if (!rd.n || canvas_state() != 2) return;
    a = (MarksArg *)calloc(1, sizeof *a);
    if (!a || !(a->m = (RMark *)calloc((size_t)rd.n, sizeof *a->m))) { free(a); return; }
    a->doc = frame_doc(); a->contents = rd.contents;
    for (i = 0; i < rd.n && !oom; i++) {
        const RMark *m = &rd.m[i];
        RMark *c = &a->m[a->n];
        if (m->raster || (!old && m->under)) continue;
        *c = *m;
        c->q = NULL; c->under = NULL;
        if (m->nq > 0) { if (!(c->q = (mk_quad *)malloc((size_t)m->nq * sizeof *c->q))) { oom = 1; break; } memcpy(c->q, m->q, (size_t)m->nq * sizeof *c->q); }
        if (m->under && !(c->under = mk_under_copy(m->under))) oom = 1;
        a->n++;
    }
    if (!a->n || oom) { for (i = 0; i < a->n; i++) mark_free(&a->m[i]); free(a->m); free(a); return; }
    qsort(a->m, (size_t)a->n, sizeof *a->m, by_page);
    rd.mark_flight++;
    dt_job_read(marks_job, a);
}

static void on_marks(RMsg *m)
{
    int i, k, lost = pii_lost(), changed = 0;
    if (m->doc == frame_doc()) {
        if (rd.mark_flight > 0) rd.mark_flight--;
        for (i = 0; i < m->nfm; i++) {
            RMark *f = &m->fm[i], *r = NULL;
            for (k = 0; k < rd.n && !r; k++) if (rd.m[k].id == f->id) r = &rd.m[k];
            if (!r) continue;                                                         /* it was removed meanwhile */
            if (f->lost == MK_UNDER_LOST || (f->lost < 0 && m->contents != rd.mark_contents)) {       /* gone, or nobody can say */
                if (!r->lost) { r->lost = 1; r->was = r->checked; r->checked = 0; changed = 1; }
                continue;
            }
            if (f->lost < 0) continue;
            mk_under_free(r->under); r->under = f->under; f->under = NULL;
            if (f->lost == MK_UNDER_MOVED) { free(r->q); r->q = f->q; r->nq = f->nq; f->q = NULL; memcpy(r->rect, f->rect, sizeof r->rect); changed = 1; }
            if (r->lost) { r->lost = 0; r->checked = r->was; changed = 1; }           /* its text is back */
        }
        if (m->ok) rd.mark_contents = m->contents;
        if (changed) { rd.marks_rev++; pii_changed(); }
        if (pii_lost() > lost) { wchar_t t[300]; _snwprintf(t, 299, rs(R_N_LOST), pii_lost()); t[299] = 0; frame_notice(t); }
        if (!rd.mark_flight && marks_old()) marks_check();
    }
    for (i = 0; i < m->nfm; i++) mark_free(&m->fm[i]);
    free(m->fm);
    free(m);
    red_settled();
}

int red_state(void) { return rd.state; }
int red_contents(void) { return rd.contents; }

void red_doc_state(int before, int state, int contents, int saved)
{
    int moved = contents != rd.contents;
    if (saved) pii_saved(before, state);
    rd.state = state; rd.contents = contents;
    if (moved && !rd.applying) { if (!rd.mark_flight && marks_old()) marks_check(); pii_catch_up(0); canvas_invalidate(); }
    red_settled();
}

/* The next step of whatever is missing before the list and the marks are those of the document; 1 while an answer is on its way, which calls red_settled(). */
static int catching_up(void)
{
    int wait = annot_pending() || te_pending();                                       /* a change may be on its way: its answer says what is to be done */
    if (wait) return 1;
    if (!rd.mark_flight && marks_old()) marks_check();
    wait = rd.mark_flight > 0 || marks_old();
    return pii_catch_up(1) || wait;
}

static void want_apply(int sanitise_only)
{
    rd.want = sanitise_only ? 2 : 1;
    rd.want_lost = pii_lost(); rd.want_again++;
    pii_fresh(1);
    frame_notice(rs(R_N_AGAIN));
}

void red_want_off(void) { rd.want = 0; }

static void confirm_open(int sanitise_only);

void red_settled(void)
{
    int w = rd.want;
    if (!w) return;
    if (canvas_state() != 2 || rd.applying || vd_open()) { rd.want = 0; return; }
    if (catching_up() || !rd.want) return;
    rd.want = 0;
    if (pii_lost() > rd.want_lost || pii_fresh(0) > 0) { pii_show(1); frame_notice(rs(R_N_CHANGED)); return; }      /* what the person decided was about another list */
    confirm_open(w == 2);
}

void red_park_done(void)
{
    rd.parked = 0;
    free(rd.park.from); free(rd.park.turn); free(rd.park.w); free(rd.park.h);
    memset(&rd.park, 0, sizeof rd.park);
}

const RPark *red_parked(void) { return rd.parked ? &rd.park : NULL; }

void red_park(const RPark *p)
{
    red_park_done();
    rd.parked = 1;
    if (p) rd.park = *p;                                                              /* the arrays are taken over */
}

static void park_marks(void)                                                          /* the marks with the pages as they are now, like the items (park_hits in pii_panel.c) */
{
    const RPark *p = &rd.park;
    RMark *was = rd.m, *to;
    int i, k, n = rd.n, m = 0, most = 0;
    if (p->n <= 0) return;
    for (i = 0; i < n; i++) for (k = 0; k < p->n; k++) most += p->from[k] == was[i].page;
    to = (RMark *)calloc((size_t)most + 1, sizeof *to);
    for (i = 0; i < n; i++) {
        for (k = 0; to && k < p->n; k++) if (p->from[k] == was[i].page) {
            RMark *c = &to[m++];
            mk_quad r;
            *c = was[i];
            c->page = k; c->id = rd.next_id++;
            c->under = mk_under_copy(was[i].under); c->q = NULL;
            if (c->nq > 0 && (c->q = (mk_quad *)malloc((size_t)c->nq * sizeof *c->q))) memcpy(c->q, was[i].q, (size_t)c->nq * sizeof *c->q); else c->nq = 0;
            quad_of_rect(c->rect, &r);
            pii_turn_quads(&r, 1, p->turn[k], p->w[k], p->h[k]);
            pii_turn_quads(c->q, c->nq, p->turn[k], p->w[k], p->h[k]);
            if (!c->raster) rd_quad_rect(&r, &c->rect[0], &c->rect[1], &c->rect[2], &c->rect[3]);
        }
        mark_free(&was[i]);
    }
    free(was);
    rd.m = to; rd.n = m; rd.cap = to ? most + 1 : 0; rd.sel = -1;
}

void red_mark_told(int i) { if (i >= 0 && i < rd.n && rd.m[i].lost) rd.m[i].lost = 2; }

/* A tick by hand: the person looks at the page as it is now, so a mark that was lost is one for what lies there. */
void red_mark_set_checked(int i, int on)
{
    if (i < 0 || i >= rd.n || frame_doc_busy()) return;
    rd.m[i].checked = on != 0;
    if (rd.m[i].lost) { rd.m[i].lost = rd.m[i].was = 0; mk_under_free(rd.m[i].under); rd.m[i].under = NULL; marks_check(); pii_changed(); }
}

void red_mark_remove(int i)
{
    if (i < 0 || i >= rd.n || frame_doc_busy()) return;
    mark_free(&rd.m[i]);
    memmove(&rd.m[i], &rd.m[i + 1], (size_t)(rd.n - i - 1) * sizeof rd.m[0]);
    rd.n--;
    if (rd.sel == i) rd.sel = -1; else if (rd.sel > i) rd.sel--;
    frame_notice(rs(R_N_UNMARKED));
    pii_changed();
}

void red_mark_select(int i, int navigate)
{
    if (i < 0 || i >= rd.n) return;
    rd.sel = i;
    pii_select_mark(i);
    if (navigate) {
        const RMark *m = &rd.m[i];
        nav_jump(m->page + 1);
        if (!m->raster) canvas_reveal(m->page, m->rect[0], m->rect[1], m->rect[2], m->rect[3]);
    }
    canvas_invalidate();
}

int red_en_delete(void) { return canvas_state() == 2 && rd.sel >= 0; }
int red_delete_mark(void) { if (rd.sel < 0) return 0; red_mark_remove(rd.sel); return 1; }

int red_page_marked(int page0)
{
    int i, n;
    const RHit *h = pii_hits(&n);
    for (i = 0; i < rd.n; i++) if (rd.m[i].page == page0 && rd.m[i].checked) return 1;
    for (i = 0; i < n; i++) if (h[i].checked && h[i].loc == MK_LOC_PAGE && h[i].page == page0) return 1;
    return 0;
}

void red_raster_page(int page0)
{
    int i;
    RMark *m;
    if (canvas_state() != 2 || page0 < 0 || page0 >= canvas_pages()) return;
    for (i = 0; i < rd.n; i++) if (rd.m[i].raster && rd.m[i].page == page0) { wchar_t t[160]; _snwprintf(t, 160, rs(R_N_RASTER_OFF), page0 + 1); red_mark_remove(i); frame_notice(t); return; }
    m = mark_new(page0);
    if (!m) return;
    m->raster = 1;
    {
        wchar_t t[200];
        _snwprintf(t, 200, rs(R_N_RASTER), page0 + 1);
        pii_show(1);
        pii_changed();
        frame_notice(t);
    }
    canvas_invalidate();
}

/* the selection mini-bar's 가림 (and X): the selected text becomes a mark */
static void mark_selection(void)
{
    int page0, n;
    const mk_quad *q;
    RMark *m;
    if (!sel_quads(&page0, &q, &n) || n <= 0) { frame_notice(rs(R_N_NOSEL)); return; }
    m = mark_new(page0);
    if (!m) return;
    m->q = (mk_quad *)malloc((size_t)n * sizeof(mk_quad));
    if (!m->q) { rd.n--; return; }
    memcpy(m->q, q, (size_t)n * sizeof(mk_quad));
    m->nq = n; m->snapped = 1; m->from_sel = 1;
    mark_bbox(m);
    marks_check();
    sel_clear();
    pii_show(1);
    pii_changed();
    frame_notice(rs(R_N_MARKED));
}

/* ------------------------------------------------------------------ the rectangle tool and the snap job */

static int snap_job(mk_session *s, void *arg)
{
    SnapArg *a = (SnapArg *)arg;
    RMsg *m = (RMsg *)calloc(1, sizeof *m);
    mk_quad out[256];
    int n = 0;
    if (!m) { free(a); return 0; }
    m->kind = RM_SNAP; m->doc = a->doc; m->id = a->id;
    if (s && !dt_job_reads()) s = NULL;                               /* 1.0.3: a page that takes for ever: the mark stays as it was drawn */
    if (s && a->doc == dt_job_doc() && mk_redact_snap(s, a->page, a->r, out, 256, &n) == MK_OK && n > 1) {
        m->q = (mk_quad *)malloc((size_t)(n - 1) * sizeof(mk_quad));
        if (m->q) { memcpy(m->q, out + 1, (size_t)(n - 1) * sizeof(mk_quad)); m->nq = n - 1; }
        m->ok = 1;
    } else if (s && a->doc == dt_job_doc()) m->ok = n >= 1;
    free(a);
    if (!dt_post_to(pii_hwnd(), WM_MK_RED, m)) { free(m->q); free(m); }
    return 0;
}

static void drag_request(void);

static void on_snap(RMsg *m)
{
    int i;
    if (m->id == -1) {                                                       /* the glyph boxes of the rectangle that is being dragged (C31): shown at once, the next one asked for when the pointer moved */
        rd.drag_busy = 0;
        if (m->doc == frame_doc() && rd.drag) {
            free(rd.dq);
            rd.dq = m->q; rd.dnq = m->nq; m->q = NULL;
            rd.drag_answers++;
            canvas_invalidate();
            drag_request();
        }
        free(m->q);
        free(m);
        return;
    }
    if (m->doc == frame_doc()) {
        for (i = 0; i < rd.n; i++) if (rd.m[i].id == m->id) {
            if (m->q && m->nq > 0) { free(rd.m[i].q); rd.m[i].q = m->q; rd.m[i].nq = m->nq; m->q = NULL; }
            rd.m[i].snapped = 1;
            rd.snaps++;
            break;
        }
        canvas_invalidate();
        pii_changed();
    }
    free(m->q);
    free(m);
}

/* While the rectangle is dragged the doc thread snaps it to whole glyphs, one request at a time and only when the pointer has moved by 3 device pixels since the last one, so the boxes that
 * the mark will really take are on the page before the button is released (design 5.4.1). The answer is RM_SNAP with id -1. */
static void drag_request(void)
{
    SnapArg *a;
    float x0 = rd.d0x < rd.d1x ? rd.d0x : rd.d1x, x1 = rd.d0x < rd.d1x ? rd.d1x : rd.d0x, y0 = rd.d0y < rd.d1y ? rd.d0y : rd.d1y, y1 = rd.d0y < rd.d1y ? rd.d1y : rd.d0y, pw = 0, ph = 0, sc = canvas_scale();
    if (!rd.drag || rd.drag_busy) return;
    if (canvas_page_size(rd.drag_page, &pw, &ph)) { if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0; if (x1 > pw) x1 = pw; if (y1 > ph) y1 = ph; }
    if ((x1 - x0) * sc < 4 || (y1 - y0) * sc < 4) return;
    if (rd.drag_requests > 0 && fabsf(x0 - rd.dr[0]) * sc < 3 && fabsf(y0 - rd.dr[1]) * sc < 3 && fabsf(x1 - rd.dr[2]) * sc < 3 && fabsf(y1 - rd.dr[3]) * sc < 3) return;
    a = (SnapArg *)calloc(1, sizeof *a);
    if (!a) return;
    a->doc = frame_doc(); a->id = -1; a->page = rd.drag_page; a->r.x0 = x0; a->r.y0 = y0; a->r.x1 = x1; a->r.y1 = y1;
    rd.dr[0] = x0; rd.dr[1] = y0; rd.dr[2] = x1; rd.dr[3] = y1;
    rd.drag_busy = 1; rd.drag_requests++;
    dt_job_read(snap_job, a);
}

static void add_area(int page0, float x0, float y0, float x1, float y1)
{
    RMark *m;
    SnapArg *a;
    float pw = 0, ph = 0, t;
    if (x0 > x1) { t = x0; x0 = x1; x1 = t; }
    if (y0 > y1) { t = y0; y0 = y1; y1 = t; }
    if (canvas_page_size(page0, &pw, &ph)) { if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0; if (x1 > pw) x1 = pw; if (y1 > ph) y1 = ph; }
    if ((x1 - x0) * canvas_scale() < 4 || (y1 - y0) * canvas_scale() < 4) return;
    m = mark_new(page0);
    if (!m) return;
    m->rect[0] = x0; m->rect[1] = y0; m->rect[2] = x1; m->rect[3] = y1;
    a = (SnapArg *)calloc(1, sizeof *a);
    if (a) { a->doc = frame_doc(); a->id = m->id; a->page = page0; a->r.x0 = x0; a->r.y0 = y0; a->r.x1 = x1; a->r.y1 = y1; dt_job_read(snap_job, a); }
    marks_check();
    rd.sel = rd.n - 1;
    pii_show(1);
    pii_changed();
    pii_select_mark(rd.sel);
}

static int mark_hit(int page0, float x, float y)
{
    int i, k;
    for (i = rd.n - 1; i >= 0; i--) {
        const RMark *m = &rd.m[i];
        if (m->page != page0 || m->raster) continue;
        if (x >= m->rect[0] - 2 && x <= m->rect[2] + 2 && y >= m->rect[1] - 2 && y <= m->rect[3] + 2) return i;
        for (k = 0; k < m->nq; k++) { float a, b, c, d; rd_quad_rect(&m->q[k], &a, &b, &c, &d); if (x >= a && x <= c && y >= b && y <= d) return i; }
    }
    return -1;
}

int red_mouse(UINT msg, WPARAM wp, LPARAM lp)
{
    int x = (short)LOWORD(lp), y = (short)HIWORD(lp), pg = 0, inside;
    float xp = 0, yp = 0;
    (void)wp;
    if (canvas_state() != 2) return 0;
    switch (msg) {
    case WM_LBUTTONDOWN:
        inside = canvas_client_to_page(x, y, &pg, &xp, &yp);
        rd.taken = 0;
        if (rd.tool) {
            if (!inside || frame_doc_busy()) { rd.taken = 1; return 1; }
            rd.drag = 1; rd.drag_page = pg; rd.d0x = rd.d1x = xp; rd.d0y = rd.d1y = yp; rd.taken = 1;
            free(rd.dq); rd.dq = NULL; rd.dnq = 0; rd.drag_requests = rd.drag_answers = 0;
            if (!st_active()) SetCapture(canvas_hwnd());
            return 1;
        }
        /* 1.1: a click that is meant for a tool (editing text, a note, a box) goes to the tool; it cleared the tick of the item under it, which was then not redacted. Without the panel nothing
         * shows what a click does to a tick, so the items take none; a mark can still be selected. */
        if (inside && !te_active() && !annot_tool_busy()) {
            int h = pii_visible() ? pii_hit_at(pg, xp, yp) : -1, nh, mk;
            if (h >= 0) { const RHit *hh = pii_hits(&nh); pii_set_checked(h, !hh[h].checked); pii_select_hit(h, 0); pii_changed(); rd.taken = 1; return 1; }
            mk = mark_hit(pg, xp, yp);
            if (mk >= 0) { red_mark_select(mk, 0); rd.taken = 1; return 1; }
        }
        return 0;
    case WM_MOUSEMOVE:
        if (rd.drag) {
            int ox, oy;
            float sc = canvas_scale();
            if (canvas_page_origin(rd.drag_page, &ox, &oy) && sc > 0) { rd.d1x = (float)(x - ox) / sc; rd.d1y = (float)(y - oy) / sc; }
            drag_request();
            canvas_invalidate();
            return 1;
        }
        return 0;
    case WM_LBUTTONUP:
        if (rd.drag) {
            rd.drag = 0;
            free(rd.dq); rd.dq = NULL; rd.dnq = 0;
            if (!st_active() && GetCapture() == canvas_hwnd()) ReleaseCapture();
            add_area(rd.drag_page, rd.d0x, rd.d0y, rd.d1x, rd.d1y);                   // the tool stays armed until Esc, so several areas can be drawn
            canvas_invalidate();
            return 1;
        }
        if (rd.taken) { rd.taken = 0; return 1; }
        return 0;
    case WM_CAPTURECHANGED: rd.drag = 0; return 0;
    default: return 0;
    }
}

HCURSOR red_cursor(void) { return rd.tool ? LoadCursorW(NULL, IDC_CROSS) : NULL; }

int red_esc(void)
{
    if (rd.want) { rd.want = 0; if (pii_scanning()) pii_scan_cancel(); return 1; }                /* 1.1 */
    if (pii_scanning() && !pii_quiet()) { pii_scan_cancel(); return 1; }                          /* 1.1: a search that nobody asked for is not what Esc is meant for */
    if (rd.applying && rd.prog) { rd.prog->abort = 1; return 1; }
    if (vd_open()) { vd_close(); return 1; }
    if (rd.drag) { rd.drag = 0; free(rd.dq); rd.dq = NULL; rd.dnq = 0; if (!st_active() && GetCapture() == canvas_hwnd()) ReleaseCapture(); canvas_invalidate(); return 1; }
    if (rd.tool) { rd.tool = 0; frame_notice(rs(R_N_AREA_OFF)); return 1; }
    if (rd.sel >= 0) { rd.sel = -1; canvas_invalidate(); return 1; }
    if (pii_ocr_busy()) { pii_ocr_stop(); return 1; }                                  /* last: it runs for a while, and the person may be drawing marks meanwhile */
    return 0;
}

/* ------------------------------------------------------------------ painting */

void red_paint_page(HDC dc, int page0, int px, int py, float scale)
{
    int i, k;
    pii_paint_page(dc, page0, px, py, scale);
    for (i = 0; i < rd.n; i++) {
        const RMark *m = &rd.m[i];
        int sel = i == rd.sel;
        if (m->page != page0) continue;
        if (m->raster) {
            float pw = 0, ph = 0;
            if (canvas_page_size(page0, &pw, &ph) && m->checked) {
                mk_quad q;
                float r[4] = {0, 0, pw, ph};
                RECT t = {px, py, px + (int)(pw * scale), py + (int)(ph * scale)};
                quad_of_rect(r, &q);
                ov_quad(dc, &q, px, py, scale, RGB(0xFF, 0x50, 0x50), 45);
                SetBkMode(dc, TRANSPARENT);
                SetTextColor(dc, RGB(0x90, 0x10, 0x10));
                SelectObject(dc, frame_font());
                DrawTextW(dc, rs(R_M_RASTER_NOTE), -1, &t, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            }
            continue;
        }
        {
            int nq = m->snapped && m->nq > 0 ? m->nq : 1;
            for (k = 0; k < nq; k++) {
                mk_quad q;
                RECT r;
                float x0, y0, x1, y1;
                if (m->snapped && m->nq > 0) q = m->q[k]; else quad_of_rect(m->rect, &q);
                rd_quad_rect(&q, &x0, &y0, &x1, &y1);
                r.left = px + (int)floorf(x0 * scale); r.top = py + (int)floorf(y0 * scale); r.right = px + (int)ceilf(x1 * scale); r.bottom = py + (int)ceilf(y1 * scale);
                if (m->checked) {
                    HBRUSH b = CreateSolidBrush(sel ? RGB(0x2A, 0x6F, 0xDB) : RGB(0xD0, 0x20, 0x20));
                    RECT t = r;
                    ov_quad(dc, &q, px, py, scale, RGB(0xFF, 0x50, 0x50), 80);
                    FrameRect(dc, &t, b); InflateRect(&t, -1, -1); FrameRect(dc, &t, b);
                    DeleteObject(b);
                } else {
                    HPEN pen = CreatePen(PS_DASH, 1, RGB(0x70, 0x70, 0x70)), old = (HPEN)SelectObject(dc, pen);
                    HGDIOBJ ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
                    Rectangle(dc, r.left, r.top, r.right, r.bottom);
                    SelectObject(dc, ob); SelectObject(dc, old); DeleteObject(pen);
                }
            }
            if (m->snapped && m->nq > 0 && !m->from_sel) {            /* the person's rectangle itself, thin, over its snapped glyphs */
                RECT r = {px + (int)floorf(m->rect[0] * scale), py + (int)floorf(m->rect[1] * scale), px + (int)ceilf(m->rect[2] * scale), py + (int)ceilf(m->rect[3] * scale)};
                HPEN pen = CreatePen(PS_DOT, 1, RGB(0xD0, 0x20, 0x20)), old = (HPEN)SelectObject(dc, pen);
                HGDIOBJ ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
                Rectangle(dc, r.left, r.top, r.right, r.bottom);
                SelectObject(dc, ob); SelectObject(dc, old); DeleteObject(pen);
            }
        }
    }
    if (rd.drag && rd.drag_page == page0 && rd.dq && rd.dnq > 0) {                    /* C31: the glyph boxes the rectangle snaps to, while it is dragged */
        for (k = 0; k < rd.dnq; k++) ov_quad(dc, &rd.dq[k], px, py, scale, RGB(0xFF, 0x50, 0x50), 70);
    }
    if (rd.drag && rd.drag_page == page0) {
        float x0 = rd.d0x < rd.d1x ? rd.d0x : rd.d1x, x1 = rd.d0x < rd.d1x ? rd.d1x : rd.d0x, y0 = rd.d0y < rd.d1y ? rd.d0y : rd.d1y, y1 = rd.d0y < rd.d1y ? rd.d1y : rd.d0y;
        RECT r = {px + (int)(x0 * scale), py + (int)(y0 * scale), px + (int)(x1 * scale), py + (int)(y1 * scale)};
        HPEN pen = CreatePen(PS_DASH, 1, RGB(0xD0, 0x20, 0x20)), old = (HPEN)SelectObject(dc, pen);
        HGDIOBJ ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
        SetBkMode(dc, TRANSPARENT);
        Rectangle(dc, r.left, r.top, r.right, r.bottom);
        SelectObject(dc, ob); SelectObject(dc, old); DeleteObject(pen);
    }
}

/* ------------------------------------------------------------------ the status bar */

const wchar_t *red_status_text(void)
{
    static wchar_t t[240];
    int n = pii_selected();
    const wchar_t *last = vd_last_word();
    t[0] = 0;
    if (n > 0 && canvas_state() == 2) _snwprintf(t, 240, rs(R_ST_MARKS), n);
    if (last && last[0]) { size_t l = wcslen(t); _snwprintf(t + l, 240 - l, L"%ls%ls", l ? L"  ·  " : L"", last); }
    t[239] = 0;
    return t;
}

/* 1.1: every answer about the document says whether a redaction waits in it: after Ctrl+Z there is none, a save goes back to the document's own name and is not checked against marks that are gone,
 * and Ctrl+Y brings both back. */
void red_pending_is(int on)
{
    if (rd.applying || on == rd.redacted_unsaved) return;
    rd.redacted_unsaved = on;
    if (!on && !vd_open()) vd_reset_result();
}

int red_redacted_unsaved(void) { return rd.redacted_unsaved && canvas_state() == 2; }

/* ------------------------------------------------------------------ apply */

static void apply_free(ApplyArg *a)
{
    int i;
    for (i = 0; i < a->n; i++) { free((void *)a->m[i].quads); free(a->expect[i]); }
    for (i = 0; i < a->nt; i++) { free((void *)a->t[i].where); free((void *)a->t[i].text); free((void *)a->t[i].normalized); }
    for (i = 0; i < a->nk; i++) { free(a->kept[i].q); free(a->kept[i].where); free(a->kept[i].norm); }
    free(a->kept);
    free(a->m); free(a->expect); free(a->t);
    free(a);
}

static int apply_job(mk_session *s, void *arg)
{
    ApplyArg *a = (ApplyArg *)arg;
    RMsg *m = (RMsg *)calloc(1, sizeof *m);
    if (!m) { free(a); return 0; }
    m->kind = RM_APPLY; m->doc = a->doc; m->prog = a->prog;
    if (!s || a->doc != dt_job_doc()) dt_no_doc(m->code, sizeof m->code, m->msg, sizeof m->msg);
    else {
        mk_sanitize_opts san;
        mk_redact_opts ro;
        mk_json_out red, rep, all;
        mk_status st;
        const struct mk_verify_plan *before = red_save_plan();                /* the plan of an earlier apply that is still unsaved: a copy of it is extended, so that its strings are still proved */
        struct mk_verify_plan *kp = mk_verify_plan_copy(before);              /* 1.1: a copy, because Ctrl+Z goes back to the state that the earlier plan speaks of; also for a cleaning, which left the earlier redaction unchecked */
        double t0 = app_ms();
        while (a->delay > 0 && !a->prog->abort) { Sleep(10); a->delay -= 10; }          /* a test makes an apply long enough to cancel */
        mk_json_init(&red); mk_json_init(&rep); mk_json_init(&all);
        mk_sanitize_opts_init(&san, a->profile == PF_FULL ? MK_SAN_FULL : a->profile == PF_HITS ? MK_SAN_HITS : MK_SAN_SHARE);
        san.targets = a->t; san.n_targets = a->nt;
        memset(&ro, 0, sizeof ro);
        ro.raster_dpi = a->dpi; ro.san = &san; ro.san_report = &rep;
        int k;
        if (!kp && !before && (a->nk > 0 || a->second)) kp = mk_verify_plan_new();      /* the kept entries must be in a plan before the sweep runs, which leaves what the person unchecked (WP-2.2) */
        for (k = 0; kp && k < a->nk; k++) mk_verify_plan_add_kept(kp, a->kept[k].page, a->kept[k].q, a->kept[k].n, a->kept[k].where, a->kept[k].norm);
        mk_verify_plan_add_second(kp, a->second);
        for (k = 0; a->numbering != mk_reload_count(s) && k < a->nt; k++) a->t[k].object = 0;       /* the file was saved since the search: the place and the words decide, as before */
        if (a->n > 0) { ro.plan_out = &kp; san.plan = kp; }
        else san.plan = kp;
        if (a->prog->abort) st = MK_E_CANCELLED;
        else if (a->contents != mk_content_count(s)) st = MK_E_ARG;             /* 1.1: the last look: the places are those of other pages (LIST_OLD) */
        else if ((before && !kp) || !red_plan_room()) st = MK_E_INTERNAL;
        else if (a->n > 0) st = mk_redact_apply_ex(s, a->m, a->n, &ro, &red, a->prog);
        else st = mk_sanitize(s, &san, &rep);
        if (st != MK_OK) {
            mk_verify_plan_free(kp);
            err_split(a->prog->abort ? "APPLY_CANCELLED: cancelled" : a->contents != mk_content_count(s) ? "LIST_OLD: the pages changed after the search" : (before && !kp) ? "INTERNAL: out of memory" : mk_last_error(s), m->code, sizeof m->code, m->msg, sizeof m->msg);
            if (!strcmp(m->code, "CANCELLED")) snprintf(m->code, sizeof m->code, "APPLY_CANCELLED");
        } else {
            m->ok = 1;
            if (a->n == 0 && !before) { mk_verify_plan_free(kp); kp = NULL; }      /* a cleaning without marks has nothing to prove: that save is reported as not verified */
            red_plan_push(kp, mk_json_complete(&rep) ? mk_json_cstr(&rep) : NULL);
            mk_json_begin_object(&all);
            mk_json_key(&all, "red");
            if (a->n > 0 && mk_json_complete(&red)) mk_json_raw(&all, mk_json_cstr(&red)); else mk_json_null(&all);
            mk_json_key(&all, "san");
            if (mk_json_complete(&rep)) mk_json_raw(&all, mk_json_cstr(&rep)); else mk_json_null(&all);
            mk_json_end_object(&all);
            m->json = rd_dup(mk_json_cstr(&all));
        }
        m->state = mk_change_count(s); m->contents = mk_content_count(s);
        m->ms = app_ms() - t0;
        mk_json_free(&red); mk_json_free(&rep); mk_json_free(&all);
    }
    apply_free(a);
    if (!dt_post_to(pii_hwnd(), WM_MK_RED, m)) { free(m->json); if (m->prog) free(m->prog); free(m); }
    return 0;
}

static void expect_of(const RHit *h, int rrn_mask, char *out, size_t cap)        /* what the verifier looks for: of a resident registration number whose front stays, the back half, else the whole value */
{
    const char *v = h->norm ? h->norm : (h->text ? h->text : "");
    size_t n = strlen(v), take = n;
    if (h->type == MK_PII_RRN && h->subtype != MK_RRN_SUB_MASKED) take = rrn_mask == MK_RRN_FULL ? n : 7;
    if (take > n) take = n;
    snprintf(out, cap, "%s", v + (n - take));
}

static void keep_free(void)
{
    int i;
    for (i = 0; i < rd.nexpect; i++) free(rd.expect[i]);
    free(rd.expect); free(rd.kpage); free(rd.kq); free(rd.read);
    rd.expect = NULL; rd.kpage = NULL; rd.kq = NULL; rd.read = NULL; rd.nexpect = rd.nkq = rd.nread = 0;
}

static char *need_dup(const char *t, int *oom) { char *d = t ? rd_dup(t) : NULL; if (t && !d) *oom = 1; return d; }

static int build_and_submit(void)                                   // 0: nothing is marked; -1: memory ran out and nothing was started (1.0.3: a mark was left out without a word)
{
    int nh, i, nm = 0, nt = 0, nu = 0, n = 0, rrn_mask, rep, first = !rd.redacted_unsaved, oom = 0;
    const RHit *h = pii_hits(&nh);
    ApplyArg *a = (ApplyArg *)calloc(1, sizeof *a);
    pii_options(&rrn_mask, &rep);
    if (!a) return 0;
    for (i = 0; i < nh; i++) {
        int on_page = h[i].loc == MK_LOC_PAGE && h[i].page >= 0 && h[i].nq > 0;
        if (rd.san_only && on_page) continue;                        // the sanitise command leaves the pages alone
        if (h[i].checked) { if (on_page) nm++; else nt++; }
        else nu++;
    }
    if (!rd.san_only) for (i = 0; i < rd.n; i++) if (rd.m[i].checked) nm++;
    a->m = (mk_mark *)calloc((size_t)(nm > 0 ? nm : 1), sizeof *a->m);
    a->expect = (char **)calloc((size_t)(nm > 0 ? nm : 1), sizeof(char *));
    a->t = (mk_np_target *)calloc((size_t)(nt > 0 ? nt : 1), sizeof *a->t);
    a->kept = calloc((size_t)(nu > 0 ? nu : 1), sizeof *a->kept);
    if (!a->m || !a->expect || !a->t || !a->kept) { free(a->m); free(a->expect); free(a->t); free(a->kept); free(a); return 0; }
    if (first) {                                                     // a new redaction: what the fix needs is this one's strings and kept places
        keep_free();
        rd.nread = canvas_pages();
        rd.read = rd.nread > 0 ? (unsigned char *)calloc((size_t)rd.nread, 1) : NULL;
        if (!rd.read) rd.nread = 0;
        for (i = 0; i < rd.nread; i++) rd.read[i] = (unsigned char)pii_page_ocr(i);
    }
    for (i = 0; i < nh; i++) {
        if (rd.san_only && h[i].loc == MK_LOC_PAGE && h[i].page >= 0 && h[i].nq > 0) continue;
        if (!h[i].checked) {                                          // left on purpose: the verifier counts it and does not fail on it
            int pg = h[i].loc == MK_LOC_PAGE && h[i].page >= 0 && h[i].nq > 0 ? h[i].page : -1;
            if (pg >= 0 || h[i].loc != MK_LOC_PAGE) {
                int k = a->nk++;
                a->kept[k].page = pg;
                if (pg >= 0) { a->kept[k].n = h[i].nq; a->kept[k].q = (mk_quad *)malloc((size_t)h[i].nq * sizeof(mk_quad)); if (a->kept[k].q) memcpy(a->kept[k].q, h[i].q, (size_t)h[i].nq * sizeof(mk_quad)); else a->nk--; }
                if (a->nk > k) {
                    a->kept[k].where = rd_dup(pg >= 0 ? "page" : (h[i].where ? h[i].where : ""));
                    a->kept[k].norm = rd_dup(h[i].norm && h[i].norm[0] ? h[i].norm : (h[i].text ? h[i].text : ""));
                    if (pg >= 0 && first) {
                        mk_quad *nq = (mk_quad *)realloc(rd.kq, (size_t)(rd.nkq + h[i].nq) * sizeof(mk_quad));
                        int *np = (int *)realloc(rd.kpage, (size_t)(rd.nkq + h[i].nq) * sizeof(int)), k2;
                        if (nq) rd.kq = nq;
                        if (np) rd.kpage = np;
                        if (nq && np) { for (k2 = 0; k2 < h[i].nq; k2++) { rd.kq[rd.nkq] = h[i].q[k2]; rd.kpage[rd.nkq] = pg; rd.nkq++; } }
                    }
                }
            }
            continue;
        }
        if (h[i].loc == MK_LOC_PAGE && h[i].page >= 0 && h[i].nq > 0) {
            int cnt = h[i].nm > 0 ? h[i].nm : h[i].nq;
            const mk_quad *src = h[i].nm > 0 ? h[i].m : h[i].q;
            mk_quad *q = (mk_quad *)malloc((size_t)cnt * sizeof *q);
            char ex[64];
            if (!q) { oom = 1; break; }
            memcpy(q, src, (size_t)cnt * sizeof *q);
            expect_of(&h[i], rrn_mask, ex, sizeof ex);
            a->expect[n] = need_dup(ex, &oom);
            a->m[n].page = h[i].page; a->m[n].n_quads = cnt; a->m[n].quads = q; a->m[n].source_hit = h[i].id; a->m[n].vector_mode = MK_VEC_COVERED;
            a->m[n].expect_gone = a->expect[n];
            if (first && ex[0]) {
                int k, dup = 0;
                for (k = 0; k < rd.nexpect; k++) if (!strcmp(rd.expect[k], ex)) dup = 1;
                if (!dup) { char **ne = (char **)realloc(rd.expect, (size_t)(rd.nexpect + 1) * sizeof(char *)); if (ne) { rd.expect = ne; rd.expect[rd.nexpect++] = rd_dup(ex); } }
            }
            n++;
        } else {
            mk_np_target *t = &a->t[a->nt++];
            t->location = h[i].loc; t->page = h[i].page; t->where = need_dup(h[i].where, &oom); t->text = need_dup(h[i].text, &oom); t->normalized = need_dup(h[i].norm, &oom); t->object = h[i].object;
        }
    }
    for (i = 0; i < rd.n && !rd.san_only && !oom; i++) {
        const RMark *m = &rd.m[i];
        if (!m->checked) continue;
        a->m[n].page = m->page; a->m[n].source_hit = -1; a->m[n].vector_mode = MK_VEC_COVERED;
        if (m->raster) a->m[n].rasterise = 1;
        else if (m->from_sel && m->nq > 0) {
            mk_quad *q = (mk_quad *)malloc((size_t)m->nq * sizeof *q);
            if (!q) { oom = 1; break; }
            memcpy(q, m->q, (size_t)m->nq * sizeof *q);
            a->m[n].n_quads = m->nq; a->m[n].quads = q;
        } else {
            mk_quad *q = (mk_quad *)malloc(sizeof *q);
            if (!q) { oom = 1; break; }
            quad_of_rect(m->rect, q);
            a->m[n].n_quads = 1; a->m[n].quads = q;
        }
        n++;
    }
    a->n = n;
    a->doc = frame_doc();
    a->profile = rd.profile;
    a->second = pii_searched(&a->numbering);
    a->contents = rd.contents;
    a->dpi = settings_num("RasterDpi");
    a->prog = (mk_progress *)calloc(1, sizeof *a->prog);
    if (oom || !a->prog) { free(a->prog); apply_free(a); frame_notice(err_text("INTERNAL")); return -1; }
    a->delay = rd.test_delay;
    rd.prog = a->prog;
    rd.applying = 1;
    rd.apply_ok = rd.apply_fail = 0;
    if (!st_active()) SetTimer(pii_hwnd(), T_PROG, 120, NULL);
    frame_notice(rs(R_N_APPLYING_SHORT));
    dt_job(apply_job, a);
    return 1;
}

/* Was the page read when this redaction began? After it the list of the panel is empty, and a repair ("mark all remaining") starts from there. */
static int page_was_read(int page0) { return pii_page_ocr(page0) || (page0 >= 0 && page0 < rd.nread && rd.read[page0]); }

/* The warnings of the pages, one sentence for each code however many pages it names (1.1: a scan of a hundred pages filled the list with its first eight). */
typedef struct { const char *code; int *page0, n; } PageWarn;

static void page_warn(PageWarn *g, int cap, const char *code, int page0)
{
    int i, k, *np;
    if (!strcmp(code, "SCANNED_PAGE") && page_was_read(page0)) code = "SCANNED_PAGE_OCR";        // C59: a scan that was read by text recognition is not told to be marked by hand
    for (i = 0; i < cap && g[i].code && strcmp(g[i].code, code); i++) { }
    if (i == cap) return;
    g[i].code = code;
    for (k = 0; k < g[i].n; k++) if (g[i].page0[k] == page0) return;
    if (!(np = (int *)realloc(g[i].page0, (size_t)(g[i].n + 1) * sizeof(int)))) return;
    g[i].page0 = np;
    np[g[i].n++] = page0;
}

static void result_warning(const char *code, const wchar_t *subject)
{
    wchar_t t[400];
    char *u = app_w_to_utf8(subject);
    err_show(code, "", u ? u : "", ERR_STATUS);
    free(u);
    _snwprintf(t, 399, err_text(code), subject); t[399] = 0;
    vd_note_warning(0, t);
    if (rd.warn_count < 8) snprintf(rd.warn_codes[rd.warn_count++], 40, "%s", code);
}

static void warn_summary(const char *json)
{
    mk_jv *root;
    PageWarn g[8] = { { 0 } };
    const mk_jv *red, *san, *w;
    size_t i;
    int not_found = 0;
    rd.warn_count = 0;
    rd.layer_words = 0;
    if (!json || !(root = mk_json_parse(json, strlen(json), NULL, 0))) return;
    red = mk_jv_get(root, "red"); san = mk_jv_get(root, "san");
    w = red ? mk_jv_get(red, "warnings") : NULL;
    for (i = 0; w && i < mk_jv_size(w); i++) {
        const mk_jv *e = mk_jv_at(w, i), *c = mk_jv_get(e, "code"), *pg = mk_jv_get(e, "page"), *pgs = mk_jv_get(e, "pages");
        const char *code = c ? mk_jv_str(c) : NULL;
        size_t k;
        if (!code || !err_text(code)) continue;                                                // a code the table has no sentence for is not shown as an error
        if (pg) page_warn(g, 8, code, (int)mk_jv_num(pg) - 1);
        else if (pgs && mk_jv_size(pgs) > 0) for (k = 0; k < mk_jv_size(pgs); k++) page_warn(g, 8, code, (int)mk_jv_num(mk_jv_at(pgs, k)) - 1);
        else result_warning(code, L"");
    }
    for (i = 0; i < 8; i++) if (g[i].code) {
        wchar_t list[120];
        pii_page_ranges(g[i].page0, g[i].n, list, 120);
        if (g[i].n > 0) result_warning(g[i].code, list);
        free(g[i].page0);
    }
    if (red && mk_jv_get(red, "invisible_words") && (int)mk_jv_num(mk_jv_get(red, "invisible_words")) > 0) {          // C53: words of a hidden text layer that a marked area touched were removed whole
        wchar_t t[300];
        _snwprintf(t, 300, rs(R_C_PICNOTE), (int)mk_jv_num(mk_jv_get(red, "invisible_words")));
        vd_note_warning(0, t);
        rd.layer_words = (int)mk_jv_num(mk_jv_get(red, "invisible_words"));
    }
    if (san) {
        const mk_jv *tg = mk_jv_get(san, "targets"), *nf = tg ? mk_jv_get(tg, "not_found") : NULL;
        not_found = nf ? (int)mk_jv_num(nf) : 0;
    }
    if (not_found > 0) {
        char subj[24];
        wchar_t t[400], *su;
        snprintf(subj, sizeof subj, "%d", not_found);
        err_show("NONPAGE_NOT_APPLIED", "", subj, ERR_STATUS);
        su = app_utf8_to_w(subj);
        _snwprintf(t, 400, err_text("NONPAGE_NOT_APPLIED"), su ? su : L"");
        vd_note_warning(0, t);
        free(su);
        if (rd.warn_count < 8) snprintf(rd.warn_codes[rd.warn_count++], 40, "NONPAGE_NOT_APPLIED");
    }
    mk_jv_free(root);
}

static void on_apply(RMsg *m)
{
    wchar_t *tgt = NULL;
    if (m->prog == rd.prog) red_stop();                   // 1.0.1: one that was given up has been taken out already
    free(m->prog);
    if (m->doc != frame_doc()) { free(m->json); free(m); return; }
    if (!m->ok) {
        rd.apply_fail++;
        snprintf(rd.last_apply, sizeof rd.last_apply, "failed: %s", m->code);
        if (!strcmp(m->code, "LIST_OLD")) {                                    /* 1.1: nothing was touched: the list is made again, and Apply starts over */
            want_apply(rd.san_only);
            red_doc_state(rd.state, m->state, m->contents, 0);
            free(m->json); free(m);
            return;
        }
        err_show(m->code, m->msg, NULL, ERR_STATUS);
        free(m->json); free(m);
        return;
    }
    rd.apply_ok++;
    rd.apply_ms = m->ms;
    snprintf(rd.last_apply, sizeof rd.last_apply, "ok");
    vd_reset_result();
    warn_summary(m->json);
    rd.redacted_unsaved = 1;
    if (rd.san_only) pii_drop_applied();                  // 1.1: a cleaning leaves the pages alone, so what the person has reviewed on them stays (it was thrown away)
    else {
        marks_clear();
        pii_doc_loading();                                // the hits belong to the file as it was; the list is empty now
    }
    annot_sync(-1, -1, 1);                                // the journal now has the "redact" step: Ctrl+Z undoes it until the save
    frame_notice(rs(R_N_APPLIED));
    tgt = _wcsdup(rd.target);
    if (tgt && !rd.test_hold_save) annot_save_to(tgt, rd.overwrite, 0);    // the verifier's plan is attached by annot_ui.c's save job (red_save_plan)
    free(tgt);
    free(m->json);
    free(m);
}

/* ------------------------------------------------------------------ "mark all remaining": what the verifier named, found again and marked */

static int fix_job(mk_session *s, void *arg)
{
    FixArg *a = (FixArg *)arg;
    RMsg *m = (RMsg *)calloc(1, sizeof *m);
    int pi, ei, k, cap = 0;
    if (!m) goto done;
    m->kind = RM_FIX; m->doc = a->doc;
    if (s && a->doc == dt_job_doc()) {
        int scans[64], ns = 0;
        for (pi = 0; pi < a->np; pi++) if (a->ocr[pi]) scans[ns++] = a->pages[pi] - 1;
        if (ns > 1) {                                                          // several pictures are read at a time; the loop below then finds them read
            mk_ocr_batch *b = mk_ocr_batch_new(s, scans, ns, NULL, NULL, NULL);
            int r;
            while (b && (r = mk_ocr_batch_step(s, b, NULL)) != MK_OCR_DONE) if (r == MK_OCR_WAIT) mk_ocr_batch_wait(b, 100);
            mk_ocr_batch_free(b);
        }
        for (pi = 0; pi < a->np; pi++) {
            int found = 0, page0 = a->pages[pi] - 1;
            if (a->ocr[pi]) mk_ocr_page(s, page0, NULL, NULL);               // C54: after the redaction there is no text index of a picture: the module reads it again, and the find below reads what it says (a recognised page is searched through its OCR index)
            for (ei = 0; ei < a->nex; ei++) {
                mk_hit *hits = NULL;
                int nh = 0;
                if (mk_text_find_page(s, page0, a->ex[ei], MK_FIND_NO_ALT | MK_FIND_LOOSE, &hits, &nh) == MK_OK) {      // the verifier's rule: a telephone number is looked for by its digits and stands on the page with its hyphens
                    for (k = 0; k < nh; k++) {
                        int j, kept = 0;
                        float cx, cy, x0, y0, x1, y1;
                        if (hits[k].page != page0 || hits[k].n_quads < 1) continue;
                        rd_quad_rect(&hits[k].quads[0], &x0, &y0, &x1, &y1);
                        cx = (x0 + x1) / 2; cy = (y0 + y1) / 2;
                        for (j = 0; j < a->nkq; j++) {
                            float kx0, ky0, kx1, ky1;
                            if (a->kpage[j] != page0) continue;
                            rd_quad_rect(&a->kq[j], &kx0, &ky0, &kx1, &ky1);
                            if (cx >= kx0 && cx <= kx1 && cy >= ky0 && cy <= ky1) { kept = 1; break; }       // the person left this one on purpose
                        }
                        if (kept) continue;
                        if (m->nfm == cap) { RMark *nf = (RMark *)realloc(m->fm, (size_t)(cap = cap ? cap * 2 : 8) * sizeof *nf); if (!nf) break; m->fm = nf; }
                        memset(&m->fm[m->nfm], 0, sizeof m->fm[0]);
                        m->fm[m->nfm].page = page0;
                        m->fm[m->nfm].nq = hits[k].n_quads;
                        m->fm[m->nfm].q = (mk_quad *)malloc((size_t)hits[k].n_quads * sizeof(mk_quad));
                        if (!m->fm[m->nfm].q) break;
                        memcpy(m->fm[m->nfm].q, hits[k].quads, (size_t)hits[k].n_quads * sizeof(mk_quad));
                        m->nfm++; found++;
                    }
                }
                mk_text_hits_free(hits, nh);
                free(hits);
            }
            if (!found) {                                                      // nothing to mark by text (a pattern, a picture, glyphs without a map): the whole page becomes a picture (5.4.6)
                if (m->nfm == cap) { RMark *nf = (RMark *)realloc(m->fm, (size_t)(cap = cap ? cap * 2 : 8) * sizeof *nf); if (nf) m->fm = nf; }
                if (m->nfm < cap) { memset(&m->fm[m->nfm], 0, sizeof m->fm[0]); m->fm[m->nfm].page = page0; m->fm[m->nfm].raster = 1; m->nfm++; }
            }
        }
        m->ok = 1;
    }
    if (!dt_post_to(pii_hwnd(), WM_MK_RED, m)) { for (k = 0; k < m->nfm; k++) free(m->fm[k].q); free(m->fm); free(m); }
done:
    for (k = 0; k < a->nex; k++) free(a->ex[k]);
    free(a->ex); free(a->kpage); free(a->kq); free(a);
    return 0;
}

void red_fix_pages(const int *pages1, const int *ocr, int n)
{
    FixArg *a = (FixArg *)calloc(1, sizeof *a);
    int i;
    if (!a) return;
    a->doc = frame_doc();
    for (i = 0; i < n && i < 64; i++) { a->ocr[a->np] = ocr ? ocr[i] : 0; a->pages[a->np++] = pages1[i]; }
    a->ex = (char **)calloc((size_t)(rd.nexpect > 0 ? rd.nexpect : 1), sizeof(char *));
    for (i = 0; a->ex && i < rd.nexpect; i++) a->ex[a->nex++] = rd_dup(rd.expect[i]);
    if (rd.nkq > 0) {
        a->kq = (mk_quad *)malloc((size_t)rd.nkq * sizeof(mk_quad));
        a->kpage = (int *)malloc((size_t)rd.nkq * sizeof(int));
        if (a->kq && a->kpage) { memcpy(a->kq, rd.kq, (size_t)rd.nkq * sizeof(mk_quad)); memcpy(a->kpage, rd.kpage, (size_t)rd.nkq * sizeof(int)); a->nkq = rd.nkq; }
    }
    rd.fixes++;
    dt_job(fix_job, a);
}

static void on_fix(RMsg *m)
{
    int i;
    if (m->doc == frame_doc() && m->ok && !frame_doc_busy()) {
        wchar_t t[160];
        for (i = 0; i < m->nfm; i++) {
            RMark *k = mark_new(m->fm[i].page);
            if (!k) break;
            if (m->fm[i].raster) k->raster = 1;
            else { k->q = m->fm[i].q; k->nq = m->fm[i].nq; m->fm[i].q = NULL; k->snapped = 1; k->from_sel = 1; mark_bbox(k); }
            rd.fix_marks++;
        }
        _snwprintf(t, 160, rs(R_V_MARKED_N), m->nfm);
        frame_notice(t);
        marks_check();
        pii_changed();
        if (m->nfm > 0 && !rd.applying) red_reapply();                         // the same apply again, with the marks that were just made
    }
    for (i = 0; i < m->nfm; i++) free(m->fm[i].q);
    free(m->fm);
    free(m);
}

void red_on_msg(RMsg *m)
{
    dt_result_handled();
    switch (m->kind) {
    case RM_SCAN: pii_on_scan(m); break;
    case RM_APPLY: on_apply(m); break;
    case RM_SNAP: on_snap(m); break;
    case RM_FIX: on_fix(m); break;
    case RM_MARKS: on_marks(m); break;
    case RM_SAVE:
        if (m->ok) { rd.redacted_unsaved = 0; keep_free(); }
        vd_on_save(m);
        break;
    case RM_BACKUPS: vd_on_backups(m); break;
    default: free(m); break;
    }
}

void red_confirm_done(const wchar_t *target, int profile, int report, int overwrite)
{
    wchar_t *dir = _wcsdup(frame_path()), *sl;
    sl = dir ? wcsrchr(dir, L'\\') : NULL;
    if (sl) *sl = 0;
    if (overwrite) _snwprintf(rd.target, 1040, L"%ls", frame_path());
    else _snwprintf(rd.target, 1040, L"%ls\\%ls", dir && sl ? dir : L".", target);
    free(dir);
    if (rd.confirm_rev != pii_rev() + rd.marks_rev || catching_up()) { want_apply(rd.san_only); red_settled(); return; }       /* 1.1: the document changed while the question was open: it is asked again */
    rd.overwrite = overwrite; rd.report = report; rd.profile = profile;
    { char *in = app_w_to_utf8(frame_path()); red_report_request(report, in); free(in); }
    if (!build_and_submit()) frame_notice(rs(R_V_NOMARKS));
}

static void free_name(wchar_t *out, size_t n)
{
    wchar_t base[600], *dot, dir[1040], *sl;
    int k;
    _snwprintf(dir, 1040, L"%ls", frame_path());
    sl = wcsrchr(dir, L'\\');
    _snwprintf(base, 600, L"%ls", sl ? sl + 1 : dir);
    dot = wcsrchr(base, L'.');
    if (dot) *dot = 0;
    for (k = 1; k < 100; k++) {
        wchar_t cand[1100];
        if (k == 1) _snwprintf(out, n, L"%ls%ls.pdf", base, rs(R_SFX_REDACTED)); else _snwprintf(out, n, L"%ls%ls(%d).pdf", base, rs(R_SFX_REDACTED), k);       /* WP-2.9c (C83): _가림 or _redacted */
        _snwprintf(cand, 1100, L"%.*ls\\%ls", sl ? (int)(sl - dir) : 1, sl ? dir : L".", out);
        if (GetFileAttributesW(cand) == INVALID_FILE_ATTRIBUTES) break;
    }
}

static void count_checked(int c[8], wchar_t *pages_scan, size_t pn)
{
    int i, n;
    const RHit *h = pii_hits(&n);
    memset(c, 0, 8 * sizeof(int));
    for (i = 0; i < n; i++) {
        if (!h[i].checked) continue;
        if (h[i].loc != MK_LOC_PAGE || h[i].page < 0 || h[i].nq == 0) c[4]++;
        else if (h[i].type == MK_PII_RRN) c[0]++;
        else if (h[i].type == MK_PII_PHONE) c[1]++;
        else if (h[i].type == MK_PII_NAME) c[2]++;
        else c[3]++;
    }
    for (i = 0; i < rd.n; i++) if (rd.m[i].checked) { if (rd.m[i].raster) c[6]++; else c[5]++; }
    pages_scan[0] = 0;
    for (i = 0; i < canvas_pages() && wcslen(pages_scan) + 8 < pn; i++) if (pii_page_is_scan(i)) { wchar_t one[16]; _snwprintf(one, 16, L"%ls%d", pages_scan[0] ? L", " : L"", i + 1); wcscat(pages_scan, one); }
}

/* What the confirmation says about pictures (C59, C50, C53): the scanned pages that nobody has read yet (mark by hand), the scanned pages that text recognition has read (check the
 * marks), the mostly-picture pages that have some real text, whether a checked item or mark lies on any of them (a mask on a picture may cover a little more than the number), and
 * whether an area the person drew lies on a scanned page (the hidden text layer there loses whole words). */
static void picture_lists(wchar_t plain[120], wchar_t ocr[120], wchar_t pic[120], int *touch, int *layer_area)
{
    int i, k, n, np = canvas_pages();
    const RHit *h = pii_hits(&n);
    wchar_t *out[3] = {plain, ocr, pic};
    int *a = (int *)malloc((size_t)(np > 0 ? np : 1) * sizeof *a);
    plain[0] = ocr[0] = pic[0] = 0;
    *touch = *layer_area = 0;
    for (k = 0; a && k < 3; k++) {
        int na = 0;
        for (i = 0; i < np; i++) if ((pii_page_is_scan(i) ? pii_page_ocr(i) ? 1 : 0 : pii_page_picture(i) ? 2 : -1) == k) a[na++] = i;
        pii_page_ranges(a, na, out[k], 120);
    }
    free(a);
    for (i = 0; i < n; i++) if (h[i].checked && h[i].loc == MK_LOC_PAGE && h[i].page >= 0 && (pii_page_is_scan(h[i].page) || pii_page_picture(h[i].page))) *touch = 1;
    for (i = 0; i < rd.n; i++) {
        if (!rd.m[i].checked || rd.san_only) continue;
        if (pii_page_is_scan(rd.m[i].page) || pii_page_picture(rd.m[i].page)) { *touch = 1; if (!rd.m[i].raster && !rd.m[i].from_sel) *layer_area = 1; }
    }
}

void red_apply_open(int sanitise_only)
{
    if (canvas_state() != 2 || rd.applying || vd_open()) return;
    if (pii_scanning() && !pii_quiet()) { frame_notice(rs(R_N_SCANNING_SHORT)); return; }             // the list is about to change (1.0.1)
    if (pii_ocr_busy()) { frame_notice(rs(R_N_OCR_WAIT)); return; }                   // 1.1: more pages are being read; what is on them would stay in the file
    if (catching_up()) { if (!rd.want) want_apply(sanitise_only); return; }           // 1.1: the document changed since the search or the marks: they are brought up to date first (red_settled goes on)
    confirm_open(sanitise_only);
}

static void confirm_open(int sanitise_only)
{
    int c[8], total, k;
    wchar_t list[400] = L"", scanp[120], body[600], warn[900] = L"", name[400], ocrp[120], picp[120], plainp[120];
    int touch = 0, layer = 0;
    static const int ids[7] = {R_U_RRN, R_U_PHONE, R_U_NAME, R_U_OTHER, R_U_NONPAGE, R_U_AREA, R_U_RASTER};
    char pv[16];
    count_checked(c, scanp, 120);
    for (total = 0, k = 0; k < 7; k++) total += c[k];
    if (sanitise_only) { c[0] = c[1] = c[2] = c[3] = c[5] = c[6] = 0; }              // only what lies outside the pages is this command's
    memcpy(rd.confirm_counts, c, sizeof c);
    if (!sanitise_only && total == 0) { err_show("NOTHING_TO_REDACT", "", NULL, ERR_STATUS); return; }
    for (k = 0; k < 7; k++) {
        static const wchar_t *const one_en[7] = {L"%d resident number", L"%d phone number", L"%d name", L"%d other item", L"%d document item", L"%d marked area", L"%d page as an image"};
        int v = c[k];
        if (v > 0) { wchar_t one[80]; _snwprintf(one, 80, !ui_is_ko() && v == 1 ? one_en[k] : rs(ids[k]), v); if (list[0]) wcscat(list, rs(R_C_JOIN)); wcscat(list, one); }
    }
    if (!list[0]) wcscpy(list, rs(R_U_NONE));
    if (sanitise_only) _snwprintf(body, 600, rs(R_C_BODY_SAN), list);
    else _snwprintf(body, 600, rs(R_C_BODY), list, ui_is_ko() ? ui_josa(list, L"을/를") : L"");          /* C30: 5개를, 이름 2개를, 지울 항목 없음을 */
    picture_lists(plainp, ocrp, picp, &touch, &layer);
    if (plainp[0] && !sanitise_only) _snwprintf(warn, 900, rs(R_C_SCANWARN), plainp);
    if (ocrp[0] && !sanitise_only) { wchar_t one[300]; _snwprintf(one, 300, rs(R_C_OCRWARN), ocrp); if (warn[0]) wcscat(warn, L"\n"); wcscat(warn, one); }
    if (picp[0] && !sanitise_only) { wchar_t one[300]; _snwprintf(one, 300, rs(R_C_PICWARN2), picp); if (warn[0]) wcscat(warn, L"\n"); wcscat(warn, one); }
    if (touch && !sanitise_only) { if (warn[0]) wcscat(warn, L"\n"); wcscat(warn, rs(R_C_PICWARN)); }            /* C59: one line, a mask on a picture may cover a little more than the number */
    if (layer && !sanitise_only) { if (warn[0]) wcscat(warn, L"\n"); wcscat(warn, rs(R_C_LAYERWARN)); }          /* C53: the hidden text layer loses whole words */
    if (pii_lost() > 0 && !sanitise_only) {                                                                     /* 1.1 */
        size_t l = wcslen(warn);
        _snwprintf(warn + l, 899 - l, L"%ls", l ? L"\n" : L"");
        l = wcslen(warn);
        _snwprintf(warn + l, 899 - l, rs(R_C_LOST), pii_lost());
        warn[899] = 0;
    }
    (void)scanp;
    rd.confirm_rev = pii_rev() + rd.marks_rev;
    free_name(name, 400);
    settings_value("SanitizeProfile", pv, sizeof pv);
    rd.san_only = sanitise_only;
    vd_confirm(body, warn, name, !strcmp(pv, "full") ? PF_FULL : PF_SHARE, settings_num("WriteRedactionReport"), sanitise_only);
}

void red_reapply(void) { if (!build_and_submit()) frame_notice(rs(R_V_NOMARKS)); }

/* The name a redaction is saved under when nobody chose one: "<name>_가림.pdf" (or _redacted), numbered when taken, beside the document (WP-4.8: Ctrl+S, Save As and the organiser share it). */
void red_new_name_path(wchar_t *full, size_t n)
{
    wchar_t name[400], *dir = _wcsdup(frame_path()), *sl;
    sl = dir ? wcsrchr(dir, L'\\') : NULL;
    if (sl) *sl = 0;
    free_name(name, 400);
    _snwprintf(full, n, L"%ls\\%ls", dir ? dir : L".", name);
    free(dir);
}

void red_save_new_name(void)
{
    wchar_t full[1040];
    red_new_name_path(full, 1040);
    annot_save_to(full, 0, 0);
}

/* WP-4.8 (C152 / R16): the two names are one file: the same path, or the same volume and file index (another case, a short name, a hard link). */
int red_same_file(const wchar_t *a, const wchar_t *b)
{
    HANDLE ha, hb;
    BY_HANDLE_FILE_INFORMATION ia, ib;
    int same = 0;
    if (!a || !b) return 0;
    if (!_wcsicmp(a, b)) return 1;
    ha = CreateFileW(a, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    hb = CreateFileW(b, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (ha != INVALID_HANDLE_VALUE && hb != INVALID_HANDLE_VALUE && GetFileInformationByHandle(ha, &ia) && GetFileInformationByHandle(hb, &ib))
        same = ia.dwVolumeSerialNumber == ib.dwVolumeSerialNumber && ia.nFileIndexHigh == ib.nFileIndexHigh && ia.nFileIndexLow == ib.nFileIndexLow;
    if (ha != INVALID_HANDLE_VALUE) CloseHandle(ha);
    if (hb != INVALID_HANDLE_VALUE) CloseHandle(hb);
    return same;
}

/* WP-4.8 (C152 / R16): the question before a redacted document is written over its original, from Save As and from the organiser as from the confirmation of the apply (design 6.9,
 * "Overwrite after redaction"). 1 = the person said yes. A script answers with `red-over-answer yes|no` (no until it says otherwise). */
int red_confirm_overwrite(HWND owner)
{
    rd.over_asked++;
    if (st_active()) return rd.test_over_yes;
    return MessageBoxW(owner, rs(R_C_OVERWARN), rs(R_C_OVER), MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2) == IDYES;
}

/* ------------------------------------------------------------------ commands and their state */

int red_en_doc(void) { return canvas_state() == 2; }
int red_en_ocr(void) { return canvas_state() == 2 && !rd.applying && !pii_scanning() && !pii_ocr_busy(); }
int red_en_sel(void) { return canvas_state() == 2 && sel_has(); }
int red_en_apply(void) { return canvas_state() == 2 && !rd.applying && (!pii_scanning() || pii_quiet()) && !pii_ocr_busy() && !vd_open() && pii_selected() > 0; }

void red_cmd(int id)
{
    switch (id) {
    case CMD_PII_SCAN: pii_show(1); pii_scan_start(); break;
    case CMD_OCR: if (red_en_ocr()) pii_show(1); pii_ocr_start(); break;
    case CMD_MARK_SEL: mark_selection(); break;
    case CMD_MARK_AREA: rd.tool = 1; pii_show(1); frame_notice(rs(R_N_AREA_ON)); break;
    case CMD_REDACT_APPLY: red_apply_open(0); break;
    case CMD_SANITIZE: red_apply_open(1); break;
    case CMD_RASTER_PAGE: red_raster_page(canvas_page() - 1); break;
    default: break;
    }
}

void pii_tick(void)
{
    if (!pii_scanning() && !rd.applying) { KillTimer(pii_hwnd(), T_PROG); return; }
    rd.ticks++;
    if (pii_scanning()) InvalidateRect(pii_hwnd(), NULL, FALSE);            /* the panel repaints its own progress line */
    if (rd.applying && rd.prog) { wchar_t t[160]; _snwprintf(t, 160, rs(R_N_APPLYING), rd.prog->progress, rd.prog->progress_max); frame_notice(t); }
}

/* ------------------------------------------------------------------ document events */

void red_init(HWND frame, int dpi)
{
    pii_create(frame, dpi);
    vd_init(frame, dpi);
}

void red_doc_loading(void)
{
    red_stop();
    if (rd.parked) { rd.parked = 2; park_marks(); } else marks_clear();
    rd.state = rd.contents = -1; rd.mark_contents = -2; rd.mark_flight = 0; rd.want = 0;
    rd.tool = rd.drag = 0;
    free(rd.dq); rd.dq = NULL; rd.dnq = 0; rd.drag_busy = 0;
    rd.redacted_unsaved = 0;
    keep_free();
    pii_doc_loading();
    vd_doc_loading();                                     // the confirmation goes; the result dialog of a save stays (the save reopens the file)
}

void red_doc_is(const wchar_t *path) { if (!path && (rd.n || pii_have_list())) { red_park_done(); marks_clear(); pii_doc_loading(); } vd_doc_is(path); }      /* 1.1: a list that waited for its document goes when there is none */

/* ------------------------------------------------------------------ the state file and the self-test's script commands */

void red_dump(mk_json_out *j)
{
    int i, k;
    mk_json_begin_object(j);
    mk_json_key(j, "panel");
    pii_dump(j);
    mk_json_kbool(j, "tool_armed", rd.tool);
    mk_json_kbool(j, "dragging", rd.drag);
    mk_json_kbool(j, "applying", rd.applying);
    mk_json_kbool(j, "redacted_unsaved", rd.redacted_unsaved);
    mk_json_kint(j, "over_asked", rd.over_asked);
    mk_json_kbool(j, "busy", red_busy());
    mk_json_kint(j, "stop_asked", rd.stop_asked);
    mk_json_kint(j, "want", rd.want);                                    /* 1.1 */
    mk_json_kint(j, "waited", rd.want_again);
    mk_json_kint(j, "progress_ticks", rd.ticks);
    mk_json_kint(j, "apply_ok", rd.apply_ok);
    mk_json_kint(j, "apply_fail", rd.apply_fail);
    mk_json_kstr(j, "last_apply", rd.last_apply);
    mk_json_knum(j, "apply_ms", rd.apply_ms);
    mk_json_kint(j, "snaps", rd.snaps);
    mk_json_kint(j, "fixes", rd.fixes);
    mk_json_kint(j, "fix_marks", rd.fix_marks);
    mk_json_kint(j, "layer_words", rd.layer_words);
    mk_json_kint(j, "drag_snapped", rd.dnq);
    mk_json_kint(j, "drag_requests", rd.drag_requests);
    mk_json_kint(j, "drag_answers", rd.drag_answers);
    mk_json_kint(j, "kept_quads", rd.nkq);
    mk_json_kint(j, "expect_strings", rd.nexpect);
    mk_json_kint(j, "selected_mark", rd.sel);
    { char *u = app_w_to_utf8(rd.target); mk_json_kstr(j, "target", u ? u : ""); free(u); }
    mk_json_kbool(j, "overwrite", rd.overwrite);
    mk_json_kint(j, "profile", rd.profile);
    mk_json_key(j, "confirm_counts");
    mk_json_begin_object(j);
    { static const char *const nm[8] = {"rrn", "phone", "name", "other", "nonpage", "area", "raster", "x"}; for (k = 0; k < 7; k++) mk_json_kint(j, nm[k], rd.confirm_counts[k]); }
    mk_json_end_object(j);
    mk_json_key(j, "warning_codes");
    mk_json_begin_array(j);
    for (k = 0; k < rd.warn_count; k++) mk_json_str(j, rd.warn_codes[k]);
    mk_json_end_array(j);
    { const wchar_t *st = red_status_text(); char *u = app_w_to_utf8(st); mk_json_kstr(j, "status_text", u ? u : ""); free(u); }
    mk_json_key(j, "marks");
    mk_json_begin_array(j);
    for (i = 0; i < rd.n; i++) {
        mk_json_begin_object(j);
        mk_json_kint(j, "id", rd.m[i].id); mk_json_kint(j, "page", rd.m[i].page + 1);
        mk_json_kbool(j, "raster", rd.m[i].raster); mk_json_kbool(j, "checked", rd.m[i].checked); mk_json_kbool(j, "snapped", rd.m[i].snapped); mk_json_kbool(j, "from_selection", rd.m[i].from_sel);
        mk_json_kbool(j, "lost", rd.m[i].lost); mk_json_kbool(j, "read", rd.m[i].under != NULL);
        mk_json_kint(j, "quads", rd.m[i].nq);
        mk_json_key(j, "rect");
        mk_json_begin_array(j);
        for (k = 0; k < 4; k++) mk_json_num(j, rd.m[i].rect[k]);
        mk_json_end_array(j);
        mk_json_end_object(j);
    }
    mk_json_end_array(j);
    mk_json_key(j, "dialog");
    vd_dump(j);
    mk_json_end_object(j);
}

static int has(const wchar_t *hay, const char *needle)
{
    wchar_t *n = app_utf8_to_w(needle);
    int r = n && wcsstr(hay, n) != NULL;
    free(n);
    return r;
}

static void click_at(HWND h, int x, int y) { st_send(h, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM((short)x, (short)y)); st_send(h, WM_LBUTTONUP, 0, MAKELPARAM((short)x, (short)y)); }

/* A leak, for the verifier's failure path: a header stamp with this text is added to the page, so the saved file holds a confirmed string that no mark covers. */
static int leak_job(mk_session *s, void *arg)
{
    LeakArg *a = (LeakArg *)arg;
    int changed = 0;
    if (s && a->doc == dt_job_doc()) {
        mk_stamp st;
        char id[32];
        mk_stamp_init(&st, MK_STAMP_HEADER);
        snprintf(st.text, sizeof st.text, "%s", a->text);
        snprintf(st.font_family, sizeof st.font_family, "맑은 고딕");
        snprintf(st.page_range, sizeof st.page_range, "%d", a->page);
        st.size = 10.0f;
        changed = mk_stamp_apply(s, &st, id, sizeof id) == MK_OK;
    }
    free(a);
    return changed;
}

static int g_read_want;
static int pred_read(void) { return g_read_want < 0 ? !pii_ocr_busy() && !pii_scanning() && !rd.want : !pii_ocr_busy() || pii_ocr_read() >= g_read_want; }

/* pii-focus list|name|latin   pii-row <n> [box|body|arrow|chip]   pii-button <name>   pii-delay <ms>   pii-collapse <group number>   pii-ghost <where> <text>
 * assert-pii hits|selected|rows|visible|scanning|apply|name_count <n>   assert-pii-group <key> <total> <selected>   assert-pii-hit <row> <0|1>   assert-pii-row <row> <kind>
 * assert-pii-text <row> "text"   assert-pii-cursor <row>   assert-red marks|applying|unsaved|tool|apply_ok|fixes|... <n>
 * pii-wait-ocr <ms> [pages]   red-apply-delay <ms>   red-hold-save <0|1>   red-open-confirm [san]   red-test-leak <page> <text>   (the confirmation and the result dialog: vd_selftest) */
int red_selftest(char **t, int n, char *err, size_t cap)
{
    mk_json_out j;
    char *js;
    if (!strcmp(t[0], "pii-focus") && n >= 2) { pii_key_test(!strcmp(t[1], "list") ? "list_focus" : "name_focus", !strcmp(t[1], "latin")); return 1; }
    if (!strcmp(t[0], "pii-delay") && n >= 2) { pii_test_delay(atoi(t[1])); return 1; }
    if (!strcmp(t[0], "pii-wait-ocr") && n >= 2) { g_read_want = n >= 3 ? atoi(t[2]) : -1; st_wait_for(pred_read, atof(t[1]), "the reading of the scanned pages"); return 1; }      /* 1.1: until it is over and the search after it too; with a number: until so many pages are read */
    if (!strcmp(t[0], "red-apply-delay") && n >= 2) { rd.test_delay = atoi(t[1]); return 1; }                    /* the apply waits this long, so that Esc can cancel it */
    if (!strcmp(t[0], "red-over-answer") && n >= 2) { rd.test_over_yes = !strcmp(t[1], "yes"); return 1; }                       /* WP-4.8: the answer to the overwrite question of Save As and the organiser */
    if (!strcmp(t[0], "red-stop-answer") && n >= 2) { rd.test_stop_no = !strcmp(t[1], "no"); return 1; }         /* 1.0.1: the answer to "the redacted file has not been saved yet" */
    if (!strcmp(t[0], "red-hold-save") && n >= 2) { rd.test_hold_save = atoi(t[1]); return 1; }                  /* no save after the apply: the redaction waits in memory (undo, Ctrl+S) */
    if (!strcmp(t[0], "red-open-confirm")) { red_apply_open(n >= 2 && !strcmp(t[1], "san")); return 1; }         /* the confirmation without the button's enabled check */
    if (!strcmp(t[0], "pii-ghost") && n >= 3) { pii_test_ghost(t[1], t[2]); return 1; }                          /* a checked hit of a place that is not in the file: NONPAGE_NOT_APPLIED */
    if (!strcmp(t[0], "red-test-leak") && n >= 3) {
        LeakArg *a = (LeakArg *)calloc(1, sizeof *a);
        if (!a) return 1;
        a->doc = frame_doc(); a->page = atoi(t[1]); snprintf(a->text, sizeof a->text, "%s", t[2]);
        dt_job_read(leak_job, a);
        annot_sync(-1, -1, 1);
        return 1;
    }
    if (!strcmp(t[0], "pii-expand") && n >= 2) { pii_key_test("collapse", atoi(t[1])); return 1; }
    if (!strcmp(t[0], "pii-row") && n >= 2) {
        int x, y, row = atoi(t[1]);
        if (!pii_row_point(row, &x, &y)) { snprintf(err, cap, "no row %d in the panel", row); return -1; }
        if (n >= 3 && !strcmp(t[2], "body")) x = MulDiv(120, frame_dpi(), 96); else if (n >= 3 && !strcmp(t[2], "arrow")) x = MulDiv(10, frame_dpi(), 96); else if (n >= 3 && !strcmp(t[2], "chip")) x = MulDiv(40, frame_dpi(), 96);
        click_at(pii_hwnd(), x, y);
        return 1;
    }
    if (!strcmp(t[0], "pii-button") && n >= 2) {
        int x, y;
        if (!pii_button_point(t[1], &x, &y)) { snprintf(err, cap, "no button %s", t[1]); return -1; }
        click_at(pii_hwnd(), x, y);
        return 1;
    }
    if (!strncmp(t[0], "assert-pii", 10) || !strncmp(t[0], "assert-red", 10)) {
        mk_jv *root;
        const mk_jv *p;
        mk_json_init(&j);
        red_dump(&j);
        js = rd_dup(mk_json_cstr(&j));
        mk_json_free(&j);
        root = mk_json_parse(js, strlen(js), NULL, 0);
        free(js);
        if (!root) { snprintf(err, cap, "state not readable"); return -1; }
        p = mk_jv_get(root, "panel");
        if (!strcmp(t[0], "assert-pii") && n >= 3) {
            const mk_jv *v = mk_jv_get(p, !strcmp(t[1], "apply") ? "apply_enabled" : t[1]);
            double want = atof(t[2]), have = v ? (mk_jv_type(v) == MK_JV_BOOL ? mk_jv_bool(v) : mk_jv_num(v)) : -999;
            if (have != want) { snprintf(err, cap, "panel %s is %g, want %s", t[1], have, t[2]); mk_jv_free(root); return -1; }
        } else if (!strcmp(t[0], "assert-pii-group") && n >= 4) {
            const mk_jv *gs = mk_jv_get(p, "groups");
            size_t i;
            int ok = 0;
            for (i = 0; gs && i < mk_jv_size(gs); i++) {
                const mk_jv *g = mk_jv_at(gs, i);
                if (!strcmp(mk_jv_str(mk_jv_get(g, "key")), t[1])) ok = (int)mk_jv_num(mk_jv_get(g, "total")) == atoi(t[2]) && (int)mk_jv_num(mk_jv_get(g, "selected")) == atoi(t[3]);
            }
            if (!ok) { snprintf(err, cap, "group %s is not %s of %s selected", t[1], t[3], t[2]); mk_jv_free(root); return -1; }
        } else if (!strcmp(t[0], "assert-pii-hit") && n >= 3) {
            const mk_jv *rows = mk_jv_get(p, "rows"), *r = rows ? mk_jv_at(rows, (size_t)atoi(t[1])) : NULL, *c = r ? mk_jv_get(r, "checked") : NULL;
            if (!c || mk_jv_bool(c) != atoi(t[2])) { snprintf(err, cap, "row %s is %s, want checked %s", t[1], c ? (mk_jv_bool(c) ? "checked" : "unchecked") : "not a hit", t[2]); mk_jv_free(root); return -1; }
        } else if (!strcmp(t[0], "assert-pii-row") && n >= 3) {
            const mk_jv *rows = mk_jv_get(p, "rows"), *r = rows ? mk_jv_at(rows, (size_t)atoi(t[1])) : NULL, *k = r ? mk_jv_get(r, "kind") : NULL;
            if (!k || strcmp(mk_jv_str(k), t[2])) { snprintf(err, cap, "row %s is %s, want %s", t[1], k ? mk_jv_str(k) : "missing", t[2]); mk_jv_free(root); return -1; }
        } else if (!strcmp(t[0], "assert-pii-text") && n >= 3) {
            const mk_jv *rows = mk_jv_get(p, "rows"), *r = rows ? mk_jv_at(rows, (size_t)atoi(t[1])) : NULL, *tx = r ? mk_jv_get(r, "text") : NULL;
            if (!tx || !strstr(mk_jv_str(tx), t[2])) { snprintf(err, cap, "row %s text is %s, want it to contain %s", t[1], tx ? mk_jv_str(tx) : "(none)", t[2]); mk_jv_free(root); return -1; }
        } else if (!strcmp(t[0], "assert-pii-cursor") && n >= 2) {
            if ((int)mk_jv_num(mk_jv_get(p, "cursor_row")) != atoi(t[1])) { snprintf(err, cap, "the cursor is on row %d, want %s", (int)mk_jv_num(mk_jv_get(p, "cursor_row")), t[1]); mk_jv_free(root); return -1; }
        } else if (!strcmp(t[0], "assert-red") && n >= 3) {
            const char *key = !strcmp(t[1], "marks") ? NULL : !strcmp(t[1], "unsaved") ? "redacted_unsaved" : !strcmp(t[1], "tool") ? "tool_armed" : t[1];
            double have = -999;
            if (!key) { const mk_jv *ms = mk_jv_get(root, "marks"); have = ms ? (double)mk_jv_size(ms) : 0; }
            else { const mk_jv *v = mk_jv_get(root, key); if (v) have = mk_jv_type(v) == MK_JV_BOOL ? mk_jv_bool(v) : mk_jv_num(v); }
            if (have != atof(t[2])) { snprintf(err, cap, "red %s is %g, want %s", t[1], have, t[2]); mk_jv_free(root); return -1; }
        } else { mk_jv_free(root); return 0; }
        mk_jv_free(root);
        return 1;
    }
    if (!strcmp(t[0], "assert-red-notice") && n >= 2) {
        wchar_t left[512], right[512];
        frame_status_texts(left, right, 512);
        if (!has(left, t[1])) { char *u = app_w_to_utf8(left); snprintf(err, cap, "status is \"%.200s\", want it to contain \"%s\"", u ? u : "", t[1]); free(u); return -1; }
        return 1;
    }
    return vd_selftest(t, n, err, cap);
}
