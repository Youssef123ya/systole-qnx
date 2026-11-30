/*
 * Systole - loadgen: a CPU storm. N threads (default: one per CPU) busy-loop at SCHED_FIFO 30,
 * standing in for any misbehaving non-critical software on the same machine. Everything below
 * priority 30 starves; everything above it (the sensor, the safety loop, the dashboard) does not.
 *
 *   loadgen [-t threads] [-p priority]
 */
#include "systole/board.h"
#include "systole/rt.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static void *burn(void *arg)
{
    volatile uint64_t x = 0;
    for (;;) x++;
    return NULL;
}

int main(int argc, char **argv)
{
    int threads = rt_cpu_count(), prio = PRIO_LOADGEN, opt;
    while ((opt = getopt(argc, argv, "t:p:")) != -1) {
        if (opt == 't') threads = atoi(optarg);
        else if (opt == 'p') prio = atoi(optarg);
        else { fprintf(stderr, "usage: loadgen [-t threads] [-p priority]\n"); return 2; }
    }
    if (threads < 1) threads = rt_cpu_count();
    board_t *b = board_open(500);

    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, SIGTERM);
    sigaddset(&set, SIGINT);
    pthread_sigmask(SIG_BLOCK, &set, NULL);         /* only the main thread takes signals */

    rt_set_fifo(prio + 1 <= 63 ? prio + 1 : prio);  /* main thread just above its workers */
    for (int i = 0; i < threads; i++) {
        pthread_attr_t a;
        rt_thread_attr(&a, SCHED_FIFO, prio);
        pthread_t t;
        pthread_create(&t, &a, burn, NULL);
    }
    if (b) {
        b->ctl.loadgen_threads = (uint32_t)threads;
        board_heartbeat(b, PROC_LOADGEN);
    }
    fprintf(stderr, "loadgen: %d threads spinning at FIFO %d\n", threads, prio);

    int sig;
    sigwait(&set, &sig);
    if (b) b->ctl.loadgen_threads = 0;
    return 0;
}
