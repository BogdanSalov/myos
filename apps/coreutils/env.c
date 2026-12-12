#include "util.h"
#include <termios.h>

/*
 * env                       lists the environment (NAME=value)
 * env NAME=value... [prog [args]]   starts a program with more variables
 */
int main(int argc, char **argv) {
    int i = 1;
    for(; i < argc && strchr(argv[i], '='); i++) {
        char *eq = strchr(argv[i], '=');
        *eq = 0;
        setenv(argv[i], eq + 1, 1);
        *eq = '=';
    }
    if(i == argc) {
        for(int k = 0; environ && environ[k]; k++)
            printf("%s\n", environ[k]);
        return 0;
    }
    // The program and its arguments (quoted if they have spaces)
    char path[256], args[256];
    args[0] = 0;
    for(int k = i + 1; k < argc; k++) {
        int quote = strchr(argv[k], ' ') != NULL;
        if((int) (strlen(args) + strlen(argv[k]) + 4) >= (int) sizeof(args))
            break;
        if(args[0])
            strcat(args, " ");
        if(quote)
            strcat(args, "\"");
        strcat(args, argv[k]);
        if(quote)
            strcat(args, "\"");
    }
    // A name alone: in the directories of PATH
    snprintf(path, sizeof(path), "%s", argv[i]);
    if(!strchr(argv[i], '/') && !is_file(path)) {
        char *p = getenv("PATH");
        while(p && *p) {
            int len = 0;
            while(p[len] && p[len] != ':')
                len++;
            snprintf(path, sizeof(path), "%.*s/%s", len, p, argv[i]);
            if(is_file(path))
                break;
            p += len;
            if(*p == ':')
                p++;
        }
    }
    int pid = spawn(path, args, SPAWN_FOREGROUND);
    if(pid < 0) {
        fail(argv[0], argv[i]);
        return 127;
    }
    int status = 0;
    waitpid(pid, &status, 0);
    tcsetpgrp(0, getpgrp());    // the terminal comes back (if it is one)
    return WIFSIGNALED(status) ? 128 + WTERMSIG(status) : WEXITSTATUS(status);
}
