/*
 * Systole - vitals.c
 */
#include "systole/vitals.h"

#include <math.h>

#define PI 3.141592653589793

static void bq_lp(double fc, double fs, double b[3], double a[3])
{
    double k = tan(PI * fc / fs), n = 1.0 / (1.0 + sqrt(2.0) * k + k * k);
    b[0] = k * k * n; b[1] = 2.0 * b[0]; b[2] = b[0];
    a[0] = 1.0; a[1] = 2.0 * (k * k - 1.0) * n; a[2] = (1.0 - sqrt(2.0) * k + k * k) * n;
}

static void bq_hp(double fc, double fs, double b[3], double a[3])
{
    double k = tan(PI * fc / fs), n = 1.0 / (1.0 + sqrt(2.0) * k + k * k);
    b[0] = n; b[1] = -2.0 * n; b[2] = n;
    a[0] = 1.0; a[1] = 2.0 * (k * k - 1.0) * n; a[2] = (1.0 - sqrt(2.0) * k + k * k) * n;
}

static inline double bq(double x, const double b[3], const double a[3], double xs[2], double ys[2])
{
    double y = b[0] * x + b[1] * xs[0] + b[2] * xs[1] - a[1] * ys[0] - a[2] * ys[1];
    xs[1] = xs[0]; xs[0] = x; ys[1] = ys[0]; ys[0] = y;
    return y;
}

void vitals_init(vitals_t *v, int fs)
{
    memset(v, 0, sizeof *v);
    v->fs = fs;
    bq_hp(2.0, fs, v->vb_b, v->va);
    bq_lp(10.0, fs, v->lb_b, v->la);
    v->next_vf_eval = (uint32_t)(fs / 2);
}

static int cmp_float(const void *a, const void *b)
{
    float x = *(const float *)a, y = *(const float *)b;
    return (x > y) - (x < y);
}

static float median_of(const float *src, int n)
{
    float tmp[VIT_RR_N];
    if (n <= 0) return 0.0f;
    memcpy(tmp, src, (size_t)n * sizeof(float));
    /* tiny insertion sort: n <= 8 */
    for (int i = 1; i < n; i++) {
        float x = tmp[i];
        int j = i - 1;
        while (j >= 0 && tmp[j] > x) { tmp[j + 1] = tmp[j]; j--; }
        tmp[j + 1] = x;
    }
    (void)cmp_float;
    return n % 2 ? tmp[n / 2] : 0.5f * (tmp[n / 2 - 1] + tmp[n / 2]);
}

/* RR irregularity and median width over the most recent k beats only (fast reaction) */
static void recent_beats(const vitals_t *v, int k, float *cv, float *width)
{
    int n = MIN(k, v->rr_count);
    float rr[VIT_RR_N], w[VIT_RR_N];
    for (int i = 0; i < n; i++) {
        int pos = (v->rr_head - 1 - i + VIT_RR_N) % VIT_RR_N;
        rr[i] = v->rr_ms[pos];
        w[i] = v->width_ms[pos];
    }
    *width = median_of(w, n);
    *cv = 0.0f;
    if (n >= 2) {
        double m = 0.0, s = 0.0;
        for (int i = 0; i < n; i++) m += rr[i];
        m /= n;
        for (int i = 0; i < n; i++) s += (rr[i] - m) * (rr[i] - m);
        *cv = m > 0.0 ? (float)(sqrt(s / (n - 1)) / m) : 0.0f;
    }
}

static void vf_evaluate(vitals_t *v)
{
    int n = v->band_fill;
    if (n < v->fs * 2) { v->vf_score = 0.0f; return; }
    float mx = 0.0f;
    for (int i = 0; i < n; i++) {
        float a = fabsf(v->band[i]);
        if (a > mx) mx = a;
    }
    if (mx < 0.10f) {                       /* too small to be fibrillation (asystole, lead off) */
        v->vf_occupancy = 0.0f; v->vf_zc_hz = 0.0f; v->vf_score = 0.0f;
        return;
    }
    int above = 0, zc = 0, sign = 0;
    float hyst = 0.08f * mx;
    for (int k = 0; k < n; k++) {
        float x = v->band[(v->band_pos + k) % n];
        if (fabsf(x) > 0.2f * mx) above++;
        int s = x > hyst ? 1 : (x < -hyst ? -1 : 0);
        if (s != 0) {
            if (sign != 0 && s != sign) zc++;
            sign = s;
        }
    }
    v->vf_occupancy = (float)above / (float)n;
    v->vf_zc_hz = (float)zc / 2.0f / ((float)n / (float)v->fs);

    /* Fibrillation: oscillation fills the window (no isoelectric segments) at 3-9.5 Hz, and the
     * "beats" the QRS detector finds in it are both wide and irregular. Regular wide beats are
     * ventricular tachycardia; irregular narrow beats are atrial fibrillation. */
    float occ = CLAMP((v->vf_occupancy - 0.42f) / 0.12f, 0.0f, 1.0f);
    float freq = (v->vf_zc_hz >= 3.0f && v->vf_zc_hz <= 9.5f) ? 1.0f : 0.0f;
    float cv4, w4;
    recent_beats(v, 4, &cv4, &w4);
    bool no_beats = v->rr_count < 3 || vitals_secs_since_beat(v) > 2.0f;
    bool chaotic = cv4 >= 0.18f && w4 >= 70.0f;
    v->vf_score = occ * freq * ((no_beats || chaotic) ? 1.0f : 0.0f);
}

void vitals_on_sample(vitals_t *v, const ecg_sample_t *s)
{
    if (!v->have_sample) {
        v->have_sample = true;
        v->first_idx = s->idx;
    }
    v->now_idx = s->idx;
    bool off = (s->flags & ECG_F_LEADOFF) != 0;
    if (off && !v->lead_off) v->lead_off_since = s->idx;
    v->lead_off = off;
    if (s->spo2) v->spo2 = s->spo2;
    else v->spo2 = 0;

    double hp = bq((double)s->ecg_mv, v->vb_b, v->va, v->vxs, v->vys);
    double bp = bq(hp, v->lb_b, v->la, v->lxs, v->lys);
    int cap = VIT_VF_WIN;
    v->band[v->band_pos] = (float)bp;
    v->band_pos = (v->band_pos + 1) % cap;
    if (v->band_fill < cap) v->band_fill++;

    if (s->idx >= v->next_vf_eval) {
        v->next_vf_eval = s->idx + (uint32_t)(v->fs / 4);   /* evaluate 4x per second */
        vf_evaluate(v);
    }
}

void vitals_on_beat(vitals_t *v, const qrs_beat_t *b)
{
    if (v->have_beat && b->rr_ms > 0.0f) {
        v->rr_ms[v->rr_head] = b->rr_ms;
        v->width_ms[v->rr_head] = b->width_ms;
        v->rr_head = (v->rr_head + 1) % VIT_RR_N;
        if (v->rr_count < VIT_RR_N) v->rr_count++;
    } else if (!v->have_beat) {
        v->width_ms[v->rr_head] = b->width_ms;
    }
    if (v->w_count < VIT_RR_N) v->w_count++;
    v->have_beat = true;
    v->last_beat_idx = b->r_idx;
    v->beats_total++;
}

float vitals_secs_since_beat(const vitals_t *v)
{
    if (!v->have_beat) return (float)(v->now_idx - v->first_idx) / (float)v->fs;
    return (float)(v->now_idx - v->last_beat_idx) / (float)v->fs;
}

float vitals_hr(const vitals_t *v)
{
    if (v->rr_count == 0) return 0.0f;
    float med = median_of(v->rr_ms, v->rr_count);
    if (med <= 0.0f) return 0.0f;
    float hr = 60000.0f / med;
    float since = vitals_secs_since_beat(v);
    if (since > 6.0f) return 0.0f;
    /* Beats stopped: let the displayed rate fall. The detector confirms a beat ~250 ms after the
     * R wave, so allow for that before deciding the next beat is overdue. */
    if (since > 1.5f * med / 1000.0f + 0.35f) {
        float cap = 60.0f / since;
        if (cap < hr) hr = cap;
    }
    return hr;
}

float vitals_qrs_width(const vitals_t *v)
{
    int n = v->rr_count > 0 ? v->rr_count : (v->w_count > 0 ? 1 : 0);
    return median_of(v->width_ms, n);
}

float vitals_rr_cv(const vitals_t *v)
{
    if (v->rr_count < 2) return 0.0f;
    double m = 0.0, s = 0.0;
    for (int i = 0; i < v->rr_count; i++) m += v->rr_ms[i];
    m /= v->rr_count;
    for (int i = 0; i < v->rr_count; i++) s += (v->rr_ms[i] - m) * (v->rr_ms[i] - m);
    s = sqrt(s / (v->rr_count - 1));
    return m > 0.0 ? (float)(s / m) : 0.0f;
}
