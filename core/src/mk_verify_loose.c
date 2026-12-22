/* mk_verify_loose.c: V11, the second search of the saved file (1.0.1).
 *
 * V2, V3 and V8 look for the strings that were chosen, so they prove that what the search found is gone. A number that the search did not recognise is not among them, and the result would still
 * say "0 remaining". V11 reads the saved file once more for anything that looks like a number of a type the person searched for, by rules that are looser than the matchers' and share no code
 * with them (mk_pii_rrn.c, mk_pii_phone.c): two mistakes have to meet before a number is missed by both. What it finds is a question to the person, not a proof, so it warns and never fails.
 *
 * Resident registration number: six digits that are a date, then up to four marks, spaces, cell gaps or line breaks, then seven digits of which the first is 1 to 8. The digits may also stand
 * in pairs (90 01 01), alone (9 0 0 1 0 1) or with the first of the seven apart (1 234567). Where nothing but white space, a cell gap or nothing at all stands between the halves the check
 * digit has to fit as well; a date of 2020 or later, since when the last digits are drawn at random, needs no check digit within one cell. A column of dates beside a column of seven-digit
 * figures fits by chance in about one row of seven, a column of real numbers in every row: such pairs are reported only when at least a third of those in the same text fit.
 * Mobile number: 010, 011, 016 to 019, or 82 and the same without the 0, then three or four digits and four digits, with up to three marks of any kind between the groups, or none.
 * Landline, 070 and 050: the same with at least one mark at both places and all on one row.
 * Letter spacing (1.0.2): white space or a cell gap may stand between any two digits of a number whose groups are marked off by something other than white space; and between all digits of a mobile
 * number that has no such marks, unless it consists of nothing but 0 and 1 (a row of flags).
 *
 * Left out: what lies in a kept entry (the person saw it and left it), and digits with a mark of this redaction between them (the visible start of a masked number beside the next column).
 * Not covered: names (V2 and V3 look for every confirmed name), company numbers such as 1588-0000, pictures, and forms that no page draws. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_text.h"
#include "mk_verify_int.h"

static int dig(uint32_t c) { return c >= '0' && c <= '9'; }

/* a character that can stand between two groups: a mark, a space, a cell gap, a line break; never a letter or a digit */
static int gap(uint32_t c)
{
    if (c == MK_TOK_LB || c == MK_TOK_GAP) return 1;
    if (MK_IS_TOKEN(c)) return 0;
    if (c < 0x80) return !((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'));
    return (c >= 0xA0 && c <= 0xBF) || c == 0xD7 || (c >= 0x2000 && c <= 0x206F) || (c >= 0x2190 && c <= 0x2BFF) || (c >= 0x3000 && c <= 0x303F) || c == 0x30FB || c == 0x318D || c == 0xFFFD;
}

static int blank(uint32_t c) { return c == ' ' || c == MK_TOK_LB || c == MK_TOK_GAP; }

/* Digits in the groups of `pat` ("6", "222", "16" ...) from i on, one gap character between two groups: the end, or -1. The digits go to d. */
static int groups(const uint32_t *s, int n, int i, const char *pat, char *d)
{
    int g, k;
    for (g = 0; pat[g]; g++) {
        if (g > 0) { if (i >= n || !gap(s[i])) return -1; i++; }
        for (k = 0; k < pat[g] - '0'; k++, i++) { if (i >= n || !dig(s[i])) return -1; *d++ = (char)s[i]; }
    }
    *d = '\0';
    return i;
}

/* 1.0.2: cnt digits from i on with at most one space or cell gap between two of them: the end, or -1. *places and *blanks count the places between them and those that are not empty. */
static int spread(const uint32_t *s, int n, int i, int cnt, char *d, int *places, int *blanks)
{
    int k;
    for (k = 0; k < cnt; k++, i++) {
        if (k) { ++*places; if (i < n && (s[i] == ' ' || s[i] == MK_TOK_GAP)) { ++*blanks; i++; } }
        if (i >= n || !dig(s[i])) return -1;
        d[k] = (char)s[i];
    }
    d[cnt] = '\0';
    return i;
}

/* 1.0.2: up to four gap characters from i on: the position after them; *mark: one of them is not white space, *any: there is one at all */
static int between(const uint32_t *s, int n, int i, int *mark, int *any)
{
    int k = 0;
    for (*mark = 0; i < n && k < 4 && gap(s[i]); i++, k++) if (!blank(s[i])) *mark = 1;
    *any = k > 0;
    return i;
}

static int date_ok(const char *d)
{
    static const int days[] = { 31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    int m = (d[2] - '0') * 10 + d[3] - '0', t = (d[4] - '0') * 10 + d[5] - '0';
    return m >= 1 && m <= 12 && t >= 1 && t <= days[m - 1];
}

static int check_ok(const char *d, int cells)                                 /* 13 digits: the check digit of a citizen or of a foreigner; or, in one cell, a number of 2020 and later */
{
    int k, sum = 0, c;
    for (k = 0; k < 12; k++) sum += (d[k] - '0') * (k < 8 ? k + 2 : k - 6);
    c = (11 - sum % 11) % 10;
    if (d[12] - '0' == c || ((d[6] >= '5' && d[6] <= '8') && d[12] - '0' == (c + 2) % 10)) return 1;
    return !cells && (d[6] == '3' || d[6] == '4' || d[6] == '7' || d[6] == '8') && d[0] >= '2' && d[0] <= '4';
}

/* 1.0.2: does a row of single digits go on at e? One more digit by itself after a space or a cell gap */
static int goes_on(const uint32_t *s, int n, int e)
{
    return e + 1 < n && (s[e] == ' ' || s[e] == MK_TOK_GAP) && dig(s[e + 1]) && !(e + 2 < n && dig(s[e + 2]));
}

static int has_lb(const uint32_t *s, int b, int e) { for (; b < e; b++) if (s[b] == MK_TOK_LB) return 1; return 0; }

/* weak: 1 when the pair stands on its check digit; *misfit: a pair of that kind that does not fit */
static int rrn_at(const uint32_t *s, int n, int i, char *d, int *weak, int *misfit)
{
    static const char *const first[] = { "6", "222", "111111" }, *const second[] = { "7", "16", "1111111" };
    int a, b;
    for (a = 0; a < 3; a++) {
        int j = groups(s, n, i, first[a], d), k, mark = 0, cells = 0;
        if (j < 0 || !date_ok(d)) continue;
        for (k = j; k < n && k - j < 4 && gap(s[k]); k++) { if (!blank(s[k])) mark = 1; if (s[k] == MK_TOK_LB || s[k] == MK_TOK_GAP) cells = 1; }
        for (b = 0; b < 3; b++) {
            int e = groups(s, n, k, second[b], d + 6);
            if (e < 0 || (e < n && dig(s[e])) || d[6] < '1' || d[6] > '8' || (k == j && (a || b))) continue;
            if (b == 2 && has_lb(s, k, e) && goes_on(s, n, e)) continue;       /* the start of a masked number, and the next row, digit by digit */
            *weak = !mark;
            if (mark || check_ok(d, cells)) return e;
            *misfit = 1;
        }
    }
    {                                                                          /* 1.0.2: uneven letter spacing: the mark between the halves is needed */
        int pl = 0, bl = 0, mark, any, j = spread(s, n, i, 6, d, &pl, &bl), e;
        if (j < 0 || !date_ok(d)) return -1;
        j = between(s, n, j, &mark, &any);
        if (!mark || (e = spread(s, n, j, 7, d + 6, &pl, &bl)) < 0 || (e < n && dig(s[e])) || d[6] < '1' || d[6] > '8') return -1;
        *weak = 0;
        return e;
    }
}

static int skip_gap(const uint32_t *s, int n, int i, int max, int row)       /* row: neither a line break nor a cell gap */
{
    int k = 0;
    while (i < n && k < max && gap(s[i]) && !(row && (s[i] == MK_TOK_LB || s[i] == MK_TOK_GAP))) { i++; k++; }
    return i;
}

/* 1.0.2: a telephone number with white space inside its groups */
static int phone_spread(const uint32_t *s, int n, int i, char *d)
{
    static const struct { const char *p; int mid; } pre[] = { { "010", 4 }, { "011", 0 }, { "016", 0 }, { "017", 0 }, { "018", 0 }, { "019", 0 }, { "070", 0 }, { "050", 0 }, { "02", 0 },
        { "031", 0 }, { "032", 0 }, { "033", 0 }, { "041", 0 }, { "042", 0 }, { "043", 0 }, { "044", 0 }, { "051", 0 }, { "052", 0 }, { "053", 0 }, { "054", 0 }, { "055", 0 }, { "061", 0 },
        { "062", 0 }, { "063", 0 }, { "064", 0 } };
    int t, mid, k, abroad = 0, pl0 = 0, bl0 = 0, j0 = i, mark, any;
    if (spread(s, n, i, 2, d, &pl0, &bl0) > 0 && !strcmp(d, "82")) {            /* +82 10, 82-(0)10: the first 0 comes back */
        j0 = between(s, n, spread(s, n, i, 2, d, &pl0, &bl0), &mark, &any);
        if (j0 < n && s[j0] == '0') j0 = between(s, n, j0 + 1, &mark, &any);
        abroad = 1;
    }
    for (t = 0; t < (int)(sizeof pre / sizeof pre[0]); t++) {
        int mobile = pre[t].p[1] == '1', len = (int)strlen(pre[t].p) + (pre[t].p[1] == '5' && pre[t].p[2] == '0');      /* 050x */
        for (mid = 4; mid >= 3; mid--) {
            int pl = 0, bl = 0, m1, m2, a1, a2, j, flags = 1;
            if (pre[t].mid && mid != pre[t].mid) continue;
            d[0] = '0';
            if ((j = spread(s, n, j0, len - abroad, d + abroad, &pl, &bl)) < 0 || strncmp(d, pre[t].p, strlen(pre[t].p)) != 0) continue;
            j = between(s, n, j, &m1, &a1);
            if ((j = spread(s, n, j, mid, d + len, &pl, &bl)) < 0) continue;
            j = between(s, n, j, &m2, &a2);
            if ((j = spread(s, n, j, 4, d + len + mid, &pl, &bl)) < 0 || (j < n && dig(s[j])) || !bl) continue;
            if (m1 && m2) return j;
            for (k = 0; d[k]; k++) if (d[k] > '1') flags = 0;
            if (!mobile || flags || bl < pl || !a1 || !a2) continue;            /* white space alone: at every place, or it is a row of figures */
            if (goes_on(s, n, j)) continue;
            if (i > 1 && (s[i - 1] == ' ' || s[i - 1] == MK_TOK_GAP) && dig(s[i - 2]) && !(i > 2 && dig(s[i - 3]))) continue;
            return j;
        }
    }
    return -1;
}

static int phone_at(const uint32_t *s, int n, int i, char *d)
{
    int j = i, p = 0, mobile = 0, row, mid, q;
    char x[8];
    if (groups(s, n, i, "2", x) > 0 && x[0] == '8' && x[1] == '2') {           /* +82 10, 82-(0)10: the 0 comes back */
        j = skip_gap(s, n, i + 2, 3, 0);
        if (j < n && s[j] == '0') j++;
        j = skip_gap(s, n, j, 1, 0);
        if (j + 1 < n && s[j] == '1' && dig(s[j + 1])) { d[0] = '0'; d[1] = '1'; d[2] = (char)s[j + 1]; p = 3; j += 2; mobile = 1; }
        else return -1;
    } else if (groups(s, n, i, "3", d) > 0 && d[0] == '0' && d[1] == '1') { p = 3; j = i + 3; mobile = 1; }
    else if (groups(s, n, i, "4", d) > 0 && !strncmp(d, "050", 3)) { p = 4; j = i + 4; }
    else if (groups(s, n, i, "3", d) > 0 && (!strcmp(d, "070") || (d[0] == '0' && d[1] >= '3' && d[1] <= '6' && d[2] >= '1' && d[2] <= '5'))) { p = 3; j = i + 3; }
    else if (groups(s, n, i, "2", d) > 0 && !strcmp(d, "02")) { p = 2; j = i + 2; }
    else return -1;
    if (mobile && !(d[2] == '0' || d[2] == '1' || (d[2] >= '6' && d[2] <= '9'))) return -1;
    row = !mobile;
    q = skip_gap(s, n, j, 3, row);
    if (row && q == j) return -1;
    for (mid = 4; mid >= 3; mid--) {
        int e, m;
        if (mid == 3 && mobile && d[2] == '0') break;                          /* 010 has four digits here */
        if ((e = groups(s, n, q, mid == 4 ? "4" : "3", d + p)) < 0) continue;
        m = skip_gap(s, n, e, 3, row);
        if (row && m == e) continue;
        if ((e = groups(s, n, m, "4", d + p + mid)) < 0 || (e < n && dig(s[e]))) continue;
        return e;
    }
    return -1;
}

int vk_loose_find(const uint32_t *s, int n, unsigned types, vloose *out, int max)
{
    int i, k, c = 0, nweak = 0, nmiss = 0;
    for (i = 0; i < n && c < max; i++) {
        int e = -1, type = 0, weak = 0, misfit = 0;
        if (!dig(s[i]) || (i > 0 && dig(s[i - 1]))) continue;
        if ((types & (1u << MK_PII_RRN)) && (e = rrn_at(s, n, i, out[c].digits, &weak, &misfit)) > 0) type = MK_PII_RRN;
        nmiss += misfit && !type;
        if (!type && (types & (1u << MK_PII_PHONE)) && ((e = phone_at(s, n, i, out[c].digits)) > 0 || (e = phone_spread(s, n, i, out[c].digits)) > 0)) type = MK_PII_PHONE;
        if (!type) continue;
        out[c].weak = type == MK_PII_RRN && weak; nweak += out[c].weak;
        out[c].type = type; out[c].b = i; out[c].e = e; c++;
        i = e - 1;
    }
    if (c < max && nweak * 2 < nmiss) {                                       /* fewer than a third of the pairs fit: dates and figures */
        for (i = k = 0; i < c; i++) if (!out[i].weak) out[k++] = out[i];
        c = k;
    }
    return c;
}

/* ------------------------------------------------------------------ the report */

#define LISTED 60                                                             /* the others are counted: a warning must not push a failure out of the list */

struct vloose_seen { char (*d)[20]; int *key; int n, cap; };                   /* the numbers already reported, by page (0 and up) or object (below 0) */

static int seen(struct vloose_seen *z, int key, const char *digits)
{
    int i;
    for (i = z->n - 1; i >= 0; i--) if (z->key[i] == key && strcmp(z->d[i], digits) == 0) return 1;
    if (z->n == z->cap) {
        int nc = z->cap ? z->cap * 2 : 64;
        void *nd = realloc(z->d, (size_t)nc * sizeof *z->d);
        int *nk;
        if (!nd) return 0;
        z->d = nd;
        if (!(nk = (int *)realloc(z->key, (size_t)nc * sizeof *nk))) return 0;
        z->key = nk; z->cap = nc;
    }
    snprintf(z->d[z->n], sizeof z->d[0], "%s", digits); z->key[z->n++] = key;
    return 0;
}

static void report(vctx *v, vloose_state *z, const vloose *h, int page, int object, const char *where, const char *where_ko)
{
    char en[280], ko[320];
    int rrn = h->type == MK_PII_RRN;
    z->found++;
    if (z->found > LISTED) return;
    snprintf(en, sizeof en, "'%.3s\xE2\x80\xA6' in %s looks like a %s that the search did not list: check it, and mark it if it has to go", h->digits, where, rrn ? "resident registration number" : "telephone number");
    snprintf(ko, sizeof ko, "%s의 '%.3s\xE2\x80\xA6'은(는) 검색이 찾지 못한 %s처럼 보입니다. 확인하고 지워야 하면 표시하세요.", where_ko && where_ko[0] ? where_ko : where, h->digits, rrn ? "주민등록번호" : "전화번호");
    vk_add(v, V11, SEV_WARN, page, object, -1, 0, where, en, ko);
}

vloose_state *vk_loose_new(void)
{
    vloose_state *z = (vloose_state *)calloc(1, sizeof *z);
    if (z && !(z->seen = (struct vloose_seen *)calloc(1, sizeof *z->seen))) { free(z); z = NULL; }
    return z;
}

void vk_loose_free(vloose_state *z)
{
    if (!z) return;
    free(z->seen->d); free(z->seen->key); free(z->seen); free(z);
}

static vloose *find_every(const uint32_t *s, int n, unsigned types, int *cnt)
{
    int cap = 32;
    for (;; cap *= 4) {
        vloose *h = (vloose *)malloc((size_t)cap * sizeof *h);
        if (!h) { *cnt = 0; return NULL; }
        *cnt = vk_loose_find(s, n, types, h, cap);
        if (*cnt < cap) return h;
        free(h);
    }
}

void vk_loose_page(vctx *v, vloose_state *z, int page, const mk_textpage *t, int alt)
{
    int n, i;
    vloose *h = find_every(t->norm_lc, t->n_norm, vk_plan(v)->second, &n);
    if (!alt) z->pages++;
    if (!alt && t->scanned) z->blind++;
    for (i = 0; i < n; i++) {
        char where[64], ko[64];
        if (vk_place_excused(v, page, t, h[i].b, h[i].e) || seen(z->seen, page, h[i].digits)) continue;
        snprintf(where, sizeof where, "page %d text%s", page + 1, alt ? " (ActualText ignored)" : "");
        snprintf(ko, sizeof ko, "%d쪽 본문%s", page + 1, alt ? "(ActualText 무시)" : "");
        report(v, z, &h[i], page, 0, where, ko);
    }
    free(h);
}

static int kept_here(const mk_verify_plan *pl, int page, const char *where, const char *digits)
{
    int i;
    for (i = 0; i < pl->n_kept; i++) {
        const char *t = pl->kept[i].text;
        char d[96];
        size_t k = 0;
        if (pl->kept[i].page >= 0 || !t || !mk_vp_kept_matches_place(&pl->kept[i], page, where)) continue;
        for (; *t && k + 1 < sizeof d; t++) if (*t >= '0' && *t <= '9') d[k++] = *t;
        d[k] = '\0';
        if (strstr(d, digits)) return 1;
    }
    return 0;
}

void vk_loose_text(vctx *v, vloose_state *z, const char *utf8, int object, int page, const char *where, const char *where_ko)
{
    mk_norm m;
    int n = 0, i;
    vloose *h = NULL;
    mk_norm_init(&m);
    if (mk_norm_utf8(&m, utf8) == 0 && !m.oom) h = find_every(m.lc, m.n, vk_plan(v)->second, &n);
    for (i = 0; i < n; i++) {
        if (kept_here(vk_plan(v), page, where, h[i].digits) || seen(z->seen, -object, h[i].digits)) continue;
        report(v, z, &h[i], page, object, where, where_ko);
    }
    free(h);
    mk_norm_free(&m);
}
