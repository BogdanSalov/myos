#include "util.h"

/*
 * dmesg [-l N] [-r]    the kernel log (/proc/kmsg)
 *   -l N   only messages with level <= N (0 emergency ... 3 error, 4 warning ... 7 debug)
 *   -r     raw lines, with the "<level>" prefix
 */
static const char *level_names[8] = {"emerg", "alert", "crit", "err", "warn", "notice", "info", "debug"};

int main(int argc, char **argv) {
    int max = 7, raw = 0;
    for(int i = 1; i < argc; i++) {
        if(strcmp(argv[i], "-l") == 0 && i + 1 < argc) {
            max = atoi(argv[++i]);
        } else if(strcmp(argv[i], "-r") == 0) {
            raw = 1;
        } else {
            fprintf(stderr, "usage: %s [-l level] [-r]\n", prog_name(argv[0]));
            return 1;
        }
    }
    FILE *f = fopen("/proc/kmsg", "r");
    if(f == NULL) {
        fail(argv[0], "/proc/kmsg");
        return 1;
    }
    static char line[600];
    while(fgets(line, sizeof(line), f)) {
        int level = 6;
        char *text = line;
        if(line[0] == '<' && line[1] >= '0' && line[1] <= '7' && line[2] == '>') {
            level = line[1] - '0';
            text = line + 3;
        }
        if(level > max)
            continue;
        if(raw)
            fputs(line, stdout);
        else if(level <= 4)
            printf("%s: %s", level_names[level], text);
        else
            fputs(text, stdout);
    }
    fclose(f);
    return 0;
}
