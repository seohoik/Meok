/* mk_verify_pub.c: the one public door into the verify plan that the window shell needs (WP-1.16; design 5.6 "kept by choice").
 * The plan is built by mk_redact_apply_ex (the marks, the confirmed strings, the sanitise items); the shell adds the hits the person unchecked, because only it knows
 * which ones were left on purpose. Everything else of the plan stays internal (mk_verify.h). */
#include <stdlib.h>
#include <string.h>

#include "mk_text.h"
#include "mk_verify.h"

mk_status mk_verify_plan_add_kept(struct mk_verify_plan *p, int page0, const mk_quad *q, int n, const char *where, const char *text_utf8)
{
    if (!p || (page0 >= 0 && (!q || n <= 0)) || !text_utf8) return MK_E_ARG;
    return mk_vp_add_kept(p, page0, q, n, where ? where : (page0 >= 0 ? "page" : ""), text_utf8) == 0 ? MK_OK : MK_E_INTERNAL;
}

static int covers(const mk_quad *q, int n, const mk_quad *of, int nof)                    /* the middle of one of these lies in one of those */
{
    int i;
    for (i = 0; i < nof; i++) if (mk_vp_in_quads(q, n, (of[i].ulx + of[i].urx + of[i].llx + of[i].lrx) / 4, (of[i].uly + of[i].ury + of[i].lly + of[i].lry) / 4)) return 1;
    return 0;
}

/* 1.1: what one redaction left on purpose and the next one marks has to go. The plan of both went on excusing it, so a copy that was still there counted as left on purpose. */
void mk_verify_plan_unkeep(struct mk_verify_plan *p, int page0, const mk_quad *q, int n, const char *where, const char *text_utf8)
{
    int i, w = 0;
    for (i = 0; p && i < p->n_kept; i++) {
        mk_vp_kept *k = &p->kept[i];
        int drop = page0 >= 0 ? k->page == page0 && k->q && q && (covers(q, n, k->q, k->n) || covers(k->q, k->n, q, n))
                              : k->page < 0 && k->where && where && k->text && text_utf8 && !strcmp(k->where, where) && !strcmp(k->text, text_utf8);
        if (drop) { free(k->q); free(k->where); free(k->text); mk_under_free(k->under); }
        else p->kept[w++] = *k;
    }
    if (p) p->n_kept = w;
}

/* The plain-text record of design 5.6 beside a saved redaction: `save_report_json` is the report that mk_save wrote (its "verify" object is what the record is made of); the record names the
 * input and the output with their SHA-256 and never holds a removed value (T-VER-08). */
mk_status mk_verify_report_file(const char *report_path, const char *save_report_json, const char *in_path, const char *out_path, const char *sanitize_json)
{
    char *v;
    int rc;
    if (!report_path || !save_report_json) return MK_E_ARG;
    v = mk_json_extract(save_report_json, "verify");
    if (!v) return MK_E_ARG;
    rc = mk_report_write(report_path, v, in_path, out_path, sanitize_json);
    free(v);
    return rc == 0 ? MK_OK : MK_E_IO;
}

/* WP-2.5: V10 (design 5.6) on or off for this plan. mk_redact_apply_ex switches it on by itself when the document's OCR index was used (a page was recognised
 * for this state of the document); the CLI's --ocr and the shell do the same through that rule. */
void mk_verify_plan_set_ocr(struct mk_verify_plan *p, int on) { if (p) p->ocr = on != 0; }

/* 1.0.1: V11, the second search, for the types that were searched for (bits 1 << type; mk_verify_loose.c knows two of them). */
void mk_verify_plan_add_second(struct mk_verify_plan *p, unsigned types) { if (p) p->second |= types & (1u << MK_PII_RRN | 1u << MK_PII_PHONE); }

/* WP-2.7 (C31, 파일 검증…): a plan the person writes by hand: strings that must be gone from the whole file (V2, V3, V8), and whether the clean-up of 5.4.4 (thumbnails, structure tags,
 * private data, earlier revisions: V7) must hold too. The command line builds the same plan from --expect-gone and --cleanup. */
mk_status mk_verify_plan_add_expect(struct mk_verify_plan *p, const char *text_utf8)
{
    if (!p || !text_utf8 || !text_utf8[0]) return MK_E_ARG;
    if (mk_vp_add_expect(p, text_utf8, "") < 0) return MK_E_INTERNAL;                 /* 1.1: it answers with the place in the list: every string after the first was called a failure */
    mk_vp_count(p, "text", 1);
    return MK_OK;
}

void mk_verify_plan_set_cleanup(struct mk_verify_plan *p, int on) { if (p) mk_verify_plan_options(p, 0, on ? 1 : 0); }

/* 1.1: a copy of a plan, for the window: every step that can be undone keeps the plan of its own state, and a second redaction extends a copy of the one before it. */
static void *dupn(const void *p, int n, size_t size, int *bad)
{
    void *d;
    if (!p || n <= 0) return NULL;
    d = malloc((size_t)n * size);
    if (d) memcpy(d, p, (size_t)n * size); else *bad = 1;
    return d;
}

static char *dups(const char *s, int *bad) { return s ? (char *)dupn(s, (int)strlen(s) + 1, 1, bad) : NULL; }

mk_verify_plan *mk_verify_plan_copy(const mk_verify_plan *p)
{
    mk_verify_plan *c = p ? (mk_verify_plan *)malloc(sizeof *c) : NULL;
    int i, bad = 0;
    if (!c) return NULL;
    *c = *p; memset(&c->xi, 0, sizeof c->xi);                          /* the plain values; every pointer is replaced below, also when memory runs out: the copy can be freed at any point */
    c->area = (mk_vp_area *)dupn(p->area, p->n_area, sizeof *p->area, &bad);
    c->expect = (char **)dupn(p->expect, p->n_expect, sizeof *p->expect, &bad);
    c->etype = (char **)dupn(p->etype, p->n_expect, sizeof *p->etype, &bad);
    c->eglobal = (unsigned char *)dupn(p->eglobal, p->n_expect, sizeof *p->eglobal, &bad);
    c->kept = (mk_vp_kept *)dupn(p->kept, p->n_kept, sizeof *p->kept, &bad);
    c->shared = (mk_vp_shared *)dupn(p->shared, p->n_shared, sizeof *p->shared, &bad);
    c->seg = (mk_vp_seg *)dupn(p->seg, p->n_seg, sizeof *p->seg, &bad);
    c->no_text = (unsigned char *)dupn(p->no_text, p->n_no_text, 1, &bad);
    if (!c->area) c->n_area = 0;
    if (!c->expect || !c->etype || !c->eglobal) c->n_expect = 0;
    if (!c->kept) c->n_kept = 0;
    if (!c->shared) c->n_shared = 0;
    c->cap_area = c->n_area; c->cap_expect = c->n_expect; c->cap_kept = c->n_kept; c->cap_shared = c->n_shared; c->cap_seg = c->seg ? c->n_seg : 0;
    for (i = 0; i < c->n_area; i++) c->area[i].q = (mk_quad *)dupn(p->area[i].q, p->area[i].n, sizeof(mk_quad), &bad);
    for (i = 0; i < c->n_expect; i++) { c->expect[i] = dups(p->expect[i], &bad); c->etype[i] = dups(p->etype[i], &bad); }
    for (i = 0; i < c->n_kept; i++) { c->kept[i].q = (mk_quad *)dupn(p->kept[i].q, p->kept[i].n, sizeof(mk_quad), &bad); c->kept[i].where = dups(p->kept[i].where, &bad); c->kept[i].text = dups(p->kept[i].text, &bad); c->kept[i].under = mk_under_copy(p->kept[i].under); }
    for (i = 0; i < c->n_shared; i++) { c->shared[i].blanked = (int *)dupn(p->shared[i].blanked, p->shared[i].nb, sizeof(int), &bad); c->shared[i].other = (int *)dupn(p->shared[i].other, p->shared[i].no, sizeof(int), &bad); }
    if (bad) { mk_verify_plan_free(c); return NULL; }
    return c;
}

/* 1.1: only what must be gone from the file and what was left on purpose, without the places that were marked: for a redaction that is made once more after it was undone. */
mk_verify_plan *mk_verify_plan_words(const mk_verify_plan *p)
{
    mk_verify_plan *c = mk_verify_plan_copy(p);
    int i;
    if (!c) return NULL;
    for (i = 0; i < c->n_area; i++) free(c->area[i].q);
    for (i = 0; i < c->n_shared; i++) { free(c->shared[i].blanked); free(c->shared[i].other); }
    c->n_area = c->n_shared = c->n_seg = 0;
    return c;
}

/* 1.1: a plan speaks of places, and between the redaction and its save the pages may change: a line is edited, a page is taken out or turned in the organiser. The marked places go with their pages; what
 * was left on purpose is looked for where it is now, as a mark of the window is (mk_under.c), or a number that only moved would count as one that was missed. */

/* What the places that were left on purpose hold, read right after the redaction. One that cannot be read stays where it is, which is the strict side: it excuses less. One that an earlier redaction
 * left and this one took is not left any more: it goes, or it would excuse a rest of the same number, there or wherever that stands. */
void mk_verify_plan_note_kept(mk_session *s, mk_verify_plan *p)
{
    mk_textpage *t = NULL;
    int i, w = 0, at = -1;
    if (!s || !p) return;
    for (i = 0; i < p->n_kept; i++) {
        mk_vp_kept *k = &p->kept[i];
        mk_quad *to = NULL;
        int n = 0, taken = 0;
        if (k->page >= 0 && k->q) {
            if (k->page != at) { mk_text_free(t); t = NULL; at = k->page; if (mk_text_page(s, at, MK_TEXT_NO_ALT, &t) != MK_OK) t = NULL; }
            if (t && k->under) { taken = mk_under_follow_sure(t, k->under, k->q, k->n, &to, &n) != MK_UNDER_SAME; free(to); }
            else if (t) k->under = mk_under_read(t, k->q, k->n);
        }
        if (taken) { free(k->q); free(k->where); free(k->text); mk_under_free(k->under); }
        else p->kept[w++] = *k;
    }
    p->n_kept = w;
    mk_text_free(t);
}

static void kept_follow(mk_session *s, mk_verify_plan *c)
{
    mk_textpage *t = NULL;
    int i, at = -1;
    for (i = 0; i < c->n_kept; i++) {
        mk_vp_kept *k = &c->kept[i];
        mk_quad *to = NULL;
        int n = 0;
        if (k->page < 0 || !k->under) continue;
        if (k->page != at) { mk_text_free(t); t = NULL; at = k->page; if (mk_text_page(s, at, MK_TEXT_NO_ALT, &t) != MK_OK) t = NULL; }
        if (t && mk_under_follow_sure(t, k->under, k->q, k->n, &to, &n) == MK_UNDER_MOVED) { free(k->q); k->q = to; k->n = n; } else free(to);
    }
    mk_text_free(t);
}

void mk_quads_turn(mk_quad *q, int n, int turn, float w, float h)
{
    int i, k;
    turn = (turn % 360 + 360) % 360;
    for (i = 0; i < n; i++) for (k = 0; k < 4; k++) {
        float *p = &q[i].ulx + 2 * k, x = p[0], y = p[1];
        if (turn == 90) { p[0] = h - y; p[1] = x; }
        else if (turn == 180) { p[0] = w - x; p[1] = h - y; }
        else if (turn == 270) { p[0] = y; p[1] = w - x; }
    }
}

typedef struct { const mk_plan_entry *e; int np, *first, *next; float *w, *h; } pmap;            /* first[page]: the first place that shows it, next[place]: another one; -1: none */

static int pmap_init(pmap *m, mk_session *s, const mk_plan_entry *e, int n)
{
    int i, k;
    m->e = e; m->np = mk_page_count(s);
    m->first = (int *)malloc((size_t)(m->np + 1) * sizeof(int)); m->next = (int *)malloc((size_t)(n + 1) * sizeof(int));
    m->w = (float *)calloc((size_t)m->np + 1, sizeof(float)); m->h = (float *)calloc((size_t)m->np + 1, sizeof(float));
    if (!m->first || !m->next || !m->w || !m->h) return -1;
    for (i = 0; i < m->np; i++) m->first[i] = -1;
    for (k = n - 1; k >= 0; k--) {
        mk_rect r;
        int pg = e[k].page;
        m->next[k] = -1;
        if (e[k].blank || e[k].src != 0 || pg < 0 || pg >= m->np) continue;
        m->next[k] = m->first[pg]; m->first[pg] = k;
        if (e[k].rotate % 360 && m->w[pg] <= 0) { if (mk_page_box(s, pg, &r) != MK_OK) return -1; m->w[pg] = r.x1 - r.x0; m->h[pg] = r.y1 - r.y0; }
    }
    return 0;
}

static int pmap_first(const pmap *m, int page) { return page >= 0 && page < m->np ? m->first[page] : -1; }

static int ints_map(const pmap *m, const int *from, int n, int **out, int *nout)
{
    int i, k, c = 0;
    for (i = 0; i < n; i++) for (k = pmap_first(m, from[i]); k >= 0; k = m->next[k]) c++;
    if (!(*out = (int *)malloc((size_t)(c + 1) * sizeof(int)))) return -1;
    for (c = 0, i = 0; i < n; i++) for (k = pmap_first(m, from[i]); k >= 0; k = m->next[k]) (*out)[c++] = k;
    *nout = c;
    return 0;
}

static int plan_map(mk_verify_plan *c, const mk_verify_plan *p, const pmap *m, int n)              /* c: a copy of p without the parts that belong to a page */
{
    int i, k, r = 0;
    for (i = 0; i < p->n_area && !r; i++) for (k = pmap_first(m, p->area[i].page); k >= 0 && !r; k = m->next[k]) {
        const mk_vp_area *a = &p->area[i];
        r = mk_vp_add_area(c, k, a->q, a->n, a->raster);
        if (!r && c->area[c->n_area - 1].q) mk_quads_turn(c->area[c->n_area - 1].q, a->n, m->e[k].rotate, m->w[a->page], m->h[a->page]);
    }
    for (i = 0; i < p->n_kept && !r; i++) {
        const mk_vp_kept *a = &p->kept[i];
        if (a->page < 0) { r = mk_vp_add_kept(c, a->page, a->q, a->n, a->where, a->text); continue; }
        for (k = pmap_first(m, a->page); k >= 0 && !r; k = m->next[k]) {
            r = mk_vp_add_kept(c, k, a->q, a->n, a->where, a->text);
            if (!r && c->kept[c->n_kept - 1].q) mk_quads_turn(c->kept[c->n_kept - 1].q, a->n, m->e[k].rotate, m->w[a->page], m->h[a->page]);
        }
    }
    for (i = 0; i < p->n_seg && !r; i++) for (k = pmap_first(m, p->seg[i].page); k >= 0 && !r; k = m->next[k]) {
        const mk_vp_seg *g = &p->seg[i];
        mk_quad q = {g->x0, g->y0, g->x1, g->y0, g->x0, g->y1, g->x1, g->y1};
        float b[4];
        mk_quads_turn(&q, 1, m->e[k].rotate, m->w[g->page], m->h[g->page]);
        b[0] = q.ulx < q.lrx ? q.ulx : q.lrx; b[1] = q.uly < q.lry ? q.uly : q.lry; b[2] = q.ulx < q.lrx ? q.lrx : q.ulx; b[3] = q.uly < q.lry ? q.lry : q.uly;
        r = mk_vp_add_seg(c, k, b);
    }
    for (i = 0; i < p->n_shared && !r; i++) {
        int *b = NULL, *o = NULL, nb = 0, no = 0;
        r = ints_map(m, p->shared[i].blanked, p->shared[i].nb, &b, &nb) || ints_map(m, p->shared[i].other, p->shared[i].no, &o, &no) || (nb > 0 && no > 0 && mk_vp_add_shared(c, b, nb, o, no) != 0) ? -1 : 0;
        free(b); free(o);
    }
    if (!r && p->no_text) {
        if (!(c->no_text = (unsigned char *)calloc((size_t)n + 1, 1))) return -1;
        c->n_no_text = n;
        for (i = 0; i < p->n_no_text; i++) for (k = pmap_first(m, i); k >= 0; k = m->next[k]) c->no_text[k] = p->no_text[i];
    }
    return r;
}

/* The plan for the document as it is now, and for the pages that a save is about to put in this order (e, n; NULL: as they are). A plan of its own; NULL: no memory, and nothing may be saved then. */
mk_verify_plan *mk_verify_plan_now(mk_session *s, const mk_verify_plan *p, const mk_plan_entry *e, int n)
{
    mk_verify_plan *c = mk_verify_plan_copy(p), *d;
    pmap m;
    int i, bad;
    if (!s || !c) { mk_verify_plan_free(c); return NULL; }
    kept_follow(s, c);
    if (!e) return c;
    memset(&m, 0, sizeof m);
    d = mk_verify_plan_words(c);
    bad = !d || pmap_init(&m, s, e, n) != 0;
    if (d) {
        for (i = 0; i < d->n_kept; i++) { free(d->kept[i].q); free(d->kept[i].where); free(d->kept[i].text); mk_under_free(d->kept[i].under); }
        d->n_kept = 0;
        free(d->no_text); d->no_text = NULL; d->n_no_text = 0;
        if (d->expect_pages > 0) d->expect_pages = n;
        if (!bad) bad = plan_map(d, c, &m, n) != 0;
    }
    free(m.first); free(m.next); free(m.w); free(m.h);
    mk_verify_plan_free(c);
    if (bad) { mk_verify_plan_free(d); return NULL; }
    return d;
}
