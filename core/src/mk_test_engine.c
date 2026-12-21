/* mk_test_engine.c: proves the MuPDF libraries linked into this binary work (suite "engine"): a context, the
 * document handlers, a PDF built in memory with a correct xref, page geometry and one rendered page. It exists so that
 * the exe contains the real engine from WP-0.2 on, and so that its size and Control Flow Guard tables are representative. */
#include <stdio.h>
#include <string.h>

#include "mupdf/fitz.h"
#include "mupdf/pdf.h"

#include "mk_internal.h"

/* One page, 200 x 100 pt, no content stream. Returns the length. */
static size_t build_pdf(char *buf, size_t cap)
{
    size_t off[4], n = 0, xref;
    int i;
    n += (size_t)snprintf(buf + n, cap - n, "%%PDF-1.4\n");
    off[1] = n; n += (size_t)snprintf(buf + n, cap - n, "1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n");
    off[2] = n; n += (size_t)snprintf(buf + n, cap - n, "2 0 obj\n<< /Type /Pages /Kids [3 0 R] /Count 1 >>\nendobj\n");
    off[3] = n; n += (size_t)snprintf(buf + n, cap - n, "3 0 obj\n<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 100] >>\nendobj\n");
    xref = n;
    n += (size_t)snprintf(buf + n, cap - n, "xref\n0 4\n0000000000 65535 f \n");
    for (i = 1; i <= 3; i++) n += (size_t)snprintf(buf + n, cap - n, "%010lu 00000 n \n", (unsigned long)off[i]);
    n += (size_t)snprintf(buf + n, cap - n, "trailer\n<< /Size 4 /Root 1 0 R >>\nstartxref\n%lu\n%%%%EOF\n", (unsigned long)xref);
    return n;
}

static void t_smoke(mk_test *t)
{
    char pdf[1024];
    size_t pdf_len = build_pdf(pdf, sizeof pdf);
    fz_context *ctx = fz_new_context(NULL, NULL, 64u * 1024 * 1024);      /* fails if header and library versions differ */
    fz_document *doc = NULL;
    fz_page *page = NULL;
    fz_pixmap *pix = NULL;
    int pages = -1, repaired = -1, w = 0, h = 0, white = 0;
    fz_rect box = fz_empty_rect;

    MK_CHECK(t, ctx != NULL);
    if (!ctx) return;
    fz_var(doc);
    fz_var(page);
    fz_var(pix);
    fz_try(ctx) {
        fz_stream *stm;
        fz_register_document_handlers(ctx);
        stm = fz_open_memory(ctx, (const unsigned char *)pdf, pdf_len);
        doc = fz_open_document_with_stream(ctx, "application/pdf", stm);
        fz_drop_stream(ctx, stm);
        pages = fz_count_pages(ctx, doc);
        repaired = pdf_was_repaired(ctx, pdf_specifics(ctx, doc));
        page = fz_load_page(ctx, doc, 0);
        box = fz_bound_page(ctx, page);
        pix = fz_new_pixmap_from_page(ctx, page, fz_identity, fz_device_rgb(ctx), 0);
        w = fz_pixmap_width(ctx, pix);
        h = fz_pixmap_height(ctx, pix);
        white = fz_pixmap_samples(ctx, pix)[0] == 255 && fz_pixmap_samples(ctx, pix)[w * h * 3 - 1] == 255;
    }
    fz_always(ctx) {
        fz_drop_pixmap(ctx, pix);
        fz_drop_page(ctx, page);
        fz_drop_document(ctx, doc);
    }
    fz_catch(ctx) {
        MK_CHECK_STR(t, fz_caught_message(ctx), "no exception");
    }
    fz_drop_context(ctx);
    MK_CHECK_INT(t, pages, 1);
    MK_CHECK_INT(t, repaired, 0);                                          /* the xref we wrote is valid */
    MK_CHECK(t, box.x1 - box.x0 == 200 && box.y1 - box.y0 == 100);
    MK_CHECK_INT(t, w, 200);
    MK_CHECK_INT(t, h, 100);
    MK_CHECK(t, white);                                                    /* an empty page renders white */
}

const mk_test_case mk_tests_engine[] = {
    { "engine.mupdf.smoke", t_smoke },
    { NULL, NULL }
};
