/*
 * Systole - log.c: slog2 logging (see log.h).
 */
#include "systole/log.h"
#include "systole/common.h"

#include <stdarg.h>
#include <stdio.h>
#include <sys/slog2.h>

static slog2_buffer_t g_buf;
static int g_slog_ok;
static int g_verbose;
static char g_name[24] = "systole";

void log_init(const char *component, int verbose)
{
    sys_strlcpy(g_name, component, sizeof g_name);
    g_verbose = verbose;
    slog2_buffer_set_config_t cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.num_buffers = 1;
    cfg.buffer_set_name = g_name;
    cfg.verbosity_level = SLOG2_INFO;
    cfg.buffer_config[0].buffer_name = "systole";
    cfg.buffer_config[0].num_pages = 4;
    g_slog_ok = slog2_register(&cfg, &g_buf, 0) == 0;
}

static void log_v(int sev, const char *lvl, const char *fmt, va_list ap)
{
    char msg[256];
    vsnprintf(msg, sizeof msg, fmt, ap);
    if (g_slog_ok) slog2c(g_buf, 0, (uint8_t)sev, msg);
    if (g_verbose || !g_slog_ok) fprintf(stderr, "[%s] %s: %s\n", g_name, lvl, msg);
}

void log_info(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    log_v(SLOG2_INFO, "info", fmt, ap);
    va_end(ap);
}

void log_warn(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    log_v(SLOG2_WARNING, "warn", fmt, ap);
    va_end(ap);
}

void log_err(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    log_v(SLOG2_ERROR, "error", fmt, ap);
    va_end(ap);
}
