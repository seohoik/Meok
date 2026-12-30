/* mk_verify_np.c: V3 (targets gone from everything that is not page text) and the items of V7 that need the object model (design 5.6, 5.4.4, 5.5; WP-1.8).
 *
 * V3 does not look for the places that sanitise knows (annotations, Info, ...). It reads EVERY string object of the saved file and every XML stream (XMP), and searches
 * each with the tolerant find of V2; a place is named afterwards from what points to the object (an annotation of page 3, a bookmark, the Info dictionary, a page label
 * range, a Meok stamp). So a place that nobody thought of (carried items C12 /MkStamp /Text and C24 page-label prefixes) is covered as well as the listed ones, and a
 * sanitise step that missed an item shows up as a failure here. The sanitise items that were applied are then checked to be absent, as a second proof. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_redact.h"
#include "mk_text.h"
#include "mk_verify_int.h"

typedef struct { unsigned char *role; int *page; int n; int built; } roles;
enum { R_NONE, R_INFO, R_XMP, R_ANNOT, R_OUTLINE, R_FIELD, R_ATTACH, R_CONTENTS, R_PAGE, R_CATALOG, R_PATTERN, R_FORM, R_T3PROC, R_SMASK, R_IMAGE, R_TOUNI, R_FONTFILE, R_FONT, R_APPEAR, R_XFA, R_PART /* and the keys of mk_field_key: a text of a field that is an object of its own (1.1) */ };

static void mark(roles *r, int num, int role, int page)
{
    if (num > 0 && num < r->n && r->role[num] == R_NONE) { r->role[num] = (unsigned char)role; r->page[num] = page; }
}

static int mark_ref(fz_context *ctx, roles *r, pdf_obj *o, int role, int page)
{
    int num;
    if (!o || !pdf_is_indirect(ctx, o)) return 0;
    num = pdf_to_num(ctx, o);
    if (num <= 0 || num >= r->n || r->role[num] != R_NONE) return 0;
    mark(r, num, role, page);
    return 1;
}

static void walk_outline(fz_context *ctx, roles *r, pdf_obj *item, int depth)
{
    int guard = 0;
    while (item && !pdf_is_null(ctx, item) && guard++ < 100000) {
        int num = pdf_to_num(ctx, item);
        if (num > 0 && num < r->n) { if (r->role[num] == R_OUTLINE) return; r->role[num] = R_OUTLINE; }
        if (depth < 40) walk_outline(ctx, r, pdf_dict_get(ctx, item, PDF_NAME(First)), depth + 1);
        item = pdf_dict_get(ctx, item, PDF_NAME(Next));
    }
}

static void field_part(fz_context *ctx, void *arg, int key, pdf_obj *part) { mark_ref(ctx, (roles *)arg, part, R_PART + key, -1); }

static void walk_fields(fz_context *ctx, roles *r, pdf_obj *f, int depth)
{
    int i, n;
    pdf_obj *kids;
    if (!f || depth > 30) return;
    mark_ref(ctx, r, f, R_FIELD, -1);
    mk_field_parts(ctx, f, field_part, r);
    kids = pdf_dict_get(ctx, f, PDF_NAME(Kids));
    n = pdf_array_len(ctx, kids);
    for (i = 0; i < n; i++) walk_fields(ctx, r, pdf_array_get(ctx, kids, i), depth + 1);
}

static void walk_names(fz_context *ctx, roles *r, pdf_obj *node, int depth)
{
    int i, n;
    if (!node || depth > 20) return;
    n = pdf_array_len(ctx, pdf_dict_get(ctx, node, PDF_NAME(Names)));
    for (i = 1; i < n; i += 2) {
        pdf_obj *fs = pdf_array_get(ctx, pdf_dict_get(ctx, node, PDF_NAME(Names)), i);
        mark_ref(ctx, r, fs, R_ATTACH, -1);
        mark_ref(ctx, r, pdf_dict_getl(ctx, fs, PDF_NAME(EF), PDF_NAME(F), NULL), R_ATTACH, -1);
    }
    n = pdf_array_len(ctx, pdf_dict_get(ctx, node, PDF_NAME(Kids)));
    for (i = 0; i < n; i++) walk_names(ctx, r, pdf_array_get(ctx, pdf_dict_get(ctx, node, PDF_NAME(Kids)), i), depth + 1);
}

/* What a resource dictionary reaches: fonts (ToUnicode, font files, Type 3 glyph procedures), forms, images, tiling patterns and soft-mask groups. */
static void walk_res(fz_context *ctx, roles *r, pdf_obj *res, int page, int depth)
{
    int i, n;
    pdf_obj *d;
    if (!res || depth > 6 || !pdf_is_dict(ctx, res)) return;
    d = pdf_dict_get(ctx, res, PDF_NAME(Font));
    n = pdf_dict_len(ctx, d);
    for (i = 0; i < n; i++) {
        pdf_obj *f = pdf_dict_get_val(ctx, d, i), *df, *fd, *cp;
        int k, m;
        mark_ref(ctx, r, f, R_FONT, page);
        mark_ref(ctx, r, pdf_dict_get(ctx, f, PDF_NAME(ToUnicode)), R_TOUNI, page);
        df = pdf_array_get(ctx, pdf_dict_get(ctx, f, PDF_NAME(DescendantFonts)), 0);
        fd = pdf_dict_get(ctx, df ? df : f, PDF_NAME(FontDescriptor));
        mark_ref(ctx, r, pdf_dict_get(ctx, fd, PDF_NAME(FontFile)), R_FONTFILE, page);
        mark_ref(ctx, r, pdf_dict_get(ctx, fd, PDF_NAME(FontFile2)), R_FONTFILE, page);
        mark_ref(ctx, r, pdf_dict_get(ctx, fd, PDF_NAME(FontFile3)), R_FONTFILE, page);
        cp = pdf_dict_get(ctx, f, PDF_NAME(CharProcs));
        m = pdf_dict_len(ctx, cp);
        for (k = 0; k < m; k++) mark_ref(ctx, r, pdf_dict_get_val(ctx, cp, k), R_T3PROC, page);
        if (m > 0) walk_res(ctx, r, pdf_dict_get(ctx, f, PDF_NAME(Resources)), page, depth + 1);
    }
    d = pdf_dict_get(ctx, res, PDF_NAME(XObject));
    n = pdf_dict_len(ctx, d);
    for (i = 0; i < n; i++) {
        pdf_obj *x = pdf_dict_get_val(ctx, d, i), *st = pdf_dict_get(ctx, x, PDF_NAME(Subtype));
        int is_form = st && pdf_name_eq(ctx, st, PDF_NAME(Form));
        if (mark_ref(ctx, r, x, is_form ? R_FORM : R_IMAGE, page) && is_form) walk_res(ctx, r, pdf_dict_get(ctx, x, PDF_NAME(Resources)), page, depth + 1);
    }
    d = pdf_dict_get(ctx, res, PDF_NAME(Pattern));
    n = pdf_dict_len(ctx, d);
    for (i = 0; i < n; i++) {
        pdf_obj *x = pdf_dict_get_val(ctx, d, i);
        if (mark_ref(ctx, r, x, R_PATTERN, page)) walk_res(ctx, r, pdf_dict_get(ctx, x, PDF_NAME(Resources)), page, depth + 1);
    }
    d = pdf_dict_get(ctx, res, PDF_NAME(ExtGState));
    n = pdf_dict_len(ctx, d);
    for (i = 0; i < n; i++) {
        pdf_obj *g = pdf_dict_getl(ctx, pdf_dict_get_val(ctx, d, i), PDF_NAME(SMask), PDF_NAME(G), NULL);
        if (mark_ref(ctx, r, g, R_SMASK, page)) walk_res(ctx, r, pdf_dict_get(ctx, g, PDF_NAME(Resources)), page, depth + 1);
    }
}

static void build_roles(fz_context *ctx, pdf_document *doc, roles *r)
{
    pdf_obj *root = pdf_dict_get(ctx, pdf_trailer(ctx, doc), PDF_NAME(Root)), *tr = pdf_trailer(ctx, doc);
    int np = pdf_count_pages(ctx, doc), i, k;
    mark_ref(ctx, r, pdf_dict_get(ctx, tr, PDF_NAME(Info)), R_INFO, -1);
    mark_ref(ctx, r, pdf_dict_get(ctx, tr, PDF_NAME(Root)), R_CATALOG, -1);
    mark_ref(ctx, r, pdf_dict_get(ctx, root, PDF_NAME(Metadata)), R_XMP, -1);
    walk_outline(ctx, r, pdf_dict_getl(ctx, root, PDF_NAME(Outlines), PDF_NAME(First), NULL), 0);
    {
        pdf_obj *fl = pdf_dict_getl(ctx, root, PDF_NAME(AcroForm), PDF_NAME(Fields), NULL);
        for (i = 0; i < pdf_array_len(ctx, fl); i++) walk_fields(ctx, r, pdf_array_get(ctx, fl, i), 0);
        walk_res(ctx, r, pdf_dict_getl(ctx, root, PDF_NAME(AcroForm), PDF_NAME(DR), NULL), -1, 0);
    }
    walk_names(ctx, r, pdf_dict_getl(ctx, root, PDF_NAME(Names), PDF_NAME(EmbeddedFiles), NULL), 0);
    {
        pdf_obj *xfa = pdf_dict_getl(ctx, root, PDF_NAME(AcroForm), PDF_NAME(XFA), NULL);
        if (pdf_is_array(ctx, xfa)) { for (i = 1; i < pdf_array_len(ctx, xfa); i += 2) mark_ref(ctx, r, pdf_array_get(ctx, xfa, i), R_XFA, -1); }
        else mark_ref(ctx, r, xfa, R_XFA, -1);
    }
    for (i = 0; i < np; i++) {
        pdf_obj *po = pdf_lookup_page_obj(ctx, doc, i), *an = pdf_dict_get(ctx, po, PDF_NAME(Annots)), *ct = pdf_dict_get(ctx, po, PDF_NAME(Contents));
        pdf_obj *res = pdf_dict_get_inheritable(ctx, po, PDF_NAME(Resources));
        mark_ref(ctx, r, po, R_PAGE, i);
        for (k = 0; k < pdf_array_len(ctx, an); k++) {
            pdf_obj *a = pdf_array_get(ctx, an, k);
            mark_ref(ctx, r, a, R_ANNOT, i);
            mark_ref(ctx, r, pdf_dict_getl(ctx, a, PDF_NAME(FS), PDF_NAME(EF), PDF_NAME(F), NULL), R_ATTACH, i);
            mark_ref(ctx, r, pdf_dict_getl(ctx, a, PDF_NAME(AP), PDF_NAME(N), NULL), R_APPEAR, i);
        }
        if (pdf_is_array(ctx, ct)) { for (k = 0; k < pdf_array_len(ctx, ct); k++) mark_ref(ctx, r, pdf_array_get(ctx, ct, k), R_CONTENTS, i); }
        else mark_ref(ctx, r, ct, R_CONTENTS, i);
        walk_res(ctx, r, res, i, 0);
    }
}

static roles *roles_of(vctx *v)
{
    roles *r = (roles *)vk_cache_get(v);
    mk_session *s = vk_session(v);
    if (r) return r;
    r = (roles *)calloc(1, sizeof *r);
    if (!r || !s || !s->pdf) { free(r); return NULL; }
    fz_try(s->ctx) {
        r->n = pdf_xref_len(s->ctx, s->pdf);
        r->role = (unsigned char *)calloc((size_t)r->n + 1, 1);
        r->page = (int *)calloc((size_t)r->n + 1, sizeof(int));
        if (r->role && r->page) build_roles(s->ctx, s->pdf, r);
    }
    fz_catch(s->ctx) { }
    vk_cache_set(v, r);
    return r;
}

void vk_roles_free(void *p)
{
    roles *r = (roles *)p;
    if (!r) return;
    free(r->role); free(r->page); free(r);
}

/* Is the stream of object `num` plain text that no page paints (an attachment, an XMP packet, XFA data, or an uncategorised private stream that is not ObjStm/XRef/Image/Form)?
 * V8 reads digit targets in such a stream anywhere, not only inside strings (WP-4.6, C146). */
int vk_object_plain(vctx *v, int num)
{
    roles *r = roles_of(v);
    int role = r && num > 0 && num < r->n ? r->role[num] : R_NONE;
    if (role == R_ATTACH || role == R_XMP || role == R_XFA) return 1;
    if ((role == R_NONE || role >= R_PART) && num > 0) {
        mk_session *s = vk_session(v);
        if (s && s->pdf) {
            fz_context *ctx = s->ctx;
            int plain = 0;
            fz_try(ctx) {
                if (pdf_obj_num_is_stream(ctx, s->pdf, num)) {
                    pdf_obj *o = pdf_load_object(ctx, s->pdf, num);
                    pdf_obj *ty = pdf_dict_get(ctx, o, PDF_NAME(Type)), *st = pdf_dict_get(ctx, o, PDF_NAME(Subtype));
                    int skip = (ty && (pdf_name_eq(ctx, ty, PDF_NAME(ObjStm)) || pdf_name_eq(ctx, ty, PDF_NAME(XRef)))) ||
                               (st && (pdf_name_eq(ctx, st, PDF_NAME(Image)) || pdf_name_eq(ctx, st, PDF_NAME(Form))));
                    if (!skip) plain = 1;
                    pdf_drop_obj(ctx, o);
                }
            }
            fz_catch(ctx) { plain = 0; }
            return plain;
        }
    }
    return 0;
}

int vk_object_syntax(vctx *v, int num)
{
    roles *r = roles_of(v);
    switch (r && num > 0 && num < r->n ? r->role[num] : R_NONE) {
    case R_CONTENTS: case R_FORM: case R_PATTERN: case R_T3PROC: case R_SMASK: case R_APPEAR: return VK_SYNTAX_CONTENT;
    case R_TOUNI: return VK_SYNTAX_CMAP;
    default: return VK_SYNTAX_NONE;
    }
}

/* 1.1: how many bytes the pixels of picture `num` take once decoded, 0 when it is not a picture in the resources of a page (or of a form a page uses) or does not say its size. inflated: only
 * the Flate layer is undone, so a PNG predictor still has one byte in front of each row. */
size_t vk_object_pixels(vctx *v, int num, int inflated)
{
    roles *r = roles_of(v);
    mk_session *s = vk_session(v);
    size_t out = 0;
    if (!r || !s || !s->pdf || num <= 0 || num >= r->n || r->role[num] != R_IMAGE) return 0;
    fz_try(s->ctx) {
        fz_context *ctx = s->ctx;
        pdf_obj *o = pdf_new_indirect(ctx, s->pdf, num, 0), *cs = NULL, *dp;
        fz_colorspace *sp = NULL;
        fz_var(sp);
        fz_try(ctx) {
            int64_t w = pdf_dict_get_int(ctx, o, PDF_NAME(Width)), h = pdf_dict_get_int(ctx, o, PDF_NAME(Height)), bpc = pdf_dict_get_int(ctx, o, PDF_NAME(BitsPerComponent)), nc = 1;
            if (!pdf_name_eq(ctx, pdf_dict_get(ctx, o, PDF_NAME(Subtype)), PDF_NAME(Image)) || w <= 0 || h <= 0 || w > 1000000 || h > 1000000) break;
            if (pdf_dict_get_bool(ctx, o, PDF_NAME(ImageMask))) bpc = 1;
            else if ((cs = pdf_dict_get(ctx, o, PDF_NAME(ColorSpace))) != NULL) { sp = pdf_load_colorspace(ctx, cs); nc = fz_colorspace_n(ctx, sp); }
            if (bpc < 1 || bpc > 16 || nc < 1 || nc > 32) break;
            dp = pdf_dict_get(ctx, o, PDF_NAME(DecodeParms));
            if (pdf_is_array(ctx, dp)) dp = pdf_array_get(ctx, dp, 0);
            out = (size_t)((w * nc * bpc + 7) / 8 + (inflated && dp && pdf_dict_get_int(ctx, dp, PDF_NAME(Predictor)) >= 10)) * (size_t)h;
        }
        fz_always(ctx) { fz_drop_colorspace(ctx, sp); pdf_drop_obj(ctx, o); }
        fz_catch(ctx) out = 0;
    }
    fz_catch(s->ctx) out = 0;
    return out;
}

void vk_object_place(vctx *v, int num, char *en, size_t cen, char *ko, size_t cko, int *page)
{
    roles *r = roles_of(v);
    int role = r && num > 0 && num < r->n ? r->role[num] : R_NONE, pg = role && r ? r->page[num] : -1;
    *page = pg;
    if (role >= R_PART) { snprintf(en, cen, "form field /%s", mk_field_key(role - R_PART)); snprintf(ko, cko, "입력 양식"); return; }
    switch (role) {
    case R_INFO:    snprintf(en, cen, "document information"); snprintf(ko, cko, "문서 정보"); break;
    case R_XMP:     snprintf(en, cen, "XMP metadata"); snprintf(ko, cko, "XMP 메타데이터"); break;
    case R_ANNOT:   snprintf(en, cen, "annotation on page %d", pg + 1); snprintf(ko, cko, "%d쪽 주석", pg + 1); break;
    case R_OUTLINE: snprintf(en, cen, "bookmark"); snprintf(ko, cko, "책갈피"); break;
    case R_FIELD:   snprintf(en, cen, "form field"); snprintf(ko, cko, "입력 양식"); break;
    case R_ATTACH:  snprintf(en, cen, "attachment"); snprintf(ko, cko, "첨부 파일"); break;
    case R_CONTENTS: snprintf(en, cen, "contents of page %d", pg + 1); snprintf(ko, cko, "%d쪽 내용", pg + 1); break;
    case R_PAGE:    snprintf(en, cen, "page %d dictionary", pg + 1); snprintf(ko, cko, "%d쪽 정보", pg + 1); break;
    case R_CATALOG: snprintf(en, cen, "document catalogue"); snprintf(ko, cko, "문서 카탈로그"); break;
    case R_PATTERN: if (pg >= 0) snprintf(en, cen, "tiling pattern tile on page %d", pg + 1); else snprintf(en, cen, "tiling pattern tile"); snprintf(ko, cko, "무늬(패턴) 안"); break;
    case R_FORM:    if (pg >= 0) { snprintf(en, cen, "form XObject on page %d", pg + 1); snprintf(ko, cko, "%d쪽 양식 개체(XObject)", pg + 1); } else { snprintf(en, cen, "form XObject"); snprintf(ko, cko, "양식 개체(XObject)"); } break;
    case R_T3PROC:  snprintf(en, cen, "Type 3 glyph procedure"); snprintf(ko, cko, "Type 3 글자 모양"); break;
    case R_SMASK:   snprintf(en, cen, "soft mask group"); snprintf(ko, cko, "투명 마스크"); break;
    case R_IMAGE:   snprintf(en, cen, "image"); snprintf(ko, cko, "이미지"); break;
    case R_TOUNI:   snprintf(en, cen, "ToUnicode map of a font"); snprintf(ko, cko, "글꼴 글자 대응표(ToUnicode)"); break;
    case R_FONTFILE: snprintf(en, cen, "font file"); snprintf(ko, cko, "글꼴 파일"); break;
    case R_FONT:    snprintf(en, cen, "font"); snprintf(ko, cko, "글꼴"); break;
    case R_APPEAR:  snprintf(en, cen, "appearance of an annotation on page %d", pg + 1); snprintf(ko, cko, "%d쪽 주석 모양", pg + 1); break;
    case R_XFA:     snprintf(en, cen, "XFA form data"); snprintf(ko, cko, "XFA 양식 데이터"); break;
    default:        snprintf(en, cen, "object %d", num); snprintf(ko, cko, "개체 %d", num);
    }
}

typedef struct {
    vctx *v;
    fz_context *ctx;
    pdf_document *doc;
    unsigned char *used;
    unsigned char *own;                                                      /* 1.1: which objects have keys that the document chose (mk_verify_names.c) */
    enum { AT_PATH, AT_INKS, AT_LIST } at;                                   /* 1.1: the names being read stand where the path says, are inks, or are in an array that is an object by itself */
} npc;

static void place(npc *c, int num, const char *kp, char *out, size_t cap, char *ko, size_t cko, int *page)
{
    char e[80], k[80];
    const char *tail = strrchr(kp, '/');
    vk_object_place(c->v, num, e, sizeof e, k, sizeof k, page);
    if (strstr(kp, "/MkStamp")) {
        if (*page >= 0) { snprintf(out, cap, "stamp text of page %d (/MkStamp)", *page + 1); snprintf(ko, cko, "%d쪽 스탬프 글자", *page + 1); }
        else { snprintf(out, cap, "stamp text (/MkStamp, object %d)", num); snprintf(ko, cko, "스탬프 글자(개체 %d)", num); }
    } else if (strstr(kp, "/PageLabels")) { snprintf(out, cap, "page label prefix"); snprintf(ko, cko, "쪽 번호 접두어"); }
    else if (strstr(kp, "/EmbeddedFiles")) { snprintf(out, cap, "attachment %s", tail ? tail + 1 : ""); snprintf(ko, cko, "첨부 파일"); }
    else if (strstr(kp, "/Dests")) { snprintf(out, cap, "named destination %s", tail ? tail + 1 : ""); snprintf(ko, cko, "이동 위치 이름"); }
    else { int xmp = strcmp(e, "XMP metadata") == 0; snprintf(out, cap, "%s%s%s", e, tail && !xmp ? " " : "", tail && !xmp ? tail : ""); snprintf(ko, cko, "%s", k); }
}

/* A kept non-page entry excuses one occurrence of its text ONLY at its own place, and never for a globally confirmed target (WP-4.6, C145). */
static int kept_take(npc *c, int target, int pg, const char *where)
{
    const mk_verify_plan *pl = vk_plan(c->v);
    int i;
    if (vk_target_is_global(c->v, target)) return 0;
    for (i = 0; i < pl->n_kept; i++) {
        if (c->used[i] || pl->kept[i].page >= 0 || !pl->kept[i].text) continue;
        if (!mk_vp_kept_matches_place(&pl->kept[i], pg, where)) continue;
        if (vk_kept_text_matches(c->v, target, pl->kept[i].text)) { c->used[i] = 1; return i + 1; }
    }
    return 0;
}

static int check_one(npc *c, const char *utf8, int num, const char *kp)
{
    int n, i;
    vhit *h = vk_find_in_utf8(c->v, utf8, &n);
    if (n < 0) vk_cannot(c->v, V3, "out of memory while searching a string");
    if (vk_loose(c->v)) {                                                    /* V11 (1.0.1) reads the same strings */
        char where[112], ko[80];
        int pg;
        place(c, num, kp, where, sizeof where, ko, sizeof ko, &pg);
        vk_loose_text(c->v, vk_loose(c->v), utf8, num, pg, where, ko);
    }
    for (i = 0; i < n; i++) {
        char where[112], ko[80];
        int pg;
        place(c, num, kp, where, sizeof where, ko, sizeof ko, &pg);
        vk_found(c->v, V3, pg, num, h[i].target, kept_take(c, h[i].target, pg, where), where, ko, NULL);
    }
    free(h);
    return n;
}

/* A string is read plainly and through each decoding that a recipient applies at once (percent, numeric references, script escapes: mk_dec.c, the views of the sweep), and, when it holds tags
 * (an annotation's /RC, a field's /RV) and nothing was found in it as it stands, as the words a reader sees (1.0.1: a number of which one half is bold). */
static void check_text(npc *c, const char *utf8, int num, const char *kp)
{
    int kind, n;
    char *words;
    if (!utf8 || !utf8[0]) return;
    n = check_one(c, utf8, num, kp);
    for (kind = MK_DEC_PERCENT; kind < MK_DEC_KINDS; kind++) {
        mk_dec d;
        if (mk_dec_run(kind, utf8, &d) > 0) { n += check_one(c, d.s, num, kp); mk_dec_free(&d); }
    }
    if (n == 0 && (words = mk_markup_text(utf8)) != NULL) { check_one(c, words, num, kp); free(words); }
}

static void sweep(npc *c, pdf_obj *o, int num, char *kp, size_t kpn, int depth)
{
    fz_context *ctx = c->ctx;
    if (!o) return;
    if (depth > 40) { vk_note(c->v, V3, "some objects are nested too deeply to be read"); return; }      /* as deep as the sweep goes (1.1: it was 14) */
    if (pdf_is_string(ctx, o)) { check_text(c, pdf_to_text_string(ctx, o), num, kp); return; }
    if (pdf_is_name(ctx, o)) {                                               /* font names, destination names (WP-2.2) */
        const char *nm = pdf_to_name(ctx, o);
        if (strlen(nm) >= 3 && (c->at == AT_INKS || (c->at == AT_PATH && vk_own_value(kp, nm)) || !(vk_format_name(ctx, nm) || vk_standard_font(nm)))) check_text(c, nm, num, kp);          /* 1.1: not the words of the format */
        return;
    }
    if (pdf_is_dict(ctx, o)) {
        int i, n = pdf_dict_len(ctx, o);
        size_t len = strlen(kp);
        for (i = 0; i < n; i++) {
            pdf_obj *k = pdf_dict_get_key(ctx, o, i), *val = pdf_dict_get_val(ctx, o, i);
            const char *kn = pdf_to_name(ctx, k);
            if (kn && strlen(kn) >= 3 && (!vk_format_name(ctx, kn) || vk_own_key(ctx, c->doc, num, kp, kn, &c->own))) check_text(c, kn, num, kp);      /* a key that holds a confirmed string: old-style /Dests names (WP-2.2) */
            if (pdf_is_stream(ctx, val) && (pdf_name_eq(ctx, k, PDF_NAME(RC)) || pdf_name_eq(ctx, k, PDF_NAME(RV)) || pdf_name_eq(ctx, k, PDF_NAME(V)) || pdf_name_eq(ctx, k, PDF_NAME(DV)))) {       /* rich text in a stream (1.0.1), the value of a field in one (1.1) */
                char *rich = mk_rich_source(ctx, val);
                snprintf(kp + len, kpn - len, "/%s", kn);
                check_text(c, rich, num, kp);
                kp[len] = '\0';
                free(rich);
            }
            if (pdf_is_indirect(ctx, val)) continue;             /* its own object is visited on its own */
            snprintf(kp + len, kpn - len, "/%s", kn ? kn : "?");
            sweep(c, val, num, kp, kpn, depth + 1);
            kp[len] = '\0';
        }
    } else if (pdf_is_array(ctx, o)) {
        int i, n = pdf_array_len(ctx, o), was = c->at;
        pdf_obj *head = pdf_array_get(ctx, o, 0);
        int inks = pdf_name_eq(ctx, head, PDF_NAME(Separation)) || pdf_name_eq(ctx, head, PDF_NAME(DeviceN));                 /* [/Separation /NAME ..]: the second entry is chosen by the document */
        for (i = 0; i < n; i++) {
            pdf_obj *val = pdf_array_get(ctx, o, i);
            if (inks && i == 1) c->at = AT_INKS;
            else if (depth == 0 && !pdf_is_int(ctx, head)) c->at = AT_LIST;                                                    /* a colour space, a destination ..: a list of glyph names begins with a number */
            if (!pdf_is_indirect(ctx, val)) sweep(c, val, num, kp, kpn, depth + 1);
            c->at = was;
        }
    }
}

/* XML text as UTF-8 with numeric and the five named entities decoded; UTF-16 packets are converted. */
static char *xml_text(const unsigned char *b, size_t n)
{
    char *out = (char *)malloc(n * 3 + 4);
    size_t i = 0, k = 0;
    int u16 = n >= 2 && ((b[0] == 0xFE && b[1] == 0xFF) || (b[0] == 0xFF && b[1] == 0xFE)), le = u16 && b[0] == 0xFF;
    if (!out) return NULL;
    if (u16) {
        for (i = 2; i + 1 < n; i += 2) {
            unsigned cp = le ? (unsigned)(b[i] | (b[i + 1] << 8)) : (unsigned)((b[i] << 8) | b[i + 1]);
            k += (size_t)mk_utf8_put(out + k, cp);
        }
        out[k] = '\0';
    } else { memcpy(out, b, n); k = n; out[k] = '\0'; }
    /* entities, in place */
    {
        size_t r = 0, w = 0;
        while (r < k) {
            if (out[r] == '&') {
                char *semi = memchr(out + r, ';', k - r > 12 ? 12 : k - r);
                if (semi) {
                    size_t el = (size_t)(semi - (out + r));
                    unsigned cp = 0;
                    int ok = 0;
                    if (out[r + 1] == '#') { cp = (unsigned)strtoul(out + r + 2 + (out[r + 2] == 'x' ? 1 : 0), NULL, out[r + 2] == 'x' ? 16 : 10); ok = cp > 0; }
                    else if (el == 3 && !strncmp(out + r, "&lt", 3)) { cp = '<'; ok = 1; }
                    else if (el == 3 && !strncmp(out + r, "&gt", 3)) { cp = '>'; ok = 1; }
                    else if (el == 4 && !strncmp(out + r, "&amp", 4)) { cp = '&'; ok = 1; }
                    else if (el == 5 && !strncmp(out + r, "&quot", 5)) { cp = '"'; ok = 1; }
                    else if (el == 5 && !strncmp(out + r, "&apos", 5)) { cp = '\''; ok = 1; }
                    if (ok) { w += (size_t)mk_utf8_put(out + w, cp); r += el + 1; continue; }
                }
            }
            out[w++] = out[r++];
        }
        out[w] = '\0';
    }
    return out;
}

static int is_xml_stream(fz_context *ctx, pdf_obj *o)
{
    pdf_obj *st = pdf_dict_get(ctx, o, PDF_NAME(Subtype)), *ty = pdf_dict_get(ctx, o, PDF_NAME(Type));
    return (st && pdf_name_eq(ctx, st, PDF_NAME(XML))) || (ty && pdf_name_eq(ctx, ty, PDF_NAME(Metadata)));
}

static void absent(vctx *v, int page, const char *item, const char *en, const char *ko)
{
    char where[96];
    snprintf(where, sizeof where, "sanitise item still present: %s", item);
    vk_add(v, V3, SEV_FAIL, page, 0, -1, 0, where, en, ko);
}

/* The sanitise items that were applied must not be there (5.5): a second proof beside the search. */
static void san_held(vctx *v, fz_context *ctx, pdf_document *doc)
{
    const mk_verify_plan *pl = vk_plan(v);
    pdf_obj *root = pdf_dict_get(ctx, pdf_trailer(ctx, doc), PDF_NAME(Root)), *info = pdf_dict_get(ctx, pdf_trailer(ctx, doc), PDF_NAME(Info));
    int np = pdf_count_pages(ctx, doc), i, k, have_annots = 0, bad_js = 0;
    if (!pl->san_set) return;
    if (pl->san_info == MK_SAN_INFO_SHARE && info && (pdf_dict_get(ctx, info, PDF_NAME(Author)) || pdf_dict_get(ctx, info, PDF_NAME(Subject)) || pdf_dict_get(ctx, info, PDF_NAME(Keywords))))
        absent(v, -1, "document information", "Author, Subject or Keywords is still in the document information", "문서 정보에 작성자·주제·키워드가 남아 있습니다.");
    if (pl->san_info == MK_SAN_INFO_ALL && info && pdf_dict_len(ctx, info) > 0)
        absent(v, -1, "document information", "the document information dictionary still has entries", "문서 정보가 남아 있습니다.");
    if (pl->san_xmp == MK_SAN_REMOVE && pdf_dict_get(ctx, root, PDF_NAME(Metadata)))
        absent(v, -1, "XMP metadata", "the XMP metadata packet is still in the file", "XMP 메타데이터가 남아 있습니다.");
    if (pl->san_attach == MK_SAN_REMOVE && pdf_dict_getl(ctx, root, PDF_NAME(Names), PDF_NAME(EmbeddedFiles), NULL))
        absent(v, -1, "attachments", "the attachment name tree is still in the file", "첨부 파일이 남아 있습니다.");
    if (pl->san_js == MK_SAN_REMOVE && (pdf_dict_getl(ctx, root, PDF_NAME(Names), PDF_NAME(JavaScript), NULL) || pdf_dict_get(ctx, root, PDF_NAME(AA))))
        bad_js = 1;
    if (pl->san_js == MK_SAN_REMOVE && pdf_dict_gets(ctx, root, "OpenAction")) {
        pdf_obj *oa = pdf_dict_gets(ctx, root, "OpenAction");
        if (pdf_is_dict(ctx, oa) && pdf_dict_get(ctx, oa, PDF_NAME(S)) && pdf_name_eq(ctx, pdf_dict_get(ctx, oa, PDF_NAME(S)), PDF_NAME(JavaScript))) bad_js = 1;
    }
    if (bad_js) absent(v, -1, "JavaScript", "JavaScript or an additional action is still in the file", "스크립트가 남아 있습니다.");
    if (pl->san_bookmarks == MK_SAN_BM_ALL && pdf_dict_getl(ctx, root, PDF_NAME(Outlines), PDF_NAME(First), NULL))
        absent(v, -1, "bookmarks", "bookmarks are still in the file", "책갈피가 남아 있습니다.");
    if (pl->san_forms == MK_SAN_FORMS_FLATTEN && pdf_array_len(ctx, pdf_dict_getl(ctx, root, PDF_NAME(AcroForm), PDF_NAME(Fields), NULL)) > 0)
        absent(v, -1, "form fields", "form fields are still in the file", "입력 양식이 남아 있습니다.");
    if (pl->san_page_labels == MK_SAN_REMOVE && pdf_dict_get(ctx, root, PDF_NAME(PageLabels)))
        absent(v, -1, "page labels", "page labels (/PageLabels) are still in the file", "쪽 번호 접두어(/PageLabels)가 남아 있습니다.");
    for (i = 0; i < np; i++) {
        pdf_obj *an = pdf_dict_get(ctx, pdf_lookup_page_obj(ctx, doc, i), PDF_NAME(Annots));
        for (k = 0; k < pdf_array_len(ctx, an); k++) {
            pdf_obj *a = pdf_array_get(ctx, an, k), *st = pdf_dict_get(ctx, a, PDF_NAME(Subtype));
            int widget = st && pdf_name_eq(ctx, st, PDF_NAME(Widget)), link = st && pdf_name_eq(ctx, st, PDF_NAME(Link)), popup = st && pdf_name_eq(ctx, st, PDF_NAME(Popup));
            have_annots = 1;
            if (pl->san_authors == MK_SAN_REMOVE && !widget && pdf_dict_get(ctx, a, PDF_NAME(T))) { absent(v, i, "annotation authors", "an annotation still has an author", "주석 작성자가 남아 있습니다."); break; }
            if (pl->san_attach == MK_SAN_REMOVE && st && pdf_name_eq(ctx, st, PDF_NAME(FileAttachment))) { absent(v, i, "attachments", "a file attachment annotation is still on a page", "첨부 주석이 남아 있습니다."); break; }
            if ((pl->san_comments == MK_SAN_COMMENTS_REMOVE || pl->san_comments == MK_SAN_COMMENTS_FLATTEN) && st && !widget && !link && !popup) { absent(v, i, "comments", "a comment or markup annotation is still on a page", "주석이 남아 있습니다."); break; }
        }
    }
    (void)have_annots;
}

void vk_nonpage(vctx *v)
{
    npc c;
    fz_context *ctx;
    pdf_document *doc;
    int len, num;
    char kp[200];
    const mk_verify_plan *pl = vk_plan(v);
    if (vk_ntargets(v) > 0 || pl->san_set) vk_ran(v, V3);
    memset(&c, 0, sizeof c);
    c.v = v; c.ctx = ctx = vk_session(v)->ctx; c.doc = doc = vk_session(v)->pdf;
    if (!doc) { vk_cannot(v, V3, "not a PDF document"); return; }
    c.used = (unsigned char *)calloc((size_t)(pl->n_kept > 0 ? pl->n_kept : 1), 1);
    if (!c.used) { vk_cannot(v, V3, "out of memory"); return; }
    len = pdf_xref_len(ctx, doc);
    for (num = 1; num < len && (vk_ntargets(v) > 0 || vk_loose(v)); num++) {
        pdf_obj *o = NULL;
        fz_var(o);
        fz_try(ctx) {
            o = pdf_load_object(ctx, doc, num);
            if (o && !pdf_is_null(ctx, o)) {
                kp[0] = '\0';
                sweep(&c, o, num, kp, sizeof kp, 0);
                if (pdf_obj_num_is_stream(ctx, doc, num) && is_xml_stream(ctx, o)) {
                    fz_buffer *b = pdf_load_stream_number(ctx, doc, num);
                    unsigned char *data = NULL;
                    size_t n = fz_buffer_storage(ctx, b, &data);
                    char *t = n && n < MK_XMP_MAX ? xml_text(data, n) : NULL;
                    if (n >= MK_XMP_MAX) vk_note(v, V3, "an XMP packet is too large to be read as text; its bytes were searched (V8)");
                    check_text(&c, t, num, "/XMP");
                    free(t);
                    fz_drop_buffer(ctx, b);
                }
            }
        }
        fz_always(ctx) pdf_drop_obj(ctx, o);
        fz_catch(ctx) { vk_note(v, V3, "some objects could not be read"); }
    }
    fz_try(ctx) san_held(v, ctx, doc);
    fz_catch(ctx) vk_cannot(v, V3, "the sanitise items could not be checked");
    free(c.used);
    free(c.own);
}

/* V7, the mandatory clean-up of 5.4.4 (the revision count is in mk_verify_raw.c). */
void vk_cleanup(vctx *v)
{
    fz_context *ctx = vk_session(v)->ctx;
    pdf_document *doc = vk_session(v)->pdf;
    pdf_obj *root;
    int np, i, th = 0, sp = 0, pi = 0, md = 0, fv = 0, xfa = 0;
    if (!doc) return;
    fz_try(ctx) {
        root = pdf_dict_get(ctx, pdf_trailer(ctx, doc), PDF_NAME(Root));
        if (pdf_dict_get(ctx, root, PDF_NAME(StructTreeRoot)) || pdf_dict_gets(ctx, root, "MarkInfo"))
            vk_add(v, V7, SEV_FAIL, -1, 0, -1, 0, "structure tree", "the structure tree (/StructTreeRoot) is still in the file", "구조 정보(태그)가 남아 있습니다.");
        if (pdf_dict_get(ctx, root, PDF_NAME(PieceInfo)))
            vk_add(v, V7, SEV_FAIL, -1, 0, -1, 0, "private data", "private application data (/PieceInfo) is still on the catalogue", "응용 프로그램 전용 정보가 남아 있습니다.");
        np = pdf_count_pages(ctx, doc);
        for (i = 0; i < np; i++) {
            pdf_obj *po = pdf_lookup_page_obj(ctx, doc, i);
            if (pdf_dict_get(ctx, po, PDF_NAME(Thumb))) th++;
            if (pdf_dict_get(ctx, po, PDF_NAME(StructParents))) sp++;
            if (pdf_dict_get(ctx, po, PDF_NAME(PieceInfo))) pi++;
            if (pdf_dict_get(ctx, po, PDF_NAME(Metadata)) || pdf_dict_gets(ctx, po, "LastModified")) md++;
        }
        rd_forms_unshown(ctx, doc, 0, &fv, &xfa);                                                   /* 1.0.1: a value whose widget is gone is on no page, so no check of what the pages show can see it */
        if (fv) vk_add(v, V7, SEV_FAIL, -1, 0, -1, 0, "form fields", "a form field that no page shows still has its value", "화면에 보이지 않는 양식 값이 남아 있습니다.");
        if (xfa) vk_add(v, V7, SEV_FAIL, -1, 0, -1, 0, "XFA form data", "the XFA copy of the form values is still in the file", "XFA 양식 데이터가 남아 있습니다.");
        if (th) vk_add(v, V7, SEV_FAIL, -1, 0, -1, 0, "page thumbnails", "page thumbnails (/Thumb) are still in the file", "쪽 미리보기 그림이 남아 있습니다.");
        if (sp) vk_add(v, V7, SEV_FAIL, -1, 0, -1, 0, "structure tree", "pages still carry /StructParents", "구조 정보(태그)가 남아 있습니다.");
        if (pi || md) vk_add(v, V7, SEV_FAIL, -1, 0, -1, 0, "private data", "pages still carry /PieceInfo, /Metadata or /LastModified", "응용 프로그램 전용 정보가 남아 있습니다.");
    }
    fz_catch(ctx) vk_cannot(v, V7, "the clean-up items could not be checked");
}
