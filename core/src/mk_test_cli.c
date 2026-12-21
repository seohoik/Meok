/* mk_test_cli.c: tests of the CLI front end, in process (suite "cli"). Output goes to a capture sink, not stdout. */
#include <stdlib.h>
#include <string.h>

#include "mk_internal.h"

typedef struct { char *buf; size_t len, cap; } capture;

static void cap_write(void *user, const char *s, size_t n)
{
    capture *c = (capture *)user;
    if (c->len + n + 1 > c->cap) {
        c->cap = (c->len + n + 1) * 2;
        c->buf = (char *)realloc(c->buf, c->cap);
    }
    memcpy(c->buf + c->len, s, n);
    c->len += n;
    c->buf[c->len] = '\0';
}

/* Returns line k (0-based) of the capture as a parsed document, or NULL. */
static mk_jv *line_doc(const capture *c, int k)
{
    const char *p = c->buf ? c->buf : "", *nl;
    while (k-- > 0) { nl = strchr(p, '\n'); if (!nl) return NULL; p = nl + 1; }
    nl = strchr(p, '\n');
    return nl ? mk_json_parse(p, (size_t)(nl - p), NULL, 0) : NULL;
}

static void t_version(mk_test *t)
{
    mk_cli cli;
    char *av[] = { (char *)"version" };
    mk_jv *v;
    int rc;
    mk_cli_init(&cli);
    rc = mk_cli_dispatch(&cli, 1, av);
    MK_CHECK_INT(t, rc, 0);
    MK_CHECK(t, mk_json_complete(&cli.out));
    v = mk_json_parse(mk_json_cstr(&cli.out), cli.out.len, NULL, 0);
    MK_CHECK(t, v != NULL);
    if (v) {
        MK_CHECK_INT(t, mk_jv_bool(mk_jv_get(v, "ok")), 1);
        MK_CHECK_STR(t, mk_jv_str(mk_jv_get(v, "command")), "version");
        MK_CHECK_STR(t, mk_jv_str(mk_jv_get(v, "version")), MK_VERSION_STR);
        MK_CHECK_STR(t, mk_jv_str(mk_jv_get(v, "mupdf")), mk_mupdf_version());
        MK_CHECK_STR(t, mk_jv_str(mk_jv_get(v, "config")), MK_BUILD_CONFIG);
        MK_CHECK_STR(t, mk_jv_str(mk_jv_get(v, "string")), mk_version());
        MK_CHECK(t, mk_jv_type(mk_jv_get(mk_jv_get(v, "cfg"), "status")) == MK_JV_STR);
        mk_jv_free(v);
    }
    mk_cli_free(&cli);
}

static void t_unknown(mk_test *t)
{
    mk_cli cli;
    char *av[] = { (char *)"no-such-command" };
    mk_jv *v;
    mk_cli_init(&cli);
    MK_CHECK_INT(t, mk_cli_dispatch(&cli, 1, av), MK_EXIT_USAGE);
    v = mk_json_parse(mk_json_cstr(&cli.out), cli.out.len, NULL, 0);
    MK_CHECK(t, v != NULL);
    if (v) {
        MK_CHECK_INT(t, mk_jv_bool(mk_jv_get(v, "ok")), 0);
        MK_CHECK_STR(t, mk_jv_str(mk_jv_get(mk_jv_get(v, "error"), "code")), "USAGE");
        mk_jv_free(v);
    }
    MK_CHECK(t, strstr(cli.message, "no-such-command") != NULL);
    mk_cli_free(&cli);
}

static void t_echo(mk_test *t)
{
    static const char ko[] = "\xED\x99\x8D\xEA\xB8\xB8\xEB\x8F\x99 \xEC\xA3\xBC\xEB\xAF\xBC\xEB\x93\xB1\xEB\xA1\x9D\xEB\xB2\x88\xED\x98\xB8";
    mk_cli cli;
    char *av[] = { (char *)"echo", (char *)"--echo", (char *)ko, (char *)"a\"b" };
    mk_jv *v;
    mk_cli_init(&cli);
    MK_CHECK_INT(t, mk_cli_dispatch(&cli, 4, av), 0);
    MK_CHECK(t, strstr(mk_json_cstr(&cli.out), ko) != NULL);                 /* raw UTF-8 in the document */
    v = mk_json_parse(mk_json_cstr(&cli.out), cli.out.len, NULL, 0);
    MK_CHECK(t, v != NULL);
    if (v) {
        const mk_jv *args = mk_jv_get(v, "args");
        MK_CHECK_INT(t, mk_jv_size(args), 3);
        MK_CHECK_STR(t, mk_jv_str(mk_jv_at(args, 1)), ko);
        MK_CHECK_STR(t, mk_jv_str(mk_jv_at(args, 2)), "a\"b");
        MK_CHECK_INT(t, mk_jv_num(mk_jv_at(mk_jv_get(v, "bytes"), 1)), strlen(ko));
        mk_jv_free(v);
    }
    mk_cli_free(&cli);
}

static void t_batch(mk_test *t)
{
    static const char script[] =
        "\xEF\xBB\xBF# a comment\n"
        "\n"
        "[\"version\"]\r\n"
        "{\"id\":\"e1\",\"argv\":[\"echo\",\"\xED\x99\x8D\xEA\xB8\xB8\xEB\x8F\x99\"]}\n"
        "{\"id\":7,\"argv\":[\"nope\"]}\n"
        "{not json}\n"
        "[\"batch\",\"x\"]\n"
        "[1]\n";
    mk_cli cli;
    capture c = { NULL, 0, 0 };
    int commands = 0, failed = 0, worst;
    mk_jv *v;
    mk_cli_init(&cli);
    cli.sink = cap_write;
    cli.sink_user = &c;
    worst = mk_cli_run_script(&cli, script, sizeof script - 1, &commands, &failed);
    MK_CHECK_INT(t, commands, 6);
    MK_CHECK_INT(t, failed, 4);
    MK_CHECK_INT(t, worst, MK_EXIT_USAGE);
    v = line_doc(&c, 0);
    MK_CHECK(t, v != NULL);
    if (v) {
        MK_CHECK_INT(t, mk_jv_num(mk_jv_get(v, "line")), 3);                 /* line numbers count comment and blank lines */
        MK_CHECK_INT(t, mk_jv_num(mk_jv_get(v, "exit")), 0);
        MK_CHECK_STR(t, mk_jv_str(mk_jv_get(mk_jv_get(v, "result"), "command")), "version");
        mk_jv_free(v);
    }
    v = line_doc(&c, 1);
    MK_CHECK(t, v != NULL);
    if (v) {
        MK_CHECK_STR(t, mk_jv_str(mk_jv_get(v, "id")), "e1");
        MK_CHECK_STR(t, mk_jv_str(mk_jv_at(mk_jv_get(mk_jv_get(v, "result"), "args"), 0)), "\xED\x99\x8D\xEA\xB8\xB8\xEB\x8F\x99");
        mk_jv_free(v);
    }
    v = line_doc(&c, 2);
    MK_CHECK(t, v != NULL);
    if (v) {
        MK_CHECK_INT(t, mk_jv_num(mk_jv_get(v, "id")), 7);
        MK_CHECK_INT(t, mk_jv_num(mk_jv_get(v, "exit")), MK_EXIT_USAGE);
        mk_jv_free(v);
    }
    v = line_doc(&c, 3);
    MK_CHECK(t, v != NULL);
    if (v) {
        MK_CHECK_STR(t, mk_jv_str(mk_jv_get(mk_jv_get(mk_jv_get(v, "result"), "error"), "code")), "BAD_SCRIPT_LINE");
        mk_jv_free(v);
    }
    v = line_doc(&c, 4);                                                       /* nested batch is refused */
    MK_CHECK(t, v != NULL);
    if (v) {
        MK_CHECK_STR(t, mk_jv_str(mk_jv_get(mk_jv_get(mk_jv_get(v, "result"), "error"), "message")), "batch cannot be nested");
        mk_jv_free(v);
    }
    MK_CHECK(t, strchr(c.buf, '\r') == NULL);
    free(c.buf);
    mk_cli_free(&cli);
}

const mk_test_case mk_tests_cli[] = {
    { "cli.version.document", t_version },
    { "cli.unknown.command",  t_unknown },
    { "cli.echo.utf8",        t_echo },
    { "cli.batch.script",     t_batch },
    { NULL, NULL }
};
