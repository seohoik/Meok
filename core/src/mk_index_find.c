/* mk_index_find.c: the search over the store of the folder search (mk_index.h). Each file whose marks may hold the words is unpacked and searched with mk_text_search, the function behind Ctrl+F, so
 * that the two find the same. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_index.h"
#include "mk_priv.h"
#include "mk_text.h"

typedef struct {
    char *s;                                            /* as typed, without the quotation marks */
    int flags;                                          /* MK_FIND_LOOSE for a number */
    mk_ixmarks marks;
    char d13[14]; unsigned char print[MK_IX_PRINT]; mk_ixmarks pmark;      /* a whole resident registration number: its fingerprint; d13[0] = 0 otherwise */
} term;

typedef struct {
    mk_index *x;
    term t[MK_IX_TERMS]; int nt;
    int *ids, n;
    volatile long next, stop;
    const volatile long *abort;
    int (*fn)(void *, mk_ix_hit *); void *user;
    void *one;                                          /* the lock of fn and of the sums */
    mk_ix_found sum;
} job;

/* ---------------------------------------------------------------- the query */

static uint32_t next_cp(const char **p) { return mk_utf8_next(p); }
static int is_space(uint32_t c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == 0x3000 || c == 0xA0; }
static int is_quote(uint32_t c) { return c == '"' || c == 0x201C || c == 0x201D || c == 0xFF02; }

static int term_put(job *j, const char *a, const char *b)
{
    term *t = &j->t[j->nt];
    mk_norm m;
    int i, nd = 0, other = 0, any = 0;
    if (!(t->s = (char *)malloc((size_t)(b - a) + 1))) return -1;
    memcpy(t->s, a, (size_t)(b - a)); t->s[b - a] = 0;
    mk_norm_init(&m);
    if (mk_norm_utf8(&m, t->s) < 0) { mk_norm_free(&m); free(t->s); t->s = NULL; return -1; }
    for (i = 0; i < m.n; i++) {
        uint32_t c = m.lc[i];
        if (c != ' ') any = 1;
        if (c >= '0' && c <= '9') { if (nd < 13) t->d13[nd] = (char)c; nd++; } else if (c != ' ' && c != '-' && c != '.') other = 1;
    }
    t->d13[13] = 0;
    if (!any) { mk_norm_free(&m); free(t->s); memset(t, 0, sizeof *t); return 0; }
    mk_ixmarks_text(&t->marks, m.lc, m.n);
    mk_norm_free(&m);
    if (!other && nd >= 7) t->flags = MK_FIND_LOOSE;
    if (!other && nd == 13) { mk_ix_print_of(j->x, t->d13, t->print); mk_ixmarks_print(&t->pmark, t->print); } else t->d13[0] = 0;
    j->nt++;
    return t->marks.oom || t->pmark.oom ? -1 : 0;
}

/* A number that is typed with spaces in it is one word: the end of the longest run of groups from a on that is a resident registration number (6 + 7 digits) or a telephone number (0..., 9 to 11 digits). NULL: none. */
static const char *spaced_number(const char *a)
{
    const char *p = a, *end = NULL;
    int n = 0, first = 0, groups = 0;
    while (n <= 13) {
        int g = 0;
        while (*p == '-' || *p == '.') p++;
        while (*p >= '0' && *p <= '9') { p++; g++; if (*p == '-' || *p == '.') { while (*p == '-' || *p == '.') p++; } }
        if (*p && *p != ' ') break;                                                  /* not only digits */
        if (g) { if (!groups++) first = g; n += g; }
        if (groups > 1 && ((n == 13 && first == 6) || (a[0] == '0' && n >= 9 && n <= 11))) end = p;
        if (!*p) break;
        while (*p == ' ') p++;
    }
    return end;
}

static mk_status parse(job *j, const char *q)
{
    const char *p = q;
    while (*p) {
        const char *a = p, *b;
        uint32_t c = next_cp(&p);
        if (is_space(c)) continue;
        if (is_quote(c)) {
            a = p;
            for (;;) { b = p; if (!*p) break; if (is_quote(next_cp(&p))) break; }
        } else if ((b = spaced_number(a)) != NULL) p = b;
        else for (;;) { b = p; if (!*p) break; c = next_cp(&p); if (is_space(c) || is_quote(c)) { p = b; break; } }
        if (b == a) continue;
        if (j->nt == MK_IX_TERMS || b - a > 1000) return mk_fail(NULL, MK_E_ARG, "QUERY_LONG", "The search has too many words.");
        if (term_put(j, a, b) < 0) return mk_fail(NULL, MK_E_INTERNAL, "INTERNAL", "out of memory");
    }
    return j->nt ? MK_OK : mk_fail(NULL, MK_E_ARG, "QUERY_EMPTY", "Type what to look for.");
}

/* ---------------------------------------------------------------- one file */

typedef struct { int page; unsigned terms; int hits, over, aside, text; } pg;      /* a page: which words are on it, and how often: in its text (of several readings the one that has most), over it, in its comments and field values (those that are not shown); text: not only there */

typedef struct { void *key; mk_ixstream s; mk_span *sp; int nsp; pg *p; int np, cap; } own;

/* The words in the file's name. */
static unsigned in_name(const job *j, const char *path)
{
    const char *n = strrchr(path, '\\');
    mk_norm m;
    mk_textpage t;
    mk_span sp;
    unsigned r = 0;
    int i;
    mk_norm_init(&m);
    memset(&t, 0, sizeof t);
    if (mk_norm_utf8(&m, n ? n + 1 : path) == 0) { t.norm = m.cp; t.norm_lc = m.lc; t.n_norm = m.n; for (i = 0; i < j->nt; i++) if (mk_text_search(&t, j->t[i].s, j->t[i].flags, &sp, 1) > 0) r |= 1u << i; }
    mk_norm_free(&m);
    return r;
}

static pg *page_of(own *o, int page)
{
    int i;
    for (i = o->np - 1; i >= 0 && i > o->np - 4; i--) if (o->p[i].page == page) return &o->p[i];
    for (i = 0; i < o->np; i++) if (o->p[i].page == page) return &o->p[i];
    if (o->np == o->cap) {
        int nc = o->cap ? o->cap * 2 : 64;
        pg *n = (pg *)realloc(o->p, (size_t)nc * sizeof *n);
        if (!n) return NULL;
        o->p = n; o->cap = nc;
    }
    memset(&o->p[o->np], 0, sizeof *o->p);
    o->p[o->np].page = page;
    return &o->p[o->np++];
}

static int stream_page(own *o, const mk_ixpiece *p, mk_textpage *t)
{
    if (mk_ixstream_of(&o->s, p->text, p->n) < 0) return -1;
    if (o->nsp < o->s.n + 1) { free(o->sp); o->nsp = 0; if (!(o->sp = (mk_span *)malloc((size_t)(o->s.n + 1000) * sizeof *o->sp))) return -1; o->nsp = o->s.n + 1000; }
    memset(t, 0, sizeof *t);
    t->norm = o->s.cp; t->norm_lc = o->s.lc; t->n_norm = o->s.n;
    return 0;
}

static int has_print(const mk_ixpiece *p, const term *t)
{
    int i, n = 0;
    if (t->d13[0]) for (i = 0; i < p->n_num; i++) n += !memcmp(p->num + (size_t)i * MK_IX_PRINT, t->print, MK_IX_PRINT);
    return n;
}

/* Where term t stands in the piece: the spans, and their number. A resident registration number stands there without the part that the mask hides. */
static int spans_of(own *o, const mk_textpage *t, const mk_ixpiece *p, const term *q)
{
    int loose = p->flags & MK_IXP_LOOSE ? MK_FIND_LOOSE : 0, n = 0;
    if (has_print(p, q)) {
        char m[16];
        memcpy(m, q->d13, 7); memcpy(m + 7, "******", 7);
        n = mk_text_search(t, m, MK_FIND_LOOSE, o->sp, o->nsp);
    }
    return n > 0 ? n : mk_text_search(t, q->s, q->flags | loose, o->sp, o->nsp);
}

static size_t put_cp(char *o, uint32_t c, int line) { if (MK_IS_TOKEN(c)) { if (c == MK_TOK_PAGE_END) return 0; if (line) { *o = ' '; return 1; } } return (size_t)mk_utf8_put(o, c); }

/* The hit that is shown, as it is written there, and the line around it. */
static void tell_where(const mk_textpage *t, const term *q, mk_span s, int masked, mk_ix_hit *h)
{
    int i, a = s.begin - 40, b = s.end + 80, d = 0;
    char *f, *l;
    size_t n = 0;
    if (a < 0) a = 0;
    if (b > t->n_norm) b = t->n_norm;
    if (s.end - s.begin > 400) b = s.end = s.begin + 400;
    f = (char *)malloc((size_t)(s.end - s.begin) * 4 + 5); l = (char *)malloc((size_t)(b - a) * 4 + 5);
    if (!f || !l) { free(f); free(l); return; }
    for (i = s.begin; i < s.end; i++) {
        uint32_t c = t->norm[i];
        if (c == MK_TOK_LB) continue;                                                /* Ctrl+F steps over it by itself, and a space would have to stand there */
        if (masked && ((c >= '0' && c <= '9') || c == '*') && d < 13) c = (unsigned char)q->d13[d++];
        n += put_cp(f + n, c, 1);
    }
    f[n] = 0;
    for (n = 0, i = a; i < b; i++) { if (i == s.begin) h->from = (int)n; n += put_cp(l + n, t->norm[i], 1); if (i == s.end - 1) h->to = (int)n; }
    l[n] = 0;
    h->found = f; h->around = l;
}

typedef struct { mk_span s; int term; } mark;
static int by_place(const void *a, const void *b) { const mark *x = (const mark *)a, *y = (const mark *)b; return x->s.begin != y->s.begin ? (x->s.begin < y->s.begin ? -1 : 1) : x->term - y->term; }

/* Several words: the place on the page where they stand closest together. Words that follow each other as they were typed are taken as one. Returns the term that the span belongs to (the first one), or -1. */
static int closest(const job *j, own *o, const mk_textpage *t, const mk_ixpiece *p, unsigned want, mk_span *out)
{
    mark *m = NULL;
    int cap = 0, n = 0, i, k, l = 0, r, have = 0, need = 0, at = -1, to = 0, len = 0, in[MK_IX_TERMS] = {0};
    for (i = 0; i < j->nt; i++) {
        if (!(want & 1u << i) || (k = spans_of(o, t, p, &j->t[i])) <= 0) continue;
        if (k > o->nsp) k = o->nsp;
        if (n + k > cap) { mark *q = (mark *)realloc(m, (size_t)(cap = n + k + 64) * sizeof *q); if (!q) { free(m); return -1; } m = q; }
        need++;
        for (r = 0; r < k; r++) { m[n].s = o->sp[r]; m[n++].term = i; }
    }
    if (n) qsort(m, (size_t)n, sizeof *m, by_place);
    for (r = 0; r < n; r++) {
        if (in[m[r].term]++ == 0) have++;
        while (have == need) {
            int w = m[r].s.end - m[l].s.begin;
            if (at < 0 || w < len) { at = l; to = r; len = w; }
            if (--in[m[l++].term] == 0) have--;
        }
    }
    if (at < 0) { free(m); return -1; }
    *out = m[at].s;
    for (i = at + 1; i <= to && m[i].term == m[i - 1].term + 1 && m[i].s.begin >= m[i - 1].s.end && m[i].s.begin <= m[i - 1].s.end + 1; i++) { }
    if (to > at && i > to && need == j->nt) out->end = m[to].s.end;
    i = m[at].term;
    free(m);
    return i;
}

static int by_page(const void *a, const void *b) { return ((const pg *)a)->page - ((const pg *)b)->page; }
static int bits(unsigned v) { int n = 0; for (; v; v &= v - 1) n++; return n; }

/* 1 a hit, 0 none, -1 the text cannot be read back, -2 out of memory */
static int look(job *j, own *o, int id, mk_ix_hit *h)
{
    const unsigned all = j->nt >= 32 ? ~0u : (1u << j->nt) - 1;
    unsigned may = 0, name, got = 0, best = 0;
    unsigned char *text = NULL;
    size_t n = 0;
    mk_ixrd r;
    mk_ixpiece p;
    mk_textpage t;
    mk_ix_file *f;
    int i, rc, has_text = 0, page = -1, most = -1, over = 0, aside = 0;
    memset(h, 0, sizeof *h);
    mk_ix_lock(j->x, 0);
    if ((f = mk_ix_slot(j->x, id)) != NULL) {
        has_text = f->len > 0;
        for (i = 0; i < j->nt; i++) if (f->nsig && (mk_ix_may_hold(f->sig, f->nsig, &j->t[i].marks) || (j->t[i].d13[0] && mk_ix_may_hold(f->sig, f->nsig, &j->t[i].pmark)))) may |= 1u << i;
    }
    mk_ix_unlock(j->x, 0);
    if (!f || mk_ix_copy(j->x, id, &h->f) < 0) return 0;
    name = in_name(j, h->f.path);
    if ((may | name) != all) goto none;
    o->np = 0;
    if (may && has_text) {
        if (!(text = mk_ix_text(j->x, id, o->key, &n))) { if (name == all) goto yes; free(h->f.path); return -1; }
        r.p = text; r.e = text + n; r.bad = 0;
        while ((rc = mk_ixpiece_get(&r, &p)) == 1) {
            pg *g = NULL;
            unsigned ts = 0;
            int hits = 0;
            if (*j->abort) break;
            if (stream_page(o, &p, &t) < 0) goto oom;
            for (i = 0; i < j->nt; i++) {
                int k;
                if (!(may & 1u << i)) continue;
                k = spans_of(o, &t, &p, &j->t[i]);
                if (k == 0) k = has_print(&p, &j->t[i]);                               /* the fingerprint stands for it, wherever the text has it */
                if (k > 0) { ts |= 1u << i; hits += k; }
            }
            if (!ts) continue;
            if (!(g = page_of(o, p.page))) goto oom;
            g->terms |= ts; got |= ts; g->text |= !(p.flags & MK_IXP_ASIDE);
            if (p.flags & MK_IXP_ASIDE) g->aside += hits;
            else if (p.flags & MK_IXP_OVER) g->over += hits;
            else if (hits > g->hits) g->hits = hits;
        }
        if (rc < 0) { free(text); if (name == all) { text = NULL; goto yes; } free(h->f.path); return -1; }
    }
    if ((got | name) != all) goto none;
yes:
    qsort(o->p, (size_t)o->np, sizeof *o->p, by_page);
    for (i = 0; i < o->np; i++) {
        h->hits += o->p[i].hits; over += o->p[i].over; aside += o->p[i].aside;
        if (o->p[i].page > 0) h->n_pages++;
        rc = bits(o->p[i].terms) * 4 + 2 * o->p[i].text + (o->p[i].page > 0);          /* most of the words; then the text of a page, where Ctrl+F finds them too, before a comment, and that before a bookmark */
        if (rc > most) { most = rc; page = o->p[i].page; best = o->p[i].terms; }
    }
    h->hits += over > aside ? over : aside;                                          /* what a field or a text box shows is its value once more */
    if (h->n_pages && (h->pages = (int *)malloc(sizeof(int) * (size_t)(h->n_pages < MK_IX_PAGES ? h->n_pages : MK_IX_PAGES))) != NULL) {
        int k = 0;
        for (i = 0; i < o->np && k < MK_IX_PAGES; i++) if (o->p[i].page > 0) h->pages[k++] = o->p[i].text ? o->p[i].page : -o->p[i].page;
    } else if (h->n_pages) goto oom;
    h->page = page > 0 ? page : 0;
    if (page >= 0 && text) {                                                          /* once more to the page that is shown */
        r.p = text; r.e = text + n; r.bad = 0;
        while (!h->found && mk_ixpiece_get(&r, &p) == 1) {
            if (p.page != page || ((p.flags & MK_IXP_ASIDE) && (most & 2))) continue;
            if (stream_page(o, &p, &t) < 0) goto oom;
            {
                mk_span s;
                i = closest(j, o, &t, &p, best, &s);
                if (i >= 0) { tell_where(&t, &j->t[i], s, has_print(&p, &j->t[i]) > 0, h); h->aside = (p.flags & MK_IXP_ASIDE) != 0; }
            }
        }
    }
    free(text);
    return 1;
none:
    free(text); free(h->f.path); memset(h, 0, sizeof *h);
    return 0;
oom:
    free(text); mk_ix_hit_free(h);
    return -2;
}

static void run(void *user, int ti)
{
    job *j = (job *)user;
    own o;
    (void)ti;
    memset(&o, 0, sizeof o);
    o.key = mk_ix_key(j->x);
    for (;;) {
        mk_ix_hit h;
        long i = __atomic_fetch_add(&j->next, 1, __ATOMIC_RELAXED);
        int rc;
        if (i >= j->n || j->stop || *j->abort) break;
        rc = o.key ? look(j, &o, j->ids[i], &h) : -2;
        mk_ixos_lock(j->one, 1);
        j->sum.looked++;
        if (rc == 1) { j->sum.hits++; if (!j->stop && !*j->abort && j->fn && j->fn(j->user, &h)) j->stop = 1; mk_ix_hit_free(&h); }
        else if (rc == -1) j->sum.unread++;
        else if (rc == -2) j->stop = 2;
        mk_ixos_unlock(j->one, 1);
    }
    mk_ixos_key_free(o.key); mk_ixstream_free(&o.s); free(o.sp); free(o.p);
}

void mk_ix_hit_free(mk_ix_hit *h) { free(h->f.path); free(h->pages); free(h->found); free(h->around); memset(h, 0, sizeof *h); }
void mk_ix_hit_take(mk_ix_hit *to, mk_ix_hit *from) { *to = *from; memset(from, 0, sizeof *from); }

typedef struct { int id; unsigned long long t; } age;
static int newest(const void *a, const void *b) { const age *x = (const age *)a, *y = (const age *)b; return x->t > y->t ? -1 : x->t < y->t ? 1 : x->id - y->id; }

mk_status mk_ix_search(mk_index *x, const char *query, int (*fn)(void *, mk_ix_hit *), void *user, const volatile long *abort, mk_ix_found *sum)
{
    static const volatile long never = 0;
    job j;
    mk_status st;
    age *ages = NULL;
    int i, n;
    double t0 = mk_os_now_ms();
    memset(&j, 0, sizeof j);
    if (sum) memset(sum, 0, sizeof *sum);
    j.x = x; j.fn = fn; j.user = user; j.abort = abort ? abort : &never;
    st = parse(&j, query ? query : "");
    if (st == MK_OK) {
        mk_ix_refresh(x);
        j.n = mk_ix_ids(x, &j.ids);
        j.one = mk_ixos_lock_new();
        if (j.n < 0 || !j.one || !(ages = (age *)malloc((size_t)(j.n + 1) * sizeof *ages))) st = mk_fail(NULL, MK_E_INTERNAL, "INTERNAL", "out of memory");
        else {
            mk_ix_lock(x, 0);
            for (i = 0; i < j.n; i++) { const mk_ix_file *f = mk_ix_slot(x, j.ids[i]); ages[i].id = j.ids[i]; ages[i].t = f ? f->mtime : 0; }
            mk_ix_unlock(x, 0);
            qsort(ages, (size_t)j.n, sizeof *ages, newest);                             /* the newest first: they come first on the screen as well */
            for (i = 0; i < j.n; i++) j.ids[i] = ages[i].id;
            j.sum.files = j.n;
            n = mk_ixos_cpus(); n = n > 8 ? 8 : n < 1 ? 1 : n; if (n > j.n / 16 + 1) n = j.n / 16 + 1;
            if (n < 2 || mk_ixos_threads(n, run, &j) == n) run(&j, 0);
            if (j.stop == 2) st = mk_fail(NULL, MK_E_INTERNAL, "INTERNAL", "out of memory");
            else if (*j.abort) st = mk_fail(NULL, MK_E_CANCELLED, "CANCELLED", "stopped");
        }
    }
    j.sum.ms = mk_os_now_ms() - t0;
    if (sum) *sum = j.sum;
    for (i = 0; i < MK_IX_TERMS; i++) { free(j.t[i].s); mk_ixmarks_free(&j.t[i].marks); mk_ixmarks_free(&j.t[i].pmark); }
    free(j.ids); free(ages); mk_ixos_lock_free(j.one);
    return st;
}
