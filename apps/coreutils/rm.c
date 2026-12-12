#include "util.h"

/*
 * rm <path>...   (also "delete") deletes files and empty directories
 */
int main(int argc, char **argv) {
    if(argc < 2) {
        printf("usage: %s <path>...\n", prog_name(argv[0]));
        return 1;
    }
    int err = 0;
    for(int i = 1; i < argc; i++) {
        if(remove(argv[i]) != 0) {
            fail(argv[0], argv[i]);
            err = 1;
        }
    }
    return err;
}
