/* mk_session.c: context, locks, open, password, journal wrapper, error model (design 4.4).
 *
 * Open reads the whole file once through the OS shim and closes it, so the file can be renamed, replaced or locked by
 * another program while the document is open (design 4.3, T-IO-03); MuPDF only ever sees the memory buffer, which is
 * also why Korean and 300-character paths cost it nothing. Every opened PDF has its journal on; every mutating core
 * function goes through mk_run_op() so that undo works (appendix B1). */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mupdf/fitz/version.h"

#include "mk_priv.h"
#include "mk_ocr.h"

extern fz_document_handler pdf_document_handler;           /* defined in MuPDF's pdf-xref.c, not in a public header */

const char *mk_version(void)
{
    return "meok " MK_VERSION_STR " (mupdf " FZ_VERSION ")";
}

const char *mk_mupdf_version(void)
{
    return FZ_VERSION;
}

/* ---------------------------------------------------------------- global state and errors */

static char        g_data_dir[1024];
static int         g_no_data_dir;          /* WP-4.8 (R22): profile-less runs pass "" so backups never fall back into %LOCALAPPDATA%\Meok */
static int         g_inited;
static _Thread_local char g_open_err[640];

const char *mk_global_data_dir(void)
{
    if (g_no_data_dir) return "";
    if (!g_data_dir[0]) mk_os_local_data_dir(g_data_dir, sizeof g_data_dir);
    return g_data_dir;
}

mk_status mk_global_init(const char *data_dir_utf8)
{
    if (data_dir_utf8) {
        if (!data_dir_utf8[0]) {
            g_no_data_dir = 1;
            g_data_dir[0] = '\0';
        } else {
            if (strlen(data_dir_utf8) >= sizeof g_data_dir) return mk_fail(NULL, MK_E_ARG, "PATH_TOO_LONG", "data directory path is too long");
            g_no_data_dir = 0;
            strcpy(g_data_dir, data_dir_utf8);
        }
    }
    if (!g_inited) {
        mk_os_locks_init();
        g_inited = 1;
    }
    return MK_OK;
}

void mk_global_shutdown(void) { g_inited = 0; }

mk_status mk_fail(mk_session *s, mk_status st, const char *code, const char *fmt, ...)
{
    char *dst = s ? s->err : g_open_err;
    size_t cap = s ? sizeof s->err : sizeof g_open_err, k;
    va_list ap;
    k = (size_t)snprintf(dst, cap, "%s: ", code);
    if (k >= cap) return st;
    va_start(ap, fmt);
    vsnprintf(dst + k, cap - k, fmt, ap);
    va_end(ap);
    return st;
}

mk_status mk_fail_fz(mk_session *s, fz_context *ctx, mk_status st, const char *code, const char *what)
{
    const char *m = ctx ? fz_caught_message(ctx) : "";
    if (mk_stopped()) return mk_fail(s, MK_E_CANCELLED, "CANCELLED", "stopped");       /* 1.0.3: another thread stopped this read: the file has no fault */
    if (m && strstr(m, "brotli compression not enabled")) {                 /* WP-2.7 (C48): a valid PDF 2.0 file with a compression this build cannot read is not a damaged file */
        code = "COMPRESSION_UNSUPPORTED";
        what = "The file uses Brotli compression (PDF 2.0), which this version cannot read. The file is not damaged";
    }
    return mk_fail(s, st, code, "%s%s%s%s", what, m && m[0] ? " (mupdf: " : "", m && m[0] ? m : "", m && m[0] ? ")" : "");
}

const char *mk_last_error(mk_session *s) { return s ? s->err : g_open_err; }

/* Design 6.9 Korean texts for codes the shell must show; English is the text after the code in mk_last_error(). */
const char *mk_error_text_ko(const char *code)
{
    if (code && strcmp(code, "DAMAGED_SOURCE") == 0)
        return "\xec\x9b\x90\xeb\xb3\xb8 \xed\x8c\x8c\xec\x9d\xbc\xec\x9d\xb4 \xec\x86\x90\xec\x83\x81\xeb\x90\x98\xec\x96\xb4 \xec\x9d\xbc\xeb\xb6\x80\xeb\xa7\x8c \xec\x9d\xbd\xec\x97\x88\xea\xb8\xb0 \xeb\x95\x8c\xeb\xac\xb8\xec\x97\x90 \xeb\x8d\xae\xec\x96\xb4\xec\x93\xb8 \xec\x88\x98 \xec\x97\x86\xec\x8a\xb5\xeb\x8b\x88\xeb\x8b\xa4. "
               "\xec\x9b\x90\xeb\xb3\xb8\xec\x9d\x80 \xea\xb7\xb8\xeb\x8c\x80\xeb\xa1\x9c \xeb\x91\x90\xea\xb3\xa0 \xec\x83\x88 \xed\x8c\x8c\xec\x9d\xbc\xeb\xa1\x9c \xec\xa0\x80\xec\x9e\xa5\xed\x95\x98\xec\x84\xb8\xec\x9a\x94.";
    if (code && strcmp(code, "CHANGED_ON_DISK") == 0)
        return "\xec\x97\xb4\xec\x96\xb4 \xeb\x91\x90\xeb\x8a\x94 \xec\x82\xac\xec\x9d\xb4\xec\x97\x90 \xeb\x8b\xa4\xeb\xa5\xb8 \xed\x94\x84\xeb\xa1\x9c\xea\xb7\xb8\xeb\x9e\xa8\xec\x9d\xb4 \xec\x9d\xb4 \xed\x8c\x8c\xec\x9d\xbc\xec\x9d\x84 \xeb\xb0\x94\xea\xbf\xa8\xea\xb8\xb0 \xeb\x95\x8c\xeb\xac\xb8\xec\x97\x90 \xeb\x8d\xae\xec\x96\xb4\xec\x93\xb0\xec\xa7\x80 \xec\x95\x8a\xec\x95\x98\xec\x8a\xb5\xeb\x8b\x88\xeb\x8b\xa4. \xeb\xb0\x94\xeb\x80\x90 \xeb\x82\xb4\xec\x9a\xa9\xec\x9d\x84 \xec\x9e\x83\xec\xa7\x80 \xec\x95\x8a\xeb\x8f\x84\xeb\xa1\x9d \xeb\x8b\xa4\xeb\xa5\xb8 \xec\x9d\xb4\xeb\xa6\x84\xec\x9c\xbc\xeb\xa1\x9c \xec\xa0\x80\xec\x9e\xa5\xed\x95\x98\xec\x84\xb8\xec\x9a\x94.";
    if (code && strcmp(code, "TEMP_LOCKED") == 0)
        return "\xeb\x8b\xa4\xeb\xa5\xb8 \xed\x94\x84\xeb\xa1\x9c\xea\xb7\xb8\xeb\x9e\xa8(\xeb\xb0\x94\xec\x9d\xb4\xeb\x9f\xac\xec\x8a\xa4 \xea\xb2\x80\xec\x82\xac \xeb\x93\xb1)\xec\x9d\xb4 \xec\xa0\x80\xec\x9e\xa5 \xec\xa4\x91\xec\x9d\xb8 \xec\x9e\x84\xec\x8b\x9c \xed\x8c\x8c\xec\x9d\xbc\xec\x9d\x84 \xeb\xb6\x99\xec\x9e\xa1\xea\xb3\xa0 \xec\x9e\x88\xec\x96\xb4 \xec\xa0\x80\xec\x9e\xa5\xed\x95\x98\xec\xa7\x80 \xeb\xaa\xbb\xed\x96\x88\xec\x8a\xb5\xeb\x8b\x88\xeb\x8b\xa4. \xec\x9b\x90\xeb\xb3\xb8\xec\x9d\x80 \xea\xb7\xb8\xeb\x8c\x80\xeb\xa1\x9c\xec\x9e\x85\xeb\x8b\x88\xeb\x8b\xa4. \xec\x9e\xa0\xec\x8b\x9c \xeb\x92\xa4 \xeb\x8b\xa4\xec\x8b\x9c \xec\xa0\x80\xec\x9e\xa5\xed\x95\x98\xec\x84\xb8\xec\x9a\x94.";
    if (code && strcmp(code, "REPLACE_FAILED") == 0)
        return "\xec\xa0\x80\xec\x9e\xa5\xed\x95\x98\xeb\x8a\x94 \xec\xa4\x91\xec\x97\x90 \xec\x9b\x90\xeb\x9e\x98 \xed\x8c\x8c\xec\x9d\xbc\xec\x9d\xb4 \xec\x97\x86\xec\x96\xb4\xec\xa1\x8c\xea\xb1\xb0\xeb\x82\x98 \xeb\xb0\x94\xeb\x80\x8c\xec\x97\x88\xec\x8a\xb5\xeb\x8b\x88\xeb\x8b\xa4. \xec\x83\x88 \xeb\x82\xb4\xec\x9a\xa9\xec\x9d\x80 \xea\xb0\x99\xec\x9d\x80 \xed\x8f\xb4\xeb\x8d\x94\xec\x97\x90 .kept \xed\x8c\x8c\xec\x9d\xbc\xeb\xa1\x9c \xeb\x82\xa8\xea\xb2\xa8 \xeb\x91\x90\xec\x97\x88\xea\xb3\xa0, \xeb\xb0\xb1\xec\x97\x85\xec\x9d\x84 \xec\xbc\x9c \xeb\x91\x90\xec\x97\x88\xeb\x8b\xa4\xeb\xa9\xb4 \xec\x9d\xb4\xec\xa0\x84 \xeb\x82\xb4\xec\x9a\xa9\xec\x9d\x80 \xeb\xb0\xb1\xec\x97\x85 \xed\x8f\xb4\xeb\x8d\x94\xec\x97\x90 \xec\x9e\x88\xec\x8a\xb5\xeb\x8b\x88\xeb\x8b\xa4. \xeb\x91\x90 \xed\x8c\x8c\xec\x9d\xbc\xec\x9d\x84 \xec\x97\xb4\xec\x96\xb4 \xed\x99\x95\xec\x9d\xb8\xed\x95\x98\xec\x84\xb8\xec\x9a\x94.";
    if (code && strcmp(code, "FONT_LOADER_UNAVAILABLE") == 0)       /* design 6.9, "Font loader failed" */
        return "Windows \xea\xb8\x80\xea\xbc\xb4\xec\x9d\x84 \xec\x9d\xbd\xec\xa7\x80 \xeb\xaa\xbb\xed\x96\x88\xec\x8a\xb5\xeb\x8b\x88\xeb\x8b\xa4. \xed\x95\x9c\xea\xb8\x80 \xea\xb2\x80\xec\x83\x89\xea\xb3\xbc \xea\xb0\x80\xeb\xa6\xbc\xec\x9d\xb4 \xec\xa0\x95\xed\x99\x95\xed\x95\x98\xec\xa7\x80 \xec\x95\x8a\xec\x9d\x84 \xec\x88\x98 \xec\x9e\x88\xec\x96\xb4 \xec\x9e\x91\xec\x97\x85\xec\x9d\x84 \xeb\xa9\x88\xec\xb7\x84\xec\x8a\xb5\xeb\x8b\x88\xeb\x8b\xa4.";
    if (code && strcmp(code, "EDIT_INVISIBLE") == 0)       /* design 5.7.1 */
        return "\xec\x8a\xa4\xec\xba\x94\x20\xeb\xac\xb8\xec\x84\x9c\xec\x9d\x98\x20\xea\xb8\x80\xec\x9e\x90\xeb\x8a\x94\x20\xea\xb7\xb8\xeb\xa6\xbc\xec\x9e\x85\xeb\x8b\x88\xeb\x8b\xa4\x2e\x20\xea\xb3\xa0\xec\xb9\xa0\x20\xec\x88\x98\x20\xec\x97\x86\xec\x8a\xb5\xeb\x8b\x88\xeb\x8b\xa4\x2e";
    if (code && strcmp(code, "EDIT_VERTICAL") == 0)       /* design 5.7.1 */
        return "\xec\x84\xb8\xeb\xa1\x9c\xec\x93\xb0\xea\xb8\xb0\x20\xea\xb8\x80\xec\x9e\x90\xeb\x8a\x94\x20\xec\x95\x84\xec\xa7\x81\x20\xea\xb3\xa0\xec\xb9\xa0\x20\xec\x88\x98\x20\xec\x97\x86\xec\x8a\xb5\xeb\x8b\x88\xeb\x8b\xa4\x2e";
    if (code && strcmp(code, "EDIT_NOT_PERMITTED") == 0)       /* design 6.9, "Editing restricted" (WP-2.9: replaces the sentence of 5.7.1, which ended "입력하세요") */
        return "\xec\x9d\xb4\x20\xeb\xac\xb8\xec\x84\x9c\xeb\x8a\x94\x20\xed\x8e\xb8\xec\xa7\x91\xec\x9d\xb4\x20\xec\xa0\x9c\xed\x95\x9c\xeb\x90\x98\xec\x96\xb4\x20\xec\x9e\x88\xec\x8a\xb5\xeb\x8b\x88\xeb\x8b\xa4\x2e\x20\xec\x86\x8c\xec\x9c\xa0\xec\x9e\x90\x20\xec\x95\x94\xed\x98\xb8\xeb\xa5\xbc\x20\xec\x9e\x85\xeb\xa0\xa5\xed\x95\x98\xeb\xa9\xb4\x20\xed\x8e\xb8\xec\xa7\x91\xed\x95\xa0\x20\xec\x88\x98\x20\xec\x9e\x88\xec\x8a\xb5\xeb\x8b\x88\xeb\x8b\xa4\x2e";
    if (code && strcmp(code, "SOURCE_RESTRICTED") == 0)       /* WP-2.9 (C85) */
        return "\xec\x9d\xb4\x20\xed\x8c\x8c\xec\x9d\xbc\xec\x9d\x80\x20\xed\x8e\xb8\xec\xa7\x91\xec\x9d\xb4\x20\xec\xa0\x9c\xed\x95\x9c\xeb\x90\x98\xec\x96\xb4\x20\xec\x9e\x88\xec\x96\xb4\x20\xeb\x8b\xa4\xeb\xa5\xb8\x20\xeb\xac\xb8\xec\x84\x9c\xec\x97\x90\x20\xeb\x84\xa3\xec\x9d\x84\x20\xec\x88\x98\x20\xec\x97\x86\xec\x8a\xb5\xeb\x8b\x88\xeb\x8b\xa4\x2e\x20\xec\x86\x8c\xec\x9c\xa0\xec\x9e\x90\x20\xec\x95\x94\xed\x98\xb8\xeb\xa1\x9c\x20\xec\xa0\x9c\xed\x95\x9c\xec\x9d\x84\x20\xed\x91\xbc\x20\xeb\x92\xa4\x20\xeb\x84\xa3\xec\x9c\xbc\xec\x84\xb8\xec\x9a\x94\x2e";
    if (code && strcmp(code, "EDIT_SELFCHECK") == 0)       /* design 5.7.1 */
        return "\xea\xb3\xa0\xec\xb9\x98\xec\xa7\x80\x20\xeb\xaa\xbb\xed\x96\x88\xec\x8a\xb5\xeb\x8b\x88\xeb\x8b\xa4\x3a\x20\xec\xa3\xbc\xeb\xb3\x80\x20\xea\xb8\x80\xec\x9e\x90\xea\xb0\x80\x20\xeb\x8b\xac\xeb\x9d\xbc\xec\xa7\x88\x20\xec\x88\x98\x20\xec\x9e\x88\xec\x96\xb4\x20\xec\xb7\xa8\xec\x86\x8c\xed\x96\x88\xec\x8a\xb5\xeb\x8b\x88\xeb\x8b\xa4\x2e";
    if (code && strcmp(code, "EDIT_GLYPH_MISSING") == 0)       /* design 5.7.1 */
        return "\xec\x9d\xb4\x20\xea\xb8\x80\xec\x9e\x90\xeb\xa5\xbc\x20\xed\x91\x9c\xec\x8b\x9c\xed\x95\xa0\x20\xea\xb8\x80\xea\xbc\xb4\xec\x9d\xb4\x20\xec\x97\x86\xec\x8a\xb5\xeb\x8b\x88\xeb\x8b\xa4\x2e";
    if (code && strcmp(code, "RUN_OVERFLOW") == 0)       /* design 5.7.1 */
        return "\xeb\x84\x98\xec\xb9\xa8\x3a\x20\xec\x98\xa4\xeb\xa5\xb8\xec\xaa\xbd\x20\xea\xb8\x80\xec\x9e\x90\xec\x99\x80\x20\xea\xb2\xb9\xec\xb9\xa9\xeb\x8b\x88\xeb\x8b\xa4\x2e";
    {                                                                                          /* 1.2, the folder search (mk_index.h) */
        static const char *const ix[][2] = {
            { "INDEX_NONE", "아직 색인이 없습니다. 찾을 폴더를 먼저 추가하세요." },
            { "INDEX_BUSY", "다른 Meok이 색인을 고치고 있습니다. 잠시 뒤에 다시 하세요." },
            { "INDEX_FOREIGN", "다른 PC나 다른 사용자가 만든 색인이라 여기서는 열 수 없습니다. 지우고 새로 만드세요." },
            { "INDEX_DAMAGED", "색인이 손상되었습니다. 지우고 새로 만드세요. PDF 파일에는 영향이 없습니다." },
            { "INDEX_NEWER", "더 새로운 Meok이 만든 색인입니다. Meok을 업데이트하세요." },
            { "INDEX_KEY", "Windows가 색인의 암호화 키를 보호하지 못해 색인을 만들지 않았습니다." },
            { "INDEX_NO_FOLDER", "색인에 없는 폴더입니다." },
            { "INDEX_WRITE", "색인을 쓸 수 없습니다. 디스크에 남은 공간이 있는지 확인하세요." },
            { "NO_WORKER", "파일을 읽는 프로그램을 시작하지 못했습니다. 보안 프로그램이 막았는지 확인하세요." },
            { "QUERY_EMPTY", "찾을 말을 입력하세요." },
            { "QUERY_LONG", "찾을 말이 너무 많습니다. 줄여서 다시 찾으세요." } };
        size_t i;
        for (i = 0; code && i < sizeof ix / sizeof ix[0]; i++) if (strcmp(code, ix[i][0]) == 0) return ix[i][1];
    }
    return NULL;
}

/* ---------------------------------------------------------------- contexts */

/* 1.0.3: an engine error outside every fz_try. fz_throw() then prints one last message and ends the program with exit(1): in the window that takes unsaved work with it, without
 * a word. A guard is the place to go back to instead. The message is the only hook that MuPDF gives (source/fitz/error.c, throw()); no engine lock is held there, and the error
 * stack of the context is at its base, so the context can be used again. */
typedef struct guard { fz_jmp_buf buf; struct guard *outer; int saving; } guard;
static _Thread_local guard *t_guard;

int mk_guarded(void (*fn)(void *arg), void *arg)
{
    guard g;
    g.outer = t_guard;
    g.saving = mk_saving_here();
    t_guard = &g;
    if (fz_setjmp(g.buf)) { mk_saving_add(g.saving - mk_saving_here()); return 1; }     /* on_mupdf_message() put t_guard back */
    fn(arg);
    t_guard = g.outer;
    return 0;
}

static void on_mupdf_message(void *user, const char *message)
{
    mk_diag *d = (mk_diag *)user;
    if (t_guard && strcmp(message, "aborting process from uncaught error!") == 0) {
        guard *g = t_guard;
        t_guard = g->outer;
        fz_longjmp(g->buf, 1);
    }
    if (!d) return;
    d->total++;
    if (d->n < (int)(sizeof d->msg / sizeof d->msg[0])) snprintf(d->msg[d->n++], sizeof d->msg[0], "%s", message);
}

fz_context *mk_new_context(int with_locks, mk_diag *diag)
{
    static fz_locks_context locks;
    fz_context *ctx;
    mk_global_init(NULL);
    locks.user = NULL;
    locks.lock = mk_os_lock_cb;
    locks.unlock = mk_os_unlock_cb;
    _Static_assert(FZ_LOCK_MAX <= MK_OS_NLOCKS, "raise MK_OS_NLOCKS");
    ctx = fz_new_context(NULL, with_locks ? &locks : NULL, MK_STORE_LIMIT);
    if (ctx) {
        int ok = 1;
        fz_set_warning_callback(ctx, on_mupdf_message, diag);
        fz_set_error_callback(ctx, on_mupdf_message, diag);
        fz_set_user_context(ctx, diag);                  /* the font hooks find their per-session notes here (mk_fonts.c) */
        mk_fonts_install(ctx, diag);                     /* design 5.1: in every context, before any document is opened */
        fz_try(ctx) fz_register_document_handler(ctx, &pdf_document_handler);
        fz_catch(ctx) ok = 0;
        if (!ok) { fz_drop_context(ctx); ctx = NULL; }
    }
    return ctx;
}

void *mk_context_clone(mk_session *s) { return s && s->ctx ? fz_clone_context(s->ctx) : NULL; }
void mk_context_free(void *fz_ctx_clone) { if (fz_ctx_clone) fz_drop_context((fz_context *)fz_ctx_clone); }
void mk_free(void *p) { free(p); }

/* ---------------------------------------------------------------- open */

static int has_pdf_header(const unsigned char *b, size_t n)
{
    size_t i, lim = n < 1024 ? n : 1024;
    for (i = 0; i + 5 <= lim; i++) if (memcmp(b + i, "%PDF-", 5) == 0) return 1;
    return 0;
}

/* The same for a file read in place: the first 1024 bytes (stream mode, WP-2.4). */
static int file_has_pdf_header(const char *path_utf8)
{
    unsigned char head[1024];
    unsigned long long size = 0;
    size_t got = 0;
    mk_oserr e;
    void *h = mk_os_file_open_shared(path_utf8, &size, &e);
    int ok;
    if (!h) return 0;
    ok = mk_os_file_read_at(h, 0, head, sizeof head, &got, &e) == 0 && has_pdf_header(head, got);
    mk_os_file_close(h);
    return ok;
}

fz_font *mk_system_font(fz_context *ctx, mk_session *s, const char *name, int bold, int italic)
{
    fz_font *f;
    int i, room = (int)(sizeof s->sys_font / sizeof s->sys_font[0]);
    for (i = 0; i < room; i++)
        if (s->sys_font[i].font && s->sys_font[i].bold == bold && s->sys_font[i].italic == italic && !strcmp(s->sys_font[i].name, name)) return fz_keep_font(ctx, s->sys_font[i].font);
    f = fz_load_system_font(ctx, name, bold, italic, 0);
    if (f && strlen(name) < sizeof s->sys_font[0].name && pdf_font_writing_supported(ctx, f)) {       /* not one that is refused: another file may take its place while the document is open */
        i = s->sys_font_next;
        s->sys_font_next = (i + 1) % room;
        fz_drop_font(ctx, s->sys_font[i].font);
        s->sys_font[i].font = fz_keep_font(ctx, f);
        s->sys_font[i].bold = bold;
        s->sys_font[i].italic = italic;
        snprintf(s->sys_font[i].name, sizeof s->sys_font[i].name, "%s", name);
    }
    return f;
}

static void free_session(mk_session *s)
{
    size_t i;
    if (!s) return;
    mk_ocr_cache_free(s);
    if (s->ctx) {
        mk_pages_free_sources(s);
        mk_origin_clear(s, 0);
        for (i = 0; i < sizeof s->sys_font / sizeof s->sys_font[0]; i++) fz_drop_font(s->ctx, s->sys_font[i].font);
        fz_drop_document(s->ctx, s->doc);
        fz_drop_context(s->ctx);
    }
    free(s->bytes);
    free(s->path);
    free(s->damaged_src);
    free(s->changed);
    free(s->rec);                                    /* WP-2.8: the recovery snapshot's bookkeeping (mk_recover.c) */
    free(s);
}

/* Parses s->bytes into s->doc. On success the session is fully usable (password done, journal on). */
static int file_has_pdf_header(const char *path_utf8);

static mk_status load_document(mk_session *s, const char *password, fz_context *ctx, fz_document **docp, pdf_document **pdfp,
                               int *encrypted, int *auth, const char *stream_path)
{
    fz_document *doc = NULL;
    fz_stream *stm = NULL;
    pdf_document *pdf = NULL;
    mk_status st = MK_OK;
    int needs = 0, access = 1, enc = 0;

    fz_var(doc);
    fz_var(stm);
    fz_try(ctx) {
        stm = stream_path ? mk_stream_open_path(ctx, stream_path, NULL) : fz_open_memory(ctx, s->bytes, s->nbytes);     /* stream mode: read in place (WP-2.4) */
        doc = fz_open_document_with_stream(ctx, "application/pdf", stm);
        pdf = pdf_specifics(ctx, doc);
        if (!pdf) fz_throw(ctx, FZ_ERROR_FORMAT, "not a PDF document");
        enc = pdf_dict_get(ctx, pdf_trailer(ctx, pdf), PDF_NAME(Encrypt)) != NULL;
        if (enc) {
            needs = pdf_needs_password(ctx, pdf);        /* tries the empty password; owner-only restrictions open here */
            s->pw_needed = needs;
            if (needs) {
                if (!password || !password[0]) { st = MK_E_PASSWORD; access = -1; }
                else {
                    access = pdf_authenticate_password(ctx, pdf, password);
                    if (!access) { st = MK_E_PASSWORD; access = -2; }
                }
            } else {
                access = 2;
                if (password && password[0]) {           /* e.g. the owner password to lift restrictions */
                    int a = pdf_authenticate_password(ctx, pdf, password);
                    if (a) access = a;
                    else pdf_authenticate_password(ctx, pdf, "");     /* a failed attempt resets access: restore it */
                }
            }
        }
        if (st == MK_OK) {
            int n = fz_count_pages(ctx, doc);             /* loads the page tree: a damaged file fails here */
            if (n <= 0 && !pdf_was_repaired(ctx, pdf)) {  /* WP-2.4: a page tree that did not load counts as no pages without any error (a bit-flipped /Pages object). Try the repair once; */
                pdf_repair_xref(ctx, pdf);
                n = fz_count_pages(ctx, doc);
            }
            if (n <= 0) fz_throw(ctx, FZ_ERROR_FORMAT, "the document has no pages");     /* ... and a document with none is damaged, not empty: there is nothing to edit or save */
        }
    }
    fz_always(ctx) fz_drop_stream(ctx, stm);
    fz_catch(ctx) {
        fz_drop_document(ctx, doc);
        doc = NULL;
        if (s->nbytes == 0) return mk_fail(s, MK_E_FORMAT, "NOT_PDF", "The file is empty.");
        if (stream_path ? !file_has_pdf_header(stream_path) : !has_pdf_header(s->bytes, s->nbytes)) return mk_fail(s, MK_E_FORMAT, "NOT_PDF", "This is not a PDF file.");
        return mk_fail_fz(s, ctx, MK_E_FORMAT, "DAMAGED", "The file is damaged and could not be recovered.");
    }
    if (st == MK_E_PASSWORD) {
        fz_drop_document(ctx, doc);
        return access == -1 ? mk_fail(s, st, "PASSWORD_REQUIRED", "This document needs a password.")
                            : mk_fail(s, st, "PASSWORD_WRONG", "Wrong password.");
    }
    *docp = doc;
    *pdfp = pdf;
    *encrypted = enc;
    *auth = enc ? access : 1;
    return MK_OK;
}

/* WP-4.8 (C150, R9): what the file at s->path looks like: `pre` when the caller took it before reading the bytes, else now. After a save (`written` = 1) the bytes in
 * memory are exactly what was written, so a file of another size is not what this session holds: the stamp is spoiled and the next save over it is refused. */
static void record_src_stamp(mk_session *s, const mk_filestamp *pre, int written)
{
    memset(&s->src_stamp, 0, sizeof s->src_stamp);
    if (!s->path || !s->path[0]) return;
    if (pre && pre->valid) s->src_stamp = *pre;
    else if (mk_os_file_stamp(s->path, &s->src_stamp) != 0) return;
    if (written && !s->streamed && s->bytes && s->src_stamp.size != (unsigned long long)s->nbytes) s->src_stamp.size = ~0ull;
}

/* streamed: the file is read in place from path (WP-2.4, stream mode); bytes is NULL then and len is the size of the file. */
static mk_status open_common(unsigned char *bytes, size_t len, int streamed, const char *password, const char *path_or_null, const mk_filestamp *pre, mk_session **out)
{
    mk_session *s = (mk_session *)calloc(1, sizeof *s);
    mk_status st;
    *out = NULL;
    if (!s) { free(bytes); return mk_fail(NULL, MK_E_INTERNAL, "INTERNAL", "out of memory"); }
    s->bytes = bytes;
    s->nbytes = len;
    s->streamed = streamed;
    if (path_or_null) {
        s->path = (char *)malloc(strlen(path_or_null) + 1);
        if (!s->path) { free_session(s); return mk_fail(NULL, MK_E_INTERNAL, "INTERNAL", "out of memory"); }
        strcpy(s->path, path_or_null);
    }
    s->ctx = mk_new_context(1, &s->diag);
    if (!s->ctx) { free_session(s); return mk_fail(NULL, MK_E_INTERNAL, "INTERNAL", "cannot create the MuPDF context"); }
    st = load_document(s, password, s->ctx, &s->doc, &s->pdf, &s->encrypted, &s->auth, s->streamed ? s->path : NULL);
    if (st == MK_OK) {
        fz_try(s->ctx) {
            s->repaired = pdf_was_repaired(s->ctx, s->pdf);
            pdf_enable_journal(s->ctx, s->pdf);
        }
        fz_catch(s->ctx) st = mk_fail_fz(s, s->ctx, MK_E_INTERNAL, "INTERNAL", "cannot enable the journal");
    }
    if (st != MK_OK) {
        snprintf(g_open_err, sizeof g_open_err, "%s", s->err);          /* the session is about to go: keep the message */
        free_session(s);
        return st;
    }
    if (password) snprintf(s->password, sizeof s->password, "%s", password);
    if (s->repaired && s->path) {                    /* design 6.9: the damaged original is never overwritten */
        s->damaged_src = (char *)malloc(strlen(s->path) + 1);
        if (s->damaged_src) strcpy(s->damaged_src, s->path);
    }
    record_src_stamp(s, pre, 0);                     /* WP-4.8 (C150, R9): the file's identity, size and last-write time at open */
    *out = s;
    return MK_OK;
}

mk_status mk_open_owned(unsigned char *bytes, size_t len, const char *password, const char *path_or_null, mk_session **out)
{
    return open_common(bytes, len, 0, password, path_or_null, NULL, out);
}

mk_status mk_open_owned_stamped(unsigned char *bytes, size_t len, const char *password, const char *path_or_null, const mk_filestamp *pre, mk_session **out)
{
    return open_common(bytes, len, 0, password, path_or_null, pre, out);
}

mk_status mk_open_streamed(const char *full_path_utf8, unsigned long long size, const char *password, mk_session **out)
{
    return open_common(NULL, (size_t)size, 1, password, full_path_utf8, NULL, out);
}

/* The session continues from a saved file: its bytes (img, memory mode) or the file itself (img NULL, stream mode, read in place from new_path).
 * Ownership of img and new_path passes to the session, also on failure. On failure the old document is still in place. */
static mk_status reload_common(mk_session *s, unsigned char *img, size_t n, int streamed, const char *password, char *new_path)
{
    unsigned char *old_bytes = s->bytes;
    size_t old_n = s->nbytes;
    int old_streamed = s->streamed;
    fz_document *doc = NULL;
    pdf_document *pdf = NULL;
    int enc = 0, auth = 0, repaired = 0;
    mk_status st;
    s->bytes = img;
    s->nbytes = n;
    s->streamed = streamed;
    st = load_document(s, password, s->ctx, &doc, &pdf, &enc, &auth, streamed ? new_path : NULL);
    if (st == MK_OK) {
        fz_try(s->ctx) { repaired = pdf_was_repaired(s->ctx, pdf); pdf_enable_journal(s->ctx, pdf); }
        fz_catch(s->ctx) { st = mk_fail_fz(s, s->ctx, MK_E_INTERNAL, "INTERNAL", "cannot enable the journal"); fz_drop_document(s->ctx, doc); }
    }
    if (st != MK_OK) {
        s->bytes = old_bytes;
        s->nbytes = old_n;
        s->streamed = old_streamed;
        free(img);
        free(new_path);
        return st;
    }
    fz_drop_document(s->ctx, s->doc);
    free(old_bytes);
    s->doc = doc;
    s->pdf = pdf;
    s->encrypted = enc;
    s->auth = auth;
    s->repaired = repaired;
    free(s->path);
    s->path = new_path;
    snprintf(s->password, sizeof s->password, "%s", password ? password : "");
    if (s->changed) memset(s->changed, 0, (size_t)s->changed_cap);
    s->changed_all = 0;
    s->needs_subset = 0;
    mk_origin_clear(s, 0);
    free(s->rec);                                    /* WP-2.8: a session reloaded from saved bytes starts over: the recovery bookkeeping (base hash, "recovered, unsaved") goes */
    s->rec = NULL;
    s->signed_known = 0;                             /* WP-2.9 (C14): counted again before the next change */
    s->generation++;
    s->reloads++;
    record_src_stamp(s, NULL, 1);                    /* WP-4.8 (C150, R9): the newly saved file is the new baseline */
    fz_empty_store(s->ctx);                      /* cached objects belong to the old document */
    return MK_OK;
}

/* WP-3.5 (C46): before a large save the window lets go of what the save does not need. This is the part that belongs to the core: MuPDF's store holds the decoded images and the other
 * cached objects (the session's limit is 64 MB, mk_new_context), and nothing that is not held by a live object stays. The document, its journal and its changes are not touched;
 * what is needed again is built again from the document, as after a reload. The caller has dropped its display lists first (they hold references into the store). */
void mk_release_memory(mk_session *s)
{
    if (s && s->ctx) fz_empty_store(s->ctx);
}

mk_status mk_reload_from_image(mk_session *s, unsigned char *img, size_t n, const char *password, char *new_path)
{
    return reload_common(s, img, n, 0, password, new_path);
}

mk_status mk_reload_from_path(mk_session *s, const char *password, char *new_path)
{
    unsigned long long size = 0;
    mk_oserr e;
    void *h = new_path ? mk_os_file_open_shared(new_path, &size, &e) : NULL;
    if (!h) { free(new_path); return mk_fail(s, MK_E_IO, "RELOAD_FAILED", "The saved file cannot be read back for the session."); }
    mk_os_file_close(h);
    return reload_common(s, NULL, (size_t)size, 1, password, new_path);
}

mk_status mk_open_memory(const void *data, size_t len, const char *password, const char *path_or_null, mk_session **out)
{
    unsigned char *copy = (unsigned char *)malloc(len + 1);
    *out = NULL;
    if (!copy) return mk_fail(NULL, MK_E_INTERNAL, "INTERNAL", "out of memory");
    if (len) memcpy(copy, data, len);
    copy[len] = 0;
    return mk_open_owned(copy, len, password, path_or_null, out);
}

mk_status mk_open(const char *path_utf8, const char *password_or_null, mk_session **out)
{
    unsigned char *bytes = NULL;
    size_t len = 0;
    mk_oserr e;
    char full[2048];
    mk_filestamp pre;
    *out = NULL;
    mk_global_init(NULL);
    if (!path_utf8 || !path_utf8[0]) return mk_fail(NULL, MK_E_ARG, "FILE_NOT_FOUND", "No file name was given.");
    if (mk_os_file_stamp(path_utf8, &pre) != 0) memset(&pre, 0, sizeof pre);        /* WP-4.8 (C150): taken BEFORE the read, so that a change during the read counts as a change */
    if (mk_os_read_all(path_utf8, MK_MAX_FILE, &bytes, &len, &e) != 0) {
        switch (e.cls) {
        case MK_OSE_NOT_FOUND: case MK_OSE_BAD_PATH:
            return mk_fail(NULL, MK_E_IO, "FILE_NOT_FOUND", "The file was not found: %s", path_utf8);
        case MK_OSE_LOCKED:
            return mk_fail(NULL, MK_E_IO, "FILE_LOCKED", "The file is in use by another program and cannot be read (Windows error %u).", e.win);
        case MK_OSE_TOO_LARGE: {                    /* WP-2.4, design 4.3: above MK_MAX_FILE the file is read in place, up to MK_MAX_STREAM */
            unsigned long long size = 0;
            mk_oserr e2;
            void *h = mk_os_file_open_shared(path_utf8, &size, &e2);
            if (!h) return mk_fail(NULL, MK_E_IO, e2.cls == MK_OSE_LOCKED ? "FILE_LOCKED" : "CANNOT_READ", "The file cannot be read (%s, Windows error %u).", mk_os_err_name(e2.cls), e2.win);
            mk_os_file_close(h);
            if (size > MK_MAX_STREAM)
                return mk_fail(NULL, MK_E_UNSUPPORTED, "FILE_TOO_LARGE", "The file is larger than %u MB, the limit of this version.", (unsigned)(MK_MAX_STREAM >> 20));
            if (mk_os_full_path(path_utf8, full, sizeof full) != 0) snprintf(full, sizeof full, "%s", path_utf8);
            return mk_open_streamed(full, size, password_or_null, out);
        }
        case MK_OSE_NETWORK:
            return mk_fail(NULL, MK_E_IO, "LOCATION_UNAVAILABLE", "The location is unavailable. Reconnect and try again (Windows error %u).", e.win);
        default:
            return mk_fail(NULL, MK_E_IO, "CANNOT_READ", "The file cannot be read (%s, Windows error %u).", mk_os_err_name(e.cls), e.win);
        }
    }
    if (mk_os_full_path(path_utf8, full, sizeof full) != 0) snprintf(full, sizeof full, "%s", path_utf8);
    return mk_open_owned_stamped(bytes, len, password_or_null, full, &pre, out);
}

void mk_close(mk_session *s) { free_session(s); }

/* ---------------------------------------------------------------- simple accessors */

int mk_reload_count(mk_session *s) { return s ? s->reloads : 0; }
int mk_change_count(mk_session *s) { return s ? s->generation : -1; }
int mk_content_count(mk_session *s) { return s ? s->contents : -1; }

/* 1.1: a change with this title may leave the page's text and pictures other than they were, or in another place (mk_content_count) */
static int moves_content(const char *title) { return !title || (strncmp(title, "annot.", 6) && strcmp(title, "properties.set")); }

int mk_page_count(mk_session *s)
{
    int n = 0;
    if (!s) return 0;
    fz_try(s->ctx) n = fz_count_pages(s->ctx, s->doc);
    fz_catch(s->ctx) n = 0;
    return n;
}

mk_status mk_page_box(mk_session *s, int page, mk_rect *out)
{
    fz_page *pg = NULL;
    mk_status st = MK_OK;
    int n = mk_page_count(s);
    if (!s || !out) return MK_E_ARG;
    if (page < 0 || page >= n) return mk_fail(s, MK_E_ARG, "PAGE_RANGE", "page %d is outside 0..%d", page, n - 1);
    fz_var(pg);
    fz_try(s->ctx) {
        fz_rect r;
        pg = fz_load_page(s->ctx, s->doc, page);
        r = fz_bound_page(s->ctx, pg);
        out->x0 = r.x0; out->y0 = r.y0; out->x1 = r.x1; out->y1 = r.y1;
    }
    fz_always(s->ctx) fz_drop_page(s->ctx, pg);
    fz_catch(s->ctx) st = mk_fail_fz(s, s->ctx, MK_E_FORMAT, "DAMAGED", "page could not be loaded");
    return st;
}

int mk_is_dirty(mk_session *s)
{
    int steps = 0, pos = 0;
    if (!s) return 0;
    fz_try(s->ctx) pos = pdf_undoredo_state(s->ctx, s->pdf, &steps);
    fz_catch(s->ctx) pos = 0;
    return pos != 0 || mk_recovery_forced_dirty(s);          /* WP-2.8: a recovered document is unsaved although its journal is empty */
}

/* ---------------------------------------------------------------- journal: operations, undo, redo */

mk_status mk_run_op(mk_session *s, const char *title, mk_op_fn fn, void *arg)
{
    fz_context *ctx = s->ctx;
    int begun = 0;
    mk_status st = MK_OK;
    if ((st = mk_perm_check(s, title)) != MK_OK) return st;             /* WP-2.9 (C4, D4): one check for every operation; nothing is touched on a refusal */
    if (!s->signed_known) { s->signed_n = mk_signed_fields(s); s->signed_known = 1; }      /* WP-2.9 (C14): the signatures it holds before it changes anything */
    fz_var(begun);                                                      /* set inside fz_try, read after a throw: without this the abandon below can be skipped (WP-1.11) */
    fz_try(ctx) {
        pdf_begin_operation(ctx, s->pdf, title);
        begun = 1;
        fn(ctx, s, arg);
        pdf_end_operation(ctx, s->pdf);
        begun = 0;
        s->generation++;
        if (moves_content(title)) s->contents++;
    }
    fz_catch(ctx) {
        st = mk_fail_fz(s, ctx, MK_E_INTERNAL, "INTERNAL", title);
        if (begun) { fz_try(ctx) pdf_abandon_operation(ctx, s->pdf); fz_catch(ctx) { } }
        mk_forget_resources(s);
    }
    return st;
}

void mk_test_uncaught(mk_session *s) { fz_throw(s->ctx, FZ_ERROR_GENERIC, "test"); }

/* 1.0.3: after mk_guarded() said that work on this session was cut off: what was half changed is taken back, as mk_run_op() does for an error that it caught */
void mk_after_cutoff(mk_session *s)
{
    int k, more = 1, was;
    if (!s || !s->pdf) return;
    was = mk_is_dirty(s);
    for (k = 0; k < 64 && more; k++) {                               /* an operation inside an operation: the engine throws when there is none left */
        fz_try(s->ctx) pdf_abandon_operation(s->ctx, s->pdf);
        fz_catch(s->ctx) { fz_ignore_error(s->ctx); more = 0; }
    }
    if (was && !mk_is_dirty(s)) mk_recovery_force_dirty(s);          /* unsaved work must not look saved */
    mk_forget_resources(s);
    s->generation++;
    s->contents++;
}

int mk_can_undo(mk_session *s)
{
    int v = 0;
    if (!s) return 0;
    fz_try(s->ctx) v = pdf_can_undo(s->ctx, s->pdf);
    fz_catch(s->ctx) v = 0;
    return v;
}

int mk_can_redo(mk_session *s)
{
    int v = 0;
    if (!s) return 0;
    fz_try(s->ctx) v = pdf_can_redo(s->ctx, s->pdf);
    fz_catch(s->ctx) v = 0;
    return v;
}

/* 1.1: the engine reads the list of layers when it first draws a page and keeps it. An operation can bring layers (pages of another file), so it is read anew after a step back or forth: a layer
 * that the engine does not know is shown, also when the document has it switched off. */
static void forget_layers(mk_session *s)
{
    pdf_drop_ocg(s->ctx, s->pdf);
    s->pdf->ocg = NULL;
}

mk_status mk_undo(mk_session *s)
{
    mk_status st = MK_OK;
    if (!s) return MK_E_ARG;
    if (moves_content(mk_undo_title(s))) s->contents++;                    /* the step that is taken back */
    fz_try(s->ctx) { pdf_undo(s->ctx, s->pdf); forget_layers(s); s->generation++; mk_mark_all_changed(s); mk_forget_resources(s); }
    fz_catch(s->ctx) st = mk_fail_fz(s, s->ctx, MK_E_ARG, "NOTHING_TO_UNDO", "undo failed");
    return st;
}

mk_status mk_redo(mk_session *s)
{
    mk_status st = MK_OK;
    if (!s) return MK_E_ARG;
    fz_try(s->ctx) { pdf_redo(s->ctx, s->pdf); forget_layers(s); s->generation++; mk_mark_all_changed(s); mk_forget_resources(s); }
    fz_catch(s->ctx) st = mk_fail_fz(s, s->ctx, MK_E_ARG, "NOTHING_TO_REDO", "redo failed");
    if (st != MK_OK || moves_content(mk_undo_title(s))) s->contents++;     /* the step that was done again */
    return st;
}

const char *mk_undo_title(mk_session *s)
{
    const char *t = NULL;
    int steps = 0, pos;
    if (!s) return NULL;
    fz_try(s->ctx) {
        pos = pdf_undoredo_state(s->ctx, s->pdf, &steps);
        if (pos > 0) t = pdf_undoredo_step(s->ctx, s->pdf, pos - 1);     /* steps are numbered from 0 */
    }
    fz_catch(s->ctx) t = NULL;
    return t;
}

/* ---------------------------------------------------------------- change tracking for save step 4 */

void mk_mark_changed(mk_session *s, int page)
{
    int n = mk_page_count(s);
    if (page < 0 || page >= n) return;
    if (s->changed_cap < n) {
        unsigned char *nb = (unsigned char *)realloc(s->changed, (size_t)n);
        if (!nb) { s->changed_all = 1; return; }
        memset(nb + s->changed_cap, 0, (size_t)(n - s->changed_cap));
        s->changed = nb;
        s->changed_cap = n;
    }
    s->changed[page] = 1;
}

void mk_mark_all_changed(mk_session *s) { s->changed_all = 1; }
void mk_request_doc_subset(mk_session *s) { if (s) s->needs_subset = 1; }
void mk_mark_needs_subset(mk_session *s) { mk_request_doc_subset(s); }

/* ---------------------------------------------------------------- mk_doc_info */

static const char *perm_name(unsigned bit)
{
    switch (bit) {
    case PDF_PERM_PRINT: return "print";
    case PDF_PERM_MODIFY: return "modify";
    case PDF_PERM_COPY: return "copy";
    case PDF_PERM_ANNOTATE: return "annotate";
    case PDF_PERM_FORM: return "form";
    case PDF_PERM_ACCESSIBILITY: return "accessibility";
    case PDF_PERM_ASSEMBLE: return "assemble";
    default: return "print_hq";
    }
}

/* Fonts named in page resources (design 4.5 asks for a summary; the full report is mk_fonts_report, mk_fonts_report.c). Fonts
 * reached only through Form XObjects or annotations are not counted, which `scope` says. */
static void fonts_summary(fz_context *ctx, pdf_document *pdf, int pages, mk_json_out *j)
{
    int xlen = pdf_xref_len(ctx, pdf), p, total = 0, embedded = 0, type3 = 0, incomplete = 0, shown = 0;
    unsigned char *seen = (unsigned char *)calloc((size_t)xlen + 1, 1);
    char names[16][80];
    int nn = 0;
    fz_var(total);
    fz_var(embedded);
    fz_var(type3);
    fz_var(nn);
    for (p = 0; p < pages && !mk_stopped(); p++) {
        int i, nf;
        fz_try(ctx) {
            pdf_obj *pg = pdf_lookup_page_obj(ctx, pdf, p);
            pdf_obj *fonts = pdf_dict_get(ctx, pdf_dict_get_inheritable(ctx, pg, PDF_NAME(Resources)), PDF_NAME(Font));
            nf = pdf_dict_len(ctx, fonts);
            for (i = 0; i < nf; i++) {
                pdf_obj *f = pdf_dict_get_val(ctx, fonts, i), *d, *desc, *sub;
                int num = pdf_to_num(ctx, f);
                if (num > 0 && num < xlen) { if (seen[num]) continue; seen[num] = 1; }
                total++;
                sub = pdf_dict_get(ctx, f, PDF_NAME(Subtype));
                if (pdf_name_eq(ctx, sub, PDF_NAME(Type3))) { type3++; embedded++; continue; }
                d = f;
                if (pdf_name_eq(ctx, sub, PDF_NAME(Type0))) d = pdf_array_get(ctx, pdf_dict_get(ctx, f, PDF_NAME(DescendantFonts)), 0);
                desc = pdf_dict_get(ctx, d, PDF_NAME(FontDescriptor));
                if (desc && (pdf_dict_get(ctx, desc, PDF_NAME(FontFile)) || pdf_dict_get(ctx, desc, PDF_NAME(FontFile2)) ||
                             pdf_dict_get(ctx, desc, PDF_NAME(FontFile3)))) embedded++;
                else if (nn < 16) snprintf(names[nn++], sizeof names[0], "%s", pdf_to_name(ctx, pdf_dict_get(ctx, f, PDF_NAME(BaseFont))));
            }
        }
        fz_catch(ctx) incomplete = 1;
    }
    free(seen);
    mk_json_key(j, "fonts");
    mk_json_begin_object(j);
    mk_json_kstr(j, "scope", "fonts named in page resources");
    mk_json_kint(j, "total", total);
    mk_json_kint(j, "embedded", embedded);
    mk_json_kint(j, "not_embedded", total - embedded);
    mk_json_kint(j, "type3", type3);
    mk_json_kbool(j, "incomplete", incomplete);
    mk_json_key(j, "not_embedded_names");
    mk_json_begin_array(j);
    for (shown = 0; shown < nn; shown++) mk_json_str(j, names[shown]);
    mk_json_end_array(j);
    mk_json_end_object(j);
}

/* WP-2.7 (C27): the signature fields that hold a signature (/V is a dictionary), as against the empty "sign here" fields that pdf_count_signatures counts too. Only a signed field is broken by a change. */
static void count_signed_cb(fz_context *ctx, pdf_obj *field, void *arg, pdf_obj **ft)
{
    if (pdf_name_eq(ctx, *ft, PDF_NAME(Sig)) && pdf_is_dict(ctx, pdf_dict_get(ctx, field, PDF_NAME(V)))) (*(int *)arg)++;
}

static int count_signed(fz_context *ctx, pdf_document *doc)
{
    int n = 0;
    pdf_obj *ft = NULL, *names[2] = { PDF_NAME(FT), NULL };
    pdf_obj *fields = pdf_dict_getp(ctx, pdf_trailer(ctx, doc), "Root/AcroForm/Fields");
    pdf_walk_tree(ctx, fields, PDF_NAME(Kids), count_signed_cb, NULL, &n, names, &ft);
    return n;
}

/* WP-2.9 (C14): how many signed signature fields the document holds (0 on a failure to read them). */
int mk_signed_fields(mk_session *s)
{
    int n = 0;
    if (!s) return 0;
    fz_try(s->ctx) n = count_signed(s->ctx, s->pdf);
    fz_catch(s->ctx) n = 0;
    return n;
}

static _Thread_local int g_signed_notice;
void mk_signed_notice_raise(void) { g_signed_notice = 1; }
int  mk_take_signed_notice(void) { int v = g_signed_notice; g_signed_notice = 0; return v; }

mk_status mk_doc_info(mk_session *s, mk_json_out *j)
{
    fz_context *ctx;
    mk_status st = MK_OK;
    if (!s || !j) return MK_E_ARG;
    ctx = s->ctx;
    fz_try(ctx) {
        int pages = fz_count_pages(ctx, s->doc), perms = pdf_document_permissions(ctx, s->pdf), k, nsig, layers;
        int ver = pdf_version(ctx, s->pdf);
        pdf_obj *form = pdf_dict_get(ctx, pdf_dict_get(ctx, pdf_trailer(ctx, s->pdf), PDF_NAME(Root)), PDF_NAME(AcroForm));
        char vs[16];
        static const unsigned bits[] = { PDF_PERM_PRINT, PDF_PERM_PRINT_HQ, PDF_PERM_MODIFY, PDF_PERM_COPY, PDF_PERM_ANNOTATE,
                                         PDF_PERM_FORM, PDF_PERM_ASSEMBLE, PDF_PERM_ACCESSIBILITY };
        s->repaired = pdf_was_repaired(ctx, s->pdf);
        nsig = pdf_count_signatures(ctx, s->pdf);
        layers = pdf_count_layers(ctx, s->pdf);
        snprintf(vs, sizeof vs, "%d.%d", ver / 10, ver % 10);
        mk_json_begin_object(j);
        mk_json_kint(j, "pages", pages);
        mk_json_kstr(j, "pdf_version", vs);
        mk_json_kint(j, "bytes", (long long)s->nbytes);
        mk_json_kbool(j, "was_repaired", s->repaired);
        mk_json_key(j, "encryption");
        mk_json_begin_object(j);
        mk_json_kbool(j, "encrypted", s->encrypted);
        if (s->encrypted) {
            mk_json_kstr(j, "method", pdf_crypt_method(ctx, s->pdf->crypt));
            mk_json_kint(j, "version", pdf_crypt_version(ctx, s->pdf->crypt));
            mk_json_kint(j, "revision", pdf_crypt_revision(ctx, s->pdf->crypt));
            mk_json_kint(j, "key_bits", pdf_crypt_length(ctx, s->pdf->crypt));
            mk_json_kbool(j, "password_needed", s->pw_needed);
        }
        mk_json_kstr(j, "authenticated_as", !s->encrypted ? "none" : (s->auth & 4) ? "owner" : "user");
        mk_json_kbool(j, "editing_restricted", mk_editing_restricted(s));         /* WP-2.9 (D4): modify, annotate or assemble is forbidden and this session is not the owner */
        mk_json_end_object(j);
        mk_json_key(j, "permissions");
        mk_json_begin_object(j);
        mk_json_kint(j, "raw", perms);
        for (k = 0; k < (int)(sizeof bits / sizeof bits[0]); k++) mk_json_kbool(j, perm_name(bits[k]), (perms & (int)bits[k]) != 0);
        mk_json_end_object(j);
        mk_json_kint(j, "signatures", nsig);
        mk_json_kint(j, "signed_signatures", count_signed(ctx, s->pdf));          /* WP-2.7 */
        mk_json_kint(j, "layers", layers);
        mk_json_key(j, "forms");
        mk_json_begin_object(j);
        mk_json_kbool(j, "present", form != NULL);
        mk_json_kint(j, "top_level_fields", form ? pdf_array_len(ctx, pdf_dict_get(ctx, form, PDF_NAME(Fields))) : 0);
        mk_json_end_object(j);
        fonts_summary(ctx, s->pdf, pages, j);
        if (pages > 0) {
            fz_rect b;
            fz_page *pg = fz_load_page(ctx, s->doc, 0);
            fz_try(ctx) b = fz_bound_page(ctx, pg);
            fz_always(ctx) fz_drop_page(ctx, pg);
            fz_catch(ctx) fz_rethrow(ctx);
            mk_json_key(j, "first_page");
            mk_json_begin_object(j);
            mk_json_knum(j, "width_pt", (double)(b.x1 - b.x0));
            mk_json_knum(j, "height_pt", (double)(b.y1 - b.y0));
            mk_json_end_object(j);
        }
        mk_json_key(j, "mupdf_messages");
        mk_json_begin_object(j);
        mk_json_kint(j, "total", s->diag.total);
        mk_json_key(j, "first");
        mk_json_begin_array(j);
        for (k = 0; k < s->diag.n; k++) mk_json_str(j, s->diag.msg[k]);
        mk_json_end_array(j);
        mk_json_end_object(j);
        mk_json_key(j, "journal");
        mk_json_begin_object(j);
        mk_json_kbool(j, "enabled", 1);
        mk_json_kbool(j, "can_undo", pdf_can_undo(ctx, s->pdf));
        mk_json_kbool(j, "can_redo", pdf_can_redo(ctx, s->pdf));
        mk_json_kbool(j, "dirty", mk_is_dirty(s));
        mk_json_end_object(j);
        mk_json_end_object(j);
    }
    fz_catch(ctx) st = mk_fail_fz(s, ctx, MK_E_INTERNAL, "INTERNAL", "document information could not be read");
    return st;
}
