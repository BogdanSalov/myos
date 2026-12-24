/*
 * login: starts a session of a user.
 *
 *   login                          asks who it is, on a console
 *   login -a name command [args]   runs command as name (init.cfg: the desktop)
 *
 * authd checks the password and gives a handle to the subject of the user;
 * the shell starts in it, with its own channel to the service registry. login
 * itself stays the system's: it waits until the session ends, then ends too, and
 * who started it (consoled, init) starts it again for the next user. Because it
 * asks authd as the system, accounts without a password can log in here.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <libsys.h>
#include <auth.h>

extern char **environ;

static void wipe(char *p, size_t n) {
    for(volatile char *c = p; n; n--)
        *c++ = 0;
}

// First in PATH: "compositor" -> "/apps/compositor"
static const char *find(const char *name) {
    static char path[256];
    const char *dirs = getenv("PATH");
    if(strchr(name, '/'))
        return name;
    for(const char *p = dirs ? dirs : "/apps/core:/apps"; *p;) {
        size_t n = strcspn(p, ":");
        snprintf(path, sizeof(path), "%.*s/%s", (int) n, p, name);
        if(n && access(path, X_OK) == 0)
            return path;
        p += n + (p[n] == ':');
    }
    return NULL;
}

/**
 * Runs the program as the user and waits: its exit code
 */
static int session(const auth_user_t *u, mx_handle_t subject, const char *path, char **argv) {
    mx_spawn_t s = { path, argv, environ, NULL, 0, 0, u->home };
    mx_handle_t proc;
    mx_status_t st = auth_spawn(MX_HANDLE_INVALID, subject, u, &s, &proc);
    if(st == MX_ERR_NOT_FOUND || st == MX_ERR_ACCESS_DENIED) {
        s.cwd = "/";            // no home directory
        st = auth_spawn(MX_HANDLE_INVALID, subject, u, &s, &proc);
    }
    mx_handle_close(subject);
    if(st != MX_OK) {
        fprintf(stderr, "login: %s: %s\n", path, strerror(-st));
        return 1;
    }
    int32_t status = 0;
    while((st = mx_process_wait(proc, MX_TIME_INFINITE, &status)) == MX_ERR_INTERRUPTED)
        ;
    return st == MX_OK && MX_WAIT_EXITED(status) ? MX_WAIT_EXIT_CODE(status) : 1;
}

// A new system says who can log in: the names of the open default accounts
static void hint(mx_handle_t auth) {
    static const char *const names[] = { "root", "user" };
    auth_user_t u;
    int n = 0;
    for(int i = 0; i < 2; i++)
        if(auth_lookup(auth, names[i], 0, &u) == MX_OK && (u.flags & AUTH_USER_NO_PASSWORD))
            printf("%s%s", n++ ? ", " : "Accounts without a password: ", names[i]);
    if(n)
        printf("\n");
}

int main(int argc, char **argv) {
    // Ctrl+C is for the programs of the session (they have login's group)
    signal(SIGINT, SIG_IGN);
    signal(SIGQUIT, SIG_IGN);
    mx_handle_t auth, subject;
    auth_user_t u;
    int automatic = argc > 1 && strcmp(argv[1], "-a") == 0;
    if(automatic ? argc < 4 : argc != 1) {
        fprintf(stderr, "usage: login [-a name command [arguments]]\n");
        return 2;
    }
    mx_status_t st = auth_connect(MX_HANDLE_INVALID, MX_SEC(15), &auth);
    if(st != MX_OK) {
        fprintf(stderr, "login: authd: %s\n", strerror(-st));
        sleep(1);
        return 1;
    }
    if(automatic) {
        const char *path = find(argv[3]);
        st = auth_session(auth, argv[2], &u, &subject);
        mx_handle_close(auth);
        if(st != MX_OK || path == NULL) {
            fprintf(stderr, "login: %s\n", path ? strerror(-st) : "no such command");
            return 1;
        }
        argv[3] = (char *) path;
        return session(&u, subject, path, argv + 3);
    }

    printf("MyOS\n");
    hint(auth);
    while(1) {
        char name[AUTH_NAME_MAX], password[AUTH_PASSWORD_MAX] = "";
        if(!auth_ask("login: ", name, sizeof(name), 0))
            return 0;
        if(!name[0])
            continue;
        int open = auth_lookup(auth, name, 0, &u) == MX_OK && (u.flags & AUTH_USER_NO_PASSWORD);
        if(!open && !auth_ask("Password: ", password, sizeof(password), 1))
            return 0;
        st = auth_login(auth, name, password, &u, &subject);
        wipe(password, sizeof(password));
        if(st == MX_OK)
            break;
        printf("%s\n", st == MX_ERR_ACCESS_DENIED ? "Login incorrect" : strerror(-st));
    }
    mx_handle_close(auth);
    if(u.flags & AUTH_USER_NO_PASSWORD)
        printf("This account has no password. Set one with passwd.\n");
    fflush(stdout);
    char *args[] = { u.shell, NULL };
    return session(&u, subject, u.shell, args);
}
