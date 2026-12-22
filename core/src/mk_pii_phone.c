/* mk_pii_phone.c: Korean phone numbers (design 5.3.2, WP-1.4).
 *
 * The grammar of 5.3.2 as code, over the normalised stream: mobile (010, 011, 016 to 019), landline (the area codes of the design),
 * 070, 안심번호 (0502 to 0508), the +82 / 0082 / 82 forms with an optional "(0)", the bracketed prefix "(02) 123-4567" and "010)1234-5678"
 * (1.0.1: any prefix), numbers without separators or with one after the prefix only ("010-12345678", 1.0.1), and an extension ("내선 123", "ext 12", "x12", "교환 5"). Representative numbers (15xx, 16xx, 18xx, 080) are found only
 * with cfg->phone_rep. Every candidate starts at the first digit of a digit run (or at "+" or "("), and each group is a maximal digit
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
enum { K_NONE = 0, K_HY, K_WK, K_BL };                /* hyphen (also with a line break), dot or space, bare line break */

static int sep_at(const mk_pii_stream *st, int p, int *kind)
{
    uint32_t c = AT(p);
    *kind = K_NONE;
    if (c == '-' && AT(p + 1) != ' ') { *kind = K_HY; return AT(p + 1) == MK_TOK_LB ? 2 : 1; }
    if (c == '-') { *kind = K_WK; return 2; }                                               /* "010- 1234" and "010 -1234" (1.0.1) */
    if (c == ' ' && AT(p + 1) == '-') { *kind = K_WK; return AT(p + 2) == ' ' || AT(p + 2) == MK_TOK_LB ? 3 : 2; }      /* "010 - 1234 - 5678" (WP-2.3): the spaced hyphen of 5.3.1 is as common in phone numbers */
    if (c == '.' || c == ' ') { *kind = K_WK; return 1; }
    if (c == MK_TOK_LB) { if (AT(p + 1) == '-') { *kind = K_HY; return 2; } *kind = K_BL; return 1; }
    return 0;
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

/* An extension after the number: SEP? (내선 | 교환 | ext | x) SEP? D{1,5}. Returns its length, 0 if there is none. */
static int ext_at(const mk_pii_stream *st, int e)
{
    int q = e, kind, n, d;
    uint32_t a, b;
    if ((n = sep_at(st, q, &kind)) != 0) q += n;
    a = LC(q); b = LC(q + 1);
    if ((a == 0xB0B4 && b == 0xC120) || (a == 0xAD50 && b == 0xD658)) q += 2;
    else if (a == 'e' && b == 'x' && LC(q + 2) == 't') { q += 3; if (AT(q) == '.') q++; }          /* "ext" and "ext." */
    else if (a == 'x') q += 1;
    else return 0;
    if ((n = sep_at(st, q, &kind)) != 0) q += n;
    d = run(st, q);
    if (d < 1 || d > 5) return 0;
    return q + d - e;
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
} pcand;

static void note_sep(pcand *pc, int kind) { if (kind == K_WK) pc->weak = 1; else if (kind == K_BL) pc->bare = 1; }

/* The 15xx, 16xx, 18xx numbers: "1" [5-8] D2 SEP D4. */
static int parse_rep15(const mk_pii_stream *st, int i, pcand *pc)
{
    int kind, n;
    if (AT(i) != '1' || AT(i + 1) < '5' || AT(i + 1) > '8' || run(st, i) != 4) return 0;
    if ((n = sep_at(st, i + 4, &kind)) == 0 || run(st, i + 4 + n) != 4) return 0;
    pc->sub = MK_PHONE_REPRESENTATIVE; pc->nat = i; pc->core_end = i + 4 + n + 4;
    note_sep(pc, kind);
    return 1;
}

static int parse_core(const mk_pii_stream *st, int i, const mk_pii_cfg *cfg, pcand *pc)
{
    int p = i, kind, n, ix, plen, zero = 1, q, m, e, r;
    if (AT(p) == '+' && AT(p + 1) == '8' && AT(p + 2) == '2') { pc->intl = 2; p += 3; }
    else if (AT(p) == '0' && AT(p + 1) == '0' && AT(p + 2) == '8' && AT(p + 3) == '2') { pc->intl = 2; p += 4; }
    else if (AT(p) == '8' && AT(p + 1) == '2' && sep_at(st, p + 2, &kind) > 0) { pc->intl = 1; p += 2; }
    if (pc->intl) {                                                              /* 82 SEP? ("(0)" SEP?)? */
        zero = 0;
        if ((n = sep_at(st, p, &kind)) != 0) p += n;
        if (AT(p) == '(' && AT(p + 1) == '0' && AT(p + 2) == ')') { p += 3; if ((n = sep_at(st, p, &kind)) != 0) p += n; }
    } else if (AT(p) == '(') { pc->paren = 1; p++; }
    pc->nat = p;
    if ((ix = prefix_at(st, p, zero, &plen)) < 0) return 0;
    pc->sub = k_pre[ix].sub;
    if (pc->sub == MK_PHONE_REPRESENTATIVE && (!cfg->phone_rep || pc->intl)) return 0;
    if (!pc->paren && !pc->intl && AT(p + plen) == ')') pc->paren = 1;           /* "02)345-6789", "031) 777-8899", "010)1234-5678": the prefix closed by a lone bracket (WP-2.3 follow-up; 1.0.1: any prefix) */
    if (pc->paren && (pc->sub == MK_PHONE_REPRESENTATIVE || AT(p + plen) != ')')) return 0;
    p += plen + pc->paren;
    n = sep_at(st, p, &kind);
    if ((n > 0 || pc->paren) && (r = run(st, p + n)) >= k_pre[ix].mmin + 4 && r <= k_pre[ix].mmax + 4 && pc->sub != MK_PHONE_SAFE && pc->sub != MK_PHONE_REPRESENTATIVE) {
        note_sep(pc, kind);                                                      /* PREFIX SEP D{7,8}: the last two groups in one ("010-12345678", 1.0.1); no more certain than none at all */
        e = p + n + r;
        pc->nosep = 1;
    } else if (n > 0 || pc->paren) {                                             /* PREFIX SEP D{3,4} SEP D4 */
        int k2;
        if (n == 0 && !pc->paren) return 0;
        note_sep(pc, kind);
        q = p + n;
        m = run(st, q);
        if (m < k_pre[ix].mmin || m > k_pre[ix].mmax) return 0;
        q += m;
        if ((n = sep_at(st, q, &k2)) == 0) return 0;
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

int mk_pii_phone_scan(const mk_pii_stream *st, const mk_pii_cfg *cfg, mk_pii_ml *out)
{
    int i, found = 0;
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
            if (!cfg->phone_rep || !parse_rep15(st, i, &pc)) continue;
        }
        n = ext_at(st, pc.core_end);
        pc.ext = n > 0;
        pc.end = pc.core_end + n;
        if (ISD(AT(pc.end))) continue;
        c = i > 0 ? AT(i - 1) : 0;
        pc.chain_before = (c == '-' || c == '.') && ISD(AT(i - 2));
        pc.chain_after = !pc.ext && (AT(pc.end) == '-' || AT(pc.end) == '.') && ISD(AT(pc.end + 1));
        mk_pii_context(st, i, k_labels, &cx);
        ctx = (cx.classes & (L_CTX | L_FAX)) != 0 || pc.intl == 2;               /* an explicit +82 is as strong as a label (decision 0002) */
        /* confidence table of design 5.3.2 */
        if (pc.sub == MK_PHONE_REPRESENTATIVE) lvl = 2;
        else if (pc.nosep) lvl = pc.sub == MK_PHONE_MOBILE ? (ctx ? 3 : 2) : (ctx ? 2 : 1);
        else if (pc.paren || !pc.weak) lvl = 3;
        else lvl = ctx ? 3 : 2;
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
        if (pc.chain_before || pc.chain_after) m->tags |= MK_TAG_LONG_CHAIN;
        if (cx.classes & L_ACCT) m->tags |= MK_TAG_ACCOUNT_MAYBE;
        if (ref) m->tags |= MK_TAG_REFERENCE;
        if (cx.nearest_cls == L_FAX && (pc.sub == MK_PHONE_LANDLINE || pc.sub == MK_PHONE_VOIP)) {      /* decision 0002: subtype fax, kind as a tag */
            m->tags |= pc.sub == MK_PHONE_LANDLINE ? MK_TAG_LANDLINE : MK_TAG_VOIP;
            m->subtype = MK_PHONE_FAX;
        }
        m->label = (cx.classes & L_ACCT) ? cx.label[2] : cx.nearest;
        m->rule = pc.sub == MK_PHONE_REPRESENTATIVE ? "phone.representative" : pc.nosep ? "phone.nosep" : pc.paren ? "phone.paren" :
                  pc.intl == 2 ? "phone.intl" : pc.weak ? "phone.weak" : "phone.hyphen";
        m->score = 0.3f * (float)lvl + (ctx ? 0.03f : 0.0f);
        if (pc.intl) m->norm[nn++] = '0';
        for (k = pc.nat; k < pc.core_end && nn < (int)sizeof m->norm - 1; k++) if (ISD(st->cp[k])) m->norm[nn++] = (char)st->cp[k];
        m->norm[nn] = '\0';
        i = pc.end - 1;
    }
    return found;
}
