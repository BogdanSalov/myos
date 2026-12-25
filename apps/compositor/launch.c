/* The programs the compositor starts: its shell, kept running, and those of
 * the command line */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <myos.h>
#include "compositor.h"

#define RESTART_MIN     250     // ms until an ended shell is started again...
#define RESTART_MAX     8000    // ...doubled each time up to this
#define RESTART_OK      5000    // it ran this long: the next time counts as the first

extern char **environ;

static struct {
    const char *command;        // NULL: no shell
    mx_handle_t process;
    unsigned long started, restart;
    int delay;
} shell = { .process = MX_HANDLE_INVALID };

static mx_handle_t programs[MAX_START];
static int nprograms;

static const char *resolve_program(const char *name, char *out, size_t capacity) {
    const char *path = strchr(name, '/') ? NULL : getenv("PATH");
    while(path && *path) {
        size_t len = strcspn(path, ":");
        int n = snprintf(out, capacity, "%.*s/%s", (int) len, path, name);
        if(n > 0 && (size_t) n < capacity && access(out, F_OK) == 0)
            return out;
        path += len + (path[len] == ':');
    }
    return name;
}

// Starts command with a registry channel and, if there is one, the channel gui
// to this compositor (GUI_HANDLE_ENV says so). Both are the child's or closed
static mx_status_t start(const char *command, mx_handle_t gui, mx_handle_t *process) {
    mx_handle_t handles[2] = { MX_HANDLE_INVALID, gui };
    char line[256], path[256], gui_env[32], *argv[16], *save = NULL;
    int argc = 0, envc = 0;
    snprintf(line, sizeof(line), "%s", command);
    for(char *s = strtok_r(line, " ", &save); s && argc < 15; s = strtok_r(NULL, " ", &save))
        argv[argc++] = s;
    argv[argc] = NULL;

    while(environ[envc])
        envc++;
    const char *envp[envc + 2];
    memcpy(envp, environ, envc * sizeof(*envp));
    if(gui != MX_HANDLE_INVALID) {
        snprintf(gui_env, sizeof(gui_env), GUI_HANDLE_ENV "=1");    // the index in handles
        envp[envc++] = gui_env;
    }
    envp[envc] = NULL;

    mx_status_t st = argc ? mx_svc_clone(mx_startup_handle(0), &handles[0]) : MX_ERR_INVALID_ARGS;
    if(st == MX_OK) {
        mx_spawn_t s = {
            .path = resolve_program(argv[0], path, sizeof(path)), .argv = argv,
            .envp = (char *const *) envp, .handles = handles,
            .num_handles = gui != MX_HANDLE_INVALID ? 2 : 1, .options = MX_SPAWN_NEW_PGROUP,
        };
        st = mx_spawn(&s, process);
    }
    if(st != MX_OK) {
        mx_handle_close(handles[0]);
        mx_handle_close(gui);
        printf("compositor: can't start %s: %s\n", command, strerror(-st));
    }
    return st;
}

void launch_program(const char *command) {
    if(nprograms < MAX_START && start(command, MX_HANDLE_INVALID, &programs[nprograms]) == MX_OK)
        nprograms++;
}

static void start_shell(void) {
    mx_handle_t ours, theirs;
    shell.started = ticks();
    shell.restart = 0;
    mx_status_t st = mx_channel_create(0, &ours, &theirs);
    if(st == MX_OK) {
        st = start(shell.command, theirs, &shell.process);
        client_drop(&clients[0]);       // what an earlier one left
        if(st != MX_OK || !client_add(ours, 1))
            mx_handle_close(ours);
    }
    if(st != MX_OK)
        shell.process = MX_HANDLE_INVALID;
}

void launch_shell(const char *command) {
    shell.command = command;
    shell.delay = RESTART_MIN;
    start_shell();
}

mx_handle_t launch_shell_process(void) {
    return shell.process;
}

int launch_poll(unsigned long now) {
    if(!shell.command)
        return -1;
    if(shell.process != MX_HANDLE_INVALID) {
        int32_t status = 0;
        if(mx_process_wait(shell.process, 0, &status) != MX_OK)
            return -1;                  // it runs
        mx_handle_close(shell.process);
        shell.process = MX_HANDLE_INVALID;
        if(MX_WAIT_SIGNALED(status))
            printf("compositor: the shell ended by signal %d\n", MX_WAIT_TERM_SIGNAL(status));
        else
            printf("compositor: the shell ended with code %d\n", MX_WAIT_EXIT_CODE(status));
        if(now - shell.started >= RESTART_OK)
            shell.delay = RESTART_MIN;
    }
    if(shell.restart == 0) {            // ended, or it couldn't be started
        shell.restart = now + shell.delay;
        shell.delay = shell.delay * 2 < RESTART_MAX ? shell.delay * 2 : RESTART_MAX;
    }
    if(now < shell.restart)
        return (int) (shell.restart - now);
    start_shell();
    return shell.process != MX_HANDLE_INVALID ? -1 : 0;
}

void launch_wait_programs(int ms) {
    unsigned long end = ticks() + ms;
    if(shell.process != MX_HANDLE_INVALID && nprograms < MAX_START)
        programs[nprograms++] = shell.process;
    for(int i = 0; i < nprograms; i++) {
        unsigned long now = ticks();
        mx_process_wait(programs[i], now < end ? MX_MSEC(end - now) : 0, NULL);
        mx_handle_close(programs[i]);
    }
}
