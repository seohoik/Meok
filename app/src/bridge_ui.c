/* bridge_ui.c: the shell's side of the SumatraPDF bridge, the print hand-off and the About box (WP-4.1; design 10.3, 5.12; carried items C32, C39).
 *
 *   Ctrl+E and the result dialog's "SumatraPDF에서 열기"   `SumatraPDF.exe "<file>" -page <n>`   (CMD_VIEW_SUMATRA; hidden when SumatraPDF is not found)
 *   Ctrl+P                                                `SumatraPDF.exe -print-dialog "<file>"`, else the shell's `print` verb   (CMD_PRINT)
 *   Settings > "SumatraPDF에서 Ctrl+E로 열기 설정"        the helper of core/src/mk_bridge.c on SumatraPDF's settings file
 *   Help > About                                          the licence, where the source is
 *
 * Where SumatraPDF is (core/src/mk_bridge.c, mk_sumatra_pick): the setting SumatraPath, then %LOCALAPPDATA%\SumatraPDF\SumatraPDF.exe, then the App Paths key (read
 * only: Meok writes nothing to the registry). In a self-test run (`--selftest-ui`) only the setting is looked at, so a script can give a fake program and the real
 * SumatraPDF is neither looked for nor started; the shell's `print` verb is never called there (the call is counted and its target kept instead), and the Settings
 * button works on the settings file a script names (`bridge-settings-file`), never on the real one. The result of the search is kept; `bridge_sumatra_reset` forgets it
 * (the settings dialog closing, a script changing the setting). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "app.h"
#include "dialogs.h"
#include "history.h"
#include "annot_ui.h"
#include "meok/bridge.h"
#include "bridge_ui.h"
#include "meok_version.h"

#include <shellapi.h>

#define MAX_LOG 12

static struct {
    int      checked;
    char     exe[1040];                      /* UTF-8 path of SumatraPDF.exe, "" when none */
    char     source[16];
    struct { char kind[10]; char cmd[1200]; int started; } lg[MAX_LOG];
    int      nlog, n_open, n_print, n_verb, n_settings, n_about;
    char     verb_file[1040];
    char     test_settings[1040];            /* a script's synthetic settings file */
    char     last[600];                      /* what the last Settings button said, UTF-8 */
} br;

static void log_add(const char *kind, const char *cmd, int started)
{
    int i;
    if (br.nlog == MAX_LOG) { memmove(&br.lg[0], &br.lg[1], (MAX_LOG - 1) * sizeof br.lg[0]); i = MAX_LOG - 1; }
    else i = br.nlog++;
    snprintf(br.lg[i].kind, sizeof br.lg[i].kind, "%s", kind);
    snprintf(br.lg[i].cmd, sizeof br.lg[i].cmd, "%s", cmd);
    br.lg[i].started = started;
}

/* ------------------------------------------------------------------ finding SumatraPDF (the real environment: never called with the real values by a test) */

static int reg_apppath(HKEY root, char *out, size_t cap)
{
    wchar_t v[1040];
    DWORD sz = (DWORD)sizeof v, type = 0;
    char *u;
    LONG rc = RegGetValueW(root, L"Software\\Microsoft\\Windows\\CurrentVersion\\App Paths\\SumatraPDF.exe", NULL, RRF_RT_REG_SZ, &type, v, &sz);
    if (rc != ERROR_SUCCESS) return 0;
    u = app_w_to_utf8(v);
    if (u && strlen(u) < cap) { strcpy(out, u); free(u); return 1; }
    free(u);
    return 0;
}

static void find_now(void)
{
    char setting[1040] = "", local[1000] = "", app[1040], pick[1040];
    const char *src = "";
    br.exe[0] = br.source[0] = 0;
    settings_get("SumatraPath", setting, sizeof setting);
    if (!st_active()) {                                                          /* a self-test never looks at the real machine */
        wchar_t w[520];
        DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", w, 500);
        if (n > 0 && n < 500) { char *u = app_w_to_utf8(w); if (u && strlen(u) < sizeof local) strcpy(local, u); free(u); }
    }
    if (mk_sumatra_pick(setting, local, NULL, pick, sizeof pick, &src)) { snprintf(br.exe, sizeof br.exe, "%s", pick); snprintf(br.source, sizeof br.source, "%s", src); }
    else if (!st_active()) {
        if (reg_apppath(HKEY_CURRENT_USER, app, sizeof app) && mk_sumatra_pick(NULL, NULL, app, pick, sizeof pick, &src)) { snprintf(br.exe, sizeof br.exe, "%s", pick); snprintf(br.source, sizeof br.source, "apppaths"); }
        else if (reg_apppath(HKEY_LOCAL_MACHINE, app, sizeof app) && mk_sumatra_pick(NULL, NULL, app, pick, sizeof pick, &src)) { snprintf(br.exe, sizeof br.exe, "%s", pick); snprintf(br.source, sizeof br.source, "apppaths"); }
    }
    br.checked = 1;
}

void bridge_sumatra_reset(void) { br.checked = 0; }

const char *bridge_sumatra_path(void)
{
    if (!br.checked) find_now();
    return br.exe;
}

int bridge_en_view(void) { return canvas_state() == 2 && bridge_sumatra_path()[0]; }
int bridge_en_print(void) { return canvas_state() == 2; }

static int spawn(const char *exe_u8, const char *cmd_u8)
{
    wchar_t *exe = app_utf8_to_w(exe_u8), *cmd = app_utf8_to_w(cmd_u8);
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    BOOL ok = FALSE;
    if (exe && cmd) {
        memset(&si, 0, sizeof si);
        si.cb = sizeof si;
        ok = CreateProcessW(exe, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi);
        if (ok) { CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
    }
    free(exe); free(cmd);
    return ok != 0;
}

static void say(const wchar_t *ko, const wchar_t *en) { frame_notice(ui_is_ko() ? ko : en); }

/* Hands a file to SumatraPDF at a page. 1 when SumatraPDF was started. */
int bridge_open_in_sumatra(const wchar_t *file, int page)
{
    char cmd[1200], *f;
    int ok;
    if (!bridge_sumatra_path()[0] || !file || !file[0]) return 0;
    f = app_w_to_utf8(file);
    if (!f || !mk_sumatra_open_cmdline(br.exe, f, page, cmd, sizeof cmd)) { free(f); return 0; }
    free(f);
    ok = spawn(br.exe, cmd);
    br.n_open++;
    log_add("open", cmd, ok);
    if (ok) say(L"SumatraPDF에서 열었습니다.", L"Opened in SumatraPDF."); else say(L"SumatraPDF를 시작하지 못했습니다. 설정에서 SumatraPDF 경로를 확인하세요.", L"SumatraPDF could not be started. Check its path in Settings.");
    return ok;
}

void bridge_view_cmd(void)                      /* CMD_VIEW_SUMATRA */
{
    if (canvas_state() != 2 || frame_edits_first(GO_CMD, NULL, CMD_VIEW_SUMATRA, 0)) return;         /* 1.1: a text that is still open is not in the file either */
    if (annot_dirty() || org_dirty()) frame_notice(ui_is_ko() ? L"저장하지 않은 변경 사항은 SumatraPDF에 보이지 않습니다. SumatraPDF를 엽니다." : L"Unsaved changes are not shown in SumatraPDF. Opening it.");
    bridge_open_in_sumatra(frame_path(), canvas_page());
}

void bridge_print_cmd(void)                     /* CMD_PRINT: the saved file is printed; the changes that are not saved are not (design 5.12 saves first: see the build note) */
{
    char cmd[1200], *f;
    if (canvas_state() != 2 || frame_edits_first(GO_CMD, NULL, CMD_PRINT, 0)) return;
    if (annot_dirty() || org_dirty()) { err_show("UNSAVED", "", NULL, ERR_STATUS); return; }
    f = app_w_to_utf8(frame_path());
    if (!f) return;
    if (bridge_sumatra_path()[0] && mk_sumatra_print_cmdline(br.exe, f, cmd, sizeof cmd)) {
        int ok = spawn(br.exe, cmd);
        br.n_print++;
        log_add("print", cmd, ok);
        if (ok) say(L"SumatraPDF의 인쇄 창을 열었습니다.", L"Opened SumatraPDF's print dialog."); else say(L"SumatraPDF를 시작하지 못했습니다. 설정에서 SumatraPDF 경로를 확인하세요.", L"SumatraPDF could not be started. Check its path in Settings.");
    } else {
        br.n_verb++;
        snprintf(br.verb_file, sizeof br.verb_file, "%s", f);
        log_add("verb", f, 0);
        if (st_active()) { /* a self-test never sends anything to a printer or to the shell's print verb: the call is only counted */ }
        else {
            int ok;
            /* the print verb of a PDF program such as Acrobat prints at once on the default printer, with no dialog: the person is asked first (the self-test never gets here) */
            if (MessageBoxW(frame_hwnd(), ui_is_ko() ? L"SumatraPDF를 찾지 못했습니다. Windows의 기본 PDF 프로그램으로 인쇄를 요청합니다. 그 프로그램에 따라 대화 상자 없이 기본 프린터로 바로 인쇄될 수 있습니다. 계속할까요?"
                                                    : L"SumatraPDF was not found. Windows will be asked to print with the default PDF program, which may print at once on the default printer without a dialog. Continue?",
                            L"Meok", MB_YESNO | MB_ICONQUESTION) != IDYES) { free(f); return; }
            ok = (INT_PTR)ShellExecuteW(frame_hwnd(), L"print", frame_path(), NULL, NULL, SW_SHOWNORMAL) > 32;
            br.lg[br.nlog - 1].started = ok;
            if (ok) say(L"Windows의 기본 프로그램으로 인쇄를 요청했습니다.", L"Asked Windows to print with the default program.");
            else say(L"인쇄할 프로그램을 찾지 못했습니다. PDF 프로그램을 설치하거나 SumatraPDF 경로를 설정하세요.", L"No program was found to print. Install a PDF program or set the SumatraPDF path in Settings.");
        }
    }
    free(f);
}

/* ------------------------------------------------------------------ the Settings button */

static void manual_steps(const char *why_u8, const char *exe_u8, wchar_t *out, size_t cap)
{
    char entry[1700] = "", e2[1800];
    wchar_t *we, *ww = app_utf8_to_w(why_u8 ? why_u8 : "");
    size_t i, k = 0;
    mk_bridge_entry_text(exe_u8, "\n", entry, sizeof entry);
    for (i = 0; entry[i] && k + 2 < sizeof e2; i++) { if (entry[i] == '\n') e2[k++] = '\r'; e2[k++] = entry[i]; }
    e2[k] = 0;
    we = app_utf8_to_w(e2);
    if (ui_is_ko())
        _snwprintf(out, cap, L"SumatraPDF의 설정 파일을 자동으로 바꾸지 못했습니다. 아무것도 바꾸지 않았습니다.\r\n(%ls)\r\n\r\n직접 하려면:\r\n1. SumatraPDF에서 설정 > 고급 옵션을 엽니다. 설정 파일(SumatraPDF-settings.txt)이 편집기로 열립니다.\r\n"
                        L"2. 비어 있는 ExternalViewers [ ] 부분을 아래 내용으로 바꾸고 저장합니다.\r\n3. SumatraPDF는 저장하면 바로 적용합니다. 그 뒤 Ctrl+E를 누르면 같은 쪽이 Meok에서 열립니다.\r\n\r\nExternalViewers [\r\n%ls]\r\n", ww ? ww : L"", we ? we : L"");
    else
        _snwprintf(out, cap, L"SumatraPDF's settings file could not be changed automatically. Nothing was changed.\r\n(%ls)\r\n\r\nTo do it by hand:\r\n1. In SumatraPDF open Settings > Advanced Options. The settings file (SumatraPDF-settings.txt) opens in a text editor.\r\n"
                        L"2. Replace the empty ExternalViewers [ ] block with the text below and save.\r\n3. SumatraPDF applies the change on save. Then Ctrl+E opens the same page in Meok.\r\n\r\nExternalViewers [\r\n%ls]\r\n", ww ? ww : L"", we ? we : L"");
    free(we); free(ww);
}

void bridge_settings_run(void)                  /* the button of the settings dialog */
{
    char path[1100] = "", exe[1040] = "";
    wchar_t msg[1400];
    mk_bridge_result r;
    int rc;
    char *u;
    br.n_settings++;
    mk_bridge_meok_exe(exe, sizeof exe);                       /* Meok.exe in the folder this program runs from (the development host runs meokdev.dll from the folder of Meok.exe too) */
    if (st_active()) snprintf(path, sizeof path, "%s", br.test_settings);        /* a script names a synthetic file; without one there is nothing to change */
    else if (mk_bridge_default_settings_path(path, sizeof path) != 0) path[0] = 0;
    if (!path[0]) { memset(&r, 0, sizeof r); snprintf(r.why, sizeof r.why, "SumatraPDF's settings file is not known"); rc = MK_BRIDGE_NOT_FOUND; }
    else rc = mk_bridge_add_file(path, exe, NULL, &r);
    if (rc == MK_BRIDGE_OK) {
        wchar_t *wb = app_utf8_to_w(r.backup), *name = wb ? wcsrchr(wb, L'\\') : NULL;
        if (r.what == MK_BRIDGE_INSERTED) _snwprintf(msg, 1400, ui_is_ko() ? L"SumatraPDF 설정에 Meok 항목을 넣었습니다. 이제 SumatraPDF에서 Ctrl+E를 누르면 Meok이 열립니다. 원래 파일은 %ls 로 남겼습니다." : L"Meok's entry is in SumatraPDF's settings. Ctrl+E in SumatraPDF now opens Meok. The original is kept as %ls.", name ? name + 1 : (wb ? wb : L""));
        else _snwprintf(msg, 1400, ui_is_ko() ? L"SumatraPDF 설정에 이미 Meok 항목이 있습니다. 아무것도 바꾸지 않았습니다." : L"SumatraPDF's settings already have an entry for Meok. Nothing was changed.");
        free(wb);
        dlg_message(msg, 0);
        u = app_w_to_utf8(msg);
    } else {
        manual_steps(r.why, exe, msg, 1400);
        u = app_w_to_utf8(msg);
        dlg_sheet(ui_is_ko() ? L"SumatraPDF에서 Ctrl+E로 열기 설정" : L"Open from SumatraPDF with Ctrl+E", msg);
    }
    snprintf(br.last, sizeof br.last, "%s", u ? u : "");
    free(u);
}

/* ------------------------------------------------------------------ About */

void bridge_about(void)
{
    wchar_t t[3200], dir[520] = L"", ver[32];
    wchar_t *sl;
    br.n_about++;
    GetModuleFileNameW(NULL, dir, 520);
    sl = wcsrchr(dir, L'\\');
    if (sl) *sl = 0;
    MultiByteToWideChar(CP_UTF8, 0, MK_VERSION_STR, -1, ver, 32);
    if (ui_is_ko())
        _snwprintf(t, 3200,
                   L"Meok %ls\r\n가볍게 쓰는 PDF 편집기: 보기, 가림, 주석, 쪽 정리, 도장.\r\n\r\n"
                   L"Copyright (C) 2026 the Meok author\r\nMuPDF is Copyright (C) 2006-2026 Artifex Software, Inc.\r\n\r\n"                     /* WP-4.9 (R8): AGPL 5(d), the copyright notices of the interface */
                   L"라이선스: GNU Affero 일반 공중 사용 허가서 3판 이상(AGPL-3.0-or-later). 이 프로그램에는 어떤 보증도 없습니다.\r\n\r\n"
                   L"소스 코드: 소스 코드는 설치 파일 옆에 함께 배포하는 Meok-source-%ls.zip 파일이며, AGPL-3.0에 따릅니다.\r\n\r\n"         /* decision of the lead (C148): the zip lies beside the installer; no web address in the program */
                   L"라이선스 전문과 제3자 고지: %ls\\LICENSES\r\n\r\n"
                   L"This software is based in part on the work of the Independent JPEG Group.\r\n"
                   L"Portions of this software are copyright \u00a9 2026 The FreeType Project (https://freetype.org).  All rights reserved. FreeType은 FreeType Project License(FTL)로 씁니다.\r\n\r\n"
                   L"들어 있는 구성요소: MuPDF 1.28.7(Artifex Software, AGPL-3.0), FreeType, jbig2dec, Little CMS, libjpeg, OpenJPEG, zlib, URW++ 기본 글꼴(Nimbus, SIL OFL), Adobe CMap, UCDN, mingw-w64 실행 라이브러리와 LLVM compiler-rt. 그 밖의 소스 안 고지(암호, 아이콘, 숫자 변환 등)와 자세한 내용은 LICENSES 폴더에 있습니다.\r\n",
                   ver, ver, dir);
    else
        _snwprintf(t, 3200,
                   L"Meok %ls\r\nA light PDF editor: view, redact, annotate, organise pages, stamp.\r\n\r\n"
                   L"Copyright (C) 2026 the Meok author\r\nMuPDF is Copyright (C) 2006-2026 Artifex Software, Inc.\r\n\r\n"
                   L"Licence: GNU Affero General Public License, version 3 or later (AGPL-3.0-or-later). There is no warranty.\r\n\r\n"
                   L"Source code: the source code is the file Meok-source-%ls.zip, distributed beside the installer, under AGPL-3.0.\r\n\r\n"
                   L"Full licence texts and third-party notices: %ls\\LICENSES\r\n\r\n"
                   L"This software is based in part on the work of the Independent JPEG Group.\r\n"
                   L"Portions of this software are copyright \u00a9 2026 The FreeType Project (https://freetype.org).  All rights reserved. FreeType is used under the FreeType Project License (FTL).\r\n\r\n"
                   L"Components: MuPDF 1.28.7 (Artifex Software, AGPL-3.0), FreeType, jbig2dec, Little CMS, libjpeg, OpenJPEG, zlib, the URW++ base fonts (Nimbus, SIL OFL), Adobe CMap tables, UCDN, the mingw-w64 runtime and LLVM compiler-rt. Other notices inside the sources (ciphers, icons, number conversion) and the details are in the LICENSES folder.\r\n",
                   ver, ver, dir);
    dlg_sheet(ui_is_ko() ? L"Meok 정보" : L"About Meok", t);
}

/* ------------------------------------------------------------------ self-test */

void bridge_dump(mk_json_out *j)
{
    int i;
    mk_json_begin_object(j);
    mk_json_kstr(j, "sumatra", br.exe);
    mk_json_kstr(j, "source", br.source);
    mk_json_kint(j, "opens", br.n_open);
    mk_json_kint(j, "prints", br.n_print);
    mk_json_kint(j, "print_verb_calls", br.n_verb);
    mk_json_kint(j, "settings_runs", br.n_settings);
    mk_json_kint(j, "about_opens", br.n_about);
    mk_json_kstr(j, "verb_file", br.verb_file);
    mk_json_kstr(j, "last_message", br.last);
    mk_json_key(j, "launches");
    mk_json_begin_array(j);
    for (i = 0; i < br.nlog; i++) {
        mk_json_begin_object(j);
        mk_json_kstr(j, "kind", br.lg[i].kind);
        mk_json_kstr(j, "cmdline", br.lg[i].cmd);
        mk_json_kbool(j, "started", br.lg[i].started);
        mk_json_end_object(j);
    }
    mk_json_end_array(j);
    mk_json_end_object(j);
}

/* 0 not mine, 1 done, -1 failed (err says why) */
int bridge_selftest(char **t, int n, char *err, size_t cap)
{
    const char *c = t[0];
    if (!strcmp(c, "bridge-settings-file") && n >= 2) {                      /* the synthetic settings file the Settings button works on */
        wchar_t p[1040];
        char *u;
        st_resolve(t[1], p, 1040);
        u = app_w_to_utf8(p);
        snprintf(br.test_settings, sizeof br.test_settings, "%s", u ? u : "");
        free(u);
        return 1;
    }
    if (!strcmp(c, "assert-sumatra") && n >= 2) {                           /* found | none */
        int want = !strcmp(t[1], "found");
        if ((bridge_sumatra_path()[0] != 0) != want) { snprintf(err, cap, "SumatraPDF is %s (%s), want %s", bridge_sumatra_path()[0] ? "found" : "not found", br.exe, t[1]); return -1; }
        return 1;
    }
    if (!strcmp(c, "assert-bridge") && n >= 3) {                            /* assert-bridge <opens|prints|verbs|settings|about> <n> */
        int got = !strcmp(t[1], "opens") ? br.n_open : !strcmp(t[1], "prints") ? br.n_print : !strcmp(t[1], "verbs") ? br.n_verb : !strcmp(t[1], "settings") ? br.n_settings : !strcmp(t[1], "about") ? br.n_about : -1;
        if (got < 0) { snprintf(err, cap, "unknown counter %s", t[1]); return -1; }
        if (got != atoi(t[2])) { snprintf(err, cap, "bridge %s is %d, want %s", t[1], got, t[2]); return -1; }
        return 1;
    }
    if (!strcmp(c, "assert-bridge-cmdline") && n >= 3) {                    /* assert-bridge-cmdline <open|print> "text the last such command line contains" */
        int i;
        for (i = br.nlog - 1; i >= 0; i--) if (!strcmp(br.lg[i].kind, t[1])) break;
        if (i < 0) { snprintf(err, cap, "no %s command line was built", t[1]); return -1; }
        if (!strstr(br.lg[i].cmd, t[2])) { snprintf(err, cap, "the last %s command line is %s, want it to contain %s", t[1], br.lg[i].cmd, t[2]); return -1; }
        return 1;
    }
    if (!strcmp(c, "assert-bridge-message") && n >= 2) {
        if (!strstr(br.last, t[1])) { snprintf(err, cap, "the Settings button said \"%s\", want it to contain \"%s\"", br.last, t[1]); return -1; }
        return 1;
    }
    return 0;
}
