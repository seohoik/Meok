/* mk_pii_name.c: personal names in three layers (design 5.3.3, WP-1.5), over the normalised stream like the other PII matchers.
 *
 *   (a) typed names (mk_name_query): the Hangul name with white space or a line break between its syllables, a suffix or particle attached,
 *       the Latin forms (a spelling the user supplied is High, generated spellings are Medium), given name only, surname plus title,
 *       aliases, and a name inside a longer Hangul word (Low, unchecked). The mark covers the name only.
 *   (b) context: a Hangul word of 2 to 4 syllables that begins with a surname and sits after a label, under a label, or before an
 *       honorific or a job title. Four-syllable words with a one-syllable surname are never read as names (한국전력, 신한은행).
 *   (c) sweep: a three-syllable word (or four with a compound surname) of surname plus two common given-name syllables; Low, unchecked.
 * WP-2.3c adds three triggers to layer (b), each Medium and checked: a name under a role of an approval grid (label_above, grid_row), a name behind a person label that has a qualifier before the colon
 * (label_end_q: "신청인 정보:", "대리인(성명):"), and a name beside its own 주민등록번호 or mobile number (number_evidence; the places of the numbers come in st->anc).
 * The tables are core/data/ko_*.txt compiled into mk_pii_name_tables.c by tools/gen_tables.py. No file is read, no global state is
 * written, and a page is read in one pass: every Hangul word is looked at once, and only words that begin with a surname are parsed. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_pii.h"
#include "mk_pii_name.h"

#define HS(c)       ((c) >= MK_NM_S0 && (c) < MK_NM_S0 + MK_NM_NSYL)
#define BIT(t, c)   (((t)[((c) - MK_NM_S0) >> 3] >> (((c) - MK_NM_S0) & 7)) & 1)
#define IS_SUR(c)   (HS(c) && BIT(mk_nm_surname_bits, c))
#define IS_GIV(c)   (HS(c) && BIT(mk_nm_given_bits, c))
#define AT(i)       ((i) >= 0 && (i) < st->n ? st->cp[i] : 0u)
#define IS_AZ(c)    ((c) >= 'a' && (c) <= 'z')
#define IS_ALPHA(c) (((c) >= 'a' && (c) <= 'z') || ((c) >= 'A' && (c) <= 'Z'))
#define IS_WS(c)    ((c) == ' ' || (c) == MK_TOK_LB || (c) == MK_TOK_GAP)

#define MAXV 8              /* spellings of one syllable */
#define MAXS 16             /* surname spellings of one query */
#define MAXG 128            /* given-name spellings of one query */
#define SLEN 24
#define MAXA 5              /* literal patterns of one query: four aliases and a display name that is not Hangul */
#define LITN 32

/* variants and triggers: the names the JSON shows, and the rule ids */
enum { VA_EXACT, VA_SPACED, VA_SUFFIX, VA_PARTICLE, VA_EMBEDDED, VA_GIVEN, VA_SURTITLE, VA_ALIAS, VA_LATIN, VA_LATIN_GEN, VB_LABEL, VB_ABOVE, VB_HONOR, VB_TITLE, VB_LIST, VB_BRACKET, VB_SPACED, VB_NUMBER, VC_SWEEP, V_N };
static const char *const k_var[V_N] = { "exact", "spaced", "suffix", "particle", "embedded", "given_only", "surname_title", "alias", "latin", "latin_generated",
                                        "label", "label_above", "honorific", "title", "list", "bracket", "spaced", "number", "sweep" };
static const char *const k_rule[V_N] = { "name.a.exact", "name.a.spaced", "name.a.suffix", "name.a.particle", "name.a.embedded", "name.a.given_only",
                                         "name.a.surname_title", "name.a.alias", "name.a.latin", "name.a.latin_generated", "name.b.label", "name.b.label_above",
                                         "name.b.honorific", "name.b.title", "name.b.list", "name.b.bracket", "name.b.spaced", "name.b.number", "name.c.sweep" };

typedef struct {
    uint32_t syl[8]; int nsyl, sur, given_only, surname_title;            /* the Hangul name; sur = surname length, 0 when the display is not a Hangul name */
    uint32_t lit[MAXA][LITN]; int lit_n[MAXA], nlit;                       /* literal patterns, lower case */
    char su[MAXS][SLEN]; int nsu, nsu_user;                                /* Latin surname spellings: the user's first */
    char gv[MAXG][SLEN]; int ngv, ngv_user;                                /* Latin given-name spellings (syllables joined): the user's first */
} nm_query;
struct mk_name_ctx { int context, sweep, mark_title, promoted; nm_query *q; int nq; mk_nm_stop *xs; int nxs; };

/* ====================================================================== romanisation */

static const char *const k_init[19] = { "g", "kk", "n", "d", "tt", "r", "m", "b", "pp", "s", "ss", "", "j", "jj", "ch", "k", "t", "p", "h" };
static const char *const k_vow[21] = { "a", "ae", "ya", "yae", "eo", "e", "yeo", "ye", "o", "wa", "wae", "oe", "yo", "u", "wo", "we", "wi", "yu", "eu", "ui", "i" };
static const char *const k_fin[28] = { "", "k", "k", "k", "n", "n", "n", "t", "l", "k", "m", "l", "l", "l", "p", "l", "m", "p", "p", "t", "t", "ng", "t", "t", "k", "t", "p", "t" };

int mk_name_rr(uint32_t c, char *out, size_t cap)
{
    uint32_t s;
    int n;
    if (!HS(c)) return 0;
    s = c - MK_NM_S0;
    n = snprintf(out, cap, "%s%s%s", k_init[s / 588], k_vow[(s % 588) / 28], k_fin[s % 28]);
    return n > 0 && (size_t)n < cap ? n : 0;
}

typedef struct { char w[MAXV][SLEN]; int n; } spell;

static void sp_add(spell *sp, const char *w, size_t n)
{
    int i;
    if (!n || n >= SLEN || sp->n >= MAXV) return;
    for (i = 0; i < sp->n; i++) if (strlen(sp->w[i]) == n && memcmp(sp->w[i], w, n) == 0) return;
    memcpy(sp->w[sp->n], w, n);
    sp->w[sp->n++][n] = '\0';
}

static void sp_list(spell *sp, const char *v)
{
    while (v && *v) { size_t n = strcspn(v, " "); sp_add(sp, v, n); v += n; if (*v == ' ') v++; }
}

static const char *rom_find(const mk_nm_rom *t, int n, uint32_t syl)
{
    int lo = 0, hi = n - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (t[mid].syl == syl) return t[mid].v;
        if (t[mid].syl < syl) lo = mid + 1; else hi = mid - 1;
    }
    return NULL;
}

static void given_sp(spell *sp, uint32_t c)
{
    char b[SLEN];
    memset(sp, 0, sizeof *sp);
    if (mk_name_rr(c, b, sizeof b)) sp_add(sp, b, strlen(b));
    sp_list(sp, rom_find(mk_nm_given_rom, mk_nm_n_given_rom, c - MK_NM_S0));
}

static void surname_sp(spell *sp, uint32_t s1, uint32_t s2)
{
    char a[SLEN], b[SLEN], j[2 * SLEN];
    int i;
    memset(sp, 0, sizeof *sp);
    if (!s2) {
        if (mk_name_rr(s1, a, sizeof a)) sp_add(sp, a, strlen(a));
        sp_list(sp, rom_find(mk_nm_surname_rom, mk_nm_n_surname_rom, s1 - MK_NM_S0));
        return;
    }
    if (mk_name_rr(s1, a, sizeof a) && mk_name_rr(s2, b, sizeof b)) { snprintf(j, sizeof j, "%s%s", a, b); sp_add(sp, j, strlen(j)); }
    for (i = 0; i < mk_nm_n_compound_rom; i++)
        if (mk_nm_compound_rom[i].a == s1 - MK_NM_S0 && mk_nm_compound_rom[i].b == s2 - MK_NM_S0) sp_list(sp, mk_nm_compound_rom[i].v);
}

static int join_sp(const spell *sp, char *out, size_t cap)
{
    int i;
    size_t w = 0;
    for (i = 0; i < sp->n; i++) {
        int n = snprintf(out + w, cap - w, "%s%s", i ? " " : "", sp->w[i]);
        if (n < 0 || (size_t)n >= cap - w) break;
        w += (size_t)n;
    }
    if (cap) out[w < cap ? w : cap - 1] = '\0';
    return sp->n;
}

int mk_name_given_spellings(uint32_t c, char *out, size_t cap) { spell sp; given_sp(&sp, c); return join_sp(&sp, out, cap); }
int mk_name_surname_spellings(uint32_t s1, uint32_t s2, char *out, size_t cap) { spell sp; surname_sp(&sp, s1, s2); return join_sp(&sp, out, cap); }

/* ====================================================================== suffixes, particles, stop words */

#define TAILS_NAME (MK_NM_HON | MK_NM_TITLE | MK_NM_PART)          /* what may follow a name */
#define TAILS_ALL  (TAILS_NAME | MK_NM_VERB)                       /* what may follow a stop word */

/* Does cp[i..e) split into suffix and particle pieces of the classes in allow (at most four)? The classes of the pieces are or-ed into *cls. */
static int tail_chain_m(const uint32_t *cp, int i, int e, int depth, unsigned *cls, unsigned allow)
{
    int k;
    if (i == e) return 1;
    if (depth >= 4 || !HS(cp[i])) return 0;
    for (k = 0; k < mk_nm_n_tails; k++) {
        const mk_nm_tail *t = &mk_nm_tails[k];
        int j;
        if (!(t->cls & allow) || i + t->n > e || cp[i] != MK_NM_S0 + t->s[0]) continue;
        for (j = 1; j < t->n; j++) if (cp[i + j] != MK_NM_S0 + t->s[j]) break;
        if (j < t->n) continue;
        if (tail_chain_m(cp, i + t->n, e, depth + 1, cls, allow)) { *cls |= t->cls; return 1; }
    }
    return 0;
}

static int tail_chain(const uint32_t *cp, int i, int e, int depth, unsigned *cls) { return tail_chain_m(cp, i, e, depth, cls, TAILS_NAME); }

/* the same, but only honorific and title pieces: where the mark of "호칭·직함까지 가림" ends */
static int title_chain(const uint32_t *cp, int i, int e, int depth)
{
    int k;
    if (i == e) return 1;
    if (depth >= 3 || !HS(cp[i])) return 0;
    for (k = 0; k < mk_nm_n_tails; k++) {
        const mk_nm_tail *t = &mk_nm_tails[k];
        int j;
        if (!(t->cls & (MK_NM_HON | MK_NM_TITLE)) || i + t->n > e || cp[i] != MK_NM_S0 + t->s[0]) continue;
        for (j = 1; j < t->n; j++) if (cp[i + j] != MK_NM_S0 + t->s[j]) break;
        if (j == t->n && title_chain(cp, i + t->n, e, depth + 1)) return 1;
    }
    return 0;
}

static int cmp_stop(const mk_nm_stop *s, const uint32_t *w, int n)
{
    int i;
    for (i = 0; i < s->n && i < n; i++) {
        uint32_t a = MK_NM_S0 + s->s[i];
        if (a != w[i]) return a < w[i] ? -1 : 1;
    }
    return s->n == n ? 0 : s->n < n ? -1 : 1;
}

/* 0: not a stop word, 1: a stop word, 2: an open stem (a noun-forming suffix may follow it), 3: a place name (a place suffix may follow it), 4: an agreement entry (1.1, see stop_kind_from) */
static int stop_find(const mk_nm_stop *t, int nt, const uint32_t *w, int n)
{
    int lo = 0, hi = nt - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2, c = cmp_stop(&t[mid], w, n);
        if (c == 0) return t[mid].open ? 1 + t[mid].open : 1;
        if (c < 0) lo = mid + 1; else hi = mid - 1;
    }
    return 0;
}

/* WP-2.3b (C35): the syllables that end the name of a company or a group, not of a person: 사 (차주사, 신탁사, 시행사), 단 (채권단, 대주단), 측 (차주측), 팀. A word that ends in one is read as a name only after a label with a
 * colon, a bracket, a cell gap or a line break: never by an honorific, a title, a list, a bracket rule or the sweep ("차주사 대표" is a company and its representative). */
static int is_org_end(uint32_t c) { return c == 0xC0ACu || c == 0xB2E8u || c == 0xCE21u || c == 0xD300u; }

/* The same, and the syllables that end an amount, a cost or a charge (비 액 료 금 증 점 물 량: 고정비, 한도액, 지급금): after a stop word they make a common noun, whatever follows, and a name never ends in one. */
static int is_cost_end(uint32_t c) { return is_org_end(c) || c == 0xBE44u || c == 0xC561u || c == 0xB8CCu || c == 0xAE08u || c == 0xC99Du || c == 0xC810u || c == 0xBB3Cu || c == 0xB7C9u; }

/* 1.1: 은 이 을 과, the particles that need a final consonant on the noun before them */
static int needs_final(uint32_t c) { return c == 0xC740u || c == 0xC774u || c == 0xC744u || c == 0xACFCu; }

/* A word is stopped when a prefix of two or more syllables is a stop word and the rest is a chain of suffixes, particles and verb endings; after an open stem the chain
 * may also hold noun-forming suffixes (기준일, 서명란, 연락처: WP-2.3). Returns 0 (not stopped), 1 (stopped), or 2 (stopped only as a two-syllable stop word plus ONE particle syllable that
 * is also a given-name syllable: 이하은 = 이하 + 은, 이상은, 정기은: a real name as often as a noun with its particle, so a form or an honorific may still read it; follow-up).
 * 1.1: only prefixes of kmin syllables or more are looked up: 2 for every one (stop_kind), more for a word joined across a line break (stopped_across_break). */
static int stop_kind_from(const mk_name_ctx *c, const uint32_t *cp, int ws, int we, int kmin)
{
    int k, kind = 0;
    for (k = kmin; k <= we - ws && k <= 8; k++) {
        unsigned cls = 0, cls3 = 0;
        int user = 0, f = stop_find(mk_nm_stops, mk_nm_n_stops, cp + ws, k);
        if (f == 4 && we - ws > k && needs_final(cp[ws + k]) && tail_chain(cp, ws + k + 1, we, 0, &cls3)) f = 0;      /* 1.1: an agreement entry: 조세은(에게) is not 조세 + 은, the noun ends in a vowel; the person's own words below still apply */
        if (!f && c) { f = stop_find(c->xs, c->nxs, cp + ws, k); user = 1; }
        if (!f) continue;
        if (!tail_chain_m(cp, ws + k, we, 0, &cls, TAILS_ALL | (f == 2 ? MK_NM_NOUN : f == 3 ? MK_NM_PLACE : 0u)) &&
            !(ws + k < we && is_cost_end(cp[ws + k]) && tail_chain_m(cp, ws + k + 1, we, 0, &cls, TAILS_ALL))) continue;          /* 고정 + 비, 한도 + 액, 차주 + 사: a common noun (WP-2.3b) */
        if (!user && k == 2 && we - ws >= 3 && IS_GIV(cp[ws + 2]) && tail_chain_m(cp, ws + 2, ws + 3, 0, &cls3, MK_NM_PART)) kind = 2;     /* the person's own "항상 제외" words are never read as names */
        else return 1;
    }
    return kind;
}

static int stop_kind(const mk_name_ctx *c, const uint32_t *cp, int ws, int we) { return stop_kind_from(c, cp, ws, we, 2); }
static int stopped(const mk_name_ctx *c, const uint32_t *cp, int ws, int we) { return stop_kind(c, cp, ws, we) != 0; }

/* 1.1: Korean lines wrap at any syllable, and a word of legal language cut in two (형 | 사사건 of 형사사건, 지체 | 상금은) leaves a second half that looks like a name. For the sweep only: 1 when the word [ws, we) begins right after a line
 * break, the line before ends in a Hangul word, and the two together are stopped by a stop word that runs across the break and takes two syllables or more of the second half (원 | 장하은 is not 원장 and a tail). A pair of more than
 * 16 syllables is left alone. */
static int stopped_across_break(const mk_pii_stream *st, const mk_name_ctx *c, int ws, int we)
{
    uint32_t joined[16];
    int a, head, tail = we - ws;
    if (AT(ws - 1) != MK_TOK_LB || !HS(AT(ws - 2))) return 0;
    for (a = ws - 2; HS(AT(a - 1)); a--) { }
    head = ws - 1 - a;
    if (head + tail > 16) return 0;
    memcpy(joined, st->cp + a, (size_t)head * sizeof joined[0]);
    memcpy(joined + head, st->cp + ws, (size_t)tail * sizeof joined[0]);
    return stop_kind_from(c, joined, 0, head + tail, head + 2) != 0;
}

/* WP-2.3c rework: is the word [ws, we) a word of the classes of ko_name_nonperson.txt (a contact channel, a change marker, a post of the building, a place), or one of them with a particle, a title or
 * (a place) its suffix? The rules that read a name from its place ask this; a label with a colon does not. */
static int nonperson(const uint32_t *cp, int ws, int we)
{
    int k;
    for (k = 2; k <= we - ws && k <= 8; k++) {
        unsigned cls = 0;
        int f = stop_find(mk_nm_nonperson, mk_nm_n_nonperson, cp + ws, k);
        if (f && tail_chain_m(cp, ws + k, we, 0, &cls, TAILS_ALL | (f == 2 ? MK_NM_NOUN : f == 3 ? MK_NM_PLACE : 0u))) return 1;
    }
    return 0;
}

int mk_name_stopped(const mk_name_ctx *c, const uint32_t *word, int n) { return stopped(c, word, 0, n); }

static int closer_at(const mk_pii_stream *st, int p, int *len)          /* the class of a closing mark such as (인) at p, 0 if none */
{
    int k, j;
    for (k = 0; k < mk_nm_n_closers; k++) {
        const mk_nm_closer *c = &mk_nm_closers[k];
        for (j = 0; j < c->n && AT(p + j) == c->cp[j]; j++) { }
        if (j == c->n) { if (len) *len = j; return c->cls; }
    }
    return 0;
}

/* ====================================================================== the query */

static void enc(char *out, size_t cap, const uint32_t *cp, int n)
{
    size_t w = 0;
    int i;
    for (i = 0; i < n && w + 5 < cap; i++) w += (size_t)mk_utf8_put(out + w, cp[i]);
    out[w] = '\0';
}

static int find_s(const char *t, int n, const char *w)           /* t: n strings of SLEN bytes */
{
    int i;
    for (i = 0; i < n; i++) if (strcmp(t + (size_t)i * SLEN, w) == 0) return i;
    return -1;
}

static void add_g(nm_query *q, const char *w)
{
    if (q->ngv < MAXG && find_s(q->gv[0], q->ngv, w) < 0) snprintf(q->gv[q->ngv++], SLEN, "%s", w);
}

/* every combination of the spellings of the given-name syllables, joined: "gildong", "kildong" ... */
static void product(nm_query *q, const uint32_t *syl, int n)
{
    spell sp[4];
    int idx[4] = { 0, 0, 0, 0 }, i;
    if (n < 1 || n > 4) return;
    for (i = 0; i < n; i++) { given_sp(&sp[i], syl[i]); if (!sp[i].n) return; }
    for (;;) {
        char b[SLEN] = "";
        size_t len = 0;
        for (i = 0; i < n; i++) {
            size_t l = strlen(sp[i].w[idx[i]]);
            if (len + l < SLEN) { memcpy(b + len, sp[i].w[idx[i]], l + 1); len += l; }
        }
        add_g(q, b);
        for (i = n - 1; i >= 0 && ++idx[i] == sp[i].n; i--) idx[i] = 0;
        if (i < 0) break;
    }
}

static void add_lit(nm_query *q, const char *utf8)
{
    mk_norm m;
    int i, a = 0, b, n = 0;
    if (!utf8 || !*utf8 || q->nlit >= MAXA) return;
    mk_norm_init(&m);
    if (mk_norm_utf8(&m, utf8) < 0) { mk_norm_free(&m); return; }
    b = m.n;
    while (a < b && m.cp[a] == ' ') a++;
    while (b > a && m.cp[b - 1] == ' ') b--;
    for (i = a; i < b && n < LITN; i++) q->lit[q->nlit][n++] = m.lc[i];
    if (n) q->lit_n[q->nlit++] = n;
    mk_norm_free(&m);
}

/* the Latin form the user typed: the surname part and the given part (tokens joined), found by matching against the generated surnames */
static void user_latin(nm_query *q, const char *latin, const char *gs, int ngs)
{
    char tok[6][SLEN], s[SLEN] = "", g[SLEN] = "";
    int nt = 0, i, j, found = 0;
    const char *p = latin;
    while (*p && nt < 6) {
        size_t n = 0;
        while (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z')) && *p) p++;
        while (((p[n] >= 'a' && p[n] <= 'z') || (p[n] >= 'A' && p[n] <= 'Z')) && n < SLEN - 1) { tok[nt][n] = (char)(p[n] | 0x20); n++; }
        if (!n) break;
        tok[nt++][n] = '\0';
        p += n;
    }
    if (!nt) return;
    for (j = 1; j <= 2 && j <= nt && !found; j++) {                                 /* the surname first: "Hong Gildong" */
        char c[SLEN] = "";
        for (i = 0; i < j; i++) strncat(c, tok[i], SLEN - strlen(c) - 1);
        if (find_s(gs, ngs, c) >= 0) { snprintf(s, SLEN, "%s", c); for (i = j; i < nt; i++) strncat(g, tok[i], SLEN - strlen(g) - 1); found = 1; }
    }
    for (j = 1; j <= 2 && j < nt && !found; j++) {                                  /* or last: "Gildong Hong", "HONG Gil-dong" reversed */
        char c[SLEN] = "";
        for (i = nt - j; i < nt; i++) strncat(c, tok[i], SLEN - strlen(c) - 1);
        if (find_s(gs, ngs, c) >= 0) { snprintf(s, SLEN, "%s", c); for (i = 0; i < nt - j; i++) strncat(g, tok[i], SLEN - strlen(g) - 1); found = 1; }
    }
    if (!found) { snprintf(s, SLEN, "%s", tok[0]); for (i = 1; i < nt; i++) strncat(g, tok[i], SLEN - strlen(g) - 1); }
    if (s[0]) { snprintf(q->su[q->nsu++], SLEN, "%s", s); q->nsu_user = 1; }
    if (g[0]) { snprintf(q->gv[q->ngv++], SLEN, "%s", g); q->ngv_user = 1; }
}

static void expand(nm_query *q, const mk_name_query *in, int promoted)
{
    mk_norm m;
    uint32_t t[16];
    int i, n = 0, hangul = 1;
    spell ss;
    memset(q, 0, sizeof *q);
    q->given_only = in->given_only; q->surname_title = in->surname_title;
    mk_norm_init(&m);
    if (mk_norm_utf8(&m, in->display) == 0) {
        for (i = 0; i < m.n && n < 16; i++) { if (m.cp[i] == ' ') continue; t[n++] = m.cp[i]; if (!HS(m.cp[i])) hangul = 0; }
        if (n > 0 && n <= 5 && hangul && n >= 2) {
            memcpy(q->syl, t, (size_t)n * sizeof t[0]); q->nsyl = n;
            q->sur = 1;
            if (n >= 3) { for (i = 0; i < mk_nm_n_compound; i++) if (MK_NM_S0 + mk_nm_compound[i][0] == t[0] && MK_NM_S0 + mk_nm_compound[i][1] == t[1]) q->sur = 2; }
        } else if (n > 0) add_lit(q, in->display);                                    /* "John Smith": a literal */
    }
    mk_norm_free(&m);
    for (i = 0; i < 4; i++) add_lit(q, in->aliases[i]);
    if (q->sur && !promoted) {                                                       /* a promoted name has no generated Latin forms (decision 0008) */
        int k;
        surname_sp(&ss, q->syl[0], q->sur == 2 ? q->syl[1] : 0);
        if (in->latin[0]) user_latin(q, in->latin, ss.w[0], ss.n);
        for (k = 0; k < ss.n && q->nsu < MAXS; k++) if (find_s(q->su[0], q->nsu, ss.w[k]) < 0) snprintf(q->su[q->nsu++], SLEN, "%s", ss.w[k]);
        product(q, q->syl + q->sur, q->nsyl - q->sur);
    }
}

static mk_name_ctx *ctx_new(const mk_name_query *q, int nq, const mk_name_cfg *cfg, int promoted)
{
    mk_name_ctx *c = (mk_name_ctx *)calloc(1, sizeof *c);
    int i;
    if (!c) return NULL;
    c->context = cfg ? cfg->context : 1; c->sweep = cfg ? cfg->sweep : 1; c->mark_title = cfg ? cfg->mark_title : 0; c->promoted = promoted;
    if (promoted) c->context = c->sweep = 0;
    if (nq > 0 && q) {
        c->q = (nm_query *)calloc((size_t)nq, sizeof *c->q);
        if (!c->q) { free(c); return NULL; }
        for (i = 0; i < nq; i++) expand(&c->q[i], &q[i], c->promoted);
        c->nq = nq;
    }
    if (cfg && cfg->n_stop > 0) {
        c->xs = (mk_nm_stop *)calloc((size_t)cfg->n_stop, sizeof *c->xs);
        if (!c->xs) { mk_name_ctx_free(c); return NULL; }
        for (i = 0; i < cfg->n_stop; i++) {
            mk_norm m;
            mk_nm_stop s;
            int k, ok = 1;
            memset(&s, 0, sizeof s);
            mk_norm_init(&m);
            if (!cfg->stop[i] || mk_norm_utf8(&m, cfg->stop[i]) < 0) { mk_norm_free(&m); continue; }
            for (k = 0; k < m.n; k++) if (!HS(m.cp[k])) ok = 0;
            if (ok && m.n >= 2 && m.n <= 8) {
                s.n = (uint8_t)m.n;
                for (k = 0; k < m.n; k++) s.s[k] = (uint16_t)(m.cp[k] - MK_NM_S0);
                c->xs[c->nxs++] = s;
            }
            mk_norm_free(&m);
        }
        /* insertion sort by syllable sequence (a handful of words) */
        for (i = 1; i < c->nxs; i++) {
            mk_nm_stop s = c->xs[i];
            uint32_t w[8];
            int k, j = i - 1;
            for (k = 0; k < s.n; k++) w[k] = MK_NM_S0 + s.s[k];
            while (j >= 0 && cmp_stop(&c->xs[j], w, s.n) > 0) { c->xs[j + 1] = c->xs[j]; j--; }
            c->xs[j + 1] = s;
        }
    }
    return c;
}

mk_name_ctx *mk_name_ctx_new(const mk_name_query *q, int nq, const mk_name_cfg *cfg) { return ctx_new(q, nq, cfg, 0); }
mk_name_ctx *mk_name_ctx_promoted(const mk_name_query *q, int nq, const mk_name_cfg *cfg) { return ctx_new(q, nq, cfg, 1); }

int mk_name_wants_numbers(const mk_name_ctx *c) { return c && c->context; }

void mk_name_ctx_free(mk_name_ctx *c)
{
    if (!c) return;
    free(c->q); free(c->xs); free(c);
}

/* ====================================================================== emitting matches */

static mk_pii_m *emit(mk_pii_ml *out, int b, int e, mk_conf conf, char layer, int var, const char *norm)
{
    mk_pii_m *m = mk_pii_ml_add(out);
    if (!m) return NULL;
    m->begin = m->mb = b; m->end = m->me = e;
    m->type = MK_PII_NAME; m->subtype = layer == 'a' ? MK_NAME_SUB_QUERY : layer == 'b' ? MK_NAME_SUB_CONTEXT : MK_NAME_SUB_SWEEP;
    m->conf = conf; m->checked = conf >= MK_CONF_MEDIUM;
    m->layer = layer; m->variant = k_var[var]; m->rule = k_rule[var];
    m->score = conf == MK_CONF_HIGH ? 0.9f : conf == MK_CONF_MEDIUM ? 0.6f : 0.3f;
    snprintf(m->norm, sizeof m->norm, "%s", norm);
    return m;
}

static int overlaps(const mk_pii_ml *out, int a0, int a1, int b, int e)
{
    int k;
    for (k = a0; k < a1; k++) if (out->a[k].begin < e && b < out->a[k].end) return 1;
    return 0;
}

/* the end of the mark when "호칭·직함까지 가림" is on: the honorific or title after the name (one space allowed), never a particle */
static int mark_end(const mk_pii_stream *st, int e)
{
    int p = e, best = e, k;
    for (k = 0; k < 3; k++) {
        int q, w, len = 0, moved = 0;
        if (AT(p) == ' ') p++;
        if (closer_at(st, p, &len)) { best = p = p + len; continue; }
        if (!HS(AT(p))) break;
        for (q = p; q < st->n && HS(st->cp[q]); q++) { }
        for (w = q; w > p && !moved; w--) {                                    /* the longest run of titles; what follows must be particles */
            unsigned cls = 0;
            if (title_chain(st->cp, p, w, 0) && tail_chain(st->cp, w, q, 0, &cls)) { best = p = w; moved = 1; }
        }
        if (!moved) break;
    }
    return best;
}

/* ====================================================================== layer (a): typed names */

static int lit_at(const mk_pii_stream *st, int i, const uint32_t *p, int m, int *spaced)
{
    int k, j = i;
    for (k = 0; k < m; k++) {
        if (p[k] == ' ') {                                                 /* a space in the pattern: one or more white-space entries */
            int n = 0;
            while (j < st->n && IS_WS(st->cp[j])) { j++; n++; }
            if (!n) return -1;
            *spaced = 1;
            continue;
        }
        if (k > 0 && p[k - 1] != ' ') {                                    /* white space is tolerated between two characters */
            int n = 0;
            while (j < st->n && n < 3 && IS_WS(st->cp[j])) { j++; n++; }
            if (n) *spaced = 1;
        }
        if (j >= st->n || st->lc[j] != p[k]) return -1;
        j++;
    }
    return j;
}

/* right boundary after a Hangul-ending pattern: 0 fails (a longer word), 1 plain, 2 a suffix chain with an honorific or title, 3 particles only */
static int hs_right(const mk_pii_stream *st, int e)
{
    int we = e;
    unsigned cls = 0;
    if (!HS(AT(e))) return 1;
    while (we < st->n && HS(st->cp[we])) we++;
    if (!tail_chain(st->cp, e, we, 0, &cls)) return 0;
    return (cls & (MK_NM_HON | MK_NM_TITLE)) ? 2 : 3;
}

enum { K_NAME, K_ALIAS, K_GIVEN };

/* The positions of a stream by character (1.0.1): with some thousand confirmed names each page would otherwise be read once per name. head: the first position of a bucket, next: the one after it, -1 ends */
typedef struct { int head[256], *next; } lit_ix;

static int lit_ix_make(lit_ix *x, const mk_pii_stream *st)
{
    int i;
    if (!(x->next = (int *)malloc((size_t)(st->n > 0 ? st->n : 1) * sizeof *x->next))) return -1;
    for (i = 0; i < 256; i++) x->head[i] = -1;
    for (i = st->n - 1; i >= 0; i--) { x->next[i] = x->head[st->lc[i] & 255]; x->head[st->lc[i] & 255] = i; }
    return 0;
}

/* one literal pattern (the name, an alias, the given name) over the stream; ix may be NULL */
static void scan_lit(const mk_pii_stream *st, const lit_ix *ix, const mk_name_ctx *c, const uint32_t *p, int m, int kind, const char *norm, mk_pii_ml *out, int a0)
{
    int i, from = 0, hs0 = HS(p[0]), hs1 = HS(p[m - 1]);
    for (i = ix ? ix->head[p[0] & 255] : 0; i >= 0 && i < st->n; i = ix ? ix->next[i] : i + 1) {
        int spaced = 0, e, r = 1, left = 1, var, embedded = 0;
        mk_pii_m *mm;
        if (i < from || st->lc[i] != p[0]) continue;
        e = lit_at(st, i, p, m, &spaced);
        if (e < 0) continue;
        if (kind == K_GIVEN && overlaps(out, a0, out->n, i, e)) continue;
        if (hs0) left = i == 0 || !HS(st->cp[i - 1]);
        else if (IS_ALPHA(p[0])) left = i == 0 || !IS_ALPHA(st->cp[i - 1]);
        if (hs1) r = hs_right(st, e);
        else if (IS_ALPHA(p[m - 1])) r = !IS_ALPHA(AT(e));
        if (!left || !r) {
            if (!(hs0 || hs1) || kind == K_GIVEN) continue;                  /* a Latin word inside a longer word, or a given name inside a word: not reported */
            embedded = 1;                                                    /* 1.1: of a promoted name as well ("조정 현황" where 조정현 is confirmed): Low and unchecked, so that the person sees it and the check
                                                                              * after the save, which finds the same letters, knows that they stay on purpose. It refused to save before */
        }
        if (c->promoted && hs0 && !embedded) {                               /* the stop list applies to every promoted form (decision 0008) */
            int we = e;
            while (we < st->n && HS(st->cp[we])) we++;
            if (stopped(c, st->cp, i, we)) embedded = 1;
        }
        var = embedded ? VA_EMBEDDED : kind == K_GIVEN ? VA_GIVEN : kind == K_ALIAS ? VA_ALIAS : spaced ? VA_SPACED : r == 2 ? VA_SUFFIX : r == 3 ? VA_PARTICLE : VA_EXACT;
        mm = emit(out, i, e, embedded ? MK_CONF_LOW : kind == K_GIVEN ? MK_CONF_MEDIUM : MK_CONF_HIGH, 'a', var, norm);
        if (!mm) return;
        if (embedded) mm->tags |= MK_TAG_INSIDE_WORD;
        if (c->mark_title) mm->me = mark_end(st, e);
        from = e;
    }
}

/* surname plus a title ("홍 대표"): Low, unchecked, the mark is the surname */
static void scan_surtitle(const mk_pii_stream *st, const mk_name_ctx *c, const nm_query *q, const char *norm, mk_pii_ml *out, int a0)
{
    int i;
    for (i = 0; i < st->n; i++) {
        int spaced = 0, e, j, we;
        unsigned cls = 0;
        mk_pii_m *mm;
        if (st->lc[i] != q->syl[0] || (i > 0 && HS(st->cp[i - 1]))) continue;
        e = lit_at(st, i, q->syl, q->sur, &spaced);
        if (e < 0 || overlaps(out, a0, out->n, i, e)) continue;
        j = AT(e) == ' ' ? e + 1 : e;
        if (!HS(AT(j))) continue;
        for (we = j; we < st->n && HS(st->cp[we]); we++) { }
        if (!tail_chain(st->cp, j, we, 0, &cls) || !(cls & (MK_NM_HON | MK_NM_TITLE))) continue;
        mm = emit(out, i, e, MK_CONF_LOW, 'a', VA_SURTITLE, norm);
        if (!mm) return;
        if (c->mark_title) mm->me = mark_end(st, e);
        i = e - 1;
    }
}

static int find_tok(const mk_pii_stream *st, int p, int *e, char *w)       /* the Latin word at p: its end and its lower-case text */
{
    int n = 0;
    *e = p;
    while (*e < st->n && IS_AZ(st->lc[*e])) { if (n < SLEN - 1) w[n] = (char)st->lc[*e]; n++; (*e)++; }
    if (n == 0 || n >= SLEN) return 0;
    w[n] = '\0';
    return 1;
}

static int is_sep(uint32_t c) { return c == ' ' || c == '-' || c == ',' || c == '.' || c == MK_TOK_LB; }

/* up to three Latin words before pos (nearest first), the separators between them skipped: their starts and ends */
static int tokens_before(const mk_pii_stream *st, int pos, int *ts, int *te)
{
    int nt = 0;
    while (nt < 3) {
        int t = pos - 1, k = 0;
        while (t >= 0 && k < 3 && is_sep(st->cp[t])) { t--; k++; }
        if (!k || t < 0 || !IS_AZ(st->lc[t])) break;
        te[nt] = t + 1;
        while (t > 0 && IS_AZ(st->lc[t - 1])) t--;
        ts[nt] = t; pos = t; nt++;
    }
    return nt;
}

/* The Latin forms: a surname word with the given-name words after it or before it; hyphens, commas, dots, spaces and a line break between
 * the words are ignored, and the given-name words are joined before they are looked up ("Gil dong" is "gildong"). */
static void scan_latin(const mk_pii_stream *st, const nm_query *q, mk_pii_ml *out)
{
    int i = 0, n = st->n, last_end = 0;
    if (!q->nsu || !q->ngv) return;
    while (i < n) {
        int j, si = -1, b = -1, e = -1, gi = -1, backward = 0;
        char w[SLEN], g[SLEN] = "", norm[64];
        if (!IS_AZ(st->lc[i])) { i++; continue; }
        if (!find_tok(st, i, &j, w)) { while (i < n && IS_AZ(st->lc[i])) i++; continue; }
        if (i >= last_end) si = find_s(q->su[0], q->nsu, w);
        if (si >= 0) {
            int p = j, m;
            for (m = 0; m < 3 && e < 0; m++) {                                   /* the given name after the surname */
                int p2 = p, k = 0, q2;
                char t[SLEN];
                while (k < 3 && p2 < n && is_sep(st->cp[p2])) { p2++; k++; }
                if (!k || !find_tok(st, p2, &q2, t) || strlen(g) + strlen(t) >= SLEN) break;
                strcat(g, t);
                if ((gi = find_s(q->gv[0], q->ngv, g)) >= 0) { b = i; e = q2; }
                p = q2;
            }
            if (e < 0) {                                                         /* or before it: "Gildong Hong" */
                int ts[3], te[3], nt = tokens_before(st, i, ts, te);
                for (m = 1; m <= nt && e < 0; m++) {
                    size_t len = 0;
                    int k, x, over = 0;
                    for (k = m - 1; k >= 0 && !over; k--)
                        for (x = ts[k]; x < te[k] && !over; x++) { if (len + 1 >= SLEN) over = 1; else g[len++] = (char)st->lc[x]; }
                    g[over ? 0 : len] = '\0';
                    if (over || ts[m - 1] < last_end) continue;
                    if ((gi = find_s(q->gv[0], q->ngv, g)) >= 0) { b = ts[m - 1]; e = j; backward = 1; }
                }
            }
        }
        if (e >= 0) {
            mk_pii_m *mm;
            int user = si < q->nsu_user && gi < q->ngv_user;
            if (backward) snprintf(norm, sizeof norm, "%s %s", g, w); else snprintf(norm, sizeof norm, "%s %s", w, g);
            mm = emit(out, b, e, user ? MK_CONF_HIGH : MK_CONF_MEDIUM, 'a', user ? VA_LATIN : VA_LATIN_GEN, norm);
            if (!mm) return;
            last_end = e; i = e;
            continue;
        }
        i = j;
    }
}

static void scan_query(const mk_pii_stream *st, const lit_ix *ix, const mk_name_ctx *c, const nm_query *q, mk_pii_ml *out, int a0)
{
    char norm[64];
    int k;
    if (q->nsyl >= 2) {
        enc(norm, sizeof norm, q->syl, q->nsyl);
        scan_lit(st, ix, c, q->syl, q->nsyl, K_NAME, norm, out, a0);
    }
    if (c->promoted) return;                                                      /* exact, spaced, suffix and particle forms only */
    for (k = 0; k < q->nlit; k++) {
        enc(norm, sizeof norm, q->lit[k], q->lit_n[k]);
        scan_lit(st, ix, c, q->lit[k], q->lit_n[k], K_ALIAS, norm, out, a0);
    }
    scan_latin(st, q, out);
    if (q->given_only && q->nsyl - q->sur >= 2) {
        enc(norm, sizeof norm, q->syl + q->sur, q->nsyl - q->sur);
        scan_lit(st, ix, c, q->syl + q->sur, q->nsyl - q->sur, K_GIVEN, norm, out, a0);
    }
    if (q->surname_title && q->sur) {
        enc(norm, sizeof norm, q->syl, q->sur);
        scan_surtitle(st, c, q, norm, out, a0);
    }
}

/* ====================================================================== layers (b) and (c) */

typedef struct { int ns, ne, nsyl, comp; unsigned tcls; } nm_word;

/* The name inside a Hangul word [ws, we): a stem of 2 or 3 syllables after a one-syllable surname (3 or 4 after a compound one), then a
 * chain of suffixes and particles to the end of the word. The longer stem is tried first (정다은이 is 정다은 + 이, not 정다 + 은이). */
static int parse_word(const uint32_t *cp, int ws, int we, nm_word *w)
{
    int len = we - ws, comp = 0, k, order[2], l;
    if (len >= 3) for (k = 0; k < mk_nm_n_compound; k++) if (cp[ws] == MK_NM_S0 + mk_nm_compound[k][0] && cp[ws + 1] == MK_NM_S0 + mk_nm_compound[k][1]) comp = 1;
    if (len < 2 || (!comp && !IS_SUR(cp[ws]))) return 0;
    if (!comp && len >= 3) {                                                      /* surname syllable plus a verb ending of two syllables or more is a verb form, never a name: 한하여, 위하여, 한한다 (WP-2.3);
                                                                                  * one syllable is not enough, 주하 and 서하 are names */
        unsigned vc = 0;
        if (tail_chain_m(cp, ws + 1, we, 0, &vc, MK_NM_VERB)) return 0;
    }
    order[0] = comp ? 4 : 3; order[1] = comp ? 3 : 2;
    for (k = 0; k < 2; k++) {
        unsigned cls = 0;
        l = order[k];
        if (l > len || cp[ws + l - 1] == 0xB2E4u || !tail_chain(cp, ws + l, we, 0, &cls)) continue;      /* a stem that ends in 다 is a dictionary form of a verb (가진다) */
        if (k == 0 && l > 2 && (cp[ws + l - 1] == 0xB2D8u || cp[ws + l - 1] == 0xC528u)) continue;      /* ... and one that ends in 님 or 씨 is a shorter name plus its honorific (강영님) */
        w->ns = ws; w->ne = ws + l; w->nsyl = l; w->comp = comp; w->tcls = cls;
        return 1;
    }
    return 0;
}

static int row_start(const mk_pii_stream *st, int p)
{
    int lim = p > 800 ? p - 800 : 0;
    while (p > lim && st->cp[p - 1] != MK_TOK_LB) p--;
    return p;
}

/* Does a label end at stream position e (spaces between its characters ignored)? want >= 0: only a label that starts at want. */
static int label_end(const mk_pii_stream *st, int e, int want, int *start, const char **text)
{
    int k;
    for (k = 0; k < mk_nm_n_labels; k++) {
        const mk_nm_label *l = &mk_nm_labels[k];
        int j = e, m = l->n - 1;
        while (m >= 0) {
            while (m < l->n - 1 && j > 0 && st->cp[j - 1] == ' ') j--;
            if (j <= 0 || st->lc[j - 1] != l->cp[m]) break;
            j--; m--;
        }
        if (m >= 0 || (l->latin && j > 0 && IS_ALPHA(st->cp[j - 1])) || (want >= 0 && j != want)) continue;
        *start = j; *text = l->text;
        return 1;
    }
    return 0;
}

/* WP-2.3c, class 2: a qualifier of a person label (정보 성명 명 이름 인적사항 내역 ...: the list [qualifier] of ko_name_labels.txt) that ends exactly at e, spaces between its characters ignored. *start gets its first position. */
static int qual_end(const mk_pii_stream *st, int e, int *start)
{
    int k;
    for (k = 0; k < mk_nm_n_quals; k++) {
        const mk_nm_label *l = &mk_nm_quals[k];
        int j = e, m = l->n - 1;
        while (m >= 0) {
            while (m < l->n - 1 && j > 0 && st->cp[j - 1] == ' ') j--;
            if (j <= 0 || st->lc[j - 1] != l->cp[m]) break;
            j--; m--;
        }
        if (m >= 0) continue;
        *start = j;
        return 1;
    }
    return 0;
}

/* Does a person label end at e, also when a qualifier follows it ("신청인 정보", "고객 성명", "계약자 인적사항", "피보험자 명", "작성자명") or stands in brackets after it ("대리인(성명)", "성명(한글)")? The
 * qualifier has to be the last word before e: "고객 정보 보호 정책" ends in 정책, so it is no label, and "고객 정보 보호" has 보호 after the qualifier. want and *start as for label_end (the label's own start). */
static int label_end_q(const mk_pii_stream *st, int e, int want, int *start, const char **text)
{
    int b = e, q, close = 0;
    if (label_end(st, e, want, start, text)) return 1;
    while (b > 0 && st->cp[b - 1] == ' ') b--;
    if (b > 0 && (st->cp[b - 1] == ')' || st->cp[b - 1] == ']')) { close = 1; b--; while (b > 0 && st->cp[b - 1] == ' ') b--; }
    if (!qual_end(st, b, &q)) return 0;
    if (close) {
        while (q > 0 && st->cp[q - 1] == ' ') q--;
        if (q <= 0 || (st->cp[q - 1] != '(' && st->cp[q - 1] != '[')) return 0;
        q--;
    }
    while (q > 0 && st->cp[q - 1] == ' ') q--;
    return q > 0 && label_end(st, q, want, start, text);
}

/* WP-2.3b: does a word that ends in these two syllables name a person (자 or 인 as 者, 人: 발표자, 보고자, 대리인)? Not 상자, 문자, 숫자, 투자, 전자, 분자, 입자, 이자 (a box, letters, figures, an investment ...) and not 법인, 사인. */
static int agent_end(uint32_t before, uint32_t last)
{
    if (last == 0xC790u) return before != 0xC0C1u && before != 0xBB38u && before != 0xC22Bu && before != 0xD22Cu && before != 0xC804u && before != 0xBD84u && before != 0xC785u && before != 0xC774u;
    return last == 0xC778u && before != 0xBC95u && before != 0xC0ACu;
}

/* a label before the word: label, optional colon or bracket, then spaces, one cell gap, or a line break after a colon */
static int label_before_1(const mk_pii_stream *st, int ws, int *strong, const char **text, int *agent)
{
    int p = ws - 1, sep = 0, colon = 0, paren = 0, lb = 0, gap = 0, ls;
    while (AT(p) == ' ') { p--; sep = 1; }
    if (AT(p) == MK_TOK_GAP) { gap = 1; p--; sep = 1; } else if (AT(p) == MK_TOK_LB) { lb = 1; p--; sep = 1; }
    while (AT(p) == ' ') p--;
    if (AT(p) == ':' || AT(p) == ')' || AT(p) == '(') { colon = AT(p) == ':'; paren = !colon; p--; sep = 1; while (AT(p) == ' ') p--; }      /* 담당자(김민수): the bracket opens the name (WP-2.3) */
    if (!sep || (lb && !colon) || p < 0) return 0;
    if (!label_end_q(st, p + 1, -1, &ls, text)) {
        int a;                                                    /* WP-2.3b: a word of three to eight syllables that names a person by its ending (자 인: 발표자, 보고자, 기안자, 대상자; not 법인) is a label like
                                                                   * the list's: with a colon, a bracket or a cell gap it is a form, with a space alone it is a weak label (the rules of eval_word) */
        if (p < 0 || !HS(st->cp[p])) return 0;
        for (a = p; a >= 0 && HS(st->cp[a]); a--) { }
        a++;
        if (p + 1 - a < 3 || p + 1 - a > 8 || !agent_end(st->cp[p - 1], st->cp[p])) return 0;
        *text = NULL;
        if (agent) *agent = 1;
    }
    *strong = colon || paren || gap || lb;
    return 1;
}

/* WP-2.3b (C35): a role, an office or a unit between a label and a name: "참조: 준법감시인 서지후", "담당: 인프라투자팀 박서준". The word has three syllables or more and ends in the syllable of a person (인 자),
 * a post (장 역 원 임 석 관 무) or a unit (팀 부 실 과 처), or in 이사 감사 호사 계사 무사 (변호사, 회계사). 법인 and 회사 end like these and are companies, not offices. A class of words, not a list:
 * what makes it a name is the label before the word and the shape of the word after it. */
static int role_word(const uint32_t *cp, int s, int e)
{
    uint32_t a, b;
    if (e - s < 3 || e - s > 12) return 0;
    a = cp[e - 1]; b = cp[e - 2];
    if (a == 0xC0ACu) return b == 0xC774u || b == 0xAC10u || b == 0xD638u || b == 0xACC4u || b == 0xBB34u;
    if (a == 0xC778u) return b != 0xBC95u;
    return a == 0xC790u || a == 0xC7A5u || a == 0xC5EDu || a == 0xC6D0u || a == 0xC784u || a == 0xC11Du || a == 0xAD00u || a == 0xBB34u || a == 0xD300u || a == 0xBD80u || a == 0xC2E4u || a == 0xACFCu || a == 0xCC98u;
}

/* a Hangul word of two syllables or more, then a colon, then the position ws: the head of a field "보고: ..." whose name is not in the label list */
static int colon_field(const mk_pii_stream *st, int ws)
{
    int p = ws - 1, n = 0;
    while (AT(p) == ' ') p--;
    if (AT(p) != ':') return 0;
    for (p--; AT(p) == ' '; p--) { }
    while (p >= 0 && HS(st->cp[p])) { p--; n++; }
    return n >= 2;
}

/* The label of a name, also across one or two role words. *role is set when the label stands before such a word, not directly before the name. A label that stands directly before the name
 * wins when it is a form (colon, bracket, cell gap, line break); a space-only label directly before it, a job title for instance, gives way to a form label before a longer chain. */
static int label_before(const mk_pii_stream *st, int ws, int *strong, const char **text, int *role)
{
    int p = ws - 1, k, agent = 0, direct = label_before_1(st, ws, strong, text, &agent);
    *role = 0;
    if (direct && *strong) return 1;
    for (k = 0; k < 2; k++) {
        int re, rs, st2 = 0;
        const char *t2 = NULL;
        if (AT(p) != ' ') break;
        while (AT(p) == ' ') p--;
        if (p < 0 || !HS(AT(p))) break;
        re = p + 1;
        for (rs = p; rs > 0 && HS(st->cp[rs - 1]); rs--) { }
        if (!role_word(st->cp, rs, re)) break;
        if (label_before_1(st, rs, &st2, &t2, NULL) && st2) { *strong = 1; *text = t2; *role = 1; return 1; }
        if (colon_field(st, rs)) { *strong = 1; *text = NULL; *role = 1; return 1; }                  /* any field name with a colon: "보고: 법무지원실 육상우" */
        p = rs - 1;
    }
    if (direct && agent) *role = 1;                                                      /* a weak label that is no entry of the list but a word for a person by its ending: Medium, not High */
    return direct;
}

/* ---------------------------------------------------------------------------------------------------- the cell above (WP-1.5) and the approval grid (WP-2.3c, class 1)
 * A name stands under its label ("성명" over "김철수") or under the role of an approval or sign-off grid (결재란, 협조란, 확인란: 담당 | 팀장 | 상무 over 윤재희 | 백승우 | 남도경). The cells are the stretches of a row
 * between two cell gaps. Two cells are in the same column when their text overlaps in x (a grid centres its text, so the left edges of "담당" and "윤재희" differ); a stream without x positions (a plain string) counts
 * the cell gaps of the row instead, as WP-1.5 did. */

/* the x range of the text in stream [a, b) of the row that starts at rs (the page gives the left x of a glyph; the right edge is read off the advance of the last two); 0 when the span holds no text */
static int span_x(const mk_pii_stream *st, int rs, int a, int b, float *x0, float *x1)
{
    int i, ia = -1, ib = -1, k;
    if (a >= b) return 0;
    if (st->xpos) {
        float lo = -1.0f, hi = -1.0f;
        for (i = a; i < b && ia < 0; i++) if (!MK_IS_TOKEN(st->cp[i]) && st->cp[i] != ' ') { lo = st->xpos(st->user, i); if (lo >= 0.0f) ia = i; }
        for (i = b - 1; i >= a && ib < 0; i--) {                                         /* the right edge: the origin of the last glyph plus its advance, read off the glyph before it (a Hangul syllable is as wide as the line is high), else 10 pt */
            float l2;
            if (MK_IS_TOKEN(st->cp[i]) || st->cp[i] == ' ') continue;
            l2 = st->xpos(st->user, i);
            if (l2 < 0.0f) continue;
            hi = l2 + 10.0f;
            if (i > a && !MK_IS_TOKEN(st->cp[i - 1]) && st->cp[i - 1] != ' ') {
                float l1 = st->xpos(st->user, i - 1);
                if (l1 >= 0.0f && l2 - l1 >= 3.0f && l2 - l1 <= 40.0f) hi = l2 + (l2 - l1);
            }
            ib = i;
        }
        if (ia >= 0 && ib >= 0 && hi > lo) { *x0 = lo; *x1 = hi; return 1; }
    }
    for (k = 0, i = rs; i < a; i++) if (st->cp[i] == MK_TOK_GAP) k++;
    *x0 = (float)k; *x1 = (float)k + 0.5f;
    return 1;
}

/* the same column: the x ranges overlap by at least 30 % of the narrower one */
static int x_overlap(float a0, float a1, float b0, float b1)
{
    float ov = (a1 < b1 ? a1 : b1) - (a0 > b0 ? a0 : b0), wa = a1 - a0, wb = b1 - b0, w = wa < wb ? wa : wb;
    return ov > 0.0f && ov >= 0.3f * w;
}

static void trim_span(const mk_pii_stream *st, int *a, int *b)
{
    while (*a < *b && st->cp[*a] == ' ') (*a)++;
    while (*b > *a && st->cp[*b - 1] == ' ') (*b)--;
}

static int is_date_char(uint32_t c) { return (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '/' || c == ':' || c == '~' || c == ',' || c == ' '; }

enum { GK_NONE = 0, GK_ROLE, GK_NAMEISH, GK_STAMP, GK_OTHER };

/* the words of two syllables that stand for a seal next to a name when it is not written as the closing mark (인): 서명, 날인, 직인, 도장 (a lone 인 is a one-syllable piece, which a cell ignores) */
static int is_stamp_word(const uint32_t *cp, int p, int q)
{
    int n = q - p;
    if (n != 2) return 0;
    return (cp[p] == 0xC11Cu && cp[p + 1] == 0xBA85u) || (cp[p] == 0xB0A0u && cp[p + 1] == 0xC778u) || (cp[p] == 0xC9C1u && cp[p + 1] == 0xC778u) || (cp[p] == 0xB3C4u && cp[p + 1] == 0xC7A5u);
}

/* What is the cell [a, b)? GK_ROLE: nothing but one to four labels or role words (담당, 팀장 · 상무, 대표이사, "담 당", 확인(인); the list of labels holds every job title, 검토 승인 결재 기안 협조 합의 확인 ..., and a word
 * of three syllables or more that ends like a post or a unit is a role word as in a label chain: 재무팀, 준법감시인, the departments of a 협조란), with the text of the first label; GK_NAMEISH: only bare names (a
 * word that parses as a name and is no stop word), closing marks and dates, with a name in it (the column of names; the stamp and the date next to a name), *nnames of them; GK_STAMP: only closing marks, words for a seal
 * and dates (a row of stamps or dates is no part of a column of names, and a table that begins under a seal is no sign-off: the search for a header stops there); GK_OTHER: anything else, which stops the search. */
static int cell_kind(const mk_pii_stream *st, int a, int b, const char **text, int *nnames)
{
    int e, words = 0, p, ok = 1, any = 0, nw = 0, k;
    trim_span(st, &a, &b);
    for (k = 0; k < 3; k++) {                                                             /* "담당:", "(담당)", "[팀장]:" */
        if (b > a && st->cp[b - 1] == ':') { b--; trim_span(st, &a, &b); }
        else if (b - a >= 3 && ((st->cp[a] == '(' && st->cp[b - 1] == ')') || (st->cp[a] == '[' && st->cp[b - 1] == ']'))) { a++; b--; trim_span(st, &a, &b); }
        else break;
    }
    if (a >= b) return GK_NONE;
    if (b - a > 40) return GK_OTHER;
    for (e = a; e < b && HS(st->cp[e]); e++) { }
    if (e == b && is_stamp_word(st->cp, a, b)) return GK_STAMP;                           /* 서명 and 날인 are labels ("서명: 홍길동") but a cell with only that holds a seal, not a role */
    for (e = b; ; ) {
        int ls;
        const char *t = NULL;
        if (!label_end_q(st, e, -1, &ls, &t) || ls < a) {
            int r0 = e;
            nm_word rw;
            while (r0 > a && HS(st->cp[r0 - 1])) r0--;
            if (r0 == e || !role_word(st->cp, r0, e) || st->cp[e - 1] == 0xCC98u) break;          /* 처 is a place (연락처, 거래처, 소재지: the column of a table holds companies and numbers), not a department of an approval grid */
            if (parse_word(st->cp, r0, e, &rw) && IS_GIV(st->cp[e - 1])) break;       /* 임재원, 김민석 end like a post (원 석) and are names: a word that reads as a name is no role */
            ls = r0; t = NULL;
        }
        if (!words && text) *text = t;
        words++; e = ls;
        while (e > a && (st->cp[e - 1] == ' ' || st->cp[e - 1] == '/' || st->cp[e - 1] == ',' || st->cp[e - 1] == '.' || st->cp[e - 1] == '(' || st->cp[e - 1] == ')' || st->cp[e - 1] == '-' || st->cp[e - 1] == '&')) e--;
        if (e <= a) return GK_ROLE;
        if (words >= 4) break;
    }
    for (p = a; p < b && ok; ) {                                                          /* names, closing marks and dates only */
        int len = 0, q;
        nm_word w;
        if (st->cp[p] == ' ') { p++; continue; }
        if (closer_at(st, p, &len)) { p += len; any = 1; continue; }
        if (HS(st->cp[p])) {                                                          /* a bare name: a word that parses as a name and is no stop word ("구분", "비고" are headers); or the word for a seal */
            for (q = p; q < b && HS(st->cp[q]); q++) { }
            if (is_stamp_word(st->cp, p, q)) { p = q; any = 1; continue; }
            if (q - p == 1) { p = q; continue; }                                      /* a piece of the 결재 that a grid writes one character per line, or a lone syllable ("외"): neither a name nor a header */
            if (!parse_word(st->cp, p, q, &w) || stopped(NULL, st->cp, p, q)) ok = 0;
            nw++; p = q; any = 1;
            continue;
        }
        if (is_date_char(st->cp[p])) { p++; any = 1; continue; }
        ok = 0;
    }
    if (nnames) *nnames = nw;
    return ok && any ? (nw ? GK_NAMEISH : GK_STAMP) : GK_OTHER;
}

static int is_frag(const mk_pii_stream *st, int a, int b)       /* one Hangul syllable: a piece of the "결재" that a grid writes one character per line */
{
    trim_span(st, &a, &b);
    return b - a == 1 && HS(st->cp[a]);
}

/* the role cells of the row [ps, pe) (one-syllable pieces left out) */
static int count_roles(const mk_pii_stream *st, int ps, int pe)
{
    int c0, n = 0;
    for (c0 = ps; c0 <= pe; ) {
        int ce = c0, a, b;
        const char *t = NULL;
        while (ce < pe && st->cp[ce] != MK_TOK_GAP) ce++;
        a = c0; b = ce;
        trim_span(st, &a, &b);
        if (a < b && !is_frag(st, a, b) && cell_kind(st, a, b, &t, NULL) == GK_ROLE) n++;
        c0 = ce + 1;
    }
    return n;
}

/* Does the row of the word at ws hold another word of three syllables or more that reads as a name? A grid of signers has names of three syllables; a two-syllable word in a row of other words is more often
 * a state ("공람", "반려") than a name, so a two-syllable word under a role needs a longer name beside it (WP-2.3c rework). */
static int row_has_long_name(const mk_pii_stream *st, int ws)
{
    int rs = row_start(st, ws), i = rs;
    while (i < st->n && st->cp[i] != MK_TOK_LB && st->cp[i] != MK_TOK_PAGE_END) {
        int a, b;
        nm_word w;
        if (!HS(st->cp[i])) { i++; continue; }
        a = i;
        while (i < st->n && HS(st->cp[i])) i++;
        b = i;
        if (a != ws && b - a >= 3 && parse_word(st->cp, a, b, &w) && w.nsyl >= 3 && !stopped(NULL, st->cp, a, b)) return 1;
    }
    return 0;
}

/* 1.1: the labels of the columns, one entry for each cell of a column of names that was looked at. A name takes over what the cell above it has, so that a long list costs one row for each name, and the label at the top
 * of the page holds for all of them: five rows were read before, and from the sixth person on a list had only what the sweep knows. */
typedef struct { const char *text; int cs, ce, rs, nrole, set, run, thru; float x0, x1; } nm_col;      /* the cell [cs, ce) in the row at rs; x0, x1: where its label stands; set: 1 a label (text may be NULL), 0 none; run: the cells that are no names, this one and those directly above it; thru: any of them on the way */
typedef struct { nm_col *a; int n, cap, *at; } nm_cols;                             /* at: per stream position, the entry of the cell that begins there, plus 1 */

static void cols_free(nm_cols *m) { free(m->a); free(m->at); memset(m, 0, sizeof *m); }

/* The labels that say nothing but "name": a word below one is a name in a form ("성명: ..."), whatever its syllables are, and below them a cell with something else does not end the column. */
static int is_name_label(const char *text)
{
    static const char *const k[] = { "성명", "이름", "성함", "고객명", "사원명", "Name" };
    size_t i;
    for (i = 0; text && i < sizeof k / sizeof *k; i++) if (strcmp(text, k[i]) == 0) return 1;
    return 0;
}

/* A cell that is no name in a row of a list: a name that the tables do not have (이빛나라, John Smith), "공석", a dash. A digit in another cell of the row tells such a row from the header of the next table. */
static int is_list_row(const mk_pii_stream *st, int ps, int pe, int a, int b)
{
    int i, own = 0, other = 0;
    if (b - a > 20) return 0;
    for (i = ps; i < pe; i++) if (st->cp[i] >= '0' && st->cp[i] <= '9') { if (i >= a && i < b) own = 1; else other = 1; }
    return other && !own;
}

/* The next cell above the cell [a, b) of the row at rs that overlaps it, up to five rows up: a row with nothing in the column (the "결재" at the left of a grid, a date row, the second line of an address) is passed over. A label, a
 * role: 1, with *text and *nrole. Another cell that may belong to the column: 2, with *c (its run is 1 when it holds something else than a name). 0: none, or a cell that ends the search. */
static int cell_above(const mk_pii_stream *st, int rs, float x0, float x1, nm_col *c)
{
    int hop, cur;
    memset(c, 0, sizeof *c);
    for (hop = 0, cur = rs; hop < 5 && cur > 0; hop++) {
        int pe = cur - 1, ps = row_start(st, pe), cs, found = 0;
        for (cs = ps; cs <= pe; ) {
            int ce = cs, a, b;
            float y0, y1;
            while (ce < pe && st->cp[ce] != MK_TOK_GAP) ce++;
            a = cs; b = ce;
            trim_span(st, &a, &b);
            if (a < b && span_x(st, ps, a, b, &y0, &y1) && x_overlap(x0, x1, y0, y1)) {
                const char *t2 = NULL;
                int k = cell_kind(st, a, b, &t2, NULL);
                if (k == GK_ROLE) { c->text = t2; c->nrole = count_roles(st, ps, pe); c->set = 1; c->x0 = y0; c->x1 = y1; return 1; }
                if (k == GK_OTHER || (k == GK_STAMP && b - a == 1 && st->cp[a] == '-')) {
                    if (!is_list_row(st, ps, pe, a, b)) return 0;
                    if (!found) c->run = 1;
                } else if (k == GK_STAMP) return 0;
                else c->run = 0;
                if (!found || !c->run) { c->cs = a; c->ce = b; c->rs = ps; }
                found = 1;
            }
            cs = ce + 1;
        }
        if (found) return 2;
        cur = ps;
    }
    return 0;
}

/* A name under a label or a role: the cell above the candidate [ws, we) in the same column (x overlap), and above that the cells of the column up to its label. A cell with bare names (a column of names; the name above) is
 * passed over, and under a label that says "name" also up to two cells in a row that hold something else in a list; a cell that is a label or a role is the answer; any other text, a stamp or a date stops the search. */
static int label_above(const mk_pii_stream *st, nm_cols *m, int ws, int we, int strict, const char **text, int *nrole)
{
    int p = ws - 1, rs, r0, k, n0, res;
    nm_col c;
    float x0, x1, w0, w1;
    if (nrole) *nrole = 0;
    if (!strict) {
        while (p >= 0 && AT(p) == ' ') p--;
        if (p >= 0 && AT(p) != MK_TOK_LB && AT(p) != MK_TOK_GAP) return 0;
    }
    rs = row_start(st, ws);
    if (strict) {                                                              /* the cell holds names, stamps and dates only, after labels and pieces of a label that it may begin with ("결재 류다솜 남빈": narrow cells that run into one);
                                                                                * a paragraph that begins with a noun under a role row is no name */
        int ca = ws, cb = we, q;
        while (ca > rs && st->cp[ca - 1] != MK_TOK_GAP) ca--;
        while (cb < st->n && st->cp[cb] != MK_TOK_GAP && st->cp[cb] != MK_TOK_LB && st->cp[cb] != MK_TOK_PAGE_END) cb++;
        for (q = ca; q < ws; ) {                                               /* what stands before the candidate in its cell: labels, one-syllable pieces, names, stamps, dates */
            int e2, ls2;
            const char *t2 = NULL;
            while (q < ws && st->cp[q] == ' ') q++;
            if (q >= ws) break;
            for (e2 = q; e2 < ws && HS(st->cp[e2]); e2++) { }
            if (e2 > q && (e2 - q == 1 || (label_end_q(st, e2, q, &ls2, &t2) && ls2 == q))) { q = e2; continue; }
            if (cell_kind(st, q, ws, NULL, &k) != GK_NAMEISH) return 0;
            break;
        }
        if (cell_kind(st, ws, cb, NULL, &k) != GK_NAMEISH) return 0;
    }
    if (!span_x(st, rs, ws, we, &x0, &x1)) return 0;
    if (!m->at) { m->at = (int *)calloc((size_t)st->n + 1, sizeof *m->at); if (!m->at) return 0; }
    n0 = m->n; r0 = rs; w0 = x0; w1 = x1;
    for (;;) {                                                                 /* up the column, as far as it is not known yet; each new cell is an entry */
        res = cell_above(st, rs, x0, x1, &c);
        if (res != 2) break;
        if ((k = m->at[c.cs]) != 0) { c = m->a[k - 1]; break; }
        if (m->n == m->cap) {
            int nc = m->cap ? m->cap * 2 : 64;
            nm_col *na = (nm_col *)realloc(m->a, (size_t)nc * sizeof *na);
            if (!na) break;
            m->a = na; m->cap = nc;
        }
        m->a[m->n++] = c;
        m->at[c.cs] = m->n;
        rs = c.rs;
        if (!span_x(st, rs, c.cs, c.ce, &x0, &x1)) { res = 0; memset(&c, 0, sizeof c); break; }
    }
    if (res == 2 && !m->at[c.cs]) memset(&c, 0, sizeof c);                     /* out of memory: no label */
    for (k = m->n - 1; k >= n0; k--) {                                         /* and down again: every cell takes over what the one above it has */
        nm_col *e = &m->a[k];
        int run = e->run ? c.run + 1 : 0;
        e->text = c.text; e->nrole = c.nrole; e->x0 = c.x0; e->x1 = c.x1; e->run = run; e->thru = c.thru || run > 0;
        e->set = c.set && run <= 2 && (!e->thru || is_name_label(c.text));
        c = *e;
    }
    if (!c.set) return 0;
    if (!x_overlap(w0, w1, c.x0, c.x1)) {                                      /* the cells in between are wider than the word, and their label is not above it ("복사기 성장률" under "발신"): the word looks up for itself, as far as before */
        for (k = 0; k < 5 && (res = cell_above(st, r0, w0, w1, &c)) == 2 && !c.run; k++) r0 = c.rs;
        if (res != 1) return 0;
    }
    *text = c.text;
    if (nrole) *nrole = c.nrole;
    return 1;
}

/* WP-2.3c, class 1, the second form: a name in a row of names that stands directly under a row of roles, whatever the x positions say (names right-aligned under left-aligned roles; a role row with a label
 * cell more than the name row; a stream without positions). The role row holds at least two role cells and at most one other cell of more than one syllable (the title of the form shares the baseline); a row
 * or two above it that hold one cell only (the "결재" at the left of a grid) are passed over; the candidate's own row holds nothing but names, stamps, dates and one-syllable pieces, and no more names
 * than the role row has roles. A role row with no names under it, a name row under a header that is not made of roles (금액 기간 비고), a table row with other words in it give nothing. */
static int grid_row(const mk_pii_stream *st, int ws, const char **text, int *nrole_out)
{
    int p = ws - 1, rs, re, cs, nname = 0, cur, skip, found = 0, nrole = 0;
    if (nrole_out) *nrole_out = 0;
    while (p >= 0 && AT(p) == ' ') p--;
    if (p >= 0 && AT(p) != MK_TOK_LB && AT(p) != MK_TOK_GAP) return 0;
    rs = row_start(st, ws);
    for (re = ws; re < st->n && st->cp[re] != MK_TOK_LB && st->cp[re] != MK_TOK_PAGE_END; re++) { }
    for (cs = rs; cs <= re; ) {
        int ce = cs, a, b, k, nn = 0;
        const char *t = NULL;
        while (ce < re && st->cp[ce] != MK_TOK_GAP) ce++;
        a = cs; b = ce;
        trim_span(st, &a, &b);
        if (a < b && !is_frag(st, a, b)) {
            k = cell_kind(st, a, b, &t, &nn);
            if (k != GK_NAMEISH && k != GK_STAMP) return 0;
            nname += nn;
        }
        cs = ce + 1;
    }
    if (nname < 1) return 0;
    for (skip = 0, cur = rs; skip < 3 && cur > 0 && !found; skip++) {
        int pe = cur - 1, ps = row_start(st, pe), ncell = 0, nother = 0, c0;
        const char *first = NULL;
        nrole = 0;
        for (c0 = ps; c0 <= pe; ) {
            int ce = c0, a, b;
            const char *t = NULL;
            while (ce < pe && st->cp[ce] != MK_TOK_GAP) ce++;
            a = c0; b = ce;
            trim_span(st, &a, &b);
            if (a < b && !is_frag(st, a, b)) {
                ncell++;
                if (cell_kind(st, a, b, &t, NULL) == GK_ROLE) { if (!nrole++) first = t; } else nother++;
            }
            c0 = ce + 1;
        }
        if (nrole >= 2 && nother <= 1) { found = 1; *text = first; }
        else if (ncell > 1) return 0;
        else cur = ps;
    }
    if (found && nname <= nrole) { if (nrole_out) *nrole_out = nrole; return 1; }
    return 0;
}

/* 1.1: 배상 at stream position p closes its line: it ends its word, and after it come at most one full stop, then only spaces and then the end of the stream, the line or the page, a cell gap or a bracket ("(인)") */
static int baesang_closes(const mk_pii_stream *st, int p)
{
    int q;
    if (AT(p) != 0xBC30u || AT(p + 1) != 0xC0C1u || HS(AT(p + 2))) return 0;
    q = p + 2;
    if (AT(q) == '.') q++;
    while (AT(q) == ' ') q++;
    return q >= st->n || AT(q) == MK_TOK_LB || AT(q) == MK_TOK_PAGE_END || AT(q) == MK_TOK_GAP || AT(q) == '(';
}

/* 1.1: "배상" closes a letter (홍길동 배상) and is also the word for damages (배상 책임): it is an honorific only where it closes its line. cls: the classes of the chain of suffixes [a, b) at the end of a word; they are returned without
 * an honorific that only a 배상 elsewhere gave */
static unsigned baesang_cls(const mk_pii_stream *st, int a, int b, unsigned cls)
{
    uint32_t rest[24];
    unsigned other = 0;
    int i, p, n = 0;
    for (p = a; p + 1 < b && !(AT(p) == 0xBC30u && AT(p + 1) == 0xC0C1u); p++) { }
    if (p + 1 >= b || baesang_closes(st, p)) return cls;
    for (i = a; i < b && n < 24; i++) if (i != p && i != p + 1) rest[n++] = st->cp[i];
    tail_chain(rest, 0, n, 0, &other);
    return (cls & ~(unsigned)MK_NM_HON) | (other & MK_NM_HON);
}

/* honorifics, closing words and job titles after the name: attached (from se, the end of the name), or in the next word after one space */
static unsigned after_classes(const mk_pii_stream *st, const nm_word *w, int se, int we)
{
    unsigned cls = baesang_cls(st, se, we, w->tcls);
    int p = we, q;
    cls |= (unsigned)closer_at(st, p, NULL);
    if (AT(p) == ' ') {
        p++;
        cls |= (unsigned)closer_at(st, p, NULL);
        if (HS(AT(p))) {
            unsigned c2 = 0;
            for (q = p; q < st->n && HS(st->cp[q]); q++) { }
            if (tail_chain(st->cp, p, q, 0, &c2)) cls |= baesang_cls(st, p, q, c2);
        }
    }
    return cls & (MK_NM_HON | MK_NM_TITLE);
}

/* A name after a comma that follows another name of this scan ("참석자: 김지영, 박수빈", "한상철 위원, 오세훈 위원"): the people of a list. Only the Hangul of a title or honorific may stand between the earlier
 * name and the comma (WP-2.3). */
static int list_before(const mk_pii_stream *st, const mk_pii_ml *out, int from, int ws)
{
    int p = ws - 1, k;
    while (AT(p) == ' ') p--;
    if (AT(p) != ',' && AT(p) != 0x3001u && AT(p) != 0x318Du && AT(p) != '/' && AT(p) != '&' && AT(p) != 0xBC0Fu &&
        !(AT(p) == '.' && p == ws - 1 && HS(AT(p - 1)))) return 0;      /* , 、 ㆍ / & and 및; the middle dot of a list is a full stop in the stream (the normaliser folds it), so a dot with no space on either side */
    p--;
    while (AT(p) == ' ') p--;
    for (k = out->n - 1; k >= from; k--) {
        const mk_pii_m *m = &out->a[k];
        int j;
        if (m->type != MK_PII_NAME || m->layer != 'b' || m->end > p + 1) continue;
        for (j = m->end; j <= p; j++) if (!HS(AT(j)) && AT(j) != ' ' && AT(j) != '(' && AT(j) != ')') return 0;
        return p + 1 - m->end <= 12;
    }
    return 0;
}

/* The syllables that end the modifier form of a verb or adjective (우수한, 반영한, 처리할, 완료된): a word that ends in one is not a name unless a form or a title says so (WP-2.3). */
static int is_modifier_end(uint32_t c) { return c == 0xD55Cu || c == 0xD560u || c == 0xB41Cu || c == 0xB420u || c == 0xD568u; }


/* A Latin rendering of the name beside the word, in brackets: "Kim Minji (김민지)", "박정훈 (Park Junghoon)": the Latin words must hold a spelling of the word's surname (so that
 * "Adjustment Plan (조정안)" is not a name). tokens are the Latin words of [from, to) in the stream, nearest to `pos` first when before is set. */
static int latin_has_surname(const mk_pii_stream *st, const uint32_t *wp, const nm_word *w, int from, int to)
{
    spell ss;
    int p = from, ntok = 0, k;
    surname_sp(&ss, wp[w->ns], w->comp ? wp[w->ns + 1] : 0);
    while (p < to) {
        char tok[SLEN];
        int e, n = 0;
        if (!IS_AZ(st->lc[p])) { p++; continue; }
        while (p + n < to && IS_AZ(st->lc[p + n]) && n < SLEN - 1) { tok[n] = (char)st->lc[p + n]; n++; }
        tok[n] = '\0';
        e = p + n;
        ntok++;
        for (k = 0; k < ss.n; k++) if (strcmp(tok, ss.w[k]) == 0) return 1;
        p = e;
    }
    (void)ntok;
    return 0;
}

/* Name in brackets (WP-2.3 follow-up): "(김민지) 변호사" and "Kim Minji (김민지)", or the name followed by its Latin rendering and a title, "박정훈 (Park Junghoon) 이사", or by the rendering alone
 * "박정훈 (Park Junghoon)". A bracket between the name and its title, or a Latin rendering with the surname, is as strong as a label. */
static int bracket_evidence(const mk_pii_stream *st, const uint32_t *wp, const nm_word *w, int ws, int we)
{
    int p, q, e;
    if (AT(ws - 1) == '(' && AT(we) == ')') {
        for (p = we + 1; AT(p) == ' '; p++) { }
        if (HS(AT(p))) {                                                             /* a title or an honorific after the bracket */
            unsigned cls = 0;
            for (q = p; q < st->n && HS(st->cp[q]); q++) { }
            if (tail_chain(st->cp, p, q, 0, &cls) && (baesang_cls(st, p, q, cls) & (MK_NM_HON | MK_NM_TITLE))) return 1;
        }
        for (p = ws - 2; p >= 0 && AT(p) == ' '; p--) { }                              /* Latin words just before the bracket */
        if (p >= 0 && IS_ALPHA(AT(p))) {
            int to = p + 1;
            for (q = p; q > 0 && q > p - 40 && (IS_ALPHA(AT(q - 1)) || AT(q - 1) == ' ' || AT(q - 1) == '-' || AT(q - 1) == ','); q--) { }
            if (latin_has_surname(st, wp, w, q, to)) return 1;
        }
        return 0;
    }
    for (p = we; AT(p) == ' '; p++) { }
    if (AT(p) != '(' || !IS_ALPHA(AT(p + 1))) return 0;
    for (e = p + 1; e < st->n && e < p + 40 && (IS_ALPHA(AT(e)) || AT(e) == ' ' || AT(e) == '-' || AT(e) == ','); e++) { }
    if (AT(e) != ')') return 0;
    if (latin_has_surname(st, wp, w, p + 1, e)) return 1;                           /* "박정훈 (Park Junghoon)" */
    for (p = e + 1; AT(p) == ' '; p++) { }
    if (HS(AT(p))) {                                                                 /* "박정훈 (Latin) 이사" */
        unsigned cls = 0;
        for (q = p; q < st->n && HS(st->cp[q]); q++) { }
        if (tail_chain(st->cp, p, q, 0, &cls) && (baesang_cls(st, p, q, cls) & (MK_NM_HON | MK_NM_TITLE))) return 1;
    }
    return 0;
}

/* WP-2.3c, class 3: a name beside its own number. The word is followed on the same row by a 주민등록번호 or a mobile number that is itself a hit (st->anc, filled by mk_pii_run_matchers): directly, after
 * up to four of the separators of a list or a bracket ("김하린 (930412-2xxxxxx)", "백도윤, 010-1234-5678", "성명 미상: 진우람 / 851103-1xxxxxx", "홍길동 | 010-..." in a table row), or after one word that names the number
 * ("홍길동 연락처 010-...", "김하린 주민등록번호 930412-..."). A number of a person next to a word that looks like a name is strong evidence that it is that person's name. A landline, a representative number and
 * a number with a reference label are no anchors (mk_pii_run_matchers leaves them out); the stop words, the roles and the company endings are turned away by eval_word before this is asked. */
static const char *const k_numlab[] = { "연락처", "전화번호", "전화", "휴대폰", "핸드폰", "휴대전화", "모바일", "직통", "주민등록번호", "주민번호", "외국인등록번호", "tel", "mobile", "hp", "h.p", NULL };

static int num_sep(uint32_t c) { return c == ' ' || c == MK_TOK_GAP || c == ',' || c == ':' || c == ';' || c == '(' || c == '[' || c == '/' || c == '|' || c == '-' || c == 0x260Eu || c == 0x260Fu || c == 0x2706u; }      /* ☎ ☏ ✆ */

static int anchor_at(const mk_pii_stream *st, int q)                 /* the kind of the number that begins at q (1 주민등록번호, 2 mobile), 0 for none */
{
    int lo = 0, hi = st->nanc - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (st->anc[mid].begin == q) return st->anc[mid].kind;
        if (st->anc[mid].begin < q) lo = mid + 1; else hi = mid - 1;
    }
    return 0;
}

static int word_at(const mk_pii_stream *st, int p, const char *w)
{
    const char *q = w;
    uint32_t c;
    int i = p;
    while ((c = mk_utf8_next(&q)) != 0) { if (i >= st->n || st->lc[i] != c) return 0; i++; }
    return i;
}

/* A separator that a list or a table puts between a person and the number (comma, colon, semicolon, bracket, slash, bar, cell gap) is strong; a space, a hyphen or a telephone sign alone is weak: "문자 010-..." and "허준 010-..." look alike. */
static int num_strong(uint32_t c) { return c == MK_TOK_GAP || c == ',' || c == ':' || c == ';' || c == '(' || c == '[' || c == '/' || c == '|'; }

/* An identity card gives no label: the name has a row of its own, perhaps with the same name in Hanja in brackets after it, and the next row begins with the 주민등록번호 ("홍길동(洪吉東)" over "800101-2345678"). */
static int card_evidence(const mk_pii_stream *st, int ws, int we)
{
    int p = we, k;
    if (ws > 0 && AT(ws - 1) != MK_TOK_LB && AT(ws - 1) != MK_TOK_PAGE_END) return 0;
    while (AT(p) == ' ') p++;
    if (AT(p) == '(') for (k = 0; k < 12 && p < st->n && AT(p) != MK_TOK_LB && AT(p) != MK_TOK_PAGE_END; k++) p++;
    return AT(p) == MK_TOK_LB && anchor_at(st, p + 1) == 1;
}

/* 0: no number of a person after the word; 1: one after a strong separator, after a word that names the number, or with no separator at all; 2: after a space, a hyphen or a telephone sign alone. A name in its own
 * brackets ("(백도윤) 010-1234-5678") is read as the name followed by the number. ws, we: the word. *kind: the kind of the number (1 주민등록번호, 2 mobile); *colon: a colon stands between the word and the number. */
static int number_evidence(const mk_pii_stream *st, int ws, int we, int *kind, int *colon)
{
    int p = we, n = 0, k, strong = 0, a;
    *kind = 0; *colon = 0;
    if (st->nanc <= 0 || !st->anc) return 0;
    if (card_evidence(st, ws, we)) { *kind = 1; return 1; }
    if (((AT(we) == ')' && AT(ws - 1) == '(') || (AT(we) == ']' && AT(ws - 1) == '[')) && !HS(AT(ws - 2)) && !IS_ALPHA(AT(ws - 2)) && !(AT(ws - 2) >= '0' && AT(ws - 2) <= '9')) { p++; strong = 1; }      /* a bracket stuck to the word before it ("밖(아래):") qualifies that word */
    while (n < 4 && num_sep(AT(p))) { if (num_strong(AT(p))) strong = 1; if (AT(p) == ':') *colon = 1; p++; n++; }
    if ((a = anchor_at(st, p)) != 0) { *kind = a; return n && !strong ? 2 : 1; }          /* with no separator at all too: the runs of a page that spaces its words by position only ("백도윤010-1234-5678") */
    if (!n) return 0;
    for (k = 0; k_numlab[k]; k++) {
        int e = word_at(st, p, k_numlab[k]);
        if (!e) continue;
        for (n = 0; n < 3 && num_sep(AT(e)); n++) e++;
        if (n && (a = anchor_at(st, e)) != 0) { *kind = a; return 1; }
    }
    return 0;
}

/* the last syllable of a room, an office, a shop, a hall or a "before" (관리실, 사무소, 주차장, 변경전): a word of three syllables or more that ends in one is a place or a marker, never a person (a name does not end in them) */
static int is_place_end(uint32_t c) { return c == 0xC2E4u || c == 0xC18Cu || c == 0xC810u || c == 0xC7A5u || c == 0xC804u; }

/* 1.1: a district of an address ("경기도 성남시", "서울 마포구 월드컵로 12"), which the sweep would list as a name. Only with its own ending (마포 is a 구, 강진 is not: 강진구 is a person) and only beside another part of
 * an address: a word that begins with a place and ends in 시 군 구 도 (or is the bare place before it), or a road or a neighbourhood with a number after it. */
static int is_district_end(uint32_t c) { return c == 0xC2DCu || c == 0xAD70u || c == 0xAD6Cu || c == 0xB3C4u; }
static int is_gu(const uint32_t *w)
{
    static const uint16_t gu[][2] = { { 0xC885, 0xB85C }, { 0xC6A9, 0xC0B0 }, { 0xC131, 0xB3D9 }, { 0xAD11, 0xC9C4 }, { 0xC911, 0xB791 }, { 0xC131, 0xBD81 }, { 0xAC15, 0xBD81 }, { 0xB3C4, 0xBD09 }, { 0xB178, 0xC6D0 }, { 0xC740, 0xD3C9 },
        { 0xB9C8, 0xD3EC }, { 0xC591, 0xCC9C }, { 0xAC15, 0xC11C }, { 0xAD6C, 0xB85C }, { 0xAE08, 0xCC9C }, { 0xB3D9, 0xC791 }, { 0xAD00, 0xC545 }, { 0xC11C, 0xCD08 }, { 0xAC15, 0xB0A8 }, { 0xC1A1, 0xD30C }, { 0xAC15, 0xB3D9 } };      /* 종로 .. 강동: the districts of Seoul with a name of two syllables */
    size_t i;
    for (i = 0; i < sizeof gu / sizeof *gu; i++) if (w[0] == gu[i][0] && w[1] == gu[i][1]) return 1;
    return 0;
}
static int place_word(const uint32_t *w, int n, int bare)
{
    int k;
    if (n < 2 || n > 8) return 0;
    for (k = 2; k <= n && k <= 4; k++) if (stop_find(mk_nm_nonperson, mk_nm_n_nonperson, w, k) == 3) return k == n ? bare : is_district_end(w[n - 1]);
    return 0;
}
static int address_word(const mk_pii_stream *st, int ws, int we, const uint32_t *w, int n)
{
    int a, b;
    for (b = ws; b > 0 && AT(b - 1) == ' '; b--) ;
    for (a = b; a > 0 && HS(AT(a - 1)); a--) ;
    if (b < ws && (w[n - 1] == 0xB85Cu || w[n - 1] == 0xAE38u) && place_word(st->cp + a, b - a, 0)) {        /* a road: 강동구 천호대로 7 */
        for (b = we; AT(b) == ' '; b++) ;
        return AT(b) >= '0' && AT(b) <= '9';
    }
    if (n != 3 || !place_word(w, 3, 0) || (w[2] == 0xAD6Cu && !is_gu(w))) return 0;
    if (w[2] == 0xC2DCu || (w[2] == 0xB3C4u && ((w[0] == 0xACBDu && w[1] == 0xAE30u) || (w[0] == 0xAC15u && w[1] == 0xC6D0u)))) return 1;      /* 성남시, 경기도, 강원도: also in a cell of its own */
    if (b < ws && place_word(st->cp + a, b - a, 1)) return 1;
    for (a = we; AT(a) == ' '; a++) ;
    for (b = a; b < st->n && HS(st->cp[b]); b++) ;
    if (a == we || b - a < 2) return 0;
    if (place_word(st->cp + a, b - a, 0)) return 1;
    a = b;                                                                                    /* 월드컵로 12, 테헤란로12길 3, 역삼동 45 */
    if (st->cp[b - 1] != 0xB85Cu && st->cp[b - 1] != 0xAE38u && st->cp[b - 1] != 0xB3D9u && st->cp[b - 1] != 0xC74Du && st->cp[b - 1] != 0xBA74u) return 0;
    while (AT(a) == ' ') a++;
    return AT(a) >= '0' && AT(a) <= '9';
}

/* One Hangul word, or a compound surname and the word after it written with a space ("황보 승현"): wp holds its n syllables, map (NULL for a plain word) the stream position of each,
 * ws and we its stream range. Returns 1 when a name was reported. allow_sweep is 0 for the spaced form, which is only read where a form, an honorific, a title, a list or a bracket says it is a name. */
static int eval_word(const mk_pii_stream *st, const mk_name_ctx *c, nm_cols *cols, mk_pii_ml *out, int a0, int a1, const uint32_t *wp, int n, const int *map, int ws, int we, int allow_sweep)
{
    int given_ok, all_giv, any_giv = 0, gi, last_giv, modifier, namelike, gridlike, nev, nkind, ncolon, gn = 0, lab = 0, strong = 0, role = 0, var = -1, sb, se, sk;
    mk_conf conf = 0;
    const char *label = NULL;
    nm_word w;
    char norm[40];
    mk_pii_m *mm;
    if (n < 2 || !parse_word(wp, 0, n, &w)) return 0;
    if (n == 2 && !map && wp[0] == 0xC8FCu && wp[1] == 0xBBFCu && AT(we) == ' ' && AT(we + 1) == 0xB4F1u) return 0;      /* 1.1: "주민 등 록번호": the label of the number, taken apart by the recognition of a scan */
    if ((sk = stop_kind(c, wp, 0, n)) == 1) {                                                  /* 1.1: on an identity card a word of three common name syllables over the number is the name, also when it begins like a noun (신원하) */
        if (!(c->context && !map && n == 3 && w.nsyl == 3 && !w.comp && IS_GIV(wp[1]) && IS_GIV(wp[2]) && st->nanc > 0 && st->anc && card_evidence(st, ws, we))) return 0;
        sk = 2;
    }
    sb = map ? map[w.ns] : ws + w.ns;
    se = map ? map[w.ne - 1] + 1 : ws + w.ne;
    if (overlaps(out, a0, a1, sb, se)) return 0;
    given_ok = w.nsyl == 3 && !w.comp && IS_GIV(wp[1]) && IS_GIV(wp[2]);
    for (gi = w.ns + (w.comp ? 2 : 1), all_giv = gi < w.ne; gi < w.ne; gi++) { if (!IS_GIV(wp[gi])) all_giv = 0; else any_giv = 1; }
    last_giv = IS_GIV(wp[w.ne - 1]);
    modifier = is_modifier_end(wp[w.ne - 1]);
    namelike = !modifier && ((w.nsyl >= 3 && last_giv) || (w.nsyl == 2 && all_giv));          /* a word that can be a name, for the triggers that need a person next to it, not a form */
    gridlike = !modifier && (w.nsyl == 2 ? all_giv : any_giv) && !nonperson(wp, 0, n);                                /* WP-2.3c rework: under a role a word of three syllables needs one common given-name syllable, a word of two needs its one (오픈 has none) */
    if (c->context) {
        /* A label followed by a colon, a bracket, a cell gap or a line break is a form; a label followed by a space alone may be running prose ("신청인 명의로", "고객 민원을"):
         * there every syllable after the surname must be a common given-name syllable, which a noun with its case particle (을 를 로 의 만) seldom is, and the word must not end
         * in the ending of a modifier (C20, WP-2.3). A word that fails only on a rare syllable inside it ("신청인 박쿠민") is still shown, as Low and unchecked: a name with a label is never silently dropped. */
        lab = label_before(st, ws, &strong, &label, &role);
        if (lab && role && !namelike) lab = strong = role = 0;                              /* a role word between the label and the word: the word must look like a name (WP-2.3b) */
        if (lab && role && !strong && (w.tcls & MK_NM_PART)) lab = role = 0;               /* a weak label that is a word for a person by its ending, and a case particle on the word: a sentence, not a form ("관리인 조정안을 제출한다") */
        if (lab && (strong || (w.nsyl >= 3 && all_giv && !modifier))) { conf = given_ok && !role ? MK_CONF_HIGH : MK_CONF_MEDIUM; var = VB_LABEL; }
        else if (gridlike && (label_above(st, cols, ws, we, 1, &label, &gn) || grid_row(st, ws, &label, &gn))) { conf = (w.nsyl >= 3 || gn < 2 || row_has_long_name(st, ws)) ? MK_CONF_MEDIUM : MK_CONF_LOW; var = VB_ABOVE; }      /* a word of two syllables in a row of roles with no name of three beside it: shown, Low, unchecked */
        else if (w.nsyl >= 2) {                                                       /* an honorific or a closing mark names a person whatever the length of the name (WP-2.3: 강영님); the rest needs three syllables */
            unsigned cls = after_classes(st, &w, se, we);
            if (cls & MK_NM_HON) {
                conf = MK_CONF_MEDIUM; var = VB_HONOR;
                /* 1.1: "배상" closes a letter (홍길동 배상) and is also the word for damages (피해 배상): where it is the honorific, glued or the next word, a word of two syllables that no list vouches for is shown, Low, unchecked */
                if (w.nsyl == 2 && ((w.tcls & MK_NM_HON) ? baesang_closes(st, se) : AT(we) == ' ' && baesang_closes(st, we + 1)) && !(namelike && list_before(st, out, a1, ws))) conf = MK_CONF_LOW;
            }
            else if (w.nsyl >= 3 && (cls & MK_NM_TITLE) && (given_ok || (map && namelike))) { conf = MK_CONF_MEDIUM; var = VB_TITLE; }
            else if (namelike && list_before(st, out, a1, ws)) { conf = MK_CONF_MEDIUM; var = VB_LIST; }
            else if (namelike && bracket_evidence(st, wp, &w, ws, we)) { conf = MK_CONF_MEDIUM; var = VB_BRACKET; }
            else if (!modifier && (namelike || any_giv) && !nonperson(wp, 0, n) && (nev = number_evidence(st, ws, we, &nkind, &ncolon)) != 0 &&
                     !(w.nsyl >= 3 && is_place_end(wp[w.ne - 1])) && !(w.nsyl >= 3 && ncolon && wp[w.ne - 1] == 0xD6C4u)) {
                /* WP-2.3c: next to its own number. A word that looks like a name (the rule of the list and the bracket; beside a 주민등록번호 one common given-name syllable is enough) and, when it has two syllables, a strong
                 * separator (a comma, a colon, a bracket, a bar, a cell gap: "문자 010-..." and "허준 010-..." look alike, and the nouns of two syllables are far more than the names of two): Medium, ticked. A word that
                 * has a common syllable but not that much is shown, Low, unchecked. No room, office, hall or shop ending, no "after the change:", no word of ko_name_nonperson.txt. */
                conf = (nev == 1 || w.nsyl >= 3) && (namelike || nkind == 1) ? MK_CONF_MEDIUM : MK_CONF_LOW; var = VB_NUMBER;
            }
        }
    }
    if (!conf && c->context && lab && w.nsyl >= 3 && last_giv && !modifier) { conf = MK_CONF_LOW; var = VB_LABEL; }
    if (!conf && c->context && !map && !gridlike && !nonperson(wp, 0, n) && label_above(st, cols, ws, we, 1, &label, NULL) && is_name_label(label)) { conf = given_ok ? MK_CONF_MEDIUM : MK_CONF_LOW; var = VB_ABOVE; }      /* 1.1: 최뿔 and 김두한 in a column of names: no common syllable, or the ending of a verb */
    if (!conf && allow_sweep && c->sweep && !modifier && (given_ok || (w.comp && w.nsyl == 4)) && !address_word(st, ws, we, wp, n) && !stopped_across_break(st, c, ws, we)) { conf = MK_CONF_LOW; var = VC_SWEEP; }      /* 1.1: not the second half of a stop word that the line break cut */
    if (!conf) return 0;
    if (sk == 2 && !(given_ok && ((var == VB_LABEL && strong && conf >= MK_CONF_MEDIUM) || var == VB_HONOR || var == VB_ABOVE || var == VB_LIST || var == VB_BRACKET || var == VB_NUMBER))) return 0;
    if (is_org_end(wp[w.ne - 1]) && !(var == VB_LABEL && strong)) return 0;                  /* 차주사 대표, 채권단 귀하: a company or a group, a person only after a label with a colon (WP-2.3b) */
    enc(norm, sizeof norm, wp + w.ns, w.nsyl);
    mm = emit(out, sb, se, conf, var == VC_SWEEP ? 'c' : 'b', var, norm);
    if (!mm) return 1;
    mm->label = label;
    if (c->mark_title) mm->me = mark_end(st, se);
    return 1;
}

static int is_compound2(uint32_t a, uint32_t b)
{
    int k;
    for (k = 0; k < mk_nm_n_compound; k++) if (a == MK_NM_S0 + mk_nm_compound[k][0] && b == MK_NM_S0 + mk_nm_compound[k][1]) return 1;
    return 0;
}

/* WP-2.3b (C35): a name written one syllable at a time: "홍 길 동 드림", "작성: 박 서 준", "은 지 호 (서명)". A run of 2 to 4 one-syllable words separated by single spaces, the first a surname (or the first two a compound
 * surname), the others common given-name syllables; the joined word is not a stop word or a label. It is read only where the same evidence as for a name in one piece is there: a label before it (a form label, or a
 * longer chain with three syllables), the cell above, or a closing mark, an honorific or a title after it. A heading ("계 약 서", "목 차", "이 사 회") or an enumeration has none of these. The hit and the mark
 * cover every syllable and the spaces between. */
#define MAXRUN 8
/* The syllables that count things off: 가 나 다 라 ..., 일 이 삼 ..., 갑 을 병 정 .... A run made of nothing else is an enumeration, not a name. */
static int enum_syl(uint32_t c)
{
    static const uint32_t k[] = { 0xAC00u, 0xB098u, 0xB2E4u, 0xB77Cu, 0xB9C8u, 0xBC14u, 0xC0ACu, 0xC544u, 0xC790u, 0xCC28u, 0xCE74u, 0xD0C0u, 0xD30Cu, 0xD558u,
                                  0xC77Cu, 0xC774u, 0xC0BCu, 0xC624u, 0xC721u, 0xCE60u, 0xD314u, 0xAD6Cu, 0xC2EDu, 0xAC11u, 0xC744u, 0xBCD1u, 0xC815u, 0xBB34u, 0xAE30u, 0xACBDu, 0xC2E0u, 0xC784u, 0xACC4u };
    size_t i;
    for (i = 0; i < sizeof k / sizeof *k; i++) if (k[i] == c) return 1;
    return 0;
}

static void scan_spaced(const mk_pii_stream *st, const mk_name_ctx *c, nm_cols *cols, mk_pii_ml *out, int a0, int a1)
{
    int i = 0;
    if (!c->context) return;
    while (i < st->n) {
        int pos[MAXRUN], n = 0, q, j, over = 0, we;
        if (!HS(st->cp[i])) { i++; continue; }
        for (we = i; we < st->n && HS(st->cp[we]); we++) { }
        if (we - i != 1) { i = we; continue; }                                                 /* a word of two syllables or more: not a run of single syllables */
        pos[n++] = i;
        for (q = i + 1; AT(q) == ' ' && HS(AT(q + 1)) && !HS(AT(q + 2)); q += 2) { if (n < MAXRUN) pos[n++] = q + 1; else over = 1; }
        i = q;
        if (over || n < 2) continue;                                                           /* letter-spaced prose is not a signature */
        for (j = 0; j < n; j++) {
            int len, done = 0;
            for (len = n - j < 4 ? n - j : 4; len >= 2 && !done; len--) {
                uint32_t wp[4];
                int k, comp, from, ws, we2, lab, strong = 0, role = 0, var = -1, given_ok, modifier;
                mk_conf conf = 0;
                const char *label = NULL;
                nm_word w0;
                char norm[40];
                mk_pii_m *mm;
                for (k = 0; k < len; k++) wp[k] = st->cp[pos[j + k]];
                comp = len >= 3 && is_compound2(wp[0], wp[1]);
                if (!comp && !IS_SUR(wp[0])) break;
                from = comp ? 2 : 1;
                if (len - from < 1) continue;
                for (k = from; k < len && IS_GIV(wp[k]); k++) { }
                if (k < len) continue;
                for (k = 0; k < len && enum_syl(wp[k]); k++) { }
                if (k == len) continue;                                                       /* 가 나 다 라, 이 삼 사: an enumeration */
                ws = pos[j]; we2 = pos[j + len - 1] + 1;
                if (overlaps(out, a0, a1, ws, we2) || stop_kind(c, wp, 0, len) != 0) continue;
                given_ok = len == 3 && !comp;
                modifier = is_modifier_end(wp[len - 1]);
                lab = label_before(st, ws, &strong, &label, &role);
                if (lab && (strong || (len >= 3 && !modifier))) { conf = strong && given_ok && !role ? MK_CONF_HIGH : MK_CONF_MEDIUM; var = VB_SPACED; }
                else if (label_above(st, cols, ws, we2, 0, &label, NULL)) { conf = MK_CONF_MEDIUM; var = VB_SPACED; }
                else {
                    unsigned cls;
                    memset(&w0, 0, sizeof w0);
                    cls = after_classes(st, &w0, we2, we2);
                    if (j == 0 && ((cls & MK_NM_HON) || (len >= 3 && (cls & MK_NM_TITLE)))) { conf = MK_CONF_MEDIUM; var = VB_SPACED; }       /* a mark after: the run must start with the name (김 이 박 최 정 귀하 is no person) */
                }
                if (!conf) continue;
                if (j + len < n) {                                                             /* the run goes on after the name: the next syllable must be an honorific, a title or a particle, or the name is some other part of it (대 표 이 사 홍 길 동) */
                    unsigned tc = 0;
                    if (!tail_chain(st->cp, pos[j + len], pos[j + len] + 1, 0, &tc)) continue;
                }
                if (is_org_end(wp[len - 1]) && !(lab && strong)) continue;
                enc(norm, sizeof norm, wp, len);
                mm = emit(out, ws, we2, conf, 'b', var, norm);
                if (!mm) return;
                mm->label = label;
                if (c->mark_title) mm->me = mark_end(st, we2);
                j += len - 1; done = 1;
            }
        }
    }
}

static void scan_words(const mk_pii_stream *st, const mk_name_ctx *c, nm_cols *cols, mk_pii_ml *out, int a0, int a1)
{
    int i = 0;
    while (i < st->n) {
        int ws, we;
        if (!HS(st->cp[i])) { i++; continue; }
        ws = i;
        while (i < st->n && HS(st->cp[i])) i++;
        we = i;
        /* a compound surname written with a space ("황보 승현 귀하", "제갈 윤 님"): the name is both words, and the mark must cover the surname too (WP-2.3 follow-up) */
        if (c->context && we - ws == 2 && is_compound2(st->cp[ws], st->cp[ws + 1]) && AT(we) == ' ' && HS(AT(we + 1))) {
            int we2 = we + 1, nb = 0, k, map[16];
            uint32_t buf[16];
            unsigned cls = 0;
            while (we2 < st->n && HS(st->cp[we2])) we2++;
            if (we2 - (we + 1) <= 5 && (stopped(c, st->cp, ws, we) ? !stopped(c, st->cp, we + 1, we2) : 1) && !tail_chain_m(st->cp, we + 1, we2, 0, &cls, TAILS_NAME)) {
                /* the second word is not an honorific, a title or a particle; and when the surname is also a common word (서문 = preface, 동방 = east: stop words) it is not a stop word either, whereas 황보 지원 is a name */
                for (k = ws; k < we; k++) { buf[nb] = st->cp[k]; map[nb++] = k; }
                for (k = we + 1; k < we2; k++) { buf[nb] = st->cp[k]; map[nb++] = k; }
                if (eval_word(st, c, cols, out, a0, a1, buf, nb, map, ws, we2, 0)) { i = we2; continue; }
            }
        }
        eval_word(st, c, cols, out, a0, a1, st->cp + ws, we - ws, NULL, ws, we, 1);
    }
}

static void name_scan(const mk_pii_stream *st, const mk_name_ctx *c, mk_pii_ml *out)
{
    int base = out->n, a1, k, use;
    lit_ix ix;
    nm_cols cols;
    use = c->nq > 16 && lit_ix_make(&ix, st) == 0;
    for (k = 0; k < c->nq; k++) scan_query(st, use ? &ix : NULL, c, &c->q[k], out, base);
    if (use) free(ix.next);
    a1 = out->n;
    memset(&cols, 0, sizeof cols);
    if (c->context) scan_spaced(st, c, &cols, out, base, a1);
    if (c->context || c->sweep) scan_words(st, c, &cols, out, base, a1);
    cols_free(&cols);
}

/* WP-2.3b (C38): on a page that spaces its Korean words by position only, the stream has no space between words and the tokeniser would see "작성자홍길동" as one word. The stream is not changed (decision 0010: find, the
 * quads and the verifier read it as it is). The name scan runs on a copy in which a space stands wherever the page implies a boundary between two Hangul syllables (st->brk, the rule of the copy command), and its matches
 * are mapped back to the positions of the real stream; an inserted space has no source character, so a match never begins or ends on one. */
typedef struct { const mk_pii_stream *o; const int *back; int n; } nm_split;

static float split_xpos(const void *user, int i)
{
    const nm_split *s = (const nm_split *)user;
    int b = i >= 0 && i < s->n ? s->back[i] : -1;
    return b >= 0 && s->o->xpos ? s->o->xpos(s->o->user, b) : -1.0f;
}

int mk_pii_name_scan(const mk_pii_stream *st, const mk_name_ctx *c, mk_pii_ml *out)
{
    int base = out->n, i, k, nfl = 0, n2;
    unsigned char *fl = NULL;
    uint32_t *cp2, *lc2;
    int *back, *fwd = NULL;
    mk_pii_anchor *anc2 = NULL;
    nm_split sp;
    mk_pii_stream s2;
    if (!c) return 0;
    if (st->brk) {
        for (i = 1; i < st->n; i++) {
            if (!HS(st->cp[i - 1]) || !HS(st->cp[i]) || !st->brk(st->user, i)) continue;
            if (!fl && !(fl = (unsigned char *)calloc((size_t)st->n, 1))) break;
            fl[i] = 1; nfl++;
        }
    }
    if (!nfl) { free(fl); name_scan(st, c, out); return out->n - base; }
    n2 = st->n + nfl;
    cp2 = (uint32_t *)malloc((size_t)n2 * sizeof *cp2); lc2 = (uint32_t *)malloc((size_t)n2 * sizeof *lc2); back = (int *)malloc((size_t)n2 * sizeof *back);
    fwd = (int *)malloc((size_t)st->n * sizeof *fwd);
    if (!cp2 || !lc2 || !back || !fwd) { free(cp2); free(lc2); free(back); free(fwd); free(fl); name_scan(st, c, out); return out->n - base; }
    for (i = 0, k = 0; i < st->n; i++) {
        if (fl[i]) { cp2[k] = lc2[k] = ' '; back[k++] = -1; }
        fwd[i] = k;
        cp2[k] = st->cp[i]; lc2[k] = st->lc[i]; back[k++] = i;
    }
    sp.o = st; sp.back = back; sp.n = n2;
    s2.cp = cp2; s2.lc = lc2; s2.n = n2; s2.xpos = st->xpos ? split_xpos : NULL; s2.user = &sp; s2.brk = NULL; s2.anc = NULL; s2.nanc = 0; s2.read = 0;
    if (st->anc && st->nanc > 0 && (anc2 = (mk_pii_anchor *)malloc((size_t)st->nanc * sizeof *anc2)) != NULL) {        /* the numbers of persons, at their places in the copy */
        for (i = 0; i < st->nanc; i++) {
            int b = st->anc[i].begin, e = st->anc[i].end;
            anc2[i].begin = b >= 0 && b < st->n ? fwd[b] : n2;
            anc2[i].end = e > 0 && e <= st->n ? fwd[e - 1] + 1 : n2;
            anc2[i].kind = st->anc[i].kind;
        }
        s2.anc = anc2; s2.nanc = st->nanc;
    }
    name_scan(&s2, c, out);
    for (i = base; i < out->n; i++) {                                                          /* back to the positions of the real stream */
        mk_pii_m *m = &out->a[i];
        int *lo[2] = { &m->begin, &m->mb }, *hi[2] = { &m->end, &m->me };
        for (k = 0; k < 2; k++) {
            int x = *lo[k], y = *hi[k] - 1;
            while (x < n2 && back[x] < 0) x++;
            while (y >= 0 && back[y] < 0) y--;
            *lo[k] = x < n2 ? back[x] : st->n;
            *hi[k] = y >= 0 ? back[y] + 1 : 0;
        }
    }
    free(cp2); free(lc2); free(back); free(fl); free(fwd); free(anc2);
    return out->n - base;
}
