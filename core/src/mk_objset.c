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
