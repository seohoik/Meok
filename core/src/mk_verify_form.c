/* mk_verify_form.c: V2 for text that no page draws (WP-2.2, adversarial round).
 *
 * The page text index of V2 reads what a page paints. A Form XObject that sits in a page's /Resources but is never invoked by `Do`, or the appearance stream of an
 * annotation that is hidden, is not painted, so a confirmed string written in it (in a CID font, where V8 sees only glyph codes, or as a hex string) was invisible to
 * every check and survived a redaction of the pages it hangs on. Here every Form XObject of the file that the pages and their visible annotations do not draw is run
 * through MuPDF's own text extraction (fonts and ToUnicode maps decide, as for a page) and the same tolerant find as V2 is applied to what it says. A hit names the
 * page whose resources reach the form, so that the one-click fix of the result dialog (the page as a picture) knows where to go. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_verify_int.h"

typedef struct { pdf_processor super; unsigned char *drawn; int n, depth; pdf_document *doc; } dproc;

/* A processor that only records which Form XObjects a content stream invokes, and follows them. */
static void dp_form(fz_context *ctx, pdf_processor *proc, const char *name, pdf_obj *form)
{
    dproc *d = (dproc *)proc;
    int num = pdf_to_num(ctx, form);
    (void)name;
    if (num <= 0 || num >= d->n || d->drawn[num] || d->depth > 12) return;
    d->drawn[num] = 1;
    d->depth++;
    fz_try(ctx) pdf_process_contents(ctx, proc, d->doc, pdf_dict_get(ctx, form, PDF_NAME(Resources)), form, NULL, NULL);
    fz_always(ctx) d->depth--;
    fz_catch(ctx) fz_report_error(ctx);
}

static void run_drawn(fz_context *ctx, dproc *d, pdf_obj *res, pdf_obj *stm)
{
    fz_try(ctx) pdf_process_contents(ctx, &d->super, d->doc, res, stm, NULL, NULL);
    fz_catch(ctx) fz_report_error(ctx);
}

/* The appearance streams of the visible annotations of a page are painted (and read by the page text index); a hidden one is not. */
static void mark_annots(fz_context *ctx, dproc *d, pdf_obj *po)
{
    pdf_obj *an = pdf_dict_get(ctx, po, PDF_NAME(Annots));
    int k;
    for (k = 0; k < pdf_array_len(ctx, an); k++) {
        pdf_obj *a = pdf_array_get(ctx, an, k), *n = pdf_dict_getl(ctx, a, PDF_NAME(AP), PDF_NAME(N), NULL), *as = pdf_dict_get(ctx, a, PDF_NAME(AS));
        int fl = pdf_dict_get_int(ctx, a, PDF_NAME(F)), num;
        if ((fl & 2) || (fl & 32) || !n) continue;                                            /* Hidden, NoView */
        if (!pdf_is_stream(ctx, n) && as) n = pdf_dict_get(ctx, n, as);
        num = pdf_to_num(ctx, n);
        if (num > 0 && num < d->n && pdf_is_stream(ctx, n)) {
            d->drawn[num] = 1;
            run_drawn(ctx, d, pdf_dict_get(ctx, n, PDF_NAME(Resources)), n);
        }
    }
}

/* The text of one form, with ActualText honoured or not (as the two passes of the page index); a malloc'd UTF-8 string, NULL on failure. */
static char *form_text(fz_context *ctx, pdf_document *doc, pdf_obj *form, int ignore_actual)
{
    fz_stext_page *st = NULL;
    fz_device *dev = NULL;
    pdf_processor *proc = NULL;
    fz_buffer *buf = NULL;
    fz_output *out = NULL;
    char *r = NULL;
    fz_stext_options o;
    fz_var(st); fz_var(dev); fz_var(proc); fz_var(buf); fz_var(out); fz_var(r);
    fz_init_stext_options(ctx, &o);
    o.flags = ignore_actual ? FZ_STEXT_IGNORE_ACTUALTEXT : 0;
    fz_try(ctx) {
        const unsigned char *d = NULL;
        size_t n;
        st = fz_new_stext_page(ctx, fz_make_rect(-1e5f, -1e5f, 1e5f, 1e5f));
        dev = fz_new_stext_device(ctx, st, &o);
        proc = pdf_new_run_processor(ctx, doc, dev, fz_identity, -1, "View", NULL, NULL, NULL, NULL, NULL);
        pdf_process_contents(ctx, proc, doc, pdf_dict_get(ctx, form, PDF_NAME(Resources)), form, NULL, NULL);
        pdf_close_processor(ctx, proc);
        fz_close_device(ctx, dev);
        buf = fz_new_buffer(ctx, 1024);
        out = fz_new_output_with_buffer(ctx, buf);
        fz_print_stext_page_as_text(ctx, out, st);
        fz_close_output(ctx, out);
        fz_terminate_buffer(ctx, buf);
        n = fz_buffer_storage(ctx, buf, (unsigned char **)&d);
        r = (char *)malloc(n + 1);
        if (r) { memcpy(r, d, n); r[n] = '\0'; }
    }
    fz_always(ctx) {
        fz_drop_output(ctx, out); fz_drop_buffer(ctx, buf);
        pdf_drop_processor(ctx, proc); fz_drop_device(ctx, dev); fz_drop_stext_page(ctx, st);
    }
    fz_catch(ctx) { free(r); r = NULL; }
    return r;
}

void vk_undrawn(vctx *v)
{
    mk_session *s = vk_session(v);
    fz_context *ctx = s ? s->ctx : NULL;
    pdf_document *doc = s ? s->pdf : NULL;
    int np, i, n, nl, forced = 0;
    unsigned char *saved = NULL;
    dproc *d = NULL;
    if (!doc || vk_ntargets(v) == 0) return;
    np = pdf_count_pages(ctx, doc);
    n = pdf_xref_len(ctx, doc);
    d = (dproc *)pdf_new_processor(ctx, (int)sizeof *d);
    if (!d) return;
    d->super.op_Do_form = dp_form;
    d->drawn = (unsigned char *)calloc((size_t)n + 1, 1);
    d->n = n; d->doc = doc;
    nl = pdf_count_layers(ctx, doc);
    saved = (unsigned char *)calloc((size_t)nl + 1, 1);
    if (!d->drawn || !saved) { free(d->drawn); free(saved); pdf_drop_processor(ctx, &d->super); vk_cannot(v, V2, "out of memory"); return; }
    for (i = 0; i < nl; i++) { saved[i] = (unsigned char)pdf_layer_is_enabled(ctx, doc, i); if (!saved[i]) forced++; pdf_enable_layer(ctx, doc, i, 1); }
    for (i = 0; i < np; i++) {
        pdf_obj *po = pdf_lookup_page_obj(ctx, doc, i);
        run_drawn(ctx, d, pdf_dict_get_inheritable(ctx, po, PDF_NAME(Resources)), pdf_dict_get(ctx, po, PDF_NAME(Contents)));
        mark_annots(ctx, d, po);
    }
    for (i = 1; i < n; i++) {
        pdf_obj *o = NULL;
        int alt;
        fz_var(o);
        if (d->drawn[i]) continue;
        fz_try(ctx) {
            if (pdf_obj_num_is_stream(ctx, doc, i)) {
                o = pdf_new_indirect(ctx, doc, i, 0);                                           /* a reference, so that the stream can be opened through it */
                if (!pdf_name_eq(ctx, pdf_dict_get(ctx, o, PDF_NAME(Subtype)), PDF_NAME(Form))) { pdf_drop_obj(ctx, o); o = NULL; }
            }
        }
        fz_catch(ctx) { pdf_drop_obj(ctx, o); o = NULL; }
        if (!o) continue;
        for (alt = 0; alt < 2; alt++) {
            char *t = form_text(ctx, doc, o, alt);
            vhit *hits;
            int h, c;
            if (!t) continue;
            hits = vk_find_in_utf8(v, t, &c);
            if (c < 0) vk_cannot(v, V2, "out of memory while searching a form");
            for (h = 0; h < c; h++) {
                char en[80], ko[80], where[120], where_ko[120];
                int pg = -1;
                vk_object_place(v, i, en, sizeof en, ko, sizeof ko, &pg);
                snprintf(where, sizeof where, "%s (object %d, not in the page text of any page)", en, i);
                snprintf(where_ko, sizeof where_ko, "%s(개체 %d, 어느 쪽의 본문에도 없음)", ko, i);
                vk_found(v, V2, pg, i, hits[h].target, 0, where, where_ko, NULL);
            }
            free(hits); free(t);
            if (c > 0) break;
        }
        pdf_drop_obj(ctx, o);
    }
    for (i = 0; i < nl; i++) pdf_enable_layer(ctx, doc, i, saved[i]);
    (void)forced;
    free(saved); free(d->drawn);
    pdf_drop_processor(ctx, &d->super);
}
