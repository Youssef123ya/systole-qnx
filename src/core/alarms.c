/*
 * Systole - alarms.c
 */
#include "systole/alarms.h"

typedef struct {
    const char *code;
    const char *text;
    alarm_pri_t pri;
    uint32_t    onset_ms;    /* condition must hold this long before the alarm is raised */
    uint32_t    clear_ms;    /* condition must be false this long before it clears        */
} alarm_def_t;

static const alarm_def_t k_defs[ALM_COUNT] = {
    [ALM_ASYSTOLE]      = { "ASYSTOLE",    "Asystole",                         APRI_HIGH,     0, 2000 },
    [ALM_VFIB]          = { "VFIB",        "Ventricular fibrillation",         APRI_HIGH,  2000, 2000 },
    [ALM_VTACH]         = { "VTACH",       "Ventricular tachycardia",          APRI_HIGH,  2000, 2000 },
    [ALM_SPO2_CRIT]     = { "SPO2_CRIT",   "SpO2 critically low",              APRI_HIGH,  5000, 2000 },
    [ALM_BRADY_EXTREME] = { "BRADY_XTRM",  "Extreme bradycardia",              APRI_HIGH,  5000, 2000 },
    [ALM_SENSOR_FAIL]   = { "SENSOR_FAIL", "ECG sensor not responding",        APRI_HIGH,     0,  500 },
    [ALM_TACHY]         = { "TACHY",       "Tachycardia",                      APRI_MEDIUM, 5000, 2000 },
    [ALM_BRADY]         = { "BRADY",       "Bradycardia",                      APRI_MEDIUM, 5000, 2000 },
    [ALM_SPO2_LOW]      = { "SPO2_LOW",    "SpO2 low",                         APRI_MEDIUM, 5000, 2000 },
    [ALM_LEADOFF]       = { "LEADOFF",     "ECG lead off",                     APRI_MEDIUM, 1000, 1000 },
    [ALM_AI_ADVISORY]   = { "AI_AFIB",     "Possible atrial fibrillation (AI advisory)", APRI_LOW, 5000, 5000 },
};

#define VT_HR_MIN      150.0f
#define VT_WIDTH_MIN    70.0f   /* the detector measures 35-46 ms narrow vs 88-100 ms ventricular */

void alarms_init(alarms_t *a)
{
    memset(a, 0, sizeof *a);
}

alarm_pri_t alarm_priority(int id)
{
    return (id >= 0 && id < ALM_COUNT) ? k_defs[id].pri : APRI_NONE;
}

const char *alarm_code(int id)
{
    return (id >= 0 && id < ALM_COUNT) ? k_defs[id].code : "?";
}

const char *alarm_text(int id)
{
    return (id >= 0 && id < ALM_COUNT) ? k_defs[id].text : "?";
}

int alarms_eval(alarms_t *a, const alarm_inputs_t *in, uint64_t t_ms, alarm_event_t *ev, int max_ev)
{
    bool cond[ALM_COUNT];
    memset(cond, 0, sizeof cond);

    bool ecg_ok = !in->lead_off && !in->sensor_fail;
    bool vf = in->vf_score >= 0.7f;
    bool beating = in->hr_bpm > 0.0f && in->secs_since_beat < 4.0f;

    cond[ALM_SENSOR_FAIL] = in->sensor_fail;
    cond[ALM_LEADOFF]     = in->lead_off && !in->sensor_fail;
    if (ecg_ok) {
        cond[ALM_VFIB]          = vf;
        cond[ALM_ASYSTOLE]      = !vf && in->secs_since_beat >= 4.0f;
        cond[ALM_VTACH]         = !vf && beating && in->hr_bpm >= VT_HR_MIN && in->qrs_width_ms >= VT_WIDTH_MIN
                                  && in->rr_cv < 0.15f;                      /* VT is regular */
        cond[ALM_TACHY]         = !vf && beating && in->hr_bpm > 120.0f && !cond[ALM_VTACH];
        cond[ALM_BRADY_EXTREME] = !vf && beating && in->hr_bpm < 30.0f;
        cond[ALM_BRADY]         = !vf && beating && in->hr_bpm < 45.0f && !cond[ALM_BRADY_EXTREME];
        cond[ALM_AI_ADVISORY]   = beating && in->ai_class == AI_CLASS_AFIB && in->ai_conf >= 0.75f;
    }
    if (!in->sensor_fail && in->spo2 > 0) {
        cond[ALM_SPO2_CRIT] = in->spo2 < 85;
        cond[ALM_SPO2_LOW]  = in->spo2 < 90 && !cond[ALM_SPO2_CRIT];
    }

    int nev = 0;
    for (int i = 0; i < ALM_COUNT; i++) {
        const alarm_def_t *d = &k_defs[i];
        if (cond[i]) {
            a->clear_since_ms[i] = 0;
            if (!a->cond_since_ms[i]) a->cond_since_ms[i] = t_ms ? t_ms : 1;
            if (!a->active[i] && t_ms - a->cond_since_ms[i] >= d->onset_ms) {
                a->active[i] = true;
                a->raised_ms[i] = t_ms;
                a->raise_count[i]++;
                if (ev && nev < max_ev) { ev[nev].id = (alarm_id_t)i; ev[nev].raised = true; nev++; }
            }
        } else {
            a->cond_since_ms[i] = 0;
            if (a->active[i]) {
                if (!a->clear_since_ms[i]) a->clear_since_ms[i] = t_ms ? t_ms : 1;
                if (t_ms - a->clear_since_ms[i] >= d->clear_ms) {
                    a->active[i] = false;
                    a->clear_since_ms[i] = 0;
                    if (ev && nev < max_ev) { ev[nev].id = (alarm_id_t)i; ev[nev].raised = false; nev++; }
                }
            }
        }
    }
    return nev;
}

alarm_pri_t alarms_top(const alarms_t *a, int *top_id)
{
    alarm_pri_t best = APRI_NONE;
    int id = -1;
    for (int i = 0; i < ALM_COUNT; i++) {
        if (a->active[i] && k_defs[i].pri > best) {
            best = k_defs[i].pri;
            id = i;
        }
    }
    if (top_id) *top_id = id;
    return best;
}
