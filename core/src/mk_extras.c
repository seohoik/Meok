/* mk_extras.c: the office extras of design 5.12 (WP-1.12): flatten, image compression, encryption options, properties.
 *
 *  flatten   pdf_bake_document: annotations and form fields become page content. Links stay (they are navigation, not marks). MuPDF's
 *            function swallows its own errors after abandoning its operation, so the result is checked: no annotation may remain.
 *  compress  pdf_rewrite_images with the two presets of 5.12 (screen: images above 150 dpi to 150 dpi, print: above 300 to 300, only
 *            when the result is smaller), and a request for whole-document font subsetting at the next save (mk_request_doc_subset: runs only if
 *            the guard of mk_subset.c passes, decision 0006). Object streams and garbage collection are
 *            part of every save already (4.6). The file is only written by mk_save.
 *  encrypt   fills mk_save_opts for AES-256 (R6): user and owner password, permission flags. Passwords are printable ASCII (5.12: viewers
 *            differ in how they prepare other characters). An empty owner password would let anybody open the file as its owner (an
 *            empty string authenticates as the owner when it is the owner password), so an omitted owner password becomes the user password.
 *  decrypt   mk_save_opts with no encryption; mk_save already refuses a restricted file unless the session holds the owner password.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_priv.h"

/* The MK_PERM_* values of core.h are the bits of the PDF specification, which MuPDF names PDF_PERM_*. */
_Static_assert(MK_PERM_PRINT == PDF_PERM_PRINT && MK_PERM_MODIFY == PDF_PERM_MODIFY && MK_PERM_COPY == PDF_PERM_COPY &&
               MK_PERM_ANNOTATE == PDF_PERM_ANNOTATE && MK_PERM_FORM == PDF_PERM_FORM && MK_PERM_ACCESSIBILITY == PDF_PERM_ACCESSIBILITY &&
               MK_PERM_ASSEMBLE == PDF_PERM_ASSEMBLE && MK_PERM_PRINT_HQ == PDF_PERM_PRINT_HQ, "permission bits");

/* ---------------------------------------------------------------- flatten */

static void op_flatten(fz_context *ctx, mk_session *s, void *p)
{
    const int *w = (const int *)p;
    int i, n = pdf_count_pages(ctx, s->pdf);
    mk_before_bake(ctx, s->pdf, w[0], w[1]);
    pdf_bake_document(ctx, s->pdf, w[0], w[1]);
    for (i = 0; i < n; i++) {                                           /* the check: nothing that should be gone is left */
        pdf_obj *arr = pdf_dict_get(ctx, pdf_lookup_page_obj(ctx, s->pdf, i), PDF_NAME(Annots));
        int k, m = pdf_array_len(ctx, arr);
        for (k = 0; k < m; k++) {
            pdf_obj *st = pdf_dict_get(ctx, pdf_array_get(ctx, arr, k), PDF_NAME(Subtype));
            int widget = pdf_name_eq(ctx, st, PDF_NAME(Widget)), link = pdf_name_eq(ctx, st, PDF_NAME(Link));
            if (!link && ((widget && w[1]) || (!widget && w[0]))) fz_throw(ctx, FZ_ERROR_ARGUMENT, "page %d still has a %s", i + 1, pdf_to_name(ctx, st));
        }
    }
    mk_mark_all_changed(s);
}

mk_status mk_flatten(mk_session *s, int annots, int widgets)
{
    int w[2];
    if (!s) return MK_E_ARG;
    w[0] = annots != 0; w[1] = widgets != 0;
    return mk_run_op(s, "flatten", op_flatten, w);
}

/* ---------------------------------------------------------------- compress */

/* Could a page hold an image? A page with XObjects (pictures or forms that may hold pictures) or with annotations may; a page of text only
 * does not, and then the page streams are not rewritten for nothing. (Loading every object to look for /Subtype /Image would also
 * trigger a repair of a damaged file, and fails on objects an undo has removed.) */
static int may_have_images(mk_session *s)
{
    fz_context *ctx = s->ctx;
    int i, n = 0, yes = 0;
    fz_try(ctx) {
        n = pdf_count_pages(ctx, s->pdf);
        for (i = 0; i < n && !yes; i++) {
            pdf_obj *pg = pdf_lookup_page_obj(ctx, s->pdf, i);
            pdf_obj *xo = pdf_dict_get(ctx, pdf_dict_get_inheritable(ctx, pg, PDF_NAME(Resources)), PDF_NAME(XObject));
            yes = pdf_dict_len(ctx, xo) > 0 || pdf_array_len(ctx, pdf_dict_get(ctx, pg, PDF_NAME(Annots))) > 0;
        }
    }
    fz_catch(ctx) yes = 1;
    return yes;
}

/* MuPDF 1.28.7 defect (a candidate for appendix B): pdf_rewrite_images recompresses a JPEG picture as JPEG, and MuPDF's JPEG writer converts a pixmap in
 * any non-device colour space (an ICC grey, for one) to DeviceRGB, but the rewriter labels the new picture with the OLD colour space. An ICC grey scan
 * then holds 3-component data under a 1-component label and renders as garbage, and nothing in the save validation notices. Before the rewrite, every
 * JPEG picture tagged ICCBased is relabelled with the device space of its component count, so that data and label agree (the profile is dropped,
 * as PDF optimisers do). Lossless pictures are not affected: their writer does not convert. */
static void devicise_icc_jpegs(fz_context *ctx, mk_reswalk *w, pdf_obj *res)
{
    pdf_obj *xo = pdf_dict_get(ctx, res, PDF_NAME(XObject));
    int i, n = pdf_dict_len(ctx, xo);
    for (i = 0; i < n; i++) {
        pdf_obj *x = pdf_dict_get_val(ctx, xo, i), *st = pdf_dict_get(ctx, x, PDF_NAME(Subtype));
        if (pdf_name_eq(ctx, st, PDF_NAME(Image))) {
            pdf_obj *f = pdf_dict_get(ctx, x, PDF_NAME(Filter)), *cs = pdf_dict_get(ctx, x, PDF_NAME(ColorSpace));
            if (pdf_is_array(ctx, f)) f = pdf_array_get(ctx, f, pdf_array_len(ctx, f) - 1);                 /* the last filter is the one that decodes the picture */
            if (pdf_name_eq(ctx, f, PDF_NAME(DCTDecode)) && pdf_is_array(ctx, cs) && pdf_name_eq(ctx, pdf_array_get(ctx, cs, 0), PDF_NAME(ICCBased))) {
                int nc = pdf_dict_get_int(ctx, pdf_array_get(ctx, cs, 1), PDF_NAME(N));
                pdf_dict_put(ctx, x, PDF_NAME(ColorSpace), nc == 1 ? PDF_NAME(DeviceGray) : nc == 4 ? PDF_NAME(DeviceCMYK) : PDF_NAME(DeviceRGB));
            }
        } else if (pdf_name_eq(ctx, st, PDF_NAME(Form)))
            mk_reswalk_push(ctx, w, x, pdf_dict_get(ctx, x, PDF_NAME(Resources)), 0);
    }
}

static void op_compress(fz_context *ctx, mk_session *s, void *p)
{
    int preset = *(int *)p, dpi = preset == MK_COMPRESS_PRINT ? 300 : 150;
    char quality[8];
    int i;
    mk_reswalk w;
    pdf_image_rewriter_options o;
    memset(&o, 0, sizeof o);
    snprintf(quality, sizeof quality, "%d", preset == MK_COMPRESS_PRINT ? 80 : 60);
    o.color_lossless_image_subsample_method = o.color_lossy_image_subsample_method = FZ_SUBSAMPLE_BICUBIC;     /* the average method only halves */
    o.gray_lossless_image_subsample_method = o.gray_lossy_image_subsample_method = FZ_SUBSAMPLE_BICUBIC;
    o.color_lossless_image_subsample_threshold = o.color_lossy_image_subsample_threshold = dpi;
    o.gray_lossless_image_subsample_threshold = o.gray_lossy_image_subsample_threshold = dpi;
    o.color_lossless_image_subsample_to = o.color_lossy_image_subsample_to = dpi;
    o.gray_lossless_image_subsample_to = o.gray_lossy_image_subsample_to = dpi;
    o.color_lossless_image_recompress_method = o.gray_lossless_image_recompress_method = FZ_RECOMPRESS_LOSSLESS;
    o.color_lossy_image_recompress_method = o.gray_lossy_image_recompress_method = FZ_RECOMPRESS_JPEG;
    o.color_lossy_image_recompress_quality = o.gray_lossy_image_recompress_quality = quality;
    o.recompress_when = FZ_RECOMPRESS_WHEN_SMALLER;
    memset(&w, 0, sizeof w);
    fz_try(ctx) {
        for (i = 0; i < pdf_count_pages(ctx, s->pdf); i++) {
            pdf_obj *pg = pdf_lookup_page_obj(ctx, s->pdf, i), *an = pdf_dict_get(ctx, pg, PDF_NAME(Annots)), *res;
            int k;
            mk_reswalk_push(ctx, &w, pg, pdf_dict_get_inheritable(ctx, pg, PDF_NAME(Resources)), 0);
            for (k = 0; k < pdf_array_len(ctx, an); k++) { pdf_obj *a = pdf_array_get(ctx, an, k); mk_reswalk_push(ctx, &w, a, pdf_dict_getp(ctx, a, "AP/N/Resources"), 0); }
            while ((res = mk_reswalk_next(ctx, &w, NULL, NULL)) != NULL) devicise_icc_jpegs(ctx, &w, res);
        }
    }
    fz_always(ctx) mk_reswalk_drop(ctx, &w);
    fz_catch(ctx) fz_rethrow(ctx);
    pdf_rewrite_images(ctx, s->pdf, &o);
    mk_mark_all_changed(s);
}

mk_status mk_compress_images(mk_session *s, int preset)
{
    mk_status st = MK_OK;
    if (!s || (preset != MK_COMPRESS_SCREEN && preset != MK_COMPRESS_PRINT)) return MK_E_ARG;
    if ((st = mk_perm_check(s, "compress.images")) != MK_OK) return st;      /* WP-2.9: also when there is no picture to rewrite, and before the font request below */
    mk_request_doc_subset(s);                         /* a full font embedded by another program is cut down at save, if the guard passes (decision 0006) */
    if (may_have_images(s)) st = mk_run_op(s, "compress.images", op_compress, &preset);      /* no image: the page streams are not rewritten for nothing */
    return st;
}

/* ---------------------------------------------------------------- encrypt, decrypt */

static int ascii_ok(const char *p)
{
    for (; *p; p++) if ((unsigned char)*p < 0x20 || (unsigned char)*p > 0x7E) return 0;
    return 1;
}

mk_status mk_encrypt_options(mk_session *s, mk_save_opts *o, const char *user_pw, const char *owner_pw, int permissions)
{
    if (!s || !o) return MK_E_ARG;
    user_pw = user_pw ? user_pw : "";
    owner_pw = owner_pw ? owner_pw : "";
    if (!user_pw[0] && !owner_pw[0]) return mk_fail(s, MK_E_ARG, "USAGE", "give a user password, an owner password or both");
    if (strlen(user_pw) > 127 || strlen(owner_pw) > 127) return mk_fail(s, MK_E_ARG, "USAGE", "a password is at most 127 characters");
    if (!ascii_ok(user_pw) || !ascii_ok(owner_pw))
        return mk_fail(s, MK_E_ARG, "PASSWORD_CHARACTERS", "Passwords may use printable ASCII only (letters, digits and symbols without accents or Hangul): viewers treat other characters differently.");
    o->encrypt = MK_ENC_AES256;
    snprintf(o->user_pw, sizeof o->user_pw, "%s", user_pw);
    snprintf(o->owner_pw, sizeof o->owner_pw, "%s", owner_pw[0] ? owner_pw : user_pw);
    o->permissions = permissions | (int)0xFFFFF0C0;       /* the reserved bits of /P: also keeps "no permission at all" from reading as 0 = all */
    return MK_OK;
}

mk_status mk_decrypt_options(mk_session *s, mk_save_opts *o)
{
    if (!s || !o) return MK_E_ARG;
    o->encrypt = MK_ENC_NONE;
    return MK_OK;
}

/* ---------------------------------------------------------------- properties */

static void op_meta(fz_context *ctx, mk_session *s, void *p)
{
    const char **kv = (const char **)p, *key = kv[0] + 5;                  /* after "info:" */
    char old[1024] = "";
    if (fz_lookup_metadata(ctx, s->doc, kv[0], old, sizeof old) < 0 || !old[0]) mk_xmp_get(ctx, s->pdf, key, old, sizeof old);
    fz_set_metadata(ctx, s->doc, kv[0], kv[1]);
    mk_xmp_set(ctx, s->pdf, key, old, kv[1]);                              /* 1.0.3: the file states it a second time */
}

mk_status mk_set_metadata(mk_session *s, const char *key, const char *value)
{
    static const char *const names[] = { "Title", "Author", "Subject", "Keywords", "Creator", "Producer" };
    char full[48];
    const char *kv[2];
    size_t i;
    if (!s || !key || !value) return MK_E_ARG;
    snprintf(full, sizeof full, "%s", key);
    for (i = 0; i < sizeof names / sizeof *names; i++) if (strcmp(key, names[i]) == 0) snprintf(full, sizeof full, "info:%s", key);
    if (strncmp(full, "info:", 5) != 0) return mk_fail(s, MK_E_ARG, "USAGE", "unknown property '%s' (Title, Author, Subject, Keywords)", key);
    kv[0] = full; kv[1] = value;
    return mk_run_op(s, "properties.set", op_meta, kv);
}
