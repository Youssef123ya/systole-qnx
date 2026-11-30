/*
 * Systole - real-time patient monitor for QNX 8.0
 * common.h: shared constants, scheduling map, PRNG and seqlock helpers.
 *
 * Everything in include/systole and src/core is portable C11 + POSIX so the exact
 * same signal-processing and AI code is unit-tested on Linux and runs on QNX.
 */
#ifndef SYSTOLE_COMMON_H
#define SYSTOLE_COMMON_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define SYSTOLE_VERSION "1.0.0"

/* ---- Timing ---------------------------------------------------------------------------- */
#define SYS_FS_HZ             250                 /* ECG / pleth sample rate               */
#define SYS_SAMPLE_PERIOD_NS  4000000LL           /* 4 ms sample clock                     */
#define SYS_SAFETY_PERIOD_NS  10000000LL          /* vitalsd safety loop: 10 ms            */
#define SYS_WATCHDOG_PERIOD_NS 10000000LL         /* supervisord heartbeat check: 10 ms    */
#define SYS_AI_PERIOD_NS      1000000000LL        /* one AI decision per second            */
#define SYS_AI_PREROLL_S      2                   /* detector warm-up before the window    */
#define SYS_AI_WINDOW_S       8                   /* seconds of ECG per AI decision        */
#define SYS_AI_PREROLL        (SYS_FS_HZ * SYS_AI_PREROLL_S)
#define SYS_AI_WINDOW         (SYS_FS_HZ * SYS_AI_WINDOW_S)
#define SYS_AI_BUDGET_NS      2000000LL           /* SCHED_SPORADIC budget: 2 ms ...       */
#define SYS_AI_REPL_NS        20000000LL          /* ... every 20 ms                       */
#define SYS_GATEWAY_FPS       25

/* ---- Scheduling map (QNX priorities, higher runs first) --------------------------------- */
#define PRIO_SUPERVISOR  63   /* restarts, watchdog, control channel                        */
#define PRIO_SAMPLER     62   /* ecgsimd 250 Hz sample clock                                 */
#define PRIO_SAFETY      60   /* vitalsd detection + alarm loop                              */
#define PRIO_AI_HIGH     55   /* aiclassd while it has sporadic budget                       */
#define PRIO_AI_LOW       5   /* aiclassd once the budget is spent                           */
#define PRIO_GATEWAY     40   /* gatewayd dashboard server                                   */
#define PRIO_TOP         25   /* systole-top console                                         */
/* QNX's own network stack (io-sock) runs at 21, so the storm sits below it: the dashboard and
 * networking keep working while every core is saturated for anything at priority 15 or less. */
#define PRIO_LOADGEN     15   /* loadgen CPU storm (a misbehaving non-critical app)          */
#define PRIO_SHADOW      10   /* shadowd: the same safety code without real-time priority    */
#define LOADGEN_MAX_S    20   /* a CPU storm always stops by itself after this many seconds   */

#define ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))
#define CLAMP(x, lo, hi) ((x) < (lo) ? (lo) : ((x) > (hi) ? (hi) : (x)))
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))

/* ---- Clocks ---------------------------------------------------------------------------- */
uint64_t sys_now_ns(void);       /* CLOCK_MONOTONIC, shared by all processes on the target */
uint64_t sys_wall_ms(void);      /* CLOCK_REALTIME in milliseconds                         */

/* ---- Deterministic PRNG (splitmix64) ----------------------------------------------------
 * Same seed => same synthetic patient on Linux and on QNX, so the training data and the
 * live demo come from identical signals. */
typedef struct { uint64_t s; } sys_rng_t;
void     rng_seed(sys_rng_t *r, uint64_t seed);
uint64_t rng_u64(sys_rng_t *r);
double   rng_uniform(sys_rng_t *r);                 /* [0, 1)        */
double   rng_range(sys_rng_t *r, double lo, double hi);
double   rng_normal(sys_rng_t *r);                  /* N(0, 1)       */

/* ---- Seqlock for single-writer shared-memory sections -----------------------------------
 * The writer bumps the counter to odd, writes, bumps to even. Readers copy and retry if the
 * counter changed. A reader never blocks the writer, so a slow or starved reader (the web
 * gateway, shadowd) can never delay the safety loop. */
static inline void seq_write_begin(volatile uint32_t *seq)
{
    __atomic_fetch_add(seq, 1u, __ATOMIC_ACQ_REL);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

static inline void seq_write_end(volatile uint32_t *seq)
{
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    __atomic_fetch_add(seq, 1u, __ATOMIC_ACQ_REL);
}

/* A writer that restarts after a crash calls this so readers are not stuck on an odd count. */
static inline void seq_reset(volatile uint32_t *seq)
{
    uint32_t s = __atomic_load_n(seq, __ATOMIC_ACQUIRE);
    if (s & 1u) __atomic_store_n(seq, s + 1u, __ATOMIC_RELEASE);
}

/* Copy n bytes guarded by seq. Returns false if no consistent copy was possible. */
bool seq_copy(void *dst, const volatile void *src, size_t n, const volatile uint32_t *seq);

/* ---- Small helpers ----------------------------------------------------------------------- */
size_t sys_strlcpy(char *dst, const char *src, size_t size);
const char *sys_basename(const char *path);

#endif /* SYSTOLE_COMMON_H */
