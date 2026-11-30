/*
 * Systole - rt.c: QNX scheduling and pulse-timer helpers (see rt.h).
 */
#include "systole/rt.h"

#include <errno.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/neutrino.h>
#include <sys/siginfo.h>
#include <sys/syspage.h>

static int set_policy(int policy, int prio)
{
    struct sched_param p;
    memset(&p, 0, sizeof p);
    p.sched_priority = prio;
    return pthread_setschedparam(pthread_self(), policy, &p);
}

int rt_set_fifo(int prio)  { return set_policy(SCHED_FIFO, prio); }
int rt_set_rr(int prio)    { return set_policy(SCHED_RR, prio); }
int rt_set_other(int prio) { return set_policy(SCHED_OTHER, prio); }

int rt_set_sporadic(int hi, int lo, uint64_t budget_ns, uint64_t repl_ns, int max_repl)
{
    struct sched_param p;
    memset(&p, 0, sizeof p);
    p.sched_priority = hi;
    p.sched_ss_low_priority = lo;
    p.sched_ss_max_repl = max_repl;
    p.sched_ss_repl_period.tv_sec = (time_t)(repl_ns / 1000000000ull);
    p.sched_ss_repl_period.tv_nsec = (long)(repl_ns % 1000000000ull);
    p.sched_ss_init_budget.tv_sec = (time_t)(budget_ns / 1000000000ull);
    p.sched_ss_init_budget.tv_nsec = (long)(budget_ns % 1000000000ull);
    return pthread_setschedparam(pthread_self(), SCHED_SPORADIC, &p);
}

int rt_thread_attr(pthread_attr_t *a, int policy, int prio)
{
    struct sched_param p;
    memset(&p, 0, sizeof p);
    p.sched_priority = prio;
    pthread_attr_init(a);
    pthread_attr_setinheritsched(a, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(a, policy);
    return pthread_attr_setschedparam(a, &p);
}

int rt_timer_start(rt_timer_t *t, uint64_t period_ns, int pulse_prio, int code)
{
    memset(t, 0, sizeof *t);
    t->chid = ChannelCreate(_NTO_CHF_PRIVATE);
    if (t->chid == -1) return -1;
    t->coid = ConnectAttach(0, 0, t->chid, _NTO_SIDE_CHANNEL, 0);
    if (t->coid == -1) return -1;

    struct sigevent ev;
    SIGEV_PULSE_INIT(&ev, t->coid, pulse_prio, code, 0);
    if (timer_create(CLOCK_MONOTONIC, &ev, &t->tid) == -1) return -1;

    struct itimerspec its;
    memset(&its, 0, sizeof its);
    its.it_value.tv_sec = (time_t)(period_ns / 1000000000ull);
    its.it_value.tv_nsec = (long)(period_ns % 1000000000ull);
    its.it_interval = its.it_value;
    t->period_ns = period_ns;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    t->next_ns = (uint64_t)now.tv_sec * 1000000000ull + (uint64_t)now.tv_nsec + period_ns;
    return timer_settime(t->tid, 0, &its, NULL);
}

int rt_timer_wait(rt_timer_t *t, int *code)
{
    struct _pulse p;
    if (MsgReceivePulse(t->chid, &p, sizeof p, NULL) == -1) return -1;
    if (code) *code = p.code;
    t->next_ns += t->period_ns;
    return 0;
}

void rt_timer_stop(rt_timer_t *t)
{
    timer_delete(t->tid);
    ConnectDetach(t->coid);
    ChannelDestroy(t->chid);
}

int rt_lock_memory(void)
{
    return mlockall(MCL_CURRENT | MCL_FUTURE);
}

int rt_cpu_count(void)
{
    return (int)_syspage_ptr->num_cpu;
}

const char *rt_policy_name(int policy)
{
    switch (policy) {
    case SCHED_FIFO:     return "FIFO";
    case SCHED_RR:       return "RR";
    case SCHED_OTHER:    return "OTHER";
    case SCHED_SPORADIC: return "SPORADIC";
    default:             return "?";
    }
}

void rt_describe_self(char *buf, size_t n)
{
    int policy;
    struct sched_param p;
    pthread_getschedparam(pthread_self(), &policy, &p);
    snprintf(buf, n, "%s %d", rt_policy_name(policy), p.sched_priority);
}
