/* mk_pii_rrn.c: 주민등록번호 and 외국인등록번호 (design 5.3.1, WP-1.4).
 *
 * A hand-written scanner over the normalised stream (no regular expression, no backtracking: every candidate starts at the first
 * digit of a digit run and is parsed in a bounded number of steps, so a page costs one pass over its stream).
 *
 *   shape       D6 SEP D7 with SEP := "-" | " - " | " " | LB | "-" LB | LB "-" | (nothing); letter-spaced digits (one space between
 *               every digit) are the same shape.
 *   boundaries  a digit before or after the number discards the candidate; a hyphen-and-digit before or after keeps it as Low with the
 *               tag "긴 번호의 일부".
 *   validation  a date that does not exist discards it; the checksum only raises confidence (numbers issued from October 2020 have a
 *               random tail), and a foreigner's number passes by the plain check digit or by (check + 2) mod 10.
 *   context     labels in the same row before the match, or an unbound label in the previous row (mk_pii_context).
 *   masked      YYMMDD-G followed by six mask characters is reported as rrn_masked, unchecked. */
#include <string.h>

#include "mk_pii.h"

#define AT(i) ((i) >= 0 && (i) < st->n ? st->cp[i] : 0u)
#define ISD(c) ((c) >= '0' && (c) <= '9')

enum { L_CTX = 1, L_CORP = 2, L_SERIAL = 4 };
static const mk_pii_label k_labels[] = {
    { "주민등록번호", L_CTX }, { "주민번호", L_CTX }, { "외국인등록번호", L_CTX }, { "등록번호", L_CTX },
    { "resident registration", L_CTX }, { "rrn", L_CTX },
    { "법인등록번호", L_CORP }, { "법인번호", L_CORP }, { "등기번호", L_CORP }, { "corporate registration", L_CORP },
    { "문서번호", L_SERIAL }, { "관리번호", L_SERIAL }, { "접수번호", L_SERIAL }, { "계약번호", L_SERIAL },
    { "증권번호", L_SERIAL }, { "사건번호", L_SERIAL }, { "일련번호", L_SERIAL },
    { NULL, 0 } };

/* ====================================================================== validators */

char mk_rrn_check_digit(const char *d12)
{
    static const int w[12] = { 2, 3, 4, 5, 6, 7, 8, 9, 2, 3, 4, 5 };
    int s = 0, i;
    for (i = 0; i < 12; i++) s += w[i] * (d12[i] - '0');
    return (char)('0' + (11 - s % 11) % 10);
}

/* Foreigner variant: also (check + 2) mod 10. Source: docs/decisions/0002, addendum of WP-1.4 (eGovFrame EgovNumberCheckUtil). */
int mk_rrn_check_ok(const char *d13, int foreigner)
{
    int c = mk_rrn_check_digit(d13) - '0';
    if (d13[12] - '0' == c) return 1;
    return foreigner && d13[12] - '0' == (c + 2) % 10;
}

int mk_rrn_date_ok(int mm, int dd)
{
    static const int dim[13] = { 0, 31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    return mm >= 1 && mm <= 12 && dd >= 1 && dd <= dim[mm];
}

int mk_rrn_implausible(int century, int yy, int mm, int dd, int ty, int tm, int td)
{
    int y = century + yy, age;
    if (y * 10000 + mm * 100 + dd > ty * 10000 + tm * 100 + td) return 1;               /* born in the future */
    age = ty - y - ((tm * 100 + td) < (mm * 100 + dd) ? 1 : 0);
    return age > 100;
}

/* ====================================================================== the scanner */

enum { SEP_NONE, SEP_HYPHEN, SEP_SPACE, SEP_LB };
typedef struct { int dp[13]; int begin, end, spaced, sep, masked, chain_before, chain_after; } rcand;

static int is_mask(uint32_t c) { return c == '*' || c == 'x' || c == 'X' || c == 0x25CF || c == 0x25CB || c == '#' || c == 0x25A0; }

/* Parses the candidate that starts at stream position i (a digit, not preceded by one). 0 if the shape does not fit. */
static int parse(const mk_pii_stream *st, int i, rcand *r)
{
    int p = i, q, k;
    uint32_t c;
    memset(r, 0, sizeof *r);
    r->spaced = ISD(AT(i)) && AT(i + 1) == ' ' && ISD(AT(i + 2));
    for (k = 0; k < 6; k++) {
        if (!ISD(AT(p))) return 0;
        r->dp[k] = p++;
        if (r->spaced && k < 5) { if (AT(p) != ' ') return 0; p++; }
    }
    c = AT(p);
    q = p;
    if (r->spaced && (c == '-' || c == MK_TOK_LB)) return 0;                       /* letter-spaced numbers use " " or " - " */
    if (c == '-') { r->sep = SEP_HYPHEN; q = AT(p + 1) == MK_TOK_LB ? p + 2 : p + 1; }
    else if (c == ' ') {
        if (AT(p + 1) == '-' && AT(p + 2) == ' ') { r->sep = SEP_HYPHEN; q = p + 3; }
        else { r->sep = SEP_SPACE; q = p + 1; }
    } else if (c == MK_TOK_LB) {
        if (AT(p + 1) == '-') { r->sep = SEP_HYPHEN; q = p + 2; } else { r->sep = SEP_LB; q = p + 1; }
    } else if (r->spaced) return 0;
    if (!ISD(AT(q))) return 0;
    if (!r->spaced) {                                                              /* already masked: G and six mask characters */
        int m = 1;
        for (k = 1; k <= 6; k++) if (!is_mask(AT(q + k))) { m = 0; break; }
        r->masked = m;
    }
    if (r->masked) {
        r->dp[6] = q;
        r->end = q + 7;
        if (is_mask(AT(r->end)) || ISD(AT(r->end))) return 0;
    } else {
        p = q;
        for (k = 6; k < 13; k++) {
            if (!ISD(AT(p))) return 0;
            r->dp[k] = p++;
            if (r->spaced && k < 12) { if (AT(p) != ' ') return 0; p++; }
        }
        r->end = p;
        if (ISD(AT(p))) return 0;
        if (r->spaced && AT(p) == ' ' && ISD(AT(p + 1))) return 0;                 /* part of a longer letter-spaced chain */
    }
    c = i > 0 ? AT(i - 1) : 0;
    if (r->spaced && c == ' ' && ISD(AT(i - 2))) return 0;
    r->chain_before = c == '-' && ISD(AT(i - 2));
    r->chain_after = AT(r->end) == '-' && ISD(AT(r->end + 1));
    r->begin = i;
    return 1;
}

static const char *const k_rules[2][2][2] = {
    { { "rrn.nosep.fail", "rrn.nosep.fail.label" }, { "rrn.nosep.checksum", "rrn.nosep.checksum.label" } },
    { { "rrn.sep.fail", "rrn.sep.fail.label" }, { "rrn.sep.checksum", "rrn.sep.checksum.label" } } };

int mk_pii_rrn_scan(const mk_pii_stream *st, const mk_pii_cfg *cfg, mk_pii_ml *out)
{
    int i, found = 0;
    for (i = 0; i < st->n; i++) {
        rcand r;
        mk_pii_ctx cx;
        mk_pii_m *m;
        char d[14];
        int k, yy, mm, dd, g, century, pass, ctx, sep, lvl, corp, foreign;
        if (!ISD(st->cp[i]) || (i > 0 && ISD(st->cp[i - 1])) || !parse(st, i, &r)) continue;
        for (k = 0; k < (r.masked ? 7 : 13); k++) d[k] = (char)st->cp[r.dp[k]];
        d[k] = '\0';
        yy = (d[0] - '0') * 10 + (d[1] - '0'); mm = (d[2] - '0') * 10 + (d[3] - '0'); dd = (d[4] - '0') * 10 + (d[5] - '0');
        g = d[6] - '0';
        mk_pii_context(st, i, k_labels, &cx);
        corp = !r.masked && (cx.classes & L_CORP) != 0;
        if (!corp && !mk_rrn_date_ok(mm, dd)) continue;                            /* a date that does not exist: not a number of this kind */
        if (!(m = mk_pii_ml_add(out))) return found;
        found++;
        m->begin = r.begin; m->end = r.end; m->mb = r.begin; m->me = r.end;
        memcpy(m->norm, d, (size_t)k + 1);
        if (r.chain_before || r.chain_after) m->tags |= MK_TAG_LONG_CHAIN;
        if (corp) {                                                                /* design 5.3.1 counter-context: reclassified, never checked */
            m->type = MK_PII_CORPNO; m->subtype = 1; m->conf = MK_CONF_LOW; m->rule = "corpno.label"; m->label = cx.label[1];
            m->score = 0.3f;
            i = r.end - 1;
            continue;
        }
        m->type = MK_PII_RRN;
        if (r.masked) {
            m->subtype = MK_RRN_SUB_MASKED; m->conf = MK_CONF_LOW; m->flags |= MK_HIT_MASKED_ALREADY; m->rule = "rrn.masked";
            m->me = r.dp[6] + 1; m->score = 0.2f;                                  /* the mark removes the visible front part */
            i = r.end - 1;
            continue;
        }
        foreign = g >= 5 && g <= 8;
        century = (g == 1 || g == 2 || g == 5 || g == 6) ? 1900 : (g == 3 || g == 4 || g == 7 || g == 8) ? 2000 : 1800;
        m->subtype = foreign ? MK_RRN_SUB_FRN : MK_RRN_SUB_RRN;
        pass = mk_rrn_check_ok(d, foreign);
        ctx = (cx.classes & L_CTX) != 0;
        sep = r.sep != SEP_NONE;
        /* confidence table of design 5.3.1 */
        lvl = sep ? ((pass || ctx) ? 3 : 2) : (pass ? (ctx ? 3 : 2) : (ctx ? 2 : 1));
        if (g == 9 || g == 0) lvl--;                                               /* born in the 1800s */
        if (mk_rrn_implausible(century, yy, mm, dd, cfg->year, cfg->month, cfg->day)) lvl--;
        if (cx.classes & L_SERIAL) lvl--;
        if (lvl < 1) lvl = 1;
        if (m->tags & MK_TAG_LONG_CHAIN) lvl = 1;
        m->conf = (mk_conf)lvl;
        m->checked = lvl >= 2;
        m->rule = k_rules[sep][pass][ctx];
        m->label = ctx ? cx.label[0] : (cx.classes & L_SERIAL) ? cx.label[2] : NULL;
        m->score = 0.3f * (float)lvl + (pass ? 0.07f : 0.0f) + (ctx ? 0.03f : 0.0f);
        if (cfg->rrn_mask == MK_RRN_BACK6) { m->mb = r.dp[7]; m->me = r.dp[12] + 1; }
        else if (cfg->rrn_mask == MK_RRN_BACK7) { m->mb = r.dp[6]; m->me = r.dp[12] + 1; }
        i = r.end - 1;
    }
    return found;
}
