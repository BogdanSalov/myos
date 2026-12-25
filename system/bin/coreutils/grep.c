#include "util.h"

/*
 * grep [-i] [-v] [-c] <text> [file...]   lines that contain text
 *   -i: ignore case, -v: lines that don't contain it, -c: only count them
 * Without files it reads stdin: proc | grep sh
 */
static int ignore_case = 0, invert = 0, count_only = 0;

static int lower(int c) {
    return (c >= 'A' && c <= 'Z') ? c + 32 : c;
}

static int contains(char *s, char *word) {
    int n = strlen(word);
    for(; *s; s++) {
        int k = 0;
        while(k < n && s[k] && (ignore_case ? lower(s[k]) == lower(word[k]) : s[k] == word[k]))
            k++;
        if(k == n)
            return 1;
    }
    return 0;
}

static int search(FILE *f, char *word, char *name) {
    static char line[1024];
    int count = 0;
    while(fgets(line, sizeof(line), f)) {
        if(contains(line, word) == invert)
            continue;
        count++;
        if(count_only)
            continue;
        if(name)
            printf("%s:", name);
        fputs(line, stdout);
        int len = strlen(line);
        if(len && line[len - 1] != '\n')
            putchar('\n');
    }
    if(count_only) {
        if(name)
            printf("%s:", name);
        printf("%d\n", count);
    }
    return count;
}

int main(int argc, char **argv) {
    int i = 1;
    for(; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
        for(char *o = argv[i] + 1; *o; o++) {
            if(*o == 'i')
                ignore_case = 1;
            else if(*o == 'v')
                invert = 1;
            else if(*o == 'c')
                count_only = 1;
        }
    }
    if(i >= argc) {
        fprintf(stderr, "usage: grep [-i] [-v] [-c] <text> [file...]\n");
        return 2;
    }
    char *word = argv[i++];
    int found = 0;
    if(i >= argc)
        return search(stdin, word, NULL) ? 0 : 1;
    int names = (argc - i > 1);
    for(; i < argc; i++) {
        FILE *f = fopen(argv[i], "r");
        if(f == NULL) {
            fail(argv[0], argv[i]);
            continue;
        }
        found += search(f, word, names ? argv[i] : NULL);
        fclose(f);
    }
    return found ? 0 : 1;
}
