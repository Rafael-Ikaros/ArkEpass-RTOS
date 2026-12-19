/**
 * Copyright (c) 2020 rxi
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the MIT license. See `log.c` for details.
 */

#ifndef LOG_H
#define LOG_H

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

#define LOG_VERSION "0.1.0"
#define LOG_USE_COLOR

typedef struct {
  va_list ap;
  const char *fmt;
  const char *file;
  struct tm *time;
  void *udata;
  int line;
  int level;
} log_Event;

typedef void (*log_LogFn)(log_Event *ev);
typedef void (*log_LockFn)(bool lock, void *udata);

enum { LOG_TRACE, LOG_DEBUG, LOG_INFO, LOG_WARN, LOG_ERROR, LOG_FATAL };

#ifdef APP_RELEASE
  #define log_trace(...) do {} while(0)
  #define log_debug(...) do {} while(0)
#else
  #define log_trace(...) log_log(LOG_TRACE, __FILE__, __LINE__, __VA_ARGS__)
  #define log_debug(...) log_log(LOG_DEBUG, __FILE__, __LINE__, __VA_ARGS__)
#endif

#define log_info(...) log_log(LOG_INFO, __FILE__, __LINE__, __VA_ARGS__)
#define log_warn(...) log_log(LOG_WARN, __FILE__, __LINE__, __VA_ARGS__)
#define log_error(...) log_log(LOG_ERROR, __FILE__, __LINE__, __VA_ARGS__)
#define log_fatal(...) log_log(LOG_FATAL, __FILE__, __LINE__, __VA_ARGS__)

/*
 * 限频日志：同一个调用点在 win_us 时间窗内最多打印一条，窗口里被压掉的条数
 * 会附在下一条后面(所以信息量不降反升 —— 现在连"丢了多少"都不知道)。
 *
 * 为什么必须限频：设备的 journald 是按**服务单元**限速的
 * (journald.conf(5): "This rate limiting is applied per-service")，配置为
 * RateLimitBurst / RateLimitIntervalSec。一个 50Hz 的调用点(比如 overlay
 * worker 每 20ms 一次的丢帧告警)一秒钟就能把整个 drm-arch-app.service 的
 * 配额打满，**之后窗口内本服务所有日志一律被丢弃** —— 真机上就是这样把
 * "vdec: coded=..."、"vdec rebuild: ..." 这些关键诊断一起饿死的，
 * journalctl 里只剩 49 条 "Suppressed N messages from drm-arch-app.service"。
 *
 * 每个调用点有自己独立的 static 计数(靠宏展开处的局部 static 实现)，互不干扰。
 * 非线程安全，但这里的竞争最坏只会让某个窗口多打/少打一条，无实际后果。
 */
#define log_throttled(level, win_us, ...)                                     \
  do {                                                                        \
    static uint64_t _lt_win_start;                                            \
    static unsigned int _lt_suppressed;                                       \
    uint64_t _lt_now = log_now_us();                                          \
    if (_lt_win_start == 0 || _lt_now - _lt_win_start >= (uint64_t)(win_us)) { \
      unsigned int _lt_n = _lt_suppressed;                                    \
      _lt_win_start = _lt_now;                                                \
      _lt_suppressed = 0;                                                     \
      log_log(level, __FILE__, __LINE__, __VA_ARGS__);                        \
      if (_lt_n != 0) {                                                       \
        log_log(level, __FILE__, __LINE__,                                    \
                "  (+%u condensed in the last %llums)", _lt_n,                \
                (unsigned long long)((win_us) / 1000));                       \
      }                                                                       \
    } else {                                                                  \
      _lt_suppressed++;                                                       \
    }                                                                         \
  } while (0)

#define log_warn_throttled(win_us, ...) \
  log_throttled(LOG_WARN, win_us, __VA_ARGS__)

/* 常用窗口：1 秒。50Hz 的调用点降到 1Hz，降 50 倍。 */
#define LOG_THROTTLE_1S 1000000ULL

/* 单调时钟微秒，供 log_throttled 用(不受系统时间跳变影响) */
uint64_t log_now_us(void);

const char *log_level_string(int level);
void log_set_lock(log_LockFn fn, void *udata);
void log_set_level_c(int level);
void log_set_quiet(bool enable);
int log_add_callback(log_LogFn fn, void *udata, int level);
int log_add_fp(FILE *fp, int level);

void log_log(int level, const char *file, int line, const char *fmt, ...);
void log_boot_console(const char *stage);
void log_boot_mark(const char *stage);
void log_boot_markf(const char *fmt, ...);

#endif
