#include "util.h"

/*
 * write <file> <text>    replaces the content of the file with a line (creates it)
 * append <file> <text>   adds a line at the end of the file
 */
int main(int argc, char **argv) {
    int append = strcmp(prog_name(argv[0]), "append") == 0;
    if(argc < 3) {
        printf("usage: %s <file> <text>\n", append ? "append" : "write");
        return 1;
    }
    FILE *f = fopen(argv[1], append ? "a" : "w");
    if(f == NULL) {
        fail(argv[0], argv[1]);
        return 1;
    }
    for(int i = 2; i < argc; i++) {
        if(i > 2)
            fputs(" ", f);
        fputs(argv[i], f);
    }
    fputs("\n", f);
    fclose(f);
    return 0;
}
