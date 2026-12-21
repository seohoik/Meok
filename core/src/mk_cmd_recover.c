/* mk_cmd_recover.c: the test harness of the recovery snapshot (WP-2.8): `recover-trial`, and the document signature the in-process tests share.
 *
 *   recover-trial <in> --dir <recovery folder> --recovered <out> [--control <out>] [--password P] [--edits LIST]
 *
 * Opens <in>, makes the edits of LIST (default "note,rect,pages,stamp"; each is one journal operation: a note on page 1, a rectangle on the last page,
 * the first two pages swapped, a watermark), writes a recovery file, opens a second session from it as a relaunch after a kill would, and compares the two
 * by signature (page count, the pixels of every page at 50 %, the text of every page, the annotation list). --recovered saves the recovered session; --control
 * saves the session that made the edits, so a test can compare the two files with other readers. One JSON document: ok, same, the times, the sizes, what was
 * skipped and why. The command is test-only (carried item C29 covers the other test switches); it never touches the profile folder. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_priv.h"

void mk_recovery_signature(mk_session *s, char out[33], char *text, size_t text_cap)
{
    fz_context *ctx = s->ctx;
    fz_md5 md;
    unsigned char d[16];
    int i, n = mk_page_count(s);
    mk_json_out j;
    static const char *h = "0123456789abcdef";
    if (text && text_cap) text[0] = '\0';
    fz_md5_init(&md);
    for (i = 0; i < n; i++) {
        fz_pixmap *pm = NULL;
        fz_stext_page *tp = NULL;
        fz_buffer *b = NULL;
        fz_output *o = NULL;
        fz_var(pm); fz_var(tp); fz_var(b); fz_var(o);
        fz_try(ctx) {
            unsigned char *tx;
            size_t tn;
            pm = fz_new_pixmap_from_page_number(ctx, s->doc, i, fz_scale(0.5f, 0.5f), fz_device_rgb(ctx), 0);
            fz_md5_update(&md, fz_pixmap_samples(ctx, pm), (size_t)fz_pixmap_width(ctx, pm) * (size_t)fz_pixmap_height(ctx, pm) * (size_t)fz_pixmap_components(ctx, pm));
            tp = fz_new_stext_page_from_page_number(ctx, s->doc, i, NULL);
            b = fz_new_buffer(ctx, 256);
            o = fz_new_output_with_buffer(ctx, b);
            fz_print_stext_page_as_text(ctx, o, tp);
            fz_close_output(ctx, o);
            tn = fz_buffer_storage(ctx, b, &tx);
            fz_md5_update(&md, tx, tn);
            if (text && strlen(text) + tn + 8 < text_cap) snprintf(text + strlen(text), text_cap - strlen(text), "[%.*s]", (int)(tn > 60 ? 60 : tn), tx);
        }
        fz_always(ctx) { fz_drop_output(ctx, o); fz_drop_buffer(ctx, b); fz_drop_stext_page(ctx, tp); fz_drop_pixmap(ctx, pm); }
        fz_catch(ctx) fz_md5_update(&md, (const unsigned char *)"ERR", 3);
    }
    mk_json_init(&j);
    if (mk_annot_list(s, -1, &j) == MK_OK) fz_md5_update(&md, (const unsigned char *)mk_json_cstr(&j), strlen(mk_json_cstr(&j)));
    mk_json_free(&j);
    fz_md5_update(&md, (const unsigned char *)&n, sizeof n);
    fz_md5_final(&md, d);
    for (i = 0; i < 16; i++) { out[2 * i] = h[d[i] >> 4]; out[2 * i + 1] = h[d[i] & 15]; }
    out[32] = '\0';
}

static int has(const char *list, const char *w)
{
    size_t n = strlen(w);
    const char *p = list;
    while ((p = strstr(p, w)) != NULL) {
        if ((p == list || p[-1] == ',') && (p[n] == '\0' || p[n] == ',')) return 1;
        p += n;
    }
    return 0;
}

int mk_cmd_recover_trial(mk_cli *cli, int argc, char **argv)
{
    const char *in = NULL, *dir = NULL, *rout = NULL, *cout = NULL, *pw = NULL, *edits = "note,rect,pages,stamp";
    int i, id = 0, n, same = 0, failed_edits = 0, fail_reopen = 0;
    mk_session *a = NULL, *b = NULL;
    mk_recovery_info wi, oi;
    mk_status st;
    char sa[33], sb[33];
    mk_json_out *j = &cli->out;
    mk_save_opts so;
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--dir") && i + 1 < argc) dir = argv[++i];
        else if (!strcmp(argv[i], "--recovered") && i + 1 < argc) rout = argv[++i];
        else if (!strcmp(argv[i], "--control") && i + 1 < argc) cout = argv[++i];
        else if (!strcmp(argv[i], "--password") && i + 1 < argc) pw = argv[++i];
        else if (!strcmp(argv[i], "--edits") && i + 1 < argc) edits = argv[++i];
        else if (!strcmp(argv[i], "--test-fail-reopen")) fail_reopen = 1;                       /* WP-4.G (RR-4) */
        else if (argv[i][0] != '-' && !in) in = argv[i];
        else return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "recover-trial <in> --dir D --recovered OUT [--control OUT] [--password P] [--edits note,rect,pages,stamp]");
    }
    if (!in || !dir || !rout) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "recover-trial <in> --dir D --recovered OUT [--control OUT] [--password P] [--edits note,rect,pages,stamp]");
    mk_recovery_test(1, 0, 0);                                              /* one process writes and recovers: its own pid is not "another window" */
    if ((st = mk_open(in, pw, &a)) != MK_OK) return mk_cli_fail(cli, MK_EXIT_OPEN, "OPEN", "%s", mk_last_error(NULL));
    n = mk_page_count(a);
    if (has(edits, "note") && mk_annot_add_note(a, 0, 40, 40, "recovery note", &id) != MK_OK) failed_edits++;
    if (has(edits, "rect") && mk_annot_add_rect(a, n - 1, (mk_rect){30, 30, 120, 70}, (float[3]){1.0f, 0.0f, 0.0f}, 2.0f, &id) != MK_OK) failed_edits++;
    if (has(edits, "pages") && n >= 2) {
        mk_plan_entry *pl = (mk_plan_entry *)calloc((size_t)n, sizeof *pl);
        if (pl) {
            for (i = 0; i < n; i++) pl[i].page = i;
            pl[0].page = 1; pl[1].page = 0;
            if (mk_pages_apply(a, pl, n, MK_PAGES_BM_KEEP, NULL) != MK_OK) failed_edits++;
            free(pl);
        }
    }
    if (has(edits, "stamp")) {
        mk_stamp stp;
        char sid[16];
        mk_stamp_init(&stp, MK_STAMP_WATERMARK);
        snprintf(stp.text, sizeof stp.text, "RECOVERY");
        if (mk_stamp_apply(a, &stp, sid, sizeof sid) != MK_OK) failed_edits++;
    }
    mk_recovery_signature(a, sa, NULL, 0);
    st = mk_recovery_write(a, dir, &wi);
    mk_cli_begin_ok(cli, "recover-trial");
    mk_json_kint(j, "pages", n);
    mk_json_kint(j, "failed_edits", failed_edits);
    mk_json_kbool(j, "dirty", mk_is_dirty(a));
    mk_json_kint(j, "write_status", st);
    mk_json_kint(j, "skipped", wi.skipped);
    mk_json_kstr(j, "reason", wi.reason);
    mk_json_kstr(j, "write_error", st == MK_OK ? "" : mk_last_error(a));
    if (st == MK_OK && wi.skipped == MK_REC_WRITTEN) {
        mk_json_knum(j, "write_ms", wi.ms);
        mk_json_kint(j, "tail_bytes", (long long)wi.tail_bytes);
        g_mk_test_hooks.reopen_fail = fail_reopen;
        st = mk_recovery_open(dir, in, &b, &oi);
        g_mk_test_hooks.reopen_fail = 0;
        mk_json_kint(j, "open_status", st);
        mk_json_kstr(j, "open_error", st == MK_OK ? "" : mk_last_error(NULL));
        mk_json_knum(j, "open_ms", oi.ms);
        if (b) {
            mk_recovery_signature(b, sb, NULL, 0);
            same = strcmp(sa, sb) == 0;
            mk_json_kbool(j, "recovered_dirty", mk_is_dirty(b));
            mk_json_kbool(j, "recovered_can_undo", mk_can_undo(b));
            mk_save_opts_init(&so);
            so.allow_overwrite = 1;
            if (cout) { st = mk_save(a, cout, &so, NULL, NULL); mk_json_kint(j, "control_save", st); }
            st = mk_save(b, rout, &so, NULL, NULL);
            mk_json_kint(j, "recovered_save", st);
            mk_json_kbool(j, "dirty_after_save", mk_is_dirty(b));
        }
    }
    mk_json_kbool(j, "same", same);
    mk_json_kstr(j, "sig_edited", sa);
    mk_json_kstr(j, "sig_recovered", b ? sb : "");
    mk_json_end_object(j);
    if (a) mk_close(a);
    if (b) mk_close(b);
    mk_recovery_test(0, 0, 0);
    return MK_EXIT_OK;
}
