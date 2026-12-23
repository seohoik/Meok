/* mk_select.c: text selection over the page index (WP-1.14; design 5.2, 6.2) and the one-page find the shell's background search uses.
 *
 * mk_text_select works on plain C data (a mk_textpage), so the shell's UI thread may call it on an index the doc thread built and
 * handed over; it touches no document. Points are in displayed page space, the space of the glyph quads. The two end points become
 * a range of characters in reading order: by character (the nearer side of the nearest glyph), by word, by visual row, or the whole
 * page. The range is mapped onto the normalised stream, so the text comes out as extracted (white space, GAP as a tab, LB as a line
 * feed; with MK_SEL_COPY (WP-2.1, C#10) also a space where a Korean file spaces its words by position only, mk_text_range_copy) and the
 * quads are the ones a match has: one per row and per cell gap. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "mk_priv.h"
#include "mk_text.h"

static int is_space_ch(const mk_char *c)
{
    uint32_t u = c->cp;
    return (c->flags & MK_CH_SYNTHETIC) || u == ' ' || u == 0xA0 || u == 0x3000 || u == '\t' || (u >= 0x2000 && u <= 0x200A) || u == 0x202F;
}

static int is_word_cp(uint32_t c)
{
    if (c < 0x80) return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
    return (c >= 0xC0 && c <= 0x24F && c != 0xD7 && c != 0xF7) || (c >= 0x370 && c <= 0x4FF) || (c >= 0x1100 && c <= 0x11FF) ||
           (c >= 0x3040 && c <= 0x30FA) || (c >= 0x3130 && c <= 0x318F) || (c >= 0x4E00 && c <= 0x9FFF) || (c >= 0xAC00 && c <= 0xD7A3);
}

/* 0 white space, 1 letters and digits, 2 anything else (each such character is a word of its own) */
static int cls_of(const mk_char *c) { return is_space_ch(c) ? 0 : is_word_cp(c->cp) ? 1 : 2; }

/* The character nearest to (x, y) and which side of it the point is on along the glyph's own baseline. A vertical gap counts double
 * (a point between two lines belongs to the nearer line, however far along it is). */
static int nearest(const mk_textpage *t, float x, float y, int *after)
{
    int i, best = -1;
    float bd = 1e30f;
    for (i = 0; i < t->n; i++) {
        const float *q = &t->ch[i].quad.ulx;
        float x0 = q[0], x1 = q[0], y0 = q[1], y1 = q[1], dx, dy, d;
        int k;
        for (k = 2; k < 8; k += 2) { if (q[k] < x0) x0 = q[k]; if (q[k] > x1) x1 = q[k]; if (q[k + 1] < y0) y0 = q[k + 1]; if (q[k + 1] > y1) y1 = q[k + 1]; }
        dx = x < x0 ? x0 - x : x > x1 ? x - x1 : 0.0f;
        dy = y < y0 ? y0 - y : y > y1 ? y - y1 : 0.0f;
        d = dx * dx + 4.0f * dy * dy;
        if (d < bd) { bd = d; best = i; }
    }
    if (best >= 0 && after) {
        const mk_quad *q = &t->ch[best].quad;
        float ux = q->urx - q->ulx, uy = q->ury - q->uly, cx = (q->ulx + q->urx + q->llx + q->lrx) * 0.25f, cy = (q->uly + q->ury + q->lly + q->lry) * 0.25f;
        *after = (x - cx) * ux + (y - cy) * uy > 0.0f;
    }
    return best;
}

static void word_of(const mk_textpage *t, int c, int *lo, int *hi)
{
    const mk_char *ch = &t->ch[c];
    int cls = cls_of(ch), a = c, b = c + 1;
    if (cls != 2) {
        while (a > 0 && t->ch[a - 1].row == ch->row && t->ch[a - 1].line == ch->line && cls_of(&t->ch[a - 1]) == cls) a--;
        while (b < t->n && t->ch[b].row == ch->row && t->ch[b].line == ch->line && cls_of(&t->ch[b]) == cls) b++;
    }
    *lo = a; *hi = b;
}

mk_status mk_text_select(mk_textpage *t, float ax, float ay, float bx, float by, int mode, mk_quad *quads, int max, int *n, char **utf8_out)
{
    int lo = 0, hi = 0, nb = -1, ne = -1, i, copy = (mode & MK_SEL_COPY) != 0;
    mode &= ~MK_SEL_COPY;
    if (n) *n = 0;
    if (utf8_out) *utf8_out = NULL;
    if (!t || !n) return MK_E_ARG;
    if (t->n > 0) {
        if (mode == MK_SEL_ALL) hi = t->n;
        else {
            int aa = 0, ba = 0, ca = nearest(t, ax, ay, &aa), cb = nearest(t, bx, by, &ba);
            if (ca >= 0 && cb >= 0) {
                if (mode == MK_SEL_WORD) {
                    int a0, a1, b0, b1;
                    word_of(t, ca, &a0, &a1); word_of(t, cb, &b0, &b1);
                    lo = a0 < b0 ? a0 : b0; hi = a1 > b1 ? a1 : b1;
                } else if (mode == MK_SEL_LINE) {
                    const struct mk_row *ra = &t->rows[t->ch[ca].row], *rb = &t->rows[t->ch[cb].row];
                    lo = ra->first < rb->first ? ra->first : rb->first;
                    hi = (ra->first + ra->n) > (rb->first + rb->n) ? ra->first + ra->n : rb->first + rb->n;
                } else {
                    int pa = ca + (aa ? 1 : 0), pb = cb + (ba ? 1 : 0);
                    lo = pa < pb ? pa : pb; hi = pa < pb ? pb : pa;
                }
            }
        }
    }
    for (i = 0; hi > lo && i < t->n_norm; i++) {                   /* the stream range that covers the characters lo .. hi - 1 */
        int s = t->norm_src[i];
        if (s < 0 || MK_IS_TOKEN(t->norm[i])) continue;
        if (s + t->norm_len[i] > lo && s < hi) { if (nb < 0) nb = i; ne = i + 1; }
    }
    if (nb >= 0) {
        mk_quad *q = NULL;
        int nq = mk_text_quads(t, nb, ne, &q);
        if (nq < 0) return MK_E_INTERNAL;
        if (quads) { *n = nq < max ? nq : max; if (*n > 0) memcpy(quads, q, (size_t)*n * sizeof *q); }
        free(q);
    }
    if (utf8_out) {
        char *s = nb >= 0 ? (copy ? mk_text_range_copy(t, nb, ne) : mk_text_range_src(t, nb, ne)) : NULL;
        if (!s) { s = (char *)malloc(1); if (s) s[0] = 0; }
        if (!s) return MK_E_INTERNAL;
        *utf8_out = s;
    }
    return MK_OK;
}

mk_status mk_text_find_page(mk_session *s, int page, const char *needle, int flags, mk_hit **hits, int *n)
{
    mk_textpage *t = NULL;
    mk_hit *h = NULL;
    int nh = 0, cap = 0, tf = ((flags & MK_FIND_DISPLAYED) ? MK_TEXT_DISPLAYED : 0) | ((flags & MK_FIND_NO_ALT) ? MK_TEXT_NO_ALT : 0);
    mk_status st;
    if (hits) *hits = NULL;
    if (n) *n = 0;
    if (!s || !needle || !hits || !n) return MK_E_ARG;
    if ((st = mk_text_page(s, page, tf, &t)) != MK_OK) return st;
    if (mk_text_find_on(s, page, t, needle, flags, &h, &nh, &cap) < 0) {
        mk_text_hits_free(h, nh);
        free(h);
        mk_text_free(t);
        return mk_fail(s, MK_E_INTERNAL, "INTERNAL", "out of memory in find");
    }
    mk_text_free(t);
    *hits = h;
    *n = nh;
    return MK_OK;
}
