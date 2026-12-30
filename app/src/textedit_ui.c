/* textedit_ui.c: the screen for replacing the original text of a run (design 5.7.1; WP-1.17). The core does the work (mk_run_at, mk_run_measure,
 * mk_run_replace, WP-1.11); this file is the person's side of it.
 *
 * How it goes. E (or the toolbar button, the menu, the palette) turns the mode on: the pointer is an I-beam and the run under it gets a thin outline,
 * blue when it can be edited, grey when it is refused (scanned or vertical text). A click asks the doc thread for the run and for the font it will be
 * written in (TJ_OPEN: mk_run_at, then mk_run_measure of the unchanged text, which is where the refusals of 5.7.1 come from); the answer opens a borderless
 * EDIT control exactly over the run (a child of a small container window that paints the sampled page colour over the old text), in the resolved family at
 * the zoomed size, with the word under the click selected. Under it a one-line indicator (green, amber, red) is refreshed from mk_run_measure after every
 * change (TJ_MEASURE, one in flight, the latest text wins). Enter or a click elsewhere commits (TJ_REPLACE: mk_run_replace, ONE journal operation), Esc cancels.
 * The answer re-draws the page, says what happened in the status bar, and lists the annotations again (annot_sync), which is how the dirty flag, the
 * undo state and the title are refreshed by the code that already owns them (annot_ui.c): undo, redo and save are the annotation UI's, on the same journal.
 *
 * Threads (design 4.2). No document function is called here. Every job is a function of the doc thread (dt_job); it owns its argument and answers with ONE
 * TRes, posted to a message-only window of this file. Stale answers (another document, another click, another box) are dropped by serial numbers.
 *
 * The Korean IME (design 5.7.1, 8.6). The EDIT control composes inline; nothing is drawn here. While a syllable is open Enter and Esc arrive as VK_PROCESSKEY
 * and are left to the IME; a real VK_RETURN or VK_ESCAPE acts only when no composition is open (the flag from WM_IME_START/ENDCOMPOSITION AND
 * ImmGetCompositionStringW == 0) and not within 60 ms of the end of one (the key that finished the syllable is not a command). A click elsewhere or the
 * loss of the keyboard first tells the IME to finish the syllable (ImmNotifyIME, CPS_COMPLETE) and commits from a message posted after that, so the
 * IME's own messages come first and no syllable is lost. The canvas has no input context, so the letter shortcuts work in either input mode. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>

#include "annot_ui.h"
#include "dialogs.h"
#include "textedit_ui.h"
#include "red_ui.h"

#include <commctrl.h>
#include <imm.h>

enum { TJ_HOVER = 1, TJ_OPEN, TJ_MEASURE, TJ_REPLACE };

typedef struct { unsigned doc; int op, seq, page, flags; float x, y; mk_run run; char *text; } TJob;
typedef struct {
    unsigned doc;
    int      op, seq, ok, page;
    char     code[40], msg[320];
    mk_run   run;                          /* the text is ours (malloc), freed with run_free */
    float    new_w, room;
    int      tier;
    char     used[96];
    int      changed, overflow;            /* a replacement */
    float    hscale;
    char     orig[96];
    double   ms;
} TRes;

/* ------------------------------------------------------------------ strings (Korean first; this package keeps its own table, appended to nothing shared) */

enum { TS_MODE_ON, TS_MODE_OFF, TS_IND_OK, TS_IND_SUB, TS_IND_SQZ, TS_IND_OVF, TS_DONE, TS_SAME, TS_ASK, TS_GLYPH, TS_FAIL,
       TS_X_FONT, TS_X_FONT1, TS_X_SUB, TS_X_SQZ, TS_X_OVF, TS_STALE, TS_BAD, TS_IND_SUB1, TS_X_SUB1, TS__N };
static const wchar_t *const k_ko[TS__N] = {
    L"글자 고치기: 고칠 글자를 클릭하세요. Esc로 마칩니다.", L"글자 고치기를 마쳤습니다.",
    L"폭 %.0f → %.0f pt · 여유 %.0f pt · 글꼴: %ls(문서와 같은 글꼴)", L"글꼴 대체: %ls → %ls", L"폭 %.0f → %.0f pt · 여유가 없어 글자를 줄여 넣습니다",
    L"넘침 %.0f pt: 오른쪽 글자와 겹칩니다", L"글자 고침: '%ls' → '%ls'", L"바뀐 것이 없습니다.",
    L"새 글자가 %.0fpt 넘칩니다. 오른쪽 글자와 겹칠 수 있습니다.\n\n그대로 넣으려면 [예], 취소하려면 [아니요]를 누르세요.",
    L"이 글자를 표시할 글꼴이 없습니다: %ls", L"고치지 못했습니다: %ls", L" · 글꼴 %ls(Windows의 같은 글꼴)", L" · 글꼴 %ls(문서의 글꼴)", L" · 글꼴 대체: %ls → %ls", L" · 폭을 %d%%로 줄임",
    L" · 넘침: 오른쪽 글자와 겹칩니다", L"쪽이 바뀌어 다시 클릭해야 합니다.", L"새 글자에 줄 바꿈이나 제어 문자가 있습니다.",
    L"글꼴 대체: 이 줄의 %ls 사용", L" · 글꼴 대체: 이 줄의 %ls 사용"};
static const wchar_t *const k_en[TS__N] = {
    L"Edit text: click the text to change. Esc to finish.", L"Finished editing text.",
    L"Width %.0f → %.0f pt · room %.0f pt · font: %ls (same as the document)", L"Font substituted: %ls → %ls", L"Width %.0f → %.0f pt · no room left: the text is squeezed",
    L"Overflow %.0f pt: it overlaps the text on the right", L"Text changed: '%ls' → '%ls'", L"Nothing was changed.",
    L"The new text overflows by %.0f pt. It may overlap the text on the right.\n\nPress Yes to put it in as it is, No to cancel.",
    L"No font can show this character: %ls", L"The text was not changed: %ls", L" · font %ls (same family from Windows)", L" · font %ls (the document's own)", L" · font substituted: %ls → %ls", L" · squeezed to %d%%",
    L" · overflow: it overlaps the text on the right", L"The page changed. Click the text again.", L"The new text has a line break or a control character.",
    L"Font substituted: %ls, from this line", L" · font substituted: %ls, from this line"};
static const wchar_t *tx(int id) { return ui_is_ko() ? k_ko[id] : k_en[id]; }

/* ------------------------------------------------------------------ state */

static struct {
    HWND     frame, sink, box, edit, ind;
    int      mode, serial, gen;
    int      ptr_ok, ptr_page;  float ptr_x, ptr_y;                              /* the pointer, in page points */
    unsigned slow_doc;  int slow_page;                                           /* 1.0.3: a page whose text takes too long */
    int      hv_ok, hv_page, hv_refused, hv_busy;  float hv_b[4], hv_sx, hv_sy;  double hv_t;
    int      open_seq, open_busy;  float ck_x;                                   /* the click being opened */
    int      composing, comp_len, rbusy, asking, back, mbusy, mdirty, ind_state, ind_above;
    double   last_end;
    mk_run   run, sent_run;
    float    room, base_w;
    int      tier;
    char     used[96], cur_used[96];
    wchar_t *orig, *sent_text;
    HFONT    font;  float font_sc;  int tm_h;  wchar_t face[LF_FACESIZE];
    COLORREF bg, fg;  HBRUSH bgb;
    RECT     placed, ind_placed;
    wchar_t  ind_text[240];
    int      test_ovf, ovf_asked, edits, refusals, n_hover, n_measure, n_open;
    char     last_error[360];
    double   job_ms[5];
} te;

#define S(x) MulDiv((x), frame_dpi(), 96)

static char *dupz(const char *s) { size_t n = s ? strlen(s) : 0; char *p = (char *)malloc(n + 1); if (p) { if (n) memcpy(p, s, n); p[n] = 0; } return p; }
static void run_dup(mk_run *d, const mk_run *s) { *d = *s; d->text = dupz(s->text); }
static void run_free(mk_run *r) { free(r->text); memset(r, 0, sizeof *r); }
static const char *strip_tag(const char *s) { int i; for (i = 0; i < 6; i++) if (!(s[i] >= 'A' && s[i] <= 'Z')) return s; return s[6] == '+' ? s + 7 : s; }
static void notice(const wchar_t *t) { frame_notice(t); }
static int inside(const float b[4], float x, float y) { return x >= b[0] && x <= b[2] && y >= b[1] && y <= b[3]; }

static void to_w(const char *u, wchar_t *w, size_t n)
{
    wchar_t *t = app_utf8_to_w(u ? u : "");
    _snwprintf(w, n, L"%ls", t ? t : L"");
    free(t);
}

/* ------------------------------------------------------------------ the doc thread's side */

static void copy_err(mk_session *s, TRes *r)
{
    const char *e = mk_last_error(s), *colon = e ? strchr(e, ':') : NULL;
    snprintf(r->code, sizeof r->code, "%.*s", colon ? (int)(colon - e) : 0, e ? e : "");
    snprintf(r->msg, sizeof r->msg, "%s", colon ? colon + 2 : (e ? e : ""));
    if (!r->code[0]) snprintf(r->code, sizeof r->code, "EDIT_FAILED");
}

static const mk_jv *jget(const mk_jv *o, const char *k) { return o ? mk_jv_get(o, k) : NULL; }
static double jnum(const mk_jv *v, double d) { return v ? mk_jv_num(v) : d; }

static void job_free(TJob *j) { run_free(&j->run); free(j->text); free(j); }

static int job_run(mk_session *s, void *arg)
{
    TJob *j = (TJob *)arg;
    TRes *r = (TRes *)calloc(1, sizeof *r);
    int changed = 0;
    double t0 = app_ms();
    if (!r) { job_free(j); return 0; }
    r->doc = j->doc; r->op = j->op; r->seq = j->seq; r->page = j->page;
    if (!s || j->doc != dt_job_doc()) { snprintf(r->code, sizeof r->code, "NO_DOCUMENT"); snprintf(r->msg, sizeof r->msg, "the document is not open"); if (dt_was_cut()) dt_no_doc(r->code, sizeof r->code, r->msg, sizeof r->msg); goto post; }
    if (j->op != TJ_REPLACE && !dt_job_reads()) { dt_no_doc(r->code, sizeof r->code, r->msg, sizeof r->msg); goto post; }      /* 1.0.3: the text of a page can take for ever */
    switch (j->op) {
    case TJ_HOVER: case TJ_OPEN: {
        mk_run cr;
        memset(&cr, 0, sizeof cr);
        if (mk_run_at(s, j->page, j->x, j->y, &cr) != MK_OK) { copy_err(s, r); break; }
        run_dup(&r->run, &cr);
        mk_run_free(&cr);
        r->ok = 1;
        if (j->op == TJ_OPEN && mk_run_measure(s, &r->run, r->run.text, &r->new_w, &r->room, &r->tier, r->used, sizeof r->used) != MK_OK) { r->ok = 0; copy_err(s, r); }
        break;
    }
    case TJ_MEASURE:
        if (mk_run_measure(s, &j->run, j->text, &r->new_w, &r->room, &r->tier, r->used, sizeof r->used) == MK_OK) r->ok = 1; else copy_err(s, r);
        break;
    case TJ_REPLACE: {
        mk_json_out o;
        mk_run_opts ro;
        ro.flags = j->flags; ro.font_family = NULL;
        mk_json_init(&o);
        if (mk_run_replace_ex(s, &j->run, j->text, &ro, &o) != MK_OK) copy_err(s, r);
        else {
            char e[80];
            mk_jv *root = mk_json_parse(mk_json_cstr(&o), strlen(mk_json_cstr(&o)), e, sizeof e);
            const mk_jv *f = jget(root, "font"), *wd = jget(root, "width"), *v;
            r->ok = 1;
            if (root) {
                r->changed = jget(root, "changed") ? mk_jv_bool(jget(root, "changed")) : 0;
                r->tier = (int)jnum(jget(f, "tier"), 0);
                if ((v = jget(f, "used")) && mk_jv_str(v)) snprintf(r->used, sizeof r->used, "%s", mk_jv_str(v));
                if ((v = jget(f, "original")) && mk_jv_str(v)) snprintf(r->orig, sizeof r->orig, "%s", mk_jv_str(v));
                r->hscale = (float)jnum(jget(wd, "hscale"), 1.0);
                r->overflow = jget(wd, "overflow") ? mk_jv_bool(jget(wd, "overflow")) : 0;
                mk_jv_free(root);
            }
            changed = r->changed;
        }
        mk_json_free(&o);
        break;
    }
    default: break;
    }
post:
    r->ms = app_ms() - t0;
    job_free(j);
    if (!dt_post_to(te.sink, WM_MK_TE, r)) { run_free(&r->run); free(r); }
    return changed;
}

static TJob *new_job(int op, int seq, int page)
{
    TJob *j = (TJob *)calloc(1, sizeof *j);
    if (j) { j->op = op; j->seq = seq; j->page = page; }
    return j;
}

static void submit(TJob *j) { if (!j) return; j->doc = frame_doc(); if (j->op == TJ_HOVER) dt_job_quiet(job_run, j); else dt_job(job_run, j); }

/* ------------------------------------------------------------------ the indicator, the notices */

static void ind_set(int state, const wchar_t *text)
{
    te.ind_state = state;
    _snwprintf(te.ind_text, 240, L"%ls", text);
    if (te.ind) InvalidateRect(te.ind, NULL, FALSE);
}

static void ind_from(float nw, float room, int tier, const char *used)
{
    float w0 = te.run.box.x1 - te.run.box.x0, cap = w0 + room;
    wchar_t u[96], o[96], m[240];
    to_w(used, u, 96);
    to_w(strip_tag(te.run.font), o, 96);
    if (nw > cap + 0.05f) { _snwprintf(m, 240, tx(TS_IND_OVF), nw - cap); ind_set(3, m); }
    else if (tier == 3) {                                                     /* 1.0.2: the other font of the line may have stepped in */
        if (!wcscmp(o, u)) _snwprintf(m, 240, tx(TS_IND_SUB1), u); else _snwprintf(m, 240, tx(TS_IND_SUB), o, u);
        ind_set(2, m);
    }
    else if (nw > w0 + 0.05f && nw >= cap - 0.05f) { _snwprintf(m, 240, tx(TS_IND_SQZ), w0, nw); ind_set(2, m); }
    else { _snwprintf(m, 240, tx(TS_IND_OK), w0, nw, cap - nw > 0 ? cap - nw : 0.0f, u); ind_set(1, m); }
}

/* what changed, for the status bar: the common start and end are cut, widened to whole words (letters and digits) */
static void frag(const wchar_t *a, const wchar_t *b, wchar_t *fa, wchar_t *fb, size_t cap)
{
    size_t na = wcslen(a), nb = wcslen(b), p = 0, s = 0;
    while (p < na && p < nb && a[p] == b[p]) p++;
    while (s < na - p && s < nb - p && a[na - 1 - s] == b[nb - 1 - s]) s++;
    while (p > 0 && (iswalnum(a[p - 1]) || a[p - 1] == L'_')) p--;
    while (s > 0 && (iswalnum(a[na - s]) || a[na - s] == L'_')) s--;
    if (na - s - p > 24) _snwprintf(fa, cap, L"%.23ls\u2026", a + p); else _snwprintf(fa, cap, L"%.*ls", (int)(na - s - p), a + p);
    if (nb - s - p > 24) _snwprintf(fb, cap, L"%.23ls\u2026", b + p); else _snwprintf(fb, cap, L"%.*ls", (int)(nb - s - p), b + p);
}

static void notice_done(const TRes *r)
{
    wchar_t fa[64], fb[64], m[420], x[160], u[96], o[96], *ow = app_utf8_to_w(te.sent_run.text);
    frag(ow ? ow : L"", te.sent_text ? te.sent_text : L"", fa, fb, 64);
    free(ow);
    to_w(r->used, u, 96);
    to_w(strip_tag(r->orig), o, 96);
    if (r->tier == 3 && !wcscmp(o, u)) _snwprintf(x, 160, tx(TS_X_SUB1), u);
    else if (r->tier == 3) _snwprintf(x, 160, tx(TS_X_SUB), o, u);
    else _snwprintf(x, 160, tx(r->tier == 1 ? TS_X_FONT1 : TS_X_FONT), u);
    _snwprintf(m, 420, tx(TS_DONE), fa, fb);
    wcsncat(m, x, 419 - wcslen(m));
    if (r->hscale > 0 && r->hscale < 0.999f) { _snwprintf(x, 160, tx(TS_X_SQZ), (int)(r->hscale * 100.0f + 0.5f)); wcsncat(m, x, 419 - wcslen(m)); }
    if (r->overflow) wcsncat(m, tx(TS_X_OVF), 419 - wcslen(m));
    notice(m);
}

/* the Korean (or English) text of a refusal, from the core's code (5.7.1); the missing character is added to the glyph message */
static void refusal_text(const char *code, const char *msg, wchar_t *out, size_t n)
{
    const char *ko = ui_is_ko() ? mk_error_text_ko(code) : NULL;
    if (!strcmp(code, "EDIT_GLYPH_MISSING")) {
        const char *q = strchr(msg, '\'');
        char ch[8] = "";
        wchar_t w[8];
        if (q) { const char *e = strchr(q + 1, '\''); if (e && e - q - 1 < 7) { memcpy(ch, q + 1, (size_t)(e - q - 1)); ch[e - q - 1] = 0; } }
        to_w(ch, w, 8);
        { const char *u = strstr(msg, "(U+"); wchar_t cp[40] = L""; if (u) { char b[24]; const char *e = strchr(u, ')'); snprintf(b, sizeof b, "%.*s", e ? (int)(e - u + 1) : 0, u); to_w(b, cp, 40); }
          wchar_t both[60]; _snwprintf(both, 60, L"%ls %ls", w[0] ? w : L"\u25CB", cp); _snwprintf(out, n, tx(TS_GLYPH), both); }
    } else if (ko) to_w(ko, out, n);
    else if (!strcmp(code, "EDIT_STALE")) _snwprintf(out, n, L"%ls", tx(TS_STALE));
    else if (!strcmp(code, "EDIT_BAD_TEXT")) _snwprintf(out, n, L"%ls", tx(TS_BAD));
    else { wchar_t w[300]; to_w(msg, w, 300); _snwprintf(out, n, tx(TS_FAIL), w); }
}

/* ------------------------------------------------------------------ fonts and colours of the box */

static int has_style_word(wchar_t *f)
{
    static const wchar_t *const w[] = {L" Regular", L" Bold", L" Italic", L" Light", L" Medium", L" Semibold", L" Semilight", L" Thin", L" Black", L" Oblique"};
    size_t i, n = wcslen(f);
    for (i = 0; i < sizeof w / sizeof w[0]; i++) { size_t k = wcslen(w[i]); if (n > k && !_wcsicmp(f + n - k, w[i])) { f[n - k] = 0; return 1; } }
    return 0;
}

/* CreateFontW from the family the core resolved ("Malgun Gothic Regular" is a full name: the family is tried next); the face GDI really gave is checked */
static HFONT make_font(const char *used, int px, int bold, wchar_t *face_out)
{
    wchar_t cand[LF_FACESIZE], got[LF_FACESIZE], def[LF_FACESIZE] = L"";
    HDC dc = GetDC(NULL);
    HFONT f = NULL;
    int step;
    to_w(used, cand, LF_FACESIZE);
    { LOGFONTW lf;                                                 /* what GDI gives for a face it does not have: a face that differs from it was found (and may be named in Korean) */
      HGDIOBJ old;
      HFONT nf;
      memset(&lf, 0, sizeof lf);
      lf.lfHeight = -px; lf.lfCharSet = DEFAULT_CHARSET;
      _snwprintf(lf.lfFaceName, LF_FACESIZE, L"Meok-no-such-face");
      nf = CreateFontIndirectW(&lf);
      old = SelectObject(dc, nf);
      GetTextFaceW(dc, LF_FACESIZE, def);
      SelectObject(dc, old);
      DeleteObject(nf); }
    for (step = 0; step < 8 && cand[0]; step++) {
        LOGFONTW lf;
        HGDIOBJ old;
        memset(&lf, 0, sizeof lf);
        lf.lfHeight = -px; lf.lfWeight = bold ? FW_BOLD : FW_NORMAL; lf.lfCharSet = DEFAULT_CHARSET; lf.lfQuality = CLEARTYPE_QUALITY;
        _snwprintf(lf.lfFaceName, LF_FACESIZE, L"%ls", cand);
        f = CreateFontIndirectW(&lf);
        old = SelectObject(dc, f);
        got[0] = 0;
        GetTextFaceW(dc, LF_FACESIZE, got);
        SelectObject(dc, old);
        if (!_wcsicmp(got, cand) || _wcsicmp(got, def)) { _snwprintf(face_out, LF_FACESIZE, L"%ls", got); ReleaseDC(NULL, dc); return f; }
        DeleteObject(f);
        f = NULL;
        if (!has_style_word(cand)) break;
    }
    { LOGFONTW lf;                                            /* the family is not on this PC (the core's fallback has its own font file): 맑은 고딕 */
      memset(&lf, 0, sizeof lf);
      lf.lfHeight = -px; lf.lfWeight = bold ? FW_BOLD : FW_NORMAL; lf.lfCharSet = DEFAULT_CHARSET; lf.lfQuality = CLEARTYPE_QUALITY;
      _snwprintf(lf.lfFaceName, LF_FACESIZE, L"Malgun Gothic");
      f = CreateFontIndirectW(&lf); }
    _snwprintf(face_out, LF_FACESIZE, L"Malgun Gothic");
    ReleaseDC(NULL, dc);
    return f;
}

/* the colour of the page next to the run: the commonest pixel just above and below its box in the cached bitmap of the page, else white */
static int px_at(int page, float sc, int X, int Y, unsigned char *rgb)
{
    int i;
    for (i = 0; i < cache_count(); i++) {
        const cache_entry *e = cache_at(i);
        int x0 = e->key.whole ? 0 : e->key.px0, y0 = e->key.whole ? 0 : e->key.py0;
        if (e->key.page != page || e->key.thumb || e->dirty || !e->px || fabsf(e->key.scale - sc) > 0.0005f) continue;
        if (X < x0 || Y < y0 || X >= x0 + e->w || Y >= y0 + e->h) continue;
        { const unsigned char *p = e->px + ((size_t)(Y - y0) * (size_t)e->w + (size_t)(X - x0)) * 4; rgb[0] = p[2]; rgb[1] = p[1]; rgb[2] = p[0]; }
        return 1;
    }
    return 0;
}

static COLORREF sample_bg(int page, const float b[4], float sc)
{
    int bin[64][4] = {{0}}, x, X0 = (int)floorf(b[0] * sc), X1 = (int)ceilf(b[2] * sc), Y0 = (int)floorf(b[1] * sc) - 2, Y1 = (int)ceilf(b[3] * sc) + 2, step, best = -1, i;
    unsigned char c[3];
    step = (X1 - X0) / 24 > 2 ? (X1 - X0) / 24 : 2;
    for (x = X0; x <= X1; x += step) {
        int k;
        for (k = 0; k < 2; k++)
            if (px_at(page, sc, x, k ? Y1 : Y0, c)) { int q = (c[0] >> 6) * 16 + (c[1] >> 6) * 4 + (c[2] >> 6); bin[q][0]++; bin[q][1] += c[0]; bin[q][2] += c[1]; bin[q][3] += c[2]; }
    }
    for (i = 0; i < 64; i++) if (bin[i][0] && (best < 0 || bin[i][0] > bin[best][0])) best = i;
    return best < 0 ? RGB(255, 255, 255) : RGB(bin[best][1] / bin[best][0], bin[best][2] / bin[best][0], bin[best][3] / bin[best][0]);
}

/* ------------------------------------------------------------------ the box: a container (page colour over the old text) with the EDIT in it, and the indicator */

static int composing_now(void)
{
    LONG n = 0;
    if (te.composing || te.comp_len) return 1;
    if (te.edit) { HIMC im = ImmGetContext(te.edit); if (im) { n = ImmGetCompositionStringW(im, GCS_COMPSTR, NULL, 0); ImmReleaseContext(te.edit, im); } }
    return n > 0;
}
static int recently_ended(void) { return te.last_end > 0 && app_ms() - te.last_end < 60.0; }

static wchar_t *edit_text(void)
{
    int len;
    wchar_t *w;
    if (!te.edit) return NULL;
    len = GetWindowTextLengthW(te.edit);
    w = (wchar_t *)calloc((size_t)len + 2, sizeof *w);
    if (w) GetWindowTextW(te.edit, w, len + 1);
    return w;
}

static void send_measure(void);
static void box_end(int commit);
static void request_end(int commit);

static LRESULT CALLBACK edit_sub(HWND h, UINT m, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref)
{
    (void)ref;
    if ((m == WM_CHAR || m == WM_PASTE || m == EM_REPLACESEL || m == WM_IME_STARTCOMPOSITION) && te.box && !IsWindowVisible(te.box))          /* 1.1: scrolled away: what is typed is seen */
        canvas_reveal(te.run.page, te.run.box.x0, te.run.box.y0, te.run.box.x1, te.run.box.y1);
    switch (m) {
    case WM_IME_STARTCOMPOSITION: te.composing = 1; te.comp_len = 0; break;
    case WM_IME_COMPOSITION: {
        HIMC im = ImmGetContext(h);
        te.comp_len = 0;
        if ((lp & GCS_COMPSTR) && im) { LONG b = ImmGetCompositionStringW(im, GCS_COMPSTR, NULL, 0); te.comp_len = b > 0 ? (int)(b / (LONG)sizeof(wchar_t)) : 0; }
        if (im) ImmReleaseContext(h, im);
        break;
    }
    case WM_IME_ENDCOMPOSITION: { LRESULT r = DefSubclassProc(h, m, wp, lp); te.composing = 0; te.comp_len = 0; te.last_end = app_ms(); return r; }
    case WM_CHAR: if (wp == '\r' || wp == '\n' || wp == 27 || wp == '\t') return 0; break;      /* Enter, Esc and Tab are keys here, not characters */
    case WM_KEYDOWN:
        if (wp == VK_PROCESSKEY) break;                                                         /* the IME has it */
        if (cmd_key_typing((unsigned)wp, app_mods())) return 0;
        if (wp == VK_RETURN || wp == VK_ESCAPE || wp == VK_TAB) {
            if (composing_now() || recently_ended()) return 0;                                  /* an open syllable, or the key that finished one */
            PostMessageW(te.sink, WM_MK_TE_END, wp == VK_ESCAPE ? 0 : 1, te.serial);            /* never inside this handler: the box is destroyed by the answer */
            return 0;
        }
        break;
    case WM_KILLFOCUS: if (!st_active() && te.edit == h) PostMessageW(te.sink, WM_MK_TE_END, 1, te.serial); break;
    case WM_NCDESTROY: RemoveWindowSubclass(h, edit_sub, id); break;
    default: break;
    }
    return DefSubclassProc(h, m, wp, lp);
}

static LRESULT CALLBACK box_proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_CTLCOLOREDIT: if (!te.bgb) break; SetBkColor((HDC)wp, te.bg); SetTextColor((HDC)wp, te.fg); return (LRESULT)te.bgb;
    case WM_ERASEBKGND: case WM_PRINTCLIENT: { RECT rc; GetClientRect(h, &rc); if (te.bgb) FillRect((HDC)wp, &rc, te.bgb); return m == WM_ERASEBKGND ? 1 : 0; }
    case WM_COMMAND: if (HIWORD(wp) == EN_CHANGE && (HWND)lp == te.edit) send_measure(); return 0;
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_PRINT: {                                                                       /* a shot of the frame: its children are printed with no PRF_CHILDREN of their own, so the EDIT is done here */
        LRESULT r = DefWindowProcW(h, m, wp, lp);
        if (te.edit && (lp & PRF_CLIENT) && IsWindowVisible(te.edit)) {
            POINT o = {0, 0}, org;
            MapWindowPoints(te.edit, h, &o, 1);
            GetViewportOrgEx((HDC)wp, &org);
            SetViewportOrgEx((HDC)wp, org.x + o.x, org.y + o.y, NULL);
            SendMessageW(te.edit, WM_PRINT, wp, PRF_CLIENT | PRF_NONCLIENT | PRF_ERASEBKGND);
            SetViewportOrgEx((HDC)wp, org.x, org.y, NULL);
        }
        return r;
    }
    default: break;
    }
    return DefWindowProcW(h, m, wp, lp);
}

static void ind_paint(HWND h, HDC dc)
{
    RECT rc;
    HBRUSH b = CreateSolidBrush(th(TC_STRIP)), line = CreateSolidBrush(th(TC_EDGE));
    const COLORREF col[4] = {th(TC_TEXT2), th_dark() ? RGB(0x6F, 0xD0, 0x8C) : RGB(0x1B, 0x7F, 0x3B), th_dark() ? RGB(0xF0, 0xB0, 0x50) : RGB(0xB2, 0x6A, 0x00), th_dark() ? RGB(0xFF, 0x8A, 0x80) : RGB(0xC6, 0x28, 0x28)};
    HGDIOBJ old = SelectObject(dc, frame_font());
    GetClientRect(h, &rc);
    FillRect(dc, &rc, b);
    FrameRect(dc, &rc, line);
    rc.left += S(6); rc.right -= S(4);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, col[te.ind_state & 3]);
    DrawTextW(dc, te.ind_text, -1, &rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    SelectObject(dc, old);
    DeleteObject(b); DeleteObject(line);
}

static LRESULT CALLBACK ind_proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_PAINT: { PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps); ind_paint(h, dc); EndPaint(h, &ps); return 0; }
    case WM_PRINTCLIENT: ind_paint(h, (HDC)wp); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    default: return DefWindowProcW(h, m, wp, lp);
    }
}

static void box_kill(void)
{
    HWND b = te.box, i = te.ind;
    te.box = te.edit = te.ind = NULL;                              /* first: the destroy below sends WM_KILLFOCUS, which must find nothing */
    if (b) DestroyWindow(b);
    if (i) DestroyWindow(i);
    if (te.font) { DeleteObject(te.font); te.font = NULL; }
    if (te.bgb) { DeleteObject(te.bgb); te.bgb = NULL; }
    te.composing = te.comp_len = te.mbusy = te.mdirty = 0;
    memset(&te.placed, 0, sizeof te.placed);
    memset(&te.ind_placed, 0, sizeof te.ind_placed);
}

/* The box over the run, in the frame's coordinates; it follows scroll and zoom. 1.1: it is as much of the line as the canvas shows (the text scrolls in it, the caret stays in sight), and hides
 * only while the line is out of it. It used to hide as soon as one edge was cut off, at 150 % already for a line that runs to the margin, and the keys still went into it: the person typed blind. */
static void box_place(void)
{
    int ox, oy, cw, ch, x, y, w, hb, ih = S(22), iw, iy;
    float sc = canvas_scale();
    RECT want, cr, iwant, vis;
    POINT p;
    if (!te.box || !canvas_page_origin(te.run.page, &ox, &oy) || sc <= 0.01f) return;
    if (!te.font || te.font_sc != sc) {
        TEXTMETRICW tm;
        HDC dc = GetDC(te.edit);
        HGDIOBJ old;
        int px = (int)(te.run.size * sc + 0.5f);
        char low[96];
        size_t k;
        if (te.font) DeleteObject(te.font);
        for (k = 0; k < sizeof low - 1 && te.run.font[k]; k++) low[k] = (char)((te.run.font[k] >= 'A' && te.run.font[k] <= 'Z') ? te.run.font[k] + 32 : te.run.font[k]);
        low[k] = 0;
        te.font = make_font(te.cur_used, px < 9 ? 9 : px, strstr(low, "bold") != NULL, te.face);
        te.font_sc = sc;
        SendMessageW(te.edit, WM_SETFONT, (WPARAM)te.font, TRUE);
        old = SelectObject(dc, te.font);
        GetTextMetricsW(dc, &tm);
        SelectObject(dc, old);
        ReleaseDC(te.edit, dc);
        te.tm_h = tm.tmHeight;
    }
    x = ox + (int)floorf(te.run.box.x0 * sc) - 1;
    y = oy + (int)floorf(te.run.box.y0 * sc) - 1;
    w = (int)ceilf((te.run.box.x1 - te.run.box.x0 + te.room) * sc) + 2;
    hb = (int)ceilf((te.run.box.y1 - te.run.box.y0) * sc) + 2;
    if (hb < te.tm_h + 2) hb = te.tm_h + 2;
    if (w < S(80)) w = S(80);
    iw = w > S(380) ? w : S(380);
    canvas_client_size(&cw, &ch);
    cr.left = cr.top = 0; cr.right = cw; cr.bottom = ch;
    MapWindowPoints(canvas_hwnd(), te.frame, (POINT *)&cr, 2);
    p.x = x; p.y = y;
    MapWindowPoints(canvas_hwnd(), te.frame, &p, 1);
    want.left = p.x; want.top = p.y; want.right = p.x + w; want.bottom = p.y + hb;
    /* C36 (3): the strip used to sit right under the edited line and covered the top of the next one. It now sits on the edge of the canvas that is farther from the line (bottom, unless the
     * line is in the lower part), so it never lies on the lines that are being compared with the one that is edited. */
    te.ind_above = (p.y + hb / 2 - cr.top) > (cr.bottom - cr.top) * 6 / 10;
    if (!te.ind_above && p.y + hb + 2 > cr.bottom - ih - 2) te.ind_above = 1;           /* the line is too near the bottom edge for the strip to fit under it */
    if (te.ind_above && p.y - 2 < cr.top + ih + 2) te.ind_above = 0;                    /* ... and too near the top edge for the strip to fit over it: the bottom, which then covers a little of the line's own surroundings */
    iy = te.ind_above ? cr.top + 2 : cr.bottom - ih - 2;
    if (iw > cr.right - cr.left) iw = cr.right - cr.left;
    iwant.left = p.x + iw > cr.right ? cr.right - iw : p.x < cr.left ? cr.left : p.x;
    iwant.top = iy; iwant.right = iwant.left + iw; iwant.bottom = iy + ih;
    if (!IntersectRect(&vis, &want, &cr) || vis.bottom - vis.top < hb / 2) { ShowWindow(te.box, SW_HIDE); ShowWindow(te.ind, SW_HIDE); return; }
    if (vis.right - vis.left < w && vis.right - vis.left < S(160)) {                    /* only the end of the line is in sight: still room for a few words */
        if (vis.left > cr.left) vis.left = vis.right - S(160) > cr.left ? vis.right - S(160) : cr.left;
        else vis.right = vis.left + S(160) < cr.right ? vis.left + S(160) : cr.right;
    }
    if (!EqualRect(&vis, &te.placed)) {
        int narrow = vis.right - vis.left != te.placed.right - te.placed.left;
        MoveWindow(te.box, vis.left, vis.top, vis.right - vis.left, vis.bottom - vis.top, TRUE);
        MoveWindow(te.edit, 0, (hb - te.tm_h) / 2 - (vis.top - want.top), vis.right - vis.left, te.tm_h, TRUE);
        te.placed = vis;
        if (narrow) SendMessageW(te.edit, EM_SCROLLCARET, 0, 0);
    }
    if (!IsWindowVisible(te.box)) ShowWindow(te.box, SW_SHOWNA);
    SetWindowPos(te.box, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    if (iwant.top < cr.top || iwant.bottom > cr.bottom) { ShowWindow(te.ind, SW_HIDE); return; }
    if (!EqualRect(&iwant, &te.ind_placed)) { MoveWindow(te.ind, iwant.left, iwant.top, iw, ih, TRUE); te.ind_placed = iwant; }
    if (!IsWindowVisible(te.ind)) ShowWindow(te.ind, SW_SHOWNA);
    SetWindowPos(te.ind, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

void te_paint_end(void) { if (te.box) box_place(); }

/* a word is a run of letters and digits (Hangul syllables count), with - . , / : between two of them, so a number is one word */
static int wordch(const wchar_t *w, int n, int k)
{
    wchar_t c = w[k];
    if (iswalnum(c) || c == L'_') return 1;
    return wcschr(L"-.,/:", c) && k > 0 && k + 1 < n && iswalnum(w[k - 1]) && iswalnum(w[k + 1]);
}

static void select_word(int xpx)
{
    wchar_t *w = edit_text();
    int n, i, a, b;
    if (!w) return;
    n = (int)wcslen(w);
    if (n == 0) { free(w); return; }
    {                                                                   /* 1.1: measured, not asked of the box, which may show another part of the line than the page did */
        HDC dc = GetDC(te.edit);
        HGDIOBJ old = SelectObject(dc, te.font);
        SIZE sz;
        i = 0;
        GetTextExtentExPointW(dc, w, n, xpx < 0 ? 0 : xpx, &i, NULL, &sz);
        SelectObject(dc, old);
        ReleaseDC(te.edit, dc);
    }
    if (i >= n) i = n - 1;
    if (!wordch(w, n, i)) { int k = i; while (k > 0 && !wordch(w, n, k)) k--; if (wordch(w, n, k)) i = k; else { k = i; while (k < n && !wordch(w, n, k)) k++; if (k < n) i = k; } }
    if (!wordch(w, n, i)) { SendMessageW(te.edit, EM_SETSEL, (WPARAM)i, (LPARAM)i); free(w); return; }
    a = i; while (a > 0 && wordch(w, n, a - 1)) a--;
    b = i; while (b < n && wordch(w, n, b)) b++;
    SendMessageW(te.edit, EM_SETSEL, (WPARAM)a, (LPARAM)b);
    free(w);
}

static void box_open(const wchar_t *text, int click_xpx)
{
    HINSTANCE hi = GetModuleHandleW(NULL);
    float sc = canvas_scale();
    box_kill();
    te.serial++; te.font_sc = 0;
    te.box = CreateWindowExW(0, L"MeokTextEdit", L"", WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, 0, 0, 10, 10, te.frame, NULL, hi, NULL);
    te.ind = CreateWindowExW(0, L"MeokTEIndicator", L"", WS_CHILD | WS_CLIPSIBLINGS, 0, 0, 10, 10, te.frame, NULL, hi, NULL);
    if (!te.box || !te.ind) { box_kill(); return; }
    te.edit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | ES_NOHIDESEL, 0, 0, 10, 10, te.box, (HMENU)(INT_PTR)1, hi, NULL);
    if (!te.edit) { box_kill(); return; }
    { float b[4] = {te.run.box.x0, te.run.box.y0, te.run.box.x1, te.run.box.y1}; te.bg = sample_bg(te.run.page, b, sc); }
    te.fg = ((GetRValue(te.bg) * 30 + GetGValue(te.bg) * 59 + GetBValue(te.bg) * 11) / 100) < 110 ? RGB(255, 255, 255) : RGB(0, 0, 0);
    te.bgb = CreateSolidBrush(te.bg);
    SendMessageW(te.edit, EM_SETLIMITTEXT, 1000, 0);
    SendMessageW(te.edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, 0);
    SetWindowSubclass(te.edit, edit_sub, 1, 0);
    SetWindowTextW(te.edit, text);
    ind_from(te.base_w, te.room, te.tier, te.used);
    box_place();
    app_set_focus(te.edit);
    if (click_xpx >= 0) select_word(click_xpx); else SendMessageW(te.edit, EM_SETSEL, 0, (LPARAM)-1);
    SendMessageW(te.edit, EM_SCROLLCARET, 0, 0);
    canvas_invalidate();
}

/* ------------------------------------------------------------------ live measure, commit */

static void send_measure(void)
{
    wchar_t *w;
    TJob *j;
    if (!te.box) return;
    if (te.mbusy) { te.mdirty = 1; return; }
    w = edit_text();
    if (!w) return;
    if (te.orig && !wcscmp(w, te.orig)) { ind_from(te.base_w, te.room, te.tier, te.used); if (strcmp(te.used, te.cur_used)) { snprintf(te.cur_used, sizeof te.cur_used, "%s", te.used); te.font_sc = 0; box_place(); } free(w); return; }     /* unchanged: what the click measured */
    j = new_job(TJ_MEASURE, te.serial, te.run.page);
    if (j) { run_dup(&j->run, &te.run); j->text = app_w_to_utf8(w); te.mbusy = 1; te.mdirty = 0; te.n_measure++; submit(j); }
    free(w);
}

static void send_replace(const wchar_t *w, int flags)
{
    TJob *j = new_job(TJ_REPLACE, 0, te.run.page);
    wchar_t *keep;
    if (!j) return;
    keep = _wcsdup(w);                                                         /* w may be te.sent_text itself (the forced second try) */
    run_free(&te.sent_run);
    run_dup(&te.sent_run, &te.run);
    free(te.sent_text);
    te.sent_text = keep;
    run_dup(&j->run, &te.run);
    j->text = app_w_to_utf8(keep);
    j->flags = flags;
    te.rbusy = 1;
    submit(j);
}

static void box_end(int commit)
{
    wchar_t *w;
    if (!te.box) return;
    w = edit_text();
    box_kill();
    app_set_focus(canvas_hwnd());
    canvas_invalidate();
    if (!w) return;
    if (commit) {
        if (te.orig && !wcscmp(w, te.orig)) notice(tx(TS_SAME));
        else send_replace(w, 0);
    }
    free(w);
}

/* A click elsewhere or the keyboard going away commits; an open syllable is finished first (ImmNotifyIME) and the commit comes from a message posted after that */
static void request_end(int commit)
{
    if (!te.box) return;
    if (commit && composing_now()) {
        HIMC im = ImmGetContext(te.edit);
        if (im) { ImmNotifyIME(im, NI_COMPOSITIONSTR, CPS_COMPLETE, 0); ImmReleaseContext(te.edit, im); }
        PostMessageW(te.sink, WM_MK_TE_GO, 0, te.serial);
        return;
    }
    box_end(commit);
}

/* ------------------------------------------------------------------ answers */

static void reopen_with(const wchar_t *text)
{
    if (!te.run.text) return;
    box_open(text, -1);
    SendMessageW(te.edit, EM_SETSEL, (WPARAM)wcslen(text), (LPARAM)wcslen(text));
    send_measure();
}

static void refusal(const TRes *r, int from_commit)
{
    wchar_t m[420], t[300];
    int reopen = from_commit && strcmp(r->code, "EDIT_STALE") && strcmp(r->code, "NO_DOCUMENT");
    te.refusals++;
    snprintf(te.last_error, sizeof te.last_error, "%s: %s", r->code, r->msg);
    if (from_commit && !strcmp(r->code, "RUN_OVERFLOW")) {                 /* the one question: put it in as it is, or cancel */
        float need = 0, free_pt = 0;
        int force;
        sscanf(r->msg, "The new text needs %f pt but only %f pt", &need, &free_pt);
        _snwprintf(m, 420, tx(TS_ASK), need > free_pt ? need - free_pt : 0.0f);
        te.ovf_asked++;
        te.asking = 1;                                                     /* 1.1: a save or a close that waits for this text goes on waiting */
        force = st_active() ? te.test_ovf : MessageBoxW(frame_hwnd(), m, L"Meok", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) == IDYES;
        te.asking = 0;
        if (force && te.sent_text) { send_replace(te.sent_text, MK_RUN_FORCE); return; }
        te.back++;
        if (te.sent_text) reopen_with(te.sent_text);
        return;
    }
    if (from_commit) te.back++;
    refusal_text(r->code, r->msg, t, 300);
    notice(t);
    if (reopen && te.sent_text) reopen_with(te.sent_text);
}

static void on_result(TRes *r)
{
    dt_result_handled();
    if (r->op >= TJ_HOVER && r->op <= TJ_REPLACE && r->ms > te.job_ms[r->op]) te.job_ms[r->op] = r->ms;
    if (r->doc != frame_doc()) { run_free(&r->run); free(r); return; }
    switch (r->op) {
    case TJ_HOVER:
        te.hv_busy = 0;
        if (!strcmp(r->code, "CANCELLED")) { te.slow_doc = r->doc; te.slow_page = r->page; break; }      /* 1.0.3: the page takes too long to read: the pointer does not ask again */
        if (r->seq == te.gen && te.mode && !te.box && r->ok && r->page == te.ptr_page && te.ptr_ok && inside((float[4]){r->run.box.x0, r->run.box.y0, r->run.box.x1, r->run.box.y1}, te.ptr_x, te.ptr_y)) {
            te.hv_ok = 1; te.hv_page = r->page; te.hv_refused = r->run.invisible || r->run.vertical;
            te.hv_b[0] = r->run.box.x0; te.hv_b[1] = r->run.box.y0; te.hv_b[2] = r->run.box.x1; te.hv_b[3] = r->run.box.y1;
            canvas_invalidate();
        } else if (te.mode && !te.box && te.ptr_ok && !(te.slow_doc == r->doc && te.slow_page == te.ptr_page) && (fabsf(te.ptr_x - te.hv_sx) > 2 || fabsf(te.ptr_y - te.hv_sy) > 2)) {      /* the pointer has moved on: ask where it is now */
            TJob *j = new_job(TJ_HOVER, te.gen, te.ptr_page);
            if (j) { j->x = te.hv_sx = te.ptr_x; j->y = te.hv_sy = te.ptr_y; te.hv_busy = 1; te.hv_t = app_ms(); te.n_hover++; submit(j); }
        }
        break;
    case TJ_OPEN:
        te.open_busy = 0;
        if (r->seq != te.open_seq || !te.mode) break;
        if (!strcmp(r->code, "CANCELLED")) { frame_notice(ui_w(US_PAGE_SLOW)); break; }
        if (!r->ok) { if (strcmp(r->code, "NO_TEXT")) refusal(r, 0); break; }            /* a click on nothing is not a refusal */
        run_free(&te.run);
        te.run = r->run; memset(&r->run, 0, sizeof r->run);
        te.room = r->room; te.base_w = r->new_w; te.tier = r->tier;
        snprintf(te.used, sizeof te.used, "%s", r->used);
        snprintf(te.cur_used, sizeof te.cur_used, "%s", r->used);
        free(te.orig);
        te.orig = app_utf8_to_w(te.run.text);
        te.hv_ok = 0;
        te.n_open++;
        { int xpx = (int)((te.ck_x - te.run.box.x0) * canvas_scale() + 0.5f); box_open(te.orig ? te.orig : L"", xpx); }
        break;
    case TJ_MEASURE:
        te.mbusy = 0;
        if (!te.box || r->seq != te.serial) break;
        if (r->ok) {
            const char *want = r->tier ? r->used : te.used;                       /* the box shows the font the new text will be written in (a substitute, tier 3) */
            ind_from(r->new_w, r->room, r->tier, r->used);
            if (strcmp(want, te.cur_used)) { snprintf(te.cur_used, sizeof te.cur_used, "%s", want); te.font_sc = 0; box_place(); }
        } else { wchar_t t[300]; refusal_text(r->code, r->msg, t, 300); ind_set(3, t); }
        if (te.mdirty) send_measure();
        break;
    case TJ_REPLACE:
        te.rbusy = 0;
        te.hv_ok = 0; te.gen++;
        if (!r->ok) { refusal(r, 1); break; }
        if (!r->changed) { notice(tx(TS_SAME)); break; }
        te.edits++;
        notice_done(r);
        sel_pages_changed(r->page, r->page);                                     /* 1.1 */
        canvas_pages_changed(r->page, r->page);
        sidebar_pages_edited(r->page, r->page);
        annot_sync(0, -1, 1);                                                    /* the list again: the dirty flag, the undo state and the title come from there (1.1: it counts as a change until then) */
        break;
    default: break;
    }
    if (r->op == TJ_REPLACE) red_settled();                                      /* 1.1: an Apply may be waiting for this answer */
    run_free(&r->run);
    free(r);
}

static LRESULT CALLBACK sink_proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_MK_TE: on_result((TRes *)lp); return 0;
    case WM_MK_TE_END: if (te.box && (int)lp == te.serial) request_end((int)wp); return 0;
    case WM_MK_TE_GO: if (te.box && (int)lp == te.serial) box_end(1); return 0;
    default: return DefWindowProcW(h, m, wp, lp);
    }
}

/* ------------------------------------------------------------------ the shell's hooks */

void te_init(HWND frame)
{
    HINSTANCE hi = GetModuleHandleW(NULL);
    WNDCLASSEXW wc;
    te.frame = frame;
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc; wc.hInstance = hi; wc.hCursor = LoadCursorW(NULL, IDC_IBEAM);
    wc.lpfnWndProc = box_proc; wc.lpszClassName = L"MeokTextEdit";
    RegisterClassExW(&wc);
    wc.lpfnWndProc = ind_proc; wc.lpszClassName = L"MeokTEIndicator"; wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    RegisterClassExW(&wc);
    wc.lpfnWndProc = sink_proc; wc.lpszClassName = L"MeokTESink";
    RegisterClassExW(&wc);
    te.sink = CreateWindowExW(0, L"MeokTESink", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, hi, NULL);
}

int te_en(void) { return canvas_state() == 2; }
int te_active(void) { return te.mode; }
int te_box_open(void) { return te.box != NULL; }
int te_pending(void) { return te.asking ? 2 : te.rbusy; }
int te_refused(void) { return te.back; }
void te_commit(void) { box_end(1); }                                          /* 1.0.1: the session ends: the text that is open counts as typed */
void te_finish(void) { request_end(1); }
HCURSOR te_cursor(void) { return te.mode ? LoadCursorW(NULL, IDC_IBEAM) : NULL; }

void te_doc_changed(void)
{
    box_kill();
    run_free(&te.run); run_free(&te.sent_run);
    free(te.orig); te.orig = NULL;
    free(te.sent_text); te.sent_text = NULL;
    te.hv_ok = te.ptr_ok = 0; te.hv_busy = 0; te.open_busy = 0; te.rbusy = 0; te.gen++; te.open_seq++;
    te.mode = 0;
    frame_toolbar_changed();
}

void te_leave(void)
{
    if (!te.mode) return;
    box_kill();
    te.mode = 0; te.hv_ok = 0; te.gen++;
    frame_toolbar_changed();
    canvas_invalidate();
}

void te_cmd(void)
{
    if (!te_en()) return;
    if (te.mode) { te_leave(); notice(tx(TS_MODE_OFF)); return; }
    annot_esc();                                                               /* an armed annotation tool, an annotation editor: out of the way */
    sel_clear();
    te.mode = 1; te.hv_ok = 0;
    notice(tx(TS_MODE_ON));
    frame_toolbar_changed();
    canvas_invalidate();
}

int te_esc(void)
{
    if (te.box) { box_end(0); return 1; }
    if (te.mode) { te_leave(); notice(tx(TS_MODE_OFF)); return 1; }
    return 0;
}

void te_pages_edited(void) { te.hv_ok = 0; te.gen++; }

int te_mouse(UINT msg, WPARAM wp, LPARAM lp)
{
    int x = (short)LOWORD(lp), y = (short)HIWORD(lp), pg = 0, in;
    float xp = 0, yp = 0;
    (void)wp;
    if (!te.mode || canvas_state() != 2) return 0;
    switch (msg) {
    case WM_MOUSEMOVE:
        in = canvas_client_to_page(x, y, &pg, &xp, &yp);
        te.ptr_ok = in; te.ptr_page = pg; te.ptr_x = xp; te.ptr_y = yp;
        if (te.box) return 1;
        if (!in) { if (te.hv_ok) { te.hv_ok = 0; canvas_invalidate(); } return 1; }
        if (te.hv_ok && te.hv_page == pg && inside(te.hv_b, xp, yp)) return 1;
        if (te.hv_ok) { te.hv_ok = 0; canvas_invalidate(); }
        if (!te.hv_busy && app_ms() - te.hv_t >= 60.0 && !(te.slow_doc == frame_doc() && te.slow_page == pg)) {
            TJob *j = new_job(TJ_HOVER, te.gen, pg);
            if (j) { j->x = te.hv_sx = xp; j->y = te.hv_sy = yp; te.hv_busy = 1; te.hv_t = app_ms(); te.n_hover++; submit(j); }
        }
        return 1;
    case WM_LBUTTONDOWN:
        if (te.box) { request_end(1); return 1; }                              /* a click elsewhere commits */
        if (canvas_client_to_page(x, y, &pg, &xp, &yp) && !frame_doc_busy()) {
            TJob *j = new_job(TJ_OPEN, ++te.open_seq, pg);
            if (j) { j->x = xp; j->y = yp; te.ck_x = xp; te.open_busy = 1; submit(j); }
        }
        return 1;
    case WM_LBUTTONUP: return 1;
    default: return 0;
    }
}

void te_paint_page(HDC dc, int page0, int px, int py, float scale)
{
    HBRUSH b;
    RECT r;
    int t = S(1) < 1 ? 1 : S(1), i;
    if (!te.mode || !te.hv_ok || te.box || te.hv_page != page0) return;
    r.left = px + (int)floorf(te.hv_b[0] * scale) - 1; r.top = py + (int)floorf(te.hv_b[1] * scale) - 1;
    r.right = px + (int)ceilf(te.hv_b[2] * scale) + 1; r.bottom = py + (int)ceilf(te.hv_b[3] * scale) + 1;
    b = CreateSolidBrush(te.hv_refused ? RGB(0x9E, 0x9E, 0x9E) : RGB(0x2A, 0x6F, 0xDB));
    for (i = 0; i < t; i++) { RECT q = {r.left - i, r.top - i, r.right + i, r.bottom + i}; FrameRect(dc, &q, b); }
    DeleteObject(b);
}

/* ------------------------------------------------------------------ script commands and the state file */

static const char *ind_name(void) { static const char *const n[4] = {"none", "green", "amber", "red"}; return n[te.ind_state & 3]; }

int te_selftest(char **t, int n, char *err, size_t cap)
{
    wchar_t *w;
    if (!strncmp(t[0], "te-", 3) || !strncmp(t[0], "assert-te", 9)) {
        if (!te.sink) { snprintf(err, cap, "the text editor is not set up"); return -1; }
    } else return 0;
    if (!strcmp(t[0], "te-move") && n >= 4) {                                  /* the pointer to a point of a page */
        int ox, oy;
        float sc = canvas_scale();
        if (!canvas_page_origin(atoi(t[1]) - 1, &ox, &oy)) { snprintf(err, cap, "page %s is not laid out", t[1]); return -1; }
        st_send(canvas_hwnd(), WM_MOUSEMOVE, 0, MAKELPARAM((short)(ox + (int)(atof(t[2]) * sc)), (short)(oy + (int)(atof(t[3]) * sc))));
        return 1;
    }
    if (!strcmp(t[0], "te-overflow") && n >= 2) { te.test_ovf = !strcmp(t[1], "force"); return 1; }
    if (!strcmp(t[0], "te-selfcheck") && n >= 2) { mk_textedit_test(atoi(t[1]), NULL); return 1; }      /* the core's test hook: the self-check of 5.7.2 step 8 fails */
    if (!te.edit && !strncmp(t[0], "te-ime", 6)) { snprintf(err, cap, "the edit box is not open"); return -1; }
    if (!strcmp(t[0], "te-ime") && n >= 2) {                                   /* typed through the IME: the selection is replaced, the last syllable is still open */
        w = app_utf8_to_w(t[1]);
        st_send(te.edit, WM_IME_STARTCOMPOSITION, 0, 0);
        SendMessageW(te.edit, EM_REPLACESEL, TRUE, (LPARAM)(w ? w : L""));
        te.comp_len = w && w[0] ? 1 : 0;
        free(w);
        return 1;
    }
    if (!strcmp(t[0], "te-ime-end")) { te.comp_len = 0; st_send(te.edit, WM_IME_ENDCOMPOSITION, 0, 0); return 1; }
    if (!strcmp(t[0], "te-ime-enter")) {                                       /* Enter with a syllable open: the IME takes the key, ends the composition, passes the key on */
        st_send(te.edit, WM_KEYDOWN, VK_PROCESSKEY, 1);
        te.comp_len = 0; st_send(te.edit, WM_IME_ENDCOMPOSITION, 0, 0);
        st_send(te.edit, WM_KEYDOWN, VK_RETURN, 1);
        return 1;
    }
    if (!strcmp(t[0], "te-ime-esc")) {                                         /* Esc with a syllable open: only the syllable goes (checklist 8.6 item 3) */
        int len = GetWindowTextLengthW(te.edit);
        st_send(te.edit, WM_KEYDOWN, VK_PROCESSKEY, 1);
        if (len > 0) { SendMessageW(te.edit, EM_SETSEL, (WPARAM)(len - 1), (LPARAM)len); SendMessageW(te.edit, EM_REPLACESEL, TRUE, (LPARAM)L""); }
        te.comp_len = 0; st_send(te.edit, WM_IME_ENDCOMPOSITION, 0, 0);
        st_send(te.edit, WM_KEYDOWN, VK_ESCAPE, 1);
        return 1;
    }
    if (!strcmp(t[0], "assert-te") && n >= 2) { int open = !strcmp(t[1], "open"); if ((te.box != NULL) != open) { snprintf(err, cap, "the edit box is %s, want %s", te.box ? "open" : "closed", t[1]); return -1; } return 1; }
    if (!strcmp(t[0], "assert-te-mode") && n >= 2) { int on = !strcmp(t[1], "on"); if ((te.mode != 0) != on) { snprintf(err, cap, "the mode is %s, want %s", te.mode ? "on" : "off", t[1]); return -1; } return 1; }
    if (!strcmp(t[0], "assert-te-hover") && n >= 2) {
        const char *have = !te.hv_ok ? "none" : te.hv_refused ? "refused" : "editable";
        if (strcmp(have, t[1])) { snprintf(err, cap, "the run under the pointer is %s, want %s", have, t[1]); return -1; }
        return 1;
    }
    if (!strcmp(t[0], "assert-te-ind") && n >= 2) { if (strcmp(ind_name(), t[1])) { char *u = app_w_to_utf8(te.ind_text); snprintf(err, cap, "the indicator is %s (%s), want %s", ind_name(), u ? u : "", t[1]); free(u); return -1; } return 1; }
    if (!strcmp(t[0], "assert-te-composing") && n >= 2) { if ((composing_now() != 0) != (atoi(t[1]) != 0)) { snprintf(err, cap, "composing is %d, want %s", composing_now(), t[1]); return -1; } return 1; }
    if ((!strcmp(t[0], "assert-te-text") || !strcmp(t[0], "assert-te-selection")) && n >= 2) {
        wchar_t *a = edit_text(), *x = app_utf8_to_w(t[1]);
        int ok = 0;
        if (!te.edit || !a || !x) { snprintf(err, cap, "the edit box is not open"); free(a); free(x); return -1; }
        if (!strcmp(t[0], "assert-te-text")) ok = !wcscmp(a, x);
        else { DWORD s0 = 0, s1 = 0; SendMessageW(te.edit, EM_GETSEL, (WPARAM)&s0, (LPARAM)&s1); ok = s1 >= s0 && (size_t)s1 <= wcslen(a) && wcslen(x) == s1 - s0 && !wcsncmp(a + s0, x, s1 - s0); }
        if (!ok) { char *u = app_w_to_utf8(a); snprintf(err, cap, "%s: the box holds '%s', want '%s'", t[0], u ? u : "", t[1]); free(u); }
        free(a); free(x);
        return ok ? 1 : -1;
    }
    snprintf(err, cap, "unknown command or missing argument");
    return -1;
}

void te_dump(mk_json_out *j)
{
    int i;
    char *u;
    mk_json_begin_object(j);
    mk_json_kbool(j, "mode", te.mode);
    mk_json_kbool(j, "box_open", te.box != NULL);
    mk_json_kint(j, "edits", te.edits);
    mk_json_kint(j, "refusals", te.refusals);
    mk_json_kint(j, "overflow_asked", te.ovf_asked);
    mk_json_kstr(j, "last_error", te.last_error);
    mk_json_key(j, "hover");
    mk_json_begin_object(j);
    mk_json_kstr(j, "state", !te.hv_ok ? "none" : te.hv_refused ? "refused" : "editable");
    mk_json_kint(j, "page", te.hv_page + 1);
    mk_json_key(j, "box");
    mk_json_begin_array(j);
    for (i = 0; i < 4; i++) mk_json_num(j, te.hv_b[i]);
    mk_json_end_array(j);
    mk_json_end_object(j);
    mk_json_key(j, "box");
    mk_json_begin_object(j);
    if (te.box) {
        wchar_t *a = edit_text();
        DWORD s0 = 0, s1 = 0;
        LOGFONTW lf;
        char face[100];
        u = a ? app_w_to_utf8(a) : NULL;
        mk_json_kstr(j, "text", u ? u : ""); free(u); free(a);
        SendMessageW(te.edit, EM_GETSEL, (WPARAM)&s0, (LPARAM)&s1);
        mk_json_kint(j, "sel_from", (long long)s0); mk_json_kint(j, "sel_to", (long long)s1);
        mk_json_kbool(j, "visible", IsWindowVisible(te.box) != 0);
        mk_json_kbool(j, "indicator_visible", te.ind && IsWindowVisible(te.ind));
        mk_json_kint(j, "x", te.placed.left); mk_json_kint(j, "y", te.placed.top);
        mk_json_kint(j, "w", te.placed.right - te.placed.left); mk_json_kint(j, "h", te.placed.bottom - te.placed.top);
        mk_json_kbool(j, "composing", composing_now());
        mk_json_kint(j, "tier", te.tier);
        mk_json_kstr(j, "font_resolved", te.used);
        mk_json_kstr(j, "font_original", strip_tag(te.run.font));
        memset(&lf, 0, sizeof lf);
        if (te.font) GetObjectW(te.font, sizeof lf, &lf);
        u = app_w_to_utf8(lf.lfFaceName); snprintf(face, sizeof face, "%s", u ? u : ""); free(u);
        mk_json_kstr(j, "font_face", face);
        mk_json_kint(j, "font_px", -lf.lfHeight);
        mk_json_knum(j, "run_size_pt", te.run.size);
        mk_json_key(j, "run_box");
        mk_json_begin_array(j);
        mk_json_num(j, te.run.box.x0); mk_json_num(j, te.run.box.y0); mk_json_num(j, te.run.box.x1); mk_json_num(j, te.run.box.y1);
        mk_json_end_array(j);
        mk_json_knum(j, "room_pt", te.room);
        { char hex[16]; snprintf(hex, sizeof hex, "#%02X%02X%02X", GetRValue(te.bg), GetGValue(te.bg), GetBValue(te.bg)); mk_json_kstr(j, "background", hex); }
        mk_json_kstr(j, "indicator", ind_name());
        u = app_w_to_utf8(te.ind_text); mk_json_kstr(j, "indicator_text", u ? u : ""); free(u);
    }
    mk_json_end_object(j);
    mk_json_key(j, "jobs");
    mk_json_begin_object(j);
    mk_json_kint(j, "hover", te.n_hover); mk_json_kint(j, "open", te.n_open); mk_json_kint(j, "measure", te.n_measure);
    mk_json_key(j, "max_ms");
    mk_json_begin_object(j);
    mk_json_knum(j, "hover", te.job_ms[TJ_HOVER]); mk_json_knum(j, "open", te.job_ms[TJ_OPEN]); mk_json_knum(j, "measure", te.job_ms[TJ_MEASURE]); mk_json_knum(j, "replace", te.job_ms[TJ_REPLACE]);
    mk_json_end_object(j);
    mk_json_end_object(j);
    mk_json_end_object(j);
}
