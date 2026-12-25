#include "util.h"

/*
 * cat [file...]   (also "read") prints files; without files (or with "-") it
 * copies stdin, so it works in pipelines: ls | cat, cat < file
 */
static int copy(FILE *f) {
    static char buf[513];
    size_t n;
    while((n = fread(buf, 1, 512, f)) > 0) {
        // NUL characters would end the string early: show them as dots
        for(size_t k = 0; k < n; k++)
            if(buf[k] == 0)
                buf[k] = '.';
        if(fwrite(buf, 1, n, stdout) != n)
            return 1;   // the output was closed (a pipe)
    }
    return 0;
}

int main(int argc, char **argv) {
    if(argc < 2)
        return copy(stdin);
    int err = 0;
    for(int i = 1; i < argc; i++) {
        if(strcmp(argv[i], "-") == 0) {
            err |= copy(stdin);
            continue;
        }
        FILE *f = fopen(argv[i], "r");
        if(f == NULL) {
            fail(argv[0], argv[i]);
            err = 1;
            continue;
        }
        err |= copy(f);
        fclose(f);
    }
    return err;
}
