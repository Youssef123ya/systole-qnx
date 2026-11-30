/*
 * Systole - qrs.h: streaming QRS (heartbeat) detector.
 *
 * Pan-Tompkins pipeline adapted to 250 Hz: 5-15 Hz Butterworth band-pass, 5-point derivative,
 * squaring, 150 ms moving-window integration, adaptive signal/noise thresholds, a 200 ms
 * refractory period, T-wave rejection by slope and search-back for missed beats. It runs one
 * sample at a time with no allocation, so it can sit inside a hard real-time loop.
 */
#ifndef SYSTOLE_QRS_H
#define SYSTOLE_QRS_H

#include "systole/common.h"

typedef struct {
    uint32_t r_idx;       /* sample index of the R peak                          */
    uint32_t detect_idx;  /* sample index at which the detector confirmed it     */
    float    amp_mv;      /* QRS peak-to-peak amplitude                          */
    float    width_ms;    /* QRS duration estimate                               */
    float    rr_ms;       /* interval to the previous beat, 0 for the first one  */
    float    slope;       /* steepest slope in the QRS, mV/s                     */
} qrs_beat_t;

#define QRS_HIST   1024   /* ~4 s of history at 250 Hz (search-back reaches 1.66 x RR) */
#define QRS_MWI_MAX 64

typedef struct {
    int      fs;
    double   hp_b[3], hp_a[3], hp_x[2], hp_y[2];
    double   lp_b[3], lp_a[3], lp_x[2], lp_y[2];
    double   bp_hist[4];
    double   mwi_buf[QRS_MWI_MAX];
    int      mwi_len, mwi_pos;
    double   mwi_sum;
    float    raw[QRS_HIST], bp[QRS_HIST], mwi[QRS_HIST];
    uint32_t idx[QRS_HIST];
    uint32_t n;                         /* samples processed                         */

    double   spki, npki, thr1, thr2, floor_mwi;
    bool     learning;
    double   learn_max, learn_sum;
    uint32_t learn_cnt;

    double   sb_peak;                   /* best sub-threshold peak since the last beat */
    uint32_t sb_n;

    bool     have_last;
    uint32_t last_r_n, last_r_idx;
    double   last_slope, rr_avg_n;
    uint32_t nbeats;
} qrs_t;

void qrs_init(qrs_t *q, int fs);
/* Feed one sample (absolute sample index idx). Returns 1 and fills *beat when a beat is confirmed. */
int  qrs_push(qrs_t *q, float ecg_mv, uint32_t idx, qrs_beat_t *beat);

#endif
