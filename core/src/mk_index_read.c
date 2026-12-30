/* mk_index_read.c: the worker process of the folder search (mk_index.h). It is asked for one PDF after the other over its standard input and answers with their text, page by page. A file that crashes it, hangs or eats
 * the memory takes this process with it and nothing else; the update (mk_index_run.c) then starts another one behind the page that did it. It writes no file. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_index.h"
#include "mk_ocr.h"
#include "mk_pii.h"
#include "mk_priv.h"
#include "mk_text.h"

typedef struct { unsigned page, hash, used; } known;    /* a number or name that a comment or a form field of the page has: what the page draws of it is the same one, not another */

typedef struct {
    mk_pii_cfg cfg;
    mk_name_ctx *names;
    mk_ixbuf text, num, out;
    int gone;                                           /* nobody listens any more */
    int fields;                                         /* pieces outside the pages so far */
    known *kn;                                          /* in the order of the pages, then of the hashes */
    int nkn, capkn;
    unsigned turn;
} reader;

static const unsigned k_types = (1u << MK_PII_NAME) | (1u << MK_PII_RRN) | (1u << MK_PII_PHONE);

static void answer(reader *r, int kind, const void *p, size_t n)
{
    unsigned char h[5];
    h[0] = (unsigned char)kind; h[1] = (unsigned char)n; h[2] = (unsigned char)(n >> 8); h[3] = (unsigned char)(n >> 16); h[4] = (unsigned char)(n >> 24);
    if (!r->gone && (mk_ixos_out(h, 5) < 0 || (n && mk_ixos_out(p, n) < 0))) r->gone = 1;
}
static void answer_num(reader *r, int kind, unsigned v) { mk_ixbuf b = { NULL, 0, 0, 0 }; mk_ixbuf_num(&b, v); if (b.oom) r->gone = 1; else answer(r, kind, b.p, b.n); free(b.p); }

/* A stream as UTF-8, `hide` set where a digit is not to be written down. */
static void put_stream(mk_ixbuf *b, const uint32_t *cp, int n, const unsigned char *hide)
{
    int i;
    for (i = 0; i < n; i++) {
        char t[8];
        uint32_t c = hide && hide[i] ? '*' : cp[i];
        if (c == MK_TOK_PAGE_END) continue;
        mk_ixbuf_put(b, t, (size_t)mk_utf8_put(t, c));
    }
}

static int by_place(const void *a, const void *b)
{
    const known *x = (const known *)a, *y = (const known *)b;
    return x->page != y->page ? (x->page < y->page ? -1 : 1) : x->hash != y->hash ? (x->hash < y->hash ? -1 : 1) : 0;
}
static known known_of(const mk_pii_m *m, int page)
{
    known k = { (unsigned)page, 2166136261u ^ (unsigned)m->type, 0 };
    const char *c;
    for (c = m->norm; *c; c++) k.hash = (k.hash ^ (unsigned char)*c) * 16777619u;
    return k;
}
/* 1: this one was counted already, in the comment or field that draws it. Each of them stands for one on the page. */
static int is_known(reader *r, const mk_pii_m *m, int page)
{
    known k = known_of(m, page);
    int lo = 0, hi = r->nkn;
    if (page > 0 && is_known(r, m, 0)) return 1;                                        /* the value of a form field belongs to the document, not to a page */
    while (lo < hi) { int mid = lo + (hi - lo) / 2; if (by_place(&r->kn[mid], &k) < 0) lo = mid + 1; else hi = mid; }
    for (; lo < r->nkn && by_place(&r->kn[lo], &k) == 0; lo++) if (r->kn[lo].used != r->turn) { r->kn[lo].used = r->turn; return 1; }
    return 0;
}
static void know(reader *r, const mk_pii_m *m, int page)
{
    if (r->nkn == r->capkn) {
        int nc = r->capkn ? r->capkn * 2 : 64;
        known *k = (known *)realloc(r->kn, (size_t)nc * sizeof *k);
        if (!k) return;                                                                  /* then it is counted twice */
        r->kn = k; r->capkn = nc;
    }
    r->kn[r->nkn++] = known_of(m, page);
}
static void count(reader *r, const mk_pii_m *m, const mk_ixpiece *p, int *n)
{
    if (p->flags & MK_IXP_ASIDE) know(r, m, p->page);
    else if (is_known(r, m, p->page)) return;
    ++*n;
}

/* What the matchers found in a stream: the counts, the numbers for their fingerprints, and what the mask of a resident registration number hides (all but its first seven characters). */
static int judge(reader *r, const mk_pii_ml *ml, const uint32_t *cp, int n, mk_ixpiece *p, unsigned char **hide)
{
    int i, k, j;
    *hide = NULL;
    r->turn++;
    for (i = 0; i < ml->n; i++) {
        const mk_pii_m *m = &ml->a[i];
        if (m->type == MK_PII_RRN) {
            int seen = 0;
            if (!*hide && !(*hide = (unsigned char *)calloc((size_t)n + 1, 1))) return -1;
            for (k = m->begin; k < m->end && k < n; k++) {
                uint32_t c = cp[k];
                if (c == ' ' || c == '-' || c == '.' || MK_IS_TOKEN(c)) continue;
                if (++seen > 7) (*hide)[k] = 1;
            }
            if (m->checked) count(r, m, p, &p->rrn);
            for (k = 0; m->norm[k] >= '0' && m->norm[k] <= '9'; k++) { }
            if (k == 13 && m->norm[13] == 0) { mk_ixbuf_put(&r->num, m->norm, 13); p->n_num++; }
        } else if (m->type == MK_PII_PHONE && m->checked) {
            for (j = 0; j < ml->n; j++) if (ml->a[j].type == MK_PII_RRN && ml->a[j].begin < m->end && m->begin < ml->a[j].end) break;
            if (j == ml->n) count(r, m, p, &p->phone);
        } else if (m->type == MK_PII_NAME && m->checked) count(r, m, p, &p->names);
    }
    return 0;
}

static void send_piece(reader *r, const mk_ixpiece *p)
{
    r->out.n = 0;
    mk_ixbuf_num(&r->out, (unsigned)p->page); mk_ixbuf_u8(&r->out, (unsigned)p->flags);
    mk_ixbuf_num(&r->out, (unsigned)p->rrn); mk_ixbuf_num(&r->out, (unsigned)p->phone); mk_ixbuf_num(&r->out, (unsigned)p->names);
    mk_ixbuf_num(&r->out, (unsigned)p->n_num); mk_ixbuf_put(&r->out, r->num.p, r->num.n);
    mk_ixbuf_num(&r->out, r->text.n); mk_ixbuf_put(&r->out, r->text.p, r->text.n);
    if (r->out.oom || r->text.oom || r->num.oom) { r->gone = 1; return; }
    answer(r, MK_IXA_PIECE, r->out.p, r->out.n);
}

/* One index of a page. t is what Ctrl+F searches; more (may be NULL) is the same page with everything on it that the search for personal data looks at: hidden layers.
 * MK_IXP_OVER: t is what lies over the page (its form fields and text boxes).
 * most: the counts of the readings of the page before this one (three numbers, NULL: it is the only one): what is read twice is there once. */
static void over_most(int *n, int *most) { int v = *n; *n = v > *most ? v - *most : 0; if (v > *most) *most = v; }
static int page_piece(reader *r, const mk_textpage *t, const mk_textpage *more, int page, int flags, int *most)
{
    mk_ixpiece p;
    mk_pii_ml ml;
    unsigned char *hide = NULL;
    int rc;
    memset(&p, 0, sizeof p); memset(&ml, 0, sizeof ml);
    p.page = page; p.flags = flags;
    r->text.n = r->num.n = 0;
    mk_pii_match_text(t, &r->cfg, k_types, &ml);
    rc = ml.oom ? -1 : judge(r, &ml, t->norm, t->n_norm, &p, &hide);
    mk_pii_ml_free(&ml);
    if (rc == 0) {
        put_stream(&r->text, t->norm, t->n_norm, hide);
        free(hide); hide = NULL;
        for (; more && rc == 0; more = more->alt) {                                            /* its counts, not its text: nobody sees it on the page */
            mk_ixpiece q;
            size_t was = r->num.n;
            memset(&q, 0, sizeof q); memset(&ml, 0, sizeof ml);
            q.page = page;
            mk_pii_match_text(more, &r->cfg, k_types, &ml);
            rc = ml.oom ? -1 : judge(r, &ml, more->norm, more->n_norm, &q, &hide);
            free(hide); hide = NULL;
            mk_pii_ml_free(&ml);
            r->num.n = was;                                                                    /* the numbers of the hidden text are not searched for either */
            if (q.rrn > p.rrn) p.rrn = q.rrn;
            if (q.phone > p.phone) p.phone = q.phone;
            if (q.names > p.names) p.names = q.names;
        }
        if (flags & MK_IXP_COUNTED) p.rrn = p.phone = p.names = 0;
        p.flags &= ~MK_IXP_COUNTED;
        if (most) { over_most(&p.rrn, &most[0]); over_most(&p.phone, &most[1]); over_most(&p.names, &most[2]); }
        if (rc == 0 && (r->text.n || p.n_num || p.rrn || p.phone || p.names)) send_piece(r, &p);
    }
    free(hide);
    return rc;
}

/* A string from outside the pages. */
static void outside(void *user, int page, int loc, const char *kind, const char *key, const char *text)
{
    reader *r = (reader *)user;
    mk_norm m;
    mk_pii_stream st;
    mk_pii_ml ml;
    mk_ixpiece p;
    unsigned char *hide = NULL;
    size_t n = strlen(text);
    if (r->gone || r->fields > 200000 || n > 4u << 20) return;
    if (loc == MK_LOC_METADATA && strcmp(key, "Title") && strcmp(key, "Subject") && strcmp(key, "Keywords") && strcmp(key, "Author")) return;      /* which program made the file, and when */
    if (!strncmp(kind, "form-", 5) && strcmp(kind, "form-richtext")) return;        /* what no page shows: the name of a field, its tooltip, a default, a choice that was not made */
    memset(&p, 0, sizeof p); memset(&ml, 0, sizeof ml);
    p.page = page + 1; p.flags = MK_IXP_ASIDE;
    r->text.n = r->num.n = 0;
    mk_norm_init(&m);
    if (mk_pii_string_stream(&m, text) == 0) {
        mk_pii_stream_of(&m, &st);
        mk_pii_run_matchers(&st, &r->cfg, k_types, &ml);
        if (!ml.oom && judge(r, &ml, m.cp, m.n, &p, &hide) == 0) { put_stream(&r->text, m.cp, m.n, hide); if (r->text.n) { send_piece(r, &p); r->fields++; } }
        free(hide);
    }
    mk_pii_ml_free(&ml); mk_norm_free(&m);
}

/* The pictures of the pages without text are read; each finished page is a sign of life. */
static void read_pictures(reader *r, mk_session *s, const int *pages, int n, int threads)
{
    mk_ocr_opts o;
    mk_ocr_batch *b;
    mk_ocr_batch_info in;
    int k, seen = -1;
    memset(&o, 0, sizeof o); memset(&in, 0, sizeof in);
    o.threads = threads;
    if (n < 1 || !(b = mk_ocr_batch_new(s, pages, n, &o, NULL, NULL))) return;
    while ((k = mk_ocr_batch_step(s, b, &in)) != MK_OCR_DONE && !r->gone) {
        if (in.seen != seen) { seen = in.seen; answer_num(r, MK_IXA_PAGE, 0); }
        if (k == MK_OCR_WAIT) mk_ocr_batch_wait(b, 500);
    }
    mk_ocr_batch_free(b);
}

static void code_of(const char *err, char *out, size_t cap)
{
    const char *e = strstr(err, ": ");
    snprintf(out, cap, "%.*s", (int)(e && e - err < 27 ? e - err : 8), e && e - err < 27 ? err : "INTERNAL");
}

static void finish(reader *r, int state, const char *why, int scans, int read, int bad)
{
    mk_ixbuf b = { NULL, 0, 0, 0 };
    mk_ixbuf_u8(&b, (unsigned)state); mk_ixbuf_str(&b, why); mk_ixbuf_num(&b, (unsigned)scans); mk_ixbuf_num(&b, (unsigned)read); mk_ixbuf_num(&b, (unsigned)bad);
    if (b.oom) r->gone = 1; else answer(r, MK_IXA_END, b.p, b.n);
    free(b.p);
}

static void read_file(reader *r, const char *path, int threads, int from)
{
    mk_session *s = NULL;
    mk_status st = mk_open(path, NULL, &s);
    char why[28] = "";
    int i, np, scans = 0, read = 0, bad = 0, layers, nto = 0, *to = NULL;
    if (st != MK_OK) {
        code_of(mk_last_error(NULL), why, sizeof why);
        finish(r, st == MK_E_PASSWORD ? MK_IX_LOCKED : MK_IX_FAILED, why, 0, 0, 0);
        return;
    }
    np = mk_page_count(s);
    answer_num(r, MK_IXA_OPEN, (unsigned)np);
    layers = s->pdf && pdf_count_layers(s->ctx, s->pdf) > 0;
    r->nkn = 0;
    if (from == 0) { answer_num(r, MK_IXA_PAGE, 0); r->fields = 0; mk_pii_outside(s, outside, r); qsort(r->kn, (size_t)r->nkn, sizeof *r->kn, by_place); }
    if (threads > 0) to = (int *)malloc((size_t)(np > 0 ? np : 1) * sizeof *to);
    for (i = from > 0 ? from - 1 : 0; i < np && !r->gone; i++) {
        mk_textpage *t = NULL, *all = NULL, *over = NULL;
        answer_num(r, MK_IXA_PAGE, (unsigned)i + 1);
        if (mk_text_page(s, i, MK_TEXT_DISPLAYED | MK_TEXT_NO_ALT, &t) != MK_OK) { if (!bad++) code_of(mk_last_error(s), why, sizeof why); continue; }
        if (layers && mk_text_page(s, i, 0, &all) != MK_OK) all = NULL;
        if (t->scanned) { scans++; if (to) to[nto++] = i; }
        if (page_piece(r, t, all, i + 1, t->scanned && !t->picture ? MK_IXP_LOOSE : 0, NULL) < 0) r->gone = 1;
        if (mk_text_over(s, i, &over) == MK_OK && over && page_piece(r, over, NULL, i + 1, MK_IXP_OVER | (all ? MK_IXP_COUNTED : 0), NULL) < 0) r->gone = 1;
        mk_text_free(over);
        mk_text_free(all);
        mk_text_free(t);
    }
    if (nto) {
        read_pictures(r, s, to, nto, threads);
        for (i = 0; i < nto && !r->gone; i++) {
            mk_textpage *t = NULL;
            int k, oom = 0, most[3] = { 0, 0, 0 };
            answer_num(r, MK_IXA_PAGE, 0);
            if (!mk_ocr_have(s, to[i])) continue;
            read++;
            if (mk_text_page(s, to[i], MK_TEXT_DISPLAYED | MK_TEXT_NO_ALT, &t) != MK_OK) continue;
            for (k = 0; k < MK_OCR_READS && !oom; k++) {
                mk_textpage *oc = mk_ocr_cached_text(s, to[i], k, t, &oom);
                if (oc && page_piece(r, oc, NULL, to[i] + 1, MK_IXP_LOOSE | MK_IXP_PICTURE, most) < 0) oom = 1;
                mk_text_free(oc);
            }
            if (oom) r->gone = 1;
            mk_text_free(t);
        }
    }
    free(to);
    finish(r, scans > read ? MK_IX_SCAN : MK_IX_DONE, why, scans, read, bad);
    mk_close(s);
}

int mk_ix_worker(void)
{
    reader r;
    mk_name_cfg nf;
    unsigned char h[12];
    memset(&r, 0, sizeof r); memset(&nf, 0, sizeof nf);
    mk_ixos_worker_begin();
    nf.context = 1;                                                                            /* names beside a label or a title; the sweep's guesses are not counted */
    r.names = mk_name_ctx_new(NULL, 0, &nf);
    if (!r.names) return -1;
    r.cfg.names = r.names;
    mk_pii_today(&r.cfg);
    while (!r.gone && mk_ixos_in(h, 12) == 0) {
        unsigned n = h[0] | (unsigned)h[1] << 8 | (unsigned)h[2] << 16 | (unsigned)h[3] << 24, th = h[4], from = h[8] | (unsigned)h[9] << 8 | (unsigned)h[10] << 16 | (unsigned)h[11] << 24;
        char *path = n < 200000 ? (char *)malloc((size_t)n + 1) : NULL;
        if (!path || mk_ixos_in(path, n) < 0) { free(path); break; }
        path[n] = 0;
        read_file(&r, path, (int)th, (int)(from & 0x7FFFFFFF));
        free(path);
    }
    mk_name_ctx_free(r.names);
    free(r.text.p); free(r.num.p); free(r.out.p); free(r.kn);
    return r.gone ? -1 : 0;
}
