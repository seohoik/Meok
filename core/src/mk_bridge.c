/* mk_bridge.c: the SumatraPDF bridge helper (design 10.3, WP-4.1; the header meok/bridge.h says what it promises).
 *
 * SumatraPDF's settings file is text in its own format: lines, `Key = value`, arrays as `Name [` ... `]`, entries of an array as a tab-indented
 * `[` ... `]`. The block of interest is the top-level array `ExternalViewers`. This code reads lines (LF or CR LF, a UTF-8 byte order mark kept as it is),
 * finds exactly one `ExternalViewers [` line at column 0, walks to its closing `]` at column 0 and refuses anything else it meets (a line at column 0
 * inside the block, a field outside an entry, an entry inside an entry, no closing line, UTF-16, a NUL byte): "the file does not look as expected" means
 * nothing is written. Adding inserts one entry before the closing line (or opens the one-line form `ExternalViewers [ ]`); removing cuts exactly the lines
 * of the entries that have the form this module writes. Everything outside those lines is copied byte for byte. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "meok/bridge.h"
#include "mk_internal.h"

#define MAX_ENT 32

typedef struct {
    size_t open_a, open_ce, open_next;     /* the `ExternalViewers [` line: start, end of its content, start of the next line */
    int    oneline;                        /* `ExternalViewers [ ]` */
    size_t close_a, close_next;            /* the closing line: start, start of the next line */
    char   eol[3];
    int    names_meok;
    int    nent;
    struct { size_t a, b; int ours; } ent[MAX_ENT];       /* whole lines of an entry: from its `[` line up to after its `]` line */
} blk;

static void whyf(char *why, size_t cap, const char *s) { if (why && cap) snprintf(why, cap, "%s", s); }

static int is_ws(char c) { return c == ' ' || c == '\t'; }

/* The line at pos: its content ends at *ce, the next line starts at *nx. 0 at the end of the text. */
static int next_line(const char *s, size_t n, size_t pos, size_t *ce, size_t *nx)
{
    const char *nl;
    size_t e;
    if (pos >= n) return 0;
    nl = (const char *)memchr(s + pos, '\n', n - pos);
    if (!nl) { *ce = n; *nx = n; return 1; }
    e = (size_t)(nl - s);
    *nx = e + 1;
    *ce = (e > pos && s[e - 1] == '\r') ? e - 1 : e;
    return 1;
}

static void trim(const char *s, size_t *a, size_t *b)
{
    while (*a < *b && is_ws(s[*a])) (*a)++;
    while (*b > *a && is_ws(s[*b - 1])) (*b)--;
}

static int eq(const char *s, size_t a, size_t b, const char *lit) { size_t k = strlen(lit); return b - a == k && !memcmp(s + a, lit, k); }

static int ci_has(const char *s, size_t a, size_t b, const char *lit)
{
    size_t k = strlen(lit), i, j;
    if (b - a < k) return 0;
    for (i = a; i + k <= b; i++) {
        for (j = 0; j < k; j++) {
            char c = s[i + j], d = lit[j];
            if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
            if (c != d) break;
        }
        if (j == k) return 1;
    }
    return 0;
}

/* A line `CommandLine = "<program>" ...` whose program is a file called Meok.exe (any folder, any case): the entry "names Meok.exe". A line that merely contains the letters
 * (notmeok.exe, a name or a path component) does not. */
static int line_names_meok(const char *s, size_t a, size_t b)
{
    size_t k = strlen("CommandLine"), p, q, e;
    if (b - a <= k || memcmp(s + a, "CommandLine", k) != 0) return 0;
    p = a + k;
    while (p < b && is_ws(s[p])) p++;
    if (p >= b || s[p] != '=') return 0;
    p++;
    while (p < b && is_ws(s[p])) p++;
    if (p < b && s[p] == '"') { p++; q = p; while (q < b && s[q] != '"') q++; }
    else { q = p; while (q < b && !is_ws(s[q])) q++; }
    e = q;
    while (q > p && s[q - 1] != '\\' && s[q - 1] != '/') q--;
    return e - q == 8 && ci_has(s, q, e, "meok.exe");
}

static const char *detect_eol(const char *s, size_t n)
{
    const char *nl = (const char *)memchr(s, '\n', n);
    if (nl && nl > s && nl[-1] == '\r') return "\r\n";
    return "\n";
}

#define NAME_KO "Meok\xEC\x9C\xBC\xEB\xA1\x9C \xED\x8E\xB8\xEC\xA7\x91(&E)"          /* Meok으로 편집(&E) */
#define CMD_TAIL "Meok.exe\" --from-sumatra --page %p \"%1\""

size_t mk_bridge_entry_text(const char *exe, const char *eol, char *out, size_t cap)
{
    int n;
    if (!exe || !exe[0] || strpbrk(exe, "\"\r\n")) return 0;
    n = snprintf(out, cap, "\t[%s\t\tCommandLine = \"%s\" --from-sumatra --page %%p \"%%1\"%s\t\tName = " NAME_KO "%s\t\tFilter = *.pdf%s\t\tKey = Ctrl + e%s\t]%s",
                 eol, exe, eol, eol, eol, eol, eol);
    return n > 0 && (size_t)n < cap ? (size_t)n : 0;
}

/* An entry as this module writes it: six lines, the second ending with Meok.exe's own arguments, the others exactly. */
static int entry_is_ours(const char *s, size_t a, size_t b)
{
    static const char *const want[6] = {"[", NULL, "Name = " NAME_KO, "Filter = *.pdf", "Key = Ctrl + e", "]"};
    size_t pos = a, ce, nx;
    int k = 0;
    while (pos < b && next_line(s, b, pos, &ce, &nx)) {
        size_t x = pos, y = ce;
        trim(s, &x, &y);
        pos = nx;
        if (x == y) continue;
        if (k >= 6) return 0;
        if (k == 1) {
            size_t t = strlen("CommandLine = \""), u = strlen(CMD_TAIL);
            if (y - x < t + u || memcmp(s + x, "CommandLine = \"", t) != 0) return 0;
            { const char *tail = s + y - u; size_t i; for (i = 0; i < u; i++) { char c = tail[i], d = CMD_TAIL[i]; if (c >= 'A' && c <= 'Z') c = (char)(c + 32); if (d >= 'A' && d <= 'Z') d = (char)(d + 32); if (c != d) return 0; } }
        } else if (!eq(s, x, y, want[k])) return 0;
        k++;
    }
    return k == 6;
}

/* 0 ok, -1 not the expected shape (why says what). */
static int find_block(const char *s, size_t n, blk *b, char *why, size_t wc)
{
    size_t pos = (n >= 3 && !memcmp(s, "\xEF\xBB\xBF", 3)) ? 3 : 0, ls, ce, nx;
    int found = 0, depth = 0;
    memset(b, 0, sizeof *b);
    if (n >= 2 && (((unsigned char)s[0] == 0xFF && (unsigned char)s[1] == 0xFE) || ((unsigned char)s[0] == 0xFE && (unsigned char)s[1] == 0xFF))) { whyf(why, wc, "the file is UTF-16, not UTF-8 text"); return -1; }
    if (n && memchr(s, 0, n)) { whyf(why, wc, "the file holds a NUL byte"); return -1; }
    for (ls = pos; next_line(s, n, ls, &ce, &nx); ls = nx) {
        size_t k = strlen("ExternalViewers"), p;
        if (ce - ls < k || memcmp(s + ls, "ExternalViewers", k) != 0) continue;
        p = ls + k;
        while (p < ce && is_ws(s[p])) p++;
        if (p >= ce || s[p] != '[') continue;
        p++;
        while (p < ce && is_ws(s[p])) p++;
        if (p == ce) { b->oneline = 0; }
        else if (s[p] == ']') { p++; while (p < ce && is_ws(s[p])) p++; if (p != ce) continue; b->oneline = 1; }
        else continue;
        if (++found > 1) { whyf(why, wc, "there is more than one ExternalViewers block"); return -1; }
        b->open_a = ls; b->open_ce = ce; b->open_next = nx;
        { size_t el = nx - ce; if (el == 2) memcpy(b->eol, "\r\n", 3); else if (el == 1) memcpy(b->eol, "\n", 2); else b->eol[0] = 0; }
    }
    if (found != 1) { whyf(why, wc, "no ExternalViewers block (a line `ExternalViewers [` at the start of a line) was found"); return -1; }
    if (b->oneline) return 0;
    {
        size_t ent_a = 0;
        int closed = 0;
        for (ls = b->open_next; next_line(s, n, ls, &ce, &nx); ls = nx) {
            size_t x = ls, y = ce;
            trim(s, &x, &y);
            if (x == y) continue;
            if (!is_ws(s[ls])) {                                   /* column 0 */
                if (depth == 0 && eq(s, x, y, "]")) { b->close_a = ls; b->close_next = nx; closed = 1; break; }
                whyf(why, wc, "a line at the start of a line inside the ExternalViewers block"); return -1;
            }
            if (line_names_meok(s, x, y)) b->names_meok = 1;
            if (eq(s, x, y, "[")) {
                if (depth != 0) { whyf(why, wc, "an entry inside an entry"); return -1; }
                depth = 1; ent_a = ls;
            } else if (eq(s, x, y, "]")) {
                if (depth != 1) { whyf(why, wc, "a closing bracket with no entry open"); return -1; }
                depth = 0;
                if (b->nent < MAX_ENT) { b->ent[b->nent].a = ent_a; b->ent[b->nent].b = nx; b->ent[b->nent].ours = entry_is_ours(s, ent_a, nx); b->nent++; }
                else { whyf(why, wc, "too many entries"); return -1; }
            } else if (depth != 1) { whyf(why, wc, "a field outside an entry"); return -1; }
        }
        if (!closed || depth != 0) { whyf(why, wc, "the ExternalViewers block is not closed"); return -1; }
    }
    return 0;
}

static char *dup_n(const char *s, size_t n) { char *p = (char *)malloc(n + 1); if (p) { memcpy(p, s, n); p[n] = 0; } return p; }

int mk_bridge_add_text(const char *in, size_t n, const char *exe, char **out, size_t *outn, mk_bridge_what *what, char *why, size_t wc)
{
    blk b;
    char entry[1700];
    const char *eol;
    size_t el, tot;
    char *o, *w;
    *out = NULL; *outn = 0;
    if (find_block(in, n, &b, why, wc) != 0) return MK_BRIDGE_UNEXPECTED;
    if (b.names_meok) { *what = MK_BRIDGE_PRESENT; *out = dup_n(in, n); *outn = n; return *out ? MK_BRIDGE_OK : MK_BRIDGE_IO; }
    eol = b.eol[0] ? b.eol : detect_eol(in, n);
    el = mk_bridge_entry_text(exe, eol, entry, sizeof entry);
    if (!el) { whyf(why, wc, "the path of Meok.exe is empty, too long, or holds a quotation mark"); return MK_BRIDGE_UNEXPECTED; }
    if (b.oneline) {                                      /* `ExternalViewers [ ]` becomes the block with the entry; the line's own ending stays after it */
        size_t head = strlen("ExternalViewers [") + strlen(eol), foot = 1;
        tot = b.open_a + head + el + foot + (n - b.open_ce);
        o = (char *)malloc(tot + 1);
        if (!o) return MK_BRIDGE_IO;
        w = o;
        memcpy(w, in, b.open_a); w += b.open_a;
        memcpy(w, "ExternalViewers [", 17); w += 17;
        memcpy(w, eol, strlen(eol)); w += strlen(eol);
        memcpy(w, entry, el); w += el;
        *w++ = ']';
        memcpy(w, in + b.open_ce, n - b.open_ce); w += n - b.open_ce;
    } else {                                              /* the entry goes in front of the closing line */
        tot = n + el;
        o = (char *)malloc(tot + 1);
        if (!o) return MK_BRIDGE_IO;
        w = o;
        memcpy(w, in, b.close_a); w += b.close_a;
        memcpy(w, entry, el); w += el;
        memcpy(w, in + b.close_a, n - b.close_a); w += n - b.close_a;
    }
    *w = 0;
    *out = o; *outn = (size_t)(w - o); *what = MK_BRIDGE_INSERTED;
    return MK_BRIDGE_OK;
}

int mk_bridge_remove_text(const char *in, size_t n, char **out, size_t *outn, mk_bridge_what *what, char *why, size_t wc)
{
    blk b;
    int i, cut = 0;
    size_t pos = 0;
    char *o, *w;
    *out = NULL; *outn = 0;
    if (find_block(in, n, &b, why, wc) != 0) return MK_BRIDGE_UNEXPECTED;
    for (i = 0; i < b.nent; i++) cut += b.ent[i].ours;
    o = (char *)malloc(n + 1);
    if (!o) return MK_BRIDGE_IO;
    w = o;
    for (i = 0; i < b.nent; i++) {
        if (!b.ent[i].ours) continue;
        memcpy(w, in + pos, b.ent[i].a - pos); w += b.ent[i].a - pos;
        pos = b.ent[i].b;
    }
    memcpy(w, in + pos, n - pos); w += n - pos;
    *w = 0;
    *out = o; *outn = (size_t)(w - o); *what = cut ? MK_BRIDGE_REMOVED : MK_BRIDGE_ABSENT;
    return MK_BRIDGE_OK;
}

int mk_bridge_has_own_entry(const char *in, size_t n)
{
    blk b;
    int i;
    if (find_block(in, n, &b, NULL, 0) != 0) return -1;
    for (i = 0; i < b.nent; i++) if (b.ent[i].ours) return 1;
    return 0;
}

/* ---------------------------------------------------------------------------------------------------------------------------------- files */

static void today(char *out)               /* yyyymmdd */
{
    char t[24];
    mk_os_local_time(t, sizeof t);
    memcpy(out, t, 8); out[8] = 0;
}

static int date_ok(const char *d) { int i; if (!d || strlen(d) != 8) return 0; for (i = 0; i < 8; i++) if (d[i] < '0' || d[i] > '9') return 0; return 1; }

static int load(const char *path, unsigned char **data, size_t *len, mk_bridge_result *r)
{
    mk_oserr e;
    int ex = mk_os_exists(path, NULL, NULL);
    if (ex == 0) { whyf(r->why, sizeof r->why, "the settings file does not exist"); return MK_BRIDGE_NOT_FOUND; }
    if (mk_os_read_all(path, 8u << 20, data, len, &e) != 0) { snprintf(r->why, sizeof r->why, "the settings file cannot be read (%s)", mk_os_err_name(e.cls)); return MK_BRIDGE_IO; }
    return MK_BRIDGE_OK;
}

static int backup_name(const char *settings, const char *date, char *out, size_t cap)
{
    int k;
    for (k = 1; k < 20; k++) {
        if (k == 1) snprintf(out, cap, "%s.meok-bak-%s", settings, date); else snprintf(out, cap, "%s.meok-bak-%s-%d", settings, date, k);
        if (mk_os_exists(out, NULL, NULL) == 0) return 0;
    }
    return -1;
}

/* The backup, then the new text beside the file and a replace. Any failure leaves the original as it was. */
static int write_changed(const char *settings, const unsigned char *orig, size_t on, const char *neu, size_t nn, const char *date, mk_bridge_result *r)
{
    char d[16];
    mk_oserr e;
    unsigned char *chk = NULL;
    size_t cn = 0;
    mk_os_tmp *t;
    if (date_ok(date)) snprintf(d, sizeof d, "%s", date); else today(d);
    if (backup_name(settings, d, r->backup, sizeof r->backup) != 0) { r->backup[0] = 0; whyf(r->why, sizeof r->why, "no free name for the backup copy"); return MK_BRIDGE_IO; }
    if (mk_os_copy_file(settings, r->backup, &e) != 0) { r->backup[0] = 0; snprintf(r->why, sizeof r->why, "the backup copy could not be made (%s)", mk_os_err_name(e.cls)); return MK_BRIDGE_IO; }
    if (mk_os_read_all(r->backup, 8u << 20, &chk, &cn, &e) != 0 || cn != on || memcmp(chk, orig, on) != 0) {
        free(chk); mk_os_delete(r->backup); r->backup[0] = 0;
        whyf(r->why, sizeof r->why, "the backup copy differs from the original"); return MK_BRIDGE_IO;
    }
    free(chk);
    t = mk_os_tmp_create(settings, &e);
    if (!t) { snprintf(r->why, sizeof r->why, "a temporary file could not be made beside the settings file (%s)", mk_os_err_name(e.cls)); return MK_BRIDGE_IO; }
    if (mk_os_tmp_write(t, neu, nn, &e) != 0 || mk_os_tmp_commit(t, &e) != 0) { mk_os_tmp_discard(t, 1); snprintf(r->why, sizeof r->why, "the new text could not be written (%s)", mk_os_err_name(e.cls)); return MK_BRIDGE_IO; }
    if (mk_os_replace(mk_os_tmp_path(t), settings, 1, &e) != 0) { mk_os_tmp_discard(t, 1); snprintf(r->why, sizeof r->why, "the settings file could not be replaced (%s)", mk_os_err_name(e.cls)); return MK_BRIDGE_IO; }
    mk_os_tmp_discard(t, 0);
    return MK_BRIDGE_OK;
}

int mk_bridge_add_file(const char *settings, const char *exe, const char *date, mk_bridge_result *r)
{
    unsigned char *data = NULL;
    size_t len = 0, nn = 0;
    char *neu = NULL;
    int rc;
    memset(r, 0, sizeof *r);
    if ((rc = load(settings, &data, &len, r)) != MK_BRIDGE_OK) return rc;
    rc = mk_bridge_add_text((const char *)data, len, exe, &neu, &nn, &r->what, r->why, sizeof r->why);
    if (rc == MK_BRIDGE_OK && r->what == MK_BRIDGE_INSERTED) rc = write_changed(settings, data, len, neu, nn, date, r);
    free(neu); free(data);
    return rc;
}

int mk_bridge_remove_file(const char *settings, const char *date, mk_bridge_result *r)
{
    unsigned char *data = NULL;
    size_t len = 0, nn = 0;
    char *neu = NULL;
    int rc;
    memset(r, 0, sizeof *r);
    if ((rc = load(settings, &data, &len, r)) != MK_BRIDGE_OK) return rc;
    rc = mk_bridge_remove_text((const char *)data, len, &neu, &nn, &r->what, r->why, sizeof r->why);
    if (rc == MK_BRIDGE_OK && r->what == MK_BRIDGE_REMOVED) rc = write_changed(settings, data, len, neu, nn, date, r);
    free(neu); free(data);
    return rc;
}

int mk_bridge_added_by_meok(const char *settings)
{
    unsigned char *data = NULL;
    size_t len = 0;
    mk_oserr e;
    char pat[1100];
    int own, bak;
    if (mk_os_read_all(settings, 8u << 20, &data, &len, &e) != 0) return -1;
    own = mk_bridge_has_own_entry((const char *)data, len);
    free(data);
    if (own != 1) return own;
    snprintf(pat, sizeof pat, "%s.meok-bak-*", settings);
    bak = mk_os_glob_exists(pat);
    return bak == 1 ? 1 : 0;
}

int mk_bridge_meok_exe(char *out, size_t cap)
{
    char dir[1000];
    if (mk_os_module_dir(dir, sizeof dir) != 0) return -1;
    return snprintf(out, cap, "%s\\Meok.exe", dir) < (int)cap ? 0 : -1;
}

int mk_bridge_default_settings_path(char *out, size_t cap)
{
    char base[1000];
    if (mk_os_local_appdata(base, sizeof base) != 0) return -1;
    return snprintf(out, cap, "%s\\SumatraPDF\\SumatraPDF-settings.txt", base) < (int)cap ? 0 : -1;
}

/* ---------------------------------------------------------------------------------------------------------------------------------- SumatraPDF.exe */

static int is_file(const char *p) { int dir = 0; return p && p[0] && mk_os_exists(p, &dir, NULL) == 1 && !dir; }

int mk_sumatra_pick(const char *setting, const char *local_appdata, const char *app_path, char *out, size_t cap, const char **source)
{
    char c[1100], q[1100];
    if (is_file(setting) && strlen(setting) < cap) { strcpy(out, setting); if (source) *source = "setting"; return 1; }
    if (local_appdata && local_appdata[0] && snprintf(c, sizeof c, "%s\\SumatraPDF\\SumatraPDF.exe", local_appdata) < (int)sizeof c && is_file(c) && strlen(c) < cap) {
        strcpy(out, c); if (source) *source = "localappdata"; return 1;
    }
    if (app_path && app_path[0]) {                         /* App Paths values are often quoted */
        size_t n = strlen(app_path);
        const char *a = app_path;
        if (n >= 2 && a[0] == '"' && a[n - 1] == '"') { a++; n -= 2; }
        if (n < sizeof q) { memcpy(q, a, n); q[n] = 0; if (is_file(q) && n < cap) { strcpy(out, q); if (source) *source = "apppaths"; return 1; } }
    }
    return 0;
}

size_t mk_sumatra_open_cmdline(const char *exe, const char *file, int page, char *out, size_t cap)
{
    int n = snprintf(out, cap, "\"%s\" \"%s\" -page %d", exe, file, page < 1 ? 1 : page);
    return n > 0 && (size_t)n < cap ? (size_t)n : 0;
}

size_t mk_sumatra_print_cmdline(const char *exe, const char *file, char *out, size_t cap)
{
    int n = snprintf(out, cap, "\"%s\" -print-dialog \"%s\"", exe, file);
    return n > 0 && (size_t)n < cap ? (size_t)n : 0;
}
