/* mk_cmd_index.c: CLI `index`, the folder search (1.2, mk_index.h).
 *
 *   index add <folder> [--ocr]        the folder and everything below it is searched from now on; --ocr: pages that are pictures are read too (takes seconds a page)
 *   index remove <folder>             the texts of its files are erased at once
 *   index update [--file F] [--retry] [--jobs N] [--progress]
 *                                     reads what is new or changed since, forgets what is gone. --file: one file only; --retry: files that failed once more
 *   index search <words> [--max N]    every file that has all the words, "a phrase" in quotation marks as it stands
 *   index status [--files]            folders, counts, the last update; --files: every file that is not wholly in the index, with the reason
 *   index clear                       erases the whole index
 *   --dir D                           the index lies in D instead of Meok's data folder (tests)
 *   update --page-ms N --memory-mb N  the limits of a worker process: for one page, and of its memory (tests)
 *
 * Exit codes: 0, 1 usage, 2 there is no index or it does not open (INDEX_NONE, INDEX_BUSY, INDEX_FOREIGN, INDEX_DAMAGED, INDEX_NEWER), 3 failed. Pages are 1-based; page 0 is what stands on no page (title,
 * bookmarks, form fields, the file's name). `index worker` is the process that the update starts; it speaks through pipes and is of no use by hand. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_index.h"

static const char *k_usage = "index add <folder> [--ocr] | remove <folder> | update [--file F] [--retry] [--jobs N] [--progress] | search <words> [--max N] | status [--files] | clear, each with [--dir D]";

static int failed(mk_cli *cli, int exit_code)
{
    const char *err = mk_last_error(NULL), *msg = strstr(err, ": ");
    char code[48];
    size_t n = msg ? (size_t)(msg - err) : 0;
    if (!msg || n == 0 || n >= sizeof code) return mk_cli_fail(cli, exit_code, "INTERNAL", "%s", err);
    memcpy(code, err, n); code[n] = '\0';
    if (mk_error_text_ko(code)) snprintf(cli->message_ko, sizeof cli->message_ko, "%s", mk_error_text_ko(code));
    return mk_cli_fail(cli, !strcmp(code, "INTERNAL") ? MK_EXIT_FAILED : exit_code, code, "%s", msg + 2);
}

/* FILETIME (UTC) as 2026-12-30T04:05:06Z */
static void when(mk_json_out *j, const char *key, unsigned long long ft)
{
    long long sec = (long long)(ft / 10000000ull) - 11644473600ll, d = sec / 86400, z, era, doe, yoe, doy, mp;
    int s = (int)(sec % 86400), y, m;
    char t[48];
    if (!ft || sec < 0) { mk_json_key(j, key); mk_json_null(j); return; }
    z = d + 719468; era = z / 146097; doe = z - era * 146097; yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;      /* the civil calendar from a count of days */
    doy = doe - (365 * yoe + yoe / 4 - yoe / 100); mp = (5 * doy + 2) / 153;
    m = (int)(mp < 10 ? mp + 3 : mp - 9); y = (int)(yoe + era * 400) + (m <= 2);
    snprintf(t, sizeof t, "%04d-%02d-%02dT%02d:%02d:%02dZ", y, m, (int)(doy - (153 * mp + 2) / 5 + 1), s / 3600, s / 60 % 60, s % 60);
    mk_json_kstr(j, key, t);
}

static void counts(mk_json_out *j, const mk_ix_file *f)
{
    mk_json_kint(j, "pages", f->pages); mk_json_kint(j, "scanned_pages", f->scans); mk_json_kint(j, "pictures_read", f->read); mk_json_kint(j, "unreadable_pages", f->bad);
    mk_json_kint(j, "rrn", f->rrn); mk_json_kint(j, "phone", f->phone); mk_json_kint(j, "names", f->names);
}

static int not_whole(void *user, const mk_ix_file *f)
{
    mk_json_out *j = (mk_json_out *)user;
    if (f->state == MK_IX_DONE && !f->bad) return 0;
    mk_json_begin_object(j);
    mk_json_kstr(j, "file", f->path); mk_json_kstr(j, "state", mk_ix_state_name(f->state)); mk_json_kstr(j, "reason", f->why);
    counts(j, f);
    mk_json_end_object(j);
    return 0;
}

static void write_status(mk_json_out *j, mk_index *x, int files)
{
    mk_ix_sums s;
    mk_ix_stamp t;
    int i;
    mk_ix_sum(x, &s); mk_ix_last(x, &t);
    mk_json_key(j, "folders"); mk_json_begin_array(j);
    for (i = 0; i < mk_ix_folders(x); i++) {
        const mk_ix_folder *f = mk_ix_folder_at(x, i);
        mk_json_begin_object(j); mk_json_kstr(j, "path", f->path); mk_json_kbool(j, "ocr", f->ocr); mk_json_kbool(j, "missing", f->gone); mk_json_end_object(j);
    }
    mk_json_end_array(j);
    mk_json_kint(j, "files", s.files);
    mk_json_key(j, "states"); mk_json_begin_object(j);
    for (i = 0; i < MK_IX_STATES; i++) mk_json_kint(j, mk_ix_state_name(i), s.state[i]);
    mk_json_end_object(j);
    mk_json_kint(j, "pages", s.pages); mk_json_kint(j, "scanned_pages", s.scans); mk_json_kint(j, "unreadable_pages", s.bad); mk_json_kint(j, "files_with_unreadable_pages", s.bad_files);
    mk_json_kint(j, "bytes", (long long)s.bytes); mk_json_kint(j, "bytes_unused", (long long)s.dead);
    when(j, "updated", t.ended);
    mk_json_kint(j, "folders_not_entered", t.hidden); mk_json_kint(j, "folders_denied", t.denied); mk_json_kstr(j, "first_denied", t.first_denied);
    if (files) { mk_json_key(j, "not_whole"); mk_json_begin_array(j); mk_ix_each(x, not_whole, j); mk_json_end_array(j); }
}

typedef struct { mk_ix_hit *h; int n, max, oom; } hits;
static int take(void *user, mk_ix_hit *h)
{
    hits *l = (hits *)user;
    if (l->n < l->max) {
        if (l->n % 64 == 0) { mk_ix_hit *n = (mk_ix_hit *)realloc(l->h, (size_t)(l->n + 64) * sizeof *n); if (!n) { l->oom = 1; return 1; } l->h = n; }
        mk_ix_hit_take(&l->h[l->n++], h);
    }
    return 0;
}
static int by_time(const void *a, const void *b)
{
    const mk_ix_hit *x = (const mk_ix_hit *)a, *y = (const mk_ix_hit *)b;
    return x->f.mtime > y->f.mtime ? -1 : x->f.mtime < y->f.mtime ? 1 : strcmp(x->f.path, y->f.path);
}

static int search(mk_cli *cli, mk_index *x, const char *q, int max)
{
    mk_json_out *j = &cli->out;
    hits l;
    mk_ix_found sum;
    int i, k, rc = 0;
    memset(&l, 0, sizeof l);
    l.max = max;
    if (mk_ix_search(x, q, take, &l, NULL, &sum) != MK_OK) {
        const char *e = mk_last_error(NULL);
        rc = failed(cli, !strncmp(e, "QUERY_", 6) ? MK_EXIT_USAGE : MK_EXIT_FAILED);
    } else if (l.oom) rc = mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory");
    else {
        if (l.n) qsort(l.h, (size_t)l.n, sizeof *l.h, by_time);
        mk_cli_begin_ok(cli, "index");
        mk_json_kint(j, "files", sum.files); mk_json_kint(j, "found", sum.hits); mk_json_kint(j, "unread", sum.unread); mk_json_knum(j, "ms", (double)(long long)(sum.ms * 10) / 10);
        mk_json_key(j, "hits"); mk_json_begin_array(j);
        for (i = 0; i < l.n; i++) {
            const mk_ix_hit *h = &l.h[i];
            mk_json_begin_object(j);
            mk_json_kstr(j, "file", h->f.path); when(j, "modified", h->f.mtime); mk_json_kstr(j, "state", mk_ix_state_name(h->f.state));
            counts(j, &h->f);
            mk_json_kint(j, "hits", h->hits); mk_json_kint(j, "page", h->page); mk_json_kbool(j, "aside", h->aside);
            mk_json_kint(j, "pages_with_hits", h->n_pages);
            mk_json_key(j, "hit_pages"); mk_json_begin_array(j);
            for (k = 0; k < h->n_pages && k < MK_IX_PAGES; k++) mk_json_int(j, abs(h->pages[k]));
            mk_json_end_array(j);
            mk_json_key(j, "comment_pages"); mk_json_begin_array(j);                                /* of these, the pages that have it in a comment only */
            for (k = 0; k < h->n_pages && k < MK_IX_PAGES; k++) if (h->pages[k] < 0) mk_json_int(j, -h->pages[k]);
            mk_json_end_array(j);
            mk_json_kstr(j, "text", h->found ? h->found : ""); mk_json_kstr(j, "context", h->around ? h->around : "");
            mk_json_end_object(j);
        }
        mk_json_end_array(j);
        mk_json_end_object(j);
    }
    for (i = 0; i < l.n; i++) mk_ix_hit_free(&l.h[i]);
    free(l.h);
    return rc;
}

static void show(void *user, const mk_ix_progress *p)
{
    static const char *const name[] = { "done", "looking for files", "reading", "reading pictures", "tidying up" };
    double *last = (double *)user, t = mk_os_now_ms();
    if (t - *last < 1000 && p->phase != 0) return;
    *last = t;
    fprintf(stderr, "%s: found %d, %d of %d, failed %d\n", name[p->phase >= 0 && p->phase <= 4 ? p->phase : 0], p->found, p->done, p->todo, p->failed);
}

int mk_cmd_index(mk_cli *cli, int argc, char **argv)
{
    mk_json_out *j = &cli->out;
    const char *what = argc > 1 ? argv[1] : "", *arg = NULL, *dir = NULL, *file = NULL;
    int i, ocr = 0, retry = 0, jobs = 0, progress = 0, files = 0, max = 1000, page_ms = 0, memory = 0, wait = 0, rc = 0, write, n;
    mk_index *x = NULL;
    if (!strcmp(what, "worker")) mk_os_terminate_self(mk_ix_worker() < 0 ? 3 : 0);                 /* nothing may follow its last answer, not even a result document */
    for (i = 2; i < argc; i++) {
        const char *a = argv[i], *v = NULL;
        if (!strcmp(a, "--dir") || !strcmp(a, "--file") || !strcmp(a, "--jobs") || !strcmp(a, "--max") || !strcmp(a, "--page-ms") || !strcmp(a, "--memory-mb")) {
            if (i + 1 >= argc) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "option '%s' needs a value. usage: %s", a, k_usage);
            v = argv[++i];
            if (!strcmp(a, "--dir")) dir = v;
            else if (!strcmp(a, "--file")) file = v;
            else if (!strcmp(a, "--jobs")) { jobs = atoi(v); if (jobs < 1 || jobs > 8) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--jobs takes 1 to 8"); }
            else if (!strcmp(a, "--page-ms")) page_ms = atoi(v);
            else if (!strcmp(a, "--memory-mb")) memory = atoi(v);
            else { max = atoi(v); if (max < 1) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--max takes a number above 0"); }
        } else if (!strcmp(a, "--ocr")) ocr = 1;
        else if (!strcmp(a, "--retry")) retry = 1;
        else if (!strcmp(a, "--progress")) progress = 1;
        else if (!strcmp(a, "--files")) files = 1;
        else if (!strcmp(a, "--wait")) wait = 1;
        else if (a[0] == '-' && a[1] == '-') return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "unknown option '%s'. usage: %s", a, k_usage);
        else if (arg) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "unexpected argument '%s'. usage: %s", a, k_usage);
        else arg = a;
    }
    write = !strcmp(what, "add") || !strcmp(what, "remove") || !strcmp(what, "update");
    if (!strcmp(what, "clear")) {
        if (mk_ix_erase(dir) != MK_OK) return failed(cli, MK_EXIT_OPEN);
        mk_cli_begin_ok(cli, "index"); mk_json_end_object(j);
        return 0;
    }
    if ((!write && strcmp(what, "search") && strcmp(what, "status")) || (!arg && (!strcmp(what, "add") || !strcmp(what, "remove") || !strcmp(what, "search")))) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "usage: %s", k_usage);
    if (write && strcmp(what, "add") && !mk_ix_exists(dir)) { snprintf(cli->message_ko, sizeof cli->message_ko, "%s", mk_error_text_ko("INDEX_NONE")); return mk_cli_fail(cli, MK_EXIT_OPEN, "INDEX_NONE", "There is no index yet."); }
    for (n = 0; mk_ix_open(dir, write, &x) != MK_OK; n++) {                                          /* --wait: up to ten minutes for the one that works on the index; a first reading of many files may take that long */
        if (!wait || n >= 1200 || strncmp(mk_last_error(NULL), "INDEX_BUSY", 10)) return failed(cli, MK_EXIT_OPEN);
        mk_os_sleep_ms(500);
    }
    if (!strcmp(what, "add")) {
        n = mk_ix_folder_add(x, arg, ocr);
        if (n < 0) rc = failed(cli, MK_EXIT_OPEN);
        else { mk_cli_begin_ok(cli, "index"); mk_json_kstr(j, "result", n == 1 ? "added" : n == 2 ? "covered" : "known"); write_status(j, x, 0); mk_json_end_object(j); }
    } else if (!strcmp(what, "remove")) {
        n = mk_ix_folder_remove(x, arg);
        if (n == -1) rc = mk_cli_fail(cli, MK_EXIT_USAGE, "INDEX_NO_FOLDER", "The index has no such folder: %s", arg);
        else if (n < 0) rc = failed(cli, MK_EXIT_FAILED);
        else { if (mk_ix_tidy(x) < 0) rc = failed(cli, MK_EXIT_FAILED); else { mk_cli_begin_ok(cli, "index"); mk_json_kint(j, "forgotten", n); write_status(j, x, 0); mk_json_end_object(j); } }
    } else if (!strcmp(what, "update")) {
        mk_ix_update_opts o;
        mk_ix_progress p;
        double last = 0, t0 = mk_os_now_ms();
        memset(&o, 0, sizeof o); memset(&p, 0, sizeof p);
        o.jobs = jobs; o.retry = retry; o.only = file; o.page_ms = page_ms; o.memory = (size_t)(memory > 0 ? memory : 0) << 20;
        if (progress) { o.tell = show; o.user = &last; }
        if (mk_ix_update(x, &o, &p) != MK_OK) rc = failed(cli, MK_EXIT_FAILED);
        else {
            mk_cli_begin_ok(cli, "index");
            mk_json_kint(j, "found", p.found); mk_json_kint(j, "added", p.added); mk_json_kint(j, "changed", p.changed); mk_json_kint(j, "moved", p.moved); mk_json_kint(j, "removed", p.removed);
            mk_json_kint(j, "failed", p.failed); mk_json_knum(j, "ms", (double)(long long)(mk_os_now_ms() - t0));
            write_status(j, x, files);
            mk_json_end_object(j);
        }
    } else if (!strcmp(what, "search")) rc = search(cli, x, arg, max);
    else { mk_cli_begin_ok(cli, "index"); mk_json_kstr(j, "dir", mk_ix_dir(x)); write_status(j, x, files); mk_json_end_object(j); }
    mk_ix_close(x);
    return rc;
}
