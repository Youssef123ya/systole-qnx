/*
 * Systole - common.c: clocks, deterministic PRNG, seqlock copy, string helpers.
 */
#include "systole/common.h"

#include <math.h>
#include <time.h>

uint64_t sys_now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

uint64_t sys_wall_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (uint64_t)ts.tv_sec * 1000ull + (uint64_t)ts.tv_nsec / 1000000ull;
}

void rng_seed(sys_rng_t *r, uint64_t seed)
{
    r->s = seed ^ 0x9E3779B97F4A7C15ull;
    (void)rng_u64(r);
}

uint64_t rng_u64(sys_rng_t *r)
{
    uint64_t z = (r->s += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

double rng_uniform(sys_rng_t *r)
{
    return (double)(rng_u64(r) >> 11) * (1.0 / 9007199254740992.0);
}

double rng_range(sys_rng_t *r, double lo, double hi)
{
    return lo + (hi - lo) * rng_uniform(r);
}

double rng_normal(sys_rng_t *r)
{
    /* Box-Muller; the second value is discarded to keep the stream simple and reproducible */
    double u1 = rng_uniform(r);
    double u2 = rng_uniform(r);
    if (u1 < 1e-300) u1 = 1e-300;
    return sqrt(-2.0 * log(u1)) * cos(6.283185307179586 * u2);
}

bool seq_copy(void *dst, const volatile void *src, size_t n, const volatile uint32_t *seq)
{
    for (int attempt = 0; attempt < 64; attempt++) {
        uint32_t s0 = __atomic_load_n(seq, __ATOMIC_ACQUIRE);
        if (s0 & 1u) continue;                      /* writer active */
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        memcpy(dst, (const void *)src, n);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (__atomic_load_n(seq, __ATOMIC_ACQUIRE) == s0) return true;
    }
    return false;
}

size_t sys_strlcpy(char *dst, const char *src, size_t size)
{
    size_t len = strlen(src);
    if (size) {
        size_t n = len >= size ? size - 1 : len;
        memcpy(dst, src, n);
        dst[n] = '\0';
    }
    return len;
}

const char *sys_basename(const char *path)
{
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}
