/*
 * Systole - systole-top: live console dashboard for the QNX target (reads the shared board only).
 */
#include "systole/board.h"
#include "systole/rt.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define COLS 72
#define ROWS 9

static const char *const k_cls[] = { "NSR", "AFib", "VT", "Brady", "Tachy", "Artifact" };

static void loop_line(const char *name, const vitals_out_t *v)
{
    printf("  %-8s HR %4.0f  period p99 %6.2f ms (max %7.2f)  exec max %5.2f ms  data age p99 %7.1f ms  lost %u\n",
           name, v->hr_bpm, rtstats_pct(&v->period, 99.0) / 1000.0, v->period.max_us / 1000.0,
           v->exec.max_us / 1000.0, rtstats_pct(&v->lag, 99.0) / 1000.0, v->dropped);
}

static void ecg_strip(board_t *b)
{
    static char grid[ROWS][COLS + 1];
    uint32_t head = __atomic_load_n(&b->wave.head, __ATOMIC_ACQUIRE);
    const int span = SYS_FS_HZ * 3;                 /* last 3 seconds */
    if (head < (uint32_t)span) return;
    for (int r = 0; r < ROWS; r++) { memset(grid[r], ' ', COLS); grid[r][COLS] = '\0'; }
    for (int c = 0; c < COLS; c++) {
        float lo = 1e9f, hi = -1e9f;
        int a = c * span / COLS, z = (c + 1) * span / COLS;
        for (int i = a; i < z; i++) {
            float v = b->wave.s[(head - (uint32_t)span + (uint32_t)i) % WAVE_CAP].ecg_mv;
            if (v < lo) lo = v;
            if (v > hi) hi = v;
        }
        int r0 = ROWS - 1 - (int)lrintf((CLAMP(hi, -0.8f, 1.6f) + 0.8f) / 2.4f * (ROWS - 1));
        int r1 = ROWS - 1 - (int)lrintf((CLAMP(lo, -0.8f, 1.6f) + 0.8f) / 2.4f * (ROWS - 1));
        for (int r = r0; r <= r1; r++) grid[r][c] = '*';
    }
    for (int r = 0; r < ROWS; r++) printf("  \033[32m%s\033[0m\n", grid[r]);
}

int main(void)
{
    board_t *b = board_open(3000);
    if (!b) { fprintf(stderr, "shared board not found (is supervisord running?)\n"); return 1; }
    rt_set_fifo(PRIO_TOP);
    uint32_t ev_cursor = 0;
    event_rec_t recent[8];
    int nrecent = 0;
    printf("\033[2J");
    for (;;) {
        vitals_out_t v, s;
        ai_out_t ai;
        sensor_out_t sen;
        seq_copy(&v, &b->vitals, sizeof v, &b->vitals.seq);
        seq_copy(&s, &b->shadow, sizeof s, &b->shadow.seq);
        seq_copy(&ai, &b->ai, sizeof ai, &b->ai.seq);
        seq_copy(&sen, &b->sensor, sizeof sen, &b->sensor.seq);
        event_rec_t ev[16];
        int n = board_events_read(b, &ev_cursor, ev, 16);
        for (int i = 0; i < n; i++) {
            if (nrecent == 8) { memmove(recent, recent + 1, sizeof recent[0] * 7); nrecent = 7; }
            recent[nrecent++] = ev[i];
        }
        uint64_t up = (sys_now_ns() - b->boot_ns) / 1000000000ull;

        printf("\033[H\033[1mSYSTOLE\033[0m  QNX 8.0 patient monitor   node %s   up %02llu:%02llu:%02llu   patient: %s%s\033[K\n\n",
               b->node, (unsigned long long)(up / 3600), (unsigned long long)(up / 60 % 60), (unsigned long long)(up % 60),
               scenario_name(sen.scenario), sen.frozen ? "  [SENSOR FAULT]" : "");
        const char *col = v.top_priority == APRI_HIGH ? "\033[41;97m" : v.top_priority == APRI_MEDIUM ? "\033[43;30m" :
                          v.top_priority == APRI_LOW ? "\033[46;30m" : "\033[42;30m";
        printf("  HR \033[1;32m%4.0f\033[0m bpm   SpO2 \033[1;36m%3u\033[0m %%   QRS %3.0f ms   %s %s \033[0m\033[K\n",
               v.hr_bpm, v.spo2, v.qrs_width_ms, col, v.top_alarm >= 0 ? alarm_text(v.top_alarm) : "no alarm");
        printf("  AI  ");
        for (int k = 0; k < AI_CLASSES; k++) printf("%s %3.0f%%  ", k_cls[k], ai.probs[k] * 100.0f);
        printf("| infer p99 %.2f ms | AI CPU %3.0f%%%s\033[K\n\n", rtstats_pct(&ai.infer, 99.0) / 1000.0, ai.cpu_pct,
               ai.runaway ? " RUNAWAY" : "");
        ecg_strip(b);
        printf("\n");
        loop_line("vitalsd", &v);
        loop_line("shadowd", &s);
        printf("\n  %-9s %6s %-10s %4s %8s %9s\033[K\n", "process", "pid", "state", "prio", "restarts", "restart");
        for (int i = 0; i < PROC_COUNT; i++) {
            proc_slot_t *p = &b->proc[i];
            printf("  %-9s %6d %-10s %4u %8u %7.1fms\033[K\n", p->name, p->pid, proc_state_name(p->state), p->prio,
                   p->restarts, p->restart_us / 1000.0);
        }
        printf("\n");
        for (int i = 0; i < nrecent; i++) printf("  %-10s %s\033[K\n", recent[i].src, recent[i].text);
        printf("\033[J");
        fflush(stdout);
        usleep(250000);
    }
}
