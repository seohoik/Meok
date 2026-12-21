/* theme.c: the two palettes of the window (design 6.8, "dark mode, only the cheap part"; WP-2.7).
 *
 * What is dark: the title bar (DwmSetWindowAttribute), the toolbar, the status bar, the canvas background, the panels and the dialogs that the program draws or colours itself, and the
 * standard controls that take SetWindowTheme(L"DarkMode_Explorer"). What stays light, by the cap of the design: the menu bar and the popup menus (Windows draws them; making them dark
 * needs undocumented calls), the common file dialogs, and the pages themselves (page colours are never inverted).
 *
 * The theme is read once at start (the setting Theme = system|light|dark, or --theme): `system` follows Windows' "apps use dark mode" value; the self-test never reads Windows, so `system`
 * is light there and a test asks for dark with --theme dark. A table of colours by role, one column per palette; a role that is the same in both is still in the table, so a drawing
 * routine never has to know which palette it is in. */
#include <stdlib.h>
#include <string.h>

#include "app.h"

#include <dwmapi.h>
#include <uxtheme.h>

static int g_dark;
static HBRUSH g_brush[TC__COUNT];

static const COLORREF k_pal[TC__COUNT][2] = {
    /*                 light                    dark */
    [TC_BG]       = {RGB(0xF0, 0xF0, 0xF0), RGB(0x2B, 0x2B, 0x2B)},        /* dialog background */
    [TC_BAR]      = {RGB(0xF3, 0xF3, 0xF3), RGB(0x2D, 0x2D, 0x2D)},        /* toolbar, status bar, panel heads */
    [TC_BAR_HOT]  = {RGB(0xE2, 0xE2, 0xE2), RGB(0x3C, 0x3C, 0x3C)},
    [TC_BAR_DOWN] = {RGB(0xCC, 0xCC, 0xCC), RGB(0x4C, 0x4C, 0x4C)},
    [TC_LINE]     = {RGB(0xC8, 0xC8, 0xC8), RGB(0x4A, 0x4A, 0x4A)},
    [TC_EDGE]     = {RGB(0xB8, 0xB8, 0xB8), RGB(0x5A, 0x5A, 0x5A)},
    [TC_TEXT]     = {RGB(0x20, 0x20, 0x20), RGB(0xE8, 0xE8, 0xE8)},
    [TC_TEXT2]    = {RGB(0x70, 0x70, 0x70), RGB(0xA6, 0xA6, 0xA6)},
    [TC_TEXT_OFF] = {RGB(0xA8, 0xA8, 0xA8), RGB(0x70, 0x70, 0x70)},
    [TC_FIELD]    = {RGB(0xFF, 0xFF, 0xFF), RGB(0x1E, 0x1E, 0x1E)},        /* boxes you type in, list backgrounds */
    [TC_CANVAS]   = {RGB(0x80, 0x80, 0x80), RGB(0x20, 0x20, 0x20)},        /* design 6.2 */
    [TC_CARD]     = {RGB(0xFF, 0xFF, 0xFF), RGB(0x30, 0x30, 0x30)},        /* the sentence of an error screen, on the canvas */
    [TC_CANVAS_TEXT] = {RGB(0xF4, 0xF4, 0xF4), RGB(0xE0, 0xE0, 0xE0)},
    [TC_PANEL]    = {RGB(0xF7, 0xF7, 0xF7), RGB(0x25, 0x25, 0x25)},        /* the side panels */
    [TC_PANEL2]   = {RGB(0xEC, 0xEC, 0xEC), RGB(0x30, 0x30, 0x30)},
    [TC_SEL]      = {RGB(0xD3, 0xE3, 0xF6), RGB(0x2F, 0x4B, 0x70)},        /* the current row, a pressed toolbar button */
    [TC_CUR]      = {RGB(0xE6, 0xEE, 0xF8), RGB(0x28, 0x3A, 0x55)},
    [TC_ACCENT]   = {RGB(0x33, 0x99, 0xFF), RGB(0x4C, 0xA6, 0xFF)},
    [TC_PRIMARY]  = {RGB(0x1F, 0x6F, 0xD0), RGB(0x2F, 0x7F, 0xE0)},        /* the one primary button of a screen (6.1) */
    [TC_PRIMARY_TEXT] = {RGB(0xFF, 0xFF, 0xFF), RGB(0xFF, 0xFF, 0xFF)},
    [TC_DANGER]   = {RGB(0xD0, 0x30, 0x30), RGB(0xD0, 0x40, 0x40)},        /* 가림 적용: the primary button of the redaction panel */
    [TC_ERR]      = {RGB(0xB0, 0x20, 0x20), RGB(0xFF, 0x7B, 0x72)},
    [TC_NOTE]     = {RGB(0xFF, 0xF4, 0xD6), RGB(0x3E, 0x36, 0x20)},        /* an amber notice and its text */
    [TC_NOTE_TEXT] = {RGB(0x6A, 0x4A, 0x00), RGB(0xF0, 0xCF, 0x80)},
    [TC_BADGE]    = {RGB(0xFF, 0xEC, 0xB8), RGB(0x55, 0x47, 0x1C)},
    [TC_CHIP]     = {RGB(0xE3, 0xEE, 0xFB), RGB(0x2A, 0x3B, 0x52)},
    [TC_CHIP_LINE] = {RGB(0x9A, 0xB4, 0xD8), RGB(0x4A, 0x66, 0x90)},
    [TC_ROW_LINE] = {RGB(0xE4, 0xE4, 0xE4), RGB(0x38, 0x38, 0x38)},
    [TC_OK_BG]    = {RGB(0xD9, 0xF2, 0xD9), RGB(0x1F, 0x3A, 0x22)},        /* the verifier's banner: pass, unverified, fail */
    [TC_OK_TEXT]  = {RGB(0x10, 0x60, 0x10), RGB(0x8F, 0xE0, 0x8F)},
    [TC_AMBER_BG] = {RGB(0xFF, 0xEE, 0xC2), RGB(0x40, 0x36, 0x16)},
    [TC_AMBER_TEXT] = {RGB(0x6A, 0x4A, 0x00), RGB(0xF0, 0xCF, 0x80)},
    [TC_FAIL_BG]  = {RGB(0xF8, 0xD4, 0xD4), RGB(0x4A, 0x20, 0x20)},
    [TC_FAIL_TEXT] = {RGB(0x9A, 0x10, 0x10), RGB(0xFF, 0x9B, 0x93)},
    [TC_LINK]     = {RGB(0x1F, 0x4E, 0x9A), RGB(0x7F, 0xB2, 0xFF)},
    [TC_STAR]     = {RGB(0xC8, 0x92, 0x00), RGB(0xE0, 0xA8, 0x20)},
    [TC_STRIP]    = {RGB(0xFF, 0xFF, 0xF4), RGB(0x34, 0x34, 0x2A)},        /* the strip under the text being edited */
};

int th_dark(void) { return g_dark; }
COLORREF th(int id) { return id >= 0 && id < TC__COUNT ? k_pal[id][g_dark] : RGB(0xFF, 0x00, 0xFF); }

HBRUSH th_brush(int id)                                                      /* a brush that lives as long as the program: never delete it */
{
    if (id < 0 || id >= TC__COUNT) return NULL;
    if (!g_brush[id]) g_brush[id] = CreateSolidBrush(th(id));
    return g_brush[id];
}

/* "system" reads Windows' own choice for applications; the self-test never does. */
static int system_is_dark(void)
{
    DWORD v = 1, n = sizeof v;
    if (st_active()) return 0;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme", RRF_RT_REG_DWORD, NULL, &v, &n) != ERROR_SUCCESS) return 0;
    return v == 0;
}

void th_init(const char *setting)
{
    int i;
    for (i = 0; i < TC__COUNT; i++) if (g_brush[i]) { DeleteObject(g_brush[i]); g_brush[i] = NULL; }
    g_dark = setting && !strcmp(setting, "dark") ? 1 : setting && !strcmp(setting, "light") ? 0 : system_is_dark();
}

/* A top-level window: the title bar follows the palette. */
void th_window(HWND h)
{
    BOOL on = g_dark ? TRUE : FALSE;
    if (h) DwmSetWindowAttribute(h, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &on, sizeof on);
}

/* A standard control: Windows draws it dark where it knows how (buttons, check boxes, edit boxes, scroll bars, list views); a light palette leaves it alone. */
void th_control(HWND h, int kind)
{
    if (!h || !g_dark) return;
    SetWindowTheme(h, kind == 1 ? L"DarkMode_CFD" : L"DarkMode_Explorer", NULL);        /* kind 1: a combo box */
}

static BOOL CALLBACK th_child(HWND c, LPARAM lp)
{
    wchar_t cls[32] = L"";
    GetClassNameW(c, cls, 32);
    (void)lp;
    if (!_wcsicmp(cls, L"ComboBox")) th_control(c, 1);
    else if (!_wcsicmp(cls, L"Edit") || !_wcsicmp(cls, L"Button") || !_wcsicmp(cls, L"ListBox") || !_wcsicmp(cls, L"SysTabControl32") || !_wcsicmp(cls, L"msctls_trackbar32")) th_control(c, 0);
    return TRUE;
}

void th_controls(HWND parent) { if (g_dark && parent) EnumChildWindows(parent, th_child, 0); }

/* The answer of a window procedure to WM_CTLCOLOR*: the colours of the palette for a dialog. Returns the brush. */
LRESULT th_ctlcolor(HDC dc, int field)
{
    SetTextColor(dc, th(TC_TEXT));
    SetBkColor(dc, th(field ? TC_FIELD : TC_BG));
    if (!field) SetBkMode(dc, TRANSPARENT);
    return (LRESULT)th_brush(field ? TC_FIELD : TC_BG);
}
