/* mk_annot.c: annotations (design 5.8, WP-1.12): highlight, underline, strike-out, note, text box (FreeText), rectangle and image
 * stamp; list, change, delete, export (CSV, Markdown, text).
 *
 * Rules (design 5.8, appendix B):
 *  - Every mutator is one journal operation through mk_run_op (B1); the file is written by mk_save only.
 *  - An annotation made by another producer is never regenerated: MuPDF's own synthesis runs only for an annotation that a setter
 *    flagged, and `set contents` on a non-FreeText annotation writes /Contents directly so that its appearance stays as it is.
 *  - The appearance of a text box is built here, with an embeddable system font (B6, B8): the text is laid out with glyph advances,
 *    drawn through the PDF device, which embeds the font, and the font file is replaced by a subset of the glyphs drawn right there
 *    (mk_subset_added_font, decision 0006). The save does not subset because a text box was added: MuPDF's save-time subsetter would also
 *    cut every other font of the document down to the glyphs it can see, which loses glyphs drawn in patterns, soft masks and /DR.
 *  - MuPDF caches font and image objects per document. After an undo or an abandoned operation the cached objects no longer exist,
 *    so the cache is forgotten before an operation adds a font or an image (the "stale font cache after undo" trap).
 *  - The id of an annotation is the object number of its dictionary: stable while the session lives, invalid after a save (the
 *    session is reloaded and renumbered, B10). /NM carries a name that survives saving.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "mk_priv.h"
#include "mk_text.h"

static char g_author[128];                    /* the setting AnnotAuthor: empty by default, an author name is personal data (5.8) */

void mk_annot_set_default_author(const char *utf8) { snprintf(g_author, sizeof g_author, "%s", utf8 ? utf8 : ""); }

/* ---------------------------------------------------------------- helpers */

static char *dup_str(const char *s)
{
    size_t n = s ? strlen(s) : 0;
    char *p = (char *)malloc(n + 1);
    if (p) { if (n) memcpy(p, s, n); p[n] = '\0'; }
    return p;
}

/* /MkFont: the family a text box was made with (a private key; other producers ignore it). */
static void put_family(fz_context *ctx, pdf_obj *o, const char *family) { pdf_dict_puts_drop(ctx, o, "MkFont", pdf_new_text_string(ctx, family)); }
static const char *get_family(fz_context *ctx, pdf_obj *o) { return pdf_to_text_string(ctx, pdf_dict_gets(ctx, o, "MkFont")); }

/* MuPDF keeps the PDF objects of fonts and images it has added in tables on the document. Undo and abandon remove those objects
 * from the file but not from the tables, so the next add would reference an object that is gone. Forget the tables first. */
static void forget_resources(fz_context *ctx, pdf_document *doc)
{
    pdf_drop_resource_tables(ctx, doc);
    doc->resources.fonts = NULL;
    doc->resources.colorspaces = NULL;
    doc->resources.images = NULL;
}

/* "D:yyyymmddHHMMSS+09'00'" in local time with its offset, so that the date a person reads is the date on his clock. */
static void put_date(fz_context *ctx, pdf_obj *obj, pdf_obj *key)
{
    time_t t = time(NULL);
    struct tm lt, gt, lc;
    char buf[40];
    long off;
    localtime_s(&lt, &t);
    gmtime_s(&gt, &t);
    gt.tm_isdst = lt.tm_isdst;
    lc = lt;                                  /* mktime normalises its argument: work on copies */
    off = (long)difftime(mktime(&lc), mktime(&gt)) / 60;
    snprintf(buf, sizeof buf, "D:%04d%02d%02d%02d%02d%02d%c%02ld'%02ld'", lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday, lt.tm_hour, lt.tm_min,
             lt.tm_sec, off < 0 ? '-' : '+', labs(off) / 60, labs(off) % 60);
    pdf_dict_put_text_string(ctx, obj, key, buf);
}

static void stamp_new(fz_context *ctx, pdf_annot *an)
{
    pdf_obj *o = pdf_annot_obj(ctx, an);
    unsigned char r[8];
    char nm[24];
    int i;
    fz_memrnd(ctx, r, sizeof r);
    nm[0] = 'm'; nm[1] = 'k';
    for (i = 0; i < 8; i++) snprintf(nm + 2 + 2 * i, 3, "%02x", r[i]);
    pdf_dict_put_text_string(ctx, o, PDF_NAME(NM), nm);
    if (g_author[0]) pdf_dict_put_text_string(ctx, o, PDF_NAME(T), g_author);
    put_date(ctx, o, PDF_NAME(CreationDate));
    put_date(ctx, o, PDF_NAME(M));
}

static pdf_annot *find_by_id(fz_context *ctx, pdf_page *pg, int id)
{
    pdf_annot *a;
    for (a = pdf_first_annot(ctx, pg); a; a = pdf_next_annot(ctx, a))
        if (pdf_to_num(ctx, pdf_annot_obj(ctx, a)) == id) return a;
    return NULL;
}

static int has_annots(mk_session *s, int page)
{
    pdf_obj *o;
    int n = 0;
    fz_try(s->ctx) { o = pdf_dict_get(s->ctx, pdf_lookup_page_obj(s->ctx, s->pdf, page), PDF_NAME(Annots)); n = pdf_array_len(s->ctx, o); }
    fz_catch(s->ctx) n = 0;
    return n > 0;
}

static mk_status check_page(mk_session *s, int page)
{
    if (!s) return MK_E_ARG;
    if (page < 0 || page >= mk_page_count(s)) return mk_fail(s, MK_E_ARG, "PAGE_RANGE", "page %d is outside 1..%d", page + 1, mk_page_count(s));
    return MK_OK;
}

/* ---------------------------------------------------------------- text box appearance (5.8 "Korean in text boxes") */

typedef struct { int ucs, gid; fz_font *font; float adv; } mkchar;

/* MuPDF writes a /ToUnicode map for EVERY glyph of the font (about 50 KB packed for a Korean font) and embeds the font whole. Replace the map
 * with one of the glyphs this appearance draws, and the font file with a subset of those glyphs, so that text stays extractable and the box adds
 * a few KB to the file. The device names the fonts of one appearance F0, F1 ... in the order of their first use. */
static int cmp_pair(const void *a, const void *b) { return ((const int *)a)[0] - ((const int *)b)[0]; }

static void trim_tounicode(fz_context *ctx, pdf_document *doc, pdf_obj *res, const mkchar *ch, int n)
{
    fz_font *seen[8];
    int ns = 0, i, k;
    pdf_obj *fonts = pdf_dict_get(ctx, res, PDF_NAME(Font));
    for (i = 0; i < n; i++) {
        if (ch[i].gid <= 0) continue;
        for (k = 0; k < ns && seen[k] != ch[i].font; k++) { }
        if (k == ns && ns < 8) seen[ns++] = ch[i].font;
    }
    for (k = 0; k < ns; k++) {
        char key[8];
        pdf_obj *f;
        int (*pr)[2] = NULL, np = 0, m;
        fz_buffer *b = NULL;
        pdf_obj *stm = NULL;
        fz_var(pr); fz_var(b); fz_var(stm);
        snprintf(key, sizeof key, "F%d", k);
        f = pdf_dict_gets(ctx, fonts, key);
        if (!pdf_name_eq(ctx, pdf_dict_get(ctx, f, PDF_NAME(Subtype)), PDF_NAME(Type0))) continue;     /* a substitute font: not ours to touch */
        fz_try(ctx) {
            pr = (int (*)[2])fz_malloc(ctx, (size_t)n * sizeof *pr + sizeof *pr);
            for (i = 0; i < n; i++) if (ch[i].gid > 0 && ch[i].font == seen[k]) { pr[np][0] = ch[i].gid; pr[np][1] = ch[i].ucs; np++; }
            qsort(pr, (size_t)np, sizeof *pr, cmp_pair);
            b = fz_new_buffer(ctx, 512);
            fz_append_string(ctx, b, "/CIDInit /ProcSet findresource begin\n12 dict begin\nbegincmap\n/CIDSystemInfo <</Registry(Adobe)/Ordering(UCS)/Supplement 0>> def\n"
                                     "/CMapName /Adobe-Identity-UCS def\n/CMapType 2 def\n1 begincodespacerange\n<0000> <FFFF>\nendcodespacerange\n");
            for (i = 0, m = 0; i < np; i++) {
                int u = pr[i][1];
                if (i > 0 && pr[i][0] == pr[i - 1][0]) continue;                                  /* one glyph, one meaning: the first */
                if (m % 100 == 0) fz_append_printf(ctx, b, "%sbeginbfchar\n", m ? "endbfchar\n" : "");
                if (u > 0xFFFF) fz_append_printf(ctx, b, "<%04x> <%04x%04x>\n", pr[i][0], 0xD800 + ((u - 0x10000) >> 10), 0xDC00 + ((u - 0x10000) & 0x3FF));
                else fz_append_printf(ctx, b, "<%04x> <%04x>\n", pr[i][0], u);
                m++;
            }
            fz_append_string(ctx, b, m ? "endbfchar\nendcmap\nCMapName currentdict /CMap defineresource pop\nend\nend\n" : "endcmap\nCMapName currentdict /CMap defineresource pop\nend\nend\n");
            stm = pdf_add_stream(ctx, doc, b, NULL, 0);
            pdf_dict_put(ctx, f, PDF_NAME(ToUnicode), stm);
            if (!g_mk_test_hooks.full_fonts) {
                int *gl = (int *)fz_malloc(ctx, ((size_t)np + 1) * sizeof *gl);
                for (i = 0; i < np; i++) gl[i] = pr[i][0];
                fz_try(ctx) mk_subset_added_font(ctx, doc, f, gl, np);
                fz_always(ctx) fz_free(ctx, gl);
                fz_catch(ctx) fz_rethrow(ctx);
            }
        }
        fz_always(ctx) { pdf_drop_obj(ctx, stm); fz_drop_buffer(ctx, b); fz_free(ctx, pr); }
        fz_catch(ctx) fz_rethrow(ctx);
    }
}

/* Lays out `text` in a box of `box` (page space) with `font`, draws it through the PDF device into the appearance of `an`, and grows
 * the box downwards when the text is taller than it. Returns the box actually used in `box`. The font is embedded by the device
 * (the font is whole when the device has made it, and a subset when this function returns). */
static void freetext_appearance(fz_context *ctx, pdf_annot *an, fz_font *font, const char *text, float size, const float rgb[3], fz_rect *box)
{
    const float pad = 2.0f;
    mkchar *ch = NULL;
    int *line_end = NULL;
    int n = 0, nl = 0, i, rot, j, first;
    float asc, desc, lead, maxw, x, w, h, need;
    fz_text *t = NULL;
    fz_device *dev = NULL;
    pdf_obj *res = NULL;
    fz_buffer *contents = NULL;
    const char *p;
    fz_var(ch); fz_var(line_end); fz_var(t); fz_var(dev); fz_var(res); fz_var(contents);

    fz_try(ctx) {
        asc = fz_font_ascender(ctx, font);
        desc = fz_font_descender(ctx, font);
        if (asc < 0.7f || asc > 1.3f) asc = 0.95f;
        if (desc > -0.1f || desc < -0.6f) desc = -0.25f;
        lead = size * (asc - desc);
        if (lead < size * 1.15f) lead = size * 1.15f;
        maxw = (box->x1 - box->x0) - 2 * pad;
        if (maxw < size) maxw = size;

        ch = (mkchar *)fz_malloc(ctx, (strlen(text) + 1) * sizeof *ch);
        for (p = text; *p;) {
            uint32_t u = mk_utf8_next(&p);
            mkchar *c = &ch[n];
            fz_font *f = font;
            if (u == '\r') continue;
            if (u == '\t') u = ' ';
            c->ucs = (int)u;
            c->font = font;
            c->gid = 0;
            c->adv = 0;
            if (u != '\n') {
                c->gid = fz_encode_character_with_fallback(ctx, font, (int)u, 0, 0, &f);
                if (c->gid > 0 && f) { c->font = f; c->adv = fz_advance_glyph(ctx, f, c->gid, 0) * size; }
                else { c->gid = 0; c->adv = size * 0.5f; }
            }
            n++;
        }

        /* Greedy wrap: at spaces, else inside the word when it is wider than the line. */
        line_end = (int *)fz_malloc(ctx, (size_t)(n + 2) * sizeof *line_end);
        for (i = 0; i <= n;) {
            int brk = -1, end = n, next = n + 1;
            x = 0;
            for (j = i; j < n; j++) {
                if (ch[j].ucs == '\n') { end = j; next = j + 1; break; }
                if (x + ch[j].adv > maxw && j > i) {
                    if (brk > i) { end = brk; next = brk; } else { end = j; next = j; }
                    break;
                }
                x += ch[j].adv;
                if (ch[j].ucs == ' ') brk = j + 1;
            }
            line_end[nl++] = end;
            if (next > n) break;
            i = next;
        }
        need = 2 * pad + (float)(nl - 1) * lead + (asc - desc) * size;
        if (box->y1 - box->y0 < need) box->y1 = box->y0 + need;
        w = box->x1 - box->x0;
        h = box->y1 - box->y0;

        t = fz_new_text(ctx);
        first = 0;
        for (i = 0; i < nl; i++) {
            float y = pad + asc * size + (float)i * lead;
            x = pad;
            for (j = first; j < line_end[i]; j++) {
                if (ch[j].gid <= 0) { x += ch[j].adv; continue; }
                fz_show_glyph(ctx, t, ch[j].font, fz_make_matrix(size, 0, 0, -size, x, y), ch[j].gid, ch[j].ucs, 0, 0, FZ_BIDI_LTR, FZ_LANG_UNSET);
                x += ch[j].adv;
            }
            first = line_end[i];
            if (first < n && ch[first].ucs == '\n') first++;
        }

        res = pdf_new_dict(ctx, pdf_annot_page(ctx, an)->doc, 2);
        contents = fz_new_buffer(ctx, 256);
        dev = pdf_new_pdf_device(ctx, pdf_annot_page(ctx, an)->doc, fz_make_matrix(1, 0, 0, -1, 0, h), res, contents);
        fz_fill_text(ctx, dev, t, fz_identity, fz_device_rgb(ctx), rgb, 1.0f, fz_default_color_params);
        fz_close_device(ctx, dev);
        fz_drop_device(ctx, dev);
        dev = NULL;
        trim_tounicode(ctx, pdf_annot_page(ctx, an)->doc, res, ch, n);

        /* The box in the file is where the page shows it; the appearance carries the page rotation so that the text stays upright. */
        pdf_set_annot_rect(ctx, an, *box);
        pdf_dict_del(ctx, pdf_annot_obj(ctx, an), PDF_NAME(CL));              /* a callout line that setting the rect leaves behind; this box has none */
        rot = pdf_dict_get_inheritable_int(ctx, pdf_annot_page(ctx, an)->obj, PDF_NAME(Rotate)) % 360;
        if (rot < 0) rot += 360;
        pdf_set_annot_appearance(ctx, an, "N", NULL, fz_rotate((float)rot), fz_make_rect(0, 0, w, h), res, contents);
        forget_resources(ctx, pdf_annot_page(ctx, an)->doc);                   /* the cached font object is a subset now: no other add may take it */
    }
    fz_always(ctx) {
        fz_drop_device(ctx, dev);
        fz_drop_text(ctx, t);
        pdf_drop_obj(ctx, res);
        fz_drop_buffer(ctx, contents);
        fz_free(ctx, ch);
        fz_free(ctx, line_end);
    }
    fz_catch(ctx) fz_rethrow(ctx);
}

#define MK_DEFAULT_FAMILY "\xeb\xa7\x91\xec\x9d\x80 \xea\xb3\xa0\xeb\x94\x95"      /* 맑은 고딕 */

/* A font that can be embedded, by family name. The default family (and any name the loader cannot find) is the Korean system face. */
static fz_font *embeddable_font(mk_session *s, const char *family, mk_status *st)
{
    fz_context *ctx = s->ctx;
    fz_font *f = NULL;
    int named = family && family[0];
    fz_var(f);
    fz_try(ctx) {
        if (named) f = fz_load_system_font(ctx, family, 0, 0, 0);
        if (!f) f = fz_load_system_font(ctx, MK_DEFAULT_FAMILY, 0, 0, 0);
        if (!f) f = fz_load_system_cjk_font(ctx, MK_DEFAULT_FAMILY, FZ_ADOBE_KOREA, 0);
    }
    fz_catch(ctx) f = NULL;
    *st = MK_OK;
    if (!f) { *st = mk_fail(s, MK_E_UNSUPPORTED, "FONT_LOADER_UNAVAILABLE", "System fonts could not be loaded. Operation stopped."); return NULL; }
    if (!pdf_font_writing_supported(ctx, f)) {              /* B8: fsType forbids embedding, or no outline to embed */
        fz_drop_font(ctx, f);
        *st = mk_fail(s, MK_E_UNSUPPORTED, "FONT_NOT_EMBEDDABLE", "The font '%s' does not allow embedding in a document. Choose another font.", named ? family : MK_DEFAULT_FAMILY);
        return NULL;
    }
    return f;
}

/* ---------------------------------------------------------------- add */

typedef struct {
    int page, type, id;
    const mk_quad *quads; int nquads;
    mk_rect r; float x, y, width, size, opacity;
    const float *rgb;
    const char *text, *family;
    fz_font *font; fz_image *image;               /* resolved before the operation, dropped by the caller */
    char name[24];
} addarg;

static void op_add(fz_context *ctx, mk_session *s, void *p)
{
    addarg *a = (addarg *)p;
    pdf_page *pg = NULL;
    pdf_annot *an = NULL;
    fz_quad *q = NULL;
    fz_rect box = fz_make_rect(a->r.x0, a->r.y0, a->r.x1, a->r.y1);
    float size = a->size > 0 ? a->size : 12.0f;
    static const float black[3] = { 0, 0, 0 };
    int i;
    fz_var(pg); fz_var(an); fz_var(q);
    fz_try(ctx) {
        pg = pdf_load_page(ctx, s->pdf, a->page);
        if (a->font || a->image) forget_resources(ctx, s->pdf);
        an = pdf_create_annot(ctx, pg, (enum pdf_annot_type)a->type);
        switch (a->type) {
        case PDF_ANNOT_HIGHLIGHT: case PDF_ANNOT_UNDERLINE: case PDF_ANNOT_STRIKE_OUT:
            q = (fz_quad *)fz_malloc(ctx, (size_t)a->nquads * sizeof *q);
            for (i = 0; i < a->nquads; i++) memcpy(&q[i], &a->quads[i], sizeof q[i]);
            if (a->rgb) pdf_set_annot_color(ctx, an, 3, a->rgb);
            if (a->opacity > 0 && a->opacity < 1) pdf_set_annot_opacity(ctx, an, a->opacity);
            pdf_set_annot_quad_points(ctx, an, a->nquads, q);
            if (a->text && a->text[0]) pdf_set_annot_contents(ctx, an, a->text);
            break;
        case PDF_ANNOT_TEXT: {
            /* C21: a Text annotation is flagged NoRotate, and MuPDF anchors such an icon at the PDF-space corner (x0, y1) of /Rect, whatever the page's
             * /Rotate. pdf_set_annot_rect turns a displayed rectangle into PDF space as a whole, so on a rotated page the corner that MuPDF anchors is not
             * the displayed top-left (a click at (400, 100) on /Rotate 90 gave an icon at (418.3, 100.3)). The displayed click point is mapped to PDF
             * space instead and becomes the anchor corner of an 18 x 18 /Rect. */
            fz_matrix ctm;
            fz_point pt;
            pdf_page_transform(ctx, pg, NULL, &ctm);
            pt = fz_transform_point_xy(a->x, a->y, fz_invert_matrix(ctm));
            pdf_dict_put_rect(ctx, pdf_annot_obj(ctx, an), PDF_NAME(Rect), fz_make_rect(pt.x, pt.y - 18, pt.x + 18, pt.y));
            pdf_set_annot_popup(ctx, an, fz_make_rect(a->x + 24, a->y, a->x + 24 + 200, a->y + 100));
            pdf_set_annot_contents(ctx, an, a->text ? a->text : "");
            break;
        }
        case PDF_ANNOT_SQUARE:
            pdf_set_annot_rect(ctx, an, box);
            pdf_set_annot_border_width(ctx, an, a->width > 0 ? a->width : 1.0f);
            if (a->rgb) pdf_set_annot_color(ctx, an, 3, a->rgb);
            break;
        case PDF_ANNOT_STAMP:
            pdf_set_annot_rect(ctx, an, box);
            pdf_set_annot_stamp_image(ctx, an, a->image);
            break;
        case PDF_ANNOT_FREE_TEXT:
            pdf_set_annot_contents(ctx, an, a->text);
            pdf_set_annot_default_appearance(ctx, an, "Helv", size, 3, a->rgb ? a->rgb : black);
            pdf_dict_put_text_string(ctx, pdf_annot_obj(ctx, an), PDF_NAME(Lang), "ko");
            put_family(ctx, pdf_annot_obj(ctx, an), a->family && a->family[0] ? a->family : MK_DEFAULT_FAMILY);
            freetext_appearance(ctx, an, a->font, a->text, size, a->rgb ? a->rgb : black, &box);
            break;
        default: fz_throw(ctx, FZ_ERROR_ARGUMENT, "unsupported annotation type");
        }
        stamp_new(ctx, an);
        if (a->type != PDF_ANNOT_FREE_TEXT) pdf_update_annot(ctx, an);       /* MuPDF's own appearance, inside this operation */
        a->id = pdf_to_num(ctx, pdf_annot_obj(ctx, an));
        snprintf(a->name, sizeof a->name, "%s", pdf_annot_name(ctx, an));
        mk_mark_changed(s, a->page);
    }
    fz_always(ctx) {
        fz_free(ctx, q);
        pdf_drop_annot(ctx, an);
        fz_drop_page(ctx, (fz_page *)pg);
    }
    fz_catch(ctx) fz_rethrow(ctx);
}

static mk_status do_add(mk_session *s, addarg *a, const char *title, int *id)
{
    mk_status st = mk_run_op(s, title, op_add, a);
    if (st == MK_OK && id) *id = a->id;
    return st;
}

mk_status mk_annot_add_markup(mk_session *s, int page, int kind, const mk_quad *q, int n, const float rgb[3], float opacity, const char *note, int *id)
{
    addarg a;
    mk_status st = check_page(s, page);
    if (st != MK_OK) return st;
    if (!q || n < 1 || n > 4096 || kind < MK_ANNOT_HIGHLIGHT || kind > MK_ANNOT_STRIKEOUT)
        return mk_fail(s, MK_E_ARG, "USAGE", "a highlight, underline or strike-out needs a kind and at least one quad");
    memset(&a, 0, sizeof a);
    a.page = page; a.quads = q; a.nquads = n; a.rgb = rgb; a.opacity = opacity; a.text = note;
    a.type = kind == MK_ANNOT_HIGHLIGHT ? PDF_ANNOT_HIGHLIGHT : kind == MK_ANNOT_UNDERLINE ? PDF_ANNOT_UNDERLINE : PDF_ANNOT_STRIKE_OUT;
    return do_add(s, &a, "annot.add.markup", id);
}

mk_status mk_annot_add_note(mk_session *s, int page, float x, float y, const char *text, int *id)
{
    addarg a;
    mk_status st = check_page(s, page);
    if (st != MK_OK) return st;
    memset(&a, 0, sizeof a);
    a.page = page; a.type = PDF_ANNOT_TEXT; a.x = x; a.y = y; a.text = text ? text : "";
    return do_add(s, &a, "annot.add.note", id);
}

mk_status mk_annot_add_rect(mk_session *s, int page, mk_rect r, const float rgb[3], float width, int *id)
{
    addarg a;
    mk_status st = check_page(s, page);
    if (st != MK_OK) return st;
    if (r.x1 <= r.x0 || r.y1 <= r.y0) return mk_fail(s, MK_E_ARG, "USAGE", "the rectangle is empty");
    memset(&a, 0, sizeof a);
    a.page = page; a.type = PDF_ANNOT_SQUARE; a.r = r; a.rgb = rgb; a.width = width;
    return do_add(s, &a, "annot.add.rect", id);
}

mk_status mk_annot_add_freetext(mk_session *s, int page, mk_rect r, const char *text, const char *font_family, float size, const float rgb[3], int *id)
{
    addarg a;
    mk_status st = check_page(s, page);
    if (st != MK_OK) return st;
    if (r.x1 <= r.x0 || r.y1 <= r.y0 || !text || !text[0]) return mk_fail(s, MK_E_ARG, "USAGE", "a text box needs a non-empty rectangle and some text");
    memset(&a, 0, sizeof a);
    a.page = page; a.type = PDF_ANNOT_FREE_TEXT; a.r = r; a.text = text; a.family = font_family; a.size = size; a.rgb = rgb;
    a.font = embeddable_font(s, font_family, &st);
    if (!a.font) return st;
    st = do_add(s, &a, "annot.add.text", id);
    fz_drop_font(s->ctx, a.font);
    return st;
}

mk_status mk_annot_add_image(mk_session *s, int page, mk_rect r, const char *image_path, int *id)
{
    addarg a;
    fz_image *img = NULL;
    mk_status st = check_page(s, page);
    if (st != MK_OK) return st;
    if (!image_path || !image_path[0]) return mk_fail(s, MK_E_ARG, "USAGE", "an image stamp needs an image file");
    fz_try(s->ctx) img = fz_new_image_from_file(s->ctx, image_path);
    fz_catch(s->ctx) return mk_fail_fz(s, s->ctx, MK_E_FORMAT, "IMAGE_UNREADABLE", "The picture could not be read (PNG or JPEG expected)");
    if (r.x1 <= r.x0 && r.y1 <= r.y0) { r.x1 = r.x0 + 144; r.y1 = r.y0 + 144.0f * (float)img->h / (float)img->w; }          /* nothing given: 2 in wide */
    else if (r.y1 <= r.y0) r.y1 = r.y0 + (r.x1 - r.x0) * (float)img->h / (float)img->w;                                 /* width only: keep the aspect */
    memset(&a, 0, sizeof a);
    a.page = page; a.type = PDF_ANNOT_STAMP; a.r = r; a.image = img;
    st = do_add(s, &a, "annot.add.image", id);
    fz_drop_image(s->ctx, img);
    return st;
}

/* ---------------------------------------------------------------- set, delete */

typedef struct { int page, id; const char *key, *value; float rgb[3]; fz_rect rect; int what; } setarg;

static int parse_floats(const char *s, float *out, int n)
{
    char *end;
    int i;
    if (s && *s == '#' && strlen(s) == 7) {                 /* #rrggbb */
        unsigned v = (unsigned)strtoul(s + 1, &end, 16);
        if (*end || n != 3) return -1;
        out[0] = (float)((v >> 16) & 255) / 255.0f; out[1] = (float)((v >> 8) & 255) / 255.0f; out[2] = (float)(v & 255) / 255.0f;
        return 0;
    }
    for (i = 0; i < n; i++) {
        if (!s) return -1;
        out[i] = (float)strtod(s, &end);
        if (end == s) return -1;
        s = *end == ',' ? end + 1 : end;
        if (i < n - 1 && !*s) return -1;
    }
    return 0;
}

/* The family and size of a text box this program made are in the file; for another producer's box the default family and /DA's size. */
static void rebuild_freetext(mk_session *s, fz_context *ctx, pdf_annot *an, const float *rgb_or_null, const fz_rect *rect_or_null)
{
    const char *fam = get_family(ctx, pdf_annot_obj(ctx, an));
    const char *dafont;
    float size = 12, rgb[4] = { 0, 0, 0, 0 };
    int n = 3;
    fz_rect box = rect_or_null ? *rect_or_null : pdf_bound_annot(ctx, an);
    mk_status st;
    fz_font *font;
    if (pdf_annot_has_default_appearance(ctx, an)) pdf_annot_default_appearance(ctx, an, &dafont, &size, &n, rgb);
    if (n != 3) { rgb[0] = rgb[1] = rgb[2] = 0; }
    if (rgb_or_null) { rgb[0] = rgb_or_null[0]; rgb[1] = rgb_or_null[1]; rgb[2] = rgb_or_null[2]; }
    if (size <= 0) size = 12;
    font = embeddable_font(s, fam, &st);
    if (!font) fz_throw(ctx, FZ_ERROR_ARGUMENT, "no embeddable font");
    fz_try(ctx) {
        forget_resources(ctx, s->pdf);
        pdf_set_annot_default_appearance(ctx, an, "Helv", size, 3, rgb);
        freetext_appearance(ctx, an, font, pdf_annot_contents(ctx, an), size, rgb, &box);
    }
    fz_always(ctx) fz_drop_font(ctx, font);
    fz_catch(ctx) fz_rethrow(ctx);
}

/* 1.1: the words of a comment are in the file more than once: as rich text (/RC, which other programs show in place of /Contents), in the window of the comment (older programs wrote the
 * words and the name there too), and under a line that shows its words as a caption, in its picture. A new text left the old one in all of them. */
static void forget_in_window(fz_context *ctx, pdf_obj *o, pdf_obj *key)
{
    pdf_obj *pop = pdf_dict_get(ctx, o, PDF_NAME(Popup));
    if (pdf_is_dict(ctx, pop) && pdf_dict_get(ctx, pop, key)) pdf_dict_del(ctx, pop, key);                /* only then: every object that is touched goes into the undo record */
}

static void forget_old_words(fz_context *ctx, pdf_annot *an, pdf_obj *o)
{
    pdf_dict_del(ctx, o, PDF_NAME(RC));
    forget_in_window(ctx, o, PDF_NAME(Contents));
    forget_in_window(ctx, o, PDF_NAME(RC));
    if (pdf_annot_type(ctx, an) == PDF_ANNOT_LINE && pdf_dict_get_bool(ctx, o, PDF_NAME(Cap))) { pdf_annot_request_resynthesis(ctx, an); pdf_update_annot(ctx, an); }
}

static void op_set(fz_context *ctx, mk_session *s, void *p)
{
    setarg *a = (setarg *)p;
    pdf_page *pg = NULL;
    pdf_annot *an = NULL;
    pdf_obj *o;
    int ftext;
    fz_var(pg);
    fz_try(ctx) {
        pg = pdf_load_page(ctx, s->pdf, a->page);
        an = find_by_id(ctx, pg, a->id);
        if (!an) fz_throw(ctx, FZ_ERROR_ARGUMENT, "annotation not found");
        o = pdf_annot_obj(ctx, an);
        ftext = pdf_annot_type(ctx, an) == PDF_ANNOT_FREE_TEXT;
        switch (a->what) {
        case 1:                                              /* contents: a text box is laid out again, others keep their appearance */
            pdf_dict_put_text_string(ctx, o, PDF_NAME(Contents), a->value);
            forget_old_words(ctx, an, o);
            if (ftext) rebuild_freetext(s, ctx, an, NULL, NULL);
            break;
        case 2:
            pdf_dict_put_text_string(ctx, o, PDF_NAME(T), a->value);
            forget_in_window(ctx, o, PDF_NAME(T));
            break;
        case 3:
            if (ftext) rebuild_freetext(s, ctx, an, a->rgb, NULL);
            else { pdf_set_annot_color(ctx, an, 3, a->rgb); pdf_update_annot(ctx, an); }
            break;
        case 4:
            pdf_set_annot_opacity(ctx, an, a->rgb[0]);
            if (!ftext) pdf_update_annot(ctx, an);
            break;
        case 5:
            if (ftext) rebuild_freetext(s, ctx, an, NULL, &a->rect);
            else { pdf_set_annot_rect(ctx, an, a->rect); pdf_update_annot(ctx, an); }
            break;
        default: fz_throw(ctx, FZ_ERROR_ARGUMENT, "unknown key");
        }
        put_date(ctx, o, PDF_NAME(M));
        mk_mark_changed(s, a->page);
    }
    fz_always(ctx) fz_drop_page(ctx, (fz_page *)pg);          /* `an` belongs to the page: find_by_id gives no reference to drop (1.0.1: dropping it freed it twice) */
    fz_catch(ctx) fz_rethrow(ctx);
}

mk_status mk_annot_set(mk_session *s, int page, int id, const char *key, const char *value)
{
    setarg a;
    mk_status st = check_page(s, page);
    float v[4];
    if (st != MK_OK) return st;
    if (!key || !value) return mk_fail(s, MK_E_ARG, "USAGE", "key and value are required");
    memset(&a, 0, sizeof a);
    a.page = page; a.id = id; a.key = key; a.value = value;
    if (strcmp(key, "contents") == 0) a.what = 1;
    else if (strcmp(key, "author") == 0) a.what = 2;
    else if (strcmp(key, "color") == 0) a.what = 3;
    else if (strcmp(key, "opacity") == 0) a.what = 4;
    else if (strcmp(key, "rect") == 0) a.what = 5;
    else return mk_fail(s, MK_E_ARG, "USAGE", "unknown annotation property '%s' (contents, author, color, opacity, rect)", key);
    if (a.what == 3 && parse_floats(value, a.rgb, 3) != 0) return mk_fail(s, MK_E_ARG, "USAGE", "color is r,g,b (0..1) or #rrggbb");
    if (a.what == 4) { if (parse_floats(value, a.rgb, 1) != 0 || a.rgb[0] < 0 || a.rgb[0] > 1) return mk_fail(s, MK_E_ARG, "USAGE", "opacity is a number from 0 to 1"); }
    if (a.what == 5) {
        if (parse_floats(value, v, 4) != 0 || v[2] <= v[0] || v[3] <= v[1]) return mk_fail(s, MK_E_ARG, "USAGE", "rect is x0,y0,x1,y1 with x1 > x0 and y1 > y0");
        a.rect = fz_make_rect(v[0], v[1], v[2], v[3]);
    }
    st = mk_run_op(s, "annot.set", op_set, &a);
    if (st != MK_OK && strstr(mk_last_error(s), "annotation not found")) return mk_fail(s, MK_E_ARG, "ANNOT_NOT_FOUND", "no annotation %d on page %d", id, page + 1);
    return st;
}

static void op_delete(fz_context *ctx, mk_session *s, void *p)
{
    setarg *a = (setarg *)p;
    pdf_page *pg = NULL;
    pdf_annot *an;
    fz_var(pg);
    fz_try(ctx) {
        pg = pdf_load_page(ctx, s->pdf, a->page);
        an = find_by_id(ctx, pg, a->id);
        if (!an) fz_throw(ctx, FZ_ERROR_ARGUMENT, "annotation not found");
        pdf_delete_annot(ctx, pg, an);                         /* also the popup (B11) */
        mk_mark_changed(s, a->page);
    }
    fz_always(ctx) fz_drop_page(ctx, (fz_page *)pg);
    fz_catch(ctx) fz_rethrow(ctx);
}

mk_status mk_annot_delete(mk_session *s, int page, int id)
{
    setarg a;
    mk_status st = check_page(s, page);
    if (st != MK_OK) return st;
    memset(&a, 0, sizeof a);
    a.page = page; a.id = id;
    st = mk_run_op(s, "annot.delete", op_delete, &a);
    if (st != MK_OK && strstr(mk_last_error(s), "annotation not found")) return mk_fail(s, MK_E_ARG, "ANNOT_NOT_FOUND", "no annotation %d on page %d", id, page + 1);
    return st;
}

/* ---------------------------------------------------------------- list and export */

typedef struct {
    int page, id, nq, has_color, has_ap;
    char type[24], *name, *author, *date, *contents, *text, *font;
    fz_rect rect; fz_quad *q; float color[3], opacity;
    int unread;                                              /* 1.0.3: the text of the page could not be read: `text` is not known */
} arow;

static void rows_free(arow *r, int n)
{
    int i;
    for (i = 0; i < n; i++) { free(r[i].name); free(r[i].author); free(r[i].date); free(r[i].contents); free(r[i].text); free(r[i].font); free(r[i].q); }
    free(r);
}

/* The text of the page under the quads of a markup annotation, taken from the text index (5.8: "the highlighted text"). Invisible text counts: on an OCR'd
 * scan it is the only text there is, and it is what a selection would pick up. */
static char *text_under(const mk_textpage *t, const fz_quad *q, int nq)
{
    size_t cap = 256, len = 0;
    char *out = (char *)malloc(cap), u[8];
    int i, k, last_row = -1, take;
    if (!out) return NULL;
    for (i = 0; i < t->n; i++) {
        const mk_char *c = &t->ch[i];
        fz_point m = fz_make_point((c->quad.ulx + c->quad.urx + c->quad.llx + c->quad.lrx) / 4, (c->quad.uly + c->quad.ury + c->quad.lly + c->quad.lry) / 4);
        int n;
        for (take = 0, k = 0; k < nq && !take; k++) take = fz_is_point_inside_quad(m, q[k]);
        if (!take) continue;
        n = mk_utf8_put(u, c->cp);
        if (len + 10 >= cap) { char *g = (char *)realloc(out, cap *= 2); if (!g) { free(out); return NULL; } out = g; }
        if (last_row >= 0 && c->row != last_row && len && out[len - 1] != ' ') out[len++] = ' ';
        memcpy(out + len, u, (size_t)n); len += (size_t)n;
        last_row = c->row;
    }
    while (len && out[len - 1] == ' ') len--;
    out[len] = '\0';
    return out;
}

static char *pdf_date_text(fz_context *ctx, pdf_obj *o)
{
    const char *d = pdf_dict_get_text_string(ctx, o, PDF_NAME(M));
    char b[24];
    if (!d || !d[0]) d = pdf_dict_get_text_string(ctx, o, PDF_NAME(CreationDate));
    if (!d || strncmp(d, "D:", 2) != 0 || strlen(d) < 14) return dup_str("");
    snprintf(b, sizeof b, "%.4s-%.2s-%.2s %.2s:%.2s:%.2s", d + 2, d + 6, d + 8, d + 10, d + 12, strlen(d) >= 16 ? d + 14 : "00");
    return dup_str(b);
}

/* One page of annotation rows (links, popups and form fields are not annotations to a person). */
static mk_status collect_page(mk_session *s, int page, arow **rows, int *n, int *cap)
{
    fz_context *ctx = s->ctx;
    pdf_page *pg = NULL;
    mk_textpage *tp = NULL;
    mk_status st = MK_OK;
    pdf_annot *an;
    int unread = 0;
    fz_var(pg);
    fz_try(ctx) {
        pg = pdf_load_page(ctx, s->pdf, page);
        for (an = pdf_first_annot(ctx, pg); an; an = pdf_next_annot(ctx, an)) {
            pdf_obj *o = pdf_annot_obj(ctx, an);
            arow *r;
            int i, nc = 0;
            float col[4];
            if (*n == *cap) { arow *g = (arow *)realloc(*rows, (size_t)(*cap ? *cap * 2 : 32) * sizeof **rows); if (!g) fz_throw(ctx, FZ_ERROR_SYSTEM, "out of memory"); *rows = g; *cap = *cap ? *cap * 2 : 32; }
            r = &(*rows)[(*n)++];
            memset(r, 0, sizeof *r);
            r->page = page + 1; r->id = pdf_to_num(ctx, o);
            snprintf(r->type, sizeof r->type, "%s", pdf_string_from_annot_type(ctx, pdf_annot_type(ctx, an)));
            r->name = dup_str(pdf_annot_name(ctx, an));
            r->author = dup_str(pdf_annot_has_author(ctx, an) ? pdf_annot_author(ctx, an) : "");
            r->date = pdf_date_text(ctx, o);
            r->contents = dup_str(pdf_annot_contents(ctx, an));
            r->font = dup_str(get_family(ctx, o));
            r->rect = pdf_bound_annot(ctx, an);
            pdf_annot_color(ctx, an, &nc, col);
            if (nc == 3) { r->has_color = 1; memcpy(r->color, col, sizeof r->color); }
            r->opacity = pdf_annot_opacity(ctx, an);
            r->has_ap = pdf_annot_ap(ctx, an) != NULL;
            if (pdf_annot_has_quad_points(ctx, an) && (r->nq = pdf_annot_quad_point_count(ctx, an)) > 0) {
                r->q = (fz_quad *)malloc((size_t)r->nq * sizeof *r->q);
                if (!r->q) fz_throw(ctx, FZ_ERROR_SYSTEM, "out of memory");
                for (i = 0; i < r->nq; i++) r->q[i] = pdf_annot_quad_point(ctx, an, i);
                if (!tp && !unread && mk_text_page(s, page, MK_TEXT_DISPLAYED | MK_TEXT_NO_ALT, &tp) != MK_OK) { tp = NULL; unread = 1; }
                if (tp) r->text = text_under(tp, r->q, r->nq); else r->unread = 1;
            }
        }
    }
    fz_always(ctx) { mk_text_free(tp); fz_drop_page(ctx, (fz_page *)pg); }
    fz_catch(ctx) st = mk_fail_fz(s, ctx, MK_E_FORMAT, "DAMAGED", "annotations could not be read");
    return st;
}

static mk_status collect(mk_session *s, int page_or_minus1, arow **rows, int *n)
{
    int cap = 0, p, lo = 0, hi;
    mk_status st = MK_OK;
    *rows = NULL; *n = 0;
    if (!s) return MK_E_ARG;
    hi = mk_page_count(s) - 1;
    if (page_or_minus1 >= 0) { if ((st = check_page(s, page_or_minus1)) != MK_OK) return st; lo = hi = page_or_minus1; }
    for (p = lo; p <= hi && st == MK_OK; p++) if (has_annots(s, p)) st = collect_page(s, p, rows, n, &cap);
    if (st != MK_OK) { rows_free(*rows, *n); *rows = NULL; *n = 0; }
    return st;
}

mk_status mk_annot_list(mk_session *s, int page_or_minus1, mk_json_out *j)
{
    arow *rows;
    int n, i, k;
    mk_status st = collect(s, page_or_minus1, &rows, &n);
    if (st != MK_OK) return st;
    mk_json_begin_array(j);
    for (i = 0; i < n; i++) {
        const arow *r = &rows[i];
        mk_json_begin_object(j);
        mk_json_kint(j, "id", r->id); mk_json_kint(j, "page", r->page);
        mk_json_kstr(j, "type", r->type); mk_json_kstr(j, "name", r->name ? r->name : "");
        mk_json_kstr(j, "author", r->author ? r->author : ""); mk_json_kstr(j, "date", r->date ? r->date : "");
        mk_json_kstr(j, "contents", r->contents ? r->contents : "");
        mk_json_key(j, "rect"); mk_json_begin_array(j);
        mk_json_num(j, r->rect.x0); mk_json_num(j, r->rect.y0); mk_json_num(j, r->rect.x1); mk_json_num(j, r->rect.y1);
        mk_json_end_array(j);
        if (r->nq) {
            mk_json_key(j, "quads"); mk_json_begin_array(j);
            for (k = 0; k < r->nq; k++) {
                const float *f = (const float *)&r->q[k];
                int m;
                mk_json_begin_array(j);
                for (m = 0; m < 8; m++) mk_json_num(j, f[m]);
                mk_json_end_array(j);
            }
            mk_json_end_array(j);
            mk_json_kstr(j, "text", r->text ? r->text : "");
            if (r->unread) mk_json_kbool(j, "text_unread", 1);
        }
        if (r->has_color) { mk_json_key(j, "color"); mk_json_begin_array(j); mk_json_num(j, r->color[0]); mk_json_num(j, r->color[1]); mk_json_num(j, r->color[2]); mk_json_end_array(j); }
        mk_json_knum(j, "opacity", r->opacity);
        mk_json_kbool(j, "has_appearance", r->has_ap);
        if (r->font && r->font[0]) mk_json_kstr(j, "font", r->font);
        mk_json_end_object(j);
    }
    mk_json_end_array(j);
    rows_free(rows, n);
    return j->error ? mk_fail(s, MK_E_INTERNAL, "INTERNAL", "annotation list could not be written") : MK_OK;
}

typedef struct { char *p; size_t n, cap; int oom; } sbuf;

static void sput(sbuf *b, const char *s, size_t n)
{
    if (b->oom) return;
    if (b->n + n + 1 > b->cap) { size_t c = b->cap ? b->cap * 2 : 1024; char *g; while (c < b->n + n + 1) c *= 2; g = (char *)realloc(b->p, c); if (!g) { b->oom = 1; return; } b->p = g; b->cap = c; }
    memcpy(b->p + b->n, s, n); b->n += n; b->p[b->n] = '\0';
}
static void sputs(sbuf *b, const char *s) { sput(b, s, strlen(s)); }

/* One CSV field. A cell that starts with = + - @ is taken for a formula by a spreadsheet, and the contents come from other people's files: a
 * single quote in front keeps it text. */
static void csv_field(sbuf *b, const char *s, int last)
{
    int formula = s[0] == '=' || s[0] == '+' || s[0] == '-' || s[0] == '@' || s[0] == '\t' || s[0] == '\r';
    sputs(b, "\"");
    if (formula) sputs(b, "'");
    for (; *s; s++) { if (*s == '"') sputs(b, "\"\""); else sput(b, s, 1); }
    sputs(b, last ? "\"\r\n" : "\",");
}

static void md_cell(sbuf *b, const char *s)
{
    for (; *s; s++) { if (*s == '|') sputs(b, "\\|"); else if (*s == '\n' || *s == '\r') sputs(b, " "); else sput(b, s, 1); }
}

mk_status mk_annot_export(mk_session *s, const char *target, int format)
{
    arow *rows;
    int n, i;
    sbuf b = { 0 };
    mk_oserr e;
    mk_status st;
    if (!target || !target[0] || format < MK_EXPORT_CSV || format > MK_EXPORT_TXT) return mk_fail(s, MK_E_ARG, "USAGE", "export needs a target file and a format");
    if ((st = collect(s, -1, &rows, &n)) != MK_OK) return st;
    if (format == MK_EXPORT_CSV) {
        sputs(&b, "\xEF\xBB\xBF");                                     /* UTF-8 with a byte order mark: Excel then reads Hangul correctly */
        sputs(&b, "\"Page\",\"Type\",\"Author\",\"Date\",\"Comment\",\"Highlighted text\"\r\n");
    } else if (format == MK_EXPORT_MD) sputs(&b, "| Page | Type | Author | Date | Comment | Highlighted text |\n|---|---|---|---|---|---|\n");
    for (i = 0; i < n; i++) {
        const arow *r = &rows[i];
        char pg[16];
        snprintf(pg, sizeof pg, "%d", r->page);
        if (format == MK_EXPORT_CSV) {
            csv_field(&b, pg, 0); csv_field(&b, r->type, 0); csv_field(&b, r->author ? r->author : "", 0); csv_field(&b, r->date ? r->date : "", 0);
            csv_field(&b, r->contents ? r->contents : "", 0); csv_field(&b, r->text ? r->text : "", 1);
        } else if (format == MK_EXPORT_MD) {
            sputs(&b, "| "); sputs(&b, pg); sputs(&b, " | "); sputs(&b, r->type); sputs(&b, " | "); md_cell(&b, r->author ? r->author : "");
            sputs(&b, " | "); sputs(&b, r->date ? r->date : ""); sputs(&b, " | "); md_cell(&b, r->contents ? r->contents : "");
            sputs(&b, " | "); md_cell(&b, r->text ? r->text : ""); sputs(&b, " |\n");
        } else {
            sputs(&b, "Page "); sputs(&b, pg); sputs(&b, ", "); sputs(&b, r->type);
            if (r->author && r->author[0]) { sputs(&b, ", "); sputs(&b, r->author); }
            if (r->date && r->date[0]) { sputs(&b, ", "); sputs(&b, r->date); }
            sputs(&b, "\n");
            if (r->text && r->text[0]) { sputs(&b, "  Text: "); sputs(&b, r->text); sputs(&b, "\n"); }
            if (r->contents && r->contents[0]) { sputs(&b, "  Comment: "); sputs(&b, r->contents); sputs(&b, "\n"); }
        }
    }
    rows_free(rows, n);
    if (b.oom) { free(b.p); return mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory"); }
    memset(&e, 0, sizeof e);
    if (mk_os_write_file_atomic(target, b.p ? b.p : "", b.n, &e) != 0) {
        free(b.p);
        return mk_fail(s, MK_E_IO, e.cls == MK_OSE_ACCESS ? "TARGET_READONLY" : "WRITE_FAILED", "The comments file could not be written (%s).", mk_os_err_name(e.cls));
    }
    free(b.p);
    return MK_OK;
}

/* ---------------------------------------------------------------- find by name, name of an annotation */

mk_status mk_annot_find(mk_session *s, const char *name, int *page, int *id)
{
    arow *rows;
    int n, i;
    mk_status st;
    if (!name || !name[0] || !page || !id) return MK_E_ARG;
    if ((st = collect(s, -1, &rows, &n)) != MK_OK) return st;
    st = mk_fail(s, MK_E_ARG, "ANNOT_NOT_FOUND", "no annotation is named %s", name);
    for (i = 0; i < n; i++) if (rows[i].name && strcmp(rows[i].name, name) == 0) { *page = rows[i].page - 1; *id = rows[i].id; st = MK_OK; break; }
    rows_free(rows, n);
    return st;
}

mk_status mk_annot_name(mk_session *s, int page, int id, char *out, size_t cap)
{
    pdf_page *pg = NULL;
    mk_status st = check_page(s, page);
    if (st != MK_OK) return st;
    out[0] = '\0';
    fz_var(pg);
    fz_try(s->ctx) {
        pdf_annot *an;
        pg = pdf_load_page(s->ctx, s->pdf, page);
        an = find_by_id(s->ctx, pg, id);
        if (!an) fz_throw(s->ctx, FZ_ERROR_ARGUMENT, "annotation not found");
        snprintf(out, cap, "%s", pdf_annot_name(s->ctx, an));
    }
    fz_always(s->ctx) fz_drop_page(s->ctx, (fz_page *)pg);
    fz_catch(s->ctx) st = mk_fail(s, MK_E_ARG, "ANNOT_NOT_FOUND", "no annotation %d on page %d", id, page + 1);
    return st;
}

/* ---------------------------------------------------------------- WP-1.20: reading an Info field (the properties dialog) */

mk_status mk_get_metadata(mk_session *s, const char *key, char *out, size_t cap)
{
    char full[48];
    int n = -1;
    if (!s || !key || !out || cap < 2) return MK_E_ARG;
    out[0] = 0;
    if (strncmp(key, "info:", 5) == 0) snprintf(full, sizeof full, "%s", key); else snprintf(full, sizeof full, "info:%s", key);
    fz_try(s->ctx) {
        n = fz_lookup_metadata(s->ctx, s->doc, full, out, cap);
        if (n < 0 || !out[0]) { mk_xmp_get(s->ctx, s->pdf, full + 5, out, cap); n = 0; }      /* 1.0.3: a file may state it in its XMP packet only: what is not shown cannot be cleared */
    }
    fz_catch(s->ctx) n = -1;
    if (n < 0) out[0] = 0;
    return MK_OK;
}
