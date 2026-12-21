/* mk_cmd_stamp.c: the CLI commands stamp and unstamp (design 4.7, WP-1.10).
 *
 *   stamp <in> -o <out> (--watermark T | --header T | --footer T | --pageno FMT | --bates P{000001}S | --image F)
 *         [--font NAME] [--bold] [--size PT] [--opacity 0..1] [--angle diag|DEG] [--color RRGGBB]
 *         [--anchor tl|tc|tr|ml|c|mr|bl|bc|br] [--margin-x MM] [--margin-y MM]
 *         [--pages R] [--odd | --even] [--skip-first N] [--start N] [--bates-start N] [--under] [--tile]
 *         [--overwrite] [--password P]
 *   unstamp <in> -o <out> (--id ID | --all) [--overwrite] [--password P]
 *   unstamp <in> --list [--password P]
 *
 * Text tokens: {page} {pages} {date} {file} {bates}. --pageno FMT is the text of the page number ("{page}", "Page {page} of {pages}");
 * --bates P{000001}S is prefix P, six digits, counting from 1, suffix S (--bates-start N overrides the 1, so that a second file can
 * go on where the first ended). --start N numbers the first stamped page N; without it the number is the page's place in the file.
 * Every command opens the file, makes one journal operation and saves through mk_save. Exit codes as 4.7: 1 usage, 2 the input cannot
 * be opened, 3 the operation failed (font, glyph, nothing to stamp, no such stamp), 4 the saved copy failed validation. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_priv.h"
#include "mk_stamp.h"

typedef struct { const char *name; int has_value; const char *val; int seen; } sopt;

static int parse(mk_cli *cli, int argc, char **argv, sopt *o, int no, const char **pos, int maxpos, int *npos, const char *usage)
{
    int i, k;
    *npos = 0;
    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (a[0] == '-' && a[1] != '\0' && !(a[1] >= '0' && a[1] <= '9') && !(a[1] == '.' )) {
            for (k = 0; k < no && strcmp(o[k].name, a) != 0; k++) { }
            if (k == no) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "unknown option '%s'. usage: %s", a, usage);
            if (o[k].has_value) {
                if (i + 1 >= argc) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "option '%s' needs a value. usage: %s", a, usage);
                o[k].val = argv[++i];
            }
            o[k].seen++;
        } else {
            if (*npos >= maxpos) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "unexpected argument '%s'. usage: %s", a, usage);
            pos[(*npos)++] = a;
        }
    }
    return 0;
}

static sopt *find(sopt *o, int no, const char *name) { int i; for (i = 0; i < no; i++) if (strcmp(o[i].name, name) == 0) return &o[i]; return NULL; }
#define SEEN(o, no, n) (find((o), (no), (n))->seen > 0)
#define VAL(o, no, n)  (find((o), (no), (n))->seen > 0 ? find((o), (no), (n))->val : NULL)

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

static int fail_session(mk_cli *cli, mk_session *s, mk_status st)
{
    const char *e = mk_last_error(s);
    int code = strncmp(e, "PAGE_RANGE: ", 12) == 0 || strncmp(e, "USAGE: ", 7) == 0 ? MK_EXIT_USAGE : st == MK_E_VERIFY_FAILED ? MK_EXIT_VERIFY : MK_EXIT_FAILED;
    return fail_from_error(cli, code, e);
}

static int num_arg(mk_cli *cli, const char *opt, const char *v, double lo, double hi, double *out)
{
    char *end;
    double d = strtod(v, &end);
    if (end == v || *end || d < lo || d > hi) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "%s takes a number from %g to %g, not '%s'", opt, lo, hi, v);
    *out = d;
    return 0;
}

static int parse_colour(const char *v, float rgb[3])
{
    unsigned c = 0;
    int i;
    if (*v == '#') v++;
    if (strlen(v) != 6) return -1;
    for (i = 0; i < 6; i++) {
        char ch = v[i];
        unsigned d = ch >= '0' && ch <= '9' ? (unsigned)(ch - '0') : ch >= 'a' && ch <= 'f' ? (unsigned)(ch - 'a' + 10) : ch >= 'A' && ch <= 'F' ? (unsigned)(ch - 'A' + 10) : 99u;
        if (d > 15) return -1;
        c = c * 16 + d;
    }
    rgb[0] = (float)((c >> 16) & 255) / 255.0f; rgb[1] = (float)((c >> 8) & 255) / 255.0f; rgb[2] = (float)(c & 255) / 255.0f;
    return 0;
}

static int parse_anchor(const char *v)
{
    static const char *const names[] = { "tl", "tc", "tr", "ml", "c", "mr", "bl", "bc", "br" };
    int i;
    for (i = 0; i < 9; i++) if (strcmp(v, names[i]) == 0) return i;
    return -1;
}

static int open_main(mk_cli *cli, const char *path, const char *pw, mk_session **s)
{
    if (mk_open(path, pw, s) != MK_OK) return fail_from_error(cli, MK_EXIT_OPEN, mk_last_error(NULL));
    return 0;
}

static int save_and_report(mk_cli *cli, mk_session *s, const char *target, int overwrite, mk_json_out *rep)
{
    mk_save_opts so;
    mk_status st;
    mk_save_opts_init(&so);
    so.allow_overwrite = overwrite;
    mk_json_init(rep);
    st = mk_save(s, target, &so, rep, NULL);
    if (st != MK_OK) { mk_json_free(rep); return fail_session(cli, s, st); }
    return 0;
}

int mk_cmd_stamp(mk_cli *cli, int argc, char **argv)
{
    static const char *usage = "stamp <in> -o <out> (--watermark T | --header T | --footer T | --pageno FMT | --bates P{000001}S | --image F) "
                               "[--font NAME] [--bold] [--size PT] [--opacity 0..1] [--angle diag|DEG] [--color RRGGBB] [--anchor tl|tc|tr|ml|c|mr|bl|bc|br] "
                               "[--margin-x MM] [--margin-y MM] [--pages R] [--odd | --even] [--skip-first N] [--start N] [--bates-start N] [--under] [--tile] "
                               "[--overwrite] [--password P]";
    sopt o[] = { { "-o", 1, NULL, 0 }, { "--watermark", 1, NULL, 0 }, { "--header", 1, NULL, 0 }, { "--footer", 1, NULL, 0 }, { "--pageno", 1, NULL, 0 },
                 { "--bates", 1, NULL, 0 }, { "--image", 1, NULL, 0 }, { "--font", 1, NULL, 0 }, { "--bold", 0, NULL, 0 }, { "--size", 1, NULL, 0 },
                 { "--opacity", 1, NULL, 0 }, { "--angle", 1, NULL, 0 }, { "--color", 1, NULL, 0 }, { "--anchor", 1, NULL, 0 }, { "--margin-x", 1, NULL, 0 },
                 { "--margin-y", 1, NULL, 0 }, { "--pages", 1, NULL, 0 }, { "--odd", 0, NULL, 0 }, { "--even", 0, NULL, 0 }, { "--skip-first", 1, NULL, 0 },
                 { "--start", 1, NULL, 0 }, { "--bates-start", 1, NULL, 0 }, { "--under", 0, NULL, 0 }, { "--tile", 0, NULL, 0 }, { "--overwrite", 0, NULL, 0 },
                 { "--password", 1, NULL, 0 } };
    const int no = (int)(sizeof o / sizeof o[0]);
    static const struct { const char *opt; int kind; } kinds[] = { { "--watermark", MK_STAMP_WATERMARK }, { "--header", MK_STAMP_HEADER }, { "--footer", MK_STAMP_FOOTER },
                                                                  { "--pageno", MK_STAMP_PAGENO }, { "--bates", MK_STAMP_BATES }, { "--image", MK_STAMP_IMAGE } };
    const char *pos[1], *text = NULL;
    int npos, rc, i, kind = 0, nkinds = 0, n0;
    double d;
    mk_stamp st;
    mk_stamp_ext ex;
    mk_stamp_result res;
    mk_session *s = NULL;
    mk_json_out rep, *j = &cli->out;
    mk_status ms;
    double t0, t1;
    char tk[8][24];
    int nt = 0;

    if ((rc = parse(cli, argc, argv, o, no, pos, 1, &npos, usage)) != 0) return rc;
    if (npos != 1 || !SEEN(o, no, "-o")) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "usage: %s", usage);
    for (i = 0; i < 6; i++) if (SEEN(o, no, kinds[i].opt)) { kind = kinds[i].kind; text = VAL(o, no, kinds[i].opt); nkinds++; }
    if (nkinds != 1) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "give exactly one of --watermark, --header, --footer, --pageno, --bates, --image. usage: %s", usage);
    if (SEEN(o, no, "--odd") && SEEN(o, no, "--even")) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--odd and --even exclude each other");

    mk_stamp_init(&st, kind);
    memset(&ex, 0, sizeof ex);
    if (kind == MK_STAMP_IMAGE) snprintf(st.image_path, sizeof st.image_path, "%s", text);
    else if (kind == MK_STAMP_BATES) {
        char pre[32], suf[32];
        int digits, start;
        if (mk_stamp_parse_bates(text, pre, sizeof pre, suf, sizeof suf, &digits, &start) != 0)
            return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--bates takes a pattern such as ABC-{000001}, with the digits inside the braces (prefix and suffix up to 31 characters)");
        snprintf(st.bates_prefix, sizeof st.bates_prefix, "%s", pre);
        snprintf(st.bates_suffix, sizeof st.bates_suffix, "%s", suf);
        st.bates_digits = digits;
        st.bates_start = start;
    } else if (strlen(text) >= sizeof st.text) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "the stamp text is longer than %d bytes", (int)sizeof st.text - 1);
    else if (text[0]) snprintf(st.text, sizeof st.text, "%s", text);

    if (SEEN(o, no, "--font")) {
        if (strlen(VAL(o, no, "--font")) >= sizeof st.font_family) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "the font name is too long");
        snprintf(st.font_family, sizeof st.font_family, "%s", VAL(o, no, "--font"));
    }
    st.bold = SEEN(o, no, "--bold");
    if (SEEN(o, no, "--size")) { if ((rc = num_arg(cli, "--size", VAL(o, no, "--size"), 0, 1999, &d)) != 0) return rc; st.size = (float)d; }
    if (SEEN(o, no, "--opacity")) { if ((rc = num_arg(cli, "--opacity", VAL(o, no, "--opacity"), 0.01, 1, &d)) != 0) return rc; st.opacity = (float)d; }
    if (SEEN(o, no, "--angle")) {
        if (strcmp(VAL(o, no, "--angle"), "diag") == 0) st.angle = MK_ANGLE_DIAGONAL;
        else { if ((rc = num_arg(cli, "--angle", VAL(o, no, "--angle"), -360, 360, &d)) != 0) return rc; st.angle = (float)d; }
    }
    if (SEEN(o, no, "--color") && parse_colour(VAL(o, no, "--color"), st.rgb) != 0) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--color takes six hexadecimal digits such as C00000");
    if (SEEN(o, no, "--anchor") && (st.anchor = parse_anchor(VAL(o, no, "--anchor"))) < 0) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--anchor takes tl, tc, tr, ml, c, mr, bl, bc or br");
    if (SEEN(o, no, "--margin-x")) { if ((rc = num_arg(cli, "--margin-x", VAL(o, no, "--margin-x"), 0, 499, &d)) != 0) return rc; st.margin_x_mm = (float)d; }
    if (SEEN(o, no, "--margin-y")) { if ((rc = num_arg(cli, "--margin-y", VAL(o, no, "--margin-y"), 0, 499, &d)) != 0) return rc; st.margin_y_mm = (float)d; }
    if (SEEN(o, no, "--pages")) {
        if (strlen(VAL(o, no, "--pages")) >= sizeof st.page_range) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "the page list is too long");
        snprintf(st.page_range, sizeof st.page_range, "%s", VAL(o, no, "--pages"));
    }
    st.odd_even = SEEN(o, no, "--odd") ? MK_STAMP_ODD : SEEN(o, no, "--even") ? MK_STAMP_EVEN : MK_STAMP_ALL;
    if (SEEN(o, no, "--skip-first")) { if ((rc = num_arg(cli, "--skip-first", VAL(o, no, "--skip-first"), 0, 100000, &d)) != 0) return rc; st.skip_first = (int)d; }
    if (SEEN(o, no, "--start")) { if ((rc = num_arg(cli, "--start", VAL(o, no, "--start"), 1, 1000000, &d)) != 0) return rc; ex.page_start = (int)d; }
    if (SEEN(o, no, "--bates-start")) {
        if (kind != MK_STAMP_BATES && !strstr(st.text, "{bates}")) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--bates-start needs --bates (or a text that contains {bates})");
        if ((rc = num_arg(cli, "--bates-start", VAL(o, no, "--bates-start"), 0, 2000000000.0, &d)) != 0) return rc;
        st.bates_start = (int)d;
    }
    st.under = SEEN(o, no, "--under");
    st.tile = SEEN(o, no, "--tile");

    if (kind != MK_STAMP_IMAGE && kind != MK_STAMP_BATES) nt = mk_stamp_unknown_tokens(st.text, tk, 8);
    if ((rc = open_main(cli, pos[0], VAL(o, no, "--password"), &s)) != 0) return rc;
    n0 = mk_page_count(s);
    t0 = mk_os_now_ms();
    ms = mk_stamp_apply_ex(s, &st, &ex, &res);
    t1 = mk_os_now_ms();
    if (ms != MK_OK) { rc = fail_session(cli, s, ms); goto done; }
    if ((rc = save_and_report(cli, s, VAL(o, no, "-o"), SEEN(o, no, "--overwrite"), &rep)) != 0) goto done;
    mk_cli_begin_ok(cli, "stamp");
    mk_json_kstr(j, "file", pos[0]);
    mk_json_kstr(j, "output", VAL(o, no, "-o"));
    mk_json_kint(j, "pages_in", n0);
    mk_json_key(j, "stamp");
    mk_json_begin_object(j);
    mk_json_kstr(j, "id", res.id);
    mk_json_kstr(j, "kind", kinds[kind - 1].opt + 2);
    mk_json_kint(j, "pages", res.pages);
    mk_json_kint(j, "xobjects", res.xobjects);
    mk_json_kint(j, "fonts", res.fonts);
    mk_json_kint(j, "streams", res.streams);
    mk_json_knum(j, "apply_ms", t1 - t0);
    mk_json_end_object(j);
    mk_json_key(j, "save");
    mk_json_raw(j, mk_json_cstr(&rep));
    if (nt > 0) {                                                /* WP-2.9 (C70): a word in braces that is not a token is printed as typed; the command goes on */
        char list[200] = "", msg[420];
        mk_json_key(j, "warnings");
        mk_json_begin_array(j);
        mk_json_begin_object(j);
        mk_json_kstr(j, "code", "STAMP_UNKNOWN_TOKEN");
        mk_json_key(j, "tokens");
        mk_json_begin_array(j);
        for (i = 0; i < nt; i++) { mk_json_str(j, tk[i]); snprintf(list + strlen(list), sizeof list - strlen(list), "%s%s", i ? ", " : "", tk[i]); }
        mk_json_end_array(j);
        mk_json_kstr(j, "valid", MK_STAMP_TOKENS);
        snprintf(msg, sizeof msg, "The stamp text has %s, which is not a token, so it is printed as typed on every page. The tokens are %s.", list, MK_STAMP_TOKENS);
        mk_json_kstr(j, "message", msg);
        mk_json_end_object(j);
        mk_json_end_array(j);
        mk_cli_warn_stderr(msg);
    }
    mk_json_end_object(j);
    mk_json_free(&rep);
    rc = MK_EXIT_OK;
done:
    mk_close(s);
    return rc;
}

int mk_cmd_unstamp(mk_cli *cli, int argc, char **argv)
{
    static const char *usage = "unstamp <in> -o <out> (--id ID | --all) [--overwrite] [--password P]   |   unstamp <in> --list [--password P]";
    sopt o[] = { { "-o", 1, NULL, 0 }, { "--id", 1, NULL, 0 }, { "--all", 0, NULL, 0 }, { "--list", 0, NULL, 0 }, { "--overwrite", 0, NULL, 0 }, { "--password", 1, NULL, 0 } };
    const int no = (int)(sizeof o / sizeof o[0]);
    const char *pos[1];
    int npos, rc, n0;
    mk_session *s = NULL;
    mk_json_out rep, lst, *j = &cli->out;
    mk_status ms;

    if ((rc = parse(cli, argc, argv, o, no, pos, 1, &npos, usage)) != 0) return rc;
    if (npos != 1) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "usage: %s", usage);
    if (SEEN(o, no, "--list")) {
        if (SEEN(o, no, "-o") || SEEN(o, no, "--id") || SEEN(o, no, "--all")) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--list reads only. usage: %s", usage);
        if ((rc = open_main(cli, pos[0], VAL(o, no, "--password"), &s)) != 0) return rc;
        mk_json_init(&lst);
        ms = mk_stamp_list(s, &lst);
        if (ms != MK_OK) rc = fail_session(cli, s, ms);
        else {
            mk_cli_begin_ok(cli, "unstamp");
            mk_json_kstr(j, "file", pos[0]);
            mk_json_key(j, "stamps");
            mk_json_raw(j, mk_json_cstr(&lst));
            mk_json_end_object(j);
            rc = MK_EXIT_OK;
        }
        mk_json_free(&lst);
        mk_close(s);
        return rc;
    }
    if (!SEEN(o, no, "-o") || (SEEN(o, no, "--id") == SEEN(o, no, "--all"))) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "give -o and exactly one of --id and --all. usage: %s", usage);
    if ((rc = open_main(cli, pos[0], VAL(o, no, "--password"), &s)) != 0) return rc;
    n0 = mk_page_count(s);
    mk_json_init(&lst);
    ms = mk_stamp_list(s, &lst);                                 /* what the document had, for the report */
    if (ms == MK_OK) ms = mk_stamp_remove(s, SEEN(o, no, "--all") ? NULL : VAL(o, no, "--id"));
    if (ms != MK_OK) { rc = fail_session(cli, s, ms); goto done; }
    if ((rc = save_and_report(cli, s, VAL(o, no, "-o"), SEEN(o, no, "--overwrite"), &rep)) != 0) goto done;
    mk_cli_begin_ok(cli, "unstamp");
    mk_json_kstr(j, "file", pos[0]);
    mk_json_kstr(j, "output", VAL(o, no, "-o"));
    mk_json_kint(j, "pages_in", n0);
    if (SEEN(o, no, "--id")) mk_json_kstr(j, "removed", VAL(o, no, "--id")); else mk_json_kstr(j, "removed", "*");
    mk_json_key(j, "before");
    mk_json_raw(j, mk_json_cstr(&lst));
    mk_json_key(j, "save");
    mk_json_raw(j, mk_json_cstr(&rep));
    mk_json_end_object(j);
    mk_json_free(&rep);
    rc = MK_EXIT_OK;
done:
    mk_json_free(&lst);
    mk_close(s);
    return rc;
}
