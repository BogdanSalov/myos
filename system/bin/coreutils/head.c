#include "util.h"

/*
 * head [-n N] [file]   the first N lines (10), stdin without a file: proc | head -n 3
 */
int main(int argc, char **argv) {
    int n = 10, i = 1;
    if(i + 1 < argc && strcmp(argv[i], "-n") == 0) {
        n = atoi(argv[i + 1]);
        i += 2;
    }
    FILE *f = stdin;
    if(i < argc) {
        f = fopen(argv[i], "r");
        if(f == NULL) {
            fail(argv[0], argv[i]);
            return 1;
        }
    }
    static char line[1024];
    for(int k = 0; k < n && fgets(line, sizeof(line), f); k++)
        fputs(line, stdout);
    if(f != stdin)
        fclose(f);
    return 0;
}
