/* mk_render.c: display list and bitmap helpers shared by the shell and the CLI (design 4.4, 4.2).
 *
 * The page is interpreted once into a display list on the doc thread (mk_page_display_list); any number of render
 * threads then run that list into a BGRA bitmap with their own cloned context (mk_render_list), which is the split the
 * design's thread model needs. Conventions (zoom, clip, rotate, ownership of the bitmap) are in core.h. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_priv.h"

struct mk_render_cookie { fz_cookie ck; };

static _Thread_local mk_render_cookie *t_stop;

void mk_stop_use(mk_render_cookie *c) { t_stop = c; }
int mk_stopped(void) { return t_stop && *(volatile int *)&t_stop->ck.abort; }
fz_cookie *mk_ck(void) { return t_stop ? &t_stop->ck : NULL; }
void mk_stop_check(fz_context *ctx) { if (mk_stopped()) fz_throw(ctx, FZ_ERROR_ABORT, "stopped"); }

void mk_run_done(fz_context *ctx, fz_device *dev)
{
    if (mk_stopped()) { dev->close_device = NULL; fz_throw(ctx, FZ_ERROR_ABORT, "stopped"); }      /* fz_drop_device() warns about a device that was not closed */
    fz_close_device(ctx, dev);
}

fz_display_list *mk_new_page_list(fz_context *ctx, fz_page *page)
{
    fz_display_list *dl = fz_new_display_list(ctx, fz_bound_page(ctx, page));
    fz_device *dev = NULL;
    fz_var(dev);
    fz_try(ctx) {
        dev = fz_new_list_device(ctx, dl);
        fz_run_page(ctx, page, dev, fz_identity, mk_ck());
        mk_run_done(ctx, dev);
    }
    fz_always(ctx) fz_drop_device(ctx, dev);
    fz_catch(ctx) { fz_drop_display_list(ctx, dl); fz_rethrow(ctx); }
    return dl;
}

mk_status mk_page_display_list(mk_session *s, int page, void **out)
{
    fz_page *pg = NULL;
    fz_display_list *dl = NULL;
    mk_status st = MK_OK;
    int n;
    if (!s || !out) return MK_E_ARG;
    *out = NULL;
    n = mk_page_count(s);
    if (page < 0 || page >= n) return mk_fail(s, MK_E_ARG, "PAGE_RANGE", "page %d is outside 1..%d", page + 1, n);
    fz_var(pg);
    fz_var(dl);
    fz_try(s->ctx) {
        pg = fz_load_page(s->ctx, s->doc, page);
        dl = mk_new_page_list(s->ctx, pg);
    }
    fz_always(s->ctx) fz_drop_page(s->ctx, pg);
    fz_catch(s->ctx) {
        fz_drop_display_list(s->ctx, dl);
        dl = NULL;
        st = mk_fail_fz(s, s->ctx, MK_E_FORMAT, "DAMAGED", "page could not be read");
    }
    *out = dl;
    return st;
}

void mk_display_list_free(mk_session *s, void *display_list)
{
    if (s && display_list) fz_drop_display_list(s->ctx, (fz_display_list *)display_list);
}

mk_render_cookie *mk_render_cookie_new(void) { return (mk_render_cookie *)calloc(1, sizeof(mk_render_cookie)); }
void mk_render_cookie_reset(mk_render_cookie *c) { if (c) memset(&c->ck, 0, sizeof c->ck); }
void mk_render_cookie_abort(mk_render_cookie *c) { if (c) *(volatile int *)&c->ck.abort = 1; }
void mk_render_cookie_free(mk_render_cookie *c) { free(c); }

mk_status mk_render_list_ex(void *fz_ctx_clone, void *display_list, float zoom, int rotate, mk_rect clip,
                            int *w, int *h, unsigned char **bgra_out, mk_render_cookie *c)
{
    fz_context *ctx = (fz_context *)fz_ctx_clone;
    fz_display_list *dl = (fz_display_list *)display_list;
    fz_pixmap *pix = NULL;
    fz_device *dev = NULL;
    unsigned char *buf = NULL;
    int bw = 0, bh = 0, failed = 0;

    if (!ctx || !dl || !w || !h || !bgra_out || !c || !(zoom > 0.0f) || zoom > 64.0f) return MK_E_ARG;
    *w = *h = 0;
    *bgra_out = NULL;
    if (*(volatile int *)&c->ck.abort) return MK_E_CANCELLED;
    fz_var(pix);
    fz_var(dev);
    fz_var(buf);
    fz_try(ctx) {
        fz_rect page = fz_bound_display_list(ctx, dl), area = page;
        fz_matrix ctm = fz_concat(fz_rotate((float)rotate), fz_scale(zoom, zoom));
        fz_irect bbox;
        if (clip.x1 > clip.x0 && clip.y1 > clip.y0) area = fz_intersect_rect(page, fz_make_rect(clip.x0, clip.y0, clip.x1, clip.y1));
        bbox = fz_round_rect(fz_transform_rect(area, ctm));
        bw = bbox.x1 - bbox.x0;
        bh = bbox.y1 - bbox.y0;
        if (bw <= 0 || bh <= 0) fz_throw(ctx, FZ_ERROR_ARGUMENT, "the clip is empty");
        if ((double)bw * (double)bh * 4.0 > 1.0e9) fz_throw(ctx, FZ_ERROR_ARGUMENT, "bitmap would be larger than 1 GB");
        buf = (unsigned char *)malloc((size_t)bw * (size_t)bh * 4);
        if (!buf) fz_throw(ctx, FZ_ERROR_SYSTEM, "out of memory for a %d x %d bitmap", bw, bh);
        pix = fz_new_pixmap_with_bbox_and_data(ctx, fz_device_bgr(ctx), bbox, NULL, 1, buf);
        fz_clear_pixmap_with_value(ctx, pix, 255);             /* white paper, opaque */
        dev = fz_new_draw_device(ctx, ctm, pix);
        fz_run_display_list(ctx, dl, dev, fz_identity, area, &c->ck);
        fz_close_device(ctx, dev);
    }
    fz_always(ctx) { fz_drop_device(ctx, dev); fz_drop_pixmap(ctx, pix); }
    fz_catch(ctx) failed = 1;
    if (failed) { free(buf); return MK_E_INTERNAL; }
    if (*(volatile int *)&c->ck.abort) { free(buf); return MK_E_CANCELLED; }      /* aborted mid-page: the bitmap is incomplete */
    *w = bw;
    *h = bh;
    *bgra_out = buf;
    return MK_OK;
}

mk_status mk_render_list(void *fz_ctx_clone, void *display_list, float zoom, int rotate, mk_rect clip,
                         int *w, int *h, unsigned char **bgra_out, mk_progress *p)
{
    mk_render_cookie c;
    mk_status st;
    memset(&c, 0, sizeof c);
    if (p && p->abort) return MK_E_CANCELLED;
    st = mk_render_list_ex(fz_ctx_clone, display_list, zoom, rotate, clip, w, h, bgra_out, &c);
    if (st == MK_OK && p) { p->progress = 1; p->progress_max = 1; }
    return st;
}

int mk_was_repaired(mk_session *s) { return s ? s->repaired : 0; }

/* PNG file from a BGRA bitmap, opaque. A private context: no session, any thread. */
mk_status mk_write_png_bgra(const char *path_utf8, const unsigned char *bgra, int w, int h)
{
    mk_diag diag;
    fz_context *ctx;
    fz_pixmap *pix = NULL;
    fz_buffer *buf = NULL;
    unsigned char *copy;
    mk_status st = MK_OK;
    size_t i, n = (size_t)w * (size_t)h;
    if (!path_utf8 || !bgra || w <= 0 || h <= 0) return MK_E_ARG;
    copy = (unsigned char *)malloc(n * 4);
    if (!copy) return MK_E_INTERNAL;
    memcpy(copy, bgra, n * 4);
    for (i = 0; i < n; i++) copy[i * 4 + 3] = 255;               /* GDI leaves alpha at 0 */
    memset(&diag, 0, sizeof diag);
    ctx = mk_new_context(0, &diag);
    if (!ctx) { free(copy); return MK_E_INTERNAL; }
    fz_var(pix);
    fz_var(buf);
    fz_try(ctx) {
        unsigned char *data;
        size_t len = 0;
        mk_oserr e;
        pix = fz_new_pixmap_with_data(ctx, fz_device_bgr(ctx), w, h, NULL, 1, w * 4, copy);
        buf = fz_new_buffer_from_pixmap_as_png(ctx, pix, fz_default_color_params);
        len = fz_buffer_storage(ctx, buf, &data);
        if (mk_os_write_file(path_utf8, data, len, &e) != 0) fz_throw(ctx, FZ_ERROR_SYSTEM, "cannot write the PNG file");
    }
    fz_always(ctx) { fz_drop_buffer(ctx, buf); fz_drop_pixmap(ctx, pix); }
    fz_catch(ctx) st = MK_E_IO;
    fz_drop_context(ctx);
    free(copy);
    return st;
}

/* PNG bytes from a BGRA bitmap made by mk_render_list. Caller frees with mk_free(). */
mk_status mk_png_from_bgra(mk_session *s, const unsigned char *bgra, int w, int h, float dpi, unsigned char **png, size_t *n)
{
    fz_context *ctx = s->ctx;
    fz_pixmap *pix = NULL;
    fz_buffer *buf = NULL;
    mk_status st = MK_OK;
    *png = NULL;
    *n = 0;
    fz_var(pix);
    fz_var(buf);
    fz_try(ctx) {
        unsigned char *data;
        size_t len;
        pix = fz_new_pixmap_with_data(ctx, fz_device_bgr(ctx), w, h, NULL, 1, w * 4, (unsigned char *)bgra);
        fz_set_pixmap_resolution(ctx, pix, (int)(dpi + 0.5f), (int)(dpi + 0.5f));
        buf = fz_new_buffer_from_pixmap_as_png(ctx, pix, fz_default_color_params);
        len = fz_buffer_storage(ctx, buf, &data);
        *png = (unsigned char *)malloc(len ? len : 1);
        if (!*png) fz_throw(ctx, FZ_ERROR_SYSTEM, "out of memory");
        memcpy(*png, data, len);
        *n = len;
    }
    fz_always(ctx) { fz_drop_buffer(ctx, buf); fz_drop_pixmap(ctx, pix); }
    fz_catch(ctx) st = mk_fail_fz(s, ctx, MK_E_INTERNAL, "INTERNAL", "PNG encoding failed");
    return st;
}
