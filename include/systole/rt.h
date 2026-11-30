/*
 * Systole - rt.h: QNX real-time helpers (scheduling policies, pulse-driven periodic timers).
 */
#ifndef SYSTOLE_RT_H
#define SYSTOLE_RT_H

#include <pthread.h>
#include <stdint.h>
#include <time.h>

/* A periodic timer that delivers pulses to a private channel. The waiting thread is woken by
 * the kernel at the pulse's priority, so the timing does not depend on any other process. */
typedef struct {
    int     chid;
    int     coid;
    timer_t tid;
    uint64_t period_ns;
    uint64_t next_ns;                  /* expected time of the next tick           */
} rt_timer_t;

int  rt_set_fifo(int prio);                                       /* calling thread */
int  rt_set_rr(int prio);
int  rt_set_other(int prio);
int  rt_set_sporadic(int hi, int lo, uint64_t budget_ns, uint64_t repl_ns, int max_repl);
int  rt_thread_attr(pthread_attr_t *a, int policy, int prio);     /* explicit-sched attr */
int  rt_timer_start(rt_timer_t *t, uint64_t period_ns, int pulse_prio, int code);
int  rt_timer_wait(rt_timer_t *t, int *code);                     /* blocks for the next pulse */
void rt_timer_stop(rt_timer_t *t);
int  rt_lock_memory(void);                                        /* mlockall: no page faults */
int  rt_cpu_count(void);
const char *rt_policy_name(int policy);
void rt_describe_self(char *buf, size_t n);                       /* "FIFO 60" etc. */

#endif
