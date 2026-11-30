/*
 * Systole - vitals.h: heart rate, QRS width, SpO2, lead-off and ventricular-fibrillation tracking.
 */
#ifndef SYSTOLE_VITALS_H
#define SYSTOLE_VITALS_H

#include "systole/common.h"
#include "systole/ecgmodel.h"
#include "systole/qrs.h"

#define VIT_RR_N   8
#define VIT_VF_WIN (3 * SYS_FS_HZ)       /* 3 s window for the VF detector */

typedef struct {
    int      fs;
    float    rr_ms[VIT_RR_N];
    float    width_ms[VIT_RR_N];
    int      rr_count, rr_head, w_count;
    bool     have_beat, have_sample;
    uint32_t first_idx;                  /* first sample seen (a restarted loop starts mid-stream) */
    uint32_t last_beat_idx, now_idx;
    uint32_t beats_total;
    uint8_t  spo2;                       /* latest oximeter value, 0 = invalid */
    bool     lead_off;
    uint32_t lead_off_since;

    /* VF detector: 2-10 Hz band, occupancy + zero crossings over a 3 s window */
    double   vb_b[3], va[3], vxs[2], vys[2];
    double   lb_b[3], la[3], lxs[2], lys[2];
    float    band[VIT_VF_WIN];
    int      band_pos, band_fill;
    uint32_t next_vf_eval;
    float    vf_occupancy, vf_zc_hz, vf_score;
} vitals_t;

void  vitals_init(vitals_t *v, int fs);
void  vitals_on_sample(vitals_t *v, const ecg_sample_t *s);
void  vitals_on_beat(vitals_t *v, const qrs_beat_t *b);

float vitals_hr(const vitals_t *v);               /* bpm, falls towards 0 when beats stop */
float vitals_secs_since_beat(const vitals_t *v);
float vitals_qrs_width(const vitals_t *v);        /* median of recent beats, ms           */
float vitals_rr_cv(const vitals_t *v);            /* RR coefficient of variation          */

#endif
