/* mk_strix.h: where a string stands in a growing list of distinct strings (1.1). A redaction of thirty thousand numbers asked that question by walking the list, for each number, in three places: most of
 * its time went there. The index only holds positions, so the list keeps its order and stays the caller's; strings are added at the end and never taken out. It fills itself when it is asked.
 * Zeroed is empty; mk_strix_free gives the memory back. */
#ifndef MK_STRIX_H
#define MK_STRIX_H

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct { int *slot; int cap, n; } mk_strix;                      /* slot: a position + 1, 0 empty; cap a power of two; n strings are in it */

static inline uint32_t mk_strix_hash(const char *s) { uint32_t h = 2166136261u; while (*s) h = (h ^ (unsigned char)*s++) * 16777619u; return h ^ h >> 15; }
static inline void mk_strix_free(mk_strix *x) { free(x->slot); x->slot = NULL; x->cap = x->n = 0; }

static inline void mk_strix_put(mk_strix *x, char *const *list, int i)
{
    uint32_t h = mk_strix_hash(list[i]) & (uint32_t)(x->cap - 1);
    while (x->slot[h]) h = (h + 1) & (uint32_t)(x->cap - 1);
    x->slot[h] = i + 1;
}

/* The position of s in list[0..n), or -1. Without memory for the index the list is walked, as it was. */
static inline int mk_strix_find(mk_strix *x, char *const *list, int n, const char *s)
{
    uint32_t h;
    int i;
    if (n > x->cap / 2) {
        int cap = x->cap ? x->cap : 32;
        int *ns;
        while (n > cap / 2) cap *= 2;
        if (!(ns = (int *)calloc((size_t)cap, sizeof *ns))) { for (i = 0; i < n; i++) if (!strcmp(list[i], s)) return i; return -1; }
        free(x->slot);
        x->slot = ns; x->cap = cap; x->n = 0;
    }
    while (x->n < n) mk_strix_put(x, list, x->n++);
    if (!x->cap) return -1;
    for (h = mk_strix_hash(s) & (uint32_t)(x->cap - 1); x->slot[h]; h = (h + 1) & (uint32_t)(x->cap - 1)) if (!strcmp(list[x->slot[h] - 1], s)) return x->slot[h] - 1;
    return -1;
}

#endif
