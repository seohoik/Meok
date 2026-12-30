/* mk_test_annot.c: in-process tests of annotations and extras (suite "annot", WP-1.12, design 8.1 layer L1).
 * The document is built in memory (one page of 300 x 200 pt with Latin text in Helvetica, so no font file is needed); files go to a scratch
 * folder under %TEMP% and are removed again. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_priv.h"
#include "mk_text.h"

static size_t build_pdf(char *buf, size_t cap)
{
    static const char content[] = "BT /F1 14 Tf 20 150 Td (Hello World from Meok) Tj ET";
    size_t n = 0, off[6], xref;
    int i;
    n += (size_t)snprintf(buf + n, cap - n, "%%PDF-1.4\n");
    off[1] = n; n += (size_t)snprintf(buf + n, cap - n, "1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n");
    off[2] = n; n += (size_t)snprintf(buf + n, cap - n, "2 0 obj\n<< /Type /Pages /Count 1 /Kids [3 0 R] >>\nendobj\n");
    off[3] = n; n += (size_t)snprintf(buf + n, cap - n, "3 0 obj\n<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 200] /Contents 4 0 R /Resources << /Font << /F1 5 0 R >> >> >>\nendobj\n");
    off[4] = n; n += (size_t)snprintf(buf + n, cap - n, "4 0 obj\n<< /Length %d >>\nstream\n%s\nendstream\nendobj\n", (int)strlen(content), content);
    off[5] = n; n += (size_t)snprintf(buf + n, cap - n, "5 0 obj\n<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>\nendobj\n");
    xref = n;
    n += (size_t)snprintf(buf + n, cap - n, "xref\n0 6\n0000000000 65535 f \n");
    for (i = 1; i < 6; i++) n += (size_t)snprintf(buf + n, cap - n, "%010lu 00000 n \n", (unsigned long)off[i]);
    n += (size_t)snprintf(buf + n, cap - n, "trailer\n<< /Size 6 /Root 1 0 R >>\nstartxref\n%lu\n%%%%EOF\n", (unsigned long)xref);
    return n;
}

static mk_session *open_doc(mk_test *t)
{
    static char pdf[4096];
    mk_session *s = NULL;
    size_t n = build_pdf(pdf, sizeof pdf);
    MK_CHECK_INT(t, mk_open_memory(pdf, n, NULL, NULL, &s), MK_OK);
    return s;
}

static int count_in_list(mk_session *s, const char *type)
{
    mk_json_out j;
    char err[64];
    mk_jv *v;
    size_t i, k = 0;
    mk_json_init(&j);
    if (mk_annot_list(s, -1, &j) != MK_OK || !(v = mk_json_parse(mk_json_cstr(&j), strlen(mk_json_cstr(&j)), err, sizeof err))) { mk_json_free(&j); return -1; }
    for (i = 0; i < mk_jv_size(v); i++) {
        const mk_jv *ty = mk_jv_get(mk_jv_at(v, i), "type");
        if (!type || (ty && strcmp(mk_jv_str(ty), type) == 0)) k++;
    }
    mk_jv_free(v);
    mk_json_free(&j);
    return (int)k;
}

/* The quads of the hits of a needle on page 0, as the text index finds them. */
static int find_quads(mk_session *s, const char *needle, mk_quad *q, int max)
{
    mk_textpage *tp = NULL;
    mk_hit *hits = NULL;
    int n = 0, cap = 0, k = 0;
    if (mk_text_page(s, 0, MK_TEXT_DISPLAYED, &tp) != MK_OK) return 0;
    if (mk_text_find_in_page(tp, needle, 0, &hits, &n, &cap) == 0 && n > 0) { k = hits[0].n_quads < max ? hits[0].n_quads : max; memcpy(q, hits[0].quads, (size_t)k * sizeof *q); }
    mk_text_hits_free(hits, n);
    free(hits);
    mk_text_free(tp);
    return k;
}

static void scratch(char *path, size_t cap, const char *name)
{
    snprintf(path, cap, "%s\\meok-selftest-annot-%u-%u-%s", mk_os_temp_dir(), mk_os_pid(), (unsigned)mk_os_now_ms(), name);
}

/* ------------------------------------------------------------------ tests */

static void t_markup_undo(mk_test *t)
{
    mk_session *s = open_doc(t);
    mk_quad q[4];
    int n, id = 0, page = -1, fid = 0;
    char name[32];
    if (!s) return;
    n = find_quads(s, "World", q, 4);
    MK_CHECK_INT(t, n, 1);
    MK_CHECK_INT(t, mk_annot_add_markup(s, 0, MK_ANNOT_HIGHLIGHT, q, n, NULL, 0, "note \xed\x95\x9c\xea\xb8\x80", &id), MK_OK);   /* 한글 */
    MK_CHECK_INT(t, id > 0, 1);
    MK_CHECK_STR(t, mk_undo_title(s), "annot.add.markup");                                         /* one operation, one undo step */
    MK_CHECK_INT(t, count_in_list(s, "Highlight"), 1);
    MK_CHECK_INT(t, mk_annot_name(s, 0, id, name, sizeof name), MK_OK);
    MK_CHECK_INT(t, strncmp(name, "mk", 2) == 0 && strlen(name) == 18, 1);
    MK_CHECK_INT(t, mk_annot_find(s, name, &page, &fid), MK_OK);
    MK_CHECK_INT(t, page == 0 && fid == id, 1);
    MK_CHECK_INT(t, mk_undo(s), MK_OK);
    MK_CHECK_INT(t, count_in_list(s, NULL), 0);
    MK_CHECK_INT(t, mk_redo(s), MK_OK);
    MK_CHECK_INT(t, count_in_list(s, "Highlight"), 1);
    MK_CHECK_INT(t, mk_annot_delete(s, 0, id), MK_OK);
    MK_CHECK_INT(t, count_in_list(s, NULL), 0);
    MK_CHECK_STR(t, mk_undo_title(s), "annot.delete");
    MK_CHECK_INT(t, mk_annot_delete(s, 0, id), MK_E_ARG);                                          /* gone: a clear error, not a crash */
    MK_CHECK_INT(t, strncmp(mk_last_error(s), "ANNOT_NOT_FOUND", 15), 0);
    MK_CHECK_INT(t, mk_annot_add_markup(s, 5, MK_ANNOT_HIGHLIGHT, q, n, NULL, 0, NULL, &id), MK_E_ARG);   /* page out of range */
    mk_close(s);
}

static void t_note_set_delete(mk_test *t)
{
    mk_session *s = open_doc(t);
    mk_json_out j;
    int id = 0;
    char err[64];
    mk_jv *v;
    if (!s) return;
    MK_CHECK_INT(t, mk_annot_add_note(s, 0, 50, 60, "\xec\x95\x88\xeb\x85\x95", &id), MK_OK);              /* 안녕 */
    mk_json_init(&j);
    MK_CHECK_INT(t, mk_annot_list(s, 0, &j), MK_OK);
    v = mk_json_parse(mk_json_cstr(&j), strlen(mk_json_cstr(&j)), err, sizeof err);
    MK_CHECK(t, v != NULL);
    if (v) {
        const mk_jv *a = mk_jv_at(v, 0);
        MK_CHECK_STR(t, mk_jv_str(mk_jv_get(a, "type")), "Text");
        MK_CHECK_STR(t, mk_jv_str(mk_jv_get(a, "contents")), "\xec\x95\x88\xeb\x85\x95");
        MK_CHECK_INT(t, (int)mk_jv_num(mk_jv_at(mk_jv_get(a, "rect"), 0)), 50);
        MK_CHECK_INT(t, mk_jv_bool(mk_jv_get(a, "has_appearance")), 1);
        mk_jv_free(v);
    }
    mk_json_free(&j);
    MK_CHECK_INT(t, mk_annot_set(s, 0, id, "contents", "\xeb\xb3\x80\xea\xb2\xbd"), MK_OK);                /* 변경 */
    MK_CHECK_INT(t, mk_annot_set(s, 0, id, "color", "#ff0000"), MK_OK);
    MK_CHECK_INT(t, mk_annot_set(s, 0, id, "bogus", "x"), MK_E_ARG);
    MK_CHECK_INT(t, mk_annot_set(s, 0, id, "color", "1,2"), MK_E_ARG);
    {   /* the popup goes with the note (B11): nothing is left in /Annots */
        pdf_obj *pg = pdf_lookup_page_obj(s->ctx, s->pdf, 0);
        MK_CHECK_INT(t, pdf_array_len(s->ctx, pdf_dict_get(s->ctx, pg, PDF_NAME(Annots))), 2);
        MK_CHECK_INT(t, mk_annot_delete(s, 0, id), MK_OK);
        MK_CHECK_INT(t, pdf_array_len(s->ctx, pdf_dict_get(s->ctx, pg, PDF_NAME(Annots))), 0);
    }
    mk_close(s);
}

/* 1.0.1: changing an annotation must leave it to the page that owns it. Up to 1.0.0 every change gave away a reference that was not the caller's, so the annotation was freed twice
 * when the page was closed: a crash, or silent damage, depending on what the memory held. The page is kept open here and the references are counted, so the fault shows every time. */
/* 1.1: a comment written by another program, with the same words as rich text and in its window: a new text and a new name leave none of the old ones in the saved file, and undo brings them
 * all back. A line with its words as a caption has them in its picture. */
static void t_set_leaves_nothing(mk_test *t)
{
    static const char *const old[] = { "OLDWORDS", "OLDNAME", "OLDRICH", "OLDWINDOW" };
    fz_context *ctx;
    mk_session *s = open_doc(t);
    char path[700];
    unsigned char *b = NULL;
    size_t n = 0, i, k;
    mk_oserr e;
    mk_save_opts o;
    int id = 0, line = 0;
    pdf_obj *page, *an, *a, *pop, *ln, *l;
    if (!s) return;
    ctx = s->ctx;
    pdf_begin_operation(ctx, s->pdf, "test.setup");
    page = pdf_lookup_page_obj(ctx, s->pdf, 0);
    an = pdf_dict_put_array(ctx, page, PDF_NAME(Annots), 4);
    a = pdf_add_new_dict(ctx, s->pdf, 10);
    pop = pdf_add_new_dict(ctx, s->pdf, 8);
    ln = pdf_add_new_dict(ctx, s->pdf, 8);
    pdf_array_push(ctx, an, a); pdf_array_push(ctx, an, pop); pdf_array_push(ctx, an, ln);
    pdf_dict_put(ctx, a, PDF_NAME(Type), PDF_NAME(Annot));
    pdf_dict_put(ctx, a, PDF_NAME(Subtype), PDF_NAME(Text));
    pdf_dict_put_rect(ctx, a, PDF_NAME(Rect), fz_make_rect(200, 100, 220, 120));
    pdf_dict_put_text_string(ctx, a, PDF_NAME(Contents), "OLDWORDS");
    pdf_dict_put_text_string(ctx, a, PDF_NAME(T), "OLDNAME");
    pdf_dict_put_text_string(ctx, a, PDF_NAME(RC), "<body xmlns=\"http://www.w3.org/1999/xhtml\"><p>OLDRICH</p></body>");
    pdf_dict_put(ctx, a, PDF_NAME(Popup), pop);
    pdf_dict_put(ctx, pop, PDF_NAME(Type), PDF_NAME(Annot));
    pdf_dict_put(ctx, pop, PDF_NAME(Subtype), PDF_NAME(Popup));
    pdf_dict_put_rect(ctx, pop, PDF_NAME(Rect), fz_make_rect(220, 20, 290, 100));
    pdf_dict_put(ctx, pop, PDF_NAME(Parent), a);
    pdf_dict_put_text_string(ctx, pop, PDF_NAME(Contents), "OLDWINDOW");
    pdf_dict_put_text_string(ctx, pop, PDF_NAME(T), "OLDNAME");
    pdf_dict_put(ctx, ln, PDF_NAME(Type), PDF_NAME(Annot));
    pdf_dict_put(ctx, ln, PDF_NAME(Subtype), PDF_NAME(Line));
    pdf_dict_put_rect(ctx, ln, PDF_NAME(Rect), fz_make_rect(20, 40, 180, 80));
    l = pdf_dict_put_array(ctx, ln, PDF_NAME(L), 4);
    for (i = 0; i < 4; i++) pdf_array_push_int(ctx, l, i == 0 ? 30 : i == 2 ? 170 : 60);
    pdf_dict_put_bool(ctx, ln, PDF_NAME(Cap), 1);
    pdf_dict_put_text_string(ctx, ln, PDF_NAME(Contents), "OLDWORDS");
    id = pdf_to_num(ctx, a);
    line = pdf_to_num(ctx, ln);
    pdf_drop_obj(ctx, a); pdf_drop_obj(ctx, pop); pdf_drop_obj(ctx, ln);
    pdf_end_operation(ctx, s->pdf);
    s->generation++;

    MK_CHECK_INT(t, mk_annot_set(s, 0, line, "color", "1,0,0"), MK_OK);                       /* its picture, with the caption */
    MK_CHECK_INT(t, mk_annot_set(s, 0, id, "contents", "new words"), MK_OK);
    MK_CHECK_INT(t, mk_annot_set(s, 0, id, "author", "\xea\xb0\x95\xeb\x82\x98\xeb\x9e\x98"), MK_OK);
    MK_CHECK_INT(t, mk_annot_set(s, 0, line, "contents", "new words"), MK_OK);
    for (i = 0; i < 4; i++) MK_CHECK_INT(t, mk_undo(s), MK_OK);
    a = pdf_array_get(ctx, pdf_dict_get(ctx, pdf_lookup_page_obj(ctx, s->pdf, 0), PDF_NAME(Annots)), 0);
    MK_CHECK_STR(t, pdf_dict_get_text_string(ctx, a, PDF_NAME(Contents)), "OLDWORDS");
    MK_CHECK_STR(t, pdf_dict_get_text_string(ctx, a, PDF_NAME(T)), "OLDNAME");
    MK_CHECK(t, strstr(pdf_dict_get_text_string(ctx, a, PDF_NAME(RC)), "OLDRICH") != NULL);
    MK_CHECK_STR(t, pdf_dict_get_text_string(ctx, pdf_dict_get(ctx, a, PDF_NAME(Popup)), PDF_NAME(Contents)), "OLDWINDOW");
    for (i = 0; i < 4; i++) MK_CHECK_INT(t, mk_redo(s), MK_OK);
    scratch(path, sizeof path, "rc.pdf");
    mk_save_opts_init(&o);
    o.allow_overwrite = 1;
    MK_CHECK_INT(t, mk_save(s, path, &o, NULL, NULL), MK_OK);
    if (mk_os_read_all(path, 1 << 20, &b, &n, &e) == 0) {
        mk_session *r = NULL;
        MK_CHECK_INT(t, mk_open_memory(b, n, NULL, NULL, &r), MK_OK);
        if (r) {                                                                               /* the objects as they are in the file: strings may be packed in object streams */
            int num, len = pdf_xref_len(r->ctx, r->pdf);
            for (num = 1; num < len; num++) {
                pdf_obj *ob = pdf_load_object(r->ctx, r->pdf, num);
                size_t tl = 0;
                char *txt = pdf_sprint_obj(r->ctx, NULL, 0, &tl, ob, 1, 0);
                for (k = 0; k < sizeof old / sizeof *old; k++) if (strstr(txt, old[k])) MK_CHECK_STR(t, old[k], "gone");
                fz_free(r->ctx, txt);
                if (pdf_obj_num_is_stream(r->ctx, r->pdf, num)) {
                    fz_buffer *sb = pdf_load_stream_number(r->ctx, r->pdf, num);
                    MK_CHECK(t, !strstr(fz_string_from_buffer(r->ctx, sb), "OLDWORDS"));
                    fz_drop_buffer(r->ctx, sb);
                }
                pdf_drop_obj(r->ctx, ob);
            }
            mk_close(r);
        }
        free(b);
    } else MK_CHECK(t, 0);
    mk_os_delete(path);
    mk_close(s);
}

static void t_note_set_owner(mk_test *t)
{
    static const char *const kv[4][2] = { { "contents", "changed" }, { "author", "someone" }, { "color", "#ff0000" }, { "opacity", "0.5" } };
    mk_session *s = open_doc(t);
    fz_context *ctx;
    fz_page *pg = NULL;
    pdf_annot *an = NULL;
    pdf_obj *o = NULL;
    int id = 0, i, r0 = 0, r1;
    if (!s) return;
    ctx = s->ctx;
    MK_CHECK_INT(t, mk_annot_add_note(s, 0, 50, 60, "note", &id), MK_OK);
    fz_var(pg); fz_var(o);
    fz_try(ctx) {
        pg = fz_load_page(ctx, s->doc, 0);
        for (an = pdf_first_annot(ctx, pdf_page_from_fz_page(ctx, pg)); an && pdf_to_num(ctx, pdf_annot_obj(ctx, an)) != id; an = pdf_next_annot(ctx, an)) { }
        if (an) o = pdf_keep_obj(ctx, pdf_annot_obj(ctx, an));
    }
    fz_catch(ctx) o = NULL;
    MK_CHECK(t, o != NULL);
    for (i = 0; i < 4 && o; i++) {
        r0 = pdf_obj_refs(ctx, o);
        MK_CHECK_INT(t, mk_annot_set(s, 0, id, kv[i][0], kv[i][1]), MK_OK);
        r1 = pdf_obj_refs(ctx, o);
        MK_CHECK_INT(t, r1, r0);
        if (r1 != r0) return;                                     /* the page now holds a freed annotation: closing anything would be the crash itself */
    }
    pdf_drop_obj(ctx, o);
    fz_drop_page(ctx, pg);
    mk_close(s);
}

/* Fonts of the text box appearance: an embedded Type0 font whose descendant has a font file, also after undo and a second add (the stale cache trap).
 * Decision 0006: the font file is a subset from the moment the box is added (no save needed), tagged ABCDEF+. Returns the font file's length, 0 when
 * there is no embedded font, -1 when the font is not a tagged Type0. */
static long ap_font_len(mk_session *s, int annot_id)
{
    fz_context *ctx = s->ctx;
    long ok = 0;
    int i, n;
    fz_try(ctx) {
        pdf_obj *arr = pdf_dict_get(ctx, pdf_lookup_page_obj(ctx, s->pdf, 0), PDF_NAME(Annots));
        n = pdf_array_len(ctx, arr);
        for (i = 0; i < n; i++) {
            pdf_obj *a = pdf_array_get(ctx, arr, i);
            pdf_obj *fonts = pdf_dict_getp(ctx, a, "AP/N/Resources/Font");
            pdf_obj *f, *d, *desc;
            if (pdf_to_num(ctx, a) != annot_id || !fonts) continue;
            f = pdf_dict_get_val(ctx, fonts, 0);
            d = pdf_array_get(ctx, pdf_dict_get(ctx, f, PDF_NAME(DescendantFonts)), 0);
            desc = pdf_dict_get(ctx, d, PDF_NAME(FontDescriptor));
            if (pdf_name_eq(ctx, pdf_dict_get(ctx, f, PDF_NAME(Subtype)), PDF_NAME(Type0)) && pdf_is_stream(ctx, pdf_dict_get(ctx, desc, PDF_NAME(FontFile2)))) {
                const char *nm = pdf_to_name(ctx, pdf_dict_get(ctx, f, PDF_NAME(BaseFont)));
                fz_buffer *b = pdf_load_stream(ctx, pdf_dict_get(ctx, desc, PDF_NAME(FontFile2)));
                ok = nm[6] == '+' ? (long)b->len : -1;
                fz_drop_buffer(ctx, b);
            }
        }
    }
    fz_catch(ctx) ok = 0;
    return ok;
}

static void t_freetext_font(mk_test *t)
{
    mk_session *s = open_doc(t);
    mk_rect r = { 20, 20, 160, 60 };
    int id1 = 0, id2 = 0, id3 = 0;
    char path[1200];
    mk_save_opts so;
    mk_oserr e;
    unsigned char *data = NULL;
    size_t n = 0;
    if (!s) return;
    MK_CHECK_INT(t, mk_annot_add_freetext(s, 0, r, "\xed\x95\x9c\xea\xb8\x80 \xed\x85\x8d\xec\x8a\xa4\xed\x8a\xb8 \xeb\xb0\x95\xec\x8a\xa4 text", NULL, 0, NULL, &id1), MK_OK);   /* 한글 텍스트 박스 */
    MK_CHECK(t, ap_font_len(s, id1) > 1000 && ap_font_len(s, id1) < 400000);                          /* a subset at once (180 KB before the file packs it): the font is 13 MB */
    MK_CHECK_INT(t, s->needs_subset, 0);                                                              /* the save will not subset */
    MK_CHECK_INT(t, mk_undo(s), MK_OK);
    MK_CHECK_INT(t, count_in_list(s, NULL), 0);
    MK_CHECK_INT(t, mk_annot_add_freetext(s, 0, r, "\xeb\x91\x90 \xeb\xb2\x88\xec\xa7\xb8", NULL, 0, NULL, &id2), MK_OK);                  /* after the undo */
    MK_CHECK(t, ap_font_len(s, id2) > 1000 && ap_font_len(s, id2) < 400000);
    MK_CHECK_INT(t, mk_annot_set(s, 0, id2, "contents", "\xeb\xb3\x80\xea\xb2\xbd\xeb\x90\x9c \xeb\x82\xb4\xec\x9a\xa9"), MK_OK);           /* laid out again */
    MK_CHECK(t, ap_font_len(s, id2) > 1000 && ap_font_len(s, id2) < 400000);                           /* a new subset for the new glyphs */
    MK_CHECK_INT(t, mk_annot_add_freetext(s, 0, r, "x", "No Such Family 12345", 0, NULL, &id3), MK_OK);                                   /* unknown family: the default one */
    scratch(path, sizeof path, "ft.pdf");
    mk_save_opts_init(&so);
    MK_CHECK_INT(t, mk_save(s, path, &so, NULL, NULL), MK_OK);
    MK_CHECK_INT(t, ap_font_len(s, 0), 0);
    memset(&e, 0, sizeof e);
    MK_CHECK_INT(t, mk_os_read_all(path, 64u << 20, &data, &n, &e), 0);
    MK_CHECK(t, n > 1000 && n < 100000);                                                                   /* three boxes, each with its own subset: tens of KB, not 13 MB */
    free(data);
    mk_os_delete(path);
    mk_close(s);
}

/* Decision 0006, the guard of the whole-document subsetter (mk_subset_guard). A document is made from object bodies (the font files are dummies: the
 * guard reads the structure, never the font program). Fonts: object 5 (file 6) and object 7 (file 8). */
static size_t build_objs(char *buf, size_t cap, const char *const *body, int n)
{
    size_t len = 0, off[40], xref;
    int i;
    len += (size_t)snprintf(buf + len, cap - len, "%%PDF-1.5\n");
    for (i = 1; i <= n; i++) { off[i] = len; len += (size_t)snprintf(buf + len, cap - len, "%d 0 obj\n%s\nendobj\n", i, body[i]); }
    xref = len;
    len += (size_t)snprintf(buf + len, cap - len, "xref\n0 %d\n0000000000 65535 f \n", n + 1);
    for (i = 1; i <= n; i++) len += (size_t)snprintf(buf + len, cap - len, "%010lu 00000 n \n", (unsigned long)off[i]);
    len += (size_t)snprintf(buf + len, cap - len, "trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%lu\n%%%%EOF\n", n + 1, (unsigned long)xref);
    return len;
}

#define GFONT(ff) "<< /Type /Font /Subtype /Type0 /BaseFont /Dummy /Encoding /Identity-H /DescendantFonts [<< /Type /Font /Subtype /CIDFontType2 /BaseFont /Dummy " \
                  "/CIDSystemInfo << /Registry (Adobe) /Ordering (Identity) /Supplement 0 >> /FontDescriptor << /Type /FontDescriptor /FontName /Dummy /Flags 32 " \
                  "/FontBBox [0 0 1000 1000] /ItalicAngle 0 /Ascent 900 /Descent -200 /StemV 80 /FontFile2 " #ff " 0 R >> >>] >>"

/* variant: what is wrong with the document, expected reason ("" = the guard passes). */
static void guard_case(mk_test *t, const char *what, const char *page_res, const char *obj9, const char *obj10, const char *root_extra, const char *annots, const char *want)
{
    static char pdf[8192];
    char o1[300], o3[700];
    const char *body[16];
    mk_session *s = NULL;
    char reason[32];
    size_t n;
    snprintf(o1, sizeof o1, "<< /Type /Catalog /Pages 2 0 R %s >>", root_extra);
    snprintf(o3, sizeof o3, "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 100] /Contents 4 0 R /Resources << %s >> %s >>", page_res, annots);
    body[1] = o1; body[2] = "<< /Type /Pages /Count 1 /Kids [3 0 R] >>"; body[3] = o3;
    body[4] = "<< /Length 28 >>\nstream\nBT /F0 12 Tf <0001> Tj ET\nendstream";
    body[5] = GFONT(6); body[6] = "<< /Length 5 >>\nstream\ndummy\nendstream";
    body[7] = GFONT(8); body[8] = "<< /Length 5 >>\nstream\ndummy\nendstream";
    body[9] = obj9; body[10] = obj10;
    n = build_objs(pdf, sizeof pdf, body, 10);
    if (mk_open_memory(pdf, n, NULL, NULL, &s) != MK_OK) { mk_test_check(t, 0, __FILE__, __LINE__, what); return; }
    MK_CHECK_INT(t, mk_subset_guard(s->ctx, s->pdf, reason, sizeof reason), want[0] ? 1 : 0);
    if (strcmp(reason, want) != 0) { char m[120]; snprintf(m, sizeof m, "%s: reason '%s', want '%s'", what, reason, want); mk_test_check(t, 0, __FILE__, __LINE__, m); }
    mk_close(s);
}

static void t_subset_guard(mk_test *t)
{
    static const char *pat_ok = "<< /PatternType 1 /PaintType 1 /TilingType 1 /BBox [0 0 50 20] /XStep 50 /YStep 20 /Resources << /Font << /F0 %s 0 R >> >> /Length 28 >>\nstream\nBT /F0 12 Tf <0001> Tj ET\nendstream";
    char p5[400], p7[400];
    snprintf(p5, sizeof p5, pat_ok, "5");
    snprintf(p7, sizeof p7, pat_ok, "7");
    /* the font of the page is also the font of a tiling pattern: skip */
    guard_case(t, "pattern shares the page font", "/Font << /F0 5 0 R >> /Pattern << /P0 9 0 R >>", p5, "null", "", "", "pattern");
    /* the pattern has a font of its own, the page another: pass */
    guard_case(t, "pattern with its own font", "/Font << /F0 5 0 R >> /Pattern << /P0 9 0 R >>", p7, "null", "", "", "");
    /* nested: a Form XObject on the page has the pattern: skip */
    guard_case(t, "pattern inside a form", "/Font << /F0 5 0 R >> /XObject << /X0 10 0 R >>", "null",
               "<< /Type /XObject /Subtype /Form /BBox [0 0 10 10] /Resources << /Pattern << /P0 9 0 R >> >> /Length 0 >>\nstream\n\nendstream", "", "", "");
    guard_case(t, "pattern inside a form, shared font", "/Font << /F0 5 0 R >> /XObject << /X0 10 0 R >>", p5,
               "<< /Type /XObject /Subtype /Form /BBox [0 0 10 10] /Resources << /Pattern << /P0 9 0 R >> >> /Length 0 >>\nstream\n\nendstream", "", "", "pattern");
    /* a soft mask group with the page font */
    guard_case(t, "soft mask", "/Font << /F0 5 0 R >> /ExtGState << /G0 << /SMask << /Type /Mask /S /Luminosity /G 9 0 R >> >> >>",
               "<< /Type /XObject /Subtype /Form /BBox [0 0 10 10] /Group << /S /Transparency >> /Resources << /Font << /F0 5 0 R >> >> /Length 0 >>\nstream\n\nendstream", "null", "", "", "softmask");
    /* a Type 3 font whose glyph procedures use the page font */
    guard_case(t, "type 3", "/Font << /F0 5 0 R /T3 9 0 R >>",
               "<< /Type /Font /Subtype /Type3 /FontBBox [0 0 10 10] /FontMatrix [0.1 0 0 0.1 0 0] /CharProcs << >> /Encoding << /Type /Encoding /Differences [] >> /FirstChar 0 /LastChar 0 /Widths [1] /Resources << /Font << /F0 5 0 R >> >> >>",
               "null", "", "", "type3");
    /* the AcroForm /DR font is also the font of a field's appearance: skip; a /DR font that no appearance uses: pass */
    guard_case(t, "DR font used by a widget", "/Font << >>", "<< /Type /Annot /Subtype /Widget /FT /Tx /T (a) /Rect [10 10 90 30] /P 3 0 R /AP << /N 10 0 R >> >>",
               "<< /Type /XObject /Subtype /Form /BBox [0 0 80 20] /Resources << /Font << /F0 5 0 R >> >> /Length 0 >>\nstream\n\nendstream",
               "/AcroForm << /Fields [9 0 R] /DR << /Font << /F0 5 0 R >> >> >>", "/Annots [9 0 R]", "acroform-dr");
    guard_case(t, "DR font used by nothing", "/Font << /F0 5 0 R >>", "null", "null", "/AcroForm << /Fields [] /DR << /Font << /F1 7 0 R >> >> >>", "", "");
    /* a popup appearance is not analysed by MuPDF */
    guard_case(t, "popup appearance", "/Font << /F0 5 0 R >>", "<< /Type /Annot /Subtype /Popup /Rect [10 10 90 30] /AP << /N 10 0 R >> >>",
               "<< /Type /XObject /Subtype /Form /BBox [0 0 80 20] /Resources << /Font << /F0 5 0 R >> >> /Length 0 >>\nstream\n\nendstream", "", "/Annots [9 0 R]", "annotation");
    guard_case(t, "plain document", "/Font << /F0 5 0 R /F1 7 0 R >>", "null", "null", "", "", "");
}

/* B8: a font whose OS/2 fsType forbids embedding is refused, not silently replaced. No installed font does, so a copy of Arial with fsType = 2 (restricted
 * licence embedding) is made in a scratch folder and the loader is pointed at it for the length of the test. */
static void t_not_embeddable(mk_test *t)
{
    char sysd[600], userd[600], src[700], dir[1200], dst[1300];
    unsigned char *d = NULL;
    size_t n = 0, i;
    mk_oserr e;
    mk_session *s = open_doc(t);
    mk_rect r = { 20, 20, 160, 60 };
    int id = 0, patched = 0;
    if (!s) return;
    mk_os_font_dirs(sysd, sizeof sysd, userd, sizeof userd);
    snprintf(src, sizeof src, "%s\\arial.ttf", sysd);
    memset(&e, 0, sizeof e);
    if (mk_os_read_all(src, 64u << 20, &d, &n, &e) != 0) { MK_CHECK(t, 0 && "arial.ttf is not installed"); mk_close(s); return; }
    for (i = 0; i < (size_t)(((d[4] << 8) | d[5])); i++) {                    /* the table directory: 16 bytes per table from offset 12 */
        const unsigned char *tab = d + 12 + 16 * i;
        if (memcmp(tab, "OS/2", 4) == 0) {
            size_t off = ((size_t)tab[8] << 24) | ((size_t)tab[9] << 16) | ((size_t)tab[10] << 8) | tab[11];
            d[off + 8] = 0; d[off + 9] = 2;                                       /* fsType = restricted licence embedding */
            patched = 1;
        }
    }
    MK_CHECK_INT(t, patched, 1);
    scratch(dir, sizeof dir, "fonts");
    mk_os_make_dirs(dir, NULL);
    snprintf(dst, sizeof dst, "%s\\arial.ttf", dir);
    MK_CHECK_INT(t, mk_os_write_file(dst, d, n, &e), 0);
    free(d);
    mk_fonts_test_dirs(dir, dir);
    MK_CHECK_INT(t, mk_annot_add_freetext(s, 0, r, "Hello", "Arial", 0, NULL, &id), MK_E_UNSUPPORTED);
    MK_CHECK_INT(t, strncmp(mk_last_error(s), "FONT_NOT_EMBEDDABLE", 19), 0);
    MK_CHECK_INT(t, mk_can_undo(s), 0);                                                        /* nothing was changed */
    mk_fonts_test_dirs(NULL, NULL);
    mk_os_delete(dst);
    mk_os_rmdir(dir);
    MK_CHECK_INT(t, mk_annot_add_freetext(s, 0, r, "Hello", "Arial", 0, NULL, &id), MK_OK);      /* the real Arial may be embedded */
    mk_close(s);
}

static void t_export_csv(mk_test *t)
{
    mk_session *s = open_doc(t);
    mk_quad q[2];
    int n, id = 0;
    char path[1200];
    unsigned char *data = NULL;
    size_t len = 0;
    mk_oserr e;
    if (!s) return;
    n = find_quads(s, "World from", q, 2);
    MK_CHECK_INT(t, n, 1);
    MK_CHECK_INT(t, mk_annot_add_markup(s, 0, MK_ANNOT_HIGHLIGHT, q, n, NULL, 0, "=SUM(1)", &id), MK_OK);
    scratch(path, sizeof path, "c.csv");
    MK_CHECK_INT(t, mk_annot_export(s, path, MK_EXPORT_CSV), MK_OK);
    memset(&e, 0, sizeof e);
    MK_CHECK_INT(t, mk_os_read_all(path, 1 << 20, &data, &len, &e), 0);
    if (data) {
        const char *d = (const char *)data;
        MK_CHECK(t, len > 3 && memcmp(d, "\xEF\xBB\xBF", 3) == 0);
        MK_CHECK(t, strstr(d, "\"Highlight\"") != NULL);
        MK_CHECK(t, strstr(d, "\"World from\"") != NULL);                  /* the highlighted text, from the text index */
        MK_CHECK(t, strstr(d, "\"'=SUM(1)\"") != NULL);                    /* a formula is not left to the spreadsheet */
        free(data);
    }
    {   /* WP-4.8 (R20): the export is written to a temp file and replaced, so a program that has the old export open still reads it whole */
        unsigned char *old = NULL;
        size_t oldn = 0, got;
        void *viewer;
        char buf[4096];
        MK_CHECK_INT(t, mk_os_read_all(path, 1 << 20, &old, &oldn, &e), 0);
        viewer = mk_os_test_open_open(path);
        MK_CHECK(t, viewer != NULL && old != NULL && oldn < sizeof buf);
        MK_CHECK_INT(t, mk_annot_delete(s, 0, id), MK_OK);                  /* the second export has no row: it is shorter than the first, so a write in place would cut what the viewer reads */
        MK_CHECK_INT(t, mk_annot_export(s, path, MK_EXPORT_CSV), MK_OK);
        got = old && oldn < sizeof buf ? mk_os_test_read_at(viewer, 0, buf, oldn) : 0;
        MK_CHECK(t, old != NULL && got == oldn && memcmp(buf, old, oldn) == 0);
        mk_os_test_lock_close(viewer);
        free(old);
    }
    mk_os_delete(path);
    MK_CHECK_INT(t, mk_annot_export(s, path, 99), MK_E_ARG);
    mk_close(s);
}

static void t_extras(mk_test *t)
{
    mk_session *s = open_doc(t);
    mk_save_opts o;
    mk_quad q[2];
    int n, id = 0;
    char buf[64];
    if (!s) return;
    mk_save_opts_init(&o);
    MK_CHECK_INT(t, mk_encrypt_options(s, &o, "", "", MK_PERM_ALL), MK_E_ARG);                         /* nothing to protect */
    MK_CHECK_INT(t, mk_encrypt_options(s, &o, "p\xc3\xa4ss", "", MK_PERM_ALL), MK_E_ARG);               /* not ASCII */
    MK_CHECK_INT(t, strncmp(mk_last_error(s), "PASSWORD_CHARACTERS", 19), 0);
    MK_CHECK_INT(t, mk_encrypt_options(s, &o, "user1", "", MK_PERM_PRINT), MK_OK);
    MK_CHECK_STR(t, o.owner_pw, "user1");                                                              /* an empty owner password would open the file as owner */
    MK_CHECK_INT(t, o.encrypt, MK_ENC_AES256);
    MK_CHECK_INT(t, (o.permissions & MK_PERM_PRINT) != 0 && (o.permissions & MK_PERM_COPY) == 0, 1);
    MK_CHECK_INT(t, mk_encrypt_options(s, &o, "", "own", 0), MK_OK);                                    /* no permission at all must not read as 0 = all */
    MK_CHECK_INT(t, o.permissions != 0 && (o.permissions & MK_PERM_PRINT) == 0, 1);
    MK_CHECK_INT(t, mk_decrypt_options(s, &o), MK_OK);
    MK_CHECK_INT(t, o.encrypt, MK_ENC_NONE);

    n = find_quads(s, "Hello", q, 2);
    MK_CHECK_INT(t, mk_annot_add_markup(s, 0, MK_ANNOT_UNDERLINE, q, n, NULL, 0, NULL, &id), MK_OK);
    MK_CHECK_INT(t, mk_annot_add_rect(s, 0, (mk_rect){ 10, 10, 60, 40 }, NULL, 0, &id), MK_OK);
    MK_CHECK_INT(t, count_in_list(s, NULL), 2);
    MK_CHECK_INT(t, mk_flatten(s, 1, 1), MK_OK);
    MK_CHECK_INT(t, count_in_list(s, NULL), 0);
    MK_CHECK_STR(t, mk_undo_title(s), "flatten");
    MK_CHECK_INT(t, mk_undo(s), MK_OK);
    MK_CHECK_INT(t, count_in_list(s, NULL), 2);                                                         /* flatten is one undo step */
    MK_CHECK_INT(t, mk_compress_images(s, MK_COMPRESS_SCREEN), MK_OK);                                   /* no image: nothing to rewrite, still fine */
    MK_CHECK_INT(t, mk_compress_images(s, 7), MK_E_ARG);
    MK_CHECK_INT(t, mk_set_metadata(s, "Title", "\xea\xb3\x84\xec\x95\xbd\xec\x84\x9c"), MK_OK);           /* 계약서 */
    buf[0] = '\0';
    fz_lookup_metadata(s->ctx, s->doc, "info:Title", buf, sizeof buf);
    MK_CHECK_STR(t, buf, "\xea\xb3\x84\xec\x95\xbd\xec\x84\x9c");
    MK_CHECK_INT(t, mk_set_metadata(s, "Colour", "x"), MK_E_ARG);
    mk_close(s);
}

const mk_test_case mk_tests_annot[] = {
    { "annot.markup.undo_names", t_markup_undo },
    { "annot.note.set_delete", t_note_set_delete },
    { "annot.note.set_owner", t_note_set_owner },
    { "annot.note.old_words", t_set_leaves_nothing },
    { "annot.freetext.font_embedded", t_freetext_font },
    { "annot.freetext.not_embeddable", t_not_embeddable },
    { "annot.subset.guard", t_subset_guard },
    { "annot.export.csv", t_export_csv },
    { "annot.extras.options", t_extras },
    { NULL, NULL }
};
