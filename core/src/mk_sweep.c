/* mk_sweep.c: the sweep (WP-2.2, adversarial round; core.h "WP-2.2 addition").
 *
 * The marks remove text from the pages, the clean-up and the sanitise step remove the places that 5.5 names. A confirmed string can still sit in a place that nobody listed: a private
 * key of a page, a dictionary under the catalogue, rich text of an annotation, a layer name, a field default, a page-label prefix, an object that nothing points to. The verifier
 * (V3) reads every string object of the saved file, so such a string is a refused save with no way out. The sweep is the way out, in one place: every object of the file that is not
 * a content stream is read (the trailer, then each indirect object, dictionaries and arrays at any depth), every string that holds a confirmed string is rewritten with each
 * occurrence replaced by "***", and nothing else about it changes. Occurrences are found by the verifier's own find (mk_pfind: spaces, hyphens and dots between digits, width, NFD),
 * in the decoded text of the string (PDFDocEncoding, UTF-16BE with a byte order mark or without one), so what V3 would report is what is rewritten; the range, not the whole string,
 * is replaced, so an XML string (an annotation's /RC) stays well formed. Where only the words of a rich text hold it (a tag stands inside the number), or it is a stream, the key is deleted (1.0.1).
 *
 * Kept by choice. An occurrence that lies in a kept entry outside the pages (the plan's kept list: the person unchecked it) is left, one entry for one occurrence, as V3 does.
 * Named destinations. A destination whose name holds a confirmed string is dropped, never renamed in place (the name tree is sorted): first every link, bookmark and action that named it
 * (/Dest or /D equal to the name, anywhere in the file) is given the explicit destination, then the pair leaves the tree and the /Limits are rebuilt. Both forms are handled: the name tree
 * of /Names /Dests (strings) and the old /Dests dictionary (names). A destination that cannot be resolved is left; V3 then refuses the save.
 * Font names. /BaseFont, /FontName and /Name of a font whose program is embedded are replaced (the subset prefix stays); a non-embedded font cannot be renamed (the name selects a system
 * font), so it stays and V3 refuses the save.
 * Not touched: content streams and every other stream (XMP, files, scripts and XFA keep their own handling), the trailer's /ID, encryption dictionaries and signature dictionaries. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_redact.h"
#include "mk_verify.h"
#include "mk_text.h"

#define REPL "***"
#define MAXSPAN 32                      /* what fits on the stack; a string with more occurrences gets a larger list (1.0.1) */

enum { SW_NONE, SW_INFO, SW_OUTLINE, SW_ANNOT, SW_FIELD, SW_ATTACH, SW_CATALOG, SW_PAGE, SW_PART /* and the keys of mk_field_key: a text of a field that is an object of its own (1.1) */ };

typedef struct {
    fz_context *ctx;
    pdf_document *doc;
    mk_pfind *f;
    mk_sweep_stats *st;
    const struct mk_verify_plan *pl;
    unsigned char *kused;
    unsigned char *roles; int nroles;
    const char *const *strings; int n;   /* what has to go, as the caller gave it */
} sw;

static void sw_mark(sw *s, pdf_obj *o, int role)
{
    int num;
    if (!o || !pdf_is_indirect(s->ctx, o)) return;
    num = pdf_to_num(s->ctx, o);
    if (num > 0 && num < s->nroles && s->roles[num] == SW_NONE) s->roles[num] = (unsigned char)role;
}

static void sw_walk_outline(sw *s, pdf_obj *it, int depth)
{
    int guard = 0;
    while (it && !pdf_is_null(s->ctx, it) && guard++ < 100000) {
        int num = pdf_to_num(s->ctx, it);
        if (num > 0 && num < s->nroles) { if (s->roles[num] == SW_OUTLINE) return; s->roles[num] = SW_OUTLINE; }
        if (depth < 40) sw_walk_outline(s, pdf_dict_get(s->ctx, it, PDF_NAME(First)), depth + 1);
        it = pdf_dict_get(s->ctx, it, PDF_NAME(Next));
    }
}

static void sw_field_part(fz_context *ctx, void *arg, int key, pdf_obj *part) { (void)ctx; sw_mark((sw *)arg, part, SW_PART + key); }

static void sw_walk_fields(sw *s, pdf_obj *f, int depth)
{
    int i, n;
    pdf_obj *kids;
    if (!f || depth > 30) return;
    sw_mark(s, f, SW_FIELD);
    mk_field_parts(s->ctx, f, sw_field_part, s);
    kids = pdf_dict_get(s->ctx, f, PDF_NAME(Kids));
    n = pdf_array_len(s->ctx, kids);
    for (i = 0; i < n; i++) sw_walk_fields(s, pdf_array_get(s->ctx, kids, i), depth + 1);
}

static void sw_walk_names(sw *s, pdf_obj *node, int depth)
{
    int i, n;
    if (!node || depth > 20) return;
    n = pdf_array_len(s->ctx, pdf_dict_get(s->ctx, node, PDF_NAME(Names)));
    for (i = 1; i < n; i += 2) {
        pdf_obj *fs = pdf_array_get(s->ctx, pdf_dict_get(s->ctx, node, PDF_NAME(Names)), i);
        sw_mark(s, fs, SW_ATTACH);
    }
    n = pdf_array_len(s->ctx, pdf_dict_get(s->ctx, node, PDF_NAME(Kids)));
    for (i = 0; i < n; i++) sw_walk_names(s, pdf_array_get(s->ctx, pdf_dict_get(s->ctx, node, PDF_NAME(Kids)), i), depth + 1);
}

static void sw_build_roles(sw *s)
{
    fz_context *ctx = s->ctx;
    pdf_document *doc = s->doc;
    pdf_obj *tr = pdf_trailer(ctx, doc), *root = pdf_dict_get(ctx, tr, PDF_NAME(Root));
    int np = pdf_count_pages(ctx, doc), i, k;
    s->nroles = pdf_xref_len(ctx, doc);
    s->roles = (unsigned char *)calloc((size_t)s->nroles + 1, 1);
    if (!s->roles) return;
    sw_mark(s, pdf_dict_get(ctx, tr, PDF_NAME(Info)), SW_INFO);
    sw_mark(s, pdf_dict_get(ctx, tr, PDF_NAME(Root)), SW_CATALOG);
    sw_walk_outline(s, pdf_dict_getl(ctx, root, PDF_NAME(Outlines), PDF_NAME(First), NULL), 0);
    {
        pdf_obj *fl = pdf_dict_getl(ctx, root, PDF_NAME(AcroForm), PDF_NAME(Fields), NULL);
        for (i = 0; i < pdf_array_len(ctx, fl); i++) sw_walk_fields(s, pdf_array_get(ctx, fl, i), 0);
    }
    sw_walk_names(s, pdf_dict_getl(ctx, root, PDF_NAME(Names), PDF_NAME(EmbeddedFiles), NULL), 0);
    for (i = 0; i < np; i++) {
        pdf_obj *po = pdf_lookup_page_obj(ctx, doc, i), *an = pdf_dict_get(ctx, po, PDF_NAME(Annots));
        sw_mark(s, po, SW_PAGE);
        for (k = 0; k < pdf_array_len(ctx, an); k++) {
            pdf_obj *a = pdf_array_get(ctx, an, k);
            sw_mark(s, a, SW_ANNOT);
            sw_mark(s, pdf_dict_get(ctx, a, PDF_NAME(FS)), SW_ATTACH);
        }
    }
}

static const char *sw_role_prefix(int role)
{
    switch (role) {
    case SW_INFO:    return "document information";
    case SW_OUTLINE: return "bookmark";
    case SW_ANNOT:   return "annotation";
    case SW_FIELD:   return "form field";
    case SW_ATTACH:  return "attachment";
    case SW_CATALOG: return "document catalogue";
    case SW_PAGE:    return "page dictionary";
    default:         return "object";
    }
}

static void sw_site_str(int role, const char *kp, char *out, size_t cap)
{
    const char *tail = kp ? strrchr(kp, '/') : NULL;
    if (kp && strstr(kp, "/PageLabels")) { snprintf(out, cap, "page label prefix"); return; }
    if (kp && strstr(kp, "/EmbeddedFiles")) { snprintf(out, cap, "attachment %s", tail ? tail + 1 : ""); return; }
    if (role >= SW_PART) { snprintf(out, cap, "form field /%s%s", mk_field_key(role - SW_PART), tail ? tail : ""); return; }
    snprintf(out, cap, "%s%s%s", sw_role_prefix(role), tail ? " " : "", tail ? tail : "");
}

/* ------------------------------------------------------------------ the strings of a string object */

/* UTF-16BE without a byte order mark, as UTF-8; NULL unless every unit is a character (no lone surrogate), the length is even and at least four bytes. */
static char *utf16be_to_utf8(const unsigned char *b, size_t n)
{
    char *out = (char *)malloc(n * 2 + 4);
    size_t i, k = 0;
    if (!out || n < 4 || n % 2) { free(out); return NULL; }
    for (i = 0; i < n; i += 2) {
        unsigned u = (unsigned)(b[i] << 8 | b[i + 1]);
        uint32_t cp = u;
        if (u >= 0xD800 && u < 0xDC00) {
            unsigned lo;
            if (i + 3 >= n) { free(out); return NULL; }
            lo = (unsigned)(b[i + 2] << 8 | b[i + 3]);
            if (lo < 0xDC00 || lo > 0xDFFF) { free(out); return NULL; }
            cp = 0x10000u + ((u - 0xD800u) << 10) + (lo - 0xDC00u);
            i += 2;
        } else if (u >= 0xDC00 && u <= 0xDFFF) { free(out); return NULL; }
        if (cp == 0) { free(out); return NULL; }
        k += (size_t)mk_utf8_put(out + k, cp);
    }
    out[k] = '\0';
    return out;
}

static size_t utf8_to_utf16be(const char *s, unsigned char *out)
{
    size_t k = 0;
    const char *p = s;
    while (*p) {
        uint32_t cp = mk_utf8_next(&p);
        if (cp >= 0x10000u) {
            uint32_t x = cp - 0x10000u;
            unsigned hi = 0xD800u + (x >> 10), lo = 0xDC00u + (x & 0x3FFu);
            out[k++] = (unsigned char)(hi >> 8); out[k++] = (unsigned char)hi; out[k++] = (unsigned char)(lo >> 8); out[k++] = (unsigned char)lo;
        } else { out[k++] = (unsigned char)(cp >> 8); out[k++] = (unsigned char)cp; }
    }
    return k;
}

/* An occurrence of target tg at this place is one that the person left on purpose: the kept entry is used up. */
static int excused_by(sw *s, int tg, const char *site)
{
    int k;
    if (!s->pl || !s->kused) return 0;
    for (k = 0; k < s->pl->n_kept; k++) {
        if (s->kused[k] || s->pl->kept[k].page >= 0 || !s->pl->kept[k].text) continue;
        if (!mk_vp_kept_matches_place(&s->pl->kept[k], -1, site)) continue;
        if (mk_pfind_excuses(s->f, tg, s->pl->kept[k].text)) { s->kused[k] = 1; return 1; }
    }
    return 0;
}

/* t with the occurrences found in one view replaced (the plain text, or its percent, entity or script decoding: mk_dec.c); a range of the decoded text is mapped back to the range of
 * t that produced it and replaced by the stars in that view's encoding. An occurrence that a kept entry covers stays (and uses the entry up). malloc'd, NULL when nothing changed. */
static char *replace_view(sw *s, const char *t, int kind, const char *site, int *changed)
{
    int b0[MAXSPAN], e0[MAXSPAN], tg0[MAXSPAN], *b = b0, *e = e0, *tg = tg0, *more = NULL, cap = MAXSPAN, n, i;
    mk_dec d;
    const char *v = t, *stars = kind ? mk_dec_stars(kind) : REPL;
    char *out;
    size_t w = 0, at = 0, sl = strlen(stars);
    *changed = 0;
    memset(&d, 0, sizeof d);
    if (kind && mk_dec_run(kind, t, &d) <= 0) return NULL;
    if (kind) v = d.s;
    while ((n = mk_pfind_spans(s->f, v, b, e, tg, cap)) == cap) {                                       /* the list may have ended there */
        int *m2 = (int *)realloc(more, (size_t)cap * 8 * 3 * sizeof *m2);
        if (!m2) break;
        more = m2; cap *= 8; b = more; e = more + cap; tg = more + 2 * cap;
    }
    out = n > 0 ? (char *)malloc(strlen(t) + (size_t)n * sl + 1) : NULL;
    for (i = 0; out && i < n; i++) {
        int sb = kind ? d.b[b[i]] : b[i], se = kind ? d.e[e[i] - 1] : e[i];
        if (excused_by(s, tg[i], site)) continue;
        if (i > 0 && *changed && (size_t)sb < at) { if ((size_t)se > at) at = (size_t)se; (*changed)++; continue; }          /* it begins inside the one that was just replaced: the same stars stand for both */
        memcpy(out + w, t + at, (size_t)sb - at); w += (size_t)sb - at;
        memcpy(out + w, stars, sl); w += sl;
        at = (size_t)se;
        (*changed)++;
    }
    if (kind) mk_dec_free(&d);
    free(more);
    if (!out) return NULL;
    memcpy(out + w, t + at, strlen(t + at) + 1);
    if (!*changed) { free(out); return NULL; }
    return out;
}

/* t read plainly and then through every decoding, each on the result of the one before. malloc'd, NULL when nothing changed; *changed counts the occurrences. */
static char *replace_spans(sw *s, const char *t, const char *site, int *changed)
{
    char *cur = (char *)malloc(strlen(t) + 1);
    int kind, total = 0, c;
    *changed = 0;
    if (!cur) return NULL;
    strcpy(cur, t);
    for (kind = MK_DEC_NONE; kind < MK_DEC_KINDS; kind++) {
        char *r = replace_view(s, cur, kind, site, &c);
        if (r) { free(cur); cur = r; total += c; }
    }
    if (!total) { free(cur); return NULL; }
    *changed = total;
    return cur;
}

/* A replacement for the string object o when it holds a confirmed string (the caller owns it), else NULL. */
static pdf_obj *rewrite_string(sw *s, pdf_obj *o, const char *site)
{
    fz_context *ctx = s->ctx;
    const unsigned char *raw = (const unsigned char *)pdf_to_str_buf(ctx, o);
    size_t rl = pdf_to_str_len(ctx, o);
    const char *t = pdf_to_text_string(ctx, o);
    int changed = 0;
    char *r = t && t[0] ? replace_spans(s, t, site, &changed) : NULL;
    pdf_obj *nw = NULL;
    if (r) { nw = pdf_new_text_string(ctx, r); free(r); s->st->strings += changed; return nw; }
    if (rl >= 4 && rl % 2 == 0 && !(raw[0] == 0xFE && raw[1] == 0xFF) && !(raw[0] == 0xFF && raw[1] == 0xFE) && !(raw[0] == 0xEF && raw[1] == 0xBB)) {
        char *u = utf16be_to_utf8(raw, rl);
        if (u && (r = replace_spans(s, u, site, &changed)) != NULL) {
            unsigned char *bytes = (unsigned char *)malloc(strlen(r) * 2 + 4);
            if (bytes) { size_t n = utf8_to_utf16be(r, bytes); nw = pdf_new_string(ctx, (const char *)bytes, n); free(bytes); s->st->strings += changed; }
            free(r);
        }
        free(u);
    }
    return nw;
}

/* ------------------------------------------------------------------ rich text (1.0.1) */

/* Does this view of a text hold a confirmed string (*found), and one that nobody kept (the result)? */
static int view_holds(sw *s, const char *v, const char *site, int *found)
{
    int b[MAXSPAN], e[MAXSPAN], tg[MAXSPAN], n = mk_pfind_spans(s->f, v, b, e, tg, MAXSPAN), i, bad = n == MAXSPAN;
    if (n > 0) *found = 1;
    for (i = 0; i < n && !bad; i++) if (!excused_by(s, tg[i], site)) bad = 1;
    return bad;
}

/* /RC or /RV of o after its string was rewritten: 1 when the key has to go. A string is asked only for its words, and only when no other view of it holds anything (what is left there was kept);
 * a stream was not rewritten, so it is asked as it stands as well. */
static int rich_holds(sw *s, pdf_obj *val, const char *site)
{
    char *src = mk_rich_source(s->ctx, val), *words;
    int found = 0, bad = 0, kind;
    if (!src) return 0;
    for (kind = MK_DEC_NONE; kind < MK_DEC_KINDS && !bad; kind++) {
        mk_dec d;
        int b, e, tg;
        const char *v = src;
        memset(&d, 0, sizeof d);
        if (kind && mk_dec_run(kind, src, &d) <= 0) continue;
        if (kind) v = d.s;
        if (pdf_is_stream(s->ctx, val)) bad = view_holds(s, v, site, &found);
        else if (mk_pfind_spans(s->f, v, &b, &e, &tg, 1) > 0) found = 1;
        if (kind) mk_dec_free(&d);
    }
    if (!bad && !found && (words = mk_markup_text(src)) != NULL) { bad = view_holds(s, words, site, &found); free(words); }
    free(src);
    return bad;
}

/* ------------------------------------------------------------------ font names */

static int has_font_file(fz_context *ctx, pdf_obj *d)
{
    return pdf_dict_get(ctx, d, PDF_NAME(FontFile)) || pdf_dict_get(ctx, d, PDF_NAME(FontFile2)) || pdf_dict_get(ctx, d, PDF_NAME(FontFile3));
}

static int font_embedded(fz_context *ctx, pdf_obj *o)
{
    pdf_obj *fd;
    if (has_font_file(ctx, o) || pdf_dict_get(ctx, o, PDF_NAME(Subtype)) == PDF_NAME(Type3)) return 1;
    fd = pdf_dict_get(ctx, o, PDF_NAME(FontDescriptor));
    if (!fd) fd = pdf_dict_get(ctx, pdf_array_get(ctx, pdf_dict_get(ctx, o, PDF_NAME(DescendantFonts)), 0), PDF_NAME(FontDescriptor));
    return fd && has_font_file(ctx, fd);
}

static unsigned be(const unsigned char *p, int n) { unsigned v = 0; while (n-- > 0) v = v << 8 | *p++; return v; }

/* The occurrences of the bytes k in d become stars, one for each character of `unit` bytes. */
static int star_bytes(unsigned char *d, size_t n, const unsigned char *k, size_t kn, int unit)
{
    size_t i, j;
    int hits = 0;
    if (kn < 4) return 0;
    for (i = 0; i + kn <= n; i++) {
        if (d[i] != k[0] || memcmp(d + i, k, kn) != 0) continue;
        for (j = 0; j < kn; j++) d[i + j] = unit == 2 && j % 2 == 0 ? 0 : '*';
        i += kn - 1;
        hits++;
    }
    return hits;
}

/* 1.1: a TrueType or OpenType file names itself, its maker and its designer in its table "name", which no page shows. NanumGothic's designer has an ordinary Korean name, and a document with that font
 * in which a person of the same name was to go could not be saved: the check found the name in the font. It is replaced there too. The length of the file and the other tables stay. */
static void font_text(sw *s, pdf_obj *desc)
{
    static const char *const keys[] = { "FontFile", "FontFile2", "FontFile3" };
    fz_context *ctx = s->ctx;
    int k;
    for (k = 0; k < 3; k++) {
        pdf_obj *f = pdf_dict_gets(ctx, desc, keys[k]);
        fz_buffer *b = NULL;
        unsigned char *d, *dir = NULL, *head = NULL, *u = NULL;
        size_t n, at = 0, len = 0, i;
        unsigned sum = 0;
        int hits = 0;
        if (!pdf_is_stream(ctx, f)) continue;
        fz_var(b); fz_var(u);
        fz_try(ctx) {
            b = pdf_load_stream(ctx, f);
            n = fz_buffer_storage(ctx, b, &d);
            if (n > 12 && (be(d, 4) == 0x00010000u || !memcmp(d, "OTTO", 4) || !memcmp(d, "true", 4))) {
                for (i = 0; i < be(d + 4, 2) && 28 + i * 16 <= n; i++) {
                    unsigned char *e = d + 12 + i * 16;
                    if (be(e + 8, 4) > n || be(e + 12, 4) > n - be(e + 8, 4)) continue;
                    if (!memcmp(e, "name", 4)) { dir = e; at = be(e + 8, 4); len = be(e + 12, 4); }
                    if (!memcmp(e, "head", 4) && be(e + 12, 4) >= 12) head = d + be(e + 8, 4);
                }
            }
            for (i = 0; dir && i < (size_t)s->n; i++) {
                const char *t = s->strings[i];
                size_t un;
                if (!t || !t[0]) continue;
                u = (unsigned char *)fz_malloc(ctx, strlen(t) * 2 + 4);
                un = utf8_to_utf16be(t, u);
                hits += star_bytes(d + at, len, u, un, 2) + star_bytes(d + at, len, (const unsigned char *)t, strlen(t), 1);
                fz_free(ctx, u); u = NULL;
            }
            if (hits) {                                                  /* the sum of the table, and the one of the whole file, which counts the table and its sum */
                for (i = 0; i < len; i++) sum += (unsigned)d[at + i] << (24 - 8 * (i & 3));
                if (head) {
                    unsigned a = be(head + 8, 4) - 2 * (sum - be(dir + 4, 4));
                    for (i = 0; i < 4; i++) head[8 + i] = (unsigned char)(a >> (24 - 8 * i));
                }
                for (i = 0; i < 4; i++) dir[4 + i] = (unsigned char)(sum >> (24 - 8 * i));
                pdf_update_stream(ctx, s->doc, f, b, 0);
                s->st->fonts++;
            }
        }
        fz_always(ctx) { fz_drop_buffer(ctx, b); fz_free(ctx, u); }
        fz_catch(ctx) { fz_rethrow_if(ctx, FZ_ERROR_SYSTEM); fz_report_error(ctx); }          /* a font that cannot be read: the check after the save looks at it */
    }
}

static void font_names(sw *s, pdf_obj *o)
{
    fz_context *ctx = s->ctx;
    static const char *const keys[] = { "BaseFont", "FontName", "Name" };
    pdf_obj *ty = pdf_dict_get(ctx, o, PDF_NAME(Type));
    int i;
    if (has_font_file(ctx, o)) font_text(s, o);
    else if (!(ty && (pdf_name_eq(ctx, ty, PDF_NAME(Font)) || pdf_name_eq(ctx, ty, PDF_NAME(FontDescriptor))))) return;
    for (i = 0; i < 3; i++) {
        pdf_obj *v = pdf_dict_gets(ctx, o, keys[i]);
        const char *name;
        int b[MAXSPAN], e[MAXSPAN], tg[MAXSPAN];
        char nn[160];
        if (!v || !pdf_is_name(ctx, v)) continue;
        name = pdf_to_name(ctx, v);
        if (!name[0] || mk_pfind_spans(s->f, name, b, e, tg, MAXSPAN) == 0 || !font_embedded(ctx, o)) continue;
        {
            int tag = strlen(name) > 7 && name[6] == '+', k;
            for (k = 0; tag && k < 6; k++) if (name[k] < 'A' || name[k] > 'Z') tag = 0;
            if (tag) { memcpy(nn, name, 7); snprintf(nn + 7, sizeof nn - 7, "Font"); } else snprintf(nn, sizeof nn, "Font");     /* the subset tag stays */
        }
        pdf_dict_puts_drop(ctx, o, keys[i], pdf_new_name(ctx, nn));
        s->st->fonts++;
    }
}

/* ------------------------------------------------------------------ named destinations */

static int is_dest_key(const char *k) { return !strcmp(k, "Dest") || !strcmp(k, "D"); }

/* Every /Dest and /D whose value is the string or name `key` gets a copy of the explicit destination. */
static void inline_refs(sw *s, pdf_obj *o, const unsigned char *key, size_t kl, int is_name, pdf_obj *dest, int depth)
{
    fz_context *ctx = s->ctx;
    int i, n;
    if (!o || depth > 40) return;
    if (pdf_is_dict(ctx, o)) {
        n = pdf_dict_len(ctx, o);
        for (i = 0; i < n; i++) {
            pdf_obj *k = pdf_dict_get_key(ctx, o, i), *v = pdf_dict_get_val(ctx, o, i);
            if (pdf_is_indirect(ctx, v)) continue;
            if (is_dest_key(pdf_to_name(ctx, k)) && (is_name ? pdf_is_name(ctx, v) && !strcmp(pdf_to_name(ctx, v), (const char *)key)
                                                             : pdf_is_string(ctx, v) && pdf_to_str_len(ctx, v) == kl && !memcmp(pdf_to_str_buf(ctx, v), key, kl))) {
                pdf_dict_put_drop(ctx, o, k, pdf_deep_copy_obj(ctx, dest));
                s->st->links++;
            } else inline_refs(s, v, key, kl, is_name, dest, depth + 1);
        }
    } else if (pdf_is_array(ctx, o)) {
        n = pdf_array_len(ctx, o);
        for (i = 0; i < n; i++) { pdf_obj *v = pdf_array_get(ctx, o, i); if (!pdf_is_indirect(ctx, v)) inline_refs(s, v, key, kl, is_name, dest, depth + 1); }
    }
}

static void inline_everywhere(sw *s, const unsigned char *key, size_t kl, int is_name, pdf_obj *dest)
{
    fz_context *ctx = s->ctx;
    int n = pdf_xref_len(ctx, s->doc), num;
    inline_refs(s, pdf_trailer(ctx, s->doc), key, kl, is_name, dest, 0);
    for (num = 1; num < n; num++) {
        pdf_obj *o = NULL;
        fz_var(o);
        fz_try(ctx) { o = pdf_load_object(ctx, s->doc, num); if (o && !pdf_is_null(ctx, o)) inline_refs(s, o, key, kl, is_name, dest, 0); }
        fz_always(ctx) pdf_drop_obj(ctx, o);
        fz_catch(ctx) fz_report_error(ctx);
    }
}

static pdf_obj *explicit_dest(fz_context *ctx, pdf_obj *v)
{
    if (pdf_is_array(ctx, v)) return v;
    if (pdf_is_dict(ctx, v) && pdf_is_array(ctx, pdf_dict_get(ctx, v, PDF_NAME(D)))) return pdf_dict_get(ctx, v, PDF_NAME(D));
    return NULL;
}

/* The pairs of one node of the name tree whose key holds a confirmed string are dropped, last first. */
static int dests_node(sw *s, pdf_obj *node, int depth)
{
    fz_context *ctx = s->ctx;
    pdf_obj *names = pdf_dict_get(ctx, node, PDF_NAME(Names)), *kids = pdf_dict_get(ctx, node, PDF_NAME(Kids));
    int k, left = 0, b[MAXSPAN], e[MAXSPAN], tg[MAXSPAN];
    if (!pdf_is_dict(ctx, node) || depth > 12) return 0;
    for (k = (pdf_array_len(ctx, names) & ~1) - 2; k >= 0; k -= 2) {
        pdf_obj *key = pdf_array_get(ctx, names, k), *dest = explicit_dest(ctx, pdf_array_get(ctx, names, k + 1));
        const char *t = pdf_is_string(ctx, key) ? pdf_to_text_string(ctx, key) : NULL;
        if (!t || !dest || mk_pfind_spans(s->f, t, b, e, tg, MAXSPAN) == 0) continue;
        inline_everywhere(s, (const unsigned char *)pdf_to_str_buf(ctx, key), pdf_to_str_len(ctx, key), 0, dest);
        pdf_array_delete(ctx, names, k + 1); pdf_array_delete(ctx, names, k);
        s->st->destinations++; left++;
    }
    for (k = 0; k < pdf_array_len(ctx, kids); k++) left += dests_node(s, pdf_array_get(ctx, kids, k), depth + 1);
    return left;
}

static pdf_obj *copy_str(fz_context *ctx, pdf_obj *o) { return pdf_new_string(ctx, pdf_to_str_buf(ctx, o), pdf_to_str_len(ctx, o)); }

/* Rebuilds /Limits bottom up after pairs left; a node without keys leaves its parent's /Kids. Returns the number of keys, *lo and *hi borrowed from the arrays. */
static int tree_limits(sw *s, pdf_obj *node, int root, pdf_obj **lo, pdf_obj **hi, int depth)
{
    fz_context *ctx = s->ctx;
    pdf_obj *names = pdf_dict_get(ctx, node, PDF_NAME(Names)), *kids = pdf_dict_get(ctx, node, PDF_NAME(Kids)), *l = NULL, *h = NULL;
    int cnt = 0, k;
    if (depth > 12) return 0;
    if (pdf_is_array(ctx, names)) {
        cnt = pdf_array_len(ctx, names) / 2;
        if (cnt > 0) { l = pdf_array_get(ctx, names, 0); h = pdf_array_get(ctx, names, (cnt - 1) * 2); }
    } else if (pdf_is_array(ctx, kids)) {
        for (k = 0; k < pdf_array_len(ctx, kids); ) {
            pdf_obj *kl = NULL, *kh = NULL;
            int c = tree_limits(s, pdf_array_get(ctx, kids, k), 0, &kl, &kh, depth + 1);
            if (c == 0) { pdf_array_delete(ctx, kids, k); continue; }
            if (!l) l = kl;
            h = kh; cnt += c; k++;
        }
    }
    if (!root && cnt > 0 && l && h) {
        pdf_obj *lim = pdf_new_array(ctx, s->doc, 2);
        pdf_array_push_drop(ctx, lim, copy_str(ctx, l)); pdf_array_push_drop(ctx, lim, copy_str(ctx, h));
        pdf_dict_put_drop(ctx, node, PDF_NAME(Limits), lim);
    }
    *lo = l; *hi = h;
    return cnt;
}

static void dests(sw *s)
{
    fz_context *ctx = s->ctx;
    pdf_obj *root = pdf_dict_get(ctx, pdf_trailer(ctx, s->doc), PDF_NAME(Root)), *tree = pdf_dict_getl(ctx, root, PDF_NAME(Names), PDF_NAME(Dests), NULL), *old = pdf_dict_get(ctx, root, PDF_NAME(Dests));
    int before = s->st->destinations, i, b[MAXSPAN], e[MAXSPAN], tg[MAXSPAN];
    if (pdf_is_dict(ctx, tree)) {
        dests_node(s, tree, 0);
        if (s->st->destinations > before) {
            pdf_obj *lo, *hi;
            if (tree_limits(s, tree, 1, &lo, &hi, 0) == 0) pdf_dict_del(ctx, pdf_dict_get(ctx, root, PDF_NAME(Names)), PDF_NAME(Dests));
        }
    }
    if (pdf_is_dict(ctx, old)) {                                       /* PDF 1.1: the destinations are the keys of a dictionary */
        for (i = pdf_dict_len(ctx, old) - 1; i >= 0; i--) {
            pdf_obj *key = pdf_dict_get_key(ctx, old, i), *dest = explicit_dest(ctx, pdf_dict_get_val(ctx, old, i));
            const char *nm = pdf_to_name(ctx, key);
            if (!dest || !nm[0] || mk_pfind_spans(s->f, nm, b, e, tg, MAXSPAN) == 0) continue;
            inline_everywhere(s, (const unsigned char *)nm, strlen(nm), 1, dest);
            pdf_dict_del(ctx, old, key);
            s->st->destinations++;
        }
    }
}

/* ------------------------------------------------------------------ the walk */

static int skip_dict(fz_context *ctx, pdf_obj *o)
{
    if (pdf_dict_get(ctx, o, PDF_NAME(ByteRange))) return 1;                                            /* a signature */
    if (pdf_dict_gets(ctx, o, "O") && pdf_dict_gets(ctx, o, "U") && pdf_dict_get(ctx, o, PDF_NAME(R))) return 1;      /* the encryption dictionary: binary strings */
    return 0;
}

static void walk(sw *s, pdf_obj *o, int depth, int trailer, int role, char *kp, size_t kpn)
{
    fz_context *ctx = s->ctx;
    int i, n;
    if (!o || depth > 40) return;
    if (pdf_is_dict(ctx, o)) {
        size_t len = strlen(kp);
        if (skip_dict(ctx, o)) return;
        font_names(s, o);
        n = pdf_dict_len(ctx, o);
        for (i = 0; i < n; i++) {
            pdf_obj *k = pdf_dict_get_key(ctx, o, i), *v = pdf_dict_get_val(ctx, o, i);
            const char *kn = pdf_to_name(ctx, k);
            if (pdf_is_indirect(ctx, v)) continue;                                                       /* its own object is visited on its own */
            if (trailer && (pdf_name_eq(ctx, k, PDF_NAME(ID)) || pdf_name_eq(ctx, k, PDF_NAME(Encrypt)))) continue;
            snprintf(kp + len, kpn - len, "/%s", kn ? kn : "?");
            if (pdf_is_string(ctx, v)) {
                char site[128];
                pdf_obj *nw;
                sw_site_str(role, kp, site, sizeof site);
                nw = rewrite_string(s, v, site);
                if (nw) pdf_dict_put_drop(ctx, o, k, nw);
            } else walk(s, v, depth + 1, 0, role, kp, kpn);
            kp[len] = '\0';
        }
        for (i = 0; i < 4; i++) {                                                                        /* rich text: a tag may stand inside the number (1.0.1); 1.1: the value of a field that is a stream */
            pdf_obj *const keys[] = { PDF_NAME(RC), PDF_NAME(RV), PDF_NAME(V), PDF_NAME(DV) };
            pdf_obj *key = keys[i], *v = pdf_dict_get(ctx, o, key);
            char site[128];
            if (!v || (i >= 2 && !pdf_is_stream(ctx, v))) continue;
            snprintf(kp + len, kpn - len, "/%s", pdf_to_name(ctx, key));
            sw_site_str(role, kp, site, sizeof site);
            kp[len] = '\0';
            if (rich_holds(s, v, site)) { pdf_dict_del(ctx, o, key); s->st->strings++; }
        }
    } else if (pdf_is_array(ctx, o)) {
        n = pdf_array_len(ctx, o);
        for (i = 0; i < n; i++) {
            pdf_obj *v = pdf_array_get(ctx, o, i);
            if (pdf_is_indirect(ctx, v)) continue;
            if (pdf_is_string(ctx, v)) {
                char site[128];
                pdf_obj *nw;
                sw_site_str(role, kp, site, sizeof site);
                nw = rewrite_string(s, v, site);
                if (nw) pdf_array_put_drop(ctx, o, i, nw);
            } else walk(s, v, depth + 1, 0, role, kp, kpn);
        }
    }
}

void mk_sweep_run(fz_context *ctx, pdf_document *doc, const mk_sweep_in *in, mk_sweep_stats *out)
{
    sw s;
    int num, n;
    char kp[200];
    memset(out, 0, sizeof *out);
    if (!in || in->n <= 0) return;
    memset(&s, 0, sizeof s);
    s.ctx = ctx; s.doc = doc; s.st = out;
    s.strings = in->strings; s.n = in->n;
    s.f = mk_pfind_new(in->strings, in->n, in->plan);
    if (!s.f) fz_throw(ctx, FZ_ERROR_SYSTEM, "out of memory");
    if (in->plan) {                                                                                     /* the kept entries outside the pages */
        s.pl = in->plan;
        s.kused = (unsigned char *)calloc((size_t)(s.pl->n_kept > 0 ? s.pl->n_kept : 1), 1);
    }
    sw_build_roles(&s);
    fz_try(ctx) {
        dests(&s);                                                                                       /* first: it gives the links their explicit destinations */
        kp[0] = '\0';
        walk(&s, pdf_trailer(ctx, doc), 0, 1, SW_NONE, kp, sizeof kp);
        for (num = 1, n = pdf_xref_len(ctx, doc); num < n; num++) {
            pdf_obj *o = NULL;
            int role = s.roles && num < s.nroles ? s.roles[num] : SW_NONE;
            fz_var(o);
            fz_try(ctx) {
                o = pdf_load_object(ctx, doc, num);
                kp[0] = '\0';
                if (o && pdf_is_string(ctx, o)) {                                                        /* an indirect string: the object itself is rewritten */
                    char site[128];
                    pdf_obj *nw;
                    sw_site_str(role, kp, site, sizeof site);
                    nw = rewrite_string(&s, o, site);
                    if (nw) { pdf_update_object(ctx, doc, num, nw); pdf_drop_obj(ctx, nw); }
                } else if (o && !pdf_is_null(ctx, o)) walk(&s, o, 0, 0, role, kp, sizeof kp);
            }
            fz_always(ctx) pdf_drop_obj(ctx, o);
            fz_catch(ctx) fz_report_error(ctx);
        }
    }
    fz_always(ctx) { mk_pfind_free(s.f); free(s.kused); free(s.roles); }
    fz_catch(ctx) fz_rethrow(ctx);
}

void mk_sweep_stats_json(mk_json_out *j, const mk_sweep_stats *st)
{
    mk_json_key(j, "sweep");
    mk_json_begin_object(j);
    mk_json_kint(j, "strings", st->strings);
    mk_json_kint(j, "destinations", st->destinations);
    mk_json_kint(j, "links_given_destination", st->links);
    mk_json_kint(j, "fonts", st->fonts);
    mk_json_end_object(j);
}

/* ------------------------------------------------------------------ the list of confirmed strings */

int mk_sweep_list_add(mk_sweep_list *l, const char *s)
{
    char *d;
    if (!s || strlen(s) < 3) return 0;
    if (mk_strix_find(&l->xi, l->s, l->n, s) >= 0) return 0;
    if (l->n == l->cap) {
        int nc = l->cap ? l->cap * 2 : 32;
        char **nv = (char **)realloc(l->s, (size_t)nc * sizeof *nv);
        if (!nv) return -1;
        l->s = nv; l->cap = nc;
    }
    d = (char *)malloc(strlen(s) + 1);
    if (!d) return -1;
    strcpy(d, s);
    l->s[l->n++] = d;
    return 0;
}

void mk_sweep_list_free(mk_sweep_list *l)
{
    int i;
    for (i = 0; i < l->n; i++) free(l->s[i]);
    free(l->s); mk_strix_free(&l->xi);
    memset(l, 0, sizeof *l);
}

/* The confirmed strings that a sanitise option set carries: the text and the normalised text of every target, and the strings given as `confirm`. */
int mk_sweep_list_add_opts(mk_sweep_list *l, const struct mk_sanitize_opts *o)
{
    int i;
    if (!o) return 0;
    for (i = 0; i < o->n_targets; i++) if (mk_sweep_list_add(l, o->targets[i].text) != 0 || mk_sweep_list_add(l, o->targets[i].normalized) != 0) return -1;
    for (i = 0; i < o->n_confirm; i++) if (mk_sweep_list_add(l, o->confirm[i]) != 0) return -1;
    return 0;
}
