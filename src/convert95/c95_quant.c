#include "c95_quant.h"

#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ hash */

static size_t hashSlot(uint64_t key, size_t cap) {
    /* 64-bit mix (splitmix64 finaliser), done in 32-bit halves for cheap code on a P5 */
    uint32_t lo = (uint32_t) key, hi = (uint32_t) (key >> 32);
    uint32_t x = lo * 0x9E3779B1u ^ (hi * 0x85EBCA77u);
    x ^= x >> 15; x *= 0x2C1B3C6Du; x ^= x >> 12; x *= 0x297A2D39u; x ^= x >> 15;
    return (size_t) x & (cap - 1);
}

int c95hash_init(C95Hash *h, size_t initialCap, size_t maxBytes) {
    size_t cap = 256;
    while (cap < initialCap) cap <<= 1;
    memset(h, 0, sizeof *h);
    h->e = (C95HashEntry *) calloc(cap, sizeof *h->e);
    if (!h->e) return -1;
    h->cap = cap;
    h->maxBytes = maxBytes;
    h->mask = 0xFFFFFFu;
    return 0;
}

void c95hash_free(C95Hash *h) {
    free(h->e);
    memset(h, 0, sizeof *h);
}

size_t c95hash_bytes(const C95Hash *h) { return h->cap * sizeof *h->e; }

/* Rebuilds into `newCap` slots, applying the current precision mask to every key. */
static int rehash(C95Hash *h, size_t newCap) {
    C95HashEntry *ne = (C95HashEntry *) calloc(newCap, sizeof *ne);
    size_t i, used = 0;
    if (!ne) return -1;
    for (i = 0; i < h->cap; i++) {
        if (h->e[i].key) {
            uint64_t k = (h->e[i].key & ~(uint64_t) 0xFFFFFF) | ((uint32_t) h->e[i].key & h->mask);
            /* count distinct keys after masking */
            size_t j = hashSlot(k, newCap);
            for (;;) {
                if (ne[j].key == k) { ne[j].count += h->e[i].count; break; }
                if (ne[j].key == 0) { ne[j].key = k; ne[j].count = h->e[i].count; used++; break; }
                j = (j + 1) & (newCap - 1);
            }
        }
    }
    free(h->e);
    h->e = ne; h->cap = newCap; h->used = used;
    return 0;
}

int c95hash_add(C95Hash *h, uint32_t g, uint32_t rgb, uint32_t n) {
    uint64_t key = ((uint64_t) (g + 1) << 24) | (rgb & h->mask);
    size_t i = hashSlot(key, h->cap);
    for (;;) {
        if (h->e[i].key == key) { h->e[i].count += n; return 0; }
        if (h->e[i].key == 0) break;
        i = (i + 1) & (h->cap - 1);
    }
    h->e[i].key = key; h->e[i].count = n; h->used++;
    if (h->used * 10 > h->cap * 6) {             /* load factor 0.6 */
        size_t want = h->cap * 2;
        if (h->maxBytes && want * sizeof *h->e > h->maxBytes) {
            /* Out of budget: drop one bit of precision per channel instead of growing.
             * Repeat until the table is comfortably below the load limit. */
            do {
                uint32_t m = h->mask;
                m = (m << 1) & 0xFEFEFEu & m;  /* clear the lowest remaining bit of each channel */
                if (m == h->mask || (m & 0xE0E0E0u) != 0xE0E0E0u) {
                    /* can't coarsen further without wrecking colours: grow anyway */
                    return rehash(h, want);
                }
                h->mask = m;
                h->coarsenings++;
                if (rehash(h, h->cap) != 0) return -1;
            } while (h->used * 10 > h->cap * 5);
            return 0;
        }
        return rehash(h, want);
    }
    return 0;
}

/* ------------------------------------------------------------------ palettes */

static int cmpRgb(const void *a, const void *b) {
    uint32_t x = ((const C95Color *) a)->rgb, y = ((const C95Color *) b)->rgb;
    return x < y ? -1 : x > y;
}

void c95_sort_colors(C95Color *colors, size_t n) {
    if (n > 1) qsort(colors, n, sizeof *colors, cmpRgb);
}

static int sortChannel;  /* 16 = R, 8 = G, 0 = B (qsort has no context argument in C99) */
static int cmpChannel(const void *a, const void *b) {
    uint32_t x = (((const C95Color *) a)->rgb >> sortChannel) & 0xFF;
    uint32_t y = (((const C95Color *) b)->rgb >> sortChannel) & 0xFF;
    if (x != y) return x < y ? -1 : 1;
    return cmpRgb(a, b);
}

typedef struct {
    size_t lo, hi;        /* [lo, hi) into the colour array */
    uint32_t pop;         /* pixel count */
    int range;            /* largest channel extent (weighted) */
    int channel;          /* 16/8/0 */
} Box;

static void measure(Box *b, const C95Color *c) {
    int mn[3] = {255, 255, 255}, mx[3] = {0, 0, 0};
    uint64_t pop = 0;
    size_t i;
    for (i = b->lo; i < b->hi; i++) {
        int r = (c[i].rgb >> 16) & 0xFF, g = (c[i].rgb >> 8) & 0xFF, bl = c[i].rgb & 0xFF;
        if (r < mn[0]) { mn[0] = r; }
        if (r > mx[0]) { mx[0] = r; }
        if (g < mn[1]) { mn[1] = g; }
        if (g > mx[1]) { mx[1] = g; }
        if (bl < mn[2]) { mn[2] = bl; }
        if (bl > mx[2]) { mx[2] = bl; }
        pop += c[i].count;
    }
    b->pop = pop > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t) pop;
    /* weights roughly follow perceived importance (G > R > B) */
    {
        int rr = (mx[0] - mn[0]) * 3, gg = (mx[1] - mn[1]) * 4, bb = (mx[2] - mn[2]) * 2;
        if (gg >= rr && gg >= bb) { b->range = gg; b->channel = 8; }
        else if (rr >= bb) { b->range = rr; b->channel = 16; }
        else { b->range = bb; b->channel = 0; }
    }
}

size_t c95_build_palette(C95Color *colors, size_t n, size_t maxColors,
                         uint32_t *outRgb, uint32_t *outWeights) {
    size_t i, nb;
    Box *boxes;
    if (n == 0 || maxColors == 0) return 0;
    if (n <= maxColors) {
        qsort(colors, n, sizeof *colors, cmpRgb);
        for (i = 0; i < n; i++) {
            outRgb[i] = colors[i].rgb;
            if (outWeights) outWeights[i] = colors[i].count;
        }
        return n;
    }

    boxes = (Box *) malloc(maxColors * sizeof *boxes);
    if (!boxes) return 0;
    boxes[0].lo = 0; boxes[0].hi = n;
    measure(&boxes[0], colors);
    nb = 1;
    while (nb < maxColors) {
        /* split the box with the largest range * sqrt-ish population score */
        size_t best = (size_t) -1, k;
        double bestScore = 0;
        for (k = 0; k < nb; k++) {
            if (boxes[k].hi - boxes[k].lo < 2 || boxes[k].range == 0) continue;
            double score = (double) boxes[k].range * (double) boxes[k].range * (double) boxes[k].pop;
            if (score > bestScore) { bestScore = score; best = k; }
        }
        if (best == (size_t) -1) break;
        {
            Box *b = &boxes[best];
            size_t lo = b->lo, hi = b->hi, cut;
            uint64_t half = b->pop / 2, acc = 0;
            sortChannel = b->channel;
            qsort(colors + lo, hi - lo, sizeof *colors, cmpChannel);
            for (cut = lo; cut < hi - 1; cut++) {
                acc += colors[cut].count;
                if (acc >= half) { cut++; break; }
            }
            if (cut <= lo) cut = lo + 1;
            if (cut >= hi) cut = hi - 1;
            boxes[nb].lo = cut; boxes[nb].hi = hi;
            b->hi = cut;
            measure(b, colors);
            measure(&boxes[nb], colors);
            nb++;
        }
    }

    {
        /* weighted mean colour per box, then sort by rgb */
        C95Color *res = (C95Color *) malloc(nb * sizeof *res);
        if (!res) { free(boxes); return 0; }
        for (i = 0; i < nb; i++) {
            uint64_t r = 0, g = 0, b = 0, w = 0;
            size_t j;
            for (j = boxes[i].lo; j < boxes[i].hi; j++) {
                uint64_t c = colors[j].count ? colors[j].count : 1;
                r += c * ((colors[j].rgb >> 16) & 0xFF);
                g += c * ((colors[j].rgb >> 8) & 0xFF);
                b += c * (colors[j].rgb & 0xFF);
                w += c;
            }
            res[i].rgb = (uint32_t) (((r + w / 2) / w) << 16 | ((g + w / 2) / w) << 8 | ((b + w / 2) / w));
            res[i].count = boxes[i].pop;
        }
        qsort(res, nb, sizeof *res, cmpRgb);
        /* two boxes can average to the same colour: merge duplicates */
        {
            size_t out = 0;
            for (i = 0; i < nb; i++) {
                if (out > 0 && outRgb[out - 1] == res[i].rgb) {
                    if (outWeights) outWeights[out - 1] += res[i].count;
                    continue;
                }
                outRgb[out] = res[i].rgb;
                if (outWeights) outWeights[out] = res[i].count;
                out++;
            }
            nb = out;
        }
        free(res);
    }
    free(boxes);
    return nb;
}

unsigned c95_nearest(const uint32_t *pal, unsigned n, uint32_t rgb) {
    int r = (rgb >> 16) & 0xFF, g = (rgb >> 8) & 0xFF, b = rgb & 0xFF;
    unsigned i, best = 0;
    uint32_t bestD = 0xFFFFFFFFu;
    for (i = 0; i < n; i++) {
        int dr = r - (int) ((pal[i] >> 16) & 0xFF);
        int dg = g - (int) ((pal[i] >> 8) & 0xFF);
        int db = b - (int) (pal[i] & 0xFF);
        uint32_t d = (uint32_t) (3 * dr * dr + 4 * dg * dg + 2 * db * db);
        if (d < bestD) { bestD = d; best = i; if (d == 0) break; }
    }
    return best;
}

int c95_find_exact(const uint32_t *pal, unsigned n, uint32_t rgb) {
    unsigned lo = 0, hi = n;
    while (lo < hi) {
        unsigned mid = (lo + hi) / 2;
        if (pal[mid] < rgb) lo = mid + 1;
        else hi = mid;
    }
    return (lo < n && pal[lo] == rgb) ? (int) lo : -1;
}
