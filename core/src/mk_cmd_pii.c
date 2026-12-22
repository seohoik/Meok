/* mk_cmd_pii.c: CLI `pii-scan` (design 4.7, 5.3, WP-1.4, WP-1.5).
 *
 *   pii-scan <in> [--types name,rrn,phone,...] [--name "홍길동" [--name-latin "Hong Gildong"] [--alias X]...]...
 *                 [--given-only] [--surname-title] [--mark-title] [--no-name-context] [--no-name-sweep] [--no-name-propagate] [--stop WORD[,WORD]]...
 *                 [--rrn-mask back6|back7|full] [--phone-representative] [--no-phone-ext]
 *                 [--allow STR]... [--pages R] [--no-nonpage] [--no-alt] [--today YYYY-MM-DD]
 *                 [--timing [--passes N]] [--password P] [--no-repair] [--strict]
 *
 * One JSON document: the hits (design 4.7 `items`), per-type counts, warnings, and the flags `fonts` and `unreliable`. Nothing is applied.
 * The font-loader rule of WP-1.2 holds: the pages are read, then mk_fonts_require() runs inside the scan before any result exists;
 * a failed loader gives exit 3 FONT_LOADER_UNAVAILABLE and no count at all. Pages are 1-based on the command line and in the output.
 * Names (WP-1.5): the default types are name, rrn and phone. `--types name` runs layers (b) context and (c) sweep (both on; --no-name-context
 * and --no-name-sweep switch them off); each --name runs layer (a) for that name, and --name-latin (also --latin) and --alias belong to the
 * --name before them; --given-only and --surname-title switch on the two optional variants for every --name; --mark-title makes a name's mark
 * cover its title or honorific; --stop adds words to the stop list (the user's "항상 제외"). --name needs the type name.
 * Decision 0008: a name that layer (b) confirmed (a checked hit) is looked for everywhere, pages and non-page locations; its hits are Medium, checked,
 * subtype propagated, with "from" naming the hit that confirmed it. --no-name-propagate (the setting NamePropagate = 0) gives the earlier scan.
 * Exit codes: 0, 1 usage, 2 cannot open, 3 failed, 5 warnings (TEXT_UNRELIABLE, SCANNED_PAGE, PICTURE_PAGE, a type that is not built, a repaired file) with --strict. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_priv.h"
#include "mk_pii.h"
#include "mk_ocr.h"
#include "mk_verify.h"

static const char *k_usage = "pii-scan <in> [--types name,rrn,phone,...] [--name N [--name-latin L] [--alias A]...]... [--given-only] [--surname-title] [--mark-title] "
                             "[--no-name-context] [--no-name-sweep] [--no-name-propagate] [--stop WORD[,WORD]]... [--rrn-mask back6|back7|full] [--phone-representative] [--no-phone-ext] "
                             "[--allow STR]... [--pages R] [--no-nonpage] [--no-alt] [--today YYYY-MM-DD] [--ocr [--ocr-lang L] [--ocr-dpi N]] [--timing [--passes N]] [--password P] [--no-repair] [--strict]";

static double r4(double v) { return floor(v * 10000.0 + 0.5) / 10000.0; }
static int cmp_d(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return x < y ? -1 : x > y; }

/* "100-149", "5", "1-3,7" (1-based) into 0-based pages. The count, -1 for a bad range, -2 for a start past the end. */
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

static int type_bit(const char *name, unsigned *bits)
{
    static const char *const n[] = { NULL, "name", "rrn", "phone", "email", "account", "card", "passport", "licence", "brn", "corpno", "address", "custom" };
    int k;
    for (k = 1; k <= (int)MK_PII_CUSTOM; k++) if (strcmp(name, n[k]) == 0) { *bits |= 1u << (k == (int)MK_PII_CORPNO ? (int)MK_PII_RRN : k); return 1; }
    return 0;
}

static void write_pages(mk_json_out *j, const char *key, const int *pg, int n)
{
    int i;
    mk_json_key(j, key);
    mk_json_begin_array(j);
    for (i = 0; i < n; i++) mk_json_int(j, pg[i] + 1);
    mk_json_end_array(j);
}

static void write_summary(mk_json_out *j, const mk_hit *h, const mk_pii_info *x, int n, unsigned types)
{
    static const mk_pii_type order[] = { MK_PII_NAME, MK_PII_RRN, MK_PII_PHONE, MK_PII_CORPNO };
    int t, i, k;
    mk_json_key(j, "summary");
    mk_json_begin_object(j);
    for (t = 0; t < 4; t++) {
        mk_pii_type ty = order[t];
        int found = 0, checked = 0, conf[4] = { 0, 0, 0, 0 };
        const char *sub[16];
        int subn[16], ns = 0;
        for (i = 0; i < n; i++) {
            if (h[i].type != ty) continue;
            found++; checked += h[i].checked != 0; conf[h[i].conf]++;
            for (k = 0; k < ns && sub[k] != x[i].subtype; k++) { }
            if (k == ns && ns < 16) { sub[ns] = x[i].subtype; subn[ns++] = 0; }
            if (k < ns) subn[k]++;
        }
        if (ty == MK_PII_CORPNO ? found == 0 : !(types & (1u << ty))) continue;
        mk_json_key(j, mk_pii_type_name(ty));
        mk_json_begin_object(j);
        mk_json_kint(j, "found", found);
        mk_json_kint(j, "checked", checked);
        mk_json_kint(j, "high", conf[MK_CONF_HIGH]); mk_json_kint(j, "medium", conf[MK_CONF_MEDIUM]); mk_json_kint(j, "low", conf[MK_CONF_LOW]);
        mk_json_key(j, "subtypes");
        mk_json_begin_object(j);
        for (k = 0; k < ns; k++) mk_json_kint(j, sub[k], subn[k]);
        mk_json_end_object(j);
        mk_json_end_object(j);
    }
    mk_json_end_object(j);
}

/* Per-100-page blocks: the sum of index and matcher time over each run of 100 scanned pages (fewer than 100 pages: one block scaled to 100). */
static int blocks(const double *ix, const double *mt, int n, double *out, int *scaled)
{
    int nb = n / 100 > 100 ? 100 : n / 100, b, i;
    *scaled = 0;
    if (n == 0) return 0;
    if (nb == 0) { double s = 0; for (i = 0; i < n; i++) s += ix[i] + mt[i]; out[0] = s * 100.0 / n; *scaled = 1; return 1; }
    for (b = 0; b < nb; b++) { double s = 0; for (i = b * 100; i < b * 100 + 100; i++) s += ix[i] + mt[i]; out[b] = s; }
    return nb;
}

static double rank(double *v, int n, double q)
{
    int r = (int)ceil(q * n);
    qsort(v, (size_t)n, sizeof *v, cmp_d);
    return v[(r < 1 ? 1 : r) - 1];
}

int mk_cmd_pii(mk_cli *cli, int argc, char **argv)
{
    mk_pii_opts o;
    mk_pii_run run;
    mk_session *s = NULL;
    mk_json_out *j = &cli->out, warn, ocrj;
    int use_ocr = 0, ocr_dpi = 0, n_ocr = 0;
    const char *ocr_lang = NULL;
    mk_hit *hits = NULL;
    mk_pii_info *info = NULL;
    const char *in = NULL, *password = NULL, *spec = NULL;
    const char **allow = NULL, **stops = NULL;
    mk_name_query names[16];
    int n_names = 0, cur = -1, n_stop = 0, given_only = 0, surname_title = 0, types_given = 0, no_ctx = 0, no_sweep = 0, mark_title = 0;
    int n_allow = 0, i, rc = 0, nhits = 0, passes = 1, pass, strict = 0, norepair = 0, timing = 0, nonpage = 1, np, *pages = NULL, warned = 0;
    double **pix = NULL, **pmt = NULL, *pnp = NULL, allb[2000], ppr[21];
    int pnn[21];
    int nall = 0;
    unsigned long long pmem[50];
    mk_memcounters mc;
    mk_status st = MK_OK;

    mk_pii_opts_init(&o);
    mk_json_init(&warn);
    mk_json_init(&ocrj);
    memset(&run, 0, sizeof run);
    memset(pmem, 0, sizeof pmem);
    memset(&mc, 0, sizeof mc);
    memset(names, 0, sizeof names);
    allow = (const char **)calloc((size_t)argc + 1, sizeof *allow);
    stops = (const char **)calloc((size_t)argc * 8 + 1, sizeof *stops);
    if (!allow || !stops) { free(allow); free(stops); return mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory"); }
    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        int takes = strcmp(a, "--types") == 0 || strcmp(a, "--rrn-mask") == 0 || strcmp(a, "--allow") == 0 || strcmp(a, "--pages") == 0 ||
                    strcmp(a, "--today") == 0 || strcmp(a, "--passes") == 0 || strcmp(a, "--password") == 0 || strcmp(a, "--name") == 0 ||
                    strcmp(a, "--name-latin") == 0 || strcmp(a, "--latin") == 0 || strcmp(a, "--alias") == 0 || strcmp(a, "--stop") == 0 ||
                    strcmp(a, "--ocr-lang") == 0 || strcmp(a, "--ocr-dpi") == 0;
        if (a[0] != '-' || !a[1]) {
            if (in) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "unexpected argument '%s'. usage: %s", a, k_usage); goto done; }
            in = a;
        } else if (takes) {
            const char *v;
            if (i + 1 >= argc) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "option '%s' needs a value. usage: %s", a, k_usage); goto done; }
            v = argv[++i];
            if (strcmp(a, "--types") == 0) {
                char tok[24];
                unsigned bits = 0;
                const char *q = v;
                while (*q) {
                    size_t len = strcspn(q, ",");
                    if (len == 0 || len >= sizeof tok) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "bad type list in --types"); goto done; }
                    memcpy(tok, q, len);
                    tok[len] = '\0';
                    if (!type_bit(tok, &bits)) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "unknown type '%s' in --types", tok); goto done; }
                    q += len;
                    if (*q == ',') q++;
                }
                if (!bits) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--types is empty"); goto done; }
                o.types = bits; types_given = 1;
            } else if (strcmp(a, "--name") == 0 || strcmp(a, "--name-latin") == 0 || strcmp(a, "--latin") == 0 || strcmp(a, "--alias") == 0) {
                char *dst = NULL;
                size_t cap = 64;
                if (strcmp(a, "--name") == 0) {
                    if (n_names == 16) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "at most 16 --name options"); goto done; }
                    cur = n_names++; dst = names[cur].display;
                } else {
                    int k;
                    if (cur < 0) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "option '%s' belongs to the --name before it", a); goto done; }
                    if (strcmp(a, "--alias") == 0) {
                        for (k = 0; k < 4 && names[cur].aliases[k][0]; k++) { }
                        if (k == 4) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "at most 4 --alias options for one --name"); goto done; }
                        dst = names[cur].aliases[k];
                    } else dst = names[cur].latin;
                }
                if (strlen(v) >= cap || !*v) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "the value of '%s' is empty or longer than 63 bytes", a); goto done; }
                memcpy(dst, v, strlen(v) + 1);
            } else if (strcmp(a, "--stop") == 0) {
                char *copy = strdup(v), *tok, *save = NULL;
                if (!copy) { rc = mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory"); goto done; }
                for (tok = strtok_r(copy, ",", &save); tok && n_stop < argc * 8; tok = strtok_r(NULL, ",", &save)) { char *d = strdup(tok); if (d) stops[n_stop++] = d; }
                free(copy);
            } else if (strcmp(a, "--rrn-mask") == 0) {
                if (strcmp(v, "back6") == 0) o.rrn_mask = MK_RRN_BACK6;
                else if (strcmp(v, "back7") == 0) o.rrn_mask = MK_RRN_BACK7;
                else if (strcmp(v, "full") == 0) o.rrn_mask = MK_RRN_FULL;
                else { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--rrn-mask takes back6, back7 or full"); goto done; }
            } else if (strcmp(a, "--allow") == 0) allow[n_allow++] = v;
            else if (strcmp(a, "--pages") == 0) spec = v;
            else if (strcmp(a, "--ocr-lang") == 0) ocr_lang = v;
            else if (strcmp(a, "--ocr-dpi") == 0) ocr_dpi = atoi(v);
            else if (strcmp(a, "--password") == 0) password = v;
            else if (strcmp(a, "--passes") == 0) {
                char *end;
                long pv = strtol(v, &end, 10);
                if (*end || pv < 1 || pv > 20) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--passes takes 1 to 20"); goto done; }
                passes = (int)pv;
            } else {                                                                 /* --today */
                int y, m, d;
                if (sscanf(v, "%d-%d-%d", &y, &m, &d) != 3 || y < 1900 || y > 2200 || m < 1 || m > 12 || d < 1 || d > 31) {
                    rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--today takes YYYY-MM-DD");
                    goto done;
                }
                run.today_y = y; run.today_m = m; run.today_d = d;
            }
        } else if (strcmp(a, "--phone-representative") == 0) o.phone_representative = 1;
        else if (strcmp(a, "--no-phone-ext") == 0) o.phone_include_ext = 0;
        else if (strcmp(a, "--given-only") == 0) given_only = 1;
        else if (strcmp(a, "--surname-title") == 0) surname_title = 1;
        else if (strcmp(a, "--mark-title") == 0) mark_title = 1;
        else if (strcmp(a, "--no-name-context") == 0) no_ctx = 1;
        else if (strcmp(a, "--no-name-sweep") == 0) no_sweep = 1;
        else if (strcmp(a, "--no-name-propagate") == 0) run.no_name_propagate = 1;
        else if (strcmp(a, "--no-nonpage") == 0) nonpage = 0;
        else if (strcmp(a, "--no-alt") == 0) run.no_alt = 1;
        else if (strcmp(a, "--ocr") == 0) use_ocr = 1;
        else if (strcmp(a, "--timing") == 0) timing = 1;
        else if (strcmp(a, "--strict") == 0) strict = 1;
        else if (strcmp(a, "--no-repair") == 0) norepair = 1;
        else { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "unknown option '%s'. usage: %s", a, k_usage); goto done; }
    }
    if (!in) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "usage: %s", k_usage); goto done; }
    if (passes > 1 && !timing) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--passes needs --timing"); goto done; }
    o.allow_list = allow; o.n_allow = n_allow;
    if (n_names && types_given && !(o.types & (1u << MK_PII_NAME))) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--name needs the type name in --types"); goto done; }
    { int k; for (k = 0; k < n_names; k++) { names[k].given_only = given_only; names[k].surname_title = surname_title; } }
    o.names = names; o.n_names = n_names;
    o.name_context = !no_ctx; o.name_sweep = !no_sweep;
    run.name_mark_title = mark_title; run.stop_words = stops; run.n_stop = n_stop;
    if (!nonpage) o.scan_annotations = o.scan_forms = o.scan_outline = o.scan_metadata = 0;
    mk_os_memory(&mc);
    if (mk_open(in, password, &s) != MK_OK) { rc = open_failed(cli); goto done; }
    if (norepair && s->repaired) { rc = mk_cli_fail(cli, MK_EXIT_OPEN, "DAMAGED", "The file is damaged (it needed repair) and --no-repair was given."); goto done; }
    np = mk_page_count(s);
    if (spec) {
        int cnt = parse_pages(spec, np, &pages);
        if (cnt <= 0) {
            rc = cnt == -2 ? mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--pages starts beyond the last page (%d pages)", np)
                           : mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--pages '%s' is not a page range like 3 or 1-5,9", spec);
            goto done;
        }
        run.pages = pages; run.n_pages = cnt;
    }
    {
        int ns = run.pages ? run.n_pages : np;
        pix = (double **)calloc((size_t)passes, sizeof *pix); pmt = (double **)calloc((size_t)passes, sizeof *pmt);
        pnp = (double *)calloc((size_t)passes, sizeof *pnp);
        if (!pix || !pmt || !pnp) { rc = mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory"); goto done; }
        for (pass = 0; pass < passes; pass++) {
            pix[pass] = (double *)calloc((size_t)ns + 1, sizeof **pix); pmt[pass] = (double *)calloc((size_t)ns + 1, sizeof **pmt);
            if (!pix[pass] || !pmt[pass]) { rc = mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory"); goto done; }
        }
    }
    mk_json_begin_array(&warn);
    if (use_ocr) {                                                                  /* WP-2.5: every scanned page of the range is recognised first; the scan then reads its index */
        mk_ocr_opts oo;
        memset(&oo, 0, sizeof oo);
        oo.lang = ocr_lang; oo.dpi = ocr_dpi;
        mk_json_begin_array(&ocrj);
        n_ocr = mk_ocr_prepare_scanned(s, run.pages, run.n_pages, &oo, &ocrj, &warn, NULL);
        mk_json_end_array(&ocrj);
        if (n_ocr < 0) { rc = mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory"); goto done; }
    }
    for (pass = 0; pass < passes && st == MK_OK; pass++) {
        mk_hit *h2 = NULL;
        mk_pii_info *x2 = NULL;
        int n2 = 0;
        run.ms_index = pix[pass]; run.ms_match = pmt[pass];
        st = mk_pii_scan_ex(s, &o, &run, &h2, &x2, &n2, pass == 0 ? &warn : NULL, NULL);
        pnp[pass] = run.ms_nonpage; ppr[pass] = run.ms_propagate; pnn[pass] = run.propagated_names;
        if (st == MK_OK && pass == 0) { hits = h2; info = x2; nhits = n2; }
        else { mk_pii_free(h2, n2); free(x2); }
        mk_os_memory(&mc);
        pmem[pass] = mc.working_set;
    }
    if (st != MK_OK) {
        const char *err = mk_last_error(s);
        if (strncmp(err, "FONT_LOADER_UNAVAILABLE", 23) == 0) rc = mk_cli_fail_font_loader(cli, s);
        else {
            const char *msg = strstr(err, ": ");
            rc = mk_cli_fail(cli, MK_EXIT_FAILED, "PII_SCAN_FAILED", "%s", msg ? msg + 2 : err);
        }
        goto done;
    }
    if (s->repaired) {
        mk_json_begin_object(&warn);
        mk_json_kstr(&warn, "code", "DAMAGED_RECOVERED");
        mk_json_kstr(&warn, "message", "The file is damaged and was partly recovered. Saving will write a new file.");
        mk_json_end_object(&warn);
    }
    warned = strlen(mk_json_cstr(&warn)) > 1;
    mk_json_end_array(&warn);

    mk_cli_begin_ok(cli, "pii-scan");
    mk_json_kint(j, "version", 1);
    mk_json_kstr(j, "file", in);
    { char sha[65]; if (mk_sha256_file(in, sha) == 0) mk_json_kstr(j, "file_sha256", sha); }       /* 1.0.1: the places below are this file's and no other's; `redact --from-scan` compares it */
    mk_json_kint(j, "pages", np);
    mk_json_kint(j, "pages_scanned", run.pages_scanned);
    mk_json_key(j, "options");
    mk_json_begin_object(j);
    mk_json_key(j, "types");
    mk_json_begin_array(j);
    { int k; for (k = 1; k <= (int)MK_PII_CUSTOM; k++) if (o.types & (1u << k)) mk_json_str(j, mk_pii_type_name((mk_pii_type)k)); }
    mk_json_end_array(j);
    mk_json_kstr(j, "rrn_mask", o.rrn_mask == MK_RRN_FULL ? "full" : o.rrn_mask == MK_RRN_BACK7 ? "back7" : "back6");
    mk_json_kbool(j, "phone_representative", o.phone_representative);
    mk_json_kbool(j, "phone_include_ext", o.phone_include_ext);
    mk_json_kint(j, "names", n_names);
    mk_json_key(j, "typed_names");                                  /* WP-2.2: what the person typed, so that a redaction from this scan proves it gone even where the scan found nothing */
    mk_json_begin_array(j);
    { int k, a; for (k = 0; k < n_names; k++) { mk_json_str(j, names[k].display); if (names[k].latin[0]) mk_json_str(j, names[k].latin); for (a = 0; a < 4; a++) if (names[k].aliases[a][0]) mk_json_str(j, names[k].aliases[a]); } }
    mk_json_end_array(j);
    mk_json_kbool(j, "name_context", o.name_context);
    mk_json_kbool(j, "name_sweep", o.name_sweep);
    mk_json_kbool(j, "name_propagate", !run.no_name_propagate);
    mk_json_kbool(j, "name_mark_title", mark_title);
    mk_json_kint(j, "stop_words", n_stop);
    mk_json_kint(j, "allow_list", n_allow);
    mk_json_kbool(j, "alt_pass", !run.no_alt);
    mk_json_kbool(j, "nonpage", nonpage && !pages);
    mk_json_end_object(j);
    write_summary(j, hits, info, nhits, o.types);
    mk_json_key(j, "items");
    mk_pii_items_json(j, hits, info, nhits);
    mk_json_key(j, "fonts");
    mk_json_begin_object(j);
    mk_json_kbool(j, "ok", 1);                                                       /* a failed loader exits 3 above and prints nothing else */
    mk_json_kint(j, "cjk_requests", s->diag.fonts.cjk_requests);
    mk_json_kint(j, "cjk_failed", s->diag.fonts.cjk_failed);
    mk_json_end_object(j);
    mk_json_kbool(j, "unreliable", run.n_unreliable > 0);
    write_pages(j, "unreliable_pages", run.unreliable, run.n_unreliable);
    write_pages(j, "scanned_pages", run.scanned, run.n_scanned);
    mk_json_key(j, "ocr");
    mk_json_begin_object(j);
    mk_json_kbool(j, "requested", use_ocr);
    mk_json_kint(j, "pages_recognised", n_ocr > 0 ? n_ocr : 0);
    mk_json_key(j, "pages");
    mk_json_raw(j, use_ocr ? mk_json_cstr(&ocrj) : "[]");
    mk_json_end_object(j);
    mk_json_key(j, "warnings");
    mk_json_raw(j, mk_json_cstr(&warn));
    if (timing) {
        int ns = run.pages ? run.n_pages : np;
        mk_json_key(j, "timing");
        mk_json_begin_object(j);
        mk_json_kstr(j, "unit", "milliseconds; per page: mk_text_page (index) and the matchers; per 100 pages: the sum over each run of 100 scanned pages; QueryPerformanceCounter in the process; nearest-rank percentiles");
        mk_json_key(j, "passes");
        mk_json_begin_array(j);
        for (pass = 0; pass < passes; pass++) {
            double bl[100], sx = 0, sm = 0, *pg = (double *)malloc(((size_t)ns + 1) * sizeof *pg);
            int nb, scaled = 0;
            for (i = 0; i < ns; i++) { sx += pix[pass][i]; sm += pmt[pass][i]; if (pg) pg[i] = pix[pass][i] + pmt[pass][i]; }
            nb = blocks(pix[pass], pmt[pass], ns, bl, &scaled);
            mk_json_begin_object(j);
            mk_json_kint(j, "pass", pass + 1);
            mk_json_kint(j, "pages", ns);
            mk_json_kint(j, "working_set_after", (long long)pmem[pass]);
            mk_json_knum(j, "index_total", r4(sx)); mk_json_knum(j, "match_total", r4(sm)); mk_json_knum(j, "nonpage", r4(pnp[pass]));
            mk_json_knum(j, "propagate", r4(ppr[pass])); mk_json_kint(j, "propagated_names", pnn[pass]);
            mk_json_kint(j, "blocks", nb);
            mk_json_kbool(j, "block_scaled", scaled);
            mk_json_key(j, "block_ms");
            mk_json_begin_array(j);
            for (i = 0; i < nb; i++) { mk_json_num(j, r4(bl[i])); if (nall < 2000) allb[nall++] = bl[i]; }
            mk_json_end_array(j);
            if (nb) { double *c = (double *)malloc((size_t)nb * sizeof *c); if (c) { memcpy(c, bl, (size_t)nb * sizeof *c); mk_json_knum(j, "p50_per_100", r4(rank(c, nb, 0.5))); mk_json_knum(j, "p95_per_100", r4(rank(c, nb, 0.95))); free(c); } }
            if (pg && ns) { mk_json_knum(j, "page_p50", r4(rank(pg, ns, 0.5))); mk_json_knum(j, "page_p95", r4(rank(pg, ns, 0.95))); }
            free(pg);
            mk_json_end_object(j);
        }
        mk_json_end_array(j);
        if (nall) { mk_json_key(j, "all_blocks"); mk_json_begin_object(j); mk_json_kint(j, "n", nall); mk_json_knum(j, "p50", r4(rank(allb, nall, 0.5))); mk_json_knum(j, "p95", r4(rank(allb, nall, 0.95))); mk_json_end_object(j); }
        mk_json_end_object(j);
    }
    mk_json_end_object(j);
    rc = (warned || s->repaired) && strict ? MK_EXIT_WARN : MK_EXIT_OK;
done:
    if (pix) for (pass = 0; pass < passes; pass++) free(pix[pass]);
    if (pmt) for (pass = 0; pass < passes; pass++) free(pmt[pass]);
    free(pix); free(pmt); free(pnp); free(pages); free(allow);
    for (i = 0; i < n_stop; i++) free((void *)stops[i]);
    free(stops);
    mk_pii_run_free(&run);
    mk_pii_free(hits, nhits);
    free(info);
    mk_json_free(&warn);
    mk_json_free(&ocrj);
    if (s) mk_close(s);
    return rc;
}
