/*
 * Systole - ecgmodel.c: synthetic patient generator (see ecgmodel.h).
 */
#include "systole/ecgmodel.h"

#include <math.h>
#include <strings.h>

#define TWO_PI 6.283185307179586
#define DT     (1.0 / SYS_FS_HZ)

static const char *const k_scn_names[SCN_COUNT] = {
    "normal", "afib", "vtach", "brady", "tachy", "asystole", "vfib", "desat", "artifact", "leadoff",
};

const char *scenario_name(int s)
{
    return (s >= 0 && s < SCN_COUNT) ? k_scn_names[s] : "unknown";
}

int scenario_from_name(const char *name)
{
    static const struct { const char *alias; int scn; } aliases[] = {
        { "nsr", SCN_NORMAL }, { "sinus", SCN_NORMAL }, { "af", SCN_AFIB }, { "vt", SCN_VTACH },
        { "vf", SCN_VFIB }, { "asys", SCN_ASYSTOLE }, { "noise", SCN_ARTIFACT }, { "lead-off", SCN_LEADOFF },
    };
    for (int i = 0; i < SCN_COUNT; i++)
        if (!strcasecmp(name, k_scn_names[i])) return i;
    for (size_t i = 0; i < ARRAY_LEN(aliases); i++)
        if (!strcasecmp(name, aliases[i].alias)) return aliases[i].scn;
    return -1;
}

static inline double gauss(double x, double mu, double sigma, double amp)
{
    double d = (x - mu) / sigma;
    if (d > 5.0 || d < -5.0) return 0.0;
    return amp * exp(-0.5 * d * d);
}

static bool scenario_has_beats(scenario_t s)
{
    return s != SCN_ASYSTOLE && s != SCN_VFIB;
}

static double scenario_hr(const ecgmodel_t *m)
{
    if (m->hr_override > 0.0) return m->hr_override;
    switch (m->scenario) {
    case SCN_AFIB:  return m->afib_hr;
    case SCN_VTACH: return m->vt_hr;
    case SCN_BRADY: return m->brady_hr;
    case SCN_TACHY: return m->tachy_hr;
    case SCN_DESAT: return m->base_hr + 8.0;   /* mild compensatory tachycardia */
    default:        return m->base_hr;
    }
}

static double draw_rr(ecgmodel_t *m)
{
    double rr = 60.0 / scenario_hr(m);
    switch (m->scenario) {
    case SCN_AFIB: {                                   /* irregularly irregular */
        double r = rr * exp(0.24 * rng_normal(&m->rng));
        return CLAMP(r, 0.30, 1.80);
    }
    case SCN_VTACH:                                    /* fast and very regular */
        return rr * (1.0 + 0.010 * rng_normal(&m->rng));
    default: {                                         /* sinus: respiratory arrhythmia + HRV */
        double r = rr * (1.0 + m->rsa * sin(m->resp_phase)) + 0.012 * rr * rng_normal(&m->rng);
        return CLAMP(r, 0.25, 2.50);
    }
    }
}

static void drop_old_beats(ecgmodel_t *m)
{
    int keep = 0;
    while (keep < m->nbeats && m->beat_t[keep] < m->t - 1.2) keep++;
    if (keep == 0) return;
    for (int i = keep; i < m->nbeats; i++) {
        m->beat_t[i - keep] = m->beat_t[i];
        m->beat_kind[i - keep] = m->beat_kind[i];
        m->beat_amp[i - keep] = m->beat_amp[i];
    }
    m->nbeats -= keep;
}

static void schedule_beats(ecgmodel_t *m)
{
    drop_old_beats(m);
    if (!scenario_has_beats(m->scenario)) return;

    while (m->next_beat <= m->t + 1.0) {
        if (m->nbeats == ECG_MAX_BEATS) {              /* should not happen; keep newest */
            for (int i = 1; i < m->nbeats; i++) {
                m->beat_t[i - 1] = m->beat_t[i];
                m->beat_kind[i - 1] = m->beat_kind[i];
                m->beat_amp[i - 1] = m->beat_amp[i];
            }
            m->nbeats--;
        }
        double prev_rr = m->nbeats ? m->next_beat - m->beat_t[m->nbeats - 1] : m->last_rr;
        double mean_rr = 60.0 / scenario_hr(m);
        double amp = 1.0;
        uint8_t kind = 0;
        if (m->scenario == SCN_AFIB) {
            kind = 1;                                  /* no P wave; pulse depends on filling time */
            amp = CLAMP(0.35 + 0.65 * prev_rr / mean_rr, 0.30, 1.30);
        } else if (m->scenario == SCN_VTACH) {
            kind = 2;
            amp = 0.35;                                /* poor stroke volume */
        }
        int k = m->nbeats++;
        m->beat_t[k] = m->next_beat;
        m->beat_kind[k] = kind;
        m->beat_amp[k] = amp;
        m->last_rr = prev_rr;
        m->next_beat += draw_rr(m);
    }
}

void ecgmodel_init(ecgmodel_t *m, uint64_t seed, scenario_t scn)
{
    memset(m, 0, sizeof *m);
    rng_seed(&m->rng, seed);
    sys_rng_t *r = &m->rng;

    m->base_hr   = rng_range(r, 58.0, 92.0);
    m->r_amp     = rng_range(r, 0.80, 1.70);
    m->p_amp     = rng_range(r, 0.08, 0.20);
    m->q_amp     = -rng_range(r, 0.03, 0.15);
    m->s_amp     = -rng_range(r, 0.10, 0.40);
    m->t_amp     = rng_range(r, 0.18, 0.45);
    m->qrs_scale = rng_range(r, 0.85, 1.20);
    m->t_pos     = rng_range(r, 0.24, 0.30);
    m->pr_s      = rng_range(r, 0.13, 0.19);
    m->emg_mv    = rng_range(r, 0.004, 0.020);
    m->wander_mv = rng_range(r, 0.03, 0.15);
    m->wander_hz = rng_range(r, 0.12, 0.35);
    m->mains_mv  = rng_range(r, 0.0, 0.012);
    m->ptt_s     = rng_range(r, 0.17, 0.26);
    m->perfusion = rng_range(r, 0.60, 1.15);
    m->spo2_base = rng_range(r, 95.5, 99.2);
    m->resp_hz   = rng_range(r, 0.20, 0.33);
    m->rsa       = rng_range(r, 0.01, 0.05);
    m->afib_hr   = rng_range(r, 85.0, 135.0);
    m->vt_hr     = rng_range(r, 155.0, 210.0);
    m->tachy_hr  = rng_range(r, 125.0, 148.0);
    m->brady_hr  = rng_range(r, 32.0, 43.0);
    m->fw_freq   = rng_range(r, 5.0, 7.0);
    m->fw_amp    = rng_range(r, 0.03, 0.09);
    for (int k = 0; k < 3; k++) {
        m->vf_freq[k]  = rng_range(r, 3.8, 6.5);
        m->vf_phase[k] = rng_range(r, 0.0, TWO_PI);
    }
    m->wander_phase = rng_range(r, 0.0, TWO_PI);
    m->resp_phase   = rng_range(r, 0.0, TWO_PI);

    m->scenario    = (scn >= 0 && scn < SCN_COUNT) ? scn : SCN_NORMAL;
    m->spo2_now    = m->spo2_base;
    m->sensor_spo2 = floor(m->spo2_base + 0.5);
    m->next_spo2_t = 1.0;
    m->last_pulse_t = 0.0;
    m->last_rr     = 60.0 / m->base_hr;
    m->next_beat   = rng_range(r, 0.10, 0.60);
    m->art_start   = 1.0;
    m->art_end     = 1.0 + rng_range(r, 0.8, 2.5);
    m->art_level   = rng_range(r, 0.5, 1.6);
}

void ecgmodel_set_scenario(ecgmodel_t *m, scenario_t scn)
{
    if (scn < 0 || scn >= SCN_COUNT) return;
    m->scenario = scn;
    m->scn_t0 = m->t;
    m->hr_override = 0.0;

    /* Beats are scheduled up to 1 s ahead: cancel the ones that have not happened yet so the
     * rhythm change is immediate (important for measuring alarm latency). */
    while (m->nbeats > 0 && m->beat_t[m->nbeats - 1] > m->t + 0.02) m->nbeats--;
    if (scenario_has_beats(scn)) {
        double rr = 60.0 / scenario_hr(m);
        double last = m->nbeats ? m->beat_t[m->nbeats - 1] : m->t - rr;
        m->next_beat = MAX(m->t + 0.25, last + 0.6 * rr);
    }
    if (scn == SCN_ARTIFACT) {
        m->art_start = m->t + 0.5;
        m->art_end = m->art_start + rng_range(&m->rng, 1.0, 2.5);
        m->art_level = rng_range(&m->rng, 0.6, 1.6);
    }
}

void ecgmodel_set_hr(ecgmodel_t *m, double bpm)
{
    m->hr_override = (bpm >= 15.0 && bpm <= 300.0) ? bpm : 0.0;
}

void ecgmodel_step(ecgmodel_t *m, ecg_sample_t *out)
{
    const double t = m->t;
    uint8_t flags = 0;

    schedule_beats(m);

    m->resp_phase   += TWO_PI * m->resp_hz * DT;
    m->wander_phase += TWO_PI * m->wander_hz * DT;
    m->mains_phase  += TWO_PI * 50.0 * DT;
    if (m->resp_phase > TWO_PI) m->resp_phase -= TWO_PI;
    if (m->wander_phase > TWO_PI * 64) m->wander_phase -= TWO_PI * 64;
    if (m->mains_phase > TWO_PI) m->mains_phase -= TWO_PI;

    /* ---- ECG: sum of beat waves ---- */
    double ecg = 0.0;
    double r_mod = 1.0 + 0.05 * sin(m->resp_phase);         /* respiration modulates R amplitude */
    double qs = m->qrs_scale;
    double rr_local = 60.0 / scenario_hr(m);
    double tpos = CLAMP(m->t_pos * sqrt(rr_local), 0.16, 0.36);   /* QT shortens at high rates */

    for (int b = 0; b < m->nbeats; b++) {
        double tau = t - m->beat_t[b];
        if (tau < -0.35 || tau > 0.80) continue;
        if (fabs(tau) < DT * 0.5) flags |= ECG_F_TRUTH_R;
        switch (m->beat_kind[b]) {
        case 0:                                              /* sinus beat with P wave */
            ecg += gauss(tau, -m->pr_s, 0.022, m->p_amp);
            /* fall through */
        case 1:                                              /* narrow QRS + T */
            ecg += gauss(tau, -0.028 * qs, 0.010 * qs, m->q_amp);
            ecg += gauss(tau, 0.0, 0.011 * qs, m->r_amp * r_mod);
            ecg += gauss(tau, 0.030 * qs, 0.011 * qs, m->s_amp);
            ecg += gauss(tau, tpos, 0.048, m->t_amp);
            break;
        default:                                             /* ventricular: wide, no P */
            ecg += gauss(tau, 0.0, 0.032, 1.5 * m->r_amp);
            ecg += gauss(tau, 0.065, 0.034, -0.9 * m->r_amp);
            ecg += gauss(tau, 0.20, 0.055, -0.45);
            break;
        }
    }

    if (m->scenario == SCN_AFIB) {                           /* fibrillatory f-waves */
        m->fw_freq = CLAMP(m->fw_freq + 0.02 * rng_normal(&m->rng), 4.5, 7.5);
        m->fw_phase += TWO_PI * m->fw_freq * DT;
        ecg += m->fw_amp * (sin(m->fw_phase) + 0.35 * sin(2.1 * m->fw_phase + 0.7))
               * (0.75 + 0.25 * sin(TWO_PI * 0.4 * t));
    } else if (m->scenario == SCN_VFIB) {                    /* chaotic ventricular activity */
        m->vf_mod_phase += TWO_PI * 0.35 * DT;
        double amp = 0.45 + 0.25 * sin(m->vf_mod_phase);
        double v = 0.0;
        for (int k = 0; k < 3; k++) {
            m->vf_freq[k] = CLAMP(m->vf_freq[k] + 0.03 * rng_normal(&m->rng), 3.5, 7.0);
            m->vf_phase[k] += TWO_PI * m->vf_freq[k] * DT;
        }
        v = 0.6 * sin(m->vf_phase[0]) + 0.3 * sin(m->vf_phase[1]) + 0.2 * sin(m->vf_phase[2]);
        ecg += amp * v;
    }

    /* baseline wander, muscle noise, mains hum */
    ecg += m->wander_mv * (sin(m->wander_phase) + 0.3 * sin(0.37 * m->wander_phase + 1.1));
    ecg += m->emg_mv * rng_normal(&m->rng);
    ecg += m->mains_mv * sin(m->mains_phase);

    /* ---- Pleth: one pulse per beat after the pulse transit time ---- */
    double pleth = 0.0;
    for (int b = 0; b < m->nbeats; b++) {
        double onset = m->beat_t[b] + m->ptt_s;
        double tau = t - onset;
        if (tau < -0.05 || tau > 0.90) continue;
        if (fabs(tau) < DT * 0.5) flags |= ECG_F_PULSE;
        if (onset <= t && onset > m->last_pulse_t) m->last_pulse_t = onset;
        pleth += m->beat_amp[b] * m->perfusion
                 * (gauss(tau, 0.13, 0.07, 1.0) + gauss(tau, 0.36, 0.08, 0.32));
    }
    pleth += 0.04 * sin(m->resp_phase) + 0.004 * rng_normal(&m->rng);

    /* ---- Motion artifact bursts ---- */
    if (m->scenario == SCN_ARTIFACT) {
        if (t >= m->art_end) {
            m->art_start = t + rng_range(&m->rng, 2.0, 5.0);
            m->art_end = m->art_start + rng_range(&m->rng, 0.8, 2.5);
            m->art_level = rng_range(&m->rng, 0.5, 1.6);
        }
        if (t >= m->art_start && t < m->art_end) {
            m->art_walk = 0.97 * m->art_walk + 0.12 * m->art_level * rng_normal(&m->rng);
            ecg += m->art_walk + 0.15 * m->art_level * rng_normal(&m->rng)
                   + 0.35 * m->art_level * sin(TWO_PI * 1.7 * t);
            pleth += 0.3 * m->art_walk;
        } else {
            m->art_walk *= 0.95;
        }
    }

    /* ---- Lead off: the electrode reads a flat line ---- */
    if (m->scenario == SCN_LEADOFF) {
        ecg = 0.003 * rng_normal(&m->rng);
        flags |= ECG_F_LEADOFF;
        flags &= (uint8_t)~ECG_F_TRUTH_R;
    }

    /* ---- SpO2: the oximeter reports once per second while it sees pulses ---- */
    double target = m->spo2_base;
    if (m->scenario == SCN_DESAT) target = 84.0;
    else if (m->scenario == SCN_VTACH) target = m->spo2_base - 3.0;
    double rate = m->scenario == SCN_DESAT ? 0.5 : 0.3;                /* % per second */
    if (m->spo2_now > target) m->spo2_now = MAX(target, m->spo2_now - rate * DT);
    else                      m->spo2_now = MIN(target, m->spo2_now + rate * DT);
    if (t >= m->next_spo2_t) {
        m->next_spo2_t += 1.0;
        bool pulse_ok = (t - m->last_pulse_t) < 3.0;
        m->sensor_spo2 = pulse_ok ? floor(m->spo2_now + 0.4 * rng_normal(&m->rng) + 0.5) : 0.0;
        m->sensor_spo2 = CLAMP(m->sensor_spo2, 0.0, 100.0);
    }

    out->t_ns = 0;
    out->idx = m->idx;
    out->ecg_mv = (float)ecg;
    out->pleth = (float)pleth;
    out->spo2 = (uint8_t)m->sensor_spo2;
    out->flags = flags;
    out->scenario = (uint8_t)m->scenario;
    out->rsv = 0;

    m->idx++;
    m->t = (double)m->idx * DT;
}
