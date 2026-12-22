/* mk_cmd_sanitize.c: CLI `sanitize` (design 4.7, 5.5, WP-1.7).
 *
 *   sanitize <in> -o <out> [--profile share|full|hits|none] [--set ITEM=VALUE]... [--from-scan FILE [--only high,medium,low]] [--pii TYPES]
 *            [--no-name-propagate] [--overwrite] [--password P] [--strict]
 *
 * The profile (default share) sets every item of 5.5; --set changes one afterwards:
 *   info=keep|share|all  xmp=keep|remove  authors=keep|remove  comments=keep|remove|flatten  attachments=keep|remove
 *   javascript=keep|remove  bookmarks=keep|all|hits  forms=keep|flatten  cleanup=keep|remove
 * Targets (5.3.5, C19): --from-scan names a `pii-scan` document, whose checked non-page items (or those --only selects) are applied; --pii runs a live scan
 * of the given types (name, rrn, phone) and applies its checked non-page items. bookmarks=hits needs hits: without either option the default scan runs.
 * The output is a NEW file through mk_save (the input is never written; --overwrite for an output that exists). The result document has "sanitize" (the report of
 * mk_sanitize_opts in core.h: one status per item and one line per target) and "warnings". Exit codes as 4.7: 1 usage, 2 cannot open, 3 failed, 5 warnings with
 * --strict (a target not found again, a repaired source). Since WP-2.3 the saved file is verified before anything is replaced (design 4.6 step 4, the same plan as `redact`):
 * a checked target or an applied item that is still in the file is exit 4, VERIFY_FAILED, no output file (the page label gap that kept this out in WP-1.8 is closed, C24). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_redact.h"
#include "mk_verify.h"
#include "mk_pii.h"
#include "mk_verify.h"

static const char *k_usage = "sanitize <in> -o <out> [--profile share|full|hits|none] [--set ITEM=VALUE]... [--from-scan FILE [--only high,medium,low]] [--pii TYPES] [--no-name-propagate] "
                             "[--overwrite] [--password P] [--strict]   ITEM: info xmp authors comments attachments javascript bookmarks forms cleanup";

/* One non-page item of a pii-scan document as a target. 0 added, 1 not usable (no `where` or no text), -1 out of memory. */
int mk_np_add_item(mk_np_list *l, const mk_jv *it)
{
    const mk_jv *wh = mk_jv_get(it, "where"), *tx = mk_jv_get(it, "text"), *nz = mk_jv_get(it, "normalized"), *pg = mk_jv_get(it, "page"), *lc = mk_jv_get(it, "location"), *ob = mk_jv_get(it, "object");
    int loc = lc ? mk_np_location(mk_jv_str(lc)) : -1, page = pg ? (int)mk_jv_num(pg) : -1, obj = ob ? (int)mk_jv_num(ob) : 0;
    if (!wh || !mk_jv_str(wh) || !mk_jv_str(wh)[0] || !tx || !mk_jv_str(tx) || !mk_jv_str(tx)[0] || loc <= 0) return 1;
    return mk_np_list_add(l, loc, page < 1 ? -1 : page - 1, obj, mk_jv_str(wh), mk_jv_str(tx), nz && mk_jv_str(nz) ? mk_jv_str(nz) : "") < 0 ? -1 : 0;
}

static int item_on(const mk_jv *it, unsigned only, int flagged_never)
{
    const mk_jv *chk = mk_jv_get(it, "checked"), *cf = mk_jv_get(it, "confidence"), *fl = mk_jv_get(it, "flags");
    const char *c = cf ? mk_jv_str(cf) : "";
    size_t k;
    int flagged = 0;
    for (k = 0; fl && k < mk_jv_size(fl); k++) { const char *f = mk_jv_str(mk_jv_at(fl, k)); if (f && (!strcmp(f, "allowlisted") || !strcmp(f, "masked_already"))) flagged = 1; }
    if (only) {
        unsigned bit = c && !strcmp(c, "high") ? 1u << MK_CONF_HIGH : c && !strcmp(c, "medium") ? 1u << MK_CONF_MEDIUM : c && !strcmp(c, "low") ? 1u << MK_CONF_LOW : 0;
        return (only & bit) && !flagged;
    }
    if (flagged_never && flagged) return 0;
    return chk && mk_jv_bool(chk);
}

int mk_scan_item_on(const mk_jv *items, const mk_jv *it, unsigned only, int flagged_never)
{
    const mk_jv *fr = mk_jv_get(it, "from");
    size_t i;
    if (!item_on(it, only, flagged_never)) return 0;
    if (!fr || mk_jv_type(fr) != MK_JV_NUM || mk_jv_num(fr) < 1) return 1;
    for (i = 0; i < mk_jv_size(items); i++) {                                       /* the source is another item of the same file; one that is missing leaves the hit to its own state */
        const mk_jv *src = mk_jv_at(items, i), *id = mk_jv_get(src, "id");
        if (src != it && id && mk_jv_type(id) == MK_JV_NUM && (int)mk_jv_num(id) == (int)mk_jv_num(fr)) return item_on(src, only, flagged_never);
    }
    return 1;
}

static const struct { const char *name; size_t off; const char *vals[3]; } k_set[] = {
    { "info", offsetof(mk_sanitize_opts, info), { "keep", "share", "all" } },
    { "xmp", offsetof(mk_sanitize_opts, xmp), { "keep", "remove", NULL } },
    { "authors", offsetof(mk_sanitize_opts, annot_authors), { "keep", "remove", NULL } },
    { "comments", offsetof(mk_sanitize_opts, comments), { "keep", "remove", "flatten" } },
    { "attachments", offsetof(mk_sanitize_opts, attachments), { "keep", "remove", NULL } },
    { "javascript", offsetof(mk_sanitize_opts, javascript), { "keep", "remove", NULL } },
    { "bookmarks", offsetof(mk_sanitize_opts, bookmarks), { "keep", "all", "hits" } },
    { "forms", offsetof(mk_sanitize_opts, forms), { "keep", "flatten", NULL } },
    { "cleanup", offsetof(mk_sanitize_opts, cleanup), { "keep", "remove", NULL } },
};

static int set_item(mk_sanitize_opts *o, const char *kv)
{
    const char *eq = strchr(kv, '=');
    size_t i, k, nl = eq ? (size_t)(eq - kv) : 0;
    for (i = 0; eq && i < sizeof k_set / sizeof *k_set; i++) {
        if (strlen(k_set[i].name) != nl || strncmp(k_set[i].name, kv, nl) != 0) continue;
        for (k = 0; k < 3; k++) if (k_set[i].vals[k] && strcmp(k_set[i].vals[k], eq + 1) == 0) { *(int *)((char *)o + k_set[i].off) = (int)k; return 0; }
    }
    return -1;
}

static int parse_types(const char *list, unsigned *bits)
{
    char tok[24];
    const char *q = list;
    *bits = 0;
    while (*q) {
        size_t len = strcspn(q, ",");
        int k, ok = 0;
        if (len == 0 || len >= sizeof tok) return -1;
        memcpy(tok, q, len); tok[len] = '\0';
        for (k = 1; k <= (int)MK_PII_CUSTOM; k++) if (strcmp(tok, mk_pii_type_name((mk_pii_type)k)) == 0) { *bits |= 1u << k; ok = 1; }
        if (!ok) return -1;
        q += len;
        if (*q == ',') q++;
    }
    return *bits ? 0 : -1;
}

/* The quads of a scan item ("quads": [[8 numbers] ...]); 0, or -1 when there are none. */
static int item_quads(const mk_jv *arr, mk_quad **out, int *n)
{
    size_t i, k;
    mk_quad *q;
    *out = NULL; *n = 0;
    if (!arr || mk_jv_type(arr) != MK_JV_ARR || mk_jv_size(arr) == 0) return -1;
    q = (mk_quad *)malloc(mk_jv_size(arr) * sizeof *q);
    if (!q) return -1;
    for (i = 0; i < mk_jv_size(arr); i++) {
        const mk_jv *e = mk_jv_at(arr, i);
        float *f = &q[i].ulx;
        if (!e || mk_jv_type(e) != MK_JV_ARR || mk_jv_size(e) != 8) { free(q); return -1; }
        for (k = 0; k < 8; k++) f[k] = (float)mk_jv_num(mk_jv_at(e, k));
    }
    *out = q; *n = (int)mk_jv_size(arr);
    return 0;
}

/* What sanitise does not apply is "kept by choice" for the verifier (5.6), as in `redact`: a page hit (the page text is `redact`'s) and a non-page hit that the scan has unchecked.
 * Without it the saved file would fail V2 for the name that stays on the page. Returns 0, or -1 when out of memory. WP-2.3. */
static int add_kept_item(mk_verify_plan *vp, const mk_jv *it)
{
    const mk_jv *fl = mk_jv_get(it, "flags"), *nz = mk_jv_get(it, "normalized"), *wh = mk_jv_get(it, "where"), *pg = mk_jv_get(it, "page"), *lc = mk_jv_get(it, "location");
    const char *norm = nz && mk_jv_str(nz) ? mk_jv_str(nz) : "", *loc_s = lc && mk_jv_str(lc) ? mk_jv_str(lc) : "page";
    mk_quad *q = NULL;
    int nq = 0, rc = 0;
    size_t k;
    for (k = 0; fl && mk_jv_type(fl) == MK_JV_ARR && k < mk_jv_size(fl); k++) { const char *f = mk_jv_str(mk_jv_at(fl, k)); if (f && !strcmp(f, "masked_already")) return 0; }
    if (!vp || !norm[0]) return 0;
    if (!strcmp(loc_s, "page")) { if (pg && item_quads(mk_jv_get(it, "quads"), &q, &nq) == 0) rc = mk_vp_add_kept(vp, (int)mk_jv_num(pg) - 1, q, nq, "page", norm); }
    else rc = mk_vp_add_kept(vp, -1, NULL, 0, wh && mk_jv_str(wh) ? mk_jv_str(wh) : loc_s, norm);
    free(q);
    return rc;
}

/* The items of a scan document that --from-scan selects: the checked ones, or the confidences of --only. */
static int load_scan(mk_cli *cli, const char *path, unsigned only, mk_np_list *l, mk_verify_plan *vp)
{
    char *data = NULL, err[200];
    size_t len = 0, i;
    mk_jv *doc;
    const mk_jv *items;
    if (mk_os_read_file(path, &data, &len, err, sizeof err) != 0) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "cannot read '%s': %s", path, err);
    doc = mk_json_parse(data, len, err, sizeof err);
    free(data);
    if (!doc) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "'%s' is not valid JSON: %s", path, err);
    items = mk_jv_get(doc, "items");
    if (!items) { mk_jv_free(doc); return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "'%s' has no \"items\" (it is not a pii-scan document)", path); }
    for (i = 0; i < mk_jv_size(items); i++) {
        const mk_jv *it = mk_jv_at(items, i);
        int r;
        const mk_jv *lc = mk_jv_get(it, "location");
        int is_page = !lc || !mk_jv_str(lc) || strcmp(mk_jv_str(lc), "page") == 0;
        if ((is_page || !mk_scan_item_on(items, it, only, 1)) && add_kept_item(vp, it) < 0) { mk_jv_free(doc); return mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory"); }
        if (!mk_scan_item_on(items, it, only, 1)) continue;
        if ((r = mk_np_add_item(l, it)) < 0) { mk_jv_free(doc); return mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory"); }
    }
    mk_jv_free(doc);
    return 0;
}

/* The verifier failed (exit 4): nothing was written. The same document as `redact` (mk_cmd_redact.c redact_verify_failed). */
static int sanitize_verify_failed(mk_cli *cli, mk_session *s, const char *save_json)
{
    mk_json_out *j = &cli->out;
    char *vj = mk_json_extract(save_json, "verify");
    const char *err = mk_last_error(s), *msg = strstr(err, ": ");
    snprintf(cli->message, sizeof cli->message, "%s", msg ? msg + 2 : err);
    mk_json_reset(j);
    mk_cli_begin_doc(cli, 0, cli->command);
    mk_json_key(j, "error");
    mk_json_begin_object(j);
    mk_json_kstr(j, "code", "VERIFY_FAILED");
    mk_json_kstr(j, "message", cli->message);
    mk_json_kstr(j, "message_ko", "검증 실패: 지워야 할 내용이 남아 있어 저장하지 않았습니다. 원본은 그대로입니다.");
    mk_json_end_object(j);
    mk_json_kbool(j, "verified", 0);
    if (vj) { mk_json_key(j, "verification"); mk_json_raw(j, vj); }
    mk_json_end_object(j);
    free(vj);
    return MK_EXIT_VERIFY;
}

int mk_cmd_sanitize(mk_cli *cli, int argc, char **argv)
{
    const char *in = NULL, *out = NULL, *password = NULL, *profile_s = "share", *from_scan = NULL, *only_s = NULL, *pii_s = NULL, *sets[16];
    int i, nsets = 0, rc = 0, overwrite = 0, strict = 0, profile, warned = 0, no_prop = 0;
    unsigned only = 0, types = 0;
    mk_sanitize_opts o;
    mk_np_list np;
    mk_session *s = NULL;
    mk_json_out rep, san, *j = &cli->out;
    mk_save_opts so;
    mk_status ms;
    mk_verify_plan *vplan = NULL;
    int checks = 0;

    memset(&np, 0, sizeof np);
    mk_json_init(&rep); mk_json_init(&san);
    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        int takes = !strcmp(a, "-o") || !strcmp(a, "--profile") || !strcmp(a, "--set") || !strcmp(a, "--from-scan") || !strcmp(a, "--only") || !strcmp(a, "--pii") || !strcmp(a, "--password");
        if (a[0] != '-' || !a[1]) {
            if (in) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "unexpected argument '%s'. usage: %s", a, k_usage); goto done; }
            in = a;
        } else if (takes) {
            const char *v;
            if (i + 1 >= argc) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "option '%s' needs a value. usage: %s", a, k_usage); goto done; }
            v = argv[++i];
            if (!strcmp(a, "-o")) out = v;
            else if (!strcmp(a, "--profile")) profile_s = v;
            else if (!strcmp(a, "--set")) { if (nsets == 16) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "at most 16 --set options"); goto done; } sets[nsets++] = v; }
            else if (!strcmp(a, "--from-scan")) from_scan = v;
            else if (!strcmp(a, "--only")) only_s = v;
            else if (!strcmp(a, "--pii")) pii_s = v;
            else password = v;
        } else if (!strcmp(a, "--overwrite")) overwrite = 1;
        else if (!strcmp(a, "--no-name-propagate")) no_prop = 1;
        else if (!strcmp(a, "--strict")) strict = 1;
        else { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "unknown option '%s'. usage: %s", a, k_usage); goto done; }
    }
    if (!in || !out) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "usage: %s", k_usage); goto done; }
    profile = !strcmp(profile_s, "share") ? MK_SAN_SHARE : !strcmp(profile_s, "full") ? MK_SAN_FULL : !strcmp(profile_s, "hits") ? MK_SAN_HITS : !strcmp(profile_s, "none") ? MK_SAN_NONE : -1;
    if (profile < 0) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--profile takes share, full, hits or none"); goto done; }
    mk_sanitize_opts_init(&o, profile);
    for (i = 0; i < nsets; i++) if (set_item(&o, sets[i]) != 0) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--set '%s' is not ITEM=VALUE of the list in the usage: %s", sets[i], k_usage); goto done; }
    if (only_s) {
        char tok[16];
        const char *q = only_s;
        while (*q) {
            size_t len = strcspn(q, ",");
            if (len == 0 || len >= sizeof tok) len = 0;
            memcpy(tok, q, len); tok[len] = '\0';
            if (!strcmp(tok, "high")) only |= 1u << MK_CONF_HIGH; else if (!strcmp(tok, "medium")) only |= 1u << MK_CONF_MEDIUM; else if (!strcmp(tok, "low")) only |= 1u << MK_CONF_LOW;
            else { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--only takes high, medium and low, comma separated"); goto done; }
            q += len; if (*q == ',') q++;
        }
    }
    if (pii_s && parse_types(pii_s, &types) != 0) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--pii takes types such as rrn,phone,name"); goto done; }
    if (mk_open(in, password, &s) != MK_OK) { rc = mk_cli_open_failed(cli); goto done; }

    if (!(vplan = mk_verify_plan_new())) { rc = mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory"); goto done; }
    if (from_scan && (rc = load_scan(cli, from_scan, only, &np, vplan)) != 0) goto done;
    if (pii_s || (o.bookmarks == MK_SAN_BM_HITS && !from_scan)) {                       /* a live scan; its non-page hits, as the scan checked them */
        mk_pii_opts po;
        mk_pii_run run;
        mk_hit *hits = NULL;
        mk_pii_info *info = NULL;
        mk_np_target *t = NULL;
        int nh = 0, nt = 0, k;
        mk_pii_opts_init(&po);
        if (types) po.types = types;
        memset(&run, 0, sizeof run);
        run.no_name_propagate = no_prop;
        ms = mk_pii_scan_ex(s, &po, &run, &hits, &info, &nh, NULL, NULL);
        mk_pii_run_free(&run);
        if (ms != MK_OK) { rc = mk_cli_session_failed(cli, s, ms); goto done; }
        if (mk_np_targets_collect(hits, info, nh, &t, &nt) != MK_OK) { mk_pii_free(hits, nh); free(info); rc = mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory"); goto done; }
        for (k = 0; k < nt; k++) if (mk_np_list_add(&np, t[k].location, t[k].page, t[k].object, t[k].where, t[k].text, t[k].normalized) < 0) { rc = mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory"); break; }
        for (k = 0; k < nh && !rc; k++) {                                                    /* what sanitise leaves: the page hits and the unchecked non-page hits (kept by choice, 5.6) */
            if ((hits[k].flags & MK_HIT_MASKED_ALREADY) || !hits[k].normalized || !hits[k].normalized[0]) continue;
            if (hits[k].location == MK_LOC_PAGE) { if (hits[k].page >= 0 && hits[k].n_quads > 0 && mk_vp_add_kept(vplan, hits[k].page, hits[k].quads, hits[k].n_quads, "page", hits[k].normalized) < 0) rc = -1; }
            else if (!hits[k].checked && mk_vp_add_kept(vplan, -1, NULL, 0, info[k].where, hits[k].normalized) < 0) rc = -1;
        }
        if (rc == -1) rc = mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory");
        free(t); mk_pii_free(hits, nh); free(info);
        if (rc) goto done;
    }
    o.targets = np.t; o.n_targets = np.n; o.plan = vplan;                                   /* one plan: the sweep (WP-2.2) leaves the kept entries outside the pages, the verifier (WP-2.3) proves the rest; merged by the lead */

    if ((ms = mk_sanitize(s, &o, &san)) != MK_OK) { rc = mk_cli_session_failed(cli, s, ms); goto done; }
    if (mk_vp_from_sanitize(vplan, &o) != 0) { rc = mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory"); goto done; }
    mk_verify_plan_options(vplan, mk_page_count(s), o.cleanup != 0);
    mk_save_opts_init(&so);
    so.allow_overwrite = overwrite;
    checks = vplan->n_expect > 0 || vplan->san_set || vplan->cleanup;               /* a run that applies nothing (no target, no item, no clean-up) has nothing to prove: an empty plan is refused by the verifier */
    so.verify = checks ? vplan : NULL;
    ms = mk_save(s, out, &so, &rep, NULL);
    if (ms == MK_E_VERIFY_FAILED && strncmp(mk_last_error(s), "VERIFY_FAILED", 13) == 0) { rc = sanitize_verify_failed(cli, s, mk_json_cstr(&rep)); goto done; }
    if (ms != MK_OK) { rc = mk_cli_session_failed(cli, s, ms); goto done; }
    mk_cli_begin_ok(cli, "sanitize");
    mk_json_kstr(j, "file", in);
    mk_json_kstr(j, "output", out);
    mk_json_kstr(j, "profile", profile_s);
    mk_json_kint(j, "targets", np.n);
    mk_json_kbool(j, "verified", checks);
    mk_json_key(j, "sanitize");
    mk_json_raw(j, mk_json_cstr(&san));
    mk_json_key(j, "warnings");
    mk_json_begin_array(j);
    {
        mk_jv *v = mk_json_parse(mk_json_cstr(&san), strlen(mk_json_cstr(&san)), NULL, 0);
        const mk_jv *nf = v ? mk_jv_get(mk_jv_get(v, "targets"), "not_found") : NULL;
        if (nf && mk_jv_num(nf) > 0) { mk_json_begin_object(j); mk_json_kstr(j, "code", "NONPAGE_TARGET_NOT_FOUND"); mk_json_kint(j, "count", (long long)mk_jv_num(nf)); mk_json_end_object(j); warned = 1; }
        mk_jv_free(v);
    }
    if (s->repaired) { mk_json_begin_object(j); mk_json_kstr(j, "code", "DAMAGED_RECOVERED"); mk_json_end_object(j); warned = 1; }
    mk_json_end_array(j);
    mk_json_kbool(j, "can_undo_after_save", mk_can_undo(s) != 0);
    mk_json_key(j, "save");
    mk_json_raw(j, mk_json_cstr(&rep));
    mk_json_end_object(j);
    rc = strict && warned ? MK_EXIT_WARN : MK_EXIT_OK;
done:
    mk_np_list_free(&np);
    mk_verify_plan_free(vplan);
    mk_json_free(&rep); mk_json_free(&san);
    if (s) mk_close(s);
    return rc;
}
