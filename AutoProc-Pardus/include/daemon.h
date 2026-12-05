/* daemon.h - Rol B: daemon yasam dongusu ve kapanis sinyalleri */
#ifndef DAEMON_H
#define DAEMON_H

#include <signal.h>

extern volatile sig_atomic_t g_running;  /* SIGTERM/SIGINT -> 0                */
extern volatile sig_atomic_t g_reload;   /* SIGHUP -> 1 (okuyan 0'a ceker)     */

int  daemonize(void);                    /* fork, setsid, fork ...  0 / -1     */
int  daemon_install_signals(void);       /* 0 / -1                             */
int  daemon_write_pidfile(const char *path);
void daemon_remove_pidfile(void);

#endif
