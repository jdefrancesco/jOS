#ifndef SAFE_C_H
#define SAFE_C_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <errno.h>
#include <stdbool.h>
#include <sys/types.h>

#ifndef SAFE_C_POISON_VALUE
    #define SAFE_C_POISON_VALUE 0xDEADBEEF
#endif

#ifndef SAFE_C_ENABLE_POISON
    #define SAFE_C_ENABLE_POISON 1
#endif

#ifndef SAFE_C_ABORT_ON_ERROR
    #define SAFE_C_ABORT_ON_ERROR 0
#endif

#ifndef SAFE_C_ENABLE_LOGGING
    #define SAFE_C_ENABLE_LOGGING 1
#endif

#ifndef SAFE_C_ENABLE_COLOR
    #define SAFE_C_ENABLE_COLOR 1
#endif

#ifndef SAFE_C_MAX_STR
    #define SAFE_C_MAX_STR (1UL << 20)
#endif

#if SAFE_C_ENABLE_POISON
    #define SAFE_C_POISON_PTR ((void *)(uintptr_t)(SAFE_C_POISON_VALUE))
#endif

#if defined(__GNUC__) || defined(__clang__)
    #define SAFE_C_PRINTF_ATTR(fmt_idx, va_idx) __attribute__((format(printf, fmt_idx, va_idx)))
#else
    #define SAFE_C_PRINTF_ATTR(fmt_idx, va_idx)
#endif

#if SAFE_C_ENABLE_COLOR
    #define SAFE_C_COLOR_RED    "\033[31m"
    #define SAFE_C_COLOR_YELLOW "\033[33m"
    #define SAFE_C_COLOR_GREEN  "\033[32m"
    #define SAFE_C_COLOR_BLUE   "\033[34m"
    #define SAFE_C_COLOR_RESET  "\033[0m"
#else
    #define SAFE_C_COLOR_RED    ""
    #define SAFE_C_COLOR_YELLOW ""
    #define SAFE_C_COLOR_GREEN  ""
    #define SAFE_C_COLOR_BLUE   ""
    #define SAFE_C_COLOR_RESET  ""
#endif

/*
 * Forward-declared with the printf format attribute so both GCC and Clang
 * apply format-string/argument-type checking at every call site (GCC,
 * unlike Clang, rejects the attribute when it is attached directly to a
 * function definition, so it must appear on a separate prototype).
 */
static inline void slog_impl(const char *level, const char *color, const char *fmt, va_list ap) SAFE_C_PRINTF_ATTR(3, 0);
static inline void slog_error(const char *fmt, ...) SAFE_C_PRINTF_ATTR(1, 2);
static inline void slog_warn(const char *fmt, ...) SAFE_C_PRINTF_ATTR(1, 2);
static inline void slog_info(const char *fmt, ...) SAFE_C_PRINTF_ATTR(1, 2);
static inline void slog_debug(const char *fmt, ...) SAFE_C_PRINTF_ATTR(1, 2);
static inline void safe_c_log_impl(const char *level, const char *color, const char *fmt, va_list ap) SAFE_C_PRINTF_ATTR(3, 0);
static inline void safe_c_log_error(const char *fmt, ...) SAFE_C_PRINTF_ATTR(1, 2);
static inline void safe_c_log_warn(const char *fmt, ...) SAFE_C_PRINTF_ATTR(1, 2);
static inline void safe_c_log_info(const char *fmt, ...) SAFE_C_PRINTF_ATTR(1, 2);
static inline void safe_c_log_debug(const char *fmt, ...) SAFE_C_PRINTF_ATTR(1, 2);

static inline void
slog_impl(const char *level, const char *color, const char *fmt, va_list ap)
{
#if SAFE_C_ENABLE_LOGGING
    fprintf(stderr, "%s[safe_c][%s] ", color, level);
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "%s\n", SAFE_C_COLOR_RESET);
#else
    (void)level; (void)color; (void)fmt; (void)ap;
#endif
}

static inline void
slog_error(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    slog_impl("ERROR", SAFE_C_COLOR_RED, fmt, ap);
    va_end(ap);
}

static inline void
slog_warn(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    slog_impl("WARN", SAFE_C_COLOR_YELLOW, fmt, ap);
    va_end(ap);
}

static inline void
slog_info(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    slog_impl("INFO", SAFE_C_COLOR_GREEN, fmt, ap);
    va_end(ap);
}

static inline void
slog_debug(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    slog_impl("DEBUG", SAFE_C_COLOR_BLUE, fmt, ap);
    va_end(ap);
}

static inline void
safe_c_log_impl(const char *level, const char *color, const char *fmt, va_list ap)
{
    slog_impl(level, color, fmt, ap);
}

static inline void
safe_c_log_error(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    slog_impl("ERROR", SAFE_C_COLOR_RED, fmt, ap);
    va_end(ap);
}

static inline void
safe_c_log_warn(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    slog_impl("WARN", SAFE_C_COLOR_YELLOW, fmt, ap);
    va_end(ap);
}

static inline void
safe_c_log_info(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    slog_impl("INFO", SAFE_C_COLOR_GREEN, fmt, ap);
    va_end(ap);
}

static inline void
safe_c_log_debug(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    slog_impl("DEBUG", SAFE_C_COLOR_BLUE, fmt, ap);
    va_end(ap);
}

#define SLOG_ERROR(...) slog_error(__VA_ARGS__)
#define SLOG_WARN(...)  slog_warn(__VA_ARGS__)
#define SLOG_INFO(...)  slog_info(__VA_ARGS__)
#define SLOG_DEBUG(...) slog_debug(__VA_ARGS__)

#define SAFE_C_LOG_ERROR(...) SLOG_ERROR(__VA_ARGS__)
#define SAFE_C_LOG_WARN(...)  SLOG_WARN(__VA_ARGS__)
#define SAFE_C_LOG_INFO(...)  SLOG_INFO(__VA_ARGS__)
#define SAFE_C_LOG_DEBUG(...) SLOG_DEBUG(__VA_ARGS__)


#endif
