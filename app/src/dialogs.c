/* dialogs.c: the dialog window and the dialogs of design 6.7 that are built on it (WP-1.20).
 *
 * One dialog at a time: a popup owned by the frame (off-screen, never activated in the self-test), one column of native controls (labels left,
 * the primary button bottom right, Enter = primary, Esc = cancel, Tab between controls, last-used values remembered while the program runs; the
 * font and the last five stamp texts are settings). The dialog is UI: whatever touches the document is a job for the doc thread (dt_job) that
 * answers with one DResult, posted to a hidden host window that always exists (so an answer that arrives after the dialog was closed is
 * dropped, never delivered to a dead window). Passwords sit in an edit control and in one job's argument, are wiped at the end of the job
 * and are never logged, written to a setting or put in a state file.
 *
 * Here: watermark, header and footer, page numbers and Bates numbers (one dialog, four modes, a live preview of the current page that the
 * doc thread draws by stamping the page, rendering it and undoing the stamp), removing stamps, compress, password, flatten, document
 * properties, the first-use notice of Ctrl+S, Save As and the password prompt for a file that needs one. The settings dialog is dlg_settings.c. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>

#include "dialogs.h"
#include "red_ui.h"
#include "annot_ui.h"
#include "history.h"
#include "recovery.h"
#include "bridge_ui.h"

#include <commctrl.h>
#include <commdlg.h>

/* ------------------------------------------------------------------ strings (Korean, English) */

#define DSTR(X) \
    X(T_WATERMARK, L"워터마크", L"Watermark") X(T_HEADER, L"머리글·바닥글", L"Header and footer") X(T_PAGENO, L"쪽 번호", L"Page numbers") \
    X(T_BATES, L"문서 번호(Bates)", L"Bates numbers") X(T_UNSTAMP, L"넣은 도장 제거", L"Remove stamps") X(T_COMPRESS, L"용량 줄이기", L"Compress") \
    X(T_PASSWORD, L"암호 걸기·풀기", L"Password") X(T_FLATTEN, L"주석·양식 고정", L"Flatten") X(T_PROPS, L"문서 정보", L"Document properties") \
    X(T_NOTICE, L"저장", L"Save") X(T_OPENPW, L"암호 입력", L"Password") \
    X(L_NAVHEAD, L"이동·보기·찾기", L"Moving, zooming, finding") X(L_TEXT, L"글자", L"Text") X(L_FORMAT, L"형식", L"Format") X(L_FONT, L"글꼴", L"Font") X(L_SIZE, L"크기(pt)", L"Size (pt)") X(L_COLOR, L"색", L"Colour") \
    X(L_OPACITY, L"투명도", L"Opacity") X(L_ANGLE, L"각도", L"Angle") X(L_POS, L"위치", L"Position") X(L_PAGES, L"쪽", L"Pages") \
    X(L_MARGIN, L"여백(mm)", L"Margins (mm)") X(L_START, L"시작 번호", L"Start number") X(L_PREFIX, L"앞 글자", L"Prefix") \
    X(L_SUFFIX, L"뒤 글자", L"Suffix") X(L_DIGITS, L"자릿수", L"Digits") X(L_BSTART, L"시작 값", L"Start at") \
    X(O_DIAG, L"대각선", L"Diagonal") X(O_HORIZ, L"가로", L"Horizontal") X(O_CUSTOM, L"직접 입력", L"Custom") X(O_OVER, L"내용 위에", L"Over the content") \
    X(O_UNDER, L"내용 아래에", L"Under the content") X(O_TILE, L"바둑판 반복", L"Tile") X(O_ALL, L"전체", L"All") X(O_RANGE, L"범위", L"Range") \
    X(O_ODD, L"홀수", L"Odd") X(O_EVEN, L"짝수", L"Even") X(O_SKIP1, L"첫 쪽 제외", L"Skip the first page") X(O_AUTO, L"자동", L"Auto") \
    X(A_TL, L"왼쪽 위", L"Top left") X(A_TC, L"가운데 위", L"Top centre") X(A_TR, L"오른쪽 위", L"Top right") X(A_BL, L"왼쪽 아래", L"Bottom left") \
    X(A_BC, L"가운데 아래", L"Bottom centre") X(A_BR, L"오른쪽 아래", L"Bottom right") \
    X(B_APPLY, L"넣기", L"Apply") X(B_CANCEL, L"취소", L"Cancel") X(B_CLOSE, L"닫기", L"Close") X(B_REMOVE, L"제거", L"Remove") \
    X(B_REMOVE_ALL, L"모두 제거", L"Remove all") X(B_SAVE, L"저장", L"Save") X(B_FIX, L"고정", L"Flatten") X(B_OK, L"확인", L"OK") X(B_OPEN, L"열기", L"Open") \
    X(B_PICK, L"색 선택…", L"Pick…") \
    X(I_HELP_WM, L"워터마크 글자는 실제 글자라서 검색에 잡힙니다.", L"Watermark text is real text and shows up in a search.") \
    X(I_HELP_TOK, L"쓸 수 있는 표시: {page} {pages} {date} {file} {bates}", L"Tokens: {page} {pages} {date} {file} {bates}") \
    X(I_PV_NA, L"미리 볼 수 없습니다", L"No preview") X(I_PV_WAIT, L"미리보기를 만드는 중…", L"Making the preview…") \
    X(I_PV_REDO, L"되돌린 작업이 있어 미리 볼 수 없습니다", L"There is an undone step, so no preview") \
    X(I_STAMPED, L"도장을 넣었습니다(%d쪽).", L"Stamp added (%d pages).") X(I_REMOVED, L"도장을 제거했습니다.", L"Stamp removed.") \
    X(I_NO_STAMPS, L"이 문서에는 Meok으로 넣은 도장이 없습니다.", L"This document has no stamps made by Meok.") \
    X(K_WM, L"워터마크", L"Watermark") X(K_HEADER, L"머리글", L"Header") X(K_FOOTER, L"바닥글", L"Footer") X(K_PAGENO, L"쪽 번호", L"Page number") \
    X(K_BATES, L"문서 번호", L"Bates") X(K_IMAGE, L"그림", L"Image") \
    X(C_PRESET, L"압축", L"Preset") X(C_P0, L"그대로(군더더기만 정리)", L"As is (tidy only)") X(C_P1, L"화면용 150dpi", L"Screen 150 dpi") \
    X(C_P2, L"인쇄용 300dpi", L"Print 300 dpi") X(C_SIZES, L"현재 %ls → 줄인 뒤 %ls (%d%% 줄어듦)", L"Now %ls → after %ls (%d%% smaller)") \
    X(C_BIGGER, L"현재 %ls → %ls: 줄어들지 않았습니다.", L"Now %ls → %ls: not smaller.") X(C_WORK, L"계산하는 중…", L"Working…") \
    X(C_NOTE, L"원본은 그대로 두고 새 파일로 저장합니다.", L"The original stays as it is; the result is a new file.") \
    X(C_DONE, L"저장했습니다: %ls (%ls → %ls)", L"Saved: %ls (%ls → %ls)") \
    X(P_SET, L"암호 걸기", L"Set a password") X(P_REMOVE, L"암호 풀기", L"Remove the password") X(P_USER, L"열기 암호", L"Open password") \
    X(P_USER2, L"열기 암호 확인", L"Repeat it") X(P_OWNER, L"권한 암호", L"Owner password") X(P_DOCPW, L"현재 문서 암호", L"Current password") \
    X(P_ALLOW, L"허용", L"Allow") X(P_PRINT, L"인쇄", L"Print") X(P_COPY, L"복사", L"Copy") X(P_MODIFY, L"편집", L"Edit") X(P_ANNOT, L"주석", L"Comment") \
    X(P_FORM, L"양식", L"Forms") X(P_ASSEMBLE, L"쪽 조작", L"Pages") \
    X(P_WHY, L"암호는 영문, 숫자, 기호만 쓸 수 있습니다(뷰어마다 다른 글자를 다르게 처리하기 때문입니다).", L"Only letters, digits and symbols (viewers handle other characters differently).") \
    X(P_DONE, L"저장했습니다: %ls", L"Saved: %ls") \
    X(F_BODY, L"주석과 입력 양식을 쪽 내용으로 굳힙니다. 굳힌 뒤에는 고칠 수 없지만 실행 취소(Ctrl+Z)로 되돌릴 수 있고, 저장해야 파일에 반영됩니다.", \
      L"Annotations and form fields become part of the page. They can no longer be edited, but Undo (Ctrl+Z) brings them back, and the file changes when you save.") \
    X(F_ANNOTS, L"주석 고정", L"Flatten annotations") X(F_FORMS, L"입력 양식 고정", L"Flatten form fields") X(F_DONE, L"고정했습니다.", L"Flattened.") \
    X(M_TITLE, L"제목", L"Title") X(M_AUTHOR, L"작성자", L"Author") X(M_SUBJECT, L"주제", L"Subject") X(M_KEYWORDS, L"키워드", L"Keywords") \
    X(M_INFO, L"%d쪽 · %ls", L"%d pages · %ls") X(M_DONE, L"문서 정보를 고쳤습니다.", L"Properties changed.") X(M_NOCHANGE, L"바뀐 내용이 없습니다.", L"Nothing changed.") \
    X(N_BODY, L"Ctrl+S는 같은 파일에 저장합니다. 이전 파일은 %d일간 백업됩니다. 새 파일로 저장하려면 Ctrl+Shift+S.", \
      L"Ctrl+S saves to the same file. The previous file is kept as a backup for %d days. To save a new file, use Ctrl+Shift+S.") \
    X(N_BODY_PRIV, L"Ctrl+S는 같은 파일에 저장합니다. 기록 없이 연 파일이라 이전 파일을 백업하지 않습니다. 새 파일로 저장하려면 Ctrl+Shift+S.", \
      L"Ctrl+S saves to the same file. This file was opened without history, so no backup is kept. To save a new file, use Ctrl+Shift+S.") \
    X(N_BODY0, L"Ctrl+S는 같은 파일에 저장합니다(백업은 꺼져 있습니다). 새 파일로 저장하려면 Ctrl+Shift+S.", L"Ctrl+S saves to the same file (backups are off). To save a new file, use Ctrl+Shift+S.") \
    X(N_ALWAYS, L"항상 새 파일로 저장(SumatraPDF와 같게)", L"Always save as a new file (like SumatraPDF)") \
    X(W_BODY, L"암호가 필요한 문서입니다. 암호를 입력하세요.", L"This document needs a password. Enter it.") X(W_PW, L"암호", L"Password") \
    X(T_OWNERPW, L"소유자 암호", L"Owner password") X(W_OWNER, L"소유자 암호", L"Owner password") X(W_CHECKING, L"확인하는 중…", L"Checking…") \
    X(S_AS_SUFFIX, L"_복구", L"_recovered") X(S_AS_COPY, L"_복사", L"_copy") \
    X(S_SFX_COMPRESS, L"_용량", L"_compressed") X(S_SFX_PW, L"_암호", L"_protected") X(S_SFX_NOPW, L"_암호해제", L"_unprotected") X(T_SETTINGS, L"설정", L"Settings") \
    X(T_RECOVER, L"복구", L"Recover") X(B_RECOVER, L"복구", L"Recover") X(B_DELETE, L"삭제", L"Delete") X(B_LATER, L"나중에", L"Later") \
    X(R_BODY, L"저장하지 않은 변경 내용의 복구본이 있습니다(%ls에 저장). 프로그램이 정상적으로 닫히지 않은 것 같습니다. 복구하면 그 변경 내용을 저장하지 않은 상태로 엽니다. 원본 파일은 직접 저장하기 전까지 그대로입니다.", \
      L"A recovery copy of unsaved changes was saved at %ls. The program does not seem to have closed normally. Recover opens those changes as unsaved. The original file stays as it is until you save.") \
    X(R_BODY_CHANGED, L"저장하지 않은 변경 내용의 복구본이 있습니다(%ls에 저장). 그런데 복구본을 만든 뒤 원본 파일이 바뀌어서 이 파일에는 적용할 수 없습니다. 복구본은 삭제할 수 있습니다.", \
      L"A recovery copy of unsaved changes was saved at %ls. The file changed after that, so the copy cannot be applied to it. You can delete the copy.") \
    X(R_BODY_SEPARATE, L"저장하지 않은 변경 내용의 복구본이 있습니다(%ls에 저장). 원본 파일은 그 뒤에 다시 저장되었습니다. 복구하면 복구본을 저장하지 않은 상태로 열며, 다시 저장된 원본을 덮어쓰지 않도록 다른 이름으로 저장하게 됩니다.", \
      L"A recovery copy of unsaved changes was saved at %ls. The original file was saved again after that. Recover opens the copy as unsaved; it is then saved under another name, so that the newer original stays as it is.") \
    X(R_PURGE_LABEL, L"복구 폴더(저장하지 않은 변경 내용의 임시 복구본)", L"Recovery folder (temporary copies of unsaved changes)") \
    X(T_FONTS, L"글꼴 보고서", L"Font report") X(T_VERIFY, L"파일 검증", L"Check a file") X(T_HELP, L"단축키", L"Keyboard shortcuts") \
    X(V_BODY, L"지웠어야 할 글자를 한 줄에 하나씩 적으세요. 저장한 파일 전체(쪽 본문, 주석, 책갈피, 문서 정보, 파일 원본 바이트)에 그 글자가 남아 있는지 확인합니다.", \
      L"Type the text that should be gone, one item per line. The saved file is searched all through (page text, comments, bookmarks, document information, the raw bytes).") \
    X(V_TERMS, L"찾을 글자", L"Text to look for") X(V_CLEAN, L"썸네일·구조 정보·이전 판이 없는지도 확인", L"Also check that thumbnails, tags and earlier revisions are gone") \
    X(V_RUN, L"검증", L"Check") X(V_WORK, L"검증하는 중…", L"Checking…") \
    X(V_EMPTY, L"찾을 글자를 한 줄 이상 적으세요. 비어 있으면 확인할 것이 없습니다.", L"Type at least one line of text to look for. With nothing typed there is nothing to check.") \
    X(V_NOTE_FILE, L"검사 대상: 디스크에 저장된 이 파일(%ls). 저장하지 않은 변경은 포함되지 않습니다.", L"Checked: this file as saved on disk (%ls). Unsaved changes are not included.") \
    X(F_SUMMARY, L"글꼴 %d개: 문서에 들어 있음 %d개, 다른 글꼴로 대신 보임 %d개, 대신할 글꼴 없음 %d개", L"%d fonts: %d in the document, %d shown in another font, %d with no font to show them") \
    X(F_EMBEDDED, L"문서에 들어 있음", L"in the document") \
    X(F_SUBST_SYS, L"문서에 없음 → 이 PC의 %ls(%ls)로 대신 보임", L"not in the document: shown in %ls from this PC (%ls)") \
    X(F_SUBST_BUILTIN, L"문서에 없음 → 기본 제공 글꼴(%ls)로 대신 보임", L"not in the document: shown in the built-in font (%ls)") \
    X(F_MISSING, L"문서에 없고 이 PC에도 없음: 글자가 다르게 보이거나 빠질 수 있음", L"not in the document or on this PC: letters may look different or go missing")

enum {
#define X(id, ko, en) id,
    DSTR(X)
#undef X
    D__COUNT
};
static const wchar_t *const k_ko[D__COUNT] = {
#define X(id, ko, en) ko,
    DSTR(X)
#undef X
};
static const wchar_t *const k_en[D__COUNT] = {
#define X(id, ko, en) en,
    DSTR(X)
#undef X
};
#define DT(id) (ui_is_ko() ? k_ko[id] : k_en[id])

/* ------------------------------------------------------------------ state */

enum { DK_NONE = 0, DK_WATERMARK, DK_HEADER, DK_PAGENO, DK_BATES, DK_UNSTAMP, DK_COMPRESS, DK_PASSWORD, DK_FLATTEN, DK_PROPS, DK_NOTICE, DK_OPENPW, DK_SETTINGS, DK_RECOVER, DK_FONTS, DK_VERIFY, DK_HELP, DK_OWNERPW, DK_ABOUT, DK__COUNT };
static const char *const k_kind[DK__COUNT] = {"", "watermark", "header", "pageno", "bates", "unstamp", "compress", "password", "flatten", "properties", "notice", "openpw", "settings", "recover", "fonts", "verify", "help", "ownerpw", "about"};
enum { FT_EDIT = 1, FT_COMBO, FT_DROP, FT_CHECK, FT_RADIO, FT_TRACK, FT_LIST, FT_BUTTON, FT_LABEL };
enum { ID_FIELD0 = 100, ID_PICK = 90 };
#define MAXF 48
#define S(x) MulDiv((x), dg.dpi, 96)
#define DLG_CLASS L"MEOK_DLG"
#define HOST_CLASS L"MEOK_DLGHOST"
#define PV_CLASS L"MEOK_DLGPV"
#define T_PV 71

typedef struct { HWND h; int type, tab, touched; char name[40]; } Field;
typedef struct { char id[16], kind[16]; wchar_t text[100]; int pages; } Row;

/* WP-3.3 (B17, C88, C106): what a dialog needs but a key handler cannot afford. A combo box costs 8 to 15 ms to make and fill on this PC (the box itself 5 ms, its text 3, each item 1 to
 * 3: a watermark dialog has three of them), and the settings dialog makes forty controls. A dialog is built in a first turn (the window and the plain controls); the combo boxes and the
 * later tabs of the settings dialog are queued and made one or two to a turn from the message loop (dlg_step); the window is shown when all of it exists. Nobody sees it half made: it is
 * hidden until then, and a script that needs the finished dialog finishes it at once (dlg_complete). */
enum { PU_COMBO = 1, PU_TAB };
#define MAXPEND 24
typedef struct {
    int      kind, type, tab, editable, sel, x, y, w, h, n, tabno, slot;
    char     name[40];
    wchar_t **items;
    wchar_t  init[200];
    HWND     after;                                   /* the control before it in the order of Tab: it takes its place just behind it */
} PendUnit;

static struct {
    HWND     win, frame, msg, ok, cancel, preview;
    int      kind, dpi, serial, y, w, lx, cx, cw, rh, nf, busy, composing, msg_err, cur_tab;
    HWND     tabs;
    double   ime_end;
    Field    f[MAXF];
    wchar_t  msg_text[480], title[80];
    /* preview */
    unsigned char *pv_px;
    int      pv_w, pv_h, pv_state, pv_seq, pv_sent, pv_ink, pv_page;
    long long pv_mass;
    /* the list of stamps */
    Row      rows[64];
    int      nrows;
    /* tools */
    char     final_path[1040], trial_path[1040];
    int      trial_preset, trial_ok;
    long long before, after;
    wchar_t  open_path[1040];
    char     prop_orig[4][600];
    int      n_open, n_apply;
    char     atext[520];
    wchar_t  para_raw[8][700], para_wr[8][700];                    /* the paragraphs of the dialog as written and as broken at spaces (the state file shows them) */
    HWND     para_h[8];                                           /* 1.1: their controls: a change of the DPI breaks them again */
    int      npara;
    /* WP-3.3: the work still to do before the window can be shown */
    PendUnit pend[MAXPEND];
    int      npend, ipend, defer, building, wrong_pw, nsteps;
    DWORD    style, ex;
    HWND     last;                                    /* the control mkctl made last */
    int      stop, scx, sbottom;                      /* the settings dialog: where a tab's rows start, their column, the lowest row of any tab */
    double   t_open, step_max;
} dg;

static HWND g_host;                                                           /* the receiver of the doc thread's answers: made once, read by the doc thread */
static struct { char n[24]; wchar_t v[200]; } g_mem[DK__COUNT][40];            /* the last values of each dialog, while the program runs */
static int g_mem_n[DK__COUNT];
static int g_notice_shown, g_save_as_n, g_cmds, g_opens, g_offers, g_offer_suffix;
static double g_ui_ms[16];                                                       /* the longest UI-thread time of the answer to each kind of job (the state file shows them) */

static void mem_put(int kind, const char *name, const wchar_t *v)
{
    int i;
    for (i = 0; i < g_mem_n[kind]; i++) if (!strcmp(g_mem[kind][i].n, name)) { _snwprintf(g_mem[kind][i].v, 200, L"%ls", v); return; }
    if (g_mem_n[kind] < 40) { snprintf(g_mem[kind][g_mem_n[kind]].n, 24, "%s", name); _snwprintf(g_mem[kind][g_mem_n[kind]++].v, 200, L"%ls", v); }
}

static const wchar_t *mem_get(int kind, const char *name, const wchar_t *def)
{
    int i;
    for (i = 0; i < g_mem_n[kind]; i++) if (!strcmp(g_mem[kind][i].n, name)) return g_mem[kind][i].v;
    return def;
}


/* ------------------------------------------------------------------ fields */

static Field *fld(const char *name) { int i; for (i = 0; i < dg.nf; i++) if (!strcmp(dg.f[i].name, name)) return &dg.f[i]; return NULL; }

static void ftext(const char *name, wchar_t *out, size_t n)
{
    Field *f = fld(name);
    out[0] = 0;
    if (f && f->h) GetWindowTextW(f->h, out, (int)n);
}

static void futf8(const char *name, char *out, size_t n)
{
    wchar_t w[1100];
    char *u;
    ftext(name, w, 1100);
    u = app_w_to_utf8(w);
    snprintf(out, n, "%s", u ? u : "");
    free(u);
}

static int fchecked(const char *name) { Field *f = fld(name); return f && f->h && SendMessageW(f->h, BM_GETCHECK, 0, 0) == BST_CHECKED; }
static int fsel(const char *name) { Field *f = fld(name); return f && f->h ? (int)SendMessageW(f->h, f->type == FT_LIST ? LB_GETCURSEL : CB_GETCURSEL, 0, 0) : -1; }

static int fnum(const char *name, int def, int *bad)
{
    wchar_t t[40], *end;
    long v;
    ftext(name, t, 40);
    if (!t[0]) return def;
    v = wcstol(t, &end, 10);
    if (*end || end == t) { if (bad) *bad = 1; return def; }
    return (int)v;
}

static float ffloat(const char *name, float def, int *bad)
{
    wchar_t t[40], *end;
    double v;
    ftext(name, t, 40);
    if (!t[0]) return def;
    v = wcstod(t, &end);
    if (*end || end == t) { if (bad) *bad = 1; return def; }
    return (float)v;
}

static void fset(const char *name, const wchar_t *v)
{
    Field *f = fld(name);
    if (!f || !f->h) return;
    if (f->type == FT_CHECK || f->type == FT_RADIO) SendMessageW(f->h, BM_SETCHECK, v[0] == L'1' ? BST_CHECKED : BST_UNCHECKED, 0);
    else if (f->type == FT_TRACK) SendMessageW(f->h, TBM_SETPOS, TRUE, wcstol(v, NULL, 10));
    else if (f->type == FT_DROP) {
        wchar_t *end;
        long i = wcstol(v, &end, 10);
        if (!*end && end != v) SendMessageW(f->h, CB_SETCURSEL, (WPARAM)i, 0);
        else SendMessageW(f->h, CB_SELECTSTRING, (WPARAM)-1, (LPARAM)v);
    } else SetWindowTextW(f->h, v);
}

static void fenable(const char *name, int on) { Field *f = fld(name); if (f && f->h) EnableWindow(f->h, on); }

/* ------------------------------------------------------------------ the dialog window */

static LRESULT CALLBACK ime_sub(HWND h, UINT m, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref)
{
    (void)ref;
    if (m == WM_IME_STARTCOMPOSITION) dg.composing = 1;
    else if (m == WM_IME_ENDCOMPOSITION) { LRESULT r = DefSubclassProc(h, m, wp, lp); dg.composing = 0; dg.ime_end = app_ms(); return r; }
    else if (m == WM_CHAR && (wp == '\r' || wp == '\n' || wp == 27)) return 0;                        /* Enter and Esc are keys here (no beep) */
    else if (m == WM_NCDESTROY) RemoveWindowSubclass(h, ime_sub, id);
    return DefSubclassProc(h, m, wp, lp);
}

/* WP-3.3 (B17, C88, C106): what each opening of a dialog cost on the UI thread, by phase and by kind of control (the state file shows the last 24). */
enum { OP_CREATE, OP_BUILD, OP_THEME, OP_POS, OP_SHOW, OP_FOCUS, OP_REQUEST, OP__COUNT };
enum { CC_STATIC, CC_EDIT, CC_BUTTON, CC_COMBO, CC_OTHER, CC__COUNT };
static const char *const k_cc_name[CC__COUNT] = {"STATIC", "EDIT", "BUTTON", "COMBOBOX", "other"};
typedef struct { int kind, steps, by_script; double phase[OP__COUNT], first_ms, step_max_ms, wall_ms; int cn[CC__COUNT]; double cms[CC__COUNT]; } OpenLog;
static OpenLog g_olog[24], g_olog_none;
static OpenLog *g_lg = &g_olog_none;                       /* the record of the opening being made (a slot of g_olog) */
static int g_nolog;

static HWND mkctl(const wchar_t *cls, const wchar_t *text, DWORD style, DWORD ex, int x, int y, int w, int h, int id)
{
    double t0 = app_ms();
    int k = !wcscmp(cls, L"STATIC") ? CC_STATIC : !wcscmp(cls, L"EDIT") ? CC_EDIT : !wcscmp(cls, L"BUTTON") ? CC_BUTTON : !wcscmp(cls, L"COMBOBOX") ? CC_COMBO : CC_OTHER;
    HWND c = CreateWindowExW(ex, cls, text, WS_CHILD | WS_VISIBLE | style, x, y, w, h, dg.win, (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
    if (c) { SendMessageW(c, WM_SETFONT, (WPARAM)frame_font(), TRUE); dg.last = c; }
    g_lg->cn[k]++;
    g_lg->cms[k] += app_ms() - t0;
    return c;
}

static HWND addf(const char *name, int type, HWND h)
{
    if (dg.nf < MAXF && h) {
        dg.f[dg.nf].h = h; dg.f[dg.nf].type = type; dg.f[dg.nf].tab = dg.cur_tab; snprintf(dg.f[dg.nf].name, sizeof dg.f[0].name, "%s", name);
        SetWindowLongPtrW(h, GWLP_ID, ID_FIELD0 + dg.nf);
        dg.nf++;
    }
    return h;
}

static void label(const wchar_t *t)
{
    HWND h = mkctl(L"STATIC", t, SS_LEFT | SS_NOPREFIX, 0, dg.lx, dg.y + S(4), dg.cx - dg.lx - S(6), S(20), 0);
    if (dg.cur_tab >= 0) addf("label", FT_LABEL, h);                                                  /* the settings dialog hides a tab's labels with its fields */
}

/* The text of a paragraph or a message line, broken at spaces for the width of its control (Windows would break a Korean word anywhere: C36). */
static wchar_t *wrapped(const wchar_t *t, int width)
{
    HDC dc = GetDC(dg.win);
    HGDIOBJ old = SelectObject(dc, frame_font());
    wchar_t *w = ui_wrap(dc, t, width);
    SelectObject(dc, old);
    ReleaseDC(dg.win, dc);
    return w;
}

static void note(const wchar_t *t, int lines)                     /* a paragraph across the whole column; its height is the number of lines it needs */
{
    int w = dg.cx + dg.cw - dg.lx, h;
    wchar_t *wr = wrapped(t, w - S(2));
    HWND c;
    (void)lines;
    h = S(18) * ui_text_lines(wr);
    c = mkctl(L"STATIC", wr ? wr : t, SS_LEFT | SS_NOPREFIX, 0, dg.lx, dg.y, w, h, 0);
    if (dg.npara < 8) { _snwprintf(dg.para_raw[dg.npara], 700, L"%ls", t); _snwprintf(dg.para_wr[dg.npara], 700, L"%ls", wr ? wr : t); dg.para_h[dg.npara++] = c; }
    free(wr);
    dg.y += h + S(6);
}

static HWND row_edit(const char *name, const wchar_t *lab, const wchar_t *init, int w, int password)
{
    HWND h;
    label(lab);
    h = mkctl(L"EDIT", init, WS_TABSTOP | ES_AUTOHSCROLL | (password ? ES_PASSWORD : 0), WS_EX_CLIENTEDGE, dg.cx, dg.y, w > 0 ? w : dg.cw, dg.rh - S(2), 0);
    if (h) SetWindowSubclass(h, ime_sub, 1, 0);
    addf(name, FT_EDIT, h);
    dg.y += dg.rh;
    return h;
}

static void pend_free(void)
{
    int i, k;
    for (i = 0; i < dg.npend; i++) {
        PendUnit *u = &dg.pend[i];
        for (k = 0; u->items && k < u->n; k++) free(u->items[k]);
        free(u->items);
        u->items = NULL;
    }
    dg.npend = dg.ipend = 0;
}

/* The combo box of a unit, made and filled. While it is filled it does not repaint (every item added to a drawn box repaints it: 3 ms each on this PC, 1 with the drawing held), and it
 * takes its place in the order of Tab just behind the control that was made before it, wherever in time it is made. */
static HWND combo_make(PendUnit *u)
{
    double t0 = app_ms();
    HWND h, in;
    int i;
    h = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | (u->editable ? CBS_DROPDOWN | CBS_AUTOHSCROLL : CBS_DROPDOWNLIST), u->x, u->y, u->w, u->h, dg.win,
                        NULL, GetModuleHandleW(NULL), NULL);
    if (!h) return NULL;
    SendMessageW(h, WM_SETFONT, (WPARAM)frame_font(), TRUE);
    SendMessageW(h, WM_SETREDRAW, FALSE, 0);
    for (i = 0; i < u->n; i++) SendMessageW(h, CB_ADDSTRING, 0, (LPARAM)u->items[i]);
    if (u->editable) { in = GetWindow(h, GW_CHILD); if (in) SetWindowSubclass(in, ime_sub, 1, 0); if (u->init[0]) SetWindowTextW(h, u->init); }
    else SendMessageW(h, CB_SETCURSEL, (WPARAM)(u->sel >= 0 ? u->sel : 0), 0);
    SendMessageW(h, WM_SETREDRAW, TRUE, 0);
    if (u->after) SetWindowPos(h, u->after, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    g_lg->cn[CC_COMBO]++;
    g_lg->cms[CC_COMBO] += app_ms() - t0;
    return h;
}

/* A field whose control is made later: its place in the table is kept now, so the order and the numbers of the fields are what they always were. */
static int addf_slot(const char *name, int type)
{
    if (dg.nf >= MAXF) return -1;
    dg.f[dg.nf].h = NULL; dg.f[dg.nf].type = type; dg.f[dg.nf].tab = dg.cur_tab; dg.f[dg.nf].touched = 0;
    snprintf(dg.f[dg.nf].name, sizeof dg.f[0].name, "%s", name);
    return dg.nf++;
}

static HWND row_combo(const char *name, const wchar_t *lab, const wchar_t *const *items, int n, int editable, const wchar_t *init)
{
    PendUnit u;
    int i, slot;
    memset(&u, 0, sizeof u);
    label(lab);
    u.kind = PU_COMBO; u.type = editable ? FT_COMBO : FT_DROP; u.tab = dg.cur_tab; u.editable = editable; u.sel = -1;
    u.x = dg.cx; u.y = dg.y; u.w = dg.cw; u.h = S(220); u.n = n; u.after = dg.last;
    snprintf(u.name, sizeof u.name, "%s", name);
    if (init) _snwprintf(u.init, 200, L"%ls", init);
    u.items = (wchar_t **)calloc((size_t)(n > 0 ? n : 1), sizeof(wchar_t *));
    for (i = 0; u.items && i < n; i++) u.items[i] = _wcsdup(items[i]);
    dg.y += dg.rh;
    if (dg.defer && u.items && dg.npend < MAXPEND && (slot = addf_slot(name, u.type)) >= 0) {       /* made in a later turn (dlg_step) */
        u.slot = slot;
        dg.pend[dg.npend++] = u;
        return NULL;
    }
    {                                                                                                 /* no queue to put it in: made now, as it always was */
        HWND h = combo_make(&u);
        for (i = 0; u.items && i < n; i++) free(u.items[i]);
        free(u.items);
        addf(name, u.type, h);
        return h;
    }
}

/* The choice of a combo box (CB_SETCURSEL), also for one that is not made yet. */
static void combo_sel(const char *name, int sel)
{
    int i;
    Field *f;
    for (i = dg.ipend; i < dg.npend; i++) if (dg.pend[i].kind == PU_COMBO && !strcmp(dg.pend[i].name, name)) { dg.pend[i].sel = sel; return; }
    f = fld(name);
    if (f && f->h) SendMessageW(f->h, CB_SETCURSEL, (WPARAM)sel, 0);
}

static HWND row_check(const char *name, const wchar_t *text, int on, int indent)
{
    HWND h = mkctl(L"BUTTON", text, WS_TABSTOP | BS_AUTOCHECKBOX, 0, indent ? dg.cx : dg.lx, dg.y, dg.cx + dg.cw - (indent ? dg.cx : dg.lx), dg.rh - S(4), 0);
    if (h) SendMessageW(h, BM_SETCHECK, on ? BST_CHECKED : BST_UNCHECKED, 0);
    addf(name, FT_CHECK, h);
    dg.y += dg.rh - S(2);
    return h;
}

static void build_pages_row(void)                                  /* 전체 / 범위 / 홀수 / 짝수 and the range edit */
{
    static const char *const nm[4] = {"pages_all", "pages_range", "pages_odd", "pages_even"};
    const wchar_t *txt[4];
    int i, x = dg.cx, bw = dg.cw / 4;
    txt[0] = DT(O_ALL); txt[1] = DT(O_RANGE); txt[2] = DT(O_ODD); txt[3] = DT(O_EVEN);
    label(DT(L_PAGES));
    for (i = 0; i < 4; i++) {
        HWND h = mkctl(L"BUTTON", txt[i], (i == 0 ? WS_GROUP | WS_TABSTOP : 0) | BS_AUTORADIOBUTTON, 0, x + i * bw, dg.y, bw, dg.rh - S(4), 0);
        if (h && i == 0) SendMessageW(h, BM_SETCHECK, BST_CHECKED, 0);
        addf(nm[i], FT_RADIO, h);
    }
    dg.y += dg.rh - S(2);
    label(L"");
    {
        HWND h = mkctl(L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, WS_EX_CLIENTEDGE, dg.cx, dg.y, dg.cw, dg.rh - S(2), 0);
        if (h) SetWindowSubclass(h, ime_sub, 1, 0);
        addf("range_text", FT_EDIT, h);
        EnableWindow(h, FALSE);
    }
    dg.y += dg.rh;
}

static void status_line(void)
{
    dg.msg = mkctl(L"STATIC", L"", SS_LEFT | SS_NOPREFIX, 0, dg.lx, dg.y, dg.w - 2 * dg.lx, S(36), 0);
    dg.y += S(40);
}

static void buttons(const wchar_t *ok_text, const wchar_t *cancel_text)
{
    int bw = S(96), bh = S(28);
    if (cancel_text) {
        dg.ok = mkctl(L"BUTTON", ok_text, WS_TABSTOP | BS_DEFPUSHBUTTON, 0, dg.w - dg.lx - 2 * bw - S(8), dg.y, bw, bh, IDOK);
        dg.cancel = mkctl(L"BUTTON", cancel_text, WS_TABSTOP | BS_PUSHBUTTON, 0, dg.w - dg.lx - bw, dg.y, bw, bh, IDCANCEL);
    } else {                                                                  /* WP-2.7: a dialog with one button (a sheet, a report) has one button, not a second one without a name */
        dg.ok = mkctl(L"BUTTON", ok_text, WS_TABSTOP | BS_DEFPUSHBUTTON, 0, dg.w - dg.lx - bw, dg.y, bw, bh, IDOK);
        dg.cancel = NULL;
    }
    dg.y += bh + S(14);
}

static HWND g_grow;                                                 /* the control that grows */
static BOOL CALLBACK move_below(HWND c, LPARAM lp)                 /* grow_ctl: every child that lies below the control moves down */
{
    int *a = (int *)lp;                                              /* a[0]: the bottom of the control, a[1]: how far */
    RECT r;
    POINT p;
    if (c == g_grow || GetParent(c) != dg.win) return TRUE;
    GetWindowRect(c, &r);
    p.x = r.left; p.y = r.top;
    ScreenToClient(dg.win, &p);
    if (p.y >= a[0]) SetWindowPos(c, NULL, p.x, p.y + a[1], 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    return TRUE;
}

static void grow_ctl(HWND c, int w, int need_h)                     /* a text that needs more lines than its control has: the dialog grows (nothing is clipped, 6.1) */
{
    RECT wr, mr;
    POINT p;
    int delta, a[2];
    if (!dg.win || !c) return;
    GetWindowRect(c, &mr);
    if ((delta = need_h - (int)(mr.bottom - mr.top)) <= 0) return;
    p.x = mr.left; p.y = mr.top;
    ScreenToClient(dg.win, &p);
    a[0] = p.y + (mr.bottom - mr.top); a[1] = delta;
    g_grow = c;
    EnumChildWindows(dg.win, move_below, (LPARAM)a);
    SetWindowPos(c, NULL, 0, 0, w, need_h, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    GetWindowRect(dg.win, &wr);
    SetWindowPos(dg.win, NULL, 0, 0, wr.right - wr.left, wr.bottom - wr.top + delta, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    dg.y += delta;
}

void dlg_message(const wchar_t *text, int is_error)
{
    _snwprintf(dg.msg_text, 480, L"%ls", text ? text : L"");
    dg.msg_err = is_error;
    if (dg.msg) {
        wchar_t *wr = wrapped(dg.msg_text, dg.w - 2 * dg.lx - S(2));
        grow_ctl(dg.msg, dg.w - 2 * dg.lx, S(18) * ui_text_lines(wr) + S(2));
        SetWindowTextW(dg.msg, wr ? wr : dg.msg_text);
        free(wr);
        InvalidateRect(dg.msg, NULL, TRUE);
    }
}

int dlg_is_open(void) { return dg.win != NULL; }
HWND dlg_hwnd(void) { return dg.win; }
static void set_busy(int on) { dg.busy = on; if (dg.ok) EnableWindow(dg.ok, !on); }

/* ------------------------------------------------------------------ doc-thread jobs */

enum { DJ_PREVIEW = 1, DJ_APPLY, DJ_LIST, DJ_REMOVE, DJ_FLATTEN, DJ_PGET, DJ_PSET, DJ_TRIAL, DJ_COMMIT, DJ_DISCARD, DJ_ENCRYPT, DJ_PVCLOSE, DJ_FONTS, DJ_VERIFY, DJ_AUTH };

typedef struct {
    unsigned doc;
    int      serial, op, pv_seq, page, fw, fh, a, b, mode, perms;
    LONG     pv_no;                                              /* DJ_PREVIEW: g_pv_no when it was asked for */
    mk_stamp st;
    mk_stamp_ext ext;
    char     id[16], path[1040], target[1040], trial[1040], pw[128], user_pw[128], owner_pw[128];
    char     meta[4][600];
    int      meta_mask;
    char    *terms;                                              /* DJ_VERIFY: the strings, one per line (the job frees it) */
    int      cleanup;
} DJob;

typedef struct {
    unsigned doc;
    int      serial, op, ok, pv_seq, pages, w, h, n;
    char     code[40], msg[300], id[16], target[1040], trial[1040];
    long long before, after;
    unsigned char *px;
    long     ink;                                                /* DJ_PREVIEW (WP-4.9, R21): the pixel statistics, counted on the doc thread */
    long long mass;
    Row     *rows;
    char     meta[4][600];
    char    *text, *json;                                        /* DJ_FONTS: the report as text; DJ_VERIFY: the verifier's report */
    int      unreadable;
} DResult;

static void res_fail(DResult *r, const char *code, const char *msg) { snprintf(r->code, sizeof r->code, "%s", code); snprintf(r->msg, sizeof r->msg, "%s", msg ? msg : ""); r->ok = 0; }
static void res_fail_last(DResult *r, const char *last) { char c[40], m[300]; err_split(last, c, sizeof c, m, sizeof m); res_fail(r, c, m); }

static long long file_size_u8(const char *u8)
{
    WIN32_FILE_ATTRIBUTE_DATA d;
    wchar_t *w = app_utf8_to_w(u8);
    long long n = -1;
    if (w && GetFileAttributesExW(w, GetFileExInfoStandard, &d)) n = ((long long)d.nFileSizeHigh << 32) | d.nFileSizeLow;
    free(w);
    return n;
}

/* `<folder>\<name><suffix>.pdf` beside the source, numbered (2), (3) when that name is taken (design 4.6) */
static void free_name(const char *src_u8, const wchar_t *suffix, char *out, size_t n)
{
    wchar_t *w = app_utf8_to_w(src_u8), cand[1100], *dot;
    int k;
    out[0] = 0;
    if (!w) return;
    dot = wcsrchr(w, L'.');
    if (dot && dot > wcsrchr(w, L'\\')) *dot = 0;
    for (k = 1; k < 1000; k++) {
        char *u;
        if (k == 1) _snwprintf(cand, 1100, L"%ls%ls.pdf", w, suffix); else _snwprintf(cand, 1100, L"%ls%ls(%d).pdf", w, suffix, k);
        if (GetFileAttributesW(cand) == INVALID_FILE_ATTRIBUTES) { u = app_w_to_utf8(cand); snprintf(out, n, "%s", u ? u : ""); free(u); break; }
    }
    free(w);
}

static void kind_text(const char *k, wchar_t *out, size_t n)
{
    _snwprintf(out, n, L"%ls", !strcmp(k, "watermark") ? DT(K_WM) : !strcmp(k, "header") ? DT(K_HEADER) : !strcmp(k, "footer") ? DT(K_FOOTER) :
                              !strcmp(k, "pageno") ? DT(K_PAGENO) : !strcmp(k, "bates") ? DT(K_BATES) : DT(K_IMAGE));
}

/* The preview is made on a second session of the file as it is on disk: apply the stamp to the current page, draw it, undo it. The document the person is editing is never
 * touched (an apply and undo there would leave a redo step behind, and a redo would put the preview stamp into the file). The session lives while the dialog does. */
static mk_session *g_ps;
static char g_ps_path[1040];
static void ps_close(void) { if (g_ps) mk_close(g_ps); g_ps = NULL; g_ps_path[0] = 0; }

/* 1.1: the number of the picture that the dialog wants: a request that is not the newest any more, or whose dialog was answered or closed, is not drawn. Each one was drawn to its end, and OK
 * waited for all of them: on a page that takes seconds to draw, a few changes of a field made that half a minute. */
static volatile LONG g_pv_no;
static void pv_drop(void) { InterlockedIncrement(&g_pv_no); dt_stop_draft(); }

static void job_preview(DJob *j, DResult *r, mk_session *main_s)
{
    mk_render_cookie *ck;
    mk_stamp_result sr;
    void *dl = NULL, *cc;
    mk_rect b, clip = {0, 0, 0, 0};
    int w = 0, h = 0;
    unsigned char *px = NULL;
    float pw, ph, sc;
    if (j->pv_no != g_pv_no) { res_fail(r, "DROPPED", ""); return; }
    if (g_ps && strcmp(g_ps_path, j->path)) ps_close();
    if (!g_ps) {
        const char *opw = main_s && mk_session_password(main_s)[0] ? mk_session_password(main_s) : NULL;                  /* WP-2.9: a restricted file the person has unlocked is previewed as the owner */
        if (mk_open(j->path, opw, &g_ps) != MK_OK) { g_ps = NULL; res_fail(r, "NOPREVIEW", ""); return; }
        snprintf(g_ps_path, sizeof g_ps_path, "%s", j->path);
    }
    if (j->page >= mk_page_count(g_ps)) { res_fail(r, "NOPREVIEW", ""); return; }
    snprintf(j->st.page_range, sizeof j->st.page_range, "%d", j->page + 1);
    j->st.odd_even = MK_STAMP_ALL; j->st.skip_first = 0;
    if (mk_stamp_apply_ex(g_ps, &j->st, &j->ext, &sr) != MK_OK) { res_fail_last(r, mk_last_error(g_ps)); return; }
    ck = dt_job_draft(1);                                                                        /* before the number is looked at again: pv_drop raises it and then stops what is being drawn */
    if (ck && j->pv_no == g_pv_no && mk_page_box(g_ps, j->page, &b) == MK_OK && (cc = mk_context_clone(g_ps)) != NULL) {
        pw = b.x1 - b.x0; ph = b.y1 - b.y0;
        sc = pw > 0 && ph > 0 ? ((float)j->fw / pw < (float)j->fh / ph ? (float)j->fw / pw : (float)j->fh / ph) : 1.0f;
        if (mk_page_display_list(g_ps, j->page, &dl) == MK_OK && dl) {
            if (mk_render_list_ex(cc, dl, sc, 0, clip, &w, &h, &px, ck) == MK_OK) {
                long k, ink = 0;
                long long mass = 0;
                for (k = 0; k < (long)w * h; k++) {                                              /* WP-4.9 (R21): the statistics of the picture are counted here, not in the UI thread's handler of the answer */
                    const unsigned char *q = px + 4 * k;
                    unsigned lo = q[0] < q[1] ? (q[0] < q[2] ? q[0] : q[2]) : (q[1] < q[2] ? q[1] : q[2]);
                    if (q[0] < 245 || q[1] < 245 || q[2] < 245) ink++;
                    mass += 255 - lo;
                }
                r->px = px; r->w = w; r->h = h; r->ink = ink; r->mass = mass; r->ok = 1;
            }
            mk_display_list_free(g_ps, dl);
        }
        mk_context_free(cc);
    }
    dt_job_draft(0);
    if (mk_undo(g_ps) != MK_OK) ps_close();
    if (!r->px) res_fail(r, j->pv_no != g_pv_no ? "DROPPED" : "NOPREVIEW", "");
}

static void job_list(mk_session *s, DResult *r)
{
    mk_json_out jo;
    mk_jv *root;
    char err[80];
    size_t i, cnt;
    mk_json_init(&jo);
    if (mk_stamp_list(s, &jo) != MK_OK || !(root = mk_json_parse(mk_json_cstr(&jo), strlen(mk_json_cstr(&jo)), err, sizeof err))) { mk_json_free(&jo); res_fail_last(r, mk_last_error(s)); return; }
    cnt = mk_jv_size(root);
    if (cnt > 64) cnt = 64;
    r->rows = (Row *)calloc(cnt ? cnt : 1, sizeof(Row));
    for (i = 0; r->rows && i < cnt; i++) {
        const mk_jv *o = mk_jv_at(root, i), *v;
        wchar_t *w;
        v = mk_jv_get(o, "id"); snprintf(r->rows[i].id, 16, "%s", v && mk_jv_str(v) ? mk_jv_str(v) : "");
        v = mk_jv_get(o, "kind"); snprintf(r->rows[i].kind, 16, "%s", v && mk_jv_str(v) ? mk_jv_str(v) : "");
        v = mk_jv_get(o, "text"); w = app_utf8_to_w(v && mk_jv_str(v) ? mk_jv_str(v) : ""); _snwprintf(r->rows[i].text, 100, L"%ls", w ? w : L""); free(w);
        v = mk_jv_get(o, "page_count"); r->rows[i].pages = v ? (int)mk_jv_num(v) : 0;
    }
    r->n = (int)cnt;
    r->ok = 1;
    mk_jv_free(root);
    mk_json_free(&jo);
}

static void job_tool(DJob *j, DResult *r, mk_session *cur)                          /* compress (trial or not) and encrypt / decrypt: a second session on the file as it is on disk */
{
    mk_session *s2 = NULL;
    mk_save_opts o;
    mk_status st = MK_OK;
    if (cur && mk_is_dirty(cur)) { res_fail(r, "UNSAVED", ""); return; }
    if (mk_open(j->path, j->pw[0] ? j->pw : (cur && mk_session_password(cur)[0] ? mk_session_password(cur) : NULL), &s2) != MK_OK || !s2) { res_fail_last(r, mk_last_error(NULL)); return; }     /* WP-2.9: the open document's own password */
    mk_save_opts_init(&o);
    o.keep_locked_copy = 0;                                  /* WP-2.4 (C27): a refused save leaves no .~mk<pid>.tmp behind */
    if (j->op == DJ_TRIAL) {
        if (!j->target[0]) free_name(j->path, DT(S_SFX_COMPRESS), j->target, sizeof j->target);
        snprintf(j->trial, sizeof j->trial, "%s.~mktrial", j->target);
        o.allow_overwrite = 1;
        if (j->a == 1) st = mk_compress_images(s2, MK_COMPRESS_SCREEN); else if (j->a == 2) st = mk_compress_images(s2, MK_COMPRESS_PRINT);
        if (st == MK_OK) st = mk_save(s2, j->trial, &o, NULL, NULL);
    } else {
        free_name(j->path, j->mode ? DT(S_SFX_NOPW) : DT(S_SFX_PW), j->target, sizeof j->target);
        st = j->mode ? mk_decrypt_options(s2, &o) : mk_encrypt_options(s2, &o, j->user_pw, j->owner_pw, j->perms);
        if (st == MK_OK) st = mk_save(s2, j->target, &o, NULL, NULL);
    }
    if (st != MK_OK) res_fail_last(r, mk_last_error(s2));
    else {
        r->ok = 1;
        r->before = file_size_u8(j->path);
        r->after = file_size_u8(j->op == DJ_TRIAL ? j->trial : j->target);
        snprintf(r->target, sizeof r->target, "%s", j->target);
        snprintf(r->trial, sizeof r->trial, "%s", j->trial);
    }
    mk_close(s2);
}

/* Where a font is used, as a short list of pages: "1-4", "1, 3, 7". */
static void page_list(const mk_jv *pages, char *out, size_t cap)
{
    size_t i, n = pages ? mk_jv_size(pages) : 0, w = 0;
    int first = -1, prev = -1;
    out[0] = 0;
    for (i = 0; i <= n; i++) {
        int pg = i < n ? (int)mk_jv_num(mk_jv_at(pages, i)) : -1;
        if (first >= 0 && (pg != prev + 1 || i == n)) {
            int k = first == prev ? snprintf(out + w, cap - w, "%s%d", w ? ", " : "", first) : snprintf(out + w, cap - w, "%s%d-%d", w ? ", " : "", first, prev);
            if (k < 0 || (size_t)k >= cap - w) { out[w] = 0; return; }
            w += (size_t)k;
            first = -1;
        }
        if (i < n && first < 0) first = pg;
        prev = pg;
    }
}

/* The font report of the core (mk_fonts_report) as the lines of a text box and a summary: what each font is, whether it is in the document, and what stands in for it. */
static void job_fonts(mk_session *s, DResult *r)
{
    mk_json_out jo;
    mk_jv *root;
    const mk_jv *fl, *sm;
    char *buf;
    size_t cap = 24000, w = 0, i;
    int emb = 0, sub = 0, miss = 0;
    mk_json_init(&jo);
    if (mk_fonts_report(s, &jo) != MK_OK || !mk_json_complete(&jo) || !(root = mk_json_parse(mk_json_cstr(&jo), strlen(mk_json_cstr(&jo)), NULL, 0))) { mk_json_free(&jo); res_fail_last(r, mk_last_error(s)); return; }
    buf = (char *)calloc(cap, 1);
    fl = mk_jv_get(root, "fonts");
    sm = mk_jv_get(root, "summary");
    (void)sm;
    for (i = 0; buf && fl && i < mk_jv_size(fl); i++) {
        const mk_jv *f = mk_jv_at(fl, i), *e = mk_jv_get(f, "embedded"), *nm = mk_jv_get(f, "name"), *sb = mk_jv_get(f, "substitute"), *ty = mk_jv_get(f, "type"), *pg = mk_jv_get(f, "pages");
        const char *name = nm && mk_jv_str(nm) ? mk_jv_str(nm) : "?", *kind = sb && mk_jv_get(sb, "kind") ? mk_jv_str(mk_jv_get(sb, "kind")) : "";
        char pages[80], fam[120] = "", file[120] = "", what[400];
        const char *sfam = sb && mk_jv_get(sb, "family") && mk_jv_str(mk_jv_get(sb, "family")) ? mk_jv_str(mk_jv_get(sb, "family")) : "";
        const char *sfile = sb && mk_jv_get(sb, "file") && mk_jv_str(mk_jv_get(sb, "file")) ? mk_jv_str(mk_jv_get(sb, "file")) : "";
        int n;
        page_list(pg, pages, sizeof pages);
        snprintf(fam, sizeof fam, "%s", sfam);
        snprintf(file, sizeof file, "%s", sfile);
        if (e && mk_jv_bool(e)) { emb++; snprintf(what, sizeof what, "%%EMB%%"); }
        else if (!strcmp(kind, "system")) { sub++; snprintf(what, sizeof what, "%%SYS%%%s\x1f%s", fam, file); }
        else if (!strcmp(kind, "builtin")) { sub++; snprintf(what, sizeof what, "%%BUILTIN%%%s", fam); }
        else { miss++; snprintf(what, sizeof what, "%%MISSING%%"); }
        n = snprintf(buf + w, cap - w, "%s\x1e%s\x1e%s\x1e%s\n", name, ty && mk_jv_str(ty) ? mk_jv_str(ty) : "", what, pages);
        if (n < 0 || (size_t)n >= cap - w) break;
        w += (size_t)n;
    }
    r->n = (int)(fl ? mk_jv_size(fl) : 0);
    r->pages = emb; r->w = sub; r->h = miss;                                       /* the three counts of the summary */
    r->text = buf;
    r->ok = 1;
    mk_jv_free(root);
    mk_json_free(&jo);
}

/* The check of a file on disk against the strings the person typed (design 5.6): the same verifier as the one that gates a redaction's save. */
static void job_verify(DJob *j, DResult *r)
{
    mk_verify_plan *pl = mk_verify_plan_new();
    mk_json_out rep;
    char *line, *save = NULL, *copy;
    int n = 0;
    mk_status st;
    if (!pl) { res_fail(r, "INTERNAL", ""); return; }
    copy = j->terms ? _strdup(j->terms) : NULL;
    for (line = copy ? strtok_s(copy, "\r\n", &save) : NULL; line; line = strtok_s(NULL, "\r\n", &save)) {
        size_t l = strlen(line);
        while (l && (line[l - 1] == ' ' || line[l - 1] == '\t')) line[--l] = 0;
        while (*line == ' ' || *line == '\t') line++;
        if (*line && mk_verify_plan_add_expect(pl, line) == MK_OK) n++;
    }
    free(copy);
    mk_verify_plan_set_cleanup(pl, j->cleanup);
    if (n == 0 && !j->cleanup) { mk_verify_plan_free(pl); res_fail(r, "USAGE", ""); return; }
    mk_json_init(&rep);
    st = mk_verify_file(j->path, NULL, pl, &rep, NULL);
    mk_verify_plan_free(pl);
    if (st != MK_OK && st != MK_E_VERIFY_FAILED) { mk_json_free(&rep); res_fail_last(r, mk_last_error(NULL)); return; }
    r->ok = 1;
    r->pages = st == MK_OK;
    r->json = mk_json_complete(&rep) ? _strdup(mk_json_cstr(&rep)) : NULL;
    mk_json_free(&rep);
}

static int djob_run(mk_session *s, void *arg)
{
    DJob *j = (DJob *)arg;
    DResult *r = (DResult *)calloc(1, sizeof *r);
    int changed = 0, op = j->op;
    if (!r) { SecureZeroMemory(j, sizeof *j); free(j->terms); free(j); return 0; }
    r->doc = j->doc; r->serial = j->serial; r->op = j->op; r->pv_seq = j->pv_seq;
    snprintf(r->id, sizeof r->id, "%s", j->id);
    if (j->op != DJ_TRIAL && j->op != DJ_ENCRYPT && j->op != DJ_COMMIT && j->op != DJ_DISCARD && j->op != DJ_PREVIEW && j->op != DJ_PVCLOSE && (!s || j->doc != dt_job_doc())) res_fail(r, "NO_DOCUMENT", "");
    else switch (j->op) {
    case DJ_PREVIEW: job_preview(j, r, s); break;
    case DJ_PVCLOSE: ps_close(); break;
    case DJ_APPLY: {
        mk_stamp_result sr;
        if (mk_stamp_apply_ex(s, &j->st, &j->ext, &sr) != MK_OK) res_fail_last(r, mk_last_error(s));
        else { r->ok = 1; r->pages = sr.pages; snprintf(r->id, sizeof r->id, "%s", sr.id); changed = 1; }
        break;
    }
    case DJ_LIST: job_list(s, r); break;
    case DJ_REMOVE:
        if (mk_stamp_remove(s, j->id[0] ? j->id : "*") != MK_OK) res_fail_last(r, mk_last_error(s)); else { r->ok = 1; changed = 1; }
        job_list(s, r);
        break;
    case DJ_FLATTEN:
        if (mk_flatten(s, j->a, j->b) != MK_OK) res_fail_last(r, mk_last_error(s)); else { r->ok = 1; changed = 1; }
        break;
    case DJ_PGET: {
        static const char *const keys[4] = {"Title", "Author", "Subject", "Keywords"};
        int k;
        for (k = 0; k < 4; k++) mk_get_metadata(s, keys[k], r->meta[k], sizeof r->meta[k]);
        r->pages = mk_page_count(s);
        r->before = file_size_u8(j->path);
        r->ok = 1;
        break;
    }
    case DJ_PSET: {
        static const char *const keys[4] = {"Title", "Author", "Subject", "Keywords"};
        int k;
        r->ok = 1;
        for (k = 0; k < 4 && r->ok; k++)
            if ((j->meta_mask >> k) & 1) { if (mk_set_metadata(s, keys[k], j->meta[k]) != MK_OK) res_fail_last(r, mk_last_error(s)); else changed = 1; }
        break;
    }
    case DJ_TRIAL: case DJ_ENCRYPT: dt_job_writes(j->op == DJ_ENCRYPT); job_tool(j, r, s); break;
    case DJ_FONTS: job_fonts(s, r); break;
    case DJ_AUTH: if (mk_authenticate(s, j->pw) == MK_OK) r->ok = 1; else res_fail(r, "PASSWORD_WRONG", ""); break;          /* WP-2.9 (D4): the owner password, in the session that is open */
    case DJ_VERIFY: job_verify(j, r); break;
    case DJ_COMMIT: {
        wchar_t *a = app_utf8_to_w(j->trial), *b = app_utf8_to_w(j->target);
        if (a && b && MoveFileExW(a, b, MOVEFILE_WRITE_THROUGH)) { r->ok = 1; snprintf(r->target, sizeof r->target, "%s", j->target); r->before = j->a; r->after = file_size_u8(j->target); }
        else res_fail(r, GetLastError() == ERROR_ALREADY_EXISTS || GetLastError() == ERROR_FILE_EXISTS ? "TARGET_EXISTS" : "WRITE_FAILED", "");
        free(a); free(b);
        break;
    }
    case DJ_DISCARD: { wchar_t *a = app_utf8_to_w(j->trial); if (a) DeleteFileW(a); free(a); r->ok = 1; break; }
    default: res_fail(r, "INTERNAL", "unknown job"); break;
    }
    SecureZeroMemory(j->pw, sizeof j->pw); SecureZeroMemory(j->user_pw, sizeof j->user_pw); SecureZeroMemory(j->owner_pw, sizeof j->owner_pw);
    free(j->terms);
    free(j);
    if (op == DJ_DISCARD || op == DJ_PVCLOSE) { free(r); return changed; }                       /* nobody waits for it */
    if (!dt_post_to(g_host, WM_MK_DLG, r)) { free(r->px); free(r->rows); free(r->text); free(r->json); free(r); }
    return changed;
}

/* ------------------------------------------------------------------ the preview child */

static void pv_free(void) { free(dg.pv_px); dg.pv_px = NULL; dg.pv_w = dg.pv_h = dg.pv_ink = 0; }

static void paint_pv(HWND h, HDC dc)
{
    RECT rc, all;
    HBRUSH br = CreateSolidBrush(th(TC_CANVAS));
    GetClientRect(h, &rc);
    all = rc;
    FillRect(dc, &all, br);
    DeleteObject(br);
    if (dg.pv_px && dg.pv_state == 2) {
        BITMAPINFO bi;
        int x = (rc.right - dg.pv_w) / 2, y = (rc.bottom - dg.pv_h) / 2;
        memset(&bi, 0, sizeof bi);
        bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = dg.pv_w; bi.bmiHeader.biHeight = -dg.pv_h; bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
        SetDIBitsToDevice(dc, x < 0 ? 0 : x, y < 0 ? 0 : y, (DWORD)dg.pv_w, (DWORD)dg.pv_h, 0, 0, 0, (UINT)dg.pv_h, dg.pv_px, &bi, DIB_RGB_COLORS);
    } else {
        const wchar_t *t = dg.pv_state == 1 ? DT(I_PV_WAIT) : dg.pv_state == 4 ? DT(I_PV_REDO) : DT(I_PV_NA);
        SelectObject(dc, frame_font());
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(0xF4, 0xF4, 0xF4));
        rc.top = rc.bottom / 2 - S(20); rc.left += S(10); rc.right -= S(10);
        ui_drawtext(dc, t, -1, &rc, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX);
    }
}

static LRESULT CALLBACK pv_proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    if (m == WM_PAINT) { PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps); paint_pv(h, dc); EndPaint(h, &ps); return 0; }
    if (m == WM_PRINTCLIENT) { paint_pv(h, (HDC)wp); return 0; }
    if (m == WM_ERASEBKGND) return 1;
    return DefWindowProcW(h, m, wp, lp);
}

/* ------------------------------------------------------------------ jobs from the UI side */

/* 1.0.1: the jobs of the dialogs that change the document and have not answered yet. The dialog can be closed while one runs: the change is made all the same, and the window has to hear of it. */
static int g_changing;
static int changes(int op) { return op == DJ_APPLY || op == DJ_REMOVE || op == DJ_FLATTEN || op == DJ_PSET; }
int dlg_pending(void) { return g_changing > 0; }

static void submit(DJob *j)
{
    if (changes(j->op)) g_changing++;
    char *u = app_w_to_utf8(frame_path());
    j->doc = frame_doc();
    j->serial = dg.serial;
    snprintf(j->path, sizeof j->path, "%s", u ? u : "");
    free(u);
    dt_job(djob_run, j);
}

static DJob *new_job(int op) { DJob *j = (DJob *)calloc(1, sizeof *j); if (j) j->op = op; return j; }

static int hex_colour(const wchar_t *t, float rgb[3])
{
    unsigned c;
    int i;
    if (wcslen(t) != 7 || t[0] != L'#') return 0;
    for (i = 1; i < 7; i++) if (!iswxdigit(t[i])) return 0;
    c = (unsigned)wcstoul(t + 1, NULL, 16);
    rgb[0] = (float)((c >> 16) & 255) / 255.0f; rgb[1] = (float)((c >> 8) & 255) / 255.0f; rgb[2] = (float)(c & 255) / 255.0f;
    return 1;
}

static const int k_anchor6[6] = {MK_ANCHOR_TL, MK_ANCHOR_TC, MK_ANCHOR_TR, MK_ANCHOR_BL, MK_ANCHOR_BC, MK_ANCHOR_BR};

/* The controls as an mk_stamp. 0 when every value is usable; 1 when one is not (a number that is not a number, a colour that is not #RRGGBB). */
static int collect_stamp(mk_stamp *st, mk_stamp_ext *ext)
{
    int bad = 0, k = dg.kind, sk, ai;
    wchar_t t[200];
    memset(ext, 0, sizeof *ext);
    ai = k == DK_WATERMARK ? 0 : fsel("anchor");
    if (ai < 0) ai = 0;
    sk = k == DK_WATERMARK ? MK_STAMP_WATERMARK : k == DK_PAGENO ? MK_STAMP_PAGENO : k == DK_BATES ? MK_STAMP_BATES : ai < 3 ? MK_STAMP_HEADER : MK_STAMP_FOOTER;
    mk_stamp_init(st, sk);
    if (k != DK_BATES) futf8("text", st->text, sizeof st->text);
    futf8("font", st->font_family, sizeof st->font_family);
    ftext("size", t, 200);
    if (!t[0] || !wcscmp(t, DT(O_AUTO)) || !wcscmp(t, L"0")) st->size = k == DK_WATERMARK ? 0 : st->size;
    else st->size = ffloat("size", st->size, &bad);
    if (st->size < 0 || st->size > 2000) bad = 1;
    ftext("color", t, 200);
    if (!hex_colour(t, st->rgb)) bad = 1;
    { Field *f = fld("opacity"); st->opacity = f ? (float)SendMessageW(f->h, TBM_GETPOS, 0, 0) / 100.0f : st->opacity; if (st->opacity <= 0) st->opacity = 0.01f; }
    { int a = fsel("angle"); st->angle = a == 1 ? 0.0f : a == 2 ? ffloat("angle_deg", 0.0f, &bad) : (k == DK_WATERMARK ? MK_ANGLE_DIAGONAL : 0.0f); }
    if (k == DK_WATERMARK) { st->anchor = MK_ANCHOR_C; st->under = fsel("pos") == 1; st->tile = fchecked("tile"); }
    else {
        st->anchor = k_anchor6[ai > 5 ? 5 : ai];
        st->margin_x_mm = ffloat("margin_x", st->margin_x_mm, &bad); st->margin_y_mm = ffloat("margin_y", st->margin_y_mm, &bad);
        if (st->margin_x_mm < 0 || st->margin_y_mm < 0 || st->margin_x_mm > 200 || st->margin_y_mm > 200) bad = 1;
    }
    if (k == DK_PAGENO) { ext->page_start = fnum("start", 0, &bad); st->skip_first = fchecked("skip_first") ? 1 : 0; if (ext->page_start < 0) bad = 1; }
    if (k == DK_BATES) {
        futf8("prefix", st->bates_prefix, sizeof st->bates_prefix); futf8("suffix", st->bates_suffix, sizeof st->bates_suffix);
        st->bates_digits = fnum("digits", 6, &bad); st->bates_start = fnum("bates_start", 1, &bad);
        if (st->bates_digits < 1 || st->bates_digits > 12 || st->bates_start < 0) bad = 1;
    }
    if (fchecked("pages_range")) futf8("range_text", st->page_range, sizeof st->page_range);
    st->odd_even = fchecked("pages_odd") ? MK_STAMP_ODD : fchecked("pages_even") ? MK_STAMP_EVEN : MK_STAMP_ALL;
    return bad;
}

static void pv_request(void)
{
    mk_stamp st;
    mk_stamp_ext ext;
    DJob *j;
    RECT rc;
    if (!dg.win || !dg.preview || canvas_state() != 2) return;
    if (collect_stamp(&st, &ext)) { dg.pv_state = 3; InvalidateRect(dg.preview, NULL, FALSE); return; }
    j = new_job(DJ_PREVIEW);
    if (!j) return;
    GetClientRect(dg.preview, &rc);
    j->st = st; j->ext = ext; j->page = canvas_page() - 1; j->fw = rc.right - S(8); j->fh = rc.bottom - S(8);
    j->pv_seq = ++dg.pv_sent;
    pv_drop();
    j->pv_no = g_pv_no;
    dg.pv_state = 1;
    InvalidateRect(dg.preview, NULL, FALSE);
    submit(j);
}

static void pv_schedule(void) { if (dg.win && dg.preview && !st_active()) SetTimer(dg.win, T_PV, 250, NULL); }

static void remember_text(const char *utf8)                       /* the last five texts (StampRecent1..5), newest first, no duplicates */
{
    char list[5][520], key[24];
    int i, n = 0;
    if (!utf8[0] || !hist_profile()[0]) return;
    snprintf(list[n++], 520, "%s", utf8);
    for (i = 1; i <= 5 && n < 5; i++) {
        char v[520];
        snprintf(key, sizeof key, "StampRecent%d", i);
        settings_value(key, v, sizeof v);
        if (v[0] && strcmp(v, utf8)) snprintf(list[n++], 520, "%s", v);
    }
    for (i = 0; i < 5; i++) { char cur[520]; snprintf(key, sizeof key, "StampRecent%d", i + 1); settings_value(key, cur, sizeof cur); if (strcmp(cur, i < n ? list[i] : "")) settings_put_async(key, i < n ? list[i] : ""); }
}

/* ------------------------------------------------------------------ building the dialogs */

static void build_stamp(int kind)
{
    static const wchar_t *wm_presets_ko[6] = {L"대외비", L"CONFIDENTIAL", L"초안", L"DRAFT", L"사본", L"열람용"};
    static const wchar_t *wm_presets_en[6] = {L"CONFIDENTIAL", L"DRAFT", L"대외비", L"초안", L"사본", L"열람용"};          /* WP-2.9c (C83): the English UI starts with its own words; the Korean ones stay in the list */
    const wchar_t *const *wm_presets = ui_is_ko() ? wm_presets_ko : wm_presets_en;
    static const wchar_t *hf_presets[3] = {L"{file}", L"{date}", L"{file}  {date}"};
    static const wchar_t *pn_presets[3] = {L"{page}", L"{page} / {pages}", L"- {page} -"};
    wchar_t *items[16], font[100], tmp[120], pre[5][520];
    const wchar_t *ang[3], *over[2], *anc[6], *last = NULL;
    mk_stamp d;
    int sk = kind == DK_WATERMARK ? MK_STAMP_WATERMARK : kind == DK_HEADER ? MK_STAMP_HEADER : kind == DK_PAGENO ? MK_STAMP_PAGENO : MK_STAMP_BATES, n = 0, i, left_y;
    char fv[100];
    HWND h, tr;
    mk_stamp_init(&d, sk);
    ang[0] = DT(O_DIAG); ang[1] = DT(O_HORIZ); ang[2] = DT(O_CUSTOM); over[0] = DT(O_OVER); over[1] = DT(O_UNDER);
    anc[0] = DT(A_TL); anc[1] = DT(A_TC); anc[2] = DT(A_TR); anc[3] = DT(A_BL); anc[4] = DT(A_BC); anc[5] = DT(A_BR);
    dg.lx = S(14); dg.cx = dg.lx + S(112); dg.cw = S(290); dg.w = S(432) + S(236) + S(14); dg.y = S(14);
    if (kind != DK_BATES) {                                                   /* the text: presets, then the last five texts used */
        const wchar_t *const *base = kind == DK_WATERMARK ? wm_presets : kind == DK_HEADER ? hf_presets : pn_presets;
        int nb = kind == DK_WATERMARK ? 6 : 3;
        for (i = 0; i < nb; i++) items[n++] = (wchar_t *)base[i];
        for (i = 1; i <= 5 && kind != DK_PAGENO; i++) {
            char key[24], v[520];
            wchar_t *w;
            snprintf(key, sizeof key, "StampRecent%d", i);
            settings_value(key, v, sizeof v);
            w = app_utf8_to_w(v);
            if (w && w[0]) { _snwprintf(pre[i - 1], 520, L"%ls", w); items[n++] = pre[i - 1]; }
            free(w);
        }
        last = mem_get(kind, "text", kind == DK_WATERMARK ? wm_presets[0] : kind == DK_HEADER ? hf_presets[0] : pn_presets[0]);
        row_combo("text", kind == DK_PAGENO ? DT(L_FORMAT) : DT(L_TEXT), (const wchar_t *const *)items, n, 1, last);
    }
    settings_value("StampFont", fv, sizeof fv);
    { wchar_t *w = app_utf8_to_w(fv); _snwprintf(font, 100, L"%ls", w ? w : L""); free(w); }
    row_edit("font", DT(L_FONT), mem_get(kind, "font", font), 0, 0);
    if (kind == DK_WATERMARK) _snwprintf(tmp, 120, L"%ls", DT(O_AUTO)); else _snwprintf(tmp, 120, L"%g", d.size);
    row_edit("size", DT(L_SIZE), mem_get(kind, "size", tmp), S(90), 0);
    _snwprintf(tmp, 120, L"#%02X%02X%02X", (int)(d.rgb[0] * 255 + 0.5f), (int)(d.rgb[1] * 255 + 0.5f), (int)(d.rgb[2] * 255 + 0.5f));
    row_edit("color", DT(L_COLOR), mem_get(kind, "color", tmp), S(90), 0);
    mkctl(L"BUTTON", DT(B_PICK), WS_TABSTOP | BS_PUSHBUTTON, 0, dg.cx + S(100), dg.y - dg.rh, S(100), dg.rh - S(4), ID_PICK);
    label(DT(L_OPACITY));
    tr = mkctl(L"msctls_trackbar32", L"", WS_TABSTOP | TBS_HORZ | TBS_NOTICKS, 0, dg.cx, dg.y, dg.cw, dg.rh - S(2), 0);
    if (tr) { SendMessageW(tr, TBM_SETRANGE, TRUE, MAKELONG(5, 100)); SendMessageW(tr, TBM_SETPOS, TRUE, (LPARAM)(d.opacity * 100 + 0.5f)); }
    addf("opacity", FT_TRACK, tr);
    dg.y += dg.rh;
    if (kind == DK_WATERMARK) {
        row_combo("angle", DT(L_ANGLE), ang, 3, 0, NULL);
        row_edit("angle_deg", L"", L"30", S(90), 0);
        fenable("angle_deg", 0);
        row_combo("pos", DT(L_POS), over, 2, 0, NULL);
        row_check("tile", DT(O_TILE), 0, 1);
    } else {
        row_combo("anchor", DT(L_POS), anc, 6, 0, NULL);
        { int ai = d.anchor <= MK_ANCHOR_TR ? d.anchor : d.anchor - 3; combo_sel("anchor", ai > 5 ? 5 : ai); }
        label(DT(L_MARGIN));
        _snwprintf(tmp, 120, L"%g", d.margin_x_mm);
        h = mkctl(L"EDIT", tmp, WS_TABSTOP | ES_AUTOHSCROLL, WS_EX_CLIENTEDGE, dg.cx, dg.y, S(80), dg.rh - S(2), 0); addf("margin_x", FT_EDIT, h);
        _snwprintf(tmp, 120, L"%g", d.margin_y_mm);
        h = mkctl(L"EDIT", tmp, WS_TABSTOP | ES_AUTOHSCROLL, WS_EX_CLIENTEDGE, dg.cx + S(90), dg.y, S(80), dg.rh - S(2), 0); addf("margin_y", FT_EDIT, h);
        dg.y += dg.rh;
    }
    if (kind == DK_PAGENO) { row_edit("start", DT(L_START), L"", S(90), 0); row_check("skip_first", DT(O_SKIP1), 0, 1); }
    if (kind == DK_BATES) {
        row_edit("prefix", DT(L_PREFIX), L"", 0, 0); row_edit("digits", DT(L_DIGITS), L"6", S(90), 0);
        row_edit("bates_start", DT(L_BSTART), L"1", S(90), 0); row_edit("suffix", DT(L_SUFFIX), L"", 0, 0);
    }
    build_pages_row();
    left_y = dg.y;
    dg.preview = CreateWindowExW(WS_EX_CLIENTEDGE, PV_CLASS, L"", WS_CHILD | WS_VISIBLE, S(432), S(14), S(236), S(330), dg.win, NULL, GetModuleHandleW(NULL), NULL);
    mkctl(L"STATIC", kind == DK_WATERMARK ? DT(I_HELP_WM) : DT(I_HELP_TOK), SS_LEFT | SS_NOPREFIX, 0, dg.lx, left_y, S(400), S(18), 0);
    dg.y = left_y + S(24) > S(354) ? left_y + S(24) : S(354);
    status_line();
    buttons(DT(B_APPLY), DT(B_CANCEL));
    (void)last; (void)tr;
}

static void build_unstamp(void)
{
    HWND l;
    dg.lx = S(14); dg.cx = dg.lx; dg.cw = S(480); dg.w = S(508); dg.y = S(14);
    l = mkctl(L"LISTBOX", L"", WS_TABSTOP | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT, WS_EX_CLIENTEDGE, dg.lx, dg.y, dg.cw, S(200), 0);
    addf("list", FT_LIST, l);
    dg.y += S(208);
    status_line();
    {
        int bw = S(96), bh = S(28);
        dg.ok = mkctl(L"BUTTON", DT(B_REMOVE), WS_TABSTOP | BS_DEFPUSHBUTTON, 0, dg.w - dg.lx - 3 * bw - 2 * S(8), dg.y, bw, bh, IDOK);
        addf("remove_all", FT_BUTTON, mkctl(L"BUTTON", DT(B_REMOVE_ALL), WS_TABSTOP | BS_PUSHBUTTON, 0, dg.w - dg.lx - 2 * bw - S(8), dg.y, bw, bh, 0));
        dg.cancel = mkctl(L"BUTTON", DT(B_CLOSE), WS_TABSTOP | BS_PUSHBUTTON, 0, dg.w - dg.lx - bw, dg.y, bw, bh, IDCANCEL);
        dg.y += bh + S(14);
    }
    EnableWindow(dg.ok, FALSE);
}

static void build_compress(void)
{
    const wchar_t *p[3];
    p[0] = DT(C_P0); p[1] = DT(C_P1); p[2] = DT(C_P2);
    dg.lx = S(14); dg.cx = dg.lx + S(112); dg.cw = S(300); dg.w = dg.cx + dg.cw + S(14); dg.y = S(14);
    row_combo("preset", DT(C_PRESET), p, 3, 0, NULL);
    row_edit("docpw", DT(P_DOCPW), L"", 0, 1);
    addf("info", FT_LABEL, mkctl(L"STATIC", L"", SS_LEFT | SS_NOPREFIX, 0, dg.lx, dg.y, dg.w - 2 * dg.lx, S(40), 0));
    dg.y += S(44);
    note(DT(C_NOTE), 2);
    status_line();
    buttons(DT(B_SAVE), DT(B_CANCEL));
}

static void build_password(void)
{
    static const struct { const char *n; int s; } perms[6] = {{"perm_print", P_PRINT}, {"perm_copy", P_COPY}, {"perm_modify", P_MODIFY}, {"perm_annot", P_ANNOT}, {"perm_form", P_FORM}, {"perm_assemble", P_ASSEMBLE}};
    int i, x0;
    HWND h;
    dg.lx = S(14); dg.cx = dg.lx + S(124); dg.cw = S(290); dg.w = dg.cx + dg.cw + S(14); dg.y = S(14);
    h = mkctl(L"BUTTON", DT(P_SET), WS_GROUP | WS_TABSTOP | BS_AUTORADIOBUTTON, 0, dg.lx, dg.y, S(180), dg.rh - S(4), 0);
    if (h) SendMessageW(h, BM_SETCHECK, BST_CHECKED, 0);
    addf("mode_set", FT_RADIO, h);
    addf("mode_remove", FT_RADIO, mkctl(L"BUTTON", DT(P_REMOVE), BS_AUTORADIOBUTTON, 0, dg.lx + S(190), dg.y, S(200), dg.rh - S(4), 0));
    dg.y += dg.rh + S(2);
    row_edit("docpw", DT(P_DOCPW), L"", 0, 1);
    row_edit("user_pw", DT(P_USER), L"", 0, 1);
    row_edit("user_pw2", DT(P_USER2), L"", 0, 1);
    row_edit("owner_pw", DT(P_OWNER), L"", 0, 1);
    label(DT(P_ALLOW));
    x0 = dg.cx;
    for (i = 0; i < 6; i++) {
        h = mkctl(L"BUTTON", DT(perms[i].s), WS_TABSTOP | BS_AUTOCHECKBOX, 0, x0 + (i % 3) * (dg.cw / 3), dg.y + (i / 3) * (dg.rh - S(4)), dg.cw / 3, dg.rh - S(4), 0);
        if (h) SendMessageW(h, BM_SETCHECK, BST_CHECKED, 0);
        addf(perms[i].n, FT_CHECK, h);
    }
    dg.y += 2 * (dg.rh - S(4)) + S(8);
    note(DT(P_WHY), 2);
    status_line();
    buttons(DT(B_SAVE), DT(B_CANCEL));
}

static void build_flatten(void)
{
    dg.lx = S(14); dg.cx = dg.lx; dg.cw = S(400); dg.w = S(428); dg.y = S(14);
    note(DT(F_BODY), 4);
    row_check("annots", DT(F_ANNOTS), 1, 0);
    row_check("forms", DT(F_FORMS), 1, 0);
    dg.y += S(6);
    status_line();
    buttons(DT(B_FIX), DT(B_CANCEL));
}

static void build_props(void)
{
    dg.lx = S(14); dg.cx = dg.lx + S(90); dg.cw = S(330); dg.w = dg.cx + dg.cw + S(14); dg.y = S(14);
    row_edit("title", DT(M_TITLE), L"", 0, 0);
    row_edit("author", DT(M_AUTHOR), L"", 0, 0);
    row_edit("subject", DT(M_SUBJECT), L"", 0, 0);
    row_edit("keywords", DT(M_KEYWORDS), L"", 0, 0);
    addf("info", FT_LABEL, mkctl(L"STATIC", L"", SS_LEFT | SS_NOPREFIX, 0, dg.lx, dg.y, dg.w - 2 * dg.lx, S(20), 0));
    dg.y += S(26);
    status_line();
    buttons(DT(B_OK), DT(B_CANCEL));
}

static void build_notice(void)
{
    wchar_t body[300];
    int days = settings_num("BackupDays");
    dg.lx = S(14); dg.cx = dg.lx; dg.cw = S(420); dg.w = S(448); dg.y = S(14);
    if (frame_is_private()) _snwprintf(body, 300, L"%ls", DT(N_BODY_PRIV));
    else if (days > 0) _snwprintf(body, 300, DT(N_BODY), days); else _snwprintf(body, 300, L"%ls", DT(N_BODY0));
    note(body, 3);
    row_check("always", DT(N_ALWAYS), 0, 0);
    dg.y += S(6);
    status_line();
    buttons(DT(B_SAVE), DT(B_CANCEL));
}

/* ------------------------------------------------------------------ the font report, the shortcut sheet and the check of a file (WP-2.7) */

static HWND text_box(const char *name, int h)                               /* a read-only, scrolling text under the paragraphs */
{
    HWND e = mkctl(L"EDIT", L"", WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL, WS_EX_CLIENTEDGE, dg.lx, dg.y, dg.w - 2 * dg.lx, h, 0);
    if (e) { SendMessageW(e, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELONG(S(6), S(6))); addf(name, FT_EDIT, e); }
    dg.y += h + S(8);
    return e;
}

static void build_fonts(void)
{
    dg.lx = S(14); dg.cx = dg.lx; dg.cw = S(540); dg.w = S(568); dg.y = S(14);
    addf("summary", FT_LABEL, mkctl(L"STATIC", L"", SS_LEFT | SS_NOPREFIX, 0, dg.lx, dg.y, dg.w - 2 * dg.lx, S(40), 0));
    dg.y += S(44);
    text_box("report", S(250));
    status_line();
    buttons(DT(B_CLOSE), NULL);
}

static void build_verify(void)
{
    wchar_t m[1200], *w;
    dg.lx = S(14); dg.cx = dg.lx; dg.cw = S(460); dg.w = S(488); dg.y = S(14);
    note(DT(V_BODY), 3);
    { HWND e = mkctl(L"EDIT", L"", WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN, WS_EX_CLIENTEDGE, dg.lx, dg.y, dg.w - 2 * dg.lx, S(96), 0);
      if (e) { SetWindowSubclass(e, ime_sub, 1, 0); SendMessageW(e, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELONG(S(6), S(6))); addf("terms", FT_EDIT, e); } dg.y += S(104); }
    row_check("cleanup", DT(V_CLEAN), 0, 0);
    w = (wchar_t *)wcsrchr(frame_path(), L'\\');
    _snwprintf(m, 1200, DT(V_NOTE_FILE), w ? w + 1 : frame_path());
    note(m, 2);
    status_line();
    buttons(DT(V_RUN), DT(B_CLOSE));
}

static void help_text(wchar_t *out, size_t cap)                              /* the sheet is made from the command table, so it cannot disagree with the keys, the menus or the palette */
{
    static const int menus[] = {M_FILE, M_EDIT, M_VIEW, M_REDACT, M_ANNOT, M_PAGES, M_STAMP, M_TOOLS, M_HELP, M_NONE};
    int mi, id;
    out[0] = 0;
    for (mi = 0; mi < (int)(sizeof menus / sizeof menus[0]); mi++) {
        wchar_t head[80], *amp;
        int any = 0;
        if (menus[mi] == M_NONE) _snwprintf(head, 80, L"%ls", DT(L_NAVHEAD));
        else _snwprintf(head, 80, L"%ls", ui_w(US_MENU_FILE + (menus[mi] - M_FILE)));
        if ((amp = wcschr(head, L'(')) != NULL && amp[1] == L'&') *amp = 0;
        while ((amp = wcschr(head, L'&')) != NULL) memmove(amp, amp + 1, (wcslen(amp)) * sizeof(wchar_t));
        for (id = 1; id < CMD__COUNT; id++) {
            const cmd_info *c = cmd_get(id);
            wchar_t line[200], keys[80];
            const char *k;
            if (!c || c->menu != menus[mi]) continue;
            k = cmd_keys(id);
            if (!k[0]) continue;
            if (!any) { _snwprintf(out + wcslen(out), cap - wcslen(out), L"%ls[%ls]\r\n", wcslen(out) ? L"\r\n" : L"", head); any = 1; }
            MultiByteToWideChar(CP_UTF8, 0, k, -1, keys, 80);
            _snwprintf(line, 200, L"  %ls\t%ls\r\n", cmd_label(id), keys);
            if (wcslen(out) + wcslen(line) + 4 < cap) wcscat(out, line);
        }
    }
}

/* The widest label and the widest key text of the sheet, in pixels of the dialog font at the current dpi (WP-2.9c, C81). The key column starts after the widest label and no key may break
 * across two lines: the old tab stop was a fixed 210 dialog units, which the edit control turns into pixels with the average character width of its own font, so at 192 dpi it came out twice
 * as far right as meant and left the keys 93 px, less than "Ctrl+Shift+O". */
static void help_columns(const wchar_t *txt, int *label_px, int *keys_px)
{
    HDC dc = GetDC(dg.win);
    HGDIOBJ old = SelectObject(dc, frame_font());
    const wchar_t *p = txt;
    *label_px = *keys_px = 0;
    while (*p) {
        const wchar_t *eol = wcschr(p, L'\r'), *end = eol ? eol : p + wcslen(p), *tab = p;
        while (tab < end && *tab != L'\t') tab++;
        if (tab < end) {
            SIZE a = {0, 0}, b = {0, 0};
            GetTextExtentPoint32W(dc, p, (int)(tab - p), &a);
            GetTextExtentPoint32W(dc, tab + 1, (int)(end - tab - 1), &b);
            if (a.cx > *label_px) *label_px = a.cx;
            if (b.cx > *keys_px) *keys_px = b.cx;
        }
        if (!eol) break;
        p = eol[1] == L'\n' ? eol + 2 : eol + 1;
    }
    SelectObject(dc, old);
    ReleaseDC(dg.win, dc);
}

static void build_help(void)
{
    static wchar_t txt[12000];
    HWND e;
    int lab, keys, tab_px, ave = 7, scroll = GetSystemMetricsForDpi(SM_CXVSCROLL, (UINT)dg.dpi), edge = GetSystemMetricsForDpi(SM_CXEDGE, (UINT)dg.dpi);
    help_text(txt, 12000);
    dg.lx = S(14); dg.cx = dg.lx; dg.y = S(14);
    help_columns(txt, &lab, &keys);
    tab_px = lab + S(20);                                                                                     /* the key column: after the widest label and a gap */
    dg.w = tab_px + keys + S(6) + 2 * S(6) + scroll + 2 * edge + 2 * dg.lx;                                    /* ... and the sheet is as wide as the longest key text needs (the text margins, the scroll bar and the edge included) */
    if (dg.w < S(468)) dg.w = S(468);
    dg.cw = dg.w - 2 * dg.lx;
    e = text_box("sheet", S(340));
    if (e) {
        HDC dc = GetDC(e);
        HGDIOBJ old = SelectObject(dc, frame_font());
        TEXTMETRICW tm;
        if (GetTextMetricsW(dc, &tm) && tm.tmAveCharWidth > 0) ave = tm.tmAveCharWidth;
        SelectObject(dc, old);
        ReleaseDC(e, dc);
        SetWindowTextW(e, txt);
        { UINT du = (UINT)((tab_px * 4 + ave - 1) / ave); SendMessageW(e, EM_SETTABSTOPS, 1, (LPARAM)&du); }       /* dialog units are a quarter of the average character width of the edit's own font */
    }
    buttons(DT(B_CLOSE), NULL);
}

/* WP-4.1: a read-only sheet of text with one Close button: the About box, and the manual steps of the SumatraPDF bridge when the automatic edit refused. */
static wchar_t g_sheet_title[80], g_sheet_text[6000];
static int g_sheet_pending;

static void build_sheet(void)
{
    HWND e;
    dg.lx = S(14); dg.cx = dg.lx; dg.y = S(14); dg.w = S(540); dg.cw = dg.w - 2 * dg.lx;
    e = text_box("sheet", S(320));
    if (e) SetWindowTextW(e, g_sheet_text);
    buttons(DT(B_CLOSE), NULL);
}

static void build_openpw(int wrong)
{
    dg.lx = S(14); dg.cx = dg.lx + S(70); dg.cw = S(300); dg.w = dg.cx + dg.cw + S(14); dg.y = S(14);
    note(err_text("PASSWORD_REQUIRED"), 1);
    row_edit("password", DT(W_PW), L"", 0, 1);
    status_line();
    buttons(DT(B_OPEN), DT(B_CANCEL));
    (void)wrong;
}

/* WP-2.9 (D4): the first change to a file that forbids editing asks for the owner password. Like the open prompt: the cause and the fix in one sentence, one box, OK and Cancel. */
static void build_ownerpw(int wrong)
{
    dg.lx = S(14); dg.cx = dg.lx + S(90); dg.cw = S(280); dg.w = dg.cx + dg.cw + S(14); dg.y = S(14);
    note(ui_w(US_DOC_RESTRICTED), 2);
    row_edit("owner_pw", DT(W_OWNER), L"", 0, 1);
    status_line();
    buttons(DT(B_OK), DT(B_CANCEL));
    (void)wrong;
}

/* WP-2.8: the question of a recovery file (recovery.c): recover, delete or later. Esc and the close box mean later: nothing is deleted by accident. When the file the copy
 * was made from has changed since (state MK_REC_ORIG_CHANGED) the copy cannot be applied: the button is off and the sentence says so. A copy that holds the old file itself (1.0.1,
 * MK_REC_SEPARATE: this program saved over the original) opens beside the newer one. */
static int g_rec_state, g_rec_answered;

static void build_recover(void)
{
    wchar_t body[500], when[40];
    char iso[24];
    int bw = S(96), bh = S(28);
    g_rec_answered = 0;
    dg.lx = S(14); dg.cx = dg.lx; dg.cw = S(440); dg.w = S(468); dg.y = S(14);
    if (!rec_dialog_info(iso, sizeof iso, NULL, &g_rec_state)) iso[0] = 0;
    { wchar_t *w = app_utf8_to_w(iso); _snwprintf(when, 40, L"%ls", w ? w : L"?"); free(w); }
    _snwprintf(body, 500, g_rec_state == MK_REC_ORIG_CHANGED ? DT(R_BODY_CHANGED) : g_rec_state == MK_REC_SEPARATE ? DT(R_BODY_SEPARATE) : DT(R_BODY), when);
    note(body, ui_is_ko() ? 5 : g_rec_state == MK_REC_SEPARATE ? 7 : 6);
    dg.y += S(6);
    dg.ok = mkctl(L"BUTTON", DT(B_RECOVER), WS_TABSTOP | BS_DEFPUSHBUTTON, 0, dg.w - dg.lx - 3 * bw - 2 * S(8), dg.y, bw, bh, IDOK);
    addf("discard", FT_BUTTON, mkctl(L"BUTTON", DT(B_DELETE), WS_TABSTOP | BS_PUSHBUTTON, 0, dg.w - dg.lx - 2 * bw - S(8), dg.y, bw, bh, 0));
    dg.cancel = mkctl(L"BUTTON", DT(B_LATER), WS_TABSTOP | BS_PUSHBUTTON, 0, dg.w - dg.lx - bw, dg.y, bw, bh, IDCANCEL);
    if (g_rec_state == MK_REC_ORIG_CHANGED) EnableWindow(dg.ok, FALSE);
    dg.y += bh + S(14);
}

static void open_kind(int kind, int wrong);

void dlg_recover_open(int state)
{
    g_rec_state = state;
    open_kind(DK_RECOVER, 0);
}

/* ------------------------------------------------------------------ the settings dialog (6.7, appendix E): built from the key table of settings.c */

static const struct { const char *key; const wchar_t *ko, *en; } k_label[] = {
    {"Language", L"언어", L"Language"}, {"Theme", L"테마", L"Theme"}, {"RememberFiles", L"최근 문서 기록 남기기", L"Remember recent files"},
    {"SaveAsByDefault", L"Ctrl+S를 '다른 이름으로 저장'으로(SumatraPDF와 같게)", L"Ctrl+S means Save As (like SumatraPDF)"}, {"HonorPermissions", L"편집 제한 존중", L"Honour editing restrictions"},
    {"SumatraPath", L"SumatraPDF 경로(비우면 자동)", L"SumatraPDF path (empty: automatic)"}, {"BackupDays", L"백업 보관 일수(0 = 백업 안 함)", L"Days to keep backups (0 = none)"},
    {"RrnMask", L"주민등록번호 가림 방식", L"Resident number mask"}, {"PhoneRepresentative", L"대표번호(15xx·16xx·18xx·080)도 포함", L"Include representative numbers"},
    {"NameContext", L"이름: 앞뒤 낱말로 찾기", L"Names: find by context"}, {"NameSweep", L"이름: 같은 이름을 문서 전체에서 찾기", L"Names: sweep the document"},
    {"NamePropagate", L"이름: 확인한 이름은 주석·책갈피·문서 정보에서도 지우기", L"Names: remove a confirmed name from notes, bookmarks and document info too"},       /* decision 0008; the row had no label until G1 */
    {"WriteRedactionReport", L"가림 보고서 파일 남기기", L"Write a redaction report"}, {"SanitizeProfile", L"공유용 정리 기본값", L"Default sanitise profile"},
    {"RasterDpi", L"쪽 전체 이미지 가림 해상도(dpi)", L"Rasterise resolution (dpi)"}, {"AllowList", L"허용 목록(; 로 구분)", L"Allow list (separated by ;)"},
    {"NameStopExtra", L"항상 제외할 이름(; 로 구분)", L"Names to always skip (separated by ;)"}, {"AnnotAuthor", L"주석 작성자", L"Comment author"},
    {"HighlightColor", L"형광펜 색(#RRGGBB)", L"Highlight colour (#RRGGBB)"}, {"UnderlineColor", L"밑줄·취소선 색(#RRGGBB)", L"Underline colour (#RRGGBB)"},
    {"TextBoxFont", L"글상자 글꼴", L"Text box font"}, {"TextBoxSize", L"글상자 크기(pt)", L"Text box size (pt)"},
    {"RecoverySnapshots", L"저장하지 않은 변경 내용을 1분마다 임시 저장(갑자기 닫혀도 복구)", L"Save unsaved changes every minute (recover after a crash)"},      /* WP-2.8 */
};

static const wchar_t *label_of(const char *key)
{
    int i;
    for (i = 0; i < (int)(sizeof k_label / sizeof k_label[0]); i++) if (!strcmp(k_label[i].key, key)) return ui_is_ko() ? k_label[i].ko : k_label[i].en;
    return L"";
}

/* The words of the drop-down lists (C36: the list showed the stored values back6, share, auto, system, en, dark). The stored value stays what appendix E says. */
static const struct { const char *key, *val; const wchar_t *ko, *en; } k_opt[] = {
    {"Language", "auto", L"자동 (Windows와 같게)", L"Automatic (as Windows)"}, {"Language", "ko", L"한국어", L"Korean (한국어)"}, {"Language", "en", L"English (영어)", L"English"},
    {"Theme", "system", L"자동 (Windows와 같게)", L"Automatic (as Windows)"}, {"Theme", "light", L"밝게", L"Light"}, {"Theme", "dark", L"어둡게", L"Dark"},
    {"RrnMask", "back6", L"뒤 6자리 (권장)", L"Last 6 digits (advised)"}, {"RrnMask", "back7", L"뒤 7자리", L"Last 7 digits"}, {"RrnMask", "full", L"13자리 전체", L"All 13 digits"},
    {"SanitizeProfile", "share", L"공유용", L"For sharing"}, {"SanitizeProfile", "full", L"전체", L"Full"},
};

static const wchar_t *opt_label(const char *key, const char *val)
{
    int i;
    for (i = 0; i < (int)(sizeof k_opt / sizeof k_opt[0]); i++) {
        if (strcmp(k_opt[i].key, key) || strcmp(k_opt[i].val, val)) continue;
        return ui_is_ko() ? k_opt[i].ko : k_opt[i].en;
    }
    return NULL;
}

/* the n-th option of an enum key as the file stores it */
static int opt_at(const SKey *d, int n, char *out, size_t cap)
{
    const char *p = d->opts;
    int k = 0;
    out[0] = 0;
    while (p && *p) {
        const char *e = strchr(p, '|');
        int l = e ? (int)(e - p) : (int)strlen(p);
        if (k == n) { snprintf(out, cap, "%.*s", l, p); return 1; }
        k++;
        p = e ? e + 1 : p + l;
    }
    return 0;
}

static void settings_apply(Field *f, int code);
static int g_tab_show;                                                                                  /* the dialog's tab as the person last chose it (kept while the program runs) */

static void tab_show(void)
{
    int i, sel = dg.tabs ? (int)SendMessageW(dg.tabs, TCM_GETCURSEL, 0, 0) : 0;
    if (sel < 0) sel = 0;
    g_tab_show = sel;
    for (i = 0; i < dg.nf; i++) if (dg.f[i].tab >= 0) ShowWindow(dg.f[i].h, dg.f[i].tab == sel ? SW_SHOWNA : SW_HIDE);
}

static void settings_flush(void)                                                                      /* write every text box whose focus never left (Close, Esc, a click on another tab) */
{
    int i;
    for (i = 0; i < dg.nf; i++) if (dg.f[i].type == FT_EDIT) settings_apply(&dg.f[i], EN_KILLFOCUS);
}

static void settings_apply(Field *f, int code)
{
    const SKey *d = settings_def(f->name);
    char v[1100], norm[1100];
    wchar_t *w;
    if (!d || d->tab == ST_NONE) {                                                                      /* the buttons of the dialog */
        if (!strcmp(f->name, "purge_now") && code == BN_CLICKED) { settings_purge_all_start(); dlg_message(L"", 0); }
        else if (!strcmp(f->name, "recovery_purge") && code == BN_CLICKED) { rec_purge_all_start(); dlg_message(L"", 0); }       /* WP-2.8 */
        else if (!strcmp(f->name, "sumatra_bridge") && code == BN_CLICKED) bridge_settings_run();                                 /* WP-4.1 */
        else if (!strcmp(f->name, "clear_history") && code == BN_CLICKED) { hist_clear(); dlg_message(ui_is_ko() ? L"기록을 지웠습니다(고정한 문서는 남습니다)." : L"History cleared (pinned files stay).", 0); }
        return;
    }
    if (d->type == SK_BOOL) { if (code != BN_CLICKED) return; snprintf(v, sizeof v, "%d", SendMessageW(f->h, BM_GETCHECK, 0, 0) == BST_CHECKED); }
    else if (d->type == SK_ENUM) {
        int i = (int)SendMessageW(f->h, CB_GETCURSEL, 0, 0);
        if (code != CBN_SELCHANGE || i < 0 || !opt_at(d, i, v, sizeof v)) return;          /* the list shows words; the file keeps the value of appendix E */
    } else { if (code != EN_KILLFOCUS || !f->touched) return; futf8(f->name, v, sizeof v); }
    settings_normalise(d, v, norm, sizeof norm);
    if (!hist_profile()[0]) { dlg_message(ui_is_ko() ? L"설정을 저장하지 못했습니다(이 실행에는 기록 폴더가 없습니다)." : L"The setting could not be saved (this run has no profile folder).", 1); return; }
    settings_put_async(f->name, norm);                                                                   /* written on a thread of its own; always, so the last change wins */
    if (!strcmp(f->name, "Language") || !strcmp(f->name, "Theme")) dlg_message(ui_is_ko() ? L"다음에 Meok을 시작할 때부터 적용됩니다." : L"Takes effect the next time Meok starts.", 0);
    if (d->type == SK_INT || d->type == SK_STR || d->type == SK_COLOUR) { w = app_utf8_to_w(norm); SetWindowTextW(f->h, w ? w : L""); free(w); f->touched = 0; }       /* the value as it is kept: clamped, spelled in capitals */
}

static void settings_row(const SKey *d)
{
    char v[1100];
    wchar_t *w;
    settings_value(d->key, v, sizeof v);
    w = app_utf8_to_w(v);
    if (d->type == SK_BOOL) {
        HWND h = mkctl(L"BUTTON", label_of(d->key), WS_TABSTOP | BS_AUTOCHECKBOX, 0, dg.lx, dg.y, dg.cx + dg.cw - dg.lx, dg.rh - S(4), 0);
        if (h) SendMessageW(h, BM_SETCHECK, v[0] == '1' ? BST_CHECKED : BST_UNCHECKED, 0);
        addf(d->key, FT_CHECK, h);
        dg.y += dg.rh - S(2);
    } else if (d->type == SK_ENUM) {
        const wchar_t *items[6];
        wchar_t buf[6][40];
        int n = 0, sel = 0;
        const char *p = d->opts;
        while (p && *p && n < 6) {
            const char *e = strchr(p, '|');
            int l = e ? (int)(e - p) : (int)strlen(p);
            char val[40];
            const wchar_t *lab;
            snprintf(val, sizeof val, "%.*s", l, p);
            lab = opt_label(d->key, val);
            if (lab) items[n] = lab;
            else { int k; for (k = 0; k < l && k < 39; k++) buf[n][k] = (wchar_t)(unsigned char)p[k]; buf[n][k < 39 ? k : 39] = 0; items[n] = buf[n]; }
            if ((int)strlen(v) == l && !strncmp(v, p, (size_t)l)) sel = n;
            n++;
            p = e ? e + 1 : p + l;
        }
        row_combo(d->key, label_of(d->key), items, n, 0, NULL);
        combo_sel(d->key, sel);
    } else row_edit(d->key, label_of(d->key), w ? w : L"", d->type == SK_INT || d->type == SK_COLOUR ? S(100) : 0, 0);
    free(w);
}

/* One tab of the settings dialog: its rows and what belongs under them. The first tab is made with the window; the others are queued (PU_TAB) and made in later turns. */
/* WP-4.9 (R21): the sizes of the backup folder and of the recovery folder were counted while the tab was built, on the UI thread: a listing of up to 365 days of saves, slow on a redirected
 * profile. A worker counts them and posts the answer to the host window; the labels say "Calculating…" until then. The answer carries the serial of the dialog it was asked for and is
 * dropped when that dialog is gone. The count is read-only: it never touches a file. */
#define WM_MK_DLG_SIZES (WM_APP + 52)                                   /* lParam: SizesMsg * (the host window frees it); inside the WM_APP + 50 to 59 that dialogs.h gives to this file */
typedef struct { int serial, bfiles, rfiles; long long bbytes, rbytes; } SizesMsg;
static int g_sizes_delay;                                                /* dlg-sizes-delay MS: a script makes the worker wait, to see the labels as they are while it works */

static DWORD WINAPI sizes_main(LPVOID arg)
{
    SizesMsg *m = (SizesMsg *)arg;
    if (g_sizes_delay > 0) Sleep((DWORD)g_sizes_delay);
    m->bbytes = settings_backup_size(&m->bfiles);
    m->rbytes = rec_dir_size(&m->rfiles);
    if (!g_host || !PostMessageW(g_host, WM_MK_DLG_SIZES, 0, (LPARAM)m)) free(m);
    return 0;
}

static void sizes_start(void)
{
    SizesMsg *m = (SizesMsg *)calloc(1, sizeof *m);
    HANDLE h;
    if (!m) return;
    m->serial = dg.serial;
    h = CreateThread(NULL, 0, sizes_main, m, 0, NULL);
    if (h) CloseHandle(h); else free(m);
}

static void sizes_done(SizesMsg *m)
{
    wchar_t t[100];
    Field *fb, *fr;
    if (m->serial == dg.serial && dg.win && dg.kind == DK_SETTINGS && (fb = fld("backup_info")) != NULL) {
        _snwprintf(t, 100, ui_is_ko() ? L"%d개 · %.1f MB" : L"%d files · %.1f MB", m->bfiles, (double)m->bbytes / (1024.0 * 1024.0));
        SetWindowTextW(fb->h, t);
        if ((fr = fld("recovery_info")) != NULL) {
            _snwprintf(t, 100, ui_is_ko() ? L"%d개 · %.1f MB" : L"%d files · %.1f MB", m->rfiles, (double)m->rbytes / (1024.0 * 1024.0));
            SetWindowTextW(fr->h, t);
        }
    }
    free(m);
}

static void settings_tab(int t)
{
    int i;
    HWND bp;
    settings_snapshot_begin();                                                                             /* one read of the file for the rows of this tab, whichever turn it is made in */
    dg.cur_tab = t;
    dg.y = dg.stop;
    dg.cx = dg.scx;
    for (i = 0; i < settings_count(); i++) if (settings_def_at(i)->tab == t) settings_row(settings_def_at(i));
    if (t == ST_GENERAL) {
        bp = mkctl(L"BUTTON", ui_is_ko() ? L"기록 지우기" : L"Clear history", WS_TABSTOP | BS_PUSHBUTTON, 0, dg.lx, dg.y + S(6), S(140), dg.rh - S(2), 0);
        addf("clear_history", FT_BUTTON, bp);
        dg.y += dg.rh + S(6);
        bp = mkctl(L"BUTTON", ui_is_ko() ? L"SumatraPDF에서 Ctrl+E로 열기 설정" : L"Set up Ctrl+E in SumatraPDF", WS_TABSTOP | BS_PUSHBUTTON, 0, dg.lx, dg.y + S(6), S(300), dg.rh - S(2), 0);       /* WP-4.1 (design 10.3) */
        addf("sumatra_bridge", FT_BUTTON, bp);
        dg.y += dg.rh + S(6);
    }
    if (t == ST_BACKUP) {
        wchar_t dir[560], m[100];
        settings_backup_dir(dir, 560);
        addf("backup_label", FT_LABEL, mkctl(L"STATIC", ui_is_ko() ? L"백업 폴더" : L"Backup folder", SS_LEFT, 0, dg.lx, dg.y + S(8), dg.w - 2 * dg.lx, S(18), 0));
        addf("backup_dir", FT_LABEL, mkctl(L"STATIC", dir[0] ? dir : L"-", SS_LEFT | SS_NOPREFIX | SS_PATHELLIPSIS, 0, dg.lx, dg.y + S(26), dg.w - 2 * dg.lx, S(18), 0));
        _snwprintf(m, 100, L"%ls", ui_is_ko() ? L"계산 중…" : L"Calculating…");                    /* WP-4.9 (R21): the two folders are counted on a worker (sizes_start); the labels are filled in when it answers */
        addf("backup_info", FT_LABEL, mkctl(L"STATIC", m, SS_LEFT | SS_NOPREFIX, 0, dg.lx, dg.y + S(44), dg.w - 2 * dg.lx, S(18), 0));
        bp = mkctl(L"BUTTON", ui_is_ko() ? L"지금 비우기" : L"Empty now", WS_TABSTOP | BS_PUSHBUTTON, 0, dg.lx, dg.y + S(70), S(140), dg.rh - S(2), 0);
        addf("purge_now", FT_BUTTON, bp);
        dg.y += S(110);
        {                                                                                        /* WP-2.8: the recovery folder, listed like the backup folder (design 4.8) */
            wchar_t rd[1040], rm[100];
            wchar_t *w = app_utf8_to_w(rec_dir());
            _snwprintf(rd, 1040, L"%ls", w && w[0] ? w : L"-");
            free(w);
            addf("recovery_label", FT_LABEL, mkctl(L"STATIC", DT(R_PURGE_LABEL), SS_LEFT, 0, dg.lx, dg.y + S(2), dg.w - 2 * dg.lx, S(18), 0));
            addf("recovery_dir", FT_LABEL, mkctl(L"STATIC", rd, SS_LEFT | SS_NOPREFIX | SS_PATHELLIPSIS, 0, dg.lx, dg.y + S(20), dg.w - 2 * dg.lx, S(18), 0));
            _snwprintf(rm, 100, L"%ls", ui_is_ko() ? L"계산 중…" : L"Calculating…");
            addf("recovery_info", FT_LABEL, mkctl(L"STATIC", rm, SS_LEFT | SS_NOPREFIX, 0, dg.lx, dg.y + S(38), dg.w - 2 * dg.lx, S(18), 0));
            bp = mkctl(L"BUTTON", ui_is_ko() ? L"복구 폴더 비우기" : L"Empty recovery folder", WS_TABSTOP | BS_PUSHBUTTON, 0, dg.lx, dg.y + S(62), S(160), dg.rh - S(2), 0);
            addf("recovery_purge", FT_BUTTON, bp);
            dg.y += S(100);
        }
        sizes_start();
    }
    if (dg.y > dg.sbottom) dg.sbottom = dg.y;
    dg.cur_tab = -1;
    settings_snapshot_end();
}

static void build_settings(void)
{
    static const wchar_t *tabs_ko[4] = {L"일반", L"가림", L"주석", L"백업"}, *tabs_en[4] = {L"General", L"Redaction", L"Comments", L"Backup"};
    TCITEMW it;
    int t;
    dg.lx = S(16); dg.cx = dg.lx + S(250); dg.cw = S(220); dg.w = S(520); dg.y = S(10);
    dg.cur_tab = -1;
    dg.tabs = CreateWindowExW(0, WC_TABCONTROLW, L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_CLIPSIBLINGS | (th_dark() ? TCS_BUTTONS | TCS_FLATBUTTONS | TCS_OWNERDRAWFIXED : 0), S(8), S(8), dg.w - S(16), S(34), dg.win, NULL, GetModuleHandleW(NULL), NULL);
    if (dg.tabs) SendMessageW(dg.tabs, WM_SETFONT, (WPARAM)frame_font(), TRUE);
    memset(&it, 0, sizeof it);
    it.mask = TCIF_TEXT;
    for (t = 0; t < 4 && dg.tabs; t++) { it.pszText = (wchar_t *)(ui_is_ko() ? tabs_ko[t] : tabs_en[t]); SendMessageW(dg.tabs, TCM_INSERTITEMW, (WPARAM)t, (LPARAM)&it); }
    dg.stop = S(52);
    dg.scx = dg.cx;
    dg.sbottom = 0;
    for (t = 0; t < 4; t++) {                                                                              /* the window and the tab bar now; each tab in a turn of its own (and all at once for a script) */
        if (dg.defer && dg.npend < MAXPEND) { PendUnit u; memset(&u, 0, sizeof u); u.kind = PU_TAB; u.tabno = t; dg.pend[dg.npend++] = u; }
        else settings_tab(t);
    }
}

/* What follows the last tab: the message line and the Close button (made last, so that they come last in the order of Tab), the chosen tab shown, and every box as it was found. */
static void settings_tail(void)
{
    int i;
    dg.cur_tab = -1;
    dg.y = dg.sbottom + S(6);
    dg.cx = dg.scx;
    status_line();
    {
        int bw = S(96), bh = S(28);
        dg.ok = mkctl(L"BUTTON", DT(B_CLOSE), WS_TABSTOP | BS_DEFPUSHBUTTON, 0, dg.w - dg.lx - bw, dg.y, bw, bh, IDOK);
        dg.y += bh + S(14);
    }
    if (dg.tabs) SendMessageW(dg.tabs, TCM_SETCURSEL, (WPARAM)g_tab_show, 0);
    for (i = 0; i < dg.nf; i++) dg.f[i].touched = 0;
    tab_show();
}

/* ------------------------------------------------------------------ actions of the primary button */

static void fmt_size(long long n, wchar_t *out, size_t cap)
{
    if (n < 0) _snwprintf(out, cap, L"?");
    else if (n < 1024) _snwprintf(out, cap, L"%lld B", n);
    else if (n < 1024 * 1024) _snwprintf(out, cap, L"%lld KB", (n + 512) / 1024);
    else _snwprintf(out, cap, L"%.1f MB", (double)n / (1024.0 * 1024.0));
}

static const wchar_t *base_of(const char *u8, wchar_t *buf, size_t n)
{
    wchar_t *w = app_utf8_to_w(u8), *s;
    _snwprintf(buf, n, L"%ls", w ? (s = wcsrchr(w, L'\\')) ? s + 1 : w : L"");
    free(w);
    return buf;
}

static void act_stamp(void)
{
    mk_stamp st;
    mk_stamp_ext ext;
    DJob *j;
    if (dg.busy) return;
    if (collect_stamp(&st, &ext)) { err_show("USAGE", "", NULL, ERR_DIALOG); return; }
    if (dg.kind != DK_BATES && dg.kind != DK_PAGENO && !st.text[0]) { err_show("STAMP_EMPTY", "", NULL, ERR_DIALOG); return; }     /* the core only sees an empty text after the tokens are filled in */
    if (dg.kind != DK_BATES) {                                                                           /* WP-2.9 (C70): a word in braces that is not a token would print as typed on every page: refused, with the tokens that exist */
        char tk[6][24], list[160] = "";
        int nt = mk_stamp_unknown_tokens(st.text, tk, 6), i;
        for (i = 0; i < nt; i++) snprintf(list + strlen(list), sizeof list - strlen(list), "%s%s", i ? " " : "", tk[i]);
        if (nt) { err_show("STAMP_UNKNOWN_TOKEN", "", list, ERR_DIALOG); return; }
    }

    j = new_job(DJ_APPLY);
    if (!j) return;
    j->st = st; j->ext = ext;
    snprintf(dg.atext, sizeof dg.atext, "%s", st.text);
    dlg_message(L"", 0);
    set_busy(1);
    pv_drop();
    submit(j);
}

static void act_remove(int all)
{
    DJob *j;
    int sel = fsel("list");
    if (dg.busy || (!all && (sel < 0 || sel >= dg.nrows))) return;
    if (all && dg.nrows == 0) return;
    j = new_job(DJ_REMOVE);
    if (!j) return;
    if (!all) snprintf(j->id, sizeof j->id, "%s", dg.rows[sel].id);
    set_busy(1);
    submit(j);
}

static void compress_trial(void)
{
    DJob *j = new_job(DJ_TRIAL);
    wchar_t w[130];
    if (!j) return;
    j->a = fsel("preset") < 0 ? 0 : fsel("preset");
    snprintf(j->target, sizeof j->target, "%s", dg.final_path);
    ftext("docpw", w, 130);
    { char *u = app_w_to_utf8(w); snprintf(j->pw, sizeof j->pw, "%s", u ? u : ""); if (u) SecureZeroMemory(u, strlen(u)); free(u); }
    SecureZeroMemory(w, sizeof w);
    dg.trial_ok = 0;
    dlg_message(L"", 0);
    { Field *f = fld("info"); if (f) SetWindowTextW(f->h, DT(C_WORK)); }
    set_busy(1);
    submit(j);
}

static void act_compress(void)
{
    DJob *j;
    if (dg.busy || !dg.trial_ok) return;
    j = new_job(DJ_COMMIT);
    if (!j) return;
    snprintf(j->trial, sizeof j->trial, "%s", dg.trial_path);
    snprintf(j->target, sizeof j->target, "%s", dg.final_path);
    j->a = (int)dg.before;
    set_busy(1);
    submit(j);
}

static void act_password(void)
{
    DJob *j;
    wchar_t a[130], b[130], o[130], d[130];
    char *u;
    int mode = fchecked("mode_remove"), perms = (int)MK_PERM_ALL;
    static const struct { const char *n; int bits; } pm[6] = {{"perm_print", MK_PERM_PRINT | MK_PERM_PRINT_HQ}, {"perm_copy", MK_PERM_COPY}, {"perm_modify", MK_PERM_MODIFY},
                                                              {"perm_annot", MK_PERM_ANNOTATE}, {"perm_form", MK_PERM_FORM}, {"perm_assemble", MK_PERM_ASSEMBLE}};
    int i;
    if (dg.busy) return;
    ftext("user_pw", a, 130); ftext("user_pw2", b, 130); ftext("owner_pw", o, 130); ftext("docpw", d, 130);
    if (!mode && !a[0] && !o[0]) { err_show("PASSWORD_EMPTY", "", NULL, ERR_DIALOG); goto wipe; }
    if (!mode && wcscmp(a, b)) { err_show("PASSWORD_MISMATCH", "", NULL, ERR_DIALOG); goto wipe; }
    for (i = 0; i < 6; i++) if (!fchecked(pm[i].n)) perms &= ~pm[i].bits;
    j = new_job(DJ_ENCRYPT);
    if (j) {
        j->mode = mode; j->perms = perms;
        u = app_w_to_utf8(a); snprintf(j->user_pw, sizeof j->user_pw, "%s", u ? u : ""); if (u) SecureZeroMemory(u, strlen(u)); free(u);
        u = app_w_to_utf8(o); snprintf(j->owner_pw, sizeof j->owner_pw, "%s", u ? u : ""); if (u) SecureZeroMemory(u, strlen(u)); free(u);
        u = app_w_to_utf8(d); snprintf(j->pw, sizeof j->pw, "%s", u ? u : ""); if (u) SecureZeroMemory(u, strlen(u)); free(u);
        dlg_message(L"", 0);
        set_busy(1);
        submit(j);
    }
wipe:
    SecureZeroMemory(a, sizeof a); SecureZeroMemory(b, sizeof b); SecureZeroMemory(o, sizeof o); SecureZeroMemory(d, sizeof d);
}

static void act_flatten(void)
{
    DJob *j;
    if (dg.busy) return;
    if (!fchecked("annots") && !fchecked("forms")) { err_show("USAGE", "", NULL, ERR_DIALOG); return; }
    j = new_job(DJ_FLATTEN);
    if (!j) return;
    j->a = fchecked("annots"); j->b = fchecked("forms");
    set_busy(1);
    submit(j);
}

/* WP-2.9 (C86): what was typed in the properties dialog while the file asked for its owner password. The box takes the dialog's place (one dialog at a time); once the password is
 * accepted the properties open again with the typed text in the fields, ready for the same Apply. */
static struct { char v[4][600]; int mask, valid; } g_props_keep;
static void props_resume(void *p) { (void)p; g_props_keep.valid = 1; open_kind(DK_PROPS, 0); }
static void props_drop(void *p) { (void)p; memset(&g_props_keep, 0, sizeof g_props_keep); }

static void act_props(void)
{
    static const char *const nm[4] = {"title", "author", "subject", "keywords"};
    DJob *j;
    int k, mask = 0;
    char v[4][600];
    if (dg.busy) return;
    for (k = 0; k < 4; k++) {
        futf8(nm[k], v[k], sizeof v[k]);
        if (strcmp(v[k], dg.prop_orig[k])) mask |= 1 << k;
    }
    if (!mask) { frame_notice(DT(M_NOCHANGE)); dlg_close(); return; }
    if (frame_perm_lacks(MK_PERM_MODIFY)) {                                                             /* a change of properties is a change: the file may ask for its owner password */
        memset(&g_props_keep, 0, sizeof g_props_keep);
        for (k = 0; k < 4; k++) snprintf(g_props_keep.v[k], sizeof g_props_keep.v[k], "%s", v[k]);
        g_props_keep.mask = mask;
        if (dlg_perm_hold(MK_PERM_MODIFY, props_resume, props_drop, NULL)) return;
        memset(&g_props_keep, 0, sizeof g_props_keep);
    }
    j = new_job(DJ_PSET);
    if (!j) return;
    for (k = 0; k < 4; k++) if ((mask >> k) & 1) snprintf(j->meta[k], sizeof j->meta[k], "%s", v[k]);
    j->meta_mask = mask;
    set_busy(1);
    submit(j);
}

static int backup_wanted(void);

static void act_notice(void)
{
    int always = fchecked("always");
    dlg_close();
    settings_put_async("SaveNoticeShown", "1");
    if (always) settings_put_async("SaveAsByDefault", "1");
    if (always) dlg_save_as(NULL);
    else annot_save_to(frame_path(), 1, backup_wanted());
}

static void act_openpw(void)
{
    wchar_t pw[130], path[1040];
    char *u;
    ftext("password", pw, 130);
    _snwprintf(path, 1040, L"%ls", dg.open_path);
    dlg_close();
    u = app_w_to_utf8(pw);
    dt_set_password(u ? u : "");
    if (u) SecureZeroMemory(u, strlen(u));
    free(u);
    SecureZeroMemory(pw, sizeof pw);
    if (!_wcsicmp(path, frame_path())) frame_open_again(path, 0); else frame_open_file(path);                  /* 1.0.3: a file that was to be opened without history still is */
}

/* WP-2.9 (D4). The command that asked for the owner password is run again once the doc thread has accepted it. */
/* What waits for the owner password: a callback (the command that asked, a held annotation job, the properties that were typed) and, when the box is cancelled or closed, what frees it. */
static struct { void (*resume)(void *); void (*drop)(void *); void *arg; } g_perm;
static void perm_drop(void) { void (*d)(void *) = g_perm.drop; void *a = g_perm.arg; memset(&g_perm, 0, sizeof g_perm); if (d) d(a); }
int dlg_holds(void) { return g_perm.resume != NULL; }
static unsigned g_perm_told;                                                                                   /* the document for which "restriction ignored" was said (HonorPermissions = 0) */

static void act_ownerpw(void)
{
    DJob *j;
    wchar_t pw[130];
    char *u;
    if (dg.busy) return;
    ftext("owner_pw", pw, 130);
    if (!pw[0]) return;
    j = new_job(DJ_AUTH);
    if (!j) return;
    u = app_w_to_utf8(pw);
    snprintf(j->pw, sizeof j->pw, "%s", u ? u : "");
    if (u) SecureZeroMemory(u, strlen(u));
    free(u);
    SecureZeroMemory(pw, sizeof pw);
    dlg_message(DT(W_CHECKING), 0);
    set_busy(1);
    submit(j);
}

static void act_recover(int what)                                                                       /* WP-2.8 */
{
    if (what == REC_RECOVER && g_rec_state == MK_REC_ORIG_CHANGED) return;                            /* cannot be applied to a file that is not the one it was made from */
    g_rec_answered = 1;                                                                                  /* dlg_close must not take this for "later" */
    dlg_close();
    rec_answer(what);
}

static void act_verify(void)
{
    DJob *j;
    wchar_t *w;
    int len;
    char *u;
    Field *f = fld("terms");
    if (!f || dg.busy) return;
    len = GetWindowTextLengthW(f->h);
    w = (wchar_t *)calloc((size_t)len + 2, sizeof(wchar_t));
    if (!w) return;
    GetWindowTextW(f->h, w, len + 1);
    u = app_w_to_utf8(w);
    free(w);
    if (!u || (!u[0] && !fchecked("cleanup")) || strspn(u, " \t\r\n") == strlen(u)) {
        if (!fchecked("cleanup")) { free(u); dlg_message(DT(V_EMPTY), 1); return; }
    }
    j = new_job(DJ_VERIFY);
    if (!j) { free(u); return; }
    j->terms = u;
    j->cleanup = fchecked("cleanup");
    dlg_message(DT(V_WORK), 0);
    set_busy(1);
    submit(j);
}

static void act_apply(void)
{
    if (((dg.kind >= DK_WATERMARK && dg.kind <= DK_FLATTEN) || dg.kind == DK_PROPS) && frame_doc_busy()) return;
    switch (dg.kind) {
    case DK_WATERMARK: case DK_HEADER: case DK_PAGENO: case DK_BATES: act_stamp(); break;
    case DK_UNSTAMP: act_remove(0); break;
    case DK_COMPRESS: act_compress(); break;
    case DK_PASSWORD: act_password(); break;
    case DK_FLATTEN: act_flatten(); break;
    case DK_PROPS: act_props(); break;
    case DK_NOTICE: act_notice(); break;
    case DK_OPENPW: act_openpw(); break;
    case DK_OWNERPW: act_ownerpw(); break;
    case DK_RECOVER: act_recover(REC_RECOVER); break;
    case DK_SETTINGS: case DK_FONTS: case DK_HELP: case DK_ABOUT: dlg_close(); break;
    case DK_VERIFY: act_verify(); break;
    default: break;
    }
}

/* ------------------------------------------------------------------ the answers */

static void fill_rows(DResult *r)
{
    int i;
    Field *f = fld("list");
    dg.nrows = r->n < 64 ? r->n : 64;
    if (r->rows) memcpy(dg.rows, r->rows, (size_t)dg.nrows * sizeof(Row));
    if (!f) return;
    SendMessageW(f->h, LB_RESETCONTENT, 0, 0);
    for (i = 0; i < dg.nrows; i++) {
        wchar_t k[40], line[240];
        kind_text(dg.rows[i].kind, k, 40);
        { wchar_t *id = app_utf8_to_w(dg.rows[i].id); _snwprintf(line, 240, ui_is_ko() ? L"%ls   %ls   %ls   (%d쪽)" : L"%ls   %ls   %ls   (%d pages)", id ? id : L"", k, dg.rows[i].text, dg.rows[i].pages); free(id); }
        SendMessageW(f->h, LB_ADDSTRING, 0, (LPARAM)line);
    }
    if (dg.nrows) SendMessageW(f->h, LB_SETCURSEL, 0, 0);
    if (dg.ok) EnableWindow(dg.ok, dg.nrows > 0 && !dg.busy);
    fenable("remove_all", dg.nrows > 0);
    dlg_message(dg.nrows ? L"" : DT(I_NO_STAMPS), 0);
}

static void remember_all(void)                                     /* the last values of this dialog (text fields only; passwords never) */
{
    int i;
    for (i = 0; i < dg.nf; i++) {
        wchar_t t[200];
        if (dg.f[i].type != FT_EDIT && dg.f[i].type != FT_COMBO) continue;
        if (strstr(dg.f[i].name, "pw") || !strcmp(dg.f[i].name, "password") || !strcmp(dg.f[i].name, "range_text")) continue;
        GetWindowTextW(dg.f[i].h, t, 200);
        mem_put(dg.kind, dg.f[i].name, t);
    }
}

static void done(const wchar_t *notice_text)
{
    frame_notice(notice_text);
    dlg_close();
}

static void on_result(DResult *r);

/* Adds one report entry to the text of the font report, broken at spaces for the width of the edit box and with the line feeds the control wants (WP-2.9c, C83). Left to itself the control
 * breaks a line anywhere Windows allows, and put "pages 1" and "-4" on two lines. A range such as 1-4 has no space in it, so it is never cut.
 * WP-4.9 (R21): the length of the text so far is carried by the caller (`*len`), so that an entry costs its own length and not the length of the whole report (it was a wcslen over a buffer of up
 * to 16,000 characters for every character appended), and the device context and the font are taken once for the whole report (ReportWrap), not once per entry. */
typedef struct { HDC dc; HGDIOBJ old; HWND edit; int width; } ReportWrap;

static void report_wrap_begin(ReportWrap *rw, HWND edit)
{
    RECT fr = {0, 0, 0, 0};
    memset(rw, 0, sizeof *rw);
    rw->edit = edit;
    if (!edit) return;
    rw->dc = GetDC(edit);
    SendMessageW(edit, EM_GETRECT, 0, (LPARAM)&fr);
    rw->width = fr.right - fr.left - S(4);
    if (rw->dc) rw->old = SelectObject(rw->dc, frame_font());
}

static void report_wrap_end(ReportWrap *rw)
{
    if (!rw->dc) return;
    SelectObject(rw->dc, rw->old);
    ReleaseDC(rw->edit, rw->dc);
    rw->dc = NULL;
}

static void report_append(wchar_t *all, size_t cap, size_t *len, const ReportWrap *rw, const wchar_t *line)
{
    wchar_t *w = rw->dc ? ui_wrap(rw->dc, line, rw->width) : NULL, *p;
    for (p = w ? w : (wchar_t *)line; *p; p++) {
        if (*len + 3 >= cap) break;
        if (*p == L'\n') { all[(*len)++] = L'\r'; all[(*len)++] = L'\n'; } else all[(*len)++] = *p;
    }
    all[*len] = 0;
    free(w);
}

void dlg_on_result(void *p)
{
    DResult *r = (DResult *)p;
    double t0 = app_ms(), ms;
    int op = r->op;
    on_result(r);
    if (changes(op) && g_changing > 0) g_changing--;
    ms = app_ms() - t0;
    if (op > 0 && op < 16 && ms > g_ui_ms[op]) g_ui_ms[op] = ms;
}

static void on_result(DResult *r)
{
    wchar_t m[500], a[40], b[40], nm[300];
    dt_result_handled();
    if (!dg.win || r->serial != dg.serial) {                                                           /* the dialog is gone: a trial file it made goes too */
        if (r->op == DJ_TRIAL && r->ok && r->trial[0]) { DJob *j = new_job(DJ_DISCARD); if (j) { snprintf(j->trial, sizeof j->trial, "%s", r->trial); dt_job(djob_run, j); } }
        if (changes(r->op) && r->ok) annot_sync(-1, -1, 1);                                            /* 1.0.1: the document was changed; without this it could be closed without a question */
        goto out;
    }
    if (r->op != DJ_PREVIEW) set_busy(0);
    switch (r->op) {
    case DJ_PREVIEW:
        if (r->pv_seq != dg.pv_sent || !strcmp(r->code, "DROPPED")) break;                             /* an older request, or one that OK took back */
        if (r->ok && r->px) {
            pv_free();
            dg.pv_px = r->px; dg.pv_w = r->w; dg.pv_h = r->h; r->px = NULL;
            dg.pv_ink = (int)r->ink; dg.pv_mass = r->mass; dg.pv_state = 2;                          /* the statistics came with the picture (job_preview, WP-4.9) */
        } else dg.pv_state = !strcmp(r->code, "REDO") ? 4 : 3;
        dg.pv_seq = r->pv_seq;
        if (dg.preview) InvalidateRect(dg.preview, NULL, FALSE);
        break;
    case DJ_APPLY:
        if (!r->ok) { err_show(r->code, r->msg, NULL, ERR_DIALOG); if (dg.pv_state == 1) pv_request(); break; }            /* 1.1: OK had taken the picture back */
        remember_all();
        remember_text(dg.atext);
        annot_sync(-1, -1, 1);
        _snwprintf(m, 500, DT(I_STAMPED), r->pages);
        done(m);
        break;
    case DJ_LIST: case DJ_REMOVE:
        if (r->op == DJ_REMOVE) { if (!r->ok) { err_show(r->code, r->msg, NULL, ERR_DIALOG); break; } annot_sync(-1, -1, 1); }
        if (r->ok) { fill_rows(r); if (r->op == DJ_REMOVE) frame_notice(DT(I_REMOVED)); }
        else err_show(r->code, r->msg, NULL, ERR_DIALOG);
        break;
    case DJ_FLATTEN:
        if (!r->ok) { err_show(r->code, r->msg, NULL, ERR_DIALOG); break; }
        annot_sync(-1, -1, 1);
        done(DT(F_DONE));
        break;
    case DJ_PGET: {
        static const char *const nmf[4] = {"title", "author", "subject", "keywords"};
        int k;
        wchar_t sz[40];
        if (!r->ok) { err_show(r->code, r->msg, NULL, ERR_DIALOG); break; }
        for (k = 0; k < 4; k++) {
            wchar_t *w = app_utf8_to_w(r->meta[k]);
            fset(nmf[k], w ? w : L"");
            free(w);
            snprintf(dg.prop_orig[k], sizeof dg.prop_orig[k], "%s", r->meta[k]);
        }
        if (g_props_keep.valid) {                                                                      /* WP-2.9 (C86): the text that was typed before the password */
            for (k = 0; k < 4; k++) if ((g_props_keep.mask >> k) & 1) { wchar_t *w = app_utf8_to_w(g_props_keep.v[k]); fset(nmf[k], w ? w : L""); free(w); }
            memset(&g_props_keep, 0, sizeof g_props_keep);
        }
        fmt_size(r->before, sz, 40);
        _snwprintf(m, 500, DT(M_INFO), r->pages, sz);
        { Field *f = fld("info"); if (f) SetWindowTextW(f->h, m); }
        break;
    }
    case DJ_PSET:
        if (!r->ok) { err_show(r->code, r->msg, NULL, ERR_DIALOG); break; }
        annot_sync(-1, -1, 1);
        done(DT(M_DONE));
        break;
    case DJ_AUTH:                                                                                      /* WP-2.9 (D4): the owner password */
        if (!r->ok) {                                                                                  /* wrong: say so, keep the box so that it can be tried again or cancelled */
            Field *f = fld("owner_pw");
            err_show("PASSWORD_WRONG", "", NULL, ERR_DIALOG);
            if (f) { SetWindowTextW(f->h, L""); if (!st_active()) app_set_focus(f->h); }
            break;
        }
        {
            void (*resume)(void *) = g_perm.resume;
            void *arg = g_perm.arg;
            memset(&g_perm, 0, sizeof g_perm);                                                         /* taken: dlg_close must not drop it */
            frame_perm_unlocked(r->doc);                                                               /* the owner for the rest of the session */
            dlg_close();
            if (resume) resume(arg);                                                                   /* what asked: the command, the held annotation job, the typed properties */
        }
        break;
    case DJ_TRIAL: {
        Field *f = fld("info");
        if (!r->ok) { err_show(r->code, r->msg, NULL, ERR_DIALOG); if (f) SetWindowTextW(f->h, L""); break; }
        snprintf(dg.final_path, sizeof dg.final_path, "%s", r->target);
        snprintf(dg.trial_path, sizeof dg.trial_path, "%s", r->trial);
        dg.before = r->before; dg.after = r->after; dg.trial_ok = 1; dg.trial_preset = fsel("preset");
        fmt_size(r->before, a, 40); fmt_size(r->after, b, 40);
        if (r->after < r->before) _snwprintf(m, 500, DT(C_SIZES), a, b, (int)((r->before - r->after) * 100 / (r->before ? r->before : 1)));
        else _snwprintf(m, 500, DT(C_BIGGER), a, b);
        _snwprintf(m + wcslen(m), 500 - wcslen(m), L"\n%ls", base_of(r->target, nm, 300));
        if (f) SetWindowTextW(f->h, m);
        EnableWindow(dg.ok, TRUE);
        break;
    }
    case DJ_FONTS: {                                                                                    /* WP-2.7 (C37): the report of the core, in words */
        Field *rep = fld("report"), *sum = fld("summary");
        wchar_t *all = (wchar_t *)calloc(16000, sizeof(wchar_t)), line[500], head[300];
        size_t alen = 0;
        ReportWrap rw;
        char *p, *e;
        if (!r->ok) { err_show(r->code, r->msg, NULL, ERR_DIALOG); free(all); break; }
        dlg_message(L"", 0);
        if (r->n) _snwprintf(head, 300, DT(F_SUMMARY), r->n, r->pages, r->w, r->h);
        else _snwprintf(head, 300, L"%ls", ui_is_ko() ? L"이 문서에는 글꼴이 없습니다." : L"This document has no fonts.");
        if (sum) SetWindowTextW(sum->h, head);
        report_wrap_begin(&rw, rep ? rep->h : NULL);
        for (p = r->text; all && p && *p; p = e ? e + 1 : p + strlen(p)) {
            char *f1, *f2, *f3, name[160] = "", type[40] = "", what[300] = "", pages[100] = "";
            wchar_t *wn, *wt, *ww;
            e = strchr(p, '\n');
            if (e) *e = 0;
            f1 = strchr(p, '\x1e'); f2 = f1 ? strchr(f1 + 1, '\x1e') : NULL; f3 = f2 ? strchr(f2 + 1, '\x1e') : NULL;
            if (!f1 || !f2 || !f3) continue;
            snprintf(name, sizeof name, "%.*s", (int)(f1 - p), p); snprintf(type, sizeof type, "%.*s", (int)(f2 - f1 - 1), f1 + 1);
            snprintf(what, sizeof what, "%.*s", (int)(f3 - f2 - 1), f2 + 1); snprintf(pages, sizeof pages, "%s", f3 + 1);
            wn = app_utf8_to_w(name); wt = app_utf8_to_w(type);
            if (!strncmp(what, "%EMB%", 5)) _snwprintf(line, 500, L"%ls (%ls): %ls", wn, wt, DT(F_EMBEDDED));
            else if (!strncmp(what, "%SYS%", 5)) {
                char *us = strchr(what, '\x1f');
                char fam[120] = "", file[120] = "";
                wchar_t *wf, *wl;
                if (us) { snprintf(fam, sizeof fam, "%.*s", (int)(us - what - 5), what + 5); snprintf(file, sizeof file, "%s", us + 1); }
                wf = app_utf8_to_w(fam); wl = app_utf8_to_w(file);
                _snwprintf(line, 500, L"%ls (%ls): ", wn, wt);
                _snwprintf(line + wcslen(line), 500 - wcslen(line), DT(F_SUBST_SYS), wf, wl);
                free(wf); free(wl);
            } else if (!strncmp(what, "%BUILTIN%", 9)) {
                wchar_t *wf = app_utf8_to_w(what + 9);
                _snwprintf(line, 500, L"%ls (%ls): ", wn, wt);
                _snwprintf(line + wcslen(line), 500 - wcslen(line), DT(F_SUBST_BUILTIN), wf);
                free(wf);
            } else _snwprintf(line, 500, L"%ls (%ls): %ls", wn, wt, DT(F_MISSING));
            ww = app_utf8_to_w(pages);
            if (ww && ww[0]) _snwprintf(line + wcslen(line), 500 - wcslen(line), L" · %ls\x00a0%ls", ui_is_ko() ? L"쪽" : L"pages", ww);       /* a no-break space: the word and its range stay together (C83) */
            if (alen + wcslen(line) + 4 < 16000) {
                report_append(all, 16000, &alen, &rw, line);
                if (alen + 5 <= 16000) { all[alen++] = L'\r'; all[alen++] = L'\n'; all[alen++] = L'\r'; all[alen++] = L'\n'; all[alen] = 0; }          /* the blank line between two entries */
            }
            free(wn); free(wt); free(ww);
        }
        report_wrap_end(&rw);
        if (rep) SetWindowTextW(rep->h, all ? all : L"");
        free(all);
        break;
    }
    case DJ_VERIFY: {                                                                                   /* WP-2.7 (C31, 파일 검증…): the result goes to the result dialog of the redaction screen */
        if (!r->ok) { err_show(r->code[0] ? r->code : "INTERNAL", r->msg, NULL, ERR_DIALOG); break; }
        dlg_close();
        vd_feed_standalone(r->json ? r->json : "");
        break;
    }
    case DJ_COMMIT:
        if (!r->ok) { err_show(r->code, r->msg, NULL, ERR_DIALOG); break; }
        fmt_size(dg.before, a, 40); fmt_size(r->after, b, 40);
        dg.trial_path[0] = 0;                                                                          /* committed: the close must not delete it */
        _snwprintf(m, 500, DT(C_DONE), base_of(r->target, nm, 300), a, b);
        done(m);
        break;
    case DJ_ENCRYPT:
        if (!r->ok) { err_show(r->code, r->msg, NULL, ERR_DIALOG); break; }
        _snwprintf(m, 500, DT(P_DONE), base_of(r->target, nm, 300));
        done(m);
        break;
    default: break;
    }
out:
    free(r->px); free(r->rows); free(r->text); free(r->json); free(r);
}

/* ------------------------------------------------------------------ the window */

static void pick_colour(void)
{
    CHOOSECOLORW cc;
    static COLORREF custom[16];
    wchar_t t[40];
    float rgb[3];
    if (st_active()) return;                                                                          /* the common dialog would wait for a person */
    ftext("color", t, 40);
    memset(&cc, 0, sizeof cc);
    cc.lStructSize = sizeof cc; cc.hwndOwner = dg.win; cc.lpCustColors = custom; cc.Flags = CC_RGBINIT | CC_FULLOPEN;
    if (hex_colour(t, rgb)) cc.rgbResult = RGB((int)(rgb[0] * 255 + 0.5f), (int)(rgb[1] * 255 + 0.5f), (int)(rgb[2] * 255 + 0.5f));
    if (ChooseColorW(&cc)) { _snwprintf(t, 40, L"#%02X%02X%02X", GetRValue(cc.rgbResult), GetGValue(cc.rgbResult), GetBValue(cc.rgbResult)); fset("color", t); }
}

static int is_stamp_kind(void) { return dg.kind >= DK_WATERMARK && dg.kind <= DK_BATES; }

static void field_changed(Field *f, int code)
{
    if (dg.kind == DK_RECOVER) { if (!strcmp(f->name, "discard") && code == BN_CLICKED) act_recover(REC_DISCARD); return; }
    if (dg.kind == DK_SETTINGS) { if (code == EN_CHANGE) f->touched = 1; settings_apply(f, code); return; }
    if (!strcmp(f->name, "angle") && f->type == FT_DROP) fenable("angle_deg", fsel("angle") == 2);
    if (!strncmp(f->name, "pages_", 6)) fenable("range_text", fchecked("pages_range"));
    if (!strcmp(f->name, "remove_all") && code == BN_CLICKED) { act_remove(1); return; }
    if (!strcmp(f->name, "list") && code == LBN_SELCHANGE && dg.ok) EnableWindow(dg.ok, fsel("list") >= 0 && !dg.busy);
    if (!strcmp(f->name, "preset") && (code == CBN_SELCHANGE || code == 0x7FFF)) { compress_trial(); return; }
    if (is_stamp_kind() && (code == EN_CHANGE || code == CBN_SELCHANGE || code == CBN_EDITCHANGE || code == BN_CLICKED || code == 0x7FFF)) pv_schedule();
}

static void on_cancel(void)
{
    int pw = dg.kind == DK_OPENPW;
    dlg_close();
    if (pw) err_show("PASSWORD_REQUIRED", "", NULL, ERR_SCREEN);                                      /* the file stays shut: the screen says why, once */
}

static LRESULT CALLBACK dlg_proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_COMMAND: {
        int id = LOWORD(wp), code = HIWORD(wp);
        if (id == IDOK && code == BN_CLICKED) act_apply();
        else if (id == IDCANCEL && code == BN_CLICKED) on_cancel();
        else if (id == ID_PICK && code == BN_CLICKED) pick_colour();
        else if (id >= ID_FIELD0 && id < ID_FIELD0 + dg.nf) field_changed(&dg.f[id - ID_FIELD0], code);
        return 0;
    }
    case WM_HSCROLL: pv_schedule(); return 0;
    case WM_NOTIFY: if (((NMHDR *)lp)->code == TCN_SELCHANGE && ((NMHDR *)lp)->hwndFrom == dg.tabs) tab_show(); return 0;
    case WM_TIMER: if (wp == T_PV) { KillTimer(h, T_PV); pv_request(); } return 0;
    case WM_CLOSE: on_cancel(); return 0;
    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)wp;
        SetTextColor(dc, (HWND)lp == dg.msg && dg.msg_err ? th(TC_ERR) : th(TC_TEXT));
        SetBkMode(dc, TRANSPARENT);
        return (LRESULT)th_brush(TC_BG);
    }
    case WM_CTLCOLOREDIT: case WM_CTLCOLORLISTBOX: return th_ctlcolor((HDC)wp, 1);                       /* WP-2.7: the palette */
    case WM_CTLCOLORBTN: return th_ctlcolor((HDC)wp, 0);
    case WM_DRAWITEM: {                                                                                  /* the dark tabs of the settings dialog */
        const DRAWITEMSTRUCT *di = (const DRAWITEMSTRUCT *)lp;
        if (di && di->hwndItem == dg.tabs && dg.tabs) {
            wchar_t t[40] = L"";
            TCITEMW it;
            RECT r = di->rcItem;
            memset(&it, 0, sizeof it);
            it.mask = TCIF_TEXT; it.pszText = t; it.cchTextMax = 40;
            SendMessageW(dg.tabs, TCM_GETITEMW, (WPARAM)di->itemID, (LPARAM)&it);
            FillRect(di->hDC, &r, th_brush((di->itemState & ODS_SELECTED) ? TC_SEL : TC_BG));
            SetBkMode(di->hDC, TRANSPARENT);
            SetTextColor(di->hDC, th(TC_TEXT));
            SelectObject(di->hDC, frame_font());
            DrawTextW(di->hDC, t, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            if (di->itemState & ODS_SELECTED) { RECT u = {r.left, r.bottom - S(2), r.right, r.bottom}; FillRect(di->hDC, &u, th_brush(TC_ACCENT)); }
            return TRUE;
        }
        break;
    }
    case WM_ERASEBKGND: { RECT rc; GetClientRect(h, &rc); FillRect((HDC)wp, &rc, th_brush(TC_BG)); return 1; }
    default: break;
    }
    return DefWindowProcW(h, m, wp, lp);
}

/* WP-4.9 (R21): what the handlers of MEOK_DLGHOST cost on the UI thread (the answers of the doc thread and the steps of an opening), for the state file; never read by the program */
static struct { double worst_ms, result_ms, step_ms; UINT worst_msg; int n; } hh;

static LRESULT CALLBACK host_proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    double t0 = app_ms(), ms;
    LRESULT r = 0;
    if (m == WM_MK_DLG) dlg_on_result((void *)lp);
    else if (m == WM_MK_DLG_SIZES) sizes_done((SizesMsg *)lp);                                          /* WP-4.9 (R21) */
    else if (m == WM_MK_DLG_STEP) dlg_step((int)wp);                                                    /* WP-3.3: the next queued controls of a dialog being opened */
    else return DefWindowProcW(h, m, wp, lp);
    ms = app_ms() - t0;
    hh.n++;
    if (ms > hh.worst_ms) { hh.worst_ms = ms; hh.worst_msg = m; }
    if (m == WM_MK_DLG && ms > hh.result_ms) hh.result_ms = ms;
    if (m == WM_MK_DLG_STEP && ms > hh.step_ms) hh.step_ms = ms;
    return r;
}

void dlg_close(void)
{
    if (!dg.win) return;
    if (dg.kind == DK_OWNERPW) perm_drop();                                                             /* WP-2.9: Cancel, Esc, anything that closes the box: the document and what asked are left as they were */
    if (dg.kind == DK_RECOVER && !g_rec_answered) { g_rec_answered = 1; rec_answer(REC_LATER); }          /* Esc, the close box, another dialog: the copy is kept and asked about again */
    if (dg.kind == DK_COMPRESS && dg.trial_path[0]) { DJob *j = new_job(DJ_DISCARD); if (j) { snprintf(j->trial, sizeof j->trial, "%s", dg.trial_path); dt_job(djob_run, j); } }
    if (dg.kind == DK_OPENPW || dg.kind == DK_PASSWORD || dg.kind == DK_OWNERPW) { Field *f; int i; for (i = 0; i < dg.nf; i++) { f = &dg.f[i]; if (strstr(f->name, "pw") || !strcmp(f->name, "password")) SetWindowTextW(f->h, L""); } }
    if (dg.kind >= DK_WATERMARK && dg.kind <= DK_BATES) { DJob *pj = new_job(DJ_PVCLOSE); pv_drop(); if (pj) dt_job(djob_run, pj); }      /* the preview's second session goes with the dialog */
    if (dg.kind == DK_SETTINGS) { settings_flush(); bridge_sumatra_reset(); }                           /* a text still being typed counts; SumatraPath may have changed (WP-4.1) */
    KillTimer(dg.win, T_PV);
    if (!st_active() && dg.frame) EnableWindow(dg.frame, TRUE);
    DestroyWindow(dg.win);
    pend_free();
    pv_free();
    {
        HWND fr = dg.frame;
        int serial = dg.serial + 1;
        memset(&dg, 0, sizeof dg);
        dg.frame = fr; dg.serial = serial;
    }
    if (!st_active()) app_set_focus(canvas_hwnd());
}

static void open_post_step(void) { if (g_host) PostMessageW(g_host, WM_MK_DLG_STEP, (WPARAM)dg.serial, 0); }

void dlg_sheet(const wchar_t *title, const wchar_t *text)
{
    _snwprintf(g_sheet_title, 80, L"%ls", title);
    _snwprintf(g_sheet_text, 6000, L"%ls", text);
    if (dg.win) { g_sheet_pending = 1; if (g_host) PostMessageW(g_host, WM_MK_DLG_STEP, (WPARAM)(INT_PTR)-1, 0); return; }      /* asked from inside a dialog's own handler (the settings button): opened in the next turn, not under it */
    open_kind(DK_ABOUT, 0);
}

static void pend_run_one(void)
{
    PendUnit *u = &dg.pend[dg.ipend++];
    int k;
    if (u->kind == PU_TAB) { settings_tab(u->tabno); return; }
    if (u->slot >= 0 && u->slot < dg.nf) {
        HWND h = combo_make(u);
        Field *f = &dg.f[u->slot];
        f->h = h;
        if (h) {
            SetWindowLongPtrW(h, GWLP_ID, ID_FIELD0 + u->slot);
            if (f->tab >= 0 && dg.tabs && g_tab_show != f->tab) ShowWindow(h, SW_HIDE);                    /* on a tab that is not the one shown */
        }
    }
    for (k = 0; u->items && k < u->n; k++) free(u->items[k]);
    free(u->items);
    u->items = NULL;
}

/* The rest of an opening, once every control exists: the tail of the settings dialog, the look of the standard controls, the size, the place, the window shown, the keyboard, and the
 * first request the dialog makes of the doc thread. This is where a dialog becomes visible and the frame is disabled behind it. */
static void place_window(void)                                       /* as large as its controls need, over the frame */
{
    RECT rc, fr;
    int x = -32000, y = -32000;
    rc.left = rc.top = 0; rc.right = dg.w; rc.bottom = dg.y;
    AdjustWindowRectEx(&rc, dg.style, FALSE, dg.ex);
    if (!st_active() && GetWindowRect(dg.frame, &fr)) { x = fr.left + ((fr.right - fr.left) - (rc.right - rc.left)) / 2; y = fr.top + ((fr.bottom - fr.top) - (rc.bottom - rc.top)) / 3; }
    SetWindowPos(dg.win, NULL, x, y, rc.right - rc.left, rc.bottom - rc.top, SWP_NOZORDER | SWP_NOACTIVATE);
}

static void open_complete(void)
{
    int kind = dg.kind;
    double t_ph = app_ms(), t_now;
    if (kind == DK_SETTINGS) settings_tail();
    dg.building = 0;
    dg.defer = 0;
    th_controls(dg.win);                                                                               /* WP-2.7: standard controls draw dark where Windows can */
    t_now = app_ms(); g_lg->phase[OP_THEME] = t_now - t_ph; t_ph = t_now;
    place_window();
    t_now = app_ms(); g_lg->phase[OP_POS] = t_now - t_ph; t_ph = t_now;
    ShowWindow(dg.win, st_active() ? SW_SHOWNOACTIVATE : SW_SHOW);
    t_now = app_ms(); g_lg->phase[OP_SHOW] = t_now - t_ph; t_ph = t_now;
    if (!st_active()) { EnableWindow(dg.frame, FALSE); SetForegroundWindow(dg.win); app_set_focus(GetNextDlgTabItem(dg.win, NULL, FALSE)); }
    t_now = app_ms(); g_lg->phase[OP_FOCUS] = t_now - t_ph; t_ph = t_now;
    if (dg.wrong_pw) err_show("PASSWORD_WRONG", "", NULL, ERR_DIALOG);                                    /* (DK_OPENPW, DK_OWNERPW) */
    if (is_stamp_kind()) pv_request();
    else if (kind == DK_UNSTAMP) { DJob *j = new_job(DJ_LIST); if (j) submit(j); }
    else if (kind == DK_PROPS) { DJob *j = new_job(DJ_PGET); if (j) submit(j); }
    else if (kind == DK_COMPRESS) compress_trial();
    else if (kind == DK_FONTS) { DJob *j = new_job(DJ_FONTS); if (j) { dlg_message(DT(C_WORK), 0); submit(j); } }
    t_now = app_ms(); g_lg->phase[OP_REQUEST] = t_now - t_ph;
    g_lg->wall_ms = t_now - dg.t_open;
}

/* A turn of the message loop (WM_MK_DLG_STEP): the queued controls of the dialog being opened, as many as take about 6 ms (one at least: a combo box is 10 to 20); when none is left,
 * the window is shown in a turn of its own. */
void dlg_step(int serial)
{
    double t0 = app_ms(), ms;
    if (serial == -1) { if (g_sheet_pending) { g_sheet_pending = 0; open_kind(DK_ABOUT, 0); } return; }                  /* WP-4.1: the sheet that was asked for from inside a dialog */
    if (serial != dg.serial || !dg.win || !dg.building) return;                                         /* the dialog was closed or replaced since */
    if (dg.ipend < dg.npend) {
        do pend_run_one(); while (dg.ipend < dg.npend && app_ms() - t0 < 6.0);
        open_post_step();                                                                               /* the next turn: more controls, or the window */
    } else open_complete();
    ms = app_ms() - t0;
    g_lg->steps++;
    if (ms > g_lg->step_max_ms) g_lg->step_max_ms = ms;
}

/* The rest of the opening, now, in the caller's turn: for what needs the finished dialog (a script, a state file). */
static void dlg_complete(void)
{
    if (!dg.win || !dg.building) return;
    g_lg->by_script = 1;                                                                                 /* the state file says it: a test can tell a dialog that finished itself from one a script finished */
    while (dg.ipend < dg.npend) pend_run_one();
    open_complete();
}

static void open_kind(int kind, int wrong)
{
    static const int title[DK__COUNT] = {0, T_WATERMARK, T_HEADER, T_PAGENO, T_BATES, T_UNSTAMP, T_COMPRESS, T_PASSWORD, T_FLATTEN, T_PROPS, T_NOTICE, T_OPENPW, T_SETTINGS, T_RECOVER, T_FONTS, T_VERIFY, T_HELP, T_OWNERPW, T_HELP};
    DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN, ex = st_active() ? (WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW) : WS_EX_DLGMODALFRAME;
    int x = -32000, y = -32000;
    double t_open, t_ph, t_now;
    wchar_t path[1040] = L"";
    if (kind != DK_OPENPW && kind != DK_NOTICE && kind != DK_SETTINGS && kind != DK_HELP && kind != DK_ABOUT && canvas_state() != 2) return;
    if (kind == DK_OPENPW) _snwprintf(path, 1040, L"%ls", frame_path());
    dlg_close();
    dg.dpi = frame_dpi();
    dg.rh = S(28);
    dg.kind = kind;
    dg.cur_tab = -1;
    dg.style = style; dg.ex = ex; dg.wrong_pw = wrong;
    _snwprintf(dg.open_path, 1040, L"%ls", path);
    g_opens++;
    _snwprintf(dg.title, 80, L"%ls", kind == DK_ABOUT ? g_sheet_title : DT(title[kind]));
    g_lg = &g_olog[g_nolog % 24];
    g_nolog++;
    memset(g_lg, 0, sizeof *g_lg);
    g_lg->kind = kind;
    t_open = t_ph = app_ms();
    dg.t_open = t_open;
    settings_snapshot_begin();                                                                         /* WP-3.3: what the builders read from settings.ini comes from one read (a stamp dialog asked six times, the settings dialog about thirty) */
    dg.win = CreateWindowExW(ex, DLG_CLASS, dg.title, style, x, y, 100, 100, dg.frame, NULL, GetModuleHandleW(NULL), NULL);
    if (!dg.win) { dg.kind = 0; settings_snapshot_end(); return; }
    th_window(dg.win);                                                                                 /* WP-2.7: a dark title bar when the palette is dark */
    t_now = app_ms(); g_lg->phase[OP_CREATE] = t_now - t_ph; t_ph = t_now;
    dg.defer = 1;                                                                                      /* the combo boxes and the later tabs are queued (WP-3.3) */
    switch (kind) {
    case DK_WATERMARK: case DK_HEADER: case DK_PAGENO: case DK_BATES: build_stamp(kind); break;
    case DK_UNSTAMP: build_unstamp(); break;
    case DK_COMPRESS: build_compress(); break;
    case DK_PASSWORD: build_password(); break;
    case DK_FLATTEN: build_flatten(); break;
    case DK_PROPS: build_props(); break;
    case DK_NOTICE: build_notice(); break;
    case DK_RECOVER: build_recover(); break;
    case DK_SETTINGS: build_settings(); break;
    case DK_FONTS: build_fonts(); break;
    case DK_VERIFY: build_verify(); break;
    case DK_HELP: build_help(); break;
    case DK_ABOUT: build_sheet(); break;
    case DK_OWNERPW: build_ownerpw(wrong); break;
    default: build_openpw(wrong); break;
    }
    settings_snapshot_end();
    t_now = app_ms(); g_lg->phase[OP_BUILD] = t_now - t_ph;
    if (dg.ipend < dg.npend) {                                                                          /* the rest is made in turns of its own; the window is shown when it is done */
        dg.building = 1;
        g_lg->first_ms = t_now - t_open;
        open_post_step();
        return;
    }
    open_complete();
    g_lg->first_ms = app_ms() - t_open;
}

/* ------------------------------------------------------------------ keys: Tab, Enter, Esc */

static int key_down(unsigned vk)
{
    HWND f = GetFocus();
    int mods = app_mods();
    if (vk == VK_PROCESSKEY) return 0;                                                                /* the IME has it */
    if (vk == VK_TAB) { HWND n = GetNextDlgTabItem(dg.win, f, (mods & KM_SHIFT) != 0); if (n) app_set_focus(n); return 1; }
    if (vk == VK_RETURN || vk == VK_ESCAPE) {
        HWND p = f ? GetParent(f) : NULL;
        if (dg.composing || (vk == VK_RETURN && dg.ime_end > 0 && app_ms() - dg.ime_end < 60.0)) return 1;      /* the key that completes a syllable: neither applies nor closes */
        if (vk == VK_ESCAPE && p && SendMessageW(p, CB_GETDROPPEDSTATE, 0, 0)) return 0;              /* closes the drop-down list first */
        if (vk == VK_RETURN && f) {
            wchar_t cls[16] = L"";
            GetClassNameW(f, cls, 16);
            if (!_wcsicmp(cls, L"Button") && (GetWindowLongPtrW(f, GWL_STYLE) & 0xF) == BS_PUSHBUTTON) { SendMessageW(f, BM_CLICK, 0, 0); return 1; }
        }
        if (vk == VK_RETURN) { if (dg.ok && IsWindowEnabled(dg.ok)) act_apply(); }
        else SendMessageW(dg.win, WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED), (LPARAM)dg.cancel);
        return 1;
    }
    return 0;
}

int dlg_msg(MSG *m)
{
    if (!dg.win || !m->hwnd || !(m->hwnd == dg.win || IsChild(dg.win, m->hwnd))) return 0;
    return m->message == WM_KEYDOWN ? key_down((unsigned)m->wParam) : 0;
}

/* ------------------------------------------------------------------ commands, Save As, the first-use notice, the password prompt */

/* WP-2.9 (D4): the commands that change the document, or start a job that does, and the permission each needs (MK_PERM_*; several: any of them missing asks). The core refuses each of
 * them on a restricted file anyway (mk_perm.c); this asks for the owner password first, and only when the file lacks what the command needs (a file that forbids page operations
 * does not ask for a watermark). 0: the command changes nothing. Annotation edits made by the panels and the properties dialog do not come through here: dlg_perm_hold. */
static int perm_need(int cmd)
{
    switch (cmd) {
    case CMD_HIGHLIGHT: case CMD_UNDERLINE: case CMD_STRIKE: case CMD_TEXTBOX: case CMD_NOTE: case CMD_RECT: case CMD_IMAGE_STAMP:
        return MK_PERM_ANNOTATE;
    case CMD_EDIT_TEXT: case CMD_REDACT_APPLY: case CMD_SANITIZE: case CMD_WATERMARK: case CMD_HEADER_FOOTER: case CMD_PAGE_NUMBERS: case CMD_BATES: case CMD_UNSTAMP:
    case CMD_COMPRESS: case CMD_FLATTEN:
        return MK_PERM_MODIFY;
    case CMD_ORGANISER: case CMD_PAGE_DELETE: case CMD_PAGE_ROTATE: case CMD_PAGE_BLANK: case CMD_PAGE_INSERT: case CMD_PAGE_EXTRACT: case CMD_PAGE_MERGE:
    case CMD_THUMB_ROTATE_L: case CMD_THUMB_ROTATE_R: case CMD_THUMB_SAVE_ONE:
        return MK_PERM_ASSEMBLE;
    case CMD_PASSWORD:                                                                                 /* only the owner changes the protection itself (mk_save): any restriction asks */
        return MK_PERM_MODIFY | MK_PERM_ANNOTATE | MK_PERM_ASSEMBLE;
    default: return 0;
    }
}

static void resume_cmd(void *p) { cmd_run((int)(INT_PTR)p); }

/* 1 when what asked must wait: the file lacks a permission in `need`, the owner password was not given, and the setting honours that, so the prompt is open and `resume(arg)` runs when it
 * is accepted (`drop(arg)`, if any, when the box is cancelled). 0: go on. With the setting "Honour editing restrictions" off the action goes on and the status bar says once per document that
 * the restriction was ignored (the saved file keeps it). One prompt at a time: a second request while it is open is dropped. */
int dlg_perm_hold(int need, void (*resume)(void *), void (*drop)(void *), void *arg)
{
    if (canvas_state() != 2 || !frame_perm_lacks(need)) return 0;
    if (!settings_num("HonorPermissions")) {
        if (g_perm_told != frame_doc()) { g_perm_told = frame_doc(); frame_notice(ui_w(US_PERM_IGNORED)); }
        return 0;
    }
    if (g_perm.resume) { if (drop) drop(arg); return 1; }                                               /* the box is already asking for something else */
    g_perm.resume = resume; g_perm.drop = drop; g_perm.arg = arg;
    open_kind(DK_OWNERPW, 0);
    if (dg.kind != DK_OWNERPW) { perm_drop(); return 1; }                                               /* the box could not open: nothing is done, and nothing leaks */
    return 1;
}

/* The command dispatcher's side (commands.c): 1 when the command was held back. */
int dlg_perm_gate(int cmd)
{
    int need = perm_need(cmd);
    return need && dlg_perm_hold(need, resume_cmd, NULL, (void *)(INT_PTR)cmd);
}

int dlg_en_extra(void) { return canvas_state() == 2; }
int dlg_en_save_as(void) { return canvas_state() == 2; }

static int unsaved(void) { return annot_dirty() || annot_unfinished() || org_dirty(); }

int dlg_cmd(int cmd)
{
    int k = cmd == CMD_WATERMARK ? DK_WATERMARK : cmd == CMD_HEADER_FOOTER ? DK_HEADER : cmd == CMD_PAGE_NUMBERS ? DK_PAGENO : cmd == CMD_BATES ? DK_BATES :
            cmd == CMD_UNSTAMP ? DK_UNSTAMP : cmd == CMD_COMPRESS ? DK_COMPRESS : cmd == CMD_PASSWORD ? DK_PASSWORD : cmd == CMD_FLATTEN ? DK_FLATTEN :
            cmd == CMD_DOC_INFO ? DK_PROPS : cmd == CMD_FONT_REPORT ? DK_FONTS : cmd == CMD_VERIFY ? DK_VERIFY : cmd == CMD_HELP_KEYS ? DK_HELP : 0;
    g_cmds++;
    if (cmd == CMD_SETTINGS) { open_kind(DK_SETTINGS, 0); return 1; }
    if ((k == DK_VERIFY || k == DK_COMPRESS || k == DK_PASSWORD) && frame_edits_first(GO_CMD, NULL, cmd, 0)) return 1;      /* 1.1: a text that is still open is not in the file either */
    if (k == DK_VERIFY && unsaved()) { err_show("UNSAVED", "", NULL, ERR_STATUS); return 1; }       /* the check reads the file on disk */
    if (!k) return 0;
    if ((k == DK_COMPRESS || k == DK_PASSWORD) && unsaved()) { err_show("UNSAVED", "", NULL, ERR_STATUS); return 1; }      /* these write a new file from the file on disk */
    open_kind(k, 0);
    return 1;
}

static int backup_wanted(void) { return hist_profile()[0] && settings_num("BackupDays") != 0 && !frame_is_private(); }      /* 1.0.3: a file that was opened without history is not copied either */

/* Design 4.6 step 5 (C48): the save was refused because another program holds the file. The error sentence is in the status bar; Save As is offered at once, with the same document
 * and a name of its own ("<name>_복사"), so the changes are one click from being safe. A person gets the Save As window; a script only has it counted (it never opens a file dialog). */
void dlg_offer_save_as(void)
{
    g_offers++;
    if (st_active() || canvas_state() != 2) return;
    dlg_save_as_ex(NULL, 1);
}

void dlg_save_as_ex(const wchar_t *given, int copy)
{
    g_offer_suffix = copy;
    dlg_save_as(given);
    g_offer_suffix = 0;
}

void dlg_save_as(const wchar_t *given)
{
    wchar_t target[1040];
    int same, script = given && given[0], red = red_redacted_unsaved(), allow;       /* WP-4.8 (C152): a redaction that is waiting is saved under a new name by default, whatever the route */
    if (canvas_state() != 2) return;
    if (frame_edits_first(GO_SAVE_AS, given, g_offer_suffix, 0)) return;                                /* 1.1: what is being typed belongs in the file */
    g_save_as_n++;
    if (script) _snwprintf(target, 1040, L"%ls", given);
    else if (st_active()) return;                                                                      /* a person chooses the name: a script gives it */
    else {
        OPENFILENAMEW ofn;
        wchar_t file[1040], dir[1040], filter[160], *dot, *sl;
        int k;
        _snwprintf(dir, 1040, L"%ls", frame_path());
        sl = wcsrchr(dir, L'\\');
        _snwprintf(file, 1040, L"%ls", sl ? sl + 1 : dir);
        if (sl) *sl = 0;
        if (red || frame_is_repaired() || g_offer_suffix) {
            dot = wcsrchr(file, L'.'); if (dot) *dot = 0;
            wcscat(file, red ? rs(R_SFX_REDACTED) : frame_is_repaired() ? DT(S_AS_SUFFIX) : DT(S_AS_COPY));
            wcscat(file, L".pdf");
        }
        k = _snwprintf(filter, 160, L"%ls (*.pdf)", ui_w(US_PDF_FILES)); filter[k++] = 0;
        k += _snwprintf(filter + k, 160 - (size_t)k, L"*.pdf"); filter[k++] = 0; filter[k] = 0;
        memset(&ofn, 0, sizeof ofn);
        ofn.lStructSize = sizeof ofn; ofn.hwndOwner = frame_hwnd(); ofn.lpstrFilter = filter; ofn.lpstrFile = file; ofn.nMaxFile = 1040; ofn.lpstrInitialDir = dir;
        ofn.lpstrDefExt = L"pdf"; ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_EXPLORER | OFN_NOCHANGEDIR | frame_dialog_flags();
        if (!GetSaveFileNameW(&ofn)) return;
        _snwprintf(target, 1040, L"%ls", file);
    }
    same = red ? red_same_file(target, frame_path()) : !_wcsicmp(target, frame_path());
    if (red && same) { if (!red_confirm_overwrite(frame_hwnd())) return; allow = 1; }                  /* WP-4.8 (C152 / R16): the same question as the redaction's own confirmation, before the unredacted original goes */
    else allow = same || !script;                                                                      /* the dialog asked before replacing; a script's name must be free */
    annot_save_to(target, allow, backup_wanted() && !red);                                              /* a redaction keeps no backup of the original (design 4.6); the save job also attaches the verifier */
}

void dlg_save_cmd(void)                                                                                 /* Ctrl+S (design 4.6, 6.5) */
{
    if (frame_edits_first(GO_SAVE, NULL, 0, 0)) return;                                                /* 1.1: it comes back here when the text that is open is in the document */
    if (!annot_en_save()) return;
    if (red_redacted_unsaved()) { red_save_new_name(); return; }                                       /* WP-1.16: a redaction is never saved over its original by Ctrl+S (design 4.6) */
    if (frame_is_repaired()) { dlg_save_as(NULL); return; }                                             /* never over a file that needed repair */
    if (hist_profile()[0] && !settings_num("SaveNoticeShown")) { g_notice_shown++; open_kind(DK_NOTICE, 0); return; }
    if (settings_num("SaveAsByDefault")) { dlg_save_as(NULL); return; }
    annot_save_to(frame_path(), 1, backup_wanted());
}

void dlg_password_prompt(const wchar_t *path, int wrong)
{
    (void)path;
    open_kind(DK_OPENPW, wrong);
}

static BOOL CALLBACK scale_child(HWND c, LPARAM lp)
{
    int *a = (int *)lp;                                              /* a[0]: from this dpi, a[1]: to this one */
    RECT r;
    wchar_t cls[24] = L"", *typed = NULL;
    DWORD sel = 0;
    if (GetParent(c) != dg.win) return TRUE;                         /* the box inside a combo box goes with it */
    GetWindowRect(c, &r);
    MapWindowPoints(NULL, dg.win, (POINT *)&r, 2);
    r.left = MulDiv(r.left, a[1], a[0]); r.top = MulDiv(r.top, a[1], a[0]); r.right = MulDiv(r.right, a[1], a[0]); r.bottom = MulDiv(r.bottom, a[1], a[0]);
    GetClassNameW(c, cls, 24);
    if (!_wcsicmp(cls, L"ComboBox")) {
        r.bottom = r.top + S(220);                                   /* the height of a combo box is that of its list */
        if ((GetWindowLongPtrW(c, GWL_STYLE) & 3) == CBS_DROPDOWN) {  /* Windows puts a similar entry of the list in the place of what was typed when the box changes its size: "Draft" became "DRAFT" */
            int n = GetWindowTextLengthW(c);
            if ((typed = (wchar_t *)calloc((size_t)n + 1, sizeof *typed)) != NULL) { GetWindowTextW(c, typed, n + 1); sel = (DWORD)SendMessageW(c, CB_GETEDITSEL, 0, 0); }
        }
    }
    SendMessageW(c, WM_SETFONT, (WPARAM)frame_font(), FALSE);
    if (!_wcsicmp(cls, L"Edit") && (GetWindowLongPtrW(c, GWL_STYLE) & ES_MULTILINE)) SendMessageW(c, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELONG(S(6), S(6)));
    SetWindowPos(c, NULL, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
    if (typed) { SetWindowTextW(c, typed); SendMessageW(c, CB_SETEDITSEL, 0, (LPARAM)sel); free(typed); }
    return TRUE;
}

/* The scaling of the screen changed (another monitor, a docking station). 1.1: the controls of an open dialog take their new size and place, and what was typed and chosen stays; the dialog
 * used to close, and with it went the text, the passwords and the question that it asked. */
void dlg_set_dpi(int dpi)
{
    int a[2], i;
    int *const v[] = {&dg.w, &dg.y, &dg.lx, &dg.cx, &dg.cw, &dg.stop, &dg.scx, &dg.sbottom};
    wchar_t m[480];
    if (!dg.win || dpi <= 0) return;
    if (dg.building) { while (dg.ipend < dg.npend) pend_run_one(); open_complete(); }                    /* still being made (dlg_step): the rest now */
    if (dpi == dg.dpi) return;
    a[0] = dg.dpi; a[1] = dg.dpi = dpi;
    for (i = 0; i < (int)(sizeof v / sizeof v[0]); i++) *v[i] = MulDiv(*v[i], a[1], a[0]);
    dg.rh = S(28);
    EnumChildWindows(dg.win, scale_child, (LPARAM)a);
    place_window();
    for (i = 0; i < dg.npara; i++) {                                                                       /* the lines of a paragraph are not quite as long as before */
        RECT r;
        wchar_t *wr;
        GetWindowRect(dg.para_h[i], &r);
        if ((wr = wrapped(dg.para_raw[i], r.right - r.left - S(2))) == NULL) continue;
        grow_ctl(dg.para_h[i], r.right - r.left, S(18) * ui_text_lines(wr));
        SetWindowTextW(dg.para_h[i], wr);
        _snwprintf(dg.para_wr[i], 700, L"%ls", wr);
        free(wr);
    }
    _snwprintf(m, 480, L"%ls", dg.msg_text);
    dlg_message(m, dg.msg_err);
    if (is_stamp_kind()) pv_request();
    else if (dg.kind == DK_FONTS) { DJob *j = new_job(DJ_FONTS); if (j) submit(j); }                      /* the lines of the report are broken for the width of its box */
    InvalidateRect(dg.win, NULL, TRUE);
}

/* ------------------------------------------------------------------ set-up */

void dlg_init(HWND frame)
{
    WNDCLASSEXW wc;
    INITCOMMONCONTROLSEX ic;
    HINSTANCE hi = GetModuleHandleW(NULL);
    ic.dwSize = sizeof ic; ic.dwICC = ICC_BAR_CLASSES | ICC_TAB_CLASSES;
    InitCommonControlsEx(&ic);
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc; wc.hInstance = hi; wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpfnWndProc = dlg_proc; wc.lpszClassName = DLG_CLASS; wc.hbrBackground = (HBRUSH)(INT_PTR)(COLOR_3DFACE + 1);
    RegisterClassExW(&wc);
    wc.lpfnWndProc = pv_proc; wc.lpszClassName = PV_CLASS; wc.hbrBackground = NULL;
    RegisterClassExW(&wc);
    wc.lpfnWndProc = host_proc; wc.lpszClassName = HOST_CLASS;
    RegisterClassExW(&wc);
    dg.frame = frame;
    g_host = CreateWindowExW(0, HOST_CLASS, L"", WS_CHILD, 0, 0, 0, 0, frame, NULL, hi, NULL);
}

/* ------------------------------------------------------------------ the self-test interface (design 8.5): a script drives the dialogs as a person would */

static HANDLE g_locked = INVALID_HANDLE_VALUE;                                   /* `lock-file`: a file held open with no sharing, for FILE_LOCKED and TARGET_LOCKED */

static int has_text(const wchar_t *hay, const char *needle_utf8)
{
    wchar_t *w = app_utf8_to_w(needle_utf8);
    int r = w && wcsstr(hay, w) != NULL;
    free(w);
    return r;
}

static Field *need(const char *name, char *err, size_t cap)
{
    Field *f = fld(name);
    if (!dg.win) snprintf(err, cap, "no dialog is open");
    else if (!f) snprintf(err, cap, "the %s dialog has no field %s", k_kind[dg.kind], name);
    return f;
}

static int send_chars(Field *f, const wchar_t *w)                                 /* a key press for each character, to the edit as a person typing */
{
    HWND e = f->type == FT_COMBO ? GetWindow(f->h, GW_CHILD) : f->h;
    if (!e) return 0;
    for (; *w; w++) st_send(e, WM_CHAR, (WPARAM)*w, 1);
    return 1;
}

int dlg_selftest(char **t, int n, char *err, size_t cap)
{
    const char *c = t[0];
    Field *f;
    wchar_t *w;
    if (strncmp(c, "dlg-", 4) && strncmp(c, "assert-dlg", 10) && strcmp(c, "assert-error") && strcmp(c, "assert-errors") && strcmp(c, "save-as") && strcmp(c, "settings-selftest") &&
        strcmp(c, "purge-backups") && strcmp(c, "lock-file") && strcmp(c, "unlock-file") && strcmp(c, "assert-settings") && strcmp(c, "assert-backups") && strcmp(c, "assert-preview"))
        return 0;
    dlg_complete();                                                           /* WP-3.3: a dialog still being made (its combo boxes, its later tabs) is finished first: a script sees the dialog a person sees */
    if (!strcmp(c, "dlg-sizes-delay") && n >= 2) { g_sizes_delay = atoi(t[1]); return 1; }              /* WP-4.9 (R21): the worker that counts the two folders waits this long before it starts */
    if (!strcmp(c, "dlg-set") && n >= 3) {
        if (!strcmp(t[1], "pages") && dg.win) {                                   /* the radio group by value */
            static const char *const nm[4] = {"pages_all", "pages_range", "pages_odd", "pages_even"}, *const val[4] = {"all", "range", "odd", "even"};
            int i;
            for (i = 0; i < 4; i++) fset(nm[i], !strcmp(t[2], val[i]) ? L"1" : L"0");
            field_changed(fld("pages_all"), BN_CLICKED);
            return 1;
        }
        if (!(f = need(t[1], err, cap))) return -1;
        if (dg.kind == DK_SETTINGS && f->type == FT_DROP) {                       /* a script names the value of appendix E (back7, dark); the list shows words (C36) */
            const SKey *d = settings_def(t[1]);
            char o[40];
            int i;
            for (i = 0; d && opt_at(d, i, o, sizeof o); i++) if (!strcmp(o, t[2])) { char num[8]; snprintf(num, sizeof num, "%d", i); w = app_utf8_to_w(num); fset(t[1], w ? w : L""); free(w); field_changed(f, CBN_SELCHANGE); return 1; }
        }
        w = app_utf8_to_w(t[2]);
        fset(t[1], w ? w : L"");
        free(w);
        if (dg.kind == DK_SETTINGS) field_changed(f, f->type == FT_DROP ? CBN_SELCHANGE : f->type == FT_CHECK ? BN_CLICKED : EN_KILLFOCUS);
        else if (f->type != FT_EDIT && f->type != FT_COMBO) field_changed(f, f->type == FT_DROP ? CBN_SELCHANGE : f->type == FT_LIST ? LBN_SELCHANGE : BN_CLICKED);
        return 1;
    }
    if (!strcmp(c, "dlg-type") && n >= 3) {
        if (!(f = need(t[1], err, cap))) return -1;
        w = app_utf8_to_w(t[2]);
        if (!w || !send_chars(f, w)) { snprintf(err, cap, "cannot type into %s", t[1]); free(w); return -1; }
        free(w);
        return 1;
    }
    if (!strcmp(c, "dlg-ime") && n >= 3) {                                        /* the text is in the box and its last syllable is still composing */
        if (!(f = need(t[1], err, cap))) return -1;
        w = app_utf8_to_w(t[2]);
        fset(t[1], w ? w : L"");
        free(w);
        dg.composing = 1;
        return 1;
    }
    if (!strcmp(c, "dlg-ime-end")) { dg.composing = 0; dg.ime_end = app_ms(); return 1; }
    if (!strcmp(c, "dlg-click") && n >= 2) {
        if (!dg.win) { snprintf(err, cap, "no dialog is open"); return -1; }
        if (!strcmp(t[1], "ok")) SendMessageW(dg.win, WM_COMMAND, MAKEWPARAM(IDOK, BN_CLICKED), (LPARAM)dg.ok);
        else if (!strcmp(t[1], "cancel")) SendMessageW(dg.win, WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED), (LPARAM)dg.cancel);
        else if (!(f = need(t[1], err, cap))) return -1;
        else SendMessageW(dg.win, WM_COMMAND, MAKEWPARAM(ID_FIELD0 + (int)(f - dg.f), BN_CLICKED), (LPARAM)f->h);
        return 1;
    }
    if (!strcmp(c, "dlg-key") && n >= 2) {
        if (!dg.win) { snprintf(err, cap, "no dialog is open"); return -1; }
        key_down(!strcmp(t[1], "ENTER") ? VK_RETURN : !strcmp(t[1], "ESC") ? VK_ESCAPE : VK_TAB);
        return 1;
    }
    if (!strcmp(c, "dlg-tab") && n >= 2) { if (!dg.tabs) { snprintf(err, cap, "this dialog has no tabs"); return -1; } SendMessageW(dg.tabs, TCM_SETCURSEL, (WPARAM)atoi(t[1]), 0); tab_show(); return 1; }
    if (!strcmp(c, "dlg-preview")) { if (!dg.win) { snprintf(err, cap, "no dialog is open"); return -1; } pv_request(); return 1; }
    if (!strcmp(c, "dlg-list-select") && n >= 2) {
        if (!(f = need("list", err, cap))) return -1;
        SendMessageW(f->h, LB_SETCURSEL, (WPARAM)atoi(t[1]), 0);
        field_changed(f, LBN_SELCHANGE);
        return 1;
    }
    if (!strcmp(c, "dlg-shot") && n >= 2) { if (!dg.win) { snprintf(err, cap, "no dialog is open"); return -1; } st_shot(dg.win, t[1]); return 1; }
    if (!strcmp(c, "assert-dlg") && n >= 2) {
        int want = !strcmp(t[1], "open");
        if ((dg.win != NULL) != want) { snprintf(err, cap, "a dialog is %s, want it %s", dg.win ? k_kind[dg.kind] : "closed", t[1]); return -1; }
        if (want && n >= 3 && strcmp(k_kind[dg.kind], t[2])) { snprintf(err, cap, "the dialog is %s, want %s", k_kind[dg.kind], t[2]); return -1; }
        return 1;
    }
    if (!strcmp(c, "assert-dlg-field") && n >= 3) {
        char v[1100];
        if (!(f = need(t[1], err, cap))) return -1;
        if (f->type == FT_CHECK || f->type == FT_RADIO) snprintf(v, sizeof v, "%d", SendMessageW(f->h, BM_GETCHECK, 0, 0) == BST_CHECKED);
        else if (f->type == FT_TRACK) snprintf(v, sizeof v, "%d", (int)SendMessageW(f->h, TBM_GETPOS, 0, 0));
        else if (f->type == FT_DROP) snprintf(v, sizeof v, "%d", (int)SendMessageW(f->h, CB_GETCURSEL, 0, 0));
        else futf8(t[1], v, sizeof v);
        if (strcmp(v, t[2])) { snprintf(err, cap, "field %s is \"%s\", want \"%s\"", t[1], v, t[2]); return -1; }
        return 1;
    }
    if (!strcmp(c, "assert-dlg-sheet") && n >= 2) {                                                  /* WP-4.1: the About box or the manual steps hold this text */
        if (!dg.win || dg.kind != DK_ABOUT) { snprintf(err, cap, "no sheet is open"); return -1; }
        if (!has_text(g_sheet_text, t[1])) { snprintf(err, cap, "the sheet does not contain \"%s\"", t[1]); return -1; }
        return 1;
    }
    if (!strcmp(c, "assert-dlg-message") && n >= 2) {
        if (!has_text(dg.msg_text, t[1])) { char *u = app_w_to_utf8(dg.msg_text); snprintf(err, cap, "the dialog's line is \"%s\", want it to contain \"%s\"", u ? u : "", t[1]); free(u); return -1; }
        return 1;
    }
    if (!strcmp(c, "assert-dlg-enabled") && n >= 3) {
        int on;
        if (!strcmp(t[1], "ok")) on = dg.ok && IsWindowEnabled(dg.ok);
        else { if (!(f = need(t[1], err, cap))) return -1; on = IsWindowEnabled(f->h); }
        if ((on != 0) != atoi(t[2])) { snprintf(err, cap, "%s is %s, want %s", t[1], on ? "enabled" : "disabled", atoi(t[2]) ? "enabled" : "disabled"); return -1; }
        return 1;
    }
    if (!strcmp(c, "assert-preview") && n >= 2) {
        int want = !strcmp(t[1], "ready");
        if ((dg.pv_state == 2) != want) { snprintf(err, cap, "the preview is in state %d (2 = ready), want %s", dg.pv_state, t[1]); return -1; }
        return 1;
    }
    if (!strcmp(c, "save-as") && n >= 2) { wchar_t p[1040]; st_resolve(t[1], p, 1040); dlg_save_as(p); return 1; }
    if (!strcmp(c, "assert-errors") && n >= 2) { if (err_count() != atoi(t[1])) { snprintf(err, cap, "%d errors were shown, want %s", err_count(), t[1]); return -1; } return 1; }
    if (!strcmp(c, "assert-error") && n >= 3) {                                    /* the sentence is in exactly ONE place: the canvas, the status bar or the dialog's line */
        wchar_t left[512], right[512];
        int places = 0;
        frame_status_texts(left, right, 512);
        if (has_text(left, t[2])) places++;
        if (has_text(canvas_message(), t[2])) places++;
        if (dg.win && dg.msg_err && has_text(dg.msg_text, t[2])) places++;
        if (places != 1) { snprintf(err, cap, "the sentence \"%s\" is shown in %d places (status bar, canvas, dialog), want exactly 1", t[2], places); return -1; }
        return 1;
    }
    if (!strcmp(c, "settings-selftest")) { if (settings_selftest(err, cap)) return -1; return 1; }
    if (!strcmp(c, "purge-backups")) { PurgeStat s; settings_purge_backups(n >= 2 && !strcmp(t[1], "all"), &s); return 1; }
    if (!strcmp(c, "assert-settings") && n >= 3) {
        char v[1100];
        settings_value(t[1], v, sizeof v);
        if (strcmp(v, t[2])) { snprintf(err, cap, "setting %s is \"%s\", want \"%s\"", t[1], v, t[2]); return -1; }
        return 1;
    }
    if (!strcmp(c, "assert-backups") && n >= 2) {
        int files = 0;
        settings_backup_size(&files);
        if (files != atoi(t[1])) { snprintf(err, cap, "the backup folder holds %d files, want %s", files, t[1]); return -1; }
        return 1;
    }
    if (!strcmp(c, "lock-file") && n >= 2) {
        wchar_t p[1040];
        st_resolve(t[1], p, 1040);
        if (g_locked != INVALID_HANDLE_VALUE) CloseHandle(g_locked);
        g_locked = CreateFileW(p, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (g_locked == INVALID_HANDLE_VALUE) { snprintf(err, cap, "cannot lock the file (error %lu)", GetLastError()); return -1; }
        return 1;
    }
    if (!strcmp(c, "unlock-file")) { if (g_locked != INVALID_HANDLE_VALUE) CloseHandle(g_locked); g_locked = INVALID_HANDLE_VALUE; return 1; }
    snprintf(err, cap, "unknown command or missing argument");
    return -1;
}

void dlg_dump(mk_json_out *j)
{
    int i;
    char *u;
    dlg_complete();                                                            /* WP-3.3: the state of a finished dialog */
    mk_json_begin_object(j);
    mk_json_kbool(j, "open", dg.win != NULL);
    mk_json_kstr(j, "kind", k_kind[dg.kind]);
    mk_json_kint(j, "opened", g_opens);
    mk_json_kint(j, "commands", g_cmds);
    mk_json_kint(j, "save_as_calls", g_save_as_n);
    mk_json_kint(j, "save_as_offers", g_offers);
    mk_json_kint(j, "notices_shown", g_notice_shown);
    mk_json_kbool(j, "busy", dg.busy != 0);
    mk_json_key(j, "host_handlers");                                               /* WP-4.9 (R21): the cost of the host window's handlers (a doc-thread answer, a step of an opening) */
    mk_json_begin_object(j);
    mk_json_kint(j, "n", hh.n); mk_json_knum(j, "worst_ms", hh.worst_ms); mk_json_kint(j, "worst_msg", (long long)hh.worst_msg);
    mk_json_knum(j, "result_worst_ms", hh.result_ms); mk_json_knum(j, "step_worst_ms", hh.step_ms);
    mk_json_end_object(j);
    { RECT cr = {0, 0, 0, 0}, wr = {0, 0, 0, 0}; if (dg.win) { GetClientRect(dg.win, &cr); GetWindowRect(dg.win, &wr); }
      mk_json_kint(j, "client_w", cr.right); mk_json_kint(j, "client_h", cr.bottom); mk_json_kint(j, "window_x", wr.left); mk_json_kint(j, "window_y", wr.top); mk_json_kint(j, "layout_h", dg.y); }
    u = app_w_to_utf8(dg.msg_text); mk_json_kstr(j, "message", u ? u : ""); free(u);
    mk_json_kbool(j, "message_is_error", dg.msg_err != 0);
    u = app_w_to_utf8(dg.title); mk_json_kstr(j, "title", dg.win ? (u ? u : "") : ""); free(u);
    mk_json_kbool(j, "ok_enabled", dg.ok && IsWindowEnabled(dg.ok));
    mk_json_kbool(j, "composing", dg.composing != 0);
    mk_json_key(j, "open_log");                                                    /* WP-3.3: the UI-thread cost of each opening, by phase and by kind of control (the last 24) */
    mk_json_begin_array(j);
    for (i = g_nolog > 24 ? g_nolog - 24 : 0; i < g_nolog; i++) {
        static const char *const pn[OP__COUNT] = {"create_ms", "build_ms", "theme_ms", "position_ms", "show_ms", "focus_ms", "request_ms"};
        const OpenLog *o = &g_olog[i % 24];
        int k;
        mk_json_begin_object(j);
        mk_json_kstr(j, "kind", k_kind[o->kind]);
        mk_json_knum(j, "first_turn_ms", o->first_ms);                         /* the turn the key or the palette's Enter ran: the window and the plain controls */
        mk_json_kint(j, "steps", o->steps);                                    /* the later turns (WM_MK_DLG_STEP) that made the queued controls and showed the window */
        mk_json_kbool(j, "completed_by_script", o->by_script);                 /* true: a script command finished the opening before the loop did (not a real path) */
        mk_json_knum(j, "step_max_ms", o->step_max_ms);
        mk_json_knum(j, "wall_ms", o->wall_ms);                                /* from the key to the window shown */
        for (k = 0; k < OP__COUNT; k++) mk_json_knum(j, pn[k], o->phase[k]);
        mk_json_key(j, "controls");
        mk_json_begin_object(j);
        for (k = 0; k < CC__COUNT; k++) { mk_json_key(j, k_cc_name[k]); mk_json_begin_object(j); mk_json_kint(j, "n", o->cn[k]); mk_json_knum(j, "ms", o->cms[k]); mk_json_end_object(j); }
        mk_json_end_object(j);
        mk_json_end_object(j);
    }
    mk_json_end_array(j);
    mk_json_key(j, "fields");
    mk_json_begin_object(j);
    for (i = 0; dg.win && i < dg.nf; i++) {
        Field *f = &dg.f[i];
        char v[600];
        if (strstr(f->name, "pw") || !strcmp(f->name, "password")) { wchar_t t[40]; GetWindowTextW(f->h, t, 40); snprintf(v, sizeof v, "<%d characters>", (int)wcslen(t)); }   /* a password is never written out */
        else if (f->type == FT_CHECK || f->type == FT_RADIO) snprintf(v, sizeof v, "%d", SendMessageW(f->h, BM_GETCHECK, 0, 0) == BST_CHECKED);
        else if (f->type == FT_TRACK) snprintf(v, sizeof v, "%d", (int)SendMessageW(f->h, TBM_GETPOS, 0, 0));
        else if (f->type == FT_DROP) snprintf(v, sizeof v, "%d", (int)SendMessageW(f->h, CB_GETCURSEL, 0, 0));
        else if (f->type == FT_LIST || f->type == FT_BUTTON) snprintf(v, sizeof v, "%d", (int)SendMessageW(f->h, LB_GETCURSEL, 0, 0));
        else if (!strcmp(f->name, "sheet") || !strcmp(f->name, "report")) {                         /* the read-only texts of the shortcut sheet and the font report: all of them */
            int len = GetWindowTextLengthW(f->h);
            wchar_t *ww = (wchar_t *)calloc((size_t)len + 2, sizeof(wchar_t));
            char *uu;
            if (ww) GetWindowTextW(f->h, ww, len + 1);
            uu = app_w_to_utf8(ww ? ww : L"");
            mk_json_kstr(j, f->name, uu ? uu : "");
            { char k[40]; int logical = 1, visual = (int)SendMessageW(f->h, EM_GETLINECOUNT, 0, 0); const wchar_t *q;       /* WP-2.9c: a line that the edit control had to break again is a visual line more than the text has */
              for (q = ww; q && *q; q++) if (*q == L'\n') logical++;
              snprintf(k, sizeof k, "%s_logical_lines", f->name); mk_json_kint(j, k, logical);
              snprintf(k, sizeof k, "%s_visual_lines", f->name); mk_json_kint(j, k, visual); }
            free(uu); free(ww);
            continue;
        }
        else futf8(f->name, v, sizeof v);
        mk_json_kstr(j, f->name, v);
    }
    mk_json_end_object(j);
    mk_json_key(j, "paragraphs");
    mk_json_begin_array(j);
    for (i = 0; dg.win && i < dg.npara; i++) { char *a = app_w_to_utf8(dg.para_raw[i]), *b = app_w_to_utf8(dg.para_wr[i]); mk_json_begin_object(j); mk_json_kstr(j, "raw", a ? a : ""); mk_json_kstr(j, "wrapped", b ? b : ""); mk_json_end_object(j); free(a); free(b); }
    mk_json_end_array(j);
    mk_json_key(j, "lint");
    if (dg.win) ui_lint(dg.win, j); else mk_json_null(j);
    mk_json_key(j, "shown");                                                                           /* what a drop-down list shows now: words, never a stored value (C36) */
    mk_json_begin_object(j);
    for (i = 0; dg.win && i < dg.nf; i++) if (dg.f[i].type == FT_DROP) {
        wchar_t t[120] = L"";
        int sel = (int)SendMessageW(dg.f[i].h, CB_GETCURSEL, 0, 0);
        if (sel >= 0) SendMessageW(dg.f[i].h, CB_GETLBTEXT, (WPARAM)sel, (LPARAM)t);
        u = app_w_to_utf8(t); mk_json_kstr(j, dg.f[i].name, u ? u : ""); free(u);
    }
    mk_json_end_object(j);
    mk_json_key(j, "rows");
    mk_json_begin_array(j);
    for (i = 0; i < dg.nrows; i++) {
        wchar_t k[40];
        mk_json_begin_object(j);
        mk_json_kstr(j, "id", dg.rows[i].id); mk_json_kstr(j, "kind", dg.rows[i].kind);
        u = app_w_to_utf8(dg.rows[i].text); mk_json_kstr(j, "text", u ? u : ""); free(u);
        kind_text(dg.rows[i].kind, k, 40); u = app_w_to_utf8(k); mk_json_kstr(j, "kind_text", u ? u : ""); free(u);
        mk_json_kint(j, "pages", dg.rows[i].pages);
        mk_json_end_object(j);
    }
    mk_json_end_array(j);
    mk_json_key(j, "preview");
    mk_json_begin_object(j);
    mk_json_kint(j, "state", dg.pv_state);
    mk_json_kint(j, "requests", dg.pv_sent);
    mk_json_kint(j, "w", dg.pv_w); mk_json_kint(j, "h", dg.pv_h); mk_json_kint(j, "ink_pixels", dg.pv_ink); mk_json_kint(j, "ink_mass", dg.pv_mass);
    mk_json_end_object(j);
    mk_json_key(j, "trial");
    mk_json_begin_object(j);
    mk_json_kbool(j, "ok", dg.trial_ok != 0);
    mk_json_kint(j, "before", dg.before); mk_json_kint(j, "after", dg.after);
    mk_json_kbool(j, "trial_path_set", dg.trial_path[0] != 0);
    mk_json_end_object(j);
    mk_json_key(j, "ui_ms_by_job");
    mk_json_begin_object(j);
    for (i = 1; i <= DJ_ENCRYPT; i++) { char k[8]; snprintf(k, sizeof k, "%d", i); mk_json_knum(j, k, g_ui_ms[i]); }
    mk_json_end_object(j);
    mk_json_key(j, "backups");
    settings_purge_json(j);
    mk_json_key(j, "settings_check");
    settings_selftest_json(j);
    mk_json_key(j, "settings_unlabelled");                                                             /* keys the dialog shows with no label (G1 found NamePropagate) */
    mk_json_begin_array(j);
    for (i = 0; i < settings_count(); i++) if (settings_def_at(i)->tab != ST_NONE && !label_of(settings_def_at(i)->key)[0]) mk_json_str(j, settings_def_at(i)->key);
    mk_json_end_array(j);
    mk_json_key(j, "errors");
    err_dump(j);
    mk_json_end_object(j);
}
