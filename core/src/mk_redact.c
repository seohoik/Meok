/* mk_redact.c: marks, glyph snapping, apply and the rasterise fallback (design 5.4, WP-1.6).
 *
 * One call, one journal operation named "redact" (so one undo restores the document until it is saved):
 *   marks  -> snap manual rectangles to whole glyphs (5.4.1), pad marks on invisible text
 *   per page: remove annotations and widgets under a mark (5.4.2) -> one /Redact annotation per mark -> pdf_redact_page with every option
 *             set (5.4.3), a second pass for the marks that also take the lines they touch -> blank the stored text of Meok stamps
 *   or, for a page that is rasterised (5.4.6): render with the marks painted black, replace the page by that one picture
 *   document: the mandatory clean-up of 5.4.4 (thumbnails, structure tree, private data), ToUnicode maps of the fonts of the redacted pages
 *   sanitise (WP-1.7, optional): mk_san_run (mk_sanitize.c) runs inside this operation after the clean-up: the checked non-page hits and the profile of 5.5
 * mk_save then subsets the fonts (needs_subset) and rewrites the whole file. Nothing here writes a file.
 *
 * What MuPDF already does and is not repeated: it builds the page's new /Resources from what the filtered content really uses, so an
 * image or font that no longer appears is gone from the page's resources (T-RED-12 proves it) and the save's garbage collection drops
 * the object when no other page uses it. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_redact.h"
#include "mk_verify.h"
#include "mk_text.h"
#include "mk_ocr.h"

typedef struct { int *v; int n, cap; } ints;

static int ints_add(ints *a, int x)                         /* 0: out of memory (1.0.3: the callers stop; a page was left out without a word) */
{
    int i;
    for (i = 0; i < a->n; i++) if (a->v[i] == x) return 1;
    if (a->n == a->cap) {
        int nc = a->cap ? a->cap * 2 : 8;
        int *nv = (int *)realloc(a->v, (size_t)nc * sizeof *nv);
        if (!nv) return 0;
        a->v = nv; a->cap = nc;
    }
    a->v[a->n++] = x;
    return 1;
}

static void ints_put(fz_context *ctx, ints *a, int x) { if (!ints_add(a, x)) fz_throw(ctx, FZ_ERROR_SYSTEM, "out of memory"); }

/* ------------------------------------------------------------------ geometry */

static fz_quad fq(const mk_quad *q)
{
    fz_quad f;
    f.ul.x = q->ulx; f.ul.y = q->uly; f.ur.x = q->urx; f.ur.y = q->ury;
    f.ll.x = q->llx; f.ll.y = q->lly; f.lr.x = q->lrx; f.lr.y = q->lry;
    return f;
}

static mk_quad quad_of_rect(float x0, float y0, float x1, float y1)
{
    mk_quad q;
    q.ulx = x0; q.uly = y0; q.urx = x1; q.ury = y0; q.llx = x0; q.lly = y1; q.lrx = x1; q.lry = y1;
    return q;
}

static fz_rect aabb(const mk_quad *q) { return fz_rect_from_quad(fq(q)); }

/* Overlap of more than eps in both directions: boxes that only share an edge do not overlap. */
static int overlap(fz_rect a, fz_rect b, float eps)
{
    return fminf(a.x1, b.x1) - fmaxf(a.x0, b.x0) > eps && fminf(a.y1, b.y1) - fmaxf(a.y0, b.y0) > eps;
}

/* The union of consecutive characters of one row, as one quad in the frame of the first character (so rotated text stays rotated). */
static mk_quad union_quad(const mk_char *c, int n)
{
    float ux = c[0].quad.urx - c[0].quad.ulx, uy = c[0].quad.ury - c[0].quad.uly, vx = c[0].quad.llx - c[0].quad.ulx, vy = c[0].quad.lly - c[0].quad.uly;
    float ul = sqrtf(ux * ux + uy * uy), vl = sqrtf(vx * vx + vy * vy), ox = c[0].quad.ulx, oy = c[0].quad.uly;
    float smin = 1e30f, smax = -1e30f, hmin = 1e30f, hmax = -1e30f;
    int i, k;
    if (ul < 1e-6f || vl < 1e-6f) {                                 /* a degenerate first box: fall back to the axis-aligned union */
        fz_rect r = fz_empty_rect;
        for (i = 0; i < n; i++) r = fz_union_rect(r, aabb(&c[i].quad));
        return quad_of_rect(r.x0, r.y0, r.x1, r.y1);
    }
    ux /= ul; uy /= ul; vx /= vl; vy /= vl;
    for (i = 0; i < n; i++) {
        const float *p = &c[i].quad.ulx;
        for (k = 0; k < 4; k++) {
            float dx = p[2 * k] - ox, dy = p[2 * k + 1] - oy, s = dx * ux + dy * uy, h = dx * vx + dy * vy;
            if (s < smin) smin = s;
            if (s > smax) smax = s;
            if (h < hmin) hmin = h;
            if (h > hmax) hmax = h;
        }
    }
    {
        mk_quad q;
        q.ulx = ox + smin * ux + hmin * vx; q.uly = oy + smin * uy + hmin * vy;
        q.urx = ox + smax * ux + hmin * vx; q.ury = oy + smax * uy + hmin * vy;
        q.llx = ox + smin * ux + hmax * vx; q.lly = oy + smin * uy + hmax * vy;
        q.lrx = ox + smax * ux + hmax * vx; q.lry = oy + smax * uy + hmax * vy;
        return q;
    }
}

/* 1.1: the box of a character without its upper and its lower quarter. The box reaches from the descender to the ascender of the font, higher than the letters, and where lines are close together a
 * rectangle drawn around one line meets the boxes of the lines above and below it, which were then blacked out as well. */
static fz_rect middle_of(const mk_quad *q)
{
    mk_quad m;
    float vx = (q->llx - q->ulx) * 0.25f, vy = (q->lly - q->uly) * 0.25f, wx = (q->lrx - q->urx) * 0.25f, wy = (q->lry - q->ury) * 0.25f;
    m.ulx = q->ulx + vx; m.uly = q->uly + vy; m.llx = q->llx - vx; m.lly = q->lly - vy;
    m.urx = q->urx + wx; m.ury = q->ury + wy; m.lrx = q->lrx - wx; m.lry = q->lry - wy;
    return aabb(&m);
}

/* Does a mark over this rectangle take this character? The one rule: snapping, removing and following a mark (mk_under.c) ask here. */
static int takes(const mk_char *c, fz_rect r)
{
    return !(c->flags & MK_CH_SYNTHETIC) && !MK_IS_TOKEN(c->cp) && overlap(aabb(&c->quad), r, 0.02f) && overlap(middle_of(&c->quad), r, 0.0f);
}

int mk_mark_takes(const mk_char *c, const mk_quad *q, int nq)
{
    int k;
    for (k = 0; k < nq; k++) if (takes(c, aabb(&q[k]))) return 1;
    return 0;
}

mk_quad mk_run_quad(const mk_char *c, int n) { return union_quad(c, n); }

/* Design 5.4.1: the full quad of every character whose box, less its upper and lower quarter, meets the rectangle by any amount (more than 0.02 pt, so that a rectangle that ends
 * exactly on a glyph boundary does not take the neighbour). One quad per run of such characters in one row. Returns the count (0 if none), -1 on
 * out of memory; *out is malloc'd. */
static int snap_chars(const mk_textpage *t, fz_rect r, mk_quad **out)
{
    int i, start = -1, n = 0, cap = 8;
    mk_quad *q = (mk_quad *)malloc((size_t)cap * sizeof *q);
    *out = q;
    if (!q) return -1;
    for (i = 0; i <= t->n; i++) {
        int hit = i < t->n && takes(&t->ch[i], r);
        if (hit && start >= 0 && t->ch[i].row == t->ch[start].row) continue;
        if (start >= 0) {
            if (n == cap) {
                mk_quad *nq = (mk_quad *)realloc(q, (size_t)cap * 2 * sizeof *q);
                if (!nq) { free(q); *out = NULL; return -1; }
                q = nq; cap *= 2; *out = q;
            }
            q[n++] = union_quad(&t->ch[start], i - start);
        }
        start = hit ? i : -1;
    }
    return n;
}

/* Marks on invisible text (an OCR layer): when every character inside the marks is invisible, the boxes grow by 15 % of their height on both
 * sides, so that they cover the picture of the word and not only the position the OCR engine guessed (5.4.1). */
static void pad_if_invisible(const mk_textpage *t, mk_quad *q, int nq)
{
    int i, k, seen = 0, vis = 0;
    for (i = 0; i < t->n && !vis; i++) {
        const mk_char *c = &t->ch[i];
        float cx = (c->quad.ulx + c->quad.lrx) * 0.5f, cy = (c->quad.uly + c->quad.lry) * 0.5f;
        if (MK_IS_TOKEN(c->cp) || (c->flags & MK_CH_SYNTHETIC)) continue;
        for (k = 0; k < nq; k++) {
            fz_rect r = aabb(&q[k]);
            if (cx >= r.x0 && cx <= r.x1 && cy >= r.y0 && cy <= r.y1) { seen++; if (!(c->flags & MK_CH_INVISIBLE)) vis = 1; break; }
        }
    }
    if (!seen || vis) return;
    for (k = 0; k < nq; k++) {
        float vx = (q[k].llx - q[k].ulx) * 0.15f, vy = (q[k].lly - q[k].uly) * 0.15f;
        q[k].ulx -= vx; q[k].uly -= vy; q[k].urx -= vx; q[k].ury -= vy;
        q[k].llx += vx; q[k].lly += vy; q[k].lrx += vx; q[k].lry += vy;
    }
}

/* WP-2.5: an invisible text layer (an OCR layer under a scan) is the engine's guess at the ink. Its words are often a little wider or narrower than the ink (another
 * font, no horizontal scaling), so a rectangle that covers the picture of a number can leave the last digit or two of the hidden word outside it, still extractable. For
 * a manual mark that touches an invisible word the whole word goes: the quad of every such word that is not wholly inside the marks is returned (a word is the run of
 * characters between two spaces in one row). The pixels under these quads are NOT touched (apply: run_text_pass); only their text is removed. *out is malloc'd. */
static int invisible_words(const mk_textpage *t, const mk_quad *q, int nq, mk_quad **out)
{
    unsigned char *done = (unsigned char *)calloc((size_t)(t->n > 0 ? t->n : 1), 1);
    int i, k, n = 0, cap = 0;
    *out = NULL;
    if (!done) return -1;
    for (i = 0; i < t->n; i++) {
        const mk_char *c = &t->ch[i];
        int hit = 0, a, b, outside = 0;
        mk_quad *nqd;
        if (done[i] || !(c->flags & MK_CH_INVISIBLE) || (c->flags & MK_CH_SYNTHETIC) || MK_IS_TOKEN(c->cp) || c->cp == ' ') continue;
        for (k = 0; k < nq && !hit; k++) hit = overlap(aabb(&c->quad), aabb(&q[k]), 0.02f);
        if (!hit) continue;
        a = b = i;
        while (a > 0 && t->ch[a - 1].row == c->row && (t->ch[a - 1].flags & MK_CH_INVISIBLE) && !(t->ch[a - 1].flags & MK_CH_SYNTHETIC) && !MK_IS_TOKEN(t->ch[a - 1].cp) && t->ch[a - 1].cp != ' ') a--;
        while (b + 1 < t->n && t->ch[b + 1].row == c->row && (t->ch[b + 1].flags & MK_CH_INVISIBLE) && !(t->ch[b + 1].flags & MK_CH_SYNTHETIC) && !MK_IS_TOKEN(t->ch[b + 1].cp) && t->ch[b + 1].cp != ' ') b++;
        for (k = a; k <= b; k++) {
            int j, in = 0;
            done[k] = 1;
            for (j = 0; j < nq && !in; j++) { fz_rect cb = aabb(&t->ch[k].quad), mb = aabb(&q[j]); in = cb.x0 >= mb.x0 - 0.02f && cb.x1 <= mb.x1 + 0.02f && cb.y0 >= mb.y0 - 0.02f && cb.y1 <= mb.y1 + 0.02f; }
            if (!in) outside = 1;
        }
        if (!outside) continue;
        if (n == cap) {
            cap = cap ? cap * 2 : 4;
            nqd = (mk_quad *)realloc(*out, (size_t)cap * sizeof **out);
            if (!nqd) { free(*out); *out = NULL; free(done); return -1; }
            *out = nqd;
        }
        (*out)[n++] = union_quad(&t->ch[a], b - a + 1);
    }
    free(done);
    return n;
}

mk_status mk_redact_snap(mk_session *s, int page, mk_rect u, mk_quad *out, int max, int *n)
{
    mk_textpage *t = NULL;
    mk_quad *q = NULL;
    int nq, i;
    mk_status st;
    float x0 = fminf(u.x0, u.x1), x1 = fmaxf(u.x0, u.x1), y0 = fminf(u.y0, u.y1), y1 = fmaxf(u.y0, u.y1);
    if (!s || !out || !n || max < 1) return MK_E_ARG;
    st = mk_text_page(s, page, MK_TEXT_NO_ALT, &t);
    if (st != MK_OK) return st;
    if (mk_fonts_require(s) != MK_OK) { mk_text_free(t); return MK_E_UNSUPPORTED; }
    nq = snap_chars(t, fz_make_rect(x0, y0, x1, y1), &q);
    mk_text_free(t);
    if (nq < 0) return mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory");
    if (nq + 1 > max) { free(q); return mk_fail(s, MK_E_ARG, "SNAP_OVERFLOW", "the rectangle touches %d runs of text but room for %d was given", nq, max - 1); }
    out[0] = quad_of_rect(x0, y0, x1, y1);
    for (i = 0; i < nq; i++) out[1 + i] = q[i];
    *n = 1 + nq;
    free(q);
    return MK_OK;
}

/* ------------------------------------------------------------------ prepared marks and the state of one run */

typedef struct { int page, vec, raster, manual, nq, hit; mk_quad *q; char *expect; mk_quad *tq; int ntq; } rd_mark;   /* tq: WP-2.5, whole words of an invisible text layer that a manual mark touches only in part (text goes, pixels stay) */

typedef struct { int page; char subtype[24]; } rd_removed;
typedef struct { int xref; ints blanked, other; } rd_shared;

typedef struct {
    mk_session *s;
    mk_progress *p;
    rd_mark *m; int nm;
    ints pages;                                   /* the pages with marks (0-based, ascending) */
    int dpi, failed0;
    int created, passes, del_annots, del_widgets, del_links, foreign_redact;
    rd_removed removed[200]; int nrem;
    ints raster;
    rd_shared *sh; int nsh;
    mk_cleanup cu;
    ints form_pages;                                                      /* 1.0.1: pages that still show the value of a field that lost a widget to a mark */
    int form_values;                                                      /* form values that went with the marked widgets */
    mk_san *san;                                  /* WP-1.7: the sanitise step that runs after the clean-up, or NULL */
    const mk_redact_opts *opt;                    /* WP-2.2: the caller's options (the sweep reads the targets, the confirmed strings and the plan from them) */
    mk_sweep_stats sweep;
    int fonts_trimmed, entries_removed, blackened, left_white, actual_keys;
    struct { int page; float b[4]; } *seg;        /* WP-2.5 rework: ink boxes of the picture characters under the marks that come from hits (for V1) */
    int nseg, segcap;
    int invisible_words;                          /* WP-2.5: words of an invisible text layer taken whole because a mark touched them in part */
    struct { int page, w, h, quality; fz_quad at; } *lossy;   /* 1.1: the JPEG and JPEG 2000 pictures under the marks as they were, for blacken_images */
    int nlossy, lossycap;
    unsigned char *no_text; int n_no_text;       /* 1.1: by page, before the marks go on: mk_ocr_no_text */
    int ocr_used;                                 /* WP-2.5: some page of this document was read by the OCR module before the marks went on (the index is stale afterwards): V10 runs */
} rd_state;

static int cmp_mark(const void *a, const void *b) { return ((const rd_mark *)a)->page - ((const rd_mark *)b)->page; }

static void free_state(rd_state *st)
{
    int i;
    for (i = 0; i < st->nm; i++) { free(st->m[i].q); free(st->m[i].expect); free(st->m[i].tq); }
    free(st->m);
    free(st->seg);
    free(st->pages.v);
    free(st->raster.v);
    free(st->form_pages.v);
    for (i = 0; i < st->nsh; i++) { free(st->sh[i].blanked.v); free(st->sh[i].other.v); }
    free(st->sh); free(st->no_text); free(st->lossy);
}

/* 1.1: the readings of a page cut a word between two characters each in its own way, a point apart or so, and the mark has the cut of one of them. A character that sticks out of the mark by up
 * to 0.6 of its height is covered as well: its box becomes one more quad. One that sticks out further is not this mark's, and the verifier says so (V1). -1 when out of memory. */
static int cover_ink(rd_mark *d, const float *bx, int nb)
{
    int b, k, n = d->nq;
    for (b = 0; b < nb; b++) {
        const float *g = &bx[4 * b];
        float most = 0.6f * (g[3] - g[1]), out = 1e9f;
        mk_quad *nq;
        for (k = 0; k < n; k++) {
            fz_rect a = aabb(&d->q[k]);
            out = fminf(out, fmaxf(fmaxf(a.x0 - g[0], g[2] - a.x1), fmaxf(a.y0 - g[1], g[3] - a.y1)));
        }
        if (out <= 0.3f || out > most) continue;
        if (!(nq = (mk_quad *)realloc(d->q, (size_t)(d->nq + 1) * sizeof *nq))) return -1;
        d->q = nq;
        nq[d->nq++] = (mk_quad){ g[0], g[1], g[2], g[1], g[0], g[3], g[2], g[3] };
    }
    return 0;
}

/* warn: an open JSON array that receives the page warnings (TEXT_UNRELIABLE, SCANNED_PAGE, PICTURE_PAGE). Returns MK_OK or the failure of reading a page. */
static mk_status prepare(mk_session *s, const mk_mark *marks, int n, rd_state *st, mk_json_out *warn)
{
    int npg = mk_page_count(s), i, k, cur = -1;
    mk_textpage *t = NULL;
    mk_status ms = MK_OK;
    st->m = (rd_mark *)calloc((size_t)(n > 0 ? n : 1), sizeof *st->m);
    if (!st->m) return mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory");
    for (i = 0; i < n; i++) {
        const mk_mark *m = &marks[i];
        rd_mark *d = &st->m[st->nm];
        if (m->page < 0 || m->page >= npg) return mk_fail(s, MK_E_ARG, "PAGE_RANGE", "mark %d is on page %d; the document has %d pages", i + 1, m->page + 1, npg);
        if (m->n_quads < 0 || (m->n_quads > 0 && !m->quads) || (m->n_quads == 0 && !m->rasterise))
            return mk_fail(s, MK_E_ARG, "USAGE", "mark %d has no area", i + 1);
        d->page = m->page; d->raster = m->rasterise != 0; d->manual = m->source_hit < 0; d->hit = m->source_hit;
        if (m->expect_gone) { d->expect = (char *)malloc(strlen(m->expect_gone) + 1); if (!d->expect) return mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory"); strcpy(d->expect, m->expect_gone); }
        d->vec = m->vector_mode == MK_VEC_TOUCHED ? MK_VEC_TOUCHED : MK_VEC_COVERED;
        d->nq = m->n_quads;
        d->q = (mk_quad *)malloc((size_t)(m->n_quads > 0 ? m->n_quads : 1) * sizeof *d->q);
        if (!d->q) return mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory");
        if (m->n_quads > 0) memcpy(d->q, m->quads, (size_t)m->n_quads * sizeof *d->q);
        st->nm++;
    }
    qsort(st->m, (size_t)st->nm, sizeof *st->m, cmp_mark);
    for (i = 0; i < st->nm && ms == MK_OK; i++) {
        rd_mark *d = &st->m[i];
        if (!ints_add(&st->pages, d->page)) { ms = mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory"); break; }
        if (d->raster && d->nq == 0) continue;
        if (cur != d->page) {                                              /* marks are sorted: one text page at a time */
            if (t) mk_text_free(t);
            t = NULL;
            cur = d->page;
            ms = mk_text_page(s, d->page, MK_TEXT_NO_ALT, &t);
            if (ms != MK_OK) break;
            if (!d->raster) mk_text_warnings_json(t, warn);
        }
        /* a manual mark (no hit behind it) is snapped: its rectangles stay, the characters they touch are added */
        if (d->manual && !d->raster) {
            int j, total = 0;
            mk_quad *add = NULL;
            for (j = 0; j < d->nq; j++) {
                mk_quad *q1 = NULL, *na;
                int c1 = snap_chars(t, aabb(&d->q[j]), &q1);
                if (c1 < 0) { ms = mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory"); break; }
                na = (mk_quad *)realloc(add, (size_t)(total + c1 + 1) * sizeof *add);
                if (!na) { free(q1); ms = mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory"); break; }
                add = na;
                memcpy(add + total, q1, (size_t)c1 * sizeof *add);
                total += c1;
                free(q1);
            }
            if (ms == MK_OK && total > 0) {
                mk_quad *nq = (mk_quad *)realloc(d->q, (size_t)(d->nq + total) * sizeof *nq);
                if (!nq) ms = mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory");
                else { memcpy(nq + d->nq, add, (size_t)total * sizeof *nq); d->q = nq; d->nq += total; }
            }
            free(add);
        }
        if (ms == MK_OK && !d->raster && d->nq > 0) pad_if_invisible(t, d->q, d->nq);
        if (ms == MK_OK && !d->manual && !d->raster && d->nq > 0) {                                  /* WP-2.5 rework: the ink slices of the picture characters that this mark names, for V1 */
            float *bx = NULL;
            int nb = mk_ocr_char_boxes(s, d->page, d->q, d->nq, d->expect, &bx), b;
            if (nb < 0 || cover_ink(d, bx, nb) < 0) ms = mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory");
            for (b = 0; b < nb && ms == MK_OK; b++) {
                if (st->nseg == st->segcap) {
                    void *ns = realloc(st->seg, (size_t)(st->segcap ? st->segcap * 2 : 64) * sizeof *st->seg);
                    if (!ns) { ms = mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory"); break; }
                    st->seg = ns; st->segcap = st->segcap ? st->segcap * 2 : 64;
                }
                st->seg[st->nseg].page = d->page; memcpy(st->seg[st->nseg].b, &bx[4 * b], 4 * sizeof(float)); st->nseg++;
            }
            free(bx);
        }
        if (ms == MK_OK && d->manual && !d->raster && d->nq > 0) {                                    /* WP-2.5: the whole of an invisible word that a manual mark touches */
            int nw = invisible_words(t, d->q, d->nq, &d->tq);
            if (nw < 0) ms = mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory");
            else d->ntq = nw;
        }
    }
    (void)k;
    if (t) mk_text_free(t);
    if (ms != MK_OK) return ms;
    if (mk_fonts_require(s) != MK_OK) return MK_E_UNSUPPORTED;               /* the pages were read first; a blind loader would hide text from the filter */
    return MK_OK;
}

/* ------------------------------------------------------------------ annotations, widgets and links under the marks (5.4.2) */

static int touches(fz_rect a, const fz_rect *rr, int nr)
{
    int i;
    for (i = 0; i < nr; i++) {
        if (overlap(a, rr[i], 0.0f)) return 1;
        if ((a.x1 - a.x0 <= 0 || a.y1 - a.y0 <= 0) && a.x0 >= rr[i].x0 && a.x1 <= rr[i].x1 && a.y0 >= rr[i].y0 && a.y1 <= rr[i].y1) return 1;
    }
    return 0;
}

static void note_removed(rd_state *st, int page, const char *sub)
{
    if (st->nrem < 200) { st->removed[st->nrem].page = page; snprintf(st->removed[st->nrem].subtype, sizeof st->removed[0].subtype, "%s", sub); st->nrem++; }
}

static int remove_under(fz_context *ctx, pdf_page *page, rd_state *st, int pageno, const fz_rect *rr, int nr)
{
    int again, removed = 0, widgets;
    for (widgets = 0; widgets < 2; widgets++) {
        do {
            pdf_annot *a;
            again = 0;
            for (a = widgets ? pdf_first_widget(ctx, page) : pdf_first_annot(ctx, page); a; a = widgets ? pdf_next_widget(ctx, a) : pdf_next_annot(ctx, a)) {
                const char *sub = pdf_dict_get_name(ctx, pdf_annot_obj(ctx, a), PDF_NAME(Subtype));
                if (sub && strcmp(sub, "Redact") == 0) continue;
                if (touches(pdf_bound_annot(ctx, a), rr, nr)) {
                    note_removed(st, pageno, sub ? sub : "?");
                    pdf_delete_annot(ctx, page, a);
                    if (widgets) st->del_widgets++; else st->del_annots++;
                    removed++; again = 1;
                    break;
                }
            }
        } while (again);
    }
    return removed;
}

static int count_subtype(fz_context *ctx, pdf_obj *page_obj, const char *want)
{
    pdf_obj *arr = pdf_dict_get(ctx, page_obj, PDF_NAME(Annots));
    int i, n = pdf_array_len(ctx, arr), c = 0;
    for (i = 0; i < n; i++) {
        const char *sub = pdf_dict_get_name(ctx, pdf_array_get(ctx, arr, i), PDF_NAME(Subtype));
        if (sub && strcmp(sub, want) == 0) c++;
    }
    return c;
}

/* ------------------------------------------------------------------ marks into /Redact annotations and the two passes (5.4.3) */

static void add_redact_annot(fz_context *ctx, pdf_page *page, const mk_quad *q, int nq)
{
    fz_quad *f = (fz_quad *)fz_malloc(ctx, (size_t)nq * sizeof *f);
    pdf_annot *a = NULL;
    int i;
    fz_var(a);
    fz_try(ctx) {
        for (i = 0; i < nq; i++) f[i] = fq(&q[i]);
        a = pdf_create_annot(ctx, page, PDF_ANNOT_REDACT);
        pdf_set_annot_quad_points(ctx, a, nq, f);
        pdf_update_annot(ctx, a);
    }
    fz_always(ctx) {
        pdf_drop_annot(ctx, a);
        fz_free(ctx, f);
    }
    fz_catch(ctx)
        fz_rethrow(ctx);
}

static int run_pass(fz_context *ctx, mk_session *s, rd_state *st, int pageno, int first, int last, int vec)
{
    pdf_page *page = pdf_load_page(ctx, s->pdf, pageno);
    pdf_redact_options o;
    mk_quad *all = NULL;                                                  /* 1.0.1: one annotation for all marks of the page. With one for each mark the time grew with the cube of the number of marks
                                                                           * (MuPDF's cost of a new object grows with the document): 50 pages with 25 marks each took half a minute */
    int i, any = 0, nq = 0;
    fz_var(page);
    fz_var(all);
    fz_try(ctx) {
        for (i = first; i < last; i++) if (st->m[i].vec == vec) nq += st->m[i].nq;
        if (nq > 0) all = (mk_quad *)fz_malloc(ctx, (size_t)nq * sizeof *all);
        for (nq = 0, i = first; i < last; i++) {
            if (st->m[i].vec != vec || st->m[i].nq == 0) continue;
            memcpy(all + nq, st->m[i].q, (size_t)st->m[i].nq * sizeof *all);
            nq += st->m[i].nq;
            st->created++;
            any = 1;
        }
        if (any) {
            add_redact_annot(ctx, page, all, nq);
            o.black_boxes = 1;                                            /* every field set: a C caller gets "none" for line art by default (B4e) */
            o.image_method = PDF_REDACT_IMAGE_PIXELS;
            o.line_art = vec == MK_VEC_TOUCHED ? PDF_REDACT_LINE_ART_REMOVE_IF_TOUCHED : PDF_REDACT_LINE_ART_REMOVE_IF_COVERED;
            o.text = PDF_REDACT_TEXT_REMOVE;
            pdf_redact_page(ctx, s->pdf, page, &o);
            st->passes++;
        }
    }
    fz_always(ctx) {
        fz_free(ctx, all);
        fz_drop_page(ctx, (fz_page *)page);
    }
    fz_catch(ctx)
        fz_rethrow(ctx);
    return any;
}

/* WP-2.5: the text-only pass for the words of an invisible layer that a manual mark touched in part (see invisible_words): their text is removed, nothing is drawn and no
 * pixel is changed. Runs after the passes that draw, on the page as they left it. */
static void run_text_pass(fz_context *ctx, mk_session *s, rd_state *st, int pageno, int first, int last)
{
    pdf_page *page;
    pdf_redact_options o;
    int i, any = 0;
    for (i = first; i < last; i++) if (st->m[i].ntq > 0) any = 1;
    if (!any) return;
    page = pdf_load_page(ctx, s->pdf, pageno);
    fz_var(page);
    fz_try(ctx) {
        for (i = first; i < last; i++) {
            if (st->m[i].ntq == 0) continue;
            add_redact_annot(ctx, page, st->m[i].tq, st->m[i].ntq);
            st->invisible_words += st->m[i].ntq;
        }
        o.black_boxes = 0;                                                /* nothing is drawn: the picture under the word's box is not part of the mark */
        o.image_method = PDF_REDACT_IMAGE_NONE;
        o.line_art = PDF_REDACT_LINE_ART_NONE;
        o.text = PDF_REDACT_TEXT_REMOVE;
        pdf_redact_page(ctx, s->pdf, page, &o);
        st->passes++;
    }
    fz_always(ctx)
        fz_drop_page(ctx, (fz_page *)page);
    fz_catch(ctx)
        fz_rethrow(ctx);
}

/* Carried item C12 (the text of a Meok stamp is stored in /MkStamp /Text): that dictionary sits in the stream dictionary of the page's own content
 * stream, and pdf_redact_page replaces the page's contents with a new stream, so on a redacted page the stored text is gone with the old stream
 * (the Form XObject carries no text). T-RED-C12 proves it with the raw scan; nothing needs doing here. */

static void blacken_images(fz_context *ctx, mk_session *s, rd_state *st, int pageno, int first, int last);

static void redact_page(fz_context *ctx, mk_session *s, rd_state *st, int pageno, int first, int last)
{
    pdf_page *page = pdf_load_page(ctx, s->pdf, pageno);
    fz_rect *rr = NULL;
    int nr = 0, i, j, links0, links1;
    rd_spans pre;
    memset(&pre, 0, sizeof pre);
    fz_var(page);
    fz_var(rr);
    fz_try(ctx) {
        for (i = first; i < last; i++) nr += st->m[i].nq;
        rr = (fz_rect *)fz_malloc(ctx, (size_t)(nr > 0 ? nr : 1) * sizeof *rr);
        for (nr = 0, i = first; i < last; i++) for (j = 0; j < st->m[i].nq; j++) rr[nr++] = aabb(&st->m[i].q[j]);
        rd_spans_before(ctx, s->pdf, page, &pre);
        st->foreign_redact += count_subtype(ctx, page->obj, "Redact");
        links0 = count_subtype(ctx, page->obj, "Link");
        remove_under(ctx, page, st, pageno, rr, nr);
    }
    fz_always(ctx) {
        fz_drop_page(ctx, (fz_page *)page);
        fz_free(ctx, rr);
    }
    fz_catch(ctx) {
        rd_spans_free(ctx, &pre);
        fz_rethrow(ctx);
    }
    run_pass(ctx, s, st, pageno, first, last, MK_VEC_COVERED);
    run_pass(ctx, s, st, pageno, first, last, MK_VEC_TOUCHED);       /* the pages are reloaded between passes: the first rewrote the contents */
    run_text_pass(ctx, s, st, pageno, first, last);
    blacken_images(ctx, s, st, pageno, first, last);
    page = pdf_load_page(ctx, s->pdf, pageno);
    fz_try(ctx) {
        links1 = count_subtype(ctx, page->obj, "Link");
        st->del_links += links0 > links1 ? links0 - links1 : 0;
        st->actual_keys += rd_strip_actualtext(ctx, s->pdf, page, &pre);
    }
    fz_always(ctx) {
        rd_spans_free(ctx, &pre);
        fz_drop_page(ctx, (fz_page *)page);
    }
    fz_catch(ctx)
        fz_rethrow(ctx);
}

/* MuPDF 1.28.7 blanks the pixels under a mark to WHITE (255; 0 in a subtractive space), not to black as its header and design 5.6 V5 say; the
 * black box that it draws over the page is what makes the page look redacted. The stored pixels are gone either way, but design 5.4.5 and T-RED-08
 * want black in the picture ("burn black pixels"), so after the passes every image that still sits under a mark is made black in the same
 * region, with MuPDF's own arithmetic (so the two regions are identical) and written back as a new image object in this page's private
 * resources. Images with a mask, and colour spaces other than gray, RGB and CMYK, stay as MuPDF left them (counted in left_white). */
/* 1.1: MuPDF writes a picture whose pixels it blanked without loss, and a colour scan of a page then takes 5 to 40 MB where its JPEG took one. A picture that was a JPEG is written as one again, on
 * the same grid of blocks and at the quality it had (70 at least), so that the rest of it changes as little as the format allows. Its pixels under the marks are black before they are encoded. */

/* The quality (libjpeg's 1 to 100) whose table for the brightness is as fine as the one in the file; 0 when there is none. */
static int jpeg_quality(const unsigned char *b, size_t n)
{
    static const unsigned char std[64] = { 16, 11, 12, 14, 12, 10, 16, 14, 13, 14, 18, 17, 16, 19, 24, 40, 26, 24, 22, 22, 24, 49, 35, 37, 29, 40, 58, 51, 61, 60, 57, 51,
                                           56, 55, 64, 72, 92, 78, 64, 68, 87, 69, 55, 56, 80, 109, 81, 87, 95, 98, 103, 104, 103, 62, 77, 113, 121, 112, 100, 120, 92, 101, 103, 99 };
    size_t i = 2;
    if (n < 4 || b[0] != 0xFF || b[1] != 0xD8) return 0;
    while (i + 4 <= n) {
        size_t len, k, e;
        if (b[i] != 0xFF) return 0;
        if (b[i + 1] == 0xFF) { i++; continue; }
        if (b[i + 1] == 0xDA) return 0;                                          /* the scan begins */
        len = ((size_t)b[i + 2] << 8) | b[i + 3]; e = i + 2 + len;
        if (len < 2 || e > n) return 0;
        for (k = i + 4; b[i + 1] == 0xDB && k < e; ) {
            int wide = b[k] >> 4, id = b[k] & 15, j, q;
            long sum = 0;
            size_t size = wide ? 128 : 64;
            if (k + 1 + size > e) return 0;
            if (id == 0) {
                for (j = 0; j < 64; j++) sum += wide ? ((long)b[k + 1 + 2 * j] << 8) | b[k + 2 + 2 * j] : b[k + 1 + j];
                for (q = 1; q < 100; q++) {
                    long scale = q < 50 ? 5000 / q : 200 - 2 * q, have = 0;
                    for (j = 0; j < 64; j++) { long x = (std[j] * scale + 50) / 100; have += x < 1 ? 1 : x > 32767 ? 32767 : x; }
                    if (have <= sum) return q;
                }
                return 100;
            }
            k += 1 + size;
        }
        i = e;
    }
    return 0;
}

/* Notes what the picture of object `xref` at `at` on page `pageno` is when it is a JPEG or a JPEG 2000 picture. */
static void note_lossy(fz_context *ctx, mk_session *s, rd_state *st, int pageno, int xref, fz_quad at)
{
    pdf_obj *o = NULL;
    fz_image *img = NULL;
    fz_var(o); fz_var(img);
    fz_try(ctx) {
        fz_compressed_buffer *cb;
        int q = 0;
        o = pdf_new_indirect(ctx, s->pdf, xref, 0);
        img = pdf_load_image(ctx, s->pdf, o);
        cb = fz_compressed_image_buffer(ctx, img);
        if (cb && cb->params.type == FZ_IMAGE_JPX) q = 90;
        else if (cb && cb->params.type == FZ_IMAGE_JPEG && cb->buffer) { unsigned char *d; size_t n = fz_buffer_storage(ctx, cb->buffer, &d); q = jpeg_quality(d, n); if (q == 0) q = 90; }
        if (q == 0) break;
        if (st->nlossy == st->lossycap) {
            int nc = st->lossycap ? st->lossycap * 2 : 32;
            void *nl = realloc(st->lossy, (size_t)nc * sizeof *st->lossy);
            if (!nl) fz_throw(ctx, FZ_ERROR_SYSTEM, "out of memory");
            st->lossy = nl; st->lossycap = nc;
        }
        st->lossy[st->nlossy].page = pageno; st->lossy[st->nlossy].w = img->w; st->lossy[st->nlossy].h = img->h;
        st->lossy[st->nlossy].quality = q < 70 ? 70 : q > 95 ? 95 : q; st->lossy[st->nlossy].at = at;
        st->nlossy++;
    }
    fz_always(ctx) { fz_drop_image(ctx, img); pdf_drop_obj(ctx, o); }
    fz_catch(ctx) { if (fz_caught(ctx) == FZ_ERROR_SYSTEM) fz_rethrow(ctx); fz_report_error(ctx); }      /* a picture that cannot be read is not our business here */
}

static int lossy_at(const rd_state *st, int pageno, int w, int h, const fz_quad *q)
{
    const float *a = &q->ul.x;
    int i, k;
    for (i = 0; i < st->nlossy; i++) {
        const float *b = &st->lossy[i].at.ul.x;
        if (st->lossy[i].page != pageno || st->lossy[i].w != w || st->lossy[i].h != h) continue;
        for (k = 0; k < 8 && fabsf(a[k] - b[k]) < 0.5f; k++) { }
        if (k == 8) return st->lossy[i].quality;
    }
    return 0;
}

/* `pix` as a JPEG picture, NULL when it cannot be one or when the black of the rectangles `r` does not come out black enough at any quality (the verifier takes 40 as black in 99 % of the pixels). */
static fz_image *as_jpeg(fz_context *ctx, fz_pixmap *pix, const fz_irect *r, int nr, int quality)
{
    int tries[4], t, nc = pix->n - pix->alpha;
    fz_image *out = NULL;
    if (pix->alpha || pix->s || !pix->colorspace || (nc != 1 && nc != 3) || pix->w > 65000 || pix->h > 65000) return NULL;
    tries[0] = quality; tries[1] = 85; tries[2] = 92; tries[3] = 97;
    for (t = 0; t < 4 && !out; t++) {
        fz_compressed_buffer *cb = NULL;
        fz_output *o = NULL;
        fz_pixmap *back = NULL;
        fz_image *img = NULL;
        if (t > 0 && tries[t] <= quality) continue;
        fz_var(cb); fz_var(o); fz_var(back); fz_var(img);
        fz_try(ctx) {
            fz_compressed_buffer *mine;
            long total = 0, bad = 0;
            int i, x, y, k;
            cb = fz_new_compressed_buffer(ctx);
            cb->buffer = fz_new_buffer(ctx, 1u << 16);
            cb->params.type = FZ_IMAGE_JPEG;
            cb->params.u.jpeg.color_transform = -1; cb->params.u.jpeg.invert_cmyk = 0;
            o = fz_new_output_with_buffer(ctx, cb->buffer);
            fz_write_pixmap_as_jpeg(ctx, o, pix, tries[t], 0);
            fz_close_output(ctx, o);
            mine = cb; cb = NULL;                                                /* the image owns it, also when the call fails */
            img = fz_new_image_from_compressed_buffer(ctx, pix->w, pix->h, 8, pix->colorspace, pix->xres, pix->yres, 0, 0, NULL, NULL, mine, NULL);
            back = fz_get_pixmap_from_image(ctx, img, NULL, NULL, NULL, NULL);
            if (back->w != pix->w || back->h != pix->h || back->n != pix->n) break;
            for (i = 0; i < nr; i++) for (y = r[i].y0; y < r[i].y1; y++) {
                const unsigned char *px = back->samples + (size_t)y * (size_t)back->stride + (size_t)r[i].x0 * (size_t)back->n;
                for (x = r[i].x0; x < r[i].x1; x++, px += back->n) { total++; for (k = 0; k < nc; k++) if (px[k] > 36) { bad++; break; } }
            }
            if (bad * 400 <= total) { out = img; img = NULL; }
        }
        fz_always(ctx) { fz_drop_output(ctx, o); fz_drop_pixmap(ctx, back); fz_drop_image(ctx, img); fz_drop_compressed_buffer(ctx, cb); }
        fz_catch(ctx) { if (fz_caught(ctx) == FZ_ERROR_SYSTEM || fz_caught(ctx) == FZ_ERROR_ABORT) fz_rethrow(ctx); fz_report_error(ctx); return NULL; }
    }
    return out;
}

static void blacken_images(fz_context *ctx, mk_session *s, rd_state *st, int pageno, int first, int last)
{
    rd_scan *sc = rd_scan_new(ctx, s->pdf, 0, 1);
    pdf_page *page = NULL;
    fz_var(page);
    fz_try(ctx) {
        int k, i, j;
        page = pdf_load_page(ctx, s->pdf, pageno);
        rd_scan_page(ctx, sc, page);
        for (k = 0; k < sc->nip; k++) {
            const rd_iplace *pl = &sc->ip[k];
            fz_image *img = NULL;
            fz_pixmap *pix = NULL, *orig = NULL;
            pdf_obj *obj;
            fz_irect *done = NULL;
            int any = 0, skipped = 0, ndone = 0, nmax = 0;
            if (!pl->xo || pl->xref == 0) continue;
            obj = pdf_dict_gets(ctx, pl->xo, pl->name);
            fz_var(img); fz_var(pix); fz_var(orig); fz_var(done);
            for (i = first; i < last; i++) nmax += st->m[i].nq;
            fz_try(ctx) {
                fz_matrix inv;
                int w, h;
                img = pdf_load_image(ctx, s->pdf, obj);
                if (img->mask || img->imagemask) { skipped = 1; break; }
                orig = fz_get_pixmap_from_image(ctx, img, NULL, NULL, NULL, NULL);
                done = (fz_irect *)fz_malloc(ctx, (size_t)(nmax > 0 ? nmax : 1) * sizeof *done);
                w = orig->w; h = orig->h;
                inv = fz_post_scale(fz_invert_matrix(pl->ctm), (float)w, (float)h);
                for (i = first; i < last; i++) for (j = 0; j < st->m[i].nq; j++) {
                    fz_quad mqd = fq(&st->m[i].q[j]);
                    fz_irect r;
                    int x, y, n, kk, black_k;
                    if (!fz_is_quad_intersecting_quad(pl->q, mqd)) continue;
                    if (!pix) {
                        enum fz_colorspace_type ty = fz_colorspace_type(ctx, orig->colorspace);
                        if (ty != FZ_COLORSPACE_GRAY && ty != FZ_COLORSPACE_RGB && ty != FZ_COLORSPACE_CMYK) { skipped = 1; break; }
                        pix = fz_clone_pixmap(ctx, orig);
                    }
                    n = pix->n - pix->alpha;
                    black_k = fz_colorspace_is_subtractive(ctx, pix->colorspace);
                    r = fz_round_rect(fz_transform_rect(fz_rect_from_quad(mqd), inv));
                    r.x0 = fz_clampi(r.x0, 0, w); r.x1 = fz_clampi(r.x1, 0, w);
                    r.y1 = fz_clampi(h - r.y1, 0, h); r.y0 = fz_clampi(h - r.y0, 0, h);
                    for (y = r.y1; y < r.y0; y++) for (x = r.x0; x < r.x1; x++) {
                        unsigned char *px = &pix->samples[(size_t)y * (size_t)pix->stride + (size_t)x * (size_t)pix->n];
                        for (kk = 0; kk < n; kk++) px[kk] = (black_k && kk == n - 1) ? 255 : 0;
                        if (pix->alpha) px[n] = 255;
                        any = 1;
                    }
                    done[ndone].x0 = r.x0; done[ndone].x1 = r.x1; done[ndone].y0 = r.y1; done[ndone].y1 = r.y0; ndone++;
                }
                if (skipped) break;
                if (any) {
                    int quality = lossy_at(st, pageno, w, h, &pl->q);
                    fz_image *ni = quality > 0 ? as_jpeg(ctx, pix, done, ndone, quality) : NULL;
                    if (!ni) ni = fz_new_image_from_pixmap(ctx, pix, NULL);
                    pdf_obj *no = NULL;
                    fz_var(no);
                    fz_try(ctx) { no = pdf_add_image(ctx, s->pdf, ni); pdf_dict_puts(ctx, pl->xo, pl->name, no); st->blackened++; }
                    fz_always(ctx) { pdf_drop_obj(ctx, no); fz_drop_image(ctx, ni); }
                    fz_catch(ctx) fz_rethrow(ctx);
                }
            }
            fz_always(ctx) { fz_drop_pixmap(ctx, pix); fz_drop_pixmap(ctx, orig); fz_drop_image(ctx, img); fz_free(ctx, done); }
            fz_catch(ctx) fz_rethrow(ctx);
            if (skipped) st->left_white++;
        }
    }
    fz_always(ctx) {
        fz_drop_page(ctx, (fz_page *)page);
        rd_scan_free(ctx, sc);
    }
    fz_catch(ctx)
        fz_rethrow(ctx);
}

/* ------------------------------------------------------------------ the rasterise fallback (5.4.6) */

static int in_quad(const fz_quad *q, float x, float y)
{
    const fz_point *p[4] = { &q->ul, &q->ur, &q->lr, &q->ll };
    int i, pos = 0, neg = 0;
    for (i = 0; i < 4; i++) {
        const fz_point *a = p[i], *b = p[(i + 1) & 3];
        float c = (b->x - a->x) * (y - a->y) - (b->y - a->y) * (x - a->x);
        if (c > 0) pos = 1; else if (c < 0) neg = 1;
    }
    return !(pos && neg);
}

/* A pixel is painted black when the quad reaches it: its centre, or the centre of any of the eight pixels around it, lies inside. A mark's box in the picture is
 * then never narrower than the mark, so a viewer that scales the picture does not leave grey rims inside the mark (found by WP-2.2: V4 read 95 % on a scaled page). */
static int near_quad(const fz_quad *q, float x, float y)
{
    int dx, dy;
    for (dy = -1; dy <= 1; dy++)
        for (dx = -1; dx <= 1; dx++)
            if (in_quad(q, x + (float)dx, y + (float)dy)) return 1;
    return 0;
}

static void rasterise_page(fz_context *ctx, mk_session *s, rd_state *st, int pageno, int first, int last)
{
    pdf_page *page = pdf_load_page(ctx, s->pdf, pageno);
    fz_pixmap *pix = NULL, *gray = NULL;
    fz_image *img = NULL;
    pdf_obj *imgobj = NULL, *res = NULL, *xo, *cont = NULL;
    fz_buffer *buf = NULL;
    static const char *const drop[] = { "TrimBox", "BleedBox", "ArtBox", "UserUnit", "Annots", "Group", "AA", "B", "Thumb", "PieceInfo", "Metadata", "StructParents", "LastModified", "Tabs", NULL };
    fz_var(pix); fz_var(gray); fz_var(img); fz_var(imgobj); fz_var(res); fz_var(cont); fz_var(buf); fz_var(page);
    fz_try(ctx) {
        float zoom = (float)st->dpi / 72.0f, w, h;
        fz_rect bounds = fz_bound_page(ctx, (fz_page *)page);
        int i, j, x, y, grey = 1;
        unsigned char *px;
        fz_pixmap *use;
        char op[160];
        w = bounds.x1 - bounds.x0; h = bounds.y1 - bounds.y0;
        pix = fz_new_pixmap_from_page(ctx, (fz_page *)page, fz_scale(zoom, zoom), fz_device_rgb(ctx), 0);
        for (i = first; i < last; i++) {
            for (j = 0; j < st->m[i].nq; j++) {
                fz_quad q = fz_transform_quad(fq(&st->m[i].q[j]), fz_scale(zoom, zoom));
                fz_rect r = fz_rect_from_quad(q);
                int x0 = (int)floorf(r.x0) - pix->x - 1, x1 = (int)ceilf(r.x1) - pix->x + 1, y0 = (int)floorf(r.y0) - pix->y - 1, y1 = (int)ceilf(r.y1) - pix->y + 1;
                if (x0 < 0) x0 = 0;
                if (y0 < 0) y0 = 0;
                if (x1 > pix->w) x1 = pix->w;
                if (y1 > pix->h) y1 = pix->h;
                for (y = y0; y < y1; y++) {
                    px = pix->samples + (size_t)y * (size_t)pix->stride;
                    for (x = x0; x < x1; x++)
                        if (near_quad(&q, (float)(x + pix->x) + 0.5f, (float)(y + pix->y) + 0.5f)) memset(px + (size_t)x * (size_t)pix->n, 0, (size_t)pix->n);
                }
            }
        }
        for (y = 0; y < pix->h && grey; y++) {
            px = pix->samples + (size_t)y * (size_t)pix->stride;
            for (x = 0; x < pix->w; x++, px += pix->n) if (px[0] != px[1] || px[1] != px[2]) { grey = 0; break; }
        }
        use = pix;
        if (grey) { gray = fz_convert_pixmap(ctx, pix, fz_device_gray(ctx), NULL, NULL, fz_default_color_params, 0); use = gray; }
        img = fz_new_image_from_pixmap(ctx, use, NULL);
        imgobj = pdf_add_image(ctx, s->pdf, img);
        res = pdf_new_dict(ctx, s->pdf, 1);
        xo = pdf_dict_put_dict(ctx, res, PDF_NAME(XObject), 1);
        pdf_dict_puts(ctx, xo, "MkRaster", imgobj);
        pdf_dict_put(ctx, page->obj, PDF_NAME(Resources), res);
        snprintf(op, sizeof op, "q %g 0 0 %g 0 0 cm /MkRaster Do Q\n", w, h);
        buf = fz_new_buffer_from_copied_data(ctx, (const unsigned char *)op, strlen(op));
        cont = pdf_add_stream(ctx, s->pdf, buf, NULL, 0);
        pdf_dict_put(ctx, page->obj, PDF_NAME(Contents), cont);
        pdf_dict_put_drop(ctx, page->obj, PDF_NAME(MediaBox), pdf_new_rect(ctx, s->pdf, fz_make_rect(0, 0, w, h)));
        pdf_dict_put_drop(ctx, page->obj, PDF_NAME(CropBox), pdf_new_rect(ctx, s->pdf, fz_make_rect(0, 0, w, h)));
        pdf_dict_put_int(ctx, page->obj, PDF_NAME(Rotate), 0);
        for (i = 0; drop[i]; i++) pdf_dict_dels(ctx, page->obj, drop[i]);
        ints_put(ctx, &st->raster, pageno);
    }
    fz_always(ctx) {
        fz_drop_buffer(ctx, buf);
        pdf_drop_obj(ctx, cont); pdf_drop_obj(ctx, res); pdf_drop_obj(ctx, imgobj);
        fz_drop_image(ctx, img);
        fz_drop_pixmap(ctx, gray);
        fz_drop_pixmap(ctx, pix);
        fz_drop_page(ctx, (fz_page *)page);
    }
    fz_catch(ctx)
        fz_rethrow(ctx);
}

/* ------------------------------------------------------------------ shared images (the data behind V6, design 5.6) */

static void walk_res(fz_context *ctx, pdf_obj *page, pdf_obj *page_res, const rd_shared *sh, int nsh, unsigned char *found)
{
    mk_reswalk w;
    pdf_obj *res;
    memset(&w, 0, sizeof w);
    fz_try(ctx) {
        mk_reswalk_push(ctx, &w, page, page_res, 0);
        while ((res = mk_reswalk_next(ctx, &w, NULL, NULL)) != NULL) {
            pdf_obj *xo = pdf_dict_get(ctx, res, PDF_NAME(XObject));
            int i, k, n = pdf_dict_len(ctx, xo);
            for (i = 0; i < n; i++) {
                pdf_obj *x = pdf_dict_get_val(ctx, xo, i);
                int num = pdf_to_num(ctx, x);
                for (k = 0; k < nsh; k++) if (sh[k].xref == num) found[k] = 1;
                if (pdf_name_eq(ctx, pdf_dict_get(ctx, x, PDF_NAME(Subtype)), PDF_NAME(Form))) mk_reswalk_push(ctx, &w, x, pdf_dict_get(ctx, x, PDF_NAME(Resources)), 0);
            }
        }
    }
    fz_always(ctx) mk_reswalk_drop(ctx, &w);
    fz_catch(ctx) fz_rethrow(ctx);
}

/* For every image that sits under a mark: which other pages draw the same object. MuPDF blanks a private copy on the marked page; the
 * original keeps its pixels wherever else it is used (5.4.5), and the report must say where. Runs before the pages change. */
static void find_shared(fz_context *ctx, mk_session *s, rd_shared *sh, int nsh)
{
    int np = pdf_count_pages(ctx, s->pdf), p, k;
    unsigned char *found = (unsigned char *)fz_calloc(ctx, (size_t)nsh + 1, 1);
    fz_try(ctx) {
        for (p = 0; p < np; p++) {
            pdf_obj *po = pdf_lookup_page_obj(ctx, s->pdf, p);
            memset(found, 0, (size_t)nsh);
            walk_res(ctx, po, pdf_dict_get_inheritable(ctx, po, PDF_NAME(Resources)), sh, nsh, found);
            for (k = 0; k < nsh; k++) {
                int b, isb = 0;
                if (!found[k]) continue;
                for (b = 0; b < sh[k].blanked.n; b++) if (sh[k].blanked.v[b] == p) isb = 1;
                if (!isb) ints_put(ctx, &sh[k].other, p);
            }
        }
    }
    fz_always(ctx)
        fz_free(ctx, found);
    fz_catch(ctx)
        fz_rethrow(ctx);
}

/* ------------------------------------------------------------------ mandatory clean-up (5.4.4) */

static int cleanup_key(fz_context *ctx, pdf_obj *dict, const char *key, int apply)
{
    if (!pdf_dict_gets(ctx, dict, key)) return 0;
    if (apply) pdf_dict_dels(ctx, dict, key);
    return 1;
}

void mk_redact_cleanup(fz_context *ctx, pdf_document *doc, mk_cleanup *c, int apply)
{
    pdf_obj *root = pdf_dict_get(ctx, pdf_trailer(ctx, doc), PDF_NAME(Root));
    int i, n = pdf_count_pages(ctx, doc);
    memset(c, 0, sizeof *c);
    c->struct_tree = cleanup_key(ctx, root, "StructTreeRoot", apply);
    c->mark_info = cleanup_key(ctx, root, "MarkInfo", apply);
    c->piece_cat = cleanup_key(ctx, root, "PieceInfo", apply);
    rd_forms_unshown(ctx, doc, apply, &c->form_values, &c->xfa);
    for (i = 0; i < n; i++) {
        pdf_obj *po = pdf_lookup_page_obj(ctx, doc, i);
        c->thumbs += cleanup_key(ctx, po, "Thumb", apply);
        c->piece_pages += cleanup_key(ctx, po, "PieceInfo", apply);
        c->page_meta += cleanup_key(ctx, po, "Metadata", apply);
        c->last_mod += cleanup_key(ctx, po, "LastModified", apply);
        c->struct_parents += cleanup_key(ctx, po, "StructParents", apply);
    }
    /* Images and forms carry the same kinds of private data as pages (XMP of a photo, an authoring tool's /PieceInfo); a page redaction keeps them, and nothing else removes them (WP-2.2). */
    for (i = 1, n = pdf_xref_len(ctx, doc); i < n; i++) {
        pdf_obj *o = NULL;
        int is_x;
        fz_var(o);
        if (!pdf_obj_num_is_stream(ctx, doc, i)) continue;
        fz_try(ctx) {
            o = pdf_load_object(ctx, doc, i);
            is_x = pdf_name_eq(ctx, pdf_dict_get(ctx, o, PDF_NAME(Subtype)), PDF_NAME(Image)) || pdf_name_eq(ctx, pdf_dict_get(ctx, o, PDF_NAME(Subtype)), PDF_NAME(Form));
            if (is_x) c->xobj_meta += cleanup_key(ctx, o, "Metadata", apply) + cleanup_key(ctx, o, "PieceInfo", apply);
        }
        fz_always(ctx) pdf_drop_obj(ctx, o);
        fz_catch(ctx) fz_rethrow(ctx);
    }
}

/* ------------------------------------------------------------------ the operation */

/* WP-4.6 (C146 / R2): re-encode surviving non-image, non-ObjStm, non-XRef streams that use multi-filter chains, non-Flate filters or /DecodeParms so that
 * saved redacted documents normalise them to single /FlateDecode (defence in depth alongside V8 MuPDF stream decoding). */
static void reencode_non_flate_streams(fz_context *ctx, pdf_document *doc)
{
    int num, n = pdf_xref_len(ctx, doc);
    for (num = 1; num < n; num++) {
        pdf_obj *o = NULL;
        fz_buffer *buf = NULL;
        fz_var(o); fz_var(buf);
        if (!pdf_obj_num_is_stream(ctx, doc, num)) continue;
        fz_try(ctx) {
            pdf_obj *ty, *st, *flt, *dp;
            int need;
            o = pdf_load_object(ctx, doc, num);
            if (!o || !pdf_is_dict(ctx, o)) break;
            ty = pdf_dict_get(ctx, o, PDF_NAME(Type));
            st = pdf_dict_get(ctx, o, PDF_NAME(Subtype));
            if ((ty && (pdf_name_eq(ctx, ty, PDF_NAME(ObjStm)) || pdf_name_eq(ctx, ty, PDF_NAME(XRef)))) ||
                (st && (pdf_name_eq(ctx, st, PDF_NAME(Type1C)) || pdf_name_eq(ctx, st, PDF_NAME(CIDFontType0C)) || pdf_name_eq(ctx, st, PDF_NAME(OpenType))))) break;
            flt = pdf_dict_get(ctx, o, PDF_NAME(Filter));
            dp = pdf_dict_get(ctx, o, PDF_NAME(DecodeParms));
            need = pdf_is_array(ctx, flt) || (pdf_is_name(ctx, flt) && !pdf_name_eq(ctx, flt, PDF_NAME(FlateDecode))) || dp != NULL;
            if (st && pdf_name_eq(ctx, st, PDF_NAME(Image))) {
                /* WP-4.G (RR-2): a stream that claims to be an image is re-encoded like any other when it is filtered by general-purpose filters only and by more than one Flate layer or by something
                 * other than Flate (ASCII85, LZW, run-length ...): no chain is left in the saved file that only a decoder of several steps reads. A single Flate with /DecodeParms (the
                 * predictor of a PNG-style picture) stays as it is: re-encoding would drop the predictor and swell every picture of the document; the verifier decodes it (V8) instead. */
                if (!mk_chain_general(ctx, flt) || (pdf_is_name(ctx, flt) && pdf_name_eq(ctx, flt, PDF_NAME(FlateDecode)))) break;
                if (pdf_is_array(ctx, flt) && pdf_array_len(ctx, flt) == 1 && pdf_name_eq(ctx, pdf_array_get(ctx, flt, 0), PDF_NAME(FlateDecode))) break;
            }
            if (!need) break;
            buf = pdf_load_stream_number(ctx, doc, num);
            if (buf) pdf_update_stream(ctx, doc, o, buf, 0);
        }
        fz_always(ctx) { fz_drop_buffer(ctx, buf); pdf_drop_obj(ctx, o); }
        fz_catch(ctx) { /* unreadable stream is left untouched so V8 fails closed on it */ }
    }
}

static void form_shared(fz_context *ctx, void *arg, int page)
{
    ints_put(ctx, &((rd_state *)arg)->form_pages, page);
}

static void rd_op(fz_context *ctx, mk_session *s, void *arg)
{
    rd_state *st = (rd_state *)arg;
    rd_forms *forms = NULL;
    pdf_document *doc = s->pdf;
    rd_scan *before = NULL, *after = NULL;
    int pi, i, k, np;
    fz_var(before); fz_var(after); fz_var(forms);
    fz_try(ctx) {
        forms = rd_forms_before(ctx, doc);
        before = rd_scan_new(ctx, doc, 1, 1);
        /* 1. what the marked pages show now: fonts with a ToUnicode map, and the images under the marks */
        for (pi = 0, i = 0; pi < st->pages.n; pi++) {
            int pageno = st->pages.v[pi], first = i, last, ip0 = before->nip;
            pdf_page *page;
            while (i < st->nm && st->m[i].page == pageno) i++;
            last = i;
            page = pdf_load_page(ctx, doc, pageno);
            fz_try(ctx) rd_scan_page(ctx, before, page);
            fz_always(ctx) fz_drop_page(ctx, (fz_page *)page);
            fz_catch(ctx) fz_rethrow(ctx);
            for (k = ip0; k < before->nip; k++) {
                int m, j, hit = 0, sidx = -1;
                fz_rect pr = fz_rect_from_quad(before->ip[k].q);
                if (before->ip[k].xref == 0) continue;
                for (m = first; m < last && !hit; m++) for (j = 0; j < st->m[m].nq; j++) if (overlap(pr, aabb(&st->m[m].q[j]), 0.0f)) { hit = 1; break; }
                if (!hit) continue;
                note_lossy(ctx, s, st, pageno, before->ip[k].xref, before->ip[k].q);
                for (j = 0; j < st->nsh; j++) if (st->sh[j].xref == before->ip[k].xref) sidx = j;
                if (sidx < 0) {
                    rd_shared *ns = (rd_shared *)realloc(st->sh, (size_t)(st->nsh + 1) * sizeof *ns);
                    if (!ns) fz_throw(ctx, FZ_ERROR_SYSTEM, "out of memory");
                    st->sh = ns; sidx = st->nsh++;
                    memset(&st->sh[sidx], 0, sizeof st->sh[sidx]);
                    st->sh[sidx].xref = before->ip[k].xref;
                }
                ints_put(ctx, &st->sh[sidx].blanked, pageno);
            }
        }
        if (st->nsh > 0) find_shared(ctx, s, st->sh, st->nsh);
        /* 2. the pages */
        for (pi = 0, i = 0; pi < st->pages.n; pi++) {
            int pageno = st->pages.v[pi], first = i, last, raster = 0;
            while (i < st->nm && st->m[i].page == pageno) { raster |= st->m[i].raster; i++; }
            last = i;
            if (st->p) { if (st->p->abort) fz_throw(ctx, FZ_ERROR_ABORT, "cancelled"); st->p->progress = pi; st->p->progress_max = st->pages.n; }
            if (raster) rasterise_page(ctx, s, st, pageno, first, last);
            else redact_page(ctx, s, st, pageno, first, last);
            mk_mark_changed(s, pageno);
        }
        st->form_values = rd_forms_lost(ctx, s, forms, form_shared, st);
        /* 3. the clean-up that every redaction needs */
        mk_redact_cleanup(ctx, doc, &st->cu, 1);
        reencode_non_flate_streams(ctx, doc);
        if (st->san) mk_san_run(ctx, s, st->san, &st->cu, st->del_annots + st->del_widgets + st->del_links + st->form_values);                  /* 5: the optional sanitise profile, in the same operation (5.4) */
        /* 3b. the sweep (WP-2.2): every confirmed string in every object that is not a content stream, one place, whatever the sanitise profile */
        {
            mk_sweep_list l;
            mk_sweep_in in;
            memset(&l, 0, sizeof l);
            fz_try(ctx) {
                for (k = 0; k < st->nm; k++) if (mk_sweep_list_add(&l, st->m[k].expect) != 0) fz_throw(ctx, FZ_ERROR_SYSTEM, "out of memory");
                if (st->opt && mk_sweep_list_add_opts(&l, st->opt->san) != 0) fz_throw(ctx, FZ_ERROR_SYSTEM, "out of memory");
                for (k = 0; st->opt && k < st->opt->n_confirm; k++) if (mk_sweep_list_add(&l, st->opt->confirm[k]) != 0) fz_throw(ctx, FZ_ERROR_SYSTEM, "out of memory");
                in.strings = (const char *const *)l.s; in.n = l.n;
                in.plan = st->opt && st->opt->plan_out ? *st->opt->plan_out : NULL;                   /* the kept entries of a plan that the caller has already begun */
                mk_sweep_run(ctx, doc, &in, &st->sweep);
            }
            fz_always(ctx) mk_sweep_list_free(&l);
            fz_catch(ctx) fz_rethrow(ctx);
        }
        /* 4. fonts: the ToUnicode map of every font of a redacted page holds only what the whole document still shows */
        if (before->nfu > 0) {
            after = rd_scan_new(ctx, doc, 1, 0);
            np = pdf_count_pages(ctx, doc);
            for (k = 0; k < np; k++) {
                pdf_page *page = pdf_load_page(ctx, doc, k);
                fz_try(ctx) rd_scan_page(ctx, after, page);
                fz_always(ctx) fz_drop_page(ctx, (fz_page *)page);
                fz_catch(ctx) fz_rethrow(ctx);
            }
            rd_scan_protect(ctx, after);
            st->fonts_trimmed = rd_trim_tounicode(ctx, doc, before, after, &st->entries_removed);
        }
        if (s->diag.fonts.cjk_failed > st->failed0) fz_throw(ctx, FZ_ERROR_ARGUMENT, "FONT_LOADER_UNAVAILABLE");
    }
    fz_always(ctx) {
        rd_scan_free(ctx, before);
        rd_scan_free(ctx, after);
        rd_forms_free(ctx, forms);
    }
    fz_catch(ctx)
        fz_rethrow(ctx);
}

/* ------------------------------------------------------------------ result document */

static void write_ints(mk_json_out *j, const char *key, const ints *a)
{
    int i;
    mk_json_key(j, key);
    mk_json_begin_array(j);
    for (i = 0; i < a->n; i++) mk_json_int(j, a->v[i] + 1);          /* 1-based, as a person reads page numbers */
    mk_json_end_array(j);
}

static int cmp_int(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }

static void append_warnings(mk_json_out *w, const rd_state *st)
{
    int i;
    if (st->form_pages.n > 0) {
        mk_json_begin_object(w);
        mk_json_kstr(w, "code", "FORM_VALUE_SHARED");
        write_ints(w, "pages", &st->form_pages);
        mk_json_kstr(w, "message", "A form field under a mark is also shown on these pages, so its value stays in the file. Mark those places too.");
        mk_json_end_object(w);
    }
    for (i = 0; i < st->nsh; i++) {
        if (st->sh[i].other.n == 0) continue;
        mk_json_begin_object(w);
        mk_json_kstr(w, "code", "IMAGE_SHARED");
        mk_json_kint(w, "object", st->sh[i].xref);
        write_ints(w, "pages", &st->sh[i].other);
        mk_json_kstr(w, "message", "An image under a mark is also used on other pages, where it keeps its pixels. Mark those places too, or rasterise those pages.");
        mk_json_end_object(w);
    }
    if (st->foreign_redact > 0) {
        mk_json_begin_object(w);
        mk_json_kstr(w, "code", "EXISTING_REDACT_ANNOTS");
        mk_json_kint(w, "count", st->foreign_redact);
        mk_json_kstr(w, "message", "The file already had Redact annotations on these pages; MuPDF applied them together with the new marks.");
        mk_json_end_object(w);
    }
}

/* warn_json: a finished JSON array of warnings (page warnings and the ones above). */
static void write_result(mk_json_out *j, rd_state *st, const char *warn_json)
{
    int i;
    for (i = 0; i < st->nsh; i++) { qsort(st->sh[i].blanked.v, (size_t)st->sh[i].blanked.n, sizeof(int), cmp_int); qsort(st->sh[i].other.v, (size_t)st->sh[i].other.n, sizeof(int), cmp_int); }
    mk_json_begin_object(j);
    mk_json_kint(j, "marks", st->nm);
    mk_json_key(j, "marks_detail");                                  /* the quads that went to MuPDF, after snapping and padding: the verifier's input (5.6) */
    mk_json_begin_array(j);
    for (i = 0; i < st->nm && i < 2000; i++) {
        int k;
        mk_json_begin_object(j);
        mk_json_kint(j, "page", st->m[i].page + 1);
        mk_json_kint(j, "hit", st->m[i].hit);
        mk_json_kstr(j, "vector", st->m[i].vec == MK_VEC_TOUCHED ? "touched" : "covered");
        mk_json_kbool(j, "rasterise", st->m[i].raster);
        if (st->m[i].expect) mk_json_kstr(j, "expect_gone", st->m[i].expect);
        mk_json_key(j, "quads");
        mk_json_begin_array(j);
        for (k = 0; k < st->m[i].nq; k++) {
            const float *f = &st->m[i].q[k].ulx;
            int c;
            mk_json_begin_array(j);
            for (c = 0; c < 8; c++) mk_json_num(j, floor((double)f[c] * 1000.0 + 0.5) / 1000.0);
            mk_json_end_array(j);
        }
        mk_json_end_array(j);
        mk_json_end_object(j);
    }
    mk_json_end_array(j);
    write_ints(j, "pages", &st->pages);
    mk_json_kint(j, "passes", st->passes);
    mk_json_kint(j, "annots_created", st->created);                       /* the marks: since 1.0.1 those of a page share one annotation */
    mk_json_key(j, "removed");
    mk_json_begin_object(j);
    mk_json_kint(j, "annotations", st->del_annots);
    mk_json_kint(j, "widgets", st->del_widgets);
    mk_json_kint(j, "links", st->del_links);
    mk_json_kint(j, "form_values", st->form_values);
    mk_json_key(j, "items");
    mk_json_begin_array(j);
    for (i = 0; i < st->nrem; i++) { mk_json_begin_object(j); mk_json_kint(j, "page", st->removed[i].page + 1); mk_json_kstr(j, "subtype", st->removed[i].subtype); mk_json_end_object(j); }
    mk_json_end_array(j);
    mk_json_end_object(j);
    mk_json_kint(j, "images_blackened", st->blackened);
    mk_json_kint(j, "invisible_words", st->invisible_words);                    /* WP-2.5: words of an invisible text layer removed whole because a mark touched them in part */
    mk_json_kint(j, "images_left_white", st->left_white);
    mk_json_key(j, "images");
    mk_json_begin_array(j);
    for (i = 0; i < st->nsh; i++) {
        mk_json_begin_object(j);
        mk_json_kint(j, "object", st->sh[i].xref);
        write_ints(j, "blanked_pages", &st->sh[i].blanked);
        write_ints(j, "other_pages", &st->sh[i].other);
        mk_json_end_object(j);
    }
    mk_json_end_array(j);
    write_ints(j, "rasterised", &st->raster);
    mk_json_key(j, "cleanup");
    mk_json_begin_object(j);
    mk_json_kint(j, "thumbnails", st->cu.thumbs);
    mk_json_kbool(j, "structure_tree", st->cu.struct_tree);
    mk_json_kbool(j, "mark_info", st->cu.mark_info);
    mk_json_kint(j, "piece_info", st->cu.piece_pages + st->cu.piece_cat);
    mk_json_kint(j, "page_metadata", st->cu.page_meta);
    mk_json_kint(j, "last_modified", st->cu.last_mod);
    mk_json_kint(j, "struct_parents", st->cu.struct_parents);
    mk_json_kint(j, "xobject_private", st->cu.xobj_meta);
    mk_json_kint(j, "form_values_unshown", st->cu.form_values);
    mk_json_kbool(j, "xfa", st->cu.xfa);
    mk_json_kint(j, "actualtext_keys", st->actual_keys);
    mk_json_kint(j, "tounicode_fonts", st->fonts_trimmed);
    mk_json_kint(j, "tounicode_entries_removed", st->entries_removed);
    mk_json_end_object(j);
    mk_sweep_stats_json(j, &st->sweep);
    mk_json_key(j, "warnings");
    mk_json_raw(j, warn_json);
    mk_json_end_object(j);
}

/* Decision 0006: the whole-document font subset of a save is defence in depth after a redaction, never the removal (pdf_redact_page removes the
 * glyphs from the content), and it must never be called by this file or with a page list. This is the one place that asks for it; the lead
 * switches it to the guarded request (skipped, with FONT_SUBSET_SKIPPED, when a page font is also reachable from patterns, soft masks, Type 3
 * resources or AcroForm /DR) when the guard from work package 1.12 is merged. */
/* Decision 0006: the guarded whole-document subset (skipped when a font is also reachable from places MuPDF does not analyse). */
static void mk_redact_request_subset(mk_session *s) { mk_request_doc_subset(s); }

/* ------------------------------------------------------------------ public */

/* The plan for the verifier (design 5.6, WP-1.8): the quads that went to MuPDF (snapped and padded), the strings that must be gone, the images that other pages still draw,
 * the sanitise items and targets, and the clean-up. Added to *out when it already holds a plan (the CLI keeps its "kept by choice" entries there). */
static mk_status build_plan(mk_session *s, const rd_state *st, const mk_sanitize_opts *san, struct mk_verify_plan **out)
{
    struct mk_verify_plan *pl = *out;
    int i, own = 0;
    if (!pl) { pl = mk_verify_plan_new(); own = 1; }
    if (!pl) return mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory");
    for (i = 0; i < st->nm; i++) {
        const rd_mark *m = &st->m[i];
        if (mk_vp_add_area(pl, m->page, m->q, m->nq, m->raster) != 0 || (m->expect && m->expect[0] && mk_vp_add_expect(pl, m->expect, "") < 0)) goto oom;
    }
    for (i = 0; i < st->nseg; i++) if (mk_vp_add_seg(pl, st->seg[i].page, st->seg[i].b) != 0) goto oom;
    for (i = 0; i < st->nsh; i++) if (mk_vp_add_shared(pl, st->sh[i].blanked.v, st->sh[i].blanked.n, st->sh[i].other.v, st->sh[i].other.n) != 0) goto oom;
    if (mk_vp_from_sanitize(pl, san) != 0) goto oom;
    mk_verify_plan_options(pl, mk_page_count(s), 1);
    if (st->ocr_used) mk_verify_plan_set_ocr(pl, 1);
    if (st->no_text && pl->n_no_text != st->n_no_text) {
        free(pl->no_text); pl->n_no_text = 0;
        if (!(pl->no_text = (unsigned char *)calloc((size_t)st->n_no_text, 1))) goto oom;
        pl->n_no_text = st->n_no_text;
    }
    for (i = 0; i < st->n_no_text && st->no_text; i++) pl->no_text[i] |= st->no_text[i];
    *out = pl;
    return MK_OK;
oom:
    if (own) mk_verify_plan_free(pl);
    return mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory");
}

mk_status mk_redact_apply_ex(mk_session *s, const mk_mark *marks, int n, const mk_redact_opts *o, mk_json_out *result, mk_progress *p)
{
    rd_state st;
    mk_json_out warn;
    mk_status ms;
    if (!s || (n > 0 && !marks)) return MK_E_ARG;
    if (n <= 0) return mk_fail(s, MK_E_ARG, "USAGE", "no marks were given");
    memset(&st, 0, sizeof st);
    st.s = s; st.p = p; st.opt = o;
    st.dpi = o && o->raster_dpi > 0 ? o->raster_dpi : 200;
    if (st.dpi < 72 || st.dpi > 600) return mk_fail(s, MK_E_ARG, "USAGE", "the rasterise resolution must be 72 to 600 dpi");
    if (o && o->san && o->san->n_targets > 0 && !o->san->targets) return mk_fail(s, MK_E_ARG, "USAGE", "the sanitise options name targets but give none");
    if (o && o->san && !(st.san = mk_san_new(o->san))) return mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory");
    st.failed0 = s->diag.fonts.cjk_failed;
    st.ocr_used = mk_ocr_used(s);                                /* 1.1: also when a later change made what was read stale: the marks came from it */
    if (st.ocr_used && (st.no_text = (unsigned char *)calloc((size_t)mk_page_count(s) + 1, 1)) != NULL) {
        int pg;
        st.n_no_text = mk_page_count(s);
        for (pg = 0; pg < st.n_no_text; pg++) st.no_text[pg] = mk_ocr_no_text(s, pg) != 0;
    }
    mk_json_init(&warn);
    mk_json_begin_array(&warn);
    ms = prepare(s, marks, n, &st, &warn);
    if (ms == MK_OK) {
        ms = mk_run_op(s, "redact", rd_op, &st);
        if (ms != MK_OK && s->diag.fonts.cjk_failed > st.failed0) ms = mk_fonts_require(s) != MK_OK ? MK_E_UNSUPPORTED : ms;
    }
    if (ms == MK_OK) {
        mk_redact_request_subset(s);
        if (o && o->plan_out) ms = build_plan(s, &st, o->san, o->plan_out);
    }
    if (ms == MK_OK) {
        if (st.form_pages.n > 1) qsort(st.form_pages.v, (size_t)st.form_pages.n, sizeof(int), cmp_int);
        append_warnings(&warn, &st);
        mk_json_end_array(&warn);
        if (result) write_result(result, &st, mk_json_cstr(&warn));
        if (st.san && o->san_report) mk_san_report(o->san_report, st.san);
    }
    mk_json_free(&warn);
    mk_san_free(st.san);
    free_state(&st);
    return ms;
}

mk_status mk_redact_apply(mk_session *s, const mk_mark *marks, int n, const struct mk_sanitize_opts *san, struct mk_verify_plan **plan_out, mk_progress *p)
{
    mk_redact_opts ro;
    if (plan_out) *plan_out = NULL;
    memset(&ro, 0, sizeof ro);
    ro.san = san;
    ro.plan_out = plan_out;
    return mk_redact_apply_ex(s, marks, n, &ro, NULL, p);
}

/* ------------------------------------------------------------------ text only, for a text edit (WP-1.11, mk_redact.h) */

void mk_redact_text_only(fz_context *ctx, mk_session *s, int pageno, const mk_quad *q, int nq, mk_text_removal *out, mk_removed_text_fn *hook, void *hook_opaque)
{
    pdf_document *doc = s->pdf;
    pdf_obj *po = pdf_lookup_page_obj(ctx, doc, pageno), *saved = NULL;
    rd_scan *before = NULL, *after = NULL;
    rd_spans pre;
    pdf_page *page = NULL;
    pdf_redact_options o;
    int k, np;
    mk_text_removal r;
    memset(&pre, 0, sizeof pre);
    memset(&r, 0, sizeof r);
    fz_var(saved); fz_var(before); fz_var(after); fz_var(page);
    fz_try(ctx) {
        before = rd_scan_new(ctx, doc, 1, 0);
        page = pdf_load_page(ctx, doc, pageno);
        rd_scan_page(ctx, before, page);
        rd_spans_before(ctx, doc, page, &pre);
        fz_drop_page(ctx, (fz_page *)page);
        page = NULL;
        saved = pdf_keep_obj(ctx, pdf_dict_get(ctx, po, PDF_NAME(Annots)));          /* set aside, so that MuPDF finds no link or free-text box to delete */
        pdf_dict_del(ctx, po, PDF_NAME(Annots));
        page = pdf_load_page(ctx, doc, pageno);
        add_redact_annot(ctx, page, q, nq);
        o.black_boxes = 0; o.image_method = PDF_REDACT_IMAGE_NONE; o.line_art = PDF_REDACT_LINE_ART_NONE; o.text = PDF_REDACT_TEXT_REMOVE;   /* every field set (B4e) */
        if (hook) pdf_redact_page_with_hook(ctx, doc, page, &o, hook, hook_opaque);              /* the same removal, with a call where the first removed run was (decision 0015) */
        else pdf_redact_page(ctx, doc, page, &o);
        fz_drop_page(ctx, (fz_page *)page);
        page = NULL;
        if (saved) pdf_dict_put(ctx, po, PDF_NAME(Annots), saved);
        else pdf_dict_del(ctx, po, PDF_NAME(Annots));                                  /* the redact annotation made an empty array: not ours */
        page = pdf_load_page(ctx, doc, pageno);
        r.actual_keys = rd_strip_actualtext(ctx, doc, page, &pre);
        fz_drop_page(ctx, (fz_page *)page);
        page = NULL;
        if (before->nfu > 0) {
            after = rd_scan_new(ctx, doc, 1, 0);
            np = pdf_count_pages(ctx, doc);
            for (k = 0; k < np; k++) {
                page = pdf_load_page(ctx, doc, k);
                fz_try(ctx) rd_scan_page(ctx, after, page);
                fz_always(ctx) { fz_drop_page(ctx, (fz_page *)page); page = NULL; }
                fz_catch(ctx) fz_rethrow(ctx);
            }
            rd_scan_protect(ctx, after);
            r.tounicode_fonts = rd_trim_tounicode(ctx, doc, before, after, &r.tounicode_entries);
        }
    }
    fz_always(ctx) {
        fz_drop_page(ctx, (fz_page *)page);
        pdf_drop_obj(ctx, saved);
        rd_spans_free(ctx, &pre);
        rd_scan_free(ctx, before);
        rd_scan_free(ctx, after);
    }
    fz_catch(ctx)
        fz_rethrow(ctx);
    if (out) *out = r;
}
