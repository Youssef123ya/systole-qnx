/*
 * Systole - rtstats.c
 */
#include "systole/rtstats.h"

#include <string.h>

int rtstats_bucket(uint32_t us)
{
    if (us < 64) return (int)(us >> 2);                     /* 16 linear buckets */
    int e = 31 - __builtin_clz(us);                          /* e >= 6           */
    int m = (int)((us >> (e - 2)) & 3u);                     /* 2 mantissa bits  */
    int b = 16 + (e - 6) * 4 + m;
    return b < RT_HIST_BUCKETS ? b : RT_HIST_BUCKETS - 1;
}

uint32_t rtstats_bucket_upper(int b)
{
    if (b < 16) return (uint32_t)(b + 1) * 4u - 1u;
    int e = 6 + (b - 16) / 4;
    int m = (b - 16) % 4;
    uint64_t lo = ((uint64_t)(4 + m)) << (e - 2);
    uint64_t hi = lo + (1ull << (e - 2)) - 1ull;
    return hi > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)hi;
}

void rtstats_init(rtstats_t *s, uint32_t deadline_us)
{
    memset(s, 0, sizeof *s);
    s->min_us = 0xFFFFFFFFu;
    s->deadline_us = deadline_us;
}

void rtstats_add(rtstats_t *s, uint32_t us)
{
    s->n++;
    s->sum_us += us;
    s->last_us = us;
    if (us < s->min_us) s->min_us = us;
    if (us > s->max_us) s->max_us = us;
    if (s->deadline_us && us > s->deadline_us) s->over_deadline++;
    s->hist[rtstats_bucket(us)]++;
}

double rtstats_mean(const rtstats_t *s)
{
    return s->n ? s->sum_us / (double)s->n : 0.0;
}

uint32_t rtstats_pct(const rtstats_t *s, double pct)
{
    if (!s->n) return 0;
    uint64_t target = (uint64_t)((double)s->n * pct / 100.0);
    if (target >= s->n) target = s->n - 1;
    uint64_t acc = 0;
    for (int b = 0; b < RT_HIST_BUCKETS; b++) {
        acc += s->hist[b];
        if (acc > target) {
            uint32_t up = rtstats_bucket_upper(b);
            return up > s->max_us ? s->max_us : up;
        }
    }
    return s->max_us;
}
