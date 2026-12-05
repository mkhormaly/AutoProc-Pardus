/* log.h - Basit gunluk arayuzu. (Rol A bu modulu genisletebilir.) */
#ifndef LOG_H
#define LOG_H

#include <syslog.h>

#define LOG_OUT_SYSLOG 1
#define LOG_OUT_STDERR 2

void log_init(const char *ident, int outputs);
void log_msg(int prio, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void log_close(void);

#endif
