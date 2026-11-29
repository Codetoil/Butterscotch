/* bs-convert95 core: see c95.h and FORMAT.md. */
#include "c95.h"
#include "c95_png.h"
#include "c95_quant.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#ifdef _WIN32
#define C95_SEP "\\"
#else
#define C95_SEP "/"
#endif

#define ALPHA_THRESHOLD 128      /* a >= 128 counts as opaque */
#define RUN_MAX 255

/* Per texture-page item state. */
typedef struct {
    int32_t page;              /* texture id, -1 if missing */
    uint16_t sx, sy, w, h;     /* source rect on the page (clipped) */
    int32_t clut;              /* CLUT id, -1 = none (empty or missing) */
    uint8_t quantized;         /* palette is approximate (median cut or coarsened stats) */
    uint32_t partialAlpha;     /* pixels with 0 < a < 255 */
    uint32_t opaque;           /* pixels drawn */
    int32_t dupOf;             /* same source rect as an earlier item: share its data */
    uint32_t dataOffset, dataSize;
    /* during the page passes */
    uint32_t *pal;             /* palette (sorted rgb) */
    uint32_t *palWeight;
    unsigned palN;
    unsigned long idxOfs;      /* offset of this item's w*h index block in the page buffer/temp file */
} Item;

typedef struct {
    uint32_t *rgb;
    uint32_t *weight;          /* pixel counts summed over all items using this CLUT */
    unsigned n;
    uint32_t hash;
} Clut;

typedef struct {
    DataWin *dw;
    const C95Options *o;
    char *err; size_t errSize;
    FILE *png;                 /* data.win, for streaming the PNG pages */
    const char *outDir;
    Item *items; uint32_t nItems;
    Clut *cluts; uint32_t nCluts, capCluts;
    unsigned long peakMem, curMem;
    uint32_t fileSize, fingerprint;
    /* stats */
    uint32_t quantizedItems, coarsenedPages, partialItems, dupItems, emptyItems, missingItems;
    unsigned long totalPixels, totalRleBytes;
} Ctx;

/* ------------------------------------------------------------------ small helpers */

static void setErr(Ctx *c, const char *fmt, ...) {
    va_list va;
    if (!c->err || !c->errSize) return;
    va_start(va, fmt);
    vsprintf(c->err, fmt, va);   /* messages are short and fixed-format; CRTDLL has no vsnprintf */
    va_end(va);
}

static void progress(Ctx *c, const char *stage, unsigned long done, unsigned long total) {
    if (c->o && c->o->progress) c->o->progress(c->o->user, stage, done, total);
}

static void memAdd(Ctx *c, long delta) {
    c->curMem = (unsigned long) ((long) c->curMem + delta);
    if (c->curMem > c->peakMem) c->peakMem = c->curMem;
}

static void put16(FILE *f, uint32_t v) { fputc((int) (v & 0xFF), f); fputc((int) ((v >> 8) & 0xFF), f); }
static void put32(FILE *f, uint32_t v) { put16(f, v & 0xFFFF); put16(f, v >> 16); }
static uint32_t get32(const uint8_t *b) { return b[0] | ((uint32_t) b[1] << 8) | ((uint32_t) b[2] << 16) | ((uint32_t) b[3] << 24); }

static uint32_t crcTable[256];
static void crcInit(void) {
    uint32_t i, j, c;
    if (crcTable[1]) return;
    for (i = 0; i < 256; i++) {
        c = i;
        for (j = 0; j < 8; j++) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        crcTable[i] = c;
    }
}
static uint32_t crc32Add(uint32_t crc, const void *data, size_t n) {
    const uint8_t *p = (const uint8_t *) data;
    crc = ~crc;
    while (n--) crc = crcTable[(crc ^ *p++) & 0xFF] ^ (crc >> 8);
    return ~crc;
}
static uint32_t crc32U32(uint32_t crc, uint32_t v) {
    uint8_t b[4]; b[0] = (uint8_t) v; b[1] = (uint8_t) (v >> 8); b[2] = (uint8_t) (v >> 16); b[3] = (uint8_t) (v >> 24);
    return crc32Add(crc, b, 4);
}

static FILE *openOut(Ctx *c, const char *name, const char *mode) {
    char path[1024];
    FILE *f;
    if (strlen(c->outDir) + strlen(name) + 2 > sizeof path) { setErr(c, "output path too long"); return NULL; }
    strcpy(path, c->outDir);
    if (path[0] && path[strlen(path) - 1] != '/' && path[strlen(path) - 1] != '\\') strcat(path, C95_SEP);
    strcat(path, name);
    f = fopen(path, mode);
    if (!f) setErr(c, "cannot open %s", path);
    return f;
}

static void removeOut(Ctx *c, const char *name) {
    char path[1024];
    if (strlen(c->outDir) + strlen(name) + 2 > sizeof path) return;
    strcpy(path, c->outDir);
    if (path[0] && path[strlen(path) - 1] != '/' && path[strlen(path) - 1] != '\\') strcat(path, C95_SEP);
    strcat(path, name);
    remove(path);
}

static void writeHeader(Ctx *c, FILE *f, const char magic[4], uint32_t count) {
    fwrite(magic, 1, 4, f);
    put16(f, C95_FORMAT_VERSION);
    put16(f, 0);
    put32(f, c->fileSize);
    put32(f, c->fingerprint);
    put32(f, count);
}
#define HEADER_SIZE 20

/* ------------------------------------------------------------------ fingerprint */

uint32_t c95_fingerprint(DataWin *dw, const char *dataWinPath, uint32_t *outFileSize) {
    uint32_t crc = 0, i, size = 0;
    FILE *f = fopen(dataWinPath, "rb");
    crcInit();
    if (f) {
        if (fseek(f, 0, SEEK_END) == 0) size = (uint32_t) ftell(f);
        fclose(f);
    }
    crc = crc32U32(crc, size);
    crc = crc32U32(crc, dw->txtr.count);
    for (i = 0; i < dw->txtr.count; i++) {
        crc = crc32U32(crc, dw->txtr.textures[i].blobOffset);
        crc = crc32U32(crc, dw->txtr.textures[i].blobSize);
    }
    crc = crc32U32(crc, dw->tpag.count);
    for (i = 0; i < dw->tpag.count; i++) {
        const TexturePageItem *t = &dw->tpag.items[i];
        crc = crc32U32(crc, ((uint32_t) t->sourceX << 16) | t->sourceY);
        crc = crc32U32(crc, ((uint32_t) t->sourceWidth << 16) | t->sourceHeight);
        crc = crc32U32(crc, (uint32_t) (uint16_t) t->texturePageId);
    }
    crc = crc32U32(crc, dw->room.count);
    if (outFileSize) *outFileSize = size;
    return crc;
}

/* ------------------------------------------------------------------ CLUT dedupe */

static int32_t internClut(Ctx *c, const uint32_t *rgb, const uint32_t *w, unsigned n) {
    uint32_t h = crc32Add(n, rgb, n * sizeof *rgb), i;
    for (i = 0; i < c->nCluts; i++) {
        Clut *k = &c->cluts[i];
        if (k->hash == h && k->n == n && memcmp(k->rgb, rgb, n * sizeof *rgb) == 0) {
            unsigned j;
            for (j = 0; j < n; j++) k->weight[j] += w[j];
            return (int32_t) i;
        }
    }
    if (c->nCluts == c->capCluts) {
        uint32_t cap = c->capCluts ? c->capCluts * 2 : 64;
        Clut *nc = (Clut *) realloc(c->cluts, cap * sizeof *nc);
        if (!nc) return -2;
        c->cluts = nc; c->capCluts = cap;
    }
    {
        Clut *k = &c->cluts[c->nCluts];
        k->rgb = (uint32_t *) malloc(n * sizeof *rgb);
        k->weight = (uint32_t *) malloc(n * sizeof *w);
        if (!k->rgb || !k->weight) return -2;
        memcpy(k->rgb, rgb, n * sizeof *rgb);
        memcpy(k->weight, w, n * sizeof *w);
        k->n = n; k->hash = h;
        memAdd(c, (long) (n * 8));
    }
    return (int32_t) c->nCluts++;
}

/* ------------------------------------------------------------------ per-page processing */

typedef struct {
    Ctx *c;
    uint32_t *list;      /* items on this page, sorted by sy */
    uint32_t n;
    uint8_t *buf;        /* in-memory index block, or NULL when using the temp file */
    FILE *tmp;
    unsigned long total; /* bytes of index data for the page */
} Page;

static Ctx *gSortCtx;   /* qsort context (C99 qsort has none) */
static int cmpSy(const void *a, const void *b) {
    const Item *x = &gSortCtx->items[*(const uint32_t *) a], *y = &gSortCtx->items[*(const uint32_t *) b];
    if (x->sy != y->sy) return x->sy < y->sy ? -1 : 1;
    return *(const uint32_t *) a < *(const uint32_t *) b ? -1 : 1;
}

/* Runs one streaming pass over the page. pass 1: colour statistics; pass 2: write indices. */
static int pagePass(Page *pg, uint32_t texId, int pass, C95Hash *hash) {
    Ctx *c = pg->c;
    const Texture *tex = &c->dw->txtr.textures[texId];
    C95Png *png;
    const uint8_t *row;
    uint32_t y, first = 0, k;
    uint8_t *line = NULL;
    int r = c95png_open(&png, c->png, (long) tex->blobOffset);
    if (r != C95PNG_OK) { setErr(c, "texture %u: %s", texId, c95png_strerror(r)); return C95_ERR_PNG; }
    memAdd(c, (long) c95png_memory(png));
    if (pass == 2) {
        line = (uint8_t *) malloc(c95png_width(png) + 1);
        if (!line) { c95png_close(png); return C95_ERR_NOMEM; }
    }

    for (y = 0; (r = c95png_next_row(png, &row)) == C95PNG_OK; y++) {
        while (first < pg->n && (uint32_t) c->items[pg->list[first]].sy + c->items[pg->list[first]].h <= y) first++;
        for (k = first; k < pg->n; k++) {
            Item *it = &c->items[pg->list[k]];
            const uint8_t *px;
            uint32_t x;
            if (it->sy > y) break;                 /* sorted by sy: nothing further starts yet */
            if ((uint32_t) it->sy + it->h <= y) continue;
            if (it->dupOf >= 0) continue;
            px = row + (size_t) it->sx * 4;
            if (pass == 1) {
                /* run-length the row segment so long flat runs cost one hash update */
                uint32_t runRgb = 0, runN = 0;
                for (x = 0; x < it->w; x++, px += 4) {
                    uint8_t a = px[3];
                    if (a > 0 && a < 255) it->partialAlpha++;
                    if (a < ALPHA_THRESHOLD) continue;
                    {
                        uint32_t rgb = ((uint32_t) px[0] << 16) | ((uint32_t) px[1] << 8) | px[2];
                        it->opaque++;
                        if (runN && rgb == runRgb) { runN++; continue; }
                        if (runN && c95hash_add(hash, k, runRgb, runN) != 0) { c95png_close(png); return C95_ERR_NOMEM; }
                        runRgb = rgb; runN = 1;
                    }
                }
                if (runN && c95hash_add(hash, k, runRgb, runN) != 0) { c95png_close(png); return C95_ERR_NOMEM; }
            } else {
                /* pass 2: map each pixel to its CLUT index; 0..255 index, transparency kept
                 * separately as 0xFF in `line[w]`-style mask? No: we encode transparency in the
                 * RLE, so store opaque flag in a parallel bitmap: index byte, and mark
                 * transparent pixels with a sentinel when the palette has < 256 entries. */
                uint32_t lastRgb = 0xFFFFFFFFu; unsigned lastIdx = 0;
                uint8_t sentinel = (uint8_t) (it->palN < 256 ? it->palN : 0); /* see below */
                for (x = 0; x < it->w; x++, px += 4) {
                    if (px[3] < ALPHA_THRESHOLD) { line[x] = sentinel; continue; }
                    {
                        uint32_t rgb = (((uint32_t) px[0] << 16) | ((uint32_t) px[1] << 8) | px[2]) & hash->mask;
                        if (rgb != lastRgb) {
                            int e = it->quantized ? -1 : c95_find_exact(it->pal, it->palN, rgb);
                            lastIdx = e >= 0 ? (unsigned) e : c95_nearest(it->pal, it->palN, rgb);
                            lastRgb = rgb;
                        }
                        line[x] = (uint8_t) lastIdx;
                    }
                }
                {
                    unsigned long ofs = it->idxOfs + (unsigned long) (y - it->sy) * it->w;
                    if (pg->buf) memcpy(pg->buf + ofs, line, it->w);
                    else if (fseek(pg->tmp, (long) ofs, SEEK_SET) != 0 || fwrite(line, 1, it->w, pg->tmp) != it->w) {
                        free(line); c95png_close(png); setErr(c, "temp file write failed"); return C95_ERR_IO;
                    }
                }
            }
        }
    }
    memAdd(c, -(long) c95png_memory(png));
    c95png_close(png);
    free(line);
    if (r != C95PNG_EOF) { setErr(c, "texture %u row %u: %s", texId, y, c95png_strerror(r)); return C95_ERR_PNG; }
    return C95_OK;
}

/* RLE-encodes one item's index block (rows of w bytes, transparency = `sentinel` when the
 * palette has < 256 colours, else tracked by `opaqueMask`). Writes to `out`. */
static int encodeItem(Ctx *c, Page *pg, Item *it, FILE *out, uint32_t *outSize) {
    uint8_t *rowBuf = NULL, *alpha = NULL;
    uint32_t y, start = (uint32_t) ftell(out);
    uint32_t tableAt = start;
    uint32_t *rowOfs;
    const uint8_t sentinel = (uint8_t) (it->palN < 256 ? it->palN : 0);
    (void) alpha;
    rowOfs = (uint32_t *) malloc(sizeof *rowOfs * (it->h ? it->h : 1));
    rowBuf = (uint8_t *) malloc(it->w ? it->w : 1);
    if (!rowOfs || !rowBuf) { free(rowOfs); free(rowBuf); return C95_ERR_NOMEM; }
    /* row offset table placeholder */
    for (y = 0; y < it->h; y++) put32(out, 0);
    for (y = 0; y < it->h; y++) {
        uint32_t x = 0;
        const uint8_t *src;
        unsigned long ofs = it->idxOfs + (unsigned long) y * it->w;
        if (pg->buf) src = pg->buf + ofs;
        else {
            if (fseek(pg->tmp, (long) ofs, SEEK_SET) != 0 || fread(rowBuf, 1, it->w, pg->tmp) != it->w) {
                free(rowOfs); free(rowBuf); setErr(c, "temp file read failed"); return C95_ERR_IO;
            }
            src = rowBuf;
        }
        rowOfs[y] = (uint32_t) ftell(out) - start;
        while (x < it->w) {
            uint32_t skip = 0, len = 0;
            while (x + skip < it->w && src[x + skip] == sentinel && it->palN < 256) skip++;
            if (x + skip >= it->w) break;                      /* rest of the row is transparent */
            while (skip > RUN_MAX) { fputc(RUN_MAX, out); fputc(0, out); skip -= RUN_MAX; x += RUN_MAX; }
            x += skip;
            while (x + len < it->w && len < RUN_MAX && !(src[x + len] == sentinel && it->palN < 256)) len++;
            fputc((int) skip, out); fputc((int) len, out);
            fwrite(src + x, 1, len, out);
            x += len;
        }
        fputc(0, out); fputc(0, out);                           /* end of row */
    }
    {
        uint32_t end = (uint32_t) ftell(out);
        fseek(out, (long) tableAt, SEEK_SET);
        for (y = 0; y < it->h; y++) put32(out, rowOfs[y]);
        fseek(out, (long) end, SEEK_SET);
        *outSize = end - start;
    }
    free(rowOfs); free(rowBuf);
    return C95_OK;
}

static int processPage(Ctx *c, uint32_t texId, FILE *sprites, uint32_t pageNo, uint32_t pageCount) {
    Page pg;
    C95Hash hash;
    uint32_t i, k;
    int r;
    char stage[64];
    memset(&pg, 0, sizeof pg);
    pg.c = c;

    /* collect items on this page */
    pg.list = (uint32_t *) malloc(sizeof *pg.list * (c->nItems ? c->nItems : 1));
    if (!pg.list) return C95_ERR_NOMEM;
    for (i = 0; i < c->nItems; i++)
        if (c->items[i].page == (int32_t) texId && c->items[i].w && c->items[i].h) pg.list[pg.n++] = i;
    if (pg.n == 0) { free(pg.list); return C95_OK; }
    gSortCtx = c;
    qsort(pg.list, pg.n, sizeof *pg.list, cmpSy);

    /* ---- pass 1: colour statistics ---- */
    sprintf(stage, "Page %lu/%lu: colours", (unsigned long) pageNo + 1, (unsigned long) pageCount);
    progress(c, stage, pageNo * 3, pageCount * 3);
    {
        size_t budget = c->o->maxMemory ? c->o->maxMemory / 4 : 0;
        if (c95hash_init(&hash, 4096, budget) != 0) { free(pg.list); return C95_ERR_NOMEM; }
    }
    r = pagePass(&pg, texId, 1, &hash);
    if (r != C95_OK) { c95hash_free(&hash); free(pg.list); return r; }
    memAdd(c, (long) c95hash_bytes(&hash));
    if (hash.coarsenings) c->coarsenedPages++;

    /* ---- build palettes: bucket the hash by item ---- */
    {
        uint32_t *cnt = (uint32_t *) calloc(pg.n + 1, sizeof *cnt);
        C95Color *all = (C95Color *) malloc(sizeof *all * (hash.used ? hash.used : 1));
        size_t h;
        if (!cnt || !all) { free(cnt); free(all); c95hash_free(&hash); free(pg.list); return C95_ERR_NOMEM; }
        for (h = 0; h < hash.cap; h++) if (hash.e[h].key) cnt[(hash.e[h].key >> 24) - 1 + 1]++;
        for (k = 1; k <= pg.n; k++) cnt[k] += cnt[k - 1];
        for (h = 0; h < hash.cap; h++) if (hash.e[h].key) {
            uint32_t g = (uint32_t) (hash.e[h].key >> 24) - 1;
            all[cnt[g]].rgb = (uint32_t) hash.e[h].key & 0xFFFFFF;
            all[cnt[g]].count = hash.e[h].count;
            cnt[g]++;
        }
        /* cnt[g] now = end of group g; start = end of g-1 */
        for (k = 0; k < pg.n; k++) {
            Item *it = &c->items[pg.list[k]];
            size_t startG = k ? cnt[k - 1] : 0, n = cnt[k] - startG;
            if (it->dupOf >= 0) continue;
            if (n == 0) { it->palN = 0; it->clut = -1; c->emptyItems++; continue; }
            it->pal = (uint32_t *) malloc(256 * sizeof *it->pal);
            it->palWeight = (uint32_t *) malloc(256 * sizeof *it->palWeight);
            if (!it->pal || !it->palWeight) { free(cnt); free(all); c95hash_free(&hash); free(pg.list); return C95_ERR_NOMEM; }
            /* < 256 colours: one index value is left over to mark transparency in pass 2 */
            it->quantized = (uint8_t) (n > 255 || hash.coarsenings);
            it->palN = (unsigned) c95_build_palette(all + startG, n, 255, it->pal, it->palWeight);
            /* keep only what the palette needs while this page is processed (freed after encoding) */
            {
                uint32_t *p1 = (uint32_t *) realloc(it->pal, (it->palN ? it->palN : 1) * sizeof *it->pal);
                uint32_t *p2 = (uint32_t *) realloc(it->palWeight, (it->palN ? it->palN : 1) * sizeof *it->palWeight);
                if (p1) it->pal = p1;
                if (p2) it->palWeight = p2;
                memAdd(c, (long) (2 * it->palN * sizeof *it->pal));
            }
            if (it->quantized) c->quantizedItems++;
            if (it->partialAlpha) c->partialItems++;
        }
        free(cnt); free(all);
    }

    /* ---- pass 2: indices into an in-memory block, or a temp file when over budget ---- */
    sprintf(stage, "Page %lu/%lu: pixels", (unsigned long) pageNo + 1, (unsigned long) pageCount);
    progress(c, stage, pageNo * 3 + 1, pageCount * 3);
    for (k = 0; k < pg.n; k++) {
        Item *it = &c->items[pg.list[k]];
        if (it->dupOf >= 0 || it->palN == 0) continue;
        it->idxOfs = pg.total;
        pg.total += (unsigned long) it->w * it->h;
    }
    if (pg.total) {
        unsigned long budget = c->o->maxMemory ? c->o->maxMemory / 2 : 0;
        if (!budget || pg.total <= budget) pg.buf = (uint8_t *) malloc(pg.total);
        if (pg.buf) memAdd(c, (long) pg.total);
        else {
            /* Not tmpfile(): CRTDLL creates it in the root of the current drive, which may be
             * a read-only CD. The output directory is known to be writable. */
            pg.tmp = openOut(c, "C95PAGE.TMP", "wb+");
            if (!pg.tmp) { c95hash_free(&hash); free(pg.list); return C95_ERR_IO; }
        }
        r = pagePass(&pg, texId, 2, &hash);
        if (r != C95_OK) { free(pg.buf); if (pg.tmp) { fclose(pg.tmp); removeOut(c, "C95PAGE.TMP"); } c95hash_free(&hash); free(pg.list); return r; }
    }
    memAdd(c, -(long) c95hash_bytes(&hash));
    c95hash_free(&hash);

    /* ---- encode + intern CLUTs ---- */
    sprintf(stage, "Page %lu/%lu: writing", (unsigned long) pageNo + 1, (unsigned long) pageCount);
    progress(c, stage, pageNo * 3 + 2, pageCount * 3);
    for (k = 0; k < pg.n; k++) {
        Item *it = &c->items[pg.list[k]];
        if (it->dupOf >= 0 || it->palN == 0) continue;
        it->clut = internClut(c, it->pal, it->palWeight, it->palN);
        if (it->clut < 0) { r = C95_ERR_NOMEM; break; }
        it->dataOffset = (uint32_t) ftell(sprites);
        r = encodeItem(c, &pg, it, sprites, &it->dataSize);
        if (r != C95_OK) break;
        c->totalRleBytes += it->dataSize;
        c->totalPixels += (unsigned long) it->w * it->h;
        /* colours and weights now live in the CLUT: the item needs neither any more */
        free(it->palWeight); it->palWeight = NULL;
        free(it->pal); it->pal = NULL;
        memAdd(c, -(long) (2 * it->palN * sizeof(uint32_t)));
    }
    if (pg.buf) { free(pg.buf); memAdd(c, -(long) pg.total); }
    if (pg.tmp) { fclose(pg.tmp); removeOut(c, "C95PAGE.TMP"); }
    free(pg.list);
    return r == C95_OK ? C95_OK : r;
}

/* ------------------------------------------------------------------ rooms */

typedef struct { uint32_t *v; uint32_t n, cap; } U32Set;

static int setAdd(U32Set *s, uint32_t x) {
    uint32_t i;
    for (i = 0; i < s->n; i++) if (s->v[i] == x) return 0;
    if (s->n == s->cap) {
        uint32_t cap = s->cap ? s->cap * 2 : 32;
        uint32_t *nv = (uint32_t *) realloc(s->v, cap * sizeof *nv);
        if (!nv) return -1;
        s->v = nv; s->cap = cap;
    }
    s->v[s->n++] = x;
    return 0;
}

static void addSpriteItems(Ctx *c, U32Set *s, int32_t spriteId) {
    uint32_t f;
    const Sprite *sp;
    if (spriteId < 0 || (uint32_t) spriteId >= c->dw->sprt.count) return;
    sp = &c->dw->sprt.sprites[spriteId];
    for (f = 0; f < sp->textureCount; f++)
        if (sp->tpagIndices[f] >= 0) setAdd(s, (uint32_t) sp->tpagIndices[f]);
}
static void addBgItem(Ctx *c, U32Set *s, int32_t bg) {
    if (bg < 0 || (uint32_t) bg >= c->dw->bgnd.count) return;
    if (c->dw->bgnd.backgrounds[bg].tpagIndex >= 0) setAdd(s, (uint32_t) c->dw->bgnd.backgrounds[bg].tpagIndex);
}

static int writeRooms(Ctx *c, FILE *report) {
    FILE *f = openOut(c, "ROOMS.BIN", "wb");
    DataWin *dw = c->dw;
    uint32_t ri, i, j;
    U32Set global = {0, 0, 0};
    uint32_t over256 = 0, maxColors = 0;
    if (!f) return C95_ERR_IO;

    /* fonts are drawn everywhere: their items go into every room */
    for (i = 0; i < dw->font.count; i++)
        if (dw->font.fonts[i].tpagIndex >= 0) setAdd(&global, (uint32_t) dw->font.fonts[i].tpagIndex);

    writeHeader(c, f, "C95R", dw->room.count);
    fprintf(report, "\nRooms (complete colour list per room; the renderer picks each frame's 256)\n");
    fprintf(report, "  %-28s %5s %5s %6s  %s\n", "room", "items", "cluts", "colors", "views (view -> port)");

    for (ri = 0; ri < dw->room.count; ri++) {
        Room *room = &dw->room.rooms[ri];
        U32Set items = {0, 0, 0}, cluts = {0, 0, 0};
        int loadedHere = 0;
        unsigned unionN = 0;
        C95Color *uni = NULL;
        uint32_t *rgb = NULL;
        progress(c, "Rooms", ri, dw->room.count);

        if (!room->payloadLoaded && dw->lazyLoadRooms) { DataWin_loadRoomPayload(dw, (int32_t) ri); loadedHere = 1; }
        for (i = 0; i < global.n; i++) setAdd(&items, global.v[i]);
        if (room->payloadLoaded) {
            if (room->backgrounds) for (i = 0; i < 8; i++)
                if (room->backgrounds[i].enabled) addBgItem(c, &items, room->backgrounds[i].backgroundDefinition);
            for (i = 0; i < room->tileCount; i++) {
                const RoomTile *t = &room->tiles[i];
                if (t->useSpriteDefinition) addSpriteItems(c, &items, t->backgroundDefinition);
                else addBgItem(c, &items, t->backgroundDefinition);
            }
            for (i = 0; i < room->gameObjectCount; i++) {
                int32_t od = room->gameObjects[i].objectDefinition;
                if (od >= 0 && (uint32_t) od < dw->objt.count) addSpriteItems(c, &items, dw->objt.objects[od].spriteId);
            }
        }
        for (i = 0; i < items.n; i++) {
            uint32_t it = items.v[i];
            if (it < c->nItems) {
                int32_t src = c->items[it].dupOf >= 0 ? c->items[it].dupOf : (int32_t) it;
                if (c->items[src].clut >= 0) setAdd(&cluts, (uint32_t) c->items[src].clut);
            }
        }

        /* complete union of the room's CLUT colours, weighted by pixel use, no reduction */
        {
            uint32_t total = 0;
            for (i = 0; i < cluts.n; i++) total += c->cluts[cluts.v[i]].n;
            uni = (C95Color *) malloc(sizeof *uni * (total ? total : 1));
            rgb = (uint32_t *) malloc(sizeof *rgb * (total ? total : 1));
            if (!uni || !rgb) { free(uni); free(rgb); fclose(f); return C95_ERR_NOMEM; }
            for (i = 0; i < cluts.n; i++) {
                const Clut *k = &c->cluts[cluts.v[i]];
                for (j = 0; j < k->n; j++) { uni[unionN].rgb = k->rgb[j]; uni[unionN].count = k->weight[j]; unionN++; }
            }
            if (unionN) {
                unsigned out = 0;
                c95_sort_colors(uni, unionN);
                for (i = 0; i < unionN; i++) {
                    if (out && uni[out - 1].rgb == uni[i].rgb) uni[out - 1].count += uni[i].count;
                    else uni[out++] = uni[i];
                }
                unionN = out;
            }
            for (i = 0; i < unionN; i++) rgb[i] = uni[i].rgb;
        }
        if (unionN > 65535) {
            /* remap entries are 16-bit; no real game should get near this */
            setErr(c, "room %lu uses %u colours (format limit 65535)", (unsigned long) ri, unionN);
            free(uni); free(rgb); free(items.v); free(cluts.v); fclose(f);
            return C95_ERR_ARGS;
        }
        if (unionN > 256) over256++;
        if (unionN > maxColors) maxColors = unionN;

        /* room record */
        put32(f, unionN);
        for (i = 0; i < unionN; i++) {
            fputc((int) ((rgb[i] >> 16) & 0xFF), f); fputc((int) ((rgb[i] >> 8) & 0xFF), f); fputc((int) (rgb[i] & 0xFF), f);
        }
        for (i = 0; i < unionN; i++) put32(f, uni[i].count);
        put32(f, items.n);
        for (i = 0; i < items.n; i++) put32(f, items.v[i]);
        put32(f, cluts.n);
        for (i = 0; i < cluts.n; i++) {
            const Clut *k = &c->cluts[cluts.v[i]];
            put32(f, cluts.v[i]);
            put16(f, k->n);
            for (j = 0; j < k->n; j++) {
                int e = c95_find_exact(rgb, unionN, k->rgb[j]);   /* always present: the union holds every CLUT colour */
                put16(f, (uint32_t) (e < 0 ? 0 : e));
            }
        }

        {
            char views[160]; size_t vl = 0;
            views[0] = 0;
            if (room->payloadLoaded && room->views) for (i = 0; i < 8; i++) {
                const RoomView *v = &room->views[i];
                if (!v->enabled) continue;
                if (vl < sizeof views - 40)
                    vl += (size_t) sprintf(views + vl, "%s%dx%d->%dx%d", vl ? ", " : "", (int) v->viewWidth, (int) v->viewHeight, (int) v->portWidth, (int) v->portHeight);
            }
            fprintf(report, "  %-28s %5lu %5lu %6u%s %s\n", room->name ? room->name : "?", (unsigned long) items.n,
                    (unsigned long) cluts.n, unionN, unionN > 256 ? "*" : " ", views[0] ? views : "(no views)");
        }
        free(uni); free(rgb); free(items.v); free(cluts.v);
        if (loadedHere) DataWin_freeRoomPayload(room);
    }
    free(global.v);
    fprintf(report, "  * more than 256 colours in total: %lu room(s), largest %lu. Exact as long as no single\n"
                    "    frame shows more than 256 at once.\n", (unsigned long) over256, (unsigned long) maxColors);
    if (ferror(f)) { fclose(f); setErr(c, "write error in ROOMS.BIN"); return C95_ERR_IO; }
    fclose(f);
    return C95_OK;
}

/* ------------------------------------------------------------------ main entry */

int c95_convert(DataWin *dw, const char *dataWinPath, const char *outDir,
                const C95Options *opts, char *errbuf, size_t errbufSize) {
    Ctx c;
    C95Options defaults;
    FILE *sprites = NULL, *cl = NULL, *report = NULL;
    uint32_t i, pagesWithItems = 0, pageNo = 0;
    int r = C95_OK;
    long dirAt;

    memset(&c, 0, sizeof c);
    memset(&defaults, 0, sizeof defaults);
    c.dw = dw; c.o = opts ? opts : &defaults; c.err = errbuf; c.errSize = errbufSize; c.outDir = outDir;
    if (errbuf && errbufSize) errbuf[0] = 0;
    if (!dw || !dataWinPath || !outDir) { setErr(&c, "bad arguments"); return C95_ERR_ARGS; }
    crcInit();
    c.fingerprint = c95_fingerprint(dw, dataWinPath, &c.fileSize);

    c.png = fopen(dataWinPath, "rb");
    if (!c.png) { setErr(&c, "cannot open %s", dataWinPath); return C95_ERR_IO; }

    /* ---- items ---- */
    c.nItems = dw->tpag.count;
    c.items = (Item *) calloc(c.nItems ? c.nItems : 1, sizeof *c.items);
    if (!c.items) { fclose(c.png); return C95_ERR_NOMEM; }
    memAdd(&c, (long) (c.nItems * sizeof *c.items));
    for (i = 0; i < c.nItems; i++) {
        const TexturePageItem *t = &dw->tpag.items[i];
        Item *it = &c.items[i];
        it->clut = -1; it->dupOf = -1; it->page = -1;
        if (!t->present || t->texturePageId < 0 || (uint32_t) t->texturePageId >= dw->txtr.count ||
            dw->txtr.textures[t->texturePageId].blobOffset == 0) { c.missingItems++; continue; }
        it->page = t->texturePageId;
        it->sx = t->sourceX; it->sy = t->sourceY; it->w = t->sourceWidth; it->h = t->sourceHeight;
    }
    /* items sharing a source rect share data (O(n^2) but n is a few thousand at most) */
    for (i = 0; i < c.nItems; i++) {
        uint32_t j;
        Item *a = &c.items[i];
        if (a->page < 0) continue;
        for (j = 0; j < i; j++) {
            Item *b = &c.items[j];
            if (b->dupOf < 0 && b->page == a->page && b->sx == a->sx && b->sy == a->sy && b->w == a->w && b->h == a->h) {
                a->dupOf = (int32_t) j; c.dupItems++; break;
            }
        }
    }

    /* ---- outputs ---- */
    sprites = openOut(&c, "SPRITES.BIN", "wb+");
    report = openOut(&c, "REPORT.TXT", "w");
    if (!sprites || !report) { r = C95_ERR_IO; goto done; }
    writeHeader(&c, sprites, "C95S", c.nItems);
    dirAt = ftell(sprites);
    for (i = 0; i < c.nItems; i++) { put32(sprites, 0); put32(sprites, 0); put16(sprites, 0); put16(sprites, 0); put32(sprites, 0); put32(sprites, 0); }
#define DIR_ENTRY_SIZE 20

    fprintf(report, "bs-convert95 report\n===================\n");
    fprintf(report, "data.win: %s (%lu bytes, fingerprint %08lX)\n", dataWinPath, (unsigned long) c.fileSize, (unsigned long) c.fingerprint);
    fprintf(report, "game: %s, WAD %u, GMS %lu.%lu.%lu.%lu\n", dw->gen8.name ? dw->gen8.name : "?", dw->gen8.wadVersion,
            (unsigned long) dw->gen8.major, (unsigned long) dw->gen8.minor, (unsigned long) dw->gen8.release, (unsigned long) dw->gen8.build);
    fprintf(report, "texture pages: %lu, page items: %lu, sprites: %lu, backgrounds: %lu, fonts: %lu, rooms: %lu\n",
            (unsigned long) dw->txtr.count, (unsigned long) c.nItems, (unsigned long) dw->sprt.count,
            (unsigned long) dw->bgnd.count, (unsigned long) dw->font.count, (unsigned long) dw->room.count);

    /* ---- pages ---- */
    for (i = 0; i < dw->txtr.count; i++) {
        uint32_t j;
        for (j = 0; j < c.nItems; j++) if (c.items[j].page == (int32_t) i) { pagesWithItems++; break; }
    }
    for (i = 0; i < dw->txtr.count; i++) {
        uint32_t j; int used = 0;
        for (j = 0; j < c.nItems && !used; j++) used = c.items[j].page == (int32_t) i;
        if (!used) continue;
        /* clip item rects to the page (read size from the PNG header) */
        {
            C95Png *p;
            int pr = c95png_open(&p, c.png, (long) dw->txtr.textures[i].blobOffset);
            if (pr != C95PNG_OK) { setErr(&c, "texture %lu: %s", (unsigned long) i, c95png_strerror(pr)); r = C95_ERR_PNG; goto done; }
            for (j = 0; j < c.nItems; j++) {
                Item *it = &c.items[j];
                if (it->page != (int32_t) i) continue;
                if (it->sx >= c95png_width(p) || it->sy >= c95png_height(p)) { it->w = it->h = 0; continue; }
                if ((uint32_t) it->sx + it->w > c95png_width(p)) it->w = (uint16_t) (c95png_width(p) - it->sx);
                if ((uint32_t) it->sy + it->h > c95png_height(p)) it->h = (uint16_t) (c95png_height(p) - it->sy);
            }
            c95png_close(p);
        }
        r = processPage(&c, i, sprites, pageNo++, pagesWithItems);
        if (r != C95_OK) goto done;
    }

    /* ---- sprite directory ---- */
    fseek(sprites, dirAt, SEEK_SET);
    for (i = 0; i < c.nItems; i++) {
        const Item *it = &c.items[i];
        const Item *src = it->dupOf >= 0 ? &c.items[it->dupOf] : it;
        uint32_t flags = (src->clut >= 0 ? 1u : 0u) | (src->quantized ? 2u : 0u) | (src->partialAlpha ? 4u : 0u) | (it->dupOf >= 0 ? 8u : 0u);
        put32(sprites, src->dataOffset);
        put32(sprites, src->dataSize);
        put16(sprites, src->w);
        put16(sprites, src->h);
        put32(sprites, (uint32_t) src->clut);
        put32(sprites, flags | ((uint32_t) (src->palN < 256 ? src->palN : 0) << 8));
    }
    if (ferror(sprites)) { setErr(&c, "write error in SPRITES.BIN"); r = C95_ERR_IO; goto done; }
    fclose(sprites); sprites = NULL;

    /* ---- CLUTs ---- */
    cl = openOut(&c, "CLUTS.BIN", "wb");
    if (!cl) { r = C95_ERR_IO; goto done; }
    writeHeader(&c, cl, "C95C", c.nCluts);
    for (i = 0; i < c.nCluts; i++) {
        unsigned j;
        put16(cl, c.cluts[i].n);
        for (j = 0; j < c.cluts[i].n; j++) {
            fputc((int) ((c.cluts[i].rgb[j] >> 16) & 0xFF), cl); fputc((int) ((c.cluts[i].rgb[j] >> 8) & 0xFF), cl); fputc((int) (c.cluts[i].rgb[j] & 0xFF), cl);
        }
    }
    if (ferror(cl)) { setErr(&c, "write error in CLUTS.BIN"); r = C95_ERR_IO; goto done; }
    fclose(cl); cl = NULL;

    /* ---- report: items ---- */
    fprintf(report, "\nItems: %lu converted, %lu share another item's pixels, %lu empty, %lu missing\n",
            (unsigned long) (c.nItems - c.dupItems - c.emptyItems - c.missingItems), (unsigned long) c.dupItems,
            (unsigned long) c.emptyItems, (unsigned long) c.missingItems);
    fprintf(report, "CLUTs: %lu unique\n", (unsigned long) c.nCluts);
    fprintf(report, "Pixels: %lu in item rects -> %lu bytes RLE (%.1f%%)\n", c.totalPixels, c.totalRleBytes,
            c.totalPixels ? 100.0 * (double) c.totalRleBytes / (double) c.totalPixels : 0.0);
    fprintf(report, "Quantized (more than 255 colours, approximated): %lu item(s)\n", (unsigned long) c.quantizedItems);
    fprintf(report, "Pages whose colour statistics were coarsened to fit the memory budget: %lu\n", (unsigned long) c.coarsenedPages);
    fprintf(report, "Items with partial transparency (snapped at alpha %d): %lu\n", ALPHA_THRESHOLD, (unsigned long) c.partialItems);
    {
        /* name the flagged items via their sprite/background/font */
        uint32_t s, f;
        for (s = 0; s < dw->sprt.count; s++) {
            const Sprite *sp = &dw->sprt.sprites[s];
            for (f = 0; f < sp->textureCount; f++) {
                int32_t ti = sp->tpagIndices[f];
                const Item *it;
                if (ti < 0 || (uint32_t) ti >= c.nItems) continue;
                it = c.items[ti].dupOf >= 0 ? &c.items[c.items[ti].dupOf] : &c.items[ti];
                if (it->quantized || it->partialAlpha)
                    fprintf(report, "  %-32s frame %-3lu %s%s%s\n", sp->name ? sp->name : "?", (unsigned long) f,
                            it->quantized ? "quantized " : "", it->partialAlpha ? "partial-alpha " : "",
                            it->partialAlpha ? "" : "");
            }
        }
        for (s = 0; s < dw->bgnd.count; s++) {
            int32_t ti = dw->bgnd.backgrounds[s].tpagIndex;
            const Item *it;
            if (ti < 0 || (uint32_t) ti >= c.nItems) continue;
            it = &c.items[ti];
            if (it->quantized || it->partialAlpha)
                fprintf(report, "  %-32s           %s%s\n", dw->bgnd.backgrounds[s].name ? dw->bgnd.backgrounds[s].name : "?",
                        it->quantized ? "quantized " : "", it->partialAlpha ? "partial-alpha" : "");
        }
        for (s = 0; s < dw->font.count; s++) {
            int32_t ti = dw->font.fonts[s].tpagIndex;
            const Item *it;
            if (ti < 0 || (uint32_t) ti >= c.nItems) continue;
            it = &c.items[ti];
            if (it->quantized || it->partialAlpha)
                fprintf(report, "  %-32s (font)    %s%s\n", dw->font.fonts[s].name ? dw->font.fonts[s].name : "?",
                        it->quantized ? "quantized " : "", it->partialAlpha ? "partial-alpha" : "");
        }
    }

    r = writeRooms(&c, report);
    if (r != C95_OK) goto done;
    progress(&c, "Done", 1, 1);
    fprintf(report, "\nPeak converter memory (own buffers): %lu bytes\n", c.peakMem);

done:
    if (sprites) fclose(sprites);
    if (cl) fclose(cl);
    if (report) fclose(report);
    if (c.png) fclose(c.png);
    for (i = 0; i < c.nItems; i++) { free(c.items[i].pal); free(c.items[i].palWeight); }
    free(c.items);
    for (i = 0; i < c.nCluts; i++) { free(c.cluts[i].rgb); free(c.cluts[i].weight); }
    free(c.cluts);
    return r;
}

/* ------------------------------------------------------------------ cache check */

static int checkHeader(const char *outDir, const char *name, const char magic[4], uint32_t size, uint32_t fp) {
    char path[1024];
    uint8_t b[HEADER_SIZE];
    FILE *f;
    if (strlen(outDir) + strlen(name) + 2 > sizeof path) return 0;
    strcpy(path, outDir);
    if (path[0] && path[strlen(path) - 1] != '/' && path[strlen(path) - 1] != '\\') strcat(path, C95_SEP);
    strcat(path, name);
    f = fopen(path, "rb");
    if (!f) return 0;
    if (fread(b, 1, sizeof b, f) != sizeof b) { fclose(f); return 0; }
    fclose(f);
    return memcmp(b, magic, 4) == 0 && (b[4] | (b[5] << 8)) == C95_FORMAT_VERSION && get32(b + 8) == size && get32(b + 12) == fp;
}

int c95_cacheIsValid(DataWin *dw, const char *dataWinPath, const char *outDir) {
    uint32_t size, fp = c95_fingerprint(dw, dataWinPath, &size);
    return checkHeader(outDir, "SPRITES.BIN", "C95S", size, fp) &&
           checkHeader(outDir, "CLUTS.BIN", "C95C", size, fp) &&
           checkHeader(outDir, "ROOMS.BIN", "C95R", size, fp);
}
