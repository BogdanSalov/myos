#include "util.h"

/*
 * ln <file> <name>          a second name of a file
 * ln -s <target> <name>     a symbolic link
 * Only on filesystems that have them (ext4)
 */
int main(int argc, char **argv) {
    int soft = argc > 1 && strcmp(argv[1], "-s") == 0;
    if(argc - soft != 3) {
        fprintf(stderr, "usage: ln [-s] <target> <name>\n");
        return 1;
    }
    char *target = argv[1 + soft], *name = argv[2 + soft];
    if((soft ? symlink(target, name) : link(target, name)) < 0) {
        fail(argv[0], name);
        return 1;
    }
    return 0;
}
