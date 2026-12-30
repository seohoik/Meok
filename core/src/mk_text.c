/* mk_text.c: the per-page text index, the normalised stream and find (design 5.2, WP-1.3).
 *
 *   mk_text_page   extract one page with MuPDF (options of 5.2), turn lines into visual rows and columns, build the
 *                  normalised stream with its back-map to glyph quads; a second pass with ActualText ignored is kept
 *                  only when it differs.
 *   mk_norm_*      the normaliser (own tables, no ICU), also usable on plain strings (find needles, tests).
 *   mk_text_find   search over the stream across lines and widths; hits carry exact quads.
 *
 * No global state: every function works on its arguments (tables are const), so an index can be built on the document
 * thread while render threads run. mk_text_page() switches optional-content layers on for its duration and restores them. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_priv.h"
#include "mk_text.h"
#include "mk_ocr.h"

/* ====================================================================== UTF-8 */

uint32_t mk_utf8_next(const char **pp)
{
    const unsigned char *p = (const unsigned char *)*pp;
    uint32_t c = p[0];
    int n = 0, i;
    if (c == 0) return 0;
    if (c < 0x80) { *pp += 1; return c; }
    if (c >= 0xC2 && c <= 0xDF) { n = 1; c &= 0x1F; }
    else if (c >= 0xE0 && c <= 0xEF) { n = 2; c &= 0x0F; }
    else if (c >= 0xF0 && c <= 0xF4) { n = 3; c &= 0x07; }
    else { *pp += 1; return 0xFFFD; }
    for (i = 1; i <= n; i++) {
        if ((p[i] & 0xC0) != 0x80) { *pp += 1; return 0xFFFD; }
        c = (c << 6) | (p[i] & 0x3Fu);
    }
    if ((n == 2 && c < 0x800) || (n == 3 && (c < 0x10000 || c > 0x10FFFF)) || (c >= 0xD800 && c <= 0xDFFF)) { *pp += 1; return 0xFFFD; }
    *pp += n + 1;
    return c;
}

int mk_utf8_put(char *o, uint32_t c)
{
    if (c == MK_TOK_PAGE_END) return 0;
    if (c == MK_TOK_LB) c = '\n';
    else if (c == MK_TOK_GAP) c = '\t';
    else if (c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF)) c = 0xFFFD;
    if (c < 0x80) { o[0] = (char)c; return 1; }
    if (c < 0x800) { o[0] = (char)(0xC0 | (c >> 6)); o[1] = (char)(0x80 | (c & 0x3F)); return 2; }
    if (c < 0x10000) { o[0] = (char)(0xE0 | (c >> 12)); o[1] = (char)(0x80 | ((c >> 6) & 0x3F)); o[2] = (char)(0x80 | (c & 0x3F)); return 3; }
    o[0] = (char)(0xF0 | (c >> 18)); o[1] = (char)(0x80 | ((c >> 12) & 0x3F)); o[2] = (char)(0x80 | ((c >> 6) & 0x3F)); o[3] = (char)(0x80 | (c & 0x3F));
    return 4;
}

/* ====================================================================== tables */

/* Latin canonical compositions, base + combining mark, for U+00C0 to U+017F (generated once from Python unicodedata 16.0; sorted
 * by base then mark). Hangul is done arithmetically. A partial NFC: the design names Hangul only, this adds what NFD text from
 * macOS and some PDF producers contains in Latin names. */
typedef struct { uint16_t base, mark, comp; } lat_comp;
static const lat_comp k_lat[] = {
    {0x41,0x300,0xC0},{0x41,0x301,0xC1},{0x41,0x302,0xC2},{0x41,0x303,0xC3},{0x41,0x304,0x100},{0x41,0x306,0x102},{0x41,0x308,0xC4},{0x41,0x30A,0xC5},
    {0x41,0x328,0x104},{0x43,0x301,0x106},{0x43,0x302,0x108},{0x43,0x307,0x10A},{0x43,0x30C,0x10C},{0x43,0x327,0xC7},{0x44,0x30C,0x10E},{0x45,0x300,0xC8},
    {0x45,0x301,0xC9},{0x45,0x302,0xCA},{0x45,0x304,0x112},{0x45,0x306,0x114},{0x45,0x307,0x116},{0x45,0x308,0xCB},{0x45,0x30C,0x11A},{0x45,0x328,0x118},
    {0x47,0x302,0x11C},{0x47,0x306,0x11E},{0x47,0x307,0x120},{0x47,0x327,0x122},{0x48,0x302,0x124},{0x49,0x300,0xCC},{0x49,0x301,0xCD},{0x49,0x302,0xCE},
    {0x49,0x303,0x128},{0x49,0x304,0x12A},{0x49,0x306,0x12C},{0x49,0x307,0x130},{0x49,0x308,0xCF},{0x49,0x328,0x12E},{0x4A,0x302,0x134},{0x4B,0x327,0x136},
    {0x4C,0x301,0x139},{0x4C,0x30C,0x13D},{0x4C,0x327,0x13B},{0x4E,0x301,0x143},{0x4E,0x303,0xD1},{0x4E,0x30C,0x147},{0x4E,0x327,0x145},{0x4F,0x300,0xD2},
    {0x4F,0x301,0xD3},{0x4F,0x302,0xD4},{0x4F,0x303,0xD5},{0x4F,0x304,0x14C},{0x4F,0x306,0x14E},{0x4F,0x308,0xD6},{0x4F,0x30B,0x150},{0x52,0x301,0x154},
    {0x52,0x30C,0x158},{0x52,0x327,0x156},{0x53,0x301,0x15A},{0x53,0x302,0x15C},{0x53,0x30C,0x160},{0x53,0x327,0x15E},{0x54,0x30C,0x164},{0x54,0x327,0x162},
    {0x55,0x300,0xD9},{0x55,0x301,0xDA},{0x55,0x302,0xDB},{0x55,0x303,0x168},{0x55,0x304,0x16A},{0x55,0x306,0x16C},{0x55,0x308,0xDC},{0x55,0x30A,0x16E},
    {0x55,0x30B,0x170},{0x55,0x328,0x172},{0x57,0x302,0x174},{0x59,0x301,0xDD},{0x59,0x302,0x176},{0x59,0x308,0x178},{0x5A,0x301,0x179},{0x5A,0x307,0x17B},
    {0x5A,0x30C,0x17D},{0x61,0x300,0xE0},{0x61,0x301,0xE1},{0x61,0x302,0xE2},{0x61,0x303,0xE3},{0x61,0x304,0x101},{0x61,0x306,0x103},{0x61,0x308,0xE4},
    {0x61,0x30A,0xE5},{0x61,0x328,0x105},{0x63,0x301,0x107},{0x63,0x302,0x109},{0x63,0x307,0x10B},{0x63,0x30C,0x10D},{0x63,0x327,0xE7},{0x64,0x30C,0x10F},
    {0x65,0x300,0xE8},{0x65,0x301,0xE9},{0x65,0x302,0xEA},{0x65,0x304,0x113},{0x65,0x306,0x115},{0x65,0x307,0x117},{0x65,0x308,0xEB},{0x65,0x30C,0x11B},
    {0x65,0x328,0x119},{0x67,0x302,0x11D},{0x67,0x306,0x11F},{0x67,0x307,0x121},{0x67,0x327,0x123},{0x68,0x302,0x125},{0x69,0x300,0xEC},{0x69,0x301,0xED},
    {0x69,0x302,0xEE},{0x69,0x303,0x129},{0x69,0x304,0x12B},{0x69,0x306,0x12D},{0x69,0x308,0xEF},{0x69,0x328,0x12F},{0x6A,0x302,0x135},{0x6B,0x327,0x137},
    {0x6C,0x301,0x13A},{0x6C,0x30C,0x13E},{0x6C,0x327,0x13C},{0x6E,0x301,0x144},{0x6E,0x303,0xF1},{0x6E,0x30C,0x148},{0x6E,0x327,0x146},{0x6F,0x300,0xF2},
    {0x6F,0x301,0xF3},{0x6F,0x302,0xF4},{0x6F,0x303,0xF5},{0x6F,0x304,0x14D},{0x6F,0x306,0x14F},{0x6F,0x308,0xF6},{0x6F,0x30B,0x151},{0x72,0x301,0x155},
    {0x72,0x30C,0x159},{0x72,0x327,0x157},{0x73,0x301,0x15B},{0x73,0x302,0x15D},{0x73,0x30C,0x161},{0x73,0x327,0x15F},{0x74,0x30C,0x165},{0x74,0x327,0x163},
    {0x75,0x300,0xF9},{0x75,0x301,0xFA},{0x75,0x302,0xFB},{0x75,0x303,0x169},{0x75,0x304,0x16B},{0x75,0x306,0x16D},{0x75,0x308,0xFC},{0x75,0x30A,0x16F},
    {0x75,0x30B,0x171},{0x75,0x328,0x173},{0x77,0x302,0x175},{0x79,0x301,0xFD},{0x79,0x302,0x177},{0x79,0x308,0xFF},{0x7A,0x301,0x17A},{0x7A,0x307,0x17C},
    {0x7A,0x30C,0x17E},
};

static uint32_t compose2(uint32_t a, uint32_t b)
{
    size_t lo = 0, hi = sizeof k_lat / sizeof k_lat[0];
    if (a >= 0x1100 && a <= 0x1112 && b >= 0x1161 && b <= 0x1175) return 0xAC00 + ((a - 0x1100) * 21 + (b - 0x1161)) * 28;       /* L + V */
    if (a >= 0xAC00 && a <= 0xD7A3 && (a - 0xAC00) % 28 == 0 && b >= 0x11A8 && b <= 0x11C2) return a + (b - 0x11A7);               /* LV + T */
    if (b < 0x300 || b > 0x36F || a > 0x7A) return 0;
    while (lo < hi) {                                          /* binary search on (base, mark) */
        size_t mid = (lo + hi) / 2;
        uint32_t kb = k_lat[mid].base, km = k_lat[mid].mark;
        if (kb == a && km == b) return k_lat[mid].comp;
        if (kb < a || (kb == a && km < b)) lo = mid + 1; else hi = mid;
    }
    return 0;
}

uint32_t mk_text_lower(uint32_t c)
{
    if (c >= 'A' && c <= 'Z') return c + 32;
    if (c < 0xC0) return c;
    if (c <= 0xDE) return c == 0xD7 ? c : c + 32;
    if ((c >= 0x100 && c <= 0x137) || (c >= 0x14A && c <= 0x177)) return (c & 1) ? c : c + 1;
    if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E)) return (c & 1) ? c + 1 : c;
    if (c == 0x178) return 0xFF;
    return c;
}

static int is_space_cp(uint32_t c)
{
    return c == ' ' || (c >= 9 && c <= 13) || c == 0x85 || c == 0xA0 || (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 ||
           c == 0x202F || c == 0x205F || c == 0x3000;
}

static int is_removed_cp(uint32_t c) { return c == 0xAD || c == 0x200B || c == 0x200C || c == 0x200D || c == 0xFEFF; }

/* Width folding, Unicode Nd / mathematical decimal digits (WP-4.7, R7), dashes, dots, spaces (design 5.2 table). */
static uint32_t fold_cp(uint32_t c)
{
    static const uint32_t nd_starts[] = {
        0x0660, 0x06F0, 0x07C0, 0x0966, 0x09E6, 0x0A66, 0x0AE6, 0x0B66, 0x0BE6, 0x0C66, 0x0CE6, 0x0D66,
        0x0DE6, 0x0E50, 0x0ED0, 0x0F20, 0x1040, 0x1090, 0x17E0, 0x1810, 0x1946, 0x19D0, 0x1A80, 0x1A90,
        0x1B50, 0x1BB0, 0x1C40, 0x1C50, 0xA620, 0xA8D0, 0xA900, 0xA9D0, 0xA9F0, 0xAA50, 0xABF0, 0x104A0
    };
    size_t i;
    if (c >= 0xFF01 && c <= 0xFF5E) c = c - 0xFF01 + 0x21;
    if (c >= 0x1D7CE && c <= 0x1D7FF) return (uint32_t)('0' + ((c - 0x1D7CE) % 10));
    if (c >= 0x0660) {
        for (i = 0; i < sizeof nd_starts / sizeof *nd_starts; i++)
            if (c >= nd_starts[i] && c <= nd_starts[i] + 9) return (uint32_t)('0' + (c - nd_starts[i]));
    }
    if (is_space_cp(c)) return ' ';
    if ((c >= 0x2010 && c <= 0x2015) || c == 0x2212 || c == 0xFE58 || c == 0xFE63 || c == 0x30FC) return '-';
    if (c == 0xB7 || c == 0x2024 || c == 0x2027 || c == 0x30FB) return '.';
    return c;
}

/* 1.1: what a mark is between two digits that is something else, or left as it is, anywhere else; 0: no such mark. Many programs write a soft hyphen where the page shows a hyphen; the vowel ㅡ and
 * the box line ─ are typed for one. The vowel ㆍ, the operators ∙ and ⋅ and the bullet • stand for a middle dot. */
static uint32_t joint_of(uint32_t c) { return c == 0xAD || c == 0x3161 || c == 0x2500 ? '-' : c == 0x318D || c == 0x2219 || c == 0x22C5 || c == 0x2022 ? '.' : 0; }

static int is_pua(uint32_t c) { return (c >= 0xE000 && c <= 0xF8FF) || (c >= 0xF0000 && c <= 0xFFFFD) || (c >= 0x100000 && c <= 0x10FFFD); }

/* ====================================================================== the normaliser */

void mk_norm_init(mk_norm *m) { memset(m, 0, sizeof *m); }

void mk_norm_free(mk_norm *m)
{
    free(m->cp); free(m->lc); free(m->src); free(m->len);
    memset(m, 0, sizeof *m);
}

static int norm_grow(mk_norm *m)
{
    int nc = m->cap ? m->cap * 2 : 256;
    uint32_t *a = (uint32_t *)realloc(m->cp, (size_t)nc * sizeof *a);
    uint32_t *b;
    int32_t *c, *d;
    if (a) m->cp = a;
    b = a ? (uint32_t *)realloc(m->lc, (size_t)nc * sizeof *b) : NULL;
    if (b) m->lc = b;
    c = b ? (int32_t *)realloc(m->src, (size_t)nc * sizeof *c) : NULL;
    if (c) m->src = c;
    d = c ? (int32_t *)realloc(m->len, (size_t)nc * sizeof *d) : NULL;
    if (d) m->len = d;
    if (!d) { m->oom = 1; return 0; }
    m->cap = nc;
    return 1;
}

static void norm_append(mk_norm *m, uint32_t cp, int src, int len)
{
    if (m->oom || (m->n == m->cap && !norm_grow(m))) { m->oom = 1; return; }
    m->cp[m->n] = cp;
    m->lc[m->n] = MK_IS_TOKEN(cp) ? cp : mk_text_lower(cp);
    m->src[m->n] = src;
    m->len[m->n] = len;
    m->n++;
}

/* The digit after a mark of joint_of() has come: the mark becomes the sign it stands for. A soft hyphen has no entry yet. */
static void norm_join(mk_norm *m)
{
    int i;
    if (m->join_new) {
        norm_append(m, m->join, m->join_src, m->join_src >= 0 ? 1 : 0);
        if (m->oom) return;
        for (i = m->n - 1; i > m->join_at; i--) { m->cp[i] = m->cp[i - 1]; m->lc[i] = m->lc[i - 1]; m->src[i] = m->src[i - 1]; m->len[i] = m->len[i - 1]; }
        m->src[i] = m->join_src; m->len[i] = m->join_src >= 0 ? 1 : 0;
    }
    m->cp[m->join_at] = m->lc[m->join_at] = m->join;
}

void mk_norm_put(mk_norm *m, uint32_t cp, int src)
{
    int last = m->n - 1;
    uint32_t c, j = joint_of(cp);
    if (j) {
        int d = last > 0 && m->cp[last] == ' ' && j == '-' ? last - 1 : last;               /* a dot with a space beside it is a bullet, or stands in a list */
        m->join = d >= 0 && m->cp[d] >= '0' && m->cp[d] <= '9' ? j : 0;
        m->join_at = m->n; m->join_src = src; m->join_new = is_removed_cp(cp);
    }
    if (is_removed_cp(cp)) return;
    c = fold_cp(cp);
    if (m->join && !j && !(c == ' ' && m->join == '-')) {
        if (c >= '0' && c <= '9') norm_join(m);
        m->join = 0;
        last = m->n - 1;
    }
    if (c == ' ') {
        if (last < 0 || MK_IS_TOKEN(m->cp[last])) return;              /* no space at the start of the stream or after LB or GAP */
        if (m->cp[last] == ' ') {                                       /* a run of spaces is one space */
            if (src >= 0) {
                if (m->src[last] < 0) { m->src[last] = src; m->len[last] = 1; }
                else m->len[last] = src + 1 - m->src[last];
            }
            return;
        }
        norm_append(m, ' ', src, src >= 0 ? 1 : 0);
        return;
    }
    if (last >= 0 && src >= 0 && m->src[last] >= 0 && !MK_IS_TOKEN(m->cp[last]) && m->cp[last] != ' ') {
        uint32_t k = compose2(m->cp[last], c);                          /* jamo L V T to a syllable, base + accent to one letter */
        if (k) {
            m->cp[last] = k;
            m->lc[last] = mk_text_lower(k);
            m->len[last] = src + 1 - m->src[last];
            return;
        }
    }
    norm_append(m, c, src, src >= 0 ? 1 : 0);
}

void mk_norm_token(mk_norm *m, uint32_t tok)
{
    if (m->n > 0 && m->cp[m->n - 1] == ' ') m->n--;                    /* trailing space before a token is not text */
    if (tok != MK_TOK_LB || m->join != '-') m->join = 0;                /* a number may go on after a hyphen in the next line, not in the next cell */
    else if (m->join_at > m->n) m->join_at = m->n;
    if (tok != MK_TOK_PAGE_END && (m->n == 0 || m->cp[m->n - 1] == tok)) return;
    norm_append(m, tok, -1, 0);
}

int mk_norm_utf8(mk_norm *m, const char *s)
{
    int i = 0;
    uint32_t c;
    while ((c = mk_utf8_next(&s)) != 0) mk_norm_put(m, c, i++);
    return m->oom ? -1 : 0;
}

/* ====================================================================== small buffers and helpers */

typedef struct { char *p; size_t n, cap; int oom; } sbuf;

static void sb_put(sbuf *b, const char *s, size_t n)
{
    if (b->oom) return;
    if (b->n + n + 1 > b->cap) {
        size_t nc = b->cap ? b->cap * 2 : 128;
        char *np;
        while (nc < b->n + n + 1) nc *= 2;
        np = (char *)realloc(b->p, nc);
        if (!np) { b->oom = 1; return; }
        b->p = np; b->cap = nc;
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = '\0';
}

static void sb_cp(sbuf *b, uint32_t cp)
{
    char t[4];
    int k = mk_utf8_put(t, cp);
    if (k) sb_put(b, t, (size_t)k);
}

static char *sb_take(sbuf *b)
{
    if (b->oom) { free(b->p); return NULL; }
    if (!b->p) { b->p = (char *)malloc(1); if (b->p) b->p[0] = '\0'; }
    return b->p;
}

static float fmaxf3(float a, float b) { return a > b ? a : b; }
static float fminf3(float a, float b) { return a < b ? a : b; }

/* ====================================================================== extraction into a raw page */

typedef struct { int first, n; float ux, uy, a0, a1, b0, b1; int col, wmode, bucket; } seg_t;

typedef struct {
    mk_char *ch; int n; int cap;
    seg_t *seg; int nseg, segcap;
    char **fonts; void **fontp; int nfonts;
    float x0, y0, w, h, image_cover, image_ppi;
    uint64_t pics[64];
    int drawn;
    int oom;
} raw_t;

static void raw_free(raw_t *r)
{
    int i;
    free(r->ch); free(r->seg); free(r->fontp);
    for (i = 0; i < r->nfonts; i++) free(r->fonts[i]);
    free(r->fonts);
    memset(r, 0, sizeof *r);
}

/* Design 5.2 names FZ_STEXT_USE_CID_FOR_UNKNOWN_UNICODE | FZ_STEXT_COLLECT_STYLES. COLLECT_STYLES makes MuPDF compare every new glyph with every
 * glyph already on the page (its overstrike detection), which cost 6.7 ms a page on perf500 against 0.7 ms without (release, this PC) and
 * would eat B12's whole 3 ms a page. It is left out; raw_dedupe() below does the overstrike detection in linear time. Its other products
 * (underline and strike-out flags) are not used by anything in the design. Bold still comes from the font's own flag. */
#define STEXT_FLAGS_PASS (FZ_STEXT_USE_CID_FOR_UNKNOWN_UNICODE)
enum { SPARSE_CHARS = 20 };                                     /* a page with fewer visible characters than this holds hardly any text (a page number, a stamp) */

static int raw_font(raw_t *r, fz_context *ctx, fz_font *f)
{
    int i;
    char *nm;
    const char *src;
    for (i = r->nfonts - 1; i >= 0 && i > r->nfonts - 64; i--) if (r->fontp[i] == (void *)f) return i;
    for (i = 0; i < r->nfonts; i++) if (r->fontp[i] == (void *)f) return i;
    if (r->nfonts >= 65535) return 65535;
    if ((r->nfonts & 15) == 0) {
        char **nf = (char **)realloc(r->fonts, (size_t)(r->nfonts + 16) * sizeof *nf);
        void **np;
        if (nf) r->fonts = nf;
        np = nf ? (void **)realloc(r->fontp, (size_t)(r->nfonts + 16) * sizeof *np) : NULL;
        if (np) r->fontp = np;
        if (!np) { r->oom = 1; return 0; }
    }
    src = f ? fz_font_name(ctx, f) : "";
    nm = (char *)malloc(strlen(src) + 1);
    if (!nm) { r->oom = 1; return 0; }
    strcpy(nm, src);
    r->fonts[r->nfonts] = nm;
    r->fontp[r->nfonts] = (void *)f;
    return r->nfonts++;
}

static mk_char *raw_add(raw_t *r)
{
    if (r->n == r->cap) {
        int nc = r->cap ? r->cap * 2 : 512;
        mk_char *a = (mk_char *)realloc(r->ch, (size_t)nc * sizeof *a);
        if (!a) { r->oom = 1; return NULL; }
        r->ch = a; r->cap = nc;
    }
    return &r->ch[r->n++];
}

static void seg_extent(const raw_t *r, seg_t *g)
{
    int i, k;
    g->a0 = g->b0 = 1e30f; g->a1 = g->b1 = -1e30f;
    for (i = g->first; i < g->first + g->n; i++) {
        const float *q = &r->ch[i].quad.ulx;
        for (k = 0; k < 8; k += 2) {
            float a = q[k] * g->ux + q[k + 1] * g->uy, b = -q[k] * g->uy + q[k + 1] * g->ux;
            g->a0 = fminf3(g->a0, a); g->a1 = fmaxf3(g->a1, a); g->b0 = fminf3(g->b0, b); g->b1 = fmaxf3(g->b1, b);
        }
    }
}

static int is_zero_width_quad(const mk_quad *q)
{
    float dx = q->urx - q->ulx, dy = q->ury - q->uly;
    float dx2 = q->lrx - q->llx, dy2 = q->lry - q->lly;
    return (dx * dx + dy * dy) < 1e-4f && (dx2 * dx2 + dy2 * dy2) < 1e-4f;
}

/* WP-4.7 (C149 / R6): MuPDF's flush_actualtext() emits trailing runes beyond the drawn glyph count with adv=0 (zero-width quads at the pen position outside the glyphs).
 * Assign each zero-width run the union quad of its immediately preceding real non-space glyph cluster on the same segment so redaction marks cover the drawn glyphs. */
static void fix_actualtext_quads(raw_t *r, const seg_t *g)
{
    int i = g->first, end = g->first + g->n;
    while (i < end) {
        int k0, k1, p0, p1, k;
        float amin = 1e30f, amax = -1e30f, bmin = 1e30f, bmax = -1e30f;
        float ux = g->ux, uy = g->uy, vx = -g->uy, vy = g->ux;
        mk_quad uq;
        if (!is_zero_width_quad(&r->ch[i].quad)) { i++; continue; }
        k0 = i;
        while (i < end && is_zero_width_quad(&r->ch[i].quad)) i++;
        k1 = i;
        p1 = k0;
        while (p1 > g->first && is_zero_width_quad(&r->ch[p1 - 1].quad)) p1--;
        p0 = p1;
        while (p0 > g->first && !is_zero_width_quad(&r->ch[p0 - 1].quad) && !is_space_cp(r->ch[p0 - 1].cp)) p0--;
        if (p0 == p1) continue;
        for (k = p0; k < p1; k++) {
            const float *q = &r->ch[k].quad.ulx;
            int m;
            for (m = 0; m < 8; m += 2) {
                float a = q[m] * ux + q[m + 1] * uy, b = q[m] * vx + q[m + 1] * vy;
                amin = fminf3(amin, a); amax = fmaxf3(amax, a); bmin = fminf3(bmin, b); bmax = fmaxf3(bmax, b);
            }
        }
        uq.ulx = amin * ux + bmin * vx; uq.uly = amin * uy + bmin * vy;
        uq.urx = amax * ux + bmin * vx; uq.ury = amax * uy + bmin * vy;
        uq.llx = amin * ux + bmax * vx; uq.lly = amin * uy + bmax * vy;
        uq.lrx = amax * ux + bmax * vx; uq.lry = amax * uy + bmax * vy;
        for (k = k0; k < k1; k++) r->ch[k].quad = uq;
    }
}

/* WP-4.G (RR-3): Arabic-Indic (U+0660..0669) and Extended Arabic-Indic (U+06F0..06F9) digits. */
static int is_an_digit(uint32_t c) { return (c >= 0x0660u && c <= 0x0669u) || (c >= 0x06F0u && c <= 0x06F9u); }

/* WP-4.G (RR-3): MuPDF treats those digits as right-to-left characters. When a line shows them left to right (a number drawn by glyph, as every producer draws
 * one) its bidi pass takes them for a visual-order run and returns the run reversed (950101 comes back as 101059). A number is read in the order the person sees it,
 * so a run of two or more such digits, in one line, whose glyphs stand right to left along the line (the first one to the right of the last one) is put back in
 * left-to-right order. The test is geometric and nothing else: where the digits really are drawn right to left the person reads them right to left too, and
 * they stay as they are only if that is the order on the page. A line that runs the other way (a 180-degree rotation) is measured along its own direction. */
static void fix_reversed_digit_runs(raw_t *r, const seg_t *g)
{
    int i = g->first, end = g->first + g->n;
    float ux = g->ux, uy = g->uy;
    if (g->wmode != 0) return;
    if (ux < 0.0f || (ux == 0.0f && uy < 0.0f)) { ux = -ux; uy = -uy; }      /* the reading direction that points right (or down for a vertical line) */
    while (i < end) {
        int j = i;
        if (!is_an_digit(r->ch[i].cp)) { i++; continue; }
        while (j + 1 < end && is_an_digit(r->ch[j + 1].cp)) j++;
        if (j > i) {
            float a = r->ch[i].origin_x * ux + r->ch[i].origin_y * uy, b = r->ch[j].origin_x * ux + r->ch[j].origin_y * uy;
            if (a > b + 0.05f) {
                int lo = i, hi = j;
                while (lo < hi) { mk_char tmp = r->ch[lo]; r->ch[lo] = r->ch[hi]; r->ch[hi] = tmp; lo++; hi--; }
            }
        }
        i = j + 1;
    }
}

/* Copies what the index needs out of the MuPDF page; throws nothing (plain C after the extraction). */
static void raw_collect(fz_context *ctx, fz_stext_page *st, raw_t *r)
{
    fz_stext_block *b;
    unsigned char grid[64 * 64];
    int gi, gj, marked = 0, lineno = 0;
    float largest = 0;
    memset(grid, 0, sizeof grid);
    for (b = st->first_block; b && !r->oom; b = b->next) {
        fz_stext_line *ln;
        if (b->type == FZ_STEXT_BLOCK_IMAGE && r->w > 0 && r->h > 0) {
            int i0 = (int)floorf((b->bbox.x0 - r->x0) / r->w * 64.0f), i1 = (int)ceilf((b->bbox.x1 - r->x0) / r->w * 64.0f);
            int j0 = (int)floorf((b->bbox.y0 - r->y0) / r->h * 64.0f), j1 = (int)ceilf((b->bbox.y1 - r->y0) / r->h * 64.0f);
            if (i0 < 0) i0 = 0;
            if (j0 < 0) j0 = 0;
            if (i1 > 64) i1 = 64;
            if (j1 > 64) j1 = 64;
            for (gj = j0; gj < j1; gj++) for (gi = i0; gi < i1; gi++) grid[gj * 64 + gi] = 1;
            if (b->u.i.image) {
                fz_matrix m = b->u.i.transform;
                float area = fabsf(m.a * m.d - m.b * m.c), part = area / (r->w * r->h), ppi = area > 0 ? 72.0f * sqrtf((float)b->u.i.image->w * (float)b->u.i.image->h / area) : 0;
                if (part >= 0.1f ? largest < 0.1f || ppi > r->image_ppi : part > largest) r->image_ppi = ppi;
                if (part > largest) largest = part;
            }
            continue;
        }
        if (b->type != FZ_STEXT_BLOCK_TEXT) continue;
        for (ln = b->u.t.first_line; ln && !r->oom; ln = ln->next, lineno++) {
            fz_stext_char *c;
            seg_t *g;
            float dl = sqrtf(ln->dir.x * ln->dir.x + ln->dir.y * ln->dir.y);
            if (r->nseg == r->segcap) {
                int nc = r->segcap ? r->segcap * 2 : 64;
                seg_t *ns = (seg_t *)realloc(r->seg, (size_t)nc * sizeof *ns);
                if (!ns) { r->oom = 1; break; }
                r->seg = ns; r->segcap = nc;
            }
            g = &r->seg[r->nseg];
            memset(g, 0, sizeof *g);
            g->first = r->n;
            g->ux = dl > 0.5f ? ln->dir.x / dl : 1.0f;
            g->uy = dl > 0.5f ? ln->dir.y / dl : 0.0f;
            g->wmode = ln->wmode;
            for (c = ln->first_char; c; c = c->next) {
                mk_char *o = raw_add(r);
                unsigned f = 0;
                if (!o) break;
                o->quad.ulx = c->quad.ul.x; o->quad.uly = c->quad.ul.y; o->quad.urx = c->quad.ur.x; o->quad.ury = c->quad.ur.y;
                o->quad.llx = c->quad.ll.x; o->quad.lly = c->quad.ll.y; o->quad.lrx = c->quad.lr.x; o->quad.lry = c->quad.lr.y;
                o->origin_x = c->origin.x; o->origin_y = c->origin.y; o->size = c->size; o->argb = c->argb;
                if (c->flags & FZ_STEXT_BOLD) f |= MK_CH_BOLD;
                if (c->flags & FZ_STEXT_SYNTHETIC) f |= MK_CH_SYNTHETIC;
                if (is_zero_width_quad(&o->quad)) f |= MK_CH_ACTUAL_ZERO;                          /* WP-4.7 (R6): never dedupe flush_actualtext() trailing runes sharing pen origin */
                if (!(c->flags & (FZ_STEXT_FILLED | FZ_STEXT_STROKED))) f |= MK_CH_INVISIBLE;      /* Tr 3 (OCR layers) and hidden text */
                if (c->flags & FZ_STEXT_UNICODE_IS_CID) { f |= MK_CH_UNMAPPED; o->cp = MK_CP_UNMAPPED; }
                else {
                    o->cp = (uint32_t)c->c;
                    if (c->c == 0xFFFD || is_pua((uint32_t)c->c)) f |= MK_CH_UNMAPPED;
                }
                o->flags = (uint16_t)f;
                o->font_id = (uint16_t)raw_font(r, ctx, c->font);
                o->line = lineno;
                o->row = -1;
            }
            g->n = r->n - g->first;
            if (g->n > 0) { fix_reversed_digit_runs(r, g); fix_actualtext_quads(r, g); seg_extent(r, g); r->nseg++; }
        }
    }
    memset(r->pics, 0, sizeof r->pics);
    for (gi = 0; gi < 64 * 64; gi++) if (grid[gi]) { marked++; r->pics[gi / 64] |= 1ull << (gi % 64); }
    r->image_cover = (float)marked / (64.0f * 64.0f);
}


/* Overstrike ("fake bold": the same glyph drawn again within 0.1 em, in the same font) keeps one glyph, marked bold, as MuPDF's own
 * detection does. Linear: glyphs are chained by (code point, font, line bucket of height 0.25 em) and compared with their chain in
 * the bucket and its two neighbours. Blank and synthetic glyphs are left alone. */
static void raw_dedupe(raw_t *r)
{
    int n = r->n, nh = 1, i, ndead = 0, w, s;
    int *head, *next;
    unsigned char *dead;
    if (n < 2) return;
    while (nh < 2 * n) nh <<= 1;
    head = (int *)malloc((size_t)nh * sizeof *head);
    next = (int *)malloc((size_t)n * sizeof *next);
    dead = (unsigned char *)calloc((size_t)n, 1);
    if (!head || !next || !dead) { free(head); free(next); free(dead); return; }          /* a missed duplicate is not an error */
    memset(head, 0xFF, (size_t)nh * sizeof *head);
    for (i = 0; i < n; i++) {
        mk_char *c = &r->ch[i];
        long yb;
        int d, found = 0;
        if (c->size <= 0 || (c->flags & (MK_CH_SYNTHETIC | MK_CH_ACTUAL_ZERO)) || is_space_cp(c->cp)) continue;
        yb = (long)floorf(c->origin_y / (0.25f * c->size));
        for (d = -1; d <= 1 && !found; d++) {
            unsigned h = ((unsigned)c->cp * 2654435761u) ^ ((unsigned)c->font_id * 40503u) ^ (unsigned)((yb + d) * 97531);
            int j;
            for (j = head[h & (unsigned)(nh - 1)]; j >= 0; j = next[j]) {
                const mk_char *o = &r->ch[j];
                if (o->cp == c->cp && o->font_id == c->font_id && fabsf(o->origin_x - c->origin_x) < 0.1f * c->size && fabsf(o->origin_y - c->origin_y) < 0.1f * c->size) {
                    r->ch[j].flags |= MK_CH_BOLD;
                    found = 1;
                    break;
                }
            }
        }
        if (found) { dead[i] = 1; ndead++; continue; }
        { unsigned h = ((unsigned)c->cp * 2654435761u) ^ ((unsigned)c->font_id * 40503u) ^ (unsigned)(yb * 97531); next[i] = head[h & (unsigned)(nh - 1)]; head[h & (unsigned)(nh - 1)] = i; }
    }
    if (ndead) {                                                        /* compact the glyphs and the segments that point into them */
        int o = 0;
        for (s = 0, w = 0; s < r->nseg; s++) {
            seg_t g = r->seg[s];
            int first = o;
            for (i = g.first; i < g.first + g.n; i++) if (!dead[i]) r->ch[o++] = r->ch[i];
            g.first = first; g.n = o - first;
            if (g.n > 0) r->seg[w++] = g;
        }
        r->nseg = w;
        r->n = o;
    }
    free(head); free(next); free(dead);
}

/* WP-4.7 (C147 / R4): filter device used when !(flags & MK_TEXT_DISPLAYED) to record ALL page text (ignoring empty/narrow clips and off-MediaBox culling; run with usage=NULL
 * so hidden /OCMD and /OCG layers are also interpreted). Text inside an empty clip or outside the page box is forwarded via fz_ignore_text so raw_collect flags it MK_CH_INVISIBLE. */
typedef struct {
    fz_device super;
    fz_device *inner;
    fz_rect page_box;
    unsigned char empty_clip[64];
    int cdepth, nempty;
} unclip_dev;

static int unclip_text_hidden(fz_context *ctx, unclip_dev *u, const fz_text *text, fz_matrix ctm)
{
    fz_rect tb;
    if (u->nempty > 0) return 1;
    tb = fz_bound_text(ctx, text, NULL, ctm);
    if (fz_is_empty_rect(tb)) return 0;
    return !fz_is_valid_rect(fz_intersect_rect(tb, u->page_box));
}

static void uc_fill_text(fz_context *ctx, fz_device *d, const fz_text *t, fz_matrix m, fz_colorspace *cs, const float *col, float a, fz_color_params cp)
{
    unclip_dev *u = (unclip_dev *)d;
    if (unclip_text_hidden(ctx, u, t, m)) fz_ignore_text(ctx, u->inner, t, m);
    else fz_fill_text(ctx, u->inner, t, m, cs, col, a, cp);
}
static void uc_stroke_text(fz_context *ctx, fz_device *d, const fz_text *t, const fz_stroke_state *s, fz_matrix m, fz_colorspace *cs, const float *col, float a, fz_color_params cp)
{
    unclip_dev *u = (unclip_dev *)d;
    if (unclip_text_hidden(ctx, u, t, m)) fz_ignore_text(ctx, u->inner, t, m);
    else fz_stroke_text(ctx, u->inner, t, s, m, cs, col, a, cp);
}
static void uc_clip_text(fz_context *ctx, fz_device *d, const fz_text *t, fz_matrix m, fz_rect sc)
{
    unclip_dev *u = (unclip_dev *)d;
    (void)sc;
    if (u->cdepth < 64) u->empty_clip[u->cdepth] = 0;
    u->cdepth++;
    fz_ignore_text(ctx, u->inner, t, m);
}
static void uc_clip_stroke_text(fz_context *ctx, fz_device *d, const fz_text *t, const fz_stroke_state *s, fz_matrix m, fz_rect sc)
{
    unclip_dev *u = (unclip_dev *)d;
    (void)s; (void)sc;
    if (u->cdepth < 64) u->empty_clip[u->cdepth] = 0;
    u->cdepth++;
    fz_ignore_text(ctx, u->inner, t, m);
}
static void uc_ignore_text(fz_context *ctx, fz_device *d, const fz_text *t, fz_matrix m) { fz_ignore_text(ctx, ((unclip_dev *)d)->inner, t, m); }
static void uc_clip_path(fz_context *ctx, fz_device *d, const fz_path *p, int eo, fz_matrix m, fz_rect sc)
{
    unclip_dev *u = (unclip_dev *)d;
    fz_rect b = fz_bound_path(ctx, p, NULL, m);
    int emp = (b.x1 - b.x0 < 0.25f) || (b.y1 - b.y0 < 0.25f);
    (void)eo; (void)sc;
    if (u->cdepth < 64) u->empty_clip[u->cdepth] = (unsigned char)emp;
    u->cdepth++;
    if (emp) u->nempty++;
}
static void uc_clip_stroke_path(fz_context *ctx, fz_device *d, const fz_path *p, const fz_stroke_state *s, fz_matrix m, fz_rect sc)
{
    unclip_dev *u = (unclip_dev *)d;
    (void)ctx; (void)p; (void)s; (void)m; (void)sc;
    if (u->cdepth < 64) u->empty_clip[u->cdepth] = 0;
    u->cdepth++;
}
static void uc_clip_image_mask(fz_context *ctx, fz_device *d, fz_image *img, fz_matrix m, fz_rect sc)
{
    unclip_dev *u = (unclip_dev *)d;
    (void)ctx; (void)img; (void)m; (void)sc;
    if (u->cdepth < 64) u->empty_clip[u->cdepth] = 0;
    u->cdepth++;
}
static void uc_pop_clip(fz_context *ctx, fz_device *d)
{
    unclip_dev *u = (unclip_dev *)d;
    (void)ctx;
    if (u->cdepth > 0) {
        u->cdepth--;
        if (u->cdepth < 64 && u->empty_clip[u->cdepth] && u->nempty > 0) u->nempty--;
    }
}
static void uc_fill_image(fz_context *ctx, fz_device *d, fz_image *img, fz_matrix m, float a, fz_color_params cp)
{
    unclip_dev *u = (unclip_dev *)d;
    if (u->nempty == 0) fz_fill_image(ctx, u->inner, img, m, a, cp);
}
static void uc_fill_image_mask(fz_context *ctx, fz_device *d, fz_image *img, fz_matrix m, fz_colorspace *cs, const float *col, float a, fz_color_params cp)
{
    unclip_dev *u = (unclip_dev *)d;
    if (u->nempty == 0) fz_fill_image_mask(ctx, u->inner, img, m, cs, col, a, cp);
}
static void uc_begin_metatext(fz_context *ctx, fz_device *d, fz_metatext mt, const char *tx) { fz_begin_metatext(ctx, ((unclip_dev *)d)->inner, mt, tx); }
static void uc_end_metatext(fz_context *ctx, fz_device *d) { fz_end_metatext(ctx, ((unclip_dev *)d)->inner); }
static void uc_begin_group(fz_context *ctx, fz_device *d, fz_rect r, fz_colorspace *cs, int iso, int ko, int bm, float a) { fz_begin_group(ctx, ((unclip_dev *)d)->inner, r, cs, iso, ko, bm, a); }
static void uc_end_group(fz_context *ctx, fz_device *d) { fz_end_group(ctx, ((unclip_dev *)d)->inner); }
static int  uc_begin_tile(fz_context *ctx, fz_device *d, fz_rect area, fz_rect view, float xs, float ys, fz_matrix m, int id, int doc_id) { (void)doc_id; return fz_begin_tile_id(ctx, ((unclip_dev *)d)->inner, area, view, xs, ys, m, id); }
static void uc_end_tile(fz_context *ctx, fz_device *d) { fz_end_tile(ctx, ((unclip_dev *)d)->inner); }

static fz_display_list *build_unclipped_list(fz_context *ctx, pdf_page *ppg)
{
    fz_rect pbox = fz_bound_page(ctx, (fz_page *)ppg);
    fz_display_list *dl = fz_new_display_list(ctx, fz_infinite_rect);
    fz_device *ldev = NULL;
    unclip_dev *udev = NULL;
    fz_var(ldev); fz_var(udev);
    fz_try(ctx) {
        ldev = fz_new_list_device(ctx, dl);
        udev = (unclip_dev *)fz_new_derived_device(ctx, unclip_dev);
        udev->inner = ldev;
        udev->page_box = pbox;
        udev->super.fill_text = uc_fill_text;
        udev->super.stroke_text = uc_stroke_text;
        udev->super.clip_text = uc_clip_text;
        udev->super.clip_stroke_text = uc_clip_stroke_text;
        udev->super.ignore_text = uc_ignore_text;
        udev->super.clip_path = uc_clip_path;
        udev->super.clip_stroke_path = uc_clip_stroke_path;
        udev->super.clip_image_mask = uc_clip_image_mask;
        udev->super.pop_clip = uc_pop_clip;
        udev->super.fill_image = uc_fill_image;
        udev->super.fill_image_mask = uc_fill_image_mask;
        udev->super.begin_metatext = uc_begin_metatext;
        udev->super.end_metatext = uc_end_metatext;
        udev->super.begin_group = uc_begin_group;
        udev->super.end_group = uc_end_group;
        udev->super.begin_tile = uc_begin_tile;
        udev->super.end_tile = uc_end_tile;
        /* usage = NULL disables ALL OCG/OCMD hiding (pdf-layer.c:668), revealing /OCMD /P /AllOff and /VE text. */
        pdf_run_page_with_usage(ctx, ppg, &udev->super, fz_identity, NULL, mk_ck());
        mk_run_done(ctx, &udev->super);
        fz_close_device(ctx, ldev);
    }
    fz_always(ctx) {
        fz_drop_device(ctx, udev ? &udev->super : NULL);
        fz_drop_device(ctx, ldev);
    }
    fz_catch(ctx) { fz_drop_display_list(ctx, dl); fz_rethrow(ctx); }
    return dl;
}

/* WP-4.7 (C149 / R7): flag fonts that pair a standard simple encoding (/WinAnsiEncoding, /MacRomanEncoding, /StandardEncoding) with a /ToUnicode CMap that remaps
 * ASCII digits or letters to different code points (tampered /ToUnicode -> TEXT_UNRELIABLE). Zero false positives on normal fonts. */
static int has_tampered_tounicode(fz_context *ctx, pdf_document *doc, pdf_obj *res)
{
    pdf_obj *fonts = pdf_dict_get(ctx, res, PDF_NAME(Font));
    int i, n;
    n = pdf_dict_len(ctx, fonts);
    for (i = 0; i < n; i++) {
        pdf_obj *f = pdf_dict_get_val(ctx, fonts, i), *st, *enc, *tu;
        pdf_cmap *cm = NULL;
        int bad = 0;
        if (!pdf_is_dict(ctx, f)) continue;
        st = pdf_dict_get(ctx, f, PDF_NAME(Subtype));
        if (!st || (!pdf_name_eq(ctx, st, PDF_NAME(Type1)) && !pdf_name_eq(ctx, st, PDF_NAME(TrueType)) && !pdf_name_eq(ctx, st, PDF_NAME(Type0)))) continue;
        enc = pdf_dict_get(ctx, f, PDF_NAME(Encoding));
        if (!enc || !pdf_is_name(ctx, enc)) continue;
        {
            const char *en = pdf_to_name(ctx, enc);
            if (pdf_name_eq(ctx, st, PDF_NAME(Type0))) {
                /* WP-4.G (RR-3): a composite font whose predefined encoding is a Unicode one (UniKS-UTF16-H, UniJIS-UCS2-H ...) reads its character codes as Unicode, so the
                 * code of an ASCII digit or letter is that character. Under Identity-H/V the codes are glyph or CID numbers and say nothing about the character: no test is possible
                 * there, and the page is flagged by what it reads (script digits, below) instead. */
                if (strncmp(en, "Uni", 3) != 0 || (!strstr(en, "UCS2") && !strstr(en, "UTF16") && !strstr(en, "UTF32"))) continue;
            } else if (strcmp(en, "WinAnsiEncoding") != 0 && strcmp(en, "MacRomanEncoding") != 0 && strcmp(en, "StandardEncoding") != 0) continue;
        }
        tu = pdf_dict_get(ctx, f, PDF_NAME(ToUnicode));
        if (!tu || !pdf_is_stream(ctx, tu)) continue;
        fz_var(cm);
        fz_try(ctx) {
            int code;
            cm = pdf_load_embedded_cmap(ctx, doc, tu);
            for (code = '0'; code <= 'z' && !bad; code++) {
                int out[8], len;
                if (!((code >= '0' && code <= '9') || (code >= 'A' && code <= 'Z') || (code >= 'a' && code <= 'z'))) continue;
                len = pdf_lookup_cmap_full(cm, (unsigned int)code, out);
                if (len == 1 && out[0] > 0 && out[0] != code) bad = 1;
            }
        }
        fz_always(ctx) pdf_drop_cmap(ctx, cm);
        fz_catch(ctx) { bad = 0; }
        if (bad) return 1;
    }
    return 0;
}

static int page_has_tampered_tounicode(fz_context *ctx, pdf_document *doc, pdf_obj *page, pdf_obj *page_res)
{
    mk_reswalk w;
    pdf_obj *res;
    int bad = 0;
    memset(&w, 0, sizeof w);
    fz_try(ctx) {
        mk_reswalk_push(ctx, &w, page, page_res, 0);
        while (!bad && (res = mk_reswalk_next(ctx, &w, NULL, NULL)) != NULL) {
            pdf_obj *xo = pdf_dict_get(ctx, res, PDF_NAME(XObject));
            int i, n = pdf_dict_len(ctx, xo);
            bad = has_tampered_tounicode(ctx, doc, res);
            for (i = 0; i < n && !bad; i++) {
                pdf_obj *x = pdf_dict_get_val(ctx, xo, i);
                if (pdf_name_eq(ctx, pdf_dict_get(ctx, x, PDF_NAME(Subtype)), PDF_NAME(Form))) mk_reswalk_push(ctx, &w, x, pdf_dict_get(ctx, x, PDF_NAME(Resources)), 0);
            }
        }
    }
    fz_always(ctx) mk_reswalk_drop(ctx, &w);
    fz_catch(ctx) fz_rethrow(ctx);
    return bad;
}

/* 1.0.3: fz_new_stext_page_from_display_list(), which takes no cookie, with one */
static fz_stext_page *stext_from_list(fz_context *ctx, fz_display_list *dl, const fz_stext_options *opts)
{
    fz_stext_page *st = fz_new_stext_page(ctx, fz_bound_display_list(ctx, dl));
    fz_device *dev = NULL;
    fz_var(dev);
    fz_try(ctx) {
        dev = fz_new_stext_device(ctx, st, opts);
        fz_run_display_list(ctx, dl, dev, fz_identity, fz_infinite_rect, mk_ck());
        mk_run_done(ctx, dev);
    }
    fz_always(ctx) fz_drop_device(ctx, dev);
    fz_catch(ctx) { fz_drop_stext_page(ctx, st); fz_rethrow(ctx); }
    return st;
}

/* Runs one extraction pass from the page, or from a display list of it when both passes are wanted (the content stream is then
 * interpreted once); the MuPDF text page is dropped before this returns. */
static void raw_extract(fz_context *ctx, fz_page *page, fz_display_list *dl, int flags, raw_t *r)
{
    fz_stext_page *st = NULL;
    fz_stext_options opts;
    fz_rect box = fz_bound_page(ctx, page);
    r->x0 = box.x0; r->y0 = box.y0; r->w = box.x1 - box.x0; r->h = box.y1 - box.y0;
    fz_var(st);
    fz_try(ctx) {
        fz_init_stext_options(ctx, &opts);
        opts.flags = flags;
        st = dl ? stext_from_list(ctx, dl, &opts) : fz_new_stext_page_from_page_with_cookie(ctx, page, &opts, mk_ck());
        mk_stop_check(ctx);                                     /* a run that was stopped returns the part that it had read */
        raw_collect(ctx, st, r);
        raw_dedupe(r);
        mk_stop_check(ctx);
    }
    fz_always(ctx) fz_drop_stext_page(ctx, st);
    fz_catch(ctx) fz_rethrow(ctx);
}

/* ====================================================================== columns and rows */

typedef struct { int col, bucket; float key, a0; int idx; } skey;

static int cmp_skey(const void *x, const void *y)
{
    const skey *a = (const skey *)x, *b = (const skey *)y;
    if (a->col != b->col) return a->col < b->col ? -1 : 1;
    if (a->bucket != b->bucket) return a->bucket < b->bucket ? -1 : 1;
    if (a->key != b->key) return a->key < b->key ? -1 : 1;
    if (a->a0 != b->a0) return a->a0 < b->a0 ? -1 : 1;
    return a->idx - b->idx;
}

/* Design 5.2: a column gutter is a vertical strip at least 18 pt wide whose column is empty over at least 60 % of the page
 * height (text may cross it over at most 40 %; on a sparse page, where every strip is "empty" by that measure, at most 35 % of the
 * density of the busiest strip). Added guards: text on both sides (at least 10 % of the page height each), so a margin or a lone page number is no
 * gutter, and a line at least 20 % of the page width wide on both sides, so the label column of a full-page form is not taken
 * for a column of prose (the label would end up far from its value in the stream). Returns the number of gutters (at most 8) with their x ranges. */
static int find_gutters(const raw_t *r, float gx0[8], float gx1[8])
{
    enum { NB = 512 };
    float cover[NB], wbin, top = 0, theta;
    int i, k, ng = 0, nb;
    if (r->w <= 0 || r->h <= 0) return 0;
    wbin = r->w / NB < 1.0f ? 1.0f : r->w / NB;
    nb = (int)ceilf(r->w / wbin);
    if (nb > NB) nb = NB;
    memset(cover, 0, sizeof cover);
    for (i = 0; i < r->nseg; i++) {
        const seg_t *g = &r->seg[i];
        float hh = g->b1 - g->b0, s = 0, e = 0;
        int open = 0;
        if (g->wmode != 0 || fabsf(g->uy) > 0.1f) continue;
        for (k = g->first; k < g->first + g->n; k++) {
            const mk_char *c = &r->ch[k];
            float cx0, cx1;
            if ((c->flags & MK_CH_SYNTHETIC) || is_space_cp(c->cp)) continue;
            cx0 = fminf3(fminf3(c->quad.ulx, c->quad.urx), fminf3(c->quad.llx, c->quad.lrx)) - r->x0;
            cx1 = fmaxf3(fmaxf3(c->quad.ulx, c->quad.urx), fmaxf3(c->quad.llx, c->quad.lrx)) - r->x0;
            if (open && cx0 <= e + wbin && cx1 >= s - wbin) { s = fminf3(s, cx0); e = fmaxf3(e, cx1); continue; }
            if (open) { int b0 = (int)(s / wbin), b1 = (int)(e / wbin), b; for (b = b0 < 0 ? 0 : b0; b <= b1 && b < nb; b++) cover[b] += hh; }
            s = cx0; e = cx1; open = 1;
        }
        if (open) { int b0 = (int)(s / wbin), b1 = (int)(e / wbin), b; for (b = b0 < 0 ? 0 : b0; b <= b1 && b < nb; b++) cover[b] += hh; }
    }
    for (i = 0; i < nb; i++) if (cover[i] > top) top = cover[i];
    if (top <= 0) return 0;
    theta = fminf3(0.4f * r->h, 0.35f * top);          /* 40 % of the page height as in the design, and on a sparse page at most a third of the text density */
    for (i = 0; i < nb && ng < 8;) {
        int j;
        float lmax = 0, rmax = 0;
        if (cover[i] > theta) { i++; continue; }
        for (j = i; j < nb && cover[j] <= theta; j++) { }
        if (i > 0 && j < nb && (float)(j - i) * wbin >= 18.0f) {
            for (k = 0; k < i; k++) lmax = fmaxf3(lmax, cover[k]);
            for (k = j; k < nb; k++) rmax = fmaxf3(rmax, cover[k]);
            if (lmax >= 0.1f * r->h && rmax >= 0.1f * r->h) {
                float g0 = r->x0 + (float)i * wbin, g1 = r->x0 + (float)j * wbin, lw = 0, rw = 0;
                for (k = 0; k < r->nseg; k++) {                      /* prose columns have wide lines; a label column of a table does not */
                    const seg_t *g = &r->seg[k];
                    if (g->wmode != 0 || fabsf(g->uy) > 0.1f) continue;
                    if (g->a1 <= g0 + 1.0f) lw = fmaxf3(lw, g->a1 - g->a0);
                    else if (g->a0 >= g1 - 1.0f) rw = fmaxf3(rw, g->a1 - g->a0);
                }
                if (lw >= 0.2f * r->w && rw >= 0.2f * r->w) { gx0[ng] = g0; gx1[ng] = g1; ng++; }
            }
        }
        i = j;
    }
    return ng;
}

static int bucket_of(const seg_t *g)
{
    int b = (int)floorf(atan2f(g->uy, g->ux) * (180.0f / 3.14159265f) / 15.0f + 0.5f);
    return (b < 0 ? -b * 2 + 1 : b * 2) + (g->wmode ? 100 : 0);
}

/* ====================================================================== building the index */

static void tp_free_one(mk_textpage *t)
{
    int i;
    if (!t) return;
    free(t->ch); free(t->rows); free(t->norm); free(t->norm_src); free(t->norm_lc); free(t->norm_len);
    for (i = 0; i < t->n_fonts; i++) free(t->font_names[i]);
    free(t->font_names);
    tp_free_one(t->alt);
    free(t);
}

void mk_text_free(mk_textpage *t) { tp_free_one(t); }

/* WP-4.G (RR-1): a glyph the person cannot see: invisible render mode, under an empty clip or off the page (both reach the index as MK_CH_INVISIBLE), or under 1 pt. */
#define CH_HIDDEN(c) ((((c)->flags & MK_CH_INVISIBLE) != 0) || ((c)->size > 0.0f && (c)->size < 1.0f))

/* Rows, reading order and the normalised stream from a raw page. Returns the page or NULL (out of memory). */
static mk_textpage *index_build(raw_t *r, int pageno)
{
    mk_textpage *t = (mk_textpage *)calloc(1, sizeof *t);
    skey *ord = NULL;
    int *rowof = NULL;
    float *al = NULL, *ar = NULL;
    float gx0[8], gx1[8];
    mk_norm nm;
    int ng, i, k, nrow = 0, ok = 0, out = 0;
    mk_norm_init(&nm);
    if (!t) return NULL;
    t->page = pageno; t->width = r->w; t->height = r->h; t->image_cover = r->image_cover; t->image_ppi = r->image_ppi; t->drawn = r->drawn;
    memcpy(t->pics, r->pics, sizeof t->pics);
    ord = (skey *)malloc((size_t)(r->nseg ? r->nseg : 1) * sizeof *ord);
    rowof = (int *)malloc((size_t)(r->nseg ? r->nseg : 1) * sizeof *rowof);
    t->ch = (mk_char *)malloc((size_t)(r->n ? r->n : 1) * sizeof *t->ch);
    t->rows = (struct mk_row *)malloc((size_t)(r->nseg ? r->nseg : 1) * sizeof *t->rows);
    al = (float *)malloc((size_t)(r->n ? r->n : 1) * sizeof *al);
    ar = (float *)malloc((size_t)(r->n ? r->n : 1) * sizeof *ar);
    if (!ord || !rowof || !t->ch || !t->rows || !al || !ar) goto done;

    ng = find_gutters(r, gx0, gx1);
    for (i = 0; i < r->nseg; i++) {
        seg_t *g = &r->seg[i];
        g->bucket = bucket_of(g);
        g->col = 0;
        if (g->bucket == 0) for (k = 0; k < ng; k++) if (gx1[k] <= g->a0 + 0.5f) g->col = k + 1;
        ord[i].col = g->col; ord[i].bucket = g->bucket; ord[i].key = (g->b0 + g->b1) * 0.5f; ord[i].a0 = g->a0; ord[i].idx = i;
    }
    qsort(ord, (size_t)r->nseg, sizeof *ord, cmp_skey);

    /* group the sorted segments into rows: same column and direction, vertical extents overlapping by at least 50 % of the smaller,
     * OR horizontally disjoint segments within a Ts baseline shift (|dy| <= 0.65 * size, total row span <= 1.8 * size: WP-4.7, R7). */
    for (i = 0; i < r->nseg;) {
        const seg_t *anchor = &r->seg[ord[i].idx];
        if (mk_stopped()) goto done;
        float rb0 = anchor->b0, rb1 = anchor->b1, last_mid = (anchor->b0 + anchor->b1) * 0.5f;
        int j = i + 1, e;
        for (; j < r->nseg; j++) {                                  /* vertical writing: the glyphs of one column are one row */
            const seg_t *g = &r->seg[ord[j].idx];
            float ov, ha = anchor->b1 - anchor->b0, hs = g->b1 - g->b0, mh = fminf3(ha, hs), xh = fmaxf3(ha, hs);
            if (g->col != anchor->col || g->bucket != anchor->bucket || g->wmode != anchor->wmode) break;
            if (g->ux * anchor->ux + g->uy * anchor->uy < 0.996f) break;
            ov = fminf3(anchor->b1, g->b1) - fmaxf3(anchor->b0, g->b0);
            if (mh <= 0) break;
            if (ov < 0.5f * mh) {
                float gmid = (g->b0 + g->b1) * 0.5f, nb0 = fminf3(rb0, g->b0), nb1 = fmaxf3(rb1, g->b1);
                int disjoint = 1, m;
                if (g->wmode != 0 || fabsf(gmid - last_mid) > 0.65f * xh || (nb1 - nb0) > 2.2f * xh) break;
                for (m = i; m < j && disjoint; m++) {
                    const seg_t *p = &r->seg[ord[m].idx];
                    if (g->a0 < p->a1 - 0.15f * xh && g->a1 > p->a0 + 0.15f * xh) disjoint = 0;
                }
                if (!disjoint) break;
                rb0 = nb0; rb1 = nb1; last_mid = gmid;
            } else {
                rb0 = fminf3(rb0, g->b0); rb1 = fmaxf3(rb1, g->b1);
                last_mid = (g->b0 + g->b1) * 0.5f;
            }
        }
        e = j;
        /* within the row: segments by their start along the baseline (the sort already ordered them by a0 only within equal keys) */
        for (k = i; k < e; k++) { ord[k].col = 0; ord[k].bucket = 0; ord[k].key = r->seg[ord[k].idx].a0; ord[k].a0 = 0; }
        qsort(ord + i, (size_t)(e - i), sizeof *ord, cmp_skey);
        for (k = i; k < e; k++) rowof[k] = nrow;
        nrow++;
        i = e;
    }

    /* reading-order characters, row records, per-character extent along the row's baseline */
    t->n = r->n; t->n_rows = nrow;
    for (i = 0, k = 0; i < r->nseg;) {
        int row = rowof[i], e = i, c0 = out;
        const seg_t *a = &r->seg[ord[i].idx];
        struct mk_row *rw;
        while (e < r->nseg && rowof[e] == row) e++;
        rw = &t->rows[row];
        rw->first = c0; rw->col = a->col;
        rw->box.x0 = rw->box.y0 = 1e30f; rw->box.x1 = rw->box.y1 = -1e30f;
        for (k = i; k < e; k++) {
            const seg_t *g = &r->seg[ord[k].idx];
            int q;
            for (q = g->first; q < g->first + g->n; q++, out++) {
                const float *qq;
                float lo = 1e30f, hi = -1e30f;
                int m;
                t->ch[out] = r->ch[q];
                t->ch[out].row = row;
                qq = &t->ch[out].quad.ulx;
                for (m = 0; m < 8; m += 2) {
                    float v = qq[m] * a->ux + qq[m + 1] * a->uy;
                    lo = fminf3(lo, v); hi = fmaxf3(hi, v);
                    rw->box.x0 = fminf3(rw->box.x0, qq[m]); rw->box.x1 = fmaxf3(rw->box.x1, qq[m]);
                    rw->box.y0 = fminf3(rw->box.y0, qq[m + 1]); rw->box.y1 = fmaxf3(rw->box.y1, qq[m + 1]);
                }
                al[out] = lo; ar[out] = hi;
            }
        }
        rw->n = out - c0;
        i = e;
    }

    /* the normalised stream: GAP inside a row, LB between rows, PAGE_END at the end.
     * WP-4.G (RR-1): a row with visible text is read twice, as two separate runs. Pass 0 is the visible reading (hidden glyphs left out, so that an invisible or sub-1-pt
     * decoy between the digits of a visible number does not break it: WP-4.7, R7). Pass 1 is the hidden reading: only the hidden glyphs of that row, in their own run
     * after an LB, so that text drawn invisibly (3 Tr), under 1 pt, or under an empty clip on the same baseline as visible text is found, marked and verified like
     * any other text. A row with no visible text is one run of everything, as before. The hidden run's quads are those of the hidden glyphs themselves. */
    for (i = 0; i < t->n_rows; i++) {
        const struct mk_row *rw = &t->rows[i];
        if (mk_stopped()) goto done;
        int row_vis = 0, row_hid = 0, pass, npass;
        for (k = rw->first; k < rw->first + rw->n; k++) {
            const mk_char *c = &t->ch[k];
            if ((c->flags & MK_CH_SYNTHETIC) || is_space_cp(c->cp)) continue;
            if (CH_HIDDEN(c)) row_hid = 1; else row_vis = 1;
        }
        npass = row_vis && row_hid ? 2 : 1;
        for (pass = 0; pass < npass; pass++) {
            float sum = 0, meanw;
            int cnt = 0, prev = -1;
            for (k = rw->first; k < rw->first + rw->n; k++) {
                const mk_char *c = &t->ch[k];
                if ((c->flags & MK_CH_SYNTHETIC) || is_space_cp(c->cp)) continue;
                if (row_vis && (CH_HIDDEN(c) != (pass == 1))) continue;
                sum += ar[k] - al[k]; cnt++;
            }
            meanw = cnt ? sum / (float)cnt : 0.0f;
            for (k = rw->first; k < rw->first + rw->n; k++) {
                const mk_char *c = &t->ch[k];
                if ((c->flags & MK_CH_SYNTHETIC) || is_space_cp(c->cp)) continue;
                if (row_vis && (CH_HIDDEN(c) != (pass == 1))) continue;
                if (prev < 0) {
                    if (nm.n > 0) mk_norm_token(&nm, MK_TOK_LB);
                } else {
                    float gap = al[k] - ar[prev], lim = 1.5f * meanw;
                    int j, real_only = k > prev + 1;
                    for (j = prev + 1; j < k; j++) if ((t->ch[j].flags & MK_CH_SYNTHETIC) || !is_space_cp(t->ch[j].cp)) real_only = 0;
                    if (real_only) lim = 4.0f * meanw;                    /* spaces the author typed are word spacing ("팩    스"), not a cell boundary */
                    if (cnt > 1 && gap > lim) mk_norm_token(&nm, MK_TOK_GAP);
                    else {
                        for (j = prev + 1; j < k; j++) if (is_space_cp(t->ch[j].cp)) mk_norm_put(&nm, t->ch[j].cp, j); /* only real/synthetic spaces, never skipped noise glyphs */
                        if (k == prev + 1 && t->ch[k].line != t->ch[prev].line && gap > 0.2f * c->size) mk_norm_put(&nm, ' ', -1);
                    }
                }
                mk_norm_put(&nm, c->cp, k);
                prev = k;
            }
        }
    }
    mk_norm_token(&nm, MK_TOK_PAGE_END);
    if (nm.oom) goto done;

    /* counts */
    for (k = 0; k < t->n; k++) {
        const mk_char *c = &t->ch[k];
        if ((c->flags & MK_CH_SYNTHETIC) || is_space_cp(c->cp)) continue;
        t->countable++;
        if (c->flags & MK_CH_UNMAPPED) t->unmapped++;
        if (!(c->flags & MK_CH_INVISIBLE)) t->visible_chars++;
    }
    t->unmapped_ratio = t->countable ? (float)t->unmapped / (float)t->countable : 0.0f;
    t->unreliable = (long long)t->unmapped * 20 > (long long)t->countable;                 /* above 5 %, exact in integers */
    if (t->unreliable) t->unreliable_why |= MK_UNREL_UNMAPPED;
    {                                                                                      /* WP-4.G (RR-3): digits of another script (Arabic-Indic, mathematical bold ...): the text layer may name a digit that the glyph does not show */
        int sd = 0;
        for (k = 0; k < t->n && !sd; k++) {
            uint32_t cp = t->ch[k].cp;
            if (cp >= 0x80u && !(cp >= 0xFF10u && cp <= 0xFF19u) && !(t->ch[k].flags & MK_CH_UNMAPPED)) { uint32_t f = fold_cp(cp); if (f >= '0' && f <= '9') sd = 1; }
        }
        if (sd) { t->unreliable = 1; t->unreliable_why |= MK_UNREL_SCRIPT_DIGITS; }
    }
    if (t->visible_chars >= SPARSE_CHARS) t->drawn = 0;
    t->scanned = t->visible_chars < SPARSE_CHARS && (t->image_cover >= 0.05f || t->drawn);      /* 5 %: a copy of an identity card is 7 % of an A4 page, a letterhead's logo about 1 % */
    t->picture = t->visible_chars >= SPARSE_CHARS && t->image_cover >= 0.05f;
    t->n_norm = nm.n; t->norm = nm.cp; t->norm_lc = nm.lc; t->norm_src = nm.src; t->norm_len = nm.len;
    nm.cp = nm.lc = NULL; nm.src = nm.len = NULL;
    t->n_fonts = r->nfonts; t->font_names = r->fonts;
    r->fonts = NULL; r->nfonts = 0;
    ok = 1;
done:
    free(ord); free(rowof); free(al); free(ar);
    mk_norm_free(&nm);
    if (!ok) { tp_free_one(t); return NULL; }
    return t;
}

/* WP-2.5: the index of a page from the words of the OCR module (mk_ocr.h). The engine gives one box per word, and mk_ocr.c cuts the word into its characters from the PIXELS
 * (an ink slice per character between two valleys of the column profile, mk_ocr_word.cb). Where those boxes exist each character takes its slice; the slice grows by 4 % of the
 * line height into a neighbour across a clean gap (a sliver of a kept character may go, ink of a masked one must not stay), by 12 % across a valley that serifs or blur fill, by 30 % across a guess, and by 15 % of the line
 * height above, below and at the ends of the word (design 5.4.1). A word without boxes (nothing read from pixels) shares its width by a width class (Hangul and other
 * full-width letters 1.0, a digit 0.56, a capital 0.66, a lower-case letter 0.5, a bracket 0.36, a hyphen 0.35, a dot or comma 0.28, anything else 0.6) and every boundary is a guess. One line of the
 * engine is one segment; words of a line are separated by a space character whose box is the gap, so a gap wider than four character widths is a GAP token as for a drawn line. */
float mk_ocr_width_class(uint32_t c)
{
    if (c >= 0x2E80u) return 1.0f;
    if (c >= '0' && c <= '9') return 0.56f;
    if (c >= 'A' && c <= 'Z') return 0.66f;
    if (c >= 'a' && c <= 'z') return 0.5f;
    if (c == '(' || c == ')' || c == '[' || c == ']' || c == '{' || c == '}') return 0.36f;
    if (c == '/' || c == '\\') return 0.4f;
    if (c == '-' || c == 0x2013u || c == 0x2014u) return 0.35f;
    if (c == '.' || c == ',' || c == ':' || c == ';' || c == '\'') return 0.28f;
    return 0.6f;
}

int mk_ocr_word_clone(mk_ocr_word *dst, const mk_ocr_word *src)
{
    *dst = *src;
    dst->text = NULL; dst->cb = NULL; dst->bsure = NULL;
    dst->text = (char *)malloc(strlen(src->text) + 1);
    if (!dst->text) return -1;
    strcpy(dst->text, src->text);
    if (src->nch > 0 && src->cb && src->bsure) {
        dst->cb = (float *)malloc((size_t)src->nch * 4 * sizeof *dst->cb);
        dst->bsure = (unsigned char *)malloc((size_t)src->nch + 1);
        if (!dst->cb || !dst->bsure) { mk_ocr_word_free(dst); return -1; }
        memcpy(dst->cb, src->cb, (size_t)src->nch * 4 * sizeof *dst->cb);
        memcpy(dst->bsure, src->bsure, (size_t)src->nch + 1);
    } else dst->nch = 0;
    return 0;
}

void mk_ocr_word_free(mk_ocr_word *w)
{
    free(w->text); free(w->cb); free(w->bsure);
    w->text = NULL; w->cb = NULL; w->bsure = NULL; w->nch = 0;
}

/* The engine sometimes cuts a number inside its last group ("010-6302-91" and "11" two boxes apart, the gap as wide as a space of the font), which no matcher may
 * read as a number. Words of one line whose concatenation is exactly the shape of a telephone number (0x[x]-xxx[x]-xxxx) or of a 주민등록번호 (xxxxxx-xxxxxxx), while
 * none of the parts is such a shape alone, and whose gaps are under 0.8 of the line height, are one word. The shapes carry no checksum and no context: the matchers
 * still decide what the number is. A dash that the engine read as another dash counts as a hyphen. */
static int ocr_is_dash(uint32_t c) { return c == '-' || c == 0x2010u || c == 0x2011u || c == 0x2012u || c == 0x2013u || c == 0x2014u || c == 0x2212u; }

/* Digits and dashes only: the string as ASCII in out (at most 24 characters), or 0 when it holds anything else. */
static int ocr_numeric(const char *t, char *out, size_t cap)
{
    size_t n = 0;
    while (*t) {
        uint32_t c = mk_utf8_next(&t);
        if (n + 1 >= cap) return 0;
        if (c >= '0' && c <= '9') out[n++] = (char)c;
        else if (ocr_is_dash(c)) out[n++] = '-';
        else return 0;
    }
    out[n] = '\0';
    return n > 0;
}

static int ocr_groups(const char *s, int g[4])
{
    int k = 0, run = 0;
    const char *p;
    g[0] = g[1] = g[2] = g[3] = 0;
    for (p = s; ; p++) {
        if (*p >= '0' && *p <= '9') run++;
        else { if (k < 4) g[k] = run; k++; run = 0; if (!*p) break; }
    }
    return k;                                                       /* the number of groups */
}

static int ocr_shape(const char *s)
{
    int g[4], k = ocr_groups(s, g);
    if (k == 3 && s[0] == '0' && g[0] >= 2 && g[0] <= 3 && g[1] >= 3 && g[1] <= 4 && g[2] == 4) return 1;      /* 02-123-4567, 010-1234-5678 */
    if (k == 2 && g[0] == 6 && g[1] == 7) return 1;                                                              /* 901231-1234567 */
    return 0;
}

mk_ocr_word *mk_ocr_join_numbers(const mk_ocr_word *w, int n, int *nout)
{
    mk_ocr_word *m = (mk_ocr_word *)calloc((size_t)(n > 0 ? n : 1), sizeof *m);
    int i = 0, k = 0;
    if (!m) return NULL;
    while (i < n) {
        int j, best = -1;
        char acc[32], part[32];
        acc[0] = '\0';
        if (w[i].nch == 0 && ocr_numeric(w[i].text, part, sizeof part) && !ocr_shape(part) && strlen(part) < 14) {
            snprintf(acc, sizeof acc, "%s", part);
            for (j = i + 1; j < n && j <= i + 3 && w[j].line == w[i].line && w[j].nch == 0; j++) {
                float h = w[j].y1 - w[j].y0;
                if (w[j].x0 - w[j - 1].x1 > 0.8f * (h > 0 ? h : 1.0f)) break;
                if (!ocr_numeric(w[j].text, part, sizeof part) || ocr_shape(part) || strlen(acc) + strlen(part) >= 24) break;
                strcat(acc, part);
                if (ocr_shape(acc)) { best = j; break; }
            }
        }
        if (mk_ocr_word_clone(&m[k], &w[i]) != 0) { while (k-- > 0) mk_ocr_word_free(&m[k]); free(m); return NULL; }
        if (best > 0) {                                                       /* i .. best are one word: the text of each part, the box of all */
            size_t len = 0;
            char *t;
            int q;
            for (q = i; q <= best; q++) len += strlen(w[q].text);
            t = (char *)realloc(m[k].text, len + 1);
            if (!t) { while (k >= 0) mk_ocr_word_free(&m[k--]); free(m); return NULL; }
            m[k].text = t;
            m[k].text[0] = '\0';
            for (q = i; q <= best; q++) {
                strcat(m[k].text, w[q].text);
                if (w[q].x1 > m[k].x1) m[k].x1 = w[q].x1;
                if (w[q].y0 < m[k].y0) m[k].y0 = w[q].y0;
                if (w[q].y1 > m[k].y1) m[k].y1 = w[q].y1;
            }
            i = best + 1;
        } else i++;
        k++;
    }
    *nout = k;
    return m;
}

mk_textpage *mk_text_from_ocr(const mk_ocr_word *w0, int n0, int page, const mk_ocr_map *map, float lw, float lh, float pw, float ph, float image_cover)
{
    raw_t r;
    mk_textpage *t = NULL;
    mk_ocr_word *w = mk_ocr_join_numbers(w0, n0, &n0);
    int i = 0, n = n0;
    if (!w) return NULL;
    memset(&r, 0, sizeof r);
    r.w = lw; r.h = lh; r.image_cover = image_cover;
    while (i < n && !r.oom) {
        int j = i, first;
        float ly0 = 1e30f, ly1 = -1e30f, prev_x1 = 0.0f;
        seg_t *g;
        while (j < n && w[j].line == w[i].line) { if (w[j].y0 < ly0) ly0 = w[j].y0; if (w[j].y1 > ly1) ly1 = w[j].y1; j++; }
        if (r.nseg == r.segcap) {
            int nc = r.segcap ? r.segcap * 2 : 64;
            seg_t *ns = (seg_t *)realloc(r.seg, (size_t)nc * sizeof *ns);
            if (!ns) { r.oom = 1; break; }
            r.seg = ns; r.segcap = nc;
        }
        g = &r.seg[r.nseg];
        memset(g, 0, sizeof *g);
        g->first = r.n; g->ux = 1.0f; g->uy = 0.0f;
        first = i;
        for (; i < j && !r.oom; i++) {
            const char *p = w[i].text;
            uint32_t cps[64];
            int m = 0, k, boxed;
            float tot = 0.0f, x = w[i].x0, bw = w[i].x1 - w[i].x0, hw = w[i].y1 - w[i].y0, pad, eps, guess, valley;
            while (*p && m < 64) cps[m++] = mk_utf8_next(&p);
            if (m == 0) continue;
            boxed = w[i].nch == m && w[i].cb && w[i].bsure;
            if (boxed) {                                                      /* the tallest ink slice is the line height of this word (the box of a tilted word is taller than its text) */
                hw = 0.0f;
                for (k = 0; k < m; k++) { float hk = w[i].cb[4 * k + 3] - w[i].cb[4 * k + 1]; if (hk > hw) hw = hk; }
            }
            pad = 0.15f * hw; eps = 0.04f * hw; guess = 0.30f * hw; valley = 0.12f * hw;
            if (i > first) {                                                  /* the space between two words: its box is the gap */
                mk_char *sp = raw_add(&r);
                if (!sp) break;
                memset(sp, 0, sizeof *sp);
                sp->cp = ' '; sp->flags = MK_CH_INVISIBLE | MK_CH_OCR; sp->size = ly1 - ly0; sp->row = -1; sp->line = r.nseg;
                sp->quad.ulx = sp->quad.llx = prev_x1; sp->quad.urx = sp->quad.lrx = w[i].x0 > prev_x1 ? w[i].x0 : prev_x1;
                sp->quad.uly = sp->quad.ury = ly0; sp->quad.lly = sp->quad.lry = ly1;
                sp->origin_x = prev_x1; sp->origin_y = ly1;
            }
            for (k = 0; k < m; k++) tot += mk_ocr_width_class(cps[k]);
            for (k = 0; k < m; k++) {
                mk_char *o = raw_add(&r);
                float cx0, cx1, cy0, cy1, lx, rx;
                if (!o) break;
                if (boxed) {
                    cx0 = w[i].cb[4 * k]; cy0 = w[i].cb[4 * k + 1]; cx1 = w[i].cb[4 * k + 2]; cy1 = w[i].cb[4 * k + 3];
                    lx = cx0 - (k == 0 ? pad : (w[i].bsure[k] >= 2 ? eps : w[i].bsure[k] == 1 ? valley : guess));
                    rx = cx1 + (k == m - 1 ? pad : (w[i].bsure[k + 1] >= 2 ? eps : w[i].bsure[k + 1] == 1 ? valley : guess));
                } else {                                                      /* an estimate: the word's own box is exact, the cuts are guesses */
                    float cw = bw * mk_ocr_width_class(cps[k]) / tot;
                    cx0 = x; cx1 = x + cw; cy0 = w[i].y0; cy1 = w[i].y1;
                    lx = cx0 - (k == 0 ? pad : guess); rx = cx1 + (k == m - 1 ? pad : guess);
                    x += cw;
                }
                memset(o, 0, sizeof *o);
                o->cp = cps[k]; o->flags = MK_CH_INVISIBLE | MK_CH_OCR; o->size = cy1 - cy0; o->row = -1; o->line = r.nseg;
                o->quad.ulx = o->quad.llx = lx; o->quad.urx = o->quad.lrx = rx;
                o->quad.uly = o->quad.ury = cy0 - pad; o->quad.lly = o->quad.lry = cy1 + pad;
                o->origin_x = cx0; o->origin_y = cy1;
            }
            prev_x1 = w[i].x1;
        }
        g->n = r.n - g->first;
        if (g->n > 0) { seg_extent(&r, g); r.nseg++; }
    }
    if (!r.oom) t = index_build(&r, page);
    raw_free(&r);
    for (i = 0; i < n; i++) mk_ocr_word_free(&w[i]);
    free(w);
    if (t) {                                                                  /* 1.1: from the levelled page, where the rows are rows, to the page as it lies */
        t->read = 1;
        t->width = pw; t->height = ph;
        for (i = 0; map && i < t->n; i++) {
            float *q = &t->ch[i].quad.ulx;
            int k;
            for (k = 0; k < 8; k += 2) { float x = q[k], y = q[k + 1]; q[k] = map->a * x + map->c * y + map->e; q[k + 1] = map->b * x + map->d * y + map->f; }
        }
        for (i = 0; map && i < t->n_rows; i++) {
            float b[4];
            mk_ocr_box(map, t->rows[i].box.x0, t->rows[i].box.y0, t->rows[i].box.x1, t->rows[i].box.y1, b);
            t->rows[i].box.x0 = b[0]; t->rows[i].box.y0 = b[1]; t->rows[i].box.x1 = b[2]; t->rows[i].box.y1 = b[3];
        }
    }
    return t;
}

static int same_chars(const mk_textpage *a, const mk_textpage *b)
{
    int i;
    if (a->n != b->n) return 0;
    for (i = 0; i < a->n; i++) if (a->ch[i].cp != b->ch[i].cp) return 0;
    return 1;
}

/* WP-3.5 (C28, C107): does this page's display list carry any ActualText? In MuPDF 1.28.7 FZ_STEXT_IGNORE_ACTUALTEXT is read in three places of stext-device.c. Two of them change what
 * is extracted, and both need an ActualText that the interpreter has begun on the device: fz_stext_extract looks for one on the device's stack, and fz_stext_end_metatext pops only
 * ActualText (fz_stext_begin_metatext, which has no flag test, clears the pen position for an ActualText). The third only lets the device skip decoding images when images are not
 * kept, which changes no character. So a page that never begins an ActualText gives the second pass the same characters as the first, and mk_text_page would drop that second pass
 * at once (same_chars). The question is therefore asked of the content that both passes read, in the form in which they read it: the display list of the page, replayed through a
 * device that listens for that one call, with the same scissor as the text device's own replay (fz_infinite_rect). Page content, Form XObjects at any depth, annotation and widget
 * appearances, inline property lists, named /Properties, and an ActualText that the interpreter takes from a structure element by MCID are all in the list, however the file
 * stores them (deflated, in an object stream, behind a name with # escapes). Any doubt answers yes, and the second pass runs. */
typedef struct { fz_device super; int found; } at_dev;

static void at_begin_metatext(fz_context *ctx, fz_device *dev, fz_metatext meta, const char *text)
{
    (void)ctx; (void)text;
    if (meta == FZ_METATEXT_ACTUALTEXT) ((at_dev *)dev)->found = 1;
}

static int list_has_actualtext(fz_context *ctx, fz_display_list *dl)
{
    fz_device *dev = NULL;
    int found = 1;
    fz_var(dev); fz_var(found);
    fz_try(ctx) {
        at_dev *d = (at_dev *)fz_new_derived_device(ctx, at_dev);
        dev = &d->super;
        d->super.begin_metatext = at_begin_metatext;
        fz_run_display_list(ctx, dl, dev, fz_identity, fz_infinite_rect, mk_ck());
        fz_close_device(ctx, dev);
        found = d->found;
    }
    fz_always(ctx) fz_drop_device(ctx, dev);
    fz_catch(ctx) found = 1;
    return found;
}

/* 1.0.1: letters drawn as shapes (a program that turns fonts into outlines, a CAD drawing) leave no character and no picture behind. On a page with hardly any text the segments of its paths are
 * counted: curves and polygons, not straight rules and boxes. A digit has about ten, so a hundred are more than a number would need and less than any drawing has; a chart or a large
 * logo on an otherwise empty page counts too, and the page is then said to need a look, which it does. */
enum { DRAWN_SEGMENTS = 100 };
typedef struct { fz_device super; int total; } dr_dev;
typedef struct { int seg, curves, total; } dr_walk;
static void dr_flush(dr_walk *w) { if (w->curves > 0 || w->seg > 4) w->total += w->seg; w->seg = w->curves = 0; }
static void dr_move(fz_context *ctx, void *a, float x, float y) { (void)ctx; (void)x; (void)y; dr_flush((dr_walk *)a); }
static void dr_line(fz_context *ctx, void *a, float x, float y) { (void)ctx; (void)x; (void)y; ((dr_walk *)a)->seg++; }
static void dr_close(fz_context *ctx, void *a) { (void)ctx; (void)a; }
static void dr_curve(fz_context *ctx, void *a, float x1, float y1, float x2, float y2, float x3, float y3)
{
    (void)ctx; (void)x1; (void)y1; (void)x2; (void)y2; (void)x3; (void)y3;
    ((dr_walk *)a)->seg++; ((dr_walk *)a)->curves++;
}

static void dr_path(fz_context *ctx, fz_device *dev, const fz_path *path)
{
    static const fz_path_walker k_walk = { dr_move, dr_line, dr_curve, dr_close, NULL, NULL, NULL, NULL };      /* a rectangle arrives as three lines */
    dr_dev *d = (dr_dev *)dev;
    dr_walk w = { 0, 0, 0 };
    if (d->total >= DRAWN_SEGMENTS) return;
    fz_walk_path(ctx, path, &k_walk, &w);
    dr_flush(&w);
    d->total += w.total;
}
static void dr_fill(fz_context *ctx, fz_device *dev, const fz_path *path, int even_odd, fz_matrix ctm, fz_colorspace *cs, const float *color, float alpha, fz_color_params cp)
{
    (void)even_odd; (void)ctm; (void)cs; (void)color; (void)cp;
    if (alpha > 0) dr_path(ctx, dev, path);
}
static void dr_stroke(fz_context *ctx, fz_device *dev, const fz_path *path, const fz_stroke_state *st, fz_matrix ctm, fz_colorspace *cs, const float *color, float alpha, fz_color_params cp)
{
    (void)st; (void)ctm; (void)cs; (void)color; (void)cp;
    if (alpha > 0) dr_path(ctx, dev, path);
}

static int page_is_drawn(fz_context *ctx, fz_page *pg, const raw_t *r)       /* the page itself is run: the list of build_unclipped_list() has no paths */
{
    fz_device *dev = NULL;
    int i, n = 0, drawn = 0;
    for (i = 0; i < r->n; i++) if (!(r->ch[i].flags & MK_CH_INVISIBLE) && r->ch[i].cp > ' ' && ++n >= 3 * SPARSE_CHARS) return 0;      /* 3: a glyph may have been drawn more than once; index_build() has the last word */
    fz_var(dev); fz_var(drawn);
    fz_try(ctx) {
        dr_dev *d = (dr_dev *)fz_new_derived_device(ctx, dr_dev);
        dev = &d->super;
        d->super.fill_path = dr_fill; d->super.stroke_path = dr_stroke;
        fz_run_page(ctx, pg, dev, fz_identity, mk_ck());
        fz_close_device(ctx, dev);
        drawn = d->total >= DRAWN_SEGMENTS;
    }
    fz_always(ctx) fz_drop_device(ctx, dev);
    fz_catch(ctx) fz_report_error(ctx);                                    /* the text was read before; only this hint is missing */
    return drawn;
}

mk_status mk_text_page(mk_session *s, int page, int flags, mk_textpage **out)
{
    fz_context *ctx;
    fz_page *pg = NULL;
    fz_display_list *dl = NULL;
    raw_t r1, r2;
    unsigned char *saved = NULL;
    int nl = 0, i, forced = 0, err = 0, fonts0, alt_ran = 0, tampered_tu = 0;
    double t0, t1, t2;
    mk_textpage *t = NULL, *alt = NULL;
    if (!out) return MK_E_ARG;
    *out = NULL;
    if (!s) return MK_E_ARG;
    if (page < 0 || page >= mk_page_count(s)) return mk_fail(s, MK_E_ARG, "PAGE_RANGE", "page %d is outside the document (%d pages)", page + 1, mk_page_count(s));
    ctx = s->ctx;
    memset(&r1, 0, sizeof r1);
    memset(&r2, 0, sizeof r2);
    fonts0 = mk_fonts_unavailable(s);
    t0 = mk_os_now_ms();
    fz_var(pg); fz_var(dl); fz_var(saved); fz_var(nl); fz_var(forced); fz_var(alt_ran); fz_var(tampered_tu);
    fz_try(ctx) {
        if (!(flags & MK_TEXT_DISPLAYED) && s->pdf) {                   /* every optional-content layer on, the old states are restored below */
            nl = pdf_count_layers(ctx, s->pdf);
            if (nl > 0) {
                saved = (unsigned char *)malloc((size_t)nl);
                if (!saved) { nl = 0; fz_throw(ctx, FZ_ERROR_SYSTEM, "out of memory"); }
                for (i = 0; i < nl; i++) saved[i] = (unsigned char)pdf_layer_is_enabled(ctx, s->pdf, i);
                for (i = 0; i < nl; i++) { if (!saved[i]) forced++; pdf_enable_layer(ctx, s->pdf, i, 1); }
            }
        }
        pg = fz_load_page(ctx, s->doc, page);
        if (s->pdf && !(flags & MK_TEXT_DISPLAYED)) {
            tampered_tu = page_has_tampered_tounicode(ctx, s->pdf, ((pdf_page *)pg)->obj, pdf_page_resources(ctx, (pdf_page *)pg));
            dl = build_unclipped_list(ctx, (pdf_page *)pg);
            raw_extract(ctx, pg, dl, STEXT_FLAGS_PASS | FZ_STEXT_PRESERVE_IMAGES, &r1);
            if (!(flags & MK_TEXT_NO_ALT) && ((flags & MK_TEXT_FORCE_ALT) || list_has_actualtext(ctx, dl))) {
                alt_ran = 1;
                raw_extract(ctx, pg, dl, STEXT_FLAGS_PASS | FZ_STEXT_IGNORE_ACTUALTEXT, &r2);
            }
        } else if (flags & MK_TEXT_NO_ALT) {
            raw_extract(ctx, pg, NULL, STEXT_FLAGS_PASS | FZ_STEXT_PRESERVE_IMAGES, &r1);
        } else {
            dl = mk_new_page_list(ctx, pg);
            raw_extract(ctx, pg, dl, STEXT_FLAGS_PASS | FZ_STEXT_PRESERVE_IMAGES, &r1);
            if ((flags & MK_TEXT_FORCE_ALT) || list_has_actualtext(ctx, dl)) { alt_ran = 1; raw_extract(ctx, pg, dl, STEXT_FLAGS_PASS | FZ_STEXT_IGNORE_ACTUALTEXT, &r2); }
        }
        r1.drawn = page_is_drawn(ctx, pg, &r1);
        mk_stop_check(ctx);
    }
    fz_always(ctx) {
        fz_drop_display_list(ctx, dl);
        fz_drop_page(ctx, pg);
        if (saved) for (i = 0; i < nl; i++) pdf_enable_layer(ctx, s->pdf, i, saved[i]);
        free(saved);
    }
    fz_catch(ctx) err = 1;
    if (err) {
        raw_free(&r1); raw_free(&r2);
        return mk_fail_fz(s, ctx, MK_E_FORMAT, "CANNOT_READ", "text extraction failed");
    }
    t1 = mk_os_now_ms();
    t = index_build(&r1, page);
    if (t && alt_ran && r2.n >= 0 && !(flags & MK_TEXT_NO_ALT)) {
        alt = index_build(&r2, page);
        if (alt && same_chars(t, alt)) { tp_free_one(alt); alt = NULL; }
        t->alt = alt;
    }
    t2 = mk_os_now_ms();
    raw_free(&r1); raw_free(&r2);
    if (mk_stopped()) { mk_text_free(t); return mk_fail(s, MK_E_CANCELLED, "CANCELLED", "stopped"); }
    if (!t) return mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory while indexing page %d", page + 1);
    t->extract_ms = t1 - t0; t->index_ms = t2 - t1;
    t->alt_ran = alt_ran;
    if (tampered_tu) { t->unreliable = 1; t->unreliable_why |= MK_UNREL_TOUNICODE; if (t->alt) { t->alt->unreliable = 1; t->alt->unreliable_why |= MK_UNREL_TOUNICODE; } }
    if (t->picture && mk_ocr_have(s, page) && mk_ocr_no_text(s, page)) t->picture = 0;                 /* 1.1: a typed page whose pictures were read and show nothing: a coloured band */
    else if (t->picture && mk_ocr_have(s, page)) t->scanned = 1;        /* WP-2.7 (C50): a picture page that the person had read by OCR is searched and scanned through its OCR index, as a scan is */
    t->layers_forced = forced;
    t->loader_failed = mk_fonts_unavailable(s) > fonts0;
    if (t->alt) { t->alt->layers_forced = forced; t->alt->loader_failed = t->loader_failed; }
    *out = t;
    return MK_OK;
}

/* ====================================================================== ranges, quads, text */

typedef struct { float amin, amax, bmin, bmax, ux, uy, vx, vy; int open, row; } run_t;

static void run_add(run_t *r, const mk_char *c)
{
    const float *q = &c->quad.ulx;
    int k;
    if (!r->open) {
        float dx = c->quad.urx - c->quad.ulx, dy = c->quad.ury - c->quad.uly, d = sqrtf(dx * dx + dy * dy);
        r->ux = d > 1e-6f ? dx / d : 1.0f; r->uy = d > 1e-6f ? dy / d : 0.0f;
        r->vx = -r->uy; r->vy = r->ux;
        r->amin = r->bmin = 1e30f; r->amax = r->bmax = -1e30f;
        r->open = 1; r->row = c->row;
    }
    for (k = 0; k < 8; k += 2) {
        float a = q[k] * r->ux + q[k + 1] * r->uy, b = q[k] * r->vx + q[k + 1] * r->vy;
        r->amin = fminf3(r->amin, a); r->amax = fmaxf3(r->amax, a); r->bmin = fminf3(r->bmin, b); r->bmax = fmaxf3(r->bmax, b);
    }
}

static int run_flush(run_t *r, mk_quad **arr, int *n, int *cap)
{
    mk_quad *q;
    if (!r->open) return 0;
    if (*n == *cap) {
        int nc = *cap ? *cap * 2 : 4;
        mk_quad *na = (mk_quad *)realloc(*arr, (size_t)nc * sizeof **arr);
        if (!na) return -1;
        *arr = na; *cap = nc;
    }
    q = &(*arr)[(*n)++];
    q->ulx = r->amin * r->ux + r->bmin * r->vx; q->uly = r->amin * r->uy + r->bmin * r->vy;
    q->urx = r->amax * r->ux + r->bmin * r->vx; q->ury = r->amax * r->uy + r->bmin * r->vy;
    q->llx = r->amin * r->ux + r->bmax * r->vx; q->lly = r->amin * r->uy + r->bmax * r->vy;
    q->lrx = r->amax * r->ux + r->bmax * r->vx; q->lry = r->amax * r->uy + r->bmax * r->vy;
    r->open = 0;
    return 0;
}

int mk_text_quads(const mk_textpage *t, int nb, int ne, mk_quad **out)
{
    mk_quad *arr = NULL;
    int n = 0, cap = 0, i, k;
    run_t run;
    memset(&run, 0, sizeof run);
    *out = NULL;
    if (nb < 0) nb = 0;
    if (ne > t->n_norm) ne = t->n_norm;
    for (i = nb; i < ne; i++) {
        int s = t->norm_src[i];
        if (MK_IS_TOKEN(t->norm[i])) {                                  /* LB and GAP end a quad: characters are adjacent only on one row */
            if (run_flush(&run, &arr, &n, &cap) < 0) { free(arr); return -1; }
            continue;
        }
        if (s < 0) continue;
        for (k = s; k < s + t->norm_len[i] && k < t->n; k++) {
            if (run.open && t->ch[k].row != run.row && run_flush(&run, &arr, &n, &cap) < 0) { free(arr); return -1; }
            run_add(&run, &t->ch[k]);
        }
    }
    if (run_flush(&run, &arr, &n, &cap) < 0) { free(arr); return -1; }
    *out = arr;
    return n;
}

char *mk_text_range_norm(const mk_textpage *t, int nb, int ne)
{
    sbuf b = { NULL, 0, 0, 0 };
    int i;
    for (i = nb < 0 ? 0 : nb; i < ne && i < t->n_norm; i++) sb_cp(&b, t->norm[i]);
    return sb_take(&b);
}

char *mk_text_range_src(const mk_textpage *t, int nb, int ne)
{
    sbuf b = { NULL, 0, 0, 0 };
    int i, k;
    for (i = nb < 0 ? 0 : nb; i < ne && i < t->n_norm; i++) {
        if (MK_IS_TOKEN(t->norm[i])) { sb_cp(&b, t->norm[i]); continue; }
        if (t->norm_src[i] < 0) { sb_cp(&b, t->norm[i]); continue; }
        for (k = t->norm_src[i]; k < t->norm_src[i] + t->norm_len[i] && k < t->n; k++) sb_cp(&b, t->ch[k].cp);
    }
    return sb_take(&b);
}

/* WP-2.1, C#10 (SU#6625: copied Korean text loses its word spaces). A Korean PDF often has no space glyph between words: each word is a
 * positioned run, or the gap is a move inside a TJ array. MuPDF writes a synthetic space only after a character below U+0700
 * (stext-device.c, may_add_space), so Hangul words come out glued together and the stream above has no space there either. For the
 * COPY only, a space is written between two neighbouring characters of one row when nothing stands between them in the source and the
 * gap along the baseline is wider than 0.2 em. The stream that find, the scan and the verifier match on is not touched: a space there
 * would change what a name or a number matches, and the verifier must keep reading what the file holds. */
static int copy_gap(const mk_textpage *t, int a, int c)
{
    const mk_char *p, *q;
    float ux, uy, len, gap;
    if (a < 0 || c <= a || c >= t->n || c != a + 1) return 0;
    p = &t->ch[a]; q = &t->ch[c];
    if (p->row != q->row || (p->flags & MK_CH_SYNTHETIC) || (q->flags & MK_CH_SYNTHETIC) || is_space_cp(p->cp) || is_space_cp(q->cp)) return 0;
    ux = p->quad.urx - p->quad.ulx; uy = p->quad.ury - p->quad.uly;
    len = sqrtf(ux * ux + uy * uy);
    if (len <= 0.0f || q->size <= 0.0f) return 0;
    gap = ((q->quad.ulx - p->quad.urx) * ux + (q->quad.uly - p->quad.ury) * uy) / len;
    return gap > 0.2f * q->size;
}

char *mk_text_range_copy(const mk_textpage *t, int nb, int ne)
{
    sbuf b = { NULL, 0, 0, 0 };
    int i, k, prev = -1;                                   /* the last entry written that stands for source characters */
    for (i = nb < 0 ? 0 : nb; i < ne && i < t->n_norm; i++) {
        if (MK_IS_TOKEN(t->norm[i]) || t->norm_src[i] < 0) { sb_cp(&b, t->norm[i]); prev = -1; continue; }
        if (prev >= 0 && copy_gap(t, t->norm_src[prev] + t->norm_len[prev] - 1, t->norm_src[i])) sb_cp(&b, ' ');
        for (k = t->norm_src[i]; k < t->norm_src[i] + t->norm_len[i] && k < t->n; k++) sb_cp(&b, t->ch[k].cp);
        prev = i;
    }
    return sb_take(&b);
}

/* WP-2.3b (C38): the personal-data scan asks the same question as the copy above. Is a word space implied by position between stream entries i - 1 and i? Both stand for source
 * characters, neighbours on one row with nothing between them in the source, a gap along the baseline above 0.2 em (copy_gap, the rule of mk_text_range_copy). Reads the page; the
 * stream itself, the quads, find and the verifier are untouched, so a space is never written into what they match on (decision 0010). */
int mk_text_word_gap(const mk_textpage *t, int i)
{
    if (i <= 0 || i >= t->n_norm || MK_IS_TOKEN(t->norm[i]) || MK_IS_TOKEN(t->norm[i - 1]) || t->norm_src[i] < 0 || t->norm_src[i - 1] < 0) return 0;
    return copy_gap(t, t->norm_src[i - 1] + t->norm_len[i - 1] - 1, t->norm_src[i]);
}

int mk_text_warnings_json(const mk_textpage *t, mk_json_out *j)
{
    int n = 0;
    char en[160], ko[320];
    if (t->unreliable) {
        char why[48];
        why[0] = '\0';
        if (t->unreliable_why & MK_UNREL_UNMAPPED) strcat(why, "unmapped");
        if (t->unreliable_why & MK_UNREL_TOUNICODE) strcat(why, why[0] ? "+tounicode" : "tounicode");
        if (t->unreliable_why & MK_UNREL_SCRIPT_DIGITS) strcat(why, why[0] ? "+script_digits" : "script_digits");
        if (t->unreliable_why & MK_UNREL_UNMAPPED) snprintf(en, sizeof en, "Text mapping on page %d is broken.", t->page + 1);
        else snprintf(en, sizeof en, "Text on page %d may not read as it is drawn.", t->page + 1);
        snprintf(ko, sizeof ko, "%d쪽은 글자 정보가 깨져 있어 자동 탐지를 믿을 수 없습니다. 영역을 직접 지정하거나 쪽 전체를 이미지로 가리세요.", t->page + 1);
        mk_json_begin_object(j);
        mk_json_kstr(j, "code", "TEXT_UNRELIABLE");
        mk_json_kint(j, "page", t->page + 1);
        mk_json_kstr(j, "reason", why);
        mk_json_knum(j, "ratio", floor((double)t->unmapped_ratio * 10000.0 + 0.5) / 10000.0);
        mk_json_kint(j, "unmapped", t->unmapped);
        mk_json_kint(j, "characters", t->countable);
        mk_json_kstr(j, "message", en);
        mk_json_kstr(j, "message_ko", ko);
        mk_json_end_object(j);
        n++;
    }
    if (t->scanned) {
        snprintf(en, sizeof en, "Page %d is a scan or a picture. Mark areas by hand.", t->page + 1);
        snprintf(ko, sizeof ko, "%d쪽은 스캔이나 그림입니다. 글자를 자동으로 찾을 수 없으니 영역을 직접 지정하세요.", t->page + 1);
        mk_json_begin_object(j);
        mk_json_kstr(j, "code", "SCANNED_PAGE");
        mk_json_kint(j, "page", t->page + 1);
        mk_json_knum(j, "image_cover", floor((double)t->image_cover * 10000.0 + 0.5) / 10000.0);
        mk_json_kint(j, "visible_chars", t->visible_chars);
        mk_json_kbool(j, "drawn", t->drawn);
        mk_json_kstr(j, "message", en);
        mk_json_kstr(j, "message_ko", ko);
        mk_json_end_object(j);
        n++;
    } else if (t->picture) {                                                /* 1.0.1: only the window said this */
        snprintf(en, sizeof en, "Page %d has a picture. Text inside the picture may have been missed: read it by OCR or mark areas by hand.", t->page + 1);
        snprintf(ko, sizeof ko, "%d쪽에는 그림이 있습니다. 그림 속 글자는 찾지 못했을 수 있습니다. 글자 인식으로 읽거나 영역을 직접 지정하세요.", t->page + 1);
        mk_json_begin_object(j);
        mk_json_kstr(j, "code", "PICTURE_PAGE");
        mk_json_kint(j, "page", t->page + 1);
        mk_json_knum(j, "image_cover", floor((double)t->image_cover * 10000.0 + 0.5) / 10000.0);
        mk_json_kint(j, "visible_chars", t->visible_chars);
        mk_json_kstr(j, "message", en);
        mk_json_kstr(j, "message_ko", ko);
        mk_json_end_object(j);
        n++;
    }
    return n;
}

/* ====================================================================== search */

static int is_word_cp(uint32_t c)
{
    if (MK_IS_TOKEN(c)) return 0;
    if (c < 0x80) return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
    return (c >= 0xC0 && c <= 0x24F && c != 0xD7 && c != 0xF7) || (c >= 0x370 && c <= 0x4FF) || (c >= 0x1100 && c <= 0x11FF) ||
           (c >= 0x3040 && c <= 0x30FA) || (c >= 0x3130 && c <= 0x318F) || (c >= 0x4E00 && c <= 0x9FFF) || (c >= 0xAC00 && c <= 0xD7A3);
}

/* 1.0.2: a space that is not in the document but was read out of a gap between a digit or Latin letter and a Hangul syllable. Word processors set the two apart by a
 * fraction of an em ("36 개월" is typed "36개월"). */
static int is_script_gap(const mk_textpage *t, int i)
{
    uint32_t a, b;
    int k;
    if (i <= 0 || i + 1 >= t->n_norm || t->norm[i] != ' ') return 0;
    if (t->norm_src[i] >= 0) for (k = t->norm_src[i]; k < t->norm_src[i] + t->norm_len[i]; k++) if (!(t->ch[k].flags & MK_CH_SYNTHETIC)) return 0;
    a = t->norm[i - 1]; b = t->norm[i + 1];
    return is_word_cp(a) && is_word_cp(b) && ((a < 0x80 && b >= 0xAC00 && b <= 0xD7A3) || (b < 0x80 && a >= 0xAC00 && a <= 0xD7A3));
}

/* MK_FIND_LOOSE is the verifier's rule (vpat_make and vpat_at, mk_verify.c): the needle loses its spaces, dashes and dots, and sep[j] says that one stood before character j. Returns the new
 * length. A picture shows why: "010-1234-0013" is read as "010 1234 0013", and what the verifier finds there must be found here as well. */
static int drop_separators(mk_norm *nn, int m, unsigned char *sep)
{
    int i, k = 0, was = 0;
    for (i = 0; i < m; i++) {
        uint32_t c = nn->lc[i];
        if (c == ' ' || c == '-' || c == '.') { was = 1; continue; }
        nn->cp[k] = nn->cp[i]; nn->lc[k] = c; sep[k] = (unsigned char)(was && k > 0); was = 0; k++;
    }
    return k;
}

/* What may stand before the next character nd[j] of such a needle. Returns the place after it. */
static int skip_loose(const uint32_t *hay, int nh, int i, const uint32_t *nd, int j, int sep)
{
    int k = i, dash = sep || (nd[j - 1] >= '0' && nd[j - 1] <= '9' && nd[j] >= '0' && nd[j] <= '9');
    while (k < nh && hay[k] != nd[j] && (hay[k] == ' ' || hay[k] == MK_TOK_LB || hay[k] == MK_TOK_GAP || (dash && (hay[k] == '-' || hay[k] == '.')))) k++;
    return k;
}

/* One match attempt at stream position i. LB is transparent; a needle space eats one or more of space, LB and GAP. joined: is_script_gap is transparent too. sep: MK_FIND_LOOSE, else NULL. */
static int match_at(const mk_textpage *t, const uint32_t *hay, int nh, int i, const uint32_t *nd, int m, int flags, const unsigned char *sep, int *end)
{
    const int joined = (flags & MK_SEARCH_JOINED) != 0;
    int j = 0;
    while (j < m) {
        if (nd[j] == ' ') {
            int k = 0;
            while (i < nh && (hay[i] == ' ' || hay[i] == MK_TOK_LB || hay[i] == MK_TOK_GAP)) { i++; k++; }
            if (k == 0) return 0;
        } else {
            if (sep && j > 0) i = skip_loose(hay, nh, i, nd, j, sep[j]);
            while (i < nh && (hay[i] == MK_TOK_LB || (joined && j > 0 && is_script_gap(t, i)))) i++;
            if (i >= nh || hay[i] != nd[j]) return 0;
            i++;
        }
        j++;
    }
    *end = i;
    return 1;
}

int mk_text_search(const mk_textpage *t, const char *needle, int flags, mk_span *out, int max)
{
    mk_norm nn;
    const uint32_t *hay, *nd;
    unsigned char *sep = NULL;
    int i = 0, cnt = 0, m;
    mk_norm_init(&nn);
    if (!needle || mk_norm_utf8(&nn, needle) < 0) { mk_norm_free(&nn); return -1; }
    m = nn.n;
    while (m > 0 && nn.cp[m - 1] == ' ') m--;                          /* leading spaces never enter the stream; trim the trailing ones */
    if (m > 0 && (flags & MK_FIND_LOOSE)) {
        if (!(sep = (unsigned char *)malloc((size_t)m))) { mk_norm_free(&nn); return -1; }
        m = drop_separators(&nn, m, sep);
    }
    if (m == 0) { free(sep); mk_norm_free(&nn); return 0; }
    hay = (flags & MK_FIND_CASE) ? t->norm : t->norm_lc;
    nd = (flags & MK_FIND_CASE) ? nn.cp : nn.lc;
    while (i < t->n_norm && cnt < max) {
        int e;
        if (hay[i] != nd[0] || !match_at(t, hay, t->n_norm, i, nd, m, flags, sep, &e)) { i++; continue; }
        if ((flags & MK_FIND_WORD) && ((i > 0 && is_word_cp(hay[i - 1]) && is_word_cp(hay[i])) || (e < t->n_norm && is_word_cp(hay[e]) && is_word_cp(hay[e - 1])))) { i++; continue; }
        out[cnt].begin = i; out[cnt].end = e; cnt++;
        i = e;
    }
    free(sep);
    mk_norm_free(&nn);
    return cnt;
}

/* ====================================================================== find: hits */

void mk_text_hits_free(mk_hit *hits, int n)
{
    int i;
    if (!hits) return;
    for (i = 0; i < n; i++) {
        free(hits[i].quads); free(hits[i].mask); free(hits[i].text); free(hits[i].normalized); free(hits[i].context);
        memset(&hits[i], 0, sizeof hits[i]);
    }
}

/* Fills one hit for the span: exact quads, the text as extracted, the normalised text and 30 characters of context. */
int mk_text_hit_from_span(const mk_textpage *t, mk_span sp, mk_hit *h)
{
    mk_span none = { 0, 0 };
    return mk_text_hit_from_spans(t, sp, none, h);
}

/* a, a line break and b in one string; both are freed */
static char *two_lines(char *a, char *b)
{
    sbuf s = { NULL, 0, 0, 0 };
    if (a && b) { sb_put(&s, a, strlen(a)); sb_put(&s, "\n", 1); sb_put(&s, b, strlen(b)); }
    else s.oom = 1;
    free(a); free(b);
    return sb_take(&s);
}

int mk_text_hit_from_spans(const mk_textpage *t, mk_span sp, mk_span more, mk_hit *h)
{
    mk_quad *q = NULL;
    int nq = mk_text_quads(t, sp.begin, sp.end, &q), i, k, lb = 0, inv = 0, ocr = 0;
    sbuf ctx = { NULL, 0, 0, 0 };
    memset(h, 0, sizeof *h);
    if (nq < 0) return -1;
    h->type = MK_PII_CUSTOM; h->page = t->page; h->location = MK_LOC_PAGE;
    h->n_quads = nq; h->quads = q;
    h->mask = (mk_quad *)malloc((size_t)(nq ? nq : 1) * sizeof *q);
    if (!h->mask) { free(q); memset(h, 0, sizeof *h); return -1; }
    memcpy(h->mask, q, (size_t)nq * sizeof *q);
    h->n_mask = nq;
    h->text = mk_text_range_src(t, sp.begin, sp.end);
    h->normalized = mk_text_range_norm(t, sp.begin, sp.end);
    if (more.end > more.begin) {
        mk_quad *q2 = NULL, *nq1, *nm1;
        int n2 = mk_text_quads(t, more.begin, more.end, &q2);
        nq1 = n2 < 0 ? NULL : (mk_quad *)realloc(h->quads, (size_t)(nq + n2 + 1) * sizeof *q);
        if (nq1) h->quads = nq1;
        nm1 = nq1 ? (mk_quad *)realloc(h->mask, (size_t)(nq + n2 + 1) * sizeof *q) : NULL;
        if (nm1) h->mask = nm1;
        if (!nm1) { free(q2); mk_text_hits_free(h, 1); return -1; }
        if (n2) { memcpy(nq1 + nq, q2, (size_t)n2 * sizeof *q); memcpy(nm1 + nq, q2, (size_t)n2 * sizeof *q); }
        free(q2);
        h->n_quads = h->n_mask = nq + n2;
        h->text = two_lines(h->text, mk_text_range_src(t, more.begin, more.end));
        h->normalized = two_lines(h->normalized, mk_text_range_norm(t, more.begin, more.end));
        lb = 1;
    }
    for (i = sp.begin; i < sp.end; i++) {
        if (t->norm[i] == MK_TOK_LB) lb = 1;
        if (t->norm_src[i] >= 0) for (k = t->norm_src[i]; k < t->norm_src[i] + t->norm_len[i]; k++) { if (t->ch[k].flags & MK_CH_INVISIBLE) inv = 1; if (t->ch[k].flags & MK_CH_OCR) ocr = 1; }
    }
    for (i = sp.begin - 30 < 0 ? 0 : sp.begin - 30; i < sp.begin; i++) sb_cp(&ctx, MK_IS_TOKEN(t->norm[i]) ? ' ' : t->norm[i]);
    sb_put(&ctx, "[", 1);
    for (i = sp.begin; i < sp.end; i++) sb_cp(&ctx, MK_IS_TOKEN(t->norm[i]) ? ' ' : t->norm[i]);
    if (more.end > more.begin) sb_put(&ctx, " ", 1);
    for (i = more.begin; i < more.end; i++) sb_cp(&ctx, MK_IS_TOKEN(t->norm[i]) ? ' ' : t->norm[i]);
    sb_put(&ctx, "]", 1);
    for (i = sp.end; i < sp.end + 30 && i < t->n_norm; i++) if (t->norm[i] != MK_TOK_PAGE_END) sb_cp(&ctx, MK_IS_TOKEN(t->norm[i]) ? ' ' : t->norm[i]);
    h->context = sb_take(&ctx);
    h->conf = MK_CONF_HIGH; h->score = 1.0f; h->rule = "find"; h->checked = 1;
    h->flags = (lb ? MK_HIT_CROSSLINE : 0u) | (inv ? MK_HIT_INVISIBLE_TEXT : 0u) | (ocr ? (unsigned)MK_HIT_FROM_IMAGE : 0u);
    if (!h->text || !h->normalized || !h->context) { mk_text_hits_free(h, 1); return -1; }
    return 0;
}

static void hit_box(const mk_hit *h, float *x0, float *y0, float *x1, float *y1)
{
    int i, k;
    *x0 = *y0 = 1e30f; *x1 = *y1 = -1e30f;
    for (i = 0; i < h->n_quads; i++) {
        const float *q = &h->quads[i].ulx;
        for (k = 0; k < 8; k += 2) { *x0 = fminf3(*x0, q[k]); *x1 = fmaxf3(*x1, q[k]); *y0 = fminf3(*y0, q[k + 1]); *y1 = fmaxf3(*y1, q[k + 1]); }
    }
}

/* The two passes find the same text twice (design 5.2: "merged by quad overlap"): the second hit is dropped when its box overlaps
 * a hit of the first pass by at least half of the smaller box, boxes grown by 1 pt so that zero-width ActualText quads count. */
static int overlaps_any(const mk_hit *hs, int n, const mk_hit *h)
{
    float ax0, ay0, ax1, ay1, bx0, by0, bx1, by1;
    int i;
    hit_box(h, &ax0, &ay0, &ax1, &ay1);
    ax0 -= 1; ay0 -= 1; ax1 += 1; ay1 += 1;
    for (i = 0; i < n; i++) {
        float ix, iy, area_a = (ax1 - ax0) * (ay1 - ay0), area_b;
        if (hs[i].page != h->page) continue;
        hit_box(&hs[i], &bx0, &by0, &bx1, &by1);
        bx0 -= 1; by0 -= 1; bx1 += 1; by1 += 1;
        ix = fminf3(ax1, bx1) - fmaxf3(ax0, bx0); iy = fminf3(ay1, by1) - fmaxf3(ay0, by0);
        area_b = (bx1 - bx0) * (by1 - by0);
        if (ix > 0 && iy > 0 && ix * iy >= 0.5f * (area_a < area_b ? area_a : area_b)) return 1;
    }
    return 0;
}

/* Appends the hits of one page (both passes) to *hits, but for those that lie on a hit from `base` on. Returns 0, or -1 when out of memory. */
static int find_in_page(const mk_textpage *t, const char *needle, int flags, mk_hit **hits, int *n, int *cap, int base)
{
    mk_span *sp;
    int pass, i, first = *n;
    for (pass = 0; pass < 2; pass++) {
        const mk_textpage *p = pass == 0 ? t : t->alt;
        int cnt;
        if (!p) continue;
        sp = (mk_span *)malloc(((size_t)p->n_norm + 1) * sizeof *sp);
        if (!sp) return -1;
        cnt = mk_text_search(p, needle, flags, sp, p->n_norm + 1);
        for (i = 0; i < cnt; i++) {
            mk_hit h;
            if (mk_text_hit_from_span(p, sp[i], &h) < 0) { free(sp); return -1; }
            if ((pass == 1 && overlaps_any(*hits + base, *n - base, &h)) || (pass == 0 && first > base && overlaps_any(*hits + base, first - base, &h))) { mk_text_hits_free(&h, 1); continue; }
            if (*n == *cap) {
                int nc = *cap ? *cap * 2 : 16;
                mk_hit *nh = (mk_hit *)realloc(*hits, (size_t)nc * sizeof **hits);
                if (!nh) { mk_text_hits_free(&h, 1); free(sp); return -1; }
                *hits = nh; *cap = nc;
            }
            h.id = *n;
            (*hits)[(*n)++] = h;
        }
        free(sp);
    }
    return 0;
}

int mk_text_find_in_page(const mk_textpage *t, const char *needle, int flags, mk_hit **hits, int *n, int *cap) { return find_in_page(t, needle, flags, hits, n, cap, *n); }

/* One page, everything that can be read on it: a scan that was recognised is searched through every reading of it too. A machine puts the spaces of a scan where it sees gaps and takes a dash for a
 * space, so what was read (here, or by whoever made the text layer of a scan) is searched by the verifier's rule: typed text that the check would find is found and marked in the first place. */
int mk_text_find_on(mk_session *s, int page, const mk_textpage *t, const char *needle, int flags, mk_hit **hits, int *n, int *cap)
{
    int k, base = *n, bad = 0;
    for (k = 0; k < MK_OCR_READS && !bad && t->scanned; k++) {                    /* WP-2.5: a scan that was recognised is searched through its OCR index (1.1: through every reading of it); 1.0.1: and through the text that lies under the picture */
        mk_textpage *oc = mk_ocr_cached_text(s, page, k, t, &bad);
        bad |= oc && find_in_page(oc, needle, flags | MK_FIND_LOOSE, hits, n, cap, base) < 0;
        mk_text_free(oc);
    }
    return bad || find_in_page(t, needle, t->scanned && !t->picture ? flags | MK_FIND_LOOSE : flags, hits, n, cap, base) < 0 ? -1 : 0;
}

mk_status mk_text_over(mk_session *s, int page, mk_textpage **out)
{
    fz_context *ctx;
    fz_page *pg = NULL;
    fz_stext_page *st = NULL;
    fz_device *dev = NULL;
    raw_t r;
    int err = 0;
    if (!out) return MK_E_ARG;
    *out = NULL;
    if (!s || page < 0 || page >= mk_page_count(s)) return MK_E_ARG;
    if (!s->pdf) return MK_OK;
    ctx = s->ctx;
    memset(&r, 0, sizeof r);
    fz_var(pg); fz_var(st); fz_var(dev);
    fz_try(ctx) {
        pg = fz_load_page(ctx, s->doc, page);
        if (pdf_first_annot(ctx, (pdf_page *)pg) || pdf_first_widget(ctx, (pdf_page *)pg)) {
            fz_stext_options opts;
            fz_rect box = fz_bound_page(ctx, pg);
            r.x0 = box.x0; r.y0 = box.y0; r.w = box.x1 - box.x0; r.h = box.y1 - box.y0;
            fz_init_stext_options(ctx, &opts);
            opts.flags = STEXT_FLAGS_PASS;
            st = fz_new_stext_page(ctx, box);
            dev = fz_new_stext_device(ctx, st, &opts);
            fz_run_page_annots(ctx, pg, dev, fz_identity, mk_ck());
            fz_run_page_widgets(ctx, pg, dev, fz_identity, mk_ck());
            fz_close_device(ctx, dev);
            mk_stop_check(ctx);
            raw_collect(ctx, st, &r);
            raw_dedupe(&r);
        }
    }
    fz_always(ctx) { fz_drop_device(ctx, dev); fz_drop_stext_page(ctx, st); fz_drop_page(ctx, pg); }
    fz_catch(ctx) err = 1;
    if (err) { raw_free(&r); return mk_fail_fz(s, ctx, MK_E_FORMAT, "CANNOT_READ", "the text of the comments and form fields could not be read"); }
    if (r.n > 0 && !(*out = index_build(&r, page))) { raw_free(&r); return mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory while indexing page %d", page + 1); }
    raw_free(&r);
    if (*out) (*out)->scanned = (*out)->picture = 0;                             /* the page underneath is judged by itself */
    return MK_OK;
}

/* The hits of one page: in the page, and with the flags of the find bar in what lies over it as well. */
mk_status mk_text_find_shown(mk_session *s, int page, const char *needle, int flags, mk_hit **hits, int *n, int *cap)
{
    int both = MK_FIND_DISPLAYED | MK_FIND_NO_ALT;
    mk_textpage *t = NULL;
    mk_status st = mk_text_page(s, page, ((flags & MK_FIND_DISPLAYED) ? MK_TEXT_DISPLAYED : 0) | ((flags & MK_FIND_NO_ALT) ? MK_TEXT_NO_ALT : 0), &t);
    if (st != MK_OK) return st;
    if (mk_text_find_on(s, page, t, needle, flags, hits, n, cap) < 0) st = mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory in find");
    mk_text_free(t);
    if (st != MK_OK || (flags & both) != both) return st;
    if (mk_text_over(s, page, &t) != MK_OK) return mk_stopped() ? mk_fail(s, MK_E_CANCELLED, "CANCELLED", "stopped") : MK_OK;      /* the page itself was searched */
    if (t && find_in_page(t, needle, flags, hits, n, cap, *n) < 0) st = mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory in find");
    mk_text_free(t);
    return st;
}

mk_status mk_text_find(mk_session *s, const char *needle, int flags, int from_page, mk_hit *out, int max, int *n, mk_progress *p)
{
    mk_hit *hits = NULL;
    int nh = 0, cap = 0, pg, pages;
    mk_status st = MK_OK;
    if (n) *n = 0;
    if (!s || !needle || !out || !n || max < 0) return MK_E_ARG;
    pages = mk_page_count(s);
    if (from_page < 0 || from_page > pages) return mk_fail(s, MK_E_ARG, "PAGE_RANGE", "page %d is outside the document (%d pages)", from_page + 1, pages);
    if (p) { p->progress = 0; p->progress_max = pages - from_page; }
    for (pg = from_page; pg < pages && nh < max; pg++) {
        if (p && p->abort) { st = mk_fail(s, MK_E_CANCELLED, "CANCELLED", "the search was cancelled"); break; }
        if ((st = mk_text_find_shown(s, pg, needle, flags, &hits, &nh, &cap)) != MK_OK) break;
        if (p) p->progress = pg - from_page + 1;
    }
    /* design 5.1 rule: read the pages first, then require the fonts, before any count is reported */
    if (st == MK_OK) st = mk_fonts_require(s);
    if (st == MK_OK) {
        *n = nh < max ? nh : max;
        memcpy(out, hits, (size_t)*n * sizeof *out);
        if (nh > *n) mk_text_hits_free(hits + *n, nh - *n);
    } else mk_text_hits_free(hits, nh);
    free(hits);
    return st;
}
