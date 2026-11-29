# bs-convert95

Converts a GameMaker `data.win`'s texture pages into 8-bit, palette-indexed, run-length-encoded
images and per-room palettes for Butterscotch's Windows 95 renderer. The core lives in
`../../convert95` (format: `../../convert95`); this directory holds the command-line front
end and the tests.

Every player converts their own copy of the game: neither `data.win` nor the converted files are
ever distributed.

## Building

```sh
# host tool
cmake -S . -B build -DPLATFORM=cli -DBACKEND=noop -DAUDIO_BACKEND=none -DVIDEO_BACKEND=none \
      -DENABLE_LEGACY_GL=OFF -DENABLE_MODERN_GL=OFF -DENABLE_NOOP_RENDERER=ON -DBUILD_CONVERT95_TOOL=ON
cmake --build build --target bs-convert95
```

`-DENABLE_CONVERT95=ON` builds the converter into the runner instead: `butterscotch --convert95 <dir>
data.win` converts on startup when `<dir>` holds no valid conversion for that `data.win`, reusing the
DataWin the runner already parsed. 95dev's `butterscotch-win95` wrapper enables both for Windows 95.

## Usage

```
bs-convert95 [options] <data.win> <output-dir>
  -m <KiB>   working-memory budget (default: unlimited)
  -d <n>     palette slots per room kept free for run-time colours (default 32, 0 = none)
  -c         only check whether <output-dir> holds a valid conversion (exit 0 if so)
  -q / -v    quiet / show data.win parser messages
```

The output directory must exist. Peak memory is small (a 2048×2048 page decodes in about 70 KB);
with `-m`, colour statistics are coarsened and sprite pixels go through a temp file in the output
directory when a page would not fit.

## Tests (no proprietary data needed)

`tests/` builds a synthetic GameMaker 1.4 (bytecode 16) `data.win` with UndertaleModTool's CLI and
checks the converter against it:

```sh
cd tools/bs-convert95/tests
python3 gen_assets.py                                   # pages + manifest.json (needs Pillow)
UndertaleModCli new -o blank.win
TESTDATA_DIR=$PWD UndertaleModCli load blank.win -s build_testwin.csx -o test.win
mkdir out && ../../../build/bs-convert95 test.win out
python3 verify.py out .                                 # independent reader: masks/colours/rooms
```

`png_test.c` checks the streaming PNG decoder byte for byte against `stb_image` (build it against
`../../convert95`, `vendor/miniz/miniz_tinfl.c` and `vendor/stb/image`).

The test set covers: a 2-colour sprite, trimmed multi-frame sprites, a 4096-colour gradient
(median cut), soft alpha edges, two sprites with identical colours (CLUT sharing), 40 sprites with
random colours in one room (room palette over budget), backgrounds and tiles, pages of
2048×2048, 1024×2048 and 512×512, and PNGs using all five row filters with split IDAT chunks.
