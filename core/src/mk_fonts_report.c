/* mk_fonts_report.c: mk_fonts_report (design 4.5, 5.1 "Font report", C#7, test T-X-04).
 *
 * One entry per font object found in the resources of the pages (and of the Form XObjects and annotation appearances they
 * reach), plus the AcroForm default resources: name, type, embedded, subset, ToUnicode, the pages that use it and, for a font that
 * is not embedded, what MuPDF substituted for it: a Windows font file served by the loader (file, face), one of MuPDF's
 * built-in fonts, or nothing ("missing": the loader could not supply a CJK font). A non-embedded font is loaded the way the
 * page interpreter loads it, so this is also the cheapest honest probe of the loader. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_priv.h"

typedef struct {
    int      num;                    /* object number, 0 for a direct dictionary */
    pdf_obj *obj;                    /* borrowed: the document is not changed while the report runs */
    int     *pages, npages, cappages;
    int      in_acroform;
} rfont;

typedef struct {
    fz_context *ctx;
    int         page;                /* 1-based; 0 while reading the AcroForm */
    rfont      *f;
    int         n, cap;
    int         seen[256], nseen;    /* Form XObjects already walked for this page */
    int         incomplete;
} rctx;

static void add_page(rfont *f, int page)
{
    if (page <= 0 || (f->npages > 0 && f->pages[f->npages - 1] == page)) return;
    if (f->npages == f->cappages) {
        int nc = f->cappages ? f->cappages * 2 : 8;
        int *np = (int *)realloc(f->pages, (size_t)nc * sizeof *np);
        if (!np) return;
        f->pages = np;
        f->cappages = nc;
    }
    f->pages[f->npages++] = page;
}

static void add_font(rctx *rc, pdf_obj *obj)
{
    int num = pdf_to_num(rc->ctx, obj), i;
    rfont *f;
    for (i = 0; i < rc->n; i++)
        if (num > 0 ? rc->f[i].num == num : (rc->f[i].num == 0 && rc->f[i].obj == obj)) { add_page(&rc->f[i], rc->page); return; }
    if (rc->n == rc->cap) {
        int nc = rc->cap ? rc->cap * 2 : 16;
        rfont *nf = (rfont *)realloc(rc->f, (size_t)nc * sizeof *nf);
        if (!nf) { rc->incomplete = 1; return; }
        rc->f = nf;
        rc->cap = nc;
    }
    f = &rc->f[rc->n++];
    memset(f, 0, sizeof *f);
    f->num = num;
    f->obj = obj;
    f->in_acroform = rc->page == 0;
    add_page(f, rc->page);
}

static void walk_resources(rctx *rc, pdf_obj *res, int depth)
{
    fz_context *ctx = rc->ctx;
    pdf_obj *fonts, *xo;
    int i, n;
    if (!pdf_is_dict(ctx, res)) return;
    fonts = pdf_dict_get(ctx, res, PDF_NAME(Font));
    n = pdf_dict_len(ctx, fonts);
    for (i = 0; i < n; i++) {
        pdf_obj *v = pdf_dict_get_val(ctx, fonts, i);
        if (pdf_is_dict(ctx, v)) add_font(rc, v);
    }
    xo = pdf_dict_get(ctx, res, PDF_NAME(XObject));
    n = pdf_dict_len(ctx, xo);
    for (i = 0; i < n && depth < 6; i++) {
        pdf_obj *x = pdf_dict_get_val(ctx, xo, i);
        int num = pdf_to_num(ctx, x), k, seen = 0;
        if (!pdf_name_eq(ctx, pdf_dict_get(ctx, x, PDF_NAME(Subtype)), PDF_NAME(Form))) continue;
        for (k = 0; k < rc->nseen; k++) if (num > 0 && rc->seen[k] == num) seen = 1;
        if (seen) continue;
        if (num > 0 && rc->nseen < 256) rc->seen[rc->nseen++] = num;
        walk_resources(rc, pdf_dict_get(ctx, x, PDF_NAME(Resources)), depth + 1);
    }
}

static void walk_annots(rctx *rc, pdf_obj *page)
{
    fz_context *ctx = rc->ctx;
    pdf_obj *annots = pdf_dict_get(ctx, page, PDF_NAME(Annots));
    int i, n = pdf_array_len(ctx, annots);
    for (i = 0; i < n; i++) {
        pdf_obj *nrm = pdf_dict_get(ctx, pdf_dict_get(ctx, pdf_array_get(ctx, annots, i), PDF_NAME(AP)), PDF_NAME(N));
        if (pdf_is_stream(ctx, nrm)) walk_resources(rc, pdf_dict_get(ctx, nrm, PDF_NAME(Resources)), 1);
        else {                                                           /* a dictionary of appearance states */
            int k, m = pdf_dict_len(ctx, nrm);
            for (k = 0; k < m; k++) {
                pdf_obj *st = pdf_dict_get_val(ctx, nrm, k);
                if (pdf_is_stream(ctx, st)) walk_resources(rc, pdf_dict_get(ctx, st, PDF_NAME(Resources)), 1);
            }
        }
    }
}

static int has_font_file(fz_context *ctx, pdf_obj *d)
{
    pdf_obj *desc = pdf_dict_get(ctx, d, PDF_NAME(FontDescriptor));
    return desc && (pdf_dict_get(ctx, desc, PDF_NAME(FontFile)) || pdf_dict_get(ctx, desc, PDF_NAME(FontFile2)) ||
                    pdf_dict_get(ctx, desc, PDF_NAME(FontFile3)));
}

static int is_subset_name(const char *n)
{
    int i;
    if (!n || strlen(n) < 8 || n[6] != '+') return 0;
    for (i = 0; i < 6; i++) if (n[i] < 'A' || n[i] > 'Z') return 0;
    return 1;
}

typedef struct { int total, embedded, not_embedded, system, builtin, missing, errors; } tally;

static void write_font(mk_session *s, const rfont *f, mk_json_out *j, tally *t, int names_cap, char names[][96], int *nnames)
{
    fz_context *ctx = s->ctx;
    pdf_obj *obj = f->obj, *desc = obj;
    const char *sub = pdf_to_name(ctx, pdf_dict_get(ctx, obj, PDF_NAME(Subtype)));
    const char *base = pdf_to_name(ctx, pdf_dict_get(ctx, obj, PDF_NAME(BaseFont)));
    const char *dsub = "";
    int type0 = strcmp(sub, "Type0") == 0, type3 = strcmp(sub, "Type3") == 0, embedded, i;
    char name[96];
    if (type0) {
        desc = pdf_array_get(ctx, pdf_dict_get(ctx, obj, PDF_NAME(DescendantFonts)), 0);
        dsub = pdf_to_name(ctx, pdf_dict_get(ctx, desc, PDF_NAME(Subtype)));
    }
    embedded = type3 || has_font_file(ctx, desc);
    snprintf(name, sizeof name, "%s", base[0] ? base : pdf_to_name(ctx, pdf_dict_get(ctx, obj, PDF_NAME(Name))));
    if (!name[0]) snprintf(name, sizeof name, "(unnamed)");
    t->total++;
    mk_json_begin_object(j);
    mk_json_kint(j, "object", f->num);
    mk_json_kstr(j, "name", name);
    mk_json_kstr(j, "type", sub);
    if (type0) mk_json_kstr(j, "descendant", dsub);
    mk_json_kbool(j, "embedded", embedded);
    mk_json_kbool(j, "subset", is_subset_name(name));
    mk_json_kbool(j, "to_unicode", pdf_dict_get(ctx, obj, PDF_NAME(ToUnicode)) != NULL);
    mk_json_key(j, "pages");
    mk_json_begin_array(j);
    for (i = 0; i < f->npages; i++) mk_json_int(j, f->pages[i]);
    mk_json_end_array(j);
    if (f->in_acroform) mk_json_kbool(j, "in_acroform_resources", 1);
    if (embedded) {
        t->embedded++;
        mk_json_key(j, "flags");
        mk_json_begin_array(j);
        mk_json_end_array(j);
    } else {
        pdf_font_desc *fd = NULL;
        char err[200] = "";
        const mk_fontnotes *notes = &s->diag.fonts;
        int before = __atomic_load_n(&notes->cjk_failed, __ATOMIC_SEQ_CST), after;
        t->not_embedded++;
        for (i = 0; i < *nnames && strcmp(names[i], name) != 0; i++) { }          /* a name once, however many font objects carry it */
        if (i == *nnames && *nnames < names_cap) snprintf(names[(*nnames)++], 96, "%s", name);
        fz_var(fd);
        fz_try(ctx) fd = pdf_load_font(ctx, s->pdf, NULL, obj);
        fz_catch(ctx) { snprintf(err, sizeof err, "%s", fz_caught_message(ctx)); fd = NULL; }
        after = __atomic_load_n(&notes->cjk_failed, __ATOMIC_SEQ_CST);
        mk_json_key(j, "flags");
        mk_json_begin_array(j);
        mk_json_str(j, "NOT_EMBEDDED");
        if (!fd && after > before) mk_json_str(j, "SUBSTITUTE_MISSING");
        mk_json_end_array(j);
        mk_json_key(j, "substitute");
        mk_json_begin_object(j);
        if (fd) {
            fz_font *font = fd->font;
            unsigned char *data = NULL;
            char path[1024];
            size_t flen = 0, dlen = font && font->buffer ? fz_buffer_storage(ctx, font->buffer, &data) : 0;
            if (dlen && mk_fonts_owner(data, path, sizeof path, &flen)) {
                const char *b = strrchr(path, '\\');
                t->system++;
                mk_json_kstr(j, "kind", "system");
                mk_json_kstr(j, "family", font->family);
                mk_json_kstr(j, "file", b ? b + 1 : path);
                mk_json_kint(j, "face", font->subfont);
                mk_json_kint(j, "file_bytes", (long long)flen);
            } else {
                t->builtin++;
                mk_json_kstr(j, "kind", "builtin");
                mk_json_kstr(j, "family", font ? font->family : "");
            }
            pdf_drop_font(ctx, fd);
        } else if (after > before) {
            t->missing++;
            mk_json_kstr(j, "kind", "missing");
            mk_json_kstr(j, "reason", notes->first_failure);
        } else {
            t->errors++;
            mk_json_kstr(j, "kind", "error");
            mk_json_kstr(j, "reason", err);
        }
        mk_json_end_object(j);
    }
    mk_json_end_object(j);
}

mk_status mk_fonts_report(mk_session *s, mk_json_out *j)
{
    rctx rc;
    fz_context *ctx;
    int p, pages, i, nnames = 0;
    char names[64][96];
    tally t;
    mk_status st = MK_OK;
    if (!s || !j) return MK_E_ARG;
    ctx = s->ctx;
    memset(&rc, 0, sizeof rc);
    memset(&t, 0, sizeof t);
    rc.ctx = ctx;
    pages = mk_page_count(s);
    for (p = 0; p < pages && !mk_stopped(); p++) {
        rc.page = p + 1;
        rc.nseen = 0;
        fz_try(ctx) {
            pdf_obj *pg = pdf_lookup_page_obj(ctx, s->pdf, p);
            walk_resources(&rc, pdf_dict_get_inheritable(ctx, pg, PDF_NAME(Resources)), 0);
            walk_annots(&rc, pg);
        }
        fz_catch(ctx) rc.incomplete = 1;
    }
    rc.page = 0;
    rc.nseen = 0;
    fz_try(ctx) {
        pdf_obj *form = pdf_dict_get(ctx, pdf_dict_get(ctx, pdf_trailer(ctx, s->pdf), PDF_NAME(Root)), PDF_NAME(AcroForm));
        walk_resources(&rc, pdf_dict_get(ctx, form, PDF_NAME(DR)), 0);
    }
    fz_catch(ctx) rc.incomplete = 1;

    mk_json_begin_object(j);
    mk_json_key(j, "fonts");
    mk_json_begin_array(j);
    for (i = 0; i < rc.n && !mk_stopped(); i++) {
        fz_try(ctx) write_font(s, &rc.f[i], j, &t, 64, names, &nnames);
        fz_catch(ctx) { st = mk_fail_fz(s, ctx, MK_E_INTERNAL, "INTERNAL", "font report"); break; }
    }
    mk_json_end_array(j);
    mk_json_key(j, "summary");
    mk_json_begin_object(j);
    mk_json_kint(j, "total", t.total);
    mk_json_kint(j, "embedded", t.embedded);
    mk_json_kint(j, "not_embedded", t.not_embedded);
    mk_json_kint(j, "substituted_by_system_font", t.system);
    mk_json_kint(j, "substituted_by_builtin_font", t.builtin);
    mk_json_kint(j, "substitute_missing", t.missing);
    mk_json_kint(j, "load_errors", t.errors);
    mk_json_kbool(j, "incomplete", rc.incomplete);
    mk_json_end_object(j);
    mk_json_key(j, "non_embedded");
    mk_json_begin_array(j);
    for (i = 0; i < nnames; i++) mk_json_str(j, names[i]);
    mk_json_end_array(j);
    mk_json_key(j, "loader");
    mk_fonts_loader_json(&s->diag.fonts, j);
    mk_json_end_object(j);
    for (i = 0; i < rc.n; i++) free(rc.f[i].pages);
    free(rc.f);
    if (st == MK_OK && mk_stopped()) st = mk_fail(s, MK_E_CANCELLED, "CANCELLED", "stopped");      /* 1.0.3: the lists above are not complete */
    return st;
}
