/* mk_index_os.c: what the folder search (mk_index.h) needs from Windows: encryption, a file that is written in place, the walk through a folder, worker processes. UTF-8 outside, as in mk_os_win.c. */
#include <windows.h>
#include <bcrypt.h>
#include <process.h>
#include <wincrypt.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_index.h"

#ifndef FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS
#define FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS 0x00400000
#endif
#ifndef FILE_ATTRIBUTE_RECALL_ON_OPEN
#define FILE_ATTRIBUTE_RECALL_ON_OPEN 0x00040000
#endif

/* ---------------------------------------------------------------- encryption (CNG) and the protection of the key (DPAPI) */

int mk_ixos_random(void *p, size_t n) { return BCryptGenRandom(NULL, (PUCHAR)p, (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0 ? 0 : -1; }

typedef struct { BCRYPT_ALG_HANDLE alg; BCRYPT_KEY_HANDLE key; } gcm;

void *mk_ixos_key(const unsigned char key[32])
{
    gcm *g = (gcm *)calloc(1, sizeof *g);
    if (!g) return NULL;
    if (BCryptOpenAlgorithmProvider(&g->alg, BCRYPT_AES_ALGORITHM, NULL, 0) != 0 ||
        BCryptSetProperty(g->alg, BCRYPT_CHAINING_MODE, (PUCHAR)BCRYPT_CHAIN_MODE_GCM, sizeof BCRYPT_CHAIN_MODE_GCM, 0) != 0 ||
        BCryptGenerateSymmetricKey(g->alg, &g->key, NULL, 0, (PUCHAR)key, 32, 0) != 0) { mk_ixos_key_free(g); return NULL; }
    return g;
}

void mk_ixos_key_free(void *k)
{
    gcm *g = (gcm *)k;
    if (!g) return;
    if (g->key) BCryptDestroyKey(g->key);
    if (g->alg) BCryptCloseAlgorithmProvider(g->alg, 0);
    free(g);
}

static void auth(BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO *a, const unsigned char *nonce, const void *with, size_t nwith, const unsigned char *tag)
{
    BCRYPT_INIT_AUTH_MODE_INFO(*a);
    a->pbNonce = (PUCHAR)nonce; a->cbNonce = 12;
    a->pbTag = (PUCHAR)tag; a->cbTag = 16;
    a->pbAuthData = (PUCHAR)with; a->cbAuthData = (ULONG)nwith;
}

int mk_ixos_seal(void *k, const unsigned char nonce[12], const void *with, size_t nwith, const void *plain, size_t n, unsigned char *out, unsigned char tag[16])
{
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO a;
    ULONG got = 0;
    auth(&a, nonce, with, nwith, tag);
    return BCryptEncrypt(((gcm *)k)->key, (PUCHAR)plain, (ULONG)n, &a, NULL, 0, out, (ULONG)n, &got, 0) == 0 && got == n ? 0 : -1;
}

int mk_ixos_unseal(void *k, const unsigned char nonce[12], const void *with, size_t nwith, const unsigned char *in, size_t n, unsigned char *out, const unsigned char tag[16])
{
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO a;
    ULONG got = 0;
    auth(&a, nonce, with, nwith, tag);
    return BCryptDecrypt(((gcm *)k)->key, (PUCHAR)in, (ULONG)n, &a, NULL, 0, out, (ULONG)n, &got, 0) == 0 && got == n ? 0 : -1;
}

int mk_ixos_hmac(const unsigned char key[32], const void *p, size_t n, unsigned char out[32])
{
    BCRYPT_ALG_HANDLE a = NULL;
    BCRYPT_HASH_HANDLE h = NULL;
    int ok = BCryptOpenAlgorithmProvider(&a, BCRYPT_SHA256_ALGORITHM, NULL, BCRYPT_ALG_HANDLE_HMAC_FLAG) == 0 && BCryptCreateHash(a, &h, NULL, 0, (PUCHAR)key, 32, 0) == 0 &&
             BCryptHashData(h, (PUCHAR)p, (ULONG)n, 0) == 0 && BCryptFinishHash(h, out, 32, 0) == 0;
    if (h) BCryptDestroyHash(h);
    if (a) BCryptCloseAlgorithmProvider(a, 0);
    return ok ? 0 : -1;
}

/* crypt32.dll is loaded when a key is opened, not with every window of Meok: nothing else needs it. */
typedef BOOL (WINAPI *protect_fn)(DATA_BLOB *, LPCWSTR, DATA_BLOB *, PVOID, CRYPTPROTECT_PROMPTSTRUCT *, DWORD, DATA_BLOB *);
typedef BOOL (WINAPI *unprotect_fn)(DATA_BLOB *, LPWSTR *, DATA_BLOB *, PVOID, CRYPTPROTECT_PROMPTSTRUCT *, DWORD, DATA_BLOB *);

static int dpapi(int on, const void *p, size_t n, unsigned char **out, size_t *nout)
{
    static const char k_with[] = "Meok folder index 1";
    HMODULE lib = LoadLibraryExW(L"crypt32.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    protect_fn protect = lib ? (protect_fn)(void (*)(void))GetProcAddress(lib, "CryptProtectData") : NULL;
    unprotect_fn unprotect = lib ? (unprotect_fn)(void (*)(void))GetProcAddress(lib, "CryptUnprotectData") : NULL;
    DATA_BLOB in, with, o = { 0, NULL };
    BOOL ok;
    *out = NULL; *nout = 0;
    if (!protect || !unprotect) return -1;
    in.cbData = (DWORD)n; in.pbData = (BYTE *)p;
    with.cbData = sizeof k_with; with.pbData = (BYTE *)k_with;
    ok = on ? protect(&in, L"Meok", &with, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &o) : unprotect(&in, NULL, &with, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &o);
    if (!ok) return -1;
    if ((*out = (unsigned char *)malloc(o.cbData ? o.cbData : 1)) != NULL) { memcpy(*out, o.pbData, o.cbData); *nout = o.cbData; }
    SecureZeroMemory(o.pbData, o.cbData);
    LocalFree(o.pbData);
    return *out ? 0 : -1;
}
int mk_ixos_protect(const void *p, size_t n, unsigned char **out, size_t *nout) { return dpapi(1, p, n, out, nout); }
int mk_ixos_unprotect(const void *p, size_t n, unsigned char **out, size_t *nout) { return dpapi(0, p, n, out, nout); }

/* ---------------------------------------------------------------- paths */

static wchar_t *wide(const char *u8)
{
    int n = u8 ? MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, u8, -1, NULL, 0) : 0;
    wchar_t *w = n > 0 ? (wchar_t *)malloc((size_t)n * sizeof *w) : NULL;
    if (w) MultiByteToWideChar(CP_UTF8, 0, u8, -1, w, n);
    return w;
}

/* An absolute path in the form that has no limit of 260 characters. */
static wchar_t *longw(const wchar_t *full)
{
    size_t n = wcslen(full);
    wchar_t *w = (wchar_t *)malloc((n + 12) * sizeof *w);
    if (!w) return NULL;
    if (full[0] == L'\\' && full[1] == L'\\' && full[2] != L'?' && full[2] != L'.') { wcscpy(w, L"\\\\?\\UNC\\"); wcscat(w, full + 2); }
    else if (n >= 240 && full[0] != L'\\') { wcscpy(w, L"\\\\?\\"); wcscat(w, full); }
    else wcscpy(w, full);
    return w;
}

static wchar_t *api_path(const char *u8)
{
    wchar_t *a = wide(u8), *w = a ? longw(a) : NULL;
    free(a);
    return w;
}

static int utf8_of(const wchar_t *w, char **buf, size_t *cap)
{
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    if (n <= 0) return -1;
    if ((size_t)n > *cap) {
        char *nb = (char *)realloc(*buf, (size_t)n + 256);
        if (!nb) return -1;
        *buf = nb; *cap = (size_t)n + 256;
    }
    WideCharToMultiByte(CP_UTF8, 0, w, -1, *buf, n, NULL, NULL);
    return 0;
}

char *mk_ixos_fold(const char *path_utf8)
{
    wchar_t *w = wide(path_utf8), *u;
    char *out = NULL;
    size_t cap = 0;
    int n;
    if (!w) return NULL;
    n = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE, w, -1, NULL, 0, NULL, NULL, 0);
    if (n > 0 && (u = (wchar_t *)malloc((size_t)n * sizeof *u)) != NULL) {
        LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE, w, -1, u, n, NULL, NULL, 0);
        if (utf8_of(u, &out, &cap) < 0) { free(out); out = NULL; }
        free(u);
    }
    free(w);
    return out;
}

/* ---------------------------------------------------------------- the files of the store */

void *mk_ixos_open(const char *path_utf8, int write, int alone, mk_oserr *e)
{
    wchar_t *w = api_path(path_utf8);
    HANDLE h;
    DWORD le = 0;
    int tries;
    if (e) memset(e, 0, sizeof *e);
    if (!w) { if (e) e->cls = MK_OSE_BAD_PATH; return NULL; }
    for (tries = 0; tries < 6; tries++) {                                           /* a scanner may hold a file for a moment */
        h = CreateFileW(w, write ? GENERIC_READ | GENERIC_WRITE : GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE | (alone ? 0 : FILE_SHARE_WRITE), NULL, write ? OPEN_ALWAYS : OPEN_EXISTING,
                        FILE_ATTRIBUTE_NORMAL | FILE_ATTRIBUTE_NOT_CONTENT_INDEXED | FILE_FLAG_RANDOM_ACCESS, NULL);
        if (h != INVALID_HANDLE_VALUE || (le = GetLastError()) != ERROR_SHARING_VIOLATION || alone) break;
        Sleep(30);
    }
    free(w);
    if (h != INVALID_HANDLE_VALUE) return h;
    if (e) { e->win = le; e->cls = le == ERROR_FILE_NOT_FOUND || le == ERROR_PATH_NOT_FOUND ? MK_OSE_NOT_FOUND : le == ERROR_SHARING_VIOLATION ? MK_OSE_LOCKED : le == ERROR_ACCESS_DENIED ? MK_OSE_ACCESS : MK_OSE_OTHER; }
    return NULL;
}

int mk_ixos_write_at(void *h, unsigned long long at, const void *p, size_t n)
{
    const char *c = (const char *)p;
    while (n > 0) {
        OVERLAPPED ov;
        DWORD k = n > (1u << 24) ? (1u << 24) : (DWORD)n, done = 0;
        memset(&ov, 0, sizeof ov);
        ov.Offset = (DWORD)at; ov.OffsetHigh = (DWORD)(at >> 32);
        if (!WriteFile((HANDLE)h, c, k, &done, &ov) || done == 0) return -1;
        c += done; n -= done; at += done;
    }
    return 0;
}

int mk_ixos_cut(void *h, unsigned long long size)
{
    LARGE_INTEGER z;
    z.QuadPart = (LONGLONG)size;
    return SetFilePointerEx((HANDLE)h, z, NULL, FILE_BEGIN) && SetEndOfFile((HANDLE)h) ? 0 : -1;
}

int mk_ixos_flush(void *h) { return FlushFileBuffers((HANDLE)h) ? 0 : -1; }

/* ---------------------------------------------------------------- locks, threads, the computer */

void *mk_ixos_lock_new(void)
{
    SRWLOCK *l = (SRWLOCK *)malloc(sizeof *l);
    if (l) InitializeSRWLock(l);
    return l;
}
void mk_ixos_lock_free(void *l) { free(l); }
void mk_ixos_lock(void *l, int write) { if (write) AcquireSRWLockExclusive((SRWLOCK *)l); else AcquireSRWLockShared((SRWLOCK *)l); }
void mk_ixos_unlock(void *l, int write) { if (write) ReleaseSRWLockExclusive((SRWLOCK *)l); else ReleaseSRWLockShared((SRWLOCK *)l); }

unsigned long long mk_ixos_now(void)
{
    FILETIME t;
    GetSystemTimeAsFileTime(&t);
    return (unsigned long long)t.dwHighDateTime << 32 | t.dwLowDateTime;
}

typedef struct { void (*fn)(void *, int); void *user; int i; } thr;
static unsigned __stdcall thr_main(void *p) { thr *t = (thr *)p; t->fn(t->user, t->i); return 0; }

int mk_ixos_threads(int n, void (*fn)(void *user, int i), void *user)
{
    HANDLE h[64];
    thr t[64];
    int i, m = 0;
    if (n > 64) n = 64;
    for (i = 0; i < n; i++) {
        t[i].fn = fn; t[i].user = user; t[i].i = i;
        h[m] = (HANDLE)_beginthreadex(NULL, 0, thr_main, &t[i], 0, NULL);
        if (h[m]) m++;
    }
    for (i = 0; i < m; i++) { WaitForSingleObject(h[i], INFINITE); CloseHandle(h[i]); }
    return n - m;
}

int mk_ixos_cpus(void) { SYSTEM_INFO si; GetSystemInfo(&si); return (int)si.dwNumberOfProcessors; }

unsigned long long mk_ixos_memory(void)
{
    MEMORYSTATUSEX m;
    m.dwLength = sizeof m;
    return GlobalMemoryStatusEx(&m) ? m.ullTotalPhys : 4ull << 30;
}

/* ---------------------------------------------------------------- the walk */

typedef struct { int (*fn)(void *, int, const mk_ixos_entry *); void *user; wchar_t *path; size_t cap; char *u8; size_t u8cap; char *no; int stop; } walk;

static void tell(walk *w, int what, const WIN32_FIND_DATAW *d)
{
    mk_ixos_entry e;
    const wchar_t *p = w->path;
    wchar_t *q = NULL;
    memset(&e, 0, sizeof e);
    if (!wcsncmp(p, L"\\\\?\\UNC\\", 8)) { q = _wcsdup(p + 6); if (!q) { w->stop = 1; return; } q[0] = L'\\'; p = q; }      /* the form without a limit is for Windows only */
    else if (!wcsncmp(p, L"\\\\?\\", 4)) p += 4;
    if (utf8_of(p, &w->u8, &w->u8cap) < 0) { free(q); w->stop = 1; return; }
    free(q);
    e.path = w->u8;
    if (d) {
        e.size = (unsigned long long)d->nFileSizeHigh << 32 | d->nFileSizeLow;
        e.mtime = (unsigned long long)d->ftLastWriteTime.dwHighDateTime << 32 | d->ftLastWriteTime.dwLowDateTime;
        e.away = (d->dwFileAttributes & (FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS | FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_OFFLINE)) != 0;
    }
    if (w->fn(w->user, what, &e)) w->stop = 1;
}

/* Is this folder the one that is left out (Meok's own data: copies of documents from before a redaction)? */
static int left_out(walk *w)
{
    const wchar_t *p = w->path;
    char *f;
    int r;
    if (!w->no) return 0;
    if (!wcsncmp(p, L"\\\\?\\", 4) && wcsncmp(p, L"\\\\?\\UNC\\", 8)) p += 4;
    if (utf8_of(p, &w->u8, &w->u8cap) < 0) return 0;
    f = mk_ixos_fold(w->u8);
    r = f && !strcmp(f, w->no);
    free(f);
    return r;
}

static int is_pdf(const wchar_t *name)
{
    size_t n = wcslen(name);
    return n > 4 && !_wcsicmp(name + n - 4, L".pdf");
}

static void walk_dir(walk *w, size_t n, int depth)
{
    WIN32_FIND_DATAW d;
    HANDLE h;
    DWORD le;
    if (w->cap < n + 300) {
        wchar_t *np = (wchar_t *)realloc(w->path, (n + 1024) * sizeof *np);
        if (!np) { w->stop = 1; return; }
        w->path = np; w->cap = n + 1024;
    }
    if (n && w->path[n - 1] == L'\\') n--;
    wcscpy(w->path + n, L"\\*");
    h = FindFirstFileExW(w->path, FindExInfoBasic, &d, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    w->path[n] = 0;
    if (h == INVALID_HANDLE_VALUE) { if (GetLastError() != ERROR_FILE_NOT_FOUND) tell(w, MK_IXW_DENIED, NULL); return; }
    do {
        size_t k = wcslen(d.cFileName);
        if (!wcscmp(d.cFileName, L".") || !wcscmp(d.cFileName, L"..")) continue;
        if (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            int link = (d.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && (d.dwReserved0 == IO_REPARSE_TAG_MOUNT_POINT || d.dwReserved0 == IO_REPARSE_TAG_SYMLINK);      /* a cloud folder has a tag as well, and is entered */
            w->path[n] = L'\\'; wcscpy(w->path + n + 1, d.cFileName);
            if (left_out(w)) { }
            else if (link || (d.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) || depth > 200) tell(w, MK_IXW_HIDDEN, NULL);
            else walk_dir(w, n + 1 + k, depth + 1);
        } else if (is_pdf(d.cFileName)) {
            w->path[n] = L'\\'; wcscpy(w->path + n + 1, d.cFileName);
            tell(w, MK_IXW_FILE, &d);
        }
        w->path[n] = 0;
        if (w->stop) { FindClose(h); return; }
    } while (FindNextFileW(h, &d));
    le = GetLastError();
    FindClose(h);
    if (le != ERROR_NO_MORE_FILES) tell(w, MK_IXW_DENIED, NULL);                      /* the network went away in the middle: what was not seen is not gone */
}

int mk_ixos_walk(const char *folder_utf8, const char *not_utf8, int (*fn)(void *user, int what, const mk_ixos_entry *e), void *user)
{
    walk w;
    wchar_t *p = api_path(folder_utf8);
    memset(&w, 0, sizeof w);
    if (!p) return -1;
    w.cap = wcslen(p) + 1024;
    if (!(w.path = (wchar_t *)malloc(w.cap * sizeof *w.path))) { free(p); return -1; }
    wcscpy(w.path, p);
    free(p);
    w.fn = fn; w.user = user; w.no = not_utf8 ? mk_ixos_fold(not_utf8) : NULL;
    walk_dir(&w, wcslen(w.path), 0);
    free(w.path); free(w.u8); free(w.no);
    return w.stop ? 1 : 0;
}

int mk_ixos_look(const char *path_utf8, mk_ixos_entry *e)
{
    WIN32_FILE_ATTRIBUTE_DATA d;
    wchar_t *w = api_path(path_utf8);
    BOOL ok = w && GetFileAttributesExW(w, GetFileExInfoStandard, &d) && !(d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
    free(w);
    if (!ok) return -1;
    e->path = path_utf8;
    e->size = (unsigned long long)d.nFileSizeHigh << 32 | d.nFileSizeLow;
    e->mtime = (unsigned long long)d.ftLastWriteTime.dwHighDateTime << 32 | d.ftLastWriteTime.dwLowDateTime;
    e->away = (d.dwFileAttributes & (FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS | FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_OFFLINE)) != 0;
    return 0;
}

/* ---------------------------------------------------------------- worker processes */

struct mk_ixos_child { HANDLE proc, job, to, from; volatile LONG dead; };

static int console_image(void)
{
    const unsigned char *b = (const unsigned char *)GetModuleHandleW(NULL);
    const IMAGE_NT_HEADERS64 *nt = (const IMAGE_NT_HEADERS64 *)(b + ((const IMAGE_DOS_HEADER *)b)->e_lfanew);
    return nt->OptionalHeader.Subsystem == IMAGE_SUBSYSTEM_WINDOWS_CUI;
}

mk_ixos_child *mk_ixos_child_new(size_t memory)
{
    mk_ixos_child *c = (mk_ixos_child *)calloc(1, sizeof *c);
    wchar_t exe[1200], cmd[1300];
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    STARTUPINFOEXW si;
    PROCESS_INFORMATION pi;
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION jl;
    HANDLE in_r = NULL, out_w = NULL, nul = INVALID_HANDLE_VALUE, give[3];
    SIZE_T need = 0;
    DWORD n = GetModuleFileNameW(NULL, exe, 1200);
    BOOL ok = FALSE;
    memset(&si, 0, sizeof si); memset(&pi, 0, sizeof pi); memset(&jl, 0, sizeof jl);
    if (!c || n == 0 || n >= 1200) { free(c); return NULL; }
    _snwprintf(cmd, 1300, L"\"%ls\"%ls index worker", exe, console_image() ? L"" : L" --cli");
    cmd[1299] = 0;
    nul = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, NULL);
    if (CreatePipe(&in_r, &c->to, &sa, 1 << 16) && CreatePipe(&c->from, &out_w, &sa, 1 << 20)) {
        SetHandleInformation(c->to, HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(c->from, HANDLE_FLAG_INHERIT, 0);
        give[0] = in_r; give[1] = out_w; give[2] = nul;                                /* only these three are handed down: another worker's pipe would otherwise stay open in this one */
        InitializeProcThreadAttributeList(NULL, 1, 0, &need);
        si.StartupInfo.cb = sizeof si;
        si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        si.StartupInfo.hStdInput = in_r; si.StartupInfo.hStdOutput = out_w; si.StartupInfo.hStdError = nul != INVALID_HANDLE_VALUE ? nul : NULL;
        si.lpAttributeList = (LPPROC_THREAD_ATTRIBUTE_LIST)malloc(need ? need : 1);
        if (si.lpAttributeList && InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &need)) {
            if (UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, give, (nul != INVALID_HANDLE_VALUE ? 3 : 2) * sizeof *give, NULL, NULL))
                ok = CreateProcessW(exe, cmd, NULL, NULL, TRUE, CREATE_SUSPENDED | CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS | EXTENDED_STARTUPINFO_PRESENT, NULL, NULL, &si.StartupInfo, &pi);
            DeleteProcThreadAttributeList(si.lpAttributeList);
        }
        free(si.lpAttributeList);
    }
    if (ok) {
        c->proc = pi.hProcess;
        c->job = CreateJobObjectW(NULL, NULL);
        jl.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION | JOB_OBJECT_LIMIT_ACTIVE_PROCESS | (memory ? JOB_OBJECT_LIMIT_PROCESS_MEMORY : 0);
        jl.BasicLimitInformation.ActiveProcessLimit = 1;                               /* it starts nothing itself */
        jl.ProcessMemoryLimit = memory;
        ok = c->job && SetInformationJobObject(c->job, JobObjectExtendedLimitInformation, &jl, sizeof jl) && AssignProcessToJobObject(c->job, pi.hProcess);
        if (ok) ResumeThread(pi.hThread); else TerminateProcess(pi.hProcess, 1);
        CloseHandle(pi.hThread);
    }
    if (in_r) CloseHandle(in_r);
    if (out_w) CloseHandle(out_w);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    if (!ok) { mk_ixos_child_free(c); return NULL; }
    return c;
}

int mk_ixos_update_later(const char *dir_utf8, const char *path_utf8)
{
    wchar_t exe[1200], *cmd = (wchar_t *)malloc(8000 * sizeof(wchar_t)), *d = wide(dir_utf8), *p = path_utf8 ? wide(path_utf8) : NULL;
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    DWORD n = GetModuleFileNameW(NULL, exe, 1200);
    int rc = -1;
    memset(&si, 0, sizeof si); memset(&pi, 0, sizeof pi);
    si.cb = sizeof si;
    if (cmd && d && (p || !path_utf8) && n > 0 && n < 1200 && wcslen(d) < 2000 && (!p || wcslen(p) < 4000)) {        /* neither path can hold a quotation mark, and neither ends in a backslash */
        _snwprintf(cmd, 8000, p ? L"\"%ls\"%ls index update --wait --dir \"%ls\" --file \"%ls\"" : L"\"%ls\"%ls index update --wait --dir \"%ls\"", exe, console_image() ? L"" : L" --cli", d, p ? p : L"");
        cmd[7999] = 0;
        if (CreateProcessW(exe, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS, NULL, NULL, &si, &pi)) { CloseHandle(pi.hThread); CloseHandle(pi.hProcess); rc = 0; }
    }
    free(cmd); free(d); free(p);
    return rc;
}

int mk_ixos_child_send(mk_ixos_child *c, const void *p, size_t n)
{
    const char *b = (const char *)p;
    while (n > 0) {
        DWORD done = 0;
        if (!WriteFile(c->to, b, n > 65536 ? 65536 : (DWORD)n, &done, NULL) || !done) return -1;
        b += done; n -= done;
    }
    return 0;
}

static int read_all(HANDLE h, void *p, size_t n)
{
    char *b = (char *)p;
    while (n > 0) {
        DWORD done = 0;
        if (!ReadFile(h, b, n > (1u << 20) ? (1u << 20) : (DWORD)n, &done, NULL) || !done) return -1;
        b += done; n -= done;
    }
    return 0;
}

int mk_ixos_child_read(mk_ixos_child *c, void *p, size_t n) { return read_all(c->from, p, n); }
void mk_ixos_child_kill(mk_ixos_child *c) { if (c && !InterlockedExchange(&c->dead, 1)) TerminateProcess(c->proc, 1); }

void mk_ixos_child_free(mk_ixos_child *c)
{
    if (!c) return;
    if (c->to) CloseHandle(c->to);                                                     /* the end of its input: it ends by itself */
    if (c->proc) {
        if (WaitForSingleObject(c->proc, c->dead ? 5000 : 1500) != WAIT_OBJECT_0) TerminateProcess(c->proc, 1);
        CloseHandle(c->proc);
    }
    if (c->from) CloseHandle(c->from);
    if (c->job) CloseHandle(c->job);
    free(c);
}

int mk_ixos_in(void *p, size_t n) { return read_all(GetStdHandle(STD_INPUT_HANDLE), p, n); }

int mk_ixos_out(const void *p, size_t n)
{
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    const char *b = (const char *)p;
    while (n > 0) {
        DWORD done = 0;
        if (!WriteFile(h, b, n > (1u << 20) ? (1u << 20) : (DWORD)n, &done, NULL) || !done) return -1;
        b += done; n -= done;
    }
    return 0;
}

void mk_ixos_worker_begin(void) { SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX); }
