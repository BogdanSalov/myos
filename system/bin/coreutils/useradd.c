/*
 * useradd name [admin|user|system]: a new account, without a password (passwd
 * name sets one), with a home directory /home/<name>. Role "user" if none is given.
 * userdel name: removes an account; its home directory stays.
 * Only for the system (root).
 */

#include "util.h"
#include <auth.h>

int main(int argc, char **argv) {
    int del = strcmp(prog_name(argv[0]), "userdel") == 0;
    uint32_t role = AUTH_ROLE_USER;
    if(argc < 2 || argc > (del ? 2 : 3) || (argc == 3 && !auth_role_parse(argv[2], &role))) {
        printf(del ? "usage: userdel <name>\n" : "usage: useradd <name> [user|admin|system]\n");
        return 1;
    }
    mx_handle_t auth;
    auth_user_t u;
    mx_status_t st = auth_connect(MX_HANDLE_INVALID, MX_SEC(2), &auth);
    if(st == MX_OK)
        st = del ? auth_remove_user(auth, argv[1]) : auth_add_user(auth, argv[1], role, &u);
    if(st != MX_OK) {
        const char *why = st == MX_ERR_ACCESS_DENIED ? "only root can do this" :
                          st == MX_ERR_INVALID_ARGS ? "a name has lower case letters, digits, _ and -" :
                          st == MX_ERR_ALREADY_EXISTS ? "there is such a user" :
                          st == MX_ERR_NOT_FOUND ? "no such user" : strerror(-st);
        fprintf(stderr, "%s: %s: %s\n", prog_name(argv[0]), argv[1], why);
        return 1;
    }
    if(!del)
        printf("%s: uid %u, %s, %s. Set a password with: passwd %s\n", u.name, u.uid, auth_role_name(u.role),
               u.home, u.name);
    return 0;
}
