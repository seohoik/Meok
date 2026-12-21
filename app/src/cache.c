/* cache.c: the page bitmap cache (design 4.3: key page, zoom, tile; 96 MB total; eviction by distance from the viewport).
 *
 * UI thread only. A "stale" entry is a bitmap of another zoom: the canvas stretches it as a placeholder while the right one is
 * being rendered (design 4.3, "zooming never shows a blank page"); stale entries are evicted first. */
#include <stdlib.h>
#include <string.h>

#include "app.h"

static cache_entry **g_e;
static int           g_n, g_cap;
static size_t        g_bytes, g_budget = 96u * 1024u * 1024u;
static unsigned long g_tick;

void cache_init(size_t budget_bytes) { if (budget_bytes) g_budget = budget_bytes; }

static void free_entry(cache_entry *e)
{
    if (!e) return;
    free(e->px);
    free(e);
}

void cache_clear(void)
{
    int i;
    for (i = 0; i < g_n; i++) free_entry(g_e[i]);
    g_n = 0;
    g_bytes = 0;
}

static void remove_at(int i)
{
    g_bytes -= g_e[i]->bytes;
    free_entry(g_e[i]);
    g_e[i] = g_e[--g_n];
}

static int same_key(const dt_item *a, const dt_item *b)
{
    return a->doc == b->doc && a->page == b->page && a->scale == b->scale && a->px0 == b->px0 && a->py0 == b->py0 &&
           a->px1 == b->px1 && a->py1 == b->py1;
}

const cache_entry *cache_get(const dt_item *key)
{
    int i;
    for (i = 0; i < g_n; i++)
        if (!g_e[i]->dirty && same_key(&g_e[i]->key, key)) { g_e[i]->used = ++g_tick; return g_e[i]; }
    return NULL;
}

void cache_put(const dt_item *key, int w, int h, unsigned char *px)
{
    cache_entry *e;
    int i;
    for (i = 0; i < g_n; i++)                                   /* a duplicate result (rare race): the newer pixels replace it */
        if (same_key(&g_e[i]->key, key)) { remove_at(i); break; }
    e = (cache_entry *)calloc(1, sizeof *e);
    if (!e) { free(px); return; }
    if (g_n == g_cap) {
        int nc = g_cap ? g_cap * 2 : 64;
        cache_entry **ne = (cache_entry **)realloc(g_e, (size_t)nc * sizeof *ne);
        if (!ne) { free(px); free(e); return; }
        g_e = ne;
        g_cap = nc;
    }
    e->key = *key;
    e->w = w;
    e->h = h;
    e->px = px;
    e->bytes = (size_t)w * (size_t)h * 4;
    e->used = ++g_tick;
    g_e[g_n++] = e;
    g_bytes += e->bytes;
}

int cache_count(void) { return g_n; }
const cache_entry *cache_at(int i) { return i >= 0 && i < g_n ? g_e[i] : NULL; }
size_t cache_bytes(void) { return g_bytes; }
size_t cache_budget(void) { return g_budget; }

void cache_drop_page_other_scales(int page, float scale)
{
    int i;
    for (i = 0; i < g_n;)
        if (g_e[i]->key.page == page && g_e[i]->key.scale != scale) remove_at(i); else i++;
}

/* Evict until under budget. Score = page distance from the viewport centre, plus a large constant for another zoom (stale);
 * pages in [keep_lo, keep_hi] at the current zoom are never evicted (they are what the viewport and the prefetch want). */
void cache_trim(int centre_page, float scale, int keep_lo, int keep_hi)
{
    while (g_bytes > g_budget && g_n > 0) {
        int i, best = -1;
        long best_score = -1;
        for (i = 0; i < g_n; i++) {
            const cache_entry *e = g_e[i];
            long score;
            if (e->key.scale == scale && e->key.page >= keep_lo && e->key.page <= keep_hi) continue;
            score = labs((long)e->key.page - (long)centre_page) + (e->key.scale != scale ? 100000L : 0L);
            if (score > best_score) { best_score = score; best = i; }
        }
        if (best < 0) break;                                    /* everything left is wanted: over budget by design (a huge page) */
        remove_at(best);
    }
}

/* WP-3.5 (C46): before a save the bitmaps that the window does not show are let go. keep(entry, user) says which stay; the rest are freed at once (their pixels go back to the system). */
void cache_retain(int (*keep)(const cache_entry *e, void *user), void *user)
{
    int i;
    for (i = 0; i < g_n;)
        if (!keep(g_e[i], user)) remove_at(i); else i++;
}

/* WP-1.18: the pictures of these pages (0-based, -1 = all) show an edit that has happened: cache_get no longer finds them, so the canvas asks for
 * new ones, and it keeps painting them until a new one replaces them (cache_put replaces an entry of the same key). */
void cache_mark_dirty(int first0, int last0)
{
    int i;
    for (i = 0; i < g_n; i++)
        if (first0 < 0 || (g_e[i]->key.page >= first0 && g_e[i]->key.page <= last0)) g_e[i]->dirty = 1;
}
