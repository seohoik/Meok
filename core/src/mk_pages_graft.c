/* mk_pages_graft.c: what a page of another file brings along besides its content (1.1): its place in the page tree, and the layers that its content belongs to.
 *
 * Layers. The content of a page names the layers (optional content groups) that it belongs to, and the copy of the page brings copies of those objects along, but which of them are
 * switched off is said in the catalog of the file. Without it every layer was visible in the result: a draft watermark, a second language or an answer key that nobody saw in the file
 * was suddenly on the page. So the groups that the copied pages use are entered in the catalog of the result, on or off as the file shows them when it is opened, with their place in the list of
 * layers, their locks and their rules for screen and print. */
#include <stdlib.h>
#include <string.h>

#include "mk_pages_int.h"

static pdf_obj *root_of(fz_context *ctx, pdf_document *pdf) { return pdf_dict_get(ctx, pdf_trailer(ctx, pdf), PDF_NAME(Root)); }

/* ------------------------------------------------------------------ the page itself */

/* Puts a page at the end of the page tree: directly under its root, so that a long list of new pages is not looked for again and again. pdf_rearrange_pages() moves the values that a page
 * inherits into the page, and the root may have some that are not meant for this one. */
void mk_append_page(fz_context *ctx, pdf_document *pdf, pdf_obj *ref)
{
    pdf_obj *pages = pdf_dict_get(ctx, root_of(ctx, pdf), PDF_NAME(Pages)), *kids = pdf_dict_get(ctx, pages, PDF_NAME(Kids));
    if (!pdf_is_array(ctx, kids)) fz_throw(ctx, FZ_ERROR_FORMAT, "malformed page tree");
    if (pdf_dict_get(ctx, pages, PDF_NAME(Rotate)) && !pdf_dict_get(ctx, ref, PDF_NAME(Rotate))) pdf_dict_put_int(ctx, ref, PDF_NAME(Rotate), 0);
    if (pdf_dict_get(ctx, pages, PDF_NAME(CropBox)) && !pdf_dict_get(ctx, ref, PDF_NAME(CropBox)) && pdf_dict_get(ctx, ref, PDF_NAME(MediaBox)))
        pdf_dict_put(ctx, ref, PDF_NAME(CropBox), pdf_dict_get(ctx, ref, PDF_NAME(MediaBox)));
    pdf_array_push(ctx, kids, ref);
    pdf_dict_put(ctx, ref, PDF_NAME(Parent), pages);
    pdf_dict_put_int(ctx, pages, PDF_NAME(Count), pdf_dict_get_int(ctx, pages, PDF_NAME(Count)) + 1);
}

/* pdf_graft_mapped_page() without its search for the end of the page tree. Returns the new page (the caller drops it). */
pdf_obj *mk_graft_page(fz_context *ctx, pdf_graft_map *map, pdf_document *dst, pdf_document *src, int page)
{
    static pdf_obj *const keys[] = { PDF_NAME(Contents), PDF_NAME(Resources), PDF_NAME(MediaBox), PDF_NAME(CropBox), PDF_NAME(BleedBox), PDF_NAME(TrimBox), PDF_NAME(ArtBox), PDF_NAME(Rotate),
                                     PDF_NAME(UserUnit) };
    pdf_obj *from = pdf_lookup_page_obj(ctx, src, page), *d = pdf_new_dict(ctx, dst, 4), *ref = NULL, *v;
    size_t i;
    fz_var(ref);
    fz_try(ctx) {
        pdf_dict_put(ctx, d, PDF_NAME(Type), PDF_NAME(Page));
        for (i = 0; i < sizeof keys / sizeof *keys; i++)
            if ((v = pdf_dict_get_inheritable(ctx, from, keys[i])) != NULL) pdf_dict_put_drop(ctx, d, keys[i], pdf_graft_mapped_object(ctx, map, v));
        ref = pdf_add_object(ctx, dst, d);
        mk_append_page(ctx, dst, ref);
    }
    fz_always(ctx) pdf_drop_obj(ctx, d);
    fz_catch(ctx) { pdf_drop_obj(ctx, ref); fz_rethrow(ctx); }
    return ref;
}

/* ------------------------------------------------------------------ before annotations are painted into their pages */

/* An annotation that is painted into the page loses its own /OC, and with it the layer that it is on. The layer goes to its appearance; without one there is nothing to paint while the
 * layer is off, so it is not painted. */
static void keep_layer(fz_context *ctx, pdf_document *pdf, pdf_obj *a)
{
    pdf_obj *oc = pdf_dict_get(ctx, a, PDF_NAME(OC)), *n = pdf_dict_getl(ctx, a, PDF_NAME(AP), PDF_NAME(N), NULL);
    int i;
    if (!oc) return;
    if (pdf_is_stream(ctx, n)) { if (!pdf_dict_get(ctx, n, PDF_NAME(OC))) pdf_dict_put(ctx, n, PDF_NAME(OC), oc); return; }
    for (i = pdf_dict_len(ctx, n) - 1; i >= 0; i--) {
        pdf_obj *st = pdf_dict_get_val(ctx, n, i);
        if (pdf_is_stream(ctx, st) && !pdf_dict_get(ctx, st, PDF_NAME(OC))) pdf_dict_put(ctx, st, PDF_NAME(OC), oc);
    }
    if (!n && pdf_is_ocg_hidden(ctx, pdf, NULL, "View", oc)) pdf_dict_put_int(ctx, a, PDF_NAME(F), pdf_dict_get_int(ctx, a, PDF_NAME(F)) | PDF_ANNOT_IS_HIDDEN);
}

/* The engine paints annotation number N as the picture "AnnotN" of its page. An annotation that is no object of its own is number 0, like the next one of its kind, and in a page that was
 * flattened before, that name can be the one of an earlier annotation: both places then showed the picture of the last one. Such an annotation gets a number of its own. */
static void own_number(fz_context *ctx, pdf_document *pdf, pdf_obj *page, pdf_obj *an, int i)
{
    pdf_obj *a = pdf_array_get(ctx, an, i), *pics = pdf_dict_get(ctx, pdf_dict_get_inheritable(ctx, page, PDF_NAME(Resources)), PDF_NAME(XObject)), *d;
    char name[24];
    int num = pdf_to_num(ctx, a);
    for (;;) {
        fz_snprintf(name, sizeof name, "Annot%d", num);
        if (num > 0 && !pdf_dict_gets(ctx, pics, name)) return;
        d = pdf_copy_dict(ctx, a);
        fz_try(ctx) pdf_array_put_drop(ctx, an, i, pdf_add_object(ctx, pdf, d));
        fz_always(ctx) pdf_drop_obj(ctx, d);
        fz_catch(ctx) fz_rethrow(ctx);
        a = pdf_array_get(ctx, an, i);
        num = pdf_to_num(ctx, a);
    }
}

void mk_before_bake(fz_context *ctx, pdf_document *pdf, int annots, int widgets)
{
    int i, j, n, np = pdf_count_pages(ctx, pdf);
    for (i = 0; i < np; i++) {
        pdf_obj *page = pdf_lookup_page_obj(ctx, pdf, i), *an = pdf_dict_get(ctx, page, PDF_NAME(Annots));
        n = pdf_array_len(ctx, an);
        for (j = 0; j < n; j++) {
            pdf_obj *a = pdf_array_get(ctx, an, j), *st = pdf_dict_get(ctx, a, PDF_NAME(Subtype));
            int widget = pdf_name_eq(ctx, st, PDF_NAME(Widget));
            if (!pdf_is_dict(ctx, a) || pdf_name_eq(ctx, st, PDF_NAME(Link)) || !(widget ? widgets : annots)) continue;
            keep_layer(ctx, pdf, a);
            own_number(ctx, pdf, page, an, j);
        }
    }
}

/* ------------------------------------------------------------------ layers */

typedef struct {
    pdf_graft_map *map;
    pdf_document  *dst;
    mk_numset      used;                     /* the groups of the source that a copied page brought along */
} lwork;

/* The copy of a group, or NULL when no copied page uses it */
static pdf_obj *group_copy(fz_context *ctx, lwork *w, pdf_obj *o) { return mk_numset_has(ctx, &w->used, o) ? pdf_graft_mapped_object(ctx, w->map, o) : NULL; }

/* An array of groups, labels and arrays of the same kind (/Order, /RBGroups, /Locked), with the copies of the groups that are in use. NULL when none is. deep: labels and arrays count. */
static pdf_obj *group_list(fz_context *ctx, lwork *w, pdf_obj *list, int deep)
{
    int i, n = pdf_array_len(ctx, list), k = 0;
    pdf_obj *a = pdf_new_array(ctx, w->dst, n > 0 ? n : 1), *v;
    fz_try(ctx) {
        for (i = 0; i < n; i++) {
            pdf_obj *e = pdf_array_get(ctx, list, i);
            v = NULL;
            if (pdf_is_array(ctx, e)) { if (deep > 0) v = group_list(ctx, w, e, deep - 1); }
            else if (pdf_is_string(ctx, e)) { if (deep > 0) pdf_array_push(ctx, a, e); }
            else v = group_copy(ctx, w, e);
            if (v) { k++; pdf_array_push_drop(ctx, a, v); }
        }
    }
    fz_catch(ctx) { pdf_drop_obj(ctx, a); fz_rethrow(ctx); }
    if (k) return a;
    pdf_drop_obj(ctx, a);
    return NULL;
}

static pdf_obj *array_in(fz_context *ctx, pdf_obj *d, pdf_obj *key)
{
    pdf_obj *a = pdf_dict_get(ctx, d, key);
    return pdf_is_array(ctx, a) ? a : pdf_dict_put_array(ctx, d, key, 4);
}

/* Appends the elements of from (which it drops) to the array holder[key]. */
static void append_list(fz_context *ctx, pdf_obj *holder, pdf_obj *key, pdf_obj *from)
{
    int i;
    if (!from) return;
    fz_try(ctx) { pdf_obj *to = array_in(ctx, holder, key); for (i = 0; i < pdf_array_len(ctx, from); i++) pdf_array_push(ctx, to, pdf_array_get(ctx, from, i)); }
    fz_always(ctx) pdf_drop_obj(ctx, from);
    fz_catch(ctx) fz_rethrow(ctx);
}

static int intent_has(fz_context *ctx, pdf_obj *intent, const char *name)
{
    int i;
    if (pdf_is_name(ctx, intent)) return !strcmp(pdf_to_name(ctx, intent), name) || !strcmp(pdf_to_name(ctx, intent), "All");
    for (i = 0; i < pdf_array_len(ctx, intent); i++) if (intent_has(ctx, pdf_array_get(ctx, intent, i), name)) return 1;
    return pdf_array_len(ctx, intent) == 0 && !strcmp(name, "View");                 /* neither says anything: View, on both sides */
}

/* The result looks only at groups with an intent that its catalog names. A group that it would pass over is always visible. */
static void fit_intent(fz_context *ctx, pdf_obj *group, pdf_obj *cfg_intent)
{
    pdf_obj *own = pdf_dict_get(ctx, group, PDF_NAME(Intent));
    int i, ok = pdf_is_name(ctx, own) ? intent_has(ctx, cfg_intent, pdf_to_name(ctx, own)) : 0;
    for (i = 0; i < pdf_array_len(ctx, own); i++) ok |= intent_has(ctx, cfg_intent, pdf_array_get_name(ctx, own, i));
    if (pdf_is_name(ctx, own) || pdf_array_len(ctx, own) > 0 ? ok : intent_has(ctx, cfg_intent, "View")) return;
    if (pdf_is_array(ctx, cfg_intent)) cfg_intent = pdf_array_get(ctx, cfg_intent, 0);
    if (pdf_is_name(ctx, cfg_intent)) pdf_dict_put(ctx, group, PDF_NAME(Intent), cfg_intent); else pdf_dict_del(ctx, group, PDF_NAME(Intent));
}

/* After the pages of src were copied with map: the groups that they use, entered in the catalog of dst. */
void mk_graft_layers(fz_context *ctx, pdf_graft_map *map, pdf_document *dst, pdf_document *src)
{
    pdf_obj *from = pdf_dict_get(ctx, root_of(ctx, src), PDF_NAME(OCProperties)), *list = pdf_dict_get(ctx, from, PDF_NAME(OCGs)), *cfg = pdf_dict_get(ctx, from, PDF_NAME(D));
    int i, n = pdf_array_len(ctx, list), before = pdf_xref_len(ctx, dst), any = 0;
    mk_numset off = { NULL, 0 };
    pdf_obj *g = NULL;
    lwork w;
    if (n == 0) return;
    memset(&w, 0, sizeof w);
    w.map = map;
    w.dst = dst;
    fz_var(w); fz_var(off); fz_var(g);
    fz_try(ctx) {
        pdf_obj *to, *groups, *d, *a, *as;
        int base_off;
        mk_numset_init(ctx, &w.used, pdf_xref_len(ctx, src));
        mk_numset_init(ctx, &off, pdf_xref_len(ctx, src));
        for (i = 0; i < n; i++) {                                                        /* a group that is copied only now was not used by any page */
            pdf_obj *o = pdf_array_get(ctx, list, i);
            if (!pdf_is_indirect(ctx, o) || !pdf_is_dict(ctx, o)) continue;
            g = pdf_graft_mapped_object(ctx, map, o);
            if (pdf_to_num(ctx, g) < before) { mk_numset_add(ctx, &w.used, o); any = 1; }
            pdf_drop_obj(ctx, g);
            g = NULL;
        }
        if (any) {
            if (pdf_name_eq(ctx, pdf_dict_get(ctx, cfg, PDF_NAME(BaseState)), PDF_NAME(OFF))) for (i = 0; i < n; i++) mk_numset_add(ctx, &off, pdf_array_get(ctx, list, i));
            a = pdf_dict_get(ctx, cfg, PDF_NAME(ON));
            for (i = 0; i < pdf_array_len(ctx, a); i++) {
                int num = pdf_to_num(ctx, pdf_array_get(ctx, a, i));
                if (num > 0 && num < off.len) off.bits[num >> 3] &= (unsigned char)~(1 << (num & 7));
            }
            a = pdf_dict_get(ctx, cfg, PDF_NAME(OFF));
            for (i = 0; i < pdf_array_len(ctx, a); i++) mk_numset_add(ctx, &off, pdf_array_get(ctx, a, i));

            to = pdf_dict_get(ctx, root_of(ctx, dst), PDF_NAME(OCProperties));
            if (!pdf_is_dict(ctx, to)) to = pdf_dict_put_dict(ctx, root_of(ctx, dst), PDF_NAME(OCProperties), 2);
            groups = array_in(ctx, to, PDF_NAME(OCGs));
            d = pdf_dict_get(ctx, to, PDF_NAME(D));
            if (!pdf_is_dict(ctx, d)) d = pdf_dict_put_dict(ctx, to, PDF_NAME(D), 4);
            base_off = pdf_name_eq(ctx, pdf_dict_get(ctx, d, PDF_NAME(BaseState)), PDF_NAME(OFF));
            for (i = 0; i < n; i++) {
                pdf_obj *o = pdf_array_get(ctx, list, i);
                if (!mk_numset_has(ctx, &w.used, o)) continue;
                g = pdf_graft_mapped_object(ctx, map, o);
                pdf_array_push(ctx, groups, g);
                fit_intent(ctx, g, pdf_dict_get(ctx, d, PDF_NAME(Intent)));
                if (mk_numset_has(ctx, &off, o)) pdf_array_push(ctx, array_in(ctx, d, PDF_NAME(OFF)), g);
                else if (base_off) pdf_array_push(ctx, array_in(ctx, d, PDF_NAME(ON)), g);
                pdf_drop_obj(ctx, g);
                g = NULL;
            }
            append_list(ctx, d, PDF_NAME(Order), group_list(ctx, &w, pdf_dict_get(ctx, cfg, PDF_NAME(Order)), 20));
            append_list(ctx, d, PDF_NAME(Locked), group_list(ctx, &w, pdf_dict_get(ctx, cfg, PDF_NAME(Locked)), 0));
            append_list(ctx, d, PDF_NAME(RBGroups), group_list(ctx, &w, pdf_dict_get(ctx, cfg, PDF_NAME(RBGroups)), 1));
            as = pdf_dict_get(ctx, cfg, PDF_NAME(AS));
            for (i = 0; i < pdf_array_len(ctx, as); i++) {                                /* which of them follow the screen, the printer or an export by themselves */
                pdf_obj *e = pdf_array_get(ctx, as, i), *gl = group_list(ctx, &w, pdf_dict_get(ctx, e, PDF_NAME(OCGs)), 0), *ne;
                if (!gl) continue;
                fz_try(ctx) {
                    ne = pdf_array_push_dict(ctx, array_in(ctx, d, PDF_NAME(AS)), 3);
                    if (pdf_dict_gets(ctx, e, "Event")) pdf_dict_puts_drop(ctx, ne, "Event", pdf_graft_mapped_object(ctx, map, pdf_dict_gets(ctx, e, "Event")));
                    if (pdf_dict_gets(ctx, e, "Category")) pdf_dict_puts_drop(ctx, ne, "Category", pdf_graft_mapped_object(ctx, map, pdf_dict_gets(ctx, e, "Category")));
                    pdf_dict_put(ctx, ne, PDF_NAME(OCGs), gl);
                }
                fz_always(ctx) pdf_drop_obj(ctx, gl);
                fz_catch(ctx) fz_rethrow(ctx);
            }
            pdf_drop_ocg(ctx, dst);                                                      /* the engine read the list of layers when it first drew a page: it reads the new one */
            dst->ocg = NULL;
        }
    }
    fz_always(ctx) { pdf_drop_obj(ctx, g); mk_numset_drop(ctx, &w.used); mk_numset_drop(ctx, &off); }
    fz_catch(ctx) fz_rethrow(ctx);
}
