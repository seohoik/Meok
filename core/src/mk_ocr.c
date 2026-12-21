/* mk_ocr.c: optional OCR of scanned pages through Windows.Media.Ocr (design 5.4.5, WP-2.5).
 *
 * What it is for. "이 쪽 글자 인식" builds an in-memory text index for a scanned page so that the P0 matchers can propose area marks. Nothing is
 * ever written into the PDF. The verifier (V10) reads the rendering of a redacted image page the same way and fails when a target can still be
 * read.
 *
 * How it reaches Windows. The module is an operating-system component (offline, no installer, recognisers `ko` and `en-US` on this PC). The exe
 * has no static dependency on it: combase.dll is loaded at run time from System32 (LoadLibraryExW, LOAD_LIBRARY_SEARCH_SYSTEM32), and the
 * activation functions are taken from it with GetProcAddress. The toolchain's headers have no windows.media.ocr.h, so every interface is called
 * by its vtable slot. The slots and the IIDs below were read from the metadata, not guessed: tools of the work package parse
 * C:\Windows\System32\WinMetadata\Windows.Media.winmd (IOcrEngineStatics: get_MaxImageDimension 6, get_AvailableRecognizerLanguages 7,
 * IsLanguageSupported 8, TryCreateFromLanguage 9, TryCreateFromUserProfileLanguages 10; IOcrEngine: RecognizeAsync 6; IOcrResult: get_Lines 6;
 * IOcrLine: get_Words 6; IOcrWord: get_BoundingRect 6, get_Text 7; slots 0 to 5 are IUnknown and IInspectable). The asynchronous result is
 * fetched by polling IAsyncInfo::get_Status and calling GetResults (slot 8) on the returned pointer, which needs no parameterised-interface IID.
 *
 * Threads (design 4.2). Everything here runs on the doc thread (the shell calls it through dt_job); it never touches a window. The thread enters
 * the multi-threaded apartment (RoInitialize) and stays there for the life of the process.
 *
 * Failure is loud and never a partial result: an engine that cannot be made, a bitmap that is refused or an asynchronous operation that fails
 * returns MK_E_UNSUPPORTED or MK_E_INTERNAL with a code (OCR_UNAVAILABLE, OCR_NO_LANGUAGE, OCR_FAILED) and no index. */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <windows.h>

#include "mk_priv.h"
#include "mk_text.h"
#include "mk_ocr.h"

/* ================================================================ the Windows side, by hand */

#define VT(p)      (*(void ***)(p))
#define CALL(T, p, slot) ((T)VT(p)[slot])
typedef HRESULT (WINAPI *fn_p)(void *, void **);                                    /* (self, out) */
typedef ULONG   (WINAPI *fn_rel)(void *);
typedef HRESULT (WINAPI *fn_qi)(void *, const GUID *, void **);

static void rel(void **p)
{
    if (p && *p) { CALL(fn_rel, *p, 2)(*p); *p = NULL; }
}

/* The IIDs. The five OCR ones are from the metadata (design appendix A7); the others from the Windows SDK headers of the toolchain. */
static const GUID K_IID_IOcrEngineStatics    = { 0x5bffa85a, 0x3384, 0x3540, { 0x99, 0x40, 0x69, 0x91, 0x20, 0xd4, 0x28, 0xa8 } };
static const GUID K_IID_ISoftwareBitmapFactory = { 0xc99feb69, 0x2d62, 0x4d47, { 0xa6, 0xb3, 0x4f, 0xdb, 0x6a, 0x07, 0xfd, 0xf8 } };
static const GUID K_IID_IMemoryBuffer        = { 0xfbc4dd2a, 0x245b, 0x11e4, { 0xaf, 0x98, 0x68, 0x94, 0x23, 0x26, 0x0c, 0xf8 } };
static const GUID K_IID_IMemoryBufferByteAccess = { 0x5b0d3235, 0x4dba, 0x4d44, { 0x86, 0x5e, 0x8f, 0x1d, 0x0e, 0x4f, 0xd0, 0x4d } };
static const GUID K_IID_IClosable            = { 0x30d5a829, 0x7fa4, 0x4026, { 0x83, 0xbb, 0xd7, 0x5b, 0xae, 0x4e, 0xa9, 0x9e } };
static const GUID K_IID_IAsyncInfo           = { 0x00000036, 0x0000, 0x0000, { 0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46 } };

typedef HRESULT (WINAPI *p_RoInitialize)(int);
typedef HRESULT (WINAPI *p_RoGetActivationFactory)(void *, const GUID *, void **);
typedef HRESULT (WINAPI *p_WindowsCreateString)(const wchar_t *, UINT32, void **);
typedef HRESULT (WINAPI *p_WindowsDeleteString)(void *);
typedef const wchar_t *(WINAPI *p_WindowsGetStringRawBuffer)(void *, UINT32 *);

typedef struct { float x, y, w, h; } winrt_rect;
typedef struct { INT32 start, width, height, stride; } plane_desc;

#define MAX_ENGINES 6
static struct {
    int       state;                                   /* 0 not tried, 1 ready, -1 failed (why says why) */
    char      why[200];
    HMODULE   mod;
    p_RoInitialize ro_init;
    p_RoGetActivationFactory ro_factory;
    p_WindowsCreateString create_s;
    p_WindowsDeleteString delete_s;
    p_WindowsGetStringRawBuffer raw_s;
    void     *statics;                                 /* IOcrEngineStatics */
    unsigned  maxdim;
    int       nlang;
    char      tag[MAX_ENGINES][24];
    void     *lang[MAX_ENGINES];                       /* ILanguage, kept */
    void     *engine[MAX_ENGINES];                     /* IOcrEngine, made on first use */
    char      langs[96];                               /* "ko,en-US" */
} G;

static void why(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(G.why, sizeof G.why, fmt, ap);
    va_end(ap);
}

static void *hstr_new(const wchar_t *s)
{
    void *h = NULL;
    if (G.create_s && SUCCEEDED(G.create_s(s, (UINT32)wcslen(s), &h))) return h;
    return NULL;
}

static void hstr_utf8(void *hs, char *out, size_t cap)
{
    UINT32 n = 0;
    const wchar_t *w;
    int k;
    out[0] = '\0';
    if (!hs || !(w = G.raw_s(hs, &n)) || n == 0) return;
    k = WideCharToMultiByte(CP_UTF8, 0, w, (int)n, out, (int)cap - 1, NULL, NULL);
    out[k > 0 ? k : 0] = '\0';
}

/* A WinRT string as a malloc'd UTF-8 string ("" for none). */
static char *hstr_dup(void *hs)
{
    UINT32 n = 0;
    const wchar_t *w;
    int need;
    char *o;
    if (!hs || !(w = G.raw_s(hs, &n)) || n == 0) { o = (char *)malloc(1); if (o) o[0] = '\0'; return o; }
    need = WideCharToMultiByte(CP_UTF8, 0, w, (int)n, NULL, 0, NULL, NULL);
    o = (char *)malloc((size_t)(need > 0 ? need : 0) + 1);
    if (!o) return NULL;
    if (need > 0) WideCharToMultiByte(CP_UTF8, 0, w, (int)n, o, need, NULL, NULL);
    o[need > 0 ? need : 0] = '\0';
    return o;
}

static void hstr_free(void *hs) { if (hs && G.delete_s) G.delete_s(hs); }

/* Enters the multi-threaded apartment on this thread (counted by Windows; never left: the doc thread lives as long as the process). A thread that
 * is already in a single-threaded apartment keeps it; the engine works from there as well, because the result is polled and not awaited. */
static void enter_apartment(void)
{
    if (G.ro_init) G.ro_init(1);                       /* RO_INIT_MULTITHREADED; S_OK, S_FALSE and RPC_E_CHANGED_MODE are all fine */
}

/* Loads combase.dll and makes the statics and the list of recognisers. 1 when ready. */
static int ocr_ready(void)
{
    void *hs = NULL, *vec = NULL;
    UINT32 n = 0, i;
    HRESULT hr;
    if (G.state == 1) { enter_apartment(); return 1; }
    if (G.state == -1) return 0;
    G.mod = LoadLibraryExW(L"combase.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!G.mod) { G.state = -1; why("combase.dll is not available (Windows error %lu)", GetLastError()); return 0; }
    G.ro_init    = (p_RoInitialize)(void *)GetProcAddress(G.mod, "RoInitialize");
    G.ro_factory = (p_RoGetActivationFactory)(void *)GetProcAddress(G.mod, "RoGetActivationFactory");
    G.create_s   = (p_WindowsCreateString)(void *)GetProcAddress(G.mod, "WindowsCreateString");
    G.delete_s   = (p_WindowsDeleteString)(void *)GetProcAddress(G.mod, "WindowsDeleteString");
    G.raw_s      = (p_WindowsGetStringRawBuffer)(void *)GetProcAddress(G.mod, "WindowsGetStringRawBuffer");
    if (!G.ro_init || !G.ro_factory || !G.create_s || !G.delete_s || !G.raw_s) { G.state = -1; why("combase.dll has no Windows Runtime activation functions"); return 0; }
    enter_apartment();
    hs = hstr_new(L"Windows.Media.Ocr.OcrEngine");
    if (!hs) { G.state = -1; why("cannot make a Windows Runtime string"); return 0; }
    hr = G.ro_factory(hs, &K_IID_IOcrEngineStatics, &G.statics);
    hstr_free(hs);
    if (FAILED(hr) || !G.statics) { G.state = -1; G.statics = NULL; why("Windows.Media.Ocr is not available on this PC (0x%08lx)", (unsigned long)hr); return 0; }
    if (FAILED(CALL(HRESULT (WINAPI *)(void *, UINT32 *), G.statics, 6)(G.statics, &G.maxdim)) || G.maxdim == 0) G.maxdim = 10000;
    hr = CALL(fn_p, G.statics, 7)(G.statics, &vec);                           /* get_AvailableRecognizerLanguages */
    if (FAILED(hr) || !vec) { G.state = -1; why("the list of OCR languages could not be read (0x%08lx)", (unsigned long)hr); return 0; }
    if (FAILED(CALL(HRESULT (WINAPI *)(void *, UINT32 *), vec, 7)(vec, &n))) n = 0;       /* IVectorView.get_Size */
    for (i = 0; i < n && G.nlang < MAX_ENGINES; i++) {
        void *lg = NULL, *tag = NULL;
        if (FAILED(CALL(HRESULT (WINAPI *)(void *, UINT32, void **), vec, 6)(vec, i, &lg)) || !lg) continue;        /* GetAt */
        if (FAILED(CALL(fn_p, lg, 6)(lg, &tag)) || !tag) { rel(&lg); continue; }                                        /* ILanguage.get_LanguageTag */
        hstr_utf8(tag, G.tag[G.nlang], sizeof G.tag[0]);
        hstr_free(tag);
        G.lang[G.nlang++] = lg;
        if (G.langs[0]) strncat(G.langs, ",", sizeof G.langs - strlen(G.langs) - 1);
        strncat(G.langs, G.tag[G.nlang - 1], sizeof G.langs - strlen(G.langs) - 1);
    }
    rel(&vec);
    if (G.nlang == 0) { G.state = -1; why("this PC has no OCR language installed"); return 0; }
    G.state = 1;
    return 1;
}

/* The recogniser for a language tag ("ko", "en-US"; a prefix is enough: "en" takes "en-US"). NULL when there is none. */
static void *engine_for(const char *want, char *used, size_t cap)
{
    int i, pick = -1;
    size_t wl = want ? strlen(want) : 0;
    if (wl == 0) { want = "ko"; wl = 2; }
    for (i = 0; i < G.nlang && pick < 0; i++) if (_stricmp(G.tag[i], want) == 0) pick = i;
    for (i = 0; i < G.nlang && pick < 0; i++) if (_strnicmp(G.tag[i], want, wl) == 0) pick = i;
    if (pick < 0) { why("no OCR recogniser for '%s' (installed: %s)", want, G.langs); return NULL; }
    if (!G.engine[pick]) {
        void *e = NULL;
        HRESULT hr = CALL(HRESULT (WINAPI *)(void *, void *, void **), G.statics, 9)(G.statics, G.lang[pick], &e);       /* TryCreateFromLanguage */
        if (FAILED(hr) || !e) { why("the recogniser for '%s' could not be made (0x%08lx)", G.tag[pick], (unsigned long)hr); return NULL; }
        G.engine[pick] = e;
    }
    snprintf(used, cap, "%s", G.tag[pick]);
    return G.engine[pick];
}

/* ---------------------------------------------------------------- one bitmap through one engine */

typedef struct { mk_ocr_word *w; int n, cap, nlines; double angle; int has_angle; } wlist;

static int wl_add(wlist *l, char *text, float x, float y, float w, float h, int line)
{
    if (l->n == l->cap) {
        int nc = l->cap ? l->cap * 2 : 64;
        mk_ocr_word *nw = (mk_ocr_word *)realloc(l->w, (size_t)nc * sizeof *nw);
        if (!nw) return -1;
        l->w = nw; l->cap = nc;
    }
    memset(&l->w[l->n], 0, sizeof l->w[l->n]);
    l->w[l->n].text = text;
    l->w[l->n].x0 = x; l->w[l->n].y0 = y; l->w[l->n].x1 = x + w; l->w[l->n].y1 = y + h; l->w[l->n].line = line;
    l->n++;
    return 0;
}

static void wl_free(wlist *l)
{
    int i;
    for (i = 0; i < l->n; i++) mk_ocr_word_free(&l->w[i]);
    free(l->w);
    memset(l, 0, sizeof *l);
}

/* 0 on success; the words are in pixels of the bitmap. On failure `why` says what, and nothing is left in out. */
static int recognise(void *engine, const unsigned char *bgra, int w, int h, wlist *out)
{
    void *hs = NULL, *fact = NULL, *sb = NULL, *buf = NULL, *mem = NULL, *ref = NULL, *acc = NULL, *clo1 = NULL, *clo2 = NULL;
    void *op = NULL, *info = NULL, *res = NULL, *lines = NULL;
    HRESULT hr;
    int rc = -1, y;
    plane_desc pd;
    unsigned char *dst = NULL;
    UINT32 cap = 0, nl = 0, li;
    INT32 status = 0;
    DWORD t0;

    hs = hstr_new(L"Windows.Graphics.Imaging.SoftwareBitmap");
    if (!hs) { why("cannot make a Windows Runtime string"); return -1; }
    hr = G.ro_factory(hs, &K_IID_ISoftwareBitmapFactory, &fact);
    hstr_free(hs);
    if (FAILED(hr) || !fact) { why("SoftwareBitmap is not available (0x%08lx)", (unsigned long)hr); return -1; }
    hr = CALL(HRESULT (WINAPI *)(void *, INT32, INT32, INT32, void **), fact, 6)(fact, 87 /* Bgra8 */, w, h, &sb);          /* ISoftwareBitmapFactory.Create */
    if (FAILED(hr) || !sb) { why("the bitmap of %d x %d could not be made (0x%08lx)", w, h, (unsigned long)hr); goto done; }
    hr = CALL(HRESULT (WINAPI *)(void *, INT32, void **), sb, 15)(sb, 1 /* ReadWrite */, &buf);                              /* ISoftwareBitmap.LockBuffer */
    if (FAILED(hr) || !buf) { why("the bitmap could not be locked (0x%08lx)", (unsigned long)hr); goto done; }
    memset(&pd, 0, sizeof pd);
    hr = CALL(HRESULT (WINAPI *)(void *, INT32, plane_desc *), buf, 7)(buf, 0, &pd);                                          /* IBitmapBuffer.GetPlaneDescription */
    if (FAILED(hr) || pd.stride < w * 4 || pd.height < h) { why("the bitmap has an unexpected layout (stride %d)", (int)pd.stride); goto done; }
    if (FAILED(CALL(fn_qi, buf, 0)(buf, &K_IID_IMemoryBuffer, &mem)) || !mem) { why("the bitmap buffer has no memory interface"); goto done; }
    hr = CALL(fn_p, mem, 6)(mem, &ref);                                                                                      /* IMemoryBuffer.CreateReference */
    if (FAILED(hr) || !ref) { why("the bitmap memory could not be referenced (0x%08lx)", (unsigned long)hr); goto done; }
    if (FAILED(CALL(fn_qi, ref, 0)(ref, &K_IID_IMemoryBufferByteAccess, &acc)) || !acc) { why("the bitmap memory has no byte access"); goto done; }
    hr = CALL(HRESULT (WINAPI *)(void *, unsigned char **, UINT32 *), acc, 3)(acc, &dst, &cap);                            /* IMemoryBufferByteAccess.GetBuffer */
    if (FAILED(hr) || !dst || (size_t)cap < (size_t)pd.stride * (size_t)h) { why("the bitmap memory is too small (%lu bytes)", (unsigned long)cap); goto done; }
    for (y = 0; y < h; y++) memcpy(dst + (size_t)pd.start + (size_t)y * (size_t)pd.stride, bgra + (size_t)y * (size_t)w * 4, (size_t)w * 4);
    /* the lock must be released before the engine reads the bitmap */
    if (SUCCEEDED(CALL(fn_qi, ref, 0)(ref, &K_IID_IClosable, &clo1)) && clo1) CALL(HRESULT (WINAPI *)(void *), clo1, 6)(clo1);
    if (SUCCEEDED(CALL(fn_qi, buf, 0)(buf, &K_IID_IClosable, &clo2)) && clo2) CALL(HRESULT (WINAPI *)(void *), clo2, 6)(clo2);
    rel(&clo1); rel(&clo2); rel(&acc); rel(&ref); rel(&mem); rel(&buf);

    hr = CALL(HRESULT (WINAPI *)(void *, void *, void **), engine, 6)(engine, sb, &op);                                       /* IOcrEngine.RecognizeAsync */
    if (FAILED(hr) || !op) { why("the engine refused the bitmap (0x%08lx)", (unsigned long)hr); goto done; }
    if (FAILED(CALL(fn_qi, op, 0)(op, &K_IID_IAsyncInfo, &info)) || !info) { why("the operation has no status interface"); goto done; }
    t0 = GetTickCount();
    for (;;) {                                                                                                               /* poll IAsyncInfo.get_Status: 0 started, 1 completed, 2 cancelled, 3 error */
        status = 0;
        if (FAILED(CALL(HRESULT (WINAPI *)(void *, INT32 *), info, 7)(info, &status))) { why("the status of the operation could not be read"); goto done; }
        if (status != 0) break;
        if (GetTickCount() - t0 > 180000u) { why("the engine did not finish within 180 s"); CALL(HRESULT (WINAPI *)(void *), info, 9)(info); goto done; }
        Sleep(1);
    }
    if (status != 1) {
        HRESULT ec = 0;
        CALL(HRESULT (WINAPI *)(void *, HRESULT *), info, 8)(info, &ec);
        why("the engine failed (status %d, 0x%08lx)", (int)status, (unsigned long)ec);
        goto done;
    }
    hr = CALL(fn_p, op, 8)(op, &res);                                                                                        /* IAsyncOperation.GetResults */
    if (FAILED(hr) || !res) { why("the result could not be fetched (0x%08lx)", (unsigned long)hr); goto done; }
    {                                                                                                                         /* IOcrResult.get_TextAngle: IReference<double>, Value is slot 6 (null: the engine found no angle) */
        void *ang = NULL;
        double v = 0.0;
        if (SUCCEEDED(CALL(fn_p, res, 7)(res, &ang)) && ang) {
            if (SUCCEEDED(CALL(HRESULT (WINAPI *)(void *, double *), ang, 6)(ang, &v))) { out->angle = v; out->has_angle = 1; }
            rel(&ang);
        }
    }
    hr = CALL(fn_p, res, 6)(res, &lines);                                                                                    /* IOcrResult.get_Lines */
    if (FAILED(hr) || !lines) { why("the lines could not be read (0x%08lx)", (unsigned long)hr); goto done; }
    CALL(HRESULT (WINAPI *)(void *, UINT32 *), lines, 7)(lines, &nl);
    for (li = 0; li < nl; li++) {
        void *ln = NULL, *words = NULL;
        UINT32 nw = 0, wi;
        if (FAILED(CALL(HRESULT (WINAPI *)(void *, UINT32, void **), lines, 6)(lines, li, &ln)) || !ln) continue;
        if (SUCCEEDED(CALL(fn_p, ln, 6)(ln, &words)) && words) {                                                             /* IOcrLine.get_Words */
            CALL(HRESULT (WINAPI *)(void *, UINT32 *), words, 7)(words, &nw);
            for (wi = 0; wi < nw; wi++) {
                void *wd = NULL, *ts = NULL;
                winrt_rect r;
                char *text = NULL;
                if (FAILED(CALL(HRESULT (WINAPI *)(void *, UINT32, void **), words, 6)(words, wi, &wd)) || !wd) continue;
                memset(&r, 0, sizeof r);
                CALL(HRESULT (WINAPI *)(void *, winrt_rect *), wd, 6)(wd, &r);                                              /* IOcrWord.get_BoundingRect */
                if (SUCCEEDED(CALL(fn_p, wd, 7)(wd, &ts)) && ts) { text = hstr_dup(ts); hstr_free(ts); }                       /* IOcrWord.get_Text */
                rel(&wd);
                if (!text) { why("out of memory"); rel(&words); rel(&ln); goto done; }
                if (text[0] == '\0' || r.w <= 0 || r.h <= 0) { free(text); continue; }
                if (wl_add(out, text, r.x, r.y, r.w, r.h, (int)li) < 0) { free(text); why("out of memory"); rel(&words); rel(&ln); goto done; }
            }
        }
        rel(&words); rel(&ln);
    }
    out->nlines = (int)nl;
    rc = 0;
done:
    rel(&clo1); rel(&clo2); rel(&acc); rel(&ref); rel(&mem); rel(&buf);
    rel(&lines); rel(&res); rel(&info); rel(&op); rel(&sb); rel(&fact);
    if (rc != 0) wl_free(out);
    return rc;
}

/* ================================================================ public: what this PC offers */

int mk_ocr_probe(mk_ocr_caps *c)
{
    int ok;
    if (c) memset(c, 0, sizeof *c);
    ok = ocr_ready();
    if (c) {
        c->ok = ok;
        if (ok) { snprintf(c->languages, sizeof c->languages, "%s", G.langs); c->max_image_dimension = (int)G.maxdim; }
        else snprintf(c->why, sizeof c->why, "%s", G.why);
    }
    return ok;
}


/* ---------------------------------------------------------------- the engine's frame, and the characters from the pixels (WP-2.5 rework) */

/* The engine deskews text that is tilted clockwise and reports its boxes in the DESKEWED frame: the bitmap turned about its centre by TextAngle (measured on this PC: a page skewed
 * 0.25, 0.4, 1 and 2 degrees clockwise gave TextAngle 1.2, 1.2, 1.7 and 2.8 and boxes up to 14 pt away from their ink at the top and bottom of the page; text tilted anticlockwise, and upright
 * text, gave 0 and exact boxes). Turning each box back by that angle about the bitmap's centre puts its centre within 0.3 pt of the ink at every angle measured (tests/suites/t_scan.py,
 * OCR-FRAME-01). The box of the word becomes the axis-aligned box of the turned rectangle. */
static void unturn_words(wlist *l, int w, int h)
{
    double a, ca, sa, cx = w * 0.5, cy = h * 0.5;
    int i, k;
    if (!l->has_angle || fabs(l->angle) < 0.001) return;
    a = l->angle * 3.14159265358979323846 / 180.0;
    ca = cos(a); sa = sin(a);
    for (i = 0; i < l->n; i++) {
        mk_ocr_word *wd = &l->w[i];
        float xs[4] = { wd->x0, wd->x1, wd->x0, wd->x1 }, ys[4] = { wd->y0, wd->y0, wd->y1, wd->y1 };
        float nx0 = 1e30f, ny0 = 1e30f, nx1 = -1e30f, ny1 = -1e30f;
        for (k = 0; k < 4; k++) {
            double dx = xs[k] - cx, dy = ys[k] - cy;
            float x = (float)(dx * ca - dy * sa + cx), y = (float)(dx * sa + dy * ca + cy);
            if (x < nx0) nx0 = x;
            if (x > nx1) nx1 = x;
            if (y < ny0) ny0 = y;
            if (y > ny1) ny1 = y;
        }
        wd->x0 = nx0; wd->y0 = ny0; wd->x1 = nx1; wd->y1 = ny1;
    }
}

/* One word cut into its characters from the ink. Everything here is in pixels of the bitmap in the page's own frame (after unturn_words).
 * Ink is a pixel darker than the midpoint between the paper and the darkest ink of the word's crop; the column profile counts ink rows per column. The word has m characters and so m - 1
 * cuts: each is placed by dynamic programming on (ink in the column) + (distance from where the character widths predict it), within about half a character of that prediction. A cut is
 * SURE when it lies in a gap (at most 10 % of the rows hold ink there) with ink on both sides, and, between two full-width letters (a Hangul syllable has gaps inside), within 15 % of a
 * letter's width of the prediction. The slice of a character is the span between its cuts, and its rows are the rows that hold ink in it. Specks and blur are ordinary: a speck makes a
 * column look inked (a cut moves a pixel, or stops being sure), blur fills a one-pixel gap (the cut stops being sure and the index widens it). Returns 1 when the word has boxes. */
static int both_full_of(const int *full, int i) { return full[i - 1] && full[i]; }

static int seg_word(const unsigned char *bgra, int W, int H, mk_ocr_word *wd)
{
    uint32_t cps[64];
    float wt[64], cum[65], tot = 0.0f;
    int m = 0, bx0, bx1, by0, by1, ww, hh, x, y, k, i, hist[256], bright = 0, dark = 0, thr, thrL, acc, ok = 0;
    int *col = NULL, *ps = NULL, *colL = NULL;
    int b[65];                                                          /* boundary columns, relative to bx0 */
    unsigned char sure[65];
    const char *p = wd->text;
    float est;
    while (*p && m < 64) cps[m++] = mk_utf8_next(&p);
    if (m < 2) return 0;                                               /* one character: the word's own box is its box */
    bx0 = (int)floorf(wd->x0) - 3; bx1 = (int)ceilf(wd->x1) + 3; by0 = (int)floorf(wd->y0); by1 = (int)ceilf(wd->y1);
    if (bx0 < 0) bx0 = 0;
    if (by0 < 0) by0 = 0;
    if (bx1 > W) bx1 = W;
    if (by1 > H) by1 = H;
    ww = bx1 - bx0; hh = by1 - by0;
    if (ww < 2 * m || hh < 6 || ww > 6000) return 0;
    memset(hist, 0, sizeof hist);
    for (y = by0; y < by1; y++) for (x = bx0; x < bx1; x++) hist[bgra[((size_t)y * (size_t)W + (size_t)x) * 4 + 1]]++;
    for (acc = 0, i = 0; i < 256; i++) { acc += hist[i]; if (acc >= ww * hh * 85 / 100) { bright = i; break; } }
    for (acc = 0, i = 0; i < 256; i++) { acc += hist[i]; if (acc >= ww * hh / 100 + 1) { dark = i; break; } }
    if (bright - dark < 60) return 0;                                  /* no ink to speak of */
    thr = bright - (bright - dark) / 2;
    thrL = bright - (bright - dark) / 5;                               /* the loose threshold also sees the thin arcs of an 0 or an 8 and the halo of blur: a column inside a glyph is never empty, a gap between two glyphs is */
    col = (int *)calloc((size_t)ww, sizeof *col);
    colL = (int *)calloc((size_t)ww, sizeof *colL);
    if (!col || !colL) { free(col); free(colL); return 0; }
    for (y = by0; y < by1; y++) for (x = bx0; x < bx1; x++) { int lum = bgra[((size_t)y * (size_t)W + (size_t)x) * 4 + 1]; if (lum < thr) col[x - bx0]++; if (lum < thrL) colL[x - bx0]++; }
    ps = (int *)calloc((size_t)ww + 1, sizeof *ps);
    if (!ps) goto done;
    for (x = 0; x < ww; x++) ps[x + 1] = ps[x] + col[x];                /* ink mass of a span of columns: prefix sums */
    for (k = 0; k < m; k++) { wt[k] = mk_ocr_width_class(cps[k]); tot += wt[k]; }
    cum[0] = 0.0f;
    for (k = 0; k < m; k++) cum[k + 1] = cum[k] + wt[k];
    /* the ends of the word: the engine's box, widened over ink that touches it (a stroke cut by the box) */
    b[0] = (int)floorf(wd->x0 - (float)bx0 + 0.5f); b[m] = (int)floorf(wd->x1 - (float)bx0 + 0.5f);
    for (i = 0; i < 3 && b[0] > 0 && col[b[0] - 1] > 0; i++) b[0]--;
    for (i = 0; i < 3 && b[m] < ww - 1 && col[b[m]] > 0; i++) b[m]++;
    if (b[0] < 0) b[0] = 0;
    if (b[m] > ww) b[m] = ww;
    if (b[m] - b[0] < 2 * m) goto done;
    est = (float)(b[m] - b[0]) / tot;                                  /* pixels per unit of width class */
    {
        enum { MAXC = 200 };
        int lo[65], n[65], c0, ncand;
        float cost[65][MAXC], best_prev;
        short from[65][MAXC];
        float pos[65];
        int full[64];
        for (k = 0; k < m; k++) full[k] = cps[k] >= 0x2E80u;
        for (i = 1; i < m; i++) {
            float cwl = wt[i - 1] * est, cwr = wt[i] * est, avg = 0.5f * (cwl + cwr);
            float r = (both_full_of(full, i) ? 0.55f * (cwl > cwr ? cwl : cwr) + 1.5f : 0.12f * (float)(b[m] - b[0]) + 0.8f * avg + 2.0f);
            int both_full = full[i - 1] && full[i], j;
            float wf = both_full ? 1.0f : 8.0f, wd2 = both_full ? 8.0f : 0.25f;
            if (r > 95.0f) r = 95.0f;
            pos[i] = (float)b[0] + cum[i] * est;
            c0 = (int)floorf(pos[i] - r); ncand = (int)ceilf(pos[i] + r) - c0 + 1;
            if (c0 < b[0] + i) { ncand -= (b[0] + i) - c0; c0 = b[0] + i; }
            if (c0 + ncand - 1 > b[m] - (m - i)) ncand = b[m] - (m - i) - c0 + 1;
            if (ncand < 1) { ncand = 1; c0 = b[0] + i; }
            if (ncand > MAXC) ncand = MAXC;
            lo[i] = c0; n[i] = ncand;
            for (j = 0; j < ncand; j++) {
                int c = c0 + j;
                float f = c >= 0 && c < ww ? (float)colL[c] / (float)hh : 1.0f, d = (c - pos[i]) / (1.5f * avg + 0.5f);
                int jj, found = 0;
                best_prev = 1e30f;
                cost[i][j] = wf * f + wd2 * d * d;
                from[i][j] = 0;
                if (i == 1) {
                    int need0 = (int)((wt[0] >= 0.5f ? 0.5f : 0.1f) * (float)hh);
                    if (ps[c < ww ? c : ww] - ps[b[0] < 0 ? 0 : b[0]] < need0) cost[i][j] += 1e5f;
                    continue;
                }
                for (jj = 0; jj < n[i - 1]; jj++) {
                    int cp = lo[i - 1] + jj;
                    float minw = 0.25f * cwr;
                    int need = (int)((wt[i - 1] >= 0.5f ? 0.5f : 0.1f) * (float)hh);      /* a character has ink: two cuts never share one gap */
                    if (minw < 2.0f) minw = 2.0f;
                    if ((float)(c - cp) < minw) continue;
                    if (ps[c < ww ? c : ww] - ps[cp] < need) continue;
                    if (cost[i - 1][jj] < best_prev) { best_prev = cost[i - 1][jj]; from[i][j] = (short)jj; found = 1; }
                }
                if (found) cost[i][j] += best_prev; else cost[i][j] += 1e6f;
            }
        }
        {
            int bj = 0, jj;
            float bc = 1e30f;
            for (jj = 0; jj < n[m - 1]; jj++) {
                int cl = lo[m - 1] + jj, needl = (int)((wt[m - 1] >= 0.5f ? 0.5f : 0.1f) * (float)hh);
                float cc = cost[m - 1][jj] + (ps[b[m] < ww ? b[m] : ww] - ps[cl] < needl ? 1e5f : 0.0f);
                if (cc < bc) { bc = cc; bj = jj; }
            }
            for (i = m - 1; i >= 1; i--) { b[i] = lo[i] + bj; bj = from[i][bj]; }
        }
        for (i = 1; i < m; i++) {                                                          /* a cut sits where the DP found it, often at the edge of a gap: put it in the middle of the gap */
            int c = b[i], l = c, r = c, lim = 8, loose = (float)colL[c] <= 0.05f * (float)hh;
            if (!loose && !((float)col[c] <= 0.10f * (float)hh)) continue;
            while (l > b[i - 1] + 1 && c - l < lim && (loose ? (float)colL[l - 1] <= 0.05f * (float)hh : (float)col[l - 1] <= 0.10f * (float)hh)) l--;
            while (r < b[i + 1] - 1 && r - c < lim && (loose ? (float)colL[r + 1] <= 0.05f * (float)hh : (float)col[r + 1] <= 0.10f * (float)hh)) r++;
            b[i] = (l + r + 1) / 2;
        }
        sure[0] = sure[m] = 2;
        for (i = 1; i < m; i++) {
            int c = b[i], q, lmax = 0, rmax = 0, both_full = full[i - 1] && full[i];
            for (q = b[i - 1]; q < c; q++) if (q >= 0 && col[q] > lmax) lmax = col[q];            /* ink in the character on each side (a narrow 1 may stand far from the cut) */
            for (q = c + 1; q < b[i + 1] && q < ww; q++) if (col[q] > rmax) rmax = col[q];
            int sides = (float)lmax >= 0.15f * (float)hh && (float)rmax >= 0.15f * (float)hh && (!both_full || fabsf((float)c - pos[i]) <= 0.15f * wt[i] * est);
            sure[i] = (unsigned char)(!sides ? 0 : (float)colL[c] <= 0.05f * (float)hh ? 2 : (float)col[c] <= 0.10f * (float)hh ? 1 : 0);    /* 2: a clean gap, 1: a valley that the loose profile fills (serifs, blur), 0: a guess */
        }
    }
    wd->cb = (float *)malloc((size_t)m * 4 * sizeof *wd->cb);
    wd->bsure = (unsigned char *)malloc((size_t)m + 1);
    if (!wd->cb || !wd->bsure) { free(wd->cb); free(wd->bsure); wd->cb = NULL; wd->bsure = NULL; goto done; }
    for (k = 0; k < m; k++) {
        int c0b = b[k], c1b = b[k + 1], ymin = hh, ymax = -1;
        for (x = c0b; x < c1b && x < ww; x++) {
            for (y = 0; y < hh; y++) if (bgra[((size_t)(by0 + y) * (size_t)W + (size_t)(bx0 + x)) * 4 + 1] < thr) { if (y < ymin) ymin = y; if (y > ymax) ymax = y; }
        }
        if (ymax < 0) { ymin = 0; ymax = hh - 1; }
        wd->cb[4 * k] = (float)(bx0 + c0b); wd->cb[4 * k + 1] = (float)(by0 + ymin); wd->cb[4 * k + 2] = (float)(bx0 + c1b); wd->cb[4 * k + 3] = (float)(by0 + ymax + 1);
    }
    for (k = 0; k <= m; k++) wd->bsure[k] = sure[k];
    wd->nch = m;
    ok = 1;
done:
    free(col); free(colL); free(ps);
    return ok;
}

/* ================================================================ the per-session cache and the page run */

typedef struct { int page; int generation; mk_ocr_word *w; int n; float pw, ph, cover; mk_ocr_stats st; } ocr_entry;
typedef struct { ocr_entry *e; int n, cap; } ocr_cache;

static void entry_free(ocr_entry *e)
{
    int i;
    for (i = 0; i < e->n; i++) mk_ocr_word_free(&e->w[i]);
    free(e->w);
    memset(e, 0, sizeof *e);
}

void mk_ocr_cache_free(mk_session *s)
{
    ocr_cache *c;
    int i;
    if (!s || !s->ocr) return;
    c = (ocr_cache *)s->ocr;
    for (i = 0; i < c->n; i++) entry_free(&c->e[i]);
    free(c->e); free(c);
    s->ocr = NULL;
}

void mk_ocr_forget(mk_session *s) { mk_ocr_cache_free(s); }

static ocr_entry *entry_find(mk_session *s, int page)
{
    ocr_cache *c = (ocr_cache *)s->ocr;
    int i;
    if (!c) return NULL;
    for (i = 0; i < c->n; i++) {
        if (c->e[i].generation != s->generation) {                         /* the document changed since: the pixels may be different */
            entry_free(&c->e[i]);
            c->e[i] = c->e[--c->n];
            i--;
            continue;
        }
        if (c->e[i].page == page) return &c->e[i];
    }
    return NULL;
}

int mk_ocr_have(mk_session *s, int page) { return s && entry_find(s, page) != NULL; }

int mk_ocr_pages(mk_session *s, int *pages, int max)
{
    ocr_cache *c;
    int i, n = 0;
    if (!s) return 0;
    entry_find(s, -1);                                                      /* drops the stale entries */
    c = (ocr_cache *)s->ocr;
    if (!c) return 0;
    for (i = 0; i < c->n; i++) { if (pages && n < max) pages[n] = c->e[i].page; n++; }
    return n;
}

mk_textpage *mk_ocr_cached_text(mk_session *s, int page, const mk_textpage *real)
{
    ocr_entry *e;
    if (!s || !(e = entry_find(s, page))) return NULL;
    return mk_text_from_ocr(e->w, e->n, page, real ? real->width : e->pw, real ? real->height : e->ph, real ? real->image_cover : e->cover);
}

static mk_status ocr_fail(mk_session *s, mk_status st, const char *code)
{
    return mk_fail(s, st, code, "%s", G.why[0] ? G.why : "the OCR engine failed");
}

mk_status mk_ocr_page(mk_session *s, int page, const mk_ocr_opts *o, mk_ocr_stats *stats)
{
    mk_ocr_stats st;
    ocr_cache *c;
    ocr_entry *e;
    mk_textpage *real = NULL;
    void *dl = NULL, *engine;
    unsigned char *px = NULL;
    int w = 0, h = 0, dpi, i, maxside;
    double t0 = mk_os_now_ms(), t1, t2;
    float zoom, ox, oy;
    char used[24];
    wlist wl;
    mk_status ms;
    const char *lang = o && o->lang && o->lang[0] ? o->lang : "ko";
    if (!s) return MK_E_ARG;
    if (stats) memset(stats, 0, sizeof *stats);
    memset(&st, 0, sizeof st);
    if (page < 0 || page >= mk_page_count(s)) return mk_fail(s, MK_E_ARG, "PAGE_RANGE", "page %d is outside the document (%d pages)", page + 1, mk_page_count(s));
    if ((e = entry_find(s, page)) != NULL && (!o || !o->force)) {
        if (stats) { *stats = e->st; stats->cached = 1; }
        return MK_OK;
    }
    G.why[0] = '\0';
    if (!ocr_ready()) return ocr_fail(s, MK_E_UNSUPPORTED, "OCR_UNAVAILABLE");
    engine = engine_for(lang, used, sizeof used);
    if (!engine) return ocr_fail(s, MK_E_UNSUPPORTED, "OCR_NO_LANGUAGE");

    if ((ms = mk_text_page(s, page, MK_TEXT_NO_ALT, &real)) != MK_OK) return ms;           /* page size and image cover */
    dpi = o && o->dpi > 0 ? o->dpi : 200;                                                  /* measured: 200 reads as well as 300 and 400 and takes 0.23 s a page (WP-2.5 notes) */
    maxside = (int)G.maxdim < 8000 ? (int)G.maxdim : 8000;
    {
        float longest = real->width > real->height ? real->width : real->height;
        if (longest * (float)dpi / 72.0f > (float)maxside) dpi = (int)((float)maxside * 72.0f / longest);
        {                                                                                   /* memory: the bitmap and the engine's copy of it, 4 bytes a pixel each; 24 million pixels is A3 at 280 dpi */
            double mp = (double)real->width * (double)real->height * (double)dpi * (double)dpi / (72.0 * 72.0);
            if (mp > 24.0e6) dpi = (int)((double)dpi * sqrt(24.0e6 / mp));
        }
        if (dpi < 50) dpi = 50;
    }
    zoom = (float)dpi / 72.0f;
    if ((ms = mk_page_display_list(s, page, &dl)) != MK_OK) { mk_text_free(real); return ms; }
    {
        fz_rect pb = fz_bound_display_list(s->ctx, (fz_display_list *)dl);
        fz_irect bb = fz_round_rect(fz_transform_rect(pb, fz_scale(zoom, zoom)));
        ox = (float)bb.x0; oy = (float)bb.y0;
    }
    ms = mk_render_list(s->ctx, dl, zoom, 0, (mk_rect){ 0, 0, 0, 0 }, &w, &h, &px, NULL);
    mk_display_list_free(s, dl);
    if (ms != MK_OK) { mk_text_free(real); return mk_fail(s, ms, "OCR_RENDER", "page %d could not be rendered for recognition", page + 1); }
    t1 = mk_os_now_ms();
    memset(&wl, 0, sizeof wl);
    if (recognise(engine, px, w, h, &wl) != 0) { free(px); mk_text_free(real); return ocr_fail(s, MK_E_INTERNAL, "OCR_FAILED"); }
    t2 = mk_os_now_ms();
    unturn_words(&wl, w, h);                                                                /* the engine's frame is the deskewed bitmap: back to the page's own */
    {                                                                                       /* a number the engine cut is one word, then every word is cut into characters from the pixels */
        int nj = 0;
        mk_ocr_word *jw = mk_ocr_join_numbers(wl.w, wl.n, &nj);
        if (!jw) { free(px); wl_free(&wl); mk_text_free(real); return mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory"); }
        for (i = 0; i < wl.n; i++) mk_ocr_word_free(&wl.w[i]);
        free(wl.w);
        wl.w = jw; wl.n = nj; wl.cap = nj;
    }
    for (i = 0; i < wl.n; i++) seg_word(px, w, h, &wl.w[i]);
    free(px);
    for (i = 0; i < wl.n; i++) {                                                           /* pixels of the bitmap to points of the page */
        int q;
        wl.w[i].x0 = (wl.w[i].x0 + ox) / zoom; wl.w[i].x1 = (wl.w[i].x1 + ox) / zoom;
        wl.w[i].y0 = (wl.w[i].y0 + oy) / zoom; wl.w[i].y1 = (wl.w[i].y1 + oy) / zoom;
        for (q = 0; q < wl.w[i].nch; q++) {
            wl.w[i].cb[4 * q] = (wl.w[i].cb[4 * q] + ox) / zoom; wl.w[i].cb[4 * q + 2] = (wl.w[i].cb[4 * q + 2] + ox) / zoom;
            wl.w[i].cb[4 * q + 1] = (wl.w[i].cb[4 * q + 1] + oy) / zoom; wl.w[i].cb[4 * q + 3] = (wl.w[i].cb[4 * q + 3] + oy) / zoom;
        }
    }
    st.words = wl.n; st.lines = wl.nlines; st.width_px = w; st.height_px = h; st.dpi = dpi; st.angle = wl.angle; st.has_angle = wl.has_angle;
    for (i = 0; i < wl.n; i++) st.chars += (int)strlen(wl.w[i].text);
    st.ms_render = t1 - t0; st.ms_ocr = t2 - t1; st.ms_total = t2 - t0;
    snprintf(st.lang, sizeof st.lang, "%s", used);

    c = (ocr_cache *)s->ocr;
    if (!c) { c = (ocr_cache *)calloc(1, sizeof *c); if (!c) { wl_free(&wl); mk_text_free(real); return mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory"); } s->ocr = c; }
    if ((e = entry_find(s, page)) != NULL) { entry_free(e); }
    else {
        if (c->n == c->cap) {
            int nc = c->cap ? c->cap * 2 : 8;
            ocr_entry *ne = (ocr_entry *)realloc(c->e, (size_t)nc * sizeof *ne);
            if (!ne) { wl_free(&wl); mk_text_free(real); return mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory"); }
            c->e = ne; c->cap = nc;
        }
        e = &c->e[c->n++];
    }
    memset(e, 0, sizeof *e);
    e->page = page; e->generation = s->generation; e->w = wl.w; e->n = wl.n; e->pw = real->width; e->ph = real->height; e->cover = real->image_cover; e->st = st;
    mk_text_free(real);
    if (stats) *stats = st;
    return MK_OK;
}

/* The words of a cached page for the CLI: the caller gets the cache's own array (valid until the next change of the document). */
int mk_ocr_words(mk_session *s, int page, const mk_ocr_word **w)
{
    ocr_entry *e = s ? entry_find(s, page) : NULL;
    if (!e) { if (w) *w = NULL; return 0; }
    if (w) *w = e->w;
    return e->n;
}

int mk_ocr_char_boxes(mk_session *s, int page, const mk_quad *q, int nq, float **out)
{
    ocr_entry *e = s ? entry_find(s, page) : NULL;
    int i, k, j, n = 0, cap = 0;
    float *a = NULL;
    *out = NULL;
    if (!e) return 0;
    for (i = 0; i < e->n; i++) {
        const mk_ocr_word *wd = &e->w[i];
        for (k = 0; k < wd->nch; k++) {
            float cx = 0.5f * (wd->cb[4 * k] + wd->cb[4 * k + 2]), cy = 0.5f * (wd->cb[4 * k + 1] + wd->cb[4 * k + 3]);
            if (wd->bsure[k] == 0 || wd->bsure[k + 1] == 0) continue;          /* a character that touches a guess is covered by a wide margin instead; the verifier checks the ones that the pixels placed */
            for (j = 0; j < nq; j++) {
                const float *f = &q[j].ulx;
                float x0 = f[0], x1 = f[0], y0 = f[1], y1 = f[1];
                int t;
                for (t = 2; t < 8; t += 2) { if (f[t] < x0) x0 = f[t]; if (f[t] > x1) x1 = f[t]; if (f[t + 1] < y0) y0 = f[t + 1]; if (f[t + 1] > y1) y1 = f[t + 1]; }
                if (cx >= x0 && cx <= x1 && cy >= y0 && cy <= y1) {
                    if (n == cap) {
                        float *na = (float *)realloc(a, (size_t)(cap ? cap * 2 : 32) * 4 * sizeof *a);
                        if (!na) { free(a); return -1; }
                        a = na; cap = cap ? cap * 2 : 32;
                    }
                    memcpy(&a[4 * n], &wd->cb[4 * k], 4 * sizeof *a);
                    n++;
                    break;
                }
            }
        }
    }
    *out = a;
    return n;
}

int mk_ocr_prepare_scanned(mk_session *s, const int *pages, int n, const mk_ocr_opts *o, mk_json_out *report, mk_json_out *warn, mk_progress *p)
{
    int i, done = 0, np = mk_page_count(s), cnt = pages ? n : np;
    for (i = 0; i < cnt; i++) {
        int pg = pages ? pages[i] : i;
        mk_textpage *t = NULL;
        mk_ocr_stats st;
        mk_status ms;
        int scan;
        if (p && p->abort) return -1;
        if (mk_text_page(s, pg, MK_TEXT_NO_ALT, &t) != MK_OK) continue;
        scan = t->scanned;
        mk_text_free(t);
        if (!scan) continue;
        ms = mk_ocr_page(s, pg, o, &st);
        if (ms != MK_OK) {
            const char *err = mk_last_error(s), *msg = strstr(err, ": ");
            char code[32];
            size_t k = msg ? (size_t)(msg - err) : 0;
            if (k == 0 || k >= sizeof code) { snprintf(code, sizeof code, "OCR_FAILED"); msg = NULL; }
            else { memcpy(code, err, k); code[k] = '\0'; }
            if (warn) {
                mk_json_begin_object(warn);
                mk_json_kstr(warn, "code", code);
                mk_json_kint(warn, "page", pg + 1);
                mk_json_kstr(warn, "message", msg ? msg + 2 : err);
                mk_json_end_object(warn);
            }
            continue;
        }
        done++;
        if (report) {
            mk_json_begin_object(report);
            mk_json_kint(report, "page", pg + 1);
            mk_json_kstr(report, "lang", st.lang);
            mk_json_kint(report, "dpi", st.dpi);
            mk_json_kint(report, "words", st.words);
            mk_json_kint(report, "lines", st.lines);
            mk_json_kint(report, "chars", st.chars);
            mk_json_kbool(report, "cached", st.cached);
            mk_json_knum(report, "ms_render", floor(st.ms_render * 10.0 + 0.5) / 10.0);
            mk_json_knum(report, "ms_ocr", floor(st.ms_ocr * 10.0 + 0.5) / 10.0);
            mk_json_end_object(report);
        }
    }
    return done;
}

int mk_ocr_test_put(mk_session *s, int page, const mk_ocr_word *w, int n)
{
    ocr_cache *c;
    ocr_entry *e;
    int i;
    mk_textpage *real = NULL;
    if (!s || mk_text_page(s, page, MK_TEXT_NO_ALT, &real) != MK_OK) return -1;
    c = (ocr_cache *)s->ocr;
    if (!c) { c = (ocr_cache *)calloc(1, sizeof *c); if (!c) { mk_text_free(real); return -1; } s->ocr = c; }
    if ((e = entry_find(s, page)) != NULL) entry_free(e);
    else {
        if (c->n == c->cap) {
            int nc = c->cap ? c->cap * 2 : 8;
            ocr_entry *ne = (ocr_entry *)realloc(c->e, (size_t)nc * sizeof *ne);
            if (!ne) { mk_text_free(real); return -1; }
            c->e = ne; c->cap = nc;
        }
        e = &c->e[c->n++];
    }
    memset(e, 0, sizeof *e);
    e->w = (mk_ocr_word *)calloc((size_t)(n > 0 ? n : 1), sizeof *e->w);
    if (!e->w) { c->n--; mk_text_free(real); return -1; }
    for (i = 0; i < n; i++) {
        if (mk_ocr_word_clone(&e->w[i], &w[i]) != 0) { e->n = i; entry_free(e); c->n--; mk_text_free(real); return -1; }
    }
    e->n = n; e->page = page; e->generation = s->generation; e->pw = real->width; e->ph = real->height; e->cover = real->image_cover;
    mk_text_free(real);
    return 0;
}
