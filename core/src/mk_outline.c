/* mk_outline.c: the bookmark tree and the page labels, for the sidebar and the go-to-page box (WP-1.14; design 6.2).
 * Doc thread only: both use the session's master context. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_priv.h"

#define MK_OUTLINE_MAX 20000
#define MK_OUTLINE_DEPTH 32

typedef struct { mk_outline_item *a; int n, cap; } olist;

/* The two functions of MuPDF's pdf-link.c that turn a bookmark's /Dest or /A into a link, which fz_resolve_link() reads. They are in the library and not in its public headers. */
extern char *pdf_parse_link_dest(fz_context *ctx, pdf_document *doc, pdf_obj *dest);
extern char *pdf_parse_link_action(fz_context *ctx, pdf_document *doc, pdf_obj *obj, int pagenum);

static int ol_page(fz_context *ctx, mk_session *s, pdf_obj *o)         /* 1-based, 0: it cannot be resolved */
{
    char *uri = NULL;
    int page = 0;
    fz_var(uri);
    fz_var(page);
    fz_try(ctx) {
        pdf_obj *d = pdf_dict_get(ctx, o, PDF_NAME(Dest));
        uri = d ? pdf_parse_link_dest(ctx, s->pdf, d) : pdf_parse_link_action(ctx, s->pdf, pdf_dict_get(ctx, o, PDF_NAME(A)), -1);
        if (uri) {
            fz_location at = fz_resolve_link(ctx, s->doc, uri, NULL, NULL);
            if (at.page >= 0) page = fz_page_number_from_location(ctx, s->doc, at) + 1;
        }
    }
    fz_always(ctx) fz_free(ctx, uri);
    fz_catch(ctx) { fz_ignore_error(ctx); page = 0; }                 /* one bad target does not take the other bookmarks away */
    return page;
}

/* 1.0.3: our own walk over /First and /Next. fz_load_outline() repairs a tree whose /Parent, /Prev or /Last are wrong while it reads it, and the document then counted as changed: the
 * window asked to save a file that nobody had touched, and a signed one lost its signature by it. It also reads all of a tree that never ends, one level of recursion per level of the
 * tree. Neither link is needed to list the bookmarks. */
static void ol_walk(fz_context *ctx, mk_session *s, pdf_obj *o, int level, olist *l, mk_objset *met)
{
    for (; pdf_is_dict(ctx, o) && l->n < MK_OUTLINE_MAX; o = pdf_dict_get(ctx, o, PDF_NAME(Next))) {
        const char *src;
        mk_outline_item *it;
        pdf_obj *down;
        char *title;
        if (!mk_objset_new_obj(ctx, met, o)) return;                 /* a circle, or a branch that hangs under two entries */
        mk_stop_check(ctx);
        src = pdf_to_text_string(ctx, pdf_dict_get(ctx, o, PDF_NAME(Title)));
        title = (char *)malloc(strlen(src) + 1);
        if (title) strcpy(title, src);
        if (title && l->n == l->cap) {
            int nc = l->cap ? l->cap * 2 : 64;
            mk_outline_item *na = (mk_outline_item *)realloc(l->a, (size_t)nc * sizeof *na);
            if (na) { l->a = na; l->cap = nc; } else { free(title); title = NULL; }
        }
        if (!title) return;                                          /* out of memory: keep what was read */
        it = &l->a[l->n++];
        it->level = level;
        it->title = title;
        it->page = 0;
        l->a[l->n - 1].page = ol_page(ctx, s, o);
        down = pdf_dict_get(ctx, o, PDF_NAME(First));
        if (down && level + 1 < MK_OUTLINE_DEPTH) ol_walk(ctx, s, down, level + 1, l, met);
    }
}

mk_status mk_outline(mk_session *s, mk_outline_item **items, int *n)
{
    olist l;
    mk_objset met;
    int err = 0;
    if (items) *items = NULL;
    if (n) *n = 0;
    if (!s || !items || !n) return MK_E_ARG;
    if (!s->pdf) return MK_OK;
    memset(&l, 0, sizeof l);
    memset(&met, 0, sizeof met);
    fz_try(s->ctx) {
        pdf_obj *root = pdf_dict_get(s->ctx, pdf_dict_get(s->ctx, pdf_trailer(s->ctx, s->pdf), PDF_NAME(Root)), PDF_NAME(Outlines));
        ol_walk(s->ctx, s, pdf_dict_get(s->ctx, root, PDF_NAME(First)), 0, &l, &met);
    }
    fz_always(s->ctx) mk_objset_drop(s->ctx, &met);
    fz_catch(s->ctx) err = 1;
    if (err && (l.n == 0 || mk_stopped())) { mk_outline_free(l.a, l.n); return mk_fail_fz(s, s->ctx, MK_E_FORMAT, "CANNOT_READ", "the bookmarks could not be read"); }
    *items = l.a;
    *n = l.n;
    return MK_OK;
}

void mk_outline_free(mk_outline_item *items, int n)
{
    int i;
    if (!items) return;
    for (i = 0; i < n; i++) free(items[i].title);
    free(items);
}

int mk_has_page_labels(mk_session *s)
{
    int has = 0;
    if (!s || !s->pdf) return 0;
    fz_try(s->ctx) {
        pdf_obj *root = pdf_dict_get(s->ctx, pdf_trailer(s->ctx, s->pdf), PDF_NAME(Root));
        has = pdf_dict_get(s->ctx, root, PDF_NAME(PageLabels)) != NULL;
    }
    fz_catch(s->ctx) has = 0;
    return has;
}

/* 1.0.3: the page labels. pdf_page_label() walks the whole number tree for every page and follows /Kids wherever they lead: a book of 5,000 pages with a label range for each chapter took
 * seconds, and a tree whose branches name each other never ended. Here the tree is read once, every node once, and the ranges are then laid over the pages. */
typedef struct { int from, first, start; char style, prefix[64]; } lrange;       /* from: the first page that it applies to; first: the page its numbers count from */
typedef struct { lrange *v; int n, cap; } lranges;

static void lab_walk(fz_context *ctx, pdf_obj *node, int depth, lranges *l, mk_objset *met)
{
    pdf_obj *kids = pdf_dict_get(ctx, node, PDF_NAME(Kids)), *nums = pdf_dict_get(ctx, node, PDF_NAME(Nums));
    int i, n, most = 0;
    if (depth > 64 || !mk_objset_new_obj(ctx, met, node)) return;
    n = pdf_array_len(ctx, kids);
    for (i = 0; i < n; i++) { mk_stop_check(ctx); lab_walk(ctx, pdf_array_get(ctx, kids, i), depth + 1, l, met); }
    n = pdf_array_len(ctx, nums);
    for (i = 0; i + 1 < n; i += 2) {
        pdf_obj *d = pdf_array_get(ctx, nums, i + 1), *st = pdf_dict_get(ctx, d, PDF_NAME(S));
        lrange *r;
        mk_stop_check(ctx);
        if (l->n == l->cap) { int nc = l->cap ? 2 * l->cap : 32; l->v = fz_realloc_array(ctx, l->v, nc, lrange); l->cap = nc; }
        r = &l->v[l->n];
        r->first = pdf_array_get_int(ctx, nums, i);
        if (i == 0 || r->first > most) most = r->first;
        r->from = most;                                              /* keys out of order: an entry behind a larger one is met only from that one on, as in the engine */
        r->start = pdf_dict_get_int(ctx, d, PDF_NAME(St));
        if (r->start < 1) r->start = 1;
        r->style = !d ? '-' : st == PDF_NAME(D) ? 'D' : st == PDF_NAME(R) ? 'R' : st == PDF_NAME(r) ? 'r' : st == PDF_NAME(A) ? 'A' : st == PDF_NAME(a) ? 'a' : 0;
        fz_strlcpy(r->prefix, pdf_dict_get_text_string(ctx, d, PDF_NAME(P)), sizeof r->prefix);
        l->n++;
    }
}

static void lab_roman(char *buf, size_t cap, int n, int lower)
{
    static const int v[13] = { 1000, 900, 500, 400, 100, 90, 50, 40, 10, 9, 5, 4, 1 };
    static const char *const t[13] = { "M", "CM", "D", "CD", "C", "XC", "L", "XL", "X", "IX", "V", "IV", "I" };
    size_t k = strlen(buf), at = k;
    int i;
    for (i = 0; i < 13; i++)
        for (; n >= v[i]; n -= v[i]) {
            size_t m = strlen(t[i]);
            if (k + m >= cap) return;
            memcpy(buf + k, t[i], m + 1);
            k += m;
            if (lower) for (; at < k; at++) buf[at] = (char)(buf[at] + ('a' - 'A'));
        }
}

static void lab_format(const lrange *r, int page, char *buf, size_t cap)
{
    long long v = (long long)r->start + (page - r->first);
    size_t k;
    if (r->style == '-') { snprintf(buf, cap, "%d", page + 1); return; }      /* a range without a dictionary: the plain number, as in the engine */
    if (v < 1) v = 1;
    if (v > 0x7FFFFFFF) v = 0x7FFFFFFF;
    snprintf(buf, cap, "%s", r->prefix);
    k = strlen(buf);
    if (r->style == 'D') snprintf(buf + k, cap - k, "%d", (int)v);
    else if (r->style == 'R' || r->style == 'r') lab_roman(buf, cap, (int)v, r->style == 'r');
    else if (r->style == 'A' || r->style == 'a') {
        long long reps = (v - 1) / 26 + 1;
        while (reps-- > 0 && k + 1 < cap) buf[k++] = (char)((v - 1) % 26 + r->style);
        buf[k] = 0;
    }
}

mk_status mk_page_labels(mk_session *s, char *buf, int n, int stride)
{
    fz_context *ctx;
    lranges l;
    mk_objset met;
    int *last = NULL, i, best, err = 0;                               /* last[p]: the last range in the order of the file that starts to apply at page p */
    if (!s || !buf || n < 1 || stride < 2 || n > mk_page_count(s)) return MK_E_ARG;
    for (i = 0; i < n; i++) snprintf(buf + (size_t)i * (size_t)stride, (size_t)stride, "%d", i + 1);
    if (!s->pdf) return MK_OK;
    ctx = s->ctx;
    memset(&l, 0, sizeof l);
    memset(&met, 0, sizeof met);
    fz_var(last);
    fz_try(ctx) {
        lab_walk(ctx, pdf_dict_get(ctx, pdf_dict_get(ctx, pdf_trailer(ctx, s->pdf), PDF_NAME(Root)), PDF_NAME(PageLabels)), 0, &l, &met);
        last = fz_malloc_array(ctx, (size_t)n, int);
        for (i = 0; i < n; i++) last[i] = -1;
        for (i = 0; i < l.n; i++) if (l.v[i].from < n) last[l.v[i].from < 0 ? 0 : l.v[i].from] = i;
        for (i = 0, best = -1; i < n; i++) {
            if (last[i] > best) best = last[i];
            if (best >= 0) lab_format(&l.v[best], i, buf + (size_t)i * (size_t)stride, (size_t)stride);
        }
    }
    fz_always(ctx) { fz_free(ctx, l.v); fz_free(ctx, last); mk_objset_drop(ctx, &met); }
    fz_catch(ctx) err = 1;
    return err ? mk_fail_fz(s, ctx, MK_E_FORMAT, "CANNOT_READ", "the page labels could not be read") : MK_OK;
}

mk_status mk_page_label(mk_session *s, int page, char *buf, int cap)
{
    char *all;
    int n;
    if (!buf || cap < 1) return MK_E_ARG;
    buf[0] = 0;
    if (!s || page < 0 || page >= mk_page_count(s)) return MK_E_ARG;
    snprintf(buf, (size_t)cap, "%d", page + 1);
    n = page + 1;
    all = (char *)malloc((size_t)n * 64);
    if (all && mk_page_labels(s, all, n, 64) == MK_OK) snprintf(buf, (size_t)cap, "%s", all + (size_t)page * 64);
    free(all);
    return MK_OK;
}
