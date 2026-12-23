/* mk_cmd_ocr.c: CLI `ocr` (design 4.7, 5.4.5, WP-2.5; 1.1): what is read on a page, for tests and for measuring.
 *
 *   ocr --probe                                       which readers there are: the built-in one, and Windows' with its languages and the longest image side it takes
 *   ocr <in> [--pages R] [--engine all|builtin|windows] [--threads N] [--lang ko|en-US] [--dpi N] [--words] [--chars] [--force] [--password P]
 *
 *   per page      the page's image cover and whether it is a scan (SCANNED_PAGE), who read it, the resolution used, the bitmap size, the number
 *                 of words, lines and characters, the lines the engine is not sure of, the turn and tilt taken out, the time to render and the time of the reading, and
 *                 `readings`: per reading its name (builtin, builtin_red: once more with the red ink, windows) and `text`: one line per line that it found.
 *   --lang        for Windows' recogniser only.
 *   --chars       adds `chars_detail`: [word index, x0, y0, x1, y1, sure] per character that the pixels gave a box (points, boundary 0 sure or guessed)
 *   --words       adds `words_detail`: [x0, y0, x1, y1, "text"] per word, in points of the page (origin top left), rounded to 0.01 pt.
 *
 * Nothing is written into the PDF and nothing is kept after the command. The index it builds is what `pii-scan --ocr` and `redact --ocr` use.
 * Exit codes: 0, 1 usage, 2 cannot open, 3 failed (OCR_FAILED; with --engine windows also OCR_UNAVAILABLE, OCR_NO_LANGUAGE). Pages are 1-based. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_priv.h"
#include "mk_text.h"
#include "mk_ocr.h"

static const char *k_usage = "ocr --probe | ocr <in> [--pages R] [--engine all|builtin|windows] [--threads N] [--lang ko|en-US] [--dpi N] [--words] [--chars] [--force] [--password P]";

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
            if (n == cap) { int nc = cap ? cap * 2 : 16; int *nv = (int *)realloc(v, (size_t)nc * sizeof *nv); if (!nv) { free(v); return -1; } v = nv; cap = nc; }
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

static double r2(double v) { return floor(v * 100.0 + 0.5) / 100.0; }

/* One line of text per engine line, words separated by one space. malloc'd. */
static char *lines_text(const mk_ocr_word *w, int n)
{
    size_t cap = 16, len = 0;
    char *b;
    int i;
    for (i = 0; i < n; i++) cap += strlen(w[i].text) + 2;
    b = (char *)malloc(cap);
    if (!b) return NULL;
    for (i = 0; i < n; i++) {
        if (i > 0) b[len++] = w[i].line == w[i - 1].line ? ' ' : '\n';
        len += strlen(strcpy(b + len, w[i].text));
    }
    b[len] = '\0';
    return b;
}

static void num4(mk_json_out *j, const float b[4]) { int i; for (i = 0; i < 4; i++) mk_json_num(j, r2(b[i])); }

static void write_reading(mk_json_out *j, const char *name, const mk_ocr_word *w, int nw, const mk_ocr_map *m, int words, int chars)
{
    char *txt = lines_text(w, nw);
    float b[4];
    int k, q;
    mk_json_begin_object(j);
    mk_json_kstr(j, "by", name);
    mk_json_kstr(j, "text", txt ? txt : "");
    free(txt);
    if (words) {
        mk_json_key(j, "words_detail");
        mk_json_begin_array(j);
        for (k = 0; k < nw; k++) {
            mk_json_begin_array(j);
            mk_ocr_box(m, w[k].x0, w[k].y0, w[k].x1, w[k].y1, b);
            num4(j, b);
            mk_json_str(j, w[k].text);
            mk_json_end_array(j);
        }
        mk_json_end_array(j);
    }
    if (chars) {                                                           /* the characters as the pixels place them: [word, x0, y0, x1, y1, sure at the left boundary] */
        mk_json_key(j, "chars_detail");
        mk_json_begin_array(j);
        for (k = 0; k < nw; k++) {
            for (q = 0; q < w[k].nch; q++) {
                mk_json_begin_array(j);
                mk_json_int(j, k);
                mk_ocr_box(m, w[k].cb[4 * q], w[k].cb[4 * q + 1], w[k].cb[4 * q + 2], w[k].cb[4 * q + 3], b);
                num4(j, b);
                mk_json_int(j, w[k].bsure[q]);
                mk_json_end_array(j);
            }
        }
        mk_json_end_array(j);
    }
    mk_json_end_object(j);
}

int mk_cmd_ocr(mk_cli *cli, int argc, char **argv)
{
    mk_json_out *j = &cli->out;
    const char *in = NULL, *password = NULL, *spec = NULL, *lang = NULL;
    int probe = 0, words = 0, chars = 0, force = 0, dpi = 0, engines = 0, threads = 0, i, np, npg, *pages = NULL, rc = 0;
    mk_session *s = NULL;
    mk_ocr_caps caps;
    mk_ocr_opts oo;
    double ms_all = 0;
    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        int takes = strcmp(a, "--pages") == 0 || strcmp(a, "--lang") == 0 || strcmp(a, "--dpi") == 0 || strcmp(a, "--password") == 0 || strcmp(a, "--engine") == 0 || strcmp(a, "--threads") == 0;
        if (a[0] != '-' || !a[1]) {
            if (in) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "unexpected argument '%s'. usage: %s", a, k_usage);
            in = a;
        } else if (takes) {
            const char *v;
            if (i + 1 >= argc) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "option '%s' needs a value. usage: %s", a, k_usage);
            v = argv[++i];
            if (strcmp(a, "--pages") == 0) spec = v;
            else if (strcmp(a, "--lang") == 0) lang = v;
            else if (strcmp(a, "--password") == 0) password = v;
            else if (strcmp(a, "--threads") == 0) { threads = atoi(v); if (threads < 1 || threads > 6) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--threads takes 1 to 6"); }
            else if (strcmp(a, "--engine") == 0) {
                engines = strcmp(v, "all") == 0 ? MK_OCR_BUILTIN | MK_OCR_WINDOWS : strcmp(v, "builtin") == 0 ? MK_OCR_BUILTIN : strcmp(v, "windows") == 0 ? MK_OCR_WINDOWS : 0;
                if (!engines) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--engine takes all, builtin or windows");
            } else {
                char *end;
                long d = strtol(v, &end, 10);
                if (*end || d < 50 || d > 600) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--dpi takes 50 to 600");
                dpi = (int)d;
            }
        } else if (strcmp(a, "--probe") == 0) probe = 1;
        else if (strcmp(a, "--words") == 0) words = 1;
        else if (strcmp(a, "--chars") == 0) chars = 1;
        else if (strcmp(a, "--force") == 0) force = 1;
        else return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "unknown option '%s'. usage: %s", a, k_usage);
    }
    mk_ocr_probe(&caps);
    if (probe) {
        mk_cli_begin_ok(cli, "ocr");
        mk_json_kbool(j, "available", caps.ok);
        mk_json_kstr(j, "builtin", caps.builtin);
        mk_json_kbool(j, "windows", caps.windows);
        mk_json_kstr(j, "languages", caps.languages);
        mk_json_kint(j, "max_image_dimension", caps.max_image_dimension);
        if (!caps.windows) mk_json_kstr(j, "why", caps.why);
        mk_json_end_object(j);
        return 0;
    }
    if (!in) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "usage: %s", k_usage);
    if (engines == MK_OCR_WINDOWS && !caps.windows) { snprintf(cli->message_ko, sizeof cli->message_ko, "이 PC에서는 Windows 글자 인식을 쓸 수 없습니다."); return mk_cli_fail(cli, MK_EXIT_FAILED, "OCR_UNAVAILABLE", "%s", caps.why); }
    if (mk_open(in, password, &s) != MK_OK) return open_failed(cli);
    np = mk_page_count(s);
    if (spec) {
        npg = parse_pages(spec, np, &pages);
        if (npg <= 0) {
            rc = npg == -2 ? mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--pages starts beyond the last page (%d pages)", np)
                           : mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--pages '%s' is not a page range like 3 or 1-5,9", spec);
            goto done;
        }
    } else {
        npg = np;
        pages = (int *)malloc((size_t)(np > 0 ? np : 1) * sizeof *pages);
        if (!pages) { rc = mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory"); goto done; }
        for (i = 0; i < np; i++) pages[i] = i;
    }
    memset(&oo, 0, sizeof oo);
    oo.lang = lang; oo.dpi = dpi; oo.force = force; oo.engines = engines; oo.threads = threads;
    {                                                                      /* all of them at once, so that several threads read; a page that fails is asked for again below, and says why */
        double t0 = mk_os_now_ms();
        if (mk_ocr_read_pages(s, pages, npg, &oo, NULL, NULL) != 0) { rc = mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "%s", mk_last_error(s)); goto done; }
        ms_all = mk_os_now_ms() - t0;
        oo.force = 0;
    }
    mk_cli_begin_ok(cli, "ocr");
    mk_json_kstr(j, "file", in);
    mk_json_kbool(j, "available", 1);
    mk_json_kstr(j, "builtin", caps.builtin);
    mk_json_kbool(j, "windows", caps.windows);
    mk_json_kstr(j, "languages", caps.languages);
    mk_json_kint(j, "max_image_dimension", caps.max_image_dimension);
    mk_json_knum(j, "ms_all", r2(ms_all));
    mk_json_key(j, "pages");
    mk_json_begin_array(j);
    for (i = 0; i < npg; i++) {
        mk_ocr_stats st;
        mk_textpage *t = NULL;
        int k, scanned = 0;
        double cover = 0;
        mk_status ms;
        if (mk_text_page(s, pages[i], MK_TEXT_NO_ALT, &t) == MK_OK) { scanned = t->scanned; cover = t->image_cover; mk_text_free(t); }
        ms = mk_ocr_page(s, pages[i], &oo, &st);
        if (ms != MK_OK) {
            const char *err = mk_last_error(s), *msg = strstr(err, ": ");
            char code[32];
            size_t n = msg ? (size_t)(msg - err) : 0;
            if (n == 0 || n >= sizeof code) { snprintf(code, sizeof code, "OCR_FAILED"); msg = NULL; }
            else { memcpy(code, err, n); code[n] = '\0'; }
            rc = mk_cli_fail(cli, MK_EXIT_FAILED, code, "page %d: %s", pages[i] + 1, msg ? msg + 2 : err);
            goto done;
        }
        mk_json_begin_object(j);
        mk_json_kint(j, "page", pages[i] + 1);
        mk_json_kbool(j, "scanned", scanned);
        mk_json_knum(j, "image_cover", floor(cover * 10000.0 + 0.5) / 10000.0);
        mk_ocr_stats_json(j, &st);
        mk_json_kint(j, "width_px", st.width_px);
        mk_json_kint(j, "height_px", st.height_px);
        mk_json_key(j, "readings");
        mk_json_begin_array(j);
        for (k = 0; k < MK_OCR_READS; k++) {
            static const char *const names[MK_OCR_READS] = { "builtin", "builtin_red", "windows", "builtin_half", "builtin_quarter", "builtin_eighth" };
            const mk_ocr_word *w = NULL;
            mk_ocr_map m;
            int nw = mk_ocr_words(s, pages[i], k, &w, &m);
            if (nw > 0) write_reading(j, names[k], w, nw, &m, words, chars);
        }
        mk_json_end_array(j);
        mk_json_end_object(j);
    }
    mk_json_end_array(j);
    mk_json_end_object(j);
done:
    free(pages);
    if (s) mk_close(s);
    return rc;
}
