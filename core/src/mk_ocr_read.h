/* mk_ocr_read.h: from the picture of a page to its words (1.1). Internal to the module (mk_ocr.c, mk_ocr_read.c, mk_ocr_win.c). Nothing here touches a document: it runs on worker threads. */
#ifndef MK_OCR_READ_H
#define MK_OCR_READ_H

#include <stddef.h>

#include "mk_ocr.h"

/* The picture of a page: two of its colours, 8 bits a pixel. Red ink (a seal over a name) is as light as the paper in `red`, so what lies under it can be read; `green` holds it dark, for text
 * that is itself red; NULL when the page has no red ink. */
typedef struct { unsigned char *red, *green; int w, h, dpi; float zoom, ox, oy; } mk_ocr_pic;      /* a point of the page is (pixel + ox, oy) / zoom */
int  mk_ocr_pic_make(mk_ocr_pic *p, const unsigned char *bgra, int w, int h, int dpi, float zoom, float ox, float oy);      /* 0, or -1 when out of memory */
void mk_ocr_pic_free(mk_ocr_pic *p);

/* What was read. w[k]: the words of reading k (MK_OCR_READS), in points of the levelled page (mk_ocr_map turns them back). */
typedef struct {
    mk_ocr_word *w[MK_OCR_READS]; int n[MK_OCR_READS];
    mk_ocr_map map; float lw, lh;
    mk_ocr_stats st;
    char code[32], why[220];                                        /* when nothing could be read: OCR_FAILED, OCR_UNAVAILABLE, OCR_NO_LANGUAGE */
} mk_ocr_result;
void mk_ocr_result_free(mk_ocr_result *r);

/* One reader belongs to one thread; it keeps the built-in engine from page to page. */
typedef struct mk_ocr_reader { struct mk_tess *tess; char why[200]; int failed; } mk_ocr_reader;
void mk_ocr_reader_end(mk_ocr_reader *rd);
/* Reads the picture (it is used up: the planes are turned and levelled in place). MK_OK, MK_E_CANCELLED, or a failure with r->code and r->why. */
mk_status mk_ocr_read_pic(mk_ocr_reader *rd, mk_ocr_pic *p, const mk_ocr_opts *o, const volatile long *stop, mk_ocr_result *r);

/* mk_ocr_win.c: Windows.Media.Ocr, where the PC has it. One call at a time (it locks). mk_ocr_win_probe: 1 when it can be used. mk_ocr_win_read: the words of a grey picture in its pixels;
 * 0, or -1 with code and why. */
typedef struct { mk_ocr_word *w; int n, cap, nlines; double angle; int has_angle; } mk_ocr_wlist;
void mk_ocr_wlist_free(mk_ocr_wlist *l);
int  mk_ocr_win_probe(char *languages, size_t cap, int *maxdim, char *why, size_t whycap);
int  mk_ocr_win_read(const char *lang, const unsigned char *grey, int w, int h, const volatile long *stop, mk_ocr_wlist *out, char *used, size_t usedcap, char *code, size_t codecap, char *why, size_t whycap);

#endif /* MK_OCR_READ_H */
