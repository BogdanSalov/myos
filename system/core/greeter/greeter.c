/*
 * greeter: whose desktop the screen shows.
 *
 *   greeter command [args]     (init.cfg: greeter compositor)
 *
 * Runs command as a user, one session after the other. At the start that is the
 * user authd names (auth_desktop: chosen in Settings), at once if the account has
 * no password or is to open by itself. Otherwise, and whenever a session ended
 * (Log out), the login screen asks (screen.c).
 *
 * The login screen has a compositor of its own, which runs as the system and ends
 * before the session begins: the compositor of a user never sees the password of
 * another one. greeter is its shell (compositor -s caller). seatd keeps the last
 * picture while one compositor follows the other.
 *
 * A command that fails ends greeter too: init starts it again, or gives up and
 * asks on the serial console.
 */

#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <libsys.h>
#include <auth.h>
#include <myos.h>
#include "greeter.h"

extern char **environ;

/**
 * The compositor of the login screen: gui gets the shell's end of its channel
 */
static mx_status_t start_compositor(mx_handle_t *gui, mx_handle_t *process) {
    static const char path[] = "/system/services/compositor";
    char *argv[] = { (char *) path, "-s", "caller", NULL };
    mx_handle_t root, handles[2];
    mx_status_t st = mx_svc_root(&root);
    if(st == MX_OK)
        st = mx_svc_clone(root, &handles[0]);
    if(st != MX_OK)
        return st;
    st = mx_channel_create(0, gui, &handles[1]);
    if(st != MX_OK) {
        mx_handle_close(handles[0]);
        return st;
    }
    mx_spawn_t s = { .path = path, .argv = argv, .envp = environ, .handles = handles, .num_handles = 2,
                     .options = MX_SPAWN_NEW_PGROUP };
    st = mx_spawn(&s, process);
    if(st != MX_OK) {
        mx_handle_close(handles[0]);
        mx_handle_close(handles[1]);
        mx_handle_close(*gui);
    }
    return st;
}

static int login_screen(uint32_t first, auth_user_t *user, mx_handle_t *subject) {
    mx_handle_t gui, process;
    mx_status_t st = start_compositor(&gui, &process);
    if(st != MX_OK) {
        fprintf(stderr, "greeter: compositor: %s\n", strerror(-st));
        return -1;
    }
    int r = screen_login(gui, first, user, subject);
    // It ends with our channel. The next one needs its place at seatd
    if(mx_process_wait(process, MX_SEC(3), NULL) != MX_OK) {
        mx_process_kill(process);
        mx_process_wait(process, MX_SEC(3), NULL);
    }
    mx_handle_close(process);
    return r;
}

int main(int argc, char **argv) {
    mx_handle_t auth, subject = MX_HANDLE_INVALID;
    auth_user_t user;
    char path[256];
    uint32_t last = 0;          // not by name: it may change between the sessions
    if(argc < 2 || !find_program(argv[1], path, sizeof(path))) {
        fprintf(stderr, argc < 2 ? "usage: greeter command [arguments]\n" : "greeter: no such command\n");
        return 2;
    }
    argv[1] = path;
    mx_status_t st = auth_connect(MX_HANDLE_INVALID, MX_SEC(15), &auth);
    if(st != MX_OK) {
        fprintf(stderr, "greeter: authd: %s\n", strerror(-st));
        return 1;
    }
    if(auth_desktop(auth, &user) == MX_OK) {
        last = user.uid;
        if((user.flags & (AUTH_USER_NO_PASSWORD | AUTH_USER_AUTOMATIC)) &&
           auth_session(auth, user.name, &user, &subject) != MX_OK)
            subject = MX_HANDLE_INVALID;
    }
    mx_handle_close(auth);
    while(1) {
        mx_time_t shown = mx_clock_get_monotonic();
        if(subject == MX_HANDLE_INVALID && login_screen(last, &user, &subject) < 0) {
            // Ended by Ctrl+Alt+Backspace, or something is wrong
            if(mx_clock_get_monotonic() - shown < MX_SEC(2))
                return 1;
            continue;
        }
        last = user.uid;
        int code = auth_run_session(subject, &user, path, argv + 1);
        subject = MX_HANDLE_INVALID;
        if(code != 0) {
            fprintf(stderr, "greeter: the session of %s ended with code %d\n", user.name, code);
            return code;
        }
    }
}
