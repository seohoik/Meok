/* mk_tess.h: the built-in recognition of text in pictures (1.1): Tesseract's line recogniser, linked into the program. Internal. The engine is C++; this is its only door, in C.
 *
 * A reader belongs to one thread at a time; several readers work side by side. It is given a grey picture and the lines of text on it (mk_ocr_lines.h finds them) and reads each line by itself:
 * the engine's own page analysis is not used, because it leaves out columns of tables without a word. */
#ifndef MK_TESS_H
#define MK_TESS_H

#include <stddef.h>

#include "mk_ocr_lines.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct mk_tess mk_tess;
typedef struct { char *text; float x0, y0, x1, y1; int line; float conf; } mk_tess_word;      /* pixels of the picture; line: the index of the line; conf: 0 to 100 */
typedef struct { mk_tess_word *w; int n, cap; int read, unsure; } mk_tess_words;              /* read: lines with a result; unsure: of these, how many the engine is not confident of */

/* The trained data in memory (it is copied). NULL on failure, and why says what. */
mk_tess *mk_tess_new(const void *data, size_t size, char *why, size_t cap);
void     mk_tess_free(mk_tess *t);

/* Reads the lines l[0 .. n) of a grey picture (8 bits a pixel, w bytes a row) and appends their words, in the order of the lines. *stop, when it becomes other than 0, ends the work after the word in
 * hand; so does the time limit. 0: done, 1: stopped, 2: given up, since line after line is nonsense and takes long (dirt, a photograph), -1: failed (why says what; the words read so far are kept). After a failure the reader is not used again. */
int      mk_tess_read(mk_tess *t, const unsigned char *grey, int w, int h, int dpi, const mk_ink_line *l, int n, const volatile long *stop, int limit_ms, mk_tess_words *out, char *why, size_t cap);
void     mk_tess_words_free(mk_tess_words *o);
const char *mk_tess_version(void);

#ifdef __cplusplus
}
#endif
#endif
