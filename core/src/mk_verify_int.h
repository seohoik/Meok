/* mk_verify_int.h: what the parts of the verifier share (mk_verify.c, mk_verify_np.c, mk_verify_pix.c, mk_verify_raw.c, mk_verify_loose.c). Internal. */
#ifndef MK_VERIFY_INT_H
#define MK_VERIFY_INT_H

#include "mk_priv.h"
#include "mk_text.h"
#include "mk_verify.h"

enum { V1, V2, V3, V4, V5, V6, V7, V8, V9, V10, V11, NV };
enum { SEV_INFO, SEV_WARN, SEV_FAIL };

typedef struct vctx vctx;
typedef struct { int target, b, e; } vhit;

/* findings: kept = 1 for an occurrence that lies in a kept-by-choice entry (counted, not a failure) */
void vk_add(vctx *v, int chk, int sev, int page, int object, int target, int kept, const char *where, const char *en, const char *ko);
void vk_found(vctx *v, int chk, int page, int object, int target, int kept, const char *where, const char *where_ko, const char *extra_en);
void vk_ran(vctx *v, int chk);
void vk_cannot(vctx *v, int chk, const char *why);
void vk_note(vctx *v, int chk, const char *s);
mk_session *vk_session(vctx *v);
const unsigned char *vk_image(const vctx *v, size_t *n);
const mk_vopts *vk_opts(const vctx *v);
const mk_verify_plan *vk_plan(const vctx *v);
int  vk_ntargets(const vctx *v);
const char *vk_target(const vctx *v, int i);
/* the tolerant find of V2 on a plain UTF-8 string: every match of every target (malloc'd; NULL with *n 0 when there is none, with *n -1 when out of memory). 1.0.1: a cut at 16 or 64 could end
 * the list with entries that were kept by choice, before one that was not */
vhit *vk_find_in_utf8(const vctx *v, const char *utf8, int *n);
int  vk_kept_text_matches(const vctx *v, int target, const char *kept_text);
int  vk_target_is_global(const vctx *v, int target);
int  vk_target_is_half(const vctx *v, int target);                                        /* 1.1: the back half of a resident registration number: it stands by itself or ends the whole number */
int  vk_is_digits_target(const vctx *v, int target);

/* the place of an object, from what points to it: "annotation on page 3", "tiling pattern on page 1" ... (English and Korean); the page (0-based) or -1 */
void vk_object_place(vctx *v, int num, char *en, size_t cen, char *ko, size_t cko, int *page);
int  vk_object_plain(vctx *v, int num);   /* an attachment, XMP or XFA stream: plain text that no page paints */
size_t vk_object_pixels(vctx *v, int num, int inflated);      /* 1.1: the bytes of the pixels of a picture that a page uses, 0 for anything else */
void *vk_cache_get(vctx *v);
void  vk_cache_set(vctx *v, void *p);
void  vk_roles_free(void *p);
int  vk_object_syntax(vctx *v, int num);  /* 1.1: VK_SYNTAX_CONTENT for a stream of drawing operators, VK_SYNTAX_CMAP for a character map, else 0 */

/* mk_verify_names.c (1.1): the words of the PDF format, which are in every file and say nothing about a document */
enum { VK_SYNTAX_NONE, VK_SYNTAX_FILE, VK_SYNTAX_CONTENT, VK_SYNTAX_CMAP };
typedef struct { size_t at; int lost, head; } vk_lex;                                    /* how far the syntax of a buffer was read; head: the buffer is the beginning of the file */
int  vk_format_name(fz_context *ctx, const char *name);
int  vk_standard_font(const char *name);
int  vk_own_key(fz_context *ctx, pdf_document *doc, int num, const char *path, const char *key, unsigned char **own);      /* *own: a table that the first call makes; the caller frees it */
int  vk_own_value(const char *path, const char *name);
int  vk_format_bytes(fz_context *ctx, vk_lex *x, const unsigned char *b, size_t n, size_t i, size_t len, int syntax);      /* do the bytes [i, i + len) of b lie inside such a word? Asked in ascending order of i */
void vk_nonpage(vctx *v);           /* mk_verify_np.c: V3 */
void vk_cleanup(vctx *v);           /* mk_verify_np.c: V7, the items of 5.4.4 */
void vk_revisions(vctx *v);         /* mk_verify_raw.c: V7, one revision */
void vk_raw(vctx *v);               /* mk_verify_raw.c: V8 */
/* The entry of V8 (WP-3.2, C119; WP-3.5 had a writable function pointer here). The images carry mk_selftest_none.c's, which is vk_raw; meokdev.dll links mk_test_v8.c's before the
 * library, which runs the earlier scan instead of vk_raw while a test asks for it. Same arrangement as `selftest` (C103): no pointer that can be written in a shipped image. */
void mk_verify_raw_entry(vctx *v);
void vk_undrawn(vctx *v);           /* mk_verify_form.c: V2 for forms and appearance streams that no page draws */
int  vk_replay_page(vctx *v, int page);   /* mk_verify_pix.c: V4 and V5 of one page */
void vk_shared(vctx *v);            /* mk_verify_pix.c: V6 */

/* mk_verify_loose.c: V11 (1.0.1), the second, looser search for numbers that the first one did not list. digits: as a report never shows them; b, e: the range in the stream;
 * weak: only white space or nothing between the halves of a resident number, so it stands on its check digit */
typedef struct { int type, b, e, weak; char digits[20]; } vloose;
typedef struct { int found, pages, blind; struct vloose_seen *seen; } vloose_state;      /* found: all of them, also those that the report does not list; blind: pages that are a picture */
int  vk_loose_find(const uint32_t *lc, int n, unsigned types, vloose *out, int max);      /* weak ones only where they are more than chance: see mk_verify_loose.c */
vloose_state *vk_loose_new(void);
void vk_loose_free(vloose_state *z);
void vk_loose_page(vctx *v, vloose_state *z, int page, const mk_textpage *t, int alt);
void vk_loose_text(vctx *v, vloose_state *z, const char *utf8, int object, int page, const char *where, const char *where_ko);
vloose_state *vk_loose(const vctx *v);                                                    /* NULL when the plan does not ask for V11 */
int  vk_place_excused(const vctx *v, int page, const mk_textpage *t, int b, int e);       /* the characters [b, e) of the stream lie in a kept entry, or a mark lies between two of them */

#endif
