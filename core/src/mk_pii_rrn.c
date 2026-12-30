/* mk_pii_rrn.c: 주민등록번호 and 외국인등록번호 (design 5.3.1, WP-1.4).
 *
 * A hand-written scanner over the normalised stream (no regular expression, no backtracking: every candidate starts at the first
 * digit of a digit run and is parsed in a bounded number of steps, so a page costs one pass over its stream).
 *
 *   shape       D6 SEP D7 with SEP := WS? "-" WS? | WS? ODD WS? | " " | LB | (nothing), WS := " " | LB | GAP (one LB at most), ODD := one of
 *               . / _ ~ = (1.0.1; a middle dot is a full stop in the stream); letter-spaced digits (one space between every digit) are the
 *               same shape, and a hyphen may join a spaced and a plain group. 1.0.2: the spacing may be uneven ("9 001 01-1 234568"): with a
 *               hyphen, or where the digits stand at an even pitch on the page; and it may be so wide that every digit is a cell of its own.
 *               1.1: ":" and "+" are of the ODD kind too, and "--" is a hyphen. The birth date may be written as a date ("90.01.21-1234567", "1990-01-21-1234567", parse_dated). A table may have the
 *               halves in two cells, and a narrow cell may break the number in two lines (parse_broken).
 *   boundaries  a digit before or after the number discards the candidate; a hyphen-and-digit before or after keeps it as Low with the
 *               tag "긴 번호의 일부" (the same for the full stop of "1.900101.1234568").
 *   validation  a date that does not exist discards it; the checksum only raises confidence (numbers issued from October 2020 have a
 *               random tail), and a foreigner's number passes by the plain check digit or by (check + 2) mod 10.
 *   context     labels in the same row before the match, or an unbound label in the previous row (mk_pii_context). A label that speaks
 *               against a 주민등록번호 (a company's number, a serial number) counts only for the number it belongs to (mk_pii_owner, 1.0.1).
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

/* The check digit of a 법인등록번호: weights 1, 2, 1, 2 ... over the first twelve digits. Evidence only, never proof: the registration rule was amended in November 2024 and newer numbers may not carry one. */
static int corp_check_ok(const char *d13)
{
    int s = 0, i;
    for (i = 0; i < 12; i++) s += (i & 1 ? 2 : 1) * (d13[i] - '0');
    return d13[12] - '0' == (10 - s % 10) % 10;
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

enum { SEP_NONE, SEP_HYPHEN, SEP_SPACE, SEP_LB, SEP_ODD, SEP_CELL };
typedef struct { int dp[13]; int begin, end, sep, masked, chain_before, chain_after, loose;               /* 1.0.2: loose: letter-spaced and no hyphen (parse_spaced) */
                 int dated, b2, e2, inside; } rcand;                                                      /* 1.1: from parse_dated; the second piece of parse_broken, end is then where the first one ends; broken inside a group */

static int is_mask(uint32_t c) { return c == '*' || c == 'x' || c == 'X' || c == 0x25CF || c == 0x25CB || c == '#' || c == 0x25A0 || c == 0x25EF || c == 0x25A1 || c == 0x2022 || c == 0xD7; }

static int is_odd_sep(uint32_t c) { return c == '.' || c == '/' || c == '_' || c == '~' || c == '=' || c == ':' || c == '+'; }

/* What stands between the two groups at stream position p: its kind, and *q the position after it. A cell gap is white space only beside a mark: two cells of a table are two
 * values (SEP_CELL, 1.1: unless something says that they are one). */
static int separator(const mk_pii_stream *st, int p, int *q)
{
    int i = p, k, lb = 0, gap = 0, kind = SEP_NONE;
    for (k = 0; k < 3; k++, i++) {                                                 /* white space, a mark, white space: each at most once */
        uint32_t c = AT(i);
        if (k == 1) {
            if (c == '-') { kind = SEP_HYPHEN; if (AT(i + 1) == '-') i++; } else if (is_odd_sep(c)) kind = SEP_ODD; else break;
        } else if (c == MK_TOK_LB) { if (lb++) return -1; }
        else if (c == MK_TOK_GAP) gap = 1;
        else if (c != ' ') i--;                                                    /* none here */
    }
    if (kind == SEP_NONE) { if (gap && lb) return -1; if (i > p) kind = gap ? SEP_CELL : lb ? SEP_LB : SEP_SPACE; }
    *q = i;
    return kind;
}

/* n digits from stream position p, one space between them when spaced, into dp. The position after the last, or -1. */
static int digits(const mk_pii_stream *st, int p, int n, int spaced, int *dp)
{
    int k;
    for (k = 0; k < n; k++) {
        if (!ISD(AT(p))) return -1;
        dp[k] = p++;
        if (spaced && k < n - 1) { if (AT(p) != ' ') return -1; p++; }
    }
    return p;
}

/* Parses the candidate that starts at stream position i (a digit, not preceded by one). 0 if the shape does not fit. */
static int parse(const mk_pii_stream *st, int i, rcand *r)
{
    int p, q = 0, k, front, back;                                                  /* front, back: that group is letter-spaced */
    uint32_t c;
    memset(r, 0, sizeof *r);
    front = ISD(AT(i)) && AT(i + 1) == ' ' && ISD(AT(i + 2));
    if ((p = digits(st, i, 6, front, r->dp)) < 0) return 0;
    if ((k = separator(st, p, &q)) < 0) return 0;
    r->sep = k;
    if (!ISD(AT(q))) return 0;
    back = AT(q + 1) == ' ' && ISD(AT(q + 2));
    if (r->sep != SEP_HYPHEN && (front != back || (front && r->sep != SEP_SPACE))) return 0;      /* only a hyphen joins a spaced and a plain group; without one a spaced number is spaced throughout */
    if (!front) {                                                                  /* already masked: G and six mask characters */
        int m = 1;
        for (k = 1; k <= 6; k++) if (!is_mask(AT(q + k))) { m = 0; break; }
        r->masked = m;
    }
    if (r->masked) {
        r->dp[6] = q;
        r->end = q + 7;
        if (is_mask(AT(r->end)) || ISD(AT(r->end))) return 0;
    } else {
        if ((p = digits(st, q, 7, back, r->dp + 6)) < 0) return 0;
        r->end = p;
        if (ISD(AT(p))) return 0;
        if (back && AT(p) == ' ' && ISD(AT(p + 1))) return 0;                      /* part of a longer letter-spaced chain */
    }
    c = i > 0 ? AT(i - 1) : 0;
    if (front && c == ' ' && ISD(AT(i - 2))) return 0;
    r->chain_before = (c == '-' || (r->sep == SEP_ODD && is_odd_sep(c))) && ISD(AT(i - 2));
    c = AT(r->end);
    r->chain_after = (c == '-' || (r->sep == SEP_ODD && is_odd_sep(c))) && ISD(AT(r->end + 1));
    r->begin = i;
    return 1;
}

/* 1.1: the birth date written as a date, with two or four digits for the year, and a hyphen before the rest. Four digits have to agree with the century that the number gives. */
static int parse_dated(const mk_pii_stream *st, int i, rcand *r)
{
    int p = i, q = 0, k, n = 0;
    uint32_t mark, g, c = i > 0 ? AT(i - 1) : 0;
    memset(r, 0, sizeof *r);
    while (n < 5 && ISD(AT(p + n))) n++;
    p += n;
    mark = AT(p);
    if ((n != 2 && n != 4) || (mark != '.' && mark != '-' && mark != '/')) return 0;
    r->dp[0] = p - 2; r->dp[1] = p - 1;
    for (k = 2; k < 6; k += 2) {
        if (AT(p) != mark) return 0;
        p += AT(p + 1) == ' ' ? 2 : 1;
        if (!ISD(AT(p)) || !ISD(AT(p + 1)) || ISD(AT(p + 2))) return 0;
        r->dp[k] = p; r->dp[k + 1] = p + 1;
        p += 2;
    }
    if (separator(st, p, &q) != SEP_HYPHEN) return 0;
    for (k = 1; k <= 6 && is_mask(AT(q + k)); k++) { }
    r->masked = ISD(AT(q)) && k > 6;
    if (r->masked) { r->dp[6] = q; if (is_mask(AT(q + 7))) return 0; }
    else if (digits(st, q, 7, 0, r->dp + 6) < 0) return 0;
    if (ISD(AT(q + 7))) return 0;
    g = AT(q) - '0';
    if (n == 4 && (AT(i) - '0') * 10 + (AT(i + 1) - '0') != (g == 1 || g == 2 || g == 5 || g == 6 ? 19u : g == 9 || g == 0 ? 18u : 20u)) return 0;
    r->begin = i; r->end = q + 7; r->sep = SEP_HYPHEN; r->dated = 1;
    r->chain_before = (c == '-' || c == mark) && ISD(AT(i - 2));
    r->chain_after = AT(r->end) == '-' && ISD(AT(r->end + 1));
    return 1;
}

/* 1.1: the number that is broken at the edge of its cell ("900101-" and below it "1234568", or "900101-12" and "34568"), with a hyphen only. */
static int parse_broken(const mk_pii_stream *st, int i, rcand *r)
{
    mk_pii_compact v;
    mk_pii_stream c;
    int cut, k, e;
    if ((cut = mk_pii_wrapped(st, i, &v)) == 0) return 0;
    memset(&c, 0, sizeof c);
    c.cp = v.cp; c.lc = v.lc; c.n = v.n;
    if (!(parse(&c, 0, r) || parse_dated(&c, 0, r)) || r->sep != SEP_HYPHEN || (e = r->end) <= cut || r->chain_after) return 0;
    for (k = 0; k < 13; k++) r->dp[k] = v.at[r->dp[k]];
    r->begin = i; r->end = v.at[cut - 1] + 1;
    r->b2 = v.at[cut]; r->e2 = v.at[e - 1] + 1;
    r->inside = ISD(v.cp[cut - 1]) && ISD(v.cp[cut]);
    if (r->inside && r->dated) return 0;                                       /* "2016-03-27-3704" and "869": a document of that day */
    r->chain_before = i > 1 && AT(i - 1) == '-' && ISD(AT(i - 2));
    return 1;
}

/* 1.0.2: the number that parse() has no rule for because of the white space inside its groups. With a hyphen between the halves any of the eleven places may have a space; without one, or where
 * the spacing is as wide as a cell gap, all of them have, or the digits stand at an even pitch. */
static int parse_spaced(const mk_pii_stream *st, int i, rcand *r)
{
    mk_pii_compact v;
    int k, q = 6, cells = 0, blanks = 0, before, after;
    uint32_t c;
    memset(r, 0, sizeof *r);
    mk_pii_compact_at(st, i, &v);
    if (v.n < 13 || !v.blanks) return 0;
    for (k = 0; k < 6; k++) { if (!ISD(v.cp[k])) return 0; r->dp[k] = v.at[k]; }
    if (v.cp[q] == MK_TOK_LB) q++;
    if (v.cp[q] == '-') { r->sep = SEP_HYPHEN; q++; if (v.cp[q] == MK_TOK_LB) q++; }
    else if (is_odd_sep(v.cp[q])) { r->sep = SEP_ODD; q++; }
    else r->sep = SEP_NONE;
    if (v.n < q + 7) return 0;
    for (k = 0; k < 7; k++) { if (!ISD(v.cp[q + k])) return 0; r->dp[6 + k] = v.at[q + k]; }
    for (k = 1; k < 13; k++) if (k != 6) { int g = v.gap[k < 6 ? k : q + k - 6]; blanks += g > 0; cells += g == 2; }
    if (!blanks || (blanks < 11 && (cells || r->sep != SEP_HYPHEN) && !mk_pii_even_pitch(st, &v, 0, q + 7, q, -1))) return 0;
    r->loose = r->sep != SEP_HYPHEN;
    r->begin = i; r->end = r->dp[12] + 1;
    if (ISD(AT(r->end))) return 0;
    before = v.gap[1] ? mk_pii_row_beside(st, &v, 0, q + 7, -1) : 0;
    after = v.gap[q + 6] ? mk_pii_row_beside(st, &v, 0, q + 7, 1) : 0;
    if (r->loose && (before > (cells > 0) || after > (cells > 0))) return 0;       /* a longer row of single digits; with one digit to a cell, one more may be a column of its own */
    c = i > 0 ? AT(i - 1) : 0;
    r->chain_before = before || (c == '-' && ISD(AT(i - 2)));
    r->chain_after = after || (AT(r->end) == '-' && ISD(AT(r->end + 1)));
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
        const char *own[4];
        unsigned owner;
        int k, yy, mm, dd, g, century, pass, ctx, sep, lvl, corp = 0, foreign, old;
        if (!ISD(st->cp[i]) || (i > 0 && ISD(st->cp[i - 1])) || !(parse(st, i, &r) || parse_dated(st, i, &r) || parse_spaced(st, i, &r) || parse_broken(st, i, &r))) continue;
        for (k = 0; k < (r.masked ? 7 : 13); k++) d[k] = (char)st->cp[r.dp[k]];
        d[k] = '\0';
        yy = (d[0] - '0') * 10 + (d[1] - '0'); mm = (d[2] - '0') * 10 + (d[3] - '0'); dd = (d[4] - '0') * 10 + (d[5] - '0');
        g = d[6] - '0';
        foreign = g >= 5 && g <= 8;
        century = (g == 1 || g == 2 || g == 5 || g == 6) ? 1900 : (g == 3 || g == 4 || g == 7 || g == 8) ? 2000 : 1800;
        mk_pii_context(st, i, k_labels, &cx);
        owner = mk_pii_owner(st, i, k_labels, own);
        pass = !r.masked && mk_rrn_check_ok(d, foreign);
        ctx = (cx.classes & L_CTX) != 0;
        old = mk_rrn_implausible(century, yy, mm, dd, cfg->year, cfg->month, cfg->day);
        if (r.loose && old && !ctx) continue;                                      /* a row of single digits, 0 and 1 for instance: nobody's birthday */
        if (r.sep == SEP_CELL && !r.masked && !(owner & L_CTX) && (!pass || old)) continue;        /* two cells: a date and an amount, unless the label or the check digit speaks for a number */
        if (!r.masked && (cx.classes & L_CORP)) {                                  /* a company's number? One of a Seoul stock company begins with 110111, which is also a date, so the label decides and not the shape */
            int co = corp_check_ok(d);
            if (!(owner & L_CORP)) corp = !ctx && co && (!pass || old);            /* the label has its number already: only a second one that has a company's check digit */
            else if (!mk_rrn_date_ok(mm, dd)) corp = 1;
            else if (owner & L_CTX) corp = co && old;                              /* "주민등록번호(법인등록번호)": a person's, unless nobody can have it */
            else corp = !(pass && !old && !co);                                    /* at a company's label: a person's only when everything in it says so */
        }
        if (!corp && !mk_rrn_date_ok(mm, dd)) continue;                            /* a date that does not exist: not a number of this kind */
        if (!(m = mk_pii_ml_add(out))) return found;
        found++;
        m->begin = r.begin; m->end = r.end; m->mb = r.begin; m->me = r.end;
        m->b2 = m->mb2 = r.b2; m->e2 = m->me2 = r.e2;
        memcpy(m->norm, d, (size_t)k + 1);
        if (r.chain_before || r.chain_after) m->tags |= MK_TAG_LONG_CHAIN;
        if (corp) {                                                                /* design 5.3.1 counter-context: reclassified, never checked */
            m->type = MK_PII_CORPNO; m->subtype = 1; m->conf = MK_CONF_LOW; m->rule = "corpno.label"; m->label = own[1] ? own[1] : cx.label[1];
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
        m->subtype = foreign ? MK_RRN_SUB_FRN : MK_RRN_SUB_RRN;
        sep = r.sep != SEP_NONE && r.sep != SEP_ODD && r.sep != SEP_CELL && !r.dated;       /* a full stop or a slash says no more than nothing at all; 1.1: and "90-01-21-1234567" may be an account */
        /* confidence table of design 5.3.1 */
        lvl = sep ? ((pass || ctx) ? 3 : 2) : (pass ? (ctx ? 3 : 2) : (ctx ? 2 : 1));
        if (g == 9 || g == 0) lvl--;                                               /* born in the 1800s */
        if (old) lvl--;
        if (owner & L_SERIAL) lvl--;
        if ((owner & L_CORP) && !(owner & L_CTX)) lvl--;
        if (lvl < 1) lvl = 1;
        if (r.inside && !(owner & L_CTX)) lvl = 1;                                 /* "180608-32107" is also a day and the number of a letter, and the two digits below it are something else */
        if (r.sep == SEP_CELL) lvl = pass && (owner & L_CTX) && lvl > 1 ? 2 : 1;
        if (m->tags & MK_TAG_LONG_CHAIN) lvl = 1;
        m->conf = (mk_conf)lvl;
        m->checked = lvl >= 2;
        m->rule = k_rules[sep][pass][ctx];
        m->label = ctx ? cx.label[0] : (owner & L_SERIAL) ? own[2] : NULL;
        m->score = 0.3f * (float)lvl + (pass ? 0.07f : 0.0f) + (ctx ? 0.03f : 0.0f);
        if (cfg->rrn_mask == MK_RRN_BACK6 || cfg->rrn_mask == MK_RRN_BACK7) {
            k = r.dp[cfg->rrn_mask == MK_RRN_BACK6 ? 7 : 6];
            if (!r.e2) { m->mb = k; m->me = r.dp[12] + 1; }
            else if (k >= r.b2) { m->mb = m->me = r.begin; m->mb2 = k; }           /* what goes stands in the second piece only */
            else m->mb = k;
        }
        i = r.end - 1;
    }
    return found;
}
