/* mk_under.c: the text under a redaction mark, and where it is after the page was changed (1.1).
 *
 * A mark is a place, but the person means what is there. When a line is edited, a page is stamped or a step is undone, the text may be somewhere else, and a mark that stayed in its place would remove
 * something else and leave the thing it was made for. So the window keeps, with each mark, the characters that the mark takes (by the rule of the engine, mk_mark_takes) and looks for them again after a
 * change. The text is kept in rows, one for each run of characters in a visual row, without white space, with the number of times that the run stands on the page and which of them this is: as long as that
 * number is the same the n-th is still the n-th, however far it moved. When it is not, the nearest one is taken if there are more of them now, and none if there are fewer: the marked one may be the one
 * that is gone, and a mark on another place with the same words would look right and be wrong. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "mk_text.h"

typedef struct { uint32_t *cp; int n, of, nth; mk_rect box; } u_row;
struct mk_under { int n, cap; u_row *row; };
typedef struct { int n, *at; } u_page;                                    /* the characters of the page that count, in reading order: at[i] is an index of t->ch */

static int page_chars(const mk_textpage *t, u_page *p)
{
    int i;
    p->n = 0;
    p->at = (int *)malloc((size_t)(t->n > 0 ? t->n : 1) * sizeof(int));
    if (!p->at) return -1;
    for (i = 0; i < t->n; i++) {
        const mk_char *c = &t->ch[i];
        if ((c->flags & MK_CH_SYNTHETIC) || MK_IS_TOKEN(c->cp) || c->cp <= 0x20 || c->cp == 0xA0 || c->cp == 0x3000 || (c->cp >= 0x2000 && c->cp <= 0x200B)) continue;
        p->at[p->n++] = i;
    }
    return 0;
}

static mk_rect box_of(const mk_textpage *t, const u_page *p, int a, int n)
{
    mk_rect r = {1e30f, 1e30f, -1e30f, -1e30f};
    int i, k;
    for (i = a; i < a + n; i++) {
        const float *q = &t->ch[p->at[i]].quad.ulx;
        for (k = 0; k < 4; k++) { r.x0 = fminf(r.x0, q[2 * k]); r.x1 = fmaxf(r.x1, q[2 * k]); r.y0 = fminf(r.y0, q[2 * k + 1]); r.y1 = fmaxf(r.y1, q[2 * k + 1]); }
    }
    return r;
}

static int stands_at(const mk_textpage *t, const u_page *p, int at, const u_row *w)
{
    int i;
    if (at + w->n > p->n || t->ch[p->at[at]].row != t->ch[p->at[at + w->n - 1]].row) return 0;
    for (i = 0; i < w->n; i++) if (t->ch[p->at[at + i]].cp != w->cp[i]) return 0;
    return 1;
}

static void count_row(const mk_textpage *t, const u_page *p, u_row *w, int at)       /* how often the row stands on the page; the one at `at` is this one */
{
    int i;
    w->of = w->nth = 0;
    for (i = 0; i + w->n <= p->n; i++) if (stands_at(t, p, i, w)) { if (i < at) w->nth++; w->of++; }
    w->box = box_of(t, p, at, w->n);
}

mk_under *mk_under_read(const mk_textpage *t, const mk_quad *q, int n)
{
    mk_under *u = (mk_under *)calloc(1, sizeof *u);
    u_page p;
    int i, k;
    if (!u) return NULL;
    if (page_chars(t, &p) != 0) { free(u); return NULL; }
    for (i = 0; i < p.n; i = k) {
        u_row *w;
        k = i;
        while (k < p.n && t->ch[p.at[k]].row == t->ch[p.at[i]].row && mk_mark_takes(&t->ch[p.at[k]], q, n)) k++;
        if (k == i) { k++; continue; }
        if (u->n == u->cap) {
            int nc = u->cap ? u->cap * 2 : 4;
            u_row *nr = (u_row *)realloc(u->row, (size_t)nc * sizeof *nr);
            if (!nr) goto oom;
            u->row = nr; u->cap = nc;
        }
        w = &u->row[u->n];
        memset(w, 0, sizeof *w);
        if (!(w->cp = (uint32_t *)malloc((size_t)(k - i) * sizeof *w->cp))) goto oom;
        u->n++;
        for (w->n = 0; w->n < k - i; w->n++) w->cp[w->n] = t->ch[p.at[i + w->n]].cp;
        count_row(t, &p, w, i);
    }
    free(p.at);
    return u;
oom:
    free(p.at);
    mk_under_free(u);
    return NULL;
}

mk_under *mk_under_copy(const mk_under *u)
{
    mk_under *c = u ? (mk_under *)calloc(1, sizeof *c) : NULL;
    int i;
    if (!c) return NULL;
    if (u->n > 0 && !(c->row = (u_row *)calloc((size_t)u->n, sizeof *c->row))) { free(c); return NULL; }
    for (i = 0; i < u->n; i++) {
        c->row[i] = u->row[i];
        c->n = c->cap = i + 1;
        if (!(c->row[i].cp = (uint32_t *)malloc((size_t)u->row[i].n * sizeof(uint32_t)))) { mk_under_free(c); return NULL; }
        memcpy(c->row[i].cp, u->row[i].cp, (size_t)u->row[i].n * sizeof(uint32_t));
    }
    return c;
}

void mk_under_free(mk_under *u)
{
    int i;
    if (!u) return;
    for (i = 0; i < u->n; i++) free(u->row[i].cp);
    free(u->row);
    free(u);
}

int mk_under_box(const mk_under *u, mk_rect *box)
{
    int i;
    if (!u || !u->n) return 0;
    *box = u->row[0].box;
    for (i = 1; i < u->n; i++) { const mk_rect *b = &u->row[i].box; box->x0 = fminf(box->x0, b->x0); box->y0 = fminf(box->y0, b->y0); box->x1 = fmaxf(box->x1, b->x1); box->y1 = fmaxf(box->y1, b->y1); }
    return 1;
}

/* Everything the mark was made for is still under it. Something else may have come between (a watermark over the page), so the characters are looked for in their order, not side by side. */
static int all_under(const mk_textpage *t, const u_page *p, const mk_under *u, const mk_quad *q, int n)
{
    int i, r = 0, k = 0;
    for (i = 0; i < p->n && r < u->n; i++) {
        if (t->ch[p->at[i]].cp != u->row[r].cp[k] || !mk_mark_takes(&t->ch[p->at[i]], q, n)) continue;
        if (++k == u->row[r].n) { r++; k = 0; }
    }
    return r == u->n;
}

static int follow(const mk_textpage *t, mk_under *u, const mk_quad *q, int n, int sure, mk_quad **out, int *nout)
{
    u_page p;
    int r, i, res = MK_UNDER_MOVED, *to = NULL;
    *out = NULL; *nout = 0;
    if (!u->n) return MK_UNDER_SAME;                                       /* a picture, a drawing, blank paper: the place is the mark */
    if (page_chars(t, &p) != 0) return -1;
    if (all_under(t, &p, u, q, n)) {
        for (r = 0; r < u->n; r++) for (i = 0; i + u->row[r].n <= p.n; i++) if (mk_mark_takes(&t->ch[p.at[i]], q, n) && stands_at(t, &p, i, &u->row[r])) { count_row(t, &p, &u->row[r], i); break; }
        free(p.at);
        return MK_UNDER_SAME;
    }
    if (!(to = (int *)malloc((size_t)u->n * sizeof(int)))) { free(p.at); return -1; }
    for (r = 0; r < u->n && res != MK_UNDER_LOST; r++) {
        const u_row *w = &u->row[r];
        int of = 0, nth = -1, near = -1;
        float best = 1e30f;
        for (i = 0; i + w->n <= p.n; i++) if (stands_at(t, &p, i, w)) {
            mk_rect b = box_of(t, &p, i, w->n);
            float d = fabsf(b.x0 - w->box.x0) + 4 * fabsf(b.y0 - w->box.y0);              /* another line is further than another word of the line */
            if (of++ == w->nth) nth = i;
            if (d < best) { best = d; near = i; }
        }
        to[r] = of == w->of ? nth : of > w->of && !sure ? near : -1;
        if (to[r] < 0) res = MK_UNDER_LOST;
    }
    if (res == MK_UNDER_MOVED && !(*out = (mk_quad *)malloc((size_t)u->n * sizeof **out))) res = -1;
    for (r = 0; r < u->n && res == MK_UNDER_MOVED; r++) {
        int a = p.at[to[r]], b = p.at[to[r] + u->row[r].n - 1];
        (*out)[(*nout)++] = mk_run_quad(&t->ch[a], b - a + 1);
        count_row(t, &p, &u->row[r], to[r]);
    }
    free(to);
    free(p.at);
    return res;
}

int mk_under_follow(const mk_textpage *t, mk_under *u, const mk_quad *q, int n, mk_quad **out, int *nout) { return follow(t, u, q, n, 0, out, nout); }

/* For the check: a place that was left on purpose excuses what it holds, so it moves only when there are as many of the same words as before. With one more, one of them may be what was missed. */
int mk_under_follow_sure(const mk_textpage *t, mk_under *u, const mk_quad *q, int n, mk_quad **out, int *nout) { return follow(t, u, q, n, 1, out, nout); }
