/* bs-convert95: converts a GameMaker data.win's texture pages into 8-bit, palette-indexed,
 * run-length-encoded sprites plus per-room palettes, for Butterscotch's Windows 95 renderer.
 *
 * Two front ends share this core:
 *   - the host CLI (tools/bs-convert95), which parses data.win itself;
 *   - the Win95 Butterscotch build, which passes the DataWin it already loaded and runs the
 *     conversion on first start when no (valid) converted files are present.
 *
 * Memory is bounded: PNG pages are decoded row by row straight from data.win, so even a
 * 2048x2048 page needs well under 100 KB of decoder memory. C99, ANSI stdio, no W APIs.
 *
 * Output files (all little-endian, in outDir):
 *   SPRITES.BIN  per texture-page item: RLE 8-bit indices into one of the CLUTs
 *   CLUTS.BIN    deduplicated palettes (<= 256 colours each)
 *   ROOMS.BIN    per room: static palette, CLUT -> room-palette remap tables, preload list
 *   REPORT.TXT   human-readable statistics
 * See FORMAT.md for the byte layout. */
#ifndef C95_H
#define C95_H

#include "data_win.h"

#define C95_FORMAT_VERSION 1

/* Room palette layout: index 0 is always black, index 255 always white (text and fades need
 * them in every room). Slots 1 .. 254-dynamicSlots hold the room's static colours; the last
 * `dynamicSlots` before 255 stay free for colours the renderer meets at run time (sprites
 * created by code that the converter could not attribute to a room). */
#define C95_PAL_BLACK 0
#define C95_PAL_WHITE 255

typedef struct {
    /* Progress: stage is a short human-readable string; done/total count work units. */
    void (*progress)(void *user, const char *stage, unsigned long done, unsigned long total);
    void *user;
    /* Working-memory budget in bytes for the converter's own buffers (0 = unlimited).
     * When tight, colour statistics are coarsened and sprite pixels go through a temp file. */
    unsigned long maxMemory;
    /* Palette slots per room kept free for run-time colours (default 32 when 0 is passed;
     * pass C95_NO_DYNAMIC_SLOTS for none). */
    unsigned dynamicSlots;
} C95Options;

#define C95_NO_DYNAMIC_SLOTS 0xFFFFu

enum {
    C95_OK = 0,
    C95_ERR_IO = -1,
    C95_ERR_NOMEM = -2,
    C95_ERR_PNG = -3,
    C95_ERR_ARGS = -4
};

/* Converts all texture-page items of `dw`. `dataWinPath` is opened read-only to stream the
 * PNG pages (dw must have been parsed with TPAG, TXTR, SPRT, BGND, FONT, OBJT, ROOM, GEN8;
 * lazyLoadTextures and lazyLoadRooms are both fine). Returns C95_OK or a negative error;
 * `errbuf` (may be NULL) receives a message. */
int c95_convert(DataWin *dw, const char *dataWinPath, const char *outDir,
                const C95Options *opts, char *errbuf, size_t errbufSize);

/* True if outDir holds a complete conversion matching this data.win (same format version,
 * file size and texture fingerprint). */
int c95_cacheIsValid(DataWin *dw, const char *dataWinPath, const char *outDir);

/* Fingerprint of the parts of data.win the conversion depends on. */
uint32_t c95_fingerprint(DataWin *dw, const char *dataWinPath, uint32_t *outFileSize);

#endif
