/*
 *  - beyaz liste ve guvenlik kontrolleri (PID 1, daemon'un kendisi, kernel thread)
 *  - SIGTERM -> bekleme suresi -> SIGKILL, PID basina takip
 *  - zombi temizligi: waitpid (kendi cocugumuzsa) veya ebeveyne SIGCHLD /
 *    gerekirse ebeveyni sonlandirma
 *
 * Guvenlik ilkeleri:
 *  1. Sinyalden once surecin kimligi (pid + starttime) yeniden dogrulanir.
 *     Mumkunse pidfd kullanilir (PID yeniden kullanimi yarisini ortadan kaldirir).
 *  2. pid <= 1 icin ASLA sinyal gonderilmez (kill(0/-1) tum gruba/sisteme gider).
 *  3. Korumali surecler (beyaz liste, kernel thread, daemon, ebeveynimiz)
 *     hicbir kosulda sonlandirilmaz.
 */
#include "controller.h"
#include "log.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#if defined(SYS_pidfd_open) && defined(SYS_pidfd_send_signal)
#define HAVE_PIDFD 1
#endif

#define CTL_MAX_TRACKED 1024

typedef enum {
    ST_FREE = 0,
    ST_TERM_SENT,     /* SIGTERM gonderildi, grace suresi bekleniyor         */
    ST_KILL_SENT,     /* SIGKILL gonderildi                                  */
    ST_ZOMBIE_WAIT,   /* ebeveyne SIGCHLD gonderildi                         */
    ST_PARENT_TERM,   /* zombinin ebeveynine SIGTERM gonderildi              */
    ST_PARENT_KILL,   /* zombinin ebeveynine SIGKILL gonderildi              */
    ST_COOLDOWN       /* islem bitti/yapilamadi: tekrar mudahale bastirildi  */
} stage_t;

typedef struct {
    stage_t            stage;
    pid_t              pid;
    unsigned long long start;
    pid_t              parent;
    unsigned long long parent_start;
    reason_t           why;
    double             t0;
    char               comm[64];
} track_t;

enum { PS_GONE = 0, PS_ALIVE = 1, PS_ZOMBIE = 2 };

static ctl_config g_cfg;
static int        g_inited;
static track_t    g_tab[CTL_MAX_TRACKED];

/* Her zaman korunan sistem surecleri (comm adi, en fazla 15 karakter) */
static const char *const k_builtin[] = {
    "systemd", "init", "kthreadd", "Xorg", "Xwayland", "xfce4-session",
    "xfwm4", "xfdesktop", "gnome-shell", "gdm", "lightdm", "sshd",
    "dbus-daemon", "NetworkManager", "autoproc", NULL
};

/* ------------------------------------------------------------------ util */

static double now_sec(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

int ctl_probe(pid_t pid, proc_info *out)
{
    char path[64], buf[2048];
    FILE *f;
    size_t n;
    char *lp, *rp, st;
    int ppid;
    unsigned long long start;
    struct stat sb;

    if (pid <= 0 || !out) return -1;
    snprintf(path, sizeof path, "/proc/%d/stat", (int)pid);
    f = fopen(path, "r");
    if (!f) return -1;
    n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = '\0';

    /* comm parantez icinde ve bosluk/parantez icerebilir: ilk '(' ... son ')' */
    lp = strchr(buf, '(');
    rp = strrchr(buf, ')');
    if (!lp || !rp || rp < lp) return -1;

    if (sscanf(rp + 1,
               " %c %d %*d %*d %*d %*d %*u %*u %*u %*u %*u %*u %*u"
               " %*d %*d %*d %*d %*d %*d %llu",
               &st, &ppid, &start) != 3)
    {
    char *saveptr;
    char *token;
    int field = 3;

    token = strtok_r(rp + 1, " ", &saveptr);

    while (token != NULL && field <= 22) {

        if (field == 3) {
            st = token[0];
        }
        else if (field == 4) {
            ppid = atoi(token);
        }
        else if (field == 22) {
            start = strtoull(token, NULL, 10);
            break;
        }

        field++;
        token = strtok_r(NULL, " ", &saveptr);
    }

    if (field != 22 || token == NULL)
        return -1;
    }

    memset(out, 0, sizeof *out);
    out->pid = pid;
    out->ppid = (pid_t)ppid;
    out->state = st;
    out->starttime = start;
    {
        size_t cl = (size_t)(rp - lp - 1);
        if (cl >= sizeof out->comm) cl = sizeof out->comm - 1;
        memcpy(out->comm, lp + 1, cl);
        out->comm[cl] = '\0';
    }
    if (stat(path, &sb) == 0) out->uid = sb.st_uid;
    return 0;
}

/* pid + starttime hala ayni surece mi ait? */
static int proc_state(pid_t pid, unsigned long long start, proc_info *cur)
{
    if (ctl_probe(pid, cur) < 0) return PS_GONE;
    if (cur->starttime != start) return PS_GONE;
    return cur->state == 'Z' ? PS_ZOMBIE : PS_ALIVE;
}

/*
 * Kimligi dogrulanmis surece sinyal gonder.
 * pidfd varsa: once pidfd ac, SONRA kimligi dogrula, sonra pidfd ile gonder.
 * (PID bu sirada baska surece gecse bile pidfd ilk surece baglidir.)
 */
static int safe_signal(pid_t pid, unsigned long long start, int sig)
{
    proc_info cur;

    if (pid <= 1) { errno = EPERM; return -1; }
#ifdef HAVE_PIDFD
    {
        int fd = (int)syscall(SYS_pidfd_open, pid, 0);
        if (fd >= 0) {
            int r, e;
            if (proc_state(pid, start, &cur) == PS_GONE) {
                close(fd);
                errno = ESRCH;
                return -1;
            }
            r = (int)syscall(SYS_pidfd_send_signal, fd, sig, NULL, 0);
            e = errno;
            close(fd);
            errno = e;
            return r;
        }
        if (errno == ESRCH) return -1;
        /* ENOSYS / EPERM ... : kill() yoluna dus */
    }
#endif
    if (proc_state(pid, start, &cur) == PS_GONE) { errno = ESRCH; return -1; }
    return kill(pid, sig);
}

/* --------------------------------------------------------------- tablo */

static track_t *tab_find(pid_t pid, unsigned long long start)
{
    for (int i = 0; i < CTL_MAX_TRACKED; i++)
        if (g_tab[i].stage != ST_FREE && g_tab[i].pid == pid && g_tab[i].start == start)
            return &g_tab[i];
    return NULL;
}

static track_t *tab_alloc(void)
{
    for (int i = 0; i < CTL_MAX_TRACKED; i++)
        if (g_tab[i].stage == ST_FREE) {
            memset(&g_tab[i], 0, sizeof g_tab[i]);
            return &g_tab[i];
        }
    return NULL;
}

static void tab_release(track_t *t) { memset(t, 0, sizeof *t); }

size_t ctl_tracked_count(void)
{
    size_t n = 0;
    for (int i = 0; i < CTL_MAX_TRACKED; i++)
        if (g_tab[i].stage != ST_FREE) n++;
    return n;
}

/* ------------------------------------------------------------ yapilandirma */

void ctl_config_default(ctl_config *cfg)
{
    memset(cfg, 0, sizeof *cfg);

    cfg->grace_sec = 10;
    cfg->zombie_wait_sec = 5;
    cfg->cooldown_sec = 60;

    cfg->dry_run = 1;
    cfg->kill_zombie_parent = 0;
}

int ctl_whitelist_add(ctl_config *cfg, const char *name)
{
    if (!cfg || !name || !*name || cfg->n_whitelist >= CTL_MAX_WHITELIST)
        return -1;
    strncpy(cfg->whitelist[cfg->n_whitelist], name, CTL_NAME_LEN - 1);
    cfg->whitelist[cfg->n_whitelist][CTL_NAME_LEN - 1] = '\0';
    cfg->n_whitelist++;
    return 0;
}

int ctl_init(const ctl_config *cfg)
{
    if (!cfg) return -1;

    if (cfg->n_whitelist < 0 ||
        cfg->n_whitelist > CTL_MAX_WHITELIST) {
        return -1;
    }

    g_cfg = *cfg;

    if (g_cfg.grace_sec < 1) g_cfg.grace_sec = 1;
    if (g_cfg.zombie_wait_sec < 1) g_cfg.zombie_wait_sec = 1;
    if (g_cfg.cooldown_sec < 1) g_cfg.cooldown_sec = 1;

    memset(g_tab, 0, sizeof g_tab);
    g_inited = 1;

    log_msg(LOG_INFO,
            "ctl: init grace=%ds zombie_wait=%ds kill_zombie_parent=%d dry_run=%d whitelist=%d",
            g_cfg.grace_sec,
            g_cfg.zombie_wait_sec,
            g_cfg.kill_zombie_parent,
            g_cfg.dry_run,
            g_cfg.n_whitelist);

    return 0;
}

void ctl_shutdown(void)
{
    if (!g_inited) return;
    log_msg(LOG_INFO, "ctl: shutdown, %zu takipteki kayit birakildi", ctl_tracked_count());
    memset(g_tab, 0, sizeof g_tab);
    g_inited = 0;
}

const char *ctl_result_str(ctl_result r)
{
    switch (r) {
    case CTL_TERM_SENT:      return "term_sent";
    case CTL_DRY_RUN:        return "dry_run";
    case CTL_PROTECTED:      return "protected";
    case CTL_ALREADY:        return "already_tracked";
    case CTL_GONE:           return "gone";
    case CTL_ZOMBIE_REAPED:  return "zombie_reaped";
    case CTL_ZOMBIE_PENDING: return "zombie_pending";
    case CTL_ZOMBIE_INIT:    return "zombie_init_owned";
    case CTL_TABLE_FULL:     return "table_full";
    case CTL_ERR:            return "error";
    }
    return "?";
}

/* ----------------------------------------------------------- beyaz liste */

static int name_listed(const char *comm)
{
    for (int i = 0; k_builtin[i]; i++)
        if (strncmp(comm, k_builtin[i], 15) == 0 && strlen(comm) == strnlen(k_builtin[i], 15))
            return 1;
    for (int i = 0; i < g_cfg.n_whitelist; i++)
        if (strncmp(comm, g_cfg.whitelist[i], 15) == 0 &&
            strlen(comm) == strnlen(g_cfg.whitelist[i], 15))
            return 1;
    return 0;
}

int ctl_is_protected(const proc_info *p)
{
    if (!p) return 1;
    if (p->pid <= 1) return 1;                 /* init / gecersiz PID          */
    if (p->pid == getpid()) return 1;          /* daemon'un kendisi            */
    if (p->pid == getppid()) return 1;         /* bizi baslatan (systemd/kabuk) */
    if (p->pid == 2 || p->ppid == 2) return 1; /* kthreadd ve kernel thread'ler */
    /*
     * Zombiler ad ile korunmaz: zombi zaten oldurulemez ve fork() ile
     * ebeveyninin adini miras alir (beyaz listedeki uygulamanin zombisi de
     * temizlenebilmeli). Ebeveynin korumasi ayrica kontrol edilir.
     */
    if (p->state == 'Z') return 0;
    return name_listed(p->comm);
}

/* ---------------------------------------------------------------- zombi */

/*
 * Zombi icin eylem: t->stage'i ayarlar. Donus degeri Observer'a bildirilir.
 * stage == ST_FREE ise is bitmistir, cagiran kaydi serbest birakir.
 */
static ctl_result zombie_action(track_t *t, const proc_info *z)
{
    proc_info par;

    t->pid = z->pid;
    t->start = z->starttime;
    snprintf(t->comm, sizeof t->comm, "%s", z->comm);

    if (z->ppid == getpid()) {
        /* Kendi cocugumuz: waitpid ile topla. */
        if (g_cfg.dry_run) {
            log_msg(LOG_NOTICE, "[dry-run] zombi %d (%s) kendi cocugumuz: waitpid yapilirdi", z->pid, z->comm);
            t->stage = ST_COOLDOWN; t->t0 = now_sec();
            return CTL_DRY_RUN;
        }
        int st;
        pid_t r = waitpid(z->pid, &st, WNOHANG);
        if (r == z->pid) {
            log_msg(LOG_NOTICE, "zombi %d (%s) waitpid ile toplandi", z->pid, z->comm);
            t->stage = ST_FREE;
            return CTL_ZOMBIE_REAPED;
        }
        log_msg(LOG_WARNING, "zombi %d icin waitpid basarisiz (r=%d errno=%d)", z->pid, (int)r, errno);
        t->stage = ST_COOLDOWN; t->t0 = now_sec();
        return CTL_ERR;
    }

    if (z->ppid <= 1) {
        log_msg(LOG_INFO, "zombi %d (%s) init'e ait, sistem temizleyecek", z->pid, z->comm);
        t->stage = ST_COOLDOWN; t->t0 = now_sec();
        return CTL_ZOMBIE_INIT;
    }

    if (ctl_probe(z->ppid, &par) < 0) {
        log_msg(LOG_INFO, "zombi %d (%s): ebeveyn %d artik yok, init devralacak", z->pid, z->comm, z->ppid);
        t->stage = ST_COOLDOWN; t->t0 = now_sec();
        return CTL_ZOMBIE_INIT;
    }

    t->parent = par.pid;
    t->parent_start = par.starttime;

    if (g_cfg.dry_run) {
        log_msg(LOG_NOTICE, "[dry-run] zombi %d (%s): ebeveyn %d (%s) SIGCHLD alirdi",
                z->pid, z->comm, par.pid, par.comm);
        t->stage = ST_COOLDOWN; t->t0 = now_sec();
        return CTL_DRY_RUN;
    }

    /* SIGCHLD'in varsayilan eylemi 'yoksay'dir: korumali ebeveyne de zararsizdir. */
    if (safe_signal(par.pid, par.starttime, SIGCHLD) < 0)
        log_msg(LOG_WARNING, "ebeveyn %d'ye SIGCHLD gonderilemedi (errno=%d)", par.pid, errno);
    log_msg(LOG_NOTICE, "zombi %d (%s): ebeveyn %d (%s) SIGCHLD ile uyarildi",
            z->pid, z->comm, par.pid, par.comm);
    t->stage = ST_ZOMBIE_WAIT;
    t->t0 = now_sec();
    return CTL_ZOMBIE_PENDING;
}

static ctl_result start_zombie(const proc_info *z, reason_t why)
{
    track_t *t = tab_alloc();
    ctl_result r;
    if (!t) { log_msg(LOG_WARNING, "ctl: takip tablosu dolu"); return CTL_TABLE_FULL; }
    t->why = why;
    t->stage = ST_COOLDOWN; /* zombie_action ustune yazar */
    r = zombie_action(t, z);
    if (t->stage == ST_FREE) tab_release(t);
    return r;
}

/* ------------------------------------------------------------ ctl_handle */

ctl_result ctl_handle(const proc_info *p, reason_t why)
{
    proc_info cur;
    track_t *t;

    if (!g_inited || !p) return CTL_ERR;
    if (p->pid <= 1 || p->starttime == 0) {
        log_msg(LOG_WARNING, "ctl: istek reddedildi (pid=%d starttime=%llu)", (int)p->pid, p->starttime);
        return CTL_ERR;
    }
    if (tab_find(p->pid, p->starttime)) return CTL_ALREADY;

    if (ctl_is_protected(p)) {
        log_msg(LOG_DEBUG, "ctl: %d (%s) korumali, dokunulmadi", p->pid, p->comm);
        return CTL_PROTECTED;
    }

    /* Kimligi yeniden dogrula: surec gitmis ya da PID baska surece gecmis olabilir */
    if (proc_state(p->pid, p->starttime, &cur) == PS_GONE) {
        log_msg(LOG_INFO, "ctl: %d artik yok veya kimligi degisti, atlandi", p->pid);
        return CTL_GONE;
    }
    if (ctl_is_protected(&cur)) return CTL_PROTECTED;

    if (cur.state == 'Z') return start_zombie(&cur, why);
    if (why == REASON_ZOMBIE) return CTL_GONE; /* zombi artik degil */

    t = tab_alloc();
    if (!t) { log_msg(LOG_WARNING, "ctl: takip tablosu dolu"); return CTL_TABLE_FULL; }
    t->pid = cur.pid;
    t->start = cur.starttime;
    t->why = why;
    snprintf(t->comm, sizeof t->comm, "%s", cur.comm);
    t->t0 = now_sec();

    if (g_cfg.dry_run) {
        log_msg(LOG_NOTICE, "[dry-run] %d (%s) nedeni=%s: SIGTERM gonderilirdi",
                cur.pid, cur.comm, reason_str(why));
        t->stage = ST_COOLDOWN;
        return CTL_DRY_RUN;
    }

    if (safe_signal(cur.pid, cur.starttime, SIGTERM) < 0) {
        int e = errno;
        if (e == ESRCH) { tab_release(t); return CTL_GONE; }
        log_msg(LOG_WARNING, "ctl: %d (%s) SIGTERM gonderilemedi (errno=%d: %s)",
                cur.pid, cur.comm, e, strerror(e));
        t->stage = ST_COOLDOWN;
        return CTL_ERR;
    }
    log_msg(LOG_NOTICE, "%d (%s) nedeni=%s: SIGTERM gonderildi, %ds beklenecek",
            cur.pid, cur.comm, reason_str(why), g_cfg.grace_sec);
    t->stage = ST_TERM_SENT;
    return CTL_TERM_SENT;
}

/* -------------------------------------------------------------- ctl_tick */

static void tick_entry(track_t *t, double now)
{
    proc_info cur, par;
    double el = now - t->t0;
    int ps = proc_state(t->pid, t->start, &cur);
    int parent_alive;

    switch (t->stage) {

    case ST_TERM_SENT:
    case ST_KILL_SENT:
        if (ps == PS_GONE) {
            log_msg(LOG_NOTICE, "%d (%s) sonlandi", t->pid, t->comm);
            tab_release(t);
            return;
        }
        if (ps == PS_ZOMBIE) {
            /* surec oldu ama ebeveyni toplamadi: zombi akisina gec */
            ctl_result r;
            log_msg(LOG_INFO, "%d (%s) sonlandi, zombi kaldi", t->pid, t->comm);
            r = zombie_action(t, &cur);
            (void)r;
            if (t->stage == ST_FREE) tab_release(t);
            return;
        }
        if (t->stage == ST_TERM_SENT && el >= g_cfg.grace_sec) {
            if (safe_signal(t->pid, t->start, SIGKILL) < 0 && errno == ESRCH) {
                tab_release(t);
                return;
            }
            log_msg(LOG_WARNING, "%d (%s) %ds icinde kapanmadi: SIGKILL gonderildi",
                    t->pid, t->comm, g_cfg.grace_sec);
            t->stage = ST_KILL_SENT;
            t->t0 = now;
        } else if (t->stage == ST_KILL_SENT && el >= g_cfg.zombie_wait_sec) {
            log_msg(LOG_ERR, "%d (%s) SIGKILL'e ragmen yasiyor (muhtemelen D durumu), %ds sonra tekrar denenecek",
                    t->pid, t->comm, g_cfg.cooldown_sec);
            t->stage = ST_COOLDOWN;
            t->t0 = now;
        }
        return;

    case ST_ZOMBIE_WAIT:
    case ST_PARENT_TERM:
    case ST_PARENT_KILL:
        if (ps != PS_ZOMBIE) {
            log_msg(LOG_NOTICE, "zombi %d (%s) temizlendi", t->pid, t->comm);
            tab_release(t);
            return;
        }
        if (cur.ppid == getpid()) { /* ebeveyn olunce bize devredildi (subreaper) */
            if (waitpid(t->pid, NULL, WNOHANG) == t->pid) {
                log_msg(LOG_NOTICE, "zombi %d (%s) waitpid ile toplandi", t->pid, t->comm);
                tab_release(t);
            }
            return;
        }
        parent_alive = (ctl_probe(t->parent, &par) == 0 && par.starttime == t->parent_start);

        if (t->stage == ST_ZOMBIE_WAIT) {
            if (el < g_cfg.zombie_wait_sec) return;
            if (!g_cfg.kill_zombie_parent) {
                log_msg(LOG_WARNING, "zombi %d (%s) suruyor; ebeveyn sonlandirma kapali", t->pid, t->comm);
                t->stage = ST_COOLDOWN; t->t0 = now;
                return;
            }
            if (!parent_alive) { t->stage = ST_COOLDOWN; t->t0 = now; return; }
            if (ctl_is_protected(&par)) {
                log_msg(LOG_WARNING, "zombi %d: ebeveyn %d (%s) korumali, sonlandirilmadi",
                        t->pid, par.pid, par.comm);
                t->stage = ST_COOLDOWN; t->t0 = now;
                return;
            }
            if (safe_signal(par.pid, par.starttime, SIGTERM) == 0) {
                log_msg(LOG_WARNING, "zombi %d (%s): ebeveyn %d (%s) SIGTERM ile sonlandiriliyor",
                        t->pid, t->comm, par.pid, par.comm);
                t->stage = ST_PARENT_TERM;
            } else {
                t->stage = ST_COOLDOWN;
            }
            t->t0 = now;
            return;
        }

        if (!parent_alive) {            /* ebeveyn oldu; zombinin devralinmasini bekle */
            if (el >= g_cfg.zombie_wait_sec) {
                log_msg(LOG_INFO, "zombi %d: ebeveyn oldu, zombinin init tarafindan toplanmasi bekleniyor", t->pid);
                t->stage = ST_COOLDOWN; t->t0 = now;
            }
            return;
        }
        if (t->stage == ST_PARENT_TERM && el >= g_cfg.grace_sec) {
            safe_signal(par.pid, par.starttime, SIGKILL);
            log_msg(LOG_WARNING, "ebeveyn %d (%s) kapanmadi: SIGKILL", par.pid, par.comm);
            t->stage = ST_PARENT_KILL;
            t->t0 = now;
        } else if (t->stage == ST_PARENT_KILL && el >= g_cfg.zombie_wait_sec) {
            t->stage = ST_COOLDOWN; t->t0 = now;
        }
        return;

    case ST_COOLDOWN:
        if (ps == PS_GONE || el >= g_cfg.cooldown_sec) tab_release(t);
        return;

    case ST_FREE:
        return;
    }
}

void ctl_tick(void)
{
    double now;
    if (!g_inited) return;

    /* Kendi cocuklarimizin (zombi olmamasi icin) toplanmasi. */
    while (waitpid(-1, NULL, WNOHANG) > 0) { }

    now = now_sec();
    for (int i = 0; i < CTL_MAX_TRACKED; i++)
        if (g_tab[i].stage != ST_FREE)
            tick_entry(&g_tab[i], now);
}
