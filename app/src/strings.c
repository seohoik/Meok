/* strings.c: the two string arrays (design 6.8, appendix D) and the language switch. The arrays are the files strings_ko.h and
 * strings_en.h, indexed by the enum of strings.h; the static assertion fails the build if they differ in length. */
#include <wchar.h>

#include "strings.h"

static const wchar_t *const k_ko[] = {
#include "strings_ko.h"
};
static const wchar_t *const k_en[] = {
#include "strings_en.h"
};
_Static_assert(sizeof k_ko / sizeof k_ko[0] == US__COUNT && sizeof k_en / sizeof k_en[0] == US__COUNT, "string tables differ in length");

static int g_ko;

void ui_set_lang(int korean) { g_ko = korean != 0; }
int ui_is_ko(void) { return g_ko; }
const wchar_t *ui_ko(int id) { return id >= 0 && id < US__COUNT && k_ko[id] ? k_ko[id] : L""; }
const wchar_t *ui_en(int id) { return id >= 0 && id < US__COUNT && k_en[id] ? k_en[id] : ui_ko(id); }
const wchar_t *ui_w(int id) { return g_ko ? ui_ko(id) : ui_en(id); }

int ui_strings_missing(void)
{
    int i, n = 0;
    for (i = 1; i < US__COUNT; i++) if (!k_ko[i] || !k_en[i]) n++;
    return n;
}
