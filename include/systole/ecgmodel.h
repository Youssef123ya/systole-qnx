/*
 * Systole - ecgmodel.h: synthetic patient (ECG lead II, pleth, SpO2) with clinical scenarios.
 *
 * Each beat is built from Gaussian P, Q, R, S and T waves (a simplified ECGSYN-style model) on top
 * of baseline wander, muscle noise and mains hum. Rhythms change the beat timing and morphology;
 * the pleth pulse follows each beat after a pulse transit time. Patients are seeded, so a seed
 * fully determines the signal - on Linux for training and on QNX for the live demo.
 */
#ifndef SYSTOLE_ECGMODEL_H
#define SYSTOLE_ECGMODEL_H

#include "systole/common.h"

typedef enum {
    SCN_NORMAL = 0,   /* normal sinus rhythm                          */
    SCN_AFIB,         /* atrial fibrillation: irregular RR, no P wave */
    SCN_VTACH,        /* ventricular tachycardia: fast, wide QRS      */
    SCN_BRADY,        /* sinus bradycardia                            */
    SCN_TACHY,        /* sinus tachycardia                            */
    SCN_ASYSTOLE,     /* no ventricular activity                      */
    SCN_VFIB,         /* ventricular fibrillation: chaotic, no beats  */
    SCN_DESAT,        /* sinus rhythm with falling SpO2               */
    SCN_ARTIFACT,     /* sinus rhythm with motion-artifact bursts     */
    SCN_LEADOFF,      /* ECG electrode disconnected                   */
    SCN_COUNT
} scenario_t;

const char *scenario_name(int s);
int         scenario_from_name(const char *name);   /* -1 if unknown */

/* One sample as delivered by /dev/ecg0 and stored in the shared-memory waveform ring. */
#define ECG_F_LEADOFF 0x01u   /* electrode off                                      */
#define ECG_F_TRUTH_R 0x02u   /* ground truth: an R peak is at this sample          */
#define ECG_F_PULSE   0x04u   /* ground truth: a pleth pulse starts at this sample  */

typedef struct {
    uint64_t t_ns;       /* CLOCK_MONOTONIC when the sample clock produced it */
    uint32_t idx;        /* sample counter since the sensor started           */
    float    ecg_mv;     /* lead II, millivolts                               */
    float    pleth;      /* photoplethysmogram, arbitrary units (~0..1.3)     */
    uint8_t  spo2;       /* percent, 0 = no valid reading                     */
    uint8_t  flags;      /* ECG_F_*                                           */
    uint8_t  scenario;   /* scenario_t that produced the sample               */
    uint8_t  rsv;
} ecg_sample_t;

#define ECG_MAX_BEATS 16

typedef struct {
    /* patient constants (drawn from the seed) */
    double base_hr, r_amp, p_amp, q_amp, s_amp, t_amp, qrs_scale, t_pos, pr_s;
    double emg_mv, wander_mv, wander_hz, mains_mv, ptt_s, perfusion, spo2_base;
    double resp_hz, rsa, afib_hr, vt_hr, tachy_hr, brady_hr;

    /* state */
    sys_rng_t  rng;
    scenario_t scenario;
    uint32_t   idx;
    double     t, scn_t0;
    double     beat_t[ECG_MAX_BEATS];     /* scheduled R times, ascending */
    uint8_t    beat_kind[ECG_MAX_BEATS];  /* 0 sinus, 1 no-P (AF), 2 ventricular */
    double     beat_amp[ECG_MAX_BEATS];   /* pulse strength for the pleth          */
    int        nbeats;
    double     next_beat, last_rr, hr_override;
    double     spo2_now, sensor_spo2, next_spo2_t, last_pulse_t;
    double     fw_phase, fw_freq, fw_amp;
    double     vf_phase[3], vf_freq[3], vf_mod_phase;
    double     art_start, art_end, art_level, art_walk;
    double     wander_phase, resp_phase, mains_phase;
} ecgmodel_t;

void ecgmodel_init(ecgmodel_t *m, uint64_t seed, scenario_t scn);
void ecgmodel_set_scenario(ecgmodel_t *m, scenario_t scn);
void ecgmodel_set_hr(ecgmodel_t *m, double bpm);        /* 0 restores the scenario default */
void ecgmodel_step(ecgmodel_t *m, ecg_sample_t *out);   /* produce one 4 ms sample         */

#endif
