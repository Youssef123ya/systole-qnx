/*
 * Systole - ecgsimd: virtual ECG / SpO2 sensor driver for QNX 8.0.
 *
 *  - Resource manager at /dev/ecg0 (QNX resmgr framework, one cursor per open()):
 *      read()   binary frames: ecg_read_hdr_t followed by the ecg_sample_t records produced since
 *               this file descriptor last read; a reader that falls behind is told how many it lost
 *      write()  text commands: "scenario <name>", "hr <bpm>|auto", "seed <n>", "freeze <ms>", "unfreeze"
 *  - Sample clock: a SCHED_FIFO 62 thread woken every 4 ms by a timer pulse generates one sample of
 *    the synthetic patient and appends it to the shared-memory waveform ring (for the dashboard).
 *
 *    echo "scenario afib" > /dev/ecg0
 */
struct ecg_ocb;
#define IOFUNC_OCB_T struct ecg_ocb
#define RESMGR_OCB_T struct ecg_ocb
#include <sys/iofunc.h>
#include <sys/dispatch.h>

#include "systole/board.h"
#include "systole/ecgmodel.h"
#include "systole/log.h"
#include "systole/proto.h"
#include "systole/rt.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/neutrino.h>
#include <unistd.h>

struct ecg_ocb {
    iofunc_ocb_t hdr;                  /* must be first */
    uint32_t     cursor;               /* next ring index this client will read */
};

static board_t   *g_board;
static ecgmodel_t g_model;
static uint64_t   g_seed = 2026;
static uint32_t   g_base_idx;          /* keeps sample indexes monotonic across driver restarts */

/* commands are handed from the resmgr thread to the sample thread through these */
static volatile int      g_cmd_scn = -1;
static volatile int      g_cmd_hr = -1;          /* -1 none, 0 auto, else bpm */
static volatile int64_t  g_cmd_seed = -1;
static volatile uint64_t g_frozen_until;         /* sys_now_ns(), 0 = running */

static IOFUNC_OCB_T *ocb_calloc(resmgr_context_t *ctp, IOFUNC_ATTR_T *attr)
{
    struct ecg_ocb *o = calloc(1, sizeof *o);
    if (o) o->cursor = __atomic_load_n(&g_board->wave.head, __ATOMIC_ACQUIRE);  /* stream from "now" */
    return o;
}

static void ocb_free(IOFUNC_OCB_T *o)
{
    free(o);
}

static int io_read(resmgr_context_t *ctp, io_read_t *msg, RESMGR_OCB_T *ocb)
{
    int status = iofunc_read_verify(ctp, msg, &ocb->hdr, NULL);
    if (status != EOK) return status;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) return ENOSYS;
    if (msg->i.nbytes < sizeof(ecg_read_hdr_t)) return EINVAL;

    const uint32_t keep = WAVE_CAP - 64;              /* never read slots the writer is about to reuse */
    uint32_t head = __atomic_load_n(&g_board->wave.head, __ATOMIC_ACQUIRE);
    uint32_t cur = ocb->cursor;
    uint32_t avail = head - cur;
    ecg_read_hdr_t hdr = { 0, 0, head, g_frozen_until ? 1u : 0u };
    if (avail > keep) {
        hdr.dropped = avail - keep;
        cur = head - keep;
        avail = keep;
    }
    uint32_t room = (uint32_t)((msg->i.nbytes - sizeof hdr) / sizeof(ecg_sample_t));
    uint32_t n = MIN(avail, room);
    hdr.count = n;

    iov_t iov[3];
    int parts = 1;
    SETIOV(&iov[0], &hdr, sizeof hdr);
    if (n) {
        uint32_t pos = cur % WAVE_CAP;
        uint32_t n1 = MIN(n, WAVE_CAP - pos);
        SETIOV(&iov[1], &g_board->wave.s[pos], n1 * sizeof(ecg_sample_t));
        parts = 2;
        if (n > n1) {
            SETIOV(&iov[2], &g_board->wave.s[0], (n - n1) * sizeof(ecg_sample_t));
            parts = 3;
        }
    }
    size_t total = sizeof hdr + (size_t)n * sizeof(ecg_sample_t);
    ocb->cursor = cur + n;
    _IO_SET_READ_NBYTES(ctp, total);
    MsgReplyv(ctp->rcvid, (long)total, iov, parts);
    return _RESMGR_NOREPLY;
}

static int handle_command(char *cmd, char *why, size_t why_len)
{
    char *arg = cmd;
    while (*arg && !isspace((unsigned char)*arg)) arg++;
    if (*arg) *arg++ = '\0';
    while (isspace((unsigned char)*arg)) arg++;

    if (!strcmp(cmd, "scenario")) {
        int s = scenario_from_name(arg);
        if (s < 0) { snprintf(why, why_len, "unknown scenario '%s'", arg); return EINVAL; }
        g_cmd_scn = s;
    } else if (!strcmp(cmd, "hr")) {
        g_cmd_hr = !strcmp(arg, "auto") ? 0 : atoi(arg);
    } else if (!strcmp(cmd, "seed")) {
        g_cmd_seed = atoll(arg);
    } else if (!strcmp(cmd, "freeze")) {
        int ms = atoi(arg) > 0 ? atoi(arg) : 3000;
        g_frozen_until = sys_now_ns() + (uint64_t)ms * 1000000ull;
        board_event(g_board, 3, "ecgsimd", "sensor fault injected: no samples for %d ms", ms);
    } else if (!strcmp(cmd, "unfreeze")) {
        g_frozen_until = 0;
    } else {
        snprintf(why, why_len, "unknown command '%s'", cmd);
        return EINVAL;
    }
    return EOK;
}

static int io_write(resmgr_context_t *ctp, io_write_t *msg, RESMGR_OCB_T *ocb)
{
    int status = iofunc_write_verify(ctp, msg, &ocb->hdr, NULL);
    if (status != EOK) return status;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) return ENOSYS;

    char buf[128];
    size_t n = msg->i.nbytes, take = MIN(n, sizeof buf - 1);
    if (resmgr_msgread(ctp, buf, take, sizeof(msg->i)) == -1) return errno;
    buf[take] = '\0';
    char *end = buf + strlen(buf);
    while (end > buf && isspace((unsigned char)end[-1])) *--end = '\0';

    char why[96] = "";
    status = handle_command(buf, why, sizeof why);
    if (status != EOK) {
        log_warn("rejected command: %s", why);
        return status;
    }
    _IO_SET_WRITE_NBYTES(ctp, n);
    return EOK;
}

static void publish_sensor(const rtstats_t *period, uint64_t ticks)
{
    sensor_out_t *s = &g_board->sensor;
    seq_write_begin(&s->seq);
    s->pid = getpid();
    s->ticks = ticks;
    s->scenario = (uint8_t)g_model.scenario;
    s->frozen = g_frozen_until ? 1 : 0;
    s->hr_override = (float)g_model.hr_override;
    s->period = *period;
    seq_write_end(&s->seq);
}

static void apply_commands(void)
{
    if (g_cmd_seed >= 0) {
        g_seed = (uint64_t)g_cmd_seed;
        g_cmd_seed = -1;
        scenario_t keep = g_model.scenario;
        g_base_idx += g_model.idx;
        ecgmodel_init(&g_model, g_seed, keep);
        board_event(g_board, 0, "ecgsimd", "new patient (seed %llu)", (unsigned long long)g_seed);
    }
    if (g_cmd_scn >= 0) {
        int s = g_cmd_scn;
        g_cmd_scn = -1;
        ecgmodel_set_scenario(&g_model, (scenario_t)s);
        sensor_out_t *so = &g_board->sensor;
        seq_write_begin(&so->seq);
        so->scenario = (uint8_t)s;
        so->change_idx = g_base_idx + g_model.idx;
        so->change_ns = sys_now_ns();
        seq_write_end(&so->seq);
        board_event(g_board, 0, "ecgsimd", "patient scenario -> %s", scenario_name(s));
        log_info("scenario -> %s", scenario_name(s));
    }
    if (g_cmd_hr >= 0) {
        int hr = g_cmd_hr;
        g_cmd_hr = -1;
        ecgmodel_set_hr(&g_model, (double)hr);
        if (hr) board_event(g_board, 0, "ecgsimd", "heart rate forced to %d bpm", hr);
        else board_event(g_board, 0, "ecgsimd", "heart rate back to the scenario default");
    }
}

static void *sample_clock(void *arg)
{
    rt_timer_t tm;
    if (rt_timer_start(&tm, SYS_SAMPLE_PERIOD_NS, PRIO_SAMPLER, PULSE_TICK) == -1) {
        log_err("sample timer: %s", strerror(errno));
        exit(1);
    }
    rtstats_t period;
    rtstats_init(&period, 6000);
    uint64_t last = 0, ticks = 0;

    uint32_t epoch = g_board->ctl.stats_epoch;
    for (;;) {
        if (rt_timer_wait(&tm, NULL) == -1) continue;
        uint64_t now = sys_now_ns();
        if (g_board->ctl.stats_epoch != epoch) {
            epoch = g_board->ctl.stats_epoch;
            rtstats_init(&period, 6000);
            last = 0;
        }
        if (last) rtstats_add(&period, (uint32_t)((now - last) / 1000u));
        last = now;
        ticks++;

        apply_commands();
        if (g_frozen_until && now >= g_frozen_until) {
            g_frozen_until = 0;
            board_event(g_board, 0, "ecgsimd", "sensor fault cleared");
        }
        if (!g_frozen_until) {
            ecg_sample_t s;
            ecgmodel_step(&g_model, &s);
            s.idx += g_base_idx;
            s.t_ns = now;
            uint32_t h = g_board->wave.head;
            g_board->wave.s[h % WAVE_CAP] = s;
            __atomic_store_n(&g_board->wave.head, h + 1u, __ATOMIC_RELEASE);
        }
        if (ticks % 25 == 0) publish_sensor(&period, ticks);   /* 10 Hz */
        board_heartbeat(g_board, PROC_ECGSIMD);
    }
    return NULL;
}

int main(int argc, char **argv)
{
    int verbose = 0, opt;
    const char *start_scn = NULL;
    while ((opt = getopt(argc, argv, "s:S:v")) != -1) {
        if (opt == 's') g_seed = strtoull(optarg, NULL, 10);
        else if (opt == 'S') start_scn = optarg;
        else if (opt == 'v') verbose = 1;
        else { fprintf(stderr, "usage: ecgsimd [-s seed] [-S scenario] [-v]\n"); return 2; }
    }
    log_init("ecgsimd", verbose);
    g_board = board_open(5000);
    if (!g_board) { log_err("shared board not found (is supervisord running?)"); return 1; }
    rt_lock_memory();
    seq_reset(&g_board->sensor.seq);

    /* a restarted driver resumes the same patient and scenario, with continuous sample indexes */
    scenario_t scn = SCN_NORMAL;
    if (g_board->sensor.ticks > 0) scn = (scenario_t)g_board->sensor.scenario;
    if (start_scn && scenario_from_name(start_scn) >= 0) scn = (scenario_t)scenario_from_name(start_scn);
    ecgmodel_init(&g_model, g_seed, scn);
    g_base_idx = __atomic_load_n(&g_board->wave.head, __ATOMIC_ACQUIRE);

    /* ---- resource manager: /dev/ecg0 ---- */
    dispatch_t *dpp = dispatch_create();
    if (!dpp) { log_err("dispatch_create: %s", strerror(errno)); return 1; }
    resmgr_attr_t rattr;
    memset(&rattr, 0, sizeof rattr);
    rattr.nparts_max = 4;
    rattr.msg_max_size = 4096;

    static resmgr_connect_funcs_t connect_funcs;
    static resmgr_io_funcs_t io_funcs;
    static iofunc_attr_t attr;
    static iofunc_funcs_t ocb_funcs = { .nfuncs = _IOFUNC_NFUNCS, .ocb_calloc = ocb_calloc, .ocb_free = ocb_free };
    static iofunc_mount_t mount;
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs, _RESMGR_IO_NFUNCS, &io_funcs);
    io_funcs.read = io_read;
    io_funcs.write = io_write;
    iofunc_attr_init(&attr, S_IFCHR | 0666, NULL, NULL);
    mount.funcs = &ocb_funcs;
    attr.mount = &mount;
    if (resmgr_attach(dpp, &rattr, "/dev/ecg0", _FTYPE_ANY, 0, &connect_funcs, &io_funcs, &attr) == -1) {
        log_err("resmgr_attach /dev/ecg0: %s", strerror(errno));
        return 1;
    }

    /* ---- sample clock thread: SCHED_FIFO 62 ---- */
    pthread_attr_t ta;
    rt_thread_attr(&ta, SCHED_FIFO, PRIO_SAMPLER);
    pthread_t tid;
    if (pthread_create(&tid, &ta, sample_clock, NULL) != 0) {
        log_err("cannot start sample clock thread");
        return 1;
    }
    pthread_setname_np(tid, "sample-clock");

    board_event(g_board, 0, "ecgsimd", "sensor driver up: /dev/ecg0, 250 Hz clock at FIFO %d, scenario %s",
                PRIO_SAMPLER, scenario_name(scn));
    log_info("up: /dev/ecg0, seed %llu, scenario %s", (unsigned long long)g_seed, scenario_name(scn));

    dispatch_context_t *ctp = dispatch_context_alloc(dpp);
    for (;;) {
        if (!(ctp = dispatch_block(ctp))) {
            log_err("dispatch_block: %s", strerror(errno));
            return 1;
        }
        dispatch_handler(ctp);
    }
}
