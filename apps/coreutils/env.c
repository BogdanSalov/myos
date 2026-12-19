#include "util.h"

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
    int status = run_wait(argv + i);
    if(status == -1) {
        fail(argv[0], argv[i]);
        return 127;
    }
    return exit_code(status);
}
