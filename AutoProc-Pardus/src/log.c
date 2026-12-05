#include "log.h"
#include <stdarg.h>
#include <stdio.h>
#include <time.h>

static int g_outputs = LOG_OUT_STDERR;
static const char *g_ident = "autoproc";

void log_init(const char *ident, int outputs)
{
    if (ident) g_ident = ident;
    g_outputs = outputs;
    if (outputs & LOG_OUT_SYSLOG)
        openlog(g_ident, LOG_PID, LOG_DAEMON);
}

void log_msg(int prio, const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);

    if (g_outputs & LOG_OUT_SYSLOG)
        syslog(prio, "%s", buf);
    if (g_outputs & LOG_OUT_STDERR) {
        time_t now = time(NULL);
        struct tm tm;
        char ts[32];
        localtime_r(&now, &tm);
        strftime(ts, sizeof ts, "%H:%M:%S", &tm);
        fprintf(stderr, "%s [%s] %s\n", ts, g_ident, buf);
    }
}

void log_close(void)
{
    if (g_outputs & LOG_OUT_SYSLOG)
        closelog();
}
