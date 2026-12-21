/* mk_selftest_none.c: `selftest` in an image without the unit tests (WP-3.2, C103).
 *
 * The in-process tests (mk_selftest.c and mk_test_*.c, 404 KB of code and data) are linked into meokdev.dll, which the development host
 * (meok-devhost.exe) loads; Meok.exe and meok-cli.exe do not carry them. This file stands in for mk_selftest.c there: the command is
 * still dispatched, so that a person who types it is told where the tests are, but `help` does not list it (mk_cmd_help), so the test
 * runner reports the tests that need it as pending on such an image instead of failing them. The development DLL names mk_selftest.o on
 * its link line before libmeokcore.a, together with every mk_test_*.o, so this member is never pulled in there (everything defined here is also defined there; a second definition
 * would make the link fail, not pass quietly). */
#include "mk_internal.h"
#include "mk_verify_int.h"

/* WP-3.5 added test code to product files that the rule above moves out of the images too (C119): the hidden command `v8-trial` (the row in mk_cli.c, the code in mk_test_v8.c) and the
 * entry of V8 that mk_test_v8.c can point at the earlier scan. Here: the same NO_SELFTEST answer, and the plain entry, which is vk_raw. (MK_TEXT_FORCE_ALT, one bit of the flags of
 * mk_text_page, stays in the images: see C119.) */
int mk_selftest_present(void) { return 0; }

void mk_verify_raw_entry(vctx *v) { vk_raw(v); }

int mk_cmd_v8_trial(mk_cli *cli, int argc, char **argv)
{
    (void)argc;
    (void)argv;
    return mk_cli_fail(cli, MK_EXIT_USAGE, "NO_SELFTEST",
                       "v8-trial: the comparison with the earlier scan is part of the unit tests, which are not part of this image; run it with the development host: meok-devhost.exe v8-trial");
}

int mk_cmd_selftest(mk_cli *cli, int argc, char **argv)
{
    (void)argc;
    (void)argv;
    return mk_cli_fail(cli, MK_EXIT_USAGE, "NO_SELFTEST",
                       "selftest: the in-process unit tests are not part of this image; run them with the development host: meok-devhost.exe selftest");
}
