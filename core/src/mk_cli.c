/* mk_cli.c: command-line front end (design 4.7): dispatch table, JSON envelope, exit codes, and the commands
 * version, help, echo (hidden, for UTF-8 round-trip tests) and batch.
 *
 * Adding a command (later work packages): one row in MK_CLI_COMMANDS below and one new file that defines
 * `int mk_cmd_<ident>(mk_cli *cli, int argc, char **argv)`. Nothing else in this file changes.
 *
 * Output contract: every command leaves exactly one JSON document in cli->out; the front end prints it as one line
 * on standard output. Diagnostics go to standard error. Every document starts {"schema":1,"ok":...,"command":...}. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_internal.h"
#include "mk_fonts.h"

/* X(ident, "cli-name", "one-line help", hidden) */
#define MK_CLI_COMMANDS(X) \
    X(version,  "version",  "print version, MuPDF version, build configuration and Control Flow Guard status", 0) \
    X(help,     "help",     "list the commands", 0) \
    X(selftest, "selftest", "run the in-process unit tests: selftest [--list | --run NAME]", 0) \
    X(batch,    "batch",    "run a JSONL script in one process: batch <script.jsonl | ->", 0) \
    X(info,     "info",     "pages, encryption, permissions, fonts, layers, forms, signatures: info <in> [--password P]", 0) \
    X(render,   "render",   "render one page to PNG: render <in> --page N [--dpi D | --zoom PERCENT] -o out.png", 0) \
    X(bench_render, "bench-render", "per-page render timing, p50 and p95: bench-render <in> [--pages R] [--zoom 100,200]", 0) \
    X(resave,   "resave",   "rewrite a PDF through the save pipeline (design 4.6): resave <in> -o <out> [--overwrite]", 0) \
    X(fonts,    "fonts",    "font report: embedded or substituted, by which Windows font: fonts <in> [--search NEEDLE] | --resolve NAME | --probe-font FILE", 0) \
    X(text,     "text",     "the text index per page, normalised stream and find across lines: text <in> [--pages R] [--normalized] [--find STR]", 0) \
    X(pii,      "pii-scan", "find names, 주민등록번호 and phone numbers, nothing is applied: pii-scan <in> [--types name,rrn,phone] [--name N [--name-latin L] [--alias A]] [--no-name-sweep] [--rrn-mask back6|back7|full] [--phone-representative] [--allow STR]", 0) \
    X(pages,    "pages",    "reorder, delete, duplicate, rotate, insert pages: pages <in> -o <out> [--order R] [--delete R] [--rotate R:DEG] [--insert SRC[:R]@POS]", 0) \
    X(merge,    "merge",    "join PDFs: merge -o <out> a.pdf b.pdf[:R] ... [--bookmarks keep|by-file|none]", 0) \
    X(split,    "split",    "cut a PDF into parts: split <in> (--every N | --at \"5,10\" | --by-bookmark L) [--pattern \"out_%03d.pdf\"]", 0) \
    X(interleave, "interleave", "odd and even pages from two files: interleave odd.pdf even.pdf -o <out> [--even-reversed]", 0) \
    X(stamp,    "stamp",    "watermark, header, footer, page numbers, Bates numbers, image stamp: stamp <in> -o <out> (--watermark T | --header T | --footer T | --pageno FMT | --bates P{000001}S | --image F)", 0) \
    X(unstamp,  "unstamp",  "remove Meok stamps, and only those: unstamp <in> -o <out> (--id ID | --all) | unstamp <in> --list", 0) \
    X(annots,   "annots",   "annotations: list, add (highlight, underline, strike, note, text, rect, image), delete, set, export: annots <in> [add|delete|set] [-o out] [--export csv|md|txt] [--plan p.json]", 0) \
    X(compress, "compress", "downsample images, subset fonts, pack objects: compress <in> -o <out> [--preset screen|print]", 0) \
    X(encrypt,  "encrypt",  "AES-256 with user and owner password: encrypt <in> -o <out> [--user-pw U] [--owner-pw O] [--permissions all|print,copy,...]", 0) \
    X(decrypt,  "decrypt",  "remove the encryption (owner password needed for a restricted file): decrypt <in> -o <out> [--password P]", 0) \
    X(flatten,  "flatten",  "annotations and form fields become page content: flatten <in> -o <out> [--no-annots] [--no-forms]", 0) \
    X(redact,   "redact",   "true redaction into a new file: redact <in> -o <out> [--text STR] [--rect PAGE:x0,y0,x1,y1] [--auto | --pii rrn,phone] [--from-scan F] [--plan F] [--rasterise R]", 0) \
    X(replace_text, "replace-text", "replace the original text of a run, the old glyphs are removed: replace-text <in> -o <out> --find STR --with STR [--occurrence N | --all] [--page N] [--font NAME] [--allow-overflow]", 0) \
    X(sanitize, "sanitize", "remove what a shared file must not carry (Info, XMP, authors, attachments, scripts ...) and apply checked non-page hits: sanitize <in> -o <out> [--profile share|full|hits|none] [--set ITEM=VALUE] [--from-scan F] [--pii TYPES]", 0) \
    X(verify,   "verify",   "prove on a saved file that what was confirmed is gone: verify <file> [--expect-gone STR]... [--terms F] [--rect PAGE:x0,y0,x1,y1] [--plan F] [--from-scan F] [--cleanup] [--report F]", 0) \
    X(ocr,      "ocr",      "what the text recognition reads on scanned pages: ocr --probe | ocr <in> [--pages R] [--engine all|builtin|windows] [--threads N] [--dpi N] [--words] [--force]", 0) \
    X(index,    "index",    "search every PDF in the chosen folders: index add <folder> [--ocr] | remove <folder> | update | search <words> | status | clear", 0) \
    X(sumatra_bridge, "sumatra-bridge", "SumatraPDF settings helper (WP-4.1): sumatra-bridge add|remove|check|show|pick [--settings F] [--exe E] [--date YYYYMMDD]", 0) \
    X(echo,     "echo",     "return the arguments unchanged (UTF-8 round-trip test)", 1) \
    X(recover_trial, "recover-trial", "test harness of the recovery snapshot (WP-2.8): edit, write a recovery file, open it again, compare: recover-trial <in> --dir D --recovered OUT [--control OUT]", 1) \
    X(v8_trial, "v8-trial", "test harness of the raw scan V8 (WP-3.5): the current scan and the earlier one on one file, hits compared: v8-trial <in> [--expect-gone STR]... [--auto N]", 1)

#define X(ident, name, help, hidden) int mk_cmd_##ident(mk_cli *cli, int argc, char **argv);
MK_CLI_COMMANDS(X)
#undef X

static const struct { const char *name; mk_cli_fn fn; const char *help; int hidden; } k_commands[] = {
#define X(ident, name, help, hidden) { name, mk_cmd_##ident, help, hidden },
    MK_CLI_COMMANDS(X)
#undef X
};
#define N_COMMANDS (sizeof k_commands / sizeof k_commands[0])

/* ====================================================================== cli object */

void mk_cli_init(mk_cli *cli)
{
    memset(cli, 0, sizeof *cli);
    mk_json_init(&cli->out);
}

void mk_cli_free(mk_cli *cli) { mk_json_free(&cli->out); }

void mk_cli_begin_doc(mk_cli *cli, int ok, const char *command)
{
    mk_json_out *j = &cli->out;
    mk_json_begin_object(j);
    mk_json_kint(j, "schema", 1);
    mk_json_kbool(j, "ok", ok);
    mk_json_kstr(j, "command", command);
}

void mk_cli_begin_ok(mk_cli *cli, const char *command) { mk_cli_begin_doc(cli, 1, command); }

int mk_cli_fail(mk_cli *cli, int exit_code, const char *code, const char *fmt, ...)
{
    va_list ap;
    mk_json_out *j = &cli->out;
    va_start(ap, fmt);
    vsnprintf(cli->message, sizeof cli->message, fmt, ap);
    va_end(ap);
    mk_json_reset(j);
    mk_cli_begin_doc(cli, 0, cli->command);
    mk_json_key(j, "error");
    mk_json_begin_object(j);
    mk_json_kstr(j, "code", code);
    mk_json_kstr(j, "message", cli->message);
    if (cli->message_ko[0]) mk_json_kstr(j, "message_ko", cli->message_ko);
    cli->message_ko[0] = '\0';
    mk_json_end_object(j);
    mk_json_end_object(j);
    return exit_code;
}

void mk_cli_emit_line(mk_cli *cli, const char *s)
{
    size_t n = strlen(s);
    char *line;
    if (cli->sink) {
        cli->sink(cli->sink_user, s, n);
        cli->sink(cli->sink_user, "\n", 1);
        return;
    }
    line = (char *)malloc(n + 1);                      /* one write per line keeps lines whole on a pipe */
    if (!line) { mk_os_write(1, s, n); mk_os_write(1, "\n", 1); return; }
    memcpy(line, s, n);
    line[n] = '\n';
    mk_os_write(1, line, n + 1);
    free(line);
}

/* Hidden test switch understood by every command, in a script line as well as on a command line: --test-no-font-loader
 * (design 5.1, T-FONT-02). It is removed from the argument vector before the command sees it, so no command has to know it.
 * mk_fonts_test_no_loader() is process-global and is reset after every command; the shell never calls it. */
static int take_test_switches(int argc, char **argv, int *no_font_loader, int *perm_throw)
{
    int i = 1, j;
    *no_font_loader = 0;
    *perm_throw = 0;
    while (i < argc) {
        if (strcmp(argv[i], "--test-no-font-loader") == 0 || strcmp(argv[i], "--test-perm-throw") == 0) {      /* WP-2.9: --test-perm-throw makes every permission question throw (it must fail closed) */
            if (argv[i][7] == 'n') *no_font_loader = 1; else *perm_throw = 1;
            for (j = i; j + 1 < argc; j++) argv[j] = argv[j + 1];
            argc--;
        } else i++;
    }
    return argc;
}

/* WP-2.9 (C14, design 5.7.1 "Warning, then allowed"): a command that saved a copy of a document with a signed signature field leaves one more entry in the top-level
 * "warnings" array of its result (the array is made when the command has none) and one line on standard error. The command itself is not told: the core raises a
 * notice (mk_take_signed_notice) from mk_save, so a command cannot forget it. The document is patched as text: the key is looked for at depth 1 only. */
static int json_top_level_warnings(const char *t, size_t n, size_t *arr_open, int *arr_empty, size_t *obj_close)
{
    size_t i = 0;
    int depth = 0;
    *arr_open = 0; *arr_empty = 0; *obj_close = 0;
    for (; i < n; i++) {
        char c = t[i];
        if (c == '"') {
            size_t b = ++i, e;
            while (i < n && t[i] != '"') { if (t[i] == '\\') i++; i++; }
            e = i;
            if (depth == 1 && e - b == 8 && memcmp(t + b, "warnings", 8) == 0) {
                size_t k = i + 1;
                while (k < n && (t[k] == ' ' || t[k] == '\n' || t[k] == '\t')) k++;
                if (k < n && t[k] == ':') {
                    k++;
                    while (k < n && (t[k] == ' ' || t[k] == '\n' || t[k] == '\t')) k++;
                    if (k < n && t[k] == '[') {
                        size_t m = k + 1;
                        while (m < n && (t[m] == ' ' || t[m] == '\n' || t[m] == '\t')) m++;
                        *arr_open = k; *arr_empty = m < n && t[m] == ']';
                    }
                }
            }
        } else if (c == '{' || c == '[') depth++;
        else if (c == '}' || c == ']') { depth--; if (depth == 0 && c == '}') *obj_close = i; }
    }
    return *obj_close != 0;
}

static const char k_signed_en[] = "Saving will invalidate the signature.";             /* design 6.9, "Signed document" */
static const char k_signed_ko[] = "\xec\x9d\xb4\x20\xeb\xac\xb8\xec\x84\x9c\xec\x97\x90\xeb\x8a\x94\x20\xec\xa0\x84\xec\x9e\x90\xec\x84\x9c\xeb\xaa\x85\xec\x9d\xb4\x20\xec\x9e\x88\xec\x8a\xb5\xeb\x8b\x88\xeb\x8b\xa4\x2e\x20\xec\xa0\x80\xec\x9e\xa5\xed\x95\x98\xeb\xa9\xb4\x20\xec\x84\x9c\xeb\xaa\x85\xec\x9d\xb4\x20\xeb\xac\xb4\xed\x9a\xa8\xea\xb0\x80\x20\xeb\x90\xa9\xeb\x8b\x88\xeb\x8b\xa4\x2e";

void mk_cli_warn_stderr(const char *text)
{
    char line[600];
    int k = snprintf(line, sizeof line, "meok-cli: warning: %s\n", text);
    if (k > 0) mk_os_write(2, line, (size_t)(k < (int)sizeof line ? k : (int)sizeof line - 1));
}

static void add_signed_warning(mk_cli *cli)
{
    mk_json_out w;
    const char *t = mk_json_cstr(&cli->out);
    size_t n = strlen(t), open, close;
    int empty;
    mk_json_init(&w);
    mk_json_begin_object(&w);
    mk_json_kstr(&w, "code", "SIGNED_DOCUMENT");
    mk_json_kstr(&w, "message", k_signed_en);
    mk_json_kstr(&w, "message_ko", k_signed_ko);
    mk_json_end_object(&w);
    if (mk_json_complete(&w) && json_top_level_warnings(t, n, &open, &empty, &close)) {
        const char *wt = mk_json_cstr(&w);
        char *np = (char *)malloc(n + strlen(wt) + 40);
        if (np) {
            size_t at = open ? open + 1 : close, k;
            memcpy(np, t, at);
            k = at;
            if (!open) k += (size_t)sprintf(np + k, ",\"warnings\":[");
            memcpy(np + k, wt, strlen(wt)); k += strlen(wt);
            if (open && !empty) np[k++] = ',';
            if (!open) np[k++] = ']';
            memcpy(np + k, t + at, n - at); k += n - at;
            np[k] = '\0';
            mk_jv *check = mk_json_parse(np, strlen(np), NULL, 0);        /* only a document that parses replaces the command's own */
            if (check) { mk_jv_free(check); mk_json_reset(&cli->out); mk_json_raw(&cli->out, np); }
            free(np);
        }
    }
    mk_json_free(&w);
    mk_cli_warn_stderr(k_signed_en);
}

/* 1.0.3: a command runs under a guard: an engine error that nothing caught ends the command with a message and exit code 3, where it ended the program without one (a batch lost
 * its remaining lines) */
typedef struct { int (*fn)(mk_cli *cli, int argc, char **argv); mk_cli *cli; int argc; char **argv; int rc; } cmd_call;
static void cmd_run(void *p) { cmd_call *c = (cmd_call *)p; c->rc = c->fn(c->cli, c->argc, c->argv); }

int mk_cli_dispatch(mk_cli *cli, int argc, char **argv)
{
    size_t i;
    int rc, no_font_loader = 0, perm_throw = 0;
    mk_json_reset(&cli->out);
    cli->message[0] = '\0';
    cli->message_ko[0] = '\0';
    cli->command[0] = '\0';
    if (argc < 1 || !argv[0] || !argv[0][0]) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "no command given (try: help)");
    snprintf(cli->command, sizeof cli->command, "%s", argv[0]);
    if (strcmp(argv[0], "--help") == 0 || strcmp(argv[0], "-h") == 0) argv[0] = (char *)"help";
    argc = take_test_switches(argc, argv, &no_font_loader, &perm_throw);
    for (i = 0; i < N_COMMANDS; i++) {
        if (strcmp(argv[0], k_commands[i].name) != 0) continue;
        mk_fonts_test_no_loader(no_font_loader);                  /* contexts created by this command get no system fonts */
        mk_take_signed_notice();                                  /* WP-2.9 (C14): clear, so only this command's saves count */
        g_mk_test_hooks.perm_throw = perm_throw;
        {
            cmd_call c = { k_commands[i].fn, cli, argc, argv, MK_EXIT_FAILED };
            if (mk_guarded(cmd_run, &c)) {
                mk_json_reset(&cli->out);
                c.rc = mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "the PDF engine stopped with an error that it could not handle; the command was not finished");
            }
            rc = c.rc;
        }
        g_mk_test_hooks.perm_throw = 0;
        mk_fonts_test_no_loader(0);
        if ((rc == MK_EXIT_OK || rc == MK_EXIT_WARN) && mk_take_signed_notice() && mk_json_complete(&cli->out)) {
            int j;
            add_signed_warning(cli);
            for (j = 1; rc == MK_EXIT_OK && j < argc; j++) if (strcmp(argv[j], "--strict") == 0) rc = MK_EXIT_WARN;     /* --strict: a warning is exit 5 (design 4.7) */
        }
        if (!mk_json_complete(&cli->out)) {            /* a command must leave exactly one document */
            mk_json_reset(&cli->out);
            return mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "command '%s' produced no valid JSON document", cli->command);
        }
        return rc;
    }
    return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "unknown command '%s' (try: help)", argv[0]);
}

/* Development test host only (docs/build-notes.md, WP-1.13): `meok-devhost.exe --ui <app arguments>` hands over to the window shell,
 * which lives in app/src and is linked into meokdev.dll. The reference is weak, so a build without the shell still links; in
 * Meok.exe the shell is present and `--cli --ui` would simply start it. The host exe itself is unchanged: it stays
 * byte for byte the same from build to build (cli/devhost.c). */
extern int mk_app_main_utf8(int argc, char **argv) __attribute__((weak));

int mk_cli_main_utf8(int argc, char **argv)
{
    mk_cli cli;
    int rc;
    if (argc >= 2 && strcmp(argv[1], "--ui") == 0 && mk_app_main_utf8) return mk_app_main_utf8(argc - 1, argv + 1);
    mk_cli_init(&cli);
    rc = argc < 2 ? mk_cli_fail(&cli, MK_EXIT_USAGE, "USAGE", "no command given (try: help)")
                  : mk_cli_dispatch(&cli, argc - 1, argv + 1);
    mk_cli_emit_line(&cli, mk_json_cstr(&cli.out));
    if (cli.message[0]) {
        mk_os_write(2, "meok-cli: ", 10);
        mk_os_write(2, cli.message, strlen(cli.message));
        mk_os_write(2, "\n", 1);
    }
    mk_cli_free(&cli);
    return rc;
}

/* ====================================================================== version, help, echo */

int mk_cmd_version(mk_cli *cli, int argc, char **argv)
{
    mk_json_out *j = &cli->out;
    unsigned flags = 0;
    int have_image = mk_os_cfg_image_flags(&flags) == 0;
    int enforced = mk_os_cfg_process_enforced();
    int instrumented = have_image && (flags & MK_GUARD_CF_INSTRUMENTED) != 0;
    int has_table = have_image && (flags & MK_GUARD_CF_FUNCTION_TABLE) != 0;
    char hex[16];
    (void)argv;
    if (argc != 1) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "version takes no arguments");
    mk_cli_begin_ok(cli, "version");
    mk_json_kstr(j, "version", MK_VERSION_STR);
    mk_json_kstr(j, "mupdf", mk_mupdf_version());
    mk_json_kstr(j, "string", mk_version());
    mk_json_kstr(j, "config", MK_BUILD_CONFIG);
    mk_json_kstr(j, "arch", "x86_64");
    mk_json_kstr(j, "module", mk_os_module_name());
    mk_json_kint(j, "acp", mk_os_acp());
    snprintf(hex, sizeof hex, "0x%x", flags);
    mk_json_key(j, "cfg");
    mk_json_begin_object(j);
    /* on: guard table present and the process enforces it; image-only: table present, process does not enforce;
     * partial: instrumentation flag without a function table (an exe linked without --guard-cf); off: neither. */
    mk_json_kstr(j, "status", has_table ? (enforced == 1 ? "on" : "image-only") : instrumented ? "partial" : "off");
    mk_json_kbool(j, "image_instrumented", instrumented);
    mk_json_kbool(j, "image_function_table", has_table);
    mk_json_kstr(j, "image_guard_flags", have_image ? hex : "none");
    mk_json_key(j, "process_enforced");
    if (enforced < 0) mk_json_null(j); else mk_json_bool(j, enforced);
    mk_json_end_object(j);
    mk_json_end_object(j);
    return MK_EXIT_OK;
}

int mk_cmd_help(mk_cli *cli, int argc, char **argv)
{
    mk_json_out *j = &cli->out;
    size_t i;
    (void)argv;
    if (argc != 1) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "help takes no arguments");
    mk_cli_begin_ok(cli, "help");
    mk_json_key(j, "commands");
    mk_json_begin_array(j);
    for (i = 0; i < N_COMMANDS; i++) {
        if (k_commands[i].hidden) continue;
        if (k_commands[i].fn == mk_cmd_selftest && !mk_selftest_present()) continue;      /* WP-3.2 (C103): not listed where there are no tests */
        mk_json_begin_object(j);
        mk_json_kstr(j, "name", k_commands[i].name);
        mk_json_kstr(j, "help", k_commands[i].help);
        mk_json_end_object(j);
    }
    mk_json_end_array(j);
    mk_json_end_object(j);
    return MK_EXIT_OK;
}

int mk_cmd_echo(mk_cli *cli, int argc, char **argv)
{
    mk_json_out *j = &cli->out;
    int i;
    mk_cli_begin_ok(cli, "echo");
    mk_json_key(j, "args");
    mk_json_begin_array(j);
    for (i = 1; i < argc; i++) mk_json_str(j, argv[i]);
    mk_json_end_array(j);
    mk_json_key(j, "bytes");                           /* UTF-8 length of each argument as received */
    mk_json_begin_array(j);
    for (i = 1; i < argc; i++) mk_json_int(j, (long long)strlen(argv[i]));
    mk_json_end_array(j);
    mk_json_end_object(j);
    return MK_EXIT_OK;
}

/* ====================================================================== batch */
/* Script format, one JSON value per line (blank lines and lines starting with # are skipped):
 *   ["version"]                                  an array of strings: the argument vector, command first
 *   {"id":"a1","argv":["echo","홍길동"]}          an object with "argv" and an optional "id" (string or number)
 * Output, one line per command: {"line":N,["id":..,]"exit":CODE,"result":<the command's own document>},
 * then the batch summary document as the last line. Exit code: the highest code of any command. */

static int run_one(mk_cli *parent, int lineno, const char *text, size_t len)
{
    mk_cli sub;
    mk_json_out line;
    char err[160];
    mk_jv *root;
    const mk_jv *argv_v, *id_v = NULL;
    char **av = NULL;
    size_t n = 0, i;
    int rc;

    mk_cli_init(&sub);
    sub.in_batch = 1;
    mk_json_init(&line);
    root = mk_json_parse(text, len, err, sizeof err);
    if (!root) {
        rc = mk_cli_fail(&sub, MK_EXIT_USAGE, "BAD_SCRIPT_LINE", "line %d is not valid JSON: %s", lineno, err);
        goto emit;
    }
    if (mk_jv_type(root) == MK_JV_OBJ) { argv_v = mk_jv_get(root, "argv"); id_v = mk_jv_get(root, "id"); }
    else argv_v = root;
    if (mk_jv_type(argv_v) != MK_JV_ARR || mk_jv_size(argv_v) == 0) {
        rc = mk_cli_fail(&sub, MK_EXIT_USAGE, "BAD_SCRIPT_LINE", "line %d: expected an array of strings or an object with \"argv\"", lineno);
        goto emit;
    }
    n = mk_jv_size(argv_v);
    av = (char **)calloc(n + 1, sizeof *av);
    if (!av) { rc = mk_cli_fail(&sub, MK_EXIT_FAILED, "NO_MEMORY", "out of memory"); goto emit; }
    for (i = 0; i < n; i++) {
        const char *s = mk_jv_str(mk_jv_at(argv_v, i));
        if (!s) { rc = mk_cli_fail(&sub, MK_EXIT_USAGE, "BAD_SCRIPT_LINE", "line %d: argv[%d] is not a string", lineno, (int)i); goto emit; }
        av[i] = (char *)s;
    }
    rc = mk_cli_dispatch(&sub, (int)n, av);
emit:
    mk_json_begin_object(&line);
    mk_json_kint(&line, "line", lineno);
    if (id_v && mk_jv_type(id_v) == MK_JV_STR) mk_json_kstr(&line, "id", mk_jv_str(id_v));
    else if (id_v && mk_jv_type(id_v) == MK_JV_NUM) mk_json_knum(&line, "id", mk_jv_num(id_v));
    mk_json_kint(&line, "exit", rc);
    mk_json_key(&line, "result");
    mk_json_raw(&line, mk_json_cstr(&sub.out));
    mk_json_end_object(&line);
    mk_cli_emit_line(parent, mk_json_cstr(&line));
    mk_json_free(&line);
    mk_cli_free(&sub);
    free(av);
    mk_jv_free(root);
    return rc;
}

int mk_cli_run_script(mk_cli *cli, const char *text, size_t len, int *commands, int *failed)
{
    const char *p = text, *end = text + len;
    int lineno = 0, worst = 0;
    *commands = *failed = 0;
    if (len >= 3 && (unsigned char)p[0] == 0xEF && (unsigned char)p[1] == 0xBB && (unsigned char)p[2] == 0xBF) p += 3;   /* BOM */
    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        const char *le = nl ? nl : end, *s = p;
        int rc;
        lineno++;
        p = nl ? nl + 1 : end;
        while (s < le && (*s == ' ' || *s == '\t' || *s == '\r')) s++;
        while (le > s && (le[-1] == ' ' || le[-1] == '\t' || le[-1] == '\r')) le--;
        if (s == le || *s == '#') continue;
        rc = run_one(cli, lineno, s, (size_t)(le - s));
        (*commands)++;
        if (rc != 0) (*failed)++;
        if (rc > worst) worst = rc;
    }
    return worst;
}

int mk_cmd_batch(mk_cli *cli, int argc, char **argv)
{
    mk_json_out *j = &cli->out;
    char *text = NULL, err[200];
    size_t len = 0;
    int commands, failed, worst;
    if (argc != 2) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "usage: batch <script.jsonl | ->");
    if (cli->in_batch) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "batch cannot be nested");
    if (mk_os_read_file(argv[1], &text, &len, err, sizeof err) != 0)
        return mk_cli_fail(cli, MK_EXIT_OPEN, "OPEN", "cannot read script '%s': %s", argv[1], err);
    worst = mk_cli_run_script(cli, text, len, &commands, &failed);
    free(text);
    mk_json_reset(j);                                  /* the summary replaces anything left in out */
    mk_cli_begin_doc(cli, worst == 0, "batch");
    mk_json_kint(j, "commands", commands);
    mk_json_kint(j, "failed", failed);
    mk_json_kint(j, "exit", worst);
    mk_json_end_object(j);
    if (worst != 0)
        snprintf(cli->message, sizeof cli->message, "batch: %d of %d commands failed (highest exit code %d)", failed, commands, worst);
    return worst;
}
