/* bridge_ui.h: the SumatraPDF bridge, the print hand-off and the About box (bridge_ui.c, WP-4.1) */
#ifndef MK_BRIDGE_UI_H
#define MK_BRIDGE_UI_H

#include "app.h"

const char *bridge_sumatra_path(void);                    /* UTF-8 path of SumatraPDF.exe, "" when it is not found (kept until bridge_sumatra_reset) */
void        bridge_sumatra_reset(void);                   /* forget the search: the setting SumatraPath changed */
int         bridge_en_view(void);                         /* Ctrl+E: a document is open and SumatraPDF is found */
int         bridge_en_print(void);                        /* Ctrl+P: a document is open */
int         bridge_open_in_sumatra(const wchar_t *file, int page);       /* `SumatraPDF.exe "<file>" -page <n>`: 1 when it was started */
void        bridge_view_cmd(void);                        /* CMD_VIEW_SUMATRA */
void        bridge_print_cmd(void);                       /* CMD_PRINT */
void        bridge_settings_run(void);                    /* the settings dialog's button: put Meok's entry into SumatraPDF's settings */
void        bridge_about(void);                           /* CMD_ABOUT */
void        bridge_dump(mk_json_out *j);
int         bridge_selftest(char **t, int n, char *err, size_t cap);     /* 0 not mine, 1 done, -1 failed */

#endif
