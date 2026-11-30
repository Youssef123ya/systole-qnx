/*
 * Systole - board.c: shared-memory status board (see board.h).
 */
#include "systole/board.h"
#include "systole/rt.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

const char *const g_proc_names[PROC_COUNT] = {
    "ecgsimd", "vitalsd", "shadowd", "aiclassd", "gatewayd", "loadgen",
};

const char *proc_state_name(int s)
{
    static const char *const names[] = { "stopped", "starting", "running", "frozen", "restarting", "failed" };
    return (s >= 0 && s < (int)ARRAY_LEN(names)) ? names[s] : "?";
}

board_t *board_create(void)
{
    shm_unlink(BOARD_SHM_NAME);
    int fd = shm_open(BOARD_SHM_NAME, O_RDWR | O_CREAT, 0666);
    if (fd == -1) return NULL;
    if (ftruncate(fd, (off_t)sizeof(board_t)) == -1) { close(fd); return NULL; }
    board_t *b = mmap(NULL, sizeof(board_t), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (b == MAP_FAILED) return NULL;

    memset(b, 0, sizeof *b);
    b->version = BOARD_VERSION;
    b->boot_ns = sys_now_ns();
    b->boot_wall_ms = sys_wall_ms();
    b->ncpu = (uint32_t)rt_cpu_count();
    gethostname(b->node, sizeof b->node - 1);
    b->wave.cap = WAVE_CAP;
    b->vitals.top_alarm = -1;
    b->shadow.top_alarm = -1;
    b->ai.top_class = -1;
    for (int i = 0; i < PROC_COUNT; i++) sys_strlcpy(b->proc[i].name, g_proc_names[i], sizeof b->proc[i].name);
    rtstats_init(&b->sensor.period, 6000);
    __atomic_store_n(&b->magic, BOARD_MAGIC, __ATOMIC_RELEASE);
    return b;
}

board_t *board_open(int wait_ms)
{
    uint64_t deadline = sys_now_ns() + (uint64_t)wait_ms * 1000000ull;
    for (;;) {
        int fd = shm_open(BOARD_SHM_NAME, O_RDWR, 0);
        if (fd != -1) {
            struct stat st;
            if (fstat(fd, &st) == 0 && (size_t)st.st_size >= sizeof(board_t)) {
                board_t *b = mmap(NULL, sizeof(board_t), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
                close(fd);
                if (b != MAP_FAILED) {
                    if (__atomic_load_n(&b->magic, __ATOMIC_ACQUIRE) == BOARD_MAGIC && b->version == BOARD_VERSION)
                        return b;
                    munmap(b, sizeof(board_t));
                }
            } else {
                close(fd);
            }
        }
        if (sys_now_ns() > deadline) return NULL;
        usleep(50000);
    }
}

void board_heartbeat(board_t *b, proc_id_t id)
{
    b->proc[id].hb_ns = sys_now_ns();
    __atomic_add_fetch(&b->proc[id].heartbeat, 1u, __ATOMIC_RELEASE);
}

void board_event(board_t *b, int level, const char *src, const char *fmt, ...)
{
    uint32_t i = __atomic_fetch_add(&b->events.head, 1u, __ATOMIC_ACQ_REL);
    event_rec_t *e = &b->events.e[i % EVENT_CAP];
    __atomic_store_n(&e->seq, 2u * i + 1u, __ATOMIC_RELEASE);          /* odd: being written */
    e->level = (uint8_t)level;
    e->wall_ms = sys_wall_ms();
    e->t_ns = sys_now_ns();
    sys_strlcpy(e->src, src, sizeof e->src);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(e->text, sizeof e->text, fmt, ap);
    va_end(ap);
    __atomic_store_n(&e->seq, 2u * i + 2u, __ATOMIC_RELEASE);          /* even: valid */
}

int board_events_read(board_t *b, uint32_t *cursor, event_rec_t *out, int n)
{
    uint32_t head = __atomic_load_n(&b->events.head, __ATOMIC_ACQUIRE);
    if (head - *cursor > EVENT_CAP) *cursor = head - EVENT_CAP;
    int k = 0;
    while (*cursor != head && k < n) {
        event_rec_t *e = &b->events.e[*cursor % EVENT_CAP];
        uint32_t want = 2u * *cursor + 2u;
        uint32_t s = __atomic_load_n(&e->seq, __ATOMIC_ACQUIRE);
        if (s != want) {
            /* still being written: wait, unless newer events exist (the writer may have died) */
            if (head - *cursor > 8) { (*cursor)++; continue; }
            break;
        }
        memcpy(&out[k], (const void *)e, sizeof *e);
        if (__atomic_load_n(&e->seq, __ATOMIC_ACQUIRE) != s) break;
        k++;
        (*cursor)++;
    }
    return k;
}
