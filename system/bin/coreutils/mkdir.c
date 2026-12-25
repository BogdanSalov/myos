#include "util.h"

/*
 * mkdir <dir>...
 */
int main(int argc, char **argv) {
    if(argc < 2) {
        printf("usage: mkdir <dir>...\n");
        return 1;
    }
    int err = 0;
    for(int i = 1; i < argc; i++) {
        if(mkdir(argv[i], 0755) != 0) {
            fail(argv[0], argv[i]);
            err = 1;
        }
    }
    return err;
}
