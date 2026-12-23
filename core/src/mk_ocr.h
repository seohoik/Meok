/* mk_ocr.h: internal declarations of the OCR module (design 5.4.5, WP-2.5). Not part of the public API (that is the WP-2.5 block of meok/core.h).
 * No MuPDF types here, so mk_text.c, mk_pii.c and the verifier can include it without mk_priv.h. */
#ifndef MK_OCR_H
#define MK_OCR_H

#include <stdint.h>

#include "mk_internal.h"

/* One word the engine recognised, in points (origin top left, y down, after /Rotate; of the levelled page, see mk_ocr_map). `line` is the
 * number of its line in the reading; words of one line are in reading order. */
typedef struct mk_ocr_word {
    char *text; float x0, y0, x1, y1; int line;
    /* WP-2.5 rework: the characters as the PIXELS place them. nch is the number of characters that have a box (0: none, the index estimates them from width classes), cb their ink
     * slices in points (x0, y0, x1, y1 per character: the slice of the word between two valleys of the ink profile, the rows that hold ink in it), bsure the boundaries 0 to nch
     * (2: a clean gap with ink on both sides, 1: a valley that serifs or blur fill, 0: a guess that the index must widen). */
    int nch; float *cb; unsigned char *bsure;
} mk_ocr_word;
/* 1.1: the readings of a page. They stand side by side: the built-in engine's, its second one for lines that red ink touches, that of Windows' engine, and those of larger print, from the
 * picture in half, a quarter and an eighth of its size (MK_OCR_LARGE and the two after it). Two words for one place never share an index. A search looks at each. */
enum { MK_OCR_RED = 1, MK_OCR_WIN = 2, MK_OCR_LARGE = 3, MK_OCR_READS = 6 };
/* The words of a reading are points of the LEVELLED page: turned upright and freed of its tilt, as they were read. x' = a x + c y + e, y' = b x + d y + f is the place on the page itself. */
typedef struct { float a, b, c, d, e, f; } mk_ocr_map;
/* Deep copy of one word (text, boxes) into dst (which is overwritten); 0, or -1 when out of memory. Free the members of a word with mk_ocr_word_free (not the struct). */
int  mk_ocr_word_clone(mk_ocr_word *dst, const mk_ocr_word *src);
void mk_ocr_word_free(mk_ocr_word *w);
/* The width of a character relative to its neighbours (a Hangul syllable 1.0, a digit 0.56 ...): the prior of the segmentation and the estimate of the index (mk_text.c). */
float mk_ocr_width_class(uint32_t cp);
/* Words of one line that together are exactly the shape of a telephone number or of a 주민등록번호, none of them a shape alone, are joined (mk_text.c); the result is a new
 * array of deep copies (free each with mk_ocr_word_free, then the array). Words that already have character boxes are copied as they are. NULL when out of memory. */
mk_ocr_word *mk_ocr_join_numbers(const mk_ocr_word *w, int n, int *nout);
/* The ink boxes (points of the page) of the characters of the cached page whose centre lies inside the AABB of any of the nq quads and whose two boundaries were placed by the pixels (a valley,
 * not a guess: a guess gets a wide margin instead); *out is malloc'd, 4 floats a box. 1.1: of the first reading whose characters there are those of `text` (what the mark names; digits and
 * letters count), so that a reading that saw something else in that place has no say; with text NULL or read by none, of the first reading that has any. The count, -1 when out of memory. */
int  mk_ocr_char_boxes(mk_session *s, int page, const mk_quad *q, int nq, const char *text, float **out);

/* mk_text.c: the index of a page from recognised words. Every character carries MK_CH_OCR | MK_CH_INVISIBLE, so hits found in it are flagged
 * invisible_text and from_image, and the page keeps the image_cover it was given (a recognised page is still a scanned page, 5.4.5). The engine gives a box per
 * word, not per character. Where the word has character boxes from the pixels (nch, mk_ocr.c) every character takes its ink slice, grown by 15 % of the line height above, below
 * and at the ends of the word, and by 4 % of it into a neighbour across a sure valley and by 30 % across a guess. A word without them shares its width by width classes and every
 * boundary counts as a guess. A match that is part of a word therefore covers the ink of its own characters and no more than a sliver of the next one. NULL when out of memory.
 * 1.1: rows, columns and reading order are found in the levelled page (lw x lh); map (NULL: the same) then puts the quads and the rows where they are on the page (pw x ph). Only the origins
 * of the characters stay in the levelled page: the name matcher lines a cell up with the label above it by them. */
mk_textpage *mk_text_from_ocr(const mk_ocr_word *w, int n, int page, const mk_ocr_map *map, float lw, float lh, float pw, float ph, float image_cover);

/* mk_ocr.c: the index of reading k (0 to MK_OCR_READS - 1) of a page, if the page was read and still shows what it showed then (mk_ocr.c, page_print), and that reading has words: a new
 * mk_textpage the caller frees with mk_text_free(), or NULL. `real` is the page's own index (its image_cover and size are kept). *bad (may be NULL) becomes 1 when
 * memory ran out: NULL then does not mean that nothing was read. */
mk_textpage *mk_ocr_cached_text(mk_session *s, int page, int k, const mk_textpage *real, int *bad);
/* 1.1: a typed page with pictures on it (mk_textpage.picture, less than half of the page), read to the end, and no words in the pictures. The search of such a page takes from the readings only
 * the words that lie in its pictures: the rest is text that the page's own index has without a misreading. */
int  mk_ocr_no_text(mk_session *s, int page);
/* 1 when some page was read since the document was opened (or since mk_ocr_forget), also when it has changed since: marks may come from it, so the verifier reads the pictures too (V10). */
int  mk_ocr_used(mk_session *s);
/* Frees the session's cache (mk_close). */
void mk_ocr_cache_free(mk_session *s);
/* Reads the pages of the list (0-based) that have no index yet, whatever is on them (the verifier). 0, or -1 when stopped or out of memory; a page that could not be read has no index then. */
int  mk_ocr_read_pages(mk_session *s, const int *pages, int n, const mk_ocr_opts *o, mk_progress *p, mk_ocr_batch_info *info);
/* The members of a JSON object that describe how a page was read. */
void mk_ocr_stats_json(mk_json_out *j, const mk_ocr_stats *st);
/* The words of reading k of a cached page (the cache's own array, valid until the document changes) and the map that puts them on the page; the count, 0 when there are none. */
int  mk_ocr_words(mk_session *s, int page, int k, const mk_ocr_word **w, mk_ocr_map *map);
/* The upright box on the page around a box of the levelled page. */
void mk_ocr_box(const mk_ocr_map *m, float x0, float y0, float x1, float y1, float out[4]);

/* The CLI's --ocr: every page of the list (0-based, NULL = the whole document) that is a scan or mostly a picture is read, several at a time (mk_ocr_batch). `report` (an open JSON array, may
 * be NULL) receives one object per page that was read (page 1-based, engines, lang, dpi, words, lines, chars, unsure, partial, angle, turn, ms_render, ms_ocr); `warn` (an open JSON array, may be
 * NULL) receives {"code":"OCR_UNAVAILABLE" | "OCR_NO_LANGUAGE" | "OCR_FAILED", "page", "message"} for a page that could not
 * be, and the SCANNED_PAGE warning of that page stays as it was. Returns the number of pages read, or -1 when out of memory or cancelled. */
int  mk_ocr_prepare_scanned(mk_session *s, const int *pages, int n, const mk_ocr_opts *o, mk_json_out *report, mk_json_out *warn, mk_progress *p);

/* Test hook (selftest suite "ocr"): puts words into the session's cache as if the engine had read the page, so the index, the scan and the stale rule can be tested on a PC that has
 * no recogniser. The words are copied; 0, or -1 when out of memory. */
int  mk_ocr_test_put(mk_session *s, int page, int k, const mk_ocr_map *map, const mk_ocr_word *w, int n);

#endif /* MK_OCR_H */
