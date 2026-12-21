/* mk_ocr.h: internal declarations of the OCR module (design 5.4.5, WP-2.5). Not part of the public API (that is the WP-2.5 block of meok/core.h).
 * No MuPDF types here, so mk_text.c, mk_pii.c and the verifier can include it without mk_priv.h. */
#ifndef MK_OCR_H
#define MK_OCR_H

#include <stdint.h>

#include "mk_internal.h"

/* One word the engine recognised, in page points (the frame of mk_textpage quads: origin top left, y down, after /Rotate). `line` is the
 * engine's own line number; words of one line are in reading order. */
typedef struct mk_ocr_word {
    char *text; float x0, y0, x1, y1; int line;
    /* WP-2.5 rework: the characters as the PIXELS place them. nch is the number of characters that have a box (0: none, the index estimates them from width classes), cb their ink
     * slices in points (x0, y0, x1, y1 per character: the slice of the word between two valleys of the ink profile, the rows that hold ink in it), bsure the boundaries 0 to nch
     * (2: a clean gap with ink on both sides, 1: a valley that serifs or blur fill, 0: a guess that the index must widen). */
    int nch; float *cb; unsigned char *bsure;
} mk_ocr_word;
/* Deep copy of one word (text, boxes) into dst (which is overwritten); 0, or -1 when out of memory. Free the members of a word with mk_ocr_word_free (not the struct). */
int  mk_ocr_word_clone(mk_ocr_word *dst, const mk_ocr_word *src);
void mk_ocr_word_free(mk_ocr_word *w);
/* The width of a character relative to its neighbours (a Hangul syllable 1.0, a digit 0.56 ...): the prior of the segmentation and the estimate of the index (mk_text.c). */
float mk_ocr_width_class(uint32_t cp);
/* Words of one line that together are exactly the shape of a telephone number or of a 주민등록번호, none of them a shape alone, are joined (mk_text.c); the result is a new
 * array of deep copies (free each with mk_ocr_word_free, then the array). Words that already have character boxes are copied as they are. NULL when out of memory. */
mk_ocr_word *mk_ocr_join_numbers(const mk_ocr_word *w, int n, int *nout);
/* The ink boxes (points) of the characters of the cached page whose centre lies inside the AABB of any of the nq quads and whose two boundaries were placed by the pixels (a valley, not a guess: a guess gets a wide margin instead); *out is malloc'd, 4 floats a box. The count, -1 when out of memory. */
int  mk_ocr_char_boxes(mk_session *s, int page, const mk_quad *q, int nq, float **out);

/* mk_text.c: the index of a page from recognised words. Every character carries MK_CH_OCR | MK_CH_INVISIBLE, so hits found in it are flagged
 * invisible_text and from_image, and the page keeps the image_cover it was given (a recognised page is still a scanned page, 5.4.5). The engine gives a box per
 * word, not per character. Where the word has character boxes from the pixels (nch, mk_ocr.c) every character takes its ink slice, grown by 15 % of the line height above, below
 * and at the ends of the word, and by 4 % of it into a neighbour across a sure valley and by 30 % across a guess. A word without them shares its width by width classes and every
 * boundary counts as a guess. A match that is part of a word therefore covers the ink of its own characters and no more than a sliver of the next one. NULL when out of memory. */
mk_textpage *mk_text_from_ocr(const mk_ocr_word *w, int n, int page, float pw, float ph, float image_cover);

/* mk_ocr.c: the OCR index of a page, if mk_ocr_page() made one for this state of the document (a mutation makes it stale): a new mk_textpage the
 * caller frees with mk_text_free(), or NULL. `real` is the page's own index (its image_cover and size are kept). */
mk_textpage *mk_ocr_cached_text(mk_session *s, int page, const mk_textpage *real);
/* Frees the session's cache (mk_close). */
void mk_ocr_cache_free(mk_session *s);
/* The recognised words of a cached page, in page points (the cache's own array, valid until the document changes); the count, 0 when the page is not cached. */
int  mk_ocr_words(mk_session *s, int page, const mk_ocr_word **w);

/* For a caller that has a list of pages (the CLI's --ocr, the shell's scan): reads each page's own index, and for every page that is a scan (SCANNED_PAGE) runs mk_ocr_page().
 * pages: 0-based, NULL = every page. `report` (an open JSON array, may be NULL) receives one object per page that was recognised (page 1-based, lang, dpi, words, lines, chars,
 * ms_render, ms_ocr, cached); `warn` (an open JSON array, may be NULL) receives {"code":"OCR_UNAVAILABLE" | "OCR_NO_LANGUAGE" | "OCR_FAILED", "page", "message"} for a page that could not
 * be, and the SCANNED_PAGE warning of that page stays as it was. Returns the number of pages recognised, or -1 when out of memory or cancelled. */
int  mk_ocr_prepare_scanned(mk_session *s, const int *pages, int n, const mk_ocr_opts *o, mk_json_out *report, mk_json_out *warn, mk_progress *p);

/* Test hook (selftest suite "ocr"): puts words into the session's cache as if the engine had read the page, so the index, the scan and the stale rule can be tested on a PC that has
 * no recogniser. The words are copied; 0, or -1 when out of memory. */
int  mk_ocr_test_put(mk_session *s, int page, const mk_ocr_word *w, int n);

#endif /* MK_OCR_H */
