/* org.h: the organiser's plan (org_plan.c) as organiser.c uses it. No window code here: the plan is a list of page references, a selection, a
 * caret, and an undo stack of snapshots, exactly the state of design 5.10 ("every page command is expressed as a new page list") and 6.6. */
#ifndef MK_ORG_H
#define MK_ORG_H

#include <stddef.h>
#include <wchar.h>

typedef struct {
    int           src;            /* 0 = the document; 1.. = a file added in this window (the number mk_pages_attach gave) */
    int           page;           /* 0-based page of that source */
    int           rot;            /* degrees added to the page's own rotation: 0, 90, 180, 270 */
    int           blank;          /* an empty page of w x h points (src and page are ignored) */
    float         w, h;           /* the page's size in points before rot is applied */
    unsigned char sel;            /* selected */
    unsigned char removed;        /* dimmed with a cross until save */
} OEnt;

typedef struct { OEnt *e; int n, cap, caret, anchor, focus; } OPlan;           /* caret: where a paste goes when nothing is selected; anchor, focus: Shift+click and arrows */
typedef struct { OEnt *e; int n, caret, anchor, focus; char title[32]; } OSnap;
typedef struct { OSnap *u; int nu, capu; OSnap *r; int nr, capr; } OHist;     /* undo and redo stacks */
typedef struct { OEnt *e; int n; } OClip;

#define OH_MAX 100                                                            /* undo steps kept; the oldest goes first */

void  op_free(OPlan *p);
int   op_reset(OPlan *p, int n, const float *wh);                               /* n pages of the document itself, wh: n pairs of width and height or NULL (A4) */
int   op_identity(const OPlan *p, int n_doc);                                   /* every page of the document once, in order, not turned, not removed */
int   op_nsel(const OPlan *p);
int   op_nremoved(const OPlan *p);
int   op_kept(const OPlan *p);
void  op_clear_sel(OPlan *p);
void  op_select_only(OPlan *p, int i);
void  op_select_range(OPlan *p, int a, int b, int keep);                        /* a..b (either order); keep: leave the others as they are */
void  op_select_all(OPlan *p);
int   op_parse_range(const wchar_t *text, int n, unsigned char *mask, int *bad_at);   /* "2, 5-7, 13-" -> mask[0..n); pages selected, or -1 (bad_at: index in text) */

/* history: begin() copies the plan before an action; commit() keeps the copy as one undo step when the entries changed, else drops it */
OSnap *oh_begin(const OPlan *p);
void   oh_commit(OHist *h, OSnap *before, const OPlan *after, const char *title);
int    oh_undo(OHist *h, OPlan *p);                                              /* 1 when a step was undone */
int    oh_redo(OHist *h, OPlan *p);
void   oh_clear(OHist *h);
const char *oh_next_undo(const OHist *h);

/* actions: each returns 1 when the entries changed */
int   op_toggle_remove(OPlan *p);                                               /* every selected page removed, or all restored when they all were */
int   op_set_removed(OPlan *p, int i, int removed);
int   op_rotate(OPlan *p, int delta);
int   op_move(OPlan *p, int slot);                                              /* the selected pages, in order, go before the page now at `slot` (0..n) */
int   op_insert(OPlan *p, const OEnt *ents, int k, int pos);                    /* k entries at pos; they become the selection */
int   op_cut(OPlan *p, OClip *c);
void  op_copy(const OPlan *p, OClip *c);
int   op_paste(OPlan *p, const OClip *c);
int   op_insert_pos(const OPlan *p);                                            /* after the last selected page, else at the caret */
void  oc_free(OClip *c);

#endif
