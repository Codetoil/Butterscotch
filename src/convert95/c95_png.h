/* c95_png: row-at-a-time PNG decoder with bounded memory.
 *
 * Reads a PNG straight from a FILE* at a given offset (e.g. a texture blob inside data.win)
 * and returns one RGBA8 row at a time. Working memory is about 2 * width * 4 bytes plus the
 * 32 KiB inflate window, independent of image height.
 *
 * Supported: bit depth 8, colour types 6 (RGBA), 2 (RGB), 0 (grey), 4 (grey+alpha) and
 * 3 (palette, with tRNS), non-interlaced. That covers what GameMaker writes (RGBA8).
 * Stops at IEND, so trailing padding after the PNG is ignored.
 *
 * C99, no allocation beyond malloc/free, ANSI stdio only (Windows 95 / CRTDLL safe). */
#ifndef C95_PNG_H
#define C95_PNG_H

#include <stdio.h>
#include <stdint.h>

typedef struct C95Png C95Png;

enum {
    C95PNG_OK = 0,
    C95PNG_EOF = 1,          /* c95png_next_row: no more rows */
    C95PNG_ERR_IO = -1,
    C95PNG_ERR_FORMAT = -2,  /* not a PNG / corrupt */
    C95PNG_ERR_UNSUPPORTED = -3,
    C95PNG_ERR_NOMEM = -4,
    C95PNG_ERR_INFLATE = -5
};

/* Opens a PNG that starts at byte `offset` of `f`. The FILE is not closed by c95png_close. */
int c95png_open(C95Png **out, FILE *f, long offset);
uint32_t c95png_width(const C95Png *p);
uint32_t c95png_height(const C95Png *p);
/* Bytes of heap memory this decoder holds (for memory budgeting). */
unsigned long c95png_memory(const C95Png *p);
/* Decodes the next row. *rgba points to width*4 bytes, valid until the next call. */
int c95png_next_row(C95Png *p, const uint8_t **rgba);
void c95png_close(C95Png *p);
const char *c95png_strerror(int err);

#endif
