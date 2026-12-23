/* mk_pii_read.c (1.1): numbers that a reader of pictures got nearly right.
 *
 * The matchers of mk_pii_rrn.c and mk_pii_phone.c take a number whole or not at all, which is right for typed text. A reader of scans drops a digit, adds one from the next column, or takes a
 * smudge for a letter ("010-1234-00072", "820605-2510:13", "010-7952-57:do"), and the number is still there for everyone to see. This looks, in text that was read from a picture and nowhere else, for
 * what begins like a number of a person and goes on nearly like one:
 *
 *   mobile number     010, 011, 016 to 019, a hyphen (or a mark that a hyphen is misread as), then 7 to 10 digits of which at most two may be other signs; or four digits between two hyphens and
 *                     anything unreadable after them. A second group of one, two or six digits is an account number's ("011-12-345678").
 *   주민등록번호         a date, a hyphen, 1 to 8, then five to nine more digits of which at most two may be other signs; or the whole shape with a day or month that does not exist. Longer digit runs before
 *                     the hyphen count by their last six (a row number, or the column before), but not a date with its century, nor what follows a Latin letter. Four or five digits after the hyphen with a stray mark at the end of the cell: Low.
 *
 * What the strict matchers found is left alone. Every finding carries the tag MK_TAG_MISREAD: its digits are not to be relied on, only its place. Medium where the shape can hardly be anything
 * else or a label says so, otherwise Low (a date and a serial number of six digits). A number that goes on in further groups is something else. Characters that are missing are counted (short_by), so that the mark can reach over the ink that was not read. */
#include <string.h>

#include "mk_pii.h"

#define AT(i) ((i) >= 0 && (i) < st->n ? st->cp[i] : 0u)
#define ISD(c) ((c) >= '0' && (c) <= '9')

enum { L_CTX = 1, L_ACCT = 2, L_OTHER = 4 };
static const mk_pii_label k_phone[] = { { "전화", L_CTX }, { "연락처", L_CTX }, { "휴대폰", L_CTX }, { "핸드폰", L_CTX }, { "휴대전화", L_CTX }, { "모바일", L_CTX }, { "mobile", L_CTX }, { "phone", L_CTX },
    { "tel", L_CTX }, { "h.p", L_CTX }, { "hp", L_CTX }, { "계좌", L_ACCT }, { "예금주", L_ACCT }, { "은행", L_ACCT }, { "입금", L_ACCT }, { "account", L_ACCT }, { NULL, 0 } };
static const mk_pii_label k_rrn[] = { { "주민등록번호", L_CTX }, { "주민번호", L_CTX }, { "외국인등록번호", L_CTX }, { "resident registration", L_CTX }, { "rrn", L_CTX },
    { "법인등록번호", L_OTHER }, { "법인번호", L_OTHER }, { "등기번호", L_OTHER }, { "문서번호", L_OTHER }, { "관리번호", L_OTHER }, { "접수번호", L_OTHER }, { "계약번호", L_OTHER }, { "증권번호", L_OTHER },
    { "사건번호", L_OTHER }, { "일련번호", L_OTHER }, { "주문번호", L_OTHER }, { "승인번호", L_OTHER }, { "계좌번호", L_OTHER }, { NULL, 0 } };

enum { C_END, C_DIGIT, C_MARK, C_STAR, C_OTHER };

/* What the character may be in a number, and the digit it looks like (0: none). */
static int look(uint32_t c, char *d)
{
    static const char from[] = "OoQDlI|i!][ZzSs$Bb&gq", to[] = "000011111112255586899";
    const char *p;
    *d = 0;
    if (ISD(c)) { *d = (char)c; return C_DIGIT; }
    if (c == '-' || c == '+' || c == '.' || c == ',' || c == ':' || c == ';' || c == '_' || c == '~' || c == '=' || c == '\'' || c == '"' || c == '`') return C_MARK;
    if (c == '*' || c == 'x' || c == 'X' || c == '#' || c == 0x25CF || c == 0x25CB || c == 0x25A0) return C_STAR;
    if (c == '@' || c <= ' ' || MK_IS_TOKEN(c) || (c >= 0x1100 && c <= 0x11FF) || (c >= 0x3131 && c <= 0x318E) || (c >= 0xAC00 && c <= 0xD7A3)) return C_END;
    if (c < 0x80 && (p = strchr(from, (int)c)) != NULL) *d = to[p - from];
    return C_OTHER;
}

/* a hyphen, or what a reader takes one for */
static int dash(uint32_t c) { return c == '-' || c == '~' || c == '=' || c == '_' || c == '+'; }

/* 01x at p, the first of them perhaps a letter that looks like it: 1, and the three digits */
static int mobile_at(const mk_pii_stream *st, int p, char d[4])
{
    int k, odd = 0;
    for (k = 0; k < 3; k++) { int t = look(AT(p + k), &d[k]); if (!d[k] || (t != C_DIGIT && ++odd > 1)) return 0; }
    d[3] = '\0';
    return d[0] == '0' && d[1] == '1' && (d[2] == '0' || d[2] == '1' || (d[2] >= '6' && d[2] <= '9'));
}

typedef struct { int n, nd, odd, star, end, first, marks, hyphens; char d[24]; } body;      /* signs, digits among them, other signs, asterisks and the like, the position after the last sign, signs before the first hyphen or what it is misread as, marks and hyphens before the last sign */

/* The signs from p on that can be the rest of a number of `want` signs: marks between them, a space only beside a mark; further digits that stand against it as well, up to three. */
static void rest(const mk_pii_stream *st, int p, int want, body *b)
{
    int marks = 0, hy = 0, q = p;
    memset(b, 0, sizeof *b);
    b->end = p; b->first = -1;
    for (; q < p + 40; q++) {
        char d, x[4];
        uint32_t c = AT(q);
        int k = look(c, &d);
        if (c == ' ') { char e; if (look(AT(q - 1), &e) == C_MARK || look(AT(q + 1), &e) == C_MARK) continue; break; }
        if (k == C_END) break;
        if (k == C_MARK) { if (b->n >= want) break; if (b->first < 0 && (dash(c) || c == ':')) b->first = b->n; marks++; hy += c == '-'; continue; }
        if (b->n >= want) {
            if (k != C_DIGIT || marks != b->marks) break;
            if (b->n == want && ISD(AT(q + 2)) && mobile_at(st, q, x) && (AT(q + 3) == '-')) break;     /* the next column, a telephone number, stands against this one */
            if (b->n == want + 3) { b->n++; break; }                                /* longer than a slip of the reader: something else */
        }
        b->n++; b->marks = marks; b->hyphens = hy; b->end = q + 1;
        if (k == C_DIGIT) b->nd++; else if (k == C_STAR) b->star++; else b->odd++;
        if (d && b->nd + b->odd <= 20) { size_t m = strlen(b->d); b->d[m] = d; b->d[m + 1] = '\0'; }
    }
    if (b->first < 0) b->first = b->n;
}

/* A number that goes on in another group is a longer one: an account, a document, an invoice ("20250217-81054756-93012130"). */
static int goes_on(const mk_pii_stream *st, int e) { uint32_t c = AT(e); return dash(c) && ISD(AT(e + 1)); }
static int comes_from(const mk_pii_stream *st, int b) { uint32_t c = AT(b - 1); return dash(c) && ISD(AT(b - 2)); }

static int taken(const mk_pii_ml *l, int from, int b, int e)
{
    int i;
    for (i = from; i < l->n; i++) if (l->a[i].type != MK_PII_NAME && l->a[i].begin < e && l->a[i].end > b) return 1;
    return 0;
}

static mk_pii_m *put(mk_pii_ml *out, int type, int sub, int lvl, int b, int e, const char *rule, const char *label, int ctx)
{
    mk_pii_m *m = mk_pii_ml_add(out);
    if (!m) return NULL;
    m->type = (mk_pii_type)type; m->subtype = sub; m->conf = (mk_conf)lvl; m->checked = lvl >= 2; m->tags = MK_TAG_MISREAD;
    m->begin = m->mb = b; m->end = m->me = e; m->rule = rule; m->label = label;
    m->score = 0.3f * (float)lvl - 0.05f + (ctx ? 0.03f : 0.0f);
    return m;
}

static int phone(const mk_pii_stream *st, int i, int run0, int from, mk_pii_ml *out)
{
    char pre[4], e;
    body b;
    mk_pii_ctx cx;
    mk_pii_m *m;
    int p = i + 3, ctx, half, lvl;
    if (!mobile_at(st, i, pre) || (run0 < i && (i - run0 < 3 || AT(p) != '-' || !ISD(AT(i))))) return 0;
    if (AT(p) == ' ') p++;
    if (look(AT(p), &e) != C_MARK) return 0;
    while (look(AT(p), &e) == C_MARK || AT(p) == ' ') p++;
    if (!ISD(AT(p)) || AT(p) == '0') return 0;
    rest(st, p, 8, &b);
    half = b.first == 4 && AT(p - 1) == '-' && ISD(AT(p + 1)) && ISD(AT(p + 2)) && ISD(AT(p + 3)) && AT(p + 4) == '-';      /* "010-3568-" and something */
    if (b.star > 1 || b.n > 11 || b.first < 3 || b.first == 6 || (b.first > 6 && b.marks > 0) || b.hyphens > 1 || goes_on(st, b.end) || comes_from(st, i)) return 0;
    if (!(b.n >= 7 && b.nd >= 6 && b.odd + b.star <= 2) && !half) return 0;
    if (b.n < 4) return 0;
    if (b.n == 4) b.end = p + 5;
    if (taken(out, from, i, b.end)) return 0;
    mk_pii_context(st, i, k_phone, &cx);
    ctx = (cx.classes & L_CTX) != 0;
    lvl = (cx.classes & L_ACCT) && !ctx ? 1 : 2;
    if (!(m = put(out, MK_PII_PHONE, MK_PHONE_MOBILE, lvl, i, b.end, "phone.misread", ctx ? cx.label[0] : NULL, ctx))) return 0;
    m->short_by = b.n < 8 ? 8 - b.n : 0;
    strcpy(m->norm, pre); strcat(m->norm, b.d);
    return 1;
}

/* the day at p: six digits, the last perhaps a sign that looks like one */
static int day_at(const mk_pii_stream *st, int p, char d[8], int *mm, int *dd)
{
    int k;
    for (k = 0; k < 6; k++) if (look(AT(p + k), &d[k]) != C_DIGIT && (k < 5 || !d[k])) return 0;
    d[6] = '\0';
    *mm = (d[2] - '0') * 10 + d[3] - '0'; *dd = (d[4] - '0') * 10 + d[5] - '0';
    return 1;
}

static int resident(const mk_pii_stream *st, const mk_pii_cfg *cfg, int run0, int run1, int from, mk_pii_ml *out)
{
    char d[8], e, w[16];
    body b;
    mk_pii_ctx cx;
    mk_pii_m *m;
    const char *own[4];
    unsigned owner;
    int i = run1 - 6, p = run1, g, gp, mm, dd, ok, ctx, lvl, whole, century, broken = 0;
    if (run1 - run0 < 6 || !day_at(st, i, d, &mm, &dd)) return 0;
    if (run1 - run0 >= 8 && ((AT(i - 2) == '1' && AT(i - 1) == '9') || (AT(i - 2) == '2' && AT(i - 1) == '0'))) return 0;          /* "20250217-": a date with its century begins the numbers of documents */
    if ((AT(run0 - 1) >= 'A' && AT(run0 - 1) <= 'Z') || (AT(run0 - 1) >= 'a' && AT(run0 - 1) <= 'z')) return 0;                    /* "SN452907-8454748" */
    if (AT(p) == ' ') p++;
    if (AT(p) != '-') return 0;
    while (look(AT(p), &e) == C_MARK || AT(p) == ' ') p++;
    gp = p;
    if (AT(p) < '1' || AT(p) > '8') return 0;
    g = (int)AT(p) - '0';
    rest(st, p, 7, &b);
    ok = mk_rrn_date_ok(mm, dd);
    if (ok && (b.n == 4 || b.n == 5) && b.nd == b.n && !b.hyphens && look(AT(b.end), &e) == C_MARK && AT(b.end) != '-') broken = 1;          /* "820605-2510:" and the end of the cell */
    else if (b.star > 1 || b.n > 10 || b.n < 6 || b.nd < 5 || b.odd + b.star > 2 || b.hyphens) return 0;
    whole = b.n >= 7 && b.first >= 7;
    if (!ok && (!whole || b.odd + b.star > 0 || b.n > 7 || !(mk_rrn_date_ok(mm, 1) || (dd >= 1 && dd <= 31)))) return 0;
    if (broken) b.end++;
    if (taken(out, from, i, b.end) || goes_on(st, b.end) || comes_from(st, run0)) return 0;
    mk_pii_context(st, i, k_rrn, &cx);
    owner = mk_pii_owner(st, i, k_rrn, own);
    ctx = (cx.classes & L_CTX) != 0;
    if (!ctx && (broken || (b.nd == 6 && b.n == 6)) && (d[0] < '3' || g > 4)) return 0;            /* "240315-323456": a date and a serial number of six digits; before 1930 or since 2000 nobody can tell */
    century = g == 1 || g == 2 || g == 5 || g == 6 ? 1900 : 2000;
    memcpy(w, d, 6); memcpy(w + 6, b.d, 7); w[13] = '\0';
    lvl = ctx ? 2 : 1;
    if (ok && whole && (b.odd + b.star > 0 || b.n <= 8 || b.d[7] == '0' || (strlen(b.d) >= 7 && mk_rrn_check_ok(w, g >= 5)))) lvl = 2;
    if (ok && b.n < 7 && b.odd > 0) lvl = 2;
    if (!ok && g <= 4) lvl = 2;                                                      /* the whole shape and nothing beside it: a digit of the date was misread */
    if (ok && mk_rrn_implausible(century, (d[0] - '0') * 10 + d[1] - '0', mm, dd, cfg->year, cfg->month, cfg->day)) lvl--;
    if ((owner & L_OTHER) && !(owner & L_CTX)) lvl--;
    if (lvl < 1) lvl = 1;
    if (!ok && run1 - run0 == 7) i = run0;                                          /* a digit too many in the date */
    if (!(m = put(out, MK_PII_RRN, g >= 5 ? MK_RRN_SUB_FRN : MK_RRN_SUB_RRN, lvl, i, b.end, "rrn.misread", ctx ? cx.label[0] : NULL, ctx))) return 0;
    if (cfg->rrn_mask == MK_RRN_BACK6) m->mb = gp + 1; else if (cfg->rrn_mask == MK_RRN_BACK7) m->mb = gp;
    m->short_by = b.n < 7 ? 7 - b.n : 0;
    strcpy(m->norm, d); strcat(m->norm, b.d);
    return 1;
}

int mk_pii_read_scan(const mk_pii_stream *st, const mk_pii_cfg *cfg, unsigned types, int from, mk_pii_ml *out)
{
    int i, j, k, n = 0;
    for (i = 0; i < st->n; i = j) {                                                  /* by runs of digits; a run may begin with a letter that looks like one ("O10-") */
        char d[4];
        int b = i;
        j = i + 1;
        if (!ISD(st->cp[i])) {
            if ((types & (1u << MK_PII_PHONE)) && (st->cp[i] == 'O' || st->cp[i] == 'o') && look(AT(i - 1), &d[0]) != C_OTHER && mobile_at(st, i, d)) n += phone(st, i, i, from, out);
            continue;
        }
        while (j < st->n && ISD(st->cp[j])) j++;
        if (types & (1u << MK_PII_RRN)) n += resident(st, cfg, b, j - b == 5 && !ISD(AT(j)) && AT(j + 1) == '-' && look(AT(j), &d[0]) == C_OTHER && d[0] ? j + 1 : j, from, out);
        if (types & (1u << MK_PII_PHONE)) for (k = b; k + 1 < j; k = k == b && j - 3 > b ? j - 3 : j) n += phone(st, k, b, from, out);     /* at the start of the run, or its last three */
    }
    return n;
}
