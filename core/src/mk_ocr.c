/* mk_ocr.c: the text in scanned pages, the side of the document (design 5.4.5, WP-2.5; rebuilt for 1.1).
 *
 * What it is for. A scanned page has no text to search. Here its picture is read into an in-memory index, so that the matchers can propose marks on it. Nothing is ever written into the PDF.
 * The verifier (V10) reads the rendering of a redacted picture page the same way and fails when a target can still be read.
 *
 * Who does what. This file has the cache of the session and the batch: which pages need it, their pictures (rendered on the doc thread, the only one that may touch the document), the queue, the
 * worker threads, and the results, kept again on the doc thread. mk_ocr_read.c turns one picture into words (built-in engine: mk_tess.cpp; Windows' own: mk_ocr_win.c); it knows no document.
 *
 * Failure is loud and never a partial result that looks whole: a page that could not be read has no entry and is reported with a code (OCR_UNAVAILABLE, OCR_NO_LANGUAGE, OCR_FAILED), a page
 * that was read in part says so (mk_ocr_stats.partial), and lines that the engine is not confident of are counted (unsure). */
#include <math.h>
#include <process.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <windows.h>

#include "mk_priv.h"
#include "mk_text.h"
#include "mk_ocr.h"
#include "mk_ocr_read.h"
#include "mk_tess.h"

#define DPI          200                     /* measured on 44 invented pages (letters, tables, forms, copies of cards; clean, noisy, faxed, stamped): 200 reads as well as 300 and better than 400 */
#define MAX_SIDE     8000
#define MAX_PIXELS   24.0e6                  /* A3 at 280 dpi */
#define MAX_THREADS  6
#define IN_FLIGHT    (192u << 20)            /* bytes of pictures that wait for a reader; one page may always wait */

/* ================================================================ what this PC offers */

int mk_ocr_probe(mk_ocr_caps *c)
{
    mk_ocr_caps x;
    memset(&x, 0, sizeof x);
    x.windows = mk_ocr_win_probe(x.languages, sizeof x.languages, &x.max_image_dimension, x.why, sizeof x.why);
    snprintf(x.builtin, sizeof x.builtin, "Tesseract %s (ko, Latin)", mk_tess_version());
    x.ok = 1;
    if (c) *c = x;
    return 1;
}

/* ================================================================ what a page looked like when it was read
 *
 * What was read of a page stays good while the page shows the same: a highlight on page 3 must not cost the reading of two hundred others. The print of a page is a number over what is drawn
 * from its content (boxes, content streams, pictures, forms) and one number for each annotation. After a change of the document (generation) an entry is kept when the content is the same, every
 * annotation that was there is still there as it was (one that is taken away may bare something nobody has read), and nothing was added but notes, marks, shapes and typed text, whose words the
 * search reads from the annotation itself. A page that cannot be judged (too much on it, an error) counts as changed. */

enum { PRINT_ANNOTS = 48, PRINT_OBJS = 20000, PRINT_SEEN = 2000 };
typedef struct { uint64_t page, annot[PRINT_ANNOTS]; unsigned char plain[PRINT_ANNOTS]; int n; } ocr_print;      /* page 0: not known; plain: may be added without a new reading */
typedef struct { uint64_t h; int seen[PRINT_SEEN]; int nseen, left; } print_run;

static uint64_t mix_bytes(uint64_t h, const void *p, size_t n)
{
    const unsigned char *b = (const unsigned char *)p;
    uint64_t w;
    h ^= (uint64_t)n;
    for (; n >= 8; b += 8, n -= 8) { memcpy(&w, b, 8); h = (h ^ w) * 0x9E3779B97F4A7C15ull; h ^= h >> 32; }
    w = 0;
    if (n) memcpy(&w, b, n);
    h = (h ^ w) * 0x9E3779B97F4A7C15ull;
    return h ^ h >> 29;
}

static void print_obj(fz_context *ctx, print_run *p, pdf_obj *o, int depth)
{
    static const char *const skip[] = { "Parent", "P", "Popup", "IRT", "M", "NM", "StructParent", "StructParents", "A", "AA", "PA", "Dest", "PieceInfo", "Metadata", "LastModified",
                                        "FontFile", "FontFile2", "FontFile3", "ToUnicode", "Length" };          /* the way back to other pages, dates and names, and font programs (a save may subset them) */
    int i, n;
    size_t k;
    if (depth > 60 || --p->left < 0) fz_throw(ctx, FZ_ERROR_LIMIT, "too much to compare");
    if (pdf_is_indirect(ctx, o)) {
        int num = pdf_to_num(ctx, o);
        for (i = 0; i < p->nseen; i++) if (p->seen[i] == num) { p->h = mix_bytes(p->h, &i, sizeof i); return; }          /* its place, not its number: a save renumbers */
        if (p->nseen == PRINT_SEEN) fz_throw(ctx, FZ_ERROR_LIMIT, "too much to compare");
        p->seen[p->nseen++] = num;
        if (pdf_is_stream(ctx, o)) {
            fz_buffer *raw = pdf_load_raw_stream(ctx, o);
            unsigned char *d;
            size_t len = fz_buffer_storage(ctx, raw, &d);
            p->h = mix_bytes(p->h, d, len);
            fz_drop_buffer(ctx, raw);
        }
    }
    if (pdf_is_dict(ctx, o)) {
        n = pdf_dict_len(ctx, o);
        p->h = mix_bytes(p->h, "d", 1);
        for (i = 0; i < n; i++) {
            const char *key = pdf_to_name(ctx, pdf_dict_get_key(ctx, o, i));
            for (k = 0; k < sizeof skip / sizeof *skip && strcmp(key, skip[k]); k++) { }
            if (k < sizeof skip / sizeof *skip) continue;
            p->h = mix_bytes(p->h, key, strlen(key));
            print_obj(ctx, p, pdf_dict_get_val(ctx, o, i), depth + 1);
        }
        p->h = mix_bytes(p->h, "e", 1);
    } else if (pdf_is_array(ctx, o)) {
        n = pdf_array_len(ctx, o);
        p->h = mix_bytes(p->h, "a", 1);
        for (i = 0; i < n; i++) print_obj(ctx, p, pdf_array_get(ctx, o, i), depth + 1);
        p->h = mix_bytes(p->h, "b", 1);
    } else if (pdf_is_name(ctx, o)) p->h = mix_bytes(p->h, pdf_to_name(ctx, o), strlen(pdf_to_name(ctx, o)));
    else if (pdf_is_number(ctx, o)) { float v = pdf_to_real(ctx, o); p->h = mix_bytes(p->h, &v, sizeof v); }
    else if (pdf_is_string(ctx, o)) { size_t len; const char *t = pdf_to_string(ctx, o, &len); p->h = mix_bytes(p->h, t, len); }
    else { i = pdf_is_bool(ctx, o) ? 1 + pdf_to_bool(ctx, o) : 0; p->h = mix_bytes(p->h, &i, sizeof i); }
}

static void page_print(mk_session *s, int page, ocr_print *out)
{
    static const char *const own[] = { "MediaBox", "CropBox", "Rotate", "Resources" };
    static const char *const plain[] = { "Highlight", "Underline", "StrikeOut", "Squiggly", "Text", "FreeText", "Square", "Circle", "Line", "Ink", "Polygon", "PolyLine", "Caret" };
    fz_context *ctx = s->ctx;
    print_run *p = (print_run *)malloc(sizeof *p);
    memset(out, 0, sizeof *out);
    if (!p) return;
    fz_try(ctx) {
        pdf_obj *pg = pdf_lookup_page_obj(ctx, s->pdf, page), *an;
        size_t k;
        int i, n;
        p->h = 1; p->nseen = 0; p->left = PRINT_OBJS;
        for (k = 0; k < sizeof own / sizeof *own; k++) print_obj(ctx, p, pdf_dict_gets_inheritable(ctx, pg, own[k]), 0);
        print_obj(ctx, p, pdf_dict_gets(ctx, pg, "UserUnit"), 0);
        print_obj(ctx, p, pdf_dict_gets(ctx, pg, "Contents"), 0);
        out->page = p->h ? p->h : 1;
        an = pdf_dict_gets(ctx, pg, "Annots");
        n = pdf_array_len(ctx, an);
        for (i = 0; i < n; i++) {
            pdf_obj *a = pdf_array_get(ctx, an, i);
            const char *sub = pdf_to_name(ctx, pdf_dict_gets(ctx, a, "Subtype"));
            if (!strcmp(sub, "Popup") || !strcmp(sub, "Link")) continue;                            /* they show nothing of their own */
            if (out->n == PRINT_ANNOTS) fz_throw(ctx, FZ_ERROR_LIMIT, "too much to compare");
            p->h = 1; p->nseen = 0; p->left = PRINT_OBJS;
            print_obj(ctx, p, a, 0);
            for (k = 0; k < sizeof plain / sizeof *plain && strcmp(sub, plain[k]); k++) { }
            out->plain[out->n] = k < sizeof plain / sizeof *plain;
            out->annot[out->n++] = p->h;
        }
    }
    fz_catch(ctx) { fz_ignore_error(ctx); memset(out, 0, sizeof *out); }
    free(p);
}

static int same_page(const ocr_print *was, const ocr_print *now)
{
    unsigned char used[PRINT_ANNOTS] = { 0 };
    int i, k;
    if (!was->page || was->page != now->page) return 0;
    for (i = 0; i < was->n; i++) {
        for (k = 0; k < now->n && (used[k] || now->annot[k] != was->annot[i]); k++) { }
        if (k == now->n) return 0;
        used[k] = 1;
    }
    for (k = 0; k < now->n; k++) if (!used[k] && !now->plain[k]) return 0;
    return 1;
}

/* ================================================================ the cache of the session */

typedef struct { int beside, plain; uint64_t pics[64]; } ocr_place;           /* beside: a typed page with pictures on it; pics: where (mk_textpage); plain: they show nothing at all (plain_pics) */
typedef struct { int page, generation; ocr_print look; ocr_place at; float pw, ph, cover; mk_ocr_result r; } ocr_entry;
typedef struct { ocr_entry *e; int n, cap; } ocr_cache;                       /* it stays when the entries go: mk_ocr_used */

void mk_ocr_cache_free(mk_session *s)
{
    ocr_cache *c;
    int i;
    if (!s || !s->ocr) return;
    c = (ocr_cache *)s->ocr;
    for (i = 0; i < c->n; i++) mk_ocr_result_free(&c->e[i].r);
    free(c->e); free(c);
    s->ocr = NULL;
}

void mk_ocr_forget(mk_session *s) { mk_ocr_cache_free(s); }

static ocr_entry *entry_find(mk_session *s, int page)
{
    ocr_cache *c = (ocr_cache *)s->ocr;
    int i;
    if (!c) return NULL;
    for (i = 0; i < c->n; i++) {
        if (c->e[i].page != page && page >= 0) continue;                   /* -1: all of them */
        if (c->e[i].generation != s->generation) {                         /* the document changed since: did this page? */
            ocr_print now;
            page_print(s, c->e[i].page, &now);
            if (!same_page(&c->e[i].look, &now)) {
                mk_ocr_result_free(&c->e[i].r);
                c->e[i] = c->e[--c->n];
                i--;
                continue;
            }
            c->e[i].generation = s->generation;
        }
        if (c->e[i].page == page) return &c->e[i];
    }
    return NULL;
}

/* An empty entry for the page (what it had is freed); NULL when out of memory. */
static ocr_entry *entry_new(mk_session *s, int page)
{
    ocr_cache *c = (ocr_cache *)s->ocr;
    ocr_entry *e = entry_find(s, page);
    if (!c) { c = (ocr_cache *)calloc(1, sizeof *c); if (!c) return NULL; s->ocr = c; }
    if (e) mk_ocr_result_free(&e->r);
    else {
        if (c->n == c->cap) {
            int nc = c->cap ? c->cap * 2 : 8;
            ocr_entry *ne = (ocr_entry *)realloc(c->e, (size_t)nc * sizeof *ne);
            if (!ne) return NULL;
            c->e = ne; c->cap = nc;
        }
        e = &c->e[c->n++];
    }
    memset(e, 0, sizeof *e);
    e->page = page; e->generation = s->generation;
    return e;
}

int mk_ocr_used(mk_session *s) { return s && s->ocr != NULL; }

int mk_ocr_have(mk_session *s, int page) { return s && entry_find(s, page) != NULL; }

int mk_ocr_page_stats(mk_session *s, int page, mk_ocr_stats *stats)
{
    ocr_entry *e = s ? entry_find(s, page) : NULL;
    if (stats) memset(stats, 0, sizeof *stats);
    if (!e) return 0;
    if (stats) *stats = e->r.st;
    return 1;
}

int mk_ocr_pages(mk_session *s, int *pages, int max)
{
    ocr_cache *c;
    int i, n = 0;
    if (!s) return 0;
    entry_find(s, -1);                                                      /* drops the stale entries */
    c = (ocr_cache *)s->ocr;
    if (!c) return 0;
    for (i = 0; i < c->n; i++) { if (pages && n < max) pages[n] = c->e[i].page; n++; }
    return n;
}

static void place_of(ocr_place *o, const mk_textpage *t)
{
    o->beside = t->visible_chars >= 20 && t->image_cover < 0.5f && !t->drawn;
    memcpy(o->pics, t->pics, sizeof o->pics);
}

/* The pictures of a typed page are a coloured band, an empty box: one colour or a slow change of it. px: the page as it was drawn, 4 bytes a pixel. The outermost cells of a picture are left out,
 * since its own edge runs through them; a picture that has no others is not called plain. Anything else may be a copy of a card that is too faint for the reader, so only a person can say
 * that it holds no text. */
static int plain_pics(const uint64_t *pics, const unsigned char *px, int w, int h, float zoom, float ox, float oy, float pw, float ph)
{
    int cx, cy, x, y, cells = 0;
    long edges = 0;
    for (cy = 0; cy < 64; cy++) for (cx = 0; cx < 64; cx++) {
        int dx, dy, inside = 1, x0, y0, x1, y1;
        for (dy = -1; dy <= 1; dy++) for (dx = -1; dx <= 1; dx++) {
            int a = cx + dx, b = cy + dy;
            if (a >= 0 && a < 64 && b >= 0 && b < 64 && !(pics[b] >> a & 1)) inside = 0;
        }
        if (!inside) continue;
        cells++;
        x0 = (int)((float)cx / 64.0f * pw * zoom - ox); x1 = (int)((float)(cx + 1) / 64.0f * pw * zoom - ox);
        y0 = (int)((float)cy / 64.0f * ph * zoom - oy); y1 = (int)((float)(cy + 1) / 64.0f * ph * zoom - oy);
        if (x0 < 0) x0 = 0;
        if (y0 < 0) y0 = 0;
        if (x1 > w - 2) x1 = w - 2;
        if (y1 > h - 2) y1 = h - 2;
        for (y = y0; y < y1; y++) for (x = x0; x < x1; x++) {
            const unsigned char *p = px + 4 * ((size_t)y * (size_t)w + (size_t)x), *r = p + 8, *d = p + 8 * (size_t)w;
            int k;
            for (k = 0; k < 3; k++) if (abs(p[k] - r[k]) >= 8 || abs(p[k] - d[k]) >= 8) { edges++; break; }
        }
        if (edges > 24) return 0;
    }
    return cells > 0;
}

/* The middle of a word lies in a picture of the page. */
static int in_picture(const ocr_entry *e, const mk_ocr_word *w)
{
    float b[4];
    int x, y;
    mk_ocr_box(&e->r.map, w->x0, w->y0, w->x1, w->y1, b);
    if (!(e->pw > 0) || !(e->ph > 0)) return 1;
    x = (int)floorf((b[0] + b[2]) * 0.5f / e->pw * 64.0f); y = (int)floorf((b[1] + b[3]) * 0.5f / e->ph * 64.0f);
    return x >= 0 && x < 64 && y >= 0 && y < 64 && (e->at.pics[y] >> x & 1);
}

int mk_ocr_no_text(mk_session *s, int page)
{
    ocr_entry *e = s ? entry_find(s, page) : NULL;
    int k, i, chars = 0;
    const char *p;
    if (!e || !e->at.beside || !e->at.plain || e->r.st.partial) return 0;
    for (k = 0; k < MK_OCR_READS; k++) for (i = 0; i < e->r.n[k]; i++) if (in_picture(e, &e->r.w[k][i])) for (p = e->r.w[k][i].text; *p; p++) chars += (*p & 0xC0) != 0x80;
    return chars < 2;
}

mk_textpage *mk_ocr_cached_text(mk_session *s, int page, int k, const mk_textpage *real, int *bad)
{
    ocr_entry *e;
    mk_textpage *t;
    mk_ocr_word *in = NULL;
    int i, n;
    if (!s || k < 0 || k >= MK_OCR_READS || !(e = entry_find(s, page)) || (n = e->r.n[k]) <= 0) return NULL;
    if (real && e->at.beside && !real->unreliable) {
        if (!(in = (mk_ocr_word *)malloc((size_t)n * sizeof *in))) { if (bad) *bad = 1; return NULL; }
        for (n = 0, i = 0; i < e->r.n[k]; i++) if (in_picture(e, &e->r.w[k][i])) in[n++] = e->r.w[k][i];
    }
    t = n > 0 ? mk_text_from_ocr(in ? in : e->r.w[k], n, page, &e->r.map, e->r.lw, e->r.lh, real ? real->width : e->pw, real ? real->height : e->ph, real ? real->image_cover : e->cover) : NULL;
    free(in);
    if (!t && n > 0 && bad) *bad = 1;
    return t;
}

/* For the CLI: the caller gets the cache's own array (valid until the next change of the document). */
int mk_ocr_words(mk_session *s, int page, int k, const mk_ocr_word **w, mk_ocr_map *map)
{
    ocr_entry *e = s && k >= 0 && k < MK_OCR_READS ? entry_find(s, page) : NULL;
    if (w) *w = e ? e->r.w[k] : NULL;
    if (map && e) *map = e->r.map;
    return e ? e->r.n[k] : 0;
}

void mk_ocr_box(const mk_ocr_map *m, float x0, float y0, float x1, float y1, float o[4])
{
    float xs[4] = { x0, x1, x0, x1 }, ys[4] = { y0, y0, y1, y1 };
    int i;
    o[0] = o[1] = 1e30f; o[2] = o[3] = -1e30f;
    for (i = 0; i < 4; i++) {
        float x = m->a * xs[i] + m->c * ys[i] + m->e, y = m->b * xs[i] + m->d * ys[i] + m->f;
        o[0] = fminf(o[0], x); o[1] = fminf(o[1], y); o[2] = fmaxf(o[2], x); o[3] = fmaxf(o[3], y);
    }
}

/* The digits and letters of a string, lower case. Returns their number. */
static int bare(const char *t, uint32_t *out, int max)
{
    int n = 0;
    while (*t && n < max) {
        uint32_t c = mk_text_lower(mk_utf8_next(&t));
        if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || c >= 0x80u) out[n++] = c;
    }
    return n;
}

static int within(const uint32_t *a, int na, const uint32_t *b, int nb)
{
    int i;
    for (i = 0; i + na <= nb; i++) if (memcmp(a, b + i, (size_t)na * sizeof *a) == 0) return 1;
    return 0;
}

int mk_ocr_char_boxes(mk_session *s, int page, const mk_quad *q, int nq, const char *text, float **out)
{
    ocr_entry *e = s ? entry_find(s, page) : NULL;
    uint32_t want[96], got[96];
    int nwant = text ? bare(text, want, 96) : 0, r, i, k, j, n = 0, best = -1;
    float *a = NULL, *first = NULL;
    *out = NULL;
    if (!e) return 0;
    for (r = 0; r < MK_OCR_READS; r++) {
        int ngot = 0, cap = 0;
        n = 0; a = NULL;
        for (i = 0; i < e->r.n[r]; i++) {
            const mk_ocr_word *wd = &e->r.w[r][i];
            const char *p = wd->text;
            for (k = 0; k < wd->nch; k++) {
                uint32_t c = *p ? mk_text_lower(mk_utf8_next(&p)) : 0;
                float b[4], cx, cy;
                mk_ocr_box(&e->r.map, wd->cb[4 * k], wd->cb[4 * k + 1], wd->cb[4 * k + 2], wd->cb[4 * k + 3], b);
                cx = 0.5f * (b[0] + b[2]); cy = 0.5f * (b[1] + b[3]);
                for (j = 0; j < nq; j++) {
                    const float *f = &q[j].ulx;
                    float x0 = f[0], x1 = f[0], y0 = f[1], y1 = f[1];
                    int t;
                    for (t = 2; t < 8; t += 2) { x0 = fminf(x0, f[t]); x1 = fmaxf(x1, f[t]); y0 = fminf(y0, f[t + 1]); y1 = fmaxf(y1, f[t + 1]); }
                    if (cx < x0 || cx > x1 || cy < y0 || cy > y1) continue;
                    if (ngot < 96 && ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || c >= 0x80u)) got[ngot++] = c;
                    if (wd->bsure[k] == 0 || wd->bsure[k + 1] == 0) break;          /* a character that touches a guess is covered by a wide margin instead; the verifier checks the ones that the pixels placed */
                    if (n == cap) {
                        float *na = (float *)realloc(a, (size_t)(cap ? cap * 2 : 32) * 4 * sizeof *a);
                        if (!na) { free(a); free(first); return -1; }
                        a = na; cap = cap ? cap * 2 : 32;
                    }
                    memcpy(&a[4 * n], b, sizeof b);
                    n++;
                    break;
                }
            }
        }
        if (n > 0 && nwant > 0 && ngot > 0 && (within(got, ngot, want, nwant) || within(want, nwant, got, ngot))) { free(first); *out = a; return n; }
        if (n > 0 && best < 0) { best = n; first = a; } else free(a);
    }
    *out = first;
    return best < 0 ? 0 : best;
}

int mk_ocr_test_put(mk_session *s, int page, int k, const mk_ocr_map *map, const mk_ocr_word *w, int n)
{
    static const mk_ocr_map same = { 1, 0, 0, 1, 0, 0 };
    ocr_entry *e;
    int i;
    mk_textpage *real = NULL;
    if (!s || k < 0 || k >= MK_OCR_READS || mk_text_page(s, page, MK_TEXT_NO_ALT, &real) != MK_OK) return -1;
    if (!(e = entry_find(s, page))) e = entry_new(s, page);
    if (!e) { mk_text_free(real); return -1; }
    e->pw = real->width; e->ph = real->height; e->cover = real->image_cover;
    place_of(&e->at, real);
    page_print(s, page, &e->look);
    mk_text_free(real);
    e->r.map = map ? *map : same; e->r.lw = e->pw; e->r.lh = e->ph; e->r.st.engines |= k == MK_OCR_WIN ? MK_OCR_WINDOWS : MK_OCR_BUILTIN;
    for (i = 0; i < e->r.n[k]; i++) mk_ocr_word_free(&e->r.w[k][i]);
    free(e->r.w[k]);
    e->r.n[k] = 0;
    e->r.w[k] = (mk_ocr_word *)calloc((size_t)(n > 0 ? n : 1), sizeof *w);
    if (!e->r.w[k]) return -1;
    for (i = 0; i < n; i++, e->r.n[k]++) if (mk_ocr_word_clone(&e->r.w[k][i], &w[i]) != 0) return -1;
    return 0;
}

/* ================================================================ the batch */

enum { J_NEW, J_QUEUED, J_RUNNING, J_READ, J_OVER };                         /* J_NEW: not looked at yet; J_READ: a worker is through with it; J_OVER: kept, given up or not in need of it */
typedef struct { int page, state, generation, kept; size_t bytes; float pw, ph, cover; double ms_render; ocr_print look; ocr_place at; mk_ocr_pic pic; mk_ocr_result r; mk_status st; char *why; } ocr_job;

struct mk_ocr_batch {
    CRITICAL_SECTION cs;                                                    /* guards state, r and st of the jobs while workers run */
    CONDITION_VARIABLE work, news;
    volatile LONG stop, fresh;                                              /* fresh: a page was finished since the last step */
    const mk_session *s;
    int generation, pages, moved, n, next, always, nth;                     /* moved: the document was changed while the batch ran */
    ocr_job *j;
    mk_ocr_opts o; char lang[24];
    void (*wake)(void *); void *user;
    HANDLE th[MAX_THREADS];
    mk_ocr_batch_info info;
};

static unsigned __stdcall reader_main(void *arg)
{
    mk_ocr_batch *b = (mk_ocr_batch *)arg;
    mk_ocr_reader rd;
    memset(&rd, 0, sizeof rd);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);    /* the window and the doc thread come first */
    EnterCriticalSection(&b->cs);
    for (;;) {
        ocr_job *j = NULL;
        mk_ocr_result r;
        mk_status st;
        int i;
        for (i = 0; i < b->n && !j; i++) if (b->j[i].state == J_QUEUED) j = &b->j[i];
        if (b->stop) break;
        if (!j) { SleepConditionVariableCS(&b->work, &b->cs, INFINITE); continue; }
        j->state = J_RUNNING;
        LeaveCriticalSection(&b->cs);
        st = mk_ocr_read_pic(&rd, &j->pic, &b->o, (const volatile long *)&b->stop, &r);
        mk_ocr_pic_free(&j->pic);
        EnterCriticalSection(&b->cs);
        j->r = r; j->st = st; j->state = J_READ;
        b->fresh = 1;
        WakeAllConditionVariable(&b->news);
        if (b->wake) { LeaveCriticalSection(&b->cs); b->wake(b->user); EnterCriticalSection(&b->cs); }
    }
    LeaveCriticalSection(&b->cs);
    mk_ocr_reader_end(&rd);
    return 0;
}

static mk_ocr_batch *batch_new(mk_session *s, const int *pages, int n, const mk_ocr_opts *o, int always, void (*wake)(void *), void *user)
{
    mk_ocr_batch *b = (mk_ocr_batch *)calloc(1, sizeof *b);
    int i, np = mk_page_count(s), cnt = pages ? n : np, k = 0;
    if (!b) return NULL;
    b->j = (ocr_job *)calloc((size_t)(cnt > 0 ? cnt : 1), sizeof *b->j);
    if (!b->j) { free(b); return NULL; }
    for (i = 0; i < cnt; i++) { int pg = pages ? pages[i] : i; if (pg >= 0 && pg < np) b->j[k++].page = pg; }
    InitializeCriticalSection(&b->cs);
    InitializeConditionVariable(&b->work); InitializeConditionVariable(&b->news);
    b->s = s; b->generation = s->generation; b->pages = np; b->n = k; b->always = always || (o && o->force); b->wake = wake; b->user = user;
    if (o) b->o = *o;
    snprintf(b->lang, sizeof b->lang, "%s", o && o->lang && o->lang[0] ? o->lang : "ko");
    b->o.lang = b->lang;
    b->info.total = k; b->info.why_page = -1;
    return b;
}

mk_ocr_batch *mk_ocr_batch_new(mk_session *s, const int *pages, int n, const mk_ocr_opts *o, void (*wake)(void *user), void *user) { return s ? batch_new(s, pages, n, o, 0, wake, user) : NULL; }

/* One more reader, while there are fewer than the PC can feed. The first page starts the first one, so a document without scans starts none. */
static int more_readers(mk_ocr_batch *b)
{
    int want = b->o.threads;
    if (want <= 0) {
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        want = (int)si.dwNumberOfProcessors - 1;
    }
    want = want < 1 ? 1 : want > MAX_THREADS ? MAX_THREADS : want;
    if (b->nth >= want) return 1;
    b->th[b->nth] = (HANDLE)_beginthreadex(NULL, 0, reader_main, b, 0, NULL);
    if (b->th[b->nth]) b->nth++;
    return b->nth > 0;
}

static void give_up(mk_ocr_batch *b, ocr_job *j, const char *code, const char *why)
{
    size_t n = strlen(code) + strlen(why) + 3;
    if (!b->info.failed) { snprintf(b->info.code, sizeof b->info.code, "%s", code); snprintf(b->info.why, sizeof b->info.why, "%s", why); b->info.why_page = j->page; }
    b->info.failed++;
    if ((j->why = (char *)malloc(n)) != NULL) snprintf(j->why, n, "%s: %s", code, why);
}

/* What a page is drawn at, in pixels per point, and the resolution the reader is told, on which its idea of the size of print rests. Both are `want` for an ordinary page. But many scans
 * do not say how large the paper was: telephones and tools that wrap a picture into a PDF make a page of one point for each pixel, more than a metre long, and others a page of a few
 * centimetres. A page that size with a picture that coarse, or that fine, is taken as a sheet of A4 or drawn in the resolution of its picture. A long strip (a screenshot) is measured by its width. */
static float scale_of(const mk_textpage *t, int want, int *seen)
{
    const float lng = t->width > t->height ? t->width : t->height, shrt = t->width > t->height ? t->height : t->width, ppi = t->image_cover >= 0.5f ? t->image_ppi : 0;
    float zoom = (float)want / 72.0f, eff = (float)want, f = 1.0f, a = 595.0f / shrt, b = 842.0f / lng;
    if (ppi > 0 && lng > 1296.0f && ppi < 130.0f) zoom *= a > b ? a : b;
    else if (ppi > eff && lng < 600.0f) {                                         /* a card, or a sheet that says it is one: the print is taken to be of a size between the two */
        zoom = (ppi < eff * b ? ppi : eff * b) / 72.0f;
        eff = zoom * 72.0f / sqrtf(b);
    }
    if (zoom > 16.0f) f = 16.0f / zoom;                                           /* a page of a few points */
    if (lng * zoom * f > (float)MAX_SIDE) f = (float)MAX_SIDE / (lng * zoom);
    if ((double)lng * shrt * zoom * zoom * f * f > MAX_PIXELS) f = (float)sqrt(MAX_PIXELS / ((double)lng * shrt * zoom * zoom));
    *seen = (int)(eff * f < 72.0f ? 72.0f : eff * f);
    return zoom * f;
}

/* The picture of a page and its place in the queue. MK_E_CANCELLED: something else stopped the work of the doc thread, the page is taken again later. */
static mk_status queue_page(mk_session *s, mk_ocr_batch *b, ocr_job *j, const mk_textpage *t)
{
    double t0 = mk_os_now_ms();
    int dpi, w = 0, h = 0, rc;
    float zoom = scale_of(t, b->o.dpi > 0 ? b->o.dpi : DPI, &dpi);
    unsigned char *px = NULL;
    void *dl = NULL;
    fz_irect bb;
    mk_status ms;
    if ((ms = mk_page_display_list(s, j->page, &dl)) != MK_OK) return ms;
    bb = fz_round_rect(fz_transform_rect(fz_bound_display_list(s->ctx, (fz_display_list *)dl), fz_scale(zoom, zoom)));
    ms = mk_render_list(s->ctx, dl, zoom, 0, (mk_rect){ 0, 0, 0, 0 }, &w, &h, &px, NULL);
    mk_display_list_free(s, dl);
    if (ms != MK_OK) return ms == MK_E_CANCELLED ? ms : mk_fail(s, ms, "OCR_RENDER", "page %d could not be rendered for recognition", j->page + 1);
    rc = mk_ocr_pic_make(&j->pic, px, w, h, dpi, zoom, (float)bb.x0, (float)bb.y0);
    place_of(&j->at, t);
    j->at.plain = j->at.beside && plain_pics(j->at.pics, px, w, h, zoom, (float)bb.x0, (float)bb.y0, t->width, t->height);
    free(px);
    if (rc < 0) return mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory");
    page_print(s, j->page, &j->look); j->generation = s->generation;
    j->pw = t->width; j->ph = t->height; j->cover = t->image_cover; j->ms_render = mk_os_now_ms() - t0;
    j->bytes = (size_t)w * (size_t)h * (j->pic.green ? 2 : 1);
    if (!more_readers(b)) { mk_ocr_pic_free(&j->pic); return mk_fail(s, MK_E_INTERNAL, "OCR_FAILED", "no thread could be started for recognition"); }
    EnterCriticalSection(&b->cs);
    j->state = J_QUEUED;
    LeaveCriticalSection(&b->cs);
    WakeConditionVariable(&b->work);
    return MK_OK;
}

static void keep(mk_session *s, mk_ocr_batch *b, ocr_job *j)
{
    ocr_entry *e;
    if (j->st == MK_E_CANCELLED) { mk_ocr_result_free(&j->r); return; }
    if (j->st != MK_OK) { give_up(b, j, j->r.code[0] ? j->r.code : "OCR_FAILED", j->r.why); mk_ocr_result_free(&j->r); return; }
    j->r.st.ms_render = j->ms_render; j->r.st.ms_total = j->ms_render + j->r.st.ms_ocr;
    if (!(e = entry_new(s, j->page))) { mk_ocr_result_free(&j->r); give_up(b, j, "INTERNAL", "out of memory"); return; }
    e->pw = j->pw; e->ph = j->ph; e->cover = j->cover; e->r = j->r; e->look = j->look; e->at = j->at; e->generation = j->generation;          /* read as it was then: the next look at the entry compares */
    j->kept = 1;
    memset(&j->r, 0, sizeof j->r);
    b->info.read++; b->info.words += e->r.st.words; b->info.unsure += e->r.st.unsure; b->info.partial += e->r.st.partial != 0;
}

int mk_ocr_batch_step(mk_session *s, mk_ocr_batch *b, mk_ocr_batch_info *info)
{
    int i, waiting = 0, ret = MK_OCR_WAIT, rendered = 0;
    size_t bytes = 0;
    double t0 = mk_os_now_ms();
    if (!b->info.changed && !b->info.stopped && (s != b->s || s->generation != b->generation)) {
        if (s != b->s || mk_page_count(s) != b->pages) { b->info.changed = 1; mk_ocr_batch_stop(b); }            /* pages came or went: the list of the batch is not theirs */
        else { b->generation = s->generation; b->moved = 1; }                /* a note, a highlight: go on; a page whose own content changed under it is told at the end */
    }
    if (b->stop && !b->info.changed) b->info.stopped = 1;
    b->fresh = 0;
    for (i = 0; i < b->next; i++) {                                         /* what the readers have finished */
        ocr_job *j = &b->j[i];
        int st;
        EnterCriticalSection(&b->cs);
        st = j->state;
        LeaveCriticalSection(&b->cs);
        if (st == J_READ) {
            if (b->info.changed) mk_ocr_result_free(&j->r); else keep(s, b, j);
            j->state = J_OVER; b->info.seen++;
        } else if (st == J_QUEUED || st == J_RUNNING) { waiting++; bytes += j->bytes; }
    }
    while (!b->stop && b->next < b->n) {
        ocr_job *j = &b->j[b->next];
        mk_textpage *t = NULL;
        mk_status ms;
        if (rendered || mk_os_now_ms() - t0 > 60.0) { ret = MK_OCR_MORE; break; }                  /* one picture, or 60 ms of looking at pages that need none: then the doc thread is free for others */
        if (waiting > 0 && (waiting > (b->nth ? b->nth : 1) || bytes > IN_FLIGHT)) break;
        if (!b->always && mk_ocr_have(s, j->page)) { j->state = J_OVER; b->info.seen++; b->next++; continue; }
        ms = mk_text_page(s, j->page, MK_TEXT_NO_ALT, &t);                                          /* page size, image cover, and whether it needs reading */
        if (ms == MK_OK && !b->always && !t->scanned && !t->picture) { mk_text_free(t); j->state = J_OVER; b->info.seen++; b->next++; continue; }
        if (ms == MK_OK) { ms = queue_page(s, b, j, t); mk_text_free(t); }
        if (ms == MK_E_CANCELLED) { ret = MK_OCR_MORE; break; }
        b->info.to_read++; b->next++;
        if (ms != MK_OK) {
            const char *err = mk_last_error(s), *msg = strstr(err, ": ");
            char code[32];
            snprintf(code, sizeof code, "%.*s", msg && msg - err < 31 ? (int)(msg - err) : 0, err);
            give_up(b, j, code[0] ? code : "OCR_FAILED", code[0] ? msg + 2 : err);
            j->state = J_OVER; b->info.seen++;
            continue;
        }
        waiting++; bytes += j->bytes; rendered = 1;
        if (b->next < b->n && waiting <= b->nth && bytes <= IN_FLIGHT) { ret = MK_OCR_MORE; break; }
    }
    if (b->stop) ret = MK_OCR_DONE;
    else if (b->next >= b->n && waiting == 0) {
        ret = MK_OCR_DONE;
        for (i = 0; b->moved && i < b->n; i++) if (b->j[i].kept && !mk_ocr_have(s, b->j[i].page)) b->info.changed = 1;
    }
    if (info) *info = b->info;
    return ret;
}

void mk_ocr_batch_wait(mk_ocr_batch *b, int ms)
{
    EnterCriticalSection(&b->cs);
    if (!b->fresh && !b->stop) SleepConditionVariableCS(&b->news, &b->cs, (DWORD)ms);
    LeaveCriticalSection(&b->cs);
}

void mk_ocr_batch_stop(mk_ocr_batch *b)
{
    if (!b) return;
    EnterCriticalSection(&b->cs);
    b->stop = 1;
    LeaveCriticalSection(&b->cs);
    WakeAllConditionVariable(&b->work); WakeAllConditionVariable(&b->news);
}

void mk_ocr_batch_free(mk_ocr_batch *b)
{
    int i;
    if (!b) return;
    mk_ocr_batch_stop(b);
    for (i = 0; i < b->nth; i++) { WaitForSingleObject(b->th[i], INFINITE); CloseHandle(b->th[i]); }
    for (i = 0; i < b->n; i++) { mk_ocr_pic_free(&b->j[i].pic); if (b->j[i].state == J_READ) mk_ocr_result_free(&b->j[i].r); free(b->j[i].why); }
    DeleteCriticalSection(&b->cs);
    free(b->j); free(b);
}

/* Runs a batch to its end on the calling (doc) thread. MK_OK, or MK_E_CANCELLED. */
static mk_status batch_run(mk_session *s, mk_ocr_batch *b, mk_progress *p)
{
    mk_ocr_batch_info in;
    int r;
    if (p) { p->progress = 0; p->progress_max = b->n; }
    while ((r = mk_ocr_batch_step(s, b, &in)) != MK_OCR_DONE) {
        if (p) p->progress = in.seen;
        if ((p && p->abort) || mk_stopped()) { mk_ocr_batch_stop(b); break; }
        if (r == MK_OCR_WAIT) mk_ocr_batch_wait(b, 100);
    }
    if (p) p->progress = in.seen;
    return b->stop ? mk_fail(s, MK_E_CANCELLED, "CANCELLED", "stopped") : MK_OK;
}

mk_status mk_ocr_page(mk_session *s, int page, const mk_ocr_opts *o, mk_ocr_stats *stats)
{
    mk_ocr_batch *b;
    mk_status ms;
    if (!s) return MK_E_ARG;
    if (stats) memset(stats, 0, sizeof *stats);
    if (page < 0 || page >= mk_page_count(s)) return mk_fail(s, MK_E_ARG, "PAGE_RANGE", "page %d is outside the document (%d pages)", page + 1, mk_page_count(s));
    if ((!o || !o->force) && mk_ocr_page_stats(s, page, stats)) { if (stats) stats->cached = 1; return MK_OK; }
    if (!(b = batch_new(s, &page, 1, o, 1, NULL, NULL))) return mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory");
    ms = batch_run(s, b, NULL);
    if (ms == MK_OK && b->info.failed) ms = mk_fail(s, !strcmp(b->info.code, "OCR_UNAVAILABLE") || !strcmp(b->info.code, "OCR_NO_LANGUAGE") ? MK_E_UNSUPPORTED : MK_E_INTERNAL, b->info.code, "%s", b->info.why);
    mk_ocr_batch_free(b);
    if (ms == MK_OK) mk_ocr_page_stats(s, page, stats);
    return ms;
}

int mk_ocr_read_pages(mk_session *s, const int *pages, int n, const mk_ocr_opts *o, mk_progress *p, mk_ocr_batch_info *info)
{
    mk_ocr_batch *b = batch_new(s, pages, n, o, 1, NULL, NULL);
    int i, ok;
    if (!b) return -1;
    for (i = 0; i < b->n; i++) if (mk_ocr_have(s, b->j[i].page) && !(o && o->force)) { b->j[i] = b->j[b->n - 1]; b->n--; i--; }        /* cached: read already */
    ok = batch_run(s, b, p) == MK_OK;
    if (info) *info = b->info;
    mk_ocr_batch_free(b);
    return ok ? 0 : -1;
}

int mk_ocr_prepare_scanned(mk_session *s, const int *pages, int n, const mk_ocr_opts *o, mk_json_out *report, mk_json_out *warn, mk_progress *p)
{
    mk_ocr_batch *b = batch_new(s, pages, n, o, 0, NULL, NULL);
    int i, done;
    if (!b) return -1;
    if (batch_run(s, b, p) != MK_OK) { mk_ocr_batch_free(b); return -1; }
    for (i = 0; i < b->n; i++) {
        mk_ocr_stats st;
        const ocr_job *j = &b->j[i];
        if (j->why) {
            const char *msg = strstr(j->why, ": ");
            char code[32];
            snprintf(code, sizeof code, "%.*s", (int)(msg - j->why), j->why);
            if (!warn) continue;
            mk_json_begin_object(warn);
            mk_json_kstr(warn, "code", code);
            mk_json_kint(warn, "page", j->page + 1);
            mk_json_kstr(warn, "message", msg + 2);
            mk_json_end_object(warn);
        } else if (report && mk_ocr_page_stats(s, j->page, &st)) {
            mk_json_begin_object(report);
            mk_json_kint(report, "page", j->page + 1);
            mk_ocr_stats_json(report, &st);
            mk_json_end_object(report);
        }
    }
    done = b->info.read;
    mk_ocr_batch_free(b);
    return done;
}

void mk_ocr_stats_json(mk_json_out *j, const mk_ocr_stats *st)
{
    mk_json_key(j, "engines");
    mk_json_begin_array(j);
    if (st->engines & MK_OCR_BUILTIN) mk_json_str(j, "builtin");
    if (st->engines & MK_OCR_WINDOWS) mk_json_str(j, "windows");
    mk_json_end_array(j);
    mk_json_kstr(j, "lang", st->lang);
    mk_json_kint(j, "dpi", st->dpi);
    mk_json_kint(j, "words", st->words);
    mk_json_kint(j, "lines", st->lines);
    mk_json_kint(j, "chars", st->chars);
    mk_json_kint(j, "unsure", st->unsure);
    mk_json_kbool(j, "partial", st->partial);
    mk_json_knum(j, "text_angle", floor(st->angle * 100.0 + 0.5) / 100.0);
    mk_json_kint(j, "turn", st->turn);
    mk_json_knum(j, "ms_render", floor(st->ms_render * 10.0 + 0.5) / 10.0);
    mk_json_knum(j, "ms_ocr", floor(st->ms_ocr * 10.0 + 0.5) / 10.0);
}
