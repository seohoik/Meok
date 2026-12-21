/* mk_test_sanitize.c: in-process tests of the sanitise step (suite "sanitize", WP-1.7, design 5.5 and 5.3.5, layer L1).
 * A small document is built in memory with every kind of non-page data (Info, XMP, annotations with authors and a popup, a link, a bookmark tree with a
 * child, an attachment, JavaScript, thumbnail, structure tree, private data). The corpus-based T-SAN tests, with the three text oracles, are in
 * tests/suites/t_san.py. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_redact.h"
#include "mk_text.h"

static const char *const k_obj[] = {
    /* 1 */ "<< /Type /Catalog /Pages 2 0 R /Metadata 12 0 R /Outlines 13 0 R /OpenAction << /S /JavaScript /JS (app.alert(1)) >> /StructTreeRoot 10 0 R /MarkInfo << /Marked true >> "
            "/PieceInfo << /X 1 >> /Names << /JavaScript << /Names [(a) << /S /JavaScript /JS (x) >>] >> /EmbeddedFiles << /Names [(f.txt) 14 0 R] >> >> >>",
    /* 2 */ "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
    /* 3 */ "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 200] /Resources << /Font << /F1 5 0 R >> >> /Contents 4 0 R /Annots [6 0 R 7 0 R 8 0 R 15 0 R] /Thumb 9 0 R /PieceInfo << /X 1 >> /StructParents 0 >>",
    /* 4 */ NULL,
    /* 5 */ "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>",
    /* 6 */ "<< /Type /Annot /Subtype /Text /Rect [10 10 30 30] /Contents (Call 010-1234-5678 now) /T (Hong) /Popup 15 0 R /RC (<p>010-1234-5678</p>) >>",
    /* 7 */ "<< /Type /Annot /Subtype /Link /Rect [50 50 90 70] /A << /S /URI /URI (https://example.invalid/?rrn=900101-1234568) >> >>",
    /* 8 */ "<< /Type /Annot /Subtype /Text /Rect [100 10 120 30] /Contents (elsewhere) /T (Kim) >>",
    /* 9 */ NULL,
    /* 10 */ "<< /Type /StructTreeRoot >>",
    /* 11 */ "<< /Author (Hong Gildong) /Subject (rrn 900101-1234568) /Title (Doc) /Producer (Test) >>",
    /* 12 */ NULL,
    /* 13 */ "<< /Type /Outlines /First 16 0 R /Last 18 0 R /Count 4 >>",
    /* 14 */ "<< /Type /Filespec /F (f.txt) /UF (f.txt) /EF << /F 20 0 R >> >>",
    /* 15 */ "<< /Type /Annot /Subtype /Popup /Rect [0 0 50 50] /Parent 6 0 R >>",
    /* 16 */ "<< /Title (Chapter) /Parent 13 0 R /Next 17 0 R >>",
    /* 17 */ "<< /Title (Hong Gildong contract) /Parent 13 0 R /Prev 16 0 R /Next 18 0 R /First 19 0 R /Last 19 0 R /Count 1 >>",
    /* 18 */ "<< /Title (Closing) /Parent 13 0 R /Prev 17 0 R >>",
    /* 19 */ "<< /Title (Sub) /Parent 17 0 R >>",
    /* 20 */ NULL,
};
#define NOBJ 20

static mk_session *open_doc(mk_test *t)
{
    static char pdf[8192];
    size_t len = 0, off[NOBJ], xref;
    char stream[NOBJ][160];
    int i;
    mk_session *s = NULL;
    snprintf(stream[3], sizeof stream[3], "<< /Length 52 >>\nstream\nBT /F1 12 Tf 20 150 Td (Tel 010-1234-5678 end) Tj ET\nendstream");
    snprintf(stream[8], sizeof stream[8], "<< /Length 3 >>\nstream\nabc\nendstream");
    snprintf(stream[11], sizeof stream[11], "<< /Type /Metadata /Subtype /XML /Length 11 >>\nstream\n<x>Hong</x>\nendstream");
    snprintf(stream[19], sizeof stream[19], "<< /Length 3 >>\nstream\nxyz\nendstream");
    len += (size_t)snprintf(pdf + len, sizeof pdf - len, "%%PDF-1.7\n");
    for (i = 0; i < NOBJ; i++) {
        off[i] = len;
        len += (size_t)snprintf(pdf + len, sizeof pdf - len, "%d 0 obj\n%s\nendobj\n", i + 1, k_obj[i] ? k_obj[i] : stream[i]);
    }
    xref = len;
    len += (size_t)snprintf(pdf + len, sizeof pdf - len, "xref\n0 %d\n0000000000 65535 f \n", NOBJ + 1);
    for (i = 0; i < NOBJ; i++) len += (size_t)snprintf(pdf + len, sizeof pdf - len, "%010lu 00000 n \n", (unsigned long)off[i]);
    len += (size_t)snprintf(pdf + len, sizeof pdf - len, "trailer\n<< /Size %d /Root 1 0 R /Info 11 0 R >>\nstartxref\n%lu\n%%%%EOF\n", NOBJ + 1, (unsigned long)xref);
    MK_CHECK_INT(t, mk_open_memory(pdf, len, NULL, NULL, &s), MK_OK);
    return s;
}

static int count_find(mk_session *s, const char *needle)
{
    mk_hit h[32];
    int n = 0;
    mk_status st;
    memset(h, 0, sizeof h);
    st = mk_text_find(s, needle, 0, 0, h, 32, &n, NULL);
    mk_text_hits_free(h, n);
    return st == MK_OK ? n : -1;
}

static pdf_obj *root(mk_session *s) { return pdf_dict_get(s->ctx, pdf_trailer(s->ctx, s->pdf), PDF_NAME(Root)); }
static pdf_obj *info(mk_session *s) { return pdf_dict_get(s->ctx, pdf_trailer(s->ctx, s->pdf), PDF_NAME(Info)); }
static pdf_obj *annots(mk_session *s) { return pdf_dict_get(s->ctx, pdf_lookup_page_obj(s->ctx, s->pdf, 0), PDF_NAME(Annots)); }
static int has(mk_session *s, pdf_obj *o, const char *k) { return o && pdf_dict_gets(s->ctx, o, k) != NULL; }
static int nannots(mk_session *s, const char *sub)
{
    pdf_obj *a = annots(s);
    int i, c = 0, n = pdf_array_len(s->ctx, a);
    for (i = 0; i < n; i++) if (!sub || !strcmp(pdf_dict_get_name(s->ctx, pdf_array_get(s->ctx, a, i), PDF_NAME(Subtype)), sub)) c++;
    return c;
}

static mk_jv *report(mk_test *t, mk_json_out *j)
{
    mk_jv *v = mk_json_parse(mk_json_cstr(j), strlen(mk_json_cstr(j)), NULL, 0);
    MK_CHECK(t, v != NULL);
    return v;
}

/* The status of one item of the report. */
static const char *status(const mk_jv *rep, const char *id)
{
    const mk_jv *items = mk_jv_get(rep, "items");
    size_t i;
    for (i = 0; items && i < mk_jv_size(items); i++) {
        const mk_jv *e = mk_jv_at(items, i);
        if (!strcmp(mk_jv_str(mk_jv_get(e, "id")), id)) return mk_jv_str(mk_jv_get(e, "status"));
    }
    return "(missing)";
}

static void t_profiles(mk_test *t)
{
    mk_sanitize_opts o;
    mk_sanitize_opts_init(&o, MK_SAN_SHARE);
    MK_CHECK(t, o.info == MK_SAN_INFO_SHARE && o.xmp && o.annot_authors && o.attachments && o.javascript && o.cleanup);
    MK_CHECK(t, o.comments == MK_SAN_COMMENTS_KEEP && o.bookmarks == MK_SAN_BM_KEEP && o.forms == MK_SAN_FORMS_KEEP);
    mk_sanitize_opts_init(&o, MK_SAN_FULL);
    MK_CHECK(t, o.info == MK_SAN_INFO_ALL && o.comments == MK_SAN_COMMENTS_REMOVE && o.bookmarks == MK_SAN_BM_ALL && o.forms == MK_SAN_FORMS_FLATTEN && o.cleanup);
    mk_sanitize_opts_init(&o, MK_SAN_HITS);
    MK_CHECK(t, !o.info && !o.xmp && !o.annot_authors && !o.attachments && !o.javascript && !o.cleanup && !o.comments && !o.bookmarks && !o.forms);
}

static void t_share(mk_test *t)
{
    mk_session *s = open_doc(t);
    mk_sanitize_opts o;
    mk_json_out j;
    mk_jv *rep;
    pdf_obj *a;
    if (!s) return;
    mk_json_init(&j);
    mk_sanitize_opts_init(&o, MK_SAN_SHARE);
    MK_CHECK_INT(t, mk_sanitize(s, &o, &j), MK_OK);
    rep = report(t, &j);
    MK_CHECK(t, !has(s, info(s), "Author") && !has(s, info(s), "Subject") && has(s, info(s), "Title") && has(s, info(s), "Producer"));
    MK_CHECK(t, !has(s, root(s), "Metadata") && !has(s, root(s), "OpenAction") && !has(s, root(s), "StructTreeRoot") && !has(s, root(s), "MarkInfo") && !has(s, root(s), "PieceInfo"));
    MK_CHECK(t, !has(s, pdf_dict_get(s->ctx, root(s), PDF_NAME(Names)), "JavaScript") && !has(s, pdf_dict_get(s->ctx, root(s), PDF_NAME(Names)), "EmbeddedFiles"));
    MK_CHECK(t, !has(s, pdf_lookup_page_obj(s->ctx, s->pdf, 0), "Thumb") && !has(s, pdf_lookup_page_obj(s->ctx, s->pdf, 0), "PieceInfo"));
    a = annots(s);
    MK_CHECK_INT(t, pdf_array_len(s->ctx, a), 4);                                       /* comments are kept in this profile */
    MK_CHECK(t, !has(s, pdf_array_get(s->ctx, a, 0), "T") && !has(s, pdf_array_get(s->ctx, a, 2), "T"));
    MK_CHECK_STR(t, status(rep, "info"), "removed");
    MK_CHECK_STR(t, status(rep, "xmp"), "removed");
    MK_CHECK_STR(t, status(rep, "annotation_authors"), "removed");
    MK_CHECK_STR(t, status(rep, "attachments"), "removed");
    MK_CHECK_STR(t, status(rep, "javascript"), "removed");
    MK_CHECK_STR(t, status(rep, "comments"), "kept");
    MK_CHECK_STR(t, status(rep, "bookmarks"), "kept");
    MK_CHECK_STR(t, status(rep, "form_fields"), "not_present");
    MK_CHECK_STR(t, status(rep, "thumbnails"), "removed");
    MK_CHECK_STR(t, status(rep, "structure_tree"), "removed");
    MK_CHECK_STR(t, status(rep, "private_data"), "removed");
    MK_CHECK_STR(t, status(rep, "revisions"), "not_present");
    mk_jv_free(rep);
    MK_CHECK(t, mk_can_undo(s));                                                         /* one operation: one undo restores everything */
    MK_CHECK_INT(t, mk_undo(s), MK_OK);
    MK_CHECK(t, has(s, info(s), "Author") && has(s, root(s), "Metadata") && has(s, root(s), "OpenAction") && has(s, pdf_array_get(s->ctx, annots(s), 0), "T"));
    mk_json_free(&j);
    mk_close(s);
}

static void t_full(mk_test *t)
{
    mk_session *s = open_doc(t);
    mk_sanitize_opts o;
    mk_json_out j;
    mk_jv *rep;
    if (!s) return;
    mk_json_init(&j);
    mk_sanitize_opts_init(&o, MK_SAN_FULL);
    MK_CHECK_INT(t, mk_sanitize(s, &o, &j), MK_OK);
    rep = report(t, &j);
    MK_CHECK(t, !info(s));                                                                /* every key gone, and the empty dictionary with them */
    MK_CHECK_INT(t, nannots(s, NULL), 1);                                                 /* the link stays: it is navigation, not a comment */
    MK_CHECK_INT(t, nannots(s, "Link"), 1);
    MK_CHECK(t, !has(s, root(s), "Outlines"));
    MK_CHECK_STR(t, status(rep, "comments"), "removed");
    MK_CHECK_STR(t, status(rep, "bookmarks"), "removed");
    mk_jv_free(rep);
    mk_json_free(&j);
    mk_close(s);
}

static const char *title_of(mk_session *s, int num)
{
    pdf_obj *o = pdf_new_indirect(s->ctx, s->pdf, num, 0);
    const char *r = NULL;
    fz_try(s->ctx) r = pdf_dict_get_text_string(s->ctx, o, PDF_NAME(Title));
    fz_always(s->ctx) pdf_drop_obj(s->ctx, o);
    fz_catch(s->ctx) r = "(error)";
    return r;
}

static int count_of(mk_session *s, pdf_obj *o) { return pdf_dict_get_int(s->ctx, o, PDF_NAME(Count)); }

static int obj_has(mk_session *s, int num, const char *key)
{
    pdf_obj *o = pdf_new_indirect(s->ctx, s->pdf, num, 0);
    int r = 0;
    fz_try(s->ctx) r = pdf_dict_gets(s->ctx, o, key) != NULL;
    fz_always(s->ctx) pdf_drop_obj(s->ctx, o);
    fz_catch(s->ctx) r = -1;
    return r;
}

static void t_targets(mk_test *t)
{
    mk_session *s = open_doc(t);
    mk_sanitize_opts o;
    mk_np_target tg[6];
    mk_json_out j;
    mk_jv *rep;
    pdf_obj *a;
    if (!s) return;
    mk_json_init(&j);
    mk_sanitize_opts_init(&o, MK_SAN_HITS);                                               /* only the targets */
    memset(tg, 0, sizeof tg);
    tg[0].location = MK_LOC_ANNOT;   tg[0].page = 0;  tg[0].where = "annotation:Text:contents"; tg[0].text = "010-1234-5678"; tg[0].normalized = "01012345678";
    tg[1].location = MK_LOC_ANNOT;   tg[1].page = 0;  tg[1].where = "link:uri";                 tg[1].text = "900101-1234568";
    tg[2].location = MK_LOC_OUTLINE; tg[2].page = -1; tg[2].where = "outline:title";            tg[2].text = "Hong Gildong";
    tg[3].location = MK_LOC_METADATA; tg[3].page = -1; tg[3].where = "info:Subject";            tg[3].text = "900101-1234568";
    tg[4].location = MK_LOC_METADATA; tg[4].page = -1; tg[4].where = "info:Author";             tg[4].text = "Hong Gildong";
    tg[5].location = MK_LOC_OUTLINE; tg[5].page = -1; tg[5].where = "outline:title";            tg[5].text = "no such title";
    o.targets = tg; o.n_targets = 6;
    MK_CHECK_INT(t, mk_sanitize(s, &o, &j), MK_OK);
    rep = report(t, &j);
    a = annots(s);
    MK_CHECK_STR(t, pdf_dict_get_text_string(s->ctx, pdf_array_get(s->ctx, a, 0), PDF_NAME(Contents)), "Call *** now");
    MK_CHECK(t, !has(s, pdf_array_get(s->ctx, a, 0), "RC"));                              /* the rich-text copy goes */
    MK_CHECK_INT(t, nannots(s, "Link"), 0);                                              /* a link whose URI is a hit is deleted */
    MK_CHECK_INT(t, nannots(s, NULL), 3);
    MK_CHECK_STR(t, title_of(s, 17), "*** contract");                                     /* a bookmark keeps its place, its words change */
    MK_CHECK_STR(t, title_of(s, 16), "Chapter");
    MK_CHECK(t, !has(s, info(s), "Subject") && !has(s, info(s), "Author") && has(s, info(s), "Title"));
    MK_CHECK(t, has(s, root(s), "Metadata") && has(s, root(s), "StructTreeRoot"));         /* nothing but the targets */
    MK_CHECK_INT(t, (int)mk_jv_num(mk_jv_get(mk_jv_get(rep, "targets"), "applied")), 5);
    MK_CHECK_INT(t, (int)mk_jv_num(mk_jv_get(mk_jv_get(rep, "targets"), "not_found")), 1);
    MK_CHECK_STR(t, mk_jv_str(mk_jv_get(mk_jv_at(mk_jv_get(rep, "warnings"), 0), "code")), "NONPAGE_TARGET_NOT_FOUND");
    mk_jv_free(rep);
    mk_json_free(&j);
    mk_close(s);
}

static void t_bookmarks(mk_test *t)
{
    mk_session *s = open_doc(t);
    mk_sanitize_opts o;
    mk_np_target tg;
    mk_json_out j;
    pdf_obj *ol;
    if (!s) return;
    mk_json_init(&j);
    mk_sanitize_opts_init(&o, MK_SAN_HITS);
    o.bookmarks = MK_SAN_BM_HITS;
    memset(&tg, 0, sizeof tg);
    tg.location = MK_LOC_OUTLINE; tg.page = -1; tg.where = "outline:title"; tg.text = "Hong Gildong";
    o.targets = &tg; o.n_targets = 1;
    MK_CHECK_INT(t, mk_sanitize(s, &o, &j), MK_OK);
    ol = pdf_dict_get(s->ctx, root(s), PDF_NAME(Outlines));
    /* "Hong Gildong contract" is removed; its child "Sub" takes its place: Chapter, Sub, Closing */
    MK_CHECK_INT(t, pdf_to_num(s->ctx, pdf_dict_get(s->ctx, ol, PDF_NAME(First))), 16);
    MK_CHECK_INT(t, pdf_to_num(s->ctx, pdf_dict_get(s->ctx, ol, PDF_NAME(Last))), 18);
    MK_CHECK_INT(t, count_of(s, ol), 3);
    {
        pdf_obj *sub = pdf_dict_get(s->ctx, pdf_dict_get(s->ctx, ol, PDF_NAME(First)), PDF_NAME(Next));
        MK_CHECK_INT(t, pdf_to_num(s->ctx, sub), 19);
        MK_CHECK_INT(t, pdf_to_num(s->ctx, pdf_dict_get(s->ctx, sub, PDF_NAME(Parent))), 13);
        MK_CHECK_INT(t, pdf_to_num(s->ctx, pdf_dict_get(s->ctx, sub, PDF_NAME(Prev))), 16);
        MK_CHECK_INT(t, pdf_to_num(s->ctx, pdf_dict_get(s->ctx, sub, PDF_NAME(Next))), 18);
        MK_CHECK_INT(t, pdf_to_num(s->ctx, pdf_dict_get(s->ctx, pdf_dict_get(s->ctx, ol, PDF_NAME(Last)), PDF_NAME(Prev))), 19);
    }
    MK_CHECK_STR(t, title_of(s, 19), "Sub");
    MK_CHECK_INT(t, obj_has(s, 17, "Title"), 0);                                          /* the removed entry is scrubbed */
    mk_json_free(&j);
    mk_close(s);
}

/* redact and sanitise in one operation: one undo restores the text, the Info fields and the authors together */
static void t_redact(mk_test *t)
{
    mk_session *s = open_doc(t);
    mk_sanitize_opts o;
    mk_redact_opts ro;
    mk_np_target tg;
    mk_json_out res, rep;
    mk_hit h[2];
    mk_mark m;
    int n = 0;
    mk_jv *v;
    if (!s) return;
    mk_json_init(&res); mk_json_init(&rep);
    memset(h, 0, sizeof h);
    MK_CHECK_INT(t, mk_text_find(s, "5678", 0, 0, h, 2, &n, NULL), MK_OK);
    MK_CHECK_INT(t, n, 1);
    memset(&m, 0, sizeof m);
    m.page = h[0].page; m.n_quads = h[0].n_quads; m.quads = h[0].quads; m.source_hit = 0;
    mk_sanitize_opts_init(&o, MK_SAN_SHARE);
    memset(&tg, 0, sizeof tg);
    tg.location = MK_LOC_ANNOT; tg.page = 0; tg.where = "annotation:Text:contents"; tg.text = "010-1234-5678";
    o.targets = &tg; o.n_targets = 1;
    memset(&ro, 0, sizeof ro);
    ro.san = &o; ro.san_report = &rep;
    MK_CHECK_INT(t, mk_redact_apply_ex(s, &m, 1, &ro, &res, NULL), MK_OK);
    mk_text_hits_free(h, n);
    MK_CHECK_INT(t, count_find(s, "5678"), 0);                                          /* the mark took the digits from the page */
    MK_CHECK(t, !has(s, info(s), "Author") && !has(s, root(s), "Metadata") && !has(s, root(s), "StructTreeRoot"));
    MK_CHECK_STR(t, pdf_dict_get_text_string(s->ctx, pdf_array_get(s->ctx, annots(s), 0), PDF_NAME(Contents)), "Call *** now");
    v = report(t, &rep);
    MK_CHECK_STR(t, status(v, "thumbnails"), "removed");                                /* the clean-up of the redaction is in the report, once */
    MK_CHECK_INT(t, (int)mk_jv_num(mk_jv_get(mk_jv_get(v, "targets"), "applied")), 1);
    mk_jv_free(v);
    MK_CHECK_INT(t, mk_undo(s), MK_OK);                                                  /* one operation: one undo */
    MK_CHECK_INT(t, count_find(s, "5678"), 1);
    MK_CHECK(t, has(s, info(s), "Author") && has(s, root(s), "Metadata") && has(s, root(s), "StructTreeRoot"));
    MK_CHECK_STR(t, pdf_dict_get_text_string(s->ctx, pdf_array_get(s->ctx, annots(s), 0), PDF_NAME(Contents)), "Call 010-1234-5678 now");
    MK_CHECK(t, !mk_can_undo(s));
    mk_json_free(&res); mk_json_free(&rep);
    mk_close(s);
}

const mk_test_case mk_tests_sanitize[] = {
    { "sanitize.redact", t_redact },
    { "sanitize.profiles", t_profiles },
    { "sanitize.share", t_share },
    { "sanitize.full", t_full },
    { "sanitize.targets", t_targets },
    { "sanitize.bookmarks", t_bookmarks },
    { NULL, NULL },
};
