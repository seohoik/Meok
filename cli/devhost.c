/* devhost.c: meok-devhost.exe, the development test host (docs/build-notes.md, WP-0.2; never shipped).
 *
 * Why it exists: the tests start one small console exe that stays the same from build to build, and everything that
 * changes sits in a DLL beside it. The exe converts its wide command line to UTF-8, loads
 * meokdev.dll from its own folder (the core library plus the command line, rebuilt freely), calls its one export and
 * returns that function's exit code. Keep this file and its flags (tools/configure.py, dev_cflags) stable, so that
 * the exe stays byte for byte the same.
 *
 * Exit codes besides the command's own: 126 DLL missing or not loadable, 127 export missing, 125 out of memory. */
#include <windows.h>

#include <stdlib.h>

typedef int (*mk_main_fn)(int argc, char **argv);

static void say(const char *msg)
{
    HANDLE h = GetStdHandle(STD_ERROR_HANDLE);
    DWORD done;
    if (h && h != INVALID_HANDLE_VALUE) WriteFile(h, msg, (DWORD)lstrlenA(msg), &done, NULL);
}

static void say_code(const char *msg, DWORD code)
{
    char num[16];
    int i = 15;
    num[i] = '\0';
    do { num[--i] = (char)('0' + code % 10); code /= 10; } while (code && i > 0);
    say(msg);
    say(num);
    say(")\n");
}

int wmain(int argc, wchar_t **argv)
{
    wchar_t *path = (wchar_t *)LocalAlloc(LMEM_FIXED, 32768 * sizeof(wchar_t));
    char **av;
    HMODULE dll;
    mk_main_fn fn;
    DWORD n;
    wchar_t *slash;
    int i, rc;

    if (!path) return 125;
    n = GetModuleFileNameW(NULL, path, 32768 - 16);
    if (n == 0 || n >= 32768 - 16) { say("meok-devhost: cannot get own path\n"); return 126; }
    slash = path + n;
    while (slash > path && slash[-1] != L'\\') slash--;
    lstrcpyW(slash, L"meokdev.dll");
    dll = LoadLibraryExW(path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!dll) { say_code("meok-devhost: cannot load meokdev.dll next to the executable (Windows error ", GetLastError()); return 126; }
    fn = (mk_main_fn)(void *)GetProcAddress(dll, "mk_cli_main_utf8");
    if (!fn) { say("meok-devhost: meokdev.dll has no export mk_cli_main_utf8\n"); return 127; }

    av = (char **)LocalAlloc(LMEM_FIXED, ((size_t)argc + 1) * sizeof *av);
    if (!av) return 125;
    for (i = 0; i < argc; i++) {
        int len = WideCharToMultiByte(CP_UTF8, 0, argv[i], -1, NULL, 0, NULL, NULL);
        av[i] = (char *)LocalAlloc(LMEM_FIXED, (size_t)(len > 0 ? len : 1));
        if (!av[i]) return 125;
        if (len <= 0 || WideCharToMultiByte(CP_UTF8, 0, argv[i], -1, av[i], len, NULL, NULL) <= 0) av[i][0] = '\0';
    }
    av[argc] = NULL;
    rc = fn(argc, av);
    return rc;
}
