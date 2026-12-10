/*
 * xrayd: QNX resource manager that serves the wait-for graph as files.
 *
 *   /dev/xray/graph       JSON: every thread, wait edge, cycle and inversion
 *   /dev/xray/cycles      JSON: deadlock cycles and threads stuck behind them
 *   /dev/xray/inversions  JSON: priority inversions
 *   /dev/xray/summary     text: findings for humans
 *
 * Every open() takes a fresh snapshot, so `cat /dev/xray/cycles` always shows
 * the system as it is now. Any tool, shell script or agent can read it.
 */
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct xray_attr;
struct xray_ocb;
#define IOFUNC_ATTR_T struct xray_attr
#define IOFUNC_OCB_T struct xray_ocb
#include <sys/dispatch.h>
#include <sys/iofunc.h>
#include <sys/procmgr.h>

#include "xray.h"

struct xray_attr {
    iofunc_attr_t hdr;
    const char *what;
};

struct xray_ocb {
    iofunc_ocb_t hdr;
    xray_buf buf;
};

static uint64_t min_block_ns = 100 * 1000000ull;

static struct xray_ocb *ocb_calloc(resmgr_context_t *ctp, struct xray_attr *attr) {
    struct xray_ocb *ocb = calloc(1, sizeof *ocb);
    if (!ocb) return NULL;
    xray_snapshot s = {0};
    s.min_block_ns = min_block_ns;
    if (xray_snapshot_take(&s, 0) == 0) {
        xray_analyse(&s);
        xray_write(&ocb->buf, &s, attr->what);
    }
    xray_snapshot_free(&s);
    return ocb;
}

static void ocb_free(struct xray_ocb *ocb) {
    xray_buf_free(&ocb->buf);
    free(ocb);
}

static int io_read(resmgr_context_t *ctp, io_read_t *msg, struct xray_ocb *ocb) {
    int status = iofunc_read_verify(ctp, msg, &ocb->hdr, NULL);
    if (status != EOK) return status;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) return ENOSYS;

    size_t off = (size_t)ocb->hdr.offset;
    size_t left = off < ocb->buf.len ? ocb->buf.len - off : 0;
    size_t want = _IO_READ_GET_NBYTES(msg);
    size_t n = left < want ? left : want;
    _IO_SET_READ_NBYTES(ctp, n);
    ocb->hdr.offset += n;
    return _RESMGR_PTR(ctp, ocb->buf.buf + off, n);
}

static const char *names[] = {"graph", "cycles", "inversions", "summary"};
#define NFILES (sizeof names / sizeof names[0])

int main(int argc, char **argv) {
    int foreground = 0;
    const char *base = "/dev/xray";
    int opt;
    while ((opt = getopt(argc, argv, "fm:p:")) != -1) {
        switch (opt) {
        case 'f': foreground = 1; break;
        case 'm': min_block_ns = (uint64_t)atol(optarg) * 1000000ull; break;
        case 'p': base = optarg; break;
        default:
            fprintf(stderr, "usage: xrayd [-f] [-m min_block_ms] [-p /dev/xray]\n");
            return 2;
        }
    }

    dispatch_t *dpp = dispatch_create();
    if (!dpp) { perror("dispatch_create"); return 1; }

    static resmgr_connect_funcs_t connect_funcs;
    static resmgr_io_funcs_t io_funcs;
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs, _RESMGR_IO_NFUNCS, &io_funcs);
    io_funcs.read = (int (*)(resmgr_context_t *, io_read_t *, void *))io_read;

    static iofunc_funcs_t ocb_funcs = {.nfuncs = _IOFUNC_NFUNCS, .ocb_calloc = ocb_calloc, .ocb_free = ocb_free};
    static iofunc_mount_t mount = {.funcs = &ocb_funcs};
    static struct xray_attr attrs[NFILES];

    resmgr_attr_t rattr;
    memset(&rattr, 0, sizeof rattr);
    rattr.nparts_max = 1;
    rattr.msg_max_size = 2048;

    for (size_t i = 0; i < NFILES; i++) {
        char path[PATH_MAX];
        snprintf(path, sizeof path, "%s/%s", base, names[i]);
        iofunc_attr_init(&attrs[i].hdr, S_IFREG | 0444, NULL, NULL);
        attrs[i].hdr.mount = &mount;
        attrs[i].what = names[i];
        if (resmgr_attach(dpp, &rattr, path, _FTYPE_ANY, 0, &connect_funcs, &io_funcs, &attrs[i]) == -1) {
            fprintf(stderr, "xrayd: resmgr_attach %s: %s\n", path, strerror(errno));
            return 1;
        }
    }

    if (!foreground && procmgr_daemon(EXIT_SUCCESS, 0) == -1) {
        perror("procmgr_daemon");
        return 1;
    }

    dispatch_context_t *ctp = dispatch_context_alloc(dpp);
    if (!ctp) { perror("dispatch_context_alloc"); return 1; }
    for (;;) {
        if (dispatch_block(ctp) == NULL) continue;
        dispatch_handler(ctp);
    }
}
