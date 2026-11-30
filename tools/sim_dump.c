/*
 * Systole - sim_dump: write a synthetic patient recording as CSV (for plots and debugging).
 *
 *   sim_dump <seed> <scenario[,scenario...]> <seconds-per-scenario> > recording.csv
 *   e.g. sim_dump 42 normal,afib,vtach 10
 */
#include "systole/ecgmodel.h"
#include "systole/qrs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv)
{
    if (argc < 4) {
        fprintf(stderr, "usage: %s <seed> <scenario[,scenario...]> <seconds-per-scenario>\n", argv[0]);
        return 2;
    }
    uint64_t seed = strtoull(argv[1], NULL, 10);
    int secs = atoi(argv[3]);
    char list[256];
    sys_strlcpy(list, argv[2], sizeof list);

    ecgmodel_t m;
    qrs_t q;
    ecgmodel_init(&m, seed, SCN_NORMAL);
    qrs_init(&q, SYS_FS_HZ);
    printf("idx,t,scenario,ecg_mv,pleth,spo2,truth_r,detected_r\n");

    char *save = NULL;
    for (char *tok = strtok_r(list, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
        int scn = scenario_from_name(tok);
        if (scn < 0) { fprintf(stderr, "unknown scenario '%s'\n", tok); return 2; }
        ecgmodel_set_scenario(&m, (scenario_t)scn);
        for (int i = 0; i < secs * SYS_FS_HZ; i++) {
            ecg_sample_t s;
            qrs_beat_t b;
            ecgmodel_step(&m, &s);
            int det = qrs_push(&q, s.ecg_mv, s.idx, &b);
            printf("%u,%.3f,%s,%.4f,%.4f,%u,%d,%d\n", s.idx, s.idx / (double)SYS_FS_HZ, scenario_name(scn),
                   s.ecg_mv, s.pleth, s.spo2, (s.flags & ECG_F_TRUTH_R) ? 1 : 0, det ? (int)b.r_idx : -1);
        }
    }
    return 0;
}
