/* lockhold.c: lockhold.exe, a test helper (WP-2.4, design 8.x robustness tests). It holds a file open the way another program does, so that a test can
 * save over, open or replace a file that "another process" has locked. It is a separate process on purpose: the self-test switches inside Meok
 * (`--test-hold-target`, the script command `lock-file`) lock from inside the process under test.
 *
 *   lockhold <file> [--share none|read] [--wait-file F] [--ready-file F] [--release-file F] [--seconds N]
 *
 *   --share none   (default) the file is opened for reading and writing with no sharing: nothing else can open it, read it, rename it or delete it
 *   --share read   other programs may read it but not write, rename or delete it (what a viewer holds)
 *   --wait-file F  wait until F exists before locking (the test's signal that the document under test is open)
 *   --ready-file F create F once the lock is held (the test's signal that it may go on)
 *   --release-file F  let go as soon as F exists
 * It also lets go when its standard input is closed (the test that started it is gone) and after --seconds (default 120), so a lost test can not leave a
 * file locked. It prints one line when the lock is held: `lockhold: locked pid=<pid> exe=<path>`; the test kills nothing but this process, by that pid.
 * Exit codes: 0 released, 2 usage, 3 the file could not be opened (the Windows error is printed), 4 timed out waiting for --wait-file. */
#include <windows.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

static void say(const char *fmt, ...)
{
    char line[2400];
    va_list ap;
    int n;
    DWORD done;
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    va_start(ap, fmt);
    n = vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (n > 0 && h && h != INVALID_HANDLE_VALUE) { WriteFile(h, line, (DWORD)n, &done, NULL); FlushFileBuffers(h); }
}

static int exists(const wchar_t *p) { return p && GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES; }

static int stdin_closed(void)
{
    HANDLE h = GetStdHandle(STD_INPUT_HANDLE);
    DWORD avail = 0;
    if (!h || h == INVALID_HANDLE_VALUE) return 0;
    if (GetFileType(h) != FILE_TYPE_PIPE) return 0;
    return !PeekNamedPipe(h, NULL, 0, NULL, &avail, NULL) && GetLastError() == ERROR_BROKEN_PIPE;
}

int wmain(int argc, wchar_t **argv)
{
    const wchar_t *file = NULL, *wait_f = NULL, *ready_f = NULL, *release_f = NULL;
    int share_read = 0, seconds = 120, i;
    ULONGLONG t0 = GetTickCount64();
    HANDLE h;
    wchar_t exe[MAX_PATH * 2];
    char exe8[MAX_PATH * 6] = "";
    for (i = 1; i < argc; i++) {
        if (!wcscmp(argv[i], L"--share") && i + 1 < argc) share_read = !wcscmp(argv[++i], L"read");
        else if (!wcscmp(argv[i], L"--wait-file") && i + 1 < argc) wait_f = argv[++i];
        else if (!wcscmp(argv[i], L"--ready-file") && i + 1 < argc) ready_f = argv[++i];
        else if (!wcscmp(argv[i], L"--release-file") && i + 1 < argc) release_f = argv[++i];
        else if (!wcscmp(argv[i], L"--seconds") && i + 1 < argc) seconds = _wtoi(argv[++i]);
        else if (argv[i][0] != L'-' && !file) file = argv[i];
        else { say("usage: lockhold <file> [--share none|read] [--wait-file F] [--ready-file F] [--release-file F] [--seconds N]\n"); return 2; }
    }
    if (!file || seconds < 1) { say("usage: lockhold <file> [--share none|read] [--wait-file F] [--ready-file F] [--release-file F] [--seconds N]\n"); return 2; }
    while (wait_f && !exists(wait_f)) {
        if (GetTickCount64() - t0 > (ULONGLONG)seconds * 1000u || stdin_closed()) return 4;
        Sleep(20);
    }
    h = CreateFileW(file, GENERIC_READ | GENERIC_WRITE, share_read ? FILE_SHARE_READ : 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) { say("lockhold: cannot open the file (Windows error %lu)\n", GetLastError()); return 3; }
    if (GetModuleFileNameW(NULL, exe, (DWORD)(sizeof exe / sizeof exe[0])) > 0) WideCharToMultiByte(CP_UTF8, 0, exe, -1, exe8, (int)sizeof exe8, NULL, NULL);
    if (ready_f) {
        HANDLE r = CreateFileW(ready_f, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (r != INVALID_HANDLE_VALUE) CloseHandle(r);
    }
    say("lockhold: locked pid=%lu exe=%s\n", GetCurrentProcessId(), exe8);
    while (GetTickCount64() - t0 <= (ULONGLONG)seconds * 1000u && !(release_f && exists(release_f)) && !stdin_closed()) Sleep(20);
    CloseHandle(h);
    return 0;
}
