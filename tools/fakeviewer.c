/* fakeviewer.c: fakeviewer.exe, a test helper (WP-4.1). It stands in for SumatraPDF in the tests of the hand-back (Ctrl+E, the result dialog's button) and of the
 * print hand-off: Meok is told to use it through the setting SumatraPath, and it appends the command line it was started with, as one line of UTF-8, to
 * `<its own path>.cmdline.txt`, then exits. It shows no window, reads nothing, opens no document and prints nothing. The tests never start the real SumatraPDF;
 * nothing but this file is ever started in its place. It is not shipped. */
#include <windows.h>

#include <stdio.h>
#include <string.h>

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, LPWSTR cmd, int show)
{
    wchar_t self[1040];
    char line[8192];
    int n;
    HANDLE h;
    DWORD done;
    (void)inst; (void)prev; (void)cmd; (void)show;
    if (!GetModuleFileNameW(NULL, self, 1000)) return 2;
    wcscat(self, L".cmdline.txt");
    n = WideCharToMultiByte(CP_UTF8, 0, GetCommandLineW(), -1, line, (int)sizeof line - 2, NULL, NULL);
    if (n <= 0) return 3;
    line[n - 1] = '\n';
    h = CreateFileW(self, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return 4;
    WriteFile(h, line, (DWORD)n, &done, NULL);
    CloseHandle(h);
    return 0;
}
