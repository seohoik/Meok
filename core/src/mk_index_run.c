/* mk_index_run.c: the update of the folder search (mk_index.h). It walks the folders, sees what is new, changed, moved or gone, and has the rest read by worker processes (mk_index_read.c).
 *
 * What the walk could not look into is not taken as empty: files below a folder that did not open, or on a drive that is not there, stay in the index as they were. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_index.h"
#include "mk_priv.h"

#define MAX_JOBS   8
#define MAX_FILE   ((size_t)64 << 20)                   /* the text of one file; what is more is left out and its pages count as not read */
#define KILLS      3                                    /* pages of one file that may take a worker down before the rest of the file is given up */
#define FLUSH_MS   5000.0

typedef struct { char *path; unsigned long long size, mtime; int id, away; mk_filestamp st; } todo;       /* id: known already; 0: new */

typedef struct {
    mk_index *x;
    const mk_ix_update_opts *o;
    const volatile long *abort;
    mk_ix_progress pr;
    void *pl;                                           /* the lock of pr, of tell and of what stands below */
    double last_tell, last_flush;
    /* the walk */
    todo *t; int nt, capt;
    char **denied; int nden, capden;
    char *hid; mk_ix_stamp stamp;
    int *known, nknown;
    int folder_ocr, oom;
    /* the reading */
    int pictures, jobs, full;                           /* full: the workers that the computer could have; fewer files than that: each reads several pages at a time */
    volatile long next, left;
    volatile int bad;                                   /* the store cannot be written, or no memory */
    struct { mk_ixos_child *volatile c; void *l; double until; int killed; } w[MAX_JOBS];
} upd;

static int stopped(const upd *u) { return *u->abort || u->bad; }

static void tell(upd *u, int force)
{
    double t = mk_os_now_ms();
    if (!u->o->tell || (!force && t - u->last_tell < 100)) return;
    u->last_tell = t;
    u->o->tell(u->o->user, &u->pr);
}
static void phase(upd *u, int p, int n) { mk_ixos_lock(u->pl, 1); u->pr.phase = p; u->pr.todo = n; u->pr.done = 0; u->pr.now[0] = 0; tell(u, 1); mk_ixos_unlock(u->pl, 1); }

/* ---------------------------------------------------------------- the walk */

static int transient(const char *why) { return !strcmp(why, "FILE_LOCKED") || !strcmp(why, "CANNOT_READ") || !strcmp(why, "LOCATION_UNAVAILABLE") || !strcmp(why, "FILE_NOT_FOUND"); }

/* Must this file be read? f: what is known of it. */
static int stale(const upd *u, const mk_ix_file *f, const mk_ixos_entry *e)
{
    if (f->size != e->size || f->mtime != e->mtime || f->ver != MK_IX_TEXT_VERSION) return 1;
    if (f->state == MK_IX_AWAY) return !e->away;
    if (f->state == MK_IX_FAILED) return u->o->retry || transient(f->why);
    return u->o->retry && f->bad > 0;
}

static todo *todo_add(upd *u, const mk_ixos_entry *e, int id)
{
    todo *t;
    if (u->nt == u->capt) {
        int nc = u->capt ? u->capt * 2 : 256;
        todo *n = (todo *)realloc(u->t, (size_t)nc * sizeof *n);
        if (!n) { u->oom = 1; return NULL; }
        u->t = n; u->capt = nc;
    }
    t = &u->t[u->nt];
    memset(t, 0, sizeof *t);
    if (!(t->path = _strdup(e->path))) { u->oom = 1; return NULL; }
    t->size = e->size; t->mtime = e->mtime; t->id = id; t->away = e->away;
    u->nt++;
    return t;
}

static int met(void *user, int what, const mk_ixos_entry *e)
{
    upd *u = (upd *)user;
    if (*u->abort || u->oom) return 1;
    if (what == MK_IXW_HIDDEN) { u->stamp.hidden++; return 0; }
    if (what == MK_IXW_DENIED) {
        if (!u->stamp.denied++) snprintf(u->stamp.first_denied, sizeof u->stamp.first_denied, "%.250s", e->path);
        if (u->nden == u->capden) { int nc = u->capden ? u->capden * 2 : 16; char **n = (char **)realloc(u->denied, (size_t)nc * sizeof *n); if (!n) { u->oom = 1; return 1; } u->denied = n; u->capden = nc; }
        if (!(u->denied[u->nden] = _strdup(e->path))) { u->oom = 1; return 1; }
        u->nden++;
        return 0;
    }
    {
        int id = mk_ix_find(u->x, e->path), read = 1;
        if (id) {
            mk_ix_file *f;
            mk_ix_lock(u->x, 1);
            if ((f = mk_ix_slot(u->x, id)) != NULL) { f->seen = 1; read = stale(u, f, e); }
            mk_ix_unlock(u->x, 1);
        }
        if (read) todo_add(u, e, id);
        mk_ixos_lock(u->pl, 1);
        u->pr.found++;
        tell(u, 0);
        mk_ixos_unlock(u->pl, 1);
    }
    return u->oom;
}

/* A file that is where it was, or whose place could not be looked at. */
static int keep(const upd *u, const char *path)
{
    int i;
    for (i = 0; i < u->nden; i++) if (mk_ix_under(path, u->denied[i])) return 1;
    return 0;
}

typedef struct { unsigned vol, hi, lo; int id; } ident;
static int by_ident(const void *a, const void *b)
{
    const ident *x = (const ident *)a, *y = (const ident *)b;
    return x->vol != y->vol ? (x->vol < y->vol ? -1 : 1) : x->hi != y->hi ? (x->hi < y->hi ? -1 : 1) : x->lo != y->lo ? (x->lo < y->lo ? -1 : 1) : 0;
}

/* Files that were not met: moved to a place that is new, or gone. */
static int settle(upd *u)
{
    ident *g = NULL;
    int *ids = NULL, n = mk_ix_ids(u->x, &ids), i, k = 0, rc = 0, w = 0;
    if (n < 0) return -1;
    g = (ident *)malloc((size_t)(n + 1) * sizeof *g);
    for (i = 0; g && i < n; i++) {
        mk_ix_file f;
        int seen = 0, in = 0, j;
        mk_ix_file *p;
        mk_ix_lock(u->x, 0);
        if ((p = mk_ix_slot(u->x, ids[i])) != NULL) seen = p->seen;
        mk_ix_unlock(u->x, 0);
        if (seen || mk_ix_copy(u->x, ids[i], &f) < 0) continue;
        for (j = 0; j < mk_ix_folders(u->x) && !in; j++) in = mk_ix_under(f.path, mk_ix_folder_at(u->x, j)->path);
        if (!in || !keep(u, f.path)) { g[k].vol = f.vol; g[k].hi = f.idx_hi; g[k].lo = f.idx_lo; g[k].id = ids[i]; k++; }
        free(f.path);
    }
    if (!g) rc = -1; else qsort(g, (size_t)k, sizeof *g, by_ident);
    for (i = 0; i < u->nt && !rc; i++) {
        todo *t = &u->t[i];
        ident q, *m = NULL;
        mk_ix_file f;
        int moved = 0;
        if (*u->abort) break;
        if (!t->id && !t->away && mk_os_file_stamp(t->path, &t->st) == 0 && (t->st.idx_hi || t->st.idx_lo) && k) {
            q.vol = t->st.vol; q.hi = t->st.idx_hi; q.lo = t->st.idx_lo;
            m = (ident *)bsearch(&q, g, (size_t)k, sizeof *g, by_ident);
        }
        if (m && m->id > 0 && mk_ix_copy(u->x, m->id, &f) == 0) {
            mk_ixos_entry e;
            e.path = t->path; e.size = t->size; e.mtime = t->mtime; e.away = 0;
            if (!stale(u, &f, &e)) { if (mk_ix_move(u->x, m->id, t->path) < 0) rc = -2; else { moved = 1; u->pr.moved++; m->id = -m->id; } }
            free(f.path);
        }
        if (moved) { free(t->path); continue; }
        u->t[w++] = *t;
    }
    if (rc == 0 && i == u->nt) {
        u->nt = w;
        for (i = 0; i < k && !rc; i++) if (g[i].id > 0) { rc = mk_ix_drop(u->x, g[i].id) < 0 ? -2 : 0; u->pr.removed++; }
    } else for (; i < u->nt; i++) u->t[w++] = u->t[i];
    u->nt = w;
    free(g); free(ids);
    return rc;
}

/* ---------------------------------------------------------------- one file through a worker */

typedef struct { mk_ixbuf text; mk_ixmarks marks; mk_ixstream s; unsigned char *b; size_t cap; mk_ixbuf num; } own;

static void deadline(upd *u, int j, double ms) { mk_ixos_lock(u->w[j].l, 1); u->w[j].until = ms > 0 ? mk_os_now_ms() + ms : 0; mk_ixos_unlock(u->w[j].l, 1); }

static void child_end(upd *u, int j)
{
    mk_ixos_child *c;
    mk_ixos_lock(u->w[j].l, 1);
    c = u->w[j].c; u->w[j].c = NULL; u->w[j].until = 0;
    mk_ixos_unlock(u->w[j].l, 1);
    mk_ixos_child_free(c);
}

static int child_begin(upd *u, int j)
{
    mk_ixos_child *c;
    unsigned long long m = mk_ixos_memory() / 2 / (unsigned)(u->jobs > 0 ? u->jobs : 1);              /* all of them together: half of the computer at most, also when every one of them has a page that is built to take it all */
    if (u->w[j].c) return 0;
    if (u->o->memory) m = u->o->memory;
    else m = m < (600ull << 20) ? 600ull << 20 : m > (2ull << 30) ? 2ull << 30 : m;
    if (!(c = mk_ixos_child_new((size_t)m))) return -1;
    mk_ixos_lock(u->w[j].l, 1);
    u->w[j].c = c; u->w[j].killed = 0;
    mk_ixos_unlock(u->w[j].l, 1);
    return 0;
}

/* What a worker sends has gone through a PDF that nobody vouches for: it is measured before it is believed. */
static int frame(upd *u, int j, own *w, int *kind, size_t *n)
{
    unsigned char h[5];
    mk_ixos_child *c = u->w[j].c;
    unsigned k;
    if (mk_ixos_child_read(c, h, 5) < 0) return -1;
    k = h[1] | (unsigned)h[2] << 8 | (unsigned)h[3] << 16 | (unsigned)h[4] << 24;
    if (k > MK_IX_MAX_PIECE) return -1;
    if (k > w->cap) { unsigned char *nb = (unsigned char *)realloc(w->b, k + 4096); if (!nb) return -1; w->b = nb; w->cap = k + 4096; }
    if (k && mk_ixos_child_read(c, w->b, k) < 0) return -1;
    *kind = h[0]; *n = k;
    return 0;
}

/* The numbers become fingerprints, the text leaves its marks. 1 taken, 0 no room for it, -1 not a piece, -2 out of memory. */
static int take_piece(upd *u, own *w, size_t n, mk_ix_file *f)
{
    mk_ixrd r;
    mk_ixpiece p;
    unsigned long long k, m;
    const unsigned char *num;
    unsigned char print[MK_IX_PRINT];
    int i, j;
    memset(&p, 0, sizeof p);
    r.p = w->b; r.e = w->b + n; r.bad = 0;
    p.page = (int)(mk_ixrd_num(&r) & 0x7FFFFFFF); p.flags = (int)mk_ixrd_u8(&r) & 15;
    p.rrn = (int)(mk_ixrd_num(&r) & 0xFFFFFF); p.phone = (int)(mk_ixrd_num(&r) & 0xFFFFFF); p.names = (int)(mk_ixrd_num(&r) & 0xFFFFFF);
    k = mk_ixrd_num(&r);
    if (r.bad || k > n / 13) return -1;
    num = mk_ixrd_bytes(&r, (size_t)k * 13);
    m = mk_ixrd_num(&r);
    if (r.bad || m != (unsigned long long)(r.e - r.p) || p.page > f->pages) return -1;
    p.text = (const char *)r.p; p.n = (size_t)m;
    w->num.n = 0;
    for (i = 0; i < (int)k; i++) {
        for (j = 0; j < 13; j++) if (num[i * 13 + j] < '0' || num[i * 13 + j] > '9') return -1;
        mk_ix_print_of(u->x, (const char *)num + i * 13, print);
        mk_ixbuf_put(&w->num, print, MK_IX_PRINT);
        mk_ixmarks_print(&w->marks, print);
    }
    p.n_num = (int)k; p.num = w->num.p;
    if (w->text.n + p.n + w->num.n + 64 > MAX_FILE) return 0;
    if (mk_ixstream_of(&w->s, p.text, p.n) < 0) return -2;
    mk_ixmarks_text(&w->marks, w->s.lc, w->s.n);
    mk_ixpiece_put(&w->text, &p);
    if (w->text.oom || w->marks.oom || w->num.oom) return -2;
    f->rrn += p.rrn; f->phone += p.phone; f->names += p.names;
    return 1;
}

static int send_ask(upd *u, int j, const char *path, unsigned threads, unsigned from)
{
    unsigned char h[12];
    unsigned n = (unsigned)strlen(path), i;
    for (i = 0; i < 4; i++) { h[i] = (unsigned char)(n >> 8 * i); h[4 + i] = (unsigned char)(threads >> 8 * i); h[8 + i] = (unsigned char)(from >> 8 * i); }
    return mk_ixos_child_send(u->w[j].c, h, 12) < 0 || mk_ixos_child_send(u->w[j].c, path, n) < 0 ? -1 : 0;
}

/* Reads the file into w and f. 0, -1 stopped, -2 no worker could be started, -3 out of memory. */
static int ask(upd *u, int j, own *w, const char *path, int threads, mk_ix_file *f)
{
    const double page_ms = u->o->page_ms ? u->o->page_ms : 30000, start_ms = u->o->start_ms ? u->o->start_ms : 60000, ocr_ms = u->o->ocr_page_ms ? u->o->ocr_page_ms : 180000;
    int from = 0, kills = 0, tries = 0, full = 0, page = 0, scans = 0, reached = -1;
    w->text.n = 0; w->marks.n = 0;
    f->rrn = f->phone = f->names = 0; f->pages = f->scans = f->read = f->bad = 0; f->state = MK_IX_FAILED;
    for (;;) {
        int opened = 0, kind = 0;
        size_t n = 0;
        if (stopped(u)) return -1;
        if (child_begin(u, j) < 0) { if (++tries > 3) return -2; mk_os_sleep_ms(200); continue; }
        deadline(u, j, start_ms);
        if (send_ask(u, j, path, (unsigned)threads, (unsigned)from) == 0) for (;;) {
            mk_ixrd r;
            if (frame(u, j, w, &kind, &n) < 0) break;
            r.p = w->b; r.e = w->b + n; r.bad = 0;
            if (kind == MK_IXA_OPEN) {
                int np = (int)(mk_ixrd_num(&r) & 0x7FFFFFFF);
                opened = 1; f->pages = np;
                deadline(u, j, page_ms);
            } else if (kind == MK_IXA_PAGE) {
                int p = (int)(mk_ixrd_num(&r) & 0x7FFFFFFF);
                if (p > 0) { page = p; reached = p; } else if (page > 0 && threads) page = -1;          /* behind the last page: the pictures are being read */
                deadline(u, j, p > 0 || page == 0 ? page_ms : ocr_ms);
            } else if (kind == MK_IXA_PIECE) {
                int k = full ? 0 : take_piece(u, w, n, f);
                if (k == -2) return -3;
                if (k < 0) break;
                if (k == 0) full = 1;
            } else if (kind == MK_IXA_END) {
                char *why;
                int st = (int)mk_ixrd_u8(&r), bad;
                why = mk_ixrd_str(&r);
                scans += (int)(mk_ixrd_num(&r) & 0xFFFFFFF); f->read = (int)(mk_ixrd_num(&r) & 0xFFFFFFF); bad = (int)(mk_ixrd_num(&r) & 0xFFFFFFF);
                if (r.bad || !why || st >= MK_IX_STATES || st == MK_IX_AWAY) { free(why); break; }
                deadline(u, j, 0);
                f->scans = scans; f->bad += bad;
                f->state = st == MK_IX_DONE && scans > f->read ? MK_IX_SCAN : st;
                if (!f->why[0]) snprintf(f->why, sizeof f->why, "%s", why);
                if (full) { f->bad++; snprintf(f->why, sizeof f->why, "TOO_MUCH_TEXT"); }
                free(why);
                if (f->state != MK_IX_FAILED && f->state != MK_IX_LOCKED && f->pages > 0 && f->bad >= f->pages) f->state = MK_IX_FAILED;
                return 0;
            } else break;
        }
        /* the worker has ended, or was ended: too slow, out of memory, a crash */
        {
            int slow;
            mk_ixos_lock(u->w[j].l, 1); slow = u->w[j].killed; mk_ixos_unlock(u->w[j].l, 1);
            child_end(u, j);
            if (stopped(u)) return -1;
            snprintf(f->why, sizeof f->why, "%s", slow ? "TIMEOUT" : "CRASHED");
        }
        if (!opened) { if (reached < 0) return 0; f->bad += f->pages - from + 1; f->scans = scans; f->state = MK_IX_DONE; return 0; }      /* the document does not open (any more) */
        kills++;
        if (threads && page < 0) {                                                                     /* the pictures did it: once more without them */
            threads = 0; from = 0; page = 0; scans = 0; reached = -1;
            w->text.n = 0; w->marks.n = 0; f->rrn = f->phone = f->names = 0; f->bad = 0;
            continue;
        }
        if (kills >= KILLS || page >= f->pages) {
            f->bad += f->pages - (page > 0 ? page - 1 : 0);
            f->scans = scans;
            f->state = f->bad >= f->pages ? MK_IX_FAILED : MK_IX_DONE;
            return 0;
        }
        if (page > 0) { f->bad++; from = page + 1; } else from = 1;                                    /* page 0: what stands outside the pages did it */
        page = 0;
    }
}

/* ---------------------------------------------------------------- the workers' side of the update */

static void read_one(upd *u, int j, own *w, int i)
{
    todo *t = &u->t[i];
    mk_ix_file f;
    int rc = 0, was_failed = 0, threads = 0;
    memset(&f, 0, sizeof f);
    f.id = t->id; f.size = t->size; f.mtime = t->mtime; f.ver = MK_IX_TEXT_VERSION; f.read_at = mk_ixos_now();
    if (u->pictures) { threads = (u->full + u->nt - 1) / u->nt; threads = threads < 1 ? 1 : threads > 6 ? 6 : threads; f.ocr = 1; }
    mk_ixos_lock(u->pl, 1);
    snprintf(u->pr.now, sizeof u->pr.now, "%.290s", t->path);
    tell(u, 0);
    mk_ixos_unlock(u->pl, 1);
    w->text.n = 0; w->marks.n = 0;
    if (t->away) f.state = MK_IX_AWAY;                                                                 /* opening it would fetch it over the network */
    else if (t->st.valid || mk_os_file_stamp(t->path, &t->st) == 0) {
        f.vol = t->st.vol; f.idx_hi = t->st.idx_hi; f.idx_lo = t->st.idx_lo;
        rc = ask(u, j, w, t->path, threads, &f);
    } else { f.state = MK_IX_FAILED; snprintf(f.why, sizeof f.why, "FILE_NOT_FOUND"); }
    if (rc == -1) return;
    if (rc < 0) { u->bad = rc == -2 ? 3 : 2; return; }
    if (f.state == MK_IX_FAILED || f.state == MK_IX_LOCKED) { was_failed = f.state == MK_IX_FAILED; w->text.n = 0; w->marks.n = 0; f.rrn = f.phone = f.names = 0; }
    if (w->text.n && !(f.sig = mk_ixmarks_sig(&w->marks, &f.nsig))) { u->bad = 2; return; }
    if (!(f.path = _strdup(t->path))) { free(f.sig); u->bad = 2; return; }
    if (mk_ix_put(u->x, &f, w->text.n ? w->text.p : NULL, w->text.n) < 0) { free(f.path); free(f.sig); u->bad = 1; return; }
    if (w->text.p && w->text.n) memset(w->text.p, 0, w->text.n);
    mk_ixos_lock(u->pl, 1);
    u->pr.done++;
    if (!u->pictures) { if (t->id) u->pr.changed++; else u->pr.added++; u->pr.failed += was_failed; }
    tell(u, 0);
    rc = mk_os_now_ms() - u->last_flush > FLUSH_MS;
    if (rc) u->last_flush = mk_os_now_ms();
    mk_ixos_unlock(u->pl, 1);
    if (rc) mk_ix_flush(u->x);
}

static void work(void *user, int k)
{
    upd *u = (upd *)user;
    own w;
    int j = k - 1;
    if (k == 0) {                                                                                      /* the one that watches the clock */
        while (u->left > 0) {
            int i;
            for (i = 0; i < u->jobs; i++) {
                mk_ixos_lock(u->w[i].l, 1);
                if (u->w[i].c && (stopped(u) || (u->w[i].until > 0 && mk_os_now_ms() > u->w[i].until))) { u->w[i].killed = 1; u->w[i].until = 0; mk_ixos_child_kill(u->w[i].c); }
                mk_ixos_unlock(u->w[i].l, 1);
            }
            mk_os_sleep_ms(50);
        }
        return;
    }
    memset(&w, 0, sizeof w);
    while (!stopped(u)) {
        long i = __atomic_fetch_add(&u->next, 1, __ATOMIC_RELAXED);
        if (i >= u->nt) break;
        read_one(u, j, &w, (int)i);
    }
    child_end(u, j);
    free(w.text.p); free(w.num.p); free(w.b); mk_ixmarks_free(&w.marks); mk_ixstream_free(&w.s);
    __atomic_fetch_sub(&u->left, 1, __ATOMIC_ACQ_REL);
}

static int by_age(const void *a, const void *b) { const todo *x = (const todo *)a, *y = (const todo *)b; return x->mtime > y->mtime ? -1 : x->mtime < y->mtime ? 1 : strcmp(x->path, y->path); }

static void drop_todo(upd *u) { int i; for (i = 0; i < u->nt; i++) free(u->t[i].path); free(u->t); u->t = NULL; u->nt = u->capt = 0; }

static void read_all(upd *u)
{
    int n = u->nt, m;
    if (!n || stopped(u)) return;
    qsort(u->t, (size_t)n, sizeof *u->t, by_age);                                                     /* the newest first */
    u->jobs = u->o->jobs ? u->o->jobs : mk_ixos_cpus() - 1;
    m = (int)(mk_ixos_memory() >> 30);                                                                /* one for each GB of the computer */
    if (!u->o->jobs) { if (u->jobs > 4) u->jobs = 4; if (u->jobs > m) u->jobs = m; }
    if (u->jobs > MAX_JOBS) u->jobs = MAX_JOBS;
    if (u->jobs < 1) u->jobs = 1;
    u->full = u->jobs;
    if (u->jobs > n) u->jobs = n;
    for (m = 0; m < u->jobs; m++) if (!(u->w[m].l = mk_ixos_lock_new())) { u->bad = 2; break; }
    if (!u->bad) {
        u->next = 0; u->left = u->jobs;
        m = mk_ixos_threads(u->jobs + 1, work, u);
        if (m && !stopped(u) && u->next < u->nt) u->bad = 2;
    }
    for (m = 0; m < u->jobs; m++) { mk_ixos_lock_free(u->w[m].l); u->w[m].l = NULL; }
}

/* ---------------------------------------------------------------- the update */

static int in_ocr_folder(const mk_index *x, const char *path)
{
    int i;
    for (i = 0; i < mk_ix_folders(x); i++) if (mk_ix_under(path, mk_ix_folder_at(x, i)->path)) return 1 + mk_ix_folder_at(x, i)->ocr;
    return 0;
}

/* After a crash or a power cut: a record may name a text that never reached the disk. Such a file is forgotten and read again. */
static void look_over(upd *u)
{
    int *ids = NULL, n = mk_ix_ids(u->x, &ids), i;
    void *key = mk_ix_key(u->x);
    for (i = 0; key && i < n && !*u->abort; i++) {
        mk_ix_file f;
        size_t len;
        unsigned char *t;
        if (mk_ix_copy(u->x, ids[i], &f) < 0) continue;
        free(f.path);
        if (!f.len) continue;
        if (!(t = mk_ix_text(u->x, ids[i], key, &len))) mk_ix_drop(u->x, ids[i]);
        free(t);
    }
    mk_ixos_key_free(key); free(ids);
}

mk_status mk_ix_update(mk_index *x, const mk_ix_update_opts *o, mk_ix_progress *end)
{
    static const volatile long never = 0;
    mk_ix_update_opts def;
    upd u;
    int i, n, *ids = NULL;
    mk_status st = MK_OK;
    memset(&u, 0, sizeof u); memset(&def, 0, sizeof def);
    u.x = x; u.o = o ? o : &def; u.abort = u.o->abort ? u.o->abort : &never;
    if (!(u.pl = mk_ixos_lock_new())) return mk_fail(NULL, MK_E_INTERNAL, "INTERNAL", "out of memory");
    phase(&u, MK_IX_WALK, 0);
    if (mk_ix_open_end(x) || u.o->retry) look_over(&u);
    if (mk_ix_begin_put(x) < 0) u.bad = 1;
    n = mk_ix_ids(x, &ids);
    mk_ix_lock(x, 1);
    for (i = 0; i < n; i++) { mk_ix_file *f = mk_ix_slot(x, ids[i]); if (f) f->seen = 0; }
    mk_ix_unlock(x, 1);
    free(ids); ids = NULL;
    if (u.o->only) {                                                                                  /* one file */
        mk_ixos_entry e;
        char full[4096];
        int id;
        if (mk_os_full_path(u.o->only, full, sizeof full) < 0) snprintf(full, sizeof full, "%s", u.o->only);
        id = mk_ix_find(x, full);
        if (in_ocr_folder(x, full)) {
            if (mk_ixos_look(full, &e) == 0) {
                mk_ix_file f;
                int read = 1;
                if (id && mk_ix_copy(x, id, &f) == 0) { read = stale(&u, &f, &e); free(f.path); }
                if (read) todo_add(&u, &e, id);
            } else if (id) { mk_ix_drop(x, id); u.pr.removed++; }
        }
    } else {
        for (i = 0; i < mk_ix_folders(x) && !stopped(&u) && !u.oom; i++) {
            char *root = _strdup(mk_ix_folder_at(x, i)->path);
            int was = u.nden, gone;
            if (!root) { u.oom = 1; break; }
            mk_ixos_walk(root, mk_global_data_dir(), met, &u);
            gone = u.nden > was && mk_ix_under(root, u.denied[was]);                                   /* the folder itself did not open: a drive that is not there */
            mk_ix_folder_gone(x, i, gone);
            free(root);
        }
        if (!stopped(&u) && !u.oom) { int r = settle(&u); if (r == -2) u.bad = 1; else if (r < 0) u.oom = 1; }
    }
    if (u.oom) u.bad = 2;
    phase(&u, MK_IX_READ, u.nt);
    read_all(&u);
    drop_todo(&u);
    /* the pictures, once everything else can be found */
    if (!stopped(&u) && (n = mk_ix_ids(x, &ids)) > 0) {
        for (i = 0; i < n; i++) {
            mk_ix_file f;
            mk_ixos_entry e;
            todo *t;
            if (mk_ix_copy(x, ids[i], &f) < 0) continue;
            if (f.state == MK_IX_SCAN && !f.ocr && in_ocr_folder(x, f.path) == 2 && (!u.o->only || mk_ix_find(x, u.o->only) == ids[i]) && mk_ixos_look(f.path, &e) == 0 && !e.away && (t = todo_add(&u, &e, ids[i])) != NULL)
                { t->size = e.size; t->mtime = e.mtime; }
            free(f.path);
        }
        if (u.oom) u.bad = 2;
        if (u.nt) { u.pictures = 1; phase(&u, MK_IX_PICTURES, u.nt); read_all(&u); }
        drop_todo(&u);
    }
    free(ids);
    if (!stopped(&u) && !u.o->only) { phase(&u, MK_IX_TIDY, 0); if (mk_ix_tidy(x) < 0) u.bad = 1; }
    if (u.bad != 1) {
        u.stamp.ended = mk_ixos_now();
        if (mk_ix_flush(x) < 0 || mk_ix_stamp_put(x, stopped(&u) || u.o->only ? NULL : &u.stamp) < 0 || mk_ix_flush(x) < 0) u.bad = 1;
    }
    if (u.bad == 1) st = mk_fail(NULL, MK_E_IO, "INDEX_WRITE", "The index cannot be written. Is the disk full?");
    else if (u.bad == 2) st = mk_fail(NULL, MK_E_INTERNAL, "INTERNAL", "out of memory");
    else if (u.bad == 3) st = mk_fail(NULL, MK_E_INTERNAL, "NO_WORKER", "The process that reads the files could not be started.");
    else if (*u.abort) st = mk_fail(NULL, MK_E_CANCELLED, "CANCELLED", "stopped");
    phase(&u, 0, 0);
    if (end) *end = u.pr;
    for (i = 0; i < u.nden; i++) free(u.denied[i]);
    free(u.denied); mk_ixos_lock_free(u.pl);
    return st;
}
