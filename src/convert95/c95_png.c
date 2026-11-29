#include "c95_png.h"
#include "miniz_tinfl.h"

#include <stdlib.h>
#include <string.h>

#define INBUF_SIZE 4096

struct C95Png {
    FILE *f;
    uint32_t width, height;
    uint8_t colorType;
    unsigned bpp;              /* bytes per pixel in the PNG data */
    unsigned long stride;      /* bytes per row, without the filter byte */

    /* chunk reader */
    uint32_t idatLeft;         /* bytes left in the current IDAT chunk */
    int sawIend;

    /* inflate */
    tinfl_decompressor inflator;
    uint8_t *dict;             /* TINFL_LZ_DICT_SIZE circular output window */
    size_t dictOfs;            /* where tinfl writes next */
    size_t dictAvail;          /* decompressed bytes not yet consumed */
    size_t dictRead;           /* where we read next */
    int inflateDone;
    uint8_t inbuf[INBUF_SIZE];
    size_t inPos, inLen;

    /* rows */
    uint8_t *cur, *prev;       /* stride bytes each (filtered data, unfiltered in place) */
    uint8_t *rgba;             /* width * 4 */
    uint32_t row;

    /* palette (colour type 3) */
    uint8_t pal[256][4];
};

static uint32_t be32(const uint8_t *b) {
    return ((uint32_t) b[0] << 24) | ((uint32_t) b[1] << 16) | ((uint32_t) b[2] << 8) | b[3];
}

const char *c95png_strerror(int err) {
    switch (err) {
        case C95PNG_OK: return "ok";
        case C95PNG_EOF: return "end of image";
        case C95PNG_ERR_IO: return "read error";
        case C95PNG_ERR_FORMAT: return "not a PNG or corrupt PNG";
        case C95PNG_ERR_UNSUPPORTED: return "unsupported PNG variant";
        case C95PNG_ERR_NOMEM: return "out of memory";
        case C95PNG_ERR_INFLATE: return "corrupt compressed data";
        default: return "unknown error";
    }
}

/* Reads chunk headers until the next IDAT with data (handles PLTE/tRNS/IEND on the way). */
static int nextIdat(C95Png *p) {
    uint8_t hdr[8];
    while (p->idatLeft == 0) {
        if (p->sawIend) return 0;
        if (fread(hdr, 1, 8, p->f) != 8) return C95PNG_ERR_IO;
        uint32_t len = be32(hdr);
        if (len > 0x7FFFFFFFu) return C95PNG_ERR_FORMAT;
        if (memcmp(hdr + 4, "IDAT", 4) == 0) {
            p->idatLeft = len;
            if (len == 0 && fseek(p->f, 4, SEEK_CUR) != 0) return C95PNG_ERR_IO; /* empty IDAT: skip CRC */
            continue;
        }
        if (memcmp(hdr + 4, "IEND", 4) == 0) {
            p->sawIend = 1;
            return 0;
        }
        if (memcmp(hdr + 4, "PLTE", 4) == 0 || memcmp(hdr + 4, "tRNS", 4) == 0) {
            uint8_t buf[768];
            int isPlte = hdr[4] == 'P';
            if (len > sizeof buf) return C95PNG_ERR_FORMAT;
            if (fread(buf, 1, len, p->f) != len) return C95PNG_ERR_IO;
            if (isPlte) {
                uint32_t i, n = len / 3;
                for (i = 0; i < n; i++) {
                    p->pal[i][0] = buf[i * 3]; p->pal[i][1] = buf[i * 3 + 1]; p->pal[i][2] = buf[i * 3 + 2];
                }
            } else if (p->colorType == 3) {
                uint32_t i;
                for (i = 0; i < len && i < 256; i++) p->pal[i][3] = buf[i];
            }
            if (fseek(p->f, 4, SEEK_CUR) != 0) return C95PNG_ERR_IO; /* CRC */
            continue;
        }
        /* critical chunk we don't know -> unsupported; ancillary -> skip */
        if (!(hdr[4] & 0x20)) return C95PNG_ERR_UNSUPPORTED;
        if (fseek(p->f, (long) len + 4, SEEK_CUR) != 0) return C95PNG_ERR_IO;
    }
    return 1;
}

/* Refills the compressed input buffer from IDAT payloads. Returns bytes available, 0 at end. */
static int fillInput(C95Png *p) {
    if (p->inPos < p->inLen) return (int) (p->inLen - p->inPos);
    p->inPos = p->inLen = 0;
    int r = nextIdat(p);
    if (r <= 0) return r;
    size_t want = p->idatLeft < INBUF_SIZE ? p->idatLeft : INBUF_SIZE;
    if (fread(p->inbuf, 1, want, p->f) != want) return C95PNG_ERR_IO;
    p->inLen = want;
    p->idatLeft -= (uint32_t) want;
    if (p->idatLeft == 0 && fseek(p->f, 4, SEEK_CUR) != 0) return C95PNG_ERR_IO; /* CRC */
    return (int) want;
}

/* Copies exactly n decompressed bytes into dst, inflating as needed. */
static int readInflated(C95Png *p, uint8_t *dst, size_t n) {
    while (n > 0) {
        if (p->dictAvail > 0) {
            size_t chunk = p->dictAvail;
            size_t toEnd = TINFL_LZ_DICT_SIZE - p->dictRead;
            if (chunk > toEnd) chunk = toEnd;
            if (chunk > n) chunk = n;
            memcpy(dst, p->dict + p->dictRead, chunk);
            dst += chunk; n -= chunk;
            p->dictRead = (p->dictRead + chunk) & (TINFL_LZ_DICT_SIZE - 1);
            p->dictAvail -= chunk;
            continue;
        }
        if (p->inflateDone) return C95PNG_ERR_FORMAT; /* stream ended before all rows */

        int more = fillInput(p);
        if (more < 0) return more;
        size_t inBytes = p->inLen - p->inPos;
        /* Only write into the free part of the window: [dictOfs, end) but never past unread data.
         * Since we always drain dictAvail to 0 before inflating again, the whole window is free. */
        size_t outBytes = TINFL_LZ_DICT_SIZE - p->dictOfs;
        mz_uint32 flags = TINFL_FLAG_PARSE_ZLIB_HEADER | (more > 0 && (p->idatLeft > 0 || !p->sawIend) ? TINFL_FLAG_HAS_MORE_INPUT : 0);
        tinfl_status st = tinfl_decompress(&p->inflator, p->inbuf + p->inPos, &inBytes,
                                           p->dict, p->dict + p->dictOfs, &outBytes, flags);
        p->inPos += inBytes;
        p->dictAvail = outBytes;
        p->dictRead = p->dictOfs;
        p->dictOfs = (p->dictOfs + outBytes) & (TINFL_LZ_DICT_SIZE - 1);
        if (st == TINFL_STATUS_DONE) {
            p->inflateDone = 1;
        } else if (st < 0) {
            return C95PNG_ERR_INFLATE;
        } else if (st == TINFL_STATUS_NEEDS_MORE_INPUT && more == 0 && outBytes == 0) {
            return C95PNG_ERR_FORMAT; /* truncated */
        }
    }
    return 0;
}

int c95png_open(C95Png **out, FILE *f, long offset) {
    static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    uint8_t b[8 + 25];
    *out = NULL;
    if (fseek(f, offset, SEEK_SET) != 0) return C95PNG_ERR_IO;
    if (fread(b, 1, sizeof b, f) != sizeof b) return C95PNG_ERR_IO;
    if (memcmp(b, sig, 8) != 0 || memcmp(b + 12, "IHDR", 4) != 0 || be32(b + 8) != 13) return C95PNG_ERR_FORMAT;

    uint32_t w = be32(b + 16), h = be32(b + 20);
    uint8_t depth = b[24], ctype = b[25], comp = b[26], filt = b[27], interlace = b[28];
    unsigned bpp;
    if (w == 0 || h == 0 || w > 16384 || h > 16384) return C95PNG_ERR_FORMAT;
    if (comp != 0 || filt != 0) return C95PNG_ERR_FORMAT;
    if (depth != 8 || interlace != 0) return C95PNG_ERR_UNSUPPORTED;
    switch (ctype) {
        case 0: bpp = 1; break;
        case 2: bpp = 3; break;
        case 3: bpp = 1; break;
        case 4: bpp = 2; break;
        case 6: bpp = 4; break;
        default: return C95PNG_ERR_FORMAT;
    }

    C95Png *p = (C95Png *) calloc(1, sizeof *p);
    if (!p) return C95PNG_ERR_NOMEM;
    p->f = f;
    p->width = w; p->height = h; p->colorType = ctype; p->bpp = bpp;
    p->stride = (unsigned long) w * bpp;
    p->dict = (uint8_t *) malloc(TINFL_LZ_DICT_SIZE);
    p->cur = (uint8_t *) calloc(1, p->stride);
    p->prev = (uint8_t *) calloc(1, p->stride);
    p->rgba = (uint8_t *) malloc((size_t) w * 4);
    if (!p->dict || !p->cur || !p->prev || !p->rgba) { c95png_close(p); return C95PNG_ERR_NOMEM; }
    {
        int i;
        for (i = 0; i < 256; i++) p->pal[i][3] = 255;
    }
    tinfl_init(&p->inflator);
    /* IHDR CRC was read as part of b; file is now positioned at the next chunk header. */
    *out = p;
    return C95PNG_OK;
}

uint32_t c95png_width(const C95Png *p) { return p->width; }
uint32_t c95png_height(const C95Png *p) { return p->height; }
unsigned long c95png_memory(const C95Png *p) {
    return (unsigned long) sizeof *p + TINFL_LZ_DICT_SIZE + 2 * p->stride + (unsigned long) p->width * 4;
}

static uint8_t paeth(int a, int b, int c) {
    int pp = a + b - c;
    int pa = pp > a ? pp - a : a - pp;
    int pb = pp > b ? pp - b : b - pp;
    int pc = pp > c ? pp - c : c - pp;
    if (pa <= pb && pa <= pc) return (uint8_t) a;
    return (uint8_t) (pb <= pc ? b : c);
}

int c95png_next_row(C95Png *p, const uint8_t **rgba) {
    uint8_t ft;
    unsigned long i;
    const unsigned bpp = p->bpp;
    uint8_t *cur, *prev, *tmp;
    int r;

    if (p->row >= p->height) return C95PNG_EOF;
    if ((r = readInflated(p, &ft, 1)) != 0) return r;
    if ((r = readInflated(p, p->cur, p->stride)) != 0) return r;
    cur = p->cur; prev = p->prev;

    switch (ft) {
        case 0: break;
        case 1: for (i = bpp; i < p->stride; i++) cur[i] = (uint8_t) (cur[i] + cur[i - bpp]); break;
        case 2: for (i = 0; i < p->stride; i++) cur[i] = (uint8_t) (cur[i] + prev[i]); break;
        case 3:
            for (i = 0; i < bpp; i++) cur[i] = (uint8_t) (cur[i] + (prev[i] >> 1));
            for (; i < p->stride; i++) cur[i] = (uint8_t) (cur[i] + ((cur[i - bpp] + prev[i]) >> 1));
            break;
        case 4:
            for (i = 0; i < bpp; i++) cur[i] = (uint8_t) (cur[i] + paeth(0, prev[i], 0));
            for (; i < p->stride; i++) cur[i] = (uint8_t) (cur[i] + paeth(cur[i - bpp], prev[i], prev[i - bpp]));
            break;
        default: return C95PNG_ERR_FORMAT;
    }

    /* expand to RGBA */
    {
        uint8_t *o = p->rgba;
        uint32_t x, w = p->width;
        switch (p->colorType) {
            case 6: memcpy(o, cur, (size_t) w * 4); break;
            case 2: for (x = 0; x < w; x++) { o[0] = cur[x*3]; o[1] = cur[x*3+1]; o[2] = cur[x*3+2]; o[3] = 255; o += 4; } break;
            case 0: for (x = 0; x < w; x++) { o[0] = o[1] = o[2] = cur[x]; o[3] = 255; o += 4; } break;
            case 4: for (x = 0; x < w; x++) { o[0] = o[1] = o[2] = cur[x*2]; o[3] = cur[x*2+1]; o += 4; } break;
            case 3: for (x = 0; x < w; x++) { memcpy(o, p->pal[cur[x]], 4); o += 4; } break;
        }
    }

    tmp = p->prev; p->prev = p->cur; p->cur = tmp;   /* this row becomes "previous" */
    p->row++;
    *rgba = p->rgba;
    return C95PNG_OK;
}

void c95png_close(C95Png *p) {
    if (!p) return;
    free(p->dict); free(p->cur); free(p->prev); free(p->rgba);
    free(p);
}
