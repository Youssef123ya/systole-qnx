/*
 * Systole - features.c: rhythm, morphology, spectral and signal-quality features (see features.h).
 */
#include "systole/features.h"

#include <math.h>
#include <stdlib.h>

#define PI 3.141592653589793

static const char *const k_feature_names[FEAT_COUNT] = {
    "n_beats", "hr_mean", "rr_mean", "rr_sd", "rr_cv", "rmssd", "pnn50", "rr_min", "rr_max",
    "rr_range", "rr_median", "rr_iqr", "rr_mad", "sd1", "sd2", "sd1_sd2", "rr_tpr", "rr_entropy",
    "drr_mean_abs", "drr_max_abs", "frac_rr_short", "frac_rr_long",
    "width_mean", "width_sd", "amp_mean", "amp_sd", "amp_cv", "qrs_energy_ratio",
    "p_wave_amp", "p_wave_consistency", "tq_activity",
    "bp_0_1", "bp_1_3", "bp_3_5", "bp_5_8", "bp_8_15", "bp_15_25", "bp_25_45", "bp_45_55",
    "dom_freq", "spec_entropy", "spec_centroid", "spec_flatness",
    "sig_std", "sig_ptp", "skewness", "kurtosis", "zero_cross_rate", "deriv_std", "hf_ratio",
    "flat_frac", "sat_frac", "template_corr_mean", "template_corr_min",
};

const char *feature_name(int i)
{
    return (i >= 0 && i < FEAT_COUNT) ? k_feature_names[i] : "?";
}

static int cmp_f(const void *a, const void *b)
{
    float x = *(const float *)a, y = *(const float *)b;
    return (x > y) - (x < y);
}

static double mean_of(const float *x, int n)
{
    double s = 0.0;
    for (int i = 0; i < n; i++) s += x[i];
    return n ? s / n : 0.0;
}

static double sd_of(const float *x, int n, double m)
{
    if (n < 2) return 0.0;
    double s = 0.0;
    for (int i = 0; i < n; i++) s += (x[i] - m) * (x[i] - m);
    return sqrt(s / (n - 1));
}

/* percentile of a sorted array */
static double pct_sorted(const float *s, int n, double p)
{
    if (n <= 0) return 0.0;
    double pos = p * (n - 1);
    int i = (int)pos;
    if (i >= n - 1) return s[n - 1];
    double f = pos - i;
    return s[i] * (1.0 - f) + s[i + 1] * f;
}

static double corr(const float *a, const float *b, int n)
{
    double ma = mean_of(a, n), mb = mean_of(b, n), sab = 0, saa = 0, sbb = 0;
    for (int i = 0; i < n; i++) {
        double da = a[i] - ma, db = b[i] - mb;
        sab += da * db; saa += da * da; sbb += db * db;
    }
    if (saa <= 1e-12 || sbb <= 1e-12) return 0.0;
    return sab / sqrt(saa * sbb);
}

static void fft(double *re, double *im, int n)
{
    for (int i = 1, j = 0; i < n; i++) {                       /* bit reversal */
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            double t = re[i]; re[i] = re[j]; re[j] = t;
            t = im[i]; im[i] = im[j]; im[j] = t;
        }
    }
    for (int len = 2; len <= n; len <<= 1) {
        double ang = -2.0 * PI / len;
        double wr = cos(ang), wi = sin(ang);
        for (int i = 0; i < n; i += len) {
            double cr = 1.0, ci = 0.0;
            for (int k = 0; k < len / 2; k++) {
                int a = i + k, b = i + k + len / 2;
                double xr = re[b] * cr - im[b] * ci;
                double xi = re[b] * ci + im[b] * cr;
                re[b] = re[a] - xr; im[b] = im[a] - xi;
                re[a] += xr; im[a] += xi;
                double ncr = cr * wr - ci * wi;
                ci = cr * wi + ci * wr;
                cr = ncr;
            }
        }
    }
}

int features_extract(feat_work_t *w, const float *ecg, int n_total, int preroll, int fs, float out[FEAT_COUNT])
{
    memset(out, 0, sizeof(float) * FEAT_COUNT);
    const float *x = ecg + preroll;
    const int n = n_total - preroll;
    if (n < fs) return 0;

    /* ---- beats ---- */
    int nb = 0;
    qrs_init(&w->det, fs);
    for (int i = 0; i < n_total; i++) {
        qrs_beat_t b;
        if (qrs_push(&w->det, ecg[i], (uint32_t)i, &b) && (int)b.r_idx >= preroll && nb < FEAT_MAX_BEATS)
            w->beats[nb++] = b;
    }
    out[0] = (float)nb;

    /* ---- RR intervals ---- */
    float rr[FEAT_MAX_BEATS];
    int nrr = 0;
    for (int i = 0; i < nb; i++)
        if (w->beats[i].rr_ms > 0.0f) rr[nrr++] = w->beats[i].rr_ms;

    if (nrr >= 1) {
        double m = mean_of(rr, nrr), sd = sd_of(rr, nrr, m);
        float srt[FEAT_MAX_BEATS];
        memcpy(srt, rr, sizeof(float) * (size_t)nrr);
        qsort(srt, (size_t)nrr, sizeof(float), cmp_f);
        double med = pct_sorted(srt, nrr, 0.5);
        out[1] = (float)(60000.0 / m);
        out[2] = (float)m;
        out[3] = (float)sd;
        out[4] = (float)(sd / m);
        out[7] = srt[0];
        out[8] = srt[nrr - 1];
        out[9] = srt[nrr - 1] - srt[0];
        out[10] = (float)med;
        out[11] = (float)(pct_sorted(srt, nrr, 0.75) - pct_sorted(srt, nrr, 0.25));
        float dev[FEAT_MAX_BEATS];
        for (int i = 0; i < nrr; i++) dev[i] = fabsf(rr[i] - (float)med);
        qsort(dev, (size_t)nrr, sizeof(float), cmp_f);
        out[12] = (float)pct_sorted(dev, nrr, 0.5);

        int shorter = 0, longer = 0;
        for (int i = 0; i < nrr; i++) {
            if (rr[i] < 0.85 * med) shorter++;
            if (rr[i] > 1.15 * med) longer++;
        }
        out[20] = (float)shorter / nrr;
        out[21] = (float)longer / nrr;

        /* RR histogram entropy, 50 ms bins over 200..2000 ms */
        int hist[36] = {0};
        for (int i = 0; i < nrr; i++) {
            int b = (int)((rr[i] - 200.0f) / 50.0f);
            hist[CLAMP(b, 0, 35)]++;
        }
        double ent = 0.0;
        for (int b = 0; b < 36; b++)
            if (hist[b]) { double p = (double)hist[b] / nrr; ent -= p * log(p); }
        out[17] = (float)ent;
    }
    if (nrr >= 2) {
        double ssd = 0.0, sabs = 0.0, smax = 0.0;
        int nn50 = 0;
        float d[FEAT_MAX_BEATS];
        for (int i = 1; i < nrr; i++) {
            double dd = rr[i] - rr[i - 1];
            d[i - 1] = (float)dd;
            ssd += dd * dd;
            sabs += fabs(dd);
            if (fabs(dd) > smax) smax = fabs(dd);
            if (fabs(dd) > 50.0) nn50++;
        }
        int nd = nrr - 1;
        out[5] = (float)sqrt(ssd / nd);
        out[6] = (float)nn50 / nd;
        out[18] = (float)(sabs / nd);
        out[19] = (float)smax;
        double sd_d = sd_of(d, nd, mean_of(d, nd));
        double sd1 = sd_d / sqrt(2.0);
        double sdnn = out[3];
        double sd2sq = 2.0 * sdnn * sdnn - sd1 * sd1;
        double sd2 = sd2sq > 0 ? sqrt(sd2sq) : 0.0;
        out[13] = (float)sd1;
        out[14] = (float)sd2;
        out[15] = (float)(sd2 > 1e-6 ? sd1 / sd2 : 0.0);
        int tp = 0;
        for (int i = 1; i + 1 < nrr; i++)
            if ((rr[i] > rr[i - 1] && rr[i] > rr[i + 1]) || (rr[i] < rr[i - 1] && rr[i] < rr[i + 1])) tp++;
        out[16] = nrr > 2 ? (float)tp / (float)(nrr - 2) : 0.0f;
    }

    /* ---- QRS morphology ---- */
    if (nb >= 1) {
        float wv[FEAT_MAX_BEATS], av[FEAT_MAX_BEATS];
        for (int i = 0; i < nb; i++) { wv[i] = w->beats[i].width_ms; av[i] = w->beats[i].amp_mv; }
        double wm = mean_of(wv, nb), am = mean_of(av, nb);
        out[22] = (float)wm;
        out[23] = (float)sd_of(wv, nb, wm);
        out[24] = (float)am;
        out[25] = (float)sd_of(av, nb, am);
        out[26] = am > 1e-6 ? out[25] / (float)am : 0.0f;
    }

    double xm = mean_of(x, n);
    double e_tot = 0.0, e_qrs = 0.0;
    for (int i = 0; i < n; i++) e_tot += (x[i] - xm) * (x[i] - xm);
    {
        int h = (int)(0.06 * fs);
        for (int b = 0; b < nb; b++) {
            int r = (int)w->beats[b].r_idx - preroll;
            for (int k = MAX(0, r - h); k <= MIN(n - 1, r + h); k++) e_qrs += (x[k] - xm) * (x[k] - xm);
        }
        out[27] = e_tot > 1e-12 ? (float)MIN(1.0, e_qrs / e_tot) : 0.0f;
    }

    /* ---- atrial activity: P waves before each beat, activity in the T-Q segment ---- */
    {
        int p0 = (int)(0.25 * fs), p1 = (int)(0.08 * fs), plen = p0 - p1;
        float (*seg)[64] = w->pseg;
        int ns = 0;
        double pamp = 0.0;
        for (int b = 0; b < nb && ns < FEAT_MAX_BEATS; b++) {
            int r = (int)w->beats[b].r_idx;                   /* index into ecg (pre-roll included) */
            if (r - (int)(0.30 * fs) < 0 || plen > 64) continue;
            double base = 0.0;
            int bn = 0;
            for (int k = r - (int)(0.30 * fs); k < r - p0; k++) { base += ecg[k]; bn++; }
            base = bn ? base / bn : 0.0;
            double mxp = 0.0;
            for (int k = 0; k < plen; k++) {
                float v = ecg[r - p0 + k];
                seg[ns][k] = v;
                if (fabs(v - base) > mxp) mxp = fabs(v - base);
            }
            pamp += mxp;
            ns++;
        }
        if (ns) out[28] = (float)(pamp / ns);
        if (ns >= 2) {
            float avg[64] = {0};
            for (int s = 0; s < ns; s++) for (int k = 0; k < plen; k++) avg[k] += seg[s][k] / ns;
            double c = 0.0;
            for (int s = 0; s < ns; s++) c += corr(seg[s], avg, plen);
            out[29] = (float)(c / ns);
        }
        double tq = 0.0;
        int ntq = 0;
        for (int b = 0; b + 1 < nb; b++) {
            int s0 = (int)w->beats[b].r_idx - preroll + (int)(0.45 * fs);
            int s1 = (int)w->beats[b + 1].r_idx - preroll - (int)(0.25 * fs);
            if (s0 < 0 || s1 - s0 < (int)(0.08 * fs) || s1 > n) continue;
            double m = mean_of(x + s0, s1 - s0);
            tq += sd_of(x + s0, s1 - s0, m);
            ntq++;
        }
        if (ntq) out[30] = (float)(tq / ntq);
    }

    /* ---- spectrum (Hann window, zero-padded FFT) ---- */
    {
        int nf = FEAT_FFT_N, m = MIN(n, nf);
        for (int i = 0; i < nf; i++) {
            double win = i < m ? 0.5 - 0.5 * cos(2.0 * PI * i / (m - 1)) : 0.0;
            w->re[i] = i < m ? (x[i] - xm) * win : 0.0;
            w->im[i] = 0.0;
        }
        fft(w->re, w->im, nf);
        static const double edges[9] = { 0.05, 1.0, 3.0, 5.0, 8.0, 15.0, 25.0, 45.0, 55.0 };
        double bands[8] = {0}, total = 0.0, pmax = 0.0, fdom = 0.0, sp = 0.0, spf = 0.0, slog = 0.0;
        int nsp = 0;
        double df = (double)fs / nf;
        for (int k = 1; k < nf / 2; k++) {
            double f = k * df;
            double p = w->re[k] * w->re[k] + w->im[k] * w->im[k];
            if (f >= 0.05) total += p;
            for (int b = 0; b < 8; b++) if (f >= edges[b] && f < edges[b + 1]) bands[b] += p;
            if (f >= 0.5 && f <= 40.0) {
                if (p > pmax) { pmax = p; fdom = f; }
                sp += p; spf += p * f; slog += log(p + 1e-12); nsp++;
            }
        }
        for (int b = 0; b < 8; b++) out[31 + b] = total > 0 ? (float)(bands[b] / total) : 0.0f;
        out[39] = (float)fdom;
        if (sp > 0 && nsp > 1) {
            double ent = 0.0;
            for (int k = 1; k < nf / 2; k++) {
                double f = k * df;
                if (f < 0.5 || f > 40.0) continue;
                double p = (w->re[k] * w->re[k] + w->im[k] * w->im[k]) / sp;
                if (p > 0) ent -= p * log(p);
            }
            out[40] = (float)(ent / log((double)nsp));
            out[41] = (float)(spf / sp);
            out[42] = (float)(exp(slog / nsp) / (sp / nsp));
        }
    }

    /* ---- time-domain signal quality ---- */
    {
        double sd = sd_of(x, n, xm);
        out[43] = (float)sd;
        memcpy(w->tmp, x, sizeof(float) * (size_t)MIN(n, FEAT_FFT_N));
        int ns = MIN(n, FEAT_FFT_N);
        qsort(w->tmp, (size_t)ns, sizeof(float), cmp_f);
        out[44] = (float)(pct_sorted(w->tmp, ns, 0.99) - pct_sorted(w->tmp, ns, 0.01));
        double med = pct_sorted(w->tmp, ns, 0.5);
        double m3 = 0.0, m4 = 0.0;
        for (int i = 0; i < n; i++) {
            double d = x[i] - xm;
            m3 += d * d * d;
            m4 += d * d * d * d;
        }
        if (sd > 1e-9) {
            out[45] = (float)(m3 / n / (sd * sd * sd));
            out[46] = (float)(m4 / n / (sd * sd * sd * sd));
        }
        int zc = 0, flat = 0, sat = 0;
        double ds = 0.0, dm = 0.0;
        for (int i = 1; i < n; i++) {
            if ((x[i] - med) * (x[i - 1] - med) < 0) zc++;
            double d = x[i] - x[i - 1];
            if (fabs(d) < 0.005) flat++;
            dm += d;
        }
        dm /= (n - 1);
        for (int i = 1; i < n; i++) {
            double d = (x[i] - x[i - 1]) - dm;
            ds += d * d;
        }
        for (int i = 0; i < n; i++) if (fabsf(x[i]) > 4.0f) sat++;
        out[47] = (float)zc / ((float)n / fs);
        out[48] = (float)(sqrt(ds / (n - 2)) * fs);
        out[49] = sd > 1e-9 ? (float)(sqrt(ds / (n - 2)) / sd) : 0.0f;
        out[50] = (float)flat / (n - 1);
        out[51] = (float)sat / n;
    }

    /* ---- beat-to-beat morphology consistency against the average beat ---- */
    {
        int h = (int)(0.20 * fs);
        if (2 * h + 1 <= 128 && nb >= 2) {
            float tpl[128] = {0};
            int used[FEAT_MAX_BEATS], nu = 0;
            for (int b = 0; b < nb; b++) {
                int r = (int)w->beats[b].r_idx;
                if (r - h < 0 || r + h >= n_total) continue;
                used[nu++] = r;
                for (int k = -h; k <= h; k++) tpl[k + h] += ecg[r + k];
            }
            if (nu >= 2) {
                for (int k = 0; k < 2 * h + 1; k++) tpl[k] /= nu;
                double cs = 0.0, cmin = 1.0;
                for (int u = 0; u < nu; u++) {
                    double c = corr(ecg + used[u] - h, tpl, 2 * h + 1);
                    cs += c;
                    if (c < cmin) cmin = c;
                }
                out[52] = (float)(cs / nu);
                out[53] = (float)cmin;
            }
        }
    }

    for (int i = 0; i < FEAT_COUNT; i++)
        if (!isfinite(out[i])) out[i] = 0.0f;
    return nb;
}
