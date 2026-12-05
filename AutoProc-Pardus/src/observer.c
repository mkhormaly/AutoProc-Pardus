
#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <unistd.h>
#include <ctype.h>
#include <time.h>
#include <sys/types.h>
#include <syslog.h>

#include "proc_info.h"
#include "controller.h"
#include "daemon.h"
#include "log.h"

#define MAX_HISTORY 8192

#define HIGH_CPU_THRESHOLD 80.0
#define HIGH_CPU_CONFIRMATION 3

#define D_STATE_CONFIRMATION 3
#define SCAN_INTERVAL 5
#define MISSING_SCAN_CONFIRMATION 2

typedef struct {
    int pid;
    unsigned long long start_time;

    unsigned long long total_cpu_ticks;
    double cpu_percent;
    double last_seen;

    int initialized;
    int high_cpu_scans;
    int d_state_scans;

    int zombie_reported;
    int high_cpu_alerted;
    int hung_alerted;

    int seen_this_scan;
    int missing_scans;

    char name[64];
} process_history;

static process_history history[MAX_HISTORY];

static long clock_ticks;

/* --------------------------------------------------
   TIME
-------------------------------------------------- */

static double get_time_seconds(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0.0;
    }

    return (double)ts.tv_sec + (double)ts.tv_nsec / 1000000000.0;
}

/* --------------------------------------------------
   PROCESS INFORMATION
-------------------------------------------------- */

static int read_process_status(pid_t pid, proc_info *info)
{
    char path[128];
    char line[512];

    snprintf(path, sizeof(path), "/proc/%d/status", pid);

    FILE *file = fopen(path, "r");

    if (file == NULL) {
        return -1;
    }

    memset(info, 0, sizeof(*info));
    info->pid = pid;

    while (fgets(line, sizeof(line), file) != NULL) {

        if (strncmp(line, "Name:", 5) == 0) {
            sscanf(line + 5, "%63s", info->comm);
        }

        else if (strncmp(line, "Pid:", 4) == 0) {
            sscanf(line + 4, "%d", &info->pid);
        }

        else if (strncmp(line, "PPid:", 5) == 0) {
            sscanf(line + 5, "%d", &info->ppid);
        }

        else if (strncmp(line, "State:", 6) == 0) {
            sscanf(line + 6, " %c", &info->state);
        }

        else if (strncmp(line, "VmRSS:", 6) == 0) {
            sscanf(line + 6, "%lu", &info->rss_kb);
        }

        else if (strncmp(line, "Uid:", 4) == 0) {
            unsigned int uid = 0;

            if (sscanf(line + 4, "%u", &uid) == 1) {
                info->uid = (uid_t)uid;
            }
        }
    }

    fclose(file);

    return 0;
}

/*
 * /proc/PID/stat fields:
 *
 *  3  = state
 * 14  = utime
 * 15  = stime
 * 22  = starttime
 *
 * The process name is enclosed in parentheses, so we
 * start parsing after the final closing parenthesis.
 */

static int read_process_stat(pid_t pid, proc_info *info)
{
    char path[128];
    char line[4096];

    snprintf(path, sizeof(path), "/proc/%d/stat", pid);

    FILE *file = fopen(path, "r");

    if (file == NULL) {
        return -1;
    }

    if (fgets(line, sizeof(line), file) == NULL) {
        fclose(file);
        return -1;
    }

    fclose(file);

    char *right_paren = strrchr(line, ')');

    if (right_paren == NULL) {
        return -1;
    }

    char *saveptr = NULL;
    char *token = strtok_r(right_paren + 1, " ", &saveptr);

    int field = 3;

    while (token != NULL && field <= 22) {

        switch (field) {

            case 3:
                info->state = token[0];
                break;

            case 14:
                info->utime = strtoull(token, NULL, 10);
                break;

            case 15:
                info->stime = strtoull(token, NULL, 10);
                break;

            case 22:
                info->starttime = strtoull(token, NULL, 10);
                break;
        }

        token = strtok_r(NULL, " ", &saveptr);
        field++;
    }

    if (field <= 22 || info->starttime == 0) {
        return -1;
    }

    return 0;
}

/* --------------------------------------------------
   PROCESS HISTORY
-------------------------------------------------- */

static process_history *update_history(
    const proc_info *info,
    double current_time)
{
    process_history *slot = NULL;

    unsigned long long total_ticks =
        info->utime + info->stime;

    /*
     * First, find an existing record for this exact
     * process. PID + starttime prevents PID reuse issues.
     */

    for (int i = 0; i < MAX_HISTORY; i++) {

        if (history[i].initialized &&
            history[i].pid == info->pid &&
            history[i].start_time == info->starttime) {

            slot = &history[i];
            break;
        }
    }

    /*
     * If this is a new process, allocate an empty slot.
     */

    if (slot == NULL) {

        for (int i = 0; i < MAX_HISTORY; i++) {

            if (!history[i].initialized) {
                slot = &history[i];
                break;
            }
        }

        if (slot == NULL) {
            return NULL;
        }

        memset(slot, 0, sizeof(*slot));

        slot->pid = info->pid;
        slot->start_time = info->starttime;
        slot->total_cpu_ticks = total_ticks;
        slot->last_seen = current_time;
        slot->initialized = 1;

        return slot;
    }

    /*
     * Calculate CPU percentage using the difference
     * between consecutive measurements.
     */

    double elapsed = current_time - slot->last_seen;

    if (elapsed > 0.0 &&
        total_ticks >= slot->total_cpu_ticks) {

        unsigned long long delta_ticks =
            total_ticks - slot->total_cpu_ticks;

        slot->cpu_percent =
            ((double)delta_ticks / (double)clock_ticks)
            / elapsed * 100.0;
    }

    slot->total_cpu_ticks = total_ticks;
    slot->last_seen = current_time;
    slot->missing_scans = 0;

    return slot;
}

/* --------------------------------------------------
   CONTROLLER INTEGRATION
-------------------------------------------------- */

static void report_controller_result(
    const proc_info *info,
    reason_t reason)
{
    ctl_result result = ctl_handle(info, reason);

    log_msg(
        LOG_INFO,
        "Controller: PID=%d, reason=%s, result=%s",
        info->pid,
        reason_str(reason),
        ctl_result_str(result)
    );
}

/* --------------------------------------------------
   DETECTION
-------------------------------------------------- */

static void detect_process(
    proc_info *info,
    process_history *record)
{
    info->cpu_percent = record->cpu_percent;

    /*
     * HIGH CPU DETECTION
     */

    if (record->cpu_percent >= HIGH_CPU_THRESHOLD) {

        record->high_cpu_scans++;

        if (record->high_cpu_scans >= HIGH_CPU_CONFIRMATION &&
            !record->high_cpu_alerted) {

            log_msg(
                LOG_WARNING,
                "HIGH CPU: PID=%d, Name=%s, CPU=%.2f%%",
                info->pid,
                info->comm,
                record->cpu_percent
            );

            report_controller_result(info, REASON_CPU);

            record->high_cpu_alerted = 1;
        }
    }

    else {

        record->high_cpu_scans = 0;

        if (record->high_cpu_alerted) {

            log_msg(
                LOG_INFO,
                "CPU RECOVERED: PID=%d, Name=%s",
                info->pid,
                info->comm
            );

            record->high_cpu_alerted = 0;
        }
    }

    /*
     * D-STATE / HUNG PROCESS DETECTION
     */

    if (info->state == 'D') {

        record->d_state_scans++;

        if (record->d_state_scans >= D_STATE_CONFIRMATION &&
            !record->hung_alerted) {

            log_msg(
                LOG_WARNING,
                "HUNG PROCESS: PID=%d, Name=%s",
                info->pid,
                info->comm
            );

            report_controller_result(info, REASON_HUNG);

            record->hung_alerted = 1;
        }
    }

    else {

        record->d_state_scans = 0;
        record->hung_alerted = 0;
    }

    /*
     * ZOMBIE DETECTION
     */

    if (info->state == 'Z' && !record->zombie_reported) {

        log_msg(
            LOG_WARNING,
            "ZOMBIE PROCESS: PID=%d, Name=%s, PPID=%d",
            info->pid,
            info->comm,
            info->ppid
        );

        report_controller_result(info, REASON_ZOMBIE);

        record->zombie_reported = 1;
    }
}

/* --------------------------------------------------
   TERMINATED PROCESS DETECTION
-------------------------------------------------- */

static void check_terminated_processes(void)
{
    for (int i = 0; i < MAX_HISTORY; i++) {

        process_history *record = &history[i];

        if (!record->initialized) {
            continue;
        }

        if (!record->seen_this_scan) {

            record->missing_scans++;

            if (record->missing_scans >=
                MISSING_SCAN_CONFIRMATION) {

                if (record->high_cpu_alerted) {

                    log_msg(
                        LOG_INFO,
                        "PROCESS TERMINATED: PID=%d, Name=%s",
                        record->pid,
                        record->name
                    );
                }

                record->initialized = 0;
            }
        }
    }
}

/* --------------------------------------------------
   PROCESS SCANNING
-------------------------------------------------- */

static void scan_processes(void)
{
    DIR *proc_dir = opendir("/proc");

    if (proc_dir == NULL) {
        log_msg(LOG_ERR, "Could not open /proc");
        return;
    }

    double current_time = get_time_seconds();

    for (int i = 0; i < MAX_HISTORY; i++) {
        history[i].seen_this_scan = 0;
    }

    printf("\n");
    printf("------------------------------------------------------------\n");
    printf("AutoProc-Pardus | Process Monitor\n");
    printf("------------------------------------------------------------\n");
    printf("%-7s %-20s %-6s %-6s %-10s %-12s\n",
           "PID", "NAME", "PPID", "STATE", "CPU(%)", "MEMORY(KB)");
    printf("------------------------------------------------------------\n");

    struct dirent *entry;

    while ((entry = readdir(proc_dir)) != NULL) {

        /*
         * Only numeric directory names represent PIDs.
         */

        if (!isdigit((unsigned char)entry->d_name[0])) {
            continue;
        }

        char *endptr;
        long pid_value = strtol(entry->d_name, &endptr, 10);

        if (*endptr != '\0' || pid_value <= 0 ||
            pid_value > 2147483647L) {
            continue;
        }

        pid_t pid = (pid_t)pid_value;

        proc_info info;

        if (read_process_status(pid, &info) != 0) {
            continue;
        }

        if (read_process_stat(pid, &info) != 0) {
            continue;
        }

        process_history *record =
            update_history(&info, current_time);

        if (record == NULL) {
            log_msg(LOG_ERR, "Process history table is full");
            continue;
        }

        record->seen_this_scan = 1;

        snprintf(
            record->name,
            sizeof(record->name),
            "%s",
            info.comm
        );

        detect_process(&info, record);

        printf(
            "%-7d %-20.20s %-6d %-6c %-10.2f %-12lu\n",
            info.pid,
            info.comm,
            info.ppid,
            info.state,
            record->cpu_percent,
            info.rss_kb
        );
    }

    closedir(proc_dir);

    check_terminated_processes();

    printf("------------------------------------------------------------\n");

    fflush(stdout);
}

/* --------------------------------------------------
   MAIN
-------------------------------------------------- */

int main(void)
{
    clock_ticks = sysconf(_SC_CLK_TCK);

    if (clock_ticks <= 0) {
        fprintf(stderr, "Could not determine system clock ticks.\n");
        return 1;
    }

    /*
     * Initialize logging.
     */

    log_init("autoproc", LOG_OUT_STDERR);

    /*
     * Initialize Controller in safe dry-run mode.
     */

    ctl_config config;

    ctl_config_default(&config);

    config.dry_run = 1;
    config.kill_zombie_parent = 0;

    if (ctl_init(&config) != 0) {
        log_msg(LOG_ERR, "Controller initialization failed");
        log_close();
        return 1;
    }

    /*
     * Install SIGINT and SIGTERM handlers.
     */

    if (daemon_install_signals() != 0) {
        log_msg(LOG_ERR, "Could not install signal handlers");
        ctl_shutdown();
        log_close();
        return 1;
    }

    log_msg(LOG_INFO, "AutoProc-Pardus started");

    /*
     * Foreground mode is intentional for initial testing.
     * We will add daemonization after integration works.
     */

    while (g_running) {

        scan_processes();

        /*
         * Controller checks pending recovery actions.
         */

        ctl_tick();

        if (g_running) {
            printf("\nNext scan in %d seconds...\n", SCAN_INTERVAL);
            sleep(SCAN_INTERVAL);
        }
    }

    log_msg(LOG_INFO, "AutoProc-Pardus shutting down");

    ctl_shutdown();
    log_close();

    return 0;
}
