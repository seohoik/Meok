/* settings.c: settings.ini (design 4.8, appendix E). `key = value` lines, `#` comments, UTF-8 without a BOM. A write changes the one
 * line of its key (or appends it) and leaves every other line, unknown keys, comments, blank lines and the line-ending style, exactly
 * as they were; the new file is written beside the old one and moved over it with MoveFileExW, so a reader never sees half a file.
 * WP-1.20 adds the key table of appendix E on top of settings_get and settings_set: every key with its type, default and range, a validated
 * read (a missing, corrupt or out-of-range value never reaches a caller as such), a write that validates first, the round-trip self-check
 * and the purge of the backup folder (design 4.6: copies older than BackupDays are removed).
 *
 * A refused write is not a lost change (WP-3.7, carried C57; the same rules as history.c). The writes of `settings_put_async` run on the settings thread: a
 * refusal of the moment (access denied, sharing or lock violation) is waited out for HIST_RETRY_MS, and when that runs out the change stays at the head of the
 * queue and is tried again after 2 s, 4 s ... 30 s, and once more at exit (`settings_async_wait`). A write made by `settings_set` on any other thread (the UI
 * thread: the recent-image list, the allow list) makes ONE attempt and never sleeps (B17); if it is refused it is handed to the settings thread and the call
 * reports a failure as before. A read that is refused is never taken for an empty file, so one key is never written over the rest of the settings. */
#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "history.h"
#include "dialogs.h"

#include <shlobj.h>

static wchar_t g_dir[520];

void settings_set_dir(const wchar_t *dir) { _snwprintf(g_dir, 520, L"%ls", dir ? dir : L""); }

static int file_path(wchar_t *out, size_t n, const wchar_t *name)
{
    if (!g_dir[0]) return 0;
    _snwprintf(out, n, L"%ls\\%ls", g_dir, name);
    return 1;
}

/* the whole file, NUL terminated, without a BOM; NULL on failure. `*err` (when given) is ALWAYS non-zero when NULL is returned (WP-4.8, C153 / R18). */
static char *read_text_ex(const wchar_t *path, size_t *len, DWORD *err)
{
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    LARGE_INTEGER sz;
    char *buf;
    DWORD got = 0, rerr = 0;
    if (h == INVALID_HANDLE_VALUE) {
        rerr = GetLastError();
        if (err) *err = rerr ? rerr : ERROR_OPEN_FAILED;
        return NULL;
    }
    if (hist_test_read_fail_mask() & 4) { CloseHandle(h); if (err) *err = ERROR_READ_FAULT; return NULL; }       /* WP-4.8 self-test: the file opens, the read fails */
    if (!GetFileSizeEx(h, &sz)) { rerr = GetLastError(); CloseHandle(h); if (err) *err = rerr ? rerr : ERROR_READ_FAULT; return NULL; }
    if (sz.QuadPart > (8 << 20)) { CloseHandle(h); if (err) *err = ERROR_FILE_TOO_LARGE; return NULL; }
    buf = (char *)malloc((size_t)sz.QuadPart + 1);
    if (!buf) { CloseHandle(h); if (err) *err = ERROR_NOT_ENOUGH_MEMORY; return NULL; }
    if (sz.QuadPart > 0 && !ReadFile(h, buf, (DWORD)sz.QuadPart, &got, NULL)) { rerr = GetLastError(); CloseHandle(h); free(buf); if (err) *err = rerr ? rerr : ERROR_READ_FAULT; return NULL; }
    CloseHandle(h);
    if (err) *err = 0;
    buf[got] = 0;
    if (got >= 3 && (unsigned char)buf[0] == 0xEF && (unsigned char)buf[1] == 0xBB && (unsigned char)buf[2] == 0xBF) { memmove(buf, buf + 3, got - 2); got -= 3; }
    *len = got;
    return buf;
}

static char *read_text(const wchar_t *path, size_t *len) { return read_text_ex(path, len, NULL); }

/* One line `key = value`: sets *k and *v to trimmed copies inside `line` (which is modified); 0 for a comment, a blank or a line without `=`. */
static int split_line(char *line, char **k, char **v)
{
    char *e, *s = line;
    while (*s == ' ' || *s == '\t') s++;
    if (!*s || *s == '#' || *s == ';') return 0;
    e = strchr(s, '=');
    if (!e) return 0;
    *k = s;
    *v = e + 1;
    while (e > s && (e[-1] == ' ' || e[-1] == '\t')) e--;
    *e = 0;
    while (**v == ' ' || **v == '\t') (*v)++;
    e = *v + strlen(*v);
    while (e > *v && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r')) e--;
    *e = 0;
    return 1;
}

static volatile LONG g_reads, g_read_us;                                /* WP-3.3: how many times the file was read, and the time of it (the bench log says it) */
void settings_read_stats(long *n, double *ms) { *n = (long)g_reads; *ms = (double)g_read_us / 1000.0; }

/* WP-3.3 (B4, B17): a window of calls on one thread that read the file once. Building the command table asked for 95 keys, the settings dialog for 25 and a stamp dialog for 6, and each
 * ask read and parsed the whole file (0.14 ms each on this PC: 13 ms of the start-up, 5 ms of a dialog). Between settings_snapshot_begin() and settings_snapshot_end() on a thread, a
 * read of a key looks in the copy taken at the begin, so the values are those of one moment and the file is read once. A write on any thread is not seen by a snapshot already taken
 * (a snapshot lives for the one thing being built, never across a message). */
static _Thread_local char *t_snap;
static _Thread_local int t_snap_depth, t_snap_has;

void settings_snapshot_begin(void)
{
    wchar_t p[560];
    size_t len = 0;
    if (t_snap_depth++) return;
    t_snap_has = file_path(p, 560, L"settings.ini");
    if (t_snap_has) {
        double t0 = app_ms();
        t_snap = read_text(p, &len);
        InterlockedIncrement(&g_reads);
        InterlockedExchangeAdd(&g_read_us, (LONG)((app_ms() - t0) * 1000.0));
    }
}

void settings_snapshot_end(void)
{
    if (!t_snap_depth || --t_snap_depth) return;
    free(t_snap);
    t_snap = NULL;
    t_snap_has = 0;
}

int settings_get(const char *key, char *out, size_t cap)
{
    wchar_t p[560];
    size_t len = 0;
    char *txt, *cur, *found = NULL, *own = NULL;
    int ok = 0;
    if (t_snap_depth) {                                                    /* inside a snapshot: the copy taken at its begin (NULL: no file) */
        if (!t_snap_has || !t_snap) return 0;
        txt = own = (char *)malloc(strlen(t_snap) + 1);
        if (!own) return 0;
        strcpy(own, t_snap);                                               /* the line splitter writes into the text it reads */
    } else {
        double t0 = app_ms();
        if (!file_path(p, 560, L"settings.ini")) return 0;
        txt = read_text(p, &len);
        InterlockedIncrement(&g_reads);
        InterlockedExchangeAdd(&g_read_us, (LONG)((app_ms() - t0) * 1000.0));
        if (!txt) return 0;
        own = txt;
    }
    for (cur = txt; *cur; ) {
        char *nl = strchr(cur, '\n'), *k, *v;
        if (nl) *nl = 0;
        if (split_line(cur, &k, &v) && !strcmp(k, key)) found = v;         /* the last one wins, as a person reading the file would expect */
        cur = nl ? nl + 1 : cur + strlen(cur);
    }
    if (found) { snprintf(out, cap, "%s", found); ok = 1; }
    free(txt);
    return ok;
}

int settings_get_int(const char *key, int def)
{
    char v[32];
    return settings_get(key, v, sizeof v) && v[0] ? atoi(v) : def;
}

/* WP-3.7: the settings writer's counters (the state file says them as settings_*), and who may wait. Only the settings thread sleeps in a retry. */
static hist_iostat g_sio;
static volatile LONG g_s_replayed, g_s_handed;
static int g_try_rc = 99;
static double g_try_ms = -1;
static _Thread_local int t_worker;

void settings_try_note(int rc, double ms) { g_try_rc = rc; g_try_ms = ms; }

/* How one attempt ended: SA_RETRY the file or the replace was refused for a moment (`*err` says how); SA_LOCK the named mutex was not free; SA_FAIL no cure by waiting. */
enum { SA_OK, SA_RETRY, SA_LOCK, SA_FAIL };

static int settings_attempt(const char *key, const char *value, DWORD *err)
{
    wchar_t p[560];
    size_t len = 0, cap;
    char *txt, *out, *cur;
    const char *eol = "\n";
    int replaced = 0, ok;
    size_t n = 0;
    DWORD rerr = 0;
    if (!file_path(p, 560, L"settings.ini")) return SA_FAIL;
    SHCreateDirectoryExW(NULL, g_dir, NULL);
    if (!hist_lock()) return SA_LOCK;
    txt = read_text_ex(p, &len, &rerr);
    if (!txt) {
        if (hist_io_transient(rerr)) { hist_unlock(); *err = rerr; return SA_RETRY; }   /* held by another program: not an empty file */
        if (rerr != ERROR_FILE_NOT_FOUND && rerr != ERROR_PATH_NOT_FOUND) { hist_unlock(); *err = rerr; return SA_FAIL; }   /* WP-4.8 (C153 / R18): post-open read failure / size cap / OOM: write nothing */
        txt = (char *)calloc(1, 1);
        len = 0;
    }
    if (strstr(txt, "\r\n")) eol = "\r\n";
    { size_t lines = 1; const char *q; for (q = txt; *q; q++) if (*q == '\n') lines++; cap = len + lines * (strlen(key) + strlen(value) + 8) + 32; }
    out = (char *)malloc(cap);
    if (!txt || !out) { free(txt); free(out); hist_unlock(); return SA_FAIL; }
    for (cur = txt; *cur; ) {
        char *nl = strchr(cur, '\n'), *copy, *k, *v;
        size_t ll = nl ? (size_t)(nl - cur) : strlen(cur), body = ll;
        const char *ending = nl ? "\n" : "";
        if (body && cur[body - 1] == '\r') { body--; ending = "\r\n"; }              /* each line keeps its own ending */
        copy = (char *)malloc(ll + 1);
        memcpy(copy, cur, ll);
        copy[ll] = 0;
        if (split_line(copy, &k, &v) && !strcmp(k, key)) {                  /* this key: the new value, the line's own ending */
            n += (size_t)snprintf(out + n, cap - n, "%s = %s%s", key, value, ending);
            replaced = 1;
        } else {
            memcpy(out + n, cur, body);
            n += body;
            memcpy(out + n, ending, strlen(ending));
            n += strlen(ending);
        }
        free(copy);
        cur = nl ? nl + 1 : cur + ll;
    }
    if (!replaced) {
        if (n && out[n - 1] != '\n') { memcpy(out + n, eol, strlen(eol)); n += strlen(eol); }
        n += (size_t)snprintf(out + n, cap - n, "%s = %s%s", key, value, eol);
    }
    ok = hist_write_once(p, out, n);
    *err = ok ? 0 : GetLastError();
    free(txt);
    free(out);
    hist_unlock();
    if (ok) return SA_OK;
    return hist_io_transient(*err) ? SA_RETRY : SA_FAIL;
}

/* One write. 0 written; -1 failed for a reason that waiting does not cure; -2 refused: for the whole budget on the settings thread, at the first attempt on any
 * other thread (budget 0: no sleep, B17). */
static int settings_write(const char *key, const char *value)
{
    hist_retry r;
    DWORD err = 0;
    int rc;
    hist_retry_begin(&r, t_worker ? HIST_RETRY_MS : 0, &g_sio);
    for (;;) {
        err = 0;
        rc = settings_attempt(key, value, &err);
        if (rc == SA_OK) return 0;
        if (rc == SA_FAIL) return -1;
        if (rc == SA_LOCK || !hist_retry_next(&r, err)) return -2;
    }
}

/* WP-2.9 (D4): the core's switch for editing restrictions follows the setting HonorPermissions the moment it is written (and at every open, frame.c). */
static int settings_set_ex(const char *key, const char *value)
{
    int rc = settings_write(key, value);
    if (rc == 0 && !strcmp(key, "HonorPermissions")) mk_set_honour_permissions(settings_num("HonorPermissions"));     /* read back through the normaliser: a value that is not 0 or 1 means the default */
    return rc;
}

/* The answer to the caller: 0 or -1 as before. A refusal on a thread that does not wait is handed to the settings thread, which keeps the change and tries on. */
static int settings_answer(const char *key, const char *value, int rc)
{
    if (rc == -2 && !t_worker) { InterlockedIncrement(&g_s_handed); settings_put_async(key, value); }
    return rc == 0 ? 0 : -1;
}

int settings_set(const char *key, const char *value) { return settings_answer(key, value, settings_set_ex(key, value)); }

void settings_dump(mk_json_out *j)
{
    wchar_t p[560];
    size_t len = 0;
    char *txt, *cur;
    mk_json_begin_object(j);
    if (file_path(p, 560, L"settings.ini") && (txt = read_text(p, &len))) {
        for (cur = txt; *cur; ) {
            char *nl = strchr(cur, '\n'), *k, *v;
            if (nl) *nl = 0;
            if (split_line(cur, &k, &v)) mk_json_kstr(j, k, v);
            cur = nl ? nl + 1 : cur + strlen(cur);
        }
        free(txt);
    }
    mk_json_end_object(j);
}

/* ------------------------------------------------------------------ the keys of appendix E (WP-1.20) */

#define KN(k, d, ty, lo, hi, op, tab) {k, d, ty, lo, hi, op, tab}
static const SKey g_keys[] = {
    KN("Language", "auto", SK_ENUM, 0, 0, "auto|ko|en", ST_GENERAL),
    KN("Theme", "system", SK_ENUM, 0, 0, "system|light|dark", ST_GENERAL),
    KN("RememberFiles", "1", SK_BOOL, 0, 1, NULL, ST_GENERAL),
    KN("SaveAsByDefault", "0", SK_BOOL, 0, 1, NULL, ST_GENERAL),
    KN("HonorPermissions", "1", SK_BOOL, 0, 1, NULL, ST_GENERAL),
    KN("SumatraPath", "", SK_STR, 0, 1000, NULL, ST_GENERAL),
    KN("BackupDays", "7", SK_INT, 0, 365, NULL, ST_BACKUP),
    KN("RecoverySnapshots", "1", SK_BOOL, 0, 1, NULL, ST_BACKUP),                                                /* WP-2.8: shipped, so on; the recovery folder is beside the backup folder in the dialog */
    KN("RrnMask", "back6", SK_ENUM, 0, 0, "back6|back7|full", ST_REDACT),
    KN("PhoneRepresentative", "0", SK_BOOL, 0, 1, NULL, ST_REDACT),
    KN("NameContext", "1", SK_BOOL, 0, 1, NULL, ST_REDACT),
    KN("NameSweep", "1", SK_BOOL, 0, 1, NULL, ST_REDACT),
    KN("NamePropagate", "1", SK_BOOL, 0, 1, NULL, ST_REDACT),                                                    /* decision 0008: a confirmed name is removed everywhere (WP-1.16 reads it) */
    KN("WriteRedactionReport", "1", SK_BOOL, 0, 1, NULL, ST_REDACT),
    KN("SanitizeProfile", "share", SK_ENUM, 0, 0, "share|full", ST_REDACT),
    KN("RasterDpi", "200", SK_INT, 72, 600, NULL, ST_REDACT),
    KN("AllowList", "", SK_STR, 0, 1000, NULL, ST_REDACT),
    KN("NameStopExtra", "", SK_STR, 0, 1000, NULL, ST_REDACT),
    KN("AnnotAuthor", "", SK_STR, 0, 120, NULL, ST_ANNOT),
    KN("HighlightColor", "#FFEB3B", SK_COLOUR, 0, 0, NULL, ST_ANNOT),
    KN("UnderlineColor", "#E53935", SK_COLOUR, 0, 0, NULL, ST_ANNOT),
    KN("TextBoxFont", "맑은 고딕", SK_STR, 0, 90, NULL, ST_ANNOT),
    KN("TextBoxSize", "11", SK_INT, 6, 72, NULL, ST_ANNOT),
    KN("StampFont", "맑은 고딕", SK_STR, 0, 90, NULL, ST_NONE),
    KN("StampRecent1", "", SK_STR, 0, 500, NULL, ST_NONE), KN("StampRecent2", "", SK_STR, 0, 500, NULL, ST_NONE),
    KN("StampRecent3", "", SK_STR, 0, 500, NULL, ST_NONE), KN("StampRecent4", "", SK_STR, 0, 500, NULL, ST_NONE),
    KN("StampRecent5", "", SK_STR, 0, 500, NULL, ST_NONE),
    KN("ImageRecent1", "", SK_STR, 0, 1000, NULL, ST_NONE), KN("ImageRecent2", "", SK_STR, 0, 1000, NULL, ST_NONE),     /* WP-1.18: the last pictures of the stamp tool */
    KN("ImageRecent3", "", SK_STR, 0, 1000, NULL, ST_NONE), KN("ImageRecent4", "", SK_STR, 0, 1000, NULL, ST_NONE),
    KN("ImageRecent5", "", SK_STR, 0, 1000, NULL, ST_NONE),
    KN("SaveNoticeShown", "0", SK_BOOL, 0, 1, NULL, ST_NONE),                                                     /* WP-1.20: the first-use notice of Ctrl+S was shown */
    KN("WindowPos", "", SK_WPOS, 0, 0, NULL, ST_NONE),
    KN("SidebarWidth", "208", SK_INT, 120, 600, NULL, ST_NONE),
    KN("SidebarTab", "pages", SK_ENUM, 0, 0, "pages|bookmarks", ST_NONE),
    KN("Zoom", "fit-page", SK_ZOOM, 0, 0, NULL, ST_NONE),
};
static const SKey g_keys_any = {"Keys.", "", SK_STR, 0, 40, NULL, ST_NONE};                                      /* Keys.<CommandId> = <key> */

int settings_count(void) { return (int)(sizeof g_keys / sizeof g_keys[0]); }
const SKey *settings_def_at(int i) { return i >= 0 && i < settings_count() ? &g_keys[i] : NULL; }

const SKey *settings_def(const char *key)
{
    int i;
    for (i = 0; i < settings_count(); i++) if (!strcmp(g_keys[i].key, key)) return &g_keys[i];
    return !strncmp(key, "Keys.", 5) && key[5] ? &g_keys_any : NULL;
}

static void trim(char *s)
{
    char *a = s, *e;
    while (*a == ' ' || *a == '\t') a++;
    if (a != s) memmove(s, a, strlen(a) + 1);
    e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n')) e--;
    *e = 0;
}

/* Validates one value. Returns 1 when `raw` was already a valid canonical value; `out` is the value to use either way: clamped into its range,
 * spelled canonically, or the default when it is nonsense. A number that does not fit a long is out of range, not nonsense: it clamps. */
int settings_normalise(const SKey *d, const char *raw, char *out, size_t cap)
{
    char v[1100];
    int ok = 0;
    snprintf(v, sizeof v, "%s", raw ? raw : "");
    trim(v);
    snprintf(out, cap, "%s", d->def);
    switch (d->type) {
    case SK_BOOL: {
        static const char *t[] = {"1", "true", "yes", "on"}, *f[] = {"0", "false", "no", "off"};
        int i;
        for (i = 0; i < 4; i++) {
            if (!_stricmp(v, t[i])) { snprintf(out, cap, "1"); ok = !strcmp(v, "1"); break; }
            if (!_stricmp(v, f[i])) { snprintf(out, cap, "0"); ok = !strcmp(v, "0"); break; }
        }
        break;
    }
    case SK_INT: {
        char *end;
        long n;
        int neg = v[0] == '-' || v[0] == '+';
        if (!v[0] || !((v[neg] >= '0') && (v[neg] <= '9'))) break;
        errno = 0;
        n = strtol(v, &end, 10);
        if (*end) break;
        if (n < d->lo) { n = d->lo; ok = 0; } else if (n > d->hi) { n = d->hi; ok = 0; } else ok = 1;
        snprintf(out, cap, "%ld", n);
        break;
    }
    case SK_ENUM: {
        const char *p = d->opts;
        while (p && *p) {
            const char *e = strchr(p, '|');
            size_t l = e ? (size_t)(e - p) : strlen(p);
            if (strlen(v) == l && !_strnicmp(v, p, l)) { snprintf(out, cap, "%.*s", (int)l, p); ok = !strncmp(v, p, l); break; }
            p = e ? e + 1 : p + l;
        }
        break;
    }
    case SK_COLOUR: {
        int i;
        if (strlen(v) != 7 || v[0] != '#') break;
        for (i = 1; i < 7; i++) if (!((v[i] >= '0' && v[i] <= '9') || (v[i] >= 'a' && v[i] <= 'f') || (v[i] >= 'A' && v[i] <= 'F'))) return 0;
        for (i = 1; i < 7; i++) if (v[i] >= 'a') v[i] = (char)(v[i] - 32);
        snprintf(out, cap, "%s", v);
        ok = !strcmp(v, raw);
        break;
    }
    case SK_ZOOM: {
        char *end;
        long n;
        if (!strcmp(v, "fit-page") || !strcmp(v, "fit-width")) { snprintf(out, cap, "%s", v); ok = 1; break; }
        n = strtol(v, &end, 10);
        if (!v[0] || *end) break;
        ok = n >= 8 && n <= 6400;
        snprintf(out, cap, "%ld", n < 8 ? 8 : n > 6400 ? 6400 : n);
        break;
    }
    case SK_WPOS: {
        int x, y, w, h, m = 0, k = v[0] ? sscanf(v, "%d,%d,%d,%d,%d", &x, &y, &w, &h, &m) : 0;
        if (k == 4 || k == 5) {
            if (w < 200 || h < 150 || w > 32000 || h > 32000 || x < -32000 || x > 32000 || y < -32000 || y > 32000) break;
            snprintf(out, cap, "%d,%d,%d,%d,%d", x, y, w, h, m != 0);
            ok = !strcmp(out, v);
        } else ok = !v[0];
        break;
    }
    default: {                                                   /* SK_STR: no control characters, at most hi bytes (cut on a character boundary) */
        char *r, *w2;
        size_t n;
        for (r = w2 = v; *r; r++) if ((unsigned char)*r >= 0x20 || *r == '\t') *w2++ = *r;
        *w2 = 0;
        n = strlen(v);
        ok = n <= (size_t)d->hi && !strcmp(v, raw);
        if (n > (size_t)d->hi) { n = (size_t)d->hi; while (n > 0 && ((unsigned char)v[n] & 0xC0) == 0x80) n--; v[n] = 0; }
        trim(v);
        snprintf(out, cap, "%s", v);
        break;
    }
    }
    return ok;
}

void settings_value(const char *key, char *out, size_t cap)
{
    const SKey *d = settings_def(key);
    char raw[1100];
    if (!d) { out[0] = 0; return; }
    if (!settings_get(key, raw, sizeof raw)) { snprintf(out, cap, "%s", d->def); return; }
    settings_normalise(d, raw, out, cap);
}

int settings_num(const char *key) { char v[40]; settings_value(key, v, sizeof v); return atoi(v); }

static int settings_put_ex(const char *key, const char *value)           /* validate, then write: 0, -1 or -2 (settings_write) */
{
    const SKey *d = settings_def(key);
    char v[1100];
    if (!d) return settings_set_ex(key, value);
    settings_normalise(d, value, v, sizeof v);
    return settings_set_ex(key, v);
}

int settings_put(const char *key, const char *value) { return settings_answer(key, value, settings_put_ex(key, value)); }

/* ------------------------------------------------------------------ the round trip (a script command; the test profile only) */

static struct { int checks, keys; char fail[6][200]; int nfail; } sc;
static void sc_fail(const char *fmt, ...)
{
    va_list ap;
    sc.checks++;
    if (sc.nfail >= 6) { sc.nfail++; return; }
    va_start(ap, fmt);
    vsnprintf(sc.fail[sc.nfail++], sizeof sc.fail[0], fmt, ap);
    va_end(ap);
}
static void sc_ok(void) { sc.checks++; }
#define SC_EQ(a, b, what, key) do { if (strcmp((a), (b))) sc_fail("%s: %s: got '%s', want '%s'", (key), (what), (a), (b)); else sc_ok(); } while (0)

static int write_file(const char *bytes, size_t n)                       /* raw bytes over settings.ini (the self-check makes corrupt files) */
{
    wchar_t p[560];
    HANDLE h;
    DWORD done = 0;
    if (!file_path(p, 560, L"settings.ini")) return 0;
    h = CreateFileW(p, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    WriteFile(h, bytes, (DWORD)n, &done, NULL);
    CloseHandle(h);
    return done == n;
}

static int write_str(const char *s) { return write_file(s, strlen(s)); }

static void all_default(const char *what)
{
    int i;
    for (i = 0; i < settings_count(); i++) {
        char v[1100];
        settings_value(g_keys[i].key, v, sizeof v);
        SC_EQ(v, g_keys[i].def, what, g_keys[i].key);
    }
}

static const char *sample_of(const SKey *d, char *buf, size_t n)       /* a valid value that is not the default */
{
    switch (d->type) {
    case SK_BOOL: snprintf(buf, n, "%s", strcmp(d->def, "1") ? "1" : "0"); break;
    case SK_INT: { int v = d->lo + (d->hi - d->lo) / 3; snprintf(buf, n, "%d", v == atoi(d->def) ? d->lo + (d->hi - d->lo) / 2 : v); break; }
    case SK_ENUM: { const char *p = d->opts; const char *e = strchr(p, '|'); const char *q = !strncmp(d->def, p, e ? (size_t)(e - p) : strlen(p)) && e ? e + 1 : p;
                    const char *qe = strchr(q, '|'); snprintf(buf, n, "%.*s", qe ? (int)(qe - q) : (int)strlen(q), q); break; }
    case SK_COLOUR: snprintf(buf, n, "#12ABEF"); break;
    case SK_ZOOM: snprintf(buf, n, "150"); break;
    case SK_WPOS: snprintf(buf, n, "-1200,40,1100,850,1"); break;
    default: snprintf(buf, n, "한글 값 ; 탭=1"); break;
    }
    return buf;
}

int settings_selftest(char *err, size_t cap)
{
    int i;
    wchar_t p[560];
    char v[1100], big[20100], junk[600];
    static const char *bad_int[] = {"abc", "", "1.5", "0x10", "--3"};
    memset(&sc, 0, sizeof sc);
    if (!hist_test_profile() || !file_path(p, 560, L"settings.ini")) { snprintf(err, cap, "the settings self-check runs only on a test profile (--test-profile-dir)"); return 1; }
    sc.keys = settings_count();
    DeleteFileW(p);
    all_default("no file");                                                         /* a missing file: every key is its default */
    for (i = 0; i < settings_count(); i++) {                                        /* write, read: each type, one non-default value each */
        const SKey *d = &g_keys[i];
        char s[200], norm[200];
        sample_of(d, s, sizeof s);
        if (settings_set(d->key, s) != 0) { sc_fail("%s: write failed", d->key); continue; }
        settings_value(d->key, v, sizeof v);
        settings_normalise(d, s, norm, sizeof norm);
        SC_EQ(v, norm, "round trip", d->key);
        if (d->type != SK_STR) SC_EQ(v, s, "canonical value kept", d->key);
    }
    {   /* every key is on its own line exactly once and the Korean value is byte-exact UTF-8 */
        size_t len = 0;
        char *txt = read_text(p, &len), *q;
        int lines = 0;
        for (q = txt; q && *q; q++) if (*q == '\n') lines++;
        if (lines == settings_count()) sc_ok(); else sc_fail("settings.ini has %d lines, want %d", lines, settings_count());
        if (txt && strstr(txt, "StampFont = 한글 값 ; 탭=1\n")) sc_ok(); else sc_fail("the Korean value is not in the file as UTF-8");
        free(txt);
    }
    for (i = 0; i < settings_count(); i++) {                                        /* out of range or nonsense: clamped or the default */
        const SKey *d = &g_keys[i];
        char want[64];
        int k;
        if (d->type == SK_INT) {
            snprintf(v, sizeof v, "%d", d->lo - 1); settings_set(d->key, v); settings_value(d->key, v, sizeof v);
            snprintf(want, sizeof want, "%d", d->lo); SC_EQ(v, want, "below the range clamps to the low end", d->key);
            snprintf(v, sizeof v, "%d", d->hi + 1); settings_set(d->key, v); settings_value(d->key, v, sizeof v);
            snprintf(want, sizeof want, "%d", d->hi); SC_EQ(v, want, "above the range clamps to the high end", d->key);
            settings_set(d->key, "99999999999999999999"); settings_value(d->key, v, sizeof v);
            SC_EQ(v, want, "a number beyond long clamps to the high end", d->key);
            for (k = 0; k < 5; k++) { settings_set(d->key, bad_int[k]); settings_value(d->key, v, sizeof v); SC_EQ(v, d->def, "nonsense gives the default", d->key); }
        } else if (d->type == SK_ENUM || d->type == SK_COLOUR || d->type == SK_BOOL || d->type == SK_ZOOM || d->type == SK_WPOS) {
            settings_set(d->key, d->type == SK_BOOL ? "7" : d->type == SK_WPOS ? "1,2,3" : d->type == SK_COLOUR ? "#12345" : "nonsense");
            settings_value(d->key, v, sizeof v);
            SC_EQ(v, d->def, "nonsense gives the default", d->key);
        }
    }
    settings_set("HighlightColor", "#abcdef"); settings_value("HighlightColor", v, sizeof v); SC_EQ(v, "#ABCDEF", "a colour is spelled in capitals", "HighlightColor");
    settings_set("Language", " KO "); settings_value("Language", v, sizeof v); SC_EQ(v, "ko", "an enum is trimmed and spelled as listed", "Language");
    settings_set("RememberFiles", "No"); settings_value("RememberFiles", v, sizeof v); SC_EQ(v, "0", "yes and no are accepted for a flag", "RememberFiles");
    settings_set("Zoom", "99999"); settings_value("Zoom", v, sizeof v); SC_EQ(v, "6400", "a zoom above the top clamps", "Zoom");
    settings_put("BackupDays", "400"); settings_value("BackupDays", v, sizeof v); SC_EQ(v, "365", "settings_put writes the clamped value", "BackupDays");
    /* an unknown key and a comment survive a change of a known key (the file belongs to the person too) */
    write_str("# mine\r\nUnknownKey = 한글\r\nBackupDays = 3\r\n");
    {
        size_t len = 0;
        char *txt;
        settings_put("BackupDays", "9");
        txt = read_text(p, &len);
        if (txt && strstr(txt, "# mine\r\n") && strstr(txt, "UnknownKey = 한글\r\n") && strstr(txt, "BackupDays = 9\r\n")) sc_ok(); else sc_fail("a comment, an unknown key or the line endings were lost: %s", txt ? txt : "(no file)");
        free(txt);
    }
    /* corrupt files: binary, junk values, one huge line, an empty file, a BOM with CRLF */
    for (i = 0; i < 600; i++) junk[i] = (char)((i * 131 + 7) & 0xFF);
    for (i = 0; i < 600; i++) if (junk[i] == '=') junk[i] = '#';
    write_file(junk, sizeof junk); all_default("binary file");
    write_str("Language = \xFF\xFE\nBackupDays = 99999999999999999999\nRasterDpi = -5\nTheme == dark\nHighlightColor = #GGGGGG\n=\n = x\nRememberFiles\n");
    settings_value("Language", v, sizeof v); SC_EQ(v, "auto", "junk enum", "Language");
    settings_value("BackupDays", v, sizeof v); SC_EQ(v, "365", "overflowing number clamps", "BackupDays");
    settings_value("RasterDpi", v, sizeof v); SC_EQ(v, "72", "negative number clamps to the low end", "RasterDpi");
    settings_value("Theme", v, sizeof v); SC_EQ(v, "system", "double equals", "Theme");
    settings_value("HighlightColor", v, sizeof v); SC_EQ(v, "#FFEB3B", "junk colour", "HighlightColor");
    settings_value("RememberFiles", v, sizeof v); SC_EQ(v, "1", "a line without a value", "RememberFiles");
    memset(big, 'x', sizeof big - 1); big[sizeof big - 1] = 0; memcpy(big, "Language = ", 11); big[sizeof big - 2] = '\n';
    write_file(big, sizeof big - 1); settings_value("Language", v, sizeof v); SC_EQ(v, "auto", "a 20,000 byte line", "Language");
    write_file("", 0); all_default("empty file");
    write_str("\xEF\xBB\xBF" "Language = en\r\nBackupDays = 14\r\n");
    settings_value("Language", v, sizeof v); SC_EQ(v, "en", "BOM and CRLF", "Language");
    settings_value("BackupDays", v, sizeof v); SC_EQ(v, "14", "BOM and CRLF", "BackupDays");
    write_file(junk, sizeof junk);                                                  /* a write after a corrupt file works and reads back */
    if (settings_put("Language", "ko") != 0) sc_fail("a write after a corrupt file failed"); else { settings_value("Language", v, sizeof v); SC_EQ(v, "ko", "write after corruption", "Language"); }
    DeleteFileW(p);
    all_default("deleted again");
    if (sc.nfail) snprintf(err, cap, "%d of %d settings checks failed: %s%s%s", sc.nfail, sc.checks, sc.fail[0], sc.nfail > 1 ? " | " : "", sc.nfail > 1 ? sc.fail[1] : "");
    return sc.nfail != 0;
}

void settings_selftest_json(mk_json_out *j)
{
    int i;
    mk_json_begin_object(j);
    mk_json_kint(j, "keys", sc.keys);
    mk_json_kint(j, "checks", sc.checks);
    mk_json_kint(j, "failures", sc.nfail);
    mk_json_key(j, "failed");
    mk_json_begin_array(j);
    for (i = 0; i < sc.nfail && i < 6; i++) mk_json_str(j, sc.fail[i]);
    mk_json_end_array(j);
    mk_json_key(j, "names");                                          /* every key of the table (a test compares them with appendix E) */
    mk_json_begin_array(j);
    for (i = 0; i < settings_count(); i++) mk_json_str(j, g_keys[i].key);
    mk_json_end_array(j);
    mk_json_end_object(j);
}

/* ------------------------------------------------------------------ the backup folder (design 4.6): copies older than BackupDays go */

static struct { volatile LONG busy; PurgeStat last; int runs, all; } pg;

void settings_backup_dir(wchar_t *out, size_t n)
{
    const char *d = hist_profile();
    wchar_t *w = d && d[0] ? app_utf8_to_w(d) : NULL;
    if (w) _snwprintf(out, n, L"%ls\\backup", w); else out[0] = 0;
    free(w);
}

/* `YYYYMMDD-HHMMSS_name.pdf` or `YYYYMMDD-HHMMSS-<seq>_name.pdf` (WP-4.8, C151): the time in the name is local time. Only files with that pattern are ever deleted. */
static int stamp_of(const wchar_t *name, FILETIME *ft)
{
    SYSTEMTIME l = {0}, u;
    int i;
    for (i = 0; i < 15; i++) if (i == 8 ? name[i] != L'-' : !(name[i] >= L'0' && name[i] <= L'9')) return 0;
    if (name[15] == L'-') {                                                  /* WP-4.8 (C151): "YYYYMMDD-HHMMSS-<n>_": the number of a copy made in the same second */
        int d = 0;
        while (name[16 + d] >= L'0' && name[16 + d] <= L'9' && d < 4) d++;
        if (d == 0 || name[16 + d] != L'_') return 0;
    } else if (name[15] != L'_') return 0;
    l.wYear = (WORD)((name[0] - L'0') * 1000 + (name[1] - L'0') * 100 + (name[2] - L'0') * 10 + name[3] - L'0');
    l.wMonth = (WORD)((name[4] - L'0') * 10 + name[5] - L'0'); l.wDay = (WORD)((name[6] - L'0') * 10 + name[7] - L'0');
    l.wHour = (WORD)((name[9] - L'0') * 10 + name[10] - L'0'); l.wMinute = (WORD)((name[11] - L'0') * 10 + name[12] - L'0'); l.wSecond = (WORD)((name[13] - L'0') * 10 + name[14] - L'0');
    if (!TzSpecificLocalTimeToSystemTime(NULL, &l, &u)) return 0;
    return SystemTimeToFileTime(&u, ft) != 0;
}

int settings_purge_backups(int all, PurgeStat *st)
{
    wchar_t dir[560], pat[580], f[700];
    WIN32_FIND_DATAW fd;
    HANDLE h;
    PurgeStat s = {0, 0, 0, 0};
    int days = settings_num("BackupDays");
    FILETIME now;
    ULARGE_INTEGER n;
    settings_backup_dir(dir, 560);
    if (!dir[0] || (!all && days <= 0)) { if (st) *st = s; return 0; }                    /* 0 = backups are off; nothing is deleted behind a person's back */
    GetSystemTimeAsFileTime(&now);
    n.LowPart = now.dwLowDateTime; n.HighPart = now.dwHighDateTime;
    _snwprintf(pat, 580, L"%ls\\*", dir);
    h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) { if (st) *st = s; return 0; }
    do {
        FILETIME t;
        ULARGE_INTEGER u;
        long long age_days;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (!stamp_of(fd.cFileName, &t)) { s.kept++; continue; }                          /* not one of ours */
        u.LowPart = t.dwLowDateTime; u.HighPart = t.dwHighDateTime;
        age_days = n.QuadPart > u.QuadPart ? (long long)((n.QuadPart - u.QuadPart) / 864000000000ULL) : 0;
        if (all || age_days >= days) {
            _snwprintf(f, 700, L"%ls\\%ls", dir, fd.cFileName);
            if (DeleteFileW(f)) { s.removed++; s.bytes += ((long long)fd.nFileSizeHigh << 32) | fd.nFileSizeLow; } else s.failed++;
        } else s.kept++;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    if (st) *st = s;
    return s.removed;
}

int settings_backups_of(const char *path_utf8, int drop, PurgeStat *st)
{
    wchar_t dir[560], pat[580], f[900], *want;
    char base[1040];
    WIN32_FIND_DATAW fd;
    HANDLE h;
    FILETIME t;
    PurgeStat s = {0, 0, 0, 0};
    memset(st, 0, sizeof *st);
    settings_backup_dir(dir, 560);
    if (!dir[0] || !path_utf8 || !path_utf8[0]) return 0;
    mk_backup_name(path_utf8, base, sizeof base);
    want = app_utf8_to_w(base);
    _snwprintf(pat, 580, L"%ls\\*", dir);
    h = want ? FindFirstFileW(pat, &fd) : INVALID_HANDLE_VALUE;
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || !stamp_of(fd.cFileName, &t) || _wcsicmp(wcschr(fd.cFileName, L'_') + 1, want)) continue;
            _snwprintf(f, 900, L"%ls\\%ls", dir, fd.cFileName);
            if (!drop) s.kept++;
            else if (DeleteFileW(f)) { s.removed++; s.bytes += ((long long)fd.nFileSizeHigh << 32) | fd.nFileSizeLow; } else s.failed++;
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    free(want);
    *st = s;
    return drop ? s.removed : s.kept;
}

static DWORD WINAPI purge_main(LPVOID arg)
{
    PurgeStat s;
    settings_purge_backups((int)(INT_PTR)arg, &s);
    pg.last = s; pg.runs++; pg.all = (int)(INT_PTR)arg;
    InterlockedExchange(&pg.busy, 0);
    return 0;
}

static void purge_launch(int all)
{
    HANDLE t;
    if (!hist_profile()[0] || InterlockedCompareExchange(&pg.busy, 1, 0) != 0) return;
    t = CreateThread(NULL, 0, purge_main, (LPVOID)(INT_PTR)all, 0, NULL);
    if (t) CloseHandle(t); else InterlockedExchange(&pg.busy, 0);
}

void settings_purge_start(void) { purge_launch(0); }
void settings_purge_all_start(void) { purge_launch(1); }
int settings_purge_busy(void) { return (int)pg.busy; }

long long settings_backup_size(int *files)
{
    wchar_t dir[560], pat[580];
    WIN32_FIND_DATAW fd;
    HANDLE h;
    long long total = 0;
    int cnt = 0;
    settings_backup_dir(dir, 560);
    if (files) *files = 0;
    if (!dir[0]) return 0;
    _snwprintf(pat, 580, L"%ls\\*", dir);
    h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do { if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) { total += ((long long)fd.nFileSizeHigh << 32) | fd.nFileSizeLow; cnt++; } } while (FindNextFileW(h, &fd));
    FindClose(h);
    if (files) *files = cnt;
    return total;
}

void settings_purge_json(mk_json_out *j)
{
    mk_json_begin_object(j);
    mk_json_kint(j, "runs", pg.runs);
    mk_json_kbool(j, "busy", pg.busy != 0);
    mk_json_kbool(j, "last_was_all", pg.all != 0);
    mk_json_kint(j, "removed", pg.last.removed);
    mk_json_kint(j, "kept", pg.last.kept);
    mk_json_kint(j, "failed", pg.last.failed);
    mk_json_kint(j, "days", settings_num("BackupDays"));
    mk_json_end_object(j);
}

/* ------------------------------------------------------------------ writes off the UI thread (design 4.2, B17: a settings write flushes to disk, which can take tens of milliseconds) */

#define SQ_CAP     64                                             /* more than the 38 keys of the table: a key still queued takes the newer value, so the queue cannot overflow on known keys */
#define SQ_GAP0    2000                                           /* ms before the first new try of a refused change, doubling to SQ_GAP_MAX (history.c's rule) */
#define SQ_GAP_MAX 30000

static struct {
    CRITICAL_SECTION cs;
    HANDLE ev, th;
    struct { char k[64], v[1100]; } q[SQ_CAP];
    int n, started, inprog, stuck, flush, recovering, gap;
    unsigned long long retry_at;
    volatile LONG busy;                                           /* work the thread can do now (a refused change that waits for its next try is not busy) */
} aq;

static DWORD WINAPI async_main(LPVOID arg)
{
    (void)arg;
    t_worker = 1;                                                 /* this thread may sleep in a retry: it is nobody's UI */
    for (;;) {
        DWORD wait = INFINITE;
        EnterCriticalSection(&aq.cs);
        if (aq.stuck && !aq.flush) { unsigned long long now = GetTickCount64(); wait = aq.retry_at > now ? (DWORD)(aq.retry_at - now) : 0; }
        LeaveCriticalSection(&aq.cs);
        WaitForSingleObject(aq.ev, wait);
        for (;;) {
            char k[64], v[1100];
            int rc;
            EnterCriticalSection(&aq.cs);
            if (aq.n == 0) { aq.stuck = aq.flush = aq.recovering = 0; aq.gap = 0; LeaveCriticalSection(&aq.cs); break; }
            if (aq.stuck && !aq.flush && GetTickCount64() < aq.retry_at) { LeaveCriticalSection(&aq.cs); break; }       /* not yet: the next try is at retry_at */
            memcpy(k, aq.q[0].k, sizeof k); memcpy(v, aq.q[0].v, sizeof v);
            aq.inprog = 1;                                        /* the head is being written: a newer value for its key queues behind it */
            LeaveCriticalSection(&aq.cs);
            rc = settings_put_ex(k, v);
            EnterCriticalSection(&aq.cs);
            aq.inprog = 0;
            if (rc == -2) {                                       /* refused for the whole budget: the change stays at the head, in order, and is tried again later */
                aq.stuck = aq.recovering = 1;
                aq.gap = aq.gap ? (aq.gap * 2 < SQ_GAP_MAX ? aq.gap * 2 : SQ_GAP_MAX) : SQ_GAP0;
                aq.retry_at = GetTickCount64() + (unsigned long long)aq.gap;
                InterlockedExchange(&aq.busy, 0);
                LeaveCriticalSection(&aq.cs);
                break;
            }
            if (aq.recovering) InterlockedIncrement(&g_s_replayed);      /* a change that waited, applied now */
            aq.stuck = 0; aq.gap = 0;
            memmove(aq.q, aq.q + 1, (size_t)(aq.n - 1) * sizeof aq.q[0]);
            aq.n--;
            if (!aq.n) { InterlockedExchange(&aq.busy, 0); aq.recovering = aq.flush = 0; }
            LeaveCriticalSection(&aq.cs);
        }
        EnterCriticalSection(&aq.cs);
        if (!aq.stuck && aq.n == 0) InterlockedExchange(&aq.busy, 0);     /* a put that came in meanwhile keeps it busy */
        LeaveCriticalSection(&aq.cs);
    }
}

void settings_put_async(const char *key, const char *value)
{
    int i;
    if (!aq.started) {
        InitializeCriticalSection(&aq.cs);
        aq.ev = CreateEventW(NULL, FALSE, FALSE, NULL);
        aq.th = CreateThread(NULL, 0, async_main, NULL, 0, NULL);
        aq.started = 1;
    }
    EnterCriticalSection(&aq.cs);
    for (i = aq.inprog ? 1 : 0; i < aq.n; i++) if (!strcmp(aq.q[i].k, key)) break;
    if (i < aq.n) snprintf(aq.q[i].v, sizeof aq.q[i].v, "%s", value);                  /* the same key is still waiting: the last change wins, in its place */
    else if (aq.n < SQ_CAP) { snprintf(aq.q[aq.n].k, sizeof aq.q[0].k, "%s", key); snprintf(aq.q[aq.n].v, sizeof aq.q[0].v, "%s", value); aq.n++; }
    if (!aq.stuck) InterlockedExchange(&aq.busy, 1);
    LeaveCriticalSection(&aq.cs);
    SetEvent(aq.ev);
}

int settings_async_busy(void) { return aq.started && aq.busy != 0; }

void settings_async_wait(int ms)                                   /* at exit: what is queued is written, a refused change gets one more try (at most `ms`) */
{
    ULONGLONG end = GetTickCount64() + (ULONGLONG)ms;
    if (aq.started) {
        EnterCriticalSection(&aq.cs);
        aq.flush = aq.n > 0;
        LeaveCriticalSection(&aq.cs);
        SetEvent(aq.ev);
    }
    while (aq.started && (aq.busy != 0 || aq.n > 0) && GetTickCount64() < end) Sleep(5);
}

void settings_io_json(mk_json_out *j)                              /* members of the history block (hist_dump) */
{
    mk_json_kint(j, "settings_retries", (int)g_sio.retries);
    mk_json_kint(j, "settings_giveups", (int)g_sio.giveups);
    mk_json_kint(j, "settings_kept", aq.started ? aq.n : 0);
    mk_json_kint(j, "settings_replayed", (int)g_s_replayed);
    mk_json_kint(j, "settings_handed_over", (int)g_s_handed);
    mk_json_kint(j, "settings_try_rc", g_try_rc);                  /* the last `settings-try` of a script: its answer and how long the UI thread took */
    mk_json_knum(j, "settings_try_ms", g_try_ms);
}

int settings_io_stat(const char *name)
{
    if (!strcmp(name, "retries")) return (int)g_sio.retries;
    if (!strcmp(name, "giveups")) return (int)g_sio.giveups;
    if (!strcmp(name, "kept")) return aq.started ? aq.n : 0;
    if (!strcmp(name, "replayed")) return (int)g_s_replayed;
    if (!strcmp(name, "handed_over")) return (int)g_s_handed;
    return -1;
}
