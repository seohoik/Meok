/* mk_redact_form.c: the form fields behind the widgets, and what else a mark leaves behind (1.0.1).
 *
 * A form field and what a page shows of it are two things. The widget is an annotation of the page; the value (/V, the default /DV, the rich text /RV) usually sits in the field,
 * a separate object under /Root /AcroForm /Fields that the widget only points to with /Parent. Up to 1.0.0 a mark removed the widget and left the field, so the value stayed in
 * the saved file, and because a mark drawn by hand names no text the verifier had nothing to look for. Three rules, one place:
 *
 *   1. A field that lost a widget to the marks loses its value, unless a widget that a reader can still see shows it (then it is as visible as the same words printed on another
 *      page: it stays, and the caller is told on which pages). Hidden widgets of the same field do not count and go too.
 *   2. A field that no page shows, whatever the reason, does not stay in a redacted or sanitised file (the mandatory clean-up, mk_redact_cleanup).
 *   3. Nor does /XFA, a second copy of every value that Meok never shows.
 *
 * The same holds for a comment that a mark removes: its reply elsewhere still points at it (/IRT), so its text would be written with the file. What was taken off the pages is emptied.
 *
 * The verifier checks 2 and 3 on the saved file with the same walk (V7). Everything here may throw and runs inside the caller's journal operation when it changes something. */
#include <stdlib.h>
#include <string.h>

#include "mk_redact.h"

#define RF_UP 32                      /* the longest chain of parents that is followed */

typedef struct { int page, shown, nup, up[RF_UP]; char as[64]; } rf_widget;              /* up[0]: the widget itself (0: a direct object), then its parents */
struct rd_forms { rf_widget *w; int n, cap; unsigned char *annots; int len; };             /* annots: every annotation of every page, by object number */
enum { RF_SHOWN = 1, RF_SEEN = 2, RF_KEPT = 4 };

static pdf_obj *acroform(fz_context *ctx, pdf_document *doc) { return pdf_dict_getl(ctx, pdf_trailer(ctx, doc), PDF_NAME(Root), PDF_NAME(AcroForm), NULL); }

static int has_value(fz_context *ctx, pdf_obj *f)
{
    pdf_obj *v = pdf_dict_get(ctx, f, PDF_NAME(V)), *dv = pdf_dict_get(ctx, f, PDF_NAME(DV)), *rv = pdf_dict_get(ctx, f, PDF_NAME(RV));
    return (v && !pdf_is_null(ctx, v)) || (dv && !pdf_is_null(ctx, dv)) || (rv && !pdf_is_null(ctx, rv));
}

/* The parent of every field as /Kids tells it: a kid without /Parent (which the format asks for, and some tools leave out) still finds its field. */
static void parents_of(fz_context *ctx, pdf_obj *f, int up, int *par, int len, int depth)
{
    pdf_obj *kids = pdf_dict_get(ctx, f, PDF_NAME(Kids));
    int i, n = pdf_array_len(ctx, kids), num = pdf_to_num(ctx, f);
    if (depth > RF_UP) return;
    if (num > 0 && num < len) { if (par[num] >= 0) return; par[num] = up; }
    for (i = 0; i < n; i++) parents_of(ctx, pdf_array_get(ctx, kids, i), num, par, len, depth + 1);
}

/* Can a person see this widget on its page? Not when it is hidden, has no size, lies outside the page or sits on a layer that is off. */
static int is_shown(fz_context *ctx, pdf_document *doc, pdf_obj *page, pdf_obj *w)
{
    int fl = pdf_dict_get_int(ctx, w, PDF_NAME(F));
    fz_rect r = pdf_dict_get_rect(ctx, w, PDF_NAME(Rect)), b;
    pdf_obj *box = pdf_dict_get_inheritable(ctx, page, PDF_NAME(CropBox)), *oc = pdf_dict_get(ctx, w, PDF_NAME(OC));
    if (fl & (PDF_ANNOT_IS_HIDDEN | PDF_ANNOT_IS_NO_VIEW)) return 0;
    if (!box) box = pdf_dict_get_inheritable(ctx, page, PDF_NAME(MediaBox));
    b = pdf_to_rect(ctx, box);
    if (r.x1 - r.x0 <= 0 || r.y1 - r.y0 <= 0) return 0;
    if (box && fz_is_empty_rect(fz_intersect_rect(r, b))) return 0;
    if (oc && pdf_is_ocg_hidden(ctx, doc, NULL, "View", oc)) return 0;
    return 1;
}

static void forms_read(fz_context *ctx, pdf_document *doc, rd_forms *f)
{
    int len = pdf_xref_len(ctx, doc), np = pdf_count_pages(ctx, doc), i, k, *par = NULL;
    pdf_obj *fields = pdf_dict_get(ctx, acroform(ctx, doc), PDF_NAME(Fields));
    fz_var(par);
    fz_try(ctx) {
        f->annots = (unsigned char *)fz_calloc(ctx, (size_t)len + 1, 1);
        f->len = len;
        par = fz_malloc_array(ctx, (size_t)len + 1, int);
        for (i = 0; i <= len; i++) par[i] = -1;
        for (i = 0; i < pdf_array_len(ctx, fields); i++) parents_of(ctx, pdf_array_get(ctx, fields, i), 0, par, len, 0);
        for (i = 0; i < np; i++) {
            pdf_obj *po = pdf_lookup_page_obj(ctx, doc, i), *an = pdf_dict_get(ctx, po, PDF_NAME(Annots));
            for (k = 0; k < pdf_array_len(ctx, an); k++) {
                pdf_obj *a = pdf_array_get(ctx, an, k), *p;
                rf_widget *w;
                if (pdf_to_num(ctx, a) > 0 && pdf_to_num(ctx, a) < len) f->annots[pdf_to_num(ctx, a)] = 1;
                if (!pdf_name_eq(ctx, pdf_dict_get(ctx, a, PDF_NAME(Subtype)), PDF_NAME(Widget))) continue;
                if (f->n == f->cap) { int nc = f->cap ? f->cap * 2 : 64; f->w = fz_realloc_array(ctx, f->w, (size_t)nc, rf_widget); f->cap = nc; }
                w = &f->w[f->n++];
                memset(w, 0, sizeof *w);
                w->page = i;
                w->shown = is_shown(ctx, doc, po, a);
                fz_strlcpy(w->as, pdf_to_name(ctx, pdf_dict_get(ctx, a, PDF_NAME(AS))), sizeof w->as);
                w->up[w->nup++] = pdf_to_num(ctx, a);
                p = pdf_dict_get(ctx, a, PDF_NAME(Parent));
                {
                    int num = pdf_to_num(ctx, p);
                    if (!p && w->up[0] > 0 && w->up[0] < len && par[w->up[0]] > 0) num = par[w->up[0]];
                    while (num > 0 && num < len && w->nup < RF_UP) {
                        pdf_obj *o, *q;
                        int j, seen = 0;
                        for (j = 0; j < w->nup; j++) if (w->up[j] == num) seen = 1;
                        if (seen) break;
                        w->up[w->nup++] = num;
                        o = pdf_new_indirect(ctx, doc, num, 0);
                        q = pdf_dict_get(ctx, o, PDF_NAME(Parent));
                        pdf_drop_obj(ctx, o);
                        num = q ? pdf_to_num(ctx, q) : par[num];
                    }
                }
            }
        }
    }
    fz_always(ctx) fz_free(ctx, par);
    fz_catch(ctx) fz_rethrow(ctx);
}

rd_forms *rd_forms_before(fz_context *ctx, pdf_document *doc)
{
    rd_forms *f = fz_malloc_struct(ctx, rd_forms);
    fz_try(ctx) forms_read(ctx, doc, f);
    fz_catch(ctx) { rd_forms_free(ctx, f); fz_rethrow(ctx); }
    return f;
}

void rd_forms_free(fz_context *ctx, rd_forms *f)
{
    if (!f) return;
    fz_free(ctx, f->w);
    fz_free(ctx, f->annots);
    fz_free(ctx, f);
}

static int under(const rf_widget *w, int num)
{
    int i;
    for (i = 0; i < w->nup; i++) if (w->up[i] == num) return 1;
    return 0;
}

static int count_under(const rd_forms *f, int num) { int i, c = 0; for (i = 0; i < f->n; i++) c += under(&f->w[i], num); return c; }

/* The objects that some widget on some page belongs to. */
static unsigned char *shown_set(fz_context *ctx, const rd_forms *f, int len)
{
    unsigned char *set = (unsigned char *)fz_calloc(ctx, (size_t)len + 1, 1);
    int i, k;
    for (i = 0; i < f->n; i++) for (k = 0; k < f->w[i].nup; k++) if (f->w[i].up[k] > 0 && f->w[i].up[k] < len) set[f->w[i].up[k]] = RF_SHOWN;
    return set;
}

/* Something else may still point at the object (the reply of a comment, the field list of a submit button), so a save would write it: it keeps nothing but what kind of thing it was. */
static void scrub(fz_context *ctx, pdf_obj *o)
{
    int i;
    for (i = pdf_dict_len(ctx, o) - 1; i >= 0; i--) {
        pdf_obj *k = pdf_dict_get_key(ctx, o, i);
        if (pdf_name_eq(ctx, k, PDF_NAME(Type)) || pdf_name_eq(ctx, k, PDF_NAME(Subtype)) || pdf_name_eq(ctx, k, PDF_NAME(Rect)) || pdf_name_eq(ctx, k, PDF_NAME(FT))) continue;
        pdf_dict_del(ctx, o, k);
    }
}

/* Takes the fields that no page shows out of the tree. Returns 1 when the node stays. found counts the fields with a value of their own that no page shows. A node is entered once:
 * a damaged tree may loop. */
static int prune(fz_context *ctx, pdf_obj *f, unsigned char *set, int len, int apply, int *found, int depth)
{
    pdf_obj *kids = pdf_dict_get(ctx, f, PDF_NAME(Kids));
    int num = pdf_to_num(ctx, f), own = num > 0 && num < len, keep = own && (set[num] & (RF_SHOWN | RF_KEPT)), i;
    if (depth > RF_UP || (own && (set[num] & RF_SEEN))) return keep;
    if (own) set[num] |= RF_SEEN;
    for (i = pdf_array_len(ctx, kids) - 1; i >= 0; i--) {
        if (prune(ctx, pdf_array_get(ctx, kids, i), set, len, apply, found, depth + 1)) keep = 1;
        else if (apply) pdf_array_delete(ctx, kids, i);
    }
    if (keep) { if (own) set[num] |= RF_KEPT; return 1; }
    if (has_value(ctx, f)) ++*found;
    if (apply) scrub(ctx, f);
    return 0;
}

void rd_forms_unshown(fz_context *ctx, pdf_document *doc, int apply, int *fields_out, int *xfa_out)
{
    pdf_obj *af = acroform(ctx, doc), *fields = pdf_dict_get(ctx, af, PDF_NAME(Fields)), *co;
    int len = pdf_xref_len(ctx, doc), i, found = 0;
    unsigned char *set = NULL;
    rd_forms *f = NULL;
    *fields_out = *xfa_out = 0;
    if (!af) return;
    fz_var(set); fz_var(f);
    fz_try(ctx) {
        f = rd_forms_before(ctx, doc);
        set = shown_set(ctx, f, len);
        for (i = pdf_array_len(ctx, fields) - 1; i >= 0; i--)
            if (!prune(ctx, pdf_array_get(ctx, fields, i), set, len, apply, &found, 0) && apply) pdf_array_delete(ctx, fields, i);
        *fields_out = found;
        *xfa_out = pdf_dict_get(ctx, af, PDF_NAME(XFA)) != NULL;
        if (apply) {
            pdf_dict_del(ctx, af, PDF_NAME(XFA));
            co = pdf_dict_get(ctx, af, PDF_NAME(CO));
            for (i = pdf_array_len(ctx, co) - 1; i >= 0; i--) {
                int num = pdf_to_num(ctx, pdf_array_get(ctx, co, i));
                if (num > 0 && num < len && !(set[num] & (RF_SHOWN | RF_KEPT))) pdf_array_delete(ctx, co, i);
            }
            if (f->n == 0 && pdf_array_len(ctx, fields) == 0) pdf_dict_del(ctx, pdf_dict_get(ctx, pdf_trailer(ctx, doc), PDF_NAME(Root)), PDF_NAME(AcroForm));
        }
    }
    fz_always(ctx) { fz_free(ctx, set); rd_forms_free(ctx, f); }
    fz_catch(ctx) fz_rethrow(ctx);
}

/* Is H the object that a person would call the field: does it have a name, and none of its kids one of its own? */
static int is_field(fz_context *ctx, pdf_obj *h)
{
    pdf_obj *kids = pdf_dict_get(ctx, h, PDF_NAME(Kids));
    int i;
    if (!pdf_dict_get(ctx, h, PDF_NAME(T))) return 0;
    for (i = 0; i < pdf_array_len(ctx, kids); i++) if (pdf_dict_get(ctx, pdf_array_get(ctx, kids, i), PDF_NAME(T))) return 0;
    return 1;
}

static void drop_widgets_under(fz_context *ctx, mk_session *s, const rd_forms *now, int num)
{
    int i, k;
    for (i = 0; i < now->n; i++) {
        pdf_obj *an;
        if (!under(&now->w[i], num)) continue;
        an = pdf_dict_get(ctx, pdf_lookup_page_obj(ctx, s->pdf, now->w[i].page), PDF_NAME(Annots));
        for (k = pdf_array_len(ctx, an) - 1; k >= 0; k--) {
            pdf_obj *a = pdf_array_get(ctx, an, k);
            if (now->w[i].up[0] > 0 ? pdf_to_num(ctx, a) == now->w[i].up[0] : pdf_to_num(ctx, pdf_dict_get(ctx, a, PDF_NAME(Parent))) == num) pdf_array_delete(ctx, an, k);
        }
        mk_mark_changed(s, now->w[i].page);
    }
}

int rd_forms_lost(fz_context *ctx, mk_session *s, const rd_forms *before, rd_page_fn *shared, void *arg)
{
    pdf_document *doc = s->pdf;
    rd_forms *now = NULL, *end = NULL;
    unsigned char *done = NULL, *set = NULL;
    int len = pdf_xref_len(ctx, doc), i, k, j, cleared = 0;
    fz_var(now); fz_var(end); fz_var(done); fz_var(set);
    fz_try(ctx) {
        now = rd_forms_before(ctx, doc);
        done = (unsigned char *)fz_calloc(ctx, (size_t)len + 1, 1);
        for (i = 0; i < before->n; i++) for (k = 0; k < before->w[i].nup; k++) {
            int num = before->w[i].up[k], left, seen = 0, showing = 0, button;
            pdf_obj *h, *v;
            if (num <= 0 || num >= len || done[num]) continue;
            done[num] = 1;
            left = count_under(now, num);
            if (left == 0 || left >= count_under(before, num)) continue;                /* nothing left: the scrub below; nothing lost: not a field of the marks */
            h = pdf_new_indirect(ctx, doc, num, 0);
            fz_try(ctx) {
                if (has_value(ctx, h) || is_field(ctx, h)) {
                    v = pdf_dict_get(ctx, h, PDF_NAME(V));
                    button = pdf_name_eq(ctx, pdf_dict_get_inheritable(ctx, h, PDF_NAME(FT)), PDF_NAME(Btn));
                    for (j = 0; j < now->n; j++) if (under(&now->w[j], num) && now->w[j].shown) {
                        seen++;
                        if (!button || (pdf_is_name(ctx, v) && strcmp(pdf_to_name(ctx, v), "Off") != 0 && strcmp(pdf_to_name(ctx, v), now->w[j].as) == 0)) showing++;
                    }
                    if (seen == 0) drop_widgets_under(ctx, s, now, num);                                                 /* only hidden ones are left: they and the field go, below */
                    else if (showing == 0) {                                                                             /* a button group: the buttons that are left do not say what was chosen */
                        if (has_value(ctx, h)) cleared++;
                        pdf_dict_del(ctx, h, PDF_NAME(V)); pdf_dict_del(ctx, h, PDF_NAME(DV)); pdf_dict_del(ctx, h, PDF_NAME(RV)); pdf_dict_del(ctx, h, PDF_NAME(I));
                    } else if (has_value(ctx, h)) {
                        for (j = 0; j < now->n; j++) if (under(&now->w[j], num) && now->w[j].shown) shared(ctx, arg, now->w[j].page);
                    }
                }
            }
            fz_always(ctx) pdf_drop_obj(ctx, h);
            fz_catch(ctx) fz_rethrow(ctx);
        }
        end = rd_forms_before(ctx, doc);
        /* every annotation that was on a page and is on none now: a comment (its reply may still point at it), a widget */
        for (i = 1; i < before->len && i < len; i++) if (before->annots[i] && !end->annots[i]) {
            pdf_obj *h = pdf_new_indirect(ctx, doc, i, 0);
            fz_try(ctx) { if (has_value(ctx, h)) cleared++; scrub(ctx, h); }
            fz_always(ctx) pdf_drop_obj(ctx, h);
            fz_catch(ctx) fz_rethrow(ctx);
        }
        /* the fields that belonged to widgets that went and to no widget that stayed */
        set = shown_set(ctx, end, len);
        memset(done, 0, (size_t)len + 1);
        for (i = 0; i < before->n; i++) for (k = 0; k < before->w[i].nup; k++) {
            int num = before->w[i].up[k];
            pdf_obj *h;
            if (num <= 0 || num >= len || done[num] || set[num]) continue;
            done[num] = 1;
            h = pdf_new_indirect(ctx, doc, num, 0);
            fz_try(ctx) {
                if (has_value(ctx, h)) cleared++;
                /* /Kids stays for the clean-up that follows: it walks the tree and takes the node out */
                for (j = pdf_dict_len(ctx, h) - 1; j >= 0; j--) {
                    pdf_obj *key = pdf_dict_get_key(ctx, h, j);
                    if (pdf_name_eq(ctx, key, PDF_NAME(Kids)) || pdf_name_eq(ctx, key, PDF_NAME(Type)) || pdf_name_eq(ctx, key, PDF_NAME(FT))) continue;
                    pdf_dict_del(ctx, h, key);
                }
            }
            fz_always(ctx) pdf_drop_obj(ctx, h);
            fz_catch(ctx) fz_rethrow(ctx);
        }
    }
    fz_always(ctx) { rd_forms_free(ctx, now); rd_forms_free(ctx, end); fz_free(ctx, done); fz_free(ctx, set); }
    fz_catch(ctx) fz_rethrow(ctx);
    return cleared;
}
