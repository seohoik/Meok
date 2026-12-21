/* mk_cmd_fonts.c: CLI `fonts` (design 4.7, 5.1) and the failure document that text and PII commands share.
 *
 *   fonts <in> [--password P] [--no-repair] [--strict] [--search NEEDLE]
 *       the font report (mk_fonts_report): every font, embedded or not, and what replaced a non-embedded one.
 *       --search NEEDLE   diagnostic: MuPDF's own page search (fz_search_page) over every page, per page counts and quads.
 *                         This is how T-FONT-01 is proved until `text` and `pii-scan` exist (WP-1.3, 1.4).
 *   fonts --resolve NAME [--bold] [--italic] [--serif] [--exact] [--ordering korea|japan|gb|cns] [--index]
 *       diagnostic: which font file the loader would choose for NAME, and by which step (fast table, alias, index, ordering).
 *   fonts --probe-font FILE [--face N]
 *       diagnostic: maps FILE and measures private bytes before and after (design 5.1, "Loading without private memory").
 *
 * If a CJK font was requested and the loader could not supply it (or the hidden switch --test-no-font-loader is on), the
 * command exits 3 with FONT_LOADER_UNAVAILABLE and prints no count at all: a report or a search that ran without the font
 * would say "0 found" about text it could not read (design 6.9, T-FONT-02). Exit codes: 0, 1 usage, 2 cannot open the input,
 * 3 failed, 5 warnings with --strict. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_priv.h"

typedef struct { const char *name; int has_value; const char *value; int seen; } fopt;

static int fparse(mk_cli *cli, int argc, char **argv, fopt *o, int no, const char **pos, int *npos, const char *usage)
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

static fopt *fget(fopt *o, int no, const char *name)
{
    int i;
    for (i = 0; i < no; i++) if (strcmp(o[i].name, name) == 0) return &o[i];
    return &o[0];
}
#define SEEN(name) (fget(opts, no, name)->seen)
#define VAL(name)  (fget(opts, no, name)->value)

/* The failure document of every command that must not report "nothing found" without the fonts (exit 3). */
int mk_cli_fail_font_loader(mk_cli *cli, mk_session *s)
{
    mk_json_out *j = &cli->out;
    const char *err = mk_last_error(s), *msg = strstr(err, ": ");
    const char *ko = mk_error_text_ko("FONT_LOADER_UNAVAILABLE");
    snprintf(cli->message, sizeof cli->message, "%s", msg ? msg + 2 : err);
    mk_json_reset(j);
    mk_cli_begin_doc(cli, 0, cli->command);
    mk_json_key(j, "error");
    mk_json_begin_object(j);
    mk_json_kstr(j, "code", "FONT_LOADER_UNAVAILABLE");
    mk_json_kstr(j, "message", cli->message);
    if (ko) mk_json_kstr(j, "message_ko", ko);
    mk_json_key(j, "font_loader");
    mk_fonts_loader_json(&s->diag.fonts, j);
    mk_json_end_object(j);
    mk_json_end_object(j);
    cli->message_ko[0] = '\0';
    return MK_EXIT_FAILED;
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

/* ---------------------------------------------------------------- --search */

typedef struct { int page; fz_quad q; } qrec;

static void write_search(mk_session *s, const char *needle, mk_json_out *j)
{
    fz_context *ctx = s->ctx;
    int pages = mk_page_count(s), p, total = 0, nq = 0;
    int *per = (int *)calloc((size_t)(pages > 0 ? pages : 1), sizeof *per);
    qrec *qs = (qrec *)calloc(256, sizeof *qs);
    for (p = 0; p < pages; p++) {
        fz_quad q[64];
        int marks[64], n = 0, k;
        fz_page *pg = NULL;
        fz_var(pg);
        fz_try(ctx) {
            pg = fz_load_page(ctx, s->doc, p);
            n = fz_search_page(ctx, pg, needle, marks, q, 64);
        }
        fz_always(ctx) fz_drop_page(ctx, pg);
        fz_catch(ctx) n = 0;
        per[p] = n;
        total += n;
        for (k = 0; k < n && nq < 256 && qs; k++) { qs[nq].page = p + 1; qs[nq].q = q[k]; nq++; }
    }
    mk_json_key(j, "search");
    mk_json_begin_object(j);
    mk_json_kint(j, "needle_chars", (long long)strlen(needle));
    mk_json_kint(j, "hits", total);
    mk_json_key(j, "per_page");
    mk_json_begin_array(j);
    for (p = 0; p < pages; p++) mk_json_int(j, per[p]);
    mk_json_end_array(j);
    mk_json_key(j, "quads");                                          /* ul, ur, ll, lr as fz_quad: x0 y0 x1 y1 x2 y2 x3 y3 */
    mk_json_begin_array(j);
    for (p = 0; p < nq; p++) {
        const fz_quad *q = &qs[p].q;
        mk_json_begin_object(j);
        mk_json_kint(j, "page", qs[p].page);
        mk_json_key(j, "quad");
        mk_json_begin_array(j);
        mk_json_num(j, q->ul.x); mk_json_num(j, q->ul.y); mk_json_num(j, q->ur.x); mk_json_num(j, q->ur.y);
        mk_json_num(j, q->ll.x); mk_json_num(j, q->ll.y); mk_json_num(j, q->lr.x); mk_json_num(j, q->lr.y);
        mk_json_end_array(j);
        mk_json_end_object(j);
    }
    mk_json_end_array(j);
    mk_json_end_object(j);
    free(per);
    free(qs);
}

/* ---------------------------------------------------------------- --resolve and --probe-font */

static int do_resolve(mk_cli *cli, const char *name, int bold, int italic, int serif, int exact, const char *ordering, int force_index)
{
    mk_json_out *j = &cli->out;
    mk_fontsel sel;
    char key[MK_FONT_KEY_MAX];
    int ord = -1, ok;
    size_t len = 0;
    if (ordering) {
        ord = strcmp(ordering, "korea") == 0 ? FZ_ADOBE_KOREA : strcmp(ordering, "japan") == 0 ? FZ_ADOBE_JAPAN :
              strcmp(ordering, "gb") == 0 ? FZ_ADOBE_GB : strcmp(ordering, "cns") == 0 ? FZ_ADOBE_CNS : -2;
        if (ord == -2) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--ordering takes korea, japan, gb or cns");
    }
    mk_global_init(NULL);
    mk_font_key(name, key, sizeof key);
    ok = mk_fonts_resolve(name, bold, italic, ord, serif, exact, force_index, &sel);
    if (ok) mk_fonts_map(sel.path, &len);
    mk_cli_begin_ok(cli, "fonts");
    mk_json_key(j, "resolve");
    mk_json_begin_object(j);
    mk_json_kstr(j, "name", name);
    mk_json_kstr(j, "key", key);
    mk_json_kbool(j, "found", ok);
    if (ok) {
        mk_json_kstr(j, "file", sel.file);
        mk_json_kint(j, "face", sel.face);
        mk_json_kstr(j, "family", sel.family);
        mk_json_kint(j, "weight", sel.weight);
        mk_json_kbool(j, "italic", sel.italic);
        mk_json_kint(j, "fs_type", sel.fstype);
        mk_json_kstr(j, "step", sel.step);
        mk_json_kbool(j, "user_fonts_folder", sel.user_dir);
        mk_json_kint(j, "file_bytes", (long long)len);
    }
    mk_json_end_object(j);
    mk_json_key(j, "loader");
    mk_fonts_loader_json(NULL, j);
    mk_json_end_object(j);
    return MK_EXIT_OK;
}

static int do_probe(mk_cli *cli, const char *file, int face)
{
    mk_json_out *j = &cli->out;
    char err[240];
    mk_json_out probe;
    int rc;
    mk_json_init(&probe);
    rc = mk_fonts_probe_mapped(file, face, &probe, err, sizeof err);
    if (rc != 0 || !mk_json_complete(&probe)) {
        mk_json_free(&probe);
        return mk_cli_fail(cli, MK_EXIT_FAILED, "PROBE_FAILED", "%s", err[0] ? err : "the probe could not complete");
    }
    mk_cli_begin_ok(cli, "fonts");
    mk_json_key(j, "probe");
    mk_json_raw(j, mk_json_cstr(&probe));
    mk_json_end_object(j);
    mk_json_free(&probe);
    return MK_EXIT_OK;
}

/* ---------------------------------------------------------------- the command */

int mk_cmd_fonts(mk_cli *cli, int argc, char **argv)
{
    static const char *usage = "fonts <in> [--password P] [--no-repair] [--strict] [--search NEEDLE] | fonts --resolve NAME [--bold] [--italic] "
                               "[--serif] [--exact] [--ordering korea|japan|gb|cns] [--index] | fonts --probe-font FILE [--face N]";
    fopt opts[] = { { "--password", 1, 0, 0 }, { "--no-repair", 0, 0, 0 }, { "--strict", 0, 0, 0 }, { "--search", 1, 0, 0 },
                    { "--resolve", 1, 0, 0 }, { "--bold", 0, 0, 0 }, { "--italic", 0, 0, 0 }, { "--serif", 0, 0, 0 }, { "--exact", 0, 0, 0 },
                    { "--ordering", 1, 0, 0 }, { "--index", 0, 0, 0 }, { "--probe-font", 1, 0, 0 }, { "--face", 1, 0, 0 } };
    const int no = (int)(sizeof opts / sizeof opts[0]);
    const char *pos[1];
    int npos, rc, repaired;
    mk_memcounters mem0, mem1;
    mk_session *s = NULL;
    mk_json_out *j = &cli->out;
    int face = 0;
    if ((rc = fparse(cli, argc, argv, opts, no, pos, &npos, usage)) != 0) return rc;
    if (SEEN("--face")) face = atoi(VAL("--face"));
    if (SEEN("--resolve")) {
        if (npos != 0) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "usage: %s", usage);
        return do_resolve(cli, VAL("--resolve"), SEEN("--bold"), SEEN("--italic"), SEEN("--serif"), SEEN("--exact"),
                          SEEN("--ordering") ? VAL("--ordering") : NULL, SEEN("--index"));
    }
    if (SEEN("--probe-font")) {
        if (npos != 0 || face < 0 || face > 63) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "usage: %s", usage);
        return do_probe(cli, VAL("--probe-font"), face);
    }
    if (npos != 1) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "usage: %s", usage);
    memset(&mem0, 0, sizeof mem0);
    mem1 = mem0;
    mk_os_memory(&mem0);
    if (mk_open(pos[0], SEEN("--password") ? VAL("--password") : NULL, &s) != MK_OK) return open_failed(cli);
    if (SEEN("--no-repair") && s->repaired) {
        mk_close(s);
        return mk_cli_fail(cli, MK_EXIT_OPEN, "DAMAGED", "The file is damaged (it needed repair) and --no-repair was given.");
    }
    mk_cli_begin_ok(cli, "fonts");
    mk_json_kstr(j, "file", pos[0]);
    mk_json_key(j, "report");
    if (mk_fonts_report(s, j) != MK_OK) { rc = mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "%s", mk_last_error(s)); mk_close(s); return rc; }
    if (SEEN("--search")) write_search(s, VAL("--search"), j);
    /* The loader check comes after everything that read text: a count is only printed if no CJK font request failed. */
    if (mk_fonts_require(s) != MK_OK) { rc = mk_cli_fail_font_loader(cli, s); mk_close(s); return rc; }
    repaired = s->repaired;
    mk_os_memory(&mem1);                                              /* the document, its fonts and the search are all in the second number */
    mk_json_key(j, "memory");
    mk_json_begin_object(j);
    mk_json_kint(j, "private_bytes_before_open", (long long)mem0.private_bytes);
    mk_json_kint(j, "private_bytes_after", (long long)mem1.private_bytes);
    mk_json_kint(j, "private_growth", (long long)mem1.private_bytes - (long long)mem0.private_bytes);
    mk_json_kint(j, "working_set_growth", (long long)mem1.working_set - (long long)mem0.working_set);
    mk_json_end_object(j);
    mk_json_key(j, "warnings");
    mk_json_begin_array(j);
    if (repaired) {
        mk_json_begin_object(j);
        mk_json_kstr(j, "code", "DAMAGED_RECOVERED");
        mk_json_kstr(j, "message", "The file is damaged and was partly recovered. Saving will write a new file.");
        mk_json_end_object(j);
    }
    mk_json_end_array(j);
    mk_json_end_object(j);
    mk_close(s);
    return repaired && SEEN("--strict") ? MK_EXIT_WARN : MK_EXIT_OK;
}
