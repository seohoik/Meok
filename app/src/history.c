/* history.c: history.tsv, session.tsv and the single-file mutex (design 4.8, 5.9, 4.1). WP-1.15.
 *
 * Files. `#meok-history v1`, then one line per file: path, last_opened_utc, open_count, pinned, last_page, zoom, scroll_y,
 * missing_since_utc (tab separated; Windows file names cannot hold a tab). `#meok-session v1`: pid, path, page. Both are rewritten whole
 * (temp file, FlushFileBuffers, MoveFileExW) under the named mutex `Local\Meok.history`: take the mutex, read the file, change the one
 * entry, write, release. Several Meok processes can therefore update at once and none loses an entry (T-HIST-04). No handle outlives a
 * call, so a profile on a network share stays unlocked.
 *
 * Threads (design 4.2, B17). The UI thread never touches a profile file and never waits for the mutex: it queues an operation and the
 * writer thread does the read-modify-write; the answer is a snapshot (WM_MK_HISTORY) that replaces the UI's copy. A second thread asks
 * "does this file still exist?", because a stat on a dead network drive can take half a minute and must not hold up a write.
 * Nothing is read or written before the first paint (hist_go is called from the idle after it) and a run without a profile does nothing.
 *
 * A refused write is not a lost change (WP-3.7, carried C57). When the temp file or the replace is refused for a moment (another program holds the
 * file: access denied, sharing or lock violation) the writer repeats the whole cycle for up to HIST_RETRY_MS, outside the mutex. When the budget runs
 * out the operation is KEPT (at most KEPT_CAP, the oldest dropped and counted) and tried again, oldest first and before anything newer, after a gap that
 * doubles from 2 s to 30 s, and once more at exit. A read that is refused is never taken for an empty file: the cycle waits and tries again instead
 * of writing one entry over a history it could not read. The UI thread never sleeps for any of it.
 *
 * Single-file mutex (4.1): `Local\Meok.doc.<FNV-1a 64 of the lower-cased full path>`; the owner marks its frame window with a window
 * property holding that hash, a second process finds the window by it, sends WM_COPYDATA (page, path) and leaves. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>

#include "history.h"

#include <shlobj.h>

#define HIST_CAP     500                                  /* unpinned entries kept (design 4.8) */
#define SESS_CAP     40
#define KEPT_CAP     256                                  /* operations kept after a spent budget (WP-3.7); a dead profile folder cannot grow this */
#define KEPT_GAP0    2000                                 /* ms before the first new try of a kept operation, doubling to KEPT_GAP_MAX */
#define KEPT_GAP_MAX 30000
#define COPY_MAGIC   0x4D4B4F50u                          /* 'MKOP' */

enum { HO_LOAD, HO_TOUCH, HO_VIEW, HO_PIN, HO_REMOVE, HO_CLEAR, HO_MISSING, HO_RELOCATE, HO_IMPORT, HO_SESS_SET, HO_SESS_DEL, HO_SESS_DROP };
typedef struct { int op, a, pid; char *path, *path2; char zoom[16]; float f; } HOp;
typedef struct { hist_entry *e; int n, cap; } HList;
typedef struct { hist_unclosed *s; int n, cap; } SList;

static struct {
    wchar_t           dir[520], hfile[560], sfile[560];
    char              dir_u8[1040];
    int               enabled, explicit_profile, started, stop, debounce;
    HWND              frame;
    HANDLE            mutex, thread, ev, cthread, cev;
    CRITICAL_SECTION  cs;
    HOp              *q;
    int               nq, qcap, running, want_snap;
    volatile LONG     pending;
    unsigned          seq_out;
    /* counters (state file) */
    int               writes, cycles, snaps, errors, lock_timeouts, lock_contended, imported;
    /* WP-3.7: a refused write is waited out, then kept (writer thread; the UI thread only reads the counters for the state file) */
    hist_iostat       io;
    int               retry_ms, kept_n, kept_cap, dropped, replayed;
    HOp              *kept;
    unsigned long long next_retry;                                        /* GetTickCount64() when the kept operations are tried again */
    int               kept_gap;
    int               reread_gap;                                         /* 1.1: a list could not be read: ms until it is read again (0: nothing to read again) */
    unsigned long long next_reread;
    double            snap_ms;                                        /* app_ms() when the first snapshot reached the UI thread */
    char              last_error[64];
    /* the checker */
    char            **cq;
    int               ncq, ccap, crunning;
    /* UI-thread copy */
    hist_snap        *snap;
    int               loaded;
    /* session of this process */
    char              sess_path[1040];
} H;

static unsigned long long g_ex_keys[2048];                /* last known "exists" per path hash: 0 unknown, 1 present, 2 missing (UI thread only) */
static unsigned char g_ex_val[2048];

/* ------------------------------------------------------------------ small helpers */

static void now_iso(char *out)
{
    SYSTEMTIME s;
    GetSystemTime(&s);
    snprintf(out, 32, "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", s.wYear, s.wMonth, s.wDay, s.wHour, s.wMinute, s.wSecond, s.wMilliseconds);
}

int hist_parse_time(const char *iso, FILETIME *ft)
{
    SYSTEMTIME s;
    int ms = 0;
    memset(&s, 0, sizeof s);
    if (sscanf(iso, "%hd-%hd-%hdT%hd:%hd:%hd.%d", &s.wYear, &s.wMonth, &s.wDay, &s.wHour, &s.wMinute, &s.wSecond, &ms) < 6) return 0;
    s.wMilliseconds = (WORD)ms;
    return SystemTimeToFileTime(&s, ft) != 0;
}

static unsigned long long fnv64(const char *s, int lower)
{
    unsigned long long h = 1469598103934665603ULL;
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (lower && c >= 'A' && c <= 'Z') c = (unsigned char)(c + 32);
        h = (h ^ c) * 1099511628211ULL;
    }
    return h;
}

void hist_path_utf8(const wchar_t *w, char *out, size_t cap)
{
    wchar_t full[1040];
    DWORD n = GetFullPathNameW(w, 1040, full, NULL);
    if (n == 0 || n >= 1040) _snwprintf(full, 1040, L"%ls", w);
    if (!WideCharToMultiByte(CP_UTF8, 0, full, -1, out, (int)cap, NULL, NULL)) out[0] = 0;
}

static int path_eq(const char *a, const char *b) { return !_stricmp(a, b); }
const char *hist_profile(void) { return H.dir_u8; }
int hist_enabled(void) { return H.enabled; }
int hist_loaded(void) { return H.loaded; }
int hist_test_profile(void) { return H.explicit_profile; }
void hist_set_debounce(int ms) { H.debounce = ms; }
int hist_debounce(void) { return H.debounce; }

/* ------------------------------------------------------------------ the named mutex */

int hist_lock(void)
{
    DWORD r;
    if (!H.mutex) return 0;
    r = WaitForSingleObject(H.mutex, 0);
    if (r == WAIT_TIMEOUT) { H.lock_contended++; r = WaitForSingleObject(H.mutex, 5000); }   /* another process holds it: counted, then waited for */
    /* WAIT_ABANDONED: its owner died; we own it now and the file is whole (temp file, then rename) */
    if (r == WAIT_OBJECT_0 || r == WAIT_ABANDONED) return 1;
    H.lock_timeouts++;
    return 0;
}

void hist_unlock(void) { if (H.mutex) ReleaseMutex(H.mutex); }

/* ------------------------------------------------------------------ init */

int hist_init(const char *profile_utf8, int test_profile)
{
    wchar_t name[96];
    memset(&H, 0, sizeof H);
    H.debounce = 5000;
    H.retry_ms = HIST_RETRY_MS;
    InitializeCriticalSection(&H.cs);
    if (!profile_utf8 || !profile_utf8[0]) return 0;
    MultiByteToWideChar(CP_UTF8, 0, profile_utf8, -1, H.dir, 520);
    snprintf(H.dir_u8, sizeof H.dir_u8, "%s", profile_utf8);
    _snwprintf(H.hfile, 560, L"%ls\\history.tsv", H.dir);
    _snwprintf(H.sfile, 560, L"%ls\\session.tsv", H.dir);
    H.enabled = 1;
    H.explicit_profile = test_profile;
    settings_set_dir(H.dir);
    /* the real name, Local\Meok.history; a --test-profile-dir run gets a suffix so a test never queues behind a real instance or another test */
    if (test_profile) _snwprintf(name, 96, L"Local\\Meok.history.t%08x", (unsigned)fnv64(profile_utf8, 1));
    else _snwprintf(name, 96, L"Local\\Meok.history");
    H.mutex = CreateMutexW(NULL, FALSE, name);
    return 1;
}

/* ------------------------------------------------------------------ reading and writing the files */

/* WP-4.8 (C153 / R18), self-test only (`read-fail`): bit 1 history.tsv, 2 session.tsv, 4 settings.ini read as a file that opens but whose ReadFile fails. */
static volatile LONG g_test_read_fail;
void hist_test_read_fail(unsigned mask) { InterlockedExchange(&g_test_read_fail, (LONG)mask); }
unsigned hist_test_read_fail_mask(void) { return (unsigned)g_test_read_fail; }

/* `*err` is the Windows error of a failed open OR post-open read failure (0 when read succeeded). A file that exists whose open or read fails is NEVER treated as an empty file (WP-4.8, C153 / R18). */
static char *read_file_ex(const wchar_t *path, int *exists, DWORD *err)
{
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    LARGE_INTEGER sz;
    char *buf = NULL;
    DWORD got = 0, rerr = 0;
    *exists = h != INVALID_HANDLE_VALUE;
    if (h == INVALID_HANDLE_VALUE) {
        if (err) *err = GetLastError();
        return NULL;
    }
    if (g_test_read_fail && ((g_test_read_fail & 1 && !_wcsicmp(path, H.hfile)) || (g_test_read_fail & 2 && !_wcsicmp(path, H.sfile)))) { CloseHandle(h); if (err) *err = ERROR_READ_FAULT; return NULL; }
    if (!GetFileSizeEx(h, &sz)) { rerr = GetLastError(); if (!rerr) rerr = ERROR_READ_FAULT; }
    else if (sz.QuadPart >= (64 << 20)) rerr = ERROR_FILE_TOO_LARGE;
    else if ((buf = (char *)malloc((size_t)sz.QuadPart + 1)) == NULL) rerr = ERROR_NOT_ENOUGH_MEMORY;
    else if (sz.QuadPart > 0 && !ReadFile(h, buf, (DWORD)sz.QuadPart, &got, NULL)) { rerr = GetLastError(); if (!rerr) rerr = ERROR_READ_FAULT; free(buf); buf = NULL; got = 0; }
    else buf[got] = 0;
    CloseHandle(h);
    if (err) *err = rerr;
    if (buf && got >= 3 && (unsigned char)buf[0] == 0xEF && (unsigned char)buf[1] == 0xBB && (unsigned char)buf[2] == 0xBF) memmove(buf, buf + 3, got - 2);
    return buf;
}

static char *read_file(const wchar_t *path, int *exists) { return read_file_ex(path, exists, NULL); }

/* ---- the profile's writes (WP-3.7, carried C57): one attempt, and the wait between attempts */

int hist_io_transient(DWORD err) { return err == ERROR_ACCESS_DENIED || err == ERROR_SHARING_VIOLATION || err == ERROR_LOCK_VIOLATION; }

/* The new bytes go to `<path>.tmp`, are flushed, and replace `path` in one step. On failure the temp file is gone and `path` is as it was; GetLastError() says why. */
int hist_write_once(const wchar_t *path, const char *data, size_t n)
{
    wchar_t tmp[580], dir[580], *sl;
    HANDLE h;
    DWORD done = 0, err = 0;
    int ok;
    _snwprintf(tmp, 580, L"%ls.tmp", path);
    h = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE && GetLastError() == ERROR_PATH_NOT_FOUND) {      /* the first write into a new profile */
        _snwprintf(dir, 580, L"%ls", path);
        if ((sl = wcsrchr(dir, L'\\')) != NULL) { *sl = 0; SHCreateDirectoryExW(NULL, dir, NULL); }
        h = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    }
    if (h == INVALID_HANDLE_VALUE) return 0;
    ok = WriteFile(h, data, (DWORD)n, &done, NULL) && done == n && FlushFileBuffers(h);
    if (!ok) err = GetLastError();
    CloseHandle(h);
    if (ok) { ok = MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH); if (!ok) err = GetLastError(); }
    if (!ok) { DeleteFileW(tmp); SetLastError(err); }
    return ok;
}

void hist_retry_begin(hist_retry *r, int budget_ms, hist_iostat *st)
{
    r->t0 = app_ms();
    r->budget = budget_ms;
    r->step = 0;
    r->st = st;
}

/* 10, 20, 40, 80 ms, then 160 ms steps (clipped to what is left of the budget): eleven tries in a second, the first ones close together because most holds are over in a few milliseconds. */
int hist_retry_next(hist_retry *r, DWORD err)
{
    static const int gap[] = {10, 20, 40, 80, 160};
    double left;
    int ms;
    if (r->budget <= 0 || !hist_io_transient(err)) return 0;
    left = r->budget - (app_ms() - r->t0);
    if (left <= 0) { if (r->st) InterlockedIncrement(&r->st->giveups); return 0; }
    ms = gap[r->step < 4 ? r->step : 4];
    r->step++;
    if ((double)ms > left) ms = (int)left + 1;
    Sleep((DWORD)ms);
    if (r->st) InterlockedIncrement(&r->st->retries);
    return 1;
}

static void hl_free(HList *l) { int i; for (i = 0; i < l->n; i++) free(l->e[i].path); free(l->e); memset(l, 0, sizeof *l); }

static hist_entry *hl_add(HList *l, const char *path)
{
    hist_entry *e;
    if (l->n == l->cap) { l->cap = l->cap ? l->cap * 2 : 64; l->e = (hist_entry *)realloc(l->e, (size_t)l->cap * sizeof *l->e); }
    e = &l->e[l->n++];
    memset(e, 0, sizeof *e);
    e->path = _strdup(path);
    e->exists = -1;
    return e;
}

static int hl_find(const HList *l, const char *path) { int i; for (i = 0; i < l->n; i++) if (path_eq(l->e[i].path, path)) return i; return -1; }
static void hl_del(HList *l, int i) { free(l->e[i].path); memmove(&l->e[i], &l->e[i + 1], (size_t)(l->n - i - 1) * sizeof *l->e); l->n--; }

/* Parses history.tsv. Returns 0 when the file is a version this code does not know (it is then left alone), 1 otherwise. */
static int hl_parse(char *txt, HList *l)
{
    char *cur = txt;
    int first = 1;
    while (cur && *cur) {
        char *nl = strchr(cur, '\n'), *f[8], *p;
        int nf = 0;
        if (nl) *nl = 0;
        p = cur + strlen(cur);
        while (p > cur && p[-1] == '\r') *--p = 0;
        if (first && cur[0] == '#') { first = 0; if (strncmp(cur, "#meok-history v1", 16)) return 0; }
        else if (cur[0] && cur[0] != '#') {
            for (p = cur; nf < 8; ) { f[nf++] = p; p = strchr(p, '\t'); if (!p) break; *p++ = 0; }
            if (f[0][0]) {
                hist_entry *e = hl_add(l, f[0]);
                if (nf > 1) snprintf(e->opened, sizeof e->opened, "%s", f[1]);
                e->count = nf > 2 ? atoi(f[2]) : 1;
                e->pinned = nf > 3 ? atoi(f[3]) != 0 : 0;
                e->page = nf > 4 ? atoi(f[4]) : 1;
                if (e->page < 1) e->page = 1;
                if (nf > 5) snprintf(e->zoom, sizeof e->zoom, "%s", f[5]);
                e->scroll = nf > 6 ? (float)atof(f[6]) : 0.0f;
                if (nf > 7) snprintf(e->missing, sizeof e->missing, "%s", f[7]);
            }
            first = 0;
        } else if (cur[0] == '#') first = 0;
        cur = nl ? nl + 1 : NULL;
    }
    return 1;
}

static void hl_cap(HList *l)                                      /* at most HIST_CAP unpinned entries: the oldest go */
{
    for (;;) {
        int i, unpinned = 0, oldest = -1;
        for (i = 0; i < l->n; i++) if (!l->e[i].pinned) { unpinned++; if (oldest < 0 || strcmp(l->e[i].opened, l->e[oldest].opened) < 0) oldest = i; }
        if (unpinned <= HIST_CAP) return;
        hl_del(l, oldest);
    }
}

static int hl_write(const HList *l)
{
    size_t cap = 64, n = 0;
    char *b;
    int i, ok;
    for (i = 0; i < l->n; i++) cap += strlen(l->e[i].path) + 160;
    b = (char *)malloc(cap);
    if (!b) return 0;
    n += (size_t)snprintf(b, cap, "#meok-history v1\n");
    for (i = 0; i < l->n; i++) {
        const hist_entry *e = &l->e[i];
        n += (size_t)snprintf(b + n, cap - n, "%s\t%s\t%d\t%d\t%d\t%s\t%.1f\t%s\n", e->path, e->opened, e->count, e->pinned, e->page, e->zoom, e->scroll, e->missing);
    }
    ok = hist_write_once(H.hfile, b, n);
    { DWORD err = GetLastError(); free(b); SetLastError(err); }                  /* the caller reads why */
    return ok;
}

/* ---- session.tsv */

static int pid_alive(int pid)
{
    HANDLE h;
    DWORD code = 0;
    int alive = 0;
    if (pid == (int)GetCurrentProcessId()) return 1;
    h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)pid);
    if (!h) return GetLastError() == ERROR_ACCESS_DENIED;          /* no such process: gone; refused: it is somebody else's and alive */
    if (GetExitCodeProcess(h, &code) && code == STILL_ACTIVE) {
        wchar_t img[520];
        DWORD n = 520;
        const wchar_t *base;
        alive = 1;
        if (QueryFullProcessImageNameW(h, 0, img, &n) && (base = wcsrchr(img, L'\\')) != NULL) alive = _wcsnicmp(base + 1, L"meok", 4) == 0;   /* a recycled pid is not a Meok */
    }
    CloseHandle(h);
    return alive;
}

static void sl_free(SList *l) { int i; for (i = 0; i < l->n; i++) free(l->s[i].path); free(l->s); memset(l, 0, sizeof *l); }

static void sl_add(SList *l, int pid, const char *path, int page)
{
    if (l->n == l->cap) { l->cap = l->cap ? l->cap * 2 : 16; l->s = (hist_unclosed *)realloc(l->s, (size_t)l->cap * sizeof *l->s); }
    l->s[l->n].pid = pid; l->s[l->n].page = page < 1 ? 1 : page; l->s[l->n].path = _strdup(path);
    l->n++;
}

static void sl_del(SList *l, int i) { free(l->s[i].path); memmove(&l->s[i], &l->s[i + 1], (size_t)(l->n - i - 1) * sizeof *l->s); l->n--; }

/* `*status` (when given): 0 ok or genuinely missing, 1 transient hold (retry), 2 post-open or hard read failure (write nothing, WP-4.8 C153 / R18). */
static void sl_load(SList *l, int *status, DWORD *err_out)
{
    int ex = 0;
    DWORD err = 0;
    char *txt = read_file_ex(H.sfile, &ex, &err), *cur = txt;
    if (err_out) *err_out = err;
    if (status) {
        if (txt || (!ex && (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND))) *status = 0;
        else if (hist_io_transient(err)) *status = 1;
        else *status = 2;
    }
    while (cur && *cur) {
        char *nl = strchr(cur, '\n'), *t1, *t2;
        if (nl) *nl = 0;
        if (cur[0] && cur[0] != '#' && (t1 = strchr(cur, '\t')) != NULL) {
            *t1++ = 0;
            t2 = strrchr(t1, '\t');
            if (t2) { *t2++ = 0; if (atoi(cur) > 0 && t1[0]) sl_add(l, atoi(cur), t1, atoi(t2)); }
        }
        cur = nl ? nl + 1 : NULL;
    }
    free(txt);
}

static int sl_write(const SList *l)
{
    size_t cap = 64, n = 0;
    char *b;
    int i, ok;
    for (i = 0; i < l->n; i++) cap += strlen(l->s[i].path) + 40;
    b = (char *)malloc(cap);
    if (!b) return 0;
    n += (size_t)snprintf(b, cap, "#meok-session v1\n");
    for (i = 0; i < l->n; i++) n += (size_t)snprintf(b + n, cap - n, "%d\t%s\t%d\n", l->s[i].pid, l->s[i].path, l->s[i].page);
    ok = hist_write_once(H.sfile, b, n);
    { DWORD err = GetLastError(); free(b); SetLastError(err); }
    return ok;
}

/* ---- the import of SumatraPDF's settings (read only; nothing is written to its file) */

static void import_sumatra(const char *file_utf8, HList *l, int *added)
{
    wchar_t wp[1040];
    int ex, depth = 0, in_states = 0, have = 0, count = 0, pinned = 0, page = 1, nrec = 0, i, order = 0;
    char path[1040] = "", *txt, *cur;
    struct { char path[1040]; int count, pinned, page; } *rec = NULL;
    MultiByteToWideChar(CP_UTF8, 0, file_utf8, -1, wp, 1040);
    txt = read_file(wp, &ex);
    if (!txt) return;
    for (cur = txt; *cur; ) {
        char *nl = strchr(cur, '\n'), *s = cur, *e;
        if (nl) *nl = 0;
        while (*s == ' ' || *s == '\t') s++;
        e = s + strlen(s);
        while (e > s && (e[-1] == '\r' || e[-1] == ' ' || e[-1] == '\t')) *--e = 0;
        if (!strcmp(s, "[") || (e > s && e[-1] == '[')) {
            if (depth == 0 && !strncmp(s, "FileStates", 10)) in_states = 1;
            else if (in_states && depth == 1) { have = 1; path[0] = 0; count = 0; pinned = 0; page = 1; }
            depth++;
        } else if (!strcmp(s, "]")) {
            depth--;
            if (in_states && depth == 1 && have && path[0]) {                      /* one record done */
                rec = realloc(rec, (size_t)(nrec + 1) * sizeof *rec);
                snprintf(rec[nrec].path, sizeof rec[nrec].path, "%s", path);
                rec[nrec].count = count; rec[nrec].pinned = pinned; rec[nrec].page = page;
                nrec++;
                have = 0;
            }
            if (depth == 0) in_states = 0;
        } else if (in_states && depth == 2 && have) {
            if (!strncmp(s, "FilePath = ", 11)) snprintf(path, sizeof path, "%s", s + 11);
            else if (!strncmp(s, "OpenCount = ", 12)) count = atoi(s + 12);
            else if (!strncmp(s, "IsPinned = ", 11)) pinned = !strncmp(s + 11, "true", 4);
            else if (!strncmp(s, "PageNo = ", 9)) page = atoi(s + 9);
        }
        cur = nl ? nl + 1 : cur + strlen(cur);
    }
    for (i = 0; i < nrec; i++) {                                                  /* Sumatra lists the most recent file first */
        int at = hl_find(l, rec[i].path);
        hist_entry *e;
        if (at >= 0) { e = &l->e[at]; if (rec[i].count > e->count) e->count = rec[i].count; if (rec[i].pinned) e->pinned = 1; continue; }
        e = hl_add(l, rec[i].path);
        snprintf(e->opened, sizeof e->opened, "2000-01-01T00:00:00.%03dZ", nrec - 1 - i < 1000 ? nrec - 1 - i : 999);   /* no real date: older than any of ours, order kept */
        e->count = rec[i].count > 0 ? rec[i].count : 1;
        e->pinned = rec[i].pinned;
        e->page = rec[i].page < 1 ? 1 : rec[i].page;
        order++;
    }
    *added = order;
    free(rec);
    free(txt);
}

/* ------------------------------------------------------------------ one operation = one locked read-modify-write cycle */

static int remember(void) { return settings_get_int("RememberFiles", 1) != 0; }

/* How one attempt at an operation ended: CYC_RETRY the file or the replace was refused for a moment (`*err` says how: wait and repeat the whole cycle);
 * CYC_LOCK the named mutex was not free in 5 s (the operation is kept); CYC_FAIL a failure that waiting does not cure (counted, the operation is dropped as before). */
enum { CYC_OK, CYC_RETRY, CYC_LOCK, CYC_FAIL };

static int history_attempt(HOp *o, DWORD *err)
{
    HList l = {0};
    int ex, i, changed = 0, known, rc = CYC_OK, imp = 0;
    char *txt, now[32];
    DWORD rerr = 0;
    if (o->op == HO_LOAD) return CYC_OK;
    if (!hist_lock()) return CYC_LOCK;
    txt = read_file_ex(H.hfile, &ex, &rerr);
    if (!txt) {
        if (hist_io_transient(rerr)) { hist_unlock(); *err = rerr; return CYC_RETRY; }   /* held by another program: wait and try again */
        if (ex || (rerr != ERROR_FILE_NOT_FOUND && rerr != ERROR_PATH_NOT_FOUND)) {     /* WP-4.8 (C153 / R18): existing file failed to read (ReadFile/size/OOM) or non-missing open error: write nothing */
            hist_unlock();
            H.errors++;
            snprintf(H.last_error, sizeof H.last_error, "READ_FAILED %lu", (unsigned long)rerr);
            return CYC_FAIL;
        }
    }
    known = txt ? hl_parse(txt, &l) : 1;
    free(txt);
    if (!known) { hl_free(&l); hist_unlock(); H.errors++; snprintf(H.last_error, sizeof H.last_error, "HISTORY_VERSION"); return CYC_FAIL; }
    now_iso(now);
    i = o->path ? hl_find(&l, o->path) : -1;
    switch (o->op) {
    case HO_TOUCH:
        if (!remember()) break;
        if (i < 0) { hist_entry *e = hl_add(&l, o->path); e->page = 1; i = l.n - 1; (void)e; }
        l.e[i].count++;
        snprintf(l.e[i].opened, sizeof l.e[i].opened, "%s", now);
        l.e[i].missing[0] = 0;
        changed = 1;
        break;
    case HO_VIEW:
        if (i < 0 || !remember()) break;
        l.e[i].page = o->a < 1 ? 1 : o->a;
        snprintf(l.e[i].zoom, sizeof l.e[i].zoom, "%s", o->zoom);
        l.e[i].scroll = o->f;
        changed = 1;
        break;
    case HO_PIN:
        if (i < 0) break;
        if (o->a && !l.e[i].pinned) { hist_entry t = l.e[i]; memmove(&l.e[i], &l.e[i + 1], (size_t)(l.n - i - 1) * sizeof t); l.e[l.n - 1] = t; i = l.n - 1; }   /* pinned order = pin order */
        l.e[i].pinned = o->a != 0;
        changed = 1;
        break;
    case HO_REMOVE: if (i >= 0) { hl_del(&l, i); changed = 1; } break;
    case HO_CLEAR: for (i = l.n - 1; i >= 0; i--) if (!l.e[i].pinned) { hl_del(&l, i); changed = 1; } break;
    case HO_MISSING:
        if (i < 0) break;
        if (o->a && !l.e[i].missing[0]) { snprintf(l.e[i].missing, sizeof l.e[i].missing, "%s", now); changed = 1; }
        else if (!o->a && l.e[i].missing[0]) { l.e[i].missing[0] = 0; changed = 1; }
        break;
    case HO_RELOCATE: {
        int j = hl_find(&l, o->path2);
        if (i < 0) break;
        if (j >= 0 && j != i) {                                           /* the new place is already known: fold the old entry into it */
            if (l.e[i].count > l.e[j].count) l.e[j].count = l.e[i].count;
            l.e[j].pinned |= l.e[i].pinned;
            l.e[j].missing[0] = 0;
            hl_del(&l, i);
        } else { free(l.e[i].path); l.e[i].path = _strdup(o->path2); l.e[i].missing[0] = 0; }
        changed = 1;
        break;
    }
    case HO_IMPORT: { import_sumatra(o->path, &l, &imp); changed = 1; break; }
    default: break;
    }
    if (changed) {
        hl_cap(&l);
        if (hl_write(&l)) { H.writes++; H.imported += imp; }
        else { *err = GetLastError(); rc = hist_io_transient(*err) ? CYC_RETRY : CYC_FAIL; if (rc == CYC_FAIL) { H.errors++; snprintf(H.last_error, sizeof H.last_error, "WRITE_FAILED %lu", *err); } }
    }
    if (rc != CYC_RETRY) H.cycles++;
    hist_unlock();
    hl_free(&l);
    return rc;
}

static int session_attempt(HOp *o, DWORD *err)
{
    SList l = {0};
    int i, changed = 0, rc = CYC_OK, rstat = 0;
    DWORD rerr = 0;
    if (!hist_lock()) return CYC_LOCK;
    sl_load(&l, &rstat, &rerr);
    if (rstat == 1) { sl_free(&l); hist_unlock(); *err = rerr ? rerr : ERROR_SHARING_VIOLATION; return CYC_RETRY; }
    if (rstat == 2) { sl_free(&l); hist_unlock(); H.errors++; snprintf(H.last_error, sizeof H.last_error, "SESSION_READ_FAILED %lu", (unsigned long)rerr); return CYC_FAIL; }
    switch (o->op) {
    case HO_SESS_SET:
        if (!remember()) break;
        for (i = l.n - 1; i >= 0; i--) if (l.s[i].pid == o->pid || (path_eq(l.s[i].path, o->path) && !pid_alive(l.s[i].pid))) sl_del(&l, i);
        sl_add(&l, o->pid, o->path, o->a);
        while (l.n > SESS_CAP) sl_del(&l, 0);
        changed = 1;
        break;
    case HO_SESS_DEL: for (i = l.n - 1; i >= 0; i--) if (l.s[i].pid == o->pid) { sl_del(&l, i); changed = 1; } break;
    case HO_SESS_DROP: for (i = l.n - 1; i >= 0; i--) if (!pid_alive(l.s[i].pid)) { sl_del(&l, i); changed = 1; } break;
    default: break;
    }
    if (changed && !sl_write(&l)) {
        *err = GetLastError();
        rc = hist_io_transient(*err) ? CYC_RETRY : CYC_FAIL;
        if (rc == CYC_FAIL) { H.errors++; snprintf(H.last_error, sizeof H.last_error, "SESSION_WRITE_FAILED %lu", *err); }
    }
    hist_unlock();
    sl_free(&l);
    return rc;
}

/* One operation with the wait of WP-3.7. 0: done (applied, or failed for a reason that waiting does not cure, and counted); 1: refused for the whole budget
 * (or the mutex never came free): the caller keeps it. Runs on the writer thread, never on the UI thread. */
static int run_op(HOp *o, int budget_ms)
{
    hist_retry r;
    DWORD err = 0;
    int rc;
    hist_retry_begin(&r, budget_ms, &H.io);
    for (;;) {
        err = 0;
        rc = o->op >= HO_SESS_SET ? session_attempt(o, &err) : history_attempt(o, &err);
        if (rc == CYC_OK || rc == CYC_FAIL) return 0;
        if (rc == CYC_LOCK) { H.errors++; snprintf(H.last_error, sizeof H.last_error, "LOCK_TIMEOUT"); return 1; }
        if (!hist_retry_next(&r, err)) break;
    }
    H.errors++;
    snprintf(H.last_error, sizeof H.last_error, o->op >= HO_SESS_SET ? "SESSION_WRITE_FAILED %lu" : "WRITE_FAILED %lu", err);
    return 1;
}

static void post_snapshot(void)
{
    hist_snap *s = (hist_snap *)calloc(1, sizeof *s);
    HList l = {0};
    SList sl = {0};
    int ex, i, sstat = 0;
    DWORD err = 0;
    char *txt;
    if (!s) return;
    s->no_e = s->no_u = 1;
    if (hist_lock()) {
        txt = read_file_ex(H.hfile, &ex, &err);
        if (txt) hl_parse(txt, &l);
        s->no_e = !txt && (ex || (err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND));
        free(txt);
        sl_load(&sl, &sstat, NULL);
        s->no_u = sstat != 0;
        hist_unlock();
    }
    /* 1.1: a file that another program holds for a moment (a virus check, a backup), or a lock that did not come free, is not an empty list: the home screen lost every recent file until the
     * next change. The window keeps the list it has, and the file is read again soon: after a quarter of a second, then at growing distances up to KEPT_GAP_MAX. */
    if (s->no_e || s->no_u) {
        H.reread_gap = H.reread_gap ? (H.reread_gap * 2 < KEPT_GAP_MAX ? H.reread_gap * 2 : KEPT_GAP_MAX) : 250;
        H.next_reread = GetTickCount64() + (unsigned long long)H.reread_gap;
    } else H.reread_gap = 0;
    s->seq = ++H.seq_out;
    s->n = l.n; s->e = l.e;                                           /* the list is handed over whole */
    for (i = 0; i < sl.n; i++) if (!pid_alive(sl.s[i].pid)) {          /* the unclosed documents: their process is gone (design 4.8) */
        s->u = (hist_unclosed *)realloc(s->u, (size_t)(s->nu + 1) * sizeof *s->u);
        s->u[s->nu].pid = sl.s[i].pid; s->u[s->nu].page = sl.s[i].page; s->u[s->nu].path = _strdup(sl.s[i].path);
        s->nu++;
    }
    sl_free(&sl);
    H.snaps++;
    InterlockedIncrement(&H.pending);
    if (!H.frame || !PostMessageW(H.frame, WM_MK_HISTORY, 0, (LPARAM)s)) { InterlockedDecrement(&H.pending); hist_snap_free(s); }
}

/* ---- kept operations (WP-3.7): writer thread only, except that the state file reads the counts */

static void kept_free(HOp *o) { free(o->path); free(o->path2); }

static void kept_gap_up(void)                                              /* the profile is still refusing: wait longer before the next try, up to 30 s */
{
    H.kept_gap = H.kept_gap ? (H.kept_gap * 2 < KEPT_GAP_MAX ? H.kept_gap * 2 : KEPT_GAP_MAX) : KEPT_GAP0;
    H.next_retry = GetTickCount64() + (unsigned long long)H.kept_gap;
}

static void kept_add(const HOp *o)                                         /* takes over the strings of `o` */
{
    if (H.kept_n == KEPT_CAP) { kept_free(&H.kept[0]); memmove(H.kept, H.kept + 1, (size_t)(H.kept_n - 1) * sizeof *H.kept); H.kept_n--; H.dropped++; }   /* the oldest goes, counted */
    if (H.kept_n == H.kept_cap) { H.kept_cap = H.kept_cap ? H.kept_cap * 2 : 16; H.kept = (HOp *)realloc(H.kept, (size_t)H.kept_cap * sizeof *H.kept); }
    H.kept[H.kept_n++] = *o;
}

/* The kept operations again, oldest first, until one is refused for a whole budget again (the rest wait: the profile is evidently stuck). */
static void replay_kept(void)
{
    while (H.kept_n > 0) {
        HOp o = H.kept[0];                                                 /* a copy: the entry stays in the list until it is done */
        if (run_op(&o, H.retry_ms)) { kept_gap_up(); return; }
        memmove(H.kept, H.kept + 1, (size_t)(H.kept_n - 1) * sizeof *H.kept);
        H.kept_n--;
        H.replayed++;
        H.want_snap = 1;
        kept_free(&o);
    }
    H.kept_gap = 0;
}

static void drain_ops(int final)
{
    if (H.kept_n > 0 && (final || GetTickCount64() >= H.next_retry)) {
        EnterCriticalSection(&H.cs); H.running = 1; LeaveCriticalSection(&H.cs);
        replay_kept();                                                     /* what was refused earlier goes first: the order of the changes is kept */
    }
    for (;;) {
        HOp o;
        int kept;
        EnterCriticalSection(&H.cs);
        if (H.nq == 0) { H.running = 0; LeaveCriticalSection(&H.cs); return; }
        o = H.q[0];
        memmove(H.q, H.q + 1, (size_t)(H.nq - 1) * sizeof o);
        H.nq--;
        H.running = 1;
        LeaveCriticalSection(&H.cs);
        if (H.kept_n > 0) { kept_add(&o); H.want_snap = 1; continue; }     /* behind an operation that is still refused: it waits its turn, unattempted */
        kept = run_op(&o, H.retry_ms);
        H.want_snap = 1;
        if (kept) { kept_add(&o); kept_gap_up(); continue; }
        kept_free(&o);
    }
}

static DWORD WINAPI writer_main(void *arg)
{
    (void)arg;
    for (;;) {
        DWORD wait = INFINITE;
        int final;
        if (H.kept_n > 0) { unsigned long long now = GetTickCount64(); wait = H.next_retry > now ? (DWORD)(H.next_retry - now) : 0; }
        if (H.reread_gap > 0) { unsigned long long now = GetTickCount64(); DWORD w = H.next_reread > now ? (DWORD)(H.next_reread - now) : 0; if (w < wait) wait = w; }
        WaitForSingleObject(H.ev, wait);
        EnterCriticalSection(&H.cs);
        final = H.stop;
        LeaveCriticalSection(&H.cs);
        drain_ops(final);                                                  /* at the exit (`final`): the kept operations get one more try, whatever the gap */
        if (H.want_snap || (H.reread_gap > 0 && !final && GetTickCount64() >= H.next_reread)) { H.want_snap = 0; post_snapshot(); }
        EnterCriticalSection(&H.cs);
        if (H.stop && H.nq == 0) { LeaveCriticalSection(&H.cs); break; }
        LeaveCriticalSection(&H.cs);
    }
    return 0;
}

static void enqueue(HOp *o)
{
    if (!H.enabled) { free(o->path); free(o->path2); return; }       /* before the first paint an operation is kept and runs when the writer starts */
    EnterCriticalSection(&H.cs);
    if (H.nq == H.qcap) { H.qcap = H.qcap ? H.qcap * 2 : 32; H.q = (HOp *)realloc(H.q, (size_t)H.qcap * sizeof *H.q); }
    H.q[H.nq++] = *o;
    LeaveCriticalSection(&H.cs);
    if (H.ev) SetEvent(H.ev);
}

static HOp mkop(int op, const char *path) { HOp o; memset(&o, 0, sizeof o); o.op = op; o.path = path ? _strdup(path) : NULL; return o; }

void hist_go(void)
{
    if (!H.enabled || H.started) return;
    H.started = 1;
    H.frame = frame_hwnd();
    H.ev = CreateEventW(NULL, FALSE, TRUE, NULL);                    /* signalled: load at once, then whatever was queued */
    H.want_snap = 1;
    H.thread = CreateThread(NULL, 0, writer_main, NULL, 0, NULL);
}

void hist_stop(void)
{
    if (!H.enabled || !H.started) return;
    EnterCriticalSection(&H.cs);
    H.stop = 1;
    LeaveCriticalSection(&H.cs);
    SetEvent(H.ev);
    WaitForSingleObject(H.thread, 1500);
}

int hist_busy(void)
{
    int b;
    if (!H.enabled) return 0;
    if (!H.started) return H.nq > 0;
    EnterCriticalSection(&H.cs);
    b = H.nq > 0 || H.running || H.want_snap || H.ncq > 0 || H.crunning;
    LeaveCriticalSection(&H.cs);
    return b || H.pending > 0;
}

/* ------------------------------------------------------------------ the existence checker */

static int is_remote(const char *p)
{
    wchar_t w[1040], root[8];
    MultiByteToWideChar(CP_UTF8, 0, p, -1, w, 1040);
    if (w[0] == L'\\' && w[1] == L'\\') return 1;
    if (!w[0] || w[1] != L':') return 0;
    _snwprintf(root, 8, L"%lc:\\", w[0]);
    return GetDriveTypeW(root) == DRIVE_REMOTE;
}

static int file_exists_w(const wchar_t *w)
{
    DWORD a = GetFileAttributesW(w), e;
    if (a != INVALID_FILE_ATTRIBUTES) return 1;
    e = GetLastError();
    return !(e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND || e == ERROR_BAD_NETPATH || e == ERROR_BAD_NET_NAME || e == ERROR_NETWORK_UNREACHABLE ||
             e == ERROR_NETNAME_DELETED || e == ERROR_NOT_CONNECTED || e == ERROR_DEVICE_NOT_CONNECTED || e == ERROR_INVALID_NAME ||
             e == ERROR_UNEXP_NET_ERR || e == ERROR_REM_NOT_LIST || e == ERROR_NO_NET_OR_BAD_PATH || e == ERROR_DIRECTORY);
}

static DWORD WINAPI checker_main(void *arg)
{
    (void)arg;
    for (;;) {
        char *p = NULL;
        WaitForSingleObject(H.cev, INFINITE);
        for (;;) {
            char **order;
            int n, i, pass;
            EnterCriticalSection(&H.cs);
            n = H.ncq;
            order = H.cq; H.cq = NULL; H.ncq = 0; H.ccap = 0; H.crunning = n > 0;
            LeaveCriticalSection(&H.cs);
            if (n == 0) break;
            for (pass = 0; pass < 2; pass++)                             /* local drives first: a dead share must not hold up the rest */
                for (i = 0; i < n; i++) {
                    hist_exist *x;
                    wchar_t w[1040];
                    p = order[i];
                    if (!p || is_remote(p) != pass) continue;
                    x = (hist_exist *)calloc(1, sizeof *x);
                    snprintf(x->path, sizeof x->path, "%s", p);
                    MultiByteToWideChar(CP_UTF8, 0, p, -1, w, 1040);
                    x->exists = file_exists_w(w);
                    InterlockedIncrement(&H.pending);
                    if (!PostMessageW(H.frame, WM_MK_EXIST, 0, (LPARAM)x)) { InterlockedDecrement(&H.pending); free(x); }
                    free(p);
                    order[i] = NULL;
                }
            free(order);
            EnterCriticalSection(&H.cs);
            H.crunning = 0;
            LeaveCriticalSection(&H.cs);
        }
    }
    return 0;
}

void hist_check(const char **paths, int n)
{
    int i;
    if (!H.enabled || !H.started || n <= 0) return;
    EnterCriticalSection(&H.cs);
    for (i = 0; i < H.ncq; i++) free(H.cq[i]);                            /* a new display replaces what was not yet checked */
    free(H.cq);
    H.cq = (char **)malloc((size_t)n * sizeof(char *));
    H.ccap = n;
    for (i = 0; i < n; i++) H.cq[i] = _strdup(paths[i]);
    H.ncq = n;
    LeaveCriticalSection(&H.cs);
    if (!H.cev) { H.cev = CreateEventW(NULL, FALSE, FALSE, NULL); H.cthread = CreateThread(NULL, 0, checker_main, NULL, 0, NULL); }
    SetEvent(H.cev);
}

/* ------------------------------------------------------------------ the UI thread's copy */

void hist_snap_free(hist_snap *s)
{
    int i;
    if (!s) return;
    for (i = 0; i < s->n; i++) free(s->e[i].path);
    for (i = 0; i < s->nu; i++) free(s->u[i].path);
    free(s->e); free(s->u); free(s);
}

static unsigned ex_slot(unsigned long long k) { return (unsigned)(k & 2047); }
static void ex_set(const char *path, int v)
{
    unsigned long long k = fnv64(path, 1);
    unsigned s = ex_slot(k), i;
    for (i = 0; i < 2048; i++, s = (s + 1) & 2047) if (!g_ex_val[s] || g_ex_keys[s] == k) { g_ex_keys[s] = k; g_ex_val[s] = (unsigned char)(v ? 1 : 2); return; }
}
static int ex_get(const char *path)
{
    unsigned long long k = fnv64(path, 1);
    unsigned s = ex_slot(k), i;
    for (i = 0; i < 2048; i++, s = (s + 1) & 2047) { if (!g_ex_val[s]) return -1; if (g_ex_keys[s] == k) return g_ex_val[s] == 1 ? 1 : 0; }
    return -1;
}

void hist_on_snap(hist_snap *s)
{
    int i;
    InterlockedDecrement(&H.pending);
    if (H.snap && s->no_e) { s->n = H.snap->n; s->e = H.snap->e; H.snap->n = 0; H.snap->e = NULL; }           /* what could not be read this time stays as it was (post_snapshot) */
    if (H.snap && s->no_u) { s->nu = H.snap->nu; s->u = H.snap->u; H.snap->nu = 0; H.snap->u = NULL; }
    for (i = 0; i < s->n; i++) s->e[i].exists = ex_get(s->e[i].path);
    hist_snap_free(H.snap);
    H.snap = s;
    if (!H.loaded) H.snap_ms = app_ms();
    H.loaded = 1;
}

void hist_on_exist(hist_exist *x)
{
    int i;
    InterlockedDecrement(&H.pending);
    ex_set(x->path, x->exists);
    if (H.snap) for (i = 0; i < H.snap->n; i++) if (path_eq(H.snap->e[i].path, x->path)) {
        hist_entry *e = &H.snap->e[i];
        e->exists = x->exists;
        if (x->exists == (e->missing[0] != 0)) { HOp o = mkop(HO_MISSING, x->path); o.a = !x->exists; enqueue(&o); }   /* the file's state differs from what the file says: record it */
    }
    free(x);
}

int hist_count(void) { return H.snap ? H.snap->n : 0; }
const hist_entry *hist_entry_at(int i) { return H.snap && i >= 0 && i < H.snap->n ? &H.snap->e[i] : NULL; }
int hist_unclosed_count(void) { return H.snap ? H.snap->nu : 0; }
const hist_unclosed *hist_unclosed_at(int i) { return H.snap && i >= 0 && i < H.snap->nu ? &H.snap->u[i] : NULL; }

int hist_find(const char *path)
{
    int i;
    if (!H.snap) return -1;
    for (i = 0; i < H.snap->n; i++) if (path_eq(H.snap->e[i].path, path)) return i;
    return -1;
}

static const hist_entry *g_sort_base;
static int cmp_idx(const void *a, const void *b) { return strcmp(g_sort_base[*(const int *)b].opened, g_sort_base[*(const int *)a].opened); }

static int words_match(const wchar_t *hay, wchar_t words[][100], int nw)
{
    int k;
    for (k = 0; k < nw; k++) if (!wcsstr(hay, words[k])) return 0;
    return 1;
}

int hist_list(const wchar_t *filter, int *idx, int max)
{
    wchar_t words[8][100];
    int nw = 0, i, n = 0, np = 0;
    size_t j;
    wchar_t q[300];
    if (!H.snap) return 0;
    _snwprintf(q, 300, L"%ls", filter ? filter : L"");
    for (j = 0; q[j]; ) {
        size_t k = 0;
        while (q[j] == L' ') j++;
        if (!q[j]) break;
        while (q[j] && q[j] != L' ' && k < 99) words[nw][k++] = (wchar_t)towlower(q[j++]);
        while (q[j] && q[j] != L' ') j++;
        words[nw++][k] = 0;
        if (nw == 8) break;
    }
    for (i = 0; i < H.snap->n && n < max; i++) {                       /* pinned first, in file order */
        wchar_t w[1040];
        size_t m;
        if (!H.snap->e[i].pinned) continue;
        MultiByteToWideChar(CP_UTF8, 0, H.snap->e[i].path, -1, w, 1040);
        for (m = 0; w[m]; m++) w[m] = (wchar_t)towlower(w[m]);
        if (words_match(w, words, nw)) idx[n++] = i;
    }
    np = n;
    for (i = 0; i < H.snap->n && n < max; i++) {
        wchar_t w[1040];
        size_t m;
        if (H.snap->e[i].pinned) continue;
        MultiByteToWideChar(CP_UTF8, 0, H.snap->e[i].path, -1, w, 1040);
        for (m = 0; w[m]; m++) w[m] = (wchar_t)towlower(w[m]);
        if (words_match(w, words, nw)) idx[n++] = i;
    }
    g_sort_base = H.snap->e;
    qsort(idx + np, (size_t)(n - np), sizeof idx[0], cmp_idx);
    return n;
}

/* ------------------------------------------------------------------ what the UI asks for */

void hist_touch(const char *path) { HOp o = mkop(HO_TOUCH, path); enqueue(&o); }

void hist_view(const char *path, int page, const char *zoom, float scroll)
{
    HOp o = mkop(HO_VIEW, path);
    o.a = page; o.f = scroll;
    snprintf(o.zoom, sizeof o.zoom, "%s", zoom ? zoom : "");
    enqueue(&o);
}

void hist_pin(const char *path, int on) { HOp o = mkop(HO_PIN, path); o.a = on; enqueue(&o); }
void hist_remove(const char *path) { HOp o = mkop(HO_REMOVE, path); enqueue(&o); }
void hist_relocate(const char *old_path, const char *new_path) { HOp o = mkop(HO_RELOCATE, old_path); o.path2 = _strdup(new_path); enqueue(&o); }
void hist_import(const char *file) { HOp o = mkop(HO_IMPORT, file); enqueue(&o); }

void hist_clear(void)
{
    HOp o = mkop(HO_CLEAR, NULL), s = mkop(HO_SESS_DROP, NULL);
    enqueue(&o);
    enqueue(&s);
}

void hist_session_set(const char *path, int page)
{
    HOp o;
    if (path) snprintf(H.sess_path, sizeof H.sess_path, "%s", path);
    if (!H.sess_path[0]) return;
    o = mkop(HO_SESS_SET, H.sess_path);
    o.pid = (int)GetCurrentProcessId(); o.a = page;
    enqueue(&o);
}

void hist_session_clear(void)
{
    HOp o = mkop(HO_SESS_DEL, NULL);
    H.sess_path[0] = 0;
    o.pid = (int)GetCurrentProcessId();
    enqueue(&o);
}

void hist_session_drop_dead(void) { HOp o = mkop(HO_SESS_DROP, NULL); enqueue(&o); }

void hist_test_bulk(int n, const char *prefix)
{
    int i;
    for (i = 0; i < n; i++) {
        char p[260];
        snprintf(p, sizeof p, "C:\\meok-test\\%s\\f%04d.pdf", prefix, i);
        hist_touch(p);
    }
}

/* ------------------------------------------------------------------ the single-file mutex (design 4.1) */

static struct {
    int                enabled, forwards, last_page, suppressed, sent, send_failed;
    unsigned           salt;
    HANDLE             m;
    unsigned long long key;
    HWND               frame;
    char               last_path[1040];
    wchar_t            find_out[256], find_in[256];
} I;

static const wchar_t *k_prop = L"MeokDocKey";

void inst_init(int enabled, unsigned salt) { I.enabled = enabled; I.salt = salt; }
int inst_forwards(void) { return I.forwards; }

static unsigned long long path_key(const wchar_t *path)
{
    char u8[1040];
    hist_path_utf8(path, u8, sizeof u8);
    return fnv64(u8, 1);
}

void inst_set_window(HWND frame)
{
    I.frame = frame;
    if (frame && I.m) SetPropW(frame, k_prop, (HANDLE)(ULONG_PTR)I.key);
}

typedef struct { unsigned long long key; HWND found; } FindCtx;
static BOOL CALLBACK find_proc(HWND h, LPARAM lp)
{
    FindCtx *c = (FindCtx *)lp;
    wchar_t cls[32];
    if (!GetClassNameW(h, cls, 32) || wcscmp(cls, L"MEOK_FRAME")) return TRUE;
    if ((unsigned long long)(ULONG_PTR)GetPropW(h, k_prop) == c->key) { c->found = h; return FALSE; }
    return TRUE;
}

int inst_acquire(const wchar_t *path, int page)
{
    unsigned long long key;
    wchar_t name[96];
    HANDLE m;
    int tries;
    if (!I.enabled) return 0;
    key = path_key(path);
    if (I.m && key == I.key) return 0;                                  /* this window's own document (reload, open again) */
    if (I.salt) _snwprintf(name, 96, L"Local\\Meok.doc.%016llx.t%08x", key, I.salt);
    else _snwprintf(name, 96, L"Local\\Meok.doc.%016llx", key);
    m = CreateMutexW(NULL, FALSE, name);
    if (!m) return 0;
    if (GetLastError() != ERROR_ALREADY_EXISTS) {
        if (I.m) { CloseHandle(I.m); I.m = NULL; }
        I.m = m; I.key = key;
        if (I.frame) SetPropW(I.frame, k_prop, (HANDLE)(ULONG_PTR)key);
        return 0;
    }
    CloseHandle(m);
    for (tries = 0; tries < 100; tries++) {                              /* the owner may still be creating its window: up to 2 s */
        FindCtx c = {key, NULL};
        EnumWindows(find_proc, (LPARAM)&c);
        if (c.found) {
            struct { unsigned magic; int page; wchar_t path[1040], find[256]; } *buf = calloc(1, sizeof *buf);            /* find: since 1.2; a window of an older version looks at the first three only */
            COPYDATASTRUCT cd;
            DWORD_PTR res = 0;
            DWORD owner = 0;
            LRESULT ok;
            if (!buf) return 0;
            buf->magic = COPY_MAGIC; buf->page = page;
            GetFullPathNameW(path, 1040, buf->path, NULL);
            _snwprintf(buf->find, 256, L"%ls", I.find_out); buf->find[255] = 0;
            cd.dwData = COPY_MAGIC; cd.cbData = (DWORD)sizeof *buf; cd.lpData = buf;
            GetWindowThreadProcessId(c.found, &owner);
            AllowSetForegroundWindow(owner);                             /* so the owner may bring itself forward */
            ok = SendMessageTimeoutW(c.found, WM_COPYDATA, (WPARAM)I.frame, (LPARAM)&cd, SMTO_ABORTIFHUNG, 3000, &res);
            free(buf);
            if (ok && res) { I.sent++; return 1; }
            I.send_failed++;
            return 0;
        }
        Sleep(20);
    }
    return 0;
}

void inst_release(void)
{
    if (I.m) { CloseHandle(I.m); I.m = NULL; }
    I.key = 0;
    if (I.frame) RemovePropW(I.frame, k_prop);
}

int inst_on_copydata(const COPYDATASTRUCT *cd, int *page)
{
    const struct { unsigned magic; int page; wchar_t path[1040]; } *p = cd->lpData;
    if (cd->dwData != COPY_MAGIC || cd->cbData < sizeof *p || p->magic != COPY_MAGIC || !I.m) return 0;
    if (path_key(p->path) != I.key) return 0;
    *page = p->page;
    I.forwards++;
    I.last_page = p->page;
    hist_path_utf8(p->path, I.last_path, sizeof I.last_path);
    I.find_in[0] = 0;
    if (cd->cbData >= sizeof *p + sizeof I.find_in) { memcpy(I.find_in, p + 1, sizeof I.find_in); I.find_in[255] = 0; }      /* the text to look for lies behind the path */
    return 1;
}

void inst_set_find(const wchar_t *text) { _snwprintf(I.find_out, 256, L"%ls", text ? text : L""); I.find_out[255] = 0; }
const wchar_t *inst_found_text(void) { return I.find_in; }

void inst_note_suppressed(void) { I.suppressed++; }

void inst_dump(mk_json_out *j)
{
    mk_json_begin_object(j);
    mk_json_kbool(j, "enabled", I.enabled);
    mk_json_kbool(j, "owns_a_document", I.m != NULL);
    { char k[24]; snprintf(k, sizeof k, "%016llx", I.key); mk_json_kstr(j, "key", I.m ? k : ""); }
    mk_json_kint(j, "forwards_received", I.forwards);
    mk_json_kint(j, "last_forward_page", I.last_page);
    mk_json_kstr(j, "last_forward_path", I.last_path);
    mk_json_kint(j, "raise_suppressed", I.suppressed);
    mk_json_kint(j, "forwards_sent", I.sent);
    mk_json_end_object(j);
}

/* ------------------------------------------------------------------ dump */

static void io_json(mk_json_out *j);

void hist_dump(mk_json_out *j)
{
    mk_json_begin_object(j);
    mk_json_kbool(j, "enabled", H.enabled);
    mk_json_kstr(j, "profile", H.dir_u8);
    mk_json_kbool(j, "explicit_profile", H.explicit_profile);
    mk_json_kbool(j, "loaded", H.loaded);
    mk_json_kint(j, "entries", H.snap ? H.snap->n : 0);
    mk_json_kint(j, "unclosed", H.snap ? H.snap->nu : 0);
    mk_json_kint(j, "writes", H.writes);
    mk_json_kint(j, "write_cycles", H.cycles);
    mk_json_kint(j, "snapshots", H.snaps);
    mk_json_kint(j, "errors", H.errors);
    mk_json_kint(j, "retries", H.io.retries);                       /* WP-3.7: waits taken after a refused write (history and session list) */
    mk_json_kint(j, "giveups", H.io.giveups);                       /* budgets that ran out */
    mk_json_kint(j, "kept", H.kept_n);                              /* operations waiting for another try */
    mk_json_kint(j, "replayed", H.replayed);                        /* kept operations that were applied later */
    mk_json_kint(j, "dropped", H.dropped);                          /* kept operations pushed out by KEPT_CAP */
    mk_json_kint(j, "retry_budget_ms", H.retry_ms);
    settings_io_json(j);                                            /* the settings writer's own counters, settings_*, and the one UI-thread try of the self-test */
    io_json(j);
    mk_json_kint(j, "lock_timeouts", H.lock_timeouts);
    mk_json_kint(j, "lock_contended", H.lock_contended);
    mk_json_knum(j, "first_snapshot_ms", H.snap_ms);
    mk_json_kstr(j, "last_error", H.last_error);
    mk_json_kint(j, "imported", H.imported);
    mk_json_kint(j, "debounce_ms", H.debounce);
    mk_json_kbool(j, "busy", hist_busy());
    mk_json_kint(j, "remember_files", H.enabled ? settings_get_int("RememberFiles", 1) : 0);
    mk_json_kint(j, "pid", (int)GetCurrentProcessId());
    mk_json_end_object(j);
}

/* ------------------------------------------------------------------ counters by name, and the helper tested in this process (WP-3.7) */

int hist_stat(const char *name)
{
    if (!strcmp(name, "retries")) return (int)H.io.retries;
    if (!strcmp(name, "giveups")) return (int)H.io.giveups;
    if (!strcmp(name, "kept")) return H.kept_n;
    if (!strcmp(name, "replayed")) return H.replayed;
    if (!strcmp(name, "dropped")) return H.dropped;
    if (!strcmp(name, "writes")) return H.writes;
    if (!strcmp(name, "errors")) return H.errors;
    if (!strncmp(name, "settings_", 9)) return settings_io_stat(name + 9);
    return -1;
}

typedef struct { HANDLE h; DWORD ms; } IoHold;

static DWORD WINAPI io_hold_main(void *arg)
{
    IoHold *k = (IoHold *)arg;
    Sleep(k->ms);
    CloseHandle(k->h);
    free(k);
    return 0;
}

/* Another program that holds `path` open (sharing `share`) for `ms` milliseconds; returns the thread that lets go (wait for it), NULL when the file would not open. */
static HANDLE io_hold(const wchar_t *path, DWORD share, DWORD ms)
{
    IoHold *k = (IoHold *)malloc(sizeof *k);
    HANDLE t;
    if (!k) return NULL;
    k->h = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, share, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    k->ms = ms;
    if (k->h == INVALID_HANDLE_VALUE) { free(k); return NULL; }
    t = CreateThread(NULL, 0, io_hold_main, k, 0, NULL);
    if (!t) { CloseHandle(k->h); free(k); }
    return t;
}

/* A writer's loop in miniature: the same two calls as run_op and the settings writer. */
static int io_try(const wchar_t *path, const char *data, int budget, hist_iostat *st, double *ms, DWORD *err)
{
    hist_retry r;
    double t0 = app_ms();
    int ok;
    hist_retry_begin(&r, budget, st);
    for (;;) {
        ok = hist_write_once(path, data, strlen(data));
        if (ok) break;
        *err = GetLastError();
        if (!hist_retry_next(&r, *err)) break;
    }
    *ms = app_ms() - t0;
    return ok;
}

static struct { int checks, failed; char msg[3][220]; } io_sc;
#define IOC(cond, ...) do { io_sc.checks++; if (!(cond)) { if (io_sc.failed < 3) snprintf(io_sc.msg[io_sc.failed], sizeof io_sc.msg[0], __VA_ARGS__); io_sc.failed++; } } while (0)

static int io_has(const wchar_t *path, const char *want)
{
    int ex;
    char *t = read_file(path, &ex);
    int same = t && !strcmp(t, want);
    free(t);
    return same;
}

int hist_io_selftest(char *err, size_t cap)
{
    wchar_t dir[560], f[600], tmp[620], bad[600], bad2[600];
    hist_iostat st = {0, 0};
    double ms = 0;
    DWORD e = 0;
    HANDLE th;
    int ok;
    memset(&io_sc, 0, sizeof io_sc);
    if (!hist_test_profile() || !H.dir[0]) { snprintf(err, cap, "the write-helper check runs only on a test profile (--test-profile-dir)"); return 1; }
    _snwprintf(dir, 560, L"%ls\\iotest", H.dir);
    SHCreateDirectoryExW(NULL, dir, NULL);
    _snwprintf(f, 600, L"%ls\\a.tsv", dir);
    _snwprintf(tmp, 620, L"%ls.tmp", f);
    _snwprintf(bad, 600, L"%ls\\bad*name.tsv", dir);
    _snwprintf(bad2, 600, L"%ls\\not-there.tsv", dir);
    DeleteFileW(f); DeleteFileW(tmp);

    IOC(hist_io_transient(ERROR_ACCESS_DENIED) && hist_io_transient(ERROR_SHARING_VIOLATION) && hist_io_transient(ERROR_LOCK_VIOLATION), "the three refusals of the moment must be transient");
    IOC(!hist_io_transient(ERROR_FILE_NOT_FOUND) && !hist_io_transient(ERROR_PATH_NOT_FOUND) && !hist_io_transient(ERROR_INVALID_NAME) && !hist_io_transient(ERROR_DISK_FULL) && !hist_io_transient(0), "no other error may be transient");

    ok = io_try(f, "one\n", 1000, &st, &ms, &e);
    IOC(ok && io_has(f, "one\n") && st.retries == 0, "a plain write: ok %d, retries %ld", ok, (long)st.retries);
    IOC(GetFileAttributesW(tmp) == INVALID_FILE_ATTRIBUTES, "a plain write left a temp file");

    /* the target is held without delete sharing for 250 ms (what a scanner's open looks like to a replace): ACCESS_DENIED, then the replace goes through */
    th = io_hold(f, FILE_SHARE_READ | FILE_SHARE_WRITE, 250);
    IOC(th != NULL, "the holder could not open the target");
    st.retries = st.giveups = 0;
    ok = io_try(f, "two\n", 1000, &st, &ms, &e);
    IOC(ok && st.retries >= 1 && st.giveups == 0, "target held 250 ms: ok %d, retries %ld, giveups %ld", ok, (long)st.retries, (long)st.giveups);
    IOC(ms >= 200 && ms < 900, "target held 250 ms: the write took %.0f ms (expected 250 to 900)", ms);
    IOC(io_has(f, "two\n") && GetFileAttributesW(tmp) == INVALID_FILE_ATTRIBUTES, "target held 250 ms: new content missing or a temp file left");
    if (th) { WaitForSingleObject(th, 3000); CloseHandle(th); }

    /* the temp file is held with no sharing for 150 ms: the create fails with a sharing violation, then goes through */
    th = io_hold(tmp, 0, 150);
    IOC(th != NULL, "the holder could not open the temp file");
    st.retries = st.giveups = 0;
    ok = io_try(f, "three\n", 1000, &st, &ms, &e);
    IOC(ok && st.retries >= 1 && st.giveups == 0, "temp file held 150 ms: ok %d, retries %ld, giveups %ld", ok, (long)st.retries, (long)st.giveups);
    IOC(io_has(f, "three\n") && GetFileAttributesW(tmp) == INVALID_FILE_ATTRIBUTES, "temp file held 150 ms: new content missing or a temp file left");
    if (th) { WaitForSingleObject(th, 3000); CloseHandle(th); }

    /* held for longer than the budget: the write gives up (counted), the target keeps its old bytes, no temp file is left; after the release a write works */
    th = io_hold(f, FILE_SHARE_READ | FILE_SHARE_WRITE, 800);
    IOC(th != NULL, "the holder could not open the target (long hold)");
    st.retries = st.giveups = 0;
    ok = io_try(f, "four\n", 250, &st, &ms, &e);
    IOC(!ok && e == ERROR_ACCESS_DENIED, "held beyond the budget: ok %d, error %lu (want 0 and 5)", ok, (unsigned long)e);
    IOC(st.giveups == 1 && st.retries >= 3, "held beyond the budget: giveups %ld, retries %ld (want 1 and at least 3)", (long)st.giveups, (long)st.retries);
    IOC(ms >= 245 && ms < 700, "held beyond the budget: gave up after %.0f ms (want about 250)", ms);
    IOC(io_has(f, "three\n") && GetFileAttributesW(tmp) == INVALID_FILE_ATTRIBUTES, "after a give-up the old bytes must stay and no temp file may be left");
    if (th) { WaitForSingleObject(th, 3000); CloseHandle(th); }
    st.retries = st.giveups = 0;
    ok = io_try(f, "four\n", 1000, &st, &ms, &e);
    IOC(ok && io_has(f, "four\n") && st.retries == 0, "after the release: ok %d, retries %ld", ok, (long)st.retries);

    /* another error fails at once: no wait, no give-up */
    st.retries = st.giveups = 0;
    ok = io_try(bad, "x\n", 1000, &st, &ms, &e);
    IOC(!ok && !hist_io_transient(e) && st.retries == 0 && st.giveups == 0 && ms < 100, "an invalid name: ok %d, error %lu, retries %ld, giveups %ld, %.0f ms (want a quick plain failure)", ok, (unsigned long)e, (long)st.retries, (long)st.giveups, ms);

    /* a read that is refused is told from a file that is not there: the first must wait (and never be taken for an empty file), the second is an empty history. Held with no
     * sharing, a replace is refused too, so the cycle cannot be made to write over a refused read from outside; this is the part that decides it. */
    th = io_hold(f, 0, 300);
    { int ex2 = 1; DWORD e2 = 0; char *rt = read_file_ex(f, &ex2, &e2);
      IOC(!rt && !ex2 && hist_io_transient(e2), "a read of a file held with no sharing: text %p, exists %d, error %lu (want none, 0 and a transient error)", (void *)rt, ex2, (unsigned long)e2);
      free(rt); }
    if (th) { WaitForSingleObject(th, 3000); CloseHandle(th); }
    { int ex2 = 1; DWORD e2 = 0; char *rt = read_file_ex(bad2, &ex2, &e2);
      IOC(!rt && !ex2 && !hist_io_transient(e2), "a read of a file that is not there: text %p, exists %d, error %lu (want none, 0 and a plain not-found error)", (void *)rt, ex2, (unsigned long)e2);
      free(rt); }

    /* budget 0 (the UI thread): a refusal fails at once, is not a give-up */
    th = io_hold(f, FILE_SHARE_READ | FILE_SHARE_WRITE, 300);
    st.retries = st.giveups = 0;
    ok = io_try(f, "five\n", 0, &st, &ms, &e);
    IOC(!ok && e == ERROR_ACCESS_DENIED && st.retries == 0 && st.giveups == 0 && ms < 100, "budget 0: ok %d, error %lu, retries %ld, giveups %ld, %.0f ms (want one quick attempt)", ok, (unsigned long)e, (long)st.retries, (long)st.giveups, ms);
    if (th) { WaitForSingleObject(th, 3000); CloseHandle(th); }

    DeleteFileW(f); DeleteFileW(tmp);
    RemoveDirectoryW(dir);
    if (io_sc.failed) { snprintf(err, cap, "%d of %d write-helper checks failed: %s%s%s", io_sc.failed, io_sc.checks, io_sc.msg[0], io_sc.failed > 1 ? " | " : "", io_sc.failed > 1 ? io_sc.msg[1] : ""); return 1; }
    snprintf(err, cap, "%d write-helper checks passed", io_sc.checks);
    return 0;
}

static void io_json(mk_json_out *j)
{
    mk_json_kint(j, "io_selftest_checks", io_sc.checks);            /* the in-process check of the write helper (io-selftest) */
    mk_json_kint(j, "io_selftest_failed", io_sc.failed);
}
