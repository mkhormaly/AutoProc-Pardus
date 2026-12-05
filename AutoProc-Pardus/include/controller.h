/*
 * controller.h - Rol B: Controller (guvenli mudahale modulu)
 *
 * Kullanim (Observer tarafi):
 *   ctl_config cfg;  ctl_config_default(&cfg);
 *   ctl_whitelist_add(&cfg, "firefox-esr");   // yapilandirma dosyasindan
 *   ctl_init(&cfg);
 *   ...ana dongu...
 *       // N ardisik taramada dogrulanmis her sorunlu surec icin:
 *       ctl_result r = ctl_handle(&info, REASON_CPU);
 *       ...
 *       ctl_tick();            // HER turun sonunda bir kez
 *   ...
 *   ctl_shutdown();
 *
 * ctl_handle ayni surec icin her turda tekrar cagrilabilir; zaten takipteyse
 * CTL_ALREADY doner ve hicbir sey yapmaz.
 */
#ifndef CONTROLLER_H
#define CONTROLLER_H

#include <stddef.h>
#include "proc_info.h"

#define CTL_MAX_WHITELIST 64
#define CTL_NAME_LEN      32

typedef struct {
    int grace_sec;           /* SIGTERM -> SIGKILL bekleme suresi (vars. 10)  */
    int zombie_wait_sec;     /* ebeveyne SIGCHLD sonrasi bekleme   (vars. 5)  */
    int cooldown_sec;        /* ayni PID'ye tekrar mudahaleyi engelle (60)    */
    int kill_zombie_parent;  /* 1: zombi kalirsa ebeveyni sonlandir (vars. 0) */
    int dry_run;             /* 1: sinyal gonderme, sadece logla              */
    int  n_whitelist;
    char whitelist[CTL_MAX_WHITELIST][CTL_NAME_LEN]; /* comm adlari           */
} ctl_config;

typedef enum {
    CTL_TERM_SENT = 0,   /* SIGTERM gonderildi, takipte                       */
    CTL_DRY_RUN,         /* dry-run: sadece loglandi                          */
    CTL_PROTECTED,       /* beyaz liste / korumali surec, dokunulmadi         */
    CTL_ALREADY,         /* zaten takipte                                     */
    CTL_GONE,            /* surec yok / PID baska surece gecmis / zombi degil */
    CTL_ZOMBIE_REAPED,   /* zombi kendi cocugumuzdu, waitpid ile toplandi     */
    CTL_ZOMBIE_PENDING,  /* ebeveyne SIGCHLD gonderildi, takipte              */
    CTL_ZOMBIE_INIT,     /* ebeveyn init/yok: sistem temizleyecek             */
    CTL_TABLE_FULL,
    CTL_ERR
} ctl_result;

void        ctl_config_default(ctl_config *cfg);
int         ctl_whitelist_add(ctl_config *cfg, const char *name); /* 0 / -1 */

int         ctl_init(const ctl_config *cfg);
void        ctl_shutdown(void);

ctl_result  ctl_handle(const proc_info *p, reason_t why);
void        ctl_tick(void);

int         ctl_is_protected(const proc_info *p);
size_t      ctl_tracked_count(void);
const char *ctl_result_str(ctl_result r);

/* /proc/[pid]/stat'tan asgari bilgi okur (kimlik dogrulama icin). 0 = basarili */
int         ctl_probe(pid_t pid, proc_info *out);

#endif
