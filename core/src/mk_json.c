/* mk_json.c: small JSON writer and strict reader (design 4.4, 4.5).
 * Includes no MuPDF header (module rule, design 4.4). All text is UTF-8. */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "meok/core.h"

/* ====================================================================== UTF-8 helper */

/* Decodes one scalar value. Returns its length in bytes (1 to 4), or 0 if p starts an invalid sequence
 * (stray continuation byte, truncated, overlong, surrogate, above U+10FFFF). */
static int utf8_decode(const unsigned char *p, size_t n, uint32_t *cp)
{
    unsigned c = p[0];
    if (c < 0x80) { *cp = c; return 1; }
    if (c >= 0xC2 && c <= 0xDF) {
        if (n < 2 || (p[1] & 0xC0) != 0x80) return 0;
        *cp = ((uint32_t)(c & 0x1F) << 6) | (p[1] & 0x3F);
        return 2;
    }
    if (c >= 0xE0 && c <= 0xEF) {
        uint32_t v;
        if (n < 3 || (p[1] & 0xC0) != 0x80 || (p[2] & 0xC0) != 0x80) return 0;
        v = ((uint32_t)(c & 0x0F) << 12) | ((uint32_t)(p[1] & 0x3F) << 6) | (p[2] & 0x3F);
        if (v < 0x800 || (v >= 0xD800 && v <= 0xDFFF)) return 0;
        *cp = v;
        return 3;
    }
    if (c >= 0xF0 && c <= 0xF4) {
        uint32_t v;
        if (n < 4 || (p[1] & 0xC0) != 0x80 || (p[2] & 0xC0) != 0x80 || (p[3] & 0xC0) != 0x80) return 0;
        v = ((uint32_t)(c & 0x07) << 18) | ((uint32_t)(p[1] & 0x3F) << 12) | ((uint32_t)(p[2] & 0x3F) << 6) | (p[3] & 0x3F);
        if (v < 0x10000 || v > 0x10FFFF) return 0;
        *cp = v;
        return 4;
    }
    return 0;
}

static int utf8_encode(uint32_t cp, char *out)
{
    if (cp < 0x80)    { out[0] = (char)cp; return 1; }
    if (cp < 0x800)   { out[0] = (char)(0xC0 | (cp >> 6)); out[1] = (char)(0x80 | (cp & 0x3F)); return 2; }
    if (cp < 0x10000) { out[0] = (char)(0xE0 | (cp >> 12)); out[1] = (char)(0x80 | ((cp >> 6) & 0x3F)); out[2] = (char)(0x80 | (cp & 0x3F)); return 3; }
    out[0] = (char)(0xF0 | (cp >> 18)); out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F)); out[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

/* ====================================================================== writer */

void mk_json_init(mk_json_out *j) { memset(j, 0, sizeof *j); }

void mk_json_free(mk_json_out *j)
{
    free(j->buf);
    memset(j, 0, sizeof *j);
}

void mk_json_reset(mk_json_out *j)
{
    char *buf = j->buf;
    size_t cap = j->cap;
    memset(j, 0, sizeof *j);
    j->buf = buf;
    j->cap = cap;
    if (buf) buf[0] = '\0';
}

const char *mk_json_cstr(const mk_json_out *j) { return j->buf ? j->buf : ""; }

int mk_json_complete(const mk_json_out *j)
{
    return !j->error && j->depth == 0 && !j->after_key && j->roots == 1;
}

static int reserve(mk_json_out *j, size_t extra)
{
    size_t need, ncap;
    char *nb;
    if (j->error) return 0;
    if (extra > (size_t)-1 / 2 - j->len - 2) { j->error = 1; return 0; }
    need = j->len + extra + 1;
    if (need <= j->cap) return 1;
    ncap = j->cap ? j->cap : 256;
    while (ncap < need) ncap *= 2;
    nb = (char *)realloc(j->buf, ncap);
    if (!nb) { j->error = 1; return 0; }
    j->buf = nb;
    j->cap = ncap;
    return 1;
}

static void put(mk_json_out *j, const char *s, size_t n)
{
    if (!reserve(j, n)) return;
    memcpy(j->buf + j->len, s, n);
    j->len += n;
    j->buf[j->len] = '\0';
}

static void put_c(mk_json_out *j, char c) { put(j, &c, 1); }

/* Called before any value. Returns 0 (and sets error) when a value is not allowed here. */
static int begin_value(mk_json_out *j)
{
    int d;
    if (j->error) return 0;
    if (j->depth == 0) {
        if (j->roots || j->after_key) { j->error = 1; return 0; }
        return 1;
    }
    d = j->depth - 1;
    if (j->kind[d] == '{') {
        if (!j->after_key) { j->error = 1; return 0; }      /* object member needs a key first */
        return 1;
    }
    if (j->has_item[d]) put_c(j, ',');
    return 1;
}

static void end_value(mk_json_out *j)
{
    int d;
    if (j->depth == 0) { j->roots++; return; }
    d = j->depth - 1;
    if (j->kind[d] == '{') j->after_key = 0;
    j->has_item[d] = 1;
}

static void begin_container(mk_json_out *j, char open, char kind)
{
    if (!begin_value(j)) return;
    if (j->depth >= MK_JSON_MAX_DEPTH) { j->error = 1; return; }
    put_c(j, open);
    j->kind[j->depth] = (unsigned char)kind;
    j->has_item[j->depth] = 0;
    j->depth++;
    j->after_key = 0;
}

static void end_container(mk_json_out *j, char close, char kind)
{
    if (j->error) return;
    if (j->depth == 0 || j->kind[j->depth - 1] != (unsigned char)kind || j->after_key) { j->error = 1; return; }
    put_c(j, close);
    j->depth--;
    end_value(j);
}

void mk_json_begin_object(mk_json_out *j) { begin_container(j, '{', '{'); }
void mk_json_end_object(mk_json_out *j)   { end_container(j, '}', '{'); }
void mk_json_begin_array(mk_json_out *j)  { begin_container(j, '[', '['); }
void mk_json_end_array(mk_json_out *j)    { end_container(j, ']', '['); }

/* Escapes and appends a quoted string. Invalid UTF-8 bytes each become U+FFFD. */
static void put_string(mk_json_out *j, const char *s, size_t n)
{
    static const char hex[] = "0123456789abcdef";
    size_t i = 0, run = 0;
    put_c(j, '"');
    while (i < n && !j->error) {
        unsigned char c = (unsigned char)s[i];
        const char *esc = NULL;
        char ubuf[8];
        size_t adv = 1;
        if (c < 0x80) {
            switch (c) {
            case '"':  esc = "\\\""; break;
            case '\\': esc = "\\\\"; break;
            case '\b': esc = "\\b"; break;
            case '\f': esc = "\\f"; break;
            case '\n': esc = "\\n"; break;
            case '\r': esc = "\\r"; break;
            case '\t': esc = "\\t"; break;
            default:
                if (c < 0x20 || c == 0x7F) {
                    ubuf[0] = '\\'; ubuf[1] = 'u'; ubuf[2] = '0'; ubuf[3] = '0';
                    ubuf[4] = hex[c >> 4]; ubuf[5] = hex[c & 15]; ubuf[6] = '\0';
                    esc = ubuf;
                }
            }
        } else {
            uint32_t cp = 0;
            int l = utf8_decode((const unsigned char *)s + i, n - i, &cp);
            if (l == 0) {
                esc = "\xEF\xBF\xBD";                          /* U+FFFD, one per invalid byte */
            } else {
                adv = (size_t)l;
                if (cp >= 0x80 && cp <= 0x9F) {                /* C1 controls: split lines in some readers */
                    ubuf[0] = '\\'; ubuf[1] = 'u'; ubuf[2] = '0'; ubuf[3] = '0';
                    ubuf[4] = hex[cp >> 4]; ubuf[5] = hex[cp & 15]; ubuf[6] = '\0';
                    esc = ubuf;
                } else if (cp == 0x2028 || cp == 0x2029) {
                    esc = cp == 0x2028 ? "\\u2028" : "\\u2029";
                }
            }
        }
        if (esc) {
            if (i > run) put(j, s + run, i - run);
            put(j, esc, strlen(esc));
            run = i + adv;
        }
        i += adv;
    }
    if (n > run) put(j, s + run, n - run);
    put_c(j, '"');
}

void mk_json_strn(mk_json_out *j, const char *utf8, size_t n)
{
    if (!begin_value(j)) return;
    put_string(j, utf8 ? utf8 : "", utf8 ? n : 0);
    end_value(j);
}

void mk_json_str(mk_json_out *j, const char *utf8) { mk_json_strn(j, utf8, utf8 ? strlen(utf8) : 0); }

void mk_json_key(mk_json_out *j, const char *utf8)
{
    int d;
    if (j->error) return;
    if (j->depth == 0 || j->kind[j->depth - 1] != '{' || j->after_key) { j->error = 1; return; }
    d = j->depth - 1;
    if (j->has_item[d]) put_c(j, ',');
    put_string(j, utf8 ? utf8 : "", utf8 ? strlen(utf8) : 0);
    put_c(j, ':');
    j->has_item[d] = 1;
    j->after_key = 1;
}

void mk_json_int(mk_json_out *j, long long v)
{
    char b[32];
    if (!begin_value(j)) return;
    snprintf(b, sizeof b, "%lld", v);
    put(j, b, strlen(b));
    end_value(j);
}

void mk_json_num(mk_json_out *j, double v)
{
    char b[48];
    int prec;
    if (!begin_value(j)) return;
    if (!isfinite(v)) {
        put(j, "null", 4);
    } else {
        for (prec = 15; prec <= 17; prec++) {                  /* shortest of 15 to 17 digits that round-trips */
            snprintf(b, sizeof b, "%.*g", prec, v);
            if (strtod(b, NULL) == v) break;
        }
        put(j, b, strlen(b));
    }
    end_value(j);
}

void mk_json_bool(mk_json_out *j, int v)
{
    if (!begin_value(j)) return;
    put(j, v ? "true" : "false", v ? 4 : 5);
    end_value(j);
}

void mk_json_null(mk_json_out *j)
{
    if (!begin_value(j)) return;
    put(j, "null", 4);
    end_value(j);
}

void mk_json_raw(mk_json_out *j, const char *json_value)
{
    if (!json_value || !begin_value(j)) { if (!json_value) j->error = 1; return; }
    put(j, json_value, strlen(json_value));
    end_value(j);
}

void mk_json_kstr(mk_json_out *j, const char *key, const char *utf8)  { mk_json_key(j, key); mk_json_str(j, utf8); }
void mk_json_kint(mk_json_out *j, const char *key, long long v)       { mk_json_key(j, key); mk_json_int(j, v); }
void mk_json_knum(mk_json_out *j, const char *key, double v)          { mk_json_key(j, key); mk_json_num(j, v); }
void mk_json_kbool(mk_json_out *j, const char *key, int v)            { mk_json_key(j, key); mk_json_bool(j, v); }

/* ====================================================================== reader */

struct mk_jv {
    int      type;
    int      b;
    double   num;
    char    *str;
    size_t   n, cap;       /* items in use / allocated (arrays and objects) */
    mk_jv  **items;
    char   **keys;         /* objects only, parallel to items */
};

typedef struct {
    const char *p, *end, *start;
    char       *err;
    size_t      errcap;
} parser;

static void *perr(parser *ps, const char *msg)
{
    if (ps->err && ps->errcap) snprintf(ps->err, ps->errcap, "%s at byte %d", msg, (int)(ps->p - ps->start));
    return NULL;
}

static mk_jv *jv_new(int type)
{
    mk_jv *v = (mk_jv *)calloc(1, sizeof *v);
    if (v) v->type = type;
    return v;
}

void mk_jv_free(mk_jv *v)
{
    size_t i;
    if (!v) return;
    for (i = 0; i < v->n; i++) {
        mk_jv_free(v->items[i]);
        if (v->keys) free(v->keys[i]);
    }
    free(v->items);
    free(v->keys);
    free(v->str);
    free(v);
}

static int jv_push(mk_jv *c, char *key, mk_jv *child)
{
    if (c->n == c->cap) {
        size_t nc = c->cap ? c->cap * 2 : 4;
        mk_jv **ni = (mk_jv **)realloc(c->items, nc * sizeof *ni);
        if (!ni) return 0;
        c->items = ni;
        if (c->type == MK_JV_OBJ) {
            char **nk = (char **)realloc(c->keys, nc * sizeof *nk);
            if (!nk) return 0;
            c->keys = nk;
        }
        c->cap = nc;
    }
    c->items[c->n] = child;
    if (c->type == MK_JV_OBJ) c->keys[c->n] = key;
    c->n++;
    return 1;
}

static void skip_ws(parser *ps)
{
    while (ps->p < ps->end && (*ps->p == ' ' || *ps->p == '\t' || *ps->p == '\n' || *ps->p == '\r')) ps->p++;
}

static int hex4(const char *p, uint32_t *out)
{
    uint32_t v = 0;
    int i;
    for (i = 0; i < 4; i++) {
        char c = p[i];
        v <<= 4;
        if (c >= '0' && c <= '9') v |= (uint32_t)(c - '0');
        else if (c >= 'a' && c <= 'f') v |= (uint32_t)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v |= (uint32_t)(c - 'A' + 10);
        else return 0;
    }
    *out = v;
    return 1;
}

/* Parses a string starting at the opening quote. Returns a malloc'd NUL-terminated UTF-8 string. */
static char *parse_string(parser *ps)
{
    const char *q = ps->p + 1, *scan;
    char *out, *w;
    if (ps->p >= ps->end || *ps->p != '"') return (char *)perr(ps, "expected string");
    for (scan = q; ; scan++) {                                   /* find the closing quote */
        if (scan >= ps->end) { ps->p = scan; return (char *)perr(ps, "unterminated string"); }
        if (*scan == '\\') { scan++; continue; }
        if (*scan == '"') break;
    }
    out = (char *)malloc((size_t)(scan - q) + 1);                /* decoded text is never longer than the raw text */
    if (!out) return (char *)perr(ps, "out of memory");
    w = out;
    while (q < scan) {
        unsigned char c = (unsigned char)*q;
        if (c < 0x20) { ps->p = q; free(out); return (char *)perr(ps, "control character in string"); }
        if (c == '\\') {
            char e = q[1];
            q += 2;
            switch (e) {
            case '"': *w++ = '"'; break;
            case '\\': *w++ = '\\'; break;
            case '/': *w++ = '/'; break;
            case 'b': *w++ = '\b'; break;
            case 'f': *w++ = '\f'; break;
            case 'n': *w++ = '\n'; break;
            case 'r': *w++ = '\r'; break;
            case 't': *w++ = '\t'; break;
            case 'u': {
                uint32_t cp, lo;
                if (scan - q < 4 || !hex4(q, &cp)) { ps->p = q; free(out); return (char *)perr(ps, "bad \\u escape"); }
                q += 4;
                if (cp >= 0xD800 && cp <= 0xDBFF) {
                    if (scan - q < 6 || q[0] != '\\' || q[1] != 'u' || !hex4(q + 2, &lo) || lo < 0xDC00 || lo > 0xDFFF) {
                        ps->p = q; free(out); return (char *)perr(ps, "unpaired surrogate");
                    }
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    q += 6;
                } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                    ps->p = q; free(out); return (char *)perr(ps, "unpaired surrogate");
                }
                if (cp == 0) { ps->p = q; free(out); return (char *)perr(ps, "NUL character is not supported"); }
                w += utf8_encode(cp, w);
                break;
            }
            default:
                ps->p = q; free(out); return (char *)perr(ps, "bad escape");
            }
        } else if (c < 0x80) {
            *w++ = (char)c;
            q++;
        } else {
            uint32_t cp;
            int l = utf8_decode((const unsigned char *)q, (size_t)(scan - q), &cp);
            if (l == 0) { ps->p = q; free(out); return (char *)perr(ps, "invalid UTF-8"); }
            memcpy(w, q, (size_t)l);
            w += l;
            q += l;
        }
    }
    *w = '\0';
    ps->p = scan + 1;
    return out;
}

static mk_jv *parse_value(parser *ps, int depth);

static mk_jv *parse_number(parser *ps)
{
    const char *s = ps->p, *q = s;
    char tmp[64];
    size_t n;
    mk_jv *v;
    if (q < ps->end && *q == '-') q++;
    if (q >= ps->end || *q < '0' || *q > '9') return (mk_jv *)perr(ps, "bad number");
    if (*q == '0') q++; else while (q < ps->end && *q >= '0' && *q <= '9') q++;
    if (q < ps->end && *q == '.') {
        q++;
        if (q >= ps->end || *q < '0' || *q > '9') { ps->p = q; return (mk_jv *)perr(ps, "bad number"); }
        while (q < ps->end && *q >= '0' && *q <= '9') q++;
    }
    if (q < ps->end && (*q == 'e' || *q == 'E')) {
        q++;
        if (q < ps->end && (*q == '+' || *q == '-')) q++;
        if (q >= ps->end || *q < '0' || *q > '9') { ps->p = q; return (mk_jv *)perr(ps, "bad number"); }
        while (q < ps->end && *q >= '0' && *q <= '9') q++;
    }
    n = (size_t)(q - s);
    if (n >= sizeof tmp) return (mk_jv *)perr(ps, "number too long");
    memcpy(tmp, s, n);
    tmp[n] = '\0';
    v = jv_new(MK_JV_NUM);
    if (!v) return (mk_jv *)perr(ps, "out of memory");
    v->num = strtod(tmp, NULL);
    ps->p = q;
    return v;
}

static int literal(parser *ps, const char *word)
{
    size_t n = strlen(word);
    if ((size_t)(ps->end - ps->p) >= n && memcmp(ps->p, word, n) == 0) { ps->p += n; return 1; }
    return 0;
}

static mk_jv *parse_container(parser *ps, int depth, int is_obj)
{
    char close = is_obj ? '}' : ']';
    mk_jv *c;
    if (depth >= MK_JSON_MAX_DEPTH) return (mk_jv *)perr(ps, "nesting too deep");
    c = jv_new(is_obj ? MK_JV_OBJ : MK_JV_ARR);
    if (!c) return (mk_jv *)perr(ps, "out of memory");
    ps->p++;                                                     /* [ or { */
    skip_ws(ps);
    if (ps->p < ps->end && *ps->p == close) { ps->p++; return c; }
    for (;;) {
        char *key = NULL;
        mk_jv *child;
        skip_ws(ps);
        if (is_obj) {
            key = parse_string(ps);
            if (!key) { mk_jv_free(c); return NULL; }
            skip_ws(ps);
            if (ps->p >= ps->end || *ps->p != ':') { free(key); mk_jv_free(c); return (mk_jv *)perr(ps, "expected ':'"); }
            ps->p++;
        }
        child = parse_value(ps, depth + 1);
        if (!child) { free(key); mk_jv_free(c); return NULL; }
        if (!jv_push(c, key, child)) { free(key); mk_jv_free(child); mk_jv_free(c); return (mk_jv *)perr(ps, "out of memory"); }
        skip_ws(ps);
        if (ps->p < ps->end && *ps->p == ',') { ps->p++; continue; }
        if (ps->p < ps->end && *ps->p == close) { ps->p++; return c; }
        mk_jv_free(c);
        return (mk_jv *)perr(ps, is_obj ? "expected ',' or '}'" : "expected ',' or ']'");
    }
}

static mk_jv *parse_value(parser *ps, int depth)
{
    mk_jv *v;
    skip_ws(ps);
    if (ps->p >= ps->end) return (mk_jv *)perr(ps, "unexpected end of input");
    switch (*ps->p) {
    case '{': return parse_container(ps, depth, 1);
    case '[': return parse_container(ps, depth, 0);
    case '"': {
        char *s = parse_string(ps);
        if (!s) return NULL;
        v = jv_new(MK_JV_STR);
        if (!v) { free(s); return (mk_jv *)perr(ps, "out of memory"); }
        v->str = s;
        return v;
    }
    case 't': case 'f':
        v = jv_new(MK_JV_BOOL);
        if (!v) return (mk_jv *)perr(ps, "out of memory");
        if (literal(ps, "true")) v->b = 1;
        else if (!literal(ps, "false")) { mk_jv_free(v); return (mk_jv *)perr(ps, "bad literal"); }
        return v;
    case 'n':
        if (!literal(ps, "null")) return (mk_jv *)perr(ps, "bad literal");
        v = jv_new(MK_JV_NULL);
        return v ? v : (mk_jv *)perr(ps, "out of memory");
    default:
        return parse_number(ps);
    }
}

mk_jv *mk_json_parse(const char *utf8, size_t len, char *err, size_t errcap)
{
    parser ps;
    mk_jv *v;
    ps.p = ps.start = utf8;
    ps.end = utf8 + len;
    ps.err = err;
    ps.errcap = errcap;
    if (err && errcap) err[0] = '\0';
    v = parse_value(&ps, 0);
    if (!v) return NULL;
    skip_ws(&ps);
    if (ps.p != ps.end) { mk_jv_free(v); return (mk_jv *)perr(&ps, "trailing characters"); }
    return v;
}

int          mk_jv_type(const mk_jv *v) { return v ? v->type : MK_JV_NULL; }
const char  *mk_jv_str(const mk_jv *v)  { return v && v->type == MK_JV_STR ? v->str : NULL; }
double       mk_jv_num(const mk_jv *v)  { return v && v->type == MK_JV_NUM ? v->num : 0.0; }
int          mk_jv_bool(const mk_jv *v) { return v && v->type == MK_JV_BOOL ? v->b : 0; }
size_t       mk_jv_size(const mk_jv *v) { return v && (v->type == MK_JV_ARR || v->type == MK_JV_OBJ) ? v->n : 0; }

const mk_jv *mk_jv_at(const mk_jv *arr, size_t i)
{
    return arr && (arr->type == MK_JV_ARR || arr->type == MK_JV_OBJ) && i < arr->n ? arr->items[i] : NULL;
}

const mk_jv *mk_jv_get(const mk_jv *obj, const char *key)
{
    size_t i;
    if (!obj || obj->type != MK_JV_OBJ || !key) return NULL;
    for (i = 0; i < obj->n; i++) if (strcmp(obj->keys[i], key) == 0) return obj->items[i];
    return NULL;
}
