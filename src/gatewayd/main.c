/*
 * Systole - gatewayd: the central-station gateway. A small HTTP/1.1 + Server-Sent-Events server
 * written for QNX (POSIX sockets over io-sock), running at SCHED_RR 40.
 *
 *   GET  /            dashboard (HTML/CSS/JS baked into the binary by tools/embed_web.py)
 *   GET  /events      live stream: one JSON frame every 40 ms (25 fps)
 *   GET  /api/status  one JSON snapshot
 *   POST /api/cmd     body = control command (forwarded to supervisord with MsgSend)
 *
 * gatewayd only reads the shared board; it never sits in the safety path, so a slow browser or a
 * dead network can never delay an alarm.
 */
#include "systole/board.h"
#include "systole/ctl.h"
#include "systole/log.h"
#include "systole/proto.h"
#include "systole/rt.h"
#include "web_assets.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#define PORT         8080
#define MAX_CLIENTS  12
#define FRAME_CAP    (96 * 1024)
#define HISTORY_S    6

static board_t     *g_board;
static volatile int g_clients;

/* ------------------------------------------------------------------ JSON builder --------- */
typedef struct { char *buf; size_t len, cap; } jb_t;

static void jb(jb_t *j, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void jb(jb_t *j, const char *fmt, ...)
{
    if (j->len >= j->cap) return;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(j->buf + j->len, j->cap - j->len, fmt, ap);
    va_end(ap);
    if (n > 0) j->len = MIN(j->len + (size_t)n, j->cap);
}

static void jb_str(jb_t *j, const char *s)
{
    jb(j, "\"");
    for (; *s && j->len + 8 < j->cap; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') jb(j, "\\%c", c);
        else if (c < 0x20) jb(j, "\\u%04x", c);
        else j->buf[j->len++] = (char)c;
    }
    jb(j, "\"");
}

static void loop_json(jb_t *j, const char *key, const vitals_out_t *v, const proc_slot_t *ps, uint64_t now)
{
    uint64_t hb_ns = ps->hb_ns;
    double age = hb_ns && now > hb_ns ? (double)(now - hb_ns) / 1e6 : 0.0;
    jb(j, "\"%s\":{\"hr\":%.0f,\"spo2\":%u,\"qrs\":%.0f,\"cv\":%.3f,\"vf\":%.2f,\"since\":%.1f,\"lead\":%u,\"sf\":%u,"
          "\"pri\":%u,\"top\":%d,\"lag\":%.2f,\"lag99\":%.2f,\"lagmax\":%.2f,\"per99\":%.2f,\"permax\":%.2f,"
          "\"exec\":%.3f,\"lost\":%u,\"beats\":%u,\"age\":%.1f,\"al\":[",
       key, v->hr_bpm, v->spo2, v->qrs_width_ms, v->rr_cv, v->vf_score, v->secs_since_beat, v->lead_off,
       v->sensor_fail, v->top_priority, v->top_alarm, v->lag_now_us / 1000.0, rtstats_pct(&v->lag, 99.0) / 1000.0,
       v->lag.max_us / 1000.0, rtstats_pct(&v->period, 99.0) / 1000.0, v->period.max_us / 1000.0,
       v->exec.max_us / 1000.0, v->dropped, v->beats_total, age);
    int first = 1;
    for (int i = 0; i < ALM_COUNT; i++)
        if (v->active[i]) { jb(j, "%s%d", first ? "" : ",", i); first = 0; }
    jb(j, "],\"lat\":[");
    for (int i = 0; i < ALM_COUNT; i++) jb(j, "%s%u", i ? "," : "", v->alarm_latency_ms[i]);
    jb(j, "]}");
}

/* One frame. wave/beat/event cursors are per client; pass NULL to skip the streams. */
static void build_frame(jb_t *j, uint32_t *wave_cur, uint32_t *beat_cur, uint32_t *ev_cur)
{
    board_t *b = g_board;
    uint64_t now = sys_now_ns();
    vitals_out_t v, s;
    ai_out_t ai;
    sensor_out_t sen;
    memset(&v, 0, sizeof v);
    memset(&s, 0, sizeof s);
    memset(&ai, 0, sizeof ai);
    memset(&sen, 0, sizeof sen);
    seq_copy(&v, &b->vitals, sizeof v, &b->vitals.seq);
    seq_copy(&s, &b->shadow, sizeof s, &b->shadow.seq);
    seq_copy(&ai, &b->ai, sizeof ai, &b->ai.seq);
    seq_copy(&sen, &b->sensor, sizeof sen, &b->sensor.seq);

    jb(j, "{\"t\":%.0f,\"node\":", (double)(now - b->boot_ns) / 1e6);
    jb_str(j, b->node);
    jb(j, ",\"ncpu\":%u,\"scn\":\"%s\",\"frozen\":%u,\"load\":%u,\"sper99\":%.3f,",
       b->ncpu, scenario_name(sen.scenario), sen.frozen, b->ctl.loadgen_threads, rtstats_pct(&sen.period, 99.0) / 1000.0);

    if (wave_cur) {
        uint32_t head = __atomic_load_n(&b->wave.head, __ATOMIC_ACQUIRE);
        if (head - *wave_cur > (uint32_t)(SYS_FS_HZ * HISTORY_S)) *wave_cur = head - SYS_FS_HZ * HISTORY_S;
        uint32_t n = head - *wave_cur;
        uint32_t i0 = n ? b->wave.s[*wave_cur % WAVE_CAP].idx : 0;
        jb(j, "\"i0\":%u,\"ecg\":[", i0);
        for (uint32_t k = 0; k < n; k++) jb(j, "%s%.3f", k ? "," : "", b->wave.s[(*wave_cur + k) % WAVE_CAP].ecg_mv);
        jb(j, "],\"pl\":[");
        for (uint32_t k = 0; k < n; k++) jb(j, "%s%.3f", k ? "," : "", b->wave.s[(*wave_cur + k) % WAVE_CAP].pleth);
        jb(j, "],");
        *wave_cur = head;
    }
    if (beat_cur) {
        uint32_t head = __atomic_load_n(&b->beats.head, __ATOMIC_ACQUIRE);
        if (head - *beat_cur > 64) *beat_cur = head - 64;
        jb(j, "\"beats\":[");
        for (uint32_t k = *beat_cur; k != head; k++) {
            const beat_rec_t *r = &b->beats.b[k % BEAT_CAP];
            jb(j, "%s[%u,%.0f,%.1f]", k == *beat_cur ? "" : ",", r->r_idx, r->width_ms, r->latency_ms);
        }
        jb(j, "],");
        *beat_cur = head;
    }

    loop_json(j, "v", &v, &b->proc[PROC_VITALSD], now);
    jb(j, ",");
    loop_json(j, "s", &s, &b->proc[PROC_SHADOWD], now);

    static const char *const cls[] = { "NSR", "AFib", "VT", "Brady", "Tachy", "Artifact" };
    jb(j, ",\"ai\":{\"p\":[");
    for (int k = 0; k < AI_CLASSES; k++) jb(j, "%s%.3f", k ? "," : "", ai.probs[k]);
    jb(j, "],\"top\":%d,\"cls\":\"%s\",\"conf\":%.3f,\"nb\":%u,\"inf\":%.3f,\"inf99\":%.3f,\"infmax\":%.3f,"
          "\"cpu\":%.0f,\"run\":%u,\"thr\":%u,\"bud\":%.1f,\"rep\":%.1f,\"evals\":%llu,\"trained\":%u,\"acc\":%.3f,\"model\":",
       ai.top_class, ai.top_class >= 0 && ai.top_class < AI_CLASSES ? cls[ai.top_class] : "-", ai.confidence, ai.n_beats,
       ai.infer.last_us / 1000.0, rtstats_pct(&ai.infer, 99.0) / 1000.0, ai.infer.max_us / 1000.0, ai.cpu_pct,
       ai.runaway, ai.runaway_threads, ai.budget_us / 1000.0, ai.repl_us / 1000.0, (unsigned long long)ai.evaluations,
       ai.trained, ai.model_acc);
    jb_str(j, ai.model);
    jb(j, "},\"procs\":[");
    for (int i = 0; i < PROC_COUNT; i++) {
        const proc_slot_t *p = &b->proc[i];
        uint64_t hb_ns = p->hb_ns;
        double hb = p->pid > 0 && hb_ns ? (now > hb_ns ? (double)(now - hb_ns) / 1e6 : 0.0) : -1.0;
        jb(j, "%s{\"n\":\"%s\",\"pid\":%d,\"st\":\"%s\",\"pr\":%u,\"rs\":%u,\"rus\":%.1f,\"det\":%.1f,\"hb\":%.0f,\"why\":",
           i ? "," : "", p->name, p->pid, proc_state_name(p->state), p->prio, p->restarts, p->restart_us / 1000.0,
           p->detect_us / 1000.0, hb);
        jb_str(j, p->reason);
        jb(j, "}");
    }
    jb(j, "]");
    if (ev_cur) {
        event_rec_t ev[24];
        int n = board_events_read(b, ev_cur, ev, 24);
        jb(j, ",\"ev\":[");
        for (int k = 0; k < n; k++) {
            jb(j, "%s{\"t\":%.3f,\"l\":%u,\"src\":", k ? "," : "", (double)(ev[k].t_ns - b->boot_ns) / 1e9, ev[k].level);
            jb_str(j, ev[k].src);
            jb(j, ",\"m\":");
            jb_str(j, ev[k].text);
            jb(j, "}");
        }
        jb(j, "]");
    }
    jb(j, "}");
}

/* ------------------------------------------------------------------ HTTP ----------------- */
static int send_all(int fd, const void *data, size_t n)
{
    const char *p = data;
    while (n) {
        ssize_t w = send(fd, p, n, MSG_NOSIGNAL);
        if (w <= 0) { if (w < 0 && errno == EINTR) continue; return -1; }
        p += w;
        n -= (size_t)w;
    }
    return 0;
}

static void respond(int fd, int code, const char *status, const char *type, const void *body, size_t len)
{
    char hdr[256];
    int n = snprintf(hdr, sizeof hdr,
                     "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nCache-Control: no-cache\r\n"
                     "Connection: close\r\nServer: systole-gatewayd/QNX\r\n\r\n", code, status, type, len);
    if (send_all(fd, hdr, (size_t)n) == 0 && len) send_all(fd, body, len);
}

static void stream_events(int fd)
{
    static const char hdr[] = "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nCache-Control: no-cache\r\n"
                              "Connection: keep-alive\r\nX-Accel-Buffering: no\r\n\r\nretry: 1000\n\n";
    if (send_all(fd, hdr, sizeof hdr - 1)) return;
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    char *buf = malloc(FRAME_CAP + 16);
    if (!buf) return;
    uint32_t wave = 0, beats = 0, ev = 0;
    uint32_t eh = __atomic_load_n(&g_board->events.head, __ATOMIC_ACQUIRE);
    ev = eh > 40 ? eh - 40 : 0;
    uint32_t bh = __atomic_load_n(&g_board->beats.head, __ATOMIC_ACQUIRE);
    beats = bh > 32 ? bh - 32 : 0;
    struct timespec next;
    clock_gettime(CLOCK_MONOTONIC, &next);
    for (;;) {
        jb_t j = { buf + 6, 0, FRAME_CAP - 8 };
        memcpy(buf, "data: ", 6);
        build_frame(&j, &wave, &beats, &ev);
        size_t len = 6 + j.len;
        buf[len++] = '\n';
        buf[len++] = '\n';
        if (send_all(fd, buf, len)) break;
        next.tv_nsec += 1000000000L / SYS_GATEWAY_FPS;
        if (next.tv_nsec >= 1000000000L) { next.tv_sec++; next.tv_nsec -= 1000000000L; }
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
    }
    free(buf);
}

static void handle_cmd(int fd, const char *body)
{
    char cmd[CTL_TEXT_MAX];
    sys_strlcpy(cmd, body, sizeof cmd);
    for (char *p = cmd; *p; p++) if (*p == '\r' || *p == '\n') *p = '\0';
    char reply[CTL_REPLY_MAX];
    int rc = ctl_send(cmd, reply, sizeof reply);
    log_info("dashboard command '%s' -> %d", cmd, rc);
    static __thread char out[CTL_REPLY_MAX + 128];
    jb_t j = { out, 0, sizeof out };
    jb(&j, "{\"ok\":%s,\"msg\":", rc == 0 ? "true" : "false");
    jb_str(&j, reply);
    jb(&j, "}");
    respond(fd, rc == 0 ? 200 : 400, rc == 0 ? "OK" : "Bad Request", "application/json", out, j.len);
}

static void *client(void *arg)
{
    int fd = (int)(intptr_t)arg;
    struct timeval tv = { 5, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    char req[4096];
    size_t got = 0;
    char *body = NULL;
    while (got < sizeof req - 1) {
        ssize_t r = recv(fd, req + got, sizeof req - 1 - got, 0);
        if (r <= 0) break;
        got += (size_t)r;
        req[got] = '\0';
        char *end = strstr(req, "\r\n\r\n");
        if (end) {
            body = end + 4;
            const char *cl = strstr(req, "Content-Length:");
            if (!cl) cl = strstr(req, "content-length:");
            size_t want = cl ? (size_t)atoi(cl + 15) : 0;
            if ((size_t)(req + got - body) >= want) break;
        }
    }
    req[got] = '\0';

    char method[8] = "", path[128] = "";
    sscanf(req, "%7s %127s", method, path);
    char *q = strchr(path, '?');
    if (q) *q = '\0';

    if (!strcmp(method, "GET") && !strcmp(path, "/events")) {
        stream_events(fd);
    } else if (!strcmp(method, "GET") && !strcmp(path, "/api/status")) {
        char *buf = malloc(FRAME_CAP);
        if (buf) {
            jb_t j = { buf, 0, FRAME_CAP };
            uint32_t ev = 0;
            uint32_t eh = __atomic_load_n(&g_board->events.head, __ATOMIC_ACQUIRE);
            ev = eh > 20 ? eh - 20 : 0;
            build_frame(&j, NULL, NULL, &ev);
            respond(fd, 200, "OK", "application/json", buf, j.len);
            free(buf);
        }
    } else if (!strcmp(method, "POST") && !strcmp(path, "/api/cmd")) {
        handle_cmd(fd, body ? body : "");
    } else if (!strcmp(method, "GET")) {
        const char *want = !strcmp(path, "/") ? "/index.html" : path;
        const web_asset_t *a = NULL;
        for (size_t i = 0; i < WEB_ASSET_COUNT; i++)
            if (!strcmp(want, g_web_assets[i].path)) a = &g_web_assets[i];
        if (a) respond(fd, 200, "OK", a->mime, a->data, a->len);
        else respond(fd, 404, "Not Found", "text/plain", "not found\n", 10);
    } else {
        respond(fd, 405, "Method Not Allowed", "text/plain", "method not allowed\n", 19);
    }
    close(fd);
    __atomic_sub_fetch(&g_clients, 1, __ATOMIC_ACQ_REL);
    return NULL;
}

static void *heartbeat(void *arg)
{
    for (;;) {
        board_heartbeat(g_board, PROC_GATEWAYD);
        usleep(200000);
    }
    return NULL;
}

int main(int argc, char **argv)
{
    int verbose = argc > 1 && !strcmp(argv[1], "-v");
    int port = PORT;
    for (int i = 1; i + 1 < argc; i++) if (!strcmp(argv[i], "-p")) port = atoi(argv[i + 1]);
    log_init("gatewayd", verbose);
    signal(SIGPIPE, SIG_IGN);
    g_board = board_open(5000);
    if (!g_board) { log_err("shared board not found (is supervisord running?)"); return 1; }
    rt_set_rr(PRIO_GATEWAY);

    int ls = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)port);
    sa.sin_addr.s_addr = htonl(INADDR_ANY);
    if (ls == -1 || bind(ls, (struct sockaddr *)&sa, sizeof sa) == -1 || listen(ls, 16) == -1) {
        log_err("cannot listen on port %d: %s", port, strerror(errno));
        return 1;
    }
    pthread_t hb;
    pthread_create(&hb, NULL, heartbeat, NULL);
    board_event(g_board, 0, "gatewayd", "dashboard on http://%s:%d (RR %d, %d fps)", g_board->node, port,
                PRIO_GATEWAY, SYS_GATEWAY_FPS);
    log_info("listening on :%d", port);

    for (;;) {
        int fd = accept(ls, NULL, NULL);
        if (fd == -1) continue;
        if (__atomic_load_n(&g_clients, __ATOMIC_ACQUIRE) >= MAX_CLIENTS) {
            respond(fd, 503, "Busy", "text/plain", "busy\n", 5);
            close(fd);
            continue;
        }
        __atomic_add_fetch(&g_clients, 1, __ATOMIC_ACQ_REL);
        pthread_attr_t a;
        pthread_attr_init(&a);
        pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
        pthread_attr_setstacksize(&a, 256 * 1024);
        pthread_t t;
        if (pthread_create(&t, &a, client, (void *)(intptr_t)fd) != 0) {
            close(fd);
            __atomic_sub_fetch(&g_clients, 1, __ATOMIC_ACQ_REL);
        }
        pthread_attr_destroy(&a);
    }
}
