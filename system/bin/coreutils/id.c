/*
 * id [name]: ids of a user (yours if no name). whoami: only your name
 */

#include "util.h"
#include <pwd.h>
#include <grp.h>

int main(int argc, char **argv) {
    struct passwd *p = argc > 1 ? getpwnam(argv[1]) : getpwuid(getuid());
    if(argc > 1 && p == NULL) {
        fprintf(stderr, "id: %s: no such user\n", argv[1]);
        return 1;
    }
    if(strcmp(prog_name(argv[0]), "whoami") == 0) {
        if(p)
            printf("%s\n", p->pw_name);
        else
            printf("%u\n", getuid());
        return 0;
    }
    gid_t gid = p ? p->pw_gid : getgid();
    struct group *g = getgrgid(gid);
    printf("uid=%u(%s) gid=%u(%s)\n", p ? p->pw_uid : getuid(), p ? p->pw_name : "?", gid, g ? g->gr_name : "?");
    return 0;
}
