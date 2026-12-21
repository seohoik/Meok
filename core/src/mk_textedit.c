/* mk_textedit.c: replacing the original text of one run (design 5.7, WP-1.11).
 *
 * A run is a maximal sequence of characters of the text index (5.2) on one MuPDF line that share font, size and colour. Replacing it is ONE
 * journal operation named "text.replace" (undo restores the original exactly):
 *   1. plan (no change yet): strip the common prefix and suffix of old and new text; choose the font in three tiers (document font, same family
 *      from Windows, fallback 바탕 or 맑은 고딕); lay the new glyphs out from the origin of the first changed character with the natural advance
 *      of the new font plus the run's own spacing (so justified lines keep their spacing); if the changed middle has another width the unchanged
 *      suffix is re-inserted shifted; if the text does not fit the room to the next object it is squeezed to 90 %, beyond that it is refused
 *      unless MK_RUN_FORCE is given.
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
#define ED_MAX_FONTS  8
#define ED_MAX_MAP    24                 /* fonts and graphics states of the device's output that ed_splice renames */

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

typedef struct {
    mk_session  *s;
    mk_textpage *t;
    int          page, i0, i1, n;
    fz_font     *font;                    /* the run's own font (kept), NULL when the second extraction did not find it */
    char         fname[96];
    int          wmode, embedded, subset, bold, italic, serif, invisible;
    float        ux, uy, vx, vy, ox, oy, size;     /* baseline direction, glyph up direction, origin of the first character (page space) */
    uint32_t     argb;
    float       *x;                       /* n + 1: start of old character k along u from the first origin; x[n] is the end of the run */
    uint32_t    *cp;
    mk_rect      box;
} ed_run;

static int is_sp(uint32_t c) { return c == ' ' || c == 0xA0 || c == 0x3000; }

static int same_run(const mk_char *c, const mk_char *d)
{
    if (c->line != d->line) return 0;
    if ((c->flags | d->flags) & MK_CH_SYNTHETIC) return 1;
    return c->font_id == d->font_id && fabsf(c->size - d->size) < 0.01f && c->argb == d->argb;
}

static void ed_extent(const mk_textpage *t, int at, int *i0, int *i1)
{
    int a = at, b = at + 1;
    while (a > 0 && same_run(&t->ch[a - 1], &t->ch[at])) a--;
    while (b < t->n && same_run(&t->ch[b], &t->ch[at])) b++;
    while (a < b && (t->ch[a].flags & MK_CH_SYNTHETIC)) a++;           /* a gap that MuPDF turned into a space is not part of the text */
    while (b > a && (t->ch[b - 1].flags & MK_CH_SYNTHETIC)) b--;
    *i0 = a; *i1 = b;
}

static void ed_free(ed_run *r)
{
    if (r->s && r->font) fz_drop_font(r->s->ctx, r->font);
    if (r->t) mk_text_free(r->t);
    free(r->x); free(r->cp);
    memset(r, 0, sizeof *r);
}

/* The MuPDF font and writing mode of the first character: the index keeps font names only, so the page is extracted a second time (same flags as mk_text.c). */
static void ed_font(ed_run *r)
{
    fz_context *ctx = r->s->ctx;
    const mk_char *c0 = &r->t->ch[r->i0];
    fz_page *pg = NULL;
    fz_stext_page *st = NULL;
    fz_try(ctx) {
        fz_stext_options o;
        fz_stext_block *b;
        int found = 0;
        pg = fz_load_page(ctx, r->s->doc, r->page);
        fz_init_stext_options(ctx, &o);
        o.flags = FZ_STEXT_USE_CID_FOR_UNKNOWN_UNICODE;
        st = fz_new_stext_page_from_page(ctx, pg, &o);
        for (b = st->first_block; b && !found; b = b->next) {
            fz_stext_line *ln;
            if (b->type != FZ_STEXT_BLOCK_TEXT) continue;
            for (ln = b->u.t.first_line; ln && !found; ln = ln->next) {
                fz_stext_char *c;
                for (c = ln->first_char; c; c = c->next)
                    if (fabsf(c->origin.x - c0->origin_x) < 0.01f && fabsf(c->origin.y - c0->origin_y) < 0.01f && c->font) {
                        r->font = fz_keep_font(ctx, c->font);
                        r->wmode = ln->wmode;
                        found = 1;
                        break;
                    }
            }
        }
    }
    fz_always(ctx) { fz_drop_stext_page(ctx, st); fz_drop_page(ctx, pg); }
    fz_catch(ctx) { fz_rethrow_if(ctx, FZ_ERROR_SYSTEM); }
}

static int has_tag(const char *n)
{
    int i;
    if (!n || strlen(n) < 7 || n[6] != '+') return 0;
    for (i = 0; i < 6; i++) if (n[i] < 'A' || n[i] > 'Z') return 0;
    return 1;
}

/* Is a font of this name, in the resources of the page or of the forms it draws, embedded (a font file in its descriptor)? MuPDF's own flags cannot say: the base 14
 * fonts are not substitutes in its sense, yet there is nothing of them in the file. */
static int pdf_embedded(fz_context *ctx, pdf_obj *res, const char *name, int depth, int *seen, int *nseen)
{
    pdf_obj *fd = pdf_dict_get(ctx, res, PDF_NAME(Font)), *xo = pdf_dict_get(ctx, res, PDF_NAME(XObject));
    int i, n = pdf_dict_len(ctx, fd);
    if (depth > 4) return 0;
    for (i = 0; i < n; i++) {
        pdf_obj *f = pdf_dict_get_val(ctx, fd, i), *d = f;
        if (pdf_name_eq(ctx, pdf_dict_get(ctx, f, PDF_NAME(Subtype)), PDF_NAME(Type0))) d = pdf_array_get(ctx, pdf_dict_get(ctx, f, PDF_NAME(DescendantFonts)), 0);
        /* The name MuPDF gives a Type0 font can be the descendant's /BaseFont or the descriptor's /FontName, which often differ from the Type0 /BaseFont
         * ("X-Identity-H", or "Malgun Gothic Regular" over "MalgunGothic"): any of the three is this font (lead fix after a held-out test, 2026-12-18). */
        if (strcmp(pdf_to_name(ctx, pdf_dict_get(ctx, f, PDF_NAME(BaseFont))), name) != 0 && strcmp(pdf_to_name(ctx, pdf_dict_get(ctx, d, PDF_NAME(BaseFont))), name) != 0 &&
            strcmp(pdf_to_name(ctx, pdf_dict_get(ctx, pdf_dict_get(ctx, d, PDF_NAME(FontDescriptor)), PDF_NAME(FontName))), name) != 0) continue;
        d = pdf_dict_get(ctx, d, PDF_NAME(FontDescriptor));
        if (pdf_dict_get(ctx, d, PDF_NAME(FontFile)) || pdf_dict_get(ctx, d, PDF_NAME(FontFile2)) || pdf_dict_get(ctx, d, PDF_NAME(FontFile3))) return 1;
    }
    n = pdf_dict_len(ctx, xo);
    for (i = 0; i < n; i++) {
        pdf_obj *x = pdf_dict_get_val(ctx, xo, i);
        int num = pdf_to_num(ctx, x), k;
        if (!pdf_name_eq(ctx, pdf_dict_get(ctx, x, PDF_NAME(Subtype)), PDF_NAME(Form))) continue;
        for (k = 0; k < *nseen && seen[k] != num; k++) { }
        if (k < *nseen) continue;
        if (*nseen < 64) seen[(*nseen)++] = num;
        if (pdf_embedded(ctx, pdf_dict_get(ctx, x, PDF_NAME(Resources)), name, depth + 1, seen, nseen)) return 1;
    }
    return 0;
}

/* Takes ownership of t (also on failure). `at` is a non-synthetic character of the run. */
static mk_status ed_load(mk_session *s, int page, mk_textpage *t, int at, ed_run *r)
{
    const mk_char *c0, *cl;
    int k;
    float sx, sy, d;
    memset(r, 0, sizeof *r);
    r->s = s; r->t = t; r->page = page;
    if (at < 0 || at >= t->n || (t->ch[at].flags & MK_CH_SYNTHETIC)) { ed_free(r); return mk_fail(s, MK_E_ARG, "NO_TEXT", "There is no text at this point."); }
    ed_extent(t, at, &r->i0, &r->i1);
    r->n = r->i1 - r->i0;
    if (r->n <= 0) { ed_free(r); return mk_fail(s, MK_E_ARG, "NO_TEXT", "There is no text at this point."); }
    r->x = (float *)malloc(((size_t)r->n + 1) * sizeof *r->x);
    r->cp = (uint32_t *)malloc(((size_t)r->n + 1) * sizeof *r->cp);
    if (!r->x || !r->cp) { ed_free(r); return mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory"); }
    c0 = &t->ch[r->i0];
    sx = c0->quad.urx - c0->quad.ulx; sy = c0->quad.ury - c0->quad.uly;
    d = sqrtf(sx * sx + sy * sy);
    r->ux = d > 1e-6f ? sx / d : 1.0f; r->uy = d > 1e-6f ? sy / d : 0.0f;
    sx = c0->quad.ulx - c0->quad.llx; sy = c0->quad.uly - c0->quad.lly;
    d = sqrtf(sx * sx + sy * sy);
    r->vx = d > 1e-6f ? sx / d : -r->uy; r->vy = d > 1e-6f ? sy / d : r->ux;
    r->ox = c0->origin_x; r->oy = c0->origin_y; r->size = c0->size; r->argb = c0->argb;
    r->box.x0 = r->box.y0 = 1e30f; r->box.x1 = r->box.y1 = -1e30f;
    r->invisible = (c0->flags & MK_CH_INVISIBLE) != 0;
    for (k = 0; k < r->n; k++) {
        const mk_char *c = &t->ch[r->i0 + k];
        const float *q = &c->quad.ulx;
        int j;
        r->cp[k] = c->cp;
        r->x[k] = (c->origin_x - r->ox) * r->ux + (c->origin_y - r->oy) * r->uy;
        if (c->flags & MK_CH_SYNTHETIC) continue;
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
    snprintf(r->fname, sizeof r->fname, "%s", c0->font_id < t->n_fonts ? t->font_names[c0->font_id] : "");
    r->subset = has_tag(r->fname);
    ed_font(r);
    r->bold = (c0->flags & MK_CH_BOLD) != 0;
    if (r->font) {
        fz_context *ctx = s->ctx;
        fz_font_flags_t *fl = fz_font_flags(r->font);
        int seen[64], nseen = 0, emb = 0;
        fz_try(ctx) emb = pdf_embedded(ctx, pdf_dict_get_inheritable(ctx, pdf_lookup_page_obj(ctx, s->pdf, page), PDF_NAME(Resources)), r->fname, 0, seen, &nseen);
        fz_catch(ctx) emb = 0;
        r->embedded = emb && !fl->ft_substitute && !fz_font_t3_procs(ctx, r->font);
        r->bold |= fz_font_is_bold(ctx, r->font); r->italic = fz_font_is_italic(ctx, r->font); r->serif = fz_font_is_serif(ctx, r->font);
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
    snprintf(out->font, sizeof out->font, "%s", r->fname);
    out->size = r->size; out->embedded = r->embedded; out->subset = r->subset; out->vertical = r->wmode; out->invisible = r->invisible;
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

typedef struct { fz_font *font; int gid, cp; float x, y, hs; } edg;     /* font NULL: an advance only (a space the font has no glyph for) */

typedef struct {
    int      changed;
    uint32_t *nw; int m;                  /* new text */
    int      p, sl, q, moved;             /* common prefix, common suffix, touched old range [p, q), suffix re-inserted */
    int      tier; char used[96]; int substituted;
    edg     *g; int ng;
    fz_font *kept[ED_MAX_FONTS]; int nkept;
    float    hs, w_old, w_new, delta, room, new_width;
    int      overflow;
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

static void keep_font(fz_context *ctx, ed_plan *pl, fz_font *f)
{
    int i;
    for (i = 0; i < pl->nkept; i++) if (pl->kept[i] == f) return;
    if (pl->nkept < ED_MAX_FONTS) pl->kept[pl->nkept++] = fz_keep_font(ctx, f);
}

static const char *strip_tag(const char *n) { return has_tag(n) ? n + 7 : n; }

static int has_all(fz_context *ctx, fz_font *f, const uint32_t *c, int n)
{
    int i;
    for (i = 0; i < n; i++) if (fz_encode_character(ctx, f, (int)c[i]) <= 0) return 0;
    return 1;
}

static fz_font *load_family(fz_context *ctx, const char *name, int bold, int italic, int *not_embeddable)
{
    fz_font *f = fz_load_system_font(ctx, name, bold, italic, 0);
    if (f && !pdf_font_writing_supported(ctx, f)) { fz_drop_font(ctx, f); f = NULL; if (not_embeddable) *not_embeddable = 1; }
    return f;
}

/* The three tiers of 5.7.2 step 3 for the characters c[0..n). Sets pl->font (kept), tier, used, substituted. */
static void ed_choose(fz_context *ctx, const ed_run *r, const mk_run_opts *o, const uint32_t *c, int n, ed_plan *pl)
{
    fz_font *f = NULL;
    char key[MK_FONT_KEY_MAX], hk[MK_FONT_KEY_MAX];
    int noemb = 0;
    const char *fam = strip_tag(r->fname);
    if (o && o->font_family && o->font_family[0]) {                              /* the user's own choice: it must have every character */
        f = load_family(ctx, o->font_family, r->bold, r->italic, &noemb);
        if (!f) PFAIL(pl, noemb ? "FONT_NOT_EMBEDDABLE" : "FONT_NOT_FOUND", noemb ? "The font '%s' does not allow embedding in a document." : "The font '%s' is not installed.", o->font_family);
        if (!has_all(ctx, f, c, n)) { fz_drop_font(ctx, f); PFAIL(pl, "EDIT_GLYPH_MISSING", "The font '%s' does not have every character of the new text.", o->font_family); }
        pl->tier = 2; snprintf(pl->used, sizeof pl->used, "%s", o->font_family);
    } else if (r->font && r->embedded && pdf_font_writing_supported(ctx, r->font) && has_all(ctx, r->font, c, n)) {       /* tier 1: the document's own font */
        f = fz_keep_font(ctx, r->font);
        pl->tier = 1; snprintf(pl->used, sizeof pl->used, "%s", fam);
    } else {
        mk_font_key(fam, key, sizeof key);
        mk_font_key(g_hide, hk, sizeof hk);
        if (!(hk[0] && strstr(key, hk))) {                                          /* tier 2: the same family from Windows (hidden by the test switch) */
            const char *alias = strncmp(key, "helvetica", 9) == 0 ? "Arial" : strncmp(key, "times", 5) == 0 ? "Times New Roman" : strncmp(key, "courier", 7) == 0 ? "Courier New" : NULL;
            const char *got = fam;
            f = load_family(ctx, fam, r->bold, r->italic, NULL);
            if (!f && alias) { f = load_family(ctx, alias, r->bold, r->italic, NULL); got = alias; }     /* Helvetica, Times and Courier: the Windows look-alikes */
            if (f && !has_all(ctx, f, c, n)) { fz_drop_font(ctx, f); f = NULL; }
            if (f) { pl->tier = 2; snprintf(pl->used, sizeof pl->used, "%s", got); }
        }
        if (!f) {                                                                      /* tier 3: 바탕 or 맑은 고딕, with a warning */
            const char *fb = r->serif ? "Batang" : "Malgun Gothic";
            f = load_family(ctx, fb, r->bold, r->italic, NULL);
            if (!f) PFAIL(pl, "FONT_NOT_FOUND", "No installed font can show this text (looked for %s).", fb);
            pl->tier = 3; pl->substituted = 1; snprintf(pl->used, sizeof pl->used, "%s", fb);
        }
    }
    pl->kept[pl->nkept++] = f;                                                        /* the reference of fz_load_system_font / fz_keep_font */
}

/* One glyph: the chosen font alone for tiers 1 and 2, with MuPDF's fallback fonts for tier 3. */
static void ed_glyph(fz_context *ctx, ed_plan *pl, uint32_t cp, edg *g, float *adv)
{
    fz_font *f = pl->kept[0];
    int gid = pl->tier == 3 ? fz_encode_character_with_fallback(ctx, f, (int)cp, 0, FZ_LANG_UNSET, &f) : fz_encode_character(ctx, f, (int)cp);
    memset(g, 0, sizeof *g);
    g->cp = (int)cp; g->hs = 1.0f;
    if (gid <= 0) {
        char ch[8];
        if (is_sp(cp)) { *adv = 0.25f; return; }
        ch[mk_utf8_put(ch, cp)] = '\0';
        PFAIL(pl, "EDIT_GLYPH_MISSING", "The character '%s' (U+%04X) is not in the font and no fallback font can supply it. Remove it or choose another font.", ch, cp);
    }
    if (!pdf_font_writing_supported(ctx, f)) PFAIL(pl, "FONT_NOT_EMBEDDABLE", "The font that has U+%04X does not allow embedding in a document.", cp);
    keep_font(ctx, pl, f);
    g->font = f; g->gid = gid;
    *adv = fz_advance_glyph(ctx, f, gid, 0);
}

/* The spacing the run has beyond the natural advance of the chosen font (em), "tracking" of 5.7.2 step 4, measured against the new font so that a document whose
 * widths differ from its font (a non-embedded font drawn at 1 em a digit) keeps its pitch. ex[k] is the extra of old character k (NAN: no glyph or a jump);
 * cls[] its mean for narrow characters, wide ones (from U+1100) and spaces, so that a character the run does not contain still gets the pitch of its kind.
 * Spaces that MuPDF only inferred give their gap as an absolute advance (sp_abs, else -1). */
static void ed_pitch(fz_context *ctx, const ed_run *r, fz_font *f, float *ex, float cls[3], float *sp_abs)
{
    double sum[4] = { 0, 0, 0, 0 }, sa = 0;
    int cnt[4] = { 0, 0, 0, 0 }, na = 0, k, c;
    for (k = 0; k < r->n; k++) {
        const mk_char *ch = &r->t->ch[r->i0 + k];
        float dist = k + 1 < r->n ? r->x[k + 1] - r->x[k] : 0, e;
        int gid;
        ex[k] = NAN;
        if (k + 1 >= r->n) continue;
        if (ch->flags & MK_CH_SYNTHETIC) { sa += dist / r->size; na++; continue; }
        if (r->t->ch[r->i0 + k + 1].flags & MK_CH_SYNTHETIC) continue;
        gid = f ? fz_encode_character(ctx, f, (int)ch->cp) : 0;
        if (gid <= 0) continue;
        e = (dist - fz_advance_glyph(ctx, f, gid, 0) * r->size) / r->size;
        if (fabsf(e) > 1.0f) continue;                                                /* a jump (tab, column), not spacing */
        ex[k] = e;
        c = is_sp(ch->cp) ? 2 : ch->cp >= 0x1100 ? 1 : 0;
        sum[c] += e; cnt[c]++; sum[3] += e; cnt[3]++;
    }
    for (c = 0; c < 3; c++) cls[c] = cnt[c] ? (float)(sum[c] / cnt[c]) : cnt[3] ? (float)(sum[3] / cnt[3]) : 0.0f;
    if (!cnt[2] && cnt[0] + cnt[1]) cls[2] = cnt[0] ? cls[0] : cls[1];
    *sp_abs = na && !cnt[2] ? (float)(sa / na) : -1.0f;
}

/* The extra advance for a new character: that of the same character in the run when there is one, else the mean of its kind. */
static float ed_extra(const ed_run *r, const float *ex, const float cls[3], uint32_t cp)
{
    double sum = 0;
    int k, n = 0;
    for (k = 0; k < r->n; k++) if (r->cp[k] == cp && !isnan(ex[k])) { sum += ex[k]; n++; }
    return n ? (float)(sum / n) : cls[is_sp(cp) ? 2 : cp >= 0x1100 ? 1 : 0];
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
        float cls[3], sp_abs, A = 0, B, S, pen = 0, last_extra = 0, hs = 1.0f, delta, tol = ED_TOL_EM * r->size, ppx, ppy;
        float *pos = NULL, *ex = NULL;
        fz_var(pos); fz_var(ex);
        pl->hs = 1.0f;
        if (m - p > 0) ed_choose(ctx, r, o, pl->nw + p, m - p, pl);
        pl->g = (edg *)calloc((size_t)(m - p) + (size_t)n + 1, sizeof *pl->g);
        if (!pl->g) PFAIL(pl, "INTERNAL", "out of memory");
        pos = (float *)malloc(((size_t)(m - p) + 1) * sizeof *pos);
        ex = (float *)malloc(((size_t)n + 1) * sizeof *ex);
        if (!pos || !ex) PFAIL(pl, "INTERNAL", "out of memory");
        ed_pitch(ctx, r, pl->nkept ? pl->kept[0] : NULL, ex, cls, &sp_abs);
        fz_try(ctx) {
            for (j = p; j < mid_end; j++) {                                        /* the new middle at its natural advance plus the run's own spacing */
                float adv, extra;
                ed_glyph(ctx, pl, pl->nw[j], &pl->g[pl->ng], &adv);
                extra = is_sp(pl->nw[j]) && sp_abs >= 0 ? sp_abs - adv : ed_extra(r, ex, cls, pl->nw[j]);
                pos[pl->ng] = pen;
                pen += (adv + extra) * r->size;
                last_extra = extra * r->size;
                pl->ng++;
            }
            if (sl == 0 && pl->ng > 0) pen -= last_extra;                          /* the spacing after the last character is not part of the width */
            A = pen;
            B = r->x[n - sl] - r->x[p];
            S = r->x[n] - r->x[n - sl];
            pl->room = ed_room(r);
            if (A > B + pl->room + 0.01f) {                                        /* does not fit: squeeze to 90 %, beyond that it is an overflow */
                hs = (B + pl->room) / A;
                if (hs < ED_MIN_SCALE) { hs = ED_MIN_SCALE; pl->overflow = 1; }
            }
            delta = A * hs - B;
            pl->hs = hs; pl->w_old = B; pl->w_new = A * hs; pl->delta = delta;
            pl->q = (sl > 0 && fabsf(delta) > tol) ? n : n - sl;
            pl->moved = pl->q == n && sl > 0;
            pl->new_width = r->x[p] + A * hs + S;
            ed_origin(r, p, &ppx, &ppy);
            for (j = 0; j < pl->ng; j++) { pl->g[j].x = ppx + r->ux * pos[j] * hs; pl->g[j].y = ppy + r->uy * pos[j] * hs; pl->g[j].hs = hs; }
            if (pl->moved) {                                                       /* the unchanged suffix, shifted by the change of width */
                for (k = n - sl; k < n; k++) {
                    float ox, oy, adv;
                    edg *e = &pl->g[pl->ng];
                    if (r->t->ch[r->i0 + k].flags & MK_CH_SYNTHETIC) continue;
                    ed_glyph(ctx, pl, r->cp[k], e, &adv);
                    ed_origin(r, k, &ox, &oy);
                    e->x = ox + r->ux * delta; e->y = oy + r->uy * delta; e->hs = 1.0f;
                    pl->ng++;
                }
            }
        }
        fz_always(ctx) { free(pos); free(ex); }
        fz_catch(ctx) fz_rethrow(ctx);
        if (pl->overflow && !measure && !(o && (o->flags & MK_RUN_FORCE)))
            PFAIL(pl, "RUN_OVERFLOW", "The new text needs %.1f pt but only %.1f pt are free to the right. It would overlap the next text.", A * hs, B + pl->room);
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
    if (room) *room = pl.changed ? pl.room : ed_room(&er);
    if (font_tier) *font_tier = pl.tier;
    if (font_used && cap > 0) snprintf(font_used, (size_t)cap, "%s", pl.tier ? pl.used : strip_tag(er.fname));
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
static pdf_obj *ed_owner(fz_context *ctx, pdf_obj *holder, pdf_obj *res, int depth)
{
    pdf_obj *r = pdf_dict_get(ctx, holder, PDF_NAME(Resources)), *xo;
    int i, n;
    if (r == res) return pdf_keep_obj(ctx, holder);
    if (depth > 6) return NULL;
    xo = pdf_dict_get(ctx, r, PDF_NAME(XObject));
    n = pdf_dict_len(ctx, xo);
    for (i = 0; i < n; i++) {
        pdf_obj *x = pdf_dict_get_val(ctx, xo, i), *found;
        if (!pdf_name_eq(ctx, pdf_dict_get(ctx, x, PDF_NAME(Subtype)), PDF_NAME(Form))) continue;
        if ((found = ed_owner(ctx, x, res, depth + 1)) != NULL) return found;
    }
    return NULL;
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
        own = ed_owner(ctx, pageobj, a->res, 0);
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
            fz_show_glyph(ctx, txt, g->font, fz_make_matrix(r->size * r->ux * g->hs, r->size * r->uy * g->hs, r->size * r->vx, r->size * r->vy, g->x, g->y),
                          g->gid, g->cp, 0, 0, FZ_BIDI_LTR, FZ_LANG_UNSET);
            fz_fill_text(ctx, dev, txt, fz_identity, fz_device_rgb(ctx), rgb, alpha, fz_default_color_params);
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
                if (nu > 0) mk_font_finish_added(ctx, doc, pl->kept[f], gid, cp, nu);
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
    fz_always(ctx) { fz_drop_device(ctx, dev); fz_drop_text(ctx, txt); fz_drop_buffer(ctx, contents); pdf_drop_obj(ctx, resources); pdf_drop_obj(ctx, form); }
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
        mk_redact_text_only(ctx, s, r->page, &q, 1, &a->rem, pl->ng > 0 && !g_append ? ed_at_removed : NULL, a);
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
        mk_json_kstr(j, "original", r->fname);
        mk_json_kbool(j, "embedded", r->embedded);
        mk_json_kbool(j, "subset", r->subset);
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
            mk_json_kstr(j, "message", "The new text is squeezed to 90 % and still overlaps the text to its right.");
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
        return st != MK_OK ? st : mk_fail(s, MK_E_UNSUPPORTED, "EDIT_SPANS_RUNS", "The text crosses a line, a table cell or runs of different font, size or colour; select text inside one run.");
    }
    if ((st = ed_load(s, page, t, c0, &er)) != MK_OK) return st;
    if (cp_begin) *cp_begin = c0 - er.i0;
    if (cp_end) *cp_end = c1 - er.i0;
    st = out ? ed_fill(&er, out) : MK_OK;
    ed_free(&er);
    return st;
}
