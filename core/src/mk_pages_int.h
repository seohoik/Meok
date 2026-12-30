/* mk_pages_int.h: what mk_pages.c shares with mk_pages_gone.c (what a removed page leaves behind) and mk_pages_graft.c (what a page of another file brings along). 1.1. */
#ifndef MK_PAGES_INT_H
#define MK_PAGES_INT_H

#include "mk_priv.h"

/* A set of object numbers below len. An object that was made after the set has a higher number and is in no such set. */
typedef struct { unsigned char *bits; int len; } mk_numset;
void mk_numset_init(fz_context *ctx, mk_numset *s, int len);
void mk_numset_drop(fz_context *ctx, mk_numset *s);
int  mk_numset_has(fz_context *ctx, const mk_numset *s, pdf_obj *o);
void mk_numset_add(fz_context *ctx, mk_numset *s, pdf_obj *o);

/* ---- mk_pages_gone.c: the pages that leave the document, and what belongs to them alone */
typedef struct {
    pdf_document *pdf;
    int           xlen;                     /* the objects that the document had before the operation */
    int           npages, ngone;
    int           struct_gone;              /* the structure tree goes too: only a pure reorder keeps it */
    pdf_obj     **page;                     /* the pages before the operation (borrowed) */
    unsigned char *stays;                   /* of each of them: is it in the result? */
    mk_numset     gone;                     /* pages that go, with their content, comments and fields, and the elements of a structure tree that goes */
    pdf_obj      *key_pa, *key_open;        /* names that the engine has no constant for */
    mk_numset     judged, dead;             /* actions that were looked at, and those of them that lead to a page that goes */
} mk_gone;

void mk_gone_begin(fz_context *ctx, mk_gone *g, pdf_document *pdf, pdf_obj **page, const int *first_dst, int npages, int struct_gone);
void mk_gone_drop(fz_context *ctx, mk_gone *g);
void mk_gone_actions(fz_context *ctx, mk_gone *g);                                                         /* before the pages are rearranged, after the form was pruned */
void mk_gone_resources(fz_context *ctx, mk_gone *g, pdf_obj **pref, const unsigned char *partial, int n);  /* after it */
int  mk_gone_cut(fz_context *ctx, mk_gone *g, const mk_numset *alive);                                     /* last of all; returns how many references it had to cut */

/* ---- mk_pages_graft.c: what a page of another file brings along */
void     mk_append_page(fz_context *ctx, pdf_document *pdf, pdf_obj *ref);
pdf_obj *mk_graft_page(fz_context *ctx, pdf_graft_map *map, pdf_document *dst, pdf_document *src, int page);
void     mk_bake_source(fz_context *ctx, pdf_document *pdf);             /* mk_before_bake: mk_priv.h */
void     mk_graft_comments(fz_context *ctx, pdf_graft_map *map, pdf_document *dst, pdf_obj *newpage, pdf_document *src, int sp, int again);
void     mk_graft_layers(fz_context *ctx, pdf_graft_map *map, pdf_document *dst, pdf_document *src);

#endif
