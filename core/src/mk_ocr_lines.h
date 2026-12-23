/* mk_ocr_lines.h: where the lines of text are on a grey picture (1.1). Internal. No MuPDF and no engine in here, so it can be tested alone.
 *
 * Why it exists: the page analysis of the built-in engine leaves out whole columns of a table, and what it leaves out nobody hears about. Here every group of ink of the size of
 * letters becomes a line that is given to the engine, and the rules of a table are taken out first. */
#ifndef MK_OCR_LINES_H
#define MK_OCR_LINES_H

#ifdef __cplusplus
extern "C" {
#endif

typedef struct { int x0, y0, x1, y1; int size; } mk_ink_line;     /* pixels, x1 and y1 exclusive; size: the height of the tallest letters */

/* The tilt of the lines of text in degrees (positive: the text runs downwards to the right), 0 when there is no text to judge by. Limited to 6 degrees either way. *score, when not NULL,
 * says how clearly the picture has horizontal lines of text (the unevenness of the row sums): compare it with the score of the picture turned by 90 degrees. */
double mk_ink_tilt(const unsigned char *grey, int w, int h, int dpi, double *score);

/* A new picture of the same size, turned about its centre so that a tilt of `deg` becomes level; NULL when out of memory. */
unsigned char *mk_ink_level(const unsigned char *grey, int w, int h, double deg);

/* A new picture turned by a quarter turn clockwise `quarters` times (1 to 3); *nw, *nh its size. NULL when out of memory. */
unsigned char *mk_ink_turn(const unsigned char *grey, int w, int h, int quarters, int *nw, int *nh);

/* The lines of text of a level picture, in reading order. Rules (long thin lines) are painted over in `grey` itself. Returns the number of lines (at most max_lines; *left_out counts the
 * others), or -1 when out of memory; *out is malloc'd. */
int mk_ink_lines(unsigned char *grey, int w, int h, int dpi, int max_lines, mk_ink_line **out, int *left_out);

#ifdef __cplusplus
}
#endif
#endif
