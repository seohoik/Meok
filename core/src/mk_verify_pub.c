/* mk_verify_pub.c: the one public door into the verify plan that the window shell needs (WP-1.16; design 5.6 "kept by choice").
 * The plan is built by mk_redact_apply_ex (the marks, the confirmed strings, the sanitise items); the shell adds the hits the person unchecked, because only it knows
 * which ones were left on purpose. Everything else of the plan stays internal (mk_verify.h). */
#include <stdlib.h>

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
    if (mk_vp_add_expect(p, text_utf8, "") != 0) return MK_E_INTERNAL;
    mk_vp_count(p, "text", 1);
    return MK_OK;
}

void mk_verify_plan_set_cleanup(struct mk_verify_plan *p, int on) { if (p) mk_verify_plan_options(p, 0, on ? 1 : 0); }
