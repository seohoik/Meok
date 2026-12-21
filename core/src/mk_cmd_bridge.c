/* mk_cmd_bridge.c: CLI `sumatra-bridge` (design 10.3, WP-4.1): the helper that the installer, the uninstaller and the Settings button run, and that the tests run on
 * synthetic settings files.
 *
 *   sumatra-bridge add    [--settings F] [--exe E] [--date YYYYMMDD] [--yes]    put the Meok entry into SumatraPDF's settings (backup first, only if no entry names Meok.exe)
 *   sumatra-bridge remove [--settings F] [--date YYYYMMDD] [--yes]              cut the entries that have the form `add` writes (backup first)
 *   sumatra-bridge check  [--settings F]                                 exit 0 when Meok added its entry to this file (an own entry and a .meok-bak- copy beside it), else 3
 *   sumatra-bridge show   [--exe E]                                      the text of the entry, for the manual steps
 *   sumatra-bridge pick   [--setting P] [--local-appdata D] [--app-path P]    where SumatraPDF.exe would be found among synthetic candidates (the shell's search order)
 *
 * Without --settings the real file is %LOCALAPPDATA%\SumatraPDF\SumatraPDF-settings.txt (or <D>\SumatraPDF\SumatraPDF-settings.txt with --local-appdata D, so that a test can run this path on a synthetic folder): the installer's and the uninstaller's way. A test always passes --settings. --exe defaults to
 * Meok.exe in the folder of the program that runs this command. Exit codes: 0 done (or nothing to do), 1 usage, 2 the settings file does not exist,
 * 3 not done: the file does not look as expected (BRIDGE_UNEXPECTED), could not be backed up or written (BRIDGE_IO), or `check` found no entry of Meok's (BRIDGE_NOT_ADDED),
 * 6 not done because the real settings file would be changed and --yes is not given (BRIDGE_NEEDS_YES; WP-4.9, review item 10): the command says what it would do and touches nothing;
 * with --settings (a file the caller named) it acts as before, and --yes is accepted and means nothing there. The installer and the uninstaller, which have asked the person, pass --yes.
 * In every case where nothing could be done the settings file is as it was. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "meok/bridge.h"
#include "mk_internal.h"

static const char *k_usage = "sumatra-bridge add|remove|check|show|pick [--settings F] [--exe E] [--date YYYYMMDD] [--yes] [--setting P] [--local-appdata D] [--app-path P]";
#define BRIDGE_EXIT_NEEDS_YES 6                              /* distinct from every MK_EXIT_*: the command asked first and did nothing */

static int fail_with(mk_cli *cli, int rc, const char *why)
{
    if (rc == MK_BRIDGE_NOT_FOUND) {
        snprintf(cli->message_ko, sizeof cli->message_ko, "SumatraPDF 설정 파일을 찾지 못했습니다.");
        return mk_cli_fail(cli, MK_EXIT_OPEN, "BRIDGE_NOT_FOUND", "%s", why);
    }
    snprintf(cli->message_ko, sizeof cli->message_ko, rc == MK_BRIDGE_UNEXPECTED ? "SumatraPDF 설정 파일의 모양이 예상과 달라 아무것도 바꾸지 않았습니다."
                                                                                 : "SumatraPDF 설정 파일을 바꾸지 못했습니다. 원래 파일은 그대로입니다.");
    return mk_cli_fail(cli, MK_EXIT_FAILED, rc == MK_BRIDGE_UNEXPECTED ? "BRIDGE_UNEXPECTED" : "BRIDGE_IO", "%s", why);
}

int mk_cmd_sumatra_bridge(mk_cli *cli, int argc, char **argv)
{
    const char *action = NULL, *settings = NULL, *exe = NULL, *date = NULL, *s_setting = NULL, *s_local = NULL, *s_app = NULL;
    char def_settings[1100], def_exe[1100], entry[1700], picked[1100];
    mk_json_out *j = &cli->out;
    int i, rc, yes = 0;
    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--yes")) { yes = 1; continue; }
        if (a[0] != '-') {
            if (action) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "unexpected argument '%s'. usage: %s", a, k_usage);
            action = a;
        } else {
            const char **dst = !strcmp(a, "--settings") ? &settings : !strcmp(a, "--exe") ? &exe : !strcmp(a, "--date") ? &date : !strcmp(a, "--setting") ? &s_setting
                             : !strcmp(a, "--local-appdata") ? &s_local : !strcmp(a, "--app-path") ? &s_app : NULL;
            if (!dst) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "unknown option '%s'. usage: %s", a, k_usage);
            if (i + 1 >= argc) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "option '%s' needs a value. usage: %s", a, k_usage);
            *dst = argv[++i];
        }
    }
    if (!action || (strcmp(action, "add") && strcmp(action, "remove") && strcmp(action, "check") && strcmp(action, "show") && strcmp(action, "pick")))
        return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "usage: %s", k_usage);
    if (date) { int ok = strlen(date) == 8; for (i = 0; ok && i < 8; i++) ok = date[i] >= '0' && date[i] <= '9'; if (!ok) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--date takes yyyymmdd"); }

    if (!strcmp(action, "pick")) {                       /* the search order, on candidates the caller gives: the real environment is not read */
        const char *src = "";
        int found = mk_sumatra_pick(s_setting, s_local, s_app, picked, sizeof picked, &src);
        mk_cli_begin_ok(cli, "sumatra-bridge");
        mk_json_kstr(j, "action", "pick");
        mk_json_kbool(j, "found", found);
        mk_json_kstr(j, "path", found ? picked : "");
        mk_json_kstr(j, "source", found ? src : "");
        mk_json_end_object(j);
        return MK_EXIT_OK;
    }
    if (!exe) {
        if (mk_bridge_meok_exe(def_exe, sizeof def_exe) != 0)
            return mk_cli_fail(cli, MK_EXIT_FAILED, "BRIDGE_IO", "the folder of this program is not known; give --exe");
        exe = def_exe;
    }
    if (!strcmp(action, "show")) {
        if (!mk_bridge_entry_text(exe, "\n", entry, sizeof entry)) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--exe is empty, too long, or holds a quotation mark");
        mk_cli_begin_ok(cli, "sumatra-bridge");
        mk_json_kstr(j, "action", "show");
        mk_json_kstr(j, "exe", exe);
        mk_json_kstr(j, "entry", entry);
        mk_json_end_object(j);
        return MK_EXIT_OK;
    }
    if (!settings) {
        int real_change = !strcmp(action, "add") || !strcmp(action, "remove");
        if (s_local && s_local[0]) {                       /* --local-appdata D: the folder that stands for %LOCALAPPDATA% (the tests give a synthetic one; `pick` takes the same option) */
            if (snprintf(def_settings, sizeof def_settings, "%s\\SumatraPDF\\SumatraPDF-settings.txt", s_local) >= (int)sizeof def_settings) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--local-appdata is too long");
        } else if (mk_bridge_default_settings_path(def_settings, sizeof def_settings) != 0) return mk_cli_fail(cli, MK_EXIT_OPEN, "BRIDGE_NOT_FOUND", "LOCALAPPDATA is not set, so SumatraPDF's settings file is not known; give --settings");
        settings = def_settings;
        if (real_change && !yes) {                         /* review item 10: the real settings of SumatraPDF are never changed by a command that was run without a word about it */
            snprintf(cli->message_ko, sizeof cli->message_ko, "SumatraPDF의 실제 설정 파일을 바꾸려면 --yes를 붙여야 합니다. 아무것도 바꾸지 않았습니다.");
            if (!strcmp(action, "add") && !mk_bridge_entry_text(exe, "\n", entry, sizeof entry)) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--exe is empty, too long, or holds a quotation mark");
            return mk_cli_fail(cli, BRIDGE_EXIT_NEEDS_YES, "BRIDGE_NEEDS_YES",
                               "nothing was changed. Without --settings this command works on SumatraPDF's own settings file (%s). With --yes it would %s, after copying the file to <file>.meok-bak-<yyyymmdd>.%s%s Run it again with --yes to do that.",
                               settings, !strcmp(action, "add") ? "add this entry to ExternalViewers (if no entry names Meok.exe yet)" : "remove the entries that `add` writes",
                               !strcmp(action, "add") ? " The entry: " : "", !strcmp(action, "add") ? entry : "");
        }
    }
    if (!strcmp(action, "check")) {
        rc = mk_bridge_added_by_meok(settings);
        if (rc != 1) {
            snprintf(cli->message_ko, sizeof cli->message_ko, "SumatraPDF 설정에 Meok이 넣은 항목이 없습니다.");
            return mk_cli_fail(cli, MK_EXIT_FAILED, "BRIDGE_NOT_ADDED", rc == 0 ? "no entry of Meok's, or no backup copy beside the file (Meok did not add it)" : "the settings file cannot be read or does not look as expected");
        }
        mk_cli_begin_ok(cli, "sumatra-bridge");
        mk_json_kstr(j, "action", "check");
        mk_json_kbool(j, "added_by_meok", 1);
        mk_json_kstr(j, "settings", settings);
        mk_json_end_object(j);
        return MK_EXIT_OK;
    }
    {
        mk_bridge_result r;
        rc = !strcmp(action, "add") ? mk_bridge_add_file(settings, exe, date, &r) : mk_bridge_remove_file(settings, date, &r);
        if (rc != MK_BRIDGE_OK) return fail_with(cli, rc, r.why);
        mk_cli_begin_ok(cli, "sumatra-bridge");
        mk_json_kstr(j, "action", action);
        mk_json_kstr(j, "result", r.what == MK_BRIDGE_INSERTED ? "inserted" : r.what == MK_BRIDGE_PRESENT ? "present" : r.what == MK_BRIDGE_REMOVED ? "removed" : "absent");
        mk_json_kstr(j, "settings", settings);
        mk_json_kstr(j, "backup", r.backup);
        mk_json_end_object(j);
        return MK_EXIT_OK;
    }
}
