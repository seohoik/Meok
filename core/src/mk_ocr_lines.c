/* mk_ocr_lines.c: where the lines of text are on a grey picture (1.1, mk_ocr_lines.h says why).
 *
 * The steps of mk_ink_lines:
 *   1. ink: a pixel darker than the middle between the paper and the darkest ink around it (tiles of 6 pt, the neighbourhood is five tiles wide), so a shaded cell or a grey copy does
 *      not become ink as a whole; and clearly darker than the average there, so the grain of a copied card does not either;
 *   2. rules: runs of ink that are long and thin are taken out of the ink and painted with the paper around them; the upright ones are remembered, because the text on both sides of one
 *      belongs to two cells;
 *   3. pieces: the connected groups of ink, without specks and without what is too large to be a letter;
 *   4. syllables: the parts of a Hangul syllable stand above each other; parts that nearly touch and together are about square are one piece ("주" is two of them, and without this step
 *      the word would become two lines, one of the upper halves and one of the lower);
 *   5. lines: pieces that stand beside each other at the same height, with no upright rule between them, are one line; a line that lies inside another one joins it.
 * All sizes are in points and become pixels by the resolution of the picture. Everything is bounded: a page of noise gives more pieces than letters, and then only the larger ones count. */
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "mk_ocr_lines.h"

#define PT(x) ((float)(x) * (float)dpi / 72.0f)
#define MAX_PIECES 120000

static int imin(int a, int b) { return a < b ? a : b; }
static int imax(int a, int b) { return a > b ? a : b; }

/* ---------------------------------------------------------------- 1. ink */

/* One byte a pixel: 1 for ink. *paper (malloc'd, one byte a tile) and *tile say what the paper is like there. NULL when out of memory. */
static unsigned char *ink_of(const unsigned char *g, int w, int h, int dpi, unsigned char **paper, int *tile, int *tilesx)
{
    int ts = imax(4, (int)PT(6)), tx = (w + ts - 1) / ts, ty = (h + ts - 1) / ts, x, y, i, j;
    size_t nt = (size_t)tx * (size_t)ty;
    unsigned char *lo = (unsigned char *)malloc(nt), *hi = (unsigned char *)malloc(nt), *thr = (unsigned char *)malloc(nt), *pap = (unsigned char *)malloc(nt);
    unsigned char *b = (unsigned char *)malloc((size_t)w * (size_t)h);
    unsigned *sum = (unsigned *)calloc(nt, sizeof *sum), *cnt = (unsigned *)calloc(nt, sizeof *cnt);
    if (!lo || !hi || !thr || !pap || !b || !sum || !cnt) { free(lo); free(hi); free(thr); free(pap); free(b); free(sum); free(cnt); return NULL; }
    memset(lo, 255, nt);
    memset(hi, 0, nt);
    for (y = 0; y < h; y++) {
        const unsigned char *r = g + (size_t)y * (size_t)w;
        size_t t = (size_t)(y / ts) * (size_t)tx;
        for (i = 0, x = 0; i < tx; i++, t++) {
            int e = imin(x + ts, w), mn = lo[t], mx = hi[t], x0 = x;
            unsigned q = 0;
            for (; x < e; x++) { if (r[x] < mn) mn = r[x]; if (r[x] > mx) mx = r[x]; q += r[x]; }
            lo[t] = (unsigned char)mn; hi[t] = (unsigned char)mx; sum[t] += q; cnt[t] += (unsigned)(e - x0);
        }
    }
    for (j = 0; j < ty; j++) for (i = 0; i < tx; i++) {
        int a, c, mn = 255, mx = 0, own, mean, th;
        unsigned long long q = 0, m = 0;
        for (c = imax(0, j - 2); c <= imin(ty - 1, j + 2); c++) for (a = imax(0, i - 2); a <= imin(tx - 1, i + 2); a++) {
            int k = c * tx + a;
            if (lo[k] < mn) mn = lo[k];
            if (hi[k] > mx) mx = hi[k];
            q += sum[k]; m += cnt[k];
        }
        mean = m ? (int)(q / m) : 255;
        own = hi[j * tx + i];                                                   /* a shaded cell: the paper of the tile itself is darker than the paper around it */
        if (own > mn + 60 && own < mx) mx = own;
        pap[j * tx + i] = (unsigned char)mx;
        th = imin(mn + (mx - mn) * 11 / 20, (mn * 3 + mean * 7) / 10);
        thr[j * tx + i] = (unsigned char)(mean - mn < 28 && mx - mn < 70 ? 0 : mx - mn < 40 ? 0 : th);
    }
    free(sum); free(cnt);
    for (y = 0; y < h; y++) {
        const unsigned char *r = g + (size_t)y * (size_t)w, *t = thr + (size_t)(y / ts) * (size_t)tx;
        unsigned char *o = b + (size_t)y * (size_t)w;
        for (i = 0, x = 0; i < tx; i++) { int e = imin(x + ts, w), v = t[i]; for (; x < e; x++) o[x] = r[x] < v; }
    }
    free(lo); free(hi); free(thr);
    if (paper) *paper = pap; else free(pap);
    if (tile) *tile = ts;
    if (tilesx) *tilesx = tx;
    return b;
}

/* ---------------------------------------------------------------- the tilt */

/* The unevenness of the row sums of the picture sheared by the slope `s`: the higher, the better the rows agree with the lines of text. */
static double shear_score(const unsigned char *small, int w, int h, double s, int *sum, int nsum)
{
    int x, y, off = (nsum - h) / 2;
    double e = 0.0;
    memset(sum, 0, (size_t)nsum * sizeof *sum);
    for (x = 0; x < w; x++) {
        int d = off - (int)floor((x - w * 0.5) * s + 0.5);
        const unsigned char *p = small + x;
        for (y = 0; y < h; y++, p += w) if (*p) { int r = y + d; if (r >= 0 && r < nsum) sum[r] += *p; }
    }
    for (y = 1; y < nsum; y++) { double v = (double)sum[y] - (double)sum[y - 1]; e += v * v; }
    return e;
}

double mk_ink_tilt(const unsigned char *grey, int w, int h, int dpi, double *score)
{
    int f = imax(1, (int)(dpi / 90.0 + 0.5)), sw = w / f, sh = h / f, x, y, i, nsum, *sum;
    unsigned char *b, *s;
    double best = -1.0, at = 0.0, step, lim = 6.0, total = 0.0;
    if (score) *score = 0.0;
    if (sw < 40 || sh < 40) return 0.0;
    b = ink_of(grey, w, h, dpi, NULL, NULL, NULL);
    s = (unsigned char *)calloc((size_t)sw * (size_t)sh, 1);
    nsum = sh + 2 * (int)(sw * 0.06) + 8;
    sum = (int *)malloc((size_t)nsum * sizeof *sum);
    if (!b || !s || !sum) { free(b); free(s); free(sum); return 0.0; }
    for (y = 0; y < sh * f; y++) for (x = 0; x < sw * f; x++) if (b[(size_t)y * (size_t)w + (size_t)x] && s[(size_t)(y / f) * (size_t)sw + (size_t)(x / f)] < 16) s[(size_t)(y / f) * (size_t)sw + (size_t)(x / f)]++;
    free(b);
    for (i = 0; i < sw * sh; i++) { if (s[i] * 3 < f * f) s[i] = 0; total += s[i]; }      /* a cell that is a third ink; specks go */
    if (total > 200.0) {
        for (step = 0.5; step > 0.04; step /= 5.0) {
            double from = best < 0 ? -lim : at - 4.0 * step, to = best < 0 ? lim : at + 4.0 * step, a, c = at;
            for (a = from; a <= to + 1e-9; a += step) {
                double v = shear_score(s, sw, sh, tan(a * 3.14159265358979 / 180.0), sum, nsum) * (1.0 - 0.002 * fabs(a));
                if (v > best) { best = v; c = a; }
            }
            at = c;
        }
        if (score) *score = best / (total * total) * (double)sh;
    }
    free(s); free(sum);
    return fabs(at) > 5.9 ? 0.0 : at;
}

unsigned char *mk_ink_level(const unsigned char *g, int w, int h, double deg)
{
    unsigned char *o = (unsigned char *)malloc((size_t)w * (size_t)h);
    double a = deg * 3.14159265358979 / 180.0, ca = cos(a), sa = sin(a), cx = w * 0.5, cy = h * 0.5;
    int x, y, dx = (int)(ca * 65536.0), dy = (int)(sa * 65536.0);
    if (!o) return NULL;
    for (y = 0; y < h; y++) {                                                    /* the point (x, y) of the level picture lies at the turned place in the tilted one; 16.16 fixed point, bilinear */
        double u0 = (0.5 - cx) * ca - (y + 0.5 - cy) * sa + cx - 0.5, v0 = (0.5 - cx) * sa + (y + 0.5 - cy) * ca + cy - 0.5;
        int64_t u = (int64_t)(u0 * 65536.0), v = (int64_t)(v0 * 65536.0);
        unsigned char *r = o + (size_t)y * (size_t)w;
        for (x = 0; x < w; x++, u += dx, v += dy) {
            int ix = (int)(u >> 16), iy = (int)(v >> 16), fx = (int)((u >> 8) & 255), fy = (int)((v >> 8) & 255);
            const unsigned char *p;
            if (ix < 0 || iy < 0 || ix >= w - 1 || iy >= h - 1) { r[x] = ix < -1 || iy < -1 || ix > w || iy > h ? 255 : g[(size_t)imin(imax(iy, 0), h - 1) * (size_t)w + (size_t)imin(imax(ix, 0), w - 1)]; continue; }
            p = g + (size_t)iy * (size_t)w + (size_t)ix;
            r[x] = (unsigned char)(((p[0] * (256 - fx) + p[1] * fx) * (256 - fy) + (p[w] * (256 - fx) + p[w + 1] * fx) * fy + 32768) >> 16);
        }
    }
    return o;
}

unsigned char *mk_ink_turn(const unsigned char *g, int w, int h, int q, int *nw, int *nh)
{
    unsigned char *o = (unsigned char *)malloc((size_t)w * (size_t)h);
    int x, y, W, H;
    if (!o) return NULL;
    q &= 3;
    W = q & 1 ? h : w; H = q & 1 ? w : h;
    for (y = 0; y < H; y++) for (x = 0; x < W; x++) {
        size_t at = q == 1 ? (size_t)(h - 1 - x) * (size_t)w + (size_t)y : q == 2 ? (size_t)(h - 1 - y) * (size_t)w + (size_t)(w - 1 - x) : q == 3 ? (size_t)x * (size_t)w + (size_t)(w - 1 - y) : (size_t)y * (size_t)w + (size_t)x;
        o[(size_t)y * (size_t)W + (size_t)x] = g[at];
    }
    *nw = W; *nh = H;
    return o;
}

/* ---------------------------------------------------------------- 2. rules */

typedef struct { int x, y0, y1; } vrule;
typedef struct { vrule *a; int n, cap; } vrules;

static void paint(unsigned char *g, int w, int x0, int y0, int x1, int y1, const unsigned char *pap, int ts, int tx)
{
    int x, y;
    for (y = y0; y < y1; y++) for (x = x0; x < x1; x++) g[(size_t)y * (size_t)w + (size_t)x] = pap[(y / ts) * tx + x / ts];
}

/* Runs that are at least `len` pixels long and whose ink is at most `thick` pixels across at most of their places. Shorter ones (half of `len`) count when they are 16 times as long as they are
 * thick: a rule between two crossings is, the stroke of a large letter is not. A rule of a scan is not quite straight: after levelling it still moves by a row now and then, so a run may
 * continue one row above or below. A run is followed from each place where it starts, and thick bands with a ragged edge have thousands of starts that all run to the same end: when the whole
 * picture has taken RULE_WORK looks per pixel, the rest of it keeps its rules (a page of print takes about two, one that is white on black twenty). */
#define RULE_WORK 64
static void take_rules(unsigned char *b, unsigned char *g, int w, int h, int upright, int len, int thick, const unsigned char *pap, int ts, int tx, vrules *vr)
{
    int N = upright ? w : h, M = upright ? h : w, a, c;                          /* a: the row (or column) of the run, c: the place along it */
    size_t sa = upright ? 1 : (size_t)w, sc = upright ? (size_t)w : 1;
    long long work = (long long)w * h * RULE_WORK;
    for (a = 0; a < N && work > 0; a++) {
        for (c = 0; c < M; c++) {
            int e = c, row = a, k, thin = 0, seen = 0, mass = 0, isrule;
            if (b[(size_t)a * sa + (size_t)c * sc] != 1) continue;
            if (a > 0 && b[(size_t)(a - 1) * sa + (size_t)c * sc] == 1 && (c == 0 || b[(size_t)(a - 1) * sa + (size_t)(c - 1) * sc] == 1)) {      /* the row above has this run already: only its first row starts one */
                while (c + 1 < M && b[(size_t)a * sa + (size_t)(c + 1) * sc] == 1) c++;
                continue;
            }
            for (;;) {                                                            /* follow it */
                if (e + 1 >= M) break;
                if (b[(size_t)row * sa + (size_t)(e + 1) * sc] == 1) { e++; continue; }
                if (row + 1 < N && b[(size_t)(row + 1) * sa + (size_t)(e + 1) * sc] == 1) { row++; e++; continue; }
                if (row > 0 && b[(size_t)(row - 1) * sa + (size_t)(e + 1) * sc] == 1) { row--; e++; continue; }
                break;
            }
            work -= e - c + 1;
            if (work <= 0) break;
            if (e - c + 1 < len / 2) { while (c + 1 <= e && b[(size_t)a * sa + (size_t)(c + 1) * sc] == 1) c++; continue; }
            for (row = a, k = c; k <= e; k++) {                                   /* how thick is it? */
                int up = 0, dn = 0;
                if (b[(size_t)row * sa + (size_t)k * sc] != 1) { if (row + 1 < N && b[(size_t)(row + 1) * sa + (size_t)k * sc] == 1) row++; else if (row > 0) row--; }
                while (up <= thick && row - up - 1 >= 0 && b[(size_t)(row - up - 1) * sa + (size_t)k * sc] == 1) up++;
                while (dn <= thick && row + dn + 1 < N && b[(size_t)(row + dn + 1) * sa + (size_t)k * sc] == 1) dn++;
                seen++; mass += up + dn + 1; if (up + dn + 1 <= thick) thin++;
            }
            work -= mass;
            isrule = seen >= len ? thin * 10 >= seen * 6 : thin * 10 >= seen * 9 && (long long)mass * 16 <= (long long)seen * seen;
            if (isrule) {
                int lo = N, hi = 0;
                for (row = a, k = c; k <= e; k++) {
                    int up = 0, dn = 0, q;
                    if (b[(size_t)row * sa + (size_t)k * sc] != 1) { if (row + 1 < N && b[(size_t)(row + 1) * sa + (size_t)k * sc] == 1) row++; else if (row > 0) row--; }
                    while (up <= thick && row - up - 1 >= 0 && b[(size_t)(row - up - 1) * sa + (size_t)k * sc] == 1) up++;
                    while (dn <= thick && row + dn + 1 < N && b[(size_t)(row + dn + 1) * sa + (size_t)k * sc] == 1) dn++;
                    if (up + dn + 1 > thick) continue;                             /* a letter that touches the rule keeps its ink */
                    lo = imin(lo, row - up); hi = imax(hi, row + dn);
                    for (q = row - up; q <= row + dn; q++) b[(size_t)q * sa + (size_t)k * sc] = 2;
                    if (upright) paint(g, w, imax(0, row - up - 1), k, imin(w, row + dn + 2), k + 1, pap, ts, tx);
                    else paint(g, w, k, imax(0, row - up - 1), k + 1, imin(h, row + dn + 2), pap, ts, tx);
                }
                if (upright && lo <= hi) {
                    if (vr->n == vr->cap) { int nc = vr->cap ? vr->cap * 2 : 64; vrule *n = (vrule *)realloc(vr->a, (size_t)nc * sizeof *n); if (n) { vr->a = n; vr->cap = nc; } }
                    if (vr->n < vr->cap) { vr->a[vr->n].x = (lo + hi) / 2; vr->a[vr->n].y0 = c; vr->a[vr->n].y1 = e; vr->n++; }
                }
            }
            while (c + 1 <= e && b[(size_t)a * sa + (size_t)(c + 1) * sc] != 0) c++;
        }
    }
}

/* ---------------------------------------------------------------- 3. pieces */

typedef struct { int x0, y0, x1, y1, area, up; } piece;                          /* up: the piece it belongs to while labels are joined, later the line */

static int root(piece *p, int i) { while (p[i].up != i) { p[i].up = p[p[i].up].up; i = p[i].up; } return i; }

static int join(piece *p, int a, int b)
{
    a = root(p, a); b = root(p, b);
    if (a == b) return a;
    if (b < a) { int t = a; a = b; b = t; }
    p[b].up = a;
    if (p[b].x0 < p[a].x0) p[a].x0 = p[b].x0;
    if (p[b].y0 < p[a].y0) p[a].y0 = p[b].y0;
    if (p[b].x1 > p[a].x1) p[a].x1 = p[b].x1;
    if (p[b].y1 > p[a].y1) p[a].y1 = p[b].y1;
    p[a].area += p[b].area;
    return a;
}

/* The connected groups of ink (runs of rows that touch, corners included). The number of pieces, -1 when out of memory. */
static int pieces_of(const unsigned char *b, int w, int h, piece **out)
{
    typedef struct { int x0, x1, id; } run;
    run *prev, *cur, *t;
    piece *p = NULL;
    int n = 0, cap = 0, np = 0, nc, x, y, i;
    prev = (run *)malloc((size_t)(w / 2 + 2) * sizeof *prev);
    cur = (run *)malloc((size_t)(w / 2 + 2) * sizeof *cur);
    if (!prev || !cur) { free(prev); free(cur); return -1; }
    for (y = 0; y < h; y++) {
        const unsigned char *r = b + (size_t)y * (size_t)w;
        int k = 0;
        nc = 0;
        for (x = 0; x < w; x++) {
            int x0, id = -1, q;
            if (r[x] != 1) continue;
            x0 = x;
            while (x < w && r[x] == 1) x++;
            while (k < np && prev[k].x1 < x0) k++;                               /* x1 is exclusive: touching at a corner counts */
            for (q = k; q < np && prev[q].x0 <= x; q++) id = id < 0 ? root(p, prev[q].id) : join(p, id, prev[q].id);
            if (id < 0) {
                if (n == cap) {
                    int c2 = cap ? cap * 2 : 4096;
                    piece *m = (piece *)realloc(p, (size_t)c2 * sizeof *m);
                    if (!m) { free(prev); free(cur); free(p); return -1; }
                    p = m; cap = c2;
                }
                p[n].x0 = x0; p[n].x1 = x; p[n].y0 = y; p[n].y1 = y + 1; p[n].area = 0; p[n].up = n;
                id = n++;
            }
            if (x0 < p[id].x0) p[id].x0 = x0;
            if (x > p[id].x1) p[id].x1 = x;
            p[id].y1 = y + 1;
            p[id].area += x - x0;
            cur[nc].x0 = x0; cur[nc].x1 = x; cur[nc].id = id; nc++;
        }
        t = prev; prev = cur; cur = t; np = nc;
    }
    free(prev); free(cur);
    for (i = 0, x = 0; i < n; i++) if (p[i].up == i) { p[x] = p[i]; x++; }
    *out = p;
    return x;
}

/* ---------------------------------------------------------------- 4. lines */

static int by_x(const void *a, const void *b) { const piece *p = (const piece *)a, *q = (const piece *)b; return p->x0 != q->x0 ? (p->x0 < q->x0 ? -1 : 1) : p->y0 < q->y0 ? -1 : p->y0 > q->y0; }
static int by_area(const void *a, const void *b) { const piece *p = (const piece *)a, *q = (const piece *)b; return p->area > q->area ? -1 : p->area < q->area; }
static int by_vx(const void *a, const void *b) { const vrule *p = (const vrule *)a, *q = (const vrule *)b; return p->x < q->x ? -1 : p->x > q->x; }

/* Is there an upright rule between the columns x0 and x1 that crosses the rows y0 to y1? */
static int ruled(const vrules *v, int x0, int x1, int y0, int y1)
{
    int lo = 0, hi = v->n, i;
    while (lo < hi) { int m = (lo + hi) / 2; if (v->a[m].x < x0) lo = m + 1; else hi = m; }
    for (i = lo; i < v->n && v->a[i].x <= x1; i++) if (v->a[i].y0 <= y0 + (y1 - y0) / 3 && v->a[i].y1 >= y1 - (y1 - y0) / 3) return 1;
    return 0;
}

static int by_reading(const void *a, const void *b)
{
    const mk_ink_line *p = (const mk_ink_line *)a, *q = (const mk_ink_line *)b;
    if (p->y0 != q->y0) return p->y0 < q->y0 ? -1 : 1;
    return p->x0 < q->x0 ? -1 : p->x0 > q->x0;
}

/* Parts of one syllable become one piece; returns how many are left. The pieces are sorted by their left edge, so the search for a partner ends where a piece begins to the right of it. */
static int syllables(piece *p, int n, int dpi)
{
    int pass, i, j, m, changed = 1, slack = imax(1, (int)PT(0.4)), most = (int)PT(45);
    for (pass = 0; pass < 4 && changed; pass++) {
        changed = 0;
        qsort(p, (size_t)n, sizeof *p, by_x);
        for (i = 0; i < n; i++) p[i].up = i;
        for (i = 0; i < n; i++) {
            int tries = 0;
            if (p[i].up != i) continue;
            for (j = i + 1; j < n && p[j].x0 < p[i].x1 && tries < 400; j++, tries++) {
                int wi = p[i].x1 - p[i].x0, wj = p[j].x1 - p[j].x0, ox = imin(p[i].x1, p[j].x1) - p[j].x0, gap, uw, uh;
                if (p[j].up != j || ox * 2 < imin(wi, wj)) continue;
                gap = imax(p[i].y0, p[j].y0) - imin(p[i].y1, p[j].y1);
                uw = imax(p[i].x1, p[j].x1) - imin(p[i].x0, p[j].x0); uh = imax(p[i].y1, p[j].y1) - imin(p[i].y0, p[j].y0);
                if (gap > uw * 9 / 50 + slack || uh > uw * 6 / 5 + slack || uh > most) continue;
                p[i].x0 = imin(p[i].x0, p[j].x0); p[i].y0 = imin(p[i].y0, p[j].y0); p[i].x1 = imax(p[i].x1, p[j].x1); p[i].y1 = imax(p[i].y1, p[j].y1);
                p[i].area += p[j].area; p[j].up = i; changed = 1;
            }
        }
        for (i = 0, m = 0; i < n; i++) if (p[i].up == i) p[m++] = p[i];
        n = m;
    }
    return n;
}

int mk_ink_lines(unsigned char *grey, int w, int h, int dpi, int max_lines, mk_ink_line **out, int *left_out)
{
    unsigned char *b, *pap = NULL;
    int ts, tx, n, i, j, k, m = 0, nl = 0, band, nb, changed, pass;
    piece *p = NULL;
    vrules vr;
    int *head = NULL, *next = NULL;
    mk_ink_line *ln = NULL;
    *out = NULL;
    if (left_out) *left_out = 0;
    memset(&vr, 0, sizeof vr);
    b = ink_of(grey, w, h, dpi, &pap, &ts, &tx);
    if (!b) return -1;
    take_rules(b, grey, w, h, 0, (int)PT(34), imax(2, (int)PT(3)), pap, ts, tx, &vr);
    take_rules(b, grey, w, h, 1, (int)PT(28), imax(2, (int)PT(3)), pap, ts, tx, &vr);
    if (vr.n > 1) qsort(vr.a, (size_t)vr.n, sizeof *vr.a, by_vx);
    n = pieces_of(b, w, h, &p);
    free(b); free(pap);
    if (n < 0) { free(vr.a); return -1; }
    for (i = 0; i < n; i++) {                                                    /* specks and what is too large for a letter */
        int pw = p[i].x1 - p[i].x0, ph = p[i].y1 - p[i].y0;
        if (imax(pw, ph) < PT(1.2) || p[i].area < PT(0.6) * PT(0.6) || ph > PT(60)) continue;
        if (pw > PT(130) && ph > PT(26)) continue;                               /* letters that touch make one wide piece, but a low one */
        if (ph > PT(20) && pw > PT(20) && (double)p[i].area > 0.72 * (double)pw * (double)ph) continue;      /* a block of ink: a photograph, a black cell */
        p[m++] = p[i];
    }
    n = m;
    if (n > MAX_PIECES) { qsort(p, (size_t)n, sizeof *p, by_area); n = MAX_PIECES; }
    if (n == 0) { free(p); free(vr.a); return 0; }
    n = syllables(p, n, dpi);
    qsort(p, (size_t)n, sizeof *p, by_x);
    for (i = 0; i < n; i++) p[i].up = i;
    /* pieces side by side: each looks to the right along the bands of rows it covers */
    band = imax(4, (int)PT(8)); nb = h / band + 1;
    head = (int *)malloc((size_t)nb * sizeof *head);
    next = (int *)malloc((size_t)n * sizeof *next);
    if (!head || !next) { free(head); free(next); free(p); free(vr.a); return -1; }
    {
        piece *q = (piece *)malloc((size_t)n * sizeof *q);                      /* the pieces as they are; p[].up and the boxes in p grow */
        if (!q) { free(head); free(next); free(p); free(vr.a); return -1; }
        memcpy(q, p, (size_t)n * sizeof *q);
        for (pass = 0; pass < 2; pass++) {                                      /* two passes, the bands moved by half a band, so a neighbour just across a border is met as well */
            for (i = 0; i < nb; i++) head[i] = -1;
            for (i = 0; i < n; i++) {                                           /* left to right: the last pieces of each band are the neighbours on the left */
                int b0 = (q[i].y0 + pass * band / 2) / band, b1 = (q[i].y1 - 1 + pass * band / 2) / band, bb, hi2 = q[i].y1 - q[i].y0;
                for (bb = b0; bb <= b1 && bb < nb; bb++) {
                    int tries = 0;
                    for (j = head[bb]; j >= 0 && tries < 24; j = next[j], tries++) {
                        int hj = q[j].y1 - q[j].y0, mh = imax(imax(hi2, hj), (int)PT(6)), gap = q[i].x0 - q[j].x1, ov = imin(q[i].y1, q[j].y1) - imax(q[i].y0, q[j].y0);
                        if (hj > 3 * imax(hi2, (int)PT(5)) || hi2 > 3 * imax(hj, (int)PT(5))) continue;       /* a comma beside a letter is fine, a letter beside a stamp is not */
                        if (gap > mh * 5 / 4) continue;
                        if (ov * 10 < imin(hi2, hj) * 4) continue;
                        if (gap > 0 && ruled(&vr, q[j].x1 - 1, q[i].x0 + 1, imax(q[i].y0, q[j].y0), imin(q[i].y1, q[j].y1))) continue;
                        join(p, i, j);
                    }
                }
                next[i] = b0 < nb ? head[b0] : -1;
                if (b0 < nb) head[b0] = i;
            }
        }
        free(q);
    }
    for (i = 0, m = 0; i < n; i++) if (p[i].up == i) { piece r = p[i]; r.up = 0; p[m++] = r; }
    n = m;
    /* a syllable is made of parts above and below each other: groups that overlap (or nearly touch) and together are not taller than a line become one */
    for (pass = 0, changed = 1; changed && pass < 6; pass++) {
        changed = 0;
        qsort(p, (size_t)n, sizeof *p, by_x);
        for (i = 0; i < n; i++) p[i].up = i;
        for (i = 0; i < n; i++) {
            if (p[i].up != i) continue;
            for (j = i + 1; j < n && p[j].x0 <= p[i].x1 + (int)PT(12); j++) {
                int hi3 = p[i].y1 - p[i].y0, hj, ov, gap, uh, mx;
                if (p[j].up != j) continue;
                hj = p[j].y1 - p[j].y0; ov = imin(p[i].y1, p[j].y1) - imax(p[i].y0, p[j].y0); gap = imax(p[i].x0, p[j].x0) - imin(p[i].x1, p[j].x1);
                uh = imax(p[i].y1, p[j].y1) - imin(p[i].y0, p[j].y0); mx = imax(hi3, hj);
                if (mx > PT(9) && mx * 2 > 5 * imin(hi3, hj) && imin(hi3, hj) > (int)PT(4)) continue;      /* letters and something much taller: a stamp, a photograph */
                if (gap <= 0) {                                                  /* above each other */
                    if (!(ov * 10 >= imin(hi3, hj) * 5 || (ov >= -(int)(0.12f * (float)mx) && uh <= mx * 7 / 4 + 1 && imin(hi3, hj) * 10 < mx * 7))) continue;
                } else {
                    if (gap > imax(mx, (int)PT(6)) * 5 / 4 || ov * 10 < imin(hi3, hj) * 5) continue;
                    if (ruled(&vr, imin(p[i].x1, p[j].x1) - 1, imax(p[i].x0, p[j].x0) + 1, imax(p[i].y0, p[j].y0), imin(p[i].y1, p[j].y1))) continue;
                }
                if (uh > (int)PT(60)) continue;
                p[i].x0 = imin(p[i].x0, p[j].x0); p[i].y0 = imin(p[i].y0, p[j].y0); p[i].x1 = imax(p[i].x1, p[j].x1); p[i].y1 = imax(p[i].y1, p[j].y1);
                p[i].area += p[j].area; p[j].up = i; changed = 1;
            }
        }
        for (i = 0, m = 0; i < n; i++) if (p[i].up == i) p[m++] = p[i];
        n = m;
    }
    free(head); free(next); free(vr.a);
    ln = (mk_ink_line *)malloc((size_t)n * sizeof *ln);
    if (!ln) { free(p); return -1; }
    qsort(p, (size_t)n, sizeof *p, by_area);
    for (i = 0; i < n; i++) {
        int lw = p[i].x1 - p[i].x0, lh = p[i].y1 - p[i].y0;
        if (lh < PT(3.2) || lw < PT(2.5) || (lw < PT(6) && lh < PT(6))) continue;       /* a stroke, a dot, a dash */
        if (nl >= max_lines) { if (left_out) ++*left_out; continue; }
        ln[nl].x0 = p[i].x0; ln[nl].y0 = p[i].y0; ln[nl].x1 = p[i].x1; ln[nl].y1 = p[i].y1; ln[nl].size = lh; nl++;
    }
    free(p);
    qsort(ln, (size_t)nl, sizeof *ln, by_reading);
    for (k = 0; k < nl; k++) {                                                   /* rows: a line whose middle lies in the line before belongs beside it, left to right */
        int e = k + 1, y1 = ln[k].y1, y0 = ln[k].y0;
        while (e < nl && (ln[e].y0 + ln[e].y1) / 2 < y1 && ln[e].y0 < (y0 + y1) / 2) e++;
        for (i = k + 1; i < e; i++) { mk_ink_line t = ln[i]; for (j = i; j > k && ln[j - 1].x0 > t.x0; j--) ln[j] = ln[j - 1]; ln[j] = t; }
        k = e - 1;
    }
    *out = ln;
    return nl;
}
