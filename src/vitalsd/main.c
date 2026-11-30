/*
 * Systole - vitalsd: the safety loop.
 *
 *  - SCHED_FIFO 60, woken every 10 ms by a timer pulse; memory locked (no page faults).
 *  - Reads new samples from /dev/ecg0 (message passing to the ecgsimd resource manager), runs the
 *    QRS detector, vital-sign tracking and the deterministic alarm rules, and publishes the result
 *    to the shared board with a seqlock.
 *  - Serves a human-readable status file:   cat /dev/vitals
 *
 * Started as "shadowd" (or with --shadow) the same binary runs the same code at normal priority
 * (SCHED_OTHER 10) and publishes to a separate section, so the dashboard can show side by side what
 * real-time scheduling buys when the CPU is saturated.
 */
#include <sys/iofunc.h>
#include <sys/dispatch.h>

#include "systole/alarms.h"
#include "systole/board.h"
#include "systole/log.h"
#include "systole/proto.h"
#include "systole/qrs.h"
#include "systole/rt.h"
#include "systole/vitals.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define READ_MAX 256

static board_t      *g_board;
static vitals_out_t *g_out;
static bool          g_shadow;
static const char   *g_name = "vitalsd";
static char          g_sched[24];

/* ------------------------------------------------------------------ /dev/vitals ------------ */
static int format_status(char *buf, size_t n)
{
    vitals_out_t v;
    if (!seq_copy(&v, g_out, sizeof v, &g_out->seq)) return snprintf(buf, n, "busy, try again\n");
    char spo2[8];
    if (v.spo2) snprintf(spo2, sizeof spo2, "%u", v.spo2);
    else sys_strlcpy(spo2, "--", sizeof spo2);
    int len = snprintf(buf, n,
        "Systole %s  pid %d  %s\n"
        "HR        %5.0f bpm    QRS %3.0f ms    RR irregularity %.2f\n"
        "SpO2      %5s %%       lead %s    sensor %s\n",
        g_name, v.pid, g_sched, v.hr_bpm, v.qrs_width_ms, v.rr_cv,
        spo2, v.lead_off ? "OFF" : "ok", v.sensor_fail ? "FAILED" : "ok");
    int any = 0;
    for (int i = 0; i < ALM_COUNT; i++) {
        if (!v.active[i]) continue;
        static const char *const pri[] = { "", "LOW", "MEDIUM", "HIGH" };
        len += snprintf(buf + len, n - (size_t)len, "ALARM     %-6s %s\n", pri[alarm_priority(i)], alarm_text(i));
        any = 1;
    }
    if (!any) len += snprintf(buf + len, n - (size_t)len, "ALARM     none\n");
    len += snprintf(buf + len, n - (size_t)len,
        "loop      period p99 %.2f ms (max %.2f)   exec max %.3f ms   data wait p99 %.2f ms (max %.2f)   lost samples %u\n",
        rtstats_pct(&v.period, 99.0) / 1000.0, v.period.max_us / 1000.0, v.exec.max_us / 1000.0,
        rtstats_pct(&v.lag, 99.0) / 1000.0, v.lag.max_us / 1000.0, v.dropped);
    return len;
}

static int io_read(resmgr_context_t *ctp, io_read_t *msg, RESMGR_OCB_T *ocb)
{
    int status = iofunc_read_verify(ctp, msg, ocb, NULL);
    if (status != EOK) return status;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) return ENOSYS;
    static char text[1024];
    int len = format_status(text, sizeof text);
    if (ocb->offset >= len) {                        /* EOF after one snapshot */
        _IO_SET_READ_NBYTES(ctp, 0);
        return _RESMGR_NPARTS(0);
    }
    size_t nbytes = MIN((size_t)(len - ocb->offset), (size_t)msg->i.nbytes);
    MsgReply(ctp->rcvid, (long)nbytes, text + ocb->offset, nbytes);
    ocb->offset += nbytes;
    return _RESMGR_NOREPLY;
}

static void *resmgr_thread(void *arg)
{
    const char *path = arg;
    dispatch_t *dpp = dispatch_create();
    resmgr_attr_t rattr;
    memset(&rattr, 0, sizeof rattr);
    rattr.nparts_max = 2;
    rattr.msg_max_size = 2048;
    static resmgr_connect_funcs_t cf;
    static resmgr_io_funcs_t iof;
    static iofunc_attr_t attr;
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &cf, _RESMGR_IO_NFUNCS, &iof);
    iof.read = io_read;
    iofunc_attr_init(&attr, S_IFREG | 0444, NULL, NULL);
    if (!dpp || resmgr_attach(dpp, &rattr, path, _FTYPE_ANY, 0, &cf, &iof, &attr) == -1) {
        log_warn("cannot attach %s: %s", path, strerror(errno));
        return NULL;
    }
    dispatch_context_t *ctp = dispatch_context_alloc(dpp);
    for (;;) {
        if (!(ctp = dispatch_block(ctp))) return NULL;
        dispatch_handler(ctp);
    }
}

/* ------------------------------------------------------------------ safety loop ------------ */
static int open_sensor(void)
{
    int fd = open("/dev/ecg0", O_RDONLY);
    if (fd == -1) return -1;
    return fd;
}

int main(int argc, char **argv)
{
    int verbose = 0;
    g_shadow = !strcmp(sys_basename(argv[0]), "shadowd");
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--shadow")) g_shadow = true;
        else if (!strcmp(argv[i], "-v")) verbose = 1;
    }
    g_name = g_shadow ? "shadowd" : "vitalsd";
    const proc_id_t me = g_shadow ? PROC_SHADOWD : PROC_VITALSD;
    log_init(g_name, verbose);

    g_board = board_open(5000);
    if (!g_board) { log_err("shared board not found (is supervisord running?)"); return 1; }
    g_out = g_shadow ? &g_board->shadow : &g_board->vitals;
    seq_reset(&g_out->seq);

    int prio = g_shadow ? PRIO_SHADOW : PRIO_SAFETY;
    if (g_shadow) {
        rt_set_other(PRIO_SHADOW);
    } else {
        rt_lock_memory();
        if (rt_set_fifo(PRIO_SAFETY) != 0) log_warn("cannot switch to SCHED_FIFO %d", PRIO_SAFETY);
    }
    rt_describe_self(g_sched, sizeof g_sched);

    int fd = -1;
    for (int i = 0; i < 100 && fd == -1; i++) {
        fd = open_sensor();
        if (fd == -1) usleep(50000);
    }
    if (fd == -1) { log_err("cannot open /dev/ecg0: %s", strerror(errno)); return 1; }

    pthread_t rtid;
    pthread_create(&rtid, NULL, resmgr_thread, (void *)(g_shadow ? "/dev/vitals_shadow" : "/dev/vitals"));

    rt_timer_t tm;
    if (rt_timer_start(&tm, SYS_SAFETY_PERIOD_NS, prio, PULSE_TICK) == -1) {
        log_err("timer: %s", strerror(errno));
        return 1;
    }

    static qrs_t q;
    static vitals_t v;
    static alarms_t a;
    static rtstats_t st_period, st_exec, st_lag;
    static char rbuf[sizeof(ecg_read_hdr_t) + READ_MAX * sizeof(ecg_sample_t)];
    qrs_init(&q, SYS_FS_HZ);
    vitals_init(&v, SYS_FS_HZ);
    alarms_init(&a);
    rtstats_init(&st_period, 15000);
    rtstats_init(&st_exec, 2000);
    rtstats_init(&st_lag, 25000);

    uint64_t last_loop = 0, last_data = sys_now_ns(), loops = 0, last_change_seen = 0;
    uint32_t dropped = 0, beats_total = 0, lag_now = 0;
    uint64_t sig_ms = 0;                         /* signal clock: sample index * 4 ms */
    ecg_sample_t last_s;
    memset(&last_s, 0, sizeof last_s);
    uint32_t alarm_lat[ALM_COUNT];
    memset(alarm_lat, 0, sizeof alarm_lat);
    bool lat_done[ALM_COUNT];
    memset(lat_done, 0, sizeof lat_done);

    board_event(g_board, 0, g_name, "%s up at %s, reading /dev/ecg0 every 10 ms",
                g_shadow ? "shadow loop" : "safety loop", g_sched);
    log_info("up at %s", g_sched);

    uint32_t epoch = g_board->ctl.stats_epoch;
    for (;;) {
        if (rt_timer_wait(&tm, NULL) == -1) continue;
        uint64_t t0 = sys_now_ns();
        if (g_board->ctl.stats_epoch != epoch) {               /* "systolectl reset" */
            epoch = g_board->ctl.stats_epoch;
            rtstats_init(&st_period, 15000);
            rtstats_init(&st_exec, 2000);
            rtstats_init(&st_lag, 25000);
            dropped = 0;
            last_loop = 0;
        }
        if (last_loop) rtstats_add(&st_period, (uint32_t)((t0 - last_loop) / 1000u));
        last_loop = t0;
        loops++;

        /* AI opinion for the advisory rule only */
        int ai_class = -1;
        float ai_conf = 0.0f;
        {
            ai_out_t ai;
            if (seq_copy(&ai, &g_board->ai, sizeof ai, &g_board->ai.seq)) {
                ai_class = ai.top_class;
                ai_conf = ai.confidence;
            }
        }
        sensor_out_t sens;
        bool have_sens = seq_copy(&sens, &g_board->sensor, sizeof sens, &g_board->sensor.seq);
        if (have_sens && sens.change_ns != last_change_seen) {    /* new scenario: re-arm latency capture */
            last_change_seen = sens.change_ns;
            memset(lat_done, 0, sizeof lat_done);
        }

        /* ---- pull every new sample from the sensor driver ---- */
        int got = 0;
        uint32_t pickup_age = 0;               /* age of the oldest new sample when we got to it */
        for (int burst = 0; burst < 64; burst++) {
            if (fd == -1) { fd = open_sensor(); if (fd == -1) break; }
            ssize_t r = read(fd, rbuf, sizeof rbuf);
            if (r < (ssize_t)sizeof(ecg_read_hdr_t)) {
                if (r == -1) { close(fd); fd = -1; }           /* driver restarted: reconnect */
                break;
            }
            const ecg_read_hdr_t *h = (const ecg_read_hdr_t *)rbuf;
            const ecg_sample_t *s = (const ecg_sample_t *)(rbuf + sizeof *h);
            dropped += h->dropped;
            if (got == 0 && h->count > 0 && t0 > s[0].t_ns) pickup_age = (uint32_t)((t0 - s[0].t_ns) / 1000u);
            for (uint32_t k = 0; k < h->count; k++) {
                vitals_on_sample(&v, &s[k]);
                qrs_beat_t b;
                if (qrs_push(&q, s[k].ecg_mv, s[k].idx, &b)) {
                    vitals_on_beat(&v, &b);
                    beats_total++;
                    if (!g_shadow) {
                        float lat = (float)((double)(sys_now_ns() - s[k].t_ns) / 1e6
                                    + (double)(s[k].idx - b.r_idx) * 1000.0 / SYS_FS_HZ);
                        uint32_t bh = g_board->beats.head;
                        beat_rec_t *rec = &g_board->beats.b[bh % BEAT_CAP];
                        rec->r_idx = b.r_idx;
                        rec->width_ms = b.width_ms;
                        rec->rr_ms = b.rr_ms;
                        rec->latency_ms = lat;
                        __atomic_store_n(&g_board->beats.head, bh + 1u, __ATOMIC_RELEASE);
                    }
                }
                last_s = s[k];
                sig_ms = (uint64_t)s[k].idx * 1000u / SYS_FS_HZ;

                if (s[k].idx % 2 == 0) {                      /* rules every 8 ms of signal */
                    alarm_inputs_t in = { vitals_hr(&v), vitals_secs_since_beat(&v), vitals_qrs_width(&v),
                                          vitals_rr_cv(&v), v.vf_score, v.spo2, v.lead_off, false, ai_class, ai_conf };
                    alarm_event_t ev[ALM_COUNT];
                    int ne = alarms_eval(&a, &in, sig_ms, ev, ALM_COUNT);
                    for (int e = 0; e < ne; e++) {
                        int id = ev[e].id;
                        if (ev[e].raised) {
                            uint64_t now = sys_now_ns();
                            if (have_sens && sens.change_ns && !lat_done[id] && now > sens.change_ns) {
                                alarm_lat[id] = (uint32_t)((now - sens.change_ns) / 1000000u);
                                lat_done[id] = true;
                                board_event(g_board, alarm_priority(id) >= APRI_MEDIUM ? 2 : 1, g_name,
                                            "ALARM %s: %s (%.2f s after the rhythm changed)",
                                            alarm_priority(id) == APRI_HIGH ? "HIGH" : alarm_priority(id) == APRI_MEDIUM ? "MEDIUM" : "LOW",
                                            alarm_text(id), alarm_lat[id] / 1000.0);
                            } else {
                                board_event(g_board, alarm_priority(id) >= APRI_MEDIUM ? 2 : 1, g_name,
                                            "ALARM %s: %s", alarm_priority(id) == APRI_HIGH ? "HIGH" :
                                            alarm_priority(id) == APRI_MEDIUM ? "MEDIUM" : "LOW", alarm_text(id));
                            }
                        } else {
                            board_event(g_board, 0, g_name, "cleared: %s", alarm_text(id));
                        }
                    }
                }
            }
            got += (int)h->count;
            if (h->count < READ_MAX) break;
        }

        uint64_t t1 = sys_now_ns();
        if (got) {
            last_data = t0;
            lag_now = (uint32_t)((t1 - last_s.t_ns) / 1000u);   /* freshness after this pass       */
            rtstats_add(&st_lag, pickup_age);                   /* worst staleness: how long the   */
        }                                                       /* oldest sample waited for us     */

        /* no samples at all for 100 ms: the sensor (or its driver) has failed */
        bool sensor_fail = (t1 - last_data) > 100000000ull;
        if (sensor_fail) {
            uint64_t t_ms = sig_ms + (t1 - last_data) / 1000000u;
            alarm_inputs_t in = { vitals_hr(&v), vitals_secs_since_beat(&v), vitals_qrs_width(&v), vitals_rr_cv(&v),
                                  v.vf_score, v.spo2, v.lead_off, true, ai_class, ai_conf };
            alarm_event_t ev[ALM_COUNT];
            int ne = alarms_eval(&a, &in, t_ms, ev, ALM_COUNT);
            for (int e = 0; e < ne; e++)
                board_event(g_board, ev[e].raised ? 2 : 0, g_name, "%s: %s",
                            ev[e].raised ? "ALARM HIGH" : "cleared", alarm_text(ev[e].id));
        }

        /* ---- publish ---- */
        int top_id;
        alarm_pri_t top = alarms_top(&a, &top_id);
        seq_write_begin(&g_out->seq);
        g_out->pid = getpid();
        g_out->loops = loops;
        g_out->hr_bpm = vitals_hr(&v);
        g_out->qrs_width_ms = vitals_qrs_width(&v);
        g_out->rr_cv = vitals_rr_cv(&v);
        g_out->vf_score = v.vf_score;
        g_out->secs_since_beat = vitals_secs_since_beat(&v);
        g_out->spo2 = v.spo2;
        g_out->lead_off = v.lead_off;
        g_out->sensor_fail = sensor_fail;
        g_out->top_priority = (uint8_t)top;
        g_out->top_alarm = (int8_t)top_id;
        for (int i = 0; i < ALM_COUNT; i++) g_out->active[i] = a.active[i];
        g_out->beats_total = beats_total;
        g_out->last_idx = last_s.idx;
        g_out->dropped = dropped;
        g_out->lag_now_us = lag_now;
        g_out->period = st_period;
        g_out->exec = st_exec;
        g_out->lag = st_lag;
        memcpy(g_out->alarm_latency_ms, alarm_lat, sizeof alarm_lat);
        seq_write_end(&g_out->seq);

        board_heartbeat(g_board, me);
        rtstats_add(&st_exec, (uint32_t)((sys_now_ns() - t0) / 1000u));
    }
}
