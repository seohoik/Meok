/* mk_os_fonts.c: the Windows side of the system-font loader (design 5.1): where the fonts are, read-only file mappings,
 * a directory listing, the process memory counters that prove a mapping costs no private bytes, and the loader's lock.
 * UTF-8 outside, UTF-16 inside, like mk_os_win.c. Nothing here knows MuPDF. */
#include <windows.h>
#include <psapi.h>

#include <stdlib.h>
#include <string.h>

#include "mk_fonts.h"

#define MK_MAX_FONT_FILE (512ull * 1024 * 1024)

static wchar_t *widen(const char *u8)
{
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, u8, -1, NULL, 0);
    wchar_t *w;
    if (n <= 0) return NULL;
    w = (wchar_t *)malloc((size_t)n * sizeof *w);
    if (w) MultiByteToWideChar(CP_UTF8, 0, u8, -1, w, n);
    return w;
}

static int narrow_into(const wchar_t *w, char *out, size_t cap)
{
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL);
    if (n <= 0) { if (cap) out[0] = '\0'; return -1; }
    return 0;
}

/* ---------------------------------------------------------------- lock */

static SRWLOCK g_font_lock = SRWLOCK_INIT;          /* static initialiser: usable before any init call, on any thread */

void mk_os_font_lock(void) { AcquireSRWLockExclusive(&g_font_lock); }
void mk_os_font_unlock(void) { ReleaseSRWLockExclusive(&g_font_lock); }

/* ---------------------------------------------------------------- mapping */

int mk_os_map_file(const char *path_utf8, const unsigned char **data, size_t *len)
{
    wchar_t *w = path_utf8 ? widen(path_utf8) : NULL;
    HANDLE f, m;
    LARGE_INTEGER size;
    void *view;
    *data = NULL;
    *len = 0;
    if (!w) return -1;
    /* Share everything: the fonts folder belongs to the system and other programs hold the same files open. */
    f = CreateFileW(w, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                    FILE_ATTRIBUTE_NORMAL, NULL);
    free(w);
    if (f == INVALID_HANDLE_VALUE) return -1;
    if (!GetFileSizeEx(f, &size) || size.QuadPart <= 0 || (unsigned long long)size.QuadPart > MK_MAX_FONT_FILE) { CloseHandle(f); return -1; }
    m = CreateFileMappingW(f, NULL, PAGE_READONLY, 0, 0, NULL);
    if (!m) { CloseHandle(f); return -1; }
    view = MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0);
    CloseHandle(m);                                  /* the view keeps the section alive */
    CloseHandle(f);
    if (!view) return -1;
    *data = (const unsigned char *)view;
    *len = (size_t)size.QuadPart;
    return 0;
}

void mk_os_unmap(const unsigned char *data) { if (data) UnmapViewOfFile(data); }

/* ---------------------------------------------------------------- folders */

void mk_os_font_dirs(char *sys, size_t cap_sys, char *user, size_t cap_user)
{
    wchar_t base[MAX_PATH + 40], local[MAX_PATH + 8];
    UINT n = GetWindowsDirectoryW(base, MAX_PATH);          /* never a hard-coded C: */
    DWORD m;
    if (cap_sys) sys[0] = '\0';
    if (cap_user) user[0] = '\0';
    if (n > 0 && n < MAX_PATH && cap_sys) {
        wcscat(base, L"\\Fonts");
        narrow_into(base, sys, cap_sys);
    }
    m = GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH);
    if (m > 0 && m < MAX_PATH && cap_user) {
        wcscat(local, L"\\Microsoft\\Windows\\Fonts");
        narrow_into(local, user, cap_user);
    }
}

int mk_os_list_dir(const char *dir_utf8, mk_os_dir_fn fn, void *user)
{
    wchar_t *w = widen(dir_utf8), *pat;
    WIN32_FIND_DATAW fd;
    HANDLE h;
    size_t n;
    if (!w) return -1;
    n = wcslen(w);
    pat = (wchar_t *)malloc((n + 3) * sizeof *pat);
    if (!pat) { free(w); return -1; }
    wcscpy(pat, w);
    wcscat(pat, L"\\*");
    free(w);
    h = FindFirstFileExW(pat, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    free(pat);
    if (h == INVALID_HANDLE_VALUE) return -1;
    do {
        char name[1024];
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (narrow_into(fd.cFileName, name, sizeof name) != 0) continue;
        if (!fn(user, name)) break;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return 0;
}

/* ---------------------------------------------------------------- memory */

int mk_os_memory(mk_memcounters *m)
{
    PROCESS_MEMORY_COUNTERS_EX c;
    memset(&c, 0, sizeof c);
    c.cb = sizeof c;
    if (!GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&c, sizeof c)) return -1;
    m->private_bytes = (unsigned long long)c.PrivateUsage;
    m->working_set = (unsigned long long)c.WorkingSetSize;
    return 0;
}
