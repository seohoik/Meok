/* mk_os_rec.c: the few Windows calls the recovery snapshot needs (WP-2.8; mk_recover.c). UTF-8 outside, UTF-16 inside, like mk_os_win.c.
 * No file here reads or writes document content: the callers do that through mk_os_tmp and mk_os_read_all. */
#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_internal.h"

static wchar_t *widen_(const char *u8)
{
    int n;
    wchar_t *w;
    if (!u8) return NULL;
    n = MultiByteToWideChar(CP_UTF8, 0, u8, -1, NULL, 0);
    if (n <= 0) return NULL;
    w = (wchar_t *)malloc((size_t)n * sizeof *w);
    if (w && MultiByteToWideChar(CP_UTF8, 0, u8, -1, w, n) <= 0) { free(w); return NULL; }
    return w;
}

static char *narrow_(const wchar_t *w)
{
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    char *u;
    if (n <= 0) return NULL;
    u = (char *)malloc((size_t)n);
    if (u && WideCharToMultiByte(CP_UTF8, 0, w, -1, u, n, NULL, NULL) <= 0) { free(u); return NULL; }
    return u;
}

/* The form a W API takes for long names (as mk_os_win.c's wapi): the \\?\ prefix from 240 characters. */
static wchar_t *api_(const wchar_t *full)
{
    size_t n = wcslen(full), skip = 0, k;
    const wchar_t *pre = L"";
    wchar_t *out;
    if (n >= 240 && wcsncmp(full, L"\\\\?\\", 4) != 0 && wcsncmp(full, L"\\\\.\\", 4) != 0) {
        if (full[0] == L'\\' && full[1] == L'\\') { pre = L"\\\\?\\UNC\\"; skip = 2; }
        else pre = L"\\\\?\\";
    }
    k = wcslen(pre);
    out = (wchar_t *)malloc((k + n - skip + 1) * sizeof *out);
    if (!out) return NULL;
    wcscpy(out, pre);
    wcscpy(out + k, full + skip);
    return out;
}

static wchar_t *full_(const char *u8)
{
    wchar_t *in = widen_(u8), *out;
    DWORD n;
    if (!in || !in[0]) { free(in); return NULL; }
    n = GetFullPathNameW(in, 0, NULL, NULL);
    if (n == 0) { free(in); return NULL; }
    out = (wchar_t *)malloc((size_t)n * sizeof *out);
    if (out && (GetFullPathNameW(in, n, out, NULL) == 0 || out[0] == L'\0')) { free(out); out = NULL; }
    free(in);
    return out;
}

int mk_os_path_key(const char *path_utf8, char *out, size_t cap)
{
    wchar_t *f = full_(path_utf8);
    wchar_t low[2200];
    char *u;
    int rc = -1, n;
    if (!f) return -1;
    n = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, f, -1, low, 2200, NULL, NULL, 0);
    if (n > 0) {
        u = narrow_(low);
        if (u && strlen(u) < cap) { memcpy(out, u, strlen(u) + 1); rc = 0; }
        free(u);
    }
    free(f);
    return rc;
}

unsigned long long mk_os_utc_ft(void)
{
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    return ((unsigned long long)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
}

static unsigned long long proc_start(HANDLE h)
{
    FILETIME c, e, k, u;
    if (!GetProcessTimes(h, &c, &e, &k, &u)) return 0;
    return ((unsigned long long)c.dwHighDateTime << 32) | c.dwLowDateTime;
}

unsigned long long mk_os_proc_start_ft(void) { return proc_start(GetCurrentProcess()); }

int mk_os_proc_alive(unsigned pid, unsigned long long start_ft)
{
    HANDLE h;
    DWORD code = 0;
    int alive = 0;
    if (pid == 0) return 0;
    h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return GetLastError() == ERROR_ACCESS_DENIED;                /* it exists, we may not look at it: count it as alive */
    if (GetExitCodeProcess(h, &code) && code == STILL_ACTIVE) alive = (start_ft == 0 || proc_start(h) == start_ft);
    CloseHandle(h);
    return alive;
}

int mk_os_file_stat(const char *path_utf8, unsigned long long *size, unsigned long long *mtime_ft)
{
    wchar_t *f = full_(path_utf8), *a;
    WIN32_FILE_ATTRIBUTE_DATA d;
    int rc = -1;
    if (!f) return -1;
    a = api_(f);
    free(f);
    if (!a) return -1;
    if (GetFileAttributesExW(a, GetFileExInfoStandard, &d) && !(d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
        if (size) *size = ((unsigned long long)d.nFileSizeHigh << 32) | d.nFileSizeLow;
        if (mtime_ft) *mtime_ft = ((unsigned long long)d.ftLastWriteTime.dwHighDateTime << 32) | d.ftLastWriteTime.dwLowDateTime;
        rc = 0;
    }
    free(a);
    return rc;
}

int mk_os_list_files(const char *dir_utf8, mk_os_dirent_fn fn, void *user)
{
    wchar_t *f = full_(dir_utf8), *a, *pat;
    WIN32_FIND_DATAW fd;
    HANDLE h;
    int n = 0;
    size_t len;
    if (!f) return -1;
    a = api_(f);
    free(f);
    if (!a) return -1;
    len = wcslen(a) + 4;
    pat = (wchar_t *)malloc(len * sizeof *pat);
    if (!pat) { free(a); return -1; }
    swprintf(pat, len, L"%ls\\*", a);
    free(a);
    h = FindFirstFileW(pat, &fd);
    free(pat);
    if (h == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND ? 0 : -1;
    do {
        char *name;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        name = narrow_(fd.cFileName);
        if (!name) continue;
        fn(user, name, ((unsigned long long)fd.nFileSizeHigh << 32) | fd.nFileSizeLow,
           ((unsigned long long)fd.ftLastWriteTime.dwHighDateTime << 32) | fd.ftLastWriteTime.dwLowDateTime);
        free(name);
        n++;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return n;
}

void mk_os_ft_iso(unsigned long long ft, char *out, size_t cap)
{
    FILETIME f;
    SYSTEMTIME st;
    f.dwLowDateTime = (DWORD)(ft & 0xFFFFFFFFu);
    f.dwHighDateTime = (DWORD)(ft >> 32);
    if (!FileTimeToSystemTime(&f, &st)) { snprintf(out, cap, "?"); return; }
    snprintf(out, cap, "%04u-%02u-%02uT%02u:%02u:%02uZ", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
}
