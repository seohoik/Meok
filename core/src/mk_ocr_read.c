/* mk_ocr_read.c: from the picture of a page to its words (1.1; the cutting of words into characters is WP-2.5's). It touches no document and no window, so it runs on worker threads.
 *
 *   1. The picture in two colours (mk_ocr_pic): red ink, the ink of seals, is invisible in the red one. Names stand under seals in every Korean form.
 *   2. The way up. A sheet may have been scanned sideways or upside down: when the longest lines read badly as they stand, they are tried in the three other turns.
 *   3. Level: the tilt of the lines is measured and taken out, so that a line of text is a row of pixels.
 *   4. The lines (mk_ocr_lines.c) and the built-in engine, one line at a time (mk_tess.cpp). White text on dark ground is read from the negative of the dark parts.
 *   5. Where there is red ink, the lines that it touches are read once more with it (a second reading, MK_OCR_RED): text may itself be red.
 *   6. Large print is read from the picture in half, a quarter and an eighth of its size (MK_OCR_LARGE).
 *   7. Where Windows has its own recogniser for the language, it reads the whole levelled picture (MK_OCR_WIN).
 *   8. Every word is cut into its characters by the pixels.
 *
 * The readings stay apart: two words for one place in one index would make nonsense of both. Whoever searches a page searches each of them. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <windows.h>

#include "mk_ocr_read.h"
#include "mk_ocr_lines.h"
#include "mk_tess.h"
#include "mk_text.h"

#define MAX_LINES 3000                                                         /* a page of small print has 300; noise has thousands */
#define PAGE_MS   60000                                                        /* the longest that one page may take the built-in engine */

/* The trained data lies in the program (third_party/tessdata/README.md). */
extern const unsigned char mk_tess_data[], mk_tess_data_end[];
__asm__(".section .rdata,\"dr\"\n\t.globl mk_tess_data\n\t.globl mk_tess_data_end\n\t.balign 16\nmk_tess_data:\n\t.incbin \"hangul-lstm.traineddata\"\nmk_tess_data_end:\n\t.byte 0\n\t.text\n");

/* ---------------------------------------------------------------- the frame of Windows' engine, and the characters from the pixels (WP-2.5 rework) */

/* Windows' engine deskews text that is tilted clockwise and reports its boxes in the DESKEWED frame: the bitmap turned about its centre by TextAngle (measured on this PC: a page skewed
 * 0.25, 0.4, 1 and 2 degrees clockwise gave TextAngle 1.2, 1.2, 1.7 and 2.8 and boxes up to 14 pt away from their ink at the top and bottom of the page; text tilted anticlockwise, and upright
 * text, gave 0 and exact boxes). Turning each box back by that angle about the bitmap's centre puts its centre within 0.3 pt of the ink at every angle measured (tests/suites/t_scan.py,
 * OCR-FRAME-01). The box of the word becomes the axis-aligned box of the turned rectangle. */
static void unturn_words(mk_ocr_wlist *l, int w, int h)
{
    double a, ca, sa, cx = w * 0.5, cy = h * 0.5;
    int i, k;
    if (!l->has_angle || fabs(l->angle) < 0.001) return;
    a = l->angle * 3.14159265358979323846 / 180.0;
    ca = cos(a); sa = sin(a);
    for (i = 0; i < l->n; i++) {
        mk_ocr_word *wd = &l->w[i];
        float xs[4] = { wd->x0, wd->x1, wd->x0, wd->x1 }, ys[4] = { wd->y0, wd->y0, wd->y1, wd->y1 };
        float nx0 = 1e30f, ny0 = 1e30f, nx1 = -1e30f, ny1 = -1e30f;
        for (k = 0; k < 4; k++) {
            double dx = xs[k] - cx, dy = ys[k] - cy;
            float x = (float)(dx * ca - dy * sa + cx), y = (float)(dx * sa + dy * ca + cy);
            if (x < nx0) nx0 = x;
            if (x > nx1) nx1 = x;
            if (y < ny0) ny0 = y;
            if (y > ny1) ny1 = y;
        }
        wd->x0 = nx0; wd->y0 = ny0; wd->x1 = nx1; wd->y1 = ny1;
    }
}

/* One word cut into its characters from the ink. Everything here is in pixels of the levelled picture (after unturn_words).
 * Ink is a pixel darker than the midpoint between the paper and the darkest ink of the word's crop; the column profile counts ink rows per column. The word has m characters and so m - 1
 * cuts: each is placed by dynamic programming on (ink in the column) + (distance from where the character widths predict it), within about half a character of that prediction. A cut is
 * SURE when it lies in a gap (at most 10 % of the rows hold ink there) with ink on both sides, and, between two full-width letters (a Hangul syllable has gaps inside), within 15 % of a
 * letter's width of the prediction. The slice of a character is the span between its cuts, and its rows are the rows that hold ink in it. Specks and blur are ordinary: a speck makes a
 * column look inked (a cut moves a pixel, or stops being sure), blur fills a one-pixel gap (the cut stops being sure and the index widens it). Returns 1 when the word has boxes. */
static int both_full_of(const int *full, int i) { return full[i - 1] && full[i]; }

static int seg_word(const unsigned char *grey, int W, int H, mk_ocr_word *wd)
{
    uint32_t cps[64];
    float wt[64], cum[65], tot = 0.0f;
    int m = 0, bx0, bx1, by0, by1, ww, hh, x, y, k, i, hist[256], bright = 0, dark = 0, thr, thrL, acc, ok = 0;
    int *col = NULL, *ps = NULL, *colL = NULL;
    int b[65];                                                          /* boundary columns, relative to bx0 */
    unsigned char sure[65];
    const char *p = wd->text;
    float est;
    while (*p && m < 64) cps[m++] = mk_utf8_next(&p);
    if (m < 2) return 0;                                               /* one character: the word's own box is its box */
    bx0 = (int)floorf(wd->x0) - 3; bx1 = (int)ceilf(wd->x1) + 3; by0 = (int)floorf(wd->y0); by1 = (int)ceilf(wd->y1);
    if (bx0 < 0) bx0 = 0;
    if (by0 < 0) by0 = 0;
    if (bx1 > W) bx1 = W;
    if (by1 > H) by1 = H;
    ww = bx1 - bx0; hh = by1 - by0;
    if (ww < 2 * m || hh < 6 || ww > 6000) return 0;
    memset(hist, 0, sizeof hist);
    for (y = by0; y < by1; y++) for (x = bx0; x < bx1; x++) hist[grey[(size_t)y * (size_t)W + (size_t)x]]++;
    for (acc = 0, i = 0; i < 256; i++) { acc += hist[i]; if (acc >= ww * hh * 85 / 100) { bright = i; break; } }
    for (acc = 0, i = 0; i < 256; i++) { acc += hist[i]; if (acc >= ww * hh / 100 + 1) { dark = i; break; } }
    if (bright - dark < 60) return 0;                                  /* no ink to speak of */
    thr = bright - (bright - dark) / 2;
    thrL = bright - (bright - dark) / 5;                               /* the loose threshold also sees the thin arcs of an 0 or an 8 and the halo of blur: a column inside a glyph is never empty, a gap between two glyphs is */
    col = (int *)calloc((size_t)ww, sizeof *col);
    colL = (int *)calloc((size_t)ww, sizeof *colL);
    if (!col || !colL) { free(col); free(colL); return 0; }
    for (y = by0; y < by1; y++) for (x = bx0; x < bx1; x++) { int lum = grey[(size_t)y * (size_t)W + (size_t)x]; if (lum < thr) col[x - bx0]++; if (lum < thrL) colL[x - bx0]++; }
    ps = (int *)calloc((size_t)ww + 1, sizeof *ps);
    if (!ps) goto done;
    for (x = 0; x < ww; x++) ps[x + 1] = ps[x] + col[x];                /* ink mass of a span of columns: prefix sums */
    for (k = 0; k < m; k++) { wt[k] = mk_ocr_width_class(cps[k]); tot += wt[k]; }
    cum[0] = 0.0f;
    for (k = 0; k < m; k++) cum[k + 1] = cum[k] + wt[k];
    /* the ends of the word: the engine's box, widened over ink that touches it (a stroke cut by the box) */
    b[0] = (int)floorf(wd->x0 - (float)bx0 + 0.5f); b[m] = (int)floorf(wd->x1 - (float)bx0 + 0.5f);
    for (i = 0; i < 3 && b[0] > 0 && col[b[0] - 1] > 0; i++) b[0]--;
    for (i = 0; i < 3 && b[m] < ww - 1 && col[b[m]] > 0; i++) b[m]++;
    if (b[0] < 0) b[0] = 0;
    if (b[m] > ww) b[m] = ww;
    if (b[m] - b[0] < 2 * m) goto done;
    est = (float)(b[m] - b[0]) / tot;                                  /* pixels per unit of width class */
    {
        enum { MAXC = 200 };
        int lo[65], n[65], c0, ncand;
        float cost[65][MAXC], best_prev;
        short from[65][MAXC];
        float pos[65];
        int full[64];
        for (k = 0; k < m; k++) full[k] = cps[k] >= 0x2E80u;
        for (i = 1; i < m; i++) {
            float cwl = wt[i - 1] * est, cwr = wt[i] * est, avg = 0.5f * (cwl + cwr);
            float r = (both_full_of(full, i) ? 0.55f * (cwl > cwr ? cwl : cwr) + 1.5f : 0.12f * (float)(b[m] - b[0]) + 0.8f * avg + 2.0f);
            int both_full = full[i - 1] && full[i], j;
            float wf = both_full ? 1.0f : 8.0f, wd2 = both_full ? 8.0f : 0.25f;
            if (r > 95.0f) r = 95.0f;
            pos[i] = (float)b[0] + cum[i] * est;
            c0 = (int)floorf(pos[i] - r); ncand = (int)ceilf(pos[i] + r) - c0 + 1;
            if (c0 < b[0] + i) { ncand -= (b[0] + i) - c0; c0 = b[0] + i; }
            if (c0 + ncand - 1 > b[m] - (m - i)) ncand = b[m] - (m - i) - c0 + 1;
            if (ncand < 1) { ncand = 1; c0 = b[0] + i; }
            if (ncand > MAXC) ncand = MAXC;
            lo[i] = c0; n[i] = ncand;
            for (j = 0; j < ncand; j++) {
                int c = c0 + j;
                float f = c >= 0 && c < ww ? (float)colL[c] / (float)hh : 1.0f, d = (c - pos[i]) / (1.5f * avg + 0.5f);
                int jj, found = 0;
                best_prev = 1e30f;
                cost[i][j] = wf * f + wd2 * d * d;
                from[i][j] = 0;
                if (i == 1) {
                    int need0 = (int)((wt[0] >= 0.5f ? 0.5f : 0.1f) * (float)hh);
                    if (ps[c < ww ? c : ww] - ps[b[0] < 0 ? 0 : b[0]] < need0) cost[i][j] += 1e5f;
                    continue;
                }
                for (jj = 0; jj < n[i - 1]; jj++) {
                    int cp = lo[i - 1] + jj;
                    float minw = 0.25f * cwr;
                    int need = (int)((wt[i - 1] >= 0.5f ? 0.5f : 0.1f) * (float)hh);      /* a character has ink: two cuts never share one gap */
                    if (minw < 2.0f) minw = 2.0f;
                    if ((float)(c - cp) < minw) continue;
                    if (ps[c < ww ? c : ww] - ps[cp] < need) continue;
                    if (cost[i - 1][jj] < best_prev) { best_prev = cost[i - 1][jj]; from[i][j] = (short)jj; found = 1; }
                }
                if (found) cost[i][j] += best_prev; else cost[i][j] += 1e6f;
            }
        }
        {
            int bj = 0, jj;
            float bc = 1e30f;
            for (jj = 0; jj < n[m - 1]; jj++) {
                int cl = lo[m - 1] + jj, needl = (int)((wt[m - 1] >= 0.5f ? 0.5f : 0.1f) * (float)hh);
                float cc = cost[m - 1][jj] + (ps[b[m] < ww ? b[m] : ww] - ps[cl] < needl ? 1e5f : 0.0f);
                if (cc < bc) { bc = cc; bj = jj; }
            }
            for (i = m - 1; i >= 1; i--) { b[i] = lo[i] + bj; bj = from[i][bj]; }
        }
        for (i = 1; i < m; i++) {                                                          /* a cut sits where the DP found it, often at the edge of a gap: put it in the middle of the gap */
            int c = b[i], l = c, r = c, lim = 8, loose = (float)colL[c] <= 0.05f * (float)hh;
            if (!loose && !((float)col[c] <= 0.10f * (float)hh)) continue;
            while (l > b[i - 1] + 1 && c - l < lim && (loose ? (float)colL[l - 1] <= 0.05f * (float)hh : (float)col[l - 1] <= 0.10f * (float)hh)) l--;
            while (r < b[i + 1] - 1 && r - c < lim && (loose ? (float)colL[r + 1] <= 0.05f * (float)hh : (float)col[r + 1] <= 0.10f * (float)hh)) r++;
            b[i] = (l + r + 1) / 2;
        }
        sure[0] = sure[m] = 2;
        for (i = 1; i < m; i++) {
            int c = b[i], q, lmax = 0, rmax = 0, both_full = full[i - 1] && full[i];
            for (q = b[i - 1]; q < c; q++) if (q >= 0 && col[q] > lmax) lmax = col[q];            /* ink in the character on each side (a narrow 1 may stand far from the cut) */
            for (q = c + 1; q < b[i + 1] && q < ww; q++) if (col[q] > rmax) rmax = col[q];
            int sides = (float)lmax >= 0.15f * (float)hh && (float)rmax >= 0.15f * (float)hh && (!both_full || fabsf((float)c - pos[i]) <= 0.15f * wt[i] * est);
            sure[i] = (unsigned char)(!sides ? 0 : (float)colL[c] <= 0.05f * (float)hh ? 2 : (float)col[c] <= 0.10f * (float)hh ? 1 : 0);    /* 2: a clean gap, 1: a valley that the loose profile fills (serifs, blur), 0: a guess */
        }
    }
    wd->cb = (float *)malloc((size_t)m * 4 * sizeof *wd->cb);
    wd->bsure = (unsigned char *)malloc((size_t)m + 1);
    if (!wd->cb || !wd->bsure) { free(wd->cb); free(wd->bsure); wd->cb = NULL; wd->bsure = NULL; goto done; }
    for (k = 0; k < m; k++) {
        int c0b = b[k], c1b = b[k + 1], ymin = hh, ymax = -1;
        for (x = c0b; x < c1b && x < ww; x++) {
            for (y = 0; y < hh; y++) if (grey[(size_t)(by0 + y) * (size_t)W + (size_t)(bx0 + x)] < thr) { if (y < ymin) ymin = y; if (y > ymax) ymax = y; }
        }
        if (ymax < 0) { ymin = 0; ymax = hh - 1; }
        wd->cb[4 * k] = (float)(bx0 + c0b); wd->cb[4 * k + 1] = (float)(by0 + ymin); wd->cb[4 * k + 2] = (float)(bx0 + c1b); wd->cb[4 * k + 3] = (float)(by0 + ymax + 1);
    }
    for (k = 0; k <= m; k++) wd->bsure[k] = sure[k];
    wd->nch = m;
    ok = 1;
done:
    free(col); free(colL); free(ps);
    return ok;
}

/* ================================================================ the picture */

int mk_ocr_pic_make(mk_ocr_pic *p, const unsigned char *bgra, int w, int h, int dpi, float zoom, float ox, float oy)
{
    size_t n = (size_t)w * (size_t)h, i, red = 0;
    memset(p, 0, sizeof *p);
    p->w = w; p->h = h; p->dpi = dpi; p->zoom = zoom; p->ox = ox; p->oy = oy;
    p->red = (unsigned char *)malloc(n); p->green = (unsigned char *)malloc(n);
    if (!p->red || !p->green) { mk_ocr_pic_free(p); return -1; }
    for (i = 0; i < n; i++) {                                                       /* half as much again of what the red is ahead of the green: that takes a seal of (200, 60, 70) up to the white of the paper, and does nothing to black, grey and blue */
        int r = bgra[4 * i + 2], g = bgra[4 * i + 1], d = r - g;
        if (d > 0) r = r + d / 2 > 255 ? 255 : r + d / 2;
        p->red[i] = (unsigned char)r; p->green[i] = (unsigned char)g; red += d > 60;
    }
    if (red < (size_t)(dpi * dpi / 400)) { free(p->green); p->green = NULL; }      /* less than a square of 3.6 pt */
    return 0;
}

void mk_ocr_pic_free(mk_ocr_pic *p) { free(p->red); free(p->green); p->red = p->green = NULL; }

static int pic_turn(mk_ocr_pic *p, int quarters)
{
    int w = p->w, h = p->h, k;
    for (k = 0; k < 2; k++) {
        unsigned char **g = k ? &p->green : &p->red, *n;
        if (!*g) continue;
        if (!(n = mk_ink_turn(*g, p->w, p->h, quarters, &w, &h))) return -1;
        free(*g); *g = n;
    }
    p->w = w; p->h = h;
    return 0;
}

static int pic_level(mk_ocr_pic *p, double deg)
{
    int k;
    for (k = 0; k < 2; k++) {
        unsigned char **g = k ? &p->green : &p->red, *n;
        if (!*g) continue;
        if (!(n = mk_ink_level(*g, p->w, p->h, deg))) return -1;
        free(*g); *g = n;
    }
    return 0;
}

/* The negative of the dark parts of the picture, white everywhere else; NULL when there are none worth reading (or no memory: the page is then read without them). A part is dark when the
 * average over a square of 14 pt is: the letters in it do not change that, and dark letters on paper never come near it. */
static unsigned char *dark_parts(const unsigned char *g, int w, int h, int dpi)
{
    int r = dpi * 7 / 72, x, y;
    size_t dark = 0;
    unsigned char *o;
    unsigned *col;
    if (r < 2 || w <= 4 * r || h <= 4 * r) return NULL;
    o = (unsigned char *)malloc((size_t)w * (size_t)h);
    col = (unsigned *)calloc((size_t)w, sizeof *col);
    if (!o || !col) { free(o); free(col); return NULL; }
    for (y = 0; y < r; y++) for (x = 0; x < w; x++) col[x] += g[(size_t)y * (size_t)w + (size_t)x];
    for (y = 0; y < h; y++) {
        const unsigned char *s = g + (size_t)y * (size_t)w;
        unsigned char *q = o + (size_t)y * (size_t)w;
        int rows = (y + r < h ? y + r : h - 1) - (y - r > 0 ? y - r : 0) + 1;
        unsigned sum = 0;
        if (y + r < h) for (x = 0; x < w; x++) col[x] += g[(size_t)(y + r) * (size_t)w + (size_t)x];
        if (y - r - 1 >= 0) for (x = 0; x < w; x++) col[x] -= g[(size_t)(y - r - 1) * (size_t)w + (size_t)x];
        for (x = 0; x < r; x++) sum += col[x];
        for (x = 0; x < w; x++) {
            int cols = (x + r < w ? x + r : w - 1) - (x - r > 0 ? x - r : 0) + 1;
            if (x + r < w) sum += col[x + r];
            if (x - r - 1 >= 0) sum -= col[x - r - 1];
            if (sum < 118u * (unsigned)(rows * cols)) { q[x] = (unsigned char)(255 - s[x]); dark++; } else q[x] = 255;
        }
    }
    free(col);
    if (dark < (size_t)(dpi / 6) * (size_t)(dpi / 3)) { free(o); return NULL; }     /* 12 by 24 pt */
    return o;
}

/* ================================================================ the built-in engine */

static int have_tess(mk_ocr_reader *rd)
{
    if (rd->tess) return 1;
    if (rd->failed > 2) return 0;                                               /* it failed three times: it is not started again for this job */
    rd->tess = mk_tess_new(mk_tess_data, (size_t)(mk_tess_data_end - mk_tess_data), rd->why, sizeof rd->why);
    if (!rd->tess) rd->failed++;
    return rd->tess != NULL;
}

void mk_ocr_reader_end(mk_ocr_reader *rd) { mk_tess_free(rd->tess); rd->tess = NULL; }

/* 0, 1 stopped, -1 failed: the engine is dropped, the next page gets a new one */
static int tess(mk_ocr_reader *rd, const unsigned char *g, const mk_ocr_pic *p, const mk_ink_line *l, int n, const volatile long *stop, int ms, mk_tess_words *o)
{
    int rc = -1;
    if (!have_tess(rd)) return -1;
    rc = mk_tess_read(rd->tess, g, p->w, p->h, p->dpi, l, n, stop, ms, o, rd->why, sizeof rd->why);
    if (rc < 0) { rd->failed++; mk_tess_free(rd->tess); rd->tess = NULL; }
    return rc;
}

/* How well a few lines read: the sum of the characters' confidence over 50, so that nonsense adds nothing. */
static float sample(mk_ocr_reader *rd, mk_ocr_pic *p, const unsigned char *g, const volatile long *stop, float *chars)
{
    mk_ink_line *l = NULL, pick[8];
    mk_tess_words o;
    unsigned char *copy = (unsigned char *)malloc((size_t)p->w * (size_t)p->h);
    int n, left = 0, i, k, np = 0;
    float good = 0.0f, cnt = 0.0f;
    *chars = 0.0f;
    if (!copy) return 0.0f;
    memcpy(copy, g, (size_t)p->w * (size_t)p->h);
    memset(&o, 0, sizeof o);
    n = mk_ink_lines(copy, p->w, p->h, p->dpi, MAX_LINES, &l, &left);
    while (np < 8) {                                                            /* the longest ones, each at least three times as long as it is high, no large print */
        int best = -1;
        for (i = 0; i < n; i++) {
            int w = l[i].x1 - l[i].x0, h = l[i].y1 - l[i].y0;
            if (w < 3 * h || h > p->dpi / 3) continue;
            if (best < 0 || w > l[best].x1 - l[best].x0) best = i;
        }
        if (best < 0) break;
        pick[np] = l[best];
        if (pick[np].x1 - pick[np].x0 > 24 * (pick[np].y1 - pick[np].y0)) pick[np].x1 = pick[np].x0 + 24 * (pick[np].y1 - pick[np].y0);       /* its beginning is enough */
        np++;
        l[best].x1 = l[best].x0;
    }
    if (np > 0) tess(rd, copy, p, pick, np, stop, 20000, &o);
    for (i = 0; i < o.n; i++) {
        float c = 0.0f;
        const char *s = o.w[i].text;
        for (k = 0; s[k]; k++) c += (s[k] & 0xC0) != 0x80;
        cnt += c;
        if (o.w[i].conf > 50.0f) good += c * (o.w[i].conf - 50.0f);
    }
    *chars = cnt;
    mk_tess_words_free(&o);
    free(l); free(copy);
    return good;
}

/* Half the size in both directions, each pixel the mean of four; NULL when there is nothing left to see, or out of memory. */
static unsigned char *shrink(const unsigned char *g, int w, int h, int *ow, int *oh)
{
    int nw = w / 2, nh = h / 2, x, y;
    unsigned char *o;
    if (nw < 64 || nh < 32 || !(o = (unsigned char *)malloc((size_t)nw * (size_t)nh))) return NULL;
    for (y = 0; y < nh; y++) {
        const unsigned char *a = g + (size_t)(2 * y) * (size_t)w, *b = a + w;
        unsigned char *d = o + (size_t)y * (size_t)nw;
        for (x = 0; x < nw; x++) d[x] = (unsigned char)((a[2 * x] + a[2 * x + 1] + b[2 * x] + b[2 * x + 1] + 2) / 4);
    }
    *ow = nw; *oh = nh;
    return o;
}

/* The turn (0 to 3 quarter turns clockwise) that makes the page upright, applied to p; -1 when out of memory. A page that does not read well in any turn is tried once more in half the size:
 * a close photograph of a card has nothing but large print. */
static int way_up(mk_ocr_reader *rd, mk_ocr_pic *p, const volatile long *stop)
{
    int q, turn = 0, half, sure = 0;
    mk_ocr_pic s = *p;
    for (half = 0; half < 2 && !sure; half++) {
        float best = 0.0f, best_chars = 0.0f, good, chars, least = half ? 20.0f : 40.0f;
        int found = 0;
        if (half && !(s.red = shrink(p->red, p->w, p->h, &s.w, &s.h))) break;
        for (q = 0; q < 4 && !(stop && *stop); q++) {
            mk_ocr_pic t = s;
            double deg;
            t.green = NULL;
            if (q && !(t.red = mk_ink_turn(s.red, s.w, s.h, q, &t.w, &t.h))) { if (half) free(s.red); return -1; }
            deg = mk_ink_tilt(t.red, t.w, t.h, t.dpi, NULL);
            if (fabs(deg) > 0.25) { unsigned char *n = mk_ink_level(t.red, t.w, t.h, deg); if (n) { if (q) free(t.red); t.red = n; } }
            good = sample(rd, &t, t.red, stop, &chars);
            if (t.red != s.red) free(t.red);
            if (q == 0) {
                best = good; best_chars = chars;
                if (chars >= least && good >= 12.0f * chars) break;             /* it reads as it is. Measured on 84 pages: 16 to 42 a character on one that stands upright, under 9 on one that does not */
            } else if (good > 1.5f * best && good > 100.0f) { best = good; best_chars = chars; found = q; }
        }
        sure = best_chars >= least && best >= 12.0f * best_chars;
        if (sure || !half) turn = found;
        if (half) free(s.red);
    }
    if (turn && pic_turn(p, turn) < 0) return -1;
    return turn;
}

/* ================================================================ one page */

void mk_ocr_result_free(mk_ocr_result *r)
{
    int k, i;
    for (k = 0; k < MK_OCR_READS; k++) { for (i = 0; i < r->n[k]; i++) mk_ocr_word_free(&r->w[k][i]); free(r->w[k]); r->w[k] = NULL; r->n[k] = 0; }
}

/* Two lines can lie in one place: a colon or the ring of a letter left over beside the word it belongs to, a number and the same number with its label, letters inside a stamp that was itself
 * taken for a line. In one index their characters would mix, and neither would be found. Of two words of different lines, one at least 70 % inside the other, the larger one stays, unless the
 * smaller is no mere speck in it and much surer. */
static void drop_doubles(mk_tess_words *o)
{
    int i, k, m = 0;
    for (i = 0; i < o->n; i++) {
        mk_tess_word *a = &o->w[i];
        float sa = (a->x1 - a->x0) * (a->y1 - a->y0);
        for (k = i + 1; k < o->n && a->text; k++) {
            mk_tess_word *b = &o->w[k], *small, *large;
            float sb = (b->x1 - b->x0) * (b->y1 - b->y0), ix, iy, ss, sl;
            if (!b->text || b->line == a->line) continue;
            ix = fminf(a->x1, b->x1) - fmaxf(a->x0, b->x0); iy = fminf(a->y1, b->y1) - fmaxf(a->y0, b->y0);
            if (ix <= 0 || iy <= 0 || ix * iy < 0.7f * fminf(sa, sb)) continue;
            small = sa < sb ? a : b; large = small == a ? b : a; ss = fminf(sa, sb); sl = fmaxf(sa, sb);
            if (ss > 0.25f * sl && small->conf > large->conf + 15.0f) { free(large->text); large->text = NULL; } else { free(small->text); small->text = NULL; }
        }
    }
    for (i = 0; i < o->n; i++) if (o->w[i].text) { mk_tess_word t = o->w[m]; o->w[m++] = o->w[i]; if (m - 1 != i) o->w[i] = t; }
    o->n = m;
}

/* Takes the words of the engine into l (their text moves); line numbers start at `line0`. -1 when out of memory. */
static int take(mk_ocr_wlist *l, mk_tess_words *o, int line0)
{
    int i;
    drop_doubles(o);
    mk_ocr_word *w = (mk_ocr_word *)realloc(l->w, (size_t)(l->n + o->n + 1) * sizeof *w);
    if (!w) return -1;
    l->w = w; l->cap = l->n + o->n + 1;
    for (i = 0; i < o->n; i++) {
        mk_ocr_word *d = &w[l->n++];
        memset(d, 0, sizeof *d);
        d->text = o->w[i].text; o->w[i].text = NULL;
        d->x0 = o->w[i].x0; d->y0 = o->w[i].y0; d->x1 = o->w[i].x1; d->y1 = o->w[i].y1; d->line = line0 + o->w[i].line;
    }
    return 0;
}

/* The words of one reading are finished: numbers that were cut are joined, every word of a line below `cutlines` is cut into its characters by the pixels of g (the others were cut already),
 * pixels become points. -1 when out of memory. */
static int finish(mk_ocr_wlist *l, const unsigned char *g, int w, int h, int cutlines, float zoom, mk_ocr_result *r, int k)
{
    int n = 0, i, q;
    mk_ocr_word *j = mk_ocr_join_numbers(l->w, l->n, &n);
    if (!j) return -1;
    for (i = 0; i < n; i++) {
        mk_ocr_word *d = &j[i];
        const char *s;
        if (d->line < cutlines) seg_word(g, w, h, d);
        d->x0 /= zoom; d->y0 /= zoom; d->x1 /= zoom; d->y1 /= zoom;
        for (q = 0; q < d->nch * 4; q++) d->cb[q] /= zoom;
        r->st.words++;
        for (s = d->text; *s; s++) r->st.chars += (*s & 0xC0) != 0x80;
    }
    r->w[k] = j; r->n[k] = n;
    return 0;
}

/* Large print (step 6). The lines of g, a picture of the page in half the size, that are too high to be read well in the full size, and so on in a quarter and an eighth: the search for lines
 * takes the strokes of large letters for rules. g is used up. The words of each size are a reading of their own, from MK_OCR_LARGE on. -1 when out of memory. */
static int read_large(mk_ocr_reader *rd, const mk_ocr_pic *p, unsigned char *g, int w, int h, const volatile long *stop, mk_ocr_result *r)
{
    int by, slot = MK_OCR_LARGE, rc = 0;
    for (by = 2; g && rc == 0 && !(stop && *stop); by *= 2, slot++) {
        const int low = p->dpi * 6 / 72, high = p->dpi * 26 / 72;                                               /* 12 and 52 points on the page, then 24 and 104, ...: more than one size fits most, and what one of them misreads another may read */
        int nw = 0, nh = 0, n, k = 0, i, q, left = 0, did;
        unsigned char *next = slot + 1 < MK_OCR_READS ? shrink(g, w, h, &nw, &nh) : NULL;
        mk_ink_line *l = NULL;
        mk_ocr_pic t = *p;
        mk_tess_words tw;
        mk_ocr_wlist wl;
        memset(&tw, 0, sizeof tw);
        memset(&wl, 0, sizeof wl);
        t.red = g; t.green = NULL; t.w = w; t.h = h;
        n = mk_ink_lines(g, w, h, p->dpi, MAX_LINES, &l, &left);
        for (i = 0; i < n; i++) if (l[i].y1 - l[i].y0 >= low && (!next || l[i].y1 - l[i].y0 <= high)) l[k++] = l[i];
        if (n < 0 || left > 0) r->st.partial = 1;
        if (k > 0 && (did = tess(rd, g, &t, l, k, stop, PAGE_MS / 6, &tw)) < 0) r->st.partial = 1;
        else if (k > 0) {
            int m = 0;
            if (did > 0) r->st.partial = 1;
            for (i = 0; i < tw.n; i++) if (tw.w[i].conf >= 50.0f) { mk_tess_word x = tw.w[m]; tw.w[m++] = tw.w[i]; tw.w[i] = x; }                      /* a photograph has large shapes too: only what reads well is text */
            for (i = m; i < tw.n; i++) { free(tw.w[i].text); tw.w[i].text = NULL; }
            tw.n = m;
            if (take(&wl, &tw, 0) < 0) rc = -1;
            for (i = 0; i < wl.n; i++) {
                mk_ocr_word *d = &wl.w[i];
                seg_word(g, w, h, d);
                d->x0 *= (float)by; d->y0 *= (float)by; d->x1 *= (float)by; d->y1 *= (float)by;
                for (q = 0; q < d->nch * 4; q++) d->cb[q] *= (float)by;
            }
            if (rc == 0 && wl.n > 0) rc = finish(&wl, p->red, p->w, p->h, 0, p->zoom, r, slot);
            mk_ocr_wlist_free(&wl);
        }
        mk_tess_words_free(&tw);
        free(l); free(g);
        g = next; w = nw; h = nh;
    }
    free(g);
    return rc;
}

/* A line that red ink touches: at least a hundredth of its box. */
static int has_red(const mk_ocr_pic *p, const mk_ink_line *l)
{
    int x, y;
    long n = 0;
    for (y = l->y0; y < l->y1; y++) {
        const unsigned char *r = p->red + (size_t)y * (size_t)p->w, *g = p->green + (size_t)y * (size_t)p->w;
        for (x = l->x0; x < l->x1; x++) n += r[x] > g[x] + 90;
    }
    return n * 100 > (long)(l->x1 - l->x0) * (l->y1 - l->y0);
}

static void set_map(mk_ocr_map *m, const mk_ocr_pic *p, int turn, double deg)
{
    /* level picture -> turned picture: a turn about its centre; turned -> the page's own pixels: quarter turns back; then pixels to points */
    double a = deg * 3.14159265358979323846 / 180.0, ca = cos(a), sa = sin(a), cx = p->w * 0.5, cy = p->h * 0.5;
    double tx = cx - ca * cx + sa * cy, ty = cy - sa * cx - ca * cy;                    /* u = ca x - sa y + tx, v = sa x + ca y + ty */
    double M[6];
    if (turn == 1) { M[0] = sa; M[2] = ca; M[4] = ty; M[1] = -ca; M[3] = sa; M[5] = p->w - tx; }                          /* X = v, Y = w - u */
    else if (turn == 2) { M[0] = -ca; M[2] = sa; M[4] = p->w - tx; M[1] = -sa; M[3] = -ca; M[5] = p->h - ty; }             /* X = w - u, Y = h - v */
    else if (turn == 3) { M[0] = -sa; M[2] = -ca; M[4] = p->h - ty; M[1] = ca; M[3] = -sa; M[5] = tx; }                    /* X = h - v, Y = u */
    else { M[0] = ca; M[2] = -sa; M[4] = tx; M[1] = sa; M[3] = ca; M[5] = ty; }
    m->a = (float)M[0]; m->b = (float)M[1]; m->c = (float)M[2]; m->d = (float)M[3];                                        /* points in, points out: the scale cancels */
    m->e = (float)((M[4] + p->ox) / p->zoom); m->f = (float)((M[5] + p->oy) / p->zoom);
}

/* More than two thirds of the picture are dark. */
static int is_negative(const mk_ocr_pic *p)
{
    size_t dark = 0, seen = 0;
    int x, y;
    for (y = 0; y < p->h; y += 5) for (x = y % 3; x < p->w; x += 5) { dark += p->red[(size_t)y * (size_t)p->w + (size_t)x] < 110; seen++; }
    return seen > 0 && dark * 3 > seen * 2;
}

mk_status mk_ocr_read_pic(mk_ocr_reader *rd, mk_ocr_pic *p, const mk_ocr_opts *o, const volatile long *stop, mk_ocr_result *r)
{
    int engines = o && o->engines ? o->engines : MK_OCR_BUILTIN | MK_OCR_WINDOWS, turn = 0, n = 0, left = 0, rc, i, lines = 0, builtin = 0, windows = 0;
    double t0 = mk_os_now_ms(), deg = 0.0;
    mk_ink_line *l = NULL;
    mk_tess_words tw;
    mk_ocr_wlist wl;
    unsigned char *neg;
    memset(r, 0, sizeof *r);
    memset(&tw, 0, sizeof tw);
    memset(&wl, 0, sizeof wl);
    r->st.width_px = p->w; r->st.height_px = p->h; r->st.dpi = p->dpi;

    if (is_negative(p)) {                                                                                       /* the whole page is white on black: a microfilm copy, a fax or a scanner the wrong way round */
        size_t k, all = (size_t)p->w * (size_t)p->h;
        for (k = 0; k < all; k++) p->red[k] = (unsigned char)(255 - p->red[k]);
        free(p->green); p->green = NULL;
    }
    deg = mk_ink_tilt(p->red, p->w, p->h, p->dpi, NULL);
    if (engines & MK_OCR_BUILTIN) {
        if ((turn = way_up(rd, p, stop)) < 0) goto oom;
        if (turn) deg = mk_ink_tilt(p->red, p->w, p->h, p->dpi, NULL);
    }
    if (fabs(deg) < 0.08) deg = 0.0;
    if (deg != 0.0 && pic_level(p, deg) < 0) goto oom;
    set_map(&r->map, p, turn, deg);
    r->lw = (float)p->w / p->zoom; r->lh = (float)p->h / p->zoom;
    r->st.angle = deg; r->st.has_angle = 1; r->st.turn = turn;
    if (stop && *stop) goto stopped;

    if (engines & MK_OCR_BUILTIN) {
        unsigned char *raw = NULL, *half;
        int hw = 0, hh = 0;
        if (engines & MK_OCR_WINDOWS && mk_ocr_win_probe(NULL, 0, NULL, NULL, 0)) {                                /* Windows' engine gets the picture before the rules are painted over */
            raw = (unsigned char *)malloc((size_t)p->w * (size_t)p->h);
            if (raw) memcpy(raw, p->red, (size_t)p->w * (size_t)p->h);
        }
        half = shrink(p->red, p->w, p->h, &hw, &hh);                                                            /* before the rules are painted over: the strokes of large letters go with them */
        neg = dark_parts(p->red, p->w, p->h, p->dpi);
        n = mk_ink_lines(p->red, p->w, p->h, p->dpi, MAX_LINES, &l, &left);
        rc = n < 0 ? -2 : n > 0 ? tess(rd, p->red, p, l, n, stop, PAGE_MS, &tw) : have_tess(rd) ? 0 : -1;
        lines = n > 0 ? n : 0;
        if (rc == -2 || take(&wl, &tw, 0) < 0) { free(neg); free(raw); free(half); goto oom; }
        r->st.unsure += tw.unsure; r->st.lines += tw.read;
        mk_tess_words_free(&tw);
        if (rc == 1 && stop && *stop) { free(neg); free(raw); free(half); goto stopped; }
        r->st.partial = rc != 0 || left > 0;
        builtin = rc >= 0 || wl.n > 0;
        if (rc == 0 && neg) {                                                                                   /* white on dark */
            mk_ink_line *l2 = NULL;
            int n2 = mk_ink_lines(neg, p->w, p->h, p->dpi, MAX_LINES, &l2, &left), from = wl.n;
            int did = n2 < 0 ? -1 : n2 == 0 ? 0 : tess(rd, neg, p, l2, n2, stop, PAGE_MS / 3, &tw);
            if (did != 0 || left > 0) r->st.partial = 1;
            if (n2 > 0 && did >= 0) {
                int w = 0;
                for (i = 0; i < tw.n; i++) { if (tw.w[i].conf >= 50.0f) { if (w != i) { mk_tess_word x = tw.w[w]; tw.w[w] = tw.w[i]; tw.w[i] = x; } w++; } }        /* a photograph is dark too: only what reads well counts */
                for (i = w; i < tw.n; i++) free(tw.w[i].text);
                tw.n = w;
                if (take(&wl, &tw, lines) < 0) { free(l2); free(neg); free(raw); free(half); goto oom; }
                for (i = from; i < wl.n; i++) seg_word(neg, p->w, p->h, &wl.w[i]);
            }
            mk_tess_words_free(&tw);
            free(l2);
        }
        free(neg);
        if (stop && *stop) { free(raw); free(half); goto stopped; }
        if (finish(&wl, p->red, p->w, p->h, lines, p->zoom, r, 0) < 0) { free(raw); free(half); goto oom; }
        mk_ocr_wlist_free(&wl);
        if (builtin && p->green) {                                                                             /* with the red ink: its own lines, and those it touches */
            mk_ink_line *l2 = NULL;
            int n2 = mk_ink_lines(p->green, p->w, p->h, p->dpi, MAX_LINES, &l2, &left), k = 0, did = n2 < 0 ? -1 : 0;
            for (i = 0; i < n2; i++) if (has_red(p, &l2[i])) l2[k++] = l2[i];
            if (k > 0) did = tess(rd, p->green, p, l2, k, stop, PAGE_MS / 3, &tw);
            if (did != 0 || left > 0) r->st.partial = 1;
            if (k > 0 && did >= 0 && (take(&wl, &tw, 0) < 0 || finish(&wl, p->green, p->w, p->h, k, p->zoom, r, MK_OCR_RED) < 0)) { free(l2); free(raw); free(half); goto oom; }
            mk_ocr_wlist_free(&wl);
            mk_tess_words_free(&tw);
            free(l2);
        }
        if (builtin && read_large(rd, p, half, hw, hh, stop, r) < 0) { free(raw); goto oom; }
        else if (!builtin) free(half);
        if (raw) { free(p->red); p->red = raw; }
        if (!builtin) { snprintf(r->code, sizeof r->code, "OCR_FAILED"); snprintf(r->why, sizeof r->why, "%s", rd->why[0] ? rd->why : "the built-in engine failed"); }
        if (stop && *stop) goto stopped;
    }
    if (engines & MK_OCR_WINDOWS) {
        char code[32] = "", why[200] = "";
        if (mk_ocr_win_read(o ? o->lang : NULL, p->red, p->w, p->h, stop, &wl, r->st.lang, sizeof r->st.lang, code, sizeof code, why, sizeof why) == 0) {
            windows = 1;
            unturn_words(&wl, p->w, p->h);                                                                       /* the engine's frame is its own deskewed bitmap */
            if (!builtin) r->st.lines += wl.nlines;
            if (finish(&wl, p->red, p->w, p->h, wl.nlines, p->zoom, r, MK_OCR_WIN) < 0) goto oom;
            mk_ocr_wlist_free(&wl);
        } else if (!(engines & MK_OCR_BUILTIN)) { snprintf(r->code, sizeof r->code, "%s", code); snprintf(r->why, sizeof r->why, "%s", why); }
        if (stop && *stop) goto stopped;
    }
    r->st.engines = (builtin ? MK_OCR_BUILTIN : 0) | (windows ? MK_OCR_WINDOWS : 0);
    free(l);
    r->st.ms_ocr = mk_os_now_ms() - t0;
    if (!builtin && !windows) { if (!r->code[0]) snprintf(r->code, sizeof r->code, "OCR_FAILED"); mk_ocr_result_free(r); return strcmp(r->code, "OCR_FAILED") ? MK_E_UNSUPPORTED : MK_E_INTERNAL; }
    r->code[0] = r->why[0] = '\0';
    return MK_OK;
stopped:
    free(l); mk_ocr_wlist_free(&wl); mk_tess_words_free(&tw); mk_ocr_result_free(r);
    snprintf(r->code, sizeof r->code, "CANCELLED"); snprintf(r->why, sizeof r->why, "stopped");
    return MK_E_CANCELLED;
oom:
    free(l); mk_ocr_wlist_free(&wl); mk_tess_words_free(&tw); mk_ocr_result_free(r);
    snprintf(r->code, sizeof r->code, "INTERNAL"); snprintf(r->why, sizeof r->why, "out of memory");
    return MK_E_INTERNAL;
}
