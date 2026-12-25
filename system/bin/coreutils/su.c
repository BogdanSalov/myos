/*
 * su [name [command [arguments]]]: a shell (or a command) as another user, root
 * if none is named. authd wants the password of that user, unless su runs as the
 * system (root). An account without a password can't be used this way.
 */

#include "util.h"
#include <signal.h>
#include <auth.h>
#include <myos.h>

extern char **environ;

int main(int argc, char **argv) {
    const char *name = argc > 1 ? argv[1] : "root";
    char password[AUTH_PASSWORD_MAX];
    mx_handle_t auth, subject, proc;
    auth_user_t u;
    mx_status_t st = auth_connect(MX_HANDLE_INVALID, MX_SEC(2), &auth);
    if(st != MX_OK) {
        fprintf(stderr, "su: authd: %s\n", strerror(-st));
        return 1;
    }
    st = auth_session(auth, name, &u, &subject);
    if(st == MX_ERR_ACCESS_DENIED) {
        if(!auth_ask("Password: ", password, sizeof(password), 1))
            return 1;
        st = auth_login(auth, name, password, &u, &subject);
        explicit_bzero(password, sizeof(password));
    }
    mx_handle_close(auth);
    if(st != MX_OK) {
        fprintf(stderr, "su: %s\n", st == MX_ERR_ACCESS_DENIED ? "wrong name or password" : strerror(-st));
        return 1;
    }
    // Ctrl+C is for the program: it stays in this process group
    signal(SIGINT, SIG_IGN);
    signal(SIGQUIT, SIG_IGN);
    char path[256];
    snprintf(path, sizeof(path), "%s", u.shell);
    char *shell[] = { path, NULL }, **args = shell;
    if(argc > 2) {
        args = argv + 2;
        if(!find_program(args[0], path, sizeof(path))) {
            fprintf(stderr, "su: %s: no such command\n", args[0]);
            return 1;
        }
    }
    // A shell starts at home, a command here
    mx_spawn_t s = { path, args, environ, NULL, 0, 0, argc > 2 ? NULL : u.home };
    st = auth_spawn(MX_HANDLE_INVALID, subject, &u, &s, &proc);
    if(st != MX_OK) {
        fprintf(stderr, "su: %s: %s\n", path, strerror(-st));
        return 1;
    }
    mx_handle_close(subject);
    int32_t status = 0;
    while((st = mx_process_wait(proc, MX_TIME_INFINITE, &status)) == MX_ERR_INTERRUPTED)
        ;
    return st == MX_OK && MX_WAIT_EXITED(status) ? MX_WAIT_EXIT_CODE(status) : 1;
}
