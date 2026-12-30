/* mk_pages_graft.c: what a page of another file brings along besides its content (1.1): its place in the page tree. */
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
