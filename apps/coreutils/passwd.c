/*
 * passwd [name]: changes a password (your own if no name). Everybody but the
 * system (root) has to know the old one, and changes only their own. An empty new
 * password removes it: the account is then open at the consoles.
 */

#include "util.h"
#include <auth.h>

int main(int argc, char **argv) {
    char old[AUTH_PASSWORD_MAX] = "", new[AUTH_PASSWORD_MAX], again[AUTH_PASSWORD_MAX];
    mx_handle_t auth;
    auth_user_t u;
    if(argc > 2) {
        printf("usage: passwd [name]\n");
        return 1;
    }
    mx_status_t st = auth_connect(MX_HANDLE_INVALID, MX_SEC(2), &auth);
    if(st == MX_OK)
        st = auth_lookup(auth, argc > 1 ? argv[1] : NULL, getuid(), &u);
    if(st != MX_OK) {
        fprintf(stderr, "passwd: %s\n", st == MX_ERR_NOT_FOUND && argc > 1 ? "no such user" : strerror(-st));
        return 1;
    }
    printf("Changing the password of %s\n", u.name);
    // authd doesn't look at the old one if there is none
    if(getuid() != 0 && !auth_ask("Old password (empty if none): ", old, sizeof(old), 1))
        return 1;
    if(!auth_ask("New password: ", new, sizeof(new), 1) || !auth_ask("Again: ", again, sizeof(again), 1))
        return 1;
    if(strcmp(new, again) != 0) {
        fprintf(stderr, "passwd: the two are different, nothing changed\n");
        return 1;
    }
    st = auth_set_password(auth, u.name, old, new);
    explicit_bzero(old, sizeof(old));
    explicit_bzero(new, sizeof(new));
    explicit_bzero(again, sizeof(again));
    if(st != MX_OK) {
        fprintf(stderr, "passwd: %s\n", st == MX_ERR_ACCESS_DENIED ? "wrong password" : strerror(-st));
        return 1;
    }
    printf("Password changed\n");
    return 0;
}
