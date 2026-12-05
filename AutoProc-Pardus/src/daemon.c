/* daemon.c - Rol B: daemonlasma, kapanis sinyalleri, pid dosyasi */
#include "daemon.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

volatile sig_atomic_t g_running = 1;
volatile sig_atomic_t g_reload  = 0;

static char g_pidfile[256];

static void on_term(int sig) { (void)sig; g_running = 0; }
static void on_hup(int sig)  { (void)sig; g_reload = 1; }

int daemon_install_signals(void)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0; /* SA_RESTART yok: nanosleep/sleep sinyalle uyansin */

    sa.sa_handler = on_term;
    if (sigaction(SIGTERM, &sa, NULL) < 0 || sigaction(SIGINT, &sa, NULL) < 0)
        return -1;
    sa.sa_handler = on_hup;
    if (sigaction(SIGHUP, &sa, NULL) < 0) return -1;
    sa.sa_handler = SIG_IGN;
    if (sigaction(SIGPIPE, &sa, NULL) < 0) return -1;
    /* SIGCHLD'e dokunulmaz: waitpid() calismali (SIG_IGN/SA_NOCLDWAIT kullanilmaz). */
    return 0;
}

int daemonize(void)
{
    pid_t pid;
    long maxfd;
    int fd;

    pid = fork();
    if (pid < 0) return -1;
    if (pid > 0) _exit(0);              /* ilk ebeveyn cikar                    */

    if (setsid() < 0) return -1;        /* yeni oturum, kontrol terminali yok   */
    signal(SIGHUP, SIG_IGN);

    pid = fork();
    if (pid < 0) return -1;
    if (pid > 0) _exit(0);              /* oturum lideri olmayan torun devam eder */

    umask(027);
    if (chdir("/") < 0) return -1;

    maxfd = sysconf(_SC_OPEN_MAX);
    if (maxfd < 0 || maxfd > 65536) maxfd = 65536;
    for (fd = 0; fd < maxfd; fd++) close(fd);

    fd = open("/dev/null", O_RDWR);     /* 0 */
    if (fd != 0) return -1;
    if (dup2(0, 1) < 0 || dup2(0, 2) < 0) return -1;
    return 0;
}

int daemon_write_pidfile(const char *path)
{
    FILE *f;
    if (!path || !*path) return -1;
    f = fopen(path, "w");
    if (!f) return -1;
    fprintf(f, "%d\n", (int)getpid());
    fclose(f);
    snprintf(g_pidfile, sizeof g_pidfile, "%s", path);
    return 0;
}

void daemon_remove_pidfile(void)
{
    if (g_pidfile[0]) {
        unlink(g_pidfile);
        g_pidfile[0] = '\0';
    }
}
