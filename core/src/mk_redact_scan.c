/* mk_redact_scan.c: the content walker of the redaction engine and the ToUnicode trimming (design 5.4.4, WP-1.6).
 *
 * Why a ToUnicode step exists. Subsetting (mk_save, pdf_subset_fonts) removes the glyph shapes that no page uses any more, but it leaves a
 * font's ToUnicode CMap as it was, and MuPDF's own CID fonts carry a map of the whole font (50 KB and more, WP-1.10 note). A map that lists
 * every character of the font hides nothing, but a map that lists the characters of the document (what Word, 한글 and most producers
 * write) still names the characters of the text that was removed. So every font of a redacted page gets a ToUnicode that holds exactly the
 * codes that the whole document still shows: the pages' contents, Form XObjects, annotation and widget appearances. A font that is used
 * only inside a tiling pattern, a soft mask or a Type 3 glyph procedure is not seen by this walk; none of those is text to any reader. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_redact.h"

/* ------------------------------------------------------------------ growth helpers */

static rd_fuse *fuse_find(rd_scan *sc, int tu)
{
    int i;
    for (i = 0; i < sc->nfu; i++) if (sc->fu[i].tu == tu) return &sc->fu[i];
    return NULL;
}

static int fuse_add(fz_context *ctx, rd_scan *sc, int tu, pdf_obj *tuobj, pdf_font_desc *fd)
{
    rd_fuse *f = fuse_find(sc, tu);
    if (f) return (int)(f - sc->fu);
    if (sc->nfu == sc->capfu) {
        int nc = sc->capfu ? sc->capfu * 2 : 16;
        sc->fu = (rd_fuse *)fz_realloc(ctx, sc->fu, (size_t)nc * sizeof *sc->fu);
        sc->capfu = nc;
    }
    f = &sc->fu[sc->nfu];
    memset(f, 0, sizeof *f);
    f->tu = tu;
    f->bits = (unsigned char *)fz_calloc(ctx, 8192, 1);
    sc->nfu++;
    f->tuobj = pdf_keep_obj(ctx, tuobj);
    f->fd = pdf_keep_font(ctx, fd);
    return sc->nfu - 1;
}

static void ip_add(fz_context *ctx, rd_scan *sc, int xref, fz_matrix ctm, pdf_obj *xo, const char *name)
{
    if (sc->nip == sc->capip) {
        int nc = sc->capip ? sc->capip * 2 : 32;
        sc->ip = (rd_iplace *)fz_realloc(ctx, sc->ip, (size_t)nc * sizeof *sc->ip);
        sc->capip = nc;
    }
    sc->ip[sc->nip].xref = xref;
    sc->ip[sc->nip].ctm = ctm;
    sc->ip[sc->nip].q = fz_transform_quad(fz_quad_from_rect(fz_unit_rect), ctm);
    sc->ip[sc->nip].xo = xo;
    snprintf(sc->ip[sc->nip].name, sizeof sc->ip[sc->nip].name, "%s", name);
    sc->nip++;
}

/* ------------------------------------------------------------------ processor callbacks */

static void sc_q(fz_context *ctx, pdf_processor *p)
{
    rd_scan *sc = (rd_scan *)p;
    (void)ctx;
    if (sc->sp < RD_GS_MAX) { sc->gs[sc->sp + 1] = sc->gs[sc->sp]; sc->sp++; } else sc->overflow++;
}

static void sc_Q(fz_context *ctx, pdf_processor *p)
{
    rd_scan *sc = (rd_scan *)p;
    (void)ctx;
    if (sc->overflow) { sc->overflow--; return; }
    if (sc->sp > sc->floor) sc->sp--;
}

static void sc_cm(fz_context *ctx, pdf_processor *p, float a, float b, float c, float d, float e, float f)
{
    rd_scan *sc = (rd_scan *)p;
    (void)ctx;
    sc->gs[sc->sp].ctm = fz_concat(fz_make_matrix(a, b, c, d, e, f), sc->gs[sc->sp].ctm);
}

static void sc_Do_image(fz_context *ctx, pdf_processor *p, const char *name, fz_image *image)
{
    rd_scan *sc = (rd_scan *)p;
    pdf_obj *xo, *holder = NULL;
    pdf_resource_stack *r;
    (void)image;
    if (!sc->want_images) return;
    xo = pdf_lookup_resource(ctx, p->rstack, PDF_NAME(XObject), name);
    for (r = p->rstack; r; r = r->next) {                              /* the dictionary that holds the name, so that a caller can replace the entry */
        pdf_obj *d = pdf_dict_get(ctx, r->resources, PDF_NAME(XObject));
        if (pdf_dict_gets(ctx, d, name)) { holder = d; break; }
    }
    ip_add(ctx, sc, xo ? pdf_to_num(ctx, xo) : 0, sc->gs[sc->sp].ctm, holder, name);
}

static void inv_add(fz_context *ctx, rd_scan *sc, int num)
{
    int i;
    if (num <= 0) return;
    for (i = 0; i < sc->ninv; i++) if (sc->inv[i] == num) return;
    if (sc->ninv == sc->capinv) {
        int nc = sc->capinv ? sc->capinv * 2 : 16;
        sc->inv = (int *)fz_realloc(ctx, sc->inv, (size_t)nc * sizeof *sc->inv);
        sc->capinv = nc;
    }
    sc->inv[sc->ninv++] = num;
}

static void sc_Do_form(fz_context *ctx, pdf_processor *p, const char *name, pdf_obj *form)
{
    rd_scan *sc = (rd_scan *)p;
    int saved_floor = sc->floor, saved_sp = sc->sp, saved_over = sc->overflow;
    (void)name;
    if (sc->depth >= 12 || sc->sp >= RD_GS_MAX) return;
    inv_add(ctx, sc, pdf_to_num(ctx, form));
    sc->gs[sc->sp + 1] = sc->gs[sc->sp];
    sc->sp++;
    sc->gs[sc->sp].ctm = fz_concat(pdf_dict_get_matrix(ctx, form, PDF_NAME(Matrix)), sc->gs[sc->sp].ctm);
    sc->floor = sc->sp;
    sc->overflow = 0;
    sc->depth++;
    fz_try(ctx)
        pdf_process_contents(ctx, p, sc->doc, pdf_xobject_resources(ctx, form), form, NULL, NULL);
    fz_always(ctx) {
        sc->depth--;
        sc->sp = saved_sp; sc->floor = saved_floor; sc->overflow = saved_over;
    }
    fz_catch(ctx)
        fz_rethrow(ctx);
}

static void sc_Tf(fz_context *ctx, pdf_processor *p, const char *name, pdf_font_desc *font, float size)
{
    rd_scan *sc = (rd_scan *)p;
    pdf_obj *fd, *tu;
    (void)size;
    sc->gs[sc->sp].font = -1;
    if (!sc->want_fonts) return;
    fd = pdf_lookup_resource(ctx, p->rstack, PDF_NAME(Font), name);
    tu = pdf_dict_get(ctx, fd, PDF_NAME(ToUnicode));
    if (!tu || !pdf_is_indirect(ctx, tu) || !pdf_is_stream(ctx, tu)) return;
    sc->gs[sc->sp].font = fuse_add(ctx, sc, pdf_to_num(ctx, tu), tu, font);
}

static void sc_show(fz_context *ctx, rd_scan *sc, const unsigned char *s, size_t n)
{
    int fi = sc->gs[sc->sp].font;
    rd_fuse *f;
    size_t pos = 0;
    (void)ctx;
    if (fi < 0) return;
    f = &sc->fu[fi];
    if (!f->fd || !f->fd->encoding) { f->big = 1; return; }
    while (pos < n) {
        unsigned int cpt = 0;
        int inc = pdf_decode_cmap(f->fd->encoding, (unsigned char *)s + pos, (unsigned char *)s + n, &cpt);
        if (cpt > 0xFFFFu) f->big = 1;
        else if (!(f->bits[cpt >> 3] & (1u << (cpt & 7)))) { f->bits[cpt >> 3] |= (unsigned char)(1u << (cpt & 7)); f->ncodes++; }
        pos += inc > 0 ? (size_t)inc : 1;
    }
}

static void sc_Tj(fz_context *ctx, pdf_processor *p, char *str, size_t len) { sc_show(ctx, (rd_scan *)p, (const unsigned char *)str, len); }
static void sc_squote(fz_context *ctx, pdf_processor *p, char *str, size_t len) { sc_show(ctx, (rd_scan *)p, (const unsigned char *)str, len); }
static void sc_dquote(fz_context *ctx, pdf_processor *p, float aw, float ac, char *str, size_t len)
{
    (void)aw; (void)ac;
    sc_show(ctx, (rd_scan *)p, (const unsigned char *)str, len);
}

static void sc_TJ(fz_context *ctx, pdf_processor *p, pdf_obj *array)
{
    int i, n = pdf_array_len(ctx, array);
    for (i = 0; i < n; i++) {
        pdf_obj *it = pdf_array_get(ctx, array, i);
        if (pdf_is_string(ctx, it)) sc_show(ctx, (rd_scan *)p, (const unsigned char *)pdf_to_str_buf(ctx, it), pdf_to_str_len(ctx, it));
    }
}

static void sc_drop(fz_context *ctx, pdf_processor *p)
{
    rd_scan *sc = (rd_scan *)p;
    int i;
    for (i = 0; i < sc->nfu; i++) {
        pdf_drop_obj(ctx, sc->fu[i].tuobj);
        pdf_drop_font(ctx, sc->fu[i].fd);
        fz_free(ctx, sc->fu[i].bits);
    }
    fz_free(ctx, sc->fu);
    fz_free(ctx, sc->ip);
    fz_free(ctx, sc->prot);
    fz_free(ctx, sc->inv);
    sc->inv = NULL; sc->ninv = 0;
    sc->prot = NULL; sc->nprot = 0;
    sc->fu = NULL; sc->ip = NULL; sc->nfu = sc->nip = 0;
}

rd_scan *rd_scan_new(fz_context *ctx, pdf_document *doc, int want_fonts, int want_images)
{
    rd_scan *sc = (rd_scan *)pdf_new_processor(ctx, (int)sizeof(rd_scan));
    sc->super.drop_processor = sc_drop;
    sc->super.op_q = sc_q;
    sc->super.op_Q = sc_Q;
    sc->super.op_cm = sc_cm;
    sc->super.op_Do_image = sc_Do_image;
    sc->super.op_Do_form = sc_Do_form;
    sc->super.op_Tf = sc_Tf;
    sc->super.op_Tj = sc_Tj;
    sc->super.op_TJ = sc_TJ;
    sc->super.op_squote = sc_squote;
    sc->super.op_dquote = sc_dquote;
    sc->doc = doc;
    sc->want_fonts = want_fonts;
    sc->want_images = want_images;
    return sc;
}

void rd_scan_free(fz_context *ctx, rd_scan *sc)
{
    if (sc) pdf_drop_processor(ctx, &sc->super);
}

void rd_scan_page(fz_context *ctx, rd_scan *sc, pdf_page *page)
{
    pdf_obj *contents = pdf_page_contents(ctx, page), *res = pdf_page_resources(ctx, page);
    fz_matrix pctm;
    pdf_annot *a;
    pdf_page_transform(ctx, page, NULL, &pctm);
    sc->sp = 0; sc->floor = 0; sc->overflow = 0; sc->depth = 0;
    sc->gs[0].ctm = pctm;
    sc->gs[0].font = -1;
    pdf_process_contents(ctx, &sc->super, sc->doc, res, contents, NULL, NULL);
    if (!sc->want_fonts) return;
    pdf_processor_push_resources(ctx, &sc->super, res);
    fz_try(ctx) {
        for (a = pdf_first_annot(ctx, page); a; a = pdf_next_annot(ctx, a)) { sc->sp = 0; sc->floor = 0; pdf_process_annot(ctx, &sc->super, a, NULL); }
        for (a = pdf_first_widget(ctx, page); a; a = pdf_next_widget(ctx, a)) { sc->sp = 0; sc->floor = 0; pdf_process_annot(ctx, &sc->super, a, NULL); }
    }
    fz_always(ctx)
        pdf_processor_pop_resources(ctx, &sc->super);
    fz_catch(ctx)
        fz_rethrow(ctx);
}

/* ------------------------------------------------------------------ fonts that the walk cannot see all uses of */

static void prot_add(fz_context *ctx, rd_scan *sc, int num)
{
    int i;
    for (i = 0; i < sc->nprot; i++) if (sc->prot[i] == num) return;
    if (sc->nprot == sc->capprot) {
        int nc = sc->capprot ? sc->capprot * 2 : 16;
        sc->prot = (int *)fz_realloc(ctx, sc->prot, (size_t)nc * sizeof *sc->prot);
        sc->capprot = nc;
    }
    sc->prot[sc->nprot++] = num;
}

static void prot_one(fz_context *ctx, rd_scan *sc, mk_reswalk *w, pdf_obj *res, int unwalked)
{
    pdf_obj *d;
    int i, n;
    d = pdf_dict_get(ctx, res, PDF_NAME(Font));
    for (i = 0, n = pdf_dict_len(ctx, d); i < n; i++) {
        pdf_obj *f = pdf_dict_get_val(ctx, d, i), *tu = pdf_dict_get(ctx, f, PDF_NAME(ToUnicode));
        if (unwalked && tu && pdf_is_indirect(ctx, tu)) prot_add(ctx, sc, pdf_to_num(ctx, tu));
        if (pdf_dict_get(ctx, f, PDF_NAME(Subtype)) == PDF_NAME(Type3)) mk_reswalk_push(ctx, w, f, pdf_dict_get(ctx, f, PDF_NAME(Resources)), 1);
    }
    d = pdf_dict_get(ctx, res, PDF_NAME(XObject));
    for (i = 0, n = pdf_dict_len(ctx, d); i < n; i++) {
        pdf_obj *x = pdf_dict_get_val(ctx, d, i);
        if (pdf_dict_get(ctx, x, PDF_NAME(Subtype)) == PDF_NAME(Form)) {
            int k, walked = 0;
            for (k = 0; k < sc->ninv && !walked; k++) walked = sc->inv[k] == pdf_to_num(ctx, x);
            mk_reswalk_push(ctx, w, x, pdf_dict_get(ctx, x, PDF_NAME(Resources)), unwalked || !walked);      /* a form no `Do` invoked: its text was never counted */
        }
    }
    d = pdf_dict_get(ctx, res, PDF_NAME(Pattern));
    for (i = 0, n = pdf_dict_len(ctx, d); i < n; i++) { pdf_obj *x = pdf_dict_get_val(ctx, d, i); mk_reswalk_push(ctx, w, x, pdf_dict_get(ctx, x, PDF_NAME(Resources)), 1); }
    d = pdf_dict_get(ctx, res, PDF_NAME(ExtGState));
    for (i = 0, n = pdf_dict_len(ctx, d); i < n; i++) {
        pdf_obj *sm = pdf_dict_get(ctx, pdf_dict_get_val(ctx, d, i), PDF_NAME(SMask));
        if (pdf_is_dict(ctx, sm)) { pdf_obj *g = pdf_dict_get(ctx, sm, PDF_NAME(G)); mk_reswalk_push(ctx, w, g, pdf_dict_get(ctx, g, PDF_NAME(Resources)), 1); }
    }
}

/* What the walk has not handed out yet: one walk serves the whole document, so what the pages share is read once. */
static void prot_run(fz_context *ctx, rd_scan *sc, mk_reswalk *w)
{
    pdf_obj *res;
    int unwalked;
    while ((res = mk_reswalk_next(ctx, w, &unwalked, NULL)) != NULL) prot_one(ctx, sc, w, res, unwalked);
}

void rd_scan_protect(fz_context *ctx, rd_scan *sc)
{
    pdf_document *doc = sc->doc;
    int i, n = pdf_count_pages(ctx, doc);
    pdf_obj *form = pdf_dict_get(ctx, pdf_dict_get(ctx, pdf_trailer(ctx, doc), PDF_NAME(Root)), PDF_NAME(AcroForm));
    mk_reswalk w;
    memset(&w, 0, sizeof w);
    fz_try(ctx) {
      for (i = 0; i < n; i++) {
        pdf_obj *po = pdf_lookup_page_obj(ctx, doc, i), *an = pdf_dict_get(ctx, po, PDF_NAME(Annots));
        int k;
        mk_reswalk_push(ctx, &w, po, pdf_dict_get_inheritable(ctx, po, PDF_NAME(Resources)), 0);
        for (k = 0; k < pdf_array_len(ctx, an); k++) {                                    /* the appearance of a hidden annotation is never painted, so never walked */
            pdf_obj *a = pdf_array_get(ctx, an, k);
            if (pdf_dict_get_int(ctx, a, PDF_NAME(F)) & (2 | 32)) mk_reswalk_push(ctx, &w, a, pdf_dict_getl(ctx, a, PDF_NAME(AP), PDF_NAME(N), PDF_NAME(Resources), NULL), 1);
        }
        prot_run(ctx, sc, &w);
      }
      mk_reswalk_push(ctx, &w, form, pdf_dict_get(ctx, form, PDF_NAME(DR)), 1);
      prot_run(ctx, sc, &w);
    }
    fz_always(ctx) mk_reswalk_drop(ctx, &w);
    fz_catch(ctx) fz_rethrow(ctx);
}

/* ------------------------------------------------------------------ ToUnicode trimming */

static void put_hex(fz_buffer *b, unsigned v, int digits, fz_context *ctx)
{
    char t[12];
    snprintf(t, sizeof t, "%0*X", digits, v);
    fz_append_string(ctx, b, t);
}

static void put_utf16(fz_buffer *b, const int *cp, int n, fz_context *ctx)
{
    int i;
    for (i = 0; i < n; i++) {
        unsigned c = (unsigned)cp[i];
        if (c >= 0x10000u) { c -= 0x10000u; put_hex(b, 0xD800u + (c >> 10), 4, ctx); put_hex(b, 0xDC00u + (c & 0x3FFu), 4, ctx); }
        else put_hex(b, c, 4, ctx);
    }
}

/* Entries of a CMap: the sum of the widths of its ranges, and the one-to-many entries. Only used for the count of what was removed. */
static int cmap_entries(const pdf_cmap *m)
{
    int i, n = m->mlen;
    for (i = 0; i < m->rlen; i++) n += (int)m->ranges[i].high - (int)m->ranges[i].low + 1;
    for (i = 0; i < m->xlen; i++) n += (int)(m->xranges[i].high - m->xranges[i].low) + 1;
    return n;
}

int rd_trim_tounicode(fz_context *ctx, pdf_document *doc, const rd_scan *before, const rd_scan *after, int *removed)
{
    int bi, fonts = 0;
    for (bi = 0; bi < before->nfu; bi++) {
        const rd_fuse *a = NULL;
        int ai, width = 0, k, nk = 0, left, before_entries = 0;
        pdf_cmap *map = NULL;
        fz_buffer *buf = NULL;
        unsigned *codes = NULL, code;
        for (ai = 0; ai < after->nfu; ai++) if (after->fu[ai].tu == before->fu[bi].tu) a = &after->fu[ai];
        if (!a || a->big || a->ncodes == 0 || !a->fd || !a->fd->encoding) continue;     /* not shown any more, or not understood: leave the map alone */
        for (k = 0; k < after->nprot; k++) if (after->prot[k] == a->tu) break;
        if (k < after->nprot) continue;                                  /* also reachable from a pattern, soft mask, Type 3 glyph or /DR: not all uses were seen */
        for (k = 0; k < a->fd->encoding->codespace_len; k++) {
            if (width == 0) width = a->fd->encoding->codespace[k].n;
            else if (width != a->fd->encoding->codespace[k].n) width = -1;
        }
        if (width < 1 || width > 2) continue;
        fz_var(map);
        fz_var(buf);
        fz_var(codes);
        fz_try(ctx) {
            int out[PDF_MRANGE_CAP];
            map = pdf_load_embedded_cmap(ctx, doc, a->tuobj);
            before_entries = cmap_entries(map);
            codes = (unsigned *)fz_malloc(ctx, (size_t)(a->ncodes + 1) * sizeof *codes);
            for (code = 0; code <= 0xFFFFu; code++)                      /* the shown codes that the old map can translate */
                if ((a->bits[code >> 3] & (1u << (code & 7))) && pdf_lookup_cmap_full(map, code, out) > 0 && nk < a->ncodes) codes[nk++] = code;
            if (nk > 0) {
                buf = fz_new_buffer(ctx, 4096);
                fz_append_string(ctx, buf, "/CIDInit /ProcSet findresource begin\n12 dict begin\nbegincmap\n/CIDSystemInfo <</Registry (Adobe)/Ordering (UCS)/Supplement 0>> def\n"
                                           "/CMapName /Adobe-Identity-UCS def\n/CMapType 2 def\n1 begincodespacerange\n<");
                put_hex(buf, 0, width * 2, ctx);
                fz_append_string(ctx, buf, "> <");
                put_hex(buf, width == 1 ? 0xFFu : 0xFFFFu, width * 2, ctx);
                fz_append_string(ctx, buf, ">\nendcodespacerange\n");
                for (k = 0, left = nk; left > 0; ) {
                    int blk = left > 100 ? 100 : left, j;
                    char head[32];
                    snprintf(head, sizeof head, "%d beginbfchar\n", blk);
                    fz_append_string(ctx, buf, head);
                    for (j = 0; j < blk; j++, k++) {
                        int n = pdf_lookup_cmap_full(map, codes[k], out);
                        fz_append_string(ctx, buf, "<"); put_hex(buf, codes[k], width * 2, ctx); fz_append_string(ctx, buf, "> <");
                        put_utf16(buf, out, n > PDF_MRANGE_CAP ? PDF_MRANGE_CAP : n, ctx);
                        fz_append_string(ctx, buf, ">\n");
                    }
                    fz_append_string(ctx, buf, "endbfchar\n");
                    left -= blk;
                }
                fz_append_string(ctx, buf, "endcmap\nCMapName currentdict /CMap defineresource pop\nend\nend\n");
                pdf_update_stream(ctx, doc, a->tuobj, buf, 0);
                fonts++;
                if (removed && before_entries > nk) *removed += before_entries - nk;
            }
        }
        fz_always(ctx) {
            fz_free(ctx, codes);
            fz_drop_buffer(ctx, buf);
            pdf_drop_cmap(ctx, map);
        }
        fz_catch(ctx)
            fz_rethrow(ctx);
    }
    return fonts;
}
