/* bs-convert95 command-line front end (host or Win95 console). */
#include "c95.h"
#include "log.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

static int gQuiet = 0, gVerbose = 0;

void platformLog(const logType type, const char *format, va_list va) {
    /* The parser reports every chunk it skips at NORMAL level; show only problems unless -v. */
    if (gQuiet && type != LOG_TYPE_ERROR) return;
    if (!gVerbose && (type == LOG_TYPE_NORMAL || type == LOG_TYPE_DEBUG)) return;
    vfprintf(stderr, format, va);
}

static void onProgress(void *user, const char *stage, unsigned long done, unsigned long total) {
    (void) user;
    if (gQuiet) return;
    fprintf(stderr, "\r%-32s %3lu%%", stage, total ? done * 100 / total : 100);
    if (done == total) fputc('\n', stderr);
    fflush(stderr);
}

static void usage(void) {
    fprintf(stderr,
        "usage: bs-convert95 [options] <data.win> <output-dir>\n"
        "  -m <KiB>   working-memory budget (default: unlimited)\n"
        "  -d <n>     palette slots per room kept free for run-time colours (default 32, 0 = none)\n"
        "  -c         only check whether <output-dir> holds a valid conversion (exit 0 if so)\n"
        "  -q         quiet\n"
        "  -v         verbose (show data.win parser messages)\n");
}

int main(int argc, char **argv) {
    C95Options o;
    DataWinParserOptions po;
    DataWin *dw;
    const char *in = NULL, *out = NULL;
    int i, checkOnly = 0, r;
    char err[512];

    memset(&o, 0, sizeof o);
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-m") && i + 1 < argc) o.maxMemory = strtoul(argv[++i], NULL, 10) * 1024ul;
        else if (!strcmp(argv[i], "-d") && i + 1 < argc) {
            unsigned long d = strtoul(argv[++i], NULL, 10);
            o.dynamicSlots = d == 0 ? C95_NO_DYNAMIC_SLOTS : (unsigned) d;
        }
        else if (!strcmp(argv[i], "-c")) checkOnly = 1;
        else if (!strcmp(argv[i], "-q")) gQuiet = 1;
        else if (!strcmp(argv[i], "-v")) gVerbose = 1;
        else if (argv[i][0] == '-') { usage(); return 2; }
        else if (!in) in = argv[i];
        else if (!out) out = argv[i];
        else { usage(); return 2; }
    }
    if (!in || !out) { usage(); return 2; }
    o.progress = onProgress;

    memset(&po, 0, sizeof po);
    po.parseGen8 = po.parseSprt = po.parseBgnd = po.parseFont = po.parseObjt = true;
    po.parseRoom = po.parseTpag = po.parseStrg = po.parseTxtr = true;
    po.lazyLoadTextures = true;   /* pages are streamed from the file by the converter */
    po.lazyLoadRooms = true;      /* room payloads are loaded and freed one at a time */
    po.skipLoadingPreciseMasksForNonPreciseSprites = true;
    dw = DataWin_parse(in, po);
    if (!dw) { fprintf(stderr, "bs-convert95: could not parse %s\n", in); return 1; }

    if (checkOnly) {
        r = c95_cacheIsValid(dw, in, out);
        if (!gQuiet) fprintf(stderr, "%s\n", r ? "valid" : "missing or out of date");
        DataWin_free(dw);
        return r ? 0 : 1;
    }

    r = c95_convert(dw, in, out, &o, err, sizeof err);
    DataWin_free(dw);
    if (r != C95_OK) { fprintf(stderr, "bs-convert95: %s\n", err[0] ? err : "conversion failed"); return 1; }
    if (!gQuiet) fprintf(stderr, "bs-convert95: wrote %s (see REPORT.TXT)\n", out);
    return 0;
}
