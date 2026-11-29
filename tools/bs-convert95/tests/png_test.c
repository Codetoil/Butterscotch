/* Decodes each PNG with c95_png (streaming) and stb_image (whole image); requires identical RGBA. */
#include "c95_png.h"
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
int main(int argc, char **argv) {
    int i, fails = 0;
    for (i = 1; i < argc; i++) {
        long offset = 0;
        char path[1024]; strncpy(path, argv[i], sizeof path - 1); path[sizeof path - 1] = 0;
        char *at = strchr(path, '@'); if (at) { *at = 0; offset = atol(at + 1); }
        FILE *f = fopen(path, "rb");
        if (!f) { printf("FAIL %s: open\n", argv[i]); fails++; continue; }
        /* reference: stb_image on the PNG bytes starting at offset */
        fseek(f, 0, SEEK_END); long sz = ftell(f) - offset; fseek(f, offset, SEEK_SET);
        unsigned char *buf = malloc(sz); fread(buf, 1, sz, f);
        int w, h, n; unsigned char *ref = stbi_load_from_memory(buf, (int) sz, &w, &h, &n, 4);
        free(buf);
        C95Png *p; int r = c95png_open(&p, f, offset);
        if (r != C95PNG_OK) { printf("FAIL %s: open %s\n", argv[i], c95png_strerror(r)); fails++; fclose(f); continue; }
        if (!ref) { /* reference rejected it: c95 must fail cleanly too (no crash, no hang) */
            const uint8_t *rr; uint32_t yy = 0;
            while ((r = c95png_next_row(p, &rr)) == C95PNG_OK) yy++;
            printf("%s %s: stb rejects; c95 %s after %u rows\n", r == C95PNG_EOF ? "SOFT" : "ok  ", argv[i], c95png_strerror(r), yy);
            c95png_close(p); fclose(f); continue;
        }
        if ((uint32_t) w != c95png_width(p) || (uint32_t) h != c95png_height(p)) { printf("FAIL %s: size\n", argv[i]); fails++; c95png_close(p); stbi_image_free(ref); fclose(f); continue; }
        const uint8_t *row; uint32_t y = 0; long bad = -1;
        while ((r = c95png_next_row(p, &row)) == C95PNG_OK) {
            if (bad < 0 && memcmp(row, ref + (size_t) y * w * 4, (size_t) w * 4) != 0) bad = y;
            y++;
        }
        if (r != C95PNG_EOF) printf("FAIL %s: row %u: %s\n", argv[i], y, c95png_strerror(r)), fails++;
        else if (bad >= 0) printf("FAIL %s: mismatch at row %ld\n", argv[i], bad), fails++;
        else if (y != (uint32_t) h) printf("FAIL %s: %u rows of %d\n", argv[i], y, h), fails++;
        else printf("ok   %s  %dx%d  decoder memory %lu bytes\n", argv[i], w, h, c95png_memory(p));
        c95png_close(p); stbi_image_free(ref); fclose(f);
    }
    printf("%d failure(s)\n", fails);
    return fails != 0;
}
