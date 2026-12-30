/* mk_cmd_text.c: CLI `text` (design 4.7, 5.2): the text index of each page, for tests and for batch work.
 *
 *   text <in> [--pages R] [--normalized] [--chars] [--summary] [--find STR [--case] [--word]] [--displayed] [--no-alt]
 *             [--timing [--passes N]] [--password P] [--no-repair] [--strict]
 *
 *   per page      counts (characters, rows, normalised length, unmapped glyphs and their share, image cover, visible characters),
 *                 the flags unreliable (TEXT_UNRELIABLE, above 5 % unmapped) and scanned (SCANNED_PAGE), and `text`: the characters as
 *                 extracted in reading order, one line per visual row.
 *   --normalized  adds `normalized`, the stream: LB is "\\n", GAP is "\\t", nothing else in it can be a tab or a line feed.
 *   --chars       adds `chars_detail`: [code point, flags, row, line, quad x 8] per glyph, quads rounded to 0.0001 pt.
 *   --find STR    every match across lines and widths (normalised needle; LB transparent, a space also matches LB and GAP), with exact
 *                 quads, per row and per cell. Flags --case and --word. Both extraction passes are searched.
 *   --displayed   optional-content layers as the document shows them (default: all layers on, hidden-layer text is present).
 *   --no-alt      skip the second pass with ActualText ignored.
 *   --timing      per-page build time (mk_text_page, nearest-rank percentiles); --passes N repeats the pages N times (pass 1 is the cold one).
 *   --summary     leave `text` out of the page objects.
 *
 * The font-loader rule of WP-1.2: the pages are read first, then mk_fonts_require() is called before any count is printed; a failed
 * loader gives exit 3 FONT_LOADER_UNAVAILABLE and no counts at all. Exit codes: 0, 1 usage, 2 cannot open, 3 failed, 5 warnings
 * (TEXT_UNRELIABLE, SCANNED_PAGE, PICTURE_PAGE or a repaired file) with --strict. Pages are 1-based on the command line and in the output. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_priv.h"
#include "mk_text.h"

typedef struct { const char *name; int has_value; const char *value; int seen; } topt;

static int tparse(mk_cli *cli, int argc, char **argv, topt *o, int no, const char **pos, int *npos, const char *usage)
{
    int i, k;
    *npos = 0;
    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (a[0] == '-' && a[1] != '\0') {
            for (k = 0; k < no && strcmp(o[k].name, a) != 0; k++) { }
            if (k == no) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "unknown option '%s'. usage: %s", a, usage);
            o[k].seen = 1;
            if (o[k].has_value) {
                if (i + 1 >= argc) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "option '%s' needs a value. usage: %s", a, usage);
                o[k].value = argv[++i];
            }
        } else {
            if (*npos >= 1) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "unexpected argument '%s'. usage: %s", a, usage);
            pos[(*npos)++] = a;
        }
    }
    return 0;
}

static topt *tget(topt *o, int no, const char *name)
{
    int i;
    for (i = 0; i < no; i++) if (strcmp(o[i].name, name) == 0) return &o[i];
    return &o[0];
}
#define SEEN(name) (tget(opts, no, name)->seen)
#define VAL(name)  (tget(opts, no, name)->value)

/* "100-149", "5", "1-3,7" (1-based) into 0-based page numbers. Returns the count, -1 for a bad range, -2 for a start past the end. */
static int parse_pages(const char *spec, int npages, int **out)
{
    int *v = NULL, n = 0, cap = 0;
    const char *p = spec;
    while (*p) {
        char *end;
        long a = strtol(p, &end, 10), b;
        if (end == p || a < 1) { free(v); return -1; }
        b = a;
        if (*end == '-') { p = end + 1; b = strtol(p, &end, 10); if (end == p || b < a) { free(v); return -1; } }
        if (a > npages) { free(v); return -2; }
        if (b > npages) b = npages;
        for (; a <= b; a++) {
            if (n == cap) { int nc = cap ? cap * 2 : 64; int *nv = (int *)realloc(v, (size_t)nc * sizeof *nv); if (!nv) { free(v); return -1; } v = nv; cap = nc; }
            v[n++] = (int)a - 1;
        }
        p = end;
        if (*p == ',') p++; else if (*p) { free(v); return -1; }
    }
    *out = v;
    return n;
}

static int open_failed(mk_cli *cli)
{
    const char *err = mk_last_error(NULL), *msg = strstr(err, ": ");
    char code[48];
    size_t n = msg ? (size_t)(msg - err) : 0;
    if (!msg || n == 0 || n >= sizeof code) return mk_cli_fail(cli, MK_EXIT_OPEN, "INTERNAL", "%s", err);
    memcpy(code, err, n);
    code[n] = '\0';
    if (mk_error_text_ko(code)) snprintf(cli->message_ko, sizeof cli->message_ko, "%s", mk_error_text_ko(code));
    return mk_cli_fail(cli, MK_EXIT_OPEN, code, "%s", msg + 2);
}

static double r4(double v) { return floor(v * 10000.0 + 0.5) / 10000.0; }

static int cmp_d(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return x < y ? -1 : x > y; }

static void write_quad(mk_json_out *j, const mk_quad *q)
{
    const float *f = &q->ulx;
    int k;
    mk_json_begin_array(j);
    for (k = 0; k < 8; k++) mk_json_num(j, r4(f[k]));
    mk_json_end_array(j);
}

/* The characters as extracted, in reading order, one line per row. */
static char *page_text(const mk_textpage *t)
{
    size_t cap = (size_t)t->n * 4 + (size_t)t->n_rows + 8, n = 0;
    char *b = (char *)malloc(cap);
    int i, r;
    if (!b) return NULL;
    for (r = 0; r < t->n_rows; r++) {
        if (r > 0) b[n++] = '\n';
        for (i = t->rows[r].first; i < t->rows[r].first + t->rows[r].n; i++) n += (size_t)mk_utf8_put(b + n, t->ch[i].cp);
    }
    b[n] = '\0';
    return b;
}

static void write_stats(mk_json_out *j, const mk_textpage *t)
{
    int i, cols = 0;
    for (i = 0; i < t->n_rows; i++) if (t->rows[i].col + 1 > cols) cols = t->rows[i].col + 1;
    mk_json_kint(j, "chars", t->n);
    mk_json_kint(j, "rows", t->n_rows);
    mk_json_kint(j, "columns", cols);
    mk_json_kint(j, "normalized_len", t->n_norm);
    mk_json_kint(j, "countable", t->countable);
    mk_json_kint(j, "unmapped", t->unmapped);
    mk_json_knum(j, "unmapped_ratio", r4(t->unmapped_ratio));
    mk_json_knum(j, "image_cover", r4(t->image_cover));
    mk_json_kint(j, "visible_chars", t->visible_chars);
    mk_json_kbool(j, "unreliable", t->unreliable);
    mk_json_kbool(j, "scanned", t->scanned);
}

static void write_text_fields(mk_json_out *j, const mk_textpage *t, int normalized, int summary)
{
    char *s;
    if (!summary && (s = page_text(t)) != NULL) { mk_json_kstr(j, "text", s); free(s); }
    if (normalized && (s = mk_text_range_norm(t, 0, t->n_norm)) != NULL) { mk_json_kstr(j, "normalized", s); free(s); }
}

static void write_hit(mk_json_out *j, const mk_hit *h)
{
    int i;
    mk_json_begin_object(j);
    mk_json_kint(j, "page", h->page + 1);
    mk_json_kstr(j, "text", h->text);
    mk_json_kstr(j, "normalized", h->normalized);
    mk_json_kstr(j, "context", h->context);
    mk_json_kbool(j, "crossline", (h->flags & MK_HIT_CROSSLINE) != 0);
    mk_json_kbool(j, "invisible_text", (h->flags & MK_HIT_INVISIBLE_TEXT) != 0);
    mk_json_key(j, "quads");
    mk_json_begin_array(j);
    for (i = 0; i < h->n_quads; i++) write_quad(j, &h->quads[i]);
    mk_json_end_array(j);
    mk_json_end_object(j);
}

static void write_timing(mk_json_out *j, double **ms, double **ex, double **ix, int *np, int passes, const unsigned long long *pmem, unsigned long long pmem0)
{
    int p, i;
    mk_json_key(j, "timing");
    mk_json_begin_object(j);
    mk_json_kstr(j, "unit", "milliseconds per page: mk_text_page (load, extraction pass(es), rows, stream); QueryPerformanceCounter in the process; nearest-rank percentiles");
    mk_json_key(j, "passes");
    mk_json_begin_array(j);
    for (p = 0; p < passes; p++) {
        int n = np[p];
        double sum = 0, sx = 0, si = 0, *v = ms[p];
        for (i = 0; i < n; i++) { sum += v[i]; sx += ex[p][i]; si += ix[p][i]; }
        qsort(v, (size_t)n, sizeof *v, cmp_d);
        mk_json_begin_object(j);
        mk_json_kint(j, "pass", p + 1);
        mk_json_kint(j, "n", n);
        mk_json_kint(j, "private_bytes_after_pass", (long long)pmem[p]);
        mk_json_kint(j, "private_growth_since_open", (long long)pmem[p] - (long long)pmem0);
        if (n) {
            int r50 = (int)ceil(0.50 * n), r95 = (int)ceil(0.95 * n);
            mk_json_knum(j, "min", r4(v[0]));
            mk_json_knum(j, "p50", r4(v[(r50 < 1 ? 1 : r50) - 1]));
            mk_json_knum(j, "p95", r4(v[(r95 < 1 ? 1 : r95) - 1]));
            mk_json_knum(j, "max", r4(v[n - 1]));
            mk_json_knum(j, "mean", r4(sum / n));
            mk_json_knum(j, "total", r4(sum));
            mk_json_knum(j, "mean_extraction", r4(sx / n));
            mk_json_knum(j, "mean_index", r4(si / n));
        }
        mk_json_end_object(j);
    }
    mk_json_end_array(j);
    mk_json_end_object(j);
}

int mk_cmd_text(mk_cli *cli, int argc, char **argv)
{
    static const char *usage = "text <in> [--pages R] [--normalized] [--chars] [--summary] [--find STR [--case] [--word]] [--displayed] [--no-alt] "
                               "[--timing [--passes N]] [--password P] [--no-repair] [--strict]";
    topt opts[] = { { "--pages", 1, 0, 0 }, { "--normalized", 0, 0, 0 }, { "--chars", 0, 0, 0 }, { "--summary", 0, 0, 0 }, { "--find", 1, 0, 0 },
                    { "--case", 0, 0, 0 }, { "--word", 0, 0, 0 }, { "--displayed", 0, 0, 0 }, { "--no-alt", 0, 0, 0 }, { "--timing", 0, 0, 0 },
                    { "--passes", 1, 0, 0 }, { "--password", 1, 0, 0 }, { "--no-repair", 0, 0, 0 }, { "--strict", 0, 0, 0 } };
    const int no = (int)(sizeof opts / sizeof opts[0]);
    const char *pos[1];
    int npos, rc, *pages = NULL, np, passes = 1, pass, i, tflags = 0, fflags = 0, warned = 0, nhits = 0, hcap = 0, find;
    double **ms = NULL, **ex = NULL, **ix = NULL;
    int *cnt = NULL;
    mk_hit *hits = NULL;
    mk_session *s = NULL;
    mk_json_out *j = &cli->out, warn;
    const char *spec = "1-1000000";
    int failed = 0;
    unsigned long long pmem[50], pmem0 = 0;
    mk_memcounters mc;
    memset(pmem, 0, sizeof pmem);
    memset(&mc, 0, sizeof mc);

    if ((rc = tparse(cli, argc, argv, opts, no, pos, &npos, usage)) != 0) return rc;
    if (npos != 1) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "usage: %s", usage);
    find = SEEN("--find");
    if (SEEN("--passes")) {
        char *end;
        long v = strtol(VAL("--passes"), &end, 10);
        if (*end || v < 1 || v > 50) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--passes takes 1 to 50");
        passes = (int)v;
    }
    if (passes > 1 && !SEEN("--timing")) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--passes needs --timing");
    if (SEEN("--displayed")) { tflags |= MK_TEXT_DISPLAYED; fflags |= MK_FIND_DISPLAYED; }
    if (SEEN("--no-alt")) { tflags |= MK_TEXT_NO_ALT; fflags |= MK_FIND_NO_ALT; }
    if (SEEN("--case")) fflags |= MK_FIND_CASE;
    if (SEEN("--word")) fflags |= MK_FIND_WORD;
    if (find && !*VAL("--find")) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--find needs a non-empty needle");
    mk_os_memory(&mc);
    pmem0 = mc.private_bytes;
    if (mk_open(pos[0], SEEN("--password") ? VAL("--password") : NULL, &s) != MK_OK) return open_failed(cli);
    if (SEEN("--no-repair") && s->repaired) {
        mk_close(s);
        return mk_cli_fail(cli, MK_EXIT_OPEN, "DAMAGED", "The file is damaged (it needed repair) and --no-repair was given.");
    }
    if (SEEN("--pages")) spec = VAL("--pages");
    np = parse_pages(spec, mk_page_count(s), &pages);
    if (np < 0 || np == 0) {
        rc = np == -2 ? mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--pages starts beyond the last page (%d pages)", mk_page_count(s))
                      : mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--pages '%s' is not a page range like 3 or 1-5,9", spec);
        mk_close(s);
        return rc;
    }
    mk_json_init(&warn);
    mk_json_begin_array(&warn);
    ms = (double **)calloc((size_t)passes, sizeof *ms); ex = (double **)calloc((size_t)passes, sizeof *ex);
    ix = (double **)calloc((size_t)passes, sizeof *ix); cnt = (int *)calloc((size_t)passes, sizeof *cnt);
    if (!ms || !ex || !ix || !cnt) { failed = 1; goto done; }
    for (pass = 0; pass < passes; pass++) {
        ms[pass] = (double *)calloc((size_t)np, sizeof **ms); ex[pass] = (double *)calloc((size_t)np, sizeof **ex); ix[pass] = (double *)calloc((size_t)np, sizeof **ix);
        if (!ms[pass] || !ex[pass] || !ix[pass]) { failed = 1; goto done; }
    }

    mk_cli_begin_ok(cli, "text");
    mk_json_kstr(j, "file", pos[0]);
    mk_json_kint(j, "pages_total", mk_page_count(s));
    mk_json_kstr(j, "layers", (tflags & MK_TEXT_DISPLAYED) ? "displayed" : "all");
    mk_json_kbool(j, "alt_pass", !(tflags & MK_TEXT_NO_ALT));
    mk_json_key(j, "pages");
    mk_json_begin_array(j);
    for (pass = 0; pass < passes && rc == 0; pass++) {
        for (i = 0; i < np; i++) {
            mk_textpage *t = NULL;
            double t0 = mk_os_now_ms(), t1;
            mk_status st = mk_text_page(s, pages[i], tflags, &t);
            t1 = mk_os_now_ms();
            if (st != MK_OK) {
                const char *err = mk_last_error(s), *msg = strstr(err, ": ");
                rc = mk_cli_fail(cli, MK_EXIT_FAILED, "TEXT_FAILED", "page %d: %s", pages[i] + 1, msg ? msg + 2 : err);
                break;
            }
            ms[pass][cnt[pass]] = t1 - t0; ex[pass][cnt[pass]] = t->extract_ms; ix[pass][cnt[pass]] = t->index_ms; cnt[pass]++;
            if (pass == 0) {
                int k;
                mk_json_begin_object(j);
                mk_json_kint(j, "page", pages[i] + 1);
                write_stats(j, t);
                if (t->layers_forced) mk_json_kint(j, "layers_forced", t->layers_forced);
                write_text_fields(j, t, SEEN("--normalized"), SEEN("--summary"));
                if (SEEN("--chars")) {
                    mk_json_key(j, "font_names");
                    mk_json_begin_array(j);
                    for (k = 0; k < t->n_fonts; k++) mk_json_str(j, t->font_names[k]);
                    mk_json_end_array(j);
                    mk_json_key(j, "chars_detail");
                    mk_json_begin_array(j);
                    for (k = 0; k < t->n; k++) {
                        const mk_char *c = &t->ch[k];
                        mk_json_begin_array(j);
                        mk_json_int(j, c->cp); mk_json_int(j, c->flags); mk_json_int(j, c->row); mk_json_int(j, c->line);
                        mk_json_int(j, c->font_id);
                        { const float *f = &c->quad.ulx; int q; for (q = 0; q < 8; q++) mk_json_num(j, r4(f[q])); }
                        mk_json_end_array(j);
                    }
                    mk_json_end_array(j);
                }
                if (t->alt) {
                    mk_json_key(j, "alt");
                    mk_json_begin_object(j);
                    write_stats(j, t->alt);
                    write_text_fields(j, t->alt, SEEN("--normalized"), SEEN("--summary"));
                    mk_json_end_object(j);
                }
                mk_json_end_object(j);
                if (mk_text_warnings_json(t, &warn)) warned = 1;
                if (find && mk_text_find_in_page(t, VAL("--find"), fflags, &hits, &nhits, &hcap) < 0) { rc = mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory in find"); }
                if (find && rc == 0 && SEEN("--displayed") && SEEN("--no-alt")) {              /* what the find bar searches: form fields and text boxes as well */
                    mk_textpage *over = NULL;
                    if (mk_text_over(s, pages[i], &over) == MK_OK && over && mk_text_find_in_page(over, VAL("--find"), fflags, &hits, &nhits, &hcap) < 0) rc = mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory in find");
                    mk_text_free(over);
                }
            }
            mk_text_free(t);
            if (rc) break;
        }
        if (pass == 0 && rc == 0) mk_json_end_array(j);               /* "pages" closes after the first pass; later passes only add timing */
        mk_os_memory(&mc);
        pmem[pass] = mc.private_bytes;
    }
    if (rc) goto done;
    /* read all pages first, then require the fonts, before any count reaches the output (design 5.1, WP-1.2 rule) */
    if (mk_fonts_require(s) != MK_OK) { rc = mk_cli_fail_font_loader(cli, s); goto done; }
    if (find) {
        int h;
        mk_json_key(j, "find");
        mk_json_begin_object(j);
        mk_json_kint(j, "needle_chars", (int)strlen(VAL("--find")));
        mk_json_kbool(j, "case_sensitive", (fflags & MK_FIND_CASE) != 0);
        mk_json_kbool(j, "whole_word", (fflags & MK_FIND_WORD) != 0);
        mk_json_kint(j, "hits", nhits);
        mk_json_key(j, "items");
        mk_json_begin_array(j);
        for (h = 0; h < nhits; h++) write_hit(j, &hits[h]);
        mk_json_end_array(j);
        mk_json_end_object(j);
    }
    if (SEEN("--timing")) write_timing(j, ms, ex, ix, cnt, passes, pmem, pmem0);
    if (s->repaired) {
        mk_json_begin_object(&warn);
        mk_json_kstr(&warn, "code", "DAMAGED_RECOVERED");
        mk_json_kstr(&warn, "message", "The file is damaged and was partly recovered. Saving will write a new file.");
        mk_json_end_object(&warn);
        warned = 1;
    }
    mk_json_end_array(&warn);
    mk_json_key(j, "warnings");
    mk_json_raw(j, mk_json_cstr(&warn));
    mk_json_end_object(j);
    rc = warned && SEEN("--strict") ? MK_EXIT_WARN : MK_EXIT_OK;
done:
    if (failed && rc == 0) rc = mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory");
    mk_text_hits_free(hits, nhits);
    free(hits);
    if (ms) for (pass = 0; pass < passes; pass++) { free(ms[pass]); free(ex[pass]); free(ix[pass]); }
    free(ms); free(ex); free(ix); free(cnt); free(pages);
    mk_json_free(&warn);
    mk_close(s);
    return rc;
}
