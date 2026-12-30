/* mk_test_index.c: in-process tests of the folder search (suite "index", 1.2): the encrypted store, the marks that spare most texts from being read, and the query. The update, its worker processes and real
 * documents are in tests/regress/t_index.py. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_index.h"
#include "mk_priv.h"
#include "mk_text.h"

static unsigned rnd(unsigned *s) { *s = *s * 1103515245u + 12345u; return (*s >> 16) & 0x7FFF; }

static void where(char *dir, size_t cap) { static int serial; snprintf(dir, cap, "%s\\meok-selftest-index-%u-%u-%d", mk_os_temp_dir(), mk_os_pid(), (unsigned)mk_os_now_ms(), serial++); }

static mk_index *open_ix(mk_test *t, const char *dir, int write)
{
    mk_index *x = NULL;
    MK_CHECK_INT(t, mk_ix_open(dir, write, &x), MK_OK);
    if (!x) MK_CHECK_STR(t, mk_last_error(NULL), "");
    return x;
}

typedef struct { int page, flags; const char *text; const char *d13; } bit;

/* A file as the update puts it there. */
static int put(mk_index *x, const char *path, const bit *p, int n, unsigned long long mtime)
{
    mk_ixbuf b = { NULL, 0, 0, 0 };
    mk_ixmarks m = { NULL, 0, 0, 0 };
    mk_ixstream s;
    mk_ix_file f;
    int i, rc;
    memset(&f, 0, sizeof f); memset(&s, 0, sizeof s);
    for (i = 0; i < n; i++) {
        unsigned char pr[MK_IX_PRINT];
        mk_ixpiece q;
        memset(&q, 0, sizeof q);
        q.page = p[i].page; q.flags = p[i].flags; q.text = p[i].text; q.n = strlen(p[i].text);
        if (p[i].d13) { mk_ix_print_of(x, p[i].d13, pr); q.num = pr; q.n_num = 1; mk_ixmarks_print(&m, pr); }
        mk_ixpiece_put(&b, &q);
        mk_ixmarks_text(&m, (mk_ixstream_of(&s, q.text, q.n > 4096 ? 4096 : q.n), s.lc), s.n);
        if (q.page > f.pages) f.pages = q.page;
    }
    f.path = _strdup(path); f.size = 1000 + strlen(path); f.mtime = mtime; f.ver = MK_IX_TEXT_VERSION;
    if (n) f.sig = mk_ixmarks_sig(&m, &f.nsig);
    rc = mk_ix_put(x, &f, b.p, b.n);
    if (rc < 0) { free(f.path); free(f.sig); }
    free(b.p); mk_ixmarks_free(&m); mk_ixstream_free(&s);
    return rc < 0 ? -1 : f.id;
}

typedef struct { int n; char names[400]; mk_ix_hit h; } got;
static int take(void *user, mk_ix_hit *h)
{
    got *g = (got *)user;
    const char *nm = strrchr(h->f.path, '\\');
    char *at = g->names;
    size_t n = strlen(g->names);
    nm = nm ? nm + 1 : h->f.path;
    while (*at && strcmp(at, nm) < 0) { at = strchr(at, ' ') ? strchr(at, ' ') + 1 : at + strlen(at); }      /* in the order of the names: they come from several threads */
    if (n + strlen(nm) + 2 < sizeof g->names) { memmove(at + strlen(nm) + 1, at, strlen(at) + 1); memcpy(at, nm, strlen(nm)); at[strlen(nm)] = ' '; }
    if (g->n++ == 0) mk_ix_hit_take(&g->h, h);
    return 0;
}
static void ask(mk_test *t, mk_index *x, const char *q, const char *want, got *keep)
{
    got g;
    mk_ix_found s;
    char have[600], due[600];
    memset(&g, 0, sizeof g);
    MK_CHECK_INT(t, mk_ix_search(x, q, take, &g, NULL, &s), MK_OK);
    snprintf(have, sizeof have, "%s: %s", q, g.names); snprintf(due, sizeof due, "%s: %s", q, want);
    MK_CHECK_STR(t, have, due);
    MK_CHECK_INT(t, s.unread, 0);
    if (keep) *keep = g; else mk_ix_hit_free(&g.h);
}

/* ---------------------------------------------------------------------- the marks */

static uint32_t some_char(unsigned *s)
{
    static const uint32_t odd[] = { ' ', ' ', ' ', '-', '.', ',', MK_TOK_LB, MK_TOK_GAP, 0x1F600, 0x4E00 };
    unsigned k = rnd(s) % 20;
    return k < 10 ? 0xAC00 + rnd(s) % 40 * 28 : k < 14 ? 'a' + rnd(s) % 26 : k < 17 ? '0' + rnd(s) % 10 : odd[rnd(s) % (sizeof odd / sizeof odd[0])];
}

/* Whatever Ctrl+F's search finds in a text, the marks let through. */
static void t_marks(mk_test *t)
{
    unsigned s = 77;
    int round, missed = 0, spared = 0, asked = 0, found = 0;
    for (round = 0; round < 400; round++) {
        uint32_t cp[600];
        int n = 2 + (int)(rnd(&s) % 590), i, k;
        mk_ixmarks m = { NULL, 0, 0, 0 };
        unsigned char *sig;
        unsigned nsig = 0;
        mk_textpage p;
        memset(&p, 0, sizeof p);
        for (i = 0; i < n; i++) cp[i] = some_char(&s);
        p.norm = p.norm_lc = cp; p.n_norm = n;
        mk_ixmarks_text(&m, cp, n);
        sig = mk_ixmarks_sig(&m, &nsig);
        MK_CHECK(t, sig != NULL && (nsig & (nsig - 1)) == 0);
        for (k = 0; k < 30 && sig; k++) {
            char needle[200];
            size_t u = 0;
            int a = (int)(rnd(&s) % (unsigned)n), len = 1 + (int)(rnd(&s) % 9), hits, loose = rnd(&s) & 1 ? MK_FIND_LOOSE : 0;
            mk_span sp[4];
            mk_ixmarks q = { NULL, 0, 0, 0 };
            mk_norm nn;
            for (i = a; i < a + len && i < n; i++) if (!MK_IS_TOKEN(cp[i])) u += (size_t)mk_utf8_put(needle + u, k % 3 == 2 ? some_char(&s) : cp[i]);      /* every third one is made up */
            needle[u] = 0;
            if (!u || strchr(needle, '\n') || strchr(needle, '\t')) continue;
            hits = mk_text_search(&p, needle, loose, sp, 4);
            mk_norm_init(&nn);
            if (mk_norm_utf8(&nn, needle) == 0) mk_ixmarks_text(&q, nn.lc, nn.n);
            asked++;
            if (hits > 0) { found++; if (!mk_ix_may_hold(sig, nsig, &q)) missed++; }
            else if (!mk_ix_may_hold(sig, nsig, &q)) spared++;
            mk_norm_free(&nn); mk_ixmarks_free(&q);
        }
        free(sig); mk_ixmarks_free(&m);
    }
    MK_CHECK_INT(t, missed, 0);
    MK_CHECK(t, found > 3000);
    MK_CHECK(t, spared > (asked - found) / 2);
}

static void t_numbers(mk_test *t)
{
    static const unsigned long long k[] = { 0, 1, 127, 128, 16383, 16384, 0xFFFFFFFFull, 0x7FFFFFFFFFFFFFFFull, ~0ull };
    mk_ixbuf b = { NULL, 0, 0, 0 };
    mk_ixrd r;
    char *s;
    size_t i;
    for (i = 0; i < sizeof k / sizeof k[0]; i++) mk_ixbuf_num(&b, k[i]);
    mk_ixbuf_str(&b, "\xea\xb0\x80"); mk_ixbuf_str(&b, "");
    r.p = b.p; r.e = b.p + b.n; r.bad = 0;
    for (i = 0; i < sizeof k / sizeof k[0]; i++) MK_CHECK(t, mk_ixrd_num(&r) == k[i]);
    s = mk_ixrd_str(&r); MK_CHECK_STR(t, s, "\xea\xb0\x80"); free(s);
    s = mk_ixrd_str(&r); MK_CHECK_STR(t, s, ""); free(s);
    MK_CHECK(t, !r.bad && r.p == r.e);
    mk_ixrd_num(&r); MK_CHECK(t, r.bad);                                                    /* beyond the end */
    r.p = b.p; r.e = b.p + b.n - 3; r.bad = 0;
    for (i = 0; i < sizeof k / sizeof k[0]; i++) mk_ixrd_num(&r);
    s = mk_ixrd_str(&r); MK_CHECK(t, !s && r.bad); free(s);                                  /* a length that goes beyond the end */
    free(b.p);
}

static void t_under(mk_test *t)
{
    MK_CHECK(t, mk_ix_under("C:\\Docs\\a.pdf", "C:\\Docs"));
    MK_CHECK(t, mk_ix_under("c:\\docs\\a.pdf", "C:\\DOCS\\"));
    MK_CHECK(t, mk_ix_under("C:\\Docs", "C:\\Docs"));
    MK_CHECK(t, !mk_ix_under("C:\\Docs2\\a.pdf", "C:\\Docs"));
    MK_CHECK(t, mk_ix_under("D:\\a.pdf", "D:\\"));
    MK_CHECK(t, !mk_ix_under("D:\\a.pdf", "C:\\"));
    MK_CHECK(t, mk_ix_under("\\\\server\\share\\x\\a.pdf", "\\\\server\\share"));
    MK_CHECK(t, !mk_ix_under("C:\\", "C:\\Docs"));
}

/* ---------------------------------------------------------------------- the store */

static size_t slurp(const char *dir, const char *name, unsigned char **out)
{
    char p[600];
    size_t n = 0;
    mk_oserr e;
    snprintf(p, sizeof p, "%s\\%s", dir, name);
    *out = NULL;
    return mk_os_read_all(p, 64u << 20, out, &n, &e) < 0 ? 0 : n;
}
static void spit(const char *dir, const char *name, const void *d, size_t n)
{
    char p[600];
    mk_oserr e;
    snprintf(p, sizeof p, "%s\\%s", dir, name);
    mk_os_write_file_atomic(p, d, n, &e);
}
static int has(const unsigned char *b, size_t n, const void *w, size_t m)
{
    size_t i;
    for (i = 0; m && i + m <= n; i++) if (b[i] == *(const unsigned char *)w && !memcmp(b + i, w, m)) return 1;
    return 0;
}

static void t_store(mk_test *t)
{
    char dir[400], path[80], text[80];
    mk_index *x, *y = NULL;
    unsigned char *c0 = NULL, *t0 = NULL, *t1 = NULL, *b;
    size_t nc, n0, n1, n;
    void *key;
    mk_ix_sums s;
    mk_ix_stamp st;
    int i, ids[60], good;
    where(dir, sizeof dir);
    MK_CHECK_INT(t, mk_ix_open(dir, 0, &x), MK_E_IO);                                        /* nothing there */
    MK_CHECK(t, !strncmp(mk_last_error(NULL), "INDEX_NONE", 10));
    MK_CHECK_INT(t, mk_ix_exists(dir), 0);
    if (!(x = open_ix(t, dir, 1))) return;
    MK_CHECK_INT(t, mk_ix_open(dir, 1, &y), MK_E_IO);                                        /* one writer at a time */
    MK_CHECK(t, !strncmp(mk_last_error(NULL), "INDEX_BUSY", 10));
    for (i = 0; i < 60; i++) {
        bit p[2] = { { 1, 0, NULL, NULL }, { 2, 0, "\xeb\x91\x98\xec\xa7\xb8 \xec\xaa\xbd", NULL } };      /* 둘째 쪽 */
        snprintf(path, sizeof path, "C:\\x\\%02d.pdf", i); snprintf(text, sizeof text, "secret number %d of sixty", i * 1000003);
        p[0].text = text;
        ids[i] = put(x, path, p, 2, 5000 + (unsigned)i);
        MK_CHECK(t, ids[i] > 0);
    }
    memset(&st, 0, sizeof st); st.ended = 99; st.hidden = 3; st.denied = 1; strcpy(st.first_denied, "C:\\no");
    MK_CHECK_INT(t, mk_ix_stamp_put(x, &st), 0);
    MK_CHECK_INT(t, mk_ix_flush(x), 0);
    y = open_ix(t, dir, 0);                                                                  /* a reader beside the writer */
    if (y) { mk_ix_sum(y, &s); MK_CHECK_INT(t, s.files, 60); }
    n0 = slurp(dir, "text-1.dat", &t0);
    MK_CHECK(t, n0 > 60 * 40);
    for (i = 0; i < 60; i += 3) MK_CHECK_INT(t, mk_ix_drop(x, ids[i]), 0);                       /* 20 go */
    snprintf(path, sizeof path, "C:\\y\\moved.pdf");
    MK_CHECK_INT(t, mk_ix_move(x, ids[1], path), 0);
    n1 = slurp(dir, "text-1.dat", &t1);
    for (i = 0, good = 0; i + 16 <= (int)n0; i += 16) good += (size_t)i + 16 <= n1 && !memcmp(t0 + i, t1 + i, 16);
    MK_CHECK(t, good * 16 < (int)n0 * 7 / 10 && good * 16 > (int)n0 / 2);                      /* what is forgotten is overwritten, and nothing else */
    if (y) {
        MK_CHECK_INT(t, mk_ix_refresh(y), 1);
        MK_CHECK_INT(t, mk_ix_refresh(y), 0);
        mk_ix_sum(y, &s); MK_CHECK_INT(t, s.files, 40);
        MK_CHECK_INT(t, mk_ix_find(y, "c:\\Y\\MOVED.pdf"), ids[1]);
        MK_CHECK_INT(t, mk_ix_find(y, "C:\\x\\01.pdf"), 0);
        mk_ix_close(y);
    }
    mk_ix_close(x);
    free(t0); free(t1);

    if (!(x = open_ix(t, dir, 1))) return;
    mk_ix_sum(x, &s); MK_CHECK_INT(t, s.files, 40); MK_CHECK_INT(t, s.pages, 80);
    mk_ix_last(x, &st); MK_CHECK_INT(t, st.ended, 99); MK_CHECK_STR(t, st.first_denied, "C:\\no");
    MK_CHECK_INT(t, mk_ix_open_end(x), 0);
    key = mk_ix_key(x);
    for (i = 0, good = 0; i < 60; i++) {
        snprintf(text, sizeof text, "secret number %d of sixty", i * 1000003);
        b = mk_ix_text(x, ids[i], key, &n);
        if (i % 3 == 0) MK_CHECK(t, !b); else good += b && has(b, n, text, strlen(text));
        free(b);
    }
    MK_CHECK_INT(t, good, 40);
    mk_ixos_key_free(key);
    ask(t, x, "\"number 4000012 of\"", "04.pdf ", NULL);
    mk_ix_close(x);

    nc = slurp(dir, "catalog.dat", &c0);
    n0 = slurp(dir, "text-1.dat", &t0);
    MK_CHECK(t, nc > 1000);
    MK_CHECK(t, !has(c0, nc, "moved", 5) && !has(c0, nc, "x\\0", 3) && !has(t0, n0, "secret", 6));      /* neither names nor texts can be read */
    for (i = 0; i < 40; i++) {                                                               /* cut off anywhere, or one byte wrong anywhere: it opens, and gives no wrong text */
        size_t at = 16 + (nc - 17) * (size_t)i / 40;
        if (i & 1) { c0[at] ^= 0x41; spit(dir, "catalog.dat", c0, nc); c0[at] ^= 0x41; } else spit(dir, "catalog.dat", c0, at);
        if (!(x = open_ix(t, dir, 0))) continue;
        mk_ix_sum(x, &s);
        MK_CHECK(t, s.files <= 60);
        ask(t, x, "\"sixtyone\"", "", NULL);
        mk_ix_close(x);
        if ((x = open_ix(t, dir, 1)) != NULL) { bit p = { 1, 0, "written behind it", NULL }; MK_CHECK_INT(t, mk_ix_open_end(x), i & 1 || at > 16 ? mk_ix_open_end(x) : 0); MK_CHECK(t, put(x, "C:\\new.pdf", &p, 1, 1) > 0); mk_ix_close(x); }
        if ((x = open_ix(t, dir, 0)) != NULL) { ask(t, x, "\"written behind\"", "new.pdf ", NULL); mk_ix_close(x); }
        spit(dir, "text-1.dat", t0, n0);
    }
    free(c0); free(t0);
    MK_CHECK_INT(t, mk_ix_erase(dir), MK_OK);
    MK_CHECK(t, !mk_os_exists(dir, NULL, NULL));
}

/* More than half of it is of no use any more: written anew, and the same afterwards, for a reader that has the old one open as well. */
static void t_tidy(mk_test *t)
{
    char dir[400], path[80], *big;
    mk_index *x, *y;
    mk_ix_sums s;
    unsigned r = 5;
    int i, id = 0;
    size_t k, len = 3u << 20;
    where(dir, sizeof dir);
    if (!(big = (char *)malloc(len + 1)) || !(x = open_ix(t, dir, 1))) { free(big); return; }
    for (i = 0; i < 6; i++) {
        bit p[2] = { { 1, 0, "the small page", NULL }, { 2, 0, big, NULL } };
        for (k = 0; k < len && i == 0; k++) big[k] = (char)('!' + rnd(&r) % 90);
        big[len] = 0;
        snprintf(path, sizeof path, "C:\\x\\%d.pdf", i);
        id = put(x, path, p, 2, 1);
        MK_CHECK(t, id > 0);
        if (i < 4) MK_CHECK_INT(t, mk_ix_drop(x, id), 0);
        if (i == 0) { bit q = { 1, 0, "the last one stays", NULL }; put(x, "C:\\x\\small.pdf", &q, 1, 1); }      /* it ends the file, so that what goes before it is not simply cut off */
        if (i < 4) { bit q = { 1, 0, "a stop", NULL }; snprintf(path, sizeof path, "C:\\x\\stop%d.pdf", i); put(x, path, &q, 1, 1); }
    }
    for (i = 4; i < 5; i++) { snprintf(path, sizeof path, "C:\\x\\%d.pdf", i); MK_CHECK_INT(t, mk_ix_drop(x, mk_ix_find(x, path)), 0); }
    mk_ix_sum(x, &s);
    MK_CHECK(t, s.files == 6);
    y = open_ix(t, dir, 0);
    for (i = 0; i < 9; i++) {                                                                /* enough of it to be worth the while */
        bit p[1] = { { 1, 0, big, NULL } }, q = { 1, 0, "a stop", NULL };
        MK_CHECK(t, put(x, "C:\\x\\again.pdf", p, 1, 1) > 0);
        put(x, "C:\\x\\stop0.pdf", &q, 1, 1);
    }
    mk_ix_sum(x, &s); MK_CHECK(t, s.dead > 16u << 20);
    MK_CHECK_INT(t, mk_ix_tidy(x), 0);
    mk_ix_sum(x, &s); MK_CHECK_INT(t, s.dead, 0); MK_CHECK_INT(t, s.files, 7);
    ask(t, x, "\"last one\"", "small.pdf ", NULL);
    if (y) { MK_CHECK_INT(t, mk_ix_refresh(y), 1); ask(t, y, "\"small page\"", "5.pdf ", NULL); mk_ix_close(y); }
    MK_CHECK_INT(t, mk_ix_tidy(x), 0);                                                         /* nothing to do */
    mk_ix_close(x);
    if ((x = open_ix(t, dir, 0)) != NULL) { mk_ix_sum(x, &s); MK_CHECK_INT(t, s.files, 7); ask(t, x, "\"a stop\"", "stop0.pdf stop1.pdf stop2.pdf stop3.pdf ", NULL); mk_ix_close(x); }
    free(big);
    MK_CHECK_INT(t, mk_ix_erase(dir), MK_OK);
}

/* ---------------------------------------------------------------------- the query */

static void t_query(mk_test *t)
{
    static const bit a[] = { { 0, MK_IXP_ASIDE, "Standard Contract", NULL }, { 1, 0, "Service agree\nment of 12 March", NULL }, { 2, 0, "the number 900101-1****** is in it", "9001011234568" }, { 2, MK_IXP_ASIDE, "agreement? see note", NULL } },
                     b[] = { { 1, 0, "agreement, agreement and agreement", NULL }, { 3, 0, "service here", NULL }, { 3, MK_IXP_OVER, "service there", NULL } },
                     c[] = { { 1, MK_IXP_LOOSE | MK_IXP_PICTURE, "ag reement 0 1 0-2345 6789", NULL }, { 1, MK_IXP_LOOSE | MK_IXP_PICTURE, "agreement 010-2345-6789", NULL } };
    char dir[400];
    mk_index *x;
    got g;
    mk_ix_found s;
    where(dir, sizeof dir);
    if (!(x = open_ix(t, dir, 1))) return;
    put(x, "C:\\d\\a.pdf", a, 4, 30); put(x, "C:\\d\\b.pdf", b, 3, 20); put(x, "C:\\d\\Agreement-2020.pdf", c, 2, 10); put(x, "C:\\d\\locked.pdf", NULL, 0, 5);
    ask(t, x, "agreement", "Agreement-2020.pdf a.pdf b.pdf ", NULL);
    ask(t, x, "agreement service", "a.pdf b.pdf ", NULL);                                    /* both words, on any page */
    ask(t, x, "\"service agreement\"", "a.pdf ", &g);                                         /* the phrase, over a line break */
    MK_CHECK_INT(t, g.h.page, 1); MK_CHECK_INT(t, g.h.hits, 1); MK_CHECK_STR(t, g.h.found, "Service agreement"); MK_CHECK_STR(t, g.h.around, "Service agree ment of 12 March");
    MK_CHECK_INT(t, g.h.from, 0); MK_CHECK_INT(t, g.h.to, 18);
    mk_ix_hit_free(&g.h);
    ask(t, x, "2020 agreement", "Agreement-2020.pdf ", NULL);                                          /* a word in the name of the file */
    ask(t, x, "locked", "locked.pdf ", &g);
    MK_CHECK(t, g.h.page == 0 && !g.h.found && !g.h.n_pages); mk_ix_hit_free(&g.h);
    ask(t, x, "standard", "a.pdf ", &g); MK_CHECK_INT(t, g.h.aside, 1); MK_CHECK_INT(t, g.h.page, 0); mk_ix_hit_free(&g.h);
    ask(t, x, "note", "a.pdf ", &g); MK_CHECK(t, g.h.aside && g.h.page == 2 && g.h.n_pages == 1 && g.h.pages[0] == -2); mk_ix_hit_free(&g.h);
    ask(t, x, "service", "a.pdf b.pdf ", NULL);
    ask(t, x, "\"service there\"", "b.pdf ", &g); MK_CHECK(t, !g.h.aside && g.h.page == 3); mk_ix_hit_free(&g.h);
    ask(t, x, "01023456789", "Agreement-2020.pdf ", &g); MK_CHECK_INT(t, g.h.hits, 1); mk_ix_hit_free(&g.h);      /* two readings of one page: there once */
    ask(t, x, "900101-1234568", "a.pdf ", &g);
    MK_CHECK_STR(t, g.h.found, "900101-1234568"); MK_CHECK(t, g.h.around && strstr(g.h.around, "900101-1******") && !strstr(g.h.around, "234568")); mk_ix_hit_free(&g.h);
    ask(t, x, "9001011234568", "a.pdf ", NULL);
    ask(t, x, "900101 1234568 note", "a.pdf ", NULL);
    ask(t, x, "900101 - 1234568", "a.pdf ", NULL);
    ask(t, x, "010 2345 6789", "Agreement-2020.pdf ", NULL);                                  /* a number that is typed with spaces is one word */
    ask(t, x, "010 2345 agreement", "Agreement-2020.pdf ", NULL);
    ask(t, x, "9001011234569", "", NULL);
    ask(t, x, "234568", "", NULL);
    ask(t, x, "\xef\xbc\xa1\xef\xbd\x87\xef\xbd\x92\xef\xbd\x85\xef\xbd\x85\xef\xbd\x8d\xef\xbd\x85\xef\xbd\x8e\xef\xbd\x94", "Agreement-2020.pdf a.pdf b.pdf ", NULL);      /* full width */
    MK_CHECK_INT(t, mk_ix_search(x, "  \t ", take, &g, NULL, &s), MK_E_ARG);
    MK_CHECK_INT(t, mk_ix_search(x, "\"\" \"", take, &g, NULL, &s), MK_E_ARG);
    MK_CHECK_INT(t, mk_ix_search(x, "a b c d e f g h i j k l m n o p q", take, &g, NULL, &s), MK_E_ARG);
    mk_ix_close(x);
    MK_CHECK_INT(t, mk_ix_erase(dir), MK_OK);
}

static void t_folders(mk_test *t)
{
    static const bit k = { 1, 0, "text", NULL };
    char dir[400], root[400], p[500];
    mk_index *x;
    mk_oserr e;
    where(dir, sizeof dir); where(root, sizeof root);
    snprintf(p, sizeof p, "%s\\in\\deep", root);
    MK_CHECK_INT(t, mk_os_make_dirs(p, &e), 0);
    if (!(x = open_ix(t, dir, 1))) return;
    MK_CHECK_INT(t, mk_ix_folder_add(x, p, 0), 1);
    MK_CHECK_INT(t, mk_ix_folder_add(x, p, 1), 0);
    MK_CHECK_INT(t, mk_ix_folder_at(x, 0)->ocr, 1);
    MK_CHECK_INT(t, mk_ix_folder_add(x, root, 0), 1);                                         /* takes the one in it */
    MK_CHECK_INT(t, mk_ix_folders(x), 1);
    MK_CHECK_INT(t, mk_ix_folder_add(x, p, 0), 2);
    MK_CHECK_INT(t, mk_ix_folder_add(x, "C:\\meok no such folder", 0), -1);
    snprintf(p, sizeof p, "%s\\in\\a.pdf", root); put(x, p, &k, 1, 1);
    put(x, "C:\\elsewhere\\a.pdf", &k, 1, 1);
    snprintf(p, sizeof p, "%s\\", root);
    MK_CHECK_INT(t, mk_ix_folder_remove(x, p), 1);
    MK_CHECK_INT(t, mk_ix_folder_remove(x, p), -1);
    MK_CHECK_INT(t, mk_ix_folders(x), 0);
    ask(t, x, "text", "a.pdf ", NULL);
    mk_ix_close(x);
    MK_CHECK_INT(t, mk_ix_erase(dir), MK_OK);
    snprintf(p, sizeof p, "%s\\in\\deep", root); mk_os_rmdir(p);
    snprintf(p, sizeof p, "%s\\in", root); mk_os_rmdir(p); mk_os_rmdir(root);
}

const mk_test_case mk_tests_index[] = {
    { "index.marks", t_marks },
    { "index.numbers", t_numbers },
    { "index.under", t_under },
    { "index.store", t_store },
    { "index.tidy", t_tidy },
    { "index.query", t_query },
    { "index.folders", t_folders },
    { NULL, NULL }
};
