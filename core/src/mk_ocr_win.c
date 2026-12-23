/* mk_ocr_win.c: the text recognition of Windows (Windows.Media.Ocr; design 5.4.5, WP-2.5), the second reader of a scanned page. Since 1.1 the built-in engine (mk_tess.cpp) reads every page;
 * where the PC also has this one, with a recogniser for the language, it reads the same picture and what either of them finds is listed.
 *
 * How it reaches Windows. The module is an operating-system component (offline, no installer; which recognisers there are depends on the PC). The exe
 * has no static dependency on it: combase.dll is loaded at run time from System32 (LoadLibraryExW, LOAD_LIBRARY_SEARCH_SYSTEM32), and the
 * activation functions are taken from it with GetProcAddress. The toolchain's headers have no windows.media.ocr.h, so every interface is called
 * by its vtable slot. The slots and the IIDs below were read from the metadata, not guessed: tools of the work package parse
 * C:\Windows\System32\WinMetadata\Windows.Media.winmd (IOcrEngineStatics: get_MaxImageDimension 6, get_AvailableRecognizerLanguages 7,
 * IsLanguageSupported 8, TryCreateFromLanguage 9, TryCreateFromUserProfileLanguages 10; IOcrEngine: RecognizeAsync 6; IOcrResult: get_Lines 6;
 * IOcrLine: get_Words 6; IOcrWord: get_BoundingRect 6, get_Text 7; slots 0 to 5 are IUnknown and IInspectable). The asynchronous result is
 * fetched by polling IAsyncInfo::get_Status and calling GetResults (slot 8) on the returned pointer, which needs no parameterised-interface IID.
 *
 * Threads. Any thread may call; one call runs at a time (g_lock). The calling thread enters the multi-threaded apartment (RoInitialize). The objects that are kept from call to call
 * (the statics, the languages, the engines) are agile, so another thread may use them. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <windows.h>

#include "mk_ocr_read.h"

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

/* Enters the multi-threaded apartment on this thread. A worker thread leaves it when it ends (Windows counts it and cleans up). A thread that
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

static int wl_add(mk_ocr_wlist *l, char *text, float x, float y, float w, float h, int line)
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

void mk_ocr_wlist_free(mk_ocr_wlist *l)
{
    int i;
    for (i = 0; i < l->n; i++) mk_ocr_word_free(&l->w[i]);
    free(l->w);
    memset(l, 0, sizeof *l);
}

/* 0 on success; the words are in pixels of the bitmap. On failure `why` says what, and nothing is left in out. */
static int recognise(void *engine, const unsigned char *grey, int w, int h, const volatile long *stop, mk_ocr_wlist *out)
{
    void *hs = NULL, *fact = NULL, *sb = NULL, *buf = NULL, *mem = NULL, *ref = NULL, *acc = NULL, *clo1 = NULL, *clo2 = NULL;
    void *op = NULL, *info = NULL, *res = NULL, *lines = NULL;
    HRESULT hr;
    int rc = -1, x, y;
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
    for (y = 0; y < h; y++) {
        const unsigned char *g = grey + (size_t)y * (size_t)w;
        unsigned char *q = dst + (size_t)pd.start + (size_t)y * (size_t)pd.stride;
        for (x = 0; x < w; x++, q += 4) { q[0] = q[1] = q[2] = g[x]; q[3] = 255; }
    }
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
        if (stop && *stop) { why("stopped"); CALL(HRESULT (WINAPI *)(void *), info, 9)(info); goto done; }                      /* IAsyncInfo.Cancel */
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
    if (rc != 0) mk_ocr_wlist_free(out);
    return rc;
}

/* ================================================================ the module's functions */

static SRWLOCK g_lock = SRWLOCK_INIT;

int mk_ocr_win_probe(char *languages, size_t cap, int *maxdim, char *whytext, size_t whycap)
{
    int ok;
    AcquireSRWLockExclusive(&g_lock);
    ok = ocr_ready();
    if (languages && cap) snprintf(languages, cap, "%s", ok ? G.langs : "");
    if (maxdim) *maxdim = ok ? (int)G.maxdim : 0;
    if (whytext && whycap) snprintf(whytext, whycap, "%s", ok ? "" : G.why);
    ReleaseSRWLockExclusive(&g_lock);
    return ok;
}

int mk_ocr_win_read(const char *lang, const unsigned char *grey, int w, int h, const volatile long *stop, mk_ocr_wlist *out, char *used, size_t usedcap, char *code, size_t codecap, char *whytext, size_t whycap)
{
    int rc = -1;
    void *engine;
    memset(out, 0, sizeof *out);
    AcquireSRWLockExclusive(&g_lock);
    if (stop && *stop) { ReleaseSRWLockExclusive(&g_lock); snprintf(code, codecap, "CANCELLED"); snprintf(whytext, whycap, "stopped"); return -1; }
    if (G.state != -1) G.why[0] = '\0';                                       /* after a failure to start, why keeps the reason */
    if (!ocr_ready()) snprintf(code, codecap, "OCR_UNAVAILABLE");
    else if (!(engine = engine_for(lang, used, usedcap))) snprintf(code, codecap, "OCR_NO_LANGUAGE");
    else if (w > (int)G.maxdim || h > (int)G.maxdim) { snprintf(code, codecap, "OCR_FAILED"); why("the picture of %d x %d is larger than the engine takes (%u)", w, h, G.maxdim); }
    else if ((rc = recognise(engine, grey, w, h, stop, out)) != 0) snprintf(code, codecap, "OCR_FAILED");
    if (rc != 0) snprintf(whytext, whycap, "%s", G.why[0] ? G.why : "the OCR engine failed");
    ReleaseSRWLockExclusive(&g_lock);
    return rc;
}
