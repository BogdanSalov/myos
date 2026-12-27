#include "util.h"
#include <sys/stat.h>

/*
 * touch <file>...   creates empty files; the time of existing ones becomes now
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
            if(futimens(fileno(f), NULL) < 0) {
                fail(argv[0], argv[i]);
                err = 1;
            }
            fclose(f);
        }
    }
    return err;
}
