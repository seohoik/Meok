/* mk_verify_pix.c: V4 (pixels covered), V5 (nothing else under a mark) and V6 (shared images) of the verifier (design 5.6, WP-1.8).
 *
 * One display list per marked page feeds both: a draw device renders it at 100 dpi (V4), and a recording device logs every text, image, path and shading that
 * lies under a mark (V5). The recorder does not trust the text index: it sees what the index cannot (tiling patterns, soft masks, Type 3 glyph procedures).
 *
 * Images. The redaction blanks the stored pixels of an image under a mark. MuPDF 1.28.7 blanks to WHITE, not black as 5.6 says (build notes, WP-1.6 deviation 1), and Meok
 * then blackens them; a region that is at least 99 % black or at least 99 % white holds no information, so both pass. Anything else under a mark fails. A stencil mask passes only
 * when at most 1 % of its pixels under the mark are painted. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_redact.h"
#include "mk_verify_int.h"

#define DPI 100.0f

typedef struct { mk_quad q; float x0, y0, x1, y1; int area; } vq;

typedef struct { fz_image *img; fz_matrix ctm; int mask, hot; } vimg;

typedef struct {
    fz_device super;
    vctx *v;
    int page;
    vq *q; int nq;
    int tile_depth; unsigned char hot[32];
    int text, text_tile, vec, vec_tile, boxes, bgs;
    vimg *im; int nim, capim;
} rec;

static void quad_aabb_of(vq *v)
{
    const float *f = &v->q.ulx;
    int i;
    v->x0 = v->x1 = f[0]; v->y0 = v->y1 = f[1];
    for (i = 2; i < 8; i += 2) { if (f[i] < v->x0) v->x0 = f[i]; if (f[i] > v->x1) v->x1 = f[i]; if (f[i + 1] < v->y0) v->y0 = f[i + 1]; if (f[i + 1] > v->y1) v->y1 = f[i + 1]; }
}

static int rect_hits(const rec *r, fz_rect b)
{
    int i;
    if (fz_is_empty_rect(b) && !(b.x1 >= b.x0 && b.y1 >= b.y0)) return 0;
    for (i = 0; i < r->nq; i++) if (b.x0 < r->q[i].x1 && b.x1 > r->q[i].x0 && b.y0 < r->q[i].y1 && b.y1 > r->q[i].y0) return 1;
    return 0;
}

static int point_in(const rec *r, float x, float y)
{
    int i;
    for (i = 0; i < r->nq; i++) {
        const mk_quad *q = &r->q[i].q;
        float px[4] = { q->ulx, q->urx, q->lrx, q->llx }, py[4] = { q->uly, q->ury, q->lry, q->lly }, area = 0;
        int k, sgn, in = 1;
        for (k = 0; k < 4; k++) { int j = (k + 1) & 3; area += px[k] * py[j] - px[j] * py[k]; }
        sgn = area >= 0 ? 1 : -1;
        for (k = 0; k < 4 && in; k++) { int j = (k + 1) & 3; if (sgn * ((px[j] - px[k]) * (y - py[k]) - (py[j] - py[k]) * (x - px[k])) < 0) in = 0; }
        if (in) return 1;
    }
    return 0;
}

static int in_hot(const rec *r) { int i; for (i = 0; i < r->tile_depth && i < 32; i++) if (r->hot[i]) return 1; return 0; }

/* 1.1: is the glyph under a mark? (x, y) is the middle of what it draws. The middle of its box decides, as it does for the redaction, and so does a drawing that lies a fifth of the em or more inside the mark. The full
 * stop of the line above does neither: it stands at the foot of its line, which the mark of the next line reaches where lines are close together. */
static int glyph_in(fz_context *ctx, const rec *r, const fz_text_span *sp, const fz_text_item *it, fz_matrix trm, float x, float y)
{
    fz_point m;
    float adv = 0.5f;
    if (sp->wmode) return point_in(r, x, y);
    fz_try(ctx) adv = fz_advance_glyph(ctx, sp->font, it->gid, 0);
    fz_catch(ctx) fz_ignore_error(ctx);
    m = fz_transform_point_xy(adv * 0.5f, (fz_font_ascender(ctx, sp->font) + fz_font_descender(ctx, sp->font)) * 0.5f, trm);
    if (point_in(r, m.x, m.y)) return 1;
    return point_in(r, x, y) && point_in(r, x + trm.c * 0.2f, y + trm.d * 0.2f) && point_in(r, x - trm.c * 0.2f, y - trm.d * 0.2f);
}

static void rec_text(fz_context *ctx, fz_device *dev, const fz_text *text, fz_matrix ctm)
{
    rec *r = (rec *)dev;
    const fz_text_span *sp;
    if (in_hot(r)) { r->text_tile++; return; }
    for (sp = text->head; sp; sp = sp->next) {
        int i;
        for (i = 0; i < sp->len; i++) {
            const fz_text_item *it = &sp->items[i];
            fz_matrix trm = sp->trm;
            fz_rect b;
            if (it->gid < 0) continue;
            trm.e = it->x; trm.f = it->y;
            trm = fz_concat(trm, ctm);
            fz_try(ctx) b = fz_bound_glyph(ctx, sp->font, it->gid, trm);
            fz_catch(ctx) continue;
            if (b.x1 <= b.x0 || b.y1 <= b.y0 || !isfinite(b.x0 + b.x1 + b.y0 + b.y1)) continue;
            if (glyph_in(ctx, r, sp, it, trm, (b.x0 + b.x1) * 0.5f, (b.y0 + b.y1) * 0.5f)) r->text++;
        }
    }
}
static void rec_fill_text(fz_context *ctx, fz_device *d, const fz_text *t, fz_matrix m, fz_colorspace *cs, const float *c, float a, fz_color_params p) { (void)cs; (void)c; (void)a; (void)p; rec_text(ctx, d, t, m); }
static void rec_stroke_text(fz_context *ctx, fz_device *d, const fz_text *t, const fz_stroke_state *s, fz_matrix m, fz_colorspace *cs, const float *c, float a, fz_color_params p) { (void)s; (void)cs; (void)c; (void)a; (void)p; rec_text(ctx, d, t, m); }
static void rec_clip_text(fz_context *ctx, fz_device *d, const fz_text *t, fz_matrix m, fz_rect sc) { (void)sc; rec_text(ctx, d, t, m); }
static void rec_clip_stroke_text(fz_context *ctx, fz_device *d, const fz_text *t, const fz_stroke_state *s, fz_matrix m, fz_rect sc) { (void)s; (void)sc; rec_text(ctx, d, t, m); }
static void rec_ignore_text(fz_context *ctx, fz_device *d, const fz_text *t, fz_matrix m) { rec_text(ctx, d, t, m); }

static int is_black(fz_context *ctx, fz_colorspace *cs, const float *col, fz_color_params cp)
{
    float rgb[4] = { 1, 1, 1, 1 };
    if (!cs || !col) return 0;
    fz_try(ctx) fz_convert_color(ctx, cs, col, fz_device_rgb(ctx), rgb, NULL, cp);
    fz_catch(ctx) return 0;
    return rgb[0] < 0.2f && rgb[1] < 0.2f && rgb[2] < 0.2f;
}

static void rec_path(fz_context *ctx, rec *r, const fz_path *path, const fz_stroke_state *ss, fz_matrix ctm, fz_colorspace *cs, const float *col, fz_color_params cp, int filled)
{
    fz_rect b;
    int i, contains = 0;
    if (in_hot(r)) { r->vec_tile++; return; }
    fz_try(ctx) b = fz_bound_path(ctx, path, ss, ctm);
    fz_catch(ctx) return;
    if (!rect_hits(r, b)) return;
    for (i = 0; i < r->nq; i++) if (b.x0 <= r->q[i].x0 && b.y0 <= r->q[i].y0 && b.x1 >= r->q[i].x1 && b.y1 >= r->q[i].y1) contains = 1;
    if (filled && is_black(ctx, cs, col, cp)) {
        int inside = 0;                                                      /* the black box of the redaction itself: inside a mark, a little larger */
        for (i = 0; i < r->nq; i++) if (b.x0 >= r->q[i].x0 - 2.0f && b.y0 >= r->q[i].y0 - 2.0f && b.x1 <= r->q[i].x1 + 2.0f && b.y1 <= r->q[i].y1 + 2.0f) inside = 1;
        if (inside) { r->boxes++; return; }
    }
    if (contains) { r->bgs++; return; }                                      /* a background, a frame or a cell fill that holds the whole mark carries nothing of it */
    r->vec++;
}
static void rec_fill_path(fz_context *ctx, fz_device *d, const fz_path *p, int eo, fz_matrix m, fz_colorspace *cs, const float *c, float a, fz_color_params cp) { (void)eo; (void)a; rec_path(ctx, (rec *)d, p, NULL, m, cs, c, cp, 1); }
static void rec_stroke_path(fz_context *ctx, fz_device *d, const fz_path *p, const fz_stroke_state *s, fz_matrix m, fz_colorspace *cs, const float *c, float a, fz_color_params cp) { (void)a; rec_path(ctx, (rec *)d, p, s, m, cs, c, cp, 0); }
static void rec_fill_shade(fz_context *ctx, fz_device *d, fz_shade *sh, fz_matrix m, float a, fz_color_params cp)
{
    rec *r = (rec *)d;
    fz_rect b;
    (void)a; (void)cp;
    if (in_hot(r)) { r->vec_tile++; return; }
    fz_try(ctx) b = fz_bound_shade(ctx, sh, m);
    fz_catch(ctx) return;
    if (rect_hits(r, b)) r->vec++;
}

static void rec_image(fz_context *ctx, rec *r, fz_image *img, fz_matrix ctm, int mask)
{
    fz_rect b = fz_transform_rect(fz_unit_rect, ctm);
    if (in_hot(r)) { r->vec_tile++; return; }
    if (!rect_hits(r, b)) return;
    if (r->nim == r->capim) {
        int nc = r->capim ? r->capim * 2 : 8;
        r->im = (vimg *)fz_realloc(ctx, r->im, (size_t)nc * sizeof *r->im);
        r->capim = nc;
    }
    r->im[r->nim].img = fz_keep_image(ctx, img);
    r->im[r->nim].ctm = ctm; r->im[r->nim].mask = mask; r->im[r->nim].hot = 0;
    r->nim++;
}
static void rec_fill_image(fz_context *ctx, fz_device *d, fz_image *img, fz_matrix m, float a, fz_color_params cp) { (void)a; (void)cp; rec_image(ctx, (rec *)d, img, m, img->imagemask); }
static void rec_fill_image_mask(fz_context *ctx, fz_device *d, fz_image *img, fz_matrix m, fz_colorspace *cs, const float *c, float a, fz_color_params cp) { (void)cs; (void)c; (void)a; (void)cp; rec_image(ctx, (rec *)d, img, m, 1); }

/* A tiling pattern: the content is run once, at the origin of pattern space, and the device repeats it over `area`. The pattern is "hot" when the area it fills reaches a mark. */
static int rec_begin_tile(fz_context *ctx, fz_device *d, fz_rect area, fz_rect view, float xs, float ys, fz_matrix ctm, int id, int doc_id)
{
    rec *r = (rec *)d;
    fz_rect dev = fz_transform_rect(area, ctm);
    (void)ctx; (void)view; (void)xs; (void)ys; (void)id; (void)doc_id;
    if (r->tile_depth < 32) r->hot[r->tile_depth] = (unsigned char)rect_hits(r, dev);
    r->tile_depth++;
    return 0;
}
static void rec_end_tile(fz_context *ctx, fz_device *d) { rec *r = (rec *)d; (void)ctx; if (r->tile_depth > 0) r->tile_depth--; }

static void rec_drop(fz_context *ctx, fz_device *d)
{
    rec *r = (rec *)d;
    int i;
    for (i = 0; i < r->nim; i++) fz_drop_image(ctx, r->im[i].img);
    fz_free(ctx, r->im);
}

/* ---------------------------------------------------------------- pixel regions */

typedef struct { long total, black, white, painted; } rstat;

/* Reads the pixmap as 8-bit samples: gray, RGB or an alpha-only stencil; anything else is converted (the caller drops *conv). */
static fz_pixmap *plain_pixmap(fz_context *ctx, fz_pixmap *pix)
{
    fz_colorspace *cs = pix->colorspace;
    if (!cs) return NULL;
    if (cs == fz_device_gray(ctx) || cs == fz_device_rgb(ctx)) return NULL;
    if (fz_colorspace_is_gray(ctx, cs) || fz_colorspace_is_rgb(ctx, cs)) return NULL;
    return fz_convert_pixmap(ctx, pix, fz_device_rgb(ctx), NULL, NULL, fz_default_color_params, 0);
}

/* The pixels of `pix` (drawn with ctm: unit square to page space) whose centres lie inside quad q shrunk by `shrink` points. pdf_space: ctm is a PDF image matrix (the
 * image's top row at v = 1, what rd_scan gives); otherwise a device matrix as a MuPDF device receives it (the top row at v = 0). */
static void region_stat(fz_pixmap *pix, int mask, fz_matrix ctm, int pdf_space, const mk_quad *q, float shrink, rstat *st)
{
    fz_matrix inv = fz_invert_matrix(ctm);
    const float *f = &q->ulx;
    float minx = 1e30f, maxx = -1e30f, miny = 1e30f, maxy = -1e30f;
    int k, w = pix->w, h = pix->h, nc = pix->n - pix->alpha, ix, iy, x0, x1, y0, y1;
    const mk_quad *qq = q;
    for (k = 0; k < 8; k += 2) {
        fz_point p = fz_transform_point_xy(f[k], f[k + 1], inv);
        float px = p.x * (float)w, py = (pdf_space ? 1.0f - p.y : p.y) * (float)h;
        if (px < minx) minx = px; if (px > maxx) maxx = px; if (py < miny) miny = py; if (py > maxy) maxy = py;
    }
    x0 = (int)floorf(minx) - 1; x1 = (int)ceilf(maxx) + 1; y0 = (int)floorf(miny) - 1; y1 = (int)ceilf(maxy) + 1;
    if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0; if (x1 > w - 1) x1 = w - 1; if (y1 > h - 1) y1 = h - 1;
    for (iy = y0; iy <= y1; iy++) {
        const unsigned char *row = pix->samples + (size_t)iy * (size_t)pix->stride;
        for (ix = x0; ix <= x1; ix++) {
            fz_point pt = fz_transform_point_xy(((float)ix + 0.5f) / (float)w, pdf_space ? 1.0f - ((float)iy + 0.5f) / (float)h : ((float)iy + 0.5f) / (float)h, ctm);
            const unsigned char *s = row + (size_t)ix * (size_t)pix->n;
            int mx = 0, mn = 255, c;
            /* inside the quad, shrunk */
            {
                const float px[4] = { qq->ulx, qq->urx, qq->lrx, qq->llx }, py[4] = { qq->uly, qq->ury, qq->lry, qq->lly };
                float area = 0;
                int e, in = 1, sgn;
                for (e = 0; e < 4; e++) { int j = (e + 1) & 3; area += px[e] * py[j] - px[j] * py[e]; }
                sgn = area >= 0 ? 1 : -1;
                for (e = 0; e < 4 && in; e++) {
                    int j = (e + 1) & 3;
                    float ex = px[j] - px[e], ey = py[j] - py[e], len = sqrtf(ex * ex + ey * ey);
                    if (len > 1e-6f && sgn * (ex * (pt.y - py[e]) - ey * (pt.x - px[e])) / len < shrink) in = 0;
                }
                if (!in) continue;
            }
            st->total++;
            if (mask || nc == 0) { if (s[pix->n - 1] > 127) st->painted++; continue; }
            for (c = 0; c < nc; c++) { if (s[c] > mx) mx = s[c]; if (s[c] < mn) mn = s[c]; }
            if (mx <= 40) st->black++;
            if (mn >= 250) st->white++;
        }
    }
}

static int blank(const rstat *s, int mask)
{
    if (s->total == 0) return 1;
    if (mask) return s->painted * 100 <= s->total;
    return s->black * 100 >= s->total * 99 || s->white * 100 >= s->total * 99;
}

/* ---------------------------------------------------------------- V4 and V5 of one page */

static void check_images(vctx *v, rec *r, fz_context *ctx, int page)
{
    int i, k, reported = 0;
    for (i = 0; i < r->nim; i++) {
        fz_pixmap *pix = NULL, *conv = NULL;
        fz_matrix ctm = r->im[i].ctm;
        rstat all;
        int touched = 0;
        memset(&all, 0, sizeof all);
        fz_var(pix); fz_var(conv);
        fz_try(ctx) {
            for (k = 0; k < r->nq; k++) {
                fz_rect ib = fz_transform_rect(fz_unit_rect, ctm);
                if (!(ib.x0 < r->q[k].x1 && ib.x1 > r->q[k].x0 && ib.y0 < r->q[k].y1 && ib.y1 > r->q[k].y0)) continue;
                if (!pix) { pix = fz_get_unscaled_pixmap_from_image(ctx, r->im[i].img); conv = plain_pixmap(ctx, pix); }
                region_stat(conv ? conv : pix, r->im[i].mask || !pix->colorspace, ctm, 0, &r->q[k].q, 0.35f, &all);
                touched = 1;
            }
        }
        fz_always(ctx) { fz_drop_pixmap(ctx, conv); fz_drop_pixmap(ctx, pix); }
        fz_catch(ctx) {
            vk_add(v, V5, SEV_FAIL, page, 0, -1, 0, "image under a mark", "an image under a mark could not be decoded, so its pixels cannot be checked", "가림 영역 아래 이미지를 확인하지 못했습니다.");
            continue;
        }
        if (touched && !blank(&all, r->im[i].mask) && reported < 8) {
            char en[200], ko[200], where[112];
            long pct = all.total ? (all.black > all.white ? all.black : all.white) * 100 / all.total : 0;
            snprintf(where, sizeof where, "image pixels on page %d under a mark", page + 1);
            snprintf(en, sizeof en, "an image under a mark still holds its pixels there (only %ld %% of %ld are blank)", pct, all.total);
            snprintf(ko, sizeof ko, "%d쪽 가림 영역 아래에 이미지가 남아 있음 (비어 있는 픽셀 %ld%%) \xE2\x86\x92 [이 쪽 이미지로 가림]", page + 1, pct);
            vk_add(v, V5, SEV_FAIL, page, 0, -1, 0, where, en, ko);
            reported++;
        }
    }
}

int vk_replay_page(vctx *v, int page)
{
    mk_session *s = vk_session(v);
    fz_context *ctx = s->ctx;
    const mk_verify_plan *pl = vk_plan(v);
    fz_page *pg = NULL;
    fz_display_list *dl = NULL;
    fz_pixmap *pix = NULL;
    fz_device *dev = NULL;
    rec *r = NULL;
    int a, k, ok = 1;
    vq *qs = NULL;
    fz_rect vis = fz_empty_rect;                                          /* the visible page: a mark outside it (text beyond the crop box) has no pixels to cover */
    int nq = 0;
    fz_var(pg); fz_var(dl); fz_var(pix); fz_var(dev); fz_var(qs);
    for (a = 0; a < pl->n_area; a++) if (pl->area[a].page == page) nq += pl->area[a].n;
    qs = (vq *)calloc((size_t)(nq > 0 ? nq : 1), sizeof *qs);
    if (!qs) { vk_cannot(v, V4, "out of memory"); return -1; }
    nq = 0;
    for (a = 0; a < pl->n_area; a++) {
        if (pl->area[a].page != page) continue;
        for (k = 0; k < pl->area[a].n; k++) { qs[nq].q = pl->area[a].q[k]; qs[nq].area = a; quad_aabb_of(&qs[nq]); nq++; }
    }
    fz_try(ctx) {
        float sc = DPI / 72.0f;
        fz_cookie cookie;
        memset(&cookie, 0, sizeof cookie);
        pg = fz_load_page(ctx, s->doc, page);
        vis = fz_bound_page(ctx, pg);
        dl = fz_new_display_list_from_page(ctx, pg);
        /* V4: only the region the marks of this page cover is drawn (a text mark is a few points wide: drawing the whole page would cost 20 times as much) */
        {
            float rx0 = 1e30f, ry0 = 1e30f, rx1 = -1e30f, ry1 = -1e30f;
            int q;
            fz_irect bb;
            fz_rect region;
            for (q = 0; q < nq; q++) { if (qs[q].x0 < rx0) rx0 = qs[q].x0; if (qs[q].y0 < ry0) ry0 = qs[q].y0; if (qs[q].x1 > rx1) rx1 = qs[q].x1; if (qs[q].y1 > ry1) ry1 = qs[q].y1; }
            if (nq == 0) { rx0 = ry0 = 0; rx1 = ry1 = 1; }
            region = fz_make_rect(rx0 - 2, ry0 - 2, rx1 + 2, ry1 + 2);
            bb = fz_irect_from_rect(fz_transform_rect(region, fz_scale(sc, sc)));
            pix = fz_new_pixmap_with_bbox(ctx, fz_device_rgb(ctx), bb, NULL, 0);
            fz_clear_pixmap_with_value(ctx, pix, 255);
            dev = fz_new_draw_device(ctx, fz_scale(sc, sc), pix);
            fz_run_display_list(ctx, dl, dev, fz_identity, region, &cookie);
            fz_close_device(ctx, dev);
            fz_drop_device(ctx, dev);
            dev = NULL;
        }
        for (a = 0; a < pl->n_area; a++) {
            long total = 0, black = 0;
            int q;
            if (pl->area[a].page != page) continue;
            for (q = 0; q < pl->area[a].n; q++) {
                const mk_quad *mq = &pl->area[a].q[q];
                const float *f = &mq->ulx;
                float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f, ex[4], ey[4], area2 = 0;
                int e, c, r2, c0, c1, r0, r1;
                for (e = 0; e < 8; e += 2) { if (f[e] < x0) x0 = f[e]; if (f[e] > x1) x1 = f[e]; if (f[e + 1] < y0) y0 = f[e + 1]; if (f[e + 1] > y1) y1 = f[e + 1]; }
                ex[0] = mq->ulx; ey[0] = mq->uly; ex[1] = mq->urx; ey[1] = mq->ury; ex[2] = mq->lrx; ey[2] = mq->lry; ex[3] = mq->llx; ey[3] = mq->lly;
                for (e = 0; e < 4; e++) { int j = (e + 1) & 3; area2 += ex[e] * ey[j] - ex[j] * ey[e]; }
                c0 = (int)floorf(x0 * sc) - pix->x - 1; c1 = (int)ceilf(x1 * sc) - pix->x + 1; r0 = (int)floorf(y0 * sc) - pix->y - 1; r1 = (int)ceilf(y1 * sc) - pix->y + 1;
                if (c0 < 0) c0 = 0; if (r0 < 0) r0 = 0; if (c1 > pix->w - 1) c1 = pix->w - 1; if (r1 > pix->h - 1) r1 = pix->h - 1;
                for (r2 = r0; r2 <= r1; r2++) {
                    const unsigned char *row = pix->samples + (size_t)r2 * (size_t)pix->stride;
                    for (c = c0; c <= c1; c++) {
                        float x = ((float)(c + pix->x) + 0.5f) / sc, y = ((float)(r2 + pix->y) + 0.5f) / sc;
                        const unsigned char *px = row + (size_t)c * (size_t)pix->n;
                        int in = 1, sgn = area2 >= 0 ? 1 : -1;
                        if (x < vis.x0 || x >= vis.x1 || y < vis.y0 || y >= vis.y1) continue;
                        for (e = 0; e < 4 && in; e++) {
                            int j = (e + 1) & 3;
                            float dx = ex[j] - ex[e], dy = ey[j] - ey[e], len = sqrtf(dx * dx + dy * dy);
                            if (len > 1e-6f && sgn * (dx * (y - ey[e]) - dy * (x - ex[e])) / len < 1.0f / sc) in = 0;      /* shrunk by one pixel */
                        }
                        if (!in) continue;
                        total++;
                        if (px[0] <= 40 && px[1] <= 40 && px[2] <= 40) black++;
                    }
                }
            }
            if (pl->area[a].n > 0 && total > 0 && black * 100 < total * 99) {
                char en[200], ko[200], where[112];
                snprintf(where, sizeof where, "black box on page %d", page + 1);
                snprintf(en, sizeof en, "the marked area on page %d is only %ld %% black (99 %% needed)", page + 1, black * 100 / total);
                snprintf(ko, sizeof ko, "%d쪽 가림 상자가 검게 덮이지 않았습니다 (%ld%%).", page + 1, black * 100 / total);
                vk_add(v, V4, SEV_FAIL, page, 0, -1, 0, where, en, ko);
            }
        }
        /* V5 */
        r = fz_new_derived_device(ctx, rec);
        dev = &r->super;
        dev->fill_text = rec_fill_text; dev->stroke_text = rec_stroke_text; dev->clip_text = rec_clip_text; dev->clip_stroke_text = rec_clip_stroke_text; dev->ignore_text = rec_ignore_text;
        dev->fill_path = rec_fill_path; dev->stroke_path = rec_stroke_path; dev->fill_shade = rec_fill_shade;
        dev->fill_image = rec_fill_image; dev->fill_image_mask = rec_fill_image_mask;
        dev->begin_tile = rec_begin_tile; dev->end_tile = rec_end_tile; dev->drop_device = rec_drop;
        r->v = v; r->page = page; r->q = qs; r->nq = nq;
        fz_run_display_list(ctx, dl, dev, fz_identity, fz_infinite_rect, &cookie);
        fz_close_device(ctx, dev);
        if (r->text > 0 || r->text_tile > 0) {
            char en[200], ko[200], where[112];
            snprintf(where, sizeof where, "%s on page %d under a mark", r->text_tile > 0 ? "tiling pattern text" : "text", page + 1);
            snprintf(en, sizeof en, "%d text item(s) are still drawn under a mark on page %d%s", r->text + r->text_tile, page + 1, r->text_tile > 0 ? " (inside a tiling pattern)" : "");
            snprintf(ko, sizeof ko, "%d쪽 가림 영역 아래에 글자가 남아 있음 \xE2\x86\x92 [이 쪽 이미지로 가림]", page + 1);
            vk_add(v, V5, SEV_FAIL, page, 0, -1, 0, where, en, ko);
        }
        check_images(v, r, ctx, page);
        if (r->vec > 0 || r->vec_tile > 0) {
            char en[200], ko[200], where[112];
            snprintf(where, sizeof where, "lines or shapes on page %d under a mark", page + 1);
            snprintf(en, sizeof en, "%d line or shape item(s) remain under a mark on page %d; \"touch\" mode removes them", r->vec + r->vec_tile, page + 1);
            snprintf(ko, sizeof ko, "%d쪽 선·도형이 가림 영역에 남아 있습니다 \xE2\x86\x92 [닿은 선까지 지우기]", page + 1);
            vk_add(v, V5, SEV_WARN, page, 0, -1, 0, where, en, ko);
        }
        if (cookie.errors) {
            char en[120];
            snprintf(en, sizeof en, "page %d had %d content errors while it was replayed", page + 1, cookie.errors);
            vk_add(v, V9, SEV_FAIL, page, 0, -1, 0, "page content", en, "쪽의 내용을 읽는 중 오류가 있었습니다.");
        }
    }
    fz_always(ctx) { fz_drop_device(ctx, dev); fz_drop_pixmap(ctx, pix); fz_drop_display_list(ctx, dl); fz_drop_page(ctx, pg); }
    fz_catch(ctx) {
        char en[260];
        ok = 0;
        snprintf(en, sizeof en, "page %d could not be rendered or replayed (%s)", page + 1, fz_caught_message(ctx));
        vk_cannot(v, V4, "a marked page could not be rendered");
        vk_add(v, V4, SEV_FAIL, page, 0, -1, 0, "page", en, "쪽을 그릴 수 없어 확인하지 못했습니다.");
    }
    free(qs);
    return ok ? 0 : -1;
}

/* ---------------------------------------------------------------- V6 */

typedef struct { fz_pixmap *pix, *conv; int w, h; fz_matrix ctm; } v6img;

/* The pixmap of the image that `place` draws on a loaded page, or NULL. */
static fz_pixmap *place_pixmap(fz_context *ctx, pdf_document *doc, const rd_iplace *pl, int *mask)
{
    pdf_obj *io = pl->xo ? pdf_dict_gets(ctx, pl->xo, pl->name) : NULL;
    fz_image *img;
    fz_pixmap *p;
    if (!io) return NULL;
    img = pdf_load_image(ctx, doc, io);
    fz_try(ctx) { p = fz_get_unscaled_pixmap_from_image(ctx, img); *mask = img->imagemask; }
    fz_always(ctx) fz_drop_image(ctx, img);
    fz_catch(ctx) fz_rethrow(ctx);
    return p;
}

void vk_shared(vctx *v)
{
    mk_session *s = vk_session(v);
    fz_context *ctx = s->ctx;
    const mk_verify_plan *pl = vk_plan(v);
    int i, b, o, bad_pages_total = 0;
    for (i = 0; i < pl->n_shared; i++) {
        const mk_vp_shared *sh = &pl->shared[i];
        int bad[64], nbad = 0;
        for (b = 0; b < sh->nb; b++) {
            rd_scan *sb = NULL;
            pdf_page *pb = NULL;
            fz_var(sb); fz_var(pb);
            fz_try(ctx) {
                int ip, a, ko;
                sb = rd_scan_new(ctx, s->pdf, 0, 1);
                pb = pdf_load_page(ctx, s->pdf, sh->blanked[b]);
                rd_scan_page(ctx, sb, pb);
                for (ip = 0; ip < sb->nip; ip++) {
                    fz_pixmap *pixb = NULL;
                    int maskb = 0;
                    fz_var(pixb);
                    for (a = 0; a < pl->n_area; a++) {
                        int q;
                        if (pl->area[a].page != sh->blanked[b]) continue;
                        for (q = 0; q < pl->area[a].n; q++) {
                            const mk_quad *mq = &pl->area[a].q[q];
                            fz_quad uq;                                          /* the mark in the unit square of this image */
                            fz_matrix inv = fz_invert_matrix(sb->ip[ip].ctm);
                            fz_rect ib = fz_transform_rect(fz_unit_rect, sb->ip[ip].ctm);
                            float mx0 = fminf(fminf(mq->ulx, mq->urx), fminf(mq->llx, mq->lrx)), mx1 = fmaxf(fmaxf(mq->ulx, mq->urx), fmaxf(mq->llx, mq->lrx));
                            float my0 = fminf(fminf(mq->uly, mq->ury), fminf(mq->lly, mq->lry)), my1 = fmaxf(fmaxf(mq->uly, mq->ury), fmaxf(mq->lly, mq->lry));
                            if (!(ib.x0 < mx1 && ib.x1 > mx0 && ib.y0 < my1 && ib.y1 > my0)) continue;
                            uq.ul = fz_transform_point_xy(mq->ulx, mq->uly, inv); uq.ur = fz_transform_point_xy(mq->urx, mq->ury, inv);
                            uq.ll = fz_transform_point_xy(mq->llx, mq->lly, inv); uq.lr = fz_transform_point_xy(mq->lrx, mq->lry, inv);
                            if (!pixb) pixb = place_pixmap(ctx, s->pdf, &sb->ip[ip], &maskb);
                            if (!pixb) continue;
                            for (o = 0; o < sh->no; o++) {
                                rd_scan *so = NULL;
                                pdf_page *po = NULL;
                                fz_var(so); fz_var(po);
                                fz_try(ctx) {
                                    int jp;
                                    so = rd_scan_new(ctx, s->pdf, 0, 1);
                                    po = pdf_load_page(ctx, s->pdf, sh->other[o]);
                                    rd_scan_page(ctx, so, po);
                                    for (jp = 0; jp < so->nip; jp++) {
                                        fz_pixmap *pixo = NULL, *conv = NULL;
                                        int masko = 0;
                                        fz_var(pixo); fz_var(conv);
                                        fz_try(ctx) {
                                            pixo = place_pixmap(ctx, s->pdf, &so->ip[jp], &masko);
                                            if (pixo && pixo->w == pixb->w && pixo->h == pixb->h) {
                                                mk_quad pq;
                                                rstat st;
                                                fz_point p0 = fz_transform_point_xy(uq.ul.x, uq.ul.y, so->ip[jp].ctm), p1 = fz_transform_point_xy(uq.ur.x, uq.ur.y, so->ip[jp].ctm);
                                                fz_point p2 = fz_transform_point_xy(uq.ll.x, uq.ll.y, so->ip[jp].ctm), p3 = fz_transform_point_xy(uq.lr.x, uq.lr.y, so->ip[jp].ctm);
                                                memset(&st, 0, sizeof st);
                                                pq.ulx = p0.x; pq.uly = p0.y; pq.urx = p1.x; pq.ury = p1.y; pq.llx = p2.x; pq.lly = p2.y; pq.lrx = p3.x; pq.lry = p3.y;
                                                conv = plain_pixmap(ctx, pixo);
                                                region_stat(conv ? conv : pixo, masko || !pixo->colorspace, so->ip[jp].ctm, 1, &pq, 0.0f, &st);
                                                if (!blank(&st, masko || !pixo->colorspace) && nbad < 64) { int d = 0, z; for (z = 0; z < nbad; z++) if (bad[z] == sh->other[o]) d = 1; if (!d) bad[nbad++] = sh->other[o]; }
                                            }
                                        }
                                        fz_always(ctx) { fz_drop_pixmap(ctx, conv); fz_drop_pixmap(ctx, pixo); }
                                        fz_catch(ctx) { }
                                    }
                                }
                                fz_always(ctx) { fz_drop_page(ctx, (fz_page *)po); rd_scan_free(ctx, so); }
                                fz_catch(ctx) { }
                            }
                        }
                    }
                    fz_drop_pixmap(ctx, pixb);
                }
                (void)ko;
            }
            fz_always(ctx) { fz_drop_page(ctx, (fz_page *)pb); rd_scan_free(ctx, sb); }
            fz_catch(ctx) { vk_cannot(v, V6, "a shared image could not be checked"); }
        }
        for (b = 0; b < nbad; b++) {
            char en[200], ko[200], where[112];
            snprintf(where, sizeof where, "image shared with page %d", bad[b] + 1);
            snprintf(en, sizeof en, "page %d still draws an unblanked copy of an image that was blanked under a mark elsewhere", bad[b] + 1);
            snprintf(ko, sizeof ko, "같은 이미지가 %d쪽에도 쓰이며 그곳에는 지워지지 않았습니다 \xE2\x86\x92 [그 위치도 표시]", bad[b] + 1);
            vk_add(v, V6, SEV_WARN, bad[b], 0, -1, 0, where, en, ko);
            bad_pages_total++;
        }
    }
    (void)bad_pages_total;
}
