/* Fixture: two threads take two mutexes in opposite order (AB-BA deadlock). */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static pthread_mutex_t a = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t b = PTHREAD_MUTEX_INITIALIZER;
static pthread_barrier_t both_locked;

static void *take_ab(void *arg) {
    (void)arg;
    pthread_mutex_lock(&a);
    pthread_barrier_wait(&both_locked);
    pthread_mutex_lock(&b);
    return NULL;
}

static void *take_ba(void *arg) {
    (void)arg;
    pthread_mutex_lock(&b);
    pthread_barrier_wait(&both_locked);
    pthread_mutex_lock(&a);
    return NULL;
}

int main(int argc, char **argv) {
    unsigned seconds = argc > 1 ? (unsigned)atoi(argv[1]) : 60;
    pthread_t t1, t2;
    alarm(seconds); /* never outlive the test */
    pthread_barrier_init(&both_locked, NULL, 2);
    pthread_create(&t1, NULL, take_ab, NULL);
    pthread_create(&t2, NULL, take_ba, NULL);
    printf("READY abba pid=%d tids=%d,%d\n", getpid(), (int)t1, (int)t2);
    fflush(stdout);
    pthread_join(t1, NULL);
    return 0;
}
