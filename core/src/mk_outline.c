/* mk_outline.c: the bookmark tree and the page labels, for the sidebar and the go-to-page box (WP-1.14; design 6.2).
 * Doc thread only: both use the session's master context. */
#include <stdlib.h>
#include <string.h>

#include "mk_priv.h"

#define MK_OUTLINE_MAX 20000
#define MK_OUTLINE_DEPTH 32

typedef struct { mk_outline_item *a; int n, cap; } olist;

static void ol_walk(fz_context *ctx, fz_document *doc, const fz_outline *o, int level, olist *l)
{
    for (; o && l->n < MK_OUTLINE_MAX; o = o->next) {
        const char *src = o->title ? o->title : "";
        mk_outline_item *it;
        char *title = (char *)malloc(strlen(src) + 1);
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
        it->page = o->page.page >= 0 ? fz_page_number_from_location(ctx, doc, o->page) + 1 : 0;
        if (o->down && level + 1 < MK_OUTLINE_DEPTH) ol_walk(ctx, doc, o->down, level + 1, l);
    }
}

mk_status mk_outline(mk_session *s, mk_outline_item **items, int *n)
{
    olist l;
    fz_outline *root = NULL;
    int err = 0;
    if (items) *items = NULL;
    if (n) *n = 0;
    if (!s || !items || !n) return MK_E_ARG;
    memset(&l, 0, sizeof l);
    fz_var(root);
    fz_try(s->ctx) {
        root = fz_load_outline(s->ctx, s->doc);
        ol_walk(s->ctx, s->doc, root, 0, &l);
    }
    fz_always(s->ctx) fz_drop_outline(s->ctx, root);
    fz_catch(s->ctx) err = 1;
    if (err && l.n == 0) { free(l.a); return mk_fail_fz(s, s->ctx, MK_E_FORMAT, "CANNOT_READ", "the bookmarks could not be read"); }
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

mk_status mk_page_label(mk_session *s, int page, char *buf, int cap)
{
    int err = 0;
    if (!buf || cap < 1) return MK_E_ARG;
    buf[0] = 0;
    if (!s || page < 0 || page >= mk_page_count(s)) return MK_E_ARG;
    if (!s->pdf) { snprintf(buf, (size_t)cap, "%d", page + 1); return MK_OK; }
    fz_try(s->ctx) pdf_page_label(s->ctx, s->pdf, page, buf, (size_t)cap);
    fz_catch(s->ctx) err = 1;
    if (err) snprintf(buf, (size_t)cap, "%d", page + 1);
    return MK_OK;
}
