/* mk_test_v8.c: the earlier V8 (raw supplementary scan), kept as the reference, and the tests that prove the current V8 finds exactly what it found (WP-3.5, carried C107).
 *
 * WP-3.5 made V8 faster by changing how it looks for the encoded forms of a target in a buffer (mk_verify_raw.c: a bit table of two-byte prefixes and the forms by the hash of their
 * first four bytes, in place of one list per two-byte prefix). The brief for the package: the same streams, the same strings, the same hits. This file keeps the V8 of main e0695d9
 * (the part of mk_verify_raw.c from MAX_INFLATED to the end of vk_raw, byte for byte, but for the name `mk_v8_reference_scan` and the omission of vk_revisions) and runs both through
 * the entry `mk_verify_raw_entry` of mk_verify.c (defined below, DLL only) on the same file image and the same plan. What must be equal is the whole report except the clocks: every finding of V8, in the same
 * order, with its object, its form and its target, and every other check besides.
 *
 *   v8.same_leaks   sixteen files built to leak: a target in a page content literal, a hex string, a UTF-16BE string, an octal-escaped string, an XMP stream, an embedded file,
 *                          an object stream, a Form XObject, an annotation's /Contents, an outline title, an action's JavaScript with a link's URI, a stream with two filters, an earlier
 *                          revision, a kept-by-choice entry, a file with no leak and a four-byte target that ends a buffer. Each placement has a minimum number of V8 findings that the reference itself makes, so that the comparison is never of two
 *                          empty lists; the placements that the reference does not see at all are listed in the table (octal-escaped text, a stream under two filters) and are equal too.
 *   hidden command v8-trial <file> [--expect-gone STR]... [--auto N]    the same comparison on any file (tests/suites/t_v8.py runs it on every file of the corpus)
 * 1.1: V8 passes over the words of the PDF format (mk_verify_names.c), which the reference reports; no target of these tests is one of them.
 * The reference is never changed: if V8 is ever meant to find more, this file says so by failing, and the new expectation is written down with the reason. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_text.h"
#include "mk_verify_int.h"

/* ================================================================ the reference: V8 of main e0695d9, byte for byte */

#define MAX_INFLATED (96u << 20)

/* ---------------------------------------------------------------- byte helpers */

static const unsigned char *find_bytes(const unsigned char *h, size_t hn, const char *needle, size_t nn)
{
    const unsigned char *p = h, *end = h + hn;
    if (nn == 0 || hn < nn) return NULL;
    while (p + nn <= end) {
        p = (const unsigned char *)memchr(p, needle[0], (size_t)(end - p) - nn + 1);
        if (!p) return NULL;
        if (memcmp(p, needle, nn) == 0) return p;
        p++;
    }
    return NULL;
}

/* The number of the object that starts last before `off`, 0 if none within 4 MB. */
static int obj_at(const unsigned char *b, size_t n, size_t off)
{
    size_t i = off > n ? n : off, limit = i > (4u << 20) ? i - (4u << 20) : 0;
    while (i > limit + 5) {
        i--;
        if (b[i] == 'j' && b[i - 1] == 'b' && b[i - 2] == 'o' && b[i - 3] != 'd') {
            size_t k = i - 3;
            long num = 0, mul = 1;
            while (k > limit && (b[k] == ' ' || b[k] == '\r' || b[k] == '\n')) k--;
            while (k > limit && b[k] >= '0' && b[k] <= '9') k--;              /* generation */
            while (k > limit && (b[k] == ' ' || b[k] == '\r' || b[k] == '\n')) k--;
            while (k > limit && b[k] >= '0' && b[k] <= '9' && mul < 100000000) { num += (long)(b[k] - '0') * mul; mul *= 10; k--; }
            if (num > 0) return (int)num;
        }
    }
    return 0;
}

static int text_like(const unsigned char *b, size_t n)
{
    size_t i, m = n < 2048 ? n : 2048, ok = 0;
    if (n == 0) return 0;
    for (i = 0; i < m; i++) { unsigned char c = b[i]; if ((c >= 0x20 && c < 0x7F) || c == '\r' || c == '\n' || c == '\t') ok++; }
    return ok * 10 >= m * 9;
}

/* ---------------------------------------------------------------- the forms of a target */

typedef struct { unsigned char *d; int len, target; const char *form; } rform;

typedef struct {
    vctx *v;
    rform *f; int nf, capf;
    int head[65536], *next;
    int *dnext; char **digs; int *dlen; int *dtarget; int ndig, dcap;       /* digit-only targets, by their first four digits */
    int *dfirst;
    size_t eof_pos[64]; int n_eof;                              /* %%EOF offsets, for "earlier revision" */
    struct { int target, object, rev; } seen[600]; int nseen;
    unsigned char *kept_used;
} rawc;

static int add_form(rawc *c, const unsigned char *d, int len, int target, const char *form)
{
    rform *f;
    if (len < 4) return 0;
    if (c->nf == c->capf) {
        int nc = c->capf ? c->capf * 2 : 32;
        rform *nf = (rform *)realloc(c->f, (size_t)nc * sizeof *nf);
        if (!nf) return -1;
        c->f = nf; c->capf = nc;
    }
    f = &c->f[c->nf++];
    f->d = (unsigned char *)malloc((size_t)len);
    if (!f->d) { c->nf--; return -1; }
    memcpy(f->d, d, (size_t)len);
    f->len = len; f->target = target; f->form = form;
    return 0;
}

static int add_hex(rawc *c, const unsigned char *d, int len, int target, const char *form)
{
    static const char up[] = "0123456789ABCDEF", lo[] = "0123456789abcdef";
    unsigned char *h = (unsigned char *)malloc((size_t)len * 2);
    int i, r, letters = 0;
    if (!h) return -1;
    for (i = 0; i < len; i++) { h[2 * i] = (unsigned char)up[d[i] >> 4]; h[2 * i + 1] = (unsigned char)up[d[i] & 15]; if ((d[i] >> 4) > 9 || (d[i] & 15) > 9) letters = 1; }
    r = add_form(c, h, len * 2, target, form);
    if (r == 0 && letters) {                                    /* lower case differs only when there are letters */
        for (i = 0; i < len; i++) { h[2 * i] = (unsigned char)lo[d[i] >> 4]; h[2 * i + 1] = (unsigned char)lo[d[i] & 15]; }
        r = add_form(c, h, len * 2, target, form);
    }
    free(h);
    return r;
}

static int build_forms(rawc *c)
{
    int t, nt = vk_ntargets(c->v);
    for (t = 0; t < nt; t++) {
        const char *s = vk_target(c->v, t), *q = s;
        size_t cap = strlen(s) * 2 + 4, k = 0;
        unsigned char *u16 = (unsigned char *)malloc(cap);
        int digits = vk_is_digits_target(c->v, t);
        if (!u16) return -1;
        while (*q) {
            uint32_t cp = mk_utf8_next(&q);
            if (cp >= 0x10000) { uint32_t x = cp - 0x10000; unsigned hi = 0xD800 + (x >> 10), lo = 0xDC00 + (x & 0x3FF); u16[k++] = (unsigned char)(hi >> 8); u16[k++] = (unsigned char)hi; u16[k++] = (unsigned char)(lo >> 8); u16[k++] = (unsigned char)lo; }
            else { u16[k++] = (unsigned char)(cp >> 8); u16[k++] = (unsigned char)cp; }
            if (k + 4 >= cap) break;
        }
        if (!digits && add_form(c, (const unsigned char *)s, (int)strlen(s), t, "UTF-8") != 0) { free(u16); return -1; }
        if (add_form(c, u16, (int)k, t, "UTF-16BE") != 0 || add_hex(c, u16, (int)k, t, "hex UTF-16BE") != 0 || add_hex(c, (const unsigned char *)s, (int)strlen(s), t, "hex") != 0) { free(u16); return -1; }
        free(u16);
        if (!digits) {                                             /* the value written encoded (percent, numeric reference, script escape): a link's URI, rich text, a script (WP-2.2) */
            mk_dec_forms df;
            int j;
            if (mk_dec_forms_make(s, &df) != 0) return -1;
            for (j = 0; j < df.n; j++) if (add_form(c, (const unsigned char *)df.v[j], df.len[j], t, df.label[j]) != 0) { mk_dec_forms_free(&df); return -1; }
            mk_dec_forms_free(&df);
        }
        if (digits) {                                              /* the digits alone, for the string-literal scan */
            char *d = (char *)malloc(strlen(s) + 1);
            int dl = 0;
            const char *p;
            if (!d) return -1;
            for (p = s; *p; p++) if (*p >= '0' && *p <= '9') d[dl++] = *p;
            d[dl] = '\0';
            if (c->ndig == c->dcap) {
                int nc = c->dcap ? c->dcap * 2 : 16;
                c->digs = (char **)realloc(c->digs, (size_t)nc * sizeof *c->digs); c->dlen = (int *)realloc(c->dlen, (size_t)nc * sizeof(int));
                c->dtarget = (int *)realloc(c->dtarget, (size_t)nc * sizeof(int)); c->dnext = (int *)realloc(c->dnext, (size_t)nc * sizeof(int)); c->dcap = nc;
                if (!c->digs || !c->dlen || !c->dtarget || !c->dnext) return -1;
            }
            c->digs[c->ndig] = d; c->dlen[c->ndig] = dl; c->dtarget[c->ndig] = t;
            {
                int h = (d[0] - '0') * 1000 + (d[1] - '0') * 100 + (d[2] - '0') * 10 + (d[3] - '0');
                c->dnext[c->ndig] = c->dfirst[h];
                c->dfirst[h] = c->ndig;
            }
            c->ndig++;
        }
    }
    return 0;
}

/* ---------------------------------------------------------------- recording a hit */

static int kept_take_raw(rawc *c, int target)
{
    const mk_verify_plan *pl = vk_plan(c->v);
    int i;
    for (i = 0; i < pl->n_kept; i++) {
        if (c->kept_used[i] || !pl->kept[i].text) continue;
        if (vk_kept_text_matches(c->v, target, pl->kept[i].text)) { c->kept_used[i] = 1; return i + 1; }
    }
    return 0;
}

static void hit(rawc *c, const unsigned char *img, size_t n, size_t start_off, int target, int inflated, const char *form)
{
    int obj = obj_at(img, n, start_off), rev = 0, i, early, pg;
    char where[160], ko[120], ext[48], role[80], role_ko[80];
    for (i = 0; i < c->n_eof; i++) if (c->eof_pos[i] < start_off) rev++;
    early = c->n_eof > 1 && rev < c->n_eof - 1;
    for (i = 0; i < c->nseen; i++) if (c->seen[i].target == target && c->seen[i].object == obj && c->seen[i].rev == rev) return;
    if (c->nseen < 600) { c->seen[c->nseen].target = target; c->seen[c->nseen].object = obj; c->seen[c->nseen].rev = rev; c->nseen++; }
    vk_object_place(c->v, obj, role, sizeof role, role_ko, sizeof role_ko, &pg);
    if (early) { snprintf(where, sizeof where, "an earlier revision of the file (object %d)", obj); snprintf(ko, sizeof ko, "파일 안의 이전 판(개체 %d)", obj); }
    else { snprintf(where, sizeof where, "%s (object %d, %s)", role, obj, inflated ? "decoded stream" : "raw bytes"); snprintf(ko, sizeof ko, "%s(개체 %d)", role_ko, obj); }
    snprintf(ext, sizeof ext, "%s form", form ? form : "string");
    vk_found(c->v, V8, early ? -1 : pg, obj, target, kept_take_raw(c, target), where, ko, ext);
}

/* ---------------------------------------------------------------- scanning a buffer */

/* A number found only across a separator ("234" "567" in "1234-5678") must stand alone; one found contiguous may be the tail of a longer number (a back-6 mask). */
static int digit_ok(const char *cd, const unsigned char *sepb, int len, int p, int dl)
{
    int k, across = 0;
    for (k = p + 1; k < p + dl; k++) if (sepb[k]) across = 1;
    if (!across) return 1;
    return !((p > 0 && cd[p - 1] >= '0' && cd[p - 1] <= '9') || (p + dl < len && cd[p + dl] >= '0' && cd[p + dl] <= '9'));
}

/* The digit-only targets in one decoded string: cd holds its digits and a stand-in 'x' for anything else, sepb marks a digit that follows a skipped '-' or space. */
static void match_digits(rawc *c, const char *cd, const unsigned char *sepb, int len, const unsigned char *img, size_t imgn, size_t at, int inflated)
{
    int p;
    for (p = 0; p + 4 <= len; p++) {
        int a, h;
        if (cd[p] < '0' || cd[p] > '9' || cd[p + 1] < '0' || cd[p + 1] > '9' || cd[p + 2] < '0' || cd[p + 2] > '9' || cd[p + 3] < '0' || cd[p + 3] > '9') continue;
        h = (cd[p] - '0') * 1000 + (cd[p + 1] - '0') * 100 + (cd[p + 2] - '0') * 10 + (cd[p + 3] - '0');
        for (a = c->dfirst[h]; a >= 0; a = c->dnext[a])
            if (p + c->dlen[a] <= len && memcmp(cd + p, c->digs[a], (size_t)c->dlen[a]) == 0 && digit_ok(cd, sepb, len, p, c->dlen[a])) hit(c, img, imgn, at, c->dtarget[a], inflated, "digits");
    }
}

static int hexval(unsigned char ch)
{
    return ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 : -1;
}

/* Strings of a content or object stream: literals "(...)" and hex strings "<...>" (WP-2.2: a number written as <3930313233312D...> in a form that no page draws was never looked at). */
static void scan_digit_strings(rawc *c, const unsigned char *b, size_t n, const unsigned char *img, size_t imgn, size_t off, int inflated)
{
    size_t i = 0;
    char cd[4200];
    unsigned char sepb[4200];                     /* 1 when a separator was skipped before cd[i] */
    if (c->ndig == 0) return;
    while (i < n) {
        int depth = 1, len = 0, pend = 0;
        size_t j;
        if (b[i] == '<' && i + 1 < n && b[i + 1] != '<' && (i == 0 || b[i - 1] != '<')) {          /* hex string: bytes, or UTF-16BE when every other byte is zero */
            unsigned char by[2100];
            int nb = 0, hi = -1, k, wide;
            for (j = i + 1; j < n && b[j] != '>' && nb < (int)sizeof by; j++) {
                int hv = hexval(b[j]);
                if (hv < 0) { if (b[j] == ' ' || b[j] == '\r' || b[j] == '\n' || b[j] == '\t') continue; nb = -1; break; }
                if (hi < 0) hi = hv; else { by[nb++] = (unsigned char)(hi * 16 + hv); hi = -1; }
            }
            if (nb > 3 && j < n && b[j] == '>') {
                for (wide = nb % 2 == 0, k = 0; wide && k < nb; k += 2) if (by[k] != 0) wide = 0;
                for (k = wide ? 1 : 0; k < nb && len < (int)sizeof cd - 2; k += wide ? 2 : 1) {
                    unsigned char ch = by[k];
                    if (ch >= '0' && ch <= '9') { sepb[len] = (unsigned char)pend; cd[len++] = (char)ch; pend = 0; }
                    else if ((ch == '-' || ch == ' ') && len > 0 && cd[len - 1] >= '0' && cd[len - 1] <= '9' && !pend) pend = 1;
                    else { if (len == 0 || cd[len - 1] != 'x') { sepb[len] = 0; cd[len++] = 'x'; } pend = 0; }
                }
                cd[len] = '\0';
                match_digits(c, cd, sepb, len, img, imgn, inflated ? off : off + i, inflated);
                i = j + 1;
                continue;
            }
            i++;
            continue;
        }
        if (b[i] != '(') { i++; continue; }
        j = i + 1;
        while (j < n && depth > 0 && len < (int)sizeof cd - 2) {
            unsigned char ch = b[j++];
            if (ch == '\\' && j < n) { ch = b[j++]; if (ch >= '0' && ch <= '7') { while (j < n && b[j] >= '0' && b[j] <= '7') j++; } sepb[len] = 0; cd[len++] = 'x'; pend = 0; continue; }
            if (ch == '(') { depth++; sepb[len] = 0; cd[len++] = 'x'; pend = 0; continue; }
            if (ch == ')') { depth--; continue; }
            if (ch >= '0' && ch <= '9') { sepb[len] = (unsigned char)pend; cd[len++] = (char)ch; pend = 0; }
            else if ((ch == '-' || ch == ' ') && len > 0 && cd[len - 1] >= '0' && cd[len - 1] <= '9' && !pend) pend = 1;
            else { if (len == 0 || cd[len - 1] != 'x') { sepb[len] = 0; cd[len++] = 'x'; } pend = 0; }
        }
        cd[len] = '\0';
        match_digits(c, cd, sepb, len, img, imgn, inflated ? off : off + i, inflated);
        i = j > i ? j : i + 1;
    }
}

/* A stream that holds plain text no page paints (an attachment, XMP, XFA): the digit targets are looked for anywhere in it, a separator allowed between digits. The text is cut into windows. */
static void scan_digit_plain(rawc *c, const unsigned char *b, size_t n, const unsigned char *img, size_t imgn, size_t off, int inflated)
{
    char cd[4100];
    unsigned char sepb[4100];
    size_t i;
    int len = 0, pend = 0;
    if (c->ndig == 0) return;
    for (i = 0; i <= n; i++) {
        int ch = i < n ? b[i] : -1;
        if (ch >= '0' && ch <= '9') { sepb[len] = (unsigned char)pend; cd[len++] = (char)ch; pend = 0; }
        else if ((ch == '-' || ch == ' ') && len > 0 && cd[len - 1] >= '0' && cd[len - 1] <= '9' && !pend) pend = 1;
        else { if (ch >= 0 && len > 0 && cd[len - 1] != 'x') { sepb[len] = 0; cd[len++] = 'x'; } pend = 0; }
        if (ch < 0 || len >= (int)sizeof cd - 2) {
            cd[len] = '\0';
            match_digits(c, cd, sepb, len, img, imgn, inflated ? off : off + i, inflated);
            len = 0; pend = 0;
        }
    }
}

static void scan_buf(rawc *c, const unsigned char *b, size_t n, const unsigned char *img, size_t imgn, size_t off, int inflated, int digits_ok, int plain)
{
    size_t i;
    for (i = 0; i + 1 < n; i++) {
        int k;
        for (k = c->head[(b[i] << 8) | b[i + 1]]; k >= 0; k = c->next[k]) {
            const rform *f = &c->f[k];
            if (i + (size_t)f->len <= n && memcmp(b + i, f->d, (size_t)f->len) == 0) hit(c, img, imgn, inflated ? off : off + i, f->target, inflated, f->form);
        }
    }
    if (plain) scan_digit_plain(c, b, n, img, imgn, off, inflated);
    else if (digits_ok) scan_digit_strings(c, b, n, img, imgn, off, inflated);
}

static unsigned char *inflate_span(fz_context *ctx, const unsigned char *d, size_t n, size_t *outn)
{
    unsigned char *out = NULL;
    size_t cap = 1u << 16, len = 0;
    fz_stream *src = NULL, *fl = NULL;
    fz_var(out); fz_var(src); fz_var(fl);
    fz_try(ctx) {
        out = (unsigned char *)fz_malloc(ctx, cap);
        src = fz_open_memory(ctx, d, n);
        fl = fz_open_flated(ctx, src, 15);
        for (;;) {
            size_t r;
            if (len == cap) { if (cap >= MAX_INFLATED) break; cap *= 2; out = (unsigned char *)fz_realloc(ctx, out, cap); }
            r = fz_read(ctx, fl, out + len, cap - len);
            if (r == 0) break;
            len += r;
        }
    }
    fz_always(ctx) { fz_drop_stream(ctx, fl); fz_drop_stream(ctx, src); }
    fz_catch(ctx) { /* what was inflated before the error is still searched */ }
    *outn = len;
    return out;
}

void mk_v8_reference_scan(vctx *v)
{
    size_t n, pos = 0, last = 0;
    const unsigned char *img = vk_image(v, &n), *p;
    rawc *c = (rawc *)calloc(1, sizeof *c);
    fz_context *ctx = NULL;
    int i;
    if (!c) { vk_cannot(v, V8, "out of memory"); return; }
    c->v = v;
    c->next = (int *)malloc((size_t)(vk_ntargets(v) * 8 + 8) * sizeof(int));
    c->dfirst = (int *)malloc(10000 * sizeof(int));
    c->kept_used = (unsigned char *)calloc((size_t)(vk_plan(v)->n_kept + 1), 1);
    ctx = mk_new_context(0, NULL);
    if (!c->next || !c->dfirst || !c->kept_used || !ctx) { vk_cannot(v, V8, "out of memory"); goto done; }
    for (i = 0; i < 65536; i++) c->head[i] = -1;
    for (i = 0; i < 10000; i++) c->dfirst[i] = -1;
    if (build_forms(c) != 0) { vk_cannot(v, V8, "out of memory"); goto done; }
    c->next = (int *)realloc(c->next, (size_t)(c->nf + 1) * sizeof(int));
    for (i = 0; i < c->nf; i++) { int h = (c->f[i].d[0] << 8) | c->f[i].d[1]; c->next[i] = c->head[h]; c->head[h] = i; }
    /* the %%EOF markers (revisions) */
    for (pos = 0; c->n_eof < 64 && (p = find_bytes(img + pos, n - pos, "%%EOF", 5)) != NULL; pos = (size_t)(p - img) + 5) c->eof_pos[c->n_eof++] = (size_t)(p - img);
    /* the skeleton between streams, then each stream */
    pos = 0;
    for (;;) {
        const unsigned char *s = find_bytes(img + pos, n - pos, "stream", 6), *e;
        size_t ds, de;
        if (!s) break;
        if (((size_t)(s - img) >= 3 && memcmp(s - 3, "end", 3) == 0) || s + 6 >= img + n) { pos = (size_t)(s - img) + 6; continue; }
        ds = (size_t)(s - img) + 6;
        if (img[ds] == '\r' && ds + 1 < n && img[ds + 1] == '\n') ds += 2;
        else if (img[ds] == '\n') ds += 1;
        else { pos = (size_t)(s - img) + 6; continue; }
        e = find_bytes(img + ds, n - ds, "endstream", 9);
        de = e ? (size_t)(e - img) : n;
        scan_buf(c, img + last, (size_t)(s - img) + 6 - last, img, n, last, 0, 1, 0);
        {
            int plain = vk_object_plain(v, obj_at(img, n, (size_t)(s - img)));
            const unsigned char *d = img + ds;
            size_t dn = de - ds;
            if (dn >= 2 && (d[0] & 0x0F) == 8 && (((d[0] << 8) | d[1]) % 31) == 0) {
                size_t un = 0;
                unsigned char *u = inflate_span(ctx, d, dn, &un);
                if (u) { scan_buf(c, u, un, img, n, ds, 1, text_like(u, un), plain); fz_free(ctx, u); }
            } else {
                scan_buf(c, d, dn, img, n, ds, 0, text_like(d, dn), plain);
            }
        }
        last = de;
        pos = de;
        if (!e) break;
    }
    if (last < n) scan_buf(c, img + last, n - last, img, n, last, 0, 1, 0);
done:
    if (ctx) fz_drop_context(ctx);
    for (i = 0; i < c->nf; i++) free(c->f[i].d);
    for (i = 0; i < c->ndig; i++) free(c->digs[i]);
    free(c->f); free(c->next); free(c->dfirst); free(c->digs); free(c->dlen); free(c->dtarget); free(c->dnext); free(c->kept_used);
    free(c);
}


/* ================================================================ files built to leak */

typedef struct { unsigned char *d; size_t n, cap; } lbuf;

static void lb_put(lbuf *b, const void *p, size_t n)
{
    if (b->n + n + 1 > b->cap) {
        size_t nc = b->cap ? b->cap : 4096;
        while (nc < b->n + n + 1) nc *= 2;
        b->d = (unsigned char *)realloc(b->d, nc);
        b->cap = nc;
    }
    memcpy(b->d + b->n, p, n);
    b->n += n;
    b->d[b->n] = 0;
}

static void lb_str(lbuf *b, const char *s) { lb_put(b, s, strlen(s)); }

static void lb_fmt(lbuf *b, const char *fmt, ...)
{
    char t[4096];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(t, sizeof t, fmt, ap);
    va_end(ap);
    lb_str(b, t);
}

typedef struct { lbuf b; size_t off[40]; int nobj; fz_context *ctx; } ldoc;

static void ld_obj(ldoc *d, int num, const char *body)
{
    d->off[num] = d->b.n;
    if (num > d->nobj) d->nobj = num;
    lb_fmt(&d->b, "%d 0 obj\n%s\nendobj\n", num, body);
}

/* A stream object. flate: the data is deflated here and /FlateDecode added to `dict`; otherwise the data is stored as it is (the caller has encoded it and says so in `dict`). */
static void ld_stream(ldoc *d, int num, const char *dict, const void *data, size_t n, int flate)
{
    unsigned char *z = NULL;
    size_t zn = 0;
    if (flate) {
        z = fz_new_deflated_data(d->ctx, &zn, (const unsigned char *)data, n, FZ_DEFLATE_BEST);
        data = z; n = zn;
    }
    d->off[num] = d->b.n;
    if (num > d->nobj) d->nobj = num;
    lb_fmt(&d->b, "%d 0 obj\n<< %s%s /Length %lu >>\nstream\n", num, dict, flate ? " /Filter /FlateDecode" : "", (unsigned long)n);
    lb_put(&d->b, data, n);
    lb_str(&d->b, "\nendstream\nendobj\n");
    if (z) fz_free(d->ctx, z);
}

static size_t ld_xref(ldoc *d, int root, size_t *xref_out)
{
    size_t xref = d->b.n;
    int i;
    lb_fmt(&d->b, "xref\n0 %d\n0000000000 65535 f \n", d->nobj + 1);
    for (i = 1; i <= d->nobj; i++) {
        if (d->off[i]) lb_fmt(&d->b, "%010lu 00000 n \n", (unsigned long)d->off[i]);
        else lb_str(&d->b, "0000000000 65535 f \n");
    }
    lb_fmt(&d->b, "trailer\n<< /Size %d /Root %d 0 R >>\nstartxref\n%lu\n%%%%EOF\n", d->nobj + 1, root, (unsigned long)xref);
    if (xref_out) *xref_out = xref;
    return d->b.n;
}

/* The strings that every placement carries, in the placement's own encoding: the name as UTF-8 bytes (Hangul), a number plain and with a dash, two page tags one of which extends the
 * other (the same position matches both targets), and three of the decoys that the plan holds (so that several targets hit in one buffer). */
static const char *const k_items[] = { "\xEC\xA0\x95\xEB\x8B\xA4\xEC\x9D\x80", "9012311234567", "901231-1234567", "PG-1001", "PG-10010", "PG-1002", "PG-1033", "PG-1061" };
#define N_ITEMS ((int)(sizeof k_items / sizeof k_items[0]))
/* The order in which a placement shows the items: PG-10010 before PG-1001, so that the first place where the shorter tag is found is inside the longer one and the two targets match at the
 * same position (the order of two forms at one position decides the order of the findings, and the test must be able to see it). */
static const int k_order[N_ITEMS] = { 0, 1, 2, 4, 3, 5, 6, 7 };

enum { E_LIT, E_HEX, E_U16LIT, E_HEXU16, E_OCT, E_PLAIN };

/* One item as a PDF string (E_LIT "(...)", E_HEX "<...>", E_U16LIT "(\376\377...)" raw bytes, E_HEXU16 "<FEFF...>", E_OCT "(\ooo...)") or as bare text (E_PLAIN). */
static void put_item(lbuf *o, const char *s, int enc)
{
    static const char hx[] = "0123456789ABCDEF";
    const char *q = s;
    if (enc == E_PLAIN) { lb_str(o, s); return; }
    if (enc == E_LIT) { lb_fmt(o, "(%s)", s); return; }
    if (enc == E_HEX) { lb_str(o, "<"); for (; *s; s++) lb_fmt(o, "%c%c", hx[(unsigned char)*s >> 4], hx[*s & 15]); lb_str(o, ">"); return; }
    if (enc == E_OCT) { lb_str(o, "("); for (; *s; s++) lb_fmt(o, "\\%03o", (unsigned char)*s); lb_str(o, ")"); return; }
    if (enc == E_U16LIT) lb_str(o, "(\xFE\xFF"); else lb_str(o, "<FEFF");
    while (*q) {
        uint32_t cp = mk_utf8_next(&q);
        if (enc == E_U16LIT) { unsigned char u[2]; u[0] = (unsigned char)(cp >> 8); u[1] = (unsigned char)cp; lb_put(o, u, 2); }
        else lb_fmt(o, "%04X", (unsigned)cp);
    }
    lb_str(o, enc == E_U16LIT ? ")" : ">");
}

/* A content stream that shows every item in the given encoding. */
static void items_content(lbuf *o, int enc)
{
    int i;
    lb_str(o, "BT /F1 12 Tf 20 180 Td\n");
    for (i = 0; i < N_ITEMS; i++) { put_item(o, k_items[k_order[i]], enc); lb_str(o, " Tj 0 -14 Td\n"); }
    lb_str(o, "ET\n");
}

static void items_text(lbuf *o)                       /* the items as plain lines of UTF-8 text */
{
    int i;
    for (i = 0; i < N_ITEMS; i++) { lb_str(o, k_items[k_order[i]]); lb_str(o, "\n"); }
}

typedef struct { const char *name; int min_hits; } leak_kind;

/* min_hits: the number of V8 findings that the reference makes on this placement (measured when the test was written); the new V8 must make exactly the same ones. 0 marks a placement
 * that the earlier V8 does not see at all. */
static const leak_kind k_kinds[] = {
    { "content literal", 7 }, { "content hex string", 7 }, { "content UTF-16BE string", 7 }, { "content octal-escaped string", 0 }, { "XMP stream", 7 }, { "embedded file", 7 },
    { "object stream", 5 }, { "form XObject", 7 }, { "annotation contents", 7 }, { "outline title", 1 }, { "JavaScript and URI", 5 }, { "two filters", 7 },
    { "earlier revision", 7 }, { "kept by choice", 7 }, { "no leak", 0 }, { "four bytes ending a buffer", 1 }
};
#define N_KINDS ((int)(sizeof k_kinds / sizeof k_kinds[0]))

/* The file for placement `kind`: objects 1 catalogue, 2 pages, 3 page, 4 content, 5 font, then what the placement needs. */
static size_t build_leak(int kind, fz_context *ctx, unsigned char **out)
{
    ldoc d;
    lbuf c, x;
    char cat[512], page[512], tmp[1024];
    int i, annots = 0;
    memset(&d, 0, sizeof d);
    memset(&c, 0, sizeof c);
    memset(&x, 0, sizeof x);
    d.ctx = ctx;
    strcpy(page, "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 200] /Resources << /Font << /F1 5 0 R >> >> /Contents 4 0 R >>");
    strcpy(cat, "<< /Type /Catalog /Pages 2 0 R >>");
    lb_str(&d.b, "%PDF-1.7\n");
    switch (kind) {
    case 0: case 12: case 13: items_content(&c, E_LIT); break;
    case 1: items_content(&c, E_HEX); break;
    case 2: items_content(&c, E_U16LIT); break;
    case 3: items_content(&c, E_OCT); break;
    default: lb_str(&c, "BT /F1 12 Tf 20 150 Td (a clean page) Tj ET\n"); break;
    }
    switch (kind) {
    case 4: {                                                    /* XMP: the name as UTF-8 and as numeric references, the rest as text */
        lbuf m = { 0 };
        const char *q = k_items[0];
        lb_str(&m, "<?xpacket begin='' id='W5M0MpCehiHzreSzNTczkc9d'?><x:xmpmeta xmlns:x='adobe:ns:meta/'><rdf:RDF><rdf:Description><dc:creator><rdf:Seq><rdf:li>");
        items_text(&m);
        lb_str(&m, "</rdf:li><rdf:li>");
        while (*q) lb_fmt(&m, "&#x%X;", (unsigned)mk_utf8_next(&q));
        lb_str(&m, "</rdf:li></rdf:Seq></dc:creator></rdf:Description></rdf:RDF></x:xmpmeta><?xpacket end='w'?>");
        ld_stream(&d, 6, "/Type /Metadata /Subtype /XML", m.d, m.n, 0);
        free(m.d);
        strcpy(cat, "<< /Type /Catalog /Pages 2 0 R /Metadata 6 0 R >>");
        break;
    }
    case 5:                                                      /* an embedded file, deflated */
        items_text(&x);
        ld_stream(&d, 6, "/Type /EmbeddedFile", x.d, x.n, 1);
        ld_obj(&d, 7, "<< /Type /Filespec /F (notes.txt) /EF << /F 6 0 R >> >>");
        strcpy(cat, "<< /Type /Catalog /Pages 2 0 R /Names << /EmbeddedFiles << /Names [(notes.txt) 7 0 R] >> >> >>");
        break;
    case 6: {                                                    /* an object stream: three objects whose strings carry the items */
        lbuf body = { 0 }, head = { 0 };
        size_t first;
        for (i = 0; i < 3; i++) {
            lbuf one = { 0 };
            lb_str(&one, "<< /Title ");
            put_item(&one, k_items[i], i == 1 ? E_HEXU16 : E_LIT);
            lb_str(&one, " /Alt "); put_item(&one, k_items[3 + i], E_LIT); lb_str(&one, " >>\n");
            lb_fmt(&head, "%d %lu ", 20 + i, (unsigned long)body.n);
            lb_put(&body, one.d, one.n);
            free(one.d);
        }
        first = head.n;
        lb_put(&head, body.d, body.n);
        snprintf(tmp, sizeof tmp, "/Type /ObjStm /N 3 /First %lu", (unsigned long)first);
        ld_stream(&d, 6, tmp, head.d, head.n, 1);
        free(body.d); free(head.d);
        break;
    }
    case 7: {                                                    /* a Form XObject, deflated, drawn by the page */
        lbuf f = { 0 };
        items_content(&f, E_LIT);
        ld_stream(&d, 6, "/Type /XObject /Subtype /Form /BBox [0 0 300 200] /Resources << /Font << /F1 5 0 R >> >>", f.d, f.n, 1);
        free(f.d);
        strcpy(page, "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 200] /Resources << /Font << /F1 5 0 R >> /XObject << /Fm1 6 0 R >> >> /Contents 4 0 R >>");
        c.n = 0; lb_str(&c, "/Fm1 Do\n");
        break;
    }
    case 8: {                                                    /* annotation /Contents as hex UTF-16BE (what an editor writes) and /T as a literal */
        lbuf a = { 0 };
        lb_str(&a, "<< /Type /Annot /Subtype /Text /Rect [20 20 40 40] /Contents <FEFF");
        for (i = 0; i < N_ITEMS; i++) {
            const char *q = k_items[i];
            while (*q) lb_fmt(&a, "%04X", (unsigned)mk_utf8_next(&q));
            lb_str(&a, "0020");
        }
        lb_fmt(&a, "> /T (%s) >>", k_items[3]);
        ld_obj(&d, 6, (const char *)a.d);
        free(a.d);
        annots = 1;
        break;
    }
    case 9: {                                                    /* an outline whose title is a raw UTF-16BE string */
        lbuf a = { 0 };
        lb_str(&a, "<< /Title ");
        put_item(&a, k_items[0], E_U16LIT);
        lb_str(&a, " /Parent 6 0 R /Dest [3 0 R /Fit] >>");
        ld_obj(&d, 7, (const char *)a.d);
        free(a.d);
        ld_obj(&d, 6, "<< /Type /Outlines /First 7 0 R /Last 7 0 R /Count 1 >>");
        strcpy(cat, "<< /Type /Catalog /Pages 2 0 R /Outlines 6 0 R >>");
        break;
    }
    case 10: {                                                   /* an action's script (a stream, as editors write it) and a link whose URI carries the name percent-encoded */
        lbuf js = { 0 }, uri = { 0 };
        const char *q = k_items[0];
        lb_str(&js, "app.alert(\"");
        while (*q) { uint32_t cp = mk_utf8_next(&q); lb_fmt(&js, "\\u%04X", (unsigned)cp); }
        lb_fmt(&js, "\" + \"%s %s\");\n", k_items[3], k_items[4]);
        ld_stream(&d, 6, "", js.d, js.n, 0);
        ld_obj(&d, 7, "<< /S /JavaScript /JS 6 0 R >>");
        lb_str(&uri, "<< /Type /Annot /Subtype /Link /Rect [20 20 80 40] /A << /S /URI /URI (http://example.test/?n=");
        for (q = k_items[0]; *q; q++) lb_fmt(&uri, "%%%02X", (unsigned char)*q);
        lb_str(&uri, "&t=PG-1001) >> >>");
        ld_obj(&d, 8, (const char *)uri.d);
        strcpy(cat, "<< /Type /Catalog /Pages 2 0 R /OpenAction 7 0 R >>");
        free(js.d); free(uri.d);
        annots = 8;
        break;
    }
    case 11: {                                                   /* [/FlateDecode /ASCIIHexDecode]: the stored bytes are the deflated hex text, so the inflated stream is the hex of the items */
        lbuf t2 = { 0 }, hx = { 0 };
        size_t i2;
        unsigned char *z;
        size_t zn = 0;
        items_text(&t2);
        for (i2 = 0; i2 < t2.n; i2++) lb_fmt(&hx, "%02X", t2.d[i2]);
        lb_str(&hx, ">");
        z = fz_new_deflated_data(ctx, &zn, hx.d, hx.n, FZ_DEFLATE_BEST);
        ld_stream(&d, 6, "/Filter [/FlateDecode /ASCIIHexDecode]", z, zn, 0);
        fz_free(ctx, z);
        free(t2.d); free(hx.d);
        break;
    }
    case 15: {                                                   /* a target of four bytes (the shortest form there is) that ends an inflated stream with nothing after it */
        static const char tail[] = "some text before the last four bytes\nABCD";
        ld_stream(&d, 6, "/Type /EmbeddedFile", tail, sizeof tail - 1, 1);
        break;
    }
    default: break;
    }
    if (annots) snprintf(page + strlen(page) - 3, sizeof page - strlen(page) + 3, " /Annots [%d 0 R] >>", annots == 1 ? 6 : annots);
    ld_obj(&d, 1, cat);
    ld_obj(&d, 2, "<< /Type /Pages /Count 1 /Kids [3 0 R] >>");
    ld_obj(&d, 3, page);
    ld_stream(&d, 4, "", c.d, c.n, 0);
    ld_obj(&d, 5, "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>");
    {
        size_t xr;
        ld_xref(&d, 1, &xr);
        if (kind == 12) {                                        /* an incremental update that only restates the catalogue: the first revision, with the items, is still inside the file */
            size_t o9 = d.b.n, x2;
            lb_str(&d.b, "9 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n");
            x2 = d.b.n;
            lb_fmt(&d.b, "xref\n9 1\n%010lu 00000 n \ntrailer\n<< /Size 10 /Root 9 0 R /Prev %lu >>\nstartxref\n%lu\n%%%%EOF\n", (unsigned long)o9, (unsigned long)xr, (unsigned long)x2);
        }
    }
    free(c.d); free(x.d);
    *out = d.b.d;
    return d.b.n;
}

/* ================================================================ comparing two reports */

static void norm_ms(char *s)                               /* the clocks are the only thing that may differ: "ms":12.34 becomes "ms":0 */
{
    char *p = s, *w = s;
    while (*p) {
        if (!strncmp(p, "\"ms\":", 5)) {
            memcpy(w, "\"ms\":0", 6); w += 6; p += 5;
            while (*p && ((*p >= '0' && *p <= '9') || *p == '.' || *p == '-' || *p == '+' || *p == 'e' || *p == 'E')) p++;
            continue;
        }
        *w++ = *p++;
    }
    *w = '\0';
}

static int count_v8(const char *json)
{
    const char *p = json;
    int n = 0;
    while ((p = strstr(p, "\"check\":\"V8\"")) != NULL) { n++; p += 12; }
    return n;
}

static double v8_ms(const char *json)                      /* the ms of the V8 row of "checks" */
{
    const char *p = strstr(json, "\"id\":\"V8\""), *m;
    if (!p) return -1.0;
    m = strstr(p, "\"ms\":");
    return m ? atof(m + 5) : -1.0;
}

/* The entry of V8 that mk_verify.c calls (mk_verify_int.h). In meokdev.dll this definition is the one the link takes (this object is named before libmeokcore.a), so a shipped image
 * has no way to run a different scan: the images carry mk_selftest_none.c's, which is vk_raw. g_reference is set for the second report of run_both() and nothing else. */
static void (*g_reference)(vctx *v) = NULL;

void mk_verify_raw_entry(vctx *v)
{
    if (g_reference) g_reference(v);
    else vk_raw(v);
}

typedef struct { char *a, *b; int hits_a, hits_b, pass_a, pass_b; double ms_a, ms_b; int same, superset; size_t at; } pair_res;

static void pair_free(pair_res *r) { free(r->a); free(r->b); memset(r, 0, sizeof *r); }

/* WP-4.F: V8 tells the objects of an object stream apart (mk_verify_raw.c, scan_objstm_parts), where the reference scan reports the container. For the one kind whose container is
 * known, a reference finding at the container is matched by a current finding of the same target at one of the members. */
static int g_os_container = 0, g_os_members[8], g_os_n = 0;

static int is_os_member(int obj)
{
    int i;
    for (i = 0; i < g_os_n; i++) if (g_os_members[i] == obj) return 1;
    return 0;
}

/* 1 when every V8 finding (object, target) in reference report `cb` also appears in current report `ca`, and `pass_a <= pass_b` (WP-4.6, C146: V8 is strictly stronger). */
static int v8_is_superset(const char *ca, const char *cb, int pass_a, int pass_b)
{
    mk_jv *ja = mk_json_parse(ca, strlen(ca), NULL, 0), *jb = mk_json_parse(cb, strlen(cb), NULL, 0);
    const mk_jv *fa = ja ? mk_jv_get(ja, "findings") : NULL, *fb = jb ? mk_jv_get(jb, "findings") : NULL;
    size_t i, k;
    int ok = !(pass_a && !pass_b);
    if (!ja || !jb) { mk_jv_free(ja); mk_jv_free(jb); return 0; }
    for (i = 0; ok && fb && i < mk_jv_size(fb); i++) {
        const mk_jv *e = mk_jv_at(fb, i), *chk = mk_jv_get(e, "check");
        int obj, tgt, found = 0;
        if (!chk || !mk_jv_str(chk) || strcmp(mk_jv_str(chk), "V8") != 0) continue;
        obj = mk_jv_get(e, "object") ? (int)mk_jv_num(mk_jv_get(e, "object")) : 0;
        tgt = mk_jv_get(e, "target") ? (int)mk_jv_num(mk_jv_get(e, "target")) : -1;
        for (k = 0; fa && k < mk_jv_size(fa); k++) {
            const mk_jv *ea = mk_jv_at(fa, k), *ca_chk = mk_jv_get(ea, "check");
            int oa, ta;
            if (!ca_chk || !mk_jv_str(ca_chk) || strcmp(mk_jv_str(ca_chk), "V8") != 0) continue;
            oa = mk_jv_get(ea, "object") ? (int)mk_jv_num(mk_jv_get(ea, "object")) : 0;
            ta = mk_jv_get(ea, "target") ? (int)mk_jv_num(mk_jv_get(ea, "target")) : -1;
            if ((oa == obj || (g_os_container && obj == g_os_container && is_os_member(oa))) && ta == tgt) { found = 1; break; }
        }
        if (!found) ok = 0;
    }
    mk_jv_free(ja); mk_jv_free(jb);
    return ok;
}

/* The verifier on one image with the current V8 (a) and with the reference (b). 0, or -1 when a report could not be made. */
static int run_both(const unsigned char *img, size_t n, const char *pw, const mk_verify_plan *pl, pair_res *r)
{
    mk_json_out ja, jb;
    int pa = 0, pb = 0, ok;
    char *ca, *cb;
    memset(r, 0, sizeof *r);
    mk_json_init(&ja); mk_json_init(&jb);
    ok = mk_verify_image(img, n, pw, pl, NULL, &ja, NULL, &pa) == MK_OK;
    g_reference = mk_v8_reference_scan;
    ok = ok && mk_verify_image(img, n, pw, pl, NULL, &jb, NULL, &pb) == MK_OK;
    g_reference = NULL;
    if (!ok) { mk_json_free(&ja); mk_json_free(&jb); return -1; }
    ca = (char *)malloc(strlen(mk_json_cstr(&ja)) + 1); cb = (char *)malloc(strlen(mk_json_cstr(&jb)) + 1);
    if (!ca || !cb) { free(ca); free(cb); mk_json_free(&ja); mk_json_free(&jb); return -1; }
    strcpy(ca, mk_json_cstr(&ja)); strcpy(cb, mk_json_cstr(&jb));
    mk_json_free(&ja); mk_json_free(&jb);
    r->hits_a = count_v8(ca); r->hits_b = count_v8(cb); r->pass_a = pa; r->pass_b = pb;
    r->ms_a = v8_ms(ca); r->ms_b = v8_ms(cb);
    r->superset = v8_is_superset(ca, cb, pa, pb) && r->hits_a >= r->hits_b;
    norm_ms(ca); norm_ms(cb);
    r->same = strcmp(ca, cb) == 0 && pa == pb;
    if (!r->same) { size_t i = 0; while (ca[i] && ca[i] == cb[i]) i++; r->at = i; }
    r->a = ca; r->b = cb;
    return 0;
}

static void say_diff(const char *what, const pair_res *r)
{
    size_t from = r->at > 70 ? r->at - 70 : 0;
    fprintf(stderr, "v8: %s: the reports differ at byte %lu (passed %d/%d, V8 findings %d/%d)\n   current  : %.200s\n   reference: %.200s\n", what, (unsigned long)r->at, r->pass_a, r->pass_b,
            r->hits_a, r->hits_b, r->a + from, r->b + from);
}

/* The plan of every placement: the name, the number (digits only, as a redaction records it), the two tags and sixty decoys PG-1002 to PG-1061 (the forms of the tags share their
 * first bytes, which is the case the earlier index handled slowly and the current one by its four-byte slots). */
static mk_verify_plan *leak_plan(int kind)
{
    mk_verify_plan *p = mk_verify_plan_new();
    char tag[16];
    int i;
    if (!p) return NULL;
    mk_vp_add_expect(p, k_items[0], "name");
    mk_vp_add_expect(p, k_items[1], "rrn");
    mk_vp_add_expect(p, k_items[3], "");
    mk_vp_add_expect(p, k_items[4], "");
    for (i = 2; i <= 61; i++) { snprintf(tag, sizeof tag, "PG-%d", 1000 + i); mk_vp_add_expect(p, tag, ""); }
    mk_vp_add_expect(p, "ABCD", "");                                                       /* four bytes: the shortest target that has a form (add_form drops anything shorter) */
    if (kind == 13) {
        mk_quad pq = { 0, 0, 300, 0, 0, 200, 300, 200 };
        mk_vp_add_kept(p, 0, &pq, 1, "page", k_items[3]);                                   /* WP-4.6 (C145): kept entry bound to page 0 where PG-1001 sits */
    }
    return p;
}

static void t_same_leaks(mk_test *t)
{
    fz_context *ctx = mk_new_context(0, NULL);
    int k;
    MK_CHECK(t, ctx != NULL);
    for (k = 0; ctx && k < N_KINDS; k++) {
        unsigned char *img = NULL;
        size_t n = build_leak(k, ctx, &img);
        mk_verify_plan *pl = leak_plan(k);
        pair_res r;
        MK_CHECK(t, img != NULL && pl != NULL && n > 0);
        if (!img || !pl) { free(img); mk_verify_plan_free(pl); continue; }
        g_os_container = k == 6 ? 6 : 0; g_os_n = k == 6 ? 3 : 0;
        if (k == 6) { g_os_members[0] = 20; g_os_members[1] = 21; g_os_members[2] = 22; }
        MK_CHECK_INT(t, run_both(img, n, NULL, pl, &r), 0);
        g_os_container = 0; g_os_n = 0;
        if (k == 6 && r.a) {                                                               /* WP-4.F: every finding in the object stream is at the object that holds it, none at the container */
            mk_jv *ja = mk_json_parse(r.a, strlen(r.a), NULL, 0);
            const mk_jv *fa = ja ? mk_jv_get(ja, "findings") : NULL;
            size_t q;
            int seen_member = 0, at_container = 0;
            for (q = 0; fa && q < mk_jv_size(fa); q++) {
                const mk_jv *e = mk_jv_at(fa, q), *chk = mk_jv_get(e, "check"), *ob = mk_jv_get(e, "object");
                int obj = ob ? (int)mk_jv_num(ob) : 0;
                if (!chk || !mk_jv_str(chk) || strcmp(mk_jv_str(chk), "V8") != 0) continue;
                if (obj == 6) at_container++;
                if (obj >= 20 && obj <= 22) seen_member++;
            }
            MK_CHECK(t, seen_member >= 5 && at_container == 0);
            mk_jv_free(ja);
        }
        if (!r.superset) say_diff(k_kinds[k].name, &r);
        MK_CHECK(t, r.superset);
        if (k == 3) MK_CHECK(t, r.hits_a >= 7);                                             /* WP-4.6 (C146): octal-escaped string now caught by V8 */
        if (k_kinds[k].min_hits >= 0 && r.hits_b < k_kinds[k].min_hits) fprintf(stderr, "v8: %s: the reference made %d findings, at least %d expected\n", k_kinds[k].name, r.hits_b, k_kinds[k].min_hits);
        MK_CHECK(t, r.hits_b >= k_kinds[k].min_hits);
        MK_CHECK(t, r.hits_a >= r.hits_b);
        if (getenv("MEOK_V8_VERBOSE")) fprintf(stderr, "v8 leak %-30s file %6lu bytes, V8 findings current %d reference %d, V8 ms current %.2f reference %.2f\n", k_kinds[k].name, (unsigned long)n, r.hits_a, r.hits_b, r.ms_a, r.ms_b);
        pair_free(&r);
        mk_verify_plan_free(pl);
        free(img);
    }
    if (ctx) fz_drop_context(ctx);
}

/* WP-4.6 (C146 / R2, R3): verify V8 catches double-Flate, RunLengthDecode, #xx PDF names, and mixed Hangul+digits <FEFF...> hex strings. */
static void t_v8_hardening(mk_test *t)
{
    fz_context *ctx = mk_new_context(0, NULL);
    int c;
    MK_CHECK(t, ctx != NULL);
    for (c = 0; ctx && c < 4; c++) {
        ldoc d;
        mk_verify_plan *pl = mk_verify_plan_new();
        mk_json_out jo;
        int passed = 1;
        memset(&d, 0, sizeof d);
        d.ctx = ctx;
        mk_json_init(&jo);
        lb_str(&d.b, "%PDF-1.7\n");
        if (c == 0) {                                                                       /* double FlateDecode in a private catalogue stream */
            static const char msg[] = "note: \xEC\xA0\x95\xEB\x8B\xA4\xEC\x9D\x80 901231-1234567";
            size_t z1n = 0, z2n = 0;
            unsigned char *z1 = fz_new_deflated_data(ctx, &z1n, (const unsigned char *)msg, sizeof msg - 1, FZ_DEFLATE_BEST);
            unsigned char *z2 = fz_new_deflated_data(ctx, &z2n, z1, z1n, FZ_DEFLATE_BEST);
            ld_stream(&d, 6, "/Filter [/FlateDecode /FlateDecode]", z2, z2n, 0);
            fz_free(ctx, z1); fz_free(ctx, z2);
            ld_obj(&d, 1, "<< /Type /Catalog /Pages 2 0 R /MkBlob 6 0 R >>");
        } else if (c == 1) {                                                                /* RunLengthDecode private stream */
            static const char msg[] = "note: \xEC\xA0\x95\xEB\x8B\xA4\xEC\x9D\x80 901231-1234567";
            unsigned char rle[128];
            size_t ml = sizeof msg - 1;
            rle[0] = (unsigned char)(ml - 1);
            memcpy(rle + 1, msg, ml);
            rle[1 + ml] = 128;                                                              /* EOD */
            ld_stream(&d, 6, "/Filter /RunLengthDecode", rle, ml + 2, 0);
            ld_obj(&d, 1, "<< /Type /Catalog /Pages 2 0 R /MkBlob 6 0 R >>");
        } else if (c == 2) {                                                                /* #xx escaped PDF Name in catalogue */
            ld_obj(&d, 1, "<< /Type /Catalog /Pages 2 0 R /MkName /#EC#A0#95#EB#8B#A4#EC#9D#80#39#30#31#32#33#31#31#32#33#34#35#36#37 >>");
        } else {                                                                            /* mixed Hangul + ASCII digits inside <FEFF...> hex string */
            ld_obj(&d, 1, "<< /Type /Catalog /Pages 2 0 R /MkHex <FEFFAC000020003900300031003200330031002D0031003200330034003500360037> >>");
        }
        ld_obj(&d, 2, "<< /Type /Pages /Count 1 /Kids [3 0 R] >>");
        ld_obj(&d, 3, "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 200] /Contents 4 0 R >>");
        ld_stream(&d, 4, "", "BT ET\n", 6, 0);
        ld_xref(&d, 1, NULL);
        mk_vp_add_expect(pl, k_items[1], "rrn");
        if (c < 3) mk_vp_add_expect(pl, k_items[0], "name");
        MK_CHECK_INT(t, mk_verify_image(d.b.d, d.b.n, NULL, pl, NULL, &jo, NULL, &passed), MK_OK);
        MK_CHECK(t, !passed && count_v8(mk_json_cstr(&jo)) >= (c < 3 ? 2 : 1));
        mk_json_free(&jo);
        mk_verify_plan_free(pl);
        free(d.b.d);
    }
    if (ctx) fz_drop_context(ctx);
}


/* 1.1: the pixels of a picture that a page paints may spell six digits by chance; what is longer, what follows the pixels, a stream shorter than its pixels and a picture that no page paints
 * are read as before. */
static void t_v8_pixels(mk_test *t)
{
    static const struct { const char *text; int at, len, painted, hits; } k[] = {
        { "(234567)", 100, 512, 1, 0 }, { "(234567)", 512, 520, 1, 1 }, { "(234567)", 100, 500, 1, 1 }, { "(234567)", 100, 512, 0, 1 }, { "(9012311234567)", 100, 512, 1, 1 } };
    fz_context *ctx = mk_new_context(0, NULL);
    int c;
    MK_CHECK(t, ctx != NULL);
    for (c = 0; ctx && c < (int)(sizeof k / sizeof *k); c++) {
        ldoc d;
        unsigned char px[600];
        mk_verify_plan *pl = mk_verify_plan_new();
        mk_json_out jo;
        int passed = 0;
        memset(&d, 0, sizeof d);
        d.ctx = ctx;
        memset(px, 200, sizeof px);
        memcpy(px + k[c].at, k[c].text, strlen(k[c].text));
        mk_json_init(&jo);
        lb_str(&d.b, "%PDF-1.7\n");
        ld_obj(&d, 1, k[c].painted ? "<< /Type /Catalog /Pages 2 0 R >>" : "<< /Type /Catalog /Pages 2 0 R /MkBlob 5 0 R >>");
        ld_obj(&d, 2, "<< /Type /Pages /Count 1 /Kids [3 0 R] >>");
        ld_obj(&d, 3, k[c].painted ? "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 200] /Contents 4 0 R /Resources << /XObject << /I 5 0 R >> >> >>" : "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 200] /Contents 4 0 R >>");
        ld_stream(&d, 4, "", k[c].painted ? "q 100 0 0 100 0 0 cm /I Do Q\n" : "BT ET\n", k[c].painted ? 29 : 6, 0);
        ld_stream(&d, 5, "/Type /XObject /Subtype /Image /Width 32 /Height 16 /BitsPerComponent 8 /ColorSpace /DeviceGray", px, (size_t)k[c].len, 1);
        ld_xref(&d, 1, NULL);
        mk_vp_add_expect(pl, k[c].text[1] == '2' ? "234567" : k_items[1], "rrn");
        MK_CHECK_INT(t, mk_verify_image(d.b.d, d.b.n, NULL, pl, NULL, &jo, NULL, &passed), MK_OK);
        MK_CHECK_INT(t, count_v8(mk_json_cstr(&jo)), k[c].hits);
        MK_CHECK_INT(t, passed, k[c].hits == 0);
        mk_json_free(&jo);
        mk_verify_plan_free(pl);
        free(d.b.d);
    }
    if (ctx) fz_drop_context(ctx);
}

/* ================================================================ the hidden command: the same comparison on any file */

#define TRIAL_MAX 400

/* Words of four or more characters from the first pages of the file, as targets that the file itself holds. Returns how many were added to out (malloc'd strings). */
static int auto_targets(const unsigned char *img, size_t n, const char *pw, int want, char **out, int have, int cap)
{
    mk_session *s = NULL;
    int np, p, got = 0;
    if (want <= 0 || mk_open_memory(img, n, pw ? pw : "", NULL, &s) != MK_OK || !s) return 0;
    np = mk_page_count(s);
    for (p = 0; p < np && p < 8 && got < want && have + got < cap; p++) {
        mk_textpage *tp = NULL;
        char *txt, *w;
        if (mk_text_page(s, p, MK_TEXT_NO_ALT, &tp) != MK_OK) continue;
        txt = mk_text_range_norm(tp, 0, tp->n_norm);
        mk_text_free(tp);
        if (!txt) continue;
        for (w = txt; *w && got < want && have + got < cap;) {
            char *e;
            size_t len, cps = 0;
            const char *q;
            int dup = 0, k;
            while (*w == ' ' || *w == '\n' || *w == '\t') w++;
            for (e = w; *e && *e != ' ' && *e != '\n' && *e != '\t'; e++) {}
            len = (size_t)(e - w);
            for (q = w; q < e; q++) if (((unsigned char)*q & 0xC0) != 0x80) cps++;
            if (cps >= 4 && len < 90) {
                for (k = 0; k < have + got; k++) if (strlen(out[k]) == len && !memcmp(out[k], w, len)) { dup = 1; break; }
                if (!dup && (out[have + got] = (char *)malloc(len + 1)) != NULL) { memcpy(out[have + got], w, len); out[have + got][len] = '\0'; got++; }
            }
            w = e;
        }
        free(txt);
    }
    mk_close(s);
    return got;
}

int mk_cmd_v8_trial(mk_cli *cli, int argc, char **argv)
{
    static const char *const usage = "v8-trial <file> [--expect-gone STR]... [--auto N] [--password P]";
    const char *in = NULL, *pw = NULL;
    char *tg[TRIAL_MAX];
    int nt = 0, nown = 0, auto_n = 0, i, rc = MK_EXIT_OK;
    unsigned char *img = NULL;
    size_t n = 0;
    mk_oserr oe;
    mk_verify_plan *pl = NULL;
    mk_json_out *j = &cli->out;
    pair_res r;
    memset(&r, 0, sizeof r);
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--expect-gone") && i + 1 < argc && nt < TRIAL_MAX) tg[nt++] = argv[++i];
        else if (!strcmp(argv[i], "--auto") && i + 1 < argc) auto_n = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--password") && i + 1 < argc) pw = argv[++i];
        else if (argv[i][0] != '-' && !in) in = argv[i];
        else return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "%s", usage);
    }
    if (!in) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "%s", usage);
    if (mk_os_read_all(in, MK_MAX_FILE, &img, &n, &oe) != 0) return mk_cli_fail(cli, MK_EXIT_OPEN, "OPEN", "cannot read %s", in);
    nown = nt;
    nt += auto_targets(img, n, pw, auto_n, tg, nt, TRIAL_MAX);                       /* the strings given by the caller are borrowed, the derived ones from index nown on are owned */
    pl = mk_verify_plan_new();
    for (i = 0; pl && i < nt; i++) mk_vp_add_expect(pl, tg[i], "");
    if (!pl || pl->n_expect == 0) rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "no target string (give --expect-gone or --auto N, and a file that has words)");
    else if (run_both(img, n, pw, pl, &r) != 0) rc = mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "the verifier could not make a report");
    else {
        char diff[400] = "";
        if (!r.same) { size_t from = r.at > 60 ? r.at - 60 : 0; snprintf(diff, sizeof diff, "at byte %lu: current [%.120s] reference [%.120s]", (unsigned long)r.at, r.a + from, r.b + from); }
        mk_cli_begin_ok(cli, "v8-trial");
        mk_json_kint(j, "targets", pl->n_expect);
        mk_json_kint(j, "hits_current", r.hits_a);
        mk_json_kint(j, "hits_reference", r.hits_b);
        mk_json_kbool(j, "identical", r.same);
        mk_json_kbool(j, "superset", r.superset);
        mk_json_kbool(j, "passed_current", r.pass_a);
        mk_json_kbool(j, "passed_reference", r.pass_b);
        mk_json_knum(j, "v8_ms_current", r.ms_a);
        mk_json_knum(j, "v8_ms_reference", r.ms_b);
        mk_json_kstr(j, "first_difference", diff);
        mk_json_end_object(j);
    }
    for (i = nown; i < nt; i++) free(tg[i]);
    pair_free(&r);
    mk_verify_plan_free(pl);
    free(img);
    return rc;
}

const mk_test_case mk_tests_v8[] = {
    { "v8.same_leaks", t_same_leaks },
    { "v8.hardening", t_v8_hardening },
    { "v8.pixels", t_v8_pixels },
    { NULL, NULL }
};
