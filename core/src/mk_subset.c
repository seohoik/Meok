/* mk_subset.c: font subsetting scope (decision 0006, WP-1.12 follow-up; supersedes design 4.6 step 3).
 *
 * pdf_subset_fonts() (source/pdf/pdf-subset.c, examine_page) sees page content, Form XObjects reached through Do, and annotation and widget
 * appearances. It does not walk tiling patterns, ExtGState soft masks, Type 3 glyph procedures or the AcroForm /DR, and it cuts every embedded
 * font it saw down to the glyphs it saw: a glyph used only in one of those places is deleted from the font. So:
 *
 *  1. A font that Meok adds (a stamp, a text box) is subset by Meok when it is added: the glyph ids drawn are known, the font file object it
 *     just made is replaced by fz_subset_ttf_for_gids / fz_subset_cff_for_gids of the same buffer (glyph ids keep their numbers in a CID font).
 *     mk_subset_added_font().
 *  2. Whole-document subsetting of fonts Meok did not add (compress, a redaction save) runs only when mk_subset_guard() passes: no font file
 *     reachable from a pattern, a soft mask, a Type 3 font, an unseen annotation (Link, Popup) or the AcroForm /DR is also used where MuPDF looks.
 *     "Used" is read as "listed in a resource dictionary there", which includes more than MuPDF's analysis counts; the guard takes no shortcut and
 *     skips when in doubt (an unreadable structure counts as doubt).
 *  3. pdf_subset_fonts is never called with a page list. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_priv.h"

/* ---------------------------------------------------------------- 1. fonts Meok adds */

static int cmp_int(const void *a, const void *b) { int x = *(const int *)a, y = *(const int *)b; return (x > y) - (x < y); }

/* Six capital letters taken from the glyph set, as MuPDF's own subsetter does: the tag tells a reader the font is a subset. */
static void make_tag(const char *name, const int *g, int ng, char tag[7])
{
    fz_md5 m;
    unsigned char d[16];
    int i;
    fz_md5_init(&m);
    fz_md5_update(&m, (const unsigned char *)name, strlen(name));
    fz_md5_update(&m, (const unsigned char *)g, (size_t)ng * sizeof *g);
    fz_md5_final(&m, d);
    for (i = 0; i < 6; i++) tag[i] = (char)('A' + d[i] % 26);
    tag[6] = '\0';
}

static int has_tag(const char *n)
{
    int i;
    if (!n || strlen(n) < 7 || n[6] != '+') return 0;
    for (i = 0; i < 6; i++) if (n[i] < 'A' || n[i] > 'Z') return 0;
    return 1;
}

void mk_put_to_unicode(fz_context *ctx, pdf_document *doc, pdf_obj *font, fz_buffer *map)
{
    pdf_obj *old = pdf_dict_get(ctx, font, PDF_NAME(ToUnicode));
    if (pdf_is_stream(ctx, old)) pdf_update_stream(ctx, doc, old, map, 0);
    else pdf_dict_put_drop(ctx, font, PDF_NAME(ToUnicode), pdf_add_stream(ctx, doc, map, NULL, 0));
}

/* MuPDF writes the width of every glyph of the font, which is an object in memory for each of up to 30,000 numbers. These are the widths of the glyphs
 * g[0..n), in rising order, in their place. */
static void trim_widths(fz_context *ctx, pdf_document *doc, pdf_obj *dfont, const int *g, int n)
{
    pdf_obj *w = pdf_dict_get(ctx, dfont, PDF_NAME(W)), *nw = NULL, *run = NULL, **of = NULL;
    int i, k, len = pdf_array_len(ctx, w);
    fz_var(nw); fz_var(of);
    if (len == 0) return;
    fz_try(ctx) {
        of = (pdf_obj **)fz_calloc(ctx, (size_t)n + 1, sizeof *of);
        for (i = 0; i + 1 < len; ) {
            int first = pdf_array_get_int(ctx, w, i), last, lo = 0, hi = n;
            pdf_obj *second = pdf_array_get(ctx, w, i + 1);
            int list = pdf_is_array(ctx, second);
            if (!list && i + 2 >= len) break;
            last = list ? first + pdf_array_len(ctx, second) - 1 : pdf_to_int(ctx, second);
            while (lo < hi) { int mid = lo + (hi - lo) / 2; if (g[mid] < first) lo = mid + 1; else hi = mid; }
            for (k = lo; k < n && g[k] <= last; k++) of[k] = list ? pdf_array_get(ctx, second, g[k] - first) : pdf_array_get(ctx, w, i + 2);
            i += list ? 2 : 3;
        }
        nw = pdf_new_array(ctx, doc, 8);
        for (k = 0; k < n; k++) {
            if (!of[k]) continue;
            if (k == 0 || !of[k - 1] || g[k - 1] != g[k] - 1) { pdf_array_push_int(ctx, nw, g[k]); run = pdf_array_push_array(ctx, nw, 4); }
            pdf_array_push(ctx, run, of[k]);
        }
        if (pdf_is_indirect(ctx, w)) pdf_update_object(ctx, doc, pdf_to_num(ctx, w), nw);
        else pdf_dict_put(ctx, dfont, PDF_NAME(W), nw);
    }
    fz_always(ctx) { pdf_drop_obj(ctx, nw); fz_free(ctx, of); }
    fz_catch(ctx) fz_rethrow(ctx);
}

void mk_subset_added_font(fz_context *ctx, pdf_document *doc, pdf_obj *font, const int *gids_in, int n)
{
    pdf_obj *dfont, *desc, *ff = NULL, *sub;
    int ttf = 0, cff = 0, i, ng = 0, flags, symbolic;
    int *g = NULL;
    fz_buffer *buf = NULL, *nb = NULL, *z = NULL;
    unsigned char *zd = NULL;
    char tag[7], name[160];
    const char *base;
    fz_var(g); fz_var(buf); fz_var(nb); fz_var(z); fz_var(zd);

    if (!pdf_name_eq(ctx, pdf_dict_get(ctx, font, PDF_NAME(Subtype)), PDF_NAME(Type0))) return;       /* a substitute font has no file of ours */
    dfont = pdf_array_get(ctx, pdf_dict_get(ctx, font, PDF_NAME(DescendantFonts)), 0);
    desc = pdf_dict_get(ctx, dfont, PDF_NAME(FontDescriptor));
    sub = pdf_dict_get(ctx, dfont, PDF_NAME(Subtype));
    if (pdf_name_eq(ctx, sub, PDF_NAME(CIDFontType2))) { ff = pdf_dict_get(ctx, desc, PDF_NAME(FontFile2)); ttf = 1; }
    else if (pdf_name_eq(ctx, sub, PDF_NAME(CIDFontType0))) {
        pdf_obj *st;
        ff = pdf_dict_get(ctx, desc, PDF_NAME(FontFile3));
        st = pdf_dict_get(ctx, ff, PDF_NAME(Subtype));
        if (pdf_name_eq(ctx, st, PDF_NAME(OpenType))) ttf = 1;
        else if (pdf_name_eq(ctx, st, PDF_NAME(CIDFontType0C))) cff = 1;
    }
    if (!ff || !(ttf || cff)) return;
    flags = pdf_dict_get_int(ctx, desc, PDF_NAME(Flags));
    symbolic = (flags & 4) || !(flags & 32);

    fz_try(ctx) {
        g = (int *)fz_malloc(ctx, ((size_t)n + 1) * sizeof *g);
        g[ng++] = 0;                                                      /* .notdef */
        for (i = 0; i < n; i++) g[ng++] = gids_in[i];
        qsort(g, (size_t)ng, sizeof *g, cmp_int);
        for (i = 1, n = 1; i < ng; i++) if (g[i] != g[n - 1]) g[n++] = g[i];
        ng = n;
        buf = pdf_load_stream(ctx, ff);
        nb = ttf ? fz_subset_ttf_for_gids(ctx, buf, g, ng, symbolic, 1) : fz_subset_cff_for_gids(ctx, buf, g, ng, symbolic, 1);
        {                                                                 /* 1.1: packed at once. The subset keeps the numbers of the glyphs, so a table in it has an entry for every glyph
                                                                             of the font: 4 KB in the saved file, but 300 KB in memory for each edit, until the document is closed */
            size_t zlen = 0;
            zd = fz_new_deflated_data_from_buffer(ctx, &zlen, nb, FZ_DEFLATE_DEFAULT);
            z = fz_new_buffer_from_copied_data(ctx, zd, zlen);             /* the block that deflate gives back is as large as the table was */
            pdf_update_stream(ctx, doc, ff, z, 1);
            pdf_dict_put(ctx, ff, PDF_NAME(Filter), PDF_NAME(FlateDecode));
            pdf_dict_del(ctx, ff, PDF_NAME(DecodeParms));
        }
        if (ttf) pdf_dict_put_int(ctx, ff, PDF_NAME(Length1), (int)nb->len);
        trim_widths(ctx, doc, dfont, g, ng);
        base = pdf_to_name(ctx, pdf_dict_get(ctx, font, PDF_NAME(BaseFont)));
        if (!has_tag(base)) {
            make_tag(base, g, ng, tag);
            snprintf(name, sizeof name, "%s+%s", tag, base);
            pdf_dict_put_name(ctx, font, PDF_NAME(BaseFont), name);
            pdf_dict_put_name(ctx, dfont, PDF_NAME(BaseFont), name);
            pdf_dict_put_name(ctx, desc, PDF_NAME(FontName), name);
        }
    }
    fz_always(ctx) { fz_free(ctx, g); fz_drop_buffer(ctx, buf); fz_drop_buffer(ctx, nb); fz_drop_buffer(ctx, z); fz_free(ctx, zd); }
    fz_catch(ctx) fz_rethrow(ctx);
}

/* WP-1.11 (text replacement): the whole of decision 0006 for ONE font that a device has just embedded. `fobj` is the font object that the device made (pdf_add_cid_font); gid[i] and cp[i]
 * are the n glyphs it drew and the code points they stand for. Its
 * ToUnicode map (MuPDF writes one entry for every glyph of the font, 50 KB) is replaced by a map of exactly these glyphs, so that extraction gives
 * the typed string and nothing else leaks, and the font file is replaced by a subset of these glyphs (mk_subset_added_font). The caller empties the
 * document's font cache afterwards (mk_forget_resources). Stamps and text boxes carry their own copies of the map writer; they may call this one. */
static int cmp_pair(const void *x, const void *y) { return ((const int *)x)[0] - ((const int *)y)[0]; }

static void append_u16(fz_context *ctx, fz_buffer *b, int cp)
{
    if (cp >= 0x10000) { int v = cp - 0x10000; fz_append_printf(ctx, b, "%04X%04X", 0xD800 + (v >> 10), 0xDC00 + (v & 0x3FF)); }
    else fz_append_printf(ctx, b, "%04X", cp);
}

void mk_font_finish_added(fz_context *ctx, pdf_document *doc, pdf_obj *fobj, const int *gid, const int *cp, int n)
{
    int *pairs = NULL, k, m = 0;
    fz_buffer *b = NULL;
    fz_var(pairs); fz_var(b);
    fz_try(ctx) {
        pairs = (int *)fz_malloc(ctx, sizeof *pairs * 2 * (size_t)(n ? n : 1));
        for (k = 0; k < n; k++) { pairs[2 * m] = gid[k]; pairs[2 * m + 1] = cp[k]; m++; }
        qsort(pairs, (size_t)m, 2 * sizeof *pairs, cmp_pair);
        b = fz_new_buffer(ctx, 256);
        fz_append_string(ctx, b, "/CIDInit /ProcSet findresource begin\n12 dict begin\nbegincmap\n/CIDSystemInfo <</Registry (Adobe)/Ordering (UCS)/Supplement 0>> def\n"
                                 "/CMapName /Adobe-Identity-UCS def\n/CMapType 2 def\n1 begincodespacerange\n<0000> <FFFF>\nendcodespacerange\n");
        for (k = 0; k < m; k += 100) {
            int c = m - k < 100 ? m - k : 100, j;
            fz_append_printf(ctx, b, "%d beginbfchar\n", c);
            for (j = 0; j < c; j++) {
                fz_append_printf(ctx, b, "<%04X> <", pairs[2 * (k + j)]);
                append_u16(ctx, b, pairs[2 * (k + j) + 1]);
                fz_append_string(ctx, b, ">\n");
            }
            fz_append_string(ctx, b, "endbfchar\n");
        }
        fz_append_string(ctx, b, "endcmap\nCMapName currentdict /CMap defineresource pop\nend\nend\n");
        mk_put_to_unicode(ctx, doc, fobj, b);
        mk_subset_added_font(ctx, doc, fobj, gid, n);
    }
    fz_always(ctx) { fz_free(ctx, pairs); fz_drop_buffer(ctx, b); }
    fz_catch(ctx) fz_rethrow(ctx);
}

/* ---------------------------------------------------------------- 2. the guard for whole-document subsetting */

enum { K_NONE = 0, K_PATTERN, K_SOFTMASK, K_TYPE3, K_DR, K_EXTGSTATE, K_UNSEEN };
static const char *const k_kind_name[] = { "", "pattern", "softmask", "type3", "acroform-dr", "extgstate", "annotation" };

typedef struct { int num, kind; } ent;
typedef struct {
    int *vis; int nvis, cvis;                    /* font file object numbers MuPDF's analysis can reach */
    ent *exp; int nexp, cexp;                    /* font file object numbers it cannot, with the kind of place */
    int *seen_v; int nsv, csv;                   /* resource objects already walked (visible) */
    int *seen_e; int nse, cse;                   /* ... (exposed) */
} guard;

static void push(fz_context *ctx, int **a, int *n, int *cap, int v)
{
    if (*n == *cap) { *cap = *cap ? *cap * 2 : 64; *a = (int *)fz_realloc(ctx, *a, (size_t)*cap * sizeof **a); }
    (*a)[(*n)++] = v;
}
static int has(const int *a, int n, int v) { int i; for (i = 0; i < n; i++) if (a[i] == v) return 1; return 0; }

/* The font file object of a font dictionary (0 when it has none: a standard or a substitute font, a Type 3 font). */
static int font_file_num(fz_context *ctx, pdf_obj *f)
{
    pdf_obj *desc, *ff;
    if (pdf_name_eq(ctx, pdf_dict_get(ctx, f, PDF_NAME(Subtype)), PDF_NAME(Type0)))
        desc = pdf_dict_get(ctx, pdf_array_get(ctx, pdf_dict_get(ctx, f, PDF_NAME(DescendantFonts)), 0), PDF_NAME(FontDescriptor));
    else desc = pdf_dict_get(ctx, f, PDF_NAME(FontDescriptor));
    ff = pdf_dict_get(ctx, desc, PDF_NAME(FontFile));
    if (!ff) ff = pdf_dict_get(ctx, desc, PDF_NAME(FontFile2));
    if (!ff) ff = pdf_dict_get(ctx, desc, PDF_NAME(FontFile3));
    return ff ? pdf_to_num(ctx, ff) : 0;
}

static void note_font(fz_context *ctx, guard *g, pdf_obj *f, int exposed, int kind)
{
    int num = font_file_num(ctx, f);
    if (!num) return;
    if (!exposed) { if (!has(g->vis, g->nvis, num)) push(ctx, &g->vis, &g->nvis, &g->cvis, num); }
    else {
        int i;
        for (i = 0; i < g->nexp; i++) if (g->exp[i].num == num) return;
        if (g->nexp == g->cexp) { g->cexp = g->cexp ? g->cexp * 2 : 16; g->exp = (ent *)fz_realloc(ctx, g->exp, (size_t)g->cexp * sizeof *g->exp); }
        g->exp[g->nexp].num = num; g->exp[g->nexp].kind = kind; g->nexp++;
    }
}

static void walk_res(fz_context *ctx, guard *g, pdf_obj *res, int exposed, int kind, int depth);

/* A form or pattern stream: its own resources, once per mode. */
static void walk_stream_res(fz_context *ctx, guard *g, pdf_obj *x, int exposed, int kind, int depth)
{
    int num = pdf_to_num(ctx, x);
    if (num > 0) {
        if (exposed) { if (has(g->seen_e, g->nse, num)) return; push(ctx, &g->seen_e, &g->nse, &g->cse, num); }
        else { if (has(g->seen_v, g->nsv, num)) return; push(ctx, &g->seen_v, &g->nsv, &g->csv, num); }
    }
    walk_res(ctx, g, pdf_dict_get(ctx, x, PDF_NAME(Resources)), exposed, kind, depth + 1);
}

static void walk_res(fz_context *ctx, guard *g, pdf_obj *res, int exposed, int kind, int depth)
{
    pdf_obj *d;
    int i, n;
    if (!pdf_is_dict(ctx, res) || depth > 12) return;
    d = pdf_dict_get(ctx, res, PDF_NAME(Font));
    for (i = 0, n = pdf_dict_len(ctx, d); i < n; i++) {
        pdf_obj *f = pdf_dict_get_val(ctx, d, i);
        if (pdf_name_eq(ctx, pdf_dict_get(ctx, f, PDF_NAME(Subtype)), PDF_NAME(Type3)))
            walk_stream_res(ctx, g, f, 1, exposed ? kind : K_TYPE3, depth);                     /* glyph procedures: not analysed */
        else note_font(ctx, g, f, exposed, kind);
    }
    d = pdf_dict_get(ctx, res, PDF_NAME(XObject));
    for (i = 0, n = pdf_dict_len(ctx, d); i < n; i++) {
        pdf_obj *x = pdf_dict_get_val(ctx, d, i);
        if (pdf_name_eq(ctx, pdf_dict_get(ctx, x, PDF_NAME(Subtype)), PDF_NAME(Form))) walk_stream_res(ctx, g, x, exposed, kind, depth);
    }
    d = pdf_dict_get(ctx, res, PDF_NAME(Pattern));
    for (i = 0, n = pdf_dict_len(ctx, d); i < n; i++) walk_stream_res(ctx, g, pdf_dict_get_val(ctx, d, i), 1, exposed ? kind : K_PATTERN, depth);
    d = pdf_dict_get(ctx, res, PDF_NAME(ExtGState));
    for (i = 0, n = pdf_dict_len(ctx, d); i < n; i++) {
        pdf_obj *gs = pdf_dict_get_val(ctx, d, i), *sm = pdf_dict_get(ctx, gs, PDF_NAME(SMask)), *fa = pdf_dict_get(ctx, gs, PDF_NAME(Font));
        if (pdf_is_dict(ctx, sm)) walk_stream_res(ctx, g, pdf_dict_get(ctx, sm, PDF_NAME(G)), 1, exposed ? kind : K_SOFTMASK, depth);
        if (pdf_is_array(ctx, fa)) note_font(ctx, g, pdf_array_get(ctx, fa, 0), 1, exposed ? kind : K_EXTGSTATE);   /* /Font [font size] sets a font without Tf */
    }
}

/* One annotation appearance entry: a stream, or a dictionary of streams (one per state). */
static void walk_ap(fz_context *ctx, guard *g, pdf_obj *ap, int exposed, int kind)
{
    if (pdf_is_stream(ctx, ap)) walk_stream_res(ctx, g, ap, exposed, kind, 0);
    else if (pdf_is_dict(ctx, ap)) {
        int i, n = pdf_dict_len(ctx, ap);
        for (i = 0; i < n; i++) walk_stream_res(ctx, g, pdf_dict_get_val(ctx, ap, i), exposed, kind, 0);
    }
}

static int guard_run(fz_context *ctx, pdf_document *doc, char *reason, size_t cap)
{
    guard g;
    int p, np = pdf_count_pages(ctx, doc), i, skip = 0;
    pdf_obj *dr;
    memset(&g, 0, sizeof g);
    fz_var(skip);
    fz_try(ctx) {
        for (p = 0; p < np; p++) {
            pdf_obj *pg = pdf_lookup_page_obj(ctx, doc, p), *an = pdf_dict_get(ctx, pg, PDF_NAME(Annots));
            int k, m = pdf_array_len(ctx, an);
            walk_res(ctx, &g, pdf_dict_get_inheritable(ctx, pg, PDF_NAME(Resources)), 0, K_NONE, 0);
            for (k = 0; k < m; k++) {
                pdf_obj *a = pdf_array_get(ctx, an, k), *ap = pdf_dict_get(ctx, a, PDF_NAME(AP)), *st = pdf_dict_get(ctx, a, PDF_NAME(Subtype));
                int unseen = pdf_name_eq(ctx, st, PDF_NAME(Link)) || pdf_name_eq(ctx, st, PDF_NAME(Popup));   /* MuPDF's analysis skips both */
                walk_ap(ctx, &g, pdf_dict_get(ctx, ap, PDF_NAME(N)), unseen, K_UNSEEN);
                walk_ap(ctx, &g, pdf_dict_get(ctx, ap, PDF_NAME(R)), 1, K_UNSEEN);                         /* only /N is analysed */
                walk_ap(ctx, &g, pdf_dict_get(ctx, ap, PDF_NAME(D)), 1, K_UNSEEN);
            }
        }
        dr = pdf_dict_getl(ctx, pdf_trailer(ctx, doc), PDF_NAME(Root), PDF_NAME(AcroForm), PDF_NAME(DR), NULL);
        walk_res(ctx, &g, dr, 1, K_DR, 0);
        for (i = 0; i < g.nexp && !skip; i++)
            if (has(g.vis, g.nvis, g.exp[i].num)) { skip = 1; snprintf(reason, cap, "%s", k_kind_name[g.exp[i].kind]); }
    }
    fz_always(ctx) { fz_free(ctx, g.vis); fz_free(ctx, g.exp); fz_free(ctx, g.seen_v); fz_free(ctx, g.seen_e); }
    fz_catch(ctx) { skip = 1; snprintf(reason, cap, "unreadable"); }          /* when in doubt, skip */
    return skip;
}

int mk_subset_guard(fz_context *ctx, pdf_document *doc, char *reason, size_t cap)
{
    reason[0] = '\0';
    return guard_run(ctx, doc, reason, cap);
}
