/*
 * Systole - alarms.h: deterministic, rule-based alarm engine.
 *
 * Priorities and onset delays follow the spirit of IEC 60601-1-8 / 60601-2-27: high-priority
 * alarms for life-threatening rhythms, medium for out-of-range vitals, low for advisories and
 * technical alarms when the inputs themselves cannot be trusted. The AI classifier can only feed
 * the low-priority advisory; it can never raise, delay or silence a safety alarm.
 */
#ifndef SYSTOLE_ALARMS_H
#define SYSTOLE_ALARMS_H

#include "systole/common.h"

typedef enum {
    ALM_ASYSTOLE = 0,     /* high   */
    ALM_VFIB,             /* high   */
    ALM_VTACH,            /* high   */
    ALM_SPO2_CRIT,        /* high   */
    ALM_BRADY_EXTREME,    /* high   */
    ALM_SENSOR_FAIL,      /* high, technical: no data from /dev/ecg0 */
    ALM_TACHY,            /* medium */
    ALM_BRADY,            /* medium */
    ALM_SPO2_LOW,         /* medium */
    ALM_LEADOFF,          /* medium, technical */
    ALM_AI_ADVISORY,      /* low    */
    ALM_COUNT
} alarm_id_t;

typedef enum { APRI_NONE = 0, APRI_LOW = 1, APRI_MEDIUM = 2, APRI_HIGH = 3 } alarm_pri_t;

typedef struct {
    float   hr_bpm;            /* 0 = no beats              */
    float   secs_since_beat;
    float   qrs_width_ms;
    float   rr_cv;             /* RR irregularity           */
    float   vf_score;          /* 0..1                      */
    uint8_t spo2;              /* 0 = invalid               */
    bool    lead_off;
    bool    sensor_fail;       /* samples stopped arriving  */
    int     ai_class;          /* -1 = no opinion           */
    float   ai_conf;
} alarm_inputs_t;

typedef struct {
    bool     active[ALM_COUNT];
    uint64_t cond_since_ms[ALM_COUNT];
    uint64_t clear_since_ms[ALM_COUNT];
    uint64_t raised_ms[ALM_COUNT];
    uint32_t raise_count[ALM_COUNT];
} alarms_t;

typedef struct {
    alarm_id_t id;
    bool       raised;         /* true = raised, false = cleared */
} alarm_event_t;

void        alarms_init(alarms_t *a);
int         alarms_eval(alarms_t *a, const alarm_inputs_t *in, uint64_t t_ms, alarm_event_t *ev, int max_ev);
alarm_pri_t alarm_priority(int id);
const char *alarm_code(int id);       /* short code, e.g. "ASYSTOLE"        */
const char *alarm_text(int id);       /* display text, e.g. "Asystole"      */
alarm_pri_t alarms_top(const alarms_t *a, int *top_id);

/* AI class used by the advisory rule (must match the model's class order) */
#define AI_CLASS_AFIB 1

#endif
