/* mk_stamp.h: the parts of the stamp engine that need no MuPDF (design 5.11, WP-1.10): layout maths, page selection, token
 * expansion, Bates numbers. Pure functions, so the self-tests can pin every number (suite "stamp"). The page space of all
 * of them is the one of design 4.5: points, origin at the top-left of the visible page, y downward; angles are degrees,
 * positive = the text rises to the right as a person sees it. */
#ifndef MK_STAMP_H
#define MK_STAMP_H

#include <stddef.h>
#include "mk_internal.h"

#define MK_MM_TO_PT(mm)   ((mm) * 72.0f / 25.4f)

/* The page diagonal, atan2(height, width) in degrees (MK_ANGLE_DIAGONAL). */
float mk_stamp_diag_angle(float page_w, float page_h);
/* The extent of a w x h box turned by angle_deg. */
void  mk_stamp_rot_bbox(float w, float h, float angle_deg, float *bw, float *bh);
/* The font size at which a text w_em x h_em (per point of size) turned by angle_deg fills `frac` of the page in its
 * tighter direction (size 0 means frac = 0.8). */
float mk_stamp_fit_size(float w_em, float h_em, float angle_deg, float page_w, float page_h, float frac);
/* The centre of a bw x bh box placed at a 9-point anchor (0 top-left, 1 top-centre ... 8 bottom-right) with margins from the
 * page edge in points. A centre column or row ignores its margin. */
void  mk_stamp_anchor_centre(int anchor, float page_w, float page_h, float bw, float bh, float margin_x, float margin_y, float *cx, float *cy);
/* The baseline origin of a text line of width w (ascent asc above the baseline, desc below it, both positive) whose box is
 * centred on (cx, cy) and turned by angle_deg. Glyph k starts at origin + advance_k * (cos a, -sin a). */
void  mk_stamp_baseline_origin(float cx, float cy, float w, float asc, float desc, float angle_deg, float *ox, float *oy);

/* Which pages a stamp goes on. range: 1-based list "3,1,2,5-9", "9-5", "13-" or "" for all; odd_even 0 all, 1 odd page numbers,
 * 2 even; skip_first: the first N pages never. sel[i] = 1 for page i (0-based). Returns the number selected, or -1 with err. */
int   mk_stamp_select_pages(const char *range, int npages, int odd_even, int skip_first, unsigned char *sel, char *err, size_t errcap);

/* Tokens {page} {pages} {date} {file} {bates}; an unknown {word} stays as typed. Returns 0, or -1 when out is too small. */
typedef struct { int page, pages; char date[16]; char file[260]; char bates[96]; } mk_stamp_fields;
int   mk_stamp_expand(const char *tmpl, const mk_stamp_fields *f, char *out, size_t cap);

/* Bates: prefix, the number zero-padded to `digits` (a longer number is never cut), suffix. */
void  mk_bates_format(const char *prefix, const char *suffix, int digits, long number, char *out, size_t cap);
/* "P{000123}S" into prefix "P", suffix "S", digits 6, start 123. 0, or -1 when the braces do not hold digits only. */
int   mk_stamp_parse_bates(const char *spec, char *prefix, size_t pcap, char *suffix, size_t scap, int *digits, int *start);

/* The numbers a page gets. sel_index: position among the stamped pages (0-based), n_sel: how many pages are stamped,
 * page_index: 0-based place in the file, npages: pages in the file. page_start 0 numbers pages by their place in the file;
 * page_start N >= 1 gives the first stamped page N, the next N+1 ..., and {pages} is then the last number shown. */
void  mk_stamp_numbers(int page_start, int sel_index, int n_sel, int page_index, int npages, int *page, int *pages);

#endif /* MK_STAMP_H */
