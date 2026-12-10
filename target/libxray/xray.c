/*
 * libxray: wait-for graph of a running QNX system.
 *
 * Edges come from procfs (DCMD_PROC_TIDSTATUS):
 *   SEND/REPLY  -> blocked.connect.pid is the server process
 *   MUTEX       -> blocked.sync.id is the address of the mutex owner word in
 *                  the waiter's address space; its low 16 bits are the owner tid
 *
 * A thread that waits on a message is waiting for *some* thread of the server
 * process, so message edges are OR-waits. A thread is deadlocked when no
 * thread it waits on (transitively) can make progress. Liveness is computed
 * as a fixed point, so a server with a free RECEIVE thread never produces a
 * false deadlock.
 */
#include "xray.h"

#include <dirent.h>
#include <devctl.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/procfs.h>
#include <sys/states.h>
#include <time.h>
#include <unistd.h>

#define OWNER_TID_MASK 0xffffu

static const char *state_names[] = {
    "DEAD", "RUNNING", "READY", "STOPPED", "SEND", "RECEIVE", "REPLY",
    "MQ_SEND", "MQ_RECEIVE", "WAITPAGE", "SIGSUSPEND", "SIGWAITINFO",
    "NANOSLEEP", "MUTEX", "CONDVAR", "JOIN", "INTR", "SEM", "WAITCTX",
    "RWLOCK_READ", "RWLOCK_WRITE", "BARRIER", "PIPE", "?23", "CREATE",
    "DESTROY", "MUON_MUTEX", "TRACEBUFFER", "INTR_ATTACH_EV"};

const char *xray_state_name(unsigned state) {
    if (state < sizeof state_names / sizeof state_names[0]) return state_names[state];
    return "UNKNOWN";
}

static int push_thread(xray_snapshot *s, const xray_thread *t) {
    if (s->n == s->cap) {
        size_t nc = s->cap ? s->cap * 2 : 256;
        xray_thread *p = realloc(s->t, nc * sizeof *p);
        if (!p) return -1;
        s->t = p;
        s->cap = nc;
    }
    s->t[s->n++] = *t;
    return 0;
}

static void read_process_name(int pid, char *out, size_t outlen) {
    char path[64], buf[256];
    snprintf(path, sizeof path, "/proc/%d/exefile", pid);
    out[0] = 0;
    int fd = open(path, O_RDONLY);
    if (fd < 0) return;
    ssize_t n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0) return;
    buf[n] = 0;
    char *end = buf + strcspn(buf, " \n");
    *end = 0;
    char *base = strrchr(buf, '/');
    snprintf(out, outlen, "%.47s", base ? base + 1 : buf);
}

static int read_mutex_owner(int pid, uint64_t addr) {
    char path[64];
    unsigned owner = 0;
    snprintf(path, sizeof path, "/proc/%d/as", pid);
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    ssize_t n = pread(fd, &owner, sizeof owner, (off_t)addr);
    close(fd);
    if (n != (ssize_t)sizeof owner || owner == 0) return -1;
    return (int)(owner & OWNER_TID_MASK);
}

static void snapshot_process(xray_snapshot *s, int pid) {
    char path[64];
    snprintf(path, sizeof path, "/proc/%d/ctl", pid);
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        snprintf(path, sizeof path, "/proc/%d/as", pid);
        fd = open(path, O_RDONLY);
    }
    if (fd < 0) return; /* process exited or no permission */

    char name[48];
    read_process_name(pid, name, sizeof name);

    procfs_status st;
    for (int tid = 1;; tid = st.tid + 1) {
        memset(&st, 0, sizeof st);
        st.tid = tid;
        if (devctl(fd, DCMD_PROC_TIDSTATUS, &st, sizeof st, NULL) != EOK) break;
        if (st.tid < tid) break;

        xray_thread t;
        memset(&t, 0, sizeof t);
        t.pid = pid;
        t.tid = st.tid;
        t.prio = st.priority;
        t.real_prio = st.real_priority;
        t.state = st.state;
        t.blocked_ns = st.nsec_since_block;
        t.dst_tid = -1;
        snprintf(t.process, sizeof t.process, "%s", name);

        switch (st.state) {
        case STATE_SEND:
        case STATE_REPLY:
            t.wk = st.state == STATE_SEND ? XW_SEND : XW_REPLY;
            t.dst_pid = st.blocked.connect.pid;
            t.chid = st.blocked.connect.chid;
            break;
        case STATE_MUTEX:
            t.wk = XW_MUTEX;
            t.dst_pid = pid;
            t.addr = (uint64_t)st.blocked.sync.id;
            t.dst_tid = read_mutex_owner(pid, t.addr);
            break;
        case STATE_RECEIVE:
            t.wk = XW_RECEIVE;
            t.chid = st.blocked.channel.chid;
            break;
        default:
            t.wk = XW_NONE;
        }
        if (push_thread(s, &t) != 0) break;
    }
    close(fd);
}

int xray_snapshot_take(xray_snapshot *s, int only_pid) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    s->time_ns = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
    if (only_pid > 0) {
        snapshot_process(s, only_pid);
        return 0;
    }
    DIR *d = opendir("/proc");
    if (!d) return -1;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        char *end;
        long pid = strtol(e->d_name, &end, 10);
        if (*end || pid <= 0) continue;
        snapshot_process(s, (int)pid);
    }
    closedir(d);
    return 0;
}

void xray_snapshot_free(xray_snapshot *s) {
    free(s->t);
    free(s->inv);
    memset(s, 0, sizeof *s);
}

/* ---- analysis ---------------------------------------------------------- */

static int find_thread(const xray_snapshot *s, int pid, int tid) {
    for (size_t i = 0; i < s->n; i++)
        if (s->t[i].pid == pid && s->t[i].tid == tid) return (int)i;
    return -1;
}

static int process_exists(const xray_snapshot *s, int pid) {
    for (size_t i = 0; i < s->n; i++)
        if (s->t[i].pid == pid) return 1;
    return 0;
}

/* Threads of the server that could be handling (or will handle) the message. */
static int is_busy_server_thread(const xray_thread *t) {
    return t->wk != XW_RECEIVE;
}

/*
 * Successors of thread i in the wait-for graph. Returns the count written to
 * out (bounded by max). *free_server is set when a server has a thread idle
 * in RECEIVE on the requested channel (SEND) or the reply could come from any
 * idle thread (REPLY with no busy thread), which makes the waiter live.
 */
static int successors(const xray_snapshot *s, int i, int *out, int max, int *free_server) {
    const xray_thread *t = &s->t[i];
    int n = 0;
    *free_server = 0;
    switch (t->wk) {
    case XW_MUTEX: {
        int o = t->dst_tid >= 0 ? find_thread(s, t->pid, t->dst_tid) : -1;
        if (o >= 0 && n < max) out[n++] = o;
        break;
    }
    case XW_SEND:
    case XW_REPLY: {
        int busy = 0;
        for (size_t j = 0; j < s->n; j++) {
            const xray_thread *u = &s->t[j];
            if (u->pid != t->dst_pid) continue;
            if (t->wk == XW_SEND && u->wk == XW_RECEIVE && u->chid == t->chid) *free_server = 1;
            if (is_busy_server_thread(u)) {
                busy++;
                if (n < max) out[n++] = (int)j;
            }
        }
        if (t->wk == XW_REPLY && busy == 0) *free_server = 1;
        break;
    }
    default:
        break;
    }
    return n;
}

static int is_modeled_wait(const xray_snapshot *s, const xray_thread *t) {
    if (t->wk == XW_MUTEX) return t->dst_tid >= 0;
    if (t->wk == XW_SEND || t->wk == XW_REPLY) {
        /* procnto (pid 1) and vanished servers are treated as able to answer */
        return t->dst_pid != 1 && process_exists(s, t->dst_pid);
    }
    return 0;
}

#define MAXSUCC 256

static void compute_liveness(xray_snapshot *s) {
    int succ[MAXSUCC];
    for (size_t i = 0; i < s->n; i++) s->t[i].live = !is_modeled_wait(s, &s->t[i]);
    for (size_t i = 0; i < s->n; i++) {
        int fs;
        if (s->t[i].live) continue;
        successors(s, (int)i, succ, MAXSUCC, &fs);
        if (fs) s->t[i].live = 1;
    }
    int changed = 1;
    while (changed) {
        changed = 0;
        for (size_t i = 0; i < s->n; i++) {
            if (s->t[i].live) continue;
            int fs;
            int k = successors(s, (int)i, succ, MAXSUCC, &fs);
            for (int j = 0; j < k; j++) {
                if (s->t[succ[j]].live) {
                    s->t[i].live = 1;
                    changed = 1;
                    break;
                }
            }
        }
    }
}

/* Tarjan SCC restricted to non-live threads. */
typedef struct {
    int *index, *low, *stack, *onstack;
    int sp, counter;
} tarjan_t;

static void strongconnect(xray_snapshot *s, tarjan_t *tj, int v) {
    int succ[MAXSUCC], fs;
    tj->index[v] = tj->low[v] = tj->counter++;
    tj->stack[tj->sp++] = v;
    tj->onstack[v] = 1;
    int k = successors(s, v, succ, MAXSUCC, &fs);
    for (int j = 0; j < k; j++) {
        int w = succ[j];
        if (s->t[w].live) continue;
        if (tj->index[w] < 0) {
            strongconnect(s, tj, w);
            if (tj->low[w] < tj->low[v]) tj->low[v] = tj->low[w];
        } else if (tj->onstack[w] && tj->index[w] < tj->low[v]) {
            tj->low[v] = tj->index[w];
        }
    }
    if (tj->low[v] != tj->index[v]) return;

    int start = tj->sp;
    do { start--; } while (tj->stack[start] != v);
    int size = tj->sp - start;
    int selfloop = 0;
    if (size == 1) {
        k = successors(s, v, succ, MAXSUCC, &fs);
        for (int j = 0; j < k; j++) if (succ[j] == v) selfloop = 1;
    }
    if (size > 1 || selfloop) {
        s->ncycles++;
        for (int i = start; i < tj->sp; i++) s->t[tj->stack[i]].cycle = s->ncycles;
    }
    for (int i = start; i < tj->sp; i++) tj->onstack[tj->stack[i]] = 0;
    tj->sp = start;
}

static void find_cycles(xray_snapshot *s) {
    int n = (int)s->n;
    if (n == 0) return;
    tarjan_t tj;
    tj.index = malloc(n * sizeof(int));
    tj.low = malloc(n * sizeof(int));
    tj.stack = malloc(n * sizeof(int));
    tj.onstack = calloc(n, sizeof(int));
    tj.sp = tj.counter = 0;
    if (!tj.index || !tj.low || !tj.stack || !tj.onstack) goto out;
    for (int i = 0; i < n; i++) tj.index[i] = -1;
    for (int i = 0; i < n; i++)
        if (!s->t[i].live && tj.index[i] < 0) strongconnect(s, &tj, i);
out:
    free(tj.index);
    free(tj.low);
    free(tj.stack);
    free(tj.onstack);
}

static void push_inversion(xray_snapshot *s, const xray_inversion *v) {
    if (s->ninv == s->invcap) {
        size_t nc = s->invcap ? s->invcap * 2 : 16;
        xray_inversion *p = realloc(s->inv, nc * sizeof *p);
        if (!p) return;
        s->inv = p;
        s->invcap = nc;
    }
    s->inv[s->ninv++] = *v;
}

static void find_inversions(xray_snapshot *s) {
    int succ[MAXSUCC], fs;
    for (size_t i = 0; i < s->n; i++) {
        const xray_thread *w = &s->t[i];
        if (!is_modeled_wait(s, w) || w->blocked_ns < s->min_block_ns) continue;
        int k = successors(s, (int)i, succ, MAXSUCC, &fs);
        if (k == 0 || fs) continue;
        /* The waiter is served by its best-placed holder: inversion only if all are below it. */
        int best = succ[0];
        for (int j = 1; j < k; j++)
            if (s->t[succ[j]].prio > s->t[best].prio) best = succ[j];
        const xray_thread *h = &s->t[best];
        if (h->prio >= w->prio) continue;

        xray_inversion v = {(int)i, best,
                            w->wk == XW_MUTEX ? "mutex" : w->wk == XW_REPLY ? "reply" : "send", 0, -1};
        for (size_t m = 0; m < s->n; m++) {
            const xray_thread *u = &s->t[m];
            if ((u->state == STATE_RUNNING || u->state == STATE_READY) && u->prio > h->prio &&
                u->prio < w->prio) {
                v.active = 1;
                v.starver = (int)m;
                break;
            }
        }
        push_inversion(s, &v);
    }
}

void xray_analyse(xray_snapshot *s) {
    s->ncycles = 0;
    s->ninv = 0;
    for (size_t i = 0; i < s->n; i++) s->t[i].cycle = 0;
    compute_liveness(s);
    find_cycles(s);
    find_inversions(s);
}

/* ---- writers ----------------------------------------------------------- */

static int bprintf(xray_buf *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

#include <stdarg.h>
static int bprintf(xray_buf *b, const char *fmt, ...) {
    for (;;) {
        size_t room = b->cap - b->len;
        va_list ap;
        va_start(ap, fmt);
        int n = b->buf ? vsnprintf(b->buf + b->len, room, fmt, ap) : -1;
        va_end(ap);
        if (b->buf && n >= 0 && (size_t)n < room) {
            b->len += (size_t)n;
            return 0;
        }
        size_t nc = b->cap ? b->cap * 2 : 4096;
        while (b->buf && n >= 0 && nc - b->len <= (size_t)n) nc *= 2;
        char *p = realloc(b->buf, nc);
        if (!p) return -1;
        b->buf = p;
        b->cap = nc;
    }
}

void xray_buf_free(xray_buf *b) {
    free(b->buf);
    memset(b, 0, sizeof *b);
}

static void json_ref(xray_buf *b, const xray_thread *t) {
    bprintf(b, "{\"pid\":%d,\"tid\":%d,\"process\":\"%s\",\"prio\":%d,\"real_prio\":%d,\"state\":\"%s\"}",
            t->pid, t->tid, t->process, t->prio, t->real_prio, xray_state_name(t->state));
}

static const char *wait_kind_name(xray_wait_kind k) {
    switch (k) {
    case XW_SEND: return "send";
    case XW_REPLY: return "reply";
    case XW_MUTEX: return "mutex";
    case XW_RECEIVE: return "receive";
    default: return "none";
    }
}

static void json_threads(xray_buf *b, const xray_snapshot *s) {
    bprintf(b, "\"threads\":[");
    for (size_t i = 0; i < s->n; i++) {
        const xray_thread *t = &s->t[i];
        bprintf(b, "%s{\"pid\":%d,\"tid\":%d,\"process\":\"%s\",\"prio\":%d,\"real_prio\":%d,"
                   "\"state\":\"%s\",\"blocked_ms\":%llu,\"live\":%s",
                i ? "," : "", t->pid, t->tid, t->process, t->prio, t->real_prio,
                xray_state_name(t->state), (unsigned long long)(t->blocked_ns / 1000000ull),
                t->live ? "true" : "false");
        if (t->wk != XW_NONE) {
            bprintf(b, ",\"wait\":{\"kind\":\"%s\"", wait_kind_name(t->wk));
            if (t->wk == XW_SEND || t->wk == XW_REPLY)
                bprintf(b, ",\"pid\":%d,\"chid\":%d", t->dst_pid, t->chid);
            else if (t->wk == XW_MUTEX)
                bprintf(b, ",\"owner_tid\":%d,\"addr\":\"0x%llx\"", t->dst_tid, (unsigned long long)t->addr);
            else if (t->wk == XW_RECEIVE)
                bprintf(b, ",\"chid\":%d", t->chid);
            bprintf(b, "}");
        }
        bprintf(b, "}");
    }
    bprintf(b, "]");
}

static void json_edges(xray_buf *b, const xray_snapshot *s) {
    int succ[MAXSUCC], fs, first = 1;
    bprintf(b, "\"edges\":[");
    for (size_t i = 0; i < s->n; i++) {
        if (!is_modeled_wait(s, &s->t[i])) continue;
        int k = successors(s, (int)i, succ, MAXSUCC, &fs);
        for (int j = 0; j < k; j++) {
            const xray_thread *a = &s->t[i], *c = &s->t[succ[j]];
            bprintf(b, "%s{\"from\":[%d,%d],\"to\":[%d,%d],\"kind\":\"%s\"}", first ? "" : ",", a->pid,
                    a->tid, c->pid, c->tid, wait_kind_name(a->wk));
            first = 0;
        }
    }
    bprintf(b, "]");
}

static void json_cycles(xray_buf *b, const xray_snapshot *s) {
    bprintf(b, "\"cycles\":[");
    for (int c = 1; c <= s->ncycles; c++) {
        bprintf(b, "%s{\"threads\":[", c > 1 ? "," : "");
        int first = 1;
        for (size_t i = 0; i < s->n; i++) {
            if (s->t[i].cycle != c) continue;
            const xray_thread *t = &s->t[i];
            bprintf(b, "%s{\"pid\":%d,\"tid\":%d,\"process\":\"%s\",\"prio\":%d,\"state\":\"%s\",\"waits_for\":",
                    first ? "" : ",", t->pid, t->tid, t->process, t->prio, xray_state_name(t->state));
            if (t->wk == XW_MUTEX)
                bprintf(b, "{\"kind\":\"mutex\",\"pid\":%d,\"tid\":%d,\"addr\":\"0x%llx\"}", t->pid, t->dst_tid,
                        (unsigned long long)t->addr);
            else
                bprintf(b, "{\"kind\":\"%s\",\"pid\":%d,\"chid\":%d}", wait_kind_name(t->wk), t->dst_pid, t->chid);
            bprintf(b, "}");
            first = 0;
        }
        bprintf(b, "]}");
    }
    bprintf(b, "]");
}

static void json_stuck(xray_buf *b, const xray_snapshot *s) {
    int first = 1;
    bprintf(b, "\"stuck_behind_cycle\":[");
    for (size_t i = 0; i < s->n; i++) {
        if (s->t[i].live || s->t[i].cycle) continue;
        bprintf(b, "%s", first ? "" : ",");
        json_ref(b, &s->t[i]);
        first = 0;
    }
    bprintf(b, "]");
}

static void json_inversions(xray_buf *b, const xray_snapshot *s) {
    bprintf(b, "\"inversions\":[");
    for (size_t i = 0; i < s->ninv; i++) {
        const xray_inversion *v = &s->inv[i];
        bprintf(b, "%s{\"via\":\"%s\",\"active\":%s,\"waiter\":", i ? "," : "", v->via, v->active ? "true" : "false");
        json_ref(b, &s->t[v->waiter]);
        bprintf(b, ",\"holder\":");
        json_ref(b, &s->t[v->holder]);
        bprintf(b, ",\"starved_by\":");
        if (v->starver >= 0) json_ref(b, &s->t[v->starver]);
        else bprintf(b, "null");
        bprintf(b, "}");
    }
    bprintf(b, "]");
}

static void text_summary(xray_buf *b, const xray_snapshot *s) {
    size_t blocked = 0, dead = 0;
    for (size_t i = 0; i < s->n; i++) {
        if (is_modeled_wait(s, &s->t[i])) blocked++;
        if (!s->t[i].live) dead++;
    }
    bprintf(b, "threads: %zu  waiting: %zu  deadlocked: %zu  cycles: %d  inversions: %zu\n", s->n, blocked,
            dead, s->ncycles, s->ninv);
    for (int c = 1; c <= s->ncycles; c++) {
        bprintf(b, "DEADLOCK cycle %d:\n", c);
        for (size_t i = 0; i < s->n; i++) {
            const xray_thread *t = &s->t[i];
            if (t->cycle != c) continue;
            if (t->wk == XW_MUTEX)
                bprintf(b, "  %s pid %d tid %d (prio %d) waits for mutex 0x%llx held by tid %d\n", t->process, t->pid,
                        t->tid, t->prio, (unsigned long long)t->addr, t->dst_tid);
            else
                bprintf(b, "  %s pid %d tid %d (prio %d) %s-blocked on pid %d chid %d\n", t->process, t->pid, t->tid,
                        t->prio, xray_state_name(t->state), t->dst_pid, t->chid);
        }
    }
    for (size_t i = 0; i < s->n; i++) {
        const xray_thread *t = &s->t[i];
        if (!t->live && !t->cycle)
            bprintf(b, "STUCK %s pid %d tid %d waits on a deadlocked thread\n", t->process, t->pid, t->tid);
    }
    for (size_t i = 0; i < s->ninv; i++) {
        const xray_inversion *v = &s->inv[i];
        const xray_thread *w = &s->t[v->waiter], *h = &s->t[v->holder];
        bprintf(b, "INVERSION (%s, %s): %s pid %d tid %d prio %d waits on %s pid %d tid %d prio %d", v->via,
                v->active ? "active" : "latent", w->process, w->pid, w->tid, w->prio, h->process, h->pid, h->tid,
                h->prio);
        if (v->starver >= 0) {
            const xray_thread *m = &s->t[v->starver];
            bprintf(b, "; starved by %s pid %d tid %d prio %d", m->process, m->pid, m->tid, m->prio);
        }
        bprintf(b, "\n");
    }
}

int xray_write(xray_buf *b, const xray_snapshot *s, const char *what) {
    if (!strcmp(what, "summary")) {
        text_summary(b, s);
        return 0;
    }
    bprintf(b, "{\"version\":1,\"time_ns\":%llu,", (unsigned long long)s->time_ns);
    if (!strcmp(what, "graph")) {
        json_threads(b, s);
        bprintf(b, ",");
        json_edges(b, s);
        bprintf(b, ",");
        json_cycles(b, s);
        bprintf(b, ",");
        json_stuck(b, s);
        bprintf(b, ",");
        json_inversions(b, s);
    } else if (!strcmp(what, "cycles")) {
        json_cycles(b, s);
        bprintf(b, ",");
        json_stuck(b, s);
    } else if (!strcmp(what, "inversions")) {
        json_inversions(b, s);
    } else {
        return -1;
    }
    bprintf(b, "}\n");
    return 0;
}
