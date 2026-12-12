#include "util.h"

/*
 * wc [file...]   lines, words and bytes (stdin without files: ls | wc)
 */
static void count(FILE *f, uint64_t *l, uint64_t *w, uint64_t *b) {
    static char buf[512];
    size_t n;
    int in_word = 0;
    *l = *w = *b = 0;
    while((n = fread(buf, 1, sizeof(buf), f)) > 0) {
        *b += n;
        for(size_t i = 0; i < n; i++) {
            char c = buf[i];
            if(c == '\n')
                (*l)++;
            int space = (c == ' ' || c == '\n' || c == '\t' || c == '\r');
            if(!space && !in_word)
                (*w)++;
            in_word = !space;
        }
    }
}

int main(int argc, char **argv) {
    uint64_t l, w, b;
    if(argc < 2) {
        count(stdin, &l, &w, &b);
        printf("%7lu %7lu %7lu\n", (unsigned long) l, (unsigned long) w, (unsigned long) b);
        return 0;
    }
    int err = 0;
    for(int i = 1; i < argc; i++) {
        FILE *f = fopen(argv[i], "r");
        if(f == NULL) {
            fail(argv[0], argv[i]);
            err = 1;
            continue;
        }
        count(f, &l, &w, &b);
        fclose(f);
        printf("%7lu %7lu %7lu %s\n", (unsigned long) l, (unsigned long) w, (unsigned long) b, argv[i]);
    }
    return err;
}
