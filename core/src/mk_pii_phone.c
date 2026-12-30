/* mk_pii_phone.c: Korean phone numbers (design 5.3.2, WP-1.4).
 *
 * The grammar of 5.3.2 as code, over the normalised stream: mobile (010, 011, 016 to 019), landline (the area codes of the design),
 * 070, 안심번호 (0502 to 0508), the +82 / 0082 / 82 forms with an optional "(0)", the bracketed prefix "(02) 123-4567" and "010)1234-5678"
 * (1.0.1: any prefix), numbers without separators or with one after the prefix only ("010-12345678", 1.0.1), and an extension ("내선 123", "ext 12", "x12", "교환 5"). Representative numbers (15xx, 16xx, 18xx, 080) are found only
 * with cfg->phone_rep. 1.0.2: a number that is set with wide letter spacing ("0 1 0 - 2 3 4 5 - 6 7 8 9") is read by the same grammar without its white space
 * (parse_spaced). 1.1: the country code may stand in brackets ("(+82) 10-1234-5678", "(82-2) 723-4567", "+82 (2) 723-4567"), the groups may be marked off by a slash or a spaced full stop, or stand in a cell each
 * (parse_core says what each of them is worth), and a number may go on in the next line of a narrow cell (mk_pii_wrapped). Every candidate starts at the first digit of a digit run (or at "+" or "("), and each group is a maximal digit
 * run of the exact length the grammar allows, so nothing backtracks and "010-1234-56789" is never a phone number.
 *
 * Deviations from the grammar text, all small and listed in the build notes: the +82 form is also accepted for 070 and 안심번호 and
 * without separators ("+821012345678"), and a number followed by another number after a space or a bare line break is not a "longer
 * chain" (only hyphen and dot chains are), so two numbers side by side both keep their confidence. */
#include <string.h>

#include "mk_pii.h"

#define AT(i) ((i) >= 0 && (i) < st->n ? st->cp[i] : 0u)
#define LC(i) ((i) >= 0 && (i) < st->n ? st->lc[i] : 0u)
#define ISD(c) ((c) >= '0' && (c) <= '9')

enum { L_CTX = 1, L_FAX = 2, L_ACCT = 4, L_REF = 8 };
static const mk_pii_label k_labels[] = {
    { "전화", L_CTX }, { "연락처", L_CTX }, { "휴대폰", L_CTX }, { "핸드폰", L_CTX }, { "휴대전화", L_CTX }, { "모바일", L_CTX }, { "직통", L_CTX },
    { "사무실", L_CTX }, { "자택", L_CTX }, { "tel", L_CTX }, { "t.", L_CTX }, { "m.", L_CTX }, { "h.p", L_CTX }, { "hp", L_CTX },
    { "mobile", L_CTX }, { "cell", L_CTX }, { "phone", L_CTX }, { "\xE2\x98\x8E", L_CTX }, { "\xE2\x9C\x86", L_CTX },
    { "팩스", L_FAX }, { "fax", L_FAX }, { "f.", L_FAX },
    { "계좌", L_ACCT }, { "예금주", L_ACCT }, { "은행", L_ACCT }, { "입금", L_ACCT }, { "account", L_ACCT },
    /* WP-2.3b (C35): a number written after the name of a reference is a reference, whatever its shape ("참고 번호 02-2026-1219": a year between area code and serial number) */
    { "참고번호", L_REF }, { "참조번호", L_REF }, { "문서번호", L_REF }, { "관리번호", L_REF }, { "접수번호", L_REF }, { "계약번호", L_REF }, { "증권번호", L_REF }, { "사건번호", L_REF },
    { "일련번호", L_REF }, { "승인번호", L_REF }, { "주문번호", L_REF }, { "신청번호", L_REF }, { "발급번호", L_REF }, { "공문번호", L_REF }, { "처리번호", L_REF }, { "등록번호", L_REF },
    { "ref", L_REF }, { "reference", L_REF }, { "doc no", L_REF }, { "document no", L_REF }, { "case no", L_REF }, { "file no", L_REF }, { "order no", L_REF }, { "serial no", L_REF },
    { "no.", L_REF },
    { NULL, 0 } };

/* Prefixes with their leading zero; the national number after the prefix is a middle group of mmin..mmax digits and four more. */
static const struct { const char *p; int sub; int mmin, mmax; } k_pre[] = {
    { "010", MK_PHONE_MOBILE, 4, 4 }, { "011", MK_PHONE_MOBILE, 3, 4 }, { "016", MK_PHONE_MOBILE, 3, 4 }, { "017", MK_PHONE_MOBILE, 3, 4 },
    { "018", MK_PHONE_MOBILE, 3, 4 }, { "019", MK_PHONE_MOBILE, 3, 4 },
    { "02", MK_PHONE_LANDLINE, 3, 4 }, { "031", MK_PHONE_LANDLINE, 3, 4 }, { "032", MK_PHONE_LANDLINE, 3, 4 }, { "033", MK_PHONE_LANDLINE, 3, 4 },
    { "041", MK_PHONE_LANDLINE, 3, 4 }, { "042", MK_PHONE_LANDLINE, 3, 4 }, { "043", MK_PHONE_LANDLINE, 3, 4 }, { "044", MK_PHONE_LANDLINE, 3, 4 },
    { "051", MK_PHONE_LANDLINE, 3, 4 }, { "052", MK_PHONE_LANDLINE, 3, 4 }, { "053", MK_PHONE_LANDLINE, 3, 4 }, { "054", MK_PHONE_LANDLINE, 3, 4 },
    { "055", MK_PHONE_LANDLINE, 3, 4 }, { "061", MK_PHONE_LANDLINE, 3, 4 }, { "062", MK_PHONE_LANDLINE, 3, 4 }, { "063", MK_PHONE_LANDLINE, 3, 4 },
    { "064", MK_PHONE_LANDLINE, 3, 4 },
    { "070", MK_PHONE_VOIP, 3, 4 },
    { "0502", MK_PHONE_SAFE, 3, 4 }, { "0503", MK_PHONE_SAFE, 3, 4 }, { "0504", MK_PHONE_SAFE, 3, 4 }, { "0505", MK_PHONE_SAFE, 3, 4 },
    { "0506", MK_PHONE_SAFE, 3, 4 }, { "0507", MK_PHONE_SAFE, 3, 4 }, { "0508", MK_PHONE_SAFE, 3, 4 },
    { "080", MK_PHONE_REPRESENTATIVE, 3, 4 },
    { NULL, 0, 0, 0 } };

int mk_phone_prefix(const char *s, int *subtype)
{
    int i;
    for (i = 0; k_pre[i].p; i++) {
        size_t n = strlen(k_pre[i].p);
        if (strncmp(s, k_pre[i].p, n) == 0) { if (subtype) *subtype = k_pre[i].sub; return (int)n; }
    }
    return 0;
}

/* ---- separators and runs ---- */
enum { K_NONE = 0, K_HY, K_WK, K_BL, K_SL, K_DT, K_CE };       /* hyphen (also with a line break), dot or space, bare line break; 1.1: slash, dot with a space, cell gap (cell_at) */

static int sep_at(const mk_pii_stream *st, int p, int *kind)
{
    uint32_t c = AT(p);
    *kind = K_NONE;
    if ((c == '-' || c == '.') && (AT(p + 1) == '-' || AT(p + 1) == '.') && ISD(AT(p + 2))) { *kind = K_WK; return 2; }       /* 1.1: "010--1234--5678", "010.-1234-5678" */
    if (c == '/' || (c == ' ' && AT(p + 1) == '/')) { int q = p + (c == ' ') + 1; *kind = K_SL; return q + (AT(q) == ' ') - p; }
    if ((c == '.' || (c == ' ' && AT(p + 1) == '.')) && AT(p + (c == ' ') + 1) == ' ') { *kind = K_DT; return (c == ' ') + 2; }
    if (c == '-' && AT(p + 1) != ' ') { *kind = K_HY; return AT(p + 1) == MK_TOK_LB ? 2 : 1; }
    if (c == '-') { *kind = K_WK; return 2; }                                               /* "010- 1234" and "010 -1234" (1.0.1) */
    if (c == ' ' && AT(p + 1) == '-') { *kind = K_WK; return AT(p + 2) == ' ' || AT(p + 2) == MK_TOK_LB ? 3 : 2; }      /* "010 - 1234 - 5678" (WP-2.3): the spaced hyphen of 5.3.1 is as common in phone numbers */
    if (c == '.' || c == ' ') { *kind = K_WK; return 1; }
    if (c == MK_TOK_LB) { if (AT(p + 1) == '-') { *kind = K_HY; return 2; } *kind = K_BL; return 1; }
    return 0;
}

/* As sep_at, or the boundary of two cells. */
static int cell_at(const mk_pii_stream *st, int p, int *kind)
{
    if (AT(p) != MK_TOK_GAP) return sep_at(st, p, kind);
    *kind = K_CE;
    return 1;
}

static int run(const mk_pii_stream *st, int p)
{
    int n = 0;
    while (n < 24 && ISD(AT(p + n))) n++;
    return n;
}

/* Index of the prefix at stream position p (digits only; zero: the table's leading 0 is present), or -1; *plen = digits matched. */
static int prefix_at(const mk_pii_stream *st, int p, int zero, int *plen)
{
    int i;
    for (i = 0; k_pre[i].p; i++) {
        const char *s = k_pre[i].p + (zero ? 0 : 1);
        int n = 0;
        while (s[n] && AT(p + n) == (uint32_t)(unsigned char)s[n]) n++;
        if (!s[n] && n > 0) { *plen = n; return i; }
    }
    return -1;
}

/* Does the label `lab` end at stream position e, with only white space inside it ignored? *start gets its first position. */
static int label_ends_at(const mk_pii_stream *st, int e, const char *lab, int *start)
{
    uint32_t b[48], c;
    const char *q = lab;
    int n = 0, m, j = e;
    while ((c = mk_utf8_next(&q)) != 0 && n < 48) if (c != ' ') b[n++] = mk_text_lower(c);
    if (n == 0) return 0;
    for (m = n - 1; m >= 0; m--) {
        while (m < n - 1 && j > 0 && st->cp[j - 1] == ' ') j--;
        if (j <= 0 || st->lc[j - 1] != b[m]) return 0;
        j--;
    }
    if (((b[0] >= 'a' && b[0] <= 'z')) && j > 0 && st->lc[j - 1] >= 'a' && st->lc[j - 1] <= 'z') return 0;      /* a Latin label needs a word boundary before it */
    if (start) *start = j;
    return 1;
}

/* Is the number at stream position i written directly after the name of a reference (WP-2.3b)? Between the label and the number only a colon, a bracket, "제", a cell gap, a line break or white space.
 * "No." counts unless a phone label stands directly before it ("Tel No. 02-123-4567"). */
static int ref_label_before(const mk_pii_stream *st, int i)
{
    int p = i, k, s0;
    while (p > 0 && (st->cp[p - 1] == ' ' || st->cp[p - 1] == ':' || st->cp[p - 1] == '(' || st->cp[p - 1] == 0xC81Cu || st->cp[p - 1] == MK_TOK_GAP || st->cp[p - 1] == MK_TOK_LB)) p--;
    for (k = 0; k_labels[k].text; k++) {
        if (k_labels[k].cls != L_REF || !label_ends_at(st, p, k_labels[k].text, &s0)) continue;
        if (strcmp(k_labels[k].text, "no.") == 0) {
            int q = s0, t;
            while (q > 0 && (st->cp[q - 1] == ' ' || st->cp[q - 1] == MK_TOK_GAP)) q--;
            for (t = 0; k_labels[t].text; t++) if ((k_labels[t].cls == L_CTX || k_labels[t].cls == L_FAX) && label_ends_at(st, q, k_labels[t].text, NULL)) return 0;
        }
        return 1;
    }
    return 0;
}

typedef struct {
    int begin, core_end, end, nat;                      /* nat: where the national digits start (after the country code and "(") */
    int sub, intl, paren, nosep, weak, bare, chain_before, chain_after, ext;
    int plen;                                           /* digits of the prefix after nat */
    int spaced, cells, flags01;                         /* 1.0.2: from parse_spaced; with cell gaps between the digits (and not 010, which says enough); nothing but the digits 0 and 1 */
    int zero;                                           /* 1.1: the national digits begin with their 0 after a country code too ("+82-010-1234-5678") */
    int odd;                                            /* 1.1: marked off by slashes or by dots with a space, or "82)" before it: for a landline that says little */
    int b2, e2;                                         /* 1.1: from parse_broken: the piece in the next line of the cell; core_end is then where the first piece ends */
    int table;                                          /* 1.1: groups in cells of their own: 1 with a hyphen between the last two, 2 without one */
} pcand;

static void note_sep(pcand *pc, int kind)
{
    if (kind == K_WK) pc->weak = 1; else if (kind == K_BL) pc->bare = 1; else if (kind == K_SL || kind == K_DT) pc->weak = pc->odd = 1;
}

/* The 15xx, 16xx, 18xx numbers: "1" [5-8] D2 SEP D4. */
static int parse_rep15(const mk_pii_stream *st, int i, pcand *pc)
{
    int kind, n;
    if (AT(i) != '1' || AT(i + 1) < '5' || AT(i + 1) > '8' || run(st, i) != 4) return 0;
    if ((n = sep_at(st, i + 4, &kind)) == 0 || kind == K_SL || kind == K_DT || run(st, i + 4 + n) != 4) return 0;
    pc->sub = MK_PHONE_REPRESENTATIVE; pc->nat = i; pc->core_end = i + 4 + n + 4;
    note_sep(pc, kind);
    return 1;
}

/* 1.1: the country code at p: "+82", "0082" or "82" (*intl 2, 2, 1). Its length, or 0. */
static int country_at(const mk_pii_stream *st, int p, int *intl)
{
    int n = AT(p) == '+' ? 1 : AT(p) == '0' && AT(p + 1) == '0' ? 2 : 0;
    if (AT(p + n) != '8' || AT(p + n + 1) != '2') return 0;
    *intl = n ? 2 : 1;
    return n + 2;
}

static int parse_core(const mk_pii_stream *st, int i, const mk_pii_cfg *cfg, pcand *pc)
{
    int p = i, kind = K_NONE, n, ix, plen, zero = 1, q, m, e, r, open = AT(i) == '(', k2;
    if ((n = country_at(st, i + open, &pc->intl)) != 0) {
        p += open + n;
        if (AT(p) == ')') { p++; pc->odd = pc->intl == 1 && !open; open = 0; kind = K_WK; }       /* "(+82) 10", "+82) 10"; "82) 10" may also be the 82nd item of a list */
        else if (pc->intl == 1 && (sep_at(st, p, &kind) == 0 || kind == K_SL || kind == K_DT)) { pc->intl = 0; p = i; }
    }
    if (pc->intl) {                                                              /* 82 SEP? ("(0)" SEP?)? */
        zero = 0;
        if ((n = sep_at(st, p, &kind)) != 0) p += n;
        if (AT(p) == '(' && AT(p + 1) == '0' && AT(p + 2) == ')') { p += 3; if ((n = sep_at(st, p, &kind)) != 0) p += n; }
        else if (AT(p) == '(' && !open) { open = 1; p++; }                       /* "+82 (2) 123-4567" */
        if (AT(p) == '0' && (pc->intl == 2 || kind == K_HY)) zero = pc->zero = 1;     /* not "82 010-1234-5678" and "(82) 010-1234-5678", where 82 is a page or an age */
    } else if (open) { pc->paren = 1; p++; }
    pc->nat = p;
    if ((ix = prefix_at(st, p, zero, &plen)) < 0) return 0;
    pc->sub = k_pre[ix].sub; pc->plen = plen;
    if (pc->sub == MK_PHONE_REPRESENTATIVE && (!cfg->phone_rep || pc->intl)) return 0;
    if (!pc->paren && AT(p + plen) == ')') pc->paren = 1;                        /* "02)345-6789", "031) 777-8899", "010)1234-5678": the prefix closed by a lone bracket (WP-2.3 follow-up; 1.0.1: any prefix; 1.1: "+82-2)") */
    if ((pc->paren || open) && (pc->sub == MK_PHONE_REPRESENTATIVE || AT(p + plen) != ')')) return 0;
    p += plen + pc->paren;
    n = pc->paren ? sep_at(st, p, &kind) : cell_at(st, p, &kind);
    if ((n > 0 || pc->paren) && kind < K_SL && (r = run(st, p + n)) >= k_pre[ix].mmin + 4 && r <= k_pre[ix].mmax + 4 && pc->sub != MK_PHONE_SAFE && pc->sub != MK_PHONE_REPRESENTATIVE) {
        note_sep(pc, kind);                                                      /* PREFIX SEP D{7,8}: the last two groups in one ("010-12345678", 1.0.1); no more certain than none at all */
        e = p + n + r;
        pc->nosep = 1;
    } else if (n > 0 || pc->paren) {                                             /* PREFIX SEP D{3,4} SEP D4; 1.1: a slash first ("02/123-4567") or both times, a dot with a space or a cell gap both times ("02. 123-4567" is an item of a list), or a cell gap and a hyphen */
        note_sep(pc, kind);
        q = p + n;
        m = run(st, q);
        if (m < k_pre[ix].mmin || m > k_pre[ix].mmax || (kind == K_CE && AT(q) == '0')) return 0;        /* a cell with "049-6501" is a code: no exchange begins with 0 */
        q += m;
        if ((n = cell_at(st, q, &k2)) == 0) return 0;
        if ((k2 >= K_SL && k2 != kind) || (kind == K_DT && k2 != kind) || (kind == K_CE && k2 != kind && k2 != K_HY)) return 0;
        if (kind == K_CE && k2 == K_CE) { pc->table = 2; pc->weak = 1; } else if (kind == K_CE) pc->table = 1;
        note_sep(pc, k2);
        q += n;
        if (run(st, q) != 4) return 0;
        e = q + 4;
    } else {                                                                     /* PREFIX D{7,8}: no separator at all */
        if (pc->sub == MK_PHONE_SAFE || pc->sub == MK_PHONE_REPRESENTATIVE || pc->intl == 1) return 0;
        r = run(st, p);
        if (r < k_pre[ix].mmin + 4 || r > k_pre[ix].mmax + 4) return 0;
        e = p + r;
        pc->nosep = 1;
    }
    pc->core_end = e;
    return 1;
}

/* An extension after the number: SEP? (내선 | 교환 | ext | x) SEP? D{1,5}. Returns its length, 0 if there is none. 1.1: an x at the start of a line is no extension, and what begins a number of its own
 * is none either: in "+8210-1234-5678", next line "X 010-2345-6789", the second number was lost. */
static int ext_at(const mk_pii_stream *st, int e, const mk_pii_cfg *cfg)
{
    int q = e, kind, n, d, x = 0;
    uint32_t a, b;
    pcand pc;
    if ((n = sep_at(st, q, &kind)) != 0) q += n;
    a = LC(q); b = LC(q + 1);
    if ((a == 0xB0B4 && b == 0xC120) || (a == 0xAD50 && b == 0xD658)) q += 2;
    else if (a == 'e' && b == 'x' && LC(q + 2) == 't') { q += 3; if (AT(q) == '.') q++; }          /* "ext" and "ext." */
    else if (a == 'x' && AT(q - 1) != MK_TOK_LB) { q += 1; x = 1; }
    else return 0;
    if ((n = sep_at(st, q, &kind)) != 0) q += n;
    d = run(st, q);
    if (d < 1 || d > 5 || (x && (AT(q + d) == '-' || AT(q + d) == '.') && ISD(AT(q + d + 1)))) return 0;
    memset(&pc, 0, sizeof pc);
    return parse_core(st, q, cfg, &pc) ? 0 : q + d - e;
}

/* 1.0.2: the letter-spaced number at i: the grammar of parse_core over the text without its white space. That white space has to be explained: it stands between all digits of the
 * number (also as a cell gap, when the spacing is that wide), or the digits stand at an even pitch on the page, or the groups are marked off by hyphens or a bracket, and then it may
 * stand anywhere ("01 0-23 45-6789"). A row of single digits that goes on is a longer chain, unless the next number begins there. last: where the number before ended; alone: do not look at what stands around it. */
static int parse_spaced(const mk_pii_stream *st, int i, const mk_pii_cfg *cfg, int last, int alone, pcand *pc)
{
    mk_pii_compact v;
    mk_pii_stream c;
    int cut, k, plain;
    if (AT(i) != '0' && AT(i) != '8' && AT(i) != '+' && AT(i) != '(') return 0;
    mk_pii_compact_at(st, i, &v);
    if (!v.blanks) return 0;
    memset(&c, 0, sizeof c);
    c.cp = v.cp; c.lc = v.lc;
    for (cut = v.n; cut >= 9; cut--) {                                           /* the longest reading that is a whole number */
        int pairs = 0, blank = 0, cells = 0, nat, next, before, after;
        if (cut < v.n && !v.gap[cut] && ISD(v.cp[cut])) continue;
        memset(pc, 0, sizeof *pc);
        c.n = cut;
        if (!parse_core(&c, 0, cfg, pc) || pc->core_end != cut) continue;
        pc->flags01 = 1;
        for (k = pc->nat; k < cut; k++) if (ISD(v.cp[k]) && v.cp[k] > '1') pc->flags01 = 0;
        for (k = 1; k < cut; k++) if (ISD(v.cp[k]) && ISD(v.cp[k - 1])) { pairs++; blank += v.gap[k] > 0; cells += v.gap[k] == 2; }
        plain = pc->nosep || pc->weak || pc->bare;
        if (blank < pairs && (plain || cells) && !mk_pii_even_pitch(st, &v, pc->nat, cut, pc->nat + pc->plen, cut - 4)) continue;
        nat = pc->nat;
        pc->spaced = 1; pc->weak = plain; pc->cells = cells > 0 && !(pc->plen == 3 && v.cp[nat + 1] == '1' && v.cp[nat + 2] == '0');
        pc->begin = i; pc->nat = v.at[nat]; pc->core_end = v.at[cut - 1] + 1;
        if (alone) return 1;
        next = pc->core_end;
        before = v.gap[nat + 1] && last != i - 1 ? mk_pii_row_beside(st, &v, 0, cut, -1) : 0;
        after = v.gap[cut - 1] ? mk_pii_row_beside(st, &v, 0, cut, 1) : 0;
        if (after) {
            pcand x;
            memset(&x, 0, sizeof x);
            if (parse_core(st, next + 1, cfg, &x) || parse_spaced(st, next + 1, cfg, -1, 1, &x)) after = 0;
        }
        if (plain && (before > (cells > 0) || after > (cells > 0))) return 0;    /* with one digit to a cell, one more may be a column of its own */
        pc->chain_before = before > 0; pc->chain_after = after > 0;
        return 1;
    }
    return 0;
}

/* 1.1: the number that is broken at the edge of its cell ("010-1234-" and below it "5678"), with hyphens only. A break inside a group of a landline is less certain. */
static int parse_broken(const mk_pii_stream *st, int i, const mk_pii_cfg *cfg, pcand *pc)
{
    mk_pii_compact v;
    mk_pii_stream c;
    int cut, e;
    if ((AT(i) != '0' && AT(i) != '8' && AT(i) != '+' && AT(i) != '(') || (cut = mk_pii_wrapped(st, i, &v)) == 0) return 0;
    memset(&c, 0, sizeof c);
    c.cp = v.cp; c.lc = v.lc; c.n = v.n;
    memset(pc, 0, sizeof *pc);
    if (!parse_core(&c, 0, cfg, pc) || (e = pc->core_end) <= cut || pc->weak || pc->nosep) return 0;
    if (e + 1 < v.n && !ISD(v.cp[e]) && ISD(v.cp[e + 1])) return 0;
    if (ISD(v.cp[cut - 1]) && ISD(v.cp[cut])) pc->odd = 1;
    pc->begin = i; pc->nat = v.at[pc->nat]; pc->core_end = v.at[cut - 1] + 1;
    pc->b2 = v.at[cut]; pc->e2 = v.at[e - 1] + 1;
    return 1;
}

/* An extension after a letter-spaced number: as ext_at, with a space between any two characters. */
static int ext_spaced(const mk_pii_stream *st, int e)
{
    static const uint32_t word[4][4] = { { 0xB0B4, 0xC120, 0, 0 }, { 0xAD50, 0xD658, 0, 0 }, { 'e', 'x', 't', 0 }, { 'x', 0, 0, 0 } };
    int w, k, q, d;
    for (w = 0; w < 4; w++) {
        for (q = e, k = 0; word[w][k]; k++) { if (AT(q) == ' ') q++; if (LC(q) != word[w][k]) break; q++; }
        if (word[w][k]) continue;
        if (AT(q) == ' ') q++;
        if (AT(q) == '.' || AT(q) == '-') { q++; if (AT(q) == ' ') q++; }
        for (d = 0; ISD(AT(q)) && d < 6; d++) { q++; if (AT(q) == ' ' && ISD(AT(q + 1))) q++; }
        if (w == 3 && (AT(q) == '-' || (AT(q) == ' ' && AT(q + 1) == '-'))) return 0;                 /* 1.1: "x 0 1 0 - 1 2 3 4": the next number */
        return d >= 1 && d <= 5 ? q - e : 0;
    }
    return 0;
}

/* 1.0.2: "02 010-2345-6789", the second number of a list and a mobile number, begins like a landline. Is there a better number that begins inside the candidate and goes on after it? */
static int better_inside(const mk_pii_stream *st, const mk_pii_cfg *cfg, const pcand *pc)
{
    int j, second = pc->nat + pc->plen;                                          /* where the second group starts: that of a real number never does with 0 */
    while (!pc->spaced && second < pc->core_end && !ISD(AT(second))) second++;
    for (j = pc->begin + 1; j < pc->core_end; j++) {
        pcand x;
        uint32_t a = AT(j), b = AT(j - 1);
        if (!(ISD(a) || a == '+' || a == '(') || ISD(b) || ((b == '-' || b == '.') && ISD(AT(j - 2)))) continue;
        memset(&x, 0, sizeof x);
        if (!parse_core(st, j, cfg, &x) || x.nosep || x.core_end <= pc->core_end || ISD(AT(x.core_end))) continue;
        if ((x.sub == MK_PHONE_MOBILE || !x.weak || (!pc->spaced && j == second && a == '0')) && !((AT(x.core_end) == '-' || AT(x.core_end) == '.') && ISD(AT(x.core_end + 1)))) return 1;
    }
    return 0;
}

int mk_pii_phone_scan(const mk_pii_stream *st, const mk_pii_cfg *cfg, mk_pii_ml *out)
{
    int i, found = 0, last = -1;                                                 /* last: where the number before ended */
    for (i = 0; i < st->n; i++) {
        pcand pc;
        mk_pii_ctx cx;
        mk_pii_m *m;
        uint32_t c = st->cp[i];
        int n, lvl, ctx, k, nn = 0, ref;
        if (!(ISD(c) || c == '+' || c == '(') || (i > 0 && ISD(st->cp[i - 1]))) continue;
        memset(&pc, 0, sizeof pc);
        pc.begin = i;
        if (!parse_core(st, i, cfg, &pc)) {
            memset(&pc, 0, sizeof pc);
            pc.begin = i;
            if (!(cfg->phone_rep && parse_rep15(st, i, &pc)) && !parse_spaced(st, i, cfg, last, 0, &pc) && !parse_broken(st, i, cfg, &pc)) continue;
        }
        if (pc.odd && pc.bare) continue;                                         /* "02/1234" and a figure at the start of the next line */
        if (pc.table && !(st->cp[pc.nat + 1] == '1' && st->cp[pc.nat + 2] == '0')) {      /* cells: "02 | 123 | 4567" is also the second month and two figures; the cell before has to say what it is */
            const char *own[4];
            if (!(mk_pii_owner(st, i, k_labels, own) & (L_CTX | L_FAX))) continue;
        }
        n = pc.e2 ? 0 : pc.spaced ? ext_spaced(st, pc.core_end) : ext_at(st, pc.core_end, cfg);
        pc.ext = n > 0;
        pc.end = pc.core_end + n;
        if (ISD(AT(pc.end))) continue;
        c = i > 0 ? AT(i - 1) : 0;
        pc.chain_before |= (c == '-' || c == '.' || (pc.odd && c == '/')) && ISD(AT(i - 2));
        if (pc.odd && c == '/' && (AT(pc.end) == '/' || (AT(pc.end) == '.' && LC(pc.end + 1) >= 'a' && LC(pc.end + 1) <= 'z'))) continue;        /* 1.1: a path, "img/010/1234/5678.png" */
        pc.chain_after |= !pc.ext && (AT(pc.end) == '-' || AT(pc.end) == '.') && ISD(AT(pc.end + 1));
        if ((pc.weak || pc.spaced || pc.chain_after) && better_inside(st, cfg, &pc)) continue;
        mk_pii_context(st, i, k_labels, &cx);
        ctx = (cx.classes & (L_CTX | L_FAX)) != 0 || pc.intl == 2;               /* an explicit +82 is as strong as a label (decision 0002) */
        /* confidence table of design 5.3.2 */
        if (pc.sub == MK_PHONE_REPRESENTATIVE) lvl = 2;
        else if (pc.nosep) lvl = pc.sub == MK_PHONE_MOBILE ? (ctx ? 3 : 2) : (ctx ? 2 : 1);
        else if (pc.paren || !pc.weak) lvl = 3;
        else lvl = ctx ? 3 : 2;
        if (pc.spaced && pc.nosep && !ctx) {                                     /* without a mark or a label */
            if (pc.flags01) continue;                                            /* a row of flags */
            if (pc.cells) lvl = 1;                                               /* a row of a table */
        }
        if (pc.odd && pc.sub != MK_PHONE_MOBILE && !ctx) lvl = 1;
        if (pc.table) lvl = pc.table == 1 && pc.sub == MK_PHONE_MOBILE ? 2 : 1;                      /* "010 | 1234-5678" says enough, without the hyphen it does not */
        if (pc.bare) lvl--;
        if (pc.intl == 1) lvl--;
        if (cx.classes & L_ACCT) lvl--;
        if (lvl < 1) lvl = 1;
        if (pc.chain_before || pc.chain_after) lvl = 1;
        ref = !pc.nosep && pc.sub != MK_PHONE_MOBILE && ref_label_before(st, i);       /* a landline-shaped number directly after the name of a reference: unchecked; a mobile number is left alone */
        if (ref) lvl = 1;
        if (!(m = mk_pii_ml_add(out))) return found;
        found++;
        m->type = MK_PII_PHONE; m->subtype = pc.sub; m->conf = (mk_conf)lvl; m->checked = lvl >= 2;
        m->begin = pc.begin; m->end = pc.end; m->mb = pc.begin; m->me = cfg->phone_ext ? pc.end : pc.core_end;
        m->b2 = m->mb2 = pc.b2; m->e2 = m->me2 = pc.e2;
        if (pc.chain_before || pc.chain_after) m->tags |= MK_TAG_LONG_CHAIN;
        if (cx.classes & L_ACCT) m->tags |= MK_TAG_ACCOUNT_MAYBE;
        if (ref) m->tags |= MK_TAG_REFERENCE;
        if (cx.nearest_cls == L_FAX && (pc.sub == MK_PHONE_LANDLINE || pc.sub == MK_PHONE_VOIP)) {      /* decision 0002: subtype fax, kind as a tag */
            m->tags |= pc.sub == MK_PHONE_LANDLINE ? MK_TAG_LANDLINE : MK_TAG_VOIP;
            m->subtype = MK_PHONE_FAX;
        }
        m->label = (cx.classes & L_ACCT) ? cx.label[2] : cx.nearest;
        m->rule = pc.sub == MK_PHONE_REPRESENTATIVE ? "phone.representative" : pc.nosep ? "phone.nosep" : pc.paren ? "phone.paren" :
                  pc.intl == 2 ? "phone.intl" : pc.spaced ? "phone.spaced" : pc.weak ? "phone.weak" : "phone.hyphen";
        m->score = 0.3f * (float)lvl + (ctx ? 0.03f : 0.0f);
        if (pc.intl && !pc.zero) m->norm[nn++] = '0';
        for (k = pc.nat; k < pc.core_end && nn < (int)sizeof m->norm - 1; k++) if (ISD(st->cp[k])) m->norm[nn++] = (char)st->cp[k];
        for (k = pc.nat > pc.b2 ? pc.nat : pc.b2; k < pc.e2 && nn < (int)sizeof m->norm - 1; k++) if (ISD(st->cp[k])) m->norm[nn++] = (char)st->cp[k];
        m->norm[nn] = '\0';
        last = pc.end;
        i = pc.end - 1;
    }
    return found;
}
