/* mk_cmd_annot.c: CLI annots, compress, encrypt, decrypt, flatten (design 4.7, 5.8, 5.12; WP-1.12).
 *
 *   annots <in> [list] [--page N] [--password P]                            the annotations (JSON)
 *   annots <in> --export csv|md|txt -o <file> [--overwrite]                  comments file: page, type, author, date, comment, highlighted text
 *   annots <in> add -o <out> --type highlight|underline|strike|note|text|rect|image --page N [options]
 *   annots <in> delete -o <out> (--id ID | --name NM) [--page N]
 *   annots <in> set -o <out> (--id ID | --name NM) --key contents|author|color|opacity|rect --value V [--page N]
 *   annots <in> -o <out> --plan plan.json                                    several operations, one save: [{"op":"add","type":...},...]
 *
 *     add options  highlight, underline, strike: --find TEXT [--occurrence K|all] | --rect x0,y0,x1,y1 | --quads "8 numbers;8 numbers" ; --note TEXT
 *                  note: --at x,y --text TEXT      text: --rect x0,y0,x1,y1 --text TEXT [--font FAMILY] [--size PT]
 *                  rect: --rect x0,y0,x1,y1 [--width W]      image: --image FILE (--rect x0,y0,x1,y1 | --at x,y --width W)
 *                  all: [--color r,g,b | #rrggbb] [--opacity F] [--author NAME]; pages are 1-based, coordinates are page space in points
 *   compress <in> -o <out> [--preset screen|print]       encrypt <in> -o <out> [--user-pw U] [--owner-pw O] [--permissions all|none|print,copy,...]
 *   decrypt <in> -o <out>                                flatten <in> -o <out> [--no-annots] [--no-forms]
 *   every command: [--password P] [--overwrite]. Test switch: --test-full-fonts (annots: embed a text box's font whole, as another program might have left it).
 * One JSON document; exit codes as 4.7 (1 usage, 2 cannot open, 3 failed). Annotation ids are object numbers and change at every save, so the
 * results name annotations by /NM, which survives saving. A plan is applied in order and saved once; a failure writes nothing. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_priv.h"
#include "mk_text.h"

/* ---------------------------------------------------------------- arguments: --key value pairs, flags without value, up to 2 positionals */

#define KV_MAX 40
typedef struct { const char *k[KV_MAX], *v[KV_MAX]; int n; char pool[8192]; size_t pool_n; } kvs;

static const char *kv_get(const kvs *a, const char *key)
{
    int i;
    for (i = 0; i < a->n; i++) if (strcmp(a->k[i], key) == 0) return a->v[i];
    return NULL;
}

static int parse_args(mk_cli *cli, int argc, char **argv, const char *const *flags, kvs *a, const char **pos, int maxpos, int *npos, const char *usage)
{
    int i, j;
    *npos = 0;
    for (i = 1; i < argc; i++) {
        const char *s = argv[i];
        if (s[0] == '-' && s[1] != '\0' && !(s[1] >= '0' && s[1] <= '9')) {
            const char *key = s[1] == '-' ? s + 2 : s + 1;
            int is_flag = 0;
            for (j = 0; flags[j]; j++) if (strcmp(flags[j], key) == 0) is_flag = 1;
            if (a->n == KV_MAX) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "too many options. usage: %s", usage);
            a->k[a->n] = key;
            if (is_flag) a->v[a->n] = "1";
            else if (i + 1 < argc) a->v[a->n] = argv[++i];
            else return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "option '%s' needs a value. usage: %s", s, usage);
            a->n++;
        } else {
            if (*npos >= maxpos) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "unexpected argument '%s'. usage: %s", s, usage);
            pos[(*npos)++] = s;
        }
    }
    return 0;
}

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
    int code = strncmp(e, "PAGE_RANGE: ", 12) == 0 || strncmp(e, "USAGE: ", 7) == 0 || strncmp(e, "PASSWORD_CHARACTERS: ", 21) == 0 ? MK_EXIT_USAGE : st == MK_E_VERIFY_FAILED ? MK_EXIT_VERIFY : MK_EXIT_FAILED;
    return fail_from_error(cli, code, e);
}

static int parse_nums(const char *s, float *out, int n)
{
    char *end;
    int i;
    if (s && s[0] == '#' && strlen(s) == 7 && n == 3) {
        unsigned v = (unsigned)strtoul(s + 1, &end, 16);
        if (*end) return -1;
        out[0] = (float)((v >> 16) & 255) / 255.0f; out[1] = (float)((v >> 8) & 255) / 255.0f; out[2] = (float)(v & 255) / 255.0f;
        return 0;
    }
    for (i = 0; i < n; i++) {
        if (!s || !*s) return -1;
        out[i] = (float)strtod(s, &end);
        if (end == s) return -1;
        s = *end == ',' ? end + 1 : end;
    }
    return *s ? -1 : 0;
}

/* Options are taken as they come, so a misspelt one would be ignored silently: every command lists the keys it knows. */
static int check_keys(mk_cli *cli, const kvs *a, const char *known, const char *usage)
{
    int i;
    for (i = 0; i < a->n; i++) {
        size_t n = strlen(a->k[i]);
        const char *p = known;
        int ok = 0;
        while ((p = strstr(p, a->k[i])) != NULL) {
            if ((p == known || p[-1] == ' ') && (p[n] == ' ' || p[n] == '\0')) { ok = 1; break; }
            p += n;
        }
        if (!ok) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "unknown option '--%s'. usage: %s", a->k[i], usage);
    }
    return 0;
}

/* Opens the input; on failure returns the exit code of the error document, else 0. */
static int open_in(mk_cli *cli, const char *path, const kvs *a, mk_session **s)
{
    if (mk_open(path, kv_get(a, "password"), s) != MK_OK) return fail_from_error(cli, MK_EXIT_OPEN, mk_last_error(NULL));
    return 0;
}

/* Saves to -o and returns the save report (JSON text in rep, owned by the caller). */
static int save_out(mk_cli *cli, mk_session *s, const kvs *a, mk_save_opts *so, mk_json_out *rep)
{
    mk_status st;
    so->allow_overwrite = kv_get(a, "overwrite") != NULL;
    st = mk_save(s, kv_get(a, "o"), so, rep, NULL);
    return st == MK_OK ? 0 : fail_session(cli, s, st);
}

static long long report_int(const mk_json_out *rep, const char *key)
{
    char err[64];
    mk_jv *v = mk_json_parse(mk_json_cstr(rep), strlen(mk_json_cstr(rep)), err, sizeof err);
    long long n = -1;
    if (v) { const mk_jv *f = mk_jv_get(v, key); if (f) n = (long long)mk_jv_num(f); mk_jv_free(v); }
    return n;
}

static int count_annots(mk_session *s)
{
    mk_json_out j;
    char err[64];
    mk_jv *v;
    int n = -1;
    mk_json_init(&j);
    if (mk_annot_list(s, -1, &j) == MK_OK && (v = mk_json_parse(mk_json_cstr(&j), strlen(mk_json_cstr(&j)), err, sizeof err)) != NULL) { n = (int)mk_jv_size(v); mk_jv_free(v); }
    mk_json_free(&j);
    return n;
}

/* ---------------------------------------------------------------- one annotation operation */

static int to_page(const kvs *a, mk_session *s, int *page)
{
    const char *v = kv_get(a, "page");
    char *end;
    long p;
    if (!v) return -1;
    p = strtol(v, &end, 10);
    if (*end || p < 1 || p > mk_page_count(s)) return -2;
    *page = (int)p - 1;
    return 0;
}

static void jstr_names(mk_json_out *j, char names[][24], int n)
{
    int i;
    mk_json_key(j, "names");
    mk_json_begin_array(j);
    for (i = 0; i < n; i++) mk_json_str(j, names[i]);
    mk_json_end_array(j);
}

/* Which annotation: --name NM (any page) or --id ID with --page. */
static int locate(mk_cli *cli, mk_session *s, const kvs *a, int *page, int *id)
{
    const char *nm = kv_get(a, "name"), *sid = kv_get(a, "id");
    int r;
    if (nm) return mk_annot_find(s, nm, page, id) == MK_OK ? 0 : fail_session(cli, s, MK_E_ARG);
    if (!sid) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "name the annotation with --name NM or --id ID --page N");
    *id = atoi(sid);
    r = to_page(a, s, page);
    if (r) return mk_cli_fail(cli, MK_EXIT_USAGE, r == -1 ? "USAGE" : "PAGE_RANGE", "--id needs --page N inside the document");
    return 0;
}

static int run_op(mk_cli *cli, mk_session *s, const kvs *a, const char *op, mk_json_out *j)
{
    int page = 0, id = 0, r;
    mk_status st = MK_OK;
    char one[1][24], (*names)[24] = one, (*many)[24] = NULL;
    int nn = 0;
    const char *type = kv_get(a, "type"), *color = kv_get(a, "color");
    float rgb[3], opacity = 0, rect[4], at[2], quads[8 * 64];
    int has_rgb = color != NULL, nq = 0;
    if (kv_get(a, "author")) mk_annot_set_default_author(kv_get(a, "author"));
    if (has_rgb && parse_nums(color, rgb, 3) != 0) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--color is r,g,b (0..1) or #rrggbb");
    if (kv_get(a, "opacity") && parse_nums(kv_get(a, "opacity"), &opacity, 1) != 0) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--opacity is a number from 0 to 1");
    mk_json_begin_object(j);
    mk_json_kstr(j, "op", op);

    if (strcmp(op, "delete") == 0 || strcmp(op, "set") == 0) {
        if ((r = locate(cli, s, a, &page, &id)) != 0) return r;
        if (strcmp(op, "delete") == 0) st = mk_annot_delete(s, page, id);
        else {
            if (!kv_get(a, "key") || !kv_get(a, "value")) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "set needs --key and --value");
            st = mk_annot_set(s, page, id, kv_get(a, "key"), kv_get(a, "value"));
        }
        if (st != MK_OK) return fail_session(cli, s, st);
        mk_json_kint(j, "page", page + 1);
        mk_json_end_object(j);
        return 0;
    }
    if (strcmp(op, "add") != 0 || !type) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "an operation is add (with --type), delete or set");
    if ((r = to_page(a, s, &page)) != 0) return mk_cli_fail(cli, MK_EXIT_USAGE, r == -1 ? "USAGE" : "PAGE_RANGE", "--page N is required and must be inside the document");
    mk_json_kstr(j, "type", type);
    mk_json_kint(j, "page", page + 1);
    if (kv_get(a, "rect") && parse_nums(kv_get(a, "rect"), rect, 4) != 0) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--rect is x0,y0,x1,y1");
    if (kv_get(a, "at") && parse_nums(kv_get(a, "at"), at, 2) != 0) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--at is x,y");

    if (strcmp(type, "highlight") == 0 || strcmp(type, "underline") == 0 || strcmp(type, "strike") == 0) {
        int kind = type[0] == 'h' ? MK_ANNOT_HIGHLIGHT : type[0] == 'u' ? MK_ANNOT_UNDERLINE : MK_ANNOT_STRIKEOUT;
        const char *note = kv_get(a, "note") ? kv_get(a, "note") : kv_get(a, "text");
        if (kv_get(a, "find")) {
            mk_textpage *tp = NULL;
            mk_hit *hits = NULL;
            int nh = 0, cap = 0, k, want = 1, all = kv_get(a, "occurrence") && strcmp(kv_get(a, "occurrence"), "all") == 0;
            if (kv_get(a, "occurrence") && !all) want = atoi(kv_get(a, "occurrence"));
            if (mk_text_page(s, page, MK_TEXT_DISPLAYED | MK_TEXT_NO_ALT, &tp) != MK_OK) return fail_session(cli, s, MK_E_FORMAT);
            if (mk_text_find_in_page(tp, kv_get(a, "find"), 0, &hits, &nh, &cap) != 0) { mk_text_free(tp); return mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory"); }
            mk_text_free(tp);
            if (mk_fonts_require(s) != MK_OK) { mk_text_hits_free(hits, nh); free(hits); return mk_cli_fail_font_loader(cli, s); }
            if (nh == 0 || (!all && (want < 1 || want > nh))) {
                mk_text_hits_free(hits, nh); free(hits);
                return mk_cli_fail(cli, MK_EXIT_FAILED, "TEXT_NOT_FOUND", "the text was not found on page %d (%d match%s)", page + 1, nh, nh == 1 ? "" : "es");
            }
            if (all) {                                       /* 1.0.3: every one; it stopped after 64 without a word */
                many = calloc((size_t)nh, sizeof *many);
                if (!many) { mk_text_hits_free(hits, nh); free(hits); return mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory"); }
                names = many;
            }
            for (k = all ? 0 : want - 1; k < (all ? nh : want) && st == MK_OK; k++) {
                st = mk_annot_add_markup(s, page, kind, hits[k].quads, hits[k].n_quads, has_rgb ? rgb : NULL, opacity, note, &id);
                if (st == MK_OK) mk_annot_name(s, page, id, names[nn++], sizeof names[0]);
            }
            mk_text_hits_free(hits, nh); free(hits);
        } else {
            const char *q = kv_get(a, "quads");
            if (q) {
                char *end;
                while (*q && nq < 64) {
                    int m;
                    for (m = 0; m < 8; m++) { quads[nq * 8 + m] = (float)strtod(q, &end); if (end == q) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--quads is 8 numbers per quad, quads separated by ;"); q = *end ? end + 1 : end; }
                    nq++;
                }
                if (*q) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--quads takes at most 64 quads; use one operation for each 64");
            } else if (kv_get(a, "rect")) {
                float *f = quads; nq = 1;
                f[0] = rect[0]; f[1] = rect[1]; f[2] = rect[2]; f[3] = rect[1]; f[4] = rect[0]; f[5] = rect[3]; f[6] = rect[2]; f[7] = rect[3];
            } else return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "a markup needs --find TEXT, --rect or --quads");
            st = mk_annot_add_markup(s, page, kind, (const mk_quad *)quads, nq, has_rgb ? rgb : NULL, opacity, note, &id);
            if (st == MK_OK) mk_annot_name(s, page, id, names[nn++], sizeof names[0]);
        }
    } else if (strcmp(type, "note") == 0) {
        if (!kv_get(a, "at")) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "a note needs --at x,y and --text");
        st = mk_annot_add_note(s, page, at[0], at[1], kv_get(a, "text"), &id);
        if (st == MK_OK) mk_annot_name(s, page, id, names[nn++], sizeof names[0]);
    } else if (strcmp(type, "text") == 0 || strcmp(type, "rect") == 0 || strcmp(type, "image") == 0) {
        mk_rect box;
        float width = 0, size = 0;
        if (kv_get(a, "width") && parse_nums(kv_get(a, "width"), &width, 1) != 0) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--width is a number");
        if (kv_get(a, "size") && parse_nums(kv_get(a, "size"), &size, 1) != 0) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--size is a number");
        if (kv_get(a, "rect")) { box.x0 = rect[0]; box.y0 = rect[1]; box.x1 = rect[2]; box.y1 = rect[3]; }
        else if (type[0] == 'i' && kv_get(a, "at") && width > 0) { box.x0 = at[0]; box.y0 = at[1]; box.x1 = at[0] + width; box.y1 = at[1]; }       /* height from the picture */
        else return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "give --rect x0,y0,x1,y1%s", type[0] == 'i' ? " or --at x,y --width W" : "");
        if (type[0] == 't') st = mk_annot_add_freetext(s, page, box, kv_get(a, "text") ? kv_get(a, "text") : "", kv_get(a, "font"), size, has_rgb ? rgb : NULL, &id);
        else if (type[0] == 'r') st = mk_annot_add_rect(s, page, box, has_rgb ? rgb : NULL, width, &id);
        else {
            if (!kv_get(a, "image")) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "an image stamp needs --image FILE");
            st = mk_annot_add_image(s, page, box, kv_get(a, "image"), &id);
        }
        if (st == MK_OK) mk_annot_name(s, page, id, names[nn++], sizeof names[0]);
    } else return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "unknown --type '%s' (highlight, underline, strike, note, text, rect, image)", type);
    if (st != MK_OK) { free(many); return fail_session(cli, s, st); }
    jstr_names(j, names, nn);
    free(many);
    mk_json_end_object(j);
    return 0;
}

/* A plan entry (a JSON object) as --key value pairs: strings as they are, numbers and booleans as text, arrays of numbers comma-joined, arrays of arrays
 * also ;-joined (a list of quads). */
static int flat_value(const mk_jv *v, char *buf, size_t cap)            /* 0: it did not fit (1.0.3: the caller says so; the end was cut off) */
{
    size_t i, n;
    int fits = 1;
    buf[0] = '\0';
    switch (mk_jv_type(v)) {
    case MK_JV_STR: fits = strlen(mk_jv_str(v)) < cap; snprintf(buf, cap, "%s", mk_jv_str(v)); break;
    case MK_JV_NUM: snprintf(buf, cap, "%.9g", mk_jv_num(v)); break;
    case MK_JV_BOOL: snprintf(buf, cap, "%d", mk_jv_bool(v)); break;
    case MK_JV_ARR:
        n = mk_jv_size(v);
        for (i = 0; i < n; i++) {
            const mk_jv *e = mk_jv_at(v, i);
            size_t len = strlen(buf);
            if (len + 40 >= cap) return 0;
            if (i) buf[len++] = mk_jv_type(e) == MK_JV_ARR ? ';' : ',';
            if (!flat_value(e, buf + len, cap - len)) return 0;
        }
        break;
    default: break;
    }
    return fits;
}

/* The keys of an operation, the same as the options of the single-operation forms. */
static const char *const k_plan_keys[] = { "op", "type", "page", "find", "occurrence", "quads", "rect", "at", "width", "text", "note", "color", "opacity",
                                           "font", "size", "image", "id", "name", "key", "value", "author" };

static int run_plan(mk_cli *cli, mk_session *s, const char *file, mk_json_out *j)
{
    char *data = NULL, err[160], tmp[8192];
    size_t len = 0, i, m, n;
    mk_jv *root;
    const mk_jv *arr;
    int rc = 0;
    static kvs a;
    if (mk_os_read_file(file, &data, &len, err, sizeof err) != 0) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "plan file %s: %s", file, err);
    root = mk_json_parse(data, len, err, sizeof err);
    free(data);
    if (!root) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "plan file is not valid JSON: %s", err);
    arr = mk_jv_type(root) == MK_JV_OBJ ? mk_jv_get(root, "ops") : root;
    if (!arr || mk_jv_type(arr) != MK_JV_ARR) { mk_jv_free(root); return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "a plan is a JSON array of operations"); }
    mk_json_key(j, "ops");
    mk_json_begin_array(j);
    n = mk_jv_size(arr);
    for (i = 0; i < n && rc == 0; i++) {
        const mk_jv *e = mk_jv_at(arr, i);
        const char *op = "add";
        memset(&a, 0, sizeof a);
        if (mk_jv_type(e) != MK_JV_OBJ) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "plan entry %d is not an object", (int)i + 1); break; }
        for (m = 0; m < sizeof k_plan_keys / sizeof *k_plan_keys; m++) {
            const mk_jv *v = mk_jv_get(e, k_plan_keys[m]);
            const char *key = k_plan_keys[m];
            if (!v) continue;
            if (!flat_value(v, tmp, sizeof tmp) || a.pool_n + strlen(tmp) + 2 > sizeof a.pool) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "plan entry %d is too long", (int)i + 1); break; }
            a.k[a.n] = key;
            a.v[a.n] = a.pool + a.pool_n; memcpy(a.pool + a.pool_n, tmp, strlen(tmp) + 1); a.pool_n += strlen(tmp) + 1;
            a.n++;
        }
        if (rc) break;
        if (kv_get(&a, "op")) op = kv_get(&a, "op");
        rc = run_op(cli, s, &a, op, j);
    }
    mk_jv_free(root);
    if (rc == 0) mk_json_end_array(j);
    return rc;
}

/* ---------------------------------------------------------------- annots */

int mk_cmd_annots(mk_cli *cli, int argc, char **argv)
{
    static const char *usage = "annots <in> [list|add|delete|set] [--page N] [--export csv|md|txt] [-o out] [--plan plan.json] [options]";
    static const char *const flags[] = { "overwrite", "test-full-fonts", NULL };
    static kvs a;
    const char *pos[2], *action = "list", *exp = NULL, *out;
    mk_session *s = NULL;
    mk_json_out *j = &cli->out, rep;
    mk_save_opts so;
    int npos, rc;

    memset(&a, 0, sizeof a);
    if ((rc = parse_args(cli, argc, argv, flags, &a, pos, 2, &npos, usage)) != 0) return rc;
    if (npos < 1) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "usage: %s", usage);
    if ((rc = check_keys(cli, &a, "o password overwrite test-full-fonts page export format plan type find occurrence quads rect at width text note color opacity "
                                  "font size image id name key value author", usage)) != 0) return rc;
    out = kv_get(&a, "o");
    exp = kv_get(&a, "export");
    if (npos == 2) action = pos[1];
    else if (exp) action = "export";
    else if (kv_get(&a, "plan")) action = "plan";
    if ((rc = open_in(cli, pos[0], &a, &s)) != 0) return rc;

    if (strcmp(action, "list") == 0) {
        int page = -1;
        mk_status st;
        if (kv_get(&a, "page")) { if (to_page(&a, s, &page) != 0) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "PAGE_RANGE", "--page is outside 1..%d", mk_page_count(s)); goto done; } }
        mk_cli_begin_ok(cli, "annots");
        mk_json_kstr(j, "file", pos[0]);
        mk_json_kint(j, "pages", mk_page_count(s));
        mk_json_key(j, "annots");
        st = mk_annot_list(s, page, j);
        if (st != MK_OK) { rc = fail_session(cli, s, st); goto done; }
        if (mk_fonts_require(s) != MK_OK) { rc = mk_cli_fail_font_loader(cli, s); goto done; }       /* highlighted text comes from the text index */
        mk_json_end_object(j);
    } else if (strcmp(action, "export") == 0) {
        static const char *const names[] = { "csv", "md", "txt" };
        int f;
        mk_status st;
        if (!exp) exp = kv_get(&a, "format");
        for (f = 0; f < 3 && exp && strcmp(exp, names[f]) != 0; f++) { }
        if (!exp || f == 3 || !out) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "export needs --export csv|md|txt and -o <file>"); goto done; }
        if (!kv_get(&a, "overwrite") && mk_os_exists(out, NULL, NULL) == 1) { rc = mk_cli_fail(cli, MK_EXIT_FAILED, "TARGET_EXISTS", "The target file already exists. Choose another name or allow overwriting."); goto done; }
        st = mk_annot_export(s, out, f);
        if (st != MK_OK) { rc = fail_session(cli, s, st); goto done; }
        if (mk_fonts_require(s) != MK_OK) { mk_os_delete(out); rc = mk_cli_fail_font_loader(cli, s); goto done; }
        mk_cli_begin_ok(cli, "annots");
        mk_json_kstr(j, "file", pos[0]); mk_json_kstr(j, "export", names[f]); mk_json_kstr(j, "output", out);
        mk_json_kint(j, "count", count_annots(s));
        mk_json_end_object(j);
    } else {
        if (!out) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "%s needs -o <out>", action); goto done; }
        mk_save_opts_init(&so);
        g_mk_test_hooks.full_fonts = kv_get(&a, "test-full-fonts") != NULL;
        mk_cli_begin_ok(cli, "annots");
        mk_json_kstr(j, "file", pos[0]); mk_json_kstr(j, "output", out);
        if (strcmp(action, "plan") == 0) { if ((rc = run_plan(cli, s, kv_get(&a, "plan"), j)) != 0) goto done; }
        else {
            mk_json_key(j, "ops"); mk_json_begin_array(j);
            if ((rc = run_op(cli, s, &a, action, j)) != 0) goto done;
            mk_json_end_array(j);
        }
        mk_json_init(&rep);
        rc = save_out(cli, s, &a, &so, &rep);
        if (rc == 0) { mk_json_key(j, "save"); mk_json_raw(j, mk_json_cstr(&rep)); mk_json_end_object(j); }
        mk_json_free(&rep);
    }
done:
    g_mk_test_hooks.full_fonts = 0;
    mk_annot_set_default_author("");
    mk_close(s);
    return rc;
}

/* ---------------------------------------------------------------- compress, encrypt, decrypt, flatten */

static int extras_prelude(mk_cli *cli, int argc, char **argv, const char *usage, kvs *a, const char **in, mk_session **s)
{
    static const char *const flags[] = { "overwrite", "no-annots", "no-forms", "strict", NULL };
    const char *pos[1];
    int npos, rc;
    if ((rc = parse_args(cli, argc, argv, flags, a, pos, 1, &npos, usage)) != 0) return rc;
    if ((rc = check_keys(cli, a, "o password overwrite preset user-pw owner-pw permissions no-annots no-forms strict", usage)) != 0) return rc;
    if (npos != 1 || !kv_get(a, "o")) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "usage: %s", usage);
    *in = pos[0];
    return open_in(cli, pos[0], a, s);
}

/* The visual check of `compress`: up to three pages (first, middle, last) are drawn at 72 dpi from the untouched file and from the compressed document in
 * memory, and compared. Tolerance: mean difference at most 2.5 of 255 and at most 1 % of the pixels off by more than 48 (resampling and JPEG move
 * anti-aliased edges: measured 1.0 and 0.1 % on a 200 dpi scan at the screen preset; a picture whose data and colour space disagree measured 5.6 and
 * 3.5 %). A page whose size differs fails. The result is evidence and a warning, not a veto: the output has to be written before it can be compared
 * with PDF-level tools, and the person decides (design 5.12: the dialog keeps the smaller file only on confirmation). */
#define VC_MEAN 2.5
#define VC_SHARE 0.01
static int visual_check(mk_session *before, mk_session *after, mk_json_out *j)
{
    int n = mk_page_count(before), pages[3], np = 0, i, ok = 1;
    double mean_max = 0, share_max = 0;
    void *c0 = mk_context_clone(before), *c1 = mk_context_clone(after);
    mk_rect none = { 0, 0, 0, 0 };
    if (n != mk_page_count(after) || !c0 || !c1) ok = 0;
    for (i = 0; i < 3 && ok; i++) {
        int pg = i == 0 ? 0 : i == 1 ? n / 2 : n - 1;
        if (np == 0 || pages[np - 1] < pg) pages[np++] = pg;
    }
    for (i = 0; i < np && ok; i++) {
        void *d0 = NULL, *d1 = NULL;
        unsigned char *p0 = NULL, *p1 = NULL;
        int w0 = 0, h0 = 0, w1 = 0, h1 = 0;
        if (mk_page_display_list(before, pages[i], &d0) != MK_OK || mk_page_display_list(after, pages[i], &d1) != MK_OK ||
            mk_render_list(c0, d0, 1.0f, 0, none, &w0, &h0, &p0, NULL) != MK_OK || mk_render_list(c1, d1, 1.0f, 0, none, &w1, &h1, &p1, NULL) != MK_OK || w0 != w1 || h0 != h1) ok = 0;
        else {
            double sum = 0, over = 0;
            size_t k, px = (size_t)w0 * (size_t)h0;
            for (k = 0; k < px; k++) {
                int m = 0, c;
                for (c = 0; c < 3; c++) { int d = abs((int)p0[4 * k + (size_t)c] - (int)p1[4 * k + (size_t)c]); sum += d; if (d > m) m = d; }
                if (m > 48) over += 1;
            }
            if (px && sum / (3.0 * (double)px) > mean_max) mean_max = sum / (3.0 * (double)px);
            if (px && over / (double)px > share_max) share_max = over / (double)px;
        }
        mk_free(p0); mk_free(p1);
        mk_display_list_free(before, d0); mk_display_list_free(after, d1);
    }
    if (ok && (mean_max > VC_MEAN || share_max > VC_SHARE)) ok = 0;
    mk_context_free(c0); mk_context_free(c1);
    mk_json_key(j, "visual_check");
    mk_json_begin_object(j);
    mk_json_kbool(j, "ok", ok);
    mk_json_key(j, "pages"); mk_json_begin_array(j); for (i = 0; i < np; i++) mk_json_int(j, pages[i] + 1); mk_json_end_array(j);
    mk_json_kint(j, "dpi", 72);
    mk_json_knum(j, "mean_difference", mean_max); mk_json_knum(j, "share_over_48", share_max);
    mk_json_knum(j, "tolerance_mean", VC_MEAN); mk_json_knum(j, "tolerance_share", VC_SHARE);
    mk_json_end_object(j);
    return ok;
}

/* vc_ok: 1 the visual check passed, 0 it did not, -1 there was none. *skipped is set when the save skipped font subsetting (decision 0006). The result
 * gets "warnings" (VISUAL_DIFFERENCE, FONT_SUBSET_SKIPPED) and, from the save report, "font_subset" and "font_subset_reason". */
static int finish_extras(mk_cli *cli, mk_session *s, kvs *a, mk_save_opts *so, const char *in, long long bytes_in, int vc_ok, int *skipped)
{
    mk_json_out rep, *j = &cli->out;
    int rc;
    mk_json_init(&rep);
    if (skipped) *skipped = 0;
    if ((rc = save_out(cli, s, a, so, &rep)) == 0) {
        long long out = report_int(&rep, "bytes");
        char err[64];
        mk_jv *v = mk_json_parse(mk_json_cstr(&rep), strlen(mk_json_cstr(&rep)), err, sizeof err);
        const char *fs = v && mk_jv_get(v, "font_subset") ? mk_jv_str(mk_jv_get(v, "font_subset")) : "not_requested";
        const char *why = v && mk_jv_get(v, "font_subset_reason") ? mk_jv_str(mk_jv_get(v, "font_subset_reason")) : NULL;
        if (skipped) *skipped = strcmp(fs, "skipped") == 0;
        mk_json_kstr(j, "font_subset", fs);
        if (why) mk_json_kstr(j, "font_subset_reason", why);
        mk_json_key(j, "warnings");
        mk_json_begin_array(j);
        if (vc_ok == 0) mk_json_str(j, "VISUAL_DIFFERENCE");
        if (strcmp(fs, "skipped") == 0) mk_json_str(j, "FONT_SUBSET_SKIPPED");
        mk_json_end_array(j);
        mk_jv_free(v);
        mk_json_kstr(j, "file", in); mk_json_kstr(j, "output", kv_get(a, "o"));
        mk_json_kint(j, "bytes_in", bytes_in); mk_json_kint(j, "bytes_out", out);
        mk_json_knum(j, "saved_percent", bytes_in > 0 ? 100.0 * (double)(bytes_in - out) / (double)bytes_in : 0.0);
        mk_json_key(j, "save"); mk_json_raw(j, mk_json_cstr(&rep));
        mk_json_end_object(j);
    }
    mk_json_free(&rep);
    return rc;
}

int mk_cmd_compress(mk_cli *cli, int argc, char **argv)
{
    static const char *usage = "compress <in> -o <out> [--preset screen|print] [--strict] [--password P] [--overwrite]";
    static kvs a;
    const char *in, *preset;
    mk_session *s = NULL, *orig = NULL;
    mk_save_opts so;
    int rc, p, vc_ok, skipped = 0;
    memset(&a, 0, sizeof a);
    if ((rc = extras_prelude(cli, argc, argv, usage, &a, &in, &s)) != 0) return rc;
    preset = kv_get(&a, "preset") ? kv_get(&a, "preset") : "screen";
    if (strcmp(preset, "screen") != 0 && strcmp(preset, "print") != 0) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--preset is screen or print"); goto done; }
    p = preset[0] == 's' ? MK_COMPRESS_SCREEN : MK_COMPRESS_PRINT;
    if ((rc = open_in(cli, in, &a, &orig)) != 0) goto done;                      /* the untouched file, for the visual check */
    if (mk_compress_images(s, p) != MK_OK) { rc = fail_session(cli, s, MK_E_INTERNAL); goto done; }
    mk_save_opts_init(&so);
    mk_cli_begin_ok(cli, "compress");
    mk_json_kstr(&cli->out, "preset", preset);
    vc_ok = visual_check(orig, s, &cli->out);
    rc = finish_extras(cli, s, &a, &so, in, (long long)s->nbytes, vc_ok, &skipped);
    if (rc == 0 && (!vc_ok || skipped) && kv_get(&a, "strict")) rc = MK_EXIT_WARN;
done:
    mk_close(orig);
    mk_close(s);
    return rc;
}

int mk_cmd_encrypt(mk_cli *cli, int argc, char **argv)
{
    static const char *usage = "encrypt <in> -o <out> [--user-pw U] [--owner-pw O] [--permissions all|none|print,print-low,copy,annotate,form,modify,assemble,accessibility] [--password P] [--overwrite]";
    static const struct { const char *name; int bit; } perms[] = { { "print", MK_PERM_PRINT | MK_PERM_PRINT_HQ }, { "print-low", MK_PERM_PRINT }, { "copy", MK_PERM_COPY },
        { "annotate", MK_PERM_ANNOTATE }, { "form", MK_PERM_FORM }, { "modify", MK_PERM_MODIFY }, { "assemble", MK_PERM_ASSEMBLE }, { "accessibility", MK_PERM_ACCESSIBILITY } };
    static kvs a;
    const char *in, *pl, *upw, *opw;
    mk_session *s = NULL;
    mk_save_opts so;
    mk_status st;
    int rc, mask = 0, i;
    memset(&a, 0, sizeof a);
    if ((rc = extras_prelude(cli, argc, argv, usage, &a, &in, &s)) != 0) return rc;
    pl = kv_get(&a, "permissions") ? kv_get(&a, "permissions") : "all";
    upw = kv_get(&a, "user-pw"); opw = kv_get(&a, "owner-pw");
    if (strcmp(pl, "all") == 0) mask = MK_PERM_ALL;
    else if (strcmp(pl, "none") != 0) {
        const char *p = pl;
        while (*p) {
            size_t n = strcspn(p, ",");
            for (i = 0; i < 8 && !(strlen(perms[i].name) == n && strncmp(perms[i].name, p, n) == 0); i++) { }
            if (i == 8) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "unknown permission '%.*s'", (int)n, p); goto done; }
            mask |= perms[i].bit;
            p += n + (p[n] == ',');
        }
    }
    mk_save_opts_init(&so);
    if ((st = mk_encrypt_options(s, &so, upw, opw, mask)) != MK_OK) { rc = fail_session(cli, s, st); goto done; }
    mk_cli_begin_ok(cli, "encrypt");
    mk_json_kstr(&cli->out, "encryption", "AES-256");
    mk_json_kbool(&cli->out, "user_password", upw && upw[0]);
    mk_json_kbool(&cli->out, "owner_password", opw && opw[0]);
    mk_json_kbool(&cli->out, "owner_same_as_user", !(opw && opw[0]));
    mk_json_kstr(&cli->out, "permissions", pl);
    mk_json_kint(&cli->out, "permission_bits", (unsigned)mask & 0xFFFu);
    rc = finish_extras(cli, s, &a, &so, in, (long long)s->nbytes, -1, NULL);
done:
    mk_close(s);
    return rc;
}

int mk_cmd_decrypt(mk_cli *cli, int argc, char **argv)
{
    static const char *usage = "decrypt <in> -o <out> [--password P] [--overwrite]";
    static kvs a;
    const char *in;
    mk_session *s = NULL;
    mk_save_opts so;
    int rc, was;
    memset(&a, 0, sizeof a);
    if ((rc = extras_prelude(cli, argc, argv, usage, &a, &in, &s)) != 0) return rc;
    was = s->encrypted;
    mk_save_opts_init(&so);
    mk_decrypt_options(s, &so);
    mk_cli_begin_ok(cli, "decrypt");
    mk_json_kbool(&cli->out, "was_encrypted", was);
    mk_json_kstr(&cli->out, "authenticated_as", !was ? "none" : (s->auth & 4) ? "owner" : "user");
    rc = finish_extras(cli, s, &a, &so, in, (long long)s->nbytes, -1, NULL);
    mk_close(s);
    return rc;
}

int mk_cmd_flatten(mk_cli *cli, int argc, char **argv)
{
    static const char *usage = "flatten <in> -o <out> [--no-annots] [--no-forms] [--password P] [--overwrite]";
    static kvs a;
    const char *in;
    mk_session *s = NULL;
    mk_save_opts so;
    mk_status st;
    int rc, before;
    memset(&a, 0, sizeof a);
    if ((rc = extras_prelude(cli, argc, argv, usage, &a, &in, &s)) != 0) return rc;
    before = count_annots(s);
    if ((st = mk_flatten(s, kv_get(&a, "no-annots") == NULL, kv_get(&a, "no-forms") == NULL)) != MK_OK) { rc = fail_session(cli, s, st); goto done; }
    mk_save_opts_init(&so);
    mk_cli_begin_ok(cli, "flatten");
    mk_json_kint(&cli->out, "annots_before", before);
    mk_json_kint(&cli->out, "annots_after", count_annots(s));
    rc = finish_extras(cli, s, &a, &so, in, (long long)s->nbytes, -1, NULL);
done:
    mk_close(s);
    return rc;
}
