/*
 * proc_info.h - Observer (A) ile Controller (B) arasindaki ORTAK ARAYUZ.
 *
 * Asagidaki alanlar Controller icin zorunludur. Observer yapiya yeni alan
 * ekleyebilir (cpu_percent, rss_kb ...) ama mevcut alanlari degistirmemelidir.
 */
#ifndef PROC_INFO_H
#define PROC_INFO_H

#include <sys/types.h>

typedef struct {
    pid_t pid;
    pid_t ppid;

    char state;
    char comm[64];

    uid_t uid;

    unsigned long long starttime;
    unsigned long long utime;
    unsigned long long stime;

    double cpu_percent;
    unsigned long rss_kb;
} proc_info;

/* Observer'in surecin neden sorunlu oldugunu bildirme nedeni */
typedef enum {
    REASON_ZOMBIE = 1,
    REASON_CPU,
    REASON_MEM,
    REASON_HUNG                   /* uzun sure D durumunda */
} reason_t;

static inline const char *reason_str(reason_t r)
{
    switch (r) {
    case REASON_ZOMBIE: return "zombie";
    case REASON_CPU:    return "cpu";
    case REASON_MEM:    return "memory";
    case REASON_HUNG:   return "hung(D)";
    }
    return "unknown";
}

#endif
