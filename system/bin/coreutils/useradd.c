/*
 * useradd name [admin|user|system]: a new account, without a password (passwd
 * name sets one), with a home directory /home/<name>. Role "user" if none is given.
 * userdel name: removes an account; its home directory stays.
 * userrename name new-name: another name for an account, and for its home
 * directory. While its programs run, that waits.
 * Only for the system (root); an admin renames the own account in Settings.
 */

#include "util.h"
#include <auth.h>

int main(int argc, char **argv) {
    int del = strcmp(prog_name(argv[0]), "userdel") == 0;
    int ren = strcmp(prog_name(argv[0]), "userrename") == 0;
    uint32_t role = AUTH_ROLE_USER;
    if(argc < (ren ? 3 : 2) || argc > (del ? 2 : 3) || (argc == 3 && !ren && !auth_role_parse(argv[2], &role))) {
        printf(del ? "usage: userdel <name>\n" : ren ? "usage: userrename <name> <new name>\n" :
                     "usage: useradd <name> [user|admin|system]\n");
        return 1;
    }
    mx_handle_t auth;
    auth_user_t u;
    mx_status_t st = auth_connect(MX_HANDLE_INVALID, MX_SEC(2), &auth);
    if(st == MX_OK)
        st = del ? auth_remove_user(auth, argv[1]) :
             ren ? auth_rename_user(auth, argv[1], argv[2], NULL, &u) : auth_add_user(auth, argv[1], role, &u);
    if(st != MX_OK) {
        const char *why = st == MX_ERR_ACCESS_DENIED ? "only root can do this" :
                          st == MX_ERR_INVALID_ARGS ? "a name has lower case letters, digits, _ and -" :
                          st == MX_ERR_ALREADY_EXISTS ? "the name or its directory in /home is taken" :
                          st == MX_ERR_NOT_PERMITTED ? "root stays as it is" :
                          st == MX_ERR_NOT_FOUND ? "no such user" : strerror(-st);
        fprintf(stderr, "%s: %s: %s\n", prog_name(argv[0]), argv[1], why);
        return 1;
    }
    if(ren && u.new_name[0])
        printf("%s becomes %s once all its programs have ended: log out, or restart\n", u.name, u.new_name);
    else if(ren)
        printf("%s is %s now, %s\n", argv[1], u.name, u.home);
    else if(!del)
        printf("%s: uid %u, %s, %s. Set a password with: passwd %s\n", u.name, u.uid, auth_role_name(u.role),
               u.home, u.name);
    return 0;
}
