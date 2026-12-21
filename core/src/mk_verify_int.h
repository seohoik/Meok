/* mk_verify_int.h: what the parts of the verifier share (mk_verify.c, mk_verify_np.c, mk_verify_pix.c, mk_verify_raw.c). Internal. */
#ifndef MK_VERIFY_INT_H
#define MK_VERIFY_INT_H

#include "mk_priv.h"
#include "mk_verify.h"

enum { V1, V2, V3, V4, V5, V6, V7, V8, V9, V10, NV };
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
/* the tolerant find of V2 on a plain UTF-8 string: matches of every target (at most max) */
int  vk_find_in_utf8(const vctx *v, const char *utf8, vhit *out, int max);
int  vk_kept_text_matches(const vctx *v, int target, const char *kept_text);
int  vk_target_is_global(const vctx *v, int target);
int  vk_is_digits_target(const vctx *v, int target);

/* the place of an object, from what points to it: "annotation on page 3", "tiling pattern on page 1" ... (English and Korean); the page (0-based) or -1 */
void vk_object_place(vctx *v, int num, char *en, size_t cen, char *ko, size_t cko, int *page);
int  vk_object_plain(vctx *v, int num);   /* an attachment, XMP or XFA stream: plain text that no page paints */
void *vk_cache_get(vctx *v);
void  vk_cache_set(vctx *v, void *p);
void  vk_roles_free(void *p);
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

#endif
