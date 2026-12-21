/* mk_cmd_ocr.c: CLI `ocr` (design 4.7, 5.4.5, WP-2.5): what the Windows OCR module reads on a page, for tests and for measuring.
 *
 *   ocr --probe                                       is the module here, which recognisers, the longest image side it takes
 *   ocr <in> [--pages R] [--lang ko|en-US] [--dpi N] [--words] [--force] [--password P]
 *
 *   per page      the page's image cover and whether it is a scan (SCANNED_PAGE), the language and resolution used, the bitmap size, the number
 *                 of words, lines and characters, the time to render and the time of the engine (QueryPerformanceCounter in the process), and
 *                 `text`: one line of text per line the engine found.
 *   --chars       adds `chars_detail`: [word index, x0, y0, x1, y1, sure] per character that the pixels gave a box (points, boundary 0 sure or guessed)
 *   --words       adds `words_detail`: [x0, y0, x1, y1, "text"] per word, in points of the page (origin top left), rounded to 0.01 pt.
 *
 * Nothing is written into the PDF and nothing is kept after the command. The index it builds is what `pii-scan --ocr` and `redact --ocr` use.
 * Exit codes: 0, 1 usage, 2 cannot open, 3 failed (OCR_UNAVAILABLE: no module or no recogniser for the language, OCR_FAILED). Pages are 1-based. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_priv.h"
#include "mk_text.h"
#include "mk_ocr.h"

static const char *k_usage = "ocr --probe | ocr <in> [--pages R] [--lang ko|en-US] [--dpi N] [--words] [--chars] [--force] [--password P]";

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

int mk_cmd_ocr(mk_cli *cli, int argc, char **argv)
{
    mk_json_out *j = &cli->out;
    const char *in = NULL, *password = NULL, *spec = NULL, *lang = NULL;
    int probe = 0, words = 0, chars = 0, force = 0, dpi = 0, i, np, npg, *pages = NULL, rc = 0;
    mk_session *s = NULL;
    mk_ocr_caps caps;
    mk_ocr_opts oo;
    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        int takes = strcmp(a, "--pages") == 0 || strcmp(a, "--lang") == 0 || strcmp(a, "--dpi") == 0 || strcmp(a, "--password") == 0;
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
            else {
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
        mk_json_kstr(j, "languages", caps.languages);
        mk_json_kint(j, "max_image_dimension", caps.max_image_dimension);
        if (!caps.ok) mk_json_kstr(j, "why", caps.why);
        mk_json_end_object(j);
        return 0;
    }
    if (!in) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "usage: %s", k_usage);
    if (!caps.ok) { snprintf(cli->message_ko, sizeof cli->message_ko, "이 PC에서는 글자 인식을 쓸 수 없습니다."); return mk_cli_fail(cli, MK_EXIT_FAILED, "OCR_UNAVAILABLE", "%s", caps.why); }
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
    oo.lang = lang; oo.dpi = dpi; oo.force = force;
    mk_cli_begin_ok(cli, "ocr");
    mk_json_kstr(j, "file", in);
    mk_json_kbool(j, "available", 1);
    mk_json_kstr(j, "languages", caps.languages);
    mk_json_kint(j, "max_image_dimension", caps.max_image_dimension);
    mk_json_key(j, "pages");
    mk_json_begin_array(j);
    for (i = 0; i < npg; i++) {
        mk_ocr_stats st;
        mk_textpage *t = NULL;
        const mk_ocr_word *w = NULL;
        int nw, k, scanned = 0;
        double cover = 0;
        char *txt;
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
        nw = mk_ocr_words(s, pages[i], &w);
        mk_json_begin_object(j);
        mk_json_kint(j, "page", pages[i] + 1);
        mk_json_kbool(j, "scanned", scanned);
        mk_json_knum(j, "image_cover", floor(cover * 10000.0 + 0.5) / 10000.0);
        mk_json_kstr(j, "lang", st.lang);
        mk_json_kint(j, "dpi", st.dpi);
        mk_json_kint(j, "width_px", st.width_px);
        mk_json_kint(j, "height_px", st.height_px);
        mk_json_kint(j, "words", st.words);
        mk_json_kint(j, "lines", st.lines);
        mk_json_kint(j, "chars", st.chars);
        if (st.has_angle) mk_json_knum(j, "text_angle", r2(st.angle)); else { mk_json_key(j, "text_angle"); mk_json_null(j); }
        mk_json_knum(j, "ms_render", r2(st.ms_render));
        mk_json_knum(j, "ms_ocr", r2(st.ms_ocr));
        mk_json_knum(j, "ms_total", r2(st.ms_total));
        txt = lines_text(w, nw);
        mk_json_kstr(j, "text", txt ? txt : "");
        free(txt);
        if (words) {
            mk_json_key(j, "words_detail");
            mk_json_begin_array(j);
            for (k = 0; k < nw; k++) {
                mk_json_begin_array(j);
                mk_json_num(j, r2(w[k].x0)); mk_json_num(j, r2(w[k].y0)); mk_json_num(j, r2(w[k].x1)); mk_json_num(j, r2(w[k].y1));
                mk_json_str(j, w[k].text);
                mk_json_end_array(j);
            }
            mk_json_end_array(j);
        }
        if (chars) {                                                       /* the characters as the pixels place them: [word, x0, y0, x1, y1, sure at the left boundary] */
            mk_json_key(j, "chars_detail");
            mk_json_begin_array(j);
            for (k = 0; k < nw; k++) {
                int q;
                for (q = 0; q < w[k].nch; q++) {
                    mk_json_begin_array(j);
                    mk_json_int(j, k);
                    mk_json_num(j, r2(w[k].cb[4 * q])); mk_json_num(j, r2(w[k].cb[4 * q + 1])); mk_json_num(j, r2(w[k].cb[4 * q + 2])); mk_json_num(j, r2(w[k].cb[4 * q + 3]));
                    mk_json_int(j, w[k].bsure[q]);
                    mk_json_end_array(j);
                }
            }
            mk_json_end_array(j);
        }
        mk_json_end_object(j);
    }
    mk_json_end_array(j);
    mk_json_end_object(j);
done:
    free(pages);
    if (s) mk_close(s);
    return rc;
}
