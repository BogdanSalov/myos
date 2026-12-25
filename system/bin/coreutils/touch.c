#include "util.h"

/*
 * touch <file>...   creates empty files (existing files are not changed)
 */
int main(int argc, char **argv) {
    if(argc < 2) {
        printf("usage: touch <file>...\n");
        return 1;
    }
    int err = 0;
    for(int i = 1; i < argc; i++) {
        FILE *f = fopen(argv[i], "a");
        if(f == NULL) {
            fail(argv[0], argv[i]);
            err = 1;
        } else {
            fclose(f);
        }
    }
    return err;
}
