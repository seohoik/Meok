/* main.c: Meok.exe entry point (design 4.1: one exe, two faces). `--cli` runs the command line (WP-0.2); every other command
 * line starts the window shell (WP-1.13, app/src/frame.c: mk_app_main_utf8), e.g. `Meok.exe file.pdf` or `Meok.exe --selftest-ui`.
 *
 * The same source is linked twice (tools/configure.py): Meok.exe for the GUI subsystem and meok-cli.exe for the console
 * subsystem. In the console image every argument is a command-line argument and the shell is never started; in the GUI
 * image the command line is the command line only when the first argument is `--cli`. */
#include <windows.h>

#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "app.h"
#include "meok_version.h"

static int is_console_image(void)
{
    const unsigned char *base = (const unsigned char *)GetModuleHandleW(NULL);
    const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER *)base;
    const IMAGE_NT_HEADERS64 *nt;
    if (!base || dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
    nt = (const IMAGE_NT_HEADERS64 *)(base + dos->e_lfanew);
    return nt->Signature == IMAGE_NT_SIGNATURE && nt->OptionalHeader.Subsystem == IMAGE_SUBSYSTEM_WINDOWS_CUI;
}

/* A GUI-subsystem process started from an interactive cmd.exe or PowerShell has no standard handles. Attach to the
 * parent's console so the JSON is visible there. When the caller redirected the output (a pipe, as WSL interop and the
 * test runner always do) the handles are valid and nothing is attached. Known Windows behaviour, not verified at an
 * interactive prompt on this PC: a shell does not wait for a GUI-subsystem program, so the prompt may return before
 * the output appears; meok-cli.exe, the console image of the same code, is the exe for typing at a prompt. */
static void attach_parent_console_if_needed(void)
{
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE), out = GetStdHandle(STD_OUTPUT_HANDLE), err = GetStdHandle(STD_ERROR_HANDLE);
    int need_in = !in || in == INVALID_HANDLE_VALUE, need_out = !out || out == INVALID_HANDLE_VALUE,
        need_err = !err || err == INVALID_HANDLE_VALUE;
    if (!need_in && !need_out && !need_err) return;
    if (!AttachConsole(ATTACH_PARENT_PROCESS)) return;           /* no parent console (Explorer): output is dropped */
    if (need_out || need_err) {
        HANDLE h = CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        if (h != INVALID_HANDLE_VALUE) {
            if (need_out) SetStdHandle(STD_OUTPUT_HANDLE, h);
            if (need_err) SetStdHandle(STD_ERROR_HANDLE, h);
        }
    }
    if (need_in) {
        HANDLE h = CreateFileW(L"CONIN$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        if (h != INVALID_HANDLE_VALUE) SetStdHandle(STD_INPUT_HANDLE, h);
    }
}

static char *to_utf8(const wchar_t *w)
{
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    char *s = (char *)malloc((size_t)(n > 0 ? n : 1));
    if (!s) return NULL;
    if (n <= 0 || WideCharToMultiByte(CP_UTF8, 0, w, -1, s, n, NULL, NULL) <= 0) s[0] = '\0';
    return s;
}

/* WP-4.1 (design 10.2): a Meok.exe with a file `meok.portable` beside it keeps its data in `.\data\` and writes nothing under %LOCALAPPDATA%. The window shell decides that in
 * frame.c (mk_app_main_utf8); the command line decides it here, before the first command: its backups of overwritten files (resave --overwrite) go to `.\data\backup` too, not to
 * the profile of the user of the computer. Nothing changes for an installed Meok.exe or for a build folder (no such file there). */
static void portable_data_for_cli(void)
{
    wchar_t exe[520], mark[560], data[560];
    wchar_t *sl;
    char *u;
    DWORD n = GetModuleFileNameW(NULL, exe, 520);
    if (n == 0 || n >= 520) return;
    sl = wcsrchr(exe, L'\\');
    if (!sl) return;
    *sl = 0;
    _snwprintf(mark, 560, L"%ls\\meok.portable", exe);
    if (GetFileAttributesW(mark) == INVALID_FILE_ATTRIBUTES) return;
    _snwprintf(data, 560, L"%ls\\data", exe);
    u = to_utf8(data);
    if (u) { mk_global_init(u); free(u); }
}

int wmain(int argc, wchar_t **argv)
{
    int console = is_console_image(), first = console ? 1 : 0, i, n, rc;
    char **av;

    if (argc >= 2 && _wcsicmp(argv[1], L"--cli") == 0) first = 2;
    if (!first) {                                                 /* the window shell: argv[0] is the program, the rest its options */
        char **sv = (char **)calloc((size_t)argc + 1, sizeof *sv);
        if (!sv) return 125;
        for (i = 0; i < argc; i++) if (!(sv[i] = to_utf8(argv[i]))) return 125;
        return mk_app_main_utf8(argc, sv);
    }
    if (!console) attach_parent_console_if_needed();

    n = 1 + (argc - first);                                       /* program name, then the command and its arguments */
    av = (char **)calloc((size_t)n + 1, sizeof *av);
    if (!av) return 125;
    av[0] = to_utf8(argv[0]);
    for (i = first; i < argc; i++) av[i - first + 1] = to_utf8(argv[i]);
    for (i = 0; i < n; i++) if (!av[i]) return 125;
    portable_data_for_cli();
    rc = mk_cli_main_utf8(n, av);
    return rc;
}
