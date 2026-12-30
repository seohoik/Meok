/* mk_index.c: the store of the folder search (mk_index.h).
 *
 * Three files and a lock in <data folder>\index:
 *   key.dat          the key, 32 random bytes, protected by Windows for this user on this computer
 *   catalog.dat      a head of 16 bytes, then records, each encrypted by itself: a folder, a file, a file that is gone, an update that began or ended. The last word on a file counts. New records are appended, so
 *                    whoever is stopped in the middle loses the last record and nothing else.
 *   text-<n>.dat     the packed and encrypted texts. n is in the head of the catalogue: tidying up writes both files anew under the next number, and the renamed catalogue is the switch.
 *   lock             held open by the one program that may change the index
 * A text that nothing refers to any more is overwritten with zeros at once. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <zlib.h>

#include "mk_index.h"
#include "mk_priv.h"
#include "mk_text.h"

#define HEAD       16
#define REC_HEAD   32                                   /* length, nonce, tag */
#define MAX_REC    (1u << 20)
#define MAX_TEXT   (256u << 20)                         /* of one file, unpacked */

static const char k_magic[8] = { 'M', 'E', 'O', 'K', 'I', 'X', 0, 1 };      /* the last byte: the version of the layout */

typedef struct { mk_ix_file f; char *fold; int next; } slot;                /* next: in the row of its hash, 0 = end; of the free places when f.id is 0 */

struct mk_index {
    char *dir;
    int write;
    void *lock;                                         /* of the threads of this process */
    void *held;                                         /* the lock file */
    unsigned char k_text[32], k_num[32];
    void *key;                                          /* for the writer, under the lock */
    void *cat, *txt;                                    /* open files; a reader closes the catalogue once it has read it */
    unsigned gen;
    unsigned long long cat_end, txt_end;
    unsigned long long cat_dead, txt_dead;              /* bytes that nothing needs */
    slot *a; int n, cap, free;                          /* a[0] is not used */
    int *head; unsigned nhead;
    mk_ix_folder *fo; int nfo;
    mk_ix_stamp last;
    int open_end;                                       /* an update began and did not end: the texts are looked at before the next one trusts them */
    int hurt;                                           /* records that could not be read */
};

const char *mk_ix_state_name(int s) { static const char *const n[MK_IX_STATES] = { "indexed", "needs-ocr", "locked", "not-local", "failed" }; return s >= 0 && s < MK_IX_STATES ? n[s] : "failed"; }

/* ====================================================================== bytes */

void mk_ixbuf_put(mk_ixbuf *b, const void *p, size_t n)
{
    if (b->oom) return;
    if (b->n + n > b->cap) {
        size_t nc = b->cap ? b->cap * 2 : 4096;
        unsigned char *np;
        while (nc < b->n + n) nc *= 2;
        if (!(np = (unsigned char *)realloc(b->p, nc))) { b->oom = 1; return; }
        b->p = np; b->cap = nc;
    }
    if (n) memcpy(b->p + b->n, p, n);
    b->n += n;
}
void mk_ixbuf_u8(mk_ixbuf *b, unsigned v) { unsigned char c = (unsigned char)v; mk_ixbuf_put(b, &c, 1); }
void mk_ixbuf_num(mk_ixbuf *b, unsigned long long v)
{
    unsigned char t[10];
    int n = 0;
    do { t[n] = (unsigned char)((v & 127) | (v > 127 ? 128 : 0)); n++; v >>= 7; } while (v);
    mk_ixbuf_put(b, t, (size_t)n);
}
void mk_ixbuf_str(mk_ixbuf *b, const char *s) { size_t n = s ? strlen(s) : 0; mk_ixbuf_num(b, n); mk_ixbuf_put(b, s, n); }

unsigned mk_ixrd_u8(mk_ixrd *r) { if (r->p >= r->e) { r->bad = 1; return 0; } return *r->p++; }
unsigned long long mk_ixrd_num(mk_ixrd *r)
{
    unsigned long long v = 0;
    int sh = 0;
    for (;;) {
        unsigned c = mk_ixrd_u8(r);
        if (r->bad || sh > 63) { r->bad = 1; return 0; }
        v |= (unsigned long long)(c & 127) << sh; sh += 7;
        if (!(c & 128)) return v;
    }
}
const unsigned char *mk_ixrd_bytes(mk_ixrd *r, size_t n)
{
    const unsigned char *p = r->p;
    if (r->bad || n > (size_t)(r->e - r->p)) { r->bad = 1; return NULL; }
    r->p += n;
    return p;
}
char *mk_ixrd_str(mk_ixrd *r)
{
    unsigned long long n = mk_ixrd_num(r);
    const unsigned char *p = n > 1u << 20 ? NULL : mk_ixrd_bytes(r, (size_t)n);
    char *s;
    if (!p || (n && memchr(p, 0, (size_t)n))) { r->bad = 1; return NULL; }
    if (!(s = (char *)malloc((size_t)n + 1))) { r->bad = 1; return NULL; }
    memcpy(s, p, (size_t)n); s[n] = 0;
    return s;
}
static void put32(unsigned char *p, unsigned v) { p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8); p[2] = (unsigned char)(v >> 16); p[3] = (unsigned char)(v >> 24); }
static unsigned get32(const unsigned char *p) { return p[0] | (unsigned)p[1] << 8 | (unsigned)p[2] << 16 | (unsigned)p[3] << 24; }

/* ====================================================================== pieces, streams, marks */

void mk_ixpiece_put(mk_ixbuf *b, const mk_ixpiece *p)
{
    mk_ixbuf_num(b, (unsigned)p->page); mk_ixbuf_u8(b, (unsigned)p->flags);
    mk_ixbuf_num(b, (unsigned)p->rrn); mk_ixbuf_num(b, (unsigned)p->phone); mk_ixbuf_num(b, (unsigned)p->names);
    mk_ixbuf_num(b, (unsigned)p->n_num); mk_ixbuf_put(b, p->num, (size_t)p->n_num * MK_IX_PRINT);
    mk_ixbuf_num(b, p->n); mk_ixbuf_put(b, p->text, p->n);
}

int mk_ixpiece_get(mk_ixrd *r, mk_ixpiece *p)
{
    unsigned long long pg, k, n;
    memset(p, 0, sizeof *p);
    if (r->p >= r->e) return r->bad ? -1 : 0;
    pg = mk_ixrd_num(r); p->flags = (int)mk_ixrd_u8(r);
    p->rrn = (int)(mk_ixrd_num(r) & 0xFFFFFF); p->phone = (int)(mk_ixrd_num(r) & 0xFFFFFF); p->names = (int)(mk_ixrd_num(r) & 0xFFFFFF);
    k = mk_ixrd_num(r);
    if (r->bad || pg > 0x7FFFFFFF || k > 1u << 24) return -1;
    p->page = (int)pg; p->n_num = (int)k; p->num = mk_ixrd_bytes(r, (size_t)k * MK_IX_PRINT);
    n = mk_ixrd_num(r);
    if (r->bad || n > MAX_TEXT) return -1;
    p->n = (size_t)n; p->text = (const char *)mk_ixrd_bytes(r, p->n);
    return r->bad ? -1 : 1;
}

/* As mk_utf8_put writes it, back to code points. Bad bytes cannot occur: the text was made here and is sealed; they would give U+FFFD. */
int mk_ixstream_of(mk_ixstream *s, const char *text, size_t n)
{
    const unsigned char *p = (const unsigned char *)text, *e = p + n;
    s->n = 0;
    if ((size_t)s->cap < n + 1) {
        size_t nc = n + n / 4 + 256;
        uint32_t *a = (uint32_t *)malloc(nc * 2 * sizeof *a);
        if (!a) return -1;
        free(s->cp); s->cp = a; s->lc = a + nc; s->cap = (int)nc;
    }
    while (p < e) {
        uint32_t c = *p++;
        if (c >= 0x80) {
            int k = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : -1;
            if (k < 0 || e - p < k) c = 0xFFFD;
            else for (c &= 0x3Fu >> k; k > 0; k--) c = c << 6 | (*p++ & 0x3Fu);
        }
        if (c == '\n') c = MK_TOK_LB; else if (c == '\t') c = MK_TOK_GAP;
        s->cp[s->n] = c; s->lc[s->n] = MK_IS_TOKEN(c) ? c : mk_text_lower(c); s->n++;
    }
    s->cp[s->n] = s->lc[s->n] = MK_TOK_PAGE_END; s->n++;
    return s->n;
}
void mk_ixstream_free(mk_ixstream *s) { free(s->cp); memset(s, 0, sizeof *s); }

static void mark(mk_ixmarks *m, uint32_t h)
{
    if (m->oom) return;
    if (m->n == m->cap) {
        int nc = m->cap ? m->cap * 2 : 2048;
        uint32_t *nh = (uint32_t *)realloc(m->h, (size_t)nc * sizeof *nh);
        if (!nh) { m->oom = 1; return; }
        m->h = nh; m->cap = nc;
    }
    m->h[m->n++] = h;
}
static uint32_t mix(uint32_t a, uint32_t b)
{
    uint64_t v = ((uint64_t)a << 21 | b) * 0x9E3779B97F4A7C15ull;
    v ^= v >> 29; v *= 0xBF58476D1CE4E5B9ull;
    return (uint32_t)(v >> 32);
}
/* What a match may step over (match_at and skip_loose, mk_text.c) leaves no mark, neither in the text nor in the word. */
void mk_ixmarks_text(mk_ixmarks *m, const uint32_t *lc, int n)
{
    uint32_t prev = 0;
    int i;
    for (i = 0; i < n; i++) {
        uint32_t c = lc[i];
        if (c == ' ' || c == '-' || c == '.' || c == MK_TOK_LB || c == MK_TOK_GAP) continue;
        if (c == MK_TOK_PAGE_END) { prev = 0; continue; }
        if (prev) mark(m, mix(prev, c));
        prev = c;
    }
}
void mk_ixmarks_print(mk_ixmarks *m, const unsigned char p[MK_IX_PRINT]) { mark(m, mix(get32(p), get32(p + 4) & 0x1FFFFF)); }

static int cmp_u32(const void *a, const void *b) { uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b; return x < y ? -1 : x > y; }

unsigned char *mk_ixmarks_sig(const mk_ixmarks *m, unsigned *n)
{
    unsigned bytes = 32, k = 0;
    unsigned char *s;
    int i;
    *n = 0;
    if (m->oom) return NULL;
    qsort(m->h, (size_t)m->n, sizeof *m->h, cmp_u32);
    for (i = 0; i < m->n; i++) k += i == 0 || m->h[i] != m->h[i - 1];
    while (bytes < 65536 && bytes * 4 < k) bytes *= 2;                                 /* two to four bits a pair */
    if (!(s = (unsigned char *)calloc(1, bytes))) return NULL;
    for (i = 0; i < m->n; i++) { unsigned b = m->h[i] & (bytes * 8 - 1); s[b >> 3] |= (unsigned char)(1u << (b & 7)); }
    *n = bytes;
    return s;
}
int mk_ix_may_hold(const unsigned char *sig, unsigned n, const mk_ixmarks *m)
{
    int i;
    if (m->oom) return 1;
    if (n == 0) return 0;
    for (i = 0; i < m->n; i++) { unsigned b = m->h[i] & (n * 8 - 1); if (!(sig[b >> 3] & (1u << (b & 7)))) return 0; }
    return 1;
}
void mk_ixmarks_free(mk_ixmarks *m) { free(m->h); memset(m, 0, sizeof *m); }

void mk_ix_print_of(const mk_index *x, const char *d13, unsigned char out[MK_IX_PRINT])
{
    unsigned char h[32];
    if (mk_ixos_hmac(x->k_num, d13, 13, h) < 0) memset(h, 0, sizeof h);
    memcpy(out, h, MK_IX_PRINT);
}

/* ====================================================================== the list of files in memory */

static unsigned hash_of(const char *s) { unsigned h = 2166136261u; for (; *s; s++) h = (h ^ (unsigned char)*s) * 16777619u; return h ^ h >> 15; }

static void unlink_slot(mk_index *x, int id)
{
    int *p = &x->head[hash_of(x->a[id].fold) & (x->nhead - 1)];
    while (*p && *p != id) p = &x->a[*p].next;
    if (*p) *p = x->a[id].next;
}
static void link_slot(mk_index *x, int id)
{
    int *p = &x->head[hash_of(x->a[id].fold) & (x->nhead - 1)];
    x->a[id].next = *p; *p = id;
}
static int find_fold(const mk_index *x, const char *fold)
{
    int id = x->nhead ? x->head[hash_of(fold) & (x->nhead - 1)] : 0;
    while (id && strcmp(x->a[id].fold, fold)) id = x->a[id].next;
    return id;
}

/* Room for place id (id < 0x7FFFFF). */
static int room(mk_index *x, int id)
{
    int i;
    if (id >= x->cap) {
        int nc = x->cap ? x->cap * 2 : 1024;
        slot *na;
        while (nc <= id) nc *= 2;
        if (!(na = (slot *)realloc(x->a, (size_t)nc * sizeof *na))) return -1;
        memset(na + x->cap, 0, (size_t)(nc - x->cap) * sizeof *na);
        x->a = na; x->cap = nc;
    }
    if (x->nhead < (unsigned)x->cap) {
        unsigned nh = 1024;
        int *h;
        while (nh < (unsigned)x->cap) nh *= 2;
        if (!(h = (int *)calloc(nh, sizeof *h))) return -1;
        free(x->head); x->head = h; x->nhead = nh;
        for (i = 1; i < x->n; i++) if (x->a[i].f.id) link_slot(x, i);
    }
    if (id >= x->n) x->n = id + 1;
    return 0;
}

static void clear_slot(mk_index *x, int id)
{
    slot *s = &x->a[id];
    if (s->fold) unlink_slot(x, id);
    free(s->f.path); free(s->f.sig); free(s->fold);
    memset(s, 0, sizeof *s);
}

static int new_id(mk_index *x)
{
    int id;
    if (x->free) { id = x->free; x->free = x->a[id].next; x->a[id].next = 0; return id; }
    id = x->n ? x->n : 1;
    return room(x, id) < 0 ? 0 : id;
}

/* Puts f into place id, in place of what is there. f->path and f->sig change hands. */
static int set_slot(mk_index *x, int id, mk_ix_file *f)
{
    char *fold = mk_ixos_fold(f->path);
    int other;
    if (!fold || room(x, id) < 0) { free(fold); return -1; }
    if ((other = find_fold(x, fold)) != 0 && other != id) clear_slot(x, other);
    clear_slot(x, id);
    x->a[id].f = *f; x->a[id].f.id = id; x->a[id].fold = fold;
    link_slot(x, id);
    return 0;
}

mk_ix_file *mk_ix_slot(mk_index *x, int id) { return id > 0 && id < x->n && x->a[id].f.id ? &x->a[id].f : NULL; }
void mk_ix_lock(mk_index *x, int write) { mk_ixos_lock(x->lock, write); }
void mk_ix_unlock(mk_index *x, int write) { mk_ixos_unlock(x->lock, write); }

int mk_ix_find(mk_index *x, const char *path)
{
    char *f = mk_ixos_fold(path);
    int id;
    if (!f) return 0;
    mk_ix_lock(x, 0); id = find_fold(x, f); mk_ix_unlock(x, 0);
    free(f);
    return id;
}

int mk_ix_copy(mk_index *x, int id, mk_ix_file *out)
{
    mk_ix_file *f;
    mk_ix_lock(x, 0);
    if ((f = mk_ix_slot(x, id)) != NULL) { *out = *f; out->sig = NULL; out->path = _strdup(f->path); }
    mk_ix_unlock(x, 0);
    if (!f || !out->path) { memset(out, 0, sizeof *out); return -1; }
    return 0;
}

int mk_ix_ids(mk_index *x, int **ids)
{
    int i, n = 0;
    mk_ix_lock(x, 0);
    if ((*ids = (int *)malloc((size_t)(x->n + 1) * sizeof **ids)) != NULL) for (i = 1; i < x->n; i++) if (x->a[i].f.id) (*ids)[n++] = i;
    mk_ix_unlock(x, 0);
    return *ids ? n : -1;
}

void mk_ix_each(mk_index *x, int (*fn)(void *, const mk_ix_file *), void *user)
{
    int i;
    mk_ix_lock(x, 0);
    for (i = 1; i < x->n; i++) if (x->a[i].f.id && fn(user, &x->a[i].f)) break;
    mk_ix_unlock(x, 0);
}

void mk_ix_sum(mk_index *x, mk_ix_sums *s)
{
    int i;
    memset(s, 0, sizeof *s);
    mk_ix_lock(x, 0);
    for (i = 1; i < x->n; i++) {
        const mk_ix_file *f = &x->a[i].f;
        if (!f->id) continue;
        s->files++; s->state[f->state]++; s->pages += f->pages; s->scans += f->scans; s->bad += f->bad; s->bad_files += f->bad > 0;
    }
    s->bytes = x->cat_end + x->txt_end; s->dead = x->cat_dead + x->txt_dead;
    mk_ix_unlock(x, 0);
}
void mk_ix_last(mk_index *x, mk_ix_stamp *t) { mk_ix_lock(x, 0); *t = x->last; mk_ix_unlock(x, 0); }
const char *mk_ix_dir(const mk_index *x) { return x->dir; }

/* ====================================================================== folders in memory */

int mk_ix_under(const char *path, const char *folder)
{
    char *p = mk_ixos_fold(path), *f = mk_ixos_fold(folder);
    size_t n = f ? strlen(f) : 0;
    int r = 0;
    while (n && f[n - 1] == '\\') f[--n] = 0;
    if (p && f && n) r = !strncmp(p, f, n) && (p[n] == 0 || p[n] == '\\');
    free(p); free(f);
    return r;
}
static int same_path(const char *a, const char *b) { return mk_ix_under(a, b) && mk_ix_under(b, a); }

static int folder_index(const mk_index *x, const char *path) { int i; for (i = 0; i < x->nfo; i++) if (same_path(x->fo[i].path, path)) return i; return -1; }

static int folder_set(mk_index *x, const char *path, int ocr, int gone)
{
    int i = folder_index(x, path);
    if (i < 0) {
        mk_ix_folder *n = (mk_ix_folder *)realloc(x->fo, (size_t)(x->nfo + 1) * sizeof *n);
        if (!n) return -1;
        x->fo = n;
        if (!(n[x->nfo].path = _strdup(path))) return -1;
        i = x->nfo++;
    }
    x->fo[i].ocr = ocr; x->fo[i].gone = gone;
    return i;
}
static void folder_unset(mk_index *x, const char *path)
{
    int i = folder_index(x, path);
    if (i < 0) return;
    free(x->fo[i].path);
    memmove(x->fo + i, x->fo + i + 1, (size_t)(x->nfo - i - 1) * sizeof *x->fo);
    x->nfo--;
}
int mk_ix_folders(const mk_index *x) { return x->nfo; }
const mk_ix_folder *mk_ix_folder_at(const mk_index *x, int i) { return i >= 0 && i < x->nfo ? &x->fo[i] : NULL; }

/* ====================================================================== records */

static void file_rec(mk_ixbuf *b, const mk_ix_file *f)
{
    mk_ixbuf_u8(b, 'F');
    mk_ixbuf_num(b, (unsigned)f->id); mk_ixbuf_str(b, f->path);
    mk_ixbuf_num(b, f->size); mk_ixbuf_num(b, f->mtime); mk_ixbuf_num(b, f->read_at);
    mk_ixbuf_num(b, f->vol); mk_ixbuf_num(b, f->idx_hi); mk_ixbuf_num(b, f->idx_lo);
    mk_ixbuf_u8(b, (unsigned)f->state); mk_ixbuf_str(b, f->why);
    mk_ixbuf_num(b, (unsigned)f->pages); mk_ixbuf_num(b, (unsigned)f->scans); mk_ixbuf_num(b, (unsigned)f->read); mk_ixbuf_num(b, (unsigned)f->bad);
    mk_ixbuf_num(b, (unsigned)f->rrn); mk_ixbuf_num(b, (unsigned)f->phone); mk_ixbuf_num(b, (unsigned)f->names);
    mk_ixbuf_u8(b, (unsigned)f->ocr); mk_ixbuf_num(b, f->ver);
    mk_ixbuf_num(b, f->at); mk_ixbuf_num(b, f->len);
    mk_ixbuf_num(b, f->nsig); mk_ixbuf_put(b, f->sig, f->nsig);
}

static int count_of(mk_ixrd *r) { unsigned long long v = mk_ixrd_num(r); if (v > 0x7FFFFFFF) r->bad = 1; return (int)v; }

static int file_read(mk_ixrd *r, mk_ix_file *f)
{
    char *why;
    const unsigned char *s;
    memset(f, 0, sizeof *f);
    f->id = count_of(r); f->path = mk_ixrd_str(r);
    f->size = mk_ixrd_num(r); f->mtime = mk_ixrd_num(r); f->read_at = mk_ixrd_num(r);
    f->vol = (unsigned)mk_ixrd_num(r); f->idx_hi = (unsigned)mk_ixrd_num(r); f->idx_lo = (unsigned)mk_ixrd_num(r);
    f->state = (int)mk_ixrd_u8(r);
    if ((why = mk_ixrd_str(r)) != NULL) snprintf(f->why, sizeof f->why, "%s", why);
    free(why);
    f->pages = count_of(r); f->scans = count_of(r); f->read = count_of(r); f->bad = count_of(r);
    f->rrn = count_of(r); f->phone = count_of(r); f->names = count_of(r);
    f->ocr = (int)mk_ixrd_u8(r); f->ver = (unsigned)mk_ixrd_num(r);
    f->at = mk_ixrd_num(r); f->len = (unsigned)mk_ixrd_num(r);
    f->nsig = (unsigned)mk_ixrd_num(r);
    if (f->nsig > 65536 || (f->nsig & (f->nsig - 1))) r->bad = 1;
    s = mk_ixrd_bytes(r, f->nsig);
    if (s && f->nsig) { if ((f->sig = (unsigned char *)malloc(f->nsig)) != NULL) memcpy(f->sig, s, f->nsig); else r->bad = 1; }
    if (r->bad || !f->path || f->id < 1 || f->id > 0x7FFFFF || f->state >= MK_IX_STATES) { free(f->path); free(f->sig); memset(f, 0, sizeof *f); return -1; }
    return 0;
}

static void with_cat(unsigned char w[13], unsigned gen, unsigned long long at) { w[0] = 'C'; put32(w + 1, gen); put32(w + 5, (unsigned)at); put32(w + 9, (unsigned)(at >> 32)); }

/* A sealed record behind `at`. */
static int rec_write(void *key, void *h, unsigned gen, unsigned long long *at, const mk_ixbuf *b)
{
    unsigned char w[13], *o;
    int rc;
    if (b->oom || b->n > MAX_REC || !(o = (unsigned char *)malloc(REC_HEAD + b->n))) return -1;
    with_cat(w, gen, *at);
    put32(o, (unsigned)b->n);
    rc = mk_ixos_random(o + 4, 12) < 0 || mk_ixos_seal(key, o + 4, w, sizeof w, b->p, b->n, o + REC_HEAD, o + 16) < 0 || mk_ixos_write_at(h, *at, o, REC_HEAD + b->n) < 0 ? -1 : 0;
    if (rc == 0) *at += REC_HEAD + b->n;
    free(o);
    return rc;
}

static int disk_full(void) { mk_fail(NULL, MK_E_IO, "INDEX_WRITE", "The index cannot be written. Is the disk full?"); return -1; }
static int rec_add(mk_index *x, const mk_ixbuf *b)
{
    if (!x->write) { mk_fail(NULL, MK_E_INTERNAL, "INTERNAL", "the index is open for reading only"); return -1; }
    return rec_write(x->key, x->cat, x->gen, &x->cat_end, b) < 0 ? disk_full() : 0;
}

/* What a record says, put into the lists. */
static int rec_take(mk_index *x, const unsigned char *p, size_t n)
{
    mk_ixrd r;
    unsigned kind;
    int rc = 0;
    r.p = p; r.e = p + n; r.bad = 0;
    kind = mk_ixrd_u8(&r);
    if (kind == 'F') {
        mk_ix_file f, *old;
        if (file_read(&r, &f) < 0) return -1;
        if ((old = mk_ix_slot(x, f.id)) != NULL) { x->cat_dead += REC_HEAD + 100 + old->nsig; if (old->at != f.at) x->txt_dead += old->len; }
        if (set_slot(x, f.id, &f) < 0) { free(f.path); free(f.sig); return -2; }
    } else if (kind == 'f') {
        int id = count_of(&r);
        mk_ix_file *f = r.bad ? NULL : mk_ix_slot(x, id);
        if (f) { x->cat_dead += 2 * REC_HEAD + 100 + f->nsig; x->txt_dead += f->len; clear_slot(x, id); }
    } else if (kind == 'D' || kind == 'd') {
        char *s = mk_ixrd_str(&r);
        int ocr = kind == 'D' ? (int)mk_ixrd_u8(&r) : 0, gone = kind == 'D' ? (int)mk_ixrd_u8(&r) : 0;
        if (r.bad) rc = -1; else if (kind == 'd') folder_unset(x, s); else if (folder_set(x, s, ocr, gone) < 0) rc = -2;
        free(s);
    } else if (kind == 'B') x->open_end = 1;
    else if (kind == 'E') {
        mk_ix_stamp t;
        char *s;
        memset(&t, 0, sizeof t);
        t.ended = mk_ixrd_num(&r); t.hidden = count_of(&r); t.denied = count_of(&r); s = mk_ixrd_str(&r);
        if (s) snprintf(t.first_denied, sizeof t.first_denied, "%s", s);
        free(s);
        if (r.bad) return -1;
        x->open_end = 0;
        if (t.ended) x->last = t;
    }
    return rc;                                          /* a record of a kind that a later version writes is passed over */
}

/* Reads the catalogue from x->cat_end on. 0; -1 out of memory or unreadable. What follows the last good record of a file that was cut off is not counted. */
static int cat_load(mk_index *x)
{
    unsigned long long size = mk_os_file_size_of(x->cat), at = x->cat_end, base = at;
    size_t cap = 4u << 20, have = 0;
    unsigned char *b = (unsigned char *)malloc(cap), *plain = (unsigned char *)malloc(MAX_REC);
    int rc = 0, i;
    while (b && plain && rc == 0) {
        size_t k = (size_t)(at - base);
        unsigned n;
        unsigned char w[13];
        int got = have - k >= REC_HEAD;
        n = got ? get32(b + k) : 0;
        if (got && (n == 0 || n > MAX_REC)) { if (at < size) x->hurt++; break; }
        if (!got || have - k < REC_HEAD + (size_t)n) {                                        /* more from the disk */
            size_t g = 0;
            mk_oserr e;
            memmove(b, b + k, have - k); have -= k; base = at;
            while (have < cap && mk_os_file_read_at(x->cat, base + have, b + have, cap - have, &g, &e) == 0 && g) have += g;
            if (have < REC_HEAD || (n = get32(b)) == 0 || n > MAX_REC || have < REC_HEAD + (size_t)n) { if (have) x->hurt++; break; }
            k = 0;
        }
        with_cat(w, x->gen, at);
        if (mk_ixos_unseal(x->key, b + k + 4, w, sizeof w, b + k + REC_HEAD, n, plain, b + k + 16) < 0) {
            x->hurt++;
            if (at + REC_HEAD + n >= size) break;                                             /* the last one: it is being written, or was when the power went */
        } else { int t = rec_take(x, plain, n); if (t == -1) x->hurt++; else if (t < 0) rc = -1; }
        at += REC_HEAD + n;
        if (at <= size) x->cat_end = at;
    }
    if (!b || !plain) rc = -1;
    for (x->free = 0, i = x->n - 1; i > 0; i--) if (!x->a[i].f.id) { x->a[i].next = x->free; x->free = i; }
    if (plain) memset(plain, 0, MAX_REC);
    free(b); free(plain);
    return rc;
}

/* ====================================================================== opening and closing */

static char *join(const char *dir, const char *name)
{
    size_t n = strlen(dir), m = strlen(name);
    char *s = (char *)malloc(n + m + 2);
    if (s) { memcpy(s, dir, n); if (n && s[n - 1] != '\\' && s[n - 1] != '/') s[n++] = '\\'; memcpy(s + n, name, m + 1); }
    return s;
}
static char *text_name(const char *dir, unsigned gen) { char t[32]; snprintf(t, sizeof t, "text-%u.dat", gen); return join(dir, t); }
static char *dir_of(const char *dir) { return dir ? _strdup(dir) : join(mk_global_data_dir(), "index"); }

int mk_ix_exists(const char *dir_utf8)
{
    char *d = dir_of(dir_utf8), *k = d ? join(d, "key.dat") : NULL;
    int r = k && mk_os_exists(k, NULL, NULL);
    free(k); free(d);
    return r;
}

void mk_ix_close(mk_index *x)
{
    int i;
    if (!x) return;
    if (x->write && x->txt && x->cat) mk_ix_flush(x);
    mk_os_file_close(x->cat); mk_os_file_close(x->txt); mk_os_file_close(x->held);
    for (i = 1; i < x->n; i++) { free(x->a[i].f.path); free(x->a[i].f.sig); free(x->a[i].fold); }
    for (i = 0; i < x->nfo; i++) free(x->fo[i].path);
    free(x->a); free(x->head); free(x->fo); free(x->dir);
    mk_ixos_key_free(x->key); mk_ixos_lock_free(x->lock);
    memset(x, 0, sizeof *x);
    free(x);
}

/* The two keys that are used come from the one that is kept. */
static int keys(mk_index *x, const unsigned char *master)
{
    if (mk_ixos_hmac(master, "text", 4, x->k_text) < 0 || mk_ixos_hmac(master, "numbers", 7, x->k_num) < 0) return -1;
    return (x->key = mk_ixos_key(x->k_text)) != NULL ? 0 : -1;
}

static mk_status load_key(mk_index *x)
{
    char *p = join(x->dir, "key.dat");
    unsigned char *d = NULL, *m = NULL;
    size_t n = 0, k = 0;
    mk_oserr e;
    mk_status st = MK_OK;
    if (!p) return mk_fail(NULL, MK_E_INTERNAL, "INTERNAL", "out of memory");
    if (mk_os_read_all(p, 65536, &d, &n, &e) < 0) {
        if (e.cls != MK_OSE_NOT_FOUND) st = mk_fail(NULL, MK_E_IO, "CANNOT_READ", "The key of the index cannot be read (%s, Windows error %u).", mk_os_err_name(e.cls), e.win);
        else if (!x->write) st = mk_fail(NULL, MK_E_IO, "INDEX_NONE", "There is no index yet.");
        else {                                                                               /* the first time; what lies there without its key is noise */
            char *old = join(x->dir, "catalog.dat");
            unsigned char fresh[32], *o = NULL;
            size_t no = 0;
            mk_ixbuf b = { NULL, 0, 0, 0 };
            if (old) mk_os_delete(old);
            free(old);
            if (mk_ixos_random(fresh, 32) < 0 || mk_ixos_protect(fresh, 32, &o, &no) < 0) st = mk_fail(NULL, MK_E_IO, "INDEX_KEY", "Windows could not protect the key of the index.");
            else {
                mk_ixbuf_put(&b, k_magic, 8); mk_ixbuf_put(&b, o, no);
                if (b.oom || mk_os_write_file_atomic(p, b.p, b.n, &e) < 0) st = mk_fail(NULL, MK_E_IO, "INDEX_WRITE", "The index cannot be written (%s, Windows error %u).", mk_os_err_name(e.cls), e.win);
                else if (keys(x, fresh) < 0) st = mk_fail(NULL, MK_E_INTERNAL, "INTERNAL", "the encryption of Windows is not available");
            }
            memset(fresh, 0, sizeof fresh);
            free(o); free(b.p);
        }
    } else if (n < 9 || memcmp(d, k_magic, 7) != 0) st = mk_fail(NULL, MK_E_FORMAT, "INDEX_DAMAGED", "The index is damaged. Delete it and build it again.");
    else if (d[7] > (unsigned char)k_magic[7]) st = mk_fail(NULL, MK_E_UNSUPPORTED, "INDEX_NEWER", "The index was made by a later version of Meok.");
    else if (mk_ixos_unprotect(d + 8, n - 8, &m, &k) < 0 || k != 32) st = mk_fail(NULL, MK_E_PERMISSION, "INDEX_FOREIGN", "The index was made on another computer or by another user and cannot be opened here. Delete it and build it again.");
    else if (keys(x, m) < 0) st = mk_fail(NULL, MK_E_INTERNAL, "INTERNAL", "the encryption of Windows is not available");
    if (m) memset(m, 0, k);
    free(m); free(d); free(p);
    return st;
}

static void head_make(unsigned char h[HEAD], unsigned gen) { memcpy(h, k_magic, 8); put32(h + 8, gen); put32(h + 12, 0); }

/* The catalogue and the texts that belong to it. */
static mk_status open_files(mk_index *x)
{
    int tries;
    for (tries = 0; ; tries++) {                                                             /* a reader may come between the two steps of a tidying up: once more, then */
        char *c = join(x->dir, "catalog.dat"), *t = NULL;
        unsigned char h[HEAD];
        size_t got = 0;
        mk_oserr e;
        memset(&e, 0, sizeof e);
        if (c) x->cat = mk_ixos_open(c, x->write, 0, &e);
        free(c);
        if (!x->cat) return e.cls == MK_OSE_NOT_FOUND ? mk_fail(NULL, MK_E_IO, "INDEX_NONE", "There is no index yet.")
                                                      : mk_fail(NULL, MK_E_IO, "CANNOT_READ", "The index cannot be opened (%s, Windows error %u).", mk_os_err_name(e.cls), e.win);
        if (mk_os_file_read_at(x->cat, 0, h, HEAD, &got, &e) < 0 || got != HEAD || memcmp(h, k_magic, 7)) {
            if (x->write && mk_os_file_size_of(x->cat) == 0) {
                head_make(h, 1);
                if (mk_ixos_write_at(x->cat, 0, h, HEAD) < 0) { disk_full(); return MK_E_IO; }
            } else return mk_fail(NULL, MK_E_FORMAT, "INDEX_DAMAGED", "The index is damaged. Delete it and build it again.");
        }
        if (h[7] > (unsigned char)k_magic[7]) return mk_fail(NULL, MK_E_UNSUPPORTED, "INDEX_NEWER", "The index was made by a later version of Meok.");
        x->gen = get32(h + 8); x->cat_end = HEAD;
        if ((t = text_name(x->dir, x->gen)) != NULL) x->txt = mk_ixos_open(t, x->write, 0, &e);
        free(t);
        if (x->txt) break;
        mk_os_file_close(x->cat); x->cat = NULL;
        if (x->write || tries >= 20) return mk_fail(NULL, MK_E_IO, "CANNOT_READ", "The texts of the index cannot be opened (%s, Windows error %u).", mk_os_err_name(e.cls), e.win);
        mk_os_sleep_ms(50);
    }
    x->txt_end = mk_os_file_size_of(x->txt);
    return MK_OK;
}

static void drop_lists(mk_index *x)
{
    int i;
    for (i = 1; i < x->n; i++) { free(x->a[i].f.path); free(x->a[i].f.sig); free(x->a[i].fold); }
    for (i = 0; i < x->nfo; i++) free(x->fo[i].path);
    free(x->a); free(x->head); free(x->fo);
    x->a = NULL; x->head = NULL; x->fo = NULL; x->n = x->cap = x->free = x->nfo = 0; x->nhead = 0;
    x->cat_dead = x->txt_dead = 0; x->hurt = x->open_end = 0;
    memset(&x->last, 0, sizeof x->last);
}

mk_status mk_ix_open(const char *dir_utf8, int write, mk_index **out)
{
    mk_index *x = (mk_index *)calloc(1, sizeof *x);
    mk_status st = MK_OK;
    mk_oserr e;
    *out = NULL;
    if (x) { x->write = write; x->dir = dir_of(dir_utf8); x->lock = mk_ixos_lock_new(); }
    if (!x || !x->dir || !x->lock) { mk_ix_close(x); return mk_fail(NULL, MK_E_INTERNAL, "INTERNAL", "out of memory"); }
    if (write) {
        char *l;
        if (mk_os_make_dirs(x->dir, &e) < 0) st = mk_fail(NULL, MK_E_IO, "INDEX_WRITE", "The folder of the index cannot be made (%s, Windows error %u).", mk_os_err_name(e.cls), e.win);
        else if (!(l = join(x->dir, "lock"))) st = mk_fail(NULL, MK_E_INTERNAL, "INTERNAL", "out of memory");
        else {
            if (!(x->held = mk_ixos_open(l, 1, 1, &e)))
                st = e.cls == MK_OSE_LOCKED ? mk_fail(NULL, MK_E_IO, "INDEX_BUSY", "Another Meok is working on the index.")
                                            : mk_fail(NULL, MK_E_IO, "INDEX_WRITE", "The index cannot be written (%s, Windows error %u).", mk_os_err_name(e.cls), e.win);
            free(l);
        }
    }
    if (st == MK_OK) st = load_key(x);
    if (st == MK_OK) st = open_files(x);
    if (st == MK_OK && cat_load(x) < 0) st = mk_fail(NULL, MK_E_INTERNAL, "INTERNAL", "out of memory");
    if (st != MK_OK) { x->write = 0; mk_ix_close(x); return st; }
    if (write) {                                                                             /* a record that was cut off goes, so that the next one stands behind a good one */
        if (mk_os_file_size_of(x->cat) > x->cat_end) mk_ixos_cut(x->cat, x->cat_end);
        if (x->hurt) x->open_end = 1;
    } else { mk_os_file_close(x->cat); x->cat = NULL; }
    *out = x;
    return MK_OK;
}

/* For a reader: what another program has written since. 1 when something is new, 0, -1. */
int mk_ix_refresh(mk_index *x)
{
    char *c;
    unsigned char h[HEAD];
    size_t got = 0;
    mk_oserr e;
    int rc = 0;
    if (x->write) return 0;
    if (!(c = join(x->dir, "catalog.dat"))) return -1;
    mk_ix_lock(x, 1);
    x->cat = mk_ixos_open(c, 0, 0, &e);
    free(c);
    if (!x->cat || mk_os_file_read_at(x->cat, 0, h, HEAD, &got, &e) < 0 || got != HEAD || memcmp(h, k_magic, 8)) rc = -1;
    else if (get32(h + 8) != x->gen) {
        mk_os_file_close(x->cat); mk_os_file_close(x->txt); x->cat = x->txt = NULL;
        drop_lists(x);
        rc = open_files(x) == MK_OK && cat_load(x) == 0 ? 1 : -1;
    } else if (mk_os_file_size_of(x->cat) > x->cat_end) { x->hurt = 0; rc = cat_load(x) == 0 ? 1 : -1; x->txt_end = mk_os_file_size_of(x->txt); }
    mk_os_file_close(x->cat); x->cat = NULL;
    mk_ix_unlock(x, 1);
    return rc;
}

mk_status mk_ix_erase(const char *dir_utf8)
{
    char *d = dir_of(dir_utf8), *p, *t;
    unsigned char h[HEAD], junk[4096];
    size_t got = 0;
    unsigned gen = 1;
    void *held, *f;
    mk_oserr e;
    int bad = 0, i;
    if (!d) return mk_fail(NULL, MK_E_INTERNAL, "INTERNAL", "out of memory");
    if (!mk_os_exists(d, NULL, NULL)) { free(d); return MK_OK; }
    p = join(d, "lock");
    held = p ? mk_ixos_open(p, 1, 1, &e) : NULL;
    if (!held) { free(p); free(d); return mk_fail(NULL, MK_E_IO, "INDEX_BUSY", "Another Meok is working on the index."); }
    free(p);
    if ((p = join(d, "key.dat")) != NULL && mk_os_exists(p, NULL, NULL)) {                    /* without the key the rest is noise, even if it cannot be deleted */
        memset(junk, 0, sizeof junk);
        if ((f = mk_ixos_open(p, 1, 0, &e)) != NULL) { mk_ixos_write_at(f, 0, junk, sizeof junk); mk_ixos_flush(f); mk_os_file_close(f); }
        bad |= mk_os_delete(p) < 0;
    }
    free(p);
    if ((p = join(d, "catalog.dat")) != NULL) {
        if ((f = mk_ixos_open(p, 0, 0, &e)) != NULL) { if (mk_os_file_read_at(f, 0, h, HEAD, &got, &e) == 0 && got == HEAD) gen = get32(h + 8); mk_os_file_close(f); }
        if (mk_os_exists(p, NULL, NULL)) bad |= mk_os_delete(p) < 0;
    }
    free(p);
    if ((p = join(d, "catalog.new")) != NULL) mk_os_delete(p);
    free(p);
    for (i = -1; i <= 1; i++) if ((t = text_name(d, gen + (unsigned)i)) != NULL) { if (mk_os_exists(t, NULL, NULL)) bad |= mk_os_delete(t) < 0; free(t); }
    mk_os_file_close(held);
    if ((p = join(d, "lock")) != NULL) mk_os_delete(p);
    free(p);
    mk_os_rmdir(d);
    free(d);
    return bad ? mk_fail(NULL, MK_E_IO, "INDEX_WRITE", "A file of the index could not be deleted. What it holds cannot be read any more.") : MK_OK;
}

/* ====================================================================== changing */

int mk_ix_flush(mk_index *x)
{
    int rc;
    mk_ix_lock(x, 1);
    rc = x->write && (mk_ixos_flush(x->txt) < 0 || mk_ixos_flush(x->cat) < 0) ? disk_full() : 0;      /* the texts first: a record must not name a text that a power cut took */
    mk_ix_unlock(x, 1);
    return rc;
}

/* Zeros over a text that is not needed any more. Under the lock. */
static void wipe(mk_index *x, unsigned long long at, unsigned len)
{
    static const unsigned char zero[65536];
    unsigned long long e = at + len;
    if (!len) return;
    x->txt_dead += len;
    if (e == x->txt_end && mk_ixos_write_at(x->txt, at, zero, len > sizeof zero ? sizeof zero : len) == 0 && len <= sizeof zero && mk_ixos_cut(x->txt, at) == 0) { x->txt_end = at; x->txt_dead -= len; return; }
    while (at < e) {
        size_t k = e - at > sizeof zero ? sizeof zero : (size_t)(e - at);
        if (mk_ixos_write_at(x->txt, at, zero, k) < 0) return;
        at += k;
    }
}

int mk_ix_put(mk_index *x, mk_ix_file *f, const unsigned char *text, size_t n)
{
    unsigned char *o = NULL;
    mk_ixbuf b = { NULL, 0, 0, 0 };
    size_t no = 0;
    mk_ix_file *old;
    unsigned long long was_at = 0;
    unsigned was_len = 0;
    int id = f->id, rc = -1;
    f->at = 0; f->len = 0;
    if (text && n) {                                                                         /* packed and sealed outside the lock: length, nonce and tag, then the text */
        uLongf z = compressBound((uLong)n);
        unsigned char *pk = n <= MAX_TEXT ? (unsigned char *)malloc(z + 4) : NULL;
        if (!pk || compress2(pk + 4, &z, text, (uLong)n, 5) != Z_OK || !(o = (unsigned char *)malloc(z + 4 + 28))) { free(pk); mk_fail(NULL, MK_E_INTERNAL, "INTERNAL", "out of memory"); return -1; }
        put32(pk, (unsigned)n);
        if (mk_ixos_random(o, 12) < 0) { free(pk); free(o); mk_fail(NULL, MK_E_INTERNAL, "INTERNAL", "the encryption of Windows is not available"); return -1; }
        no = z + 4;
        mk_ix_lock(x, 1);
        rc = mk_ixos_seal(x->key, o, "T", 1, pk, no, o + 28, o + 12);
        mk_ix_unlock(x, 1);
        memset(pk, 0, z + 4); free(pk);
        no += 28;
        if (rc < 0) { free(o); mk_fail(NULL, MK_E_INTERNAL, "INTERNAL", "the encryption of Windows is not available"); return -1; }
    }
    mk_ix_lock(x, 1);
    if (!id) { char *fo = mk_ixos_fold(f->path); id = fo ? find_fold(x, fo) : 0; free(fo); }
    if (!id) id = new_id(x);
    if ((old = mk_ix_slot(x, id)) != NULL) { was_at = old->at; was_len = old->len; }
    if (!id) { rc = -1; mk_fail(NULL, MK_E_INTERNAL, "INTERNAL", "out of memory"); }
    else if (!x->write || (no && mk_ixos_write_at(x->txt, x->txt_end, o, no) < 0)) rc = disk_full();
    else {
        f->id = id; f->at = no ? x->txt_end : 0; f->len = (unsigned)no;
        file_rec(&b, f);
        rc = rec_add(x, &b);
        if (rc == 0) {
            x->txt_end += no;
            if (old) x->cat_dead += REC_HEAD + 100 + old->nsig;
            if (set_slot(x, id, f) < 0) { rc = -1; mk_fail(NULL, MK_E_INTERNAL, "INTERNAL", "out of memory"); }
            else { f->path = NULL; f->sig = NULL; }
            wipe(x, was_at, was_len);
        }
    }
    mk_ix_unlock(x, 1);
    free(o); free(b.p);
    return rc;
}

static int drop_locked(mk_index *x, int id)
{
    mk_ixbuf b = { NULL, 0, 0, 0 };
    mk_ix_file *f = mk_ix_slot(x, id);
    int rc;
    if (!f) return 0;
    mk_ixbuf_u8(&b, 'f'); mk_ixbuf_num(&b, (unsigned)id);
    if ((rc = rec_add(x, &b)) == 0) {
        x->cat_dead += 2 * REC_HEAD + 100 + f->nsig;
        wipe(x, f->at, f->len);
        clear_slot(x, id); x->a[id].next = x->free; x->free = id;
    }
    free(b.p);
    return rc;
}
int mk_ix_drop(mk_index *x, int id) { int rc; mk_ix_lock(x, 1); rc = drop_locked(x, id); mk_ix_unlock(x, 1); return rc; }

int mk_ix_move(mk_index *x, int id, const char *path)
{
    mk_ixbuf b = { NULL, 0, 0, 0 };
    mk_ix_file *o, f;
    char *fold = mk_ixos_fold(path);
    int rc = -1, was;
    mk_ix_lock(x, 1);
    if (fold && (was = find_fold(x, fold)) != 0 && was != id) drop_locked(x, was);           /* the file that had this name before */
    free(fold);
    if ((o = mk_ix_slot(x, id)) != NULL) {
        f = *o; f.sig = NULL; f.path = _strdup(path);
        if (f.nsig && (f.sig = (unsigned char *)malloc(f.nsig)) != NULL) memcpy(f.sig, o->sig, f.nsig);
        if (f.path && (f.sig || !f.nsig)) { file_rec(&b, &f); rc = rec_add(x, &b); }
        if (rc == 0) { x->cat_dead += REC_HEAD + 100 + f.nsig; rc = set_slot(x, id, &f); }
        if (rc < 0) { free(f.path); free(f.sig); }
    }
    mk_ix_unlock(x, 1);
    free(b.p);
    return rc;
}

int mk_ix_begin_put(mk_index *x) { mk_ixbuf b = { NULL, 0, 0, 0 }; int rc; mk_ixbuf_u8(&b, 'B'); mk_ix_lock(x, 1); rc = rec_add(x, &b); x->open_end = 1; mk_ix_unlock(x, 1); free(b.p); return rc; }
int mk_ix_open_end(const mk_index *x) { return x->open_end; }

int mk_ix_stamp_put(mk_index *x, const mk_ix_stamp *t)
{
    mk_ixbuf b = { NULL, 0, 0, 0 };
    int rc;
    mk_ixbuf_u8(&b, 'E'); mk_ixbuf_num(&b, t ? t->ended : 0); mk_ixbuf_num(&b, t ? (unsigned)t->hidden : 0); mk_ixbuf_num(&b, t ? (unsigned)t->denied : 0); mk_ixbuf_str(&b, t ? t->first_denied : "");
    mk_ix_lock(x, 1);
    if ((rc = rec_add(x, &b)) == 0) { if (t) x->last = *t; x->open_end = 0; }
    mk_ix_unlock(x, 1);
    free(b.p);
    return rc;
}

static int folder_rec(mk_index *x, int kind, const char *path, int ocr, int gone)
{
    mk_ixbuf b = { NULL, 0, 0, 0 };
    int rc;
    mk_ixbuf_u8(&b, (unsigned)kind); mk_ixbuf_str(&b, path);
    if (kind == 'D') { mk_ixbuf_u8(&b, (unsigned)ocr); mk_ixbuf_u8(&b, (unsigned)gone); }
    rc = rec_add(x, &b);
    free(b.p);
    return rc;
}

int mk_ix_folder_add(mk_index *x, const char *path_utf8, int ocr)
{
    char full[4096];
    int i, rc = 1, is_dir = 0;
    size_t n;
    if (mk_os_full_path(path_utf8, full, sizeof full) < 0) { mk_fail(NULL, MK_E_ARG, "FILE_NOT_FOUND", "The folder was not found: %s", path_utf8); return -1; }
    if (!mk_os_exists(full, &is_dir, NULL) || !is_dir) { mk_fail(NULL, MK_E_ARG, "FILE_NOT_FOUND", "The folder was not found: %s", full); return -1; }
    for (n = strlen(full); n > 3 && full[n - 1] == '\\'; ) full[--n] = 0;
    mk_ix_lock(x, 1);
    if ((i = folder_index(x, full)) >= 0) rc = 0;
    else for (i = 0; i < x->nfo; i++) if (mk_ix_under(full, x->fo[i].path)) { rc = 2; break; }
    if (rc != 2) {
        if (rc == 1 || x->fo[i].ocr != ocr) { if (folder_rec(x, 'D', full, ocr, 0) < 0 || folder_set(x, full, ocr, 0) < 0) rc = -1; }
        for (i = x->nfo - 1; i >= 0 && rc >= 0; i--)
            if (!same_path(x->fo[i].path, full) && mk_ix_under(x->fo[i].path, full)) {
                if (folder_rec(x, 'd', x->fo[i].path, 0, 0) < 0) { rc = -1; break; }
                free(x->fo[i].path);
                memmove(x->fo + i, x->fo + i + 1, (size_t)(x->nfo - i - 1) * sizeof *x->fo);
                x->nfo--;
            }
    }
    mk_ix_unlock(x, 1);
    return rc;
}

int mk_ix_folder_remove(mk_index *x, const char *path_utf8)
{
    char full[4096];
    int i, n = 0, rc = 0;
    if (mk_os_full_path(path_utf8, full, sizeof full) < 0) snprintf(full, sizeof full, "%s", path_utf8);
    mk_ix_lock(x, 1);
    if (folder_index(x, full) < 0) { mk_ix_unlock(x, 1); return -1; }
    if ((rc = folder_rec(x, 'd', full, 0, 0)) == 0) folder_unset(x, full);
    for (i = 1; i < x->n && rc == 0; i++) if (x->a[i].f.id && mk_ix_under(x->a[i].f.path, full)) { rc = drop_locked(x, i); n++; }
    mk_ix_unlock(x, 1);
    return rc < 0 ? -2 : n;
}

int mk_ix_folder_gone(mk_index *x, int i, int gone)
{
    int rc = 0;
    mk_ix_lock(x, 1);
    if (i >= 0 && i < x->nfo && x->fo[i].gone != gone) { rc = folder_rec(x, 'D', x->fo[i].path, x->fo[i].ocr, gone); x->fo[i].gone = gone; }
    mk_ix_unlock(x, 1);
    return rc;
}

/* Both files anew, without what nothing needs, when that is more than half of them and worth the while. A stop in the middle leaves the old ones. */
int mk_ix_tidy(mk_index *x)
{
    char *cn = join(x->dir, "catalog.new"), *c = join(x->dir, "catalog.dat"), *tn = NULL, *to = NULL;
    void *nc = NULL, *nt = NULL;
    unsigned gen = x->gen + 1;
    unsigned long long cat_end = HEAD, txt_end = 0;
    unsigned long long *moved = NULL;
    unsigned char h[HEAD], *b = NULL;
    size_t cap = 0;
    mk_ixbuf r = { NULL, 0, 0, 0 };
    mk_oserr e;
    int i, rc = -1;
    mk_ix_lock(x, 1);
    if (!((x->txt_dead > (16u << 20) && x->txt_dead * 2 > x->txt_end) || (x->cat_dead > (4u << 20) && x->cat_dead * 2 > x->cat_end))) { rc = 0; goto out; }
    tn = text_name(x->dir, gen); to = text_name(x->dir, x->gen);
    if (!cn || !c || !tn || !to || !(moved = (unsigned long long *)calloc((size_t)x->n + 1, sizeof *moved))) goto out;
    mk_os_delete(cn); mk_os_delete(tn);
    nc = mk_ixos_open(cn, 1, 0, &e); nt = mk_ixos_open(tn, 1, 0, &e);
    if (!nc || !nt) goto out;
    head_make(h, gen);
    if (mk_ixos_write_at(nc, 0, h, HEAD) < 0) goto out;
    for (i = 0; i < x->nfo; i++) {
        r.n = 0;
        mk_ixbuf_u8(&r, 'D'); mk_ixbuf_str(&r, x->fo[i].path); mk_ixbuf_u8(&r, (unsigned)x->fo[i].ocr); mk_ixbuf_u8(&r, (unsigned)x->fo[i].gone);
        if (rec_write(x->key, nc, gen, &cat_end, &r) < 0) goto out;
    }
    for (i = 1; i < x->n; i++) {
        mk_ix_file f = x->a[i].f;
        size_t got = 0, have = 0;
        if (!f.id) continue;
        if (f.len > cap) { unsigned char *nb = (unsigned char *)realloc(b, f.len); if (!nb) goto out; b = nb; cap = f.len; }
        while (have < f.len && mk_os_file_read_at(x->txt, f.at + have, b + have, f.len - have, &got, &e) == 0 && got) have += got;
        if (have != f.len) { f.len = 0; f.mtime = 0; }                                        /* it cannot be read back: the next update reads the file again */
        if (f.len && mk_ixos_write_at(nt, txt_end, b, f.len) < 0) goto out;
        moved[i] = have == x->a[i].f.len ? txt_end : ~0ull; f.at = txt_end; txt_end += f.len;
        r.n = 0; file_rec(&r, &f);
        if (rec_write(x->key, nc, gen, &cat_end, &r) < 0) goto out;
    }
    r.n = 0;
    mk_ixbuf_u8(&r, 'E'); mk_ixbuf_num(&r, x->last.ended); mk_ixbuf_num(&r, (unsigned)x->last.hidden); mk_ixbuf_num(&r, (unsigned)x->last.denied); mk_ixbuf_str(&r, x->last.first_denied);
    if (rec_write(x->key, nc, gen, &cat_end, &r) < 0 || mk_ixos_flush(nt) < 0 || mk_ixos_flush(nc) < 0) goto out;
    mk_os_file_close(nc); nc = NULL;
    mk_os_file_close(x->cat); x->cat = NULL;
    if (mk_os_rename(cn, c) < 0) { x->cat = mk_ixos_open(c, 1, 0, &e); if (!x->cat) x->write = 0; goto out; }
    x->cat = mk_ixos_open(c, 1, 0, &e);
    if (!x->cat) { x->write = 0; goto out; }
    mk_os_file_close(x->txt); x->txt = nt; nt = NULL;
    for (i = 1; i < x->n; i++) if (x->a[i].f.id) { x->a[i].f.at = moved[i]; if (moved[i] == ~0ull) { x->a[i].f.at = 0; x->a[i].f.len = 0; x->a[i].f.mtime = 0; } }
    x->gen = gen; x->cat_end = cat_end; x->txt_end = txt_end; x->cat_dead = x->txt_dead = 0;
    mk_os_delete(to);
    rc = 0;
out:
    if (nc) { mk_os_file_close(nc); mk_os_delete(cn); }
    if (nt) { mk_os_file_close(nt); mk_os_delete(tn); }
    mk_ix_unlock(x, 1);
    free(cn); free(c); free(tn); free(to); free(moved); free(b); free(r.p);
    return rc;
}

/* ====================================================================== reading a text back */

void *mk_ix_key(const mk_index *x) { return mk_ixos_key(x->k_text); }

unsigned char *mk_ix_text(mk_index *x, int id, void *key, size_t *len)
{
    unsigned char *b = NULL, *pk = NULL, *t = NULL;
    unsigned n = 0;
    size_t have = 0, got = 0;
    mk_oserr e;
    mk_ix_file *f;
    *len = 0;
    mk_ix_lock(x, 0);                                                                         /* the place must not be given away while it is read */
    if ((f = mk_ix_slot(x, id)) != NULL && f->len > 32 && (b = (unsigned char *)malloc(f->len)) != NULL) {
        n = f->len;
        while (have < n && mk_os_file_read_at(x->txt, f->at + have, b + have, n - have, &got, &e) == 0 && got) have += got;
    }
    mk_ix_unlock(x, 0);
    if (b && have == n && (pk = (unsigned char *)malloc(n - 28)) != NULL && mk_ixos_unseal(key, b, "T", 1, b + 28, n - 28, pk, b + 12) == 0) {
        uLongf z = get32(pk);
        if (z <= MAX_TEXT && (t = (unsigned char *)malloc((size_t)z + 1)) != NULL) {
            if (uncompress(t, &z, pk + 4, n - 32) != Z_OK || z != get32(pk)) { free(t); t = NULL; }
            else { t[z] = 0; *len = z; }
        }
    }
    free(b); free(pk);
    return t;
}
