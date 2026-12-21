/* mk_fonts.c: the Windows system-font loader (design 5.1, P0: everything else depends on it).
 *
 * Why. A MuPDF built without its bundled CJK fonts finds nothing in Korean text set in a non-embedded font, and says
 * nothing about it (design 5.1, run A). The three hooks below are installed in every context the core creates
 * (mk_new_context), and serve MuPDF's requests from the fonts Windows already has.
 *
 *   load_sys       non-embedded Latin fonts: the exact face (normalised name and style), else the same family in another
 *                  style (MuPDF synthesises bold and italic), and nothing when exact metrics are needed.
 *   load_cjk       by name (fast table, aliases, index), else by ordering: Korea malgun.ttf or batang.ttc, Japan msgothic.ttc
 *                  or msmincho.ttc, GB msyh.ttc or simsun.ttc, CNS msjh.ttc or mingliu.ttc, last resort malgun.ttf.
 *   load_fallback  Hangul and Han as above, symbols from seguisym.ttf, everything else nothing.
 *
 * Font files are mapped read-only (mk_os_map_file) and handed to MuPDF as shared memory (fz_new_font_from_memory), so a
 * 13 MB font costs file-backed pages, not private bytes. A file is mapped once per process and stays mapped: an fz_buffer
 * has no drop hook that could unmap it, and a font may outlive any one session. Faces of a .ttc are told apart by index.
 *
 * Failure is never quiet. When MuPDF asks for a CJK font and none can be supplied (no file, or the test switch), the hook
 * records it in the session (mk_fontnotes) and mk_fonts_require() turns that into FONT_LOADER_UNAVAILABLE for any command
 * that must not report "nothing found" (design 6.9, T-FONT-02). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mupdf/ucdn.h"
#include "mk_priv.h"

/* ================================================================== state (all under mk_os_font_lock) */

typedef struct { char *path; const unsigned char *data; size_t len; } fmap;
typedef struct { char *path; int user; } ffile;
typedef struct { char key[MK_FONT_KEY_MAX]; int file, face, weight, italic; unsigned fstype, cp; char family[64]; } fent;

static struct {
    int    dirs_done;
    char   sys_dir[512], user_dir[512];
    fmap  *maps;   int nmaps, capmaps;
    int    index_built;
    ffile *files;  int nfiles, capfiles;
    fent  *ents;   int nents, capents;
    double index_ms;
} G;

static int g_no_loader;

void mk_fonts_test_no_loader(int on) { g_no_loader = on; }

void mk_fonts_test_dirs(const char *sys_dir, const char *user_dir)
{
    int i;
    mk_os_font_lock();
    for (i = 0; i < G.nfiles; i++) free(G.files[i].path);
    G.nfiles = G.nents = 0;
    G.index_built = 0;
    G.index_ms = 0;
    G.dirs_done = 0;
    if (sys_dir || user_dir) {                       /* NULL, NULL: the real folders are looked up again at the next request */
        snprintf(G.sys_dir, sizeof G.sys_dir, "%s", sys_dir ? sys_dir : "");
        snprintf(G.user_dir, sizeof G.user_dir, "%s", user_dir ? user_dir : "");
        G.dirs_done = 1;
    }
    mk_os_font_unlock();
}

static void ensure_dirs(void)
{
    if (G.dirs_done) return;
    mk_os_font_dirs(G.sys_dir, sizeof G.sys_dir, G.user_dir, sizeof G.user_dir);
    G.dirs_done = 1;
}

static char *dup_str(const char *s)
{
    size_t n = strlen(s) + 1;
    char *p = (char *)malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

static int path_eq(const char *a, const char *b)       /* case-insensitive (ASCII), / equals \ */
{
    for (; *a && *b; a++, b++) {
        int x = lower((unsigned char)*a), y = lower((unsigned char)*b);
        if (x == '/') x = '\\';
        if (y == '/') y = '\\';
        if (x != y) return 0;
    }
    return *a == *b;
}

static int ci_contains(const char *s, const char *word)
{
    size_t n = strlen(word), i;
    if (!s) return 0;
    for (; *s; s++) {
        for (i = 0; i < n && s[i] && lower((unsigned char)s[i]) == word[i]; i++) { }
        if (i == n) return 1;
    }
    return 0;
}

/* ================================================================== mapping cache */

static const unsigned char *map_locked(const char *path, size_t *len)
{
    const unsigned char *d = NULL;
    size_t n = 0;
    int i;
    for (i = 0; i < G.nmaps; i++)
        if (path_eq(G.maps[i].path, path)) { *len = G.maps[i].len; return G.maps[i].data; }
    if (mk_os_map_file(path, &d, &n) != 0) return NULL;
    if (G.nmaps == G.capmaps) {
        int nc = G.capmaps ? G.capmaps * 2 : 16;
        fmap *nm = (fmap *)realloc(G.maps, (size_t)nc * sizeof *nm);
        if (!nm) { mk_os_unmap(d); return NULL; }
        G.maps = nm;
        G.capmaps = nc;
    }
    G.maps[G.nmaps].path = dup_str(path);
    G.maps[G.nmaps].data = d;
    G.maps[G.nmaps].len = n;
    if (!G.maps[G.nmaps].path) { mk_os_unmap(d); return NULL; }
    G.nmaps++;
    *len = n;
    return d;
}

const unsigned char *mk_fonts_map(const char *path_utf8, size_t *len)
{
    size_t n = 0;
    const unsigned char *d;
    mk_os_font_lock();
    d = map_locked(path_utf8, &n);
    mk_os_font_unlock();
    if (len) *len = d ? n : 0;
    return d;
}

int mk_fonts_owner(const void *p, char *path, size_t cap, size_t *file_len)
{
    int i, found = 0;
    const unsigned char *q = (const unsigned char *)p;
    mk_os_font_lock();
    for (i = 0; i < G.nmaps && !found; i++)
        if (q >= G.maps[i].data && q < G.maps[i].data + G.maps[i].len) {
            snprintf(path, cap, "%s", G.maps[i].path);
            if (file_len) *file_len = G.maps[i].len;
            found = 1;
        }
    mk_os_font_unlock();
    return found;
}

/* ================================================================== names */

static const char *const k_style_words[] = { "regular", "bold", "italic", "oblique", "mt", "ps", "medium", "light" };

void mk_font_key(const char *name, char *out, size_t cap)
{
    char tmp[MK_FONT_KEY_MAX * 3];
    size_t n = 0, i;
    const unsigned char *p = (const unsigned char *)(name ? name : "");
    int again = 1;
    if (cap == 0) return;
    if (strlen((const char *)p) > 7 && p[6] == '+') {                 /* ABCDEF+ subset prefix */
        for (i = 0; i < 6 && p[i] >= 'A' && p[i] <= 'Z'; i++) { }
        if (i == 6) p += 7;
    }
    for (; *p && n + 1 < sizeof tmp; p++) {
        if (*p == ' ' || *p == '-' || *p == '_' || *p == ',') continue;
        tmp[n++] = (char)lower(*p);
    }
    tmp[n] = '\0';
    while (again) {                                                   /* trailing style words, never down to nothing */
        again = 0;
        for (i = 0; i < sizeof k_style_words / sizeof k_style_words[0]; i++) {
            size_t l = strlen(k_style_words[i]);
            if (n > l && memcmp(tmp + n - l, k_style_words[i], l) == 0) { n -= l; tmp[n] = '\0'; again = 1; break; }
        }
    }
    if (n >= cap) {
        n = cap - 1;
        while (n > 0 && ((unsigned char)tmp[n] & 0xC0) == 0x80) n--;      /* do not cut a UTF-8 sequence */
    }
    memcpy(out, tmp, n);
    out[n] = '\0';
}

/* ================================================================== sfnt: table directory, name, OS/2, head */

#define TAG(a, b, c, d) (((unsigned)(a) << 24) | ((unsigned)(b) << 16) | ((unsigned)(c) << 8) | (unsigned)(d))
static unsigned be16(const unsigned char *p) { return ((unsigned)p[0] << 8) | p[1]; }
static unsigned be32(const unsigned char *p) { return ((unsigned)p[0] << 24) | ((unsigned)p[1] << 16) | ((unsigned)p[2] << 8) | p[3]; }

static void utf16be_to_utf8(const unsigned char *p, size_t nbytes, char *out, size_t cap)
{
    size_t i = 0, o = 0;
    while (i + 1 < nbytes && o + 5 < cap) {
        unsigned c = be16(p + i);
        i += 2;
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < nbytes) {
            unsigned d = be16(p + i);
            if (d >= 0xDC00 && d < 0xE000) { c = 0x10000 + ((c - 0xD800) << 10) + (d - 0xDC00); i += 2; }
        }
        if (c >= 0xD800 && c < 0xE000) c = 0xFFFD;
        if (c < 0x80) out[o++] = (char)c;
        else if (c < 0x800) { out[o++] = (char)(0xC0 | (c >> 6)); out[o++] = (char)(0x80 | (c & 63)); }
        else if (c < 0x10000) { out[o++] = (char)(0xE0 | (c >> 12)); out[o++] = (char)(0x80 | ((c >> 6) & 63)); out[o++] = (char)(0x80 | (c & 63)); }
        else { out[o++] = (char)(0xF0 | (c >> 18)); out[o++] = (char)(0x80 | ((c >> 12) & 63)); out[o++] = (char)(0x80 | ((c >> 6) & 63)); out[o++] = (char)(0x80 | (c & 63)); }
    }
    out[o] = '\0';
}

/* One face whose sfnt header is at off. Reads only the directory, name, OS/2 and head tables (design 5.1). */
static int scan_face(const unsigned char *d, size_t n, size_t off, mk_fontface *f)
{
    unsigned ver, ntab, i, count, soff, k, nc = 0;
    size_t name_o = 0, name_l = 0, os2_o = 0, os2_l = 0, head_o = 0, head_l = 0;
    struct { unsigned lang, id; char s[96]; } c[24];
    if (off > n || n - off < 12) return 0;
    ver = be32(d + off);
    if (ver != 0x00010000u && ver != TAG('t', 'r', 'u', 'e') && ver != TAG('O', 'T', 'T', 'O')) return 0;
    ntab = be16(d + off + 4);
    if (ntab == 0 || ntab > 256 || n - off < 12 + (size_t)ntab * 16) return 0;
    for (i = 0; i < ntab; i++) {
        const unsigned char *r = d + off + 12 + (size_t)i * 16;
        unsigned tag = be32(r), o = be32(r + 8), l = be32(r + 12);
        if ((size_t)o > n || (size_t)l > n - o) continue;
        if (tag == TAG('n', 'a', 'm', 'e')) { name_o = o; name_l = l; }
        else if (tag == TAG('O', 'S', '/', '2')) { os2_o = o; os2_l = l; }
        else if (tag == TAG('h', 'e', 'a', 'd')) { head_o = o; head_l = l; }
    }
    if (name_l < 6) return 0;
    memset(f, 0, sizeof *f);
    f->weight = 400;
    if (os2_l >= 10) {
        const unsigned char *o = d + os2_o;
        f->weight = (int)be16(o + 4);
        f->fstype = be16(o + 8);
        if (os2_l >= 64) f->italic = (be16(o + 62) & 1) ? 1 : 0;
        if (os2_l >= 86) f->codepages = be32(o + 78);           /* ulCodePageRange1: bit 17 JIS, 18 GBK, 19 Wansung, 20 Big5, 21 Johab */
    } else if (head_l >= 46) {
        unsigned mac = be16(d + head_o + 44);                  /* macStyle: bit 0 bold, bit 1 italic */
        f->weight = (mac & 1) ? 700 : 400;
        f->italic = (mac & 2) ? 1 : 0;
    }
    {
        const unsigned char *nt = d + name_o;
        count = be16(nt + 2);
        soff = be16(nt + 4);
        for (k = 0; k < count && nc < 24 && 6 + (size_t)(k + 1) * 12 <= name_l; k++) {
            const unsigned char *r = nt + 6 + (size_t)k * 12;
            unsigned plat = be16(r), enc = be16(r + 2), lang = be16(r + 4), id = be16(r + 6), len = be16(r + 8), o = be16(r + 10);
            if (plat != 3 || (enc != 1 && enc != 10) || (id != 1 && id != 4 && id != 6)) continue;
            if ((size_t)soff + o + len > name_l) continue;
            utf16be_to_utf8(nt + soff + o, len, c[nc].s, sizeof c[nc].s);
            c[nc].lang = lang;
            c[nc].id = id;
            nc++;
        }
    }
    {
        int only_wanted = 0;
        for (k = 0; k < nc; k++) if (c[k].lang == 0x409 || c[k].lang == 0x412) only_wanted = 1;     /* English and Korean, else any language */
        for (k = 0; k < nc; k++) {
            char key[MK_FONT_KEY_MAX];
            int j, dup = 0;
            if (only_wanted && c[k].lang != 0x409 && c[k].lang != 0x412) continue;
            if (c[k].id == 1 && (c[k].lang == 0x409 || !f->family[0])) snprintf(f->family, sizeof f->family, "%s", c[k].s);
            mk_font_key(c[k].s, key, sizeof key);
            if (!key[0]) continue;
            for (j = 0; j < f->nkeys; j++) if (strcmp(f->keys[j], key) == 0) dup = 1;
            if (!dup && f->nkeys < (int)(sizeof f->keys / sizeof f->keys[0])) strcpy(f->keys[f->nkeys++], key);
        }
    }
    return f->nkeys > 0;
}

int mk_fonts_sfnt_scan(const unsigned char *d, size_t n, mk_fontface *out, int max)
{
    int found = 0;
    if (!d || n < 12 || max <= 0) return 0;
    if (be32(d) == TAG('t', 't', 'c', 'f') && n >= 16) {
        unsigned nf = be32(d + 8), i;
        if (nf > 64) nf = 64;
        for (i = 0; i < nf && found < max && 12 + (size_t)(i + 1) * 4 <= n; i++)
            if (scan_face(d, n, be32(d + 12 + (size_t)i * 4), &out[found])) { out[found].face = (int)i; found++; }
    } else if (scan_face(d, n, 0, &out[0])) {
        out[0].face = 0;
        found = 1;
    }
    return found;
}

/* ================================================================== the index (built on the first miss, kept for the process) */

static int add_file(const char *path, int user)
{
    if (G.nfiles == G.capfiles) {
        int nc = G.capfiles ? G.capfiles * 2 : 256;
        ffile *nf = (ffile *)realloc(G.files, (size_t)nc * sizeof *nf);
        if (!nf) return -1;
        G.files = nf;
        G.capfiles = nc;
    }
    G.files[G.nfiles].path = dup_str(path);
    G.files[G.nfiles].user = user;
    return G.files[G.nfiles].path ? G.nfiles++ : -1;
}

static void add_ent(const char *key, int file, const mk_fontface *f)
{
    fent *e;
    if (G.nents == G.capents) {
        int nc = G.capents ? G.capents * 2 : 1024;
        fent *ne = (fent *)realloc(G.ents, (size_t)nc * sizeof *ne);
        if (!ne) return;
        G.ents = ne;
        G.capents = nc;
    }
    e = &G.ents[G.nents++];
    snprintf(e->key, sizeof e->key, "%s", key);
    e->file = file;
    e->face = f->face;
    e->weight = f->weight;
    e->italic = f->italic;
    e->fstype = f->fstype;
    e->cp = f->codepages;
    snprintf(e->family, sizeof e->family, "%s", f->family);
}

struct scan_ctx { const char *dir; int user; };

static void index_file(const char *path, int user)
{
    const unsigned char *d;
    size_t n;
    mk_fontface faces[16];
    int nf, i, j, fi;
    if (mk_os_map_file(path, &d, &n) != 0) return;
    nf = mk_fonts_sfnt_scan(d, n, faces, 16);                 /* touches only the pages that hold the directory and the name table */
    mk_os_unmap(d);
    if (nf == 0 || (fi = add_file(path, user)) < 0) return;
    for (i = 0; i < nf; i++)
        for (j = 0; j < faces[i].nkeys; j++) add_ent(faces[i].keys[j], fi, &faces[i]);
}

static int scan_cb(void *user, const char *name)
{
    struct scan_ctx *c = (struct scan_ctx *)user;
    size_t n = strlen(name);
    char path[1024];
    if (n < 5 || n > 200) return 1;
    if (!(ci_contains(name + n - 4, ".ttf") || ci_contains(name + n - 4, ".otf") || ci_contains(name + n - 4, ".ttc"))) return 1;
    snprintf(path, sizeof path, "%s\\%s", c->dir, name);
    index_file(path, c->user);
    return 1;
}

static void index_build(void)
{
    double t0;
    struct scan_ctx c;
    if (G.index_built) return;
    t0 = mk_os_now_ms();
    G.index_built = 1;
    ensure_dirs();
    c.dir = G.sys_dir;  c.user = 0;
    if (G.sys_dir[0]) mk_os_list_dir(G.sys_dir, scan_cb, &c);          /* the system folder first: it wins a tie */
    c.dir = G.user_dir; c.user = 1;
    if (G.user_dir[0]) mk_os_list_dir(G.user_dir, scan_cb, &c);
    G.index_ms = mk_os_now_ms() - t0;
}

/* ================================================================== resolution */

/* Well-known files, answered without scanning (design 5.1). weight 400 or 700; italic is 0 for all of them. */
static const struct { const char *key, *file; int face, weight; } k_fast[] = {
    { "malgungothic", "malgun.ttf", 0, 400 }, { "malgungothic", "malgunbd.ttf", 0, 700 },
    { "\xeb\xa7\x91\xec\x9d\x80\xea\xb3\xa0\xeb\x94\x95", "malgun.ttf", 0, 400 },                       /* 맑은 고딕 */
    { "\xeb\xa7\x91\xec\x9d\x80\xea\xb3\xa0\xeb\x94\x95", "malgunbd.ttf", 0, 700 },
    { "batang", "batang.ttc", 0, 400 },    { "\xeb\xb0\x94\xed\x83\x95", "batang.ttc", 0, 400 },                 /* 바탕 */
    { "batangche", "batang.ttc", 1, 400 }, { "\xeb\xb0\x94\xed\x83\x95\xec\xb2\xb4", "batang.ttc", 1, 400 },     /* 바탕체 */
    { "gungsuh", "batang.ttc", 2, 400 },   { "\xea\xb6\x81\xec\x84\x9c", "batang.ttc", 2, 400 },                 /* 궁서 */
    { "gungsuhche", "batang.ttc", 3, 400 }, { "\xea\xb6\x81\xec\x84\x9c\xec\xb2\xb4", "batang.ttc", 3, 400 },   /* 궁서체 */
    { "gulim", "gulim.ttc", 0, 400 },      { "\xea\xb5\xb4\xeb\xa6\xbc", "gulim.ttc", 0, 400 },                 /* 굴림 */
    { "gulimche", "gulim.ttc", 1, 400 },   { "\xea\xb5\xb4\xeb\xa6\xbc\xec\xb2\xb4", "gulim.ttc", 1, 400 },     /* 굴림체 */
    { "dotum", "gulim.ttc", 2, 400 },      { "\xeb\x8f\x8b\xec\x9b\x80", "gulim.ttc", 2, 400 },                 /* 돋움 */
    { "dotumche", "gulim.ttc", 3, 400 },   { "\xeb\x8f\x8b\xec\x9b\x80\xec\xb2\xb4", "gulim.ttc", 3, 400 },   /* 돋움체 */
};
#define N_FAST ((int)(sizeof k_fast / sizeof k_fast[0]))

/* Names that appear in PDFs but in no font file (design 5.1). The target is a key of the fast table; the fast table is
 * tried first, so a Gulim or Dotum that is installed is always used by name. */
static const struct { const char *prefix, *target; } k_alias[] = {
    { "hysmyeongjo", "batang" }, { "hymyeongjo", "batang" }, { "batang", "batang" },
    { "hyshinmyeongjo", "batang" }, { "hy\xec\x8b\xa0\xeb\xaa\x85\xec\xa1\xb0", "batang" }, { "hy\xea\xb2\xac\xeb\xaa\x85\xec\xa1\xb0", "batang" },
    { "hygothic", "malgungothic" }, { "dotum", "malgungothic" }, { "gulim", "malgungothic" },
    { "hy\xea\xb2\xac\xea\xb3\xa0\xeb\x94\x95", "malgungothic" }, { "hy\xec\xa4\x91\xea\xb3\xa0\xeb\x94\x95", "malgungothic" },
};

/* The standard 14 names: MuPDF's own copies are the right answer, so they never cost an index scan. */
static int is_std14(const char *key)
{
    static const char *const k[] = { "helvetica", "times", "timesroman", "courier", "symbol", "zapfdingbats" };
    size_t i;
    for (i = 0; i < sizeof k / sizeof k[0]; i++) if (strcmp(key, k[i]) == 0) return 1;
    return 0;
}

typedef struct { int fast; int idx; int weight, italic; } cref;       /* fast >= 0: row of k_fast; else entry idx of the index */

/* Best candidate for the style asked for, or -1. Exact style: same italic and same side of bold (weight 600), nearest weight.
 * When exact metrics are not required the other styles of the family are accepted, nearest first. */
static int pick(const cref *r, int n, int bold, int italic, int exact)
{
    int best = -1, best_score = 1 << 30, i;
    for (i = 0; i < n; i++) {
        int same_i = r[i].italic == italic, same_b = (r[i].weight >= 600) == (bold != 0);
        int score = abs(r[i].weight - (bold ? 700 : 400));
        if (!same_i || !same_b) {
            if (exact) continue;
            score += 10000 + (same_i ? 0 : 2000);
        }
        if (score < best_score) { best_score = score; best = i; }
    }
    return best;
}

static void join(char *out, size_t cap, const char *dir, const char *file) { snprintf(out, cap, "%s\\%s", dir, file); }

static void fill_sel(mk_fontsel *s, const char *path, int face, int weight, int italic, unsigned fstype, const char *family, int user, const char *step)
{
    const char *base = strrchr(path, '\\');
    memset(s, 0, sizeof *s);
    snprintf(s->path, sizeof s->path, "%s", path);
    snprintf(s->file, sizeof s->file, "%s", base ? base + 1 : path);
    s->face = face;
    s->weight = weight;
    s->italic = italic;
    s->fstype = fstype;
    snprintf(s->family, sizeof s->family, "%s", family ? family : "");
    s->user_dir = user;
    s->step = step;
}

/* Fast-table rows for a key whose files exist; returns the chosen row filled into sel. */
static int try_fast(const char *key, int bold, int italic, int exact, const char *step, mk_fontsel *sel)
{
    cref r[8];
    int n = 0, i, b;
    size_t len;
    char path[1024];
    for (i = 0; i < N_FAST && n < 8; i++)
        if (strcmp(k_fast[i].key, key) == 0) {
            join(path, sizeof path, G.sys_dir, k_fast[i].file);
            if (!map_locked(path, &len)) continue;                       /* an optional font that is not installed */
            r[n].fast = i; r[n].idx = -1; r[n].weight = k_fast[i].weight; r[n].italic = 0;
            n++;
        }
    b = pick(r, n, bold, italic, exact);
    if (b < 0) return 0;
    join(path, sizeof path, G.sys_dir, k_fast[r[b].fast].file);
    fill_sel(sel, path, k_fast[r[b].fast].face, r[b].weight, 0, 8u, "", 0, step);
    return 1;
}

static int cp_ok(unsigned cp, int ordering)
{
    switch (ordering) {
    case FZ_ADOBE_KOREA: return (cp & ((1u << 19) | (1u << 21))) != 0;
    case FZ_ADOBE_JAPAN: return (cp & (1u << 17)) != 0;
    case FZ_ADOBE_GB:    return (cp & (1u << 18)) != 0;
    case FZ_ADOBE_CNS:   return (cp & (1u << 20)) != 0;
    }
    return 0;
}

static int try_index(const char *key, int bold, int italic, int exact, int ordering, mk_fontsel *sel)
{
    cref r[48];
    int n = 0, i, b;
    index_build();
    for (i = 0; i < G.nents && n < 48; i++) {
        const fent *e = &G.ents[i];
        if (strcmp(e->key, key) != 0) continue;
        if (ordering >= 0 && !cp_ok(e->cp, ordering)) continue;       /* a CJK request needs a font that covers that script */
        r[n].fast = -1; r[n].idx = i; r[n].weight = e->weight; r[n].italic = e->italic;
        n++;
    }
    b = pick(r, n, bold, italic, exact);
    if (b < 0) return 0;
    {
        const fent *e = &G.ents[r[b].idx];
        fill_sel(sel, G.files[e->file].path, e->face, e->weight, e->italic, e->fstype, e->family, G.files[e->file].user, "index");
    }
    return 1;
}

/* design 5.1 table, load_cjk, last row: by ordering; if the file is absent the other font of the pair, then malgun.ttf. */
static int try_ordering(int ordering, int serif, int bold, mk_fontsel *sel)
{
    static const char *const pair[4][2] = {            /* [FZ_ADOBE_*][serif]: CNS, GB, JAPAN, KOREA */
        { "msjh.ttc", "mingliu.ttc" }, { "msyh.ttc", "simsun.ttc" }, { "msgothic.ttc", "msmincho.ttc" }, { "malgun.ttf", "batang.ttc" } };
    const char *order[3];
    size_t len;
    int i;
    char path[1024];
    if (ordering < 0 || ordering > 3) ordering = FZ_ADOBE_KOREA;
    order[0] = pair[ordering][serif ? 1 : 0];
    order[1] = pair[ordering][serif ? 0 : 1];
    order[2] = "malgun.ttf";
    for (i = 0; i < 3; i++) {
        const char *f = order[i];
        if (bold && strcmp(f, "malgun.ttf") == 0) {                       /* the bold file first, then the regular one */
            join(path, sizeof path, G.sys_dir, "malgunbd.ttf");
            if (map_locked(path, &len)) { fill_sel(sel, path, 0, 700, 0, 8u, "", 0, "ordering"); return 1; }
        }
        join(path, sizeof path, G.sys_dir, f);
        if (map_locked(path, &len)) { fill_sel(sel, path, 0, 400, 0, 8u, "", 0, "ordering"); return 1; }
    }
    return 0;
}

static int resolve_locked(const char *name, int bold, int italic, int ordering, int serif, int exact, int force_index, mk_fontsel *out)
{
    char key[MK_FONT_KEY_MAX];
    size_t i;
    ensure_dirs();
    mk_font_key(name, key, sizeof key);
    if (ordering < 0 && is_std14(key)) return 0;
    if (!force_index && key[0] && G.sys_dir[0]) {
        if (try_fast(key, bold, italic, exact, "fast", out)) return 1;
        if (ordering >= 0)
            for (i = 0; i < sizeof k_alias / sizeof k_alias[0]; i++)
                if (strncmp(key, k_alias[i].prefix, strlen(k_alias[i].prefix)) == 0 && try_fast(k_alias[i].target, bold, italic, 0, "alias", out)) return 1;
    }
    if (key[0] && strcmp(key, "sourcehanserif") != 0 && try_index(key, bold, italic, ordering < 0 ? exact : 0, ordering, out)) return 1;
    if (ordering >= 0 && !force_index && G.sys_dir[0]) return try_ordering(ordering, serif, bold, out);
    return 0;
}

/* A fast-table or ordering row names a file and a face; what the face says about itself (family, weight, italic bit, fsType)
 * is read from the mapped file, so nothing in a result is an assumption of the table. */
static void enrich(mk_fontsel *s)
{
    size_t len = 0;
    const unsigned char *d = map_locked(s->path, &len);
    mk_fontface f[16];
    int n, i;
    if (!d) return;
    n = mk_fonts_sfnt_scan(d, len, f, 16);
    for (i = 0; i < n; i++)
        if (f[i].face == s->face) {
            s->weight = f[i].weight;
            s->italic = f[i].italic;
            s->fstype = f[i].fstype;
            snprintf(s->family, sizeof s->family, "%s", f[i].family);
            return;
        }
}

int mk_fonts_resolve(const char *name, int bold, int italic, int ordering, int serif, int exact_metrics, int force_index, mk_fontsel *out)
{
    int ok;
    memset(out, 0, sizeof *out);
    mk_os_font_lock();
    ok = resolve_locked(name ? name : "", bold, italic, ordering, serif, exact_metrics, force_index, out);
    if (ok && strcmp(out->step, "index") != 0) enrich(out);
    mk_os_font_unlock();
    return ok;
}

/* ================================================================== the hooks */

static mk_fontnotes *notes_of(fz_context *ctx)
{
    mk_diag *d = (mk_diag *)fz_user_context(ctx);
    return d ? &d->fonts : NULL;
}

static void note_sys(fz_context *ctx, int served)
{
    mk_fontnotes *n = notes_of(ctx);
    if (!n) return;
    __atomic_fetch_add(&n->sys_requests, 1, __ATOMIC_SEQ_CST);
    if (served) __atomic_fetch_add(&n->sys_served, 1, __ATOMIC_SEQ_CST);
}

static void note_cjk(fz_context *ctx, int ok, const char *why)
{
    mk_fontnotes *n = notes_of(ctx);
    if (!n) return;
    __atomic_fetch_add(&n->cjk_requests, 1, __ATOMIC_SEQ_CST);
    if (!ok && __atomic_fetch_add(&n->cjk_failed, 1, __ATOMIC_SEQ_CST) == 0) snprintf(n->first_failure, sizeof n->first_failure, "%s", why);
}

/* The mapped file becomes a MuPDF font. No copy of the file is made: FreeType reads the mapped pages in place. */
static fz_font *make_font(fz_context *ctx, const char *name, const mk_fontsel *sel, int want_bold, int want_italic, char *why, size_t whycap)
{
    size_t len = 0;
    const unsigned char *data;
    fz_font *font = NULL;
    data = mk_fonts_map(sel->path, &len);
    if (!data) { snprintf(why, whycap, "cannot map %s", sel->file); return NULL; }
    fz_try(ctx) font = fz_new_font_from_memory(ctx, name, data, (int)len, sel->face, 0);
    fz_catch(ctx) {
        fz_rethrow_if(ctx, FZ_ERROR_SYSTEM);
        snprintf(why, whycap, "cannot open %s (face %d): %s", sel->file, sel->face, fz_caught_message(ctx));
        font = NULL;
    }
    if (font && sel->weight > 0) {                      /* say what the face really is; MuPDF then synthesises what is missing */
        font->flags.is_bold = sel->weight >= 600;
        font->flags.is_italic = sel->italic != 0;
        font->flags.fake_bold = want_bold && !font->flags.is_bold;
        font->flags.fake_italic = want_italic && !font->flags.is_italic;
    }
    return font;
}

static const char *ordering_name(int o) { return o == FZ_ADOBE_KOREA ? "Korea1" : o == FZ_ADOBE_JAPAN ? "Japan1" : o == FZ_ADOBE_GB ? "GB1" : "CNS1"; }
static const char *ordering_files(int o)
{
    return o == FZ_ADOBE_KOREA ? "malgun.ttf, batang.ttc" : o == FZ_ADOBE_JAPAN ? "msgothic.ttc, msmincho.ttc, malgun.ttf" :
           o == FZ_ADOBE_GB ? "msyh.ttc, simsun.ttc, malgun.ttf" : "msjh.ttc, mingliu.ttc, malgun.ttf";
}

static fz_font *serve_cjk(fz_context *ctx, const char *name, int ordering, int serif, int bold)
{
    mk_fontsel sel;
    char why[200] = "";
    fz_font *f = NULL;
    if (mk_fonts_resolve(name, bold, 0, ordering, serif, 0, 0, &sel)) f = make_font(ctx, name, &sel, bold, 0, why, sizeof why);
    else snprintf(why, sizeof why, "no installed font serves %s text (looked for %s)", ordering_name(ordering), ordering_files(ordering));
    note_cjk(ctx, f != NULL, why);
    return f;
}

static fz_font *hook_sys(fz_context *ctx, const char *name, int bold, int italic, int exact)
{
    mk_fontsel sel;
    char why[200];
    fz_font *f = NULL;
    /* MuPDF passes bold = italic = 0 for the aliases of the standard 14 fonts that carry a descriptor (Arial-BoldMT,
     * TimesNewRomanPS-ItalicMT ...): the style is in the name only. */
    bold = bold || ci_contains(name, "bold");
    italic = italic || ci_contains(name, "italic") || ci_contains(name, "oblique");
    if (mk_fonts_resolve(name, bold, italic, -1, 0, exact, 0, &sel)) f = make_font(ctx, name, &sel, bold, italic, why, sizeof why);
    note_sys(ctx, f != NULL);
    return f;
}

static fz_font *hook_cjk(fz_context *ctx, const char *name, int ordering, int serif)
{
    return serve_cjk(ctx, name ? name : "", ordering, serif, ci_contains(name, "bold"));
}

static fz_font *hook_fallback(fz_context *ctx, int script, int language, int serif, int bold, int italic)
{
    int ordering = -1;
    (void)italic;
    switch (script) {
    case UCDN_SCRIPT_HANGUL: ordering = FZ_ADOBE_KOREA; break;
    case UCDN_SCRIPT_HAN:    ordering = language == FZ_LANG_ja ? FZ_ADOBE_JAPAN : language == FZ_LANG_zh_Hans ? FZ_ADOBE_GB :
                                        language == FZ_LANG_zh_Hant ? FZ_ADOBE_CNS : FZ_ADOBE_KOREA; break;
    case UCDN_SCRIPT_HIRAGANA: case UCDN_SCRIPT_KATAKANA: ordering = FZ_ADOBE_JAPAN; break;
    case UCDN_SCRIPT_BOPOMOFO: ordering = FZ_ADOBE_CNS; break;
    case UCDN_SCRIPT_COMMON: case UCDN_SCRIPT_INHERITED: {                    /* symbols */
        mk_fontsel sel;
        char why[200], path[1024];
        fz_font *f = NULL;
        size_t len;
        memset(&sel, 0, sizeof sel);
        mk_os_font_lock();
        ensure_dirs();
        join(path, sizeof path, G.sys_dir, "seguisym.ttf");
        if (G.sys_dir[0] && map_locked(path, &len)) { fill_sel(&sel, path, 0, 400, 0, 8u, "", 0, "symbols"); enrich(&sel); } else path[0] = '\0';
        mk_os_font_unlock();
        if (path[0]) f = make_font(ctx, NULL, &sel, 0, 0, why, sizeof why);
        return f;
    }
    default: return NULL;
    }
    return serve_cjk(ctx, NULL, ordering, serif, bold);
}

/* Test switch: nothing is supplied, every CJK request is recorded as failed. This is design 5.1 run A, made explicit. */
static fz_font *off_sys(fz_context *ctx, const char *name, int bold, int italic, int exact)
{
    (void)ctx; (void)name; (void)bold; (void)italic; (void)exact;
    return NULL;
}

static fz_font *off_cjk(fz_context *ctx, const char *name, int ordering, int serif)
{
    char why[200];
    (void)name; (void)serif;
    snprintf(why, sizeof why, "the font loader is switched off (test switch); no system font was offered for %s text", ordering_name(ordering));
    note_cjk(ctx, 0, why);
    return NULL;
}

static fz_font *off_fallback(fz_context *ctx, int script, int language, int serif, int bold, int italic)
{
    (void)language; (void)serif; (void)bold; (void)italic;
    if (script == UCDN_SCRIPT_HANGUL || script == UCDN_SCRIPT_HAN || script == UCDN_SCRIPT_HIRAGANA || script == UCDN_SCRIPT_KATAKANA ||
        script == UCDN_SCRIPT_BOPOMOFO)
        note_cjk(ctx, 0, "the font loader is switched off (test switch); no fallback font was offered for CJK text");
    return NULL;
}

void mk_fonts_install(fz_context *ctx, mk_diag *diag)
{
    if (g_no_loader) {
        if (diag) diag->fonts.disabled = 1;
        fz_install_load_system_font_funcs(ctx, off_sys, off_cjk, off_fallback);
    } else {
        fz_install_load_system_font_funcs(ctx, hook_sys, hook_cjk, hook_fallback);
    }
}

/* ================================================================== what later commands ask */

int mk_fonts_unavailable(mk_session *s)
{
    return s ? __atomic_load_n(&s->diag.fonts.cjk_failed, __ATOMIC_SEQ_CST) : 0;
}

mk_status mk_fonts_require(mk_session *s)
{
    const mk_fontnotes *n;
    if (!s) return MK_E_ARG;
    if (mk_fonts_unavailable(s) == 0) return MK_OK;
    n = &s->diag.fonts;
    /* design 6.9, "Font loader failed": the first sentence and the stop are the table's text; the detail helps a person fix it. */
    return mk_fail(s, MK_E_UNSUPPORTED, "FONT_LOADER_UNAVAILABLE", "System fonts could not be loaded. Operation stopped. (%d of %d CJK font requests failed: %s)",
                   __atomic_load_n(&n->cjk_failed, __ATOMIC_SEQ_CST), __atomic_load_n(&n->cjk_requests, __ATOMIC_SEQ_CST), n->first_failure);
}

/* ================================================================== diagnostics */

void mk_fonts_loader_json(const mk_fontnotes *n, mk_json_out *j)
{
    int i;
    mk_json_begin_object(j);
    mk_json_kbool(j, "installed", 1);
    mk_json_kbool(j, "disabled_by_test_switch", n && n->disabled);
    if (n) {
        mk_json_kint(j, "cjk_requests", __atomic_load_n(&n->cjk_requests, __ATOMIC_SEQ_CST));
        mk_json_kint(j, "cjk_failed", __atomic_load_n(&n->cjk_failed, __ATOMIC_SEQ_CST));
        mk_json_kint(j, "sys_requests", __atomic_load_n(&n->sys_requests, __ATOMIC_SEQ_CST));
        mk_json_kint(j, "sys_served", __atomic_load_n(&n->sys_served, __ATOMIC_SEQ_CST));
        mk_json_kstr(j, "first_failure", n->first_failure);
    }
    mk_os_font_lock();
    {
        unsigned long long total = 0;
        for (i = 0; i < G.nmaps; i++) total += G.maps[i].len;
        mk_json_kint(j, "mapped_bytes_total", (long long)total);
    }
    mk_json_kbool(j, "index_built", G.index_built);
    mk_json_kint(j, "index_entries", G.nents);
    mk_json_kint(j, "index_files", G.nfiles);
    mk_json_knum(j, "index_ms", G.index_ms);
    mk_json_key(j, "mapped_files");
    mk_json_begin_array(j);
    for (i = 0; i < G.nmaps; i++) {
        const char *base = strrchr(G.maps[i].path, '\\');
        mk_json_begin_object(j);
        mk_json_kstr(j, "file", base ? base + 1 : G.maps[i].path);
        mk_json_kint(j, "bytes", (long long)G.maps[i].len);
        mk_json_end_object(j);
    }
    mk_json_end_array(j);
    mk_os_font_unlock();
    mk_json_end_object(j);
}

/* Maps FILE once and measures private bytes at each step: the evidence that a mapped font costs no private memory
 * (design 5.1, WP-1.2 acceptance). Step 5 is the control that reads the same file into the heap, as fz_new_font_from_file
 * would, to show the measurement can see a copy. All numbers are bytes of this process. */
int mk_fonts_probe_mapped(const char *file, int face, mk_json_out *j, char *err, size_t errcap)
{
    char path[1024];
    mk_memcounters m0, m1, m2, m3, m4;
    const unsigned char *d1, *d2;
    size_t len = 0, len2 = 0, i, ctrl_len = 0;
    unsigned long long sum = 0;
    unsigned char *ctrl = NULL;
    fz_context *ctx;
    fz_font *font = NULL;
    int gid = 0, ok = 1, already = 0;
    float adv = 0;
    mk_oserr oe;
    mk_global_init(NULL);
    mk_os_font_lock();
    ensure_dirs();
    if (strchr(file, '\\') || strchr(file, '/') || strchr(file, ':')) snprintf(path, sizeof path, "%s", file);
    else join(path, sizeof path, G.sys_dir, file);
    for (i = 0; i < (size_t)G.nmaps; i++) if (path_eq(G.maps[i].path, path)) already = 1;   /* an earlier command of this process mapped it */
    mk_os_font_unlock();
    ctx = mk_new_context(0, NULL);                                    /* made first: its own memory is not part of the measurement */
    if (!ctx) { snprintf(err, errcap, "cannot create a MuPDF context"); return -1; }
    if (mk_os_memory(&m0) != 0) { snprintf(err, errcap, "cannot read the process memory counters"); fz_drop_context(ctx); return -1; }
    d1 = mk_fonts_map(path, &len);
    if (!d1) { snprintf(err, errcap, "cannot map %s", path); fz_drop_context(ctx); return -1; }
    mk_os_memory(&m1);                                               /* after mapping */
    {                                                                 /* make_font is what every hook calls: this measures the real path */
        mk_fontsel sel;
        char why[200] = "";
        fill_sel(&sel, path, face, 0, 0, 0, "", 0, "probe");
        font = make_font(ctx, NULL, &sel, 0, 0, why, sizeof why);
        if (!font) { snprintf(err, errcap, "%s", why); ok = 0; }
    }
    if (font) {
        fz_try(ctx) {
            gid = fz_encode_character(ctx, font, 0x4E2D);           /* U+4E2D: one glyph read through FreeType (Hangul would not be in SimSun) */
            adv = fz_advance_glyph(ctx, font, gid, 0);
        }
        fz_catch(ctx) { snprintf(err, errcap, "FreeType cannot read a glyph of %s face %d: %s", path, face, fz_caught_message(ctx)); ok = 0; }
    }
    mk_os_memory(&m2);                                               /* after the face */
    for (i = 0; i < len; i += 4096) sum += d1[i];                    /* touch every page: the working set grows, private bytes must not */
    mk_os_memory(&m3);
    d2 = mk_fonts_map(path, &len2);                                  /* a second request must return the same view */
    if (mk_os_read_all(path, 512u * 1024u * 1024u, &ctrl, &ctrl_len, &oe) == 0) {
        for (i = 0; i < ctrl_len; i += 4096) sum += ctrl[i];
        mk_os_memory(&m4);                                           /* control: the file copied into private memory */
        free(ctrl);
    } else m4 = m3;
    if (!ok) { if (font) fz_drop_font(ctx, font); fz_drop_context(ctx); return -1; }
    mk_json_begin_object(j);
    mk_json_kstr(j, "file", path);
    mk_json_kint(j, "face", face);
    mk_json_kint(j, "file_bytes", (long long)len);
    mk_json_kstr(j, "family", font ? font->family : "");
    mk_json_kint(j, "glyph_for_U_4E2D", gid);
    mk_json_knum(j, "advance", adv);
    mk_json_kbool(j, "mapped_once", d2 == d1 && len2 == len);
    mk_json_kbool(j, "already_mapped_before_probe", already);       /* then its pages may be resident already: the working set need not grow */
    mk_json_kint(j, "page_checksum", (long long)(sum & 0xFFFFFFFFull));
    mk_json_key(j, "private_bytes");
    mk_json_begin_object(j);
    mk_json_kint(j, "before", (long long)m0.private_bytes);
    mk_json_kint(j, "after_map", (long long)m1.private_bytes);
    mk_json_kint(j, "after_face", (long long)m2.private_bytes);
    mk_json_kint(j, "after_touching_every_page", (long long)m3.private_bytes);
    mk_json_kint(j, "after_control_read", (long long)m4.private_bytes);
    mk_json_end_object(j);
    mk_json_key(j, "working_set_bytes");
    mk_json_begin_object(j);
    mk_json_kint(j, "before", (long long)m0.working_set);
    mk_json_kint(j, "after_map", (long long)m1.working_set);
    mk_json_kint(j, "after_face", (long long)m2.working_set);
    mk_json_kint(j, "after_touching_every_page", (long long)m3.working_set);
    mk_json_kint(j, "after_control_read", (long long)m4.working_set);
    mk_json_end_object(j);
    mk_json_kint(j, "private_growth_mapped", (long long)m3.private_bytes - (long long)m0.private_bytes);
    mk_json_kint(j, "private_growth_control", (long long)m4.private_bytes - (long long)m3.private_bytes);
    mk_json_end_object(j);
    if (font) fz_drop_font(ctx, font);
    fz_drop_context(ctx);
    return 0;
}
