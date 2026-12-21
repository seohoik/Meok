/* mk_os_win.c: the Windows shim (design 4.4). UTF-8 outside, UTF-16 and W APIs inside; no C runtime stdio, so
 * output bytes are never translated. WP-0.2 holds only what the CLI needs: standard I/O, whole-file read and the
 * Control Flow Guard facts. Later work packages add paths, durable writes and fonts here. */
#include <windows.h>
#include <aclapi.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_internal.h"

/* ---------------------------------------------------------------- standard output and error */

static int write_all(HANDLE h, const char *p, size_t n)
{
    while (n) {
        DWORD chunk = n > 0x10000 ? 0x10000 : (DWORD)n, done = 0;
        if (!WriteFile(h, p, chunk, &done, NULL) || done == 0) return -1;
        p += done;
        n -= done;
    }
    return 0;
}

int mk_os_write(int fd, const char *bytes, size_t n)
{
    HANDLE h = GetStdHandle(fd == 2 ? STD_ERROR_HANDLE : STD_OUTPUT_HANDLE);
    DWORD mode;
    if (h == NULL || h == INVALID_HANDLE_VALUE) return 0;        /* GUI process with nothing attached */
    if (n == 0) return 0;
    if (GetConsoleMode(h, &mode)) {                              /* interactive console: UTF-16 so Hangul displays */
        while (n) {
            size_t take = n > 4096 ? 4096 : n;
            wchar_t wide[4096 + 4];
            int wn;
            DWORD done = 0;
            /* do not cut a multi-byte sequence in half */
            while (take < n && take > 0 && ((unsigned char)bytes[take] & 0xC0) == 0x80) take--;
            wn = MultiByteToWideChar(CP_UTF8, 0, bytes, (int)take, wide, 4096 + 4);
            if (wn <= 0) return -1;
            if (!WriteConsoleW(h, wide, (DWORD)wn, &done, NULL)) return -1;
            bytes += take;
            n -= take;
        }
        return 0;
    }
    return write_all(h, bytes, n);
}

/* ---------------------------------------------------------------- whole-file read */

#define MK_MAX_READ (64u * 1024u * 1024u)

static void set_err(char *err, size_t cap, const char *what, DWORD code)
{
    if (err && cap) snprintf(err, cap, "%s (Windows error %lu)", what, (unsigned long)code);
}

int mk_os_read_file(const char *path_utf8, char **data, size_t *len, char *err, size_t errcap)
{
    HANDLE h;
    char *buf = NULL;
    size_t cap = 0, used = 0;
    int is_stdin = path_utf8 && strcmp(path_utf8, "-") == 0;

    *data = NULL;
    *len = 0;
    if (is_stdin) {
        h = GetStdHandle(STD_INPUT_HANDLE);
        if (h == NULL || h == INVALID_HANDLE_VALUE) { set_err(err, errcap, "standard input is not available", GetLastError()); return -1; }
    } else {
        int wn = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path_utf8, -1, NULL, 0);
        wchar_t *wide;
        if (wn <= 0) { set_err(err, errcap, "path is not valid UTF-8", GetLastError()); return -1; }
        wide = (wchar_t *)malloc((size_t)wn * sizeof *wide);
        if (!wide) { set_err(err, errcap, "out of memory", 0); return -1; }
        MultiByteToWideChar(CP_UTF8, 0, path_utf8, -1, wide, wn);
        h = CreateFileW(wide, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        free(wide);
        if (h == INVALID_HANDLE_VALUE) { set_err(err, errcap, "cannot open file", GetLastError()); return -1; }
    }
    for (;;) {
        DWORD got = 0;
        if (cap - used < 65536) {
            size_t ncap = cap ? cap * 2 : 131072;
            char *nb;
            if (ncap > MK_MAX_READ + 65537) { free(buf); set_err(err, errcap, "input is larger than 64 MiB", 0); goto fail; }
            nb = (char *)realloc(buf, ncap);
            if (!nb) { free(buf); set_err(err, errcap, "out of memory", 0); goto fail; }
            buf = nb;
            cap = ncap;
        }
        if (!ReadFile(h, buf + used, (DWORD)(cap - used - 1), &got, NULL)) {
            DWORD e = GetLastError();
            if (e == ERROR_BROKEN_PIPE) break;                   /* writer closed the pipe: end of input */
            free(buf);
            set_err(err, errcap, "read failed", e);
            goto fail;
        }
        if (got == 0) break;
        used += got;
        if (used > MK_MAX_READ) { free(buf); set_err(err, errcap, "input is larger than 64 MiB", 0); goto fail; }
    }
    if (!is_stdin) CloseHandle(h);
    if (!buf) { buf = (char *)malloc(1); if (!buf) { set_err(err, errcap, "out of memory", 0); return -1; } }
    buf[used] = '\0';
    *data = buf;
    *len = used;
    return 0;
fail:
    if (!is_stdin) CloseHandle(h);
    return -1;
}

/* ---------------------------------------------------------------- module identity and CFG facts */

static HMODULE this_module(void)
{
    HMODULE m = NULL;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       (LPCWSTR)(void *)&this_module, &m);
    return m;
}

unsigned mk_os_acp(void) { return (unsigned)GetACP(); }

const char *mk_os_module_name(void)
{
    static char name[260 * 3];
    wchar_t path[32768];
    wchar_t *base;
    DWORD n;
    if (name[0]) return name;
    n = GetModuleFileNameW(this_module(), path, (DWORD)(sizeof path / sizeof path[0]));
    if (n == 0 || n >= sizeof path / sizeof path[0]) return "unknown";
    base = wcsrchr(path, L'\\');
    base = base ? base + 1 : path;
    if (WideCharToMultiByte(CP_UTF8, 0, base, -1, name, (int)sizeof name, NULL, NULL) <= 0) { name[0] = '\0'; return "unknown"; }
    return name;
}

int mk_os_cfg_image_flags(unsigned *guard_flags)
{
    const unsigned char *base = (const unsigned char *)this_module();
    const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER *)base;
    const IMAGE_NT_HEADERS64 *nt;
    const IMAGE_DATA_DIRECTORY *dd;
    const IMAGE_LOAD_CONFIG_DIRECTORY64 *lc;
    if (!base || dos->e_magic != IMAGE_DOS_SIGNATURE) return -1;
    nt = (const IMAGE_NT_HEADERS64 *)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) return -1;
    dd = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_LOAD_CONFIG];
    if (dd->VirtualAddress == 0 || dd->Size < sizeof(DWORD)) return -1;
    lc = (const IMAGE_LOAD_CONFIG_DIRECTORY64 *)(base + dd->VirtualAddress);
    if (lc->Size < offsetof(IMAGE_LOAD_CONFIG_DIRECTORY64, GuardFlags) + sizeof(DWORD)) return -1;
    *guard_flags = lc->GuardFlags;
    return 0;
}

int mk_os_cfg_process_enforced(void)
{
    PROCESS_MITIGATION_CONTROL_FLOW_GUARD_POLICY p;
    memset(&p, 0, sizeof p);
    if (!GetProcessMitigationPolicy(GetCurrentProcess(), ProcessControlFlowGuardPolicy, &p, sizeof p)) return -1;
    return p.EnableControlFlowGuard ? 1 : 0;
}

/* ================================================================ WP-1.1: paths, files, durable temp file, replace */

/* ---------------------------------------------------------------- error classes */

static mk_oserr classify(DWORD w)
{
    mk_oserr e;
    e.win = (unsigned)w;
    switch (w) {
    case 0:                                                   e.cls = MK_OSE_NONE; break;
    case ERROR_FILE_NOT_FOUND: case ERROR_PATH_NOT_FOUND:     e.cls = MK_OSE_NOT_FOUND; break;
    case ERROR_ACCESS_DENIED: case ERROR_WRITE_PROTECT:
    case ERROR_PRIVILEGE_NOT_HELD: case ERROR_CANT_ACCESS_FILE: e.cls = MK_OSE_ACCESS; break;
    case ERROR_SHARING_VIOLATION: case ERROR_LOCK_VIOLATION:  e.cls = MK_OSE_LOCKED; break;
    case ERROR_FILE_EXISTS: case ERROR_ALREADY_EXISTS:        e.cls = MK_OSE_EXISTS; break;
    case ERROR_DISK_FULL: case ERROR_HANDLE_DISK_FULL:        e.cls = MK_OSE_DISK_FULL; break;
    case ERROR_BAD_NETPATH: case ERROR_NETWORK_UNREACHABLE: case ERROR_BAD_NET_NAME:
    case ERROR_NETNAME_DELETED: case ERROR_NETWORK_BUSY: case ERROR_DEV_NOT_EXIST:
    case ERROR_UNEXP_NET_ERR: case ERROR_NO_NETWORK:          e.cls = MK_OSE_NETWORK; break;
    case ERROR_INVALID_NAME: case ERROR_BAD_PATHNAME: case ERROR_FILENAME_EXCED_RANGE:
    case ERROR_DIRECTORY:                                     e.cls = MK_OSE_BAD_PATH; break;
    default:                                                  e.cls = MK_OSE_OTHER; break;
    }
    return e;
}

static void set_e(mk_oserr *e, DWORD w) { if (e) *e = classify(w); }

/* WP-2.4 (design 6.9, "Network path gone"): "the path was not found" on a drive letter whose root itself is gone (a mapped network drive that
 * dropped, a subst drive that was removed, a USB stick that was pulled out) is not a wrong name: the location is unavailable. Only the drive
 * letter case is decided here; a server that cannot be reached already comes back as a network error code. */
static int drive_root_gone(const wchar_t *p)
{
    wchar_t root[4];
    if (wcsncmp(p, L"\\\\?\\", 4) == 0) p += 4;
    if (!((p[0] >= L'A' && p[0] <= L'Z') || (p[0] >= L'a' && p[0] <= L'z')) || p[1] != L':') return 0;
    root[0] = p[0]; root[1] = L':'; root[2] = L'\\'; root[3] = L'\0';
    if (GetFileAttributesW(root) != INVALID_FILE_ATTRIBUTES) return 0;
    return GetLastError() == ERROR_PATH_NOT_FOUND || GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_INVALID_DRIVE;
}

/* set_e for a failure on a known path: the same classes, with a vanished drive reported as a network (location) error. */
static void set_ep(mk_oserr *e, DWORD w, const wchar_t *path)
{
    mk_oserr c;
    if (!e) return;
    c = classify(w);
    if (c.cls == MK_OSE_NOT_FOUND && path && drive_root_gone(path)) c.cls = MK_OSE_NETWORK;
    *e = c;
}

const char *mk_os_err_name(mk_oserr_class c)
{
    static const char *const n[] = { "none", "not-found", "access", "locked", "exists", "disk-full", "network", "bad-path",
                                     "too-large", "other", "temp-locked" };
    return (unsigned)c < sizeof n / sizeof n[0] ? n[c] : "other";
}

/* ---------------------------------------------------------------- UTF-8 <-> UTF-16, absolute and \\?\ paths */

static wchar_t *widen(const char *u8)
{
    int n;
    wchar_t *w;
    if (!u8) return NULL;
    n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, u8, -1, NULL, 0);
    if (n <= 0) return NULL;
    w = (wchar_t *)malloc((size_t)n * sizeof *w);
    if (w) MultiByteToWideChar(CP_UTF8, 0, u8, -1, w, n);
    return w;
}

static char *narrow(const wchar_t *w)
{
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    char *s;
    if (n <= 0) return NULL;
    s = (char *)malloc((size_t)n);
    if (s) WideCharToMultiByte(CP_UTF8, 0, w, -1, s, n, NULL, NULL);
    return s;
}

/* Absolute path, \ separators, . and .. resolved. Caller frees. */
static wchar_t *wfull(const char *u8)
{
    wchar_t *in = widen(u8), *out;
    DWORD n;
    if (!in || !in[0]) { free(in); return NULL; }
    n = GetFullPathNameW(in, 0, NULL, NULL);
    if (n == 0) { free(in); return NULL; }
    out = (wchar_t *)malloc((size_t)n * sizeof *out);
    if (out && (GetFullPathNameW(in, n, out, NULL) == 0 || out[0] == L'\0')) { free(out); out = NULL; }
    free(in);
    return out;
}

/* The form handed to a W API: long paths get the \\?\ (or \\?\UNC\) prefix. */
static wchar_t *wapi(const wchar_t *full)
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

static wchar_t *wpath(const char *u8)
{
    wchar_t *f = wfull(u8), *a;
    if (!f) return NULL;
    a = wapi(f);
    free(f);
    return a;
}

int mk_os_full_path(const char *path_utf8, char *out, size_t cap)
{
    wchar_t *f = wfull(path_utf8);
    char *u;
    int rc = -1;
    if (!f) return -1;
    u = narrow(f);
    if (u && strlen(u) < cap) { memcpy(out, u, strlen(u) + 1); rc = 0; }
    free(u);
    free(f);
    return rc;
}

int mk_os_same_path(const char *a_utf8, const char *b_utf8)
{
    wchar_t *a = wfull(a_utf8), *b = wfull(b_utf8);
    int same = a && b && _wcsicmp(a, b) == 0;
    free(a);
    free(b);
    return same;
}

/* Volume serial and file index of an existing file, opened for attributes only (no sharing conflict with any other handle). */
static int file_identity(const wchar_t *w, BY_HANDLE_FILE_INFORMATION *info)
{
    HANDLE h = CreateFileW(w, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS, NULL);
    int ok;
    if (h == INVALID_HANDLE_VALUE) return 0;
    ok = GetFileInformationByHandle(h, info) != 0;
    CloseHandle(h);
    return ok;
}

int mk_os_file_stamp(const char *path_utf8, mk_filestamp *st)
{
    wchar_t *w = wpath(path_utf8);
    BY_HANDLE_FILE_INFORMATION info;
    int ok = w && file_identity(w, &info);
    free(w);
    if (st) memset(st, 0, sizeof *st);
    if (!ok) return -1;
    if (st) {
        st->valid = 1;
        st->vol = (unsigned)info.dwVolumeSerialNumber;
        st->idx_hi = (unsigned)info.nFileIndexHigh;
        st->idx_lo = (unsigned)info.nFileIndexLow;
        st->size = ((unsigned long long)info.nFileSizeHigh << 32) | (unsigned long long)info.nFileSizeLow;
        st->mtime_ft = ((unsigned long long)info.ftLastWriteTime.dwHighDateTime << 32) | (unsigned long long)info.ftLastWriteTime.dwLowDateTime;
    }
    return 0;
}

/* WP-4.8 (C150): the same file as it was. Size and last-write time always count. The volume and the file index count when the first one has them (a file system
 * that gives every file index 0, as some network shares do, would otherwise never differ, and one whose index is not stable would always differ). */
int mk_filestamp_same(const mk_filestamp *a, const mk_filestamp *b)
{
    if (!a || !b || !a->valid || !b->valid) return 0;
    if (a->size != b->size || a->mtime_ft != b->mtime_ft) return 0;
    if ((a->idx_hi || a->idx_lo) && (a->vol != b->vol || a->idx_hi != b->idx_hi || a->idx_lo != b->idx_lo)) return 0;
    return 1;
}

int mk_os_mark_keep(const char *path_utf8)
{
    wchar_t *w = wpath(path_utf8);
    DWORD at;
    int rc = -1;
    if (!w) return -1;
    at = GetFileAttributesW(w);
    if (at != INVALID_FILE_ATTRIBUTES && SetFileAttributesW(w, at | FILE_ATTRIBUTE_READONLY)) rc = 0;
    free(w);
    return rc;
}

/* WP-4.8, test switch only (--test-change-source): changes a file the way another program would, so that a test does not depend on timing. */
void mk_os_test_mutate(const char *path_utf8, int kind)
{
    wchar_t *w = wpath(path_utf8);
    HANDLE h;
    if (!w) return;
    if (kind == 1 || kind == 2) {
        h = CreateFileW(w, GENERIC_WRITE | FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h != INVALID_HANDLE_VALUE) {
            if (kind == 1) {
                DWORD n = 0;
                SetFilePointer(h, 0, NULL, FILE_END);
                WriteFile(h, "\n", 1, &n, NULL);
            } else {
                FILETIME ft;
                ULARGE_INTEGER u;
                GetFileTime(h, NULL, NULL, &ft);
                u.LowPart = ft.dwLowDateTime; u.HighPart = ft.dwHighDateTime;
                u.QuadPart += 20000000ull;                                   /* two seconds later */
                ft.dwLowDateTime = u.LowPart; ft.dwHighDateTime = u.HighPart;
                SetFileTime(h, NULL, NULL, &ft);
            }
            CloseHandle(h);
        }
    } else if (kind == 3) {                                                  /* a copy with the same bytes, size and time under a new file index replaces the file */
        size_t n = wcslen(w) + 16;
        wchar_t *c = (wchar_t *)malloc(n * sizeof *c);
        if (c) {
            FILETIME ft;
            swprintf(c, n, L"%ls.swap", w);
            h = CreateFileW(w, GENERIC_READ | FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
            if (h != INVALID_HANDLE_VALUE) {
                GetFileTime(h, NULL, NULL, &ft);
                CloseHandle(h);
                if (CopyFileW(w, c, FALSE)) {
                    HANDLE hc = CreateFileW(c, FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
                    if (hc != INVALID_HANDLE_VALUE) { SetFileTime(hc, NULL, NULL, &ft); CloseHandle(hc); }
                    MoveFileExW(c, w, MOVEFILE_REPLACE_EXISTING);
                }
            }
            free(c);
        }
    }
    free(w);
}

int mk_os_same_file(const char *a_utf8, const char *b_utf8)
{
    wchar_t *a = wpath(a_utf8), *b = wpath(b_utf8);
    BY_HANDLE_FILE_INFORMATION ia, ib;
    int same;
    if (a && b && file_identity(a, &ia) && file_identity(b, &ib))     /* same file whatever the spelling: .\x, case, 8.3 name, hard link */
        same = ia.dwVolumeSerialNumber == ib.dwVolumeSerialNumber && ia.nFileIndexHigh == ib.nFileIndexHigh && ia.nFileIndexLow == ib.nFileIndexLow;
    else
        same = mk_os_same_path(a_utf8, b_utf8);                       /* one of them does not exist: the normalised names decide */
    free(a);
    free(b);
    return same;
}

int mk_os_exists(const char *path_utf8, int *is_dir, int *readonly)
{
    wchar_t *w = wpath(path_utf8);
    WIN32_FILE_ATTRIBUTE_DATA d;
    int rc;
    if (is_dir) *is_dir = 0;
    if (readonly) *readonly = 0;
    if (!w) return -1;
    if (GetFileAttributesExW(w, GetFileExInfoStandard, &d)) {
        if (is_dir) *is_dir = (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (readonly) *readonly = (d.dwFileAttributes & FILE_ATTRIBUTE_READONLY) != 0;
        rc = 1;
    } else {
        DWORD e = GetLastError();
        rc = (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) ? 0 : -1;
    }
    free(w);
    return rc;
}

/* ---------------------------------------------------------------- read, write, copy, delete */

static HANDLE open_read(const wchar_t *w)
{
    return CreateFileW(w, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                       FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, NULL);
}

int mk_os_read_all(const char *path_utf8, size_t max_bytes, unsigned char **data, size_t *len, mk_oserr *e)
{
    wchar_t *w = wpath(path_utf8);
    HANDLE h;
    LARGE_INTEGER size;
    unsigned char *buf;
    size_t done = 0;
    int tries;
    *data = NULL;
    *len = 0;
    if (!w) { set_e(e, ERROR_INVALID_NAME); return -1; }
    h = open_read(w);
    for (tries = 0; h == INVALID_HANDLE_VALUE && GetLastError() == ERROR_SHARING_VIOLATION && tries < 5; tries++) {
        Sleep(40);                                  /* a virus scanner or indexer holds a new file for a moment */
        h = open_read(w);
    }
    if (h == INVALID_HANDLE_VALUE) { DWORD le = GetLastError(); set_ep(e, le, w); free(w); return -1; }
    free(w);
    if (!GetFileSizeEx(h, &size) || size.QuadPart < 0) { set_e(e, GetLastError()); CloseHandle(h); return -1; }
    if ((unsigned long long)size.QuadPart > max_bytes) { if (e) { e->cls = MK_OSE_TOO_LARGE; e->win = 0; } CloseHandle(h); return -1; }
    buf = (unsigned char *)malloc((size_t)size.QuadPart + 1);
    if (!buf) { set_e(e, ERROR_NOT_ENOUGH_MEMORY); CloseHandle(h); return -1; }
    while (done < (size_t)size.QuadPart) {
        DWORD want = (size_t)size.QuadPart - done > (1u << 26) ? (1u << 26) : (DWORD)((size_t)size.QuadPart - done), got = 0;
        if (!ReadFile(h, buf + done, want, &got, NULL)) { set_e(e, GetLastError()); free(buf); CloseHandle(h); return -1; }
        if (got == 0) break;                                   /* file shrank while reading */
        done += got;
    }
    CloseHandle(h);
    buf[done] = 0;
    *data = buf;
    *len = done;
    return 0;
}

/* Length of the volume root of an absolute path: "C:\\", "\\\\?\\C:\\", "\\\\server\\share\\", "\\\\?\\UNC\\server\\share\\"; 0 if it is none of them. */
static size_t root_len(const wchar_t *a)
{
    size_t i, seps;
    if (wcsncmp(a, L"\\\\?\\UNC\\", 8) == 0) { i = 8; seps = 2; }
    else if (wcsncmp(a, L"\\\\?\\", 4) == 0) return (a[4] && a[5] == L':') ? (a[6] == L'\\' ? 7 : 6) : 4;
    else if (a[0] == L'\\' && a[1] == L'\\') { i = 2; seps = 2; }
    else if (a[0] && a[1] == L':') return a[2] == L'\\' ? 3 : 2;
    else return 0;
    for (; a[i] && seps; i++) if (a[i] == L'\\') seps--;
    return i;
}

int mk_os_make_dirs(const char *dir_utf8, mk_oserr *e)
{
    wchar_t *f = wfull(dir_utf8), *a;
    size_t i, n, root;
    int rc = 0;
    if (!f) { set_e(e, ERROR_INVALID_NAME); return -1; }
    a = wapi(f);
    free(f);
    if (!a) { set_e(e, ERROR_NOT_ENOUGH_MEMORY); return -1; }
    n = wcslen(a);
    root = root_len(a);                                              /* a share root (\\\\server\\share\\) can not be created: start below it (WP-2.4) */
    for (i = root ? root : 1; i <= n; i++) {
        wchar_t save;
        if (a[i] != L'\\' && a[i] != L'\0') continue;
        if (i <= root || a[i - 1] == L':') continue;                  /* drive and prefix roots */
        save = a[i];
        a[i] = L'\0';
        if (!CreateDirectoryW(a, NULL)) {
            DWORD err = GetLastError(), at = GetFileAttributesW(a);
            if (at == INVALID_FILE_ATTRIBUTES || !(at & FILE_ATTRIBUTE_DIRECTORY)) { set_e(e, err); rc = -1; a[i] = save; break; }
        }
        a[i] = save;
    }
    free(a);
    return rc;
}

int mk_os_write_file(const char *path_utf8, const void *data, size_t n, mk_oserr *e)
{
    wchar_t *w = wpath(path_utf8);
    HANDLE h;
    const char *p = (const char *)data;
    if (!w) { set_e(e, ERROR_INVALID_NAME); return -1; }
    h = CreateFileW(w, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) { DWORD le = GetLastError(); set_ep(e, le, w); free(w); return -1; }
    free(w);
    if (write_all(h, p, n) != 0 || !FlushFileBuffers(h)) { set_e(e, GetLastError()); CloseHandle(h); return -1; }
    CloseHandle(h);
    return 0;
}

int mk_os_write_file_atomic(const char *path_utf8, const void *data, size_t n, mk_oserr *e)
{
    mk_os_tmp *tmp = mk_os_tmp_create(path_utf8, e);
    if (!tmp) return -1;
    if ((n && mk_os_tmp_write(tmp, data, n, e) != 0) || mk_os_tmp_commit(tmp, e) != 0 || mk_os_replace(mk_os_tmp_path(tmp), path_utf8, 1, e) != 0) {
        mk_os_tmp_discard(tmp, 1);
        return -1;
    }
    mk_os_tmp_discard(tmp, 0);
    return 0;
}

int mk_os_copy_file(const char *from_utf8, const char *to_utf8, mk_oserr *e)
{
    wchar_t *a = wpath(from_utf8), *b = wpath(to_utf8);
    int rc = -1;
    if (a && b) {
        if (CopyFileW(a, b, FALSE)) rc = 0; else { DWORD le = GetLastError(); set_ep(e, le, le == ERROR_PATH_NOT_FOUND || le == ERROR_FILE_NOT_FOUND ? (drive_root_gone(b) ? b : a) : a); }
    } else set_e(e, ERROR_INVALID_NAME);
    free(a);
    free(b);
    return rc;
}

/* WP-4.8 (C151 / R17, R20): fail-if-exists backup copy, then FlushFileBuffers so the backup is durable before the replace. */
int mk_os_backup_copy(const char *from_utf8, const char *to_utf8, mk_oserr *e)
{
    wchar_t *a = wpath(from_utf8), *b = wpath(to_utf8);
    int rc = -1;
    if (a && b) {
        if (CopyFileW(a, b, TRUE)) {
            HANDLE h = CreateFileW(b, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
            if (h != INVALID_HANDLE_VALUE) {
                FlushFileBuffers(h);
                CloseHandle(h);
            }
            rc = 0;
        } else {
            DWORD le = GetLastError();
            set_ep(e, le, le == ERROR_PATH_NOT_FOUND || le == ERROR_FILE_NOT_FOUND ? (drive_root_gone(b) ? b : a) : a);
        }
    } else set_e(e, ERROR_INVALID_NAME);
    free(a);
    free(b);
    return rc;
}

int mk_os_delete(const char *path_utf8)
{
    wchar_t *w = wpath(path_utf8);
    int rc = w && DeleteFileW(w) ? 0 : -1;
    free(w);
    return rc;
}

/* ---------------------------------------------------------------- durable temp file and replace (design 4.6) */

struct mk_os_tmp {
    HANDLE   h;                  /* INVALID_HANDLE_VALUE once committed */
    wchar_t *wapi_path;
    char    *utf8;
};

static volatile LONG g_tmp_seq;

mk_os_tmp *mk_os_tmp_create(const char *target_utf8, mk_oserr *e)
{
    wchar_t *f = wfull(target_utf8), *tmp, *api, suffix[48];
    mk_os_tmp *t;
    size_t n, sl, dirn, cl, keep;
    const wchar_t *comp;
    unsigned long seq;
    if (!f) { set_e(e, ERROR_INVALID_NAME); return NULL; }
    n = wcslen(f) + 64;
    tmp = (wchar_t *)malloc(n * sizeof *tmp);
    if (!tmp) { free(f); set_e(e, ERROR_NOT_ENOUGH_MEMORY); return NULL; }
    /* WP-2.4 + WP-4.8 (R20): a file name is at most 255 UTF-16 units, and the temp name adds ".~mkmeok-<pid>-<seq>.tmp" so it is
     * unambiguous to the orphan sweep and cannot collide across concurrent saves in one process. The target name is shortened to fit (never half a surrogate pair). */
    seq = (unsigned long)InterlockedIncrement(&g_tmp_seq);
    swprintf(suffix, 48, L".~mkmeok-%lu-%lu.tmp", (unsigned long)GetCurrentProcessId(), seq);
    sl = wcslen(suffix);
    comp = wcsrchr(f, L'\\');
    comp = comp ? comp + 1 : f;
    dirn = (size_t)(comp - f);
    cl = wcslen(comp);
    keep = cl;
    if (cl + sl > 255) {
        keep = 255 - sl;
        if (keep > 0 && comp[keep - 1] >= 0xD800 && comp[keep - 1] <= 0xDBFF) keep--;
    }
    memcpy(tmp, f, dirn * sizeof *tmp);
    memcpy(tmp + dirn, comp, keep * sizeof *tmp);
    wcscpy(tmp + dirn + keep, suffix);
    free(f);
    api = wapi(tmp);
    t = (mk_os_tmp *)calloc(1, sizeof *t);
    if (!api || !t) { free(tmp); free(api); free(t); set_e(e, ERROR_NOT_ENOUGH_MEMORY); return NULL; }
    /* CREATE_ALWAYS: a kept copy from an earlier failed attempt of this same process is simply replaced. Readers may
     * open it (virus scanners do); nobody else may write or delete it. */
    t->h = CreateFileW(api, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (t->h == INVALID_HANDLE_VALUE) { DWORD le = GetLastError(); set_ep(e, le, api); free(tmp); free(api); free(t); return NULL; }
    t->wapi_path = api;
    t->utf8 = narrow(tmp);
    free(tmp);
    return t;
}

const char *mk_os_tmp_path(const mk_os_tmp *t) { return t && t->utf8 ? t->utf8 : ""; }

int mk_os_tmp_write(mk_os_tmp *t, const void *p, size_t n, mk_oserr *e)
{
    const char *c = (const char *)p;
    while (n) {
        DWORD chunk = n > (1u << 24) ? (1u << 24) : (DWORD)n, done = 0;
        if (!WriteFile(t->h, c, chunk, &done, NULL) || done == 0) { set_e(e, GetLastError()); return -1; }
        c += done;
        n -= done;
    }
    return 0;
}

int mk_os_tmp_commit(mk_os_tmp *t, mk_oserr *e)
{
    int rc = 0;
    if (!FlushFileBuffers(t->h)) { set_e(e, GetLastError()); rc = -1; }
    if (!CloseHandle(t->h)) { DWORD ce = GetLastError(); if (rc == 0) { set_e(e, ce); rc = -1; } }
    t->h = INVALID_HANDLE_VALUE;
    return rc;
}

void mk_os_tmp_discard(mk_os_tmp *t, int delete_file)
{
    if (!t) return;
    if (t->h != INVALID_HANDLE_VALUE) CloseHandle(t->h);
    if (delete_file && t->wapi_path) DeleteFileW(t->wapi_path);
    free(t->wapi_path);
    free(t->utf8);
    free(t);
}

/* Windows errors of ReplaceFileW that leave the two files in a state the caller must look at (winerror.h; the macro names differ between SDKs, the numbers do not):
 *   1175 the replaced file could not be deleted: both files keep their names.
 *   1176 the replacement could not be renamed: with no backup name given, the replaced file NO LONGER EXISTS and the replacement is still under its temp name (R15).
 *   1177 the replacement could not be moved: it keeps its name but has taken the streams and attributes of the replaced file, which also stays. */
#define MK_ERR_REMOVE_REPLACED   1175
#define MK_ERR_MOVE_REPLACEMENT  1176
#define MK_ERR_MOVE_REPLACEMENT2 1177

/* 1 when another program has the file open in a way that stops a replace. exclusive 0: a handle that refuses delete sharing (a viewer holding the target). exclusive 1: any
 * handle at all (a scanner or indexer that has the temp file open): ReplaceFileW needs the replacement for itself, whatever the other handle allows. */
static int held_by_other(const wchar_t *w, int exclusive)
{
    HANDLE p = CreateFileW(w, DELETE, exclusive ? 0 : (FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE), NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (p != INVALID_HANDLE_VALUE) { CloseHandle(p); return 0; }
    return classify(GetLastError()).cls == MK_OSE_LOCKED;
}

int mk_os_replace(const char *tmp_utf8, const char *target_utf8, int allow_overwrite, mk_oserr *e)
{
    wchar_t *src = wpath(tmp_utf8), *dst = wpath(target_utf8);
    DWORD err = 0;
    int ok = 0, rc = -1, attempt, injected = 0;
    if (!src || !dst) { set_e(e, ERROR_INVALID_NAME); goto done; }
    for (attempt = 0; ; attempt++) {
    err = 0;
    if (!allow_overwrite) {
        ok = MoveFileExW(src, dst, MOVEFILE_WRITE_THROUGH);                  /* fails if the target exists */
        if (!ok) err = GetLastError();
    } else if (GetFileAttributesW(dst) != INVALID_FILE_ATTRIBUTES) {
        int nomove = 0;
        if (g_mk_test_hooks.replace_fail) {                                  /* WP-4.8 test switch, once: ReplaceFileW fails the way Windows says it can (R15) */
            err = (DWORD)g_mk_test_hooks.replace_fail;
            nomove = g_mk_test_hooks.replace_nomove;
            g_mk_test_hooks.replace_fail = g_mk_test_hooks.replace_nomove = 0;
            injected = nomove ? 2 : 1;
            if (err == MK_ERR_MOVE_REPLACEMENT) DeleteFileW(dst);            /* what 1176 means with no backup name: the replaced file is gone */
            ok = 0;
        } else {
            ok = ReplaceFileW(dst, src, NULL, REPLACEFILE_IGNORE_MERGE_ERRORS, NULL, NULL);
            if (!ok) err = GetLastError();
        }
        if (!ok && (err == MK_ERR_MOVE_REPLACEMENT || err == MK_ERR_REMOVE_REPLACED || err == MK_ERR_MOVE_REPLACEMENT2 || err == ERROR_NOT_SUPPORTED || err == ERROR_INVALID_FUNCTION) &&
            GetFileAttributesW(src) != INVALID_FILE_ATTRIBUTES) {
            if (nomove) { ok = 0; err = ERROR_SHARING_VIOLATION; }           /* the fallback fails too: a scanner holds the temp file */
            else { ok = MoveFileExW(src, dst, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH); err = ok ? 0 : GetLastError(); }
        }
    } else {
        ok = MoveFileExW(src, dst, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
        if (!ok) err = GetLastError();
    }
    if (ok) { rc = 0; goto done; }
    if (!injected && attempt < 2 && (err == ERROR_SHARING_VIOLATION || err == ERROR_LOCK_VIOLATION)) { Sleep(120); continue; }   /* transient: scanners */
    break;
    }
    set_ep(e, err, dst);
    if (e && (e->cls == MK_OSE_LOCKED || e->cls == MK_OSE_ACCESS || e->cls == MK_OSE_OTHER)) {
        /* WP-4.8 (R20): whose lock is it? Windows reports a sharing conflict on the target as access denied in some paths, and a scanner's hold on the temp file
         * as a sharing violation of the replace. Probe both files: a target that refuses delete sharing is "in use"; otherwise a temp file that does is its own case. */
        if (held_by_other(dst, 0)) { e->cls = MK_OSE_LOCKED; e->win = ERROR_SHARING_VIOLATION; }
        else if (injected == 2 || held_by_other(src, 1)) { e->cls = MK_OSE_TEMP_LOCKED; e->win = ERROR_SHARING_VIOLATION; }
    }
done:
    free(src);
    free(dst);
    return rc;
}

/* ---------------------------------------------------------------- WP-2.4: orphan temp files (carried C1) */

/* Is the process with this id running? Ours is. A process we may not open is, since it exists; "no such process" is the only way to dead. */
static int pid_alive(DWORD pid)
{
    HANDLE h;
    int alive;
    if (pid <= 4 || pid == GetCurrentProcessId()) return 1;
    h = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return GetLastError() != ERROR_INVALID_PARAMETER;
    alive = WaitForSingleObject(h, 0) == WAIT_TIMEOUT;
    CloseHandle(h);
    return alive;
}

/* "<name>.~mkmeok-<pid>-<seq>.tmp" -> the process id, or 0 when the name is not of that form (WP-4.8, R20: never sweeps foreign *.~mk<digits>.tmp). */
static DWORD temp_name_pid(const wchar_t *name)
{
    size_t n = wcslen(name), i, d_seq = 0, d_pid = 0, pid_start, pid_end;
    unsigned long long v = 0;
    if (n < 16 || wcscmp(name + n - 4, L".tmp") != 0) return 0;
    for (i = n - 4; i > 0 && name[i - 1] >= L'0' && name[i - 1] <= L'9'; i--) d_seq++;
    if (d_seq == 0 || d_seq > 10 || i == 0 || name[i - 1] != L'-') return 0;
    pid_end = i - 1;
    for (i = pid_end; i > 0 && name[i - 1] >= L'0' && name[i - 1] <= L'9'; i--) d_pid++;
    if (d_pid == 0 || d_pid > 10 || i < 9 || wcsncmp(name + i - 9, L".~mkmeok-", 9) != 0) return 0;
    pid_start = i;
    for (i = pid_start; i < pid_end; i++) v = v * 10 + (unsigned)(name[i] - L'0');
    return v > 0xFFFFFFFFull ? 0 : (DWORD)v;
}

/* WP-2.9 (carried C49): a temp file is only an orphan when nobody has written to it for this long. In a folder shared by two PCs the process id says nothing about the
 * other PC's process, so a file that is being written there right now must not be taken for a leftover. Older than this, and its process gone on this PC: swept.
 * A file stamped in the future (another PC's clock) counts as young. */
#define SWEEP_MIN_AGE_100NS (10ull * 60ull * 10000000ull)

static int old_enough(const FILETIME *w)
{
    FILETIME now;
    ULARGE_INTEGER a, b;
    GetSystemTimeAsFileTime(&now);
    a.LowPart = now.dwLowDateTime; a.HighPart = now.dwHighDateTime;
    if (g_mk_test_hooks.sweep_now_unix) a.QuadPart = (g_mk_test_hooks.sweep_now_unix + 11644473600ull) * 10000000ull;      /* test switch of `resave` only */
    b.LowPart = w->dwLowDateTime; b.HighPart = w->dwHighDateTime;
    return a.QuadPart > b.QuadPart && a.QuadPart - b.QuadPart >= SWEEP_MIN_AGE_100NS;
}

int mk_os_sweep_orphans(const char *target_utf8)
{
    wchar_t *f = wfull(target_utf8), *pat, *cut, *full;
    WIN32_FIND_DATAW fd;
    HANDLE h;
    int removed = 0;
    if (!f) return 0;
    cut = wcsrchr(f, L'\\');
    if (!cut) { free(f); return 0; }
    cut[1] = L'\0';                                                       /* the folder, with its closing backslash */
    pat = (wchar_t *)malloc((wcslen(f) + 16) * sizeof *pat);
    if (!pat) { free(f); return 0; }
    wcscpy(pat, f);
    wcscat(pat, L"*.~mkmeok-*.tmp");
    full = wapi(pat);
    h = full ? FindFirstFileExW(full, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, 0) : INVALID_HANDLE_VALUE;
    free(full);
    free(pat);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            DWORD pid;
            wchar_t *one, *api;
            if (fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_READONLY)) continue;      /* WP-4.8 (R20): read-only is how a kept copy that could not be renamed says "keep" */
            pid = temp_name_pid(fd.cFileName);
            if (pid == 0 || pid_alive(pid) || !old_enough(&fd.ftLastWriteTime)) continue;
            one = (wchar_t *)malloc((wcslen(f) + wcslen(fd.cFileName) + 1) * sizeof *one);
            if (!one) continue;
            wcscpy(one, f);
            wcscat(one, fd.cFileName);
            api = wapi(one);
            if (api && DeleteFileW(api)) removed++;                       /* a file another program still has open refuses, and stays */
            free(api);
            free(one);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    free(f);
    return removed;
}

int mk_os_write_denied(const char *path_utf8)
{
    wchar_t *w = wpath(path_utf8);
    HANDLE h;
    int denied = 0;
    if (!w) return 0;
    h = CreateFileW(w, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    else denied = GetLastError() == ERROR_ACCESS_DENIED;          /* a sharing violation is another program's lock: the replace step says so */
    free(w);
    return denied;
}

/* ---------------------------------------------------------------- WP-2.4: a file read in place (stream mode, design 4.3) */

void *mk_os_file_open_shared(const char *path_utf8, unsigned long long *size, mk_oserr *e)
{
    wchar_t *w = wpath(path_utf8);
    HANDLE h;
    LARGE_INTEGER sz;
    int tries;
    if (size) *size = 0;
    if (!w) { set_e(e, ERROR_INVALID_NAME); return NULL; }
    /* WP-4.8 (R9, decision 0028): the bytes of a file that is read in place must not change under the document, so no other program may write it while it is open here:
     * no FILE_SHARE_WRITE. A file that another program already has open for writing refuses that share mode; it is then opened as before (every share flag), so that nothing which
     * opened until now fails to open. The save-time comparison (CHANGED_ON_DISK) is what guards that case. */
    h = CreateFileW(w, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_RANDOM_ACCESS, NULL);
    for (tries = 0; h == INVALID_HANDLE_VALUE && GetLastError() == ERROR_SHARING_VIOLATION && tries <= 5; tries++) {
        if (tries) Sleep(40);
        h = CreateFileW(w, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_RANDOM_ACCESS, NULL);
    }
    if (h == INVALID_HANDLE_VALUE) { DWORD le = GetLastError(); set_ep(e, le, w); free(w); return NULL; }
    free(w);
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 0) { set_e(e, GetLastError()); CloseHandle(h); return NULL; }
    if (size) *size = (unsigned long long)sz.QuadPart;
    return (void *)h;
}

int mk_os_file_read_at(void *handle, unsigned long long offset, void *buf, size_t n, size_t *got, mk_oserr *e)
{
    OVERLAPPED ov;
    DWORD done = 0;
    *got = 0;
    memset(&ov, 0, sizeof ov);
    ov.Offset = (DWORD)(offset & 0xFFFFFFFFu);
    ov.OffsetHigh = (DWORD)(offset >> 32);
    if (n > (1u << 24)) n = (1u << 24);
    if (!ReadFile((HANDLE)handle, buf, (DWORD)n, &done, &ov)) {
        DWORD le = GetLastError();
        if (le == ERROR_HANDLE_EOF) return 0;
        set_e(e, le);
        return -1;
    }
    *got = done;
    return 0;
}

void mk_os_file_close(void *handle) { if (handle) CloseHandle((HANDLE)handle); }

unsigned long long mk_os_file_size_of(void *handle)
{
    LARGE_INTEGER sz;
    return handle && GetFileSizeEx((HANDLE)handle, &sz) && sz.QuadPart >= 0 ? (unsigned long long)sz.QuadPart : 0;
}

/* ---------------------------------------------------------------- clock, process, directories, locks */

double mk_os_now_ms(void)
{
    static LARGE_INTEGER freq;
    LARGE_INTEGER t;
    if (freq.QuadPart == 0) QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart * 1000.0 / (double)freq.QuadPart;
}

unsigned mk_os_pid(void) { return (unsigned)GetCurrentProcessId(); }
void mk_os_sleep_ms(unsigned ms) { Sleep(ms); }
void mk_os_terminate_self(int code) { TerminateProcess(GetCurrentProcess(), (UINT)code); }

void mk_os_local_time(char *out, size_t cap)
{
    SYSTEMTIME t;
    GetLocalTime(&t);
    snprintf(out, cap, "%04d%02d%02d-%02d%02d%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
}

int mk_os_local_data_dir(char *out, size_t cap)
{
    wchar_t base[MAX_PATH + 16], full[MAX_PATH + 32];
    char *u;
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    int rc = -1;
    if (n == 0 || n >= MAX_PATH) return -1;
    swprintf(full, sizeof full / sizeof full[0], L"%ls\\Meok", base);
    u = narrow(full);
    if (u && strlen(u) < cap) { strcpy(out, u); rc = 0; }
    free(u);
    return rc;
}

/* WP-4.1: %LOCALAPPDATA% itself (mk_os_local_data_dir adds \Meok), 0 or -1. The bridge helper's finder is the only caller (it looks for SumatraPDF's own folder). */
int mk_os_local_appdata(char *out, size_t cap)
{
    wchar_t base[MAX_PATH + 16];
    char *u;
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    int rc = -1;
    if (n == 0 || n >= MAX_PATH) return -1;
    u = narrow(base);
    if (u && strlen(u) < cap) { strcpy(out, u); rc = 0; }
    free(u);
    return rc;
}

/* WP-4.1: the folder of the module that holds this code (the exe, or meokdev.dll in the development host), UTF-8, no trailing backslash. 0 or -1. */
int mk_os_module_dir(char *out, size_t cap)
{
    wchar_t path[32768];
    wchar_t *sl;
    DWORD n = GetModuleFileNameW(this_module(), path, (DWORD)(sizeof path / sizeof path[0]));
    char *u;
    int rc = -1;
    if (n == 0 || n >= sizeof path / sizeof path[0]) return -1;
    sl = wcsrchr(path, L'\\');
    if (!sl) return -1;
    *sl = L'\0';
    u = narrow(path);
    if (u && strlen(u) < cap) { strcpy(out, u); rc = 0; }
    free(u);
    return rc;
}

/* WP-4.1: 1 when a file matches the pattern (the last path part may hold * and ?), 0 when none does, -1 when the folder cannot be read. Used to find the
 * `SumatraPDF-settings.txt.meok-bak-*` files that tell the bridge helper that Meok changed a settings file. */
int mk_os_glob_exists(const char *pattern_utf8)
{
    wchar_t *w = wfull(pattern_utf8);
    WIN32_FIND_DATAW fd;
    HANDLE h;
    int rc = 0;
    if (!w) return -1;
    h = FindFirstFileW(w, &fd);
    if (h == INVALID_HANDLE_VALUE) { DWORD e = GetLastError(); rc = (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND || e == ERROR_NO_MORE_FILES) ? 0 : -1; }
    else { do { if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) { rc = 1; break; } } while (FindNextFileW(h, &fd)); FindClose(h); }
    free(w);
    return rc;
}

const char *mk_os_temp_dir(void)
{
    static char dir[1024];
    wchar_t w[MAX_PATH + 2];
    DWORD n;
    char *u;
    if (dir[0]) return dir;
    n = GetTempPathW(MAX_PATH, w);
    if (n == 0 || n >= MAX_PATH) return ".";
    if (n > 0 && w[n - 1] == L'\\') w[n - 1] = L'\0';
    u = narrow(w);
    if (u && strlen(u) < sizeof dir) strcpy(dir, u); else strcpy(dir, ".");
    free(u);
    return dir;
}

static CRITICAL_SECTION g_cs[MK_OS_NLOCKS];
static int g_cs_ready;

void mk_os_locks_init(void)
{
    int i;
    if (g_cs_ready) return;
    for (i = 0; i < MK_OS_NLOCKS; i++) InitializeCriticalSection(&g_cs[i]);
    g_cs_ready = 1;
}

void mk_os_lock_cb(void *user, int lock) { (void)user; EnterCriticalSection(&g_cs[lock]); }
void mk_os_unlock_cb(void *user, int lock) { (void)user; LeaveCriticalSection(&g_cs[lock]); }

int mk_os_rmdir(const char *path_utf8)
{
    wchar_t *w = wpath(path_utf8);
    int rc = w && RemoveDirectoryW(w) ? 0 : -1;
    free(w);
    return rc;
}

/* ---------------------------------------------------------------- test helpers (CLI test switches only; never called by the shell) */

int mk_os_rename(const char *from_utf8, const char *to_utf8)
{
    wchar_t *a = wpath(from_utf8), *b = wpath(to_utf8);
    int rc = a && b && MoveFileExW(a, b, MOVEFILE_REPLACE_EXISTING) ? 0 : -1;
    free(a);
    free(b);
    return rc;
}

int mk_os_rename_excl(const char *from_utf8, const char *to_utf8)
{
    wchar_t *a = wpath(from_utf8), *b = wpath(to_utf8);
    int rc = a && b && MoveFileExW(a, b, 0) ? 0 : -1;
    free(a);
    free(b);
    return rc;
}

/* The 8.3 short form of an existing file's path (test switch resave --test-short-target). 0, or -1 if there is none. */
int mk_os_test_short_path(const char *path_utf8, char *out, size_t cap)
{
    wchar_t *w = wpath(path_utf8), short_w[4096];
    DWORD n = w ? GetShortPathNameW(w, short_w, (DWORD)(sizeof short_w / sizeof short_w[0])) : 0;
    char *u = NULL;
    int rc = -1;
    free(w);
    if (n == 0 || n >= sizeof short_w / sizeof short_w[0]) return -1;
    u = narrow(short_w + (wcsncmp(short_w, L"\\\\?\\", 4) == 0 ? 4 : 0));
    if (u && strlen(u) < cap) { strcpy(out, u); rc = 0; }
    free(u);
    return rc;
}

/* Opens the file the way another program that only reads it would: share read, not write, not delete. */
void *mk_os_test_lock_open(const char *path_utf8)
{
    wchar_t *w = wpath(path_utf8);
    HANDLE h = w ? CreateFileW(w, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL) : INVALID_HANDLE_VALUE;
    free(w);
    return h == INVALID_HANDLE_VALUE ? NULL : (void *)h;
}

/* WP-4.8, in-process tests: a handle on the file the way a viewer that lets everything happen to it holds it (share read, write, delete), and a read through it at an offset. */
void *mk_os_test_open_open(const char *path_utf8)
{
    wchar_t *w = wpath(path_utf8);
    HANDLE h = w ? CreateFileW(w, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL) : INVALID_HANDLE_VALUE;
    free(w);
    return h == INVALID_HANDLE_VALUE ? NULL : (void *)h;
}

size_t mk_os_test_read_at(void *h, unsigned long long off, void *buf, size_t n)
{
    LARGE_INTEGER p;
    DWORD got = 0;
    p.QuadPart = (LONGLONG)off;
    if (!h || !SetFilePointerEx((HANDLE)h, p, NULL, FILE_BEGIN)) return 0;
    if (!ReadFile((HANDLE)h, buf, (DWORD)n, &got, NULL)) return 0;
    return got;
}

/* WP-4.8, in-process tests of the streamed open: a program that has the file open for writing (every share flag), and a probe: can another program open the file for writing now? */
void *mk_os_test_open_writer(const char *path_utf8)
{
    wchar_t *w = wpath(path_utf8);
    HANDLE h = w ? CreateFileW(w, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL) : INVALID_HANDLE_VALUE;
    free(w);
    return h == INVALID_HANDLE_VALUE ? NULL : (void *)h;
}

int mk_os_test_can_write(const char *path_utf8)
{
    wchar_t *w = wpath(path_utf8);
    HANDLE h = w ? CreateFileW(w, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL) : INVALID_HANDLE_VALUE;
    int ok = h != INVALID_HANDLE_VALUE;
    if (ok) CloseHandle(h);
    free(w);
    return ok;
}

/* WP-4.8 (--test-hold-temp): the temp file held as a scanner holds a new file. mode 1 = share read only (a copy can be read, a rename and a delete are refused), 2 = no sharing at all. */
void *mk_os_test_hold_open(const char *path_utf8, int mode)
{
    wchar_t *w = wpath(path_utf8);
    HANDLE h = w ? CreateFileW(w, GENERIC_READ, mode == 2 ? 0 : FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL) : INVALID_HANDLE_VALUE;
    free(w);
    return h == INVALID_HANDLE_VALUE ? NULL : (void *)h;
}

void mk_os_test_lock_close(void *h) { if (h) CloseHandle((HANDLE)h); }

typedef struct { wchar_t *path; PACL old_dacl; PSECURITY_DESCRIPTOR sd; PACL new_dacl; PSID world; } deny_state;

/* Adds an explicit deny of "add file" and "add subdirectory" for Everyone: a folder nobody can create files in, which
 * an administrator's elevated token also respects (a folder on a read-only share behaves the same). */
void *mk_os_test_deny_dir(const char *dir_utf8)
{
    deny_state *d = (deny_state *)calloc(1, sizeof *d);
    SID_IDENTIFIER_AUTHORITY world = SECURITY_WORLD_SID_AUTHORITY;
    EXPLICIT_ACCESS_W ea;
    if (!d) return NULL;
    d->path = wpath(dir_utf8);
    if (!d->path || !AllocateAndInitializeSid(&world, 1, SECURITY_WORLD_RID, 0, 0, 0, 0, 0, 0, 0, &d->world)) goto fail;
    if (GetNamedSecurityInfoW(d->path, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, &d->old_dacl, NULL, &d->sd) != ERROR_SUCCESS) goto fail;
    memset(&ea, 0, sizeof ea);
    ea.grfAccessPermissions = FILE_ADD_FILE | FILE_ADD_SUBDIRECTORY;
    ea.grfAccessMode = DENY_ACCESS;
    ea.grfInheritance = NO_INHERITANCE;
    ea.Trustee.TrusteeForm = TRUSTEE_IS_SID;
    ea.Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP;
    ea.Trustee.ptstrName = (LPWSTR)d->world;
    if (SetEntriesInAclW(1, &ea, d->old_dacl, &d->new_dacl) != ERROR_SUCCESS) goto fail;
    if (SetNamedSecurityInfoW(d->path, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, d->new_dacl, NULL) != ERROR_SUCCESS) goto fail;
    return d;
fail:
    if (d->sd) LocalFree(d->sd);
    if (d->new_dacl) LocalFree(d->new_dacl);
    if (d->world) FreeSid(d->world);
    free(d->path);
    free(d);
    return NULL;
}

void mk_os_test_deny_dir_undo(void *state)
{
    deny_state *d = (deny_state *)state;
    if (!d) return;
    SetNamedSecurityInfoW(d->path, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, d->old_dacl, NULL);   /* the saved DACL */
    LocalFree(d->sd);
    LocalFree(d->new_dacl);
    FreeSid(d->world);
    free(d->path);
    free(d);
}
