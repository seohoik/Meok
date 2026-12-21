/* mk_test_bridge.c: in-process tests of the SumatraPDF bridge helper (WP-4.1; core/src/mk_bridge.c). They work on text in memory and on nothing else: no file, no registry, no SumatraPDF.
 * The tests of the helper on files (the CLI command `sumatra-bridge` on synthetic settings files) are in tests/suites/t_bridge.py.
 *
 *   bridge.add_remove_text   the three shapes of the block, both line endings and a byte order mark; add then remove gives back the bytes
 *   bridge.refusals          text that does not look as expected gives UNEXPECTED and allocates nothing
 *   bridge.command_lines     `SumatraPDF.exe "<file>" -page <n>` and `-print-dialog "<file>"`, page below 1, a path that does not fit */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "meok/bridge.h"
#include "mk_internal.h"

#define EXE "C:\\Test Dir\\Meok\\Meok.exe"

static char *one_entry(const char *eol)
{
    static char e[1700];
    mk_bridge_entry_text(EXE, eol, e, sizeof e);
    return e;
}

static void t_add_remove(mk_test *t)
{
    static const char *const head[] = {"A = 1\nExternalViewers [\n]\nB = 2\n", "A = 1\nExternalViewers [ ]\nB = 2\n", ("\xEF\xBB\xBF" "ExternalViewers [\n]\n")};
    int i, crlf;
    for (crlf = 0; crlf < 2; crlf++) {
        for (i = 0; i < 3; i++) {
            char in[400], *out = NULL, *back = NULL, why[200];
            size_t n, on = 0, bn = 0;
            mk_bridge_what w = MK_BRIDGE_PRESENT;
            const char *p, *eol = crlf ? "\r\n" : "\n";
            size_t k = 0;
            for (p = head[i]; *p && k + 3 < sizeof in; p++) { if (crlf && *p == '\n') in[k++] = '\r'; in[k++] = *p; }
            in[k] = 0;
            n = k;
            MK_CHECK(t, mk_bridge_add_text(in, n, EXE, &out, &on, &w, why, sizeof why) == MK_BRIDGE_OK && w == MK_BRIDGE_INSERTED && out != NULL);
            if (!out) continue;
            MK_CHECK(t, strstr(out, "--from-sumatra --page %p \"%1\"") != NULL && strstr(out, one_entry(eol)) != NULL);
            MK_CHECK(t, mk_bridge_has_own_entry(out, on) == 1);
            if (crlf) { size_t j, bare = 0; for (j = 0; j < on; j++) if (out[j] == '\n' && (j == 0 || out[j - 1] != '\r')) bare++; MK_CHECK(t, bare == 0); }
            else MK_CHECK(t, memchr(out, '\r', on) == NULL);
            MK_CHECK(t, strncmp(out, in, 3) == 0 || i != 2);                        /* the byte order mark stays first */
            MK_CHECK(t, mk_bridge_remove_text(out, on, &back, &bn, &w, why, sizeof why) == MK_BRIDGE_OK && w == MK_BRIDGE_REMOVED);
            if (back && i != 1) MK_CHECK(t, bn == n && memcmp(back, in, n) == 0);   /* the one-line form comes back as the two-line form: same meaning, other bytes */
            else if (back) MK_CHECK(t, strstr(back, "ExternalViewers [") != NULL && strstr(back, "from-sumatra") == NULL);
            free(back);
            { char *again = NULL; size_t an = 0; mk_bridge_what w2 = MK_BRIDGE_INSERTED;
              MK_CHECK(t, mk_bridge_add_text(out, on, EXE, &again, &an, &w2, why, sizeof why) == MK_BRIDGE_OK && w2 == MK_BRIDGE_PRESENT && an == on && memcmp(again, out, on) == 0);
              free(again); }
            free(out);
        }
    }
}

static void t_refusals(mk_test *t)
{
    static const char *const bad[] = {"ExternalViewers [\n", "ExternalViewers [\nX = 1\n]\n", "ExternalViewers [\n\tName = x\n]\n", "A = 1\n", "ExternalViewers [\n]\nExternalViewers [\n]\n",
                                      "ExternalViewers [\n\t[\n\t\t[\n\t\t]\n\t]\n]\n", "ExternalViewers = [ ]\n"};
    char why[200], *out = (char *)1;
    size_t on = 5, i;
    mk_bridge_what w;
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        out = (char *)1;
        MK_CHECK(t, mk_bridge_add_text(bad[i], strlen(bad[i]), EXE, &out, &on, &w, why, sizeof why) == MK_BRIDGE_UNEXPECTED && out == NULL && why[0] != 0);
        MK_CHECK(t, mk_bridge_has_own_entry(bad[i], strlen(bad[i])) == -1);
    }
    MK_CHECK(t, mk_bridge_add_text("ExternalViewers [\n]\n", 19, "C:\\x\"y\\Meok.exe", &out, &on, &w, why, sizeof why) == MK_BRIDGE_UNEXPECTED);
    MK_CHECK(t, mk_bridge_add_text("\xFF\xFE" "E\0", 4, EXE, &out, &on, &w, why, sizeof why) == MK_BRIDGE_UNEXPECTED);
    MK_CHECK(t, mk_bridge_add_text("ExternalViewers [\n\0]\n", 21, EXE, &out, &on, &w, why, sizeof why) == MK_BRIDGE_UNEXPECTED);
}

static void t_command_lines(mk_test *t)
{
    char b[64], big[2400];
    MK_CHECK_STR(t, (mk_sumatra_open_cmdline("C:\\S\\SumatraPDF.exe", "D:\\a b\\x.pdf", 7, big, sizeof big), big), "\"C:\\S\\SumatraPDF.exe\" \"D:\\a b\\x.pdf\" -page 7");
    mk_sumatra_open_cmdline("C:\\S\\SumatraPDF.exe", "D:\\x.pdf", 0, big, sizeof big);
    MK_CHECK_STR(t, big, "\"C:\\S\\SumatraPDF.exe\" \"D:\\x.pdf\" -page 1");
    MK_CHECK_STR(t, (mk_sumatra_print_cmdline("C:\\S\\SumatraPDF.exe", "D:\\한글 폴더\\x.pdf", big, sizeof big), big), "\"C:\\S\\SumatraPDF.exe\" -print-dialog \"D:\\한글 폴더\\x.pdf\"");
    MK_CHECK(t, mk_sumatra_open_cmdline("C:\\S\\SumatraPDF.exe", "D:\\a-long-name.pdf", 3, b, sizeof b) != 0);
    MK_CHECK(t, mk_sumatra_open_cmdline("C:\\S\\SumatraPDF.exe", "D:\\a-very-long-name-that-does-not-fit-in-a-small-buffer.pdf", 3, b, sizeof b) == 0);
    MK_CHECK(t, mk_sumatra_print_cmdline("C:\\S\\SumatraPDF.exe", "D:\\a-very-long-name-that-does-not-fit-in-a-small-buffer.pdf", b, sizeof b) == 0);
}

const mk_test_case mk_tests_bridge[] = {
    { "bridge.add_remove_text", t_add_remove },
    { "bridge.refusals", t_refusals },
    { "bridge.command_lines", t_command_lines },
    { NULL, NULL }
};
