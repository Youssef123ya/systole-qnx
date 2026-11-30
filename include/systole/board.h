/*
 * Systole - board.h: the shared-memory "status board" (POSIX shm, /systole_board).
 *
 * supervisord creates it; every component maps it. Each section has exactly one writer and is
 * published with a seqlock, so readers (the web gateway, systole-top, a starved shadowd) never
 * block a writer. Hot data paths use QNX message passing instead (/dev/ecg0 reads); the board is
 * for state that many readers need to see at once.
 */
#ifndef SYSTOLE_BOARD_H
#define SYSTOLE_BOARD_H

#include "systole/alarms.h"
#include "systole/common.h"
#include "systole/ecgmodel.h"
#include "systole/rtstats.h"

#define BOARD_SHM_NAME "/systole_board"
#define BOARD_MAGIC    0x53595354u      /* "SYST" */
#define BOARD_VERSION  1u

#define WAVE_CAP   (SYS_FS_HZ * 32)     /* 32 s of samples                          */
#define BEAT_CAP   256
#define EVENT_CAP  128
#define EVENT_TEXT 112
#define AI_CLASSES 6

typedef enum {
    PROC_ECGSIMD = 0, PROC_VITALSD, PROC_SHADOWD, PROC_AICLASSD, PROC_GATEWAYD, PROC_LOADGEN, PROC_COUNT
} proc_id_t;

typedef enum { PS_STOPPED = 0, PS_STARTING, PS_RUNNING, PS_FROZEN, PS_RESTARTING, PS_FAILED } proc_state_t;

typedef struct {
    char              name[16];
    volatile int32_t  pid;
    volatile uint8_t  state;          /* proc_state_t                                  */
    uint8_t           prio;           /* nominal priority                              */
    uint8_t           critical;       /* restarted automatically                       */
    uint8_t           rsv;
    uint32_t          watchdog_ms;    /* 0 = no heartbeat watchdog                      */
    volatile uint32_t restarts;
    volatile uint64_t heartbeat;      /* bumped by the component every loop            */
    volatile uint64_t hb_ns;          /* sys_now_ns() of the last heartbeat            */
    uint64_t          started_ns;
    uint64_t          exit_ns;        /* when supervisord saw it die                   */
    int32_t           exit_status;
    uint32_t          restart_us;     /* last death -> first heartbeat of replacement  */
    uint32_t          detect_us;      /* last freeze -> watchdog detection             */
    char              reason[40];     /* why it last died                              */
} proc_slot_t;

typedef struct {                       /* written only by ecgsimd */
    volatile uint32_t head;            /* total samples written; slot = head % WAVE_CAP */
    uint32_t          cap;
    ecg_sample_t      s[WAVE_CAP];
} wave_ring_t;

typedef struct {
    uint32_t r_idx;
    float    width_ms;
    float    rr_ms;
    float    latency_ms;               /* R wave -> confirmed by the safety loop */
} beat_rec_t;

typedef struct {                       /* written only by vitalsd */
    volatile uint32_t head;
    beat_rec_t        b[BEAT_CAP];
} beat_ring_t;

typedef struct {                       /* one per safety loop: vitalsd and shadowd */
    volatile uint32_t seq;
    int32_t  pid;
    uint64_t loops;
    float    hr_bpm, qrs_width_ms, rr_cv, vf_score, secs_since_beat;
    uint8_t  spo2, lead_off, sensor_fail, top_priority;
    int8_t   top_alarm;
    uint8_t  active[ALM_COUNT];
    uint32_t beats_total;
    uint32_t last_idx;                 /* newest sample processed                    */
    uint32_t dropped;                  /* samples lost because the loop fell behind  */
    uint32_t lag_now_us;               /* age of the newest sample when processed    */
    rtstats_t period;                  /* loop period, deadline 15 ms                */
    rtstats_t exec;                    /* loop execution time                        */
    rtstats_t lag;                     /* sample age when processed                  */
    uint32_t alarm_latency_ms[ALM_COUNT];   /* scenario change -> alarm raised (wall clock) */
} vitals_out_t;

typedef struct {                       /* written only by aiclassd */
    volatile uint32_t seq;
    int32_t  pid;
    uint64_t evaluations;
    float    probs[AI_CLASSES];
    int8_t   top_class;                /* -1 = abstain                               */
    uint8_t  runaway;
    uint8_t  trained;
    uint8_t  rsv;
    float    confidence;
    uint32_t n_beats;
    uint32_t runaway_threads;
    float    cpu_pct;                  /* CPU used by aiclassd over the last second  */
    rtstats_t infer;                   /* feature extraction + MLP, microseconds     */
    uint32_t budget_us, repl_us;       /* SCHED_SPORADIC parameters                  */
    char     model[32];
    float    model_acc;
} ai_out_t;

typedef struct {
    volatile uint32_t seq;             /* = 2 * index + 2 once valid */
    uint8_t  level;                    /* 0 info, 1 warn, 2 alarm, 3 fault */
    uint8_t  rsv[3];
    uint64_t wall_ms;
    uint64_t t_ns;
    char     src[12];
    char     text[EVENT_TEXT];
} event_rec_t;

typedef struct {                       /* multi-writer, lock-free */
    volatile uint32_t head;
    event_rec_t       e[EVENT_CAP];
} event_ring_t;

typedef struct {                       /* written by ecgsimd */
    volatile uint32_t seq;
    int32_t  pid;
    uint64_t ticks;
    uint8_t  scenario;
    uint8_t  frozen;
    uint16_t rsv;
    float    hr_override;
    uint32_t change_idx;               /* sample index of the last scenario change   */
    uint64_t change_ns;                /* sys_now_ns() of the last scenario change   */
    rtstats_t period;                  /* sample-clock period, microseconds          */
} sensor_out_t;

typedef struct {                       /* flags set by supervisord */
    volatile uint32_t ai_runaway;      /* aiclassd burns every core while set           */
    volatile uint32_t loadgen_threads; /* CPU storm threads currently running           */
    volatile uint32_t stats_epoch;     /* bumped by "reset": components clear statistics */
} control_t;

typedef struct {
    uint32_t     magic, version;
    uint64_t     boot_ns, boot_wall_ms;
    uint32_t     ncpu;
    char         node[32];
    control_t    ctl;
    proc_slot_t  proc[PROC_COUNT];
    sensor_out_t sensor;
    vitals_out_t vitals;               /* vitalsd: FIFO 60                            */
    vitals_out_t shadow;               /* shadowd: same code, no real-time priority   */
    ai_out_t     ai;
    beat_ring_t  beats;
    event_ring_t events;
    wave_ring_t  wave;
} board_t;

extern const char *const g_proc_names[PROC_COUNT];

board_t    *board_create(void);                    /* supervisord                      */
board_t    *board_open(int wait_ms);               /* components; NULL on timeout      */
void        board_heartbeat(board_t *b, proc_id_t id);
void        board_event(board_t *b, int level, const char *src, const char *fmt, ...)
                __attribute__((format(printf, 4, 5)));
/* copy events [*cursor, head) into out (max n); returns count and advances *cursor */
int         board_events_read(board_t *b, uint32_t *cursor, event_rec_t *out, int n);
const char *proc_state_name(int s);

#endif
