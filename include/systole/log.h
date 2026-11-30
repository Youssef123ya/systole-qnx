/*
 * Systole - log.h: logging to the QNX system logger (slog2), mirrored to stderr when verbose.
 * Read the logs on the target with:  slog2info -b systole
 */
#ifndef SYSTOLE_LOG_H
#define SYSTOLE_LOG_H

void log_init(const char *component, int verbose);
void log_info(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void log_warn(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void log_err(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#endif
