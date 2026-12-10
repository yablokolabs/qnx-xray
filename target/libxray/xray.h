/*
 * libxray: snapshot every thread's wait state on a QNX 8.0 target and
 * analyse it as a wait-for graph (deadlock cycles, priority inversions).
 */
#ifndef XRAY_H
#define XRAY_H

#include <stddef.h>
#include <stdint.h>

typedef enum {
    XW_NONE = 0,   /* running, ready, or a state we do not model */
    XW_SEND,       /* SEND-blocked: server has not received yet */
    XW_REPLY,      /* REPLY-blocked: server received, has not replied */
    XW_MUTEX,      /* waiting on a mutex owned by another thread */
    XW_RECEIVE     /* server thread waiting for a message (idle) */
} xray_wait_kind;

typedef struct {
    int pid;
    int tid;
    int prio;          /* effective priority (after inheritance) */
    int real_prio;     /* priority before inheritance */
    unsigned state;    /* STATE_* from <sys/states.h> */
    xray_wait_kind wk;
    int dst_pid;       /* SEND/REPLY: server pid; MUTEX: own pid */
    int dst_tid;       /* MUTEX: owner tid, -1 if unknown */
    int chid;          /* SEND/REPLY/RECEIVE: channel id */
    uint64_t addr;     /* MUTEX: address of the sync object owner word */
    uint64_t blocked_ns;
    char process[48];

    /* analysis results */
    int live;          /* 1 if this thread can still make progress */
    int cycle;         /* cycle index + 1 if part of a cycle, else 0 */
} xray_thread;

typedef struct {
    int waiter;        /* thread index */
    int holder;        /* thread index */
    const char *via;   /* "mutex", "reply", "send" */
    int active;        /* a ready/running thread sits between the two priorities */
    int starver;       /* index of one such thread, -1 if none */
} xray_inversion;

typedef struct {
    xray_thread *t;
    size_t n, cap;
    int ncycles;
    xray_inversion *inv;
    size_t ninv, invcap;
    uint64_t time_ns;
    uint64_t min_block_ns; /* waits shorter than this are not reported as inversions */
} xray_snapshot;

typedef struct {
    char *buf;
    size_t len, cap;
} xray_buf;

/* Read every thread of every process (or only `only_pid` if > 0). Returns 0 on success. */
int xray_snapshot_take(xray_snapshot *s, int only_pid);
/* Compute liveness, cycles and inversions. */
void xray_analyse(xray_snapshot *s);
void xray_snapshot_free(xray_snapshot *s);

/* Writers. `what` is one of "graph", "cycles", "inversions", "summary". */
int xray_write(xray_buf *b, const xray_snapshot *s, const char *what);
void xray_buf_free(xray_buf *b);

const char *xray_state_name(unsigned state);

#endif
