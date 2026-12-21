/* mk_name_suggest.c: the Latin spelling the review panel pre-fills beside a Hangul name (WP-2.7, C31; design 5.3.7, 6.7).
 * It only reads the romanisation tables of mk_pii_name.c (mk_name_rr, mk_name_surname_spellings, mk_name_given_spellings); nothing here matches or marks anything. The person may
 * change the spelling; whatever stands in the box is the spelling the scan then looks for first (the others are still generated). */
#include <stdio.h>
#include <string.h>

#include "mk_pii.h"

/* "홍길동" -> "Hong Gildong". The first spelling of the surname (a compound surname of two syllables when the table knows it), then the first spelling of each given-name syllable,
 * joined and written with a capital. Returns the length written, 0 when the text is not a Hangul name of two to four syllables. */
int mk_name_latin_suggest(const char *hangul_utf8, char *out, size_t cap)
{
    uint32_t c[8];
    int n = 0, sur, i;
    const unsigned char *p = (const unsigned char *)hangul_utf8;
    char su[64], gv[64], one[64], line[160];
    size_t w = 0;
    if (out && cap) out[0] = 0;
    if (!hangul_utf8 || !out || cap < 8) return 0;
    while (*p && n < 8) {                                                         /* UTF-8 to code points; anything that is not a Hangul syllable ends the attempt */
        uint32_t cp;
        if (*p == ' ') { p++; continue; }
        if ((p[0] & 0xF0) == 0xE0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80) { cp = ((uint32_t)(p[0] & 0x0F) << 12) | ((uint32_t)(p[1] & 0x3F) << 6) | (p[2] & 0x3F); p += 3; }
        else return 0;
        if (cp < 0xAC00u || cp > 0xD7A3u) return 0;
        c[n++] = cp;
    }
    if (*p || n < 2 || n > 4) return 0;
    sur = 1;
    if (n == 4 && mk_name_surname_spellings(c[0], c[1], su, sizeof su) > 0) sur = 2;      /* a compound surname such as 남궁 or 황보 */
    if (sur == 1) { if (mk_name_surname_spellings(c[0], 0, su, sizeof su) <= 0) return 0; }
    snprintf(one, sizeof one, "%.*s", (int)strcspn(su, " "), su);
    if (one[0] >= 'a' && one[0] <= 'z') one[0] = (char)(one[0] - 'a' + 'A');
    w = (size_t)snprintf(line, sizeof line, "%s ", one);
    for (i = sur; i < n; i++) {
        if (mk_name_given_spellings(c[i], gv, sizeof gv) <= 0) return 0;
        snprintf(one, sizeof one, "%.*s", (int)strcspn(gv, " "), gv);
        if (i == sur && one[0] >= 'a' && one[0] <= 'z') one[0] = (char)(one[0] - 'a' + 'A');
        if (w + strlen(one) + 1 >= sizeof line) return 0;
        memcpy(line + w, one, strlen(one) + 1);
        w += strlen(one);
    }
    if (w + 1 > cap) return 0;
    memcpy(out, line, w + 1);
    return (int)w;
}
