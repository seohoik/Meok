/* mk_cmd_doc.c: the CLI commands that open one document: info, render, bench-render and resave (design 4.7).
 *
 * resave is not in the 4.7 list. It is the smallest command that exercises the whole save pipeline (open, full rewrite,
 * validate, replace, reload) so that T-IO-01..06 and B18 can be tested; later commands (redact, pages, stamp ...) call
 * mk_save() themselves. Options starting with --test- are test switches: they only exist here, set process-global hooks
 * that mk_save() reads, and are cleared when the command ends. The shell never sets them.
 *
 * Output: the standard envelope {"schema":1,"ok":..,"command":..,...}. Page numbers are 1-based here (design 4.7).
 * Exit codes: 0, 1 usage, 2 cannot open the input, 3 operation failed, 4 validation failed, 5 warnings with --strict. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_priv.h"

/* ---------------------------------------------------------------- option parsing */

typedef struct { const char *name; int has_value; const char *value; int seen; } mk_opt;

/* Fills opts and the positional arguments (up to maxpos). Returns 0, or a usage failure already recorded in cli. */
static int parse_args(mk_cli *cli, int argc, char **argv, mk_opt *opts, int nopts, const char **pos, int maxpos, int *npos, const char *usage)
{
    int i, k;
    *npos = 0;
    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (a[0] == '-' && a[1] != '\0') {
            for (k = 0; k < nopts && strcmp(opts[k].name, a) != 0; k++) { }
            if (k == nopts) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "unknown option '%s'. usage: %s", a, usage);
            opts[k].seen = 1;
            if (opts[k].has_value) {
                if (i + 1 >= argc) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "option '%s' needs a value. usage: %s", a, usage);
                opts[k].value = argv[++i];
            }
        } else {
            if (*npos >= maxpos) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "unexpected argument '%s'. usage: %s", a, usage);
            pos[(*npos)++] = a;
        }
    }
    return 0;
}

static mk_opt *find_opt(mk_opt *opts, int n, const char *name)
{
    int i;
    for (i = 0; i < n; i++) if (strcmp(opts[i].name, name) == 0) return &opts[i];
    return NULL;
}

#define OPT_SEEN(o, n, name)  (find_opt((o), (n), (name))->seen)
#define OPT_VAL(o, n, name)   (find_opt((o), (n), (name))->value)

static int parse_int(const char *s, long long lo, long long hi, long long *out)
{
    char *end;
    long long v;
    if (!s || !*s) return 0;
    v = strtoll(s, &end, 10);
    if (*end || v < lo || v > hi) return 0;
    *out = v;
    return 1;
}

/* ---------------------------------------------------------------- opening and failing */

/* Splits "CODE: message" (the mk_last_error text) into the pieces mk_cli_fail wants. */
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

static int exit_for(mk_status st)
{
    return st == MK_E_VERIFY_FAILED ? MK_EXIT_VERIFY : MK_EXIT_FAILED;
}

/* Opens the input for a command. Returns 0 with *s set, or a failure (exit 2) recorded in cli. */
static int open_input(mk_cli *cli, const char *path, const char *password, int no_repair, mk_session **s)
{
    mk_status st = mk_open(path, password, s);
    if (st != MK_OK) return fail_from_error(cli, MK_EXIT_OPEN, mk_last_error(NULL));
    if (no_repair && (*s)->repaired) {
        mk_close(*s);
        *s = NULL;
        return mk_cli_fail(cli, MK_EXIT_OPEN, "DAMAGED", "The file is damaged (it needed repair) and --no-repair was given.");
    }
    return 0;
}

/* "warnings":[{"code":"DAMAGED_RECOVERED"}] when the file was repaired, FONT_LOADER_UNAVAILABLE when a CJK font request
 * failed while the document was read or drawn (the page then shows no text in that font; text commands refuse instead,
 * design 6.9); returns 1 if there is a warning. */
static int write_warnings(mk_json_out *j, mk_session *s)
{
    int font_fail = mk_fonts_unavailable(s);
    mk_json_key(j, "warnings");
    mk_json_begin_array(j);
    if (s->repaired) {
        mk_json_begin_object(j);
        mk_json_kstr(j, "code", "DAMAGED_RECOVERED");
        mk_json_kstr(j, "message", "The file is damaged and was partly recovered. Saving will write a new file.");
        mk_json_end_object(j);
    }
    if (font_fail) {
        mk_json_begin_object(j);
        mk_json_kstr(j, "code", "FONT_LOADER_UNAVAILABLE");
        mk_json_kstr(j, "message", "System fonts could not be loaded, so text in non-embedded Korean or other CJK fonts is not drawn.");
        mk_json_kint(j, "cjk_requests_failed", font_fail);
        mk_json_end_object(j);
    }
    mk_json_end_array(j);
    return s->repaired != 0 || font_fail != 0;
}

/* ---------------------------------------------------------------- info */

int mk_cmd_info(mk_cli *cli, int argc, char **argv)
{
    static const char *usage = "info <in> [--password P] [--no-repair] [--strict]";
    mk_opt opts[] = { { "--password", 1, 0, 0 }, { "--no-repair", 0, 0, 0 }, { "--strict", 0, 0, 0 },
                      { "--test-hold-ms", 1, 0, 0 }, { "--test-rename-while-open", 0, 0, 0 } };
    const int no = (int)(sizeof opts / sizeof opts[0]);
    const char *pos[1];
    int npos, rc, warned, renamed_ok = 0, back_ok = 0;
    char src[2100], moved[2200];
    long long hold = 0;
    mk_session *s = NULL;
    mk_json_out *j = &cli->out;
    mk_status st;

    if ((rc = parse_args(cli, argc, argv, opts, no, pos, 1, &npos, usage)) != 0) return rc;
    if (npos != 1) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "usage: %s", usage);
    if (OPT_SEEN(opts, no, "--test-hold-ms") && !parse_int(OPT_VAL(opts, no, "--test-hold-ms"), 0, 600000, &hold))
        return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--test-hold-ms takes 0..600000");
    if ((rc = open_input(cli, pos[0], OPT_VAL(opts, no, "--password"), OPT_SEEN(opts, no, "--no-repair"), &s)) != 0) return rc;
    if (hold > 0) {                                           /* test switch (T-IO-03): the file is already closed here */
        char line[64];
        int k = snprintf(line, sizeof line, "meok-test: opened pid=%u\n", mk_os_pid());
        mk_os_write(2, line, (size_t)k);
        mk_os_sleep_ms((unsigned)hold);
    }
    if (OPT_SEEN(opts, no, "--test-rename-while-open")) {      /* test switch (T-IO-03): rename the input while the session holds it */
        snprintf(src, sizeof src, "%s", s->path ? s->path : pos[0]);
        snprintf(moved, sizeof moved, "%s.renamed", src);
        renamed_ok = mk_os_rename(src, moved) == 0;
    }
    mk_cli_begin_ok(cli, "info");
    mk_json_kstr(j, "file", pos[0]);
    mk_json_key(j, "doc");
    st = mk_doc_info(s, j);
    if (st != MK_OK) { rc = fail_from_error(cli, MK_EXIT_FAILED, mk_last_error(s)); mk_close(s); return rc; }
    if (OPT_SEEN(opts, no, "--test-rename-while-open")) {
        back_ok = renamed_ok && mk_os_rename(moved, src) == 0;
        mk_json_key(j, "test");
        mk_json_begin_object(j);
        mk_json_kbool(j, "renamed_while_open", renamed_ok);
        mk_json_kbool(j, "renamed_back", back_ok);
        mk_json_end_object(j);
    }
    warned = write_warnings(j, s);
    mk_json_end_object(j);
    mk_close(s);
    return warned && OPT_SEEN(opts, no, "--strict") ? MK_EXIT_WARN : MK_EXIT_OK;
}

/* ---------------------------------------------------------------- render */

/* zoom percent -> scale: 100 % is 96 dpi (design 3.3: A4 at 100 % is 794 x 1123 px). */
static float scale_from_zoom(double percent) { return (float)(percent / 100.0 * 96.0 / 72.0); }

int mk_cmd_render(mk_cli *cli, int argc, char **argv)
{
    static const char *usage = "render <in> [--page N] [--dpi D | --zoom PERCENT] [--rotate 0|90|180|270] [--clip x0,y0,x1,y1] -o out.png "
                               "[--password P] [--no-repair] [--strict]";
    mk_opt opts[] = { { "--page", 1, 0, 0 }, { "--dpi", 1, 0, 0 }, { "--zoom", 1, 0, 0 }, { "--rotate", 1, 0, 0 },
                      { "--clip", 1, 0, 0 }, { "-o", 1, 0, 0 }, { "--password", 1, 0, 0 }, { "--no-repair", 0, 0, 0 },
                      { "--strict", 0, 0, 0 } };
    const int no = (int)(sizeof opts / sizeof opts[0]);
    const char *pos[1];
    int npos, rc, w = 0, h = 0, warned;
    long long page = 1, rot = 0;
    double dpi = 96.0, zoom_pct = 0.0;
    mk_rect clip = { 0, 0, 0, 0 };
    mk_session *s = NULL;
    void *dl = NULL, *cctx = NULL;
    unsigned char *bgra = NULL, *png = NULL;
    size_t pngn = 0;
    mk_oserr oe;
    double t0, t1, t2, t3;
    mk_json_out *j = &cli->out;
    mk_status st;

    if ((rc = parse_args(cli, argc, argv, opts, no, pos, 1, &npos, usage)) != 0) return rc;
    if (npos != 1 || !OPT_SEEN(opts, no, "-o")) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "usage: %s", usage);
    if (OPT_SEEN(opts, no, "--page") && !parse_int(OPT_VAL(opts, no, "--page"), 1, 1000000, &page))
        return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--page takes a page number from 1");
    if (OPT_SEEN(opts, no, "--dpi") && OPT_SEEN(opts, no, "--zoom")) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "give --dpi or --zoom, not both");
    if (OPT_SEEN(opts, no, "--dpi") && !((dpi = atof(OPT_VAL(opts, no, "--dpi"))) >= 1.0 && dpi <= 2400.0))
        return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--dpi takes 1..2400");
    if (OPT_SEEN(opts, no, "--zoom")) {
        zoom_pct = atof(OPT_VAL(opts, no, "--zoom"));
        if (!(zoom_pct >= 1.0 && zoom_pct <= 6400.0)) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--zoom takes a percentage from 1 to 6400");
        dpi = zoom_pct / 100.0 * 96.0;
    }
    if (OPT_SEEN(opts, no, "--rotate") && (!parse_int(OPT_VAL(opts, no, "--rotate"), 0, 270, &rot) || rot % 90))
        return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--rotate takes 0, 90, 180 or 270");
    if (OPT_SEEN(opts, no, "--clip") &&
        sscanf(OPT_VAL(opts, no, "--clip"), "%f,%f,%f,%f", &clip.x0, &clip.y0, &clip.x1, &clip.y1) != 4)
        return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--clip takes x0,y0,x1,y1 in points (page space)");
    if ((rc = open_input(cli, pos[0], OPT_VAL(opts, no, "--password"), OPT_SEEN(opts, no, "--no-repair"), &s)) != 0) return rc;

    t0 = mk_os_now_ms();
    st = mk_page_display_list(s, (int)page - 1, &dl);
    if (st != MK_OK) { rc = fail_from_error(cli, st == MK_E_ARG ? MK_EXIT_USAGE : MK_EXIT_FAILED, mk_last_error(s)); goto done; }
    t1 = mk_os_now_ms();
    cctx = mk_context_clone(s);
    st = cctx ? mk_render_list(cctx, dl, (float)(dpi / 72.0), (int)rot, clip, &w, &h, &bgra, NULL) : MK_E_INTERNAL;
    if (st != MK_OK) { rc = mk_cli_fail(cli, MK_EXIT_FAILED, "RENDER_FAILED", "page %lld could not be rendered", page); goto done; }
    t2 = mk_os_now_ms();
    st = mk_png_from_bgra(s, bgra, w, h, (float)dpi, &png, &pngn);
    if (st != MK_OK) { rc = fail_from_error(cli, MK_EXIT_FAILED, mk_last_error(s)); goto done; }
    if (mk_os_write_file(OPT_VAL(opts, no, "-o"), png, pngn, &oe) != 0) {
        rc = mk_cli_fail(cli, MK_EXIT_FAILED, oe.cls == MK_OSE_NOT_FOUND ? "FOLDER_MISSING" : oe.cls == MK_OSE_ACCESS ? "FOLDER_READONLY" : "WRITE_FAILED",
                         "the image could not be written to '%s' (%s, Windows error %u)", OPT_VAL(opts, no, "-o"), mk_os_err_name(oe.cls), oe.win);
        goto done;
    }
    t3 = mk_os_now_ms();
    mk_cli_begin_ok(cli, "render");
    mk_json_kstr(j, "file", pos[0]);
    mk_json_kint(j, "page", page);
    mk_json_knum(j, "dpi", dpi);
    mk_json_kint(j, "width", w);
    mk_json_kint(j, "height", h);
    mk_json_kstr(j, "output", OPT_VAL(opts, no, "-o"));
    mk_json_kint(j, "png_bytes", (long long)pngn);
    mk_json_key(j, "ms");
    mk_json_begin_object(j);
    mk_json_knum(j, "display_list", t1 - t0);
    mk_json_knum(j, "render", t2 - t1);
    mk_json_knum(j, "png_and_write", t3 - t2);
    mk_json_end_object(j);
    warned = write_warnings(j, s);
    mk_json_end_object(j);
    rc = warned && OPT_SEEN(opts, no, "--strict") ? MK_EXIT_WARN : MK_EXIT_OK;
done:
    mk_free(png);
    mk_free(bgra);
    mk_context_free(cctx);
    mk_display_list_free(s, dl);
    mk_close(s);
    return rc;
}

/* ---------------------------------------------------------------- bench-render */

typedef struct { double *v; int n, cap; } samples;

static void push(samples *a, double x)
{
    if (a->n == a->cap) {
        int nc = a->cap ? a->cap * 2 : 256;
        double *nv = (double *)realloc(a->v, (size_t)nc * sizeof *nv);
        if (!nv) return;
        a->v = nv;
        a->cap = nc;
    }
    a->v[a->n++] = x;
}

static int cmp_d(const void *x, const void *y)
{
    double a = *(const double *)x, b = *(const double *)y;
    return a < b ? -1 : a > b;
}

/* Nearest-rank percentile of an ascending array: the value at index ceil(q * n) - 1. */
static double pct(const double *sorted, int n, double q)
{
    int k = (int)ceil(q * n) - 1;
    if (n == 0) return 0.0;
    if (k < 0) k = 0;
    if (k >= n) k = n - 1;
    return sorted[k];
}

static void write_stats(mk_json_out *j, const char *key, samples *a)
{
    double sum = 0;
    int i;
    qsort(a->v, (size_t)a->n, sizeof *a->v, cmp_d);
    for (i = 0; i < a->n; i++) sum += a->v[i];
    mk_json_key(j, key);
    mk_json_begin_object(j);
    mk_json_kint(j, "n", a->n);
    if (a->n) {
        mk_json_knum(j, "min", a->v[0]);
        mk_json_knum(j, "p50", pct(a->v, a->n, 0.50));
        mk_json_knum(j, "p95", pct(a->v, a->n, 0.95));
        mk_json_knum(j, "max", a->v[a->n - 1]);
        mk_json_knum(j, "mean", sum / a->n);
    }
    mk_json_end_object(j);
}

/* "100-149", "5", "1-3,7" (1-based) into 0-based page numbers. Returns count or -1. */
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

int mk_cmd_bench_render(mk_cli *cli, int argc, char **argv)
{
    static const char *usage = "bench-render <in> [--pages R] [--zoom 100,200] [--passes N] [--cold] [--password P] [--no-repair]";
    mk_opt opts[] = { { "--pages", 1, 0, 0 }, { "--zoom", 1, 0, 0 }, { "--passes", 1, 0, 0 }, { "--cold", 0, 0, 0 },
                      { "--password", 1, 0, 0 }, { "--no-repair", 0, 0, 0 } };
    const int no = (int)(sizeof opts / sizeof opts[0]);
    const char *pos[1];
    int npos, rc, *pages = NULL, np = 0, zi, nz = 0, cold;
    long long passes = 3;
    double zooms[16], t_open0, t_open1;
    mk_session *s = NULL;
    void *cctx = NULL;
    mk_json_out *j = &cli->out;
    char spec[64];
    char zs[128];
    char *tok, *save = NULL;

    if ((rc = parse_args(cli, argc, argv, opts, no, pos, 1, &npos, usage)) != 0) return rc;
    if (npos != 1) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "usage: %s", usage);
    if (OPT_SEEN(opts, no, "--passes") && !parse_int(OPT_VAL(opts, no, "--passes"), 1, 1000, &passes))
        return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--passes takes 1..1000");
    snprintf(zs, sizeof zs, "%s", OPT_SEEN(opts, no, "--zoom") ? OPT_VAL(opts, no, "--zoom") : "100");
    for (tok = zs; (tok = strtok_s(tok, ",", &save)) != NULL; tok = NULL) {
        double z = atof(tok);
        if (!(z >= 1.0 && z <= 6400.0) || nz == 16) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--zoom takes percentages from 1 to 6400, comma separated");
        zooms[nz++] = z;
    }
    cold = OPT_SEEN(opts, no, "--cold");

    t_open0 = mk_os_now_ms();
    if ((rc = open_input(cli, pos[0], OPT_VAL(opts, no, "--password"), OPT_SEEN(opts, no, "--no-repair"), &s)) != 0) return rc;
    t_open1 = mk_os_now_ms();
    if (OPT_SEEN(opts, no, "--pages")) snprintf(spec, sizeof spec, "%s", OPT_VAL(opts, no, "--pages"));
    else snprintf(spec, sizeof spec, "1-%d", mk_page_count(s));
    np = parse_pages(spec, mk_page_count(s), &pages);
    if (np <= 0) {
        if (np == -2) rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--pages starts beyond the last page (%d pages)", mk_page_count(s));
        else rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--pages '%s' is not a page range like 100-149", spec);
        mk_close(s);
        return rc;
    }
    cctx = mk_context_clone(s);
    if (!cctx) { mk_close(s); free(pages); return mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "cannot clone the render context"); }

    mk_cli_begin_ok(cli, "bench-render");
    mk_json_kstr(j, "file", pos[0]);
    mk_json_kstr(j, "pages", spec);
    mk_json_kint(j, "page_count", np);
    mk_json_kint(j, "passes", passes);
    mk_json_kbool(j, "cold_store_per_page", cold);
    mk_json_kstr(j, "method", "per page: display list build (page load + interpretation) and bitmap render (BGRA, alloc + white clear + draw) timed apart with "
                              "QueryPerformanceCounter; file read once into memory; percentiles by nearest rank; zoom 100 = 96 dpi");
    mk_json_knum(j, "open_ms", t_open1 - t_open0);
    mk_json_key(j, "zooms");
    mk_json_begin_array(j);
    for (zi = 0; zi < nz; zi++) {
        float scale = scale_from_zoom(zooms[zi]);
        samples list_p1 = { 0 }, rend_p1 = { 0 }, tot_p1 = { 0 }, list_w = { 0 }, rend_w = { 0 }, tot_w = { 0 };
        int pass, i, w = 0, h = 0, errors = 0;
        double first_total = 0;
        for (pass = 1; pass <= passes; pass++) {
            for (i = 0; i < np; i++) {
                void *dl = NULL;
                unsigned char *bgra = NULL;
                double a, b, c;
                mk_rect none = { 0, 0, 0, 0 };
                if (cold) fz_empty_store(s->ctx);
                a = mk_os_now_ms();
                if (mk_page_display_list(s, pages[i], &dl) != MK_OK) { errors++; continue; }
                b = mk_os_now_ms();
                if (mk_render_list(cctx, dl, scale, 0, none, &w, &h, &bgra, NULL) != MK_OK) { errors++; mk_display_list_free(s, dl); continue; }
                c = mk_os_now_ms();
                mk_free(bgra);
                mk_display_list_free(s, dl);
                if (pass == 1 && i == 0) first_total = c - a;
                if (pass == 1) { push(&list_p1, b - a); push(&rend_p1, c - b); push(&tot_p1, c - a); }
                else { push(&list_w, b - a); push(&rend_w, c - b); push(&tot_w, c - a); }
            }
        }
        mk_json_begin_object(j);
        mk_json_knum(j, "zoom_percent", zooms[zi]);
        mk_json_kint(j, "width_px", w);
        mk_json_kint(j, "height_px", h);
        mk_json_kint(j, "errors", errors);
        mk_json_knum(j, "first_page_ms", first_total);
        mk_json_key(j, "pass1");
        mk_json_begin_object(j);
        write_stats(j, "list_ms", &list_p1);
        write_stats(j, "render_ms", &rend_p1);
        write_stats(j, "total_ms", &tot_p1);
        mk_json_end_object(j);
        mk_json_key(j, "warm");
        mk_json_begin_object(j);
        write_stats(j, "list_ms", &list_w);
        write_stats(j, "render_ms", &rend_w);
        write_stats(j, "total_ms", &tot_w);
        mk_json_end_object(j);
        mk_json_end_object(j);
        free(list_p1.v); free(rend_p1.v); free(tot_p1.v); free(list_w.v); free(rend_w.v); free(tot_w.v);
    }
    mk_json_end_array(j);
    write_warnings(j, s);
    mk_json_end_object(j);
    mk_context_free(cctx);
    mk_close(s);
    free(pages);
    return MK_EXIT_OK;
}

/* ---------------------------------------------------------------- resave */

int mk_cmd_resave(mk_cli *cli, int argc, char **argv)
{
    static const char *usage = "resave <in> -o <out> [--overwrite] [--backup] [--subset-fonts] [--garbage 0..4] [--no-objstm] "
                               "[--encrypt keep|none|aes256] [--user-pw X] [--owner-pw Y] [--check-pages all] [--data-dir DIR] [--password P] [--no-repair] "
                               "[--test-fail-validate] [--test-slow-write MS] [--test-crash-after BYTES] [--test-crash-at STEP] [--test-announce] [--test-hold-target] [--test-readonly-dir] [--test-short-target] [--test-sweep-now UNIXSECONDS] "
                               "[--test-change-source start|flushed|backup:append|touch|swap] [--test-replace-fail 1175|1176|1177[:nomove]] [--test-hold-temp rw|none] [--test-backup-stamp YYYYMMDD-HHMMSS]";
    mk_opt opts[] = { { "-o", 1, 0, 0 }, { "--overwrite", 0, 0, 0 }, { "--backup", 0, 0, 0 }, { "--subset-fonts", 0, 0, 0 },
                      { "--garbage", 1, 0, 0 }, { "--no-objstm", 0, 0, 0 }, { "--encrypt", 1, 0, 0 }, { "--user-pw", 1, 0, 0 },
                      { "--owner-pw", 1, 0, 0 }, { "--check-pages", 1, 0, 0 }, { "--password", 1, 0, 0 }, { "--no-repair", 0, 0, 0 },
                      { "--test-fail-validate", 0, 0, 0 }, { "--test-slow-write", 1, 0, 0 }, { "--test-crash-after", 1, 0, 0 },
                      { "--test-announce", 0, 0, 0 }, { "--data-dir", 1, 0, 0 }, { "--test-hold-target", 0, 0, 0 },
                      { "--test-readonly-dir", 0, 0, 0 }, { "--test-short-target", 0, 0, 0 }, { "--test-crash-at", 1, 0, 0 }, { "--test-sweep-now", 1, 0, 0 },
                      { "--test-change-source", 1, 0, 0 }, { "--test-replace-fail", 1, 0, 0 }, { "--test-hold-temp", 1, 0, 0 }, { "--test-backup-stamp", 1, 0, 0 } };
    const int no = (int)(sizeof opts / sizeof opts[0]);
    const char *pos[1];
    int npos, rc, crash_at = 0, mutate_at = 0, mutate_kind = 0, replace_fail = 0, replace_nomove = 0;
    long long garbage = 3, slow = 0, crash = 0, sweep_now = 0;
    mk_session *s = NULL;
    mk_save_opts so;
    mk_json_out *j = &cli->out, rep;
    mk_status st;
    void *lock = NULL, *deny = NULL;
    const char *target;
    char shortp[2100];

    if ((rc = parse_args(cli, argc, argv, opts, no, pos, 1, &npos, usage)) != 0) return rc;
    if (npos != 1 || !OPT_SEEN(opts, no, "-o")) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "usage: %s", usage);
    if (OPT_SEEN(opts, no, "--garbage") && !parse_int(OPT_VAL(opts, no, "--garbage"), 0, 4, &garbage)) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--garbage takes 0..4");
    if (OPT_SEEN(opts, no, "--test-slow-write") && !parse_int(OPT_VAL(opts, no, "--test-slow-write"), 0, 60000, &slow)) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--test-slow-write takes 0..60000");
    if (OPT_SEEN(opts, no, "--test-crash-after") && !parse_int(OPT_VAL(opts, no, "--test-crash-after"), 1, 1LL << 40, &crash)) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--test-crash-after takes a byte count");
    if (OPT_SEEN(opts, no, "--test-sweep-now") && !parse_int(OPT_VAL(opts, no, "--test-sweep-now"), 1, 1LL << 40, &sweep_now)) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--test-sweep-now takes seconds since 1970");
    if (OPT_SEEN(opts, no, "--check-pages") && strcmp(OPT_VAL(opts, no, "--check-pages"), "all") != 0) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--check-pages takes: all");
    if (OPT_SEEN(opts, no, "--test-crash-at") && (crash_at = mk_test_crash_point_by_name(OPT_VAL(opts, no, "--test-crash-at"))) < 0)
        return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--test-crash-at takes create, flush, flushed, validate, verify, backup, replace, replaced, cleanup or fail-cleanup");

    if (OPT_SEEN(opts, no, "--test-change-source")) {           /* WP-4.8 (C150): AT:KIND, the moment and the way another program changes the target */
        const char *v = OPT_VAL(opts, no, "--test-change-source"), *colon = strchr(v, ':');
        char at[16];
        snprintf(at, sizeof at, "%.*s", colon && colon - v < 15 ? (int)(colon - v) : 0, v);
        mutate_at = colon ? mk_test_crash_point_by_name(at) : -1;
        mutate_kind = !colon ? 0 : !strcmp(colon + 1, "append") ? 1 : !strcmp(colon + 1, "touch") ? 2 : !strcmp(colon + 1, "swap") ? 3 : 0;
        if (mutate_at <= 0 || !mutate_kind) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--test-change-source takes start, flushed or backup, a colon, and append, touch or swap");
    }
    if (OPT_SEEN(opts, no, "--test-replace-fail")) {            /* WP-4.8 (C151): the replace step fails as ReplaceFileW does, once */
        const char *v = OPT_VAL(opts, no, "--test-replace-fail");
        replace_fail = atoi(v);
        replace_nomove = strstr(v, ":nomove") != NULL;
        if (replace_fail != 1175 && replace_fail != 1176 && replace_fail != 1177) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--test-replace-fail takes 1175, 1176 or 1177, optionally followed by :nomove");
    }
    if (OPT_SEEN(opts, no, "--data-dir") && !OPT_VAL(opts, no, "--data-dir")[0])         /* WP-4.8: "" would mean "no data folder" to the core (a run with no profile); on the command line it is a mistake */
        return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--data-dir takes a folder");
    if (OPT_SEEN(opts, no, "--data-dir") && mk_global_init(OPT_VAL(opts, no, "--data-dir")) != MK_OK)
        return fail_from_error(cli, MK_EXIT_USAGE, mk_last_error(NULL));
    mk_save_opts_init(&so);
    so.garbage = (int)garbage;
    so.object_streams = !OPT_SEEN(opts, no, "--no-objstm");
    so.allow_overwrite = OPT_SEEN(opts, no, "--overwrite");
    so.keep_backup = OPT_SEEN(opts, no, "--backup");
    if (OPT_SEEN(opts, no, "--encrypt")) {
        const char *e = OPT_VAL(opts, no, "--encrypt");
        so.encrypt = strcmp(e, "none") == 0 ? MK_ENC_NONE : strcmp(e, "aes256") == 0 ? MK_ENC_AES256 : strcmp(e, "keep") == 0 ? MK_ENC_KEEP : -1;
        if (so.encrypt < 0) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--encrypt takes keep, none or aes256");
    }
    if (OPT_SEEN(opts, no, "--user-pw")) snprintf(so.user_pw, sizeof so.user_pw, "%s", OPT_VAL(opts, no, "--user-pw"));
    if (OPT_SEEN(opts, no, "--owner-pw")) snprintf(so.owner_pw, sizeof so.owner_pw, "%s", OPT_VAL(opts, no, "--owner-pw"));
    if ((rc = open_input(cli, pos[0], OPT_VAL(opts, no, "--password"), OPT_SEEN(opts, no, "--no-repair"), &s)) != 0) return rc;
    if (OPT_SEEN(opts, no, "--subset-fonts")) mk_request_doc_subset(s);
    if (OPT_SEEN(opts, no, "--check-pages")) mk_mark_all_changed(s);

    memset(&g_mk_test_hooks, 0, sizeof g_mk_test_hooks);
    g_mk_test_hooks.fail_validate = OPT_SEEN(opts, no, "--test-fail-validate");
    g_mk_test_hooks.slow_write_ms = (unsigned)slow;
    g_mk_test_hooks.crash_after_bytes = (unsigned long long)crash;
    g_mk_test_hooks.announce = OPT_SEEN(opts, no, "--test-announce");
    g_mk_test_hooks.crash_at = crash_at;
    g_mk_test_hooks.sweep_now_unix = (unsigned long long)sweep_now;
    g_mk_test_hooks.mutate_at = mutate_at;
    g_mk_test_hooks.mutate_kind = mutate_kind;
    g_mk_test_hooks.replace_fail = replace_fail;
    g_mk_test_hooks.replace_nomove = replace_nomove;
    if (OPT_SEEN(opts, no, "--test-hold-temp")) {
        const char *v = OPT_VAL(opts, no, "--test-hold-temp");
        g_mk_test_hooks.hold_temp = !strcmp(v, "rw") ? 1 : !strcmp(v, "none") ? 2 : 0;
        if (!g_mk_test_hooks.hold_temp) { memset(&g_mk_test_hooks, 0, sizeof g_mk_test_hooks); mk_close(s); return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--test-hold-temp takes rw or none"); }
    }
    if (OPT_SEEN(opts, no, "--test-backup-stamp")) {
        static char stamp_keep[24];
        snprintf(stamp_keep, sizeof stamp_keep, "%.20s", OPT_VAL(opts, no, "--test-backup-stamp"));
        g_mk_test_hooks.backup_stamp = stamp_keep;
    }

    mk_json_init(&rep);
    if (OPT_SEEN(opts, no, "--test-hold-target")) {           /* T-IO-04: an OS-level lock on the target, as another program would hold it */
        lock = mk_os_test_lock_open(OPT_VAL(opts, no, "-o"));
        if (!lock) { mk_json_free(&rep); mk_close(s); return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--test-hold-target needs an existing target file"); }
    }
    if (OPT_SEEN(opts, no, "--test-readonly-dir")) {          /* T-IO-05: an ACL that forbids creating files in the target's folder */
        char full[2100], *cut;
        if (mk_os_full_path(OPT_VAL(opts, no, "-o"), full, sizeof full) == 0 && (cut = strrchr(full, '\\')) != NULL) {
            *cut = '\0';
            deny = mk_os_test_deny_dir(full);
        }
        if (!deny) { mk_os_test_lock_close(lock); mk_json_free(&rep); mk_close(s); return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--test-readonly-dir could not set the folder permissions"); }
    }
    target = OPT_VAL(opts, no, "-o");
    if (OPT_SEEN(opts, no, "--test-short-target")) {          /* the 8.3 spelling of an existing target (the DAMAGED_SOURCE check must see through it) */
        if (mk_os_test_short_path(target, shortp, sizeof shortp) != 0) { mk_os_test_deny_dir_undo(deny); mk_os_test_lock_close(lock); mk_json_free(&rep); mk_close(s); return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--test-short-target needs an existing target file with a short name"); }
        target = shortp;
    }
    st = mk_save(s, target, &so, &rep, NULL);
    mk_os_test_deny_dir_undo(deny);
    mk_os_test_lock_close(lock);
    memset(&g_mk_test_hooks, 0, sizeof g_mk_test_hooks);
    if (st != MK_OK) {
        rc = fail_from_error(cli, exit_for(st), mk_last_error(s));
    } else {
        mk_cli_begin_ok(cli, "resave");
        mk_json_kstr(j, "file", pos[0]);
        mk_json_key(j, "save");
        mk_json_raw(j, mk_json_cstr(&rep));
        mk_json_end_object(j);
        rc = MK_EXIT_OK;
    }
    mk_json_free(&rep);
    mk_close(s);
    return rc;
}
