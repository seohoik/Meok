/* mk_xmp.c: the document properties in the XMP packet of the catalog (1.0.3).
 *
 * A PDF states its title, author, subject and keywords twice: in the Info dictionary and in an XML packet (/Metadata of the catalog). mk_set_metadata changed the first only, so an author
 * that was cleared in the properties was still in the file. Here the packet follows, element by element: the rest of it stays as it is, since it may say that the file is PDF/A or hold data
 * of another program. A packet that cannot be read (not UTF-8, not well formed, damaged) goes as a whole when a property changes: what cannot be read cannot be shown to be clean.
 *
 * The packet is edited as text. The names are found by their namespace, whatever prefix the writer chose, as an element or as an attribute of rdf:Description. A changed author is also
 * replaced where another property holds exactly the same name (a contributor, a custom field). */
#include <stdlib.h>
#include <string.h>

#include "mk_priv.h"
#include "mk_text.h"

enum { NS_DC = 1, NS_PDF, NS_XMP, NS_PDFX, NS_RDF, NS_PDFA };
static const struct { const char *uri; int ns; } k_ns[] = {
    { "http://purl.org/dc/elements/1.1/", NS_DC }, { "http://ns.adobe.com/pdf/1.3/", NS_PDF }, { "http://ns.adobe.com/xap/1.0/", NS_XMP }, { "http://ns.adobe.com/pdfx/1.3/", NS_PDFX },
    { "http://www.w3.org/1999/02/22-rdf-syntax-ns#", NS_RDF }, { "http://www.aiim.org/pdfa/ns/", NS_PDFA },      /* the last one is the start of several */
};
/* list: how the value is written, 0 plain, S a sequence, B a bag (one entry per keyword), A an alternative by language */
static const struct { const char *key; int ns; const char *name; char list; } k_prop[] = {
    { "Title", NS_DC, "title", 'A' }, { "Title", NS_PDF, "Title", 0 }, { "Title", NS_XMP, "Title", 0 }, { "Title", NS_PDFX, "Title", 0 },
    { "Author", NS_DC, "creator", 'S' }, { "Author", NS_PDF, "Author", 0 }, { "Author", NS_XMP, "Author", 0 }, { "Author", NS_PDFX, "Author", 0 },
    { "Subject", NS_DC, "description", 'A' }, { "Subject", NS_PDF, "Subject", 0 }, { "Subject", NS_XMP, "Description", 0 }, { "Subject", NS_PDFX, "Subject", 0 },
    { "Keywords", NS_PDF, "Keywords", 0 }, { "Keywords", NS_DC, "subject", 'B' }, { "Keywords", NS_XMP, "Keywords", 0 }, { "Keywords", NS_PDFX, "Keywords", 0 },
    { "Creator", NS_XMP, "CreatorTool", 0 }, { "Creator", NS_PDF, "Creator", 0 }, { "Creator", NS_PDFX, "Creator", 0 },
    { "Producer", NS_PDF, "Producer", 0 }, { "Producer", NS_PDFX, "Producer", 0 },
};

/* ---------------------------------------------------------------- reading the text */

typedef struct { const char *b; size_t n; } span;
enum { T_END = 0, T_OPEN, T_CLOSE, T_EMPTY, T_OTHER, T_BAD };
typedef struct { int kind; const char *b, *e; span name; } tag;          /* [b, e): the whole tag */
typedef struct { const char *b; span name, val; } attr;                  /* b: the white space before it */
typedef struct { struct { span p; int ns; } v[64]; int n; } nsmap;

static int is_ws(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
static int span_eq(span a, span b) { return a.n == b.n && !memcmp(a.b, b.b, a.n); }
static int starts(span a, const char *w) { size_t n = strlen(w); return a.n >= n && !memcmp(a.b, w, n); }

static tag next_tag(const char *p)                                        /* the first tag at or after p */
{
    tag t = { T_END, NULL, NULL, { NULL, 0 } };
    const char *q;
    if (!(p = strchr(p, '<'))) return t;
    t.b = p; t.kind = T_OTHER;
    if (!strncmp(p, "<?", 2)) q = strstr(p, "?>"), t.e = q ? q + 2 : NULL;
    else if (!strncmp(p, "<!--", 4)) q = strstr(p + 4, "-->"), t.e = q ? q + 3 : NULL;
    else if (!strncmp(p, "<![CDATA[", 9)) q = strstr(p, "]]>"), t.e = q ? q + 3 : NULL;
    else if (p[1] == '!') t.e = NULL;                                     /* a document type may define entities: not in XMP */
    else {
        char quote = 0;
        t.kind = p[1] == '/' ? T_CLOSE : T_OPEN;
        t.name.b = p + 1 + (t.kind == T_CLOSE);
        for (q = t.name.b; *q && !is_ws(*q) && *q != '>' && *q != '/' && *q != '<'; q++) t.name.n++;
        for (; *q && (quote || (*q != '>' && *q != '<')); q++) if (quote ? *q == quote : *q == '"' || *q == '\'') quote = quote ? 0 : *q;
        if (*q == '>' && t.name.n) { t.e = q + 1; if (t.kind == T_OPEN && q[-1] == '/') t.kind = T_EMPTY; }
    }
    if (!t.e) t.kind = T_BAD;
    return t;
}

static int next_attr(const tag *t, const char **p, attr *a)               /* 1 an attribute, 0 no more, -1 not well formed; *p starts at the end of the tag's name */
{
    const char *q = *p, *e = t->e - (t->kind == T_EMPTY ? 2 : 1);
    char quote;
    a->b = q;
    while (q < e && is_ws(*q)) q++;
    if (q >= e) return 0;
    a->name.b = q;
    while (q < e && !is_ws(*q) && *q != '=') q++;
    a->name.n = (size_t)(q - a->name.b);
    while (q < e && is_ws(*q)) q++;
    if (q >= e || *q++ != '=' || !a->name.n) return -1;
    while (q < e && is_ws(*q)) q++;
    if (q >= e || (*q != '"' && *q != '\'')) return -1;
    quote = *q++;
    a->val.b = q;
    while (q < e && *q != quote) q++;
    if (q >= e) return -1;
    a->val.n = (size_t)(q - a->val.b);
    *p = q + 1;
    return 1;
}

static const char *after_name(const tag *t) { return t->name.b + t->name.n; }

static const char *close_of(const tag *t, tag *close)                     /* past the end tag of an element, NULL when it has none */
{
    const char *p = t->e;
    int depth = 1;
    for (;;) {
        tag x = next_tag(p);
        if (x.kind == T_END || x.kind == T_BAD) return NULL;
        if (x.kind == T_OPEN && span_eq(x.name, t->name)) depth++;
        if (x.kind == T_CLOSE && span_eq(x.name, t->name) && --depth == 0) { if (close) *close = x; return x.e; }
        p = x.e;
    }
}

static int read_ns(const char *s, nsmap *m)                               /* every prefix that stands for one of the namespaces above; 0 when the text is not well formed */
{
    m->n = 0;
    for (;;) {
        tag t = next_tag(s);
        const char *p;
        attr a;
        int r, i, k;
        if (t.kind == T_END) return 1;
        if (t.kind == T_BAD) return 0;
        s = t.e;
        if (t.kind != T_OPEN && t.kind != T_EMPTY) continue;
        for (p = after_name(&t); (r = next_attr(&t, &p, &a)) > 0; ) {
            span pre = { a.name.b + 6, a.name.n - 6 };
            if (!starts(a.name, "xmlns") || (a.name.n > 5 && a.name.b[5] != ':')) continue;
            if (a.name.n == 5) { pre.b = a.name.b; pre.n = 0; }           /* the default namespace: a name without a prefix */
            for (i = 0; i < (int)(sizeof k_ns / sizeof *k_ns); i++) {
                if (!starts(a.val, k_ns[i].uri) || (k_ns[i].ns != NS_PDFA && a.val.n != strlen(k_ns[i].uri))) continue;
                for (k = 0; k < m->n && !(m->v[k].ns == k_ns[i].ns && span_eq(m->v[k].p, pre)); k++) { }
                if (k < m->n) break;
                if (m->n == (int)(sizeof m->v / sizeof *m->v)) return 0;
                m->v[m->n].p = pre; m->v[m->n++].ns = k_ns[i].ns;
                break;
            }
        }
        if (r < 0) return 0;
    }
}

static span prefix_of(span name)
{
    const char *c = (const char *)memchr(name.b, ':', name.n);
    span p = { name.b, c ? (size_t)(c - name.b) : 0 };
    return p;
}

static int is_ns(const nsmap *m, span name, int ns)
{
    span p = prefix_of(name);
    int i;
    for (i = 0; i < m->n; i++) if (m->v[i].ns == ns && span_eq(m->v[i].p, p)) return 1;
    return 0;
}

static int prop_of(const nsmap *m, span name, const char *key)            /* the row of k_prop when this name is the property, else -1 */
{
    size_t pn = prefix_of(name).n, skip = pn ? pn + 1 : 0;
    int i;
    for (i = 0; i < (int)(sizeof k_prop / sizeof *k_prop); i++)
        if (!strcmp(k_prop[i].key, key) && strlen(k_prop[i].name) == name.n - skip && !memcmp(name.b + skip, k_prop[i].name, name.n - skip) && is_ns(m, name, k_prop[i].ns)) return i;
    return -1;
}

static char *plain(fz_context *ctx, const char *b, const char *e)         /* a text or a value as a person reads it: trimmed, the entities decoded; free with fz_free */
{
    mk_dec d;
    char *s, *r;
    int k;
    while (b < e && is_ws(*b)) b++;
    while (e > b && is_ws(e[-1])) e--;
    s = (char *)fz_malloc(ctx, (size_t)(e - b) + 1);
    memcpy(s, b, (size_t)(e - b));
    s[e - b] = 0;
    memset(&d, 0, sizeof d);
    k = mk_dec_run(MK_DEC_ENTITY, s, &d);
    if (k <= 0) { if (k < 0) { fz_free(ctx, s); fz_throw(ctx, FZ_ERROR_SYSTEM, "out of memory"); } return s; }
    fz_free(ctx, s);
    r = NULL;
    fz_var(r);
    fz_try(ctx) { r = (char *)fz_malloc(ctx, (size_t)d.n + 1); memcpy(r, d.s, (size_t)d.n); r[d.n] = 0; }
    fz_always(ctx) mk_dec_free(&d);
    fz_catch(ctx) fz_rethrow(ctx);
    return r;
}

static int same_text(fz_context *ctx, const char *b, const char *e, const char *want)
{
    char *s = plain(ctx, b, e);
    int r = s[0] && !strcmp(s, want);
    fz_free(ctx, s);
    return r;
}

/* ---------------------------------------------------------------- writing it again */

static void put(fz_context *ctx, fz_buffer *o, const char *b, const char *e) { if (e > b) fz_append_data(ctx, o, b, (size_t)(e - b)); }

static void put_text(fz_context *ctx, fz_buffer *o, const char *b, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)b[i];
        if (c == '&') fz_append_string(ctx, o, "&amp;");
        else if (c == '<') fz_append_string(ctx, o, "&lt;");
        else if (c == '>') fz_append_string(ctx, o, "&gt;");
        else if (c == '"') fz_append_string(ctx, o, "&quot;");
        else fz_append_byte(ctx, o, c < 32 ? ' ' : c);                    /* most control characters are not allowed in XML */
    }
}

static void put_rdf(fz_context *ctx, fz_buffer *o, const char *open, span rdf, const char *rest)      /* "<", the prefix, ":li>" */
{
    fz_append_string(ctx, o, open);
    fz_append_data(ctx, o, rdf.b, rdf.n);
    fz_append_string(ctx, o, rest);
}

static int put_prop(fz_context *ctx, fz_buffer *o, const nsmap *m, const tag *t, char list, const char *val)      /* the whole element with the new value; 0 when it cannot be written */
{
    const char *kind = list == 'S' ? ":Seq>" : list == 'B' ? ":Bag>" : ":Alt>", *p, *q;
    span rdf = { NULL, 0 };
    attr a;
    int i;
    for (i = 0; i < m->n && !rdf.b; i++) if (m->v[i].ns == NS_RDF && m->v[i].p.n) rdf = m->v[i].p;
    if (list && !rdf.b) return 0;
    fz_append_byte(ctx, o, '<');
    fz_append_data(ctx, o, t->name.b, t->name.n);
    for (p = after_name(t); next_attr(t, &p, &a) > 0; ) if (starts(a.name, "xmlns")) put(ctx, o, a.b, p);      /* a namespace that the element itself names */
    fz_append_byte(ctx, o, '>');
    if (list) {
        put_rdf(ctx, o, "<", rdf, kind);
        for (p = val; *p; p = q) {
            const char *b = p, *e;
            for (q = p; *q && !(list == 'B' && (*q == ',' || *q == ';')); q++) { }
            e = q;
            if (*q) q++;
            while (b < e && is_ws(*b)) b++;
            while (e > b && is_ws(e[-1])) e--;
            if (e == b) continue;
            put_rdf(ctx, o, "<", rdf, list == 'A' ? ":li xml:lang=\"x-default\">" : ":li>");
            put_text(ctx, o, b, (size_t)(e - b));
            put_rdf(ctx, o, "</", rdf, ":li>");
        }
        put_rdf(ctx, o, "</", rdf, kind);
    } else put_text(ctx, o, val, strlen(val));
    fz_append_string(ctx, o, "</");
    fz_append_data(ctx, o, t->name.b, t->name.n);
    fz_append_byte(ctx, o, '>');
    return 1;
}

static int put_tag(fz_context *ctx, fz_buffer *o, const nsmap *m, const tag *t, const char *key, const char *who, const char *val)      /* a start tag, its attributes with the new value */
{
    const char *p = after_name(t), *from = t->b;
    attr a;
    int r;
    while ((r = next_attr(t, &p, &a)) > 0) {
        int prop = memchr(a.name.b, ':', a.name.n) && prop_of(m, a.name, key) >= 0;
        if (!prop && !(who && !starts(a.name, "xml") && !is_ns(m, a.name, NS_RDF) && !is_ns(m, a.name, NS_PDFA) && same_text(ctx, a.val.b, a.val.b + a.val.n, who))) continue;
        put(ctx, o, from, prop && !val[0] ? a.b : a.val.b);
        if (!prop || val[0]) { put_text(ctx, o, val, strlen(val)); from = a.val.b + a.val.n; } else from = p;
    }
    if (r < 0) return 0;
    put(ctx, o, from, t->e);
    return 1;
}

static int edit(fz_context *ctx, fz_buffer *o, const char *s, const char *key, const char *old, const char *val)       /* 1 done, 0 not well formed */
{
    nsmap m;
    const char *who = !strcmp(key, "Author") && old[0] ? old : NULL;
    int pdfa = 0;                                                          /* inside an element of PDF/A: the statement of what the file is, and its schemas */
    if (!read_ns(s, &m)) return 0;
    for (;;) {
        tag t = next_tag(s);
        int k;
        if (t.kind == T_BAD) return 0;
        if (t.kind == T_END) { put(ctx, o, s, s + strlen(s)); return 1; }
        if (who && !pdfa && same_text(ctx, s, t.b, who)) put_text(ctx, o, val, strlen(val)); else put(ctx, o, s, t.b);
        s = t.e;
        if (t.kind != T_OPEN && t.kind != T_EMPTY) { put(ctx, o, t.b, t.e); continue; }
        pdfa = is_ns(&m, t.name, NS_PDFA);
        k = prop_of(&m, t.name, key);
        if (k < 0) { if (!put_tag(ctx, o, &m, &t, key, who, val)) return 0; continue; }
        if (t.kind == T_OPEN && !(s = close_of(&t, NULL))) return 0;
        if (val[0] && !put_prop(ctx, o, &m, &t, k_prop[k].list, val)) return 0;
    }
}

/* ---------------------------------------------------------------- the packet of the document */

static pdf_obj *packet(fz_context *ctx, pdf_document *pdf)                /* borrowed; NULL when the document has none */
{
    pdf_obj *md = pdf_dict_getl(ctx, pdf_trailer(ctx, pdf), PDF_NAME(Root), PDF_NAME(Metadata), NULL);
    return pdf_is_stream(ctx, md) ? md : NULL;
}

static fz_buffer *load(fz_context *ctx, pdf_obj *md, const char **text)    /* *text: NULL when it cannot be read as UTF-8 */
{
    fz_buffer *b = NULL;
    *text = NULL;
    fz_var(b);
    fz_try(ctx) {
        unsigned char *d;
        size_t n;
        b = pdf_load_stream(ctx, md);
        n = fz_buffer_storage(ctx, b, &d);
        while (n && !d[n - 1]) n--;                                        /* padding */
        if (strlen(fz_string_from_buffer(ctx, b)) == n) *text = fz_string_from_buffer(ctx, b);      /* UTF-16 has a zero byte in every character of a tag */
    }
    fz_catch(ctx) { fz_rethrow_if(ctx, FZ_ERROR_SYSTEM); fz_report_error(ctx); }
    return b;
}

void mk_xmp_set(fz_context *ctx, pdf_document *pdf, const char *key, const char *old, const char *value)
{
    pdf_obj *md = packet(ctx, pdf);
    fz_buffer *b = NULL, *o = NULL;
    const char *s = NULL;
    if (!md) return;
    fz_var(b); fz_var(o);
    fz_try(ctx) {
        b = load(ctx, md, &s);
        o = fz_new_buffer(ctx, 1024);
        if (!s || !edit(ctx, o, s, key, old, value)) pdf_dict_del(ctx, pdf_dict_get(ctx, pdf_trailer(ctx, pdf), PDF_NAME(Root)), PDF_NAME(Metadata));
        else if (strcmp(s, fz_string_from_buffer(ctx, o))) pdf_update_stream(ctx, pdf, md, o, 0);
    }
    fz_always(ctx) { fz_drop_buffer(ctx, b); fz_drop_buffer(ctx, o); }
    fz_catch(ctx) fz_rethrow(ctx);
}

static void take(fz_context *ctx, const char *b, const char *e, const char *sep, char *out, size_t cap)
{
    char *s = plain(ctx, b, e);
    size_t n = strlen(out);
    if (s[0]) snprintf(out + n, cap - n, "%s%s", n ? sep : "", s);
    fz_free(ctx, s);
}

void mk_xmp_get(fz_context *ctx, pdf_document *pdf, const char *key, char *out, size_t cap)
{
    pdf_obj *md = packet(ctx, pdf);
    const char *s = NULL, *sep = !strcmp(key, "Author") ? "; " : ", ";
    fz_buffer *b = NULL;
    nsmap m;
    out[0] = 0;
    if (!md) return;
    fz_var(b);
    fz_try(ctx) {
        b = load(ctx, md, &s);
        if (s && !read_ns(s, &m)) s = NULL;
        while (s && !out[0]) {
            tag t = next_tag(s), c, x;
            const char *p;
            attr a;
            int k;
            if (t.kind == T_END || t.kind == T_BAD) break;
            s = t.e;
            if (t.kind != T_OPEN && t.kind != T_EMPTY) continue;
            for (p = after_name(&t); next_attr(&t, &p, &a) > 0 && !out[0]; )
                if (memchr(a.name.b, ':', a.name.n) && prop_of(&m, a.name, key) >= 0) take(ctx, a.val.b, a.val.b + a.val.n, "", out, cap);
            if (out[0] || t.kind != T_OPEN || (k = prop_of(&m, t.name, key)) < 0 || !close_of(&t, &c)) continue;
            for (p = t.e; p <= c.b; p = x.e) {
                x = next_tag(p);
                take(ctx, p, x.b, sep, out, cap);
                if (out[0] && k_prop[k].list == 'A') break;               /* the first language is the default one */
            }
        }
    }
    fz_always(ctx) fz_drop_buffer(ctx, b);
    fz_catch(ctx) fz_rethrow(ctx);
}
