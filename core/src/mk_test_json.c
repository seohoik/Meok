/* mk_test_json.c: unit tests of mk_json.c (suite "json"). Plain C data only; no MuPDF. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_internal.h"

/* Writes one string value as a whole document and returns the document text (valid until the next call). */
static const char *enc(const char *s, size_t n)
{
    static mk_json_out j;
    mk_json_free(&j);
    mk_json_init(&j);
    mk_json_strn(&j, s, n);
    return mk_json_complete(&j) ? mk_json_cstr(&j) : "(incomplete)";
}

static void t_escape_basic(mk_test *t)
{
    MK_CHECK_STR(t, enc("plain", 5), "\"plain\"");
    MK_CHECK_STR(t, enc("a\"b", 3), "\"a\\\"b\"");
    MK_CHECK_STR(t, enc("a\\b", 3), "\"a\\\\b\"");
    MK_CHECK_STR(t, enc("\n\r\t\b\f", 5), "\"\\n\\r\\t\\b\\f\"");
    MK_CHECK_STR(t, enc("a/b", 3), "\"a/b\"");                     /* the solidus is not escaped */
    MK_CHECK_STR(t, enc("", 0), "\"\"");
}

static void t_escape_control(mk_test *t)
{
    MK_CHECK_STR(t, enc("\x01", 1), "\"\\u0001\"");
    MK_CHECK_STR(t, enc("\x1f", 1), "\"\\u001f\"");
    MK_CHECK_STR(t, enc("\x7f", 1), "\"\\u007f\"");
    MK_CHECK_STR(t, enc("a\0b", 3), "\"a\\u0000b\"");              /* embedded NUL through the counted entry point */
    MK_CHECK_STR(t, enc("\x0b\x0c", 2), "\"\\u000b\\f\"");
}

static void t_escape_separators(mk_test *t)
{
    /* U+0085, U+2028 and U+2029 are valid raw JSON but split lines in some readers, which would break JSON lines */
    MK_CHECK_STR(t, enc("\xC2\x85", 2), "\"\\u0085\"");
    MK_CHECK_STR(t, enc("\xC2\x9F", 2), "\"\\u009f\"");
    MK_CHECK_STR(t, enc("\xC2\xA0", 2), "\"\xC2\xA0\"");           /* U+00A0 stays raw */
    MK_CHECK_STR(t, enc("\xE2\x80\xA8", 3), "\"\\u2028\"");
    MK_CHECK_STR(t, enc("\xE2\x80\xA9", 3), "\"\\u2029\"");
}

static void t_utf8_korean(mk_test *t)
{
    const char *s = "\xED\x99\x8D\xEA\xB8\xB8\xEB\x8F\x99 \xEC\xA3\xBC\xEB\xAF\xBC\xEB\x93\xB1\xEB\xA1\x9D\xEB\xB2\x88\xED\x98\xB8";  /* 홍길동 주민등록번호 */
    char want[64];
    size_t n = strlen(s);
    want[0] = '"';
    memcpy(want + 1, s, n);
    want[n + 1] = '"';
    want[n + 2] = '\0';
    MK_CHECK_STR(t, enc(s, n), want);                              /* Hangul passes through as raw UTF-8, not \uXXXX */
    MK_CHECK_INT(t, strlen(s), 3 * 3 + 1 + 3 * 6);
    MK_CHECK_STR(t, enc("\xF0\x9F\x98\x80", 4), "\"\xF0\x9F\x98\x80\"");   /* U+1F600 stays four raw bytes */
}

static void t_utf8_invalid(mk_test *t)
{
    const char *fffd = "\xEF\xBF\xBD";
    char want[64];
    MK_CHECK_STR(t, enc("a\x80z", 3), "\"a\xEF\xBF\xBDz\"");                      /* stray continuation byte */
    snprintf(want, sizeof want, "\"%s%s\"", fffd, fffd);
    MK_CHECK_STR(t, enc("\xC0\x80", 2), want);                                      /* overlong NUL: both bytes invalid */
    MK_CHECK_STR(t, enc("\xED\xA0\x80", 3), "\"\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD\"");   /* encoded surrogate */
    MK_CHECK_STR(t, enc("\xE1\x80", 2), "\"\xEF\xBF\xBD\xEF\xBF\xBD\"");                    /* truncated sequence */
    MK_CHECK_STR(t, enc("\xF5\x80\x80\x80", 4), "\"\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD\"");   /* above U+10FFFF */
    MK_CHECK_STR(t, enc("\xEA\xB8\xB8", 3), "\"\xEA\xB8\xB8\"");                   /* a valid 3-byte sequence is untouched */
}

static void t_struct_object(mk_test *t)
{
    mk_json_out j;
    mk_json_init(&j);
    mk_json_begin_object(&j);
    mk_json_kint(&j, "a", 1);
    mk_json_key(&j, "b");
    mk_json_begin_array(&j);
    mk_json_bool(&j, 1);
    mk_json_null(&j);
    mk_json_str(&j, "x");
    mk_json_begin_object(&j);
    mk_json_end_object(&j);
    mk_json_end_array(&j);
    mk_json_key(&j, "c");
    mk_json_begin_object(&j);
    mk_json_kint(&j, "d", -2);
    mk_json_kbool(&j, "e", 0);
    mk_json_end_object(&j);
    mk_json_key(&j, "f");
    mk_json_raw(&j, "[1,2]");
    mk_json_end_object(&j);
    MK_CHECK(t, mk_json_complete(&j));
    MK_CHECK_STR(t, mk_json_cstr(&j), "{\"a\":1,\"b\":[true,null,\"x\",{}],\"c\":{\"d\":-2,\"e\":false},\"f\":[1,2]}");
    mk_json_reset(&j);                                             /* reuse after reset */
    MK_CHECK_STR(t, mk_json_cstr(&j), "");
    mk_json_begin_array(&j);
    mk_json_end_array(&j);
    MK_CHECK_STR(t, mk_json_cstr(&j), "[]");
    MK_CHECK(t, mk_json_complete(&j));
    mk_json_free(&j);
}

static void t_struct_misuse(mk_test *t)
{
    mk_json_out j;
    mk_json_init(&j); mk_json_begin_object(&j); mk_json_int(&j, 1);                     /* value without a key */
    MK_CHECK(t, j.error && !mk_json_complete(&j));
    mk_json_free(&j);
    mk_json_init(&j); mk_json_begin_array(&j); mk_json_key(&j, "k");                    /* key in an array */
    MK_CHECK(t, j.error);
    mk_json_free(&j);
    mk_json_init(&j); mk_json_begin_object(&j); mk_json_end_array(&j);                  /* wrong closer */
    MK_CHECK(t, j.error);
    mk_json_free(&j);
    mk_json_init(&j); mk_json_begin_object(&j); mk_json_key(&j, "k"); mk_json_end_object(&j);   /* key without value */
    MK_CHECK(t, j.error);
    mk_json_free(&j);
    mk_json_init(&j); mk_json_int(&j, 1); mk_json_int(&j, 2);                           /* two top-level values */
    MK_CHECK(t, j.error && !mk_json_complete(&j));
    mk_json_free(&j);
    mk_json_init(&j); mk_json_begin_array(&j); mk_json_int(&j, 1);                      /* never closed */
    MK_CHECK(t, !j.error && !mk_json_complete(&j));
    mk_json_free(&j);
    mk_json_init(&j);                                                                   /* nothing written */
    MK_CHECK(t, !mk_json_complete(&j));
    mk_json_free(&j);
}

static void t_struct_depth(mk_test *t)
{
    mk_json_out j;
    int i;
    mk_json_init(&j);
    for (i = 0; i < MK_JSON_MAX_DEPTH; i++) mk_json_begin_array(&j);
    MK_CHECK(t, !j.error);
    mk_json_begin_array(&j);                                                            /* one level too many */
    MK_CHECK(t, j.error);
    mk_json_free(&j);
}

static void t_num_format(mk_test *t)
{
    mk_json_out j;
    struct { double v; const char *want; } c[] = {
        { 0.0, "0" }, { 1.5, "1.5" }, { 0.1, "0.1" }, { -2.25, "-2.25" }, { 123456789012.0, "123456789012" },
        { 0.30000000000000004, "0.30000000000000004" }, { 1e21, "1e+21" }, { -0.0, "-0" },
    };
    size_t i;
    for (i = 0; i < sizeof c / sizeof c[0]; i++) {
        mk_json_init(&j);
        mk_json_num(&j, c[i].v);
        MK_CHECK_STR(t, mk_json_cstr(&j), c[i].want);
        mk_json_free(&j);
    }
    mk_json_init(&j); mk_json_num(&j, (double)INFINITY); MK_CHECK_STR(t, mk_json_cstr(&j), "null"); mk_json_free(&j);
    mk_json_init(&j); mk_json_num(&j, (double)NAN); MK_CHECK_STR(t, mk_json_cstr(&j), "null"); mk_json_free(&j);
    mk_json_init(&j); mk_json_int(&j, -9223372036854775807LL - 1); MK_CHECK_STR(t, mk_json_cstr(&j), "-9223372036854775808"); mk_json_free(&j);
}

static void t_grow_large(mk_test *t)
{
    mk_json_out j;
    size_t n = 1u << 20, i;
    char *s = (char *)malloc(n + 1);
    mk_jv *v;
    MK_CHECK(t, s != NULL);
    if (!s) return;
    for (i = 0; i < n; i++) s[i] = (char)('a' + i % 26);
    s[n] = '\0';
    mk_json_init(&j);
    mk_json_begin_array(&j);
    mk_json_str(&j, s);
    mk_json_str(&j, "\xED\x99\x8D");
    mk_json_end_array(&j);
    MK_CHECK(t, mk_json_complete(&j));
    MK_CHECK_INT(t, j.len, n + 10);                                 /* [ "<n bytes>" , "<3 bytes>" ] */
    v = mk_json_parse(mk_json_cstr(&j), j.len, NULL, 0);
    MK_CHECK(t, v != NULL);
    if (v) {
        MK_CHECK_INT(t, mk_jv_size(v), 2);
        MK_CHECK_STR(t, mk_jv_str(mk_jv_at(v, 0)), s);
        mk_jv_free(v);
    }
    mk_json_free(&j);
    free(s);
}

static void t_reader_basic(mk_test *t)
{
    char err[100];
    static const char doc[] = " {\"s\":\"x\",\"n\":-12.5e1,\"b\":true,\"z\":null,\"a\":[1,[2],{}],\"o\":{\"k\":false}} ";
    mk_jv *v = mk_json_parse(doc, strlen(doc), err, sizeof err);
    MK_CHECK(t, v != NULL);
    if (!v) return;
    MK_CHECK_INT(t, mk_jv_type(v), MK_JV_OBJ);
    MK_CHECK_INT(t, mk_jv_size(v), 6);
    MK_CHECK_STR(t, mk_jv_str(mk_jv_get(v, "s")), "x");
    MK_CHECK(t, mk_jv_num(mk_jv_get(v, "n")) == -125.0);
    MK_CHECK_INT(t, mk_jv_bool(mk_jv_get(v, "b")), 1);
    MK_CHECK_INT(t, mk_jv_type(mk_jv_get(v, "z")), MK_JV_NULL);
    MK_CHECK_INT(t, mk_jv_size(mk_jv_get(v, "a")), 3);
    MK_CHECK_INT(t, mk_jv_type(mk_jv_at(mk_jv_get(v, "a"), 1)), MK_JV_ARR);
    MK_CHECK_INT(t, mk_jv_bool(mk_jv_get(mk_jv_get(v, "o"), "k")), 0);
    MK_CHECK(t, mk_jv_get(v, "missing") == NULL);
    MK_CHECK(t, mk_jv_str(mk_jv_get(v, "n")) == NULL);
    mk_jv_free(v);
}

static void t_reader_escapes(mk_test *t)
{
    const char *doc = "\"\\u00e9\\ud83d\\ude00\\n\\/\\\"\"";
    mk_jv *v = mk_json_parse(doc, strlen(doc), NULL, 0);
    MK_CHECK(t, v != NULL);
    if (!v) return;
    MK_CHECK_STR(t, mk_jv_str(v), "\xC3\xA9\xF0\x9F\x98\x80\n/\"");
    mk_jv_free(v);
    doc = "\"\xED\x99\x8D\"";                                           /* raw UTF-8 passes through */
    v = mk_json_parse(doc, strlen(doc), NULL, 0);
    MK_CHECK(t, v != NULL && strcmp(mk_jv_str(v), "\xED\x99\x8D") == 0);
    mk_jv_free(v);
}

static void t_reader_errors(mk_test *t)
{
    static const char *const bad[] = {
        "", "{", "[1,]", "{\"a\":1,}", "{\"a\" 1}", "{a:1}", "\"abc", "\"\\x\"", "\"\\ud800\"", "\"\\udc00\"", "\"\\ud83d\\u0041\"",
        "\"\\u12\"", "\"\\u0000\"", "01", "1.", "-", "+1", "1e", ".5", "tru", "nul", "[1] x", "{} {}", "\"a\nb\"", "\"a\tb\"",
        "\"\x80\"", "\"\xC0\x80\"", "[1 2]", "'a'", "NaN",
    };
    char err[100];
    size_t i;
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        mk_jv *v = mk_json_parse(bad[i], strlen(bad[i]), err, sizeof err);
        MK_CHECK(t, v == NULL && err[0] != '\0');
        mk_jv_free(v);
    }
    {
        char deep[2 * MK_JSON_MAX_DEPTH + 4];
        size_t n = MK_JSON_MAX_DEPTH + 1;
        mk_jv *v;
        memset(deep, '[', n);
        memset(deep + n, ']', n);
        v = mk_json_parse(deep, 2 * n, err, sizeof err);                /* one level too deep */
        MK_CHECK(t, v == NULL);
        mk_jv_free(v);
        n = MK_JSON_MAX_DEPTH;
        memset(deep, '[', n);
        memset(deep + n, ']', n);
        v = mk_json_parse(deep, 2 * n, err, sizeof err);
        MK_CHECK(t, v != NULL);
        mk_jv_free(v);
    }
}

static void t_roundtrip(mk_test *t)
{
    /* Korean, quotes, control characters and a supplementary character survive write then read */
    static const char text[] = "\xED\x99\x8D\xEA\xB8\xB8\xEB\x8F\x99 \"q\" \\ \t\n\x01\x1f \xF0\x9F\x98\x80 \xE2\x80\xA8 end";
    mk_json_out j;
    mk_jv *v;
    mk_json_init(&j);
    mk_json_begin_object(&j);
    mk_json_kstr(&j, "text", text);
    mk_json_kstr(&j, "\xED\x82\xA4", "v");                            /* a Korean key */
    mk_json_end_object(&j);
    v = mk_json_parse(mk_json_cstr(&j), j.len, NULL, 0);
    MK_CHECK(t, v != NULL);
    if (v) {
        MK_CHECK_STR(t, mk_jv_str(mk_jv_get(v, "text")), text);
        MK_CHECK_STR(t, mk_jv_str(mk_jv_get(v, "\xED\x82\xA4")), "v");
        mk_jv_free(v);
    }
    MK_CHECK(t, strchr(mk_json_cstr(&j), '\n') == NULL);               /* one line, safe for JSON lines */
    mk_json_free(&j);
}

const mk_test_case mk_tests_json[] = {
    { "json.escape.basic",      t_escape_basic },
    { "json.escape.control",    t_escape_control },
    { "json.escape.separators", t_escape_separators },
    { "json.utf8.korean",       t_utf8_korean },
    { "json.utf8.invalid",      t_utf8_invalid },
    { "json.struct.object",     t_struct_object },
    { "json.struct.misuse",     t_struct_misuse },
    { "json.struct.depth",      t_struct_depth },
    { "json.num.format",        t_num_format },
    { "json.grow.large",        t_grow_large },
    { "json.reader.basic",      t_reader_basic },
    { "json.reader.escapes",    t_reader_escapes },
    { "json.reader.errors",     t_reader_errors },
    { "json.roundtrip.text",    t_roundtrip },
    { NULL, NULL }
};
