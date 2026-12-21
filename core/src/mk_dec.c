/* mk_dec.c: the decodings that a recipient applies without thinking (WP-2.2 follow-up; declared in mk_text.h).
 *
 * A value can sit in a string in a form that no plain search finds and that every reader undoes at once: a name in a link as %EC%A0%95%EB%8B%A4%EC%9D%80, in rich text or XMP as
 * &#xC815;&#xB2E4;&#xC740; or &#51221;, in a script as 정다은. The scan (non-page links), the sweep and the verifier (V3, and V8 through mk_dec_forms) all read a string
 * through these views and nowhere else, so they cannot drift: what one finds the others find, and the sweep replaces exactly the range that the verifier would report.
 *
 * mk_dec_run decodes one kind into UTF-8 and records, for every decoded byte, the range of the source that produced it, so that a match in the decoded text becomes a range of the
 * encoded string. Percent: %HH (not %00), and "+" as a space after the first "?" (a query string). Entities: &#xH...; &#D...; and the five named ones. Script: \uHHHH (a surrogate pair
 * is joined), \u{H...}, \xHH and the one-letter escapes. Not decoded (known limits): double encoding, %uHHHH, base64 and quoted-printable words, punycode, named entities beyond the five. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_text.h"

static int hexv(int c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

typedef struct { char *s; int *b, *e; int n, cap, oom; } dbuf;

static void put(dbuf *d, unsigned char ch, int b, int e)
{
    if (d->n + 2 > d->cap) {
        int nc = d->cap ? d->cap * 2 : 64;
        char *ns = (char *)realloc(d->s, (size_t)nc);
        int *nb = (int *)realloc(d->b, (size_t)nc * sizeof(int)), *ne = (int *)realloc(d->e, (size_t)nc * sizeof(int));
        if (ns) d->s = ns;
        if (nb) d->b = nb;
        if (ne) d->e = ne;
        if (!ns || !nb || !ne) { d->oom = 1; return; }
        d->cap = nc;
    }
    d->s[d->n] = (char)ch; d->b[d->n] = b; d->e[d->n] = e; d->n++;
}

static void put_cp(dbuf *d, uint32_t cp, int b, int e)
{
    char t[4];
    int k, i;
    if (cp == 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) cp = 0xFFFD;
    k = mk_utf8_put(t, cp);
    for (i = 0; i < k; i++) put(d, (unsigned char)t[i], b, e);
}

int mk_dec_run(int kind, const char *src, mk_dec *out)
{
    dbuf d;
    size_t n = strlen(src), i = 0;
    int changed = 0, query = 0;
    memset(&d, 0, sizeof d);
    memset(out, 0, sizeof *out);
    while (i < n && !d.oom) {
        unsigned char c = (unsigned char)src[i];
        if (kind == MK_DEC_PERCENT) {
            if (c == '%' && i + 2 < n && hexv(src[i + 1]) >= 0 && hexv(src[i + 2]) >= 0 && (hexv(src[i + 1]) | hexv(src[i + 2]))) {
                put(&d, (unsigned char)(hexv(src[i + 1]) * 16 + hexv(src[i + 2])), (int)i, (int)i + 3); i += 3; changed = 1; continue;
            }
            if (c == '?') query = 1;
            if (c == '+' && query) { put(&d, ' ', (int)i, (int)i + 1); i++; changed = 1; continue; }
        } else if (kind == MK_DEC_ENTITY && c == '&') {
            const char *q = src + i + 1;
            uint32_t cp = 0;
            int ok = 0, digits = 0;
            size_t len = 0;
            if (*q == '#') {
                int hex = q[1] == 'x' || q[1] == 'X';
                const char *p = q + 1 + hex;
                while (*p && *p != ';' && digits < 8) { int v = hex ? hexv(*p) : (*p >= '0' && *p <= '9' ? *p - '0' : -1); if (v < 0) break; cp = cp * (hex ? 16u : 10u) + (uint32_t)v; p++; digits++; }
                if (digits > 0 && *p == ';' && cp > 0 && cp <= 0x10FFFF) { ok = 1; len = (size_t)(p - (src + i)) + 1; }
            } else if (!strncmp(q, "amp;", 4)) { cp = '&'; ok = 1; len = 5; }
            else if (!strncmp(q, "lt;", 3)) { cp = '<'; ok = 1; len = 4; }
            else if (!strncmp(q, "gt;", 3)) { cp = '>'; ok = 1; len = 4; }
            else if (!strncmp(q, "quot;", 5)) { cp = '"'; ok = 1; len = 6; }
            else if (!strncmp(q, "apos;", 5)) { cp = '\''; ok = 1; len = 6; }
            if (ok) { put_cp(&d, cp, (int)i, (int)(i + len)); i += len; changed = 1; continue; }
        } else if (kind == MK_DEC_JS && c == '\\' && i + 1 < n) {
            char x = src[i + 1];
            uint32_t cp = 0;
            size_t len = 0;
            int ok = 0, k;
            if (x == 'u' && i + 5 < n && hexv(src[i + 2]) >= 0 && hexv(src[i + 3]) >= 0 && hexv(src[i + 4]) >= 0 && hexv(src[i + 5]) >= 0) {
                for (k = 0; k < 4; k++) cp = cp * 16u + (uint32_t)hexv(src[i + 2 + k]);
                len = 6; ok = 1;
                if (cp >= 0xD800 && cp < 0xDC00 && i + 11 < n && src[i + 6] == '\\' && src[i + 7] == 'u') {          /* a surrogate pair */
                    uint32_t lo = 0;
                    int good = 1;
                    for (k = 0; k < 4 && good; k++) { int v = hexv(src[i + 8 + k]); if (v < 0) good = 0; else lo = lo * 16u + (uint32_t)v; }
                    if (good && lo >= 0xDC00 && lo <= 0xDFFF) { cp = 0x10000u + ((cp - 0xD800u) << 10) + (lo - 0xDC00u); len = 12; }
                }
            } else if (x == 'u' && src[i + 2] == '{') {
                size_t p = i + 3;
                int digits = 0;
                while (p < n && hexv(src[p]) >= 0 && digits < 8) { cp = cp * 16u + (uint32_t)hexv(src[p]); p++; digits++; }
                if (digits > 0 && p < n && src[p] == '}') { len = p - i + 1; ok = 1; }
            } else if (x == 'x' && i + 3 < n && hexv(src[i + 2]) >= 0 && hexv(src[i + 3]) >= 0) { cp = (uint32_t)(hexv(src[i + 2]) * 16 + hexv(src[i + 3])); len = 4; ok = 1; }
            else if (x == 'n' || x == 'r' || x == 't') { cp = x == 'n' ? '\n' : x == 'r' ? '\r' : '\t'; len = 2; ok = 1; }
            else if (x == '\\' || x == '\'' || x == '"') { cp = (unsigned char)x; len = 2; ok = 1; }
            if (ok && cp > 0) { put_cp(&d, cp, (int)i, (int)(i + len)); i += len; changed = 1; continue; }
        }
        put(&d, c, (int)i, (int)i + 1);
        i++;
    }
    if (d.oom) { free(d.s); free(d.b); free(d.e); return -1; }
    if (!changed) { free(d.s); free(d.b); free(d.e); return 0; }
    d.s[d.n] = '\0';
    out->s = d.s; out->b = d.b; out->e = d.e; out->n = d.n;
    return 1;
}

void mk_dec_free(mk_dec *d) { free(d->s); free(d->b); free(d->e); memset(d, 0, sizeof *d); }

const char *mk_dec_stars(int kind) { return kind == MK_DEC_PERCENT ? "%2A%2A%2A" : "***"; }

/* Does `value` contain `needle` plainly or in the given decoded view? (the sanitiser matches its targets through this) */
int mk_dec_contains(const char *value, const char *needle, int kind)
{
    mk_dec d;
    int r;
    if (strstr(value, needle)) return 1;
    if (!kind || mk_dec_run(kind, value, &d) <= 0) return 0;
    r = strstr(d.s, needle) != NULL;
    mk_dec_free(&d);
    return r;
}

/* ---- the encoded forms of a target for the raw scan (V8): what a stream holds when the value itself was written in one of the encodings ---- */

static int add(mk_dec_forms *f, const char *label, const char *bytes, size_t n)
{
    int i;
    char *d;
    if (n < 4 || f->n >= (int)(sizeof f->v / sizeof f->v[0])) return 0;
    for (i = 0; i < f->n; i++) if (f->len[i] == (int)n && !memcmp(f->v[i], bytes, n)) return 0;
    d = (char *)malloc(n + 1);
    if (!d) return -1;
    memcpy(d, bytes, n); d[n] = '\0';
    f->v[f->n] = d; f->len[f->n] = (int)n; f->label[f->n] = label; f->n++;
    return 0;
}

static int percent_form(const char *s, int lower, int plus, char *out, size_t cap)
{
    size_t k = 0;
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (k + 4 >= cap) return -1;
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_' || c == '~') out[k++] = (char)c;
        else if (c == ' ' && plus) out[k++] = '+';
        else { snprintf(out + k, cap - k, lower ? "%%%02x" : "%%%02X", c); k += 3; }
    }
    out[k] = '\0';
    return (int)k;
}

void mk_dec_forms_free(mk_dec_forms *f) { int i; for (i = 0; i < f->n; i++) free(f->v[i]); memset(f, 0, sizeof *f); }

int mk_dec_forms_make(const char *utf8, mk_dec_forms *f)
{
    char buf[1600];
    int nonascii = 0, space = 0, k;
    const char *p;
    memset(f, 0, sizeof *f);
    for (p = utf8; *p; p++) { if ((unsigned char)*p >= 0x80) nonascii = 1; if (*p == ' ') space = 1; }
    if (strlen(utf8) > 160) return 0;
    if (nonascii || space) {
        if ((k = percent_form(utf8, 0, 0, buf, sizeof buf)) > 0 && add(f, "percent-encoded", buf, (size_t)k) < 0) return -1;
        if ((k = percent_form(utf8, 1, 0, buf, sizeof buf)) > 0 && add(f, "percent-encoded", buf, (size_t)k) < 0) return -1;
        if ((k = percent_form(utf8, 0, 1, buf, sizeof buf)) > 0 && add(f, "percent-encoded", buf, (size_t)k) < 0) return -1;
    }
    if (nonascii) {
        static const char *const fmt[] = { "&#x%X;", "&#x%x;", "&#%u;", "\\u%04X", "\\u%04x" };
        static const char *const lab[] = { "numeric reference", "numeric reference", "numeric reference", "script escape", "script escape" };
        int j;
        for (j = 0; j < 5; j++) {
            size_t w = 0;
            const char *q = utf8;
            while (*q && w + 16 < sizeof buf) {
                uint32_t cp = mk_utf8_next(&q);
                if (j >= 3 && cp >= 0x10000u) { uint32_t x = cp - 0x10000u; w += (size_t)snprintf(buf + w, sizeof buf - w, fmt[j], 0xD800u + (x >> 10)); w += (size_t)snprintf(buf + w, sizeof buf - w, fmt[j], 0xDC00u + (x & 0x3FFu)); }
                else w += (size_t)snprintf(buf + w, sizeof buf - w, fmt[j], cp);
            }
            if (add(f, lab[j], buf, w) < 0) return -1;
        }
    }
    return 0;
}
