/* mk_verify_pub.c: the one public door into the verify plan that the window shell needs (WP-1.16; design 5.6 "kept by choice").
 * The plan is built by mk_redact_apply_ex (the marks, the confirmed strings, the sanitise items); the shell adds the hits the person unchecked, because only it knows
 * which ones were left on purpose. Everything else of the plan stays internal (mk_verify.h). */
#include <stdlib.h>
#include <string.h>

#include "mk_verify.h"

mk_status mk_verify_plan_add_kept(struct mk_verify_plan *p, int page0, const mk_quad *q, int n, const char *where, const char *text_utf8)
{
    if (!p || (page0 >= 0 && (!q || n <= 0)) || !text_utf8) return MK_E_ARG;
    return mk_vp_add_kept(p, page0, q, n, where ? where : (page0 >= 0 ? "page" : ""), text_utf8) == 0 ? MK_OK : MK_E_INTERNAL;
}

/* The plain-text record of design 5.6 beside a saved redaction: `save_report_json` is the report that mk_save wrote (its "verify" object is what the record is made of); the record names the
 * input and the output with their SHA-256 and never holds a removed value (T-VER-08). */
mk_status mk_verify_report_file(const char *report_path, const char *save_report_json, const char *in_path, const char *out_path, const char *sanitize_json)
{
    char *v;
    int rc;
    if (!report_path || !save_report_json) return MK_E_ARG;
    v = mk_json_extract(save_report_json, "verify");
    if (!v) return MK_E_ARG;
    rc = mk_report_write(report_path, v, in_path, out_path, sanitize_json);
    free(v);
    return rc == 0 ? MK_OK : MK_E_IO;
}

/* WP-2.5: V10 (design 5.6) on or off for this plan. mk_redact_apply_ex switches it on by itself when the document's OCR index was used (a page was recognised
 * for this state of the document); the CLI's --ocr and the shell do the same through that rule. */
void mk_verify_plan_set_ocr(struct mk_verify_plan *p, int on) { if (p) p->ocr = on != 0; }

/* 1.0.1: V11, the second search, for the types that were searched for (bits 1 << type; mk_verify_loose.c knows two of them). */
void mk_verify_plan_add_second(struct mk_verify_plan *p, unsigned types) { if (p) p->second |= types & (1u << MK_PII_RRN | 1u << MK_PII_PHONE); }

/* WP-2.7 (C31, 파일 검증…): a plan the person writes by hand: strings that must be gone from the whole file (V2, V3, V8), and whether the clean-up of 5.4.4 (thumbnails, structure tags,
 * private data, earlier revisions: V7) must hold too. The command line builds the same plan from --expect-gone and --cleanup. */
mk_status mk_verify_plan_add_expect(struct mk_verify_plan *p, const char *text_utf8)
{
    if (!p || !text_utf8 || !text_utf8[0]) return MK_E_ARG;
    if (mk_vp_add_expect(p, text_utf8, "") < 0) return MK_E_INTERNAL;                 /* 1.1: it answers with the place in the list: every string after the first was called a failure */
    mk_vp_count(p, "text", 1);
    return MK_OK;
}

void mk_verify_plan_set_cleanup(struct mk_verify_plan *p, int on) { if (p) mk_verify_plan_options(p, 0, on ? 1 : 0); }

/* 1.1: a copy of a plan, for the window: every step that can be undone keeps the plan of its own state, and a second redaction extends a copy of the one before it. */
static void *dupn(const void *p, int n, size_t size, int *bad)
{
    void *d;
    if (!p || n <= 0) return NULL;
    d = malloc((size_t)n * size);
    if (d) memcpy(d, p, (size_t)n * size); else *bad = 1;
    return d;
}

static char *dups(const char *s, int *bad) { return s ? (char *)dupn(s, (int)strlen(s) + 1, 1, bad) : NULL; }

mk_verify_plan *mk_verify_plan_copy(const mk_verify_plan *p)
{
    mk_verify_plan *c = p ? (mk_verify_plan *)malloc(sizeof *c) : NULL;
    int i, bad = 0;
    if (!c) return NULL;
    *c = *p; memset(&c->xi, 0, sizeof c->xi);                          /* the plain values; every pointer is replaced below, also when memory runs out: the copy can be freed at any point */
    c->area = (mk_vp_area *)dupn(p->area, p->n_area, sizeof *p->area, &bad);
    c->expect = (char **)dupn(p->expect, p->n_expect, sizeof *p->expect, &bad);
    c->etype = (char **)dupn(p->etype, p->n_expect, sizeof *p->etype, &bad);
    c->eglobal = (unsigned char *)dupn(p->eglobal, p->n_expect, sizeof *p->eglobal, &bad);
    c->kept = (mk_vp_kept *)dupn(p->kept, p->n_kept, sizeof *p->kept, &bad);
    c->shared = (mk_vp_shared *)dupn(p->shared, p->n_shared, sizeof *p->shared, &bad);
    c->seg = (mk_vp_seg *)dupn(p->seg, p->n_seg, sizeof *p->seg, &bad);
    c->no_text = (unsigned char *)dupn(p->no_text, p->n_no_text, 1, &bad);
    if (!c->area) c->n_area = 0;
    if (!c->expect || !c->etype || !c->eglobal) c->n_expect = 0;
    if (!c->kept) c->n_kept = 0;
    if (!c->shared) c->n_shared = 0;
    c->cap_area = c->n_area; c->cap_expect = c->n_expect; c->cap_kept = c->n_kept; c->cap_shared = c->n_shared; c->cap_seg = c->seg ? c->n_seg : 0;
    for (i = 0; i < c->n_area; i++) c->area[i].q = (mk_quad *)dupn(p->area[i].q, p->area[i].n, sizeof(mk_quad), &bad);
    for (i = 0; i < c->n_expect; i++) { c->expect[i] = dups(p->expect[i], &bad); c->etype[i] = dups(p->etype[i], &bad); }
    for (i = 0; i < c->n_kept; i++) { c->kept[i].q = (mk_quad *)dupn(p->kept[i].q, p->kept[i].n, sizeof(mk_quad), &bad); c->kept[i].where = dups(p->kept[i].where, &bad); c->kept[i].text = dups(p->kept[i].text, &bad); }
    for (i = 0; i < c->n_shared; i++) { c->shared[i].blanked = (int *)dupn(p->shared[i].blanked, p->shared[i].nb, sizeof(int), &bad); c->shared[i].other = (int *)dupn(p->shared[i].other, p->shared[i].no, sizeof(int), &bad); }
    if (bad) { mk_verify_plan_free(c); return NULL; }
    return c;
}

/* 1.1: only what must be gone from the file and what was left on purpose, without the places that were marked: for a redaction that is made once more after it was undone. */
mk_verify_plan *mk_verify_plan_words(const mk_verify_plan *p)
{
    mk_verify_plan *c = mk_verify_plan_copy(p);
    int i;
    if (!c) return NULL;
    for (i = 0; i < c->n_area; i++) free(c->area[i].q);
    for (i = 0; i < c->n_shared; i++) { free(c->shared[i].blanked); free(c->shared[i].other); }
    c->n_area = c->n_shared = c->n_seg = 0;
    return c;
}
