/* mk_fonts.h: internal declarations of the system-font loader (design 5.1, WP-1.2).
 * No MuPDF types here, so mk_priv.h can include it before the session structure and mk_os_fonts.c can include it
 * without MuPDF. The public pieces (mk_fonts_report, mk_fonts_unavailable, mk_fonts_require) are in meok/core.h. */
#ifndef MK_FONTS_H
#define MK_FONTS_H

#include <stddef.h>
#include "mk_internal.h"

#define MK_FONT_KEY_MAX 64

struct fz_context;
struct mk_diag;

/* What the loader hooks record for one session. A member of mk_diag; the hooks reach it through fz_user_context(), which
 * mk_new_context() points at the session's mk_diag, and render-thread clones of the context inherit that pointer. The
 * counters change from any thread (__atomic builtins); they only grow. */
typedef struct mk_fontnotes {
    int  disabled;              /* the contexts of this session were created under the test switch (no system fonts at all) */
    int  cjk_requests;          /* MuPDF asked for a CJK font, or a Hangul/Han/kana fallback */
    int  cjk_failed;            /* ... and the loader could not supply one: text in such a font is invisible to MuPDF */
    int  sys_requests;          /* other requests (non-embedded Latin fonts) */
    int  sys_served;            /* ... served from a system font file */
    char first_failure[200];    /* why the first CJK request failed, "" if none did */
} mk_fontnotes;

/* ------------------------------------------------------------------ OS shim for font files (mk_os_fonts.c) */
/* Read-only view of a whole file (CreateFileMapping + MapViewOfFile). The file and mapping handles are closed at once;
 * the view stays valid until mk_os_unmap(). 0, or -1 if the file cannot be opened, is empty or is above 512 MB. */
int         mk_os_map_file(const char *path_utf8, const unsigned char **data, size_t *len);
void        mk_os_unmap(const unsigned char *data);
/* %WINDIR%\Fonts and %LOCALAPPDATA%\Microsoft\Windows\Fonts, UTF-8, no trailing backslash; "" when unknown. */
void        mk_os_font_dirs(char *sys, size_t cap_sys, char *user, size_t cap_user);
/* Calls fn(user, file name) for every file (not folder) in dir; fn returns 0 to stop. Returns 0, or -1 if dir is unreadable. */
typedef int (*mk_os_dir_fn)(void *user, const char *name_utf8);
int         mk_os_list_dir(const char *dir_utf8, mk_os_dir_fn fn, void *user);
/* Process memory: PrivateUsage (committed private bytes) and working set. 0, or -1. */
typedef struct { unsigned long long private_bytes, working_set; } mk_memcounters;
int         mk_os_memory(mk_memcounters *m);
/* One process-wide lock for the font index and the mapping cache (not recursive). */
void        mk_os_font_lock(void);
void        mk_os_font_unlock(void);

/* ------------------------------------------------------------------ names and the index (mk_fonts.c) */
/* design 5.1 key: lower case, no space - _ ,; a six-letter subset prefix and trailing style words removed. */
void        mk_font_key(const char *name_utf8, char *out, size_t cap);

typedef struct {                /* one face as the index (or the fast table) knows it */
    char     path[1024];        /* UTF-8, absolute */
    char     file[96];          /* file name only */
    int      face;              /* index inside a .ttc, else 0 */
    int      weight, italic;    /* OS/2 usWeightClass and the italic bit */
    unsigned fstype;            /* OS/2 fsType (8 = editable embedding) */
    char     family[64];        /* English family name when known, else "" */
    int      user_dir;          /* 1 when the file is in the per-user fonts folder */
    const char *step;           /* how it was found: "fast", "alias", "index", "ordering", "symbols" */
} mk_fontsel;

/* A face found while scanning the table directory of a font file (mk_fonts_sfnt_scan). */
typedef struct { char keys[6][MK_FONT_KEY_MAX]; int nkeys; char family[64]; int face, weight, italic; unsigned fstype, codepages; } mk_fontface;
int         mk_fonts_sfnt_scan(const unsigned char *d, size_t n, mk_fontface *out, int max);   /* faces found; reads only the directory, name, OS/2, head */

/* Resolution as the hooks do it. ordering < 0: the load_sys path (Latin and others); otherwise FZ_ADOBE_* and the CJK path.
 * force_index skips the fast table and the aliases (diagnostics and tests). 1 if a face was chosen. */
int         mk_fonts_resolve(const char *name, int bold, int italic, int ordering, int serif, int exact_metrics, int force_index, mk_fontsel *out);
/* The mapping of a font file, made once per process and kept (design 5.1); NULL if the file cannot be mapped. */
const unsigned char *mk_fonts_map(const char *path_utf8, size_t *len);
/* Which mapped font file contains this address (a fz_font buffer)? 1 and the path, 0 otherwise. */
int         mk_fonts_owner(const void *p, char *path, size_t cap, size_t *file_len);
/* "loader" object of the font report: mode, counters, mapped files, index state. */
void        mk_fonts_loader_json(const mk_fontnotes *n, mk_json_out *j);

/* Hooks into a MuPDF context (called by mk_new_context). */
void        mk_fonts_install(struct fz_context *ctx, struct mk_diag *diag);
/* Test switch (CLI --test-no-font-loader, handled in mk_cli_dispatch): contexts created while it is on get hooks that supply
 * nothing and record every CJK request as failed, which is the situation of design 5.1 run A. Process-global, off by default;
 * the shell never sets it. */
void        mk_fonts_test_no_loader(int on);

/* In-process tests only (mk_test_fonts.c; no CLI option, no environment variable): point the loader at other folders, or back at the
 * real ones (NULL, NULL). Forgets the index; the mapping cache stays (it is keyed by path). */
void        mk_fonts_test_dirs(const char *sys_dir_or_null, const char *user_dir_or_null);

/* Diagnostic for `fonts --probe-font`: maps FILE (a name inside the Windows fonts folder, or a path) and measures private
 * bytes around mapping, FreeType face creation, touching every page and a control that reads the same file into the heap. */
int         mk_fonts_probe_mapped(const char *file, int face, mk_json_out *j, char *err, size_t errcap);

/* CLI: the exit-3 document for a session whose CJK font requests failed (mk_cmd_fonts.c). A text or PII command calls
 *   if (mk_fonts_require(s) != MK_OK) return mk_cli_fail_font_loader(cli, s);
 * after it has read the pages. */
int         mk_cli_fail_font_loader(mk_cli *cli, mk_session *s);

#endif /* MK_FONTS_H */
