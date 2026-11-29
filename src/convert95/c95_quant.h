/* Colour statistics and palette building for bs-convert95. */
#ifndef C95_QUANT_H
#define C95_QUANT_H

#include <stdint.h>
#include <stddef.h>

/* A colour (0x00RRGGBB) with a pixel count. */
typedef struct {
    uint32_t rgb;
    uint32_t count;
} C95Color;

/* ---- Counting hash: (group, rgb) -> pixel count, open addressing, grows on demand. ----
 * `group` is e.g. the index of a texture-page item within the current page. */
typedef struct {
    uint64_t key;      /* (group+1) << 24 | rgb; 0 = empty */
    uint32_t count;
    uint32_t pad;
} C95HashEntry;

typedef struct {
    C95HashEntry *e;
    size_t cap;        /* power of two */
    size_t used;
    size_t maxBytes;   /* growth limit; 0 = unlimited */
    uint32_t mask;     /* colour precision mask, 0xFFFFFF unless coarsened */
    int coarsenings;   /* how many times precision was reduced to stay within maxBytes */
} C95Hash;

int  c95hash_init(C95Hash *h, size_t initialCap, size_t maxBytes);
/* Adds `n` pixels of colour rgb to group g. Returns 0, or -1 on allocation failure. */
int  c95hash_add(C95Hash *h, uint32_t g, uint32_t rgb, uint32_t n);
void c95hash_free(C95Hash *h);
size_t c95hash_bytes(const C95Hash *h);

/* ---- Palettes ---- */

/* Builds a palette of at most maxColors from `colors` (n entries, any order; modified).
 * If n <= maxColors the palette is exact. Otherwise median cut, weighted by count.
 * The output is sorted by rgb ascending (so equal colour sets give equal palettes) and
 * `outWeights` (may be NULL) receives the pixel count each palette entry represents.
 * Returns the number of palette entries. */
size_t c95_build_palette(C95Color *colors, size_t n, size_t maxColors,
                         uint32_t *outRgb, uint32_t *outWeights);

/* Sorts colours ascending by rgb (in place). */
void c95_sort_colors(C95Color *colors, size_t n);

/* Index of the palette entry nearest to rgb (weighted Euclidean distance). */
unsigned c95_nearest(const uint32_t *pal, unsigned n, uint32_t rgb);

/* Binary search for an exact colour in a palette sorted ascending; -1 if absent. */
int c95_find_exact(const uint32_t *pal, unsigned n, uint32_t rgb);

#endif
