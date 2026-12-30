/* mk_textedit.c: replacing the original text of one run (design 5.7, WP-1.11).
 *
 * A run is a maximal sequence of characters of the text index (5.2) on one MuPDF line that share size and colour. The font may change inside it (1.0.2):
 * Word and 한글 write the digits and the Hangul of one sentence in two font objects, also when both are the same typeface, so that a run of one font was
 * "36" and not "36개월". Characters without a known code point (symbol fonts) still end a run where the font changes, and so does a line with more than
 * ED_MAX_FACES fonts. Replacing a run is ONE journal operation named "text.replace" (undo restores the original exactly):
 *   1. plan (no change yet): strip the common prefix and suffix of old and new text; give each new character one of the run's fonts (pick_face) and
 *      choose what to write that font with in three tiers (document font, same family from Windows, fallback 바탕 or 맑은 고딕). The document's font
 *      serves when it has the character, or when the page shows that character in it (a subset without a character map: the glyph is taken from the page).
 *      An unchanged suffix that has to move is drawn with the very glyphs it had; when that is not possible and its font would have to be substituted,
 *      it stays where it is and the new text has to fit in front of it. Lay the new glyphs out from the origin of the first changed character with the natural advance
 *      of the new font plus the run's own spacing (so justified lines keep their spacing); if the changed middle has another width the unchanged
 *      suffix is re-inserted shifted; if the text does not fit the room to the next object it is squeezed to 90 %, beyond that it is refused
 *      unless MK_RUN_FORCE is given. 1.1: the room also ends at the edge of the clip that the old text is drawn in (a table cell of many programs): beyond it
 *      the new text was in the file and not on the page. Forced, it goes after the page, where nothing cuts it.
 *   2. remove the old glyphs through the redaction path of WP-1.6 (mk_redact_text_only: no black box, annotations and links untouched, ActualText
 *      and ToUnicode as for a redaction).
 *   3. draw the new glyphs with a PDF device (the device's output is the text operators and the font resources of the new text). WP-2.9b (decision 0015):
 *      the operators go into the content stream at the place of the first removed run, so that every reader that follows the stream sees the new text where
 *      the old text was. The patched filter of MuPDF calls ed_at_removed there (inside the content stream that held the run: the page's, or the copy of a Form
 *      XObject that the redaction made); the call leaves a marker (a marked-content point, /MkIns<n> MP). ed_insert replaces the marker, after the removal's
 *      own bookkeeping (ActualText, ToUnicode), by q-local operators: the text state and the transparency state reset, the inverse of the stream's matrix, the
 *      device's output with its fonts renamed MkF<n> and added to the stream's own resources (ed_splice). The old placement is kept for the case in which no
 *      glyph is removed (the filter calls nothing: nothing in the stream marks the place) and as the test switch --test-append-text: the operators go into a
 *      Form XObject MkT<n> after the page, the page contents become [ q, original..., Q /MkT<n> Do ] and the page's resources are private first (ed_attach).
 *      The font is embedded as a CID font and cut to the glyphs used when it is added, with a ToUnicode map of exactly those glyphs (decision 0006: nothing
 *      here asks for a save-time subset). Pages that shared a resource dictionary are not affected.
 *   4. self-check: the page is indexed again; every untouched character has the same code point and the same quad within 0.01 pt, and what is
 *      new is exactly the glyphs just drawn. Otherwise the operation is abandoned and the page is as it was.
 * Not handled (refused or documented): invisible text, vertical writing, restricted documents; the new text, placed in the stream, is inside the clip and
 * the drawing order of the place of the old text (decision 0015; the appended form ignores both, as in WP-1.11), colours go through sRGB, Tr modes other
 * than fill are drawn as fill. */
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_priv.h"
#include "mk_redact.h"
#include "mk_text.h"

#define ED_MAX_NEW    1000
#define ED_TOL_EM     0.02f          /* a changed middle that differs in width by less than this leaves the suffix where it is */
#define ED_MIN_SCALE  0.9f           /* design 5.7.2 step 4 */
#define ED_MAX_FACES  8              /* fonts of one run */
#define ED_MAX_FONTS  32             /* fonts that draw: for every face the new text and the moved suffix may need one each, and tier 3 adds MuPDF's fallback fonts */
#define ED_MAX_CLIP   256            /* clips inside each other; what is deeper is not looked at */
#define ED_MAX_MAP    40                 /* fonts and graphics states of the device's output that ed_splice renames */

static int  g_fail_selfcheck;
static int  g_append;
static char g_hide[96];

void mk_textedit_test(int fail_selfcheck, const char *hide_family)
{
    g_fail_selfcheck = fail_selfcheck;
    snprintf(g_hide, sizeof g_hide, "%s", hide_family ? hide_family : "");
}

/* WP-2.9b test switch (hidden CLI switch --test-append-text): the form is appended after the page contents as before WP-2.9b. It is the control of the
 * stream-order tests (the oracle must fail on it) and the way back if the in-stream placement ever has to be switched off. */
void mk_textedit_test_append(int on) { g_append = on; }

/* ================================================================== a run of the index */

typedef struct { uint32_t cp; int gid; } ed_known;       /* a character that the page shows in a font, and its glyph there */

typedef struct {                                          /* one font of the run */
    int       id;                                         /* font_id of the text index */
    fz_font  *font;                                       /* kept; NULL when the second extraction did not find it */
    char      fname[96];
    int       embedded, truetype, subset, bold, italic, serif;
    ed_known *known; int nknown, cknown;
    int       map;                                        /* what the font's own character map is good for: 0 nothing, 1 ASCII, 2 everything (face_map) */
} ed_face;

typedef struct {
    mk_session  *s;
    mk_textpage *t;
    int          page, i0, i1, n;
    ed_face      face[ED_MAX_FACES];
    int          nface, mainf;            /* mainf: the font of most characters, the one the run is named after */
    unsigned char *fi;                    /* n: the font of old character k */
    int         *gid;                     /* n: its glyph in that font, -1 not known, -2 not one glyph for one character */
    float       *sw;                      /* n: the width (pt) of the outline drawn on top of the fill, how word processors make a bold that the font has not; 0 none; negative: outline only */
    int          wmode, invisible;
    float        ux, uy, vx, vy, ox, oy, size;     /* baseline direction, glyph up direction, origin of the first character (page space) */
    float        hx, hy;                  /* the em of the run along and across the baseline, in units of size (장평, Tz: narrower than it is high) */
    uint32_t     argb;
    fz_rect     *clip;                    /* n: 1.1: the box that old character k is shown in (page space), infinite when there is none */
    int         *ord;                     /* n: which of them the page draws first */
    float       *x;                       /* n + 1: start of old character k along u from the first origin; x[n] is the end of the run */
    uint32_t    *cp;
    mk_rect      box;
} ed_run;

static int is_sp(uint32_t c) { return c == ' ' || c == 0xA0 || c == 0x3000; }

/* Neighbours of one run. The relation is between neighbours only, so that a run is the same from whichever of its characters it is found. */
static int same_run(const mk_char *c, const mk_char *d, int one_font)
{
    if (c->line != d->line || fabsf(c->size - d->size) >= 0.01f || c->argb != d->argb) return 0;
    if (c->font_id == d->font_id) return 1;
    return !one_font && !((c->flags | d->flags) & MK_CH_UNMAPPED) && !((c->flags ^ d->flags) & MK_CH_INVISIBLE);
}

static void extent_of(const mk_textpage *t, int at, int one_font, int *i0, int *i1)
{
    int a = at, b = at + 1, k, ref;
    for (k = at - 1, ref = at; k >= 0 && t->ch[k].line == t->ch[at].line; k--) {        /* a gap that MuPDF turned into a space neither joins nor parts */
        if (t->ch[k].flags & MK_CH_SYNTHETIC) continue;
        if (!same_run(&t->ch[k], &t->ch[ref], one_font)) break;
        a = ref = k;
    }
    for (k = at + 1, ref = at; k < t->n && t->ch[k].line == t->ch[at].line; k++) {
        if (t->ch[k].flags & MK_CH_SYNTHETIC) continue;
        if (!same_run(&t->ch[ref], &t->ch[k], one_font)) break;
        ref = k; b = k + 1;
    }
    *i0 = a; *i1 = b;
}

/* `at` is not a synthetic character. */
static void ed_extent(const mk_textpage *t, int at, int *i0, int *i1)
{
    int id[ED_MAX_FACES], n = 0, k, j;
    extent_of(t, at, 0, i0, i1);
    for (k = *i0; k < *i1; k++) {
        if (t->ch[k].flags & MK_CH_SYNTHETIC) continue;
        for (j = 0; j < n && id[j] != t->ch[k].font_id; j++) { }
        if (j < n) continue;
        if (n == ED_MAX_FACES) { extent_of(t, at, 1, i0, i1); return; }
        id[n++] = t->ch[k].font_id;
    }
}

static void ed_free(ed_run *r)
{
    int f;
    for (f = 0; f < r->nface; f++) {
        if (r->s && r->face[f].font) fz_drop_font(r->s->ctx, r->face[f].font);
        free(r->face[f].known);
    }
    if (r->t) mk_text_free(r->t);
    free(r->x); free(r->cp); free(r->fi); free(r->gid); free(r->sw); free(r->clip); free(r->ord);
    memset(r, 0, sizeof *r);
}

static int known_gid(const ed_face *fc, uint32_t cp)
{
    int i;
    for (i = 0; i < fc->nknown; i++) if (fc->known[i].cp == cp) return fc->known[i].gid;
    return -1;
}

static void known_add(ed_face *fc, uint32_t cp, int gid)
{
    if (gid <= 0 || known_gid(fc, cp) >= 0) return;
    if (fc->nknown == fc->cknown) {
        int nc = fc->cknown ? fc->cknown * 2 : 64;
        ed_known *nk = (ed_known *)realloc(fc->known, (size_t)nc * sizeof *nk);
        if (!nk) return;                                                       /* one character less that the document's font can serve */
        fc->known = nk; fc->cknown = nc;
    }
    fc->known[fc->nknown].cp = cp;
    fc->known[fc->nknown++].gid = gid;
}

/* A device that reads which glyph stands for which character: of the run by its place, of the rest of the page by what the font's own map says. */
typedef struct { fz_device super; ed_run *r; int pass, scaled, seen, depth; fz_rect clip, stk[ED_MAX_CLIP]; } ed_gdev;      /* clip: the box of all clips that are open now, stk: what it was before each */

static void gd_text(fz_context *ctx, ed_gdev *d, const fz_text *text, fz_matrix ctm)
{
    ed_run *r = d->r;
    const fz_text_span *sp;
    (void)ctx;
    for (sp = text->head; sp; sp = sp->next) {
        int f, i, k;
        for (f = 0; f < r->nface && r->face[f].font != sp->font; f++) { }
        if (f == r->nface) continue;
        for (i = 0; i < sp->len; i++) {
            const fz_text_item *it = &sp->items[i];
            int whole = i + 1 >= sp->len || (sp->items[i + 1].gid >= 0 && sp->items[i + 1].ucs >= 0);       /* not a ligature, not a character of several glyphs */
            if (it->gid < 0 || it->ucs < 0) continue;
            if (d->pass == 1) { if (whole && it->ucs >= 0x20) known_add(&r->face[f], (uint32_t)it->ucs, it->gid); continue; }
            {
                fz_point p = fz_transform_point_xy(it->x, it->y, ctm);
                for (k = 0; k < r->n; k++) {
                    const mk_char *c = &r->t->ch[r->i0 + k];
                    if (r->gid[k] != -1 || r->fi[k] != f || (c->flags & MK_CH_SYNTHETIC) || fabsf(c->origin_x - p.x) >= 0.01f || fabsf(c->origin_y - p.y) >= 0.01f) continue;
                    r->gid[k] = whole ? it->gid : -2;
                    r->clip[k] = d->clip; r->ord[k] = d->seen++;
                    if (!d->scaled) {
                        fz_matrix m = fz_concat(sp->trm, ctm);
                        float w = sqrtf(m.a * m.a + m.b * m.b), h = sqrtf(m.c * m.c + m.d * m.d);
                        if (w > 0.2f * r->size && w < 5.0f * r->size && h > 0.2f * r->size && h < 5.0f * r->size) { r->hx = w / r->size; r->hy = h / r->size; }
                        d->scaled = 1;
                    }
                    break;
                }
            }
        }
    }
}

static void gd_stroke_text(fz_context *ctx, fz_device *dev, const fz_text *text, const fz_stroke_state *stroke, fz_matrix ctm, fz_colorspace *cs, const float *color, float alpha, fz_color_params cp)
{
    ed_gdev *d = (ed_gdev *)dev;
    ed_run *r = d->r;
    const fz_text_span *sp;
    float rgb[3], w = stroke->linewidth * fz_matrix_expansion(ctm);
    int i, k, f;
    if (d->pass != 0 || !(w > 0) || alpha < 1.0f || !cs) return;
    fz_convert_color(ctx, cs, color, fz_device_rgb(ctx), rgb, NULL, cp);
    for (i = 0; i < 3; i++) if (fabsf(rgb[i] - (float)((r->argb >> (16 - 8 * i)) & 255) / 255.0f) > 0.01f) return;       /* a coloured outline is not a bold */
    for (sp = text->head; sp; sp = sp->next) {
        for (f = 0; f < r->nface && r->face[f].font != sp->font; f++) { }
        if (f == r->nface) continue;
        for (i = 0; i < sp->len; i++) {
            fz_point p = fz_transform_point_xy(sp->items[i].x, sp->items[i].y, ctm);
            if (sp->items[i].gid < 0 || sp->items[i].ucs < 0) continue;
            for (k = 0; k < r->n; k++) {
                const mk_char *c = &r->t->ch[r->i0 + k];
                if (r->sw[k] != 0 || r->fi[k] != f || (c->flags & MK_CH_SYNTHETIC) || fabsf(c->origin_x - p.x) >= 0.01f || fabsf(c->origin_y - p.y) >= 0.01f) continue;
                r->sw[k] = r->gid[k] == -1 ? -w : w;                             /* the fill comes first */
                break;
            }
        }
    }
    gd_text(ctx, d, text, ctm);                                                /* the glyphs of text that is outlined only */
}

static void gd_fill_text(fz_context *ctx, fz_device *dev, const fz_text *text, fz_matrix ctm, fz_colorspace *cs, const float *color, float alpha, fz_color_params cp)
{
    (void)cs; (void)color; (void)alpha; (void)cp;
    gd_text(ctx, (ed_gdev *)dev, text, ctm);
}

/* The boxes that text is shown in: a clip of any shape counts as the box around it. A soft mask cuts nothing here, but it is closed like a clip. */
static void gd_clip(ed_gdev *d, fz_rect b)
{
    if (d->depth < ED_MAX_CLIP) { d->stk[d->depth] = d->clip; d->clip = fz_intersect_rect(d->clip, b); }
    d->depth++;
}
static void gd_clip_path(fz_context *ctx, fz_device *dev, const fz_path *path, int even_odd, fz_matrix ctm, fz_rect scissor) { (void)even_odd; (void)scissor; gd_clip((ed_gdev *)dev, fz_bound_path(ctx, path, NULL, ctm)); }
static void gd_clip_stroke_path(fz_context *ctx, fz_device *dev, const fz_path *path, const fz_stroke_state *st, fz_matrix ctm, fz_rect scissor) { (void)scissor; gd_clip((ed_gdev *)dev, fz_bound_path(ctx, path, st, ctm)); }
static void gd_clip_text(fz_context *ctx, fz_device *dev, const fz_text *text, fz_matrix ctm, fz_rect scissor) { (void)scissor; gd_clip((ed_gdev *)dev, fz_bound_text(ctx, text, NULL, ctm)); }
static void gd_clip_stroke_text(fz_context *ctx, fz_device *dev, const fz_text *text, const fz_stroke_state *st, fz_matrix ctm, fz_rect scissor) { (void)scissor; gd_clip((ed_gdev *)dev, fz_bound_text(ctx, text, st, ctm)); }
static void gd_clip_image_mask(fz_context *ctx, fz_device *dev, fz_image *im, fz_matrix ctm, fz_rect scissor) { (void)ctx; (void)im; (void)scissor; gd_clip((ed_gdev *)dev, fz_transform_rect(fz_unit_rect, ctm)); }
static void gd_end_mask(fz_context *ctx, fz_device *dev, fz_function *fn) { (void)ctx; (void)fn; gd_clip((ed_gdev *)dev, fz_infinite_rect); }
static void gd_pop_clip(fz_context *ctx, fz_device *dev)
{
    ed_gdev *d = (ed_gdev *)dev;
    (void)ctx;
    if (d->depth > 0 && --d->depth < ED_MAX_CLIP) d->clip = d->stk[d->depth];
}

/* The MuPDF fonts of the run and the glyphs of its characters: the index keeps font names only, so the page is read again (same flags as mk_text.c). */
static void ed_fonts(ed_run *r)
{
    fz_context *ctx = r->s->ctx;
    fz_page *pg = NULL;
    fz_stext_page *st = NULL;
    fz_device *dev = NULL;
    fz_var(pg); fz_var(st); fz_var(dev);
    fz_try(ctx) {
        fz_stext_options o;
        fz_stext_block *b;
        int left = r->nface, k, first[ED_MAX_FACES], pass;
        for (k = r->n - 1; k >= 0; k--) if (!(r->t->ch[r->i0 + k].flags & MK_CH_SYNTHETIC)) first[r->fi[k]] = r->i0 + k;
        pg = fz_load_page(ctx, r->s->doc, r->page);
        fz_init_stext_options(ctx, &o);
        o.flags = FZ_STEXT_USE_CID_FOR_UNKNOWN_UNICODE;
        st = fz_new_stext_page_from_page(ctx, pg, &o);
        for (b = st->first_block; b && left; b = b->next) {
            fz_stext_line *ln;
            if (b->type != FZ_STEXT_BLOCK_TEXT) continue;
            for (ln = b->u.t.first_line; ln && left; ln = ln->next) {
                fz_stext_char *c;
                for (c = ln->first_char; c && left; c = c->next) {
                    if (!c->font) continue;
                    for (k = 0; k < r->nface; k++) {
                        const mk_char *c0 = &r->t->ch[first[k]];
                        if (r->face[k].font || fabsf(c->origin.x - c0->origin_x) >= 0.01f || fabsf(c->origin.y - c0->origin_y) >= 0.01f) continue;
                        if ((uint32_t)c->c != c0->cp && r->nface > 1) continue;       /* two characters in one place: the right one of the two fonts */
                        r->face[k].font = fz_keep_font(ctx, c->font);
                        if (k == 0) r->wmode = ln->wmode;
                        left--;
                        break;
                    }
                }
            }
        }
        for (pass = 0; pass < 2; pass++) {                                     /* the run first: what stands there is certain */
            ed_gdev *d = fz_new_derived_device(ctx, ed_gdev);
            dev = &d->super;
            d->super.fill_text = gd_fill_text;
            d->super.stroke_text = gd_stroke_text;
            d->super.clip_path = gd_clip_path; d->super.clip_stroke_path = gd_clip_stroke_path;
            d->super.clip_text = gd_clip_text; d->super.clip_stroke_text = gd_clip_stroke_text;
            d->super.clip_image_mask = gd_clip_image_mask; d->super.end_mask = gd_end_mask; d->super.pop_clip = gd_pop_clip;
            d->r = r; d->pass = pass; d->clip = fz_infinite_rect;
            fz_run_page(ctx, pg, dev, fz_identity, NULL);
            fz_close_device(ctx, dev);
            fz_drop_device(ctx, dev);
            dev = NULL;
            if (pass == 0) for (k = 0; k < r->n; k++) if (!(r->t->ch[r->i0 + k].flags & (MK_CH_SYNTHETIC | MK_CH_UNMAPPED))) known_add(&r->face[r->fi[k]], r->cp[k], r->gid[k]);
        }
    }
    fz_always(ctx) { fz_drop_device(ctx, dev); fz_drop_stext_page(ctx, st); fz_drop_page(ctx, pg); }
    fz_catch(ctx) { fz_rethrow_if(ctx, FZ_ERROR_SYSTEM); }
}

static int has_tag(const char *n)
{
    int i;
    if (!n || strlen(n) < 7 || n[6] != '+') return 0;
    for (i = 0; i < 6; i++) if (n[i] < 'A' || n[i] > 'Z') return 0;
    return 1;
}

/* Is a font of this name, in the resources of the page or of the forms it draws, embedded (a font file in its descriptor)? 2: as TrueType. MuPDF's own flags cannot say: the base 14
 * fonts are not substitutes in its sense, yet there is nothing of them in the file. */
static int embedded_here(fz_context *ctx, pdf_obj *res, const char *name)
{
    pdf_obj *fd = pdf_dict_get(ctx, res, PDF_NAME(Font));
    int i, n = pdf_dict_len(ctx, fd);
    for (i = 0; i < n; i++) {
        pdf_obj *f = pdf_dict_get_val(ctx, fd, i), *d = f;
        if (pdf_name_eq(ctx, pdf_dict_get(ctx, f, PDF_NAME(Subtype)), PDF_NAME(Type0))) d = pdf_array_get(ctx, pdf_dict_get(ctx, f, PDF_NAME(DescendantFonts)), 0);
        /* The name MuPDF gives a Type0 font can be the descendant's /BaseFont or the descriptor's /FontName, which often differ from the Type0 /BaseFont
         * ("X-Identity-H", or "Malgun Gothic Regular" over "MalgunGothic"): any of the three is this font (lead fix after a held-out test, 2026-12-18). */
        if (strcmp(pdf_to_name(ctx, pdf_dict_get(ctx, f, PDF_NAME(BaseFont))), name) != 0 && strcmp(pdf_to_name(ctx, pdf_dict_get(ctx, d, PDF_NAME(BaseFont))), name) != 0 &&
            strcmp(pdf_to_name(ctx, pdf_dict_get(ctx, pdf_dict_get(ctx, d, PDF_NAME(FontDescriptor)), PDF_NAME(FontName))), name) != 0) continue;
        d = pdf_dict_get(ctx, d, PDF_NAME(FontDescriptor));
        if (pdf_dict_get(ctx, d, PDF_NAME(FontFile2))) return 2;
        if (pdf_dict_get(ctx, d, PDF_NAME(FontFile)) || pdf_dict_get(ctx, d, PDF_NAME(FontFile3))) return 1;
    }
    return 0;
}

static int pdf_embedded(fz_context *ctx, pdf_obj *page, pdf_obj *page_res, const char *name)
{
    mk_reswalk w;
    pdf_obj *res;
    int kind = 0;
    memset(&w, 0, sizeof w);
    fz_try(ctx) {
        mk_reswalk_push(ctx, &w, page, page_res, 0);
        while (!kind && (res = mk_reswalk_next(ctx, &w, NULL, NULL)) != NULL) {
            pdf_obj *xo = pdf_dict_get(ctx, res, PDF_NAME(XObject));
            int i, n = pdf_dict_len(ctx, xo);
            kind = embedded_here(ctx, res, name);
            for (i = 0; i < n && !kind; i++) {
                pdf_obj *x = pdf_dict_get_val(ctx, xo, i);
                if (pdf_name_eq(ctx, pdf_dict_get(ctx, x, PDF_NAME(Subtype)), PDF_NAME(Form))) mk_reswalk_push(ctx, &w, x, pdf_dict_get(ctx, x, PDF_NAME(Resources)), 0);
            }
        }
    }
    fz_always(ctx) mk_reswalk_drop(ctx, &w);
    fz_catch(ctx) fz_rethrow(ctx);
    return kind;
}

/* Can the character map of an embedded font be asked for a character? Many subsets have a map of their own codes: LibreOffice numbers the glyphs 1, 2, 3 and so on,
 * and asked for the digit "1" (0x31) such a font answers with its glyph 49, a "시" perhaps, which then reads as "1" and shows as "시"; the self-check compares
 * text and cannot see it. So the map has to give the glyphs that the page shows for the characters of the page, but for a few stylistic variants. Agreement on
 * ASCII alone says nothing about the codes from 0x80 (MacRoman and the like): these need a character above 0xFF that agrees too. */
static int face_map(fz_context *ctx, const ed_face *fc)
{
    int i, agree = 0, differ = 0, high = 0;
    if (!fc->font) return 0;
    for (i = 0; i < fc->nknown; i++) {
        uint32_t cp = fc->known[i].cp;
        if (is_sp(cp)) continue;
        if (fz_encode_character(ctx, fc->font, (int)cp) == fc->known[i].gid) { agree++; if (cp > 0xFF) high = 1; } else differ++;
    }
    return !agree || differ * 20 > agree ? 0 : high ? 2 : 1;
}

/* Takes ownership of t (also on failure). `at` is a non-synthetic character of the run. */
static mk_status ed_load(mk_session *s, int page, mk_textpage *t, int at, ed_run *r)
{
    const mk_char *c0, *cl;
    int k, count[ED_MAX_FACES] = { 0 };
    float sx, sy, d;
    memset(r, 0, sizeof *r);
    r->s = s; r->t = t; r->page = page;
    if (at < 0 || at >= t->n || (t->ch[at].flags & MK_CH_SYNTHETIC)) { ed_free(r); return mk_fail(s, MK_E_ARG, "NO_TEXT", "There is no text at this point."); }
    ed_extent(t, at, &r->i0, &r->i1);
    r->n = r->i1 - r->i0;
    if (r->n <= 0) { ed_free(r); return mk_fail(s, MK_E_ARG, "NO_TEXT", "There is no text at this point."); }
    r->x = (float *)malloc(((size_t)r->n + 1) * sizeof *r->x);
    r->cp = (uint32_t *)malloc(((size_t)r->n + 1) * sizeof *r->cp);
    r->fi = (unsigned char *)calloc((size_t)r->n + 1, 1);
    r->gid = (int *)malloc(((size_t)r->n + 1) * sizeof *r->gid);
    r->sw = (float *)calloc((size_t)r->n + 1, sizeof *r->sw);
    r->clip = (fz_rect *)malloc(((size_t)r->n + 1) * sizeof *r->clip);
    r->ord = (int *)malloc(((size_t)r->n + 1) * sizeof *r->ord);
    if (!r->x || !r->cp || !r->fi || !r->gid || !r->sw || !r->clip || !r->ord) { ed_free(r); return mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory"); }
    c0 = &t->ch[r->i0];
    sx = c0->quad.urx - c0->quad.ulx; sy = c0->quad.ury - c0->quad.uly;
    d = sqrtf(sx * sx + sy * sy);
    r->ux = d > 1e-6f ? sx / d : 1.0f; r->uy = d > 1e-6f ? sy / d : 0.0f;
    sx = c0->quad.ulx - c0->quad.llx; sy = c0->quad.uly - c0->quad.lly;
    d = sqrtf(sx * sx + sy * sy);
    r->vx = d > 1e-6f ? sx / d : -r->uy; r->vy = d > 1e-6f ? sy / d : r->ux;
    r->ox = c0->origin_x; r->oy = c0->origin_y; r->size = c0->size; r->argb = c0->argb; r->hx = r->hy = 1.0f;
    r->box.x0 = r->box.y0 = 1e30f; r->box.x1 = r->box.y1 = -1e30f;
    r->invisible = (c0->flags & MK_CH_INVISIBLE) != 0;
    for (k = 0; k < r->n; k++) {
        const mk_char *c = &t->ch[r->i0 + k];
        const float *q = &c->quad.ulx;
        int j;
        r->cp[k] = c->cp;
        r->gid[k] = -1; r->clip[k] = fz_infinite_rect; r->ord[k] = INT_MAX;
        r->x[k] = (c->origin_x - r->ox) * r->ux + (c->origin_y - r->oy) * r->uy;
        if (c->flags & MK_CH_SYNTHETIC) { r->fi[k] = k ? r->fi[k - 1] : 0; continue; }
        for (j = 0; j < r->nface && r->face[j].id != c->font_id; j++) { }
        if (j == r->nface) {                                                   /* never more than ED_MAX_FACES: ed_extent */
            ed_face *fc = &r->face[r->nface++];
            fc->id = c->font_id;
            snprintf(fc->fname, sizeof fc->fname, "%s", c->font_id < t->n_fonts ? t->font_names[c->font_id] : "");
            fc->subset = has_tag(fc->fname);
            fc->bold = (c->flags & MK_CH_BOLD) != 0;
        }
        r->fi[k] = (unsigned char)j;
        count[j]++;
        for (j = 0; j < 8; j += 2) {
            if (q[j] < r->box.x0) r->box.x0 = q[j];
            if (q[j] > r->box.x1) r->box.x1 = q[j];
            if (q[j + 1] < r->box.y0) r->box.y0 = q[j + 1];
            if (q[j + 1] > r->box.y1) r->box.y1 = q[j + 1];
        }
    }
    cl = &t->ch[r->i1 - 1];
    r->x[r->n] = r->x[r->n - 1];
    {
        const float *q = &cl->quad.ulx;
        for (k = 0; k < 8; k += 2) { float a = (q[k] - r->ox) * r->ux + (q[k + 1] - r->oy) * r->uy; if (a > r->x[r->n]) r->x[r->n] = a; }
    }
    for (k = 1; k < r->nface; k++) if (count[k] > count[r->mainf]) r->mainf = k;
    ed_fonts(r);
    for (k = 0; k < r->nface; k++) {
        fz_context *ctx = s->ctx;
        ed_face *fc = &r->face[k];
        fz_font_flags_t *fl;
        pdf_obj *po;
        int emb = 0;
        if (!fc->font) continue;
        fl = fz_font_flags(fc->font);
        fz_try(ctx) { po = pdf_lookup_page_obj(ctx, s->pdf, page); emb = pdf_embedded(ctx, po, pdf_dict_get_inheritable(ctx, po, PDF_NAME(Resources)), fc->fname); }
        fz_catch(ctx) emb = 0;
        fz_try(ctx) fc->map = face_map(ctx, fc);
        fz_catch(ctx) { fz_rethrow_if(ctx, FZ_ERROR_SYSTEM); fc->map = 0; }
        fc->embedded = emb && !fl->ft_substitute && !fz_font_t3_procs(ctx, fc->font);
        fc->truetype = fc->embedded && emb == 2;
        fc->bold |= fz_font_is_bold(ctx, fc->font); fc->italic = fz_font_is_italic(ctx, fc->font); fc->serif = fz_font_is_serif(ctx, fc->font);
    }
    return MK_OK;
}

static char *ed_text(const ed_run *r)
{
    char *out = (char *)malloc((size_t)r->n * 4 + 1), *w = out;
    int k;
    if (!out) return NULL;
    for (k = 0; k < r->n; k++) w += mk_utf8_put(w, r->cp[k]);
    *w = '\0';
    return out;
}

static mk_status ed_index(mk_session *s, int page, mk_textpage **t)
{
    mk_status st = mk_text_page(s, page, MK_TEXT_DISPLAYED | MK_TEXT_NO_ALT, t);
    if (st != MK_OK) return st;
    if (mk_fonts_require(s) != MK_OK) { mk_text_free(*t); *t = NULL; return MK_E_UNSUPPORTED; }
    return MK_OK;
}

static mk_status ed_fill(ed_run *r, mk_run *out)
{
    memset(out, 0, sizeof *out);
    out->text = ed_text(r);
    if (!out->text) return mk_fail(r->s, MK_E_INTERNAL, "INTERNAL", "out of memory");
    out->page = r->page; out->run_id = r->i0;
    out->box = r->box;
    snprintf(out->font, sizeof out->font, "%s", r->face[r->mainf].fname);
    out->size = r->size; out->embedded = r->face[r->mainf].embedded; out->subset = r->face[r->mainf].subset; out->vertical = r->wmode; out->invisible = r->invisible;
    return MK_OK;
}

void mk_run_free(mk_run *r)
{
    if (!r) return;
    free(r->text);
    memset(r, 0, sizeof *r);
}

mk_status mk_run_at(mk_session *s, int page, float x, float y, mk_run *out)
{
    mk_textpage *t = NULL;
    ed_run r;
    mk_status st;
    int i, best = -1;
    float bd = 1e30f;
    if (!s || !out) return MK_E_ARG;
    memset(out, 0, sizeof *out);
    if ((st = ed_index(s, page, &t)) != MK_OK) return st;
    for (i = 0; i < t->n; i++) {
        const mk_char *c = &t->ch[i];
        float x0 = fminf(fminf(c->quad.ulx, c->quad.urx), fminf(c->quad.llx, c->quad.lrx)), x1 = fmaxf(fmaxf(c->quad.ulx, c->quad.urx), fmaxf(c->quad.llx, c->quad.lrx));
        float y0 = fminf(fminf(c->quad.uly, c->quad.ury), fminf(c->quad.lly, c->quad.lry)), y1 = fmaxf(fmaxf(c->quad.uly, c->quad.ury), fmaxf(c->quad.lly, c->quad.lry));
        float d = fabsf(x - (x0 + x1) * 0.5f) + fabsf(y - (y0 + y1) * 0.5f);
        if ((c->flags & MK_CH_SYNTHETIC) || x < x0 || x > x1 || y < y0 || y > y1) continue;
        if (d < bd) { bd = d; best = i; }
    }
    if ((st = ed_load(s, page, t, best, &r)) != MK_OK) return st;
    st = ed_fill(&r, out);
    ed_free(&r);
    return st;
}

/* The run that mk_run names, from a fresh index; ownership of the index passes to *r. */
static mk_status ed_resolve(mk_session *s, const mk_run *mr, ed_run *r)
{
    mk_textpage *t = NULL;
    mk_status st;
    char *txt;
    if (!mr || mr->page < 0) return MK_E_ARG;
    if ((st = ed_index(s, mr->page, &t)) != MK_OK) return st;
    if ((st = ed_load(s, mr->page, t, mr->run_id, r)) != MK_OK) return st;
    txt = ed_text(r);
    if (mr->text && (!txt || strcmp(txt, mr->text) != 0 || r->i0 != mr->run_id)) {
        free(txt); ed_free(r);
        return mk_fail(s, MK_E_ARG, "EDIT_STALE", "The page changed since this text was read. Click the text again.");
    }
    free(txt);
    return MK_OK;
}

/* Refusals of design 5.7.1, each with its own code (the Korean texts are in mk_error_text_ko). */
static mk_status ed_editable(mk_session *s, const ed_run *r)
{
    mk_status pst = mk_perm_check(s, "text.replace");                    /* WP-2.9: the one check of mk_perm.c (also for a measure, so that the window asks for the password before the box opens) */
    if (pst != MK_OK) return pst;
    if (r->invisible) return mk_fail(s, MK_E_UNSUPPORTED, "EDIT_INVISIBLE", "Text in a scanned document is a picture (an invisible text layer); it cannot be edited.");
    if (r->wmode) return mk_fail(s, MK_E_UNSUPPORTED, "EDIT_VERTICAL", "Vertical writing cannot be edited yet.");
    return MK_OK;
}

/* ================================================================== the plan */

typedef struct { fz_font *font; int gid, cp; float x, y, hs, sw; } edg; /* font NULL: an advance only (a space the font has no glyph for); sw: ed_run.sw */
typedef struct { int k, tier; char used[96]; } ed_slot;                  /* what a font of the run is written with: kept[k] (-1: not chosen), its tier and family */

typedef struct {
    int      changed;
    uint32_t *nw; int m;                  /* new text */
    int      p, sl, q, moved;             /* common prefix, common suffix, touched old range [p, q), suffix (up to q) re-inserted */
    int      tier; char used[96]; int substituted;
    int      ef;                          /* the font of the run that the first new character takes */
    ed_slot  neu[ED_MAX_FACES], suf[ED_MAX_FACES];     /* for the new characters, for the suffix that moves */
    edg     *g; int ng;
    fz_font *kept[ED_MAX_FONTS]; int nkept;
    float    hs, w_old, w_new, delta, room, new_width;
    int      overflow, cut;               /* cut: it is the edge of the clip that the text does not fit in */
    char     code[32], msg[300];
} ed_plan;

#define PFAIL(pl, c, ...) do { snprintf((pl)->code, sizeof (pl)->code, "%s", (c)); snprintf((pl)->msg, sizeof (pl)->msg, __VA_ARGS__); fz_throw(ctx, FZ_ERROR_ARGUMENT, "%s", (c)); } while (0)

static void plan_free(fz_context *ctx, ed_plan *pl)
{
    int i;
    for (i = 0; i < pl->nkept; i++) fz_drop_font(ctx, pl->kept[i]);
    free(pl->nw); free(pl->g);
    memset(pl, 0, sizeof *pl);
}

/* The same face of the same font file. Faces of one collection are different fonts (굴림 and 돋움 are both in gulim.ttc). */
static int same_font(fz_context *ctx, fz_font *f, fz_font *g)
{
    unsigned char a[16], b[16];
    if (f == g) return 1;
    if (!f->buffer || !g->buffer || f->subfont != g->subfont || f->buffer->len != g->buffer->len) return 0;
    if (f->buffer->data == g->buffer->data) return 1;                          /* a system font is mapped once for all; those of the document are read for each font object */
    fz_font_digest(ctx, f, a); fz_font_digest(ctx, g, b);
    return memcmp(a, b, 16) == 0;
}

/* The index of f in kept[] (one more reference when it is new). */
static int keep_font(fz_context *ctx, ed_plan *pl, fz_font *f)
{
    int i;
    for (i = 0; i < pl->nkept; i++) if (same_font(ctx, pl->kept[i], f)) return i;
    if (pl->nkept == ED_MAX_FONTS) PFAIL(pl, "EDIT_FAILED", "The new text needs more than %d fonts.", ED_MAX_FONTS);
    pl->kept[pl->nkept] = fz_keep_font(ctx, f);
    return pl->nkept++;
}

static const char *strip_tag(const char *n) { return has_tag(n) ? n + 7 : n; }

static int has_all(fz_context *ctx, fz_font *f, const uint32_t *c, int n)
{
    int i;
    for (i = 0; i < n; i++) if (fz_encode_character(ctx, f, (int)c[i]) <= 0) return 0;
    return 1;
}

/* The glyph of a character in the document's own font: the one the page shows it with, else what the font's character map says (face_map). A subset may keep the
 * map of the characters whose outlines it has dropped: a glyph without an outline does not count, except for a space. 0: none. */
static int doc_gid(fz_context *ctx, const ed_face *fc, uint32_t cp)
{
    int g = fc->truetype ? known_gid(fc, cp) : -1;
    if (g > 0) return g;
    if (!fc->map || (fc->map == 1 && cp > 0x7F)) return 0;
    g = fz_encode_character(ctx, fc->font, (int)cp);
    if (g > 0 && fc->subset && !is_sp(cp)) {
        fz_rect b = fz_bound_glyph(ctx, fc->font, g, fz_identity);
        if (b.x1 <= b.x0 || b.y1 <= b.y0) return 0;
    }
    return g > 0 ? g : 0;
}

/* A family from Windows that can go into the document, or NULL. */
static fz_font *load_family(fz_context *ctx, mk_session *s, const char *name, int bold, int italic, int *not_embeddable)
{
    fz_font *f = mk_system_font(ctx, s, name, bold, italic);
    if (f && !pdf_font_writing_supported(ctx, f)) { fz_drop_font(ctx, f); f = NULL; if (not_embeddable) *not_embeddable = 1; }
    return f;
}

/* The three tiers of 5.7.2 step 3 for the characters c[0..n), which take font fc of the run: *sl gets the font (kept by the plan), its tier and family. gids: the
 * glyphs these very characters have in the document's font (a suffix that moves), or NULL. other: a choice made before that is taken again when it serves. */
static void ed_choose(fz_context *ctx, const ed_run *r, const ed_face *fc, const char *family, const uint32_t *c, const int *gids, int n, const ed_slot *other, ed_plan *pl, ed_slot *sl)
{
    fz_font *f = NULL;
    char key[MK_FONT_KEY_MAX], hk[MK_FONT_KEY_MAX];
    int noemb = 0, i, own, spaces = 0;
    const char *fam = strip_tag(fc->fname);
    if (family && family[0]) {                                                   /* the user's own choice: it must have every character */
        f = load_family(ctx, r->s, family, fc->bold, fc->italic, &noemb);
        if (!f) PFAIL(pl, noemb ? "FONT_NOT_EMBEDDABLE" : "FONT_NOT_FOUND", noemb ? "The font '%s' does not allow embedding in a document." : "The font '%s' is not installed.", family);
        if (!has_all(ctx, f, c, n)) { fz_drop_font(ctx, f); PFAIL(pl, "EDIT_GLYPH_MISSING", "The font '%s' does not have every character of the new text.", family); }
        sl->tier = 2; snprintf(sl->used, sizeof sl->used, "%s", family);
        goto keep;
    }
    own = fc->font && fc->embedded && pdf_font_writing_supported(ctx, fc->font);
    for (i = 0; own && i < n; i++) if (!(gids && fc->truetype && gids[i] > 0) && doc_gid(ctx, fc, c[i]) <= 0) { if (is_sp(c[i])) spaces = 1; else own = 0; }
    if (own && !spaces) {                                                                   /* tier 1: the document's own font */
        f = fz_keep_font(ctx, fc->font);
        sl->tier = 1; snprintf(sl->used, sizeof sl->used, "%s", fam);
        goto keep;
    }
    if (other && other->k >= 0 && other->tier == 2 && has_all(ctx, pl->kept[other->k], c, n)) { *sl = *other; return; }
    mk_font_key(fam, key, sizeof key);
    mk_font_key(g_hide, hk, sizeof hk);
    if (!(hk[0] && strstr(key, hk))) {                                              /* tier 2: the same family from Windows (hidden by the test switch) */
        const char *alias = strncmp(key, "helvetica", 9) == 0 ? "Arial" : strncmp(key, "times", 5) == 0 ? "Times New Roman" : strncmp(key, "courier", 7) == 0 ? "Courier New" : NULL;
        const char *got = fam;
        f = load_family(ctx, r->s, fam, fc->bold, fc->italic, NULL);
        if (!f && alias) { f = load_family(ctx, r->s, alias, fc->bold, fc->italic, NULL); got = alias; }       /* Helvetica, Times and Courier: the Windows look-alikes */
        if (f && !has_all(ctx, f, c, n)) { fz_drop_font(ctx, f); f = NULL; }
        if (f) { sl->tier = 2; snprintf(sl->used, sizeof sl->used, "%s", got); }
    }
    if (!f && own) {                                                               /* nothing is missing but the glyph of a space: the document's own font with a gap (ed_glyph) */
        f = fz_keep_font(ctx, fc->font);
        sl->tier = 1; snprintf(sl->used, sizeof sl->used, "%s", fam);
    }
    if (!f) {                                                                      /* tier 3, with a warning: the line's other font when it has the characters, 바탕 or 맑은 고딕 */
        const char *fb = fc->serif ? "Batang" : "Malgun Gothic";
        for (i = 0; i < r->nface && !f; i++) {
            const ed_face *o = &r->face[i];
            const char *of = strip_tag(o->fname);
            mk_font_key(of, key, sizeof key);
            if (o == fc || (hk[0] && strstr(key, hk))) continue;
            f = load_family(ctx, r->s, of, fc->bold, fc->italic, NULL);
            if (f && !has_all(ctx, f, c, n)) { fz_drop_font(ctx, f); f = NULL; }
            if (f) snprintf(sl->used, sizeof sl->used, "%s", of);
        }
        if (!f) { f = load_family(ctx, r->s, fb, fc->bold, fc->italic, NULL); if (f) snprintf(sl->used, sizeof sl->used, "%s", fb); }
        if (!f && fc->serif) { f = load_family(ctx, r->s, "Malgun Gothic", fc->bold, fc->italic, NULL); if (f) snprintf(sl->used, sizeof sl->used, "Malgun Gothic"); }      /* Windows without its Korean fonts has no 바탕 */
        if (!f) PFAIL(pl, "FONT_NOT_FOUND", "No installed font can show this text (looked for %s).", fb);
        sl->tier = 3;
    }
keep:
    fz_try(ctx) sl->k = keep_font(ctx, pl, f);
    fz_always(ctx) fz_drop_font(ctx, f);                                           /* the reference of load_family / fz_keep_font: the plan has its own */
    fz_catch(ctx) fz_rethrow(ctx);
}

/* One glyph: the chosen font alone for tiers 1 and 2, with MuPDF's fallback fonts for tier 3. gid > 0: this glyph (a character that moves). */
static void ed_glyph(fz_context *ctx, ed_plan *pl, const ed_face *fc, const ed_slot *sl, uint32_t cp, int gid, edg *g, float *adv)
{
    fz_font *f = pl->kept[sl->k];
    if (sl->tier == 1) { if (gid <= 0 || !fc->truetype) gid = doc_gid(ctx, fc, cp); }
    else gid = sl->tier == 3 ? fz_encode_character_with_fallback(ctx, f, (int)cp, 0, FZ_LANG_UNSET, &f) : fz_encode_character(ctx, f, (int)cp);
    memset(g, 0, sizeof *g);
    g->cp = (int)cp; g->hs = 1.0f;
    if (gid <= 0) {
        char ch[8];
        if (is_sp(cp)) { *adv = 0.25f; return; }
        ch[mk_utf8_put(ch, cp)] = '\0';
        PFAIL(pl, "EDIT_GLYPH_MISSING", "The character '%s' (U+%04X) is not in the font and no fallback font can supply it. Remove it or choose another font.", ch, cp);
    }
    if (!pdf_font_writing_supported(ctx, f)) PFAIL(pl, "FONT_NOT_EMBEDDABLE", "The font that has U+%04X does not allow embedding in a document.", cp);
    g->font = pl->kept[keep_font(ctx, pl, f)]; g->gid = gid;
    *adv = fz_advance_glyph(ctx, f, gid, 0);
}

/* The kind of a character, for its spacing and for the font it takes: 0 narrow, 1 wide (from U+1100), 2 space. */
static int kind_of(uint32_t cp) { return is_sp(cp) ? 2 : cp >= 0x1100 ? 1 : 0; }

/* The font of the run for a new character: that of the same character in the text it replaces, or elsewhere in the run; else that of the nearest character of its
 * kind (the text it replaces first); a space goes with the character in front of it. */
static int pick_face(const ed_run *r, int a, int b, uint32_t cp, int prev)
{
    int k, d, kind = kind_of(cp), any = -1;
#define ED_REAL(k) (!(r->t->ch[r->i0 + (k)].flags & MK_CH_SYNTHETIC))
    for (k = a; k < b; k++) if (r->cp[k] == cp && ED_REAL(k)) return r->fi[k];
    if (kind == 2 && prev >= 0) return prev;
    for (k = a; k < b; k++) if (kind_of(r->cp[k]) == kind && ED_REAL(k)) return r->fi[k];
    for (k = 0; k < r->n; k++) if (r->cp[k] == cp && ED_REAL(k)) return r->fi[k];
    for (d = 1; d <= r->n; d++) {
        int l = a - d, h = b + d - 1;
        if (l >= 0 && ED_REAL(l)) { if (kind_of(r->cp[l]) == kind) return r->fi[l]; if (any < 0) any = r->fi[l]; }
        if (h < r->n && ED_REAL(h)) { if (kind_of(r->cp[h]) == kind) return r->fi[h]; if (any < 0) any = r->fi[h]; }
    }
    return a < b ? r->fi[a] : any >= 0 ? any : r->mainf;
#undef ED_REAL
}

/* The spacing the run has beyond the natural advance of the chosen fonts (em), "tracking" of 5.7.2 step 4, measured against the font that writes the new text so
 * that a document whose widths differ from its font (a non-embedded font drawn at 1 em a digit) keeps its pitch. ex[k] is the extra of old character k (NAN: no
 * glyph or a jump); cls[] its mean for narrow characters, wide ones (from U+1100) and spaces, so that a character the run does not contain still gets the pitch of
 * its kind. *edge: the mean between a narrow and a wide neighbour, which Word sets apart (NAN: there is no such place); it is not part of the others. Spaces that
 * MuPDF only inferred give their gap as an absolute advance (sp_abs, else -1). */
static void ed_pitch(fz_context *ctx, const ed_run *r, const ed_plan *pl, float *ex, float cls[3], float *sp_abs, float *edge)
{
    double sum[4] = { 0, 0, 0, 0 }, sa = 0, se = 0;
    int cnt[4] = { 0, 0, 0, 0 }, na = 0, ne = 0, k, c;
    for (k = 0; k < r->n; k++) {
        const mk_char *ch = &r->t->ch[r->i0 + k];
        const ed_face *fc = &r->face[r->fi[k]];
        const ed_slot *sl = &pl->neu[r->fi[k]];
        float dist = k + 1 < r->n ? r->x[k + 1] - r->x[k] : 0, e;
        fz_font *f = NULL;
        int gid = 0, c2;
        ex[k] = NAN;
        if (k + 1 >= r->n) continue;
        if (ch->flags & MK_CH_SYNTHETIC) { sa += dist / r->size; na++; continue; }
        if (r->t->ch[r->i0 + k + 1].flags & MK_CH_SYNTHETIC) continue;
        if (sl->k >= 0) { f = pl->kept[sl->k]; gid = sl->tier == 1 ? doc_gid(ctx, fc, ch->cp) : fz_encode_character(ctx, f, (int)ch->cp); }
        else if (fc->font && r->gid[k] > 0) { f = fc->font; gid = r->gid[k]; }
        if (!f || gid <= 0) continue;
        e = (dist - fz_advance_glyph(ctx, f, gid, 0) * r->size * r->hx) / r->size;
        if (fabsf(e) > 1.0f) continue;                                                /* a jump (tab, column), not spacing */
        c = kind_of(ch->cp); c2 = kind_of(r->cp[k + 1]);
        if (c != c2 && c != 2 && c2 != 2) { se += e; ne++; continue; }
        ex[k] = e;
        sum[c] += e; cnt[c]++; sum[3] += e; cnt[3]++;
    }
    for (c = 0; c < 3; c++) cls[c] = cnt[c] ? (float)(sum[c] / cnt[c]) : cnt[3] ? (float)(sum[3] / cnt[3]) : 0.0f;
    if (!cnt[2] && cnt[0] + cnt[1]) cls[2] = cnt[0] ? cls[0] : cls[1];
    *sp_abs = na && !cnt[2] ? (float)(sa / na) : -1.0f;
    *edge = ne ? (float)(se / ne) : NAN;
}

/* The extra advance for a new character of font f: that of the same character in the run when there is one, else the mean of its kind. 1.0.2: always the mean for a
 * substitute: its letters have other widths, and what a single one differs by is no spacing (a W put at the pitch of a typewriter font ran into the next letter). */
static float ed_extra(const ed_run *r, const ed_plan *pl, int f, const float *ex, const float cls[3], uint32_t cp)
{
    double sum = 0;
    int k, n = 0;
    if (pl->neu[f].tier != 3) for (k = 0; k < r->n; k++) if (r->cp[k] == cp && !isnan(ex[k]) && pl->neu[r->fi[k]].tier != 3) { sum += ex[k]; n++; }
    return n ? (float)(sum / n) : cls[kind_of(cp)];
}

/* Free width to the right of the run (pt): up to the nearest other text on the same row, or the page edge. */
static float ed_room(const ed_run *r)
{
    const mk_textpage *t = r->t;
    float end = r->x[r->n], best = 1e30f, vmin = 1e30f, vmax = -1e30f, edge = 0;
    int i, k, j;
    for (k = 0; k < r->n; k++) {
        const float *q = &t->ch[r->i0 + k].quad.ulx;
        for (j = 0; j < 8; j += 2) { float h = (q[j] - r->ox) * r->vx + (q[j + 1] - r->oy) * r->vy; vmin = fminf(vmin, h); vmax = fmaxf(vmax, h); }
    }
    for (i = 0; i < t->n; i++) {
        const mk_char *c = &t->ch[i];
        const float *q = &c->quad.ulx;
        float a0 = 1e30f, h0 = 1e30f, h1 = -1e30f, ov;
        if ((i >= r->i0 && i < r->i1) || (c->flags & MK_CH_SYNTHETIC)) continue;
        for (j = 0; j < 8; j += 2) {
            float a = (q[j] - r->ox) * r->ux + (q[j + 1] - r->oy) * r->uy, h = (q[j] - r->ox) * r->vx + (q[j + 1] - r->oy) * r->vy;
            a0 = fminf(a0, a); h0 = fminf(h0, h); h1 = fmaxf(h1, h);
        }
        ov = fminf(vmax, h1) - fmaxf(vmin, h0);
        if (ov >= 0.5f * fminf(vmax - vmin, h1 - h0) && a0 >= end - 0.5f && a0 < best) best = a0;
    }
    {
        float cx[4] = { 0, t->width, 0, t->width }, cy[4] = { 0, 0, t->height, t->height };
        for (k = 0; k < 4; k++) { float a = (cx[k] - r->ox) * r->ux + (cy[k] - r->oy) * r->uy; if (a > edge) edge = a; }
    }
    if (edge < best) best = edge;
    return best > end ? best - end : 0.0f;
}

/* The right edge of old character k along the baseline. */
static float ed_right(const ed_run *r, int k)
{
    const float *q = &r->t->ch[r->i0 + k].quad.ulx;
    float m = r->x[k];
    int j;
    for (j = 0; j < 8; j += 2) m = fmaxf(m, (q[j] - r->ox) * r->ux + (q[j + 1] - r->oy) * r->uy);
    return m;
}

/* How far text is shown that is put in the place of the old characters [a, b), along the baseline: up to the edge of the clip at the first of them that the page draws (its place in the stream is where the new text goes).
 * 1e30: there is no clip, or nothing to take the place of. Text that was cut off already may stay as wide as it was. */
static float ed_shown(const ed_run *r, int a, int b)
{
    int k, k0 = -1;
    float t = 1e30f, m;
    fz_rect c;
    for (k = a; k < b; k++) if (r->ord[k] != INT_MAX && (k0 < 0 || r->ord[k] < r->ord[k0])) k0 = k;
    if (k0 < 0 || fz_is_infinite_rect(r->clip[k0])) return 1e30f;
    c = r->clip[k0];
    if (c.x0 >= c.x1 || c.y0 >= c.y1) t = -1e30f;
    else {
        if (r->ux > 1e-3f) t = fminf(t, (c.x1 - r->ox) / r->ux); else if (r->ux < -1e-3f) t = fminf(t, (c.x0 - r->ox) / r->ux);
        if (r->uy > 1e-3f) t = fminf(t, (c.y1 - r->oy) / r->uy); else if (r->uy < -1e-3f) t = fminf(t, (c.y0 - r->oy) / r->uy);
        t += ED_TOL_EM * r->size;
    }
    for (k = a; k < b; k++) if (r->ord[k] != INT_MAX && !is_sp(r->cp[k]) && memcmp(&r->clip[k], &c, sizeof c) == 0 && (m = ed_right(r, k)) > t) t = m;
    return t;
}

static void ed_origin(const ed_run *r, int k, float *px, float *py)
{
    if (k < r->n) { *px = r->t->ch[r->i0 + k].origin_x; *py = r->t->ch[r->i0 + k].origin_y; }
    else { *px = r->ox + r->ux * r->x[r->n]; *py = r->oy + r->uy * r->x[r->n]; }
}

/* Builds the plan for replacing the run's text by `text`. 0, or -1 with pl->code and pl->msg. measure: an overflow is reported, not refused. */
static int ed_plan_build(mk_session *s, const ed_run *r, const char *text, const mk_run_opts *o, int measure, ed_plan *pl)
{
    fz_context *ctx = s->ctx;
    const char *u = text ? text : "";
    int n = r->n, rc = 0;
    memset(pl, 0, sizeof *pl);
    pl->nw = (uint32_t *)malloc(((size_t)strlen(u) + 1) * sizeof *pl->nw);
    if (!pl->nw) { snprintf(pl->code, sizeof pl->code, "INTERNAL"); snprintf(pl->msg, sizeof pl->msg, "out of memory"); return -1; }
    while (*u) {
        uint32_t c = mk_utf8_next(&u);
        if (c < 0x20 || c == 0x7F || c > 0x10FFFF) { snprintf(pl->code, sizeof pl->code, "EDIT_BAD_TEXT"); snprintf(pl->msg, sizeof pl->msg, "The new text must be one line without control characters."); return -1; }
        if (pl->m >= ED_MAX_NEW) { snprintf(pl->code, sizeof pl->code, "EDIT_BAD_TEXT"); snprintf(pl->msg, sizeof pl->msg, "The new text is longer than %d characters.", ED_MAX_NEW); return -1; }
        pl->nw[pl->m++] = c;
    }
    while (pl->p < n && pl->p < pl->m && r->cp[pl->p] == pl->nw[pl->p]) pl->p++;
    while (pl->sl < n - pl->p && pl->sl < pl->m - pl->p && r->cp[n - 1 - pl->sl] == pl->nw[pl->m - 1 - pl->sl]) pl->sl++;
    pl->changed = !(pl->p == n && pl->p == pl->m);
    if (!pl->changed) return 0;
    /* Whole words (a deviation from 5.7.2 step 2, which strips only the common prefix and suffix): when the inserted text is glued to the characters before or
     * after it (or text was deleted next to it), the word is redrawn as a whole, so that the word that was typed is one string for every text extractor (a changed
     * last digit would otherwise be extracted apart from the other thirteen). The characters are equal and keep their positions; only their glyphs come from the new font. */
    while (pl->p > 0 && !is_sp(pl->nw[pl->p - 1]) && (pl->p < pl->m - pl->sl ? !is_sp(pl->nw[pl->p]) : pl->p < n - pl->sl)) pl->p--;   /* (a deletion glued to the word in front counts too) */
    while (pl->sl > 0 && pl->m - pl->sl > pl->p && !is_sp(pl->nw[pl->m - pl->sl - 1]) && !is_sp(pl->nw[pl->m - pl->sl])) pl->sl--;
    fz_var(rc);
    fz_try(ctx) {
        int p = pl->p, sl = pl->sl, m = pl->m, mid_end = m - sl, j, k;
        float cls[3], sp_abs, edge, A = 0, B, S, cap, vis = 0, shown, pen = 0, last_extra = 0, hs = 1.0f, delta, tol = ED_TOL_EM * r->size, ppx, ppy;
        float *pos = NULL, *ex = NULL;
        unsigned char *nf = NULL;                                                  /* the font of the run that each new character takes */
        uint32_t *set = NULL;                                                      /* the characters of one font */
        int *sg = NULL, end = n, f;
        fz_var(pos); fz_var(ex); fz_var(nf); fz_var(set); fz_var(sg);
        pl->hs = 1.0f;
        for (f = 0; f < ED_MAX_FACES; f++) pl->neu[f].k = pl->suf[f].k = -1;
        pl->g = (edg *)calloc((size_t)(m - p) + (size_t)n + 1, sizeof *pl->g);
        if (!pl->g) PFAIL(pl, "INTERNAL", "out of memory");
        pos = (float *)malloc(((size_t)(m - p) + 1) * sizeof *pos);
        ex = (float *)malloc(((size_t)n + 1) * sizeof *ex);
        nf = (unsigned char *)malloc((size_t)(m - p) + 1);
        set = (uint32_t *)malloc(((size_t)(m - p) + (size_t)n + 1) * sizeof *set);
        sg = (int *)malloc(((size_t)n + 1) * sizeof *sg);
        fz_try(ctx) {
            if (!pos || !ex || !nf || !set || !sg) PFAIL(pl, "INTERNAL", "out of memory");
            for (j = p; j < mid_end; j++) nf[j - p] = (unsigned char)pick_face(r, p, n - sl, pl->nw[j], j > p ? nf[j - p - 1] : -1);
            for (f = 0; f < r->nface; f++) {
                for (j = p, k = 0; j < mid_end; j++) if (nf[j - p] == f) set[k++] = pl->nw[j];
                if (k) ed_choose(ctx, r, &r->face[f], o ? o->font_family : NULL, set, NULL, k, NULL, pl, &pl->neu[f]);
            }
            pl->ef = mid_end > p ? nf[0] : r->mainf;
            ed_pitch(ctx, r, pl, ex, cls, &sp_abs, &edge);
            for (j = p; j < mid_end; j++) {                                        /* the new middle at its natural advance plus the run's own spacing */
                float adv, extra;
                int kd = kind_of(pl->nw[j]), kn = j + 1 < m ? kind_of(pl->nw[j + 1]) : 2;
                f = nf[j - p];
                ed_glyph(ctx, pl, &r->face[f], &pl->neu[f], pl->nw[j], 0, &pl->g[pl->ng], &adv);
                k = n - sl > p ? (j < n - sl ? j : n - sl - 1) : p > 0 ? p - 1 : p;        /* drawn like the character it replaces, or the one before it */
                pl->g[pl->ng].sw = k < n ? r->sw[k] : 0;
                adv *= r->hx;
                extra = kd == 2 && sp_abs >= 0 ? sp_abs - adv : kd != kn && kd != 2 && kn != 2 && !isnan(edge) ? edge : ed_extra(r, pl, f, ex, cls, pl->nw[j]);
                pos[pl->ng] = pen;
                if (kd != 2) vis = pen + adv * r->size;                            /* the end of what is seen of it */
                pen += (adv + extra) * r->size;
                last_extra = extra * r->size;
                pl->ng++;
            }
            if (sl == 0 && pl->ng > 0) pen -= last_extra;                          /* the spacing after the last character is not part of the width */
            A = pen;
            B = r->x[n - sl] - r->x[p];
            S = r->x[n] - r->x[n - sl];
            if (sl > 0 && fabsf(A - B) > tol) {                                    /* the suffix has to move: with the glyphs it has. A font that would have to be substituted for it alone stops the move there */
                for (f = 0; f < r->nface; f++) {
                    int first = -1;
                    for (k = n - sl, j = 0; k < n; k++) {
                        if (r->fi[k] != f || (r->t->ch[r->i0 + k].flags & MK_CH_SYNTHETIC)) continue;
                        if (first < 0) first = k;
                        set[j] = r->cp[k]; sg[j++] = r->gid[k];
                    }
                    if (!j) continue;
                    fz_try(ctx) ed_choose(ctx, r, &r->face[f], NULL, set, sg, j, &pl->neu[f], pl, &pl->suf[f]);
                    fz_catch(ctx) {
                        fz_rethrow_if(ctx, FZ_ERROR_SYSTEM);
                        if (pl->neu[f].tier == 3 || r->nface == 1) fz_rethrow(ctx);
                        pl->code[0] = pl->msg[0] = '\0';
                        pl->suf[f].k = -1; pl->suf[f].tier = 0;
                    }
                    if ((pl->suf[f].k < 0 || pl->suf[f].tier == 3) && pl->neu[f].tier != 3 && r->nface > 1 && first < end) end = first;
                }
            }
            pl->room = end == n ? ed_room(r) : end > n - sl ? fmaxf(0.0f, r->x[end] - ed_right(r, end - 1)) : 0.0f;
            cap = B + pl->room;
            if ((shown = ed_shown(r, p, sl > 0 && fabsf(A - B) > tol ? end : n - sl)) < 1e30f) {      /* 1.1: and what is seen of the text that is drawn anew must stay inside the clip */
                float right = vis - A;                                             /* from the end of the new middle */
                if (sl > 0 && fabsf(A - B) > tol) for (k = n - sl; k < end; k++) if (!is_sp(r->cp[k])) right = fmaxf(right, ed_right(r, k) - r->x[n - sl]);
                if (shown - r->x[p] - right < cap) { cap = shown - r->x[p] - right; pl->room = fmaxf(0.0f, cap - B); pl->cut = 1; }
            }
            if (A > cap + 0.01f) {                                                 /* does not fit: squeeze to 90 %, beyond that it is an overflow */
                hs = A > 0 ? cap / A : 0;
                if (hs < ED_MIN_SCALE) { hs = ED_MIN_SCALE; pl->overflow = 1; }
            }
            delta = A * hs - B;
            pl->hs = hs; pl->w_old = B; pl->w_new = A * hs; pl->delta = delta;
            pl->q = (sl > 0 && fabsf(delta) > tol) ? end : n - sl;
            pl->moved = pl->q > n - sl;
            pl->new_width = end == n ? r->x[p] + A * hs + S : r->x[n];
            ed_origin(r, p, &ppx, &ppy);
            for (j = 0; j < pl->ng; j++) { pl->g[j].x = ppx + r->ux * pos[j] * hs; pl->g[j].y = ppy + r->uy * pos[j] * hs; pl->g[j].hs = hs; }
            if (pl->moved) {                                                       /* the unchanged suffix, shifted by the change of width */
                for (k = n - sl; k < end; k++) {
                    float ox, oy, adv;
                    edg *e = &pl->g[pl->ng];
                    if (r->t->ch[r->i0 + k].flags & MK_CH_SYNTHETIC) continue;
                    ed_glyph(ctx, pl, &r->face[r->fi[k]], &pl->suf[r->fi[k]], r->cp[k], r->gid[k], e, &adv);
                    ed_origin(r, k, &ox, &oy);
                    e->x = ox + r->ux * delta; e->y = oy + r->uy * delta; e->hs = 1.0f; e->sw = r->sw[k];
                    pl->ng++;
                }
            }
        }
        fz_always(ctx) { free(pos); free(ex); free(nf); free(set); free(sg); }
        fz_catch(ctx) fz_rethrow(ctx);
        for (f = 0; f < r->nface; f++) {                                           /* what the person is told: the worst tier and its family */
            const ed_slot *a = &pl->neu[f], *b = &pl->suf[f];
            if (a->k >= 0) { if (a->tier > pl->tier) pl->tier = a->tier; if (a->tier == 3) pl->substituted = 1; }
            if (pl->moved && b->k >= 0 && b->tier == 3) { pl->substituted = 1; pl->tier = 3; }
            if (pl->moved && mid_end == p && b->k >= 0 && b->tier > pl->tier) pl->tier = b->tier;
        }
        for (f = 0; f < 2 * r->nface && !pl->used[0]; f++) {                       /* new text first, from the font of its first character on */
            const ed_slot *a = f < r->nface ? &pl->neu[(pl->ef + f) % r->nface] : &pl->suf[(pl->ef + f) % r->nface];
            if (a->k >= 0 && a->tier == pl->tier && (f < r->nface || pl->moved)) snprintf(pl->used, sizeof pl->used, "%s", a->used);
        }
        if (pl->overflow && !measure && !(o && (o->flags & MK_RUN_FORCE)))
            PFAIL(pl, "RUN_OVERFLOW", "The new text needs %.1f pt but only %.1f pt are free to the right. %s", A * hs, fmaxf(0.0f, cap), pl->cut ? "The rest would be cut off at the edge of its box." : "It would overlap the next text.");
    }
    fz_catch(ctx) {
        if (!pl->code[0]) { snprintf(pl->code, sizeof pl->code, "EDIT_FAILED"); snprintf(pl->msg, sizeof pl->msg, "The text could not be laid out (mupdf: %s)", fz_caught_message(ctx)); }
        rc = -1;
    }
    return rc;
}

/* ================================================================== measuring */

mk_status mk_run_measure_ex(mk_session *s, const mk_run *r, const char *new_text, const mk_run_opts *o, float *new_width, float *room, int *font_tier, char *font_used, int cap)
{
    ed_run er;
    ed_plan pl;
    mk_status st;
    float w;
    if (!s || !r || !new_text) return MK_E_ARG;
    if ((st = ed_resolve(s, r, &er)) != MK_OK) return st;
    if ((st = ed_editable(s, &er)) != MK_OK) { ed_free(&er); return st; }
    if (ed_plan_build(s, &er, new_text, o, 1, &pl) != 0) { st = mk_fail(s, MK_E_ARG, pl.code, "%s", pl.msg); plan_free(s->ctx, &pl); ed_free(&er); return st; }
    w = pl.changed ? pl.new_width : er.x[er.n];
    if (new_width) *new_width = w;
    if (room) *room = pl.changed ? pl.room : fmaxf(0.0f, fminf(ed_room(&er), ed_shown(&er, 0, er.n) - er.x[er.n]));
    if (font_tier) *font_tier = pl.tier;
    if (font_used && cap > 0) snprintf(font_used, (size_t)cap, "%s", pl.tier ? pl.used : strip_tag(er.face[er.mainf].fname));
    plan_free(s->ctx, &pl);
    ed_free(&er);
    return MK_OK;
}

mk_status mk_run_measure(mk_session *s, const mk_run *r, const char *new_text, float *new_width, float *room, int *font_tier, char *font_used, int cap)
{
    return mk_run_measure_ex(s, r, new_text, NULL, new_width, room, font_tier, font_used, cap);
}

/* ================================================================== the operation */

typedef struct {
    ed_run *r; ed_plan *pl;
    mk_text_removal rem;
    char form[16], code[32], msg[300];
    int failed0, removed, drawn;
    pdf_obj *res;                         /* WP-2.9b: the resource dictionary of the stream in which ed_at_removed left its marker (kept by this operation), NULL when there is none */
    char     marker[24];                  /* the name of that marker, "MkIns1" */
    fz_matrix ctm;                        /* the matrix of that stream at the marker (to the default user space of the page) */
    int      hook_calls;                  /* how often the filter called ed_at_removed */
} ed_op;

#define OFAIL(ctx, a, c, ...) do { snprintf((a)->code, sizeof (a)->code, "%s", (c)); snprintf((a)->msg, sizeof (a)->msg, __VA_ARGS__); fz_throw((ctx), FZ_ERROR_ARGUMENT, "%s", (c)); } while (0)

/* The quad of old characters [a, b) (non-synthetic ones), in the frame of the run. */
static mk_quad ed_union_quad(const ed_run *r, int a, int b)
{
    float smin = 1e30f, smax = -1e30f, hmin = 1e30f, hmax = -1e30f;
    int k, j;
    mk_quad q;
    for (k = a; k < b; k++) {
        const mk_char *c = &r->t->ch[r->i0 + k];
        const float *p = &c->quad.ulx;
        if (c->flags & MK_CH_SYNTHETIC) continue;
        for (j = 0; j < 8; j += 2) {
            float dx = p[j] - r->ox, dy = p[j + 1] - r->oy, s = dx * r->ux + dy * r->uy, h = dx * r->vx + dy * r->vy;
            smin = fminf(smin, s); smax = fmaxf(smax, s); hmin = fminf(hmin, h); hmax = fmaxf(hmax, h);
        }
    }
    q.ulx = r->ox + smin * r->ux + hmax * r->vx; q.uly = r->oy + smin * r->uy + hmax * r->vy;
    q.urx = r->ox + smax * r->ux + hmax * r->vx; q.ury = r->oy + smax * r->uy + hmax * r->vy;
    q.llx = r->ox + smin * r->ux + hmin * r->vx; q.lly = r->oy + smin * r->uy + hmin * r->vy;
    q.lrx = r->ox + smax * r->ux + hmin * r->vx; q.lry = r->oy + smax * r->uy + hmin * r->vy;
    return q;
}

/* Page resources of its own, the form under a name that is free, and the contents as [ q, original..., Q /MkT<n> Do ] (5.7.2 step 7). */
static void ed_attach(fz_context *ctx, pdf_document *doc, pdf_obj *pageobj, pdf_obj *form, char *name, size_t cap)
{
    pdf_obj *res = pdf_dict_get(ctx, pageobj, PDF_NAME(Resources)), *copy = NULL, *xo = NULL, *old, *arr = NULL, *qs = NULL, *ds = NULL;
    fz_buffer *b1 = NULL, *b2 = NULL;
    char body[64];
    int i, k, n;
    fz_var(copy); fz_var(xo); fz_var(arr); fz_var(qs); fz_var(ds); fz_var(b1); fz_var(b2);
    fz_try(ctx) {
        pdf_obj *old_xo;
        copy = pdf_is_dict(ctx, res) ? pdf_copy_dict(ctx, res) : pdf_new_dict(ctx, doc, 2);
        old_xo = pdf_dict_get(ctx, copy, PDF_NAME(XObject));
        xo = pdf_is_dict(ctx, old_xo) ? pdf_copy_dict(ctx, old_xo) : pdf_new_dict(ctx, doc, 2);
        for (i = 1; i < 10000; i++) { snprintf(name, cap, "MkT%d", i); if (!pdf_dict_gets(ctx, xo, name)) break; }
        pdf_dict_puts(ctx, xo, name, form);
        pdf_dict_put(ctx, copy, PDF_NAME(XObject), xo);
        pdf_dict_put(ctx, pageobj, PDF_NAME(Resources), copy);
        snprintf(body, sizeof body, "Q\n/%s Do\n", name);
        b1 = fz_new_buffer_from_copied_data(ctx, (const unsigned char *)"q\n", 2);
        b2 = fz_new_buffer_from_copied_data(ctx, (const unsigned char *)body, strlen(body));
        qs = pdf_add_stream(ctx, doc, b1, NULL, 0);
        ds = pdf_add_stream(ctx, doc, b2, NULL, 0);
        arr = pdf_new_array(ctx, doc, 8);
        pdf_array_push(ctx, arr, qs);
        old = pdf_dict_get(ctx, pageobj, PDF_NAME(Contents));
        if (pdf_is_array(ctx, old)) { n = pdf_array_len(ctx, old); for (k = 0; k < n; k++) pdf_array_push(ctx, arr, pdf_array_get(ctx, old, k)); }
        else if (old && !pdf_is_null(ctx, old)) pdf_array_push(ctx, arr, old);
        pdf_array_push(ctx, arr, ds);
        pdf_dict_put(ctx, pageobj, PDF_NAME(Contents), arr);
    }
    fz_always(ctx) { pdf_drop_obj(ctx, copy); pdf_drop_obj(ctx, xo); pdf_drop_obj(ctx, arr); pdf_drop_obj(ctx, qs); pdf_drop_obj(ctx, ds); fz_drop_buffer(ctx, b1); fz_drop_buffer(ctx, b2); }
    fz_catch(ctx) fz_rethrow(ctx);
}

/* WP-2.9b: called by the patched filter (pdf_redact_page_with_hook, decision 0015) at the place of the first run of removed glyphs, between q and Q, with the text
 * object ended. resources is the new resource dictionary of the stream being written (the page's, or that of a Form XObject instance). Only a marker is left, a
 * marked-content point that no reader draws and that the redaction's bookkeeping (ActualText spans, ToUnicode) takes for no text; ed_splice replaces it afterwards, so
 * that the order of work of WP-1.11 is kept. Only the first run is served: a second call (another text object under the same quad) is ignored. */
static void ed_at_removed(fz_context *ctx, void *opaque, pdf_document *doc, pdf_processor *chain, fz_matrix ctm, pdf_obj *resources)
{
    ed_op *a = (ed_op *)opaque;
    (void)doc;
    a->hook_calls++;
    if (a->res || !chain || !chain->op_MP || !resources) return;
    snprintf(a->marker, sizeof a->marker, "MkIns1");
    chain->op_MP(ctx, chain, a->marker);
    a->res = pdf_keep_obj(ctx, resources);
    a->ctm = ctm;
}

/* The object whose own content stream was written with the resource dictionary `res`: the page (holder) or the Form XObject instance. A kept reference, or NULL. */
static pdf_obj *ed_owner(fz_context *ctx, pdf_obj *page, pdf_obj *res)
{
    mk_reswalk w;
    pdf_obj *r, *owner, *found = NULL;
    memset(&w, 0, sizeof w);
    fz_var(found);
    fz_try(ctx) {
        mk_reswalk_push(ctx, &w, page, pdf_dict_get(ctx, page, PDF_NAME(Resources)), 0);
        while (!found && (r = mk_reswalk_next(ctx, &w, NULL, &owner)) != NULL) {
            pdf_obj *xo = pdf_dict_get(ctx, r, PDF_NAME(XObject));
            int i, n = pdf_dict_len(ctx, xo);
            if (r == res || (pdf_is_indirect(ctx, r) && pdf_to_num(ctx, r) == pdf_to_num(ctx, res))) { found = pdf_keep_obj(ctx, owner); break; }
            for (i = 0; i < n; i++) {
                pdf_obj *x = pdf_dict_get_val(ctx, xo, i);
                if (pdf_name_eq(ctx, pdf_dict_get(ctx, x, PDF_NAME(Subtype)), PDF_NAME(Form))) mk_reswalk_push(ctx, &w, x, pdf_dict_get(ctx, x, PDF_NAME(Resources)), 0);
            }
        }
    }
    fz_always(ctx) mk_reswalk_drop(ctx, &w);
    fz_catch(ctx) fz_rethrow(ctx);
    return found;
}

/* A name "<prefix><n>" that is not yet a key of dict (created under `key` of res when it is missing); the dictionary is returned. */
static pdf_obj *ed_free_name(fz_context *ctx, pdf_obj *res, pdf_obj *key, const char *prefix, char *name, size_t cap)
{
    pdf_obj *d = pdf_dict_get(ctx, res, key);
    int i;
    if (!pdf_is_dict(ctx, d)) d = pdf_dict_put_dict(ctx, res, key, 4);
    for (i = 1; i < 10000; i++) { snprintf(name, cap, "%s%d", prefix, i); if (!pdf_dict_gets(ctx, d, name)) break; }
    return d;
}

#define ED_CMP(p, w) (strncmp((const char *)(p), (w), strlen(w)) == 0)

/* Device output (cm, rg, BT, Tf, Tm, TJ, ET; gs when the colour has alpha) with the names of its fonts and graphics states replaced: from[i] becomes to[i]. The names
 * are the operands of Tf and gs; strings are hex, so a '/' only starts a name. */
static void ed_rename(fz_context *ctx, fz_buffer *out, const unsigned char *in, size_t n, char (*from)[16], char (*to)[16], int nmap)
{
    size_t i = 0;
    while (i < n) {
        if (in[i] == '/' && (i == 0 || in[i - 1] <= ' ')) {
            size_t b = i + 1, e = b, p;
            char nm[32];
            int k, hit = -1;
            while (e < n && in[e] > ' ' && !strchr("/[]<>()", in[e])) e++;
            snprintf(nm, sizeof nm, "%.*s", (int)(e - b > 30 ? 30 : e - b), (const char *)in + b);
            p = e;
            while (p < n && in[p] <= ' ') p++;                                  /* "/G0 gs" or "/F0 11 Tf" */
            if (p + 2 <= n && ED_CMP(in + p, "gs") && (p + 2 == n || in[p + 2] <= ' ')) { for (k = 0; k < nmap; k++) if (!strcmp(from[k], nm) && to[k][2] == 'G') hit = k; }
            else {
                while (p < n && in[p] > ' ') p++;
                while (p < n && in[p] <= ' ') p++;
                if (p + 2 <= n && ED_CMP(in + p, "Tf") && (p + 2 == n || in[p + 2] <= ' ')) { for (k = 0; k < nmap; k++) if (!strcmp(from[k], nm) && to[k][2] == 'F') hit = k; }
            }
            if (hit >= 0) { fz_append_printf(ctx, out, "/%s", to[hit]); i = e; continue; }
        }
        fz_append_byte(ctx, out, in[i++]);
    }
}

/* WP-2.9b: replaces the marker that ed_at_removed left by the new text. `dev` and `devres` are the device's output (operators and resources, written for the default
 * user space of the page). Throws on any failure: the operation is abandoned, the text is never put in a place that the stream does not show. */
static void ed_splice(fz_context *ctx, pdf_document *doc, ed_op *a, pdf_obj *pageobj, fz_buffer *dev, pdf_obj *devres)
{
    pdf_obj *own = NULL, *stm, *fd, *gd, *dfont, *dgs;
    fz_buffer *old = NULL, *nb = NULL, *add = NULL;
    unsigned char *data, *dd, *ad, *at = NULL;
    size_t len, mlen, i, dn, an;
    char from[ED_MAX_MAP][16], to[ED_MAX_MAP][16], mark[40], reset[16];
    int nmap = 0, k, count = 0;
    fz_matrix ctm = a->ctm;
    fz_var(own); fz_var(old); fz_var(nb); fz_var(add);
    fz_try(ctx) {
        if (!a->res) OFAIL(ctx, a, "EDIT_FAILED", "The new text could not be placed: no place was marked.");
        own = ed_owner(ctx, pageobj, a->res);
        if (!own) OFAIL(ctx, a, "EDIT_FAILED", "The new text could not be placed: the content stream of the removed text was not found.");
        stm = own == pageobj ? pdf_dict_get(ctx, pageobj, PDF_NAME(Contents)) : own;
        if (!pdf_is_stream(ctx, stm)) OFAIL(ctx, a, "EDIT_FAILED", "The new text could not be placed: the page contents are not one stream.");
        add = fz_new_buffer(ctx, 1024);
        /* resources: the device's fonts and graphics states under names of our own, in the resources of the stream */
        dfont = pdf_dict_get(ctx, devres, PDF_NAME(Font));
        dgs = pdf_dict_get(ctx, devres, PDF_NAME(ExtGState));
        if (pdf_dict_len(ctx, dfont) + pdf_dict_len(ctx, dgs) > ED_MAX_MAP) OFAIL(ctx, a, "EDIT_FAILED", "The new text could not be placed: it uses %d fonts and states.", pdf_dict_len(ctx, dfont) + pdf_dict_len(ctx, dgs));
        for (k = 0; k < pdf_dict_len(ctx, dfont); k++) {
            fd = ed_free_name(ctx, a->res, PDF_NAME(Font), "MkF", to[nmap], sizeof to[nmap]);
            snprintf(from[nmap], sizeof from[nmap], "%s", pdf_to_name(ctx, pdf_dict_get_key(ctx, dfont, k)));
            pdf_dict_puts(ctx, fd, to[nmap], pdf_dict_get_val(ctx, dfont, k));
            nmap++;
        }
        for (k = 0; k < pdf_dict_len(ctx, dgs); k++) {
            gd = ed_free_name(ctx, a->res, PDF_NAME(ExtGState), "MkG", to[nmap], sizeof to[nmap]);
            snprintf(from[nmap], sizeof from[nmap], "%s", pdf_to_name(ctx, pdf_dict_get_key(ctx, dgs, k)));
            pdf_dict_puts(ctx, gd, to[nmap], pdf_dict_get_val(ctx, dgs, k));
            nmap++;
        }
        gd = ed_free_name(ctx, a->res, PDF_NAME(ExtGState), "MkG", reset, sizeof reset);
        {   /* alpha 1, normal blend, no soft mask, no overprint: whatever the stream had set at this place (what else it has set, the clip above all, stays) */
            pdf_obj *g = pdf_dict_puts_dict(ctx, gd, reset, 8);
            pdf_dict_put(ctx, g, PDF_NAME(Type), PDF_NAME(ExtGState));
            pdf_dict_put_real(ctx, g, PDF_NAME(CA), 1.0);
            pdf_dict_put_real(ctx, g, PDF_NAME(ca), 1.0);
            pdf_dict_put(ctx, g, PDF_NAME(BM), PDF_NAME(Normal));
            pdf_dict_put(ctx, g, PDF_NAME(SMask), PDF_NAME(None));
            pdf_dict_put_bool(ctx, g, PDF_NAME(OP), 0);
            pdf_dict_put_bool(ctx, g, PDF_NAME(op), 0);
        }
        /* the operators: the text state the device takes for granted, then the matrix that brings the stream's space back to the page's default user space, then the device */
        fz_append_printf(ctx, add, "0 Tc 0 Tw 100 Tz 0 Tr 0 Ts\n/%s gs\n", reset);
        if (fabsf(ctm.a * ctm.d - ctm.b * ctm.c) < 1e-9f) OFAIL(ctx, a, "EDIT_FAILED", "The new text could not be placed: the matrix of the stream cannot be inverted.");
        if (!(fabsf(ctm.a - 1) < 1e-6f && fabsf(ctm.b) < 1e-6f && fabsf(ctm.c) < 1e-6f && fabsf(ctm.d - 1) < 1e-6f && fabsf(ctm.e) < 1e-4f && fabsf(ctm.f) < 1e-4f)) {
            fz_matrix iv = fz_invert_matrix(ctm);
            fz_append_printf(ctx, add, "%g %g %g %g %g %g cm\n", iv.a, iv.b, iv.c, iv.d, iv.e, iv.f);
        }
        dn = fz_buffer_storage(ctx, dev, &dd);
        ed_rename(ctx, add, dd, dn, from, to, nmap);
        /* the stream: the one marker is replaced */
        old = pdf_load_stream(ctx, stm);
        len = fz_buffer_storage(ctx, old, &data);
        snprintf(mark, sizeof mark, "/%s MP", a->marker);
        mlen = strlen(mark);
        for (i = 0; i + mlen <= len; i++) if (data[i] == '/' && memcmp(data + i, mark, mlen) == 0) { if (!at) at = data + i; count++; }
        if (count != 1) OFAIL(ctx, a, "EDIT_FAILED", "The new text could not be placed: the place marker was found %d times in the content stream.", count);
        an = fz_buffer_storage(ctx, add, &ad);
        nb = fz_new_buffer(ctx, len + an + 4);
        fz_append_data(ctx, nb, data, (size_t)(at - data));
        fz_append_byte(ctx, nb, '\n');
        fz_append_data(ctx, nb, ad, an);
        fz_append_data(ctx, nb, at + mlen, len - (size_t)(at + mlen - data));
        pdf_update_stream(ctx, doc, stm, nb, 0);
    }
    fz_always(ctx) { pdf_drop_obj(ctx, own); fz_drop_buffer(ctx, old); fz_drop_buffer(ctx, nb); fz_drop_buffer(ctx, add); }
    fz_catch(ctx) fz_rethrow(ctx);
}

static void ed_insert(fz_context *ctx, mk_session *s, ed_op *a)
{
    ed_run *r = a->r;
    ed_plan *pl = a->pl;
    pdf_document *doc = s->pdf;
    pdf_obj *pageobj = pdf_lookup_page_obj(ctx, doc, r->page), *resources = NULL, *form = NULL;
    fz_rect box;
    fz_matrix ctm;
    fz_buffer *contents = NULL;
    fz_device *dev = NULL;
    fz_text *txt = NULL;
    pdf_obj *fobj[ED_MAX_FONTS] = { NULL };                                    /* the font objects that the device makes */
    int i, f;
    fz_var(resources); fz_var(form); fz_var(contents); fz_var(dev); fz_var(txt);
    fz_try(ctx) {
        float rgb[3], alpha = (float)(r->argb >> 24) / 255.0f;
        rgb[0] = (float)((r->argb >> 16) & 255) / 255.0f; rgb[1] = (float)((r->argb >> 8) & 255) / 255.0f; rgb[2] = (float)(r->argb & 255) / 255.0f;
        if (alpha <= 0.0f) alpha = 1.0f;
        pdf_flatten_inheritable_page_items(ctx, pageobj);
        pdf_page_obj_transform(ctx, pageobj, &box, &ctm);
        resources = pdf_new_dict(ctx, doc, 4);
        contents = fz_new_buffer(ctx, 512);
        dev = pdf_new_pdf_device(ctx, doc, fz_invert_matrix(ctm), resources, contents);
        for (i = 0; i < pl->ng; i++) {                                        /* one text object per glyph: the position of each is absolute (a TJ would add up the rounding of the widths) */
            const edg *g = &pl->g[i];
            if (!g->font) continue;
            txt = fz_new_text(ctx);
            fz_show_glyph(ctx, txt, g->font, fz_make_matrix(r->size * r->hx * r->ux * g->hs, r->size * r->hx * r->uy * g->hs, r->size * r->hy * r->vx, r->size * r->hy * r->vy, g->x, g->y),
                          g->gid, g->cp, 0, 0, FZ_BIDI_LTR, FZ_LANG_UNSET);
            /* Fill and outline in one: the device can only do them one after the other, which would put the text on the page twice. It takes 0 Tr for granted. */
            for (f = 0; f < pl->nkept && pl->kept[f] != g->font; f++) { }
            if (f < pl->nkept && !fobj[f]) mk_forget_resources(s);             /* 1.0.2: MuPDF tells the fonts it adds apart by their file alone: another face of the same collection would be the first one again */
            if (g->sw != 0) fz_append_printf(ctx, contents, "%d Tr %g w %g %g %g RG\n", g->sw < 0 ? 1 : 2, fabsf(g->sw), rgb[0], rgb[1], rgb[2]);
            fz_fill_text(ctx, dev, txt, fz_identity, fz_device_rgb(ctx), rgb, alpha, fz_default_color_params);
            if (g->sw != 0) fz_append_string(ctx, contents, "0 Tr\n");
            if (f < pl->nkept && !fobj[f]) fobj[f] = pdf_add_cid_font(ctx, doc, g->font);        /* the object just made */
            fz_drop_text(ctx, txt);
            txt = NULL;
            a->drawn++;
        }
        fz_close_device(ctx, dev);
        for (f = 0; f < pl->nkept; f++) {                                      /* every font that drew: its used-glyph ToUnicode and its subset (decision 0006) */
            int *gid = (int *)fz_malloc(ctx, sizeof *gid * ((size_t)pl->ng + 1) * 2), *cp = gid + pl->ng + 1, nu = 0, k;
            fz_try(ctx) {
                for (i = 0; i < pl->ng; i++) {
                    if (pl->g[i].font != pl->kept[f]) continue;
                    for (k = 0; k < nu && gid[k] != pl->g[i].gid; k++) { }
                    if (k == nu) { gid[nu] = pl->g[i].gid; cp[nu] = pl->g[i].cp; nu++; }
                }
                if (nu > 0 && fobj[f]) mk_font_finish_added(ctx, doc, fobj[f], gid, cp, nu);
            }
            fz_always(ctx) fz_free(ctx, gid);
            fz_catch(ctx) fz_rethrow(ctx);
        }
        if (a->res)                                                           /* in the stream, at the marker of ed_at_removed */
            ed_splice(ctx, doc, a, pageobj, contents, resources);
        else {                                                                /* the old placement: after the page */
            form = pdf_new_xobject(ctx, doc, box, fz_identity, resources, contents);
            ed_attach(ctx, doc, pageobj, form, a->form, sizeof a->form);
        }
    }
    fz_always(ctx) {
        for (f = 0; f < ED_MAX_FONTS; f++) pdf_drop_obj(ctx, fobj[f]);
        fz_drop_device(ctx, dev); fz_drop_text(ctx, txt); fz_drop_buffer(ctx, contents); pdf_drop_obj(ctx, resources); pdf_drop_obj(ctx, form);
    }
    fz_catch(ctx) fz_rethrow(ctx);
}

/* 5.7.2 step 8. Untouched characters of the old index must be in the new one with the same code point and the same quad (0.01 pt); what is new
 * must be exactly the glyphs that were drawn, near where they were put. */
static int cmp_near(const mk_char *a, const mk_char *b, float tol)
{
    const float *p = &a->quad.ulx, *q = &b->quad.ulx;
    int k;
    for (k = 0; k < 8; k++) if (fabsf(p[k] - q[k]) > tol) return 0;
    return fabsf(a->origin_x - b->origin_x) <= tol && fabsf(a->origin_y - b->origin_y) <= tol;
}

static unsigned cell_hash(uint32_t cp, int ix, int iy) { return (cp * 2654435761u) ^ ((unsigned)ix * 40503u) ^ ((unsigned)iy * 9301u); }

static void ed_selfcheck(fz_context *ctx, mk_session *s, ed_op *a)
{
    ed_run *r = a->r;
    ed_plan *pl = a->pl;
    mk_textpage *t2 = NULL, *t1 = r->t;
    int *head = NULL, *next = NULL, nh = 1, i, j, dx, dy, bad = 0, extra = 0, missing = 0;
    unsigned char *used = NULL;
    fz_var(t2); fz_var(head); fz_var(next); fz_var(used);
    fz_try(ctx) {
        if (mk_text_page(s, r->page, MK_TEXT_DISPLAYED | MK_TEXT_NO_ALT, &t2) != MK_OK) OFAIL(ctx, a, "EDIT_SELFCHECK", "The page could not be read again after the change.");
        while (nh < 2 * t2->n + 2) nh <<= 1;
        head = (int *)fz_malloc(ctx, (size_t)nh * sizeof *head);
        next = (int *)fz_malloc(ctx, ((size_t)t2->n + 1) * sizeof *next);
        used = (unsigned char *)fz_calloc(ctx, (size_t)t2->n + 1, 1);
        memset(head, 0xFF, (size_t)nh * sizeof *head);
        for (j = 0; j < t2->n; j++) {
            unsigned h = cell_hash(t2->ch[j].cp, (int)floorf(t2->ch[j].origin_x / 2.0f), (int)floorf(t2->ch[j].origin_y / 2.0f)) & (unsigned)(nh - 1);
            next[j] = head[h]; head[h] = j;
        }
        for (i = 0; i < t1->n; i++) {                                           /* untouched characters */
            const mk_char *c = &t1->ch[i];
            int found = 0;
            if ((c->flags & MK_CH_SYNTHETIC) || (i >= r->i0 + pl->p && i < r->i0 + pl->q)) continue;
            for (dx = -1; dx <= 1 && !found; dx++) for (dy = -1; dy <= 1 && !found; dy++) {
                unsigned h = cell_hash(c->cp, (int)floorf(c->origin_x / 2.0f) + dx, (int)floorf(c->origin_y / 2.0f) + dy) & (unsigned)(nh - 1);
                for (j = head[h]; j >= 0; j = next[j])
                    if (!used[j] && t2->ch[j].cp == c->cp && cmp_near(c, &t2->ch[j], 0.01f)) { used[j] = 1; found = 1; break; }
            }
            if (!found) missing++;
        }
        for (i = 0; i < pl->ng; i++) {                                          /* the new glyphs, near where they were put */
            int found = 0;
            if (!pl->g[i].font) continue;
            for (dx = -1; dx <= 1 && !found; dx++) for (dy = -1; dy <= 1 && !found; dy++) {
                unsigned h = cell_hash((uint32_t)pl->g[i].cp, (int)floorf(pl->g[i].x / 2.0f) + dx, (int)floorf(pl->g[i].y / 2.0f) + dy) & (unsigned)(nh - 1);
                for (j = head[h]; j >= 0; j = next[j])
                    if (!used[j] && t2->ch[j].cp == (uint32_t)pl->g[i].cp && fabsf(t2->ch[j].origin_x - pl->g[i].x) < 0.5f && fabsf(t2->ch[j].origin_y - pl->g[i].y) < 0.5f) { used[j] = 1; found = 1; break; }
            }
            if (!found) bad++;
        }
        for (j = 0; j < t2->n; j++) if (!used[j] && !(t2->ch[j].flags & MK_CH_SYNTHETIC)) extra++;
        if (missing || bad || extra || g_fail_selfcheck)
            OFAIL(ctx, a, "EDIT_SELFCHECK", "The change was cancelled because the text around it could change (%d untouched characters moved or lost, %d new ones not where expected, %d unexpected).%s",
                  missing, bad, extra, g_fail_selfcheck ? " (forced by a test switch)" : "");
    }
    fz_always(ctx) { mk_text_free(t2); fz_free(ctx, head); fz_free(ctx, next); fz_free(ctx, used); }
    fz_catch(ctx) fz_rethrow(ctx);
}

static void ed_body(fz_context *ctx, mk_session *s, void *argp)
{
    ed_op *a = (ed_op *)argp;
    ed_run *r = a->r;
    ed_plan *pl = a->pl;
    mk_forget_resources(s);
    a->failed0 = s->diag.fonts.cjk_failed;
    if (pl->q > pl->p) {
        mk_quad q = ed_union_quad(r, pl->p, pl->q);
        mk_redact_text_only(ctx, s, r->page, &q, 1, &a->rem, pl->ng > 0 && !g_append && !(pl->overflow && pl->cut) ? ed_at_removed : NULL, a);      /* forced over the edge of its clip: after the page, where it is seen */
        a->removed = pl->q - pl->p;
        if (s->diag.fonts.cjk_failed > a->failed0) fz_throw(ctx, FZ_ERROR_ARGUMENT, "FONT_LOADER_UNAVAILABLE");
    }
    if (pl->ng > 0) ed_insert(ctx, s, a);
    ed_selfcheck(ctx, s, a);
    mk_forget_resources(s);                                                   /* the cached font objects are subsets now: no other add may take them */
    mk_mark_changed(s, r->page);
}

/* ================================================================== replacing */

static void ed_result(mk_json_out *j, const ed_run *r, const ed_plan *pl, const ed_op *a, const char *old_text, const char *new_text)
{
    static const char *const tier_name[] = { "none", "document", "system", "fallback" };
    mk_json_begin_object(j);
    mk_json_kint(j, "page", r->page + 1);
    mk_json_kstr(j, "old", old_text);
    mk_json_kstr(j, "new", new_text);
    mk_json_kbool(j, "changed", pl->changed);
    if (pl->changed) {
        mk_json_key(j, "font");
        mk_json_begin_object(j);
        mk_json_kint(j, "tier", pl->tier);
        mk_json_kstr(j, "tier_name", tier_name[pl->tier]);
        mk_json_kstr(j, "used", pl->used);
        mk_json_kstr(j, "original", r->face[pl->ef].fname);
        mk_json_kbool(j, "embedded", r->face[pl->ef].embedded);
        mk_json_kbool(j, "subset", r->face[pl->ef].subset);
        mk_json_kbool(j, "substituted", pl->substituted);
        mk_json_end_object(j);
        mk_json_key(j, "touched");
        mk_json_begin_object(j);
        mk_json_kint(j, "from", pl->p); mk_json_kint(j, "to", pl->q);
        mk_json_kint(j, "removed_glyphs", a->removed); mk_json_kint(j, "drawn_glyphs", a->drawn);
        mk_json_kbool(j, "suffix_moved", pl->moved);
        mk_json_end_object(j);
        mk_json_key(j, "width");
        mk_json_begin_object(j);
        mk_json_knum(j, "before", r->x[r->n]); mk_json_knum(j, "after", pl->new_width); mk_json_knum(j, "room", pl->room);
        mk_json_knum(j, "hscale", pl->hs); mk_json_kbool(j, "overflow", pl->overflow);
        mk_json_end_object(j);
        mk_json_kstr(j, "form", a->form);
        mk_json_kstr(j, "placement", a->res ? "stream" : "appended");
        mk_json_kint(j, "actualtext_keys", a->rem.actual_keys);
        mk_json_kint(j, "tounicode_fonts_trimmed", a->rem.tounicode_fonts);
        mk_json_key(j, "warnings");
        mk_json_begin_array(j);
        if (pl->substituted) {
            mk_json_begin_object(j);
            mk_json_kstr(j, "code", "FONT_SUBSTITUTED");
            mk_json_kstr(j, "message", "The font of this text could not be used for the new text; a substitute was used.");
            mk_json_end_object(j);
        }
        if (pl->overflow) {
            mk_json_begin_object(j);
            mk_json_kstr(j, "code", "RUN_OVERFLOW");
            mk_json_kstr(j, "message", pl->cut ? "The new text is squeezed to 90 % and still goes over the edge of the box that the old text was in." : "The new text is squeezed to 90 % and still overlaps the text to its right.");
            mk_json_end_object(j);
        }
        mk_json_end_array(j);
    }
    mk_json_end_object(j);
}

mk_status mk_run_replace_ex(mk_session *s, const mk_run *mr, const char *new_text, const mk_run_opts *o, mk_json_out *result)
{
    ed_run er;
    ed_plan pl;
    ed_op op;
    mk_status st;
    char *old_text;
    if (!s || !mr || !new_text) return MK_E_ARG;
    if ((st = ed_resolve(s, mr, &er)) != MK_OK) return st;
    if ((st = ed_editable(s, &er)) != MK_OK) { ed_free(&er); return st; }
    if (ed_plan_build(s, &er, new_text, o, 0, &pl) != 0) {
        st = mk_fail(s, strcmp(pl.code, "EDIT_BAD_TEXT") == 0 ? MK_E_ARG : MK_E_UNSUPPORTED, pl.code, "%s", pl.msg);
        plan_free(s->ctx, &pl); ed_free(&er);
        return st;
    }
    memset(&op, 0, sizeof op);
    op.r = &er; op.pl = &pl;
    old_text = ed_text(&er);
    if (!old_text) { plan_free(s->ctx, &pl); ed_free(&er); return mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory"); }
    if (pl.changed) {
        st = mk_run_op(s, "text.replace", ed_body, &op);
        if (st != MK_OK) {
            if (s->diag.fonts.cjk_failed > op.failed0 && mk_fonts_require(s) != MK_OK) st = MK_E_UNSUPPORTED;
            else if (op.code[0]) st = mk_fail(s, strcmp(op.code, "EDIT_SELFCHECK") == 0 ? MK_E_VERIFY_FAILED : MK_E_ARG, op.code, "%s", op.msg);
        }
    }
    if (st == MK_OK && result) ed_result(result, &er, &pl, &op, old_text, new_text);
    if (op.res) pdf_drop_obj(s->ctx, op.res);
    free(old_text);
    plan_free(s->ctx, &pl);
    ed_free(&er);
    return st;
}

mk_status mk_run_replace(mk_session *s, const mk_run *r, const char *new_text, int flags, mk_json_out *result)
{
    mk_run_opts o;
    memset(&o, 0, sizeof o);
    o.flags = flags;
    return mk_run_replace_ex(s, r, new_text, &o, result);
}

/* ================================================================== find (the CLI's way to a run) */

mk_status mk_run_find(mk_session *s, int page, const char *needle, int occurrence, mk_run *out, int *cp_begin, int *cp_end, int *total)
{
    mk_textpage *t = NULL;
    mk_span *sp;
    mk_status st;
    int n, i, c0 = -1, c1 = -1, i0, i1, crossing = 0;
    ed_run er;
    if (!s || !needle || !needle[0]) return MK_E_ARG;
    if ((st = ed_index(s, page, &t)) != MK_OK) return st;
    sp = (mk_span *)malloc(20000 * sizeof *sp);
    if (!sp) { mk_text_free(t); return mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory"); }
    n = mk_text_search(t, needle, 0, sp, 20000);
    if (n == 0) n = mk_text_search(t, needle, MK_SEARCH_JOINED, sp, 20000);     /* "36개월" where the index reads "36 개월" */
    if (total) *total = n < 0 ? 0 : n;
    if (n < 0 || occurrence == 0) { free(sp); mk_text_free(t); return n < 0 ? mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory") : MK_OK; }
    if (occurrence < 1 || occurrence > n) { free(sp); mk_text_free(t); return mk_fail(s, MK_E_ARG, "NO_MATCH", "The text was found %d time(s) on page %d, not %d.", n, page + 1, occurrence); }
    for (i = sp[occurrence - 1].begin; i < sp[occurrence - 1].end; i++) {
        if (t->norm[i] == MK_TOK_LB || t->norm[i] == MK_TOK_GAP) crossing = 1;
        if (t->norm_src[i] < 0) continue;
        if (c0 < 0) c0 = t->norm_src[i];
        c1 = t->norm_src[i] + t->norm_len[i];
    }
    free(sp);
    if (c0 < 0) { mk_text_free(t); return mk_fail(s, MK_E_ARG, "NO_MATCH", "The match has no characters."); }
    ed_extent(t, c0, &i0, &i1);
    if (crossing || c1 > i1 || c0 < i0) {                                       /* vertical or invisible text is refused for what it is, not for the runs it falls apart into */
        if ((st = ed_load(s, page, t, c0, &er)) != MK_OK) return st;
        st = ed_editable(s, &er);
        ed_free(&er);
        return st != MK_OK ? st : mk_fail(s, MK_E_UNSUPPORTED, "EDIT_SPANS_RUNS", "The text crosses a line, a table cell or runs of different size or colour; select text inside one run.");
    }
    if ((st = ed_load(s, page, t, c0, &er)) != MK_OK) return st;
    if (cp_begin) *cp_begin = c0 - er.i0;
    if (cp_end) *cp_end = c1 - er.i0;
    st = out ? ed_fill(&er, out) : MK_OK;
    ed_free(&er);
    return st;
}
