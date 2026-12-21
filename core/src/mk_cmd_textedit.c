/* mk_cmd_textedit.c: the CLI command replace-text (design 4.7, WP-1.11).
 *
 *   replace-text <in> -o <out> --find STR --with STR [--occurrence N | --all] [--page N] [--font NAME] [--allow-overflow] [--overwrite] [--password P] [--strict]
 *
 * --find STR is matched as the text index matches (across normalisation, not across runs); --occurrence N takes the Nth match (1 by default) of the page given by --page, or of
 * the document in page order; --all replaces every match, last to first on each page, one journal operation each. --font NAME makes the new text use that Windows family
 * (every character must be in it); --allow-overflow inserts text that needs more than the room to the next text (squeezed to 90 %), which is refused otherwise.
 * Hidden test switches: --test-hide-font NAME (tier 2 cannot use that family), --test-fail-selfcheck (T-EDIT-09), --test-undo (apply, undo every replacement, save what is left), --test-redo (apply, undo every replacement, redo them all, save),
 * --test-append-text (WP-2.9b: the new text is appended after the page, the placement of WP-1.11).
 * Exit codes as 4.7: 1 usage, 2 the input cannot be opened, 3 the edit was refused or failed (no such text, invisible or vertical text, no glyph), 4 the self-check failed
 * (nothing is written), 5 with --strict when a warning was given (font substituted, overflow). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_priv.h"
#include "mk_text.h"

typedef struct { const char *name; int has_value; const char *val; int seen; } eopt;

static eopt *efind(eopt *o, int no, const char *name) { int i; for (i = 0; i < no; i++) if (strcmp(o[i].name, name) == 0) return &o[i]; return NULL; }
#define SEEN(o, no, n) (efind((o), (no), (n))->seen > 0)
#define VAL(o, no, n)  (efind((o), (no), (n))->seen > 0 ? efind((o), (no), (n))->val : NULL)

static int eparse(mk_cli *cli, int argc, char **argv, eopt *o, int no, const char **pos, const char *usage)
{
    int i, k, npos = 0;
    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (a[0] == '-' && a[1] != '\0' && !(a[1] >= '0' && a[1] <= '9')) {
            for (k = 0; k < no && strcmp(o[k].name, a) != 0; k++) { }
            if (k == no) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "unknown option '%s'. usage: %s", a, usage);
            if (o[k].has_value) {
                if (i + 1 >= argc) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "option '%s' needs a value. usage: %s", a, usage);
                o[k].val = argv[++i];
            }
            o[k].seen++;
        } else {
            if (npos >= 1) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "unexpected argument '%s'. usage: %s", a, usage);
            pos[npos++] = a;
        }
    }
    return 0;
}

static int efail(mk_cli *cli, mk_session *s, mk_status st)
{
    const char *err = mk_last_error(s), *msg = strstr(err, ": ");
    char code[48];
    size_t n = msg ? (size_t)(msg - err) : 0;
    int exit_code = st == MK_E_VERIFY_FAILED ? MK_EXIT_VERIFY : strncmp(err, "USAGE: ", 7) == 0 || strncmp(err, "PAGE_RANGE: ", 12) == 0 ? MK_EXIT_USAGE : MK_EXIT_FAILED;
    if (!msg || n == 0 || n >= sizeof code) return mk_cli_fail(cli, exit_code, "INTERNAL", "%s", err);
    memcpy(code, err, n);
    code[n] = '\0';
    if (mk_error_text_ko(code)) snprintf(cli->message_ko, sizeof cli->message_ko, "%s", mk_error_text_ko(code));
    return mk_cli_fail(cli, exit_code, code, "%s", msg + 2);
}

/* run text with the code points [b, e) replaced by `with`: malloc'd */
static char *compose(const char *text, int b, int e, const char *with)
{
    const char *p = text, *pb = NULL, *pe = NULL;
    int k = 0;
    char *out;
    size_t n;
    for (;;) {
        if (k == b) pb = p;
        if (k == e) { pe = p; break; }
        if (!*p) break;
        mk_utf8_next(&p);
        k++;
    }
    if (!pb || !pe) return NULL;
    n = (size_t)(pb - text) + strlen(with) + strlen(pe) + 1;
    out = (char *)malloc(n);
    if (!out) return NULL;
    memcpy(out, text, (size_t)(pb - text));
    strcpy(out + (pb - text), with);
    strcat(out, pe);
    return out;
}

int mk_cmd_replace_text(mk_cli *cli, int argc, char **argv)
{
    static const char *usage = "replace-text <in> -o <out> --find STR --with STR [--occurrence N | --all] [--page N] [--font NAME] [--allow-overflow] [--overwrite] [--password P] [--strict]";
    eopt o[] = { { "-o", 1, NULL, 0 }, { "--find", 1, NULL, 0 }, { "--with", 1, NULL, 0 }, { "--occurrence", 1, NULL, 0 }, { "--all", 0, NULL, 0 }, { "--page", 1, NULL, 0 },
                 { "--font", 1, NULL, 0 }, { "--allow-overflow", 0, NULL, 0 }, { "--overwrite", 0, NULL, 0 }, { "--password", 1, NULL, 0 }, { "--strict", 0, NULL, 0 },
                 { "--test-hide-font", 1, NULL, 0 }, { "--test-fail-selfcheck", 0, NULL, 0 }, { "--test-undo", 0, NULL, 0 }, { "--test-redo", 0, NULL, 0 }, { "--test-append-text", 0, NULL, 0 } };
    const int no = (int)(sizeof o / sizeof o[0]);
    const char *pos[1] = { NULL }, *find, *with;
    int rc, npages, p0, p1, pg, k, occ = 1, count = 0, warned = 0, undone = 0, redone = 0, can_undo_apply, doc_hit = 0;
    mk_session *s = NULL;
    mk_json_out items, rep, one, *j = &cli->out;
    mk_run_opts ro;
    mk_status ms = MK_OK;
    double t0, t1;
    char *end;
    memset(&ro, 0, sizeof ro);
    mk_json_init(&items); mk_json_init(&rep); mk_json_init(&one);
    mk_json_begin_array(&items);
    if ((rc = eparse(cli, argc, argv, o, no, pos, usage)) != 0) goto out_noopen;
    if (!pos[0] || !SEEN(o, no, "-o") || !SEEN(o, no, "--find") || !SEEN(o, no, "--with") || !VAL(o, no, "--find")[0]) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "usage: %s", usage); goto out_noopen; }
    if (SEEN(o, no, "--all") && SEEN(o, no, "--occurrence")) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--all and --occurrence exclude each other"); goto out_noopen; }
    find = VAL(o, no, "--find"); with = VAL(o, no, "--with");
    if (SEEN(o, no, "--occurrence")) { occ = (int)strtol(VAL(o, no, "--occurrence"), &end, 10); if (*end || occ < 1) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--occurrence takes a number from 1"); goto out_noopen; } }
    if (SEEN(o, no, "--font")) ro.font_family = VAL(o, no, "--font");
    if (SEEN(o, no, "--allow-overflow")) ro.flags |= MK_RUN_FORCE;
    if (mk_open(pos[0], VAL(o, no, "--password"), &s) != MK_OK) { rc = mk_cli_fail(cli, MK_EXIT_OPEN, "OPEN", "%s", mk_last_error(NULL)); goto out_noopen; }
    npages = mk_page_count(s);
    p0 = 0; p1 = npages;
    if (SEEN(o, no, "--page")) {
        long v = strtol(VAL(o, no, "--page"), &end, 10);
        if (*end || v < 1 || v > npages) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "PAGE_RANGE", "--page takes a page from 1 to %d", npages); goto done; }
        p0 = (int)v - 1; p1 = p0 + 1;
    }
    mk_textedit_test(SEEN(o, no, "--test-fail-selfcheck"), VAL(o, no, "--test-hide-font"));
    mk_textedit_test_append(SEEN(o, no, "--test-append-text"));
    t0 = mk_os_now_ms();
    for (pg = p0; pg < p1 && ms == MK_OK; pg++) {
        int total = 0, first = 1, last = 0;
        if ((ms = mk_run_find(s, pg, find, 0, NULL, NULL, NULL, &total)) != MK_OK) break;
        if (SEEN(o, no, "--all")) { first = 1; last = total; }
        else if (SEEN(o, no, "--page")) { first = last = occ; if (occ > total) { ms = mk_fail(s, MK_E_ARG, "NO_MATCH", "'%s' was found %d time(s) on page %d, not %d.", find, total, pg + 1, occ); break; } }
        else if (doc_hit + total >= occ && !count) { first = last = occ - doc_hit; }
        else { doc_hit += total; continue; }
        for (k = last; k >= first && ms == MK_OK; k--) {
            mk_run run;
            int b = 0, e = 0;
            char *nt;
            if ((ms = mk_run_find(s, pg, find, k, &run, &b, &e, NULL)) != MK_OK) break;
            nt = compose(run.text, b, e, with);
            if (!nt) { mk_run_free(&run); ms = mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory"); break; }
            mk_json_reset(&one);
            ms = mk_run_replace_ex(s, &run, nt, &ro, &one);
            free(nt);
            mk_run_free(&run);
            if (ms != MK_OK) break;
            mk_json_raw(&items, mk_json_cstr(&one));
            count++;
            if (strstr(mk_json_cstr(&one), "\"code\"")) warned = 1;
        }
    }
    t1 = mk_os_now_ms();
    mk_textedit_test(0, NULL);
    mk_textedit_test_append(0);
    if (ms == MK_OK && count == 0) ms = mk_fail(s, MK_E_ARG, "NO_MATCH", "'%s' was not found%s.", find, SEEN(o, no, "--page") ? " on that page" : " in the document");
    if (ms != MK_OK) { rc = efail(cli, s, ms); goto done; }
    mk_json_end_array(&items);
    can_undo_apply = mk_can_undo(s);
    if (SEEN(o, no, "--test-undo") || SEEN(o, no, "--test-redo")) { for (k = 0; k < count; k++) if (mk_undo(s) != MK_OK) { rc = mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "undo failed"); goto done; } undone = 1; }
    if (SEEN(o, no, "--test-redo")) { for (k = 0; k < count; k++) if (mk_redo(s) != MK_OK) { rc = mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "redo failed"); goto done; } undone = 0; redone = 1; }
    {
        mk_save_opts so;
        mk_save_opts_init(&so);
        so.allow_overwrite = SEEN(o, no, "--overwrite");
        ms = mk_save(s, VAL(o, no, "-o"), &so, &rep, NULL);
        if (ms != MK_OK) { rc = efail(cli, s, ms); goto done; }
    }
    mk_cli_begin_ok(cli, "replace-text");
    mk_json_kstr(j, "file", pos[0]);
    mk_json_kstr(j, "output", VAL(o, no, "-o"));
    mk_json_kint(j, "pages_in", npages);
    mk_json_kint(j, "count", count);
    mk_json_kbool(j, "undone_before_save", undone);
    mk_json_kbool(j, "redone_before_save", redone);
    mk_json_kbool(j, "can_undo_after_apply", can_undo_apply > 0);
    mk_json_kbool(j, "can_undo_after_save", mk_can_undo(s) != 0);
    mk_json_knum(j, "apply_ms", t1 - t0);
    mk_json_key(j, "replaced");
    mk_json_raw(j, mk_json_cstr(&items));
    mk_json_key(j, "save");
    mk_json_raw(j, mk_json_cstr(&rep));
    mk_json_end_object(j);
    rc = SEEN(o, no, "--strict") && (warned || s->repaired) ? MK_EXIT_WARN : MK_EXIT_OK;
done:
    mk_textedit_test(0, NULL);
    mk_textedit_test_append(0);
    mk_close(s);
out_noopen:
    mk_json_free(&items); mk_json_free(&rep); mk_json_free(&one);
    return rc;
}
