/*
 * Systole - aiclassd: on-device AI rhythm classifier under SCHED_SPORADIC.
 *
 * Once a second it copies the last 10 s of ECG from the shared waveform ring, extracts 54 features
 * and runs the 2,390-parameter MLP. The thread runs at priority 55 only while it has budget:
 * 2 ms of CPU every 20 ms (QNX sporadic server). Past that it drops to priority 5, below everything
 * that matters, so no amount of AI work - not even the "runaway" fault mode that spins on every
 * core - can delay the safety loop or the dashboard. The result is only ever an advisory.
 */
#include "systole/board.h"
#include "systole/features.h"
#include "systole/log.h"
#include "systole/mlp.h"
#include "systole/proto.h"
#include "systole/rt.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define WIN_TOTAL (SYS_AI_PREROLL + SYS_AI_WINDOW)
#define MAX_SPIN  16

static board_t     *g_board;
static volatile int g_spin;
static pthread_t    g_spinners[MAX_SPIN];
static int          g_nspin;
static int          g_sporadic_ok;

static int go_sporadic(void)
{
    return rt_set_sporadic(PRIO_AI_HIGH, PRIO_AI_LOW, SYS_AI_BUDGET_NS, SYS_AI_REPL_NS, 5);
}

static void *spinner(void *arg)
{
    go_sporadic();                                 /* same budget rules as the classifier */
    volatile uint64_t x = 0;
    while (g_spin) x++;                            /* a "runaway" model: pure CPU burn    */
    return NULL;
}

static void runaway(bool on)
{
    if (on && !g_nspin) {
        g_spin = 1;
        int n = MIN((int)g_board->ncpu, MAX_SPIN);
        for (int i = 0; i < n; i++)
            if (pthread_create(&g_spinners[g_nspin], NULL, spinner, NULL) == 0) g_nspin++;
        log_warn("runaway mode: %d spinning threads", g_nspin);
    } else if (!on && g_nspin) {
        g_spin = 0;
        for (int i = 0; i < g_nspin; i++) pthread_join(g_spinners[i], NULL);
        g_nspin = 0;
        log_info("runaway mode off");
    }
}

static uint64_t cpu_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

int main(int argc, char **argv)
{
    int verbose = argc > 1 && !strcmp(argv[1], "-v");
    log_init("aiclassd", verbose);
    g_board = board_open(5000);
    if (!g_board) { log_err("shared board not found (is supervisord running?)"); return 1; }
    ai_out_t *out = &g_board->ai;
    seq_reset(&out->seq);
    rt_lock_memory();

    rt_timer_t tm;
    if (rt_timer_start(&tm, SYS_AI_PERIOD_NS, PRIO_AI_HIGH, PULSE_TICK) == -1) {
        log_err("timer: %s", strerror(errno));
        return 1;
    }
    g_sporadic_ok = go_sporadic() == 0;
    if (!g_sporadic_ok) {
        log_warn("SCHED_SPORADIC unavailable, falling back to FIFO %d", PRIO_AI_LOW);
        rt_set_fifo(PRIO_AI_LOW);
    }
    char sched[24];
    rt_describe_self(sched, sizeof sched);

    static feat_work_t work;
    static float ecg[WIN_TOTAL];
    rtstats_t infer;
    rtstats_init(&infer, (uint32_t)(SYS_AI_BUDGET_NS / 1000));
    uint32_t epoch = g_board->ctl.stats_epoch;
    uint64_t evals = 0, last_cpu = cpu_ns(), last_wall = sys_now_ns();
    const mlp_model_t *m = &g_systole_model;

    board_event(g_board, 0, "aiclassd", "AI up: %s model %s (%d params), %s budget %.0f ms / %.0f ms",
                m->trained ? "trained" : "PLACEHOLDER", m->version, MLP_PARAMS, sched,
                SYS_AI_BUDGET_NS / 1e6, SYS_AI_REPL_NS / 1e6);
    log_info("up: %s, model %s", sched, m->version);

    for (;;) {
        if (rt_timer_wait(&tm, NULL) == -1) continue;
        runaway(g_board->ctl.ai_runaway != 0);
        if (g_board->ctl.stats_epoch != epoch) {
            epoch = g_board->ctl.stats_epoch;
            rtstats_init(&infer, (uint32_t)(SYS_AI_BUDGET_NS / 1000));
        }

        /* copy the newest 10 s of ECG out of the waveform ring */
        uint32_t head = __atomic_load_n(&g_board->wave.head, __ATOMIC_ACQUIRE);
        bool lead_off = false;
        int8_t top = -1;
        float probs[MLP_OUT] = { 0 }, conf = 0.0f;
        int nb = 0;
        if (head >= WIN_TOTAL) {
            uint32_t start = head - WIN_TOTAL;
            for (int i = 0; i < WIN_TOTAL; i++) {
                const ecg_sample_t *s = &g_board->wave.s[(start + (uint32_t)i) % WAVE_CAP];
                ecg[i] = s->ecg_mv;
                if (s->flags & ECG_F_LEADOFF) lead_off = true;
            }
            uint64_t t0 = sys_now_ns();
            float f[FEAT_COUNT];
            nb = features_extract(&work, ecg, WIN_TOTAL, SYS_AI_PREROLL, SYS_FS_HZ, f);
            mlp_forward(m, f, probs);
            uint64_t t1 = sys_now_ns();
            rtstats_add(&infer, (uint32_t)((t1 - t0) / 1000u));
            evals++;
            /* abstain when there is nothing trustworthy to classify: no beats, electrode off, untrained
             * model, or a window that spans a sensor-driver restart (the signal is not continuous) */
            const proc_slot_t *sp = &g_board->proc[PROC_ECGSIMD];
            uint64_t started = sp->started_ns, nowns = sys_now_ns();
            bool spliced = sp->restarts > 0 && nowns > started &&
                           nowns - started < (uint64_t)(SYS_AI_PREROLL_S + SYS_AI_WINDOW_S) * 1000000000ull;
            if (nb >= 3 && !lead_off && m->trained && !spliced) {
                top = (int8_t)mlp_argmax(probs, MLP_OUT);
                conf = probs[top];
            }
        }

        uint64_t c = cpu_ns(), w = sys_now_ns();
        float cpu = w > last_wall ? (float)((double)(c - last_cpu) / (double)(w - last_wall) * 100.0) : 0.0f;
        last_cpu = c;
        last_wall = w;

        seq_write_begin(&out->seq);
        out->pid = getpid();
        out->evaluations = evals;
        memcpy(out->probs, probs, sizeof out->probs);
        out->top_class = top;
        out->confidence = conf;
        out->n_beats = (uint32_t)nb;
        out->runaway = g_nspin > 0;
        out->runaway_threads = (uint32_t)g_nspin;
        out->cpu_pct = cpu;
        out->trained = (uint8_t)m->trained;
        out->infer = infer;
        out->budget_us = g_sporadic_ok ? (uint32_t)(SYS_AI_BUDGET_NS / 1000) : 0;
        out->repl_us = (uint32_t)(SYS_AI_REPL_NS / 1000);
        sys_strlcpy(out->model, m->version, sizeof out->model);
        out->model_acc = m->val_accuracy;
        seq_write_end(&out->seq);
        board_heartbeat(g_board, PROC_AICLASSD);
    }
}
