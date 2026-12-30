/* mk_cmd_pages.c: the CLI commands pages, merge, split and interleave (design 4.7, WP-1.9).
 *
 *   pages <in> -o <out> [--order R] [--delete R] [--rotate R:DEG[;R:DEG...]] [--insert SRC[:R][@POS]]...
 *                       [--bookmarks keep|by-file|none] [--overwrite] [--password P] [--insert-password P]
 *   merge -o <out> a.pdf b.pdf[:R] ... [--bookmarks keep|by-file|none] [--overwrite] [--password P]
 *   split <in> (--every N | --at "5,10" | --by-bookmark L) [--pattern "out_%03d.pdf"] [--overwrite] [--password P]
 *   interleave odd.pdf even.pdf -o <out> [--even-reversed] [--overwrite] [--password P]
 *
 * R is a list of 1-based pages: "3,1,2,5-9", "9-5" (backwards), "13-" (to the end). The steps of `pages` run in the order of the
 * usage line, each on the list the one before it left: --order builds the list (default: every page once; a page named twice
 * becomes two independent pages), --delete removes positions, --rotate turns positions, --insert adds pages at a position of the
 * list as it stands (SRC is a PDF, a picture, or blank[:COUNT]; @POS is the position the first inserted page will have, default
 * the end). Every command opens its inputs, builds one plan, applies it in one journal operation (mk_pages_apply) and saves through
 * mk_save (design 4.6). Output: the envelope {"schema":1,"ok":..,"command":..}; exit codes as 4.7: 1 usage, 2 an input cannot be
 * opened, 3 the operation failed, 4 the saved copy failed validation. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_priv.h"

/* ---------------------------------------------------------------- argument parsing (options may repeat) */

typedef struct { const char *name; int has_value; const char *val[16]; int nval; } popt;

static int parse(mk_cli *cli, int argc, char **argv, popt *o, int no, const char **pos, int maxpos, int *npos, const char *usage)
{
    int i, k;
    *npos = 0;
    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (a[0] == '-' && a[1] != '\0' && !(a[1] >= '0' && a[1] <= '9')) {
            for (k = 0; k < no && strcmp(o[k].name, a) != 0; k++) { }
            if (k == no) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "unknown option '%s'. usage: %s", a, usage);
            if (o[k].has_value) {
                if (i + 1 >= argc) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "option '%s' needs a value. usage: %s", a, usage);
                if (o[k].nval == 16) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "option '%s' was given too often", a);
                o[k].val[o[k].nval++] = argv[++i];
            } else o[k].nval++;
        } else {
            if (*npos >= maxpos) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "unexpected argument '%s'. usage: %s", a, usage);
            pos[(*npos)++] = a;
        }
    }
    return 0;
}

static popt *opt(popt *o, int no, const char *name)
{
    int i;
    for (i = 0; i < no; i++) if (strcmp(o[i].name, name) == 0) return &o[i];
    return NULL;
}
#define SEEN(o, no, n) (opt((o), (no), (n))->nval > 0)
#define VAL(o, no, n)  (opt((o), (no), (n))->nval > 0 ? opt((o), (no), (n))->val[0] : NULL)

static int fail_from_error(mk_cli *cli, int exit_code, const char *err)
{
    char code[48];
    const char *msg = strstr(err, ": ");
    size_t n = msg ? (size_t)(msg - err) : 0;
    if (!msg || n == 0 || n >= sizeof code) return mk_cli_fail(cli, exit_code, "INTERNAL", "%s", err);
    memcpy(code, err, n);
    code[n] = '\0';
    if (mk_error_text_ko(code)) snprintf(cli->message_ko, sizeof cli->message_ko, "%s", mk_error_text_ko(code));
    return mk_cli_fail(cli, exit_code, code, "%s", msg + 2);
}

/* The exit code for a failure that mk_last_error() describes: bad page numbers are a usage error, the rest an operation failure. */
static int fail_session(mk_cli *cli, mk_session *s, mk_status st)
{
    const char *e = mk_last_error(s);
    int code = strncmp(e, "PAGE_RANGE: ", 12) == 0 || strncmp(e, "USAGE: ", 7) == 0 ? MK_EXIT_USAGE : st == MK_E_VERIFY_FAILED ? MK_EXIT_VERIFY : MK_EXIT_FAILED;
    return fail_from_error(cli, code, e);
}

static int open_main(mk_cli *cli, const char *path, const char *pw, mk_session **s)
{
    if (mk_open(path, pw, s) != MK_OK) return fail_from_error(cli, MK_EXIT_OPEN, mk_last_error(NULL));
    return 0;
}

/* ---------------------------------------------------------------- page lists */

typedef struct { int *v; int n, cap; } ilist;

static int ilist_push(ilist *l, int x)
{
    if (l->n == l->cap) {
        int nc = l->cap ? l->cap * 2 : 64;
        int *nv = (int *)realloc(l->v, (size_t)nc * sizeof *nv);
        if (!nv) return -1;
        l->v = nv;
        l->cap = nc;
    }
    l->v[l->n++] = x;
    return 0;
}

/* "3,1,2,5-9" "9-5" "13-" into 1-based numbers in order. Returns 0, or -1 with the offending piece in bad. Numbers outside
 * 1..npages are a range error (-2). */
static int parse_range(const char *spec, int npages, ilist *out, char *bad, size_t badcap)
{
    const char *p = spec;
    while (*p == ' ') p++;
    if (!*p) { snprintf(bad, badcap, "(empty)"); return -1; }
    while (*p) {
        char *end;
        long a, b;
        while (*p == ' ') p++;
        a = strtol(p, &end, 10);
        if (end == p || a < 1) { snprintf(bad, badcap, "%.20s", p); return -1; }
        b = a;
        p = end;
        if (*p == '-') {
            p++;
            if (*p == ',' || *p == '\0' || *p == ' ') b = npages;
            else { b = strtol(p, &end, 10); if (end == p || b < 1) { snprintf(bad, badcap, "%ld-%.20s", a, p); return -1; } p = end; }
        }
        if (a > npages || b > npages) { snprintf(bad, badcap, "%ld", a > npages ? a : b); return -2; }
        if (a <= b) { for (; a <= b; a++) if (ilist_push(out, (int)a) != 0) return -1; }
        else for (; a >= b; a--) if (ilist_push(out, (int)a) != 0) return -1;
        while (*p == ' ') p++;
        if (*p == ',') p++; else if (*p) { snprintf(bad, badcap, "%.20s", p); return -1; }
    }
    return 0;
}

static int range_failure(mk_cli *cli, const char *what, const char *spec, int rc, const char *bad, int npages)
{
    if (rc == -2) return mk_cli_fail(cli, MK_EXIT_USAGE, "PAGE_RANGE", "%s '%s': page %s does not exist (the document has %d pages)", what, spec, bad, npages);
    return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "%s '%s' is not a page list such as 3,1,2,5-9 (problem near '%s')", what, spec, bad);
}

typedef struct { mk_plan_entry *e; int n, cap; } plan;

/* A gap of count empty entries at position at (-1: at the end), NULL when there is no memory. All at once (1.1): page by page, each step moved everything behind it. */
static mk_plan_entry *plan_insert(plan *p, int at, int count)
{
    if (p->n + count >= p->cap) {
        int nc = 2 * (p->n + count) + 64;
        mk_plan_entry *ne = (mk_plan_entry *)realloc(p->e, (size_t)nc * sizeof *ne);
        if (!ne) return NULL;
        p->e = ne;
        p->cap = nc;
    }
    if (at < 0 || at > p->n) at = p->n;
    memmove(p->e + at + count, p->e + at, (size_t)(p->n - at) * sizeof *p->e);
    memset(p->e + at, 0, (size_t)count * sizeof *p->e);
    p->n += count;
    return p->e + at;
}

/* "PATH[:R]" -> path (in buf) and range (pointer into buf, or NULL). A trailing :R counts only when it is digits, commas and
 * hyphens and the path before it is longer than a drive letter, so C:\x.pdf and C:\x.pdf:1-3 both work. */
static const char *split_range(char *buf, size_t cap, const char *arg)
{
    char *c;
    const char *q;
    snprintf(buf, cap, "%s", arg);
    c = strrchr(buf, ':');
    if (!c || c == buf || c - buf < 2 || !c[1]) return NULL;
    for (q = c + 1; *q; q++) if (!((*q >= '0' && *q <= '9') || *q == ',' || *q == '-')) return NULL;
    *c = '\0';
    return c + 1;
}

static void describe_plan(mk_json_out *j, const plan *p)
{
    int i;
    char b[48];
    mk_json_key(j, "plan");
    mk_json_begin_array(j);
    for (i = 0; i < p->n && i < 2000; i++) {
        const mk_plan_entry *e = &p->e[i];
        int k = e->blank ? snprintf(b, sizeof b, "blank") : e->src ? snprintf(b, sizeof b, "s%d:%d", e->src, e->page + 1) : snprintf(b, sizeof b, "%d", e->page + 1);
        if (e->rotate) snprintf(b + k, sizeof b - (size_t)k, "r%d", ((e->rotate % 360) + 360) % 360);
        mk_json_str(j, b);
    }
    mk_json_end_array(j);
    mk_json_kbool(j, "plan_truncated", p->n > 2000);
}

static int parse_bookmarks(mk_cli *cli, popt *o, int no, int *flags)
{
    const char *v = VAL(o, no, "--bookmarks");
    *flags = MK_PAGES_BM_KEEP;
    if (!v) return 0;
    if (strcmp(v, "keep") == 0) *flags = MK_PAGES_BM_KEEP;
    else if (strcmp(v, "by-file") == 0) *flags = MK_PAGES_BM_BYFILE;
    else if (strcmp(v, "none") == 0) *flags = MK_PAGES_BM_NONE;
    else return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--bookmarks takes keep, by-file or none");
    return 0;
}

/* Applies the plan to s, saves to target and writes the result document. */
static int apply_and_save(mk_cli *cli, mk_session *s, plan *p, int flags, int overwrite, const char *target, const char *cmd, const char *in_name,
                          int pages_in)
{
    mk_save_opts so;
    mk_json_out rep, *j = &cli->out;
    mk_status st;
    int rc;
    double t0 = mk_os_now_ms(), t1;
    st = mk_pages_apply(s, p->e, p->n, flags, NULL);
    t1 = mk_os_now_ms();
    if (st != MK_OK) return fail_session(cli, s, st);
    mk_save_opts_init(&so);
    so.allow_overwrite = overwrite;
    mk_json_init(&rep);
    st = mk_save(s, target, &so, &rep, NULL);
    if (st != MK_OK) { mk_json_free(&rep); return fail_session(cli, s, st); }
    mk_cli_begin_ok(cli, cmd);
    mk_json_kstr(j, "file", in_name);
    mk_json_kstr(j, "output", target);
    mk_json_kint(j, "pages_in", pages_in);
    mk_json_kint(j, "pages_out", p->n);
    mk_json_knum(j, "apply_ms", t1 - t0);
    describe_plan(j, p);
    mk_json_key(j, "save");
    mk_json_raw(j, mk_json_cstr(&rep));
    mk_json_end_object(j);
    rc = MK_EXIT_OK;
    mk_json_free(&rep);
    return rc;
}

/* ---------------------------------------------------------------- pages */

int mk_cmd_pages(mk_cli *cli, int argc, char **argv)
{
    static const char *usage = "pages <in> -o <out> [--order R] [--delete R] [--rotate R:DEG[;R:DEG]] [--insert SRC[:R][@POS]]... "
                               "[--bookmarks keep|by-file|none] [--overwrite] [--password P] [--insert-password P]";
    popt o[] = { { "-o", 1, {0}, 0 }, { "--order", 1, {0}, 0 }, { "--delete", 1, {0}, 0 }, { "--rotate", 1, {0}, 0 }, { "--insert", 1, {0}, 0 },
                 { "--bookmarks", 1, {0}, 0 }, { "--overwrite", 0, {0}, 0 }, { "--password", 1, {0}, 0 }, { "--insert-password", 1, {0}, 0 } };
    const int no = (int)(sizeof o / sizeof o[0]);
    const char *pos[1];
    int npos, rc, flags, i, j, n0;
    mk_session *s = NULL;
    plan p = { NULL, 0, 0 };
    mk_plan_entry *e;
    ilist l = { NULL, 0, 0 };
    char bad[64];

    if ((rc = parse(cli, argc, argv, o, no, pos, 1, &npos, usage)) != 0) return rc;
    if (npos != 1 || !SEEN(o, no, "-o")) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "usage: %s", usage);
    if ((rc = parse_bookmarks(cli, o, no, &flags)) != 0) return rc;
    if ((rc = open_main(cli, pos[0], VAL(o, no, "--password"), &s)) != 0) return rc;
    n0 = mk_page_count(s);

    /* --order (or every page once) */
    if (SEEN(o, no, "--order")) {
        int r = parse_range(VAL(o, no, "--order"), n0, &l, bad, sizeof bad);
        if (r != 0) { rc = range_failure(cli, "--order", VAL(o, no, "--order"), r, bad, n0); goto done; }
        if (!(e = plan_insert(&p, -1, l.n))) goto oom;
        for (i = 0; i < l.n; i++) e[i].page = l.v[i] - 1;
    } else {
        if (!(e = plan_insert(&p, -1, n0))) goto oom;
        for (i = 0; i < n0; i++) e[i].page = i;
    }

    /* --delete: positions of the list so far */
    if (SEEN(o, no, "--delete")) {
        unsigned char *gone = (unsigned char *)calloc((size_t)p.n + 1, 1);
        int r, w = 0;
        l.n = 0;
        r = gone ? parse_range(VAL(o, no, "--delete"), p.n, &l, bad, sizeof bad) : -1;
        if (r != 0) { free(gone); rc = gone ? range_failure(cli, "--delete", VAL(o, no, "--delete"), r, bad, p.n) : mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory"); goto done; }
        for (i = 0; i < l.n; i++) gone[l.v[i] - 1] = 1;
        for (i = 0; i < p.n; i++) if (!gone[i]) p.e[w++] = p.e[i];
        p.n = w;
        free(gone);
        if (p.n == 0) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "PAGE_RANGE", "--delete would remove every page; a document needs at least one"); goto done; }
    }

    /* --rotate "1-3:90;7:-90" */
    if (SEEN(o, no, "--rotate")) {
        char buf[8192], *group, *save = NULL;
        if (strlen(VAL(o, no, "--rotate")) >= sizeof buf) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "the --rotate list is too long"); goto done; }
        snprintf(buf, sizeof buf, "%s", VAL(o, no, "--rotate"));
        for (group = strtok_s(buf, ";", &save); group; group = strtok_s(NULL, ";", &save)) {
            char *colon = strrchr(group, ':');
            long deg;
            char *end;
            int r;
            if (!colon) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--rotate takes PAGES:DEGREES such as 1-3:90 (got '%s')", group); goto done; }
            *colon = '\0';
            deg = strtol(colon + 1, &end, 10);
            if (*end || deg % 90 != 0 || deg == 0) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--rotate degrees must be 90, 180, 270 or -90 (got '%s')", colon + 1); goto done; }
            l.n = 0;
            r = parse_range(group, p.n, &l, bad, sizeof bad);
            if (r != 0) { rc = range_failure(cli, "--rotate", group, r, bad, p.n); goto done; }
            for (i = 0; i < l.n; i++) p.e[l.v[i] - 1].rotate += (int)deg;
        }
    }

    /* --insert "b.pdf:1-2@5", "photo.jpg@3", "blank:2@4" */
    for (j = 0; j < opt(o, no, "--insert")->nval; j++) {
        char spec[2200], file[2200], *at, *q;
        const char *range;
        int at_pos = p.n + 1, src = 0;
        if (strlen(opt(o, no, "--insert")->val[j]) >= sizeof spec) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "the --insert item is too long"); goto done; }
        snprintf(spec, sizeof spec, "%s", opt(o, no, "--insert")->val[j]);
        at = strrchr(spec, '@');
        if (at) {
            long v;
            char *end;
            if (strcmp(at + 1, "end") == 0) v = p.n + 1; else { v = strtol(at + 1, &end, 10); if (end == at + 1 || *end) v = -1; }
            if (v >= 1 && v <= p.n + 1) { at_pos = (int)v; *at = '\0'; }
            else if (at[1] && strspn(at + 1, "0123456789") == strlen(at + 1)) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "PAGE_RANGE", "--insert '%s': position %s is outside 1..%d", opt(o, no, "--insert")->val[j], at + 1, p.n + 1); goto done; }
        }
        range = split_range(file, sizeof file, spec);
        q = file;
        if (strcmp(q, "blank") == 0) {
            long cnt = 1;
            if (range) { char *end; cnt = strtol(range, &end, 10); if (*end || cnt < 1 || cnt > 1000) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--insert blank:COUNT takes 1..1000"); goto done; } }
            if (!(e = plan_insert(&p, at_pos - 1, (int)cnt))) goto oom;
            for (i = 0; i < cnt; i++) e[i].blank = 1;
            continue;
        }
        if (mk_pages_attach(s, file, VAL(o, no, "--insert-password"), &src) != MK_OK) { rc = fail_from_error(cli, MK_EXIT_OPEN, mk_last_error(s)); goto done; }
        l.n = 0;
        if (range) {
            int r = parse_range(range, mk_pages_source_pages(s, src), &l, bad, sizeof bad);
            if (r != 0) { rc = range_failure(cli, "--insert pages of", file, r, bad, mk_pages_source_pages(s, src)); goto done; }
        } else for (i = 1; i <= mk_pages_source_pages(s, src); i++) ilist_push(&l, i);
        if (!(e = plan_insert(&p, at_pos - 1, l.n))) goto oom;
        for (i = 0; i < l.n; i++) { e[i].src = src; e[i].page = l.v[i] - 1; }
    }

    rc = apply_and_save(cli, s, &p, flags, SEEN(o, no, "--overwrite"), VAL(o, no, "-o"), "pages", pos[0], n0);
    goto done;
oom:
    rc = mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory");
done:
    free(p.e);
    free(l.v);
    mk_close(s);
    return rc;
}

/* ---------------------------------------------------------------- merge and interleave */

/* Opens inputs[0] as the session and adds the others, then builds the plan from their ranges. */
int mk_cmd_merge(mk_cli *cli, int argc, char **argv)
{
    static const char *usage = "merge -o <out> a.pdf b.pdf[:R] ... [--bookmarks keep|by-file|none] [--overwrite] [--password P]";
    popt o[] = { { "-o", 1, {0}, 0 }, { "--bookmarks", 1, {0}, 0 }, { "--overwrite", 0, {0}, 0 }, { "--password", 1, {0}, 0 } };
    const int no = (int)(sizeof o / sizeof o[0]);
    const char *pos[32];
    int npos, rc, flags, k, i, first_n = 0;
    mk_session *s = NULL;
    plan p = { NULL, 0, 0 };
    mk_plan_entry *e;
    ilist l = { NULL, 0, 0 };
    char path[2200], bad[64];

    if ((rc = parse(cli, argc, argv, o, no, pos, 32, &npos, usage)) != 0) return rc;
    if (npos < 2 || !SEEN(o, no, "-o")) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "merge needs an output and at least two inputs. usage: %s", usage);
    if ((rc = parse_bookmarks(cli, o, no, &flags)) != 0) return rc;
    for (k = 0; k < npos; k++) {
        const char *range = split_range(path, sizeof path, pos[k]);
        int src = 0, pages;
        if (k == 0) { if ((rc = open_main(cli, path, VAL(o, no, "--password"), &s)) != 0) goto done; }
        else if (mk_pages_attach(s, path, VAL(o, no, "--password"), &src) != MK_OK) { rc = fail_from_error(cli, MK_EXIT_OPEN, mk_last_error(s)); goto done; }
        pages = mk_pages_source_pages(s, src);
        l.n = 0;
        if (range) {
            int r = parse_range(range, pages, &l, bad, sizeof bad);
            if (r != 0) { rc = range_failure(cli, "page list of", path, r, bad, pages); goto done; }
        } else for (i = 1; i <= pages; i++) ilist_push(&l, i);
        if (!(e = plan_insert(&p, -1, l.n))) { rc = mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory"); goto done; }
        for (i = 0; i < l.n; i++) { e[i].src = src; e[i].page = l.v[i] - 1; }
        if (k == 0) first_n = pages;
    }
    split_range(path, sizeof path, pos[0]);
    rc = apply_and_save(cli, s, &p, flags, SEEN(o, no, "--overwrite"), VAL(o, no, "-o"), "merge", path, first_n);
done:
    free(p.e);
    free(l.v);
    mk_close(s);
    return rc;
}

int mk_cmd_interleave(mk_cli *cli, int argc, char **argv)
{
    static const char *usage = "interleave odd.pdf even.pdf -o <out> [--even-reversed] [--overwrite] [--password P]";
    popt o[] = { { "-o", 1, {0}, 0 }, { "--even-reversed", 0, {0}, 0 }, { "--overwrite", 0, {0}, 0 }, { "--password", 1, {0}, 0 } };
    const int no = (int)(sizeof o / sizeof o[0]);
    const char *pos[2];
    int npos, rc, na, nb, i, src = 0, rev;
    mk_session *s = NULL;
    plan p = { NULL, 0, 0 };
    mk_plan_entry *e;

    if ((rc = parse(cli, argc, argv, o, no, pos, 2, &npos, usage)) != 0) return rc;
    if (npos != 2 || !SEEN(o, no, "-o")) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "usage: %s", usage);
    rev = SEEN(o, no, "--even-reversed");
    if ((rc = open_main(cli, pos[0], VAL(o, no, "--password"), &s)) != 0) return rc;
    if (mk_pages_attach(s, pos[1], VAL(o, no, "--password"), &src) != MK_OK) { rc = fail_from_error(cli, MK_EXIT_OPEN, mk_last_error(s)); goto done; }
    na = mk_pages_source_pages(s, 0);
    nb = mk_pages_source_pages(s, src);
    if (nb != na && nb != na - 1) {
        rc = mk_cli_fail(cli, MK_EXIT_FAILED, "PAGE_COUNT_MISMATCH", "The odd-page file has %d pages and the even-page file %d; the even file must have the same number "
                         "or one page fewer.", na, nb);
        goto done;
    }
    for (i = 0; i < na; i++) {
        if (!(e = plan_insert(&p, -1, 1))) goto oom;
        e->page = i;
        if (i < nb) { if (!(e = plan_insert(&p, -1, 1))) goto oom; e->src = src; e->page = rev ? nb - 1 - i : i; }
    }
    rc = apply_and_save(cli, s, &p, MK_PAGES_BM_KEEP, SEEN(o, no, "--overwrite"), VAL(o, no, "-o"), "interleave", pos[0], na);
    goto done;
oom:
    rc = mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory");
done:
    free(p.e);
    mk_close(s);
    return rc;
}

/* ---------------------------------------------------------------- split */

/* Writes the file name of part number idx from a pattern with one %d (also %03d, %3d) and %% for a percent sign. */
static int format_pattern(const char *pat, int idx, char *out, size_t cap)
{
    size_t n = 0;
    const char *p;
    for (p = pat; *p; p++) {
        if (*p != '%') { if (n + 1 >= cap) return -1; out[n++] = *p; continue; }
        p++;
        if (*p == '%') { if (n + 1 >= cap) return -1; out[n++] = '%'; continue; }
        {
            int zero = *p == '0', width = 0;
            char num[32];
            int len;
            if (zero) p++;
            while (*p >= '0' && *p <= '9') width = width * 10 + (*p++ - '0');
            if (*p != 'd' || width > 12) return -1;
            len = snprintf(num, sizeof num, "%d", idx);
            while (width > len && n + 1 < cap) { out[n++] = zero ? '0' : ' '; width--; }
            if (n + (size_t)len >= cap) return -1;
            memcpy(out + n, num, (size_t)len);
            n += (size_t)len;
        }
    }
    if (n >= cap) return -1;
    out[n] = '\0';
    return 0;
}

static int count_conversions(const char *pat)
{
    int c = 0;
    const char *p;
    for (p = pat; *p; p++) if (*p == '%') { if (p[1] == '%') p++; else c++; }
    return c;
}

typedef struct { mk_json_out *parts; const mk_part *part; int made; } split_list;

static void split_done(void *arg, int k, mk_json_out *report)
{
    split_list *l = (split_list *)arg;
    const mk_part *p = &l->part[k];
    mk_jv *r = mk_json_parse(mk_json_cstr(report), report->len, NULL, 0);
    l->made++;
    mk_json_begin_object(l->parts);
    mk_json_kstr(l->parts, "file", p->target);
    mk_json_kint(l->parts, "first", p->first + 1);
    mk_json_kint(l->parts, "last", p->last + 1);
    mk_json_kint(l->parts, "pages", p->last - p->first + 1);
    if (r) { mk_json_kint(l->parts, "bytes", (long long)mk_jv_num(mk_jv_get(r, "bytes"))); mk_jv_free(r); }
    mk_json_end_object(l->parts);
}

int mk_cmd_split(mk_cli *cli, int argc, char **argv)
{
    static const char *usage = "split <in> (--every N | --at \"5,10\" | --by-bookmark LEVEL) [--pattern \"out_%03d.pdf\"] [--overwrite] [--password P]";
    popt o[] = { { "--every", 1, {0}, 0 }, { "--at", 1, {0}, 0 }, { "--by-bookmark", 1, {0}, 0 }, { "--pattern", 1, {0}, 0 },
                 { "--overwrite", 0, {0}, 0 }, { "--password", 1, {0}, 0 } };
    const int no = (int)(sizeof o / sizeof o[0]);
    const char *pos[1];
    int npos, rc, n, modes, i, k, nparts = 0, overwrite;
    mk_session *s = NULL;
    ilist starts = { NULL, 0, 0 }, pg = { NULL, 0, 0 };
    char pattern[2300], bad[64];
    char (*names)[2300] = NULL;
    mk_json_out *j = &cli->out;
    mk_json_out parts;
    mk_save_opts so;
    long long v;
    mk_part *part = NULL;
    split_list list = { &parts, NULL, 0 };
    mk_status st;

    mk_json_init(&parts);
    if ((rc = parse(cli, argc, argv, o, no, pos, 1, &npos, usage)) != 0) goto out;
    modes = SEEN(o, no, "--every") + SEEN(o, no, "--at") + SEEN(o, no, "--by-bookmark");
    if (npos != 1 || modes != 1) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "give exactly one of --every, --at, --by-bookmark. usage: %s", usage); goto out; }
    if ((rc = open_main(cli, pos[0], VAL(o, no, "--password"), &s)) != 0) goto out;
    n = mk_page_count(s);
    overwrite = SEEN(o, no, "--overwrite");

    /* the first page of every part (0-based) */
    ilist_push(&starts, 0);
    if (SEEN(o, no, "--every")) {
        char *end;
        v = strtoll(VAL(o, no, "--every"), &end, 10);
        if (*end || v < 1 || v > n) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--every takes a number from 1 to %d", n); goto out; }
        for (i = (int)v; i < n; i += (int)v) ilist_push(&starts, i);
    } else if (SEEN(o, no, "--at")) {
        int r = parse_range(VAL(o, no, "--at"), n, &pg, bad, sizeof bad);
        if (r != 0) { rc = range_failure(cli, "--at", VAL(o, no, "--at"), r, bad, n); goto out; }
        for (i = 0; i < pg.n; i++) ilist_push(&starts, pg.v[i] - 1);
    } else {
        char *end;
        int cnt;
        v = strtoll(VAL(o, no, "--by-bookmark"), &end, 10);
        if (*end || v < 1 || v > 32) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--by-bookmark takes a bookmark level from 1 to 32"); goto out; }
        pg.v = (int *)malloc((size_t)(n + 1) * sizeof(int));
        cnt = pg.v ? mk_pages_outline_starts(s, (int)v, pg.v, n + 1) : -1;
        if (cnt < 0) { rc = mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory"); goto out; }
        if (cnt == 0) { rc = mk_cli_fail(cli, MK_EXIT_FAILED, "NO_BOOKMARKS", "The document has no bookmarks at level %lld, so there is nothing to split by.", v); goto out; }
        for (i = 0; i < cnt; i++) ilist_push(&starts, pg.v[i]);
    }
    {   /* sort, drop duplicates */
        int w = 0;
        for (i = 1; i < starts.n; i++) { int x = starts.v[i], m = i; while (m > 0 && starts.v[m - 1] > x) { starts.v[m] = starts.v[m - 1]; m--; } starts.v[m] = x; }
        for (i = 0; i < starts.n; i++) if (w == 0 || starts.v[w - 1] != starts.v[i]) starts.v[w++] = starts.v[i];
        starts.n = w;
    }
    nparts = starts.n;

    /* names: from the pattern, checked before anything is written */
    if (SEEN(o, no, "--pattern")) snprintf(pattern, sizeof pattern, "%s", VAL(o, no, "--pattern"));
    else {
        char stem[2200], *c, *d;
        snprintf(stem, sizeof stem, "%s", s->path ? s->path : "split");
        d = stem;
        for (c = stem; *c; c++) if (*c == '.') d = c; else if (*c == '\\' || *c == '/') d = stem;
        if (d != stem) *d = '\0';
        { size_t m = 0, q; for (q = 0; stem[q] && m + 3 < sizeof pattern; q++) { if (stem[q] == '%') pattern[m++] = '%'; pattern[m++] = stem[q]; } pattern[m] = '\0'; }
        strncat(pattern, "_%03d.pdf", sizeof pattern - strlen(pattern) - 1);
    }
    if (count_conversions(pattern) != 1 && nparts > 1) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--pattern needs exactly one %%d (such as out_%%03d.pdf), or every part would get the same name"); goto out; }
    names = (char (*)[2300])malloc((size_t)nparts * sizeof *names);
    if (!names) { rc = mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory"); goto out; }
    for (k = 0; k < nparts; k++) {
        if (format_pattern(pattern, k + 1, names[k], sizeof names[k]) != 0) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--pattern '%s' is not valid: use one %%d, %%03d or %%2d and %%%% for a percent sign", pattern); goto out; }
        if (!overwrite && mk_os_exists(names[k], NULL, NULL) == 1) { rc = mk_cli_fail(cli, MK_EXIT_FAILED, "TARGET_EXISTS", "The target file already exists: %s. Choose another pattern or allow overwriting.", names[k]); goto out; }
    }

    mk_save_opts_init(&so);
    so.allow_overwrite = overwrite;
    part = (mk_part *)malloc((size_t)nparts * sizeof *part);
    if (!part) { rc = mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory"); goto out; }
    for (k = 0; k < nparts; k++) { part[k].first = starts.v[k]; part[k].last = (k + 1 < nparts ? starts.v[k + 1] : n) - 1; part[k].target = names[k]; }
    list.part = part;
    mk_json_begin_array(&parts);
    st = mk_pages_split(s, part, nparts, &so, split_done, &list);
    if (st != MK_OK) {
        rc = fail_session(cli, s, st);
        if (!overwrite) for (i = 0; i < list.made; i++) mk_os_delete(names[i]);          /* every earlier part was new: take them back */
        goto out;
    }
    mk_json_end_array(&parts);
    mk_cli_begin_ok(cli, "split");
    mk_json_kstr(j, "file", pos[0]);
    mk_json_kint(j, "pages_in", n);
    mk_json_kint(j, "parts", nparts);
    mk_json_kstr(j, "mode", SEEN(o, no, "--every") ? "every" : SEEN(o, no, "--at") ? "at" : "by-bookmark");
    mk_json_key(j, "files");
    mk_json_raw(j, mk_json_cstr(&parts));
    mk_json_end_object(j);
    rc = MK_EXIT_OK;
out:
    mk_json_free(&parts);
    free(part);
    free(names);
    free(starts.v);
    free(pg.v);
    mk_close(s);
    return rc;
}
