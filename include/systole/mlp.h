/*
 * Systole - mlp.h: tiny fixed-size neural network (54 -> 32 -> 16 -> 6, ReLU, softmax).
 * 2,390 parameters, no allocation, a few microseconds per inference.
 */
#ifndef SYSTOLE_MLP_H
#define SYSTOLE_MLP_H

#include "systole/features.h"

#define MLP_IN   FEAT_COUNT
#define MLP_H1   32
#define MLP_H2   16
#define MLP_OUT  6
#define MLP_PARAMS (MLP_IN * MLP_H1 + MLP_H1 + MLP_H1 * MLP_H2 + MLP_H2 + MLP_H2 * MLP_OUT + MLP_OUT)

/* Class order is fixed: AI_CLASS_AFIB in alarms.h must point at "AFib". */
enum { AI_NSR = 0, AI_AFIB = 1, AI_VT = 2, AI_BRADY = 3, AI_TACHY = 4, AI_ARTIFACT = 5 };

typedef struct {
    const float *mu, *sd;              /* per-feature standardisation          */
    const float *w1, *b1;              /* [MLP_H1][MLP_IN], [MLP_H1]           */
    const float *w2, *b2;              /* [MLP_H2][MLP_H1], [MLP_H2]           */
    const float *w3, *b3;              /* [MLP_OUT][MLP_H2], [MLP_OUT]         */
    const char *const *classes;        /* MLP_OUT display names                */
    const char *version;
    float val_accuracy;                /* held-out patients, from training     */
    int trained;                       /* 0 = placeholder weights              */
} mlp_model_t;

extern const mlp_model_t g_systole_model;

void mlp_forward(const mlp_model_t *m, const float x[MLP_IN], float probs[MLP_OUT]);
int  mlp_argmax(const float *p, int n);

#endif
