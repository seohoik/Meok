/* mk_objset.c: the set of object numbers a walk has met (1.0.1; mk_priv.h).
 *
 * The bookmarks of a PDF are a tree only when the file says so correctly: /Next and /First are plain references, and a damaged or hostile file can point them back at an entry that was
 * already read. A limit on the length of a chain and on the depth does not help: with both limits a circle of two entries is still walked an exponential number of times. */
#include <string.h>

#include "mk_priv.h"

int mk_objset_new_obj(fz_context *ctx, mk_objset *set, pdf_obj *o)
{
    int num = pdf_is_indirect(ctx, o) ? pdf_to_num(ctx, o) : 0;
    if (num <= 0) return 1;
    if (num >= set->n) {
        int n = num + 1 > 2 * set->n ? num + 1 : 2 * set->n;
        if (n < 1024) n = 1024;
        set->bits = (unsigned char *)fz_realloc(ctx, set->bits, (size_t)n);
        memset(set->bits + set->n, 0, (size_t)(n - set->n));
        set->n = n;
    }
    if (set->bits[num]) return 0;
    set->bits[num] = 1;
    return 1;
}

void mk_objset_drop(fz_context *ctx, mk_objset *set)
{
    fz_free(ctx, set->bits);
    set->bits = NULL;
    set->n = 0;
}

/* ------------------------------------------------------------------ resource dictionaries (1.0.3) */

void mk_reswalk_push(fz_context *ctx, mk_reswalk *w, pdf_obj *owner, pdf_obj *res, int tag)
{
    tag = tag != 0;
    if (!pdf_is_dict(ctx, res)) return;
    /* A dictionary of its own number is met once. A direct one belongs to its owner, which is met once instead (in a set of its own: a file may use one object as both). */
    if (pdf_is_indirect(ctx, res) ? !mk_objset_new_obj(ctx, &w->met[tag], res) : !mk_objset_new_obj(ctx, &w->owners[tag], owner)) return;
    if (w->n == w->cap) {
        int nc = w->cap ? w->cap * 2 : 32;
        w->v = (mk_resitem *)fz_realloc(ctx, w->v, (size_t)nc * sizeof *w->v);
        w->cap = nc;
    }
    w->v[w->n].owner = pdf_keep_obj(ctx, owner);
    w->v[w->n].res = pdf_keep_obj(ctx, res);
    w->v[w->n].tag = tag;
    w->n++;
}

pdf_obj *mk_reswalk_next(fz_context *ctx, mk_reswalk *w, int *tag, pdf_obj **owner)
{
    (void)ctx;
    if (w->next >= w->n) return NULL;
    if (tag) *tag = w->v[w->next].tag;
    if (owner) *owner = w->v[w->next].owner;
    return w->v[w->next++].res;
}

void mk_reswalk_drop(fz_context *ctx, mk_reswalk *w)
{
    int i;
    for (i = 0; i < w->n; i++) { pdf_drop_obj(ctx, w->v[i].owner); pdf_drop_obj(ctx, w->v[i].res); }
    fz_free(ctx, w->v);
    for (i = 0; i < 2; i++) { mk_objset_drop(ctx, &w->met[i]); mk_objset_drop(ctx, &w->owners[i]); }
    memset(w, 0, sizeof *w);
}
