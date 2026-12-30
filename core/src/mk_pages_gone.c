/* mk_pages_gone.c: what a removed page leaves behind (1.1).
 *
 * A page is removed by taking it out of the page tree; the full rewrite at the save then leaves out every object that nothing refers to any more. So a page is gone only when nothing
 * that stays leads to it, and a PDF has many places that can: an action behind a button, a comment or a bookmark, the action that follows another one, a list of fields to reset, the
 * catalog's own actions, named pages, the parts of a print job, the structure tree, a resource dictionary that all pages share. One such reference and the "deleted" page is in the
 * file with all its text, and any program that repairs or lists objects shows it.
 *
 * Three steps, all inside the operation of mk_pages_apply:
 *   mk_gone_actions    knows the places that ISO 32000 defines and repairs them with their meaning: an action that led to a removed page goes, what follows it stays, a list loses its
 *                      dead entries, a comment that named the wrong page names its own.
 *   mk_gone_resources  takes the entries out of shared resource dictionaries that only removed pages used (a program that puts one dictionary under every page keeps every picture of the
 *                      file in it). An entry stays unless no content that stays can name it: see there.
 *   mk_gone_cut        does not know any places. It walks over everything that can be reached from the trailer, and a reference that still leads to a removed page, its content, its
 *                      comments or its fields is cut, wherever it is. */
#include <stdlib.h>
#include <string.h>

#include "mk_pages_int.h"

/* ------------------------------------------------------------------ sets of object numbers */

void mk_numset_init(fz_context *ctx, mk_numset *s, int len)
{
    s->bits = (unsigned char *)fz_calloc(ctx, (size_t)len / 8 + 1, 1);
    s->len = len;
}

void mk_numset_drop(fz_context *ctx, mk_numset *s) { fz_free(ctx, s->bits); s->bits = NULL; s->len = 0; }

int mk_numset_has(fz_context *ctx, const mk_numset *s, pdf_obj *o)
{
    int num = pdf_to_num(ctx, o);
    return num > 0 && num < s->len && (s->bits[num >> 3] >> (num & 7) & 1);
}

void mk_numset_add(fz_context *ctx, mk_numset *s, pdf_obj *o)
{
    int num = pdf_to_num(ctx, o);
    if (num > 0 && num < s->len) s->bits[num >> 3] |= (unsigned char)(1 << (num & 7));
}

/* A stack of objects, held while they wait: a damaged object that is read on the way can make the engine read the whole file again. */
typedef struct { pdf_obj **v; int n, cap; } ostack;

static void push(fz_context *ctx, ostack *s, pdf_obj *o)
{
    if (!o) return;
    if (s->n == s->cap) {
        int nc = s->cap ? s->cap * 2 : 256;
        s->v = (pdf_obj **)fz_realloc(ctx, s->v, (size_t)nc * sizeof *s->v);
        s->cap = nc;
    }
    s->v[s->n++] = pdf_keep_obj(ctx, o);
}

static void ostack_drop(fz_context *ctx, ostack *s)
{
    while (s->n > 0) pdf_drop_obj(ctx, s->v[--s->n]);
    fz_free(ctx, s->v);
    s->v = NULL;
    s->cap = 0;
}

/* ------------------------------------------------------------------ what goes */

/* The objects of a page that carry what is on it (its resources are shared more often than not: mk_gone_resources). */
static void page_parts(fz_context *ctx, pdf_obj *page, mk_numset *set, const mk_numset *but)
{
    static pdf_obj *const keys[] = { PDF_NAME(Contents), PDF_NAME(Annots), PDF_NAME(Thumb), PDF_NAME(Metadata), PDF_NAME(PieceInfo) };
    size_t k;
    int i, n;
    for (k = 0; k < sizeof keys / sizeof *keys; k++) {
        pdf_obj *v = pdf_dict_get(ctx, page, keys[k]);
        if (!but || !mk_numset_has(ctx, but, v)) mk_numset_add(ctx, set, v);
        n = pdf_array_len(ctx, v);
        for (i = 0; i < n; i++) {
            pdf_obj *e = pdf_array_get(ctx, v, i), *pop = k == 1 ? pdf_dict_get(ctx, e, PDF_NAME(Popup)) : NULL;
            if (!but || !mk_numset_has(ctx, but, e)) mk_numset_add(ctx, set, e);
            if (pop && (!but || !mk_numset_has(ctx, but, pop))) mk_numset_add(ctx, set, pop);
        }
    }
}

/* Every element of the structure tree. An element holds words of the document itself (/ActualText, /Alt, /E, the title) and leads to its neighbours through /P and /K. */
static void structure_goes(fz_context *ctx, mk_gone *g, pdf_obj *root)
{
    ostack st = { NULL, 0, 0 };
    pdf_obj *o = NULL;
    fz_var(st); fz_var(o);
    fz_try(ctx) {
        push(ctx, &st, root);
        while (st.n > 0) {
            int i, n;
            o = st.v[--st.n];
            if (pdf_is_indirect(ctx, o)) {
                if (mk_numset_has(ctx, &g->gone, o)) { pdf_drop_obj(ctx, o); o = NULL; continue; }
                mk_numset_add(ctx, &g->gone, o);
            }
            n = pdf_array_len(ctx, o);
            for (i = 0; i < n; i++) push(ctx, &st, pdf_array_get(ctx, o, i));
            if (pdf_is_dict(ctx, o) && !pdf_name_eq(ctx, pdf_dict_get(ctx, o, PDF_NAME(Type)), PDF_NAME(OBJR))) push(ctx, &st, pdf_dict_get(ctx, o, PDF_NAME(K)));
            pdf_drop_obj(ctx, o);
            o = NULL;
        }
    }
    fz_always(ctx) { pdf_drop_obj(ctx, o); ostack_drop(ctx, &st); }
    fz_catch(ctx) fz_rethrow(ctx);
}

/* first_dst: page -> its first position in the result, -1 when it is not there; NULL when no page of the document is. A page object that stands in the tree twice goes only when
 * neither of the two is kept. */
void mk_gone_begin(fz_context *ctx, mk_gone *g, pdf_document *pdf, pdf_obj **page, const int *first_dst, int npages, int struct_gone)
{
    mk_numset kept = { NULL, 0 };
    int i;
    memset(g, 0, sizeof *g);
    g->pdf = pdf;
    g->page = page;
    g->npages = npages;
    g->struct_gone = struct_gone;
    g->xlen = pdf_xref_len(ctx, pdf);
    fz_var(kept);
    fz_try(ctx) {
        g->stays = (unsigned char *)fz_calloc(ctx, (size_t)npages + 1, 1);
        g->key_pa = pdf_new_name(ctx, "PA");
        g->key_open = pdf_new_name(ctx, "OpenAction");
        mk_numset_init(ctx, &g->gone, g->xlen);
        mk_numset_init(ctx, &g->judged, g->xlen);
        mk_numset_init(ctx, &g->dead, g->xlen);
        mk_numset_init(ctx, &kept, g->xlen);
        for (i = 0; i < npages; i++) if (first_dst && first_dst[i] >= 0) { g->stays[i] = 1; mk_numset_add(ctx, &kept, page[i]); }
        for (i = 0; i < npages; i++) if (!g->stays[i]) { if (mk_numset_has(ctx, &kept, page[i])) g->stays[i] = 1; else g->ngone++; }
        if (g->ngone > 0) {
            for (i = 0; i < npages; i++) if (g->stays[i]) page_parts(ctx, page[i], &kept, NULL);
            for (i = 0; i < npages; i++) if (!g->stays[i]) {
                if (!mk_numset_has(ctx, &kept, page[i])) mk_numset_add(ctx, &g->gone, page[i]);                 /* in a damaged file one object can be a page and the content of another one */
                page_parts(ctx, page[i], &g->gone, &kept);
            }
            if (struct_gone) structure_goes(ctx, g, pdf_dict_get(ctx, pdf_dict_get(ctx, pdf_trailer(ctx, pdf), PDF_NAME(Root)), PDF_NAME(StructTreeRoot)));
        }
    }
    fz_always(ctx) mk_numset_drop(ctx, &kept);
    fz_catch(ctx) fz_rethrow(ctx);
}

void mk_gone_drop(fz_context *ctx, mk_gone *g)
{
    fz_free(ctx, g->stays);
    pdf_drop_obj(ctx, g->key_pa); pdf_drop_obj(ctx, g->key_open);
    mk_numset_drop(ctx, &g->gone);
    mk_numset_drop(ctx, &g->judged);
    mk_numset_drop(ctx, &g->dead);
    memset(g, 0, sizeof *g);
}

/* ------------------------------------------------------------------ actions */

/* Does a destination lead to a page that goes? (One that leads nowhere is none of our business.) */
static int dest_goes(fz_context *ctx, mk_gone *g, pdf_obj *d)
{
    int depth;
    for (depth = 0; d && depth < 5; depth++) {
        if (pdf_is_array(ctx, d)) return mk_numset_has(ctx, &g->gone, pdf_array_get(ctx, d, 0));
        if (pdf_is_dict(ctx, d)) d = pdf_dict_get(ctx, d, PDF_NAME(D));
        else if (pdf_is_name(ctx, d) || pdf_is_string(ctx, d)) d = pdf_lookup_dest(ctx, g->pdf, d);
        else return 0;
    }
    return 0;
}

/* Takes the entries out of an array (holder's entry key) that go. Returns how many stay, -1 when none had to go. */
static int thin_list(fz_context *ctx, mk_gone *g, pdf_obj *holder, pdf_obj *key)
{
    pdf_obj *a = pdf_dict_get(ctx, holder, key), *b;
    int i, n = pdf_array_len(ctx, a), k = 0;
    for (i = 0; i < n; i++) k += !mk_numset_has(ctx, &g->gone, pdf_array_get(ctx, a, i));
    if (k == n) return -1;
    b = pdf_new_array(ctx, g->pdf, k);
    fz_try(ctx) {
        for (i = 0; i < n; i++) if (!mk_numset_has(ctx, &g->gone, pdf_array_get(ctx, a, i))) pdf_array_push(ctx, b, pdf_array_get(ctx, a, i));
        pdf_dict_put(ctx, holder, key, b);
    }
    fz_always(ctx) pdf_drop_obj(ctx, b);
    fz_catch(ctx) fz_rethrow(ctx);
    return k;
}

#define MAX_NEXT 40

static int action_stays(fz_context *ctx, mk_gone *g, pdf_obj *a, int depth);

/* first, with the actions of list from the second on behind its own followers (a copy: another holder may use first by itself) */
static pdf_obj *joined(fz_context *ctx, pdf_document *pdf, pdf_obj *list)
{
    pdf_obj *a = pdf_copy_dict(ctx, pdf_array_get(ctx, list, 0)), *own, *next = NULL;
    int i, n;
    fz_var(next);
    fz_try(ctx) {
        own = pdf_dict_get(ctx, a, PDF_NAME(Next));
        next = pdf_new_array(ctx, pdf, 4);
        n = pdf_array_len(ctx, own);
        if (pdf_is_dict(ctx, own)) pdf_array_push(ctx, next, own);
        for (i = 0; i < n; i++) pdf_array_push(ctx, next, pdf_array_get(ctx, own, i));
        n = pdf_array_len(ctx, list);
        for (i = 1; i < n; i++) pdf_array_push(ctx, next, pdf_array_get(ctx, list, i));
        pdf_dict_put(ctx, a, PDF_NAME(Next), next);
    }
    fz_always(ctx) pdf_drop_obj(ctx, next);
    fz_catch(ctx) { pdf_drop_obj(ctx, a); fz_rethrow(ctx); }
    return a;
}

/* The action in holder's entry key: when it goes, what follows it takes its place; when nothing does, the entry goes, or stays as it is (leave: a link or a bookmark, which goes as a
 * whole later on). */
static void prune_action(fz_context *ctx, mk_gone *g, pdf_obj *holder, pdf_obj *key, int leave, int depth)
{
    pdf_obj *a = pdf_dict_get(ctx, holder, key), *next;
    int n;
    if (!pdf_is_dict(ctx, a) || action_stays(ctx, g, a, depth)) return;
    next = pdf_keep_obj(ctx, pdf_dict_get(ctx, a, PDF_NAME(Next)));
    fz_try(ctx) {
        n = pdf_array_len(ctx, next);
        if (pdf_is_dict(ctx, next)) pdf_dict_put(ctx, holder, key, next);
        else if (n == 1) pdf_dict_put(ctx, holder, key, pdf_array_get(ctx, next, 0));
        else if (n > 1) pdf_dict_put_drop(ctx, holder, key, joined(ctx, g->pdf, next));
        else if (!leave) pdf_dict_del(ctx, holder, key);
    }
    fz_always(ctx) pdf_drop_obj(ctx, next);
    fz_catch(ctx) fz_rethrow(ctx);
}

/* /Next of a as a list: an action that goes is replaced by its own followers */
static void prune_next(fz_context *ctx, mk_gone *g, pdf_obj *a, int depth)
{
    pdf_obj *list = pdf_dict_get(ctx, a, PDF_NAME(Next)), *out;
    int i, j, n = pdf_array_len(ctx, list), bad = 0;
    for (i = 0; i < n; i++) bad += pdf_is_dict(ctx, pdf_array_get(ctx, list, i)) && !action_stays(ctx, g, pdf_array_get(ctx, list, i), depth);
    if (!bad) return;
    out = pdf_new_array(ctx, g->pdf, n);
    fz_try(ctx) {
        for (i = 0; i < n; i++) {
            pdf_obj *e = pdf_array_get(ctx, list, i), *f;
            if (!pdf_is_dict(ctx, e) || action_stays(ctx, g, e, depth)) { pdf_array_push(ctx, out, e); continue; }
            f = pdf_dict_get(ctx, e, PDF_NAME(Next));
            if (pdf_is_dict(ctx, f)) pdf_array_push(ctx, out, f);
            for (j = 0; j < pdf_array_len(ctx, f); j++) pdf_array_push(ctx, out, pdf_array_get(ctx, f, j));
        }
        if (pdf_array_len(ctx, out) > 0) pdf_dict_put(ctx, a, PDF_NAME(Next), out); else pdf_dict_del(ctx, a, PDF_NAME(Next));
    }
    fz_always(ctx) pdf_drop_obj(ctx, out);
    fz_catch(ctx) fz_rethrow(ctx);
}

/* Does the action make sense when the pages have gone? Its followers are pruned on the way, and its lists lose what goes. A direct action has no number to be remembered by; it is
 * looked at again, with the same answer. */
static int action_stays(fz_context *ctx, mk_gone *g, pdf_obj *a, int depth)
{
    const char *s = pdf_dict_get_name(ctx, a, PDF_NAME(S));
    int stays = 1, k;
    if (mk_numset_has(ctx, &g->judged, a)) return !mk_numset_has(ctx, &g->dead, a);
    mk_numset_add(ctx, &g->judged, a);
    if (depth < MAX_NEXT) {
        if (pdf_is_array(ctx, pdf_dict_get(ctx, a, PDF_NAME(Next)))) prune_next(ctx, g, a, depth + 1);
        else prune_action(ctx, g, a, PDF_NAME(Next), 0, depth + 1);
    }
    if (!strcmp(s, "GoTo")) {
        pdf_obj *sd = pdf_dict_gets(ctx, a, "SD");
        if (sd && g->struct_gone) pdf_dict_dels(ctx, a, "SD");                      /* the same place, said with an element of the structure tree */
        stays = pdf_dict_get(ctx, a, PDF_NAME(D)) ? !dest_goes(ctx, g, pdf_dict_get(ctx, a, PDF_NAME(D))) : !(sd && g->struct_gone);
    } else if (!strcmp(s, "ResetForm") || !strcmp(s, "SubmitForm")) {
        k = thin_list(ctx, g, a, PDF_NAME(Fields));
        stays = k != 0 || (pdf_dict_get_int(ctx, a, PDF_NAME(Flags)) & 1);          /* "these fields", and none is left: done to all fields it would be another action. "All but these" stays right */
    } else if (!strcmp(s, "Hide")) {
        stays = !mk_numset_has(ctx, &g->gone, pdf_dict_get(ctx, a, PDF_NAME(T))) && thin_list(ctx, g, a, PDF_NAME(T)) != 0;
    } else if (!strcmp(s, "Thread")) {
        stays = !(g->ngone && pdf_is_dict(ctx, pdf_dict_get(ctx, a, PDF_NAME(D))));       /* the articles are dropped with the pages (mk_pages.c) */
    } else if (!strcmp(s, "Rendition") || !strcmp(s, "Movie") || !strcmp(s, "RichMediaExecute") || !strcmp(s, "GoTo3DView")) {
        stays = !mk_numset_has(ctx, &g->gone, pdf_dict_gets(ctx, a, "AN")) && !mk_numset_has(ctx, &g->gone, pdf_dict_gets(ctx, a, "Annotation")) &&
                !mk_numset_has(ctx, &g->gone, pdf_dict_gets(ctx, a, "TA"));
    }
    if (!stays) mk_numset_add(ctx, &g->dead, a);
    return stays;
}

static void prune_aa(fz_context *ctx, mk_gone *g, pdf_obj *holder)
{
    pdf_obj *aa = pdf_dict_get(ctx, holder, PDF_NAME(AA));
    int i;
    if (!pdf_is_dict(ctx, aa)) return;
    for (i = pdf_dict_len(ctx, aa) - 1; i >= 0; i--) prune_action(ctx, g, aa, pdf_dict_get_key(ctx, aa, i), 0, 0);
    if (pdf_dict_len(ctx, aa) == 0) pdf_dict_del(ctx, holder, PDF_NAME(AA));
}

static void field_actions(fz_context *ctx, mk_gone *g, pdf_obj *list, int depth, mk_objset *met)
{
    int i, n = pdf_array_len(ctx, list);
    for (i = 0; i < n; i++) {
        pdf_obj *f = pdf_array_get(ctx, list, i);
        if (!mk_objset_new_obj(ctx, met, f)) continue;
        prune_aa(ctx, g, f);
        if (depth < 32) field_actions(ctx, g, pdf_dict_get(ctx, f, PDF_NAME(Kids)), depth + 1, met);
    }
}

/* A bookmark whose own action goes takes the one that follows; without one it is left to prune_chain (mk_pages.c). /SE names an element of the structure tree. */
static void outline_actions(fz_context *ctx, mk_gone *g, pdf_obj *item, int depth, mk_objset *met)
{
    for (; item && depth < 40 && mk_objset_new_obj(ctx, met, item); item = pdf_dict_get(ctx, item, PDF_NAME(Next))) {
        prune_action(ctx, g, item, PDF_NAME(A), 1, 0);
        if (g->struct_gone) pdf_dict_dels(ctx, item, "SE");
        outline_actions(ctx, g, pdf_dict_get(ctx, item, PDF_NAME(First)), depth + 1, met);
    }
}

/* A name tree. sd: the entries are destinations, and the structure tree that they name in /SD goes; else entries that go are taken out. /Limits holds the first and the last name of a
 * node, so it is made again when names go. Returns 0 when nothing is left in the node. */
static int name_tree(fz_context *ctx, mk_gone *g, pdf_obj *node, int sd, int depth, mk_objset *met)
{
    pdf_obj *names = pdf_dict_get(ctx, node, PDF_NAME(Names)), *kids = pdf_dict_get(ctx, node, PDF_NAME(Kids)), *a = NULL, *b = NULL;
    int i, n = pdf_array_len(ctx, names), k = 0, m = 0, nk = pdf_array_len(ctx, kids);
    if (depth > 32 || !mk_objset_new_obj(ctx, met, node)) return 1;
    for (i = 0; i + 1 < n; i += 2) {
        pdf_obj *v = pdf_array_get(ctx, names, i + 1);
        if (sd) { if (pdf_is_dict(ctx, v)) pdf_dict_dels(ctx, v, "SD"); }
        else if (mk_numset_has(ctx, &g->gone, v)) continue;
        if (k != i) { pdf_array_put(ctx, names, k, pdf_array_get(ctx, names, i)); pdf_array_put(ctx, names, k + 1, v); }
        k += 2;
    }
    if (k < (n & ~1)) for (i = n; i > k; ) pdf_array_delete(ctx, names, --i);
    for (i = 0; i < nk; i++) {
        if (!name_tree(ctx, g, pdf_array_get(ctx, kids, i), sd, depth + 1, met)) continue;
        if (m != i) pdf_array_put(ctx, kids, m, pdf_array_get(ctx, kids, i));
        m++;
    }
    for (i = nk; i > m; ) pdf_array_delete(ctx, kids, --i);
    if (sd || k + m == 0) return k + m > 0;
    if (pdf_dict_get(ctx, node, PDF_NAME(Limits))) {
        if (m > 0) { a = pdf_array_get(ctx, pdf_dict_get(ctx, pdf_array_get(ctx, kids, 0), PDF_NAME(Limits)), 0); b = pdf_array_get(ctx, pdf_dict_get(ctx, pdf_array_get(ctx, kids, m - 1), PDF_NAME(Limits)), 1); }
        else { a = pdf_array_get(ctx, names, 0); b = pdf_array_get(ctx, names, k - 2); }
        if (a && b && (pdf_objcmp(ctx, a, pdf_array_get(ctx, pdf_dict_get(ctx, node, PDF_NAME(Limits)), 0)) || pdf_objcmp(ctx, b, pdf_array_get(ctx, pdf_dict_get(ctx, node, PDF_NAME(Limits)), 1)))) {
            pdf_obj *lim = pdf_new_array(ctx, g->pdf, 2);
            fz_try(ctx) { pdf_array_push(ctx, lim, a); pdf_array_push(ctx, lim, b); pdf_dict_put(ctx, node, PDF_NAME(Limits), lim); }
            fz_always(ctx) pdf_drop_obj(ctx, lim);
            fz_catch(ctx) fz_rethrow(ctx);
        }
    }
    return 1;
}

static void named_objects(fz_context *ctx, mk_gone *g, pdf_obj *names, const char *key, int sd)
{
    pdf_obj *tree = pdf_dict_gets(ctx, names, key);
    mk_objset met = { NULL, 0 };
    if (!pdf_is_dict(ctx, tree)) return;
    fz_var(met);
    fz_try(ctx) if (!name_tree(ctx, g, tree, sd, 0, &met) && !sd) pdf_dict_dels(ctx, names, key);
    fz_always(ctx) mk_objset_drop(ctx, &met);
    fz_catch(ctx) fz_rethrow(ctx);
}

void mk_gone_actions(fz_context *ctx, mk_gone *g)
{
    pdf_obj *root = pdf_dict_get(ctx, pdf_trailer(ctx, g->pdf), PDF_NAME(Root)), *names = pdf_dict_get(ctx, root, PDF_NAME(Names)), *dests;
    mk_objset met = { NULL, 0 };
    int i, j, n;
    if (!g->ngone && !(g->struct_gone && pdf_dict_get(ctx, root, PDF_NAME(StructTreeRoot)))) return;
    for (i = 0; i < g->npages; i++) {
        pdf_obj *page = g->page[i], *an;
        if (!g->stays[i] || !page) continue;
        if (g->ngone) { pdf_dict_dels(ctx, page, "DPart"); pdf_dict_del(ctx, page, PDF_NAME(B)); }      /* parts of a print job and articles: chains that lead through all pages */
        prune_aa(ctx, g, page);
        an = pdf_dict_get(ctx, page, PDF_NAME(Annots));
        n = pdf_array_len(ctx, an);
        for (j = 0; j < n; j++) {
            pdf_obj *a = pdf_array_get(ctx, an, j);
            prune_action(ctx, g, a, PDF_NAME(A), pdf_name_eq(ctx, pdf_dict_get(ctx, a, PDF_NAME(Subtype)), PDF_NAME(Link)), 0);
            prune_action(ctx, g, a, g->key_pa, 0, 0);
            prune_aa(ctx, g, a);
            if (mk_numset_has(ctx, &g->gone, pdf_dict_get(ctx, a, PDF_NAME(P)))) pdf_dict_put(ctx, a, PDF_NAME(P), page);
        }
    }
    prune_action(ctx, g, root, g->key_open, 1, 0);
    prune_aa(ctx, g, root);
    if (g->ngone) {
        pdf_dict_dels(ctx, root, "DPartRoot");
        named_objects(ctx, g, names, "Pages", 0);
        named_objects(ctx, g, names, "Templates", 0);
    }
    if (g->struct_gone) {
        named_objects(ctx, g, names, "Dests", 1);
        dests = pdf_dict_get(ctx, root, PDF_NAME(Dests));
        for (i = pdf_dict_len(ctx, dests) - 1; i >= 0; i--) if (pdf_is_dict(ctx, pdf_dict_get_val(ctx, dests, i))) pdf_dict_dels(ctx, pdf_dict_get_val(ctx, dests, i), "SD");
    }
    fz_var(met);
    fz_try(ctx) {
        field_actions(ctx, g, pdf_dict_getl(ctx, root, PDF_NAME(AcroForm), PDF_NAME(Fields), NULL), 0, &met);
        outline_actions(ctx, g, pdf_dict_getl(ctx, root, PDF_NAME(Outlines), PDF_NAME(First), NULL), 0, &met);
    }
    fz_always(ctx) mk_objset_drop(ctx, &met);
    fz_catch(ctx) fz_rethrow(ctx);
}

/* ------------------------------------------------------------------ resources that only removed pages used
 *
 * Many programs keep one resource dictionary for the whole file, under every page, with every picture in it. The pages that stay then hold on to the pictures of the pages that went. An
 * entry of such a dictionary goes when a removed page lists the same object and no content that stays can name it. "Can name it" is asked generously: every name in the content counts,
 * whatever operator it belongs to, and the content is that of the pages, their comments and fields, and of every form, tiling pattern, Type 3 glyph and soft mask that is itself still
 * listed. Content that cannot be read counts as naming everything. Colour spaces are left alone (some are used without being named), and they hold nothing of a page. */

enum { K_XOBJECT, K_PATTERN, K_PROPERTIES, K_EXTGSTATE, K_SHADING, K_FONT, K_N };

typedef struct { const char *name; int i; } rname;
typedef struct {                             /* one dictionary of a kind, such as the /XObject of a resource dictionary; many resource dictionaries can share it */
    pdf_obj       *d;
    int            kind, n, open;            /* open: entries in question that no content has named yet */
    int            bare;                     /* an entry that stays holds content without resources of its own: it depends on who draws it */
    rname         *by_name;                  /* sorted */
    unsigned char *q;                        /* 0 stays anyway, 1 in question, 2 was in question and is named */
} rlist;
typedef struct { pdf_obj *owner, *res; int partial; } ruse;                                 /* content, and the resource dictionary that its names are looked up in */
typedef struct { const void *a, *b; int v; } hent;
typedef struct { hent *e; int n, cap; } hmap;                                               /* two addresses -> a number */

typedef struct {
    mk_gone  *g;
    mk_numset listed;                        /* what removed pages list */
    hmap      gone_lists;                    /* and the dictionaries that they list it in */
    hmap      lists, uses, dicts;
    rlist    *l; int nl, cl;
    ruse     *u; int nu, cu;
    int       bare;
} rwork;

static hent *hfind(hmap *m, const void *a, const void *b)
{
    size_t h = ((size_t)a >> 4) * 2654435761u ^ ((size_t)b >> 4) * 40503u;
    size_t i = (h ^ h >> 15) & (size_t)(m->cap - 1);
    while (m->e[i].a && !(m->e[i].a == a && m->e[i].b == b)) i = (i + 1) & (size_t)(m->cap - 1);
    return &m->e[i];
}

/* Returns 1 when the pair is new; *v: its number (a new one gets v0). The objects are held by the walk or the document, so an address stands for one object. */
static int hadd(fz_context *ctx, hmap *m, const void *a, const void *b, int v0, int *v)
{
    hent *e;
    if (2 * (m->n + 1) > m->cap) {
        hmap w;
        int i;
        w.n = m->n;
        w.cap = m->cap ? m->cap * 2 : 256;
        w.e = (hent *)fz_calloc(ctx, (size_t)w.cap, sizeof *w.e);
        for (i = 0; i < m->cap; i++) if (m->e[i].a) *hfind(&w, m->e[i].a, m->e[i].b) = m->e[i];
        fz_free(ctx, m->e);
        *m = w;
    }
    e = hfind(m, a, b);
    if (e->a) { if (v) *v = e->v; return 0; }
    e->a = a; e->b = b; e->v = v0;
    m->n++;
    if (v) *v = v0;
    return 1;
}

static pdf_obj *kind_of(fz_context *ctx, pdf_obj *res, int k)
{
    switch (k) {
    case K_XOBJECT:    return pdf_resolve_indirect_chain(ctx, pdf_dict_get(ctx, res, PDF_NAME(XObject)));
    case K_PATTERN:    return pdf_resolve_indirect_chain(ctx, pdf_dict_get(ctx, res, PDF_NAME(Pattern)));
    case K_PROPERTIES: return pdf_resolve_indirect_chain(ctx, pdf_dict_get(ctx, res, PDF_NAME(Properties)));
    case K_EXTGSTATE:  return pdf_resolve_indirect_chain(ctx, pdf_dict_get(ctx, res, PDF_NAME(ExtGState)));
    case K_SHADING:    return pdf_resolve_indirect_chain(ctx, pdf_dict_get(ctx, res, PDF_NAME(Shading)));
    default:           return pdf_resolve_indirect_chain(ctx, pdf_dict_get(ctx, res, PDF_NAME(Font)));
    }
}

typedef void (*content_fn)(fz_context *ctx, void *arg, pdf_obj *stm, pdf_obj *res, int partial);

/* Calls fn for every stream of page content that an entry of a resource dictionary holds, with the resources it is drawn with: its own, or those around it (res). */
static void contents_of(fz_context *ctx, int kind, pdf_obj *v, pdf_obj *res, int partial, content_fn fn, void *arg)
{
    pdf_obj *own, *cp, *form;
    int i;
    if (kind == K_XOBJECT) {
        if (!pdf_name_eq(ctx, pdf_dict_get(ctx, v, PDF_NAME(Subtype)), PDF_NAME(Form))) return;
    } else if (kind == K_PATTERN) {
        if (pdf_dict_get_int(ctx, v, PDF_NAME(PatternType)) != 1) return;
    } else if (kind == K_EXTGSTATE) {
        form = pdf_dict_get(ctx, pdf_dict_get(ctx, v, PDF_NAME(SMask)), PDF_NAME(G));
        if (form) { own = pdf_dict_get(ctx, form, PDF_NAME(Resources)); fn(ctx, arg, form, own ? own : res, partial); }
        return;
    } else if (kind == K_FONT) {
        cp = pdf_dict_get(ctx, v, PDF_NAME(CharProcs));
        own = pdf_dict_get(ctx, v, PDF_NAME(Resources));
        for (i = pdf_dict_len(ctx, cp) - 1; i >= 0; i--) fn(ctx, arg, pdf_dict_get_val(ctx, cp, i), own ? own : res, partial);
        return;
    } else return;
    own = pdf_dict_get(ctx, v, PDF_NAME(Resources));
    fn(ctx, arg, v, own ? own : res, partial);
}

/* The appearance streams of the comments and fields of a page */
static void appearances_of(fz_context *ctx, pdf_obj *page, pdf_obj *res, int partial, content_fn fn, void *arg)
{
    pdf_obj *an = pdf_dict_get(ctx, page, PDF_NAME(Annots));
    int i, k, j, n = pdf_array_len(ctx, an);
    for (i = 0; i < n; i++) {
        pdf_obj *ap = pdf_dict_get(ctx, pdf_array_get(ctx, an, i), PDF_NAME(AP));
        for (k = pdf_dict_len(ctx, ap) - 1; k >= 0; k--) {
            pdf_obj *v = pdf_dict_get_val(ctx, ap, k), *own;
            if (pdf_is_stream(ctx, v)) { own = pdf_dict_get(ctx, v, PDF_NAME(Resources)); fn(ctx, arg, v, own ? own : res, partial); }
            else for (j = pdf_dict_len(ctx, v) - 1; j >= 0; j--) {
                pdf_obj *st = pdf_dict_get_val(ctx, v, j);
                own = pdf_dict_get(ctx, st, PDF_NAME(Resources));
                fn(ctx, arg, st, own ? own : res, partial);
            }
        }
    }
}

/* ---- the pages that went: what they list */

static void listed_push(fz_context *ctx, void *arg, pdf_obj *stm, pdf_obj *res, int partial)
{
    (void)partial;
    mk_reswalk_push(ctx, (mk_reswalk *)arg, stm, res, 0);
}

static void read_listed(fz_context *ctx, rwork *w)
{
    mk_gone *g = w->g;
    mk_reswalk rw;
    pdf_obj *res;
    int i, k;
    memset(&rw, 0, sizeof rw);
    fz_var(rw);
    fz_try(ctx) {
        for (i = 0; i < g->npages; i++) {
            if (g->stays[i] || !g->page[i]) continue;
            res = pdf_dict_get_inheritable(ctx, g->page[i], PDF_NAME(Resources));
            mk_reswalk_push(ctx, &rw, g->page[i], res, 0);
            appearances_of(ctx, g->page[i], res, 0, listed_push, &rw);
        }
        while ((res = mk_reswalk_next(ctx, &rw, NULL, NULL)) != NULL)
            for (k = 0; k < K_N; k++) {
                pdf_obj *d = kind_of(ctx, res, k);
                int n = pdf_dict_len(ctx, d);
                if (n == 0 || !hadd(ctx, &w->gone_lists, d, NULL, 0, NULL)) continue;
                for (i = 0; i < n; i++) {
                    pdf_obj *v = pdf_dict_get_val(ctx, d, i);
                    mk_numset_add(ctx, &w->listed, v);
                    contents_of(ctx, k, v, res, 0, listed_push, &rw);
                }
            }
    }
    fz_always(ctx) mk_reswalk_drop(ctx, &rw);
    fz_catch(ctx) fz_rethrow(ctx);
}

/* ---- the content that stays: what it can name */

static int rname_cmp(const void *a, const void *b) { return strcmp(((const rname *)a)->name, ((const rname *)b)->name); }

static void use_push(fz_context *ctx, void *arg, pdf_obj *owner, pdf_obj *res, int partial)
{
    rwork *w = (rwork *)arg;
    pdf_obj *o = pdf_resolve_indirect_chain(ctx, owner), *r = pdf_resolve_indirect_chain(ctx, res);
    if (!pdf_is_dict(ctx, o) || !pdf_is_dict(ctx, r) || !hadd(ctx, &w->uses, o, r, 0, NULL)) return;
    if (w->nu == w->cu) {
        int nc = w->cu ? w->cu * 2 : 256;
        w->u = (ruse *)fz_realloc(ctx, w->u, (size_t)nc * sizeof *w->u);
        w->cu = nc;
    }
    w->u[w->nu].owner = pdf_keep_obj(ctx, owner);          /* the reference, not what it leads to: a stream is read by its number */
    w->u[w->nu].res = pdf_keep_obj(ctx, res);
    w->u[w->nu++].partial = partial;
}

static void own_push(fz_context *ctx, void *arg, pdf_obj *owner, pdf_obj *res, int partial)
{
    rwork *w = (rwork *)arg;
    if (res) use_push(ctx, w, owner, res, partial); else w->bare = 1;
}

/* The record of a dictionary, made when it is met for the first time. all: nothing in it is in question. */
static rlist *list_of(fz_context *ctx, rwork *w, pdf_obj *d, int kind, int partial, int all)
{
    rlist *l;
    int i, k;
    if (!hadd(ctx, &w->lists, d, NULL, w->nl, &k)) return &w->l[k];
    if (w->nl == w->cl) {
        int nc = w->cl ? w->cl * 2 : 64;
        w->l = (rlist *)fz_realloc(ctx, w->l, (size_t)nc * sizeof *w->l);
        w->cl = nc;
    }
    l = &w->l[w->nl++];
    memset(l, 0, sizeof *l);
    l->d = pdf_keep_obj(ctx, d);
    l->kind = kind;
    l->n = pdf_dict_len(ctx, d);
    l->q = (unsigned char *)fz_calloc(ctx, (size_t)l->n + 1, 1);
    if (!all) {
        int same = !partial && hfind(&w->gone_lists, d, NULL)->a != NULL;              /* a removed page has this very dictionary: entries without a number are its entries as well */
        for (i = 0; i < l->n; i++) {
            pdf_obj *v = pdf_dict_get_val(ctx, d, i);
            l->q[i] = partial || (pdf_is_indirect(ctx, v) ? mk_numset_has(ctx, &w->listed, v) : same);
            l->open += l->q[i];
        }
    }
    if (l->open) {
        l->by_name = (rname *)fz_malloc_array(ctx, (size_t)l->n, rname);
        for (i = 0; i < l->n; i++) { l->by_name[i].name = pdf_to_name(ctx, pdf_dict_get_key(ctx, d, i)); l->by_name[i].i = i; }
        qsort(l->by_name, (size_t)l->n, sizeof *l->by_name, rname_cmp);
    }
    w->bare = 0;
    for (i = 0; i < l->n; i++) if (l->q[i] == 0) contents_of(ctx, kind, pdf_dict_get_val(ctx, d, i), NULL, partial, own_push, w);       /* not in question, so its content stays */
    l->bare = w->bare;
    return l;
}

/* name NULL: every name */
static void is_named(fz_context *ctx, rwork *w, rlist *l, const char *name, pdf_obj *res, int partial)
{
    int i, one = -1;
    if (!l || !l->by_name) return;
    if (name) {
        rname key, *hit;
        key.name = name;
        hit = (rname *)bsearch(&key, l->by_name, (size_t)l->n, sizeof key, rname_cmp);
        if (!hit) return;
        one = hit->i;
    }
    for (i = name ? one : 0; i < (name ? one + 1 : l->n); i++) {
        if (l->q[i] == 0) continue;
        if (l->q[i] == 1) { l->q[i] = 2; l->open--; }
        contents_of(ctx, l->kind, pdf_dict_get_val(ctx, l->d, i), res, partial, use_push, w);          /* it stays, so its content does (use_push takes each once) */
    }
}

static int is_delim(int c) { return c <= ' ' || c == '/' || c == '(' || c == ')' || c == '<' || c == '>' || c == '[' || c == ']' || c == '{' || c == '}' || c == '%'; }
static int hexval(int c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

/* Every name in the content of u, whatever stands around it. */
static void read_names(fz_context *ctx, rwork *w, ruse u, rlist **l)
{
    fz_buffer *buf = NULL;
    fz_stream *stm = NULL;
    unsigned char *p;
    size_t n, i;
    int k, failed = 0;
    fz_var(buf); fz_var(stm);
    fz_try(ctx) {
        if (pdf_is_stream(ctx, u.owner)) buf = pdf_load_stream(ctx, u.owner);
        else if (pdf_dict_get(ctx, u.owner, PDF_NAME(Contents))) {
            stm = pdf_open_contents_stream(ctx, w->g->pdf, pdf_dict_get(ctx, u.owner, PDF_NAME(Contents)));
            buf = fz_read_all(ctx, stm, 4096);
        }
    }
    fz_always(ctx) fz_drop_stream(ctx, stm);
    fz_catch(ctx) { fz_rethrow_if(ctx, FZ_ERROR_SYSTEM); fz_ignore_error(ctx); failed = 1; }
    fz_try(ctx) {
        n = buf ? fz_buffer_storage(ctx, buf, &p) : 0;
        if (failed) for (k = 0; k < K_N; k++) is_named(ctx, w, l[k], NULL, u.res, u.partial);
        for (i = 0; i < n; ) {
            char name[256], raw[256];
            size_t m = 0, a;
            if (p[i++] != '/') continue;
            for (a = i; i < n && !is_delim(p[i]); ) {
                int c = p[i++];
                if (c == '#' && i + 1 < n && hexval(p[i]) >= 0 && hexval(p[i + 1]) >= 0) { c = hexval(p[i]) * 16 + hexval(p[i + 1]); i += 2; }
                if (m + 1 < sizeof name) name[m++] = (char)c;
            }
            name[m] = '\0';
            for (k = 0; k < K_N; k++) is_named(ctx, w, l[k], m + 1 < sizeof name ? name : NULL, u.res, u.partial);
            if (i - a == m || i - a >= sizeof raw) continue;                                    /* PDF 1.1 knew no #20: the name as it is written counts as well */
            memcpy(raw, p + a, i - a);
            raw[i - a] = '\0';
            for (k = 0; k < K_N; k++) is_named(ctx, w, l[k], raw, u.res, u.partial);
        }
    }
    fz_always(ctx) fz_drop_buffer(ctx, buf);
    fz_catch(ctx) fz_rethrow(ctx);
}

static void visit_use(fz_context *ctx, rwork *w, ruse u, int all)
{
    pdf_obj *r = pdf_resolve_indirect_chain(ctx, u.res);
    int at[K_N], k, i, first = hadd(ctx, &w->dicts, r, NULL, 0, NULL), open = 0;
    rlist *l[K_N];
    for (k = 0; k < K_N; k++) {
        pdf_obj *d = kind_of(ctx, r, k);
        at[k] = -1;
        if (pdf_dict_len(ctx, d) == 0) continue;
        at[k] = (int)(list_of(ctx, w, d, k, u.partial, all) - w->l);
        for (i = 0; first && w->l[at[k]].bare && i < w->l[at[k]].n; i++)
            if (w->l[at[k]].q[i] == 0) contents_of(ctx, k, pdf_dict_get_val(ctx, d, i), u.res, u.partial, use_push, w);
    }
    for (k = 0; k < K_N; k++) { l[k] = at[k] < 0 ? NULL : &w->l[at[k]]; if (l[k] && l[k]->by_name) open = 1; }
    if (open) read_names(ctx, w, u, l);
}

/* pref: the pages of the result; partial[i]: page i was taken from a file of which other pages were not taken (its resources came along whole). */
void mk_gone_resources(fz_context *ctx, mk_gone *g, pdf_obj **pref, const unsigned char *partial, int n)
{
    pdf_obj *root = pdf_dict_get(ctx, pdf_trailer(ctx, g->pdf), PDF_NAME(Root)), *dr;
    rwork w;
    int i, k, any = g->ngone > 0;
    for (i = 0; i < n; i++) any |= partial[i];
    if (!any) return;
    memset(&w, 0, sizeof w);
    w.g = g;
    fz_var(w);
    fz_try(ctx) {
        ruse u;
        mk_numset_init(ctx, &w.listed, g->xlen);
        hadd(ctx, &w.gone_lists, &w, NULL, 0, NULL);                                            /* never empty, so that it can be asked */
        if (g->ngone > 0) read_listed(ctx, &w);
        dr = pdf_dict_getl(ctx, root, PDF_NAME(AcroForm), PDF_NAME(DR), NULL);                  /* the fields name their fonts here in /DA, not in content */
        if (pdf_is_dict(ctx, dr)) { u.owner = dr; u.res = dr; u.partial = 0; visit_use(ctx, &w, u, 1); }
        for (i = 0; i < n; i++) {
            pdf_obj *res = pdf_dict_get_inheritable(ctx, pref[i], PDF_NAME(Resources));
            use_push(ctx, &w, pref[i], res, partial[i]);
            appearances_of(ctx, pref[i], res, partial[i], use_push, &w);
        }
        for (i = 0; i < w.nu; i++) visit_use(ctx, &w, w.u[i], 0);
        for (i = 0; i < w.nl; i++) {
            rlist *l = &w.l[i];
            for (k = 0; l->open > 0 && k < l->n; k++) if (l->q[l->by_name[k].i] == 1) pdf_dict_dels(ctx, l->d, l->by_name[k].name);
        }
        if (g->ngone > 0) pdf_dict_del(ctx, pdf_dict_get(ctx, root, PDF_NAME(Pages)), PDF_NAME(Resources));        /* every page has its own entry now; the pages that lived on this one may all be gone */
    }
    fz_always(ctx) {
        for (i = 0; i < w.nl; i++) { pdf_drop_obj(ctx, w.l[i].d); fz_free(ctx, w.l[i].by_name); fz_free(ctx, w.l[i].q); }
        for (i = 0; i < w.nu; i++) { pdf_drop_obj(ctx, w.u[i].owner); pdf_drop_obj(ctx, w.u[i].res); }
        fz_free(ctx, w.l); fz_free(ctx, w.u);
        fz_free(ctx, w.gone_lists.e); fz_free(ctx, w.lists.e); fz_free(ctx, w.uses.e); fz_free(ctx, w.dicts.e);
        mk_numset_drop(ctx, &w.listed);
    }
    fz_catch(ctx) fz_rethrow(ctx);
}

/* ------------------------------------------------------------------ the last word */

typedef struct { mk_gone *g; const mk_numset *alive; mk_numset seen; int *stack; int n, cap, cuts; } cutter;

/* Does o lead to something that goes? A page that came along with a page of another file (an object that both use can lead to it) goes as well unless it is in the result. */
static int goes(fz_context *ctx, cutter *c, pdf_obj *o)
{
    int num = pdf_to_num(ctx, o);
    if (num <= 0) return 0;
    if (num < c->g->xlen) return mk_numset_has(ctx, &c->g->gone, o);
    return !mk_numset_has(ctx, c->alive, o) && pdf_name_eq(ctx, pdf_dict_get(ctx, o, PDF_NAME(Type)), PDF_NAME(Page));
}

static void cut_in(fz_context *ctx, cutter *c, pdf_obj *o, int depth);

static int cut_ref(fz_context *ctx, cutter *c, pdf_obj *v, int depth)
{
    if (!pdf_is_indirect(ctx, v)) { if (pdf_is_dict(ctx, v) || pdf_is_array(ctx, v)) cut_in(ctx, c, v, depth + 1); return 0; }
    if (goes(ctx, c, v)) { c->cuts++; return 1; }
    if (mk_numset_has(ctx, &c->seen, v)) return 0;
    mk_numset_add(ctx, &c->seen, v);
    if (c->n == c->cap) {
        int nc = c->cap ? c->cap * 2 : 1024;
        c->stack = (int *)fz_realloc(ctx, c->stack, (size_t)nc * sizeof *c->stack);
        c->cap = nc;
    }
    c->stack[c->n++] = pdf_to_num(ctx, v);
    return 0;
}

/* An entry of a dictionary goes; in an array null takes the place, so that the other elements keep theirs. */
static void cut_in(fz_context *ctx, cutter *c, pdf_obj *o, int depth)
{
    int i;
    if (depth > 400) fz_throw(ctx, FZ_ERROR_LIMIT, "objects are nested too deeply to make sure that the removed pages are gone");
    if (pdf_is_dict(ctx, o)) { for (i = pdf_dict_len(ctx, o) - 1; i >= 0; i--) if (cut_ref(ctx, c, pdf_dict_get_val(ctx, o, i), depth)) pdf_dict_del(ctx, o, pdf_dict_get_key(ctx, o, i)); }
    else for (i = pdf_array_len(ctx, o) - 1; i >= 0; i--) if (cut_ref(ctx, c, pdf_array_get(ctx, o, i), depth)) pdf_array_put(ctx, o, i, PDF_NULL);
}

int mk_gone_cut(fz_context *ctx, mk_gone *g, const mk_numset *alive)
{
    cutter c;
    pdf_obj *o = NULL;
    memset(&c, 0, sizeof c);
    c.g = g;
    c.alive = alive;
    fz_var(c); fz_var(o);
    fz_try(ctx) {
        mk_numset_init(ctx, &c.seen, pdf_xref_len(ctx, g->pdf));
        cut_in(ctx, &c, pdf_trailer(ctx, g->pdf), 0);
        while (c.n > 0) {
            int num = c.stack[--c.n];
            fz_try(ctx) o = pdf_load_object(ctx, g->pdf, num);
            fz_catch(ctx) { fz_rethrow_if(ctx, FZ_ERROR_SYSTEM); fz_ignore_error(ctx); o = NULL; }              /* an object that cannot be read is not written either */
            if (pdf_is_dict(ctx, o) || pdf_is_array(ctx, o)) cut_in(ctx, &c, o, 0);
            pdf_drop_obj(ctx, o);
            o = NULL;
        }
    }
    fz_always(ctx) { pdf_drop_obj(ctx, o); fz_free(ctx, c.stack); mk_numset_drop(ctx, &c.seen); }
    fz_catch(ctx) fz_rethrow(ctx);
    return c.cuts;
}
