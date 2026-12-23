/* mk_redact_actual.c: /ActualText, /Alt and /E in inline marked-content property lists (design 5.4, WP-1.6).
 *
 * MuPDF's redaction edits these strings only for marked content that is tied to the structure tree (an MCID). A span written as
 *     /Span <</ActualText <FEFF0030...>>> BDC  ...glyphs...  EMC
 * keeps its property list when the glyphs under it are removed, so the removed number stays in the page's content stream as a string (the
 * adv-actualtext fixture; design 5.6 V8 would find it, and a reader that honours ActualText on a partly removed span would still extract it).
 * After the filter has run, every span whose text was removed loses those keys:
 *   - a span with no text left in it (BDC EMC) on the redacted page's contents and on its Form XObject copies;
 *   - on the page's own contents, any span whose strings are shorter than they were before the filter (a glyph went), found by comparing
 *     MuPDF's normalised form of the original contents with the new contents, span for span.
 * Both streams are MuPDF's own output (buffer processor, hex-encoded inline images), so the small lexer below only has to know names, strings,
 * hex strings, arrays, dictionaries and operators.
 *
 * 1.0.2: the filter does not write a span at all when nothing is left in it, so the two counts differ as soon as one whole span went. A PDF printed from
 * Chrome has such a span around every space (the glyph maps to U+0001, the span says " "), and stripping them all left a page without spaces for search
 * and copy, and made the self-check of a text edit refuse the edit. Now a span is then judged by its property list: removal only ever takes bytes away,
 * so a span that shows as many bytes as the LONGEST span that had the same property list before has lost nothing, whichever of them it was. It keeps its
 * keys; every other span with those keys loses them. When the state before could not be read completely, all of them do. */
#include <stdlib.h>
#include <string.h>

#include "mk_redact.h"

enum { T_NAME = 1, T_STR, T_HEX, T_NUM, T_OP, T_DOPEN, T_DCLOSE, T_AOPEN, T_ACLOSE };
typedef struct { int type; size_t a, b; } tok;

static int is_ws(int c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == 0; }
static int is_delim(int c) { return c == '(' || c == ')' || c == '<' || c == '>' || c == '[' || c == ']' || c == '/' || c == '%' || c == '{' || c == '}'; }

static int lex(fz_context *ctx, const unsigned char *s, size_t n, tok **out)
{
    size_t i = 0;
    int cnt = 0, cap = 256;
    tok *t = (tok *)fz_malloc(ctx, (size_t)cap * sizeof *t);
    while (i < n) {
        tok k;
        if (is_ws(s[i])) { i++; continue; }
        if (s[i] == '%') { while (i < n && s[i] != '\n' && s[i] != '\r') i++; continue; }
        k.a = i; k.type = T_OP;
        if (s[i] == '/') { i++; while (i < n && !is_ws(s[i]) && !is_delim(s[i])) i++; k.type = T_NAME; }
        else if (s[i] == '(') {
            int d = 1;
            i++;
            while (i < n && d > 0) { if (s[i] == '\\') i++; else if (s[i] == '(') d++; else if (s[i] == ')') d--; i++; }
            k.type = T_STR;
        } else if (s[i] == '<' && i + 1 < n && s[i + 1] == '<') { i += 2; k.type = T_DOPEN; }
        else if (s[i] == '>' && i + 1 < n && s[i + 1] == '>') { i += 2; k.type = T_DCLOSE; }
        else if (s[i] == '<') { while (i < n && s[i] != '>') i++; i++; k.type = T_HEX; }
        else if (s[i] == '[') { i++; k.type = T_AOPEN; }
        else if (s[i] == ']') { i++; k.type = T_ACLOSE; }
        else if (s[i] == '{' || s[i] == '}' || s[i] == ')' || s[i] == '>') { i++; }
        else {
            while (i < n && !is_ws(s[i]) && !is_delim(s[i])) i++;
            k.type = ((s[k.a] >= '0' && s[k.a] <= '9') || s[k.a] == '-' || s[k.a] == '+' || s[k.a] == '.') ? T_NUM : T_OP;
        }
        if (i > n) i = n;
        k.b = i;
        if (cnt == cap) { cap *= 2; t = (tok *)fz_realloc(ctx, t, (size_t)cap * sizeof *t); }
        t[cnt++] = k;
    }
    *out = t;
    return cnt;
}

static int is_op(const unsigned char *s, const tok *t, const char *name) { return t->type == T_OP && strlen(name) == t->b - t->a && memcmp(s + t->a, name, t->b - t->a) == 0; }

static int is_key(const unsigned char *s, const tok *t)       /* /ActualText, /Alt or /E */
{
    size_t n = t->b - t->a;
    return t->type == T_NAME && ((n == 11 && memcmp(s + t->a, "/ActualText", 11) == 0) || (n == 4 && memcmp(s + t->a, "/Alt", 4) == 0) || (n == 2 && memcmp(s + t->a, "/E", 2) == 0));
}

/* decoded length of a string token */
static int str_bytes(const unsigned char *s, const tok *t)
{
    size_t i;
    int c = 0;
    if (t->type == T_HEX) { for (i = t->a + 1; i < t->b; i++) if ((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f') || (s[i] >= 'A' && s[i] <= 'F')) c++; return (c + 1) / 2; }
    for (i = t->a + 1; i + 1 < t->b; i++) {
        if (s[i] == '\\') {
            i++;
            if (s[i] >= '0' && s[i] <= '7') { int k = 0; while (k < 2 && i + 1 < t->b - 1 && s[i + 1] >= '0' && s[i + 1] <= '7') { i++; k++; } c++; }
            else if (s[i] == '\r' || s[i] == '\n') { }
            else c++;
        } else c++;
    }
    return c;
}

typedef struct { int bytes, has_keys; size_t dict_a, dict_b; int dict_tok_a, dict_tok_b; } span;      /* dict_tok: token range of the inline dictionary */
typedef struct { span *v; int n, cap, too_deep; } spanlist;                                               /* too_deep: spans nested so far that bytes is not complete */

/* One pass over a stream: the spans in the order of their BDC/BMC. Spans that carry an inline property list with one of the keys have has_keys. */
static void spans_of(fz_context *ctx, const unsigned char *s, size_t n, spanlist *out, tok **toks_out, int *ntok_out)
{
    tok *t = NULL;
    int nt = lex(ctx, s, n, &t), i, open[64], nopen = 0, start = 0;
    memset(out, 0, sizeof *out);
    for (i = 0; i < nt; i++) {
        if (t[i].type != T_OP) continue;
        if (is_op(s, &t[i], "BDC") || is_op(s, &t[i], "BMC")) {
            span sp;
            int j, depth = 0;
            memset(&sp, 0, sizeof sp);
            sp.dict_tok_a = sp.dict_tok_b = -1;
            for (j = start; j < i; j++) {
                if (t[j].type == T_DOPEN) { if (depth == 0) sp.dict_tok_a = j; depth++; }
                else if (t[j].type == T_DCLOSE) { depth--; if (depth == 0) sp.dict_tok_b = j; }
                else if (depth == 1 && is_key(s, &t[j])) sp.has_keys = 1;
            }
            if (out->n == out->cap) { out->cap = out->cap ? out->cap * 2 : 16; out->v = (span *)fz_realloc(ctx, out->v, (size_t)out->cap * sizeof *out->v); }
            out->v[out->n] = sp;
            if (nopen < 64) open[nopen++] = out->n; else out->too_deep = 1;
            out->n++;
        } else if (is_op(s, &t[i], "EMC")) {
            if (nopen > 0) nopen--;
        } else if (is_op(s, &t[i], "Tj") || is_op(s, &t[i], "TJ") || is_op(s, &t[i], "'") || is_op(s, &t[i], "\"")) {
            int j, b = 0, k;
            for (j = start; j < i; j++) if (t[j].type == T_STR || t[j].type == T_HEX) b += str_bytes(s, &t[j]);
            for (k = 0; k < nopen; k++) out->v[open[k]].bytes += b;
        }
        start = i + 1;
    }
    *toks_out = t; *ntok_out = nt;
}

/* The property list of a span as one string, its tokens with a blank between them (malloc'd by fitz), or NULL when it has none. */
static char *span_label(fz_context *ctx, const unsigned char *s, const tok *t, const span *sp)
{
    size_t n = 1, w = 0;
    int j;
    char *o;
    if (sp->dict_tok_a < 0 || sp->dict_tok_b < sp->dict_tok_a) return NULL;
    for (j = sp->dict_tok_a; j <= sp->dict_tok_b; j++) n += t[j].b - t[j].a + 1;
    o = (char *)fz_malloc(ctx, n);
    for (j = sp->dict_tok_a; j <= sp->dict_tok_b; j++) {
        size_t k;
        for (k = t[j].a; k < t[j].b; k++) o[w++] = s[k] ? (char)s[k] : ' ';
        o[w++] = ' ';
    }
    o[w] = '\0';
    return o;
}

static int cmp_label(const void *a, const void *b)
{
    const rd_label *x = (const rd_label *)a, *y = (const rd_label *)b;
    int c = strcmp(x->text, y->text);
    return c ? c : (x->bytes < y->bytes) - (x->bytes > y->bytes);              /* the longest first */
}

/* The most bytes that a span with this property list showed before the filter, or -1. pre->label is sorted (cmp_label). */
static int label_bytes(const rd_spans *pre, const char *text)
{
    int lo = 0, hi = pre->nlabel;
    while (lo < hi) { int m = lo + (hi - lo) / 2; if (strcmp(pre->label[m].text, text) < 0) lo = m + 1; else hi = m; }
    return lo < pre->nlabel && strcmp(pre->label[lo].text, text) == 0 ? pre->label[lo].bytes : -1;
}

/* Removes the keys (and their values) from the inline dictionary of span k. Returns the new length of the edited copy in *outn (malloc'd). */
static unsigned char *strip_spans(fz_context *ctx, const unsigned char *s, size_t n, const tok *t, int nt, const spanlist *sl, const unsigned char *strip, size_t *outn, int *count)
{
    unsigned char *o = (unsigned char *)fz_malloc(ctx, n + 1);
    size_t w = 0, pos = 0;
    int k;
    (void)nt;
    *count = 0;
    for (k = 0; k < sl->n; k++) {
        int j, depth, a, b;
        if (!strip[k] || sl->v[k].dict_tok_a < 0 || sl->v[k].dict_tok_b < 0) continue;
        a = sl->v[k].dict_tok_a; b = sl->v[k].dict_tok_b;
        for (j = a + 1; j < b; ) {
            if (is_key(s, &t[j])) {
                int e = j + 1;
                depth = 0;
                /* the value: one token, or a balanced array or dictionary */
                if (e < b && (t[e].type == T_AOPEN || t[e].type == T_DOPEN)) {
                    do { if (t[e].type == T_AOPEN || t[e].type == T_DOPEN) depth++; else if (t[e].type == T_ACLOSE || t[e].type == T_DCLOSE) depth--; e++; } while (e < b && depth > 0);
                } else if (e < b) e++;
                memcpy(o + w, s + pos, t[j].a - pos); w += t[j].a - pos;
                pos = t[e - 1].b;
                j = e;
                (*count)++;
            } else j++;
        }
    }
    memcpy(o + w, s + pos, n - pos); w += n - pos;
    *outn = w;
    return o;
}

/* pre: the spans of this stream before the filter; all: those of the whole page, for the case that the counts do not agree. */
static int process_stream(fz_context *ctx, pdf_document *doc, pdf_obj *stm, const spanlist *pre, const rd_spans *all)
{
    fz_buffer *b = pdf_load_stream(ctx, stm);
    unsigned char *data = NULL, *edit = NULL;
    size_t n = 0, en = 0;
    spanlist sl;
    tok *t = NULL;
    int nt = 0, k, stripped = 0, any = 0;
    unsigned char *strip = NULL;
    fz_var(b); fz_var(edit); fz_var(t); fz_var(strip);
    memset(&sl, 0, sizeof sl);
    fz_try(ctx) {
        n = fz_buffer_storage(ctx, b, &data);
        spans_of(ctx, data, n, &sl, &t, &nt);
        strip = (unsigned char *)fz_calloc(ctx, (size_t)sl.n + 1, 1);
        for (k = 0; k < sl.n; k++) {
            if (!sl.v[k].has_keys) continue;
            if (pre && pre->n == sl.n) { if (sl.v[k].bytes < pre->v[k].bytes || sl.v[k].bytes == 0) strip[k] = 1; }
            else if (pre) {                                                /* the counts do not agree: keep only what cannot have lost anything */
                strip[k] = 1;
                if (all && !all->incomplete && !sl.too_deep && sl.v[k].bytes > 0) {
                    char *label = span_label(ctx, data, t, &sl.v[k]);
                    if (label && label_bytes(all, label) == sl.v[k].bytes) strip[k] = 0;
                    fz_free(ctx, label);
                }
            }
            else if (sl.v[k].bytes == 0) strip[k] = 1;
            any |= strip[k];
        }
        if (any) {
            fz_buffer *nb;
            edit = strip_spans(ctx, data, n, t, nt, &sl, strip, &en, &stripped);
            nb = fz_new_buffer_from_copied_data(ctx, edit, en);
            fz_try(ctx) pdf_update_stream(ctx, doc, stm, nb, 0);
            fz_always(ctx) fz_drop_buffer(ctx, nb);
            fz_catch(ctx) fz_rethrow(ctx);
        }
    }
    fz_always(ctx) {
        fz_free(ctx, edit); fz_free(ctx, strip); fz_free(ctx, t); fz_free(ctx, sl.v);
        fz_drop_buffer(ctx, b);
    }
    fz_catch(ctx)
        fz_rethrow(ctx);
    return stripped;
}

typedef struct {
    pdf_processor super;
    pdf_document *doc;
    rd_spans *out;               /* non-NULL when recording pre-redaction spans */
    const rd_spans *pre;         /* non-NULL when stripping post-redaction spans */
    int count_only, count, mismatch;
    int idx, stripped, depth;
    int vis[64], nvis;
} form_walk;

static void record_stream_spans(fz_context *ctx, pdf_document *doc, pdf_obj *res, pdf_obj *stm, int **bytes_out, int *n_out, rd_spans *all)
{
    fz_buffer *b = fz_new_buffer(ctx, 4096);
    pdf_processor *proc = NULL;
    unsigned char *data;
    size_t n;
    tok *t = NULL;
    int nt = 0, k;
    spanlist sl;
    fz_var(proc); fz_var(b); fz_var(t);
    memset(&sl, 0, sizeof sl);
    *bytes_out = NULL; *n_out = 0;
    fz_try(ctx) {
        proc = pdf_new_buffer_processor(ctx, b, 1, 0);
        pdf_process_contents(ctx, proc, doc, res, stm, NULL, NULL);
        pdf_close_processor(ctx, proc);
        n = fz_buffer_storage(ctx, b, &data);
        spans_of(ctx, data, n, &sl, &t, &nt);
        *n_out = sl.n;
        *bytes_out = (int *)fz_malloc(ctx, (size_t)(sl.n + 1) * sizeof(int));
        for (k = 0; k < sl.n; k++) (*bytes_out)[k] = sl.v[k].bytes;
        if (sl.too_deep) all->incomplete = 1;
        for (k = 0; k < sl.n; k++) {
            char *label = sl.v[k].has_keys ? span_label(ctx, data, t, &sl.v[k]) : NULL;
            if (!label) continue;
            if (all->nlabel == all->caplabel) {
                int nc = all->caplabel ? all->caplabel * 2 : 64;
                fz_try(ctx) all->label = (rd_label *)fz_realloc(ctx, all->label, (size_t)nc * sizeof *all->label);
                fz_catch(ctx) { fz_free(ctx, label); fz_rethrow(ctx); }
                all->caplabel = nc;
            }
            all->label[all->nlabel].text = label;
            all->label[all->nlabel++].bytes = sl.v[k].bytes;
        }
    }
    fz_always(ctx) {
        pdf_drop_processor(ctx, proc);
        fz_drop_buffer(ctx, b);
        fz_free(ctx, t); fz_free(ctx, sl.v);
    }
    fz_catch(ctx)
        fz_rethrow(ctx);
}

static int visited_has(const int *vis, int nvis, int num)
{
    int i;
    for (i = 0; i < nvis; i++) if (vis[i] == num) return 1;
    return 0;
}

/* Walks invoked Form XObjects in exact Do order (matching MuPDF's instance_forms = 1 which renames instanced forms to Fm0, Fm1, ... in Do order). */
static void fw_do_form(fz_context *ctx, pdf_processor *proc, const char *name, pdf_obj *xobj)
{
    form_walk *w = (form_walk *)proc;
    int num = pdf_to_num(ctx, xobj), pushed = 0;
    (void)name;
    if (!xobj || !pdf_is_stream(ctx, xobj)) return;
    if (w->depth > 12) { if (w->out) w->out->incomplete = 1; return; }
    if (num > 0 && visited_has(w->vis, w->nvis, num)) return;
    if (num > 0 && w->nvis < 64) { w->vis[w->nvis++] = num; pushed = 1; }
    w->depth++;
    fz_try(ctx) {
        if (w->count_only) {
            w->count++;
        } else if (w->out) {
            int *bytes = NULL, nb = 0;
            fz_try(ctx) record_stream_spans(ctx, w->doc, pdf_dict_get(ctx, xobj, PDF_NAME(Resources)), xobj, &bytes, &nb, w->out);
            fz_catch(ctx) { bytes = NULL; nb = 0; w->out->incomplete = 1; }
            if (w->out->nforms == w->out->capforms) {
                int nc = w->out->capforms ? w->out->capforms * 2 : 8;
                w->out->forms = (rd_form_spans *)fz_realloc(ctx, w->out->forms, (size_t)nc * sizeof *w->out->forms);
                w->out->capforms = nc;
            }
            w->out->forms[w->out->nforms].path[0] = '\0';
            w->out->forms[w->out->nforms].n = nb;
            w->out->forms[w->out->nforms].bytes = bytes;
            w->out->nforms++;
        } else if (w->mismatch) {
            spanlist sl = { NULL, -1, 0, 0 };
            w->stripped += process_stream(ctx, w->doc, xobj, &sl, w->pre);
        } else {
            const rd_form_spans *fp = (w->pre && w->idx < w->pre->nforms && w->pre->forms[w->idx].bytes) ? &w->pre->forms[w->idx] : NULL;
            w->idx++;
            if (fp) {
                spanlist sl;
                int j;
                memset(&sl, 0, sizeof sl);
                sl.v = (span *)fz_calloc(ctx, (size_t)(fp->n + 1), sizeof *sl.v);
                sl.n = sl.cap = fp->n;
                for (j = 0; j < fp->n; j++) sl.v[j].bytes = fp->bytes[j];
                fz_try(ctx) w->stripped += process_stream(ctx, w->doc, xobj, &sl, w->pre);
                fz_always(ctx) fz_free(ctx, sl.v);
                fz_catch(ctx) fz_rethrow(ctx);
            } else {
                w->stripped += process_stream(ctx, w->doc, xobj, NULL, NULL);
            }
        }
        pdf_process_contents(ctx, proc, w->doc, pdf_dict_get(ctx, xobj, PDF_NAME(Resources)), xobj, NULL, NULL);
    }
    fz_always(ctx) {
        w->depth--;
        if (pushed && w->nvis > 0) w->nvis--;
    }
    fz_catch(ctx) fz_report_error(ctx);
}

/* Every form that the resources reach, each once: a stream that has been stripped has nothing left to strip. */
static int forms_fallback(fz_context *ctx, pdf_document *doc, pdf_obj *page, pdf_obj *page_res)
{
    mk_reswalk w;
    mk_objset done;
    pdf_obj *res;
    int c = 0;
    memset(&w, 0, sizeof w);
    memset(&done, 0, sizeof done);
    fz_try(ctx) {
        mk_reswalk_push(ctx, &w, page, page_res, 0);
        while ((res = mk_reswalk_next(ctx, &w, NULL, NULL)) != NULL) {
            pdf_obj *xo = pdf_dict_get(ctx, res, PDF_NAME(XObject));
            int i, n = pdf_dict_len(ctx, xo);
            for (i = 0; i < n; i++) {
                pdf_obj *x = pdf_dict_get_val(ctx, xo, i);
                if (!pdf_name_eq(ctx, pdf_dict_get(ctx, x, PDF_NAME(Subtype)), PDF_NAME(Form)) || !pdf_is_stream(ctx, x)) continue;
                if (!mk_objset_new_obj(ctx, &done, x)) continue;
                c += process_stream(ctx, doc, x, NULL, NULL);
                mk_reswalk_push(ctx, &w, x, pdf_dict_get(ctx, x, PDF_NAME(Resources)), 0);
            }
        }
    }
    fz_always(ctx) { mk_reswalk_drop(ctx, &w); mk_objset_drop(ctx, &done); }
    fz_catch(ctx) fz_rethrow(ctx);
    return c;
}

/* MuPDF's normalised form of a page's contents and invoked Form XObjects (in Do order) before the filter (WP-4.7, R12). */
void rd_spans_before(fz_context *ctx, pdf_document *doc, pdf_page *page, rd_spans *out)
{
    form_walk *w = NULL;
    memset(out, 0, sizeof *out);
    record_stream_spans(ctx, doc, pdf_page_resources(ctx, page), pdf_page_contents(ctx, page), &out->bytes, &out->n, out);
    fz_var(w);
    fz_try(ctx) {
        w = (form_walk *)pdf_new_processor(ctx, (int)sizeof *w);
        w->super.op_Do_form = fw_do_form;
        w->doc = doc;
        w->out = out;
        pdf_process_contents(ctx, &w->super, doc, pdf_page_resources(ctx, page), pdf_page_contents(ctx, page), NULL, NULL);
        pdf_close_processor(ctx, &w->super);
    }
    fz_always(ctx) pdf_drop_processor(ctx, w ? &w->super : NULL);
    fz_catch(ctx) { out->incomplete = 1; fz_report_error(ctx); }
    if (out->nlabel > 1) qsort(out->label, (size_t)out->nlabel, sizeof *out->label, cmp_label);
}

void rd_spans_free(fz_context *ctx, rd_spans *sp)
{
    int i;
    fz_free(ctx, sp->bytes);
    for (i = 0; i < sp->nforms; i++) fz_free(ctx, sp->forms[i].bytes);
    fz_free(ctx, sp->forms);
    for (i = 0; i < sp->nlabel; i++) fz_free(ctx, sp->label[i].text);
    fz_free(ctx, sp->label);
    memset(sp, 0, sizeof *sp);
}

int rd_strip_actualtext(fz_context *ctx, pdf_document *doc, pdf_page *page, const rd_spans *pre)
{
    pdf_obj *c = pdf_dict_get(ctx, page->obj, PDF_NAME(Contents));
    int n = 0;
    form_walk *w = NULL;
    if (pdf_is_array(ctx, c)) {
        int i, len = pdf_array_len(ctx, c);
        for (i = 0; i < len; i++) n += process_stream(ctx, doc, pdf_array_get(ctx, c, i), NULL, NULL);
    } else if (c && pdf_is_stream(ctx, c)) {
        spanlist sl;
        int k;
        memset(&sl, 0, sizeof sl);
        if (pre) {                                                    /* the comparison needs only the byte counts of the spans before the filter */
            sl.v = (span *)fz_calloc(ctx, (size_t)(pre->n + 1), sizeof *sl.v);
            sl.n = sl.cap = pre->n;
            for (k = 0; k < pre->n; k++) sl.v[k].bytes = pre->bytes[k];
        }
        fz_try(ctx) n += process_stream(ctx, doc, c, pre ? &sl : NULL, pre);
        fz_always(ctx) fz_free(ctx, sl.v);
        fz_catch(ctx) fz_rethrow(ctx);
    }
    fz_var(w);
    {
        int post_nforms = 0, mismatch = 0;
        if (pre) {
            fz_try(ctx) {
                w = (form_walk *)pdf_new_processor(ctx, (int)sizeof *w);
                w->super.op_Do_form = fw_do_form;
                w->doc = doc;
                w->count_only = 1;
                pdf_process_contents(ctx, &w->super, doc, pdf_page_resources(ctx, page), pdf_page_contents(ctx, page), NULL, NULL);
                pdf_close_processor(ctx, &w->super);
                post_nforms = w->count;
            }
            fz_always(ctx) { pdf_drop_processor(ctx, w ? &w->super : NULL); w = NULL; }
            fz_catch(ctx) fz_report_error(ctx);
            mismatch = (post_nforms != pre->nforms);
        }
        fz_try(ctx) {
            w = (form_walk *)pdf_new_processor(ctx, (int)sizeof *w);
            w->super.op_Do_form = fw_do_form;
            w->doc = doc;
            w->pre = pre;
            w->mismatch = mismatch;
            pdf_process_contents(ctx, &w->super, doc, pdf_page_resources(ctx, page), pdf_page_contents(ctx, page), NULL, NULL);
            pdf_close_processor(ctx, &w->super);
            n += w->stripped;
        }
        fz_always(ctx) pdf_drop_processor(ctx, w ? &w->super : NULL);
        fz_catch(ctx) fz_report_error(ctx);
    }
    n += forms_fallback(ctx, doc, page->obj, pdf_dict_get_inheritable(ctx, page->obj, PDF_NAME(Resources)));
    return n;
}
