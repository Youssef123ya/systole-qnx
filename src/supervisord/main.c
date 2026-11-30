/*
 * Systole - supervisord: starts, watches and restarts every component.
 *
 *  - Creates the shared board, then spawns each component with posix_spawn at its scheduling class.
 *  - A reaper thread (FIFO 63) blocks in waitpid() and turns every death into a pulse, so a crashed
 *    component is respawned within milliseconds.
 *  - A 10 ms timer pulse drives the heartbeat watchdog: a component that stops beating (frozen,
 *    deadlocked, SIGSTOPped) is killed and restarted.
 *  - Control channel "systole_ctl" (name_attach + MsgReceive): scenario changes, fault injection,
 *    status. Used by systolectl and by the dashboard through gatewayd.
 */
#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include <sys/procmgr.h>

#include "systole/board.h"
#include "systole/log.h"
#include "systole/proto.h"
#include "systole/rt.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

typedef struct {
    const char *bin;          /* executable in the bin directory     */
    const char *arg;          /* optional extra argument             */
    int         policy, prio; /* scheduling class at spawn time      */
    bool        critical;     /* restart automatically when it dies  */
    uint32_t    watchdog_ms;  /* 0 = no heartbeat watchdog           */
    bool        autostart;
} comp_t;

static const comp_t k_comps[PROC_COUNT] = {
    [PROC_ECGSIMD]  = { "ecgsimd",  NULL,       SCHED_FIFO,  PRIO_SAMPLER, true,   60, true  },
    [PROC_VITALSD]  = { "vitalsd",  NULL,       SCHED_FIFO,  PRIO_SAFETY,  true,   60, true  },
    [PROC_SHADOWD]  = { "vitalsd",  "--shadow", SCHED_OTHER, PRIO_SHADOW,  true,    0, true  },
    [PROC_AICLASSD] = { "aiclassd", NULL,       SCHED_FIFO,  PRIO_AI_LOW,  true, 5000, true  },
    [PROC_GATEWAYD] = { "gatewayd", NULL,       SCHED_RR,    PRIO_GATEWAY, true,    0, true  },
    [PROC_LOADGEN]  = { "loadgen",  NULL,       SCHED_FIFO,  PRIO_LOADGEN, false,   0, false },
};

static board_t *g_board;
static char     g_bindir[256] = "/data/systole/bin";
static int      g_self_coid;
static bool     g_stopping[PROC_COUNT];
static uint64_t g_hb_at_spawn[PROC_COUNT];
static bool     g_restart_pending[PROC_COUNT];
static int      g_load_threads = 0;
static uint64_t g_load_until;          /* CPU storm auto-stop deadline (sys_now_ns) */

/* ------------------------------------------------------------------ spawning ------------ */
static int spawn_comp(proc_id_t id)
{
    const comp_t *c = &k_comps[id];
    proc_slot_t *ps = &g_board->proc[id];
    char path[320], nthreads[16];
    snprintf(path, sizeof path, "%s/%s", g_bindir, c->bin);
    char *argv[6];
    int ac = 0;
    argv[ac++] = (char *)g_proc_names[id];          /* shadowd is vitalsd with argv[0] = "shadowd" */
    if (c->arg) argv[ac++] = (char *)c->arg;
    if (id == PROC_LOADGEN) {
        snprintf(nthreads, sizeof nthreads, "%d", g_load_threads > 0 ? g_load_threads : (int)g_board->ncpu);
        argv[ac++] = "-t";
        argv[ac++] = nthreads;
    }
    argv[ac] = NULL;

    posix_spawnattr_t sa;
    posix_spawnattr_init(&sa);
    struct sched_param sp;
    memset(&sp, 0, sizeof sp);
    sp.sched_priority = c->prio;
    posix_spawnattr_setschedpolicy(&sa, c->policy);
    posix_spawnattr_setschedparam(&sa, &sp);
    posix_spawnattr_setflags(&sa, POSIX_SPAWN_SETSCHEDULER | POSIX_SPAWN_SETSCHEDPARAM);

    pid_t pid;
    int rc = posix_spawn(&pid, path, NULL, &sa, argv, environ);
    posix_spawnattr_destroy(&sa);
    if (rc != 0) {
        ps->state = PS_FAILED;
        snprintf(ps->reason, sizeof ps->reason, "spawn failed: %s", strerror(rc));
        log_err("spawn %s: %s", path, strerror(rc));
        board_event(g_board, 3, "supervisor", "cannot start %s: %s", g_proc_names[id], strerror(rc));
        return -1;
    }
    g_hb_at_spawn[id] = ps->heartbeat;
    ps->pid = pid;
    ps->prio = (uint8_t)(id == PROC_AICLASSD ? PRIO_AI_HIGH : c->prio);   /* AI switches to sporadic 55 */
    ps->critical = c->critical;
    ps->watchdog_ms = c->watchdog_ms;
    ps->started_ns = sys_now_ns();
    ps->state = PS_STARTING;
    g_stopping[id] = false;
    log_info("started %s pid %d", g_proc_names[id], pid);
    return 0;
}

static int find_proc(const char *name)
{
    for (int i = 0; i < PROC_COUNT; i++)
        if (!strcmp(name, g_proc_names[i])) return i;
    if (!strcmp(name, "ai")) return PROC_AICLASSD;
    if (!strcmp(name, "sensor")) return PROC_ECGSIMD;
    if (!strcmp(name, "safety")) return PROC_VITALSD;
    return -1;
}

/* ------------------------------------------------------------------ reaper -------------- */
static void *reaper(void *arg)
{
    rt_set_fifo(PRIO_SUPERVISOR);
    for (;;) {
        int status;
        pid_t pid = waitpid(-1, &status, 0);
        if (pid == -1) {
            usleep(errno == ECHILD ? 20000 : 1000);
            continue;
        }
        uint64_t now = sys_now_ns();
        for (int i = 0; i < PROC_COUNT; i++) {
            proc_slot_t *ps = &g_board->proc[i];
            if (ps->pid == pid) {
                ps->exit_ns = now;
                ps->exit_status = status;
                MsgSendPulse(g_self_coid, PRIO_SUPERVISOR, PULSE_CHILD, i);
                break;
            }
        }
    }
    return NULL;
}

static void handle_exit(int id)
{
    proc_slot_t *ps = &g_board->proc[id];
    int st = ps->exit_status;
    char why[40];
    if (ps->state == PS_FROZEN) sys_strlcpy(why, ps->reason, sizeof why);
    else if (WIFSIGNALED(st)) snprintf(why, sizeof why, "killed by signal %d", WTERMSIG(st));
    else snprintf(why, sizeof why, "exited with code %d", WEXITSTATUS(st));
    sys_strlcpy(ps->reason, why, sizeof ps->reason);
    int old_pid = ps->pid;
    ps->pid = 0;

    if (id == PROC_LOADGEN) g_board->ctl.loadgen_threads = 0;
    if (ps->critical && !g_stopping[id]) {
        ps->state = PS_RESTARTING;
        ps->restarts++;
        g_restart_pending[id] = true;
        board_event(g_board, 3, "supervisor", "%s (pid %d) %s - restarting", g_proc_names[id], old_pid, why);
        spawn_comp((proc_id_t)id);
    } else {
        ps->state = PS_STOPPED;
        board_event(g_board, 0, "supervisor", "%s stopped (%s)", g_proc_names[id], why);
    }
}

/* ------------------------------------------------------------------ watchdog ------------ */
static void watchdog(void)
{
    uint64_t now = sys_now_ns();
    proc_slot_t *lg = &g_board->proc[PROC_LOADGEN];
    if (lg->pid > 0 && g_load_until && now > g_load_until) {
        g_load_until = 0;
        g_stopping[PROC_LOADGEN] = true;
        kill(lg->pid, SIGTERM);
        board_event(g_board, 0, "fault", "CPU storm ended (time limit)");
    }
    for (int i = 0; i < PROC_COUNT; i++) {
        proc_slot_t *ps = &g_board->proc[i];
        if (ps->pid <= 0) continue;
        uint64_t hb = ps->heartbeat;
        if (ps->state == PS_STARTING && hb != g_hb_at_spawn[i]) {
            ps->state = PS_RUNNING;
            if (g_restart_pending[i]) {
                g_restart_pending[i] = false;
                ps->restart_us = (uint32_t)((ps->hb_ns - ps->exit_ns) / 1000u);
                board_event(g_board, 0, "supervisor", "%s back in %.1f ms (pid %d)", g_proc_names[i],
                            ps->restart_us / 1000.0, ps->pid);
            }
        }
        if (ps->state == PS_RUNNING && ps->watchdog_ms) {
            /* read the heartbeat before the clock: the component may beat on another CPU between the
             * two reads, and a heartbeat newer than "now" must count as age 0, not as a huge age */
            uint64_t hb_ns = ps->hb_ns;
            uint64_t t = sys_now_ns();
            uint64_t age_ns = t > hb_ns ? t - hb_ns : 0;
            uint64_t age_ms = age_ns / 1000000u;
            if (age_ms > ps->watchdog_ms) {
                ps->state = PS_FROZEN;
                ps->detect_us = (uint32_t)(age_ns / 1000u);
                snprintf(ps->reason, sizeof ps->reason, "watchdog: silent %llu ms", (unsigned long long)age_ms);
                board_event(g_board, 3, "supervisor", "watchdog: %s silent for %llu ms - killing pid %d",
                            g_proc_names[i], (unsigned long long)age_ms, ps->pid);
                kill(ps->pid, SIGKILL);
            }
        }
    }
}

/* ------------------------------------------------------------------ commands ------------ */
static int sensor_write(const char *cmd, char *out, size_t n)
{
    int fd = open("/dev/ecg0", O_WRONLY);
    if (fd == -1) { snprintf(out, n, "sensor driver unavailable: %s", strerror(errno)); return errno; }
    ssize_t r = write(fd, cmd, strlen(cmd));
    int err = errno;
    close(fd);
    if (r < 0) { snprintf(out, n, "sensor rejected '%s': %s", cmd, strerror(err)); return err; }
    return 0;
}

static void status_text(char *out, size_t n)
{
    size_t len = 0;
    uint64_t now = sys_now_ns();
    len += (size_t)snprintf(out + len, n - len, "%-9s %6s %-10s %4s %8s %10s  %s\n",
                            "process", "pid", "state", "prio", "restarts", "heartbeat", "last event");
    for (int i = 0; i < PROC_COUNT && len < n; i++) {
        proc_slot_t *ps = &g_board->proc[i];
        char hb[16] = "-";
        uint64_t hb_ns = ps->hb_ns;
        if (ps->pid > 0 && hb_ns) snprintf(hb, sizeof hb, "%llums", (unsigned long long)(now > hb_ns ? (now - hb_ns) / 1000000u : 0));
        len += (size_t)snprintf(out + len, n - len, "%-9s %6d %-10s %4u %8u %10s  %s\n", ps->name, ps->pid,
                                proc_state_name(ps->state), ps->prio, ps->restarts, hb, ps->reason);
    }
}

static int handle_cmd(char *text, char *out, size_t n)
{
    char *argv[4] = { 0 };
    int argc = 0;
    for (char *p = strtok(text, " \t\r\n"); p && argc < 4; p = strtok(NULL, " \t\r\n")) argv[argc++] = p;
    if (!argc) { snprintf(out, n, "empty command"); return EINVAL; }
    const char *c = argv[0];
    out[0] = '\0';

    if (!strcmp(c, "status") || !strcmp(c, "ps")) {
        status_text(out, n);
        return 0;
    }
    if (!strcmp(c, "scenario") && argc >= 2) {
        char cmd[64];
        snprintf(cmd, sizeof cmd, "scenario %s", argv[1]);
        int rc = sensor_write(cmd, out, n);
        if (!rc) snprintf(out, n, "scenario -> %s", argv[1]);
        return rc;
    }
    if ((!strcmp(c, "hr") || !strcmp(c, "seed")) && argc >= 2) {
        char cmd[64];
        snprintf(cmd, sizeof cmd, "%s %s", c, argv[1]);
        int rc = sensor_write(cmd, out, n);
        if (!rc) snprintf(out, n, "%s -> %s", c, argv[1]);
        return rc;
    }
    if (!strcmp(c, "sensor") && argc >= 2 && !strcmp(argv[1], "fault")) {
        char cmd[64];
        snprintf(cmd, sizeof cmd, "freeze %s", argc >= 3 ? argv[2] : "3000");
        int rc = sensor_write(cmd, out, n);
        if (!rc) snprintf(out, n, "sensor stops delivering samples for %s ms", argc >= 3 ? argv[2] : "3000");
        return rc;
    }
    if ((!strcmp(c, "kill") || !strcmp(c, "freeze") || !strcmp(c, "restart")) && argc >= 2) {
        int id = find_proc(argv[1]);
        if (id < 0) { snprintf(out, n, "unknown process '%s'", argv[1]); return EINVAL; }
        proc_slot_t *ps = &g_board->proc[id];
        if (ps->pid <= 0) { snprintf(out, n, "%s is not running", ps->name); return ESRCH; }
        if (!strcmp(c, "kill")) {
            board_event(g_board, 3, "fault", "fault injection: kill -9 %s (pid %d)", ps->name, ps->pid);
            kill(ps->pid, SIGKILL);
            snprintf(out, n, "sent SIGKILL to %s (pid %d)", ps->name, ps->pid);
        } else if (!strcmp(c, "freeze")) {
            board_event(g_board, 3, "fault", "fault injection: freeze %s (SIGSTOP pid %d)%s", ps->name, ps->pid,
                        ps->watchdog_ms ? "" : " - no watchdog on this process");
            kill(ps->pid, SIGSTOP);
            snprintf(out, n, "sent SIGSTOP to %s (pid %d)", ps->name, ps->pid);
        } else {
            board_event(g_board, 0, "supervisor", "restart requested for %s", ps->name);
            kill(ps->pid, SIGTERM);
            snprintf(out, n, "restarting %s", ps->name);
        }
        return 0;
    }
    if (!strcmp(c, "ai") && argc >= 3 && !strcmp(argv[1], "runaway")) {
        bool on = !strcmp(argv[2], "on");
        g_board->ctl.ai_runaway = on ? 1u : 0u;
        board_event(g_board, on ? 3 : 0, "fault", on ? "fault injection: AI runaway - aiclassd spins on every core"
                                                  : "AI runaway stopped");
        snprintf(out, n, "AI runaway %s", on ? "on" : "off");
        return 0;
    }
    if (!strcmp(c, "load") && argc >= 2) {
        proc_slot_t *ps = &g_board->proc[PROC_LOADGEN];
        if (!strcmp(argv[1], "on")) {
            if (ps->pid > 0) { snprintf(out, n, "CPU storm already running"); return 0; }
            int secs = argc >= 3 ? atoi(argv[2]) : LOADGEN_MAX_S;
            if (secs <= 0 || secs > LOADGEN_MAX_S) secs = LOADGEN_MAX_S;
            g_load_threads = 0;                                   /* one spinner per CPU */
            if (spawn_comp(PROC_LOADGEN) != 0) { snprintf(out, n, "cannot start loadgen"); return EIO; }
            g_load_until = sys_now_ns() + (uint64_t)secs * 1000000000ull;
            board_event(g_board, 3, "fault", "fault injection: CPU storm - loadgen spins on all %u cores at FIFO %d for %d s",
                        g_board->ncpu, PRIO_LOADGEN, secs);
            snprintf(out, n, "CPU storm started for %d s", secs);
        } else {
            if (ps->pid > 0) { g_stopping[PROC_LOADGEN] = true; kill(ps->pid, SIGTERM); }
            board_event(g_board, 0, "fault", "CPU storm stopped");
            snprintf(out, n, "CPU storm stopped");
        }
        return 0;
    }
    if (!strcmp(c, "reset")) {
        g_board->ctl.stats_epoch++;
        board_event(g_board, 0, "supervisor", "statistics reset");
        snprintf(out, n, "statistics reset");
        return 0;
    }
    if (!strcmp(c, "help")) {
        snprintf(out, n, "commands: status | scenario <name> | hr <bpm>|auto | seed <n> | kill <proc> | freeze <proc> |"
                         " restart <proc> | sensor fault [ms] | ai runaway on|off | load on [threads]|off | reset");
        return 0;
    }
    snprintf(out, n, "unknown command '%s' (try help)", c);
    return EINVAL;
}

/* ------------------------------------------------------------------ main ---------------- */
static void shutdown_all(int sig)
{
    (void)sig;
    for (int i = 0; i < PROC_COUNT; i++) {
        g_stopping[i] = true;
        if (g_board->proc[i].pid > 0) kill(g_board->proc[i].pid, SIGTERM);
    }
    _exit(0);
}

int main(int argc, char **argv)
{
    int verbose = 0, daemonize = 0, have_dir = 0, opt;
    while ((opt = getopt(argc, argv, "d:bv")) != -1) {
        if (opt == 'd') { sys_strlcpy(g_bindir, optarg, sizeof g_bindir); have_dir = 1; }
        else if (opt == 'b') daemonize = 1;
        else if (opt == 'v') verbose = 1;
        else { fprintf(stderr, "usage: supervisord [-d bindir] [-b] [-v]\n"); return 2; }
    }
    if (!have_dir && strchr(argv[0], '/')) {          /* default: the directory supervisord lives in */
        char dir[256];
        sys_strlcpy(dir, argv[0], sizeof dir);
        *strrchr(dir, '/') = '\0';
        if (!realpath(dir[0] ? dir : "/", g_bindir)) sys_strlcpy(g_bindir, dir, sizeof g_bindir);
    }
    if (daemonize) procmgr_daemon(EXIT_SUCCESS, 0);
    log_init("supervisord", verbose);

    g_board = board_create();
    if (!g_board) { log_err("cannot create shared board: %s", strerror(errno)); return 1; }
    rt_lock_memory();
    rt_set_fifo(PRIO_SUPERVISOR);
    signal(SIGTERM, shutdown_all);
    signal(SIGINT, shutdown_all);

    name_attach_t *att = name_attach(NULL, CTL_NAME, 0);
    if (!att) { log_err("name_attach %s: %s", CTL_NAME, strerror(errno)); return 1; }
    g_self_coid = ConnectAttach(0, 0, att->chid, _NTO_SIDE_CHANNEL, 0);

    pthread_t rt;
    pthread_create(&rt, NULL, reaper, NULL);

    timer_t wd;
    struct sigevent ev;
    SIGEV_PULSE_INIT(&ev, g_self_coid, PRIO_SUPERVISOR, PULSE_WATCHDOG, 0);
    timer_create(CLOCK_MONOTONIC, &ev, &wd);
    struct itimerspec its = { { 0, SYS_WATCHDOG_PERIOD_NS }, { 0, SYS_WATCHDOG_PERIOD_NS } };
    timer_settime(wd, 0, &its, NULL);

    board_event(g_board, 0, "supervisor", "Systole %s starting on %s (%u CPUs), binaries in %s",
                SYSTOLE_VERSION, g_board->node, g_board->ncpu, g_bindir);
    for (int i = 0; i < PROC_COUNT; i++) {
        if (!k_comps[i].autostart) continue;
        spawn_comp((proc_id_t)i);
        if (i == PROC_ECGSIMD) usleep(150000);        /* /dev/ecg0 must exist before readers start */
    }

    union {
        uint16_t       type;
        struct _pulse  pulse;
        ctl_req_t      req;
    } msg;
    static ctl_rep_t rep;
    for (;;) {
        int rcvid = MsgReceive(att->chid, &msg, sizeof msg, NULL);
        if (rcvid == -1) continue;
        if (rcvid == 0) {
            switch (msg.pulse.code) {
            case PULSE_CHILD:    handle_exit(msg.pulse.value.sival_int); break;
            case PULSE_WATCHDOG: watchdog(); break;
            case _PULSE_CODE_DISCONNECT: ConnectDetach(msg.pulse.scoid); break;
            default: break;
            }
            continue;
        }
        if (msg.type == _IO_CONNECT) { MsgReply(rcvid, EOK, NULL, 0); continue; }   /* name_open() */
        if (msg.type > _IO_BASE && msg.type <= _IO_MAX) { MsgError(rcvid, ENOSYS); continue; }
        if (msg.type != CTL_MSG_TYPE) { MsgError(rcvid, ENOSYS); continue; }
        msg.req.text[CTL_TEXT_MAX - 1] = '\0';
        char logged[CTL_TEXT_MAX];
        sys_strlcpy(logged, msg.req.text, sizeof logged);
        memset(&rep, 0, sizeof rep);
        rep.status = handle_cmd(msg.req.text, rep.text, sizeof rep.text);
        log_info("cmd '%s' -> %d", logged, rep.status);
        MsgReply(rcvid, EOK, &rep, sizeof rep);
    }
}
