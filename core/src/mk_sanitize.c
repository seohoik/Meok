/* mk_sanitize.c: "Sanitise for sharing" (design 5.5, WP-1.7) and the application of non-page PII hits (design 5.3.5, carried item C19).
 *
 * One run = one pass over the places that can carry a person's data outside the page text:
 *   targets     the checked non-page hits of a scan (core.h, WP-1.7 block): annotation text and authors, link URIs, bookmark titles, Info fields,
 *               XMP, form values and names, attachment names. Each is found again by its `where` key and its text, then blanked or removed.
 *   items       the checklist of 5.5 by profile: Info, XMP, annotation authors, comments, attachments, JavaScript, bookmarks, form fields,
 *               hidden layers (reported), and the clean-up of 5.4.4 (reused from mk_redact.c, not repeated), earlier revisions (counted: the save drops them).
 * Everything is edited at object level inside the caller's journal operation ("sanitize", or "redact" when it runs after a redaction), so one undo
 * restores the document. Nothing here writes a file. A removed annotation is scrubbed (every key deleted) before it leaves the page, so that a
 * reference that survives elsewhere (a structure-tree OBJR, a reply's /IRT) cannot keep its text in the saved file.
 *
 * The strings of a scan are matched byte for byte: pdf_to_text_string is what mk_pii.c scanned, and a hit's text is a substring of it. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_redact.h"
#include "mk_text.h"

#define REPL "***"

struct mk_san {
    const mk_sanitize_opts *o;
    int         *tapp;                     /* per target: the number of items it was applied to */
    const char **tact;                     /* per target: what was done (static text) */
    int *ix, nix;                          /* the targets that one item holds (1.0.1: all of them; a cut at 16 left the later names of a long title, and the verifier then refused the save) */
    int info_n, info_del, xmp_n, xmp_del, au_n, au_del, cm_n, cm_del, cm_flat, at_n, at_del, js_n, js_del;
    int bm_n, bm_del, bm_edit, fm_n, fm_flat, fm_blank, ly_n, ly_hidden, rev_n;
    char left[16][32]; int nleft;
    mk_cleanup own, prior;
    int marks_removed;                     /* annotations, widgets and links that the redaction deleted under its marks before this run */
    mk_sweep_stats sweep; int swept;       /* WP-2.2: the sweep of a sanitise without marks (mk_sanitize); a redaction runs its own */
};

mk_san *mk_san_new(const mk_sanitize_opts *o)
{
    mk_san *z = (mk_san *)calloc(1, sizeof *z);
    if (!z) return NULL;
    z->o = o;
    z->tapp = (int *)calloc((size_t)o->n_targets + 1, sizeof *z->tapp);
    z->tact = (const char **)calloc((size_t)o->n_targets + 1, sizeof *z->tact);
    z->nix = o->n_targets * 3 + 1;         /* an attachment is asked for its file name, its description and its key */
    z->ix = (int *)malloc((size_t)z->nix * sizeof *z->ix);
    if (!z->tapp || !z->tact || !z->ix) { mk_san_free(z); return NULL; }
    return z;
}

void mk_san_free(mk_san *z)
{
    if (!z) return;
    free(z->tapp); free(z->tact); free(z->ix); free(z);
}

/* ------------------------------------------------------------------ targets */

/* The `where` key exactly as mk_pii.c builds it (np_scan: kind, ':' and key, cut at 47 bytes). */
static const char *mkw(char *buf, const char *kind, const char *key) { return mk_np_where(buf, kind, key); }

/* The targets of this place whose text occurs in value (page -1 on either side matches any page, object 0 any object). obj: the annotation, bookmark, field or file specification that holds value. */
static int tmatch(const mk_san *z, const char *where, int page, int obj, const char *value, int *idx, int cap)
{
    int i, n = 0;
    if (!value || !*value) return 0;
    for (i = 0; i < z->o->n_targets && n < cap; i++) {
        const mk_np_target *t = &z->o->targets[i];
        if (!t->where || !t->text || !t->text[0] || strcmp(t->where, where) != 0) continue;
        if (t->page >= 0 && page >= 0 && t->page != page) continue;
        if (t->object > 0 && obj > 0 && t->object != obj) continue;                        /* 1.0.1: the same words in another bookmark are another hit, which may have been left on purpose */
        if (strstr(value, t->text) || mk_dec_contains(value, t->text, !strcmp(where, "link:uri") ? MK_DEC_PERCENT : !strcmp(where, "xmp") ? MK_DEC_ENTITY : MK_DEC_NONE)) idx[n++] = i;      /* a URI and an XMP packet are read as they are decoded (WP-2.2) */
    }
    return n;
}

static void credit(mk_san *z, const int *idx, int n, const char *act)
{
    int i;
    for (i = 0; i < n; i++) { z->tapp[idx[i]]++; z->tact[idx[i]] = act; }
}

/* s with every occurrence of the matched texts replaced by "***" (the longest match at each position). malloc'd, NULL when out of memory. */
static char *scrub_text(const mk_san *z, const int *idx, int n, const char *s)
{
    char *out = (char *)malloc(strlen(s) * 3 + 1), *w = out;
    if (!out) return NULL;
    while (*s) {
        size_t best = 0;
        int k;
        for (k = 0; k < n; k++) {
            const char *t = z->o->targets[idx[k]].text;
            size_t tl = strlen(t);
            if (tl > best && strncmp(s, t, tl) == 0) best = tl;
        }
        if (best) { memcpy(w, REPL, 3); w += 3; s += best; } else *w++ = *s++;
    }
    *w = '\0';
    return out;
}

static const char *tstr(fz_context *ctx, pdf_obj *o) { return o && pdf_is_string(ctx, o) ? pdf_to_text_string(ctx, o) : NULL; }

/* ------------------------------------------------------------------ small helpers */

/* Every key removed, so that nothing of a deleted annotation or bookmark can be reached from a reference that outlives it. */
static void scrub_dict(fz_context *ctx, pdf_obj *d)
{
    char key[64];
    int guard;
    for (guard = 0; guard < 512 && pdf_dict_len(ctx, d) > 0; guard++) {
        snprintf(key, sizeof key, "%s", pdf_to_name(ctx, pdf_dict_get_key(ctx, d, 0)));
        if (!key[0]) break;
        pdf_dict_dels(ctx, d, key);
    }
}

static int is_js(fz_context *ctx, pdf_obj *act, int depth)
{
    pdf_obj *nx;
    int i;
    if (!pdf_is_dict(ctx, act) || depth > 8) return 0;
    if (pdf_name_eq(ctx, pdf_dict_get(ctx, act, PDF_NAME(S)), PDF_NAME(JavaScript))) return 1;
    nx = pdf_dict_get(ctx, act, PDF_NAME(Next));
    if (pdf_is_array(ctx, nx)) { for (i = 0; i < pdf_array_len(ctx, nx); i++) if (is_js(ctx, pdf_array_get(ctx, nx, i), depth + 1)) return 1; return 0; }
    return is_js(ctx, nx, depth + 1);
}

/* The JavaScript actions of /A, /AA and /OpenAction of one dictionary: counted, and removed when the option is on. */
static void js_scan(fz_context *ctx, mk_san *z, pdf_obj *h)
{
    pdf_obj *aa = pdf_dict_get(ctx, h, PDF_NAME(AA));
    int i, f = 0, rm = z->o->javascript;
    if (is_js(ctx, pdf_dict_get(ctx, h, PDF_NAME(A)), 0)) { f++; if (rm) pdf_dict_del(ctx, h, PDF_NAME(A)); }
    if (is_js(ctx, pdf_dict_gets(ctx, h, "OpenAction"), 0)) { f++; if (rm) pdf_dict_dels(ctx, h, "OpenAction"); }
    for (i = pdf_dict_len(ctx, aa) - 1; i >= 0; i--)
        if (is_js(ctx, pdf_dict_get_val(ctx, aa, i), 0)) { f++; if (rm) pdf_dict_del(ctx, aa, pdf_dict_get_key(ctx, aa, i)); }
    if (rm && aa && pdf_dict_len(ctx, aa) == 0) pdf_dict_del(ctx, h, PDF_NAME(AA));
    z->js_n += f;
    if (rm) z->js_del += f;
}

/* An annotation whose appearance draws text cannot be edited, so a text hit deletes it. */
static int draws_text(fz_context *ctx, pdf_obj *a, const char *sub)
{
    if (!strcmp(sub, "FreeText") || !strcmp(sub, "Stamp")) return 1;
    return pdf_dict_len(ctx, pdf_dict_getl(ctx, a, PDF_NAME(AP), PDF_NAME(N), PDF_NAME(Resources), PDF_NAME(Font), NULL)) > 0;
}

/* The references to a removed file specification (PDF/A-3 associated files) on the catalogue, the pages and their annotations: the same object, or another
 * dictionary that points at the same embedded stream. */
static void drop_af(fz_context *ctx, pdf_document *doc, pdf_obj *fs)
{
    pdf_obj *root = pdf_dict_get(ctx, pdf_trailer(ctx, doc), PDF_NAME(Root));
    int num = pdf_to_num(ctx, fs), ef = pdf_to_num(ctx, pdf_dict_getl(ctx, fs, PDF_NAME(EF), PDF_NAME(F), NULL));
    int p, np = pdf_count_pages(ctx, doc), a, i;
    if (num <= 0 && ef <= 0) return;
    for (p = -1; p < np; p++) {
        pdf_obj *h = p < 0 ? root : pdf_lookup_page_obj(ctx, doc, p), *an = p < 0 ? NULL : pdf_dict_get(ctx, h, PDF_NAME(Annots));
        for (a = -1; a < pdf_array_len(ctx, an); a++) {
            pdf_obj *holder = a < 0 ? h : pdf_array_get(ctx, an, a), *af = pdf_dict_get(ctx, holder, PDF_NAME(AF));
            for (i = pdf_array_len(ctx, af) - 1; i >= 0; i--) {
                pdf_obj *el = pdf_array_get(ctx, af, i);
                if ((num > 0 && pdf_to_num(ctx, el) == num) || (ef > 0 && pdf_to_num(ctx, pdf_dict_getl(ctx, el, PDF_NAME(EF), PDF_NAME(F), NULL)) == ef)) pdf_array_delete(ctx, af, i);
            }
            if (af && pdf_is_array(ctx, af) && pdf_array_len(ctx, af) == 0) pdf_dict_del(ctx, holder, PDF_NAME(AF));
        }
    }
}

/* ------------------------------------------------------------------ pages: annotations, links, file attachments, page-level JavaScript */

static void san_page(fz_context *ctx, mk_session *s, mk_san *z, int pg)
{
    const mk_sanitize_opts *o = z->o;
    pdf_obj *po = pdf_lookup_page_obj(ctx, s->pdf, pg), *arr = pdf_dict_get(ctx, po, PDF_NAME(Annots));
    int n = pdf_array_len(ctx, arr), i, j, nrem = 0, *idx = z->ix, m;
    unsigned char *del = NULL;
    int *gone = NULL;
    char *rich = NULL;
    fz_var(del); fz_var(gone); fz_var(rich);
    js_scan(ctx, z, po);
    if (o->attachments) pdf_dict_del(ctx, po, PDF_NAME(AF));
    if (n == 0) return;
    fz_try(ctx) {
        del = (unsigned char *)fz_calloc(ctx, (size_t)n, 1);
        gone = (int *)fz_calloc(ctx, (size_t)n, sizeof *gone);
        for (i = 0; i < n; i++) {
            pdf_obj *a = pdf_array_get(ctx, arr, i);
            const char *sub;
            int link, widget, popup, fa;
            char key[48], w[48];
            if (!pdf_is_dict(ctx, a)) continue;
            sub = pdf_dict_get_name(ctx, a, PDF_NAME(Subtype));
            link = !strcmp(sub, "Link"); widget = !strcmp(sub, "Widget"); popup = !strcmp(sub, "Popup"); fa = !strcmp(sub, "FileAttachment");
            js_scan(ctx, z, a);
            if (widget) { z->fm_n++; continue; }                                        /* form fields: san_field and the flatten step */
            if (!link && pdf_dict_get(ctx, a, PDF_NAME(T))) z->au_n++;
            if (!link && !popup && !fa) z->cm_n++;
            if (fa) z->at_n++;
            if (o->n_targets) {
                if (link) {
                    if ((m = tmatch(z, mkw(w, "link", "uri"), pg, pdf_to_num(ctx, a), tstr(ctx, pdf_dict_getl(ctx, a, PDF_NAME(A), PDF_NAME(URI), NULL)), idx, z->nix)) > 0) { del[i] = 1; credit(z, idx, m, "link deleted"); }
                } else {
                    const char *body = tstr(ctx, pdf_dict_get(ctx, a, PDF_NAME(Contents)));
                    rich = mk_rich_text(ctx, a);
                    if (fa) {
                        pdf_obj *fs = pdf_dict_get(ctx, a, PDF_NAME(FS));
                        const char *fn = tstr(ctx, pdf_dict_get(ctx, fs, PDF_NAME(UF)));
                        if (!fn) fn = tstr(ctx, pdf_dict_get(ctx, fs, PDF_NAME(F)));
                        m = tmatch(z, mkw(w, "attachment", "file"), pg, pdf_to_num(ctx, fs), fn, idx, z->nix);
                        m += tmatch(z, mkw(w, "attachment", "description"), pg, pdf_to_num(ctx, fs), tstr(ctx, pdf_dict_get(ctx, fs, PDF_NAME(Desc))), idx + m, z->nix - m);
                        if (m > 0) { del[i] = 1; credit(z, idx, m, "attachment removed"); }
                    }
                    snprintf(key, sizeof key, "%s:contents", sub);
                    if ((m = tmatch(z, mkw(w, "annotation", key), pg, pdf_to_num(ctx, a), body, idx, z->nix)) > 0) {          /* a hit in an annotation that goes anyway is still applied */
                        if (del[i]) credit(z, idx, m, "annotation deleted");
                        else if (draws_text(ctx, a, sub)) { del[i] = 1; credit(z, idx, m, "annotation deleted"); }
                        else {
                            char *r = scrub_text(z, idx, m, body);
                            if (r) { pdf_dict_put_text_string(ctx, a, PDF_NAME(Contents), r); free(r); }
                            pdf_dict_del(ctx, a, PDF_NAME(RC));                           /* the rich-text copy of the same words */
                            credit(z, idx, m, "text replaced");
                        }
                    }
                    snprintf(key, sizeof key, "%s:author", sub);
                    if ((m = tmatch(z, mkw(w, "annotation", key), pg, pdf_to_num(ctx, a), tstr(ctx, pdf_dict_get(ctx, a, PDF_NAME(T))), idx, z->nix)) > 0) {
                        if (!del[i]) { pdf_dict_del(ctx, a, PDF_NAME(T)); z->au_del++; }
                        credit(z, idx, m, del[i] ? "annotation deleted" : "author deleted");
                    }
                    snprintf(key, sizeof key, "%s:subject", sub);                         /* 1.0.1 */
                    body = tstr(ctx, pdf_dict_get(ctx, a, PDF_NAME(Subj)));
                    if ((m = tmatch(z, mkw(w, "annotation", key), pg, pdf_to_num(ctx, a), body, idx, z->nix)) > 0) {
                        if (!del[i]) { char *r = scrub_text(z, idx, m, body); if (r) { pdf_dict_put_text_string(ctx, a, PDF_NAME(Subj), r); free(r); } }
                        credit(z, idx, m, del[i] ? "annotation deleted" : "text replaced");
                    }
                    snprintf(key, sizeof key, "%s:richtext", sub);                        /* 1.0.1: rich was read at the top, because a hit in /Contents deletes /RC */
                    if (rich && (m = tmatch(z, mkw(w, "annotation", key), pg, pdf_to_num(ctx, a), rich, idx, z->nix)) > 0) {
                        if (!del[i] && draws_text(ctx, a, sub)) del[i] = 1;
                        else if (!del[i]) pdf_dict_del(ctx, a, PDF_NAME(RC));
                        credit(z, idx, m, del[i] ? "annotation deleted" : "rich text deleted");
                    }
                    free(rich); rich = NULL;
                }
            }
            if (fa && o->attachments) del[i] = 1;
            if (!link && !fa && o->comments == MK_SAN_COMMENTS_REMOVE) del[i] = 1;      /* every comment and markup, popups included */
            if (o->attachments) pdf_dict_del(ctx, a, PDF_NAME(AF));
            if (o->annot_authors && !del[i] && !link && pdf_dict_get(ctx, a, PDF_NAME(T))) { pdf_dict_del(ctx, a, PDF_NAME(T)); z->au_del++; }
        }
        for (i = 0; i < n; i++) if (del[i]) {                                           /* a removed annotation takes its popup with it (B11) */
            int pn = pdf_to_num(ctx, pdf_dict_get(ctx, pdf_array_get(ctx, arr, i), PDF_NAME(Popup)));
            if (pn > 0) for (j = 0; j < n; j++) if (pdf_to_num(ctx, pdf_array_get(ctx, arr, j)) == pn) del[j] = 1;
        }
        for (i = n - 1; i >= 0; i--) if (del[i]) {
            pdf_obj *a = pdf_array_get(ctx, arr, i);
            const char *sub = pdf_dict_get_name(ctx, a, PDF_NAME(Subtype));
            if (!strcmp(sub, "FileAttachment")) z->at_del++;
            else if (strcmp(sub, "Link") && strcmp(sub, "Popup")) z->cm_del++;
            if (o->annot_authors && pdf_dict_get(ctx, a, PDF_NAME(T))) z->au_del++;
            if (pdf_to_num(ctx, a) > 0) gone[nrem++] = pdf_to_num(ctx, a);
            scrub_dict(ctx, a);
            pdf_array_delete(ctx, arr, i);
        }
        if (nrem > 0) {
            for (i = 0; i < pdf_array_len(ctx, arr); i++) {                             /* replies and parents that pointed at a removed annotation */
                pdf_obj *a = pdf_array_get(ctx, arr, i);
                static const char *const refs[] = { "IRT", "Popup" };
                for (j = 0; j < 2; j++) {
                    int r = pdf_to_num(ctx, pdf_dict_gets(ctx, a, refs[j])), k;
                    for (k = 0; k < nrem && r > 0; k++) if (gone[k] == r) { pdf_dict_dels(ctx, a, refs[j]); if (j == 0) pdf_dict_dels(ctx, a, "RT"); break; }
                }
            }
            if (pdf_array_len(ctx, arr) == 0) pdf_dict_del(ctx, po, PDF_NAME(Annots));
            mk_mark_changed(s, pg);
        }
    }
    fz_always(ctx) { fz_free(ctx, del); fz_free(ctx, gone); free(rich); }
    fz_catch(ctx) fz_rethrow(ctx);
}

/* ------------------------------------------------------------------ form fields */

static void blank_ap(fz_context *ctx, pdf_document *doc, pdf_obj *w)
{
    pdf_obj *n = pdf_dict_getl(ctx, w, PDF_NAME(AP), PDF_NAME(N), NULL);
    fz_buffer *b;
    if (!pdf_is_stream(ctx, n)) return;
    b = fz_new_buffer(ctx, 0);
    fz_try(ctx) pdf_update_stream(ctx, doc, n, b, 0);
    fz_always(ctx) fz_drop_buffer(ctx, b);
    fz_catch(ctx) fz_rethrow(ctx);
}

static void drop_value(fz_context *ctx, pdf_obj *f) { pdf_dict_del(ctx, f, PDF_NAME(V)); pdf_dict_del(ctx, f, PDF_NAME(DV)); pdf_dict_del(ctx, f, PDF_NAME(RV)); pdf_dict_del(ctx, f, PDF_NAME(I)); }

/* The value goes and the widgets of the field draw nothing (an appearance cannot be left behind: it would show the old text). */
static void blank_field(fz_context *ctx, pdf_document *doc, pdf_obj *f)
{
    pdf_obj *kids = pdf_dict_get(ctx, f, PDF_NAME(Kids));
    int k;
    drop_value(ctx, f);
    if (pdf_name_eq(ctx, pdf_dict_get(ctx, f, PDF_NAME(Subtype)), PDF_NAME(Widget))) blank_ap(ctx, doc, f);
    for (k = 0; k < pdf_array_len(ctx, kids); k++) {
        pdf_obj *kid = pdf_array_get(ctx, kids, k);
        if (!pdf_is_dict(ctx, kid) || pdf_dict_get(ctx, kid, PDF_NAME(T))) continue;     /* a kid with its own name is a field, walked on its own */
        drop_value(ctx, kid);
        blank_ap(ctx, doc, kid);
    }
}

/* 1.1: what the marks of the list say about one field. A hit in the value or in its rich text clears the field with every copy of the value, one in the default value takes that one away, and in the
 * tooltip and in the choices of a list only the words go. */
typedef struct { mk_san *z; const char *name; int obj, value, deflt; } san_fv;

static void san_field_text(fz_context *ctx, void *arg, const char *place, const char *text)
{
    san_fv *a = (san_fv *)arg;
    char w[48];
    int m = tmatch(a->z, mkw(w, place, a->name ? a->name : ""), -1, a->obj, text, a->z->ix, a->z->nix), v = !strcmp(place, "form") || !strcmp(place, "form-richtext"), dv = !strcmp(place, "form-default");
    (void)ctx;
    if (m <= 0) return;
    credit(a->z, a->z->ix, m, v ? "value cleared" : dv ? "default value deleted" : "text replaced");
    a->value |= v; a->deflt |= dv;
}

/* The string v, or each string of the array v, without the words that were marked at this place; NULL when it stays as it is. */
static pdf_obj *san_words(fz_context *ctx, mk_san *z, pdf_obj *v, const char *w, int obj, int depth)
{
    int i, m, *idx = z->ix;
    if (pdf_is_array(ctx, v)) {
        for (i = 0; depth < 3 && i < pdf_array_len(ctx, v); i++) { pdf_obj *nw = san_words(ctx, z, pdf_array_get(ctx, v, i), w, obj, depth + 1); if (nw) pdf_array_put_drop(ctx, v, i, nw); }
        return NULL;
    }
    if ((m = tmatch(z, w, -1, obj, tstr(ctx, v), idx, z->nix)) > 0) {
        char *r = scrub_text(z, idx, m, tstr(ctx, v));
        pdf_obj *nw = NULL;
        fz_var(nw);
        fz_try(ctx) if (r) nw = pdf_new_text_string(ctx, r);
        fz_always(ctx) free(r);
        fz_catch(ctx) fz_rethrow(ctx);
        return nw;
    }
    return NULL;
}

static void san_field(fz_context *ctx, mk_san *z, pdf_document *doc, pdf_obj *f, int depth, mk_objset *met)
{
    pdf_obj *kids;
    const char *name;
    int k, *idx = z->ix, m;
    char w[48];
    if (!pdf_is_dict(ctx, f) || depth > MK_NP_DEPTH || !mk_objset_new_obj(ctx, met, f)) return;
    js_scan(ctx, z, f);
    name = tstr(ctx, pdf_dict_get(ctx, f, PDF_NAME(T)));
    if (z->o->n_targets) {
        san_fv a = { z, name, pdf_to_num(ctx, f), 0, 0 };
        static const struct { pdf_obj *key; const char *place; } words[] = { { PDF_NAME(TU), "form-tooltip" }, { PDF_NAME(Opt), "form-option" } };
        fz_try(ctx) mk_field_texts(ctx, f, san_field_text, &a);
        fz_catch(ctx) fz_report_error(ctx);                                             /* the scan says that this field could not be read */
        if (a.value) { blank_field(ctx, doc, f); z->fm_blank++; }
        else if (a.deflt) pdf_dict_del(ctx, f, PDF_NAME(DV));
        for (k = 0; k < 2; k++) {
            pdf_obj *nw = san_words(ctx, z, pdf_dict_get(ctx, f, words[k].key), mkw(w, words[k].place, name ? name : ""), a.obj, 0);
            if (nw) pdf_dict_put_drop(ctx, f, words[k].key, nw);
        }
        if ((m = tmatch(z, mkw(w, "form-name", ""), -1, pdf_to_num(ctx, f), name, idx, z->nix)) > 0) {
            char *r = scrub_text(z, idx, m, name);
            if (r) { pdf_dict_put_text_string(ctx, f, PDF_NAME(T), r); free(r); }
            credit(z, idx, m, "name replaced");
        }
    }
    kids = pdf_dict_get(ctx, f, PDF_NAME(Kids));
    for (k = 0; k < pdf_array_len(ctx, kids); k++) san_field(ctx, z, doc, pdf_array_get(ctx, kids, k), depth + 1, met);
}

/* ------------------------------------------------------------------ bookmarks */

typedef struct { pdf_obj *first, *last; int vis; } chain;

static int title_hit(fz_context *ctx, const mk_san *z, pdf_obj *item)
{
    int idx[1];
    char w[48];
    return tmatch(z, mkw(w, "outline", "title"), -1, pdf_to_num(ctx, item), tstr(ctx, pdf_dict_get(ctx, item, PDF_NAME(Title))), idx, 1) > 0;
}

/* Rebuilds one sibling chain without the bookmarks that carry a hit: their children take their place. The rest of the structure (/Parent, /Prev, /Next,
 * /First, /Last, /Count with the open or closed sign of each entry) is rewritten for what is left, as mk_pages.c does for pruned pages; an entry that was met before ends its chain. */
static void ol_prune(fz_context *ctx, mk_san *z, pdf_obj *parent, pdf_obj *first, int depth, mk_objset *met, chain *out)
{
    pdf_obj *item = pdf_keep_obj(ctx, first), *next = NULL;
    fz_var(item); fz_var(next);
    fz_try(ctx) {
        while (item && mk_objset_new_obj(ctx, met, item)) {
            int open = pdf_dict_get_int(ctx, item, PDF_NAME(Count)) > 0;
            pdf_obj *sub_first = pdf_dict_get(ctx, item, PDF_NAME(First));
            next = pdf_keep_obj(ctx, pdf_dict_get(ctx, item, PDF_NAME(Next)));
            if (title_hit(ctx, z, item)) {
                z->bm_del++;
                if (sub_first && depth < 40) ol_prune(ctx, z, parent, sub_first, depth + 1, met, out);
                scrub_dict(ctx, item);
            } else {
                chain sub = { NULL, NULL, 0 };
                fz_var(sub);
                fz_try(ctx) {
                    if (sub_first && depth < 40) ol_prune(ctx, z, item, sub_first, depth + 1, met, &sub);
                    if (sub.first) {
                        pdf_dict_put(ctx, item, PDF_NAME(First), sub.first); pdf_dict_put(ctx, item, PDF_NAME(Last), sub.last);
                        pdf_dict_put_int(ctx, item, PDF_NAME(Count), open ? sub.vis : -sub.vis);
                    } else { pdf_dict_del(ctx, item, PDF_NAME(First)); pdf_dict_del(ctx, item, PDF_NAME(Last)); pdf_dict_del(ctx, item, PDF_NAME(Count)); }
                    pdf_dict_put(ctx, item, PDF_NAME(Parent), parent);
                    if (out->last) { pdf_dict_put(ctx, out->last, PDF_NAME(Next), item); pdf_dict_put(ctx, item, PDF_NAME(Prev), out->last); }
                    else pdf_dict_del(ctx, item, PDF_NAME(Prev));
                    if (!out->first) out->first = pdf_keep_obj(ctx, item);
                    pdf_drop_obj(ctx, out->last);
                    out->last = pdf_keep_obj(ctx, item);
                    out->vis += 1 + (open && sub.first ? sub.vis : 0);
                }
                fz_always(ctx) { pdf_drop_obj(ctx, sub.first); pdf_drop_obj(ctx, sub.last); }
                fz_catch(ctx) fz_rethrow(ctx);
            }
            pdf_drop_obj(ctx, item);
            item = next;
            next = NULL;
        }
        if (out->last) pdf_dict_del(ctx, out->last, PDF_NAME(Next));
    }
    fz_always(ctx) { pdf_drop_obj(ctx, item); pdf_drop_obj(ctx, next); }
    fz_catch(ctx) fz_rethrow(ctx);
}

static void san_outline(fz_context *ctx, mk_san *z, pdf_document *doc)
{
    const mk_sanitize_opts *o = z->o;
    pdf_obj *root = pdf_dict_get(ctx, pdf_trailer(ctx, doc), PDF_NAME(Root)), *ol = pdf_dict_get(ctx, root, PDF_NAME(Outlines)), *stack[32], *it;
    int depth = 0, matched = 0, edit = o->bookmarks == MK_SAN_BM_KEEP, *idx = z->ix, m;
    char w[48];
    mk_objset met = { NULL, 0 };
    if (!ol) return;
    fz_var(met);
    fz_try(ctx) for (it = pdf_dict_get(ctx, ol, PDF_NAME(First)); it; ) {         /* one walk: count, JavaScript, the hits */
        const char *title;
        pdf_obj *kid, *next;
        if (!mk_objset_new_obj(ctx, &met, it)) { it = depth > 0 ? pdf_dict_get(ctx, stack[--depth], PDF_NAME(Next)) : NULL; continue; }     /* 1.0.1: a chain that runs back into itself ends here */
        title = tstr(ctx, pdf_dict_get(ctx, it, PDF_NAME(Title)));
        z->bm_n++;
        js_scan(ctx, z, it);
        if (o->n_targets && (m = tmatch(z, mkw(w, "outline", "title"), -1, pdf_to_num(ctx, it), title, idx, z->nix)) > 0) {
            credit(z, idx, m, edit ? "text replaced" : "bookmark removed");
            if (edit) {
                char *r = scrub_text(z, idx, m, title);
                if (r) { pdf_dict_put_text_string(ctx, it, PDF_NAME(Title), r); free(r); }
                z->bm_edit++;
            } else matched++;
        }
        kid = pdf_dict_get(ctx, it, PDF_NAME(First));
        if (kid && depth < 31) { stack[depth++] = it; it = kid; continue; }
        for (;;) {
            next = pdf_dict_get(ctx, it, PDF_NAME(Next));
            if (next) { it = next; break; }
            if (depth == 0) { it = NULL; break; }
            it = stack[--depth];
        }
    }
    fz_always(ctx) mk_objset_drop(ctx, &met);
    fz_catch(ctx) fz_rethrow(ctx);
    if (o->bookmarks == MK_SAN_BM_ALL) { pdf_dict_del(ctx, root, PDF_NAME(Outlines)); z->bm_del = z->bm_n; }
    else if (o->bookmarks == MK_SAN_BM_HITS && matched > 0) {
        chain top = { NULL, NULL, 0 };
        fz_var(top);
        fz_try(ctx) {
            ol_prune(ctx, z, ol, pdf_dict_get(ctx, ol, PDF_NAME(First)), 0, &met, &top);
            if (top.first) { pdf_dict_put(ctx, ol, PDF_NAME(First), top.first); pdf_dict_put(ctx, ol, PDF_NAME(Last), top.last); pdf_dict_put_int(ctx, ol, PDF_NAME(Count), top.vis); }
            else pdf_dict_del(ctx, root, PDF_NAME(Outlines));
        }
        fz_always(ctx) { pdf_drop_obj(ctx, top.first); pdf_drop_obj(ctx, top.last); mk_objset_drop(ctx, &met); }
        fz_catch(ctx) fz_rethrow(ctx);
    }
}

/* ------------------------------------------------------------------ page label prefixes (carried item C24, WP-2.3) */

/* A target at "pagelabel:prefix" (mk_pii.c np_labels): the matched text of the prefix is replaced by "***", the numbering style stays ("***-1"). */
static void san_labels(fz_context *ctx, mk_san *z, pdf_obj *node, int depth, mk_objset *met)
{
    pdf_obj *nums, *kids;
    int k, n, *idx = z->ix, m;
    char w[48];
    if (!pdf_is_dict(ctx, node) || depth > MK_NP_DEPTH || !mk_objset_new_obj(ctx, met, node)) return;
    nums = pdf_dict_get(ctx, node, PDF_NAME(Nums));
    n = pdf_array_len(ctx, nums);
    for (k = 0; k + 1 < n; k += 2) {
        pdf_obj *lab = pdf_array_get(ctx, nums, k + 1);
        const char *pre = tstr(ctx, pdf_dict_get(ctx, lab, PDF_NAME(P)));
        if ((m = tmatch(z, mkw(w, "pagelabel", "prefix"), -1, pdf_to_num(ctx, lab), pre, idx, z->nix)) > 0) {
            char *r = scrub_text(z, idx, m, pre);
            if (r) { pdf_dict_put_text_string(ctx, lab, PDF_NAME(P), r); free(r); }
            credit(z, idx, m, "text replaced");
        }
    }
    kids = pdf_dict_get(ctx, node, PDF_NAME(Kids));
    n = pdf_array_len(ctx, kids);
    for (k = 0; k < n; k++) san_labels(ctx, z, pdf_array_get(ctx, kids, k), depth + 1, met);
}

/* ------------------------------------------------------------------ embedded files (name tree) */

static void san_files(fz_context *ctx, mk_san *z, pdf_document *doc, pdf_obj *node, int depth, mk_objset *met, int *left)
{
    pdf_obj *names, *kids;
    int k, n, *idx = z->ix, m;
    char w[48];
    if (!pdf_is_dict(ctx, node) || depth > MK_NP_DEPTH || !mk_objset_new_obj(ctx, met, node)) return;
    names = pdf_dict_get(ctx, node, PDF_NAME(Names));
    for (n = pdf_array_len(ctx, names), k = (n & ~1) - 2; k >= 0; k -= 2) {
        pdf_obj *fsref = pdf_array_get(ctx, names, k + 1), *fs = fsref;
        const char *nm = tstr(ctx, pdf_dict_get(ctx, fs, PDF_NAME(UF))), *key = tstr(ctx, pdf_array_get(ctx, names, k));
        int hit;
        if (!nm) nm = tstr(ctx, pdf_dict_get(ctx, fs, PDF_NAME(F)));
        z->at_n++;
        m = tmatch(z, mkw(w, "attachment", "file"), -1, pdf_to_num(ctx, fs), nm, idx, z->nix);
        m += tmatch(z, mkw(w, "attachment", "description"), -1, pdf_to_num(ctx, fs), tstr(ctx, pdf_dict_get(ctx, fs, PDF_NAME(Desc))), idx + m, z->nix - m);
        m += tmatch(z, mkw(w, "attachment", "name"), -1, pdf_to_num(ctx, fs), key, idx + m, z->nix - m);
        hit = m > 0;
        if (hit) {
            credit(z, idx, m, "attachment removed");
            pdf_array_delete(ctx, names, k + 1); pdf_array_delete(ctx, names, k);
            drop_af(ctx, doc, fsref);
            z->at_del++;
        } else (*left)++;
    }
    kids = pdf_dict_get(ctx, node, PDF_NAME(Kids));
    for (k = 0; k < pdf_array_len(ctx, kids); k++) san_files(ctx, z, doc, pdf_array_get(ctx, kids, k), depth + 1, met, left);
}

/* ------------------------------------------------------------------ Info, XMP */

static void san_info(fz_context *ctx, mk_san *z, pdf_document *doc)
{
    pdf_obj *tr = pdf_trailer(ctx, doc), *info = pdf_dict_get(ctx, tr, PDF_NAME(Info));
    int i, *idx = z->ix, m;
    char w[48], kb[48];
    if (!pdf_is_dict(ctx, info)) return;
    z->info_n = pdf_dict_len(ctx, info);
    for (i = z->info_n - 1; i >= 0; i--) {
        int kill;
        snprintf(kb, sizeof kb, "%s", pdf_to_name(ctx, pdf_dict_get_key(ctx, info, i)));
        m = tmatch(z, mkw(w, "info", kb), -1, 0, tstr(ctx, pdf_dict_get_val(ctx, info, i)), idx, z->nix);
        kill = m > 0 || z->o->info == MK_SAN_INFO_ALL ||
               (z->o->info == MK_SAN_INFO_SHARE && (!strcmp(kb, "Author") || !strcmp(kb, "Subject") || !strcmp(kb, "Keywords")));
        if (!kill) continue;
        if (m > 0) credit(z, idx, m, "field deleted");
        pdf_dict_dels(ctx, info, kb);
        z->info_del++;
    }
    for (i = 0; i < pdf_dict_len(ctx, info) && z->nleft < 16; i++) snprintf(z->left[z->nleft++], sizeof z->left[0], "%s", pdf_to_name(ctx, pdf_dict_get_key(ctx, info, i)));
    if (z->o->info == MK_SAN_INFO_ALL && pdf_dict_len(ctx, info) == 0) pdf_dict_del(ctx, tr, PDF_NAME(Info));
}

static void san_xmp(fz_context *ctx, mk_san *z, pdf_obj *root)
{
    pdf_obj *md = pdf_dict_get(ctx, root, PDF_NAME(Metadata));
    int kill = z->o->xmp, *idx = z->ix, m;
    if (!md) return;
    z->xmp_n = 1;
    if (z->o->n_targets) {
        fz_buffer *b = NULL;
        fz_var(b); fz_var(kill);
        fz_try(ctx) {
            unsigned char *d = NULL;
            size_t n = 0;
            b = pdf_load_stream(ctx, md);
            n = fz_buffer_storage(ctx, b, &d);
            if (d && n && n < MK_XMP_MAX) {                                             /* the packet as text, as the scan read it */
                char *t = (char *)malloc(n + 1);
                if (t) {
                    memcpy(t, d, n); t[n] = '\0';
                    if ((m = tmatch(z, "xmp", -1, 0, t, idx, z->nix)) > 0) { credit(z, idx, m, "packet deleted"); kill = 1; }
                    free(t);
                }
            }
        }
        fz_always(ctx) fz_drop_buffer(ctx, b);
        fz_catch(ctx) { }                                                                /* an unreadable packet is not a match; the option decides */
    }
    if (kill) { pdf_dict_del(ctx, root, PDF_NAME(Metadata)); z->xmp_del = 1; }
}

/* ------------------------------------------------------------------ the run */

static void bake_check(fz_context *ctx, pdf_document *doc, int annots, int widgets)
{
    int i, n = pdf_count_pages(ctx, doc);
    for (i = 0; i < n; i++) {
        pdf_obj *arr = pdf_dict_get(ctx, pdf_lookup_page_obj(ctx, doc, i), PDF_NAME(Annots));
        int k, c = pdf_array_len(ctx, arr);
        for (k = 0; k < c; k++) {
            const char *st = pdf_dict_get_name(ctx, pdf_array_get(ctx, arr, k), PDF_NAME(Subtype));
            int wd = !strcmp(st, "Widget");
            if (strcmp(st, "Link") && ((wd && widgets) || (!wd && annots))) fz_throw(ctx, FZ_ERROR_ARGUMENT, "page %d still has a %s after flattening", i + 1, st);
        }
    }
}

static int is_standard_catalog_key(const char *k)
{
    static const char *const keep[] = {
        "Type", "Version", "Extensions", "Pages", "PageLayout", "PageMode", "ViewerPreferences",
        "Outlines", "AcroForm", "Names", "Dests", "OpenAction", "AA", "OCProperties", "Lang",
        "NeedsRendering", "Permissions", "Perms", "Legal", "Requirements", "AF",
        "Metadata", "PageLabels", "StructTreeRoot", "MarkInfo", "PieceInfo"
    };
    size_t i;
    for (i = 0; i < sizeof keep / sizeof *keep; i++) if (strcmp(k, keep[i]) == 0) return 1;
    return 0;
}

/* WP-4.F (C154, R12): the keys of a page dictionary that ISO 32000-1 (table 30) and ISO 32000-2 define. Every other key is private data that no reader needs to draw the page. */
static int is_standard_page_key(const char *k)
{
    static const char *const keep[] = {
        "Type", "Parent", "LastModified", "Resources", "MediaBox", "CropBox", "BleedBox", "TrimBox", "ArtBox", "BoxColorInfo", "Contents", "Rotate", "Group", "Thumb", "B", "Dur",
        "Trans", "Annots", "AA", "Metadata", "PieceInfo", "StructParents", "ID", "PZ", "SeparationInfo", "Tabs", "TemplateInstantiated", "PresSteps", "UserUnit", "VP",
        "AF", "OutputIntents", "DPart"
    };
    size_t i;
    for (i = 0; i < sizeof keep / sizeof *keep; i++) if (strcmp(k, keep[i]) == 0) return 1;
    return 0;
}

static void san_full_extras(fz_context *ctx, pdf_document *doc, const mk_sanitize_opts *o, pdf_obj *root)
{
    if (o->page_labels) pdf_dict_del(ctx, root, PDF_NAME(PageLabels));
    if (o->extra_catalog) {
        int i;
        pdf_obj *names;
        pdf_dict_dels(ctx, root, "Threads");
        pdf_dict_dels(ctx, root, "OutputIntents");
        pdf_dict_dels(ctx, root, "SpiderInfo");
        pdf_dict_dels(ctx, root, "Collection");
        for (i = pdf_dict_len(ctx, root) - 1; i >= 0; i--) {
            const char *kn = pdf_to_name(ctx, pdf_dict_get_key(ctx, root, i));
            if (kn && kn[0] && !is_standard_catalog_key(kn)) pdf_dict_dels(ctx, root, kn);
        }
        names = pdf_dict_get(ctx, root, PDF_NAME(Names));
        if (names && pdf_is_dict(ctx, names) && pdf_dict_len(ctx, names) == 0) pdf_dict_del(ctx, root, PDF_NAME(Names));
        {                                                                           /* WP-4.F: the same for the dictionary of every page */
            int np = pdf_count_pages(ctx, doc), pi;
            for (pi = 0; pi < np; pi++) {
                pdf_obj *pg = pdf_lookup_page_obj(ctx, doc, pi);
                for (i = pg ? pdf_dict_len(ctx, pg) - 1 : -1; i >= 0; i--) {
                    const char *kn = pdf_to_name(ctx, pdf_dict_get_key(ctx, pg, i));
                    if (kn && kn[0] && !is_standard_page_key(kn)) pdf_dict_dels(ctx, pg, kn);
                }
            }
        }
    }
    if (o->regen_id && !doc->crypt) {
        /* WP-4.G (RR-5): fresh random bytes (MuPDF's fz_memrnd, a ChaCha20 stream seeded from the operating system). The /ID used to be a hash of the page count, the xref length
         * and the OLD /ID, which let anyone holding a guess of what the old /ID carried (a number in the title, an identifier) confirm it by recomputing the hash. Nothing of the
         * old /ID, of the removed content or of the output goes into it now, so there is nothing to test a guess against. */
        pdf_obj *tr = pdf_trailer(ctx, doc), *arr;
        unsigned char rnd[32];
        fz_memrnd(ctx, rnd, (int)sizeof rnd);
        arr = pdf_new_array(ctx, doc, 2);
        pdf_array_push_drop(ctx, arr, pdf_new_string(ctx, (const char *)rnd, 16));
        pdf_array_push_drop(ctx, arr, pdf_new_string(ctx, (const char *)rnd + 16, 16));
        pdf_dict_put_drop(ctx, tr, PDF_NAME(ID), arr);
    }
}

/* The form fields (left is NULL), or the page labels and the attachments: a walk that meets each object of its tree once (1.1). */
static void san_trees(fz_context *ctx, mk_san *z, pdf_document *doc, pdf_obj *root, pdf_obj *files, int *left)
{
    pdf_obj *fl = left ? NULL : pdf_dict_getl(ctx, root, PDF_NAME(AcroForm), PDF_NAME(Fields), NULL);
    mk_objset met = { NULL, 0 };
    int k;
    fz_var(met);
    fz_try(ctx) {
        for (k = 0; k < pdf_array_len(ctx, fl); k++) san_field(ctx, z, doc, pdf_array_get(ctx, fl, k), 0, &met);
        if (left && z->o->n_targets) { san_labels(ctx, z, pdf_dict_get(ctx, root, PDF_NAME(PageLabels)), 0, &met); mk_objset_drop(ctx, &met); }
        if (left) san_files(ctx, z, doc, files, 0, &met, left);
    }
    fz_always(ctx) mk_objset_drop(ctx, &met);
    fz_catch(ctx) fz_rethrow(ctx);
}

void mk_san_run(fz_context *ctx, mk_session *s, mk_san *z, const mk_cleanup *prior, int removed_by_marks)
{
    const mk_sanitize_opts *o = z->o;
    pdf_document *doc = s->pdf;
    pdf_obj *root = pdf_dict_get(ctx, pdf_trailer(ctx, doc), PDF_NAME(Root)), *names = pdf_dict_get(ctx, root, PDF_NAME(Names)), *js, *ef = pdf_dict_get(ctx, names, PDF_NAME(EmbeddedFiles));
    int i, np = pdf_count_pages(ctx, doc), left = 0, ff = o->forms == MK_SAN_FORMS_FLATTEN;
    z->ly_n = pdf_count_layers(ctx, doc);
    for (i = 0; i < z->ly_n; i++) if (!pdf_layer_is_enabled(ctx, doc, i)) z->ly_hidden++;
    z->rev_n = pdf_count_versions(ctx, doc);
    if (prior) z->prior = *prior;
    z->marks_removed = removed_by_marks;
    js_scan(ctx, z, root);                                                              /* catalogue: /OpenAction, /AA; then Names /JavaScript */
    js = pdf_dict_get(ctx, names, PDF_NAME(JavaScript));
    if (js) {
        int c = pdf_array_len(ctx, pdf_dict_get(ctx, js, PDF_NAME(Names))) / 2;
        z->js_n += c > 0 ? c : 1;
        if (o->javascript) { z->js_del += c > 0 ? c : 1; pdf_dict_del(ctx, names, PDF_NAME(JavaScript)); }
    }
    for (i = 0; i < np; i++) san_page(ctx, s, z, i);
    san_trees(ctx, z, doc, root, NULL, NULL);
    if (o->javascript) {                                                                 /* XFA: the form's scripts and a second copy of every field value; Meok shows none of it */
        pdf_obj *af = pdf_dict_get(ctx, root, PDF_NAME(AcroForm));
        if (pdf_dict_get(ctx, af, PDF_NAME(XFA))) { pdf_dict_del(ctx, af, PDF_NAME(XFA)); z->js_n++; z->js_del++; }
    }
    san_outline(ctx, z, doc);
    san_trees(ctx, z, doc, root, ef, &left);
    if (o->attachments) {
        z->at_del += left;
        if (ef) pdf_dict_del(ctx, names, PDF_NAME(EmbeddedFiles));
        pdf_dict_del(ctx, root, PDF_NAME(AF));
    }
    san_info(ctx, z, doc);
    san_xmp(ctx, z, root);
    san_full_extras(ctx, doc, o, root);
    if (o->comments == MK_SAN_COMMENTS_FLATTEN || ff) {                                  /* the flatten of 5.5: pdf_bake_document (it swallows its own errors, so check) */
        int fa = o->comments == MK_SAN_COMMENTS_FLATTEN;
        if ((fa && z->cm_n > 0) || (ff && z->fm_n > 0)) {
            mk_before_bake(ctx, doc, fa, ff);
            pdf_bake_document(ctx, doc, fa, ff);
            bake_check(ctx, doc, fa, ff);
            if (fa) z->cm_flat = z->cm_n;
            if (ff) z->fm_flat = z->fm_n;
            mk_mark_all_changed(s);
        }
    }
    mk_redact_cleanup(ctx, doc, &z->own, o->cleanup);                                    /* 5.4.4, the one implementation; apply = 0 only counts */
}

/* ------------------------------------------------------------------ report */

static void item(mk_json_out *j, const char *id, int count, int removed, int extra, const char *extra_key)
{
    mk_json_begin_object(j);
    mk_json_kstr(j, "id", id);
    mk_json_kstr(j, "status", removed > 0 ? "removed" : count > 0 ? "kept" : "not_present");
    mk_json_kint(j, "count", count);
    mk_json_kint(j, "removed", removed);
    if (extra_key) mk_json_kint(j, extra_key, extra);
    mk_json_end_object(j);
}

/* An annotation, widget or link that the marks removed takes its text with it: the target is done, though this run found nothing to change. */
static int gone_by_marks(const mk_san *z, int i)
{
    const mk_np_target *t = &z->o->targets[i];
    return z->marks_removed > 0 && z->tapp[i] == 0 && (t->location == MK_LOC_ANNOT || t->location == MK_LOC_FORM || (t->location == MK_LOC_ATTACHMENT_NAME && t->page >= 0));
}

void mk_san_report(mk_json_out *j, const mk_san *z)
{
    const mk_sanitize_opts *o = z->o;
    int i, applied = 0, nf = 0;
    const mk_cleanup *p = &z->prior, *w = &z->own;
    int ck = o->cleanup != 0;
    for (i = 0; i < o->n_targets; i++) { if (z->tapp[i] > 0 || gone_by_marks(z, i)) applied++; else nf++; }
    mk_json_begin_object(j);
    mk_json_key(j, "items");
    mk_json_begin_array(j);
    item(j, "info", z->info_n, z->info_del, 0, NULL);
    item(j, "xmp", z->xmp_n, z->xmp_del, 0, NULL);
    item(j, "annotation_authors", z->au_n, z->au_del, 0, NULL);
    item(j, "comments", z->cm_n, z->cm_del + z->cm_flat, z->cm_flat, "flattened");
    item(j, "attachments", z->at_n, z->at_del, 0, NULL);
    item(j, "javascript", z->js_n, z->js_del, 0, NULL);
    item(j, "bookmarks", z->bm_n, z->bm_del, z->bm_edit, "edited");
    item(j, "form_fields", z->fm_n, z->fm_flat, z->fm_blank, "blanked");
    item(j, "hidden_layers", z->ly_hidden, 0, z->ly_n, "layers");                       /* report only (5.5) */
    item(j, "thumbnails", p->thumbs + w->thumbs, p->thumbs + (ck ? w->thumbs : 0), 0, NULL);
    item(j, "structure_tree", p->struct_tree + p->mark_info + w->struct_tree + w->mark_info, p->struct_tree + p->mark_info + (ck ? w->struct_tree + w->mark_info : 0), 0, NULL);
    item(j, "private_data", p->piece_cat + p->piece_pages + p->page_meta + p->last_mod + w->piece_cat + w->piece_pages + w->page_meta + w->last_mod,
         p->piece_cat + p->piece_pages + p->page_meta + p->last_mod + (ck ? w->piece_cat + w->piece_pages + w->page_meta + w->last_mod : 0), 0, NULL);
    item(j, "form_values_unshown", p->form_values + p->xfa + w->form_values + w->xfa, p->form_values + p->xfa + (ck ? w->form_values + w->xfa : 0), 0, NULL);      /* 1.0.1 */
    item(j, "revisions", z->rev_n > 1 ? z->rev_n - 1 : 0, z->rev_n > 1 ? z->rev_n - 1 : 0, 0, NULL);        /* dropped by the full rewrite of every save (4.6) */
    mk_json_end_array(j);
    mk_json_key(j, "info_remaining");
    mk_json_begin_array(j);
    for (i = 0; i < z->nleft; i++) mk_json_str(j, z->left[i]);
    mk_json_end_array(j);
    mk_json_key(j, "targets");
    mk_json_begin_object(j);
    mk_json_kint(j, "given", o->n_targets);
    mk_json_kint(j, "applied", applied);
    mk_json_kint(j, "not_found", nf);
    mk_json_key(j, "list");
    mk_json_begin_array(j);
    for (i = 0; i < o->n_targets && i < 2000; i++) {
        const mk_np_target *t = &o->targets[i];
        mk_json_begin_object(j);
        mk_json_kstr(j, "where", t->where ? t->where : "");
        mk_json_kint(j, "page", t->page < 0 ? -1 : t->page + 1);
        mk_json_kstr(j, "expect_gone", t->normalized && t->normalized[0] ? t->normalized : t->text ? t->text : "");
        mk_json_kint(j, "items", z->tapp[i]);
        mk_json_kstr(j, "action", z->tact[i] ? z->tact[i] : gone_by_marks(z, i) ? "removed with the marked item" : "not found");
        mk_json_end_object(j);
    }
    mk_json_end_array(j);
    mk_json_end_object(j);
    if (z->swept) mk_sweep_stats_json(j, &z->sweep);
    mk_json_key(j, "warnings");
    mk_json_begin_array(j);
    if (nf > 0) { mk_json_begin_object(j); mk_json_kstr(j, "code", "NONPAGE_TARGET_NOT_FOUND"); mk_json_kint(j, "count", nf);
                  mk_json_kstr(j, "message", "A checked hit was not found again in the document, so it was not applied."); mk_json_end_object(j); }
    mk_json_end_array(j);
    mk_json_end_object(j);
}

/* ------------------------------------------------------------------ public */

void mk_sanitize_opts_init(mk_sanitize_opts *o, int profile)
{
    memset(o, 0, sizeof *o);
    if (profile == MK_SAN_SHARE || profile == MK_SAN_FULL) {
        o->info = MK_SAN_INFO_SHARE; o->xmp = o->annot_authors = o->attachments = o->javascript = o->cleanup = MK_SAN_REMOVE;
    }
    if (profile == MK_SAN_FULL) {
        o->info = MK_SAN_INFO_ALL; o->comments = MK_SAN_COMMENTS_REMOVE; o->bookmarks = MK_SAN_BM_ALL; o->forms = MK_SAN_FORMS_FLATTEN;
        o->page_labels = MK_SAN_REMOVE; o->extra_catalog = MK_SAN_REMOVE; o->regen_id = MK_SAN_REMOVE;
    }
}

static void op_sanitize(fz_context *ctx, mk_session *s, void *arg)
{
    mk_san *z = (mk_san *)arg;
    mk_sweep_list l;
    mk_sweep_in in;
    memset(&l, 0, sizeof l);
    mk_san_run(ctx, s, z, NULL, 0);
    fz_try(ctx) {
        if (mk_sweep_list_add_opts(&l, z->o) != 0) fz_throw(ctx, FZ_ERROR_SYSTEM, "out of memory");
        in.strings = (const char *const *)l.s; in.n = l.n; in.plan = z->o->plan;
        mk_sweep_run(ctx, s->pdf, &in, &z->sweep);
        z->swept = 1;
    }
    fz_always(ctx) mk_sweep_list_free(&l);
    fz_catch(ctx) fz_rethrow(ctx);
}

mk_status mk_sanitize(mk_session *s, const mk_sanitize_opts *o, mk_json_out *report)
{
    mk_san *z;
    mk_status st;
    if (!s || !o || !s->pdf || (o->n_targets > 0 && !o->targets)) return MK_E_ARG;
    if (!(z = mk_san_new(o))) return mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory");
    st = mk_run_op(s, "sanitize", op_sanitize, z);
    if (st == MK_OK && report) mk_san_report(report, z);
    mk_san_free(z);
    return st;
}

mk_status mk_np_targets_collect(const mk_hit *hits, const mk_pii_info *info, int n, mk_np_target **out, int *n_out)
{
    mk_np_target *t;
    int i, c = 0;
    if (!out || !n_out || (n > 0 && (!hits || !info))) return MK_E_ARG;
    *out = NULL; *n_out = 0;
    for (i = 0; i < n; i++) if (hits[i].location != MK_LOC_PAGE && hits[i].checked) c++;
    if (c == 0) return MK_OK;
    if (!(t = (mk_np_target *)calloc((size_t)c, sizeof *t))) return MK_E_INTERNAL;
    for (c = 0, i = 0; i < n; i++) {
        if (hits[i].location == MK_LOC_PAGE || !hits[i].checked) continue;
        t[c].location = hits[i].location; t[c].page = hits[i].page; t[c].object = info[i].object; t[c].where = info[i].where; t[c].text = hits[i].text; t[c].normalized = hits[i].normalized;
        c++;
    }
    *out = t; *n_out = c;
    return MK_OK;
}

/* ------------------------------------------------------------------ target lists for the command line */

int mk_np_list_add(mk_np_list *l, int location, int page, int object, const char *where, const char *text, const char *normalized)
{
    mk_np_target *t;
    char *w, *x, *nz;
    if (l->n == l->cap) {
        int nc = l->cap ? l->cap * 2 : 16;
        mk_np_target *nt = (mk_np_target *)realloc(l->t, (size_t)nc * sizeof *nt);
        if (!nt) return -1;
        l->t = nt; l->cap = nc;
    }
    w = (char *)malloc(strlen(where) + 1); x = (char *)malloc(strlen(text) + 1); nz = (char *)malloc(strlen(normalized ? normalized : "") + 1);
    if (!w || !x || !nz) { free(w); free(x); free(nz); return -1; }
    strcpy(w, where); strcpy(x, text); strcpy(nz, normalized ? normalized : "");
    t = &l->t[l->n++];
    t->location = location; t->page = page; t->object = object; t->where = w; t->text = x; t->normalized = nz;
    return 0;
}

void mk_np_list_free(mk_np_list *l)
{
    int i;
    for (i = 0; i < l->n; i++) { free((void *)l->t[i].where); free((void *)l->t[i].text); free((void *)l->t[i].normalized); }
    free(l->t);
    memset(l, 0, sizeof *l);
}

int mk_np_location(const char *name)
{
    static const char *const n[] = { "page", "annotation", "form", "outline", "metadata", "attachment_name" };
    int i;
    for (i = 0; i < 6; i++) if (name && strcmp(name, n[i]) == 0) return i;
    return -1;
}
