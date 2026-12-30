/* mk_stamp.c: watermarks, headers and footers, page numbers, Bates numbers and image stamps (design 5.11, WP-1.10).
 *
 * How a stamp is made. The text (or image) is laid out in the page as the user sees it (points, origin top-left, after /Rotate and
 * the crop box) and drawn through pdf_new_pdf_device (design 5.7.2 steps 6 and 7) into a Form XObject. The device's top matrix is
 * the inverse of pdf_page_obj_transform's matrix, so rotated pages and crop boxes that do not start at the origin need no special
 * case. Fonts come from the system loader as mapped files (WP-1.2); the device embeds them as CID fonts (Identity-H, ToUnicode), so
 * the text is real text. The font file is replaced by a subset of the glyphs the stamp drew when the stamp is made (mk_subset_added_font,
 * decision 0006); the save does not subset because a stamp was added.
 *
 * What is added to a page: one small content stream  /Artifact <</Type /Pagination /Subtype /Watermark>> BDC q /MkS1_0 Do Q EMC
 * whose stream dictionary carries /MkStamp <</Id (S1) /Kind /watermark /Created (D:...) /Text (...) >>, a Form XObject in the page's
 * own copy of /Resources /XObject, and, for a stamp over the content, a shared "q" stream before the original streams and a shared
 * "Q" stream after them (so a page whose own streams leave the graphics state unbalanced cannot move the stamp). Pages of the same
 * geometry with the same text share one Form XObject. mk_stamp_remove deletes exactly the streams and XObject entries whose
 * /MkStamp /Id matches; the objects stay unreferenced until the next save drops them (garbage 3).
 *
 * MuPDF facts used (appendix B): B1 one journal operation per mutator (mk_run_op); B2 does not arise (no save-time subsetting for
 * Meok's fonts); pdf_add_cid_font caches the font object in doc->resources by font digest, a cache the journal knows nothing about,
 * so it is emptied before every apply (and by mk_run_op, mk_undo and mk_redo: mk_forget_resources). */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_priv.h"
#include "mk_stamp.h"

#define MK_PI_F          3.14159265358979323846f
#define MK_MAX_RUN       1100
#define MK_MAX_TILES     300
#define MK_DEFAULT_FONT  "Malgun Gothic"

/* ================================================================== pure layout maths (mk_stamp.h) */

float mk_stamp_diag_angle(float page_w, float page_h) { return (float)(atan2((double)page_h, (double)page_w) * 180.0 / 3.14159265358979323846); }

void mk_stamp_rot_bbox(float w, float h, float angle_deg, float *bw, float *bh)
{
    double r = (double)angle_deg * 3.14159265358979323846 / 180.0, c = fabs(cos(r)), s = fabs(sin(r));
    *bw = (float)((double)w * c + (double)h * s);
    *bh = (float)((double)w * s + (double)h * c);
}

float mk_stamp_fit_size(float w_em, float h_em, float angle_deg, float page_w, float page_h, float frac)
{
    float bw, bh, kx, ky;
    mk_stamp_rot_bbox(w_em, h_em, angle_deg, &bw, &bh);
    if (bw <= 0.0f || bh <= 0.0f) return 0.0f;
    kx = frac * page_w / bw;
    ky = frac * page_h / bh;
    return kx < ky ? kx : ky;
}

void mk_stamp_anchor_centre(int anchor, float page_w, float page_h, float bw, float bh, float margin_x, float margin_y, float *cx, float *cy)
{
    int row, col;
    if (anchor < 0 || anchor > 8) anchor = MK_ANCHOR_C;
    row = anchor / 3;
    col = anchor % 3;
    *cx = col == 0 ? margin_x + bw / 2 : col == 1 ? page_w / 2 : page_w - margin_x - bw / 2;
    *cy = row == 0 ? margin_y + bh / 2 : row == 1 ? page_h / 2 : page_h - margin_y - bh / 2;
}

void mk_stamp_baseline_origin(float cx, float cy, float w, float asc, float desc, float angle_deg, float *ox, float *oy)
{
    double r = (double)angle_deg * 3.14159265358979323846 / 180.0, c = cos(r), s = sin(r);
    double ux = c, uy = -s, vx = -s, vy = -c;                  /* along the text and up the glyphs, y downward */
    double lx = (double)w / 2.0, ly = ((double)asc - (double)desc) / 2.0;
    *ox = (float)((double)cx - lx * ux - ly * vx);
    *oy = (float)((double)cy - lx * uy - ly * vy);
}

int mk_stamp_select_pages(const char *range, int npages, int odd_even, int skip_first, unsigned char *sel, char *err, size_t errcap)
{
    const char *p = range ? range : "";
    int i, n = 0;
    if (npages < 1) { snprintf(err, errcap, "the document has no pages"); return -1; }
    memset(sel, 0, (size_t)npages);
    while (*p == ' ') p++;
    if (!*p) memset(sel, 1, (size_t)npages);
    while (*p) {
        char *end;
        long a, b, lo, hi, k;
        while (*p == ' ') p++;
        a = strtol(p, &end, 10);
        if (end == p || a < 1) { snprintf(err, errcap, "'%s' is not a page list such as 3,1,2,5-9 (problem near '%.20s')", range, p); return -1; }
        b = a;
        p = end;
        if (*p == '-') {
            p++;
            if (*p == ',' || *p == '\0' || *p == ' ') b = npages;
            else {
                b = strtol(p, &end, 10);
                if (end == p || b < 1) { snprintf(err, errcap, "'%s' is not a page list such as 3,1,2,5-9 (problem near '%.20s')", range, p); return -1; }
                p = end;
            }
        }
        if (a > npages || b > npages) { snprintf(err, errcap, "page %ld does not exist (the document has %d pages)", a > npages ? a : b, npages); return -1; }
        lo = a < b ? a : b;
        hi = a < b ? b : a;
        for (k = lo; k <= hi; k++) sel[k - 1] = 1;
        while (*p == ' ') p++;
        if (*p == ',') p++;
        else if (*p) { snprintf(err, errcap, "'%s' is not a page list such as 3,1,2,5-9 (problem near '%.20s')", range, p); return -1; }
    }
    for (i = 0; i < npages; i++) {
        if (i < skip_first) sel[i] = 0;
        if (odd_even == MK_STAMP_ODD && (i + 1) % 2 == 0) sel[i] = 0;
        if (odd_even == MK_STAMP_EVEN && (i + 1) % 2 == 1) sel[i] = 0;
        n += sel[i];
    }
    return n;
}

static int put_str(char *out, size_t cap, size_t *n, const char *s, size_t len)
{
    if (*n + len + 1 > cap) return -1;
    memcpy(out + *n, s, len);
    *n += len;
    out[*n] = '\0';
    return 0;
}

int mk_stamp_expand(const char *t, const mk_stamp_fields *f, char *out, size_t cap)
{
    size_t n = 0;
    char num[24];
    if (cap == 0) return -1;
    out[0] = '\0';
    while (*t) {
        const char *e = *t == '{' ? strchr(t, '}') : NULL;
        const char *val = NULL;
        if (e && e - t - 1 < 8) {
            size_t k = (size_t)(e - t - 1);
            if (k == 4 && memcmp(t + 1, "page", 4) == 0) { snprintf(num, sizeof num, "%d", f->page); val = num; }
            else if (k == 5 && memcmp(t + 1, "pages", 5) == 0) { snprintf(num, sizeof num, "%d", f->pages); val = num; }
            else if (k == 4 && memcmp(t + 1, "date", 4) == 0) val = f->date;
            else if (k == 4 && memcmp(t + 1, "file", 4) == 0) val = f->file;
            else if (k == 5 && memcmp(t + 1, "bates", 5) == 0) val = f->bates;
        }
        if (val) {
            if (put_str(out, cap, &n, val, strlen(val)) != 0) return -1;
            t = e + 1;
        } else {
            if (put_str(out, cap, &n, t, 1) != 0) return -1;
            t++;
        }
    }
    return 0;
}

/* WP-2.9 (C70). "{word}" with a word of 1 to 20 letters, digits and underscores that starts with a letter and is not a token. */
int mk_stamp_unknown_tokens(const char *t, char (*tokens)[24], int max)
{
    static const char *const known[] = { "page", "pages", "date", "file", "bates" };
    int n = 0;
    while (t && *t) {
        const char *e = *t == '{' ? strchr(t, '}') : NULL;
        size_t k = e ? (size_t)(e - t - 1) : 0, i;
        int word = e && k >= 1 && k <= 20 && ((t[1] >= 'a' && t[1] <= 'z') || (t[1] >= 'A' && t[1] <= 'Z')), isknown = 0, seen = 0;
        for (i = 1; word && i <= k; i++) {
            char c = t[i];
            if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) word = 0;
        }
        if (!word) { t++; continue; }
        for (i = 0; i < sizeof known / sizeof known[0]; i++) if (strlen(known[i]) == k && memcmp(t + 1, known[i], k) == 0) isknown = 1;
        if (!isknown) {
            char tok[24];
            int j;
            snprintf(tok, sizeof tok, "%.*s", (int)k + 2, t);
            for (j = 0; j < n; j++) if (strcmp(tokens[j], tok) == 0) seen = 1;
            if (!seen && n < max) snprintf(tokens[n++], 24, "%s", tok);
        }
        t = e + 1;
    }
    return n;
}

void mk_bates_format(const char *prefix, const char *suffix, int digits, long number, char *out, size_t cap)
{
    if (digits < 1) digits = 1;
    if (digits > 12) digits = 12;
    snprintf(out, cap, "%s%0*ld%s", prefix ? prefix : "", digits, number, suffix ? suffix : "");
}

int mk_stamp_parse_bates(const char *spec, char *prefix, size_t pcap, char *suffix, size_t scap, int *digits, int *start)
{
    const char *open = strchr(spec, '{'), *close = open ? strchr(open, '}') : NULL, *p;
    long v = 0;
    size_t nd;
    if (!open || !close || close - open < 2 || close - open > 13) return -1;
    for (p = open + 1; p < close; p++) {
        if (*p < '0' || *p > '9') return -1;
        v = v * 10 + (*p - '0');
    }
    nd = (size_t)(close - open - 1);
    if ((size_t)(open - spec) >= pcap || strlen(close + 1) >= scap || v > 2000000000L) return -1;
    memcpy(prefix, spec, (size_t)(open - spec));
    prefix[open - spec] = '\0';
    snprintf(suffix, scap, "%s", close + 1);
    *digits = (int)nd;
    *start = (int)v;
    return 0;
}

void mk_stamp_numbers(int page_start, int sel_index, int n_sel, int page_index, int npages, int *page, int *pages)
{
    if (page_start >= 1) { *page = page_start + sel_index; *pages = page_start + n_sel - 1; }
    else { *page = page_index + 1; *pages = npages; }
}

void mk_stamp_init(mk_stamp *st, int kind)
{
    memset(st, 0, sizeof *st);
    st->kind = kind;
    st->opacity = 1.0f;
    st->angle = 0.0f;
    st->size = 10.0f;
    st->margin_x_mm = 15.0f;
    st->margin_y_mm = 12.0f;
    st->bates_digits = 6;
    st->bates_start = 1;
    st->anchor = MK_ANCHOR_BC;
    switch (kind) {
    case MK_STAMP_WATERMARK: case MK_STAMP_IMAGE:
        st->size = 0.0f; st->opacity = 0.2f; st->angle = kind == MK_STAMP_WATERMARK ? MK_ANGLE_DIAGONAL : 0.0f; st->anchor = MK_ANCHOR_C;
        st->rgb[0] = st->rgb[1] = st->rgb[2] = 0.5f;
        break;
    case MK_STAMP_HEADER: st->anchor = MK_ANCHOR_TC; break;
    case MK_STAMP_PAGENO: snprintf(st->text, sizeof st->text, "{page}"); break;
    case MK_STAMP_BATES:  snprintf(st->text, sizeof st->text, "{bates}"); st->anchor = MK_ANCHOR_BR; break;
    default: break;
    }
}

/* ================================================================== the MuPDF side */

typedef struct { fz_font *font; int gid, cp; float adv; } glyph;           /* adv in em; font NULL = advance only */
typedef struct { char *key; pdf_obj *form; unsigned hash; } form_entry;
typedef struct { int num, form; pdf_obj *copy; unsigned hash; } res_entry;
typedef struct { int *at, cap; } finder;                                     /* entries by their hash (index + 1, 0: free): a document with page numbers has a form for every page */
typedef struct { fz_font *font; int *gid, *cp; int n, cap; } font_use;       /* the glyphs a stamp used from one font (for its ToUnicode map) */

typedef struct {
    const mk_stamp *st;
    const mk_stamp_ext *ex;
    fz_font *font;
    fz_image *img;
    float aspect;                    /* image width / height */
    unsigned char *sel;
    int npages, n_sel;
    char id[16], created[24], file[260], kind_sub[12];
    mk_stamp_result res;
    char code[32], msg[400];         /* a clean error from inside the operation (mk_run_op would call it INTERNAL) */
    form_entry *forms; int nforms, capforms;
    res_entry *ress; int nress, capress;
    finder form_by, res_by;
    int *fonts; int nfonts, capfonts;
    font_use *uses; int nuses, capuses;
    pdf_obj *guard_q, *guard_Q;
} apply_arg;

static const char *const k_kind[] = { "", "watermark", "header", "footer", "pageno", "bates", "image" };

#define ARG_FAIL(ctx, a, c, ...) do { snprintf((a)->code, sizeof (a)->code, "%s", (c)); snprintf((a)->msg, sizeof (a)->msg, __VA_ARGS__); \
                                       fz_throw((ctx), FZ_ERROR_ARGUMENT, "%s", (c)); } while (0)

static unsigned hash_text(const char *s) { unsigned h = 2166136261u; while (*s) h = (h ^ (unsigned char)*s++) * 16777619u; return h; }
static unsigned hash_pair(int x, int y) { unsigned h = (unsigned)x * 2654435761u ^ (unsigned)y * 2246822519u; return h ^ h >> 15; }

/* Makes room for one more entry; again(arg, i) is the hash of entry i. */
static void finder_room(fz_context *ctx, finder *f, int n, unsigned (*again)(const apply_arg *, int), const apply_arg *a)
{
    int i, cap = f->cap ? f->cap * 2 : 64, *at;
    unsigned k;
    if (n * 2 < f->cap) return;
    at = (int *)fz_calloc(ctx, (size_t)cap, sizeof *at);
    for (i = 0; i < n; i++) {
        for (k = again(a, i) & (unsigned)(cap - 1); at[k]; k = (k + 1) & (unsigned)(cap - 1)) { }
        at[k] = i + 1;
    }
    fz_free(ctx, f->at);
    f->at = at;
    f->cap = cap;
}

static void finder_add(finder *f, unsigned hash, int i)
{
    unsigned k;
    for (k = hash & (unsigned)(f->cap - 1); f->at[k]; k = (k + 1) & (unsigned)(f->cap - 1)) { }
    f->at[k] = i + 1;
}

static unsigned form_hash(const apply_arg *a, int i) { return a->forms[i].hash; }
static unsigned res_hash(const apply_arg *a, int i) { return a->ress[i].hash; }

static int find_form(const apply_arg *a, unsigned hash, const char *key)
{
    unsigned k, m = (unsigned)a->form_by.cap - 1;
    if (a->form_by.cap) for (k = hash & m; a->form_by.at[k]; k = (k + 1) & m) if (a->forms[a->form_by.at[k] - 1].hash == hash && !strcmp(a->forms[a->form_by.at[k] - 1].key, key)) return a->form_by.at[k] - 1;
    return -1;
}

static int find_res(const apply_arg *a, int num, int form)
{
    unsigned k, m = (unsigned)a->res_by.cap - 1;
    if (a->res_by.cap) for (k = hash_pair(num, form) & m; a->res_by.at[k]; k = (k + 1) & m) if (a->ress[a->res_by.at[k] - 1].num == num && a->ress[a->res_by.at[k] - 1].form == form) return a->res_by.at[k] - 1;
    return -1;
}

/* The font cache of pdf_add_cid_font knows nothing about the journal: after an undo or an abandoned operation its entries point at
 * objects that no longer exist. Emptied here, and by mk_forget_resources() in the places that undo. */
static void drop_tables(fz_context *ctx, pdf_document *doc)
{
    pdf_drop_resource_tables(ctx, doc);
    doc->resources.fonts = NULL;
    doc->resources.colorspaces = NULL;
    doc->resources.images = NULL;
}

void mk_forget_resources(mk_session *s)
{
    if (!s || !s->pdf) return;
    fz_try(s->ctx) drop_tables(s->ctx, s->pdf);
    fz_catch(s->ctx) { }
}

/* ------------------------------------------------------------------ small dictionary helpers */

static void put_text(fz_context *ctx, pdf_obj *d, const char *key, const char *utf8) { pdf_dict_puts_drop(ctx, d, key, pdf_new_text_string(ctx, utf8)); }
static void put_name(fz_context *ctx, pdf_obj *d, const char *key, const char *name) { pdf_dict_puts_drop(ctx, d, key, pdf_new_name(ctx, name)); }

static int is_stamp_dict(fz_context *ctx, pdf_obj *obj, const char *id)     /* id NULL or "*": any Meok stamp */
{
    pdf_obj *m = pdf_dict_gets(ctx, obj, "MkStamp");
    if (!pdf_is_dict(ctx, m)) return 0;
    if (!id || strcmp(id, "*") == 0) return 1;
    return strcmp(pdf_to_text_string(ctx, pdf_dict_gets(ctx, m, "Id")), id) == 0;
}

/* A direct dictionary {/MkStamp <<...>>} for a stream made by stamp a. Role: Draw (the page stream), Guard (q, Q) or Form. */
static pdf_obj *new_marker(fz_context *ctx, pdf_document *doc, apply_arg *a, const char *role)
{
    pdf_obj *d = pdf_new_dict(ctx, doc, 2), *m;
    char text[120];
    fz_try(ctx) {
        m = pdf_dict_puts_dict(ctx, d, "MkStamp", 6);
        put_text(ctx, m, "Id", a->id);
        put_name(ctx, m, "Kind", k_kind[a->st->kind]);
        put_text(ctx, m, "Created", a->created);
        put_name(ctx, m, "Role", role);
        if (strcmp(role, "Draw") == 0) {
            size_t n = strlen(a->st->text);
            if (n >= sizeof text) { n = sizeof text - 1; while (n > 0 && ((unsigned char)a->st->text[n] & 0xC0) == 0x80) n--; }   /* do not cut a UTF-8 sequence */
            memcpy(text, a->st->text, n);
            text[n] = '\0';
            put_text(ctx, m, "Text", text);
        }
    }
    fz_catch(ctx) { pdf_drop_obj(ctx, d); fz_rethrow(ctx); }
    return d;
}

static pdf_obj *add_stream(fz_context *ctx, pdf_document *doc, apply_arg *a, const char *role, const char *body)
{
    fz_buffer *b = fz_new_buffer_from_copied_data(ctx, (const unsigned char *)body, strlen(body));
    pdf_obj *d = NULL, *ref = NULL;
    fz_var(d);
    fz_try(ctx) {
        d = new_marker(ctx, doc, a, role);
        ref = pdf_add_stream(ctx, doc, b, d, 0);
    }
    fz_always(ctx) { fz_drop_buffer(ctx, b); pdf_drop_obj(ctx, d); }
    fz_catch(ctx) fz_rethrow(ctx);
    return ref;
}

/* ------------------------------------------------------------------ the list of stamps in a document */

typedef struct { char id[16], kind[16], created[24], text[160]; int *pages; int np, cap; int *forms; int nf, capf; } stamp_info;
typedef struct { stamp_info *v; int n, cap; } stamp_list;

static void ints_add(fz_context *ctx, int **v, int *n, int *cap, int x)
{
    if (*n == *cap) { *cap = *cap ? *cap * 2 : 16; *v = (int *)fz_realloc(ctx, *v, (size_t)*cap * sizeof **v); }
    (*v)[(*n)++] = x;
}

static stamp_info *list_get(fz_context *ctx, stamp_list *l, const char *id)
{
    int i;
    for (i = 0; i < l->n; i++) if (strcmp(l->v[i].id, id) == 0) return &l->v[i];
    if (l->n == l->cap) { l->cap = l->cap ? l->cap * 2 : 8; l->v = (stamp_info *)fz_realloc(ctx, l->v, (size_t)l->cap * sizeof *l->v); }
    memset(&l->v[l->n], 0, sizeof l->v[0]);
    snprintf(l->v[l->n].id, sizeof l->v[0].id, "%s", id);
    return &l->v[l->n++];
}

static void list_free(fz_context *ctx, stamp_list *l)
{
    int i;
    for (i = 0; i < l->n; i++) { fz_free(ctx, l->v[i].pages); fz_free(ctx, l->v[i].forms); }
    fz_free(ctx, l->v);
    memset(l, 0, sizeof *l);
}

static void scan_stamps(fz_context *ctx, pdf_document *doc, stamp_list *l)
{
    int i, k, n = pdf_count_pages(ctx, doc);
    for (i = 0; i < n; i++) {
        pdf_obj *page = pdf_lookup_page_obj(ctx, doc, i), *contents = pdf_dict_get(ctx, page, PDF_NAME(Contents)), *res, *xo;
        if (pdf_is_array(ctx, contents)) {
            for (k = 0; k < pdf_array_len(ctx, contents); k++) {
                pdf_obj *m = pdf_dict_gets(ctx, pdf_array_get(ctx, contents, k), "MkStamp");
                stamp_info *si;
                const char *id;
                if (!pdf_is_dict(ctx, m) || strcmp(pdf_to_name(ctx, pdf_dict_gets(ctx, m, "Role")), "Guard") == 0) continue;
                id = pdf_to_text_string(ctx, pdf_dict_gets(ctx, m, "Id"));
                if (!id[0]) continue;
                si = list_get(ctx, l, id);
                if (!si->kind[0]) {
                    snprintf(si->kind, sizeof si->kind, "%s", pdf_to_name(ctx, pdf_dict_gets(ctx, m, "Kind")));
                    snprintf(si->created, sizeof si->created, "%s", pdf_to_text_string(ctx, pdf_dict_gets(ctx, m, "Created")));
                    snprintf(si->text, sizeof si->text, "%s", pdf_to_text_string(ctx, pdf_dict_gets(ctx, m, "Text")));
                }
                if (si->np == 0 || si->pages[si->np - 1] != i + 1) ints_add(ctx, &si->pages, &si->np, &si->cap, i + 1);
            }
        }
        res = pdf_dict_get_inheritable(ctx, page, PDF_NAME(Resources));
        xo = pdf_dict_get(ctx, res, PDF_NAME(XObject));
        for (k = 0; k < pdf_dict_len(ctx, xo); k++) {
            pdf_obj *v = pdf_dict_get_val(ctx, xo, k), *m = pdf_dict_gets(ctx, v, "MkStamp");
            const char *id;
            int j, num = pdf_to_num(ctx, v);
            stamp_info *si;
            if (!pdf_is_dict(ctx, m)) continue;
            id = pdf_to_text_string(ctx, pdf_dict_gets(ctx, m, "Id"));
            if (!id[0]) continue;
            si = list_get(ctx, l, id);
            for (j = 0; j < si->nf && si->forms[j] != num; j++) { }
            if (j == si->nf) ints_add(ctx, &si->forms, &si->nf, &si->capf, num);
        }
    }
}

/* ------------------------------------------------------------------ fonts and glyphs */

/* The font for the stamp: the family asked for, or Malgun Gothic. Errors keep their code in the session. */
static mk_status load_font(mk_session *s, const char *family, int bold, fz_font **out)
{
    fz_context *ctx = s->ctx;
    const char *name = family[0] ? family : MK_DEFAULT_FONT;
    fz_font *f = NULL;
    int writable = 0;
    *out = NULL;
    fz_var(f); fz_var(writable);
    fz_try(ctx) {                                            /* 1.0.3: a font file that cannot be read throws, and nothing caught it here: the program ended */
        f = fz_load_system_font(ctx, name, bold, 0, 0);
        if (!f && !family[0]) f = fz_load_system_cjk_font(ctx, "", FZ_ADOBE_KOREA, 0);
        writable = f && pdf_font_writing_supported(ctx, f);
    }
    fz_catch(ctx) { fz_ignore_error(ctx); fz_drop_font(ctx, f); f = NULL; }
    if (!f) {
        if (mk_fonts_unavailable(s) > 0 && mk_fonts_require(s) != MK_OK) return MK_E_UNSUPPORTED;
        return mk_fail(s, MK_E_ARG, "FONT_NOT_FOUND", "The font '%s' is not installed. Choose another font, or leave the font empty for Malgun Gothic.", name);
    }
    if (!writable) {
        fz_drop_font(ctx, f);
        return mk_fail(s, MK_E_ARG, "FONT_NOT_EMBEDDABLE", "The font '%s' does not allow embedding in a document. Choose another font.", name);
    }
    *out = f;
    return MK_OK;
}

static void note_use(fz_context *ctx, apply_arg *a, fz_font *f, int gid, int cp)
{
    font_use *u = NULL;
    int k;
    for (k = 0; k < a->nuses; k++) if (a->uses[k].font == f) { u = &a->uses[k]; break; }
    if (!u) {
        if (a->nuses == a->capuses) { a->capuses = a->capuses ? a->capuses * 2 : 4; a->uses = (font_use *)fz_realloc(ctx, a->uses, (size_t)a->capuses * sizeof *a->uses); }
        u = &a->uses[a->nuses++];
        memset(u, 0, sizeof *u);
        u->font = fz_keep_font(ctx, f);
    }
    for (k = 0; k < u->n; k++) if (u->gid[k] == gid) return;
    if (u->n == u->cap) { u->cap = u->cap ? u->cap * 2 : 32; u->gid = (int *)fz_realloc(ctx, u->gid, (size_t)u->cap * sizeof *u->gid); u->cp = (int *)fz_realloc(ctx, u->cp, (size_t)u->cap * sizeof *u->cp); }
    u->gid[u->n] = gid; u->cp[u->n] = cp; u->n++;
}

/* Glyphs for a UTF-8 string. A character the font lacks is taken from MuPDF's fallback font (Hangul and Han: Malgun Gothic) when
 * that one can be embedded; otherwise the stamp is refused and the character is named. */
static int layout_text(fz_context *ctx, apply_arg *a, const char *utf8, glyph *g, int cap, float *w_em, float *asc, float *desc)
{
    int n = 0, c;
    float a0 = fz_font_ascender(ctx, a->font), d0 = -fz_font_descender(ctx, a->font);
    *w_em = 0;
    while (*utf8) {
        int len = fz_chartorune(&c, utf8);
        fz_font *f = a->font;
        int gid;
        if (n == cap) ARG_FAIL(ctx, a, "STAMP_TOO_LONG", "The stamp text is too long.");
        utf8 += len;
        if (c < 0x20 || c == 0x7F) c = ' ';
        gid = fz_encode_character_with_fallback(ctx, a->font, c, 0, FZ_LANG_UNSET, &f);
        if (gid <= 0 && c == ' ') { g[n].font = NULL; g[n].gid = 0; g[n].cp = c; g[n].adv = 0.25f; *w_em += 0.25f; n++; continue; }
        if (gid <= 0 || !pdf_font_writing_supported(ctx, f)) {
            char ch[8];
            ch[fz_runetochar(ch, c)] = '\0';
            ARG_FAIL(ctx, a, "GLYPH_MISSING", "The character '%s' (U+%04X) is not in the font and no fallback font can supply it. Remove it or choose another font.", ch, c);
        }
        g[n].font = f; g[n].gid = gid; g[n].cp = c; g[n].adv = fz_advance_glyph(ctx, f, gid, 0);
        note_use(ctx, a, f, gid, c);
        *w_em += g[n].adv;
        if (f != a->font) {
            float fa = fz_font_ascender(ctx, f), fd = -fz_font_descender(ctx, f);
            if (fa > a0) a0 = fa;
            if (fd > d0) d0 = fd;
        }
        n++;
    }
    *asc = a0 > 0 ? a0 : 0.9f;
    *desc = d0 > 0 ? d0 : 0.25f;
    return n;
}

static void show_run(fz_context *ctx, fz_text *text, const glyph *g, int n, float size, float ox, float oy, float ang)
{
    double r = (double)ang * 3.14159265358979323846 / 180.0;
    float ux = (float)cos(r), uy = (float)-sin(r), vx = (float)-sin(r), vy = (float)-cos(r), pen = 0;      /* along the text, up the glyphs; y downward */
    int k;
    for (k = 0; k < n; k++) {
        if (g[k].font) {
            fz_matrix trm = fz_make_matrix(size * ux, size * uy, size * vx, size * vy, ox + pen * size * ux, oy + pen * size * uy);
            fz_show_glyph(ctx, text, g[k].font, trm, g[k].gid, g[k].cp, 0, 0, FZ_BIDI_LTR, FZ_LANG_UNSET);
        }
        pen += g[k].adv;
    }
}

/* ------------------------------------------------------------------ building a Form XObject */

/* Centres of the items of a stamp: one at the anchor, or a lattice over the page when tile is set. */
static int item_centres(const mk_stamp *st, float pw, float ph, float bw, float bh, float gap, float *cx, float *cy)
{
    int n = 0, r, c, nr, nc;
    float mx = MK_MM_TO_PT(st->margin_x_mm), my = MK_MM_TO_PT(st->margin_y_mm);
    if (!st->tile) { mk_stamp_anchor_centre(st->anchor, pw, ph, bw, bh, mx, my, &cx[0], &cy[0]); return 1; }
    nr = (int)(ph / (bh + gap)) / 2 + 2;
    nc = (int)(pw / (bw + gap)) / 2 + 2;
    for (r = -nr; r <= nr; r++)
        for (c = -nc; c <= nc; c++) {
            float x = pw / 2 + (float)c * (bw + gap) + ((r & 1) ? (bw + gap) / 2 : 0), y = ph / 2 + (float)r * (bh + gap);
            if (x + bw / 2 < 0 || x - bw / 2 > pw || y + bh / 2 < 0 || y - bh / 2 > ph || n == MK_MAX_TILES) continue;
            cx[n] = x; cy[n] = y; n++;
        }
    return n;
}

static void note_fonts(fz_context *ctx, apply_arg *a, pdf_obj *resources)
{
    pdf_obj *fd = pdf_dict_get(ctx, resources, PDF_NAME(Font));
    int k, j;
    for (k = 0; k < pdf_dict_len(ctx, fd); k++) {
        int num = pdf_to_num(ctx, pdf_dict_get_val(ctx, fd, k));
        for (j = 0; j < a->nfonts && a->fonts[j] != num; j++) { }
        if (j == a->nfonts) { ints_add(ctx, &a->fonts, &a->nfonts, &a->capfonts, num); a->res.fonts++; }
    }
}

/* The Form XObject for one page geometry and one text. box and ctm are pdf_page_obj_transform's; (pw, ph) the visible page. */
static pdf_obj *build_form(fz_context *ctx, pdf_document *doc, apply_arg *a, fz_rect box, fz_matrix ctm, float pw, float ph, const char *text)
{
    const mk_stamp *st = a->st;
    pdf_obj *resources = NULL, *form = NULL, *marker = NULL;
    fz_buffer *contents = NULL;
    fz_device *dev = NULL;
    fz_text *txt = NULL;
    glyph *g = NULL;
    fz_var(resources); fz_var(form); fz_var(marker); fz_var(contents); fz_var(dev); fz_var(txt); fz_var(g);
    fz_try(ctx) {
        float ang = st->angle == MK_ANGLE_DIAGONAL ? mk_stamp_diag_angle(pw, ph) : st->angle, size, bw, bh, w_em, asc = 0, desc = 0, h_em;
        float cx[MK_MAX_TILES], cy[MK_MAX_TILES], rgb[3];
        int n = 0, ng = 0, k;
        resources = pdf_new_dict(ctx, doc, 4);
        contents = fz_new_buffer(ctx, 512);
        dev = pdf_new_pdf_device(ctx, doc, fz_invert_matrix(ctm), resources, contents);
        rgb[0] = st->rgb[0]; rgb[1] = st->rgb[1]; rgb[2] = st->rgb[2];
        if (st->kind == MK_STAMP_IMAGE) {
            float W, H, ox, oy, ux, uy, vx, vy, r = ang * MK_PI_F / 180.0f;
            w_em = 1.0f; h_em = 1.0f / a->aspect;
            size = st->size > 0 ? st->size : mk_stamp_fit_size(w_em, h_em, ang, pw, ph, 0.8f);
            W = size * w_em; H = size * h_em;
            mk_stamp_rot_bbox(W, H, ang, &bw, &bh);
            n = item_centres(st, pw, ph, bw, bh, 0.3f * H, cx, cy);
            ux = cosf(r); uy = -sinf(r); vx = -sinf(r); vy = -cosf(r);
            for (k = 0; k < n; k++) {
                ox = cx[k] - (W / 2) * ux - (H / 2) * vx;
                oy = cy[k] - (W / 2) * uy - (H / 2) * vy;
                fz_fill_image(ctx, dev, a->img, fz_make_matrix(W * ux, W * uy, H * vx, H * vy, ox, oy), st->opacity, fz_default_color_params);
            }
        } else {
            g = (glyph *)fz_malloc(ctx, sizeof *g * MK_MAX_RUN);
            ng = layout_text(ctx, a, text, g, MK_MAX_RUN, &w_em, &asc, &desc);
            h_em = asc + desc;
            if (ng == 0 || w_em <= 0) ARG_FAIL(ctx, a, "STAMP_EMPTY", "The stamp text is empty after the tokens were filled in.");
            size = st->size > 0 ? st->size : mk_stamp_fit_size(w_em, h_em, ang, pw, ph, 0.8f);
            mk_stamp_rot_bbox(w_em * size, h_em * size, ang, &bw, &bh);
            n = item_centres(st, pw, ph, bw, bh, 0.6f * size, cx, cy);
            txt = fz_new_text(ctx);
            for (k = 0; k < n; k++) {
                float ox, oy;
                mk_stamp_baseline_origin(cx[k], cy[k], w_em * size, asc * size, desc * size, ang, &ox, &oy);
                show_run(ctx, txt, g, ng, size, ox, oy, ang);
            }
            fz_fill_text(ctx, dev, txt, fz_identity, fz_device_rgb(ctx), rgb, st->opacity, fz_default_color_params);
        }
        fz_close_device(ctx, dev);
        form = pdf_new_xobject(ctx, doc, box, fz_identity, resources, contents);
        marker = new_marker(ctx, doc, a, "Form");
        pdf_dict_puts(ctx, form, "MkStamp", pdf_dict_gets(ctx, marker, "MkStamp"));
        note_fonts(ctx, a, resources);
        a->res.xobjects++;
    }
    fz_always(ctx) {
        fz_drop_device(ctx, dev); fz_drop_text(ctx, txt); fz_drop_buffer(ctx, contents);
        pdf_drop_obj(ctx, resources); pdf_drop_obj(ctx, marker); fz_free(ctx, g);
    }
    fz_catch(ctx) { pdf_drop_obj(ctx, form); fz_rethrow(ctx); }
    return form;
}

/* ------------------------------------------------------------------ attaching a form to a page */

/* The page's own /Resources with an /XObject dictionary of its own (design 5.7.2 step 7). Pages that shared one resource object
 * and get the same form share one copy of it. */
static pdf_obj *private_xobjects(fz_context *ctx, pdf_document *doc, apply_arg *a, pdf_obj *pageobj, int form_no)
{
    pdf_obj *res = pdf_dict_get(ctx, pageobj, PDF_NAME(Resources)), *copy = NULL, *xo = NULL, *ref = NULL;
    int num = pdf_is_indirect(ctx, res) ? pdf_to_num(ctx, res) : 0, k;
    if (num && (k = find_res(a, num, form_no)) >= 0) {
        pdf_dict_put(ctx, pageobj, PDF_NAME(Resources), a->ress[k].copy);
        return pdf_dict_get(ctx, a->ress[k].copy, PDF_NAME(XObject));
    }
    fz_var(copy); fz_var(xo); fz_var(ref);
    fz_try(ctx) {
        pdf_obj *old_xo;
        copy = pdf_is_dict(ctx, res) ? pdf_copy_dict(ctx, res) : pdf_new_dict(ctx, doc, 2);
        old_xo = pdf_dict_get(ctx, copy, PDF_NAME(XObject));
        xo = pdf_is_dict(ctx, old_xo) ? pdf_copy_dict(ctx, old_xo) : pdf_new_dict(ctx, doc, 2);
        pdf_dict_put(ctx, copy, PDF_NAME(XObject), xo);
        if (num) {
            finder_room(ctx, &a->res_by, a->nress, res_hash, a);
            ref = pdf_add_object(ctx, doc, copy);
            if (a->nress == a->capress) { a->capress = a->capress ? a->capress * 2 : 16; a->ress = (res_entry *)fz_realloc(ctx, a->ress, (size_t)a->capress * sizeof *a->ress); }
            a->ress[a->nress].num = num; a->ress[a->nress].form = form_no; a->ress[a->nress].copy = ref; a->ress[a->nress].hash = hash_pair(num, form_no);
            finder_add(&a->res_by, a->ress[a->nress].hash, a->nress);
            a->nress++;
            ref = NULL;                                  /* owned by the cache now */
            pdf_dict_put(ctx, pageobj, PDF_NAME(Resources), a->ress[a->nress - 1].copy);
        } else pdf_dict_put(ctx, pageobj, PDF_NAME(Resources), copy);
    }
    fz_always(ctx) { pdf_drop_obj(ctx, copy); pdf_drop_obj(ctx, ref); }
    fz_catch(ctx) { pdf_drop_obj(ctx, xo); fz_rethrow(ctx); }
    pdf_drop_obj(ctx, xo);
    return pdf_dict_get(ctx, pdf_dict_get(ctx, pageobj, PDF_NAME(Resources)), PDF_NAME(XObject));
}

static void attach_form(fz_context *ctx, pdf_document *doc, apply_arg *a, pdf_obj *pageobj, pdf_obj *form, int form_no)
{
    char name[40], body[160];
    pdf_obj *xo, *old, *arr = NULL, *draw = NULL;
    int k, n;
    snprintf(name, sizeof name, "Mk%s_%d", a->id, form_no);
    xo = private_xobjects(ctx, doc, a, pageobj, form_no);
    old = pdf_dict_gets(ctx, xo, name);
    if (!old) pdf_dict_puts(ctx, xo, name, form);
    else if (pdf_to_num(ctx, old) != pdf_to_num(ctx, form)) ARG_FAIL(ctx, a, "STAMP_NAME_TAKEN", "The page already has a resource named %s.", name);   /* a shared copy that an earlier page of this stamp filled */

    snprintf(body, sizeof body, "/Artifact <</Type /Pagination /Subtype /%s>> BDC\nq\n/%s Do\nQ\nEMC\n", a->kind_sub, name);
    old = pdf_dict_get(ctx, pageobj, PDF_NAME(Contents));
    fz_var(arr); fz_var(draw);
    fz_try(ctx) {
        draw = add_stream(ctx, doc, a, "Draw", body);
        arr = pdf_new_array(ctx, doc, 8);
        if (a->st->under) pdf_array_push(ctx, arr, draw);
        else {
            if (!a->guard_q) { a->guard_q = add_stream(ctx, doc, a, "Guard", "q\n"); a->guard_Q = add_stream(ctx, doc, a, "Guard", "Q\n"); }
            pdf_array_push(ctx, arr, a->guard_q);
        }
        if (pdf_is_array(ctx, old)) { n = pdf_array_len(ctx, old); for (k = 0; k < n; k++) pdf_array_push(ctx, arr, pdf_array_get(ctx, old, k)); }
        else if (old && !pdf_is_null(ctx, old)) pdf_array_push(ctx, arr, old);
        if (!a->st->under) { pdf_array_push(ctx, arr, a->guard_Q); pdf_array_push(ctx, arr, draw); }
        pdf_dict_put(ctx, pageobj, PDF_NAME(Contents), arr);
    }
    fz_always(ctx) { pdf_drop_obj(ctx, arr); pdf_drop_obj(ctx, draw); }
    fz_catch(ctx) fz_rethrow(ctx);
    a->res.streams++;
}

/* ------------------------------------------------------------------ ToUnicode of the glyphs used */

/* MuPDF writes a ToUnicode map for every glyph of the font (50 KB for Malgun Gothic) and subsetting leaves it alone. The stamp
 * needs only the glyphs it used, so a map of those replaces it and a stamp costs a few KB instead of 55. The font object is the
 * one the device found: pdf_add_cid_font returns the cached object for the same font file. Readers extract text through this map. */
static int cmp_int_pair(const void *x, const void *y) { return ((const int *)x)[0] - ((const int *)y)[0]; }

static void append_utf16(fz_context *ctx, fz_buffer *b, int cp)
{
    if (cp >= 0x10000) { int v = cp - 0x10000; fz_append_printf(ctx, b, "%04X%04X", 0xD800 + (v >> 10), 0xDC00 + (v & 0x3FF)); }
    else fz_append_printf(ctx, b, "%04X", cp);
}

static void trim_to_unicode(fz_context *ctx, pdf_document *doc, apply_arg *a)
{
    int u, k;
    for (u = 0; u < a->nuses; u++) {
        font_use *fu = &a->uses[u];
        int *pairs = NULL;
        fz_buffer *b = NULL;
        pdf_obj *fobj = NULL;
        fz_var(pairs); fz_var(b); fz_var(fobj);
        fz_try(ctx) {
            pairs = (int *)fz_malloc(ctx, sizeof *pairs * 2 * (size_t)(fu->n ? fu->n : 1));
            for (k = 0; k < fu->n; k++) { pairs[2 * k] = fu->gid[k]; pairs[2 * k + 1] = fu->cp[k]; }
            qsort(pairs, (size_t)fu->n, 2 * sizeof *pairs, cmp_int_pair);
            b = fz_new_buffer(ctx, 256);
            fz_append_string(ctx, b, "/CIDInit /ProcSet findresource begin\n12 dict begin\nbegincmap\n/CIDSystemInfo <</Registry (Adobe)/Ordering (UCS)/Supplement 0>> def\n"
                                     "/CMapName /Adobe-Identity-UCS def\n/CMapType 2 def\n1 begincodespacerange\n<0000> <FFFF>\nendcodespacerange\n");
            for (k = 0; k < fu->n; k += 100) {
                int m = fu->n - k < 100 ? fu->n - k : 100, j;
                fz_append_printf(ctx, b, "%d beginbfchar\n", m);
                for (j = 0; j < m; j++) {
                    fz_append_printf(ctx, b, "<%04X> <", pairs[2 * (k + j)]);
                    append_utf16(ctx, b, pairs[2 * (k + j) + 1]);
                    fz_append_string(ctx, b, ">\n");
                }
                fz_append_string(ctx, b, "endbfchar\n");
            }
            fz_append_string(ctx, b, "endcmap\nCMapName currentdict /CMap defineresource pop\nend\nend\n");
            fobj = pdf_add_cid_font(ctx, doc, fu->font);
            mk_put_to_unicode(ctx, doc, fobj, b);
            mk_subset_added_font(ctx, doc, fobj, fu->gid, fu->n);               /* decision 0006: the font is subset here, never at save */
        }
        fz_always(ctx) { fz_free(ctx, pairs); fz_drop_buffer(ctx, b); pdf_drop_obj(ctx, fobj); }
        fz_catch(ctx) fz_rethrow(ctx);
    }
    drop_tables(ctx, doc);                                                      /* the cached font objects are subsets now: no other add may take them */
}

/* ------------------------------------------------------------------ the operation */

static void apply_body(fz_context *ctx, mk_session *s, void *argp)
{
    apply_arg *a = (apply_arg *)argp;
    pdf_document *doc = s->pdf;
    const mk_stamp *st = a->st;
    int i, idx = 0, k;
    char text[MK_MAX_RUN], key[MK_MAX_RUN + 200];
    stamp_list existing = { NULL, 0, 0 };

    drop_tables(ctx, doc);
    fz_var(existing);
    fz_try(ctx) {
        char stamp[32];
        int next = 1;
        scan_stamps(ctx, doc, &existing);
        for (k = 0; k < existing.n; k++) if (existing.v[k].id[0] == 'S' && atoi(existing.v[k].id + 1) >= next) next = atoi(existing.v[k].id + 1) + 1;
        snprintf(a->id, sizeof a->id, "S%d", next);
        mk_os_local_time(stamp, sizeof stamp);                       /* yyyymmdd-HHMMSS */
        snprintf(a->created, sizeof a->created, "D:%.8s%.6s", stamp, stamp + 9);
    }
    fz_always(ctx) list_free(ctx, &existing);
    fz_catch(ctx) fz_rethrow(ctx);
    snprintf(a->res.id, sizeof a->res.id, "%s", a->id);

    for (i = 0; i < a->npages; i++) {
        pdf_obj *pageobj, *form = NULL;
        fz_rect box, vis;
        fz_matrix ctm;
        mk_stamp_fields f;
        int number, total, found;
        unsigned hash;
        long bates;
        if (!a->sel[i]) continue;
        pageobj = pdf_lookup_page_obj(ctx, doc, i);
        pdf_flatten_inheritable_page_items(ctx, pageobj);
        pdf_page_obj_transform(ctx, pageobj, &box, &ctm);
        vis = fz_transform_rect(box, ctm);

        memset(&f, 0, sizeof f);
        mk_stamp_numbers(a->ex ? a->ex->page_start : 0, idx, a->n_sel, i, a->npages, &number, &total);
        f.page = number; f.pages = total;
        snprintf(f.file, sizeof f.file, "%s", a->file);
        {
            char t[32];
            mk_os_local_time(t, sizeof t);
            snprintf(f.date, sizeof f.date, "%.4s-%.2s-%.2s", t, t + 4, t + 6);
        }
        bates = (long)st->bates_start + idx;
        mk_bates_format(st->bates_prefix, st->bates_suffix, st->bates_digits, bates, f.bates, sizeof f.bates);
        if (mk_stamp_expand(st->text, &f, text, sizeof text) != 0) ARG_FAIL(ctx, a, "STAMP_TOO_LONG", "The stamp text is too long once the tokens are filled in.");

        snprintf(key, sizeof key, "%.3f,%.3f,%.3f,%.3f|%.4f,%.4f,%.4f,%.4f,%.3f,%.3f|%s", box.x0, box.y0, box.x1, box.y1, ctm.a, ctm.b, ctm.c, ctm.d, ctm.e, ctm.f, text);
        hash = hash_text(key);
        found = find_form(a, hash, key);
        if (found < 0) {
            finder_room(ctx, &a->form_by, a->nforms, form_hash, a);
            form = build_form(ctx, doc, a, box, ctm, vis.x1 - vis.x0, vis.y1 - vis.y0, text);
            if (a->nforms == a->capforms) { a->capforms = a->capforms ? a->capforms * 2 : 16; a->forms = (form_entry *)fz_realloc(ctx, a->forms, (size_t)a->capforms * sizeof *a->forms); }
            a->forms[a->nforms].key = fz_strdup(ctx, key);
            a->forms[a->nforms].form = form;
            a->forms[a->nforms].hash = hash;
            finder_add(&a->form_by, hash, a->nforms);
            found = a->nforms++;
        }
        attach_form(ctx, doc, a, pageobj, a->forms[found].form, found);
        mk_mark_changed(s, i);
        a->res.pages++;
        idx++;
    }
    trim_to_unicode(ctx, doc, a);
}

static void free_arg(fz_context *ctx, apply_arg *a)
{
    int k;
    for (k = 0; k < a->nforms; k++) { fz_free(ctx, a->forms[k].key); pdf_drop_obj(ctx, a->forms[k].form); }
    for (k = 0; k < a->nress; k++) pdf_drop_obj(ctx, a->ress[k].copy);
    for (k = 0; k < a->nuses; k++) { fz_free(ctx, a->uses[k].gid); fz_free(ctx, a->uses[k].cp); fz_drop_font(ctx, a->uses[k].font); }
    fz_free(ctx, a->forms); fz_free(ctx, a->ress); fz_free(ctx, a->fonts); fz_free(ctx, a->uses);
    fz_free(ctx, a->form_by.at); fz_free(ctx, a->res_by.at);
    pdf_drop_obj(ctx, a->guard_q); pdf_drop_obj(ctx, a->guard_Q);
    fz_drop_font(ctx, a->font);
    fz_drop_image(ctx, a->img);
}

static const char *base_name(const char *path)
{
    const char *p = path ? path : "", *q;
    for (q = p; *q; q++) if (*q == '\\' || *q == '/') p = q + 1;
    return p;
}

mk_status mk_stamp_apply_ex(mk_session *s, const mk_stamp *st, const mk_stamp_ext *ex, mk_stamp_result *res)
{
    apply_arg a;
    mk_status rc;
    char err[200];
    int npages;
    fz_context *ctx;

    if (!s || !st) return MK_E_ARG;
    ctx = s->ctx;
    if (st->kind < MK_STAMP_WATERMARK || st->kind > MK_STAMP_IMAGE) return mk_fail(s, MK_E_ARG, "USAGE", "unknown stamp kind %d", st->kind);
    if (!memchr(st->text, 0, sizeof st->text) || !memchr(st->image_path, 0, sizeof st->image_path) || !memchr(st->font_family, 0, sizeof st->font_family) ||
        !memchr(st->page_range, 0, sizeof st->page_range))
        return mk_fail(s, MK_E_ARG, "USAGE", "a stamp text is not terminated");
    if (!(st->opacity > 0.0f && st->opacity <= 1.0f)) return mk_fail(s, MK_E_ARG, "USAGE", "opacity must be above 0 and at most 1");
    if (!(st->size >= 0.0f && st->size < 2000.0f)) return mk_fail(s, MK_E_ARG, "USAGE", "size must be 0 (fit the page) or a number of points below 2000");
    if (st->angle != MK_ANGLE_DIAGONAL && !(st->angle >= -360.0f && st->angle <= 360.0f)) return mk_fail(s, MK_E_ARG, "USAGE", "angle must be diag or between -360 and 360 degrees");
    if (st->anchor < MK_ANCHOR_TL || st->anchor > MK_ANCHOR_BR) return mk_fail(s, MK_E_ARG, "USAGE", "anchor must be 0..8");
    if (!(st->margin_x_mm >= 0 && st->margin_x_mm < 500 && st->margin_y_mm >= 0 && st->margin_y_mm < 500)) return mk_fail(s, MK_E_ARG, "USAGE", "margins must be between 0 and 500 mm");
    if (st->rgb[0] < 0 || st->rgb[0] > 1 || st->rgb[1] < 0 || st->rgb[1] > 1 || st->rgb[2] < 0 || st->rgb[2] > 1) return mk_fail(s, MK_E_ARG, "USAGE", "colour components must be between 0 and 1");
    if (st->odd_even < MK_STAMP_ALL || st->odd_even > MK_STAMP_EVEN || st->skip_first < 0) return mk_fail(s, MK_E_ARG, "USAGE", "odd_even must be 0..2 and skip_first not negative");
    if (st->kind == MK_STAMP_IMAGE ? !st->image_path[0] : (!st->text[0] && st->kind != MK_STAMP_PAGENO && st->kind != MK_STAMP_BATES))
        return mk_fail(s, MK_E_ARG, "USAGE", st->kind == MK_STAMP_IMAGE ? "an image stamp needs an image file" : "the stamp has no text");

    memset(&a, 0, sizeof a);
    a.st = st;
    a.ex = ex;
    snprintf(a.file, sizeof a.file, "%s", base_name(s->path));
    npages = mk_page_count(s);
    a.npages = npages;
    a.sel = (unsigned char *)calloc((size_t)npages + 1, 1);
    if (!a.sel) return mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory");
    a.n_sel = mk_stamp_select_pages(st->page_range, npages, st->odd_even, st->skip_first, a.sel, err, sizeof err);
    if (a.n_sel < 0) { rc = mk_fail(s, MK_E_ARG, "PAGE_RANGE", "%s", err); goto done; }
    if (a.n_sel == 0) { rc = mk_fail(s, MK_E_ARG, "STAMP_NO_PAGES", "No page matches the page range, odd/even choice and skipped pages, so there is nothing to stamp."); goto done; }
    if (st->kind == MK_STAMP_HEADER || st->kind == MK_STAMP_FOOTER) snprintf(a.kind_sub, sizeof a.kind_sub, "%s", st->kind == MK_STAMP_HEADER ? "Header" : "Footer");
    else if (st->kind == MK_STAMP_WATERMARK || st->kind == MK_STAMP_IMAGE) snprintf(a.kind_sub, sizeof a.kind_sub, "Watermark");
    else snprintf(a.kind_sub, sizeof a.kind_sub, "%s", st->anchor <= MK_ANCHOR_TR ? "Header" : "Footer");

    if (st->kind == MK_STAMP_IMAGE) {
        unsigned char *bytes = NULL;
        size_t len = 0;
        mk_oserr e;
        fz_buffer *buf = NULL;
        if (mk_os_read_all(st->image_path, MK_MAX_FILE, &bytes, &len, &e) != 0) { rc = mk_fail(s, MK_E_IO, "FILE_NOT_FOUND", "The image could not be read: %s", st->image_path); goto done; }
        fz_var(buf);
        fz_try(ctx) {
            buf = fz_new_buffer_from_copied_data(ctx, bytes, len);
            a.img = fz_new_image_from_buffer(ctx, buf);
            a.aspect = a.img->h > 0 ? (float)a.img->w / (float)a.img->h : 1.0f;
        }
        fz_always(ctx) { fz_drop_buffer(ctx, buf); free(bytes); }
        fz_catch(ctx) { rc = mk_fail_fz(s, ctx, MK_E_FORMAT, "IMAGE_UNREADABLE", "The file is not an image Meok can read"); goto done; }
        if (!(a.aspect > 0.0f)) { rc = mk_fail(s, MK_E_FORMAT, "IMAGE_UNREADABLE", "The image has no size."); goto done; }
    } else if ((rc = load_font(s, st->font_family, st->bold, &a.font)) != MK_OK) goto done;

    rc = mk_run_op(s, "stamp.apply", apply_body, &a);
    if (rc != MK_OK && a.code[0]) rc = mk_fail(s, MK_E_ARG, a.code, "%s", a.msg);
    if (rc == MK_OK) {
        if (res) *res = a.res;
    }
done:
    free_arg(ctx, &a);
    free(a.sel);
    return rc;
}

mk_status mk_stamp_apply(mk_session *s, const mk_stamp *st, char *id_out, int cap)
{
    mk_stamp_result r;
    mk_status rc = mk_stamp_apply_ex(s, st, NULL, &r);
    if (rc == MK_OK && id_out && cap > 0) snprintf(id_out, (size_t)cap, "%s", r.id);
    return rc;
}

/* ------------------------------------------------------------------ list and remove */

mk_status mk_stamp_list(mk_session *s, mk_json_out *out)
{
    stamp_list l = { NULL, 0, 0 };
    mk_status st = MK_OK;
    int i, k;
    if (!s || !out) return MK_E_ARG;
    fz_try(s->ctx) scan_stamps(s->ctx, s->pdf, &l);
    fz_catch(s->ctx) { st = mk_fail_fz(s, s->ctx, MK_E_INTERNAL, "INTERNAL", "The stamps could not be listed"); }
    if (st == MK_OK) {
        mk_json_begin_array(out);
        for (i = 0; i < l.n; i++) {
            const stamp_info *si = &l.v[i];
            mk_json_begin_object(out);
            mk_json_kstr(out, "id", si->id);
            mk_json_kstr(out, "kind", si->kind);
            mk_json_kstr(out, "created", si->created);
            mk_json_kstr(out, "text", si->text);
            mk_json_key(out, "pages");
            mk_json_begin_array(out);
            for (k = 0; k < si->np; k++) mk_json_int(out, si->pages[k]);
            mk_json_end_array(out);
            mk_json_kint(out, "page_count", si->np);
            mk_json_kint(out, "xobjects", si->nf);
            mk_json_end_object(out);
        }
        mk_json_end_array(out);
    }
    fz_try(s->ctx) list_free(s->ctx, &l);
    fz_catch(s->ctx) { }
    return st;
}

typedef struct { const char *id; int removed_pages; int removed_streams; int removed_forms; } remove_arg;

static void remove_body(fz_context *ctx, mk_session *s, void *argp)
{
    remove_arg *r = (remove_arg *)argp;
    pdf_document *doc = s->pdf;
    int i, k, n = pdf_count_pages(ctx, doc);
    for (i = 0; i < n; i++) {
        pdf_obj *page = pdf_lookup_page_obj(ctx, doc, i), *contents = pdf_dict_get(ctx, page, PDF_NAME(Contents)), *res, *xo;
        int touched = 0;
        if (pdf_is_array(ctx, contents)) {
            for (k = pdf_array_len(ctx, contents) - 1; k >= 0; k--)
                if (is_stamp_dict(ctx, pdf_array_get(ctx, contents, k), r->id)) { pdf_array_delete(ctx, contents, k); r->removed_streams++; touched = 1; }
            if (touched) {
                int left = pdf_array_len(ctx, contents);
                if (left == 0) pdf_dict_del(ctx, page, PDF_NAME(Contents));
                else if (left == 1) pdf_dict_put(ctx, page, PDF_NAME(Contents), pdf_array_get(ctx, contents, 0));
            }
        }
        res = pdf_dict_get(ctx, page, PDF_NAME(Resources));
        xo = pdf_dict_get(ctx, res, PDF_NAME(XObject));
        for (k = pdf_dict_len(ctx, xo) - 1; k >= 0; k--)
            if (is_stamp_dict(ctx, pdf_dict_get_val(ctx, xo, k), r->id)) { pdf_dict_del(ctx, xo, pdf_dict_get_key(ctx, xo, k)); r->removed_forms++; touched = 1; }
        if (touched) { mk_mark_changed(s, i); r->removed_pages++; }
    }
}

mk_status mk_stamp_remove(mk_session *s, const char *id)
{
    stamp_list l = { NULL, 0, 0 };
    remove_arg r;
    mk_status st = MK_OK;
    int found = 0, i;
    if (!s) return MK_E_ARG;
    fz_try(s->ctx) scan_stamps(s->ctx, s->pdf, &l);
    fz_catch(s->ctx) st = mk_fail_fz(s, s->ctx, MK_E_INTERNAL, "INTERNAL", "The stamps could not be listed");
    for (i = 0; i < l.n; i++) if (!id || strcmp(id, "*") == 0 || strcmp(l.v[i].id, id) == 0) found++;
    fz_try(s->ctx) list_free(s->ctx, &l);
    fz_catch(s->ctx) { }
    if (st != MK_OK) return st;
    if (!found) return id && strcmp(id, "*") != 0 ? mk_fail(s, MK_E_ARG, "STAMP_NOT_FOUND", "This document has no Meok stamp %s. A stamp can be removed until the page content is rewritten (for example by a redaction).", id)
                                                  : mk_fail(s, MK_E_ARG, "STAMP_NOT_FOUND", "This document has no Meok stamp to remove.");
    memset(&r, 0, sizeof r);
    r.id = id;
    st = mk_run_op(s, "stamp.remove", remove_body, &r);
    return st;
}
