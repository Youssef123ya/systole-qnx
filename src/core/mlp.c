/*
 * Systole - mlp.c
 */
#include "systole/mlp.h"

#include <math.h>

static void dense_relu(const float *w, const float *b, const float *in, int n_in, float *out, int n_out, bool relu)
{
    for (int o = 0; o < n_out; o++) {
        const float *row = w + (size_t)o * (size_t)n_in;
        float acc = b[o];
        for (int i = 0; i < n_in; i++) acc += row[i] * in[i];
        out[o] = (relu && acc < 0.0f) ? 0.0f : acc;
    }
}

void mlp_forward(const mlp_model_t *m, const float x[MLP_IN], float probs[MLP_OUT])
{
    float z[MLP_IN], h1[MLP_H1], h2[MLP_H2], logits[MLP_OUT];
    for (int i = 0; i < MLP_IN; i++) {
        float sd = m->sd[i] > 1e-6f ? m->sd[i] : 1.0f;
        float v = (x[i] - m->mu[i]) / sd;
        z[i] = CLAMP(v, -8.0f, 8.0f);                 /* out-of-distribution inputs stay bounded */
    }
    dense_relu(m->w1, m->b1, z, MLP_IN, h1, MLP_H1, true);
    dense_relu(m->w2, m->b2, h1, MLP_H1, h2, MLP_H2, true);
    dense_relu(m->w3, m->b3, h2, MLP_H2, logits, MLP_OUT, false);

    float mx = logits[0];
    for (int k = 1; k < MLP_OUT; k++) if (logits[k] > mx) mx = logits[k];
    float sum = 0.0f;
    for (int k = 0; k < MLP_OUT; k++) { probs[k] = expf(logits[k] - mx); sum += probs[k]; }
    for (int k = 0; k < MLP_OUT; k++) probs[k] /= sum;
}

int mlp_argmax(const float *p, int n)
{
    int best = 0;
    for (int i = 1; i < n; i++) if (p[i] > p[best]) best = i;
    return best;
}
