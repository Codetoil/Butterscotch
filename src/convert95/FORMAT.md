# bs-convert95 output format (version 2)

`bs-convert95` turns a GameMaker `data.win`'s texture pages into 8-bit, palette-indexed,
run-length-encoded images plus per-room palettes, for the Windows 95 renderer (DirectDraw,
640×480×8, one 256-colour hardware palette). It reads `data.win` through Butterscotch's own
parser and streams each PNG page row by row, so it runs on a 16 MB Windows 95 machine as well
as on a modern host.

All integers are little-endian. Every file starts with the same 20-byte header:

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | magic: `C95S`, `C95C` or `C95R` |
| 4 | 2 | format version (2) |
| 6 | 2 | reserved (0) |
| 8 | 4 | size of the `data.win` the files were made from |
| 12 | 4 | fingerprint (CRC-32 over the file size, texture blob offsets/sizes, texture-page-item rects and page ids, room count) |
| 16 | 4 | record count |

`c95_cacheIsValid()` compares version, size and fingerprint of all three `.BIN` files with the
current `data.win`; any mismatch means "convert again".

## SPRITES.BIN (`C95S`)

Count = number of texture-page items (TPAG entries) in `data.win`, so item *i* here is TPAG *i*.
After the header comes a directory of `count` entries of 20 bytes:

| Size | Field |
|---|---|
| 4 | offset of the item's data block (from the start of the file) |
| 4 | size of the data block |
| 2 | width (the TPAG *source* width; trim offsets and bounding box stay in `data.win`) |
| 2 | height |
| 4 | CLUT id (index into CLUTS.BIN), or -1 if the item has no visible pixels |
| 4 | flags: bit 0 has data, bit 1 colours approximated (median cut or coarsened statistics), bit 2 had partially transparent pixels (snapped at alpha 128), bit 3 shares another item's pixels (same source rect); bits 8–15: CLUT size if < 256 |

Items that share a source rectangle point at the same data block.

### Data block

```
uint32 rowOffset[height]      offset of each row's runs, from the start of the block
row 0 runs, row 1 runs, ...
```

A row is a sequence of runs, ended by the pair `0, 0`:

```
uint8 skip      transparent pixels before this run
uint8 len       opaque pixels in this run
uint8 index[len]  CLUT indices
```

`skip` and `len` are at most 255. A longer transparent stretch is written as `255, 0` pairs
followed by the remainder. Transparent pixels at the end of a row are not written, so a fully
transparent row is just `0, 0`. Pixels with alpha below 128 are transparent; everything else
is opaque with its RGB colour. The renderer blits a row by skipping and copying runs, and
`rowOffset` allows vertical clipping without decoding the rows above.

## CLUTS.BIN (`C95C`)

Count = number of CLUTs. Each CLUT is

```
uint16 n            1..256 colours
uint8  rgb[n][3]
```

Colours are sorted ascending by `0xRRGGBB`, so items with the same colour set share a CLUT.
An item uses only the indices of its own CLUT.

## ROOMS.BIN (`C95R`)

Count = number of rooms. Each room record:

```
uint32 colorCount             every distinct colour the room's known items use (no reduction)
uint8  rgb[colorCount][3]     sorted ascending by 0xRRGGBB
uint32 weight[colorCount]     pixels of that colour across the room's items (for prioritising)
uint32 itemCount              texture-page items the room is known to use (preload list)
uint32 item[itemCount]
uint32 clutCount
repeat clutCount times:
    uint32 clutId
    uint16 n                  = that CLUT's size
    uint16 colorIndex[n]      CLUT index -> index into this room's colour list (exact match)
```

The colour list is **not** cut to 256: choosing which colours occupy the 256 hardware palette
entries is the renderer's job, per frame, since a frame usually shows far fewer colours than
the whole room. `colorIndex` lets the renderer treat equal colours from different CLUTs as one.
The format allows up to 65535 colours per room; the converter fails with an error beyond that.

A room's item list comes from its enabled backgrounds, its tiles, the sprites of the instances
placed in it, and every font (fonts are drawn everywhere).

**Sprites created by code at run time are not known to the converter.** Their CLUTs have no
entry in the room record, and the renderer handles their colours at run time.

(Version 1 cut each room to a fixed static palette with reserved run-time slots; version 2
replaces that with the complete list.)

## REPORT.TXT

Human-readable: game and file info, item and CLUT counts, RLE size, the sprites/backgrounds/
fonts whose colours were approximated or had partial transparency, and per room the number of
items, CLUTs and colours (marked when above 256) and its views (view → port size).
