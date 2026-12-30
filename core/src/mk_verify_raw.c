/* mk_verify_raw.c: V8 (raw supplementary scan) and the revision count of V7 (design 5.6, WP-1.8).
 *
 * The scan has no PDF parser behind it on purpose: it must see what a reader of the object model cannot, above all the earlier revisions of an incremental update, whose
 * objects the current cross-reference no longer reaches. It reads the bytes of the saved file, finds every `stream ... endstream` span by its keywords, inflates the spans that
 * look like Flate, and searches the bytes between the spans, every stream as stored and every inflated stream for each target in these forms: UTF-8, UTF-16BE, and the ASCII hex
 * of both (what `<FEFF...>` strings and ActualText hold). A target that is only digits is looked for inside PDF string literals and with a '-' or a space allowed between digits
 * (so "901231-1234567" and "9012311234567" are both found) but not in the numbers of a content stream, where a 6-digit tail turns up by chance in coordinates.
 * "Raw byte search alone proves nothing" (CID-encoded text never appears as digits): it is the second line of defence, V1 and V2 are the first.
 *
 * WP-3.5 (C107): the forms are found in one pass over each buffer through two small tables, and the answer is exactly what the earlier search gave: the same buffers, the same forms,
 * the same positions, and at one position the same order of forms (so the first form to report an object is the same one). A bit table of the two-byte prefixes that any form starts
 * with rejects most positions; the others look up the forms that share their first four bytes. The earlier index was one list per two-byte prefix, and a prefix that every form of a
 * run of tags shares ("00" of a UTF-16BE hex string, "50" of a hex "P") made every "00" in a font's CMap walk all of them: 356 ms of the 380 of V8 on perf500 with 70 strings.
 * The test `verify.v8_same_leaks` and the corpus test T-V8-EQ-01 run the earlier search (kept in mk_test_v8.c) beside this one and compare what they find. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_text.h"
#include "mk_verify_int.h"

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
    if (n >= 2 && ((b[0] == 0xFE && b[1] == 0xFF) || (b[0] == 0xFF && b[1] == 0xFE))) return 1;
    for (i = 0; i < m; i++) {
        unsigned char c = b[i];
        if ((c >= 0x20 && c != 0x7F) || c == '\r' || c == '\n' || c == '\t' || c == '\f') ok++;
    }
    return ok * 10 >= m * 8;
}

/* ---------------------------------------------------------------- V7: revisions */

void vk_revisions(vctx *v)
{
    size_t n, off = 0;
    const unsigned char *b = vk_image(v, &n), *p;
    int count = 0;
    while ((p = find_bytes(b + off, n - off, "startxref", 9)) != NULL) { count++; off = (size_t)(p - b) + 9; }
    if (count > 1) {
        char en[160], ko[200];
        snprintf(en, sizeof en, "the file holds %d revisions: earlier versions of its content are still inside it", count);
        snprintf(ko, sizeof ko, "파일에 이전 판 %d개가 남아 있습니다.", count - 1);
        vk_add(v, V7, SEV_FAIL, -1, 0, -1, 0, "earlier revision of an incremental update", en, ko);
    }
}

/* ---------------------------------------------------------------- the forms of a target */

typedef struct { unsigned char *d; int len, target, unit; const char *form; } rform;      /* unit: bytes per digit in a form of the back half of a resident number (vk_target_is_half), else 0 */

typedef struct {
    vctx *v;
    rform *f; int nf, capf;
    uint32_t pair[2048];                                        /* one bit per two-byte prefix that some form starts with */
    int *slot, *next; unsigned slot_shift;                      /* the forms by the hash of their first four bytes; next[] chains those of one slot, in descending form order */
    int *dnext; char **digs; int *dlen; int *dtarget; int ndig, dcap;       /* digit-only targets, by their first four digits */
    int *dfirst;
    size_t eof_pos[64]; int n_eof;                              /* %%EOF offsets, for "earlier revision" */
    struct { int target, object, rev; } seen[600]; int nseen;
    unsigned char *kept_used;
    size_t pix_end;                                             /* 1.1: the stream being scanned is a picture that a page paints, and its first `pix_end` decoded bytes are its pixels (0 = it is not) */
    int pixels;                                                 /* the bytes being scanned are such pixels: only long matches count (PIX_DIGITS, PIX_BYTES) */
    fz_context *ctx;
    int syntax, stream; vk_lex lex;                             /* 1.1: what the buffer being scanned is made of (VK_SYNTAX_*, mk_verify_names.c), or -1: the role of stream object `stream` says it */
    int in_obj;                                                 /* WP-4.F: the object, inside an object stream, whose bytes are being scanned (0 = the bytes belong to the container or to no stream) */
} rawc;

/* 1.1: the grey of dark ink is 48 to 57 in many pixels, which are the codes of the digits, and a colour scan of a page is 26 MB of them: the six digits of a resident number turned up in one by
 * chance, and the save was refused. In the pixels of a picture that a page paints a match has to be this long to be anything but chance. What such a stream holds after its last pixel, one that
 * is shorter than its pixels, and a stream that says it is a picture but that no page paints, are read like any other. */
#define PIX_DIGITS 10
#define PIX_BYTES 8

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
    f->unit = vk_target_is_half(c->v, target) ? len / 7 : 0;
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

static int kept_take_raw(rawc *c, int target, int early, int pg, const char *role)
{
    const mk_verify_plan *pl = vk_plan(c->v);
    int i;
    if (early || vk_target_is_global(c->v, target)) return 0;
    for (i = 0; i < pl->n_kept; i++) {
        if (c->kept_used[i] || !pl->kept[i].text) continue;
        if (!mk_vp_kept_matches_place(&pl->kept[i], pg, role)) continue;
        if (vk_kept_text_matches(c->v, target, pl->kept[i].text)) { c->kept_used[i] = 1; return i + 1; }
    }
    return 0;
}

static void hit_obj(rawc *c, const unsigned char *img, size_t n, size_t start_off, int explicit_obj, int target, int inflated, const char *form)
{
    int obj = explicit_obj > 0 ? explicit_obj : obj_at(img, n, start_off), rev = 0, i, early, pg;
    char where[160], ko[120], ext[48], role[80], role_ko[80];
    if (explicit_obj > 0) {
        rev = c->n_eof > 0 ? c->n_eof - 1 : 0;
        early = 0;
    } else {
        for (i = 0; i < c->n_eof; i++) if (c->eof_pos[i] < start_off) rev++;
        early = c->n_eof > 1 && rev < c->n_eof - 1;
    }
    if (c->in_obj > 0) obj = c->in_obj;                                   /* bytes of an object stream belong to the object that holds them (WP-4.F), so that a kept entry bound to a place is judged at that place */
    for (i = 0; i < c->nseen; i++) if (c->seen[i].target == target && c->seen[i].object == obj && c->seen[i].rev == rev) return;
    if (c->nseen < 600) { c->seen[c->nseen].target = target; c->seen[c->nseen].object = obj; c->seen[c->nseen].rev = rev; c->nseen++; }
    vk_object_place(c->v, obj, role, sizeof role, role_ko, sizeof role_ko, &pg);
    if (early) { snprintf(where, sizeof where, "an earlier revision of the file (object %d)", obj); snprintf(ko, sizeof ko, "파일 안의 이전 판(개체 %d)", obj); }
    else { snprintf(where, sizeof where, "%s (object %d, %s)", role, obj, inflated ? "decoded stream" : "raw bytes"); snprintf(ko, sizeof ko, "%s(개체 %d)", role_ko, obj); }
    snprintf(ext, sizeof ext, "%s form", form ? form : "string");
    vk_found(c->v, V8, early ? -1 : pg, obj, target, kept_take_raw(c, target, early, pg, early ? where : role), where, ko, ext);
}

/* ---------------------------------------------------------------- scanning a buffer */

static void scan_forms_ex(rawc *c, const unsigned char *b, size_t n, const unsigned char *img, size_t imgn, size_t off, int inflated, int explicit_obj);

/* Is the unit (2 bytes: UTF-16BE or the hex of a byte, 4: the hex of UTF-16BE) at p a digit? hex says which of the two of 2 bytes it is. */
static int digit_unit(const unsigned char *p, int unit, int hex)
{
    if (unit == 4) { if (p[0] != '0' || p[1] != '0') return 0; p += 2; }
    if (unit == 4 || hex) return p[0] == '3' && p[1] >= '0' && p[1] <= '9';
    return p[0] == 0 && p[1] >= '0' && p[1] <= '9';
}

/* The back half of a resident number at b + i, in the bytes of f: by itself, or at the end of the whole number (is_half in mk_verify.c). */
static int half_at(const rform *f, const unsigned char *b, size_t n, size_t i)
{
    size_t u = (size_t)f->unit;
    int hex = f->d[0] != 0, left = 0;
    if (i + (size_t)f->len + u <= n && digit_unit(b + i + f->len, f->unit, hex)) return 0;
    while (left < 6 && i >= (size_t)(left + 1) * u && digit_unit(b + i - (size_t)(left + 1) * u, f->unit, hex)) left++;
    return left == 0 || left == 6;
}

/* A number found only across a separator ("234" "567" in "1234-5678") must stand alone; one found contiguous may be the tail of a longer number (a back-6 mask). */
static int digit_ok(const char *cd, const unsigned char *sepb, int len, int p, int dl, int half)
{
    int k, across = 0;
    if (half) {                                                 /* the same rule as half_at; it may be letter-spaced, but has no dash inside */
        int left = 0;
        for (k = p + 1; k < p + dl; k++) if (sepb[k] == 2) return 0;
        if (p + dl < len && !sepb[p + dl] && cd[p + dl] >= '0' && cd[p + dl] <= '9') return 0;
        while (left < 6 && p - left > 0 && !sepb[p - left] && cd[p - left - 1] >= '0' && cd[p - left - 1] <= '9') left++;
        return left == 0 || left == 6;
    }
    for (k = p + 1; k < p + dl; k++) if (sepb[k]) across = 1;
    if (!across) return 1;
    return !((p > 0 && cd[p - 1] >= '0' && cd[p - 1] <= '9') || (p + dl < len && cd[p + dl] >= '0' && cd[p + dl] <= '9'));
}

/* The digit-only targets in one decoded string: cd holds its digits and a stand-in 'x' for anything else, sepb marks a digit that follows a skipped space (1) or '-' (2). */
static void match_digits(rawc *c, const char *cd, const unsigned char *sepb, int len, const unsigned char *img, size_t imgn, size_t at, int inflated, int explicit_obj)
{
    int p;
    for (p = 0; p + 4 <= len; p++) {
        int a, h;
        if (cd[p] < '0' || cd[p] > '9' || cd[p + 1] < '0' || cd[p + 1] > '9' || cd[p + 2] < '0' || cd[p + 2] > '9' || cd[p + 3] < '0' || cd[p + 3] > '9') continue;
        h = (cd[p] - '0') * 1000 + (cd[p + 1] - '0') * 100 + (cd[p + 2] - '0') * 10 + (cd[p + 3] - '0');
        for (a = c->dfirst[h]; a >= 0; a = c->dnext[a])
            if ((!c->pixels || c->dlen[a] >= PIX_DIGITS) && p + c->dlen[a] <= len && memcmp(cd + p, c->digs[a], (size_t)c->dlen[a]) == 0 && digit_ok(cd, sepb, len, p, c->dlen[a], vk_target_is_half(c->v, c->dtarget[a]))) hit_obj(c, img, imgn, at, explicit_obj, c->dtarget[a], inflated, "digits");
    }
}

static int hexval(unsigned char ch)
{
    return ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 : -1;
}

static int is_pdf_delim(unsigned char ch)
{
    return ch == 0 || ch == '\t' || ch == '\n' || ch == '\f' || ch == '\r' || ch == ' ' ||
           ch == '(' || ch == ')' || ch == '<' || ch == '>' || ch == '[' || ch == ']' || ch == '{' || ch == '}' || ch == '/' || ch == '%';
}

static void extract_and_match_digits(rawc *c, const unsigned char *raw, size_t rlen, const unsigned char *img, size_t imgn, size_t at, int inflated, int explicit_obj)
{
    char cd[4200];
    unsigned char sepb[4200];
    size_t k;
    int len = 0, pend = 0;
    if (c->ndig == 0 || rlen < 4) return;
    for (k = 0; k < rlen && len < (int)sizeof cd - 2; k++) {
        unsigned char ch = raw[k];
        if (ch >= '0' && ch <= '9') { sepb[len] = (unsigned char)pend; cd[len++] = (char)ch; pend = 0; }
        else if ((ch == '-' || ch == ' ') && len > 0 && cd[len - 1] >= '0' && cd[len - 1] <= '9' && !pend) pend = ch == '-' ? 2 : 1;
        else { if (len == 0 || cd[len - 1] != 'x') { sepb[len] = 0; cd[len++] = 'x'; } pend = 0; }
    }
    cd[len] = '\0';
    match_digits(c, cd, sepb, len, img, imgn, at, inflated, explicit_obj);
}

/* Decode UTF-16BE/LE bytes (with or without BOM, including mixed Hangul + ASCII digits) to UTF-8 and run form + digit scans (WP-4.6, C146 / R3). */
static void utf16_decode_scan(rawc *c, const unsigned char *raw, size_t rlen, const unsigned char *img, size_t imgn, size_t at, int inflated, int explicit_obj, int do_digits)
{
    unsigned char u8[12300];
    size_t i = 0, out = 0;
    int le = 0, has_bom = 0;
    if (rlen < 4 || (rlen & 1)) return;
    if (raw[0] == 0xFE && raw[1] == 0xFF) { has_bom = 1; i = 2; }
    else if (raw[0] == 0xFF && raw[1] == 0xFE) { has_bom = 1; le = 1; i = 2; }
    else {
        size_t k, units = rlen / 2, plausible = 0;
        for (k = 0; k < rlen; k += 2) {
            unsigned u = ((unsigned)raw[k] << 8) | raw[k + 1];
            if (u == 0) return;
            if ((u >= 0x20 && u <= 0x7E) || (u >= 0xAC00 && u <= 0xD7A3) || (u >= 0x3131 && u <= 0x318E) || (u >= 0xFF01 && u <= 0xFF5E) || u == '\n' || u == '\r' || u == '\t') plausible++;
        }
        if (plausible * 2 < units) return;
    }
    for (; i + 1 < rlen && out + 4 < sizeof u8; i += 2) {
        unsigned u = le ? ((unsigned)raw[i] | ((unsigned)raw[i + 1] << 8)) : (((unsigned)raw[i] << 8) | raw[i + 1]);
        uint32_t cp = u;
        if (u >= 0xD800 && u < 0xDC00 && i + 3 < rlen) {
            unsigned lo = le ? ((unsigned)raw[i + 2] | ((unsigned)raw[i + 3] << 8)) : (((unsigned)raw[i + 2] << 8) | raw[i + 3]);
            if (lo >= 0xDC00 && lo <= 0xDFFF) { cp = 0x10000u + ((u - 0xD800u) << 10) + (lo - 0xDC00u); i += 2; }
        }
        if (cp == 0) continue;
        out += (size_t)mk_utf8_put((char *)u8 + out, cp);
    }
    if (out >= 4) {
        scan_forms_ex(c, u8, out, img, imgn, at, inflated, explicit_obj);
        if (do_digits && c->ndig > 0) extract_and_match_digits(c, u8, out, img, imgn, at, inflated, explicit_obj);
    }
    (void)has_bom;
}

/* PDF tokens in a content/object/skeleton buffer: hex strings <...>, literal strings (...) with full PDF escape decoding (octal \ddd, \n\r\t\b\f\(\)\\, line continuations),
 * and /Name#xx tokens (WP-4.6, C146 / R3). Runs form + UTF-16 + digit matching on decoded bytes. */
static void scan_pdf_tokens(rawc *c, const unsigned char *b, size_t n, const unsigned char *img, size_t imgn, size_t off, int inflated, int explicit_obj, int do_digits)
{
    size_t i = 0;
    unsigned char raw[8192];
    if (c->nf == 0 && (!do_digits || c->ndig == 0)) return;
    while (i < n) {
        size_t j, at;
        if (b[i] == '<' && i + 1 < n && b[i + 1] != '<' && (i == 0 || b[i - 1] != '<')) {
            int nb = 0, hi = -1;
            for (j = i + 1; j < n && b[j] != '>' && nb < 4096; j++) {
                int hv = hexval(b[j]);
                if (hv < 0) { if (b[j] == ' ' || b[j] == '\r' || b[j] == '\n' || b[j] == '\t' || b[j] == '\f') continue; nb = -1; break; }
                if (hi < 0) hi = hv; else { raw[nb++] = (unsigned char)(hi * 16 + hv); hi = -1; }
            }
            if (nb >= 0 && hi >= 0 && nb < 4096 && j < n && b[j] == '>') raw[nb++] = (unsigned char)(hi * 16);
            if (nb >= 2 && j < n && b[j] == '>') {
                at = inflated ? off : off + i;
                if (nb >= 4) scan_forms_ex(c, raw, (size_t)nb, img, imgn, at, inflated, explicit_obj);
                utf16_decode_scan(c, raw, (size_t)nb, img, imgn, at, inflated, explicit_obj, do_digits);
                if (do_digits && c->ndig > 0) extract_and_match_digits(c, raw, (size_t)nb, img, imgn, at, inflated, explicit_obj);
                i = j + 1;
                continue;
            }
            i++;
            continue;
        }
        if (b[i] == '(') {
            int depth = 1, had_esc = 0;
            size_t rlen = 0;
            j = i + 1;
            while (j < n && depth > 0 && rlen < sizeof raw) {
                unsigned char ch = b[j++];
                if (ch == '\\' && j < n) {
                    unsigned char e = b[j++];
                    had_esc = 1;
                    if (e == '\r') { if (j < n && b[j] == '\n') j++; continue; }
                    if (e == '\n') continue;
                    if (e == 'n') raw[rlen++] = '\n';
                    else if (e == 'r') raw[rlen++] = '\r';
                    else if (e == 't') raw[rlen++] = '\t';
                    else if (e == 'b') raw[rlen++] = '\b';
                    else if (e == 'f') raw[rlen++] = '\f';
                    else if (e >= '0' && e <= '7') {
                        unsigned v = (unsigned)(e - '0');
                        if (j < n && b[j] >= '0' && b[j] <= '7') { v = v * 8u + (unsigned)(b[j++] - '0'); }
                        if (j < n && b[j] >= '0' && b[j] <= '7') { v = v * 8u + (unsigned)(b[j++] - '0'); }
                        raw[rlen++] = (unsigned char)(v & 0xFFu);
                    } else raw[rlen++] = e;
                    continue;
                }
                if (ch == '(') { depth++; raw[rlen++] = ch; continue; }
                if (ch == ')') { depth--; if (depth > 0) raw[rlen++] = ch; continue; }
                raw[rlen++] = ch;
            }
            at = inflated ? off : off + i;
            if (had_esc && rlen >= 4) scan_forms_ex(c, raw, rlen, img, imgn, at, inflated, explicit_obj);
            if (had_esc || (rlen >= 4 && ((raw[0] == 0xFE && raw[1] == 0xFF) || (raw[0] == 0xFF && raw[1] == 0xFE))))
                utf16_decode_scan(c, raw, rlen, img, imgn, at, inflated, explicit_obj, do_digits);
            if (do_digits && c->ndig > 0) extract_and_match_digits(c, raw, rlen, img, imgn, at, inflated, explicit_obj);
            i = j > i ? j : i + 1;
            continue;
        }
        if (b[i] == '/') {
            int had_hash = 0;
            size_t rlen = 0;
            j = i + 1;
            while (j < n && !is_pdf_delim(b[j]) && rlen < 512) {
                if (b[j] == '#' && j + 2 < n && hexval(b[j + 1]) >= 0 && hexval(b[j + 2]) >= 0) {
                    raw[rlen++] = (unsigned char)(hexval(b[j + 1]) * 16 + hexval(b[j + 2]));
                    had_hash = 1;
                    j += 3;
                } else raw[rlen++] = b[j++];
            }
            if (had_hash && rlen >= 4) {
                at = inflated ? off : off + i;
                scan_forms_ex(c, raw, rlen, img, imgn, at, inflated, explicit_obj);
                utf16_decode_scan(c, raw, rlen, img, imgn, at, inflated, explicit_obj, do_digits);
                if (do_digits && c->ndig > 0) extract_and_match_digits(c, raw, rlen, img, imgn, at, inflated, explicit_obj);
            }
            i = j > i ? j : i + 1;
            continue;
        }
        i++;
    }
}

/* A stream that holds plain text no page paints (an attachment, XMP, XFA, or private stream): the digit targets are looked for anywhere in it, a separator allowed between digits. The text is cut into windows. */
static void scan_digit_plain(rawc *c, const unsigned char *b, size_t n, const unsigned char *img, size_t imgn, size_t off, int inflated, int explicit_obj)
{
    char cd[4100];
    unsigned char sepb[4100];
    size_t i;
    int len = 0, pend = 0;
    if (c->ndig == 0) return;
    for (i = 0; i <= n; i++) {
        int ch = i < n ? b[i] : -1;
        if (ch >= '0' && ch <= '9') { sepb[len] = (unsigned char)pend; cd[len++] = (char)ch; pend = 0; }
        else if ((ch == '-' || ch == ' ') && len > 0 && cd[len - 1] >= '0' && cd[len - 1] <= '9' && !pend) pend = ch == '-' ? 2 : 1;
        else { if (ch >= 0 && len > 0 && cd[len - 1] != 'x') { sepb[len] = 0; cd[len++] = 'x'; } pend = 0; }
        if (ch < 0 || len >= (int)sizeof cd - 2) {
            cd[len] = '\0';
            match_digits(c, cd, sepb, len, img, imgn, inflated ? off : off + i, inflated, explicit_obj);
            len = 0; pend = 0;
        }
    }
}

/* The slot of the forms that start with these four bytes. */
static unsigned slot_of(const rawc *c, const unsigned char *p)
{
    uint32_t key = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
    return (unsigned)((key * 2654435761u) >> c->slot_shift);
}

/* 1.1: is the match a piece of a word of the PDF format, such as /Contents? Asked only of buffers that are syntax, and only for a match. */
static int format_word(rawc *c, const unsigned char *b, size_t n, size_t i, size_t len)
{
    if (c->syntax < 0) c->syntax = vk_object_syntax(c->v, c->stream);
    return c->syntax != VK_SYNTAX_NONE && vk_format_bytes(c->ctx, &c->lex, b, n, i, len, c->syntax);
}

/* Every form has at least four bytes (add_form), so a match needs i + 4 <= n. The order of the hits is the order of the earlier search: by position, and at one position by
 * descending form number (the chain of a slot is built in that order and holds, among others, every form that shares the first four bytes). */
static void scan_forms_ex(rawc *c, const unsigned char *b, size_t n, const unsigned char *img, size_t imgn, size_t off, int inflated, int explicit_obj)
{
    size_t i;
    if (n < 4) return;
    for (i = 0; i + 3 < n; i++) {
        unsigned pre = ((unsigned)b[i] << 8) | b[i + 1];
        int k;
        if (!(c->pair[pre >> 5] & (1u << (pre & 31)))) continue;
        for (k = c->slot[slot_of(c, b + i)]; k >= 0; k = c->next[k]) {
            const rform *f = &c->f[k];
            if ((!c->pixels || f->len >= PIX_BYTES) && i + (size_t)f->len <= n && memcmp(b + i, f->d, (size_t)f->len) == 0 && (!f->unit || half_at(f, b, n, i)) && !format_word(c, b, n, i, (size_t)f->len)) hit_obj(c, img, imgn, inflated ? off : off + i, explicit_obj, f->target, inflated, f->form);
        }
    }
}

/* The two tables, once the forms are known: a bit per two-byte prefix, and the forms by the hash of their first four bytes (about two slots per form). */
static int index_forms(rawc *c)
{
    unsigned tab = 16, bits = 4;
    int i;
    while (tab < (unsigned)c->nf * 2u) { tab <<= 1; bits++; }
    c->slot_shift = 32u - bits;
    c->slot = (int *)malloc((size_t)tab * sizeof(int));
    c->next = (int *)malloc((size_t)(c->nf + 1) * sizeof(int));
    if (!c->slot || !c->next) return -1;
    for (i = 0; i < (int)tab; i++) c->slot[i] = -1;
    for (i = 0; i < c->nf; i++) {
        const unsigned char *d = c->f[i].d;
        unsigned pre = ((unsigned)d[0] << 8) | d[1], h = slot_of(c, d);
        c->pair[pre >> 5] |= 1u << (pre & 31);
        c->next[i] = c->slot[h];
        c->slot[h] = i;
    }
    return 0;
}

static void scan_buf_ex(rawc *c, const unsigned char *b, size_t n, const unsigned char *img, size_t imgn, size_t off, int inflated, int explicit_obj, int digits_ok, int plain)
{
    int syntax = c->syntax;
    memset(&c->lex, 0, sizeof c->lex);
    c->lex.head = b == img;
    scan_forms_ex(c, b, n, img, imgn, off, inflated, explicit_obj);
    c->syntax = VK_SYNTAX_NONE;                                 /* what follows reads the insides of strings */
    if (plain) scan_digit_plain(c, b, n, img, imgn, off, inflated, explicit_obj);
    scan_pdf_tokens(c, b, n, img, imgn, off, inflated, explicit_obj, digits_ok || plain);
    c->syntax = syntax;
}

/* The same for `n` bytes that start at byte `at` of a decoded stream: the pixels of a picture (c->pix_end) and what follows them are told apart. */
static void scan_part(rawc *c, const unsigned char *b, size_t n, size_t at, const unsigned char *img, size_t imgn, size_t off, int explicit_obj, int plain)
{
    size_t k = c->pix_end > at ? c->pix_end - at : 0;
    if (k > n) k = n;
    if (at > 0 || k > 0) c->syntax = VK_SYNTAX_NONE;                    /* from the middle of a stream nothing can be said about its syntax */
    if (k > 0) { c->pixels = 1; scan_buf_ex(c, b, k, img, imgn, off, 1, explicit_obj, text_like(b, k), plain); c->pixels = 0; }
    if (k < n) scan_buf_ex(c, b + k, n - k, img, imgn, off, 1, explicit_obj, text_like(b + k, n - k), plain);
}

static void scan_buf(rawc *c, const unsigned char *b, size_t n, const unsigned char *img, size_t imgn, size_t off, int inflated, int digits_ok, int plain)
{
    scan_buf_ex(c, b, n, img, imgn, off, inflated, 0, digits_ok, plain);
}

/* WP-4.F: an object stream holds many objects in one decoded run. Scanned whole, every occurrence is the container's, and a kept-by-choice entry that is bound to a place (C145)
 * can excuse nothing in it: a save was refused for a name that the person had unticked in an annotation or a bookmark, only because the writer packs those objects together.
 * The header of the decoded run ("number offset" pairs, `n_obj` of them, the first object at `first`) says where each object lies; each is scanned on its own and attributed to
 * its own number. Returns 0 when the header does not parse or its offsets are not ascending, and the caller scans the run whole, as before. */
static int scan_objstm_parts(rawc *c, const unsigned char *u, size_t un, const unsigned char *img, size_t imgn, size_t off, int inflated, int explicit_obj, int digits_ok, long n_obj, long first)
{
    long *num, *at, i;
    size_t pos = 0;
    int ok = 1;
    if (n_obj <= 0 || n_obj > 200000 || first <= 0 || (size_t)first > un) return 0;
    num = (long *)malloc((size_t)n_obj * sizeof *num);
    at = (long *)malloc((size_t)n_obj * sizeof *at);
    if (!num || !at) { free(num); free(at); return 0; }
    for (i = 0; i < n_obj && ok; i++) {
        long v[2];
        int k;
        for (k = 0; k < 2 && ok; k++) {
            long x = 0;
            int digits = 0;
            while (pos < (size_t)first && (u[pos] == ' ' || u[pos] == '\n' || u[pos] == '\r' || u[pos] == '\t')) pos++;
            while (pos < (size_t)first && u[pos] >= '0' && u[pos] <= '9' && x < 100000000) { x = x * 10 + (u[pos] - '0'); pos++; digits++; }
            if (!digits) ok = 0;
            v[k] = x;
        }
        if (ok) { num[i] = v[0]; at[i] = v[1]; if (i > 0 && at[i] < at[i - 1]) ok = 0; }
    }
    if (ok) {
        int syntax = c->syntax;
        c->syntax = VK_SYNTAX_FILE;
        scan_buf_ex(c, u, (size_t)first, img, imgn, off, inflated, explicit_obj, digits_ok, 0);       /* the header: the container's own bytes */
        for (i = 0; i < n_obj; i++) {
            size_t a = (size_t)first + (size_t)at[i], e = i + 1 < n_obj ? (size_t)first + (size_t)at[i + 1] : un;
            if (a >= un) continue;
            if (e > un) e = un;
            c->in_obj = (int)num[i];
            scan_buf_ex(c, u + a, e - a, img, imgn, off, inflated, explicit_obj, digits_ok, 0);
            c->in_obj = 0;
        }
        c->syntax = syntax;
    }
    free(num); free(at);
    return ok;
}

/* The /N and /First of the dictionary in front of the stream keyword at `soff` when it is an object stream, else 0 in both. The dictionary is read from the bytes of the file, because an
 * earlier revision's object stream is not what the current cross-reference reaches. */
static int objstm_dict_at(const unsigned char *img, size_t n, size_t soff, long *n_obj, long *first)
{
    size_t lo = soff > 4096 ? soff - 4096 : 0, i = soff, d0 = lo;
    const unsigned char *p;
    int k;
    *n_obj = 0; *first = 0;
    if (soff > n) return 0;
    while (i > lo + 3) {                                                 /* the start of the object: the last "obj" keyword in front of the stream that is not "endobj" */
        i--;
        if (img[i] == 'j' && img[i - 1] == 'b' && img[i - 2] == 'o' && img[i - 3] != 'd') { d0 = i + 1; break; }
    }
    if (!find_bytes(img + d0, soff - d0, "/ObjStm", 7)) return 0;
    for (k = 0; k < 2; k++) {
        const char *key = k == 0 ? "/N" : "/First";
        size_t kl = strlen(key);
        const unsigned char *q = img + d0, *end = img + soff;
        long x = 0;
        while ((p = find_bytes(q, (size_t)(end - q), key, kl)) != NULL) {
            const unsigned char *r = p + kl;
            if (r < end && (*r == ' ' || *r == '\n' || *r == '\r' || *r == '\t' || (*r >= '0' && *r <= '9'))) {
                while (r < end && (*r == ' ' || *r == '\n' || *r == '\r' || *r == '\t')) r++;
                while (r < end && *r >= '0' && *r <= '9' && x < 100000000) { x = x * 10 + (*r - '0'); r++; }
                break;
            }
            q = p + kl;
        }
        if (k == 0) *n_obj = x; else *first = x;
    }
    return *n_obj > 0 && *first > 0;
}

/* WP-4.G (RR-2): a decoded stream is read in whole up to this size (as before), and in pieces beyond it up to SCAN_LIMIT; past that the verdict is "cannot verify" (fail closed).
 * Why a stream may be long and why the end is not skipped. A secret placed after tens of megabytes of padding behind a filter chain is read by any reader that decodes the chain
 * to its end, so a scan that stopped at a size cap would pass it. The cap used to be 32 MB in the second pass and 96 MB in the Flate pass, silent in both. Beyond the first buffer the
 * stream is now scanned piece by piece (8 MB each, the last 4 KB of a piece scanned again at the head of the next so that a string that straddles a boundary is seen), which costs
 * time in proportion to the decoded size and no more memory than one piece. A decoded size of 2 GiB or more is not a document; it is a bomb or a damaged stream, and it is refused. */
#define SCAN_WHOLE (32u << 20)
#define SCAN_PIECE (8u << 20)
#define SCAN_OVERLAP 4096u
#define SCAN_LIMIT (2047u << 20)

/* the rest of a decoded stream, after `first` (the last bytes of what was scanned already) */
static void scan_rest(rawc *c, fz_context *ctx, fz_stream *s, const unsigned char *first, size_t first_n, const unsigned char *img, size_t imgn, size_t off, int explicit_obj, int plain, size_t total)
{
    unsigned char *buf = (unsigned char *)malloc((size_t)SCAN_OVERLAP + SCAN_PIECE);
    size_t have = 0;
    if (!buf) { vk_cannot(c->v, V8, "out of memory while reading a long stream"); return; }
    if (first_n > SCAN_OVERLAP) { first += first_n - SCAN_OVERLAP; first_n = SCAN_OVERLAP; }
    memcpy(buf, first, first_n);
    have = first_n;
    for (;;) {
        size_t got = 0;
        int eof = 0;
        fz_try(ctx) {
            while (got < SCAN_PIECE) {
                size_t r = fz_read(ctx, s, buf + have + got, SCAN_PIECE - got);
                if (r == 0) { eof = 1; break; }
                got += r;
            }
        }
        fz_catch(ctx) eof = 1;                                           /* what was decoded before the error is still searched */
        total += got;
        if (got > 0) scan_part(c, buf, have + got, total - got - have, img, imgn, off, explicit_obj, plain);
        if (eof) break;
        if (total >= SCAN_LIMIT) { vk_cannot(c->v, V8, "a stream is more than 2 GiB once decoded and was not read to its end"); break; }
        memmove(buf, buf + have + got - SCAN_OVERLAP, SCAN_OVERLAP);
        have = SCAN_OVERLAP;
    }
    free(buf);
}

/* One Flate layer, from memory. Returns what was inflated, up to SCAN_WHOLE; when there is more, *rest is the open stream positioned after it (the caller drops it), else NULL. */
static unsigned char *inflate_span(fz_context *ctx, const unsigned char *d, size_t n, size_t *outn, fz_stream **rest)
{
    unsigned char *out = NULL;
    size_t cap = 1u << 16, len = 0;
    fz_stream *src = NULL, *fl = NULL;
    fz_var(out); fz_var(src); fz_var(fl);
    *rest = NULL;
    fz_try(ctx) {
        out = (unsigned char *)fz_malloc(ctx, cap);
        src = fz_open_memory(ctx, d, n);
        fl = fz_open_flated(ctx, src, 15);
        for (;;) {
            size_t r;
            if (len == cap) { if (cap >= SCAN_WHOLE) { *rest = fl; fl = NULL; break; } cap *= 2; out = (unsigned char *)fz_realloc(ctx, out, cap); }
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

/* the general-purpose filters: whatever they decode to, a reader reads it as the writer meant it (ISO 32000 7.4: the ASCII, LZW, Flate and run-length filters) */
static int filter_general(fz_context *ctx, pdf_obj *f)
{
    static const char *const ok[] = { "ASCIIHexDecode", "AHx", "ASCII85Decode", "A85", "LZWDecode", "LZW", "FlateDecode", "Fl", "RunLengthDecode", "RL" };
    const char *nm = pdf_to_name(ctx, f);
    size_t i;
    if (!nm || !nm[0]) return 0;
    for (i = 0; i < sizeof ok / sizeof *ok; i++) if (!strcmp(nm, ok[i])) return 1;
    return 0;
}

int mk_chain_general(fz_context *ctx, pdf_obj *flt)
{
    int i, n;
    if (!flt) return 1;                                                   /* no filter: nothing to decode */
    if (pdf_is_name(ctx, flt)) return filter_general(ctx, flt);
    if (!pdf_is_array(ctx, flt)) return 0;
    n = pdf_array_len(ctx, flt);
    for (i = 0; i < n; i++) if (!filter_general(ctx, pdf_array_get(ctx, flt, i))) return 0;
    return 1;
}

void vk_raw(vctx *v)
{
    size_t n, pos = 0, last = 0;
    const unsigned char *img = vk_image(v, &n), *p;
    rawc *c = (rawc *)calloc(1, sizeof *c);
    fz_context *ctx = NULL;
    int i;
    if (!c) { vk_cannot(v, V8, "out of memory"); return; }
    c->v = v;
    c->syntax = VK_SYNTAX_NONE;
    c->dfirst = (int *)malloc(10000 * sizeof(int));
    c->kept_used = (unsigned char *)calloc((size_t)(vk_plan(v)->n_kept + 1), 1);
    ctx = mk_new_context(0, NULL);
    if (!c->dfirst || !c->kept_used || !ctx) { vk_cannot(v, V8, "out of memory"); goto done; }
    c->ctx = ctx;
    for (i = 0; i < 10000; i++) c->dfirst[i] = -1;
    if (build_forms(c) != 0 || index_forms(c) != 0) { vk_cannot(v, V8, "out of memory"); goto done; }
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
        c->syntax = VK_SYNTAX_FILE;
        scan_buf(c, img + last, (size_t)(s - img) + 6 - last, img, n, last, 0, 1, 0);
        c->syntax = VK_SYNTAX_NONE;
        {
            int num = obj_at(img, n, (size_t)(s - img)), plain = c->ndig > 0 ? vk_object_plain(v, num) : 0;     /* only the digit scans read it: with no digit target the role map of the document is not built for V8's sake (V8 on scenario B: 85 ms before, 76 to 80 after, within the noise) */
            const unsigned char *d = img + ds;
            size_t dn = de - ds;
            long os_n = 0, os_first = 0;
            int is_os = objstm_dict_at(img, n, (size_t)(s - img), &os_n, &os_first);
            c->syntax = -1;
            c->stream = num;
            if (dn >= 2 && (d[0] & 0x0F) == 8 && (((d[0] << 8) | d[1]) % 31) == 0) {
                size_t un = 0;
                fz_stream *rest = NULL;
                unsigned char *u = inflate_span(ctx, d, dn, &un, &rest);
                if (u) {
                    if (!is_os || !scan_objstm_parts(c, u, un, img, n, ds, 1, 0, text_like(u, un), os_n, os_first)) { c->pix_end = vk_object_pixels(v, num, 1); if (!rest && un < c->pix_end) c->pix_end = 0; scan_part(c, u, un, 0, img, n, ds, 0, plain); }
                    if (rest) scan_rest(c, ctx, rest, u, un, img, n, ds, 0, plain, un);          /* WP-4.G (RR-2): a stream longer than SCAN_WHOLE is read to its end */
                    fz_free(ctx, u);
                    c->pix_end = 0;
                }
                fz_drop_stream(ctx, rest);
            } else {
                scan_buf(c, d, dn, img, n, ds, 0, text_like(d, dn), plain);
            }
        }
        c->syntax = VK_SYNTAX_NONE;
        last = de;
        pos = de;
        if (!e) break;
    }
    c->syntax = VK_SYNTAX_FILE;
    if (last < n) scan_buf(c, img + last, n - last, img, n, last, 0, 1, 0);
    c->syntax = VK_SYNTAX_NONE;
    /* WP-4.6 (C146 / R2): MuPDF stream-decode pass for multi-filter chains, non-Flate filters (/ASCII85Decode, /ASCIIHexDecode, /LZWDecode, /RunLengthDecode, etc.) and /DecodeParms.
     * WP-4.G (RR-2): whatever its /Subtype. A stream that says it is an image but is filtered only by general-purpose filters is decoded and scanned like any other: the claim is the
     * writer's, and a reader that decodes the chain gets the bytes whether or not the stream is drawn (the re-review hid a copy in `/Subtype /Image` + [/ASCII85Decode /FlateDecode] under
     * a private catalogue key, and the default `share` passed it). Image streams in a lossy or bilevel codec (DCT, JPX, CCITT, JBIG2) are left: their decoded bytes are pixels. A stream
     * that cannot be decoded fails closed unless it claims to be an image (a damaged picture is not a reason to refuse a save); what it gave before the error is still scanned. */
    if (vk_session(v) && vk_session(v)->pdf) {
        mk_session *ms = vk_session(v);
        fz_context *sctx = ms->ctx;
        pdf_document *doc = ms->pdf;
        int num, xlen = pdf_xref_len(sctx, doc);
        for (num = 1; num < xlen; num++) {
            pdf_obj *o = NULL;
            fz_stream *stm = NULL;
            unsigned char *u = NULL;
            size_t ucap = 1u << 16, ulen = 0;
            int need = 0, is_img = 0, more = 0, failed = 0, plain = 0;
            fz_var(o); fz_var(stm); fz_var(u); fz_var(ulen); fz_var(need); fz_var(is_img); fz_var(more); fz_var(failed); fz_var(plain);
            if (!pdf_obj_num_is_stream(sctx, doc, num)) continue;
            fz_try(sctx) {
                pdf_obj *ty, *st, *flt, *dp;
                o = pdf_load_object(sctx, doc, num);
                if (!o || !pdf_is_dict(sctx, o)) break;
                ty = pdf_dict_get(sctx, o, PDF_NAME(Type));
                st = pdf_dict_get(sctx, o, PDF_NAME(Subtype));
                if (ty && pdf_name_eq(sctx, ty, PDF_NAME(XRef))) break;
                is_img = st && pdf_name_eq(sctx, st, PDF_NAME(Image));
                flt = pdf_dict_get(sctx, o, PDF_NAME(Filter));
                dp = pdf_dict_get(sctx, o, PDF_NAME(DecodeParms));
                if (is_img && !mk_chain_general(sctx, flt)) break;
                need = pdf_is_array(sctx, flt) || (pdf_is_name(sctx, flt) && !pdf_name_eq(sctx, flt, PDF_NAME(FlateDecode))) || dp != NULL;
                if (!need) break;
                plain = c->ndig > 0 ? vk_object_plain(v, num) : 0;                 /* only the digit scans read it: the role map of the document is built when a stream needs it */
                stm = pdf_open_stream_number(sctx, doc, num);
                u = (unsigned char *)fz_malloc(sctx, ucap);
                for (;;) {
                    size_t r;
                    if (ulen == ucap) {
                        if (ucap >= SCAN_WHOLE) { more = 1; break; }
                        ucap *= 2;
                        u = (unsigned char *)fz_realloc(sctx, u, ucap);
                    }
                    r = fz_read(sctx, stm, u + ulen, ucap - ulen);
                    if (r == 0) break;
                    ulen += r;
                }
                c->syntax = -1;
                c->stream = num;
                if (more && ulen > 0) {                                          /* longer than SCAN_WHOLE: scan what there is now, then the rest in pieces (WP-4.G, RR-2) */
                    long os_n = 0, os_first = 0;
                    pdf_obj *ty2 = pdf_dict_get(sctx, o, PDF_NAME(Type));
                    if (ty2 && pdf_name_eq(sctx, ty2, PDF_NAME(ObjStm))) { os_n = pdf_dict_get_int(sctx, o, PDF_NAME(N)); os_first = pdf_dict_get_int(sctx, o, PDF_NAME(First)); }
                    if (os_n <= 0 || !scan_objstm_parts(c, u, ulen, img, n, 0, 1, num, text_like(u, ulen), os_n, os_first)) { c->pix_end = is_img ? vk_object_pixels(v, num, 0) : 0; scan_part(c, u, ulen, 0, img, n, 0, num, plain); }
                    scan_rest(c, sctx, stm, u, ulen, img, n, 0, num, plain, ulen);
                    ulen = 0;
                }
            }
            fz_always(sctx) { fz_drop_stream(sctx, stm); pdf_drop_obj(sctx, o); }
            fz_catch(sctx) failed = 1;
            if (failed && need && !is_img) vk_cannot(v, V8, "a filtered stream could not be decoded for raw scanning");
            if (u && ulen > 0) {                                                  /* on a failure too: what was decoded before the error is searched */
                long os_n = 0, os_first = 0;
                fz_try(sctx) {                                                      /* an object stream behind a filter chain: its objects are told apart too (WP-4.F) */
                    pdf_obj *od = pdf_load_object(sctx, doc, num), *ty2 = od ? pdf_dict_get(sctx, od, PDF_NAME(Type)) : NULL;
                    if (ty2 && pdf_name_eq(sctx, ty2, PDF_NAME(ObjStm))) { os_n = pdf_dict_get_int(sctx, od, PDF_NAME(N)); os_first = pdf_dict_get_int(sctx, od, PDF_NAME(First)); }
                    pdf_drop_obj(sctx, od);
                }
                fz_catch(sctx) { os_n = 0; os_first = 0; }
                c->syntax = -1;
                c->stream = num;
                if (os_n <= 0 || !scan_objstm_parts(c, u, ulen, img, n, 0, 1, num, text_like(u, ulen), os_n, os_first)) { c->pix_end = is_img ? vk_object_pixels(v, num, 0) : 0; if (ulen < c->pix_end) c->pix_end = 0; scan_part(c, u, ulen, 0, img, n, 0, num, plain); }
            }
            c->syntax = VK_SYNTAX_NONE;
            c->pix_end = 0;
            fz_free(sctx, u);
        }
    }
done:
    if (ctx) fz_drop_context(ctx);
    for (i = 0; i < c->nf; i++) free(c->f[i].d);
    for (i = 0; i < c->ndig; i++) free(c->digs[i]);
    free(c->f); free(c->next); free(c->slot); free(c->dfirst); free(c->digs); free(c->dlen); free(c->dtarget); free(c->dnext); free(c->kept_used);
    free(c);
}
