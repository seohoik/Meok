/* mk_verify.c: the verifier (design 5.6, WP-1.8). It runs on the bytes of the SAVED temp file, in a session of its own (a fresh MuPDF context with the
 * system-font loader), never on the in-memory document that was redacted.
 *
 *   V1 area empty of text          the text index of every marked page (both ActualText passes, every layer on): no character's centre inside a mark
 *   V2 targets gone from the pages every confirmed string searched across all pages, tolerant of spaces, line breaks, width and dashes (the same rule as a find)
 *   V3 targets gone elsewhere      every string object of the file (annotations, authors, form values, bookmarks, Info, link URIs, attachment names, page
 *                                  labels, stamp text, ...), XMP and other XML streams; plus the sanitise items that were applied must be absent
 *   V4 pixels covered              each marked page rendered at 100 dpi: 99 % of each mark's interior (shrunk 1 px) is black
 *   V5 nothing else under a mark   the page replayed through a recording device: text, images and vector items under a mark; text under a mark and an image
 *                                  whose pixels there are not blank fail, vector items warn
 *   V6 shared images               the pages that still draw the original of an image blanked on another page: is the same region blank there too
 *   V7 clean-up held               one revision; no /Thumb, /StructTreeRoot, /PieceInfo
 *   V8 raw scan                    the bytes of the file and of every inflated stream, in the ASCII, UTF-8, UTF-16BE and hex forms (mk_verify_raw.c)
 *   V9 file is sound               opens, was not repaired, page count, every marked page runs
 *   V10 OCR                        (WP-2.5) each marked page that is mostly picture is rendered and read by the OCR module (mk_ocr.c); a target that it can still read fails. Only when the
 *                                  plan asks for it (the document's OCR index was used), at most 30 pages; otherwise not_run, and cannot_verify when it was asked for and the engine failed
 *   V11 second search              (1.0.1, mk_verify_loose.c) the pages and every string once more for anything that looks like a number of a type the person searched for and that the search
 *                                  did not list. It warns and never fails; not_run when nothing was searched for
 *
 * A check that cannot run is "cannot_verify" and fails the whole result; a check with nothing to check is "not_run" and says so. Nothing passes by default. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_text.h"
#include "mk_ocr.h"
#include "mk_verify_int.h"

/* ================================================================ the plan */

static int grow(void **arr, int *cap, int n, size_t es)
{
    if (n < *cap) return 0;
    {
        int nc = *cap ? *cap * 2 : 8;
        void *na = realloc(*arr, (size_t)nc * es);
        if (!na) return -1;
        *arr = na; *cap = nc;
    }
    return 0;
}

static char *dup(const char *s)
{
    char *d;
    if (!s) s = "";
    d = (char *)malloc(strlen(s) + 1);
    if (d) strcpy(d, s);
    return d;
}

static mk_quad *dupq(const mk_quad *q, int n)
{
    mk_quad *d = (mk_quad *)malloc((size_t)(n > 0 ? n : 1) * sizeof *d);
    if (d && n > 0) memcpy(d, q, (size_t)n * sizeof *d);
    return d;
}

mk_verify_plan *mk_verify_plan_new(void) { return (mk_verify_plan *)calloc(1, sizeof(struct mk_verify_plan)); }

void mk_verify_plan_free(mk_verify_plan *p)
{
    int i;
    if (!p) return;
    for (i = 0; i < p->n_area; i++) free(p->area[i].q);
    for (i = 0; i < p->n_expect; i++) { free(p->expect[i]); free(p->etype[i]); }
    for (i = 0; i < p->n_kept; i++) { free(p->kept[i].q); free(p->kept[i].where); free(p->kept[i].text); mk_under_free(p->kept[i].under); }
    for (i = 0; i < p->n_shared; i++) { free(p->shared[i].blanked); free(p->shared[i].other); }
    free(p->area); free(p->expect); free(p->etype); free(p->eglobal); free(p->kept); free(p->shared); free(p->seg); free(p->no_text); mk_strix_free(&p->xi);
    free(p);
}

int mk_vp_add_area(mk_verify_plan *p, int page, const mk_quad *q, int n, int raster)
{
    mk_vp_area *a;
    if (grow((void **)&p->area, &p->cap_area, p->n_area, sizeof *p->area) != 0) return -1;
    a = &p->area[p->n_area];
    a->page = page; a->n = n; a->raster = raster; a->q = dupq(q, n);
    if (!a->q) return -1;
    p->n_area++;
    return 0;
}

int mk_vp_add_expect(mk_verify_plan *p, const char *text, const char *type)
{
    int i;
    if (!text || !text[0]) return -1;
    if ((i = mk_strix_find(&p->xi, p->expect, p->n_expect, text)) >= 0) return i;
    if (grow((void **)&p->expect, &p->cap_expect, p->n_expect, sizeof *p->expect) != 0) return -1;
    if (p->n_expect >= p->cap_expect || !(p->etype = (char **)realloc(p->etype, (size_t)p->cap_expect * sizeof *p->etype)) ||
        !(p->eglobal = (unsigned char *)realloc(p->eglobal, (size_t)p->cap_expect * sizeof *p->eglobal))) return -1;
    p->expect[p->n_expect] = dup(text);
    p->etype[p->n_expect] = dup(type ? type : "");
    p->eglobal[p->n_expect] = 0;
    if (!p->expect[p->n_expect] || !p->etype[p->n_expect]) return -1;
    return p->n_expect++;
}

static int text_covers(const char *t, const char *kept_text);

void mk_vp_mark_global(mk_verify_plan *p, const char *text)
{
    int i, idx;
    if (!p || !text || !text[0]) return;
    idx = mk_vp_add_expect(p, text, "");
    if (idx >= 0 && p->eglobal) p->eglobal[idx] = 1;
    for (i = 0; i < p->n_expect; i++)
        if (p->eglobal && (text_covers(p->expect[i], text) || text_covers(text, p->expect[i]))) p->eglobal[i] = 1;
}

void mk_vp_prune_kept(mk_verify_plan *p)
{
    int k, i, w = 0;
    if (!p || !p->eglobal || p->n_kept == 0) return;
    for (k = 0; k < p->n_kept; k++) {
        int drop = 0;
        for (i = 0; i < p->n_expect && !drop; i++) {
            if (!p->eglobal[i]) continue;
            if (text_covers(p->expect[i], p->kept[k].text) || text_covers(p->kept[k].text, p->expect[i])) drop = 1;
        }
        if (drop) {
            free(p->kept[k].q); free(p->kept[k].where); free(p->kept[k].text); mk_under_free(p->kept[k].under);
        } else {
            if (w != k) p->kept[w] = p->kept[k];
            w++;
        }
    }
    p->n_kept = w;
}

static int key_matches_place(const char *key, const char *place_en)
{
    const char *slash, *colon;
    if (!key || !key[0]) return 1;
    slash = strrchr(place_en, '/');
    if (slash) return strcmp(slash + 1, key) == 0;
    colon = strrchr(place_en, ':');
    if (colon) return strcmp(colon + 1, key) == 0;
    return 1;                                                                       /* raw scan of the whole object (e.g. "document information") carries no key */
}

int mk_vp_kept_matches_place(const mk_vp_kept *k, int page, const char *place_en)
{
    const char *w;
    if (!k || !place_en || !place_en[0]) return 0;
    if (strstr(place_en, "earlier revision")) return 0;                             /* earlier revisions are never authorised by a kept entry */
    w = k->where ? k->where : "";
    if (strcmp(w, "plan") == 0) return k->page < 0 || k->page == page;              /* explicit --plan kept entry */
    if (k->page >= 0) {                                                             /* page kept entry: only the same page's content */
        if (page != k->page) return 0;
        return strstr(place_en, "contents of page") != NULL || strstr(place_en, "form XObject on page") != NULL ||
               (strstr(place_en, "page ") != NULL && strstr(place_en, "text") != NULL) || strcmp(place_en, "page") == 0;
    }
    if (strstr(place_en, "contents of page") || strstr(place_en, "form XObject") || strstr(place_en, "tiling pattern") ||
        strstr(place_en, "Type 3") || strstr(place_en, "soft mask") || strstr(place_en, "font") || strstr(place_en, "ToUnicode") ||
        strstr(place_en, "image")) return 0;                                        /* non-page kept entry never excuses page/drawing/font content */
    if (strncmp(w, "info:", 5) == 0) {
        if (!strstr(place_en, "document information") && strncmp(place_en, "info:", 5) != 0) return 0;
        return key_matches_place(w + 5, place_en);
    }
    if (strcmp(w, "info") == 0) return strstr(place_en, "document information") != NULL || strncmp(place_en, "info:", 5) == 0;
    if (strcmp(w, "metadata") == 0) return strstr(place_en, "document information") != NULL || strstr(place_en, "XMP metadata") != NULL || strncmp(place_en, "info:", 5) == 0 || strcmp(place_en, "xmp") == 0;
    if (strcmp(w, "xmp") == 0) return strstr(place_en, "XMP metadata") != NULL || strcmp(place_en, "xmp") == 0;
    if (strncmp(w, "outline", 7) == 0) return strstr(place_en, "bookmark") != NULL || strncmp(place_en, "outline", 7) == 0;
    if (strncmp(w, "pagelabel", 9) == 0) return strstr(place_en, "page label") != NULL || strncmp(place_en, "pagelabel", 9) == 0;
    if (strncmp(w, "annotation", 10) == 0) {
        if (!strstr(place_en, "annotation") && strncmp(place_en, "annotation", 10) != 0) return 0;
        if (strstr(w, ":author")) {
            if (strstr(place_en, "/Contents") || strstr(place_en, "/RC") || strstr(place_en, ":contents") || strstr(place_en, "/Subj") || strstr(place_en, ":subject") || strstr(place_en, ":richtext")) return 0;
        } else if (strstr(w, ":contents")) {
            if (strstr(place_en, "/T") || strstr(place_en, ":author") || strstr(place_en, "/Subj") || strstr(place_en, ":subject")) return 0;
        } else if (strstr(w, ":subject")) {                                                /* 1.0.1 */
            return strstr(place_en, "/Subj") != NULL || strstr(place_en, ":subject") != NULL;
        } else if (strstr(w, ":richtext")) {
            return strstr(place_en, "/RC") != NULL || strstr(place_en, ":richtext") != NULL;
        }
        return 1;
    }
    if (strncmp(w, "link", 4) == 0) return strstr(place_en, "annotation") != NULL || strncmp(place_en, "link", 4) == 0;
    if (strncmp(w, "form", 4) == 0) {                                               /* 1.1: a copy that was left on purpose speaks for its own key: the choice of a list does not excuse the value */
        static const struct { const char *kind, *key; } own[] = { { "form:", "V" }, { "form-default", "DV" }, { "form-richtext", "RV" }, { "form-tooltip", "TU" }, { "form-option", "Opt" }, { "form-name", "T" } };
        const char *at = strstr(place_en, "form field /");
        size_t i;
        for (i = 0; at && i < sizeof own / sizeof *own; i++) if (strncmp(w, own[i].kind, strlen(own[i].kind)) == 0) return strcmp(at + 12, own[i].key) == 0;
        return strstr(place_en, "form field") != NULL || strstr(place_en, "XFA") != NULL || strncmp(place_en, "form", 4) == 0;
    }
    if (strncmp(w, "attachment", 10) == 0) return strstr(place_en, "attachment") != NULL;
    return 0;
}

int mk_vp_add_kept(mk_verify_plan *p, int page, const mk_quad *q, int n, const char *where, const char *text)
{
    mk_vp_kept *k;
    if (grow((void **)&p->kept, &p->cap_kept, p->n_kept, sizeof *p->kept) != 0) return -1;
    k = &p->kept[p->n_kept];
    k->page = page; k->n = n; k->q = n > 0 ? dupq(q, n) : NULL; k->where = dup(where); k->text = dup(text); k->under = NULL;
    p->n_kept++;
    return 0;
}

int mk_vp_add_seg(mk_verify_plan *p, int page, const float box[4])
{
    mk_vp_seg *g;
    if (grow((void **)&p->seg, &p->cap_seg, p->n_seg, sizeof *p->seg) != 0) return -1;
    g = &p->seg[p->n_seg++];
    g->page = page; g->x0 = box[0]; g->y0 = box[1]; g->x1 = box[2]; g->y1 = box[3];
    return 0;
}

int mk_vp_add_shared(mk_verify_plan *p, const int *blanked, int nb, const int *other, int no)
{
    mk_vp_shared *s;
    if (no <= 0) return 0;
    if (grow((void **)&p->shared, &p->cap_shared, p->n_shared, sizeof *p->shared) != 0) return -1;
    s = &p->shared[p->n_shared];
    s->nb = nb; s->no = no;
    s->blanked = (int *)malloc((size_t)(nb > 0 ? nb : 1) * sizeof(int));
    s->other = (int *)malloc((size_t)no * sizeof(int));
    if (!s->blanked || !s->other) return -1;
    if (nb > 0) memcpy(s->blanked, blanked, (size_t)nb * sizeof(int));
    memcpy(s->other, other, (size_t)no * sizeof(int));
    p->n_shared++;
    return 0;
}

void mk_vp_count(mk_verify_plan *p, const char *kind, int n)
{
    int i;
    for (i = 0; i < p->n_count; i++) if (strcmp(p->count_key[i], kind) == 0) { p->count_val[i] += n; return; }
    if (p->n_count < 12) { snprintf(p->count_key[p->n_count], sizeof p->count_key[0], "%s", kind); p->count_val[p->n_count++] = n; }
}

int mk_vp_from_sanitize(mk_verify_plan *p, const struct mk_sanitize_opts *o)
{
    int i;
    if (!o) return 0;
    p->san_info = o->info; p->san_xmp = o->xmp; p->san_authors = o->annot_authors; p->san_comments = o->comments;
    p->san_attach = o->attachments; p->san_js = o->javascript; p->san_bookmarks = o->bookmarks; p->san_forms = o->forms;
    p->san_page_labels = o->page_labels;
    p->san_set = o->info || o->xmp || o->annot_authors || o->comments || o->attachments || o->javascript || o->bookmarks || o->forms || o->page_labels;
    if (o->cleanup) p->cleanup = 1;
    for (i = 0; i < o->n_targets; i++) {
        const mk_np_target *t = &o->targets[i];
        const char *s = t->normalized && t->normalized[0] ? t->normalized : t->text;
        if (s && s[0]) { if (mk_vp_add_expect(p, s, "nonpage") < 0) return -1; mk_vp_count(p, "nonpage", 1); }
    }
    return 0;
}

void mk_vp_second_from_scan(mk_verify_plan *p, const mk_jv *doc)
{
    const mk_jv *opt = doc ? mk_jv_get(doc, "options") : NULL, *ty = opt ? mk_jv_get(opt, "types") : NULL;
    size_t i;
    for (i = 0; p && ty && mk_jv_type(ty) == MK_JV_ARR && i < mk_jv_size(ty); i++) {
        const char *t = mk_jv_str(mk_jv_at(ty, i));
        if (t && !strcmp(t, mk_pii_type_name(MK_PII_RRN))) mk_verify_plan_add_second(p, 1u << MK_PII_RRN);
        else if (t && !strcmp(t, mk_pii_type_name(MK_PII_PHONE))) mk_verify_plan_add_second(p, 1u << MK_PII_PHONE);
    }
}

void mk_verify_plan_options(mk_verify_plan *p, int expect_pages, int cleanup)
{
    p->expect_pages = expect_pages;
    if (cleanup) p->cleanup = 1;
}

/* ================================================================ patterns (the tolerant search of a find, on a normalised stream) */

#define MAX_FIND 400      /* findings kept in the report; the rest are counted */

typedef struct { uint32_t *c; unsigned char *loose; int n, half; } vpat;

/* The patterns are filed by their first characters, up to four (1.1: by the first one: thirty thousand numbers hang on ten digits, and each digit of the file was held against three thousand of them). */
enum { PAT_HEADS = 16384, PAT_LEAD = 4 };
static int pat_key(const uint32_t *c, int n)
{
    uint32_t h = 2166136261u + (uint32_t)n;
    int i;
    for (i = 0; i < n; i++) h = (h ^ c[i]) * 16777619u;
    return (int)((h ^ h >> 16) & (PAT_HEADS - 1));
}

/* 1.1: the back half of a resident registration number (the digit of the century and the six that a mark removes) is what the marks of such a number leave to look for. It has to stand by itself or at
 * the end of the whole number. Only the six digits were looked for before, and in a list of some hundred people they were also the birth date in front of somebody else's black bar, or a figure:
 * the check then failed and nothing was saved. A string that the person typed is looked for as it is. */
static int is_half(const char *s)
{
    int k;
    for (k = 0; k < 7; k++) if (s[k] < '0' || s[k] > '9') return 0;
    return s[7] == '\0';
}

static int is_digit(uint32_t c) { return c >= '0' && c <= '9'; }

static void vpat_free(vpat *p) { free(p->c); free(p->loose); memset(p, 0, sizeof *p); }

/* The normalised, lower-cased code points without separators (space, dash, dot); loose[k] says that a separator stood before character k. */
static int vpat_make(vpat *p, const char *utf8)
{
    mk_norm m;
    int i, k = 0, sep = 0;
    memset(p, 0, sizeof *p);
    mk_norm_init(&m);
    if (mk_norm_utf8(&m, utf8) != 0 || m.oom) { mk_norm_free(&m); return -1; }
    p->c = (uint32_t *)malloc((size_t)(m.n + 1) * sizeof *p->c);
    p->loose = (unsigned char *)calloc((size_t)(m.n + 1), 1);
    if (!p->c || !p->loose) { mk_norm_free(&m); vpat_free(p); return -1; }
    for (i = 0; i < m.n; i++) {
        uint32_t c = m.lc[i];
        if (c == ' ' || c == '-' || c == '.') { sep = 1; continue; }
        p->c[k] = c; p->loose[k] = (unsigned char)(sep && k > 0); sep = 0; k++;
    }
    p->n = k;
    mk_norm_free(&m);
    return 0;
}

/* One match attempt at stream position i of s (lower-cased stream, tokens above U+10FFFF). Between two characters of the pattern the stream may have
 * spaces, line breaks and cell gaps; dashes and dots only between two digits or where the pattern itself had a separator. *dash is set when a dash or dot was skipped. */
static int vpat_at(const uint32_t *s, int n, int i, const vpat *p, int *end, int *dash)
{
    int j = i, k = 0;
    *dash = 0;
    if (p->n == 0 || i >= n || s[i] != p->c[0]) return 0;
    while (k < p->n) {
        if (j < n && s[j] == p->c[k]) { j++; k++; continue; }
        if (k == 0) return 0;
        {
            int jj = j, sk = 0;
            while (jj < n && sk < 6) {
                uint32_t c = s[jj];
                if (c == ' ' || c == MK_TOK_LB || c == MK_TOK_GAP) { jj++; sk++; continue; }
                if ((c == '-' || c == '.') && (p->loose[k] || (is_digit(p->c[k - 1]) && is_digit(p->c[k])))) { jj++; sk++; *dash = 1; continue; }
                break;
            }
            if (jj == j) return 0;
            j = jj;
        }
    }
    *end = j;
    return 1;
}

/* ================================================================ findings and the context */

enum { VS_PASS, VS_WARN, VS_FAIL, VS_CANNOT, VS_NOTRUN };

typedef struct { int check, sev, page, object, target, kept, extra; char where[128]; char en[280]; char ko[320]; } vfind;

/* The entries of the plan that lie on one page, for the questions that every character of a page asks: with thousands of marks a walk over all of them for each character was most of the time
 * of the check. Filled for the page asked about last. */
typedef struct { int page, n_area, n_kept, *area, *kept; } vpage;

struct vctx {
    const mk_verify_plan *pl;
    const mk_vopts *vo;
    mk_session *s;
    const unsigned char *img; size_t n;
    vfind *f; int nf, capf, dropped;
    int fails[NV], warns[NV];              /* 1.1: per check, all of them: what is not listed was not counted either */
    unsigned char *fail_page; int nfp;     /* 1.1: by page: 1 a failure is on it, 2 one that text recognition found */
    int ran[NV], cannot[NV];
    char note[NV][200];
    double ms[NV];
    vpat *pat; int npat;
    int head[PAT_HEADS], *next;            /* patterns by their first characters (pat_key) */
    int pages_checked, kept_n;
    void *cache;                           /* the role map of mk_verify_np.c */
    unsigned char *kept_counted;           /* per kept entry of the plan: counted in kept_n */
    int pics[64], n_pics;                  /* 1.1: the pages (0-based, the first 64) that are a scan or mostly a picture, and how many there are: a machine may misread them, so a pass asks for the person's own look */
    int unrel[64], n_unrel;                /* WP-4.G (RR-3): the pages (0-based) whose text layer cannot be trusted, in the order read: a pass is no proof for them */
    vpage *pg;                             /* the entries of the page being read; NULL: out of memory, the whole plan is walked */
    vloose_state *loose;                   /* V11 (1.0.1); NULL: not asked for */
    int standalone;                        /* WP-2.7 (C30): the verifier was asked about a file on its own (no save is waiting on it): the failure text must not say "nothing was saved" */
};

static const char *const k_names[NV] = { "area_empty", "targets_gone_pages", "targets_gone_other", "pixels_covered", "nothing_under_marks", "shared_images",
                                         "cleanup_held", "raw_scan", "file_sound", "ocr", "second_search" };

const char *vk_name(int chk) { return k_names[chk]; }

/* "901\xE2\x80\xA6": the start of a target, never the whole value (a report must not repeat what it proves is gone). */
static void hint_of(const char *s, char *out, size_t cap)
{
    const char *p = s, *q = s;
    size_t k = 0, cps = 0, want, i;
    while (*q) { mk_utf8_next(&q); cps++; }
    want = cps >= 9 ? 3 : cps >= 6 ? 2 : 1;
    for (i = 0; i < want && *p; i++) {
        const char *b = p;
        mk_utf8_next(&p);
        if (k + (size_t)(p - b) + 4 >= cap) break;
        memcpy(out + k, b, (size_t)(p - b)); k += (size_t)(p - b);
    }
    snprintf(out + k, cap - k, "\xE2\x80\xA6");
}

void vk_add(vctx *v, int chk, int sev, int page, int object, int target, int kept, const char *where, const char *en, const char *ko)
{
    vfind *f;
    if (sev == SEV_INFO && !kept) return;
    if (sev == SEV_FAIL) v->fails[chk]++; else if (sev == SEV_WARN) v->warns[chk]++;
    if (sev == SEV_FAIL && page >= 0) {
        if (page >= v->nfp) {
            int np = page + 64;
            unsigned char *p = (unsigned char *)realloc(v->fail_page, (size_t)np);
            if (p) { memset(p + v->nfp, 0, (size_t)(np - v->nfp)); v->fail_page = p; v->nfp = np; }
        }
        if (page < v->nfp) v->fail_page[page] |= (unsigned char)(chk == V10 ? 3 : 1);
    }
    if (v->nf >= MAX_FIND) {                                                    /* 1.1: a failure takes the place of a note; four hundred notes hid it */
        int i = v->nf;
        v->dropped++;
        if (sev != SEV_FAIL) return;
        while (i > 0 && v->f[i - 1].sev == SEV_FAIL) i--;
        if (i == 0) return;
        memmove(&v->f[i - 1], &v->f[i], (size_t)(v->nf - i) * sizeof *v->f);
        v->nf--;
    }
    if (v->nf == v->capf) {
        int nc = v->capf ? v->capf * 2 : 32;
        vfind *nf = (vfind *)realloc(v->f, (size_t)nc * sizeof *nf);
        if (!nf) { v->dropped++; return; }
        v->f = nf; v->capf = nc;
    }
    f = &v->f[v->nf++];
    memset(f, 0, sizeof *f);
    f->check = chk; f->sev = sev; f->page = page; f->object = object; f->target = target; f->kept = kept;
    snprintf(f->where, sizeof f->where, "%s", where ? where : "");
    snprintf(f->en, sizeof f->en, "%s", en ? en : "");
    snprintf(f->ko, sizeof f->ko, "%s", ko ? ko : "");
}

const mk_verify_plan *vk_plan(const vctx *v) { return v->pl; }
int vk_ntargets(const vctx *v) { return v->pl->n_expect; }
const char *vk_target(const vctx *v, int i) { return v->pl->expect[i]; }
vloose_state *vk_loose(const vctx *v) { return v->loose; }
int vk_is_digits_target(const vctx *v, int i) { const char *t = v->pl->expect[i]; int d = 0; for (; *t; t++) { if (*t >= '0' && *t <= '9') d++; else if (*t != '-' && *t != ' ') return 0; } return d >= 4; }

/* A target found at `where` (page text, non-page places and the raw scan): one finding with the hint, or a kept-by-choice note. where_ko is the same place in Korean.
 * WP-4.6 (R12): include a concrete remedy matching the finding site (area mark / rasterise for visual/page sites; full sanitise for non-page/metadata/catalogue sites). */
void vk_found(vctx *v, int chk, int page, int object, int target, int kept, const char *where, const char *where_ko, const char *extra_en)
{
    char hint[40], en[280], ko[320];
    int visual = page >= 0 || (where && (strstr(where, "page ") || strstr(where, "contents") || strstr(where, "form XObject") ||
                                         strstr(where, "pattern") || strstr(where, "Type 3") || strstr(where, "soft mask") ||
                                         strstr(where, "picture") || strstr(where, "image")));
    const char *rem_en = visual ? " -> mark area (Shift+X / --rect) or rasterise (--rasterise)"
                                : " -> run full sanitise (--sanitize full)";
    const char *rem_ko = visual ? "\xE2\x86\x92 [\xED\x91\x9C\xEC\x8B\x9C \xEC\xB6\x94\xEA\xB0\x80] (Shift+X / --rect \xEB\x98\x90\xEB\x8A\x94 --rasterise)"
                                : "\xE2\x86\x92 \xEB\xAC\xB8\xEC\x84\x9C \xEC\xA0\x95\xEB\xA6\xAC(\xEC\xA0\x84\xEC\xB2\xB4 / --sanitize full)";
    hint_of(v->pl->expect[target], hint, sizeof hint);
    if (kept) {
        snprintf(en, sizeof en, "'%s' remains in %s%s%s", hint, where, extra_en && extra_en[0] ? ": " : "", extra_en ? extra_en : "");
        snprintf(ko, sizeof ko, "%s에 '%s' 남음", where_ko && where_ko[0] ? where_ko : where, hint);
    } else {
        snprintf(en, sizeof en, "'%s' remains in %s%s%s%s", hint, where, extra_en && extra_en[0] ? ": " : "", extra_en ? extra_en : "", rem_en);
        snprintf(ko, sizeof ko, "%s에 '%s' 남음 %s", where_ko && where_ko[0] ? where_ko : where, hint, rem_ko);
    }
    if (kept > 0 && kept <= v->pl->n_kept && !v->kept_counted[kept - 1]) { v->kept_counted[kept - 1] = 1; v->kept_n++; }     /* each kept entry counts once, whoever found it */
    vk_add(v, chk, kept ? SEV_INFO : SEV_FAIL, page, object, target, kept ? 1 : 0, where, en, ko);
}

/* ================================================================ searching one normalised stream for every target */

/* A digit at position j, or a dash or dot at j with a digit beyond it (direction dir): the match is part of a longer number. */
static int digit_near(const uint32_t *s, int n, int j, int dir)
{
    if (j < 0 || j >= n) return 0;
    if (is_digit(s[j])) return 1;
    if ((s[j] == '-' || s[j] == '.') && j + dir >= 0 && j + dir < n) return is_digit(s[j + dir]);
    return 0;
}

/* The characters at i that the first ones of a pattern are held against, without what vpat_at steps over between two of them. */
static int lead_at(const uint32_t *s, int n, int i, uint32_t *c)
{
    int k = 0;
    for (; i < n && k < PAT_LEAD; i++) if (k == 0 || !(s[i] == ' ' || s[i] == '-' || s[i] == '.' || MK_IS_TOKEN(s[i]))) c[k++] = s[i];
    return k;
}

/* The matches of every pattern in the lower-cased stream s[0..n); at most max. Where several begin at one place the longest is taken, of two that are as long the later one of the list. over: a match that
 * begins inside another and ends behind it is one too, for the callers that remove what they find: nothing of either may stay. (1.1: with "이민정" and "이민" to remove, the shorter one was taken where it
 * came later in the list, and the last syllable stayed.) */
static int find_all(const vctx *v, const uint32_t *s, int n, vhit *out, int max, int over)
{
    int i, k, c = 0, past = 0;
    for (i = 0; i < n && c < max; i++) {
        uint32_t lead[PAT_LEAD];
        int l, nl, best = -1, be = 0;
        if (MK_IS_TOKEN(s[i]) || s[i] == ' ') continue;
        nl = lead_at(s, n, i, lead);
        for (l = 1; l <= nl; l++) {
            for (k = v->head[pat_key(lead, l)]; k >= 0; k = v->next[k]) {
                int e, dash;
                if (!vpat_at(s, n, i, &v->pat[k], &e, &dash)) continue;
                /* A number matched only by skipping a dash must stand alone: "234567" is not found in "010-1234-5678". */
                if (dash && (digit_near(s, n, i - 1, -1) || digit_near(s, n, e, 1))) continue;
                if (v->pat[k].half) {
                    int left = 0;
                    while (left < 6 && i - left > 0 && is_digit(s[i - left - 1])) left++;
                    if (dash || (left > 0 && left < 6) || (e < n && is_digit(s[e]))) continue;
                }
                if (e > be || (e == be && k > best)) { best = k; be = e; }
            }
        }
        if (best < 0 || be <= past) continue;
        out[c].target = best; out[c].b = i; out[c].e = be; c++;
        past = be;
        if (!over) i = be - 1;                               /* matches of the same pass do not overlap */
    }
    return c;
}

/* All of them, malloc'd: NULL with *cnt 0 when there is none, with *cnt -1 when out of memory. */
static vhit *find_every(const vctx *v, const uint32_t *s, int n, int *cnt, int over)
{
    vhit few[32], *h;
    int cap = 32, c = find_all(v, s, n, few, 32, over);
    *cnt = 0;
    if (c == 0) return NULL;
    for (;;) {
        if (!(h = (vhit *)malloc((size_t)cap * sizeof *h))) { *cnt = -1; return NULL; }
        if (c < cap) { memcpy(h, few, (size_t)c * sizeof *h); *cnt = c; return h; }
        free(h);
        cap *= 8;
        if (!(h = (vhit *)malloc((size_t)cap * sizeof *h))) { *cnt = -1; return NULL; }
        if ((*cnt = find_all(v, s, n, h, cap, over)) < cap) return h;
        free(h);
        c = cap;
    }
}

/* The targets that a plain string (UTF-8) contains (mk_verify_int.h). */
vhit *vk_find_in_utf8(const vctx *v, const char *utf8, int *n)
{
    mk_norm m;
    vhit *h;
    *n = 0;
    if (!utf8 || !utf8[0] || v->npat == 0) return NULL;
    mk_norm_init(&m);
    if (mk_norm_utf8(&m, utf8) != 0 || m.oom) { mk_norm_free(&m); *n = -1; return NULL; }
    h = find_every(v, m.lc, m.n, n, 0);
    mk_norm_free(&m);
    return h;
}

/* A target string "belongs" to a kept entry when the entry's text contains it (digits compared without separators). */
static void digits_of(const char *s, char *out, size_t cap)
{
    size_t k = 0;
    for (; *s && k + 1 < cap; s++) if (*s >= '0' && *s <= '9') out[k++] = *s;
    out[k] = '\0';
}

static int text_covers(const char *t, const char *kept_text)
{
    char a[96], b[96];
    if (!kept_text || !kept_text[0]) return 0;
    if (strstr(kept_text, t)) return 1;
    digits_of(t, a, sizeof a); digits_of(kept_text, b, sizeof b);
    return a[0] && strlen(a) >= 4 && strstr(b, a) != NULL;
}

int vk_kept_text_matches(const vctx *v, int target, const char *kept_text) { return text_covers(v->pl->expect[target], kept_text); }

static int typed_text(const mk_verify_plan *pl, char *const *expect, int k)              /* expect: mostly the plan's own list, and then the answer is at the same place */
{
    int i;
    if (!pl || !pl->eglobal) return 0;
    if (expect == pl->expect) return pl->eglobal[k] != 0;
    for (i = 0; i < pl->n_expect; i++) if (pl->eglobal[i] && !strcmp(pl->expect[i], expect[k])) return 1;
    return 0;
}

int vk_target_is_half(const vctx *v, int target) { return target >= 0 && target < v->npat && v->pat[target].half; }

int vk_target_is_global(const vctx *v, int target)
{
    return v && v->pl && v->pl->eglobal && target >= 0 && target < v->pl->n_expect && v->pl->eglobal[target] != 0;
}

/* ================================================================ geometry */

static int in_quad(const mk_quad *q, float x, float y, float shrink)
{
    /* polygon ul, ur, lr, ll; x, y inside and at least `shrink` points from every edge */
    const float px[4] = { q->ulx, q->urx, q->lrx, q->llx }, py[4] = { q->uly, q->ury, q->lry, q->lly };
    float area = 0;
    int i, sgn;
    for (i = 0; i < 4; i++) { int j = (i + 1) & 3; area += px[i] * py[j] - px[j] * py[i]; }
    sgn = area >= 0 ? 1 : -1;
    for (i = 0; i < 4; i++) {
        int j = (i + 1) & 3;
        float ex = px[j] - px[i], ey = py[j] - py[i], len = sqrtf(ex * ex + ey * ey), cr = ex * (y - py[i]) - ey * (x - px[i]);
        if (len < 1e-6f) continue;
        if (sgn * cr / len < shrink) return 0;
    }
    return 1;
}

static vpage *vpage_new(const mk_verify_plan *pl)
{
    vpage *g = (vpage *)calloc(1, sizeof *g);
    if (!g) return NULL;
    g->page = -2;                                                                         /* no page has this number */
    g->area = (int *)malloc((size_t)(pl->n_area + 1) * sizeof(int));
    g->kept = (int *)malloc((size_t)(pl->n_kept + 1) * sizeof(int));
    if (!g->area || !g->kept) { free(g->area); free(g->kept); free(g); return NULL; }
    return g;
}

static void vpage_free(vpage *g)
{
    if (!g) return;
    free(g->area); free(g->kept); free(g);
}

static const vpage *vpage_at(const vctx *v, int page)
{
    vpage *g = v->pg;
    int a;
    if (!g || g->page == page) return g;
    g->page = page; g->n_area = g->n_kept = 0;
    for (a = 0; a < v->pl->n_area; a++) if (v->pl->area[a].page == page) g->area[g->n_area++] = a;
    for (a = 0; a < v->pl->n_kept; a++) if (v->pl->kept[a].page == page) g->kept[g->n_kept++] = a;
    return g;
}

static int centre_in_areas(const vctx *v, int page, float x, float y)
{
    const mk_verify_plan *pl = v->pl;
    const vpage *g = vpage_at(v, page);
    int i, k, n = g ? g->n_area : pl->n_area;
    for (i = 0; i < n; i++) {
        const mk_vp_area *a = &pl->area[g ? g->area[i] : i];
        if (a->page != page) continue;
        for (k = 0; k < a->n; k++) if (in_quad(&a->q[k], x, y, 0.0f)) return 1;
    }
    return 0;
}

int mk_vp_in_quads(const mk_quad *q, int n, float x, float y)
{
    int k;
    for (k = 0; k < n; k++) if (in_quad(&q[k], x, y, 0.0f)) return 1;
    return 0;
}

/* 1.1: does q reach over all of `of`, from its first letter to its last? A quarter of the height of the letters may stick out at either end: two readers do not draw their boxes alike. */
int mk_vp_covers(const mk_quad *q, int n, const mk_quad *of, int nof)
{
    int i, k;
    for (i = 0; i < nof; i++) {
        const mk_quad *o = &of[i];
        float x0 = (o->ulx + o->llx) / 2, y0 = (o->uly + o->lly) / 2, dx = (o->urx + o->lrx) / 2 - x0, dy = (o->ury + o->lry) / 2 - y0;
        float len = sqrtf(dx * dx + dy * dy), hx = o->llx - o->ulx, hy = o->lly - o->uly, step = sqrtf(hx * hx + hy * hy) / 4, end;
        int m;
        if (step < 0.25f) step = 0.25f;
        if (step > len / 4) step = len / 4;
        end = len > 0 ? step / len : 0;
        m = len > 0 ? (int)ceilf(len / step) : 1;
        if (m > 1000) m = 1000;
        for (k = 0; k <= m; k++) {
            float a = end + (1 - 2 * end) * (float)k / (float)m;
            if (!mk_vp_in_quads(q, n, x0 + a * dx, y0 + a * dy)) return 0;
        }
    }
    return 1;
}

static int in_kept(const mk_vp_kept *e, int page, float x, float y) { return e->page == page && mk_vp_in_quads(e->q, e->n, x, y); }

static int centre_in_kept(const vctx *v, int page, float x, float y)                      /* the number of the kept entry (from 1), or 0 */
{
    const vpage *g = vpage_at(v, page);
    int i, n = g ? g->n_kept : v->pl->n_kept;
    for (i = 0; i < n; i++) { int a = g ? g->kept[i] : i; if (in_kept(&v->pl->kept[a], page, x, y)) return a + 1; }
    return 0;
}

int mk_vp_in_kept(const mk_verify_plan *p, int page, float x, float y)
{
    int a;
    for (a = 0; a < p->n_kept; a++) if (in_kept(&p->kept[a], page, x, y)) return 1;
    return 0;
}

static void char_centre(const mk_char *c, float *x, float *y)
{
    *x = (c->quad.ulx + c->quad.urx + c->quad.llx + c->quad.lrx) * 0.25f;
    *y = (c->quad.uly + c->quad.ury + c->quad.lly + c->quad.lry) * 0.25f;
}

static int is_space_cp(uint32_t cp) { return cp == ' ' || cp == 0xA0 || cp == '\t' || cp == '\n' || cp == '\r' || (cp >= 0x2000 && cp <= 0x200F) || cp == 0x3000 || cp == 0xFEFF; }

/* ================================================================ V1 and V2: one text index per page */

static int page_has_area(const mk_verify_plan *pl, int page)
{
    int a;
    for (a = 0; a < pl->n_area; a++) if (pl->area[a].page == page) return 1;
    return 0;
}

static void v1_page(vctx *v, int page, const mk_textpage *t, int alt)
{
    const mk_verify_plan *pl = v->pl;
    int i, nchars = 0, a, raster_page = 0;
    for (a = 0; a < pl->n_area; a++) if (pl->area[a].page == page && pl->area[a].raster && pl->area[a].n == 0) raster_page = 1;
    for (i = 0; i < t->n; i++) {
        const mk_char *c = &t->ch[i];
        float x, y;
        if (is_space_cp(c->cp) || (c->flags & MK_CH_SYNTHETIC)) continue;
        char_centre(c, &x, &y);
        if (raster_page || centre_in_areas(v, page, x, y)) nchars++;
    }
    if (nchars > 0) {
        char where[112], en[200], ko[260];
        snprintf(where, sizeof where, raster_page ? "page text of a page burnt into an image" : "page text inside a mark%s", alt ? " (ActualText ignored)" : "");
        snprintf(en, sizeof en, "%d character(s) remain inside the marked area of page %d", nchars, page + 1);
        snprintf(ko, sizeof ko, "%d쪽 가림 영역 안에 글자 %d자 남음 \xE2\x86\x92 [표시 추가]", page + 1, nchars);
        vk_add(v, V1, SEV_FAIL, page, 0, -1, 0, where, en, ko);
    }
}

/* V1 for marks on a picture (WP-2.5 rework): the ink slices of the characters that the marks name, as mk_ocr.c cut them from the pixels, lie wholly inside the marks of their page (0.3 pt of
 * give for the rounding of the boxes). A mark whose box stops short of a masked character's ink leaves a piece of it visible; the text checks cannot see that, the pixel check sees
 * a black box and a blank image. Fails with the page and the number of characters. */
static void v1_ink(vctx *v, int page)
{
    const mk_verify_plan *pl = v->pl;
    int i, a, k, bad = 0, total = 0;
    for (i = 0; i < pl->n_seg; i++) {
        const mk_vp_seg *g = &pl->seg[i];
        int ok = 0;
        if (g->page != page) continue;
        total++;
        for (a = 0; a < pl->n_area && !ok; a++) {
            if (pl->area[a].page != page || pl->area[a].raster) continue;
            for (k = 0; k < pl->area[a].n && !ok; k++) {
                const float *f = &pl->area[a].q[k].ulx;
                float x0 = f[0], x1 = f[0], y0 = f[1], y1 = f[1];
                int t;
                for (t = 2; t < 8; t += 2) { if (f[t] < x0) x0 = f[t]; if (f[t] > x1) x1 = f[t]; if (f[t + 1] < y0) y0 = f[t + 1]; if (f[t + 1] > y1) y1 = f[t + 1]; }
                ok = g->x0 >= x0 - 0.3f && g->x1 <= x1 + 0.3f && g->y0 >= y0 - 0.3f && g->y1 <= y1 + 0.3f;
            }
        }
        if (!ok) bad++;
    }
    if (bad > 0) {
        char en[220], ko[200];
        snprintf(en, sizeof en, "%d of %d characters read from the picture of page %d are not wholly inside the marks that name them: part of their ink would stay visible", bad, total, page + 1);
        snprintf(ko, sizeof ko, "%d쪽 그림 글자 %d자의 일부가 가림 상자 밖에 있어 보일 수 있습니다 \xE2\x86\x92 [표시 추가]", page + 1, bad);
        vk_add(v, V1, SEV_FAIL, page, 0, -1, 0, "mark short of the ink of a picture character", en, ko);
    }
}

/* The number of the kept entry (from 1) that the person left on purpose and this occurrence is; 0: none, it had to go. */
static int left_on_purpose(const vctx *v, int page, const mk_textpage *t, const vhit *h)
{
    int k, nin = 0, ncount = 0, entry = 0;
    if (vk_target_is_global(v, h->target)) return 0;
    for (k = h->b; k < h->e; k++) {
        int src = t->norm_src[k], len = t->norm_len ? t->norm_len[k] : 1, q;
        if (src < 0) continue;
        for (q = 0; q < (len > 0 ? len : 1) && src + q < t->n; q++) {
            float x, y;
            const mk_char *c = &t->ch[src + q];
            int ke;
            if (is_space_cp(c->cp)) continue;
            char_centre(c, &x, &y);
            ncount++;
            if ((ke = centre_in_kept(v, page, x, y)) != 0) { nin++; if (!entry) entry = ke; }
        }
    }
    return ncount > 0 && nin * 2 >= ncount ? entry : 0;
}

static void v2_page(vctx *v, int page, const mk_textpage *t, int alt)
{
    vhit *hits;
    int n, i;
    if (v->npat == 0) return;
    hits = find_every(v, t->norm_lc, t->n_norm, &n, 0);
    if (n < 0) vk_cannot(v, V2, "out of memory while searching a page");
    for (i = 0; i < n; i++) {
        int kept = left_on_purpose(v, page, t, &hits[i]);
        char where[112], ko[80];
        snprintf(where, sizeof where, "page %d text%s", page + 1, alt ? " (ActualText ignored)" : "");
        snprintf(ko, sizeof ko, "%d쪽 본문%s", page + 1, alt ? "(ActualText 무시)" : "");
        vk_found(v, V2, page, 0, hits[i].target, kept, where, ko, NULL);
    }
    free(hits);
}

/* V11 (1.0.1): what the second search leaves out on a page. The person saw a kept entry and left it; and the visible start of a masked number ("900101-1") followed by the digits of the next column is
 * not one number, which the mark between them shows. */
int vk_place_excused(const vctx *v, int page, const mk_textpage *t, int b, int e)
{
    int k, nin = 0, ncount = 0, have = 0;
    float px = 0, py = 0;
    for (k = b; k < e; k++) {
        int src = t->norm_src[k], i;
        float x, y;
        if (src < 0 || src >= t->n || is_space_cp(t->ch[src].cp)) continue;
        char_centre(&t->ch[src], &x, &y);
        ncount++;
        if (centre_in_kept(v, page, x, y)) nin++;
        for (i = 1; have && i < 12; i++) {
            float f = (float)i / 12.0f;
            if (centre_in_areas(v, page, px + (x - px) * f, py + (y - py) * f)) return 1;
        }
        px = x; py = y; have = 1;
    }
    return ncount > 0 && nin * 2 >= ncount;
}

/* V10 (WP-2.5): the targets in the OCR index of a marked image page. Same search as V2 over the recognised words; a hit inside a kept-by-choice entry is counted, not a failure. */
static void v10_page(vctx *v, int page, const mk_textpage *t)
{
    vhit *hits;
    int n, i;
    if (v->npat == 0) return;
    hits = find_every(v, t->norm_lc, t->n_norm, &n, 0);
    if (n < 0) vk_cannot(v, V10, "out of memory while searching a page");
    for (i = 0; i < n; i++) {
        int kept = left_on_purpose(v, page, t, &hits[i]);
        char where[112], ko[80];
        snprintf(where, sizeof where, "page %d, read from the picture by OCR", page + 1);
        snprintf(ko, sizeof ko, "%d쪽 그림(글자 인식)", page + 1);
        vk_found(v, V10, page, 0, hits[i].target, kept, where, ko, NULL);
    }
    free(hits);
}

#define V10_MAX_PAGES 300
static void v10_run(vctx *v, mk_session *s, int np)
{
    const mk_verify_plan *pl = v->pl;
    int *pages, n = 0, i, k, pg, skipped = 0, partial = 0;
    char note[160];
    if (pl->n_expect == 0) { vk_note(v, V10, "no target string to look for in the pictures"); return; }
    if (!(pages = (int *)malloc((size_t)(np > 0 ? np : 1) * sizeof *pages))) { vk_cannot(v, V10, "out of memory"); return; }
    vk_ran(v, V10);
    for (pg = 0; pg < np; pg++) {                                                  /* every marked page with a picture on it, or with letters drawn as shapes (1.0.1's measure of a scan; it took half a page before 1.1) */
        mk_textpage *t = NULL;
        if (!page_has_area(pl, pg)) continue;
        if (mk_text_page(s, pg, MK_TEXT_NO_ALT, &t) != MK_OK) continue;           /* V1 and V2 already said so */
        if (t->image_cover >= 0.05f || t->drawn) { if (n < V10_MAX_PAGES) pages[n++] = pg; else skipped++; }
        mk_text_free(t);
    }
    if (n > 0 && mk_ocr_read_pages(s, pages, n, NULL, NULL, NULL) != 0) { free(pages); vk_cannot(v, V10, mk_stopped() ? "stopped" : "out of memory while reading the pages"); return; }
    for (i = 0; i < n; i++) {
        mk_ocr_stats st;
        pg = pages[i];
        if (!mk_ocr_page_stats(s, pg, &st)) {
            char en[220], ko[120];
            snprintf(en, sizeof en, "page %d could not be read again for checking", pg + 1);
            snprintf(ko, sizeof ko, "%d쪽을 글자 인식으로 확인하지 못했습니다.", pg + 1);
            vk_add(v, V10, SEV_FAIL, pg, 0, -1, 0, "OCR", en, ko);
            continue;
        }
        partial += st.partial != 0;
        for (k = 0; k < MK_OCR_READS; k++) {
            mk_textpage *t;
            if (mk_ocr_words(s, pg, k, NULL, NULL) == 0) continue;
            if (!(t = mk_ocr_cached_text(s, pg, k, NULL, NULL))) { free(pages); vk_cannot(v, V10, "out of memory while reading a page by OCR"); return; }
            v10_page(v, pg, t);
            mk_text_free(t);
        }
    }
    free(pages);
    snprintf(note, sizeof note, "%d image page(s) read by OCR%s", n, skipped ? "; the others were not (limit 300 pages)" : "");
    vk_note(v, V10, note);
    if (skipped + partial > 0) {
        char en[160], ko[160];
        snprintf(en, sizeof en, "%d more marked image page(s) were not read again by OCR, or not to the end", skipped + partial);
        snprintf(ko, sizeof ko, "이미지 쪽 %d개는 글자 인식으로 끝까지 확인하지 못했습니다.", skipped + partial);
        vk_add(v, V10, SEV_WARN, -1, 0, -1, 0, "OCR", en, ko);
    }
}

/* ================================================================ V4 and V5: render and replay */

/* ================================================================ the run */

static void ms_of(vctx *v, int chk, double t0) { v->ms[chk] += mk_os_now_ms() - t0; }

void *vk_cache_get(vctx *v) { return v->cache; }
void vk_cache_set(vctx *v, void *p) { v->cache = p; }
void vk_ran(vctx *v, int chk) { v->ran[chk] = 1; }
void vk_cannot(vctx *v, int chk, const char *why) { v->cannot[chk] = 1; snprintf(v->note[chk], sizeof v->note[chk], "%s", why); }
void vk_note(vctx *v, int chk, const char *s) { snprintf(v->note[chk], sizeof v->note[chk], "%s", s); }
mk_session *vk_session(vctx *v) { return v->s; }
const unsigned char *vk_image(const vctx *v, size_t *n) { *n = v->n; return v->img; }
const mk_vopts *vk_opts(const vctx *v) { return v->vo; }

static int status_of(const vctx *v, int chk)
{
    if (v->cannot[chk]) return VS_CANNOT;
    if (!v->ran[chk]) return VS_NOTRUN;
    return v->fails[chk] ? VS_FAIL : v->warns[chk] ? VS_WARN : VS_PASS;
}

static const char *status_name(int s)
{
    static const char *const n[] = { "pass", "warn", "fail", "cannot_verify", "not_run" };
    return n[s];
}

static void write_finding(mk_json_out *j, const vfind *f)
{
    char hint[8];
    (void)hint;
    mk_json_begin_object(j);
    mk_json_kstr(j, "check", f->check == V1 ? "V1" : f->check == V2 ? "V2" : f->check == V3 ? "V3" : f->check == V4 ? "V4" : f->check == V5 ? "V5" :
                              f->check == V6 ? "V6" : f->check == V7 ? "V7" : f->check == V8 ? "V8" : f->check == V9 ? "V9" : f->check == V10 ? "V10" : "V11");
    mk_json_kstr(j, "severity", f->sev == SEV_FAIL ? "fail" : f->sev == SEV_WARN ? "warning" : "info");
    if (f->page >= 0) mk_json_kint(j, "page", f->page + 1);
    mk_json_kstr(j, "where", f->where);
    if (f->object > 0) mk_json_kint(j, "object", f->object);
    if (f->target >= 0) mk_json_kint(j, "target", f->target);
    if (f->kept) mk_json_kbool(j, "kept_by_choice", 1);
    mk_json_kstr(j, "message", f->en);
    mk_json_kstr(j, "message_ko", f->ko);
    mk_json_end_object(j);
}

static void write_report(vctx *v, mk_json_out *j, int passed, double total_ms)
{
    static const char *const ids[NV] = { "V1", "V2", "V3", "V4", "V5", "V6", "V7", "V8", "V9", "V10", "V11" };
    int possible = v->loose ? v->loose->found : 0;
    int i, fails = 0, warns = 0, c;
    char ko[720];
    for (i = 0; i < NV; i++) { fails += v->fails[i]; warns += v->warns[i]; }
    mk_json_begin_object(j);
    mk_json_kstr(j, "result", passed ? "pass" : "fail");
    mk_json_kbool(j, "passed", passed);
    mk_json_kint(j, "remaining", fails);
    mk_json_kint(j, "warnings", warns);
    mk_json_kint(j, "kept_by_choice", v->kept_n);
    mk_json_kint(j, "possible", possible);                                              /* V11 (1.0.1): what looks like a number and was not listed by the search */
    mk_json_key(j, "unreliable_pages");                                                 /* WP-4.G (RR-3): 1-based */
    mk_json_begin_array(j);
    for (c = 0; c < v->n_unrel; c++) mk_json_int(j, v->unrel[c] + 1);
    mk_json_end_array(j);
    mk_json_kint(j, "n_picture_pages", v->n_pics);
    mk_json_key(j, "picture_pages");                                                    /* 1.1: 1-based, the first 64 */
    mk_json_begin_array(j);
    for (c = 0; c < v->n_pics && c < 64; c++) mk_json_int(j, v->pics[c] + 1);
    mk_json_end_array(j);
    if (passed && v->n_unrel > 0) {                                                       /* WP-4.G (RR-3): verified, but not by the text of these pages */
        char en[440], pl[80];
        int n, k, w = 0;
        for (k = 0; k < v->n_unrel && k < 4; k++) w += snprintf(pl + w, sizeof pl - (size_t)w, "%s%d", k ? ", " : "", v->unrel[k] + 1);
        if (v->n_unrel > 4) snprintf(pl + w, sizeof pl - (size_t)w, ", ...");
        w = snprintf(en, sizeof en, "Verified, but the text of page%s %s cannot be trusted: check %s by eye.", v->n_unrel > 1 ? "s" : "", pl, v->n_unrel > 1 ? "them" : "it");
        n = snprintf(ko, sizeof ko, "검증은 끝났지만 %s쪽의 글자 정보를 믿을 수 없습니다. 눈으로 직접 확인하세요.", pl);
        if (possible > 0) {
            snprintf(en + w, sizeof en - (size_t)w, " %d possible number%s that the search did not list also remain%s.", possible, possible > 1 ? "s" : "", possible > 1 ? "" : "s");
            n += snprintf(ko + n, sizeof ko - (size_t)n, " 검색이 찾지 못한 번호로 보이는 것도 %d개 있습니다.", possible);
        }
        if (v->n_pics > 0) {
            snprintf(en + strlen(en), sizeof en - strlen(en), " Look through the %d scanned or picture page%s too.", v->n_pics, v->n_pics > 1 ? "s" : "");
            n += snprintf(ko + n, sizeof ko - (size_t)n, " 스캔했거나 사진인 쪽(%d쪽)도 직접 보세요.", v->n_pics);
        }
        if (v->kept_n > 0) n += snprintf(ko + n, sizeof ko - (size_t)n, " (의도적으로 남긴 항목 %d개)", v->kept_n);
        mk_json_kstr(j, "summary", en);
    } else if (passed && possible > 0) {                                                  /* V11 (1.0.1): what was chosen is gone, but the search may have missed something */
        char en[320];
        int n = snprintf(ko, sizeof ko, "선택한 항목은 모두 지워졌습니다. 다만 검색이 찾지 못한 번호로 보이는 것이 %d개 있습니다. 눈으로 직접 확인하세요.", possible);
        snprintf(en, sizeof en, "Verified: everything chosen is gone, but %d possible number%s that the search did not list remain%s: check %s by eye.", possible, possible > 1 ? "s" : "", possible > 1 ? "" : "s", possible > 1 ? "them" : "it");
        if (v->n_pics > 0) {
            snprintf(en + strlen(en), sizeof en - strlen(en), " Look through the %d scanned or picture page%s too.", v->n_pics, v->n_pics > 1 ? "s" : "");
            n += snprintf(ko + n, sizeof ko - (size_t)n, " 스캔했거나 사진인 쪽(%d쪽)도 직접 보세요.", v->n_pics);
        }
        if (v->kept_n > 0) n += snprintf(ko + n, sizeof ko - (size_t)n, " (의도적으로 남긴 항목 %d개)", v->kept_n);
        mk_json_kstr(j, "summary", en);
    } else if (passed && v->n_pics > 0) {                                                 /* 1.1: what was marked is gone; what is in a picture and was not read right, nobody can say but the person */
        char en[320], pl[80];
        int k, w = 0, n;
        for (k = 0; k < v->n_pics && k < 4; k++) w += snprintf(pl + w, sizeof pl - (size_t)w, "%s%d", k ? ", " : "", v->pics[k] + 1);
        if (v->n_pics > 4) snprintf(pl + w, sizeof pl - (size_t)w, ", ...");
        n = snprintf(ko, sizeof ko, "가린 곳은 모두 지워졌습니다. 다만 스캔했거나 사진인 쪽(%d쪽: %s)은 프로그램이 글자를 놓칠 수 있습니다. 남은 개인정보가 없는지 눈으로 직접 확인하세요.", v->n_pics, pl);
        if (v->kept_n > 0) n += snprintf(ko + n, sizeof ko - (size_t)n, " (의도적으로 남긴 항목 %d개)", v->kept_n);
        snprintf(en, sizeof en, "Everything marked is gone. But %d page%s (%s) a scan or a picture, where a program can miss text: check by eye that no personal data is left.", v->n_pics, v->n_pics > 1 ? "s are" : " is", pl);
        mk_json_kstr(j, "summary", en);
    } else if (passed) {
        int n = snprintf(ko, sizeof ko, "검증 완료: 남은 항목 0개. 본문·주석·양식·책갈피·문서 정보를 확인했습니다.");
        if (v->kept_n > 0) n += snprintf(ko + n, sizeof ko - (size_t)n, " (의도적으로 남긴 항목 %d개)", v->kept_n);
        mk_json_kstr(j, "summary", v->kept_n > 0 ? "Verified: 0 remaining items (some kept by choice)." : "Verified: 0 remaining items.");
    } else {
        if (v->standalone) {                                                             /* the file as it is: nothing was being saved */
            snprintf(ko, sizeof ko, "검증 실패: 지워야 할 내용이 %d곳 남아 있습니다. 파일은 바뀌지 않았습니다. 남은 곳을 확인해 다시 가리세요.", fails > 0 ? fails : 1);
            mk_json_kstr(j, "summary", "Verification failed: content that had to go is still in the file. The file was not changed. Check the places listed and redact again.");
        } else {
            snprintf(ko, sizeof ko, "검증 실패: 지워야 할 내용이 %d곳 남아 있어 저장하지 않았습니다. 원본은 그대로입니다.", fails > 0 ? fails : 1);
            mk_json_kstr(j, "summary", "Verification failed: content that had to go remains, so nothing was saved. The original is unchanged.");
        }
    }
    mk_json_kstr(j, "summary_ko", ko);
    mk_json_key(j, "counts");
    mk_json_begin_object(j);
    mk_json_kint(j, "areas", v->pl->n_area);
    mk_json_kint(j, "targets", v->pl->n_expect);
    mk_json_kint(j, "kept_entries", v->pl->n_kept);
    mk_json_kint(j, "pages_checked", v->pages_checked);
    for (c = 0; c < v->pl->n_count; c++) mk_json_kint(j, v->pl->count_key[c], v->pl->count_val[c]);
    mk_json_end_object(j);
    mk_json_key(j, "checks");
    mk_json_begin_array(j);
    for (c = 0; c < NV; c++) {
        int st = status_of(v, c);
        mk_json_begin_object(j);
        mk_json_kstr(j, "id", ids[c]);
        mk_json_kstr(j, "name", k_names[c]);
        mk_json_kstr(j, "status", status_name(st));
        mk_json_kint(j, "failures", v->fails[c]);
        mk_json_kint(j, "warnings", v->warns[c]);
        if (v->note[c][0]) mk_json_kstr(j, "note", v->note[c]);
        mk_json_knum(j, "ms", floor(v->ms[c] * 100.0 + 0.5) / 100.0);
        mk_json_end_object(j);
    }
    mk_json_end_array(j);
    mk_json_key(j, "findings");
    mk_json_begin_array(j);
    for (i = 0; i < v->nf; i++) write_finding(j, &v->f[i]);
    mk_json_end_array(j);
    if (v->dropped > 0) mk_json_kint(j, "findings_not_listed", v->dropped);
    for (c = 1; c <= 2; c++) {                                                          /* 1.1: every page with a failure, listed or not (1-based), for "mark all remaining" */
        mk_json_key(j, c == 1 ? "fail_pages" : "fail_pages_ocr");
        mk_json_begin_array(j);
        for (i = 0; i < v->nfp; i++) if (v->fail_page[i] & c) mk_json_int(j, i + 1);
        mk_json_end_array(j);
    }
    mk_json_knum(j, "ms", floor(total_ms * 100.0 + 0.5) / 100.0);
    mk_json_kstr(j, "tool", mk_version());
    mk_json_end_object(j);
}

static void free_ctx(vctx *v)
{
    int i;
    for (i = 0; i < v->npat; i++) vpat_free(&v->pat[i]);
    free(v->pat); free(v->f); free(v->fail_page); free(v->next); free(v->kept_counted); vpage_free(v->pg);
    vk_roles_free(v->cache);
    vk_loose_free(v->loose);
}

/* The patterns of n strings, searchable by their first characters (find_all). 0, or -1 when out of memory. */
static int pats_init(vctx *v, char *const *expect, const mk_verify_plan *pl, int n)              /* pl, which may be NULL, says which strings the person typed */
{
    int i;
    v->pat = (vpat *)calloc((size_t)(n > 0 ? n : 1), sizeof *v->pat);
    v->next = (int *)malloc((size_t)(n > 0 ? n : 1) * sizeof(int));
    if (!v->pat || !v->next) return -1;
    v->npat = n;
    for (i = 0; i < PAT_HEADS; i++) v->head[i] = -1;
    for (i = 0; i < n; i++) {
        if (vpat_make(&v->pat[i], expect[i]) != 0) return -1;
        v->pat[i].half = is_half(expect[i]) && !typed_text(pl, expect, i);
        v->next[i] = -1;
        if (v->pat[i].n > 0) {
            int l = 1, h;
            while (l < v->pat[i].n && l < PAT_LEAD && !MK_IS_TOKEN(v->pat[i].c[l])) l++;       /* (lead_at steps over a line break that belongs to the pattern) */
            h = pat_key(v->pat[i].c, l);
            v->next[i] = v->head[h]; v->head[h] = i;
        }
    }
    return 0;
}

/* Every check. 1.0.3: an engine error that no check caught comes out of here (mk_verify_image): the file is then reported as not checked, and is not saved. */
static void run_checks(vctx *v, mk_session *s, const mk_verify_plan *plan, int np, mk_progress *p)
{
    double t0;
    int pg;
    if (s) {
        /* V1 and V2: one text index per page that is marked or (when there are targets) every page */
        int want1 = plan->n_area > 0, want2 = plan->n_expect > 0, second = v->loose != NULL;
        if (want1) vk_ran(v, V1);
        if (want2) vk_ran(v, V2);
        if (second) vk_ran(v, V11);
        if (p) { p->progress = 0; p->progress_max = np + 4; }
        t0 = mk_os_now_ms();
        for (pg = 0; pg < np && (want1 || want2 || second); pg++) {
            mk_textpage *t = NULL;
            int marked = page_has_area(plan, pg);
            if (!marked && !want2 && !second) continue;
            if (p && p->abort) break;
            if (mk_text_page(s, pg, 0, &t) != MK_OK) {
                char en[160];
                snprintf(en, sizeof en, "the text of page %d could not be read", pg + 1);
                vk_add(v, marked ? V1 : V2, SEV_FAIL, pg, 0, -1, 0, "page text", en, "글자를 읽을 수 없어 확인하지 못했습니다.");
                continue;
            }
            v->pages_checked++;
            if (t->scanned || (t->picture && !(pg < plan->n_no_text && plan->no_text[pg]))) { if (v->n_pics < 64) v->pics[v->n_pics] = pg; v->n_pics++; }
            if (t->unreliable) {                                                          /* WP-4.G (RR-3): the text layer may differ from what is drawn: "0 remaining" is then no proof for this page */
                char en[200], ko[220];
                snprintf(en, sizeof en, "the text of page %d cannot be trusted (it may not read as it is drawn): this page was not verified by its text, check it by eye", pg + 1);
                snprintf(ko, sizeof ko, "%d쪽의 글자 정보를 믿을 수 없어 이 쪽은 글자로 확인하지 못했습니다. 눈으로 직접 확인하세요.", pg + 1);
                vk_add(v, marked ? V1 : V2, SEV_WARN, pg, 0, -1, 0, "text layer", en, ko);
                if (v->n_unrel < 64) v->unrel[v->n_unrel++] = pg;
            }
            if (marked) { v1_page(v, pg, t, 0); if (t->alt) v1_page(v, pg, t->alt, 1); v1_ink(v, pg); }
            if (want2) { v2_page(v, pg, t, 0); if (t->alt) v2_page(v, pg, t->alt, 1); }
            if (second) { vk_loose_page(v, v->loose, pg, t, 0); if (t->alt) vk_loose_page(v, v->loose, pg, t->alt, 1); }
            mk_text_free(t);
            if (p) p->progress = pg + 1;
        }
        if (want2) vk_undrawn(v);
        if (mk_fonts_require(s) != MK_OK) {
            if (want1) vk_cannot(v, V1, "the system fonts could not be loaded, so text cannot be read reliably");
            if (want2) vk_cannot(v, V2, "the system fonts could not be loaded, so text cannot be read reliably");
        }
        ms_of(v, want1 ? V1 : V2, t0);

        /* V3 and V4/V5/V6 */
        t0 = mk_os_now_ms();
        vk_nonpage(v);
        ms_of(v, V3, t0);
        if (plan->n_area > 0) {
            vk_ran(v, V4); vk_ran(v, V5);
            t0 = mk_os_now_ms();
            for (pg = 0; pg < np; pg++) {
                if (!page_has_area(plan, pg)) continue;
                if (p && p->abort) break;
                vk_replay_page(v, pg);
                if (p) p->progress = np + 1;
            }
            ms_of(v, V4, t0);
            if (plan->n_shared > 0) { vk_ran(v, V6); t0 = mk_os_now_ms(); vk_shared(v); ms_of(v, V6, t0); }
        }
    }

    /* V7 and V8: the bytes of the file, whether or not it opened */
    t0 = mk_os_now_ms();
    vk_ran(v, V7);
    vk_revisions(v);
    if (s && plan->cleanup) vk_cleanup(v);
    ms_of(v, V7, t0);
    t0 = mk_os_now_ms();
    if (plan->n_expect > 0) {
        vk_ran(v, V8);
        if (s) mk_verify_raw_entry(v);        /* vk_raw, or in meokdev.dll the entry of mk_test_v8.c (WP-3.2, C119) */
        else vk_cannot(v, V8, "the file could not be opened: encrypted or damaged streams cannot be searched");      /* bytes that cannot be read prove nothing */
    }
    ms_of(v, V8, t0);
    if (plan->ocr && s) { t0 = mk_os_now_ms(); v10_run(v, s, np); ms_of(v, V10, t0); }
    else vk_note(v, V10, "not asked for: image text recognition was not used on this document");
}

mk_status mk_verify_image(const unsigned char *img, size_t n, const char *password, const mk_verify_plan *plan, const mk_vopts *vo,
                          mk_json_out *report, mk_progress *p, int *passed)
{
    vctx v;
    mk_session *s = NULL;
    mk_status st;
    int np = 0, i, any_fail = 0;
    double t0, tt0 = mk_os_now_ms();
    mk_vopts none;
    if (!img || !plan || !passed) return MK_E_ARG;
    memset(&v, 0, sizeof v);
    memset(&none, 0, sizeof none);
    v.pl = plan; v.vo = vo ? vo : &none; v.img = img; v.n = n;
    v.standalone = vo == NULL;                                                   /* mk_save passes its options; the command `verify` and mk_verify_file do not */
    *passed = 0;

    /* patterns */
    v.kept_counted = (unsigned char *)calloc((size_t)(plan->n_kept > 0 ? plan->n_kept : 1), 1);
    if (!v.kept_counted || pats_init(&v, plan->expect, plan, plan->n_expect) != 0) { free_ctx(&v); return MK_E_INTERNAL; }
    v.pg = vpage_new(plan);

    /* V9 first: the file must open in a fresh session; without it nothing else can run */
    t0 = mk_os_now_ms();
    vk_ran(&v, V9);
    st = mk_open_memory(img, n, password ? password : "", NULL, &s);
    if (st != MK_OK) {
        char en[300];
        snprintf(en, sizeof en, "the saved file cannot be opened for checking (%s)", mk_last_error(NULL));
        vk_add(&v, V9, SEV_FAIL, -1, 0, -1, 0, "file", en, "저장한 파일을 다시 열 수 없습니다.");
        for (i = 0; i < NV; i++) if (i != V9 && i != V7 && i != V8 && i != V10 && i != V11) vk_cannot(&v, i, "the file could not be opened");
    } else {
        v.s = s;
        np = mk_page_count(s);
        if (mk_was_repaired(s)) vk_add(&v, V9, SEV_FAIL, -1, 0, -1, 0, "file", "the saved file needed repair", "저장한 파일이 손상되어 복구가 필요했습니다.");
        if (plan->expect_pages > 0 && np != plan->expect_pages) {
            char en[120];
            snprintf(en, sizeof en, "the file has %d pages, %d were expected", np, plan->expect_pages);
            vk_add(&v, V9, SEV_FAIL, -1, 0, -1, 0, "page count", en, "쪽 수가 달라졌습니다.");
        }
    }
    ms_of(&v, V9, t0);

    if (s && plan->second && !(v.loose = vk_loose_new())) { mk_close(s); free_ctx(&v); return MK_E_INTERNAL; }
    if (s) {
        fz_try(s->ctx) run_checks(&v, s, plan, np, p);
        fz_catch(s->ctx) {
            char en[300];
            snprintf(en, sizeof en, "a check stopped with an error, so the file was not checked completely (%s)", fz_caught_message(s->ctx));
            vk_add(&v, V9, SEV_FAIL, -1, 0, -1, 0, "file", en, "검증을 끝까지 하지 못했습니다.");
        }
    } else run_checks(&v, NULL, plan, np, p);
    if (v.loose) {
        char note[200];
        snprintf(note, sizeof note, "%d possible number(s) that the search did not list; read: the text of %d page(s) and every string outside them; %d page(s) are pictures, which this check cannot read",
                 v.loose->found, v.loose->pages, v.loose->blind);
        vk_note(&v, V11, note);
    } else vk_note(&v, V11, "not asked for: no resident registration or telephone numbers were searched for");

    for (i = 0; i < NV; i++) { int sc = status_of(&v, i); if (sc == VS_FAIL || sc == VS_CANNOT) any_fail = 1; }
    if (plan->n_area == 0 && plan->n_expect == 0 && !plan->san_set && !plan->cleanup) {
        vk_add(&v, V9, SEV_FAIL, -1, 0, -1, 0, "plan", "the plan names nothing to verify (no marked area, no target string, no sanitise item)", "검증할 항목이 없습니다.");
        any_fail = 1;
    }
    *passed = !any_fail;
    if (report) write_report(&v, report, *passed, mk_os_now_ms() - tt0);
    if (p) p->progress = p->progress_max;
    if (s) mk_close(s);
    free_ctx(&v);
    return MK_OK;
}

/* ================================================================ public: what of a plan is still there (1.1) */

typedef struct { mk_quad *q; int n, cap; } vplaces;                          /* what one page has given so far */

static int remaining_in(vctx *v, int page, const mk_textpage *t, vplaces *had, int again, mk_remaining_fn fn, void *user)
{
    vhit *hits;
    int n, i, rc = 0;
    hits = find_every(v, t->norm_lc, t->n_norm, &n, 1);
    if (n < 0) return -1;
    for (i = 0; i < n && !rc; i++) {
        mk_quad *q = NULL;
        int nq;
        if (left_on_purpose(v, page, t, &hits[i])) continue;
        if ((nq = mk_text_quads(t, hits[i].b, hits[i].e, &q)) < 0) { rc = -1; break; }
        if (nq > 0 && !(again && mk_vp_covers(had->q, had->n, q, nq))) {     /* another reading of the same page finds the same places; one that it reads longer is marked whole */
            if (had->n + nq > had->cap) {
                int nc = had->cap ? had->cap * 2 : 64;
                mk_quad *nv;
                while (nc < had->n + nq) nc *= 2;
                if (!(nv = (mk_quad *)realloc(had->q, (size_t)nc * sizeof *nv))) { free(q); rc = -1; break; }
                had->q = nv; had->cap = nc;
            }
            memcpy(had->q + had->n, q, (size_t)nq * sizeof *q); had->n += nq;
            rc = fn(user, page, q, nq);
        }
        free(q);
    }
    free(hits);
    return rc;
}

mk_status mk_verify_plan_remaining(mk_session *s, const mk_verify_plan *p, const int *pages0, int n, mk_remaining_fn fn, void *user)
{
    vctx v;
    mk_vopts none;
    int i, k, rc = 0;
    if (!s || !p || !fn || (n > 0 && !pages0)) return MK_E_ARG;
    if (p->n_expect == 0) return MK_OK;
    memset(&v, 0, sizeof v);
    memset(&none, 0, sizeof none);
    v.pl = p; v.vo = &none;
    if (pats_init(&v, p->expect, p, p->n_expect) != 0) { free_ctx(&v); return MK_E_INTERNAL; }
    v.pg = vpage_new(p);
    for (i = 0; i < n && !rc; i++) {
        mk_textpage *t = NULL;
        vplaces had = { NULL, 0, 0 };
        if (mk_text_page(s, pages0[i], 0, &t) != MK_OK) continue;            /* nothing can be named on it; the caller has to take the page whole */
        rc = remaining_in(&v, pages0[i], t, &had, 0, fn, user);
        if (!rc && t->alt) rc = remaining_in(&v, pages0[i], t->alt, &had, 1, fn, user);
        for (k = 0; k < MK_OCR_READS && !rc; k++) {                          /* what was read from its pictures, when it was read */
            int bad = 0;
            mk_textpage *oc = mk_ocr_cached_text(s, pages0[i], k, t, &bad);
            if (oc) rc = remaining_in(&v, pages0[i], oc, &had, 1, fn, user);
            else if (bad) rc = -1;
            mk_text_free(oc);
        }
        mk_text_free(t);
        free(had.q);
    }
    free_ctx(&v);
    return rc < 0 ? MK_E_INTERNAL : MK_OK;
}

/* ================================================================ public: mk_verify_file (design 4.5) */

mk_status mk_verify_file(const char *path_utf8, const char *password_or_null, const struct mk_verify_plan *plan, mk_json_out *report, mk_progress *p)
{
    unsigned char *img = NULL;
    size_t n = 0;
    mk_oserr oe;
    int passed = 0;
    mk_status st;
    if (!path_utf8 || !plan) return MK_E_ARG;
    if (mk_os_read_all(path_utf8, MK_MAX_FILE + (64u << 20), &img, &n, &oe) != 0) return MK_E_IO;
    st = mk_verify_image(img, n, password_or_null, plan, NULL, report, p, &passed);
    free(img);
    if (st != MK_OK) return st;
    return passed ? MK_OK : MK_E_VERIFY_FAILED;
}


/* ================================================================ the tolerant find for callers that have no plan (the sweep, mk_sweep.c; WP-2.2) */

struct mk_pfind { vctx v; char **expect; int n; };

mk_pfind *mk_pfind_new(const char *const *strings, int n, const mk_verify_plan *pl)
{
    mk_pfind *f = (mk_pfind *)calloc(1, sizeof *f);
    int i, k = 0;
    if (!f) return NULL;
    f->expect = (char **)calloc((size_t)(n > 0 ? n : 1), sizeof *f->expect);
    if (!f->expect) { free(f); return NULL; }
    for (i = 0; i < n; i++) if (strings[i] && strings[i][0] && (f->expect[k] = dup(strings[i])) != NULL) k++;
    f->n = k;
    if (pats_init(&f->v, f->expect, pl, k) != 0) { mk_pfind_free(f); return NULL; }
    return f;
}

void mk_pfind_free(mk_pfind *f)
{
    int i;
    if (!f) return;
    for (i = 0; i < f->v.npat; i++) vpat_free(&f->v.pat[i]);
    free(f->v.pat); free(f->v.next);
    for (i = 0; i < f->n; i++) free(f->expect[i]);
    free(f->expect);
    free(f);
}

int mk_pfind_excuses(const mk_pfind *f, int target, const char *kept_text) { return target >= 0 && target < f->n && text_covers(f->expect[target], kept_text); }

int mk_pfind_spans(const mk_pfind *f, const char *utf8, int *begin, int *end, int *target, int max)
{
    mk_norm m;
    vhit *hits;
    int *off = NULL, ncp = 0, n, i, out = 0;
    const char *p = utf8;
    if (!utf8 || !utf8[0] || f->n == 0 || max <= 0) return 0;
    mk_norm_init(&m);
    if (mk_norm_utf8(&m, utf8) != 0 || m.oom) { mk_norm_free(&m); return 0; }
    if (!(hits = (vhit *)malloc((size_t)max * sizeof *hits))) { mk_norm_free(&m); return 0; }
    n = find_all(&f->v, m.lc, m.n, hits, max, 1);
    if (n > 0) {                                                   /* byte offset of every code point of the string, to turn the normalised range into a byte range */
        off = (int *)malloc((size_t)(strlen(utf8) + 2) * sizeof *off);
        if (!off) { free(hits); mk_norm_free(&m); return 0; }
        while (*p) { off[ncp++] = (int)(p - utf8); mk_utf8_next(&p); }
        off[ncp] = (int)(p - utf8);
    }
    for (i = 0; i < n; i++) {
        int first = m.src[hits[i].b], last = m.src[hits[i].e - 1], ll = m.len ? m.len[hits[i].e - 1] : 1, stop;
        if (first < 0 || last < 0 || first >= ncp) continue;
        stop = last + (ll > 0 ? ll : 1);
        if (stop > ncp) stop = ncp;
        if (stop <= first) continue;
        begin[out] = off[first]; end[out] = off[stop]; target[out] = hits[i].target; out++;
    }
    free(off); free(hits);
    mk_norm_free(&m);
    return out;
}
