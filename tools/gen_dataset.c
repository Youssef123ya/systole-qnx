/*
 * Systole - gen_dataset: training data for the rhythm classifier.
 *
 * Every row comes from the exact C code that runs on QNX: the patient model (ecgmodel.c), the QRS
 * detector (qrs.c) and the feature extractor (features.c). Each synthetic patient is simulated in
 * every rhythm; windows are 2 s detector warm-up + 8 s analysed, taken every 3 s.
 *
 *   gen_dataset [patients] [first_seed] > dataset.csv
 */
#include "systole/ecgmodel.h"
#include "systole/features.h"
#include "systole/mlp.h"

#include <stdio.h>
#include <stdlib.h>

static const struct { int scenario; int label; } k_runs[] = {
    { SCN_NORMAL, AI_NSR }, { SCN_DESAT, AI_NSR }, { SCN_AFIB, AI_AFIB }, { SCN_VTACH, AI_VT },
    { SCN_BRADY, AI_BRADY }, { SCN_TACHY, AI_TACHY }, { SCN_ARTIFACT, AI_ARTIFACT },
};

#define RUN_SECONDS 44
#define WIN_TOTAL   (SYS_AI_PREROLL + SYS_AI_WINDOW)

int main(int argc, char **argv)
{
    int patients = argc > 1 ? atoi(argv[1]) : 400;
    long first_seed = argc > 2 ? atol(argv[2]) : 100000;
    static feat_work_t work;
    static float ecg[RUN_SECONDS * SYS_FS_HZ];

    printf("patient,label,scenario");
    for (int i = 0; i < FEAT_COUNT; i++) printf(",%s", feature_name(i));
    printf("\n");

    long rows = 0;
    for (int p = 0; p < patients; p++) {
        for (size_t r = 0; r < ARRAY_LEN(k_runs); r++) {
            ecgmodel_t m;
            ecgmodel_init(&m, (uint64_t)(first_seed + p), (scenario_t)k_runs[r].scenario);
            int n = RUN_SECONDS * SYS_FS_HZ;
            for (int i = 0; i < n; i++) {
                ecg_sample_t s;
                ecgmodel_step(&m, &s);
                ecg[i] = s.ecg_mv;
            }
            for (int end = 4 * SYS_FS_HZ + WIN_TOTAL; end <= n; end += 3 * SYS_FS_HZ) {
                float f[FEAT_COUNT];
                features_extract(&work, ecg + end - WIN_TOTAL, WIN_TOTAL, SYS_AI_PREROLL, SYS_FS_HZ, f);
                printf("%ld,%d,%s", first_seed + p, k_runs[r].label, scenario_name(k_runs[r].scenario));
                for (int i = 0; i < FEAT_COUNT; i++) printf(",%.6g", f[i]);
                printf("\n");
                rows++;
            }
        }
        if ((p + 1) % 50 == 0) fprintf(stderr, "gen_dataset: %d/%d patients, %ld rows\n", p + 1, patients, rows);
    }
    fprintf(stderr, "gen_dataset: done, %ld rows\n", rows);
    return 0;
}
