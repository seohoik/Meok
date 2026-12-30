/* mk_selftest.c: the in-process unit-test frame behind `selftest` (design 8.1, layer L1).
 *
 * Adding a suite (later work packages): one row in MK_TEST_SUITES below and one file that defines
 * `const mk_test_case mk_tests_<suite>[]` ending in { NULL, NULL }. Test names are "<suite>.<what>".
 *
 *   selftest                run everything
 *   selftest --list         names only
 *   selftest --run NAME     one test, or every test whose name starts with "NAME."
 *
 * Exit code 0 when all pass, 3 when any fails (4.7: operation failed).
 *
 * WP-3.2 (C103): this file and every mk_test_*.c are linked into meokdev.dll only (tools/configure.py). Meok.exe and meok-cli.exe
 * carry mk_selftest_none.c in their place. The DLL's link line names these objects before libmeokcore.a, so the two
 * mk_cmd_selftest definitions never meet; if one ever did, the link would fail with a duplicate symbol. */
#include <stdio.h>
#include <string.h>

#include "mk_internal.h"

#define MK_TEST_SUITES(X) X(json) X(cli) X(engine) X(session) X(save) X(fonts) X(text) X(pages) X(pii) X(name) X(stamp) X(annot) X(redact) X(edit) X(sanitize) X(prop) X(verify) X(v8) X(actual) X(ocr) X(recover) X(bridge) X(xmp) X(robust) X(index)

#define X(s) extern const mk_test_case mk_tests_##s[];
MK_TEST_SUITES(X)
#undef X

static const mk_test_case *const k_suites[] = {
#define X(s) mk_tests_##s,
    MK_TEST_SUITES(X)
#undef X
};
#define N_SUITES (sizeof k_suites / sizeof k_suites[0])

int mk_selftest_present(void) { return 1; }

/* ---------------------------------------------------------------- checks */

static void fail(mk_test *t, const char *file, int line, const char *what)
{
    if (t->failed++ == 0) snprintf(t->message, sizeof t->message, "%s:%d: %s", file, line, what);
}

void mk_test_check(mk_test *t, int ok, const char *file, int line, const char *expr)
{
    t->checks++;
    if (!ok) fail(t, file, line, expr);
}

void mk_test_check_str(mk_test *t, const char *got, const char *want, const char *file, int line)
{
    char what[280];
    t->checks++;
    if (got && want && strcmp(got, want) == 0) return;
    snprintf(what, sizeof what, "got \"%.100s\", want \"%.100s\"", got ? got : "(null)", want ? want : "(null)");
    fail(t, file, line, what);
}

void mk_test_check_mem(mk_test *t, const void *got, size_t got_n, const void *want, size_t want_n,
                       const char *file, int line)
{
    char what[280];
    size_t i = 0;
    t->checks++;
    if (got_n == want_n && (got_n == 0 || memcmp(got, want, got_n) == 0)) return;
    if (got && want) while (i < got_n && i < want_n && ((const unsigned char *)got)[i] == ((const unsigned char *)want)[i]) i++;
    snprintf(what, sizeof what, "bytes differ: got %lu bytes, want %lu bytes, first difference at offset %lu",
             (unsigned long)got_n, (unsigned long)want_n, (unsigned long)i);
    fail(t, file, line, what);
}

void mk_test_check_int(mk_test *t, long long got, long long want, const char *file, int line)
{
    char what[80];
    t->checks++;
    if (got == want) return;
    snprintf(what, sizeof what, "got %lld, want %lld", got, want);
    fail(t, file, line, what);
}

/* ---------------------------------------------------------------- runner */

static int selected(const char *name, const char *filter)
{
    size_t n;
    if (!filter) return 1;
    n = strlen(filter);
    return strcmp(name, filter) == 0 || (strncmp(name, filter, n) == 0 && name[n] == '.');
}

int mk_cmd_selftest(mk_cli *cli, int argc, char **argv)
{
    mk_json_out *j = &cli->out;
    const char *filter = NULL;
    int list = 0, total = 0, passed = 0, failed = 0, checks = 0;
    size_t s, k;
    int pass;

    for (pass = 1; pass < argc; pass++) {
        if (strcmp(argv[pass], "--list") == 0) list = 1;
        else if (strcmp(argv[pass], "--run") == 0 && pass + 1 < argc) filter = argv[++pass];
        else return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "usage: selftest [--list | --run NAME]");
    }

    if (list) {
        mk_cli_begin_ok(cli, "selftest");
        mk_json_key(j, "tests");
        mk_json_begin_array(j);
        for (s = 0; s < N_SUITES; s++)
            for (k = 0; k_suites[s][k].name; k++) if (selected(k_suites[s][k].name, filter)) { mk_json_str(j, k_suites[s][k].name); total++; }
        mk_json_end_array(j);
        mk_json_kint(j, "total", total);
        mk_json_end_object(j);
        if (total == 0) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "no test named '%s'", filter);
        return MK_EXIT_OK;
    }

    /* "ok" and the counts come first in the document but are known only after the run, so the per-test results are
     * written to a second buffer and spliced in. */
    {
        mk_json_out tests;
        mk_json_init(&tests);
        mk_json_begin_array(&tests);
        for (s = 0; s < N_SUITES; s++) {
            for (k = 0; k_suites[s][k].name; k++) {
                mk_test t;
                if (!selected(k_suites[s][k].name, filter)) continue;
                memset(&t, 0, sizeof t);
                t.name = k_suites[s][k].name;
                k_suites[s][k].fn(&t);
                total++;
                checks += t.checks;
                if (t.failed == 0 && t.checks > 0) passed++; else failed++;
                mk_json_begin_object(&tests);
                mk_json_kstr(&tests, "name", t.name);
                mk_json_kbool(&tests, "ok", t.failed == 0 && t.checks > 0);
                mk_json_kint(&tests, "checks", t.checks);
                if (t.failed) { mk_json_kint(&tests, "failed_checks", t.failed); mk_json_kstr(&tests, "message", t.message); }
                else if (t.checks == 0) mk_json_kstr(&tests, "message", "test ran no checks");
                mk_json_end_object(&tests);
            }
        }
        mk_json_end_array(&tests);
        if (total == 0) {
            mk_json_free(&tests);
            return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "no test named '%s'", filter);
        }
        mk_cli_begin_doc(cli, failed == 0, "selftest");
        mk_json_kint(j, "total", total);
        mk_json_kint(j, "passed", passed);
        mk_json_kint(j, "failed", failed);
        mk_json_kint(j, "checks", checks);
        mk_json_key(j, "tests");
        mk_json_raw(j, mk_json_cstr(&tests));
        mk_json_end_object(j);
        mk_json_free(&tests);
    }
    if (failed) {
        snprintf(cli->message, sizeof cli->message, "selftest: %d of %d tests failed", failed, total);
        return MK_EXIT_FAILED;
    }
    return MK_EXIT_OK;
}
