/*
 * Systole - test_core: unit and scenario tests for the portable core (runs on Linux and QNX).
 */
#include "systole/alarms.h"
#include "systole/ecgmodel.h"
#include "systole/features.h"
#include "systole/mlp.h"
#include "systole/qrs.h"
#include "systole/rtstats.h"
#include "systole/vitals.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static int g_fail, g_pass;

#define CHECK(cond, ...)                                                    \
    do {                                                                    \
        if (cond) { g_pass++; }                                             \
        else { g_fail++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } \
    } while (0)

/* ---------------------------------------------------------------------------------------- */
typedef struct {
    ecgmodel_t m;
    qrs_t      q;
    vitals_t   v;
    alarms_t   a;
    bool       raised[ALM_COUNT];
    double     raised_at[ALM_COUNT];   /* seconds since the scenario switch */
} sim_t;

static void sim_init(sim_t *s, uint64_t seed)
{
    memset(s, 0, sizeof *s);
    ecgmodel_init(&s->m, seed, SCN_NORMAL);
    qrs_init(&s->q, SYS_FS_HZ);
    vitals_init(&s->v, SYS_FS_HZ);
    alarms_init(&s->a);
}

/* run `secs` seconds; alarms are evaluated every 10 ms like vitalsd */
static void sim_run(sim_t *s, double secs, double switch_t)
{
    int n = (int)(secs * SYS_FS_HZ);
    for (int i = 0; i < n; i++) {
        ecg_sample_t smp;
        qrs_beat_t b;
        ecgmodel_step(&s->m, &smp);
        vitals_on_sample(&s->v, &smp);
        if (qrs_push(&s->q, smp.ecg_mv, smp.idx, &b)) vitals_on_beat(&s->v, &b);
        if (smp.idx % 2 == 0) {
            alarm_inputs_t in = { vitals_hr(&s->v), vitals_secs_since_beat(&s->v), vitals_qrs_width(&s->v),
                                  vitals_rr_cv(&s->v), s->v.vf_score, s->v.spo2, s->v.lead_off, false, -1, 0.0f };
            alarm_event_t ev[ALM_COUNT];
            uint64_t t_ms = (uint64_t)smp.idx * 1000u / SYS_FS_HZ;
            int k = alarms_eval(&s->a, &in, t_ms, ev, ALM_COUNT);
            for (int e = 0; e < k; e++)
                if (ev[e].raised && !s->raised[ev[e].id]) {
                    s->raised[ev[e].id] = true;
                    s->raised_at[ev[e].id] = (double)t_ms / 1000.0 - switch_t;
                }
        }
    }
}

/* ---------------------------------------------------------------------------------------- */
static void test_rng(void)
{
    sys_rng_t a, b;
    rng_seed(&a, 42);
    rng_seed(&b, 42);
    bool same = true;
    double sum = 0.0;
    for (int i = 0; i < 1000; i++) {
        double x = rng_uniform(&a);
        if (x != rng_uniform(&b)) same = false;
        sum += x;
    }
    CHECK(same, "same seed must give the same stream");
    CHECK(fabs(sum / 1000.0 - 0.5) < 0.05, "uniform mean %.3f", sum / 1000.0);
}

static void test_rtstats(void)
{
    rtstats_t s;
    rtstats_init(&s, 1000);
    for (uint32_t i = 1; i <= 1000; i++) rtstats_add(&s, i);
    CHECK(s.min_us == 1 && s.max_us == 1000, "min/max %u/%u", s.min_us, s.max_us);
    CHECK(fabs(rtstats_mean(&s) - 500.5) < 0.01, "mean %.2f", rtstats_mean(&s));
    uint32_t p50 = rtstats_pct(&s, 50.0), p99 = rtstats_pct(&s, 99.0);
    CHECK(p50 >= 450 && p50 <= 640, "p50 %u", p50);
    CHECK(p99 >= 980 && p99 <= 1000, "p99 %u", p99);
    rtstats_add(&s, 5000);
    CHECK(s.over_deadline == 1, "deadline misses %u", s.over_deadline);
    bool mono = true;
    for (uint32_t u = 1; u < 2000000; u = u * 3 / 2 + 1)
        if (rtstats_bucket(u) < rtstats_bucket(u / 2)) mono = false;
    CHECK(mono, "buckets must be monotonic");
}

static void test_seqlock(void)
{
    struct { volatile uint32_t seq; int a, b; } sh = { 0, 1, 2 };
    struct { int a, b; } out;
    seq_write_begin(&sh.seq);
    sh.a = 10; sh.b = 20;
    CHECK(!seq_copy(&out, &sh.a, sizeof out, &sh.seq), "copy must fail while the writer is active");
    seq_write_end(&sh.seq);
    CHECK(seq_copy(&out, &sh.a, sizeof out, &sh.seq) && out.a == 10 && out.b == 20, "consistent copy");
    seq_write_begin(&sh.seq);       /* writer "crashes" mid-update */
    seq_reset(&sh.seq);             /* restarted writer recovers the lock */
    CHECK(seq_copy(&out, &sh.a, sizeof out, &sh.seq), "copy works after seq_reset");
}

static void test_scenario_names(void)
{
    bool ok = true;
    for (int i = 0; i < SCN_COUNT; i++)
        if (scenario_from_name(scenario_name(i)) != i) ok = false;
    CHECK(ok, "scenario name round trip");
    CHECK(scenario_from_name("vt") == SCN_VTACH && scenario_from_name("nope") == -1, "aliases");
}

static void test_detector_accuracy(void)
{
    static const int scns[] = { SCN_NORMAL, SCN_AFIB, SCN_VTACH, SCN_BRADY, SCN_TACHY };
    for (size_t k = 0; k < ARRAY_LEN(scns); k++) {
        long tp = 0, fn = 0, fp = 0;
        double wsum = 0.0;
        long wn = 0;
        for (int p = 0; p < 20; p++) {
            ecgmodel_t m;
            qrs_t q;
            ecgmodel_init(&m, 700 + p, scns[k]);
            qrs_init(&q, SYS_FS_HZ);
            uint32_t truth[512], det[512];
            int nt = 0, nd = 0;
            for (int i = 0; i < 40 * SYS_FS_HZ; i++) {
                ecg_sample_t s;
                qrs_beat_t b;
                ecgmodel_step(&m, &s);
                if (i >= 3 * SYS_FS_HZ && (s.flags & ECG_F_TRUTH_R) && nt < 512) truth[nt++] = s.idx;
                if (qrs_push(&q, s.ecg_mv, s.idx, &b) && b.r_idx >= 3 * SYS_FS_HZ && nd < 512) {
                    det[nd++] = b.r_idx;
                    wsum += b.width_ms;
                    wn++;
                }
            }
            bool used[512] = { false };
            for (int a = 0; a < nt; a++) {
                bool hit = false;
                for (int b = 0; b < nd && !hit; b++)
                    if (!used[b] && abs((int)det[b] - (int)truth[a]) <= 12) used[b] = hit = true;
                if (hit) tp++; else fn++;
            }
            for (int b = 0; b < nd; b++) if (!used[b]) fp++;
        }
        double se = (double)tp / (double)(tp + fn), ppv = (double)tp / (double)(tp + fp);
        printf("  detector %-6s Se=%.3f PPV=%.3f width=%.0f ms\n", scenario_name(scns[k]), se, ppv, wsum / wn);
        CHECK(se >= 0.98, "%s sensitivity %.3f", scenario_name(scns[k]), se);
        CHECK(ppv >= 0.98, "%s positive predictivity %.3f", scenario_name(scns[k]), ppv);
        if (scns[k] == SCN_VTACH) CHECK(wsum / wn >= 80.0, "VT complexes must measure wide (%.0f ms)", wsum / wn);
        else CHECK(wsum / wn <= 60.0, "%s complexes must measure narrow (%.0f ms)", scenario_name(scns[k]), wsum / wn);
    }
}

static void test_heart_rate(void)
{
    static const int scns[] = { SCN_NORMAL, SCN_BRADY, SCN_TACHY, SCN_VTACH };
    for (size_t k = 0; k < ARRAY_LEN(scns); k++) {
        double worst = 0.0;
        for (int p = 0; p < 10; p++) {
            sim_t s;
            sim_init(&s, 900 + p);
            ecgmodel_set_scenario(&s.m, (scenario_t)scns[k]);
            sim_run(&s, 30.0, 0.0);
            double truth = scns[k] == SCN_BRADY ? s.m.brady_hr : scns[k] == SCN_TACHY ? s.m.tachy_hr
                         : scns[k] == SCN_VTACH ? s.m.vt_hr : s.m.base_hr;
            double err = fabs(vitals_hr(&s.v) - truth) / truth;
            if (err > worst) worst = err;
        }
        CHECK(worst < 0.10, "%s heart rate error %.1f %%", scenario_name(scns[k]), worst * 100.0);
    }
}

static void test_alarms(void)
{
    struct { int scn; int alarm; double max_latency_s; } cases[] = {
        { SCN_ASYSTOLE, ALM_ASYSTOLE, 5.0 },
        { SCN_VTACH,    ALM_VTACH,    9.0 },
        { SCN_VFIB,     ALM_VFIB,    12.0 },
        { SCN_LEADOFF,  ALM_LEADOFF,  2.0 },
        { SCN_BRADY,    ALM_BRADY,   20.0 },
        { SCN_TACHY,    ALM_TACHY,   15.0 },
        { SCN_DESAT,    ALM_SPO2_LOW, 30.0 },
    };
    for (size_t c = 0; c < ARRAY_LEN(cases); c++) {
        int hits = 0;
        double worst = 0.0;
        for (int p = 0; p < 10; p++) {
            sim_t s;
            sim_init(&s, 1300 + p);
            sim_run(&s, 10.0, 10.0);
            ecgmodel_set_scenario(&s.m, (scenario_t)cases[c].scn);
            sim_run(&s, 30.0, 10.0);
            if (s.raised[cases[c].alarm]) {
                hits++;
                if (s.raised_at[cases[c].alarm] > worst) worst = s.raised_at[cases[c].alarm];
            }
        }
        printf("  alarm %-10s raised %2d/10, worst latency %.1f s\n", alarm_code(cases[c].alarm), hits, worst);
        CHECK(hits == 10, "%s raised for %d/10 patients", alarm_code(cases[c].alarm), hits);
        CHECK(worst <= cases[c].max_latency_s, "%s latency %.1f s", alarm_code(cases[c].alarm), worst);
    }

    /* a minute of normal rhythm must not raise anything */
    int false_alarms = 0;
    for (int p = 0; p < 10; p++) {
        sim_t s;
        sim_init(&s, 2000 + p);
        sim_run(&s, 60.0, 0.0);
        for (int a = 0; a < ALM_COUNT; a++) if (s.raised[a]) false_alarms++;
    }
    CHECK(false_alarms == 0, "%d false alarms in 10 minutes of normal rhythm", false_alarms);

    /* technical alarm is immediate; the AI can only ever produce a low-priority advisory */
    alarms_t a;
    alarms_init(&a);
    alarm_inputs_t in = { 70, 0.5f, 40, 0.02f, 0, 98, false, true, -1, 0 };
    alarm_event_t ev[ALM_COUNT];
    int n = alarms_eval(&a, &in, 1000, ev, ALM_COUNT);
    CHECK(n == 1 && ev[0].id == ALM_SENSOR_FAIL && a.active[ALM_SENSOR_FAIL], "sensor failure raised at once");
    alarms_init(&a);
    alarm_inputs_t ai = { 72, 0.5f, 40, 0.02f, 0, 98, false, false, AI_CLASS_AFIB, 0.99f };
    for (uint64_t t = 0; t <= 20000; t += 10) alarms_eval(&a, &ai, t, NULL, 0);
    int top;
    alarm_pri_t pri = alarms_top(&a, &top);
    CHECK(a.active[ALM_AI_ADVISORY] && pri == APRI_LOW, "AI advisory is low priority (got %d)", pri);
}

static void test_features_and_model(void)
{
    static feat_work_t w;
    static float buf[SYS_AI_PREROLL + SYS_AI_WINDOW];
    float f_nsr[FEAT_COUNT], f_af[FEAT_COUNT], f_vt[FEAT_COUNT];
    int scn[3] = { SCN_NORMAL, SCN_AFIB, SCN_VTACH };
    float *dst[3] = { f_nsr, f_af, f_vt };
    for (int k = 0; k < 3; k++) {
        ecgmodel_t m;
        ecgmodel_init(&m, 4242, scn[k]);
        for (int i = 0; i < 3 * SYS_FS_HZ; i++) { ecg_sample_t s; ecgmodel_step(&m, &s); }
        for (int i = 0; i < SYS_AI_PREROLL + SYS_AI_WINDOW; i++) { ecg_sample_t s; ecgmodel_step(&m, &s); buf[i] = s.ecg_mv; }
        features_extract(&w, buf, SYS_AI_PREROLL + SYS_AI_WINDOW, SYS_AI_PREROLL, SYS_FS_HZ, dst[k]);
    }
    bool finite = true;
    for (int i = 0; i < FEAT_COUNT; i++)
        if (!isfinite(f_nsr[i]) || !isfinite(f_af[i]) || !isfinite(f_vt[i])) finite = false;
    CHECK(finite, "features must be finite");
    CHECK(f_af[4] > 2.0f * f_nsr[4], "AFib RR irregularity %.3f vs NSR %.3f", f_af[4], f_nsr[4]);
    CHECK(f_vt[22] > 1.5f * f_nsr[22], "VT width %.0f vs NSR %.0f", f_vt[22], f_nsr[22]);
    CHECK(f_nsr[29] > f_af[29], "P-wave consistency NSR %.2f vs AFib %.2f", f_nsr[29], f_af[29]);
    CHECK(MLP_PARAMS == 2390, "parameter count %d", MLP_PARAMS);

    float p[MLP_OUT], sum = 0.0f;
    mlp_forward(&g_systole_model, f_nsr, p);
    for (int k = 0; k < MLP_OUT; k++) sum += p[k];
    CHECK(fabsf(sum - 1.0f) < 1e-4f, "softmax sums to %.5f", sum);

    if (!g_systole_model.trained) {
        printf("  model: placeholder weights (run `make model`), accuracy test skipped\n");
        return;
    }
    /* fresh patients the model never saw (training uses seeds >= 100000) */
    static const struct { int scn, label; } runs[] = {
        { SCN_NORMAL, AI_NSR }, { SCN_AFIB, AI_AFIB }, { SCN_VTACH, AI_VT },
        { SCN_BRADY, AI_BRADY }, { SCN_TACHY, AI_TACHY }, { SCN_ARTIFACT, AI_ARTIFACT },
    };
    int correct = 0, total = 0;
    for (int pt = 0; pt < 15; pt++) {
        for (size_t r = 0; r < ARRAY_LEN(runs); r++) {
            ecgmodel_t m;
            ecgmodel_init(&m, 31000 + pt, runs[r].scn);
            for (int i = 0; i < 5 * SYS_FS_HZ; i++) { ecg_sample_t s; ecgmodel_step(&m, &s); }
            for (int i = 0; i < SYS_AI_PREROLL + SYS_AI_WINDOW; i++) { ecg_sample_t s; ecgmodel_step(&m, &s); buf[i] = s.ecg_mv; }
            float f[FEAT_COUNT];
            features_extract(&w, buf, SYS_AI_PREROLL + SYS_AI_WINDOW, SYS_AI_PREROLL, SYS_FS_HZ, f);
            mlp_forward(&g_systole_model, f, p);
            if (mlp_argmax(p, MLP_OUT) == runs[r].label) correct++;
            total++;
        }
    }
    double acc = (double)correct / total;
    printf("  model %s: %.1f %% on %d unseen windows\n", g_systole_model.version, acc * 100.0, total);
    CHECK(acc >= 0.85, "model accuracy %.1f %%", acc * 100.0);
}

int main(void)
{
    printf("systole core tests\n");
    test_rng();
    test_rtstats();
    test_seqlock();
    test_scenario_names();
    test_detector_accuracy();
    test_heart_rate();
    test_alarms();
    test_features_and_model();
    printf("%d checks passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
