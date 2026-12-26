#include "util.h"

/*
 * dmesg [-l N] [-r]    the kernel log (MX_INFO_LOG)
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
    uint32_t size;
    char *log = system_list(MX_INFO_LOG, &size);
    if(log == NULL) {
        fail(argv[0], "kernel log");
        return 1;
    }
    for(char *line = log, *end; *line; line = end) {
        end = strchr(line, '\n');
        if(end == NULL)
            end = line + strlen(line);
        else
            *end++ = 0;
        int level = 6;
        char *text = line;
        if(line[0] == '<' && line[1] >= '0' && line[1] <= '7' && line[2] == '>') {
            level = line[1] - '0';
            text = line + 3;
        }
        if(level > max)
            continue;
        if(raw)
            puts(line);
        else if(level <= 4)
            printf("%s: %s\n", level_names[level], text);
        else
            puts(text);
    }
    return 0;
}
