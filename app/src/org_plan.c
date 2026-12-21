/* org_plan.c: the organiser's plan (design 5.10 and 6.6) without any window code: a list of page references (OEnt), a selection, a caret, the
 * actions (remove, turn, move, cut, copy, paste, insert) and an undo stack of snapshots, one snapshot per action ("every action is one undo step").
 * The plan is what mk_pages_apply gets at save time; nothing here touches a document or a file. */
#include <stdlib.h>
#include <string.h>
#include <wctype.h>

#include "org.h"

/* ------------------------------------------------------------------ the plan */

void op_free(OPlan *p)
{
    free(p->e);
    memset(p, 0, sizeof *p);
}

static int reserve(OPlan *p, int n)
{
    OEnt *ne;
    int cap = p->cap ? p->cap : 16;
    if (n <= p->cap) return 1;
    while (cap < n) cap *= 2;
    ne = (OEnt *)realloc(p->e, (size_t)cap * sizeof *ne);
    if (!ne) return 0;
    p->e = ne;
    p->cap = cap;
    return 1;
}

int op_reset(OPlan *p, int n, const float *wh)
{
    int i;
    op_free(p);
    if (n < 0) n = 0;
    if (!reserve(p, n > 0 ? n : 1)) return 0;
    for (i = 0; i < n; i++) {
        memset(&p->e[i], 0, sizeof p->e[i]);
        p->e[i].page = i;
        p->e[i].w = wh && wh[2 * i] > 0 ? wh[2 * i] : 595.0f;
        p->e[i].h = wh && wh[2 * i + 1] > 0 ? wh[2 * i + 1] : 842.0f;
    }
    p->n = n;
    p->caret = n;
    p->anchor = p->focus = n > 0 ? 0 : -1;
    return 1;
}

int op_identity(const OPlan *p, int n_doc)
{
    int i;
    if (p->n != n_doc) return 0;
    for (i = 0; i < p->n; i++) {
        const OEnt *e = &p->e[i];
        if (e->blank || e->src != 0 || e->page != i || e->rot != 0 || e->removed) return 0;
    }
    return 1;
}

int op_nsel(const OPlan *p) { int i, k = 0; for (i = 0; i < p->n; i++) k += p->e[i].sel != 0; return k; }
int op_nremoved(const OPlan *p) { int i, k = 0; for (i = 0; i < p->n; i++) k += p->e[i].removed != 0; return k; }
int op_kept(const OPlan *p) { return p->n - op_nremoved(p); }
void op_clear_sel(OPlan *p) { int i; for (i = 0; i < p->n; i++) p->e[i].sel = 0; }

void op_select_only(OPlan *p, int i)
{
    op_clear_sel(p);
    if (i < 0 || i >= p->n) return;
    p->e[i].sel = 1;
    p->anchor = p->focus = i;
    p->caret = i + 1;
}

void op_select_range(OPlan *p, int a, int b, int keep)
{
    int i;
    if (a > b) { int t = a; a = b; b = t; }
    if (a < 0) a = 0;
    if (b >= p->n) b = p->n - 1;
    if (!keep) op_clear_sel(p);
    for (i = a; i <= b; i++) p->e[i].sel = 1;
}

void op_select_all(OPlan *p)
{
    int i;
    for (i = 0; i < p->n; i++) p->e[i].sel = 1;
    if (p->n) { p->anchor = 0; p->focus = p->n - 1; }
}

/* "2, 5-7, 13-": numbers and ranges separated by commas, semicolons or spaces. `13-` runs to the last page, `-5` from the first; a range written
 * backwards (9-5) means the same pages. A page outside 1..n, or any other character, is an error and nothing is selected (bad_at: where). */
static int is_sep(wchar_t c) { return c == L' ' || c == L',' || c == L';' || c == L'\t' || c == 0xFF0C || c == 0x3001; }
static int is_dash(wchar_t c) { return c == L'-' || c == L'~' || c == 0x2013 || c == 0x2212 || c == 0xFF5E; }

int op_parse_range(const wchar_t *t, int n, unsigned char *mask, int *bad_at)
{
    int i = 0, any = 0, k, count = 0;
    memset(mask, 0, (size_t)(n > 0 ? n : 0));
    if (bad_at) *bad_at = 0;
    for (;;) {
        long a = 0, b = 0, lo, hi;
        int has_a = 0, has_b = 0, dash = 0, start;
        while (is_sep(t[i])) i++;
        if (!t[i]) break;
        start = i;
        while (iswdigit(t[i]) && t[i] < 128) { a = a * 10 + (t[i] - L'0'); if (a > 1000000) a = 1000000; has_a = 1; i++; }
        while (t[i] == L' ') i++;
        if (is_dash(t[i])) {
            dash = 1;
            i++;
            while (t[i] == L' ') i++;
            while (iswdigit(t[i]) && t[i] < 128) { b = b * 10 + (t[i] - L'0'); if (b > 1000000) b = 1000000; has_b = 1; i++; }
        }
        if ((!has_a && !has_b) || (t[i] && !is_sep(t[i]))) { if (bad_at) *bad_at = t[i] && (has_a || has_b) ? i : start; return -1; }
        lo = has_a ? a : 1;
        hi = !dash ? a : has_b ? b : n;
        if (lo > hi) { long x = lo; lo = hi; hi = x; }
        if (lo < 1 || hi > n) { if (bad_at) *bad_at = start; return -1; }
        for (k = (int)lo; k <= (int)hi; k++) mask[k - 1] = 1;
        any = 1;
    }
    if (!any) return -1;
    for (k = 0; k < n; k++) count += mask[k];
    return count;
}

/* ------------------------------------------------------------------ history */

static OSnap *snap_of(const OPlan *p)
{
    OSnap *s = (OSnap *)calloc(1, sizeof *s);
    if (!s) return NULL;
    s->e = (OEnt *)malloc((size_t)(p->n > 0 ? p->n : 1) * sizeof(OEnt));
    if (!s->e) { free(s); return NULL; }
    if (p->n) memcpy(s->e, p->e, (size_t)p->n * sizeof(OEnt));
    s->n = p->n; s->caret = p->caret; s->anchor = p->anchor; s->focus = p->focus;
    return s;
}

OSnap *oh_begin(const OPlan *p) { return snap_of(p); }

static int same_entries(const OEnt *a, const OEnt *b, int n)                      /* selection does not count */
{
    int i;
    for (i = 0; i < n; i++)
        if (a[i].src != b[i].src || a[i].page != b[i].page || a[i].rot != b[i].rot || a[i].blank != b[i].blank || a[i].removed != b[i].removed ||
            a[i].w != b[i].w || a[i].h != b[i].h) return 0;
    return 1;
}

static void stack_push(OSnap **st, int *n, int *cap, const OSnap *s)
{
    if (*n == *cap) {
        OSnap *ns = (OSnap *)realloc(*st, (size_t)(*cap ? *cap * 2 : 16) * sizeof **st);
        if (!ns) { free(s->e); return; }
        *st = ns;
        *cap = *cap ? *cap * 2 : 16;
    }
    (*st)[(*n)++] = *s;
}

static void stack_clear(OSnap **st, int *n, int *cap)
{
    int i;
    for (i = 0; i < *n; i++) free((*st)[i].e);
    free(*st);
    *st = NULL;
    *n = *cap = 0;
}

void oh_clear(OHist *h)
{
    stack_clear(&h->u, &h->nu, &h->capu);
    stack_clear(&h->r, &h->nr, &h->capr);
}

void oh_commit(OHist *h, OSnap *before, const OPlan *after, const char *title)
{
    if (!before) return;
    if (before->n == after->n && same_entries(before->e, after->e, before->n)) { free(before->e); free(before); return; }
    {
        size_t k = strlen(title) < sizeof before->title - 1 ? strlen(title) : sizeof before->title - 1;
        memcpy(before->title, title, k);
        before->title[k] = 0;
    }
    if (h->nu == OH_MAX) { free(h->u[0].e); memmove(h->u, h->u + 1, (size_t)(h->nu - 1) * sizeof h->u[0]); h->nu--; }
    stack_push(&h->u, &h->nu, &h->capu, before);
    free(before);
    {
        int i;
        for (i = 0; i < h->nr; i++) free(h->r[i].e);              /* a new action ends the redo branch */
        h->nr = 0;
    }
}

static int restore(OPlan *p, const OSnap *s)
{
    if (!reserve(p, s->n > 0 ? s->n : 1)) return 0;
    if (s->n) memcpy(p->e, s->e, (size_t)s->n * sizeof(OEnt));
    p->n = s->n; p->caret = s->caret; p->anchor = s->anchor; p->focus = s->focus;
    return 1;
}

static int step(OSnap **from, int *nfrom, OSnap **to, int *nto, int *capto, OPlan *p)
{
    OSnap top, *cur;
    if (*nfrom < 1) return 0;
    cur = snap_of(p);
    if (!cur) return 0;
    top = (*from)[--*nfrom];
    memcpy(cur->title, top.title, sizeof cur->title);
    if (!restore(p, &top)) { (*from)[(*nfrom)++] = top; free(cur->e); free(cur); return 0; }
    free(top.e);
    stack_push(to, nto, capto, cur);
    free(cur);
    return 1;
}

int oh_undo(OHist *h, OPlan *p) { return step(&h->u, &h->nu, &h->r, &h->nr, &h->capr, p); }
int oh_redo(OHist *h, OPlan *p) { return step(&h->r, &h->nr, &h->u, &h->nu, &h->capu, p); }
const char *oh_next_undo(const OHist *h) { return h->nu ? h->u[h->nu - 1].title : ""; }

/* ------------------------------------------------------------------ actions */

int op_toggle_remove(OPlan *p)
{
    int i, all_removed = 1, any = 0;
    for (i = 0; i < p->n; i++) if (p->e[i].sel) { any = 1; if (!p->e[i].removed) all_removed = 0; }
    if (!any) return 0;
    for (i = 0; i < p->n; i++) if (p->e[i].sel) p->e[i].removed = all_removed ? 0 : 1;
    return 1;
}

int op_set_removed(OPlan *p, int i, int removed)
{
    if (i < 0 || i >= p->n || p->e[i].removed == (removed != 0)) return 0;
    p->e[i].removed = (unsigned char)(removed != 0);
    return 1;
}

int op_rotate(OPlan *p, int delta)
{
    int i, any = 0;
    for (i = 0; i < p->n; i++) if (p->e[i].sel) { p->e[i].rot = ((p->e[i].rot + delta) % 360 + 360) % 360; any = 1; }
    return any && delta % 360 != 0;
}

int op_move(OPlan *p, int slot)
{
    int i, k = 0, before = 0, ins, rest_n, ri = 0, bi = 0, changed = 0;
    OEnt *out;
    if (slot < 0) slot = 0;
    if (slot > p->n) slot = p->n;
    for (i = 0; i < p->n; i++) if (p->e[i].sel) { k++; if (i < slot) before++; }
    if (k == 0 || k == p->n) return 0;
    ins = slot - before;
    rest_n = p->n - k;
    out = (OEnt *)malloc((size_t)p->n * sizeof *out);
    if (!out) return 0;
    {
        int o = 0;
        for (ri = 0; ri <= rest_n; ri++) {                       /* the unselected pages, with the selected block put in front of unselected page number ins */
            if (ri == ins) for (i = 0; i < p->n; i++) if (p->e[i].sel) out[o++] = p->e[i];
            if (ri < rest_n) {
                while (bi < p->n && p->e[bi].sel) bi++;
                out[o++] = p->e[bi++];
            }
        }
    }
    for (i = 0; i < p->n; i++)
        if (out[i].src != p->e[i].src || out[i].page != p->e[i].page || out[i].rot != p->e[i].rot || out[i].blank != p->e[i].blank || out[i].w != p->e[i].w || out[i].h != p->e[i].h || out[i].sel != p->e[i].sel) { changed = 1; break; }
    if (changed) { memcpy(p->e, out, (size_t)p->n * sizeof *out); p->anchor = ins; p->focus = ins + k - 1; p->caret = ins + k; }
    free(out);
    return changed;
}

int op_insert(OPlan *p, const OEnt *ents, int k, int pos)
{
    int i;
    if (k < 1) return 0;
    if (pos < 0) pos = 0;
    if (pos > p->n) pos = p->n;
    if (!reserve(p, p->n + k)) return 0;
    memmove(p->e + pos + k, p->e + pos, (size_t)(p->n - pos) * sizeof *p->e);
    for (i = 0; i < p->n; i++) p->e[i].sel = 0;
    memcpy(p->e + pos, ents, (size_t)k * sizeof *ents);
    for (i = 0; i < k; i++) p->e[pos + i].sel = 1;
    p->n += k;
    p->anchor = pos;
    p->focus = pos + k - 1;
    p->caret = pos + k;
    return 1;
}

void oc_free(OClip *c) { free(c->e); c->e = NULL; c->n = 0; }

void op_copy(const OPlan *p, OClip *c)
{
    int i, k = 0, o = 0;
    for (i = 0; i < p->n; i++) k += p->e[i].sel != 0;
    if (k == 0) return;
    oc_free(c);
    c->e = (OEnt *)malloc((size_t)k * sizeof *c->e);
    if (!c->e) return;
    for (i = 0; i < p->n; i++) if (p->e[i].sel) { c->e[o] = p->e[i]; c->e[o].sel = 0; c->e[o].removed = 0; o++; }
    c->n = k;
}

int op_cut(OPlan *p, OClip *c)
{
    int i, first = -1, o = 0;
    if (op_nsel(p) == 0) return 0;
    op_copy(p, c);
    for (i = 0; i < p->n; i++) {
        if (p->e[i].sel) { if (first < 0) first = i; continue; }
        p->e[o++] = p->e[i];
    }
    p->n = o;
    p->caret = first < 0 ? o : first;
    p->anchor = p->focus = p->n ? (first < p->n ? first : p->n - 1) : -1;
    return 1;
}

int op_insert_pos(const OPlan *p)
{
    int i, last = -1;
    for (i = 0; i < p->n; i++) if (p->e[i].sel) last = i;
    if (last >= 0) return last + 1;
    return p->caret < 0 ? 0 : p->caret > p->n ? p->n : p->caret;
}

int op_paste(OPlan *p, const OClip *c)
{
    if (!c || c->n < 1) return 0;
    return op_insert(p, c->e, c->n, op_insert_pos(p));
}
