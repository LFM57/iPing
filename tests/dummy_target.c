#define _GNU_SOURCE

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/prctl.h>
#include <time.h>
#include <unistd.h>

static atomic_bool g_running = true;
static atomic_int g_ready_threads = 0;

static void handle_term(int signo)
{
    (void)signo;
    atomic_store(&g_running, false);
}

static void sleep_ms(long ms)
{
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}

static void *sleeper_thread(void *arg)
{
    (void)arg;
    pthread_setname_np(pthread_self(), "SleeperThread");
    atomic_fetch_add(&g_ready_threads, 1);

    while (atomic_load(&g_running)) {
        sleep_ms(50);
    }
    return NULL;
}

static void *busy_thread(void *arg)
{
    (void)arg;
    pthread_setname_np(pthread_self(), "BusyWorker");
    atomic_fetch_add(&g_ready_threads, 1);

    volatile unsigned long acc = 0;
    while (atomic_load(&g_running)) {
        for (int i = 0; i < 100000; i++) {
            acc += (unsigned long)i;
        }
    }
    (void)acc;
    return NULL;
}

static void *short_lived_thread(void *arg)
{
    (void)arg;
    pthread_setname_np(pthread_self(), "ShortLived");
    sleep_ms(60);
    return NULL;
}

static void *spawner_thread(void *arg)
{
    (void)arg;
    pthread_setname_np(pthread_self(), "SpawnerThread");
    atomic_fetch_add(&g_ready_threads, 1);

    while (atomic_load(&g_running)) {
        pthread_t tmp;
        if (pthread_create(&tmp, NULL, short_lived_thread, NULL) == 0) {
            pthread_join(tmp, NULL);
        }
        sleep_ms(30);
    }
    return NULL;
}

int main(int argc, char **argv)
{
    /* Allow unprivileged iping to seize this test target under Yama ptrace_scope=1. */
    (void)prctl(PR_SET_PTRACER, PR_SET_PTRACER_ANY);

    double lifetime_sec = 0.0;
    if (argc >= 2) {
        lifetime_sec = strtod(argv[1], NULL);
    }

    struct sigaction sa;
    sa.sa_handler = handle_term;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);

    pthread_t t_sleep, t_busy, t_spawn;
    if (pthread_create(&t_sleep, NULL, sleeper_thread, NULL) != 0 ||
        pthread_create(&t_busy, NULL, busy_thread, NULL) != 0 ||
        pthread_create(&t_spawn, NULL, spawner_thread, NULL) != 0) {
        perror("pthread_create");
        return 1;
    }

    /* Wait until all long-lived worker threads have set their names. */
    while (atomic_load(&g_ready_threads) < 3) {
        sleep_ms(5);
    }

    printf("READY %d\n", (int)getpid());
    fflush(stdout);

    struct timespec t_start;
    clock_gettime(CLOCK_MONOTONIC, &t_start);

    while (atomic_load(&g_running)) {
        if (lifetime_sec > 0.0) {
            struct timespec now;
            clock_gettime(CLOCK_MONOTONIC, &now);
            double elapsed = (double)(now.tv_sec - t_start.tv_sec) +
                             (double)(now.tv_nsec - t_start.tv_nsec) / 1e9;
            if (elapsed >= lifetime_sec) {
                atomic_store(&g_running, false);
                break;
            }
        }
        sleep_ms(20);
    }

    pthread_join(t_spawn, NULL);
    pthread_join(t_busy, NULL);
    pthread_join(t_sleep, NULL);
    return 0;
}
