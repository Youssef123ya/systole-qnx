/*
 * Systole - systolectl: command-line client for the supervisord control channel.
 *
 *   systolectl status
 *   systolectl scenario afib          (normal afib vtach brady tachy asystole vfib desat artifact leadoff)
 *   systolectl kill vitalsd           systolectl freeze vitalsd
 *   systolectl sensor fault 3000      systolectl ai runaway on|off
 *   systolectl load on|off            systolectl reset
 *   systolectl watch                  (live vitals from the shared board, once per second)
 */
#include "systole/board.h"
#include "systole/ctl.h"
#include "systole/proto.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int watch(void)
{
    board_t *b = board_open(2000);
    if (!b) { fprintf(stderr, "shared board not found (is supervisord running?)\n"); return 1; }
    printf("%-8s %5s %5s %6s %-26s | %5s %8s %8s | %-8s %5s\n", "time", "HR", "SpO2", "QRS", "top alarm",
           "shHR", "lag p99", "lost", "AI", "conf");
    for (;;) {
        vitals_out_t v, s;
        ai_out_t ai;
        seq_copy(&v, &b->vitals, sizeof v, &b->vitals.seq);
        seq_copy(&s, &b->shadow, sizeof s, &b->shadow.seq);
        seq_copy(&ai, &b->ai, sizeof ai, &b->ai.seq);
        uint64_t up = (sys_now_ns() - b->boot_ns) / 1000000000ull;
        static const char *const cls[] = { "NSR", "AFib", "VT", "Brady", "Tachy", "Artifact" };
        printf("%02llu:%02llu:%02llu %5.0f %5u %6.0f %-26s | %5.0f %6.1fms %8u | %-8s %5.2f\n",
               (unsigned long long)(up / 3600), (unsigned long long)(up / 60 % 60), (unsigned long long)(up % 60),
               v.hr_bpm, v.spo2, v.qrs_width_ms, v.top_alarm >= 0 ? alarm_text(v.top_alarm) : "-",
               s.hr_bpm, rtstats_pct(&s.lag, 99.0) / 1000.0, s.dropped,
               ai.top_class >= 0 && ai.top_class < 6 ? cls[ai.top_class] : "-", ai.confidence);
        fflush(stdout);
        sleep(1);
    }
}

static int events(int n)
{
    board_t *b = board_open(2000);
    if (!b) { fprintf(stderr, "shared board not found (is supervisord running?)\n"); return 1; }
    uint32_t head = __atomic_load_n(&b->events.head, __ATOMIC_ACQUIRE);
    uint32_t cursor = head > (uint32_t)n ? head - (uint32_t)n : 0;
    event_rec_t ev[EVENT_CAP];
    int k = board_events_read(b, &cursor, ev, n < EVENT_CAP ? n : EVENT_CAP);
    for (int i = 0; i < k; i++) {
        double t = (double)(ev[i].t_ns - b->boot_ns) / 1e9;
        printf("%9.3f  %-10s %s\n", t, ev[i].src, ev[i].text);
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: systolectl <command> (try: systolectl help)\n");
        return 2;
    }
    if (!strcmp(argv[1], "watch")) return watch();
    if (!strcmp(argv[1], "events")) return events(argc > 2 ? atoi(argv[2]) : 20);
    char cmd[CTL_TEXT_MAX] = "";
    for (int i = 1; i < argc; i++) {
        if (i > 1) strncat(cmd, " ", sizeof cmd - strlen(cmd) - 1);
        strncat(cmd, argv[i], sizeof cmd - strlen(cmd) - 1);
    }
    char reply[CTL_REPLY_MAX];
    int rc = ctl_send(cmd, reply, sizeof reply);
    printf("%s%s", reply, reply[0] && reply[strlen(reply) - 1] == '\n' ? "" : "\n");
    return rc == 0 ? 0 : 1;
}
