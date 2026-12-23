/* mk_cmd_redact.c: CLI `redact` (design 4.7, 5.4, WP-1.6).
 *
 *   redact <in> -o <out> [--overwrite] [--password P] [--strict]
 *          marks (any mix):  --text STR ...            every occurrence of STR (find across lines and widths), exact glyph quads
 *                            --rect PAGE:x0,y0,x1,y1 ...  a rectangle in page points (page 1-based, origin top left), snapped to whole glyphs
 *                            --auto [--types rrn,phone] [--rrn-mask back6|back7|full] [--phone-representative] [--accept high,medium,low]
 *                                                      without --accept the low ones stay in the file and are counted in the warning LOW_CONFIDENCE_LEFT (1.0.1)
 *                            --pii TYPES               = --auto --types TYPES
 *                            --from-scan FILE [--only high,medium,low]   the document `pii-scan` printed from this very file (SCAN_OTHER_FILE otherwise, 1.0.1); default: the items it checked
 *                            --plan FILE               {"marks":[{"page":N,"quads":[[8 numbers]..] | "rect":[x0,y0,x1,y1],"vector":"touched","rasterise":true,
 *                                                      "expect_gone":"..."}]}; a pii-scan document is accepted too
 *                            --rasterise R [--raster-dpi N]   whole pages replaced by a picture with the marks black (5.4.6)
 *          --lines covered|touched   line art: only what lies wholly inside a mark (default), or every line a mark touches
 *          --sanitize none|share|full|hits   the sanitise step of 5.5 in the same operation, after the marks (WP-1.7). Checked non-page hits (--auto, --pii,
 *                            --from-scan) are applied by it; with none they are only reported (warning NONPAGE_NOT_APPLIED). hits: those hits and nothing else.
 *                            The report is the top-level key "sanitize". With no page marks and a profile, only the sanitise step runs.
 *
 * The result goes to a NEW file through mk_save; the input is never written (a repaired source is never overwritten, decision 0005; an output
 * that is the input needs --overwrite). Exit codes as 4.7: 1 usage, 2 the input cannot be opened, 3 failed (nothing written), 4 validation of
 * the saved copy failed, 5 warnings with --strict. The verifier (WP-1.8) is not built: this command does not claim "verified".
 * Hidden test switch: --test-undo applies, undoes, and saves what is left (T-RED-16). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_redact.h"
#include "mk_pii.h"
#include "mk_verify.h"
#include "mk_ocr.h"

static const char *k_usage = "redact <in> -o <out> [--text STR]... [--rect PAGE:x0,y0,x1,y1]... [--auto|--pii TYPES] [--from-scan F [--only high,medium,low]] [--plan F] "
                             "[--rasterise R [--raster-dpi N]] [--types ..] [--rrn-mask back6|back7|full] [--phone-representative] [--accept high,medium,low] "
                             "[--lines covered|touched] [--sanitize none|share|full|hits] [--no-name-propagate] [--ocr [--ocr-lang L] [--ocr-dpi N]] [--overwrite] [--password P] [--strict]";

#define MAX_TEXT_HITS 20000

typedef struct { mk_mark *m; mk_quad **own; char **exp; int *src; int n, cap; int by[8]; struct mk_verify_plan *pl; mk_sweep_list conf, typed, nomatch; } mlist;   /* WP-2.2: conf = typed strings for the sweep, typed = names typed to pii-scan, nomatch = typed strings that no page held */   /* pl: the verify plan under construction (WP-1.8) */   /* by: text, rect, scan, auto, plan, rasterise, skipped */
enum { SRC_TEXT, SRC_RECT, SRC_SCAN, SRC_AUTO, SRC_PLAN, SRC_RASTER, SRC_SKIP, SRC_AGAIN };

static int ml_add(mlist *l, int page, mk_quad *q, int nq, int hit, int vec, int raster, const char *expect, int src, const char *kind)
{
    if (l->n == l->cap) {
        int nc = l->cap ? l->cap * 2 : 32;
        mk_mark *nm = (mk_mark *)realloc(l->m, (size_t)nc * sizeof *nm);
        mk_quad **no;
        char **ne;
        int *ns;
        if (!nm) return -1;
        l->m = nm;
        no = (mk_quad **)realloc(l->own, (size_t)nc * sizeof *no); if (!no) return -1; l->own = no;
        ne = (char **)realloc(l->exp, (size_t)nc * sizeof *ne); if (!ne) return -1; l->exp = ne;
        ns = (int *)realloc(l->src, (size_t)nc * sizeof *ns); if (!ns) return -1; l->src = ns;
        l->cap = nc;
    }
    memset(&l->m[l->n], 0, sizeof l->m[0]);
    l->m[l->n].page = page; l->m[l->n].n_quads = nq; l->m[l->n].quads = q; l->m[l->n].source_hit = hit;
    l->m[l->n].vector_mode = vec; l->m[l->n].rasterise = raster;
    l->own[l->n] = q;
    l->exp[l->n] = NULL;
    l->src[l->n] = src;
    if (expect && expect[0]) { l->exp[l->n] = (char *)malloc(strlen(expect) + 1); if (l->exp[l->n]) strcpy(l->exp[l->n], expect); l->m[l->n].expect_gone = l->exp[l->n]; }
    l->by[src]++;
    if (l->pl && kind && kind[0]) mk_vp_count(l->pl, kind, 1);
    l->n++;
    return 0;
}

static void ml_free(mlist *l)
{
    int i;
    for (i = 0; i < l->n; i++) { free(l->own[i]); free(l->exp[i]); }
    free(l->m); free(l->own); free(l->exp); free(l->src);
    mk_sweep_list_free(&l->conf); mk_sweep_list_free(&l->typed); mk_sweep_list_free(&l->nomatch);
}

int mk_cli_open_failed(mk_cli *cli)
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

int mk_cli_session_failed(mk_cli *cli, mk_session *s, mk_status st)
{
    const char *err = mk_last_error(s), *msg = strstr(err, ": ");
    char code[48];
    size_t n = msg ? (size_t)(msg - err) : 0;
    int ec = st == MK_E_VERIFY_FAILED ? MK_EXIT_VERIFY : (strncmp(err, "USAGE", 5) == 0 || strncmp(err, "PAGE_RANGE", 10) == 0) ? MK_EXIT_USAGE : MK_EXIT_FAILED;
    if (strncmp(err, "FONT_LOADER_UNAVAILABLE", 23) == 0) return mk_cli_fail_font_loader(cli, s);
    if (!msg || n == 0 || n >= sizeof code) return mk_cli_fail(cli, ec, "INTERNAL", "%s", err);
    memcpy(code, err, n);
    code[n] = '\0';
    if (mk_error_text_ko(code)) snprintf(cli->message_ko, sizeof cli->message_ko, "%s", mk_error_text_ko(code));
    return mk_cli_fail(cli, ec, code, "%s", msg + 2);
}

/* "1-3,7" (1-based) into 0-based pages. The count, or -1. */
static int parse_pages(const char *spec, int npages, int **out)
{
    int *v = NULL, n = 0, cap = 0;
    const char *p = spec;
    while (*p) {
        char *end;
        long a = strtol(p, &end, 10), b;
        if (end == p || a < 1 || a > npages) { free(v); return -1; }
        b = a;
        if (*end == '-') { p = end + 1; b = strtol(p, &end, 10); if (end == p || b < a || b > npages) { free(v); return -1; } }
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

static int parse_conf(const char *list, unsigned *mask)
{
    char tok[16];
    const char *q = list;
    *mask = 0;
    while (*q) {
        size_t len = strcspn(q, ",");
        if (len == 0 || len >= sizeof tok) return -1;
        memcpy(tok, q, len); tok[len] = '\0';
        if (strcmp(tok, "high") == 0) *mask |= 1u << MK_CONF_HIGH;
        else if (strcmp(tok, "medium") == 0) *mask |= 1u << MK_CONF_MEDIUM;
        else if (strcmp(tok, "low") == 0) *mask |= 1u << MK_CONF_LOW;
        else return -1;
        q += len;
        if (*q == ',') q++;
    }
    return *mask ? 0 : -1;
}

static int type_bit(const char *name, unsigned *bits)
{
    static const char *const n[] = { NULL, "name", "rrn", "phone", "email", "account", "card", "passport", "licence", "brn", "corpno", "address", "custom" };
    int k;
    for (k = 1; k <= (int)MK_PII_CUSTOM; k++) if (strcmp(name, n[k]) == 0) { *bits |= 1u << (k == (int)MK_PII_CORPNO ? (int)MK_PII_RRN : k); return 1; }
    return 0;
}

static int parse_types(const char *list, unsigned *bits)
{
    char tok[24];
    const char *q = list;
    *bits = 0;
    while (*q) {
        size_t len = strcspn(q, ",");
        if (len == 0 || len >= sizeof tok) return -1;
        memcpy(tok, q, len); tok[len] = '\0';
        if (!type_bit(tok, bits)) return -1;
        q += len;
        if (*q == ',') q++;
    }
    return *bits ? 0 : -1;
}

/* What the verifier should look for: the digits that the mask removes (back6: the last six of 13, back7: the last seven), else the whole value. */
static void expect_of(const mk_hit *h, int rrn_mask, char *out, size_t cap)
{
    const char *v = h->normalized ? h->normalized : "";
    size_t n = strlen(v), take = n;
    if (h->type == MK_PII_RRN && h->subtype != MK_RRN_SUB_MASKED) take = rrn_mask == MK_RRN_BACK6 ? 6 : rrn_mask == MK_RRN_BACK7 ? 7 : n;
    if (take > n) take = n;
    snprintf(out, cap, "%s", v + (n - take));
}

static int read_quads(const mk_jv *arr, mk_quad **out, int *n)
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

static int jv_flag(const mk_jv *flags, const char *name)
{
    size_t i;
    if (!flags || mk_jv_type(flags) != MK_JV_ARR) return 0;
    for (i = 0; i < mk_jv_size(flags); i++) { const char *s = mk_jv_str(mk_jv_at(flags, i)); if (s && strcmp(s, name) == 0) return 1; }
    return 0;
}

static const char *type_name(int t)
{
    static const char *const n[] = { "", "name", "rrn", "phone", "email", "account", "card", "passport", "licence", "brn", "corpno", "address", "custom" };
    return t >= 1 && t <= (int)MK_PII_CUSTOM ? n[t] : "custom";
}

/* A pii-scan document (items) or a plan ({"marks":[...]}). only: confidence mask, 0 = the items the scan checked. Pages are 1-based in the file. */
/* 1.0.1: the items of a scan are places on a page. Used on another file, or on the same one after a change, they would remove whatever stands there now. 0: the scan is this file's, or does not
 * say whose it is (*unbound: a scan of 1.0.0, which the caller warns about; NULL for a plan, which may name its file or not). */
static int scan_is_of(mk_cli *cli, const mk_jv *doc, const char *path, const char *in, int *unbound)
{
    const mk_jv *v = mk_jv_get(doc, "file_sha256");
    const char *want = v ? mk_jv_str(v) : NULL;
    char have[65];
    if (!want || !want[0]) { if (unbound) *unbound = 1; return 0; }
    if (mk_sha256_file(in, have) != 0) return mk_cli_fail(cli, MK_EXIT_FAILED, "CANNOT_READ", "'%s' could not be read again to compare it with '%s'", in, path);
    if (strcmp(want, have) == 0) return 0;
    return mk_cli_fail(cli, MK_EXIT_FAILED, "SCAN_OTHER_FILE", "'%s' was made from another file, or from this one before it changed: its marks would fall on the wrong text. Nothing was written. Run pii-scan on this file and use that result.", path);
}

static int load_json(mk_cli *cli, const char *path, const char *in, int *unbound, unsigned only, int vec, int npages, mlist *l, int src, int *skipped_nonpage, mk_np_list *np)
{
    char *data = NULL, err[200];
    size_t len = 0;
    mk_jv *doc;
    const mk_jv *items, *marks;
    size_t i;
    if (mk_os_read_file(path, &data, &len, err, sizeof err) != 0) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "cannot read '%s': %s", path, err);
    doc = mk_json_parse(data, len, err, sizeof err);
    free(data);
    if (!doc) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "'%s' is not valid JSON: %s", path, err);
    items = mk_jv_get(doc, "items");
    marks = mk_jv_get(doc, "marks");
    if (!items && !marks) { mk_jv_free(doc); return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "'%s' has neither \"items\" (a pii-scan document) nor \"marks\" (a plan)", path); }
    { int rc = scan_is_of(cli, doc, path, in, unbound); if (rc != 0) { mk_jv_free(doc); return rc; } }
    {                                                                                   /* WP-2.2: the names that the person typed to pii-scan are confirmed even where the scan found nothing */
        const mk_jv *opt = mk_jv_get(doc, "options"), *tn = opt ? mk_jv_get(opt, "typed_names") : NULL;
        for (i = 0; tn && i < mk_jv_size(tn); i++) {
            const char *nm = mk_jv_str(mk_jv_at(tn, i));
            size_t k;
            int hit = 0;
            if (!nm || !nm[0]) continue;
            if (l->pl) { mk_vp_add_expect(l->pl, nm, "name"); mk_vp_mark_global(l->pl, nm); }
            for (k = 0; items && k < mk_jv_size(items) && !hit; k++) {
                const mk_jv *nz = mk_jv_get(mk_jv_at(items, k), "normalized"), *tx = mk_jv_get(mk_jv_at(items, k), "text");
                hit = (nz && mk_jv_str(nz) && strstr(mk_jv_str(nz), nm)) || (tx && mk_jv_str(tx) && strstr(mk_jv_str(tx), nm));
            }
            if (mk_sweep_list_add(&l->conf, nm) != 0 || (!hit && mk_sweep_list_add(&l->nomatch, nm) != 0)) { mk_jv_free(doc); return mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory"); }
        }
    }
    if (items && l->pl) mk_vp_second_from_scan(l->pl, doc);                                /* 1.0.1: V11 */
    for (i = 0; items && i < mk_jv_size(items); i++) {
        const mk_jv *it = mk_jv_at(items, i), *pg = mk_jv_get(it, "page"), *loc = mk_jv_get(it, "location");
        const mk_jv *mask = mk_jv_get(it, "mask"), *quads = mk_jv_get(it, "quads");
        const char *loc_s = loc ? mk_jv_str(loc) : "page";
        char expect[40];
        mk_quad *q;
        int nq, page;
        if (!mk_scan_item_on(items, it, only, 0)) {               /* off: not checked or below the confidence mask, or a propagated name whose source is off (decision 0008);
                                                                     * the verifier counts it as "kept by choice" (5.6). Merge of WP-1.8 and decision 0008 (lead). */
            const mk_jv *fl = mk_jv_get(it, "flags"), *nz = mk_jv_get(it, "normalized"), *wh = mk_jv_get(it, "where");
            const char *norm = nz && mk_jv_str(nz) ? mk_jv_str(nz) : "";
            mk_quad *kq = NULL;
            int nkq = 0;
            if (!jv_flag(fl, "masked_already") && l->pl && norm[0]) {
                if (loc_s && strcmp(loc_s, "page") == 0 && pg && read_quads(quads, &kq, &nkq) == 0) mk_vp_add_kept(l->pl, (int)mk_jv_num(pg) - 1, kq, nkq, "page", norm);
                else if (!loc_s || strcmp(loc_s, "page") != 0) mk_vp_add_kept(l->pl, -1, NULL, 0, wh && mk_jv_str(wh) ? mk_jv_str(wh) : loc_s, norm);
            }
            free(kq);
            continue;
        }
        if (!loc_s || strcmp(loc_s, "page") != 0) {
            if (mk_np_add_item(np, it) < 0) { mk_jv_free(doc); return mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory"); }
            (*skipped_nonpage)++; l->by[SRC_SKIP]++; continue;
        }
        page = pg ? (int)mk_jv_num(pg) : 0;
        if (page < 1 || page > npages) { mk_jv_free(doc); return mk_cli_fail(cli, MK_EXIT_USAGE, "PAGE_RANGE", "item %d of '%s' is on page %d; the document has %d pages", (int)i + 1, path, page, npages); }
        if (read_quads(mask && mk_jv_size(mask) ? mask : quads, &q, &nq) != 0) { mk_jv_free(doc); return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "item %d of '%s' has no usable quads", (int)i + 1, path); }
        snprintf(expect, sizeof expect, "%s", mk_jv_get(it, "normalized") && mk_jv_str(mk_jv_get(it, "normalized")) ? mk_jv_str(mk_jv_get(it, "normalized")) : "");
        if (ml_add(l, page - 1, q, nq, mk_jv_get(it, "id") ? (int)mk_jv_num(mk_jv_get(it, "id")) : 0, vec, 0, expect, src, mk_jv_get(it, "type") && mk_jv_str(mk_jv_get(it, "type")) ? mk_jv_str(mk_jv_get(it, "type")) : "custom") != 0) { free(q); mk_jv_free(doc); return mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory"); }
    }
    for (i = 0; marks && i < mk_jv_size(marks); i++) {
        const mk_jv *m = mk_jv_at(marks, i), *pg = mk_jv_get(m, "page"), *rc = mk_jv_get(m, "rect"), *vv = mk_jv_get(m, "vector"), *ra = mk_jv_get(m, "rasterise"), *ex = mk_jv_get(m, "expect_gone");
        mk_quad *q = NULL;
        int nq = 0, page = pg ? (int)mk_jv_num(pg) : 0, hit = -1, mvec = vv && mk_jv_str(vv) && strcmp(mk_jv_str(vv), "touched") == 0 ? MK_VEC_TOUCHED : vec;
        int raster = ra && mk_jv_type(ra) == MK_JV_BOOL && mk_jv_bool(ra);
        if (page < 1 || page > npages) { mk_jv_free(doc); return mk_cli_fail(cli, MK_EXIT_USAGE, "PAGE_RANGE", "mark %d of '%s' is on page %d; the document has %d pages", (int)i + 1, path, page, npages); }
        if (rc && mk_jv_type(rc) == MK_JV_ARR && mk_jv_size(rc) == 4) {
            float a = (float)mk_jv_num(mk_jv_at(rc, 0)), b = (float)mk_jv_num(mk_jv_at(rc, 1)), c = (float)mk_jv_num(mk_jv_at(rc, 2)), d = (float)mk_jv_num(mk_jv_at(rc, 3));
            q = (mk_quad *)malloc(sizeof *q);
            if (!q) { mk_jv_free(doc); return mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory"); }
            q->ulx = a; q->uly = b; q->urx = c; q->ury = b; q->llx = a; q->lly = d; q->lrx = c; q->lry = d;
            nq = 1;
        } else if (!mk_jv_get(m, "quads")) {
            if (!raster) { mk_jv_free(doc); return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "mark %d of '%s' has neither quads nor rect", (int)i + 1, path); }
        } else {
            if (read_quads(mk_jv_get(m, "quads"), &q, &nq) != 0) { mk_jv_free(doc); return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "mark %d of '%s' has unusable quads", (int)i + 1, path); }
            hit = 0;                                              /* exact quads: not snapped */
        }
        if (ml_add(l, page - 1, q, nq, hit, mvec, raster, ex ? mk_jv_str(ex) : NULL, src, raster ? "page" : "area") != 0) { free(q); mk_jv_free(doc); return mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory"); }
    }
    mk_jv_free(doc);
    return 0;
}

static int write_scan_warnings(mk_json_out *j, const char *key, mk_json_out *w, const char *extra_code, int extra_n)
{
    const char *s = mk_json_cstr(w);
    mk_json_key(j, key);
    mk_json_begin_array(j);
    if (strlen(s) > 2) {
        mk_jv *v = mk_json_parse(s, strlen(s), NULL, 0);
        size_t i;
        for (i = 0; v && i < mk_jv_size(v); i++) {
            const mk_jv *e = mk_jv_at(v, i), *c = mk_jv_get(e, "code"), *m = mk_jv_get(e, "message");
            mk_json_begin_object(j);
            mk_json_kstr(j, "code", c && mk_jv_str(c) ? mk_jv_str(c) : "?");
            if (m && mk_jv_str(m)) mk_json_kstr(j, "message", mk_jv_str(m));
            mk_json_end_object(j);
        }
        mk_jv_free(v);
    }
    if (extra_n > 0) { mk_json_begin_object(j); mk_json_kstr(j, "code", extra_code); mk_json_kint(j, "count", extra_n); mk_json_end_object(j); }
    mk_json_end_array(j);
    return 0;
}

/* The verifier failed (exit 4): nothing was written. The error document carries the whole verification (what remains, where, with the fix) and, with --report, the record is written anyway. */
static int redact_verify_failed(mk_cli *cli, mk_session *s, const char *save_json, const char *report_f, const char *in)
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
    if (report_f && vj) mk_report_write(report_f, vj, in, NULL, NULL);
    free(vj);
    return MK_EXIT_VERIFY;
}

/* 1.1: a number that the first reading of a picture got wrong was not found and not marked; V10 reads the redacted picture again and may get it right. When V10 is all that failed, the marks it asks
 * for are added to l from the same reading: every string that must be gone is looked for on the pages it named, by its own rule, and what the person kept is left alone. Returns how many were
 * added (every named page got one), 0 when something else failed or a page gives nothing to mark, -1 when out of memory. */
static int marks_from_v10(mk_session *s, const char *save_json, const struct mk_verify_plan *pl, mlist *l, int vec)
{
    char *vj = mk_json_extract(save_json, "verify");
    mk_jv *v = vj ? mk_json_parse(vj, strlen(vj), NULL, 0) : NULL;
    const mk_jv *f = v ? mk_jv_get(v, "findings") : NULL;
    int n = f ? (int)mk_jv_size(f) : 0, np = 0, i, k, h, rc = 0, added = 0, *pg = (int *)malloc((size_t)(n > 0 ? n : 1) * sizeof *pg);
    if (!pg || (vj && !v)) rc = -1;
    for (i = 0; i < n && !rc; i++) {
        const mk_jv *e = mk_jv_at(f, (size_t)i), *p = mk_jv_get(e, "page");
        const char *sev = mk_jv_str(mk_jv_get(e, "severity")), *ck = mk_jv_str(mk_jv_get(e, "check"));
        if (!sev || strcmp(sev, "fail") != 0) continue;
        if (!ck || strcmp(ck, "V10") != 0 || !p || mk_jv_num(p) < 1) { np = 0; break; }
        for (k = 0; k < np && pg[k] != (int)mk_jv_num(p) - 1; k++) { }
        if (k == np) pg[np++] = (int)mk_jv_num(p) - 1;
    }
    mk_jv_free(v);
    free(vj);
    if (!rc && np > 0 && mk_ocr_read_pages(s, pg, np, NULL, NULL, NULL) != 0) rc = -1;
    for (i = 0; i < np && !rc; i++) {
        int here = 0;
        for (k = 0; k < pl->n_expect && !rc; k++) {
            mk_hit *hits = NULL;
            int nh = 0;
            if (mk_text_find_page(s, pg[i], pl->expect[k], MK_FIND_NO_ALT | MK_FIND_LOOSE, &hits, &nh) != MK_OK) rc = -1;
            for (h = 0; h < nh && !rc; h++) {
                const mk_quad *q = hits[h].quads;
                mk_quad *own;
                if (hits[h].n_quads < 1) continue;
                if (!pl->eglobal[k] && mk_vp_in_kept(pl, pg[i], (q->ulx + q->urx + q->llx + q->lrx) / 4, (q->uly + q->ury + q->lly + q->lry) / 4)) continue;
                own = (mk_quad *)malloc((size_t)hits[h].n_quads * sizeof *own);
                if (own) memcpy(own, q, (size_t)hits[h].n_quads * sizeof *own);
                if (!own || ml_add(l, pg[i], own, hits[h].n_quads, -1, vec, 0, pl->expect[k], SRC_AGAIN, pl->etype[k]) != 0) { free(own); rc = -1; break; }
                here++; added++;
            }
            mk_text_hits_free(hits, nh);
            free(hits);
        }
        if (!here) { added = 0; break; }
    }
    free(pg);
    return rc ? -1 : added;
}

int mk_cmd_redact(mk_cli *cli, int argc, char **argv)
{
    const char *in = NULL, *out = NULL, *password = NULL, *from_scan = NULL, *plan = NULL, *only_s = NULL, *accept_s = "high,medium", *rr_s = NULL, *raster_s = NULL;
    const char *lines_s = "covered", *sanitize_s = "share", *types_s = NULL, *report_f = NULL;
    const char **texts = NULL, **rects = NULL;
    int nt = 0, nrc = 0, i, rc = 0, auto_ = 0, no_prop = 0, overwrite = 0, strict = 0, phone_rep = 0, test_undo = 0, raster_dpi = 0, npages, vec, no_verify = 0, crash_at = 0, unbound = 0, accept_chosen = 0, left = 0;
    struct mk_verify_plan *vplan = NULL;
    char *vjson = NULL;
    unsigned only = 0, accept = 0, types = 0;
    mlist ml;
    mk_session *s = NULL;
    mk_json_out *j = &cli->out, rep, red, red2, reds, scanw, sanrep, ocrj, ocrw;      /* reds: what each repeated redaction reported, joined by commas */
    int use_ocr = 0, ocr_dpi = 0, n_ocr = 0;
    const char *ocr_lang = NULL;
    mk_redact_opts ro;
    mk_sanitize_opts san;
    mk_np_list np;
    int profile = MK_SAN_NONE, np_unapplied = 0;
    mk_status ms;
    int again = 0, skipped_nonpage = 0, can_undo_apply = -1, undone = 0, warned = 0, rrn_mask = MK_RRN_BACK6;
    double t0, t1;

    memset(&ml, 0, sizeof ml);
    memset(&np, 0, sizeof np);
    mk_json_init(&rep); mk_json_init(&red); mk_json_init(&red2); mk_json_init(&reds); mk_json_init(&scanw); mk_json_init(&sanrep); mk_json_init(&ocrj); mk_json_init(&ocrw);
    texts = (const char **)calloc((size_t)argc + 1, sizeof *texts);
    rects = (const char **)calloc((size_t)argc + 1, sizeof *rects);
    if (!texts || !rects) { rc = mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory"); goto done; }
    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        int takes = strcmp(a, "-o") == 0 || strcmp(a, "--text") == 0 || strcmp(a, "--rect") == 0 || strcmp(a, "--from-scan") == 0 || strcmp(a, "--plan") == 0 ||
                    strcmp(a, "--only") == 0 || strcmp(a, "--types") == 0 || strcmp(a, "--pii") == 0 || strcmp(a, "--rrn-mask") == 0 || strcmp(a, "--accept") == 0 ||
                    strcmp(a, "--rasterise") == 0 || strcmp(a, "--raster-dpi") == 0 || strcmp(a, "--lines") == 0 || strcmp(a, "--sanitize") == 0 || strcmp(a, "--password") == 0 || strcmp(a, "--report") == 0 ||
                    strcmp(a, "--ocr-lang") == 0 || strcmp(a, "--ocr-dpi") == 0 || strcmp(a, "--test-crash-at") == 0;
        if (a[0] != '-' || !a[1]) {
            if (in) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "unexpected argument '%s'. usage: %s", a, k_usage); goto done; }
            in = a;
        } else if (takes) {
            const char *v;
            if (i + 1 >= argc) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "option '%s' needs a value. usage: %s", a, k_usage); goto done; }
            v = argv[++i];
            if (strcmp(a, "-o") == 0) out = v;
            else if (strcmp(a, "--text") == 0) { if (!v[0]) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--text is empty"); goto done; } texts[nt++] = v; }
            else if (strcmp(a, "--rect") == 0) rects[nrc++] = v;
            else if (strcmp(a, "--from-scan") == 0) from_scan = v;
            else if (strcmp(a, "--plan") == 0) plan = v;
            else if (strcmp(a, "--only") == 0) only_s = v;
            else if (strcmp(a, "--types") == 0) types_s = v;
            else if (strcmp(a, "--pii") == 0) { types_s = v; auto_ = 1; }
            else if (strcmp(a, "--rrn-mask") == 0) rr_s = v;
            else if (strcmp(a, "--accept") == 0) { accept_s = v; accept_chosen = 1; }
            else if (strcmp(a, "--rasterise") == 0) raster_s = v;
            else if (strcmp(a, "--raster-dpi") == 0) { char *end; long d = strtol(v, &end, 10); if (*end || d < 72 || d > 600) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--raster-dpi takes 72 to 600"); goto done; } raster_dpi = (int)d; }
            else if (strcmp(a, "--lines") == 0) lines_s = v;
            else if (strcmp(a, "--sanitize") == 0) sanitize_s = v;
            else if (strcmp(a, "--report") == 0) report_f = v;
            else if (strcmp(a, "--ocr-lang") == 0) ocr_lang = v;
            else if (strcmp(a, "--ocr-dpi") == 0) ocr_dpi = atoi(v);
            else if (strcmp(a, "--test-crash-at") == 0) {          /* hidden test switch (WP-2.4): the process kills itself when the save reaches this step of design 4.6; the shell never sets it */
                crash_at = mk_test_crash_point_by_name(v);
                if (crash_at < 0) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--test-crash-at takes create, flush, flushed, validate, verify, backup, replace, replaced, cleanup or fail-cleanup"); goto done; }
            }
            else password = v;
        } else if (strcmp(a, "--auto") == 0) auto_ = 1;
        else if (strcmp(a, "--ocr") == 0) use_ocr = 1;
        else if (strcmp(a, "--phone-representative") == 0) phone_rep = 1;
        else if (strcmp(a, "--overwrite") == 0) overwrite = 1;
        else if (strcmp(a, "--no-name-propagate") == 0) no_prop = 1;
        else if (strcmp(a, "--strict") == 0) strict = 1;
        else if (strcmp(a, "--test-undo") == 0) test_undo = 1;
        else if (strcmp(a, "--test-no-verify") == 0) no_verify = 1;        /* hidden test switch: save without the verifier, so that the tests of the engine can look at what it left; the shell never sets it */
        else { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "unknown option '%s'. usage: %s", a, k_usage); goto done; }
    }
    if (!in || !out) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "usage: %s", k_usage); goto done; }
    if (strcmp(lines_s, "covered") == 0) vec = MK_VEC_COVERED;
    else if (strcmp(lines_s, "touched") == 0) vec = MK_VEC_TOUCHED;
    else { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--lines takes covered or touched"); goto done; }
    profile = !strcmp(sanitize_s, "none") ? MK_SAN_NONE : !strcmp(sanitize_s, "share") ? MK_SAN_SHARE : !strcmp(sanitize_s, "full") ? MK_SAN_FULL : !strcmp(sanitize_s, "hits") ? MK_SAN_HITS : -1;
    if (profile < 0) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--sanitize takes none, share, full or hits"); goto done; }
    if (rr_s) {
        if (strcmp(rr_s, "back6") == 0) rrn_mask = MK_RRN_BACK6; else if (strcmp(rr_s, "back7") == 0) rrn_mask = MK_RRN_BACK7;
        else if (strcmp(rr_s, "full") == 0) rrn_mask = MK_RRN_FULL; else { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--rrn-mask takes back6, back7 or full"); goto done; }
    }
    if (parse_conf(accept_s, &accept) != 0 || (only_s && parse_conf(only_s, &only) != 0)) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--accept and --only take high, medium and low, comma separated"); goto done; }
    if (types_s && parse_types(types_s, &types) != 0) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--types takes names such as rrn,phone"); goto done; }
    if (!nt && !nrc && !auto_ && !from_scan && !plan && !raster_s) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "no marks: give --text, --rect, --auto, --pii, --from-scan, --plan or --rasterise. usage: %s", k_usage); goto done; }

    if (mk_open(in, password, &s) != MK_OK) { rc = mk_cli_open_failed(cli); goto done; }
    npages = mk_page_count(s);
    vplan = mk_verify_plan_new();                                  /* what the saved file must satisfy (5.6): the engine adds the marks, this command the choices */
    if (!vplan) { rc = mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory"); goto done; }
    ml.pl = vplan;
    if (use_ocr) {                                                  /* WP-2.5: the scanned pages are recognised before anything is searched; the verifier then reads the marked pictures too (V10) */
        mk_ocr_opts oo;
        memset(&oo, 0, sizeof oo);
        oo.lang = ocr_lang; oo.dpi = ocr_dpi;
        mk_json_begin_array(&ocrj);
        mk_json_begin_array(&ocrw);
        n_ocr = mk_ocr_prepare_scanned(s, NULL, 0, &oo, &ocrj, &ocrw, NULL);
        mk_json_end_array(&ocrj);
        mk_json_end_array(&ocrw);
        if (n_ocr < 0) { rc = mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory"); goto done; }
    }

    /* ---- marks */
    for (i = 0; i < nt; i++) {
        mk_hit *h = (mk_hit *)calloc(MAX_TEXT_HITS, sizeof *h);
        int nh = 0, k;
        if (!h) { rc = mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory"); goto done; }
        ms = mk_text_find(s, texts[i], 0, 0, h, MAX_TEXT_HITS, &nh, NULL);
        if (ms != MK_OK) { free(h); rc = mk_cli_session_failed(cli, s, ms); goto done; }
        if (nh >= MAX_TEXT_HITS) {                               /* a silent cut would leave the rest of the occurrences in the file */
            mk_text_hits_free(h, nh); free(h);
            rc = mk_cli_fail(cli, MK_EXIT_FAILED, "TOO_MANY_HITS", "'%s' occurs %d times or more; marks are limited to %d per text. Nothing was written.", texts[i], nh, MAX_TEXT_HITS);
            goto done;
        }
        for (k = 0; k < nh; k++) {
            mk_quad *q = (mk_quad *)malloc((size_t)(h[k].n_quads > 0 ? h[k].n_quads : 1) * sizeof *q);
            if (!q) { mk_text_hits_free(h, nh); free(h); rc = mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory"); goto done; }
            memcpy(q, h[k].quads, (size_t)h[k].n_quads * sizeof *q);
            if (ml_add(&ml, h[k].page, q, h[k].n_quads, k, vec, 0, h[k].normalized, SRC_TEXT, "text") != 0) { free(q); mk_text_hits_free(h, nh); free(h); rc = mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory"); goto done; }
        }
        mk_text_hits_free(h, nh);
        free(h);
        if (vplan) { mk_vp_add_expect(vplan, texts[i], "text"); mk_vp_mark_global(vplan, texts[i]); }  /* typed text is globally confirmed: overrides any kept entry (WP-4.6, C145) */
        if (mk_sweep_list_add(&ml.conf, texts[i]) != 0 || (nh == 0 && mk_sweep_list_add(&ml.nomatch, texts[i]) != 0)) { rc = mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory"); goto done; }
    }
    for (i = 0; i < nrc; i++) {
        int pg;
        float x0, y0, x1, y1;
        mk_quad *q;
        if (sscanf(rects[i], "%d:%f,%f,%f,%f", &pg, &x0, &y0, &x1, &y1) != 5 || pg < 1 || pg > npages) {
            rc = mk_cli_fail(cli, MK_EXIT_USAGE, pg >= 1 && pg > npages ? "PAGE_RANGE" : "USAGE", "--rect takes PAGE:x0,y0,x1,y1 with a page from 1 to %d, not '%s'", npages, rects[i]);
            goto done;
        }
        q = (mk_quad *)malloc(sizeof *q);
        if (!q) { rc = mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory"); goto done; }
        q->ulx = x0; q->uly = y0; q->urx = x1; q->ury = y0; q->llx = x0; q->lly = y1; q->lrx = x1; q->lry = y1;
        if (ml_add(&ml, pg - 1, q, 1, -1, vec, 0, NULL, SRC_RECT, "area") != 0) { free(q); rc = mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory"); goto done; }
    }
    if (auto_) {
        mk_pii_opts po;
        mk_pii_run run;
        mk_hit *hits = NULL;
        mk_pii_info *info = NULL;
        int nh = 0, k;
        mk_pii_opts_init(&po);
        if (types) po.types = types;
        po.rrn_mask = rrn_mask;
        po.phone_representative = phone_rep;
        memset(&run, 0, sizeof run);
        run.no_name_propagate = no_prop;
        mk_json_begin_array(&scanw);
        ms = mk_pii_scan_ex(s, &po, &run, &hits, &info, &nh, &scanw, NULL);
        mk_json_end_array(&scanw);
        if (ms != MK_OK) { mk_pii_run_free(&run); rc = mk_cli_session_failed(cli, s, ms); goto done; }
        mk_verify_plan_add_second(ml.pl, po.types);                                       /* 1.0.1: V11 looks for the same types in the saved file, by other rules */
        for (k = 0; k < nh; k++) {
            unsigned bit = 1u << hits[k].conf;
            mk_quad *q;
            int nq = hits[k].n_mask > 0 ? hits[k].n_mask : hits[k].n_quads;
            const mk_quad *src = hits[k].n_mask > 0 ? hits[k].mask : hits[k].quads;
            char expect[40];
            if (!(accept & bit) || (hits[k].flags & (MK_HIT_ALLOWLISTED | MK_HIT_MASKED_ALREADY)) ||
                (info[k].from > 0 && info[k].from <= nh && !(accept & (1u << hits[info[k].from - 1].conf)))) {          /* not accepted, or a propagated name whose source is not (0008): kept by choice (5.6) */          /* not accepted: kept by choice for the verifier (5.6) */
                if (!(hits[k].flags & (MK_HIT_ALLOWLISTED | MK_HIT_MASKED_ALREADY))) left++;
                if (!(hits[k].flags & MK_HIT_MASKED_ALREADY) && hits[k].normalized && hits[k].normalized[0]) {
                    if (hits[k].location == MK_LOC_PAGE && hits[k].page >= 0 && hits[k].n_quads > 0) mk_vp_add_kept(ml.pl, hits[k].page, hits[k].quads, hits[k].n_quads, "page", hits[k].normalized);
                    else if (hits[k].location != MK_LOC_PAGE) mk_vp_add_kept(ml.pl, -1, NULL, 0, info[k].where, hits[k].normalized);
                }
                continue;
            }
            if (hits[k].location != MK_LOC_PAGE || hits[k].page < 0) {
                if (hits[k].location != MK_LOC_PAGE && mk_np_list_add(&np, hits[k].location, hits[k].page, info[k].object, info[k].where, hits[k].text, hits[k].normalized) < 0) {
                    mk_pii_free(hits, nh); free(info); mk_pii_run_free(&run); rc = mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory"); goto done;
                }
                skipped_nonpage++; ml.by[SRC_SKIP]++; continue;
            }
            q = (mk_quad *)malloc((size_t)nq * sizeof *q);
            if (!q) { mk_pii_free(hits, nh); free(info); mk_pii_run_free(&run); rc = mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory"); goto done; }
            memcpy(q, src, (size_t)nq * sizeof *q);
            expect_of(&hits[k], rrn_mask, expect, sizeof expect);
            if (ml_add(&ml, hits[k].page, q, nq, hits[k].id, vec, 0, expect, SRC_AUTO, type_name((int)hits[k].type)) != 0) { free(q); mk_pii_free(hits, nh); free(info); mk_pii_run_free(&run); rc = mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory"); goto done; }
        }
        mk_pii_free(hits, nh);
        free(info);
        mk_pii_run_free(&run);
    }
    if (from_scan && (rc = load_json(cli, from_scan, in, &unbound, only, vec, npages, &ml, SRC_SCAN, &skipped_nonpage, &np)) != 0) goto done;
    if (plan && (rc = load_json(cli, plan, in, NULL, only, vec, npages, &ml, SRC_PLAN, &skipped_nonpage, &np)) != 0) goto done;
    if (raster_s) {
        int *pg = NULL, cnt = parse_pages(raster_s, npages, &pg);
        if (cnt < 0) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--rasterise takes pages such as 3 or 1-5,9 (document has %d pages)", npages); goto done; }
        for (i = 0; i < cnt; i++) if (ml_add(&ml, pg[i], NULL, 0, -1, vec, 1, NULL, SRC_RASTER, "page") != 0) { free(pg); rc = mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory"); goto done; }
        free(pg);
    }
    if (ml.n == 0 && profile == MK_SAN_NONE) {
        rc = mk_cli_fail(cli, MK_EXIT_FAILED, "NOTHING_TO_REDACT", "No marks were found; %d item(s) outside the pages (annotations, forms, bookmarks, document information, attachments) need a sanitise profile (--sanitize share, full or hits). Nothing was written.", skipped_nonpage);
        goto done;
    }

    /* ---- apply, save */
    if (vplan) mk_vp_prune_kept(vplan);
    memset(&ro, 0, sizeof ro);
    ro.raster_dpi = raster_dpi;
    mk_sanitize_opts_init(&san, profile);
    san.targets = np.t; san.n_targets = np.n;
    san.confirm = (const char *const *)ml.conf.s; san.n_confirm = ml.conf.n; san.plan = vplan;
    ro.confirm = (const char *const *)ml.conf.s; ro.n_confirm = ml.conf.n;
    if (profile != MK_SAN_NONE) { ro.san = &san; ro.san_report = &sanrep; }
    t0 = mk_os_now_ms();
    ro.plan_out = &vplan;
    ms = ml.n == 0 ? mk_sanitize(s, &san, &sanrep) : mk_redact_apply_ex(s, ml.m, ml.n, &ro, &red, NULL);
    t1 = mk_os_now_ms();
    if (ms != MK_OK) { rc = mk_cli_session_failed(cli, s, ms); goto done; }
    if (ml.n == 0 && (mk_vp_from_sanitize(vplan, &san) != 0)) { rc = mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory"); goto done; }
    if (ml.n == 0) mk_verify_plan_options(vplan, npages, san.cleanup != 0);
    can_undo_apply = mk_can_undo(s);
    if (test_undo) { if (mk_undo(s) != MK_OK) { rc = mk_cli_session_failed(cli, s, MK_E_INTERNAL); goto done; } undone = 1; }
    {
        mk_save_opts so;
        mk_save_opts_init(&so);
        so.allow_overwrite = overwrite;
        so.verify = no_verify || test_undo ? NULL : vplan;           /* design 4.6 step 4: the verifier runs on the temp file before anything is replaced */
        g_mk_test_hooks.crash_at = crash_at;
        for (;;) {
            ms = mk_save(s, out, &so, &rep, NULL);
            if (ms != MK_E_VERIFY_FAILED || strncmp(mk_last_error(s), "VERIFY_FAILED", 13) != 0 || !so.verify || again == 3) break;
            i = ml.n;                                                /* 1.1: only what a second reading of the pictures found: marked as well, and saved again */
            if (marks_from_v10(s, mk_json_cstr(&rep), vplan, &ml, vec) <= 0) break;
            ro.san = NULL; ro.san_report = NULL;                    /* done by the first pass */
            mk_json_reset(&red2);
            if ((ms = mk_redact_apply_ex(s, ml.m + i, ml.n - i, &ro, &red2, NULL)) != MK_OK) break;
            if (!again) mk_json_begin_array(&reds);
            mk_json_raw(&reds, mk_json_cstr(&red2));
            mk_json_reset(&rep);
            again++;
        }
        g_mk_test_hooks.crash_at = 0;
        if (ms == MK_E_VERIFY_FAILED && strncmp(mk_last_error(s), "VERIFY_FAILED", 13) == 0) {
            rc = redact_verify_failed(cli, s, mk_json_cstr(&rep), report_f, in);
            goto done;
        }
        if (ms != MK_OK) { rc = mk_cli_session_failed(cli, s, ms); goto done; }
    }
    vjson = mk_json_extract(mk_json_cstr(&rep), "verify");
    mk_cli_begin_ok(cli, "redact");
    mk_json_kstr(j, "file", in);
    mk_json_kstr(j, "output", out);
    mk_json_kstr(j, "sanitize_profile", sanitize_s);
    mk_json_kint(j, "pages_in", npages);
    mk_json_key(j, "marks");
    mk_json_begin_object(j);
    mk_json_kint(j, "total", ml.n);
    mk_json_kint(j, "text", ml.by[SRC_TEXT]); mk_json_kint(j, "rect", ml.by[SRC_RECT]); mk_json_kint(j, "scan", ml.by[SRC_SCAN]);
    mk_json_kint(j, "auto", ml.by[SRC_AUTO]); mk_json_kint(j, "plan", ml.by[SRC_PLAN]); mk_json_kint(j, "rasterise", ml.by[SRC_RASTER]);
    mk_json_kint(j, "second_reading", ml.by[SRC_AGAIN]);                  /* 1.1: marks added because the check read a picture better than the search did */
    mk_json_kint(j, "skipped_nonpage", skipped_nonpage);
    mk_json_kint(j, "not_accepted", left);                               /* 1.0.1: found by --auto or --pii, below --accept: still in the file */
    mk_json_end_object(j);
    mk_json_kbool(j, "undone_before_save", undone);
    mk_json_kbool(j, "can_undo_after_apply", can_undo_apply > 0);
    mk_json_kbool(j, "can_undo_after_save", mk_can_undo(s) != 0);          /* design 4.6 step 7 and T-RED-16: the journal starts empty */
    mk_json_kbool(j, "verified", vjson != NULL);                           /* 5.6: the verifier ran on the saved copy and every check passed (a failure is exit 4 and nothing is written) */
    mk_json_knum(j, "apply_ms", t1 - t0);
    mk_json_key(j, "redaction");
    if (ml.n > 0) mk_json_raw(j, mk_json_cstr(&red)); else mk_json_null(j);
    if (again) { mk_json_end_array(&reds); mk_json_key(j, "redaction_again"); mk_json_raw(j, mk_json_cstr(&reds)); }      /* 1.1: one for each time that marks.second_reading grew */
    if (profile != MK_SAN_NONE) {
        mk_jv *sv = mk_json_parse(mk_json_cstr(&sanrep), strlen(mk_json_cstr(&sanrep)), NULL, 0);
        const mk_jv *nf = sv ? mk_jv_get(mk_jv_get(sv, "targets"), "not_found") : NULL;
        np_unapplied = (nf ? (int)mk_jv_num(nf) : 0) + (skipped_nonpage - np.n);       /* a hit that was not found again, or had no usable place or text */
        mk_jv_free(sv);
        mk_json_key(j, "sanitize");
        mk_json_raw(j, mk_json_cstr(&sanrep));
    } else np_unapplied = skipped_nonpage;
    write_scan_warnings(j, "scan_warnings", &scanw, NULL, 0);
    if (use_ocr) {
        mk_json_key(j, "ocr");
        mk_json_begin_object(j);
        mk_json_kint(j, "pages_recognised", n_ocr);
        mk_json_key(j, "pages"); mk_json_raw(j, mk_json_cstr(&ocrj));
        mk_json_key(j, "warnings"); mk_json_raw(j, mk_json_cstr(&ocrw));
        mk_json_end_object(j);
    }
    mk_json_key(j, "warnings");                                                           /* top level: what was asked for and not done */
    mk_json_begin_array(j);
    for (i = 0; i < ml.nomatch.n; i++) {                                                  /* WP-2.2: typed text or a typed name that no page holds */
        mk_json_begin_object(j);
        mk_json_kstr(j, "code", "NO_MATCH");
        mk_json_kstr(j, "text", ml.nomatch.s[i]);
        mk_json_kstr(j, "message", "The text you gave was not found on any page, so no mark was made for it. It is still checked everywhere in the saved file.");
        mk_json_end_object(j);
    }
    if (unbound) {
        mk_json_begin_object(j);
        mk_json_kstr(j, "code", "SCAN_NOT_BOUND");
        mk_json_kstr(j, "message", "The scan document does not say which file it was made from (an older pii-scan wrote it), so nobody checked that its marks belong to this file.");
        mk_json_end_object(j);
    }
    if (left > 0 && !accept_chosen) {                                                     /* 1.0.1: nobody looked at these; the verifier counts them as kept, so its summary does not name them */
        mk_json_begin_object(j);
        mk_json_kstr(j, "code", "LOW_CONFIDENCE_LEFT");
        mk_json_kint(j, "count", left);
        mk_json_kstr(j, "message", "The search found these items with low confidence and left them in the file. pii-scan lists them; --accept high,medium,low redacts them as well.");
        mk_json_end_object(j);
    }
    if (np_unapplied > 0) {
        mk_json_begin_object(j);
        mk_json_kstr(j, "code", "NONPAGE_NOT_APPLIED");
        mk_json_kint(j, "count", np_unapplied);
        mk_json_kstr(j, "reason", profile == MK_SAN_NONE ? "sanitise_off" : "not_found");
        mk_json_kstr(j, "message", profile == MK_SAN_NONE ? "Checked items in annotations, forms, bookmarks, document information or attachments stay in the file: they are applied by a sanitise profile (--sanitize share, full or hits), not by marks."
                                                          : "Checked items outside the pages were not found again in the document and stay where they are.");
        mk_json_end_object(j);
    }
    mk_json_end_array(j);
    mk_json_key(j, "save");
    mk_json_raw(j, mk_json_cstr(&rep));
    mk_json_end_object(j);
    if (report_f && vjson && mk_report_write(report_f, vjson, in, out, profile != MK_SAN_NONE ? mk_json_cstr(&sanrep) : NULL) != 0) {
        rc = mk_cli_fail(cli, MK_EXIT_FAILED, "REPORT_FAILED", "the file was saved, but the report '%s' could not be written", report_f);
        goto done;
    }
    {
        mk_jv *rv = mk_json_parse(mk_json_cstr(&red), strlen(mk_json_cstr(&red)), NULL, 0);
        const mk_jv *w = rv ? mk_jv_get(rv, "warnings") : NULL, *ps;
        mk_jv *vv = vjson ? mk_json_parse(vjson, strlen(vjson), NULL, 0) : NULL, *ra = again ? mk_json_parse(mk_json_cstr(&reds), strlen(mk_json_cstr(&reds)), NULL, 0) : NULL;
        warned = (w && mk_jv_size(w) > 0) || np_unapplied > 0 || (left > 0 && !accept_chosen) || ml.nomatch.n > 0 || s->repaired || unbound ||
                 strlen(mk_json_cstr(&scanw)) > 2 || strlen(mk_json_cstr(&ocrw)) > 2;       /* 1.0.1: a page that the search could not read is a warning, whether or not it was marked; "[]" is none */
        if (vv && (ps = mk_jv_get(vv, "possible")) != NULL && mk_jv_num(ps) > 0) warned = 1;        /* 1.0.1: V11 found what the search may have missed */
        for (i = 0; ra && i < (int)mk_jv_size(ra); i++) if ((w = mk_jv_get(mk_jv_at(ra, (size_t)i), "warnings")) != NULL && mk_jv_size(w) > 0) warned = 1;
        mk_jv_free(ra);
        mk_jv_free(vv);
        mk_jv_free(rv);
    }
    rc = strict && warned ? MK_EXIT_WARN : MK_EXIT_OK;
done:
    free(vjson);
    mk_verify_plan_free(vplan);
    ml_free(&ml);
    mk_np_list_free(&np);
    free(texts); free(rects);
    mk_json_free(&rep); mk_json_free(&red); mk_json_free(&red2); mk_json_free(&reds); mk_json_free(&scanw); mk_json_free(&sanrep); mk_json_free(&ocrj); mk_json_free(&ocrw);
    if (s) mk_close(s);
    return rc;
}
