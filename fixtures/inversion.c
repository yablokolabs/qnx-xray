/*
 * Fixture: classic priority inversion on one CPU.
 *   low  (prio 10) holds a mutex and keeps working
 *   high (prio 30) blocks on that mutex
 *   med  (prio 20) spins and starves low
 * With "none" the mutex has PTHREAD_PRIO_NONE, so QNX cannot boost low: inversion.
 * With "inherit" the mutex uses priority inheritance: low runs at 30, no inversion.
 * All threads are pinned to CPU 0 so the other CPUs stay usable.
 */
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/neutrino.h>
#include <time.h>
#include <unistd.h>

static pthread_mutex_t m;
static volatile int low_has_lock;

static void pin_cpu0(void) { ThreadCtl(_NTO_TCTL_RUNMASK, (void *)(uintptr_t)1); }

static void *low(void *arg) {
    (void)arg;
    pin_cpu0();
    pthread_mutex_lock(&m);
    low_has_lock = 1;
    for (;;) { } /* long critical section */
    return NULL;
}

static void *med(void *arg) {
    (void)arg;
    pin_cpu0();
    struct timespec ts = {0, 300 * 1000 * 1000};
    nanosleep(&ts, NULL); /* start after high is blocked */
    for (;;) { }
    return NULL;
}

static void *high(void *arg) {
    (void)arg;
    pin_cpu0();
    while (!low_has_lock) sched_yield();
    pthread_mutex_lock(&m);
    pthread_mutex_unlock(&m);
    return NULL;
}

static pthread_t start(void *(*fn)(void *), int prio) {
    pthread_attr_t at;
    struct sched_param sp = {.sched_priority = prio};
    pthread_t t;
    pthread_attr_init(&at);
    pthread_attr_setinheritsched(&at, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(&at, SCHED_FIFO);
    pthread_attr_setschedparam(&at, &sp);
    if (pthread_create(&t, &at, fn, NULL) != 0) { perror("pthread_create"); exit(1); }
    return t;
}

int main(int argc, char **argv) {
    int inherit = argc > 1 && !strcmp(argv[1], "inherit");
    unsigned seconds = argc > 2 ? (unsigned)atoi(argv[2]) : 20;
    pthread_mutexattr_t ma;
    pthread_mutexattr_init(&ma);
    pthread_mutexattr_setprotocol(&ma, inherit ? PTHREAD_PRIO_INHERIT : PTHREAD_PRIO_NONE);
    pthread_mutex_init(&m, &ma);
    alarm(seconds); /* the spinners never stop on their own */

    pthread_t tl = start(low, 10);
    while (!low_has_lock) sched_yield();
    pthread_t th = start(high, 30);
    pthread_t tm = start(med, 20);
    printf("READY inversion mode=%s pid=%d low=%d high=%d med=%d\n", inherit ? "inherit" : "none", getpid(),
           (int)tl, (int)th, (int)tm);
    fflush(stdout);
    pthread_join(th, NULL);
    return 0;
}
