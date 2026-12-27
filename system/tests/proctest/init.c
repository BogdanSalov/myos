/*
 * init (pid 1): a user program (system/core/init) that signals can't end, adopts the
 * orphans and removes them; its configuration (system/core/init/init.cfg)
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <sys/wait.h>
#include <myos.h>
#include <myos_paths.h>
#include "proctest.h"

void test_init(void) {
    static char buf[4096];
    char path[64];
    read_text("/proc/1/status", buf, sizeof(buf));
    check("init: pid 1 is the program init, leads session 1",
          strstr(buf, "init") && strstr(buf, "Type:           program") && number_after(buf, "Pgid:") == 1);
    int alive = kill(1, SIGKILL) == 0 && kill(1, SIGHUP) == 0 && kill(1, SIGINT) == 0;
    msleep(100);
    read_text("/proc/1/status", buf, sizeof(buf));
    check("init: SIGKILL and the signals it doesn't catch don't end it",
          alive && strstr(buf, "Type:           program") && !strstr(buf, "State:          stopped"));

    // A child whose parent ended belongs to init, which removes it when it ends
    int p[2], g = 0;
    pipe(p);
    int pid = fork();
    if(pid == 0) {
        int c = fork();
        if(c == 0) {
            msleep(300);
            exit(0);
        }
        write(p[1], &c, sizeof(c));
        exit(0);
    }
    read(p[0], &g, sizeof(g));
    close(p[0]);
    close(p[1]);
    fork_wait(pid);
    snprintf(path, sizeof(path), "/proc/%d/status", g);
    read_text(path, buf, sizeof(buf));
    check("init: adopts an orphan", g > 0 && number_after(buf, "PPid:") == 1);
    int gone = 0;
    for(int i = 0; i < 60 && !gone; i++) {
        msleep(50);
        gone = path_type(path) == STAT_NONE;
    }
    check("init: removes the orphan that ended", gone);

    if(path_type("/system/core/init") != STAT_FILE) {
        printf("init: no /system/core/init, the configuration is not checked\n");
        return;
    }
    static char conf[1024];
    snprintf(conf, sizeof(conf),
             "# a test configuration\n"
             "  :  t          : wait     : %s code 5\n"
             "  :  t,/no/such : wait     : %s code 6\n"
             "  :  t,!/tmp    : wait     : %s code 6\n"
             "  :  default    : once     : %s code 7\n"
             "  :  t, other   : wait     : \"%s\" say \"two words\"\n"
             "  :  t          : wait     : proctest say via-PATH\n"
             "ttyS0 : t       : respawn  : %s code 8\n"
             "bad line\n"
             "  :  t          : poweroff :\n",
             test_self, test_self, test_self, test_self, test_self, test_self);
    write_file("/tmp/init-test.cfg", conf);
    char *dry[] = {"/system/core/init", "-n", "-f", "/tmp/init-test.cfg", "x", "t", NULL};
    int code = run_output(dry, environ, buf, sizeof(buf));
    check("init -n: the mode, the entries for it, a bad line reported",
          code == 0 && strstr(buf, "mode t") && strstr(buf, "console:wait:") && strstr(buf, "code 5") &&
          !strstr(buf, "code 6") && !strstr(buf, "code 7") && strstr(buf, "ttyS0:respawn:") &&
          strstr(buf, "line 9") && strstr(buf, "console:poweroff:"));
    char *run[] = {"/system/core/init", "-f", "/tmp/init-test.cfg", "t", NULL};
    code = run_output(run, environ, buf, sizeof(buf));
    check("init: wait entries in order, then power off (not pid 1: it ends)",
          code == 0 && strstr(buf, "code 5 ended with code 5") && strstr(buf, "two words\n") &&
          strstr(buf, "init: power off") && !strstr(buf, "code 8"));
    check("init: a name is looked for in PATH (MYOS_PATH from the kernel)",
          strstr(buf, "via-PATH\n") && getenv("PATH") && strstr(getenv("PATH"), MYOS_PATH));
    check("find_program: a name or a directory in /apps is the program inside",
          find_program("term", buf, sizeof(buf)) && strcmp(buf, "/apps/term/term") == 0 &&
          find_program("/apps/term", buf, sizeof(buf)) && strcmp(buf, "/apps/term/term") == 0);
    // Without its .desktop a program is missing in the Start menu
    check("the .desktop files with another name than their program are on the disk",
          access("/apps/term/terminal.desktop", R_OK) == 0 &&
          access("/apps/fileman/files.desktop", R_OK) == 0);
    remove("/tmp/init-test.cfg");
}
