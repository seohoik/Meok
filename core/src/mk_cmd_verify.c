/* mk_cmd_verify.c: CLI `verify` and the plain-text report of design 5.6 (WP-1.8).
 *
 *   verify <file> [--password P] [--expect-gone STR]... [--terms FILE] [--rect PAGE:x0,y0,x1,y1]... [--plan FILE] [--from-scan FILE [--only high,medium,low]]
 *                 [--cleanup] [--profile share|full] [--report FILE] [--strict]
 *
 * What the file must satisfy comes from any mix of:
 *   --expect-gone STR   a string that must be gone from the whole file (repeatable; spaces, line breaks, width and dashes are tolerated); --terms FILE has one per line
 *   --rect P:x0,y0,x1,y1  a marked area (page 1-based, points, origin top left): V1, V4 and V5 look at it
 *   --plan FILE         {"marks":[{"page":N,"quads":[[8 numbers]..] | "rect":[x0,y0,x1,y1],"rasterise":bool,"expect_gone":"..."}], "expect_gone":["..."],
 *                       "kept":[{"page":N,"quads"|"rect":..,"text":".."}], "cleanup":bool, "pages":N}; the "marks" of a redact plan work as they are
 *   --from-scan FILE    a pii-scan document: its checked items are marks (page items) and strings that must be gone (every item), the unchecked ones are "kept by choice"
 *   --ocr               V10 (WP-2.5): every marked page that is mostly picture is read by the OCR module and a target that it can still read fails (cannot_verify when there is no module)
 *   --cleanup           V7 also checks that thumbnails, the structure tree and private data are gone (a redaction always does)
 *   --profile share|full  the file was sanitised with that profile (5.5): V3 checks that every item of it is absent (Author, XMP, annotation authors, attachments, scripts; for full also
 *                       all Info keys, comments, bookmarks and form fields) and V7 that the clean-up held
 * The result is one JSON document: {"result": "pass"|"fail", "verification": {...}} (the object of core.h, WP-1.8 block). Exit 0 pass, 4 fail (exit 5 with --strict when there are warnings),
 * 1 usage, 2 the file cannot be read. --report FILE writes the record of design 5.6: UTF-8 text with no personal values; a name ending in .json gets the verification object instead. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_redact.h"
#include "mk_verify.h"

static const char *k_usage = "verify <file> [--expect-gone STR]... [--terms FILE] [--rect PAGE:x0,y0,x1,y1]... [--plan FILE] [--from-scan FILE [--only high,medium,low]] [--cleanup] [--ocr] [--profile share|full] [--report FILE] [--strict] [--password P]";

/* ---------------------------------------------------------------- SHA-256 of a file (for the report) */

int mk_sha256_file(const char *path, char out[65])
{
    unsigned char *data = NULL, dig[32];
    size_t n = 0;
    mk_oserr oe;
    fz_sha256 sh;
    int i;
    out[0] = '\0';
    if (!path || mk_os_read_all(path, MK_MAX_FILE + (64u << 20), &data, &n, &oe) != 0) return -1;
    fz_sha256_init(&sh);
    fz_sha256_update(&sh, data, n);
    fz_sha256_final(&sh, dig);
    for (i = 0; i < 32; i++) snprintf(out + 2 * i, 3, "%02x", dig[i]);
    free(data);
    return 0;
}

static const char *base_of(const char *p)
{
    const char *b = p, *q;
    for (q = p; *q; q++) if (*q == '/' || *q == '\\') b = q + 1;
    return b;
}

/* The raw text of the value of a top-level key of a JSON object (a malloc'd copy), or NULL. Quote-aware, so braces inside strings do not count. */
char *mk_json_extract(const char *json, const char *key)
{
    size_t kl = strlen(key), i = 0, n = strlen(json);
    int depth = 0, in_str = 0;
    for (; i < n; i++) {
        char c = json[i];
        if (in_str) { if (c == '\\') i++; else if (c == '"') in_str = 0; continue; }
        if (c == '"') {
            if (depth == 1 && i + kl + 2 < n && !strncmp(json + i + 1, key, kl) && json[i + 1 + kl] == '"' && json[i + 2 + kl] == ':') {
                size_t b = i + 3 + kl, e = b;
                int d = 0, st = 0;
                for (; e < n; e++) {
                    char x = json[e];
                    if (st) { if (x == '\\') e++; else if (x == '"') st = 0; continue; }
                    if (x == '"') st = 1;
                    else if (x == '{' || x == '[') d++;
                    else if (x == '}' || x == ']') { if (d == 0) break; d--; if (d == 0) { e++; break; } }
                    else if (x == ',' && d == 0) break;
                }
                {
                    char *out = (char *)malloc(e - b + 1);
                    if (!out) return NULL;
                    memcpy(out, json + b, e - b); out[e - b] = '\0';
                    return out;
                }
            }
            in_str = 1;
            continue;
        }
        if (c == '{' || c == '[') depth++;
        else if (c == '}' || c == ']') depth--;
    }
    return NULL;
}

/* ---------------------------------------------------------------- the text record */

static const char *k_check_ko[] = { "가림 영역에 글자가 없음", "본문에서 지울 문자열이 사라짐", "주석·양식·책갈피·문서 정보에서 사라짐", "가림 상자가 검게 덮임",
                                    "가림 영역 아래에 다른 내용이 없음", "공유 이미지", "정리 항목 유지·이전 판 없음", "파일 내부 원본 검색", "파일 상태", "이미지 글자 인식",
                                    "두 번째 검색(놓친 번호)" };

static const char *status_ko(const char *s)
{
    if (!strcmp(s, "pass")) return "통과";
    if (!strcmp(s, "warn")) return "주의";
    if (!strcmp(s, "fail")) return "실패";
    if (!strcmp(s, "cannot_verify")) return "확인하지 못함";
    return "해당 없음";
}

/* The record of design 5.6 as UTF-8 text: date, file names (base names) with SHA-256, counts by type, sanitise items, each check, versions. Never a removed value: findings are listed
 * by check, page, place and object only. in_path or out_path may be NULL; sanitize_json (may be NULL) is the "sanitize" object of the redact result. */
char *mk_verify_report_text(const char *verify_json, const char *in_path, const char *in_sha, const char *out_path, const char *out_sha, const char *sanitize_json)
{
    mk_jv *v = mk_json_parse(verify_json, strlen(verify_json), NULL, 0), *sv = sanitize_json ? mk_json_parse(sanitize_json, strlen(sanitize_json), NULL, 0) : NULL;
    size_t cap = 16384, len = 0, i;
    char *buf = (char *)malloc(cap), stamp[40];
    const mk_jv *chk, *fnd, *cnt, *res;
#define PUT(...) do { if (len + 1024 > cap) { cap *= 2; buf = (char *)realloc(buf, cap); if (!buf) { mk_jv_free(v); mk_jv_free(sv); return NULL; } } len += (size_t)snprintf(buf + len, cap - len, __VA_ARGS__); } while (0)
    if (!buf || !v) { free(buf); mk_jv_free(v); mk_jv_free(sv); return NULL; }
    mk_os_local_time(stamp, sizeof stamp);                         /* yyyymmdd-HHMMSS */
    res = mk_jv_get(v, "result");
    PUT("Meok 가림 보고서 (redaction record)\n====================================\n");
    if (strlen(stamp) >= 15) PUT("작성 시각: %.4s-%.2s-%.2s %.2s:%.2s:%.2s (이 PC의 시간)\n", stamp, stamp + 4, stamp + 6, stamp + 9, stamp + 11, stamp + 13);
    PUT("도구: %s\n", mk_jv_get(v, "tool") && mk_jv_str(mk_jv_get(v, "tool")) ? mk_jv_str(mk_jv_get(v, "tool")) : mk_version());
    if (in_path) PUT("원본 파일: %s\n  SHA-256: %s\n", base_of(in_path), in_sha && in_sha[0] ? in_sha : "(not computed)");
    if (out_path) PUT("결과 파일: %s\n  SHA-256: %s\n", base_of(out_path), out_sha && out_sha[0] ? out_sha : "(not written)");
    PUT("검증 결과: %s (%s)\n", res && mk_jv_str(res) && !strcmp(mk_jv_str(res), "pass") ? "통과" : "실패", res && mk_jv_str(res) ? mk_jv_str(res) : "?");
    if (mk_jv_get(v, "summary_ko") && mk_jv_str(mk_jv_get(v, "summary_ko"))) PUT("요약: %s\n", mk_jv_str(mk_jv_get(v, "summary_ko")));
    cnt = mk_jv_get(v, "counts");
    if (cnt) {
        PUT("\n확인한 범위:\n");
        PUT("  가림 영역 %d곳, 지워야 할 문자열 %d종, 의도적으로 남긴 항목 %d개, 검사한 쪽 %d쪽\n", (int)mk_jv_num(mk_jv_get(cnt, "areas")), (int)mk_jv_num(mk_jv_get(cnt, "targets")),
            (int)mk_jv_num(mk_jv_get(cnt, "kept_entries")), (int)mk_jv_num(mk_jv_get(cnt, "pages_checked")));
        {
            static const char *const kinds[] = { "rrn", "phone", "name", "email", "account", "card", "passport", "licence", "brn", "corpno", "address", "custom", "text", "area", "page", "nonpage" };
            size_t k;
            for (k = 0; k < sizeof kinds / sizeof *kinds; k++) {
                const mk_jv *c = mk_jv_get(cnt, kinds[k]);
                if (c) PUT("  유형 %s: %d\n", kinds[k], (int)mk_jv_num(c));
            }
        }
    }
    chk = mk_jv_get(v, "checks");
    PUT("\n검사별 결과:\n");
    for (i = 0; chk && i < mk_jv_size(chk); i++) {
        const mk_jv *c = mk_jv_at(chk, i), *id = mk_jv_get(c, "id"), *st = mk_jv_get(c, "status"), *nt = mk_jv_get(c, "note");
        int idx = id && mk_jv_str(id) ? atoi(mk_jv_str(id) + 1) - 1 : -1;
        PUT("  %s %s: %s (%s)%s%s\n", id ? mk_jv_str(id) : "?", idx >= 0 && idx < (int)(sizeof k_check_ko / sizeof *k_check_ko) ? k_check_ko[idx] : "", st ? status_ko(mk_jv_str(st)) : "?", st ? mk_jv_str(st) : "?",
            nt && mk_jv_str(nt) ? " - " : "", nt && mk_jv_str(nt) ? mk_jv_str(nt) : "");
    }
    fnd = mk_jv_get(v, "findings");
    PUT("\n남은 항목과 주의 사항 (값은 적지 않습니다):\n");
    {
        int listed = 0;
        for (i = 0; fnd && i < mk_jv_size(fnd); i++) {
            const mk_jv *f = mk_jv_at(fnd, i), *sev = mk_jv_get(f, "severity"), *pg = mk_jv_get(f, "page"), *wh = mk_jv_get(f, "where"), *ob = mk_jv_get(f, "object"), *kp = mk_jv_get(f, "kept_by_choice");
            if (!sev || !mk_jv_str(sev)) continue;
            if (!strcmp(mk_jv_str(sev), "info") && !kp) continue;
            PUT("  [%s] %s", kp ? "의도적으로 남김" : !strcmp(mk_jv_str(sev), "fail") ? "남음" : "주의", mk_jv_get(f, "check") ? mk_jv_str(mk_jv_get(f, "check")) : "?");
            if (pg) PUT(" %d쪽", (int)mk_jv_num(pg));
            if (wh && mk_jv_str(wh)) PUT(" %s", mk_jv_str(wh));
            if (ob) PUT(" (개체 %d)", (int)mk_jv_num(ob));
            PUT("\n");
            listed++;
        }
        if (!listed) PUT("  없음\n");
    }
    if (sv) {
        const mk_jv *items = mk_jv_get(sv, "items");
        PUT("\n공유용 정리:\n");
        for (i = 0; items && i < mk_jv_size(items); i++) {
            const mk_jv *it = mk_jv_at(items, i), *id = mk_jv_get(it, "id"), *st = mk_jv_get(it, "status"), *rm = mk_jv_get(it, "removed"), *ct = mk_jv_get(it, "count");
            PUT("  %s: %s (있던 수 %d, 제거 %d)\n", id && mk_jv_str(id) ? mk_jv_str(id) : "?", st && mk_jv_str(st) ? mk_jv_str(st) : "?", ct ? (int)mk_jv_num(ct) : 0, rm ? (int)mk_jv_num(rm) : 0);
        }
    }
    PUT("\n이 보고서에는 지운 값이 적혀 있지 않습니다.\n");
#undef PUT
    mk_jv_free(v); mk_jv_free(sv);
    return buf;
}

/* Writes the record (or, for a .json name, the verification object) to path. 0, or -1. */
int mk_report_write(const char *path, const char *verify_json, const char *in_path, const char *out_path, const char *sanitize_json)
{
    size_t n = strlen(path);
    mk_oserr oe;
    char *txt;
    int rc;
    if (n >= 5 && (!strcmp(path + n - 5, ".json") || !strcmp(path + n - 5, ".JSON"))) return mk_os_write_file_atomic(path, verify_json, strlen(verify_json), &oe);
    {
        char insha[65], outsha[65];
        insha[0] = outsha[0] = '\0';
        if (in_path) mk_sha256_file(in_path, insha);
        if (out_path) mk_sha256_file(out_path, outsha);
        txt = mk_verify_report_text(verify_json, in_path, insha, out_path, outsha, sanitize_json);
    }
    if (!txt) return -1;
    rc = mk_os_write_file_atomic(path, txt, strlen(txt), &oe);
    free(txt);
    return rc;
}

/* ---------------------------------------------------------------- plan documents */

static int quads_of(const mk_jv *m, mk_quad **out, int *n)
{
    const mk_jv *qs = mk_jv_get(m, "quads"), *rc = mk_jv_get(m, "rect");
    size_t i, k;
    *out = NULL; *n = 0;
    if (rc && mk_jv_type(rc) == MK_JV_ARR && mk_jv_size(rc) == 4) {
        float a = (float)mk_jv_num(mk_jv_at(rc, 0)), b = (float)mk_jv_num(mk_jv_at(rc, 1)), c = (float)mk_jv_num(mk_jv_at(rc, 2)), d = (float)mk_jv_num(mk_jv_at(rc, 3));
        *out = (mk_quad *)malloc(sizeof **out);
        if (!*out) return -1;
        **out = (mk_quad){ a, b, c, b, a, d, c, d };
        *n = 1;
        return 0;
    }
    if (!qs || mk_jv_type(qs) != MK_JV_ARR || mk_jv_size(qs) == 0) return 0;
    *out = (mk_quad *)malloc(mk_jv_size(qs) * sizeof **out);
    if (!*out) return -1;
    for (i = 0; i < mk_jv_size(qs); i++) {
        const mk_jv *e = mk_jv_at(qs, i);
        float *f = &(*out)[i].ulx;
        if (!e || mk_jv_type(e) != MK_JV_ARR || mk_jv_size(e) != 8) { free(*out); *out = NULL; return -1; }
        for (k = 0; k < 8; k++) f[k] = (float)mk_jv_num(mk_jv_at(e, k));
    }
    *n = (int)mk_jv_size(qs);
    return 0;
}

static unsigned conf_bit(const char *s) { return !strcmp(s, "high") ? 1u << MK_CONF_HIGH : !strcmp(s, "medium") ? 1u << MK_CONF_MEDIUM : !strcmp(s, "low") ? 1u << MK_CONF_LOW : 0; }

/* A plan or a pii-scan document into the plan. Returns 0, or an exit code after mk_cli_fail. */
static int load_doc(mk_cli *cli, const char *path, struct mk_verify_plan *pl, unsigned only)
{
    char *data = NULL, err[200];
    size_t len = 0, i;
    mk_jv *doc;
    const mk_jv *items, *marks, *ex, *kept, *v;
    if (mk_os_read_file(path, &data, &len, err, sizeof err) != 0) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "cannot read '%s': %s", path, err);
    doc = mk_json_parse(data, len, err, sizeof err);
    free(data);
    if (!doc) return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "'%s' is not valid JSON: %s", path, err);
    items = mk_jv_get(doc, "items"); marks = mk_jv_get(doc, "marks"); ex = mk_jv_get(doc, "expect_gone"); kept = mk_jv_get(doc, "kept");
    {                                                                                /* WP-2.5 rework: "ink": [{"page": N, "box": [x0, y0, x1, y1]}], the ink boxes of picture characters that the marks must cover (V1) */
        const mk_jv *ink = mk_jv_get(doc, "ink");
        size_t q;
        for (q = 0; ink && mk_jv_type(ink) == MK_JV_ARR && q < mk_jv_size(ink); q++) {
            const mk_jv *e = mk_jv_at(ink, q), *pg = mk_jv_get(e, "page"), *bx = mk_jv_get(e, "box");
            float b[4];
            if (!pg || !bx || mk_jv_size(bx) != 4) continue;
            b[0] = (float)mk_jv_num(mk_jv_at(bx, 0)); b[1] = (float)mk_jv_num(mk_jv_at(bx, 1)); b[2] = (float)mk_jv_num(mk_jv_at(bx, 2)); b[3] = (float)mk_jv_num(mk_jv_at(bx, 3));
            if (mk_vp_add_seg(pl, (int)mk_jv_num(pg) - 1, b) != 0) { mk_jv_free(doc); return mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory"); }
        }
    }
    if (!items && !marks && !ex && !kept) { mk_jv_free(doc); return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "'%s' has none of \"items\", \"marks\", \"expect_gone\" or \"kept\"", path); }
    if (items) mk_vp_second_from_scan(pl, doc);                                       /* 1.0.1: what the scan searched for is searched for once more, by other rules (V11) */
    for (i = 0; items && i < mk_jv_size(items); i++) {
        const mk_jv *it = mk_jv_at(items, i), *chk = mk_jv_get(it, "checked"), *cf = mk_jv_get(it, "confidence"), *loc = mk_jv_get(it, "location"), *pg = mk_jv_get(it, "page");
        const mk_jv *nz = mk_jv_get(it, "normalized"), *tx = mk_jv_get(it, "text"), *wh = mk_jv_get(it, "where"), *ty = mk_jv_get(it, "type"), *mask = mk_jv_get(it, "mask"), *fl = mk_jv_get(it, "flags");
        const char *loc_s = loc && mk_jv_str(loc) ? mk_jv_str(loc) : "page", *norm = nz && mk_jv_str(nz) && mk_jv_str(nz)[0] ? mk_jv_str(nz) : tx && mk_jv_str(tx) ? mk_jv_str(tx) : "";
        const char *ty_s = ty && mk_jv_str(ty) ? mk_jv_str(ty) : "";
        int on, page = pg ? (int)mk_jv_num(pg) : 0;
        mk_quad *q = NULL;
        int nq = 0, allow = 0;
        size_t k;
        for (k = 0; fl && mk_jv_type(fl) == MK_JV_ARR && k < mk_jv_size(fl); k++) { const char *f = mk_jv_str(mk_jv_at(fl, k)); if (f && (!strcmp(f, "allowlisted") || !strcmp(f, "masked_already"))) allow = 1; }
        if (allow) continue;
        if (only) { const char *c = cf && mk_jv_str(cf) ? mk_jv_str(cf) : ""; on = (only & conf_bit(c)) != 0; }
        else on = chk && mk_jv_bool(chk);
        if (!strcmp(loc_s, "page")) {
            if (on && mask && mk_jv_size(mask) > 0) {                /* the quads the mark removes; a kept item keeps its whole match */
                size_t kq;
                q = (mk_quad *)malloc(mk_jv_size(mask) * sizeof *q); nq = 0;
                for (kq = 0; q && kq < mk_jv_size(mask); kq++) {
                    const mk_jv *e = mk_jv_at(mask, kq);
                    float *f = &q[nq].ulx;
                    size_t c8;
                    if (!e || mk_jv_size(e) != 8) continue;
                    for (c8 = 0; c8 < 8; c8++) f[c8] = (float)mk_jv_num(mk_jv_at(e, c8));
                    nq++;
                }
            } else if (quads_of(it, &q, &nq) != 0) { mk_jv_free(doc); return mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory"); }
            if (page < 1 || !q || nq == 0) { free(q); continue; }
            if (on) { mk_vp_add_area(pl, page - 1, q, nq, 0); mk_vp_add_expect(pl, norm, ty_s); mk_vp_count(pl, ty_s[0] ? ty_s : "text", 1); }
            else mk_vp_add_kept(pl, page - 1, q, nq, "page", norm);
            free(q);
        } else {
            if (on) { mk_vp_add_expect(pl, norm, "nonpage"); mk_vp_count(pl, "nonpage", 1); }
            else mk_vp_add_kept(pl, -1, NULL, 0, wh && mk_jv_str(wh) ? mk_jv_str(wh) : loc_s, norm);
        }
    }
    for (i = 0; marks && i < mk_jv_size(marks); i++) {
        const mk_jv *m = mk_jv_at(marks, i), *pg = mk_jv_get(m, "page"), *ra = mk_jv_get(m, "rasterise"), *e = mk_jv_get(m, "expect_gone");
        mk_quad *q = NULL;
        int nq = 0, page = pg ? (int)mk_jv_num(pg) : 0, raster = ra && mk_jv_type(ra) == MK_JV_BOOL && mk_jv_bool(ra);
        if (quads_of(m, &q, &nq) != 0) { mk_jv_free(doc); return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "mark %d of '%s' has unusable quads", (int)i + 1, path); }
        if (page < 1 || (nq == 0 && !raster)) { free(q); mk_jv_free(doc); return mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "mark %d of '%s' needs a page and quads, a rect or rasterise", (int)i + 1, path); }
        mk_vp_add_area(pl, page - 1, q, nq, raster);
        if (e && mk_jv_str(e) && mk_jv_str(e)[0]) mk_vp_add_expect(pl, mk_jv_str(e), "");
        mk_vp_count(pl, raster ? "page" : "area", 1);
        free(q);
    }
    for (i = 0; ex && i < mk_jv_size(ex); i++) if (mk_jv_str(mk_jv_at(ex, i))) mk_vp_add_expect(pl, mk_jv_str(mk_jv_at(ex, i)), "");
    for (i = 0; kept && i < mk_jv_size(kept); i++) {
        const mk_jv *k = mk_jv_at(kept, i), *pg = mk_jv_get(k, "page"), *tx = mk_jv_get(k, "text");
        mk_quad *q = NULL;
        int nq = 0;
        quads_of(k, &q, &nq);
        mk_vp_add_kept(pl, pg ? (int)mk_jv_num(pg) - 1 : -1, q, nq, "plan", tx && mk_jv_str(tx) ? mk_jv_str(tx) : "");
        free(q);
    }
    v = mk_jv_get(doc, "cleanup");
    if (v && mk_jv_type(v) == MK_JV_BOOL && mk_jv_bool(v)) mk_verify_plan_options(pl, 0, 1);
    v = mk_jv_get(doc, "pages");
    if (v && mk_jv_type(v) == MK_JV_NUM && mk_jv_num(v) > 0) mk_verify_plan_options(pl, (int)mk_jv_num(v), 0);
    mk_jv_free(doc);
    return 0;
}

/* ---------------------------------------------------------------- the command */

int mk_cmd_verify(mk_cli *cli, int argc, char **argv)
{
    const char *in = NULL, *password = NULL, *profile_s = NULL, *plan_f = NULL, *scan_f = NULL, *only_s = NULL, *terms_f = NULL, *report_f = NULL, *rects[64], *expects[256];
    int i, nr = 0, ne = 0, rc = 0, cleanup = 0, strict = 0, passed = 0, warned = 0, use_ocr = 0;
    unsigned only = 0;
    struct mk_verify_plan *pl = NULL;
    unsigned char *img = NULL;
    size_t imgn = 0;
    mk_oserr oe;
    mk_json_out vj, *j = &cli->out;
    mk_status st;
    mk_jv *vv = NULL;
    double t0;

    mk_json_init(&vj);
    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        int takes = !strcmp(a, "--password") || !strcmp(a, "--expect-gone") || !strcmp(a, "--terms") || !strcmp(a, "--rect") || !strcmp(a, "--plan") || !strcmp(a, "--from-scan") || !strcmp(a, "--only") || !strcmp(a, "--report") || !strcmp(a, "--profile");
        if (a[0] != '-' || !a[1]) { if (in) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "unexpected argument '%s'. usage: %s", a, k_usage); goto done; } in = a; }
        else if (takes) {
            const char *v;
            if (i + 1 >= argc) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "option '%s' needs a value. usage: %s", a, k_usage); goto done; }
            v = argv[++i];
            if (!strcmp(a, "--password")) password = v;
            else if (!strcmp(a, "--expect-gone")) { if (ne >= 256 || !v[0]) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--expect-gone takes a non-empty string (at most 256 of them)"); goto done; } expects[ne++] = v; }
            else if (!strcmp(a, "--terms")) terms_f = v;
            else if (!strcmp(a, "--rect")) { if (nr >= 64) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "at most 64 --rect"); goto done; } rects[nr++] = v; }
            else if (!strcmp(a, "--plan")) plan_f = v;
            else if (!strcmp(a, "--from-scan")) scan_f = v;
            else if (!strcmp(a, "--only")) only_s = v;
            else if (!strcmp(a, "--profile")) profile_s = v;
            else report_f = v;
        } else if (!strcmp(a, "--cleanup")) cleanup = 1;
        else if (!strcmp(a, "--ocr")) use_ocr = 1;                                      /* WP-2.5: V10, the marked pictures are read by the OCR module (design 5.6) */
        else if (!strcmp(a, "--strict")) strict = 1;
        else { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "unknown option '%s'. usage: %s", a, k_usage); goto done; }
    }
    if (!in) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "usage: %s", k_usage); goto done; }
    if (!ne && !nr && !plan_f && !scan_f && !terms_f && !cleanup && !profile_s) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "nothing to verify: give --expect-gone, --terms, --rect, --plan, --from-scan, --cleanup or --profile. usage: %s", k_usage); goto done; }
    if (only_s) {
        char tok[16];
        const char *q = only_s;
        while (*q) { size_t l = strcspn(q, ","); if (!l || l >= sizeof tok) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--only takes high, medium, low"); goto done; } memcpy(tok, q, l); tok[l] = '\0'; if (!conf_bit(tok)) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--only takes high, medium, low"); goto done; } only |= conf_bit(tok); q += l; if (*q == ',') q++; }
    }
    pl = mk_verify_plan_new();
    if (!pl) { rc = mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory"); goto done; }
    for (i = 0; i < ne; i++) { mk_vp_add_expect(pl, expects[i], ""); mk_vp_mark_global(pl, expects[i]); mk_vp_count(pl, "text", 1); }
    if (terms_f) {
        char *data = NULL, err[200], *p, *line;
        size_t len = 0;
        if (mk_os_read_file(terms_f, &data, &len, err, sizeof err) != 0) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "cannot read '%s': %s", terms_f, err); goto done; }
        for (line = data; line && *line; line = p ? p + 1 : NULL) {
            size_t l;
            p = strchr(line, '\n');
            if (p) *p = '\0';
            l = strlen(line);
            while (l && (line[l - 1] == '\r' || line[l - 1] == ' ')) line[--l] = '\0';
            if (l) { mk_vp_add_expect(pl, line, ""); mk_vp_mark_global(pl, line); mk_vp_count(pl, "text", 1); }
        }
        free(data);
    }
    for (i = 0; i < nr; i++) {
        int pg;
        float x0, y0, x1, y1;
        mk_quad q;
        if (sscanf(rects[i], "%d:%f,%f,%f,%f", &pg, &x0, &y0, &x1, &y1) != 5 || pg < 1) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--rect takes PAGE:x0,y0,x1,y1, not '%s'", rects[i]); goto done; }
        q = (mk_quad){ x0, y0, x1, y0, x0, y1, x1, y1 };
        mk_vp_add_area(pl, pg - 1, &q, 1, 0);
        mk_vp_count(pl, "area", 1);
    }
    if (plan_f && (rc = load_doc(cli, plan_f, pl, 0)) != 0) goto done;
    if (scan_f && (rc = load_doc(cli, scan_f, pl, only)) != 0) goto done;
    mk_vp_prune_kept(pl);
    if (cleanup) mk_verify_plan_options(pl, 0, 1);
    if (use_ocr) mk_verify_plan_set_ocr(pl, 1);
    if (profile_s) {
        mk_sanitize_opts so;
        int prof = !strcmp(profile_s, "share") ? MK_SAN_SHARE : !strcmp(profile_s, "full") ? MK_SAN_FULL : -1;
        if (prof < 0) { rc = mk_cli_fail(cli, MK_EXIT_USAGE, "USAGE", "--profile takes share or full"); goto done; }
        mk_sanitize_opts_init(&so, prof);
        if (mk_vp_from_sanitize(pl, &so) != 0) { rc = mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "out of memory"); goto done; }
    }

    if (mk_os_read_all(in, MK_MAX_FILE + (64u << 20), &img, &imgn, &oe) != 0) { rc = mk_cli_fail(cli, MK_EXIT_OPEN, oe.cls == MK_OSE_NOT_FOUND ? "FILE_NOT_FOUND" : "CANNOT_READ", "cannot read '%s' (%s)", in, mk_os_err_name(oe.cls)); goto done; }
    t0 = mk_os_now_ms();
    st = mk_verify_image(img, imgn, password, pl, NULL, &vj, NULL, &passed);
    if (st != MK_OK) { rc = mk_cli_fail(cli, MK_EXIT_FAILED, "INTERNAL", "the verifier could not run"); goto done; }
    vv = mk_json_parse(mk_json_cstr(&vj), strlen(mk_json_cstr(&vj)), NULL, 0);
    warned = vv && mk_jv_get(vv, "warnings") && mk_jv_num(mk_jv_get(vv, "warnings")) > 0;
    mk_cli_begin_doc(cli, passed, "verify");
    mk_json_kstr(j, "file", in);
    mk_json_kstr(j, "result", passed ? "pass" : "fail");
    mk_json_knum(j, "wall_ms", mk_os_now_ms() - t0);
    mk_json_key(j, "verification");
    mk_json_raw(j, mk_json_cstr(&vj));
    mk_json_end_object(j);
    if (report_f && mk_report_write(report_f, mk_json_cstr(&vj), in, NULL, NULL) != 0) {
        rc = mk_cli_fail(cli, MK_EXIT_FAILED, "REPORT_FAILED", "the report '%s' could not be written", report_f);
        goto done;
    }
    rc = passed ? (strict && warned ? MK_EXIT_WARN : MK_EXIT_OK) : MK_EXIT_VERIFY;
done:
    mk_jv_free(vv);
    mk_verify_plan_free(pl);
    free(img);
    mk_json_free(&vj);
    return rc;
}
