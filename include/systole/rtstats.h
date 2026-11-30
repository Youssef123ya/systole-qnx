/*
 * Systole - rtstats.h: allocation-free latency statistics with a log-scale histogram.
 * Used for loop jitter, execution time, data lag, AI inference time and restart latency.
 */
#ifndef SYSTOLE_RTSTATS_H
#define SYSTOLE_RTSTATS_H

#include <stdint.h>

#define RT_HIST_BUCKETS 96   /* 0..64 us in 4 us steps, then 4 buckets per power of two up to ~67 s */

typedef struct {
    uint64_t n;
    double   sum_us;
    uint32_t min_us;
    uint32_t max_us;
    uint32_t last_us;
    uint32_t over_deadline;           /* samples above the deadline set below          */
    uint32_t deadline_us;             /* 0 = no deadline tracking                       */
    uint32_t hist[RT_HIST_BUCKETS];
} rtstats_t;

void     rtstats_init(rtstats_t *s, uint32_t deadline_us);
void     rtstats_add(rtstats_t *s, uint32_t us);
double   rtstats_mean(const rtstats_t *s);
uint32_t rtstats_pct(const rtstats_t *s, double pct);   /* upper bound of the bucket holding pct */

int      rtstats_bucket(uint32_t us);
uint32_t rtstats_bucket_upper(int bucket);

#endif
