/* commands.c: the command table (design 6.5): one row per command with its stable name, its default keys, its menu and the function
 * that says whether it is enabled. The table drives the key dispatch, the menus (6.4), the palette (palette.c), the toolbar's
 * enabled state and the thumbnail menu, so they cannot disagree. The Korean and English names are the strings of strings_*.h
 * with the same index as the command id.
 *
 * Keys are matched on virtual key codes and modifier state, never on characters, so a shortcut works whatever the IME is doing
 * (design 6.5, checklist 8.6 item 8): the canvas and the sidebar have no input context, and the edit boxes pass only function keys
 * and Ctrl or Alt combinations on to the table while text is being typed.
 *
 * A command whose package is not built yet may be marked `en_never`: the table, the menu entry and the key exist, running one says so in the
 * status bar ("…: 아직 만들어지지 않았습니다.") and the package that builds it replaces the predicate and adds a case to cmd_run. No command is
 * marked so in a release (WP-4.5, T-DOC-07: the state dump of the shipped Meok.exe lists none with "built": false); a command that is not built
 * has no row at all.
 *
 * This file also holds what is shared by the edit boxes of the toolbar and the palette (IME tracking, Enter and Esc), the go-to-page
 * box (Ctrl+G, `g`, page labels) and the history behind Alt+Left and Alt+Right. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>

#include "app.h"
#include "annot_ui.h"
#include "textedit_ui.h"
#include "history.h"
#include "dialogs.h"
#include "red_ui.h"
#include "bridge_ui.h"
#include "search_win.h"

#include <commctrl.h>
#include <imm.h>

/* ------------------------------------------------------------------ enabled state */

static int en_always(void) { return 1; }
static int en_never(void) { return 0; }
static int en_doc(void) { return canvas_state() == 2; }
static int en_sel(void) { return sel_has(); }
static int en_delete_any(void) { return red_en_delete() || annot_en_delete(); }     /* WP-1.16: Delete removes the selected mark first */
static int en_back(void);
static int en_fwd(void);

#define C(id, name, k1, k2, menu, fl, en) [id] = {name, k1, k2, menu, fl, en, 0, 0, 0, 0, 0, 0}
static cmd_info g_cmd[CMD__COUNT] = {
    /* 파일 */
    C(CMD_OPEN, "CmdOpen", "Ctrl+O", NULL, M_FILE, CF_TEXTBOX, en_always),
    C(CMD_OPEN_NOHIST, "CmdOpenNoHistory", "Ctrl+Shift+O", NULL, M_FILE, 0, en_always),
    C(CMD_RECENT, "CmdRecent", NULL, NULL, M_FILE, 0, en_always),
    C(CMD_SAVE, "CmdSave", "Ctrl+S", NULL, M_FILE, CF_SEP | CF_TEXTBOX, annot_en_save),
    C(CMD_SAVE_AS, "CmdSaveAs", "Ctrl+Shift+S", NULL, M_FILE, CF_TEXTBOX, dlg_en_save_as),
    C(CMD_PRINT, "CmdPrint", "Ctrl+P", NULL, M_FILE, CF_SEP | CF_TEXTBOX, bridge_en_print),
    C(CMD_DOC_INFO, "CmdDocInfo", "Ctrl+D", NULL, M_FILE, 0, dlg_en_extra),
    C(CMD_VIEW_SUMATRA, "CmdViewInSumatra", "Ctrl+E", NULL, M_FILE, 0, bridge_en_view),
    C(CMD_CLOSE, "CmdClose", "Ctrl+W", "q", M_FILE, CF_SEP | CF_TEXTBOX, en_always),
    C(CMD_QUIT, "CmdQuit", "Ctrl+Q", NULL, M_FILE, 0, en_always),
    /* 편집 */
    C(CMD_UNDO, "CmdUndo", "Ctrl+Z", NULL, M_EDIT, 0, annot_en_undo),
    C(CMD_REDO, "CmdRedo", "Ctrl+Shift+Z", NULL, M_EDIT, 0, annot_en_redo),
    C(CMD_COPY, "CmdCopy", "Ctrl+C", NULL, M_EDIT, CF_SEP, en_sel),
    C(CMD_SELECT_ALL, "CmdSelectAll", "Ctrl+A", NULL, M_EDIT, 0, en_doc),
    C(CMD_FIND, "CmdFind", "Ctrl+F", "/", M_EDIT, CF_SEP | CF_TEXTBOX, en_doc),
    C(CMD_FOLDER_SEARCH, "CmdFolderSearch", "Ctrl+Alt+F", NULL, M_EDIT, CF_TEXTBOX, en_always),      /* 1.2: a program of its own (search_win.c) */
    C(CMD_EDIT_TEXT, "CmdEditText", "E", NULL, M_EDIT, 0, te_en),
    /* 보기 */
    C(CMD_FIT_PAGE, "CmdFitPage", "Ctrl+0", NULL, M_VIEW, 0, en_doc),
    C(CMD_ACTUAL, "CmdActualSize", "Ctrl+1", NULL, M_VIEW, 0, en_doc),
    C(CMD_FIT_WIDTH, "CmdFitWidth", "Ctrl+2", NULL, M_VIEW, 0, en_doc),
    C(CMD_ZOOM_IN, "CmdZoomIn", "+", "Ctrl++", M_VIEW, CF_SEP, en_doc),
    C(CMD_ZOOM_OUT, "CmdZoomOut", "-", "Ctrl+-", M_VIEW, 0, en_doc),
    /* WP-4.5 (C140, decision 0025): 1.0 has no view rotation (it touches every page-coordinate transform, manual redaction marking included). CMD_ROTATE_L and
     * CMD_ROTATE_R keep their ids and strings (the string arrays are indexed by id) and have no row, like CMD_PAGE_SPLIT and CMD_PAGE_INTERLEAVE: no menu item, no key,
     * no line in the F1 sheet, the palette or the state dump. A page is rotated with 쪽 > 회전. */
    C(CMD_SIDEBAR, "CmdSidebar", "F12", NULL, M_VIEW, CF_SEP | CF_CHECK | CF_TEXTBOX, en_always),
    C(CMD_ANNOT_LIST, "CmdAnnotList", "F7", NULL, M_VIEW, CF_TEXTBOX, annot_en_doc),
    C(CMD_FULLSCREEN, "CmdFullScreen", "F11", "f", M_VIEW, CF_CHECK | CF_TEXTBOX, en_always),
    C(CMD_TOOLBAR, "CmdToolbar", "F8", NULL, M_VIEW, CF_CHECK | CF_TEXTBOX, en_always),
    C(CMD_MENUBAR, "CmdMenuBar", "F9", NULL, M_VIEW, CF_CHECK | CF_TEXTBOX, en_always),
    /* 가림 */
    C(CMD_PII_SCAN, "CmdPiiScan", "Ctrl+Shift+P", NULL, M_REDACT, 0, red_en_doc),
    C(CMD_OCR, "CmdReadScans", NULL, NULL, M_REDACT, 0, red_en_ocr),
    C(CMD_MARK_SEL, "CmdMarkSelection", "X", NULL, M_REDACT, 0, red_en_sel),
    C(CMD_MARK_AREA, "CmdMarkArea", "Shift+X", NULL, M_REDACT, 0, red_en_doc),
    C(CMD_FIND_ALL, "CmdFindAll", "Ctrl+Shift+F", NULL, M_REDACT, 0, en_sel),
    C(CMD_REDACT_APPLY, "CmdRedactApply", "Ctrl+Shift+Enter", NULL, M_REDACT, CF_SEP, red_en_apply),
    C(CMD_SANITIZE, "CmdSanitize", "Ctrl+Shift+D", NULL, M_REDACT, 0, red_en_doc),
    C(CMD_RASTER_PAGE, "CmdRasterPage", NULL, NULL, M_REDACT, 0, red_en_doc),
    C(CMD_VERIFY, "CmdVerifyFile", NULL, NULL, M_REDACT, 0, dlg_en_extra),         /* WP-2.7 (C31) */
    /* 주석 */
    C(CMD_HIGHLIGHT, "CmdHighlight", "A", NULL, M_ANNOT, 0, annot_en_doc),
    C(CMD_UNDERLINE, "CmdUnderline", "U", NULL, M_ANNOT, 0, annot_en_doc),
    C(CMD_STRIKE, "CmdStrikeout", "S", NULL, M_ANNOT, 0, annot_en_doc),
    C(CMD_TEXTBOX, "CmdTextBox", "T", NULL, M_ANNOT, 0, annot_en_doc),
    C(CMD_NOTE, "CmdNote", "D", NULL, M_ANNOT, 0, annot_en_doc),
    C(CMD_RECT, "CmdRectangle", "B", NULL, M_ANNOT, 0, annot_en_doc),
    C(CMD_IMAGE_STAMP, "CmdImageStamp", NULL, NULL, M_ANNOT, 0, annot_en_doc),
    C(CMD_ANNOT_EXPORT, "CmdAnnotExport", NULL, NULL, M_ANNOT, 0, annot_en_doc),
    /* 쪽 */
    C(CMD_ORGANISER, "CmdOrganiser", "F4", NULL, M_PAGES, 0, en_doc),
    C(CMD_PAGE_DELETE, "CmdPageDelete", NULL, NULL, M_PAGES, 0, en_doc),
    C(CMD_PAGE_ROTATE, "CmdPageRotate", NULL, NULL, M_PAGES, 0, en_doc),
    C(CMD_PAGE_BLANK, "CmdPageBlank", NULL, NULL, M_PAGES, 0, en_doc),
    C(CMD_PAGE_INSERT, "CmdPageInsert", NULL, NULL, M_PAGES, 0, en_doc),
    C(CMD_PAGE_EXTRACT, "CmdPageExtract", NULL, NULL, M_PAGES, 0, en_doc),                  /* WP-2.7 (C40): shortcuts into the organiser (org_job). Splitting into several files and */
    C(CMD_PAGE_MERGE, "CmdPageMerge", NULL, NULL, M_PAGES, 0, en_doc),                      /* interleaving two files are left out of the menu: the window has no job for them; the CLI keeps `split` and `interleave`. */
    /* 도장 */
    C(CMD_WATERMARK, "CmdWatermark", NULL, NULL, M_STAMP, 0, dlg_en_extra),
    C(CMD_HEADER_FOOTER, "CmdHeaderFooter", NULL, NULL, M_STAMP, 0, dlg_en_extra),
    C(CMD_PAGE_NUMBERS, "CmdPageNumbers", NULL, NULL, M_STAMP, 0, dlg_en_extra),
    C(CMD_BATES, "CmdBates", NULL, NULL, M_STAMP, 0, dlg_en_extra),
    C(CMD_UNSTAMP, "CmdUnstamp", NULL, NULL, M_STAMP, 0, dlg_en_extra),
    /* 도구 */
    C(CMD_COMPRESS, "CmdCompress", NULL, NULL, M_TOOLS, 0, dlg_en_extra),
    C(CMD_PASSWORD, "CmdPassword", NULL, NULL, M_TOOLS, 0, dlg_en_extra),
    C(CMD_FLATTEN, "CmdFlatten", NULL, NULL, M_TOOLS, 0, dlg_en_extra),
    C(CMD_FONT_REPORT, "CmdFontReport", NULL, NULL, M_TOOLS, 0, dlg_en_extra),     /* WP-2.7 (C37) */
    C(CMD_SETTINGS, "CmdSettings", "Ctrl+,", NULL, M_TOOLS, 0, en_always),
    /* 도움말 */
    C(CMD_HELP_KEYS, "CmdHelpKeys", "F1", NULL, M_HELP, CF_TEXTBOX, en_always),      /* WP-2.7: the sheet is made from this table */
    C(CMD_ABOUT, "CmdAbout", NULL, NULL, M_HELP, 0, en_always),
    /* the thumbnail menu only (6.2) */
    C(CMD_THUMB_ROTATE_L, "CmdThumbRotateLeft", NULL, NULL, M_NONE, 0, en_doc),
    C(CMD_THUMB_ROTATE_R, "CmdThumbRotateRight", NULL, NULL, M_NONE, 0, en_doc),
    C(CMD_THUMB_SAVE_ONE, "CmdThumbSavePage", NULL, NULL, M_NONE, 0, en_doc),
    /* navigation (6.5): no menu, the palette and the keys */
    C(CMD_PAGE_NEXT, "CmdPageNext", "n", NULL, M_NONE, 0, en_doc),
    C(CMD_PAGE_PREV, "CmdPagePrev", "p", NULL, M_NONE, 0, en_doc),
    C(CMD_FIRST_PAGE, "CmdFirstPage", "Home", NULL, M_NONE, 0, en_doc),
    C(CMD_LAST_PAGE, "CmdLastPage", "End", NULL, M_NONE, 0, en_doc),
    C(CMD_GOTO, "CmdGoToPage", "Ctrl+G", "g", M_NONE, CF_TEXTBOX, en_doc),
    C(CMD_BACK, "CmdBack", "Alt+Left", NULL, M_NONE, 0, en_back),
    C(CMD_FORWARD, "CmdForward", "Alt+Right", NULL, M_NONE, 0, en_fwd),
    C(CMD_SCROLL_DOWN, "CmdScrollDown", "Down", "j", M_NONE, 0, en_doc),
    C(CMD_SCROLL_UP, "CmdScrollUp", "Up", "k", M_NONE, 0, en_doc),
    C(CMD_SCROLL_LEFT, "CmdScrollLeft", "Left", "h", M_NONE, 0, en_doc),
    C(CMD_SCROLL_RIGHT, "CmdScrollRight", "Right", "l", M_NONE, 0, en_doc),
    C(CMD_SCREEN_DOWN, "CmdScreenDown", "PgDn", "Space", M_NONE, 0, en_doc),
    C(CMD_SCREEN_UP, "CmdScreenUp", "PgUp", "Shift+Space", M_NONE, 0, en_doc),
    C(CMD_FIT_CYCLE, "CmdFitCycle", "z", NULL, M_NONE, 0, en_doc),
    C(CMD_RELOAD, "CmdReload", "r", NULL, M_NONE, 0, en_doc),
    C(CMD_PALETTE, "CmdPalette", "Ctrl+K", NULL, M_NONE, CF_TEXTBOX, en_always),
    C(CMD_FIND_NEXT, "CmdFindNext", "F3", NULL, M_NONE, CF_TEXTBOX, en_doc),
    C(CMD_FIND_PREV, "CmdFindPrev", "Shift+F3", NULL, M_NONE, CF_TEXTBOX, en_doc),
    C(CMD_TAB_PAGES, "CmdSidebarPages", NULL, NULL, M_NONE, 0, en_always),
    C(CMD_TAB_OUTLINE, "CmdSidebarBookmarks", NULL, NULL, M_NONE, 0, en_always),
    C(CMD_ANNOT_DELETE, "CmdAnnotDelete", "Del", NULL, M_NONE, 0, en_delete_any),      /* WP-1.18 */
};
#undef C

static char g_keytext[CMD__COUNT][48], g_keyov[CMD__COUNT][48];
static int g_inited;

/* ------------------------------------------------------------------ keys */

static int norm_vk(unsigned vk)
{
    if (vk == VK_ADD) return VK_OEM_PLUS;
    if (vk == VK_SUBTRACT) return VK_OEM_MINUS;
    if (vk == VK_DIVIDE) return VK_OEM_2;
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) return (int)('0' + (vk - VK_NUMPAD0));
    return (int)vk;
}

static int parse_key(const char *s, int *vk, int *mods, int *loose)
{
    static const struct { const char *n; int vk; } names[] = {
        {"Down", VK_DOWN}, {"Up", VK_UP}, {"Left", VK_LEFT}, {"Right", VK_RIGHT}, {"PgDn", VK_NEXT}, {"PgUp", VK_PRIOR}, {"Home", VK_HOME},
        {"End", VK_END}, {"Space", VK_SPACE}, {"Enter", VK_RETURN}, {"Esc", VK_ESCAPE}, {"Tab", VK_TAB}, {"Del", VK_DELETE}};
    int i;
    *vk = 0; *mods = 0; *loose = 0;
    if (!s) return 0;
    for (;;) {
        if (!strncmp(s, "Ctrl+", 5)) { *mods |= KM_CTRL; s += 5; }
        else if (!strncmp(s, "Alt+", 4)) { *mods |= KM_ALT; s += 4; }
        else if (!strncmp(s, "Shift+", 6)) { *mods |= KM_SHIFT; s += 6; }
        else break;
    }
    for (i = 0; i < (int)(sizeof names / sizeof names[0]); i++) if (!strcmp(s, names[i].n)) { *vk = names[i].vk; return 1; }
    if (s[0] == 'F' && s[1] >= '1' && s[1] <= '9') { *vk = VK_F1 + atoi(s + 1) - 1; return 1; }
    if (!s[1]) {
        char ch = s[0];
        if (ch == '+') { *vk = VK_OEM_PLUS; *loose = 1; }
        else if (ch == '-') { *vk = VK_OEM_MINUS; *loose = 1; }
        else if (ch == '/') { *vk = VK_OEM_2; *loose = 1; }
        else if (ch == ',') *vk = VK_OEM_COMMA;
        else if (ch >= 'a' && ch <= 'z') *vk = ch - 'a' + 'A';
        else *vk = (unsigned char)ch;
        return 1;
    }
    return 0;
}

void cmd_init(void)
{
    int i;
    if (g_inited) return;
    g_inited = 1;
    settings_snapshot_begin();                                  /* WP-3.3: one read of settings.ini for the 95 Keys.<id> lookups, not 95 */
    for (i = 1; i < CMD__COUNT; i++) {
        cmd_info *c = &g_cmd[i];
        if (!c->name) continue;
        {   /* design 6.5: the setting Keys.<CommandId> = <key> replaces the first default key (WP-1.20); a value that does not parse is ignored */
            char sk[64], kv[48];
            int vk, mo, lo;
            snprintf(sk, sizeof sk, "Keys.%s", c->name);
            if (settings_get(sk, kv, sizeof kv) && kv[0] && parse_key(kv, &vk, &mo, &lo)) { snprintf(g_keyov[i], sizeof g_keyov[i], "%s", kv); c->key1 = g_keyov[i]; }
        }
        parse_key(c->key1, &c->vk1, &c->mods1, &c->loose1);
        parse_key(c->key2, &c->vk2, &c->mods2, &c->loose2);
        if (c->key1 && c->key2) snprintf(g_keytext[i], sizeof g_keytext[i], "%s, %s", c->key1, c->key2);
        else snprintf(g_keytext[i], sizeof g_keytext[i], "%s", c->key1 ? c->key1 : "");
    }
    settings_snapshot_end();
}

const cmd_info *cmd_get(int id) { return id > 0 && id < CMD__COUNT && g_cmd[id].name ? &g_cmd[id] : NULL; }
const wchar_t *cmd_label(int id) { return ui_w(id); }
const char *cmd_keys(int id) { return id > 0 && id < CMD__COUNT ? g_keytext[id] : ""; }

int cmd_by_name(const char *name)
{
    int i;
    for (i = 1; i < CMD__COUNT; i++) if (g_cmd[i].name && !strcmp(g_cmd[i].name, name)) return i;
    return CMD_NONE;
}

int cmd_enabled(int id) { const cmd_info *c = cmd_get(id); return c && c->enabled(); }

int cmd_checked(int id)
{
    switch (id) {
    case CMD_SIDEBAR: return sidebar_visible();
    case CMD_TOOLBAR: return frame_toolbar_shown();
    case CMD_MENUBAR: return frame_menubar_shown();
    case CMD_FULLSCREEN: return frame_fullscreen();
    default: return 0;
    }
}

void notyet(int id)
{
    wchar_t m[240];
    _snwprintf(m, 240, ui_w(US_NOT_YET), cmd_label(id));
    frame_notice(m);
}

/* One key press. Pass 1 takes a command whose modifiers are exactly these; pass 2 lets the keys "+", "-" and "/" ignore Shift (they
 * need it on some layouts). While text is typed, only F keys and Ctrl or Alt combinations of commands marked CF_TEXTBOX are taken. */
/* 1.1: Ctrl+S and the like while a note or a line of the page is being typed. The command comes as a message: it puts the text into the document first (frame_edits_first), and the box that asks here goes with that. */
int cmd_key_typing(unsigned vk_in, int mods)
{
    static const int k_file[] = {CMD_SAVE, CMD_SAVE_AS, CMD_CLOSE, CMD_OPEN, CMD_PRINT};
    int vk = norm_vk(vk_in), i;
    if (!(mods & KM_CTRL)) return 0;
    for (i = 0; i < (int)(sizeof k_file / sizeof k_file[0]); i++) {
        const cmd_info *c = &g_cmd[k_file[i]];
        if ((c->vk1 == vk && c->mods1 == mods) || (c->vk2 == vk && c->mods2 == mods)) { PostMessageW(frame_hwnd(), WM_COMMAND, (WPARAM)k_file[i], 0); return 1; }
    }
    return 0;
}

int cmd_key(unsigned vk_in, int mods, int in_text)             /* in_text: 0 no, 1 a text box has the keyboard, 2 as 1 but every enabled Ctrl, Alt or F-key command works */
{
    int vk = norm_vk(vk_in), pass, i, k;
    if (vk == VK_ESCAPE && !mods && !in_text) {
        if (red_esc()) return 1;                                            /* WP-1.16: a running scan or apply, an open dialog, the rectangle tool, the selected mark */
        if (annot_esc()) return 1;                                          /* WP-1.18: the editor, the armed tool, the selected annotation */
        if (palette_is_open()) palette_close();
        else if (sel_has()) sel_clear();
        else if (canvas_state() == 3) frame_close_doc();                    /* an open failed: Esc goes back to the home screen */
        else find_close();
        return 1;
    }
    if (in_text && !(mods & (KM_CTRL | KM_ALT)) && !(vk >= VK_F1 && vk <= VK_F12)) return 0;
    for (pass = 0; pass < 2; pass++)
        for (i = 1; i < CMD__COUNT; i++) {
            const cmd_info *c = &g_cmd[i];
            if (!c->name) continue;
            for (k = 0; k < 2; k++) {
                int cvk = k ? c->vk2 : c->vk1, cm = k ? c->mods2 : c->mods1, cl = k ? c->loose2 : c->loose1;
                if (cvk != vk) continue;
                if (pass == 0 ? mods != cm : !(cl && (mods & ~KM_SHIFT) == cm)) continue;
                if (in_text == 1 && !(c->flags & CF_TEXTBOX)) continue;
                if (in_text == 2 && !c->enabled()) continue;               /* the home screen's box: any command that can run, so Ctrl+A and Ctrl+C stay text keys */
                cmd_run(i);
                return 1;
            }
        }
    return 0;
}

/* ------------------------------------------------------------------ history: Alt+Left and Alt+Right */

static int g_back[64], g_nback, g_fwd[64], g_nfwd;

static void push(int *st, int *n, int page) { if (*n == 64) { memmove(st, st + 1, 63 * sizeof(int)); (*n)--; } st[(*n)++] = page; }
static int en_back(void) { return g_nback > 0 && canvas_state() == 2; }
static int en_fwd(void) { return g_nfwd > 0 && canvas_state() == 2; }
void nav_clear(void) { g_nback = g_nfwd = 0; }

void nav_jump(int page1)
{
    int cur = canvas_page();
    if (page1 != cur) { push(g_back, &g_nback, cur); g_nfwd = 0; }
    canvas_goto_page(page1);
}

static void nav_back(void)    { if (g_nback > 0) { push(g_fwd, &g_nfwd, canvas_page()); canvas_goto_page(g_back[--g_nback]); } }
static void nav_forward(void) { if (g_nfwd > 0) { push(g_back, &g_nback, canvas_page()); canvas_goto_page(g_fwd[--g_nfwd]); } }

/* ------------------------------------------------------------------ run */

static int g_cmd_page = -1;                                  /* WP-1.19: the page of the thumbnail menu that is being run; -1 from anywhere else */

/* 1.0.1: the commands that change the document, the marks or the file. While a redaction is applied and saved, or the organiser saves, they would run in between: Ctrl+S wrote the
 * redaction over the original without the question that belongs to it, undo took the redaction back before its save. */
static int changes_doc(int id)
{
    switch (id) {
    case CMD_SAVE: case CMD_SAVE_AS: case CMD_UNDO: case CMD_REDO: case CMD_EDIT_TEXT: case CMD_PII_SCAN: case CMD_OCR: case CMD_MARK_SEL: case CMD_MARK_AREA: case CMD_REDACT_APPLY: case CMD_SANITIZE:
    case CMD_RASTER_PAGE: case CMD_HIGHLIGHT: case CMD_UNDERLINE: case CMD_STRIKE: case CMD_TEXTBOX: case CMD_NOTE: case CMD_RECT: case CMD_IMAGE_STAMP: case CMD_WATERMARK:
    case CMD_HEADER_FOOTER: case CMD_PAGE_NUMBERS: case CMD_BATES: case CMD_UNSTAMP: case CMD_COMPRESS: case CMD_PASSWORD: case CMD_FLATTEN: case CMD_ANNOT_DELETE:
    case CMD_PAGE_EXTRACT: case CMD_THUMB_SAVE_ONE: return 1;
    default: return 0;
    }
}

void cmd_run(int id)
{
    const cmd_info *c = cmd_get(id);
    if (!c) return;
    if (!c->enabled()) { if (c->enabled == en_never) notyet(id); return; }
    if (changes_doc(id) && frame_doc_busy()) return;
    if (dlg_perm_gate(id)) return;                                                          /* WP-2.9 (D4): a file that forbids editing asks for the owner password first */
    switch (id) {
    case CMD_OPEN: frame_open_dialog(); break;
    case CMD_OPEN_NOHIST: frame_open_dialog_private(); break;
    case CMD_RECENT: palette_open(1); break;
    case CMD_CLOSE: if (canvas_state() != 0) frame_close_doc(); else PostMessageW(frame_hwnd(), WM_CLOSE, 0, 0); break;
    case CMD_QUIT: PostMessageW(frame_hwnd(), WM_CLOSE, 0, 0); break;
    case CMD_COPY: sel_copy(); break;
    case CMD_SELECT_ALL: sel_all(); break;
    case CMD_FIND: find_open(); break;
    case CMD_FOLDER_SEARCH: sw_start(sel_has() ? sel_text() : NULL); break;
    case CMD_FIT_PAGE: canvas_set_zoom(ZM_FIT_PAGE, 0, 0, 0, 0); break;
    case CMD_ACTUAL: canvas_set_zoom(ZM_FIXED, 100.0f, 0, 0, 0); break;
    case CMD_FIT_WIDTH: canvas_set_zoom(ZM_FIT_WIDTH, 0, 0, 0, 0); break;
    case CMD_ZOOM_IN: canvas_zoom_step(1, 0, 0, 0); break;
    case CMD_ZOOM_OUT: canvas_zoom_step(-1, 0, 0, 0); break;
    case CMD_PAGE_EXTRACT: case CMD_PAGE_MERGE: org_job(id); break;
    case CMD_SIDEBAR: sidebar_toggle(); break;
    case CMD_FULLSCREEN: frame_toggle_fullscreen(); break;
    case CMD_TOOLBAR: frame_toggle_toolbar(); break;
    case CMD_MENUBAR: frame_toggle_menubar(); break;
    case CMD_FIND_ALL: sel_find_all(); break;
    case CMD_PAGE_NEXT: canvas_page_step(1); break;
    case CMD_PAGE_PREV: canvas_page_step(-1); break;
    case CMD_FIRST_PAGE: case CMD_LAST_PAGE: {                         /* a jump: Alt+Left comes back to where it started */
        int from = canvas_page();
        if (id == CMD_FIRST_PAGE) canvas_home(); else canvas_end();
        if (canvas_page() != from) { push(g_back, &g_nback, from); g_nfwd = 0; }
        break;
    }
    case CMD_GOTO: goto_open(); break;
    case CMD_BACK: nav_back(); break;
    case CMD_FORWARD: nav_forward(); break;
    case CMD_SCROLL_DOWN: canvas_scroll_lines(0, 1); break;
    case CMD_SCROLL_UP: canvas_scroll_lines(0, -1); break;
    case CMD_SCROLL_LEFT: canvas_scroll_lines(-1, 0); break;
    case CMD_SCROLL_RIGHT: canvas_scroll_lines(1, 0); break;
    case CMD_SCREEN_DOWN: canvas_screen(1); break;
    case CMD_SCREEN_UP: canvas_screen(-1); break;
    case CMD_FIT_CYCLE: canvas_fit_cycle(); break;
    case CMD_RELOAD: frame_reload(); break;
    case CMD_PALETTE: palette_open(0); break;
    case CMD_FIND_NEXT: find_step(1); break;
    case CMD_FIND_PREV: find_step(-1); break;
    case CMD_TAB_PAGES: sidebar_tab(0); break;
    case CMD_TAB_OUTLINE: sidebar_tab(1); break;
    case CMD_SAVE: dlg_save_cmd(); break;                                         /* WP-1.20: the first-use notice, Save As by default, a repaired file */
    case CMD_SAVE_AS: dlg_save_as(NULL); break;
    case CMD_UNDO: case CMD_REDO: case CMD_ANNOT_LIST: case CMD_HIGHLIGHT: case CMD_UNDERLINE: case CMD_STRIKE: case CMD_TEXTBOX: case CMD_NOTE:
    case CMD_RECT: case CMD_IMAGE_STAMP: case CMD_ANNOT_EXPORT: case CMD_ANNOT_DELETE: if (id == CMD_ANNOT_DELETE && red_delete_mark()) break; annot_cmd(id); break;                            /* WP-1.18; WP-1.16: a selected mark goes first */
    case CMD_EDIT_TEXT: te_cmd(); break;                                         /* WP-1.17 */
    case CMD_PII_SCAN: case CMD_OCR: case CMD_MARK_SEL: case CMD_MARK_AREA: case CMD_REDACT_APPLY: case CMD_SANITIZE: case CMD_RASTER_PAGE: red_cmd(id); break;       /* WP-1.16 */
    case CMD_ORGANISER: org_open(); break;                                       /* WP-1.19 */
    case CMD_DOC_INFO: case CMD_WATERMARK: case CMD_HEADER_FOOTER: case CMD_PAGE_NUMBERS: case CMD_BATES: case CMD_UNSTAMP: case CMD_COMPRESS: case CMD_PASSWORD:
    case CMD_FLATTEN: case CMD_SETTINGS: case CMD_FONT_REPORT: case CMD_VERIFY: case CMD_HELP_KEYS: dlg_cmd(id); break;                      /* WP-1.20: the dialogs of 6.7 */
    case CMD_PAGE_DELETE: case CMD_PAGE_ROTATE: case CMD_PAGE_BLANK: case CMD_PAGE_INSERT: case CMD_THUMB_ROTATE_L: case CMD_THUMB_ROTATE_R:
        org_page_command(id, g_cmd_page >= 0 ? g_cmd_page : canvas_page() - 1);        /* the page clicked in the sidebar, else the page on the screen */
        break;
    case CMD_THUMB_SAVE_ONE: org_save_page(g_cmd_page >= 0 ? g_cmd_page : canvas_page() - 1); break;
    case CMD_PRINT: bridge_print_cmd(); break;                                   /* WP-4.1 (C39) */
    case CMD_VIEW_SUMATRA: bridge_view_cmd(); break;                             /* WP-4.1 (C32) */
    case CMD_ABOUT: bridge_about(); break;                                       /* WP-4.1 */
    default: break;
    }
}

/* ------------------------------------------------------------------ menus (6.4) */

static const int k_menu_str[M__COUNT] = {0, US_MENU_FILE, US_MENU_EDIT, US_MENU_VIEW, US_MENU_REDACT, US_MENU_ANNOT, US_MENU_PAGES, US_MENU_STAMP, US_MENU_TOOLS, US_MENU_HELP};
static HMENU g_bar;

static void item_text(int id, wchar_t *out, size_t n)
{
    const char *k = g_cmd[id].key1;
    if (k) {
        wchar_t kw[40];
        MultiByteToWideChar(CP_UTF8, 0, k, -1, kw, 40);
        _snwprintf(out, n, L"%ls\t%ls", cmd_label(id), kw);
    } else _snwprintf(out, n, L"%ls", cmd_label(id));
}

HMENU cmd_build_menubar(void)
{
    int m, i;
    if (g_bar) return g_bar;
    g_bar = CreateMenu();
    for (m = 1; m < M__COUNT; m++) {
        HMENU pop = CreatePopupMenu();
        int count = 0;
        for (i = 1; i < CMD__COUNT; i++) {
            wchar_t t[160];
            if (!g_cmd[i].name || g_cmd[i].menu != m) continue;
            if ((g_cmd[i].flags & CF_SEP) && count > 0) AppendMenuW(pop, MF_SEPARATOR, 0, NULL);
            item_text(i, t, 160);
            AppendMenuW(pop, MF_STRING, (UINT_PTR)i, t);
            count++;
        }
        AppendMenuW(g_bar, MF_POPUP, (UINT_PTR)pop, ui_w(k_menu_str[m]));
    }
    return g_bar;
}

/* WP-4.1 (C32, design 10.3): "if SumatraPDF is not found the command is hidden". The search runs when the File menu is first opened, not at start-up (B4); the entry is taken
 * out of the menu then, and put back, in front of the separator that precedes Close, if a later look finds SumatraPDF (the setting SumatraPath was filled in). */
static void sumatra_menu(HMENU pop)
{
    int n = GetMenuItemCount(pop), i, has = 0, close_at = -1, want;
    for (i = 0; i < n; i++) { UINT id = GetMenuItemID(pop, i); if (id == CMD_VIEW_SUMATRA) has = 1; if (id == CMD_CLOSE) close_at = i; }
    if (close_at < 1) return;                                                      /* not the File menu */
    want = bridge_sumatra_path()[0] != 0;
    if (has && !want) DeleteMenu(pop, CMD_VIEW_SUMATRA, MF_BYCOMMAND);
    else if (!has && want) { wchar_t t[160]; item_text(CMD_VIEW_SUMATRA, t, 160); InsertMenuW(pop, (UINT)(close_at - 1), MF_BYPOSITION | MF_STRING, CMD_VIEW_SUMATRA, t); }
}

int cmd_menu_has(int id)                                                           /* a script's question: is this command in its menu now (after the update a person's click on the menu bar would run) */
{
    HMENU sub;
    if (!g_bar || !cmd_get(id) || g_cmd[id].menu < 1) return 0;
    sub = GetSubMenu(g_bar, g_cmd[id].menu - 1);
    if (!sub) return 0;
    cmd_menu_update(sub);
    return GetMenuState(sub, (UINT)id, MF_BYCOMMAND) != (UINT)-1;
}

void cmd_menu_update(HMENU pop)
{
    int n, i;
    sumatra_menu(pop);
    n = GetMenuItemCount(pop);
    for (i = 0; i < n; i++) {
        UINT id = GetMenuItemID(pop, i);
        if (id == 0 || id == (UINT)-1 || id >= CMD__COUNT) continue;
        EnableMenuItem(pop, (UINT)i, MF_BYPOSITION | (cmd_enabled((int)id) ? MF_ENABLED : MF_GRAYED));
        if (g_cmd[id].flags & CF_CHECK) CheckMenuItem(pop, (UINT)i, MF_BYPOSITION | (cmd_checked((int)id) ? MF_CHECKED : MF_UNCHECKED));
    }
}

/* The thumbnail context menu of design 6.2, in its order. Every entry is a command; those the page-operation packages have not
 * built are greyed. The self-test records the request instead of opening a menu (a popup would wait for a mouse). */
static const int k_thumb[7] = {CMD_PAGE_DELETE, CMD_THUMB_ROTATE_L, CMD_THUMB_ROTATE_R, CMD_PAGE_BLANK, CMD_PAGE_INSERT, CMD_THUMB_SAVE_ONE, CMD_ORGANISER};
static int g_thumb_calls, g_thumb_page = -1;

static const wchar_t *thumb_label(int id) { return id == CMD_ORGANISER ? ui_w(US_THUMB_ORGANISER) : cmd_label(id); }

void cmd_thumb_menu(int page0, int x, int y)
{
    HMENU pop;
    int i, pick;
    g_thumb_calls++;
    g_thumb_page = page0;
    if (st_active()) return;
    pop = CreatePopupMenu();
    for (i = 0; i < 7; i++) AppendMenuW(pop, MF_STRING | (cmd_enabled(k_thumb[i]) ? 0 : MF_GRAYED), (UINT_PTR)k_thumb[i], thumb_label(k_thumb[i]));
    pick = (int)TrackPopupMenu(pop, TPM_RETURNCMD | TPM_RIGHTBUTTON, x, y, 0, sidebar_hwnd(), NULL);
    DestroyMenu(pop);
    if (pick > 0) cmd_thumb_pick(page0, pick);
}

/* The thumbnail menu's choice (and the self-test's `org-thumb-menu`): the command runs for the page that was clicked, not the page on the screen. */
void cmd_thumb_pick(int page0, int cmd)
{
    g_cmd_page = page0;
    cmd_run(cmd);
    g_cmd_page = -1;
}

void cmd_dump(mk_json_out *j)
{
    int i, m, n;
    char *u;
    mk_json_begin_object(j);
    { int named = 0; for (i = 1; i < CMD__COUNT; i++) if (g_cmd[i].name) named++; mk_json_kint(j, "count", named); }          /* WP-2.7: a command left out of the table has no row */
    mk_json_kint(j, "strings_missing", ui_strings_missing());
    mk_json_key(j, "commands");
    mk_json_begin_array(j);
    for (i = 1; i < CMD__COUNT; i++) {
        const cmd_info *c = &g_cmd[i];
        if (!c->name) continue;                                      /* WP-2.7: a command left out of the table (Split, Interleave) has no row */
        mk_json_begin_object(j);
        mk_json_kint(j, "id", i);
        mk_json_kstr(j, "name", c->name ? c->name : "");
        u = app_w_to_utf8(ui_ko(i)); mk_json_kstr(j, "ko", u ? u : ""); free(u);
        u = app_w_to_utf8(ui_en(i)); mk_json_kstr(j, "en", u ? u : ""); free(u);
        mk_json_kstr(j, "keys", g_keytext[i]);
        mk_json_kint(j, "menu", c->menu);
        mk_json_kbool(j, "enabled", c->enabled());
        mk_json_kbool(j, "built", c->enabled != en_never);
        mk_json_end_object(j);
    }
    mk_json_end_array(j);
    mk_json_key(j, "menus");                                         /* read back from the real HMENU, after the update that WM_INITMENUPOPUP does */
    mk_json_begin_array(j);
    n = g_bar ? GetMenuItemCount(g_bar) : 0;
    for (m = 0; m < n; m++) {
        HMENU pop = GetSubMenu(g_bar, m);
        wchar_t t[160];
        int k, cnt;
        GetMenuStringW(g_bar, (UINT)m, t, 160, MF_BYPOSITION);
        mk_json_begin_object(j);
        u = app_w_to_utf8(t); mk_json_kstr(j, "title", u ? u : ""); free(u);
        if (pop) cmd_menu_update(pop);                               /* WP-4.1: the update can take an item out (SumatraPDF not found), so the items are counted after it */
        cnt = pop ? GetMenuItemCount(pop) : 0;
        mk_json_key(j, "items");
        mk_json_begin_array(j);
        for (k = 0; k < cnt; k++) {
            UINT id = GetMenuItemID(pop, k), st = GetMenuState(pop, (UINT)k, MF_BYPOSITION);
            mk_json_begin_object(j);
            if (id == 0) mk_json_kbool(j, "separator", 1);
            else {
                GetMenuStringW(pop, (UINT)k, t, 160, MF_BYPOSITION);
                u = app_w_to_utf8(t); mk_json_kstr(j, "text", u ? u : ""); free(u);
                mk_json_kstr(j, "command", id < CMD__COUNT && g_cmd[id].name ? g_cmd[id].name : "");
                mk_json_kbool(j, "enabled", !(st & MF_GRAYED));
                mk_json_kbool(j, "checked", (st & MF_CHECKED) != 0);
            }
            mk_json_end_object(j);
        }
        mk_json_end_array(j);
        mk_json_end_object(j);
    }
    mk_json_end_array(j);
    mk_json_key(j, "thumb_menu");
    mk_json_begin_object(j);
    mk_json_kint(j, "calls", g_thumb_calls);
    mk_json_kint(j, "last_page", g_thumb_page + 1);
    mk_json_key(j, "items");
    mk_json_begin_array(j);
    for (i = 0; i < 7; i++) {
        mk_json_begin_object(j);
        u = app_w_to_utf8(thumb_label(k_thumb[i])); mk_json_kstr(j, "text", u ? u : ""); free(u);
        mk_json_kstr(j, "command", g_cmd[k_thumb[i]].name);
        mk_json_kbool(j, "enabled", cmd_enabled(k_thumb[i]));
        mk_json_end_object(j);
    }
    mk_json_end_array(j);
    mk_json_end_object(j);
    mk_json_end_object(j);
}

/* ------------------------------------------------------------------ edit boxes: IME state, Enter and Esc, the cue text */

typedef struct { HWND h; int kind, comp_len, composing; double last_end; } EditCtx;
static EditCtx g_ed[ED__COUNT];

static EditCtx *ctx_of(HWND h) { int i; for (i = 1; i < ED__COUNT; i++) if (g_ed[i].h == h) return &g_ed[i]; return NULL; }
HWND goto_edit(void) { return g_ed[ED_PAGE].h; }
int ui_edit_comp_len(HWND h) { EditCtx *c = ctx_of(h); return c ? c->comp_len : 0; }
double ui_edit_last_ime_end(HWND h) { EditCtx *c = ctx_of(h); return c ? c->last_end : 0.0; }
void ui_edit_test_compose(HWND h, int n) { EditCtx *c = ctx_of(h); if (c) { c->comp_len = n; c->composing = n > 0; if (!n) c->last_end = app_ms(); } }

void ui_set_font(HFONT f)
{
    int i;
    for (i = 1; i < ED_SEARCH; i++) if (g_ed[i].h) SendMessageW(g_ed[i].h, WM_SETFONT, (WPARAM)f, TRUE);
}

static void draw_cue(HWND h, HDC dc, const wchar_t *text)
{
    RECT rc;
    HGDIOBJ old;
    GetClientRect(h, &rc);
    rc.left += MulDiv(5, frame_dpi() ? frame_dpi() : (int)GetDpiForWindow(h), 96);
    old = SelectObject(dc, (HFONT)SendMessageW(h, WM_GETFONT, 0, 0));
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(0xA0, 0xA0, 0xA0));
    DrawTextW(dc, text, -1, &rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(dc, old);
}

static const wchar_t *cue_for(int kind) { return kind == ED_FIND ? ui_w(US_FIND) : kind == ED_PALETTE ? ui_w(US_PAL_HINT) : kind == ED_HOME ? ui_w(US_HOME_FILTER) : kind == ED_SEARCH ? sw_cue() : NULL; }

static void goto_commit(void);
static void goto_cancel(void);

static LRESULT CALLBACK edit_sub(HWND h, UINT m, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref)
{
    EditCtx *c = (EditCtx *)ref;
    (void)id;
    switch (m) {
    case WM_IME_STARTCOMPOSITION: c->composing = 1; c->comp_len = 0; break;
    case WM_IME_COMPOSITION: {
        /* Before the edit control takes the new text (and reports EN_CHANGE): how many characters at its end are still composing. */
        HIMC im = ImmGetContext(h);
        c->comp_len = 0;
        if ((lp & GCS_COMPSTR) && im) {
            LONG bytes = ImmGetCompositionStringW(im, GCS_COMPSTR, NULL, 0);
            c->comp_len = bytes > 0 ? (int)(bytes / (LONG)sizeof(wchar_t)) : 0;
        }
        if (im) ImmReleaseContext(h, im);
        break;
    }
    case WM_IME_ENDCOMPOSITION: {
        LRESULT r = DefSubclassProc(h, m, wp, lp);
        c->composing = 0; c->comp_len = 0; c->last_end = app_ms();
        if (c->kind == ED_FIND) find_text_changed();                  /* the last syllable is complete now */
        else if (c->kind == ED_SEARCH) sw_text_changed();
        return r;
    }
    case WM_CHAR:
        if (wp == '\r' || wp == '\n' || wp == 27) return 0;           /* Enter and Esc are keys here, not characters (no beep) */
        break;
    case WM_KEYDOWN: {
        int mods = app_mods();
        unsigned vk = (unsigned)wp;
        if (vk == VK_PROCESSKEY) break;                               /* the IME has it */
        if (c->kind == ED_FIND) {
            if (vk == VK_RETURN) { find_enter((mods & KM_SHIFT) != 0); return 0; }
            if (vk == VK_ESCAPE && !c->composing) { find_close(); return 0; }
        } else if (c->kind == ED_PAGE) {
            if (vk == VK_RETURN) { goto_commit(); return 0; }
            if (vk == VK_ESCAPE) { goto_cancel(); return 0; }
        } else if (c->kind == ED_PALETTE) {
            if (palette_key(vk)) return 0;
        } else if (c->kind == ED_HOME) {
            if (!c->composing && home_edit_key(vk, mods)) return 0;
            if (cmd_key(vk, mods, 2)) return 0;
            break;
        } else if (c->kind == ED_SEARCH) {
            if (!c->composing && sw_edit_key(vk, mods)) return 0;
            break;
        }
        if (cmd_key(vk, mods, 1)) return 0;
        break;
    }
    case WM_SYSKEYDOWN: if (c->kind != ED_SEARCH && cmd_key((unsigned)wp, app_mods(), c->kind == ED_HOME ? 2 : 1)) return 0; break;
    case WM_PAINT: {
        LRESULT r = DefSubclassProc(h, m, wp, lp);
        const wchar_t *cue = cue_for(c->kind);
        if (cue && GetWindowTextLengthW(h) == 0 && (c->kind == ED_HOME || c->kind == ED_SEARCH || app_focus_hwnd() != h)) { HDC dc = GetDC(h); if (dc) { draw_cue(h, dc, cue); ReleaseDC(h, dc); } }
        return r;
    }
    case WM_PRINTCLIENT: case WM_PRINT: {
        LRESULT r = DefSubclassProc(h, m, wp, lp);
        const wchar_t *cue = cue_for(c->kind);
        if (cue && GetWindowTextLengthW(h) == 0 && (c->kind == ED_HOME || c->kind == ED_SEARCH || app_focus_hwnd() != h)) draw_cue(h, (HDC)wp, cue);
        return r;
    }
    case WM_NCDESTROY: RemoveWindowSubclass(h, edit_sub, id); break;
    default: break;
    }
    return DefSubclassProc(h, m, wp, lp);
}

HWND ui_edit_create(HWND parent, int kind, int dpi)
{
    HWND h = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | (kind == ED_PAGE ? ES_CENTER : 0), 0, 0, 10, 10, parent,
                             (HMENU)(INT_PTR)kind, GetModuleHandleW(NULL), NULL);
    (void)dpi;
    if (!h) return NULL;
    g_ed[kind].h = h;
    g_ed[kind].kind = kind;
    SendMessageW(h, WM_SETFONT, (WPARAM)frame_font(), TRUE);
    SendMessageW(h, EM_SETLIMITTEXT, 255, 0);
    SendMessageW(h, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELONG(MulDiv(4, frame_dpi(), 96), MulDiv(4, frame_dpi(), 96)));
    SetWindowSubclass(h, edit_sub, (UINT_PTR)kind, (DWORD_PTR)&g_ed[kind]);
    return h;
}

/* ------------------------------------------------------------------ go to page (Ctrl+G, g, the page box of the toolbar) */

void goto_sync(void)
{
    wchar_t t[40];
    const wchar_t *lab;
    HWND e = g_ed[ED_PAGE].h;
    if (!e || app_focus_hwnd() == e) return;                         /* the user is typing there */
    lab = canvas_label(canvas_page() - 1);
    if (canvas_state() != 2) t[0] = 0;
    else if (lab) _snwprintf(t, 40, L"%ls", lab);
    else _snwprintf(t, 40, L"%d", canvas_page());
    {
        wchar_t cur[40];
        GetWindowTextW(e, cur, 40);
        if (wcscmp(cur, t)) SetWindowTextW(e, t);
    }
}

void goto_blur(void)                                                 /* the page box lost the keyboard without Enter: show the real page again */
{
    wchar_t t[40];
    const wchar_t *lab = canvas_label(canvas_page() - 1);
    if (!g_ed[ED_PAGE].h) return;
    if (canvas_state() != 2) t[0] = 0; else if (lab) _snwprintf(t, 40, L"%ls", lab); else _snwprintf(t, 40, L"%d", canvas_page());
    SetWindowTextW(g_ed[ED_PAGE].h, t);
}

void goto_open(void)
{
    HWND e = g_ed[ED_PAGE].h;
    if (!e) return;
    if (!frame_toolbar_shown()) frame_toggle_toolbar();              /* 1.1: as find_open: a hidden page box must not take the keyboard */
    app_set_focus(e);
    SendMessageW(e, EM_SETSEL, 0, -1);
}

static void goto_cancel(void)
{
    app_set_focus(canvas_hwnd());
    goto_sync();
}

/* A page label of the document is tried first (as SumatraPDF does: "iv", "A-3"), then a plain page number. */
static void goto_commit(void)
{
    wchar_t t[40], *end;
    int i, n = canvas_pages(), page = 0;
    long v;
    GetWindowTextW(g_ed[ED_PAGE].h, t, 40);
    for (i = 0; i < n && !page; i++) { const wchar_t *l = canvas_label(i); if (l && !_wcsicmp(l, t)) page = i + 1; }
    if (!page) { v = wcstol(t, &end, 10); if (end != t && !*end && v >= 1 && v <= n) page = (int)v; }
    if (page) { nav_jump(page); app_set_focus(canvas_hwnd()); goto_sync(); return; }
    {
        wchar_t m[120];
        _snwprintf(m, 120, ui_w(US_GOTO_BAD), n);
        frame_notice(m);
    }
}
