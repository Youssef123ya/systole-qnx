/*
 * Systole - qrs.c: streaming Pan-Tompkins QRS detector (see qrs.h).
 *
 * Peaks of the integrated signal are confirmed once they are the maximum within +-100 ms, which
 * keeps the detector stable on continuous oscillations (ventricular tachycardia) where the
 * integrated signal never returns to baseline between beats.
 */
#include "systole/qrs.h"

#include <math.h>
#include <stdlib.h>

#define PI 3.141592653589793

static void biquad_lowpass(double fc, double fs, double b[3], double a[3])
{
    double k = tan(PI * fc / fs);
    double norm = 1.0 / (1.0 + sqrt(2.0) * k + k * k);
    b[0] = k * k * norm;
    b[1] = 2.0 * b[0];
    b[2] = b[0];
    a[0] = 1.0;
    a[1] = 2.0 * (k * k - 1.0) * norm;
    a[2] = (1.0 - sqrt(2.0) * k + k * k) * norm;
}

static void biquad_highpass(double fc, double fs, double b[3], double a[3])
{
    double k = tan(PI * fc / fs);
    double norm = 1.0 / (1.0 + sqrt(2.0) * k + k * k);
    b[0] = norm;
    b[1] = -2.0 * norm;
    b[2] = norm;
    a[0] = 1.0;
    a[1] = 2.0 * (k * k - 1.0) * norm;
    a[2] = (1.0 - sqrt(2.0) * k + k * k) * norm;
}

static inline double biquad_run(double x, const double b[3], const double a[3], double xs[2], double ys[2])
{
    double y = b[0] * x + b[1] * xs[0] + b[2] * xs[1] - a[1] * ys[0] - a[2] * ys[1];
    xs[1] = xs[0]; xs[0] = x;
    ys[1] = ys[0]; ys[0] = y;
    return y;
}

void qrs_init(qrs_t *q, int fs)
{
    memset(q, 0, sizeof *q);
    q->fs = fs;
    biquad_highpass(5.0, fs, q->hp_b, q->hp_a);
    biquad_lowpass(15.0, fs, q->lp_b, q->lp_a);
    q->mwi_len = (int)(0.150 * fs + 0.5);
    if (q->mwi_len > QRS_MWI_MAX) q->mwi_len = QRS_MWI_MAX;
    q->learning = true;
    /* Absolute floor for the detection threshold (MWI units, ~0.09 mV QRS). Asystole noise in
     * the patient model peaks around 1.3, a normal 1.2 mV QRS around 600. Below the floor we
     * report no beat and let the asystole alarm decide. */
    q->floor_mwi = 3.0;
}

static inline uint32_t hpos(uint32_t n) { return n % QRS_HIST; }
static inline uint32_t oldest(const qrs_t *q) { return q->n > QRS_HIST ? q->n - QRS_HIST : 0; }

static int cmp_float(const void *a, const void *b)
{
    float x = *(const float *)a, y = *(const float *)b;
    return (x > y) - (x < y);
}

/* Locate the R peak and measure the QRS around an integrated-signal peak at sample n_peak. */
static void measure_beat(qrs_t *q, uint32_t n_peak, qrs_beat_t *beat, uint32_t *r_n_out)
{
    const int fs = q->fs;
    const uint32_t first = oldest(q), last = q->n - 1;

    /* 1) strongest band-passed deflection in the 240 ms before the integrated peak */
    uint32_t lo = n_peak > (uint32_t)(0.24 * fs) ? n_peak - (uint32_t)(0.24 * fs) : 0;
    if (lo < first) lo = first;
    uint32_t best = n_peak;
    double best_v = -1.0;
    for (uint32_t k = lo; k <= n_peak && k <= last; k++) {
        double v = fabs(q->bp[hpos(k)]);
        if (v > best_v) { best_v = v; best = k; }
    }

    /* 2) local baseline = median of the raw signal over [-300 ms, +150 ms] */
    uint32_t b0 = best > (uint32_t)(0.30 * fs) ? best - (uint32_t)(0.30 * fs) : 0;
    if (b0 < first) b0 = first;
    uint32_t b1 = MIN(best + (uint32_t)(0.15 * fs), last);
    float tmp[QRS_HIST];
    int nb = 0;
    for (uint32_t k = b0; k <= b1; k++) tmp[nb++] = q->raw[hpos(k)];
    qsort(tmp, (size_t)nb, sizeof(float), cmp_float);
    double base = nb ? tmp[nb / 2] : 0.0;

    /* 3) refine R on the raw signal (the band-pass lags it by a few samples) */
    uint32_t r0 = best > (uint32_t)(0.05 * fs) ? best - (uint32_t)(0.05 * fs) : 0;
    if (r0 < lo) r0 = lo;
    uint32_t r1 = MIN(best + (uint32_t)(0.012 * fs), last);
    uint32_t r_n = best;
    double r_v = -1.0;
    for (uint32_t k = r0; k <= r1; k++) {
        double v = fabs(q->raw[hpos(k)] - base);
        if (v > r_v) { r_v = v; r_n = k; }
    }

    /* 4) amplitude (peak-to-peak within +-60 ms) and steepest slope */
    uint32_t a0 = r_n > (uint32_t)(0.06 * fs) ? r_n - (uint32_t)(0.06 * fs) : 0;
    if (a0 < first) a0 = first;
    uint32_t a1 = MIN(r_n + (uint32_t)(0.06 * fs), last);
    double mx = -1e9, mn = 1e9, smax = 0.0;
    for (uint32_t k = a0; k <= a1; k++) {
        double v = q->raw[hpos(k)];
        if (v > mx) mx = v;
        if (v < mn) mn = v;
        if (k > a0) {
            double s = fabs(v - q->raw[hpos(k - 1)]) * fs;
            if (s > smax) smax = s;
        }
    }

    /* 5) width: contiguous region around R where |raw - baseline| > 30 % of the R deflection,
     *    bridging sign changes of up to 20 ms (R to S transition of wide complexes) */
    double thr = 0.30 * r_v;
    int span = (int)(0.16 * fs), max_gap = (int)(0.02 * fs);
    uint32_t on = r_n, off = r_n;
    int gap = 0;
    for (int i = 1; i <= span; i++) {
        if (r_n < first + (uint32_t)i) break;
        uint32_t k = r_n - (uint32_t)i;
        if (fabs(q->raw[hpos(k)] - base) > thr) { on = k; gap = 0; }
        else if (++gap > max_gap) break;
    }
    gap = 0;
    for (int i = 1; i <= span && r_n + (uint32_t)i <= last; i++) {
        uint32_t k = r_n + (uint32_t)i;
        if (fabs(q->raw[hpos(k)] - base) > thr) { off = k; gap = 0; }
        else if (++gap > max_gap) break;
    }

    beat->r_idx = q->idx[hpos(r_n)];
    beat->amp_mv = (float)(mx - mn);
    beat->width_ms = (float)((double)(off - on + 1) * 1000.0 / fs);
    beat->slope = (float)smax;
    *r_n_out = r_n;
}

/* Try to accept a beat for an integrated-signal peak at n_peak. Returns 1 if accepted. */
static int accept_beat(qrs_t *q, uint32_t n_peak, double peak, bool searchback, qrs_beat_t *beat)
{
    qrs_beat_t b;
    uint32_t r_n;
    memset(&b, 0, sizeof b);
    measure_beat(q, n_peak, &b, &r_n);

    if (q->have_last) {
        if (r_n <= q->last_r_n) return 0;
        double rr_n = (double)r_n - (double)q->last_r_n;
        if (rr_n < 0.20 * q->fs) return 0;                              /* refractory period */
        /* T waves can sit up to ~0.45 s after the R wave when the heart is slow */
        double t_win = CLAMP(0.5 * q->rr_avg_n, 0.36 * q->fs, 0.45 * q->fs);
        if (!searchback && rr_n < t_win && b.slope < 0.5 * q->last_slope) {
            q->npki = 0.125 * peak + 0.875 * q->npki;                   /* it was a T wave   */
            return 0;
        }
        b.rr_ms = (float)(rr_n * 1000.0 / q->fs);
        q->rr_avg_n = q->rr_avg_n > 0 ? 0.875 * q->rr_avg_n + 0.125 * rr_n : rr_n;
    }

    double capped = MIN(peak, 3.0 * MAX(q->spki, q->floor_mwi));       /* artifacts must not inflate SPKI */
    q->spki = searchback ? 0.25 * capped + 0.75 * q->spki : 0.125 * capped + 0.875 * q->spki;
    q->have_last = true;
    q->last_r_n = r_n;
    q->last_r_idx = b.r_idx;
    q->last_slope = b.slope;
    q->nbeats++;
    q->sb_peak = 0.0;
    b.detect_idx = q->idx[hpos(q->n - 1)];
    *beat = b;
    return 1;
}

int qrs_push(qrs_t *q, float ecg_mv, uint32_t idx, qrs_beat_t *beat)
{
    const int fs = q->fs;
    const uint32_t n = q->n;

    /* band-pass, derivative, squaring, moving-window integration */
    double hp = biquad_run((double)ecg_mv, q->hp_b, q->hp_a, q->hp_x, q->hp_y);
    double bp = biquad_run(hp, q->lp_b, q->lp_a, q->lp_x, q->lp_y);
    double d = (2.0 * bp + q->bp_hist[0] - q->bp_hist[2] - 2.0 * q->bp_hist[3]) * fs / 8.0;
    q->bp_hist[3] = q->bp_hist[2];
    q->bp_hist[2] = q->bp_hist[1];
    q->bp_hist[1] = q->bp_hist[0];
    q->bp_hist[0] = bp;
    double sq = d * d;
    q->mwi_sum += sq - q->mwi_buf[q->mwi_pos];
    q->mwi_buf[q->mwi_pos] = sq;
    q->mwi_pos = (q->mwi_pos + 1) % q->mwi_len;
    double x = q->mwi_sum / q->mwi_len;
    if (x < 0) x = 0;                                  /* floating-point drift guard */

    q->raw[hpos(n)] = ecg_mv;
    q->bp[hpos(n)] = (float)bp;
    q->mwi[hpos(n)] = (float)x;
    q->idx[hpos(n)] = idx;
    q->n = n + 1;

    if (q->learning) {                                  /* first 2 s: learn signal/noise levels */
        if (n > (uint32_t)(0.3 * fs)) {
            if (x > q->learn_max) q->learn_max = x;
            q->learn_sum += x;
            q->learn_cnt++;
        }
        if (n >= (uint32_t)(2 * fs)) {
            q->learning = false;
            q->spki = MAX(q->learn_max / 3.0, q->floor_mwi);
            q->npki = q->learn_cnt ? 0.5 * q->learn_sum / q->learn_cnt : 0.0;
            if (q->npki > 0.5 * q->spki) q->npki = 0.5 * q->spki;
            q->thr1 = MAX(q->npki + 0.25 * (q->spki - q->npki), q->floor_mwi);
            q->thr2 = 0.5 * q->thr1;
        }
        return 0;
    }

    /* let the signal threshold decay when beats stop (asystole ends, electrode reattached) */
    uint32_t since = q->have_last ? n - q->last_r_n : n;
    if (since > (uint32_t)(1.5 * fs)) {
        q->spki *= exp(-1.0 / fs);
        if (q->spki < q->floor_mwi) q->spki = q->floor_mwi;
    }

    int found = 0;
    const uint32_t w = (uint32_t)(0.10 * fs);           /* peak must dominate +-100 ms */
    if (n >= 2 * w + 2 * (uint32_t)fs) {
        uint32_t c = n - w;
        float xc = q->mwi[hpos(c)];
        bool is_peak = xc > 0.0f;
        for (uint32_t k = c - w; is_peak && k < c; k++) if (q->mwi[hpos(k)] >= xc) is_peak = false;
        for (uint32_t k = c + 1; is_peak && k <= n; k++) if (q->mwi[hpos(k)] > xc) is_peak = false;
        if (is_peak) {
            if (xc > q->thr1) {
                found = accept_beat(q, c, xc, false, beat);
            } else {
                q->npki = 0.125 * xc + 0.875 * q->npki;
                bool after_refr = !q->have_last || c > q->last_r_n + (uint32_t)(0.36 * fs);
                if (xc > q->thr2 && xc > q->sb_peak && after_refr) {
                    q->sb_peak = xc;
                    q->sb_n = c;
                }
            }
        }
    }

    /* search-back: no beat for 1.66 x the average RR -> take the best sub-threshold peak */
    if (!found && q->have_last && q->rr_avg_n > 0 && q->sb_peak > 0.0 &&
        (double)(n - q->last_r_n) > 1.66 * q->rr_avg_n) {
        found = accept_beat(q, q->sb_n, q->sb_peak, true, beat);
        q->sb_peak = 0.0;
    }

    q->thr1 = MAX(q->npki + 0.25 * (q->spki - q->npki), q->floor_mwi);
    q->thr2 = 0.5 * q->thr1;
    return found;
}
