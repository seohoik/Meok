/* search_win.c: the window "폴더에서 찾기" (1.2): a word, a number or a phrase in every PDF file of the folders that the person chose.
 *
 * It is a program of its own (`Meok.exe --folder-search`), as every document window is (design 4.1), and it has three pages: what was found, what could not be searched (scans that nobody has read, files with a
 * password, files that are only in the cloud, damaged files), and the folders. The second page is there because a search that says "nothing" without saying what it did not look into would mislead.
 *
 * Threads. The window never touches the index: opening, searching and reading files may take long.
 *   reader   opens the index to look at, searches, and takes the pictures (Snap) from which the pages are painted
 *   writer   the folders and the update; the PDF files are read in processes of their own (mk_index_run.c)
 *   watcher  one for each list of folders: Windows tells it when a PDF file changes, and after a pause it asks for an update. It is never waited for: a folder on a network that has gone may hold it for long.
 * Results come back by PostMessage; the window owns what it is given.
 *
 * Nothing runs while the window is closed: there is no service and nothing starts with Windows. When it is opened the folders are looked through once, which takes moments when little has changed. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>

#define COBJMACROS
#include "app.h"
#include "search_win.h"
#include "history.h"
#include "dialogs.h"
#include "mk_index.h"

#include <commctrl.h>
#include <imm.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <windowsx.h>

#define LIST_CLASS L"MEOK_SEARCH_LIST"
#define WM_SW_RESULT (WM_APP + 170)      /* lParam: Result * */
#define WM_SW_SNAP   (WM_APP + 171)      /* lParam: Snap * */
#define WM_SW_PROG   (WM_APP + 172)      /* sw.prog has news */
#define WM_SW_ENDED  (WM_APP + 173)      /* lParam: Ended * */
#define WM_SW_CHANGED (WM_APP + 174)     /* wParam: the serial of the watcher: a PDF file in one of the folders was changed */
#define COPY_SEARCH  0x4D4B4653          /* WM_COPYDATA: the text to look for */
#define T_TYPE 1
#define T_TICK 2
enum { MAX_HITS = 5000, MAX_MISS = 5000, MAX_BTN = 16, MAX_WATCH = 60, TYPE_MS = 220, LIVE_MS = 2500, QUIET_MS = 4000, AGAIN_MS = 300000 };

/* ------------------------------------------------------------------ texts */

enum { FT_TITLE = 0, FT_CUE, FT_T_HITS, FT_T_MISS, FT_T_FOLD, FT_ADD, FT_ADD_ASK, FT_CHECK, FT_STOP, FT_CLEAR, FT_CLEAR_SURE, FT_READ_SCANS, FT_SORT_TIME, FT_SORT_HITS, FT_SORT_NAME, FT_REMOVE, FT_OCR,
       FT_S_ALL, FT_S_NEVER, FT_S_CHECKED, FT_S_WALK, FT_S_READ, FT_S_PICT, FT_S_TIDY, FT_S_BEGIN, FT_S_STOPPED, FT_N_SCAN, FT_N_LOCKED, FT_N_AWAY, FT_N_FAILED, FT_N_HEAD, FT_N_SEE, FT_R_FOUND, FT_R_MORE,
       FT_R_NONE, FT_R_NONE_BUT, FT_R_WAIT, FT_R_UNREAD, FT_H_EMPTY, FT_H_HELP, FT_H_MISS, FT_H_FOLD, FT_INTRO, FT_INTRO2, FT_FOLD_FILES, FT_FOLD_GONE, FT_FOLD_NOTE, FT_M_SCAN, FT_M_SCAN_READ, FT_M_LOCKED, FT_M_AWAY,
       FT_M_FAILED, FT_M_PAGES, FT_M_NONE, FT_M_HIDDEN, FT_M_DENIED, FT_M_MORE, FT_P_PAGE, FT_P_PLACES, FT_P_ONE, FT_P_NAME, FT_P_OUTSIDE, FT_P_NOTE, FT_OPEN, FT_OPEN_FOLDER, FT_COPY_PATH, FT_NO_DATA, FT_ADDED_KNOWN,
       FT_ADDED_INSIDE, FT_WHERE_TIMEOUT, FT_WHERE_CRASHED, FT_CLOSING, FT__COUNT };

static const wchar_t *const k_ko[FT__COUNT] = {
    [FT_TITLE] = L"폴더에서 찾기 - Meok", [FT_CUE] = L"찾을 낱말, 번호 또는 \"붙여 쓴 말\"",
    [FT_T_HITS] = L"찾은 문서", [FT_T_MISS] = L"찾아보지 못한 문서", [FT_T_FOLD] = L"폴더",
    [FT_ADD] = L"폴더 추가…", [FT_ADD_ASK] = L"이 폴더와 그 아래에 있는 모든 PDF에서 찾습니다", [FT_CHECK] = L"다시 확인", [FT_STOP] = L"멈추기",
    [FT_CLEAR] = L"색인 모두 지우기", [FT_CLEAR_SURE] = L"한 번 더 누르면 지웁니다", [FT_READ_SCANS] = L"스캔도 읽기",
    [FT_SORT_TIME] = L"정렬: 최근에 고친 순", [FT_SORT_HITS] = L"정렬: 많이 나온 순", [FT_SORT_NAME] = L"정렬: 이름 순",
    [FT_REMOVE] = L"빼기", [FT_OCR] = L"스캔한 쪽도 읽기",
    [FT_S_ALL] = L"문서 %ls개, %ls쪽에서 찾습니다", [FT_S_NEVER] = L"아직 확인하지 않았습니다", [FT_S_CHECKED] = L"%ls에 확인",
    [FT_S_WALK] = L"PDF 파일을 찾는 중… %ls개", [FT_S_READ] = L"문서를 읽는 중 %ls / %ls  %ls", [FT_S_PICT] = L"스캔한 쪽을 읽는 중 %ls / %ls  %ls", [FT_S_TIDY] = L"정리하는 중…", [FT_S_BEGIN] = L"확인하는 중…",
    [FT_S_STOPPED] = L"멈췄습니다. 읽은 데까지는 찾을 수 있고, 다시 확인을 누르면 이어서 읽습니다",
    [FT_N_SCAN] = L"글자를 읽지 않은 스캔 %ls개", [FT_N_LOCKED] = L"암호가 걸린 문서 %ls개", [FT_N_AWAY] = L"클라우드에만 있는 문서 %ls개", [FT_N_FAILED] = L"읽지 못한 문서 %ls개",
    [FT_N_HEAD] = L"여기에서는 찾지 못합니다: ", [FT_N_SEE] = L"보기",
    [FT_R_FOUND] = L"문서 %ls개, %ls곳", [FT_R_MORE] = L"문서 %ls개 가운데 %ls개를 보입니다. 낱말을 더 쓰면 줄어듭니다", [FT_R_NONE] = L"‘%ls’%ls 들어 있는 문서가 없습니다.",
    [FT_R_NONE_BUT] = L"다만 문서 %ls개는 글자를 읽지 못해 찾아보지 못했습니다.", [FT_R_WAIT] = L"찾는 중…", [FT_R_UNREAD] = L" · 색인이 상한 문서 %ls개는 다시 읽습니다",
    [FT_H_EMPTY] = L"찾을 말을 위에 쓰세요.\n\n여러 낱말을 쓰면 모두 들어 있는 문서를 찾습니다. \"따옴표\"로 묶으면 그 말 그대로 찾습니다.\n주민등록번호와 전화번호는 하이픈이 있어도 없어도 찾습니다.",
    [FT_H_HELP] = L"Enter 열기 · Ctrl+Enter 폴더 열기 · F5 다시 확인", [FT_H_MISS] = L"Enter 열기 · Ctrl+Enter 폴더 열기", [FT_H_FOLD] = L"Space 스캔 읽기 켜고 끄기 · Delete 빼기",
    [FT_INTRO] = L"찾을 폴더를 고르세요",
    [FT_INTRO2] = L"폴더나 드라이브를 고르면 그 아래에 있는 모든 PDF의 글자를 미리 읽어 두고, 다음부터는 바로 찾습니다. PDF 파일은 바꾸지 않습니다.\n\n읽어 둔 글자는 이 컴퓨터에만, 암호화해서 저장합니다. 주민등록번호의 마지막 여섯 자리는 저장하지 않습니다.",
    [FT_FOLD_FILES] = L"문서 %ls개", [FT_FOLD_GONE] = L"지금은 열 수 없는 폴더입니다. 연결되면 다시 확인합니다",
    [FT_FOLD_NOTE] = L"이 창이 열려 있는 동안 바뀐 PDF를 다시 읽습니다. 창을 닫으면 멈추고, 다음에 열 때 이어서 합니다. 스캔한 쪽을 읽는 데에는 시간이 걸립니다.",
    [FT_M_SCAN] = L"글자를 읽지 않은 스캔 %ls쪽 (모두 %ls쪽)", [FT_M_SCAN_READ] = L"스캔 %ls쪽에서 글자를 읽지 못했습니다 (모두 %ls쪽)", [FT_M_LOCKED] = L"암호가 걸려 있습니다", [FT_M_AWAY] = L"클라우드에만 있고 이 컴퓨터에는 없습니다",
    [FT_M_FAILED] = L"읽지 못했습니다", [FT_M_PAGES] = L"%ls쪽을 읽지 못했습니다 (모두 %ls쪽)", [FT_M_NONE] = L"모든 문서를 읽었습니다.",
    [FT_M_HIDDEN] = L"숨긴 폴더와 시스템 폴더 %ls개에는 들어가지 않았습니다", [FT_M_DENIED] = L"열 수 없는 폴더 %ls개: %ls", [FT_M_MORE] = L"문서 %ls개 가운데 %ls개를 보입니다",
    [FT_P_PAGE] = L"%d쪽", [FT_P_PLACES] = L"%ls곳", [FT_P_ONE] = L"", [FT_P_NAME] = L"파일 이름", [FT_P_OUTSIDE] = L"제목·책갈피·입력란", [FT_P_NOTE] = L"%d쪽 메모",
    [FT_OPEN] = L"열기", [FT_OPEN_FOLDER] = L"폴더 열기", [FT_COPY_PATH] = L"경로 복사",
    [FT_NO_DATA] = L"Meok의 데이터 폴더가 없어 폴더에서 찾기를 쓸 수 없습니다.",
    [FT_ADDED_KNOWN] = L"이미 있는 폴더입니다", [FT_ADDED_INSIDE] = L"이미 있는 폴더 안에 있어 따로 넣지 않았습니다",
    [FT_WHERE_TIMEOUT] = L"너무 오래 걸려 그만두었습니다", [FT_WHERE_CRASHED] = L"읽다가 멈춘 파일입니다", [FT_CLOSING] = L"닫는 중…",
};

static const wchar_t *const k_en[FT__COUNT] = {
    [FT_TITLE] = L"Find in folders - Meok", [FT_CUE] = L"Words, a number or \"an exact phrase\"",
    [FT_T_HITS] = L"Found", [FT_T_MISS] = L"Not searched", [FT_T_FOLD] = L"Folders",
    [FT_ADD] = L"Add folder…", [FT_ADD_ASK] = L"Every PDF in this folder and below it is searched", [FT_CHECK] = L"Check again", [FT_STOP] = L"Stop",
    [FT_CLEAR] = L"Delete the index", [FT_CLEAR_SURE] = L"Press again to delete", [FT_READ_SCANS] = L"Read scans too",
    [FT_SORT_TIME] = L"Order: last changed first", [FT_SORT_HITS] = L"Order: most places first", [FT_SORT_NAME] = L"Order: by name",
    [FT_REMOVE] = L"Take out", [FT_OCR] = L"Read scanned pages too",
    [FT_S_ALL] = L"Searches %ls documents, %ls pages", [FT_S_NEVER] = L"not checked yet", [FT_S_CHECKED] = L"checked %ls",
    [FT_S_WALK] = L"Looking for PDF files… %ls", [FT_S_READ] = L"Reading documents %ls / %ls  %ls", [FT_S_PICT] = L"Reading scanned pages %ls / %ls  %ls", [FT_S_TIDY] = L"Tidying up…", [FT_S_BEGIN] = L"Checking…",
    [FT_S_STOPPED] = L"Stopped. What was read can be searched; Check again goes on from here",
    [FT_N_SCAN] = L"%ls scans without text", [FT_N_LOCKED] = L"%ls with a password", [FT_N_AWAY] = L"%ls only in the cloud", [FT_N_FAILED] = L"%ls that could not be read",
    [FT_N_HEAD] = L"Not searched: ", [FT_N_SEE] = L"Show",
    [FT_R_FOUND] = L"%ls documents, %ls places", [FT_R_MORE] = L"%ls documents, of which %ls are shown. More words make it fewer", [FT_R_NONE] = L"No document has “%ls”.",
    [FT_R_NONE_BUT] = L"%ls documents could not be searched, because their text could not be read.", [FT_R_WAIT] = L"Searching…", [FT_R_UNREAD] = L" · %ls damaged entries are read again",
    [FT_H_EMPTY] = L"Type what to look for.\n\nSeveral words find the documents that have all of them; \"quotation marks\" keep a phrase together.\nResident registration and phone numbers are found with and without dashes.",
    [FT_H_HELP] = L"Enter open · Ctrl+Enter open folder · F5 check again", [FT_H_MISS] = L"Enter open · Ctrl+Enter open folder", [FT_H_FOLD] = L"Space read scans on or off · Delete take out",
    [FT_INTRO] = L"Choose a folder to search",
    [FT_INTRO2] = L"Meok reads the text of every PDF below the folder or drive you choose once, and finds words in it at once from then on. The PDF files are not changed.\n\nThe text is kept on this computer only, encrypted. The last digits of resident registration numbers are not kept.",
    [FT_FOLD_FILES] = L"%ls documents", [FT_FOLD_GONE] = L"This folder cannot be opened now. It is checked again once it is connected",
    [FT_FOLD_NOTE] = L"While this window is open, PDFs that change are read again. Closing it stops the reading; it goes on the next time. Reading scanned pages takes time.",
    [FT_M_SCAN] = L"%ls scanned pages not read (of %ls)", [FT_M_SCAN_READ] = L"No text could be read on %ls scanned pages (of %ls)", [FT_M_LOCKED] = L"Protected by a password", [FT_M_AWAY] = L"In the cloud only, not on this computer",
    [FT_M_FAILED] = L"Could not be read", [FT_M_PAGES] = L"%ls pages could not be read (of %ls)", [FT_M_NONE] = L"Every document was read.",
    [FT_M_HIDDEN] = L"%ls hidden and system folders were left out", [FT_M_DENIED] = L"%ls folders could not be opened: %ls", [FT_M_MORE] = L"%ls documents, of which %ls are shown",
    [FT_P_PAGE] = L"page %d", [FT_P_PLACES] = L"%ls places", [FT_P_ONE] = L"", [FT_P_NAME] = L"file name", [FT_P_OUTSIDE] = L"title, bookmark or field", [FT_P_NOTE] = L"comment on page %d",
    [FT_OPEN] = L"Open", [FT_OPEN_FOLDER] = L"Open folder", [FT_COPY_PATH] = L"Copy path",
    [FT_NO_DATA] = L"Meok has no data folder here, so folders cannot be searched.",
    [FT_ADDED_KNOWN] = L"This folder is there already", [FT_ADDED_INSIDE] = L"It lies inside a folder that is there already",
    [FT_WHERE_TIMEOUT] = L"It took too long and was given up", [FT_WHERE_CRASHED] = L"Reading this file broke off", [FT_CLOSING] = L"Closing…",
};

static const wchar_t *TX(int id) { return ui_is_ko() ? k_ko[id] : k_en[id]; }

/* ------------------------------------------------------------------ what the threads hand over */

typedef struct { char *path, *name; char why[28]; int state, pages, scans, bad, ocr; } Miss;
typedef struct { char *path; int ocr, gone, files; } Fold;
typedef struct {
    int         exists;                                       /* there is an index */
    long long   pages;                                        /* pages that can be searched */
    char        code[32], msg[300];                           /* it could not be opened */
    mk_ix_sums  sum;
    mk_ix_stamp last;
    Fold       *fold; int nfold;
    Miss       *miss; int nmiss, all_miss;
} Snap;
typedef struct { char *query; int serial; char code[32], msg[300]; mk_ix_found sum; long long places; mk_ix_hit *hit; int nhit, all, oom; } Result;
typedef struct { int kind, rc; char code[32], msg[300]; mk_ix_progress p; int cancelled; } Ended;      /* kind: J_*, 0 an update; rc of a folder that was added */

enum { J_ADD = 1, J_REMOVE, J_SCANS, J_ERASE };
typedef struct Job { int kind, ocr; char *path; struct Job *next; } Job;

enum { V_HITS = 0, V_MISS, V_FOLD };
enum { B_HITS = 1, B_MISS, B_FOLD, B_CHECK, B_STOP, B_ADD, B_CLEAR, B_SCANS, B_SORT, B_SEE };
enum { K_PLAIN = 0, K_PRIMARY, K_TAB, K_LINK };
typedef struct { RECT r; int id, kind, on; wchar_t text[80]; } Btn;

static struct {
    HWND     hwnd, list, edit;
    int      dpi, w, h, open, own, quiet;                     /* own: a program of its own; quiet: never activated (tests) */
    HFONT    font, bold, big;
    int      line, small;                                     /* heights of a line of text */
    char    *dir;                                             /* where the index is; NULL: nowhere */
    /* the window's own */
    int      view, sort, sel, top, armed, busy, stopped, fbtn, closing, told_scan;
    Btn      btn[MAX_BTN]; int nbtn, hot, down;
    RECT     r_edit, r_status, r_note, r_sum, r_help, r_bar;
    Snap    *snap;
    Result  *res;
    int      serial, waiting, again;                          /* the search that runs; again: the index has changed since it began */
    double   t_snap, t_checked, t_wait;
    wchar_t  said[400];                                       /* a sentence in place of the status, until something else happens */
    int      said_bad;
    mk_ix_progress prog;                                      /* the window's copy */
    char     last_open[1100]; int nopen;                      /* self-test: what was opened */
    /* shared, under cs */
    CRITICAL_SECTION cs, rx_cs;                               /* rx_cs: the reader's handle; the writer takes it to close it before the index is erased */
    HANDLE   r_wake, w_wake, reader, writer;
    volatile LONG r_abort, w_abort, prog_posted, last_ms;
    char    *r_query; int r_serial, r_snap, r_busy;
    Job     *jobs; int w_update, w_retry, w_busy, quit;
    mk_ix_progress w_prog;
    mk_index *rx;
    int      watch_serial;
    HANDLE   watch_stop;
} sw;

static int S(int v) { return MulDiv(v, sw.dpi ? sw.dpi : 96, 96); }
HWND sw_hwnd(void) { return sw.hwnd; }
const wchar_t *sw_cue(void) { return TX(FT_CUE); }

static void split_error(char *code, size_t nc, char *msg, size_t nm) { err_split(mk_last_error(NULL), code, nc, msg, nm); }
static const wchar_t *error_text(const char *code, const char *msg)      /* what is said of a failure: the core's Korean text, or its English one */
{
    static wchar_t w[400];
    const char *ko = ui_is_ko() ? mk_error_text_ko(code) : NULL;
    MultiByteToWideChar(CP_UTF8, 0, ko && ko[0] ? ko : msg[0] ? msg : code, -1, w, 400);
    w[399] = 0;
    return w;
}

static void snap_free(Snap *s)
{
    int i;
    if (!s) return;
    for (i = 0; i < s->nfold; i++) free(s->fold[i].path);
    for (i = 0; i < s->nmiss; i++) free(s->miss[i].path);
    free(s->fold); free(s->miss); free(s);
}

static void result_free(Result *r)
{
    int i;
    if (!r) return;
    for (i = 0; i < r->nhit; i++) mk_ix_hit_free(&r->hit[i]);
    free(r->hit); free(r->query); free(r);
}

static const char *base_name(const char *p) { const char *a = strrchr(p, '\\'), *b = strrchr(p, '/'); if (b > a) a = b; return a ? a + 1 : p; }

/* ------------------------------------------------------------------ the reader */

static void post(UINT m, void *p, void (*drop)(void *)) { if (!PostMessageW(sw.hwnd, m, 0, (LPARAM)p) && p) drop(p); }
static void drop_snap(void *p) { snap_free((Snap *)p); }
static void drop_result(void *p) { result_free((Result *)p); }

static mk_status reader_open(void)                             /* under rx_cs */
{
    if (sw.rx && mk_ix_refresh(sw.rx) >= 0) return MK_OK;
    if (sw.rx) { mk_ix_close(sw.rx); sw.rx = NULL; }
    return mk_ix_open(sw.dir, 0, &sw.rx);
}

static int miss_rank(const Miss *m) { return m->state == MK_IX_FAILED ? 0 : m->state == MK_IX_LOCKED ? 1 : m->state == MK_IX_AWAY ? 3 : m->bad ? 2 : 4; }
static int by_miss(const void *a, const void *b)
{
    const Miss *x = (const Miss *)a, *y = (const Miss *)b;
    int d = miss_rank(x) - miss_rank(y);
    return d ? d : _stricmp(x->path, y->path);
}

static int each_file(void *user, const mk_ix_file *f)
{
    Snap *s = (Snap *)user;
    int i;
    for (i = 0; i < s->nfold; i++) if (mk_ix_under(f->path, s->fold[i].path)) { s->fold[i].files++; break; }
    if (f->state == MK_IX_DONE || f->state == MK_IX_SCAN) s->pages += f->pages - f->bad - (f->state == MK_IX_SCAN ? f->scans - f->read : 0);
    if (f->state == MK_IX_DONE && !f->bad) return 0;
    s->all_miss++;
    if (s->nmiss < MAX_MISS) {
        Miss *m;
        if (s->nmiss % 256 == 0) { m = (Miss *)realloc(s->miss, (size_t)(s->nmiss + 256) * sizeof *m); if (!m) return 0; s->miss = m; }
        m = &s->miss[s->nmiss];
        memset(m, 0, sizeof *m);
        if (!(m->path = _strdup(f->path))) return 0;
        snprintf(m->why, sizeof m->why, "%s", f->why);
        m->state = f->state; m->pages = f->pages; m->scans = f->scans; m->bad = f->bad; m->ocr = f->ocr;
        s->nmiss++;
    }
    return 0;
}

static void take_snap(void)
{
    Snap *s = (Snap *)calloc(1, sizeof *s);
    int i;
    if (!s) return;
    if (!sw.dir) snprintf(s->code, sizeof s->code, "NO_DATA");
    else if (mk_ix_exists(sw.dir)) {
        s->exists = 1;
        if (reader_open() != MK_OK) split_error(s->code, sizeof s->code, s->msg, sizeof s->msg);
        else {
            mk_ix_sum(sw.rx, &s->sum);
            mk_ix_last(sw.rx, &s->last);
            s->nfold = mk_ix_folders(sw.rx);
            s->fold = (Fold *)calloc((size_t)(s->nfold ? s->nfold : 1), sizeof *s->fold);
            if (!s->fold) s->nfold = 0;
            for (i = 0; i < s->nfold; i++) {
                const mk_ix_folder *f = mk_ix_folder_at(sw.rx, i);
                s->fold[i].path = _strdup(f->path); s->fold[i].ocr = f->ocr; s->fold[i].gone = f->gone;
                if (!s->fold[i].path) { s->nfold = i; break; }
            }
            mk_ix_each(sw.rx, each_file, s);
            if (s->nmiss) qsort(s->miss, (size_t)s->nmiss, sizeof *s->miss, by_miss);
            for (i = 0; i < s->nmiss; i++) s->miss[i].name = s->miss[i].path + (base_name(s->miss[i].path) - s->miss[i].path);
        }
    }
    post(WM_SW_SNAP, s, drop_snap);
}

static int take_hit(void *user, mk_ix_hit *h)
{
    Result *r = (Result *)user;
    r->all++;
    r->places += h->hits;
    if (r->nhit >= MAX_HITS || r->oom) return 0;
    if (r->nhit % 128 == 0) {
        mk_ix_hit *n = (mk_ix_hit *)realloc(r->hit, (size_t)(r->nhit + 128) * sizeof *n);
        if (!n) { r->oom = 1; return 0; }
        r->hit = n;
    }
    mk_ix_hit_take(&r->hit[r->nhit++], h);
    return 0;
}

static void run_search(char *query, int serial)
{
    Result *r = (Result *)calloc(1, sizeof *r);
    if (!r) { free(query); return; }
    r->query = query;
    r->serial = serial;
    if (reader_open() != MK_OK || mk_ix_search(sw.rx, query, take_hit, r, &sw.r_abort, &r->sum) != MK_OK) split_error(r->code, sizeof r->code, r->msg, sizeof r->msg);
    if (sw.r_abort) { result_free(r); return; }                /* something newer is wanted: its answer comes */
    post(WM_SW_RESULT, r, drop_result);
}

static DWORD WINAPI reader_main(void *arg)
{
    (void)arg;
    for (;;) {
        WaitForSingleObject(sw.r_wake, INFINITE);
        for (;;) {
            char *q;
            int snap, quit, serial;
            EnterCriticalSection(&sw.cs);
            quit = sw.quit; q = sw.r_query; snap = sw.r_snap; serial = sw.r_serial;
            sw.r_query = NULL; sw.r_snap = 0; sw.r_abort = 0;
            sw.r_busy = !quit && (q || snap);
            LeaveCriticalSection(&sw.cs);
            if (quit) { free(q); EnterCriticalSection(&sw.rx_cs); if (sw.rx) { mk_ix_close(sw.rx); sw.rx = NULL; } LeaveCriticalSection(&sw.rx_cs); return 0; }
            if (!q && !snap) break;
            EnterCriticalSection(&sw.rx_cs);
            if (q) run_search(q, serial);
            if (snap) take_snap();
            LeaveCriticalSection(&sw.rx_cs);
        }
    }
}

static void ask_snap(void) { EnterCriticalSection(&sw.cs); sw.r_snap = 1; LeaveCriticalSection(&sw.cs); SetEvent(sw.r_wake); }
static void ask_search(const char *query, int serial)
{
    EnterCriticalSection(&sw.cs);
    free(sw.r_query);
    sw.r_query = _strdup(query);
    sw.r_serial = serial;
    sw.r_abort = 1;                                            /* the one that runs is of no use any more; the thread takes this back when it takes the new one */
    LeaveCriticalSection(&sw.cs);
    SetEvent(sw.r_wake);
}

/* ------------------------------------------------------------------ the writer */

static void drop_ended(void *p) { free(p); }

static void on_progress(void *user, const mk_ix_progress *p)
{
    (void)user;
    EnterCriticalSection(&sw.cs);
    sw.w_prog = *p;
    LeaveCriticalSection(&sw.cs);
    if (!InterlockedExchange(&sw.prog_posted, 1)) PostMessageW(sw.hwnd, WM_SW_PROG, 0, 0);
}

static mk_status writer_open(mk_index **x)                     /* a second Meok that reads one saved file again is through in moments: it is waited for */
{
    int i;
    for (i = 0;; i++) {
        mk_status st = mk_ix_open(sw.dir, 1, x);
        if (st == MK_OK || strncmp(mk_last_error(NULL), "INDEX_BUSY", 10) || i >= 100 || sw.quit) return st;
        Sleep(200);
    }
}

static Ended *do_job(const Job *j)
{
    Ended *e = (Ended *)calloc(1, sizeof *e);
    mk_index *x = NULL;
    int i;
    if (!e) return NULL;
    e->kind = j->kind;
    if (j->kind == J_ERASE) {
        sw.r_abort = 1;
        EnterCriticalSection(&sw.rx_cs);
        if (sw.rx) { mk_ix_close(sw.rx); sw.rx = NULL; }
        for (i = 0; mk_ix_erase(sw.dir) != MK_OK; i++) {
            if (!strncmp(mk_last_error(NULL), "INDEX_BUSY", 10) && i < 50 && !sw.quit) { Sleep(200); continue; }
            split_error(e->code, sizeof e->code, e->msg, sizeof e->msg);
            break;
        }
        LeaveCriticalSection(&sw.rx_cs);
    } else if (writer_open(&x) != MK_OK) split_error(e->code, sizeof e->code, e->msg, sizeof e->msg);
    else {
        if (j->kind == J_ADD) e->rc = mk_ix_folder_add(x, j->path, j->ocr);
        else if (j->kind == J_REMOVE) { e->rc = mk_ix_folder_remove(x, j->path); if (e->rc >= 0) mk_ix_tidy(x); }
        else for (i = 0; i < mk_ix_folders(x) && e->rc >= 0; i++) {
            char *p = _strdup(mk_ix_folder_at(x, i)->path);
            if (p && !mk_ix_folder_at(x, i)->ocr) e->rc = mk_ix_folder_add(x, p, 1);
            free(p);
        }
        if (e->rc < 0 && j->kind != J_REMOVE) split_error(e->code, sizeof e->code, e->msg, sizeof e->msg);
        mk_ix_close(x);
    }
    return e;
}

static Ended *do_update(int retry)
{
    Ended *e = (Ended *)calloc(1, sizeof *e);
    mk_index *x = NULL;
    mk_ix_update_opts o;
    ULONGLONG t0 = GetTickCount64();
    if (!e) return NULL;
    memset(&o, 0, sizeof o);
    o.retry = retry; o.abort = &sw.w_abort; o.tell = on_progress;
    if (writer_open(&x) != MK_OK) split_error(e->code, sizeof e->code, e->msg, sizeof e->msg);
    else {
        mk_status st = mk_ix_update(x, &o, &e->p);
        if (st == MK_E_CANCELLED) e->cancelled = 1; else if (st != MK_OK) split_error(e->code, sizeof e->code, e->msg, sizeof e->msg);
        mk_ix_close(x);
        InterlockedExchange(&sw.last_ms, (LONG)(GetTickCount64() - t0 > 3600000 ? 3600000 : GetTickCount64() - t0));
    }
    return e;
}

static DWORD WINAPI writer_main(void *arg)
{
    (void)arg;
    for (;;) {
        WaitForSingleObject(sw.w_wake, INFINITE);
        for (;;) {
            Job *j;
            Ended *e;
            int up, retry, quit;
            EnterCriticalSection(&sw.cs);
            quit = sw.quit; j = sw.jobs; up = sw.w_update; retry = sw.w_retry;
            if (j) sw.jobs = j->next; else { sw.w_update = sw.w_retry = 0; }
            if (!quit) sw.w_abort = 0;
            sw.w_busy = !quit && (j || up);
            LeaveCriticalSection(&sw.cs);
            if (quit) { while (j) { Job *n = j->next; free(j->path); free(j); j = n; } return 0; }
            if (j) { e = do_job(j); free(j->path); free(j); }
            else if (up) e = do_update(retry);
            else break;
            EnterCriticalSection(&sw.cs);                       /* before the window hears of it: on_ended() asks whether there is more to do */
            if (!sw.jobs && !sw.w_update) sw.w_busy = 0;
            LeaveCriticalSection(&sw.cs);
            post(WM_SW_ENDED, e, drop_ended);
        }
    }
}

/* A change of the folders goes first: an update that runs is stopped for it, and goes on afterwards from where it was. */
static void ask_job(int kind, const char *path, int ocr)
{
    Job *j = (Job *)calloc(1, sizeof *j), **q;
    if (!j) return;
    j->kind = kind; j->ocr = ocr; j->path = path ? _strdup(path) : NULL;
    EnterCriticalSection(&sw.cs);
    for (q = &sw.jobs; *q; q = &(*q)->next) { }
    *q = j;
    if (kind == J_ERASE) sw.w_update = 0; else if (kind != J_REMOVE || sw.w_busy) sw.w_update = 1;
    sw.w_abort = 1;
    LeaveCriticalSection(&sw.cs);
    sw.busy = 1;
    if (kind != J_REMOVE) sw.stopped = 0;
    SetEvent(sw.w_wake);
}

static void ask_update(int retry)
{
    if (!sw.dir || !sw.snap || !sw.snap->nfold || sw.snap->code[0]) return;
    EnterCriticalSection(&sw.cs);
    sw.w_update = 1;
    if (retry) sw.w_retry = 1;
    LeaveCriticalSection(&sw.cs);
    sw.busy = 1; sw.stopped = 0;
    sw.t_checked = app_ms();
    SetEvent(sw.w_wake);
}

static void ask_stop(void)
{
    EnterCriticalSection(&sw.cs);
    sw.w_update = sw.w_retry = 0;
    sw.w_abort = 1;
    LeaveCriticalSection(&sw.cs);
    sw.stopped = 1;
}

/* ------------------------------------------------------------------ the watcher */

typedef struct { HANDLE dir; OVERLAPPED ov; DWORD buf[4096]; int dirs; } Eye;
typedef struct { HWND hwnd; HANDLE stop; int serial, n; wchar_t *path[MAX_WATCH / 2]; Eye *eye[MAX_WATCH]; HANDLE ev[MAX_WATCH + 1]; } Watch;

static int eye_look(Eye *e)
{
    DWORD what = e->dirs ? FILE_NOTIFY_CHANGE_DIR_NAME : FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE;
    ResetEvent(e->ov.hEvent);
    return ReadDirectoryChangesW(e->dir, e->buf, sizeof e->buf, TRUE, what, NULL, &e->ov, NULL) != 0;
}

static int eye_saw(const Eye *e, DWORD n)                       /* 1: a PDF file or a folder */
{
    const char *p = (const char *)e->buf;
    if (n == 0 || e->dirs) return 1;                            /* 0: more happened than Windows could note down */
    for (;;) {
        const FILE_NOTIFY_INFORMATION *f = (const FILE_NOTIFY_INFORMATION *)p;
        int c = (int)(f->FileNameLength / sizeof(wchar_t));
        if (c >= 4 && !_wcsnicmp(f->FileName + c - 4, L".pdf", 4)) return 1;
        if (!f->NextEntryOffset || (size_t)(p - (const char *)e->buf) + f->NextEntryOffset + sizeof *f > n) return 0;
        p += f->NextEntryOffset;
    }
}

static DWORD WINAPI watch_main(void *arg)
{
    Watch *w = (Watch *)arg;
    int i, k, n = 0, waits = 0;
    ULONGLONG seen = 0, told = 0;
    w->ev[waits++] = w->stop;
    for (i = 0; i < w->n; i++) for (k = 0; k < 2; k++) {        /* two for each folder: one for files, of which only PDFs count, one for folders that come, go or are renamed */
        Eye *e;
        if (WaitForSingleObject(w->stop, 0) == WAIT_OBJECT_0) break;
        if (!(e = (Eye *)calloc(1, sizeof *e))) continue;
        e->dirs = k;
        e->dir = CreateFileW(w->path[i], FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, NULL);
        e->ov.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
        if (e->dir == INVALID_HANDLE_VALUE || !e->ov.hEvent || !eye_look(e)) { if (e->dir != INVALID_HANDLE_VALUE) CloseHandle(e->dir); if (e->ov.hEvent) CloseHandle(e->ov.hEvent); free(e); continue; }
        w->eye[n++] = e;
        w->ev[waits++] = e->ov.hEvent;
    }
    for (;;) {
        ULONGLONG now;
        DWORD r = WaitForMultipleObjects((DWORD)waits, w->ev, FALSE, seen ? 500 : INFINITE);
        if (r == WAIT_OBJECT_0 || r == WAIT_FAILED) break;
        now = GetTickCount64();
        if (r > WAIT_OBJECT_0 && r < WAIT_OBJECT_0 + (DWORD)waits) {
            Eye *e = w->eye[r - WAIT_OBJECT_0 - 1];
            DWORD got = 0;
            if (!GetOverlappedResult(e->dir, &e->ov, &got, FALSE)) got = 0;
            if (eye_saw(e, got)) seen = now;
            if (!eye_look(e)) { ResetEvent(e->ov.hEvent); w->ev[r - WAIT_OBJECT_0] = CreateEventW(NULL, TRUE, FALSE, NULL); }      /* the folder has gone: this one stays silent */
        }
        /* After some quiet, and never more than a small part of the time: a look through a whole drive must not follow the last one at once. */
        if (seen && now - seen >= QUIET_MS && now - told >= (ULONGLONG)sw.last_ms * 20) { seen = 0; told = now; PostMessageW(w->hwnd, WM_SW_CHANGED, (WPARAM)w->serial, 0); }
    }
    for (i = 0; i < n; i++) {
        DWORD got;
        CancelIoEx(w->eye[i]->dir, &w->eye[i]->ov);
        GetOverlappedResult(w->eye[i]->dir, &w->eye[i]->ov, &got, TRUE);
        CloseHandle(w->eye[i]->dir); CloseHandle(w->eye[i]->ov.hEvent); free(w->eye[i]);
    }
    for (i = 0; i < w->n; i++) free(w->path[i]);
    CloseHandle(w->stop);
    free(w);
    return 0;
}

static void watch_stop(void) { if (sw.watch_stop) { SetEvent(sw.watch_stop); CloseHandle(sw.watch_stop); sw.watch_stop = NULL; } }

static void watch_start(const Snap *s)
{
    Watch *w;
    HANDLE t;
    int i;
    watch_stop();
    if (!s->nfold || !(w = (Watch *)calloc(1, sizeof *w))) return;
    w->hwnd = sw.hwnd;
    w->serial = ++sw.watch_serial;
    sw.watch_stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!sw.watch_stop || !DuplicateHandle(GetCurrentProcess(), sw.watch_stop, GetCurrentProcess(), &w->stop, 0, FALSE, DUPLICATE_SAME_ACCESS)) { free(w); return; }
    for (i = 0; i < s->nfold && w->n < MAX_WATCH / 2; i++) if ((w->path[w->n] = app_utf8_to_w(s->fold[i].path)) != NULL) w->n++;
    t = CreateThread(NULL, 0, watch_main, w, 0, NULL);
    if (t) CloseHandle(t); else { for (i = 0; i < w->n; i++) free(w->path[i]); CloseHandle(w->stop); free(w); }
}

static int same_folders(const Snap *a, const Snap *b)
{
    int i;
    if (!a || !b || a->nfold != b->nfold) return 0;
    for (i = 0; i < a->nfold; i++) if (strcmp(a->fold[i].path, b->fold[i].path) || a->fold[i].gone != b->fold[i].gone) return 0;
    return 1;
}

/* ------------------------------------------------------------------ layout */

static const wchar_t *num(long long v)                          /* 12,345; eight at a time may be in use */
{
    static wchar_t buf[8][32];
    static int k;
    wchar_t *o = buf[k++ & 7], raw[32];
    int n, i, j = 0;
    _snwprintf(raw, 32, L"%lld", v);
    n = (int)wcslen(raw);
    for (i = 0; i < n; i++) { if (i && (n - i) % 3 == 0) o[j++] = L','; o[j++] = raw[i]; }
    o[j] = 0;
    return o;
}

static void when_text(unsigned long long ft, wchar_t *out, size_t n)      /* 12월 30일 14:05 */
{
    FILETIME f;
    SYSTEMTIME u, l, now;
    out[0] = 0;
    f.dwLowDateTime = (DWORD)ft; f.dwHighDateTime = (DWORD)(ft >> 32);
    if (!ft || !FileTimeToSystemTime(&f, &u) || !SystemTimeToTzSpecificLocalTime(NULL, &u, &l)) return;
    GetLocalTime(&now);
    if (l.wYear == now.wYear && l.wMonth == now.wMonth && l.wDay == now.wDay) _snwprintf(out, n, ui_is_ko() ? L"오늘 %02d:%02d" : L"today %02d:%02d", l.wHour, l.wMinute);
    else _snwprintf(out, n, L"%04d-%02d-%02d", l.wYear, l.wMonth, l.wDay);
}

static int text_w(HFONT f, const wchar_t *t)
{
    HDC dc = GetDC(sw.hwnd);
    HGDIOBJ old = SelectObject(dc, f);
    SIZE z = {0, 0};
    GetTextExtentPoint32W(dc, t, (int)wcslen(t), &z);
    SelectObject(dc, old);
    ReleaseDC(sw.hwnd, dc);
    return z.cx;
}

static Btn *add_btn(int id, int kind, int on, const wchar_t *text)
{
    Btn *b = &sw.btn[sw.nbtn < MAX_BTN ? sw.nbtn++ : MAX_BTN - 1];
    b->id = id; b->kind = kind; b->on = on;
    _snwprintf(b->text, 80, L"%ls", text);
    b->text[79] = 0;
    return b;
}
static int btn_w(const Btn *b) { return text_w(b->kind == K_PRIMARY || (b->kind == K_TAB && b->on) ? sw.bold : sw.font, b->text) + S(b->kind == K_LINK ? 8 : 24); }

static int have_folders(void) { return sw.snap && sw.snap->nfold > 0; }
static int broken(void) { return sw.snap && sw.snap->code[0]; }           /* no index can be used here */
static int unread_files(void) { return sw.snap ? sw.snap->sum.state[MK_IX_SCAN] + sw.snap->sum.state[MK_IX_LOCKED] + sw.snap->sum.state[MK_IX_AWAY] + sw.snap->sum.state[MK_IX_FAILED] : 0; }
static int scans_to_read(void)                                             /* scans in folders whose pictures are not read yet */
{
    int i, off = 0;
    if (!sw.snap || !sw.snap->sum.state[MK_IX_SCAN]) return 0;
    for (i = 0; i < sw.snap->nfold; i++) off |= !sw.snap->fold[i].ocr;
    return off;
}

static int rows(void) { return sw.view == V_HITS ? (sw.res ? sw.res->nhit : 0) : sw.view == V_MISS ? (sw.snap ? sw.snap->nmiss : 0) : sw.snap ? sw.snap->nfold : 0; }
static int row_h(void) { return sw.view == V_HITS ? 3 * sw.line + S(20) : 2 * sw.line + S(18); }
static int list_h(void) { RECT r; GetClientRect(sw.list, &r); return r.bottom; }

static void sync_scroll(void)
{
    SCROLLINFO si;
    int total = rows() * row_h(), ph = list_h();
    if (sw.top > total - ph) sw.top = total - ph;
    if (sw.top < 0) sw.top = 0;
    memset(&si, 0, sizeof si);
    si.cbSize = sizeof si; si.fMask = SIF_PAGE | SIF_POS | SIF_RANGE;
    si.nMin = 0; si.nMax = total > 0 ? total - 1 : 0; si.nPage = (UINT)(ph > 0 ? ph : 1); si.nPos = sw.top;
    SetScrollInfo(sw.list, SB_VERT, &si, TRUE);
}

static void repaint(void) { if (sw.hwnd) { InvalidateRect(sw.hwnd, NULL, FALSE); InvalidateRect(sw.list, NULL, FALSE); } }

static int note_text(wchar_t *out, size_t n)                    /* what is not searched, in one line; 0: nothing */
{
    static const int k_state[4] = {MK_IX_SCAN, MK_IX_LOCKED, MK_IX_AWAY, MK_IX_FAILED}, k_text[4] = {FT_N_SCAN, FT_N_LOCKED, FT_N_AWAY, FT_N_FAILED};
    int i, any = 0;
    if (!sw.snap || !unread_files()) { out[0] = 0; return 0; }
    _snwprintf(out, n, L"%ls", TX(FT_N_HEAD));
    for (i = 0; i < 4; i++) {
        int c = sw.snap->sum.state[k_state[i]];
        size_t u = wcslen(out);
        if (!c) continue;
        if (any++) { _snwprintf(out + u, n - u, L", "); u = wcslen(out); }
        _snwprintf(out + u, n - u, TX(k_text[i]), num(c));
    }
    out[n - 1] = 0;
    return 1;
}

static void layout(void)
{
    int m = S(16), x, y, w = sw.w, i, bh = sw.line + S(12), any;
    wchar_t t[200], note[400];
    if (!sw.hwnd || !sw.list) return;
    sw.nbtn = 0;
    y = S(14);
    any = have_folders();
    SetRect(&sw.r_edit, m, y, w - m, y + bh + S(4));
    y = sw.r_edit.bottom + S(10);
    if (any) {
        x = m;
        for (i = 0; i < 3; i++) {
            Btn *b;
            int c = i == V_HITS ? (sw.res && !sw.res->code[0] ? sw.res->all : -1) : i == V_MISS ? (sw.snap ? sw.snap->all_miss : 0) : sw.snap->nfold;
            if (c >= 0) _snwprintf(t, 200, L"%ls %ls", TX(FT_T_HITS + i), num(c)); else _snwprintf(t, 200, L"%ls", TX(FT_T_HITS + i));
            b = add_btn(B_HITS + i, K_TAB, sw.view == i, t);
            SetRect(&b->r, x, y, x + btn_w(b), y + bh);
            x = b->r.right + S(4);
        }
        { Btn *b = add_btn(sw.busy ? B_STOP : B_CHECK, K_PLAIN, 0, TX(sw.busy ? FT_STOP : FT_CHECK)); SetRect(&b->r, w - m - btn_w(b), y, w - m, y + bh); }
        y += bh + S(8);
        SetRect(&sw.r_status, m, y, w - m, y + sw.line);
        y += sw.line + S(6);
    } else SetRect(&sw.r_status, 0, 0, 0, 0);
    SetRect(&sw.r_bar, m, y, w - m, y + S(3));
    y += S(3) + S(5);
    SetRectEmpty(&sw.r_note);
    if (any && sw.view != V_FOLD && note_text(note, 400)) {
        int nx = w - m - S(8);
        SetRect(&sw.r_note, m, y, w - m, y + bh);
        if (scans_to_read()) { Btn *b = add_btn(B_SCANS, K_LINK, 0, TX(FT_READ_SCANS)); SetRect(&b->r, nx - btn_w(b), y, nx, y + bh); nx = b->r.left; }
        if (sw.view != V_MISS) { Btn *b = add_btn(B_SEE, K_LINK, 0, TX(FT_N_SEE)); SetRect(&b->r, nx - btn_w(b), y, nx, y + bh); }
        y += bh + S(8);
    }
    SetRectEmpty(&sw.r_sum);
    if (any && sw.view == V_HITS && sw.res && sw.res->nhit) {
        Btn *b = add_btn(B_SORT, K_LINK, 0, TX(FT_SORT_TIME + sw.sort));
        SetRect(&sw.r_sum, m, y, w - m, y + sw.line + S(4));
        SetRect(&b->r, w - m - btn_w(b), y, w - m, y + sw.line + S(4));
        y = sw.r_sum.bottom + S(4);
    } else if (any && sw.view == V_FOLD) {
        Btn *b = add_btn(B_ADD, K_PRIMARY, 0, TX(FT_ADD)), *c;
        SetRect(&b->r, m, y, m + btn_w(b), y + bh);
        c = add_btn(B_CLEAR, K_PLAIN, sw.armed, TX(sw.armed ? FT_CLEAR_SURE : FT_CLEAR));
        SetRect(&c->r, w - m - btn_w(c), y, w - m, y + bh);
        y += bh + S(8);
    } else if (any && sw.view == V_MISS && sw.snap->all_miss > sw.snap->nmiss) { SetRect(&sw.r_sum, m, y, w - m, y + sw.line + S(4)); y = sw.r_sum.bottom + S(4); }
    SetRect(&sw.r_help, m, sw.h - sw.line - S(10), w - m, sw.h - S(8));
    if (any && sw.view == V_FOLD) sw.r_help.top -= 2 * sw.line + S(8);         /* room for the sentence about when files are read */
    if (any) {
        MoveWindow(sw.list, m, y, w - 2 * m > 1 ? w - 2 * m : 1, sw.r_help.top - S(8) - y > 1 ? sw.r_help.top - S(8) - y : 1, TRUE);
        if (!IsWindowVisible(sw.list)) ShowWindow(sw.list, SW_SHOWNA);
    } else {
        ShowWindow(sw.list, SW_HIDE);
        if (sw.snap && !sw.busy) {
            Btn *b = NULL;
            if (!broken()) b = add_btn(B_ADD, K_PRIMARY, 0, TX(FT_ADD));
            else if (!strcmp(sw.snap->code, "INDEX_FOREIGN") || !strcmp(sw.snap->code, "INDEX_DAMAGED")) b = add_btn(B_CLEAR, K_PLAIN, sw.armed, TX(sw.armed ? FT_CLEAR_SURE : FT_CLEAR));
            if (b) SetRect(&b->r, m, y + S(24) + sw.line * 9, m + btn_w(b), y + S(24) + sw.line * 9 + bh);
        }
    }
    { int eh = sw.line + S(1); MoveWindow(sw.edit, sw.r_edit.left + S(6), sw.r_edit.top + (sw.r_edit.bottom - sw.r_edit.top - eh) / 2, w - 2 * m - S(12) > 1 ? w - 2 * m - S(12) : 1, eh, TRUE); }
    if (sw.fbtn >= sw.nbtn) sw.fbtn = sw.nbtn - 1;
    sync_scroll();
    repaint();
}

/* ------------------------------------------------------------------ painting */

static void fill(HDC dc, const RECT *r, COLORREF c) { HBRUSH b = CreateSolidBrush(c); FillRect(dc, r, b); DeleteObject(b); }
static void box(HDC dc, const RECT *r, COLORREF c) { HBRUSH b = CreateSolidBrush(c); FrameRect(dc, r, b); DeleteObject(b); }
static void put(HDC dc, const wchar_t *t, RECT r, COLORREF c, UINT flags, HFONT f)
{
    HGDIOBJ old = SelectObject(dc, f ? f : sw.font);
    SetTextColor(dc, c);
    if (flags & DT_WORDBREAK) ui_drawtext(dc, t, -1, &r, flags | DT_NOPREFIX); else DrawTextW(dc, t, -1, &r, flags | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(dc, old);
}

static void paint_btn(HDC dc, const Btn *b, int i)
{
    int hot = sw.hot == i, down = sw.down == i && hot;
    COLORREF fg = th(TC_TEXT);
    if (b->kind == K_PRIMARY) { fill(dc, &b->r, th(TC_PRIMARY)); fg = th(TC_PRIMARY_TEXT); }
    else if (b->kind == K_TAB) { fill(dc, &b->r, th(b->on ? TC_SEL : hot ? TC_BAR_HOT : TC_FIELD)); }
    else if (b->kind == K_LINK) fg = th(TC_LINK);
    else { fill(dc, &b->r, th(down ? TC_BAR_DOWN : hot ? TC_BAR_HOT : TC_BAR)); box(dc, &b->r, th(b->on ? TC_ERR : TC_LINE)); if (b->on) fg = th(TC_ERR); }
    put(dc, b->text, b->r, fg, DT_CENTER, b->kind == K_PRIMARY || (b->kind == K_TAB && b->on) ? sw.bold : NULL);
    if (sw.fbtn == i && app_focus_hwnd() == sw.hwnd) { RECT r = b->r; InflateRect(&r, -S(2), -S(2)); box(dc, &r, b->kind == K_PRIMARY ? th(TC_PRIMARY_TEXT) : th(TC_ACCENT)); }
}

static void status_text(wchar_t *out, size_t n)
{
    const mk_ix_progress *p = &sw.prog;
    out[0] = 0;
    if (sw.closing) { _snwprintf(out, n, L"%ls", TX(FT_CLOSING)); return; }
    if (sw.said[0]) { _snwprintf(out, n, L"%ls", sw.said); return; }
    if (sw.busy) {
        wchar_t now[300] = L"";
        MultiByteToWideChar(CP_UTF8, 0, base_name(p->now), -1, now, 300);
        now[299] = 0;
        if (p->phase == MK_IX_WALK) _snwprintf(out, n, TX(FT_S_WALK), num(p->found));
        else if (p->phase == MK_IX_READ || p->phase == MK_IX_PICTURES) _snwprintf(out, n, TX(p->phase == MK_IX_READ ? FT_S_READ : FT_S_PICT), num(p->done), num(p->todo), now);
        else _snwprintf(out, n, L"%ls", TX(p->phase == MK_IX_TIDY ? FT_S_TIDY : FT_S_BEGIN));
        out[n - 1] = 0;
        return;
    }
    if (sw.stopped) { _snwprintf(out, n, L"%ls", TX(FT_S_STOPPED)); return; }
    if (sw.snap) {
        const mk_ix_sums *s = &sw.snap->sum;
        wchar_t at[60];
        size_t u;
        _snwprintf(out, n, TX(FT_S_ALL), num(s->files - unread_files()), num(sw.snap->pages));
        u = wcslen(out);
        when_text(sw.snap->last.ended, at, 60);
        _snwprintf(out + u, n - u, L" · ");
        u = wcslen(out);
        if (at[0]) _snwprintf(out + u, n - u, TX(FT_S_CHECKED), at); else _snwprintf(out + u, n - u, L"%ls", TX(FT_S_NEVER));
    }
    out[n - 1] = 0;
}

static void paint_frame(HDC target)
{
    RECT all = {0, 0, sw.w, sw.h}, t;
    HDC dc = CreateCompatibleDC(target);
    HBITMAP bmp = CreateCompatibleBitmap(target, sw.w > 0 ? sw.w : 1, sw.h > 0 ? sw.h : 1), old = (HBITMAP)SelectObject(dc, bmp);
    wchar_t s[500];
    int i;
    SetBkMode(dc, TRANSPARENT);
    fill(dc, &all, th(TC_FIELD));
    box(dc, &sw.r_edit, app_focus_hwnd() == sw.edit ? th(TC_ACCENT) : th(TC_EDGE));
    if (have_folders()) {
        status_text(s, 500);
        put(dc, s, sw.r_status, sw.said[0] && sw.said_bad ? th(TC_ERR) : th(TC_TEXT2), DT_LEFT | DT_END_ELLIPSIS, NULL);
        if (sw.busy && sw.prog.todo > 0 && (sw.prog.phase == MK_IX_READ || sw.prog.phase == MK_IX_PICTURES)) {
            fill(dc, &sw.r_bar, th(TC_ROW_LINE));
            t = sw.r_bar;
            t.right = t.left + MulDiv(t.right - t.left, sw.prog.done, sw.prog.todo);
            fill(dc, &t, th(TC_ACCENT));
        }
        if (!IsRectEmpty(&sw.r_note)) {
            int right = sw.r_note.right - S(8);
            note_text(s, 500);
            fill(dc, &sw.r_note, th(TC_NOTE));
            for (i = 0; i < sw.nbtn; i++) if ((sw.btn[i].id == B_SCANS || sw.btn[i].id == B_SEE) && sw.btn[i].r.left < right) right = sw.btn[i].r.left;
            t = sw.r_note; t.left += S(8); t.right = right - S(8);
            put(dc, s, t, th(TC_NOTE_TEXT), DT_LEFT | DT_END_ELLIPSIS, NULL);
        }
        if (!IsRectEmpty(&sw.r_sum) && sw.view == V_HITS && sw.res) {
            size_t u;
            if (sw.res->all > sw.res->nhit) _snwprintf(s, 500, TX(FT_R_MORE), num(sw.res->all), num(sw.res->nhit)); else if (sw.res->places) _snwprintf(s, 500, TX(FT_R_FOUND), num(sw.res->all), num(sw.res->places)); else _snwprintf(s, 500, TX(FT_FOLD_FILES), num(sw.res->all));
            u = wcslen(s);
            if (sw.res->sum.unread) _snwprintf(s + u, 500 - u, TX(FT_R_UNREAD), num(sw.res->sum.unread));
            put(dc, s, sw.r_sum, th(TC_TEXT2), DT_LEFT | DT_END_ELLIPSIS, NULL);
        } else if (!IsRectEmpty(&sw.r_sum)) { _snwprintf(s, 500, TX(FT_M_MORE), num(sw.snap->all_miss), num(sw.snap->nmiss)); put(dc, s, sw.r_sum, th(TC_TEXT2), DT_LEFT | DT_END_ELLIPSIS, NULL); }
        if (sw.view == V_FOLD) {
            t = sw.r_help; t.bottom = t.top + 2 * sw.line + S(4);
            put(dc, TX(FT_FOLD_NOTE), t, th(TC_TEXT2), DT_LEFT | DT_WORDBREAK, NULL);
        }
        t = sw.r_help; t.top = t.bottom - sw.line - S(2);
        if (sw.view == V_MISS && sw.snap->last.denied) {
            wchar_t w[300];
            MultiByteToWideChar(CP_UTF8, 0, sw.snap->last.first_denied, -1, w, 300); w[299] = 0;
            _snwprintf(s, 500, TX(FT_M_DENIED), num(sw.snap->last.denied), w);
        } else if (sw.view == V_MISS && sw.snap->last.hidden) _snwprintf(s, 500, TX(FT_M_HIDDEN), num(sw.snap->last.hidden));
        else _snwprintf(s, 500, L"%ls", TX(FT_H_HELP + sw.view));
        put(dc, s, t, th(TC_TEXT2), DT_LEFT | DT_END_ELLIPSIS, NULL);
    } else if (sw.snap) {                                        /* no folder yet, or an index that cannot be used */
        RECT a = {S(16), sw.r_bar.bottom + S(20), sw.w - S(16) < S(16) + S(620) ? sw.w - S(16) : S(16) + S(620), sw.h};
        if (broken()) put(dc, !strcmp(sw.snap->code, "NO_DATA") ? TX(FT_NO_DATA) : error_text(sw.snap->code, sw.snap->msg), a, th(TC_ERR), DT_LEFT | DT_WORDBREAK, NULL);
        else {
            t = a; t.bottom = t.top + sw.line * 2;
            put(dc, sw.busy ? TX(FT_S_BEGIN) : TX(FT_INTRO), t, th(TC_TEXT), DT_LEFT, sw.big);
            a.top = t.bottom + S(4);
            put(dc, sw.said[0] ? sw.said : TX(FT_INTRO2), a, sw.said[0] && sw.said_bad ? th(TC_ERR) : th(TC_TEXT2), DT_LEFT | DT_WORDBREAK, NULL);
        }
    }
    for (i = 0; i < sw.nbtn; i++) paint_btn(dc, &sw.btn[i], i);
    BitBlt(target, 0, 0, sw.w, sw.h, dc, 0, 0, SRCCOPY);
    SelectObject(dc, old);
    DeleteObject(bmp);
    DeleteDC(dc);
}

static wchar_t *part(const char *s, int from, int to)          /* bytes [from, to) of a UTF-8 text */
{
    int n = to - from, c = n > 0 ? MultiByteToWideChar(CP_UTF8, 0, s + from, n, NULL, 0) : 0;
    wchar_t *w = (wchar_t *)malloc(((size_t)c + 1) * sizeof *w);
    if (!w) return NULL;
    if (c) MultiByteToWideChar(CP_UTF8, 0, s + from, n, w, c);
    w[c] = 0;
    return w;
}

static int extent(HDC dc, const wchar_t *t, int n) { SIZE z = {0, 0}; if (n > 0) GetTextExtentPoint32W(dc, t, n, &z); return z.cx; }

/* The line around a hit, with the hit marked. When it is too long its beginning goes, never the hit. */
static void paint_around(HDC dc, const mk_ix_hit *h, RECT r)
{
    int len = (int)strlen(h->around), from = h->from, to = h->to;
    wchar_t *a, *b, *c;
    const wchar_t *p;
    int x = r.left, wb, wa, room = r.right - r.left;
    HGDIOBJ old;
    if (from < 0 || to < from || to > len) from = to = 0;
    a = part(h->around, 0, from); b = part(h->around, from, to); c = part(h->around, to, len);
    old = SelectObject(dc, sw.font);
    if (a && b && c) {
        p = a;
        wb = extent(dc, b, (int)wcslen(b));
        wa = extent(dc, a, (int)wcslen(a));
        if (wb > room) wb = room;
        if (wa + wb > room * 2 / 3 && wa > room / 3) {            /* drop words from the front until the hit stands well inside */
            int dots = extent(dc, L"…", 1);
            while (*p && extent(dc, p, (int)wcslen(p)) + dots > room / 3) p++;
            if (p > a && *p >= 0xDC00 && *p <= 0xDFFF) p++;
            { RECT t = r; put(dc, L"…", t, th(TC_TEXT2), DT_LEFT, NULL); x += dots; }
        }
        { RECT t = r; t.left = x; put(dc, p, t, th(TC_TEXT), DT_LEFT, NULL); x += extent(dc, p, (int)wcslen(p)); }
        if (b[0]) {
            RECT t = r;
            t.left = x; t.right = x + wb < r.right ? x + wb : r.right;
            fill(dc, &t, th(TC_BADGE));
            put(dc, b, t, th(TC_TEXT), DT_LEFT | DT_END_ELLIPSIS, NULL);
            x = t.right;
        }
        if (x < r.right) { RECT t = r; t.left = x; put(dc, c, t, th(TC_TEXT), DT_LEFT | DT_END_ELLIPSIS, NULL); }
    }
    SelectObject(dc, old);
    free(a); free(b); free(c);
}

static void where_text(const mk_ix_hit *h, wchar_t *out, size_t n)      /* "3쪽 · 5곳" */
{
    int page = h->page;
    if (h->hits == 0) { _snwprintf(out, n, L"%ls", TX(FT_P_NAME)); return; }
    if (page == 0) _snwprintf(out, n, L"%ls", TX(FT_P_OUTSIDE)); else _snwprintf(out, n, TX(h->aside ? FT_P_NOTE : FT_P_PAGE), page);
    if (h->hits > 1) {
        size_t u = wcslen(out);
        _snwprintf(out + u, n - u, L" · ");
        u = wcslen(out);
        _snwprintf(out + u, n - u, TX(FT_P_PLACES), num(h->hits));
    }
    out[n - 1] = 0;
}

static void miss_text(const Miss *m, wchar_t *out, size_t n)
{
    switch (m->state) {
    case MK_IX_SCAN: _snwprintf(out, n, TX(m->ocr ? FT_M_SCAN_READ : FT_M_SCAN), num(m->scans), num(m->pages)); break;
    case MK_IX_LOCKED: _snwprintf(out, n, L"%ls", TX(FT_M_LOCKED)); break;
    case MK_IX_AWAY: _snwprintf(out, n, L"%ls", TX(FT_M_AWAY)); break;
    case MK_IX_FAILED: {
        const char *ko = mk_error_text_ko(m->why);
        const wchar_t *w = err_text(m->why);
        if (!strcmp(m->why, "TIMEOUT")) _snwprintf(out, n, L"%ls", TX(FT_WHERE_TIMEOUT));
        else if (!strcmp(m->why, "CRASHED")) _snwprintf(out, n, L"%ls", TX(FT_WHERE_CRASHED));
        else if (w && w[0] && !wcschr(w, L'%')) _snwprintf(out, n, L"%ls", w);
        else if (ui_is_ko() && ko && ko[0]) MultiByteToWideChar(CP_UTF8, 0, ko, -1, out, (int)n);
        else _snwprintf(out, n, L"%ls (%hs)", TX(FT_M_FAILED), m->why);
        break;
    }
    default: _snwprintf(out, n, TX(FT_M_PAGES), num(m->bad), num(m->pages)); break;
    }
    out[n - 1] = 0;
}

static void dir_text(const char *path, wchar_t *out, int n) { char *d = _strdup(path); if (d) { char *b = d + (base_name(d) - d); if (b > d) b[-1] = 0; MultiByteToWideChar(CP_UTF8, 0, d, -1, out, n); out[n - 1] = 0; free(d); } else out[0] = 0; }

static RECT fold_zone(const RECT *row, int what)                /* 0 the check box with its label, 1 "빼기" */
{
    RECT r = *row;
    int y = row->top + S(8) + sw.line;
    if (what == 0) { SetRect(&r, row->left + S(10), y, row->left + S(10) + sw.line + S(6) + text_w(sw.font, TX(FT_OCR)), y + sw.line + S(2)); return r; }
    SetRect(&r, row->right - S(10) - text_w(sw.font, TX(FT_REMOVE)) - S(12), row->top + S(6), row->right - S(6), row->top + S(6) + sw.line + S(4));
    return r;
}

static void paint_row(HDC dc, int i, RECT r)
{
    wchar_t w[1100], extra[200];
    RECT t;
    int selected = i == sw.sel;
    if (selected) fill(dc, &r, th(TC_SEL));
    t = r; t.top = t.bottom - 1; fill(dc, &t, th(TC_ROW_LINE));
    r.top += S(7); t = r; t.left += S(10); t.right -= S(10);
    if (sw.view == V_HITS) {
        const mk_ix_hit *h = &sw.res->hit[i];
        wchar_t when[60];
        RECT q;
        int ew;
        where_text(h, extra, 200);
        ew = text_w(sw.font, extra) + S(12);
        when_text(h->f.mtime, when, 60);
        q = t; q.bottom = q.top + sw.line; q.left = q.right - ew;
        put(dc, extra, q, th(TC_LINK), DT_RIGHT, NULL);
        MultiByteToWideChar(CP_UTF8, 0, base_name(h->f.path), -1, w, 1100); w[1099] = 0;
        q = t; q.bottom = q.top + sw.line; q.right -= ew;
        put(dc, w, q, th(TC_TEXT), DT_LEFT | DT_END_ELLIPSIS, sw.bold);
        q.top = q.bottom + S(3); q.bottom = q.top + sw.line; q.right = t.right;
        if (h->around && h->around[0]) { paint_around(dc, h, q); q.top = q.bottom + S(2); q.bottom = q.top + sw.line; }      /* only the name has it: the folder comes at once */
        ew = text_w(sw.font, when) + S(12);
        { RECT z = q; z.left = z.right - ew; put(dc, when, z, th(TC_TEXT2), DT_RIGHT, NULL); }
        q.right -= ew;
        dir_text(h->f.path, w, 1100);
        put(dc, w, q, th(TC_TEXT2), DT_LEFT | DT_PATH_ELLIPSIS, NULL);
    } else if (sw.view == V_MISS) {
        const Miss *m = &sw.snap->miss[i];
        RECT q = t;
        int nw;
        MultiByteToWideChar(CP_UTF8, 0, m->name, -1, w, 1100); w[1099] = 0;
        q.bottom = q.top + sw.line;
        nw = text_w(sw.bold, w);
        if (nw > (t.right - t.left) * 55 / 100) nw = (t.right - t.left) * 55 / 100;
        q.right = q.left + nw + S(4);
        put(dc, w, q, th(TC_TEXT), DT_LEFT | DT_END_ELLIPSIS, sw.bold);
        miss_text(m, extra, 200);
        q.left = q.right + S(12); q.right = t.right;
        put(dc, extra, q, m->state == MK_IX_FAILED ? th(TC_ERR) : th(TC_TEXT), DT_RIGHT | DT_END_ELLIPSIS, NULL);
        q = t; q.top += sw.line + S(3); q.bottom = q.top + sw.line;
        dir_text(m->path, w, 1100);
        put(dc, w, q, th(TC_TEXT2), DT_LEFT | DT_PATH_ELLIPSIS, NULL);
    } else {
        const Fold *f = &sw.snap->fold[i];
        RECT row = r, z, q = t;
        row.top -= S(7);
        z = fold_zone(&row, 1);
        q.bottom = q.top + sw.line; q.right = z.left - S(8);
        MultiByteToWideChar(CP_UTF8, 0, f->path, -1, w, 1100); w[1099] = 0;
        put(dc, w, q, th(TC_TEXT), DT_LEFT | DT_PATH_ELLIPSIS, sw.bold);
        put(dc, TX(FT_REMOVE), z, th(TC_LINK), DT_CENTER, NULL);
        z = fold_zone(&row, 0);
        q = z; q.right = q.left + sw.line; InflateRect(&q, -S(2), -S(2)); q.bottom = q.top + (q.right - q.left);
        fill(dc, &q, th(f->ocr ? TC_PRIMARY : TC_FIELD)); box(dc, &q, th(f->ocr ? TC_PRIMARY : TC_EDGE));
        if (f->ocr) put(dc, L"✓", q, th(TC_PRIMARY_TEXT), DT_CENTER, NULL);
        z.left += sw.line + S(4);
        put(dc, TX(FT_OCR), z, th(TC_TEXT), DT_LEFT, NULL);
        if (f->gone) _snwprintf(extra, 200, L"%ls", TX(FT_FOLD_GONE)); else _snwprintf(extra, 200, TX(FT_FOLD_FILES), num(f->files));
        q = z; q.left = z.right + S(16); q.right = t.right;
        put(dc, extra, q, th(f->gone ? TC_ERR : TC_TEXT2), DT_LEFT | DT_END_ELLIPSIS, NULL);
    }
}

static void paint_list(HDC target)
{
    RECT all, t;
    HDC dc = CreateCompatibleDC(target);
    HBITMAP bmp, old;
    int i, n = rows(), h = row_h();
    GetClientRect(sw.list, &all);
    bmp = CreateCompatibleBitmap(target, all.right > 0 ? all.right : 1, all.bottom > 0 ? all.bottom : 1);
    old = (HBITMAP)SelectObject(dc, bmp);
    SetBkMode(dc, TRANSPARENT);
    fill(dc, &all, th(TC_FIELD));
    for (i = h > 0 ? sw.top / h : 0; i < n && i * h - sw.top < all.bottom; i++) { SetRect(&t, 0, i * h - sw.top, all.right, (i + 1) * h - sw.top); paint_row(dc, i, t); }
    if (n == 0) {
        wchar_t s[900] = L"";
        COLORREF c = th(TC_TEXT2);
        t = all; t.top += S(28); t.left += S(10); t.right -= S(10);
        if (sw.view == V_MISS) { if (!sw.busy) _snwprintf(s, 900, L"%ls", TX(FT_M_NONE)); }
        else if (sw.view == V_HITS && sw.waiting) { if (app_ms() - sw.t_wait > 300) _snwprintf(s, 900, L"%ls", TX(FT_R_WAIT)); }
        else if (sw.view == V_HITS && sw.res && sw.res->code[0]) { _snwprintf(s, 900, L"%ls", error_text(sw.res->code, sw.res->msg)); c = th(TC_ERR); }
        else if (sw.view == V_HITS && sw.res) {
            wchar_t *q = app_utf8_to_w(sw.res->query);
            int un = unread_files();
            size_t u;
            _snwprintf(s, 900, TX(FT_R_NONE), q ? q : L"", ui_josa(q ? q : L"", L"이/가"));          /* the English sentence takes the first only */
            u = wcslen(s);
            if (un) { _snwprintf(s + u, 900 - u, L"\n\n"); u = wcslen(s); _snwprintf(s + u, 900 - u, TX(FT_R_NONE_BUT), num(un)); }
            free(q);
        } else if (sw.view == V_HITS) _snwprintf(s, 900, L"%ls", TX(FT_H_EMPTY));
        s[899] = 0;
        put(dc, s, t, c, DT_LEFT | DT_WORDBREAK, NULL);
    }
    BitBlt(target, 0, 0, all.right, all.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, old);
    DeleteObject(bmp);
    DeleteDC(dc);
}

/* ------------------------------------------------------------------ actions */

static void say(const wchar_t *t, int bad) { _snwprintf(sw.said, 400, L"%ls", t); sw.said[399] = 0; sw.said_bad = bad; repaint(); }
static void unsay(void) { sw.said[0] = 0; }

static const char *row_path(int i)
{
    if (i < 0 || i >= rows()) return NULL;
    return sw.view == V_HITS ? sw.res->hit[i].f.path : sw.view == V_MISS ? sw.snap->miss[i].path : sw.snap->fold[i].path;
}

static void ensure_visible(void)
{
    int h = row_h(), ph = list_h();
    if (sw.sel < 0) return;
    if (sw.sel * h < sw.top) sw.top = sw.sel * h;
    if ((sw.sel + 1) * h > sw.top + ph) sw.top = (sw.sel + 1) * h - ph;
    sync_scroll();
}

static void select_row(int i)
{
    int n = rows();
    if (i >= n) i = n - 1;
    if (i < 0) i = n ? 0 : -1;
    sw.sel = i;
    sw.armed = 0;
    ensure_visible();
    repaint();
}

static void show_view(int v)
{
    if (!have_folders()) v = V_FOLD;
    sw.view = v; sw.top = 0; sw.sel = rows() ? 0 : -1; sw.armed = 0;
    layout();
}

static int by_order(const void *a, const void *b)
{
    const mk_ix_hit *x = (const mk_ix_hit *)a, *y = (const mk_ix_hit *)b;
    if (sw.sort == 1 && x->hits != y->hits) return x->hits > y->hits ? -1 : 1;
    if (sw.sort == 2) { int d = _stricmp(base_name(x->f.path), base_name(y->f.path)); if (d) return d; }
    if (sw.sort != 2 && x->f.mtime != y->f.mtime) return x->f.mtime > y->f.mtime ? -1 : 1;
    return strcmp(x->f.path, y->f.path);
}

static void sort_hits(void)                                     /* the row that is selected stays selected */
{
    char *keep = sw.view == V_HITS && row_path(sw.sel) ? _strdup(row_path(sw.sel)) : NULL;
    int i;
    if (!sw.res || !sw.res->nhit) { free(keep); return; }
    qsort(sw.res->hit, (size_t)sw.res->nhit, sizeof *sw.res->hit, by_order);
    if (keep) for (i = 0; i < sw.res->nhit; i++) if (!strcmp(sw.res->hit[i].f.path, keep)) { sw.sel = i; break; }
    free(keep);
}

static void start_search(void)
{
    wchar_t t[260];
    int n, comp;
    char *u;
    KillTimer(sw.hwnd, T_TYPE);
    GetWindowTextW(sw.edit, t, 260);
    n = (int)wcslen(t);
    comp = ui_edit_comp_len(sw.edit);                           /* a syllable that is still being composed is not a word yet */
    if (comp > n) comp = n;
    n -= comp; t[n] = 0;
    while (n > 0 && iswspace(t[n - 1])) t[--n] = 0;
    if (!(u = app_w_to_utf8(t))) return;
    if (!u[0]) {
        sw.serial++; sw.waiting = 0;
        result_free(sw.res); sw.res = NULL;
        sw.r_abort = 1;
        layout();
    } else if (sw.dir) {
        if (sw.view != V_HITS && have_folders()) show_view(V_HITS);
        sw.waiting = 1; sw.t_wait = app_ms();
        ask_search(u, ++sw.serial);
        SetTimer(sw.hwnd, T_TICK, 320, NULL);
    }
    free(u);
}

static void search_again(void) { sw.again = sw.waiting; if (sw.res && !sw.waiting) { sw.waiting = 1; sw.t_wait = app_ms(); ask_search(sw.res->query, ++sw.serial); } }      /* the index has changed: the same words once more */
void sw_text_changed(void) { if (sw.hwnd) { unsay(); SetTimer(sw.hwnd, T_TYPE, TYPE_MS, NULL); } }

static void open_row(int folder)
{
    const char *p = row_path(sw.sel);
    wchar_t *w;
    if (!p || sw.view == V_FOLD) return;
    if (folder) {
        wchar_t args[1200];
        snprintf(sw.last_open, sizeof sw.last_open, "folder %s", p);
        if (st_active() || !(w = app_utf8_to_w(p))) return;
        _snwprintf(args, 1200, L"/select,\"%ls\"", w); args[1199] = 0;
        ShellExecuteW(NULL, L"open", L"explorer.exe", args, NULL, SW_SHOWNORMAL);
        free(w);
        return;
    }
    {
        const mk_ix_hit *h = sw.view == V_HITS ? &sw.res->hit[sw.sel] : NULL;
        wchar_t *f = h && h->found && h->found[0] && h->hits ? app_utf8_to_w(h->found) : NULL;
        snprintf(sw.last_open, sizeof sw.last_open, "%d %s", h ? h->page : 0, base_name(p));
        sw.nopen++;
        SetEnvironmentVariableW(SW_ENV, f ? f : NULL);           /* not on the command line: see search_win.h */
        home_spawn(p, h ? h->page : 0, 0);
        SetEnvironmentVariableW(SW_ENV, NULL);
        free(f);
    }
}

static void copy_path(void)
{
    const char *p = row_path(sw.sel);
    wchar_t *w = p ? app_utf8_to_w(p) : NULL;
    HGLOBAL g;
    if (!w) return;
    if (st_active()) { app_clip_set(w); free(w); return; }
    if (OpenClipboard(sw.hwnd)) {
        size_t n = (wcslen(w) + 1) * sizeof(wchar_t);
        EmptyClipboard();
        if ((g = GlobalAlloc(GMEM_MOVEABLE, n)) != NULL) { void *q = GlobalLock(g); if (q) { memcpy(q, w, n); GlobalUnlock(g); } if (!q || !SetClipboardData(CF_UNICODETEXT, g)) GlobalFree(g); }
        CloseClipboard();
    }
    free(w);
}

static wchar_t *ask_folder(void)                                /* malloc'd; NULL: none chosen */
{
    IFileOpenDialog *d = NULL;
    IShellItem *it = NULL;
    wchar_t *out = NULL, *p = NULL;
    FILEOPENDIALOGOPTIONS fo = 0;
    if (FAILED(CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER, &IID_IFileOpenDialog, (void **)&d))) return NULL;
    IFileOpenDialog_GetOptions(d, &fo);
    IFileOpenDialog_SetOptions(d, fo | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR);
    IFileOpenDialog_SetTitle(d, TX(FT_ADD_ASK));
    if (SUCCEEDED(IFileOpenDialog_Show(d, sw.hwnd)) && SUCCEEDED(IFileOpenDialog_GetResult(d, &it)) && SUCCEEDED(IShellItem_GetDisplayName(it, SIGDN_FILESYSPATH, &p))) { out = _wcsdup(p); CoTaskMemFree(p); }
    if (it) IShellItem_Release(it);
    IFileOpenDialog_Release(d);
    return out;
}

static void add_folder(void)
{
    wchar_t *w = st_active() ? NULL : ask_folder();
    char *u = w ? app_w_to_utf8(w) : NULL;
    if (u) { unsay(); ask_job(J_ADD, u, 0); layout(); }
    free(u); free(w);
}

static void toggle_ocr(int i) { if (i >= 0 && i < rows() && sw.view == V_FOLD) { ask_job(J_ADD, sw.snap->fold[i].path, !sw.snap->fold[i].ocr); sw.snap->fold[i].ocr = !sw.snap->fold[i].ocr; repaint(); } }
static void remove_folder(int i) { if (i >= 0 && i < rows() && sw.view == V_FOLD) { ask_job(J_REMOVE, sw.snap->fold[i].path, 0); layout(); } }

static void press(int id)
{
    if (id != B_CLEAR) sw.armed = 0;
    if (id != B_SORT) unsay();
    switch (id) {
    case B_HITS: case B_MISS: case B_FOLD: show_view(id - B_HITS); break;
    case B_SEE: show_view(V_MISS); break;
    case B_CHECK: ask_update(1); layout(); break;
    case B_STOP: ask_stop(); layout(); break;
    case B_ADD: add_folder(); break;
    case B_SCANS: ask_job(J_SCANS, NULL, 0); layout(); break;
    case B_SORT: sw.sort = (sw.sort + 1) % 3; sort_hits(); ensure_visible(); layout(); break;
    case B_CLEAR:
        if (!sw.armed) sw.armed = 1;
        else { sw.armed = 0; result_free(sw.res); sw.res = NULL; sw.serial++; sw.waiting = 0; watch_stop(); ask_job(J_ERASE, NULL, 0); }
        layout();
        break;
    default: break;
    }
}

/* ------------------------------------------------------------------ keys */

static void focus_edit(void) { sw.fbtn = -1; app_set_focus(sw.edit); repaint(); }
static void focus_list(void) { sw.fbtn = -1; if (sw.sel < 0 && rows()) sw.sel = 0; app_set_focus(sw.list); repaint(); }
static void focus_btn(int i) { sw.fbtn = i; app_set_focus(sw.hwnd); repaint(); }

static int common_key(unsigned vk, int mods)
{
    if (vk == VK_F5) { if (!sw.busy) press(B_CHECK); return 1; }
    if ((mods & KM_CTRL) && vk == 'F') { focus_edit(); SendMessageW(sw.edit, EM_SETSEL, 0, -1); return 1; }
    if ((mods & KM_CTRL) && (vk == 'W' || vk == 'Q')) { PostMessageW(sw.hwnd, WM_CLOSE, 0, 0); return 1; }
    if ((mods & KM_CTRL) && vk >= '1' && vk <= '3' && have_folders()) { show_view((int)(vk - '1')); return 1; }
    return 0;
}

static int move_key(unsigned vk)
{
    int page = row_h() ? list_h() / row_h() : 1;
    if (page < 1) page = 1;
    switch (vk) {
    case VK_UP: select_row(sw.sel - 1); return 1;
    case VK_DOWN: select_row(sw.sel + 1); return 1;
    case VK_PRIOR: select_row(sw.sel - page); return 1;
    case VK_NEXT: select_row(sw.sel + page); return 1;
    default: return 0;
    }
}

int sw_edit_key(unsigned vk, int mods)
{
    if (common_key(vk, mods)) return 1;
    if (vk == VK_RETURN) {
        if (have_folders() && sw.view == V_HITS && sw.res && !sw.waiting && sw.sel >= 0 && !sw.said[0]) {      /* the words are searched already: Enter opens the first, or the one that was chosen */
            wchar_t t[260], *q = app_utf8_to_w(sw.res->query);
            size_t n;
            int same;
            GetWindowTextW(sw.edit, t, 260);
            for (n = wcslen(t); n > 0 && iswspace(t[n - 1]); n--) t[n - 1] = 0;
            same = q && !wcscmp(q, t);
            free(q);
            if (same) { open_row((mods & KM_CTRL) != 0); return 1; }
        }
        start_search();
        return 1;
    }
    if (vk == VK_ESCAPE) { if (GetWindowTextLengthW(sw.edit)) { SetWindowTextW(sw.edit, L""); start_search(); } else PostMessageW(sw.hwnd, WM_CLOSE, 0, 0); return 1; }
    if (vk == VK_TAB) { if (mods & KM_SHIFT) focus_btn(sw.nbtn - 1); else if (have_folders() && rows()) focus_list(); else if (sw.nbtn) focus_btn(0); return 1; }
    if (have_folders() && move_key(vk)) { focus_list(); return 1; }
    return 0;
}

static int list_key(unsigned vk, int mods)
{
    if (common_key(vk, mods) || move_key(vk)) return 1;
    switch (vk) {
    case VK_HOME: select_row(0); return 1;
    case VK_END: select_row(rows() - 1); return 1;
    case VK_RETURN: open_row((mods & KM_CTRL) != 0); return 1;
    case VK_SPACE: if (sw.view == V_FOLD) toggle_ocr(sw.sel); return 1;
    case VK_DELETE: remove_folder(sw.sel); return 1;
    case VK_ESCAPE: focus_edit(); return 1;
    case VK_TAB: if (mods & KM_SHIFT) focus_edit(); else if (sw.nbtn) focus_btn(0); else focus_edit(); return 1;
    case 'C': if (mods & KM_CTRL) { copy_path(); return 1; } return 0;
    default: return 0;
    }
}

static int frame_key(unsigned vk, int mods)                     /* one of the buttons has the keyboard */
{
    if (common_key(vk, mods)) return 1;
    switch (vk) {
    case VK_TAB:
        if (mods & KM_SHIFT) { if (sw.fbtn > 0) focus_btn(sw.fbtn - 1); else if (have_folders() && rows()) focus_list(); else focus_edit(); }
        else if (sw.fbtn + 1 < sw.nbtn) focus_btn(sw.fbtn + 1); else focus_edit();
        return 1;
    case VK_RETURN: case VK_SPACE: if (sw.fbtn >= 0 && sw.fbtn < sw.nbtn) press(sw.btn[sw.fbtn].id); return 1;
    case VK_ESCAPE: focus_edit(); return 1;
    default: return 0;
    }
}

/* ------------------------------------------------------------------ answers of the threads */

static void on_snap(Snap *s)
{
    int first = sw.snap == NULL, had = have_folders(), changed = !sw.snap || sw.snap->last.ended != s->last.ended || memcmp(&sw.snap->sum, &s->sum, sizeof s->sum), watch = !same_folders(sw.snap, s);
    char *keep = sw.view != V_HITS && row_path(sw.sel) ? _strdup(row_path(sw.sel)) : NULL;
    int i;
    snap_free(sw.snap);
    sw.snap = s;
    sw.t_snap = app_ms();
    if (!have_folders()) sw.view = V_FOLD; else if (first && sw.view == V_FOLD) sw.view = V_HITS;
    if (had && !have_folders()) { result_free(sw.res); sw.res = NULL; }
    if (sw.view != V_HITS) {                                     /* the same file stays selected */
        int old = sw.sel;
        sw.sel = rows() ? (old < 0 ? 0 : old < rows() ? old : rows() - 1) : -1;
        if (keep) for (i = 0; i < rows(); i++) if (!strcmp(row_path(i), keep)) { sw.sel = i; break; }
    }
    free(keep);
    if (watch) watch_start(s);
    if (first && have_folders()) ask_update(0);                  /* the window has just been opened: what is new? */
    if (first && GetWindowTextLengthW(sw.edit)) start_search();
    else if (changed) search_again();
    layout();
}

static void on_result(Result *r)
{
    char *keep = NULL;
    int same = sw.res && !strcmp(sw.res->query, r->query), i, unread = r->sum.unread;
    if (r->serial != sw.serial) { result_free(r); return; }
    sw.waiting = 0;
    if (!strcmp(r->code, "INDEX_NONE")) { result_free(r); layout(); return; }
    if (same && sw.view == V_HITS && row_path(sw.sel)) keep = _strdup(row_path(sw.sel));
    result_free(sw.res);
    sw.res = r;
    if (sw.view == V_HITS) { sw.sel = r->nhit ? 0 : -1; if (!same) sw.top = 0; }
    if (r->nhit) qsort(r->hit, (size_t)r->nhit, sizeof *r->hit, by_order);
    if (keep) { for (i = 0; i < r->nhit; i++) if (!strcmp(r->hit[i].f.path, keep)) { sw.sel = i; break; } }
    free(keep);
    layout();
    if (sw.again) search_again();
    if (unread && !sw.busy && !sw.stopped) { ask_update(1); layout(); }
}

static void on_ended(Ended *e)
{
    int more;
    EnterCriticalSection(&sw.cs);
    more = sw.jobs != NULL || sw.w_update || sw.w_busy;
    LeaveCriticalSection(&sw.cs);
    memset(&sw.prog, 0, sizeof sw.prog);
    sw.busy = more;
    if (!e) { layout(); return; }                                /* out of memory */
    if (e->code[0]) say(error_text(e->code, e->msg), 1);
    else if (e->kind == J_ADD && e->rc == 2) say(TX(FT_ADDED_INSIDE), 0);
    if (!e->kind) sw.t_checked = app_ms();
    free(e);
    ask_snap();
    layout();
}

static void on_progress_msg(void)
{
    InterlockedExchange(&sw.prog_posted, 0);
    EnterCriticalSection(&sw.cs);
    sw.prog = sw.w_prog;
    LeaveCriticalSection(&sw.cs);
    if (sw.busy && app_ms() - sw.t_snap > LIVE_MS && sw.prog.phase >= MK_IX_READ) { sw.t_snap = app_ms(); ask_snap(); }      /* what has been read by now can be searched */
    InvalidateRect(sw.hwnd, &sw.r_status, FALSE);
    InvalidateRect(sw.hwnd, &sw.r_bar, FALSE);
}

/* ------------------------------------------------------------------ the two windows */

static int btn_at(int x, int y) { POINT p = {x, y}; int i; for (i = 0; i < sw.nbtn; i++) if (PtInRect(&sw.btn[i].r, p)) return i; return -1; }

static void make_fonts(void)
{
    NONCLIENTMETRICSW m;
    HDC dc;
    TEXTMETRICW tm;
    HGDIOBJ old;
    LOGFONTW lf;
    memset(&m, 0, sizeof m);
    m.cbSize = sizeof m;
    if (!SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof m, &m, 0, (UINT)sw.dpi)) { GetObjectW(GetStockObject(DEFAULT_GUI_FONT), sizeof lf, &lf); m.lfMessageFont = lf; }
    lf = m.lfMessageFont;
    if (sw.font) { DeleteObject(sw.font); DeleteObject(sw.bold); DeleteObject(sw.big); }
    sw.font = CreateFontIndirectW(&lf);
    lf.lfWeight = FW_SEMIBOLD;
    sw.bold = CreateFontIndirectW(&lf);
    lf.lfHeight = MulDiv(lf.lfHeight, 14, 10);
    sw.big = CreateFontIndirectW(&lf);
    dc = GetDC(sw.hwnd);
    old = SelectObject(dc, sw.font);
    GetTextMetricsW(dc, &tm);
    sw.line = tm.tmHeight + S(1);
    SelectObject(dc, old);
    ReleaseDC(sw.hwnd, dc);
}

static void on_scroll(int code)
{
    SCROLLINFO si;
    int ph = list_h(), t = sw.top;
    memset(&si, 0, sizeof si);
    si.cbSize = sizeof si; si.fMask = SIF_TRACKPOS;
    GetScrollInfo(sw.list, SB_VERT, &si);
    switch (code) {
    case SB_LINEUP: t -= row_h(); break;
    case SB_LINEDOWN: t += row_h(); break;
    case SB_PAGEUP: t -= ph; break;
    case SB_PAGEDOWN: t += ph; break;
    case SB_THUMBTRACK: case SB_THUMBPOSITION: t = si.nTrackPos; break;
    case SB_TOP: t = 0; break;
    case SB_BOTTOM: t = rows() * row_h(); break;
    default: return;
    }
    sw.top = t;
    sync_scroll();
    InvalidateRect(sw.list, NULL, FALSE);
}

static void context_menu(int x, int y)
{
    HMENU m;
    int c;
    if (sw.sel < 0 || sw.view == V_FOLD || st_active() || !(m = CreatePopupMenu())) return;
    AppendMenuW(m, MF_STRING, 1, TX(FT_OPEN));
    AppendMenuW(m, MF_STRING, 2, TX(FT_OPEN_FOLDER));
    AppendMenuW(m, MF_STRING, 3, TX(FT_COPY_PATH));
    c = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, x, y, 0, sw.hwnd, NULL);
    DestroyMenu(m);
    if (c == 1) open_row(0); else if (c == 2) open_row(1); else if (c == 3) copy_path();
}

static LRESULT CALLBACK list_proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: { PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps); paint_list(dc); EndPaint(h, &ps); return 0; }
    case WM_PRINTCLIENT: case WM_PRINT: paint_list((HDC)wp); return 0;
    case WM_SIZE: if (sw.list) { sync_scroll(); InvalidateRect(h, NULL, FALSE); } return 0;
    case WM_VSCROLL: on_scroll(LOWORD(wp)); return 0;
    case WM_GETDLGCODE: return DLGC_WANTARROWS | DLGC_WANTCHARS | DLGC_WANTALLKEYS;
    case WM_LBUTTONDOWN: {
        POINT p = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        int i = row_h() ? (p.y + sw.top) / row_h() : -1;
        if (i < 0 || i >= rows()) { focus_list(); return 0; }
        select_row(i);
        focus_list();
        if (sw.view == V_FOLD) {
            RECT r, a, b;
            GetClientRect(h, &r);
            r.top = i * row_h() - sw.top; r.bottom = r.top + row_h();
            a = fold_zone(&r, 0); b = fold_zone(&r, 1);
            if (PtInRect(&a, p)) toggle_ocr(i); else if (PtInRect(&b, p)) remove_folder(i);
        }
        return 0;
    }
    case WM_LBUTTONDBLCLK: if (sw.view != V_FOLD && row_h() && (GET_Y_LPARAM(lp) + sw.top) / row_h() == sw.sel) open_row(0); else SendMessageW(h, WM_LBUTTONDOWN, wp, lp); return 0;
    case WM_CONTEXTMENU: {
        POINT p = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        if (p.x == -1 && p.y == -1) { p.x = S(40); p.y = sw.sel * row_h() - sw.top + row_h() / 2; ClientToScreen(h, &p); }
        else { POINT q = p; int i; ScreenToClient(h, &q); i = row_h() ? (q.y + sw.top) / row_h() : -1; if (i < 0 || i >= rows()) return 0; select_row(i); }
        context_menu(p.x, p.y);
        return 0;
    }
    case WM_KEYDOWN: case WM_SYSKEYDOWN: if (list_key((unsigned)wp, app_mods())) return 0; break;
    case WM_CHAR:
        if (wp > 32 && wp != 127) {                              /* typing goes on in the box */
            wchar_t c[2] = {(wchar_t)wp, 0};
            focus_edit();
            SendMessageW(sw.edit, EM_SETSEL, 1000, 1000);
            SendMessageW(sw.edit, EM_REPLACESEL, TRUE, (LPARAM)c);
        }
        return 0;
    case WM_SETFOCUS: case WM_KILLFOCUS: InvalidateRect(sw.hwnd, NULL, FALSE); return 0;
    default: break;
    }
    return DefWindowProcW(h, m, wp, lp);
}

static void print_child(HWND c, HDC dc)
{
    RECT r;
    POINT o;
    int saved;
    if (!IsWindowVisible(c)) return;
    GetWindowRect(c, &r);
    o.x = r.left; o.y = r.top;
    ScreenToClient(sw.hwnd, &o);
    saved = SaveDC(dc);
    OffsetViewportOrgEx(dc, o.x, o.y, NULL);
    SendMessageW(c, WM_PRINT, (WPARAM)dc, PRF_CLIENT | PRF_ERASEBKGND);
    RestoreDC(dc, saved);
}

static int threads_start(void)
{
    sw.quit = 0;
    sw.r_wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    sw.w_wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    sw.reader = CreateThread(NULL, 0, reader_main, NULL, 0, NULL);
    sw.writer = CreateThread(NULL, 0, writer_main, NULL, 0, NULL);
    return sw.r_wake && sw.w_wake && sw.reader && sw.writer;
}

static int threads_stop(DWORD ms)                               /* 1: they have ended */
{
    HANDLE h[2] = {sw.reader, sw.writer};
    int ok;
    EnterCriticalSection(&sw.cs);
    sw.quit = 1; sw.r_abort = 1; sw.w_abort = 1;
    LeaveCriticalSection(&sw.cs);
    SetEvent(sw.r_wake); SetEvent(sw.w_wake);
    ok = WaitForMultipleObjects(2, h, TRUE, ms) != WAIT_TIMEOUT;
    if (ok) { CloseHandle(sw.reader); CloseHandle(sw.writer); CloseHandle(sw.r_wake); CloseHandle(sw.w_wake); sw.reader = sw.writer = sw.r_wake = sw.w_wake = NULL; }
    return ok;
}

static void take_query(const wchar_t *q)
{
    if (!q || !q[0]) return;
    SetWindowTextW(sw.edit, q);
    SendMessageW(sw.edit, EM_SETSEL, 0, -1);
    if (sw.snap) start_search();
}

static LRESULT CALLBACK frame_proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_CREATE:
        sw.hwnd = h;
        sw.dpi = (int)GetDpiForWindow(h);
        if (sw.dpi < 48) sw.dpi = 96;
        make_fonts();
        th_window(h);
        sw.list = CreateWindowExW(0, LIST_CLASS, L"", WS_CHILD | WS_VSCROLL | WS_CLIPSIBLINGS, 0, 0, 10, 10, h, NULL, GetModuleHandleW(NULL), NULL);
        sw.edit = ui_edit_create(h, ED_SEARCH, sw.dpi);
        if (!sw.list || !sw.edit) return -1;
        SendMessageW(sw.edit, WM_SETFONT, (WPARAM)sw.font, TRUE);
        SendMessageW(sw.edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELONG(S(4), S(4)));
        ImmAssociateContextEx(sw.list, NULL, 0);                 /* design 6.5: the letters of shortcuts work in Hangul mode */
        ImmAssociateContextEx(h, NULL, 0);
        th_control(sw.list, 0);
        return 0;
    case WM_CTLCOLOREDIT: case WM_CTLCOLORSTATIC: return th_ctlcolor((HDC)wp, 1);
    case WM_ERASEBKGND: return 1;
    case WM_SIZE: if (wp != SIZE_MINIMIZED) { sw.w = LOWORD(lp); sw.h = HIWORD(lp); layout(); } return 0;
    case WM_GETMINMAXINFO: { MINMAXINFO *mi = (MINMAXINFO *)lp; int d = sw.dpi ? sw.dpi : 96; mi->ptMinTrackSize.x = MulDiv(560, d, 96); mi->ptMinTrackSize.y = MulDiv(420, d, 96); return 0; }
    case WM_DPICHANGED: {
        const RECT *r = (const RECT *)lp;
        sw.dpi = LOWORD(wp);
        make_fonts();
        SendMessageW(sw.edit, WM_SETFONT, (WPARAM)sw.font, TRUE);
        SendMessageW(sw.edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELONG(S(4), S(4)));
        if (r) SetWindowPos(h, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        layout();
        return 0;
    }
    case WM_PAINT: { PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps); paint_frame(dc); EndPaint(h, &ps); return 0; }
    case WM_PRINT: case WM_PRINTCLIENT: paint_frame((HDC)wp); print_child(sw.edit, (HDC)wp); print_child(sw.list, (HDC)wp); return 0;
    case WM_COMMAND: if ((HWND)lp == sw.edit) { if (HIWORD(wp) == EN_CHANGE) sw_text_changed(); else if (HIWORD(wp) == EN_SETFOCUS || HIWORD(wp) == EN_KILLFOCUS) InvalidateRect(h, NULL, FALSE); } return 0;
    case WM_TIMER:
        if (wp == T_TYPE) start_search();
        else { KillTimer(h, T_TICK); if (sw.waiting) InvalidateRect(sw.list, NULL, FALSE); }
        return 0;
    case WM_MOUSEWHEEL: {
        UINT lines = 3;
        SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
        sw.top -= GET_WHEEL_DELTA_WPARAM(wp) * (lines == WHEEL_PAGESCROLL ? list_h() : (int)lines * sw.line * 3 / 2) / WHEEL_DELTA;
        sync_scroll();
        InvalidateRect(sw.list, NULL, FALSE);
        return 0;
    }
    case WM_MOUSEMOVE: {
        int i = btn_at(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        if (i != sw.hot) { TRACKMOUSEEVENT t = {sizeof t, TME_LEAVE, h, 0}; sw.hot = i; TrackMouseEvent(&t); InvalidateRect(h, NULL, FALSE); }
        return 0;
    }
    case WM_MOUSELEAVE: sw.hot = -1; InvalidateRect(h, NULL, FALSE); return 0;
    case WM_LBUTTONDOWN: sw.down = sw.hot = btn_at(GET_X_LPARAM(lp), GET_Y_LPARAM(lp)); if (sw.down < 0) sw.armed = 0; InvalidateRect(h, NULL, FALSE); return 0;
    case WM_LBUTTONUP: { int i = btn_at(GET_X_LPARAM(lp), GET_Y_LPARAM(lp)), d = sw.down; sw.down = -1; if (i >= 0 && i == d) press(sw.btn[i].id); else layout(); return 0; }
    case WM_GETDLGCODE: return DLGC_WANTARROWS | DLGC_WANTCHARS | DLGC_WANTALLKEYS;
    case WM_KEYDOWN: case WM_SYSKEYDOWN: if (frame_key((unsigned)wp, app_mods())) return 0; break;
    case WM_ACTIVATE: if (LOWORD(wp) != WA_INACTIVE && have_folders() && !sw.busy && !sw.stopped && app_ms() - sw.t_checked > AGAIN_MS) { ask_update(0); layout(); } break;      /* folders that cannot be watched (a network drive) */
    case WM_SETFOCUS: if (sw.fbtn < 0) app_set_focus(sw.edit); else InvalidateRect(h, NULL, FALSE); return 0;
    case WM_KILLFOCUS: InvalidateRect(h, NULL, FALSE); return 0;
    case WM_COPYDATA: {
        const COPYDATASTRUCT *c = (const COPYDATASTRUCT *)lp;
        if (c->dwData != COPY_SEARCH) return FALSE;
        if (!sw.quiet) { if (IsIconic(h)) ShowWindow(h, SW_RESTORE); SetForegroundWindow(h); }
        if (c->cbData >= sizeof(wchar_t) && c->cbData <= 600 && ((const wchar_t *)c->lpData)[c->cbData / sizeof(wchar_t) - 1] == 0) take_query((const wchar_t *)c->lpData);
        return TRUE;
    }
    case WM_SW_SNAP: on_snap((Snap *)lp); return 0;
    case WM_SW_RESULT: on_result((Result *)lp); return 0;
    case WM_SW_ENDED: on_ended((Ended *)lp); return 0;
    case WM_SW_PROG: on_progress_msg(); return 0;
    case WM_SW_CHANGED: if ((int)wp == sw.watch_serial && !sw.stopped && have_folders()) { ask_update(0); layout(); } return 0;
    case WM_CLOSE: sw.closing = 1; InvalidateRect(h, NULL, FALSE); UpdateWindow(h); DestroyWindow(h); return 0;
    case WM_DESTROY:
        sw.open = 0;
        watch_stop();
        RemovePropW(h, L"MeokIndex");
        if (sw.own) PostQuitMessage(0);
        return 0;
    default: break;
    }
    return DefWindowProcW(h, m, wp, lp);
}

static HANDLE index_mark(void)                                  /* which index a window shows, in the property that other processes read */
{
    unsigned long long k = 1469598103934665603ULL;
    const char *p;
    for (p = sw.dir ? sw.dir : ""; *p; p++) k = (k ^ (unsigned char)(*p >= 'A' && *p <= 'Z' ? *p + 32 : *p)) * 1099511628211ULL;
    return (HANDLE)(ULONG_PTR)(k | 1);
}

static BOOL CALLBACK find_window(HWND h, LPARAM lp)
{
    HWND *out = (HWND *)lp;
    wchar_t c[32];
    if (!GetClassNameW(h, c, 32) || wcscmp(c, SW_CLASS) || GetPropW(h, L"MeokIndex") != index_mark()) return TRUE;
    *out = h;
    return FALSE;
}

static int data_dir(void)
{
    const char *d = mk_global_data_dir();
    size_t n = strlen(d) + 8;
    free(sw.dir);
    sw.dir = NULL;
    if (d[0] && (sw.dir = (char *)malloc(n)) != NULL) snprintf(sw.dir, n, "%s\\index", d);
    return sw.dir != NULL;
}

static int create(int quiet)
{
    WNDCLASSEXW wc;
    DWORD style = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, ex = quiet ? WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW : 0;
    int g = (int)GetDpiForSystem(), at = quiet ? -32000 : CW_USEDEFAULT;
    RECT rc = {0, 0, 0, 0};
    if (g < 48) g = 96;
    InitializeCriticalSection(&sw.cs);
    InitializeCriticalSection(&sw.rx_cs);
    sw.quiet = quiet; sw.view = V_HITS; sw.sel = -1; sw.hot = sw.down = sw.fbtn = -1; sw.closing = 0;
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpfnWndProc = list_proc; wc.lpszClassName = LIST_CLASS; wc.style = CS_DBLCLKS;
    RegisterClassExW(&wc);
    wc.lpfnWndProc = frame_proc; wc.lpszClassName = SW_CLASS; wc.style = 0;
    wc.hIcon = (HICON)LoadImageW(wc.hInstance, MAKEINTRESOURCEW(1), IMAGE_ICON, 0, 0, LR_DEFAULTSIZE | LR_SHARED);
    RegisterClassExW(&wc);
    rc.right = MulDiv(880, g, 96); rc.bottom = MulDiv(660, g, 96);
    AdjustWindowRectExForDpi(&rc, style, FALSE, ex, (UINT)g);
    if (!CreateWindowExW(ex, SW_CLASS, TX(FT_TITLE), style, at, at, rc.right - rc.left, rc.bottom - rc.top, NULL, NULL, wc.hInstance, NULL) || !threads_start()) return 0;
    SetPropW(sw.hwnd, L"MeokIndex", index_mark());
    sw.open = 1;
    ask_snap();
    return 1;
}

int sw_main(int background)
{
    MSG m;
    HWND there = NULL;
    wchar_t q[260] = L"";
    DWORD qn = GetEnvironmentVariableW(SW_ENV, q, 260);
    if (qn >= 260) q[0] = 0;
    SetEnvironmentVariableW(SW_ENV, NULL);
    data_dir();
    EnumWindows(find_window, (LPARAM)&there);
    if (there) {                                                 /* one window for an index: it comes forward, with the words */
        COPYDATASTRUCT c;
        DWORD_PTR res = 0;
        DWORD owner = 0;
        GetWindowThreadProcessId(there, &owner);
        AllowSetForegroundWindow(owner);
        c.dwData = COPY_SEARCH; c.cbData = (DWORD)((wcslen(q) + 1) * sizeof(wchar_t)); c.lpData = q;
        if (SendMessageTimeoutW(there, WM_COPYDATA, 0, (LPARAM)&c, SMTO_ABORTIFHUNG, 3000, &res) && res) return 0;
    }
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    sw.own = 1;
    if (!create(background)) return 2;
    ShowWindow(sw.hwnd, background ? SW_SHOWNOACTIVATE : SW_SHOW);
    if (!background) SetFocus(sw.edit);
    take_query(q);
    while (GetMessageW(&m, NULL, 0, 0) > 0) { TranslateMessage(&m); DispatchMessageW(&m); }
    if (!threads_stop(8000)) TerminateProcess(GetCurrentProcess(), 0);      /* a file that cannot be let go of: the index is made to bear this (mk_index.c) */
    CoUninitialize();
    return (int)m.wParam;
}

void sw_open(void)
{
    if (sw.open) return;
    data_dir();
    if (!create(1)) return;
    ShowWindow(sw.hwnd, SW_SHOWNOACTIVATE);
    app_set_focus(sw.edit);
}

void sw_start(const wchar_t *query)
{
    SetEnvironmentVariableW(SW_ENV, query && query[0] ? query : NULL);
    home_spawn(NULL, 0, 0);
    SetEnvironmentVariableW(SW_ENV, NULL);
}

/* ------------------------------------------------------------------ after a save */

enum { MAX_SAVED = 4 };                                          /* files that are read one by one; more of them: an update of everything */
static struct { CRITICAL_SECTION cs; int ready, n, started; char *path[MAX_SAVED + 1]; HANDLE timer; } af;

static void after_go(void)                                      /* under af.cs */
{
    char *dir;
    size_t n = strlen(mk_global_data_dir()) + 8;
    int i, runs = af.n > MAX_SAVED ? 1 : af.n;
    if (af.n && (dir = (char *)malloc(n)) != NULL) {
        snprintf(dir, n, "%s\\index", mk_global_data_dir());
        if (mk_ix_exists(dir)) for (i = 0; i < runs; i++) af.started += mk_ixos_update_later(dir, af.n > MAX_SAVED ? NULL : af.path[i]) == 0;
        free(dir);
    }
    for (i = 0; i < af.n; i++) free(af.path[i]);
    af.n = 0;
}

static VOID CALLBACK after_tick(void *arg, BOOLEAN fired)
{
    (void)arg; (void)fired;
    EnterCriticalSection(&af.cs);
    after_go();
    LeaveCriticalSection(&af.cs);
}

static void after_save(const char *path)                        /* on the thread that saved. Several saves in a row (a document that is split) are one update */
{
    size_t n = strlen(path);
    int i;
    if (!mk_global_data_dir()[0] || n < 4 || _stricmp(path + n - 4, ".pdf")) return;      /* the index knows no other files */
    EnterCriticalSection(&af.cs);
    for (i = 0; i < af.n && strcmp(af.path[i], path); i++) { }
    if (i == af.n && af.n <= MAX_SAVED && (af.path[af.n] = _strdup(path)) != NULL) af.n++;
    if (af.timer) { HANDLE t = af.timer; af.timer = NULL; DeleteTimerQueueTimer(NULL, t, NULL); }
    if (!CreateTimerQueueTimer(&af.timer, NULL, after_tick, NULL, 1500, 0, WT_EXECUTEONLYONCE)) { af.timer = NULL; after_go(); }
    LeaveCriticalSection(&af.cs);
}

void sw_after_saves_start(void)
{
    if (af.ready) return;
    InitializeCriticalSection(&af.cs);
    af.ready = 1;
    mk_set_saved_hook(after_save);
}

void sw_after_saves_flush(void)
{
    if (!af.ready) return;
    EnterCriticalSection(&af.cs);
    after_go();
    LeaveCriticalSection(&af.cs);
}

int sw_after_saves_count(void) { return af.started; }

/* ------------------------------------------------------------------ the self-test */

void sw_dump(mk_json_out *j)
{
    wchar_t s[500];
    char *u;
    int i;
    mk_json_begin_object(j);
    mk_json_kbool(j, "open", sw.open);
    mk_json_kint(j, "updates_after_saves", af.started);
    if (sw.open) {
        mk_json_kstr(j, "view", sw.view == V_HITS ? "found" : sw.view == V_MISS ? "not-searched" : "folders");
        mk_json_kbool(j, "busy", sw.busy); mk_json_kbool(j, "waiting", sw.waiting);
        status_text(s, 500); u = app_w_to_utf8(s); mk_json_kstr(j, "status", u ? u : ""); free(u);
        note_text(s, 500); u = app_w_to_utf8(s); mk_json_kstr(j, "note", u ? u : ""); free(u);
        mk_json_kstr(j, "error", sw.snap ? sw.snap->code : ""); mk_json_kstr(j, "last_open", sw.last_open); mk_json_kint(j, "opened", sw.nopen);
        if (sw.snap) {
            mk_json_kint(j, "files", sw.snap->sum.files); mk_json_kint(j, "not_searched", sw.snap->all_miss);
            mk_json_key(j, "folders"); mk_json_begin_array(j);
            for (i = 0; i < sw.snap->nfold; i++) { mk_json_begin_object(j); mk_json_kstr(j, "path", sw.snap->fold[i].path); mk_json_kbool(j, "ocr", sw.snap->fold[i].ocr); mk_json_kbool(j, "gone", sw.snap->fold[i].gone); mk_json_kint(j, "files", sw.snap->fold[i].files); mk_json_end_object(j); }
            mk_json_end_array(j);
        }
        mk_json_kint(j, "selected", sw.sel);
        if (sw.res) {
            mk_json_kstr(j, "query", sw.res->query); mk_json_kstr(j, "query_error", sw.res->code); mk_json_kint(j, "documents", sw.res->all); mk_json_kint(j, "places", (int)sw.res->places);
            mk_json_key(j, "hits"); mk_json_begin_array(j);
            for (i = 0; i < sw.res->nhit && i < 50; i++) {
                const mk_ix_hit *h = &sw.res->hit[i];
                mk_json_begin_object(j);
                mk_json_kstr(j, "file", base_name(h->f.path)); mk_json_kint(j, "page", h->page); mk_json_kint(j, "places", h->hits); mk_json_kstr(j, "found", h->found ? h->found : ""); mk_json_kstr(j, "around", h->around ? h->around : "");
                mk_json_end_object(j);
            }
            mk_json_end_array(j);
        }
        mk_json_key(j, "buttons"); mk_json_begin_array(j);
        for (i = 0; i < sw.nbtn; i++) { u = app_w_to_utf8(sw.btn[i].text); mk_json_str(j, u ? u : ""); free(u); }
        mk_json_end_array(j);
    }
    mk_json_end_object(j);
}

static int idle_now(void)
{
    int b;
    if (!sw.open) return 1;
    EnterCriticalSection(&sw.cs);
    b = sw.jobs || sw.w_update || sw.w_busy || sw.r_query || sw.r_snap || sw.r_busy;
    LeaveCriticalSection(&sw.cs);
    if (!b && !sw.busy && !sw.waiting && sw.snap) {              /* a pause of typing that is about to end counts as work too */
        MSG m;
        wchar_t t[260], *q = sw.res ? app_utf8_to_w(sw.res->query) : NULL;
        int same;
        GetWindowTextW(sw.edit, t, 260);
        same = !t[0] || !have_folders() ? 1 : q && !wcscmp(q, t);
        free(q);
        return same && !PeekMessageW(&m, sw.hwnd, WM_SW_RESULT, WM_SW_CHANGED, PM_NOREMOVE);
    }
    return 0;
}

static int g_want;
static int docs_there(void) { return idle_now() && sw.res && sw.res->all == g_want; }
static int files_there(void) { return sw.snap && sw.snap->sum.files == g_want && idle_now(); }

int sw_selftest(char **t, int n, char *err, size_t cap)
{
    if (strncmp(t[0], "fs-", 3)) return 0;
    if (!strcmp(t[0], "fs-open")) { sw_open(); if (!sw.open) { snprintf(err, cap, "the window did not open"); return -1; } return 1; }
    if (!sw.open) { snprintf(err, cap, "the window is not open"); return -1; }
    if (!strcmp(t[0], "fs-add") && n >= 2) { wchar_t p[1040]; char *u; st_resolve(t[1], p, 1040); u = app_w_to_utf8(p); if (u) ask_job(J_ADD, u, n >= 3 && !strcmp(t[2], "ocr")); free(u); layout(); return 1; }
    if (!strcmp(t[0], "fs-wait")) { st_wait_for(idle_now, n >= 2 ? atof(t[1]) : 60000.0, "the folder search to finish"); return 1; }
    if (!strcmp(t[0], "fs-wait-docs") && n >= 2) { g_want = atoi(t[1]); st_wait_for(docs_there, n >= 3 ? atof(t[2]) : 60000.0, "that many documents to be found"); return 1; }
    if (!strcmp(t[0], "fs-wait-files") && n >= 2) { g_want = atoi(t[1]); st_wait_for(files_there, n >= 3 ? atof(t[2]) : 60000.0, "that many files in the index"); return 1; }
    if (!strcmp(t[0], "fs-shot") && n >= 2) { st_shot(sw.hwnd, t[1]); return 1; }
    if (!strcmp(t[0], "fs-focus") && n >= 2) { if (!strcmp(t[1], "list")) focus_list(); else focus_edit(); return 1; }
    if (!strcmp(t[0], "fs-dpi") && n >= 2) { RECT r; int d = atoi(t[1]); GetWindowRect(sw.hwnd, &r); r.right = r.left + MulDiv(r.right - r.left, d, sw.dpi); r.bottom = r.top + MulDiv(r.bottom - r.top, d, sw.dpi); st_send(sw.hwnd, WM_DPICHANGED, MAKEWPARAM(d, d), (LPARAM)&r); return 1; }
    if (!strcmp(t[0], "fs-size") && n >= 3) { SetWindowPos(sw.hwnd, NULL, 0, 0, atoi(t[1]), atoi(t[2]), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE); return 1; }
    if (!strcmp(t[0], "fs-press") && n >= 2) {                   /* by its text, or the beginning of it */
        wchar_t *w = app_utf8_to_w(t[1]);
        int i;
        for (i = 0; w && i < sw.nbtn; i++) if (!wcsncmp(sw.btn[i].text, w, wcslen(w))) break;
        free(w);
        if (i >= sw.nbtn) { snprintf(err, cap, "there is no button \"%s\"", t[1]); return -1; }
        { LPARAM at = MAKELPARAM((sw.btn[i].r.left + sw.btn[i].r.right) / 2, (sw.btn[i].r.top + sw.btn[i].r.bottom) / 2); st_send(sw.hwnd, WM_LBUTTONDOWN, MK_LBUTTON, at); st_send(sw.hwnd, WM_LBUTTONUP, 0, at); }
        return 1;
    }
    if (!strcmp(t[0], "fs-click") && n >= 2) {                   /* fs-click <row> [ocr|remove|open] */
        int i = atoi(t[1]);
        RECT r, z;
        if (i < 0 || i >= rows()) { snprintf(err, cap, "there are %d rows", rows()); return -1; }
        select_row(i);
        GetClientRect(sw.list, &r);
        r.top = i * row_h() - sw.top; r.bottom = r.top + row_h();
        if (sw.view == V_FOLD && n >= 3) z = fold_zone(&r, !strcmp(t[2], "remove")); else { z = r; z.right = S(120); }
        st_send(sw.list, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM((z.left + z.right) / 2, (z.top + z.bottom) / 2));
        if (n >= 3 && !strcmp(t[2], "open")) st_send(sw.list, WM_LBUTTONDBLCLK, MK_LBUTTON, MAKELPARAM((z.left + z.right) / 2, (z.top + z.bottom) / 2));
        return 1;
    }
    if (!strcmp(t[0], "fs-assert") && n >= 3) {                  /* fs-assert <key of the state> <text it has to hold> */
        mk_json_out j;
        char key[60];
        const char *at, *end;
        int ok = 0;
        mk_json_init(&j);
        sw_dump(&j);
        snprintf(key, sizeof key, "\"%s\":", t[1]);
        if ((at = strstr(mk_json_cstr(&j), key)) != NULL) {
            at += strlen(key);
            end = *at == '"' ? strchr(at + 1, '"') : at + strcspn(at, ",}]");
            if (*at == '[') end = strchr(at, ']');
            if (end) { char *v = (char *)malloc((size_t)(end - at) + 2); if (v) { memcpy(v, at, (size_t)(end - at) + 1); v[end - at + (*at == '"' || *at == '[' ? 1 : 0)] = 0; ok = *at == '"' || *at == '[' ? strstr(v, t[2]) != NULL : !strcmp(v, t[2]); if (!ok) snprintf(err, cap, "%s is %.120s, want %s", t[1], v, t[2]); free(v); } }
        } else snprintf(err, cap, "the state has no %s", t[1]);
        mk_json_free(&j);
        return ok ? 1 : -1;
    }
    if (!strcmp(t[0], "fs-close")) { SendMessageW(sw.hwnd, WM_CLOSE, 0, 0); if (!threads_stop(20000)) { snprintf(err, cap, "its threads did not end"); return -1; } snap_free(sw.snap); sw.snap = NULL; result_free(sw.res); sw.res = NULL; sw.list = sw.edit = sw.hwnd = NULL; app_set_focus(canvas_hwnd()); return 1; }
    snprintf(err, cap, "unknown command or missing argument");
    return -1;
}
