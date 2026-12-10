/* xray: print the wait-for graph of this QNX system. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "xray.h"

static void usage(void) {
    fprintf(stderr,
            "usage: xray [graph|cycles|inversions|summary] [-p pid] [-m min_block_ms]\n"
            "  graph       every thread, wait edge, cycle and inversion (JSON)\n"
            "  cycles      deadlock cycles and threads stuck behind them (JSON)\n"
            "  inversions  priority inversions (JSON)\n"
            "  summary     human-readable findings (default)\n");
}

int main(int argc, char **argv) {
    const char *what = "summary";
    int pid = 0;
    long min_block_ms = 100;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-p") && i + 1 < argc) pid = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-m") && i + 1 < argc) min_block_ms = atol(argv[++i]);
        else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) { usage(); return 0; }
        else if (argv[i][0] != '-') what = argv[i];
        else { usage(); return 2; }
    }

    xray_snapshot s = {0};
    s.min_block_ns = (uint64_t)min_block_ms * 1000000ull;
    if (xray_snapshot_take(&s, pid) != 0) {
        perror("xray: snapshot");
        return 1;
    }
    xray_analyse(&s);

    xray_buf b = {0};
    if (xray_write(&b, &s, what) != 0) {
        usage();
        return 2;
    }
    fwrite(b.buf, 1, b.len, stdout);
    int rc = (s.ncycles || s.ninv) ? 3 : 0;
    xray_buf_free(&b);
    xray_snapshot_free(&s);
    return rc;
}
