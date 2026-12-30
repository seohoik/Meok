/* mk_test_textedit.c: in-process tests of the text replacement (suite "edit", WP-1.11, design 5.7, 8.1 layer L1).
 * The document is built in memory: "Tel 010-1234-5678 end" at (20, 150) and a second line, Helvetica 12 pt (not embedded: the family is found
 * in Windows through the look-alike table, tier 2), a link over the number and a note under it. The corpus-based T-EDIT tests are in tests/suites/t_edit.py. */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_priv.h"
#include "mk_text.h"

static void ckf(mk_test *t, int ok, const char *fmt, ...)
{
    char m[400];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(m, sizeof m, fmt, ap);
    va_end(ap);
    mk_test_check(t, ok, __FILE__, __LINE__, m);
}

static size_t build_doc(char *buf, size_t cap, const char *const *objs, int n)
{
    size_t len = 0, xref, off[16];
    int i;
    len += (size_t)snprintf(buf + len, cap - len, "%%PDF-1.7\n");
    for (i = 0; i < n; i++) { off[i] = len; len += (size_t)snprintf(buf + len, cap - len, "%d 0 obj\n%s\nendobj\n", i + 1, objs[i]); }
    xref = len;
    len += (size_t)snprintf(buf + len, cap - len, "xref\n0 %d\n0000000000 65535 f \n", n + 1);
    for (i = 0; i < n; i++) len += (size_t)snprintf(buf + len, cap - len, "%010lu 00000 n \n", (unsigned long)off[i]);
    len += (size_t)snprintf(buf + len, cap - len, "trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%lu\n%%%%EOF\n", n + 1, (unsigned long)xref);
    return len;
}

static mk_session *open_doc(mk_test *t)
{
    static const char content[] = "BT /F1 12 Tf 20 150 Td (Tel 010-1234-5678 end) Tj 0 -20 Td (Second line text) Tj ET";
    char c4[256], pdf[4096];
    const char *objs[7] = {
        "<< /Type /Catalog /Pages 2 0 R >>", "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
        "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 200] /Resources << /Font << /F1 5 0 R >> >> /Contents 4 0 R /Annots [6 0 R 7 0 R] >>",
        NULL, "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>",
        "<< /Type /Annot /Subtype /Link /Rect [90 146 125 162] /A << /S /URI /URI (https://example.invalid/) >> >>",
        "<< /Type /Annot /Subtype /Text /Rect [100 148 120 168] /Contents (under the run) >>" };
    mk_session *s = NULL;
    size_t n;
    snprintf(c4, sizeof c4, "<< /Length %d >>\nstream\n%s\nendstream", (int)strlen(content) + 1, content);
    objs[3] = c4;
    n = build_doc(pdf, sizeof pdf, objs, 7);
    MK_CHECK_INT(t, mk_open_memory(pdf, n, NULL, NULL, &s), MK_OK);
    return s;
}

static int found(mk_session *s, const char *needle)
{
    mk_hit h[4];
    int n = 0;
    memset(h, 0, sizeof h);
    if (mk_text_find(s, needle, 0, 0, h, 4, &n, NULL) != MK_OK) return -1;
    mk_text_hits_free(h, n);
    return n;
}

/* The page dictionary and its contents as text: what "identical" means for an abandoned or undone operation. */
static char *page_image(mk_session *s)
{
    char *d = NULL, *res = NULL;
    size_t n = 0, m;
    fz_buffer *b = NULL;
    fz_var(b); fz_var(d);
    fz_try(s->ctx) {
        pdf_obj *po = pdf_lookup_page_obj(s->ctx, s->pdf, 0), *c = pdf_dict_get(s->ctx, po, PDF_NAME(Contents));
        int i, k = pdf_is_array(s->ctx, c) ? pdf_array_len(s->ctx, c) : 1;
        d = pdf_sprint_obj(s->ctx, NULL, 0, &n, po, 1, 0);
        res = (char *)malloc(n + 1);
        memcpy(res, d, n + 1);
        for (i = 0; i < k; i++) {
            const unsigned char *p;
            fz_drop_buffer(s->ctx, b);
            b = pdf_load_stream(s->ctx, pdf_is_array(s->ctx, c) ? pdf_array_get(s->ctx, c, i) : c);
            m = fz_buffer_storage(s->ctx, b, (unsigned char **)&p);
            res = (char *)realloc(res, n + m + 2);
            memcpy(res + n, p, m); n += m; res[n++] = '|'; res[n] = '\0';
        }
    }
    fz_always(s->ctx) { fz_drop_buffer(s->ctx, b); fz_free(s->ctx, d); }
    fz_catch(s->ctx) { free(res); res = NULL; }
    return res;
}

static int annots_of(mk_session *s, const char *sub)
{
    int c = 0;
    fz_try(s->ctx) {
        pdf_obj *arr = pdf_dict_get(s->ctx, pdf_lookup_page_obj(s->ctx, s->pdf, 0), PDF_NAME(Annots));
        int i, n = pdf_array_len(s->ctx, arr);
        for (i = 0; i < n; i++) { const char *st = pdf_dict_get_name(s->ctx, pdf_array_get(s->ctx, arr, i), PDF_NAME(Subtype)); if (st && strcmp(st, sub) == 0) c++; }
    }
    fz_catch(s->ctx) c = -1;
    return c;
}

static void t_run_at(mk_test *t)
{
    mk_session *s = open_doc(t);
    mk_run r, r2, r3;
    if (!s) return;
    MK_CHECK_INT(t, mk_run_at(s, 0, 25, 47, &r), MK_OK);                         /* y 47 from the top = the first line (baseline 50) */
    MK_CHECK_STR(t, r.text, "Tel 010-1234-5678 end");
    MK_CHECK(t, fabsf(r.size - 12.0f) < 0.01f && r.box.x0 > 19.5f && r.box.x0 < 20.5f && !r.embedded && !r.vertical && !r.invisible && !r.subset);
    MK_CHECK(t, strstr(r.font, "Helvetica") != NULL);
    MK_CHECK_INT(t, mk_run_at(s, 0, 25, 67, &r2), MK_OK);
    MK_CHECK_STR(t, r2.text, "Second line text");
    MK_CHECK(t, r2.run_id != r.run_id);
    MK_CHECK_INT(t, mk_run_at(s, 0, 280, 190, &r3), MK_E_ARG);                    /* empty space */
    MK_CHECK(t, strncmp(mk_last_error(s), "NO_TEXT", 7) == 0);
    mk_run_free(&r); mk_run_free(&r2);
    mk_close(s);
}

static void t_find(mk_test *t)
{
    mk_session *s = open_doc(t);
    mk_run r;
    int b = -1, e = -1, total = -1;
    if (!s) return;
    MK_CHECK_INT(t, mk_run_find(s, 0, "1234", 0, NULL, NULL, NULL, &total), MK_OK);
    MK_CHECK_INT(t, total, 1);
    MK_CHECK_INT(t, mk_run_find(s, 0, "1234", 1, &r, &b, &e, NULL), MK_OK);
    MK_CHECK_INT(t, b, 8);
    MK_CHECK_INT(t, e, 12);
    MK_CHECK_STR(t, r.text, "Tel 010-1234-5678 end");
    mk_run_free(&r);
    MK_CHECK_INT(t, mk_run_find(s, 0, "1234", 2, &r, &b, &e, NULL), MK_E_ARG);
    MK_CHECK(t, strncmp(mk_last_error(s), "NO_MATCH", 8) == 0);
    mk_close(s);
}

static void t_measure(mk_test *t)
{
    mk_session *s = open_doc(t);
    mk_run r;
    float w0, w1, room;
    int tier = -1;
    char used[64];
    if (!s) return;
    MK_CHECK_INT(t, mk_run_at(s, 0, 25, 47, &r), MK_OK);
    MK_CHECK_INT(t, mk_run_measure(s, &r, "Tel 010-1234-5678 end", &w0, &room, &tier, used, sizeof used), MK_OK);   /* unchanged: the old width and room */
    MK_CHECK_INT(t, tier, 0);
    MK_CHECK_INT(t, mk_run_measure(s, &r, "Tel 010-1234-56789 end", &w1, &room, &tier, used, sizeof used), MK_OK);
    MK_CHECK_INT(t, tier, 2);                                                       /* Helvetica is not embedded: Arial from Windows */
    MK_CHECK_STR(t, used, "Arial");
    MK_CHECK(t, w1 > w0 + 6.0f && w1 < w0 + 7.5f && room > 100.0f);
    mk_textedit_test(0, "Helvetica");                                                  /* the family hidden: the fallback and its warning */
    MK_CHECK_INT(t, mk_run_measure(s, &r, "Tel 010-1234-56789 end", &w1, &room, &tier, used, sizeof used), MK_OK);
    MK_CHECK_INT(t, tier, 3);
    mk_textedit_test(0, NULL);
    MK_CHECK_INT(t, mk_run_measure(s, &r, "x\ny", &w1, &room, &tier, used, sizeof used), MK_E_ARG);
    MK_CHECK(t, strncmp(mk_last_error(s), "EDIT_BAD_TEXT", 13) == 0);
    mk_run_free(&r);
    mk_close(s);
}

static void t_replace(mk_test *t)
{
    mk_session *s = open_doc(t);
    mk_run r;
    mk_json_out j;
    char *before, *after, *edited;
    mk_jv *v;
    if (!s) return;
    before = page_image(s);
    MK_CHECK_INT(t, mk_run_at(s, 0, 25, 47, &r), MK_OK);
    mk_json_init(&j);
    MK_CHECK_INT(t, mk_run_replace(s, &r, "Tel 010-1234-5699 end", 0, &j), MK_OK);
    v = mk_json_parse(mk_json_cstr(&j), strlen(mk_json_cstr(&j)), NULL, 0);
    MK_CHECK(t, v != NULL && mk_jv_get(v, "changed") != NULL);
    MK_CHECK(t, strstr(mk_json_cstr(&j), "\"placement\":\"stream\"") != NULL);        /* WP-2.9b: the new text is in the content stream, at the place of the old text */
    mk_jv_free(v);
    mk_json_free(&j);
    edited = page_image(s);
    MK_CHECK(t, edited && before && strstr(edited, "MkIns") == NULL && strstr(edited, "MkF1") != NULL && strstr(edited, "MkT") == NULL);
    MK_CHECK_INT(t, found(s, "5678"), 0);
    MK_CHECK_INT(t, found(s, "5699"), 1);
    MK_CHECK_INT(t, found(s, "010-1234-5699 end"), 1);                              /* the word and what follows it: one string */
    MK_CHECK_INT(t, found(s, "Second line text"), 1);
    MK_CHECK_INT(t, annots_of(s, "Link"), 1);                                       /* the link and the note under the run stay */
    MK_CHECK_INT(t, annots_of(s, "Text"), 1);
    MK_CHECK_INT(t, mk_can_undo(s), 1);
    MK_CHECK_STR(t, mk_undo_title(s), "text.replace");
    MK_CHECK_INT(t, mk_run_replace(s, &r, "Tel 010-1234-5678 end", 0, NULL), MK_E_ARG);   /* the run is stale now: the text differs from what it was read as */
    MK_CHECK(t, strncmp(mk_last_error(s), "EDIT_STALE", 10) == 0);
    MK_CHECK_INT(t, mk_undo(s), MK_OK);                                            /* one step restores everything */
    after = page_image(s);
    MK_CHECK(t, before && after && strcmp(before, after) == 0);
    MK_CHECK_INT(t, found(s, "5678"), 1);
    MK_CHECK_INT(t, mk_can_undo(s), 0);
    MK_CHECK_INT(t, mk_can_redo(s), 1);                                             /* WP-2.9b: and one redo brings the edited page back, byte for byte */
    MK_CHECK_INT(t, mk_redo(s), MK_OK);
    free(after);
    after = page_image(s);
    MK_CHECK(t, after && edited && strcmp(edited, after) == 0);
    MK_CHECK_INT(t, found(s, "5699"), 1);
    free(before); free(after); free(edited);
    mk_run_free(&r);
    mk_close(s);
}

static void t_abandon(mk_test *t)
{
    mk_session *s = open_doc(t);
    mk_run r;
    char *before, *after;
    if (!s) return;
    before = page_image(s);
    MK_CHECK_INT(t, mk_run_at(s, 0, 25, 47, &r), MK_OK);
    mk_textedit_test(1, NULL);                                                       /* the self-check is made to fail */
    MK_CHECK_INT(t, mk_run_replace(s, &r, "Tel 010-1234-5699 end", 0, NULL), MK_E_VERIFY_FAILED);
    mk_textedit_test(0, NULL);
    MK_CHECK(t, strncmp(mk_last_error(s), "EDIT_SELFCHECK", 14) == 0);
    after = page_image(s);
    MK_CHECK(t, before && after && strcmp(before, after) == 0);                       /* the page objects are identical to before */
    MK_CHECK_INT(t, mk_can_undo(s), 0);
    MK_CHECK_INT(t, mk_is_dirty(s), 0);
    MK_CHECK_INT(t, found(s, "5678"), 1);
    MK_CHECK_INT(t, mk_run_replace(s, &r, "Tel 010-1234-5699 end", 0, NULL), MK_OK);   /* and the session is fine afterwards */
    MK_CHECK_INT(t, found(s, "5699"), 1);
    free(before); free(after);
    mk_run_free(&r);
    mk_close(s);
}

/* 1.1: the box that the old text is drawn in (a clip, the /BBox of a form) ends the room for the new one: what went over its edge was in the file and not on the page, and the replacement said that all was well */
static void t_clip(mk_test *t)
{
#define TEXT "BT /F1 12 Tf 82 150 Td (1,000) Tj ET"
    static const char form[] = "<< /Type /XObject /Subtype /Form /BBox [40 144 120 164] /Resources << /Font << /F1 5 0 R >> >> /Length 36 >>\nstream\n" TEXT "\nendstream";
    static const struct { const char *what, *page, *content, *old, *neu; int ok; float room; const char *placed; } c[] = {      /* room -1: not looked at */
        { "no clip", "", TEXT, "1,000", "1,000,000", 1, 188.0f, "stream" },
        { "a clip that is closed before the text", "", "q 40 144 80 20 re W n Q " TEXT, "1,000", "1,000,000", 1, 188.0f, "stream" },
        { "a cell, the text fits", "", "q 40 144 80 20 re W n " TEXT " Q", "1,000", "10,000", 1, 8.2f, "stream" },
        { "a cell, too long", "", "q 40 144 80 20 re W n " TEXT " Q", "1,000", "1,000,000", 0, 8.2f, NULL },
        { "the inner one of two clips", "", "q 40 144 200 20 re W n q 40 144 80 20 re W n " TEXT " Q Q", "1,000", "1,000,000", 0, 8.2f, NULL },
        { "the outer one of two clips", "", "q 40 144 80 20 re W n q 40 144 200 20 re W n " TEXT " Q Q", "1,000", "1,000,000", 0, 8.2f, NULL },
        { "the box of a form", "", "/X0 Do", "1,000", "1,000,000", 0, 8.2f, NULL },
        { "a page that is turned", "/Rotate 90 ", "q 40 144 80 20 re W n " TEXT " Q", "1,000", "1,000,000", 0, 8.2f, NULL },
        { "text that runs upwards", "", "q 0 1 -1 0 300 0 cm 40 144 80 20 re W n " TEXT " Q", "1,000", "1,000,000", 0, 8.2f, NULL },
        { "the end of the line moves over the edge", "", "q 40 144 80 20 re W n BT /F1 12 Tf 42 150 Td (10 won net) Tj ET Q", "10 won net", "100000 won net", 0, 19.5f, NULL },
        { "only white space is over the edge", "", "q 40 144 80 20 re W n BT /F1 12 Tf 82 150 Td (1,000    ) Tj ET Q", "1,000    ", "10,000    ", 1, -1.0f, "stream" },
        { "text that was cut off before", "", "q 40 144 80 20 re W n BT /F1 12 Tf 82 150 Td (1,000,000) Tj ET Q", "1,000,000", "2,000,000", 1, 0.0f, "stream" },
    };
    size_t i;
    for (i = 0; i < sizeof c / sizeof *c; i++) {
        char page[260], c4[400], pdf[4096];
        const char *objs[6] = { "<< /Type /Catalog /Pages 2 0 R >>", "<< /Type /Pages /Count 1 /Kids [3 0 R] >>", page, c4, "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>", form };
        mk_session *s = NULL;
        mk_run r;
        float w = 0, room = -1;
        mk_json_out j;
        int st;
        snprintf(page, sizeof page, "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 300] %s/Resources << /Font << /F1 5 0 R >> /XObject << /X0 6 0 R >> >> /Contents 4 0 R >>", c[i].page);
        snprintf(c4, sizeof c4, "<< /Length %d >>\nstream\n%s\nendstream", (int)strlen(c[i].content) + 1, c[i].content);
        MK_CHECK_INT(t, mk_open_memory(pdf, build_doc(pdf, sizeof pdf, objs, 6), NULL, NULL, &s), MK_OK);
        if (!s) return;
        MK_CHECK_INT(t, mk_run_find(s, 0, "0", 1, &r, NULL, NULL, NULL), MK_OK);
        ckf(t, strcmp(r.text, c[i].old) == 0, "%s: the run is '%s'", c[i].what, r.text);
        MK_CHECK_INT(t, mk_run_measure(s, &r, c[i].neu, &w, &room, NULL, NULL, 0), MK_OK);
        ckf(t, c[i].room < 0 || fabsf(room - c[i].room) < 1.0f, "%s: room %.1f, not %.1f", c[i].what, (double)room, (double)c[i].room);
        mk_json_init(&j);
        st = mk_run_replace(s, &r, c[i].neu, 0, &j);
        ckf(t, (st == MK_OK) == c[i].ok && (c[i].ok || strncmp(mk_last_error(s), "RUN_OVERFLOW", 12) == 0), "%s: '%s' gives %d %s", c[i].what, c[i].neu, st, st == MK_OK ? "" : mk_last_error(s));
        if (st == MK_OK) ckf(t, c[i].placed && strstr(mk_json_cstr(&j), c[i].placed) != NULL, "%s: placed %s", c[i].what, mk_json_cstr(&j));
        mk_json_free(&j);
        if (st != MK_OK && !c[i].ok) {                                             /* put in all the same: after the page, where nothing cuts it */
            mk_json_init(&j);
            MK_CHECK_INT(t, mk_run_replace(s, &r, c[i].neu, MK_RUN_FORCE, &j), MK_OK);
            ckf(t, strstr(mk_json_cstr(&j), "\"placement\":\"appended\"") && strstr(mk_json_cstr(&j), "RUN_OVERFLOW"), "%s, forced: %s", c[i].what, mk_json_cstr(&j));
            MK_CHECK_INT(t, found(s, c[i].neu), 1);
            mk_json_free(&j);
        }
        mk_run_free(&r);
        mk_close(s);
    }
#undef TEXT
}

const mk_test_case mk_tests_edit[] = {
    { "edit.run_at", t_run_at }, { "edit.find", t_find }, { "edit.measure", t_measure }, { "edit.replace", t_replace }, { "edit.abandon", t_abandon }, { "edit.clip", t_clip },
    { NULL, NULL }
};
