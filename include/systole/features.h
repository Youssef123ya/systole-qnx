/*
 * Systole - features.h: 54 rhythm features from an ECG window, for the AI classifier.
 *
 * The same function produces the training data on Linux (tools/gen_dataset) and the live inputs
 * on QNX (aiclassd), so there is no train/serve skew.
 */
#ifndef SYSTOLE_FEATURES_H
#define SYSTOLE_FEATURES_H

#include "systole/common.h"
#include "systole/qrs.h"

#define FEAT_COUNT     54
#define FEAT_MAX_BEATS 96
#define FEAT_FFT_N     2048

typedef struct {
    qrs_t      det;                          /* detector run over pre-roll + window */
    qrs_beat_t beats[FEAT_MAX_BEATS];
    double     re[FEAT_FFT_N], im[FEAT_FFT_N];
    float      tmp[FEAT_FFT_N];
    float      pseg[FEAT_MAX_BEATS][64];     /* P-wave segments                     */
} feat_work_t;

/* ecg holds `preroll` warm-up samples followed by the analysed window (n_total samples in all).
 * Returns the number of beats found inside the window. */
int         features_extract(feat_work_t *w, const float *ecg, int n_total, int preroll, int fs, float out[FEAT_COUNT]);
const char *feature_name(int i);

#endif
