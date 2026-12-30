/* mk_richtext.c: rich text (an annotation's /RC, a field's /RV: XHTML in a string or a stream) as the words a reader sees (1.0.1; declared in mk_priv.h).
 *
 * A number of which one half is bold stands in the file as "010-12<b>34-5678</b>": no search of the string finds it. The scan, the sanitise step, the sweep and the verifier (V3, V11) read rich
 * text through mk_markup_text and nowhere else. A tag of the text flow (b, i, span ...) leaves nothing behind, a block tag (p, br, div, li, a table cell ...) ends the line, the content of a
 * style or script element is no text, a line break of the source is a space, and the character references are decoded after the tags are gone. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_priv.h"
#include "mk_text.h"

static int is_alpha(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

/* the length of the tag that begins at s ("<b>", "</p>", "<?xml ...?>", "<!-- ... -->"), 0 when it is a "<" of the text */
static size_t tag_len(const char *s)
{
    const char *e;
    if (s[0] != '<' || !(is_alpha(s[1]) || s[1] == '/' || s[1] == '?' || s[1] == '!')) return 0;
    if (!strncmp(s, "<!--", 4)) { e = strstr(s + 4, "-->"); return e ? (size_t)(e + 3 - s) : 0; }
    e = strchr(s, '>');
    return e ? (size_t)(e + 1 - s) : 0;
}

static int tag_is(const char *s, const char *name)                          /* s: at the "<" */
{
    const char *p = s + 1;
    if (*p == '/') p++;
    for (; *name; name++, p++) if (lower((unsigned char)*p) != *name) return 0;
    return !is_alpha((unsigned char)*p) && !(*p >= '0' && *p <= '9');
}

static int is_block(const char *s)
{
    static const char *const k[] = { "p", "br", "div", "li", "ul", "ol", "tr", "td", "th", "table", "h1", "h2", "h3", "h4", "h5", "h6", "body", "hr", "pre", "blockquote" };
    size_t i;
    for (i = 0; i < sizeof k / sizeof *k; i++) if (tag_is(s, k[i])) return 1;
    return 0;
}

char *mk_markup_text(const char *utf8)
{
    char *out, *w;
    int tags = 0;
    mk_dec d;
    if (!utf8 || !strchr(utf8, '<')) return NULL;
    if (!(w = out = (char *)malloc(strlen(utf8) + 2))) return NULL;
    while (*utf8) {
        size_t n = tag_len(utf8);
        if (n) {
            const char *end = tag_is(utf8, "style") ? "</style" : tag_is(utf8, "script") ? "</script" : NULL;
            const char *stop = end && utf8[1] != '/' && utf8[n - 2] != '/' ? strstr(utf8 + n, end) : NULL;
            if (is_block(utf8) && w > out && w[-1] != '\n') *w++ = '\n';
            utf8 = stop ? stop : utf8 + n;
            tags++;
            continue;
        }
        *w++ = *utf8 == '\n' || *utf8 == '\r' ? ' ' : *utf8;
        utf8++;
    }
    *w = '\0';
    if (!tags) { free(out); return NULL; }
    if (mk_dec_run(MK_DEC_ENTITY, out, &d) > 0) { free(out); out = d.s; d.s = NULL; mk_dec_free(&d); }
    return out;
}

/* The value of a /RC or /RV key (a string or a stream) as UTF-8, tags included: malloc'd, NULL when it is neither or holds nothing. */
char *mk_rich_source(fz_context *ctx, pdf_obj *o)
{
    char *s, *out;
    if (!o || !(pdf_is_string(ctx, o) || pdf_is_stream(ctx, o))) return NULL;
    s = pdf_load_stream_or_string_as_utf8(ctx, o);
    out = s && s[0] ? (char *)malloc(strlen(s) + 1) : NULL;
    if (out) strcpy(out, s);
    fz_free(ctx, s);
    return out;
}

static const char *skip_ws(const char *s) { while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++; return s; }

static int same_words(const char *a, const char *b)                         /* equal but for white space */
{
    for (a = skip_ws(a), b = skip_ws(b); *a && *a == *b; a = skip_ws(a + 1), b = skip_ws(b + 1)) { }
    return *a == *b;
}

char *mk_rich_text(fz_context *ctx, pdf_obj *annot)
{
    char *src = mk_rich_source(ctx, pdf_dict_get(ctx, annot, PDF_NAME(RC))), *t = NULL;
    pdf_obj *c = pdf_dict_get(ctx, annot, PDF_NAME(Contents));
    if (!src) return NULL;
    t = mk_markup_text(src);
    if (!t) { t = src; src = NULL; }                                        /* no tag in it: the words as they are */
    free(src);
    fz_try(ctx) { if (c && pdf_is_string(ctx, c) && same_words(t, pdf_to_text_string(ctx, c))) { free(t); t = NULL; } }
    fz_catch(ctx) fz_report_error(ctx);
    return t;
}

/* ------------------------------------------------------------------ the texts of a form field (1.1), the names of the places */

const char *mk_np_where(char *buf, const char *kind, const char *key)
{
    size_t n;
    if (snprintf(buf, 48, "%s%s%s", kind, key && *key ? ":" : "", key ? key : "") < 48) return buf;
    for (n = 47; n > 0 && ((unsigned char)buf[n - 1] & 0xC0) == 0x80; n--) { }                            /* the last character: whole, or not at all */
    if (n > 0 && (unsigned char)buf[n - 1] >= 0xC0 && 47 - (n - 1) < (size_t)((unsigned char)buf[n - 1] >= 0xF0 ? 4 : (unsigned char)buf[n - 1] >= 0xE0 ? 3 : 2)) buf[n - 1] = '\0';
    return buf;
}

static void field_text(fz_context *ctx, pdf_obj *v, const char *place, int depth, mk_field_text_fn *fn, void *arg)
{
    char *s = NULL;
    int i;
    if (pdf_is_array(ctx, v)) { for (i = 0; depth < 3 && i < pdf_array_len(ctx, v); i++) field_text(ctx, pdf_array_get(ctx, v, i), place, depth + 1, fn, arg); return; }
    if (!pdf_is_string(ctx, v) && !pdf_is_stream(ctx, v)) return;
    fz_var(s);
    fz_try(ctx) { s = pdf_load_stream_or_string_as_utf8(ctx, v); if (s && s[0]) fn(ctx, arg, place, s); }
    fz_always(ctx) fz_free(ctx, s);
    fz_catch(ctx) fz_rethrow(ctx);
}

void mk_field_texts(fz_context *ctx, pdf_obj *f, mk_field_text_fn *fn, void *arg)
{
    pdf_obj *v = pdf_dict_get(ctx, f, PDF_NAME(V)), *rv = pdf_dict_get(ctx, f, PDF_NAME(RV));
    char *src = NULL, *words = NULL, *val = NULL;
    field_text(ctx, v, "form", 0, fn, arg);
    field_text(ctx, pdf_dict_get(ctx, f, PDF_NAME(DV)), "form-default", 0, fn, arg);
    fz_var(src); fz_var(words); fz_var(val);
    fz_try(ctx) {
        if (rv && (src = mk_rich_source(ctx, rv)) != NULL) {
            const char *t = (words = mk_markup_text(src)) != NULL ? words : src;
            val = mk_rich_source(ctx, v);
            if (!val || !same_words(t, val)) fn(ctx, arg, "form-richtext", t);
        }
    }
    fz_always(ctx) { free(src); free(words); free(val); }
    fz_catch(ctx) fz_rethrow(ctx);
    field_text(ctx, pdf_dict_get(ctx, f, PDF_NAME(TU)), "form-tooltip", 0, fn, arg);
    field_text(ctx, pdf_dict_get(ctx, f, PDF_NAME(Opt)), "form-option", 0, fn, arg);                 /* a choice is a string, or the pair of what is sent and what is shown */
}

const char *mk_field_key(int key)
{
    static const char *const k[MK_FIELD_KEYS] = { "V", "DV", "RV", "TU", "Opt" };
    return k[key];
}

static void field_part(fz_context *ctx, int key, pdf_obj *v, int depth, mk_field_part_fn *fn, void *arg)
{
    int i;
    if (!v) return;
    fn(ctx, arg, key, v);
    if (pdf_is_array(ctx, v)) for (i = 0; depth < 3 && i < pdf_array_len(ctx, v); i++) field_part(ctx, key, pdf_array_get(ctx, v, i), depth + 1, fn, arg);
}

void mk_field_parts(fz_context *ctx, pdf_obj *f, mk_field_part_fn *fn, void *arg)
{
    int i;
    for (i = 0; i < MK_FIELD_KEYS; i++) field_part(ctx, i, pdf_dict_gets(ctx, f, mk_field_key(i)), 0, fn, arg);
}
