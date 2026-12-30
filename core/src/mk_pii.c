/* mk_pii.c: the PII scan driver (design 5.3, WP-1.4): context labels, the page layer that turns matcher ranges into hits with quads
 * and presets, the non-page locations (5.3.5), overlaps (5.3.6), the allow list, the items JSON of design 4.7 and mk_pii_scan().
 * The matchers themselves are mk_pii_rrn.c, mk_pii_phone.c and (WP-1.5) mk_pii_name.c. */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_ocr.h"
#include "mk_priv.h"
#include "mk_pii.h"
#include "mk_verify.h"

#define ISD(c) ((c) >= '0' && (c) <= '9')

static char *dupn(const char *s, size_t n)
{
    char *p = (char *)malloc(n + 1);
    if (p) { memcpy(p, s, n); p[n] = '\0'; }
    return p;
}
static char *dups(const char *s) { return dupn(s, strlen(s)); }

/* ====================================================================== names */

const char *mk_pii_type_name(mk_pii_type t)
{
    static const char *const n[] = { "?", "name", "rrn", "phone", "email", "account", "card", "passport", "licence", "brn", "corpno", "address", "custom" };
    return (int)t >= 1 && (int)t <= (int)MK_PII_CUSTOM ? n[t] : "?";
}

const char *mk_pii_subtype_name(mk_pii_type t, int sub)
{
    static const char *const phone[] = { "", "mobile", "landline", "voip", "safe", "representative", "fax" };
    if (t == MK_PII_RRN) return sub == MK_RRN_SUB_FRN ? "frn" : sub == MK_RRN_SUB_MASKED ? "rrn_masked" : "rrn";
    if (t == MK_PII_PHONE) return sub >= 1 && sub <= MK_PHONE_FAX ? phone[sub] : "";
    if (t == MK_PII_NAME) return sub == MK_NAME_SUB_QUERY ? "query" : sub == MK_NAME_SUB_CONTEXT ? "context" : sub == MK_NAME_SUB_SWEEP ? "sweep" : sub == MK_NAME_SUB_PROPAGATED ? "propagated" : "";
    return t == MK_PII_CORPNO ? "corpno" : "";
}

const char *mk_pii_conf_name(mk_conf c) { return c == MK_CONF_HIGH ? "high" : c == MK_CONF_MEDIUM ? "medium" : "low"; }

void mk_pii_opts_init(mk_pii_opts *o)
{
    memset(o, 0, sizeof *o);
    o->types = (1u << MK_PII_NAME) | (1u << MK_PII_RRN) | (1u << MK_PII_PHONE);        /* the three P0 types (design 5.3, 5.3.7) */
    o->rrn_mask = MK_RRN_BACK6;
    o->phone_include_ext = 1;
    o->name_context = 1; o->name_sweep = 1;
    o->scan_annotations = o->scan_forms = o->scan_outline = o->scan_metadata = 1;
}

/* ====================================================================== match lists */

mk_pii_m *mk_pii_ml_add(mk_pii_ml *l)
{
    if (l->oom) return NULL;
    if (l->n == l->cap) {
        int nc = l->cap ? l->cap * 2 : 16;
        mk_pii_m *na = (mk_pii_m *)realloc(l->a, (size_t)nc * sizeof *na);
        if (!na) { l->oom = 1; return NULL; }
        l->a = na; l->cap = nc;
    }
    memset(&l->a[l->n], 0, sizeof l->a[0]);
    return &l->a[l->n++];
}

void mk_pii_ml_free(mk_pii_ml *l) { free(l->a); memset(l, 0, sizeof *l); }

/* ====================================================================== letter-spaced numbers */

static int is_numch(uint32_t c) { return ISD(c) || c == '-' || c == '.' || c == '(' || c == ')' || c == '+' || c == '/' || c == '_' || c == '~' || c == '='; }

void mk_pii_compact_at(const mk_pii_stream *st, int i, mk_pii_compact *v)
{
    int p = i, gap = 0;
    v->n = v->blanks = 0;
    for (; p < st->n && v->n < MK_PII_COMPACT; p++) {
        uint32_t c = st->cp[p];
        if (c == ' ' || c == MK_TOK_GAP) { gap = c == ' ' && gap < 2 ? 1 : 2; continue; }
        if (c == MK_TOK_LB) { if (v->n == 0 || !(v->cp[v->n - 1] == '-' || (p + 1 < st->n && st->cp[p + 1] == '-'))) break; }
        else if (!is_numch(c)) break;
        v->cp[v->n] = c; v->lc[v->n] = st->lc[p]; v->at[v->n] = p; v->gap[v->n] = (unsigned char)gap;
        v->blanks += gap > 0; v->n++; gap = 0;
    }
}

int mk_pii_row_beside(const mk_pii_stream *st, const mk_pii_compact *v, int a, int b, int dir)
{
    float pitch = 0;
    int k, p = dir < 0 ? v->at[a] : v->at[b - 1];
    if (st->xpos) for (k = a + 1; k < b; k++) if (ISD(v->cp[k]) && ISD(v->cp[k - 1])) {
        float x0 = st->xpos(st->user, v->at[k - 1]), x1 = st->xpos(st->user, v->at[k]);
        if (x0 >= 0 && x1 - x0 > pitch) pitch = x1 - x0;                          /* the widest: the spacing may be uneven */
    }
    for (k = 0; k < 2; k++, p += 2 * dir) {
        int g = p + dir, q = p + 2 * dir, o = p + 3 * dir;
        if (q < 0 || q >= st->n || !(st->cp[g] == ' ' || st->cp[g] == MK_TOK_GAP) || !ISD(st->cp[q])) break;
        if (pitch > 0) {
            float d = (st->xpos(st->user, q) - st->xpos(st->user, p)) * (float)dir;
            if (d <= 0 || d > 1.35f * pitch) break;
        } else if (o >= 0 && o < st->n && ISD(st->cp[o])) break;                  /* a longer number: another column */
    }
    return k;
}

int mk_pii_even_pitch(const mk_pii_stream *st, const mk_pii_compact *v, int a, int b, int s1, int s2)
{
    float lo = 0, hi = 0;
    int k, n = 0, inside = 0;
    if (!st->xpos) return 0;
    for (k = a + 1; k < b; k++) {
        float x0, x1;
        if (k == s1 || k == s2 || !ISD(v->cp[k]) || !ISD(v->cp[k - 1])) continue;
        x0 = st->xpos(st->user, v->at[k - 1]); x1 = st->xpos(st->user, v->at[k]);
        if (x0 < 0 || x1 <= x0) return 0;
        if (n == 0 || x1 - x0 < lo) lo = x1 - x0;
        if (n == 0 || x1 - x0 > hi) hi = x1 - x0;
        n++; inside += v->gap[k] > 0;
    }
    return inside > 0 && hi <= 1.25f * lo;
}

static int compact_put(const mk_pii_stream *st, int p, mk_pii_compact *v)
{
    if (p >= st->n || v->n >= MK_PII_COMPACT || !is_numch(st->cp[p])) return 0;
    v->cp[v->n] = st->cp[p]; v->lc[v->n] = st->lc[p]; v->at[v->n] = p; v->gap[v->n] = 0;
    v->n++;
    return 1;
}

int mk_pii_wrapped(const mk_pii_stream *st, int i, mk_pii_compact *v)
{
    enum { ROW = 400 };                                                           /* a row is followed no further than this */
    int a = i, e = i, q, c, cut, row, k, dash = 0;
    float x0, x1, em;
    v->n = v->blanks = 0;
    if (!st->xpos) return 0;
    while (compact_put(st, e, v)) e++;
    cut = v->n;
    if (cut < 3 || e >= st->n || (st->cp[e] != MK_TOK_GAP && st->cp[e] != MK_TOK_LB)) return 0;
    for (k = 0; k < cut; k++) dash |= v->cp[k] == '-';
    while (a > 0 && i - a < ROW && !MK_IS_TOKEN(st->cp[a - 1])) a--;
    x0 = st->xpos(st->user, a); x1 = st->xpos(st->user, e - 1);
    if (x0 < 0 || x1 <= x0) return 0;
    em = (x1 - x0) / (float)(e - 1 - a);
    for (q = e; q < st->n && q - e < ROW && st->cp[q] != MK_TOK_LB; q++) { }
    for (row = 0; row < 3 && q < st->n && st->cp[q] == MK_TOK_LB; row++) {
        for (c = q + 1; c < st->n; c = q + 1) {                                   /* the cells of this line */
            float y0, y1;
            for (q = c; q < st->n && q - c < ROW && !MK_IS_TOKEN(st->cp[q]); q++) { }
            if (q == c || q >= st->n || !MK_IS_TOKEN(st->cp[q])) return 0;
            y0 = st->xpos(st->user, c); y1 = st->xpos(st->user, q - 1);
            if (y0 >= 0 && y0 <= x1 + em && y1 >= x0 - em) {                      /* the next line of the cell, or what stands below it */
                if (!dash && st->cp[c] != '-') return 0;
                for (k = c; compact_put(st, k, v); k++) { }
                return v->n > cut ? cut : 0;
            }
            if (st->cp[q] != MK_TOK_GAP) break;
        }
    }
    return 0;
}

/* ====================================================================== context labels */

static int is_alpha(uint32_t c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

/* Does the label start at stream position p, ending at or before lim? The end position, or 0. Spaces are ignored on both sides
 * ("주 민 번 호" is a label); Latin labels need a word boundary before and after. */
static int label_at(const mk_pii_stream *st, int p, int lim, const char *lab)
{
    const char *q = lab;
    uint32_t c, first = 0, last = 0;
    int i = p, nch = 0;
    while ((c = mk_utf8_next(&q)) != 0) {
        if (c == ' ') continue;
        c = mk_text_lower(c);
        while (nch > 0 && i < lim && st->cp[i] == ' ') i++;
        if (i >= lim || st->lc[i] != c) return 0;
        if (nch == 0) first = c;
        last = c; nch++; i++;
    }
    if (nch == 0) return 0;
    if (is_alpha(first) && p > 0 && is_alpha(st->cp[p - 1])) return 0;
    if (is_alpha(last) && i < st->n && is_alpha(st->cp[i])) return 0;
    return i;
}

typedef struct { int b, e; unsigned cls; const char *text; int prev; } occ;

static int collect(const mk_pii_stream *st, int from, int to, int prev, const mk_pii_label *tab, occ *o, int n, int cap)
{
    int p, t, k;
    for (p = from; p < to; p++) {
        if (MK_IS_TOKEN(st->cp[p])) continue;
        for (t = 0; tab[t].text && n < cap; t++) {
            int e = label_at(st, p, to, tab[t].text), bound = 0;
            if (!e) continue;
            if (prev) { for (k = e; k < to; k++) if (ISD(st->cp[k])) { bound = 1; break; } }      /* a label that has its own value */
            if (bound) continue;
            o[n].b = p; o[n].e = e; o[n].cls = tab[t].cls; o[n].text = tab[t].text; o[n].prev = prev; n++;
        }
    }
    return n;
}

static int cls_index(unsigned cls) { return cls == 1 ? 0 : cls == 2 ? 1 : cls == 4 ? 2 : 3; }

/* "등록번호" inside "법인등록번호" is not a label. */
static int is_inner(const occ *o, int n, int i)
{
    int j;
    for (j = 0; j < n; j++) if (j != i && o[j].b <= o[i].b && o[i].e <= o[j].e && o[j].e - o[j].b > o[i].e - o[i].b) return 1;
    return 0;
}

static int nearer(const occ *a, const occ *b) { return a->prev != b->prev ? !a->prev : a->e > b->e; }

void mk_pii_context(const mk_pii_stream *st, int pos, const mk_pii_label *tab, mk_pii_ctx *out)
{
    occ o[32];
    const occ *best[4] = { NULL, NULL, NULL, NULL }, *nrst = NULL;
    int n, rs = pos, lo = pos > 100 ? pos - 100 : 0, i;
    memset(out, 0, sizeof *out);
    while (rs > lo && st->cp[rs - 1] != MK_TOK_LB) rs--;
    n = collect(st, rs, pos, 0, tab, o, 0, 32);
    if (rs > 0 && st->cp[rs - 1] == MK_TOK_LB) {                                  /* the previous row */
        int pe = rs - 1, ps = pe, plo = pe > 120 ? pe - 120 : 0;
        while (ps > plo && st->cp[ps - 1] != MK_TOK_LB) ps--;
        n = collect(st, ps, pe, 1, tab, o, n, 32);
    }
    for (i = 0; i < n; i++) {
        int k = cls_index(o[i].cls);
        if (is_inner(o, n, i)) continue;
        out->classes |= o[i].cls;
        if (!best[k] || nearer(&o[i], best[k])) best[k] = &o[i];
        if (!nrst || nearer(&o[i], nrst)) nrst = &o[i];
    }
    for (i = 0; i < 4; i++) out->label[i] = best[i] ? best[i]->text : NULL;
    if (nrst) { out->nearest = nrst->text; out->nearest_cls = nrst->cls; }
}

static int gaps_in(const mk_pii_stream *st, int from, int to) { int i, n = 0; for (i = from; i < to; i++) n += st->cp[i] == MK_TOK_GAP; return n; }

unsigned mk_pii_owner(const mk_pii_stream *st, int pos, const mk_pii_label *tab, const char *label[4])
{
    enum { ROW = 400 };                                                           /* a row is followed no further than this */
    occ o[32];
    unsigned cls = 0;
    int n, i, rs = pos, re = pos, ps, pe, col, table, used = 0;
    for (i = 0; i < 4; i++) label[i] = NULL;
    while (rs > 0 && pos - rs < ROW && st->cp[rs - 1] != MK_TOK_LB) rs--;
    n = collect(st, rs, pos, 1, tab, o, 0, 32);                                   /* 1: without the labels that have a digit after them */
    for (i = 0; i < n; i++) {
        if (is_inner(o, n, i) || gaps_in(st, o[i].e, pos) > 1) continue;
        cls |= o[i].cls; label[cls_index(o[i].cls)] = o[i].text;
    }
    if (cls || rs == 0 || st->cp[rs - 1] != MK_TOK_LB) return cls;
    for (i = rs; i < pos; i++) if (ISD(st->cp[i])) used = 1;
    while (re < st->n && re - pos < ROW && st->cp[re] != MK_TOK_LB) re++;
    pe = ps = rs - 1;
    while (ps > 0 && pe - ps < ROW && st->cp[ps - 1] != MK_TOK_LB) ps--;
    col = gaps_in(st, rs, pos);
    table = gaps_in(st, rs, re) > 0 && gaps_in(st, rs, re) == gaps_in(st, ps, pe);
    if (used && !table) return 0;
    n = collect(st, ps, pe, 1, tab, o, 0, 32);
    for (i = 0; i < n; i++) {
        if (is_inner(o, n, i) || (table && gaps_in(st, ps, o[i].b) != col)) continue;
        cls |= o[i].cls; label[cls_index(o[i].cls)] = o[i].text;
    }
    return cls;
}

/* ====================================================================== streams and strings */

int mk_pii_string_stream(mk_norm *m, const char *s)
{
    const char *p = s;
    uint32_t c;
    int i = 0;
    mk_norm_init(m);
    while ((c = mk_utf8_next(&p)) != 0) {
        if (c == '\n' || c == '\r') mk_norm_token(m, MK_TOK_LB);
        else if (c == '\t') mk_norm_token(m, MK_TOK_GAP);
        else mk_norm_put(m, c, i);
        i++;
    }
    mk_norm_token(m, MK_TOK_PAGE_END);
    return m->oom ? -1 : 0;
}

void mk_pii_stream_of(const mk_norm *m, mk_pii_stream *st) { st->cp = m->cp; st->lc = m->lc; st->n = m->n; st->xpos = NULL; st->user = NULL; st->brk = NULL; st->anc = NULL; st->nanc = 0; st->read = 0; }

static void fill_today(mk_pii_cfg *c)
{
    char b[32];
    if (c->year && c->month && c->day) return;
    mk_os_local_time(b, sizeof b);                                                 /* "yyyymmdd-HHMMSS" */
    c->year = (b[0] - '0') * 1000 + (b[1] - '0') * 100 + (b[2] - '0') * 10 + (b[3] - '0');
    c->month = (b[4] - '0') * 10 + (b[5] - '0');
    c->day = (b[6] - '0') * 10 + (b[7] - '0');
}

/* WP-2.3c: the places where a number of a person begins, for the name layer ("김하린 (930412-2xxxxxx)", "백도윤, 010-1234-5678"). A 주민등록번호 or 외국인등록번호 counts when it is a hit of Medium
 * or High confidence or already masked (Low and unmasked is a long digit string with no checksum, a chain of groups, a labelled serial number); a mobile number counts at Medium or High; a landline, a 070 or 안심번호
 * number and a representative number never do (a mobile number is never demoted by a reference label before it). The matchers of the types the caller did not ask for are run here on a scratch list, only for this purpose: asking for
 * names alone must not make a name less certain. The list is sorted by begin. */
static int anchors_of(const mk_pii_ml *l, int from, int to, mk_pii_anchor *a, int n, int cap)
{
    int i;
    for (i = from; i < to && n < cap; i++) {
        const mk_pii_m *m = &l->a[i];
        int rrn = m->type == MK_PII_RRN && (m->conf >= MK_CONF_MEDIUM || m->subtype == MK_RRN_SUB_MASKED);
        int mob = m->type == MK_PII_PHONE && m->subtype == MK_PHONE_MOBILE && m->conf >= MK_CONF_MEDIUM && !(m->tags & MK_TAG_LONG_CHAIN);
        if (rrn || mob) { a[n].begin = m->begin; a[n].end = m->end; a[n].kind = rrn ? 1 : 2; n++; }
    }
    return n;
}

static int anchor_cmp(const void *x, const void *y) { return ((const mk_pii_anchor *)x)->begin - ((const mk_pii_anchor *)y)->begin; }

int mk_pii_run_matchers(const mk_pii_stream *st, const mk_pii_cfg *cfg, unsigned types, mk_pii_ml *out)
{
    mk_pii_cfg c = *cfg;
    int n = 0, base = out->n, mid;
    fill_today(&c);
    if (types & (1u << MK_PII_RRN)) n += mk_pii_rrn_scan(st, &c, out);
    if (types & (1u << MK_PII_PHONE)) n += mk_pii_phone_scan(st, &c, out);
    if (st->read) n += mk_pii_read_scan(st, &c, types, base, out);
    mid = out->n;
    if ((types & (1u << MK_PII_NAME)) && c.names) {
        mk_pii_stream s2 = *st;
        mk_pii_ml scratch;
        mk_pii_anchor *anc = NULL;
        int na = 0, cap;
        memset(&scratch, 0, sizeof scratch);
        s2.anc = NULL; s2.nanc = 0;
        if (mk_name_wants_numbers(c.names)) {
            if (!(types & (1u << MK_PII_RRN))) mk_pii_rrn_scan(st, &c, &scratch);
            if (!(types & (1u << MK_PII_PHONE))) mk_pii_phone_scan(st, &c, &scratch);
            cap = (mid - base) + scratch.n;
            if (cap > 0 && (anc = (mk_pii_anchor *)malloc((size_t)cap * sizeof *anc)) != NULL) {
                na = anchors_of(out, base, mid, anc, 0, cap);
                na = anchors_of(&scratch, 0, scratch.n, anc, na, cap);
                qsort(anc, (size_t)na, sizeof *anc, anchor_cmp);
                s2.anc = anc; s2.nanc = na;
            }
        }
        n += mk_pii_name_scan(&s2, c.names, out);
        free(anc);
        mk_pii_ml_free(&scratch);
    }
    return n;
}

void mk_pii_list_free(mk_pii_list *l)
{
    int i;
    for (i = 0; i < l->n; i++) {
        mk_text_hits_free(&l->a[i].h, 1);
    }
    free(l->a);
    memset(l, 0, sizeof *l);
}

static mk_pii_item *list_add(mk_pii_list *l)
{
    if (l->oom) return NULL;
    if (l->n == l->cap) {
        int nc = l->cap ? l->cap * 2 : 32;
        mk_pii_item *na = (mk_pii_item *)realloc(l->a, (size_t)nc * sizeof *na);
        if (!na) { l->oom = 1; return NULL; }
        l->a = na; l->cap = nc;
    }
    memset(&l->a[l->n], 0, sizeof l->a[0]);
    l->a[l->n].uid = ++l->serial;
    return &l->a[l->n++];
}

/* The fields every item gets from a match, whatever the source. */
static void fill_item(mk_pii_item *it, const mk_pii_m *m)
{
    it->h.type = m->type; it->h.subtype = m->subtype;
    it->h.conf = m->conf; it->h.score = m->score; it->h.rule = m->rule; it->h.checked = m->checked;
    it->h.flags |= m->flags;
    free(it->h.normalized);
    it->h.normalized = dups(m->norm);
    it->x.type = mk_pii_type_name(m->type); it->x.subtype = mk_pii_subtype_name(m->type, m->subtype);
    it->x.label = m->label; it->x.tags = m->tags;
    it->x.layer = m->layer; it->x.variant = m->variant;
    it->sb = m->begin; it->se = m->end;
}

/* "[match]" with up to 30 stream characters each side. */
static char *string_context(const mk_norm *m, int b, int e)
{
    char *buf = (char *)malloc((size_t)(e - b + 62) * 4 + 8), *w;
    int i;
    if (!buf) return NULL;
    w = buf;
    for (i = b - 30 < 0 ? 0 : b - 30; i < b; i++) w += mk_utf8_put(w, MK_IS_TOKEN(m->cp[i]) ? ' ' : m->cp[i]);
    *w++ = '[';
    for (i = b; i < e; i++) w += mk_utf8_put(w, MK_IS_TOKEN(m->cp[i]) ? ' ' : m->cp[i]);
    *w++ = ']';
    for (i = e; i < e + 30 && i < m->n; i++) if (m->cp[i] != MK_TOK_PAGE_END) w += mk_utf8_put(w, MK_IS_TOKEN(m->cp[i]) ? ' ' : m->cp[i]);
    *w = '\0';
    return buf;
}

/* The source characters of the code points [from, to) of a UTF-8 string. */
static char *cp_slice(const char *s, int from, int to)
{
    const char *p = s, *a = s, *b = s;
    int i = 0;
    while (*p) {
        if (i == from) a = p;
        if (i == to) { b = p; break; }
        mk_utf8_next(&p);
        i++;
    }
    if (i == to && !*p) b = p;
    if (i < from) a = b = p;
    return dupn(a, (size_t)(b - a));
}

int mk_pii_scan_string(const char *utf8, const mk_pii_cfg *cfg, unsigned types, int page, int location, const char *where, mk_pii_list *out)
{
    mk_norm m;
    mk_pii_stream st;
    mk_pii_ml ml;
    int i, k, rc = 0;
    memset(&ml, 0, sizeof ml);
    if (mk_pii_string_stream(&m, utf8) < 0) { mk_norm_free(&m); return -1; }
    mk_pii_stream_of(&m, &st);
    mk_pii_run_matchers(&st, cfg, types, &ml);
    for (i = 0; i < ml.n && !rc; i++) {
        const mk_pii_m *mt = &ml.a[i];
        mk_pii_item *it = list_add(out);
        int lb = 0;
        if (!it) { rc = -1; break; }
        fill_item(it, mt);
        it->h.page = page; it->h.location = location;
        it->h.text = cp_slice(utf8, m.src[mt->begin], m.src[mt->end - 1] + m.len[mt->end - 1]);
        it->h.context = string_context(&m, mt->begin, mt->end);
        for (k = mt->begin; k < mt->end; k++) if (m.cp[k] == MK_TOK_LB) lb = 1;
        if (lb) it->h.flags |= MK_HIT_CROSSLINE;
        if (where) snprintf(it->x.where, sizeof it->x.where, "%s", where);
        if (!it->h.text || !it->h.context || !it->h.normalized) rc = -1;
    }
    if (ml.oom) rc = -1;
    mk_pii_ml_free(&ml);
    mk_norm_free(&m);
    return rc;
}

/* ====================================================================== overlaps (5.3.6) and the allow list */

typedef struct { float x0, y0, x1, y1; } box;

static box box_of(const mk_quad *quad, float grow)
{
    box b = { 1e30f, 1e30f, -1e30f, -1e30f };
    const float *q = &quad->ulx;
    int k;
    for (k = 0; k < 8; k += 2) {
        if (q[k] < b.x0) b.x0 = q[k];
        if (q[k] > b.x1) b.x1 = q[k];
        if (q[k + 1] < b.y0) b.y0 = q[k + 1];
        if (q[k + 1] > b.y1) b.y1 = q[k + 1];
    }
    b.x0 -= grow; b.y0 -= grow; b.x1 += grow; b.y1 += grow;
    return b;
}

/* Overlapping share of the smaller of two hits, part by part: a hit that breaks at a line end has a part on each line, and one box around both would cover everything between them (1.0.1). */
static float quads_share(const mk_hit *a, const mk_hit *b, float grow)
{
    float aa = 0, ab = 0, both = 0;
    int i, j;
    for (j = 0; j < b->n_quads; j++) { box y = box_of(&b->quads[j], grow); ab += (y.x1 - y.x0) * (y.y1 - y.y0); }
    for (i = 0; i < a->n_quads; i++) {
        box x = box_of(&a->quads[i], grow);
        aa += (x.x1 - x.x0) * (x.y1 - x.y0);
        for (j = 0; j < b->n_quads; j++) {
            box y = box_of(&b->quads[j], grow);
            float ix = (x.x1 < y.x1 ? x.x1 : y.x1) - (x.x0 > y.x0 ? x.x0 : y.x0), iy = (x.y1 < y.y1 ? x.y1 : y.y1) - (x.y0 > y.y0 ? x.y0 : y.y0);
            if (ix > 0 && iy > 0) both += ix * iy;
        }
    }
    if (ab < aa) aa = ab;
    return aa > 0 ? both / aa : 0.0f;
}

static int overlap_more_than(const mk_pii_item *a, const mk_pii_item *b, float frac, float grow)
{
    if (a->h.page != b->h.page || a->h.location != b->h.location) return 0;
    if (a->h.n_quads > 0 && b->h.n_quads > 0) return quads_share(&a->h, &b->h, grow) > frac;
    if (a->h.n_quads == 0 && b->h.n_quads == 0 && a->place == b->place && strcmp(a->x.where, b->x.where) == 0) {       /* 1.0.1: `where` names the kind of place; two bookmarks are two places */
        int lo = a->sb > b->sb ? a->sb : b->sb, hi = a->se < b->se ? a->se : b->se, la = a->se - a->sb, lb = b->se - b->sb;
        return hi > lo && (float)(hi - lo) > frac * (float)(la < lb ? la : lb);
    }
    return 0;
}

static int prio(mk_pii_type t) { return t == MK_PII_RRN ? 1 : t == MK_PII_CARD ? 2 : t == MK_PII_PHONE ? 3 : t == MK_PII_ACCOUNT ? 4 : 5; }

/* Does a beat b? A user-supplied hit beats a rule hit; then the higher confidence; then the type priority; on a full tie the first stays.
 * (A typed name never overlaps a hit of layers (b) and (c): mk_pii_name.c leaves out the words a typed name already covers.) */
static int beats(const mk_pii_item *a, const mk_pii_item *b)
{
    int ac = a->h.type == MK_PII_CUSTOM, bc = b->h.type == MK_PII_CUSTOM;
    if (ac != bc) return ac;
    if (a->h.conf != b->h.conf) return a->h.conf > b->h.conf;
    return prio(a->h.type) <= prio(b->h.type);
}

int mk_pii_resolve(mk_pii_list *l, int from)
{
    int i, j, dropped = 0, w;
    unsigned char *dead = (unsigned char *)calloc((size_t)l->n + 1, 1);
    if (!dead) return 0;
    for (i = from; i < l->n; i++) {
        if (dead[i]) continue;
        for (j = i + 1; j < l->n; j++) {
            mk_pii_item *win, *lose;
            int lj;
            if (dead[j] || !overlap_more_than(&l->a[i], &l->a[j], 0.30f, 0.0f)) continue;
            if (beats(&l->a[i], &l->a[j])) { win = &l->a[i]; lose = &l->a[j]; lj = j; }
            else { win = &l->a[j]; lose = &l->a[i]; lj = i; }
            if (win->x.n_alt < 2) snprintf(win->x.alt[win->x.n_alt++], sizeof win->x.alt[0], "%s/%s", lose->x.type, lose->x.subtype);
            dead[lj] = 1; dropped++;
            if (lj == i) break;
        }
    }
    for (i = w = from; i < l->n; i++) {
        if (dead[i]) { mk_text_hits_free(&l->a[i].h, 1); continue; }
        if (w != i) l->a[w] = l->a[i];
        w++;
    }
    l->n = w;
    free(dead);
    return dropped;
}

int mk_pii_allow_key(const char *entry, char *key, size_t cap)
{
    mk_pii_list l;
    mk_pii_cfg cfg = { MK_RRN_BACK6, 1, 1, 0, 0, 0, NULL };
    size_t n = 0;
    memset(&l, 0, sizeof l);
    if (mk_pii_scan_string(entry, &cfg, (1u << MK_PII_RRN) | (1u << MK_PII_PHONE), -1, MK_LOC_PAGE, "", &l) == 0 && l.n > 0 && l.a[0].h.normalized) {
        snprintf(key, cap, "%s", l.a[0].h.normalized);
        mk_pii_list_free(&l);
        return 0;
    }
    mk_pii_list_free(&l);
    for (; *entry && n + 1 < cap; entry++) if (ISD((unsigned char)*entry)) key[n++] = *entry;
    key[n] = '\0';
    return n ? 0 : -1;
}

/* ====================================================================== the page layer */

/* the left x of the glyph behind stream entry i (the name layer lines a cell up with the label above it). 1.1: a glyph whose baseline is not level (a table that is set sideways on an upright page) has its
 * place along that baseline instead, moved past everything that an upright glyph can have, so that it is never negative and the two are never taken for one column. */
static float page_xpos(const void *user, int i)
{
    const mk_textpage *t = (const mk_textpage *)user;
    int s = i >= 0 && i < t->n_norm ? t->norm_src[i] : -1;
    const mk_char *c;
    float ux, uy, len;
    if (s < 0 || s >= t->n) return -1.0f;
    c = &t->ch[s];
    ux = c->quad.urx - c->quad.ulx; uy = c->quad.ury - c->quad.uly;
    if (ux >= 0 && fabsf(uy) <= 0.2f * ux) return c->origin_x;
    len = sqrtf(ux * ux + uy * uy);
    return len > 0 ? 2.0f * (t->width + t->height) + (c->origin_x * ux + c->origin_y * uy) / len : c->origin_x;
}

/* a word space that the page implies by position (WP-2.3b, C38): read by the name matcher only */
static int page_brk(const void *user, int i) { return mk_text_word_gap((const mk_textpage *)user, i); }

/* 1.1: a number of which the reader missed the last characters: its last quad reaches as much further as they would take, but not off the page. */
static void reach(mk_quad *q, int nq, int chars, int more, const mk_textpage *t)
{
    float dx, dy, k;
    if (nq < 1 || chars < 1 || more < 1) return;
    q += nq - 1;
    k = (float)more * (float)nq / (float)chars;
    dx = (q->urx - q->ulx) * k; dy = (q->ury - q->uly) * k;
    if (q->urx + dx < 0 || q->urx + dx > t->width || q->ury + dy < 0 || q->ury + dy > t->height) return;
    q->urx += dx; q->ury += dy; q->lrx += dx; q->lry += dy;
}

/* 1.1: a number that is nearly right (MK_TAG_MISREAD) says nothing new where another reading has a number: the whole one stays, of two such ones the first. Items [b0, n) are one page. */
static int drop_misread(mk_pii_list *L, int b0)
{
    int i, j, w = b0;
    unsigned char *dead = L->n > b0 ? (unsigned char *)calloc((size_t)(L->n - b0), 1) : NULL;
    if (!dead) return L->n > b0 ? -1 : 0;
    for (i = b0; i < L->n; i++) {
        mk_pii_item *u = &L->a[i];
        for (j = b0; j < L->n && !dead[i - b0] && (u->x.tags & MK_TAG_MISREAD); j++) {
            mk_pii_item *c = &L->a[j];
            if (j == i || (c->h.type != MK_PII_RRN && c->h.type != MK_PII_PHONE && c->h.type != MK_PII_CORPNO)) continue;
            if ((c->x.tags & MK_TAG_MISREAD) && (j > i || c->h.conf < u->h.conf)) continue;
            if (!overlap_more_than(c, u, 0.30f, 0.0f)) continue;
            if (c->h.conf < u->h.conf) c->h.conf = u->h.conf;                       /* two readings say that a number stands here: both are marked, or the surer one would go and the other stay unticked */
            else dead[i - b0] = 1;
        }
    }
    for (i = b0; i < L->n; i++) {
        if (dead[i - b0]) { mk_text_hits_free(&L->a[i].h, 1); continue; }
        if (w != i) L->a[w] = L->a[i];
        w++;
    }
    L->n = w;
    free(dead);
    return 0;
}

/* The quads of two ranges of the stream, the second of which may be empty (mk_pii_m). The count, or -1. */
static int two_quads(const mk_textpage *t, int b, int e, int b2, int e2, mk_quad **out)
{
    mk_quad *q = NULL, *r;
    int n = mk_text_quads(t, b, e, out), m;
    if (n < 0 || e2 <= b2) return n;
    m = mk_text_quads(t, b2, e2, &q);
    r = m < 0 ? NULL : (mk_quad *)realloc(*out, (size_t)(n + m + 1) * sizeof *r);
    if (!r) { free(q); free(*out); *out = NULL; return -1; }
    if (m) memcpy(r + n, q, (size_t)m * sizeof *r);
    free(q);
    *out = r;
    return n + m;
}

static int page_items(const mk_textpage *t, const mk_pii_cfg *cfg, unsigned types, mk_pii_list *L)
{
    int base = L->n, pass, i, rc = 0;
    for (pass = 0; pass < 2 && !rc; pass++) {
        const mk_textpage *p = pass == 0 ? t : t->alt;
        mk_pii_stream st;
        mk_pii_ml ml;
        if (!p) continue;
        memset(&ml, 0, sizeof ml);
        st.cp = p->norm; st.lc = p->norm_lc; st.n = p->n_norm; st.xpos = page_xpos; st.user = p; st.brk = page_brk; st.anc = NULL; st.nanc = 0;
        st.read = t->read || (t->scanned && !t->picture);                             /* a scan's own text layer was read from the picture too, by the scanner; a typed page with pictures on it was typed */
        mk_pii_run_matchers(&st, cfg, types, &ml);
        for (i = 0; i < ml.n && !rc; i++) {
            const mk_pii_m *m = &ml.a[i];
            mk_span sp, sp2;
            mk_pii_item *it;
            mk_hit h;
            sp.begin = m->begin; sp.end = m->end; sp2.begin = m->b2; sp2.end = m->e2;
            if (mk_text_hit_from_spans(p, sp, sp2, &h) < 0) { rc = -1; break; }
            if (m->mb != m->begin || m->me != m->end || m->mb2 != m->b2) {           /* the preset: only the removed part */
                mk_quad *mq = NULL;
                int nm = two_quads(p, m->mb, m->me, m->mb2, m->me2, &mq);
                if (nm < 0) { mk_text_hits_free(&h, 1); rc = -1; break; }
                free(h.mask); h.mask = mq; h.n_mask = nm;
            }
            if (m->short_by > 0) { reach(h.quads, h.n_quads, m->end - m->begin, m->short_by, t); reach(h.mask, h.n_mask, m->me - m->mb, m->short_by, t); }
            if (pass == 1) {                                                         /* the ActualText-ignored pass finds the same text again */
                int j, dup = 0;
                mk_pii_item probe;
                memset(&probe, 0, sizeof probe);
                probe.h = h;
                for (j = base; j < L->n && !dup; j++) if (overlap_more_than(&L->a[j], &probe, 0.5f, 1.0f)) dup = 1;
                if (dup) { mk_text_hits_free(&h, 1); continue; }
            }
            if (!(it = list_add(L))) { mk_text_hits_free(&h, 1); rc = -1; break; }
            it->h = h;
            fill_item(it, m);
            it->x.pass2 = pass;
        }
        if (ml.oom) rc = -1;
        mk_pii_ml_free(&ml);
    }
    if (!rc) mk_pii_resolve(L, base);
    return rc;
}

/* The same value found at the same place in what was read before (items [b0, b1): from the picture, 1.1: by each reader in turn) and in the next source (items [b1, n): the next reader, at last
 * the text under the picture) is one hit (1.0.1): the finding of the surer one, the boxes of the earlier source, which is the picture, because that is where the ink is. Two different values at one place are two readings of one number: both stay, so that both are marked and both are looked for afterwards. */
static void merge_ocr(mk_pii_list *L, int b0, int b1)
{
    int i, j, w = b1;
    for (j = b1; j < L->n; j++) {
        mk_pii_item *u = &L->a[j], *o = NULL;
        for (i = b0; i < b1 && !o; i++) {
            mk_pii_item *c = &L->a[i];
            if (c->h.type == u->h.type && c->h.normalized && u->h.normalized && strcmp(c->h.normalized, u->h.normalized) == 0 && overlap_more_than(c, u, 0.30f, 0.0f)) o = c;
        }
        if (!o) { if (w != j) L->a[w] = *u; w++; continue; }
        if (u->h.conf > o->h.conf) {
            mk_pii_item t = *o;
            int uid = o->uid;
            *o = *u; *u = t;                                                         /* the boxes go back to where they were */
            o->uid = uid;
            u->h.quads = o->h.quads; u->h.mask = o->h.mask; u->h.n_quads = o->h.n_quads; u->h.n_mask = o->h.n_mask;
            o->h.quads = t.h.quads; o->h.mask = t.h.mask; o->h.n_quads = t.h.n_quads; o->h.n_mask = t.h.n_mask;
            o->h.flags = t.h.flags; o->x.pass2 = t.x.pass2;
        }
        mk_text_hits_free(&u->h, 1);
    }
    L->n = w;
}

/* ====================================================================== non-page locations (5.3.5) */

typedef struct { fz_context *ctx; pdf_document *pdf; const mk_pii_cfg *cfg; unsigned types; mk_pii_list *L; int oom, place; const char *cut; mk_pii_outside_fn each; void *user; } npc;      /* place: strings read so far; every pass walks them in the same order; cut: what of this kind of place was not read (1.1) */

static void np_string(npc *c, const char *text, int page, int loc, const char *kind, const char *key)
{
    char where[48];
    if (!text || !*text || c->oom) return;
    mk_np_where(where, kind, key);
    if (!strcmp(kind, "link")) {                                                  /* WP-2.2: a URI is read as the recipient reads it (percent-decoded, "+" a space in a query: mk_dec.c) */
        mk_dec d;
        int r = mk_dec_run(MK_DEC_PERCENT, text, &d);
        if (r < 0) { c->oom = 1; return; }
        if (r > 0) { if (mk_pii_scan_string(d.s, c->cfg, c->types, page, loc, where, c->L) < 0) c->oom = 1; mk_dec_free(&d); return; }
    }
    if (mk_pii_scan_string(text, c->cfg, c->types, page, loc, where, c->L) < 0) c->oom = 1;
}

/* holder: the annotation, bookmark, field or file specification that the string belongs to (NULL: there is only one such place). */
static void np_scan(npc *c, pdf_obj *holder, const char *text, int page, int loc, const char *kind, const char *key)
{
    int i, num;
    if (c->each) { if (text && *text) c->each(c->user, page, loc, kind, key, text); return; }      /* 1.2: the folder search wants the strings, not what is in them */
    i = c->L->n; num = holder ? pdf_to_num(c->ctx, holder) : 0;
    c->place++;
    np_string(c, text, page, loc, kind, key);
    for (; i < c->L->n; i++) { c->L->a[i].place = c->place; c->L->a[i].x.object = num; }
}

static const char *np_text(npc *c, pdf_obj *o) { return o && pdf_is_string(c->ctx, o) ? pdf_to_text_string(c->ctx, o) : NULL; }

static void np_annots(npc *c, int pg, int links)
{
    fz_context *ctx = c->ctx;
    pdf_obj *page = pdf_lookup_page_obj(ctx, c->pdf, pg), *an = pdf_dict_get(ctx, page, PDF_NAME(Annots));
    int k, n = pdf_array_len(ctx, an);
    for (k = 0; k < n; k++) {
        pdf_obj *a = pdf_array_get(ctx, an, k), *sub;
        char kind[40];
        if (!pdf_is_dict(ctx, a)) continue;
        sub = pdf_dict_get(ctx, a, PDF_NAME(Subtype));
        if (pdf_name_eq(ctx, sub, PDF_NAME(Widget))) continue;                      /* form fields: the AcroForm walk */
        snprintf(kind, sizeof kind, "annotation:%s", pdf_to_name(ctx, sub));
        if (pdf_name_eq(ctx, sub, PDF_NAME(Link))) {
            if (links) np_scan(c, a, np_text(c, pdf_dict_getl(ctx, a, PDF_NAME(A), PDF_NAME(URI), NULL)), pg, MK_LOC_ANNOT, "link", "uri");
            continue;
        }
        {
            char w[48], *rich;
            const char *body = np_text(c, pdf_dict_get(ctx, a, PDF_NAME(Contents))), *fname = NULL;
            if (pdf_name_eq(ctx, sub, PDF_NAME(FileAttachment))) {                    /* the file name and its description live in the file specification */
                pdf_obj *fs = pdf_dict_get(ctx, a, PDF_NAME(FS));
                fname = np_text(c, pdf_dict_get(ctx, fs, PDF_NAME(UF)));
                if (!fname) fname = np_text(c, pdf_dict_get(ctx, fs, PDF_NAME(F)));
                np_scan(c, fs, fname, pg, MK_LOC_ATTACHMENT_NAME, "attachment", "file");
                np_scan(c, fs, np_text(c, pdf_dict_get(ctx, fs, PDF_NAME(Desc))), pg, MK_LOC_ATTACHMENT_NAME, "attachment", "description");
            }
            snprintf(w, sizeof w, "%s:contents", kind + 11);
            if (!fname || !body || strcmp(body, fname) != 0) np_scan(c, a, body, pg, MK_LOC_ANNOT, "annotation", w);     /* the same name is not reported twice */
            snprintf(w, sizeof w, "%s:author", kind + 11);
            np_scan(c, a, np_text(c, pdf_dict_get(ctx, a, PDF_NAME(T))), pg, MK_LOC_ANNOT, "annotation", w);
            snprintf(w, sizeof w, "%s:subject", kind + 11);                               /* 1.0.1: the title line of a comment, and its rich text where that says something else than /Contents */
            np_scan(c, a, np_text(c, pdf_dict_get(ctx, a, PDF_NAME(Subj))), pg, MK_LOC_ANNOT, "annotation", w);
            snprintf(w, sizeof w, "%s:richtext", kind + 11);
            rich = mk_rich_text(ctx, a);
            np_scan(c, a, rich, pg, MK_LOC_ANNOT, "annotation", w);
            free(rich);
        }
    }
}

typedef struct { npc *c; pdf_obj *f; const char *name; } np_field;

static void np_field_text(fz_context *ctx, void *arg, const char *place, const char *text)
{
    const np_field *a = (const np_field *)arg;
    (void)ctx;
    np_scan(a->c, a->f, text, -1, MK_LOC_FORM, place, a->name ? a->name : "");
}

static void np_fields(npc *c, pdf_obj *f, int depth, mk_objset *met)
{
    fz_context *ctx = c->ctx;
    int k, n;
    pdf_obj *kids;
    np_field a;
    if (!pdf_is_dict(ctx, f)) return;
    if (depth > MK_NP_DEPTH) { c->cut = "The form has more levels than are read."; return; }
    if (!mk_objset_new_obj(ctx, met, f)) return;                                     /* 1.1: each field once (a tree that runs back into itself was read again and again) */
    a.c = c; a.f = f; a.name = np_text(c, pdf_dict_get(ctx, f, PDF_NAME(T)));
    fz_try(ctx) mk_field_texts(ctx, f, np_field_text, &a);                           /* 1.1: up to then the string /V alone */
    fz_catch(ctx) { fz_report_error(ctx); c->cut = "A form field could not be read."; }
    np_scan(c, f, a.name, -1, MK_LOC_FORM, "form-name", "");
    kids = pdf_dict_get(ctx, f, PDF_NAME(Kids));
    n = pdf_array_len(ctx, kids);
    for (k = 0; k < n; k++) np_fields(c, pdf_array_get(ctx, kids, k), depth + 1, met);
}

static void np_outline(npc *c, pdf_obj *first)
{
    fz_context *ctx = c->ctx;
    pdf_obj *stack[32], *n = first, *kid, *next;
    int depth = 0;
    mk_objset met = { NULL, 0 };
    fz_var(met);
    fz_try(ctx) while (n) {                                                        /* 1.1: to the last one (the count that ended it at 50,000 guarded against circles, which the set does) */
        if (!mk_objset_new_obj(ctx, &met, n)) { n = depth > 0 ? pdf_dict_get(ctx, stack[--depth], PDF_NAME(Next)) : NULL; continue; }     /* 1.0.1: a chain that runs back into itself ends here */
        np_scan(c, n, np_text(c, pdf_dict_get(ctx, n, PDF_NAME(Title))), -1, MK_LOC_OUTLINE, "outline", "title");
        kid = pdf_dict_get(ctx, n, PDF_NAME(First));
        if (kid && depth < 31) { stack[depth++] = n; n = kid; continue; }
        if (kid) c->cut = "The bookmarks have more levels than are read.";
        for (;;) {
            next = pdf_dict_get(ctx, n, PDF_NAME(Next));
            if (next) { n = next; break; }
            if (depth == 0) { n = NULL; break; }
            n = stack[--depth];
        }
    }
    fz_always(ctx) mk_objset_drop(ctx, &met);
    fz_catch(ctx) fz_rethrow(ctx);
}

static void np_files(npc *c, pdf_obj *node, int depth, mk_objset *met)
{
    fz_context *ctx = c->ctx;
    pdf_obj *names, *kids;
    int k, n;
    if (!pdf_is_dict(ctx, node)) return;
    if (depth > MK_NP_DEPTH) { c->cut = "The list of attachments has more levels than are read."; return; }
    if (!mk_objset_new_obj(ctx, met, node)) return;
    names = pdf_dict_get(ctx, node, PDF_NAME(Names));
    n = pdf_array_len(ctx, names);
    for (k = 0; k + 1 < n; k += 2) {
        pdf_obj *fs = pdf_array_get(ctx, names, k + 1);
        const char *nm = np_text(c, pdf_dict_get(ctx, fs, PDF_NAME(UF)));
        if (!nm) nm = np_text(c, pdf_dict_get(ctx, fs, PDF_NAME(F)));
        const char *key = np_text(c, pdf_array_get(ctx, names, k));
        if (key && (!nm || strcmp(key, nm) != 0)) np_scan(c, fs, key, -1, MK_LOC_ATTACHMENT_NAME, "attachment", "name");   /* the tree key is usually the file name */
        np_scan(c, fs, nm, -1, MK_LOC_ATTACHMENT_NAME, "attachment", "file");
        np_scan(c, fs, np_text(c, pdf_dict_get(ctx, fs, PDF_NAME(Desc))), -1, MK_LOC_ATTACHMENT_NAME, "attachment", "description");
    }
    kids = pdf_dict_get(ctx, node, PDF_NAME(Kids));
    n = pdf_array_len(ctx, kids);
    for (k = 0; k < n; k++) np_files(c, pdf_array_get(ctx, kids, k), depth + 1, met);
}

/* Page label prefixes (/PageLabels, a number tree whose entries may carry /P: "홍길동-1"): a place outside the page text that can hold a name (carried item C24, WP-2.3). Location
 * MK_LOC_METADATA, where "pagelabel:prefix", page -1: the review list shows it with the document information. */
static void np_labels(npc *c, pdf_obj *node, int depth, mk_objset *met)
{
    fz_context *ctx = c->ctx;
    pdf_obj *nums, *kids;
    int k, n;
    if (!pdf_is_dict(ctx, node)) return;
    if (depth > MK_NP_DEPTH) { c->cut = "The page labels have more levels than are read."; return; }
    if (!mk_objset_new_obj(ctx, met, node)) return;
    nums = pdf_dict_get(ctx, node, PDF_NAME(Nums));
    n = pdf_array_len(ctx, nums);
    for (k = 0; k + 1 < n; k += 2) np_scan(c, pdf_array_get(ctx, nums, k + 1), np_text(c, pdf_dict_get(ctx, pdf_array_get(ctx, nums, k + 1), PDF_NAME(P))), -1, MK_LOC_METADATA, "pagelabel", "prefix");
    kids = pdf_dict_get(ctx, node, PDF_NAME(Kids));
    n = pdf_array_len(ctx, kids);
    for (k = 0; k < n; k++) np_labels(c, pdf_array_get(ctx, kids, k), depth + 1, met);
}

static void np_info(npc *c)
{
    fz_context *ctx = c->ctx;
    pdf_obj *info = pdf_dict_get(ctx, pdf_trailer(ctx, c->pdf), PDF_NAME(Info));
    int i, n = pdf_is_dict(ctx, info) ? pdf_dict_len(ctx, info) : 0;
    for (i = 0; i < n; i++) np_scan(c, NULL, np_text(c, pdf_dict_get_val(ctx, info, i)), -1, MK_LOC_METADATA, "info", pdf_to_name(ctx, pdf_dict_get_key(ctx, info, i)));
}

/* 1.1: the numbers that programs give to a document and to every version of it ("xmp.did:0263337298745FC022418704E44C595B", 32 hexadecimal digits, a dash here and there). One in four hundred held what looks
 * like a telephone number, and a file from Photoshop can list a hundred thousand of them. */
static void blank_ids(char *s)
{
    while (*s) {
        size_t n = strspn(s, "0123456789ABCDEFabcdef-"), k, letters = 0;
        if (n >= 24) {
            for (k = 0; k < n; k++) if (s[k] > '9') letters++;
            if (letters >= 4) memset(s, '_', n);
        }
        s += n ? n : 1;
    }
}

static void np_xmp(npc *c)
{
    fz_context *ctx = c->ctx;
    pdf_obj *md = pdf_dict_getl(ctx, pdf_trailer(ctx, c->pdf), PDF_NAME(Root), PDF_NAME(Metadata), NULL);
    fz_buffer *b = NULL;
    fz_var(b);
    if (!md) return;
    fz_try(ctx) {
        unsigned char *d = NULL;
        size_t n;
        b = pdf_load_stream(ctx, md);
        n = fz_buffer_storage(ctx, b, &d);
        if (d && n && n < MK_XMP_MAX) {                                             /* the whole packet as text; tags only add boundaries */
            char *s = dupn((const char *)d, n);
            if (s) { blank_ids(s); np_scan(c, NULL, s, -1, MK_LOC_METADATA, "xmp", ""); free(s); } else c->oom = 1;
        } else if (n) c->cut = "The XMP metadata is larger than is read.";          /* 1.1: 8 MB (it was 1 MB, and nobody was told) */
    }
    fz_always(ctx) fz_drop_buffer(ctx, b);
    fz_catch(ctx) fz_rethrow(ctx);
}

/* One failing section must not hide the others: it is reported as a warning. */
#define NP_TRY(code, ...) do { c.cut = NULL; fz_try(ctx) { __VA_ARGS__; } fz_catch(ctx) { np_warn(warnings, code, fz_caught_message(ctx)); failed++; } \
                               if (c.cut) { np_warn(warnings, code, c.cut); failed++; } mk_objset_drop(ctx, &met); } while (0)

static void np_warn(mk_json_out *w, const char *code, const char *msg)
{
    if (!w) return;
    mk_json_begin_object(w);
    mk_json_kstr(w, "code", "NONPAGE_SCAN_INCOMPLETE");
    mk_json_kstr(w, "location", code);
    mk_json_kstr(w, "message", msg);
    mk_json_end_object(w);
}

static int scan_nonpage(mk_session *s, const mk_pii_opts *o, const mk_pii_cfg *cfg, unsigned types, mk_pii_list *L, mk_json_out *warnings)
{
    fz_context *ctx = s->ctx;
    npc c;
    int failed = 0, pg, np = mk_page_count(s);
    pdf_obj *root;
    mk_objset met = { NULL, 0 };
    if (!s->pdf) return 0;
    fz_var(failed); fz_var(met);
    memset(&c, 0, sizeof c);
    c.ctx = ctx; c.pdf = s->pdf; c.cfg = cfg; c.types = types; c.L = L;
    root = pdf_dict_get(ctx, pdf_trailer(ctx, s->pdf), PDF_NAME(Root));
    if (o->scan_annotations) NP_TRY("annotations", for (pg = 0; pg < np; pg++) np_annots(&c, pg, 1));
    if (o->scan_forms) NP_TRY("forms", { pdf_obj *fl = pdf_dict_getl(ctx, root, PDF_NAME(AcroForm), PDF_NAME(Fields), NULL); int k, n = pdf_array_len(ctx, fl);
                                         for (k = 0; k < n; k++) np_fields(&c, pdf_array_get(ctx, fl, k), 0, &met); });
    if (o->scan_outline) NP_TRY("outline", np_outline(&c, pdf_dict_getl(ctx, root, PDF_NAME(Outlines), PDF_NAME(First), NULL)));
    if (o->scan_metadata) {
        NP_TRY("info", np_info(&c));
        NP_TRY("xmp", np_xmp(&c));
        NP_TRY("attachments", np_files(&c, pdf_dict_getl(ctx, root, PDF_NAME(Names), PDF_NAME(EmbeddedFiles), NULL), 0, &met));
        NP_TRY("pagelabels", np_labels(&c, pdf_dict_get(ctx, root, PDF_NAME(PageLabels)), 0, &met));
    }
    return c.oom ? -1 : failed;
}

int mk_pii_outside(mk_session *s, mk_pii_outside_fn each, void *user)
{
    fz_context *ctx = s->ctx;
    npc c;
    mk_json_out *warnings = NULL;
    int failed = 0, pg, np = mk_page_count(s);
    pdf_obj *root;
    mk_objset met = { NULL, 0 };
    if (!s->pdf) return 0;
    fz_var(failed); fz_var(met);
    memset(&c, 0, sizeof c);
    c.ctx = ctx; c.pdf = s->pdf; c.each = each; c.user = user;
    root = pdf_dict_get(ctx, pdf_trailer(ctx, s->pdf), PDF_NAME(Root));
    for (pg = 0; pg < np; pg++) NP_TRY("annotations", np_annots(&c, pg, 0));
    NP_TRY("forms", { pdf_obj *fl = pdf_dict_getl(ctx, root, PDF_NAME(AcroForm), PDF_NAME(Fields), NULL); int k, n = pdf_array_len(ctx, fl);
                      for (k = 0; k < n; k++) np_fields(&c, pdf_array_get(ctx, fl, k), 0, &met); });
    NP_TRY("outline", np_outline(&c, pdf_dict_getl(ctx, root, PDF_NAME(Outlines), PDF_NAME(First), NULL)));
    NP_TRY("info", np_info(&c));
    NP_TRY("attachments", np_files(&c, pdf_dict_getl(ctx, root, PDF_NAME(Names), PDF_NAME(EmbeddedFiles), NULL), 0, &met));
    return failed;
}

void mk_pii_today(mk_pii_cfg *c) { fill_today(c); }

int mk_pii_match_text(const mk_textpage *p, const mk_pii_cfg *cfg, unsigned types, mk_pii_ml *out)
{
    mk_pii_stream st;
    st.cp = p->norm; st.lc = p->norm_lc; st.n = p->n_norm; st.xpos = page_xpos; st.user = p; st.brk = page_brk; st.anc = NULL; st.nanc = 0;
    st.read = p->read || (p->scanned && !p->picture);
    return mk_pii_run_matchers(&st, cfg, types, out);
}

/* ====================================================================== confirmed names, found everywhere (decision 0008) */

#define KEEP_ENTRIES 3000000        /* stream entries kept for the second pass: 12 MB; pages beyond that are read again */

typedef struct { char norm[64]; int uid; } prom;
typedef struct { prom *a; int n, cap, *slot, nslot; } proms;                      /* 1.0.1: as many names as the document confirms (a cut at 256 left the later names of a long roster in the file); slot: a hash index, -1 is free */

static void proms_free(proms *p) { free(p->a); free(p->slot); memset(p, 0, sizeof *p); }

static int proms_find(const proms *p, const char *norm, unsigned *at)
{
    unsigned h = 2166136261u;
    const char *c;
    if (!p->nslot) return -1;
    for (c = norm; *c; c++) h = (h ^ (unsigned char)*c) * 16777619u;
    for (h &= (unsigned)p->nslot - 1; p->slot[h] >= 0; h = (h + 1) & ((unsigned)p->nslot - 1)) if (strcmp(p->a[p->slot[h]].norm, norm) == 0) return p->slot[h];
    if (at) *at = h;
    return -1;
}

static int proms_grow(proms *p)
{
    int nc = p->cap ? p->cap * 2 : 64, ns = nc * 2, i, *slot;
    prom *na = (prom *)realloc(p->a, (size_t)nc * sizeof *na);
    if (!na) return -1;
    p->a = na;
    if (!(slot = (int *)malloc((size_t)ns * sizeof *slot))) return -1;
    for (i = 0; i < ns; i++) slot[i] = -1;
    free(p->slot); p->slot = slot; p->nslot = ns; p->cap = nc;
    for (i = 0; i < p->n; i++) { unsigned at = 0; proms_find(p, p->a[i].norm, &at); p->slot[at] = i; }
    return 0;
}

/* The normalised stream of a page kept from the first pass (4 bytes an entry): the second pass runs the matcher on it first and reads a page again only when
 * it finds the name there, so a document that confirms a name does not pay for a second extraction of every page. */
enum { N_KEEP = 2 + MK_OCR_READS };
typedef struct { uint32_t *cp[N_KEEP]; int n[N_KEEP]; unsigned char split[N_KEEP], lost; } pkeep;       /* split: the page implies word spaces by position, which the kept copy cannot show (WP-2.3b); from 2: the readings of the picture; lost: something could not be kept (1.0.1) */

static void keep_page(pkeep *k, const mk_textpage *t, int at, long *budget)
{
    int pass, i;
    for (pass = 0; pass < 2; pass++) {
        const mk_textpage *p = pass == 0 ? t : t->alt;
        int s = at + pass;
        if (!p || p->n_norm <= 0) continue;
        if (*budget < p->n_norm || !(k->cp[s] = (uint32_t *)malloc((size_t)p->n_norm * sizeof *k->cp[s]))) { k->lost = 1; continue; }
        memcpy(k->cp[s], p->norm, (size_t)p->n_norm * sizeof *k->cp[s]);
        k->n[s] = p->n_norm; *budget -= p->n_norm;
        for (i = 1; i < p->n_norm && !k->split[s]; i++) if (mk_text_word_gap(p, i)) k->split[s] = 1;
    }
}

static void keep_free(pkeep *k, int n)
{
    int i, s;
    if (!k) return;
    for (i = 0; i < n; i++) for (s = 0; s < N_KEEP; s++) free(k[i].cp[s]);
    free(k);
}

/* Would the promoted matcher find a name in the kept stream? (Hangul names only, so the lower-cased stream is the stream itself.) 1 yes or unknown, 0 no. */
static int keep_matches(const pkeep *k, const mk_pii_cfg *cfg)
{
    int pass, found = 0, any = 0;
    for (pass = 0; pass < N_KEEP; pass++) any |= k->cp[pass] != NULL;
    if (k->lost || !any) return 1;                                                   /* nothing kept for this page, or not all of it: read it */
    for (pass = 0; pass < N_KEEP && !found; pass++) {
        mk_pii_stream st;
        mk_pii_ml ml;
        if (!k->cp[pass]) continue;
        if (k->split[pass]) return 1;                                                /* a page with word spaces by position is read again: the name matcher sees them only on the page */
        memset(&ml, 0, sizeof ml);
        st.cp = k->cp[pass]; st.lc = k->cp[pass]; st.n = k->n[pass]; st.xpos = NULL; st.user = NULL; st.brk = NULL; st.anc = NULL; st.nanc = 0; st.read = 0;
        mk_pii_run_matchers(&st, cfg, 1u << MK_PII_NAME, &ml);
        found = ml.n > 0 || ml.oom;
        mk_pii_ml_free(&ml);
    }
    return found;
}

static int hangul_name(const char *s)
{
    const char *p = s;
    uint32_t c;
    int n = 0;
    while ((c = mk_utf8_next(&p)) != 0) { if (c < 0xAC00u || c > 0xD7A3u) return 0; n++; }
    return n >= 2;
}

/* The distinct Hangul name strings with at least one checked hit of layer (a) or (b), each with the uid of its first such hit (WP-4.7, R11). */
static int collect_sources(const mk_pii_list *L, proms *pr)
{
    int i;
    for (i = 0; i < L->n; i++) {
        const mk_pii_item *it = &L->a[i];
        char norm[sizeof pr->a[0].norm];
        unsigned at = 0;
        if (it->h.type != MK_PII_NAME || (it->x.layer != 'b' && it->x.layer != 'a') || !it->h.checked || !it->h.normalized || !hangul_name(it->h.normalized)) continue;
        if (pr->n == pr->cap && proms_grow(pr) != 0) return -1;
        snprintf(norm, sizeof norm, "%s", it->h.normalized);
        if (proms_find(pr, norm, &at) >= 0) continue;
        memcpy(pr->a[pr->n].norm, norm, sizeof norm);
        pr->a[pr->n].uid = it->uid;
        pr->slot[at] = pr->n++;
    }
    return 0;
}

static int source_uid(const proms *pr, const char *norm)
{
    int k = proms_find(pr, norm, NULL);
    return k >= 0 ? pr->a[k].uid : 0;
}

/* The hit becomes (or is made) a propagated one: Medium, checked, from its source. */
static void make_prop(mk_pii_item *it, const char *variant, int from_uid)
{
    static const struct { const char *v, *rule; } k[] = { { "exact", "name.p.exact" }, { "spaced", "name.p.spaced" }, { "suffix", "name.p.suffix" }, { "particle", "name.p.particle" } };
    size_t i;
    const char *rule = "name.p";
    for (i = 0; i < sizeof k / sizeof *k; i++) if (variant && strcmp(variant, k[i].v) == 0) rule = k[i].rule;
    it->h.conf = MK_CONF_MEDIUM; it->h.checked = 1; it->h.score = 0.6f; it->h.rule = rule; it->h.subtype = MK_NAME_SUB_PROPAGATED;
    it->x.subtype = mk_pii_subtype_name(MK_PII_NAME, MK_NAME_SUB_PROPAGATED);
    it->x.layer = 'p'; it->x.variant = variant; it->x.tags &= ~(unsigned)MK_TAG_INSIDE_WORD;
    it->from_uid = from_uid;
}

/* 1.1: the letters of a confirmed name inside other words: shown, Low and unchecked. */
static void make_inside(mk_pii_item *it, int from_uid)
{
    it->h.conf = MK_CONF_LOW; it->h.checked = 0; it->h.score = 0.3f; it->h.rule = "name.p.inside"; it->h.subtype = MK_NAME_SUB_PROPAGATED;
    it->x.subtype = mk_pii_subtype_name(MK_PII_NAME, MK_NAME_SUB_PROPAGATED);
    it->x.layer = 'p'; it->x.tags |= MK_TAG_INSIDE_WORD;
    it->from_uid = from_uid;
}

/* Any unchecked Low-confidence name hit (whether layer (b) weak context or layer (c) sweep) is upgraded when confirmed elsewhere (WP-4.7, R11). */
static int upgradable(const mk_pii_item *it) { return it->h.type == MK_PII_NAME && !it->h.checked && it->h.conf == MK_CONF_LOW; }

/* 1.1: is the item a name that may stand for the match with these tags? The letters of one name inside other words do not stand for another name that they share a syllable with ("정하 나라" where 하나 and 정하
 * are confirmed: the hit "하 나" was ticked, and 정 stayed). */
static int same_place(const mk_pii_item *it, unsigned tags) { return it->h.type == MK_PII_NAME && ((tags & MK_TAG_INSIDE_WORD) || !(it->x.tags & MK_TAG_INSIDE_WORD)); }

/* 1.1: does the item stand for this match, which is then not listed again? It has to say the same or to reach over all of the match: where one reading of a picture ends a name too early ("이민" for "이민정"), the
 * whole one is listed beside it, or its last syllable would stay. */
static int stands_for(const mk_pii_item *it, const mk_pii_item *m, const char *norm, unsigned tags, float grow)
{
    if (!same_place(it, tags) || !overlap_more_than(it, m, 0.5f, grow)) return 0;
    if ((tags & MK_TAG_INSIDE_WORD) || (norm && it->h.normalized && !strcmp(norm, it->h.normalized))) return 1;
    return m->h.n_quads > 0 ? mk_vp_covers(it->h.quads, it->h.n_quads, m->h.quads, m->h.n_quads) : it->sb <= m->sb && it->se >= m->se;
}

/* base: where the hits that this pass adds for the page begin (a page has two texts when it was recognised: 1.0.1). */
static int promote_page(const mk_textpage *t, const mk_pii_cfg *cfg, mk_pii_list *L, const proms *pr, int pf, int pt, int base)
{
    int pass, i, rc = 0;
    for (pass = 0; pass < 2 && !rc; pass++) {
        const mk_textpage *p = pass == 0 ? t : t->alt;
        mk_pii_stream st;
        mk_pii_ml ml;
        if (!p) continue;
        memset(&ml, 0, sizeof ml);
        st.cp = p->norm; st.lc = p->norm_lc; st.n = p->n_norm; st.xpos = page_xpos; st.user = p; st.brk = page_brk; st.anc = NULL; st.nanc = 0; st.read = 0;
        mk_pii_run_matchers(&st, cfg, 1u << MK_PII_NAME, &ml);
        for (i = 0; i < ml.n && !rc; i++) {
            const mk_pii_m *m = &ml.a[i];
            mk_span sp;
            mk_pii_item *it, probe;
            mk_hit h;
            int j, hit = -1;
            sp.begin = m->begin; sp.end = m->end;
            if (mk_text_hit_from_span(p, sp, &h) < 0) { rc = -1; break; }
            if (m->mb != m->begin || m->me != m->end) {
                mk_quad *mq = NULL;
                int nm = mk_text_quads(p, m->mb, m->me, &mq);
                if (nm < 0) { mk_text_hits_free(&h, 1); rc = -1; break; }
                free(h.mask); h.mask = mq; h.n_mask = nm;
            }
            memset(&probe, 0, sizeof probe);
            probe.h = h;
            for (j = pf; j < pt && hit < 0; j++) if (stands_for(&L->a[j], &probe, m->norm, m->tags, 1.0f)) hit = j;
            for (j = base; j < L->n && hit < 0; j++) if (stands_for(&L->a[j], &probe, m->norm, m->tags, 1.0f)) hit = j;
            if (hit >= 0) {                                                          /* already reported: upgrade it in place, never a second hit */
                if (!(m->tags & MK_TAG_INSIDE_WORD) && upgradable(&L->a[hit])) make_prop(&L->a[hit], m->variant, source_uid(pr, m->norm));
                mk_text_hits_free(&h, 1);
                continue;
            }
            if (!(it = list_add(L))) { mk_text_hits_free(&h, 1); rc = -1; break; }
            it->h = h;
            fill_item(it, m);
            it->x.pass2 = pass;
            if (m->tags & MK_TAG_INSIDE_WORD) make_inside(it, source_uid(pr, m->norm)); else make_prop(it, m->variant, source_uid(pr, m->norm));
        }
        if (ml.oom) rc = -1;
        mk_pii_ml_free(&ml);
    }
    return rc;
}

static int promote_nonpage(mk_session *s, const mk_pii_opts *o, const mk_pii_cfg *cfg, mk_pii_list *L, const proms *pr)
{
    mk_pii_list L2;
    int k, j, rc = 0;
    memset(&L2, 0, sizeof L2);
    if (scan_nonpage(s, o, cfg, 1u << MK_PII_NAME, &L2, NULL) < 0) { mk_pii_list_free(&L2); return -1; }
    for (k = 0; k < L2.n && !rc; k++) {
        mk_pii_item *n2 = &L2.a[k], *it;
        int hit = -1, uid;
        for (j = 0; j < L->n && hit < 0; j++) if (stands_for(&L->a[j], n2, n2->h.normalized, n2->x.tags, 0.0f)) hit = j;
        if (hit >= 0) {
            if (!(n2->x.tags & MK_TAG_INSIDE_WORD) && upgradable(&L->a[hit])) make_prop(&L->a[hit], n2->x.variant, source_uid(pr, n2->h.normalized));
            continue;
        }
        if (!(it = list_add(L))) { rc = -1; break; }
        uid = it->uid;
        *it = *n2;                                                                   /* the strings move with the item */
        it->uid = uid;
        memset(&n2->h, 0, sizeof n2->h);
        if (it->x.tags & MK_TAG_INSIDE_WORD) make_inside(it, source_uid(pr, it->h.normalized)); else make_prop(it, it->x.variant, source_uid(pr, it->h.normalized));
    }
    mk_pii_list_free(&L2);
    return rc;
}

/* The second pass of decision 0008: every confirmed name, found again over the same pages and the non-page locations. */
static mk_status propagate_names(mk_session *s, const mk_pii_opts *o, mk_pii_run *run, const mk_pii_cfg *cfg, mk_pii_list *L, const int *pages, int npg,
                                 int tflags, int do_nonpage, const pkeep *pk, mk_progress *p)
{
    proms pr;
    int npr, i, j, rc = 0, np = mk_page_count(s), *pf, *pt;
    mk_name_query *q;
    mk_name_cfg nf;
    mk_name_ctx *nc2;
    mk_pii_cfg c2;
    double t0;
    memset(&pr, 0, sizeof pr);
    if (collect_sources(L, &pr) != 0) { proms_free(&pr); return mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory"); }
    if ((npr = pr.n) == 0) { proms_free(&pr); return MK_OK; }
    t0 = mk_os_now_ms();
    q = (mk_name_query *)calloc((size_t)npr, sizeof *q);
    pf = (int *)malloc((size_t)(np > 0 ? np : 1) * sizeof *pf); pt = (int *)calloc((size_t)(np > 0 ? np : 1), sizeof *pt);
    if (!q || !pf || !pt) { free(q); free(pf); free(pt); proms_free(&pr); return mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory"); }
    for (i = 0; i < np; i++) pf[i] = -1;
    for (j = 0; j < L->n; j++) {                                                     /* where each page's hits of the first pass sit */
        int pg = L->a[j].h.page;
        if (L->a[j].h.location != MK_LOC_PAGE || pg < 0 || pg >= np) continue;
        if (pf[pg] < 0) pf[pg] = j;
        pt[pg] = j + 1;
    }
    for (i = 0; i < npr; i++) snprintf(q[i].display, sizeof q[i].display, "%s", pr.a[i].norm);
    memset(&nf, 0, sizeof nf);
    if (run) { nf.mark_title = run->name_mark_title; nf.stop = run->stop_words; nf.n_stop = run->n_stop; }
    nc2 = mk_name_ctx_promoted(q, npr, &nf);
    free(q);
    if (!nc2) { free(pf); free(pt); proms_free(&pr); return mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory"); }
    c2 = *cfg;
    c2.names = nc2;
    for (i = 0; i < npg && !rc; i++) {
        mk_textpage *t = NULL;
        int pg = pages ? pages[i] : i, base = L->n, from, to, k;
        mk_status ts;
        if (p && p->abort) { mk_name_ctx_free(nc2); free(pf); free(pt); proms_free(&pr); return mk_fail(s, MK_E_CANCELLED, "CANCELLED", "the scan was cancelled"); }
        if (pk && !keep_matches(&pk[i], &c2)) continue;                              /* the kept stream has no promoted name: the page is not read again */
        if ((ts = mk_text_page(s, pg, tflags, &t)) != MK_OK) { mk_name_ctx_free(nc2); free(pf); free(pt); proms_free(&pr); return ts; }
        from = pf[pg] < 0 ? 0 : pf[pg]; to = pf[pg] < 0 ? 0 : pt[pg];
        for (k = 0; k < MK_OCR_READS && !rc && t->scanned; k++) {                    /* WP-2.5: the same texts as the first pass */
            int bad = 0;
            mk_textpage *oc = mk_ocr_cached_text(s, pg, k, t, &bad);
            if (bad) rc = -1;
            if (oc) { rc = promote_page(oc, &c2, L, &pr, from, to, base); mk_text_free(oc); }
        }
        if (!rc) rc = promote_page(t, &c2, L, &pr, from, to, base);
        mk_text_free(t);
    }
    if (!rc && do_nonpage) rc = promote_nonpage(s, o, &c2, L, &pr);
    mk_name_ctx_free(nc2);
    free(pf); free(pt); proms_free(&pr);
    if (rc < 0) return mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory while looking for the confirmed names");
    if (run) { run->propagated_names = npr; run->ms_propagate = mk_os_now_ms() - t0; }
    return MK_OK;
}

/* ====================================================================== the scan */

static int by_position(const void *pa, const void *pb)
{
    const mk_pii_item *a = (const mk_pii_item *)pa, *b = (const mk_pii_item *)pb;
    int pa_ = a->h.page < 0 ? 0x7fffffff : a->h.page, pb_ = b->h.page < 0 ? 0x7fffffff : b->h.page, c;
    if (pa_ != pb_) return pa_ < pb_ ? -1 : 1;
    if (a->h.n_quads > 0 && b->h.n_quads > 0) {
        float ya = floorf(a->h.quads[0].uly / 4.0f), yb = floorf(b->h.quads[0].uly / 4.0f);
        if (ya != yb) return ya < yb ? -1 : 1;
        if (a->h.quads[0].ulx != b->h.quads[0].ulx) return a->h.quads[0].ulx < b->h.quads[0].ulx ? -1 : 1;
        return 0;
    }
    if (a->h.location != b->h.location) return a->h.location < b->h.location ? -1 : 1;
    if ((c = strcmp(a->x.where, b->x.where)) != 0) return c;
    if (a->place != b->place) return a->place < b->place ? -1 : 1;
    return a->sb - b->sb;
}

void mk_pii_run_free(mk_pii_run *r)
{
    if (!r) return;
    free(r->unreliable); free(r->scanned); free(r->picture);
    r->unreliable = r->scanned = r->picture = NULL; r->n_unreliable = r->n_scanned = r->n_picture = 0;
}

static int push_page(int **arr, int *n, int pg)
{
    int *na = (int *)realloc(*arr, (size_t)(*n + 1) * sizeof **arr);
    if (!na) return -1;
    na[(*n)++] = pg; *arr = na;
    return 0;
}

mk_status mk_pii_scan_ex(mk_session *s, const mk_pii_opts *o, mk_pii_run *run, mk_hit **hits_out, mk_pii_info **info_out, int *n_out,
                         mk_json_out *warnings, mk_progress *p)
{
    mk_pii_opts def;
    mk_pii_cfg cfg;
    mk_pii_list L;
    mk_status st = MK_OK;
    mk_name_ctx *nc = NULL;
    unsigned types, p0;
    char (*keys)[32] = NULL;
    int i, k, npg, scanned = 0, nkeys = 0, flags;
    const int *pages = NULL;
    pkeep *pk = NULL;
    long keep_budget = KEEP_ENTRIES;
    if (!s || !hits_out || !n_out) return MK_E_ARG;
    *hits_out = NULL; *n_out = 0;
    if (info_out) *info_out = NULL;
    if (!o) { mk_pii_opts_init(&def); o = &def; }
    memset(&L, 0, sizeof L);
    memset(&cfg, 0, sizeof cfg);
    cfg.rrn_mask = o->rrn_mask; cfg.phone_rep = o->phone_representative; cfg.phone_ext = o->phone_include_ext;
    if (run) { cfg.year = run->today_y; cfg.month = run->today_m; cfg.day = run->today_d; mk_pii_run_free(run); run->pages_scanned = 0; run->ms_nonpage = 0; run->ms_propagate = 0; run->propagated_names = 0; }
    fill_today(&cfg);
    types = o->types;
    p0 = types & ((1u << MK_PII_NAME) | (1u << MK_PII_RRN) | (1u << MK_PII_PHONE));
    if (types & (1u << MK_PII_NAME)) {                                                 /* the typed names, the two layers, the user's stop words */
        mk_name_cfg nf;
        memset(&nf, 0, sizeof nf);
        nf.context = o->name_context; nf.sweep = o->name_sweep;
        if (run) { nf.mark_title = run->name_mark_title; nf.stop = run->stop_words; nf.n_stop = run->n_stop; }
        nc = mk_name_ctx_new(o->names, o->n_names, &nf);
        if (!nc) return mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory");
        cfg.names = nc;
    }
    flags = run && run->no_alt ? MK_TEXT_NO_ALT : 0;
    npg = mk_page_count(s);
    if (run && run->pages) { pages = run->pages; npg = run->n_pages; }
    for (k = 1; k <= (int)MK_PII_CUSTOM; k++) {                                       /* a type that is not built is said so, never "0 found" */
        if ((types & (1u << k)) && k != MK_PII_NAME && k != MK_PII_RRN && k != MK_PII_PHONE && warnings) {
            mk_json_begin_object(warnings);
            mk_json_kstr(warnings, "code", "TYPE_NOT_BUILT");
            mk_json_kstr(warnings, "type", mk_pii_type_name((mk_pii_type)k));
            mk_json_kstr(warnings, "message", "This type is not built yet; nothing was looked for.");
            mk_json_end_object(warnings);
        }
    }
    if (o->n_allow > 0) {
        keys = (char (*)[32])calloc((size_t)o->n_allow, sizeof *keys);
        if (!keys) { mk_name_ctx_free(nc); return mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory"); }
        for (i = 0; i < o->n_allow; i++) if (o->allow_list[i] && mk_pii_allow_key(o->allow_list[i], keys[nkeys], sizeof keys[0]) == 0) nkeys++;
    }
    if (p) { p->progress = 0; p->progress_max = npg; }
    if (nc && p0 && !(run && run->no_name_propagate) && npg > 0) pk = (pkeep *)calloc((size_t)npg, sizeof *pk);      /* NULL when out of memory: the second pass then reads every page */
    for (i = 0; i < npg && p0 && st == MK_OK; i++) {
        mk_textpage *t = NULL;
        int pg = pages ? pages[i] : i;
        double t0, t1, t2;
        if (p && p->abort) { st = mk_fail(s, MK_E_CANCELLED, "CANCELLED", "the scan was cancelled"); break; }
        t0 = mk_os_now_ms();
        if ((st = mk_text_page(s, pg, flags, &t)) != MK_OK) break;
        t1 = mk_os_now_ms();
        if ((t->unreliable || t->scanned || t->picture) && warnings) mk_text_warnings_json(t, warnings);
        if (run && t->unreliable && push_page(&run->unreliable, &run->n_unreliable, pg) < 0) st = mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory");
        if (run && t->scanned && push_page(&run->scanned, &run->n_scanned, pg) < 0) st = mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory");
        if (run && t->picture && !t->scanned && push_page(&run->picture, &run->n_picture, pg) < 0) st = mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory");    /* WP-2.7 (C50) */
        {                                                                                /* WP-2.5: a scanned page that was recognised is matched from its OCR index (1.1: each reading of it); the warning above stays. 1.0.1: and from the
                                                                                          * text that the scanner's own recognition left under the picture: either reading may have what the other misread */
            int b0 = L.n, b1, r, bad = 0;
            for (r = 0; r <= MK_OCR_READS && st == MK_OK && !bad; r++) {
                mk_textpage *oc = r == MK_OCR_READS ? t : t->scanned ? mk_ocr_cached_text(s, pg, r, t, &bad) : NULL;
                if (!oc) continue;
                b1 = L.n;
                bad = page_items(oc, &cfg, p0, &L) < 0;
                if (!bad && b1 > b0) merge_ocr(&L, b0, b1);
                if (pk && !bad) keep_page(&pk[i], oc, oc == t ? 0 : 2 + r, &keep_budget);
                if (oc != t) mk_text_free(oc);
            }
            if (!bad && (t->scanned || t->picture)) bad = drop_misread(&L, b0) < 0;
            if (bad) st = mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory while matching page %d", pg + 1);
        }
        t2 = mk_os_now_ms();
        if (run && run->ms_index) run->ms_index[i] = t1 - t0;
        if (run && run->ms_match) run->ms_match[i] = t2 - t1;
        mk_text_free(t);
        scanned++;
        if (p) p->progress = i + 1;
    }
    if (st == MK_OK && p0 && !pages && (o->scan_annotations || o->scan_forms || o->scan_outline || o->scan_metadata)) {
        double t0 = mk_os_now_ms();
        int rc = scan_nonpage(s, o, &cfg, p0, &L, warnings);
        if (run) { run->ms_nonpage = mk_os_now_ms() - t0; run->nonpage_cut = rc > 0 ? rc : 0; }
        if (rc < 0) st = mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory in the non-page locations");
    }
    if (st == MK_OK && nc && p0 && !(run && run->no_name_propagate))                  /* decision 0008: a confirmed name is looked for everywhere, before the fonts are judged */
        st = propagate_names(s, o, run, &cfg, &L, pages, npg, flags, !pages && (o->scan_annotations || o->scan_forms || o->scan_outline || o->scan_metadata), pk, p);
    keep_free(pk, npg); pk = NULL;
    if (run) { run->pages_scanned = scanned; run->cjk_requests = s->diag.fonts.cjk_requests; run->cjk_failed = s->diag.fonts.cjk_failed; }
    /* design 5.1 rule: read the pages first, then require the fonts, before any result or count leaves this function */
    if (st == MK_OK) st = mk_fonts_require(s);
    mk_name_ctx_free(nc);                                                            /* the matchers are done; hits own their strings */
    if (st != MK_OK) { mk_pii_list_free(&L); free(keys); return st; }
    for (i = 0; i < L.n; i++) {                                                      /* the allow list: never pre-checked */
        for (k = 0; k < nkeys; k++) {
            if (L.a[i].h.normalized && strcmp(L.a[i].h.normalized, keys[k]) == 0) {
                L.a[i].h.flags |= MK_HIT_ALLOWLISTED; L.a[i].h.checked = 0; L.a[i].x.tags |= MK_TAG_ALLOWLIST;
                break;
            }
        }
    }
    free(keys);
    if (L.n > 1) qsort(L.a, (size_t)L.n, sizeof *L.a, by_position);
    {
        mk_hit *h = (mk_hit *)malloc((size_t)(L.n ? L.n : 1) * sizeof *h);
        mk_pii_info *x = (mk_pii_info *)malloc((size_t)(L.n ? L.n : 1) * sizeof *x);
        if (!h || !x) { free(h); free(x); mk_pii_list_free(&L); return mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory"); }
        int *idmap = (int *)calloc((size_t)L.serial + 2, sizeof *idmap);                         /* uid to id: a propagated hit names its source by id */
        if (idmap) for (i = 0; i < L.n; i++) idmap[L.a[i].uid] = i + 1;
        for (i = 0; i < L.n; i++) { h[i] = L.a[i].h; h[i].id = i + 1; x[i] = L.a[i].x; x[i].from = idmap && L.a[i].from_uid > 0 ? idmap[L.a[i].from_uid] : 0; }
        free(idmap);
        *hits_out = h; *n_out = L.n;
        if (info_out) *info_out = x; else free(x);
    }
    free(L.a);
    return MK_OK;
}

mk_status mk_pii_scan(mk_session *s, const mk_pii_opts *o, mk_hit **hits, int *n, mk_json_out *warnings, mk_progress *p)
{
    mk_pii_info *info = NULL;
    mk_status st = mk_pii_scan_ex(s, o, NULL, hits, &info, n, warnings, p);
    free(info);
    return st;
}

void mk_pii_free(mk_hit *hits, int n)
{
    if (!hits) return;
    mk_text_hits_free(hits, n);
    free(hits);
}

/* ====================================================================== the items of design 4.7 */

static double r4(double v) { return floor(v * 10000.0 + 0.5) / 10000.0; }

static void write_quads(mk_json_out *j, const mk_quad *q, int n)
{
    int i, k;
    mk_json_begin_array(j);
    for (i = 0; i < n; i++) {
        const float *f = &q[i].ulx;
        mk_json_begin_array(j);
        for (k = 0; k < 8; k++) mk_json_num(j, r4(f[k]));
        mk_json_end_array(j);
    }
    mk_json_end_array(j);
}

void mk_pii_items_json(mk_json_out *j, const mk_hit *hits, const mk_pii_info *info, int n)
{
    static const char *const loc[] = { "page", "annotation", "form", "outline", "metadata", "attachment_name" };
    int i, k;
    mk_json_begin_array(j);
    for (i = 0; i < n; i++) {
        const mk_hit *h = &hits[i];
        const mk_pii_info *x = &info[i];
        mk_json_begin_object(j);
        mk_json_kint(j, "id", h->id);
        mk_json_kstr(j, "type", x->type);
        mk_json_kstr(j, "subtype", x->subtype);
        mk_json_kint(j, "page", h->page < 0 ? -1 : h->page + 1);
        mk_json_kstr(j, "location", h->location >= 0 && h->location <= MK_LOC_ATTACHMENT_NAME ? loc[h->location] : "?");
        if (x->where[0]) mk_json_kstr(j, "where", x->where);
        if (x->object > 0) mk_json_kint(j, "object", x->object);
        mk_json_kstr(j, "text", h->text);
        mk_json_kstr(j, "normalized", h->normalized);
        mk_json_key(j, "quads"); write_quads(j, h->quads, h->n_quads);
        mk_json_key(j, "mask"); write_quads(j, h->mask, h->n_mask);
        if (x->layer) {                                                              /* names: which layer, which variant or trigger */
            char lay[2] = { x->layer, '\0' };
            mk_json_kstr(j, "layer", lay);
            mk_json_kstr(j, "variant", x->variant ? x->variant : "");
            if (x->layer == 'c') mk_json_kstr(j, "review_group", "이름일 수 있음");
        }
        if (x->from > 0) mk_json_kint(j, "from", x->from);                          /* decision 0008: the hit that confirmed this name */
        mk_json_kstr(j, "confidence", mk_pii_conf_name(h->conf));
        mk_json_knum(j, "score", floor((double)h->score * 1000.0 + 0.5) / 1000.0);
        mk_json_kstr(j, "rule", h->rule ? h->rule : "");
        mk_json_kstr(j, "context", h->context);
        mk_json_key(j, "label");
        if (x->label) mk_json_str(j, x->label); else mk_json_null(j);
        mk_json_key(j, "flags");
        mk_json_begin_array(j);
        if (h->flags & MK_HIT_CROSSLINE) mk_json_str(j, "crossline");
        if (h->flags & MK_HIT_ALLOWLISTED) mk_json_str(j, "allowlisted");
        if (h->flags & MK_HIT_MASKED_ALREADY) mk_json_str(j, "masked_already");
        if (h->flags & MK_HIT_INVISIBLE_TEXT) mk_json_str(j, "invisible_text");
        if (h->flags & MK_HIT_FROM_IMAGE) mk_json_str(j, "from_image");
        if (x->pass2) mk_json_str(j, "second_pass");
        mk_json_end_array(j);
        mk_json_key(j, "tags");
        mk_json_begin_array(j);
        if (x->tags & MK_TAG_LONG_CHAIN) mk_json_str(j, "긴 번호의 일부");
        if (x->tags & MK_TAG_ACCOUNT_MAYBE) mk_json_str(j, "계좌번호 가능");
        if (x->tags & MK_TAG_REFERENCE) mk_json_str(j, "참고번호 가능");
        if (x->tags & MK_TAG_MISREAD) mk_json_str(j, "판독 불확실");
        if (x->tags & MK_TAG_ALLOWLIST) mk_json_str(j, "허용 목록");
        if (x->tags & MK_TAG_LANDLINE) mk_json_str(j, "landline");
        if (x->tags & MK_TAG_VOIP) mk_json_str(j, "voip");
        if (x->tags & MK_TAG_INSIDE_WORD) mk_json_str(j, "inside a longer word");
        mk_json_end_array(j);
        mk_json_key(j, "alternates");
        mk_json_begin_array(j);
        for (k = 0; k < x->n_alt; k++) mk_json_str(j, x->alt[k]);
        mk_json_end_array(j);
        mk_json_kbool(j, "checked", h->checked);
        mk_json_end_object(j);
    }
    mk_json_end_array(j);
}
